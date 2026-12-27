package com.example.navbridge

import android.content.Context
import org.json.JSONObject

/**
 * Read-only cloud refresh path. The RaceBrick device uploads its data directly
 * to the server (Phase 1); Android only pulls `/state` + `/snapshot` and caches
 * the snapshot locally for offline viewing. No device HTTP, no phone relay
 * upload, no local-vs-cloud conflict resolution.
 */
object CloudSyncManager {
    data class PullResult(
        val uid: String,
        val revision: Int,
        val dataVersion: Int,
        val tracks: Int,
        val sessions: Int,
        val logs: Int,
        val fetchedAt: Long,
    )

    private val api = CloudApi()

    fun pull(
        context: Context,
        uid: String,
        token: String,
        onProgress: (String, Int) -> Unit = { _, _ -> },
    ): PullResult {
        val clean = uid.trim()
        if (clean.isEmpty()) throw IllegalArgumentException("请先绑定设备 UID")
        onProgress("检查云端状态…", 15)
        val state = api.state(clean, token)
        onProgress("拉取云端快照…", 45)
        val snapshot = api.snapshot(clean, token)
        val version = snapshot.optInt("data_version", state.dataVersion)
        val revision = snapshot.optInt("revision", state.revision)
        val now = System.currentTimeMillis() / 1000L
        onProgress("保存本地离线缓存…", 85)
        LocalCache.saveCloudSnapshot(context, clean, snapshot, version)
        CloudStore.saveRevision(context, clean, revision)
        CloudStore.saveLastSync(context, clean, now, 0L)
        return PullResult(
            uid = clean,
            revision = revision,
            dataVersion = version,
            tracks = snapshot.optJSONArray("tracks")?.length() ?: state.tracks,
            sessions = snapshot.optJSONArray("sessions")?.length() ?: state.sessions,
            logs = snapshot.optJSONArray("logs")?.length() ?: state.logs,
            fetchedAt = now,
        )
    }

    fun loadCloudToCache(context: Context, uid: String, token: String): Int =
        pull(context, uid, token).dataVersion
}
