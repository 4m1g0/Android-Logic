package org.lizardapps.logic.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import org.lizardapps.logic.rateText
import org.lizardapps.logic.Device
import org.lizardapps.logic.FX2_RATES
import org.lizardapps.logic.DEMO_RATES
import androidx.compose.ui.platform.testTag
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.NonCancellable
import kotlinx.coroutines.withContext
import org.lizardapps.logic.DecoderInfo
import org.lizardapps.logic.DecoderSetup
import org.lizardapps.logic.Lab
import org.lizardapps.logic.Layer
import org.lizardapps.logic.Native
import org.lizardapps.logic.R
import org.lizardapps.logic.Tab
import org.lizardapps.logic.Viewport
import org.lizardapps.logic.timeText
import org.json.JSONArray
import org.json.JSONObject

/** What the note of the detection (native/core/detect.cpp) says when the sample rate is too low. */
private const val TOO_SHORT = "fewer than 3 samples"

private class Finding(val name: String, val conf: Double, val channels: Map<String, Int>, val stack: List<Layer>, val why: String, val preview: String, val note: String)
private class Unknown(val channel: Int, val edges: Long, val shortest: Long?)
private class Detection(val found: List<Finding>, val unknown: List<Unknown>, val quiet: List<Int>, val notes: List<String>, val error: String = "")

private fun <T> JSONArray?.map(f: (JSONArray, Int) -> T): List<T> = if (this == null) emptyList() else List(length()) { f(this, it) }
private fun JSONObject?.ints(): Map<String, Int> = this?.keys()?.asSequence()?.associateWith { getInt(it) }.orEmpty()

private fun parse(json: String, catalogue: Map<String, DecoderInfo>): Detection {
    val r = JSONObject(json)
    val found = r.optJSONArray("found").map { a, i ->
        val f = a.getJSONObject(i)
        val stack = f.getJSONArray("stack").map { s, j ->
            val l = s.getJSONObject(j)
            val id = l.getString("id")
            val given = l.optJSONObject("options")
            val options = LinkedHashMap<String, Any>()
            // JSON does not keep 1.0 apart from 1: the type is the one of the default
            for (o in catalogue[id]?.options.orEmpty()) if (given != null && given.has(o.id)) options[o.id] = when (o.default) {
                is Int -> given.getInt(o.id)
                is Long -> given.getLong(o.id)
                is Double -> given.getDouble(o.id)
                is Boolean -> given.getBoolean(o.id)
                else -> given.getString(o.id)
            }
            Layer(id, options, l.optJSONObject("channels").ints(), l.optJSONObject("initial").ints())
        }
        Finding(f.getString("name"), f.getDouble("conf"), f.getJSONObject("channels").ints(), stack, f.optString("why"), f.optString("preview"), f.optString("note"))
    }.filter { f -> f.stack.all { it.id in catalogue } }
    val unknown = r.optJSONArray("unknown").map { a, i ->
        val u = a.getJSONObject(i)
        Unknown(u.getInt("ch"), u.getLong("edges"), if (u.isNull("shortest")) null else u.getLong("shortest"))
    }
    return Detection(found, unknown, r.optJSONArray("quiet").map { a, i -> a.getInt(i) }, r.optJSONArray("notes").map { a, i -> a.getString(i) }, r.optString("error"))
}

/** "What is on each channel?" Modal while it works, so that nothing replaces the capture that is being read. */
@Composable
internal fun DetectDialog(tab: Tab, view: Viewport, catalogue: Map<String, DecoderInfo>, onDismiss: () -> Unit) {
    val cap = tab.cap ?: return
    var visibleOnly by remember { mutableStateOf(false) }
    var result by remember { mutableStateOf<Detection?>(null) }
    // the names when it was started: adding a finding renames channels
    val channels = remember { tab.channels }
    fun name(i: Int) = channels.getOrNull(i)?.name ?: "D$i"

    LaunchedEffect(cap.handle, visibleOnly) {
        result = null
        var a = 0L
        var b = -1L
        if (visibleOnly && view.spp > 0) {
            a = view.start.toLong().coerceIn(0, cap.count)
            b = kotlin.math.ceil(view.end).toLong().coerceIn(a, cap.count)
        }
        val names = JSONArray(channels.map { it.name }).toString()
        val on = channels.filter { it.on }.map { it.index }.toIntArray()
        result = withContext(NonCancellable + Dispatchers.Default) {
            val json = Native.detect(cap.handle, names, on, a, b).decodeToString()
            parse(json, catalogue)
        }
    }

    fun there(f: Finding) = tab.decoders.any { x -> x.setup.stack[0].let { it.id == f.stack[0].id && it.channels == f.stack[0].channels } }
    /** "TX (D0)", or for several lines "SCL = D1, SDA = D2". */
    fun where(f: Finding): String {
        val one = f.channels.values.singleOrNull()
        if (one != null) return if (name(one) == "D$one") "D$one" else "${name(one)} (D$one)"
        return f.channels.entries.joinToString(", ") { (k, i) -> "${k.uppercase()} = D$i" }
    }
    fun add(f: Finding): String {
        val id = newDecoderId()
        Lab.putDecoder(DecoderSetup(id, f.stack))
        for ((k, i) in f.channels) if (channels.getOrNull(i)?.name == "D$i" && k != "data") {
            val given = when (k) { "can_rx" -> "CAN"; "owr" -> "1-Wire"; else -> k.uppercase() }
            Lab.setChannel(i) { it.copy(name = given) }
        }
        return id
    }

    val r = result
    Dialog({ if (result != null) onDismiss() }, DialogProperties(usePlatformDefaultWidth = false, dismissOnBackPress = r != null, dismissOnClickOutside = false)) {
        Surface(Modifier.fillMaxSize()) {
            Column(Modifier.safeDrawingPadding().padding(12.dp)) {
                Text(stringResource(R.string.decoders_detect_title), style = MaterialTheme.typography.titleLarge)
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Switch(visibleOnly, { visibleOnly = it }, enabled = r != null)
                    Text(stringResource(R.string.decoders_visible))
                }
                if (r == null) {
                    Text(stringResource(R.string.decoders_looking), color = Dim)
                    LinearProgressIndicator(Modifier.fillMaxWidth())
                    return@Column
                }
                LazyColumn(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    if (r.error.isNotEmpty()) item { Text(r.error, color = Warn) }
                    if (r.error.isEmpty() && r.found.isEmpty() && r.unknown.isEmpty()) item {
                        Text(stringResource(R.string.guide_quiet), style = MaterialTheme.typography.titleMedium)
                        Text(stringResource(R.string.guide_quiet_why))
                        val off = channels.filter { !it.on }
                        if (off.isNotEmpty()) Text(stringResource(R.string.guide_quiet_hidden, off.joinToString(", ") { it.name }))
                    }
                    // said first: it puts the rest in doubt
                    val short = r.notes.firstOrNull { TOO_SHORT in it }
                    // also a line that was not recognized and whose pulses last only a few samples
                    val tiny = r.unknown.filter { (it.shortest ?: 4) < 4 }.minByOrNull { it.shortest ?: 4 }
                    if (short != null || tiny != null) item {
                        Text(stringResource(R.string.guide_slow, short?.substringBefore(':') ?: name(tiny!!.channel)), color = Warn)
                        val rates = if (tab.setup.device == Device.DEMO) DEMO_RATES else FX2_RATES
                        // ten samples for the shortest pulse that was seen, as web-logic asks for
                        val want = tiny?.shortest?.let { cap.rate * 10 / maxOf(1L, it) } ?: (cap.rate * 2)
                        val faster = rates.firstOrNull { it >= want } ?: rates.last().takeIf { it > cap.rate }
                        // only for a capture of this tab's settings: a file says nothing of what can be captured
                        if (faster == null) Text(stringResource(R.string.guide_fastest), color = Dim)
                        else if (cap.rate == tab.setup.rate) OutlinedButton({
                            Lab.setSetup { it.at(faster) }
                            if (tab.markers.isEmpty() || tab.saved) Lab.run()
                            onDismiss()
                        }, Modifier.testTag("faster")) { Text(stringResource(R.string.guide_faster, rateText(faster.toDouble(), "S/s"))) }
                    }
                    items(r.found) { f ->
                        val added = there(f)
                        Card(Modifier.fillMaxWidth()) {
                            Column(Modifier.padding(12.dp)) {
                                Row(verticalAlignment = Alignment.CenterVertically) {
                                    Column(Modifier.weight(1f)) {
                                        val uart = f.stack[0].takeIf { it.id == "uart" }
                                        Text(if (uart != null) stringResource(R.string.guide_looks_baud, f.name, (uart.options["baudrate"] as? Number)?.toInt() ?: 115200, where(f))
                                            else stringResource(R.string.guide_looks, f.name, where(f)), style = MaterialTheme.typography.titleMedium)
                                        val sure = stringResource(if (f.conf >= 0.9) R.string.decoders_sure else if (f.conf >= 0.7) R.string.decoders_likely else R.string.decoders_perhaps)
                                        Text("$sure · ${Math.round(f.conf * 100)} %", color = if (f.conf >= 0.7) Good else Warn)
                                    }
                                    Button({
                                        // the result comes into view: the bytes of a serial line, the table for the rest
                                        view.found = add(f) to if (f.stack[0].id == "uart") 2 else 1
                                        onDismiss()
                                    }, Modifier.testTag("add_" + f.stack[0].id), enabled = !added) { Text(stringResource(if (added) R.string.decoders_added else R.string.decoders_add_one)) }
                                }
                                Text(f.why, color = Dim)
                                if (f.preview.isNotEmpty()) Text(f.preview, fontFamily = FontFamily.Monospace, style = MaterialTheme.typography.bodySmall)
                                if (f.note.isNotEmpty()) Text(f.note, color = Warn)
                            }
                        }
                    }
                    if (r.unknown.isNotEmpty()) item {
                        val list = r.unknown.map { u ->
                            val s = u.shortest
                            val shortest = if (s == null) "—" else if (cap.rate > 0) timeText(s.toDouble() / cap.rate) else stringResource(R.string.decoders_samples, grouped(s))
                            stringResource(R.string.decoders_unknown_channel, name(u.channel), grouped(u.edges), shortest)
                        }
                        Text(stringResource(R.string.decoders_unknown, list.joinToString(", ")), color = Dim)
                    }
                    if (r.quiet.isNotEmpty() && (r.found.isNotEmpty() || r.unknown.isNotEmpty())) item { Text(stringResource(R.string.decoders_quiet, r.quiet.joinToString(", ") { name(it) }), color = Dim) }
                    items(r.notes.filter { TOO_SHORT !in it }) { Text(it, color = Warn) }
                }
                if (r.found.isNotEmpty()) Text(stringResource(R.string.decoders_guess), color = Dim, style = MaterialTheme.typography.bodySmall)
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.End) {
                    TextButton(onDismiss) { Text(stringResource(R.string.decoders_close)) }
                    val good = r.found.filter { it.conf >= 0.7 && !there(it) }
                    if (good.size > 1) Button({ good.forEach { add(it) }; onDismiss() }) { Text(stringResource(R.string.decoders_add_all, good.size)) }
                }
            }
        }
    }
}
