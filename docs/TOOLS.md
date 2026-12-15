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
