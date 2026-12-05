package com.example.navbridge

import android.content.Context
import org.json.JSONObject

object DeviceTrackImporter {
    data class Result(val slot: Int, val updated: Boolean, val name: String)

    fun import(context: Context, base: String, uid: String, payload: JSONObject): Result {
        if (base.isBlank()) throw IllegalStateException("设备地址为空，请先连接 RaceBrick")
        val uuid = payload.optString("uuid", "").trim()
        RaceApi.transferBusy(base, true)
        try {
            val tracks = RaceApi.tracks(base)
            val same = if (uuid.isBlank()) null else tracks.firstOrNull { it.uuid == uuid }
            val used = tracks.map { it.id }.toSet()
            val slot = same?.id ?: (0..255).firstOrNull { it !in used }
                ?: throw IllegalStateException("设备没有空闲 Track 槽位")
            RaceApi.importTrack(base, slot, payload)
            SatelliteUploadCache.clearTrack(context, uid, slot)
            val name = payload.optString("name", "Track")
            return Result(slot, same != null, name)
        } finally {
            RaceApi.transferBusy(base, false)
        }
    }
}
