package dev.brn.h2pager

import android.Manifest
import android.annotation.SuppressLint
import android.bluetooth.*
import android.bluetooth.le.*
import android.content.Context
import android.content.pm.PackageManager
import android.graphics.*
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.os.Bundle
import android.text.InputType
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.*
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.app.ActivityCompat
import androidx.core.content.ContextCompat
import java.util.UUID
import java.util.TreeMap

class MainActivity : AppCompatActivity() {

    companion object {
        private const val TAG = "H2Pager"
        val SERVICE_UUID: UUID = UUID.fromString("6e400001-b5a3-f393-e0a9-e50e24dcca9e")
        val RX_UUID: UUID      = UUID.fromString("6e400002-b5a3-f393-e0a9-e50e24dcca9e")
        val TX_UUID: UUID      = UUID.fromString("6e400003-b5a3-f393-e0a9-e50e24dcca9e")
        val CCCD_UUID: UUID    = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")

        private val FA_LINE_RE   = Regex("""^FA ([\d.]+) (-?\d+)$""")
        private val SCAN_LINE_RE = Regex("""^([\d.]+) (-?\d+)$""")
        private val DECODE_RE    = Regex("""^([A-Z0-9\-]+) ([0-9A-Fa-f]+) T=(\d+) REPEATS=(\d+)""")
        private val SENSOR_RE    = Regex("""^SENSOR ([A-Z0-9\-]+) (.+)$""")
        private val AUTO_RE      = Regex("""^AUTO(?:-SAVED)? ([A-Z0-9\-]+) ([0-9A-Fa-f]+)""")
        private val HUNT_NEW_RE  = Regex("""^RFHUNT (?:NEW|HIT|UPDATE|R) (\S+) CODE=([0-9A-Fa-f]+)(?:\s+T=(\d+)us)?(?:\s+HITS=(\d+))?""")
        private val RSSI_RE      = Regex("""^RFS WAIT RSSI=(-?\d+)""")
    }

    // ── BLE state ──────────────────────────────────────────────────────────
    private var scanner: BluetoothLeScanner? = null
    private var gatt: BluetoothGatt? = null
    private var rxChar: BluetoothGattCharacteristic? = null
    private var txChar: BluetoothGattCharacteristic? = null
    private var scanning = false
    private var rxBuffer = StringBuilder()
    private var pendingWrites = ArrayDeque<ByteArray>()
    private var writeInFlight = false

    // ── SubGHz / hunt state ────────────────────────────────────────────────
    private val sgzBuf = mutableListOf<Int>()
    private data class HuntEntry(val proto: String, val code: String, var hits: Int, var pulseUs: Int)
    private val huntCodes = mutableMapOf<String, HuntEntry>()

    // ── Decode / file-browser state ────────────────────────────────────────
    private var lastProtocol = "PRINCETON"
    private var subfileCapture = StringBuilder()
    private var subfileName = ""
    private var capturingSubfile = false
    private var collectingFileList = false
    private var collectingScriptList = false

    // ── UI refs ────────────────────────────────────────────────────────────
    private lateinit var statusDot: View
    private lateinit var statusLabel: TextView
    private lateinit var connectBtn: Button
    private lateinit var logView: TextView
    private lateinit var logScroll: ScrollView
    // pager
    private lateinit var ricField: EditText
    private lateinit var msgField: EditText
    private lateinit var sensorCard: TextView
    // capture
    private lateinit var codeField: EditText
    private lateinit var txTField: EditText
    private lateinit var freqSpinner: Spinner
    private lateinit var freqCustomField: EditText
    private lateinit var protoSpinner: Spinner
    private lateinit var repsSpinner: Spinner
    // subghz
    private lateinit var sgzWave: OokWaveformView
    private lateinit var sgzInfo: TextView
    private lateinit var sgzRssiFill: View
    private lateinit var huntTable: LinearLayout
    // tools
    private lateinit var faChart: SpectrumChartView
    private lateinit var scanChart: SpectrumChartView
    private lateinit var fileBrowser: LinearLayout
    private lateinit var scrFiles: LinearLayout
    private lateinit var scrOut: TextView

    // ── Action buttons (enabled on connect) ───────────────────────────────
    private val actionButtons = mutableListOf<Button>()

    // ── Tab state ─────────────────────────────────────────────────────────
    private val tabButtons = mutableListOf<TextView>()
    private val tabPanels  = mutableListOf<View>()
    private var currentTab = -1

    // ── OOK waveform canvas ────────────────────────────────────────────────
    inner class OokWaveformView(context: Context) : View(context) {
        private val onPaint  = Paint().apply { color = Color.parseColor("#3fb950"); style = Paint.Style.FILL }
        private val offPaint = Paint().apply { color = Color.parseColor("#1c2128"); style = Paint.Style.FILL }
        private val emptyPaint = Paint().apply {
            color = Color.parseColor("#555566"); isAntiAlias = true
            textAlign = Paint.Align.CENTER; typeface = Typeface.MONOSPACE
        }

        override fun onDraw(canvas: Canvas) {
            canvas.drawColor(Color.parseColor("#010409"))
            if (sgzBuf.isEmpty()) {
                emptyPaint.textSize = dp(11).toFloat()
                canvas.drawText("No signal captured", width / 2f, height / 2f + dp(5), emptyPaint)
                return
            }
            val show = if (sgzBuf.size > 400) sgzBuf.takeLast(400) else sgzBuf
            val total = show.sum().coerceAtLeast(1).toFloat()
            val W = width.toFloat(); val H = height.toFloat()
            var x = 0f
            show.forEachIndexed { i, w ->
                val bw = (w / total * W).coerceAtLeast(1f)
                canvas.drawRect(x, dp(3).toFloat(), x + bw, H - dp(3).toFloat(),
                    if (i % 2 == 0) onPaint else offPaint)
                x += bw
            }
        }
    }

    // ── Spectrum canvas ────────────────────────────────────────────────────
    inner class SpectrumChartView(context: Context) : View(context) {
        val data = TreeMap<Float, Int>()
        private val linePaint = Paint().apply { isAntiAlias = true; strokeWidth = 2f; style = Paint.Style.STROKE; color = Color.parseColor("#3fb950") }
        private val fillPaint = Paint().apply { isAntiAlias = true; style = Paint.Style.FILL; color = Color.argb(45, 63, 185, 80) }
        private val textPaint = Paint().apply { isAntiAlias = true; textSize = 28f; color = Color.parseColor("#8b949e"); typeface = Typeface.MONOSPACE }
        private val gridPaint = Paint().apply { color = Color.argb(40, 255, 255, 255); strokeWidth = 1f }

        override fun onDraw(canvas: Canvas) {
            canvas.drawColor(Color.parseColor("#010409"))
            if (data.isEmpty()) {
                textPaint.textAlign = Paint.Align.CENTER
                canvas.drawText("No data", width / 2f, height / 2f, textPaint)
                textPaint.textAlign = Paint.Align.LEFT; return
            }
            val w = width.toFloat(); val h = height.toFloat()
            val padL = 8f; val padR = 8f; val padT = 6f; val padB = 28f
            val plotW = w - padL - padR; val plotH = h - padT - padB
            val freqs = data.keys.toList()
            val fMin = freqs.first(); val fMax = freqs.last()
            val fRange = (fMax - fMin).coerceAtLeast(0.001f)
            val rMin = -105f; val rMax = -20f; val rRange = rMax - rMin
            fun xOf(f: Float) = padL + (f - fMin) / fRange * plotW
            fun yOf(r: Int)   = padT + plotH - ((r - rMin) / rRange).coerceIn(0f, 1f) * plotH
            for (dbm in intArrayOf(-40, -60, -80, -100)) { val gy = yOf(dbm); canvas.drawLine(padL, gy, padL + plotW, gy, gridPaint) }
            val lp = Path(); val fp = Path()
            freqs.forEachIndexed { i, f ->
                val x = xOf(f); val y = yOf(data[f]!!)
                if (i == 0) { lp.moveTo(x, y); fp.moveTo(x, padT + plotH) }
                lp.lineTo(x, y); fp.lineTo(x, y)
            }
            fp.lineTo(xOf(freqs.last()), padT + plotH); fp.close()
            canvas.drawPath(fp, fillPaint); canvas.drawPath(lp, linePaint)
            val pk = data.maxByOrNull { it.value }
            if (pk != null) {
                canvas.drawCircle(xOf(pk.key), yOf(pk.value), 5f,
                    Paint().apply { color = Color.parseColor("#f78166"); isAntiAlias = true })
            }
            textPaint.textAlign = Paint.Align.LEFT;  canvas.drawText("%.3f".format(fMin), padL, h - 4, textPaint)
            textPaint.textAlign = Paint.Align.RIGHT; canvas.drawText("%.3f".format(fMax), padL + plotW, h - 4, textPaint)
            if (pk != null) {
                textPaint.textAlign = Paint.Align.CENTER
                canvas.drawText("pk ${pk.value}dBm@%.3f".format(pk.key), padL + plotW / 2, h - 4, textPaint)
            }
        }
        fun update(freq: Float, rssi: Int) { data[freq] = rssi; postInvalidate() }
        fun clear() { data.clear(); postInvalidate() }
    }

    // ── Permission launcher ────────────────────────────────────────────────
    private val permLauncher =
        registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { g ->
            if (g.values.all { it }) startScan() else log("BT permissions denied.")
        }

    // ======================================================================
    // onCreate
    // ======================================================================

    @SuppressLint("SetTextI18n")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.parseColor("#0d1117"))
        }

        // ── Top status bar ─────────────────────────────────────────────────
        val topBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(dp(14), dp(38), dp(14), dp(10))
            setBackgroundColor(Color.parseColor("#161b22"))
            gravity = Gravity.CENTER_VERTICAL
        }
        statusDot = View(this).apply {
            layoutParams = LinearLayout.LayoutParams(dp(10), dp(10)).also { it.marginEnd = dp(8) }
            background = circle(Color.parseColor("#f85149"))
        }
        statusLabel = TextView(this).apply {
            text = "H2 Pager  ·  disconnected"
            setTextColor(Color.parseColor("#c9d1d9")); textSize = 14f; typeface = Typeface.DEFAULT_BOLD
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        connectBtn = Button(this).apply {
            text = "Connect"; textSize = 12f
            background = roundRect(Color.parseColor("#21262d"), dp(6))
            setTextColor(Color.parseColor("#3fb950"))
            setOnClickListener { onConnectClicked() }
        }
        topBar.addView(statusDot); topBar.addView(statusLabel); topBar.addView(connectBtn)
        root.addView(topBar)

        // ── Content frame ──────────────────────────────────────────────────
        val contentFrame = FrameLayout(this).apply {
            layoutParams = LinearLayout.LayoutParams(MATCH, 0, 1f)
        }
        root.addView(contentFrame)

        // ── Bottom tab bar ─────────────────────────────────────────────────
        val tabBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setBackgroundColor(Color.parseColor("#161b22"))
            setPadding(dp(4), dp(6), dp(4), dp(20))
        }
        listOf("Log", "Pager", "SubGHz", "Capture", "Tools").forEachIndexed { idx, name ->
            val tv = TextView(this).apply {
                text = name; gravity = Gravity.CENTER; textSize = 11f
                setPadding(0, dp(8), 0, dp(6))
                setTextColor(Color.parseColor("#8b949e"))
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
                setOnClickListener { showTab(idx) }
            }
            tabButtons.add(tv); tabBar.addView(tv)
        }
        root.addView(tabBar)

        // ── Build & register panels ────────────────────────────────────────
        tabPanels += buildLogPanel()
        tabPanels += buildPagerPanel()
        tabPanels += buildSubGhzPanel()
        tabPanels += buildCapturePanel()
        tabPanels += buildToolsPanel()
        tabPanels.forEach { p -> p.visibility = View.GONE; contentFrame.addView(p) }

        setContentView(root)
        showTab(0)
        ensurePermissions()
    }

    // ── Tab switching ──────────────────────────────────────────────────────
    private fun showTab(idx: Int) {
        if (idx == currentTab) return
        tabPanels.getOrNull(currentTab)?.visibility = View.GONE
        tabPanels[idx].visibility = View.VISIBLE
        currentTab = idx
        tabButtons.forEachIndexed { i, tv ->
            if (i == idx) {
                tv.setTextColor(Color.parseColor("#3fb950"))
                tv.background = roundRect(Color.argb(35, 63, 185, 80), dp(6))
            } else {
                tv.setTextColor(Color.parseColor("#8b949e"))
                tv.setBackgroundColor(Color.TRANSPARENT)
            }
        }
    }

    // ======================================================================
    // Panel builders  (each returns a View added to contentFrame)
    // ======================================================================

    /** Creates a ScrollView wrapping a padded vertical LinearLayout.
     *  The [block] receives the inner LinearLayout. */
    private fun panel(block: LinearLayout.() -> Unit): View {
        val inner = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(14), dp(10), dp(14), dp(24))
            block()
        }
        return ScrollView(this).apply {
            layoutParams = ViewGroup.LayoutParams(MATCH, MATCH)
            addView(inner)
        }
    }

    // ── Log / CLI ──────────────────────────────────────────────────────────
    private fun buildLogPanel(): View {
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(0, 0, 0, 0)
            layoutParams = ViewGroup.LayoutParams(MATCH, MATCH)
        }
        logScroll = ScrollView(this).apply {
            layoutParams = LinearLayout.LayoutParams(MATCH, 0, 1f)
            setBackgroundColor(Color.BLACK)
        }
        logView = TextView(this).apply {
            setTextColor(Color.parseColor("#3fb950")); textSize = 11f
            typeface = Typeface.MONOSPACE; setPadding(dp(10), dp(10), dp(10), dp(10))
        }
        logScroll.addView(logView)
        root.addView(logScroll)

        val cliBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setBackgroundColor(Color.parseColor("#161b22"))
            setPadding(dp(10), dp(6), dp(10), dp(6))
        }
        val cliField = EditText(this).apply {
            hint = "Command…"; inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            setTextColor(Color.WHITE); setHintTextColor(Color.parseColor("#555555"))
            background = roundRect(Color.parseColor("#0d1117"), dp(6))
            setPadding(dp(8), dp(8), dp(8), dp(8))
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        val cliSend = btn("Send") {
            val cmd = cliField.text.toString().trim()
            if (cmd.isNotEmpty()) { send(cmd); cliField.text.clear() }
        }.apply { layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).also { it.marginStart = dp(8) } }
        cliBar.addView(cliField); cliBar.addView(cliSend)
        root.addView(cliBar)
        return root
    }

    // ── Pager / POCSAG ────────────────────────────────────────────────────
    private fun buildPagerPanel() = panel {
        sensorCard = TextView(this@MainActivity).apply {
            text = ""; setTextColor(Color.parseColor("#58a6ff")); textSize = 12f
            typeface = Typeface.MONOSPACE; setPadding(dp(12), dp(10), dp(12), dp(10))
            visibility = View.GONE; background = cardBg()
        }
        addView(sensorCard)
        addView(spacer(dp(6)))

        addView(sectionLabel("Send a Page"))
        ricField = field("RIC (0–2097151)", InputType.TYPE_CLASS_NUMBER)
        msgField = field("Message")
        addView(hrow(chip("RIC"), ricField wt 1f))
        addView(hrow(chip("Msg"), msgField wt 1f))
        addView(spacer(dp(6)))
        addView(hrow(
            primaryBtn("Send page") {
                val r = ricField.str(); val m = msgField.str()
                if (r.isNotEmpty() && m.isNotEmpty()) send("SEND $r $m") else log("Need RIC+msg")
            } wt 1f,
            btn("Status", "STATUS") wt 1f,
            btn("My RIC…") { promptNum("Own RIC (0–2097151)") { send("MYRIC $it") } } wt 1f
        ))

        addView(divider())
        addView(sectionLabel("History & Filter"))
        addView(hrow(
            btn("5 recent",    "HIST 5")     wt 1f,
            btn("20 recent",   "HIST 20")    wt 1f,
            btn("RIC list",    "RICS")        wt 1f
        ))
        addView(hrow(
            btn("Filter: ALL", "FILTER ALL") wt 1f,
            btn("Filter: MY",  "FILTER MY")  wt 1f,
            btn("Clear hist",  "CLEAR")       wt 1f
        ))

        addView(divider())
        addView(sectionLabel("Power"))
        addView(hrow(
            btn("Sleep ON",  "SLEEP ON")  wt 1f,
            btn("Sleep OFF", "SLEEP OFF") wt 1f
        ))
    }

    // ── SubGHz Live + RF Hunter ───────────────────────────────────────────
    @SuppressLint("SetTextI18n")
    private fun buildSubGhzPanel() = panel {
        addView(sectionLabel("SubGHz Live"))

        // Waveform
        sgzWave = OokWaveformView(this@MainActivity).apply {
            layoutParams = LinearLayout.LayoutParams(MATCH, dp(90))
            background = roundRect(Color.parseColor("#010409"), dp(6))
        }
        addView(sgzWave)

        // RSSI bar
        val rssiBar = FrameLayout(this@MainActivity).apply {
            layoutParams = LinearLayout.LayoutParams(MATCH, dp(8)).also { it.topMargin = dp(6); it.bottomMargin = dp(2) }
            background = roundRect(Color.parseColor("#21262d"), dp(4))
        }
        sgzRssiFill = View(this@MainActivity).apply {
            layoutParams = FrameLayout.LayoutParams(0, MATCH)
            background = roundRect(Color.parseColor("#3fb950"), dp(4))
        }
        rssiBar.addView(sgzRssiFill)
        addView(rssiBar)

        sgzInfo = TextView(this@MainActivity).apply {
            text = "Idle"; setTextColor(Color.parseColor("#8b949e")); textSize = 11f
            typeface = Typeface.MONOSPACE; setPadding(0, dp(2), 0, dp(6))
        }
        addView(sgzInfo)

        // Frequency picker (local to SubGHz panel)
        val FREQS = arrayOf("433.92","315.00","868.35","915.00","Custom…")
        val freqSpin = spin(FREQS)
        val freqCustom = field("MHz", InputType.TYPE_CLASS_NUMBER or InputType.TYPE_NUMBER_FLAG_DECIMAL)
            .apply { visibility = View.GONE }
        freqSpin.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
            override fun onItemSelected(p: AdapterView<*>?, v: View?, pos: Int, id: Long) {
                freqCustom.visibility = if (pos == FREQS.lastIndex) View.VISIBLE else View.GONE
            }
            override fun onNothingSelected(p: AdapterView<*>?) {}
        }
        addView(hrow(chip("Freq"), freqSpin wt 2f, freqCustom wt 1f))

        fun sgzFreq(): String {
            val sel = freqSpin.selectedItem as String
            return if (sel == "Custom…") freqCustom.str() else sel
        }

        addView(hrow(
            primaryBtn("Read signal") {
                sgzBuf.clear(); sgzWave.postInvalidate()
                sgzInfo.text = "Waiting…"
                val f = sgzFreq(); send("RFWAIT 10 1000${if (f.isNotEmpty()) " $f" else ""}")
            } wt 1f,
            btn("Stream") {
                sgzBuf.clear(); sgzWave.postInvalidate(); sgzInfo.text = "Streaming…"
                val f = sgzFreq(); send("RFSTREAM START${if (f.isNotEmpty()) " $f" else ""}")
            } wt 1f,
            btn("Stop", "RFSTREAM STOP") wt 1f
        ))
        addView(hrow(
            btn("Replay",  "RFPLAY")    wt 1f,
            btn("Analyze", "RFDECODE")  wt 1f,
            btn("Save .ook") {
                val ts = System.currentTimeMillis() / 1000
                send("RFSAVEB sgz_$ts")
            } wt 1f
        ))

        // ── RF Hunter ─────────────────────────────────────────────────────
        addView(divider())
        addView(sectionLabel("RF Hunter"))

        val minsF   = field("0 = ∞", InputType.TYPE_CLASS_NUMBER).apply { hint = "mins" }
        val minhitF = field("2",     InputType.TYPE_CLASS_NUMBER).apply { hint = "min hits" }
        val capMsF  = field("400",   InputType.TYPE_CLASS_NUMBER).apply { hint = "cap ms" }
        addView(hrow(chip("Mins"), minsF wt 1f, chip("Hits≥"), minhitF wt 1f, chip("Cap ms"), capMsF wt 1f))
        addView(hrow(
            primaryBtn("Start hunt") {
                huntCodes.clear(); refreshHuntTable()
                val mins = minsF.str().ifEmpty { "0" }
                val hits = minhitF.str().ifEmpty { "2" }
                val cap  = capMsF.str().ifEmpty { "" }
                var cmd = "RFHUNT START $mins $hits"
                if (cap.isNotEmpty()) cmd += " $cap"
                val f = sgzFreq(); if (f.isNotEmpty()) cmd += " $f"
                send(cmd)
            } wt 1f,
            btn("Stop",    "RFHUNT STOP")    wt 1f,
            btn("Results", "RFHUNT RESULTS") wt 1f
        ))
        huntTable = LinearLayout(this@MainActivity).apply { orientation = LinearLayout.VERTICAL }
        addView(huntTable)
    }

    // ── RF Capture / Fixed-code / Logger ──────────────────────────────────
    @SuppressLint("SetTextI18n")
    private fun buildCapturePanel() = panel {
        addView(sectionLabel("Frequency"))
        val FREQ_LABELS = arrayOf("433.92 MHz","315.00 MHz","868.35 MHz","915.00 MHz","868.00 MHz","Custom…")
        freqSpinner = spin(FREQ_LABELS)
        freqCustomField = field("MHz", InputType.TYPE_CLASS_NUMBER or InputType.TYPE_NUMBER_FLAG_DECIMAL)
            .apply { visibility = View.GONE }
        freqSpinner.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
            override fun onItemSelected(p: AdapterView<*>?, v: View?, pos: Int, id: Long) {
                freqCustomField.visibility = if (pos == FREQ_LABELS.lastIndex) View.VISIBLE else View.GONE
            }
            override fun onNothingSelected(p: AdapterView<*>?) {}
        }
        addView(hrow(freqSpinner wt 3f, btn("Set freq") { send("FREQ ${freqMhz()}") } wt 1f))
        addView(freqCustomField)

        addView(divider())
        addView(sectionLabel("RF Raw Capture"))
        val CAP_LABELS = arrayOf("0.5 s","1 s","2 s","5 s","10 s","30 s")
        val CAP_MS     = arrayOf("500","1000","2000","5000","10000","30000")
        val capSpin = spin(CAP_LABELS).apply { setSelection(1) }
        addView(hrow(chip("Duration"), capSpin wt 2f,
            primaryBtn("Capture") { send("RFCAP ${CAP_MS[capSpin.selectedItemPosition]} ${freqMhz()}") } wt 1f
        ))
        addView(hrow(
            btn("Replay",      "RFPLAY")        wt 1f,
            btn("Stream")      { send("RFSTREAM START ${freqMhz()}") } wt 1f,
            btn("Stream stop", "RFSTREAM STOP") wt 1f,
            btn("Save capture","RFSAVE")         wt 1f
        ))

        addView(divider())
        addView(sectionLabel("Fixed-code TX"))
        val PROTOCOLS = arrayOf(
            "PRINCETON","NICE-FLO","HT12E","KANGTAI","AIRFORCE","DOITRAND",
            "CAME24","CAME-TWIN","GIBIDI","CLEMSA","NICE24","BETT",
            "LINEAR","INFRA","SOMMER","FIXED-E","FIXED-F","FIXED-G","FIXED-H","FIXED-I",
            "RCSWITCH3","RCSWITCH5","FIXED-J","FIXED-K","FIXED-L","FIXED-M","FIXED-N",
            "FIXED-O","FIXED-P","FIXED-Q","FIXED-R","FIXED-S","FIXED-T",
            "FIXED-U12","FIXED-V12","FIXED-W12"
        )
        protoSpinner = spin(PROTOCOLS)
        codeField    = field("Code (hex)", InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS)
        txTField     = field("T µs", InputType.TYPE_CLASS_NUMBER).apply { hint = "350" }
        val REPS_OPTS = arrayOf("1","2","3","5","10","20","50")
        repsSpinner   = spin(REPS_OPTS).apply { setSelection(3) }
        val HOLD_SECS = arrayOf("1 s","3 s","5 s","10 s","30 s")
        val HOLD_VALS = arrayOf("1","3","5","10","30")
        val holdSpin  = spin(HOLD_SECS).apply { setSelection(1) }

        addView(hrow(chip("Protocol"), protoSpinner wt 1f))
        addView(hrow(chip("Code"),     codeField wt 1f))
        addView(hrow(chip("T µs"), txTField wt 1f, chip("Reps"), repsSpinner wt 1f))
        addView(hrow(
            primaryBtn("Send") {
                val c = codeField.str(); if (c.isEmpty()) { log("No code"); return@primaryBtn }
                val proto = protoSpinner.selectedItem as String
                val t = txTField.str().ifEmpty { "350" }
                val r = REPS_OPTS[repsSpinner.selectedItemPosition]
                send("RFCODESEND $proto $c $t $r ${freqMhz()}")
            } wt 1f,
            btn("Hold") {
                val c = codeField.str(); if (c.isEmpty()) { log("No code"); return@btn }
                val proto = protoSpinner.selectedItem as String
                val t = txTField.str().ifEmpty { "350" }
                val r = REPS_OPTS[repsSpinner.selectedItemPosition]
                send("RFCODESEND $proto $c $t $r ${freqMhz()} ${HOLD_VALS[holdSpin.selectedItemPosition]}")
            } wt 1f,
            chip("for"), holdSpin wt 1f
        ))
        addView(hrow(btn("Decode buf", "RFDECODE") wt 1f, btn("TX help", "RFTX") wt 1f))

        addView(divider())
        addView(sectionLabel("RF Logger"))
        addView(hrow(
            btn("Log ON",   "RFLOG ON")     wt 1f,
            btn("Log OFF",  "RFLOG OFF")    wt 1f,
            btn("Read",     "RFLOGREAD")    wt 1f,
            btn("Clear",    "RFLOGCLEAR")   wt 1f
        ))
        addView(hrow(
            btn("Replay last",    "RFLOGPLAY 0")   wt 1f,
            btn("Replay last 5s", "RFLOGPLAY 0 5") wt 1f
        ))
    }

    // ── Tools (scanner / FA / presets / files / scripts) ──────────────────
    @SuppressLint("SetTextI18n")
    private fun buildToolsPanel() = panel {
        addView(sectionLabel("Frequency Scanner"))
        val SCAN_LABELS = arrayOf("433–434 MHz","315–316 MHz","868–869 MHz","915–916 MHz","315–928 MHz")
        val SCAN_ARGS   = arrayOf("433.0 434.0 50","315.0 316.0 50","868.0 869.0 50",
                                  "915.0 916.0 50","315.0 928.0 1000")
        val scanRangeSpin = spin(SCAN_LABELS)
        addView(hrow(scanRangeSpin wt 3f,
            btn("Scan") { scanChart.clear(); send("RFSCAN ${SCAN_ARGS[scanRangeSpin.selectedItemPosition]}") } wt 1f
        ))
        scanChart = SpectrumChartView(this@MainActivity).apply {
            layoutParams = LinearLayout.LayoutParams(MATCH, dp(120))
            background = roundRect(Color.parseColor("#010409"), dp(6))
        }
        addView(scanChart)

        addView(divider())
        addView(sectionLabel("Frequency Analyzer"))
        val faCenterF = field("Center MHz", InputType.TYPE_CLASS_NUMBER or InputType.TYPE_NUMBER_FLAG_DECIMAL).apply { hint = "433.92" }
        val faStepF   = field("Step kHz",   InputType.TYPE_CLASS_NUMBER).apply { hint = "50" }
        addView(hrow(chip("Center"), faCenterF wt 2f, chip("Step kHz"), faStepF wt 1f))
        addView(hrow(
            primaryBtn("FA start") {
                var cmd = "RFFAN START"
                val c = faCenterF.str(); val s = faStepF.str()
                if (c.isNotEmpty()) cmd += " $c"; if (s.isNotEmpty()) cmd += " $s"
                faChart.clear(); send(cmd)
            } wt 1f,
            btn("FA+BLE") {
                var cmd = "RFFAN START"
                val c = faCenterF.str(); val s = faStepF.str()
                if (c.isNotEmpty()) cmd += " $c"; if (s.isNotEmpty()) cmd += " $s"
                faChart.clear(); send("$cmd BLE")
            } wt 1f,
            btn("FA stop", "RFFAN STOP") wt 1f
        ))
        faChart = SpectrumChartView(this@MainActivity).apply {
            layoutParams = LinearLayout.LayoutParams(MATCH, dp(140))
            background = roundRect(Color.parseColor("#010409"), dp(6))
        }
        addView(faChart)

        addView(divider())
        addView(sectionLabel("CC1101 Modulation Preset"))
        val CC_LABELS = arrayOf(
            "OOK 650 kHz  – 433 MHz remotes",
            "OOK 270 kHz  – narrow OOK",
            "2-FSK 9.6 kbps – digital",
            "2-FSK 2.4 kbps – slow serial",
            "GFSK 9.99 kbps – weather sensors",
            "POCSAG         – pager receive mode"
        )
        val CC_NAMES = arrayOf("OOK650","OOK270","FSK9K6","FSK2K4","GFSK9K9","POCSAG")
        val presetSpin = spin(CC_LABELS)
        addView(presetSpin)
        addView(hrow(
            primaryBtn("Apply preset") { send("RFPRESET ${CC_NAMES[presetSpin.selectedItemPosition]}") } wt 1f,
            btn("List presets", "RFPRESET") wt 1f
        ))

        addView(divider())
        addView(sectionLabel("Device Files (.sub / .ook)"))
        addView(hrow(
            btn("List files") { collectingFileList = true; fileBrowser.removeAllViews(); send("RFLS") } wt 1f
        ))
        fileBrowser = LinearLayout(this@MainActivity).apply { orientation = LinearLayout.VERTICAL }
        addView(fileBrowser)

        addView(divider())
        addView(sectionLabel("Device Scripts (.scr)"))
        scrFiles = LinearLayout(this@MainActivity).apply { orientation = LinearLayout.VERTICAL }
        val scrNameField = field("script name", InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS)
        addView(hrow(
            btn("List") { collectingScriptList = true; scrFiles.removeAllViews(); send("SCRIPT LIST") } wt 1f,
            btn("Stop",   "SCRIPT STOP")   wt 1f,
            btn("Status", "SCRIPT STATUS") wt 1f
        ))
        addView(hrow(chip("Name"), scrNameField wt 2f,
            primaryBtn("Run") {
                val n = scrNameField.str(); if (n.isEmpty()) { log("Enter script name"); return@primaryBtn }
                scrOut.text = ""; send("SCRIPT RUN $n")
            } wt 1f
        ))
        addView(scrFiles)
        scrOut = TextView(this@MainActivity).apply {
            text = ""; setTextColor(Color.parseColor("#e3b341")); textSize = 11f
            typeface = Typeface.MONOSPACE; setPadding(dp(8), dp(4), dp(8), dp(4))
        }
        addView(scrOut)

        addView(divider())
        addView(sectionLabel("Rolling-code Gimmick Replay"))
        addView(TextView(this@MainActivity).apply {
            text = "Capture a remote far from the target (RF Raw Capture panel), walk back " +
                   "in range, then tap below. One radio, no jamming step — this is NOT " +
                   "RollJam, and a real rolling-code receiver will almost certainly reject " +
                   "the stale code. Novelty only."
            setTextColor(Color.parseColor("#8b949e")); textSize = 11f
            setPadding(dp(8), dp(2), dp(8), dp(6))
        })
        addView(hrow(btn("Gimmick replay", "RFROLLREPLAY") wt 1f))

        addView(divider())
        addView(sectionLabel("Fixed-code Bruteforce"))
        val bruteProtoField = field("Protocol (e.g. CAME)", InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS)
        val bruteBitsField  = field("Bits (e.g. 12)", InputType.TYPE_CLASS_NUMBER)
        addView(hrow(chip("Proto"), bruteProtoField wt 2f, chip("Bits"), bruteBitsField wt 1f))
        addView(hrow(
            primaryBtn("Start (full range)") {
                val p = bruteProtoField.str(); val b = bruteBitsField.str()
                if (p.isEmpty() || b.isEmpty()) { log("Enter protocol and bits"); return@primaryBtn }
                send("RFBRUTE START $p $b")
            } wt 1f,
            btn("Stop",   "RFBRUTE STOP")   wt 1f,
            btn("Status", "RFBRUTE STATUS") wt 1f
        ))
        addView(hrow(
            btn("De Bruijn (fast, same keyspace)") {
                val p = bruteProtoField.str(); val b = bruteBitsField.str()
                if (p.isEmpty() || b.isEmpty()) { log("Enter protocol and bits"); return@btn }
                send("RFBRUTE DEBRUIJN $p $b")
            } wt 1f
        ))
        addView(TextView(this@MainActivity).apply {
            text = "De Bruijn streams one continuous transmission covering every code in " +
                   "the bit range, far fewer bits than framing each code separately — only " +
                   "works on receivers that compare a continuously-shifting bit window " +
                   "rather than requiring a fresh sync pulse per code."
            setTextColor(Color.parseColor("#8b949e")); textSize = 11f
            setPadding(dp(8), dp(2), dp(8), dp(6))
        })

        addView(divider())
        addView(sectionLabel("rfcat-compatible Bridge"))
        addView(hrow(
            btn("RFCAT ON",  "RFCAT ON")     wt 1f,
            btn("RFCAT OFF", "RFCAT OFF")    wt 1f,
            btn("Status",    "RFCAT STATUS") wt 1f
        ))

        addView(divider())
        addView(sectionLabel("Buzzer"))
        val buzzFreqField = field("Hz", InputType.TYPE_CLASS_NUMBER).apply { hint = "2700" }
        val buzzMsField   = field("ms", InputType.TYPE_CLASS_NUMBER).apply { hint = "150" }
        addView(hrow(
            btn("Test chirp", "BUZZER TEST") wt 1f,
            chip("Hz"), buzzFreqField wt 1f, chip("ms"), buzzMsField wt 1f,
            btn("Beep") {
                val f = buzzFreqField.str().ifEmpty { "2700" }
                val m = buzzMsField.str()
                send(if (m.isNotEmpty()) "BUZZER BEEP $f $m" else "BUZZER BEEP $f")
            } wt 1f,
            btn("Off", "BUZZER OFF") wt 1f
        ))

        addView(divider())
        addView(sectionLabel("RF Test-Signal Generator (SDR testing — NOT jamming)"))
        addView(TextView(this@MainActivity).apply {
            text = "For testing YOUR OWN SDR/receiver only. Never aim this at anyone else's " +
                   "equipment. Broadcasting RF energy is governed by your local spectrum " +
                   "regulator (e.g. FCC Part 15 in the US) — that's your responsibility, on " +
                   "your own hardware. Disabled in firmware unless built with " +
                   "RF_TESTSIG_ENABLE=1."
            setTextColor(Color.parseColor("#f85149")); textSize = 11f
            setPadding(dp(8), dp(2), dp(8), dp(6))
        })
        val testsigPatternSpin = spin(arrayOf("CW (steady tone)", "CHIRP (swept tone)", "NOISE (random burst)"))
        val testsigSecsField = field("secs (max 5)", InputType.TYPE_CLASS_NUMBER).apply { hint = "2" }
        addView(hrow(testsigPatternSpin wt 2f, chip("Secs"), testsigSecsField wt 1f))
        addView(hrow(
            btn("Run (confirms)") {
                val pat = arrayOf("CW", "CHIRP", "NOISE")[testsigPatternSpin.selectedItemPosition]
                val secs = testsigSecsField.str().ifEmpty { "2" }
                android.app.AlertDialog.Builder(this@MainActivity)
                    .setTitle("Transmit $pat test waveform?")
                    .setMessage("For $secs s, for testing your own SDR/receiver only — never " +
                                "anyone else's equipment. Broadcasting RF energy is subject to " +
                                "your local regulations. Continue?")
                    .setPositiveButton("Transmit") { _, _ -> send("RFTESTSIG $pat $secs CONFIRM") }
                    .setNegativeButton("Cancel", null).show()
            } wt 1f
        ))

        addView(divider())
        addView(sectionLabel("Settings"))
        addView(hrow(
            btn("My RIC…") { promptNum("Own RIC (0–2097151)") { send("MYRIC $it") } } wt 1f,
            btn("Sleep ON",  "SLEEP ON")  wt 1f,
            btn("Sleep OFF", "SLEEP OFF") wt 1f
        ))
    }

    // ======================================================================
    // Helper builders
    // ======================================================================

    private val MATCH = ViewGroup.LayoutParams.MATCH_PARENT

    private fun dp(n: Int) = (n * resources.displayMetrics.density).toInt()

    private fun roundRect(color: Int, radiusPx: Int) = GradientDrawable().apply {
        setColor(color); cornerRadius = radiusPx.toFloat()
    }

    private fun circle(color: Int) = GradientDrawable().apply {
        shape = GradientDrawable.OVAL; setColor(color)
    }

    private fun cardBg() = GradientDrawable().apply {
        setColor(Color.parseColor("#161b22"))
        cornerRadius = dp(6).toFloat()
        setStroke(dp(1), Color.parseColor("#30363d"))
    }

    private fun sectionLabel(text: String) = TextView(this).apply {
        this.text = text; textSize = 12f
        setTextColor(Color.parseColor("#8b949e"))
        setPadding(0, dp(14), 0, dp(4))
    }

    private fun divider() = View(this).apply {
        layoutParams = LinearLayout.LayoutParams(MATCH, dp(1)).also { it.topMargin = dp(10); it.bottomMargin = dp(2) }
        setBackgroundColor(Color.parseColor("#21262d"))
    }

    private fun spacer(h: Int = dp(8)) = View(this).apply {
        layoutParams = LinearLayout.LayoutParams(1, h)
    }

    /** Small label chip: used as inline field labels. */
    private fun chip(text: String) = TextView(this).apply {
        this.text = text; textSize = 11f; setPadding(dp(2), 0, dp(6), 0)
        setTextColor(Color.parseColor("#8b949e"))
        layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT)
    }

    private fun spin(items: Array<String>) = Spinner(this).apply {
        adapter = ArrayAdapter(this@MainActivity, android.R.layout.simple_spinner_dropdown_item, items)
    }

    private fun field(hint: String, type: Int = InputType.TYPE_CLASS_TEXT) = EditText(this).apply {
        this.hint = hint; inputType = type
        setTextColor(Color.WHITE); setHintTextColor(Color.parseColor("#555555"))
        background = roundRect(Color.parseColor("#161b22"), dp(6))
        setPadding(dp(10), dp(10), dp(10), dp(10))
    }

    private fun hrow(vararg views: View): LinearLayout {
        val l = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            layoutParams = LinearLayout.LayoutParams(MATCH, ViewGroup.LayoutParams.WRAP_CONTENT).also { it.topMargin = dp(4) }
        }
        views.forEach { l.addView(it) }
        return l
    }

    private infix fun View.wt(w: Float): View {
        layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, w)
        return this
    }
    private infix fun Spinner.wt(w: Float): Spinner {
        layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, w)
        return this
    }

    /** Secondary button — dark fill. Added to actionButtons (enabled on connect). */
    private fun btn(label: String, action: () -> Unit): Button {
        val b = Button(this).apply {
            text = label; isEnabled = false; textSize = 12f
            setPadding(dp(4), dp(2), dp(4), dp(2))
            background = roundRect(Color.parseColor("#21262d"), dp(6))
            setTextColor(Color.parseColor("#c9d1d9"))
            setOnClickListener { action() }
        }
        actionButtons.add(b); return b
    }

    /** Secondary button for a fixed command. */
    private fun btn(label: String, cmd: String) = btn(label) { send(cmd) }

    /** Primary button — accent green fill. Added to actionButtons. */
    private fun primaryBtn(label: String, action: () -> Unit): Button {
        val b = Button(this).apply {
            text = label; isEnabled = false; textSize = 12f
            setPadding(dp(4), dp(2), dp(4), dp(2))
            background = roundRect(Color.parseColor("#1a4731"), dp(6))
            setTextColor(Color.parseColor("#3fb950"))
            setOnClickListener { action() }
        }
        actionButtons.add(b); return b
    }

    private fun freqMhz(): String {
        val sel = freqSpinner.selectedItem as String
        return if (sel.startsWith("Custom")) freqCustomField.str()
               else sel.substringBefore(" ")
    }

    private fun setProtoSpinner(proto: String) {
        @Suppress("UNCHECKED_CAST")
        val idx = (protoSpinner.adapter as ArrayAdapter<String>).getPosition(proto.uppercase())
        if (idx >= 0) protoSpinner.setSelection(idx)
    }

    private fun promptNum(hint: String, onOk: (String) -> Unit) {
        val input = EditText(this).apply { this.hint = hint; inputType = InputType.TYPE_CLASS_NUMBER }
        android.app.AlertDialog.Builder(this)
            .setTitle(hint).setView(input)
            .setPositiveButton("OK") { _, _ -> val v = input.text.toString().trim(); if (v.isNotEmpty()) onOk(v) }
            .setNegativeButton("Cancel", null).show()
    }

    private fun EditText.str() = text.toString().trim()

    // ======================================================================
    // Hunt table rendering
    // ======================================================================

    private fun refreshHuntTable() = runOnUiThread {
        huntTable.removeAllViews()
        huntCodes.values.sortedByDescending { it.hits }.forEach { e ->
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                setPadding(dp(10), dp(8), dp(8), dp(8))
                background = cardBg()
                val lp = LinearLayout.LayoutParams(MATCH, ViewGroup.LayoutParams.WRAP_CONTENT)
                lp.topMargin = dp(3); layoutParams = lp
            }
            val info = TextView(this).apply {
                text = "${e.proto}  ${e.code}\n×${e.hits}  T=${e.pulseUs}µs"
                setTextColor(Color.parseColor("#c9d1d9")); textSize = 11f; typeface = Typeface.MONOSPACE
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }
            val replayBtn = Button(this).apply {
                text = "▶ Replay"; textSize = 10f; setPadding(dp(8), dp(4), dp(8), dp(4))
                background = roundRect(Color.parseColor("#21262d"), dp(6))
                setTextColor(Color.parseColor("#3fb950"))
                setOnClickListener { send("RFCODESEND ${e.proto} ${e.code}") }
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT)
            }
            row.addView(info); row.addView(replayBtn)
            huntTable.addView(row)
        }
    }

    // ======================================================================
    // File browser row
    // ======================================================================

    private fun addFileBrowserRow(filename: String) = runOnUiThread {
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(dp(8), dp(6), dp(8), dp(6))
            background = cardBg()
            val lp = LinearLayout.LayoutParams(MATCH, ViewGroup.LayoutParams.WRAP_CONTENT)
            lp.topMargin = dp(2); layoutParams = lp
        }
        val name = TextView(this).apply {
            text = filename; setTextColor(Color.parseColor("#c9d1d9"))
            typeface = Typeface.MONOSPACE; textSize = 11f
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 2f)
        }
        fun mkBtn(label: String, bgColor: String, fgColor: String, action: () -> Unit) = Button(this).apply {
            text = label; setPadding(dp(6), dp(2), dp(6), dp(2)); textSize = 10f
            background = roundRect(Color.parseColor(bgColor), dp(5))
            setTextColor(Color.parseColor(fgColor))
            setOnClickListener { action() }
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).also { it.marginStart = dp(4) }
        }
        val loadBtn = mkBtn("Load", "#1a4731", "#3fb950") { send("RFLOAD $filename"); log("> RFLOAD $filename") }
        val getBtn  = mkBtn("Get",  "#21262d", "#c9d1d9") { subfileCapture.clear(); subfileName = filename; capturingSubfile = false; send("RFGET $filename") }
        val delBtn  = mkBtn("Del",  "#3d1515", "#f85149") { send("RFRM $filename"); runOnUiThread { fileBrowser.removeView(row) } }
        row.addView(name); row.addView(loadBtn); row.addView(getBtn); row.addView(delBtn)
        fileBrowser.addView(row)
    }

    private fun addScriptRow(filename: String) = runOnUiThread {
        val name = filename.removeSuffix(".scr")
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(dp(8), dp(6), dp(8), dp(6))
            background = cardBg()
            val lp = LinearLayout.LayoutParams(MATCH, ViewGroup.LayoutParams.WRAP_CONTENT)
            lp.topMargin = dp(2); layoutParams = lp
        }
        val label = TextView(this).apply {
            text = filename; setTextColor(Color.parseColor("#c9d1d9")); typeface = Typeface.MONOSPACE; textSize = 11f
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        val runBtn = Button(this).apply {
            text = "▶ Run"; textSize = 10f; setPadding(dp(8), dp(2), dp(8), dp(2))
            background = roundRect(Color.parseColor("#1a4731"), dp(5))
            setTextColor(Color.parseColor("#3fb950"))
            setOnClickListener { scrOut.text = ""; send("SCRIPT RUN $name") }
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).also { it.marginStart = dp(6) }
        }
        row.addView(label); row.addView(runBtn)
        scrFiles.addView(row)
    }

    // ======================================================================
    // Logging
    // ======================================================================

    private fun log(line: String) = runOnUiThread {
        logView.append("$line\n")
        logScroll.post { logScroll.fullScroll(ScrollView.FOCUS_DOWN) }
    }

    // ======================================================================
    // BLE line handler
    // ======================================================================

    private fun handleLine(line: String) {
        // ── Frequency Analyzer data ────────────────────────────────────────
        FA_LINE_RE.matchEntire(line)?.let { m ->
            faChart.update(m.groupValues[1].toFloat(), m.groupValues[2].toInt()); return
        }
        // ── Scanner data ───────────────────────────────────────────────────
        SCAN_LINE_RE.matchEntire(line)?.let { m ->
            scanChart.update(m.groupValues[1].toFloat(), m.groupValues[2].toInt()); return
        }
        // ── SUBFILE download ───────────────────────────────────────────────
        if (line.startsWith("SUBFILE START")) {
            subfileName = line.substringAfter("START").trim()
            subfileCapture.clear(); capturingSubfile = true; return
        }
        if (line == "SUBFILE END") {
            capturingSubfile = false; log("[Downloaded $subfileName: ${subfileCapture.length} chars]"); return
        }
        if (capturingSubfile) { subfileCapture.append(line).append('\n'); return }
        // ── Script output ──────────────────────────────────────────────────
        if (line.startsWith("SCRIPT:") || line.startsWith("SCRIPT ")) {
            runOnUiThread { scrOut.append("$line\n") }; log(line); return
        }
        // ── Script file list ───────────────────────────────────────────────
        if (collectingScriptList && line.endsWith(".scr")) {
            addScriptRow(line.trim()); return
        }
        // ── RFHUNT protocol lines ──────────────────────────────────────────
        if (line.startsWith("RFHUNT ")) {
            handleHuntLine(line); log(line); return
        }
        // ── RFWAIT RSSI progress ───────────────────────────────────────────
        RSSI_RE.find(line)?.let { m ->
            val dbm = m.groupValues[1].toInt()
            val pct = ((dbm + 110).coerceIn(0, 90) * 100 / 90)
            val fillColor = when {
                pct > 60 -> Color.parseColor("#3fb950")
                pct > 30 -> Color.parseColor("#d29922")
                else      -> Color.parseColor("#f85149")
            }
            runOnUiThread {
                val params = sgzRssiFill.layoutParams as FrameLayout.LayoutParams
                params.width = (sgzRssiFill.parent as FrameLayout).width * pct / 100
                sgzRssiFill.layoutParams = params
                (sgzRssiFill.background as? GradientDrawable)?.setColor(fillColor)
                sgzInfo.text = "Waiting for signal…  RSSI $dbm dBm"
            }
            return
        }
        // ── RFWAIT signal / timeout ────────────────────────────────────────
        if (line.startsWith("RFWAIT SIGNAL")) { runOnUiThread { sgzInfo.text = "Signal detected! Capturing…" }; log(line); return }
        if (line.startsWith("RFWAIT TIMEOUT")) { runOnUiThread { sgzInfo.text = "Timeout — no signal." }; log(line); return }
        // ── RFS streaming (SubGHz Live feed) ──────────────────────────────
        if (line.startsWith("RFS ")) {
            val parts = line.substringAfter("RFS ").trim().split(' ')
            val nums = parts.mapNotNull { it.toIntOrNull() }.filter { it > 0 }
            if (nums.isNotEmpty()) {
                synchronized(sgzBuf) {
                    sgzBuf.addAll(nums)
                    if (sgzBuf.size > 2000) sgzBuf.subList(0, sgzBuf.size - 2000).clear()
                }
                runOnUiThread {
                    sgzWave.postInvalidate()
                    sgzInfo.text = "Streaming  (${sgzBuf.size} pulses)"
                }
            }
            return
        }
        // ── File list ──────────────────────────────────────────────────────
        if (collectingFileList && (line.endsWith(".sub") || line.endsWith(".ook"))) {
            addFileBrowserRow(line.trim()); return
        }
        if (line == "OK" || line.startsWith("OK ")) {
            collectingFileList = false; collectingScriptList = false
        }
        // ── Sensor decode ──────────────────────────────────────────────────
        SENSOR_RE.matchEntire(line)?.let {
            runOnUiThread { sensorCard.text = line; sensorCard.visibility = View.VISIBLE }
            log(line); return
        }
        // ── Auto-decode ────────────────────────────────────────────────────
        AUTO_RE.matchEntire(line)?.let { m ->
            lastProtocol = m.groupValues[1]
            runOnUiThread { setProtoSpinner(m.groupValues[1]); codeField.setText(m.groupValues[2]) }
            log(line); return
        }
        // ── Fixed-code decode ──────────────────────────────────────────────
        DECODE_RE.find(line)?.let { m ->
            lastProtocol = m.groupValues[1]
            runOnUiThread {
                setProtoSpinner(m.groupValues[1])
                codeField.setText(m.groupValues[2])
                txTField.setText(m.groupValues[3])
            }
        }
        log(line)
    }

    private fun handleHuntLine(line: String) {
        HUNT_NEW_RE.find(line)?.let { m ->
            val proto = m.groupValues[1]; val code = m.groupValues[2]
            val pulseUs = m.groupValues[3].toIntOrNull() ?: 0
            val hits = m.groupValues[4].toIntOrNull() ?: 1
            val key = "$proto:$code"
            val existing = huntCodes[key]
            if (existing != null) {
                existing.hits = hits.coerceAtLeast(existing.hits + 1)
                if (pulseUs > 0) existing.pulseUs.also { } // keep existing pulse
            } else {
                huntCodes[key] = HuntEntry(proto, code, hits, pulseUs)
            }
            refreshHuntTable()
        }
    }

    // ======================================================================
    // Connection
    // ======================================================================

    private fun setConnected(on: Boolean) = runOnUiThread {
        statusLabel.text = if (on) "H2 Pager  ·  connected" else "H2 Pager  ·  disconnected"
        (statusDot.background as? GradientDrawable)?.setColor(
            Color.parseColor(if (on) "#3fb950" else "#f85149"))
        connectBtn.text = if (on) "Disconnect" else "Connect"
        actionButtons.forEach { it.isEnabled = on }
    }

    private fun ensurePermissions() {
        val needed = mutableListOf<String>()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            needed += Manifest.permission.BLUETOOTH_SCAN
            needed += Manifest.permission.BLUETOOTH_CONNECT
        } else needed += Manifest.permission.ACCESS_FINE_LOCATION
        val missing = needed.filter { ContextCompat.checkSelfPermission(this, it) != PackageManager.PERMISSION_GRANTED }
        if (missing.isNotEmpty()) permLauncher.launch(missing.toTypedArray())
    }

    private fun hasConnectPermission() = Build.VERSION.SDK_INT < Build.VERSION_CODES.S ||
        ActivityCompat.checkSelfPermission(this, Manifest.permission.BLUETOOTH_CONNECT) == PackageManager.PERMISSION_GRANTED

    @SuppressLint("MissingPermission")
    private fun onConnectClicked() {
        if (gatt != null) { gatt?.disconnect(); return }
        ensurePermissions(); startScan()
    }

    @SuppressLint("MissingPermission")
    private fun startScan() {
        val mgr = getSystemService(Context.BLUETOOTH_SERVICE) as android.bluetooth.BluetoothManager
        val adapter = mgr.adapter ?: run { log("No BT adapter"); return }
        if (!adapter.isEnabled) { log("BT is off"); return }
        if (scanning) return
        scanning = true
        scanner = adapter.bluetoothLeScanner
        val filters = listOf(ScanFilter.Builder().setServiceUuid(android.os.ParcelUuid(SERVICE_UUID)).build())
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        log("Scanning for H2 Pager…")
        scanner?.startScan(filters, settings, scanCallback)
        logView.postDelayed({ stopScan() }, 10_000)
    }

    @SuppressLint("MissingPermission")
    private fun stopScan() { if (!scanning) return; scanning = false; scanner?.stopScan(scanCallback) }

    private val scanCallback = object : ScanCallback() {
        @SuppressLint("MissingPermission")
        override fun onScanResult(callbackType: Int, r: ScanResult) {
            stopScan(); log("Found ${r.device.name ?: r.device.address}, connecting…"); connectTo(r.device)
        }
        override fun onScanFailed(e: Int) { scanning = false; log("Scan failed ($e)") }
    }

    @SuppressLint("MissingPermission")
    private fun connectTo(device: BluetoothDevice) {
        gatt = device.connectGatt(this, false, gattCallback, BluetoothDevice.TRANSPORT_LE)
    }

    @Suppress("DEPRECATION")
    private val gattCallback = object : BluetoothGattCallback() {
        @SuppressLint("MissingPermission")
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, state: Int) {
            when (state) {
                BluetoothProfile.STATE_CONNECTED    -> { log("Link up, discovering services…"); g.requestMtu(185) }
                BluetoothProfile.STATE_DISCONNECTED -> {
                    log("Disconnected. Will retry…")
                    rxChar = null; txChar = null
                    gatt?.close(); gatt = null; setConnected(false)
                    logView.postDelayed({ if (gatt == null) startScan() }, 1500)
                }
            }
        }

        @SuppressLint("MissingPermission")
        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) { g.discoverServices() }

        @SuppressLint("MissingPermission")
        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            val svc = g.getService(SERVICE_UUID) ?: run { log("Pager service not found."); return }
            rxChar = svc.getCharacteristic(RX_UUID)
            txChar = svc.getCharacteristic(TX_UUID)
            txChar?.let { tx ->
                g.setCharacteristicNotification(tx, true)
                tx.getDescriptor(CCCD_UUID)?.let { d ->
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU)
                        g.writeDescriptor(d, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE)
                    else {
                        @Suppress("DEPRECATION") d.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                        @Suppress("DEPRECATION") g.writeDescriptor(d)
                    }
                }
            }
            log("Connected! Log tab shows raw output."); setConnected(true)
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
            if (line.isNotEmpty()) handleLine(line)
        }
    }

    private fun send(cmd: String) {
        if (rxChar == null || gatt == null) { log("Not connected."); return }
        log("> $cmd")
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

    override fun onDestroy() {
        super.onDestroy()
        if (hasConnectPermission()) { gatt?.disconnect(); gatt?.close() }
    }
}
