package org.androidlogic.app.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.Button
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import org.androidlogic.app.Channel
import org.androidlogic.app.DecoderInfo
import org.androidlogic.app.DecoderSetup
import org.androidlogic.app.OptionInfo
import org.androidlogic.app.R
import org.androidlogic.app.Tab

private val COMMON = listOf("uart", "i2c", "spi", "can", "onewire_link", "swd", "jtag", "i2s", "pwm", "ws281x", "usb_signalling", "lin", "modbus")
private val BAUDS = listOf(1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600, 1000000)

/** A decoder that works on another one is added together with the ones it needs; null = there is no way down to the signals. */
private fun chain(x: DecoderInfo, all: Collection<DecoderInfo>, seen: List<DecoderInfo> = emptyList()): List<DecoderInfo>? {
    if ("logic" in x.inputs) return listOf(x)
    val ways = all.filter { y -> y !in seen && y !== x && y.outputs.any { it in x.inputs } }.mapNotNull { chain(it, all, seen + x) }
    val best = ways.sortedWith(compareBy<List<DecoderInfo>> { it.size }.thenBy { it.last().id !in x.inputs }).firstOrNull()
    return best?.plus(x)
}

/** The channels whose name says what they are. */
internal fun proposedChannels(info: DecoderInfo, channels: List<Channel>): Map<String, Int> {
    fun norm(t: String) = t.lowercase().filter { it in 'a'..'z' || it in '0'..'9' }
    val out = LinkedHashMap<String, Int>()
    for (pin in info.channels) {
        val found = channels.firstOrNull { it.on && it.index !in out.values && norm(it.name).let { n -> n == norm(pin.id) || n == norm(pin.name) } }
        if (found != null) out[pin.id] = found.index
    }
    val only = info.channels.singleOrNull()
    if (only != null && only.required && out.isEmpty()) out[only.id] = channels.firstOrNull { it.on }?.index ?: 0
    return out
}

@Composable
private fun FullDialog(onDismiss: () -> Unit, content: @Composable () -> Unit) {
    Dialog(onDismiss, DialogProperties(usePlatformDefaultWidth = false)) {
        Surface(Modifier.fillMaxSize()) { Box(Modifier.safeDrawingPadding().imePadding().padding(12.dp)) { content() } }
    }
}

/** The list of decoders with its search. [onPick] gets the decoder with those that have to be below it. */
@Composable
internal fun AddDecoderDialog(catalogue: Map<String, DecoderInfo>, onDismiss: () -> Unit, only: ((DecoderInfo) -> Boolean)? = null, onPick: (List<DecoderInfo>) -> Unit) {
    var query by remember { mutableStateOf("") }
    var refused by remember { mutableStateOf<DecoderInfo?>(null) }
    val list = remember(query, catalogue) {
        val words = query.lowercase().split(Regex("\\s+")).filter { it.isNotEmpty() }
        val t = query.trim().lowercase()
        fun score(x: DecoderInfo) = x.name.lowercase().let { n -> if (x.id == t || n == t) 0 else if (n.startsWith(t)) 1 else if (t in n) 2 else 3 }
        fun rank(x: DecoderInfo) = COMMON.indexOf(x.id).let { if (it < 0) 99 else it }
        catalogue.values.filter { x ->
            (only == null || only(x)) && "${x.id} ${x.name} ${x.longname} ${x.desc} ${x.tags.joinToString(" ")}".lowercase().let { all -> words.all { it in all } }
        }.sortedWith(compareBy<DecoderInfo> { if (t.isEmpty()) 0 else score(it) }.thenBy { rank(it) }.thenBy { it.name.lowercase() })
    }
    fun pick(x: DecoderInfo) {
        // above an existing stack only the decoder itself is wanted
        val c = if (only != null) listOf(x) else chain(x, catalogue.values)
        if (c == null) refused = x else onPick(c)
    }
    FullDialog(onDismiss) {
        Column {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(stringResource(R.string.decoders_add_title), Modifier.weight(1f), style = MaterialTheme.typography.titleLarge)
                TextButton(onDismiss) { Text(stringResource(R.string.decoders_cancel)) }
            }
            OutlinedTextField(query, { query = it; refused = null }, Modifier.fillMaxWidth().testTag("decoder_search"), singleLine = true,
                placeholder = { Text(stringResource(R.string.decoders_search)) },
                keyboardOptions = KeyboardOptions(imeAction = ImeAction.Go), keyboardActions = KeyboardActions(onGo = { list.firstOrNull()?.let { pick(it) } }))
            refused?.let { Text(stringResource(R.string.decoders_needs, it.name, it.inputs.joinToString(", ")), color = Warn) }
            if (list.isEmpty()) Text(stringResource(R.string.decoders_no_match), color = Dim)
            LazyColumn(Modifier.fillMaxSize()) {
                items(list, key = { it.id }) { x ->
                    Column(Modifier.fillMaxWidth().clickable { pick(x) }.padding(vertical = 8.dp)) {
                        Text(x.name, style = MaterialTheme.typography.titleMedium)
                        Text(x.longname)
                        if ("logic" !in x.inputs) Text(stringResource(R.string.decoders_on, x.inputs.joinToString(", ")), color = Dim)
                        Text(x.desc, color = Dim, style = MaterialTheme.typography.bodySmall)
                    }
                }
            }
        }
    }
}

/** A value with the type of the default of the option; null = it is not a number. */
private fun typed(v: Any, default: Any): Any? = when (default) {
    is Int, is Long -> ((v as? Number)?.toLong() ?: v.toString().trim().let { s -> s.toLongOrNull() ?: s.replace(',', '.').toDoubleOrNull()?.takeIf { it.isFinite() }?.toLong() })
        ?.let { if (default is Int && it in Int.MIN_VALUE..Int.MAX_VALUE) it.toInt() else it }
    is Double -> (v as? Number)?.toDouble() ?: v.toString().trim().replace(',', '.').toDoubleOrNull()?.takeIf { it.isFinite() }
    is Boolean -> v as? Boolean ?: v.toString().toBoolean()
    else -> v.toString()
}

@Composable
private fun Choice(text: String, choices: List<Pair<String, () -> Unit>>, modifier: Modifier = Modifier) {
    var open by remember { mutableStateOf(false) }
    Box(modifier) {
        OutlinedButton({ open = true }) { Text(text) }
        DropdownMenu(open, { open = false }) {
            for ((label, choose) in choices) DropdownMenuItem({ Text(label) }, { open = false; choose() })
        }
    }
}

@Composable
private fun Field(label: String, content: @Composable () -> Unit) {
    Column(Modifier.fillMaxWidth()) {
        Text(label, style = MaterialTheme.typography.bodyMedium)
        content()
    }
}

/** Channels, options and initial levels of a stack. */
@Composable
internal fun DecoderEditor(tab: Tab, setup: DecoderSetup, catalogue: Map<String, DecoderInfo>, onDismiss: () -> Unit, onOk: (DecoderSetup) -> Unit) {
    val first = catalogue[setup.stack.first().id] ?: return
    val channels = remember(setup) { mutableStateMapOf<String, Int>().apply { putAll(setup.stack[0].channels.filterValues { it in tab.channels.indices }) } }
    val initial = remember(setup) { mutableStateMapOf<String, Int>().apply { putAll(setup.stack[0].initial) } }
    // what the user chose or is typing, by level and option
    val options = remember(setup) { mutableStateMapOf<Pair<Int, String>, Any>().apply { setup.stack.forEachIndexed { i, l -> l.options.forEach { put(i to it.key, it.value) } } } }
    var levels by remember(setup) { mutableStateOf(setup.stack[0].initial.isNotEmpty()) }
    val complete = first.channels.all { !it.required || it.id in channels }
    fun label(c: Channel) = if (c.name == "D${c.index}") c.name else "${c.name} (D${c.index})"

    fun result(): DecoderSetup = setup.copy(stack = setup.stack.mapIndexed { i, layer ->
        val chosen = LinkedHashMap<String, Any>()
        for (o in catalogue[layer.id]?.options.orEmpty()) {
            val v = options[i to o.id] ?: continue
            val value = typed(v, o.default) ?: layer.options[o.id] ?: o.default
            if (value != o.default || o.id in layer.options) chosen[o.id] = value
        }
        if (i > 0) layer.copy(options = chosen)
        else layer.copy(options = chosen, channels = channels.toMap(), initial = initial.filterKeys { it in channels })
    })

    @Composable
    fun Option(level: Int, o: OptionInfo) {
        val key = level to o.id
        val v = options[key] ?: o.default
        Field(o.desc) {
            if (o.values.isNotEmpty()) Choice(v.toString(), o.values.map { q -> q.toString() to { options[key] = q } })
            else if (o.default is Boolean) Switch(typed(v, o.default) == true, { options[key] = it })
            else Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                val number = o.default is Number
                OutlinedTextField(v.toString(), { options[key] = it }, Modifier.weight(1f), singleLine = true, isError = typed(v, o.default) == null,
                    keyboardOptions = KeyboardOptions(keyboardType = if (!number) KeyboardType.Text else if (o.default is Double) KeyboardType.Decimal else KeyboardType.Number))
                if (o.id == "baudrate") Choice("▾", BAUDS.map { b -> b.toString() to { options[key] = b } })
            }
        }
    }

    FullDialog(onDismiss) {
        Column {
            LazyColumn(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                setup.stack.forEachIndexed { i, layer ->
                    val info = catalogue[layer.id] ?: return@forEachIndexed
                    item {
                        Text(info.name, style = MaterialTheme.typography.titleLarge)
                        if (info.longname != info.name) Text(info.longname, color = Dim)
                    }
                    if (i == 0) items(info.channels) { pin ->
                        Field(if (pin.required) "${pin.name} *" else pin.name) {
                            val chosen = channels[pin.id]?.let { tab.channels.getOrNull(it) }
                            val none = if (pin.required) stringResource(R.string.decoders_choose) else "—"
                            Choice(chosen?.let { label(it) } ?: none,
                                listOf(none to { channels.remove(pin.id); Unit }) + tab.channels.map { c -> label(c) to { channels[pin.id] = c.index } })
                            Text(pin.desc, color = Dim, style = MaterialTheme.typography.bodySmall)
                        }
                    }
                    items(info.options) { Option(i, it) }
                    if (i == 0) {
                        item { TextButton({ levels = !levels }) { Text((if (levels) "▾ " else "▸ ") + stringResource(R.string.decoders_levels)) } }
                        if (levels) items(info.channels.filter { it.id in channels }) { pin ->
                            val names = listOf(stringResource(R.string.decoders_first_sample), stringResource(R.string.decoders_low), stringResource(R.string.decoders_high))
                            Field(pin.name) {
                                Choice(names[(initial[pin.id] ?: -1) + 1], listOf(
                                    names[0] to { initial.remove(pin.id); Unit }, names[1] to { initial[pin.id] = 0 }, names[2] to { initial[pin.id] = 1 }))
                            }
                        }
                    }
                }
            }
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.End) {
                TextButton(onDismiss) { Text(stringResource(R.string.decoders_cancel)) }
                Button({ onOk(result()) }, Modifier.testTag("decoder_ok"), enabled = complete) { Text(stringResource(R.string.decoders_ok)) }
            }
        }
    }
}
