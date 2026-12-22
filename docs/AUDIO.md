# Music mode, walkie-talkie and audio RX

`main/pager_audio.c` turns the CC1101 into a small narrow-band FM (NFM)
voice/music transmitter. The phone app adds live streaming, recording and a
push-to-talk walkie mode on top of it.

## How it works (CC1101 has no analog FM input)

In asynchronous 2-FSK mode the carrier sits at `f + DEV` while GDO0 is high
and at `f − DEV` while it is low. The ESP32-H2's sigma-delta (PDM) peripheral
drives GDO0 at 500 kHz. The CC1101 is set to 250 kBaud, so it oversamples
GDO0 at 2 MHz. A gptimer ISR updates the PDM density at the audio sample
rate (8 kHz, or the file's own rate up to 16 kHz).

```
sample → PDM density (−128..127) → GDO0 → 2-FSK ±DEV → receiver IF filter
```

The receiver's 12.5 / 25 kHz channel filter averages away the 500 kHz
switching, which leaves ordinary FM whose deviation follows the audio.
PCM sources get mild pre-emphasis (y = x − 0.6·x₋₁), because NFM receivers
de-emphasise and unprocessed audio sounds muffled.

**What you can listen on:** any 70 cm handheld in NFM (UV-5R-class radios,
etc.) or an SDR in NFM mode on the same frequency. **What you can't:** a
broadcast FM radio. The CC1101 only tunes 300–348, 387–464 and 779–928 MHz,
so 88–108 MHz is out of reach. The only way to reach it would be an extra
FM transmitter chip such as a KT0803/QN8027 on I²C (not in the BOM).

**Audio quality** is limited by NFM itself, not by the codec. NFM passes
about 300–3000 Hz, which is why 8 kHz IMA-ADPCM (4 bit, 32 kbit/s) is used
everywhere. MP3/AAC would add CPU load for no audible gain at this
bandwidth, so the phone decodes those formats and sends ADPCM.

## Audio modes (`AUDIO MODE NFM|WIDE|WFM`)

| Mode | Stream rate | Deviation | Channel | Audio | PDM / CC1101 rate | Jitter ring | Listen on |
|---|---|---|---|---|---|---|---|
| `NFM` (default) | 8 kHz | ±2.5 kHz | 12.5 kHz | ~3 kHz | 500 kHz / 250 kBd | 4 KB (512 ms) | any handheld |
| `WIDE` | 16 kHz | ±5 kHz | 25 kHz | ~6 kHz | 500 kHz / 250 kBd | 8 KB (512 ms) | SDR, wide-filter radios |
| `WFM` | 32 kHz | ±75 kHz | ~180 kHz | ~15 kHz | 1 MHz / 500 kBd | 16 KB (512 ms)* | SDR in WFM mode |

\* If 16 KB doesn't fit in the heap next to BLE, the ring halves to 8 KB (256 ms).

- `AUDIO MODE` also sets the deviation to the mode's default. `AUDIO DEV`
  still overrides it, up to 100 kHz.
- Files play at their own rate (4–32 kHz). Anything outside that range is
  refused instead of playing at the wrong pitch.
- **WFM is for amateur-licence or shielded-bench use only.** Every WFM
  transmission triggers the regulatory warning. WIDE fits the 25 kHz SRD
  voice channel. Raising the deviation so the channel goes past 25 kHz also
  warns.
- The audio timer now runs at 8 MHz. Before, at 1 MHz, 16 kHz played at
  16.13 kHz (0.8 % fast).

### Listening (AUDIO RX): squelch, tuning, AFC

The slicer (GDO0) is sampled at `AUDIO RXOS` (default 32 kHz; 64 k+ starves
the CPU next to BLE) and CIC2-decimated to 8 kHz PCM8 for the phone
(`OK AUDIO RX <Hz> PCM8 8000 …`). The phone applies 750 µs de-emphasis and
a 300 Hz high-pass. `AUDIO RXDR <baud>` (default 100 k) changes the CC1101
data-rate setting used in RX, for experimenting with the demodulator's
post-filter.

The CC1101 has no FM audio output. Listening sends its 1-bit data slicer
("above or below the tuned frequency") and the phone low-passes it, so
speech comes out hard-clipped but intelligible. An empty channel would be
full-scale hiss, so there is a squelch:

- `AUDIO SQL` reports RSSI, the learned noise floor, open/closed and the
  slicer **duty**.
- `AUDIO SQL AUTO` (default) opens 10 dB above the learned floor, using
  smoothed RSSI and a 400 ms hang.
- `AUDIO SQL <dBm>` sets a fixed threshold; `AUDIO SQL OFF` keeps it always
  open.
- The pager prints `AUDIO SQL OPEN/CLOSED` lines; the closing line includes
  the duty.

**Duty ≈ 50 % means the transmitter is centred.** Near 0 % or 100 %, the
carrier is off by more than the deviation: crystal error is typically
±5–10 kHz at 434 MHz, while NFM deviation is ±2.5 kHz. Retune with
`AUDIO FREQ <MHz>` in ~1 kHz steps until the duty sits near 50 %.

`AUDIO AFC ON` keeps the chip's automatic frequency correction (±14 kHz) on
from the next `AUDIO RX` and reports the measured offset. It's a diagnostic
only: the loop tracks out the voice itself. It is off by
default: on an empty channel the loop drifts to its −14 kHz stop, which put
real signals off-centre and left only noise.

### Finding the carrier, autotune

- **`AUDIO SCAN [60-100 kHz]`** (app: *Find carrier ±60k*, *Wide scan
  ±100k*) starts RX if needed and works in two stages. Key the other radio
  while it scans.
  1. **Coarse:** a 2 kHz-step RSSI sweep, three passes. The 58 kHz filter
     makes a ~60 kHz hill, so the sweep spans at least ±60 kHz and the
     centre is the midpoint of the −6 dB edges. The peak must be ≥ 6 dB
     above off-channel reference bins (±150/200 kHz).
  2. **Fine:** it parks there with the CC1101 FOC freshly enabled and
     averages FREQEST (~1.6 kHz resolution).

  It reports `FOUND <Hz> … COARSE <Hz> FINE <±Hz>` and listens there.
- **`AUDIO AUTOTUNE ON|OFF`** (default **off**, saved; on voice it made things worse): at the start of each
  transmission it runs the CC1101 FOC for 150 ms and averages FREQEST.
  Speech averages out and the carrier offset stays. The result is folded
  into FSCTRL0 (max ±24 kHz) and the FOC is switched off again. Readings
  near the ±14.5 kHz FOC stop are ignored. Prints
  `AUDIO TUNE <trim> HZ (measured …)`.

  The FOC is a packet-data loop with a sub-millisecond time constant. Left
  on during FM voice it tracks the speech and cancels it, leaving noise only.
  That's also why `AUDIO AFC ON` (FOC always on) is only a diagnostic.
- The squelch setting (`AUDIO SQL`) is saved too. Auto squelch uses the
  slow average of the closed-channel RSSI as its floor, because this
  board's own noise ripples ~10 dB.

### Pager buzzer as a speaker (experimental)

- **`AUDIO SPK OFF|RX|TX|ON [1-4]`** (always **off** after reboot; only the volume is saved): the piezo on GPIO22 gets a
  second SDM (PDM) channel, and the piezo acts as the low-pass filter.
  - RX: hear `AUDIO RX` on the pager itself, squelched.
  - TX: monitor what's being sent.
  - It's loud near the ~2.7 kHz resonance and thin elsewhere; voice is
    intelligible close up.
  - Normal beeps are suppressed while it's in use.
- **`AUDIO LOCAL ON|OFF`** (not saved): tones, songs, files and streams play
  on the buzzer only. The radio stays idle, so no RF is sent and no SRD
  checks apply. The app's *Test locally* button does this with a 1 kHz tone.

### Codec and the quality ceiling

`AUDIO STREAM [VOICE] [PCM8]`: frames are IMA-ADPCM (4-bit, default) or raw
signed 8-bit PCM. The app's codec setting applies to everything from the
phone: song streams, mic, walkie, phone-audio capture and uploads (uploads
become 8-bit PCM WAVs).

| | NFM 8 kHz | Wide 16 kHz | WFM 32 kHz |
|---|---|---|---|
| ADPCM | 4 KB/s | 8 KB/s | 16 KB/s |
| PCM 8-bit | 8 KB/s | 16 KB/s | 32 KB/s |

**Why not CD/DVD quality:**
- The PDM modulator takes 8-bit levels, about 48 dB SNR, so 16-bit samples
  gain nothing.
- FM receivers stop at ~15 kHz (WFM) or ~3 kHz (NFM).
- FM stereo needs a 38 kHz subcarrier, which means ~128 kHz updates; the
  ESP32-H2 can't do that reliably next to BLE.

**WFM + PCM 8-bit is the ceiling,** roughly mono FM-radio quality.

### Phone-audio streaming

**Music → Stream phone audio** sends whatever the phone plays, using
Android 10+ AudioPlaybackCapture. Android asks once per session to allow
recording/casting (the MediaProjection consent), and the service switches to
the mediaProjection foreground type. Apps that opt out of capture (some
DRM/streaming apps) come through silent. The phone keeps playing locally as
well.

### Mic level

There is an AGC by default: up to +24 dB, aiming for about −6 dBFS, with a
noise gate and a soft limiter. You can pick a fixed +0…+24 dB instead
(Music → Mic level).

### Streaming / upload link

- **Fast link:** for streams, uploads and RX the pager asks for a 7.5–15 ms
  connection interval, 2M PHY, 251-byte packets and MTU 247. It drops back
  to 30–50 ms afterwards. `AUDIO STATUS` prints
  `AUDIO MODE=… RATE=… LINK ITVL x.xxMS PHY 2M MTU 247 FAST`.
- **Stream start:** the phone sends audio only after `OK AUDIO STREAM IMA4
  <rate>`, so the start of a stream (or a walkie press) isn't lost.
- **Buffer reports:** while streaming, the pager reports its jitter buffer
  4 times a second as `AUDIO FILL <ms> UR<underruns>` (BLE only, not echoed
  on the serial console).
  - Song streams adjust their lead to keep the buffer near 250 ms.
  - Mic streams drop a frame when the buffer creeps past 500 ms, which
    cancels clock drift between the phone and the pager.
- **Underruns:** an underrun fades out instead of clicking, and the next
  refill target grows by 50 ms (200 ms at first, 400 ms at most).
- **Upload:** 8 KB window, an ack every 1 KB, 1 KB flash writes. Songs are
  converted at the selected mode's rate. The app logs the measured KB/s
  when an upload finishes.

## Legal / power

TX power is **global**: `TXPOWER <dBm>`, the phone's radio bar, or MENU →
TX POWER. Every transmitter uses it. `AUDIO PWR` is kept as an alias. The
levels are the CC1101 datasheet's calibrated PATABLE steps, picked per band
(315/433/868/915 MHz):

| dBm | mW | 433 MHz PATABLE | Typical NFM range to a handheld |
|---|---|---|---|
| −30 | 0.001 | 0x12 | same desk |
| −20 | 0.01 | 0x0E | same room |
| −15 | 0.03 | 0x1D | a few rooms |
| −10 | 0.1 | 0x34 | house / garden |
| 0 | 1 | 0x60 | a building, ~100 m outdoors |
| +5 | 3.2 | 0x84 | a few hundred m |
| +7 | 5 | 0xC8 | |
| +10 (default) | 10 | 0xC0 | up to ~1 km line of sight |

If you hear nothing even close by, check the frequency offset before the
power. The CC1101's 26 MHz crystal is typically ±10–20 ppm, which is ±4–9 kHz
at 434 MHz, enough to fall outside a 12.5 kHz NFM filter. Find the real
carrier on an SDR, then set the frequency to match (FREQ / AUDIO FREQ take
decimals).

The **music/walkie frequency follows the global FREQ** (the phone's radio
bar has a "434.50 MHz walkie (SRD voice)" entry). `AUDIO FREQ <MHz>` sets a
music-only override, and `AUDIO FREQ GLOBAL` goes back to following FREQ.

With the usual ¼-wave whip the e.r.p. is roughly the conducted power.

### Slovakia: VPR-02/2022 (SRD general authorisation, RÚ)

The rows that matter for this device:

| Row | Band | Max e.r.p. | Conditions | Voice | Other audio (music) |
|---|---|---|---|---|---|
| 16 (44a) | 433.050–434.790 MHz | 1 mW | — | yes, with interference mitigation | **excluded** |
| 17 (44b) | 433.050–434.790 MHz | 10 mW | duty cycle < 10 %/hour | not mentioned | not mentioned |
| 18 (45c) | 434.040–434.790 MHz | 10 mW | 100 % duty if channel ≤ 25 kHz | yes, with interference mitigation | **excluded** |
| 26 (56a) | 869.700–870.000 MHz | 5 mW | — | yes, with interference mitigation | **excluded** |
| 23 (48) | 868.000–868.600 MHz | 25 mW | LBT/mitigation or 1 % duty | — | — |

What this means here:

- **Walkie / mic (voice):** legal on **434.040–434.790 MHz** at ≤ 10 mW
  (`HIGH` is right at the limit) with NFM 12.5 kHz (occupied bandwidth
  ≈ 12 kHz, under the 25 kHz cap). That is why the default frequency is
  **434.500 MHz** (LPD433 channel 58). Below 434.040, voice is only allowed
  at 1 mW (`MID`). The 869.7–870 MHz slot allows voice at 5 mW: `MID`
  (0 dBm) is safe there, `HIGH` is not.
- **Music, songs, tunes, files:** "other audio applications" are excluded
  in every one of these bands, at any power. Use them only into a dummy load
  or at `LOW` for bench tests, and don't treat them as broadcast. Amateur
  rules don't allow music broadcasting either.
- **OOK replay / brute force at 433.92 MHz** falls under row 17: 10 mW,
  < 10 % of each hour on air.
- Article II (1) and (8) require an integrated or manufacturer-defined
  antenna and forbid external amplifiers. A homebrew board isn't a
  CE-assessed device, so the authorisation fits only loosely. Keep the stock
  whip and don't add a PA.
- **Amateur licence:** 430–440 MHz NFM voice with your callsign, at any of
  these powers.
- There is a hard auto-stop after `AUDIO_MAX_S` (900 s) per TX session.

### Warning and override

Every audio TX start is checked against the table above. If it breaks a rule,
the pager refuses and warns instead of keying up:

```
ERR AUDIO REG MUSIC/TONES BANNED ON SRD | PLAY 2 (AUDIO OVERRIDE ON = TX ANYWAY)
```

Possible reasons: `OUTSIDE SRD BANDS (HAM ONLY)`, `NO AUDIO IN THIS SRD BAND`,
`MUSIC/TONES BANNED ON SRD`, `VOICE <434.04 MAX 1MW (MID)`,
`869.7-870 MAX 5MW (MID)`.

- **App:** a dialog explains the problem. *Transmit anyway* sends
  `AUDIO OVERRIDE ON`, and the pager replays the refused command. Mic and
  walkie streams are sent as `AUDIO STREAM VOICE`, so they're checked as
  voice; song streams use plain `AUDIO STREAM`.
- **Pager screen:** the MUSIC screen shows the reason and
  `!! SEL AGAIN = TX ANYWAY`. Pressing SEL again within 10 s overrides that
  one start. In the file browser, the pager beeps; tap the file again within
  10 s.
- `AUDIO OVERRIDE ON|OFF` sets the override for the session (it resets on
  reboot). `AUDIO STATUS` prints `AUDIO SRD VOICE=… MUSIC=… OVERRIDE=…` for
  the current frequency and power.

## Sources

| Source | How |
|---|---|
| Test tone | `AUDIO TONE <hz>`, MUSIC → TEST TONE |
| Built-in tunes (public domain RTTTL) | `AUDIO TUNES`, `AUDIO PLAY 0..5`, MUSIC → PLAY: … |
| Inline RTTTL | `AUDIO PLAY name:d=4,o=5,b=120:c,e,g` |
| `.rtttl` file on SPIFFS | `AUDIO PLAY tune.rtttl`, file browser tap |
| `.wav` on SPIFFS | 8/16-bit PCM mono/stereo 4–16 kHz, **or IMA-ADPCM mono** |
| `.u8` on SPIFFS | raw unsigned 8-bit mono 8 kHz |
| Live from phone | `AUDIO STREAM` + frames on audio-in (mic, or any song file) |

Storage: 8 kHz IMA-ADPCM is about 4 KB/s, so the 2.6 MB SPIFFS holds
roughly 10 minutes. The app's **Convert + upload** does the conversion
itself. From a PC:

```sh
ffmpeg -i song.mp3 -ac 1 -ar 8000 -c:a adpcm_ima_wav -block_size 256 song.wav
```

## BLE side-channels

Both live in the same service as the Nordic-UART pair.

| UUID | Dir | Props | Content |
|---|---|---|---|
| `6e400004-b5a3-f393-e0a9-e50e24dcca9e` | phone → pager | write w/o response | ADPCM stream frames, or raw bytes during `AUDIO UPLOAD` |
| `6e400005-b5a3-f393-e0a9-e50e24dcca9e` | pager → phone | notify | RX audio bitstream |

**Stream frame** (self-contained, so a lost frame costs only its own audio):

```
int16 LE  first sample (also the predictor start)
uint8     IMA step index (0..88)
uint8     reserved (0)
N bytes   IMA nibbles, low nibble first      → 1 + 2N samples @ 8 kHz
```

The app sends N = MTU − 7 (max 176), i.e. 353 samples (44 ms) per write,
about 23 writes/s. The pager prefills 200 ms (1600 samples) and plays from
a 4096-sample ring. On underrun it goes silent and re-buffers; on overrun it
drops the frame. `AUDIO STATUS` shows the frame count and `UR` (underruns).

**RX bitstream:** 16 kHz, 1 bit per sample, packed MSB first, up to 160
bytes (80 ms) per notification. Each bit is the CC1101 FSK slicer output,
i.e. the **sign** of the instantaneous frequency offset. That is
"infinitely clipped" audio: on a strong NFM signal speech is about 70–80 %
intelligible, while music sounds like a fuzz pedal. The app low-passes it
(two one-pole filters at about 3 kHz plus a DC block). The CC1101 has no
analog discriminator output, and its FREQEST register (about 1.6 kHz per
LSB, updated slowly) is too coarse to do better. Real audio RX needs a
different receiver chip; see `docs/HARDWARE_RESEARCH.md`.

**Binary upload:** `AUDIO UPLOAD <name> <bytes>` makes the pager reply
`OK UPLOAD READY <name> <bytes> WINDOW 4096`. Then:

1. The phone writes raw bytes to audio-in.
2. The pager acks `UPLOAD <received>` every 2 KB, and the phone keeps at
   most 4 KB unacknowledged.
3. The pager finishes with `OK UPLOADED <name> <bytes>`, or
   `ERR UPLOAD OVERFLOW` / `ERR UPLOAD WRITE` / `ERR NO SPACE`.
4. `AUDIO UPLOAD_ABORT` cancels.

The upload works for any file, not just audio.

## Commands

```
AUDIO STATUS                      ON/OFF, source, FREQ, DEV, PWR, CTCSS
AUDIO STOP                        unkey / stop RX, resume POCSAG receive
AUDIO TUNES                       list built-in tunes
AUDIO TONE [hz]                   sine test tone (default 1000)
AUDIO PLAY <n|name|file|rtttl>    play a tune or a SPIFFS file; unkeys at the end
AUDIO STREAM                      key up and play the phone's ADPCM stream
AUDIO RX [MHz]                    clipped-audio receive → audio-out notifications
AUDIO FREQ <MHz>                  music/walkie frequency (default 434.500, SK/EU voice band 45c)
AUDIO MODE NFM|WIDE|WFM           8/16/32 kHz stream, sets default deviation
AUDIO DEV <1600-100000>           peak deviation; 2500 = 12.5 kHz NFM, 5000 = 25 kHz, 75000 = WFM
AUDIO PWR LOW|MID|HIGH
AUDIO CTCSS <67.0-254.1>|OFF      sub-audible tone so tone-squelched radios open
AUDIO UPLOAD <name> <bytes>       binary upload (see above)
AUDIO UPLOAD_ABORT
```

`AUDIO END <status>` is emitted when a tune or file finishes or the time
cap hits. FREQ/PWR/CTCSS changes apply the next time it keys up.

## Phone app (Music tab)

- **Settings:** frequency, power, 12.5/25 kHz, CTCSS → `Apply`.
- **Play from the pager:** built-in tunes, a test tone, any file on the pager.
- **Stream from the phone:** mic, or *Stream song…* (any format MediaCodec
  decodes, resampled to 8 kHz in real time).
- **Walkie-talkie:** `Walkie: ON` listens (RX → phone speaker). Holding
  **HOLD TO TALK** stops RX, keys up and streams the mic. Releasing waits
  350 ms for the pager to drain its jitter buffer, then goes back to RX.
  *Record both directions* saves each over as `walkie_tx_*.wav` /
  `walkie_rx_*.wav`.
- **Phone recordings:** `● Record mic` (phone only, nothing on air), RX
  recordings and walkie recordings. Each one can be played on the phone (▶),
  transmitted (TX), uploaded to the pager (Up) or deleted. Recordings are
  stored in `Android/data/dev.brn.h2pager/files/Music/recordings/`.
- **Store songs on the pager:** *Convert + upload…* (any song → ADPCM .wav)
  and *Pager files* (play/stop/delete audio stored on the pager).
- **Listen (RX):** `Listen` / `Listen + rec`.

## On-device (no phone)

Main menu → **MUSIC (NFM TX)**. Tap/Down moves to the next row, and
hold/Select-hold runs it. Rows: each built-in tune, `TEST TONE 1 KHZ`,
`STREAM FROM PHONE`, `RX AUDIO TO PHONE`, `POWER: LOW/MID/HIGH`, `STOP`.
Audio files (`.wav/.u8/.rtttl`) in **RF TOOLS → BROWSE FILES** play on a
Select tap; tapping again stops them.

## Not tested on hardware yet

This was built and compiled, not yet measured on air. Things to verify
first, with an SDR:

1. **Deviation scale.** Check that a full-scale tone gives about ±2.5 kHz,
   then adjust `AUDIO DEV`.
2. **Spurs.** Confirm the 500 kHz PDM components are well down (they should
   be about 40 dB below the carrier).
3. **Buffer timing.** Check that the 200 ms prefill copes with your phone's
   BLE connection interval. Watch `UR` in `AUDIO STATUS`; raise
   `AUDIO_STREAM_PREFILL` if it climbs.
