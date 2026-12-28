package com.example.navbridge

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class ClapSlateTest {
    @Test
    fun derivesUppercaseCodeFromDashedAndPlainUuid() {
        assertEquals("A1B2C3D4", syncCode("a1b2c3d4-0000-4000-8000-000000000000"))
        assertEquals("A1B2C3D4", syncCode("a1b2c3d4000040008000000000000000"))
        assertEquals("A1B2C3D4", syncCode("A1B2C3D4-0000-4000-8000-000000000000"))
        assertEquals("01234567", syncCode("01234567-89ab-cdef-0123-456789abcdef"))
    }

    @Test
    fun handlesEmptyShortAndNonHexInputSafely() {
        assertNull(syncCode(""))
        assertNull(syncCode("----------"))
        assertNull(syncCode("xyz"))
        assertEquals("AED", syncCode("not-a-hex-uuid"))
        assertEquals("ABC", syncCode("abc"))
        assertEquals("A1B2C3D4", syncCode("zz-a1b2c3d4"))
        assertEquals(8, syncCode("a1b2c3d4-overflow").orEmpty().length)
    }
}
