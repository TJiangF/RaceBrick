package com.example.navbridge

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.util.AttributeSet
import android.view.View

/** Two curves against time: speed (cyan) and longitudinal G (yellow). */
class PerfCurveView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null,
) : View(context, attrs) {
    private var samples: List<PerfSample> = emptyList()
    private val frame = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = dp(1f)
        color = 0xFF3B4D57.toInt()
    }
    private val grid = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = dp(0.5f)
        color = 0xFF26353D.toInt()
    }
    private val speedPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = dp(2.2f)
        strokeCap = Paint.Cap.ROUND
        color = 0xFF66E0D2.toInt()
    }
    private val gPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = dp(1.8f)
        strokeCap = Paint.Cap.ROUND
        color = 0xFFFFD60A.toInt()
    }
    private val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xFFA9C4BE.toInt()
        textSize = dp(10f)
    }

    fun setData(value: List<PerfSample>) {
        samples = value
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val r = RectF(dp(36f), dp(12f), width - dp(12f), height - dp(24f))
        canvas.drawRect(r, frame)
        for (i in 1..3) {
            val y = r.top + r.height() * i / 4f
            canvas.drawLine(r.left, y, r.right, y, grid)
        }
        canvas.drawText("TIME", r.right - dp(28f), height - dp(7f), textPaint)
        canvas.drawText("SPEED", dp(2f), r.top + dp(8f), speedPaint.apply { style = Paint.Style.FILL })
        canvas.drawText("G", dp(2f), r.top + dp(22f), gPaint.apply { style = Paint.Style.FILL })
        speedPaint.style = Paint.Style.STROKE
        gPaint.style = Paint.Style.STROKE
        if (samples.size < 2) {
            canvas.drawText("NO CURVE", r.left + dp(8f), r.centerY(), textPaint)
            return
        }
        val maxT = samples.last().tMs.coerceAtLeast(1)
        val maxSpeed = samples.maxOf { it.speedKmh }.coerceAtLeast(1.0)
        val maxG = samples.maxOf { kotlin.math.abs(it.g) }.coerceAtLeast(0.05)
        val speedPath = Path()
        val gPath = Path()
        for ((i, s) in samples.withIndex()) {
            val x = r.left + r.width() * s.tMs / maxT
            val sy = r.bottom - r.height() * (s.speedKmh / maxSpeed).toFloat()
            val gy = r.centerY() - r.height() * 0.45f * (s.g / maxG).toFloat()
            if (i == 0) { speedPath.moveTo(x, sy); gPath.moveTo(x, gy) }
            else { speedPath.lineTo(x, sy); gPath.lineTo(x, gy) }
        }
        canvas.drawPath(speedPath, speedPaint)
        canvas.drawPath(gPath, gPaint)
        canvas.drawText(String.format("%.0f km/h", maxSpeed), r.left + dp(4f), r.top + dp(12f), textPaint)
    }

    private fun dp(v: Float): Float = v * resources.displayMetrics.density
}
