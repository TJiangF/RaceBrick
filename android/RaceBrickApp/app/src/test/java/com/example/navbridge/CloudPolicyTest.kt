package com.example.navbridge

import android.content.Context
import androidx.test.core.app.ApplicationProvider
import org.json.JSONArray
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.io.File

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [34])
class CloudPolicyTest {
    @Test
    fun cloudSnapshotCacheRoundTripAndSummary() {
        val context = ApplicationProvider.getApplicationContext<Context>()
        val snapshot = JSONObject()
            .put("revision", 12)
            .put("data_version", 7)
            .put("tracks", JSONArray().put(JSONObject()
                .put("local_id", 1)
                .put("track_uuid", "t-1")
                .put("payload", JSONObject().put("name", "Kart").put("points", JSONArray()))))
            .put("sessions", JSONArray().put(JSONObject()
                .put("local_slot", 3)
                .put("payload", JSONObject().put("session_uuid", "s-3"))
                .put("summary", JSONObject().put("laps", JSONArray()))))
            .put("logs", JSONArray())
        LocalCache.selectUid(context, "esp32s3-774ED0")
        LocalCache.saveCloudSnapshot(context, "esp32s3-774ED0", snapshot, 7)
        assertTrue(LocalCache.hasCache(context))
        assertEquals("esp32s3-774ED0", LocalCache.uid(context))
        assertEquals(7, LocalCache.dataVersion(context))
        val loaded = LocalCache.loadSnapshot(context)
        assertNotNull(loaded)
        assertEquals("Kart", loaded!!.getJSONArray("tracks").getJSONObject(0)
            .getJSONObject("payload").getString("name"))
        val summary = LocalCache.summary(context)
        assertNotNull(summary)
        assertEquals(1, summary!!.tracks)
        assertEquals(1, summary.sessions)
        assertEquals(0, summary.logs)
    }

    @Test
    fun normalUiPathsUseNoDeviceHttpOrPhoneRelayUpload() {
        val dir = findSourceDir()
        val normalFiles = listOf(
            "MainActivity.kt",
            "RaceActivity.kt",
            "SyncActivity.kt",
            "LibraryTracksActivity.kt",
            "PublicTracksActivity.kt",
            "SharingActivity.kt",
            "SettingsActivity.kt",
            "CloudLoginActivity.kt",
            "CloudSyncManager.kt",
            "WifiSetupDialog.kt",
        )
        val forbidden = listOf(
            "RaceApi.",
            "CloudSyncManager.sync",
            "uploadCachedLocal",
            "HotspotDiscovery",
            "WifiDirectConnector",
            "DeviceTrackImporter",
            "DeviceSyncManager",
            "DeviceSnapshot",
            "FontGlyphSync",
            "SatelliteUploadCache",
            "LocalCloudBackup",
            "applyCloudTracks",
            "/api/phone/v1/devices/",
        )
        for (name in normalFiles) {
            val text = File(dir, name).readText()
            for (bad in forbidden) {
                assertFalse("$name must not use $bad", text.contains(bad))
            }
        }
        val cloudClient = File(dir, "CloudClient.kt").readText()
        assertTrue(cloudClient.contains("/api/platform/bind"))
        assertTrue(cloudClient.contains("fun bind("))
    }

    private fun findSourceDir(): File {
        var d: File? = File("").absoluteFile
        while (d != null) {
            val a = File(d, "app/src/main/java/com/example/navbridge")
            if (a.isDirectory) return a
            val b = File(d, "src/main/java/com/example/navbridge")
            if (b.isDirectory) return b
            d = d.parentFile
        }
        error("Cannot locate com/example/navbridge source directory")
    }
}
