package org.androidlogic.app.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext
import org.androidlogic.app.*
import org.androidlogic.app.R
import org.json.JSONArray

private const val MOST = 400_000_000L

private data class Stat(val rising: Long, val falling: Long, val freq: Double?, val duty: Double?)

/** Between the cursors: time, edges, frequency and duty cycle of each channel; and the markers. */
@Composable
fun MeasurePane(tab: Tab, view: Viewport) {
    val cap = tab.cap
    val a = view.cursorA
    val b = view.cursorB
    val cursors = a != null && b != null
    // without cursors, what is on the screen
    val range by remember(view, cap?.count, a, b) {
        derivedStateOf {
            val n = cap?.count ?: 0
            if (a != null && b != null) minOf(a, b) to maxOf(a, b)
            else if (view.spp <= 0) 0L to n
            else view.start.toLong().coerceIn(0, n) to view.end.toLong().coerceIn(0, n)
        }
    }
    val (from, to) = range
    val finished = cap != null && !tab.running && cap.state >= CapState.DONE
    var stats by remember(cap?.handle) { mutableStateOf<Pair<Pair<Long, Long>, List<Stat>>?>(null) }
    LaunchedEffect(cap?.handle, finished, range, tab.channels.size) {
        if (cap == null || !finished || to <= from || to - from > MOST) return@LaunchedEffect
        delay(200)
        stats = withContext(Dispatchers.IO) {
            val r = JSONArray(String(Native.stats(cap.handle, from, to, tab.channels.size)))
            range to List(r.length()) { i ->
                r.getJSONObject(i).let { Stat(it.getLong("rising"), it.getLong("falling"), if (it.isNull("freq")) null else it.getDouble("freq"), if (it.isNull("duty")) null else it.getDouble("duty")) }
            }
        }
    }
    var renaming by remember { mutableStateOf<Marker?>(null) }
    val markers = tab.markers.sortedBy { it.sample }
    fun add(sample: Long) {
        val name = generateSequence(1) { it + 1 }.map { "M$it" }.first { name -> tab.markers.none { it.name == name } }
        Lab.setMarkers(tab.markers + Marker(sample, name))
    }
    fun length(n: Long) = if (cap != null && cap.rate > 0) timeText(n.toDouble() / cap.rate) else itemCount(n)

    LazyColumn(Modifier.fillMaxSize().padding(horizontal = 8.dp).testTag("measure_list")) {
        item {
            if (cap == null) PaneHint(stringResource(R.string.panels_measure_empty))
            else Column {
                Text(stringResource(if (cursors) R.string.panels_between_title else R.string.panels_screen_title), color = Dim, fontSize = 12.sp)
                Text(length(to - from), fontSize = 22.sp)
                val freq = if (cap.rate > 0 && to > from) rateText(cap.rate.toDouble() / (to - from)) + " · " else ""
                Text(freq + stringResource(R.string.panels_range, itemCount(to - from), momentText(cap, from), momentText(cap, to)), color = Dim, fontSize = 12.sp)
                if (!cursors) Text(stringResource(R.string.panels_cursor_hint), color = Dim, fontSize = 12.sp)
                when {
                    !finished -> Text(stringResource(R.string.panels_measure_wait), color = Dim)
                    to - from > MOST -> Text(stringResource(R.string.panels_too_long), color = Warn)
                    else -> {
                        StatRow(listOf("", "↑", "↓", stringResource(R.string.panels_average), stringResource(R.string.panels_duty)), Dim)
                        val s = stats?.takeIf { it.first == range }?.second
                        for (c in tab.channels.filter { it.on }) {
                            val q = s?.getOrNull(c.index)
                            StatRow(listOf(c.name, q?.let { itemCount(it.rising) } ?: "…", q?.let { itemCount(it.falling) } ?: "…",
                                q?.freq?.let { rateText(it) } ?: "—", q?.duty?.let { "%.1f %%".format(java.util.Locale.ROOT, it * 100) } ?: "—"), Color(c.color))
                        }
                    }
                }
            }
        }
        item {
            Column(Modifier.padding(top = 16.dp)) {
                Text(stringResource(R.string.panels_markers))
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedButton({ add((if (view.spp > 0) view.start + view.spp * view.width / 2 else cap!!.count / 2.0).toLong().coerceIn(0, maxOf(0, cap!!.count - 1))) },
                        enabled = cap != null && cap.count > 0) { Text(stringResource(R.string.panels_add_center)) }
                    OutlinedButton({ add(a!!) }, enabled = a != null) { Text(stringResource(R.string.panels_add_a)) }
                }
                if (markers.isEmpty()) Text(stringResource(R.string.panels_no_markers), color = Dim, fontSize = 12.sp)
            }
        }
        itemsIndexed(markers) { i, m ->
            Row(Modifier.fillMaxWidth().clickable { view.goTo(m.sample) }, verticalAlignment = Alignment.CenterVertically) {
                Text(m.name, Modifier.weight(1f), maxLines = 1, overflow = TextOverflow.Ellipsis)
                Column(horizontalAlignment = Alignment.End) {
                    Text(cap?.let { momentText(it, m.sample) } ?: itemCount(m.sample), fontSize = 12.sp)
                    if (i > 0) Text("+" + length(m.sample - markers[i - 1].sample), color = Dim, fontSize = 11.sp)
                }
                TextButton({ renaming = m }) { Text("✎") }
                TextButton({ Lab.setMarkers(tab.markers - m) }) { Text("✕") }
            }
        }
    }
    renaming?.let { m ->
        var name by remember(m) { mutableStateOf(m.name) }
        AlertDialog({ renaming = null }, title = { Text(stringResource(R.string.panels_marker_name)) },
            text = { OutlinedTextField(name, { name = it.take(30) }, singleLine = true) },
            confirmButton = {
                TextButton({
                    Lab.setMarkers(tab.markers.map { if (it == m) it.copy(name = name.trim().ifEmpty { m.name }) else it })
                    renaming = null
                }) { Text(stringResource(android.R.string.ok)) }
            },
            dismissButton = { TextButton({ renaming = null }) { Text(stringResource(android.R.string.cancel)) } })
    }
}

@Composable
private fun StatRow(cells: List<String>, first: Color) {
    Row(Modifier.fillMaxWidth().padding(vertical = 3.dp), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
        cells.forEachIndexed { i, t ->
            Text(t, Modifier.weight(if (i == 0 || i == 3) 1.4f else 1f), if (i == 0) first else Color.Unspecified, fontSize = 12.sp,
                textAlign = if (i == 0) TextAlign.Start else TextAlign.End, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
    }
}
