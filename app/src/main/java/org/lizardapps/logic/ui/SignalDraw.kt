package org.lizardapps.logic.ui

import android.graphics.Canvas
import android.graphics.DashPathEffect
import android.graphics.Paint
import android.graphics.Path
import android.graphics.Typeface
import android.text.StaticLayout
import android.text.TextPaint
import android.util.LongSparseArray
import android.util.TypedValue
import androidx.compose.ui.graphics.toArgb
import org.lizardapps.logic.Channel
import org.lizardapps.logic.Native
import org.json.JSONObject
import java.math.BigDecimal
import java.math.MathContext
import java.util.Locale
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.log10
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow
import androidx.compose.ui.graphics.Color as Hsl

/** One lane: a channel, or one row ("level.row", "" for the title of an empty decoder) of the decoder whose run is [run]. */
internal class SignalRow(val y: Float, val height: Float, val channel: Channel?, val label: String, val full: String,
                         val run: Long = 0, val key: String = "", val decoder: String = "", val error: String = "")

/** AND and OR of the columns of 2^k samples of a capture, from column [first]. */
internal class Wave {
    var handle = 0L
    var k = 0
    var first = 0L
    var n = 0
    private var asked = 0
    var count = 0L                                      // samples of the capture when it was read
    var and = IntArray(0)
    var or = IntArray(0)

    fun room(size: Int) { if (and.size < size) { and = IntArray(size); or = IntArray(size) } }
    fun load(cap: Long, k: Int, first: Long, columns: Int, count: Long) {
        handle = cap; this.k = k; this.first = first; asked = columns; this.count = count
        n = Native.columns(cap, k, first, columns, and, or)
    }
    /** Is all of [a, b) here? [now]: samples that the capture has. */
    fun covers(cap: Long, k: Int, a: Double, b: Double, now: Long): Boolean {
        val end = (first + asked) shl this.k
        return handle == cap && this.k == k && (first shl k) <= a && end >= b && (now == count || end < count)
    }
}

/** Annotations of one row: boxes, and blocks where there are too many. */
internal class AnnotationRow(val start: LongArray, val end: LongArray, val kind: IntArray, val texts: Array<Array<String>>,
                             val blockStart: LongArray, val blockEnd: LongArray, val blockKind: IntArray, val blockText: Array<String?>)
internal class Annotations(val cap: Long, val a: Double, val b: Double, val spp: Double, val version: Long, val time: Long, val runs: Map<Long, Map<String, AnnotationRow>>)

internal fun parseAnnotations(view: JSONObject): Map<String, AnnotationRow> = view.keys().asSequence().associateWith { key ->
    val row = view.getJSONObject(key)
    val a = row.getJSONArray("a")
    val b = row.getJSONArray("b")
    val n = a.length()
    val m = b.length()
    AnnotationRow(
        LongArray(n) { a.getJSONArray(it).getLong(0) }, LongArray(n) { a.getJSONArray(it).getLong(1) }, IntArray(n) { a.getJSONArray(it).getInt(2) },
        Array(n) { i -> a.getJSONArray(i).getJSONArray(3).let { t -> Array(t.length()) { t.getString(it) } } },
        LongArray(m) { b.getJSONArray(it).getLong(0) }, LongArray(m) { b.getJSONArray(it).getLong(1) }, IntArray(m) { b.getJSONArray(it).getInt(3) },
        Array(m) { i -> b.getJSONArray(i).getLong(2).let { if (it > 1) countText(it) + "×" else null } },
    )
}

/** The pulse that was tapped: its edges, -1 = none. */
internal class Pulse(val channel: Int, val from: Long, val to: Long)
/** A bubble at a sample and a height of the content; for an annotation, also which one it is. */
internal class Note(val layout: StaticLayout, val sample: Double, val y: Float, val run: Long = 0, val key: String = "", val start: Long = -1)

/** A duration in seconds; res is the smallest difference worth showing (fmtT of the original). */
internal fun durationText(t: Double, res: Double): String {
    if (t == 0.0) return "0 s"
    val a = kotlin.math.abs(t)
    val (u, name) = when { a >= 0.9999999 -> 1.0 to "s"; a >= 0.9999999e-3 -> 1e-3 to "ms"; a >= 0.9999999e-6 -> 1e-6 to "µs"; else -> 1e-9 to "ns" }
    val decimals = ceil(-log10(res / u) - 1e-9).toInt().coerceIn(0, 9)
    var s = String.format(Locale.ROOT, "%.${decimals}f", t / u)
    if ('.' in s) s = s.trimEnd('0').trimEnd('.')
    return "$s $name"
}
internal fun frequencyText(f: Double): String {
    val (u, name) = when { f >= 0.99999e9 -> 1e9 to "GHz"; f >= 0.99999e6 -> 1e6 to "MHz"; f >= 0.99999e3 -> 1e3 to "kHz"; else -> 1.0 to "Hz" }
    var s = BigDecimal(f / u).round(MathContext(5)).toPlainString()
    if ('.' in s) s = s.trimEnd('0').trimEnd('.')
    return "$s $name"
}
internal fun countText(n: Long) = String.format(Locale.US, "%,d", n).replace(',', '\u202f')

private val HUES = intArrayOf(205, 150, 35, 280, 0, 95, 325, 180, 55, 240, 15, 125)
private fun hues(saturation: Float, light: Float, alpha: Float = 1f) = IntArray(HUES.size) { Hsl.hsl(HUES[it].toFloat(), saturation, light, alpha).toArgb() }

/** Draws a [SignalView]. Nothing is allocated here while the view does not change. */
internal class SignalPainter(private val v: SignalView) {
    private val d = v.density
    private fun sp(size: Float) = TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_SP, size, v.resources.displayMetrics)
    private val fill = Paint()
    private val stroke = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeWidth = d }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = sp(11f) }
    val label = TextPaint(Paint.ANTI_ALIAS_FLAG).apply { textSize = sp(11f); typeface = Typeface.DEFAULT_BOLD }
    val tip = TextPaint(Paint.ANTI_ALIAS_FLAG).apply { textSize = sp(13f); color = 0xFFE6EBF2.toInt() }
    private val ghostLine = Paint().apply { style = Paint.Style.STROKE; strokeWidth = d; color = 0xD0FFFFFF.toInt(); pathEffect = DashPathEffect(floatArrayOf(2 * d, 2 * d), 0f) }
    private val ghostPath = Path()
    private val boxes = hues(0.5f, 0.3f)
    private val lit = hues(0.5f, 0.48f)
    private val borders = hues(0.6f, 0.55f)
    private val blocks = hues(0.45f, 0.42f, 0.75f)

    // texts that are only built again when what they say changes
    private val ticks = LongSparseArray<String>()
    private var tickStep = 0.0
    private var tickRate = 0L
    private var cursorFrom = -1L
    private var cursorTo = -1L
    private var cursorRate = -1L
    private var cursorText = ""

    fun draw(g: Canvas) {
        val t = v.tab ?: return
        val view = v.view
        val w = v.width.toFloat()
        val h = v.height.toFloat()
        val ruler = v.rulerHeight
        val cap = t.cap
        val ready = cap != null && cap.count > 0 && view.spp > 0
        fill.color = 0xFF171D25.toInt()
        g.drawRect(0f, 0f, w, ruler, fill)
        fill.color = 0xFF2A3441.toInt()
        g.drawRect(0f, ruler - d, w, ruler, fill)
        if (ready) ruler(g, cap!!.rate, max(0L, cap.trigger))

        g.save()
        g.clipRect(0f, ruler, w, h)
        g.translate(0f, ruler - v.scrollTop)
        val bottom = v.scrollTop + h
        if (ready) {                                    // shade what is outside of the capture
            fill.color = 0x06FFFFFF
            val end = v.x(cap!!.count.toDouble())
            if (end < w) g.drawRect(max(0f, end), v.scrollTop, w, bottom, fill)
            val begin = v.x(0.0)
            if (begin > 0) g.drawRect(0f, v.scrollTop, begin, bottom, fill)
        }
        val rows = v.rows
        for (i in rows.indices) {
            val r = rows[i]
            if (r.y + r.height < v.scrollTop || r.y > bottom) continue
            fill.color = 0x0AFFFFFF
            g.drawRect(0f, r.y + r.height - d, w, r.y + r.height, fill)
            val channel = r.channel
            if (channel != null) {
                if (ready) {
                    val wave = v.wave
                    if (wave.handle == cap!!.handle) signal(g, r, channel, wave)
                    val ghost = view.ghost
                    if (ghost != null && v.ghostWave.handle == ghost.first) ghost(g, r, channel.index, v.ghostWave, ghost.second)
                }
            } else if (ready) annotations(g, r, cap!!.handle)
            else if (r.error.isNotEmpty()) error(g, r)
        }
        if (ready) pulse(g)
        for (i in rows.indices) if (rows[i].y + rows[i].height >= v.scrollTop && rows[i].y <= bottom) name(g, rows[i])
        g.restore()

        if (ready) lines(g, cap!!.rate, cap.trigger)
        if (ready) note(g)
    }

    private fun ruler(g: Canvas, rate: Long, zero: Long) {
        val view = v.view
        val w = v.width.toFloat()
        val ruler = v.rulerHeight
        val r = if (rate > 0) rate.toDouble() else 1.0
        val per = view.spp / r * 110 * d
        val p = 10.0.pow(floor(log10(per)))
        val step = if (p >= per) p else if (2 * p >= per) 2 * p else if (5 * p >= per) 5 * p else 10 * p
        if (step != tickStep || rate != tickRate || ticks.size() > 500) { ticks.clear(); tickStep = step; tickRate = rate }
        val t0 = (view.start - zero) / r
        var n = floor(t0 / step).toLong()
        text.textAlign = Paint.Align.CENTER
        while (true) {
            val x = ((n * step - t0) * r / view.spp).toFloat()
            if (x > w + 60 * d) break
            fill.color = 0x0DFFFFFF
            g.drawRect(x, ruler, x + d, v.height.toFloat(), fill)
            fill.color = 0xFF5A6B80.toInt()
            g.drawRect(x, ruler - 7 * d, x + d, ruler, fill)
            for (i in 1 until 5) {
                val minor = x + (i * step * r / view.spp / 5).toFloat()
                g.drawRect(minor, ruler - 4 * d, minor + d, ruler, fill)
            }
            if (x > -1 && x < w + 1) {
                val s = ticks.get(n) ?: (if (rate > 0) durationText(n * step, step) else countText((n * step).toLong())).also { ticks.put(n, it) }
                val half = text.measureText(s) / 2 + 3 * d
                text.color = 0xFF8B97A8.toInt()
                g.drawText(s, x.coerceIn(half, max(half, w - half)), ruler - 11 * d, text)
            }
            n++
        }
    }

    /** 0 low, 1 high, 2 it changes inside the column. */
    private fun state(wave: Wave, i: Int, bit: Int) = if (wave.and[i] ushr bit and 1 != 0) 1 else if (wave.or[i] ushr bit and 1 != 0) 2 else 0

    private fun signal(g: Canvas, r: SignalRow, channel: Channel, wave: Wave) {
        val bit = channel.index
        val view = v.view
        val w = v.width.toFloat()
        val y1 = r.y + 9 * d                            // high
        val y0 = r.y + r.height - 9 * d                 // low
        val line = 1.5f * d
        val step = (1L shl wave.k).toDouble()
        val size = step / view.spp                      // pixels of a column
        val origin = (wave.first * step - view.start) / view.spp
        val from = max(0.0, floor(-origin / size)).toInt()
        val to = min(wave.n.toDouble(), ceil((w - origin) / size)).toInt()
        if (to <= from) return
        val end = min(origin + wave.n * size, (wave.count - view.start) / view.spp).toFloat()
        val color = channel.color.toInt()
        val faint = color and 0x00FFFFFF
        var i = from
        var prev = if (from > 0) state(wave, from - 1, bit) else 3
        while (i < to) {
            val s = state(wave, i, bit)
            var j = i + 1
            while (j < to && state(wave, j, bit) == s) j++
            val a = (origin + i * size).toFloat()
            val b = if (j < to) (origin + j * size).toFloat() else if (to == wave.n) end else (origin + to * size).toFloat()
            fill.color = color
            if (s == 2) {
                if (b - a < 2.5f * d) g.drawRect(a, y1, a + max(line, b - a), y0, fill)
                else {
                    g.drawRect(a, y1, b, y1 + line, fill)
                    g.drawRect(a, y0 - line, b, y0, fill)
                    fill.color = faint or (0x6B shl 24)
                    g.drawRect(a, y1, b, y0, fill)
                }
            } else {
                val y = if (s == 1) y1 else y0 - line
                g.drawRect(a, y, b, y + line, fill)
                if (prev != 3 && prev != 2 && prev != s) g.drawRect(a - line / 2, y1, a + line / 2, y0, fill)
                if (s == 1) { fill.color = faint or (0x1A shl 24); g.drawRect(a, y1, b, y0, fill) }
            }
            prev = s
            i = j
        }
        if (view.spp * d < 1.0 / 9 && wave.k == 0) {    // far enough apart to see each sample
            fill.color = color
            fill.isAntiAlias = true
            for (q in from until to) g.drawCircle((origin + (q + 0.5) * size).toFloat(), if (wave.and[q] ushr bit and 1 != 0) y1 + 0.7f * d else y0 - 0.7f * d, 2.3f * d, fill)
            fill.isAntiAlias = false
        }
    }

    /** The same channel of the capture that is being compared: dotted, a bit lower and to be seen over this one. */
    private fun ghost(g: Canvas, r: SignalRow, bit: Int, wave: Wave, offset: Long) {
        val view = v.view
        val w = v.width.toFloat()
        val y1 = r.y + 12.5f * d
        val y0 = r.y + r.height - 5.5f * d
        val step = (1L shl wave.k).toDouble()
        val size = step / view.spp
        val origin = (wave.first * step - offset - view.start) / view.spp
        val from = max(0.0, floor(-origin / size)).toInt()
        val to = min(wave.n.toDouble(), ceil((w - origin) / size)).toInt()
        if (to <= from) return
        val end = min(origin + wave.n * size, (wave.count - offset - view.start) / view.spp).toFloat()
        ghostPath.rewind()
        var i = from
        var prev = 3
        while (i < to) {
            val s = state(wave, i, bit)
            var j = i + 1
            while (j < to && state(wave, j, bit) == s) j++
            val a = (origin + i * size).toFloat()
            val b = if (j < to) (origin + j * size).toFloat() else if (to == wave.n) end else (origin + to * size).toFloat()
            if (s == 2) {
                if (b - a < 2.5f * d) { ghostPath.moveTo(a, y1); ghostPath.lineTo(a, y0) }
                else { fill.color = 0x30FFFFFF; g.drawRect(a, y1, b, y0, fill) }
            } else {
                val y = if (s == 1) y1 else y0
                if (prev != 3 && prev != 2 && prev != s) { ghostPath.moveTo(a, if (prev == 1) y1 else y0); ghostPath.lineTo(a, y) } else ghostPath.moveTo(a, y)
                ghostPath.lineTo(b, y)
            }
            prev = s
            i = j
        }
        g.drawPath(ghostPath, ghostLine)
    }

    private fun error(g: Canvas, r: SignalRow) {
        text.textAlign = Paint.Align.LEFT
        text.color = Warn.toArgb()
        g.drawText(r.error, v.labelWidth + 6 * d, middle(r.y + r.height / 2, text), text)
    }

    private fun middle(y: Float, p: Paint) = y - (p.ascent() + p.descent()) / 2

    private fun annotations(g: Canvas, r: SignalRow, cap: Long) {
        if (r.error.isNotEmpty() && r.key.isEmpty()) { error(g, r); return }
        val data = v.annotations?.takeIf { it.cap == cap }?.runs?.get(r.run)?.get(r.key) ?: return
        val w = v.width.toFloat()
        val left = v.labelWidth
        val y = r.y + 2 * d
        val h = r.height - 5 * d
        val mid = middle(y + h / 2, text)
        text.textAlign = Paint.Align.CENTER
        for (i in data.blockStart.indices) {
            val a = v.x(data.blockStart[i].toDouble())
            val width = max(1.5f * d, v.x(data.blockEnd[i].toDouble()) - a)
            if (a > w || a + width < 0) continue
            fill.color = blocks[data.blockKind[i] % HUES.size]
            g.drawRect(a, y + 3 * d, a + width, y + h - 3 * d, fill)
            val count = data.blockText[i] ?: continue
            val l = max(a, left)
            val q = min(a + width, w)
            if (width > 70 * d && q - l > 60 * d) { text.color = 0xB0FFFFFF.toInt(); g.drawText(count, (l + q) / 2, mid, text) }
        }
        val note = v.note
        for (i in data.start.indices) {
            val a = v.x(data.start[i].toDouble())
            val b = max(v.x(data.end[i].toDouble()), a + 2 * d)
            if (b < 0 || a > w) continue
            val kind = data.kind[i] % HUES.size
            val hot = note != null && note.run == r.run && note.key == r.key && note.start == data.start[i]
            val width = b - a
            fill.color = if (hot) lit[kind] else boxes[kind]
            if (width > 6 * d) {
                fill.isAntiAlias = true
                g.drawRoundRect(a + d / 2, y, b - d / 2, y + h, 4 * d, 4 * d, fill)
                fill.isAntiAlias = false
                stroke.color = if (hot) -1 else borders[kind]
                g.drawRoundRect(a + d / 2, y, b - d / 2, y + h, 4 * d, 4 * d, stroke)
            } else g.drawRect(a, y + 2 * d, b, y + h - 2 * d, fill)
            if (width <= 10 * d) continue
            val l = max(a, left) + 4 * d                // the text stays in sight while its box is
            val q = min(b, w) - 4 * d
            if (q > l) fitting(g, data.texts[i], l, q, mid)
        }
    }

    /** The longest text that fits in [l, q]; if none does, the shortest one cut. */
    private fun fitting(g: Canvas, list: Array<String>, l: Float, q: Float, y: Float) {
        text.color = -1
        val room = q - l
        for (s in list) if (text.measureText(s) <= room) {
            text.textAlign = Paint.Align.CENTER
            g.drawText(s, (l + q) / 2, y, text)
            return
        }
        val s = list.lastOrNull() ?: return
        val dots = text.measureText("…")
        val n = text.breakText(s, true, room - dots, null)
        if (n < 2) return
        text.textAlign = Paint.Align.LEFT
        g.drawText(s, 0, n, l, y, text)
        g.drawText("…", l + text.measureText(s, 0, n), y, text)
    }

    private fun name(g: Canvas, r: SignalRow) {
        val channel = r.channel
        val right = v.labelWidth - 2 * d
        fill.color = 0xC00B1220.toInt()
        g.drawRect(0f, r.y + d, right, r.y + r.height - d, fill)
        fill.color = channel?.color?.toInt() ?: 0xFF5A6B80.toInt()
        g.drawRect(0f, r.y + 3 * d, 3 * d, r.y + r.height - 3 * d, fill)
        label.textAlign = Paint.Align.LEFT
        label.color = channel?.color?.toInt() ?: 0xFFB8C1CF.toInt()
        g.drawText(r.label, 6 * d, middle(r.y + r.height / 2, label), label)
        if (channel != null) {
            label.color = 0xFF8593A8.toInt()
            g.drawText("✎", right - 11 * d, middle(r.y + r.height / 2, label), label)
        }
    }

    private fun pulse(g: Canvas) {                      // arrows from one edge of the pulse to the other
        val pulse = v.pulse ?: return
        if (pulse.from < 0 || pulse.to < 0) return
        val rows = v.rows
        var i = 0
        while (i < rows.size && rows[i].channel?.index != pulse.channel) i++
        if (i == rows.size) return
        val a = v.x(pulse.from.toDouble())
        val b = v.x(pulse.to.toDouble())
        val y = rows[i].y + rows[i].height / 2
        if (b - a < 12 * d) return
        stroke.color = 0xC0FFFFFF.toInt()
        g.drawLine(max(a, 0f), y, min(b, v.width.toFloat()), y, stroke)
        g.drawLine(a + 5 * d, y - 4 * d, a, y, stroke)
        g.drawLine(a + 5 * d, y + 4 * d, a, y, stroke)
        g.drawLine(b - 5 * d, y - 4 * d, b, y, stroke)
        g.drawLine(b - 5 * d, y + 4 * d, b, y, stroke)
    }

    /** A vertical line with its handle at the top. */
    private fun flag(g: Canvas, sample: Long, name: String, color: Int, dashed: Boolean = false) {
        val x = v.x(sample.toDouble())
        if (x < -60 * d || x > v.width + 60 * d) return
        stroke.color = color
        val h = v.height.toFloat()
        if (dashed) {
            var y = 14 * d
            while (y < h) { g.drawLine(x, y, x, min(h, y + 4 * d), stroke); y += 8 * d }
        } else g.drawLine(x, 14 * d, x, h, stroke)
        text.textAlign = Paint.Align.CENTER
        val half = max(8 * d, text.measureText(name) / 2 + 5 * d)
        fill.color = color
        g.drawRoundRect(x - half, d, x + half, 17 * d, 4 * d, 4 * d, fill)
        text.color = 0xFF0B0F14.toInt()
        g.drawText(name, x, middle(9 * d, text), text)
    }

    private fun lines(g: Canvas, rate: Long, trigger: Long) {
        val t = v.tab ?: return
        val view = v.view
        if (trigger >= 0) flag(g, trigger, "T", Warn.toArgb(), true)
        val markers = t.markers
        for (i in markers.indices) flag(g, v.markerSample(i, markers[i]), markers[i].name, Good.toArgb())
        val a = view.cursorA
        val b = view.cursorB
        val color = Accent.toArgb()
        if (a != null && b != null) {
            fill.color = color and 0x00FFFFFF or (0x14 shl 24)
            g.drawRect(v.x(min(a, b).toDouble()), v.rulerHeight, v.x(max(a, b).toDouble()), v.height.toFloat(), fill)
        }
        if (a != null) flag(g, a, "A", color)
        if (b != null) flag(g, b, "B", color)
        if (a == null || b == null) return
        val from = min(a, b)
        val to = max(a, b)
        if (from != cursorFrom || to != cursorTo || rate != cursorRate) {
            cursorFrom = from; cursorTo = to; cursorRate = rate
            val n = to - from
            cursorText = if (rate <= 0) v.context.getString(org.lizardapps.logic.R.string.signals_samples, countText(n))
                else durationText(n.toDouble() / rate, 0.1 / rate) + if (n > 0) "  ·  " + frequencyText(rate.toDouble() / n) else ""
        }
        val xa = v.x(from.toDouble())
        val xb = v.x(to.toDouble())
        val w = v.width.toFloat()
        if (xb <= 0 || xa >= w) return
        text.textAlign = Paint.Align.CENTER
        val half = text.measureText(cursorText) / 2 + 8 * d
        val x = ((max(xa, 0f) + min(xb, w)) / 2).coerceIn(half + 2 * d, max(half + 2 * d, w - half - 2 * d))
        val y = v.height - 16 * d
        fill.color = 0xE80B0F14.toInt()
        g.drawRoundRect(x - half, y - 11 * d, x + half, y + 10 * d, 6 * d, 6 * d, fill)
        stroke.color = color
        g.drawRoundRect(x - half, y - 11 * d, x + half, y + 10 * d, 6 * d, 6 * d, stroke)
        text.color = 0xFFE6EBF2.toInt()
        g.drawText(cursorText, x, middle(y, text), text)
    }

    private fun note(g: Canvas) {
        val note = v.note ?: return
        val pad = 8 * d
        val width = note.layout.width + 2 * pad
        val height = note.layout.height + 2 * pad
        val anchor = v.rulerHeight + note.y - v.scrollTop
        val x = (v.x(note.sample) - width / 2).coerceIn(0f, max(0f, v.width - width))
        val below = anchor + 20 * d
        val y = if (below + height > v.height) max(0f, anchor - height - 20 * d) else below
        fill.color = 0xF2171D25.toInt()
        g.drawRoundRect(x, y, x + width, y + height, 6 * d, 6 * d, fill)
        stroke.color = 0xFF2A3441.toInt()
        g.drawRoundRect(x, y, x + width, y + height, 6 * d, 6 * d, stroke)
        g.save()
        g.translate(x + pad, y + pad)
        note.layout.draw(g)
        g.restore()
    }
}
