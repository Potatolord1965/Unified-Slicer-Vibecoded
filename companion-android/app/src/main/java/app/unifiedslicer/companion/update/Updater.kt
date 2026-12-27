package app.unifiedslicer.companion.update

import android.app.PendingIntent
import android.content.Context
import android.content.Intent
import android.content.pm.PackageInstaller
import android.os.Build
import androidx.core.content.pm.PackageInfoCompat
import app.unifiedslicer.companion.BuildConfig
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.withContext
import okhttp3.OkHttpClient
import okhttp3.Request
import org.json.JSONObject
import java.io.File
import java.security.MessageDigest

/** A build published on the companion-latest release (its version.json). */
data class UpdateInfo(val versionCode: Long, val versionName: String, val sha256: String)

sealed interface UpdateState {
    data object Idle : UpdateState
    data object Checking : UpdateState
    data object UpToDate : UpdateState
    data class Available(val info: UpdateInfo) : UpdateState
    data class Downloading(val info: UpdateInfo, val percent: Int) : UpdateState
    data class Ready(val info: UpdateInfo) : UpdateState
    data class Installing(val info: UpdateInfo) : UpdateState
    data class Failed(val message: String, val info: UpdateInfo?) : UpdateState
}

/**
 * Keeps the app current from the companion-latest GitHub release, which CI replaces on every
 * build of main. The APK is checked against the hash in version.json, then handed to Android's
 * package installer. Android asks the user to confirm the first update; from Android 12 on, later
 * updates of an app that installed itself can go through without asking.
 *
 * Only builds signed with the release key take part ([BuildConfig.UPDATES]): a test build is
 * signed with another key, so Android would refuse to install the release over it.
 */
class Updater(private val context: Context, private val http: OkHttpClient) {
    private val _state = MutableStateFlow<UpdateState>(UpdateState.Idle)
    val state: StateFlow<UpdateState> = _state.asStateFlow()
    private val prefs = context.getSharedPreferences("updates", Context.MODE_PRIVATE)
    private val apk get() = File(context.cacheDir, "update/UnifiedMonitor.apk")

    val enabled get() = BuildConfig.UPDATES

    val installedCode: Long
        get() = PackageInfoCompat.getLongVersionCode(context.packageManager.getPackageInfo(context.packageName, 0))

    /** Checks the release when the last check is older than [maxAgeMs]. Returns the newer build, if any. */
    suspend fun check(maxAgeMs: Long = 0): UpdateInfo? {
        if (!enabled) return null
        val busy = _state.value
        if (busy is UpdateState.Downloading || busy is UpdateState.Installing) return null
        val known = (busy as? UpdateState.Ready)?.info ?: (busy as? UpdateState.Available)?.info
        if (System.currentTimeMillis() - prefs.getLong("checked", 0) < maxAgeMs) return known
        _state.value = UpdateState.Checking
        return try {
            val info = withContext(Dispatchers.IO) { fetchInfo() }
            prefs.edit().putLong("checked", System.currentTimeMillis()).apply()
            if (info.versionCode <= installedCode) {
                apk.delete()
                _state.value = UpdateState.UpToDate
                null
            } else {
                _state.value = if (withContext(Dispatchers.IO) { hashOf(apk) } == info.sha256) UpdateState.Ready(info) else UpdateState.Available(info)
                info
            }
        } catch (e: Exception) {
            _state.value = UpdateState.Failed("Couldn't check for updates: ${e.message ?: "no connection"}", null)
            null
        }
    }

    /** Downloads [info]'s APK and checks its hash. True when it is ready to install. */
    suspend fun download(info: UpdateInfo): Boolean {
        if (withContext(Dispatchers.IO) { hashOf(apk) } == info.sha256) {
            _state.value = UpdateState.Ready(info)
            return true
        }
        _state.value = UpdateState.Downloading(info, 0)
        return try {
            withContext(Dispatchers.IO) {
                val part = File(apk.parentFile, "download.part")
                apk.parentFile?.mkdirs()
                http.newCall(Request.Builder().url("$BASE/UnifiedMonitor.apk").build()).execute().use { r ->
                    if (!r.isSuccessful) error("download failed (HTTP ${r.code})")
                    val body = r.body ?: error("empty download")
                    val total = body.contentLength()
                    var done = 0L
                    body.byteStream().use { input ->
                        part.outputStream().use { out ->
                            val buf = ByteArray(64 * 1024)
                            while (true) {
                                val n = input.read(buf)
                                if (n < 0) break
                                out.write(buf, 0, n)
                                done += n
                                if (total > 0) _state.value = UpdateState.Downloading(info, (done * 100 / total).toInt())
                            }
                        }
                    }
                }
                // A build of main can replace the release between reading version.json and the APK.
                if (hashOf(part) != info.sha256) {
                    part.delete()
                    error("the download didn't match the release. Try again in a few minutes")
                }
                if (!part.renameTo(apk)) error("couldn't save the update")
            }
            _state.value = UpdateState.Ready(info)
            true
        } catch (e: Exception) {
            _state.value = UpdateState.Failed("Update failed: ${e.message}", info)
            false
        }
    }

    /** Hands the downloaded APK to Android. The app closes and reopens updated. */
    suspend fun install(info: UpdateInfo) {
        if (!download(info)) return
        _state.value = UpdateState.Installing(info)
        try {
            withContext(Dispatchers.IO) {
                val installer = context.packageManager.packageInstaller
                val params = PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL).apply {
                    setAppPackageName(context.packageName)
                    if (Build.VERSION.SDK_INT >= 31) setRequireUserAction(PackageInstaller.SessionParams.USER_ACTION_NOT_REQUIRED)
                }
                val id = installer.createSession(params)
                installer.openSession(id).use { session ->
                    session.openWrite("UnifiedMonitor.apk", 0, apk.length()).use { out ->
                        apk.inputStream().use { it.copyTo(out) }
                        session.fsync(out)
                    }
                    val result = PendingIntent.getBroadcast(
                        context, id, Intent(context, UpdateReceiver::class.java),
                        PendingIntent.FLAG_UPDATE_CURRENT or (if (Build.VERSION.SDK_INT >= 31) PendingIntent.FLAG_MUTABLE else 0),
                    )
                    session.commit(result.intentSender)
                }
            }
        } catch (e: Exception) {
            _state.value = UpdateState.Failed("Couldn't install the update: ${e.message}", info)
        }
    }

    /** Called by [UpdateReceiver] when Android cancels or rejects the install. */
    internal fun installFailed(message: String?) {
        val info = (_state.value as? UpdateState.Installing)?.info
        _state.value = if (message == null && info != null) UpdateState.Ready(info)
        else UpdateState.Failed("Couldn't install the update${message?.let { ": $it" } ?: ""}", info)
    }

    private fun fetchInfo(): UpdateInfo =
        http.newCall(Request.Builder().url("$BASE/version.json").build()).execute().use { r ->
            if (!r.isSuccessful) error("HTTP ${r.code}")
            val json = JSONObject(r.body?.string() ?: error("empty reply"))
            UpdateInfo(json.getLong("versionCode"), json.getString("versionName"), json.getString("sha256").lowercase())
        }

    private fun hashOf(file: File): String? = if (!file.isFile) null else runCatching {
        val md = MessageDigest.getInstance("SHA-256")
        file.inputStream().use { input ->
            val buf = ByteArray(64 * 1024)
            while (true) {
                val n = input.read(buf)
                if (n < 0) break
                md.update(buf, 0, n)
            }
        }
        md.digest().joinToString("") { "%02x".format(it) }
    }.getOrNull()

    companion object {
        private const val BASE = "https://github.com/Potatolord1965/Unified-Slicer-Vibecoded/releases/download/companion-latest"
    }
}
