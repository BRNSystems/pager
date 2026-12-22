# Changelog

Notable behaviour changes. Hardware/MCU/radio sourcing research lives in
`docs/HARDWARE_RESEARCH.md`.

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
