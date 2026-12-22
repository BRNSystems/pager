package dev.brn.h2pager

import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.text.InputType
import android.view.View
import android.view.ViewGroup
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.Spinner
import android.widget.TextView

/**
 * Small hand-rolled view-building DSL (no XML layouts in this app) used
 * by Panels.kt. Extension functions on MainActivity so they can live in
 * their own file -- see the split note above MainActivity.onCreate.
 */

internal val MainActivity.MATCH: Int get() = ViewGroup.LayoutParams.MATCH_PARENT

internal fun MainActivity.dp(n: Int) = (n * resources.displayMetrics.density).toInt()

internal fun MainActivity.roundRect(color: Int, radiusPx: Int) = GradientDrawable().apply {
    setColor(color); cornerRadius = radiusPx.toFloat()
}

internal fun MainActivity.circle(color: Int) = GradientDrawable().apply {
    shape = GradientDrawable.OVAL; setColor(color)
}

internal fun MainActivity.cardBg() = GradientDrawable().apply {
    setColor(Color.parseColor("#161b22"))
    cornerRadius = dp(6).toFloat()
    setStroke(dp(1), Color.parseColor("#30363d"))
}

internal fun MainActivity.sectionLabel(text: String) = TextView(this).apply {
    this.text = text; textSize = 12f
    setTextColor(Color.parseColor("#8b949e"))
    setPadding(0, dp(14), 0, dp(4))
    tag = SECTION_TAG
}

internal const val SECTION_TAG = "section"

internal fun MainActivity.divider() = View(this).apply {
    tag = DIVIDER_TAG
    layoutParams = LinearLayout.LayoutParams(MATCH, dp(1)).also { it.topMargin = dp(10); it.bottomMargin = dp(2) }
    setBackgroundColor(Color.parseColor("#21262d"))
}

internal fun MainActivity.spacer(h: Int = dp(8)) = View(this).apply {
    layoutParams = LinearLayout.LayoutParams(1, h)
}

/** Small label chip: used as inline field labels. */
internal fun MainActivity.chip(text: String) = TextView(this).apply {
    this.text = text; textSize = 11f; setPadding(dp(2), 0, dp(6), 0)
    setTextColor(Color.parseColor("#8b949e"))
    layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT)
}

internal fun MainActivity.spin(items: Array<String>) = Spinner(this).apply {
    adapter = ArrayAdapter(this@spin, android.R.layout.simple_spinner_dropdown_item, items)
}

internal fun MainActivity.field(hint: String, type: Int = InputType.TYPE_CLASS_TEXT) = EditText(this).apply {
    this.hint = hint; inputType = type
    setTextColor(Color.WHITE); setHintTextColor(Color.parseColor("#555555"))
    background = roundRect(Color.parseColor("#161b22"), dp(6))
    setPadding(dp(10), dp(10), dp(10), dp(10))
}

internal fun MainActivity.hrow(vararg views: View): LinearLayout {
    val l = LinearLayout(this).apply {
        orientation = LinearLayout.HORIZONTAL
        layoutParams = LinearLayout.LayoutParams(MATCH, ViewGroup.LayoutParams.WRAP_CONTENT).also { it.topMargin = dp(4) }
    }
    views.forEach { l.addView(it) }
    return l
}

internal infix fun View.wt(w: Float): View {
    layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, w)
    return this
}
internal infix fun Spinner.wt(w: Float): Spinner {
    layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, w)
    return this
}

/** Secondary button — dark fill. Added to actionButtons (enabled on connect). */
internal fun MainActivity.btn(label: String, action: () -> Unit): Button {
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
internal fun MainActivity.btn(label: String, cmd: String) = btn(label) { send(cmd) }

/** Primary button — accent green fill. Added to actionButtons. */
internal fun MainActivity.primaryBtn(label: String, action: () -> Unit): Button {
    val b = Button(this).apply {
        text = label; isEnabled = false; textSize = 12f
        setPadding(dp(4), dp(2), dp(4), dp(2))
        background = roundRect(Color.parseColor("#1a4731"), dp(6))
        setTextColor(Color.parseColor("#3fb950"))
        setOnClickListener { action() }
    }
    actionButtons.add(b); return b
}

internal fun MainActivity.freqMhz(): String {
    val sel = freqSpinner.selectedItem as String
    return if (sel.startsWith("Custom")) freqCustomField.str()
           else sel.substringBefore(" ")
}

internal fun MainActivity.setProtoSpinner(proto: String) {
    @Suppress("UNCHECKED_CAST")
    val idx = (protoSpinner.adapter as ArrayAdapter<String>).getPosition(proto.uppercase())
    if (idx >= 0) protoSpinner.setSelection(idx)
}

internal fun MainActivity.promptNum(hint: String, onOk: (String) -> Unit) {
    val input = EditText(this).apply { this.hint = hint; inputType = InputType.TYPE_CLASS_NUMBER }
    android.app.AlertDialog.Builder(this)
        .setTitle(hint).setView(input)
        .setPositiveButton("OK") { _, _ -> val v = input.text.toString().trim(); if (v.isNotEmpty()) onOk(v) }
        .setNegativeButton("Cancel", null).show()
}

internal fun EditText.str(): String = text.toString().trim()

internal const val DIVIDER_TAG = "divider"

/** A section's reply box: a label (for visibility checks) plus the text view. */
internal class ReplyBox(val label: View, val view: TextView, val lines: ArrayDeque<String> = ArrayDeque())

/** Command keyword -> section titles whose buttons can issue it. The first
 *  title whose section is on screen wins (RFPLAY exists on two tabs). */
internal val REPLY_ROUTES: Map<String, List<String>> = mapOf(
    "SEND" to listOf("Send a Page"), "MYRIC" to listOf("Send a Page"), "STATUS" to listOf("Send a Page"),
    "HIST" to listOf("History & Filter"), "RICS" to listOf("History & Filter"),
    "FILTER" to listOf("History & Filter"), "CLEAR" to listOf("History & Filter"),
    "SLEEP" to listOf("Power"),
    "RFWAIT" to listOf("SubGHz Live"), "RFSAVEB" to listOf("SubGHz Live"),
    "RFSTREAM" to listOf("SubGHz Live", "RF Raw Capture"),
    "RFPLAY" to listOf("SubGHz Live", "RF Raw Capture"),
    "RFDECODE" to listOf("SubGHz Live", "RF Raw Capture"),
    "RFREC" to listOf("Long Recording (to flash, unattended)"),
    "RFHUNT" to listOf("RF Hunter"),
    "RFCAP" to listOf("RF Raw Capture"), "RFSAVE" to listOf("RF Raw Capture"),
    "RFCODESEND" to listOf("Fixed-code TX"),
    "RFLOG" to listOf("RF Logger"), "RFLOGREAD" to listOf("RF Logger"),
    "RFLOGCLEAR" to listOf("RF Logger"), "RFLOGPLAY" to listOf("RF Logger"),
    "RFSCAN" to listOf("Frequency Scanner"), "RFFAN" to listOf("Frequency Analyzer"),
    "AUDIO" to listOf("Music Mode", "Play from the pager", "Stream from the phone",
                      "Store songs on the pager", "Listen (RX, experimental)"),
    "RFLS" to listOf("Device Files (.sub / .ook)"), "RFLOAD" to listOf("Device Files (.sub / .ook)"),
    "RFRM" to listOf("Device Files (.sub / .ook)"), "RFGET" to listOf("Device Files (.sub / .ook)"),
    "RFPUT" to listOf("Device Files (.sub / .ook)"),
    "SCRIPT" to listOf("Device Scripts (.scr)"),
    "RFROLLREPLAY" to listOf("Rolling-code Gimmick Replay"),
    "RFBRUTE" to listOf("Fixed-code Bruteforce"),
    "RFCAT" to listOf("rfcat-compatible Bridge"),
    "BUZZER" to listOf("Buzzer"),
    "RFTESTSIG" to listOf("RF Test-Signal Generator (SDR testing — NOT jamming)"),
)

/** Insert a (hidden until used) reply box at the end of every section of a panel. */
internal fun MainActivity.addReplyBoxes(inner: LinearLayout) {
    val kids = (0 until inner.childCount).map { inner.getChildAt(it) }
    var label: TextView? = null
    var insertAt = 0
    val out = mutableListOf<Pair<Int, ReplyBox>>()
    fun close(idx: Int) {
        val l = label ?: return
        val tv = TextView(this).apply {
            setTextColor(Color.parseColor("#c9d1d9")); textSize = 11f
            typeface = Typeface.MONOSPACE; setPadding(dp(10), dp(8), dp(10), dp(8))
            background = cardBg(); visibility = View.GONE
            setTextIsSelectable(true)
            layoutParams = LinearLayout.LayoutParams(MATCH, ViewGroup.LayoutParams.WRAP_CONTENT)
                .also { it.topMargin = dp(6) }
        }
        val box = ReplyBox(l, tv)
        replyBoxes[l.text.toString()] = box
        out += idx to box
    }
    kids.forEachIndexed { i, v ->
        when (v.tag) {
            SECTION_TAG -> { label = v as TextView }
            DIVIDER_TAG -> { close(i); label = null }
        }
    }
    close(kids.size)
    // insert back-to-front so earlier indexes stay valid
    out.sortedByDescending { it.first }.forEach { (idx, box) -> inner.addView(box.view, idx) }
}
