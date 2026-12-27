package com.example.navbridge

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class MediaBulkTest {
    private fun packet(type: Int, id: Int, marker: Int): ByteArray {
        val b = ByteArray(15)
        b[0] = 'M'.code.toByte()
        b[1] = type.toByte()
        b[2] = id.toByte()
        b[3] = marker.toByte()
        return b
    }

    @Test
    fun albumIdsIncreaseAndNeverUseZero() {
        var id = 0
        val seen = ArrayList<Int>()
        repeat(300) {
            id = MediaBulkId.next(id)
            seen.add(id)
        }
        assertEquals(1, seen.first())
        assertEquals(seen[0] + 1, seen[1])
        assertTrue(seen.all { it in 1..255 })
        assertEquals(255, MediaBulkId.next(254))
        assertEquals(1, MediaBulkId.next(255))
        assertEquals(1, MediaBulkId.next(256))
        assertEquals(1, MediaBulkId.next(-1))
    }

    @Test
    fun removingOldAlbumChunksKeepsFramesAndOrder() {
        val q = BulkPacketQueue()
        val frame1 = packet(5, 1, 11)
        val albumOld1 = packet(6, 1, 21)
        val frame2 = packet(5, 2, 12)
        val albumOld2 = packet(6, 2, 22)
        val albumNew = packet(6, 3, 23)
        q.addLast(frame1)
        q.addLast(albumOld1)
        q.addLast(frame2)
        q.addLast(albumOld2)

        // Same order as a new cover send: drop queued old album chunks, then add new ones.
        assertEquals(2, q.removeBulkType(6))
        q.addLast(albumNew)
        assertEquals(3, q.size)
        val out = ArrayList<ByteArray>()
        while (!q.isEmpty) q.removeFirstOrNull()?.let { out.add(it) }
        assertEquals(listOf(11, 12, 23), out.map { it[3].toInt() })
        assertTrue(out[0][1].toInt() == 5 && out[1][1].toInt() == 5 && out[2][1].toInt() == 6)
    }

    @Test
    fun albumPayloadMatches192x192Rgb565() {
        assertEquals(192, AlbumArtSpec.SIZE)
        assertEquals(73728, AlbumArtSpec.PAYLOAD_BYTES)
        // Typical MTU 517 => payload cap 497 bytes; ~149 parts, far below 4000
        // and well within the 5-second ACK watchdog at the 6 ms pump pace.
        val parts = (AlbumArtSpec.PAYLOAD_BYTES + 497 - 1) / 497
        assertEquals(149, parts)
        assertTrue(parts <= 4000)
        assertTrue(parts * 6L < 5000L)
    }

    @Test
    fun queueCapDropsOldestPackets() {
        val q = BulkPacketQueue(maxSize = 2)
        q.addLast(packet(5, 1, 1))
        q.addLast(packet(5, 1, 2))
        q.addLast(packet(6, 8, 3))
        assertEquals(2, q.size)
        assertEquals(2, q.removeFirstOrNull()!![3].toInt())
        assertEquals(3, q.removeFirstOrNull()!![3].toInt())
    }
}
