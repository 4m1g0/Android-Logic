package org.lizardapps.logic.ui

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.text.StaticLayout
import android.text.TextUtils
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.VelocityTracker
import android.view.View
import android.view.ViewConfiguration
import android.widget.OverScroller
import org.lizardapps.logic.Channel
import org.lizardapps.logic.Lab
import org.lizardapps.logic.Marker
import org.lizardapps.logic.rowOrder
import org.lizardapps.logic.Native
import org.lizardapps.logic.R
import org.lizardapps.logic.Tab
import org.lizardapps.logic.Viewport
import org.json.JSONObject
import java.util.WeakHashMap
import java.util.concurrent.Executors
import kotlin.math.abs
import kotlin.math.floor
import kotlin.math.hypot
import kotlin.math.log2
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.roundToLong

/** What the screen remembers of each [Viewport], which outlives the view. */
private class Memo {
    var handle = 0L
    var fitSpp = -1.0                                   // spp of the last automatic fit: while it is that, the whole capture stays in sight
    var top = 0f
}
private val memos = WeakHashMap<Viewport, Memo>()
private val worker = Executors.newSingleThreadExecutor()

/**
 * The signals of a tab. Drag moves (with fling), pinch zooms in time, double tap zooms in, tap measures a pulse or shows an annotation, long press
 * and drag puts the two cursors. The data are computed outside of the main thread for more than what is seen; meanwhile the last ones are drawn.
 */
internal class SignalView(context: Context) : View(context) {
    var onChannel: (Int) -> Unit = {}
    var tab: Tab? = null
        private set
    var view = Viewport()
        private set
    val density = resources.displayMetrics.density
    val labelWidth = 62 * density
    val rulerHeight = 40 * density
    var rows: List<SignalRow> = emptyList()
        private set
    private var contentHeight = 0f
    private var memo = Memo()
    val scrollTop get() = memo.top
    private val painter = SignalPainter(this)

    // ---- data: `front` is drawn, `back` is filled by the worker
    var wave = Wave()
        private set
    private var waveBack = Wave()
    var ghostWave = Wave()
        private set
    private var ghostBack = Wave()
    var annotations: Annotations? = null
        private set
    private var busy = false
    private val main = Handler(Looper.getMainLooper())
    private val askAgain = Runnable { ask() }

    // ---- what a tap has shown
    var pulse: Pulse? = null
        private set
    var note: Note? = null
        private set
    private var markerTo = -1L                          // where the marker that is being dragged is
    private val edges = LongArray(4)

    /** The tab as it is now: the handles of an older one may be freed. */
    fun current(): Tab? = tab?.let { t -> Lab.state.value.tabs.firstOrNull { it.id == t.id } ?: t }
    val total: Long get() = tab?.let { t -> t.cap?.let { if (t.running && t.setup.limit > 0) max(it.count, t.setup.limit) else it.count } } ?: 0L

    fun show(tab: Tab, view: Viewport) {
        val changed = tab !== this.tab || view !== this.view
        if (tab.id != this.tab?.id) { scroller.forceFinished(true); clearTips() }
        this.tab = tab
        this.view = view
        memo = memos.getOrPut(view) { Memo() }
        val handle = tab.cap?.handle ?: 0L
        if (handle != memo.handle) {                    // what was measured belongs to the capture that was there
            memo.handle = handle
            wave.handle = 0                             // the address of a freed capture can be given to a new one
            ghostWave.handle = 0
            annotations = null
            clearTips()
        }
        val hide = if (view.showAll) emptySet() else view.quiet
        if (changed || hide != hidden) {
            hidden = hide
            layoutRows()
        }
        reveal()
        follow()
        changed()
    }

    private var hidden = emptySet<Int>()                // the quiet channels that are left out

    private fun reveal() {
        val id = view.reveal ?: return
        val run = tab?.decoders?.firstOrNull { it.setup.id == id }?.handle ?: return
        val row = rows.firstOrNull { it.run == run && it.channel == null } ?: return
        if (height <= 0) return
        memo.top = row.y
        scrollDown(0f)
        view.reveal = null
    }

    private fun follow() {
        if (width <= 0) return
        view.width = width
        val t = tab ?: return
        val cap = t.cap ?: return
        val total = total
        if (total <= 0 || cap.count <= 0) return
        if (view.spp == 0.0 || view.follow && view.spp == memo.fitSpp) {
            view.fit(total)
            memo.fitSpp = view.spp
        } else if (t.running && view.follow && cap.count > view.end) view.start = cap.count - view.spp * width
    }

    private fun changed() {
        ask()
        invalidate()
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        follow()
        scrollDown(0f)
        changed()
    }

    // ---- rows
    private fun layoutRows() {
        val t = tab ?: return
        val out = ArrayList<SignalRow>()
        var y = 0f
        val space = labelWidth - 8 * density
        fun short(s: String) = TextUtils.ellipsize(s, painter.label, space, TextUtils.TruncateAt.END).toString()
        val catalogue = Lab.catalogue
        for (key in rowOrder(t)) {
            if (key.startsWith("c")) {
                val c = t.channels.firstOrNull { "c${it.index}" == key && it.index !in hidden } ?: continue
                val h = 46 * density
                // room for the pencil that says that the name can be changed
                val name = TextUtils.ellipsize(c.name, painter.label, space - 12 * density, TextUtils.TruncateAt.END).toString()
                out += SignalRow(y, h, c, name, c.name)
                y += h
                continue
            }
            val d = t.decoders.firstOrNull { "d${it.setup.id}" == key } ?: continue
            val names = d.setup.stack.joinToString(" › ") { catalogue[it.id]?.name ?: it.id }
            val list = d.setup.stack.flatMapIndexed { i, layer -> catalogue[layer.id]?.rows.orEmpty().mapIndexed { j, r -> Triple("$i.$j", r.name, layer.id) } }
                .filter { it.first !in d.setup.hidden }
            // an empty row is not worth its space, except the first one, which is the title
            val some = list.filter { (d.status.counts[it.first] ?: 0) > 0 }
            val last = d.setup.stack.lastOrNull()?.id.orEmpty()
            y += 4 * density
            some.ifEmpty { listOf(Triple("", "", last)) }.forEachIndexed { i, (key, name, decoder) ->
                val state = if (i > 0) "" else if (d.status.error.isNotEmpty()) "⚠ " else if (!d.status.done) "… " else ""
                val label = name.ifEmpty { catalogue[last]?.name ?: last }
                val h = 26 * density
                out += SignalRow(y, h, null, short(state + label), if (name.isEmpty()) names else "$names · $name", d.handle, key, decoder, if (i == 0) d.status.error else "")
                y += h
            }
            y += 4 * density
        }
        rows = out
        contentHeight = y
        scrollDown(0f)
    }

    private fun bubble(text: String, most: Int): StaticLayout {
        val widest = text.split('\n').maxOf { painter.tip.measureText(it) }.toInt() + 1
        return StaticLayout.Builder.obtain(text, 0, text.length, painter.tip, max(1, min(widest, most))).build()
    }

    // ---- data
    private var jobCap = 0L
    private var jobGhost = 0L
    private var jobRuns: List<Long> = emptyList()
    private var jobK = 0
    private var jobWave = false
    private var jobGhostWave = false
    private var jobAnnotations = false
    private var jobFrom = 0L                            // range of the columns, in columns of 2^k samples
    private var jobColumns = 0
    private var jobGhostFrom = 0L
    private var jobOffset = 0L
    private var jobCount = 0L
    private var jobGhostCount = 0L
    private var jobA = 0.0                              // range and samples per pixel of the annotations
    private var jobB = 0.0
    private var jobSpp = 0.0
    private var jobVersion = 0L
    private var newAnnotations: Annotations? = null

    /** Asks the worker for what is missing. One request at a time: what changes meanwhile is asked when it answers. */
    private fun ask() {
        if (busy || width <= 0) return
        val t = current() ?: return
        val cap = t.cap ?: return
        val spp = view.spp
        if (cap.count <= 0 || spp <= 0) return
        val span = width * spp
        val a = max(0.0, view.start)
        val b = min(cap.count.toDouble(), view.start + span)
        val k = max(0, floor(log2(spp) + 1e-9).toInt())
        val step = (1L shl k).toDouble()
        val room = width * 4 + 8
        val from = floor(max(0.0, view.start - span / 2) / step).toLong()
        val n = min(room.toLong(), floor((view.start + span * 1.5) / step).toLong() - from + 2).toInt()

        jobWave = b > a && !wave.covers(cap.handle, k, a, b, cap.count)
        val ghost = view.ghost
        val other = ghost?.let { g -> Lab.state.value.tabs.firstNotNullOfOrNull { x -> x.cap?.takeIf { it.handle == g.first } } }
        var ghostFrom = 0L
        var ghostN = 0
        jobGhostWave = false
        if (ghost != null && other != null) {
            val ga = max(0.0, view.start + ghost.second)
            val gb = min(other.count.toDouble(), view.start + span + ghost.second)
            ghostFrom = floor(max(0.0, view.start + ghost.second - span / 2) / step).toLong()
            ghostN = min(room.toLong(), floor((view.start + ghost.second + span * 1.5) / step).toLong() - ghostFrom + 2).toInt()
            jobGhostWave = gb > ga && !ghostWave.covers(other.handle, k, ga, gb, other.count)
        }

        val runs = t.decoders.map { it.handle }.filter { it != 0L }
        var version = 0L
        for (d in t.decoders) version = (version * 31 + d.handle) * 31 + d.status.version
        val old = annotations
        jobAnnotations = false
        if (runs.isNotEmpty() && b > a) {
            val fits = old != null && old.cap == cap.handle && old.a <= a && old.b >= b && spp * density / old.spp in 0.6..1.5
            if (!fits) jobAnnotations = true
            else if (old!!.version != version) {
                val since = SystemClock.uptimeMillis() - old.time
                if (since >= 150) jobAnnotations = true else { removeCallbacks(askAgain); postDelayed(askAgain, 160 - since) }
            }
        }
        if (!jobWave && !jobGhostWave && !jobAnnotations) return

        jobCap = cap.handle; jobK = k; jobFrom = from; jobColumns = max(0, n); jobCount = cap.count
        jobGhost = other?.handle ?: 0L; jobGhostFrom = ghostFrom; jobGhostCount = other?.count ?: 0L; jobOffset = ghost?.second ?: 0L
        if (jobGhostWave) ghostBack.room(room)
        if (jobWave) waveBack.room(room)
        jobGhostWave = jobGhostWave && ghostN > 0
        if (jobGhostWave) ghostColumns = ghostN
        jobRuns = runs; jobVersion = version
        jobA = max(0.0, view.start - span / 2); jobB = view.start + span * 1.5; jobSpp = spp * density
        busy = true
        worker.execute(job)
    }
    private var ghostColumns = 0

    private val job = Runnable {
        try {
            if (jobWave) waveBack.load(jobCap, jobK, jobFrom, jobColumns, jobCount)
            if (jobGhostWave) ghostBack.load(jobGhost, jobK, jobGhostFrom, ghostColumns, jobGhostCount)
            if (jobAnnotations) {
                val byRun = jobRuns.associateWith { parseAnnotations(JSONObject(String(Native.decodeView(it, jobA, jobB, jobSpp)))) }
                newAnnotations = Annotations(jobCap, jobA, jobB, jobSpp, jobVersion, SystemClock.uptimeMillis(), byRun)
            }
        } finally {
            main.post(done)
        }
    }

    private val done = Runnable {
        busy = false
        if (jobWave) wave = waveBack.also { waveBack = wave }
        if (jobGhostWave) ghostWave = ghostBack.also { ghostBack = ghostWave }
        if (jobAnnotations) annotations = newAnnotations
        newAnnotations = null
        changed()
    }

    // ---- drawing
    override fun onDraw(canvas: Canvas) = painter.draw(canvas)

    fun markerSample(i: Int, m: Marker) = if (markerTo >= 0 && i == grabbed) markerTo else m.sample

    fun x(sample: Double) = ((sample - view.start) / view.spp).toFloat()
    private fun at(x: Float) = view.start + x * view.spp

    private fun rowAt(y: Float): SignalRow? {
        if (y < rulerHeight) return null
        val at = y - rulerHeight + memo.top
        return rows.firstOrNull { at >= it.y && at < it.y + it.height }
    }

    // ---- moving
    private fun scrollDown(dy: Float) {
        memo.top = (memo.top + dy).coerceIn(0f, max(0f, contentHeight - (height - rulerHeight)))
    }

    private fun limit() {
        val span = width * view.spp
        val margin = span * 0.9
        view.start = view.start.coerceIn(-margin, max(0.0, total - span) + margin)
    }

    private fun pan(dx: Float, dy: Float) {
        scrollDown(-dy)
        if (view.spp > 0 && total > 0 && dx != 0f) {
            view.start -= dx * view.spp
            view.follow = false
            limit()
        }
    }

    private fun zoom(factor: Double, atPixel: Float) {
        if (view.spp <= 0 || total <= 0) return
        view.zoom(factor, atPixel.toDouble(), total)
        limit()
    }

    private fun clearTips() {
        pulse = null
        note = null
    }

    // ---- measuring
    /** The nearest edge of the channel under the finger, if it is close; otherwise the sample under it. */
    private fun snap(x: Float, y: Float): Long {
        val cap = current()?.cap ?: return 0
        val s = at(x)
        val channel = rowAt(y)?.channel
        if (channel != null && s >= 0 && s < cap.count && Native.edges(cap.handle, channel.index, s.toLong(), edges) >= 0) {
            var best = -1L
            for (e in longArrayOf(edges[1], edges[2])) if (e >= 0 && (best < 0 || abs(e - s) < abs(best - s))) best = e
            if (best >= 0 && abs(best - s) / view.spp <= 24 * density) return best
        }
        return s.roundToLong().coerceIn(0, cap.count)
    }

    private fun measurePulse(channel: Channel, sample: Double) {
        val cap = current()?.cap ?: return
        val s = floor(sample).toLong()
        if (s < 0 || s >= cap.count) return
        val level = Native.edges(cap.handle, channel.index, s, edges)
        if (level < 0) return
        val (pp, p, n, nn) = edges
        fun span(samples: Long) = if (cap.rate > 0) durationText(samples.toDouble() / cap.rate, 0.1 / cap.rate) else context.getString(R.string.signals_samples, countText(samples))
        val word = context.getString(if (level == 1) R.string.signals_high else R.string.signals_low)
        val lines = ArrayList<String>()
        if (p < 0 || n < 0) lines += if (p < 0 && n < 0) context.getString(if (level == 1) R.string.signals_always_high else R.string.signals_always_low)
            else "$word, " + context.getString(if (p < 0) R.string.signals_from_start else R.string.signals_until_end)
        else {
            lines += "$word  ${span(n - p)}"
            val a = if (nn >= 0) p else pp
            val b = if (nn >= 0) nn else n
            if (a >= 0) {
                val period = b - a
                val high = if (level == 1) n - p else period - (n - p)
                lines += context.getString(R.string.signals_period, span(period)) + if (cap.rate > 0) "  ·  " + frequencyText(cap.rate.toDouble() / period) else ""
                lines += context.getString(R.string.signals_duty, String.format(java.util.Locale.ROOT, "%.1f", 100.0 * high / period))
            }
        }
        pulse = Pulse(channel.index, p, n)
        note = Note(bubble(lines.joinToString("\n"), width - (24 * density).toInt()), sample, rows.first { it.channel?.index == channel.index }.run { y + height / 2 })
    }

    private fun showAnnotation(row: SignalRow, x: Float) {
        val cap = current()?.cap ?: return
        val data = annotations?.takeIf { it.cap == cap.handle }?.runs?.get(row.run)?.get(row.key) ?: return
        val s = at(x)
        val i = data.start.indices.firstOrNull { s >= data.start[it] && s < max(data.end[it].toDouble(), data.start[it] + 3 * density * view.spp) } ?: return
        val n = data.end[i] - data.start[i]
        val duration = if (cap.rate > 0) durationText(n.toDouble() / cap.rate, 0.1 / cap.rate) else context.getString(R.string.signals_samples, countText(n))
        val kind = Lab.catalogue[row.decoder]?.annotations?.getOrNull(data.kind[i]).orEmpty()
        val text = data.texts[i].firstOrNull().orEmpty() + "\n" + (if (kind.isEmpty()) duration else "$kind · $duration")
        note = Note(bubble(text, width - (24 * density).toInt()), s, row.y + row.height / 2, row.run, row.key, data.start[i])
    }

    private fun tap(x: Float, y: Float) {
        clearTips()
        val row = rowAt(y) ?: return
        val channel = row.channel
        if (x < labelWidth) {
            if (channel != null) onChannel(channel.index)
            else note = Note(bubble(row.full, width - (24 * density).toInt()), at(x), row.y + row.height / 2)
            performClick()
        } else if (channel != null) measurePulse(channel, at(x))
        else showAnnotation(row, x)
    }

    // ---- touch
    private enum class Mode { IDLE, PRESS, PAN, PINCH, CURSOR, MARKER, MEASURE, DONE }
    private val slop = ViewConfiguration.get(context).scaledTouchSlop
    private val scroller = OverScroller(context)
    private var tracker: VelocityTracker? = null
    private var mode = Mode.IDLE
    private var grabbed = 0                             // index of the cursor or marker
    private var moved = false
    private var downX = 0f
    private var downY = 0f
    private var lastX = 0f
    private var lastY = 0f
    private var spread = 0f
    private var tapTime = 0L
    private var tapX = 0f
    private var tapY = 0f
    private var flungX = 0
    private var flungY = 0

    private val longPress = Runnable {
        if (mode == Mode.CURSOR) {                      // long press on a handle removes the cursors
            view.cursorA = null
            view.cursorB = null
            mode = Mode.DONE
        } else if (mode == Mode.PRESS && (current()?.cap?.count ?: 0) > 0 && view.spp > 0 && downX >= labelWidth) {
            clearTips()
            val s = snap(downX, downY)
            view.cursorA = s
            view.cursorB = s
            mode = Mode.MEASURE
        } else return@Runnable
        performHapticFeedback(HapticFeedbackConstants.LONG_PRESS)
        changed()
    }

    private val fling = object : Runnable {
        override fun run() {
            if (!scroller.computeScrollOffset()) return
            pan((scroller.currX - flungX).toFloat(), (scroller.currY - flungY).toFloat())
            flungX = scroller.currX
            flungY = scroller.currY
            changed()
            postOnAnimation(this)
        }
    }

    /** The cursor or marker whose handle, at the top, is under the finger. */
    private fun grab(x: Float, y: Float): Boolean {
        if (y > rulerHeight || view.spp <= 0) return false
        var best = 24 * density
        var found = Mode.PRESS
        fun look(sample: Long, what: Mode, i: Int) {
            val d = abs(x(sample.toDouble()) - x)
            if (d < best) { best = d; found = what; grabbed = i }
        }
        tab?.markers?.forEachIndexed { i, m -> look(m.sample, Mode.MARKER, i) }
        view.cursorA?.let { look(it, Mode.CURSOR, 0) }
        view.cursorB?.let { look(it, Mode.CURSOR, 1) }
        mode = found
        return found != Mode.PRESS
    }

    private fun drag(sample: Long) {
        val s = sample.coerceIn(0, current()?.cap?.count ?: 0)
        if (mode == Mode.CURSOR) { if (grabbed == 0) view.cursorA = s else view.cursorB = s }
        else markerTo = s
    }

    private fun dropMarker() {
        val markers = tab?.markers.orEmpty()
        if (markerTo >= 0 && grabbed in markers.indices) Lab.setMarkers(markers.mapIndexed { i, m -> if (i == grabbed) Marker(markerTo, m.name) else m })
        markerTo = -1
    }

    /** Middle of the fingers and how far apart they are horizontally; [skip]: the one that is being lifted. */
    private fun measureFingers(e: MotionEvent, skip: Int = -1) {
        var n = 0
        var sx = 0f
        var sy = 0f
        for (i in 0 until e.pointerCount) if (i != skip) { sx += e.getX(i); sy += e.getY(i); n++ }
        lastX = sx / n
        lastY = sy / n
        var d = 0f
        for (i in 0 until e.pointerCount) if (i != skip) d += abs(e.getX(i) - lastX)
        spread = max(24 * density, d / n * 2)           // closer than this the ratio of distances is noise
    }

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(e: MotionEvent): Boolean {
        parent.requestDisallowInterceptTouchEvent(true)
        tracker = (tracker ?: VelocityTracker.obtain()).also { it.addMovement(e) }
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                val stopped = !scroller.isFinished
                scroller.forceFinished(true)
                removeCallbacks(fling)
                measureFingers(e)
                downX = e.x
                downY = e.y
                moved = stopped                         // touching a fling only stops it
                if (!grab(e.x, e.y)) mode = Mode.PRESS
                postDelayed(longPress, ViewConfiguration.getLongPressTimeout().toLong())
            }
            MotionEvent.ACTION_POINTER_DOWN, MotionEvent.ACTION_POINTER_UP -> {
                removeCallbacks(longPress)
                if (mode == Mode.PRESS || mode == Mode.PAN || mode == Mode.PINCH) mode = Mode.PINCH
                measureFingers(e, if (e.actionMasked == MotionEvent.ACTION_POINTER_UP) e.actionIndex else -1)
            }
            MotionEvent.ACTION_MOVE -> {
                val fromX = lastX
                val fromY = lastY
                val before = spread
                measureFingers(e)
                if (!moved && mode != Mode.PINCH && hypot(e.x - downX, e.y - downY) <= slop) {
                    if (mode == Mode.PRESS) { lastX = fromX; lastY = fromY }        // not yet a drag: keep the origin
                    return true
                }
                if (!moved && mode != Mode.MEASURE) removeCallbacks(longPress)
                moved = true
                when (mode) {
                    Mode.PRESS, Mode.PAN -> {
                        mode = Mode.PAN
                        clearTips()
                        pan(if (view.follow && abs(e.x - downX) < 3 * slop) 0f else lastX - fromX, lastY - fromY)
                    }
                    Mode.PINCH -> {
                        clearTips()
                        if (e.pointerCount > 1) zoom((before / spread).toDouble(), fromX)
                        pan(lastX - fromX, lastY - fromY)
                    }
                    Mode.MEASURE -> view.cursorB = snap(e.x, e.y)
                    Mode.CURSOR, Mode.MARKER -> drag(at(e.x).roundToLong())
                    else -> {}
                }
                changed()
            }
            MotionEvent.ACTION_UP -> {
                removeCallbacks(longPress)
                when {
                    mode == Mode.PRESS && !moved -> release(e)
                    mode == Mode.PAN -> {
                        val t = tracker!!
                        t.computeCurrentVelocity(1000, ViewConfiguration.get(context).scaledMaximumFlingVelocity.toFloat())
                        if (hypot(t.xVelocity, t.yVelocity) > ViewConfiguration.get(context).scaledMinimumFlingVelocity) {
                            flungX = 0
                            flungY = 0
                            val vx = if (abs(t.xVelocity) < abs(t.yVelocity) / 3) 0 else t.xVelocity.roundToInt()
                            scroller.fling(0, 0, vx, t.yVelocity.roundToInt(), -1_000_000, 1_000_000, -1_000_000, 1_000_000)
                            postOnAnimation(fling)
                        }
                    }
                    (mode == Mode.CURSOR || mode == Mode.MARKER) && moved -> { drag(snap(e.x, e.y)); dropMarker() }
                }
                end()
                changed()
            }
            MotionEvent.ACTION_CANCEL -> { removeCallbacks(longPress); markerTo = -1; end(); invalidate() }
        }
        return true
    }

    private fun end() {
        mode = Mode.IDLE
        tracker?.recycle()
        tracker = null
    }

    private fun release(e: MotionEvent) {
        val double = e.eventTime - tapTime < ViewConfiguration.getDoubleTapTimeout() && hypot(e.x - tapX, e.y - tapY) < 32 * density
        if (double && e.x >= labelWidth) {
            clearTips()
            zoom(0.5, e.x)
            tapTime = 0
        } else {
            tapTime = e.eventTime
            tapX = e.x
            tapY = e.y
            tap(e.x, e.y)
        }
    }

    override fun onDetachedFromWindow() {
        removeCallbacks(longPress)
        removeCallbacks(fling)
        removeCallbacks(askAgain)
        scroller.forceFinished(true)
        super.onDetachedFromWindow()
    }
}
