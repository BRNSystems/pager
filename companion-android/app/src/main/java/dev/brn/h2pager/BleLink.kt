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
) {
    private val mainHandler = Handler(Looper.getMainLooper())

    private var scanner: BluetoothLeScanner? = null
    private var gatt: BluetoothGatt? = null
    private var rxChar: BluetoothGattCharacteristic? = null
    private var txChar: BluetoothGattCharacteristic? = null
    private var scanning = false
    private var rxBuffer = StringBuilder()
    private var pendingWrites = ArrayDeque<ByteArray>()
    private var writeInFlight = false
    private var stopped = true

    val isConnected: Boolean get() = gatt != null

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
        if (scanning) return
        scanning = true
        scanner = adapter.bluetoothLeScanner
        val filters = listOf(ScanFilter.Builder().setServiceUuid(ParcelUuid(serviceUuid)).build())
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        onLog("Scanning for H2 Pager…")
        scanner?.startScan(filters, settings, scanCallback)
        mainHandler.postDelayed({
            if (scanning) {
                stopScan()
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
            stopScan(); onLog("Found ${r.device.name ?: r.device.address}, connecting…"); connectTo(r.device)
        }
        override fun onScanFailed(e: Int) { scanning = false; onLog("Scan failed ($e)") }
    }

    @SuppressLint("MissingPermission")
    @Suppress("NewApi")
    private fun connectTo(device: BluetoothDevice) {
        gatt = device.connectGatt(context, false, gattCallback, BluetoothDevice.TRANSPORT_LE)
    }

    private var discoveryStarted = false
    private var fails133 = 0
    private var cccdTries = 0

    @SuppressLint("MissingPermission")
    private fun enableNotifications(g: BluetoothGatt) {
        val tx = txChar ?: return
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
                    onLog("Link up, discovering services…")
                    // Some phones never answer the MTU request; discover anyway after 2 s.
                    discoveryStarted = false
                    if (!g.requestMtu(185)) startDiscovery(g)
                    else mainHandler.postDelayed({ startDiscovery(g) }, 2000)
                }
                BluetoothProfile.STATE_DISCONNECTED -> {
                    // status: 0 = we asked, 8 = link timeout, 19 = device hung up (e.g. pairing
                    // failed on its side), 22 = we hung up, 133 = generic connect failure.
                    onLog("Disconnected (status $status). Will retry…")
                    rxChar = null; txChar = null
                    g.close(); if (g === gatt) gatt = null; onConnected(false)
                    // Status 133 usually means Android's Bluetooth stack is still busy tearing
                    // down the previous attempt; reconnecting at once just produces another 133.
                    // Back off a little longer each time it repeats.
                    if (status == 133) fails133++ else if (status == 0) fails133 = 0
                    val wait = if (status == 133) minOf(1500L + fails133 * 1500L, 9000L) else 1500L
                    if (fails133 >= 3) onLog("Repeated 133: toggle the phone's Bluetooth off/on if this continues.")
                    mainHandler.postDelayed({ if (!stopped && gatt == null) startScan() }, wait)
                }
            }
        }

        @SuppressLint("MissingPermission")
        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) { startDiscovery(g) }

        @SuppressLint("MissingPermission")
        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            val svc = g.getService(serviceUuid) ?: run { onLog("Pager service not found."); return }
            rxChar = svc.getCharacteristic(rxUuid)
            txChar = svc.getCharacteristic(txUuid)
            cccdTries = 0
            enableNotifications(g)
            if (txChar?.getDescriptor(cccdUuid) == null) { onLog("Connected! Log tab shows raw output."); onConnected(true) }
        }

        // Android allows one GATT operation at a time: only start sending commands
        // once the notification-enable descriptor write has finished.
        override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) {
            if (d.uuid != cccdUuid) return
            if (status == BluetoothGatt.GATT_SUCCESS) {
                onLog("Connected! Log tab shows raw output."); onConnected(true)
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
            onNotification(c.value ?: return)
        }

        @Suppress("OVERRIDE_DEPRECATION")
        @SuppressLint("MissingPermission")
        override fun onCharacteristicWrite(g: BluetoothGatt, c: BluetoothGattCharacteristic, s: Int) {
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

    @SuppressLint("MissingPermission")
    private fun pumpWriteQueue() {
        if (writeInFlight) return
        val rx = rxChar ?: return; val g = gatt ?: return
        val bytes = pendingWrites.removeFirstOrNull() ?: return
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
        if (hasConnectPermission()) { gatt?.disconnect(); gatt?.close() }
        gatt = null
    }
}
