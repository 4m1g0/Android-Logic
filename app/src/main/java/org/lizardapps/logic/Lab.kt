package org.lizardapps.logic

import android.app.Application
import android.content.Intent
import android.net.Uri
import android.provider.OpenableColumns
import android.util.Log
import androidx.annotation.StringRes
import kotlinx.coroutines.CoroutineExceptionHandler
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.CoroutineStart
import kotlinx.coroutines.DelicateCoroutinesApi
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.asCoroutineDispatcher
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.launch
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.util.UUID
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean
import java.util.zip.ZipInputStream

/** Something to tell the user: a text of the application or, if [text] is not null, one of the native code. */
data class Notice(@param:StringRes val res: Int, val text: String? = null)

/** Names of the channels of the demo signals (weblogic/demo.py). */
private val DEMO_NAMES = listOf("TX", "SCL", "SDA", "CS", "CLK", "MOSI", "MISO", "PWM")

/** To describe a protocol trigger whatever the sample rate is: whether it is enough is only checked when capturing. */
private const val ANY_RATE = 1_000_000_000_000L

/**
 * Owner of the tabs, their captures and their decoders. It lives in the process, not in the activity, so a capture goes on with the screen off.
 * Every function can be called from the main thread and returns at once; what changes is seen in [state], and the errors in [notices].
 * The calls are applied in the order in which they are made, and "the current tab" is the one of that moment.
 */
object Lab {
    private val _state = MutableStateFlow(LabState())
    val state = _state.asStateFlow()
    val notices = MutableSharedFlow<Notice>(extraBufferCapacity = 16)
    @Volatile var catalogue: Map<String, DecoderInfo> = emptyMap()
        private set

    /** What a tab has and the screens do not see. job: the capture that is running, or the file that is being opened. */
    private class Extra(val created: Long = System.currentTimeMillis()) {
        var job: Job? = null
        var stopped = false
        var inDevice = AtomicBoolean()
    }

    /** Everything that changes does it here. */
    private val control = Executors.newSingleThreadExecutor { Thread(it, "lab-control") }.asCoroutineDispatcher()
    private val scope = CoroutineScope(SupervisorJob() + control + CoroutineExceptionHandler { _, e ->
        Log.e("logic", "lab", e)
        tell(R.string.app_error, e.message)
    })
    private lateinit var app: Application
    private val extras = HashMap<String, Extra>()
    private var described: Map<String, JSONObject> = emptyMap()      // the catalogue as it came, for the CSV of the tables
    private var poller: Job? = null

    private val root get() = File(app.filesDir, "tabs")
    private fun folder(id: String) = File(root, id)

    fun init(application: Application) {
        app = application
        act {
            restore()
            scope.launch(Dispatchers.IO) { startPython() }
        }
    }

    private fun act(block: () -> Unit) {
        scope.launch { block() }
    }

    /** A text with arguments. It goes as the text of a notice whose own string has none, so that the screen shows it as it is. */
    private fun sentence(@StringRes res: Int, vararg args: Any) = Notice(R.string.app_error, Language.wrap(app).getString(res, *args))
    private fun say(@StringRes res: Int, vararg args: Any) = sentence(res, *args).let { tell(it.res, it.text) }

    // ---- state
    private fun tab(id: String) = _state.value.tabs.firstOrNull { it.id == id }
    private fun update(id: String, change: (Tab) -> Tab) {
        _state.value = _state.value.let { s -> s.copy(tabs = s.tabs.map { if (it.id == id) change(it) else it }) }
    }
    private fun current(change: (Tab) -> Unit) = act { _state.value.tab?.let(change) }

    // ---- tabs
    fun newTab() = act { addTab() }

    private fun addTab(): String {
        val id = UUID.randomUUID().toString().take(8)
        val s = _state.value
        val setup = s.tabs.lastOrNull()?.setup?.copy(loop = false) ?: Setup()
        val tab = withWaits(Tab(id, Language.wrap(app).getString(R.string.app_tab_name, s.tabs.size + 1), setup = setup))
        folder(id).mkdirs()
        extras[id] = Extra()
        _state.value = s.copy(tabs = s.tabs + tab)
        store(id)
        choose(id)
        return id
    }

    fun closeTab(id: String) = act { close(id) }

    private fun close(id: String) {
        val tab = tab(id) ?: return
        val extra = extras.remove(id)
        extra?.stopped = true
        if (tab.running) tab.cap?.let { Native.captureStop(it.handle) }
        if (extra?.inDevice?.get() == false) extra.job?.cancel()
        val s = _state.value
        val rest = s.tabs.filter { it.id != id }
        _state.value = s.copy(tabs = rest, current = if (s.current != id) s.current else rest.lastOrNull()?.id ?: "")
        // without its file the tab does not come back, even if the process dies before the folder is gone
        File(folder(id), "session.json").delete()
        tab.decoders.forEach { freeRun(it.handle) }
        scope.launch {
            extra?.job?.join()
            release(tab.cap?.handle ?: 0, folder(id))
        }
        if (rest.isEmpty()) addTab() else choose(_state.value.current)
    }

    fun select(id: String) = act { if (tab(id) != null) choose(id) }

    private fun choose(id: String) {
        _state.value = _state.value.copy(current = id)
        runCatching { File(root, "current").writeText(id) }.onFailure { Log.w("logic", "current tab not stored", it) }
    }

    fun rename(id: String, name: String) = act {
        val text = name.trim().take(80)
        if (text.isEmpty()) return@act
        update(id) { it.copy(name = text) }
        store(id)
    }

    // ---- of the current tab
    fun setSetup(change: (Setup) -> Setup) = current { tab ->
        var s = change(tab.setup)
        s = s.copy(limit = s.limit.coerceAtLeast(0), pre = s.pre.coerceIn(0.0, 1.0))
        val rates = if (s.device == Device.DEMO) DEMO_RATES else FX2_RATES
        if (s.rate !in rates) s = s.copy(rate = rates.minBy { kotlin.math.abs(it - s.rate) })
        var channels = tab.channels
        if (s.device == Device.DEMO && tab.cap == null && channels.all { it.name == "D${it.index}" }) {
            channels = channels.map { it.copy(name = DEMO_NAMES.getOrElse(it.index) { _ -> it.name }) }
        }
        update(tab.id) { withWaits(it.copy(setup = s, channels = channels)) }
        store(tab.id)
    }

    fun setChannel(index: Int, change: (Channel) -> Channel) = current { tab ->
        val old = tab.channels.getOrNull(index) ?: return@current
        var c = change(old)
        c = c.copy(index = old.index, name = c.name.trim().take(40).ifEmpty { "D${old.index}" })
        val setup = if (c.trigger != old.trigger) tab.setup.copy(trigger = null) else tab.setup     // one or the other
        update(tab.id) { t -> withWaits(t.copy(channels = t.channels.map { if (it.index == old.index) c else it }, setup = setup)) }
        store(tab.id)
    }

    /** Moves the row of a channel one place up (-1) or down (1). */
    fun moveChannel(index: Int, by: Int) = current { tab ->
        val order = rowOrder(tab).toMutableList()
        val from = order.indexOf("c$index")
        val to = from + by
        if (from < 0 || to !in order.indices) return@current
        order.add(to, order.removeAt(from))
        update(tab.id) { it.copy(order = order) }
        store(tab.id)
    }

    fun setMarkers(markers: List<Marker>) = current { tab ->
        update(tab.id) { it.copy(markers = markers) }
        store(tab.id)
    }

    private fun names(tab: Tab) = JSONArray(tab.channels.map { it.name }).toString()
    private fun channelTrigger(tab: Tab) = JSONObject().apply { tab.channels.filter { it.on && it.trigger.isNotEmpty() }.forEach { put("${it.index}", it.trigger) } }
    private fun checked(trigger: JSONObject, tab: Tab, rate: Long) = json(Native.checkTrigger(trigger.toString(), names(tab), rate))

    private fun withWaits(tab: Tab): Tab {
        val trigger = tab.setup.trigger
        if (trigger != null) return tab.copy(waits = checked(trigger, tab, ANY_RATE).optString("text"))
        val words = Language.wrap(app)
        return tab.copy(waits = tab.channels.filter { it.on && it.trigger.isNotEmpty() }.joinToString(" + ") { it.name + ": " + words.getString(edgeName(it.trigger)) })
    }

    // ---- capture
    fun run() = current { tab ->
        if (tab.running || tab.busy) tell(R.string.app_busy) else start(tab.id)
    }

    /** Starts a capture, also when it repeats; the tab does not stop being `running` between one and the next. */
    private fun start(id: String) {
        if (!capture(id)) update(id) { it.copy(running = false) }
    }

    @OptIn(DelicateCoroutinesApi::class)
    private fun capture(id: String): Boolean {
        var tab = tab(id) ?: return false
        val extra = extras[id] ?: return false
        val setup = tab.setup
        val demo = setup.device == Device.DEMO
        if (!demo) {
            val s = _state.value
            if (s.connected == null) {
                if (s.unsupported != null) say(R.string.app_unsupported, s.unsupported) else tell(R.string.app_not_connected)
                return false
            }
            val other = s.tabs.firstOrNull { it.id != id && it.running && it.setup.device == Device.FX2 }
            if (other != null) {
                say(R.string.app_in_use, other.name)
                return false
            }
        }
        if (setup.rate !in (if (demo) DEMO_RATES else FX2_RATES)) {
            tell(R.string.app_bad_rate)
            return false
        }
        val before = tab.decoders
        if (tab.channels.size != 8) tab = tab.copy(channels = List(8) { Channel(it) }, decoders = emptyList())     // it had a file with another number
        var trigger: JSONObject? = channelTrigger(tab).takeIf { it.length() > 0 }
        setup.trigger?.let {
            val r = checked(it, tab, setup.rate)                     // the channels may be others now
            val error = r.optString("error")
            if (error.isNotEmpty()) {
                if (r.optBoolean("rate")) tell(R.string.app_error, error) else say(R.string.app_trigger_error, error)
                return false
            }
            trigger = r.getJSONObject("trigger")
        }
        val dir = File(folder(id), "cap-" + UUID.randomUUID().toString().take(8))
        val handle = Native.captureCreate(dir.path)
        if (handle == 0L) {
            tell(R.string.app_no_folder)
            return false
        }
        val old = tab.cap
        before.forEach { freeRun(it.handle) }
        val decoders = tab.decoders.map { decoder(handle, it.setup) }
        update(id) { withWaits(tab.copy(cap = CapInfo(handle, dir.name, rate = setup.rate), decoders = decoders, running = true, saved = false)) }
        if (old != null) release(old.handle, File(folder(id), old.folder))
        store(id)
        wake()

        val spec = JSONObject().put("rate", setup.rate).put("limit", setup.limit).put("pre", setup.pre).put("trigger", trigger ?: JSONObject.NULL).toString()
        val inDevice = AtomicBoolean()
        extra.stopped = false
        extra.inDevice = inDevice
        // atomic: a capture that is stopped before it starts still has to end here
        extra.job = scope.launch(Dispatchers.IO, CoroutineStart.ATOMIC) {
            var problem: Notice? = null
            try {
                if (demo) {
                    inDevice.set(true)
                    Native.runDemo(handle, spec)
                } else Analyzer.withDevice {
                    inDevice.set(true)
                    Native.runFx2(handle, it, spec)
                }
            } catch (e: Problem) {
                problem = e.notice
            } finally {
                act { finished(id, handle, problem) }
            }
        }
        // the app is on the screen, or the service is running already: a capture that repeats in the background
        runCatching { app.startService(Intent(app, CaptureService::class.java)) }.onFailure { Log.w("logic", "no service", it) }
        return true
    }

    private fun finished(id: String, handle: Long, problem: Notice?) {
        val tab = tab(id) ?: return
        val cap = tab.cap?.takeIf { it.handle == handle } ?: return
        val info = read(cap)
        if (info.state != CapState.DONE && info.state != CapState.FAILED) {     // it never got to start: there is nothing to keep
            tab.decoders.forEach { freeRun(it.handle) }
            update(id) { t -> t.copy(cap = null, running = false, decoders = t.decoders.map { DecoderRun(it.setup) }) }
            release(handle, File(folder(id), cap.folder))
            problem?.let { tell(it.res, it.text) }
            store(id)
            return
        }
        val again = tab.setup.loop && extras[id]?.stopped == false && info.state == CapState.DONE
        update(id) { it.copy(cap = info, running = again) }
        store(id)
        if (again) start(id)
        wake()
    }

    fun stop() = current { stop(it) }
    internal fun stopAll() = act { _state.value.tabs.forEach { stop(it) } }

    private fun stop(tab: Tab) {
        val extra = extras[tab.id] ?: return
        if (!tab.running) return
        extra.stopped = true
        tab.cap?.let { Native.captureStop(it.handle) }
        if (!extra.inDevice.get()) extra.job?.cancel()               // still waiting for the permission
    }

    private fun read(cap: CapInfo): CapInfo {
        val out = LongArray(6)
        Native.status(cap.handle, out)
        val state = CapState.entries[out[1].toInt()]
        val message = if (state == CapState.FAILED) String(Native.message(cap.handle)) else ""
        // no rate while waiting for the trigger: the one that was asked for stays
        return cap.copy(count = out[0], state = state, trigger = out[2], unit = out[3].toInt(), rate = out[4].takeIf { it > 0 } ?: cap.rate, seen = out[5], message = message)
    }

    /** A screen may still be drawing with the handle that has just been replaced. */
    private fun release(handle: Long, folder: File) {
        scope.launch {
            delay(2000)
            launch(Dispatchers.IO) {
                if (handle != 0L) Native.captureFree(handle)
                folder.deleteRecursively()
            }
        }
    }

    private fun freeRun(handle: Long) {
        if (handle == 0L) return
        scope.launch {
            delay(2000)
            launch(Dispatchers.IO) { Native.decodeFree(handle) }     // it waits for the thread of the decoder
        }
    }

    /** About 15 times a second, only while something is capturing or decoding. */
    private fun wake() {
        if (poller?.isActive == true) return
        poller = scope.launch {
            while (poll()) delay(66)
        }
    }

    private fun poll(): Boolean {
        var more = false
        for (tab in _state.value.tabs) {
            val cap = tab.cap?.let { if (tab.running) read(it) else it }
            val decoders = tab.decoders.map { if (it.handle == 0L || it.status.done) it else it.copy(status = decodeStatus(it.handle)) }
            if (cap != tab.cap || decoders != tab.decoders) update(tab.id) { it.copy(cap = cap, decoders = decoders) }
            more = more || tab.running || decoders.any { it.handle != 0L && !it.status.done }
        }
        return more
    }

    // ---- decoders
    private fun decodeStatus(run: Long): DecodeStatus {
        val j = json(Native.decodeStatus(run))
        val counts = j.optJSONObject("counts") ?: JSONObject()
        val binary = j.optJSONObject("binary") ?: JSONObject()
        val meta = j.optJSONArray("meta") ?: JSONArray()
        return DecodeStatus(
            j.optLong("pos"), j.optBoolean("done"), j.optString("error"), j.optLong("version"),
            counts.keys().asSequence().associateWith { counts.getInt(it) },
            binary.keys().asSequence().associateWith { binary.getLong(it) },
            (0 until meta.length()).map { meta.getJSONArray(it).let { m -> Triple(m.getInt(0), m.getString(1), m.get(2).toString()) } },
        )
    }

    /** A run on the capture, or one that waits (handle 0) for it or for Python. */
    private fun decoder(cap: Long, setup: DecoderSetup): DecoderRun {
        if (cap == 0L || _state.value.python != PythonState.READY) return DecoderRun(setup)
        return DecoderRun(setup, Native.decodeStart(cap, stackJson(setup.stack).toString()))
    }

    /** session.check(): the stack with only what is valid. */
    private fun check(d: DecoderSetup, channels: Int): DecoderSetup {
        fun problem(@StringRes res: Int, vararg args: Any): Nothing = throw Problem(sentence(res, *args))
        var below: DecoderInfo? = null
        val stack = d.stack.map { layer ->
            val info = catalogue[layer.id] ?: problem(R.string.app_unknown_decoder, layer.id)
            val under = below
            if (under != null && info.inputs.none { it in under.outputs }) problem(R.string.app_cannot_stack, info.name, under.name)
            if (under == null && "logic" !in info.inputs) problem(R.string.app_needs_below, info.name, info.inputs.joinToString(", "))
            below = info
            val pins = info.channels.map { it.id }.toSet()
            Layer(info.id, layer.options.filterKeys { key -> info.options.any { it.id == key } },
                layer.channels.filter { (pin, ch) -> pin in pins && ch in 0 until channels },
                layer.initial.filter { (pin, v) -> pin in pins && v in 0..1 })
        }
        if (stack.isEmpty()) problem(R.string.app_empty_decoder)
        return DecoderSetup(d.id.ifEmpty { UUID.randomUUID().toString().take(6) }, stack, d.hidden)
    }

    private fun checkedOrNull(d: DecoderSetup, channels: Int) = try { check(d, channels) } catch (_: Problem) { null }

    /** Adds it, or replaces the one with the same id. */
    fun putDecoder(d: DecoderSetup) = current { tab ->
        val checked = try {
            check(d, tab.channels.size)
        } catch (e: Problem) {
            return@current tell(e.notice.res, e.notice.text)
        }
        val old = tab.decoders.firstOrNull { it.setup.id == checked.id }
        val run = if (old != null && old.setup.stack == checked.stack) old.copy(setup = checked) else {
            old?.let { freeRun(it.handle) }
            decoder(tab.cap?.handle ?: 0, checked)
        }
        update(tab.id) { t -> t.copy(decoders = if (old == null) t.decoders + run else t.decoders.map { if (it.setup.id == checked.id) run else it }) }
        store(tab.id)
        wake()
    }

    fun removeDecoder(id: String) = current { tab ->
        tab.decoders.filter { it.setup.id == id }.forEach { freeRun(it.handle) }
        update(tab.id) { t -> t.copy(decoders = t.decoders.filter { it.setup.id != id }) }
        store(tab.id)
    }

    /** Hides or shows a row ("level.row") without decoding again. */
    fun toggleRow(decoder: String, row: String) = current { tab ->
        update(tab.id) { t ->
            t.copy(decoders = t.decoders.map { run ->
                if (run.setup.id != decoder) run
                else run.copy(setup = run.setup.copy(hidden = if (row in run.setup.hidden) run.setup.hidden - row else run.setup.hidden + row))
            })
        }
        store(tab.id)
    }

    // ---- Python
    private fun startPython() {
        try {
            val home = unpack()
            val own = File(app.getExternalFilesDir(null), "decoders").apply { mkdirs() }
            val error = Native.pythonStart(home.path, File(home, "code").path, "${own.path}:${File(home, "decoders").path}")
            check(error.isEmpty()) { error }
            val c = json(Native.catalogue())
            val list = c.getJSONArray("decoders")
            val all = (0 until list.length()).map { list.getJSONObject(it) }
            val infos = all.map(::decoderInfo).associateBy { it.id }
            c.optJSONObject("broken")?.takeIf { it.length() > 0 }?.let { Log.w("logic", "decoders that do not load: $it") }
            act {
                described = all.associateBy { it.getString("id") }
                catalogue = infos
                _state.value = _state.value.copy(python = PythonState.READY)
                // what was waiting for the catalogue
                for (tab in _state.value.tabs) {
                    val runs = tab.decoders.mapNotNull { run -> checkedOrNull(run.setup, tab.channels.size)?.let { decoder(tab.cap?.handle ?: 0, it) } }
                    update(tab.id) { it.copy(decoders = runs) }
                    store(tab.id)
                }
                wake()
            }
        } catch (e: Exception) {                                     // captures work all the same
            Log.e("logic", "python", e)
            act {
                _state.value = _state.value.copy(python = PythonState.FAILED)
                tell(R.string.app_python)
            }
        }
    }

    /** The library of Python and the decoders, out of the APK when they change. */
    private fun unpack(): File {
        val home = File(app.filesDir, "python")
        val version = app.assets.open("python/version.txt").use { it.readBytes() }
        val installed = File(home, "version.txt")
        if (installed.exists() && installed.readBytes().contentEquals(version)) return home
        val tmp = File(app.filesDir, "python.tmp")
        tmp.deleteRecursively()
        tmp.mkdirs()
        val inside = tmp.canonicalPath + File.separator
        ZipInputStream(app.assets.open("python/python.zip").buffered()).use { zip ->
            while (true) {
                val e = zip.nextEntry ?: break
                val f = File(tmp, e.name)
                if (!f.canonicalPath.startsWith(inside)) throw SecurityException("entry outside of the folder: ${e.name}")
                if (e.isDirectory) f.mkdirs() else {
                    f.parentFile?.mkdirs()
                    f.outputStream().use { zip.copyTo(it) }
                }
            }
        }
        File(tmp, "version.txt").writeBytes(version)
        home.deleteRecursively()
        check(tmp.renameTo(home)) { "cannot rename $tmp" }
        return home
    }

    // ---- files
    /** In a new tab, or in the current one if it is empty. rate and channels: only for CSV and raw. */
    fun open(uri: Uri, rate: Long? = null, channels: Int? = null) = act {
        val before = _state.value.tab
        val fresh = before == null || before.cap != null || before.running || before.busy
        val id = if (fresh) addTab() else before.id
        val extra = extras.getValue(id)
        update(id) { it.copy(busy = true) }
        extra.job = scope.launch(Dispatchers.IO) {
            val dir = File(folder(id), "cap-" + UUID.randomUUID().toString().take(8))
            var copy: File? = null
            var handle = 0L
            var name = ""
            var result: JSONObject
            try {
                name = displayName(uri)
                val tmp = File.createTempFile("open-", null, app.cacheDir).also { copy = it }
                app.contentResolver.openInputStream(uri)!!.use { input -> tmp.outputStream().use { input.copyTo(it) } }
                handle = Native.captureCreate(dir.path)
                check(handle != 0L)
                val options = JSONObject()
                rate?.let { options.put("rate", it) }
                channels?.let { options.put("channels", it) }
                result = json(Native.loadFile(handle, tmp.path, name, options.toString()))
            } catch (e: Exception) {
                Log.w("logic", "open", e)
                result = JSONObject().put("error", "")
            } finally {
                copy?.delete()
            }
            act { opened(id, before?.id.takeIf { fresh }, handle, dir, name, result) }
        }
    }

    private fun displayName(uri: Uri): String {
        val asked = if (uri.scheme != "content") null else app.contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use {
            if (it.moveToFirst()) it.getString(0) else null
        }
        return (asked ?: uri.lastPathSegment ?: "capture.sr").substringAfterLast('/')
    }

    /** previous: the tab to go back to if the one that was made for the file has to go. */
    private fun opened(id: String, previous: String?, handle: Long, dir: File, name: String, result: JSONObject) {
        val tab = tab(id)
        val error = if (result.has("error")) result.getString("error") else null
        if (tab == null || error != null) {
            release(handle, dir)
            if (tab == null) return
            tell(R.string.app_open_failed, error?.ifEmpty { null })
            update(id) { it.copy(busy = false) }
            if (previous != null) {
                close(id)
                if (tab(previous) != null) choose(previous)
            }
            return
        }
        val names = result.getJSONArray("names")
        val used = result.optJSONArray("used")?.let { a -> (0 until a.length()).map { a.getInt(it) }.toSet() }
        val setup = result.optJSONObject("setup")
        var channels = List(names.length()) { Channel(it, names.getString(it), on = used == null || it in used) }
        setup?.optJSONArray("channels")?.let { saved ->
            channels = channels.mapIndexed { i, c ->
                val d = saved.optJSONObject(i) ?: return@mapIndexed c
                c.copy(name = d.optString("name", c.name), color = color(d.optString("color"), c.color), on = d.optBoolean("on", true))
            }
        }
        var decoders = list(setup?.optJSONArray("decoders"), ::decoderSetup)
        if (_state.value.python == PythonState.READY) decoders = decoders.mapNotNull { checkedOrNull(it, channels.size) }
        tab.decoders.forEach { freeRun(it.handle) }
        val cap = read(CapInfo(handle, dir.name))
        val runs = decoders.map { decoder(handle, it) }
        update(id) {
            withWaits(it.copy(name = name.substringBeforeLast('.'), channels = channels, decoders = runs, cap = cap, busy = false, saved = true,
                markers = markers(setup?.optJSONObject("ui")), order = order(setup?.optJSONObject("ui"))))
        }
        store(id)
        wake()
    }

    /** format: sr, vcd, csv or raw; [a, b): samples, null = everything */
    fun save(uri: Uri, format: String, a: Long? = null, b: Long? = null, every: Boolean = false) = current { tab ->
        val cap = tab.cap ?: return@current tell(R.string.app_nothing)
        if (tab.running) return@current tell(R.string.app_stop_first)
        val on = tab.channels.filter { it.on }
        if (on.isEmpty()) return@current tell(R.string.app_all_hidden)
        val part = a != null || b != null
        val setup = JSONObject().put("channels", channelsJson(tab.channels)).put("decoders", decodersJson(tab.decoders))
            .put("ui", if (part) JSONObject() else uiJson(tab))
        val spec = JSONObject().put("format", format).put("channels", JSONArray(on.map { JSONArray().put(it.index).put(it.name) }))
            .put("a", a ?: 0).put("b", b ?: cap.count).put("setup", setup).put("every", every).toString()
        write(uri, {
            val error = Native.saveFile(cap.handle, it.path, spec)
            if (error.isNotEmpty()) throw Problem(Notice(R.string.app_save_failed, error))
        }) {
            if (format == "sr" && !part && tab(tab.id)?.cap?.handle == cap.handle) {
                update(tab.id) { it.copy(saved = true) }
                store(tab.id)
            }
        }
    }

    /**
     * Makes the file apart and puts it where the user said at the end, so that a failure leaves no half file there. A file of our own
     * appears complete, with its name: whoever waits for it may look at any moment.
     */
    private fun write(uri: Uri, make: (File) -> Unit, done: () -> Unit = {}) {
        scope.launch(Dispatchers.IO) {
            var tmp: File? = null
            try {
                val own = if (uri.scheme == "file") File(uri.path!!) else null
                val f = File.createTempFile("save-", null, own?.parentFile ?: app.cacheDir).also { tmp = it }
                make(f)
                if (own != null) check(f.renameTo(own))
                else app.contentResolver.openOutputStream(uri, "wt")!!.use { out -> f.inputStream().use { it.copyTo(out) } }
                act(done)
            } catch (e: Problem) {
                tell(e.notice.res, e.notice.text)
            } catch (e: Exception) {
                Log.w("logic", "save", e)
                tell(R.string.app_save_failed)
            } finally {
                tmp?.delete()
            }
        }
    }

    /** The decoded table as CSV. query: as in [Native.decodeTable] */
    fun saveTable(uri: Uri, decoder: String, query: JSONObject) = current { tab ->
        val run = tab.decoders.firstOrNull { it.setup.id == decoder && it.handle != 0L } ?: return@current tell(R.string.app_no_decoder)
        if (!decodeStatus(run.handle).done) return@current tell(R.string.app_still_decoding)
        val info = JSONArray(run.setup.stack.map { described[it.id] }).toString()
        val rate = (tab.cap?.rate?.takeIf { it > 0 } ?: 1).toDouble()
        val q = query.toString()
        write(uri, { if (!Native.decodeCsv(run.handle, it.path, q, info, rate)) throw Problem(Notice(R.string.app_save_failed)) })
    }

    fun saveBytes(uri: Uri, decoder: String, level: Int, cls: Int) = current { tab ->
        val run = tab.decoders.firstOrNull { it.setup.id == decoder && it.handle != 0L } ?: return@current tell(R.string.app_no_decoder)
        write(uri, { f ->
            f.outputStream().use { out ->
                val info = LongArray(2)
                var offset = 0L
                while (true) {
                    val piece = Native.decodeBytes(run.handle, level, cls, offset, 65536, info)
                    if (piece.isEmpty()) break
                    out.write(piece)
                    offset += piece.size
                }
            }
        })
    }

    // ---- called by [Analyzer] and [CaptureService]
    fun setConnected(name: String?, unsupported: String?) = act { _state.value = _state.value.copy(connected = name, unsupported = unsupported) }
    fun tell(@StringRes res: Int, text: String? = null) { notices.tryEmit(Notice(res, text)) }

    // ---- persistence
    private fun store(id: String) {
        val tab = tab(id) ?: return
        val s = tab.setup
        val setup = JSONObject().put("device", s.device.name.lowercase()).put("rate", s.rate).put("limit", s.limit).put("pre", s.pre).put("loop", s.loop)
            .put("trigger", s.trigger ?: JSONObject.NULL)
        val j = JSONObject().put("name", tab.name).put("created", extras[id]?.created ?: 0).put("channels", channelsJson(tab.channels)).put("setup", setup)
            .put("decoders", decodersJson(tab.decoders)).put("ui", uiJson(tab)).put("saved", tab.saved).put("cap", tab.cap?.folder ?: JSONObject.NULL)
        try {
            val tmp = File(folder(id), "session.tmp")
            tmp.writeText(j.toString())
            check(tmp.renameTo(File(folder(id), "session.json")))
        } catch (e: Exception) {
            Log.w("logic", "tab not stored", e)
        }
    }

    private fun restore() {
        app.cacheDir.listFiles()?.filter { it.name.startsWith("open-") || it.name.startsWith("save-") }?.forEach { it.delete() }
        val found = root.listFiles().orEmpty().filter { it.isDirectory }.mapNotNull { dir ->
            val file = File(dir, "session.json")
            if (!file.exists()) {                                    // a tab that was closed
                dir.deleteRecursively()
                return@mapNotNull null
            }
            runCatching { dir to JSONObject(file.readText()) }.onFailure { Log.w("logic", "tab ${dir.name} could not be restored", it) }.getOrNull()
        }.sortedBy { it.second.optLong("created") }
        for ((dir, j) in found) {
            runCatching { restore(dir, j) }.onFailure { Log.w("logic", "tab ${dir.name} could not be restored", it) }
        }
        if (_state.value.tabs.isEmpty()) {
            addTab()
        } else {
            val last = runCatching { File(root, "current").readText() }.getOrNull()
            choose(last?.takeIf { tab(it) != null } ?: _state.value.tabs.first().id)
        }
    }

    private fun restore(dir: File, j: JSONObject) {
        val s = j.getJSONObject("setup")
        val setup = Setup(if (s.optString("device") == "demo") Device.DEMO else Device.FX2, s.getLong("rate"), s.getLong("limit"), s.getDouble("pre"),
            s.optBoolean("loop"), s.optJSONObject("trigger"))
        val c = j.getJSONArray("channels")
        val channels = List(c.length()) { i ->
            val d = c.getJSONObject(i)
            Channel(d.getInt("i"), d.getString("name"), color(d.getString("color"), WIRE_COLORS[i % 8]), d.getBoolean("on"), d.optString("trig"))
        }
        var cap: CapInfo? = null
        val name = if (j.isNull("cap")) "" else j.optString("cap")
        if (name.isNotEmpty()) {
            val handle = Native.captureOpen(File(dir, name).path)
            if (handle != 0L) {
                val info = read(CapInfo(handle, name))               // also makes the pyramid, here and not on the screen
                if (info.count > 0 && (info.state == CapState.DONE || info.state == CapState.FAILED)) cap = info else Native.captureFree(handle)
            }
        }
        // captures that were replaced or did not finish
        dir.listFiles()?.filter { it.name.startsWith("cap-") && it.name != cap?.folder }?.forEach { it.deleteRecursively() }
        val decoders = list(j.optJSONArray("decoders"), ::decoderSetup).map { DecoderRun(it) }
        val tab = Tab(dir.name, j.getString("name"), channels, setup, decoders, cap, saved = j.optBoolean("saved", true), markers = markers(j.optJSONObject("ui")), order = order(j.optJSONObject("ui")))
        extras[dir.name] = Extra(j.optLong("created"))
        _state.value = _state.value.let { it.copy(tabs = it.tabs + withWaits(tab)) }
    }
}

// ---- JSON, with the keys of web-logic so that its files go both ways

private fun json(bytes: ByteArray) = JSONObject(String(bytes))

private fun <T> list(a: JSONArray?, of: (JSONObject) -> T): List<T> =
    if (a == null) emptyList() else (0 until a.length()).mapNotNull { i -> a.optJSONObject(i)?.let { runCatching { of(it) }.getOrNull() } }

private fun color(text: String, other: Long) =
    if (text.length == 7 && text[0] == '#') text.substring(1).toLongOrNull(16)?.let { 0xFF000000 or it } ?: other else other

private fun channelsJson(channels: List<Channel>) = JSONArray(channels.map {
    JSONObject().put("i", it.index).put("name", it.name).put("color", "#%06x".format(it.color and 0xFFFFFF)).put("on", it.on).put("trig", it.trigger)
})

private fun uiJson(tab: Tab) = JSONObject().put("markers", JSONArray(tab.markers.map { JSONObject().put("s", it.sample).put("name", it.name) }))
    .put("order", JSONArray(tab.order))
private fun order(ui: JSONObject?) = ui?.optJSONArray("order")?.let { a -> List(a.length()) { a.optString(it) } }.orEmpty()
private fun markers(ui: JSONObject?) = list(ui?.optJSONArray("markers")) { Marker(it.getLong("s"), it.optString("name")) }

private fun stackJson(stack: List<Layer>) = JSONArray(stack.map {
    JSONObject().put("id", it.id).put("options", JSONObject(it.options)).put("channels", JSONObject(it.channels)).put("initial", JSONObject(it.initial))
})

private fun decodersJson(runs: List<DecoderRun>) = JSONArray(runs.map {
    JSONObject().put("id", it.setup.id).put("stack", stackJson(it.setup.stack)).put("hidden", JSONArray(it.setup.hidden.toList()))
})

private fun decoderSetup(j: JSONObject): DecoderSetup {
    val hidden = j.optJSONArray("hidden")
    return DecoderSetup(j.optString("id"), list(j.getJSONArray("stack")) { layer ->
        fun <T> map(key: String, value: (JSONObject, String) -> T): Map<String, T> {
            val o = layer.optJSONObject(key) ?: return emptyMap()
            return o.keys().asSequence().filter { !o.isNull(it) }.associateWith { value(o, it) }
        }
        Layer(layer.getString("id"), map("options") { o, k -> o.get(k) }, map("channels") { o, k -> o.getInt(k) }, map("initial") { o, k -> o.getInt(k) })
    }, if (hidden == null) emptySet() else (0 until hidden.length()).map { hidden.getString(it) }.toSet())
}

private fun decoderInfo(j: JSONObject): DecoderInfo {
    fun strings(a: JSONArray) = (0 until a.length()).map { a.getString(it) }
    fun names(key: String) = list(j.getJSONArray(key)) { it.getString("name") }
    return DecoderInfo(
        j.getString("id"), j.getString("name"), j.getString("longname"), j.getString("desc"),
        strings(j.getJSONArray("tags")), strings(j.getJSONArray("inputs")), strings(j.getJSONArray("outputs")),
        list(j.getJSONArray("channels")) { PinInfo(it.getString("id"), it.getString("name"), it.getString("desc"), it.getBoolean("required")) },
        list(j.getJSONArray("options")) { o ->
            val values = o.getJSONArray("values")
            OptionInfo(o.getString("id"), o.getString("desc"), o.get("default"), (0 until values.length()).map { values.get(it) })
        },
        names("annotations"),
        list(j.getJSONArray("rows")) { r ->
            val classes = r.getJSONArray("classes")
            RowInfo(r.getString("id"), r.getString("name"), (0 until classes.length()).map { classes.getInt(it) })
        },
        names("binary"),
    )
}
