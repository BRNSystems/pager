# RF data modes & streaming spec (CC1101 ⇄ phone)

Goal: expose **everything the CC1101 can do** over BLE, so new protocols,
decoders and UIs become phone-app work, not firmware flashes. The minimum
bar is what a Flipper Zero does with the same chip.

Status legend: ✅ implemented · 🟡 partly (text protocol today) · 📝 spec only.

## 1. What the CC1101 can do

| Capability | Range / options | Used here |
|---|---|---|
| Bands | 300–348, 387–464, 779–928 MHz | ✅ |
| Modulation | 2-FSK, GFSK, 4-FSK, MSK, ASK/OOK (with PA ramp shaping) | ✅ all selectable via `cc1101_configure_modem` |
| Data rate | 0.6–500 kBaud (ASK/OOK ≤ 250k, 4-FSK ≤ 300k) | ✅ |
| RX filter BW | 58–812 kHz | ✅ |
| Deviation | ~1.6–380 kHz | ✅ |
| **Async serial** | GDO0 = raw demod bit (RX) / modulator input (TX), no clock | ✅ POCSAG, OOK capture/replay, audio |
| **Sync serial** | data + clock on GDOx, radio does bit timing | 📝 |
| **FIFO packet** | 16/32-bit sync word (+ carrier-sense qualify), fixed/variable/infinite length, address filter, CRC-16, PN9 whitening, Manchester, FEC (rate ½ convolutional + interleave), preamble 2–24 bytes | ✅ `pager_radio.c` (`RFPKT`), rfcat |
| Status | RSSI (0.5 dB), LQI, FREQEST (offset), CRC_OK, carrier-sense, PQT | 🟡 RSSI only |
| Power saving | Wake-on-radio (WOR) with RC oscillator, sniff mode | 📝 (would let the pager sleep while listening) |
| PA | PATABLE 8-entry ramp, −30 … +10/+12 dBm | ✅ |

## 2. What Flipper does with it (the parity bar)

- **Presets:** `AM270`, `AM650` (OOK, 270/650 kHz BW), `FM238`, `FM476`
  (2-FSK, 2.38/47.6 kHz dev), plus **custom presets** stored as raw
  register pairs inside `.sub` (`Custom_preset_data`). Here: 6 named
  presets plus arbitrary registers via `RFPKT`/rfcat. 📝 Next step: accept
  `Custom_preset_data` from imported `.sub` files.
- **RAW record/playback:** async GDO0 edges with µs timing, saved as signed
  durations (`RAW_Data: 350 -1050 …`). ✅ (`RFCAP`/`RFSTREAM`/`.sub` export)
- **Decoders:** on-device, about 60 protocols plus apps (see
  `docs/PROTOCOLS.md`).
- **Frequency analyzer / hopping:** RSSI sweep. ✅ (`RFSCAN`, `RFFAN`)
- **BLE companion (Flipper mobile app):** protobuf RPC over a BLE serial
  service. It covers storage (list/read/write/delete files), app start,
  GUI screen streaming plus virtual buttons, and system info/time. It does
  **not** stream live RF to the phone. This project already goes further:
  live pulse streaming (`RFS …`), RSSI, hunter, and now an audio pipe. The
  one gap is **fast binary file transfer**, now covered by
  `AUDIO UPLOAD` (any file); `RFPUT`/`RFGET` stay text-based.

## 3. Today's streams

| Stream | Transport | Format | Status |
|---|---|---|---|
| Pulse stream `RFSTREAM` | NUS text notifications | `RFS w1,w2,…` µs, alternating high/low | ✅ ~2–5 k pulses/s ceiling (text) |
| Audio TX | audio-in char `…0004` | IMA-ADPCM frames (`docs/AUDIO.md`) | ✅ |
| Audio RX | audio-out char `…0005` | 1-bit 16 kHz packed | ✅ |
| File upload | audio-in during `AUDIO UPLOAD` | raw bytes, 4 KB window | ✅ |

## 4. Proposed: binary RF pipe v2 📝

Reuse the two binary characteristics (`…0004` in, `…0005` out). They are
generic by design. A one-byte **type** prefix is added only while a v2
session is open (`RF2 OPEN`). Without that the audio formats stay exactly
as documented, so v1 apps don't break.

### Framing

```
uint8   type
uint8   seq        (wraps; gaps = lost notifications)
uint16  len LE     payload bytes
...     payload
```

### Frame types (pager → phone)

| Type | Name | Payload |
|---|---|---|
| 0x01 | `PULSES` | varint stream of **signed** durations in µs (zig-zag: +high/−low), same semantics as Flipper `RAW_Data`. Typical 300–1500 µs pulse = 2 bytes |
| 0x02 | `BITS` | sync-serial or oversampled async bits: `uint32 rate_hz`, then packed bits MSB first. Covers FSK protocols the phone wants to slice itself (FLEX, M17 4-FSK as dibits, AX.25 9600) |
| 0x03 | `PACKET` | FIFO packet: `int8 rssi`, `uint8 lqi_crc` (bit7 = CRC OK), `int8 freqest`, `uint32 t_ms`, `data…` |
| 0x04 | `RSSI` | sweep/point: `uint32 f_hz`, `int8 dbm` repeated |
| 0x05 | `AUDIO_RX` | v1 RX bitstream |
| 0x7E | `STATUS` | `uint8 state`, `uint32 dropped`, `uint16 rx_credit` |

### Frame types (phone → pager)

| Type | Name | Payload |
|---|---|---|
| 0x81 | `PULSES_TX` | same varint durations, queued and played back with µs timing (no 200-value command-line limit) |
| 0x82 | `BITS_TX` | `uint32 rate_hz` + packed bits, sent async through GDO0 at that rate |
| 0x83 | `PACKET_TX` | FIFO payload (≤ 255 B), radio keeps current packet config |
| 0x85 | `AUDIO_TX` | v1 ADPCM frame |
| 0x90 | `CONFIG` | `n × (uint8 reg, uint8 val)` raw register writes, plus `0x3E` = 8-byte PATABLE. Equivalent of Flipper's `Custom_preset_data` |
| 0xFE | `CREDIT` | `uint16 bytes` the phone can accept (back-pressure for `PULSES`) |

### Control (text, on NUS)

```
RF2 OPEN                      → OK RF2 MTU=<n>
RF2 MODE PULSES [MHz]         async OOK/FSK edge timing
RF2 MODE BITS <rate> [MHz]    async oversampled, or SYNC (radio-clocked)
RF2 MODE PACKET               current RFPKT config
RF2 MODE RSSI <f0> <f1> <step>
RF2 PRESET <name>|CUSTOM      CUSTOM = use the last CONFIG frame
RF2 CLOSE
```

### Throughput budget

- ESP32-H2 + Android with 2M PHY + DLE (251-byte PDUs): about 60–90 KB/s
  of notifications in practice. With 1M PHY and an older phone, 15–25 KB/s.
- `PULSES` at 2 B/pulse: 10 k pulses/s ≈ 20 KB/s. Typical remotes peak at
  around 3 k/s, so this fits comfortably.
- `BITS` for M17/DMR: 4800 sym × 2 bit = 1.2 KB/s. AX.25 9600 = 1.2 KB/s.
  Trivial.
- `PACKET` (WM-Bus T1, 100 kchip): bursty, a few KB/s.
- Over budget: async oversampling of 100+ kBaud signals. Use `PACKET` (the
  radio does the slicing), or record to flash (`RFREC`) and pull the file.

### Implementation notes

- PULSES: the existing `pager_ook_stream_*` ring already produces widths.
  It only needs varint packing and to go out through
  `pager_ble_send_audio()` (rename it to `pager_ble_send_binary`).
- BITS: same gptimer + GDO0 sampling as `pager_audio.c`'s RX path, with a
  configurable rate.
- PACKET: poll `RXBYTES`/GDO2 (sync/EOP) in `pager_radio.c`, then emit.
- CONFIG: go through `pager_cc1101_write_reg`. Block writes to
  `IOCFG0`/`PKTCTRL0` while a mode is open, because they would break the
  GDO0 contract.
