package com.example.navbridge

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import java.io.BufferedInputStream
import java.io.ByteArrayOutputStream
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.nio.charset.StandardCharsets

object CloudStore {
    private const val PREFS = "race_cloud"
    private const val KEY_TOKEN = "token"
    private const val KEY_USER = "user"

    private fun prefs(context: Context) =
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    fun token(context: Context): String? =
        prefs(context).getString(KEY_TOKEN, null)?.takeIf { it.isNotBlank() }

    fun username(context: Context): String =
        prefs(context).getString(KEY_USER, "").orEmpty()

    fun save(context: Context, token: String, username: String) {
        prefs(context).edit().putString(KEY_TOKEN, token).putString(KEY_USER, username).apply()
    }

    fun clear(context: Context) {
        prefs(context).edit().clear().apply()
    }

    fun lastRevision(context: Context, uid: String): Int =
        prefs(context).getInt("rev_$uid", 0)

    fun saveRevision(context: Context, uid: String, revision: Int) {
        prefs(context).edit().putInt("rev_$uid", revision).apply()
    }

    fun lastSyncAt(context: Context, uid: String): Long =
        prefs(context).getLong("sync_at_$uid", 0L)

    fun lastSyncBytes(context: Context, uid: String): Long =
        prefs(context).getLong("sync_bytes_$uid", 0L)

    fun saveLastSync(context: Context, uid: String, at: Long, bytes: Long) {
        prefs(context).edit()
            .putLong("sync_at_$uid", at)
            .putLong("sync_bytes_$uid", bytes)
            .apply()
    }

    fun lastReminder(context: Context, uid: String): Long =
        prefs(context).getLong("reminder_at_$uid", 0L)

    fun saveReminder(context: Context, uid: String, at: Long) {
        prefs(context).edit().putLong("reminder_at_$uid", at).apply()
    }
}

data class CloudAccount(val username: String, val token: String, val admin: Boolean)

data class CloudDeviceState(
    val revision: Int,
    val dataVersion: Int,
    val tracks: Int,
    val sessions: Int,
    val logs: Int,
    val history: JSONArray,
)

data class PublicTrackSummary(
    val publicId: String,
    val trackUuid: String,
    val name: String,
    val geo: Boolean,
    val lengthM: Double,
    val updatedAt: Long,
)

data class PublicTracksPage(val tracks: List<PublicTrackSummary>, val nextCursor: String?)

data class PublicTrack(
    val publicId: String,
    val trackUuid: String,
    val name: String,
    val payload: JSONObject,
)

data class PublicLeaderboardEntry(
    val rank: Int,
    val driver: String,
    val lapNumber: Int,
    val lapTimeMs: Long,
    val updatedAt: Long,
    val vehicle: Int = -1,
)

data class PublicLeaderboardPage(
    val entries: List<PublicLeaderboardEntry>,
    val nextCursor: String?,
)

data class SharingTrack(
    val trackUuid: String,
    val localId: Int,
    val name: String,
    val isPublic: Boolean,
    val publicId: String?,
)

data class SharingSession(
    val sessionUuid: String,
    val localSlot: Int,
    val trackUuid: String = "",
    val trackName: String,
    val startEpoch: Long = 0L,
    val lapCount: Int = 0,
    val lapsPublic: Boolean,
    val rawPublic: Boolean,
    val publicId: String?,
    val vehicle: Int = -1,
)

data class ShareSessionChoice(
    val sessionUuid: String,
    val lapsPublic: Boolean = true,
    val rawPublic: Boolean = false,
    val vehicle: Int = -1,
)

data class DeviceSharing(val tracks: List<SharingTrack>, val sessions: List<SharingSession>)

data class PublicRawSession(
    val sessionPublicId: String,
    val driver: String,
    val lapCount: Int,
    val bestTime: Double?,
    val rawPublic: Boolean,
    val updatedAt: Long,
    val vehicle: Int = -1,
)
data class LibraryTrack(
    val trackUuid: String,
    val name: String,
    val version: Int,
    val publicId: String?,
    val isPublic: Boolean,
    val updatedAt: Long,
    val payload: JSONObject,
    val source: String = "library",
    val deviceUid: String = "",
    val localId: Int = -1,
)

data class LibraryImportResult(val exists: Boolean, val track: LibraryTrack)

class CloudApi {
    companion object {
        const val BASE_URL = "https://racebrick.tfworks.cn"
    }

    fun login(username: String, password: String): CloudAccount =
        auth("/api/platform/login", username, password)

    fun register(username: String, password: String): CloudAccount =
        auth("/api/platform/register", username, password)

    private fun auth(path: String, username: String, password: String): CloudAccount {
        val body = JSONObject().put("username", username).put("password", password)
        val o = request("POST", path, null, body.toString().toByteArray(StandardCharsets.UTF_8))
        val user = o.optJSONObject("user") ?: JSONObject()
        return CloudAccount(
            username = user.optString("username", username),
            token = o.optString("token", ""),
            admin = user.optString("role", "") == "admin",
        )
    }

    /** Bind a RaceBrick device UID to the currently logged-in account. */
    fun bind(uid: String, token: String): JSONObject {
        val body = JSONObject().put("device_uid", uid.trim())
        return request(
            "POST",
            "/api/platform/bind",
            token,
            body.toString().toByteArray(StandardCharsets.UTF_8),
        )
    }

    fun state(uid: String, token: String): CloudDeviceState {
        val o = request("GET", "/api/phone/v1/devices/${path(uid)}/state", token, null)
        return CloudDeviceState(
            revision = o.optInt("revision", 0),
            dataVersion = o.optInt("data_version", 0),
            tracks = o.optInt("tracks", 0),
            sessions = o.optInt("sessions", 0),
            logs = o.optInt("logs", 0),
            history = o.optJSONArray("history") ?: JSONArray(),
        )
    }

    fun snapshot(uid: String, token: String): JSONObject =
        request("GET", "/api/phone/v1/devices/${path(uid)}/snapshot", token, null)

    fun deviceManifest(uid: String, token: String): JSONObject =
        request("GET", "/api/v2/devices/${path(uid)}/manifest", token, null)

    fun changes(uid: String, since: Int, token: String): JSONObject =
        request("GET", "/api/phone/v1/devices/${path(uid)}/changes?since=$since", token, null)

    fun history(uid: String, token: String): JSONArray =
        request("GET", "/api/phone/v1/devices/${path(uid)}/history", token, null)
            .optJSONArray("history") ?: JSONArray()

    fun historyDetail(uid: String, historyId: Int, token: String): JSONObject =
        request("GET", "/api/platform/devices/${path(uid)}/sync-history/$historyId", token, null)

    fun publicTracks(limit: Int = 20, cursor: String? = null): PublicTracksPage {
        val q = buildString {
            append("/api/public/v1/tracks?limit=").append(limit.coerceIn(1, 50))
            if (!cursor.isNullOrBlank()) append("&cursor=").append(URLEncoder.encode(cursor, "UTF-8"))
        }
        val o = request("GET", q, null, null)
        val arr = o.optJSONArray("tracks") ?: JSONArray()
        val out = ArrayList<PublicTrackSummary>(arr.length())
        for (i in 0 until arr.length()) {
            val t = arr.optJSONObject(i) ?: continue
            out += PublicTrackSummary(
                publicId = t.optString("public_id", ""),
                trackUuid = t.optString("track_uuid", ""),
                name = t.optString("name", ""),
                geo = t.optBoolean("geo", false),
                lengthM = t.optDouble("length_m", 0.0),
                updatedAt = t.optLong("updated_at", 0L),
            )
        }
        return PublicTracksPage(out, o.optString("next_cursor", "").ifBlank { null })
    }

    fun publicTrack(publicId: String): PublicTrack {
        val path = "/api/public/v1/tracks/" + URLEncoder.encode(publicId, "UTF-8")
        val o = request("GET", path, null, null)
        val t = o.optJSONObject("track") ?: throw IllegalStateException("公开赛道响应为空")
        val payload = JSONObject()
        for (k in arrayOf(
            "name", "geo", "length_m", "width", "start_width", "start_f",
            "start_offset", "reverse", "sections", "points", "glat0", "glon0",
            "nscale", "nox", "noy",
        )) {
            if (t.has(k)) payload.put(k, t.opt(k))
        }
        val uuid = t.optString("track_uuid", "")
        payload.put("uuid", uuid)
        payload.put("id", 0)
        payload.put("version", 1)
        return PublicTrack(
            publicId = t.optString("public_id", publicId),
            trackUuid = uuid,
            name = t.optString("name", ""),
            payload = payload,
        )
    }

    fun publicLeaderboard(
        publicId: String,
        limit: Int = 20,
        cursor: String? = null,
    ): PublicLeaderboardPage {
        val q = buildString {
            append("/api/public/v1/tracks/")
            append(URLEncoder.encode(publicId, "UTF-8"))
            append("/leaderboard?limit=").append(limit.coerceIn(1, 50))
            if (!cursor.isNullOrBlank()) append("&cursor=").append(URLEncoder.encode(cursor, "UTF-8"))
        }
        val o = request("GET", q, null, null)
        val arr = o.optJSONArray("entries") ?: JSONArray()
        val out = ArrayList<PublicLeaderboardEntry>(arr.length())
        for (i in 0 until arr.length()) {
            val e = arr.optJSONObject(i) ?: continue
            out += PublicLeaderboardEntry(
                rank = e.optInt("rank", i + 1),
                driver = e.optString("driver", "匿名车手"),
                lapNumber = e.optInt("lap_number", 0),
                lapTimeMs = e.optLong("lap_time_ms", 0L),
                updatedAt = e.optLong("updated_at", 0L),
                vehicle = e.optInt("vehicle", -1),
            )
        }
        return PublicLeaderboardPage(out, o.optString("next_cursor", "").ifBlank { null })
    }

    fun deviceSharing(uid: String, token: String): DeviceSharing {
        val o = request("GET", "/api/platform/devices/${path(uid)}/sharing", token, null)
        val tracks = ArrayList<SharingTrack>()
        val ta = o.optJSONArray("tracks") ?: JSONArray()
        for (i in 0 until ta.length()) {
            val t = ta.optJSONObject(i) ?: continue
            tracks += SharingTrack(
                trackUuid = t.optString("track_uuid", ""),
                localId = t.optInt("local_id", -1),
                name = t.optString("name", ""),
                isPublic = t.optBoolean("is_public", false),
                publicId = t.optString("public_id", "").ifBlank { null },
            )
        }
        val sessions = ArrayList<SharingSession>()
        val sa = o.optJSONArray("sessions") ?: JSONArray()
        for (i in 0 until sa.length()) {
            val s = sa.optJSONObject(i) ?: continue
            sessions += SharingSession(
                sessionUuid = s.optString("session_uuid", ""),
                localSlot = s.optInt("local_slot", -1),
                trackUuid = s.optString("track_uuid", ""),
                trackName = s.optString("track_name", ""),
                startEpoch = s.optLong("start_epoch", 0L),
                lapCount = s.optInt("lap_count", 0),
                lapsPublic = s.optBoolean("laps_public", false),
                rawPublic = s.optBoolean("raw_public", false),
                publicId = s.optString("public_id", "").ifBlank { null },
                vehicle = s.optInt("vehicle", -1),
            )
        }
        return DeviceSharing(tracks, sessions)
    }

    fun setTrackSharing(uid: String, trackUuid: String, public: Boolean, token: String) {
        val body = JSONObject().put("public", public)
        request("PATCH", "/api/platform/devices/${path(uid)}/tracks/${URLEncoder.encode(trackUuid, "UTF-8")}/sharing",
            token, body.toString().toByteArray(StandardCharsets.UTF_8))
    }

    fun shareTrackWithSessions(
        uid: String,
        trackUuid: String,
        public: Boolean,
        sessions: List<ShareSessionChoice>,
        replaceSessions: Boolean,
        token: String,
    ): JSONObject {
        val arr = JSONArray()
        for (choice in sessions) {
            arr.put(JSONObject()
                .put("session_uuid", choice.sessionUuid)
                .put("laps_public", choice.lapsPublic)
                .put("raw_public", choice.rawPublic)
                .put("vehicle", choice.vehicle))
        }
        val body = JSONObject()
            .put("public", public)
            .put("replace_sessions", replaceSessions)
            .put("sessions", arr)
        return request(
            "POST",
            "/api/platform/devices/${path(uid)}/tracks/${URLEncoder.encode(trackUuid, "UTF-8")}/share",
            token,
            body.toString().toByteArray(StandardCharsets.UTF_8),
        )
    }

    fun setSessionSharing(
        uid: String,
        sessionUuid: String,
        lapsPublic: Boolean?,
        rawPublic: Boolean?,
        token: String,
    ) {
        val body = JSONObject()
        lapsPublic?.let { body.put("laps_public", it) }
        rawPublic?.let { body.put("raw_public", it) }
        request("PATCH", "/api/platform/devices/${path(uid)}/sessions/${URLEncoder.encode(sessionUuid, "UTF-8")}/sharing",
            token, body.toString().toByteArray(StandardCharsets.UTF_8))
    }

    fun libraryTracks(token: String): List<LibraryTrack> {
        val o = request("GET", "/api/library/tracks?include_devices=1", token, null)
        val arr = o.optJSONArray("tracks") ?: JSONArray()
        val out = ArrayList<LibraryTrack>(arr.length())
        for (i in 0 until arr.length()) {
            val t = arr.optJSONObject(i) ?: continue
            out += parseLibraryTrack(t)
        }
        return out
    }

    fun importPublicToLibrary(publicId: String, token: String): LibraryImportResult {
        val path = "/api/library/import-public/" + URLEncoder.encode(publicId, "UTF-8")
        val o = request("POST", path, token, "{}".toByteArray(StandardCharsets.UTF_8))
        val t = o.optJSONObject("track") ?: throw IllegalStateException("云端库响应为空")
        return LibraryImportResult(o.optBoolean("exists", false), parseLibraryTrack(t))
    }

    private fun parseLibraryTrack(t: JSONObject): LibraryTrack = LibraryTrack(
        trackUuid = t.optString("track_uuid", ""),
        name = t.optString("name", ""),
        version = t.optInt("version", 1),
        publicId = t.optString("public_id", "").ifBlank { null },
        isPublic = t.optBoolean("is_public", false),
        updatedAt = t.optLong("updated_at", 0L),
        payload = t.optJSONObject("payload") ?: JSONObject(),
        source = t.optString("source", "library"),
        deviceUid = t.optString("device_uid", ""),
        localId = t.optInt("local_id", -1),
    )

    fun publicRawSessions(publicId: String): List<PublicRawSession> {
        val path = "/api/public/v1/tracks/" + URLEncoder.encode(publicId, "UTF-8") + "/sessions"
        val o = request("GET", path, null, null)
        val arr = o.optJSONArray("sessions") ?: JSONArray()
        val out = ArrayList<PublicRawSession>(arr.length())
        for (i in 0 until arr.length()) {
            val s = arr.optJSONObject(i) ?: continue
            out += PublicRawSession(
                sessionPublicId = s.optString("session_public_id", ""),
                driver = s.optString("driver", "匿名车手"),
                lapCount = s.optInt("lap_count", 0),
                bestTime = if (s.isNull("best_time")) null else s.optDouble("best_time"),
                rawPublic = s.optBoolean("raw_public", false),
                updatedAt = s.optLong("updated_at", 0L),
                vehicle = s.optInt("vehicle", -1),
            )
        }
        return out
    }

    fun downloadPublicRaw(trackPublicId: String, sessionPublicId: String, token: String): ByteArray {
        val path = "/api/public/v1/tracks/" + URLEncoder.encode(trackPublicId, "UTF-8") +
            "/sessions/" + URLEncoder.encode(sessionPublicId, "UTF-8") + "/raw"
        val conn = URL(BASE_URL + path).openConnection() as HttpURLConnection
        try {
            conn.requestMethod = "GET"
            conn.connectTimeout = 12_000
            conn.readTimeout = 120_000
            conn.useCaches = false
            conn.setRequestProperty("Authorization", "Bearer $token")
            conn.setRequestProperty("Accept", "text/csv")
            val code = conn.responseCode
            if (code !in 200..299) {
                val detail = conn.errorStream?.bufferedReader()?.use { it.readText() }.orEmpty().take(300)
                throw IllegalStateException("HTTP $code: $detail")
            }
            return conn.inputStream.use { it.readBytes() }
        } finally {
            conn.disconnect()
        }
    }

    /**
     * Download the complete raw Race Log CSV (Format,3 full samples) from the cloud.
     * `sessionRef` may be the session UUID or the local slot number. Returns raw bytes
     * without any text conversion; non-2xx responses throw with HTTP code and detail.
     */
    fun downloadSessionCsv(uid: String, sessionRef: String, token: String): ByteArray {
        val requestPath = "/api/platform/devices/${path(uid)}/sessions/${path(sessionRef)}/csv"
        val conn = URL(BASE_URL + requestPath).openConnection() as HttpURLConnection
        try {
            conn.requestMethod = "GET"
            conn.connectTimeout = 15_000
            conn.readTimeout = 120_000
            conn.useCaches = false
            conn.setRequestProperty("Authorization", "Bearer $token")
            conn.setRequestProperty("Accept", "text/csv")
            val code = conn.responseCode
            if (code !in 200..299) {
                val text = conn.errorStream?.bufferedReader()?.use { it.readText() }.orEmpty()
                val detail = runCatching { JSONObject(text).optString("detail") }
                    .getOrNull().orEmpty().ifBlank { text.take(300) }
                throw IllegalStateException("HTTP $code: $detail")
            }
            return conn.inputStream.use { it.readBytes() }
        } finally {
            conn.disconnect()
        }
    }

    private fun path(uid: String): String =
        URLEncoder.encode(uid, StandardCharsets.UTF_8.name())

    private fun request(
        method: String,
        path: String,
        token: String?,
        body: ByteArray?,
        readTimeoutMs: Int = 45_000,
    ): JSONObject {
        val conn = (URL(BASE_URL + path).openConnection() as HttpURLConnection).apply {
            requestMethod = method
            connectTimeout = 12_000
            readTimeout = readTimeoutMs
            useCaches = false
            setRequestProperty("Accept", "application/json")
            if (token != null) setRequestProperty("Authorization", "Bearer $token")
            if (body != null) {
                doOutput = true
                setRequestProperty("Content-Type", "application/json")
                setFixedLengthStreamingMode(body.size)
            }
        }
        try {
            if (body != null) conn.outputStream.use { it.write(body) }
            val code = conn.responseCode
            val stream = if (code in 200..299) conn.inputStream else conn.errorStream
            val text = stream?.let { input ->
                BufferedInputStream(input).use { i ->
                    val out = ByteArrayOutputStream()
                    val buf = ByteArray(8192)
                    while (true) {
                        val n = i.read(buf)
                        if (n <= 0) break
                        out.write(buf, 0, n)
                    }
                    out.toByteArray().toString(StandardCharsets.UTF_8)
                }
            }.orEmpty()
            if (code !in 200..299) {
                val detail = runCatching { JSONObject(text).optString("detail") }
                    .getOrNull().orEmpty().ifBlank { text.take(300) }
                throw IllegalStateException("HTTP $code: $detail")
            }
            return if (text.isBlank()) JSONObject() else JSONObject(text)
        } finally {
            conn.disconnect()
        }
    }
}
