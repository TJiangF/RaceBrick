package com.example.navbridge

/** Album cover wire format agreed with firmware: 192x192 RGB565 little-endian. */
object AlbumArtSpec {
    const val SIZE = 192
    const val BYTES_PER_PIXEL = 2
    const val PAYLOAD_BYTES = SIZE * SIZE * BYTES_PER_PIXEL
}

/**
 * 8-bit bulk transfer id used by album art. Each new cover/retry gets a
 * distinct id so the firmware can discard the previous partial transfer and
 * reset its seen bitmap instead of mixing old and new chunks. 0 is skipped so
 * it never collides with a default/unset id.
 */
object MediaBulkId {
    fun next(previous: Int): Int {
        val cur = previous and 0xFF
        return if (cur == 0 || cur >= 255) 1 else cur + 1
    }
}

/**
 * FIFO for BLE bulk packets (header starts with 'M', byte[1] is the bulk type).
 * Supports removing queued packets of one type so a new album cover can drop
 * stale unchunked/unfinished old cover parts without touching type 5 frames or
 * the control queue.
 */
class BulkPacketQueue(private val maxSize: Int = 4000) {
    private val items = ArrayDeque<ByteArray>()

    val size: Int get() = items.size
    val isEmpty: Boolean get() = items.isEmpty()

    fun addLast(packet: ByteArray) {
        if (maxSize > 0 && items.size >= maxSize) items.removeFirst()
        items.addLast(packet)
    }

    fun removeFirstOrNull(): ByteArray? = items.removeFirstOrNull()

    fun clear() = items.clear()

    /** Remove queued bulk packets whose type byte matches [type]. */
    fun removeBulkType(type: Int): Int {
        val wanted = type and 0xFF
        val kept = ArrayDeque<ByteArray>(items.size)
        var removed = 0
        while (items.isNotEmpty()) {
            val p = items.removeFirst()
            if (p.size >= 2 && p[0] == 'M'.code.toByte() &&
                (p[1].toInt() and 0xFF) == wanted
            ) {
                removed++
            } else {
                kept.addLast(p)
            }
        }
        while (kept.isNotEmpty()) items.addLast(kept.removeFirst())
        return removed
    }
}
