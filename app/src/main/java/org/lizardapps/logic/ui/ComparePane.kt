package org.lizardapps.logic.ui

import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.lizardapps.logic.*
import org.lizardapps.logic.R
import org.json.JSONArray
import org.json.JSONObject

/** What was chosen in each tab, kept while other panes are shown. */
private class Choice {
    var other by mutableStateOf("")
    var align by mutableStateOf("trigger")
    var decoder by mutableStateOf("")
    var overlay by mutableStateOf(true)
    var started by mutableStateOf(false)
}
private val choices = HashMap<String, Choice>()

/** of: the two captures it was made with. */
private data class Result(val of: Pair<Long, Long>, val json: JSONObject)

/** The annotations that only say that there is a start or stop bit. */
private val NOISE = Regex("""\b(start|stop|parity) bit\b""", RegexOption.IGNORE_CASE)
private val BITS = Regex("""\b(bits?|transfers|packets)\b""", RegexOption.IGNORE_CASE)

private fun finished(t: Tab) = t.cap != null && t.cap.count > 0 && !t.running && t.cap.state >= CapState.DONE

/** This capture against the one of another tab. */
@Composable
fun ComparePane(tab: Tab, view: Viewport) {
    val state by Lab.state.collectAsState()
    if (!finished(tab)) return PaneHint(stringResource(R.string.panels_compare_first))
    val cap = tab.cap!!
    val others = state.tabs.filter { it.id != tab.id && finished(it) }
    if (others.isEmpty()) return PaneHint(stringResource(R.string.panels_compare_other))
    val c = choices.getOrPut(tab.id) { Choice() }
    val here = state.tabs.indexOfFirst { it.id == tab.id }
    val other = others.firstOrNull { it.id == c.other }
        ?: others.firstOrNull { state.tabs.indexOf(it) < here && it.channels.size == tab.channels.size } ?: others.first()
    SideEffect { c.other = other.id }
    val run = tab.decoders.firstOrNull { it.setup.id == c.decoder } ?: tab.decoders.lastOrNull()
    val twin = run?.let { r ->
        other.decoders.firstOrNull { it.setup.stack == r.setup.stack } ?: other.decoders.firstOrNull { e -> e.setup.stack.map { it.id } == r.setup.stack.map { it.id } }
    }

    val of = cap.handle to other.cap!!.handle
    var result by remember(tab.id) { mutableStateOf<Result?>(null) }
    val channels = (0 until minOf(tab.channels.size, other.channels.size)).filter { tab.channels[it].on }
    LaunchedEffect(c.started, of, c.align, channels, run?.setup, run?.status?.done, run?.status?.version, twin?.handle, twin?.status?.done, twin?.status?.version) {
        if (!c.started) return@LaunchedEffect
        // the rows that are shown of the last level, without those of the bits
        val info = run?.setup?.stack?.map { Lab.catalogue[it.id] }.orEmpty()
        val rows = info.flatMapIndexed { i, d -> d?.rows.orEmpty().mapIndexed { j, r -> Triple(i, "$i.$j", r.name) } }
            .filter { run != null && it.second in run.status.counts && it.second !in run.setup.hidden }
        val plain = rows.filterNot { BITS.containsMatchIn(it.third) }.ifEmpty { rows }
        val top = plain.maxOfOrNull { it.first }
        val pick = plain.filter { it.first == top }.map { it.second }
        val ready = pick.isNotEmpty() && run != null && run.status.done && run.handle != 0L && twin != null && twin.status.done && twin.handle != 0L
        val skip = JSONArray()
        info.forEachIndexed { i, d -> d?.annotations.orEmpty().forEachIndexed { k, name -> if (NOISE.containsMatchIn(name)) skip.put(JSONArray().put(i).put(k)) } }
        val spec = JSONObject().put("align", c.align).put("channels", JSONArray(channels)).put("names", JSONArray(tab.channels.map { it.name }))
            .put("rows", JSONArray(pick)).put("skip", skip).toString()
        val json = withContext(Dispatchers.IO) { JSONObject(String(Native.compare(of.first, of.second, spec, if (ready) run!!.handle else 0, if (ready) twin!!.handle else 0))) }
        if (run != null && pick.isNotEmpty() && !ready) json.put("decoded", JSONObject().put(if (twin == null) "missing" else "busy", true))
        result = Result(of, json)
    }
    val r = result?.takeIf { c.started && it.of == of }?.json
    val error = r?.optString("error").orEmpty()
    val zero = r?.optJSONArray("zero")

    // the contract of the ghost has no scale: it can only be drawn when both have the same rate
    val sameRate = cap.rate == other.cap.rate
    val ghost = if (c.overlay && sameRate && zero != null) of.second to zero.getLong(1) - zero.getLong(0) else null
    DisposableEffect(view, tab.id, ghost) {
        view.ghost = ghost
        onDispose { view.ghost = null }
    }

    val rate = if (cap.rate > 0) cap.rate.toDouble() else 1.0
    /** To a moment from the common zero, and w seconds from it. */
    fun seen(t: Double, w: Double = 0.0) {
        val at = zero!!.getLong(0) + t * rate
        showSpan(view, at - w * rate * 0.2, at + maxOf(w, 1e-9) * rate)
    }

    LazyColumn(Modifier.fillMaxSize().padding(horizontal = 8.dp)) {
        item {
            Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                Labelled(stringResource(R.string.panels_with)) { PaneChooser(others.map { it.id to it.name }, other.id, Modifier.testTag("compare_with")) { c.other = it } }
                Labelled(stringResource(R.string.panels_align)) {
                    PaneChooser(listOf("trigger" to stringResource(R.string.panels_align_trigger), "activity" to stringResource(R.string.panels_align_activity)), c.align) { c.align = it }
                }
                if (run != null) Labelled(stringResource(R.string.panels_messages)) { PaneChooser(tab.decoders.map { it.setup.id to stackName(it) }, run.setup.id) { c.decoder = it } }
                if (sameRate) Row(verticalAlignment = Alignment.CenterVertically) {
                    Switch(c.overlay, { c.overlay = it })
                    Text(stringResource(R.string.panels_overlay), Modifier.padding(start = 8.dp), fontSize = 13.sp)
                } else Text(stringResource(R.string.panels_rates), color = Dim, fontSize = 12.sp)
                if (!c.started) Button({ c.started = true }, Modifier.testTag("compare_go")) { Text(stringResource(R.string.panels_compare)) }
                else if (r == null) Text(stringResource(R.string.panels_comparing), color = Dim)
                if (error.isNotEmpty()) Text(error, color = Warn)
            }
        }
        if (r == null || zero == null || error.isNotEmpty()) return@LazyColumn

        // what was sent says more than the edges: it goes first
        if (run == null) item { Text(stringResource(R.string.panels_no_decoder), color = Dim) }
        else {
            val q = r.optJSONObject("decoded")
            item {
                Column(Modifier.padding(top = 12.dp)) {
                    Text(stringResource(R.string.panels_decoded))
                    when {
                        q == null -> Text(stringResource(R.string.panels_nothing), color = Dim)
                        q.optBoolean("busy") -> Text(stringResource(R.string.panels_decoding), color = Dim)
                        q.optBoolean("missing") -> {
                            Text(stringResource(R.string.panels_missing, other.name), color = Dim)
                            Button({
                                // Lab only adds to the current tab; a new id, not to replace one of that tab
                                Lab.select(other.id)
                                Lab.putDecoder(run.setup.copy(id = java.util.UUID.randomUUID().toString().take(8)))
                                Lab.select(tab.id)
                            }) { Text(stringResource(R.string.panels_add_there)) }
                        }
                        else -> {
                            val equal = itemCount(q.getLong("equal"))
                            if (q.getJSONArray("hunks").length() == 0) Text(stringResource(R.string.panels_same, equal), color = Good)
                            else Text(stringResource(R.string.panels_counts, equal, itemCount(q.getLong("only_a")), itemCount(q.getLong("only_b"))))
                            val shift = q.optJSONObject("shift")
                            val worst = shift?.getDouble("worst") ?: 0.0
                            if (shift != null && kotlin.math.abs(worst) > 2 / rate) {
                                val at = shift.getDouble("at")
                                Text(stringResource(if (worst > 0) R.string.panels_later else R.string.panels_earlier, timeText(kotlin.math.abs(worst)), timeText(at)),
                                    Modifier.clickable { seen(at) }.padding(vertical = 4.dp), Dim, fontSize = 12.sp)
                            }
                            if (q.optBoolean("partial")) Text(stringResource(R.string.panels_partial), color = Warn, fontSize = 12.sp)
                        }
                    }
                }
            }
            val hunks = q?.optJSONArray("hunks")
            if (q != null && hunks != null) {
                items((0 until hunks.length()).map(hunks::getJSONObject)) { k ->
                    Column(Modifier.padding(top = 8.dp)) {
                        for ((side, count, more) in listOf(Triple("a", "na", R.string.panels_more_here), Triple("b", "nb", R.string.panels_more_other))) {
                            val lines = k.getJSONArray(side)
                            for (i in 0 until minOf(lines.length(), 12)) {
                                val x = lines.getJSONArray(i)
                                val t = x.getDouble(0)
                                Row(Modifier.fillMaxWidth().clickable { seen(t, x.getDouble(1) - t) }.padding(vertical = 4.dp), Arrangement.spacedBy(6.dp)) {
                                    Text(if (side == "a") "−" else "+", color = if (side == "a") Bad else Good, fontSize = 13.sp)
                                    Text(timeText(t), Modifier.width(88.dp), Dim, fontSize = 12.sp, maxLines = 1)
                                    Text(x.getString(3), Modifier.weight(1f), if (side == "a") Bad else Good, fontSize = 13.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                }
                            }
                            if (k.getLong(count) > 12) Text(stringResource(more, itemCount(k.getLong(count) - 12)), color = Dim, fontSize = 12.sp)
                        }
                    }
                }
                if (q.getInt("blocks") > hunks.length()) item { Text(stringResource(R.string.panels_first_blocks, hunks.length(), itemCount(q.getLong("blocks"))), color = Dim, fontSize = 12.sp) }
            }
        }

        val all = r.getJSONArray("channels").let { a -> List(a.length(), a::getJSONObject) }
        val (different, same) = all.partition { !it.isNull("diff") }
        item {
            Column(Modifier.padding(top = 12.dp)) {
                Text(stringResource(R.string.panels_signals))
                val equal = if (same.isEmpty()) "" else " " + stringResource(R.string.panels_equal, same.joinToString { tab.channels[it.getInt("ch")].name })
                Text(stringResource(R.string.panels_from_to, timeText(r.getDouble("from")), timeText(r.getDouble("to"))) + equal, color = Dim, fontSize = 12.sp)
                if (different.isEmpty()) Text(stringResource(R.string.panels_no_difference), color = Good)
            }
        }
        items(different) { x ->
            val channel = tab.channels[x.getInt("ch")]
            val d = x.getJSONObject("diff")
            val what = d.getString("what")
            val level = when (what) { "high" -> stringResource(R.string.panels_high); "low" -> stringResource(R.string.panels_low); else -> what }
            val why = when {
                !d.has("a") -> what
                what == "first change" -> stringResource(R.string.panels_first_change, timeText(d.getDouble("a")), timeText(d.getDouble("b")))
                else -> stringResource(R.string.panels_width, level, timeText(d.getDouble("a")), timeText(d.getDouble("b")))
            }
            Column(Modifier.fillMaxWidth().padding(top = 8.dp)) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Text(channel.name, Modifier.weight(1f), Color(channel.color))
                    TextButton({ seen(d.getDouble("t"), if (what == "first change") 0.0 else d.optDouble("a", 0.0)) }) { Text(stringResource(R.string.panels_first_difference)) }
                }
                Text(why, fontSize = 13.sp)
                val edges = x.getJSONArray("edges")
                val freq = x.getJSONArray("freq")
                val duty = x.getJSONArray("duty")
                fun hz(i: Int) = if (freq.isNull(i)) "—" else rateText(freq.getDouble(i))
                fun percent(i: Int) = "%.1f %%".format(java.util.Locale.ROOT, 100 * duty.getDouble(i))
                Text(stringResource(R.string.panels_both, itemCount(edges.getLong(0)), itemCount(edges.getLong(1)), hz(0), hz(1), percent(0), percent(1)), color = Dim, fontSize = 12.sp)
            }
        }
    }
}

@Composable
private fun Labelled(label: String, content: @Composable () -> Unit) {
    Row(verticalAlignment = Alignment.CenterVertically) {
        Text(label, Modifier.width(112.dp), Dim, fontSize = 13.sp)
        content()
    }
}
