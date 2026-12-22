# Protocol coverage: what's supported, Flipper parity, and what's possible

Short answer: **no, it doesn't support every known protocol, and no
CC1101 device can.** It already covers the common 433 MHz fixed-code
remotes, POCSAG pagers and a few weather sensors. A large set of further
protocols is *possible* on this hardware (listed below by effort). A few
are physically impossible on a CC1101 (LoRa, PSK, broadcast FM, anything
outside 300–348 / 387–464 / 779–928 MHz).

The Flipper lists here come from the Flipper community firmware trees:

- official firmware `lib/subghz/protocols/`
- Unleashed / Momentum `protocol_items.c`
- the Weather Station, POCSAG Pager, TPMS and restaurant-pager apps

They were written partly from memory plus a quick search, so check them
against those repos before relying on a specific entry.

## 1. Supported now

| Family | Protocols | Where |
|---|---|---|
| Pagers | **POCSAG** 512/1200/2400 RX, 1200 TX | `main.c`, `pager_tx.c` |
| Fixed-code OOK (PWM) | Princeton/PT2262/EV1527, HT6P20B, SMC5326, CAME 12/24/Twin, NICE FLO 12/24, NICE bi-phase, HT12E, Kangtai, Airforce, Doitrand, Gibidi, Clemsa, Bett, Linear, Infra, Sommer, rc-switch 3/5, + 22 generic FIXED-x timings | `pager_rfcode.c` |
| Weather sensors (OOK) | Nexus/Rubicson, Fine Offset WH2, Oregon v1, Oregon v2.1 | `pager_sensor.c` |
| Rolling codes | *detect only* ("ROLLING CODE?") | `pager_rfcode.c` |
| Raw | Flipper `.sub` RAW import/export, `.ook`, record/replay, hunter | `main.c`, app |
| Packet | CC1101 FIFO packet TX/RX (sync word, CRC), rfcat bridge | `pager_radio.c`, `pager_rfcat.c` |
| Audio | NFM tone/music/voice TX, clipped-audio RX | `pager_audio.c` (`docs/AUDIO.md`) |

## 2. Flipper community protocol list vs. this firmware

### Core Sub-GHz registry (OFW + Unleashed/Momentum)

| Protocol | Type | Here? | Effort to add |
|---|---|---|---|
| Princeton, Holtek, Holtek HT12X, SMC5326, Gate TX, Linear, Linear Delta3, Dooya, Bett, Clemsa, Doitrand, Ansonic, Marantec, Marantec24, Honeywell WDB, Intertechno V3, Hay21, Feron, Legrand, Roger, GangQi, Hollarm, Elplast, Revers RB2, Treadmill37 | fixed OOK | partly (first ~10) | **small**: a timing row in `pager_rfcode.c` each, Manchester ones via `pager_manchester.c` |
| CAME, CAME Twee, NICE FLO | fixed OOK | yes / Twee no | small |
| CAME Atomo, NICE FloR-S, FAAC SLH, KeeLoq (many brands), Star Line, Scher-Khan, Kinggates Stylo4k, Alutech AT-4N, Hörmann HSM, Somfy Telis/Keytis, Security+ 1.0/2.0, Phoenix V2 | rolling | detect only | **decode the *fixed* serial/button part: medium.** Emulating, re-signing or decrypting rolling codes is deliberately not in scope. |
| Chamberlain Code, Megacode, Mastercode, Power Smart, Magellan, Dickert MAHS, Nero Sketch/Radio | fixed | no | small–medium |
| X10 | fixed OOK | no | small |
| KeyFinder / misc toys | fixed | no | small |
| BinRAW (auto-binarised RAW) | raw | no | medium (pulse clustering on the phone) |
| RAW | raw | **yes** | — |

### Flipper apps (FAPs)

| App | Protocols | Here? | Effort |
|---|---|---|---|
| **Weather Station** | Acurite 592TXR/606TX/609TXC, Ambient Weather (F007TH), Auriol AHFL/HG0601A, Emos E601x, GT-WT02/WT03, Infactory, Kedsum-TH, LaCrosse TX/TX141THBv2, Nexus-TH, Oregon v1/v2/v3, ThermoPro TX-4/TX-2C, TX-8300, Wendox W6726, Bresser 3CH, Wittime WT2022A | 4 of ~25 | **small each**: OOK PWM/Manchester decoders in `pager_sensor.c`; rtl_433's `src/devices/*.c` is the reference for bit layouts |
| **POCSAG Pager** | POCSAG 512/1200/2400 | **yes** | — |
| **Restaurant pagers** (community "pager sender" apps) | Retekess T119/TD157/TD165/TD174 and clones (433.92 OOK); many other venue pagers are plain POCSAG at 433/446/467 MHz | POCSAG yes; Retekess no | small (OOK encoders). 467.750 MHz (US LRS) is just outside the CC1101's 464 MHz edge and works only on some chips. |
| **TPMS** | Schrader, Toyota/PMV-107J, Ford, Renault, Citroën, Abarth… (315/433 FSK/OOK Manchester) | no | **medium**: needs 2-FSK packet RX with sync word (already in `pager_radio.c`) + Manchester |
| Sub-GHz Remote / Playlist | `.sub` playback lists | scripts cover this | — |
| Spectrum analyzer / Frequency analyzer | RSSI sweep | **yes** (`RFSCAN`, `RFFAN`) | — |
| ProtoView | generic OOK/FSK visualiser + some decoders | partly (waveform view, decode) | — |
| SubGHz Bruteforcer | fixed-code keyspaces | **yes** (`RFBRUTE`) | — |
| Car key apps (KIA/Honda/etc. display) | rolling | no | not planned |

## 3. Beyond Flipper: what the CC1101 can and can't do

### FSK / data protocols that fit the CC1101

| Protocol | Air interface | Feasible? | Notes |
|---|---|---|---|
| **FLEX** pager | 2/4-FSK 1600/3200/6400, 929–931 MHz (US) | 1600 2-FSK yes; 4-FSK partial | same async path as POCSAG; EU has few FLEX nets |
| **Wireless M-Bus** (meters) | 868.95 2-FSK, T1 100 kchip 3-of-6, C1, S1 Manchester | **yes** | the CC1101 is a classic WM-Bus chip (TI app notes) |
| **Z-Wave** R1/R2/R3 | 868.42/908.42, 9.6k Manchester FSK, 40k NRZ, 100k GFSK | sniff yes | public research sniffed Z-Wave with a CC1101 |
| **KNX-RF**, EnOcean 868 (ASK), Somfy RTS (OOK) | 868 | yes (RX) | |
| **LaCrosse IT+ / TX29**, Bresser 5/6/7-in-1 | 868 FSK 17.24k / 8.2k | **yes** | packet mode, sync 0x2DD4 |
| **APRS / AX.25 1200 AFSK** (70 cm, e.g. 432.500) | AFSK tones inside NFM | **TX yes** via music mode; RX yes-ish via clipped-audio RX (AFSK survives hard limiting) | the phone does the HDLC/AFSK modem; ham licence required |
| **AX.25 9600 G3RUH** | direct 2-FSK 9600 | yes (packet/async) | scrambler in software |
| **PMR446 / NFM voice** | analog FM | TX yes (music/walkie), RX clipped | PMR446 forbids home-made or removable-antenna gear: use 70 cm ham or SRD |

### Digital voice (DMR, M17, …)

| | DMR | M17 | dPMR / NXDN | P25 Ph1 | D-STAR |
|---|---|---|---|---|---|
| Modulation | 4-FSK 4800 sym/s ±1944/648 Hz, RRC | 4-FSK 4800 sym/s ±2400/800 Hz, RRC | 4-FSK 2400/4800 | C4FM 4800 | GMSK 4800 |
| Framing | TDMA 2-slot, 48-bit sync | 16-bit sync (LSF 0x55F7, stream 0xFF5D) | | 48-bit sync | |
| Voice codec | AMBE+2 (proprietary, patented) | **Codec 2 3200 (open)** | AMBE+2 | IMBE | AMBE |
| CC1101 modem | 4-FSK only in FIFO/packet mode, no RRC filter, 32-bit sync max | same, but the 16-bit sync fits natively | same | same | GFSK ≈ GMSK (BT 0.5) |
| Verdict | headers/IDs maybe; voice **no** (codec + TDMA timing) | **most realistic digital-voice target** | maybe | maybe | maybe (slow-data) |

**Why voice codecs don't run on the pager.** The ESP32-H2 is a 96 MHz
RV32 with no FPU and about 320 KB RAM. Codec 2 at 3200 bps needs a hard
real-time FFT/LSP pipeline that already strains a 240 MHz ESP32 with an
FPU. AMBE/IMBE are proprietary as well. **The workable architecture is
phone = codec + FEC, pager = modem:**

- The pager does 4-FSK symbols over the air and moves the 9.6 kbit/s raw
  bitstream over BLE, which has plenty of headroom (see
  `docs/RF_STREAMING_SPEC.md`).
- The phone runs Codec 2 (open source, via JNI) and M17's
  Golay/convolutional coding.
- M17 is the only digital mode where every layer is open.

Missing RRC shaping hurts both TX spectrum and RX eye opening. M17's FEC
should absorb some of that on strong local links. For anything serious,
use a radio with an IQ or discriminator path (SX1276 FSK, Si4463, AT86RF215,
or a cheap NFM radio module like the SA818 with audio in/out). See
`docs/HARDWARE_RESEARCH.md`.

### Impossible on a CC1101

- **LoRa** (chirp spread spectrum): needs an SX127x/SX126x/LLCC68.
- **Sigfox, other PSK modes:** the CC1101 has no PSK modulator.
- **Broadcast FM (88–108), airband (118–137), 2 m ham (144–148), NOAA
  APT:** outside the tuning range.
- **Zigbee / Thread / BLE:** 2.4 GHz, but the **ESP32-H2's own radio**
  does 802.15.4 and BLE, so an 802.15.4 sniffer is a firmware-only
  addition.
- **True analog FM demod** (audio RX in good quality): no discriminator
  output.

## 4. Suggested order to close the gap

1. Weather Station sensor set (~20 OOK decoders, using rtl_433 as reference).
2. Remaining Flipper fixed-code OOK protocols (timing rows) + Retekess
   restaurant pagers.
3. FSK packet decoders on the existing packet engine: LaCrosse IT+,
   Bresser, TPMS, Wireless M-Bus T1.
4. Generic phone-side decoding over the pulse/bitstream stream from
   `docs/RF_STREAMING_SPEC.md`. This makes new protocols an app update
   instead of a firmware flash, which is what scales to "all protocols".
5. M17 over a 4-FSK bitstream with Codec 2 on the phone.
