# ESP32-H2 POCSAG Receiver

An experimental ESP-IDF 6.0 pager tool for 1200-baud POCSAG using an ESP32-H2, CC1101, and 128x64 SPI SSD1306 OLED. The CC1101 is configured for a 26 MHz crystal and 435 MHz by default. Reception is decoded from its asynchronous GDO0 output. A preset-driven test transmitter is available from the UI.

For deeper reference docs beyond this overview, see `docs/`:
- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) — firmware module map and data flow.
- [`docs/ON_DEVICE_MENU.md`](docs/ON_DEVICE_MENU.md) — the OLED/button menu map (RF TOOLS, file/script browser, `.txt` note peek).
- [`docs/BLE_PROTOCOL.md`](docs/BLE_PROTOCOL.md) — full BLE command reference.
- [`docs/HARDWARE_RESEARCH.md`](docs/HARDWARE_RESEARCH.md) — MCU/radio/display/power migration research (module-side ranking, radio modules).
- [`docs/DEVICE_BOM.md`](docs/DEVICE_BOM.md) — module-based device BOM + schematic for an SMD/reflow PCB.
- [`docs/SCRIPTING.md`](docs/SCRIPTING.md) — `.scr` script language reference.
- [`docs/COMPANION_APPS.md`](docs/COMPANION_APPS.md) — web and Android companion app structure.
- [`docs/AUDIO.md`](docs/AUDIO.md) — music mode (NFM TX), walkie-talkie, audio RX, streaming/upload formats.
- [`docs/PROTOCOLS.md`](docs/PROTOCOLS.md) — protocol coverage, Flipper-community parity, what the CC1101 can/can't do (DMR, M17, …).
- [`docs/RF_STREAMING_SPEC.md`](docs/RF_STREAMING_SPEC.md) — CC1101 data modes and the binary RF streaming spec for the apps.
- [`docs/TOOLS.md`](docs/TOOLS.md) — `tools/rfcat_serial_shim.py`, `tools/urh_bridge.py`.

## Hardware Pins

All button inputs are active-low and use the ESP32-H2 internal pull-ups. Connect external pushbuttons between their GPIO and GND. BOOT remains available as a complete single-button fallback: the entire menu, including every RF tool (logger, scan, replay, saved-log browsing, clear, modulation presets, wait-capture, unattended record, hunter, and the file/script browser), is reachable with just a tap/hold on BOOT — works equally well wired to a single magnetic reed switch instead of a pushbutton.

| ESP32-H2 GPIO | Function |
| --- | --- |
| GPIO0 | CC1101 MISO |
| GPIO1 | CC1101 CSN |
| GPIO2 | Battery-divider ADC input when enabled; ADC1 channel 1 |
| GPIO3 | CC1101 GDO0 asynchronous data |
| GPIO4 | Shared SPI SCLK for CC1101 and OLED |
| GPIO5 | Shared SPI MOSI for CC1101 and OLED |
| GPIO6 | Menu Up button |
| GPIO7 | Menu Down button |
| GPIO8 | On-board NeoPixel data |
| GPIO9 | BOOT button |
| GPIO10 | OLED CS |
| GPIO11 | OLED DC |
| GPIO12 | OLED reset |
| GPIO13 | Normal status LED |
| GPIO14 | Menu Select button |
| GPIO22 | Piezo buzzer (`PIN_BUZZER`), LEDC PWM tone output |

The shared SPI bus runs CC1101 and the OLED on separate chip-select pins. Keep the listed SPI, RF, display, and LED pins unchanged unless you also update the firmware and wiring.

GPIO22 was picked for the buzzer because it was confirmed free during the pin-optimality review below: not a strapping pin, not one of the SuperMini's in-package SPI flash pins, and not already claimed by anything above.

**Button wiring change:** GPIO2 is now reserved for the optional battery ADC. The optional Select button is GPIO14; if it is still wired to GPIO2 from an earlier firmware version, move it to GPIO14 before enabling battery monitoring.

### Hardware reference: is this pin map optimal?

Checked against Espressif's ESP32-H2 datasheet and the public "ESP32-H2
Super Mini" board pinout (this board is an ESP32-H2 SuperMini module; see
`main/pager_config.h`'s header comment). Short answer: yes, with one
pre-existing minor caution worth knowing about, and nothing that needs
rewiring.

- **SPI (GPIO0/1/4/5) is the chip's native FSPI IOMUX, not the GPIO
  matrix.** GPIO0=FSPIQ (MISO), GPIO1=FSPICS0 (CS), GPIO4=FSPICLK (SCLK),
  GPIO5=FSPID (MOSI) are the ESP32-H2's dedicated fast-SPI pins. Routing
  CC1101+OLED SPI through them instead of arbitrary GPIO-matrix pins is
  the better choice for signal integrity/timing margin at the SPI clock
  this firmware uses, not just a free pick. GPIO2 and GPIO3 are the
  matching FSPIWP/FSPIHD (write-protect/hold) IOMUX pins, unused by a
  single-bit SPI peripheral like the CC1101 or this OLED, so reusing them
  as plain GPIO (battery ADC, GDO0) doesn't conflict with anything.
- **GPIO2-5 are also the chip's default external-JTAG pins (TMS/TDO/TCK/
  TDI), gated by the GPIO25 strapping pin.** GPIO25 selects whether JTAG
  is routed to those pins or to the built-in USB-to-JTAG bridge on
  GPIO26/27 (the default, and what this project uses for `idf.py
  monitor`/flashing). This firmware never touches GPIO25, so it stays at
  its default and GPIO2-5 are ordinary GPIOs with no JTAG contention.
- **GPIO1-5 are this chip's only ADC1 channels.** `PIN_BATTERY_ADC
  (GPIO2)` is one of the five ADC-capable pins, correctly chosen for the
  battery divider input.
- **GPIO9 (`PIN_BUTTON_BOOT`) and GPIO8 (`PIN_NEOPIXEL`) are two of this
  chip's three strapping pins** (the third, GPIO25, is covered above).
  GPIO9 low at reset is literally how "hold BOOT" enters the ROM
  bootloader — using it as the BOOT button is the standard, intended use
  of that pin, not a hazard. **GPIO8 is more subtle: it's also this
  board's own onboard WS2812 RGB LED**, so `PIN_NEOPIXEL` here is driving
  the board's built-in LED, not a separate external one — consistent, not
  a wiring mistake. GPIO8's strap value only matters when GPIO9 is
  already low (i.e. only while deliberately forcing the ROM bootloader by
  holding BOOT at reset/power-on); in that narrow window a NeoPixel
  update in flight, or whatever level the LED leaves the line at, could
  in principle bias which secondary download mode gets selected. In
  practice this board's own USB-Serial/JTAG link resets and re-enters the
  bootloader automatically for `idf.py flash` (DTR/RTS, no manual BOOT
  press needed), so this only matters if you ever flash by physically
  holding BOOT — and even then, worst case is picking the "wrong" of two
  working download modes, not bricking anything. Not worth rewiring; just
  worth knowing if a manual BOOT-held flash ever behaves oddly.
- **GPIO13 (`PIN_STATUS_LED`) is this board's onboard blue LED** — another
  deliberate reuse of what the board already has, not a second LED.
- **The new rfcat bridge (`RFCAT` command) deliberately avoids GPIO15-20**
  (reserved for this package's in-package SPI flash, not broken out to
  any pin) by riding the existing native USB-Serial/JTAG link instead of
  a second UART — see the rfcat section below for the trade-off that
  choice makes (console logging pauses while the bridge is on).
- **GPIO6/GPIO7 (`PIN_BUTTON_UP`/`PIN_BUTTON_DOWN`)**: some public
  SuperMini pinout references list only GPIO0-5, 8-14, 22, 23-27 as
  broken out and omit GPIO6/7 entirely without saying why (and
  contradict their own summary counts elsewhere on the same page) — likely
  an incomplete source rather than a real hardware gap, since this
  firmware's Up/Down buttons on GPIO6/7 are already built and working
  across this project's history. Worth a quick continuity check with a
  multimeter only if Up/Down ever misbehave; nothing in this review found
  an actual conflict for those two pins.

Net assessment: the radio/display pins are not just free picks, they're
the electrically better choice (native SPI IOMUX), the ADC pin is one of
the few that can be, and the two strapping pins in use (GPIO9 for BOOT,
GPIO8 for the NeoPixel) are both standard, intentional reuses of what the
board already provides. Nothing here changed as a result of this review;
it's a documentation pass, not a rewiring recommendation.

## Battery Measurement

The board's battery pads are power connections, not a voltage-sense output. Do not connect a Li-ion battery directly to an ESP32 GPIO: a charged cell can reach 4.2 V and exceed the ADC input range.

To measure battery voltage, install an external resistor divider:

```text
BAT+ ---- Rtop ----+---- GPIO2 (ADC1_CH1)
                   |
                 Rbottom
                   |
GND ---------------+---- ESP32-H2 GND
```

The defaults in `main/pager_config.h` are `Rtop = 100 kOhm` and `Rbottom = 100 kOhm`, so 4.2 V at the battery produces about 2.1 V at the ADC pin. Use the actual installed resistor values in `BATTERY_DIVIDER_TOP_OHMS` and `BATTERY_DIVIDER_BOTTOM_OHMS`; the firmware calculates:

```text
battery_mV = adc_pin_mV * (Rtop + Rbottom) / Rbottom
```

After wiring and checking that the ADC pin voltage stays below the ESP32-H2 ADC limit, set `BATTERY_MONITOR_ENABLE` to `1`. The firmware uses calibrated ADC one-shot readings every five seconds and shows an estimated state of charge on Live. The estimate maps 3.3 V to 0% and 4.2 V to 100%; it is only a rough Li-ion indicator, not a fuel gauge. Battery reading remains disabled by default because this board revision has no built-in voltage-sense circuit.

## Controls and Menu

With the added buttons:

- **Up / Down:** move through menu items; browse older/newer history; decrease/increase the tuning candidate.
- **Select:** activate the selected menu item, apply a tuned frequency, enter history from Live, or return to Live from History.
- **BOOT fallback:** short press advances through menu items, message pages, and history; long press opens the menu or selects/applies the current item.

The menu contains:

- **Filter:** Monitor mode is the current default and stores/displays all decoded RICs. Private mode stores/displays only the selected own RIC. Switching modes clears saved history.
- **Frequency:** opens the receive-only tuner.
- **My RIC:** cycles the current own address through the RIC presets in `main/pager_presets.c`; the choice is stored in NVS and drives private filtering and own-page alerts.
- **TX test presets:** opens the transmitter screen.
- **RF tools:** opens the RF tools screen — logger start/stop, a one-shot scan+decode, replay the last scan, browse the saved log, clear it, a gimmick rolling-code replay, toggling the rfcat bridge, and a buzzer test. Everything in that list is reachable here with no phone and no typing, since hex entry doesn't work with one button; `RFBRUTE` (start/DeBruijn/stop) and `RFTESTSIG` are not, since both need typed parameters (a protocol name and bit count, or a pattern and duration/CONFIRM) that don't fit a Up/Down/Select menu — those stay BLE/rfcat-only.
- **Live display:** returns to the main screen.
- **Message history:** shows the eight most recent saved messages.
- **Return:** goes back to the previous screen.

### RF tools screen

Same one-button pattern as the TX screen: BOOT (or UP/DOWN) tap cycles the eight actions, BOOT hold (or Select) runs the highlighted one. The actions are: **Logger: Start/Stop** (toggles the background sniffer in place, label flips to show state), **Scan + Decode** (one `RF_RAW_CAPTURE_DEFAULT_MS` capture at the current frequency, reported inline as `<PROTOCOL> <hex>` or `N PULSES, NO MATCH`), **Replay Last Scan** (resends the most recent capture, from either Scan or the logger), **View Saved Log** (opens a log browser — tap cycles entries, hold/BOOT-hold returns to the menu — using the exact same page-scroll convention as Message History), **Clear Saved Log**, **Gimmick Roll Replay** (mechanically the same raw replay as Replay Last Scan, but labeled and reported honestly as the `RFROLLREPLAY` novelty, not implying it'll actually open anything rolling-coded), **RFCAT: Start/Stop** (toggles the rfcat bridge in place, same as `RFCAT ON`/`OFF` over BLE), and **Buzzer Test** (plays the same chirp as `BUZZER TEST`). The logger and the manual actions share the CC1101/GDO0 line and cannot run at once; running a manual action while the logger is on is refused with a status message asking to stop the logger first.

The tuner steps in 25 kHz increments across 433.000 to 435.500 MHz. Up/Down choose either direction; Select applies the frequency, recalibrates the CC1101, and resumes reception. With BOOT only, short presses step upward and wrap at the end; a long press applies the candidate.

The live screen updates while a message is decoded. Messages up to 159 characters are displayed over multiple pages. In Live, BOOT short-press advances message pages and then opens history. The OLED turns off after 5 seconds without UI activity; button presses wake it. Incoming messages are still decoded and saved while the OLED is off, but do not wake the display. Once the UI is idle and no carrier is detected, the ESP32 enters light sleep while the CC1101 remains in continuous receive. Carrier sense on GDO0 wakes the ESP32; GDO0 is restored to asynchronous data output for POCSAG decoding.

Pages addressed to `MY_RIC` (default `1234567`) flash the normal LED on GPIO13 and NeoPixel on GPIO8 for approximately three seconds.

## TX Test Presets

Edit `ric_presets[]` and `tx_message_presets[]` in `main/pager_presets.c`. The same RIC list is used for the own-RIC selector and TX destination selector. The supplied list contains `MY PAGER` (`1234567`) and an example `TEST RIC 1` (`1234568`). Replace/add entries for pagers in your test setup.

`POCSAG_TX_ENABLE` in `main/pager_config.h` is enabled. The TX screen selects a destination with Up/Down and cycles the message with Select or BOOT tap. A long hold of Select or BOOT sends one short POCSAG alpha page. Presets include `POCSAG TEST`, `HELLO FROM H2`, and a generated `SYSTEM STATE` snapshot containing frequency, detected baud, history count, and battery percentage if battery sensing is enabled. The sender limits text to 32 characters, emits three batches, sets the CC1101 PATABLE entry from `TX_PATABLE_VALUE` (`0xC0`, the high-power entry, nominally about +10 dBm at 433 MHz), pauses sampling while transmitting, restores RX afterward, and enforces a 10-second minimum interval between sends.

## Source Modules

- `pager_config.h`: board pins and build-time radio, battery, and TX settings.
- `pager_presets.c` / `pager_presets.h`: editable RIC and outbound message lists.
- `pager_ble.c` / `pager_ble.h`: NimBLE GATT server, pairing, command queue.
- `pager_ook.c` / `pager_ook.h`: raw OOK/ASK capture and replay for the `RFCAP`/`RFPLAY`/`RFSEND` BLE commands.
- `pager_rfcode.c` / `pager_rfcode.h`: fixed-code (non-rolling) protocol decode/encode for `RFDECODE`/`RFCODESEND`/`RFLOG`, the rolling-code detection heuristic (with a named KeeLoq-shaped guess), the protocol-bits lookup `pager_brute.c` uses, and the de Bruijn sequence generator + continuous-stream encoder `RFBRUTE DEBRUIJN` uses.
- `pager_tx.c` / `pager_tx.h`: CC1101 asynchronous POCSAG test framing and RX restoration.
- `pocsag_bch.c` / `pocsag_bch.h`: POCSAG BCH/parity correction.
- `pager_cc1101.c` / `pager_cc1101.h`: the generic CC1101 register/strobe/frequency driver and named modem presets (moved out of `main.c` so it's one self-contained module); `main.c` binds it to the CC1101 SPI handle once at startup and calls it exactly as it did when these were its own static functions.
- `pager_radio.c` / `pager_radio.h`: the CC1101 hardware packet engine (FIFO TX/RX, sync word, CRC) for `RFPKTCFG`/`RFPKTTX`/`RFPKTRX`, and the generic register peek/poke/strobe wrappers for `RFPEEK`/`RFPOKE`/`RFSTROBE` and the rfcat bridge.
- `pager_brute.c` / `pager_brute.h`: fixed-code keyspace bruteforce (`RFBRUTE`) — paces sends, holds no radio state of its own.
- `pager_rfcat.c` / `pager_rfcat.h`: the rfcat-compatible serial bridge (`RFCAT`), riding the USB-Serial/JTAG console link; `tools/rfcat_serial_shim.py` is its Python-side counterpart.
- `pager_buzzer.c` / `pager_buzzer.h`: LEDC-driven piezo buzzer tones (`BUZZER`), used for the incoming-page alert chirp and manual test/feedback beeps.
- `main.c`: application startup, receiver bitstream/state machine, NVS history, display, controls, and module coordination.

## Persistent Message History

The firmware stores the eight-entry message ring in the default NVS partition. Saved messages are restored after reboot or power loss. Private mode saves only `MY_RIC`; Monitor mode saves all decoded RICs. Changing the filter mode clears the stored history. NVS is initialized automatically on startup; if its metadata is incompatible or out of free pages, ESP-IDF recovery may erase the NVS partition and the saved messages.

## Flash Layout

The ESP32-H2 has 4 MB of flash, and `sdkconfig` now sets the ESP image header flash size to 4 MB. The existing single-app partition layout is retained: it provides a 1 MB factory application partition plus the standard NVS and PHY partitions. The remaining flash is currently unused; the firmware does not resize partitions automatically.

## BLE Phone Control

An optional NimBLE peripheral lets a phone read incoming pages and control the device. It exposes the Nordic UART Service (`6E400001-B5A3-F393-E0A9-E50E24DCCA9E`), so generic apps such as nRF Connect or Serial Bluetooth Terminal work: write text commands to the RX characteristic, subscribe to the TX characteristic for replies and pages.

BLE is **on at first boot** (`BLE_DEFAULT_ENABLE 1`); toggle it from the menu (`BLE: ON/OFF`) and the choice is saved in NVS. While a phone is connected the MCU cannot light-sleep; while merely advertising it still can (BLE sleep + BT wakeup), at the cost of some current and connection latency. Set `BLE_ENABLE 0` to compile it out.

The exact same command language also works as a plain-text console on the USB-Serial/JTAG link `idf.py monitor` uses (one command per line) — no phone or BLE pairing needed for commands that don't need to see a reply (`FREQ 433.92`, `RFCAT ON`, `SLEEP ON`, ...). Replies currently only go out over BLE notify (`pager_ble_send`), so a serial-only session is send-only; anything that needs to see output back should still use a BLE companion app or `nRF Connect`. This is what lets `tools/rfcat_serial_shim.py`'s `enable_bridge()` turn the rfcat bridge on over the same cable used for flashing, with no BLE step at all.

**Pairing:** with `BLE_REQUIRE_PAIRING 1` (default) every command needs an encrypted, authenticated link, because a command can key the transmitter. When a phone pairs, the OLED wakes and shows a 6-digit PIN to enter on the phone. Bonds are stored in NVS. `BLE_FIXED_PASSKEY` can set a fixed PIN for testing, but it is weak.

| Command | Action |
| --- | --- |
| `HELP`, `STATUS`, `RICS` | Command list; frequency / own RIC / filter / baud / history count; RIC presets |
| `HIST [n]` | Latest `n` saved messages (default 3) |
| `SEND <ric> <text>` | Transmit one page (ASCII, at most `TX_MAX_MESSAGE_CHARS`, honours `TX_MIN_INTERVAL_MS`) |
| `FREQ <MHz>` | Retune RX/TX within `TUNE_MIN_HZ`..`TUNE_MAX_HZ`; saved in NVS |
| `MYRIC <ric>` | Set own RIC to any value 0..2097151; saved in NVS |
| `FILTER ALL\|MY` | Monitor all RICs or only own RIC (clears history) |
| `CLEAR` | Erase message history |
| `RFCAP [ms] [MHz]` | Record a raw 433 MHz OOK/ASK pulse train (CC1101 switched to ASK for the call, restored after); reports the pulse list |
| `RFPLAY [MHz]` | Replay the last `RFCAP` without re-uploading it |
| `RFROLLREPLAY [MHz]` | Gimmick replay of the last capture — NOT RollJam, see below |
| `RFSEND <MHz> <w,w,...>` | Replay a pulse list sent from the phone (pulse widths in microseconds, alternating on/off, starting "on") |
| `RFDECODE` | Re-run the fixed-code decoder on the last `RFCAP` |
| `RFCODESEND <protocol> <hex> [T us] [repeats] [MHz]` | Transmit a 24-bit code directly in the named protocol, no raw pulse list needed |
| `RFLOG ON\|OFF\|STATUS` | Background sniffer: repeats short listen windows and logs whatever it decodes to flash instead of receiving pages |
| `RFLOGREAD [n]` | Read back the last `n` (default all) entries the logger saved |
| `RFLOGCLEAR` | Erase the saved RF log |
| `RFPEEK <reg>` / `RFPOKE <reg> <val>` / `RFSTROBE <cmd>` | Direct CC1101 register/strobe access (`main/pager_cc1101.c`/`pager_radio.c`) |
| `RFPKTCFG <mod> <drate> <chanbw> <sync hex> <maxlen> [MHz]` | Configure the CC1101's own hardware packet engine (FIFO, sync word, CRC) |
| `RFPKTTX <hex>` / `RFPKTRX [timeout_ms]` | Send/receive one packet through that engine |
| `RFBRUTE START <proto> <bits> [start] [end] [T us] [delay_ms] [MHz] \| DEBRUIJN <proto> <bits> [T us] [MHz] \| STOP \| STATUS` | Fixed-code keyspace bruteforce (`main/pager_brute.c`); `DEBRUIJN` is the one-shot, far-fewer-transmissions mode |
| `RFCAT ON\|OFF\|STATUS` | rfcat-compatible bridge over the USB console link (`main/pager_rfcat.c`) |
| `RFLS` / `RFSAVE [name]` / `RFSAVEB [name]` / `RFLOAD <name>` / `RFRM <name>` / `RFGET <name>` | List / save-as-`.sub` / save-as-`.ook` / load / delete / download a SPIFFS file |
| `RFPUT <name>` | Upload, create, or edit a text file (script or otherwise): send lines, end with a line that's exactly `PUT END`. Both companion apps use this (together with `RFGET`) for their file/script editors — download, change, upload back under the same name. See `docs/BLE_PROTOCOL.md`. |
| `BUZZER TEST \| BEEP <freq_hz> [ms] \| OFF` | Piezo buzzer on GPIO22 (`main/pager_buzzer.c`) |
| `RFTESTSIG <CW\|CHIRP\|NOISE> <secs> CONFIRM [MHz]` | SDR test waveforms — not for jamming, see below |

### RF Raw Capture/Replay

`RFCAP`/`RFPLAY`/`RFSEND` are a small "Flipper-style" 433 MHz raw tool for OOK/ASK remotes (garage doors, doorbells, sockets, weather sensors). The firmware records or replays the pulse train on `main/pager_ook.c`; most protocols are left for the phone to decode, deliberately offloaded rather than attempted on the MCU. `RFCAP` reports `RFCAP <count> <freq_hz>` followed by `RFD <w,w,...>` lines (widths in microseconds, alternating on/off starting "on"); `RFPLAY` replays the last capture; `RFSEND` takes a pulse list directly (bounded by `RF_RAW_SEND_MAX_PULSES` per line — use `RFCAP`+`RFPLAY` for longer captures). The CC1101 is switched to ASK/OOK and back to the POCSAG 2-FSK receiver configuration for each call; `BLE_ALLOW_RF_RAW` and `RF_RAW_ENABLE` gate it independently of paging TX.

A family of fixed-code (non-rolling) protocols is decoded/encoded on-device, in `main/pager_rfcode.c`: one short pulse `T`, a sync pair, then 24 data bits each an on/off pair whose ratio tells 0 from 1, sent several times back to back — the encoding behind most cheap 433 MHz sockets, doorbells, PIRs and garage/barrier remotes. **Princeton** (PT2262/EV1527) is the one widely documented, named member; `FIXED-B`/`FIXED-C`/`FIXED-D` are sibling ratio variants seen on similar chips, named generically because they're best-effort matches for a *family* of encoders rather than a guarantee of exact compatibility with one specific part. `RFCAP` tries every known protocol on the capture and reports `<PROTOCOL> <hex> T=<us> REPEATS=<n>` if one matches; `RFDECODE` re-checks the last capture without recapturing; `RFCODESEND <protocol> <hex> [T us] [repeats] [MHz]` transmits a 24-bit code straight away in the named protocol, no raw pulse list needed (defaults: `RF_PRINCETON_DEFAULT_PULSE_US`, `RF_PRINCETON_DEFAULT_REPEATS`; the protocol list is also echoed on a bad command). Anything none of these match — rolling codes (deliberately out of scope; this project does not attempt to defeat them), other bit encodings, longer frames — still works through the raw `RFCAP`/`RFPLAY`/`RFSEND` path.

### RF Remote Logger

`RFLOG ON` turns the CC1101 into a standing 433 MHz sniffer instead of a POCSAG receiver: it repeats short listen windows (`RF_LOG_WINDOW_MS`, default 400 ms), decodes each with the same protocol table as `RFCAP`, and keeps a flash-backed (NVS) table of the last `RF_LOG_COUNT` (default 16) *distinct* protocol+code pairs seen — survives reboot and power loss, and can be read back with `RFLOGREAD` whether or not a phone was connected when it was recorded. Seeing the same protocol+code again later does not add a duplicate row: it bumps that row's `COUNT` instead, so a remote that keeps getting pressed accumulates a count over time while a one-off decode (RF noise that happened to match a protocol's ratios once) stays at `COUNT=1` — `RFLOGREAD`'s count column is exactly the signal meant to separate the two; a real entry worth caring about is one with `COUNT` > 1 across more than one listen session, a low/"garbage" one is `COUNT=1`. A repeat within `RF_LOG_DEBOUNCE_MS` of the immediately preceding sighting (a button held down, or auto-repeat) only counts once, to limit flash writes. `RFLOG OFF` restores POCSAG reception. While it's on: paging reception is suspended, `RFCAP`/`RFPLAY`/`RFSEND`/`RFDECODE`/`RFCODESEND` are refused (same CC1101, one owner at a time), light sleep is blocked, and the UI/BLE command loop is sluggish, since each listen window blocks the main task for its full duration — this is a deliberate trade-off for a "basics" implementation, not a background service.

### Everything else the CC1101 can do (except rolling codes)

Beyond the raw-OOK and fixed-code tools above, four more pieces round out
"everything the CC1101 chip itself can do" short of defeating a rolling
code:

- **Rolling-code detection (not replay).** When `RFCAP`/`RFDECODE` find no
  fixed-code match, `pager_rfcode_rolling_hint()` (`main/pager_rfcode.c`)
  checks whether the capture still *looks* like a real digital transmission
  (most pulses cluster as small integer multiples of one base unit) but is
  far longer than any 12/24-bit fixed code here — the shape of a KeeLoq-
  style or automotive rolling-code frame (40-130 bits). If so, `RFCAP`
  reports `ROLLING CODE SUSPECTED (...)` instead of a bare `NO MATCH`, so it
  reads as "this won't open anything by replaying it", not "try again". If
  the frame length lands in KeeLoq's well-documented ~64-70-bit band
  specifically — by far the most common rolling-code chip behind garage/
  gate/car remotes — the reason string names it "KeeLoq-shaped"; outside
  that band it stays a generic "unidentified rolling-code shape" rather
  than guessing a brand on weaker grounds. Still a guess from frame length
  alone, never a decode of the (encrypted) payload. This is a heuristic,
  not a classifier with a published false-positive rate — and, same as
  everywhere else in this project, there is no attempt to predict, crack,
  or replay the code itself in any way that would actually open anything;
  that needs two radios (RollJam-style capture-and-relay) this hardware
  doesn't have.
- **Rolling-code "gimmick" replay (`RFROLLREPLAY`), explicitly not
  RollJam.** Capture a remote press out of range of the target (`RFCAP`,
  far from the door/gate/car), walk back within range later, and
  `RFROLLREPLAY` transmits that exact same captured frame. It is offered
  because "press far away, trigger later" is a fun, harmless trick to try
  — but it is mechanically just a replay of a *stale* captured frame, with
  no jamming step to stop that frame's counter from already having been
  consumed (or superseded) by the real receiver, which is what RollJam
  actually needs a second radio for. Every real rolling-code receiver this
  was tried against should reject it; the command prints that expectation
  in the disclaimer every time it runs rather than implying otherwise.
- **Fixed-code keyspace bruteforce (`RFBRUTE START`).** Walks every code in
  a bit range for one named `pager_rfcode.c` protocol — e.g. all 4096
  values of a 12-bit CAME/NICE barrier remote, or a narrowed range once
  some bits are known (DIP switches, partial capture) — pacing sends with
  `delay_ms` between codes. `main/pager_brute.c` holds no radio state
  itself; it only paces and reports progress, calling back into the same
  encode+transmit path `RFCODESEND` uses. Refuses to start for a protocol
  it can't encode, so there is nothing to "bruteforce" against a rolling
  code.
- **De Bruijn-sequence bruteforce (`RFBRUTE DEBRUIJN`).** The same trick
  Flipper Zero's fixed-code bruteforce uses: many cheap receiver chips just
  continuously shift incoming bits through a comparator and fire as soon
  as any N consecutive bits match the stored code, rather than demanding a
  fresh sync pulse before every comparison. For a receiver shaped like
  that, one continuous transmission whose every N-bit window is a distinct
  value (a de Bruijn sequence, `pager_rfcode_debruijn_bits()`) covers the
  whole N-bit keyspace in roughly `1/N` the transmission time of framing
  each code separately. The sequence construction itself is ordinary,
  well-understood combinatorics (the classic FKM algorithm; nothing
  RF-specific or uncertain about it) — what *is* an assumption is that the
  target decodes that way, so it won't help against a receiver that
  insists on a fresh sync/repeat count per comparison, and it is, same as
  `RFBRUTE START`, only ever for a fixed code. Capped at
  `RF_BRUTE_DEBRUIJN_MAX_BITS` (default 14) to keep the transient bit/pulse
  buffers it mallocs bounded on an ESP32-H2's heap.
- **Generic CC1101 packet-mode engine (`RFPKTCFG`/`RFPKTTX`/`RFPKTRX`).**
  Everything above either bit-bangs raw pulse timing (`pager_ook.c`) or
  frames POCSAG by hand (`pager_tx.c`); this instead drives the chip's own
  packet engine (`main/pager_radio.c`): hardware sync-word search, FIFO-
  based TX/RX, optional CRC-16. Pick a modulation (2-FSK/GFSK/ASK-OOK/
  4-FSK/MSK), data rate, channel bandwidth and sync word, then send or
  receive ordinary byte packets — the way a generic CC1101-based sensor,
  remote, or SDR-dongle protocol actually uses the radio, rather than
  timing individual pulses. `RFPKTRX` reports the payload plus RSSI and
  LQI/CRC-OK from the CC1101's own APPEND_STATUS bytes.
- **Direct register/strobe access (`RFPEEK`/`RFPOKE`/`RFSTROBE`).** Thin,
  deliberately unrestricted wrappers (`main/pager_cc1101.c`) around single-
  register read/write and command strobes — the same primitives every
  higher-level tool in this firmware (and rfcat) is built from. A command
  here can misconfigure the radio exactly like poking CC1101 registers
  from a Python rfcat script can; nothing is sanity-checked beyond the
  SPI address range.

All of the above share the same "one owner at a time" rule as the
logger/hunt/FA sweep/raw-capture tools: `radio_tool_busy()` in `main.c`
refuses to start one while another is already running, and refuses the
others while `RFBRUTE`/`RFCAT` is active.

### Buzzer

`BUZZER TEST` plays a short two-tone chirp, `BUZZER BEEP <freq_hz> [ms]`
plays one tone, `BUZZER OFF` silences it immediately. `main/pager_buzzer.c`
drives a piezo buzzer on `PIN_BUZZER` (GPIO22) as a plain square wave on
one LEDC channel — not audio, just a tone generator. The incoming-page
alert chirps it automatically alongside the existing LED/NeoPixel flash.
Every beep is capped at `BUZZER_MAX_MS` (default 5 s) regardless of what's
asked for. Compiles out entirely when `BUZZER_ENABLE` is 0.

### RF test-signal generator (for testing *your own* SDR — not a jamming tool)

`RFTESTSIG <CW|CHIRP|NOISE> <1-5 secs> CONFIRM [MHz]` transmits a short,
bounded reference waveform — a steady tone, a swept tone, or a
pseudo-random burst pattern — built from the exact same finite pulse-train
primitive (`pager_ook_transmit()`) every other TX command here already
uses; there is no "hold the trigger down" or "leave it on" mode anywhere
in this firmware. It exists for checking *your own* SDR/receiver's
AGC/waterfall/demodulator against signal shapes commonly associated with
RF jamming, not for jamming anything. It:

- is built in by default (`RF_TESTSIG_ENABLE=1`), at this project owner's
  explicit request for their own hardware — set it back to 0 to compile it
  out entirely, which is the safer choice for anyone redistributing this
  firmware to someone else's hardware, where that acknowledgment of
  responsibility can't be assumed;
- refuses to run without the literal `CONFIRM` token, and prints a
  disclaimer every time it does run, regardless of the build flag above;
- hard-caps duration at `RF_TESTSIG_MAX_S` (default 5 s) no matter what is
  requested, and enforces a cooldown (`RF_TESTSIG_COOLDOWN_MS`, default
  10 s) between bursts — also regardless of the build flag.

Transmitting RF energy — at any power, on any pattern — is governed by
your local spectrum/telecom regulator (e.g. FCC Part 15 in the US)
wherever this hardware is operated. That is the operator's responsibility
to know and follow, on hardware the operator owns and is legally allowed
to transmit on; it is not something this firmware enforces or can enforce,
and it must never be pointed at interfering with anyone else's equipment
or communications. Building this in is an acknowledgment of that, not a
safety feature in itself.

### rfcat-compatible bridge

[rfcat](https://github.com/atlas0fd00m/rfcat) drives a CC1101/CC1110/
CC1111 USB dongle over USB bulk transfers and its own "app/cmd" mailbox
protocol, talking to firmware that runs on the dongle's own MCU. This board
has no such dongle MCU — the CC1101 here is just a SPI radio driven by the
same ESP32-H2 that does everything else — so byte-for-byte compatibility
with rfcat's USB wire protocol isn't practical. `main/pager_rfcat.c`
instead exposes the small set of *primitives* rfcat scripts actually call
— `peek`/`poke`/`strobe`, `setFreq`, `setMdmModulation`/`DRate`/`ChanBW`/
`SyncWord`/`Deviatn`, `setPower`, `RFxmit`/`RFrecv`, `getRSSI` — over a
simple length-prefixed binary frame (`0xAA 0x55 <cmd> <len> <payload>
<checksum>`), reachable over **the board's existing USB cable**: the same
native USB-Serial/JTAG link `idf.py monitor` already uses, not a second
UART and no extra wiring.

The trade-off of sharing that link: turning the bridge on (`RFCAT ON`,
menu or BLE) turns the console's log level down (`RFCAT_LOG_LEVEL`) so
plain-text log lines can't land inside a binary frame — `idf.py monitor`
goes quiet for as long as the bridge runs — and light sleep is blocked
while it's on, same as an active BLE connection. The frame format's
`0xAA 0x55` preamble and checksum are deliberately resynchronizing, so any
stray byte that still gets through (or a dropped byte) is discarded as a
bad frame rather than misread.

`tools/rfcat_serial_shim.py` is a drop-in Python class, `PagerRfCat`, with
those exact rfcat method names and signatures, built on `pyserial` talking
to the same port `idf.py monitor` uses. An existing rfcat script that only
calls those primitives needs just its construction line changed:

```python
d = rfcat.RfCat()                     # before
d = PagerRfCat("/dev/ttyACM0")        # after
```

No rolling-code support here either: `RFxmit`/`RFrecv` move exactly the
bytes handed to them.

### Universal Radio Hacker (URH)

No bridge needed for offline analysis: `RFSAVE` writes captures as
Flipper Zero's `.sub` RAW text format, which URH opens natively (File ->
Open, no conversion) — pull one off the device with either companion
app's file browser or `RFGET` and load it straight into URH.

For a live one-shot push into a running URH session instead,
`tools/urh_bridge.py` (needs `bleak`: `pip install bleak`) triggers an
`RFCAP` over BLE, turns the pulse widths into a synthetic IQ recording,
and writes a `.complex` file and/or pushes it to URH's Network SDR
Interface (its own TCP protocol — confirmed against URH's source, not
rtl_tcp-compatible; URH only processes the batch once the connection
closes, so this is "one capture at a time", not continuous streaming).
See the script's own docstring and `docs/TOOLS.md` for the detail.

Each decoded page is pushed to the phone as `RX <ric> F<function> <text>`. Commands are case-insensitive and need no line ending. `BLE_ALLOW_TX` and `BLE_ALLOW_CONFIG` can disable SEND or the config commands at build time.

**Companion app:** `companion/index.html` is a single-file Web Bluetooth page (about 70 lines, no install, no dependencies). Open it in Chrome or Edge on Android or desktop, tap Connect, pair with the PIN shown on the OLED, then send pages, set the frequency or read history; incoming pages appear in the log. Web Bluetooth needs a secure context: `file://` works on desktop, and on Android serve it over HTTPS (for example GitHub Pages). iOS Safari does not support Web Bluetooth.

## Configuration

All build-time settings are in `main/pager_config.h`, grouped into Radio, Transmitter, UI/power, Battery, BLE and Receiver. Each is wrapped in `#ifndef`, so it can be overridden from `main/CMakeLists.txt` (`target_compile_definitions(${COMPONENT_LIB} PRIVATE BLE_DEVICE_NAME="X")`) without editing the header. Highlights:

- Radio: `RF_FREQ_HZ`, `CC1101_XTAL_HZ`, `TUNE_MIN_HZ/MAX_HZ/STEP_HZ`, `CC1101_MDMCFG4/MDMCFG3/DEVIATN`, `RSSI_OFFSET_DBM`, `MY_RIC`.
- TX: `POCSAG_TX_ENABLE`, `TX_MIN_INTERVAL_MS`, `TX_MAX_MESSAGE_CHARS`, `TX_PATABLE_VALUE`, `TX_BATCH_COUNT`, `TX_PREAMBLE_BITS`, `TX_BAUD_RATE`.
- UI/power: `OLED_IDLE_OFF_MS`, `LIGHT_SLEEP_DEFAULT_ENABLE`, `MONITOR_MODE_DEFAULT`, alert and flash timing, `BUTTON_DEBOUNCE_MS`, `BUTTON_LONG_PRESS_MS`, `STATUS_LOG_INTERVAL_MS`.
- Battery: `BATTERY_MONITOR_ENABLE`, divider resistors, `BATTERY_EMPTY_MV/FULL_MV`, `BATTERY_READ_INTERVAL_MS`.
- BLE: `BLE_ENABLE`, `BLE_DEFAULT_ENABLE`, `BLE_DEVICE_NAME`, `BLE_REQUIRE_PAIRING`, `BLE_FIXED_PASSKEY`, `BLE_BONDING`, `BLE_ALLOW_TX`, `BLE_ALLOW_CONFIG`, `BLE_ALLOW_RF_RAW`, `BLE_NOTIFY_RX`, `BLE_NOTIFY_ALL_RICS`, `BLE_ADV_INTERVAL_MS`, `BLE_PREFERRED_MTU`.
- RF raw: `RF_RAW_ENABLE`, `RF_RAW_MAX_SAMPLES`, `RF_RAW_CAPTURE_DEFAULT_MS`, `RF_RAW_CAPTURE_MAX_MS`, `RF_RAW_SEND_MAX_PULSES`.
- Fixed-code protocols: `RF_PRINCETON_ENABLE`, `RF_PRINCETON_TOLERANCE_PCT`, `RF_PRINCETON_DEFAULT_PULSE_US`, `RF_PRINCETON_DEFAULT_REPEATS`, `RF_PRINCETON_MAX_REPEATS`.
- RF logger: `RF_LOG_ENABLE`, `RF_LOG_COUNT`, `RF_LOG_WINDOW_MS`, `RF_LOG_DEBOUNCE_MS`, `BLE_ALLOW_RF_LOG`.
- Generic packet mode / register access: `RF_PKT_ENABLE`, `BLE_ALLOW_RF_PKT`.
- Fixed-code bruteforce: `RF_BRUTE_ENABLE`, `RF_BRUTE_MAX_BITS`, `RF_BRUTE_DEFAULT_DELAY_MS`, `RF_BRUTE_DEBRUIJN_MAX_BITS`, `BLE_ALLOW_RF_BRUTE`.
- rfcat bridge: `RFCAT_ENABLE`, `RFCAT_DEFAULT_ENABLE` (left 0 — `tools/rfcat_serial_shim.py` already sends `RFCAT ON` itself on connect, so defaulting this on too would just silence the console from first boot for no one), `RFCAT_LOG_LEVEL`, `BLE_ALLOW_RFCAT`.
- Buzzer: `BUZZER_ENABLE`, `BUZZER_FREQ_HZ`, `BUZZER_MAX_MS`, `BUZZER_ALERT_FREQ_HZ`/`BUZZER_ALERT_MS`, `BUZZER_CHIRP_FREQ1_HZ`/`FREQ2_HZ`/`STEP_MS`, `BUZZER_BUTTON_FEEDBACK_ENABLE` (a short click per button press), `BLE_ALLOW_BUZZER`.
- RF test-signal generator: `RF_TESTSIG_ENABLE`, `RF_TESTSIG_MAX_S`, `RF_TESTSIG_COOLDOWN_MS`, `RF_TESTSIG_CHIRP_SPAN_HZ`/`CHIRP_STEPS`, `BLE_ALLOW_RF_TESTSIG`. All of this project's feature-inclusion flags default to 1 (everything built in); see the RF test-signal generator section above before leaving `RF_TESTSIG_ENABLE=1` on firmware going onto hardware you don't personally own and operate.

Settings stored in NVS and applied at boot (the macro is only the first-boot default): own RIC, frequency, filter mode, light sleep, BLE on/off.

`sdkconfig.defaults` enables the NimBLE options the firmware needs. `sdkconfig` is git-ignored: an existing one keeps its old values, so delete it (or enable `CONFIG_BT_NIMBLE_*` via `idf.py menuconfig`) after pulling this change.

The firmware assumes a 26 MHz CC1101 crystal. Confirm the crystal and signal frequency for your hardware. The frequency tuner changes the receiver and transmitter frequency.

## Build and Flash

Open the project in ESP-IDF 6.0 with target `esp32h2`, then run:

```sh
idf.py build
idf.py -p PORT flash
idf.py -p PORT monitor
```

The component dependencies include the ESP-IDF GPIO, SPI, GPTimer, ADC, NVS, ROM timing, and Espressif LED-strip drivers.

## Limitations

This is a proof of concept, not a certified pager or radio product. Reception quality depends on CC1101 configuration, antenna, RF environment, and signal timing. The TX path has not been validated over the air against every CC1101 module/crystal/antenna combination. Own RIC, frequency, filter mode, sleep, BLE state and message history persist in NVS. BLE has been compile-tested only; pairing and notification behaviour still need checking on a phone.

This firmware has been built once against a real ESP-IDF 6.0 toolchain, which caught two real bugs (an unused leftover function, one `-Werror=maybe-uninitialized`) that have since been fixed. Everything added after that point — the expanded fixed-code protocol table, the named/KeeLoq-shaped rolling detection, `RFROLLREPLAY`, `RFBRUTE DEBRUIJN`, the buzzer, and `RFTESTSIG` — has **not** been test-built yet; it was written and reviewed carefully against this codebase's existing conventions (including manual brace/paren/`#if` balance checks, since this development environment has no ESP-IDF toolchain of its own), but `idf.py build` on real ESP-IDF 6.0 is the next real compile check and should be run before flashing.

Rolling-code detection (`ROLLING CODE SUSPECTED`, optionally "KeeLoq-shaped") is a heuristic based on frame shape, not a validated classifier; it can both miss real rolling-code transmitters and occasionally flag an unusually long fixed-code-like capture, and the KeeLoq-shaped guess is just "this frame is the length KeeLoq's usually cited at", not a decode of its (encrypted) payload. Nothing in this project predicts, cracks, or replays a rolling code in any way that would actually open something — `RFROLLREPLAY` only replays the exact stale frame captured earlier, which real rolling-code receivers should reject, and it says so. `RFBRUTE` (both `START` and `DEBRUIJN`) only works against protocols `pager_rfcode.c` can already encode, which excludes every rolling-code protocol by construction; `DEBRUIJN`'s transmission-count savings additionally assume the target receiver matches a continuously-shifting bit window rather than demanding a fresh sync pulse per code, which not every fixed-code receiver does. The rfcat bridge (`RFCAT`) is a compatible *subset* of rfcat's primitives behind a custom frame format, not rfcat's actual USB wire protocol — see the README section above and `main/pager_rfcat.h`/`tools/rfcat_serial_shim.py` for exactly what is and isn't covered. The generic CC1101 packet engine (`RFPKTCFG`/`RFPKTTX`/`RFPKTRX`) detects "packet complete" on RX by polling the FIFO byte count rather than a hardware interrupt, which is simpler but slower to recognize a finished packet than an interrupt-driven approach. `RFTESTSIG` is compiled out by default and exists only for testing your own SDR/receiver, never for jamming anything — see its own section above for the full disclaimer; its "CW"/"CHIRP" waveforms are approximations built from the same bounded pulse-train primitive as every other TX command here (brief save/restore-RX gaps between bursts, a stepped rather than continuous-phase frequency sweep for CHIRP), not a precision signal generator.
