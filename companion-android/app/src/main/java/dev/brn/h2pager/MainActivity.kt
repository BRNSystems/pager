package dev.brn.h2pager

import android.Manifest
import android.annotation.SuppressLint
import android.bluetooth.*
import android.bluetooth.le.*
import android.content.Context
import android.content.pm.PackageManager
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.text.InputType
import android.util.Log
import android.view.Gravity
import android.view.ViewGroup
import android.widget.*
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.app.ActivityCompat
import androidx.core.content.ContextCompat
import java.util.UUID

/**
 * Tiny Nordic-UART-style BLE client for the ESP32-H2 pager firmware
 * (main/pager_ble.c). No layout files: the whole UI is built in code to
 * keep this a single-file companion app. Same text protocol as
 * companion/index.html (the Web Bluetooth page) -- see that file and the
 * project README for the full command list.
 */
class MainActivity : AppCompatActivity() {

    companion object {
        private const val TAG = "H2Pager"
        val SERVICE_UUID: UUID = UUID.fromString("6e400001-b5a3-f393-e0a9-e50e24dcca9e")
        val RX_UUID: UUID = UUID.fromString("6e400002-b5a3-f393-e0a9-e50e24dcca9e")
        val TX_UUID: UUID = UUID.fromString("6e400003-b5a3-f393-e0a9-e50e24dcca9e")
        val CCCD_UUID: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
    }

    private lateinit var statusText: TextView
    private lateinit var connectButton: Button
    private lateinit var logView: TextView
    private lateinit var logScroll: ScrollView
    private lateinit var ricField: EditText
    private lateinit var msgField: EditText
    private lateinit var freqField: EditText
    private lateinit var codeField: EditText
    private lateinit var actionButtons: MutableList<Button>

    private var scanner: BluetoothLeScanner? = null
    private var gatt: BluetoothGatt? = null
    private var rxChar: BluetoothGattCharacteristic? = null
    private var txChar: BluetoothGattCharacteristic? = null
    private var scanning = false
    private var rxBuffer = StringBuilder()
    private var pendingWrites = ArrayDeque<ByteArray>()
    private var writeInFlight = false

    private val permissionLauncher =
        registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { grants ->
            if (grants.values.all { it }) startScan() else log("Permissions denied; cannot use Bluetooth.")
        }

    // ---------------------------------------------------------------- UI

    @SuppressLint("SetTextI18n")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(24, 48, 24, 24)
            setBackgroundColor(Color.parseColor("#101418"))
        }

        val title = TextView(this).apply {
            text = "H2 Pager"
            textSize = 22f
            setTextColor(Color.WHITE)
        }
        statusText = TextView(this).apply {
            text = "disconnected"
            setTextColor(Color.parseColor("#888888"))
        }
        connectButton = Button(this).apply {
            text = "Connect"
            setOnClickListener { onConnectClicked() }
        }
        logScroll = ScrollView(this).apply {
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f)
            setBackgroundColor(Color.BLACK)
        }
        logView = TextView(this).apply {
            setTextColor(Color.parseColor("#33dd77"))
            textSize = 12f
            typeface = android.graphics.Typeface.MONOSPACE
            setPadding(12, 12, 12, 12)
        }
        logScroll.addView(logView)

        ricField = fieldInput("RIC", InputType.TYPE_CLASS_NUMBER)
        msgField = fieldInput("Message (max 32 chars)", InputType.TYPE_CLASS_TEXT)
        freqField = fieldInput("MHz (e.g. 433.92)", InputType.TYPE_CLASS_NUMBER or InputType.TYPE_NUMBER_FLAG_DECIMAL)

        val row1 = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        row1.addView(ricField, weighted(1f))
        row1.addView(msgField, weighted(3f))

        val row2 = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        row2.addView(freqField, weighted(1f))

        actionButtons = mutableListOf()
        fun actionButton(label: String, cmd: String): Button {
            val b = Button(this).apply {
                text = label
                isEnabled = false
                setOnClickListener { send(cmd) }
            }
            actionButtons.add(b)
            return b
        }

        val sendPage = actionButton("Send page", "").apply {
            setOnClickListener {
                val ric = ricField.text.toString().trim()
                val msg = msgField.text.toString().trim()
                if (ric.isNotEmpty() && msg.isNotEmpty()) send("SEND $ric $msg") else log("Need RIC and message")
            }
        }
        val setFreq = actionButton("Set freq", "").apply {
            setOnClickListener {
                val f = freqField.text.toString().trim()
                if (f.isNotEmpty()) send("FREQ $f") else log("Need a frequency")
            }
        }
        val statusBtn = actionButton("Status", "STATUS")
        val histBtn = actionButton("History", "HIST 5")
        val ricsBtn = actionButton("RIC list", "RICS")
        val myRicBtn = actionButton("My RIC...", "").apply {
            setOnClickListener { promptAndSend("Own RIC (0-2097151)") { "MYRIC $it" } }
        }
        val filterAllBtn = actionButton("Filter: ALL", "FILTER ALL")
        val filterMyBtn = actionButton("Filter: MY", "FILTER MY")
        val clearBtn = actionButton("Clear history", "CLEAR")

        val rfRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        val rfCapBtn = actionButton("RF capture", "").apply {
            setOnClickListener {
                val f = freqField.text.toString().trim()
                send(if (f.isNotEmpty()) "RFCAP 1000 $f" else "RFCAP 1000")
            }
        }
        val rfPlayBtn = actionButton("RF replay", "RFPLAY")
        rfRow.addView(rfCapBtn, weighted(1f))
        rfRow.addView(rfPlayBtn, weighted(1f))

        // Princeton (PT2262-family) fixed-code helper: RFCAP auto-decodes on the
        // device and reports a "PRINCETON <hex> T=<us> REPEATS=<n>" line (see
        // onNotification below), which prefills codeField for a one-tap resend.
        codeField = fieldInput("Princeton code (hex)", InputType.TYPE_CLASS_TEXT)
        val codeRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        val resendBtn = actionButton("Resend code", "").apply {
            setOnClickListener {
                val code = codeField.text.toString().trim()
                if (code.isNotEmpty()) send("RFCODESEND $lastProtocol $code") else log("Need a hex code")
            }
        }
        codeRow.addView(codeField, weighted(2f))
        codeRow.addView(resendBtn, weighted(1f))

        // On-device flash log of every fixed-code frame seen while "listening"
        // (RFLOG, see main.c) -- a lightweight background sniffer, independent
        // of RFCAP/RFPLAY above.
        val logRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        val logStartBtn = actionButton("Logger: start", "RFLOG ON")
        val logStopBtn = actionButton("Logger: stop", "RFLOG OFF")
        val logReadBtn = actionButton("Logger: read", "RFLOGREAD")
        val logClearBtn = actionButton("Logger: clear", "RFLOGCLEAR")
        logRow.addView(logStartBtn, weighted(1f))
        logRow.addView(logStopBtn, weighted(1f))
        logRow.addView(logReadBtn, weighted(1f))
        logRow.addView(logClearBtn, weighted(1f))

        fun flow(vararg views: android.view.View): LinearLayout {
            val l = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
            views.forEach { l.addView(it, weighted(1f)) }
            return l
        }

        root.addView(title)
        root.addView(statusText)
        root.addView(connectButton, matchWidth())
        root.addView(spacer())
        root.addView(logScroll)
        root.addView(spacer())
        root.addView(row1)
        root.addView(flow(sendPage, setFreq))
        root.addView(row2)
        root.addView(flow(statusBtn, histBtn, ricsBtn))
        root.addView(flow(myRicBtn, filterAllBtn, filterMyBtn, clearBtn))
        root.addView(rfRow)
        root.addView(codeRow)
        root.addView(logRow)

        setContentView(ScrollView(this).apply { addView(root) })

        ensurePermissions()
    }

    private fun fieldInput(hint: String, type: Int): EditText = EditText(this).apply {
        this.hint = hint
        inputType = type
        setTextColor(Color.WHITE)
        setHintTextColor(Color.parseColor("#666666"))
    }

    private fun weighted(w: Float) = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, w)
    private fun matchWidth() = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
    private fun spacer() = android.view.View(this).apply { layoutParams = LinearLayout.LayoutParams(1, 16) }

    private fun promptAndSend(hint: String, toCommand: (String) -> String) {
        val input = EditText(this).apply { this.hint = hint; inputType = InputType.TYPE_CLASS_NUMBER }
        AlertDialogBuilderCompat(this)
            .setTitle(hint)
            .setView(input)
            .setPositiveButton("OK") { _, _ ->
                val v = input.text.toString().trim()
                if (v.isNotEmpty()) send(toCommand(v))
            }
            .setNegativeButton("Cancel", null)
            .show()
    }

    // ------------------------------------------------------------ Logging

    // Matches a decoded fixed-code line from the firmware, e.g.
    // "PRINCETON A1B2C3 T=350 REPEATS=4" -- see main/pager_rfcode.c.
    private val decodeLineRegex = Regex("""^([A-Z0-9-]+) ([0-9A-Fa-f]+) T=(\d+) REPEATS=(\d+)$""")
    private var lastProtocol: String = "PRINCETON"

    private fun log(line: String) {
        decodeLineRegex.matchEntire(line)?.let { m ->
            lastProtocol = m.groupValues[1]
            runOnUiThread { codeField.setText(m.groupValues[2]) }
        }
        runOnUiThread {
            logView.append(line + "\n")
            logScroll.post { logScroll.fullScroll(ScrollView.FOCUS_DOWN) }
        }
    }

    private fun setConnected(connected: Boolean) {
        runOnUiThread {
            statusText.text = if (connected) "connected" else "disconnected"
            connectButton.text = if (connected) "Disconnect" else "Connect"
            actionButtons.forEach { it.isEnabled = connected }
        }
    }

    // --------------------------------------------------------- Permissions

    private fun ensurePermissions() {
        val needed = mutableListOf<String>()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            needed += Manifest.permission.BLUETOOTH_SCAN
            needed += Manifest.permission.BLUETOOTH_CONNECT
        } else {
            needed += Manifest.permission.ACCESS_FINE_LOCATION
        }
        val missing = needed.filter {
            ContextCompat.checkSelfPermission(this, it) != PackageManager.PERMISSION_GRANTED
        }
        if (missing.isEmpty()) {
            // Permissions already granted; nothing to scan for yet until Connect is tapped.
        } else {
            permissionLauncher.launch(missing.toTypedArray())
        }
    }

    private fun hasConnectPermission(): Boolean {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.S) return true
        return ActivityCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_CONNECT) ==
            PackageManager.PERMISSION_GRANTED
    }

    // -------------------------------------------------------------- Scan

    @SuppressLint("MissingPermission")
    private fun onConnectClicked() {
        if (gatt != null) {
            gatt?.disconnect()
            return
        }
        ensurePermissions()
        startScan()
    }

    @SuppressLint("MissingPermission")
    private fun startScan() {
        val manager = getSystemService(Context.BLUETOOTH_SERVICE) as BluetoothManager
        val adapter = manager.adapter
        if (adapter == null || !adapter.isEnabled) {
            log("Bluetooth is off.")
            return
        }
        if (scanning) return
        scanner = adapter.bluetoothLeScanner
        val filters = listOf(
            ScanFilter.Builder().setServiceUuid(android.os.ParcelUuid(SERVICE_UUID)).build()
        )
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        log("Scanning...")
        scanning = true
        scanner?.startScan(filters, settings, scanCallback)
        logView.postDelayed({ stopScan() }, 10_000)
    }

    @SuppressLint("MissingPermission")
    private fun stopScan() {
        if (!scanning) return
        scanning = false
        scanner?.stopScan(scanCallback)
    }

    private val scanCallback = object : ScanCallback() {
        @SuppressLint("MissingPermission")
        override fun onScanResult(callbackType: Int, result: ScanResult) {
            stopScan()
            log("Found ${result.device.name ?: result.device.address}, connecting...")
            connectTo(result.device)
        }

        override fun onScanFailed(errorCode: Int) {
            scanning = false
            log("Scan failed ($errorCode)")
        }
    }

    // ----------------------------------------------------------- Connect

    @SuppressLint("MissingPermission")
    private fun connectTo(device: BluetoothDevice) {
        gatt = device.connectGatt(this, false, gattCallback, BluetoothDevice.TRANSPORT_LE)
    }

    private val gattCallback = object : BluetoothGattCallback() {
        @SuppressLint("MissingPermission")
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            when (newState) {
                BluetoothProfile.STATE_CONNECTED -> {
                    log("Link established, discovering services...")
                    g.requestMtu(185)
                }
                BluetoothProfile.STATE_DISCONNECTED -> {
                    log("Disconnected.")
                    rxChar = null; txChar = null
                    gatt?.close()
                    gatt = null
                    setConnected(false)
                }
            }
        }

        @SuppressLint("MissingPermission")
        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) {
            g.discoverServices()
        }

        @SuppressLint("MissingPermission")
        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            val service = g.getService(SERVICE_UUID)
            if (service == null) {
                log("Pager service not found.")
                return
            }
            rxChar = service.getCharacteristic(RX_UUID)
            txChar = service.getCharacteristic(TX_UUID)
            val tx = txChar
            if (tx != null) {
                g.setCharacteristicNotification(tx, true)
                val cccd = tx.getDescriptor(CCCD_UUID)
                if (cccd != null) {
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                        g.writeDescriptor(cccd, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE)
                    } else {
                        @Suppress("DEPRECATION")
                        cccd.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                        @Suppress("DEPRECATION")
                        g.writeDescriptor(cccd)
                    }
                }
            }
            log("Connected. Pair on this phone if prompted, then try Status.")
            setConnected(true)
        }

        override fun onCharacteristicChanged(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic) {
            val bytes = characteristic.value ?: return
            onNotification(bytes)
        }

        @Suppress("OVERRIDE_DEPRECATION")
        @SuppressLint("MissingPermission")
        override fun onCharacteristicWrite(g: BluetoothGatt, characteristic: BluetoothGattCharacteristic, status: Int) {
            writeInFlight = false
            pumpWriteQueue()
        }
    }

    private fun onNotification(bytes: ByteArray) {
        rxBuffer.append(String(bytes, Charsets.UTF_8))
        var idx: Int
        while (rxBuffer.indexOf("\n").also { idx = it } >= 0) {
            val line = rxBuffer.substring(0, idx).trimEnd('\r')
            rxBuffer.delete(0, idx + 1)
            if (line.isNotEmpty()) log(line)
        }
    }

    // -------------------------------------------------------------- Send

    private fun send(command: String) {
        if (rxChar == null || gatt == null) { log("Not connected."); return }
        log("> $command")
        pendingWrites.addLast(command.toByteArray(Charsets.UTF_8))
        pumpWriteQueue()
    }

    @SuppressLint("MissingPermission")
    private fun pumpWriteQueue() {
        if (writeInFlight) return
        val rx = rxChar ?: return
        val g = gatt ?: return
        val bytes = pendingWrites.removeFirstOrNull() ?: return
        writeInFlight = true
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            g.writeCharacteristic(rx, bytes, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT)
        } else {
            @Suppress("DEPRECATION")
            rx.value = bytes
            @Suppress("DEPRECATION")
            rx.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
            @Suppress("DEPRECATION")
            g.writeCharacteristic(rx)
        }
    }

    override fun onDestroy() {
        super.onDestroy()
        if (hasConnectPermission()) {
            gatt?.disconnect()
            gatt?.close()
        }
    }
}

/** Tiny local shim so this file needs no extra androidx.appcompat AlertDialog import juggling. */
private fun AlertDialogBuilderCompat(context: android.content.Context) =
    android.app.AlertDialog.Builder(context)
