package dev.brn.h2pager

import android.annotation.SuppressLint
import android.graphics.Color
import android.graphics.Typeface
import android.text.InputType
import android.view.View
import android.view.ViewGroup
import android.widget.AdapterView
import android.widget.Button
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import androidx.core.content.ContextCompat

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

// ── Radio bar: the GLOBAL radio settings, pinned under the status bar ──
// Frequency, modulation mode and TX power apply to everything (capture,
// replay, pager TX, music/walkie, scanners). Picking an entry applies it at
// once; tabs no longer carry their own copies. Per-command overrides still
// exist (e.g. AUDIO FREQ, RFCAP <ms> <MHz>) for power users.
internal val TXPOWER_DBM = arrayOf(-30, -20, -15, -10, 0, 5, 7, 10)
internal val TXPOWER_LABELS = arrayOf("TX −30 dBm (1 µW)", "TX −20 dBm (10 µW)", "TX −15 dBm (32 µW)",
    "TX −10 dBm (0.1 mW)", "TX 0 dBm (1 mW)", "TX +5 dBm (3 mW)", "TX +7 dBm (5 mW)", "TX +10 dBm (10 mW, max)")

@SuppressLint("SetTextI18n", "ClickableViewAccessibility")
internal fun MainActivity.buildRadioBar(): View {
    val bar = LinearLayout(this).apply {
        orientation = LinearLayout.VERTICAL
        setPadding(dp(10), dp(4), dp(10), dp(6))
        setBackgroundColor(Color.parseColor("#11161d"))
    }
    val FREQ_LABELS = arrayOf("433.92 MHz", "434.50 MHz walkie (SRD voice)", "433.50 MHz", "315.00 MHz",
        "868.35 MHz", "915.00 MHz", "Custom…")
    // Only react to the user's own picks, not to syncs from the pager.
    var userPick = false
    val touch = View.OnTouchListener { _, _ -> userPick = true; false }
    fun applyFreq() { val f = freqMhz(); if (f.isNotEmpty()) send("FREQ $f") }

    freqSpinner = spin(FREQ_LABELS).apply { setOnTouchListener(touch) }
    freqCustomField = field("MHz, then ✓", InputType.TYPE_CLASS_NUMBER or InputType.TYPE_NUMBER_FLAG_DECIMAL)
        .apply {
            visibility = View.GONE
            imeOptions = android.view.inputmethod.EditorInfo.IME_ACTION_DONE
            setOnEditorActionListener { _, _, _ -> applyFreq(); false }
        }
    freqSpinner.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
        override fun onItemSelected(p: AdapterView<*>?, v: View?, pos: Int, id: Long) {
            val custom = pos == FREQ_LABELS.lastIndex
            freqCustomField.visibility = if (custom) View.VISIBLE else View.GONE
            if (userPick && !custom) applyFreq()
            userPick = false
        }
        override fun onNothingSelected(p: AdapterView<*>?) {}
    }
    val CC_LABELS = arrayOf("OOK 650k", "OOK 270k", "FSK 9.6k", "FSK 2.4k", "GFSK 9.99k", "POCSAG")
    presetSpinner = spin(CC_LABELS).apply { setSelection(CC_PRESET_NAMES.lastIndex); setOnTouchListener(touch) }
    presetSpinner.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
        override fun onItemSelected(p: AdapterView<*>?, v: View?, pos: Int, id: Long) {
            if (userPick) send("RFPRESET ${CC_PRESET_NAMES[pos]}")
            userPick = false
        }
        override fun onNothingSelected(p: AdapterView<*>?) {}
    }
    txPowerSpinner = spin(TXPOWER_LABELS).apply { setSelection(TXPOWER_LABELS.lastIndex); setOnTouchListener(touch) }
    txPowerSpinner.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
        override fun onItemSelected(p: AdapterView<*>?, v: View?, pos: Int, id: Long) {
            if (userPick) send("TXPOWER ${TXPOWER_DBM[pos]}")
            userPick = false
        }
        override fun onNothingSelected(p: AdapterView<*>?) {}
    }
    bar.addView(hrow(freqSpinner wt 1.4f, presetSpinner wt 1f))
    bar.addView(hrow(txPowerSpinner wt 1.4f, btn("Re-send") {
        // re-apply all three (e.g. after the pager rebooted)
        applyFreq()
        send("RFPRESET ${CC_PRESET_NAMES[presetSpinner.selectedItemPosition]}")
        send("TXPOWER ${TXPOWER_DBM[txPowerSpinner.selectedItemPosition]}")
    } wt 1f))
    bar.addView(freqCustomField)
    return bar
}

// ── Music mode (NFM audio out of the CC1101) ──────────────────────────
@SuppressLint("SetTextI18n")
internal fun MainActivity.buildMusicPanel() = panel {
    fun note(t: String, color: String = "#8b949e") = TextView(this@buildMusicPanel).apply {
        text = t; setTextColor(Color.parseColor(color)); textSize = 11f
        setPadding(dp(8), dp(2), dp(8), dp(6))
    }
    addView(sectionLabel("Music Mode"))
    addView(note("The pager becomes a tiny narrow-FM transmitter. Listen on any 70 cm " +
        "handheld (NFM) or an SDR tuned to the same frequency — not a car FM radio, " +
        "the CC1101 can't reach 88–108 MHz.\n" +
        "SK/EU SRD (VPR-02/2022): voice/walkie OK on 434.040–434.790 MHz at ≤10 mW " +
        "(HIGH) or 869.7–870 MHz at ≤5 mW (MID); below 434.040 only 1 mW (MID). " +
        "Music/songs/tones are excluded in all SRD bands, so keep those LOW, for bench tests only.", "#e3b341"))

    // Frequency + TX power come from the radio bar (global). The field below
    // is an optional music-only override; blank = follow the radio bar.
    val mFreq = field("blank = radio bar freq", InputType.TYPE_CLASS_NUMBER or InputType.TYPE_NUMBER_FLAG_DECIMAL)
    // NFM: handhelds. WIDE: ~6 kHz audio in a 25 kHz channel (SDR / wide RX).
    // WFM: ~15 kHz audio, ±75 kHz — amateur licence / shielded bench only.
    val MODES = arrayOf("NFM" to 8000, "WIDE" to 16000, "WFM" to 32000)
    val devSpin = spin(arrayOf("NFM 8 kHz · 12.5 kHz ch", "Wide 16 kHz · 25 kHz ch", "WFM 32 kHz · ham/bench"))
    musicModeSpin = devSpin                    // synced from the pager's "AUDIO MODE" reply
    getSharedPreferences(CompanionService.PREFS, android.content.Context.MODE_PRIVATE).getInt("audio_rate", 8000).let { r ->
        devSpin.setSelection(MODES.indexOfFirst { it.second == r }.coerceAtLeast(0))
    }
    val codecSpin = spin(arrayOf("Codec: ADPCM 4-bit (compact)", "Codec: PCM 8-bit (best quality, 2× data)"))
    val codecPrefs = getSharedPreferences(CompanionService.PREFS, android.content.Context.MODE_PRIVATE)
    codecSpin.setSelection(if (codecPrefs.getBoolean("audio_pcm8", false)) 1 else 0)
    codecSpin.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
        override fun onItemSelected(p: AdapterView<*>?, v: View?, pos: Int, id: Long) {
            codecPrefs.edit().putBoolean("audio_pcm8", pos == 1).apply()
        }
        override fun onNothingSelected(p: AdapterView<*>?) {}
    }
    addView(codecSpin)
    addView(note("Codec applies to everything sent from the phone: songs, mic, walkie, phone audio and " +
        "uploads. PCM 8-bit is the transmitter's real ceiling (WFM + PCM ≈ mono FM-radio quality); " +
        "it needs 8/16/32 KB/s for NFM/Wide/WFM and halves how much fits on the pager."))
    val ctcssF = field("CTCSS Hz (opt.)", InputType.TYPE_CLASS_NUMBER or InputType.TYPE_NUMBER_FLAG_DECIMAL)
    addView(hrow(chip("Override MHz"), mFreq wt 1f))
    addView(hrow(devSpin wt 1f, ctcssF wt 1f))
    // Picking a mode applies it to the pager at once (Apply still sends everything).
    var modeTouched = false
    devSpin.setOnTouchListener { _, _ -> modeTouched = true; false }
    devSpin.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
        override fun onItemSelected(p: AdapterView<*>?, v: View?, pos: Int, id: Long) {
            if (!modeTouched) return                 // programmatic sync from the pager
            modeTouched = false
            val (mode, rate) = MODES[pos]
            getSharedPreferences(CompanionService.PREFS, android.content.Context.MODE_PRIVATE).edit().putInt("audio_rate", rate).apply()
            send("AUDIO MODE $mode")
            if (mode == "WFM") log("WFM is ~180 kHz wide: amateur licence or a dummy load only (reverts to NFM on reboot).")
        }
        override fun onNothingSelected(p: AdapterView<*>?) {}
    }
    addView(hrow(btn("SRD check") { send("AUDIO STATUS") } wt 1f,
        btn("Override off") {
            // also forget "don't ask again"
            getSharedPreferences(CompanionService.PREFS, android.content.Context.MODE_PRIVATE).edit().putBoolean("reg_always", false).apply()
            send("AUDIO OVERRIDE OFF")
        } wt 1f))
    addView(hrow(primaryBtn("Apply") {
        val f = mFreq.str(); send(if (f.isNotEmpty()) "AUDIO FREQ $f" else "AUDIO FREQ GLOBAL")
        val (mode, rate) = MODES[devSpin.selectedItemPosition]
        getSharedPreferences(CompanionService.PREFS, android.content.Context.MODE_PRIVATE).edit().putInt("audio_rate", rate).apply()
        send("AUDIO MODE $mode")
        if (mode == "WFM") log("WFM is ~180 kHz wide: amateur licence or a dummy load only. Listen with an SDR in WFM mode.")
        send("AUDIO CTCSS ${ctcssF.str().ifEmpty { "OFF" }}")
    } wt 1f, btn("Status", "AUDIO STATUS") wt 1f, btn("Stop all") {
        CompanionService.audio(this@buildMusicPanel, "stop")
    } wt 1f))

    addView(divider())
    addView(sectionLabel("Play from the pager"))
    val tunes = arrayOf("Scale", "Ode to Joy", "Twinkle", "Für Elise", "Greensleeves", "Can-Can")
    val tuneSpin = spin(tunes)
    addView(hrow(tuneSpin wt 2f, primaryBtn("Play") { send("AUDIO PLAY ${tuneSpin.selectedItemPosition}") } wt 1f))
    val toneF = field("Hz", InputType.TYPE_CLASS_NUMBER).apply { setText("1000") }
    val fileF = field("file on pager (.wav/.rtttl)", InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS)
    addView(hrow(chip("Tone"), toneF wt 1f, btn("Tone") { send("AUDIO TONE ${toneF.str().ifEmpty { "1000" }}") } wt 1f,
        btn("Stop", "AUDIO STOP") wt 1f))
    addView(hrow(fileF wt 2f, btn("Play file") {
        val n = fileF.str(); if (n.isEmpty()) log("Enter a file name") else send("AUDIO PLAY $n")
    } wt 1f))

    addView(divider())
    addView(sectionLabel("Stream from the phone"))
    addView(note("Live over Bluetooth as 8 kHz IMA-ADPCM (32 kbit/s). Any song format " +
        "Android can decode works (mp3, aac, ogg, flac…)."))
    addView(hrow(
        primaryBtn("Mic (talk)") {
            if (ContextCompat.checkSelfPermission(this@buildMusicPanel, android.Manifest.permission.RECORD_AUDIO)
                == android.content.pm.PackageManager.PERMISSION_GRANTED)
                CompanionService.audio(this@buildMusicPanel, "mic")
            else micPermLauncher.launch(android.Manifest.permission.RECORD_AUDIO)
        } wt 1f,
        primaryBtn("Stream song…") { pickAudioForUpload = false; pickAudio.launch(arrayOf("audio/*")) } wt 1f,
        btn("Stop") { CompanionService.audio(this@buildMusicPanel, "stop") } wt 1f
    ))
    addView(hrow(primaryBtn("Stream phone audio (any app)") { streamPhoneAudio() } wt 1f))
    addView(note("Sends whatever the phone plays (Spotify, YouTube, games…; Android 10+). Android asks " +
        "to allow recording/casting once per session; apps that block capture stay silent."))

    addView(divider())
    addView(sectionLabel("Mic level"))
    val MIC_GAINS = arrayOf(-1, 0, 6, 12, 18, 24)
    val micSpin = spin(arrayOf("Mic: automatic (AGC)", "Mic: +0 dB", "Mic: +6 dB", "Mic: +12 dB", "Mic: +18 dB", "Mic: +24 dB"))
    val micPrefs = getSharedPreferences(CompanionService.PREFS, android.content.Context.MODE_PRIVATE)
    micSpin.setSelection(MIC_GAINS.indexOf(micPrefs.getInt("mic_gain", -1)).coerceAtLeast(0))
    micSpin.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
        override fun onItemSelected(p: AdapterView<*>?, v: View?, pos: Int, id: Long) {
            micPrefs.edit().putInt("mic_gain", MIC_GAINS[pos]).apply()
        }
        override fun onNothingSelected(p: AdapterView<*>?) {}
    }
    addView(micSpin)
    addView(note("Applies to mic streaming and walkie (next press). Automatic levels speech to " +
        "~-6 dBFS with a limiter; pick a fixed boost if the AGC pumps background noise."))

    addView(sectionLabel("Walkie-talkie"))
    addView(note("Talk to any NFM handheld on the music frequency. Idle = listening " +
        "(phone speaker); hold the button to transmit your voice."))
    val walkieRec = android.widget.CheckBox(this@buildMusicPanel).apply {
        text = "Record both directions"; setTextColor(Color.parseColor("#c9d1d9")); textSize = 12f
    }
    var walkieOn = false
    val ptt = Button(this@buildMusicPanel).apply {
        text = "HOLD TO TALK"; textSize = 16f; isEnabled = false
        background = roundRect(Color.parseColor("#3d1515"), dp(10))
        setTextColor(Color.parseColor("#f85149"))
        layoutParams = LinearLayout.LayoutParams(MATCH, dp(88)).also { it.topMargin = dp(6) }
        setOnTouchListener { v, ev ->
            when (ev.actionMasked) {
                android.view.MotionEvent.ACTION_DOWN -> {
                    if (!walkieOn) { log("Turn walkie mode on first"); return@setOnTouchListener true }
                    background = roundRect(Color.parseColor("#f85149"), dp(10)); setTextColor(Color.WHITE)
                    text = "ON AIR — release to listen"
                    v.performHapticFeedback(android.view.HapticFeedbackConstants.VIRTUAL_KEY)
                    CompanionService.audio(this@buildMusicPanel, "ptt_down")
                }
                android.view.MotionEvent.ACTION_UP, android.view.MotionEvent.ACTION_CANCEL -> {
                    background = roundRect(Color.parseColor("#3d1515"), dp(10))
                    setTextColor(Color.parseColor("#f85149")); text = "HOLD TO TALK"
                    if (walkieOn) CompanionService.audio(this@buildMusicPanel, "ptt_up")
                    v.performClick()
                }
            }
            true
        }
    }
    actionButtons.add(ptt)
    val walkieBtn = btn("Walkie: OFF") { }
    walkieBtn.setOnClickListener {
        if (!walkieOn && ContextCompat.checkSelfPermission(this@buildMusicPanel, android.Manifest.permission.RECORD_AUDIO)
            != android.content.pm.PackageManager.PERMISSION_GRANTED) {
            micPermLauncher.launch(android.Manifest.permission.RECORD_AUDIO); return@setOnClickListener
        }
        walkieOn = !walkieOn
        walkieBtn.text = if (walkieOn) "Walkie: ON (listening)" else "Walkie: OFF"
        CompanionService.audio(this@buildMusicPanel, if (walkieOn) "walkie_on" else "walkie_off",
            record = walkieRec.isChecked)
    }
    addView(hrow(walkieBtn wt 1f, walkieRec wt 1f))
    addView(ptt)

    addView(divider())
    addView(sectionLabel("Phone recordings"))
    addView(note("WAVs recorded on the phone (mic, RX, walkie). ▶ plays on the phone, " +
        "TX streams it over the air, Up stores it on the pager."))
    var recording = false
    val recBtn = btn("● Record mic") { }
    recBtn.setOnClickListener {
        if (!recording && ContextCompat.checkSelfPermission(this@buildMusicPanel, android.Manifest.permission.RECORD_AUDIO)
            != android.content.pm.PackageManager.PERMISSION_GRANTED) {
            micPermLauncher.launch(android.Manifest.permission.RECORD_AUDIO); return@setOnClickListener
        }
        recording = !recording
        recBtn.text = if (recording) "■ Stop recording" else "● Record mic"
        CompanionService.audio(this@buildMusicPanel, if (recording) "rec_mic" else "rec_stop")
        if (!recording) recList.postDelayed({ refreshRecordings() }, 600)
    }
    addView(hrow(recBtn wt 1f, btn("Refresh list") { refreshRecordings() } wt 1f))
    recList = LinearLayout(this@buildMusicPanel).apply { orientation = LinearLayout.VERTICAL }
    addView(recList)

    addView(divider())
    addView(sectionLabel("Store songs on the pager"))
    addView(note("Converts to 8 kHz ADPCM .wav (~4 KB/s ≈ 10 min in the 2.6 MB flash) " +
        "and uploads it. Then it plays from the device menu (MUSIC / file browser) " +
        "with no phone."))
    addView(hrow(
        primaryBtn("Convert + upload…") { pickAudioForUpload = true; pickAudio.launch(arrayOf("audio/*")) } wt 1f,
        btn("Pager files") { refreshFiles() } wt 1f
    ))
    musicFiles = LinearLayout(this@buildMusicPanel).apply { orientation = LinearLayout.VERTICAL }
    addView(musicFiles)

    addView(divider())
    addView(sectionLabel("Listen (RX, experimental)"))
    addView(note("Plays what the CC1101 hears on the music frequency through the phone. " +
        "It's the FSK slicer output — clipped audio: strong NFM voice is understandable, " +
        "music sounds distorted. No analog discriminator on this chip."))
    addView(hrow(
        primaryBtn("Listen") { CompanionService.audio(this@buildMusicPanel, "rx") } wt 1f,
        btn("Listen + rec") { CompanionService.audio(this@buildMusicPanel, "rx", record = true) } wt 1f,
        btn("Stop") {
            CompanionService.audio(this@buildMusicPanel, "rxstop")
            recList.postDelayed({ refreshRecordings() }, 600)
        } wt 1f
    ))
    addView(hrow(
        btn("Find carrier ±60k") {
            // starts listening if needed; sweeps ±60 kHz and retunes to the strongest signal
            if (!isListeningUi()) CompanionService.audio(this@buildMusicPanel, "rx")
            postDelayed({ send("AUDIO SCAN") }, 700)
        } wt 1f,
        btn("Wide scan ±100k") {
            if (!isListeningUi()) CompanionService.audio(this@buildMusicPanel, "rx")
            postDelayed({ send("AUDIO SCAN 100") }, 700)
        } wt 1f,
        btn("Signal?") { send("AUDIO SQL") } wt 1f
    ))
    addView(note("Find carrier: key the other radio first. Signal? shows RSSI, floor and duty " +
        "(50 % = centred). Autotune (off by default) re-measures the offset at the start of each transmission."))

    val lp = getSharedPreferences(CompanionService.PREFS, android.content.Context.MODE_PRIVATE)
    val SQL_VALUES = arrayOf("AUTO", "OFF", "-110", "-105", "-100", "-95", "-90", "-85", "-80", "-75", "-70", "-60")
    val sqlSpin = spin(arrayOf("Squelch: auto (floor +10 dB)", "Squelch: off (hiss)", "Squelch: -110 dBm",
        "Squelch: -105 dBm", "Squelch: -100 dBm", "Squelch: -95 dBm", "Squelch: -90 dBm", "Squelch: -85 dBm",
        "Squelch: -80 dBm", "Squelch: -75 dBm", "Squelch: -70 dBm", "Squelch: -60 dBm"))
    sqlSpin.setSelection(SQL_VALUES.indexOf(lp.getString("rx_sql", "AUTO")).coerceAtLeast(0))
    var sqlTouched = false
    sqlSpin.setOnTouchListener { _, _ -> sqlTouched = true; false }
    sqlSpin.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
        override fun onItemSelected(p: AdapterView<*>?, v: View?, pos: Int, id: Long) {
            if (!sqlTouched) return
            lp.edit().putString("rx_sql", SQL_VALUES[pos]).apply(); send("AUDIO SQL ${SQL_VALUES[pos]}")
        }
        override fun onNothingSelected(p: AdapterView<*>?) {}
    }
    addView(sqlSpin)

    val atuneSpin = spin(arrayOf("Autotune: on (experimental)", "Autotune: off"))
    atuneSpin.setSelection(if (lp.getBoolean("rx_autotune", false)) 0 else 1)
    var atuneTouched = false
    atuneSpin.setOnTouchListener { _, _ -> atuneTouched = true; false }
    atuneSpin.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
        override fun onItemSelected(p: AdapterView<*>?, v: View?, pos: Int, id: Long) {
            if (!atuneTouched) return
            lp.edit().putBoolean("rx_autotune", pos == 0).apply()
            send(if (pos == 0) "AUDIO AUTOTUNE ON" else "AUDIO AUTOTUNE OFF")
        }
        override fun onNothingSelected(p: AdapterView<*>?) {}
    }
    addView(atuneSpin)

    addView(sectionLabel("Pager buzzer as speaker (experimental)"))
    val SPK = arrayOf("OFF", "RX", "TX", "ON")
    val spkSpin = spin(arrayOf("Buzzer speaker: off", "Buzzer: plays what it hears (RX)",
        "Buzzer: monitors what it sends (TX)", "Buzzer: RX + TX"))
    spkSpin.setSelection(0)                    // pager boots with the speaker off
    val volSpin = spin(arrayOf("Buzzer volume 1", "Buzzer volume 2", "Buzzer volume 3", "Buzzer volume 4"))
    volSpin.setSelection((lp.getInt("spk_vol", 3) - 1).coerceIn(0, 3))
    var spkTouched = false
    val spkTouch = View.OnTouchListener { _, _ -> spkTouched = true; false }
    spkSpin.setOnTouchListener(spkTouch); volSpin.setOnTouchListener(spkTouch)
    val spkSel = object : AdapterView.OnItemSelectedListener {
        override fun onItemSelected(p: AdapterView<*>?, v: View?, pos: Int, id: Long) {
            if (!spkTouched) return
            val m = SPK[spkSpin.selectedItemPosition]; val vol = volSpin.selectedItemPosition + 1
            lp.edit().putInt("spk_vol", vol).apply()
            send("AUDIO SPK $m $vol")
        }
        override fun onNothingSelected(p: AdapterView<*>?) {}
    }
    spkSpin.onItemSelectedListener = spkSel; volSpin.onItemSelectedListener = spkSel
    addView(hrow(spkSpin wt 1f, volSpin wt 1f))
    addView(hrow(
        btn("Test locally (no RF)") { send("AUDIO LOCAL ON"); send("AUDIO TONE 1000") } wt 1f,
        btn("Local off") { send("AUDIO STOP"); send("AUDIO LOCAL OFF") } wt 1f
    ))
    addView(note("The piezo is a poor speaker: loud near ~2.7 kHz, thin elsewhere, but voice is " +
        "intelligible up close. Takes effect from the next Listen / stream. While LOCAL is on, " +
        "tones, songs and streams play only on the buzzer, with the radio off."))
    post { refreshRecordings() }
}

/** Small row: label + compact buttons, used by the Music lists. */
internal fun MainActivity.actionRow(label: String, vararg buttons: Pair<String, () -> Unit>): LinearLayout {
    val row = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        setPadding(dp(8), dp(4), dp(8), dp(4)); background = cardBg()
        layoutParams = LinearLayout.LayoutParams(MATCH, ViewGroup.LayoutParams.WRAP_CONTENT).also { it.topMargin = dp(2) }
        gravity = android.view.Gravity.CENTER_VERTICAL
    }
    row.addView(TextView(this).apply {
        text = label; setTextColor(Color.parseColor("#c9d1d9")); typeface = Typeface.MONOSPACE; textSize = 11f
        layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
    })
    for ((t, fn) in buttons) row.addView(Button(this).apply {
        text = t; textSize = 10f; setPadding(dp(6), 0, dp(6), 0); minWidth = 0; minimumWidth = 0
        background = roundRect(Color.parseColor("#21262d"), dp(5)); setTextColor(Color.parseColor("#c9d1d9"))
        layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, dp(32)).also { it.marginStart = dp(4) }
        setOnClickListener { fn() }
    })
    return row
}

private var phonePlayer: android.media.MediaPlayer? = null

internal fun MainActivity.refreshRecordings() {
    recList.removeAllViews()
    val files = recordingsDir(this).listFiles { f -> f.name.endsWith(".wav") }?.sortedByDescending { it.lastModified() }.orEmpty()
    if (files.isEmpty()) { recList.addView(actionRow("No recordings yet")); return }
    for (f in files) {
        val uri = android.net.Uri.fromFile(f)
        lateinit var row: LinearLayout
        row = actionRow("${f.name.removeSuffix(".wav")}  ${f.length() / 1024}K",
            "▶" to {
                phonePlayer?.release()
                phonePlayer = android.media.MediaPlayer().apply {
                    setDataSource(f.absolutePath); prepare(); start()
                    setOnCompletionListener { it.release(); if (phonePlayer === it) phonePlayer = null }
                }
            },
            "■" to { phonePlayer?.release(); phonePlayer = null },
            "TX" to { CompanionService.audio(this, "file", uri) },
            "Up" to {
                val n = f.name.removeSuffix(".wav").replace(Regex("[^A-Za-z0-9_-]"), "_").takeLast(24)
                CompanionService.audio(this, "upload", uri, "$n.wav")
            },
            "Del" to { f.delete(); recList.removeView(row) })
        recList.addView(row)
    }
}

internal fun MainActivity.addMusicFileRow(name: String) = runOnUiThread {
    lateinit var row: LinearLayout
    row = actionRow(name,
        "Play" to { send("AUDIO PLAY $name") },
        "Stop" to { send("AUDIO STOP") },
        "Del" to { send("RFRM $name"); musicFiles.removeView(row) })
    musicFiles.addView(row)
}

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

    // Frequency comes from the radio bar at the top (shared by every tab).
    fun sgzFreq(): String = freqMhz()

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
    addView(sectionLabel("This Pager (name · PIN · switch)"))
    addView(TextView(this@buildToolsPanel).apply {
        text = "Give each pager its own name so several can share a room; the app remembers " +
            "the one you picked (long-press the title bar to switch). Without a display, set a " +
            "fixed PIN here, or read the random one from the USB serial console when pairing."
        setTextColor(Color.parseColor("#8b949e")); textSize = 11f
    })
    nameField = field("Pager name (max 20)", InputType.TYPE_CLASS_TEXT)
    addView(hrow(nameField wt 2f, primaryBtn("Rename") {
        val n = nameField.str()
        if (n.isEmpty() || n.length > 20) log("Name: 1-20 characters") else send("NAME $n")
    } wt 1f, btn("Default") { nameField.setText(""); send("NAME DEFAULT") } wt 1f))
    val pinField = field("Fixed PIN (6 digits)", InputType.TYPE_CLASS_NUMBER)
    addView(hrow(pinField wt 2f, btn("Set PIN") {
        val p = pinField.str()
        if (!Regex("""\d{1,6}""").matches(p) || p.toInt() == 0) log("PIN: 1-999999") else send("PIN $p")
    } wt 1f, btn("Random") { send("PIN RANDOM") } wt 1f))
    pinInfo = TextView(this@buildToolsPanel).apply {
        text = "Pairing PIN: ?"; setTextColor(Color.parseColor("#8b949e")); textSize = 11f
    }
    addView(pinInfo)
    addView(hrow(btn("Switch pager…") { switchPager() } wt 1f))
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
    val faCenterF = field("Center MHz", InputType.TYPE_CLASS_NUMBER or InputType.TYPE_NUMBER_FLAG_DECIMAL).apply { hint = "blank = radio bar" }
    val faStepF   = field("Step kHz",   InputType.TYPE_CLASS_NUMBER).apply { hint = "50" }
    faCenterField = faCenterF; faStepField = faStepF
    addView(hrow(chip("Center"), faCenterF wt 2f, chip("Step kHz"), faStepF wt 1f))
    addView(hrow(
        primaryBtn("FA start") {
            var cmd = "RFFAN START"
            val c = faCenterF.str().ifEmpty { freqMhz() }; val s = faStepF.str()
            if (c.isNotEmpty()) cmd += " $c"; if (s.isNotEmpty()) cmd += " $s"
            faChart.clear(); send(cmd)
        } wt 1f,
        btn("FA+BLE") {
            var cmd = "RFFAN START"
            val c = faCenterF.str().ifEmpty { freqMhz() }; val s = faStepF.str()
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
