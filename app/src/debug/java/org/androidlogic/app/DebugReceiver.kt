package org.androidlogic.app

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.util.Log
import org.json.JSONArray
import org.json.JSONObject
import kotlin.concurrent.thread

/**
 * Debug builds only: drives the analyzer from adb, and logs with the tag `logic-test`.
 * `adb shell am broadcast -n org.androidlogic.app/.DebugReceiver --es do demo|run|stop|rate|limit|trigger|decoder|detect|open|save|status --es v VALUE`
 * `trigger`: `0:r,3:1` (channels), the JSON of a protocol trigger, or nothing.
 * `decoder`: a stack from the bottom, `i2c,scl=1,sda=2/eeprom24xx` (pins and options of each level).
 * `open`, `save`: a name in the files folder of the application; the extension says the format.
 */
class DebugReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        val v = intent.getStringExtra("v").orEmpty()
        val file = { Uri.fromFile(context.filesDir.resolve(v)) }
        when (intent.getStringExtra("do")) {
            "demo" -> {
                Lab.setSetup { it.copy(device = Device.DEMO) }
                Lab.run()
            }
            "run" -> Lab.run()
            "stop" -> Lab.stop()
            "rate" -> Lab.setSetup { it.copy(rate = v.toLong()) }
            "limit" -> Lab.setSetup { it.copy(limit = v.toLong()) }
            "trigger" -> trigger(v)
            "decoder" -> decoder(v)
            "detect" -> detect()
            "open" -> Lab.open(file())
            "save" -> Lab.save(file(), v.substringAfterLast('.').takeIf { it in listOf("sr", "vcd", "csv") } ?: "raw")
        }
        status()
    }

    private fun trigger(v: String) {
        if (v.startsWith("{")) return Lab.setSetup { it.copy(trigger = JSONObject(v)) }
        val kinds = v.split(",").filter { ":" in it }.associate { it.substringBefore(':').toInt() to it.substringAfter(':') }
        Lab.setSetup { it.copy(trigger = null) }
        Lab.state.value.tab?.channels?.forEach { c -> Lab.setChannel(c.index) { it.copy(trigger = kinds[c.index].orEmpty()) } }
    }

    private fun decoder(v: String) {
        val stack = v.split("/").map { level ->
            val parts = level.split(",")
            val info = Lab.catalogue[parts[0]]
            val pins = HashMap<String, Int>()
            val options = HashMap<String, Any>()
            for (p in parts.drop(1)) {
                val key = p.substringBefore('=')
                val value = p.substringAfter('=')
                val option = info?.options?.firstOrNull { it.id == key }
                if (option == null) pins[key] = value.toInt()
                else options[key] = when (option.default) { is Int, is Long -> value.toLong(); is Double -> value.toDouble(); is Boolean -> value.toBoolean(); else -> value }
            }
            Layer(parts[0], options, pins)
        }
        Lab.putDecoder(DecoderSetup("test", stack))
    }

    private fun detect() {
        val tab = Lab.state.value.tab ?: return
        val cap = tab.cap ?: return
        thread {
            val found = Native.detect(cap.handle, JSONArray(tab.channels.map { it.name }).toString(), tab.channels.filter { it.on }.map { it.index }.toIntArray(), 0, -1)
            Log.i(TAG, "detect ${String(found)}")
        }
    }

    private fun status() {
        val s = Lab.state.value
        val tab = s.tab ?: return
        Log.i(TAG, "${tab.name} connected=${s.connected} python=${s.python} ${tab.setup} running=${tab.running} waits=${tab.waits} ${tab.cap}")
        for (d in tab.decoders) {
            Log.i(TAG, "decoder ${d.setup.id} ${d.setup.stack.map { it.id }} done=${d.status.done} error=${d.status.error} counts=${d.status.counts} binary=${d.status.binary}")
            if (d.handle != 0L) Log.i(TAG, "table ${String(Native.decodeTable(d.handle, "{}", 0, 10, -1.0))}")
        }
    }

    private companion object { const val TAG = "logic-test" }
}
