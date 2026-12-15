package dev.brn.h2pager

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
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
import androidx.appcompat.app.AppCompatActivity
import androidx.core.app.ActivityCompat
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
    private val activity: AppCompatActivity,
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

    val isConnected: Boolean get() = gatt != null

    fun hasConnectPermission() = Build.VERSION.SDK_INT < Build.VERSION_CODES.S ||
        ActivityCompat.checkSelfPermission(activity, Manifest.permission.BLUETOOTH_CONNECT) == PackageManager.PERMISSION_GRANTED

    @SuppressLint("MissingPermission")
    fun disconnect() { gatt?.disconnect() }

    @SuppressLint("MissingPermission")
    fun startScan() {
        val mgr = activity.getSystemService(Context.BLUETOOTH_SERVICE) as BluetoothManager
        val adapter = mgr.adapter ?: run { onLog("No BT adapter"); return }
        if (!adapter.isEnabled) { onLog("BT is off"); return }
        if (scanning) return
        scanning = true
        scanner = adapter.bluetoothLeScanner
        val filters = listOf(ScanFilter.Builder().setServiceUuid(ParcelUuid(serviceUuid)).build())
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        onLog("Scanning for H2 Pager…")
        scanner?.startScan(filters, settings, scanCallback)
        mainHandler.postDelayed({ stopScan() }, 10_000)
    }

    @SuppressLint("MissingPermission")
    fun stopScan() { if (!scanning) return; scanning = false; scanner?.stopScan(scanCallback) }

    private val scanCallback = object : ScanCallback() {
        @SuppressLint("MissingPermission")
        override fun onScanResult(callbackType: Int, r: ScanResult) {
            stopScan(); onLog("Found ${r.device.name ?: r.device.address}, connecting…"); connectTo(r.device)
        }
        override fun onScanFailed(e: Int) { scanning = false; onLog("Scan failed ($e)") }
    }

    @SuppressLint("MissingPermission")
    private fun connectTo(device: BluetoothDevice) {
        gatt = device.connectGatt(activity, false, gattCallback, BluetoothDevice.TRANSPORT_LE)
    }

    @Suppress("DEPRECATION")
    private val gattCallback = object : BluetoothGattCallback() {
        @SuppressLint("MissingPermission")
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, state: Int) {
            when (state) {
                BluetoothProfile.STATE_CONNECTED    -> { onLog("Link up, discovering services…"); g.requestMtu(185) }
                BluetoothProfile.STATE_DISCONNECTED -> {
                    onLog("Disconnected. Will retry…")
                    rxChar = null; txChar = null
                    gatt?.close(); gatt = null; onConnected(false)
                    mainHandler.postDelayed({ if (gatt == null) startScan() }, 1500)
                }
            }
        }

        @SuppressLint("MissingPermission")
        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) { g.discoverServices() }

        @SuppressLint("MissingPermission")
        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            val svc = g.getService(serviceUuid) ?: run { onLog("Pager service not found."); return }
            rxChar = svc.getCharacteristic(rxUuid)
            txChar = svc.getCharacteristic(txUuid)
            txChar?.let { tx ->
                g.setCharacteristicNotification(tx, true)
                tx.getDescriptor(cccdUuid)?.let { d ->
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU)
                        g.writeDescriptor(d, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE)
                    else {
                        @Suppress("DEPRECATION") d.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                        @Suppress("DEPRECATION") g.writeDescriptor(d)
                    }
                }
            }
            onLog("Connected! Log tab shows raw output."); onConnected(true)
        }

        @Deprecated("Deprecated in Java")
        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic) {
            onNotification(c.value ?: return)
        }

        @Suppress("OVERRIDE_DEPRECATION")
        @SuppressLint("MissingPermission")
        override fun onCharacteristicWrite(g: BluetoothGatt, c: BluetoothGattCharacteristic, s: Int) {
            writeInFlight = false; pumpWriteQueue()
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
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU)
            g.writeCharacteristic(rx, bytes, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT)
        else {
            @Suppress("DEPRECATION") rx.value = bytes
            @Suppress("DEPRECATION") rx.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
            @Suppress("DEPRECATION") g.writeCharacteristic(rx)
        }
    }

    @SuppressLint("MissingPermission")
    fun destroy() {
        if (hasConnectPermission()) { gatt?.disconnect(); gatt?.close() }
    }
}
