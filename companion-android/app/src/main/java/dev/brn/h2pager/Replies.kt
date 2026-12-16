package dev.brn.h2pager

import android.view.View

/**
 * Turns raw device reply lines into readable one-liners for the per-section
 * reply boxes, and pushes any data a reply carries into the matching UI
 * fields (frequency, RIC, protocol/code/T, analyzer center/step, ...).
 *
 * The raw line is always still written to the Log tab; this only changes
 * what the section shows. Prefix glyphs drive the colour in renderReply():
 * ✓ done, ✗ error, ⚠ warning, … in progress, • information.
 */

private fun hzToMhz(hz: String) = "%.3f".format((hz.toLongOrNull() ?: 0L) / 1e6)
private fun plural(n: String, w: String) = "$n $w" + if (n == "1") "" else "s"

private class Rule(val re: Regex, val fn: MainActivity.(MatchResult) -> String)

private fun rule(p: String, fn: MainActivity.(MatchResult) -> String) = Rule(Regex(p), fn)

/** Fill the fixed-code form from a decoded/logged code. */
private fun MainActivity.fillCode(proto: String, code: String, t: String?) = runOnUiThread {
    setProtoSpinner(proto); codeField.setText(code)
    if (!t.isNullOrEmpty()) txTField.setText(t)
}

private fun MainActivity.fillFreq(mhz: String) = runOnUiThread { applyFrequency(mhz) }

private val RULES: List<Rule> = listOf(
    // ── errors / generic states ───────────────────────────────────────
    rule("""^ERR USAGE:? ?(.*)$""") { "✗ Usage: ${it.groupValues[1]}" },
    rule("""^ERR (.+)$""") { "✗ ${it.groupValues[1].lowercase().replaceFirstChar { c -> c.uppercase() }}" },
    rule("""^EMPTY$""") { "• Nothing stored" },
    rule("""^OK$""") { "✓ Done" },
    rule("""^OK CLEARED$""") { "✓ Cleared" },
    rule("""^OK SENT \(probably rejected.*""") { "⚠ Sent — a rolling-code receiver will reject it" },
    rule("""^OK SENT (\d+) TIMES?$""") { "✓ Transmitted ×${it.groupValues[1]}" },
    rule("""^OK SENT$""") { "✓ Transmitted" },
    rule("""^SENDING \(REPEAT\)$""") { "… Transmitting (held)" },
    rule("""^SENDING DEBRUIJN (\S+) (\d+)-bit \((\d+) codes in (\d+) bits, vs (\d+) bits framed\)""") {
        "… De Bruijn ${it.groupValues[1]} ${it.groupValues[2]}-bit: ${it.groupValues[3]} codes in " +
        "${it.groupValues[4]} bits (framed would be ${it.groupValues[5]})" },
    rule("""^SENDING (CW|CHIRP|NOISE) FOR (\d+) s ON (\d+) Hz""") {
        "… Test signal ${it.groupValues[1]} for ${it.groupValues[2]} s @ ${hzToMhz(it.groupValues[3])} MHz" },
    rule("""^SENDING$""") { "… Transmitting" },
    rule("""^CAPTURING$""") { "… Capturing" },
    rule("""^PLAYING \(REPEAT\)$""") { "… Replaying (held)" },
    rule("""^PLAYING (\S+) ([0-9A-Fa-f]+)$""") { "… Replaying ${it.groupValues[1]} ${it.groupValues[2]}" },
    rule("""^PLAYING$""") { "… Replaying" },
    rule("""^OK PLAYED (\d+) TIMES?$""") { "✓ Replayed ×${it.groupValues[1]}" },
    // ── pager ─────────────────────────────────────────────────────────
    rule("""^RX (\d+) F(\d+) (.*)$""") {
        val ric = it.groupValues[1]
        runOnUiThread { if (ricField.str().isEmpty()) ricField.setText(ric) }
        "• Page to $ric: ${it.groupValues[3]}" },
    rule("""^FREQ ([\d.]+) MHZ MYRIC (\d+) FILTER (ALL|MY) BAUD (\d+) HIST (\d+)(?: BAT (\d+)%)?""") {
        "• ${it.groupValues[1]} MHz · my RIC ${it.groupValues[2]} · filter ${it.groupValues[3]} · " +
        "${it.groupValues[4]} baud · ${it.groupValues[5]} stored" +
        (if (it.groupValues[6].isNotEmpty()) " · battery ${it.groupValues[6]}%" else "") },
    rule("""^SLEEP (ON|OFF)$""") { "✓ Light sleep ${it.groupValues[1]}" },
    // ── capture / decode ──────────────────────────────────────────────
    rule("""^RFCAP (\d+) (\d+)$""") {
        fillFreq(hzToMhz(it.groupValues[2]))
        "✓ Captured ${plural(it.groupValues[1], "pulse")} @ ${hzToMhz(it.groupValues[2])} MHz" },
    rule("""^OK CAPTURED (\d+) PULSES$""") { "✓ Captured ${it.groupValues[1]} pulses" },
    rule("""^RFDEC (\S+) CODE=([0-9A-Fa-f]+) T=(\d+)us REP=(\d+)""") {
        fillCode(it.groupValues[1], it.groupValues[2], it.groupValues[3])
        "✓ Decoded ${it.groupValues[1]} ${it.groupValues[2]} · T ${it.groupValues[3]} µs · ×${it.groupValues[4]}" },
    rule("""^([A-Z0-9\-]+) ([0-9A-Fa-f]+) T=(\d+) REPEATS=(\d+) BITS=(\d+)""") {
        fillCode(it.groupValues[1], it.groupValues[2], it.groupValues[3])
        "✓ Decoded ${it.groupValues[1]} ${it.groupValues[2]} · T ${it.groupValues[3]} µs · " +
        "${it.groupValues[5]} bits · ×${it.groupValues[4]}" },
    rule("""^AUTO-SAVED (\S+) \((\d+) pulses\)""") { "✓ Auto-saved ${it.groupValues[1]} (${it.groupValues[2]} pulses)" },
    rule("""^AUTO(?:-SAVED)? (\S+) ([0-9A-Fa-f]+)""") { "✓ Auto-decoded ${it.groupValues[1]} ${it.groupValues[2]}" },
    rule("""^TRIMMED (\d+) -> (\d+) PULSES""") { "✓ Noise removed: ${it.groupValues[1]} → ${it.groupValues[2]} pulses" },
    rule("""^ROLLING CODE SUSPECTED \((.*)\)""") { "⚠ Rolling code suspected: ${it.groupValues[1]}" },
    rule("""^CAPTURE LOOKS LIKE: (.*)$""") { "• Capture looks like: ${it.groupValues[1]}" },
    rule("""^RFLOOP TRIES=(\d+) CAP=(\d+) MS""") { "… Trying up to ${it.groupValues[1]}× (${it.groupValues[2]} ms each)" },
    rule("""^RFLOOP #(\d+) PULSES=(\d+)""") { "… Attempt ${it.groupValues[1]}: ${it.groupValues[2]} pulses" },
    rule("""^RFLOOP NO DECODE""") { "✗ No decode after all tries" },
    rule("""^RFWAIT LISTEN (\d+)s AT (\d+) HZ""") {
        fillFreq(hzToMhz(it.groupValues[2]))
        "… Listening ${it.groupValues[1]} s @ ${hzToMhz(it.groupValues[2])} MHz" },
    rule("""^RFWAIT SIGNAL$""") { "✓ Signal detected" },
    rule("""^RFWAIT TIMEOUT$""") { "✗ Timed out — no signal" },
    // ── stream / record ───────────────────────────────────────────────
    rule("""^RFSTREAM ON (\d+) HZ(.*)$""") {
        fillFreq(hzToMhz(it.groupValues[1]))
        "… Streaming @ ${hzToMhz(it.groupValues[1])} MHz${it.groupValues[2]}" },
    rule("""^RFSTREAM OFF SAVED (\S+) COUNT=(\d+)""") { "✓ Stream stopped, saved ${it.groupValues[1]} (${it.groupValues[2]} pulses)" },
    rule("""^RFSTREAM (ON|OFF)$""") { if (it.groupValues[1] == "ON") "… Streaming" else "✓ Stream stopped" },
    rule("""^OK REC START (\S+) (\d+) HZ""") {
        fillFreq(hzToMhz(it.groupValues[2]))
        "… Recording ${it.groupValues[1]} @ ${hzToMhz(it.groupValues[2])} MHz" },
    rule("""^OK REC START (\S+)""") { "… Recording ${it.groupValues[1]}" },
    rule("""^OK REC STOP (\S+) COUNT=(\d+)""") { "✓ Recording saved: ${it.groupValues[1]} (${it.groupValues[2]} pulses)" },
    rule("""^REC ON (\S+) COUNT=(\d+)""") { "… Recording ${it.groupValues[1]}: ${it.groupValues[2]} pulses so far" },
    rule("""^REC OFF$""") { "• Not recording" },
    // ── buffer / files ────────────────────────────────────────────────
    rule("""^RFBUF SIZE=(\d+) FREQ=(\d+)""") {
        fillFreq(hzToMhz(it.groupValues[2]))
        "• Buffer ${it.groupValues[1]} pulses @ ${hzToMhz(it.groupValues[2])} MHz" },
    rule("""^OK FREQ (\d+)$""") { fillFreq(hzToMhz(it.groupValues[1])); "✓ Buffer frequency ${hzToMhz(it.groupValues[1])} MHz" },
    rule("""^OK SIZE=(\d+)$""") { "✓ Buffer holds ${it.groupValues[1]} pulses" },
    rule("""^OK SAVED (\S+) \((\d+) pulses\)""") { "✓ Saved ${it.groupValues[1]} (${it.groupValues[2]} pulses)" },
    rule("""^OK SAVED (\S+) \((\d+) lines\)""") { "✓ Uploaded ${it.groupValues[1]} (${it.groupValues[2]} lines)" },
    rule("""^OK LOADED (\S+) \((\d+) pulses, (\d+) Hz\)""") {
        fillFreq(hzToMhz(it.groupValues[3]))
        "✓ Loaded ${it.groupValues[1]} (${it.groupValues[2]} pulses @ ${hzToMhz(it.groupValues[3])} MHz)" },
    rule("""^OK DELETED (\S+)""") { "✓ Deleted ${it.groupValues[1]}" },
    rule("""^OK (\d+) FILES$""") { "✓ ${plural(it.groupValues[1], "file")}" },
    rule("""^PUT START (\S+)""") { "… Uploading ${it.groupValues[1]}" },
    // ── hunt ──────────────────────────────────────────────────────────
    rule("""^RFHUNT START MINS=(\d+) MIN_HITS=(\d+) CAP=(\d+) MS""") {
        "… Hunting${if (it.groupValues[1] == "0") "" else " ${it.groupValues[1]} min"}, " +
        "≥${it.groupValues[2]} hits, ${it.groupValues[3]} ms captures" },
    rule("""^RFHUNT ON CODES=(\d+) MIN_HITS=(\d+)""") { "… Hunt running: ${it.groupValues[1]} codes so far (≥${it.groupValues[2]} hits)" },
    rule("""^RFHUNT OFF CODES=(\d+)""") { "✓ Hunt stopped: ${it.groupValues[1]} codes" },
    rule("""^RFHUNT DONE CODES=(\d+) CONFIRMED=(\d+)""") { "✓ Hunt done: ${it.groupValues[1]} codes, ${it.groupValues[2]} confirmed" },
    rule("""^OK HUNT CLEARED$""") { "✓ Hunt results cleared" },
    // ── logger ────────────────────────────────────────────────────────
    rule("""^OK LOGGER (ON|OFF)$""") { "✓ Logger ${it.groupValues[1]}" },
    rule("""^LOGGER (ON|OFF), (\d+) STORED""") { "• Logger ${it.groupValues[1]}, ${it.groupValues[2]} stored" },
    rule("""^LOG#(\d+) (\S+) ([0-9A-Fa-f]+) T=(\d+) ([\d.]+)MHZ COUNT=(\d+)(.*)?$""") {
        fillCode(it.groupValues[2], it.groupValues[3], it.groupValues[4])
        val extra = it.groupValues[7].let { x ->
            buildString {
                val gpsM = Regex("""GPS=([-\d.]+),([-\d.]+)""").find(x)
                if (gpsM != null) append(" · %.4f,%.4f".format(gpsM.groupValues[1].toDoubleOrNull() ?: 0.0, gpsM.groupValues[2].toDoubleOrNull() ?: 0.0))
            }
        }
        "#${it.groupValues[1]}  ${it.groupValues[2]} ${it.groupValues[3]} · T ${it.groupValues[4]} µs · " +
        "${it.groupValues[5]} MHz · seen ${it.groupValues[6]}×$extra" },
    rule("""^RFLOG (NEW|UPD) (\S+) CODE=([0-9A-Fa-f]+) FREQ=(\d+)(.*)$""") {
        val op = if (it.groupValues[1] == "NEW") "New" else "Updated"
        val gpsM = Regex("""GPS=([-\d.]+),([-\d.]+)""").find(it.groupValues[5])
        val gps = if (gpsM != null) " @ %.4f,%.4f".format(gpsM.groupValues[1].toDoubleOrNull() ?: 0.0, gpsM.groupValues[2].toDoubleOrNull() ?: 0.0) else ""
        "$op ${it.groupValues[2]} ${it.groupValues[3]} · ${hzToMhz(it.groupValues[4])} MHz$gps" },
    rule("""^RFHUNT NEW (\S+) ([0-9A-Fa-f]+) T=(\d+) HITS=(\d+)(.*)$""") {
        fillCode(it.groupValues[1], it.groupValues[2], it.groupValues[3])
        val gpsM = Regex("""GPS=([-\d.]+),([-\d.]+)""").find(it.groupValues[5])
        val gps = if (gpsM != null) " @ %.4f,%.4f".format(gpsM.groupValues[1].toDoubleOrNull() ?: 0.0, gpsM.groupValues[2].toDoubleOrNull() ?: 0.0) else ""
        "Hunt: ${it.groupValues[1]} ${it.groupValues[2]} · T ${it.groupValues[3]} µs · ×${it.groupValues[4]}$gps" },
    rule("""^RXGPS RIC=(\d+) FREQ=(\d+) RSSI=(-?\d+) LAT=([-\d.]+) LON=([-\d.]+) TIME=(\d+)""") {
        "• Page RIC ${it.groupValues[1]} @ %.4f,%.4f RSSI ${it.groupValues[3]} dBm".format(
            it.groupValues[4].toDoubleOrNull() ?: 0.0, it.groupValues[5].toDoubleOrNull() ?: 0.0) },
    rule("""^OK GPS ([-\d.]+) ([-\d.]+)""") { "✓ GPS %.5f, %.5f".format(it.groupValues[1].toDoubleOrNull() ?: 0.0, it.groupValues[2].toDoubleOrNull() ?: 0.0) },
    rule("""^GPS ([-\d.]+) ([-\d.]+) TIME=(\d+)$""") { "• GPS %.5f, %.5f".format(it.groupValues[1].toDoubleOrNull() ?: 0.0, it.groupValues[2].toDoubleOrNull() ?: 0.0) },
    rule("""^GPS NONE TIME=(\d+)$""") { "• GPS not set" },
    rule("""^REMOTE (\w+) (\S+) ([0-9A-Fa-f]+) T=(\d+) RPT=(\d+)""") {
        fillCode(it.groupValues[2], it.groupValues[3], it.groupValues[4])
        "• ${it.groupValues[1]}: ${it.groupValues[2]} ${it.groupValues[3]} · T ${it.groupValues[4]} µs · ×${it.groupValues[5]}" },
    rule("""^OK REMOTE (SAVED|ADDED|DELETED) (\S+)""") { "✓ Remote ${it.groupValues[2]} ${it.groupValues[1].lowercase()}" },
    rule("""^OK DUMP DONE$""") { "✓ Dump complete" },
    rule("""^OK LOG CLEARED$""") { "✓ Log cleared" },
    // ── scan / analyzer / preset ──────────────────────────────────────
    rule("""^SCAN (\d+)-(\d+) step (\d+) Hz""") {
        "… Scanning ${hzToMhz(it.groupValues[1])}–${hzToMhz(it.groupValues[2])} MHz, step ${it.groupValues[3].toLong() / 1000} kHz" },
    rule("""^SCAN DONE$""") { "✓ Scan complete" },
    rule("""^RFFAN (?:ON|\w+) CENTER (\d+) STEP (\d+)""") {
        val c = hzToMhz(it.groupValues[1]); val s = (it.groupValues[2].toLong() / 1000).toString()
        runOnUiThread { faCenterField.setText(c); faStepField.setText(s) }
        "… Analyzer @ $c MHz, step $s kHz" },
    rule("""^RFFAN OFF$""") { "✓ Analyzer stopped" },
    rule("""^FA DONE$""") { "✓ Sweep complete" },
    rule("""^PRESETS: (.*)$""") { "• Presets: ${it.groupValues[1].replace(",", ", ")}" },
    rule("""^OK PRESET (\S+)""") { "✓ Preset ${it.groupValues[1]} applied" },
    // ── low level ─────────────────────────────────────────────────────
    rule("""^PEEK ([0-9A-Fa-f]+)=([0-9A-Fa-f]+)""") { "• Register 0x${it.groupValues[1]} = 0x${it.groupValues[2]}" },
    rule("""^OK MARCSTATE=([0-9A-Fa-f]+)""") { "✓ MARCSTATE 0x${it.groupValues[1]}" },
    rule("""^OK PKTCFG$""") { "✓ Packet mode configured" },
    rule("""^RX ([0-9A-Fa-f]+) RSSI=(-?\d+) LQI=(\d+) CRC=(\S+)""") {
        "✓ Packet ${it.groupValues[1]} · RSSI ${it.groupValues[2]} dBm · LQI ${it.groupValues[3]} · CRC ${it.groupValues[4]}" },
    // ── bruteforce ────────────────────────────────────────────────────
    rule("""^OK BRUTE STARTED (\S+) (\d+) codes""") { "… Bruteforce ${it.groupValues[1]}: ${it.groupValues[2]} codes" },
    rule("""^BRUTE RUNNING (\S+) (\d+)/(\d+) LAST=([0-9A-Fa-f]+)""") {
        val pct = it.groupValues[2].toLong() * 100 / it.groupValues[3].toLong().coerceAtLeast(1)
        "… ${it.groupValues[1]} ${it.groupValues[2]}/${it.groupValues[3]} ($pct%) · last ${it.groupValues[4]}" },
    rule("""^BRUTE DONE, LAST=([0-9A-Fa-f]+)""") { "✓ Bruteforce done, last code ${it.groupValues[1]}" },
    rule("""^BRUTE IDLE$""") { "• Bruteforce idle" },
    rule("""^OK STOPPED$""") { "✓ Stopped" },
    // ── scripts / bridge ──────────────────────────────────────────────
    rule("""^SCRIPT START (\S+)""") { "… Running ${it.groupValues[1]}" },
    rule("""^SCRIPT DONE$""") { "✓ Script finished" },
    rule("""^SCRIPT RUNNING$""") { "… Script running" },
    rule("""^SCRIPT IDLE$""") { "• No script running" },
    rule("""^SCRIPT STOPPED$""") { "✓ Script stopped" },
    rule("""^OK RFCAT ON""") { "✓ rfcat bridge ON" },
    rule("""^OK RFCAT OFF""") { "✓ rfcat bridge OFF" },
    rule("""^RFCAT (ON|OFF)$""") { "• rfcat bridge ${it.groupValues[1]}" },
)

/** Readable form of [line] for the reply box (raw line if nothing matches). */
internal fun MainActivity.interpretReply(line: String): String {
    for (r in RULES) r.re.find(line.trim())?.let { return r.fn(this, it) }
    return line
}

/** Select the frequency in the shared selector, or fall back to Custom. UI thread. */
internal fun MainActivity.applyFrequency(mhz: String) {
    val f = mhz.toDoubleOrNull() ?: return
    val ad = freqSpinner.adapter
    for (i in 0 until ad.count) {
        val v = (ad.getItem(i) as String).substringBefore(" ").toDoubleOrNull() ?: continue
        if (kotlin.math.abs(v - f) < 0.0005) { freqSpinner.setSelection(i); return }
    }
    freqSpinner.setSelection(ad.count - 1)       // Custom…
    freqCustomField.setText(mhz)
    freqCustomField.visibility = View.VISIBLE
}
