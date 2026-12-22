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
        const val ACTION_AUDIO = "dev.brn.h2pager.AUDIO"
        const val ACTION_CAPTURE = "dev.brn.h2pager.CAPTURE"  // EXTRA_RESULT_CODE + EXTRA_DATA from the consent screen
        const val EXTRA_RESULT_CODE = "result_code"
        const val EXTRA_DATA = "data"
        const val ACTION_SELECT = "dev.brn.h2pager.SELECT"   // EXTRA_ADDRESS (+EXTRA_NAME); none = forget
        const val EXTRA_ADDRESS = "address"
        const val KIND_DEVICES = "devices"
        const val PREF_ADDR = "pager_addr"
        const val PREF_NAME = "pager_name"
        const val EXTRA_AUDIO_MODE = "audio_mode"   // mic | file | stop | rx | rxstop
        const val EXTRA_URI = "uri"
        const val EXTRA_NAME = "name"
        const val EXTRA_RECORD = "record"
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
        const val PREFS = "companion_service"
        private const val RECEIVED_LINES = "received_lines"

        fun start(context: Context) {
            val intent = Intent(context, CompanionService::class.java).setAction(ACTION_START)
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) context.startForegroundService(intent)
            else context.startService(intent)
        }

        fun stop(context: Context) {
            context.startService(Intent(context, CompanionService::class.java).setAction(ACTION_STOP))
        }

        /** Start streaming the phone's audio output (after MediaProjection consent). */
        fun capture(context: Context, resultCode: Int, data: Intent) {
            context.startService(Intent(context, CompanionService::class.java).setAction(ACTION_CAPTURE)
                .putExtra(EXTRA_RESULT_CODE, resultCode).putExtra(EXTRA_DATA, data))
        }
        fun select(context: Context, address: String?, name: String? = null) {
            context.startService(Intent(context, CompanionService::class.java).setAction(ACTION_SELECT)
                .putExtra(EXTRA_ADDRESS, address).putExtra(EXTRA_NAME, name))
        }
        fun send(context: Context, command: String) {
            context.startService(Intent(context, CompanionService::class.java)
                .setAction(ACTION_SEND).putExtra(EXTRA_COMMAND, command))
        }

        fun audio(context: Context, mode: String, uri: android.net.Uri? = null, name: String? = null,
                  record: Boolean = false) {
            context.startService(Intent(context, CompanionService::class.java)
                .setAction(ACTION_AUDIO).putExtra(EXTRA_AUDIO_MODE, mode).putExtra(EXTRA_RECORD, record)
                .apply { uri?.let { putExtra(EXTRA_URI, it.toString()) }; name?.let { putExtra(EXTRA_NAME, it) } })
        }

        fun recentLines(context: Context): List<String> =
            context.getSharedPreferences(PREFS, MODE_PRIVATE)
                .getString(RECEIVED_LINES, "")!!.lineSequence()
                .filter { it.isNotEmpty() }.toList()

        fun isConnected(context: Context) =
            context.getSharedPreferences(PREFS, MODE_PRIVATE).getBoolean("connected", false)
    }

    private lateinit var link: BleLink
    private lateinit var tx: AudioTxStreamer
    private val rxPlayer = RxAudioPlayer()
    private lateinit var locationManager: LocationManager
    private val locationListener = object : LocationListener {
        override fun onLocationChanged(location: Location) {
            if (tx.isRunning || upState == 1 || upState == 2) return   // don't stall audio for GPS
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
            onLine = { if (audioLine(it)) { uploadLine(it); persistAndBroadcast(it) } },
            audioInUuid = MainActivity.AUDIO_IN_UUID,
            audioOutUuid = MainActivity.AUDIO_OUT_UUID,
            onAudio = { rxPlayer.feed(it) },
        )
        getSharedPreferences(PREFS, MODE_PRIVATE).let { p ->
            link.preferredAddress = p.getString(PREF_ADDR, null)
        }
        link.onDevices = { broadcast(KIND_DEVICES, it.joinToString("\n")) }
        link.onAutoChosen = { a, n ->
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString(PREF_ADDR, a).putString(PREF_NAME, n).apply()
            link.preferredAddress = a
        }
        tx = AudioTxStreamer(applicationContext, { link.mtu - 3 }, { link.sendAudio(it) },
            { broadcast(KIND_LOG, it) }, { link.audioBacklog },
            onEnded = { main.post { link.send("AUDIO STOP"); link.setHighPriority(false) } })
        locationManager = getSystemService(LOCATION_SERVICE) as LocationManager
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        when (intent?.action) {
            ACTION_STOP -> {
                getSharedPreferences(PREFS, MODE_PRIVATE).edit().putBoolean("connected", false).apply()
                tx.stop(); rxPlayer.stop()
                link.destroy()
                stopLocationUpdates()
                stopForegroundCompat()
                stopSelf()
            }
            ACTION_SEND -> intent.getStringExtra(EXTRA_COMMAND)?.let(link::send)
            ACTION_AUDIO -> handleAudio(intent)
            ACTION_CAPTURE -> startCapture(intent)
            ACTION_SELECT -> {
                val addr = intent.getStringExtra(EXTRA_ADDRESS)
                val ed = getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                if (addr == null) ed.remove(PREF_ADDR).remove(PREF_NAME)
                else ed.putString(PREF_ADDR, addr).putString(PREF_NAME, intent.getStringExtra(EXTRA_NAME) ?: addr)
                ed.apply()
                link.preferredAddress = addr
                if (link.isConnected) link.disconnect()      // auto-reconnect picks the new one
                else if (addr != null) link.connectAddress(addr) else link.startScan()
            }
            ACTION_START, null -> when {
                !hasBlePermissions() -> broadcast(KIND_LOG, "Bluetooth permission is not granted.")
                !link.isConnected -> link.startScan()
            }
        }
        return START_STICKY
    }

    private fun handleAudio(intent: Intent) {
        val mode = intent.getStringExtra(EXTRA_AUDIO_MODE) ?: return
        val record = intent.getBooleanExtra(EXTRA_RECORD, false)
        if (mode == "rec_mic") {                       // phone-only recording, no radio
            if (!micGranted()) { broadcast(KIND_LOG, "Microphone permission is not granted."); return }
            promoteForMic()
            tx.startMic(send = false, recordTo = newRecording(this, "mic"))
            return
        }
        if (mode == "rec_stop") { tx.stop(); return }
        if (mode !in setOf("stop", "rxstop", "walkie_off") && !link.hasAudio) {
            broadcast(KIND_LOG, "Pager firmware has no audio channel (flash a build with AUDIO_ENABLE)."); return
        }
        when (mode) {
            "mic", "file" -> {
                walkie = false
                finishRx()
                link.setHighPriority(true)
                tx.disarm()
                val rateNow = audioRate()                       // also loads codec + mic gain
                link.send((if (mode == "mic") "AUDIO STREAM VOICE" else "AUDIO STREAM") + fmtSuffix())
                if (mode == "mic") {
                    if (!micGranted()) { broadcast(KIND_LOG, "Microphone permission is not granted."); return }
                    promoteForMic()
                    tx.startMic(recordTo = if (record) newRecording(this, "mic_tx") else null, rate = rateNow)
                } else {
                    val uri = intent.getStringExtra(EXTRA_URI)?.let(android.net.Uri::parse) ?: return
                    tx.startFile(uri, rateNow)
                }
            }
            "upload" -> {
                val uri = intent.getStringExtra(EXTRA_URI)?.let(android.net.Uri::parse) ?: return
                val name = intent.getStringExtra(EXTRA_NAME) ?: "music.wav"
                startUpload(uri, name)
            }
            "stop" -> { tx.stop(); stopProjection(); link.send("AUDIO STOP"); link.setHighPriority(false) }
            "rx" -> {
                tx.stop(); link.setHighPriority(true); rxPlayer.start()
                if (record) rxPlayer.record(newRecording(this, "rx"))
                link.send("AUDIO RX")
            }
            "rxstop" -> { finishRx(); link.send("AUDIO STOP"); link.setHighPriority(false) }
            // ── walkie-talkie: idle = listening, PTT held = mic on air ────
            "walkie_on" -> {
                walkieRecord = record; walkie = true
                tx.stop(); link.setHighPriority(true); startWalkieRx()
            }
            "ptt_down" -> {
                if (!walkie) return
                if (!micGranted()) { broadcast(KIND_LOG, "Microphone permission is not granted."); return }
                main.removeCallbacks(walkieBackToRx)
                finishRx()
                promoteForMic()
                tx.disarm()
                val rateNow = audioRate()
                link.send("AUDIO STREAM VOICE" + fmtSuffix())
                tx.startMic(recordTo = if (walkieRecord) newRecording(this, "walkie_tx") else null, rate = rateNow)
            }
            "ptt_up" -> {
                if (!walkie) return
                tx.stop()
                // let the pager drain its ~200 ms jitter buffer before unkeying
                main.postDelayed(walkieBackToRx, 350)
            }
            "walkie_off" -> {
                walkie = false; main.removeCallbacks(walkieBackToRx)
                tx.stop(); finishRx(); link.send("AUDIO STOP"); link.setHighPriority(false)
            }
        }
    }

    // ── convert + upload a song to the pager's flash ───────────────────
    private val main = android.os.Handler(android.os.Looper.getMainLooper())
    /** BleLink is single-threaded (main looper); background threads go through here. */
    private fun sendMain(cmd: String) = main.post { link.send(cmd) }

    @Volatile private var upAcked = 0L
    @Volatile private var upState = 0      // 0 idle, 1 waiting READY, 2 sending, 3 done/failed

    /** Selected audio mode's stream rate (set by Music → Apply / AUDIO MODE replies). */
    private fun audioRate(): Int {
        val p = getSharedPreferences(PREFS, MODE_PRIVATE)
        tx.agc.gainDb = p.getInt("mic_gain", -1)      // refreshed at every stream start
        tx.pcm8 = p.getBoolean("audio_pcm8", false)
        return p.getInt("audio_rate", 8000)
    }
    private val MODE_RE = Regex("""^(?:OK )?AUDIO MODE[ =](NFM|WIDE|WFM)(?: (\d+)|\b)""")

    /** Audio control lines; false = consumed here (not logged: FILL is 4/s). */
    private fun audioLine(line: String): Boolean {
        if (line.startsWith("OK AUDIO RX ")) rxPlayer.pcm8 = line.contains(" PCM8 ")
        when {
            line.startsWith("AUDIO FILL ") -> {
                line.removePrefix("AUDIO FILL ").substringBefore(' ').toIntOrNull()?.let { tx.onFill(it) }
                return false
            }
            line.startsWith("OK AUDIO STREAM ") -> {
                // "OK AUDIO STREAM IMA4 <rate> [BUF <ms>]" (older firmware: no BUF)
                val t = line.split(' ')
                val bi = t.indexOf("BUF")
                val buf = if (bi >= 0) t.getOrNull(bi + 1)?.toIntOrNull() else null
                val rate = (if (bi >= 0) t.getOrNull(bi - 1) else t.lastOrNull())?.toIntOrNull()
                rate?.let { tx.arm(it, buf ?: 0) }
            }
            line.startsWith("ERR AUDIO") -> tx.disarm()
        }
        MODE_RE.find(line)?.let { m ->
            val r = m.groupValues[2].toIntOrNull() ?: when (m.groupValues[1]) { "WIDE" -> 16000; "WFM" -> 32000; else -> 8000 }
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putInt("audio_rate", r).apply()
        }
        return true
    }

    private fun fmtSuffix() = if (tx.pcm8) " PCM8" else ""

    @Volatile private var upWindow = 4096

    private fun uploadLine(line: String) {
        when {
            line.startsWith("OK UPLOAD READY") -> {
                upWindow = line.substringAfter("WINDOW ", "").trim().toIntOrNull() ?: 4096
                upState = 2
            }
            line.startsWith("UPLOAD ") -> line.substringAfter(' ').toLongOrNull()?.let { upAcked = it }
            line.startsWith("OK UPLOADED") || line.startsWith("ERR UPLOAD") || line.startsWith("ERR NO SPACE") ->
                upState = 3
        }
    }

    private fun startUpload(uri: android.net.Uri, name: String) {
        if (upState == 1 || upState == 2) { broadcast(KIND_LOG, "Upload already running."); return }
        Thread({
            try {
                val rate = audioRate()
                val pcm8 = tx.pcm8
                broadcast(KIND_LOG, "Converting to ${rate / 1000} kHz ${if (pcm8) "8-bit PCM" else "IMA-ADPCM"}…")
                val wav = if (pcm8) convertToPcm8Wav(applicationContext, uri, rate) else convertToImaWav(applicationContext, uri, rate)
                val bps = if (pcm8) rate else rate / 2 + rate / 64
                broadcast(KIND_LOG, "Uploading $name (${wav.size / 1024} KB, ~${wav.size / bps} s of audio)…")
                val t0 = System.currentTimeMillis()
                upAcked = 0; upState = 1
                main.post { link.setHighPriority(true) }
                sendMain("AUDIO UPLOAD $name ${wav.size}")
                var waited = 0
                while (upState == 1 && waited < 5000) { Thread.sleep(20); waited += 20 }
                if (upState != 2) { broadcast(KIND_LOG, "Pager did not accept the upload."); upState = 0; return@Thread }
                val chunk = (link.mtu - 3).coerceIn(20, 244)
                var off = 0; var lastPct = -1
                while (off < wav.size && upState == 2) {
                    if (off - upAcked >= upWindow) { Thread.sleep(2); continue }   // pager window
                    val n = minOf(chunk, wav.size - off)
                    link.sendAudio(wav.copyOfRange(off, off + n), lossy = false)
                    off += n
                    val pct = off * 100 / wav.size
                    if (pct / 10 != lastPct / 10) { lastPct = pct; broadcast(KIND_LOG, "Upload $pct%") }
                }
                var w = 0
                while (upState == 2 && w < 10_000) { Thread.sleep(20); w += 20 }
                val secs = (System.currentTimeMillis() - t0) / 1000.0
                if (secs > 0) broadcast(KIND_LOG, "Upload took %.1f s (%.1f KB/s)".format(secs, wav.size / 1024.0 / secs))
            } catch (e: Exception) {
                broadcast(KIND_LOG, "Upload failed: ${e.message}")
                sendMain("AUDIO UPLOAD_ABORT")
            } finally {
                upState = 0
                main.post { link.setHighPriority(false) }
            }
        }, "audio-upload").start()
    }

    private var walkie = false
    private var walkieRecord = false
    private val walkieBackToRx = Runnable { if (walkie) startWalkieRx() }

    private fun startWalkieRx() {
        rxPlayer.start()
        if (walkieRecord) rxPlayer.record(newRecording(this, "walkie_rx"))
        link.send("AUDIO RX")
    }

    private fun finishRx() {
        rxPlayer.stop()?.let { broadcast(KIND_LOG, "Saved ${it.name}") }
    }

    private fun micGranted() =
        ContextCompat.checkSelfPermission(this, Manifest.permission.RECORD_AUDIO) == PackageManager.PERMISSION_GRANTED

    /** Android 14+ only lets a service record while it holds the microphone
     *  foreground type; it has to be added while the app is in front. */
    private var projection: android.media.projection.MediaProjection? = null

    private fun stopProjection() { projection?.stop(); projection = null }

    @Suppress("DEPRECATION")
    private fun startCapture(intent: Intent) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) { broadcast(KIND_LOG, "Phone-audio streaming needs Android 10+."); return }
        if (!link.hasAudio) { broadcast(KIND_LOG, "Pager firmware has no audio channel."); return }
        if (!micGranted()) { broadcast(KIND_LOG, "Phone-audio capture needs the microphone permission."); return }
        val data: Intent = (if (Build.VERSION.SDK_INT >= 33) intent.getParcelableExtra(EXTRA_DATA, Intent::class.java)
                            else intent.getParcelableExtra(EXTRA_DATA)) ?: return
        val code = intent.getIntExtra(EXTRA_RESULT_CODE, 0)
        // Android 14+: the service must already run as mediaProjection type.
        promote(projection = true)
        val mpm = getSystemService(MEDIA_PROJECTION_SERVICE) as android.media.projection.MediaProjectionManager
        stopProjection()
        val proj = try { mpm.getMediaProjection(code, data) } catch (e: Exception) { null }
        if (proj == null) { broadcast(KIND_LOG, "Screen/audio capture consent was not usable; try again."); return }
        projection = proj
        proj.registerCallback(object : android.media.projection.MediaProjection.Callback() {
            override fun onStop() { main.post { tx.stop(); projection = null } }
        }, main)
        walkie = false
        finishRx()
        link.setHighPriority(true)
        tx.disarm()
        val rateNow = audioRate()
        link.send("AUDIO STREAM" + fmtSuffix())    // music, not voice: SRD check applies
        tx.startCapture(proj, rateNow)
    }

    private fun promoteForMic() = promote(projection = false)

    private fun promote(projection: Boolean) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) return
        var types = ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED ||
            ContextCompat.checkSelfPermission(this, Manifest.permission.ACCESS_COARSE_LOCATION) == PackageManager.PERMISSION_GRANTED)
            types = types or ServiceInfo.FOREGROUND_SERVICE_TYPE_LOCATION
        if (micGranted()) types = types or ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE
        if (projection) types = types or ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION
        try {
            startForeground(NOTIFICATION_ID, buildNotification(), types)
        } catch (e: Exception) {
            broadcast(KIND_LOG, "Streaming only while the app is open (${e.javaClass.simpleName}).")
        }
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
                locationManager.requestLocationUpdates(provider, 10_000L, 10f, locationListener, android.os.Looper.getMainLooper())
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

    private fun buildNotification() = NotificationCompat.Builder(this, CHANNEL_ID)
        .setSmallIcon(android.R.drawable.stat_sys_data_bluetooth)
        .setContentTitle("H2 Pager")
        .setContentText("Keeping the pager connection active")
        .setOngoing(true)
        .build()

    private fun startForegroundCompat() {
        val notification = buildNotification()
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
        tx.stop(); rxPlayer.stop()
        link.destroy()
        stopLocationUpdates()
        super.onDestroy()
    }
}
