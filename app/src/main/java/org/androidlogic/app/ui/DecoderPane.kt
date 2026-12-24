package org.androidlogic.app.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import org.androidlogic.app.CapState
import org.androidlogic.app.DecoderInfo
import org.androidlogic.app.DecoderRun
import org.androidlogic.app.DecoderSetup
import org.androidlogic.app.Lab
import org.androidlogic.app.Layer
import org.androidlogic.app.PythonState
import org.androidlogic.app.R
import org.androidlogic.app.Tab
import org.androidlogic.app.Viewport

/** The decoders of the tab with their state and rows, adding and changing them, and "what is this?". */
@OptIn(ExperimentalLayoutApi::class)
@Composable
fun DecoderPane(tab: Tab, view: Viewport) {
    val lab by Lab.state.collectAsStateWithLifecycle()
    // the catalogue is there once Python is ready, and that change of state draws this again
    val catalogue = if (lab.python == PythonState.READY) Lab.catalogue else emptyMap()
    var adding by remember(tab.id) { mutableStateOf(false) }
    var above by remember(tab.id) { mutableStateOf<DecoderSetup?>(null) }
    var editing by remember(tab.id) { mutableStateOf<DecoderSetup?>(null) }
    var detecting by remember(tab.id) { mutableStateOf(false) }
    val cap = tab.cap
    val finished = cap != null && !tab.running && cap.count > 0 && (cap.state == CapState.DONE || cap.state == CapState.FAILED)

    LazyColumn(Modifier.fillMaxSize().padding(horizontal = 8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
        item {
            FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Button({ adding = true }, Modifier.testTag("add_decoder"), enabled = catalogue.isNotEmpty()) { Text(stringResource(R.string.decoders_add)) }
                OutlinedButton({ detecting = true }, Modifier.testTag("detect"), enabled = finished && catalogue.isNotEmpty()) { Text(stringResource(R.string.decoders_detect)) }
            }
            when {
                lab.python == PythonState.STARTING -> Text(stringResource(R.string.decoders_starting), color = Dim)
                lab.python == PythonState.FAILED -> Text(stringResource(R.string.decoders_failed), color = Warn)
                tab.decoders.isEmpty() -> Text(stringResource(R.string.decoders_empty, catalogue.size), color = Dim)
            }
        }
        items(tab.decoders, key = { it.setup.id }) { run ->
            DecoderCard(tab, run, catalogue, onEdit = { editing = run.setup }, onAbove = { above = run.setup })
        }
    }

    if (adding) AddDecoderDialog(catalogue, onDismiss = { adding = false }) { chain ->
        adding = false
        editing = DecoderSetup(newDecoderId(), chain.mapIndexed { i, x -> Layer(x.id, channels = if (i == 0) proposedChannels(x, tab.channels) else emptyMap()) })
    }
    above?.let { d ->
        val outputs = catalogue[d.stack.last().id]?.outputs.orEmpty()
        AddDecoderDialog(catalogue, onDismiss = { above = null }, only = { x -> x.inputs.any { it != "logic" && it in outputs } }) { picked ->
            above = null
            Lab.putDecoder(d.copy(stack = d.stack + Layer(picked.last().id)))
        }
    }
    editing?.let { d ->
        DecoderEditor(tab, d, catalogue, onDismiss = { editing = null }) {
            editing = null
            Lab.putDecoder(it)
        }
    }
    if (detecting) DetectDialog(tab, view, catalogue) { detecting = false }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun DecoderCard(tab: Tab, run: DecoderRun, catalogue: Map<String, DecoderInfo>, onEdit: () -> Unit, onAbove: () -> Unit) {
    val d = run.setup
    val status = run.status
    val count = tab.cap?.count ?: 0
    fun name(id: String) = catalogue[id]?.name ?: id
    Card(Modifier.fillMaxWidth()) {
        Column(Modifier.padding(12.dp)) {
            Text(d.stack.joinToString(" › ") { name(it.id) }, style = MaterialTheme.typography.titleMedium)
            val found = status.counts.values.sumOf { it.toLong() }
            val text = when {
                run.handle == 0L -> stringResource(R.string.decoders_next)
                status.error.isNotEmpty() -> status.error
                status.done && found == 0L -> stringResource(R.string.decoders_nothing)
                status.done -> stringResource(R.string.decoders_items, grouped(found))
                else -> stringResource(R.string.decoders_decoding, if (count > 0) minOf(100, 100 * status.pos / count).toInt() else 0)
            }
            val meta = status.meta.joinToString("") { (_, key, value) ->
                val number = value.toDoubleOrNull()
                "  ·  $key: " + if (number != null && number != 0.0) grouped(Math.round(number)) else value
            }
            Text(text + meta, color = if (status.error.isNotEmpty()) Warn else Dim)
            if (run.handle != 0L && !status.done && status.error.isEmpty() && count > 0)
                LinearProgressIndicator({ (status.pos.toFloat() / count).coerceIn(0f, 1f) }, Modifier.fillMaxWidth())
            d.stack.forEachIndexed { i, layer ->
                catalogue[layer.id]?.rows?.forEachIndexed { j, row ->
                    val id = "$i.$j"
                    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                        Text((if (d.stack.size > 1) name(layer.id) + ": " else "") + row.name, Modifier.weight(1f))
                        Text(grouped((status.counts[id] ?: 0).toLong()), Modifier.padding(horizontal = 8.dp), color = Dim)
                        Switch(id !in d.hidden, { Lab.toggleRow(d.id, id) })
                    }
                }
            }
            FlowRow {
                TextButton(onEdit, enabled = d.stack.all { it.id in catalogue }) { Text(stringResource(R.string.decoders_edit)) }
                TextButton({ Lab.removeDecoder(d.id) }) { Text(stringResource(R.string.decoders_remove)) }
                if (d.stack.size > 1) TextButton({
                    val level = d.stack.lastIndex
                    Lab.putDecoder(d.copy(stack = d.stack.dropLast(1), hidden = d.hidden.filterNot { it.startsWith("$level.") }.toSet()))
                }) { Text(stringResource(R.string.decoders_remove_level, name(d.stack.last().id))) }
                val outputs = catalogue[d.stack.last().id]?.outputs.orEmpty()
                if (catalogue.values.any { x -> x.inputs.any { it != "logic" && it in outputs } })
                    TextButton(onAbove) { Text(stringResource(R.string.decoders_above)) }
            }
        }
    }
}

/** 1 234 567, as the original writes numbers. */
internal fun grouped(n: Long): String = countText(n)

/** Six random hexadecimal characters. */
internal fun newDecoderId(): String = String.format(java.util.Locale.ROOT, "%06x", kotlin.random.Random.nextInt(0x1000000))
