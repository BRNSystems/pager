# `tools/`

## `rfcat_serial_shim.py`

A Python shim giving `rfcat`-style scripts (`setFreq`/`setMdmModulation`/
`RFxmit`/`RFrecv`, etc.) a drop-in class, `PagerRfCat`, that talks to this
board over its normal USB serial link instead of to a real rfcat USB
dongle. The file's own module docstring is the authoritative reference
(frame format, which calls are supported, how to enable the bridge) —
read it before use rather than this summary going stale.

Companion piece: `main/pager_rfcat.c`/`.h` (the firmware side of the
framing) and the `RFCAT ON|OFF|STATUS` BLE command
(`docs/BLE_PROTOCOL.md`). The bridge runs on the USB console link, not
BLE, so this tool and a BLE-connected phone companion app can be used at
the same time.

`enable_bridge()`'s `send_console_command("RFCAT ON")` goes out over the
same USB serial link, not BLE — this only reaches the firmware because
of the plain-text serial console added alongside this tool (see
`docs/BLE_PROTOCOL.md`'s note on `serial_console_service()`); without
that, writing to the serial port while the binary bridge isn't already
active had nowhere to go.

## `urh_bridge.py`

A bridge to Universal Radio Hacker (URH). Two independent paths, see the
script's own docstring for the full detail:

1. **No script needed at all**: this firmware's `.sub` capture files
   (`RFSAVE`, downloadable with either companion app's "Get" button or
   `RFGET`) are Flipper Zero's RAW format, which URH imports natively —
   just open the file in URH directly.
2. **This script**, for a live one-shot push: triggers an `RFCAP` over
   BLE (needs `bleak`: `pip install bleak`), turns the pulse widths into
   a synthetic IQ recording, and either writes a `.complex` file or
   pushes it straight to a running URH session's Network SDR Interface
   (URH's own TCP protocol, confirmed against its source — not
   rtl_tcp-compatible).
