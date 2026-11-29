package com.example.navbridge

import android.content.Context

enum class SatelliteSource(val key: String, val label: String) {
    AMAP("amap", "高德"),
    TIANDITU("tdt", "天地图");

    fun other(): SatelliteSource = if (this == AMAP) TIANDITU else AMAP

    companion object {
        private const val PREFS = "navbridge"
        private const val KEY = "satellite_source"
        private const val DEFAULT = "tdt"

        fun current(context: Context): SatelliteSource {
            val key = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
                .getString(KEY, DEFAULT)
            return entries.firstOrNull { it.key == key } ?: TIANDITU
        }

        fun set(context: Context, source: SatelliteSource) {
            context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
                .edit().putString(KEY, source.key).apply()
        }
    }
}
