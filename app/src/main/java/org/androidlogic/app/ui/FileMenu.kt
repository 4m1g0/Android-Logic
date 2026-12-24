package org.androidlogic.app.ui

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.provider.OpenableColumns
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts.CreateDocument
import androidx.activity.result.contract.ActivityResultContracts.OpenDocument
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.material3.Checkbox
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.FilterChip
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import androidx.core.content.FileProvider
import java.io.File
import java.util.zip.ZipFile
import kotlin.math.roundToLong
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.androidlogic.app.Lab
import org.androidlogic.app.R
import org.androidlogic.app.Tab
import org.androidlogic.app.Viewport

private fun displayName(c: Context, uri: Uri): String = runCatching {
    c.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { if (it.moveToFirst()) it.getString(0) else null }
}.getOrNull() ?: uri.lastPathSegment.orEmpty()

private fun fileName(name: String, ext: String) = name.replace(Regex("[\\\\/:*?\"<>|\\p{Cntrl}]"), "_").trim().ifEmpty { "capture" } + ".$ext"

/** "500k", "24M", "1 MHz" → samples per second, or null. */
private fun parseRate(text: String): Long? {
    val m = Regex("([\\d.]+)\\s*([kmg])?\\s*(hz|s/s|sps)?").matchEntire(text.trim().lowercase().replace(',', '.')) ?: return null
    val v = m.groupValues[1].toDoubleOrNull() ?: return null
    return (v * when (m.groupValues[2]) { "k" -> 1e3; "m" -> 1e6; "g" -> 1e9; else -> 1.0 }).roundToLong().takeIf { it > 0 }
}

/** Lab.save does not say when it has finished; a session is complete once its zip directory, written last, can be read. */
private suspend fun share(context: Context, name: String, a: Long?, b: Long?) {
    val file = withContext(Dispatchers.IO) {
        val dir = File(context.cacheDir, "share")
        dir.deleteRecursively()
        dir.mkdirs()
        File(dir, fileName(name, "sr"))
    }
    Lab.save(Uri.fromFile(file), "sr", a, b)
    for (i in 0 until 600) {
        delay(200)
        if (!withContext(Dispatchers.IO) { runCatching { ZipFile(file).close() }.isSuccess }) continue
        val uri = FileProvider.getUriForFile(context, context.packageName + ".files", file)
        val send = Intent(Intent.ACTION_SEND).setType("application/octet-stream").putExtra(Intent.EXTRA_STREAM, uri).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
        send.clipData = android.content.ClipData.newRawUri(file.name, uri)
        context.startActivity(Intent.createChooser(send, file.name))
        return
    }
}

/** Open, save, export: the document pickers of Android and the options of each format. */
@Composable
fun FileMenu(tab: Tab, view: Viewport) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    var open by remember { mutableStateOf(false) }
    var part by rememberSaveable { mutableStateOf(false) }
    // what to save is remembered while the picker is on the screen
    var format by rememberSaveable { mutableStateOf("sr") }
    var every by rememberSaveable { mutableStateOf(false) }
    var from by rememberSaveable { mutableStateOf<Long?>(null) }
    var to by rememberSaveable { mutableStateOf<Long?>(null) }
    var asked by rememberSaveable { mutableStateOf<Uri?>(null) }
    var askedName by rememberSaveable { mutableStateOf("") }

    val opener = rememberLauncherForActivityResult(OpenDocument()) { uri ->
        if (uri != null) scope.launch {
            val name = withContext(Dispatchers.IO) { displayName(context, uri) }
            // only sigrok sessions and VCD say how they were sampled
            if (name.substringAfterLast('.').lowercase() in listOf("sr", "vcd")) Lab.open(uri) else {
                askedName = name
                asked = uri
            }
        }
    }
    val saver = rememberLauncherForActivityResult(CreateDocument("application/octet-stream")) { uri ->
        if (uri != null) Lab.save(uri, format, from, to, every)
    }

    val label = stringResource(R.string.main_files)
    Box {
        Tool("📁", Modifier.semantics { contentDescription = label }) { open = true }
        DropdownMenu(open, { open = false }) {
            val ready = (tab.cap?.count ?: 0) > 0 && !tab.running
            val a = view.cursorA
            val b = view.cursorB
            val cursors = a != null && b != null && a != b
            fun range() {
                val on = part && cursors
                from = if (on) minOf(a!!, b!!) else null
                to = if (on) maxOf(a!!, b!!) else null
            }
            DropdownMenuItem({ Text(stringResource(R.string.main_open)) }, {
                open = false
                opener.launch(arrayOf("*/*"))
            })
            if (cursors) DropdownMenuItem({ Text(stringResource(R.string.main_between_cursors)) }, { part = !part }, leadingIcon = { Checkbox(part, null) })
            val saves = listOf(
                Triple(R.string.main_save_sr, "sr", false), Triple(R.string.main_save_vcd, "vcd", false), Triple(R.string.main_save_csv, "csv", false),
                Triple(R.string.main_save_csv_all, "csv", true), Triple(R.string.main_save_raw, "raw", false),
            )
            for ((text, fmt, all) in saves) DropdownMenuItem({ Text(stringResource(text)) }, {
                open = false
                format = fmt
                every = all
                range()
                saver.launch(fileName(tab.name, if (fmt == "raw") "bin" else fmt))
            }, enabled = ready)
            DropdownMenuItem({ Text(stringResource(R.string.main_share)) }, {
                open = false
                range()
                scope.launch { share(context, tab.name, from, to) }
            }, enabled = ready)
        }
    }

    val uri = asked ?: return
    val csv = askedName.endsWith(".csv", ignoreCase = true)
    var rate by rememberSaveable(uri) { mutableStateOf(if (csv) "" else "1M") }
    var channels by rememberSaveable(uri) { mutableStateOf(8) }
    val hz = parseRate(rate)
    AlertDialog(
        onDismissRequest = { asked = null },
        confirmButton = {
            TextButton({
                asked = null
                Lab.open(uri, hz, if (csv) null else channels)
            }, enabled = hz != null || csv && rate.isBlank()) { Text(stringResource(R.string.main_open_button)) }
        },
        dismissButton = { TextButton({ asked = null }) { Text(stringResource(R.string.main_cancel)) } },
        title = { Text(stringResource(R.string.main_open_title, askedName)) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedTextField(rate, { rate = it }, singleLine = true, label = { Text(stringResource(R.string.main_rate_q)) },
                    supportingText = { if (csv) Text(stringResource(R.string.main_rate_csv)) })
                if (!csv) {                             // a CSV has its channels in its columns
                    Text(stringResource(R.string.main_channels))
                    Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        for (n in listOf(8, 16, 32)) FilterChip(channels == n, { channels = n }, { Text("$n") })
                    }
                }
            }
        },
    )
}
