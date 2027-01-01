package com.example.navbridge

/** Naming helpers for Race Log CSV export files. */
object RaceCsvExport {
    /** Safe file name: racebrick-<track>-<slot>-<shortuuid>.csv */
    fun fileName(trackName: String, slot: Int, uuid: String, id: Long): String {
        val track = sanitize(trackName).ifBlank { "track" }.take(32)
        val shortUuid = uuid.filter { it.isLetterOrDigit() }.take(8)
            .ifBlank { if (id != 0L) id.toString() else "slot$slot" }
        return "racebrick-$track-$slot-$shortUuid.csv"
    }

    private fun sanitize(raw: String): String {
        val sb = StringBuilder()
        for (c in raw.trim()) {
            sb.append(if (c.isLetterOrDigit() || c == '-' || c == '_') c else '_')
        }
        return sb.toString().trim('_', '-')
    }
}
