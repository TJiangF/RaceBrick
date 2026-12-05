package com.example.navbridge

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Typeface

object FontGlyphSync {
    fun sync(base: String, limit: Int = 64): Int {
        if (base.isBlank()) return 0
        val cps = runCatching { RaceApi.missingGlyphs(base) }.getOrNull() ?: return 0
        var ok = 0
        for (cp in cps.take(limit)) {
            val bits = render(cp) ?: continue
            if (runCatching { RaceApi.uploadGlyph(base, cp, bits) }.getOrDefault(false)) ok++
        }
        return ok
    }

    private fun render(cp: Int): ByteArray? {
        if (cp < 0x80) return null
        val text = runCatching { String(Character.toChars(cp)) }.getOrNull() ?: return null
        val bmp = Bitmap.createBitmap(16, 16, Bitmap.Config.ARGB_8888)
        val canvas = Canvas(bmp)
        canvas.drawColor(Color.TRANSPARENT)
        val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = Color.WHITE
            textSize = 16f
            typeface = Typeface.DEFAULT
            textAlign = Paint.Align.CENTER
        }
        val fm = paint.fontMetrics
        val baseline = 8f - (fm.ascent + fm.descent) / 2f
        canvas.drawText(text, 8f, baseline, paint)
        val bits = ByteArray(32)
        val pixels = IntArray(16 * 16)
        bmp.getPixels(pixels, 0, 16, 0, 0, 16, 16)
        for (i in pixels.indices) {
            if (Color.alpha(pixels[i]) >= 96) bits[i shr 3] = (bits[i shr 3].toInt() or (0x80 ushr (i and 7))).toByte()
        }
        bmp.recycle()
        return bits
    }
}
