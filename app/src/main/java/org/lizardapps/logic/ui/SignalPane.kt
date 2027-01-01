package org.lizardapps.logic.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.FilterChip
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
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
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import org.lizardapps.logic.Channel
import org.lizardapps.logic.Lab
import org.lizardapps.logic.R
import org.lizardapps.logic.Tab
import org.lizardapps.logic.Viewport
import org.lizardapps.logic.WIRE_COLORS

/** Names of the channels, signals, annotations of the decoders, time ruler, cursors and markers of a tab. */
@Composable
fun SignalPane(tab: Tab, view: Viewport, modifier: androidx.compose.ui.Modifier = androidx.compose.ui.Modifier) {
    var editing by remember(tab.id) { mutableStateOf<Int?>(null) }
    val description = stringResource(R.string.signals_description)
    Box(modifier.testTag("signals").semantics { contentDescription = description }.clipToBounds()) {
        AndroidView(factory = ::SignalView, modifier = Modifier.fillMaxSize(), update = {
            // read here so that what other panels change is drawn
            view.start; view.spp; view.cursorA; view.cursorB; view.ghost; view.follow; view.quiet; view.showAll; view.reveal
            it.onChannel = { index -> editing = index }
            it.show(tab, view)
        })
    }
    editing?.let { index -> tab.channels.getOrNull(index)?.let { ChannelDialog(it) { editing = null } } }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun ChannelDialog(channel: Channel, onClose: () -> Unit) {
    var name by remember(channel.index) { mutableStateOf(channel.name) }
    var color by remember(channel.index) { mutableStateOf(channel.color) }
    var on by remember(channel.index) { mutableStateOf(channel.on) }
    var trigger by remember(channel.index) { mutableStateOf(channel.trigger) }
    val triggers = listOf("" to R.string.signals_trigger_none, "0" to R.string.signals_trigger_low, "1" to R.string.signals_trigger_high,
        "r" to R.string.signals_trigger_rising, "f" to R.string.signals_trigger_falling, "e" to R.string.signals_trigger_any)
    AlertDialog(
        onDismissRequest = onClose,
        title = { Text("D${channel.index}") },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(12.dp)) {
                OutlinedTextField(name, { name = it.take(40) }, label = { Text(stringResource(R.string.signals_name)) }, singleLine = true)
                val colour = stringResource(R.string.signals_colour)
                FlowRow(horizontalArrangement = Arrangement.spacedBy(10.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                    WIRE_COLORS.forEachIndexed { i, c ->
                        Box(Modifier.size(32.dp).background(Color(c), CircleShape).border(if (c == color) 3.dp else 0.dp, if (c == color) Color.White else Color.Transparent, CircleShape)
                            .semantics { contentDescription = "$colour ${i + 1}" }.clickable { color = c })
                    }
                }
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    Switch(on, { on = it })
                    Text(stringResource(R.string.signals_show))
                }
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    // at once, without closing: one place for each tap
                    OutlinedButton({ Lab.moveChannel(channel.index, -1) }, enabled = channel.on) { Text("↑ " + stringResource(R.string.signals_move_up)) }
                    OutlinedButton({ Lab.moveChannel(channel.index, 1) }, enabled = channel.on) { Text("↓ " + stringResource(R.string.signals_move_down)) }
                }
                Text(stringResource(R.string.signals_trigger))
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    triggers.forEach { (key, label) -> FilterChip(trigger == key, { trigger = key }, { Text(stringResource(label)) }) }
                }
            }
        },
        confirmButton = {
            TextButton({
                Lab.setChannel(channel.index) { it.copy(name = name.trim().ifEmpty { "D${channel.index}" }, color = color, on = on, trigger = trigger) }
                onClose()
            }) { Text(stringResource(R.string.signals_ok)) }
        },
        dismissButton = { TextButton(onClose) { Text(stringResource(R.string.signals_cancel)) } },
    )
}
