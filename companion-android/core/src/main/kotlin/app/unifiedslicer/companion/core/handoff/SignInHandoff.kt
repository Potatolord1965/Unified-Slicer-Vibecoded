package app.unifiedslicer.companion.core.handoff

import app.unifiedslicer.companion.core.model.Account
import app.unifiedslicer.companion.core.model.BambuAccount
import app.unifiedslicer.companion.core.model.CrealityAccount
import app.unifiedslicer.companion.core.model.ElegooAccount
import app.unifiedslicer.companion.core.model.LanPrinter
import app.unifiedslicer.companion.core.model.MarkforgedAccount
import app.unifiedslicer.companion.core.net.USER_AGENT
import app.unifiedslicer.companion.core.net.arr
import app.unifiedslicer.companion.core.net.long
import app.unifiedslicer.companion.core.net.parseJson
import app.unifiedslicer.companion.core.net.str
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import kotlinx.serialization.json.putJsonArray
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody.Companion.toRequestBody
import okhttp3.Response
import okhttp3.ResponseBody
import okio.Buffer
import java.io.IOException
import java.net.URI
import java.security.SecureRandom
import java.util.Base64
import java.util.UUID
import java.util.concurrent.TimeUnit
import javax.crypto.AEADBadTagException
import javax.crypto.Cipher
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

/**
 * The QR code Unified Slicer shows under Accounts > Sync accounts:
 * `unifiedslicer://signin?v=1&h=<IPv4,...>&p=<port>&i=<offer id>&k=<AES-256 key>` (base64url).
 * The computer serves its sign-ins once at `http://<h>:<p>/signin/<i>`, sealed with AES-GCM under
 * the key, which only travels in the QR code, and then takes this phone's sign-ins back at the same
 * address, sealed the same way. See docs/HLSD/phone-sign-in.md in the repository.
 */
class SignInCode(val hosts: List<String>, val port: Int, val id: String, val key: ByteArray) {
    companion object {
        fun parse(text: String): SignInCode? = runCatching {
            val uri = URI(text.trim())
            if (uri.scheme != "unifiedslicer" || uri.authority != "signin") return null
            val q = uri.rawQuery.orEmpty().split('&').mapNotNull {
                val eq = it.indexOf('=')
                if (eq <= 0) null else it.substring(0, eq) to it.substring(eq + 1)
            }.toMap()
            if (q["v"] != "1") return null
            // A link anyone can open: only addresses on the phone's own network are ever fetched from.
            val hosts = q["h"].orEmpty().split(',').filter { it.matches(IPV4) && isLocalNetwork(it) }
            val port = q["p"]?.toIntOrNull()?.takeIf { it in 1..65535 } ?: return null
            val id = q["i"]?.takeIf { it.matches(B64URL) } ?: return null
            val key = Base64.getUrlDecoder().decode(q["k"] ?: return null)
            if (hosts.isEmpty() || key.size != 32) return null
            SignInCode(hosts, port, id, key)
        }.getOrNull()

        private val IPV4 = Regex("""\d{1,3}(\.\d{1,3}){3}""")
        private val B64URL = Regex("""[A-Za-z0-9_-]{16,64}""")
    }
}

/**
 * Addresses a computer on the same network can have: the private ranges, carrier-grade NAT
 * (100.64/10) and link-local, as the computer's own server accepts.
 */
fun isLocalNetwork(ip: String): Boolean {
    val b = ip.split('.').map { it.toIntOrNull() ?: return false }
    if (b.size != 4 || b.any { it !in 0..255 }) return false
    return b[0] == 10 || (b[0] == 172 && b[1] in 16..31) || (b[0] == 192 && b[1] == 168) ||
        (b[0] == 100 && b[1] in 64..127) || (b[0] == 169 && b[1] == 254)
}

/**
 * What the computer handed over. [accounts] carry new ids; see [mergeAccounts]. [takesAccounts]: it
 * also takes this phone's accounts (Unified Slicer before account sync doesn't), until [answerUntil]
 * (epoch milliseconds).
 */
class HandedOver(
    val computer: String,
    val accounts: List<Account>,
    val takesAccounts: Boolean = false,
    val answerUntil: Long = System.currentTimeMillis() + ANSWER_TIME_MS,
)

/** How long the computer waits for this phone's answer (CODE_LIFETIME in PhoneSignInDialog.cpp). */
const val ANSWER_TIME_MS = 180_000L

class SignInHandoff(http: OkHttpClient) {
    // Same network only: an address that doesn't answer fast is the wrong one, so try the next.
    private val http = http.newBuilder()
        .connectTimeout(4, TimeUnit.SECONDS)
        .readTimeout(10, TimeUnit.SECONDS)
        .callTimeout(15, TimeUnit.SECONDS)
        .build()

    /** Fetches and opens the offer, trying each of the computer's addresses. */
    suspend fun fetch(code: SignInCode): HandedOver = request(code, null) { open(code, readCapped(it.body!!)) }

    /** Sends [accounts] to the computer [offer] was fetched from. An empty list tells it there are none. */
    suspend fun send(code: SignInCode, offer: HandedOver, accounts: List<Account>) {
        try {
            request(code, seal(code, write(accounts))) { }
        } catch (e: HandoffException) {
            // The computer stopped listening, which looks like one that can't be reached.
            if (System.currentTimeMillis() < offer.answerUntil) throw e
            throw HandoffException("This code has expired. Make a new one on the computer and scan it.", e)
        }
    }

    /** GETs the offer, or POSTs [body] to it, at the first of the computer's addresses that answers. */
    private suspend fun <T> request(code: SignInCode, body: ByteArray?, read: (Response) -> T): T = withContext(Dispatchers.IO) {
        var last: IOException? = null
        for (host in code.hosts) {
            val request = Request.Builder().url("http://$host:${code.port}/signin/${code.id}").header("User-Agent", USER_AGENT)
                .apply { if (body != null) post(body.toRequestBody()) }.build()
            try {
                http.newCall(request).execute().use { r ->
                    when {
                        r.code == 404 -> throw HandoffException("This code was already used or has expired. Make a new one on the computer.")
                        !r.isSuccessful -> throw IOException("HTTP ${r.code}")
                        else -> return@withContext read(r)
                    }
                }
            } catch (e: HandoffException) {
                throw e
            } catch (e: IOException) {
                last = e
            }
        }
        throw HandoffException(
            "Couldn't reach the computer. Check that the phone is on the same Wi-Fi, and that the computer's firewall allows Unified Slicer.",
            last,
        )
    }

    companion object {
        /** A sealed offer is a few kilobytes; anything far bigger isn't one. */
        private const val MAX_OFFER = 1L shl 20

        private fun readCapped(body: ResponseBody): ByteArray {
            val buf = Buffer()
            body.source().use { src -> while (buf.size <= MAX_OFFER && src.read(buf, 8192) != -1L) Unit }
            if (buf.size > MAX_OFFER) throw HandoffException("The answer is too large to be a sign-in. Make a new code on the computer.")
            return buf.readByteArray()
        }

        /** Seals this phone's answer. The ":reply" keeps the computer's own offer from passing as one. */
        internal fun seal(code: SignInCode, json: String): ByteArray {
            val nonce = ByteArray(NONCE).also { SecureRandom().nextBytes(it) }
            val cipher = Cipher.getInstance("AES/GCM/NoPadding")
            cipher.init(Cipher.ENCRYPT_MODE, SecretKeySpec(code.key, "AES"), GCMParameterSpec(TAG * 8, nonce))
            cipher.updateAAD(("unified-signin-v1:" + code.id + ":reply").toByteArray())
            return nonce + cipher.doFinal(json.toByteArray())
        }

        /** The payload [read] reads, from this phone's accounts. */
        internal fun write(accounts: List<Account>): String = buildJsonObject {
            put("v", 1)
            putJsonArray("accounts") { accounts.mapNotNull(::accountJson).forEach { add(it) } }
        }.toString()

        private fun accountJson(a: Account): JsonObject? = when (a) {
            is BambuAccount -> buildJsonObject {
                put("service", "bambu"); put("label", a.label); put("region", a.region)
                put("access_token", a.accessToken); put("refresh_token", a.refreshToken); put("user_id", a.uid)
            }
            is ElegooAccount -> buildJsonObject {
                put("service", "elegoo"); put("label", a.label); put("region", a.region)
                put("access_token", a.accessToken); put("refresh_token", a.refreshToken)
                put("access_expire_ms", a.accessExpireMs); put("user_id", a.userId)
            }
            is CrealityAccount -> buildJsonObject {
                put("service", "creality"); put("label", a.label); put("region", a.region)
                put("token", a.token); put("user_id", a.userId); put("device_uid", a.deviceUid)
            }
            is MarkforgedAccount -> buildJsonObject {
                put("service", "markforged"); put("label", a.label); put("access_key", a.accessKey); put("secret_key", a.secretKey)
            }
            is LanPrinter -> null
        }

        /** Decrypts a served offer and reads its accounts. */
        fun open(code: SignInCode, sealed: ByteArray): HandedOver {
            if (sealed.size < NONCE + TAG) throw HandoffException("The computer sent an incomplete answer.")
            val plain = try {
                val cipher = Cipher.getInstance("AES/GCM/NoPadding")
                cipher.init(Cipher.DECRYPT_MODE, SecretKeySpec(code.key, "AES"), GCMParameterSpec(TAG * 8, sealed, 0, NONCE))
                cipher.updateAAD(("unified-signin-v1:" + code.id).toByteArray())
                cipher.doFinal(sealed, NONCE, sealed.size - NONCE)
            } catch (e: AEADBadTagException) {
                throw HandoffException("The answer didn't match this code. Make a new code on the computer.", e)
            }
            try {
                return read(String(plain, Charsets.UTF_8))
            } finally {
                plain.fill(0)
            }
        }

        /** The payload: `{"v":1,"computer":"…","accounts":[{"service":"bambu",…},…]}`. Unknown services are skipped. */
        fun read(json: String): HandedOver {
            val root = parseJson(json) ?: throw HandoffException("The computer sent something this app can't read.")
            val accounts = root.arr("accounts").orEmpty().mapNotNull { a ->
                val label = a.str("label")
                when (a.str("service")) {
                    "bambu" -> BambuAccount(
                        id = "bambu-" + UUID.randomUUID(),
                        label = label ?: "Bambu Lab",
                        region = a.str("region") ?: "global",
                        accessToken = a.str("access_token") ?: return@mapNotNull null,
                        refreshToken = a.str("refresh_token").orEmpty(),
                        uid = a.str("user_id") ?: return@mapNotNull null,
                    )
                    "elegoo" -> ElegooAccount(
                        id = "elegoo-" + UUID.randomUUID(),
                        label = label ?: "Elegoo",
                        region = a.str("region") ?: "global",
                        accessToken = a.str("access_token") ?: return@mapNotNull null,
                        refreshToken = a.str("refresh_token").orEmpty(),
                        accessExpireMs = a.long("access_expire_ms") ?: 0,
                        userId = a.str("user_id") ?: return@mapNotNull null,
                    )
                    "creality" -> CrealityAccount(
                        id = "creality-" + UUID.randomUUID(),
                        label = label ?: "Creality Cloud",
                        region = a.str("region") ?: "global",
                        token = a.str("token") ?: return@mapNotNull null,
                        userId = a.str("user_id") ?: return@mapNotNull null,
                        deviceUid = a.str("device_uid") ?: return@mapNotNull null,
                    )
                    "markforged" -> MarkforgedAccount(
                        id = "markforged-" + UUID.randomUUID(),
                        label = label ?: "Markforged Eiger",
                        accessKey = a.str("access_key") ?: return@mapNotNull null,
                        secretKey = a.str("secret_key") ?: return@mapNotNull null,
                    )
                    else -> null
                }
            }
            return HandedOver(root.str("computer") ?: "your computer", accounts, takesAccounts = root.long("sync") == 1L)
        }

        private const val NONCE = 12
        private const val TAG = 16
    }
}

class HandoffException(message: String, cause: Throwable? = null) : IOException(message, cause)

/** The same account on another sign-in, so an import replaces it rather than listing it twice. */
fun Account.sameLogin(other: Account): Boolean = when {
    this is BambuAccount && other is BambuAccount -> uid == other.uid && region == other.region
    this is ElegooAccount && other is ElegooAccount -> userId == other.userId && region == other.region
    this is CrealityAccount && other is CrealityAccount -> userId == other.userId && region == other.region
    this is MarkforgedAccount && other is MarkforgedAccount -> accessKey == other.accessKey
    else -> false
}

/** This phone's service accounts the computer doesn't have, leaving out those whose sign-in ended ([expired] ids). */
fun accountsToSend(saved: List<Account>, onComputer: List<Account>, expired: Set<String>): List<Account> =
    saved.filter { a -> a !is LanPrinter && a.id !in expired && onComputer.none { it.sameLogin(a) } }

/** [incoming] with each account that is already saved taking over that saved account's id. */
fun mergeAccounts(saved: List<Account>, incoming: List<Account>): List<Account> = incoming.map { a ->
    val existing = saved.firstOrNull { it.sameLogin(a) } ?: return@map a
    when (a) {
        is BambuAccount -> a.copy(id = existing.id)
        is ElegooAccount -> a.copy(id = existing.id)
        is CrealityAccount -> a.copy(id = existing.id)
        is MarkforgedAccount -> a.copy(id = existing.id)
        else -> a
    }
}
