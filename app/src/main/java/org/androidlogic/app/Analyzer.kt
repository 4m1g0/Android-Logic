package org.androidlogic.app

import android.app.Application
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbDeviceConnection
import android.hardware.usb.UsbManager
import android.os.SystemClock
import androidx.core.content.ContextCompat
import kotlinx.coroutines.delay
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import java.util.concurrent.atomic.AtomicInteger
import kotlin.coroutines.resume

/** The FX2 analyzer on the USB port: finds it, asks for the permission, loads its firmware and opens it again when it comes back. */
object Analyzer {
    private class Model(val name: String, val firmware: String)

    // MODELS and UNSUPPORTED of weblogic/fx2.py, by vendor and product
    private val MODELS = mapOf(
        (0x0925 to 0x3881) to Model("Saleae Logic (or compatible)", "saleae-logic"),
        (0x04b4 to 0x8613) to Model("Cypress FX2", "cypress-fx2"),
        (0x1d50 to 0x608c) to Model("sigrok FX2 LA (8 channels)", "sigrok-fx2-8ch"),
        (0x1d50 to 0x608d) to Model("sigrok FX2 LA (16 channels)", "sigrok-fx2-16ch"),
    )
    private val UNSUPPORTED = mapOf(
        (0x21a9 to 0x1001) to "Saleae Logic16", (0x21a9 to 0x1003) to "Saleae Logic 4", (0x21a9 to 0x1004) to "Saleae Logic 8",
        (0x21a9 to 0x1005) to "Saleae Logic Pro 8", (0x21a9 to 0x1006) to "Saleae Logic Pro 16",
    )

    private lateinit var app: Application
    private val usb by lazy { app.getSystemService(UsbManager::class.java) }
    private val inUse = Mutex()
    private val requests = AtomicInteger()

    fun init(application: Application) {
        app = application
        val plugged = object : BroadcastReceiver() {
            override fun onReceive(context: Context, intent: Intent) = scan()
        }
        val filter = IntentFilter(UsbManager.ACTION_USB_DEVICE_ATTACHED).apply { addAction(UsbManager.ACTION_USB_DEVICE_DETACHED) }
        ContextCompat.registerReceiver(app, plugged, filter, ContextCompat.RECEIVER_NOT_EXPORTED)
        scan()
    }

    private fun UsbDevice.key() = vendorId to productId
    private fun find(): UsbDevice? = usb.deviceList.values.firstOrNull { it.key() in MODELS }
    private fun unsupported(): String? = usb.deviceList.values.firstNotNullOfOrNull { UNSUPPORTED[it.key()] }

    /** Looks at what is plugged in and tells [Lab.setConnected]. */
    fun scan() = Lab.setConnected(find()?.let { MODELS[it.key()]?.name }, unsupported())

    /**
     * Gives the file descriptor of an analyzer with its firmware running to [use] and closes it afterwards. Suspends while the user answers the
     * permission. Throws [Problem]. Called from a background thread; [use] blocks during the whole capture.
     */
    suspend fun <T> withDevice(use: (fd: Int) -> T): T = inUse.withLock {
        val device = find() ?: throw missing()
        var connection = open(device)
        try {
            when (Native.fx2Ready(connection.fileDescriptor)) {
                1 -> {}
                0 -> {
                    val name = MODELS.getValue(device.key()).firmware
                    val firmware = app.assets.open("fx2lafw-$name.fw").use { it.readBytes() }
                    val error = Native.fx2Load(connection.fileDescriptor, firmware)
                    if (error.isNotEmpty()) throw Problem(Notice(R.string.app_load_failed, error))
                    connection.close()
                    connection = comeBack(device.deviceName)
                }
                else -> throw Problem(Notice(R.string.app_no_answer))
            }
            use(connection.fileDescriptor)
        } finally {
            connection.close()
        }
    }

    private fun missing(): Problem {
        val other = unsupported() ?: return Problem(Notice(R.string.app_not_connected))
        // the screen puts the name into the text
        return Problem(Notice(R.string.app_unsupported, other))
    }

    private suspend fun open(device: UsbDevice): UsbDeviceConnection {
        permission(device)
        return runCatching { usb.openDevice(device) }.getOrNull() ?: throw Problem(Notice(R.string.app_usb_open))
    }

    /** With its firmware it is another device, under another name, that needs its own permission. */
    private suspend fun comeBack(old: String): UsbDeviceConnection {
        var end = SystemClock.elapsedRealtime() + 6000
        while (SystemClock.elapsedRealtime() < end) {
            delay(100)
            val device = find()?.takeIf { it.deviceName != old } ?: continue
            if (!usb.hasPermission(device)) {
                permission(device)
                end = SystemClock.elapsedRealtime() + 2000         // the time that the user takes does not count
            }
            val connection = runCatching { usb.openDevice(device) }.getOrNull() ?: continue
            if (Native.fx2Ready(connection.fileDescriptor) == 1) return connection
            connection.close()
        }
        throw Problem(Notice(R.string.app_not_back))
    }

    private suspend fun permission(device: UsbDevice) {
        if (usb.hasPermission(device)) return
        val request = requests.incrementAndGet()
        val action = "${app.packageName}.USB_PERMISSION.$request"
        suspendCancellableCoroutine { answer ->
            val receiver = object : BroadcastReceiver() {
                override fun onReceive(context: Context, intent: Intent) {
                    forget(this)
                    answer.resume(Unit)
                }
            }
            ContextCompat.registerReceiver(app, receiver, IntentFilter(action), ContextCompat.RECEIVER_NOT_EXPORTED)
            answer.invokeOnCancellation { forget(receiver) }
            // Mutable: Android adds the answer to it.
            val intent = PendingIntent.getBroadcast(app, request, Intent(action).setPackage(app.packageName), PendingIntent.FLAG_MUTABLE)
            try {
                usb.requestPermission(device, intent)
            } catch (_: IllegalArgumentException) {                  // it has just been unplugged
                forget(receiver)
                answer.resume(Unit)
            }
        }
        if (!usb.hasPermission(device)) throw Problem(Notice(R.string.app_permission))
    }

    /** It may be unregistered already: the answer and the cancellation can cross. */
    private fun forget(receiver: BroadcastReceiver) {
        try { app.unregisterReceiver(receiver) } catch (_: IllegalArgumentException) {}
    }
}

class Problem(val notice: Notice) : Exception()
