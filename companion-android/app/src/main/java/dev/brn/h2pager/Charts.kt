package dev.brn.h2pager

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.graphics.Typeface
import android.view.View
import java.util.TreeMap

/**
 * Draws the most recent raw OOK pulse-width capture as alternating
 * on/off bars. Was an `inner class` of MainActivity; now a standalone
 * view so it can live in its own file -- it takes the current pulse
 * buffer via [bufSupplier] instead of closing over MainActivity's
 * `sgzBuf` field directly.
 */
class OokWaveformView(context: Context, private val bufSupplier: () -> List<Int>) : View(context) {
    private val onPaint  = Paint().apply { color = Color.parseColor("#3fb950"); style = Paint.Style.FILL }
    private val offPaint = Paint().apply { color = Color.parseColor("#1c2128"); style = Paint.Style.FILL }
    private val emptyPaint = Paint().apply {
        color = Color.parseColor("#555566"); isAntiAlias = true
        textAlign = Paint.Align.CENTER; typeface = Typeface.MONOSPACE
    }

    private fun dp(n: Int) = (n * resources.displayMetrics.density).toInt()

    override fun onDraw(canvas: Canvas) {
        canvas.drawColor(Color.parseColor("#010409"))
        val sgzBuf = bufSupplier()
        if (sgzBuf.isEmpty()) {
            emptyPaint.textSize = dp(11).toFloat()
            canvas.drawText("No signal captured", width / 2f, height / 2f + dp(5), emptyPaint)
            return
        }
        val show = if (sgzBuf.size > 400) sgzBuf.takeLast(400) else sgzBuf
        val total = show.sum().coerceAtLeast(1).toFloat()
        val W = width.toFloat(); val H = height.toFloat()
        var x = 0f
        show.forEachIndexed { i, w ->
            val bw = (w / total * W).coerceAtLeast(1f)
            canvas.drawRect(x, dp(3).toFloat(), x + bw, H - dp(3).toFloat(),
                if (i % 2 == 0) onPaint else offPaint)
            x += bw
        }
    }
}

/** Draws an RSSI-vs-frequency sweep (frequency analyzer / scanner). Was
 * an `inner class` of MainActivity; fully self-contained, so the move
 * to a standalone top-level class needed no other changes. */
class SpectrumChartView(context: Context) : View(context) {
    val data = TreeMap<Float, Int>()
    private val linePaint = Paint().apply { isAntiAlias = true; strokeWidth = 2f; style = Paint.Style.STROKE; color = Color.parseColor("#3fb950") }
    private val fillPaint = Paint().apply { isAntiAlias = true; style = Paint.Style.FILL; color = Color.argb(45, 63, 185, 80) }
    private val textPaint = Paint().apply { isAntiAlias = true; textSize = 28f; color = Color.parseColor("#8b949e"); typeface = Typeface.MONOSPACE }
    private val gridPaint = Paint().apply { color = Color.argb(40, 255, 255, 255); strokeWidth = 1f }

    override fun onDraw(canvas: Canvas) {
        canvas.drawColor(Color.parseColor("#010409"))
        if (data.isEmpty()) {
            textPaint.textAlign = Paint.Align.CENTER
            canvas.drawText("No data", width / 2f, height / 2f, textPaint)
            textPaint.textAlign = Paint.Align.LEFT; return
        }
        val w = width.toFloat(); val h = height.toFloat()
        val padL = 8f; val padR = 8f; val padT = 6f; val padB = 28f
        val plotW = w - padL - padR; val plotH = h - padT - padB
        val freqs = data.keys.toList()
        val fMin = freqs.first(); val fMax = freqs.last()
        val fRange = (fMax - fMin).coerceAtLeast(0.001f)
        val rMin = -105f; val rMax = -20f; val rRange = rMax - rMin
        fun xOf(f: Float) = padL + (f - fMin) / fRange * plotW
        fun yOf(r: Int)   = padT + plotH - ((r - rMin) / rRange).coerceIn(0f, 1f) * plotH
        for (dbm in intArrayOf(-40, -60, -80, -100)) { val gy = yOf(dbm); canvas.drawLine(padL, gy, padL + plotW, gy, gridPaint) }
        val lp = Path(); val fp = Path()
        freqs.forEachIndexed { i, f ->
            val x = xOf(f); val y = yOf(data[f]!!)
            if (i == 0) { lp.moveTo(x, y); fp.moveTo(x, padT + plotH) }
            lp.lineTo(x, y); fp.lineTo(x, y)
        }
        fp.lineTo(xOf(freqs.last()), padT + plotH); fp.close()
        canvas.drawPath(fp, fillPaint); canvas.drawPath(lp, linePaint)
        val pk = data.maxByOrNull { it.value }
        if (pk != null) {
            canvas.drawCircle(xOf(pk.key), yOf(pk.value), 5f,
                Paint().apply { color = Color.parseColor("#f78166"); isAntiAlias = true })
        }
        textPaint.textAlign = Paint.Align.LEFT;  canvas.drawText("%.3f".format(fMin), padL, h - 4, textPaint)
        textPaint.textAlign = Paint.Align.RIGHT; canvas.drawText("%.3f".format(fMax), padL + plotW, h - 4, textPaint)
        if (pk != null) {
            textPaint.textAlign = Paint.Align.CENTER
            canvas.drawText("pk ${pk.value}dBm@%.3f".format(pk.key), padL + plotW / 2, h - 4, textPaint)
        }
    }
    fun update(freq: Float, rssi: Int) { data[freq] = rssi; postInvalidate() }
    fun clear() { data.clear(); postInvalidate() }
}
