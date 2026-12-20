# Device BOM & schematic (module-based builds)

Two complete, buildable devices assembled almost entirely from **finished,
pre-certified modules** so you do **no RF layout and no radiated-emissions
certification of your own** (the reasoning is in
`docs/HARDWARE_RESEARCH.md` §2.5 and §3.1):

- **Device A — "build it today".** ESP32-H2-MINI-1 + CC1101 module. Runs
  the current firmware **unchanged** (this is just today's board as
  modules), and its wiring is exactly the README GPIO map.
- **Device B — "battery migration".** Raytac MDBT42Q (nRF52832) + the same
  CC1101 module + peripherals. Lower sleep/BLE power; **requires a firmware
  port** (see `docs/HARDWARE_RESEARCH.md` §8).

Everything is single-cell Li-ion with USB-C charging. Prices are **1-off
snapshots** from LCSC/retail pulled while writing — re-verify live (§10 of
the research doc) and expect volume to roughly halve module cost.

> All three radios (MCU 2.4 GHz, CC1101/CMT2300A sub-GHz) sit on their own
> certified modules with onboard antennas — the only RF that touches your
> PCB is 50 Ω-agnostic digital SPI + GPIO. That is the whole point of this
> BOM.

**Assembly target: one SMD PCB, single reflow.** Every active part below is
a surface-mount, reflow-friendly package — the MCU and radio are
**castellated / stamp-hole SMD modules** (not pin-header breakouts), and
all passives/connectors are SMD. The **only** off-board part is the
display: OLED/LCD glass comes on its own FPC/COG module, so it attaches via
an **FPC connector or a board-to-board header**, not the reflow pass. See
*SMD / single-reflow assembly notes* at the bottom. This is why the radio
rows use the SMD module SKUs (`E07-400M10S` / `E49-400M20S`), not the
through-hole `E07-M1101D-TH`.

---

## Device A — ESP32-H2-MINI-1 + CC1101 (runs current firmware)

### BOM

| Ref | Part | Function | LCSC | Qty | ~1-off | Notes |
| --- | --- | --- | --- | --- | --- | --- |
| U1 | **ESP32-H2-MINI-1-N4** | MCU module (BLE5 + 802.15.4, antenna on board) | C18203134 | 1 | ~$3.5 | certified; castellated; the chip we run today |
| U2 | **Ebyte E07-400M10S** | CC1101 sub-GHz **SMD stamp** module (+10 dBm, 410–450 MHz, antenna on board) | C2965513 | 1 | ~$3 | stamp-hole SMD = reflows with the board; GDO0 async = drop-in. (TH `E07-M1101D-TH` C108549 only if you prototype on headers.) |
| U3 | **SH1106 1.3" SPI OLED** (`HS13L01W4S01`) | 128×64 display *(off-board, via FPC/B2B)* | C5139764 | 1 | ~$3 | or SSD1306 module (`C2890596`) for zero driver change |
| J3 | **FPC / B2B connector** for U3 | display interconnect | — | 1 | ~$0.3 | the display module is not reflowed with the main board |
| U4 | **MCP73831-2** (SOT-23-5) | Li-ion linear charger (~500 mA) | — | 1 | ~$0.5 | 1 resistor sets Ichg; use TP4056 if you want 1 A |
| U5 | **DW01A + FS8205A** | cell protection (OV/UV/OC/short) | — | 1 ea | ~$0.3 | **mandatory** for a cell that leaves the bench |
| U6 | **Low-Iq 3.3 V LDO** (e.g. XC6206 / sub-µA TPS7A02 for best sleep) | 3.3 V rail | — | 1 | ~$0.3 | its quiescent current dominates board sleep, not the MCU |
| J1 | **SMD USB-C receptacle (16P)** + 2× 5.1 kΩ CC | charge/data in | — | 1 | ~$0.3 | mid-mount/SMD; CC pull-downs so it sinks 5 V |
| BT1 | **Li-ion/LiPo 1-cell** (e.g. 503035 ~500 mAh) | battery | — | 1 | ~$2–3 | off-board; JST/solder tab, not reflowed |
| SW1–SW4 | **SMD tact switches** | Up / Down / Select / BOOT | — | 4 | ~$0.4 | active-low, internal pull-ups |
| LS1 | **SMD magnetic/piezo buzzer** | alert tone | — | 1 | ~$0.3 | LEDC PWM on GPIO22 |
| D1 | WS2812B (SMD 2020/2427) *(optional)* | status NeoPixel | — | 1 | ~$0.1 | GPIO8 |
| D2 | SMD LED (0603) + R | plain status LED | — | 1 | ~$0.1 | GPIO13 |
| — | SMD passives (0402/0603 R/C), battery-divider 2× R, decoupling | — | — | — | ~$0.5 | incl. GPIO2 sense divider |

**Indicative 1-off total: ~$14–17** (≈$9–11 at small volume). No RF
passives, no antenna, no inductor-matching — all on U1/U2. Everything
except BT1 and the U3 display reflows in one pass.

### Connection table (matches the firmware's README pin map)

| ESP32-H2 (U1) | Net | Goes to |
| --- | --- | --- |
| GPIO4 | **SCLK** (shared SPI) | U2 SCK **and** U3 D0/SCLK |
| GPIO5 | **MOSI** (shared SPI) | U2 MOSI **and** U3 D1/MOSI |
| GPIO0 | MISO | U2 MISO |
| GPIO1 | RADIO_CSN | U2 CSN |
| GPIO3 | RADIO_GDO0 | U2 GDO0 (async data) |
| GPIO10 | OLED_CS | U3 CS |
| GPIO11 | OLED_DC | U3 DC |
| GPIO12 | OLED_RES | U3 RES |
| GPIO6 / 7 / 14 / 9 | BTN_UP / DN / SEL / BOOT | SW1 / SW2 / SW3 / SW4 → GND |
| GPIO8 | NEOPIX | D1 DIN |
| GPIO13 | STATUS_LED | D2 (via R) |
| GPIO22 | BUZZER | LS1 |
| GPIO2 | VBAT_SENSE | BT1 via 2× R divider |
| 3V3 / GND | power | U2 VCC, U3 VCC, all GND |

U2's GDO2 pin is left **NC** (firmware uses GDO0 only). U3's unused
touch/CS pins per that module's silkscreen tie as its datasheet shows.

---

## Device B — Raytac MDBT42Q (nRF52832) + CC1101 (battery migration)

Same peripherals and power as Device A; swap the MCU module and add a
programming header. The nRF ships **blank**, so you flash it once over SWD
(J-Link / CMSIS-DAP) with the ported firmware.

### BOM delta vs Device A

| Ref | Part | Function | LCSC | Qty | ~1-off | Notes |
| --- | --- | --- | --- | --- | --- | --- |
| U1 | **Raytac MDBT42Q-512KV2** | nRF52832 module (BLE5, antenna+match+32 MHz+DC-DC on board) | C2828282 | 1 | ~$6–10 | FCC/CE/TELEC; **castellated, hand-solderable** |
| J2 | 2×5 1.27 mm SWD header (or 4-pad) | flash/debug | — | 1 | ~$0.2 | SWDIO/SWDCLK/VCC/GND(/RESET) |
| — | USB-C now **charge-only** | — | — | — | — | nRF52832 has no USB; drop D+/D− |

Everything else (U2 CC1101, U3 OLED, U4–U6 power, buttons, buzzer, LEDs)
is **identical** to Device A.

### Connection table (functional — exact P0.xx chosen at firmware-port time)

| MDBT42Q pin (U1) | Net | Goes to |
| --- | --- | --- |
| any P0 (e.g. P0.14) | SCLK | U2 SCK + U3 D0 |
| any P0 (e.g. P0.13) | MOSI | U2 MOSI + U3 D1 |
| any P0 | MISO | U2 MISO |
| any P0 | RADIO_CSN | U2 CSN |
| **GPIOTE-capable P0** | RADIO_GDO0 | U2 GDO0 (async-capture edge IRQ) |
| 3× P0 | OLED_CS / DC / RES | U3 |
| 4× P0 | buttons → GND | SW1–SW4 |
| P0 | BUZZER (PWM) | LS1 |
| AIN (P0.02–0.05) | VBAT_SENSE | divider |
| SWDIO / SWDCLK | debug | J2 |
| VDD / GND | power | 3V3 rail / GND |

> **Port note:** the capture engine reads the CC1101 demodulator async on
> GDO0 — on nRF that becomes a GPIOTE edge-timestamp path instead of the
> ESP32 RMT/GPIO approach. Keep GDO0 on a pin that supports GPIOTE. This is
> the main non-mechanical porting item beyond the BLE stack swap
> (NimBLE → SoftDevice/Zephyr).

---

## Optional radio swap (either device): CMT2300A

Drop-in **mechanically** (SPI + GPIO), a cheaper and stronger-TX radio, but
**not firmware-compatible** — gated on the async-raw verification and a
`pager_cc1101.c` rewrite (research doc §3, §3.5, §8).

| Ref | Part | LCSC | ~1-off | Trade |
| --- | --- | --- | --- | --- |
| U2′ | **Ebyte E49-400M20S** (CMT2300A, SMD stamp) | C2764961 | ~$1.8 | natively SMD stamp (ideal for this reflow board); −$1 and **+10 dB TX** vs CC1101, **but** unverified raw-OOK transparency + full driver port |

---

## Schematic — block / net view

ASCII (both devices; U1 is the only part that differs):

```
                 USB-C (J1)  5V,CC                  1-cell Li (BT1)
                     │                                   │
                 ┌───▼────── MCP73831 (U4) ──► cell ──► DW01A+FS8205 (U5)
                 │                                         │  VBAT
                 │                         ┌───────────────┴────────┐
                 │                         │  LDO 3V3 (U6)           │
                 │                         └──────┬──────────────────┘
                 │                          3V3   │          VBAT_SENSE
                 │                                │          (÷) → GPIO2/AIN
   ┌─────────────┴──────────────┐                 │
   │        MCU MODULE (U1)      │◄── 3V3 ─────────┤
   │  ESP32-H2-MINI-1  (Dev A)   │                 │
   │  or Raytac MDBT42Q (Dev B)  │                 │
   │                             │                 │
   │  SCLK ●───────────┬─────────┼──────► U2 SCK    │ (shared SPI bus)
   │  MOSI ●──────────┬┼─────────┼──────► U2 MOSI   │
   │  MISO ●◄─────────┼┼─────────┼─────── U2 MISO   │
   │  CSN  ●──────────┼┼─────────┼──────► U2 CSN     │
   │  GDO0 ●◄─────────┼┼─────────┼─────── U2 GDO0  ← async capture
   │                  ││         │      ┌─────────────────────────┐
   │  OLED_CS ●───────┼┼─────────┼─────►│  CC1101 RADIO MODULE U2 │
   │  OLED_DC ●───────┼┼─────────┼─────►│  Ebyte E07-400M10S SMD  │
   │  OLED_RES●───────┼┼─────────┼─────►│  (antenna on board)     │
   │     SCLK─────────┘│         │      └─────────────────────────┘
   │     MOSI──────────┘         │
   │                             │      ┌─────────────────────────┐
   │  (CS/DC/RES + shared SPI) ──┼─────►│  OLED MODULE U3 (SH1106) │
   │                             │      └─────────────────────────┘
   │  BTN_UP/DN/SEL/BOOT ●───────┼───► SW1..SW4 → GND (active-low)
   │  BUZZER ●───────────────────┼───► LS1 (piezo)
   │  NEOPIX ●───────────────────┼───► D1 (WS2812B)
   │  STATUS ●───────────────────┼───► D2 (LED+R)
   │  [Dev B only] SWDIO/SWDCLK ─┼───► J2 (flash/debug)
   └─────────────────────────────┘
```

Same thing as a GitHub-rendered net graph:

```mermaid
graph LR
  USB["USB-C J1 (5V)"] --> CHG["MCP73831 U4"]
  CHG --> CELL["Li cell BT1"]
  CELL --> PROT["DW01A + FS8205 U5"]
  PROT --> LDO["3V3 LDO U6"]
  PROT -. "÷ divider" .-> VS["VBAT_SENSE → GPIO2/AIN"]
  LDO -->|3V3| MCU["MCU module U1<br/>ESP32-H2-MINI-1 (A)<br/>or Raytac MDBT42Q (B)"]
  LDO -->|3V3| RADIO
  LDO -->|3V3| OLED

  MCU <-->|"SPI: SCLK/MOSI/MISO"| RADIO["CC1101 module U2<br/>Ebyte E07-400M10S (SMD)"]
  MCU -->|CSN| RADIO
  MCU <-->|"GDO0 async"| RADIO
  MCU <-->|"shared SPI + CS/DC/RES"| OLED["OLED U3<br/>SH1106 1.3in"]
  MCU --> BTN["SW1-4 Up/Dn/Sel/BOOT → GND"]
  MCU --> BUZ["Piezo LS1"]
  MCU --> NEO["WS2812B D1"]
  MCU --> LED["Status LED D2"]
  MCU -. "Dev B only" .-> SWD["SWD header J2"]
```

### Build sequencing (de-risk one unknown at a time)

1. **Device A first.** It is today's firmware on modules — if the radio or
   display misbehaves, it's wiring, not code.
2. Only then **either** port to Device B (MCU change, CC1101 constant)
   **or** try the CMT2300A swap (radio change, MCU constant) — never both
   at once (research doc §4.2).

---

## SMD / single-reflow assembly notes

Targeting one reflowed PCB (JLCPCB-style assembly or your own stencil +
hot-plate), the practicality points:

- **Reflows in one pass:** U1 (ESP32-H2-MINI-1 or MDBT42Q — both
  **castellated**, so hand-reworkable too), U2 (E07-400M10S / E49-400M20S
  **stamp-hole SMD**), U4–U6, J1 (SMD USB-C), SW1–4, LS1, D1/D2, all
  passives. Keep each module's **antenna end over a board edge with a
  keep-out** (no copper/ground under the antenna) — the module is
  pre-matched, but a ground plane under its antenna detunes it.
- **Not reflowed — attach after:** `BT1` (cell, via JST/solder tabs) and
  `U3` (display glass on its FPC/COG) through `J3`. Pick a display that
  offers an **FPC tail or castellated pads**; a bare 0.96″/1.3″ OLED on a
  4-wire FPC into a ZIF connector is the most practical. If you insist on
  zero connectors, choose a display module that is itself castellated and
  put it on the same reflow — but most cheap OLEDs aren't.
- **Hand-solder vs reflow for the MCU:** castellated **MDBT42Q /
  ESP32-H2-MINI-1** can be hand-soldered or reflowed. The **nRF52840
  MDBT50Q-1MV2 is under-pad** (no castellations) — fine for reflow with a
  stencil, but not hand-solderable; only choose it if you need USB/1 MB.
- **JLCPCB sourcing:** U1, U2 (and U2′) and the power ICs are LCSC/JLC
  parts, so a turnkey assembled board is realistic. Mark the stamp-hole
  modules and any **"Extended" parts** (e.g. the CMT2300A E49) — Extended
  parts add a small per-order feeder fee.
- **Programming:** Device A flashes over the ESP32-H2's **native
  USB-Serial/JTAG** (just the USB-C), no debugger. Device B needs a
  one-time **SWD** flash (J2) because the nRF ships blank.
- **RF still off your board:** the whole reason the SMD target stays
  practical is that no module requires you to lay out a matching network,
  tune an antenna, or run your own emissions cert — you place modules and
  route digital SPI/GPIO.
