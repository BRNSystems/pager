# Firmware architecture

The project is one ESP-IDF component (`main/`). `main.c` owns the UI, the
BLE command dispatcher, the script engine and all the `RF*` command
handlers; everything below it is a focused driver or codec module that
`main.c` calls into. Most modules are compiled in or out by a flag in
`pager_config.h` (see `docs/BLE_PROTOCOL.md` and the README's
"Configuration" section for the flag list) rather than by `#ifdef`s
scattered through `main.c`.

## Module map

| File | Role |
|---|---|
| `main.c` | App entry point (`app_main`), OLED UI/menu, button handling, POCSAG RX loop, BLE command dispatcher (`ble_handle_command`), script engine (`script_tick`), and every `RF*`/`SCRIPT`/`BUZZER`/`SLEEP` command handler. |
| `pager_cc1101.c/.h` | Low-level CC1101 SPI register/strobe driver: single-register read/write, command strobes, the PLL frequency word, and the named modem presets (OOK/FSK/GFSK bandwidth+rate combinations) everything else builds on. |
| `pager_ook.c/.h` | OOK pulse-width capture/transmit on top of `pager_cc1101`: blocking capture-to-buffer, blocking transmit-from-buffer, and a streaming capture mode (ring buffer + poll) used by `RFSTREAM`/`RFREC`. |
| `pager_radio.c/.h` | Generic CC1101 **packet**-mode engine (FIFO-based TX/RX with sync word, fixed/variable length), as opposed to `pager_ook`'s raw pulse timing. Backs `RFPKTCFG`/`RFPKTTX`/`RFPKTRX`. |
| `pager_rfcode.c/.h` | Fixed-code (non-rolling) 433 MHz PWM protocol table: encode/decode for Princeton/EV1527-style and ~40 other named protocols, a rolling-code heuristic classifier, and the De Bruijn sequence generator used by `RFBRUTE DEBRUIJN`. |
| `pager_manchester.c/.h` | Manchester-coded fixed-code protocols (a different line coding from the PWM ones in `pager_rfcode`), same encode/decode shape. |
| `pager_sensor.c/.h` | Decoders for common 433 MHz sensor protocols (temperature/humidity weather stations, etc.) layered on raw OOK capture. |
| `pager_brute.c/.h` | Fixed-code keyspace bruteforce driver: iterates a code range for a given protocol/bit-width and transmits each one, used by `RFBRUTE START`. |
| `pager_tx.c/.h` | POCSAG page transmission (the pager's primary function): builds and sends one alpha/numeric page over FSK. |
| `pocsag_bch.c/.h` | BCH(31,21) syndrome table and 2-bit error correction for POCSAG codewords, used on receive. |
| `pager_presets.c/.h` | The named CC1101 modulation presets exposed to the BLE/UI layer (`RFPRESET`), on top of the raw preset table in `pager_cc1101`. |
| `pager_rfcat.c/.h` | rfcat-compatible serial bridge: speaks enough of the `rfcat`/`RfCat` wire protocol over the USB console for `tools/rfcat_serial_shim.py` to drive this board as if it were a YARD Stick One. |
| `pager_buzzer.c/.h` | LEDC-PWM piezo buzzer driver: test chirp, arbitrary beep, and the optional per-button-press feedback click. |
| `pager_ble.c/.h` | BLE GATT server exposing a Nordic UART Service (NUS)-shaped RX/TX characteristic pair; `main.c`'s command dispatcher reads lines via `pager_ble_next_command()` and writes replies via `pager_ble_send()`/`pager_ble_printf()`. |

## Data flow for a typical RF capture command

1. A phone (via `companion/index.html` or `companion-android/`, or
   `tools/urh_bridge.py`) writes a command string to the NUS RX
   characteristic — or, over the USB-Serial/JTAG link instead of BLE,
   `serial_console_service()` reads one straight off stdin (used by
   `tools/rfcat_serial_shim.py` to flip `RFCAT ON` with no BLE step).
2. `pager_ble.c` buffers it; `main.c`'s `ble_service()` pulls whole lines
   out with `pager_ble_next_command()` and hands each to
   `ble_handle_command()`.
3. `ble_handle_command()` uppercases the command keyword, keeps the rest
   of the line as `args`, and dispatches on an `if (!strcmp(line, "..."))`
   chain — see `docs/BLE_PROTOCOL.md` for the full command list.
4. RF commands call into `pager_ook`/`pager_radio`/`pager_rfcode`/etc. for
   the actual SPI work, then reply with one or more lines via
   `pager_ble_send()`/`pager_ble_printf()`.
5. Long-running operations (hunt, stream, long recording, scripts) are
   driven one step per iteration from the main loop rather than blocking,
   so the BLE link and OLED UI stay responsive.

## The script engine

A `.scr` file in SPIFFS is executed one line per main-loop tick by
`script_tick()`. Each non-control line is variable-substituted and handed
straight to `ble_handle_command()` — a script is literally a sequence of
the same BLE commands a phone would send. See `docs/SCRIPTING.md` for the
language reference (comments, `DELAY`, `LOOP`/`ENDLOOP`, `IF`/`ELSE`/`ENDIF`,
`PRINT`, `STOP`, and the `$PULSES`/`$DECODED`/`$CODE`/`$PROTO` variables).

## Filesystem (SPIFFS)

Captures (`RFSAVE`/`RFSAVEB`), long recordings (`RFREC`), and scripts all
live as flat files directly under `/spiffs`. There are three file shapes:

- **`.sub`** — Flipper Zero's text "SubGhz RAW File" format (frequency +
  space-separated signed pulse widths). Portable, human-readable, 3x
  larger than `.ook`.
- **`.ook`** — this project's own compact binary format: 4-byte magic
  `"OOK\x01"`, a `uint32_t` frequency, then raw `uint16_t` pulse widths to
  EOF. Not human-editable.
- **`.scr`** — plain text script files, see `docs/SCRIPTING.md`.

`RFPUT <name>` (see `docs/BLE_PROTOCOL.md`) can create or overwrite any of
these except that writing a well-formed `.ook` file by hand isn't
practical since it's binary — use it for `.scr`/`.sub`/`.txt` files.
