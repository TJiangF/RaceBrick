package com.example.navbridge

import android.content.Context
import androidx.test.core.app.ApplicationProvider
import okhttp3.mockwebserver.Dispatcher
import okhttp3.mockwebserver.MockResponse
import okhttp3.mockwebserver.MockWebServer
import okhttp3.mockwebserver.RecordedRequest
import org.json.JSONArray
import org.json.JSONObject
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class DeviceTrackImporterTest {
    private lateinit var server: MockWebServer
    private lateinit var base: String
    private var importedId: String? = null
    private var importedBytes: Int = 0
    private val transfers = ArrayList<String>()

    @Before
    fun setUp() {
        server = MockWebServer()
        server.dispatcher = object : Dispatcher() {
            override fun dispatch(request: RecordedRequest): MockResponse {
                val path = request.requestUrl?.encodedPath.orEmpty()
                val query = request.requestUrl?.encodedQuery.orEmpty()
                return when {
                    path == "/api/tracks" && request.method == "GET" -> MockResponse().setResponseCode(200).setBody(
                        """{"count":1,"tracks":[{"id":2,"name":"Existing","uuid":"existing-uuid","version":1,"revision_id":"rev"}]}""",
                    )
                    path == "/api/track/import" && request.method == "POST" -> {
                        importedId = Regex("(?:^|&)id=([^&]+)").find(query)?.groupValues?.get(1)
                        importedBytes = request.bodySize.toInt()
                        MockResponse().setResponseCode(200).setBody(
                            """{"ok":1,"id":$importedId,"uuid":"new-uuid","version":1,"revision_id":"rev-new"}""",
                        )
                    }
                    path == "/api/transfer" -> {
                        transfers += query
                        MockResponse().setResponseCode(200).setBody("{}")
                    }
                    else -> MockResponse().setResponseCode(404).setBody("{}")
                }
            }
        }
        server.start()
        base = server.url("/").toString().trimEnd('/')
    }

    @After
    fun tearDown() {
        server.shutdown()
    }

    private fun payload(uuid: String = "new-uuid"): JSONObject = JSONObject()
        .put("uuid", uuid)
        .put("name", "Imported")
        .put("geo", true)
        .put("length_m", 400.0)
        .put("width", 5.0)
        .put("start_width", 10.0)
        .put("start_f", 0.1)
        .put("reverse", false)
        .put("points", JSONArray().put(JSONArray().put(0.1).put(0.1)).put(JSONArray().put(0.9).put(0.1)).put(JSONArray().put(0.5).put(0.9)))
        .put("glat0", 31.2).put("glon0", 121.5).put("nscale", 0.01).put("nox", 0.0).put("noy", 0.0)

    @Test
    fun importsIntoFirstFreeSlotAndTogglesTransfer() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val result = DeviceTrackImporter.import(context, base, "dev1", payload())
        assertEquals(0, result.slot)
        assertEquals(false, result.updated)
        assertEquals("0", importedId)
        assertTrue(importedBytes > 0)
        assertTrue(transfers.any { it == "state=begin" })
        assertTrue(transfers.any { it == "state=end" })
    }

    @Test
    fun updatesExistingUuidInPlace() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val result = DeviceTrackImporter.import(context, base, "dev1", payload("existing-uuid"))
        assertEquals(2, result.slot)
        assertEquals(true, result.updated)
        assertEquals("2", importedId)
    }
}
