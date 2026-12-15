#!/usr/bin/env python3
"""
rfcat-compatible serial shim for the pager project's CC1101 bridge.

rfcat (https://github.com/atlas0fd00m/rfcat) talks to a USB CC1101/CC1110/
CC1111 dongle over USB bulk transfers, running its own "app/cmd" mailbox
protocol against firmware inside the dongle's own MCU. This board has no
such dongle MCU -- the CC1101 here is just a SPI radio driven by the same
ESP32-H2 that does everything else -- so this is not a drop-in replacement
for rflib/rfcat's USB transport. It is a small, independent class with the
*same method names and call signatures* as the handful of rfcat primitives
most scripts actually use, so a script written against those calls needs
only its construction line changed:

    import rfcat
    d = rfcat.RfCat()                      # before
    d = PagerRfCat("/dev/ttyACM0")         # after -- same USB cable this
                                            # board already uses for
                                            # flashing/idf.py monitor

    d.setFreq(433920000)
    d.setMdmModulation(MOD_2FSK)
    d.RFxmit(b"\\x01\\x02\\x03")
    data, rssi = d.RFrecv(timeout=2)

Frame format (see main/pager_rfcat.h for the firmware side): each frame is
    0xAA 0x55 <cmd:1> <len:1> <payload:len bytes> <checksum:1>
checksum = XOR of cmd, len and every payload byte. The device replies with
the same framing, cmd echoed back.

Turn the bridge on first: send "RFCAT ON" over BLE or the menu (or send
it from this script with send_console_command(), which just writes the
text command followed by "\\n" -- works because the console accepts plain
text commands until RFCAT ON switches it into pure binary-frame mode).

No rolling-code support, same as the firmware: RFxmit/RFrecv move exactly
the bytes you hand them. Nothing here defeats a code a protocol encrypts
or rotates.
"""

import struct
import time

try:
    import serial  # pyserial
except ImportError as exc:  # pragma: no cover
    raise ImportError(
        "pyserial is required: pip install pyserial"
    ) from exc

# Modulation constants, matching the CC1101 MOD_FORMAT encoding (and, not
# by coincidence, rfcat's own rflib.chipcon_nic constants of the same
# names) -- pass these to setMdmModulation().
MOD_2FSK = 0
MOD_GFSK = 1
MOD_ASK_OOK = 3
MOD_4FSK = 4
MOD_MSK = 7

_CMD_PING = 0x01
_CMD_PEEK = 0x02
_CMD_POKE = 0x03
_CMD_STROBE = 0x04
_CMD_SET_FREQ = 0x05
_CMD_GET_FREQ = 0x06
_CMD_SET_MOD = 0x07
_CMD_SET_DRATE = 0x08
_CMD_SET_CHANBW = 0x09
_CMD_SET_SYNC = 0x0A
_CMD_SET_DEVIATN = 0x0B
_CMD_SET_POWER = 0x0C
_CMD_SET_PKTCFG = 0x0D
_CMD_RFXMIT = 0x0E
_CMD_RFRECV = 0x0F
_CMD_GET_RSSI = 0x10
_CMD_IDLE = 0x11

_OK = 0x00


class RfcatBridgeError(Exception):
    """A frame-level error reply, a checksum mismatch, or a timeout."""


class PagerRfCat:
    """Same call surface as the handful of rfcat primitives this project
    supports: peek/poke/strobe, setFreq/getFreq, setMdmModulation,
    setMdmDRate, setMdmChanBW, setMdmSyncWord, setMdmDeviatn, setPower,
    setPktCfg (new -- rfcat does the equivalent across several calls),
    RFxmit, RFrecv, getRSSI, ping.
    """

    def __init__(self, port, baud=115200, timeout=2.0):
        self._ser = serial.Serial(port, baud, timeout=timeout)
        # Let the USB-Serial/JTAG link settle after (re)opening the port.
        time.sleep(0.2)
        self._ser.reset_input_buffer()

    def close(self):
        self._ser.close()

    # ---- plain-text console commands, for everything outside the bridge
    # itself (RFCAT ON/OFF, FREQ, SEND, HIST, ...): the console accepts
    # text commands until RFCAT ON switches it to pure binary framing. ----
    def send_console_command(self, text):
        self._ser.write((text.strip() + "\n").encode("ascii"))

    def enable_bridge(self):
        self.send_console_command("RFCAT ON")
        time.sleep(0.1)
        self._ser.reset_input_buffer()

    def disable_bridge(self):
        self._write_frame(_CMD_PING, b"")  # harmless if already in text mode
        self.send_console_command("RFCAT OFF")

    # ------------------------------ framing ------------------------------
    def _write_frame(self, cmd, payload=b""):
        chk = cmd ^ len(payload)
        for b in payload:
            chk ^= b
        self._ser.write(bytes([0xAA, 0x55, cmd, len(payload)]) + payload + bytes([chk]))

    def _read_frame(self, expect_cmd):
        def _read_exact(n):
            buf = b""
            while len(buf) < n:
                chunk = self._ser.read(n - len(buf))
                if not chunk:
                    raise RfcatBridgeError("timeout waiting for reply")
                buf += chunk
            return buf

        while True:
            b = _read_exact(1)
            if b != b"\xAA":
                continue
            b = _read_exact(1)
            if b != b"\x55":
                continue
            cmd, length = _read_exact(2)
            payload = _read_exact(length) if length else b""
            chk = _read_exact(1)[0]
            want = cmd ^ length
            for byte in payload:
                want ^= byte
            if want != chk:
                continue  # bad frame, resync
            if cmd != expect_cmd:
                continue  # stale reply, keep looking
            return payload

    def _call(self, cmd, payload=b""):
        self._write_frame(cmd, payload)
        return self._read_frame(cmd)

    def _call_status(self, cmd, payload=b""):
        reply = self._call(cmd, payload)
        if not reply or reply[0] != _OK:
            raise RfcatBridgeError(f"cmd 0x{cmd:02X} failed, status={reply!r}")

    # ------------------------------ rfcat-shaped API ----------------------
    def ping(self):
        return self._call(_CMD_PING).decode("ascii", "replace")

    def peek(self, addr):
        return self._call(_CMD_PEEK, bytes([addr]))[0]

    def poke(self, addr, value):
        self._call_status(_CMD_POKE, bytes([addr, value]))

    def strobe(self, cmd_byte):
        self._call_status(_CMD_STROBE, bytes([cmd_byte]))

    def setFreq(self, freq_hz):
        reply = self._call(_CMD_SET_FREQ, struct.pack("<I", int(freq_hz)))
        return struct.unpack("<I", reply)[0]

    def getFreq(self):
        return struct.unpack("<I", self._call(_CMD_GET_FREQ))[0]

    def setMdmModulation(self, mod):
        self._call_status(_CMD_SET_MOD, bytes([mod]))

    def setMdmDRate(self, drate_hz):
        self._call_status(_CMD_SET_DRATE, struct.pack("<I", int(drate_hz)))

    def setMdmChanBW(self, chanbw_hz):
        self._call_status(_CMD_SET_CHANBW, struct.pack("<I", int(chanbw_hz)))

    def setMdmSyncWord(self, sync_word):
        self._call_status(_CMD_SET_SYNC, struct.pack("<H", int(sync_word)))

    def setMdmDeviatn(self, deviation_hz):
        self._call_status(_CMD_SET_DEVIATN, struct.pack("<I", int(deviation_hz)))

    def setPower(self, patable_byte):
        self._call_status(_CMD_SET_POWER, bytes([patable_byte]))

    def setPktCfg(self, fixed_length=False, use_crc=True, max_len=60):
        self._call_status(
            _CMD_SET_PKTCFG,
            bytes([1 if fixed_length else 0, 1 if use_crc else 0, max_len]),
        )

    def RFxmit(self, data):
        if len(data) > 61:
            raise ValueError("payload too long for one frame (max 61 bytes)")
        self._call_status(_CMD_RFXMIT, bytes(data))

    def RFrecv(self, timeout=1.0):
        reply = self._call(_CMD_RFRECV, struct.pack("<H", int(timeout * 1000)))
        if len(reply) == 1:
            raise RfcatBridgeError("no packet received")
        data, rssi_byte = reply[:-2], reply[-2]  # reply[-1] (LQI) unused here
        rssi = rssi_byte - 256 if rssi_byte >= 128 else rssi_byte
        return bytes(data), rssi

    def getRSSI(self):
        raw = self._call(_CMD_GET_RSSI)[0]
        return raw - 256 if raw >= 128 else raw

    def idle(self):
        self._call_status(_CMD_IDLE)


if __name__ == "__main__":
    import sys

    port = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyACM0"
    d = PagerRfCat(port)
    d.enable_bridge()
    print("ping:", d.ping())
    print("freq:", d.setFreq(433920000))
    print("rssi:", d.getRSSI())
    d.disable_bridge()
