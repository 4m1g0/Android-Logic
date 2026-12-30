package org.lizardapps.logic.ui

import android.content.Context
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.OutlinedButton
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
import androidx.compose.ui.unit.sp
import org.lizardapps.logic.Device
import org.lizardapps.logic.Lab
import org.lizardapps.logic.R
import org.lizardapps.logic.Tab

/** 200 ms of the demo hold its four messages; at 8 MS/s even its 1 MHz clock is sampled well, so the example gives no warnings. */
private const val EXAMPLE_RATE = 8_000_000L
private const val EXAMPLE_LIMIT = 1_600_000L

/** Whether the user has put the start guide away. It stays reachable in the help. */
internal object GuidePrefs {
    private const val KEY = "hidden"
    private fun prefs(c: Context) = c.getSharedPreferences("guide", Context.MODE_PRIVATE)
    fun hidden(c: Context) = prefs(c).getBoolean(KEY, false)
    fun hide(c: Context, value: Boolean) = prefs(c).edit().putBoolean(KEY, value).apply()
}

/** A capture of the demo signals, in a new tab if this one has something to lose. */
internal fun tryExample(tab: Tab) {
    if (tab.cap != null || tab.running || tab.busy) Lab.newTab()
    else for (c in tab.channels) if (c.trigger.isNotEmpty()) Lab.setChannel(c.index) { it.copy(trigger = "") }
    Lab.setSetup { it.copy(device = Device.DEMO, rate = EXAMPLE_RATE, limit = EXAMPLE_LIMIT, loop = false, trigger = null) }
    Lab.run()
}

@Composable
private fun Steps() {
    for ((title, text) in listOf(R.string.guide_connect to R.string.guide_connect_text, R.string.guide_capture to R.string.guide_capture_text,
        R.string.guide_understand to R.string.guide_understand_text)) Column {
        Text(stringResource(title), color = Accent, fontSize = 15.sp)
        Text(stringResource(text), fontSize = 13.sp)
    }
}

/** What an empty tab shows instead of nothing. The buttons stay at the bottom; the steps scroll when the screen is low. */
@OptIn(ExperimentalLayoutApi::class)
@Composable
internal fun StartCard(onCapture: () -> Unit, onExample: () -> Unit, onHide: () -> Unit) {
    Column(Modifier.fillMaxSize().background(Colors.surface).padding(16.dp, 8.dp), Arrangement.spacedBy(8.dp)) {
        Column(Modifier.weight(1f).verticalScroll(rememberScrollState()), Arrangement.spacedBy(10.dp)) { Steps() }
        FlowRow(Modifier.fillMaxWidth(), Arrangement.spacedBy(8.dp), itemVerticalAlignment = Alignment.CenterVertically) {
            Button(onExample, Modifier.testTag("example")) { Text(stringResource(R.string.guide_example)) }
            OutlinedButton(onCapture, Modifier.testTag("guide_capture")) { Text(stringResource(R.string.guide_capture_button)) }
            TextButton(onHide, Modifier.testTag("guide_hide")) { Text(stringResource(R.string.guide_hide)) }
        }
    }
}

/** The guide again, the words and the gestures. */
@Composable
internal fun HelpDialog(tab: Tab?, onClose: () -> Unit) {
    AlertDialog(
        onDismissRequest = onClose,
        confirmButton = { TextButton(onClose) { Text(stringResource(R.string.guide_close)) } },
        dismissButton = { if (tab != null) TextButton({ onClose(); tryExample(tab) }) { Text(stringResource(R.string.guide_example)) } },
        title = { Text(stringResource(R.string.guide_help)) },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()).testTag("help"), Arrangement.spacedBy(10.dp)) {
                Steps()
                Text(stringResource(R.string.guide_words), color = Accent, fontSize = 15.sp)
                for (w in listOf(R.string.guide_w_channel, R.string.guide_w_rate, R.string.guide_w_trigger, R.string.guide_w_decoder, R.string.guide_w_baud))
                    Text(stringResource(w), fontSize = 13.sp)
                Text(stringResource(R.string.guide_gestures), color = Accent, fontSize = 15.sp)
                Text(stringResource(R.string.guide_gestures_text), fontSize = 13.sp)
            }
        },
    )
}

/** The discreet offer after a capture that nothing decodes yet. */
@Composable
internal fun FindBar(onFind: () -> Unit, onNo: () -> Unit) {
    val no = stringResource(R.string.guide_find_no)
    Row(Modifier.fillMaxWidth().background(Colors.surface).padding(8.dp, 4.dp), Arrangement.spacedBy(8.dp), Alignment.CenterVertically) {
        Text(stringResource(R.string.guide_find), Modifier.weight(1f), fontSize = 14.sp)
        Tool(stringResource(R.string.guide_find_yes), Modifier.testTag("find"), on = true, onClick = onFind)
        Tool("✕", Modifier.named(no), onClick = onNo)
    }
}
