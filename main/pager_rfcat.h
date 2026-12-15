#pragma once

#include <stdint.h>
#include <stdbool.h>

/*
 * rfcat-compatible serial bridge.
 *
 * rfcat (https://github.com/atlas0fd00m/rfcat) normally talks to a CC1101-
 * or CC1110/CC1111-based USB dongle over USB bulk transfers running its own
 * "app/cmd" mailbox protocol against firmware inside the dongle's own MCU.
 * This board has no USB-attached CC1101 MCU of its own to run that
 * firmware on -- the CC1101 here is just a SPI radio driven by the same
 * ESP32-H2 that does everything else -- so byte-for-byte compatibility
 * with rfcat's actual USB wire protocol is not practical (and rfcat's own
 * docs/code are not vendored here to copy it exactly).
 *
 * What this module gives you instead, true to the user-visible part of
 * rfcat (the request, from someone who uses it): the same small set of
 * *primitives* rfcat scripts actually call -- peek/poke/strobe, setFreq,
 * setMdmModulation/DRate/ChanBW/SyncWord/Deviatn, setPower, RFxmit/RFrecv,
 * getRSSI -- reachable over the board's existing USB cable with a simple
 * length-prefixed frame instead of rfcat's own USB bulk protocol.
 * `tools/rfcat_serial_shim.py` is a drop-in Python class with those exact
 * method names and signatures, built on pyserial talking to the same
 * /dev/ttyACM* (or COMn) port `idf.py monitor` uses: existing rfcat
 * scripts that only use these calls need just their one
 * `d = rfcat.RfCat()` construction line swapped for
 * `d = PagerRfCat("/dev/ttyACM0")`, nothing else -- and no extra wiring,
 * since it rides the same USB cable already used to flash and monitor
 * this board (see the trade-off note below).
 *
 * Still deliberately no rolling-code support: RFxmit/RFrecv move whatever
 * bytes you give them, same as rfcat's; nothing here attempts to defeat a
 * code a protocol encrypts or rotates.
 *
 * Wire format (not rfcat's own -- see above): each frame is
 *   0xAA 0x55 <cmd:1> <len:1> <payload:len bytes> <checksum:1>
 * where checksum is the XOR of cmd, len and every payload byte. Replies
 * use the same framing, cmd echoed back, with the reply payload described
 * per command in pager_rfcat.c. A one-byte status (0 = OK) leads every
 * reply payload except PING/PEEK/GET_FREQ/RFRECV/GET_RSSI, which are
 * self-describing or carry their own error marker (see pager_rfcat.c).
 *
 * Transport: the native USB-Serial/JTAG link -- the same one `idf.py
 * monitor`/the console already use, no second UART and no extra wiring.
 * The trade-off: while the bridge is ON, log output on that link is
 * turned down (RFCAT_LOG_LEVEL in pager_config.h) so plain-text log
 * lines can't land inside a binary frame, and `idf.py monitor` goes
 * quiet for as long as it runs; the frame format's 0xAA 0x55 preamble +
 * checksum are also deliberately resynchronizing, so any stray byte that
 * still gets through is dropped as a bad frame rather than misread. Off
 * by default (RFCAT_ENABLE); toggle at runtime with the RFCAT
 * ON|OFF|STATUS BLE/menu command, same pattern as BLE/light-sleep.
 */

#ifndef RFCAT_ENABLE
#define RFCAT_ENABLE 1
#endif

/* Registers the predicate main.c uses to decide "something else already
 * owns the CC1101" (logger, hunt, FA sweep, raw capture, ...). The bridge
 * replies with an error status instead of touching the radio while it
 * returns true. NULL (default) means "never busy". */
void pager_rfcat_set_busy_check(bool (*radio_busy_fn)(void));

/* Starts/stops the bridge: switches stdin non-blocking and turns the log
 * level down (see RFCAT_LOG_LEVEL). Always succeeds. */
bool pager_rfcat_start(void);
void pager_rfcat_stop(void);
bool pager_rfcat_active(void);

/* Call every main-loop iteration while active: drains whatever is
 * waiting on stdin, assembles frames, dispatches any complete one.
 * Non-blocking except for the brief, bounded time an RFXMIT/RFRECV/
 * STROBE spends talking to the CC1101 (same as every other "manual" RF
 * command this firmware already has). */
void pager_rfcat_service(void);
