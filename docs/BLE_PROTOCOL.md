# BLE command protocol

The device exposes a Nordic UART Service (NUS)-shaped GATT RX/TX
characteristic pair (`pager_ble.c`). Commands are plain ASCII lines,
case-insensitive on the first word (the keyword), sent to the RX
characteristic; replies come back as one or more lines on the TX
characteristic/notification. This is the same protocol used by the web
companion (`companion/index.html`), the Android companion
(`companion-android/`), the CLI tab in both, and `.scr` scripts (see
`docs/SCRIPTING.md`) — there is only one command language.

The same dispatcher is also reachable as a plain-text console on the
USB-Serial/JTAG link `idf.py monitor` uses (`serial_console_service()`
in `main.c`): one command per line, no BLE/pairing needed. Replies still
only go out over BLE notify, so this transport is send-only — fine for
`RFCAT ON` (which `tools/rfcat_serial_shim.py` relies on) or other
fire-and-forget commands, not for anything where you need to see the
reply.

Send `HELP` to get the device's own (always up to date) summary; this
file adds the behavioral notes the one-line summary doesn't have room
for. Commands under a `#if ... ENABLE` feature flag only exist in builds
with that flag on — see `main/pager_config.h` and the README's
"Configuration" section.

## Core / pager

| Command | Notes |
|---|---|
| `STATUS` | Device/radio status line. |
| `HIST [n]` | Last `n` received pages (default from history buffer). |
| `RICS` | List configured RIC presets. |
| `SEND <ric> <text>` | Transmit one POCSAG alpha page. ASCII only. |
| `FREQ <MHz>` | Set receive/transmit frequency. |
| `MYRIC <ric>` | Set "my RIC" for the `FILTER MY` view. |
| `FILTER ALL\|MY` | History filter mode. |
| `CLEAR` | Clear page history. |
| `SLEEP ON\|OFF` | Toggle light-sleep power saving. |
| `RFPRESET [name]` | Apply (or list, if `name` omitted) a CC1101 modulation preset. |
| `RFFAN START\|STOP\|STATUS [center_MHz] [step_kHz] [BLE]` | Frequency analyzer sweep; `BLE` streams bins live instead of only reporting at the end. |

## Global TX power

`TXPOWER` → `TXPOWER +10DBM`. `TXPOWER -30|-20|-15|-10|0|5|7|10` (also `LOW`/`MID`/`HIGH` = −10/0/+10) → `OK TXPOWER …`, saved in NVS. Used by POCSAG `SEND`, every OOK transmit (replay, `RFCODESEND`, `RFLOGPLAY`, brute, remotes), packet TX and music/walkie. The rfcat bridge is the exception: its host writes PATABLE itself.

`TXPOWER RAW <0x01-0xFF>` forces a raw PATABLE byte for every transmitter (calibration, not saved, cleared by `TXPOWER <dBm>` or `TXPOWER RAW OFF`).

The link goes fast by itself (7.5–15 ms interval, 2M PHY) whenever traffic tops ~3 KB/s, and relaxes after 3 s of quiet.

## Identity and pairing (several pagers, display-less use)

| Command | Reply | Notes |
|---|---|---|
| `NAME` | `NAME H2 Pager 1A2B` | advertised name; the default adds the last 2 bytes of the BT MAC |
| `NAME <1-20 chars>` | `OK NAME …` | saved in NVS; the phone sees it after reconnecting |
| `NAME DEFAULT` | `OK NAME H2 Pager 1A2B` | |
| `PIN` | `PIN RANDOM …` / `PIN FIXED 123456` | |
| `PIN <1-999999>` | `OK PIN FIXED …` | fixed pairing PIN for units without a display (NVS, applies to new pairings) |
| `PIN RANDOM` | `OK PIN RANDOM` | new random PIN for each pairing |

The pairing PIN always appears on the OLED, and on the USB serial console as
`==== BLE PAIRING PIN: 123456 (random) ====`. `BLE_FIXED_PASSKEY` in
`pager_config.h` sets a compile-time default. `BLE_NAME_MAC_SUFFIX 0` drops
the suffix. These commands also work from the USB serial console, so a
headless pager can be set up before it is ever paired.

The Android app scans by service UUID and remembers the chosen pager's
address. If several pagers are in range and none is saved, it shows a
picker. Long-press the title bar, or use Tools → *Switch pager…*, to choose
again.

## Raw RF capture/replay (`RF_RAW_ENABLE && BLE_ALLOW_RF_RAW`)

| Command | Notes |
|---|---|
| `RFCAP [ms] [MHz]` | Blocking raw OOK capture into the in-RAM buffer. |
| `RFPLAY [MHz] [secs]` | Replay the captured buffer. |
| `RFSEND <MHz> <w,w,...>` | Transmit an explicit comma-separated pulse-width list (bypasses the capture buffer). |
| `RFROLLREPLAY [MHz]` | Gimmick replay of the last capture. **Not RollJam** — no jamming step, and a real rolling-code receiver will reject the stale code. Novelty/demo only. |
| `RFSTREAM START\|STOP [MHz] [SAVE [name]]` | Live-stream raw pulses over BLE as they're captured; optionally also save to a `.ook` file on stop. |
| `RFREC START [name] [MHz]` / `STOP` / `STATUS` | Long unattended OOK recording straight to a `.ook` file in flash (doesn't also need to hold everything in RAM like `RFCAP`). |
| `RFWAIT [timeout_s] [cap_ms] [MHz] [SAVE [name]]` | Idle until carrier/RSSI activity is seen, then capture. Reports `RFS WAIT RSSI=<dbm>` lines while waiting. |
| `RFLOOP [tries] [cap_ms] [MHz]` | Repeat capture-and-decode attempts until one decodes or `tries` is exhausted. |
| `RFHUNT START [mins] [min_hits] [cap_ms] [MHz]` / `STOP` / `RESULTS` / `CLEAR` | Noise-filtered collection: captures repeatedly and keeps only codes seen `min_hits+` times, to separate real remotes from RF noise. |

### RFHUNT emitted lines

The hunter pushes these unsolicited lines as it runs. Each now carries
`RSSI=<dbm>`, the strongest signal strength seen for that code (sampled
right after the decode). A stronger signal is more likely a real, nearby,
intentional transmitter than stray noise that happened to decode, so both
companion apps can rank/filter by it ("Sort: strongest"). `RSSI` is the
last field, so older firmware that omits it still parses.

| Line | Meaning |
|---|---|
| `RFHUNT NEW <proto> CODE=<hex> T=<us>us FREQ=<hz> RSSI=<dbm> [LAT/LON] [TIME]` | First time a code is seen. |
| `RFHUNT HIT <proto> CODE=<hex> HITS=<n> RSSI=<dbm>` | A code just reached `min_hits` (promoted from "maybe noise" to confirmed). |
| `RFHUNT UPDATE <proto> CODE=<hex> HITS=<n> RSSI=<dbm>` | Periodic hit-count update for a confirmed code. |
| `RFHUNT R <proto> CODE=<hex> HITS=<n> T=<us>us RSSI=<dbm>` | One result row from `RFHUNT RESULTS`. |

The stored `rfhunt.bin` and `rfhunt.csv` also gained an RSSI column
(storage version bumped to 2; a pre-upgrade `rfhunt.bin` is discarded on
load rather than misread). The `rflog`/`RFLOG` path is unchanged.
| `RFBUF CLEAR\|FREQ <MHz>\|ADD <w,...>` / `RFSUB` | Manually build a pulse-width buffer BLE-command-by-command (for scripting a capture without real RF), and dump it Flipper `.sub`-style. |
| `RFLS` | List SPIFFS files with sizes (`name size` per line, `OK <n> FILES` to finish). |
| `RFSAVE [name]` / `RFSAVEB [name]` | Save the capture buffer as a Flipper-text `.sub` or this project's compact binary `.ook`. |
| `RFLOAD <name>` | Load a `.sub`/`.ook` file into the capture buffer (for `RFPLAY`). |
| `RFRM <name>` | Delete a file. |
| `RFGET <name>` | Stream a file's contents to the phone, framed as `SUBFILE START <name>` ... lines ... `SUBFILE END`. |
| `RFPUT <name>` | **Upload/create/edit** a file. Device replies `PUT START <name>`; every following line is written verbatim until a line that is exactly `PUT END`, which closes and saves the file (overwriting any existing file of that name). This is how both companion apps implement their file/script editors: `RFGET` to read it, change it locally, `RFPUT` the same name back. Lines sent while a `RFPUT` is open are **not** parsed as commands. Capped at `RFPUT_MAX_LINES` to bound SPIFFS usage from a runaway upload. |
| `RFSCAN [start_MHz] [stop_MHz] [step_kHz]` | RSSI sweep (reports `freq rssi` pairs, `SCAN DONE` to finish). |

### Fixed-code decode/encode (`RF_PRINCETON_ENABLE`)

| Command | Notes |
|---|---|
| `RFDECODE` | Try to decode the capture buffer against the known fixed-code protocol table (`pager_rfcode`/`pager_manchester`/`pager_sensor`). |
| `RFCODESEND <proto> <hex> [T us] [rpts] [MHz] [secs]` | Encode and transmit one code in a named protocol. `secs` repeats for a duration instead of a fixed repeat count ("Hold" in both companion apps). |

### RF logger (`RF_LOG_ENABLE && BLE_ALLOW_RF_LOG`)

| Command | Notes |
|---|---|
| `RFLOG ON\|OFF\|STATUS` | Passive capture logging to flash. |
| `RFLOGREAD [n]` | Read back the last `n` logged entries. |
| `RFLOGCLEAR` | Clear the log. |
| `RFLOGPLAY [n] [secs]` (needs `RF_PRINCETON_ENABLE`) | Replay a logged entry. |

### Bruteforce (`RF_BRUTE_ENABLE && BLE_ALLOW_RF_BRUTE && RF_PRINCETON_ENABLE`)

| Command | Notes |
|---|---|
| `RFBRUTE START <proto> <bits> [start] [end] [T us] [delay_ms] [MHz]` | Transmit every code in `[start,end)` (default full range) for a fixed-code protocol. |
| `RFBRUTE DEBRUIJN <proto> <bits> [T us] [MHz]` | Same keyspace coverage as `START`, but as one continuous De Bruijn bitstream — far fewer bits total. Only works against receivers that compare a continuously-shifting bit window rather than requiring a fresh sync pulse per code. |
| `RFBRUTE STOP` / `STATUS` | |

### Raw packet radio (`RF_PKT_ENABLE && BLE_ALLOW_RF_PKT`)

Low-level, debug/expert tier — exposed via the CLI tab in both companion
apps rather than dedicated UI, since a mistake here can leave the radio
in a state the rest of the UI doesn't expect until the next command
resets it:

| Command | Notes |
|---|---|
| `RFPEEK <reg>` / `RFPOKE <reg> <val>` / `RFSTROBE <cmd>` | Direct CC1101 register/strobe access. |
| `RFPKTCFG <2FSK\|GFSK\|ASK\|4FSK\|MSK> <drate> <chanbw> <sync hex> <maxlen> [MHz]` | Configure the generic packet-mode engine (`pager_radio.c`). |
| `RFPKTTX <hex>` | Transmit one packet. |
| `RFPKTRX [timeout_ms]` | Receive one packet. |

## rfcat bridge (`RFCAT_ENABLE && BLE_ALLOW_RFCAT`)

| Command | Notes |
|---|---|
| `RFCAT ON\|OFF\|STATUS` | Enables/disables the `pager_rfcat.c` serial bridge on the **USB console** link (not BLE) that `tools/rfcat_serial_shim.py` talks to, to drive this board like a YARD Stick One from rfcat-based tools. Off by default even when the feature is built in, because the shim itself sends `RFCAT ON` on connect — see `tools/rfcat_serial_shim.py`. |

## Test-signal generator (`RF_TESTSIG_ENABLE && BLE_ALLOW_RF_TESTSIG`)

| Command | Notes |
|---|---|
| `RFTESTSIG <CW\|CHIRP\|NOISE> <secs> CONFIRM [MHz]` | Transmits a steady tone / swept tone / noise burst **for testing your own SDR/receiver only**. The `CONFIRM` token is mandatory and both companion apps show a confirmation dialog before sending it — this is not a jamming tool, and broadcasting RF energy is subject to your local spectrum regulations. Disabled unless the firmware is built with `RF_TESTSIG_ENABLE=1`. |

## Buzzer (`BUZZER_ENABLE && BLE_ALLOW_BUZZER`)

| Command | Notes |
|---|---|
| `BUZZER TEST` | Short test chirp. |
| `BUZZER BEEP <freq_hz> [ms]` | Arbitrary tone. |
| `BUZZER OFF` | Stop immediately. |

## Music mode / audio (`AUDIO_ENABLE && BLE_ALLOW_AUDIO`)

Full details, including the binary characteristics and frame formats, are
in [`docs/AUDIO.md`](AUDIO.md).

| Command | Reply |
|---|---|
| `AUDIO STATUS` | `AUDIO ON|OFF <state> FREQ=<hz> DEV=<hz> PWR=<p> CTCSS=<x.y>` |
| `AUDIO STOP` | `OK AUDIO STOP` |
| `AUDIO TUNES` | `TUNE <n> <name>` per tune |
| `AUDIO TONE [hz]` | `OK AUDIO TONE <hz>` |
| `AUDIO PLAY <n\|name\|file\|rtttl>` | `OK AUDIO PLAY`, later `AUDIO END <state>` |
| `AUDIO STREAM` | `OK AUDIO STREAM IMA4 8000`, then frames on char `…0004` |
| `AUDIO RX [MHz]` | `OK AUDIO RX <hz> BITS 16000`, then notifications on char `…0005` |
| `AUDIO FREQ <MHz>` / `DEV <hz>` / `PWR LOW\|MID\|HIGH` / `CTCSS <hz>\|OFF` | `OK …` |
| `AUDIO UPLOAD <name> <bytes>` | `OK UPLOAD READY …`, `UPLOAD <n>` acks, `OK UPLOADED <name> <n>` |
| `AUDIO UPLOAD_ABORT` | `ERR UPLOAD ABORTED <name> <n>` |

The RF pipe v2 proposal (pulses/bits/packets/registers over the same
binary characteristics) is in [`docs/RF_STREAMING_SPEC.md`](RF_STREAMING_SPEC.md).

## Scripts (`SCRIPT_ENABLE`)

| Command | Notes |
|---|---|
| `SCRIPT RUN <name>` | Run a `.scr` file; see `docs/SCRIPTING.md`. |
| `SCRIPT LIST` | List `.scr` files. |
| `SCRIPT STOP` | Abort the running script. |
| `SCRIPT STATUS` | RUNNING or IDLE. |

## Companion-app coverage

Everything above is reachable from the CLI tab/box in both companion
apps (it's a direct pass-through to this command language), but only
some commands have dedicated buttons/UI. As of this writing, `RFREC` has
dedicated UI in both apps; `RFLOOP`, `RFBUF`/`RFSUB`, `RFSEND`,
`RFPEEK`/`RFPOKE`/`RFSTROBE`, and `RFPKTCFG`/`RFPKTTX`/`RFPKTRX` are
CLI-only in both — these are expert/debug commands where a dedicated
button is more likely to cause an accidental register poke than to help,
so the raw command line is the intended interface for them.
