package org.androidlogic.app

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.IBinder
import android.os.PowerManager
import android.util.Log
import kotlinx.coroutines.MainScope
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch

/**
 * Keeps the process and the CPU awake while capturing. The captures themselves are in [Lab].
 * It is started with `startService` and then goes to the foreground, so that nothing is lost if Android does not allow it.
 */
class CaptureService : Service() {
    private var lock: PowerManager.WakeLock? = null
    private val scope = MainScope()
    private var lastStart = 0

    override fun onBind(intent: Intent?): IBinder? = null

    override fun attachBaseContext(base: Context) = super.attachBaseContext(Language.wrap(base))

    override fun onCreate() {
        super.onCreate()
        lock = getSystemService(PowerManager::class.java).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "androidlogic:capture").apply { acquire() }
        scope.launch { Lab.state.collect { s -> if (lastStart != 0 && s.tabs.none { it.running }) stopSelfResult(lastStart) } }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        lastStart = startId
        if (intent?.action == STOP) Lab.stopAll()
        try {
            getSystemService(NotificationManager::class.java)
                .createNotificationChannel(NotificationChannel(CHANNEL, getString(R.string.app_channel), NotificationManager.IMPORTANCE_LOW))
            val open = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE)
            val stop = PendingIntent.getService(this, 1, Intent(this, CaptureService::class.java).setAction(STOP), PendingIntent.FLAG_IMMUTABLE)
            val n = Notification.Builder(this, CHANNEL).setSmallIcon(android.R.drawable.stat_notify_sync).setContentTitle(getString(R.string.app_name))
                .setContentText(getString(R.string.app_capturing)).setContentIntent(open).setOngoing(true)
                .addAction(Notification.Action.Builder(null, getString(R.string.app_stop), stop).build()).build()
            startForeground(1, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE)
        } catch (e: RuntimeException) {                             // not allowed: the capture goes on without it
            Log.w("logic", "no foreground service", e)
            stopSelf()
        }
        if (Lab.state.value.tabs.none { it.running }) stopSelfResult(startId)      // it ended before the service was up
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        scope.cancel()
        lock?.release()
        super.onDestroy()
    }

    private companion object {
        const val STOP = "stop"
        const val CHANNEL = "capture"
    }
}
