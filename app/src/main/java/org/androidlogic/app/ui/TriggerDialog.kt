package org.androidlogic.app.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Checkbox
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.FilterChip
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlin.math.roundToInt
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.androidlogic.app.Lab
import org.androidlogic.app.Native
import org.androidlogic.app.R
import org.androidlogic.app.Tab
import org.androidlogic.app.timeText
import org.json.JSONArray
import org.json.JSONObject

private val TIME = Regex("([\\d.]+)\\s*(ns|us|µs|ms|s)")

/** "20 us" → seconds, or null. */
private fun parseTime(s: String): Double? {
    val m = TIME.matchEntire(s.trim().lowercase().replace(',', '.')) ?: return null
    val v = m.groupValues[1].toDoubleOrNull()?.takeIf { it > 0 } ?: return null
    return v * mapOf("ns" to 1e-9, "us" to 1e-6, "µs" to 1e-6, "ms" to 1e-3, "s" to 1.0).getValue(m.groupValues[2])
}

/** The fields of one kind of trigger, as triggers.clean reads them. Widths are kept as typed; null = no channel chosen. */
private class Fields(first: Map<String, Any?>) {
    private var map by mutableStateOf(first)
    operator fun get(k: String) = map[k]
    operator fun set(k: String, v: Any?) { map = map + (k to v) }
    fun text(k: String) = map[k]?.toString().orEmpty()
    fun json(type: String) = JSONObject().put("type", type).also { o -> for ((k, v) in map) o.put(k, v ?: JSONObject.NULL) }
}

/** Fills in what is already known from the decoders, the names of the channels and the trigger in use. */
private fun defaults(tab: Tab): Map<String, Fields> {
    fun byName(vararg n: String) = tab.channels.firstOrNull { c -> c.name.lowercase().filter { it.isLetterOrDigit() } in n }?.index
    fun dec(id: String) = tab.decoders.firstOrNull { it.setup.stack[0].id == id }?.setup?.stack?.get(0)
    fun num(v: Any?) = (v as? Number)?.toInt()
    val uart = dec("uart")
    val i2c = dec("i2c")?.channels.orEmpty()
    val spi = dec("spi")
    val so = spi?.options.orEmpty()
    val sc = spi?.channels.orEmpty()
    val u = uart?.options.orEmpty()
    val v = mapOf(
        "pulse" to mutableMapOf<String, Any?>("ch" to 0, "level" to "1", "op" to "shorter", "min" to "1 µs", "max" to "1 µs"),
        "uart" to mutableMapOf<String, Any?>("ch" to (uart?.channels?.get("rx") ?: uart?.channels?.get("tx") ?: byName("rx", "tx", "uart") ?: 0),
            "baud" to (num(u["baudrate"]) ?: 115200).toString(), "bits" to (num(u["data_bits"]) ?: 8).coerceIn(5, 8),
            "parity" to (u["parity"]?.takeIf { it == "even" || it == "odd" } ?: "none"), "invert" to (u["invert_rx"] == "yes"), "match" to "data", "data" to ""),
        "i2c" to mutableMapOf<String, Any?>("scl" to (i2c["scl"] ?: byName("scl")), "sda" to (i2c["sda"] ?: byName("sda")), "match" to "nack", "addr" to "",
            "rw" to "any", "where" to "start", "data" to ""),
        "spi" to mutableMapOf<String, Any?>("clk" to (sc["clk"] ?: byName("clk", "sck", "sclk")), "data_ch" to (sc["mosi"] ?: sc["miso"] ?: byName("mosi", "miso")),
            "cs" to (sc["cs"] ?: byName("cs", "ss", "ncs", "cs0")), "cs_high" to (so["cs_polarity"] == "active-high"),
            "mode" to 2 * (num(so["cpol"]) ?: 0) + (num(so["cpha"]) ?: 0), "lsb" to (so["bitorder"] == "lsb-first"), "where" to "start", "data" to ""),
    )
    tab.setup.trigger?.let { now ->
        val of = v[now.optString("type")] ?: return@let
        for (k in of.keys.toList()) {
            if (!now.has(k)) continue
            val x = now.get(k).takeIf { it != JSONObject.NULL }
            of[k] = when (k) {
                "min", "max" -> (x as? Number)?.toDouble()?.takeIf { it > 0 }?.let(::timeText) ?: of[k]
                "addr" -> (x as? Number)?.let { "%02X".format(it.toInt()) } ?: x?.toString().orEmpty()
                "baud" -> x.toString()
                else -> x
            }
        }
    }
    return v.mapValues { Fields(it.value) }
}

/** Levels and edges of the channels, pulses, and UART, I2C and SPI triggers. */
@OptIn(ExperimentalLayoutApi::class)
@Composable
fun TriggerDialog(tab: Tab, onClose: () -> Unit) {
    var type by remember { mutableStateOf(tab.setup.trigger?.optString("type") ?: "pins") }
    val v = remember { defaults(tab) }
    var pins by remember { mutableStateOf(tab.channels.associate { it.index to it.trigger }) }
    var error by remember { mutableStateOf("") }
    var checking by remember { mutableStateOf(false) }
    val scope = rememberCoroutineScope()
    val widthUnit = stringResource(R.string.main_width_unit)
    // the simple cases: nothing, one edge of one channel, or a byte of a serial line
    var advanced by remember {
        val set = tab.channels.map { it.trigger }.filter { it.isNotEmpty() }
        val now = tab.setup.trigger
        mutableStateOf(if (now == null) set.size > 1 || set.any { it == "0" || it == "1" } else now.optString("type") != "uart" || now.optString("match") == "error")
    }

    fun use() {
        if (type == "pins") {
            for (c in tab.channels) if (pins[c.index] != c.trigger) Lab.setChannel(c.index) { it.copy(trigger = pins[c.index].orEmpty()) }
            Lab.setSetup { it.copy(trigger = null) }
            onClose()
            return
        }
        val f = v.getValue(type)
        val spec = f.json(type)
        if (type == "pulse") {
            val op = f.text("op")
            for (k in listOf("min", "max")) {
                val t = parseTime(f.text(k))
                if (t == null && !(k == "min" && op == "shorter") && !(k == "max" && op == "longer")) {
                    error = widthUnit
                    return
                }
                spec.put(k, t ?: 0.0)
            }
        }
        if (type == "uart") spec.put("baud", f.text("baud").toIntOrNull() ?: 0)
        checking = true
        scope.launch {
            val names = JSONArray(tab.channels.map { it.name }).toString()
            val r = withContext(Dispatchers.Default) { JSONObject(String(Native.checkTrigger(spec.toString(), names, tab.setup.rate))) }
            checking = false
            val good = r.optJSONObject("trigger")
            if (good == null) error = r.optString("error") else {
                Lab.setSetup { it.copy(trigger = good) }
                onClose()
            }
        }
    }

    AlertDialog(
        onDismissRequest = onClose,
        confirmButton = { TextButton(::use, enabled = !checking) { Text(stringResource(R.string.main_use)) } },
        dismissButton = { TextButton(onClose) { Text(stringResource(R.string.main_cancel)) } },
        title = { Text(stringResource(R.string.guide_start_when)) },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()), Arrangement.spacedBy(6.dp)) {
                if (!advanced) Simple(tab, type, pins, v.getValue("uart"), { error = "" }) { t, p -> type = t; pins = p }
                TextButton({ advanced = !advanced }) { Text((if (advanced) "▾ " else "▸ ") + stringResource(R.string.guide_advanced)) }
                if (error.isNotEmpty()) Text(error, color = Warn, fontSize = 13.sp)
                if (advanced) {
                    FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        val kinds = listOf("pins" to stringResource(R.string.main_pins), "pulse" to stringResource(R.string.main_pulse_tab), "uart" to "UART", "i2c" to "I²C", "spi" to "SPI")
                        for ((k, name) in kinds) FilterChip(type == k, {
                            type = k
                            error = ""
                        }, { Text(name) })
                    }
                    when (type) {
                        "pins" -> Pins(tab, pins) { i, k -> pins = pins + (i to k) }
                        "pulse" -> Pulse(tab, v.getValue(type))
                        "uart" -> Uart(tab, v.getValue(type))
                        "i2c" -> I2c(tab, v.getValue(type))
                        "spi" -> Spi(tab, v.getValue(type))
                    }
                }
                Text(stringResource(R.string.main_before, (tab.setup.pre * 100).roundToInt()), color = Dim, fontSize = 12.sp)
            }
        },
    )
}

/** The cases that most people want, without the vocabulary of the rest. It fills the same fields as the others. */
@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun Simple(tab: Tab, type: String, pins: Map<Int, String>, uart: Fields, changed: () -> Unit, set: (String, Map<Int, String>) -> Unit) {
    val none = pins.mapValues { "" }
    val pin = pins.entries.firstOrNull { it.value.isNotEmpty() }
    val kind = if (type == "uart") "byte" else if (type == "pins") pin?.value.orEmpty() else ""
    var channel by remember { mutableStateOf(if (type == "uart") uart["ch"] as Int else pin?.key ?: tab.channels.firstOrNull { it.on }?.index ?: 0) }
    fun choose(k: String, ch: Int) {
        channel = ch
        changed()
        if (k == "byte") {
            uart["ch"] = ch
            uart["match"] = if (uart.text("data").isBlank()) "any" else "data"
            set("uart", pins)
        } else set("pins", if (k.isEmpty()) none else none + (ch to k))
    }
    FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        for ((k, name) in listOf("" to R.string.guide_now, "r" to R.string.guide_up, "f" to R.string.guide_down, "e" to R.string.guide_change, "byte" to R.string.guide_byte))
            FilterChip(kind == k, { choose(k, channel) }, { Text(stringResource(name)) })
    }
    if (kind.isEmpty()) return
    val options = tab.channels.filter { it.on }.map { it.index to if (it.name == "D${it.index}") it.name else "${it.name} (D${it.index})" }
    Choice(stringResource(R.string.main_channel), channel, options) { choose(kind, it) }
    if (kind == "byte") {
        OutlinedTextField(uart.text("data"), { uart["data"] = it; uart["match"] = if (it.isBlank()) "any" else "data" }, Modifier.fillMaxWidth(),
            label = { Text(stringResource(R.string.main_bytes)) }, placeholder = { Text(stringResource(R.string.guide_byte_hint)) }, singleLine = true,
            keyboardOptions = KeyboardOptions(autoCorrectEnabled = false))
        Field(stringResource(R.string.main_baud), uart, "baud", KeyboardType.Number)
    }
}

@Composable
private fun <T> Choice(label: String, value: T, options: List<Pair<T, String>>, onPick: (T) -> Unit) {
    var open by remember { mutableStateOf(false) }
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Text(label, Modifier.width(88.dp), fontSize = 13.sp)
        Box(Modifier.weight(1f)) {
            TextButton({ open = true }) { Text((options.firstOrNull { it.first == value }?.second ?: stringResource(R.string.main_choose)) + " ▾") }
            DropdownMenu(open, { open = false }) {
                for ((x, name) in options) DropdownMenuItem({ Text(name) }, {
                    open = false
                    onPick(x)
                })
            }
        }
    }
}

@Composable
private fun <T> Pick(label: String, f: Fields, k: String, options: List<Pair<T, String>>) =
    @Suppress("UNCHECKED_CAST") Choice(label, f[k] as T?, options.map { (x, n) -> (x as T?) to n }) { f[k] = it }

/** none: the text of the choice of no channel, for a line that is optional. */
@Composable
private fun Line(tab: Tab, label: String, f: Fields, k: String, none: String? = null) {
    val options = tab.channels.map { (it.index as Int?) to (if (it.name == "D${it.index}") it.name else "${it.name} (D${it.index})") }
    Choice(label, f[k] as Int?, if (none == null) options else listOf<Pair<Int?, String>>(null to none) + options) { f[k] = it }
}

@Composable
private fun Field(label: String, f: Fields, k: String, keyboard: KeyboardType = KeyboardType.Text, hint: String = "") {
    OutlinedTextField(f.text(k), { f[k] = it }, Modifier.fillMaxWidth(), label = { Text(label) }, placeholder = { Text(hint) }, singleLine = true,
        keyboardOptions = KeyboardOptions(autoCorrectEnabled = false, keyboardType = keyboard))
}

@Composable
private fun Check(label: String, f: Fields, k: String) {
    Row(verticalAlignment = Alignment.CenterVertically) {
        Checkbox(f[k] == true, { f[k] = it })
        Text(label, fontSize = 13.sp)
    }
}

@Composable
private fun Hint(text: String) = Text(text, color = Dim, fontSize = 12.sp)

@Composable
private fun Pins(tab: Tab, pins: Map<Int, String>, set: (Int, String) -> Unit) {
    Hint(stringResource(R.string.main_pins_hint))
    val options = listOf(
        "" to stringResource(R.string.main_none), "r" to "↑ " + stringResource(R.string.main_rising), "f" to "↓ " + stringResource(R.string.main_falling),
        "e" to "↕ " + stringResource(R.string.main_any_edge), "1" to stringResource(R.string.main_high), "0" to stringResource(R.string.main_low),
    )
    for (c in tab.channels) if (c.on) Choice(c.name, pins[c.index].orEmpty(), options) { set(c.index, it) }
}

@Composable
private fun Pulse(tab: Tab, f: Fields) {
    val op = f.text("op")
    Line(tab, stringResource(R.string.main_channel), f, "ch")
    Pick(stringResource(R.string.main_pulse), f, "level",
        listOf("1" to stringResource(R.string.main_p_high), "0" to stringResource(R.string.main_p_low), "e" to stringResource(R.string.main_p_either)))
    Pick(stringResource(R.string.main_width), f, "op", listOf("shorter" to stringResource(R.string.main_shorter), "longer" to stringResource(R.string.main_longer),
        "between" to stringResource(R.string.main_between), "outside" to stringResource(R.string.main_outside)))
    val both = op == "between" || op == "outside"
    if (op != "shorter") Field(stringResource(if (both) R.string.main_width_min else R.string.main_width), f, "min", hint = "500 ns")
    if (op != "longer") Field(stringResource(if (both) R.string.main_width_max else R.string.main_width), f, "max", hint = "20 us")
    Hint(stringResource(if (op == "longer") R.string.main_longer_hint else R.string.main_end_hint))
}

@Composable
private fun Uart(tab: Tab, f: Fields) {
    Line(tab, stringResource(R.string.main_channel), f, "ch")
    Field(stringResource(R.string.main_baud), f, "baud", KeyboardType.Number)
    Pick(stringResource(R.string.main_format), f, "bits", listOf(5, 6, 7, 8).map { it to stringResource(R.string.main_bits, it) })
    Pick("", f, "parity", listOf("none" to stringResource(R.string.main_no_parity), "even" to stringResource(R.string.main_even), "odd" to stringResource(R.string.main_odd)))
    Check(stringResource(R.string.main_inverted), f, "invert")
    Pick(stringResource(R.string.main_wait_for), f, "match",
        listOf("data" to stringResource(R.string.main_these_bytes), "any" to stringResource(R.string.main_any_byte), "error" to stringResource(R.string.main_uart_error)))
    if (f["match"] == "data") Field(stringResource(R.string.main_bytes), f, "data", hint = stringResource(R.string.main_bytes_hint))
}

@Composable
private fun I2c(tab: Tab, f: Fields) {
    Line(tab, "SCL", f, "scl")
    Line(tab, "SDA", f, "sda")
    Pick(stringResource(R.string.main_wait_for), f, "match", listOf("nack" to stringResource(R.string.main_nack), "address" to stringResource(R.string.main_an_address),
        "data" to stringResource(R.string.main_these_bytes), "start" to stringResource(R.string.main_a_start), "stop" to stringResource(R.string.main_a_stop)))
    val match = f["match"]
    if (match != "start" && match != "stop") {
        Field(stringResource(R.string.main_address), f, "addr", hint = stringResource(R.string.main_address_hint))
        Pick("", f, "rw", listOf("any" to stringResource(R.string.main_rw_any), "r" to stringResource(R.string.main_rw_r), "w" to stringResource(R.string.main_rw_w)))
    }
    if (match == "data") {
        Field(stringResource(R.string.main_bytes), f, "data", hint = stringResource(R.string.main_bytes_hint))
        Pick(stringResource(R.string.main_where), f, "where", listOf("start" to stringResource(R.string.main_after_address), "any" to stringResource(R.string.main_anywhere)))
    }
    if (match == "nack") Hint(stringResource(R.string.main_nack_hint))
}

@Composable
private fun Spi(tab: Tab, f: Fields) {
    Line(tab, stringResource(R.string.main_clock), f, "clk")
    Line(tab, stringResource(R.string.main_data), f, "data_ch")
    Line(tab, stringResource(R.string.main_cs), f, "cs", stringResource(R.string.main_not_connected_line))
    Check(stringResource(R.string.main_active_high), f, "cs_high")
    Pick(stringResource(R.string.main_mode), f, "mode", (0..3).map { it to "$it (CPOL ${it / 2}, CPHA ${it % 2})" })
    Check(stringResource(R.string.main_lsb), f, "lsb")
    Field(stringResource(R.string.main_bytes), f, "data", hint = stringResource(R.string.main_bytes_hint))
    Pick(stringResource(R.string.main_where), f, "where", listOf("start" to stringResource(R.string.main_at_start), "any" to stringResource(R.string.main_anywhere)))
    Hint(stringResource(R.string.main_spi_hint))
}
