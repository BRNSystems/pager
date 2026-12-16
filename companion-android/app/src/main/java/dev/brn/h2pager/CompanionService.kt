package dev.brn.h2pager

import android.Manifest
import android.annotation.SuppressLint
import android.app.*
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.content.pm.ServiceInfo
import android.location.Location
import android.location.LocationListener
import android.location.LocationManager
import android.os.Build
import android.os.IBinder
import androidx.core.app.NotificationCompat
import androidx.core.content.ContextCompat

/**
 * Process owner for the long-lived pager link. The activity communicates with
 * this service using broadcasts so it can be destroyed/recreated without
 * creating a second GATT connection.
 */
class CompanionService : Service() {
    companion object {
        const val ACTION_START = "dev.brn.h2pager.START"
        const val ACTION_STOP = "dev.brn.h2pager.STOP"
        const val ACTION_SEND = "dev.brn.h2pager.SEND"
        const val EXTRA_COMMAND = "command"
        const val EVENT = "dev.brn.h2pager.EVENT"
        const val EXTRA_KIND = "kind"
        const val EXTRA_TEXT = "text"
        const val EXTRA_CONNECTED = "connected"
        private const val KIND_LOG = "log"
        private const val KIND_LINE = "line"
        private const val KIND_CONNECTED = "connected"
        private const val CHANNEL_ID = "pager_companion"
        private const val NOTIFICATION_ID = 1001
        private const val PREFS = "companion_service"
        private const val RECEIVED_LINES = "received_lines"

        fun start(context: Context) {
            val intent = Intent(context, CompanionService::class.java).setAction(ACTION_START)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) context.startForegroundService(intent)
            else context.startService(intent)
        }

        fun stop(context: Context) {
            context.startService(Intent(context, CompanionService::class.java).setAction(ACTION_STOP))
        }

        fun send(context: Context, command: String) {
            context.startService(Intent(context, CompanionService::class.java)
                .setAction(ACTION_SEND).putExtra(EXTRA_COMMAND, command))
        }

        fun recentLines(context: Context): List<String> =
            context.getSharedPreferences(PREFS, MODE_PRIVATE)
                .getString(RECEIVED_LINES, "")!!.lineSequence()
                .filter { it.isNotEmpty() }.toList()

        fun isConnected(context: Context) =
            context.getSharedPreferences(PREFS, MODE_PRIVATE).getBoolean("connected", false)
    }

    private lateinit var link: BleLink
    private lateinit var locationManager: LocationManager
    private val locationListener = object : LocationListener {
        override fun onLocationChanged(location: Location) {
            link.send("GPS ${location.latitude} ${location.longitude} ${System.currentTimeMillis() / 1000L}")
        }
    }

    override fun onCreate() {
        super.onCreate()
        createNotificationChannel()
        startForegroundCompat()
        link = BleLink(
            applicationContext, MainActivity.SERVICE_UUID, MainActivity.RX_UUID,
            MainActivity.TX_UUID, MainActivity.CCCD_UUID,
            onLog = { broadcast(KIND_LOG, it) },
            onConnected = {
                getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                    .putBoolean("connected", it).apply()
                broadcast(KIND_CONNECTED, "", it)
                if (it) startLocationUpdates()
            },
            onLine = { persistAndBroadcast(it) },
        )
        locationManager = getSystemService(LOCATION_SERVICE) as LocationManager
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> {
                getSharedPreferences(PREFS, MODE_PRIVATE).edit().putBoolean("connected", false).apply()
                link.destroy()
                stopLocationUpdates()
                stopForegroundCompat()
                stopSelf()
            }
            ACTION_SEND -> intent.getStringExtra(EXTRA_COMMAND)?.let(link::send)
            ACTION_START, null -> when {
                !hasBlePermissions() -> broadcast(KIND_LOG, "Bluetooth permission is not granted.")
                !link.isConnected -> link.startScan()
            }
        }
        return START_STICKY
    }

    private fun hasBlePermissions() =
        Build.VERSION.SDK_INT < Build.VERSION_CODES.S ||
            ContextCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_SCAN) == PackageManager.PERMISSION_GRANTED &&
            ContextCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_CONNECT) == PackageManager.PERMISSION_GRANTED

    @SuppressLint("MissingPermission")
    private fun startLocationUpdates() {
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.ACCESS_FINE_LOCATION) != PackageManager.PERMISSION_GRANTED &&
            ContextCompat.checkSelfPermission(this, Manifest.permission.ACCESS_COARSE_LOCATION) != PackageManager.PERMISSION_GRANTED) {
            broadcast(KIND_LOG, "Location permission is not granted; GPS updates disabled.")
            return
        }
        listOf(LocationManager.GPS_PROVIDER, LocationManager.NETWORK_PROVIDER).forEach { provider ->
            if (locationManager.isProviderEnabled(provider)) {
                locationManager.requestLocationUpdates(provider, 10_000L, 10f, locationListener)
            }
        }
    }

    @SuppressLint("MissingPermission")
    private fun stopLocationUpdates() = locationManager.removeUpdates(locationListener)

    private fun persistAndBroadcast(line: String) {
        val prefs = getSharedPreferences(PREFS, MODE_PRIVATE)
        val lines = recentLines(this).takeLast(199) + line
        prefs.edit().putString(RECEIVED_LINES, lines.joinToString("\n")).apply()
        broadcast(KIND_LINE, line)
    }

    private fun broadcast(kind: String, text: String, connected: Boolean? = null) {
        sendBroadcast(Intent(EVENT).setPackage(packageName).apply {
            putExtra(EXTRA_KIND, kind)
            putExtra(EXTRA_TEXT, text)
            connected?.let { putExtra(EXTRA_CONNECTED, it) }
        })
    }

    private fun createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            getSystemService(NotificationManager::class.java).createNotificationChannel(
                NotificationChannel(CHANNEL_ID, "Pager connection", NotificationManager.IMPORTANCE_LOW)
            )
        }
    }

    private fun startForegroundCompat() {
        val notification = NotificationCompat.Builder(this, CHANNEL_ID)
            .setSmallIcon(android.R.drawable.stat_sys_data_bluetooth)
            .setContentTitle("H2 Pager")
            .setContentText("Keeping the pager connection active")
            .setOngoing(true)
            .build()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(NOTIFICATION_ID, notification,
                ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE or ServiceInfo.FOREGROUND_SERVICE_TYPE_LOCATION)
        } else startForeground(NOTIFICATION_ID, notification)
    }

    private fun stopForegroundCompat() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.N) stopForeground(STOP_FOREGROUND_REMOVE)
        else {
            @Suppress("DEPRECATION")
            stopForeground(true)
        }
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onDestroy() {
        link.destroy()
        stopLocationUpdates()
        super.onDestroy()
    }
}
