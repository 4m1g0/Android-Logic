package org.androidlogic.app.ui

import android.net.Uri
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts.CreateDocument
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.testTag
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.text.SpanStyle
import androidx.compose.ui.text.TextLayoutResult
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.buildAnnotatedString
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.rememberTextMeasurer
import androidx.compose.ui.text.withStyle
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.androidlogic.app.*
import org.androidlogic.app.R

private data class Kind(val run: DecoderRun, val level: Int, val cls: Int, val count: Long, val name: String) {
    val key get() = "${run.setup.id} $level.$cls"
}
private val chosen = HashMap<String, String>()      // of each tab

/** The bytes that the decoders extracted, in hexadecimal. */
@Composable
fun BytesPane(tab: Tab, view: Viewport) {
    val all = tab.decoders.filter { it.handle != 0L }.flatMap { d ->
        d.status.binary.entries.sortedBy { it.key }.map { (k, n) ->
            val (i, c) = k.split('.').map(String::toInt)
            val info = Lab.catalogue[d.setup.stack[i].id]
            Kind(d, i, c, n, "${info?.name}: ${info?.binary?.getOrNull(c) ?: k}")
        }
    }
    var pick by remember(tab.id) { mutableStateOf(chosen[tab.id]) }
    var saving by rememberSaveable { mutableStateOf<Triple<String, Int, Int>?>(null) }
    val create = rememberLauncherForActivityResult(CreateDocument("application/octet-stream")) { uri: Uri? ->
        saving?.let { (d, level, cls) -> if (uri != null) Lab.saveBytes(uri, d, level, cls) }
        saving = null
    }
    val kind = all.firstOrNull { it.key == pick } ?: all.firstOrNull()
    if (kind == null || tab.cap == null) return PaneHint(stringResource(R.string.panels_bytes_empty))

    Column(Modifier.fillMaxSize().padding(horizontal = 8.dp)) {
        PaneChooser(all.map { it.key to it.name }, kind.key) { chosen[tab.id] = it; pick = it }
        BoxWithConstraints(Modifier.weight(1f).fillMaxWidth()) {
            val style = TextStyle(fontFamily = FontFamily.Monospace, fontSize = 13.sp, color = MaterialTheme.colorScheme.onSurface)
            val measurer = rememberTextMeasurer()
            val wide = with(LocalDensity.current) { measurer.measure("0".repeat(8 + 16 * 4 + 1), style).size.width.toDp() } <= maxWidth
            HexList(kind, view, if (wide) 16 else 8, style)
        }
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
            Text(stringResource(R.string.panels_bytes, itemCount(kind.count)), Modifier.weight(1f), Dim, fontSize = 12.sp)
            TextButton({
                saving = Triple(kind.run.setup.id, kind.level, kind.cls)
                create.launch("${tab.name} ${kind.name.substringAfter(": ")}.bin")
            }) { Text(stringResource(R.string.panels_save_bin)) }
        }
    }
}

@Composable
private fun HexList(kind: Kind, view: Viewport, per: Int, style: TextStyle) {
    val handle = kind.run.handle
    val list = remember(handle, kind.key, per) { LazyListState() }
    var selected by remember(list) { mutableLongStateOf(-1L) }
    val pages = rememberPages(list, list, kind.count, kind.run.status.done) { p ->
        val out = LongArray(2)
        val bytes = Native.decodeBytes(handle, kind.level, kind.cls, p * 200L * per, 200 * per, out)
        ((out[0] + per - 1) / per).toInt() to bytes.asList().chunked(per)
    }
    val scope = rememberCoroutineScope()
    LazyColumn(Modifier.fillMaxSize().testTag("bytes_list"), list) {
        items(((kind.count + per - 1) / per).toInt()) { n ->
            val bytes = pages[n]
            val first = n.toLong() * per
            var layout by remember { mutableStateOf<TextLayoutResult?>(null) }
            val mark = SpanStyle(background = Accent.copy(alpha = 0.35f))
            val line = buildAnnotatedString {
                withStyle(SpanStyle(color = Dim)) { append("%06x".format(first)) }
                append("  ")
                bytes?.forEachIndexed { i, b -> if (first + i == selected) withStyle(mark) { append("%02x".format(b)) } else append("%02x".format(b)); append(' ') }
                append(" ".repeat((per - (bytes?.size ?: 0)) * 3 + 1))
                bytes?.forEachIndexed { i, b ->
                    val c = (b.toInt() and 255).let { if (it in 32..126) it.toChar() else '·' }
                    if (first + i == selected) withStyle(mark) { append(c) } else append(c)
                }
            }
            Text(line, Modifier.fillMaxWidth().heightIn(min = 28.dp).pointerInput(handle, kind.level, kind.cls, per, n) {
                detectTapGestures { at ->
                    val pos = layout?.getOffsetForPosition(at) ?: return@detectTapGestures
                    val ascii = 8 + per * 3 + 1
                    val i = if (pos >= ascii) pos - ascii else (pos - 8) / 3
                    val byte = first + i.coerceIn(0, per - 1)
                    scope.launch {
                        val out = LongArray(2)
                        withContext(Dispatchers.IO) { Native.decodeBytes(handle, kind.level, kind.cls, byte, 1, out) }
                        if (byte < out[0]) { selected = byte; view.goTo(out[1]) }
                    }
                }
            }.padding(vertical = 4.dp), style = style, maxLines = 1, softWrap = false, onTextLayout = { layout = it })
        }
    }
}
