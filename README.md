# ESP32-H2 POCSAG Receiver

An experimental ESP-IDF 6.0 pager tool for 1200-baud POCSAG using an ESP32-H2, CC1101, and 128x64 SPI SSD1306 OLED. The CC1101 is configured for a 26 MHz crystal and 435 MHz by default. Reception is decoded from its asynchronous GDO0 output. A preset-driven test transmitter is available from the UI.

## Hardware Pins

All button inputs are active-low and use the ESP32-H2 internal pull-ups. Connect external pushbuttons between their GPIO and GND. BOOT remains available as a complete single-button fallback: the entire menu, including every RF tool (logger, scan, replay, saved-log browsing, clear), is reachable with just a tap/hold on BOOT — works equally well wired to a single magnetic reed switch instead of a pushbutton.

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

The shared SPI bus runs CC1101 and the OLED on separate chip-select pins. Keep the listed SPI, RF, display, and LED pins unchanged unless you also update the firmware and wiring.

**Button wiring change:** GPIO2 is now reserved for the optional battery ADC. The optional Select button is GPIO14; if it is still wired to GPIO2 from an earlier firmware version, move it to GPIO14 before enabling battery monitoring.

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
- **RF tools:** opens the RF tools screen — logger start/stop, a one-shot scan+decode, replay the last scan, browse the saved log, and clear it. Every RF feature in the BLE command set (`RFLOG`/`RFCAP`/`RFPLAY`/`RFDECODE`/`RFLOGREAD`/`RFLOGCLEAR`) is reachable here with no phone and no typing, since hex entry doesn't work with one button.
- **Live display:** returns to the main screen.
- **Message history:** shows the eight most recent saved messages.
- **Return:** goes back to the previous screen.

### RF tools screen

Same one-button pattern as the TX screen: BOOT (or UP/DOWN) tap cycles the five actions, BOOT hold (or Select) runs the highlighted one. The actions are: **Logger: Start/Stop** (toggles the background sniffer in place, label flips to show state), **Scan + Decode** (one `RF_RAW_CAPTURE_DEFAULT_MS` capture at the current frequency, reported inline as `<PROTOCOL> <hex>` or `N PULSES, NO MATCH`), **Replay Last Scan** (resends the most recent capture, from either Scan or the logger), **View Saved Log** (opens a log browser — tap cycles entries, hold/BOOT-hold returns to the menu — using the exact same page-scroll convention as Message History), and **Clear Saved Log**. The logger and the manual actions share the CC1101/GDO0 line and cannot run at once; running a manual action while the logger is on is refused with a status message asking to stop the logger first.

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
- `pager_rfcode.c` / `pager_rfcode.h`: fixed-code (non-rolling) protocol decode/encode for `RFDECODE`/`RFCODESEND`/`RFLOG`.
- `pager_tx.c` / `pager_tx.h`: CC1101 asynchronous POCSAG test framing and RX restoration.
- `pocsag_bch.c` / `pocsag_bch.h`: POCSAG BCH/parity correction.
- `main.c`: application startup, receiver bitstream/state machine, NVS history, display, controls, and module coordination.

## Persistent Message History

The firmware stores the eight-entry message ring in the default NVS partition. Saved messages are restored after reboot or power loss. Private mode saves only `MY_RIC`; Monitor mode saves all decoded RICs. Changing the filter mode clears the stored history. NVS is initialized automatically on startup; if its metadata is incompatible or out of free pages, ESP-IDF recovery may erase the NVS partition and the saved messages.

## Flash Layout

The ESP32-H2 has 4 MB of flash, and `sdkconfig` now sets the ESP image header flash size to 4 MB. The existing single-app partition layout is retained: it provides a 1 MB factory application partition plus the standard NVS and PHY partitions. The remaining flash is currently unused; the firmware does not resize partitions automatically.

## BLE Phone Control

An optional NimBLE peripheral lets a phone read incoming pages and control the device. It exposes the Nordic UART Service (`6E400001-B5A3-F393-E0A9-E50E24DCCA9E`), so generic apps such as nRF Connect or Serial Bluetooth Terminal work: write text commands to the RX characteristic, subscribe to the TX characteristic for replies and pages.

BLE is **off at first boot** (`BLE_DEFAULT_ENABLE 0`). Turn it on from the menu (`BLE: ON/OFF`); the choice is saved in NVS. While a phone is connected the MCU cannot light-sleep; while merely advertising it still can (BLE sleep + BT wakeup), at the cost of some current and connection latency. Set `BLE_ENABLE 0` to compile it out.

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
| `RFSEND <MHz> <w,w,...>` | Replay a pulse list sent from the phone (pulse widths in microseconds, alternating on/off, starting "on") |
| `RFDECODE` | Re-run the fixed-code decoder on the last `RFCAP` |
| `RFCODESEND <protocol> <hex> [T us] [repeats] [MHz]` | Transmit a 24-bit code directly in the named protocol, no raw pulse list needed |
| `RFLOG ON\|OFF\|STATUS` | Background sniffer: repeats short listen windows and logs whatever it decodes to flash instead of receiving pages |
| `RFLOGREAD [n]` | Read back the last `n` (default all) entries the logger saved |
| `RFLOGCLEAR` | Erase the saved RF log |

### RF Raw Capture/Replay

`RFCAP`/`RFPLAY`/`RFSEND` are a small "Flipper-style" 433 MHz raw tool for OOK/ASK remotes (garage doors, doorbells, sockets, weather sensors). The firmware records or replays the pulse train on `main/pager_ook.c`; most protocols are left for the phone to decode, deliberately offloaded rather than attempted on the MCU. `RFCAP` reports `RFCAP <count> <freq_hz>` followed by `RFD <w,w,...>` lines (widths in microseconds, alternating on/off starting "on"); `RFPLAY` replays the last capture; `RFSEND` takes a pulse list directly (bounded by `RF_RAW_SEND_MAX_PULSES` per line — use `RFCAP`+`RFPLAY` for longer captures). The CC1101 is switched to ASK/OOK and back to the POCSAG 2-FSK receiver configuration for each call; `BLE_ALLOW_RF_RAW` and `RF_RAW_ENABLE` gate it independently of paging TX.

A family of fixed-code (non-rolling) protocols is decoded/encoded on-device, in `main/pager_rfcode.c`: one short pulse `T`, a sync pair, then 24 data bits each an on/off pair whose ratio tells 0 from 1, sent several times back to back — the encoding behind most cheap 433 MHz sockets, doorbells, PIRs and garage/barrier remotes. **Princeton** (PT2262/EV1527) is the one widely documented, named member; `FIXED-B`/`FIXED-C`/`FIXED-D` are sibling ratio variants seen on similar chips, named generically because they're best-effort matches for a *family* of encoders rather than a guarantee of exact compatibility with one specific part. `RFCAP` tries every known protocol on the capture and reports `<PROTOCOL> <hex> T=<us> REPEATS=<n>` if one matches; `RFDECODE` re-checks the last capture without recapturing; `RFCODESEND <protocol> <hex> [T us] [repeats] [MHz]` transmits a 24-bit code straight away in the named protocol, no raw pulse list needed (defaults: `RF_PRINCETON_DEFAULT_PULSE_US`, `RF_PRINCETON_DEFAULT_REPEATS`; the protocol list is also echoed on a bad command). Anything none of these match — rolling codes (deliberately out of scope; this project does not attempt to defeat them), other bit encodings, longer frames — still works through the raw `RFCAP`/`RFPLAY`/`RFSEND` path.

### RF Remote Logger

`RFLOG ON` turns the CC1101 into a standing 433 MHz sniffer instead of a POCSAG receiver: it repeats short listen windows (`RF_LOG_WINDOW_MS`, default 400 ms), decodes each with the same protocol table as `RFCAP`, and keeps a flash-backed (NVS) table of the last `RF_LOG_COUNT` (default 16) *distinct* protocol+code pairs seen — survives reboot and power loss, and can be read back with `RFLOGREAD` whether or not a phone was connected when it was recorded. Seeing the same protocol+code again later does not add a duplicate row: it bumps that row's `COUNT` instead, so a remote that keeps getting pressed accumulates a count over time while a one-off decode (RF noise that happened to match a protocol's ratios once) stays at `COUNT=1` — `RFLOGREAD`'s count column is exactly the signal meant to separate the two; a real entry worth caring about is one with `COUNT` > 1 across more than one listen session, a low/"garbage" one is `COUNT=1`. A repeat within `RF_LOG_DEBOUNCE_MS` of the immediately preceding sighting (a button held down, or auto-repeat) only counts once, to limit flash writes. `RFLOG OFF` restores POCSAG reception. While it's on: paging reception is suspended, `RFCAP`/`RFPLAY`/`RFSEND`/`RFDECODE`/`RFCODESEND` are refused (same CC1101, one owner at a time), light sleep is blocked, and the UI/BLE command loop is sluggish, since each listen window blocks the main task for its full duration — this is a deliberate trade-off for a "basics" implementation, not a background service.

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
