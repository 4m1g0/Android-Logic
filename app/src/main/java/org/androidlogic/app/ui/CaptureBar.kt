package org.androidlogic.app.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import kotlin.math.roundToInt
import kotlin.math.roundToLong
import org.androidlogic.app.DEMO_RATES
import org.androidlogic.app.Device
import org.androidlogic.app.FX2_RATES
import org.androidlogic.app.Lab
import org.androidlogic.app.LabState
import org.androidlogic.app.R
import org.androidlogic.app.Setup
import org.androidlogic.app.Tab
import org.androidlogic.app.Viewport
import org.androidlogic.app.rateText
import org.androidlogic.app.timeText

private val LENGTHS = listOf(0.001, 0.01, 0.1, 0.5, 1.0, 5.0, 10.0, 30.0, 60.0)

/** Run/stop, analyzer, rate, length, trigger, part before it, repeat; and the menu with the files. */
@Composable
fun CaptureBar(tab: Tab, view: Viewport, onUsb: () -> Unit) {
    val state by Lab.state.collectAsStateWithLifecycle()
    BoxWithConstraints(Modifier.fillMaxWidth().padding(horizontal = 4.dp)) {
        if (maxWidth >= 700.dp) Row(Modifier.fillMaxWidth(), Arrangement.spacedBy(4.dp), Alignment.CenterVertically) {
            Actions(tab, Modifier.widthIn(max = 180.dp))
            Choices(state, tab, onUsb, Modifier.weight(1f))
            Zoom(tab, view)
            Extras(tab, view)
        } else Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
            Row(Modifier.fillMaxWidth(), Arrangement.spacedBy(4.dp), Alignment.CenterVertically) {
                Actions(tab, Modifier.weight(1f))
                Zoom(tab, view)
            }
            Row(Modifier.fillMaxWidth(), Arrangement.spacedBy(4.dp), Alignment.CenterVertically) {
                Choices(state, tab, onUsb, Modifier.weight(1f))
                Extras(tab, view)
            }
        }
    }
}

/** A small button: the bar has to fit on a narrow phone. */
@Composable
internal fun Tool(text: String, modifier: Modifier = Modifier, enabled: Boolean = true, on: Boolean = false, color: Color = Color.Unspecified, onClick: () -> Unit) {
    Box(
        modifier.heightIn(min = 38.dp).widthIn(min = 34.dp).border(1.dp, if (on) Accent else Line, RoundedCornerShape(8.dp))
            .background(if (on) Accent.copy(alpha = 0.2f) else Color.Transparent, RoundedCornerShape(8.dp))
            .clickable(enabled = enabled, role = Role.Button, onClick = onClick).padding(horizontal = 6.dp),
        contentAlignment = Alignment.Center,
    ) {
        Text(text, color = if (!enabled) Dim.copy(alpha = 0.5f) else if (color != Color.Unspecified) color else Colors.onSurface, fontSize = 13.sp,
            maxLines = 1, overflow = TextOverflow.Ellipsis, textAlign = TextAlign.Center)
    }
}

/** Run, repeat and trigger. */
@Composable
private fun RowScope.Actions(tab: Tab, triggerSize: Modifier) {
    val state by Lab.state.collectAsStateWithLifecycle()
    var trigger by rememberSaveable { mutableStateOf(false) }
    var replace by rememberSaveable { mutableStateOf(false) }
    val s = tab.setup
    val able = tab.running || !tab.busy && (s.device == Device.DEMO || state.connected != null)
    Tool(if (tab.running) "■ " + stringResource(R.string.main_stop) else "▶ " + stringResource(R.string.main_run), Modifier.testTag("run").widthIn(min = 84.dp),
        able, color = if (tab.running) Bad else Good) {
        // a new capture takes the place of the one before: one that was not saved and has markers is worth a question
        if (tab.running) Lab.stop()
        else if ((tab.cap?.count ?: 0) > 0 && tab.markers.isNotEmpty() && !tab.saved) replace = true
        else Lab.run()
    }
    val repeat = stringResource(R.string.main_repeat)
    Tool("↻", Modifier.semantics { contentDescription = repeat }, on = s.loop) {
        Lab.setSetup { it.copy(loop = !s.loop) }
        if (s.loop && tab.running) Lab.stop()
    }
    Tool(tab.waits.ifEmpty { stringResource(R.string.main_trigger) }, triggerSize.testTag("trigger"), !tab.running, tab.waits.isNotEmpty()) {
        trigger = true
    }
    if (trigger) TriggerDialog(tab) { trigger = false }
    if (replace) AlertDialog(
        onDismissRequest = { replace = false },
        confirmButton = {
            Column(horizontalAlignment = Alignment.End) {
                TextButton({
                    replace = false
                    Lab.newTab()
                    Lab.run()
                }) { Text(stringResource(R.string.main_new_tab_capture)) }
                TextButton({
                    replace = false
                    Lab.run()
                }) { Text(stringResource(R.string.main_replace)) }
                TextButton({ replace = false }) { Text(stringResource(R.string.main_cancel)) }
            }
        },
        title = { Text(stringResource(R.string.main_replace_title)) },
        text = { Text(stringResource(R.string.main_replace_text)) },
    )
}

@Composable
private fun Zoom(tab: Tab, view: Viewport) {
    val count = tab.cap?.count ?: 0
    fun zoom(factor: Double) {
        if (view.spp == 0.0) view.fit(count)
        view.zoom(factor, view.width / 2.0, count)
    }
    val out = stringResource(R.string.main_zoom_out)
    val into = stringResource(R.string.main_zoom_in)
    Tool("−", Modifier.semantics { contentDescription = out }, count > 0) { zoom(2.0) }
    Tool("＋", Modifier.semantics { contentDescription = into }, count > 0) { zoom(0.5) }
    Tool(stringResource(R.string.main_fit), Modifier.testTag("fit"), count > 0) {
        view.fit(count)
        view.follow = true
    }
}

/** The same time at another rate. */
private fun Setup.at(rate: Long) = copy(rate = rate, limit = if (limit == 0L) 0 else maxOf(1, (limit.toDouble() / this.rate * rate).roundToLong()))

@Composable
private fun Choices(state: LabState, tab: Tab, onUsb: () -> Unit, modifier: Modifier) {
    val s = tab.setup
    val demo = stringResource(R.string.main_demo)
    val usb = state.connected ?: state.unsupported?.let { stringResource(R.string.main_unsupported, it) } ?: stringResource(R.string.main_not_connected)
    val rates = if (s.device == Device.DEMO) DEMO_RATES else FX2_RATES
    var devices by remember { mutableStateOf(false) }
    var rateMenu by remember { mutableStateOf(false) }
    var lengths by remember { mutableStateOf(false) }
    var typed by rememberSaveable { mutableStateOf(false) }

    fun device(d: Device) {
        devices = false
        val list = if (d == Device.DEMO) DEMO_RATES else FX2_RATES
        Lab.setSetup { it.copy(device = d).let { n -> if (n.rate in list) n else n.at(list.minBy { r -> kotlin.math.abs(r - n.rate) }) } }
    }
    Row(modifier, Arrangement.spacedBy(4.dp), Alignment.CenterVertically) {
        Box(Modifier.weight(1f)) {
            Tool((if (s.device == Device.DEMO) demo else usb) + " ▾", Modifier.fillMaxWidth().testTag("device"), !tab.running) { devices = true }
            DropdownMenu(devices, { devices = false }) {
                DropdownMenuItem({ Text(usb) }, { device(Device.FX2) })
                DropdownMenuItem({ Text(demo) }, { device(Device.DEMO) })
                if (state.connected == null) DropdownMenuItem({ Text(stringResource(R.string.main_look_usb)) }, {
                    device(Device.FX2)
                    onUsb()
                })
            }
        }
        // the fastest rates need more than many phones give
        val fast = s.device == Device.FX2 && s.rate >= 16_000_000
        Box {
            Tool((if (fast) "⚠ " else "") + rateText(s.rate.toDouble(), "S/s") + " ▾", Modifier.testTag("rate"), !tab.running,
                color = if (fast) Warn else Color.Unspecified) { rateMenu = true }
            DropdownMenu(rateMenu, { rateMenu = false }) {
                if (s.device == Device.FX2) Text(stringResource(R.string.main_usb_fast), Modifier.widthIn(max = 220.dp).padding(12.dp, 4.dp), Warn, fontSize = 12.sp)
                for (r in rates.asReversed()) DropdownMenuItem({ Text(rateText(r.toDouble(), "S/s"), color = if (r == s.rate) Accent else Colors.onSurface) }, {
                    rateMenu = false
                    Lab.setSetup { it.at(r) }
                })
            }
        }
        Box {
            Tool(lengthText(s.limit, s.rate) + " ▾", Modifier.testTag("length"), !tab.running) { lengths = true }
            DropdownMenu(lengths, { lengths = false }) {
                for (t in LENGTHS + 0.0) DropdownMenuItem({ Text(lengthText((t * s.rate).roundToLong(), s.rate)) }, {
                    lengths = false
                    Lab.setSetup { it.copy(limit = (t * it.rate).roundToLong()) }
                })
                DropdownMenuItem({ Text(stringResource(R.string.main_length_other)) }, {
                    lengths = false
                    typed = true
                })
            }
        }
    }
    if (typed) LengthDialog(s) { typed = false }
}

@Composable
private fun lengthText(n: Long, rate: Long) = when {
    n == 0L -> stringResource(R.string.main_until_stopped)
    n >= 60 * rate && n % (60 * rate) == 0L -> "${n / rate / 60} min"
    else -> timeText(n.toDouble() / rate)
}

private val LENGTH = Regex("([\\d.]+)\\s*(ns|us|µs|ms|s|sec|min|m|h|k|g)?\\s*(samples|sa|s)?")

/** "10 ms", "2 s", "5M" (samples), "until stopped" → samples (0 = until stopped), or null. As parseLength of util.js. */
private fun parseLength(text: String, rate: Long): Long? {
    val s = text.trim().lowercase().replace(',', '.')
    if (s.isEmpty() || Regex("^(until|∞|0$|unlim|cont)").containsMatchIn(s)) return 0
    val m = LENGTH.matchEntire(s) ?: return null
    val v = m.groupValues[1].toDoubleOrNull()?.takeIf { it > 0 } ?: return null
    val unit = m.groupValues[2]
    val time = mapOf("ns" to 1e-9, "us" to 1e-6, "µs" to 1e-6, "ms" to 1e-3, "s" to 1.0, "sec" to 1.0, "min" to 60.0, "h" to 3600.0)[unit]
    return maxOf(1, (v * (time?.times(rate) ?: mapOf("k" to 1e3, "m" to 1e6, "g" to 1e9)[unit] ?: 1.0)).roundToLong())
}

@Composable
private fun LengthDialog(s: Setup, onClose: () -> Unit) {
    var text by rememberSaveable { mutableStateOf(if (s.limit == 0L) "" else timeText(s.limit.toDouble() / s.rate)) }
    val n = parseLength(text, s.rate)
    fun done() {
        if (n == null) return
        Lab.setSetup { it.copy(limit = parseLength(text, it.rate) ?: it.limit) }
        onClose()
    }
    AlertDialog(
        onDismissRequest = onClose,
        confirmButton = { TextButton(::done, enabled = n != null) { Text(stringResource(R.string.main_ok)) } },
        dismissButton = { TextButton(onClose) { Text(stringResource(R.string.main_cancel)) } },
        title = { Text(stringResource(R.string.main_length)) },
        text = { OutlinedTextField(text, { text = it }, singleLine = true, isError = n == null, supportingText = { Text(stringResource(R.string.main_length_hint)) }) },
    )
}

/** The files, and what is less used. */
@Composable
private fun Extras(tab: Tab, view: Viewport) {
    var more by rememberSaveable { mutableStateOf(false) }
    FileMenu(tab, view)
    val label = stringResource(R.string.main_more)
    Tool("⋮", Modifier.semantics { contentDescription = label }) { more = true }
    if (!more) return
    var pre by remember { mutableStateOf((tab.setup.pre * 100).roundToInt().toFloat()) }
    AlertDialog(
        onDismissRequest = { more = false },
        confirmButton = { TextButton({ more = false }) { Text(stringResource(R.string.main_ok)) } },
        title = { Text(label) },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()), Arrangement.spacedBy(8.dp)) {
                Text(stringResource(R.string.main_before, pre.roundToInt()))
                Slider(pre, { pre = it }, enabled = tab.waits.isNotEmpty() && !tab.running, valueRange = 0f..100f, steps = 19,
                    onValueChangeFinished = { Lab.setSetup { it.copy(pre = pre.roundToInt() / 100.0) } })
                val count = tab.cap?.count ?: 0
                OutlinedButton({
                    if (view.cursorA != null) {
                        view.cursorA = null
                        view.cursorB = null
                    } else {
                        if (view.spp == 0.0) view.fit(count)
                        view.cursorA = (view.start + view.spp * view.width * 0.35).roundToLong().coerceIn(0, count)
                        view.cursorB = (view.start + view.spp * view.width * 0.65).roundToLong().coerceIn(0, count)
                    }
                    more = false
                }, enabled = count > 0) { Text(stringResource(R.string.main_cursors)) }
                val hidden = tab.channels.filter { !it.on }
                if (hidden.isNotEmpty()) OutlinedButton({
                    for (c in hidden) Lab.setChannel(c.index) { it.copy(on = true) }
                    more = false
                }) { Text(stringResource(R.string.main_show_hidden, hidden.size)) }
            }
        },
    )
}
