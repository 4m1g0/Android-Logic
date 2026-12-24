package org.androidlogic.app.ui

import androidx.activity.compose.LocalActivity
import androidx.compose.foundation.ExperimentalFoundationApi
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.combinedClickable
import androidx.compose.foundation.gestures.Orientation
import androidx.compose.foundation.gestures.draggable
import androidx.compose.foundation.gestures.rememberDraggableState
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.ime
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.FilterChip
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.key
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import org.androidlogic.app.CapState
import org.androidlogic.app.Lab
import org.androidlogic.app.LabState
import org.androidlogic.app.Language
import org.androidlogic.app.R
import org.androidlogic.app.Tab
import org.androidlogic.app.Viewport
import org.androidlogic.app.rateText
import org.androidlogic.app.timeText

private val PANELS = listOf(
    "tab_decoders" to R.string.main_panel_decoders, "tab_table" to R.string.main_panel_table, "tab_bytes" to R.string.main_panel_bytes,
    "tab_measure" to R.string.main_panel_measure, "tab_compare" to R.string.main_panel_compare,
)

@Composable
fun MainScreen(onUsb: () -> Unit) = MaterialTheme(colorScheme = Colors) {
    val state by Lab.state.collectAsStateWithLifecycle()
    val tab = state.tab
    val views = remember { HashMap<String, Viewport>() }
    val captures = remember { HashMap<String, String>() }          // folder of the capture each view was last fitted to
    val screen = LocalView.current
    val running = state.tabs.any { it.running }
    LaunchedEffect(running) { screen.keepScreenOn = running }

    val snack = remember { SnackbarHostState() }
    val context = LocalContext.current
    LaunchedEffect(context) {
        Lab.notices.collect { n ->
            val own = n.text
            val plain = context.getString(n.res)
            snack.showSnackbar(if (own == null) plain else if ('%' in plain) context.getString(n.res, own) else own, withDismissAction = true)
        }
    }

    Surface(Modifier.fillMaxSize(), color = Colors.background) {
        Box(Modifier.safeDrawingPadding()) {
            if (tab != null) {
                val view = views.getOrPut(tab.id) { Viewport() }
                val folder = tab.cap?.folder
                LaunchedEffect(tab.id, folder) {
                    if (folder == null || captures.put(tab.id, folder) == folder || tab.setup.loop) return@LaunchedEffect
                    view.spp = 0.0
                    view.start = 0.0
                    view.follow = true
                    view.ghost = null
                }
                Workspace(state, tab, view, onUsb)
            }
            SnackbarHost(snack, Modifier.align(Alignment.BottomCenter))
        }
    }
}

@Composable
private fun Workspace(state: LabState, tab: Tab, view: Viewport, onUsb: () -> Unit) {
    var open by rememberSaveable { mutableStateOf(true) }
    var panel by rememberSaveable { mutableStateOf(0) }
    var share by rememberSaveable { mutableFloatStateOf(0.45f) }    // of the height, upright
    var side by rememberSaveable { mutableFloatStateOf(340f) }      // dp, lying
    val typing = WindowInsets.ime.getBottom(LocalDensity.current) > 0
    val density = LocalDensity.current.density
    LaunchedEffect(open, panel, tab.id) { if (!open || panel != 4) view.ghost = null }
    val select = { i: Int ->
        open = !(open && panel == i)
        panel = i
    }

    BoxWithConstraints(Modifier.fillMaxSize()) {
        // the keyboard takes height away: it must not turn the layout into the lying one, which would drop the field being written
        val keyboard = with(LocalDensity.current) { WindowInsets.ime.getBottom(this).toDp() }
        val wide = maxWidth > maxHeight + keyboard || maxWidth >= 600.dp
        val height: Dp = maxHeight
        val width: Dp = maxWidth
        Column(Modifier.fillMaxSize()) {
            if (!(wide && typing)) {                                // lying with the keyboard there is only room for the fields
                Tabs(state)
                CaptureBar(tab, view, onUsb)
            }
            if (wide) Row(Modifier.weight(1f).fillMaxWidth()) {
                Signals(state, tab, view, Modifier.weight(1f).fillMaxHeight())
                if (open) {
                    Grip(Orientation.Horizontal) { side = (side - it / density).coerceIn(240f, maxOf(240f, width.value * 0.65f)) }
                    Column(Modifier.width(side.coerceAtMost(maxOf(240f, width.value * 0.65f)).dp).fillMaxHeight()) {
                        PanelTabs(panel, true, select)
                        PanelBody(panel, tab, view, Modifier.weight(1f).fillMaxWidth())
                    }
                } else Column(Modifier.fillMaxHeight().verticalScroll(rememberScrollState())) {
                    PANELS.forEachIndexed { i, (tag, label) -> PanelTab(stringResource(label), false, Modifier.testTag(tag)) { select(i) } }
                }
            } else Column(Modifier.weight(1f).fillMaxWidth()) {
                // with the keyboard the panel takes the place of the signals, so that the field stays in sight
                val all = typing && open
                Signals(state, tab, view, if (all) Modifier.height(0.dp).fillMaxWidth() else Modifier.weight(1f).fillMaxWidth())
                if (open && !all) Grip(Orientation.Vertical) {
                    share -= it / density / height.value
                    if (share < 0.12f) open = false
                    share = share.coerceIn(0.2f, 0.75f)
                }
                PanelTabs(panel, open, select)
                if (open) PanelBody(panel, tab, view, if (all) Modifier.weight(1f).fillMaxWidth() else Modifier.height(height * share).fillMaxWidth())
            }
        }
    }
}

@Composable
private fun Grip(orientation: Orientation, onDrag: (Float) -> Unit) {
    val vertical = orientation == Orientation.Vertical
    Box(
        (if (vertical) Modifier.fillMaxWidth().height(14.dp) else Modifier.fillMaxHeight().width(14.dp))
            .background(Colors.surface).draggable(rememberDraggableState(onDrag), orientation),
        contentAlignment = Alignment.Center,
    ) {
        Box((if (vertical) Modifier.size(40.dp, 4.dp) else Modifier.size(4.dp, 40.dp)).background(Dim, RoundedCornerShape(2.dp)))
    }
}

@Composable
private fun PanelTabs(panel: Int, open: Boolean, select: (Int) -> Unit) {
    Row(Modifier.fillMaxWidth().background(Colors.surface).horizontalScroll(rememberScrollState())) {
        PANELS.forEachIndexed { i, (tag, label) -> PanelTab(stringResource(label), open && panel == i, Modifier.testTag(tag)) { select(i) } }
    }
}

@Composable
private fun PanelTab(name: String, on: Boolean, modifier: Modifier, onClick: () -> Unit) {
    Text(name, modifier.clickable(onClick = onClick).background(if (on) Accent.copy(alpha = 0.2f) else Colors.surface).padding(9.dp, 10.dp),
        color = if (on) Accent else Colors.onSurface, fontSize = 13.sp, maxLines = 1)
}

/** The panels scroll by themselves. */
@Composable
private fun PanelBody(panel: Int, tab: Tab, view: Viewport, modifier: Modifier) = Box(modifier.clipToBounds()) {
    key(tab.id, panel) {
        when (panel) {
            0 -> DecoderPane(tab, view)
            1 -> TablePane(tab, view)
            2 -> BytesPane(tab, view)
            3 -> MeasurePane(tab, view)
            else -> ComparePane(tab, view)
        }
    }
}

/** The signals, with what is going on over them and the size of the capture below. */
@Composable
private fun Signals(state: LabState, tab: Tab, view: Viewport, modifier: Modifier) = Column(modifier.clipToBounds()) {
    val cap = tab.cap
    val unsupported = state.unsupported?.let { stringResource(R.string.main_unsupported, it) }
    val note = cap?.message?.ifEmpty { null } ?: unsupported
    if (note != null) Text(note, Modifier.fillMaxWidth().background(Colors.surface).padding(8.dp, 4.dp), color = Warn, fontSize = 12.sp)
    Box(Modifier.weight(1f).fillMaxWidth(), contentAlignment = Alignment.Center) {
        key(tab.id) { SignalPane(tab, view, Modifier.fillMaxSize()) }
        val blank = when {
            tab.busy -> "…" to ""
            cap?.state == CapState.WAITING -> stringResource(R.string.main_waiting) to
                tab.waits + " · " + stringResource(R.string.main_watched, timeText(cap.seen.toDouble() / maxOf(1L, cap.rate)))
            cap?.state == CapState.STARTING && tab.running -> stringResource(R.string.main_preparing) to ""
            (cap == null || cap.count == 0L) && !tab.running -> stringResource(R.string.main_ready) to stringResource(R.string.main_ready_hint)
            else -> null
        }
        if (blank != null) Column(Modifier.background(Colors.surface.copy(alpha = 0.85f)).padding(16.dp), horizontalAlignment = Alignment.CenterHorizontally) {
            Text(blank.first, fontSize = 17.sp)
            if (blank.second.isNotEmpty()) Text(blank.second, color = Dim, fontSize = 13.sp, textAlign = TextAlign.Center)
        }
    }
    if (cap != null && cap.count > 0) {
        val time = if (cap.rate > 0) timeText(cap.count.toDouble() / cap.rate) + " @ " + rateText(cap.rate.toDouble(), "S/s") else "? S/s"
        val more = if (tab.running) " · " + stringResource(R.string.main_capturing) else ""
        Text(stringResource(R.string.main_status, countText(cap.count), time) + more, Modifier.padding(horizontal = 8.dp), Dim, fontSize = 11.sp, maxLines = 1)
    }
}

// ---- tabs of captures

@OptIn(ExperimentalFoundationApi::class)
@Composable
private fun Tabs(state: LabState) {
    var renaming by rememberSaveable { mutableStateOf<String?>(null) }
    var closing by rememberSaveable { mutableStateOf<String?>(null) }
    var settings by rememberSaveable { mutableStateOf(false) }
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Row(Modifier.weight(1f).horizontalScroll(rememberScrollState()), verticalAlignment = Alignment.CenterVertically) {
            for (t in state.tabs) {
                val on = t.id == state.current
                Row(Modifier.padding(2.dp).border(1.dp, if (on) Accent else Line, RoundedCornerShape(8.dp)), verticalAlignment = Alignment.CenterVertically) {
                    Row(Modifier.combinedClickable(onClick = { Lab.select(t.id) }, onLongClick = { renaming = t.id }).padding(start = 10.dp, top = 8.dp, bottom = 8.dp)) {
                        if (t.running) Text("● ", color = Bad, fontSize = 13.sp)
                        Text(t.name, Modifier.widthIn(max = 140.dp), if (on) Accent else Colors.onSurface, fontSize = 13.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                    Text("✕", Modifier.clickable(onClickLabel = stringResource(R.string.main_close)) {
                        if (t.saved || (t.cap?.count ?: 0) == 0L) Lab.closeTab(t.id) else closing = t.id
                    }.padding(10.dp, 8.dp), color = Dim, fontSize = 13.sp)
                }
            }
            val add = stringResource(R.string.main_tab_new)
            TextButton({ Lab.newTab() }, Modifier.semantics { contentDescription = add }) { Text("＋", fontSize = 18.sp) }
        }
        val label = stringResource(R.string.main_settings)
        TextButton({ settings = true }, Modifier.semantics { contentDescription = label }) { Text("⚙", fontSize = 18.sp) }
    }
    state.tabs.firstOrNull { it.id == renaming }?.let { t ->
        var name by rememberSaveable(t.id) { mutableStateOf(t.name) }
        fun done() {
            Lab.rename(t.id, name)
            renaming = null
        }
        AlertDialog(
            onDismissRequest = { renaming = null },
            confirmButton = { TextButton(::done, enabled = name.isNotBlank()) { Text(stringResource(R.string.main_ok)) } },
            dismissButton = { TextButton({ renaming = null }) { Text(stringResource(R.string.main_cancel)) } },
            title = { Text(stringResource(R.string.main_rename)) },
            text = { OutlinedTextField(name, { name = it.take(80) }, singleLine = true) },
        )
    }
    state.tabs.firstOrNull { it.id == closing }?.let { t ->
        AlertDialog(
            onDismissRequest = { closing = null },
            confirmButton = {
                TextButton({
                    Lab.closeTab(t.id)
                    closing = null
                }) { Text(stringResource(R.string.main_discard), color = Bad) }
            },
            dismissButton = { TextButton({ closing = null }) { Text(stringResource(R.string.main_keep)) } },
            title = { Text(stringResource(R.string.main_close_title, t.name)) },
            text = { Text(stringResource(R.string.main_close_text)) },
        )
    }
    if (settings) Settings { settings = false }
}

@Composable
private fun Settings(onClose: () -> Unit) {
    val activity = LocalActivity.current ?: return
    val folder = remember { activity.getExternalFilesDir("decoders")?.absolutePath.orEmpty() }
    val now = Language.of(activity)
    AlertDialog(
        onDismissRequest = onClose,
        confirmButton = { TextButton(onClose) { Text(stringResource(R.string.main_ok)) } },
        title = { Text(stringResource(R.string.main_settings)) },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()), Arrangement.spacedBy(8.dp)) {
                Text("🌐 " + stringResource(R.string.main_language), color = Accent)
                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    for ((tag, name) in listOf("" to stringResource(R.string.main_language_phone)) + Language.ALL) {
                        FilterChip(now == tag, { Language.set(activity, tag) }, { Text(name) })
                    }
                }
                Text(stringResource(R.string.main_decoders_folder), color = Accent)
                SelectionContainer { Text(folder, fontSize = 12.sp) }
                Text(stringResource(R.string.main_licences), color = Accent)
                Text(stringResource(R.string.main_licence_text), fontSize = 12.sp)
            }
        },
    )
}
