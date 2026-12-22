# Changelog

Notable behaviour changes. Hardware/MCU/radio sourcing research lives in
`docs/HARDWARE_RESEARCH.md`.

## Global radio settings, granular TX power

- **Global TX power** (`TXPOWER`, NVS): 8 calibrated steps from −30 to
  +10 dBm, per band. POCSAG send, OOK replay/codes/brute, packet TX and
  music/walkie all use it; before, POCSAG/OOK were fixed at +10 dBm and
  music had its own LOW/MID/HIGH. `AUDIO PWR` is kept as an alias. A new
  **TX POWER** item sits in the on-device main menu (now 13 items).
- **Fixed CC1101 burst SPI.** Header and data went out as two SPI
  transactions, and CSn rising in between ended the burst, so the CC1101
  read the first data byte as a new address. PATABLE writes therefore
  never set the power. The −20 dBm byte 0x0E became "FREQ1 = 0" and moved
  the carrier by MHz, which is why audio at −20 dBm was silent. The same
  bug broke packet-mode (`RFPKT`) FIFO reads/writes and rfcat PATABLE
  writes. OOK/POCSAG had their own correct writes.
- **More reliable Bluetooth connecting:**
  - The pager no longer hangs up when encryption fails. A stale bond (keys
    lost by a reflash or NVS erase) used to loop forever.
  - The app removes such a stale bond after two failed setups and re-pairs.
  - The app waits 350 ms after scanning before connecting (avoids 133),
    connects on the 1M PHY, and starts over after a 20 s setup watchdog
    (it waits while a PIN entry is in progress).
  - It no longer crashes a GATT callback on connect (GPS start on a binder
    thread).
- **Carrier no longer stays on after a stream:** the pager unkeys after
  2.5 s without frames, and the app sends `AUDIO STOP` once a song has
  played out.
- **SRD warning no longer nags:**
  - Confirming resends the command (no second press).
  - "Don't ask again" re-arms the override silently after pager restarts.
  - *Override off* clears it.
- **Audio mode handling:**
  - The audio mode is saved, except WFM (~180 kHz), which always reverts
    to NFM on reboot.
  - The app's mode selector applies to the pager immediately.
  - NFM/WIDE PDM goes 500 kHz → 1 MHz: the CC1101's ±dev hopping leaves a
    faint noise pedestal of about ±fs/2 around the carrier, and its level
    falls with fs³ (≈ 9 dB lower).
- **Smooth streaming:**
  - The app's GATT I/O runs on its own high-priority thread, not the UI
    thread.
  - Streams back-pressure on the link backlog instead of dropping the
    oldest frames (heard as speed-ups).
  - The pager caps re-buffering at half its buffer.
  - The audio mode is saved on the pager. A silent revert to NFM played
    16/32 kHz audio at half speed, and the phone now also resamples to the
    rate the pager confirms.
- **WFM TX at half speed fixed:** the sample ISR writes the SDM duty
  register directly (the driver call took a spinlock). `AUDIO STATUS` shows
  the measured `ISR=` rate.
- **Stream pacing follows the pager's buffer** (`OK AUDIO STREAM … BUF <ms>`),
  which fixes WFM drops.
- **RX at 32 kHz, CIC2 to 8 kHz PCM8,** with phone de-emphasis. NimBLE logs
  are at WARN (INFO per notification starved the CPU).
- The buzzer speaker always boots OFF.
- **Carrier finder and autotune:**
  - `AUDIO SCAN [kHz]`: RSSI sweep that retunes to the carrier.
  - `AUDIO AUTOTUNE`: duty-based fine tuning.
  - App buttons, plus squelch and autotune selectors. The listen settings
    are saved in NVS.
- **Experimental buzzer speaker** (`AUDIO SPK`) and buzzer-only playback
  with no RF (`AUDIO LOCAL`).
- **Audio RX squelch and tuning aid:**
  - `AUDIO SQL AUTO|OFF|<dBm>` (auto = learned floor + 10 dB, smoothed,
    400 ms hang). The empty channel no longer streams hiss.
  - Slicer duty meter: 50 % = centred.
  - The CC1101 AFC is now off by default for listening (it drifted to
    −14 kHz on noise); `AUDIO AFC ON` re-enables it.
- **PCM 8-bit stream codec** (`AUDIO STREAM … PCM8`, app codec setting):
  2× data, no ADPCM artefacts. It is the transmitter's real ceiling, and
  applies to every phone source and to uploads (8-bit PCM WAV).
- **Phone-audio streaming** (Android 10+ AudioPlaybackCapture): stream
  whatever any app plays.
- **Mic AGC** with a limiter (or a fixed boost): mic/walkie used to be very
  quiet.
- `TXPOWER RAW <0xNN>|OFF`: PATABLE calibration override (not saved).
  `TXPOWER` also prints the PA byte in use.
- **Automatic fast BLE** on bulk traffic (≥ 3 KB/s either way: uploads,
  file lists, logs, captures, streams), on both the pager and the phone.
  It relaxes after 3 s of quiet. Shown as `FAST(AUTO)` in `AUDIO STATUS`.
- **Music/walkie follow the global FREQ.** `AUDIO FREQ <MHz>` is an
  optional override, `AUDIO FREQ GLOBAL` clears it.
- **App radio bar = the global settings:** frequency (now with a 434.50
  walkie entry), modulation mode and TX power. A pick applies at once, and
  *Re-send* re-applies all three. The power selector moved out of the Music
  tab; its frequency field is now an optional override. The frequency
  analyzer uses the radio-bar frequency when its center is blank.

## Audio modes, faster BLE, headless pairing, multiple pagers

### Firmware
- **Audio modes** `AUDIO MODE NFM|WIDE|WFM`: 8 / 16 / 32 kHz streams.
  WIDE is ±5 kHz in a 25 kHz channel. WFM is ±75 kHz with 1 MHz PDM,
  amateur or bench use only, and always warns. Jitter ring per mode
  (4/8/16 KB, falls back to a smaller one if the heap is short). The MODE
  row on the MUSIC screen switches modes.
- **Timer fix:** the audio timer now runs at 8 MHz instead of 1 MHz.
  16 kHz used to run 0.8 % fast, giving the wrong pitch and a slowly
  draining stream. Files outside 4–32 kHz are refused.
- **Stream robustness:** underruns fade out instead of clicking, with an
  adaptive refill (200 → 400 ms). `AUDIO FILL <ms> UR<n>` is sent 4×/s for
  phone-side pacing.
- **Fast BLE link** during stream, upload and RX: 7.5–15 ms interval, 2M
  PHY, 251-byte packets, MTU 247. `AUDIO STATUS` shows the negotiated link.
- **Upload:** 8 KB window, 1 KB acks, 1 KB flash writes.
- **SRD check** knows the modes (WFM, channels over 25 kHz).
- **Headless pairing:** the PIN is also printed on the USB console.
  `PIN <n>|RANDOM` sets a fixed or random PIN (NVS).
- **`NAME [text|DEFAULT]`:** renames the advertised device (NVS). The
  default name has a MAC suffix so several pagers can coexist.
- USB-Serial/JTAG is the primary console with its driver installed, so the
  serial command console works in both directions.

### Android app
- Mode selector (NFM / Wide / WFM). Mic, songs and uploads use the
  selected rate (32 kHz mic is recorded at 48 kHz and resampled).
- Streams start only after the pager's OK. Pacing follows the pager's
  buffer reports. Clock drift is trimmed on mic streams.
- Larger frames (MTU 247). Upload uses the pager's window and reports
  KB/s. GPS updates pause while streaming or uploading.
- Remembers the chosen pager and shows a picker when several are in range.
  Tools → This Pager has rename, PIN and switch pager.
- Regulatory warning dialog with "Transmit anyway".

## Music mode, walkie-talkie, streamlined UI

### Firmware
- **Music mode** (`main/pager_audio.c`): NFM audio out of the CC1101 via
  sigma-delta-driven async 2-FSK. Sources: test tone, six public-domain
  RTTTL tunes, `.rtttl` / `.wav` (PCM or IMA-ADPCM) / `.u8` files, and a
  live IMA-ADPCM stream from the phone. Adds CTCSS, 3 power levels, a
  deviation setting and a 900 s TX cap. `AUDIO …` command set.
- **Experimental audio RX:** the CC1101 slicer output sampled at 16 kHz is
  streamed to the phone (clipped audio).
- **BLE:** two binary characteristics (`…0004` audio-in, `…0005`
  audio-out) and a windowed **binary file upload** (`AUDIO UPLOAD`).
- **OLED menu reordered:** LIVE / RF TOOLS / MODE / FREQ / MUSIC first.
  Modulation mode can be changed straight from the main menu, the cursor
  is remembered, and RF TOOLS opens on mode select with a freq/preset
  header. New MUSIC screen. The file browser plays audio files.
- Audio buffers (~7 KB) are heap-allocated only while audio is active,
  because static DRAM was full.

### Android app
- **Radio bar** (frequency + mode + Tune) pinned under the status bar on
  every tab. It replaces the separate pickers buried in Capture, SubGHz
  and Tools.
- Tabs reordered: Pager · SubGHz · Capture · **Music** · Tools · Log.
- **Music tab:**
  - settings, tunes/tone/file playback on the pager
  - live streaming of the mic or any song (MediaCodec → 8 kHz ADPCM)
  - convert + upload songs to the pager's flash
  - **walkie-talkie** with hold-to-talk and optional two-way recording
  - phone recordings manager (▶ / TX / upload / delete)
  - RX listen + record

### Docs
- New `docs/AUDIO.md`, `docs/PROTOCOLS.md`, `docs/RF_STREAMING_SPEC.md`.

## Intuitiveness, menu parity, RSSI & QoL pass

### Firmware (`main/main.c`)

- **On-device menu parity.** Everything the phone can drive is now also on
  the device. New RF TOOLS actions (each reusing the same
  `ble_handle_command` path as the apps, so behaviour can't drift):
  - `MOD: <preset>` — cycle & apply the CC1101 modulation preset on-device.
  - `WAIT + CAPTURE` — `RFWAIT`, then show `N PULSES  −xx dBm` (or
    `NO SIGNAL`); the pulse buffer is zeroed first so a timeout can't read
    back a stale count.
  - `RECORD: START/STOP` — unattended stream-to-flash recording.
  - `HUNTER: START/STOP` — the noise-filtered hunter.
  - `BROWSE FILES` / `RUN SCRIPT` — open the new file/script browser.
- **File / script browser (`UI_FS`).** A list screen (modelled on the
  saved-log browser) over SPIFFS: `.sub`/`.ook` load+replay, `.scr`
  run/stop, delete (hold, hold-cue-confirmed). Editing stays phone-only.
- **`.txt` note peek.** `.txt` files are listed and can be read right on
  the OLED (first ~160 bytes, word-wrapped) — a small on-device notepad.
- **RSSI for noise-fighting.** The hunter samples CC1101 RSSI per decode
  and keeps the strongest per code. `RFHUNT NEW/HIT/UPDATE/R` lines and
  `rfhunt.bin`/`.csv` gained an `RSSI=<dbm>` field (`rfhunt.bin` storage
  version → 2; older files are discarded on load, not misread).
- Earlier in the same pass: fixes to OOK TX/replay, heap-corruption
  crashes, and BLE connect races (see git history).

### Web companion (`companion/index.html`)

- Tabbed UI (Pager / SubGHz / Capture / Tools) mirroring the Android app,
  with the log + CLI pinned at the bottom.
- Auto-save captures to a `.sub` (checkbox + debounce, flushed on
  `RFSTREAM OFF`); manual "Save now" kept.
- Hunt table: single-hit rows dimmed; sort by **most hits / strongest
  (RSSI) / last heard**; RSSI shown per row.
- Bug fixes: dead `RFSTREAM STOP` ternary; unused stream flag; missing
  `.green` button style; tab buttons no longer disabled while offline.

### Android companion (`companion-android/`)

- Auto-save captures to `getExternalFilesDir(null)` as `.sub`; manual
  "Save to phone now".
- Hunt table: single-hit rows dimmed; three-way sort (most hits /
  strongest RSSI / last heard); RSSI shown per row.
- Fix: hunt entries now actually record pulse width and last-heard time.
- Stays active with the screen off (foreground service).

### Docs

- `docs/HARDWARE_RESEARCH.md` — MCU × radio migration matrix (nRF52 / WCH
  CH5xx / CMT2300A / keep ESP32-H2 + CC1101), displays, battery/charging,
  NFC, and the "as flexible as CC1101 without draining the battery"
  analysis. Added the **module-side ranking** (§2.5: least RF/matching/cert
  work — ESP32-H2-MINI-1 / Raytac MDBT42Q win; WCH loses despite on-die
  match) and the **radio-module** table (§3.1: CC1101 `E07-400M10S` SMD,
  CMT2300A `E49-400M20S`).
- `docs/DEVICE_BOM.md` (new) — two complete module-based device BOMs +
  schematic (ASCII + Mermaid) targeting a **single-reflow SMD PCB**: Device
  A (ESP32-H2-MINI-1 + CC1101, runs today's firmware) and Device B (Raytac
  MDBT42Q/nRF52832 + CC1101, battery migration), plus the CMT2300A swap.
- `docs/ON_DEVICE_MENU.md` — the OLED/button menu map (new).
- `docs/BLE_PROTOCOL.md` — added the `RFHUNT emitted lines` + RSSI section.
- `docs/COMPANION_APPS.md` — added the shared QoL behaviours section.
