package com.example.navbridge

import android.content.Context

data class SatelliteAlign(
    val dxM: Float = 0f,
    val dyM: Float = 0f,
    val zoom: Float = 1f,
)

object SatelliteAlignStore {
    private const val PREFS = "satellite_alignment"

    private fun key(trackUuid: String, trackId: Int, deviceUid: String): String =
        if (trackUuid.isNotBlank()) "track:$trackUuid"
        else "device:$deviceUid:track:$trackId"

    fun get(context: Context, trackUuid: String, trackId: Int, deviceUid: String): SatelliteAlign {
        val value = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
            .getString(key(trackUuid, trackId, deviceUid), null) ?: return SatelliteAlign()
        val parts = value.split(',')
        return SatelliteAlign(
            dxM = parts.getOrNull(0)?.toFloatOrNull() ?: 0f,
            dyM = parts.getOrNull(1)?.toFloatOrNull() ?: 0f,
            zoom = parts.getOrNull(2)?.toFloatOrNull()?.coerceIn(0.25f, 4f) ?: 1f,
        )
    }

    fun set(
        context: Context,
        trackUuid: String,
        trackId: Int,
        deviceUid: String,
        align: SatelliteAlign,
    ) {
        context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
            .edit()
            .putString(
                key(trackUuid, trackId, deviceUid),
                "${align.dxM},${align.dyM},${align.zoom.coerceIn(0.25f, 4f)}",
            )
            .apply()
    }
}
