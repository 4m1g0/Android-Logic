package org.androidlogic.app.ui

import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts.CreateDocument
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.conflate
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.androidlogic.app.*
import org.androidlogic.app.R
import org.json.JSONArray
import org.json.JSONObject

private const val PAGE = 200

private data class Item(val start: Long, val end: Long, val level: Int, val cls: Int, val text: String)

/** What was chosen in each tab, kept while other panes are shown. */
private class Filter {
    var decoder by mutableStateOf("")
    var text by mutableStateOf("")
    /** Rows switched on or off by hand, "level.row"; the others are as in the drawing. */
    var rows by mutableStateOf(emptyMap<String, Boolean>())
    var span by mutableStateOf(false)
}
private val filters = HashMap<String, Filter>()

/** What was decoded, in a table that can be searched, filtered and exported. */
@Composable
fun TablePane(tab: Tab, view: Viewport) {
    val f = filters.getOrPut(tab.id) { Filter() }
    val run = tab.decoders.firstOrNull { it.setup.id == f.decoder } ?: tab.decoders.firstOrNull()
    var saving by rememberSaveable { mutableStateOf<Pair<String, String>?>(null) }      // decoder and query, until the file is chosen
    val create = rememberLauncherForActivityResult(CreateDocument("text/csv")) { uri: Uri? ->
        saving?.let { (d, q) -> if (uri != null) Lab.saveTable(uri, d, JSONObject(q)) }
        saving = null
    }
    val cap = tab.cap
    if (run == null || cap == null || run.handle == 0L) return PaneHint(stringResource(R.string.panels_table_empty))

    val info = run.setup.stack.map { Lab.catalogue[it.id] }
    val rows = info.flatMapIndexed { i, d -> d?.rows.orEmpty().mapIndexed { j, r -> "$i.$j" to if (info.size > 1) "${d!!.name}: ${r.name}" else r.name } }
        .filter { it.first in run.status.counts }
    fun isOn(row: String) = f.rows[row] ?: (row !in run.setup.hidden)
    val a = view.cursorA
    val b = view.cursorB
    val span = if (f.span && a != null && b != null) minOf(a, b) to maxOf(a, b) else null
    var text by remember(tab.id) { mutableStateOf(f.text) }
    LaunchedEffect(tab.id, text) { if (text != f.text) { delay(200); f.text = text } }
    val query = JSONObject().put("rows", JSONArray(rows.map { it.first }.filter(::isOn))).put("text", f.text)
        .put("from", span?.first ?: 0L).put("to", span?.second ?: -1L).put("skip", JSONArray()).toString()

    val list = remember(tab.id, run.handle, query) { LazyListState() }
    var selected by remember(list) { mutableIntStateOf(-1) }
    val pages = rememberPages(run.handle to query, list, run.status.version, run.status.done) { p ->
        val r = JSONObject(String(Native.decodeTable(run.handle, query, p * PAGE.toLong(), PAGE, -1.0)))
        val items = r.getJSONArray("items")
        r.getInt("total") to List(items.length()) { n -> items.getJSONArray(n).let { Item(it.getLong(0), it.getLong(1), it.getInt(2), it.getInt(4), it.getString(5)) } }
    }
    val scope = rememberCoroutineScope()

    Column(Modifier.fillMaxSize().padding(horizontal = 8.dp)) {
        if (tab.decoders.size > 1) PaneChooser(tab.decoders.map { it.setup.id to stackName(it) }, run.setup.id) { f.decoder = it; f.rows = emptyMap() }
        OutlinedTextField(text, { text = it }, Modifier.fillMaxWidth().testTag("table_search"), singleLine = true,
            placeholder = { Text(stringResource(R.string.panels_search)) })
        Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            FilterChip(f.span, { f.span = !f.span }, { Text(stringResource(R.string.panels_between)) }, enabled = f.span || (a != null && b != null))
            for ((id, name) in rows) FilterChip(isOn(id), { f.rows = f.rows + (id to !isOn(id)) }, { Text(name) })
        }
        LazyColumn(Modifier.weight(1f).fillMaxWidth().testTag("table_list"), list) {
            items(pages.total) { n ->
                val line = pages[n]
                Row(Modifier.fillMaxWidth().heightIn(min = 32.dp).background(if (n == selected) Line else Color.Transparent)
                    .clickable(enabled = line != null) { selected = n; showSpan(view, line!!.start.toDouble(), line.end.toDouble()) },
                    Arrangement.spacedBy(6.dp), Alignment.CenterVertically) {
                    if (line != null) {
                        Text(momentText(cap, line.start), Modifier.width(88.dp), fontSize = 12.sp, maxLines = 1)
                        Text(info.getOrNull(line.level)?.annotations?.getOrNull(line.cls).orEmpty(), Modifier.width(80.dp), Dim, fontSize = 12.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                        Text(line.text, Modifier.weight(1f), fontSize = 13.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                }
            }
        }
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Text(stringResource(R.string.panels_items, itemCount(pages.total.toLong())), Modifier.weight(1f), Dim, fontSize = 12.sp)
            TextButton({
                scope.launch {
                    val at = view.start + view.spp * view.width / 2
                    val middle = if (view.spp > 0) at else cap.count / 2.0
                    val n = withContext(Dispatchers.IO) { JSONObject(String(Native.decodeTable(run.handle, query, 0, 1, middle))).optInt("at", -1) }
                    if (n >= 0 && n < pages.total) { selected = n; list.scrollToItem(maxOf(0, n - list.layoutInfo.visibleItemsInfo.size / 2)) }
                }
            }, enabled = pages.total > 0) { Text(stringResource(R.string.panels_here)) }
            TextButton({
                saving = run.setup.id to query
                create.launch("${tab.name} ${info.lastOrNull()?.name ?: "decoded"}.csv")
            }, enabled = pages.total > 0) { Text(stringResource(R.string.panels_csv)) }
        }
    }
}

// ---- shared by the panes

/** A list of any length: only the pages that are seen are asked for, and they are asked again when the version changes. */
internal class Pages<T> {
    var total by mutableIntStateOf(0)
    val loaded = mutableStateMapOf<Int, Pair<Long, List<T>>>()
    operator fun get(n: Int): T? = loaded[n / PAGE]?.second?.getOrNull(n % PAGE)
}

/** load: page of 200 items -> total and items; runs outside of the main thread. */
@Composable
internal fun <T> rememberPages(key: Any, list: LazyListState, version: Long, done: Boolean, load: (Int) -> Pair<Int, List<T>>): Pages<T> {
    val pages = remember(key) { Pages<T>() }
    val now by rememberUpdatedState(version)
    val over by rememberUpdatedState(done)
    val get by rememberUpdatedState(load)
    LaunchedEffect(key, list) {
        snapshotFlow {
            val seen = list.layoutInfo.visibleItemsInfo
            Triple((seen.firstOrNull()?.index ?: 0) / PAGE, (seen.lastOrNull()?.index ?: 0) / PAGE, now)
        }.conflate().collect { (first, last, v) ->
            for (p in first..last) {
                if (pages.loaded[p]?.first == v) continue
                val (total, items) = withContext(Dispatchers.IO) { get(p) }
                pages.total = total
                pages.loaded[p] = v to items
            }
            if (pages.loaded.size > 8) pages.loaded.keys.filter { it < first - 2 || it > last + 2 }.forEach { pages.loaded.remove(it) }
            if (!over) delay(300)       // while decoding, the table is sorted again with every change
        }
    }
    return pages
}

/** Brings [a, b] to the middle, without zooming if it already looks right. */
internal fun showSpan(view: Viewport, a: Double, b: Double) {
    val n = maxOf(1.0, b - a)
    val px = if (view.spp > 0) n / view.spp else 0.0
    view.goTo(((a + b) / 2).toLong(), if (px < 24 || px > view.width * 0.8) n / 0.3 else null)
}

/** Time of a sample, from the trigger. */
internal fun momentText(cap: CapInfo, sample: Long): String {
    val s = sample - maxOf(cap.trigger, 0)
    return if (cap.rate > 0) timeText(s.toDouble() / cap.rate) else itemCount(s)
}

internal fun itemCount(n: Long): String = countText(n)

internal fun stackName(d: DecoderRun) = d.setup.stack.joinToString(" › ") { Lab.catalogue[it.id]?.name ?: it.id }

@Composable
internal fun PaneHint(text: String) = Text(text, Modifier.fillMaxWidth().padding(16.dp), Dim)

@Composable
internal fun <K> PaneChooser(options: List<Pair<K, String>>, selected: K, modifier: Modifier = Modifier, onSelect: (K) -> Unit) {
    var open by remember { mutableStateOf(false) }
    Box(modifier) {
        OutlinedButton({ open = true }) { Text((options.firstOrNull { it.first == selected }?.second ?: "—") + " ▾", maxLines = 1, overflow = TextOverflow.Ellipsis) }
        DropdownMenu(open, { open = false }) {
            for ((key, name) in options) DropdownMenuItem({ Text(name) }, { open = false; onSelect(key) })
        }
    }
}
