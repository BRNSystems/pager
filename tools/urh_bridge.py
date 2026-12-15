#!/usr/bin/env python3
"""
Universal Radio Hacker (URH, https://github.com/jopohl/urh) bridge for
this project's BLE command link.

There are two separate, independent ways to get a capture from this
device into URH -- read both before picking one:

1. No code needed, at all: this firmware already saves raw captures as
   Flipper Zero-style ".sub" text files (RFSAVE) and can hand one to a
   phone (RFGET). URH's Signal.__load_sub_file() reads that exact
   "RAW_Data: <signed widths>" format natively (positive width N = N
   samples at full scale, negative = N samples at zero), and marks it
   `already_demodulated`. So: RFCAP, then RFSAVE <name>, pull the .sub
   file off the device with either companion app's file browser ("Get"
   button) or `RFGET <name>` by hand, and open it directly in URH --
   File -> Open, no conversion, no bridge, no dependency on this script.
   Prefer this for anything that isn't "I want it live, right now."

2. This script: a *live* bridge using URH's "Network SDR" receive
   backend (URH's own protocol, not rtl_tcp). In that mode URH is a TCP
   server (default 127.0.0.1:4444) that accepts one connection, reads
   raw little-endian float32 [I, Q] pairs until the peer disconnects,
   and only processes the batch once the connection closes -- so "live"
   here means "one capture, pushed over as soon as it's done", not a
   continuous stream. Confirmed against URH's master-branch source
   (src/urh/plugins/NetworkSDRInterface/NetworkSDRInterfacePlugin.py):
   no header, no handshake, no control messages on that socket --
   just raw sample bytes.

   This script triggers one RFCAP over BLE, turns the returned pulse
   widths into a synthetic IQ recording (I = 1.0 during an "on" pulse,
   0.0 during "off", Q always 0 -- there's no real IQ data to send,
   since the CC1101's GDO0 output here is already OOK-demodulated, not
   raw samples) at a chosen sample rate, and either writes it to a
   `.complex` file (float32 interleaved I/Q, URH's default raw-file
   format for any extension it doesn't special-case) and/or pushes it
   straight to URH's listening Network SDR Interface.

Setup:
    pip install bleak

The device must already be *paired/bonded* at the OS level (BLE_REQUIRE_
PAIRING is on by default -- see the README's "BLE Phone Control"
section): pair it once via your desktop's Bluetooth settings or
`bluetoothctl` (enter the 6-digit PIN the OLED shows) before running
this script. This script only sends/receives the plain-text command
protocol described in docs/BLE_PROTOCOL.md; it does not handle pairing.

Usage:
    # Capture 1s at 433.92 MHz, write a URH-importable file.
    python3 urh_bridge.py --address AA:BB:CC:DD:EE:FF --ms 1000 \\
        --freq 433.92 --out capture.complex

    # Same capture, pushed live into an already-running URH session
    # that has started its Network SDR Interface in receive mode.
    python3 urh_bridge.py --address AA:BB:CC:DD:EE:FF --ms 1000 \\
        --freq 433.92 --urh-host 127.0.0.1 --urh-port 4444

Find --address with any BLE scanner (`bluetoothctl scan on`, nRF
Connect, etc.) -- the device advertises as configured by
`BLE_DEVICE_NAME` in pager_config.h.
"""

import argparse
import asyncio
import socket
import sys

try:
    from bleak import BleakClient, BleakScanner
except ImportError as exc:  # pragma: no cover
    raise ImportError("bleak is required: pip install bleak") from exc

# Nordic UART Service UUIDs -- same ones the web and Android companion
# apps use (see docs/COMPANION_APPS.md / docs/BLE_PROTOCOL.md).
SERVICE_UUID = "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
RX_UUID = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"  # write: phone -> device
TX_UUID = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"  # notify: device -> phone

# How long to wait after the last notification line before deciding a
# command's reply is finished. There's no explicit "done" sentinel for
# RFCAP's reply, so (like both companion apps effectively do by reacting
# to specific known lines rather than a universal terminator) this script
# uses a short quiet period instead.
REPLY_QUIET_S = 0.35


class DeviceLink:
    def __init__(self, client):
        self._client = client
        self._buf = b""
        self._lines = asyncio.Queue()

    def _on_notify(self, _handle, data: bytearray):
        self._buf += bytes(data)
        while b"\n" in self._buf:
            line, self._buf = self._buf.split(b"\n", 1)
            self._lines.put_nowait(line.decode("ascii", "replace").rstrip("\r"))

    async def start(self):
        await self._client.start_notify(TX_UUID, self._on_notify)

    async def send(self, cmd: str):
        await self._client.write_gatt_char(RX_UUID, cmd.encode("ascii") + b"\n", response=True)

    async def read_reply(self):
        """Collect lines until REPLY_QUIET_S passes with none arriving."""
        lines = []
        while True:
            try:
                lines.append(await asyncio.wait_for(self._lines.get(), REPLY_QUIET_S))
            except asyncio.TimeoutError:
                return lines


async def capture(address, ms, freq_mhz):
    async with BleakClient(address) as client:
        link = DeviceLink(client)
        await link.start()
        cmd = f"RFCAP {ms}" + (f" {freq_mhz}" if freq_mhz else "")
        await link.send(cmd)
        lines = await link.read_reply()

    widths = []
    freq_hz = 0
    for line in lines:
        if line.startswith("RFCAP "):
            parts = line.split()
            if len(parts) >= 3:
                freq_hz = int(parts[2])
        elif line.startswith("RFD "):
            widths.extend(int(w) for w in line[4:].split(",") if w.strip())
        elif line.startswith("ERR"):
            raise RuntimeError(f"device error: {line}")

    if not widths:
        raise RuntimeError(f"no pulses captured; device said: {lines}")
    return widths, freq_hz


def widths_to_iq(widths, sample_rate_hz):
    """Alternating on/off pulse widths (µs, starting "on") -> a synthetic
    float32 [I, Q] array. I is 1.0 during an "on" pulse, 0.0 during "off";
    Q is always 0 -- there is no phase/IQ information to reconstruct,
    this is a stand-in envelope so URH's amplitude-based tooling (pulse
    length analysis, protocol framing) has something to work with, the
    same way it already treats an imported .sub/.wav capture as
    `already_demodulated`. """
    import numpy as np

    total_samples = sum(max(1, round(w * sample_rate_hz / 1_000_000)) for w in widths)
    iq = np.zeros((total_samples, 2), dtype=np.float32)
    pos = 0
    for i, w in enumerate(widths):
        n = max(1, round(w * sample_rate_hz / 1_000_000))
        if i % 2 == 0:
            iq[pos:pos + n, 0] = 1.0
        pos += n
    return iq


def push_to_urh(iq, host, port):
    """URH's Network SDR Interface, in receive mode, is the TCP *server*
    for this direction. It only processes a batch once the connection
    closes, so: connect, send everything, shut down cleanly."""
    with socket.create_connection((host, port)) as sock:
        sock.sendall(iq.tobytes())
        sock.shutdown(socket.SHUT_WR)


def write_complex_file(iq, path):
    iq.tofile(path)


async def find_address(name_hint, timeout=5.0):
    print(f"Scanning {timeout:.0f}s for a device matching {name_hint!r}...", file=sys.stderr)
    devices = await BleakScanner.discover(timeout=timeout)
    for d in devices:
        if d.name and name_hint.lower() in d.name.lower():
            return d.address
    raise RuntimeError(f"no advertising device matched {name_hint!r}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--address", help="BLE address (skip --scan-name if given)")
    ap.add_argument("--scan-name", default="pager", help="substring to scan for if --address is omitted")
    ap.add_argument("--ms", type=int, default=1000, help="capture duration in ms (default 1000)")
    ap.add_argument("--freq", default="", help="MHz, e.g. 433.92 (default: device's current frequency)")
    ap.add_argument("--sample-rate", type=float, default=1_000_000, help="synthetic IQ sample rate, Hz (default 1e6)")
    ap.add_argument("--out", help="write synthetic IQ to this .complex file for URH File->Open")
    ap.add_argument("--urh-host", help="push live to URH's Network SDR Interface at this host")
    ap.add_argument("--urh-port", type=int, default=4444, help="URH Network SDR Interface port (default 4444)")
    args = ap.parse_args()

    if not args.out and not args.urh_host:
        ap.error("give --out, --urh-host, or both -- otherwise there's nothing to do with the capture")

    async def run():
        address = args.address or await find_address(args.scan_name)
        print(f"Connecting to {address}...", file=sys.stderr)
        widths, freq_hz = await capture(address, args.ms, args.freq)
        print(f"Captured {len(widths)} pulses"
              + (f" at {freq_hz} Hz" if freq_hz else ""), file=sys.stderr)
        iq = widths_to_iq(widths, args.sample_rate)
        if args.out:
            write_complex_file(iq, args.out)
            print(f"Wrote {args.out} ({len(iq)} samples @ {args.sample_rate:.0f} Hz) -- "
                  f"open it in URH directly.", file=sys.stderr)
        if args.urh_host:
            push_to_urh(iq, args.urh_host, args.urh_port)
            print(f"Pushed to URH Network SDR Interface at {args.urh_host}:{args.urh_port}", file=sys.stderr)

    asyncio.run(run())


if __name__ == "__main__":
    main()
