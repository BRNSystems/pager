package dev.brn.h2pager

import android.annotation.SuppressLint
import android.graphics.Color
import android.graphics.Typeface
import android.text.InputType
import android.view.View
import android.view.ViewGroup
import android.widget.AdapterView
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView

/**
 * Builds the per-tab panel views. Extension functions on MainActivity so
 * they can live in their own file -- see the split note above
 * MainActivity.onCreate. Each panel reads/writes MainActivity's UI-ref
 * and state fields directly, which is why those fields are `internal`
 * rather than `private`.
 */

// ======================================================================
// Panel builders  (each returns a View added to contentFrame)
// ======================================================================

/** Creates a ScrollView wrapping a padded vertical LinearLayout.
 *  The [block] receives the inner LinearLayout. */
internal fun MainActivity.panel(block: LinearLayout.() -> Unit): View {
    val inner = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(dp(14), dp(10), dp(14), dp(24))
        block()
        addReplyBoxes(this)
    }
    return ScrollView(this).apply {
        layoutParams = ViewGroup.LayoutParams(MATCH, MATCH)
        addView(inner)
    }
}

internal val CC_PRESET_NAMES = arrayOf("OOK650","OOK270","FSK9K6","FSK2K4","GFSK9K9","POCSAG")

// ── Log / CLI ──────────────────────────────────────────────────────────
internal fun MainActivity.buildLogPanel(): View {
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
        imeOptions = android.view.inputmethod.EditorInfo.IME_ACTION_SEND
        setTextColor(Color.WHITE); setHintTextColor(Color.parseColor("#555555"))
        background = roundRect(Color.parseColor("#0d1117"), dp(6))
        setPadding(dp(8), dp(8), dp(8), dp(8))
        layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
    }
    fun sendCli() {
        val cmd = cliField.text.toString().trim()
        if (cmd.isNotEmpty()) { send(cmd); cliField.text.clear() }
    }
    cliField.setOnEditorActionListener { _, actionId, _ ->
        if (actionId == android.view.inputmethod.EditorInfo.IME_ACTION_SEND) { sendCli(); true } else false
    }
    val cliSend = btn("Send") { sendCli() }
        .apply { layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).also { it.marginStart = dp(8) } }
    cliBar.addView(cliField); cliBar.addView(cliSend)
    root.addView(cliBar)
    return root
}

// ── Pager / POCSAG ────────────────────────────────────────────────────
internal fun MainActivity.buildPagerPanel() = panel {
    sensorCard = TextView(this@buildPagerPanel).apply {
        text = ""; setTextColor(Color.parseColor("#58a6ff")); textSize = 12f
        typeface = Typeface.MONOSPACE; setPadding(dp(12), dp(10), dp(12), dp(10))
        visibility = View.GONE; background = cardBg()
    }
    addView(sensorCard)
    pagerInfo = TextView(this@buildPagerPanel).apply {
        setTextColor(Color.parseColor("#c9d1d9")); textSize = 12f
        typeface = Typeface.MONOSPACE; setPadding(dp(12), dp(8), dp(12), dp(8))
        visibility = View.GONE; background = cardBg()
    }
    addView(pagerInfo)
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
        btn("RIC list") { ricsBox.removeAllViews(); collectingRics = true; send("RICS") } wt 1f
    ))
    addView(hrow(
        btn("Filter: ALL", "FILTER ALL") wt 1f,
        btn("Filter: MY",  "FILTER MY")  wt 1f,
        btn("Clear hist") { histBox.removeAllViews(); send("CLEAR") } wt 1f
    ))
    histBox = LinearLayout(this@buildPagerPanel).apply { orientation = LinearLayout.VERTICAL }
    ricsBox = LinearLayout(this@buildPagerPanel).apply { orientation = LinearLayout.VERTICAL }
    addView(histBox); addView(ricsBox)

    addView(divider())
    addView(sectionLabel("Power"))
    addView(hrow(
        btn("Sleep ON",  "SLEEP ON")  wt 1f,
        btn("Sleep OFF", "SLEEP OFF") wt 1f
    ))
}

// ── SubGHz Live + RF Hunter ───────────────────────────────────────────
@SuppressLint("SetTextI18n")
internal fun MainActivity.buildSubGhzPanel() = panel {
    addView(sectionLabel("SubGHz Live"))

    // Waveform
    sgzWave = OokWaveformView(this@buildSubGhzPanel) { sgzBuf }.apply {
        layoutParams = LinearLayout.LayoutParams(MATCH, dp(90))
        background = roundRect(Color.parseColor("#010409"), dp(6))
    }
    addView(sgzWave)

    // RSSI bar
    val rssiBar = FrameLayout(this@buildSubGhzPanel).apply {
        layoutParams = LinearLayout.LayoutParams(MATCH, dp(8)).also { it.topMargin = dp(6); it.bottomMargin = dp(2) }
        background = roundRect(Color.parseColor("#21262d"), dp(4))
    }
    sgzRssiFill = View(this@buildSubGhzPanel).apply {
        layoutParams = FrameLayout.LayoutParams(0, MATCH)
        background = roundRect(Color.parseColor("#3fb950"), dp(4))
    }
    rssiBar.addView(sgzRssiFill)
    addView(rssiBar)

    sgzInfo = TextView(this@buildSubGhzPanel).apply {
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
    // Save the streamed pulse buffer to the phone as a Flipper .sub, manually
    // or automatically after each stream — see saveCaptureToPhone().
    val autoSaveBtn = btn("Auto-save: OFF") { }
    autoSaveBtn.setOnClickListener {
        autoSaveCaptures = !autoSaveCaptures
        autoSaveBtn.text = if (autoSaveCaptures) "Auto-save: ON" else "Auto-save: OFF"
    }
    addView(hrow(
        btn("Save to phone now") { saveCaptureToPhone(false) } wt 1f,
        autoSaveBtn wt 1f
    ))

    // ── Long recording (unattended, straight to flash) ──────────────────
    addView(divider())
    addView(sectionLabel("Long Recording (to flash, unattended)"))
    val recNameField = field("name (optional)", InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS)
    addView(hrow(chip("Name"), recNameField wt 1f))
    addView(hrow(
        primaryBtn("Start") {
            val n = recNameField.str(); val f = sgzFreq()
            var cmd = "RFREC START"
            if (n.isNotEmpty()) cmd += " $n"
            if (f.isNotEmpty()) cmd += " $f"
            send(cmd)
        } wt 1f,
        btn("Stop",   "RFREC STOP")   wt 1f,
        btn("Status", "RFREC STATUS") wt 1f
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
    // Sort toggle: by hit count (noise, seen once, sinks to the bottom and is
    // dimmed) or by most-recently heard.
    val huntSortLabels = arrayOf("Sort: most hits", "Sort: strongest", "Sort: last heard")
    val huntSortBtn = btn(huntSortLabels[huntSortMode]) { }
    huntSortBtn.setOnClickListener {
        huntSortMode = (huntSortMode + 1) % 3
        huntSortBtn.text = huntSortLabels[huntSortMode]
        refreshHuntTable()
    }
    addView(hrow(huntSortBtn wt 1f))
    huntTable = LinearLayout(this@buildSubGhzPanel).apply { orientation = LinearLayout.VERTICAL }
    addView(huntTable)
}

// ── RF Capture / Fixed-code / Logger ──────────────────────────────────
@SuppressLint("SetTextI18n")
internal fun MainActivity.buildCapturePanel() = panel {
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
    addView(hrow(btn("Decode buf", "RFDECODE") wt 1f, btn("TX help", "RFCODESEND") wt 1f))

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
internal fun MainActivity.buildToolsPanel() = panel {
    addView(sectionLabel("Frequency Scanner"))
    val SCAN_LABELS = arrayOf("433–434 MHz","315–316 MHz","868–869 MHz","915–916 MHz","315–928 MHz")
    val SCAN_ARGS   = arrayOf("433.0 434.0 50","315.0 316.0 50","868.0 869.0 50",
                              "915.0 916.0 50","315.0 928.0 1000")
    val scanRangeSpin = spin(SCAN_LABELS)
    addView(hrow(scanRangeSpin wt 3f,
        btn("Scan") { scanChart.clear(); send("RFSCAN ${SCAN_ARGS[scanRangeSpin.selectedItemPosition]}") } wt 1f
    ))
    scanChart = SpectrumChartView(this@buildToolsPanel).apply {
        layoutParams = LinearLayout.LayoutParams(MATCH, dp(120))
        background = roundRect(Color.parseColor("#010409"), dp(6))
    }
    addView(scanChart)

    addView(divider())
    addView(sectionLabel("Frequency Analyzer"))
    val faCenterF = field("Center MHz", InputType.TYPE_CLASS_NUMBER or InputType.TYPE_NUMBER_FLAG_DECIMAL).apply { hint = "433.92" }
    val faStepF   = field("Step kHz",   InputType.TYPE_CLASS_NUMBER).apply { hint = "50" }
    faCenterField = faCenterF; faStepField = faStepF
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
    faChart = SpectrumChartView(this@buildToolsPanel).apply {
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
    val CC_NAMES = CC_PRESET_NAMES
    val presetSpin = spin(CC_LABELS)
    presetSpinner = presetSpin
    addView(presetSpin)
    addView(hrow(
        primaryBtn("Apply preset") { send("RFPRESET ${CC_NAMES[presetSpin.selectedItemPosition]}") } wt 1f,
        btn("List presets", "RFPRESET") wt 1f
    ))

    addView(divider())
    addView(sectionLabel("Device Files (.sub / .ook)"))
    addView(hrow(
        btn("List files") { collectingFileList = true; fileBrowser.removeAllViews(); send("RFLS") } wt 1f,
        btn("+ New text file") { newFileDialog("New file name", ".txt") } wt 1f
    ))
    fileBrowser = LinearLayout(this@buildToolsPanel).apply { orientation = LinearLayout.VERTICAL }
    addView(fileBrowser)

    addView(divider())
    addView(sectionLabel("Device Scripts (.scr)"))
    scrFiles = LinearLayout(this@buildToolsPanel).apply { orientation = LinearLayout.VERTICAL }
    val scrNameField = field("script name", InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS)
    addView(hrow(
        btn("List") { collectingScriptList = true; scrFiles.removeAllViews(); send("SCRIPT LIST") } wt 1f,
        btn("Stop",   "SCRIPT STOP")   wt 1f,
        btn("Status", "SCRIPT STATUS") wt 1f
    ))
    addView(hrow(btn("+ New script") { newFileDialog("New script name", ".scr") } wt 1f))
    addView(hrow(chip("Name"), scrNameField wt 2f,
        primaryBtn("Run") {
            val n = scrNameField.str(); if (n.isEmpty()) { log("Enter script name"); return@primaryBtn }
            scrOut.text = ""; send("SCRIPT RUN $n")
        } wt 1f
    ))
    addView(scrFiles)
    scrOut = TextView(this@buildToolsPanel).apply {
        text = ""; setTextColor(Color.parseColor("#e3b341")); textSize = 11f
        typeface = Typeface.MONOSPACE; setPadding(dp(8), dp(4), dp(8), dp(4))
    }
    addView(scrOut)

    addView(divider())
    addView(sectionLabel("Rolling-code Gimmick Replay"))
    addView(TextView(this@buildToolsPanel).apply {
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
    addView(TextView(this@buildToolsPanel).apply {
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
    addView(TextView(this@buildToolsPanel).apply {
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
            android.app.AlertDialog.Builder(this@buildToolsPanel)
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
