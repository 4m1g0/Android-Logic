package org.lizardapps.logic

import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableDoubleStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import org.json.JSONObject

/** Rates of the FX2 analyzers and of the demo signals. */
val FX2_RATES = listOf(20_000L, 25_000, 50_000, 100_000, 200_000, 250_000, 500_000, 1_000_000, 2_000_000, 3_000_000, 4_000_000, 6_000_000, 8_000_000, 12_000_000, 16_000_000, 24_000_000)
val DEMO_RATES = listOf(100_000L, 200_000, 500_000, 1_000_000, 2_000_000, 4_000_000, 8_000_000, 12_000_000, 16_000_000, 24_000_000)
/** Order of the wires of the analyzer: brown, red, orange... */
val WIRE_COLORS = listOf(0xFFC08A5A, 0xFFFF6B6B, 0xFFFFB84D, 0xFFF2E35C, 0xFF3DDC97, 0xFF4CC2FF, 0xFFC792EA, 0xFFB8C1CF)

enum class Device { FX2, DEMO }

/** trigger: "" none, "0" low, "1" high, "r" rising, "f" falling, "e" any edge */
data class Channel(val index: Int, val name: String = "D$index", val color: Long = WIRE_COLORS[index % 8], val on: Boolean = true, val trigger: String = "")

/** Settings of the next capture. limit: samples, 0 = until stopped. trigger: pulse or protocol trigger as in weblogic/triggers.py, instead of those of the channels. */
data class Setup(val device: Device = Device.FX2, val rate: Long = 4_000_000, val limit: Long = 4_000_000, val pre: Double = 0.1, val loop: Boolean = false, val trigger: JSONObject? = null)

/** What the catalogue says of a decoder (srd.describe). */
data class DecoderInfo(
    val id: String, val name: String, val longname: String, val desc: String, val tags: List<String>, val inputs: List<String>, val outputs: List<String>,
    val channels: List<PinInfo>, val options: List<OptionInfo>, val annotations: List<String>, val rows: List<RowInfo>, val binary: List<String>,
)
data class PinInfo(val id: String, val name: String, val desc: String, val required: Boolean)
/** default and values: String, Int/Long, Double or Boolean */
data class OptionInfo(val id: String, val desc: String, val default: Any, val values: List<Any>)
data class RowInfo(val id: String, val name: String, val classes: List<Int>)

/** One level of a stack; only the first one has channels (id of the pin -> channel) and initial levels. */
data class Layer(val id: String, val options: Map<String, Any> = emptyMap(), val channels: Map<String, Int> = emptyMap(), val initial: Map<String, Int> = emptyMap())
/** hidden: rows that are not drawn, as "level.row" */
data class DecoderSetup(val id: String, val stack: List<Layer>, val hidden: Set<String> = emptySet())

data class DecodeStatus(val pos: Long = 0, val done: Boolean = false, val error: String = "", val version: Long = 0, val counts: Map<String, Int> = emptyMap(),
                        val binary: Map<String, Long> = emptyMap(), val meta: List<Triple<Int, String, String>> = emptyList())
/** handle: for [Native], 0 = there is no capture yet */
data class DecoderRun(val setup: DecoderSetup, val handle: Long = 0, val status: DecodeStatus = DecodeStatus())

enum class CapState { STARTING, WAITING, RUNNING, DONE, FAILED }
/** handle: for [Native]; it lives as long as this tab shows it */
data class CapInfo(val handle: Long, val folder: String, val count: Long = 0, val state: CapState = CapState.STARTING, val trigger: Long = -1, val unit: Int = 1, val rate: Long = 0, val seen: Long = 0, val message: String = "")

/** A tab. It is immutable: [Lab] publishes a new one with every change. waits: what the trigger waits for, to show. */
data class Tab(
    val id: String, val name: String, val channels: List<Channel> = List(8) { Channel(it) }, val setup: Setup = Setup(), val decoders: List<DecoderRun> = emptyList(),
    val cap: CapInfo? = null, val running: Boolean = false, val busy: Boolean = false, val saved: Boolean = true, val markers: List<Marker> = emptyList(), val waits: String = "",
    /** Order of the rows, as "c<channel>" and "d<decoder id>"; see [rowOrder]. */
    val order: List<String> = emptyList(),
)
data class Marker(val sample: Long, val name: String)

/** The rows from top to bottom, as web-logic places them: what is not in the saved order goes at the end, a decoder below the last channel it uses. */
fun rowOrder(tab: Tab): List<String> {
    val keys = tab.channels.filter { it.on }.map { "c${it.index}" } + tab.decoders.map { "d${it.setup.id}" }
    val order = tab.order.filter { it in keys }.distinct().toMutableList()
    for (key in keys) if (key !in order) {
        val used = tab.decoders.firstOrNull { "d${it.setup.id}" == key }?.setup?.stack?.get(0)?.channels?.values.orEmpty()
        val last = used.maxOfOrNull { order.indexOf("c$it") } ?: -1
        if (last >= 0) order.add(last + 1, key) else order.add(key)
    }
    return order
}

/** connected: name of the analyzer that is plugged in; unsupported: a Saleae that does not work here */
data class LabState(val tabs: List<Tab> = emptyList(), val current: String = "", val connected: String? = null, val unsupported: String? = null, val python: PythonState = PythonState.STARTING) {
    val tab get() = tabs.firstOrNull { it.id == current }
}
enum class PythonState { STARTING, READY, FAILED }

/** What part of a capture is seen: owned by the screen, one for each tab, shared by the signals and the panels. In samples. */
class Viewport {
    var start by mutableDoubleStateOf(0.0)
    /** Samples per pixel; 0 = nothing seen yet: the whole capture is shown. */
    var spp by mutableDoubleStateOf(0.0)
    var width by mutableStateOf(1)
    var cursorA by mutableStateOf<Long?>(null)
    var cursorB by mutableStateOf<Long?>(null)
    /** While capturing, the end stays on the screen until the user moves. */
    var follow by mutableStateOf(true)
    /** The other capture of a comparison, drawn dotted: handle, and samples to add to this one's to get the other's. */
    var ghost by mutableStateOf<Pair<Long, Long>?>(null)
    val end get() = start + spp * width
    /** Channels without a single change: not drawn until [showAll]. */
    var quiet by mutableStateOf(emptySet<Int>())
    var showAll by mutableStateOf(false)
    /** A decoder that was just added from what was found, and the panel that shows its result. */
    var found by mutableStateOf<Pair<String, Int>?>(null)
    /** The decoder whose rows the signals have to scroll to. */
    var reveal by mutableStateOf<String?>(null)

    fun fit(count: Long) { if (count > 0) { spp = count.toDouble() / width; start = 0.0 } }
    /** Puts a sample in the middle; with [span], this many samples are seen. */
    fun goTo(sample: Long, span: Double? = null) { if (span != null) spp = (span / width).coerceAtLeast(0.01); start = sample - spp * width / 2; follow = false }
    fun zoom(factor: Double, atPixel: Double, count: Long) {
        val s = start + atPixel * spp
        spp = (spp * factor).coerceIn(0.01, maxOf(0.01, count.toDouble() / width * 1.2))
        start = s - atPixel * spp
        follow = false
    }
}

/** What a channel waits for, in words. */
fun edgeName(trigger: String): Int = when (trigger) {
    "0" -> R.string.signals_trigger_low
    "1" -> R.string.signals_trigger_high
    "r" -> R.string.signals_trigger_rising
    "f" -> R.string.signals_trigger_falling
    "e" -> R.string.signals_trigger_any
    else -> R.string.signals_trigger_none
}

/** 1.25 ms, 40 ns... */
fun timeText(seconds: Double): String {
    val a = kotlin.math.abs(seconds)
    val (f, u) = when { a == 0.0 -> 1.0 to "s"; a < 1e-6 -> 1e9 to "ns"; a < 1e-3 -> 1e6 to "µs"; a < 1.0 -> 1e3 to "ms"; else -> 1.0 to "s" }
    return trimmed(seconds * f) + " " + u
}
/** 115.2 kHz, 4 MHz... */
fun rateText(v: Double, unit: String = "Hz"): String {
    val (f, u) = when { v >= 1e6 -> 1e-6 to "M"; v >= 1e3 -> 1e-3 to "k"; else -> 1.0 to "" }
    return trimmed(v * f) + " " + u + unit
}
private fun trimmed(v: Double): String {
    val a = kotlin.math.abs(v)
    val s = String.format(java.util.Locale.ROOT, if (a >= 100) "%.2f" else if (a >= 10) "%.3f" else "%.4f", v)
    return s.trimEnd('0').trimEnd('.').let { if (it == "-0") "0" else it }      // a tiny negative
}
