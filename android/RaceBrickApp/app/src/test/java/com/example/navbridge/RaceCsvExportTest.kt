package com.example.navbridge

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class RaceCsvExportTest {
    @Test
    fun fileNameUsesTrackSlotAndShortUuid() {
        val name = RaceCsvExport.fileName("Shanghai Kart", 5, "a1b2c3d4-1111-2222-3333-444455556666", 99L)
        assertEquals("racebrick-Shanghai_Kart-5-a1b2c3d4.csv", name)
        assertFalse(name.contains("/"))
        assertTrue(name.endsWith(".csv"))
    }

    @Test
    fun fileNameFallsBackWhenTrackOrUuidMissing() {
        assertEquals("racebrick-track-3-12345.csv", RaceCsvExport.fileName("  ", 3, "", 12345L))
        assertEquals("racebrick-track-0-slot0.csv", RaceCsvExport.fileName("", 0, "", 0L))
    }

    @Test
    fun fileNameSanitizesPathTraversal() {
        val name = RaceCsvExport.fileName("../evil/name", 1, "uuid-1", 0L)
        assertFalse(name.contains("/"))
        assertFalse(name.contains(".."))
        assertEquals("racebrick-evil_name-1-uuid1.csv", name)
    }

    @Test
    fun fileNameTruncatesLongTrackName() {
        val name = RaceCsvExport.fileName("A".repeat(80), 7, "abcdef12-0000", 0L)
        assertTrue(name.length < 60)
        assertTrue(name.endsWith("-7-abcdef12.csv"))
    }
}
