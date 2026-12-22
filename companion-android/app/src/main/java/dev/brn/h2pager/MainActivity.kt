package dev.brn.h2pager

import android.Manifest
import android.annotation.SuppressLint
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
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
import androidx.core.content.ContextCompat
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import java.util.UUID

class MainActivity : AppCompatActivity() {

    companion object {
        private const val TAG = "H2Pager"
        val SERVICE_UUID: UUID = UUID.fromString("6e400001-b5a3-f393-e0a9-e50e24dcca9e")
        val RX_UUID: UUID      = UUID.fromString("6e400002-b5a3-f393-e0a9-e50e24dcca9e")
        val TX_UUID: UUID      = UUID.fromString("6e400003-b5a3-f393-e0a9-e50e24dcca9e")
        val CCCD_UUID: UUID    = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
        // Music-mode side channels (see docs/AUDIO.md)
        val AUDIO_IN_UUID: UUID  = UUID.fromString("6e400004-b5a3-f393-e0a9-e50e24dcca9e")
        val AUDIO_OUT_UUID: UUID = UUID.fromString("6e400005-b5a3-f393-e0a9-e50e24dcca9e")

        // Tab order: everyday tools first, the raw log last.
        val TABS = listOf("Pager", "SubGHz", "Capture", "Music", "Tools", "Log")
        val LOG_TAB = TABS.indexOf("Log")

        private val FA_LINE_RE   = Regex("""^FA ([\d.]+) (-?\d+)$""")
        private val SCAN_LINE_RE = Regex("""^([\d.]+) (-?\d+)$""")
        private val DECODE_RE    = Regex("""^([A-Z0-9\-]+) ([0-9A-Fa-f]+) T=(\d+) REPEATS=(\d+)""")
        private val SENSOR_RE    = Regex("""^SENSOR ([A-Z0-9\-]+) (.+)$""")
        private val AUTO_RE      = Regex("""^AUTO(?:-SAVED)? ([A-Z0-9\-]+) ([0-9A-Fa-f]+)""")
        private val HUNT_NEW_RE  = Regex("""^RFHUNT (?:NEW|HIT|UPDATE|R) (\S+) CODE=([0-9A-Fa-f]+)(?:\s+T=(\d+)us)?(?:\s+HITS=(\d+))?(?:.*?RSSI=(-?\d+))?""")
        private val FILE_CHANGED_RE = Regex("""^OK (SAVED|DELETED) (\S+)""")
        private val STATUS_RE    = Regex("""^FREQ ([\d.]+) MHZ MYRIC (\d+) FILTER (ALL|MY) BAUD (\d+) HIST (\d+)(?: BAT (\d+)%)?""")
        private val HIST_RE      = Regex("""^H(\d+) (\d+) (.*)$""")
        private val RICS_RE      = Regex("""^(\d+) (.+)$""")
        private val PRESET_RE    = Regex("""^OK PRESET (\S+)""")
        private val RFCAP_RE     = Regex("""^RFCAP (\d+) (\d+)$""")
        private val RSSI_RE      = Regex("""^RFS WAIT RSSI=(-?\d+)""")
    }

    // ── BLE state (see BleLink.kt) ────────────────────────────────────────
    // ── SubGHz / hunt state ────────────────────────────────────────────────
    // internal, not private: read/written from Panels.kt and UiDsl.kt
    // extension functions, which (being in separate files) can't see
    // private members of this class -- see the split note above onCreate.
    internal val sgzBuf = mutableListOf<Int>()
    internal data class HuntEntry(val proto: String, val code: String, var hits: Int, var pulseUs: Int,
                                  var lastHeard: Long = 0L, var rssi: Int? = null)
    internal val huntCodes = mutableMapOf<String, HuntEntry>()
    internal var huntSortMode = 0              // 0 = most hits, 1 = strongest RSSI, 2 = last-heard
    internal var autoSaveCaptures = false      // auto-write streamed captures to phone storage
    internal var captureFreqHz = 433_920_000L  // freq of the last capture, for .sub export

    // ── Decode / file-browser state ────────────────────────────────────────
    internal var lastProtocol = "PRINCETON"
    internal var subfileCapture = StringBuilder()
    internal var subfileName = ""
    internal var capturingSubfile = false
    private var pendingEditFilename: String? = null
    internal var collectingFileList = false
    internal var collectingScriptList = false

    // ── UI refs ────────────────────────────────────────────────────────────
    internal lateinit var statusDot: View
    internal lateinit var statusLabel: TextView
    internal lateinit var nameField: EditText
    internal lateinit var pinInfo: TextView
    internal lateinit var connectBtn: Button
    internal lateinit var logView: TextView
    internal lateinit var logScroll: ScrollView
    // Compact echo of the latest log lines, shown on every tab but Log.
    internal lateinit var miniLog: TextView
    private val miniLines = ArrayDeque<String>()
    // pager
    internal lateinit var ricField: EditText
    internal lateinit var msgField: EditText
    internal lateinit var sensorCard: TextView
    internal lateinit var pagerInfo: TextView
    internal lateinit var histBox: LinearLayout
    internal lateinit var ricsBox: LinearLayout
    internal lateinit var presetSpinner: Spinner
    internal lateinit var txPowerSpinner: Spinner
    internal var collectingRics = false
    internal lateinit var faCenterField: EditText
    internal lateinit var faStepField: EditText
    internal val replyBoxes = mutableMapOf<String, ReplyBox>()
    private var activeReply: ReplyBox? = null
    // capture
    internal lateinit var codeField: EditText
    internal lateinit var txTField: EditText
    internal lateinit var freqSpinner: Spinner
    internal lateinit var freqCustomField: EditText
    internal lateinit var protoSpinner: Spinner
    internal lateinit var repsSpinner: Spinner
    // subghz
    internal lateinit var sgzWave: OokWaveformView
    internal lateinit var sgzInfo: TextView
    internal lateinit var sgzRssiFill: View
    internal lateinit var huntTable: LinearLayout
    // tools
    internal lateinit var faChart: SpectrumChartView
    internal lateinit var scanChart: SpectrumChartView
    internal lateinit var fileBrowser: LinearLayout
    internal lateinit var scrFiles: LinearLayout
    internal lateinit var scrOut: TextView
    // music
    internal lateinit var musicFiles: LinearLayout
    internal lateinit var recList: LinearLayout

    // ── Action buttons (enabled on connect) ───────────────────────────────
    internal val actionButtons = mutableListOf<Button>()

    // ── Tab state ─────────────────────────────────────────────────────────
    internal val tabButtons = mutableListOf<TextView>()
    internal val tabPanels  = mutableListOf<View>()
    internal var currentTab = -1

    private val serviceReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            if (intent.action != CompanionService.EVENT) return
            when (intent.getStringExtra(CompanionService.EXTRA_KIND)) {
                "log" -> intent.getStringExtra(CompanionService.EXTRA_TEXT)?.let(::log)
                "line" -> intent.getStringExtra(CompanionService.EXTRA_TEXT)?.let(::handleLine)
                "connected" -> setConnected(intent.getBooleanExtra(CompanionService.EXTRA_CONNECTED, false))
                CompanionService.KIND_DEVICES -> intent.getStringExtra(CompanionService.EXTRA_TEXT)?.let(::showPagerPicker)
            }
        }
    }

    // OokWaveformView / SpectrumChartView: see Charts.kt.

    // ── Permission launcher ────────────────────────────────────────────────
    private val permLauncher =
        registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { g ->
            if (g.values.all { it }) ensureGpsPermissions()
            else log("Bluetooth permissions denied.")
        }

    // Music mode: pick a song to stream live or convert+upload to the pager.
    internal var pickAudioForUpload = false
    internal val pickAudio =
        registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
            if (uri == null) return@registerForActivityResult
            runCatching { contentResolver.takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION) }
            if (pickAudioForUpload) {
                val base = (uri.lastPathSegment ?: "song").substringAfterLast('/').substringBeforeLast('.')
                    .replace(Regex("[^A-Za-z0-9_-]"), "_").take(24).ifEmpty { "song" }
                CompanionService.audio(this, "upload", uri, "$base.wav")
            } else CompanionService.audio(this, "file", uri)
        }
    /** Phone-output streaming: mic permission (capture needs it), then the
     *  system "start recording/casting" consent, then the service. */
    private val projectionLauncher =
        registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { r ->
            val d = r.data
            if (r.resultCode == RESULT_OK && d != null) CompanionService.capture(this, r.resultCode, d)
            else log("Phone-audio streaming cancelled.")
        }
    private val capturePermLauncher =
        registerForActivityResult(ActivityResultContracts.RequestPermission()) { ok ->
            if (ok) launchProjection() else log("Phone-audio capture needs the microphone permission.")
        }
    private fun launchProjection() {
        val mpm = getSystemService(MEDIA_PROJECTION_SERVICE) as android.media.projection.MediaProjectionManager
        projectionLauncher.launch(mpm.createScreenCaptureIntent())
    }
    internal fun streamPhoneAudio() {
        if (android.os.Build.VERSION.SDK_INT < android.os.Build.VERSION_CODES.Q) { log("Needs Android 10 or newer."); return }
        if (checkSelfPermission(android.Manifest.permission.RECORD_AUDIO) != android.content.pm.PackageManager.PERMISSION_GRANTED)
            capturePermLauncher.launch(android.Manifest.permission.RECORD_AUDIO)
        else launchProjection()
    }

    internal val micPermLauncher =
        registerForActivityResult(ActivityResultContracts.RequestPermission()) { ok ->
            if (ok) CompanionService.audio(this, "mic") else log("Microphone permission denied.")
        }

    private val gpsPermLauncher =
        registerForActivityResult(ActivityResultContracts.RequestMultiplePermissions()) { g ->
            if (g.values.any { it }) CompanionService.start(this)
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
            setPadding(dp(14), dp(10), dp(14), dp(10))
            setBackgroundColor(Color.parseColor("#161b22"))
            gravity = Gravity.CENTER_VERTICAL
        }
        statusDot = View(this).apply {
            layoutParams = LinearLayout.LayoutParams(dp(10), dp(10)).also { it.marginEnd = dp(8) }
            background = circle(Color.parseColor("#f85149"))
        }
        statusLabel = TextView(this).apply {
            text = "${pagerName()}  ·  disconnected"
            setOnLongClickListener { switchPager(); true }   // long-press = switch pager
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
        // Frequency + modulation mode live here, on every tab, instead of
        // being buried at the bottom of Capture / Tools.
        root.addView(buildRadioBar())

        // ── Content frame ──────────────────────────────────────────────────
        val contentFrame = FrameLayout(this).apply {
            layoutParams = LinearLayout.LayoutParams(MATCH, 0, 1f)
        }
        root.addView(contentFrame)

        // ── Mini log strip (latest responses, visible on non-Log tabs) ─────
        miniLog = TextView(this).apply {
            setTextColor(Color.parseColor("#8b949e")); textSize = 11f
            typeface = Typeface.MONOSPACE
            maxLines = 3; ellipsize = android.text.TextUtils.TruncateAt.END
            setPadding(dp(12), dp(6), dp(12), dp(6))
            setBackgroundColor(Color.parseColor("#0d1117"))
            visibility = View.GONE
            setOnClickListener { showTab(LOG_TAB) }
        }
        root.addView(miniLog)

        // ── Bottom tab bar ─────────────────────────────────────────────────
        val tabBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setBackgroundColor(Color.parseColor("#161b22"))
            setPadding(dp(4), dp(6), dp(4), dp(6))
        }
        TABS.forEachIndexed { idx, name ->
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
        tabPanels += buildPagerPanel()
        tabPanels += buildSubGhzPanel()
        tabPanels += buildCapturePanel()
        tabPanels += buildMusicPanel()
        tabPanels += buildToolsPanel()
        tabPanels += buildLogPanel()
        tabPanels.forEach { p -> p.visibility = View.GONE; contentFrame.addView(p) }

        // targetSdk 35+ enforces edge-to-edge (no opt-out) -- the window draws
        // behind the status/navigation bars unconditionally, so without this
        // the top status row and bottom tab bar would sit partly under them.
        ViewCompat.setOnApplyWindowInsetsListener(root) { _, insets ->
            val bars = insets.getInsets(WindowInsetsCompat.Type.systemBars())
            topBar.setPadding(dp(14), bars.top + dp(10), dp(14), dp(10))
            tabBar.setPadding(dp(4), dp(6), dp(4), bars.bottom + dp(6))
            insets
        }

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
        miniLog.visibility = if (idx == LOG_TAB || miniLines.isEmpty()) View.GONE else View.VISIBLE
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
    // Helper builders
    // ======================================================================

    // MATCH / dp / roundRect / circle / cardBg / sectionLabel / divider /
    // spacer / chip / spin / field / hrow / wt / btn / primaryBtn /
    // freqMhz / setProtoSpinner / promptNum / EditText.str(): see UiDsl.kt.

    // ======================================================================
    // Hunt table rendering
    // ======================================================================

    internal fun refreshHuntTable() = runOnUiThread {
        huntTable.removeAllViews()
        val sorted = when (huntSortMode) {
            2 -> huntCodes.values.sortedByDescending { it.lastHeard }
            1 -> huntCodes.values.sortedWith(
                    compareByDescending<HuntEntry> { it.rssi ?: Int.MIN_VALUE }.thenByDescending { it.hits })
            else -> huntCodes.values.sortedWith(
                    compareByDescending<HuntEntry> { it.hits }.thenByDescending { it.lastHeard })
        }
        sorted.forEach { e ->
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                setPadding(dp(10), dp(8), dp(8), dp(8))
                background = cardBg()
                // A single hit is most likely noise — dim it so repeated (real) codes stand out.
                alpha = if (e.hits <= 1) 0.45f else 1f
                val lp = LinearLayout.LayoutParams(MATCH, ViewGroup.LayoutParams.WRAP_CONTENT)
                lp.topMargin = dp(3); layoutParams = lp
            }
            val info = TextView(this).apply {
                val rssiStr = e.rssi?.let { "  ${it}dBm" } ?: ""
                text = "${e.proto}  ${e.code}\n×${e.hits}$rssiStr  T=${e.pulseUs}µs"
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
    // Capture auto-save to phone storage (.sub)
    // ======================================================================

    private fun maybeAutoSaveCapture() { if (autoSaveCaptures) saveCaptureToPhone(auto = true) }

    /** Writes the current streamed pulse buffer to a Flipper .sub file in the
     *  app's external files dir (no runtime permission needed). internal so the
     *  SubGHz panel's "Save to phone now" button can call it. */
    internal fun saveCaptureToPhone(auto: Boolean) {
        val pulses: List<Int>
        synchronized(sgzBuf) { pulses = sgzBuf.toList() }
        if (pulses.isEmpty()) { if (!auto) log("No capture data to save yet."); return }
        val sb = StringBuilder()
            .append("Filetype: Flipper SubGhz RAW File\n").append("Version: 1\n")
            .append("Frequency: $captureFreqHz\n")
            .append("Preset: FuriHalSubGhzPresetOok650Async\n").append("Protocol: RAW\n")
        var i = 0
        while (i < pulses.size) {
            val end = minOf(i + 80, pulses.size)
            sb.append("RAW_Data:")
            for (j in i until end) sb.append(' ').append(if ((j) % 2 == 0) pulses[j] else -pulses[j])
            sb.append('\n'); i = end
        }
        try {
            val f = java.io.File(getExternalFilesDir(null), "capture_${captureFreqHz}_${System.currentTimeMillis() / 1000}.sub")
            f.writeText(sb.toString())
            log("${if (auto) "Auto-saved" else "Saved"} capture (${pulses.size} pulses) → ${f.absolutePath}")
        } catch (e: Exception) {
            log("Capture save failed: ${e.message}")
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
        // .ook is a packed binary format -- only offer the text editor for
        // the Flipper-text .sub format (and anything else non-.ook).
        if (!filename.endsWith(".ook")) {
            val editBtn = mkBtn("Edit", "#21262d", "#58a6ff") { openEditor(filename) }
            row.addView(editBtn)
        }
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
        val editBtn = Button(this).apply {
            text = "Edit"; textSize = 10f; setPadding(dp(8), dp(2), dp(8), dp(2))
            background = roundRect(Color.parseColor("#21262d"), dp(5))
            setTextColor(Color.parseColor("#58a6ff"))
            setOnClickListener { openEditor(filename) }
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).also { it.marginStart = dp(6) }
        }
        row.addView(label); row.addView(runBtn); row.addView(editBtn)
        scrFiles.addView(row)
    }

    // ======================================================================
    // File/script editor (download via RFGET, re-upload via RFPUT)
    // ======================================================================

    /** Downloads [filename] via RFGET and opens it in the text editor once
     *  the transfer completes (see the SUBFILE END handling above). */
    private fun openEditor(filename: String) {
        pendingEditFilename = filename
        subfileCapture.clear(); subfileName = filename; capturingSubfile = false
        send("RFGET $filename")
    }

    /** Prompts for a new file name, then opens a blank editor for it;
     *  Save creates the file on the device via RFPUT. */
    internal fun newFileDialog(hint: String, defaultExt: String) {
        val input = EditText(this).apply { this.hint = hint; inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS }
        android.app.AlertDialog.Builder(this)
            .setTitle(hint).setView(input)
            .setPositiveButton("Next") { _, _ ->
                var n = input.text.toString().trim()
                if (n.isEmpty()) return@setPositiveButton
                if (!n.contains(".")) n += defaultExt
                showEditDialog(n, "")
            }
            .setNegativeButton("Cancel", null).show()
    }

    @SuppressLint("SetTextI18n")
    private fun showEditDialog(filename: String, initialText: String) {
        val input = EditText(this).apply {
            setText(initialText)
            typeface = Typeface.MONOSPACE; textSize = 12f
            setTextColor(Color.WHITE); setHintTextColor(Color.parseColor("#555555"))
            background = roundRect(Color.parseColor("#0d1117"), dp(6))
            setPadding(dp(10), dp(10), dp(10), dp(10))
            gravity = Gravity.TOP or Gravity.START
            isSingleLine = false
            minLines = 12
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE or
                        InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        }
        val scroller = ScrollView(this).apply {
            setPadding(dp(4), dp(4), dp(4), dp(4))
            addView(input)
        }
        android.app.AlertDialog.Builder(this)
            .setTitle("Edit $filename")
            .setView(scroller)
            .setPositiveButton("Save") { _, _ -> putFile(filename, input.text.toString()) }
            .setNegativeButton("Cancel", null)
            .show()
    }

    /** Uploads [text] to the device as [filename] via RFPUT, overwriting
     *  any existing file of that name -- this is also how an existing
     *  file/script gets edited (download with Edit, change it, Save). */
    private fun putFile(filename: String, text: String) {
        val lines = text.split("\n")
        log("> RFPUT $filename (${lines.size} lines)")
        send("RFPUT $filename")
        lines.forEach { send(it) }
        send("PUT END")
    }

    // ======================================================================
    // Logging
    // ======================================================================

    internal fun log(line: String) = runOnUiThread {
        logView.append("$line\n")
        miniLines.addLast(line); while (miniLines.size > 3) miniLines.removeFirst()
        miniLog.text = miniLines.joinToString("\n")
        if (currentTab != LOG_TAB) miniLog.visibility = View.VISIBLE
        logScroll.post { logScroll.fullScroll(ScrollView.FOCUS_DOWN) }
    }

    // ======================================================================
    // BLE line handler
    // ======================================================================

    private var regDialogOpen = false
    private val REG_RE = Regex("""ERR AUDIO REG (.+?) \| (.+?) \(AUDIO OVERRIDE""")

    /** Firmware refused an audio TX that breaks SK/EU SRD rules: warn, allow override. */
    private fun showRegWarning(reason: String, cmd: String) = runOnUiThread {
        val prefs = getSharedPreferences(CompanionService.PREFS, MODE_PRIVATE)
        // Remembered choice: the pager forgets its override on every restart,
        // so re-arm it silently and resend what the user pressed.
        if (prefs.getBoolean("reg_always", false)) {
            log("SRD warning ($reason): transmitting anyway (remembered; Music → Override off to ask again).")
            send("AUDIO OVERRIDE ON", silent = true); send("AUDIO $cmd", silent = true)
            return@runOnUiThread
        }
        if (regDialogOpen) return@runOnUiThread
        regDialogOpen = true
        val always = android.widget.CheckBox(this).apply {
            text = "Don't ask again (I have a licence / dummy load / I know the band)"
            setPadding(dp(8), dp(8), dp(8), dp(8))
        }
        val what = when {
            cmd == "STREAM VOICE" -> "voice from the phone microphone"
            cmd.startsWith("STREAM") -> "a song streamed from the phone"
            cmd.startsWith("TONE") -> "a test tone"
            else -> "music (" + cmd.removePrefix("PLAY ") + ")"
        }
        android.app.AlertDialog.Builder(this)
            .setTitle("⚠ Regulatory warning")
            .setMessage("$reason\n\nYou're about to transmit $what. Under the SK/EU SRD " +
                "general authorisation (VPR-02/2022) that isn't allowed with the current " +
                "frequency/power: voice is OK on 434.040–434.790 MHz at ≤10 mW, " +
                "and music/tones are excluded from all SRD bands.\n\n" +
                "Transmit anyway? Warnings stay off until you turn the override off or the pager restarts.")
            .setView(always)
            .setPositiveButton("Transmit anyway") { _, _ ->
                if (always.isChecked) prefs.edit().putBoolean("reg_always", true).apply()
                send("AUDIO OVERRIDE ON")
                send("AUDIO $cmd")                       // no second press needed
            }
            .setNegativeButton("Cancel") { _, _ ->
                if (cmd == "STREAM") CompanionService.audio(this, "stop")
            }
            .setOnDismissListener { regDialogOpen = false }
            .show()
    }

    private val TXPOWER_RE = Regex("""^(?:OK )?TXPOWER \+?(-?\d+)DBM""")
    private val NAME_RE = Regex("""^(?:OK )?NAME (.+?)(?: \(phone sees.*)?$""")

    /** Pager is in AUDIO RX (from its replies), for "Find carrier". */
    @Volatile internal var rxActive = false
    internal var musicModeSpin: android.widget.Spinner? = null
    private val AUDIO_MODE_RE = Regex("""^(?:OK )?AUDIO MODE[ =](NFM|WIDE|WFM)""")
    internal fun isListeningUi() = rxActive

    private fun handleLine(line: String) {
        AUDIO_MODE_RE.find(line)?.let { m ->
            val i = listOf("NFM", "WIDE", "WFM").indexOf(m.groupValues[1])
            musicModeSpin?.let { sp -> if (i >= 0 && sp.selectedItemPosition != i) sp.setSelection(i) }
        }
        if (line.startsWith("OK AUDIO RX ")) rxActive = true
        else if (line.startsWith("OK AUDIO STOP") || line.startsWith("OK AUDIO STREAM") ||
                 line.startsWith("OK AUDIO TONE") || line.startsWith("OK AUDIO PLAY")) rxActive = false
        TXPOWER_RE.find(line)?.let { m ->
            val i = TXPOWER_DBM.indexOf(m.groupValues[1].toInt())
            if (i >= 0) runOnUiThread { txPowerSpinner.setSelection(i) }
        }
        NAME_RE.find(line)?.let { m ->
            val n = m.groupValues[1]
            svcPrefs.edit().putString(CompanionService.PREF_NAME, n).apply()
            updateStatusLabel()
            runOnUiThread { if (::nameField.isInitialized && nameField.str().isEmpty()) nameField.setText(n) }
        }
        if (line.startsWith("PIN ") || line.startsWith("OK PIN ")) runOnUiThread {
            if (::pinInfo.isInitialized) pinInfo.text = "Pairing PIN: " + line.removePrefix("OK ").removePrefix("PIN ")
        }
        REG_RE.find(line)?.let { m -> showRegWarning(m.groupValues[1], m.groupValues[2]); log(line); return }
        // ── Replies shown where the user expects them (and filling fields) ──
        if (collectingRics) RICS_RE.matchEntire(line)?.let { m ->
            addRicRow(m.groupValues[1], m.groupValues[2]); log(line); return
        }
        if (line.startsWith("OK UPLOADED")) autoHandler.postDelayed({ refreshFiles() }, 300)
        FILE_CHANGED_RE.find(line)?.let { m ->
            val name = m.groupValues[2].lowercase()
            autoHandler.postDelayed({ if (name.endsWith(".scr")) refreshScripts() else refreshFiles() }, 300)
        }
        if (line == "OK CLEARED") autoHandler.postDelayed({ send("STATUS", silent = true) }, 300)
        STATUS_RE.find(line)?.let { m ->
            val bat = m.groupValues[6].let { if (it.isNotEmpty()) "  ·  BAT $it%" else "" }
            runOnUiThread {
                pagerInfo.text = "${m.groupValues[1]} MHz  ·  my RIC ${m.groupValues[2]}  ·  " +
                    "filter ${m.groupValues[3]}  ·  ${m.groupValues[4]} baud  ·  " +
                    "${m.groupValues[5]} stored$bat"
                pagerInfo.visibility = View.VISIBLE
                syncFrequency(m.groupValues[1])
                if (ricField.str().isEmpty() && m.groupValues[2] != "0") ricField.setText(m.groupValues[2])
            }
            reply(line); return
        }
        HIST_RE.matchEntire(line)?.let { m ->
            runOnUiThread {
                if (m.groupValues[1] == "0") histBox.removeAllViews()
                if (m.groupValues[1] == "0" && ricField.str().isEmpty()) ricField.setText(m.groupValues[2])
                histBox.addView(listRow("${m.groupValues[2]}  ${m.groupValues[3]}") {
                    ricField.setText(m.groupValues[2])
                })
            }
            log(line); return
        }
        if (line == "EMPTY") {
            runOnUiThread { histBox.removeAllViews(); histBox.addView(listRow("No stored pages") {}) }
        }
        PRESET_RE.find(line)?.let { m ->
            val idx = CC_PRESET_NAMES.indexOf(m.groupValues[1].uppercase())
            if (idx >= 0) runOnUiThread { presetSpinner.setSelection(idx) }
        }
        RFCAP_RE.matchEntire(line)?.let { m ->
            captureFreqHz = m.groupValues[2].toLongOrNull() ?: captureFreqHz
            val mhz = "%.3f".format(m.groupValues[2].toLong() / 1e6)
            runOnUiThread { sgzInfo.text = "Captured ${m.groupValues[1]} pulses @ $mhz MHz"; syncFrequency(mhz) }
        }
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
            capturingSubfile = false
            if (pendingEditFilename == subfileName) {
                pendingEditFilename = null
                val text = subfileCapture.toString()
                runOnUiThread { showEditDialog(subfileName, text) }
            } else {
                log("[Downloaded $subfileName: ${subfileCapture.length} chars]")
            }
            return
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
        if (line.startsWith("RFWAIT SIGNAL")) { runOnUiThread { sgzInfo.text = "Signal detected! Capturing…" }; reply(line); return }
        if (line.startsWith("RFWAIT TIMEOUT")) { runOnUiThread { sgzInfo.text = "Timeout — no signal." }; reply(line); return }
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
        // ── Stream finished: offer / auto-save the captured pulses ──────────
        if (line == "RFSTREAM OFF") {
            runOnUiThread { sgzInfo.text = "Stream stopped (${sgzBuf.size} pulses)" }
            maybeAutoSaveCapture(); reply(line); return
        }
        // ── File list ──────────────────────────────────────────────────────
        // RFLS prints "name size" per line; take the name token only.
        if (collectingFileList) {
            val fname = line.trim().substringBefore(' ')
            if (fname.endsWith(".sub") || fname.endsWith(".ook")) { addFileBrowserRow(fname); return }
            if (fname.endsWith(".wav") || fname.endsWith(".u8") || fname.endsWith(".rtttl")) {
                addMusicFileRow(fname); return
            }
        }
        if (line == "OK" || line.startsWith("OK ")) {
            collectingFileList = false; collectingScriptList = false
        }
        // ── Sensor decode ──────────────────────────────────────────────────
        SENSOR_RE.matchEntire(line)?.let {
            runOnUiThread { sensorCard.text = line; sensorCard.visibility = View.VISIBLE }
            reply(line); return
        }
        // ── Auto-decode ────────────────────────────────────────────────────
        AUTO_RE.matchEntire(line)?.let { m ->
            lastProtocol = m.groupValues[1]
            runOnUiThread { setProtoSpinner(m.groupValues[1]); codeField.setText(m.groupValues[2]) }
            reply(line); return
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
        reply(line)
    }

    /** Log the line and show it in the reply box of the last-used section. */
    private fun reply(line: String) {
        log(line)
        val b = activeReply ?: return
        runOnUiThread {
            b.lines.addLast(interpretReply(line)); while (b.lines.size > 12) b.lines.removeFirst()
            renderReply(b)
        }
    }

    private fun renderReply(b: ReplyBox) {
        if (b.lines.isEmpty()) { b.view.visibility = View.GONE; return }
        val sb = android.text.SpannableStringBuilder()
        b.lines.forEachIndexed { i, l ->
            if (i > 0) sb.append('\n')
            val start = sb.length; sb.append(l)
            val col = when {
                l.startsWith("✗") -> "#f85149"
                l.startsWith("✓") -> "#3fb950"
                l.startsWith("⚠") -> "#d29922"
                l.startsWith("…") -> "#58a6ff"
                else -> null
            }
            if (col != null) sb.setSpan(android.text.style.ForegroundColorSpan(Color.parseColor(col)),
                start, sb.length, 0)
        }
        b.view.text = sb; b.view.visibility = View.VISIBLE
    }

    private fun addRicRow(ric: String, label: String) = runOnUiThread {
        ricsBox.addView(listRow("$ric  $label") { ricField.setText(ric) })
    }

    /** Tappable one-line row used for history / RIC lists. */
    private fun listRow(text: String, onTap: () -> Unit) = TextView(this).apply {
        this.text = text; setTextColor(Color.parseColor("#c9d1d9")); textSize = 12f
        typeface = Typeface.MONOSPACE; setPadding(dp(10), dp(8), dp(10), dp(8))
        background = cardBg(); setOnClickListener { onTap() }
        layoutParams = LinearLayout.LayoutParams(MATCH, ViewGroup.LayoutParams.WRAP_CONTENT)
            .also { it.topMargin = dp(3) }
    }

    private fun syncFrequency(mhz: String) = applyFrequency(mhz)

    private fun handleHuntLine(line: String) {
        HUNT_NEW_RE.find(line)?.let { m ->
            val proto = m.groupValues[1]; val code = m.groupValues[2]
            val pulseUs = m.groupValues[3].toIntOrNull() ?: 0
            val hits = m.groupValues[4].toIntOrNull() ?: 1
            val rssi = m.groupValues[5].toIntOrNull()   // null on older firmware that omits RSSI
            val key = "$proto:$code"
            val existing = huntCodes[key]
            if (existing != null) {
                existing.hits = hits.coerceAtLeast(existing.hits + 1)
                // Fill in the pulse width if the first sighting didn't carry one
                // (e.g. a bare HIT line seen before the NEW/R line with T=…us).
                if (pulseUs > 0 && existing.pulseUs == 0) existing.pulseUs = pulseUs
                // Keep the strongest RSSI ever seen — strong = likely intentional.
                if (rssi != null) existing.rssi = maxOf(existing.rssi ?: rssi, rssi)
                existing.lastHeard = System.currentTimeMillis()
            } else {
                huntCodes[key] = HuntEntry(proto, code, hits, pulseUs, System.currentTimeMillis(), rssi)
            }
            refreshHuntTable()
        }
    }

    // ======================================================================
    // Connection
    // ======================================================================

    private val svcPrefs get() = getSharedPreferences(CompanionService.PREFS, MODE_PRIVATE)
    internal fun pagerName() = svcPrefs.getString(CompanionService.PREF_NAME, null) ?: "H2 Pager"
    private var linkUp = false

    private fun updateStatusLabel() = runOnUiThread {
        statusLabel.text = "${pagerName()}  ·  ${if (linkUp) "connected" else "disconnected"}"
    }

    /** Several pagers in range: let the user choose (and remember) one. */
    private var pickerOpen = false
    private fun showPagerPicker(list: String) = runOnUiThread {
        val entries = list.lines().filter { it.isNotBlank() }.map { it.split("|") }
        if (entries.isEmpty() || pickerOpen) return@runOnUiThread
        pickerOpen = true
        val labels = entries.map { e -> "${e.getOrElse(1) { e[0] }}   (${e[0].takeLast(5)}, ${e.getOrElse(2) { "?" }} dBm)" }
        android.app.AlertDialog.Builder(this)
            .setTitle("Which pager?")
            .setItems(labels.toTypedArray()) { _, i ->
                val e = entries[i]
                CompanionService.select(this, e[0], e.getOrElse(1) { e[0] })
                autoHandler.postDelayed({ updateStatusLabel() }, 200)
            }
            .setNegativeButton("Cancel", null)
            .setOnDismissListener { pickerOpen = false }
            .show()
    }

    /** Forget the saved pager and scan again (picker appears if several). */
    internal fun switchPager() {
        CompanionService.select(this, null)
        autoHandler.postDelayed({ updateStatusLabel() }, 200)
    }

    private fun setConnected(on: Boolean) = runOnUiThread {
        linkUp = on
        updateStatusLabel()
        (statusDot.background as? GradientDrawable)?.setColor(
            Color.parseColor(if (on) "#3fb950" else "#f85149"))
        connectBtn.text = if (on) "Disconnect" else "Connect"
        actionButtons.forEach { it.isEnabled = on }
        autoHandler.removeCallbacksAndMessages(null)
        if (on) {
            autoRead()
        }
    }

    // ── Automatic reads ────────────────────────────────────────────────────
    private val autoHandler = android.os.Handler(android.os.Looper.getMainLooper())

    /** Queue [cmds] spaced out so each reply lands before the next command;
     *  silent = reply fills cards/lists/fields but not the section boxes. */
    private fun autoSend(vararg cmds: () -> Unit) {
        cmds.forEachIndexed { i, c -> autoHandler.postDelayed(c, 500L + i * 450L) }
    }

    /** Read device state right after connecting so every tab starts populated. */
    private fun autoRead() = autoSend(
        { send("STATUS", silent = true) },
        { send("NAME", silent = true) },
        { send("TXPOWER", silent = true) },
        { send("AUDIO MODE", silent = true) },
        { send("PIN", silent = true) },
        { send("HIST 5", silent = true) },
        { collectingRics = true; ricsBox.removeAllViews(); send("RICS", silent = true) },
        { refreshFiles() },
        { refreshScripts() },
        { send("RFPRESET", silent = true) },
    )

    internal fun refreshFiles() {
        collectingFileList = true; fileBrowser.removeAllViews(); musicFiles.removeAllViews()
        send("RFLS", silent = true)
    }
    internal fun refreshScripts() {
        collectingScriptList = true; scrFiles.removeAllViews(); send("SCRIPT LIST", silent = true)
    }

    private fun ensurePermissions() {
        val needed = mutableListOf<String>()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            needed += Manifest.permission.BLUETOOTH_SCAN
            needed += Manifest.permission.BLUETOOTH_CONNECT
        } else needed += Manifest.permission.ACCESS_FINE_LOCATION
        val missing = needed.filter { ContextCompat.checkSelfPermission(this, it) != PackageManager.PERMISSION_GRANTED }
        if (missing.isNotEmpty()) permLauncher.launch(missing.toTypedArray())
        else ensureGpsPermissions()
    }

    private fun ensureGpsPermissions() {
        val gpsPerms = listOf(Manifest.permission.ACCESS_FINE_LOCATION, Manifest.permission.ACCESS_COARSE_LOCATION)
        val missing = gpsPerms.filter { ContextCompat.checkSelfPermission(this, it) != PackageManager.PERMISSION_GRANTED }
        if (missing.isEmpty()) CompanionService.start(this)
        else gpsPermLauncher.launch(missing.toTypedArray())
    }

    private fun onConnectClicked() {
        if (connectBtn.text == "Disconnect") {
            CompanionService.stop(this)
            setConnected(false)
        } else ensurePermissions()
    }

    // Thin facade: every button/panel in this app calls send(cmd) the same
    // way regardless of where the BLE link itself lives. internal, not
    // private: called from the UiDsl.kt/Panels.kt extension functions.
    internal fun send(cmd: String, silent: Boolean = false) {
        // Route this command's replies to the box under the buttons that sent it.
        val kw = cmd.trim().substringBefore(' ').uppercase()
        activeReply = if (silent) null else REPLY_ROUTES[kw]?.firstNotNullOfOrNull { t ->
            replyBoxes[t]?.takeIf { it.label.isShown }
        }?.also { b -> b.lines.clear(); runOnUiThread { renderReply(b) } }
        if (!cmd.startsWith("RICS")) collectingRics = false
        CompanionService.send(this, cmd)
    }

    override fun onDestroy() {
        super.onDestroy()
    }

    override fun onStart() {
        super.onStart()
        androidx.core.content.ContextCompat.registerReceiver(
            this, serviceReceiver, IntentFilter(CompanionService.EVENT),
            androidx.core.content.ContextCompat.RECEIVER_NOT_EXPORTED
        )
        if (CompanionService.isConnected(this) && connectBtn.text != "Disconnect") setConnected(true)
        CompanionService.recentLines(this).takeLast(200).forEach(::handleLine)
    }

    override fun onStop() {
        unregisterReceiver(serviceReceiver)
        super.onStop()
    }
}
