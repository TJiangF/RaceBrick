package com.example.navbridge

import android.util.Base64
import org.json.JSONArray
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.charset.StandardCharsets
import java.util.zip.GZIPOutputStream

object LocalCloudBackup {
    data class RestoreResult(
        val tracks: Int,
        val sessions: Int,
    )

    fun restore(db: SyncLocalDb, uid: String, token: String): RestoreResult {
        val snap = CloudApi().snapshot(uid, token)
        val tracksOut = JSONArray()
        var tracks = 0
        snap.optJSONArray("tracks")?.let { arr ->
            for (i in 0 until arr.length()) {
                val t = arr.optJSONObject(i) ?: continue
                val payload = t.optJSONObject("payload") ?: continue
                if (!payload.has("uuid")) payload.put("uuid", t.optString("track_uuid", ""))
                if (!payload.has("version")) payload.put("version", t.optInt("version", 1))
                if (!payload.has("revision_id")) payload.put("revision_id", t.optString("revision_id", ""))
                tracksOut.put(JSONObject()
                    .put("local_id", t.optInt("local_id", -1))
                    .put("payload", payload))
                tracks++
            }
        }
        val sessionsOut = JSONArray()
        var sessions = 0
        snap.optJSONArray("sessions")?.let { arr ->
            for (i in 0 until arr.length()) {
                val s = arr.optJSONObject(i) ?: continue
                val payload = s.optJSONObject("payload") ?: continue
                val item = JSONObject()
                    .put("local_slot", s.optInt("local_slot", payload.optInt("slot", -1)))
                    .put("payload", payload)
                val csv = s.optString("csv", "")
                if (csv.isNotBlank()) {
                    val compressed = ByteArrayOutputStream()
                    GZIPOutputStream(compressed).use { it.write(csv.toByteArray(StandardCharsets.UTF_8)) }
                    item.put("csv_gzip_b64",
                        Base64.encodeToString(compressed.toByteArray(), Base64.NO_WRAP))
                }
                sessionsOut.put(item)
                sessions++
            }
        }
        val body = JSONObject()
            .put("tracks", tracksOut)
            .put("sessions", sessionsOut)
            .put("logs", JSONArray())
        db.importDeviceSnapshot(uid, body, replace = false)
        return RestoreResult(tracks, sessions)
    }

    fun restoreSnapshot(db: SyncLocalDb, uid: String, snapshot: JSONObject): RestoreResult {
        val tracksOut = JSONArray()
        var tracks = 0
        snapshot.optJSONArray("tracks")?.let { arr ->
            for (i in 0 until arr.length()) {
                val t = arr.optJSONObject(i) ?: continue
                val payload = t.optJSONObject("payload") ?: continue
                tracksOut.put(JSONObject()
                    .put("local_id", t.optInt("local_id", -1))
                    .put("payload", payload))
                tracks++
            }
        }
        val sessionsOut = JSONArray()
        var sessions = 0
        snapshot.optJSONArray("sessions")?.let { arr ->
            for (i in 0 until arr.length()) {
                val s = arr.optJSONObject(i) ?: continue
                val payload = s.optJSONObject("payload") ?: continue
                val item = JSONObject()
                    .put("local_slot", s.optInt("local_slot", payload.optInt("slot", -1)))
                    .put("payload", payload)
                val gz = s.optString("csv_gzip_b64", "")
                if (gz.isNotBlank()) {
                    item.put("csv_gzip_b64", gz)
                } else {
                    val csv = s.optString("csv", "")
                    if (csv.isNotBlank()) {
                        val compressed = ByteArrayOutputStream()
                        GZIPOutputStream(compressed).use { it.write(csv.toByteArray(StandardCharsets.UTF_8)) }
                        item.put("csv_gzip_b64",
                            Base64.encodeToString(compressed.toByteArray(), Base64.NO_WRAP))
                    }
                }
                sessionsOut.put(item)
                sessions++
            }
        }
        db.importDeviceSnapshot(uid, JSONObject()
            .put("tracks", tracksOut)
            .put("sessions", sessionsOut)
            .put("logs", JSONArray()), replace = false)
        return RestoreResult(tracks, sessions)
    }
}
