package dev.brn.h2pager

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothStatusCodes
import android.bluetooth.le.BluetoothLeScanner
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.ParcelUuid
import androidx.core.content.ContextCompat
import android.Manifest
import android.content.pm.PackageManager
import java.util.UUID

/**
 * Owns the Nordic UART Service connection to the pager: scanning, GATT
 * callbacks, the notification line-buffer, and the outgoing write queue.
 * Split out of MainActivity so the BLE state machine isn't tangled up
 * with the (much larger) hand-rolled view-building code.
 *
 * MainActivity supplies three callbacks instead of this class depending
 * on MainActivity's own methods directly, so it has no UI-layer
 * dependency beyond the Activity instance GATT APIs require.
 */
class BleLink(
    private val context: Context,
    private val serviceUuid: UUID,
    private val rxUuid: UUID,
    private val txUuid: UUID,
    private val cccdUuid: UUID,
    private val onLog: (String) -> Unit,
    private val onConnected: (Boolean) -> Unit,
    private val onLine: (String) -> Unit,
    private val audioInUuid: UUID? = null,
    private val audioOutUuid: UUID? = null,
    private val onAudio: (ByteArray) -> Unit = {},
) {
    /** All GATT work runs on its own thread: on the UI thread, every log
     *  line or list refresh delayed the next audio write, the queue backed
     *  up and frames were dropped (audio speeding up / slowing down). */
    private val ioThread = android.os.HandlerThread("ble-io", android.os.Process.THREAD_PRIORITY_URGENT_AUDIO).apply { start() }
    private val mainHandler = Handler(ioThread.looper)
    /** Audio frames waiting to be written; the streamer back-pressures on it. */
    @Volatile var audioBacklog = 0
        private set

    private var scanner: BluetoothLeScanner? = null
    private var gatt: BluetoothGatt? = null
    private var rxChar: BluetoothGattCharacteristic? = null
    private var txChar: BluetoothGattCharacteristic? = null
    private var audioInChar: BluetoothGattCharacteristic? = null
    private var audioOutChar: BluetoothGattCharacteristic? = null
    private val audioQueue = ArrayDeque<ByteArray>()
    private var audioInFlight = false
    @Volatile var mtu = 23; private set
    /** True when the firmware exposes the audio side-channel (music mode). */
    val hasAudio: Boolean get() = audioInChar != null
    private var scanning = false
    private var rxBuffer = StringBuilder()
    private var pendingWrites = ArrayDeque<ByteArray>()
    private var writeInFlight = false
    private var stopped = true

    val isConnected: Boolean get() = gatt != null

    // ── several pagers nearby ───────────────────────────────────────────
    /** Saved pager to connect to (MAC); null = not chosen yet. */
    @Volatile var preferredAddress: String? = null
    /** More than one pager seen and none chosen (or the saved one is missing):
     *  "address|name|rssi" per entry, for the picker. */
    var onDevices: (List<String>) -> Unit = {}
    /** Auto-picked the only pager in range: remember it. */
    var onAutoChosen: (String, String) -> Unit = { _, _ -> }
    private val seen = LinkedHashMap<String, Pair<String, Int>>()
    private var decideScheduled = false

    @SuppressLint("MissingPermission")
    fun connectAddress(address: String) {
        val mgr = context.getSystemService(Context.BLUETOOTH_SERVICE) as BluetoothManager
        val dev = try { mgr.adapter?.getRemoteDevice(address) } catch (e: Exception) { null } ?: return
        stopped = false
        stopScan()
        if (gatt == null) { onLog("Connecting to ${seen[address]?.first ?: address}…"); connectTo(dev) }
    }

    private fun seenList() = seen.map { (a, v) -> "$a|${v.first}|${v.second}" }

    /** Collection window over: pick, or ask the user. */
    private fun decide() {
        decideScheduled = false
        if (!scanning || gatt != null) return
        val pref = preferredAddress
        if (pref != null) return                      // still waiting for the saved one
        when (seen.size) {
            0 -> {}
            1 -> {
                val (addr, v) = seen.entries.first().let { it.key to it.value }
                stopScan(); onAutoChosen(addr, v.first)
                onLog("Found ${v.first}, connecting…"); connectAddress(addr)
            }
            else -> { stopScan(); onLog("${seen.size} pagers in range: pick one."); onDevices(seenList()) }
        }
    }

    fun hasConnectPermission() = Build.VERSION.SDK_INT < Build.VERSION_CODES.S ||
        ContextCompat.checkSelfPermission(context, Manifest.permission.BLUETOOTH_CONNECT) == PackageManager.PERMISSION_GRANTED

    @SuppressLint("MissingPermission")
    fun disconnect() { gatt?.disconnect() }

    @SuppressLint("MissingPermission")
    fun startScan() {
        stopped = false
        val mgr = context.getSystemService(Context.BLUETOOTH_SERVICE) as BluetoothManager
        val adapter = mgr.adapter ?: run { onLog("No BT adapter"); return }
        if (!adapter.isEnabled) { onLog("BT is off"); return }
        if (scanning || connecting) return
        scanning = true
        scanner = adapter.bluetoothLeScanner
        val filters = listOf(ScanFilter.Builder().setServiceUuid(ParcelUuid(serviceUuid)).build())
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        seen.clear(); decideScheduled = false
        onLog(preferredAddress?.let { "Scanning for saved pager ($it)…" } ?: "Scanning for pagers…")
        scanner?.startScan(filters, settings, scanCallback)
        mainHandler.postDelayed({
            if (scanning) {
                stopScan()
                // Saved pager absent but others around: let the user switch.
                if (gatt == null && preferredAddress != null && seen.isNotEmpty() &&
                    seen.keys.none { it == preferredAddress }) {
                    onLog("Saved pager not found; ${seen.size} other pager(s) in range.")
                    onDevices(seenList())
                }
                // Nothing found: keep trying instead of waiting for another button press.
                if (gatt == null) { onLog("Not found, scanning again…"); mainHandler.postDelayed({ if (!stopped && gatt == null) startScan() }, 800) }
            }
        }, 8_000)
    }

    @SuppressLint("MissingPermission")
    fun stopScan() { if (!scanning) return; scanning = false; scanner?.stopScan(scanCallback) }

    private val scanCallback = object : ScanCallback() {
        @SuppressLint("MissingPermission")
        override fun onScanResult(callbackType: Int, r: ScanResult) {
            // A pager advertises every 100 ms, so several results can already be
            // queued when the first one stops the scan. Without this guard each
            // one started another connectGatt and the connections fought.
            if (!scanning || gatt != null) return
            val addr = r.device.address
            val name = r.scanRecord?.deviceName ?: try { r.device.name } catch (e: SecurityException) { null } ?: addr
            seen[addr] = name to r.rssi
            val pref = preferredAddress
            if (pref != null) {
                if (addr.equals(pref, ignoreCase = true)) {
                    stopScan(); onLog("Found $name, connecting…"); connectTo(r.device)
                }
                return
            }
            // Nothing chosen yet: listen 1.5 s so every pager in range shows up.
            if (!decideScheduled) { decideScheduled = true; mainHandler.postDelayed({ decide() }, 1500) }
        }
        override fun onScanFailed(e: Int) { scanning = false; onLog("Scan failed ($e)") }
    }

    @SuppressLint("MissingPermission")
    @Suppress("NewApi")
    private fun connectTo(device: BluetoothDevice) {
        if (connecting || gatt != null) return
        // Some stacks answer an immediate connect after stopScan with 133:
        // give the controller a moment. 1M PHY for the connect itself (2M is
        // negotiated later, when the link is up).
        connecting = true
        mainHandler.postDelayed({
            if (stopped || gatt != null) { connecting = false; return@postDelayed }
            lastDevice = device
            linkUp = false
            gatt = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O)
                device.connectGatt(context, false, gattCallback, BluetoothDevice.TRANSPORT_LE, BluetoothDevice.PHY_LE_1M_MASK)
            else device.connectGatt(context, false, gattCallback, BluetoothDevice.TRANSPORT_LE)
            connecting = false
            mainHandler.removeCallbacks(setupWatchdog)
            mainHandler.postDelayed(setupWatchdog, 20000)
        }, 350)
    }

    // ── connection robustness ──────────────────────────────────────────
    private var connecting = false
    private var linkUp = false
    private var lastDevice: BluetoothDevice? = null
    private var setupFails = 0
    private var wasReady = false

    /** Nothing usable after 20 s (stuck connectGatt, stuck pairing): start over. */
    private val setupWatchdog: Runnable = object : Runnable { override fun run() {
        val g = gatt ?: return
        // The user may be typing the PIN: don't cut a pairing in progress.
        val bonding = try { lastDevice?.bondState == BluetoothDevice.BOND_BONDING } catch (e: SecurityException) { false }
        if (bonding) { mainHandler.postDelayed(this, 10000); return }
        onLog("Connection is taking too long; starting over…")
        if (linkUp) setupFails++
        rxChar = null; txChar = null; audioInChar = null; audioOutChar = null
        try { g.disconnect(); g.close() } catch (e: SecurityException) {}
        gatt = null; onConnected(false)
        maybeDropStaleBond()
        mainHandler.postDelayed({ if (!stopped && gatt == null) startScan() }, 1500)
    } }

    /** Link fully usable: reset the failure bookkeeping. */
    private fun ready() {
        mainHandler.removeCallbacks(setupWatchdog)
        setupFails = 0; fails133 = 0
        // GATT callbacks run on a binder thread; listeners (GPS start, UI)
        // need a Looper. A throw here used to abort the connection setup.
        mainHandler.post {
            onLog("Connected! Log tab shows raw output."); startBulkTick()
            try { onConnected(true) } catch (e: Exception) { onLog("Connected, but a listener failed: ${e.message}") }
        }
    }

    /** Twice the link came up but never got usable, and Android holds a bond:
     *  the pager most likely lost its keys (reflash / NVS erase), so the
     *  phone keeps retrying a dead key. Forget it so the next connect pairs
     *  fresh (PIN on the pager's OLED / USB console). */
    @SuppressLint("MissingPermission")
    private fun maybeDropStaleBond() {
        val dev = lastDevice ?: return
        if (setupFails < 2) return
        val bonded = try { dev.bondState == BluetoothDevice.BOND_BONDED } catch (e: SecurityException) { false }
        if (!bonded) return
        val ok = try { dev.javaClass.getMethod("removeBond").invoke(dev) as? Boolean ?: false } catch (e: Exception) { false }
        setupFails = 0
        onLog(if (ok) "Pager seems to have forgotten this phone (reflashed?): removed the old pairing, re-pairing next…"
              else "Pairing looks stale: forget the pager in Android Bluetooth settings, then reconnect.")
    }

    private var discoveryStarted = false
    private var cacheRefreshed = false

    /** Hidden but long-stable API: BluetoothGatt.refresh() drops the cached table. */
    private fun refreshGattCache(g: BluetoothGatt): Boolean = try {
        g.javaClass.getMethod("refresh").invoke(g) as? Boolean ?: false
    } catch (e: Exception) { false }
    private var fails133 = 0
    private var cccdTries = 0

    @SuppressLint("MissingPermission")
    private fun enableNotifications(g: BluetoothGatt, chr: BluetoothGattCharacteristic? = txChar) {
        val tx = chr ?: return
        g.setCharacteristicNotification(tx, true)
        val d = tx.getDescriptor(cccdUuid) ?: return
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU)
            g.writeDescriptor(d, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE)
        else {
            @Suppress("DEPRECATION") d.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
            @Suppress("DEPRECATION") g.writeDescriptor(d)
        }
    }

    @SuppressLint("MissingPermission")
    private fun startDiscovery(g: BluetoothGatt) {
        if (discoveryStarted || g !== gatt) return
        discoveryStarted = true
        g.discoverServices()
    }

    @Suppress("DEPRECATION")
    private val gattCallback = object : BluetoothGattCallback() {
        @SuppressLint("MissingPermission")
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, state: Int) {
            when (state) {
                BluetoothProfile.STATE_CONNECTED    -> {
                    linkUp = true
                    onLog("Link up, discovering services…")
                    // Some phones never answer the MTU request; discover anyway after 2 s.
                    discoveryStarted = false
                    if (!g.requestMtu(247)) startDiscovery(g)
                    else mainHandler.postDelayed({ startDiscovery(g) }, 2000)
                }
                BluetoothProfile.STATE_DISCONNECTED -> {
                    // status: 0 = we asked, 8 = link timeout, 19 = device hung up (e.g. pairing
                    // failed on its side), 22 = we hung up, 133 = generic connect failure.
                    onLog("Disconnected (status $status). Will retry…")
                    rxChar = null; txChar = null; audioInChar = null; audioOutChar = null
                    audioQueue.clear(); audioInFlight = false
                    g.close(); if (g === gatt) gatt = null
                    mainHandler.post { try { onConnected(false) } catch (e: Exception) {} }
                    // Status 133 usually means Android's Bluetooth stack is still busy tearing
                    // down the previous attempt; reconnecting at once just produces another 133.
                    // Back off a little longer each time it repeats.
                    mainHandler.removeCallbacks(setupWatchdog)
                    if (linkUp && !wasReady) setupFails++
                    linkUp = false
                    if (wasReady) setupFails = 0
                    wasReady = false
                    maybeDropStaleBond()
                    if (status == 133) fails133++ else if (status == 0) fails133 = 0
                    val wait = if (status == 133) minOf(1500L + fails133 * 1500L, 9000L) else 1500L
                    if (fails133 >= 3) onLog("Repeated 133: toggle the phone's Bluetooth off/on if this continues.")
                    mainHandler.postDelayed({ if (!stopped && gatt == null) startScan() }, wait)
                }
            }
        }

        @SuppressLint("MissingPermission")
        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) {
            if (status == BluetoothGatt.GATT_SUCCESS) this@BleLink.mtu = mtu
            startDiscovery(g)
        }

        @SuppressLint("MissingPermission")
        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            val svc = g.getService(serviceUuid) ?: run { onLog("Pager service not found."); return }
            rxChar = svc.getCharacteristic(rxUuid)
            txChar = svc.getCharacteristic(txUuid)
            audioInChar = audioInUuid?.let { svc.getCharacteristic(it) }
            audioOutChar = audioOutUuid?.let { svc.getCharacteristic(it) }
            // Android caches a bonded device's GATT table and doesn't notice
            // a firmware update that added characteristics (music mode).
            // Clear the cache once and rediscover instead of reporting
            // "no audio channel".
            if (audioInUuid != null && audioInChar == null && !cacheRefreshed) {
                cacheRefreshed = true
                onLog("Stale GATT cache (firmware updated?), refreshing services…")
                if (refreshGattCache(g)) {
                    discoveryStarted = false
                    mainHandler.postDelayed({ if (g === gatt) startDiscovery(g) }, 600)
                    return
                }
            }
            if (audioInUuid != null && audioInChar == null)
                onLog("Pager has no audio channel: firmware without AUDIO_ENABLE, or cache still stale (toggle Bluetooth).")
            cccdTries = 0
            enableNotifications(g)
            if (txChar?.getDescriptor(cccdUuid) == null) { wasReady = true; ready() }
        }

        // Android allows one GATT operation at a time: only start sending commands
        // once the notification-enable descriptor write has finished.
        override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) {
            if (d.uuid != cccdUuid) return
            if (d.characteristic.uuid == audioOutUuid) {
                // Second CCCD (audio-out) done, whatever the result: now the link is usable.
                wasReady = true; ready()
                return
            }
            if (status == BluetoothGatt.GATT_SUCCESS) {
                val ao = audioOutChar
                if (ao != null && ao.getDescriptor(cccdUuid) != null) { enableNotifications(g, ao); return }
                wasReady = true; ready()
            } else if (cccdTries < 6) {
                // Typically "insufficient authentication": the link is still pairing /
                // encrypting. Retrying lets it finish instead of showing a connection
                // that never receives replies.
                cccdTries++
                onLog("Waiting for secure link (status $status), retry $cccdTries/6…")
                mainHandler.postDelayed({ if (g === gatt) enableNotifications(g) }, 900L)
            } else {
                onLog("Could not enable notifications (status $status). Disconnecting; will retry.")
                @SuppressLint("MissingPermission")
                fun disconnect() = g.disconnect()
                disconnect()
            }
        }

        @Deprecated("Deprecated in Java")
        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic) {
            val v = c.value ?: return
            bulkBytes += v.size
            if (c.uuid == audioOutUuid) onAudio(v.copyOf()) else onNotification(v)
        }

        @Suppress("OVERRIDE_DEPRECATION")
        @SuppressLint("MissingPermission")
        override fun onCharacteristicWrite(g: BluetoothGatt, c: BluetoothGattCharacteristic, s: Int) {
            if (c.uuid == audioInUuid) {
                mainHandler.post { audioInFlight = false; writeInFlight = false; pumpWriteQueue() }
                return
            }
            writeInFlight = false
            // The firmware answers "insufficient resources" when its small command
            // queue is full (it is busy with a long RF command). Re-send instead of
            // silently losing the command.
            val lost = inFlight
            if (s != BluetoothGatt.GATT_SUCCESS && lost != null && writeRetries < 8) {
                writeRetries++
                onLog("(device busy, retrying ${writeRetries}/8)")
                pendingWrites.addFirst(lost)
                mainHandler.postDelayed({ pumpWriteQueue() }, 250L * writeRetries)
                return
            }
            if (s != BluetoothGatt.GATT_SUCCESS) onLog("Command dropped by device (status $s).")
            writeRetries = 0; inFlight = null
            pumpWriteQueue()
        }
    }

    private fun onNotification(bytes: ByteArray) {
        rxBuffer.append(String(bytes, Charsets.UTF_8))
        var idx: Int
        while (rxBuffer.indexOf("\n").also { idx = it } >= 0) {
            val line = rxBuffer.substring(0, idx).trimEnd('\r')
            rxBuffer.delete(0, idx + 1)
            if (line.isNotEmpty()) onLine(line)
        }
    }

    private var inFlight: ByteArray? = null
    private var writeRetries = 0

    fun send(cmd: String) {
        if (rxChar == null || gatt == null) { onLog("Not connected."); return }
        onLog("> $cmd")
        pendingWrites.addLast(cmd.toByteArray(Charsets.UTF_8))
        pumpWriteQueue()
    }

    /** Queue one ADPCM frame (write-without-response). Commands always go
     *  first; if audio backs up, the oldest frames are dropped, not delayed. */
    fun sendAudio(frame: ByteArray, lossy: Boolean = true) {
        audioBacklog++
        mainHandler.post {
            if (audioInChar == null || gatt == null) { audioBacklog = audioQueue.size; return@post }
            // Safety valve only: the streamer waits while the backlog is high.
            if (lossy) while (audioQueue.size >= 64) audioQueue.removeFirst()
            audioQueue.addLast(frame)
            audioBacklog = audioQueue.size
            pumpWriteQueue()
        }
    }

    // ── fast link: explicit (audio/upload) or automatic on bulk traffic ──
    private var highExplicit = false
    private var highAuto = false
    @Volatile private var bulkBytes = 0
    private var bulkLast = 0L
    private val bulkTick = object : Runnable {
        override fun run() {
            val n = bulkBytes; bulkBytes = 0
            val now = System.currentTimeMillis()
            if (n >= 1500) {                       // ≥ 3 KB/s: file lists, logs, captures, uploads
                bulkLast = now
                if (!highAuto) { highAuto = true; applyPriority() }
            } else if (highAuto && now - bulkLast > 3000) {
                highAuto = false; applyPriority()
            }
            if (gatt != null) mainHandler.postDelayed(this, 500)
        }
    }
    private fun startBulkTick() { mainHandler.removeCallbacks(bulkTick); mainHandler.postDelayed(bulkTick, 500) }

    @SuppressLint("MissingPermission")
    private fun applyPriority() {
        gatt?.requestConnectionPriority(
            if (highExplicit || highAuto) BluetoothGatt.CONNECTION_PRIORITY_HIGH else BluetoothGatt.CONNECTION_PRIORITY_BALANCED)
    }

    fun setHighPriority(on: Boolean) {
        highExplicit = on
        applyPriority()
    }

    @SuppressLint("MissingPermission")
    private fun pumpAudio(g: BluetoothGatt) {
        val ch = audioInChar ?: return
        val frame = audioQueue.removeFirstOrNull() ?: return
        audioBacklog = audioQueue.size
        bulkBytes += frame.size
        writeInFlight = true; audioInFlight = true
        val ok = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU)
            g.writeCharacteristic(ch, frame, BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE) ==
                BluetoothStatusCodes.SUCCESS
        else {
            @Suppress("DEPRECATION") ch.value = frame
            @Suppress("DEPRECATION") ch.writeType = BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE
            @Suppress("DEPRECATION") g.writeCharacteristic(ch)
        }
        if (!ok) {
            writeInFlight = false; audioInFlight = false
            audioQueue.addFirst(frame)
            mainHandler.postDelayed({ pumpWriteQueue() }, 5)
        }
    }

    @SuppressLint("MissingPermission")
    private fun pumpWriteQueue() {
        if (writeInFlight) return
        val rx = rxChar ?: return; val g = gatt ?: return
        val bytes = pendingWrites.removeFirstOrNull() ?: run { pumpAudio(g); return }
        writeInFlight = true
        inFlight = bytes
        val started = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU)
            g.writeCharacteristic(rx, bytes, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT) ==
                BluetoothStatusCodes.SUCCESS
        else {
            @Suppress("DEPRECATION") rx.value = bytes
            @Suppress("DEPRECATION") rx.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
            @Suppress("DEPRECATION") g.writeCharacteristic(rx)
        }
        if (!started) {
            // Stack busy (another GATT op in flight): no callback will come, so
            // requeue and try again instead of wedging the queue forever.
            writeInFlight = false
            pendingWrites.addFirst(bytes)
            mainHandler.postDelayed({ pumpWriteQueue() }, 150)
        }
    }

    @SuppressLint("MissingPermission")
    fun destroy() {
        stopped = true
        mainHandler.removeCallbacksAndMessages(null)
        stopScan()
        mainHandler.removeCallbacks(setupWatchdog)
        if (hasConnectPermission()) { gatt?.disconnect(); gatt?.close() }
        gatt = null
        ioThread.quitSafely()
    }
}
