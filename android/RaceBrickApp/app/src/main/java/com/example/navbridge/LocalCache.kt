package com.example.navbridge

import android.content.Context
import org.json.JSONObject
import java.io.File
import java.nio.charset.StandardCharsets

/**
 * Read-only offline cache of the cloud snapshot for the selected device UID.
 * Android no longer uploads snapshots or keeps a local-vs-cloud conflict state.
 */
object LocalCache {
    private const val PREFS = "race_local_cache"
    private const val KEY_UID = "uid"
    private const val KEY_VERSION = "version"
    private const val KEY_SAVED_AT = "saved_at"

    private fun prefs(context: Context) =
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    private fun dir(context: Context): File =
        File(context.filesDir, "race_cache").apply { mkdirs() }

    private fun snapshotFile(context: Context, uid: String): File =
        File(dir(context), "$uid.snapshot.json")

    fun hasCache(context: Context): Boolean {
        val uid = prefs(context).getString(KEY_UID, null) ?: return false
        return snapshotFile(context, uid).isFile
    }

    fun uid(context: Context): String? =
        prefs(context).getString(KEY_UID, null)?.takeIf { it.isNotBlank() }

    /** Remember the selected/bound device UID (does not remove an older cache). */
    fun selectUid(context: Context, uid: String) {
        val clean = uid.trim()
        if (clean.isEmpty()) return
        prefs(context).edit().putString(KEY_UID, clean).apply()
    }

    fun dataVersion(context: Context): Int = prefs(context).getInt(KEY_VERSION, 0)

    fun savedAt(context: Context): Long = prefs(context).getLong(KEY_SAVED_AT, 0L)

    fun saveCloudSnapshot(context: Context, uid: String, snapshot: JSONObject, version: Int) {
        val clean = uid.trim()
        if (clean.isEmpty()) return
        write(snapshotFile(context, clean), snapshot)
        prefs(context).edit()
            .putString(KEY_UID, clean)
            .putInt(KEY_VERSION, version)
            .putLong(KEY_SAVED_AT, System.currentTimeMillis() / 1000L)
            .apply()
    }

    fun loadSnapshot(context: Context): JSONObject? {
        val uid = uid(context) ?: return null
        val f = snapshotFile(context, uid)
        if (!f.isFile) return null
        return runCatching { JSONObject(f.readText(StandardCharsets.UTF_8)) }.getOrNull()
    }

    fun summary(context: Context): Summary? {
        val uid = uid(context) ?: return null
        val snap = loadSnapshot(context) ?: return null
        return Summary(
            uid = uid,
            dataVersion = dataVersion(context),
            savedAt = savedAt(context),
            tracks = snap.optJSONArray("tracks")?.length() ?: 0,
            sessions = snap.optJSONArray("sessions")?.length() ?: 0,
            logs = snap.optJSONArray("logs")?.length() ?: 0,
        )
    }

    data class Summary(
        val uid: String,
        val dataVersion: Int,
        val savedAt: Long,
        val tracks: Int,
        val sessions: Int,
        val logs: Int,
    )

    private fun write(file: File, obj: JSONObject) {
        val tmp = File(file.parentFile, file.name + ".tmp")
        tmp.writeText(obj.toString(), StandardCharsets.UTF_8)
        if (!tmp.renameTo(file)) {
            file.delete()
            tmp.renameTo(file)
        }
    }
}
