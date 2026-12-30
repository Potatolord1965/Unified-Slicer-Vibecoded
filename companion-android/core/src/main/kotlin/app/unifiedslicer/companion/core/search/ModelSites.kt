package app.unifiedslicer.companion.core.search

import app.unifiedslicer.companion.core.model.Brand
import app.unifiedslicer.companion.core.net.arr
import app.unifiedslicer.companion.core.net.bool
import app.unifiedslicer.companion.core.net.fetchJson
import app.unifiedslicer.companion.core.net.int
import app.unifiedslicer.companion.core.net.jsonBody
import app.unifiedslicer.companion.core.net.long
import app.unifiedslicer.companion.core.net.obj
import app.unifiedslicer.companion.core.net.str
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.buildJsonObject
import kotlinx.serialization.json.put
import kotlinx.serialization.json.putJsonObject
import okhttp3.HttpUrl
import okhttp3.HttpUrl.Companion.toHttpUrl
import okhttp3.OkHttpClient
import okhttp3.Request
import java.io.IOException

/** Model sites the app searches and opens in its own browser. [api] is the host their web search asks. */
enum class ModelSite(val title: String, val subtitle: String, val url: String, val brand: Brand, internal val api: String) {
    MAKERWORLD("MakerWorld", "Print hands the job to Bambu Handy", "https://makerworld.com/", Brand.BAMBU, "https://makerworld.com/"),
    PRINTABLES("Printables", "Download a sliced file to print it", "https://www.printables.com/", Brand.PRUSA, "https://api.printables.com/"),
    NEXPRINT("Nexprint", "Download a sliced file to print it", "https://www.nexprint.com/", Brand.ELEGOO, "https://www.nexprint.com/"),
    CREALITY("Creality Cloud", "Download a sliced file to print it", "https://www.crealitycloud.com/", Brand.CREALITY, "https://www.crealitycloud.com/"),
}

/** One model found on a site. */
data class ModelHit(
    val site: ModelSite,
    val id: String,
    val title: String,
    val author: String,
    /** The model's page on the site. */
    val url: String,
    /** The cover picture as uploaded, which can be several megabytes. */
    val image: String?,
    /** A small version of [image] made by the site. */
    val thumbnail: String?,
    val downloads: Long?,
) {
    val key: String get() = "${site.name}/$id"
}

data class ModelPage(val hits: List<ModelHit>, val more: Boolean)

internal const val PAGE_SIZE = 20

private const val PRINTABLES_QUERY =
    "query SearchModels(\$query: String!, \$limit: Int, \$offset: Int, \$ordering: SearchChoicesEnum) { " +
        "result: searchPrints2(query: \$query, printType: print, limit: \$limit, offset: \$offset, ordering: \$ordering) { " +
        "totalCount items { id name slug downloadCount nsfw user { publicUsername } image { filePath } } } }"

/**
 * One page (from 0) of [site]'s results for [query], from the public search its own web page
 * uses; none of them needs an account. Models the site marks as adult are left out.
 */
suspend fun OkHttpClient.searchModels(site: ModelSite, query: String, page: Int, api: HttpUrl = site.api.toHttpUrl()): ModelPage = when (site) {
    ModelSite.MAKERWORLD -> {
        val url = api.newBuilder().addPathSegments("api/v1/search-service/select/design2")
            .addQueryParameter("keyword", query)
            .addQueryParameter("limit", "$PAGE_SIZE")
            .addQueryParameter("offset", "${page * PAGE_SIZE}")
            .addQueryParameter("orderBy", "score")
            .addQueryParameter("designType", "0")
            .build()
        val d = ask(Request.Builder().url(url).build())
        page(d.arr("hits"), page, d.int("total")) { m ->
            val id = m.str("id") ?: return@page null
            val cover = m.str("cover")
            ModelHit(
                site, id, m.str("titleTranslated") ?: m.str("title") ?: return@page null, m.obj("designCreator").str("name").orEmpty(),
                "https://makerworld.com/en/models/$id", cover, ossThumbnail(cover), m.long("downloadCount"),
            ).takeUnless { m.bool("nsfw") == true }
        }
    }
    ModelSite.PRINTABLES -> {
        val body = buildJsonObject {
            put("operationName", "SearchModels")
            put("query", PRINTABLES_QUERY)
            putJsonObject("variables") {
                put("query", query)
                put("limit", PAGE_SIZE)
                put("offset", page * PAGE_SIZE)
                put("ordering", "best_match")
            }
        }
        // GraphQL reports errors in a 200 reply, without the result.
        val d = ask(Request.Builder().url(api.newBuilder().addPathSegments("graphql/").build()).post(jsonBody(body)).build()).obj("data").obj("result")
        page(d.arr("items"), page, d.int("totalCount")) { m ->
            val id = m.str("id") ?: return@page null
            val file = m.obj("image").str("filePath")
            ModelHit(
                site, id, m.str("name") ?: return@page null, m.obj("user").str("publicUsername").orEmpty(),
                "https://www.printables.com/model/$id" + m.str("slug")?.let { "-$it" }.orEmpty(),
                file?.let { "https://media.printables.com/$it" }, file?.let(::printablesThumbnail), m.long("downloadCount"),
            ).takeUnless { m.bool("nsfw") == true }
        }
    }
    ModelSite.NEXPRINT -> {
        val url = api.newBuilder().addPathSegments("gateway/api/v1/model-library-server/model-base-info/search")
            .addQueryParameter("keyword", query)
            .addQueryParameter("pageNo", "${page + 1}")
            .addQueryParameter("pageSize", "$PAGE_SIZE")
            .build()
        val d = ask(Request.Builder().url(url).build()).obj("data").obj("pageResult")
        page(d.arr("list"), page, d.int("total")) { m ->
            val id = m.str("modelId") ?: return@page null
            val cover = m.str("coverImgUrl")
            ModelHit(
                site, id, m.obj("modelNameTranslateMap").str("en") ?: m.str("modelName") ?: return@page null, m.str("authorName").orEmpty(),
                "https://www.nexprint.com/en/models/$id", cover, ossThumbnail(cover), m.obj("statistics").long("staticsModelDownloadCount"),
            ).takeUnless { m.bool("nsfw") == true }
        }
    }
    ModelSite.CREALITY -> {
        val body = buildJsonObject {
            put("keyword", query)
            put("page", page + 1)
            put("pageSize", PAGE_SIZE)
        }
        val url = api.newBuilder().addPathSegments("api/cxy/smart_search/v1/model").build()
        // Language 0 is English; without it many names come back in the language they were uploaded in.
        val d = ask(Request.Builder().url(url).header("__CXY_OS_LANG_", "0").post(jsonBody(body)).build()).obj("result")
        page(d.arr("list"), page, d.int("count")) { m ->
            val id = m.str("id") ?: return@page null
            val cover = listOf("pcCovers", "covers").firstNotNullOfOrNull { (m.arr(it)?.firstOrNull()).str("url") }
            ModelHit(
                site, id, m.str("groupName") ?: return@page null, m.obj("userInfo").str("nickName").orEmpty(),
                "https://www.crealitycloud.com/model-detail/" + (m.str("urlAlias") ?: id), cover, ossThumbnail(cover), m.long("downloadCount"),
            ).takeIf { m.str("maturityRating") in setOf(null, "general") }
        }
    }
}

private suspend fun OkHttpClient.ask(request: Request): JsonElement = fetchJson(request, authErrors = false)

private fun page(items: List<JsonElement>?, page: Int, total: Int?, read: (JsonObject) -> ModelHit?): ModelPage {
    // No list at all means the site changed its reply or refused: an error, not "nothing found".
    if (items == null) {
        if (total == 0) return ModelPage(emptyList(), false)
        throw IOException("Unexpected reply")
    }
    return ModelPage(items.mapNotNull { (it as? JsonObject)?.let(read) }, items.isNotEmpty() && (page + 1) * PAGE_SIZE < (total ?: 0))
}

/** MakerWorld, Nexprint and Creality keep pictures on Alibaba OSS, which resizes on request; their pages ask the same way. */
private fun ossThumbnail(url: String?): String? = url?.let { it.substringBefore('?') + "?x-oss-process=image/resize,w_400/format,webp" }

/** "a/b/photo.jpg" becomes "a/b/thumbs/inside/320x240/jpg/photo.webp". */
private fun printablesThumbnail(path: String): String {
    val name = path.substringAfterLast('/')
    return "https://media.printables.com/${path.substringBeforeLast('/')}/thumbs/inside/320x240/" +
        "${name.substringAfterLast('.').lowercase()}/${name.substringBeforeLast('.')}.webp"
}
