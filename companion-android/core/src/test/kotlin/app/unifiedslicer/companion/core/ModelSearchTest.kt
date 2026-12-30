package app.unifiedslicer.companion.core

import app.unifiedslicer.companion.core.net.defaultHttpClient
import app.unifiedslicer.companion.core.search.ModelHit
import app.unifiedslicer.companion.core.search.ModelPage
import app.unifiedslicer.companion.core.search.ModelSearch
import app.unifiedslicer.companion.core.search.ModelSite
import app.unifiedslicer.companion.core.search.searchModels
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.ExperimentalCoroutinesApi
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.test.runCurrent
import kotlinx.coroutines.test.runTest
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import okhttp3.mockwebserver.RecordedRequest
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.IOException

@OptIn(ExperimentalCoroutinesApi::class)
class ModelSearchTest {
    /** Asks [site] through a server answering [reply]. The replies are cut from real ones (2026-12-30). */
    private fun ask(site: ModelSite, page: Int, reply: String): Pair<ModelPage, RecordedRequest> = MockWebServer().use { server ->
        server.enqueue(MockResponse().setBody(reply))
        val got = runBlocking { defaultHttpClient().searchModels(site, "phone stand", page, server.url("/")) }
        got to server.takeRequest()
    }

    @Test fun makerWorld() {
        val (page, req) = ask(ModelSite.MAKERWORLD, 1, """{"total":2713,"hits":[
            {"id":40146,"title":"Benchy","titleTranslated":"","cover":"https://makerworld.bblmw.com/a/b.jpg","downloadCount":547230,"designCreator":{"name":"Bambu Lab"},"nsfw":false},
            {"id":2488638,"title":"Benchy Original (acabados perfectos)","titleTranslated":"Benchy Original (perfect finishes)","cover":"","designCreator":{},"nsfw":false},
            {"id":3,"title":"Adult","nsfw":true}]}""")
        assertEquals("/api/v1/search-service/select/design2?keyword=phone%20stand&limit=20&offset=20&orderBy=score&designType=0", req.path)
        assertTrue(page.more)
        assertEquals(
            ModelHit(ModelSite.MAKERWORLD, "40146", "Benchy", "Bambu Lab", "https://makerworld.com/en/models/40146", "https://makerworld.bblmw.com/a/b.jpg",
                "https://makerworld.bblmw.com/a/b.jpg?x-oss-process=image/resize,w_400/format,webp", 547230),
            page.hits[0],
        )
        assertEquals(listOf("40146", "2488638"), page.hits.map { it.id })
        assertEquals("Benchy Original (perfect finishes)", page.hits[1].title)
        assertNull(page.hits[1].thumbnail)
    }

    @Test fun printables() {
        val (page, req) = ask(ModelSite.PRINTABLES, 0, """{"data":{"result":{"totalCount":1,"items":[{"id":"3161","name":"3D BENCHY","slug":"3d-benchy",
            "downloadCount":624497,"nsfw":false,"user":{"publicUsername":"Prusa Research"},"image":{"filePath":"media/prints/3161/images/20206_x/benchy.JPG"}}]}}}""")
        assertEquals("/graphql/", req.path)
        assertTrue(req.body.readUtf8().contains(""""variables":{"query":"phone stand","limit":20,"offset":0"""))
        assertFalse(page.more)
        val hit = page.hits.single()
        assertEquals("https://www.printables.com/model/3161-3d-benchy", hit.url)
        assertEquals("https://media.printables.com/media/prints/3161/images/20206_x/benchy.JPG", hit.image)
        assertEquals("https://media.printables.com/media/prints/3161/images/20206_x/thumbs/inside/320x240/jpg/benchy.webp", hit.thumbnail)
    }

    @Test fun nexprint() {
        val (page, req) = ask(ModelSite.NEXPRINT, 1, """{"code":0,"data":{"pageResult":{"total":45,"list":[{"id":"1909546685735006208","modelId":"G3358114",
            "modelName":"小船","modelNameTranslateMap":{"en":"3D Benchy"},"coverImgUrl":"https://np.nexprint.com/images/a.png","authorName":"Elegoo Lab","nsfw":false,
            "statistics":{"staticsModelDownloadCount":8438}}]}}}""")
        assertEquals("/gateway/api/v1/model-library-server/model-base-info/search?keyword=phone%20stand&pageNo=2&pageSize=20", req.path)
        assertTrue(page.more)
        val hit = page.hits.single()
        assertEquals(listOf("3D Benchy", "Elegoo Lab", "https://www.nexprint.com/en/models/G3358114"), listOf(hit.title, hit.author, hit.url))
        assertEquals(8438L, hit.downloads)
    }

    @Test fun creality() {
        val (page, req) = ask(ModelSite.CREALITY, 0, """{"code":0,"result":{"count":3,"list":[
            {"id":"6ae1","groupName":"Artistic Little Boat","urlAlias":"barchetta-artistica","maturityRating":"general","pcCovers":[{"url":"https://pic2-cdn.creality.com/p.webp"}],"covers":[{"url":"https://pic2-cdn.creality.com/c.webp"}],"userInfo":{"nickName":"MECH3D"},"downloadCount":153},
            {"id":"6a53","groupName":"Knitted Benchy","urlAlias":"","maturityRating":"","pcCovers":[],"covers":[{"url":"https://pic2-cdn.creality.com/c.webp"}]},
            {"id":"6a54","groupName":"Adult","maturityRating":"mature"}]}}""")
        assertEquals("/api/cxy/smart_search/v1/model", req.path)
        assertEquals("0", req.getHeader("__CXY_OS_LANG_"))
        assertEquals("""{"keyword":"phone stand","page":1,"pageSize":20}""", req.body.readUtf8())
        assertEquals(listOf("https://www.crealitycloud.com/model-detail/barchetta-artistica", "https://www.crealitycloud.com/model-detail/6a53"), page.hits.map { it.url })
        assertEquals(listOf("https://pic2-cdn.creality.com/p.webp", "https://pic2-cdn.creality.com/c.webp"), page.hits.map { it.image })
    }

    @Test fun aRefusalIsAnErrorNotAnEmptyResult() {
        val refused = runCatching { ask(ModelSite.NEXPRINT, 0, """{"code":1003002026,"data":null,"msg":"no"}""") }
        assertTrue(refused.exceptionOrNull() is IOException)
        assertEquals(ModelPage(emptyList(), false), ask(ModelSite.CREALITY, 0, """{"code":0,"result":{"count":0,"list":null}}""").first)
    }

    private fun hit(site: ModelSite, id: String) = ModelHit(site, id, id, "", "https://x/$id", null, null, null)

    @Test fun mixesSitesAndPagesOn() = runTest {
        val asked = mutableListOf<Pair<ModelSite, Int>>()
        val search = ModelSearch(backgroundScope) { site, _, page ->
            asked += site to page
            when (site) {
                // The second page repeats a model of the first, as happens when a list shifts between requests.
                ModelSite.MAKERWORLD -> ModelPage(listOf(hit(site, "m1"), hit(site, "m${page + 2}")), page == 0)
                ModelSite.PRINTABLES -> ModelPage(listOf(hit(site, "p1")), false)
                else -> ModelPage(emptyList(), false)
            }
        }
        search.search("  boat ")
        assertTrue(search.state.value!!.loading)
        runCurrent()
        assertEquals("boat", search.state.value!!.query)
        assertEquals(listOf("m1", "p1", "m2"), search.state.value!!.hits.map { it.id })
        asked.clear()
        search.more(null)
        runCurrent()
        assertEquals(listOf(ModelSite.MAKERWORLD to 1), asked)
        assertEquals(listOf("m1", "p1", "m2", "m3"), search.state.value!!.hits.map { it.id })
        asked.clear()
        search.more(null)
        runCurrent()
        assertTrue(asked.isEmpty())
    }

    @Test fun aFailedSiteWaitsForRetry() = runTest {
        var down = true
        val search = ModelSearch(backgroundScope) { site, _, _ ->
            if (site == ModelSite.CREALITY && down) throw IOException("down")
            ModelPage(listOf(hit(site, "1")), false)
        }
        search.search("boat")
        runCurrent()
        assertEquals(setOf(ModelSite.CREALITY), search.state.value!!.failed)
        assertEquals(3, search.state.value!!.hits.size)
        assertTrue(search.state.value!!.loadable(null).isEmpty())
        down = false
        search.retry()
        runCurrent()
        assertTrue(search.state.value!!.failed.isEmpty())
        assertEquals(4, search.state.value!!.hits.size)
    }

    @Test fun aNewSearchDropsTheOldOne() = runTest {
        val slow = CompletableDeferred<Unit>()
        val search = ModelSearch(backgroundScope) { site, query, _ ->
            if (query == "old") slow.await()
            ModelPage(listOf(hit(site, query)), false)
        }
        search.search("old")
        runCurrent()
        // Twice, as from a double tap on the keyboard's search key.
        search.search("new")
        search.search("new")
        runCurrent()
        assertFalse(search.state.value!!.loading)
        slow.complete(Unit)
        runCurrent()
        assertEquals(setOf("new"), search.state.value!!.hits.map { it.id }.toSet())
        search.clear()
        runCurrent()
        assertNull(search.state.value)
    }
}
