package org.androidlogic.app

import android.Manifest
import android.content.Context
import android.content.Intent
import android.hardware.usb.UsbManager
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.first
import kotlinx.coroutines.launch
import org.androidlogic.app.ui.MainScreen

class MainActivity : ComponentActivity() {
    private val notifications = registerForActivityResult(ActivityResultContracts.RequestPermission()) {}

    override fun attachBaseContext(base: Context) = super.attachBaseContext(Language.wrap(base))

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        setContent { MainScreen(onUsb = ::connect) }
        // The notification is that of the capture: nothing to ask until there is one.
        if (Build.VERSION.SDK_INT >= 33) lifecycleScope.launch {
            Lab.state.first { s -> s.tabs.any { it.running } }
            notifications.launch(Manifest.permission.POST_NOTIFICATIONS)
        }
        if (savedInstanceState == null) attached(intent)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        attached(intent)
    }

    /** Opened by Android because the analyzer was plugged in, which also happens when it comes back with its firmware: only a look. */
    private fun attached(intent: Intent) {
        if (intent.action == UsbManager.ACTION_USB_DEVICE_ATTACHED) Analyzer.scan()
    }

    /** Asked by the user: the permission and the firmware, ready for the first capture. */
    private fun connect() {
        Analyzer.scan()
        if (Lab.state.value.tabs.any { it.running }) return
        lifecycleScope.launch(Dispatchers.IO) {
            try { Analyzer.withDevice {} } catch (e: Problem) { Lab.tell(e.notice.res, e.notice.text) }
        }
    }
}
