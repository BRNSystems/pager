package dev.brn.h2pager

import android.annotation.SuppressLint
import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.AudioTrack
import android.media.MediaCodec
import android.media.MediaExtractor
import android.media.MediaFormat
import android.media.MediaRecorder
import android.net.Uri
import java.nio.ByteOrder
import kotlin.math.max
import kotlin.math.min

/**
 * Phone side of the pager's music mode (firmware: main/pager_audio.c,
 * format: docs/AUDIO.md).
 *
 *  TX: mic or any audio file Android can decode (mp3/aac/ogg/flac/wav…) →
 *      mono → 8 kHz → IMA-ADPCM frames → BLE audio-in characteristic.
 *      The pager turns that into NFM on the CC1101.
 *  RX: 1-bit 16 kHz bitstream from the audio-out characteristic → filtered
 *      PCM → speaker. It's the CC1101's FSK slicer output, i.e. clipped audio.
 */

/** IMA-ADPCM encoder producing self-contained frames:
 *  [int16 LE first sample][uint8 step index][0][N bytes, low nibble first]
 *  = 1 + 2N samples per frame. */
class ImaEncoder {
    private var pred = 0
    private var idx = 0

    fun encodeFrame(pcm: ShortArray, off: Int, dataBytes: Int): ByteArray {
        val out = ByteArray(4 + dataBytes)
        pred = pcm[off].toInt()
        out[0] = (pred and 0xFF).toByte(); out[1] = ((pred shr 8) and 0xFF).toByte()
        out[2] = idx.toByte(); out[3] = 0
        var s = off + 1
        for (i in 0 until dataBytes) {
            val lo = nibble(pcm[s++].toInt())
            val hi = nibble(pcm[s++].toInt())
            out[4 + i] = (lo or (hi shl 4)).toByte()
        }
        return out
    }

    private fun nibble(sample: Int): Int {
        val step = STEP[idx]
        var diff = sample - pred
        var code = 0
        if (diff < 0) { code = 8; diff = -diff }
        var delta = step shr 3
        if (diff >= step) { code = code or 4; diff -= step; delta += step }
        if (diff >= step shr 1) { code = code or 2; diff -= step shr 1; delta += step shr 1 }
        if (diff >= step shr 2) { code = code or 1; delta += step shr 2 }
        pred = if (code and 8 != 0) pred - delta else pred + delta
        pred = pred.coerceIn(-32768, 32767)
        idx = (idx + INDEX[code]).coerceIn(0, 88)
        return code
    }

    companion object {
        val STEP = intArrayOf(7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
            50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
            253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
            1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
            3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
            11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767)
        val INDEX = intArrayOf(-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8)
    }
}

/** Streams 8 kHz ADPCM to the pager on its own thread, paced in real time. */
class AudioTxStreamer(
    private val context: Context,
    private val frameBytes: () -> Int,             // BLE payload size (MTU - 3)
    private val sendFrame: (ByteArray) -> Unit,
    private val onLog: (String) -> Unit,
) {
    @Volatile private var running = false
    private var thread: Thread? = null
    val isRunning get() = running

    /** Stream sample rate: 8000 NFM, 16000 WIDE, 32000 WFM (matches AUDIO MODE). */
    @Volatile var rate = 8000
    /** Frames go out only after the pager answered "OK AUDIO STREAM" (it
     *  drops anything that arrives before its transmitter is up). */
    @Volatile private var armed = false
    @Volatile private var leadMs = 300
    @Volatile private var dropFrames = 0
    @Volatile private var pacing = false

    /** [send] false = record only (no TX); [recordTo] = also save a WAV. */
    fun startMic(send: Boolean = true, recordTo: java.io.File? = null, rate: Int = 8000) {
        this.rate = rate; armed = !send; start("mic") { mic(send, recordTo) }
    }
    fun startFile(uri: Uri, rate: Int = 8000) { this.rate = rate; armed = false; start("file") { file(uri) } }

    /** Pager accepted the stream at [pagerRate] Hz. */
    fun arm(pagerRate: Int) {
        if (pagerRate != rate) onLog("Pager streams at $pagerRate Hz but the phone encodes $rate Hz: press Apply in Music settings.")
        t0 = System.nanoTime(); sentSamples = 0; leadMs = 300; armed = true
    }
    fun disarm() { armed = false }

    /** "AUDIO FILL <ms>" from the pager, 4x a second: keep its buffer near
     *  250 ms (file: lead the clock more/less; mic: drop a frame if it
     *  creeps up because the two clocks differ). */
    fun onFill(ms: Int) {
        if (pacing) {
            if (ms < 150) leadMs = min(800, leadMs + 30)
            else if (ms > 400) leadMs = max(120, leadMs - 30)
        } else if (ms > 500) dropFrames = 1
    }

    fun stop() {
        running = false
        thread?.join(1500)
        thread = null
    }

    private fun start(name: String, body: () -> Unit) {
        stop()
        running = true
        thread = Thread({
            try { body() } catch (e: Exception) { onLog("Audio $name stopped: ${e.message}") }
            running = false
        }, "audio-tx-$name").apply { start() }
    }

    // ── framing ─────────────────────────────────────────────────────────
    private val enc = ImaEncoder()
    private var pending = ShortArray(4096)
    private var pendingLen = 0
    private var sentSamples = 0L
    private var t0 = 0L

    private fun resetPacing() { pendingLen = 0; sentSamples = 0; t0 = System.nanoTime() }

    /** Queue samples at [rate]; emits whole frames. [pace] throttles file
     *  playback to real time plus an adaptive lead (see [onFill]). */
    private fun push(samples: ShortArray, n: Int, pace: Boolean) {
        pacing = pace
        if (!armed) {
            if (!pace) return                       // mic: nothing to keep yet
            while (running && !armed) Thread.sleep(10)
        }
        if (pendingLen + n > pending.size) pending = pending.copyOf(max(pending.size * 2, pendingLen + n))
        System.arraycopy(samples, 0, pending, pendingLen, n)
        pendingLen += n
        val data = min(max(frameBytes() - 4, 16), 240)
        val per = 1 + 2 * data
        var off = 0
        while (running && pendingLen - off >= per) {
            if (pace) {
                while (running) {
                    val playedSamples = (System.nanoTime() - t0) * rate / 1_000_000_000L
                    if (sentSamples - playedSamples < leadMs.toLong() * rate / 1000) break
                    Thread.sleep(3)
                }
            }
            if (dropFrames > 0) { dropFrames--; off += per; continue }   // clock-drift trim
            sendFrame(enc.encodeFrame(pending, off, data))
            sentSamples += per
            off += per
        }
        System.arraycopy(pending, off, pending, 0, pendingLen - off)
        pendingLen -= off
    }

    // ── mic ─────────────────────────────────────────────────────────────
    @SuppressLint("MissingPermission")
    private fun mic(send: Boolean, recordTo: java.io.File?) {
        // 8/16 kHz straight from the voice path (echo/noise suppression);
        // 32 kHz (WFM) records 48 kHz from the plain mic and resamples.
        val capRate = if (rate <= 16000) rate else 48000
        val source = if (rate <= 16000) MediaRecorder.AudioSource.VOICE_COMMUNICATION else MediaRecorder.AudioSource.MIC
        val min = AudioRecord.getMinBufferSize(capRate, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT)
        val rec = AudioRecord(source, capRate,
            AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT, max(min, 4096))
        val rs = if (capRate != rate) Resampler(rate) else null
        val buf = ShortArray(if (capRate > 16000) 1024 else 512)
        resetPacing()
        val wav = recordTo?.let { WavWriter(it, rate) }
        rec.startRecording()
        onLog(if (send) "Mic → pager streaming (${rate / 1000} kHz ADPCM)" else "Recording mic…")
        try {
            while (running) {
                val n = rec.read(buf, 0, buf.size)
                if (n > 0) {
                    val out = rs?.process(buf.copyOf(n), capRate) ?: buf
                    val m = if (rs != null) out.size else n
                    wav?.write(out, m)
                    if (send) push(out, m, pace = false)
                }
            }
        } finally {
            rec.stop(); rec.release()
            wav?.let { it.close(); onLog("Saved ${it.file.name} (${it.seconds} s)") }
        }
    }

    // ── file (anything MediaCodec decodes) ──────────────────────────────
    private fun file(uri: Uri) {
        resetPacing()
        onLog("File → pager streaming (${rate / 1000} kHz ADPCM)")
        decodeTo(context, uri, rate, { running }) { push(it, it.size, pace = true) }
        onLog(if (running) "File stream finished" else "File stream stopped")
    }
}

fun decodeTo8k(context: Context, uri: Uri, keepGoing: () -> Boolean, onPcm: (ShortArray) -> Unit) =
    decodeTo(context, uri, 8000, keepGoing, onPcm)

/** Decode any Android-supported audio file to mono PCM at [outRate], chunk by chunk. */
fun decodeTo(context: Context, uri: Uri, outRate: Int, keepGoing: () -> Boolean, onPcm: (ShortArray) -> Unit) {
    val ex = MediaExtractor()
    ex.setDataSource(context, uri, null)
    val track = (0 until ex.trackCount).firstOrNull {
        ex.getTrackFormat(it).getString(MediaFormat.KEY_MIME)?.startsWith("audio/") == true
    } ?: run { ex.release(); throw IllegalArgumentException("no audio track") }
    ex.selectTrack(track)
    val fmt = ex.getTrackFormat(track)
    val codec = MediaCodec.createDecoderByType(fmt.getString(MediaFormat.KEY_MIME)!!)
    codec.configure(fmt, null, null, 0)
    codec.start()
    var rate = fmt.getInteger(MediaFormat.KEY_SAMPLE_RATE)
    var ch = fmt.getInteger(MediaFormat.KEY_CHANNEL_COUNT)
    val rs = Resampler(outRate)
    val info = MediaCodec.BufferInfo()
    var inputDone = false
    try {
        while (keepGoing()) {
            if (!inputDone) {
                val ii = codec.dequeueInputBuffer(10_000)
                if (ii >= 0) {
                    val n = ex.readSampleData(codec.getInputBuffer(ii)!!, 0)
                    if (n < 0) {
                        codec.queueInputBuffer(ii, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
                        inputDone = true
                    } else {
                        codec.queueInputBuffer(ii, 0, n, ex.sampleTime, 0); ex.advance()
                    }
                }
            }
            val oi = codec.dequeueOutputBuffer(info, 10_000)
            if (oi == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                codec.outputFormat.let {
                    rate = it.getInteger(MediaFormat.KEY_SAMPLE_RATE)
                    ch = it.getInteger(MediaFormat.KEY_CHANNEL_COUNT)
                }
            } else if (oi >= 0) {
                val sb = codec.getOutputBuffer(oi)!!.order(ByteOrder.LITTLE_ENDIAN).asShortBuffer()
                val frames = sb.remaining() / ch
                val mono = ShortArray(frames)
                for (f in 0 until frames) {
                    var acc = 0
                    for (c in 0 until ch) acc += sb.get(f * ch + c)
                    mono[f] = (acc / ch).toShort()
                }
                codec.releaseOutputBuffer(oi, false)
                onPcm(rs.process(mono, rate))
                if (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) break
            }
        }
    } finally { codec.stop(); codec.release(); ex.release() }
}

/** Low-passed linear resampler to [outRate] (cutoff ≈ 0.42·outRate, which
 *  is 3.4 kHz at 8 kHz — NFM passes ~3 kHz anyway). */
private class Resampler(private val outRate: Int) {
    private var pos = 0.0
    private var last = 0f
    private var lp = 0f
    private var lp2 = 0f
    fun process(inp: ShortArray, rate: Int): ShortArray {
        val step = rate.toDouble() / outRate
        val fc = min(0.42 * outRate, 0.45 * rate)
        val a = (1.0 - kotlin.math.exp(-2.0 * Math.PI * fc / rate)).toFloat()
        val filt = FloatArray(inp.size)
        for (i in inp.indices) { lp += a * (inp[i] - lp); lp2 += a * (lp - lp2); filt[i] = lp2 }
        val out = ArrayList<Short>(inp.size / max(1, step.toInt()) + 2)
        while (pos < inp.size) {
            val i = pos.toInt(); val fr = (pos - i).toFloat()
            val s0 = if (i == 0) last else filt[i - 1]
            val s1 = filt[i]
            out.add((s0 + (s1 - s0) * fr).toInt().coerceIn(-32768, 32767).toShort())
            pos += step
        }
        pos -= inp.size
        if (inp.isNotEmpty()) last = filt[inp.size - 1]
        return out.toShortArray()
    }
}

/** Whole file → mono IMA-ADPCM .wav at [rate] (256-byte blocks), in memory.
 *  ~4 KB per second at 8 kHz (the pager's 2.5 MB holds ~10 min), 8 KB/s at
 *  16 kHz, 16 KB/s at 32 kHz. */
fun convertToImaWav(context: Context, uri: Uri, rate: Int = 8000, maxSeconds: Int = 900): ByteArray {
    val block = 256; val data = block - 4; val per = 1 + 2 * data   // 505 samples/block
    val enc = ImaEncoder()
    val body = java.io.ByteArrayOutputStream()
    var pend = ShortArray(0)
    var total = 0L
    decodeTo(context, uri, rate, { total < maxSeconds.toLong() * rate }) { pcm ->
        pend += pcm; total += pcm.size
        var off = 0
        while (pend.size - off >= per) { body.write(enc.encodeFrame(pend, off, data)); off += per }
        pend = pend.copyOfRange(off, pend.size)
    }
    if (pend.isNotEmpty()) body.write(enc.encodeFrame(pend.copyOf(per), 0, data))
    val bytes = body.toByteArray()
    val blocks = bytes.size / block
    val hdr = java.nio.ByteBuffer.allocate(60).order(ByteOrder.LITTLE_ENDIAN)
    hdr.put("RIFF".toByteArray()).putInt(52 + bytes.size).put("WAVE".toByteArray())
    hdr.put("fmt ".toByteArray()).putInt(20)
        .putShort(0x11).putShort(1).putInt(rate).putInt(rate * block / per)
        .putShort(block.toShort()).putShort(4).putShort(2).putShort(per.toShort())
    hdr.put("fact".toByteArray()).putInt(4).putInt(blocks * per)
    hdr.put("data".toByteArray()).putInt(bytes.size)
    return hdr.array() + bytes
}

/** Plays the pager's 1-bit RX stream (16 kHz, MSB first). */
class RxAudioPlayer {
    private var track: AudioTrack? = null
    private var lp1 = 0f
    private var lp2 = 0f
    private var hp = 0f
    private var hpPrev = 0f

    val isPlaying get() = track != null

    fun start() {
        if (track != null) return
        val rate = 16000
        val min = AudioTrack.getMinBufferSize(rate, AudioFormat.CHANNEL_OUT_MONO, AudioFormat.ENCODING_PCM_16BIT)
        track = AudioTrack.Builder()
            .setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
                .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH).build())
            .setAudioFormat(AudioFormat.Builder().setSampleRate(rate)
                .setChannelMask(AudioFormat.CHANNEL_OUT_MONO).setEncoding(AudioFormat.ENCODING_PCM_16BIT).build())
            .setBufferSizeInBytes(max(min, 8192))
            .setTransferMode(AudioTrack.MODE_STREAM).build()
            .also { it.play() }
    }

    @Volatile private var wav: WavWriter? = null
    fun record(to: java.io.File?) { wav?.close(); wav = to?.let { WavWriter(it, 16000) } }
    /** Stops playback; returns the finished recording, if any. */
    fun stop(): java.io.File? {
        track?.run { stop(); release() }; track = null
        val w = wav; wav = null; w?.close(); return w?.file
    }

    fun feed(bits: ByteArray) {
        val t = track ?: return
        val out = ShortArray(bits.size * 8)
        var o = 0
        for (b in bits) for (k in 7 downTo 0) {
            val x = if ((b.toInt() shr k) and 1 == 1) 1f else -1f
            lp1 += 0.45f * (x - lp1)          // two one-pole LPFs ≈ 3 kHz
            lp2 += 0.45f * (lp1 - lp2)
            val y = lp2 - hpPrev + 0.995f * hp // DC block
            hpPrev = lp2; hp = y
            out[o++] = (y * 12000f).toInt().coerceIn(-32768, 32767).toShort()
        }
        t.write(out, 0, out.size, AudioTrack.WRITE_NON_BLOCKING)
        wav?.write(out, out.size)
    }
}

/** Minimal 16-bit mono PCM WAV writer; header is patched on close. */
class WavWriter(val file: java.io.File, private val rate: Int) {
    private val raf = java.io.RandomAccessFile(file, "rw").apply { setLength(0); write(ByteArray(44)) }
    private var bytes = 0L
    val seconds get() = bytes / 2 / rate

    @Synchronized fun write(pcm: ShortArray, n: Int) {
        val b = java.nio.ByteBuffer.allocate(n * 2).order(ByteOrder.LITTLE_ENDIAN)
        for (i in 0 until n) b.putShort(pcm[i])
        raf.write(b.array()); bytes += n * 2
    }

    @Synchronized fun close() {
        val h = java.nio.ByteBuffer.allocate(44).order(ByteOrder.LITTLE_ENDIAN)
        h.put("RIFF".toByteArray()).putInt((36 + bytes).toInt()).put("WAVE".toByteArray())
        h.put("fmt ".toByteArray()).putInt(16).putShort(1).putShort(1).putInt(rate).putInt(rate * 2)
            .putShort(2).putShort(16)
        h.put("data".toByteArray()).putInt(bytes.toInt())
        raf.seek(0); raf.write(h.array()); raf.close()
    }
}

/** Where phone-side recordings live (Android/data/…/files/Music/recordings). */
fun recordingsDir(context: Context): java.io.File =
    java.io.File(context.getExternalFilesDir(android.os.Environment.DIRECTORY_MUSIC), "recordings").apply { mkdirs() }

fun newRecording(context: Context, prefix: String): java.io.File =
    java.io.File(recordingsDir(context), "${prefix}_${java.text.SimpleDateFormat("yyyyMMdd_HHmmss", java.util.Locale.US).format(java.util.Date())}.wav")
