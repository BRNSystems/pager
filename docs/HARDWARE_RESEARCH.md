# Hardware Migration & BOM Research

Research into moving this project off its current **ESP32-H2 + CC1101 + SSD1306**
stack, toward a smaller / lower-power / more available / more capable build.

> **Scope & caveats.** This is a design-decision document, not a sourced BOM.
> Every price and stock figure below is a *snapshot* pulled from LCSC / distributor
> listings during research (Dec 2026) and **must be re-checked live before ordering** —
> LCSC pages for the same part routinely disagree on stock within the same day. Chip
> specs are from vendor datasheets but were not all cross-verified page-by-page.
> Treat the matrix and recommendations as a starting point, confirm the detail.

---

## 0. The one fact that shapes everything

**None of the cheap BLE MCUs have a sub-GHz radio.** nRF52, nRF54L, WCH CH57x/CH58x/CH59x,
and Telink TLSR825x are all **2.4 GHz-only** parts. 433 MHz POCSAG / OOK / sub-GHz is the
entire point of this device, so a sub-GHz transceiver (CC1101, CMT2300A, Si4463, SX127x…)
stays on the board **in every option**. The ESP32-H2 is also 2.4 GHz-only and already pairs
with an external CC1101 — so this is not a regression, just a constant.

Consequence: "migrate the MCU" and "migrate the radio" are two *independent* axes. The
realistic design space is the **MCU × radio matrix** in §4. The only way to drop the
second chip entirely is a different product concept (e.g. a sub-GHz SiP, or giving up BLE),
covered in §4.4.

---

## 1. Current baseline (what we have today)

| Block | Part | Notes |
| --- | --- | --- |
| MCU | ESP32-H2 (SuperMini module) | RISC-V 96 MHz, BLE 5 + 802.15.4, Wi-Fi-less. USB-Serial/JTAG built in. |
| Sub-GHz radio | CC1101 | OOK/FSK, 26 MHz xtal, async GDO0 decode. +11 dBm max. |
| Display | SSD1306 128×64 SPI OLED | *The sourcing pain point.* |
| Power | (bench / USB today) | No Li charging/PMIC in tree yet. |

Deep-sleep of the ESP32-H2 **chip** is ~7 µA, but a real SuperMini board measured
~488 µA in deep sleep because of its LDO + charger IC + LED; stripping those got it to
~115 µA. So the H2 is not the battery bottleneck — board design is. (Sources at end.)

---

## 2. MCU candidates

All are BLE + 2.4 GHz only; none replaces the sub-GHz radio.

| MCU | Core | Flash / RAM | BLE | USB | Package | Rough LCSC 1-off | Toolchain / ecosystem |
| --- | --- | --- | --- | --- | --- | --- | --- |
| **ESP32-H2** *(baseline)* | RISC-V 96 MHz | 320 KB RAM + ext. flash | 5.x | native USB-Serial/JTAG | QFN-40 / module | module ~$2–4 | ESP-IDF, huge community, what we use now |
| **nRF52810** | Cortex-M4 64 MHz | 192 KB / 24 KB | 5.4 | ✗ | QFN-48 / WLCSP | ~$2.47 → ~$1.40@1k | nRF Connect SDK / Zephyr; very mature BLE |
| **nRF52832** | Cortex-M4F 64 MHz | 512/256 KB / 64/32 KB | 5.4 | ✗ | QFN-48 | (not on LCSC in search; ~$3–4 typ.) | same; the "default" nRF |
| **nRF52840** | Cortex-M4F 64 MHz | 1 MB / 256 KB | 5.4 | **native USB** | aQFN-73 | (check live; ~$4–5 typ.) | same; most RAM/flash + USB |
| **nRF52805/52811** | Cortex-M4 64 MHz | 192 KB / 24 KB | 5.4 | ✗ | tiny WLCSP (10 GPIO) | ~$1.5–2 | smallest; too few GPIO here |
| **WCH CH582F** | RISC-V 60 MHz | 448 KB ROM / 32 KB | 5.3 | FS host+device | QFN-28 | low (sub-$1 class) | WCH SDK (quirky), smaller community |
| **WCH CH592F** | RISC-V 60 MHz | / 32 KB | 5.4 | FS USB | QFN-28 | low | cheapest BLE+USB credible path |
| **WCH CH585F** | RISC-V 78 MHz | / 96 KB | 5.4 | HS USB + **NFC** + segment-LCD + LED-matrix | QFN-32 | low–mid | notable: on-die NFC & LCD |
| **Telink TLSR8258** | 32-bit 48 MHz | up to 1 MB / 64 KB | 5.x (sources disagree 5.0↔5.4) | ✗ | QFN32/48 | low | cheap, used in BLE lighting; thinner Western docs |
| **nRF54L15 / nRF54LC10A** | Cortex-M33 128 MHz | 0.5–1.5 MB / 96–256 KB | 5.x + Channel Sounding | (varies) | QFN | higher (newer) | newest Nordic, 22 nm, lowest power, more $$ |

**Reads:**

- **Lowest BLE power / most mature stack:** nRF52 family. nRF52832 advertising at ~1 s ≈ ~10 µA
  avg; the chip can sit <1 µA. This is the battery win over ESP32-H2 *if* the board is clean.
- **Cheapest with USB (nice for a Flipper-like, driverless-ish console):** WCH CH592/CH582.
  Big BOM-cost lever, at the cost of a rougher SDK and smaller community than Nordic/Espressif.
- **One-chip extra peripherals:** WCH **CH585** uniquely integrates **NFC + segment-LCD + LED
  matrix** on-die — interesting if a Flipper-lite build wants NFC without a second front-end.
- **Least disruptive:** stay on **ESP32-H2**. It already does BLE + external CC1101, the whole
  firmware is ESP-IDF, and USB console/flash is built in. Moving MCU is a full firmware port
  (see §8) — only worth it for power or cost, not for features the H2 already has.
- **Newest / overkill:** nRF54L — best power and a fast M33, but higher cost and newer tooling;
  not justified unless chasing absolute battery life.

---

## 2.5 Module-side ranking (least RF matching / antenna / cert work)

The question "which MCU is best *from the module side*" is not the same as
"which chip is best." It asks: which one can I **buy as a finished,
pre-certified module** — antenna, 2.4 GHz matching network, crystal(s) and
DC-DC already on it — so I do **zero** RF layout and **zero** of my own
radiated-emissions certification? That is the single biggest "other work"
you avoid, and it is worth more than a few cents of chip BOM.

Crucial point about "integrated matching": the on-die antenna matching in
**WCH CH592/CH585** only saves a *handful of passives* on a **bare-chip**
design. It does **not** give you an antenna, a tuned 50 Ω feed, or a
certification — you still lay out and tune the RF yourself. So "integrated
matching" and "least matching work" point in **opposite** directions:
integrated-match chips exist to make bare-chip boards cheaper, which is the
hard path, not the module path.

| MCU | Finished certified module? | Example part | ~1-off | Solderability | Module-side verdict |
| --- | --- | --- | --- | --- | --- |
| **ESP32-H2** | ✅ Espressif-made | **ESP32-H2-MINI-1(-N4)** | ~$3.5–5 | castellated, reflow / careful hand | **Best overall here:** cheapest certified module *and* zero new toolchain — it's what we already run |
| **nRF52832** | ✅ many vendors | **Raytac MDBT42Q-512KV2** | ~$6–10 (→~$6 vol) | **castellated, hand-solderable** | **Best if migrating MCU:** FCC/CE/TELEC, antenna+match+32 MHz+DC-DC on board, open SDK |
| **nRF52840** | ✅ many vendors | **Raytac MDBT50Q-1MV2** (USB) | ~$9–13 (→~$6 vol) | under-pad → needs stencil/reflow (MDBT50Q-**P** / 42Q for hand-solder) | Pick only if you want USB + 1 MB flash; harder to hand-solder |
| **Telink TLSR8258** | ⚠️ a few (mostly lighting) | Ai-Thinker etc. | low | varies | Modules exist but thin Western support/docs; not worth it here |
| **nRF54L15** | ⚠️ emerging | (few, 2025-new) | higher | — | Ecosystem still filling in; revisit later |
| **WCH CH592 / CH585** | ❌ **none certified** | bare QFN only; community boards (Elecrow CH591D, WeAct) are **dev-only, uncertified** | chip sub-$1 | QFN, you design the RF PCB | **Worst on module side** despite on-die match — you own the antenna, RF layout *and* the certification |

**Module-side takeaways**

1. **Cheapest finished module + no toolchain change = ESP32-H2-MINI-1.**
   Since the project is already on the H2, "the best module" may simply be
   *keep the H2 as a module* and spend the effort on the radio + power,
   not on a risky MCU port. (It stays 2.4 GHz-only — unchanged from today.)
2. **If you do migrate for battery, go nRF52832 as a Raytac MDBT42Q**, not
   bare silicon: it is the most "drop-in" low-power BLE module — certified,
   castellated, hand-solderable, antenna + matching + crystal + DC-DC all
   on board, and Zephyr/Arduino support. nRF52840 (MDBT50Q) only if USB or
   1 MB flash is needed, accepting the harder under-pad footprint.
3. **WCH's price win costs you the module path.** CH592F/CH585 are great
   *chip* prices and the CH585 on-die NFC is genuinely unique, but there is
   no reputable certified module — you take on RF design **and** your own
   regulatory certification. Only choose WCH if you're committed to a
   bare-chip board spin and the cert work that implies.
4. **The sub-GHz side is a module regardless:** CC1101 breakout modules
   (with antenna) are ~$1–2 and ubiquitous; CMT2300A finished modules are
   rarer. So "least matching work" overall = **MCU module + CC1101
   module**, keeping both radios off your own RF layout entirely.

*(Prices are snapshots from distributor listings pulled while writing this
and must be re-checked live — see §10. Module certs: confirm on the
vendor's datasheet / the FCC/CE/TELEC database before relying on them.)*

---

## 3. Sub-GHz radio candidates

| Radio | Freq | Modulation | TX power | RX sens. | FIFO | Bus | LCSC 1-off | Notes |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **CC1101** *(baseline)* | 300–928 MHz | OOK/ASK, 2/4-FSK, GFSK, MSK | **+11 dBm** | good | 64 B | SPI | check live | TI; the Flipper/rfcat de-facto std. CC1100 is EOL; CC1101 itself not flagged EOL in search but TI has de-emphasized the family. |
| **CMT2300A** | **127–1020 MHz** | OOK, (G)FSK, (G)MSK | **+20 dBm** | **−121 dBm @2 kbps** | 64 B | SPI (3-wire) | **~$1.52 → ~$0.98@100** | HopeRF. Cheaper, wider band, more TX power & sensitivity. **Different register map — not a drop-in.** ~9.9k in stock in snapshot. QFN-16 3×3. |
| CMT2310A | similar | adds packet engine | high | high | yes | SPI | ~$1.80 → ~$1.16@100 | newer HopeRF sibling, more MCU-offload |
| Si4463 (Si446x) | 142–1050 MHz | OOK/FSK/GFSK | +20 dBm | −126 dBm | 64 B | SPI | mid | Silabs; very sensitive, but notoriously fiddly "radio config" blobs. |
| SX1276/8 | 137–1020 MHz | **LoRa** + FSK/OOK | +20 dBm | very high (LoRa) | — | SPI | higher | Overkill unless LoRa wanted; worse for arbitrary-waveform replay. |

**Reads:**

- **CMT2300A is the strongest "replace CC1101" candidate on cost + specs:** cheaper (~$1/unit @100
  vs CC1101), wider tuning (down to 127 MHz), nearly double TX power (+20 vs +11 dBm), better
  sensitivity, and well-stocked on LCSC. **But** it is *not* register-compatible with the CC1101 —
  HopeRF markets it as a "replacement" commercially, not electrically. Expect a **full rewrite of
  `pager_cc1101.c`** and re-derivation of every OOK/FSK config (see §8). The project's rfcat/Flipper
  interop is CC1101-shaped, so some tooling assumptions leak into firmware.
- **Raw-pulse OOK capture/replay (the Flipper-style core of this project)** depends on streaming the
  demodulator's bitstream out a GPIO (CC1101 async GDO0). Confirm the CMT2300A's "direct mode"/GPIO
  output gives an equivalent async RX path **before** committing — this is the single biggest porting
  risk. If it can't cleanly async-out like GDO0, the capture/replay engine needs rework.
- **If you keep CC1101:** no firmware change, but you inherit TI's pricing/availability and the
  family's long-term de-emphasis.

### 3.1 Radio as a finished module (so the sub-GHz RF is never your layout)

Same logic as the MCU module-side ranking (§2.5): buy the radio as a
finished SPI module with the antenna, matching and crystal on board, so you
wire SPI + a couple of GPIOs and do no RF layout. Both candidate radios
have ready modules from Ebyte (Chengdu), stocked at LCSC:

| Radio | Module | LCSC | ~1-off | TX | Interface | Notes |
| --- | --- | --- | --- | --- | --- | --- |
| **CC1101** | **Ebyte E07-400M10S** (**SMD stamp-hole**, 410–450 MHz) | C2965513 | ~$3 | +10 dBm | SPI + GDO0/GDO2 | **Use this for a reflowed PCB** — drop-in for today's firmware (GDO0 async), reflows with the board. |
| **CC1101** | Ebyte E07-M1101D-TH (through-hole 2.54 mm) | C108549 | ~$2.8–4.5 | +10 dBm | same | Header version for breadboard/prototyping only; not for the SMD board. |
| **CC1101** | Ebyte E07-M1101D-SMA | (retail) | ~$2.5–3.7 | +10 dBm | same | DIP board + SMA antenna jack; prototyping. |
| **CMT2300A** | **Ebyte E49-400M20S** (SMD stamp) | C2764961 | ~$1.7–1.9 | +20 dBm | SPI + GPIO | Cheapest + strongest TX; marketed as a CC1101/Si4463 "replacement." **Gated on the async-raw check above** before it can run this firmware. |

So the whole radio problem reduces to a $2–3 (CC1101) or ~$1.8
(CMT2300A) module and a 6-wire harness — see `docs/DEVICE_BOM.md` for the
full device BOM + schematic built around these.

---

## 3.5 The two decision criteria that actually matter here

The project goal, stated plainly: **a radio as flexible as the CC1101 (the full Flipper-style
sub-GHz feature set), that doesn't kill the battery — on a cheap, capable MCU that also doesn't
kill the battery.** Two findings reframe the whole choice.

### A. For a *listening* pager, the radio's RX current is the battery — the MCU is noise

While the radio sits in RX, it draws milliamps; the MCU asleep draws microamps. A 5 µA
MCU-sleep difference is irrelevant next to 7–15 mA of radio RX.

| | RX current | Sleep | Duty-cycle poll |
| --- | --- | --- | --- |
| **CC1101** | ~14.7 mA (868 MHz, 1.2 kBaud; ~15 mA @433) | 200 nA | **WOR** (wake-on-radio) built in |
| **CMT2300A** | **7.2 mA low-power / 8.5 mA high-power** | 300 nA | yes (800 nA with duty cycle on) |

Battery life on a ~350 mAh LiPo:
- CC1101 continuous RX ≈ **~23 h** · CMT2300A low-power continuous ≈ **~48 h**
- Either chip **duty-cycled** (sniff/WOR, ~10 % listen) ≈ **~1–2 weeks** average.

**The real battery lever is duty-cycling the RX (WOR / sniff), not the chip or the MCU.**
The MCU only sets battery life in *deep standby* with the radio off; while monitoring it doesn't
matter. The board's LDO/charger quiescent current (the 488→115 µA teardown in §1) matters far
more than the MCU part.

**MCU pick, when cost + capability + standby are the goals and a rougher SDK is acceptable:**
the WCH BLE parts win on value. Concrete figures (LCSC / WCH datasheet, re-verify live):

| Part | LCSC price | RAM | BLE | Sleep | Standout |
| --- | --- | --- | --- | --- | --- |
| **CH592F** | **~$0.44** (18k stock) | **32 KB** | 5.4 | 0.3–2.5 µA (<1 µA shutdown); RX 7.5 mA | cheapest credible BLE MCU |
| **CH585** | low (slightly above CH592) | **96 KB** | 5.4 | sub-µA class | **on-die NFC** + HS USB + RAM headroom |
| nRF52832 | ~$3 | 64 KB | 5.4 | ~1.5 µA | most proven stack, costs more |
| ESP32-H2 *(today)* | ~$2–4 module | 320 KB | 5 | ~7 µA | zero port |

**The porting gate is RAM, not the SDK.** Today's firmware runs on the H2's **320 KB**; a
CH592F has **32 KB**. The script engine, history, BLE-stack buffers and RF stream buffers must
fit in ~1/10 the memory — size that up before choosing CH592. **CH585's 96 KB** removes the
squeeze and throws in NFC, so for a capability-first build it is the better WCH pick despite a
few extra cents. All WCH parts' sub-µA sleep is lovely but, per the point above, only decides
*deep-standby* life — not while the pager is listening.

### B. "As flexible as CC1101" = the *transparent async raw* mode, and that's the risk

Two different radio capabilities, often conflated:
1. **Known-rate modes** (OOK650/270, FSK9K6, GFSK, POCSAG): configure a data rate + bandwidth.
   **Every candidate, CMT2300A included, does this.**
2. **Transparent / async raw mode**: the chip slices the RF envelope and streams the raw
   bitstream out a GPIO with *no assumed data rate*, so arbitrary unknown remotes can be
   captured at arbitrary timing and replayed. **This is the Flipper `.sub` workflow** and what
   `pager_ook.c` / `pager_rfcode.c` are built on (CC1101 async GDO0). The CC1101's unusually
   transparent async mode is *why* it is the Flipper/rfcat standard.

The **CMT2300A has a Direct (RAW) mode** over GPIO — so it is not a flat "no" — but whether it
is as *timing-agnostic and transparent* as CC1101 async for arbitrary unknown signals cannot be
confirmed from the datasheet alone. **Treat raw-OOK transparency as a go/no-go gate: prototype
it against the capture/replay engine before committing.** If it falls short you keep the presets
but lose the signature feature.

### Verdict for this project

| Priority | Choice |
| --- | --- |
| Keep the full Flipper raw-subghz feature set, **zero flexibility risk** | **Stay on CC1101**, solve battery with **WOR duty-cycling**. Flexibility king; no port. |
| Cheaper + ~2× RX efficiency, willing to validate | **CMT2300A** — but gate on proving its Direct/RAW mode matches CC1101 async for arbitrary raw capture/replay. |

No sub-GHz chip is simultaneously *more efficient than the CC1101* **and** *proven as
transparent as the CC1101 for arbitrary raw subghz*. If the Flipper raw workflow is
non-negotiable, the lowest-risk battery win is **CC1101 + duty-cycled RX**.

**Pairing radio + MCU for the stated goals (cheap, capable, long battery; rougher SDK OK):**
- *Lowest unit cost, Flipper flex preserved, zero radio risk:* **CH585 + CC1101 + WOR** — a
  ~$0.5 MCU with NFC on-die, the radio you already trust, battery solved by duty cycle.
- *Absolute cheapest silicon, willing to validate:* **CH592F + CMT2300A** (sub-$1 total),
  gated on fitting 32 KB RAM and proving CMT2300A raw mode == CC1101 async.
- *Least work:* **keep ESP32-H2 + CC1101**, just add WOR duty-cycling — captures the battery
  win with no port at all.

**Honest downsides of the WCH (CH585/CH592) route — beyond the SDK:**
1. **No certified module — you design the RF PCB yourself.** ESP32-H2 (SuperMini) and nRF52
   (Raytac/Fanstel) are drop-in pre-certified modules with antennas. WCH parts are bare QFN:
   you lay out the 2.4 GHz BLE match + antenna, the sub-GHz front-end, *and* (CH585) the
   13.56 MHz NFC coil + matching — a three-radio board, a real RF-layout project.
2. **Closed-source BLE stack (binary blob)** — can't inspect/patch stack bugs; it dictates part
   of the RAM/flash map. Nordic/Espressif are far more open and debuggable.
3. **CH592 32 KB RAM** is the porting squeeze (CH585 96 KB is fine).
4. **Single vendor, China-distribution, thin English docs** — fine personally, riskier for
   long-term supply/longevity than TI/Nordic/Espressif.

**NFC reframe — it does not force the CH585.** CH585's on-die NFC *is* a real reader (PCD,
ISO14443-A @106 kbit/s, anti-collision, hardware Crypto1 → reads/writes/cracks MIFARE Classic),
but it is **14443-A only** (no 14443-B / FeliCa / ISO15693 / 125 kHz LF) and you tune the coil
yourself. NFC is otherwise just an SPI chip addable to *any* MCU: a discrete **PN532** (~$3–5)
covers 14443-A **and** B + FeliCa + P2P — more than the CH585 — with mature libraries; a
**MFRC522** (~$1) matches the CH585's A-only scope as a cheap, well-documented module.

**Best build when NFC is wanted and ease/capability matter more than floor unit cost:**
**keep ESP32-H2 + CC1101 + add a PN532 on the shared SPI bus + duty-cycle the radio.** No MCU
port, the H2 has RAM to spare, broader NFC coverage than CH585, battery handled by WOR. The
CH585-integrated-NFC path only wins when optimizing unit cost at volume and you accept the
three-radio RF board + A-only NFC + closed stack.

---

## 4. The combination matrix (MCU × radio)

Rows = MCU, columns = sub-GHz radio. Each cell: viability + the main gotcha. "Port" = firmware
rewrite cost relative to today.

| MCU ↓ \ Radio → | **CC1101** (keep) | **CMT2300A** (cheaper/stronger) | Si4463 | SX127x (LoRa) |
| --- | --- | --- | --- | --- |
| **ESP32-H2** (keep) | ✅ **Today. Zero port.** Safest. | ⚠️ Radio port only (rewrite cc1101 driver). MCU/firmware stays ESP-IDF. **Best "one change" upgrade.** | ⚠️ radio-config blobs; ESP-IDF fine | ⚠️ only if LoRa needed |
| **nRF52832/40** | ⚠️ Full MCU port to Zephyr/nRF SDK; CC1101 driver re-port. Big power win. | ⚠️⚠️ **Both** port: new MCU **and** new radio driver. Biggest effort, best cost+power. | ⚠️⚠️ same | ⚠️⚠️ |
| **nRF52810/811** | ⚠️ as above but watch flash (192 KB) / GPIO count vs current feature set | ⚠️⚠️ as above + tight flash | — | — |
| **WCH CH592/582** | ⚠️⚠️ WCH SDK port (rougher) + CC1101 | ⚠️⚠️ cheapest total BOM; two unknowns at once | ⚠️⚠️ | — |
| **WCH CH585** | ⚠️⚠️ WCH port, but **NFC free on-die** | ⚠️⚠️ cheapest *Flipper-lite* (NFC+sub-GHz) path | ⚠️⚠️ | — |
| **Telink TLSR8258** | ⚠️⚠️ thinnest docs of the set | ⚠️⚠️ cheapest silicon, hardest tooling | ⚠️⚠️ | — |
| **nRF54L15** | ⚠️ newest SDK; best power; $$ | ⚠️⚠️ best power + cheap radio, highest tooling novelty | ⚠️⚠️ | — |

### 4.1 Recommended cells
- **Minimum-risk improvement:** `ESP32-H2 + CMT2300A`. Keep all firmware/toolchain, swap only the
  radio driver. Captures most of the BOM saving and the RF performance gain, with one well-bounded
  rewrite — *provided* the CMT2300A async-RX check (§3) passes.
- **Best battery life:** `nRF52832 + CC1101` first (port MCU only, keep known-good radio driver
  logic ported), then optionally move the radio later. Splitting the two ports de-risks each.
- **Lowest cost / Flipper-lite:** `CH585 + CMT2300A` (NFC + sub-GHz + USB in a sub-$ MCU) — highest
  effort, highest payoff, only if you're committing to the WCH ecosystem.

### 4.2 Don't do two unknowns at once
Porting **MCU and radio simultaneously** means that when RF doesn't work you can't tell which half is
wrong. Sequence it: radio-first on the known ESP32-H2, or MCU-first with the known CC1101.

### 4.3 "Stay tiny, 433-only" option
Drop BLE entirely: a bare sub-GHz front-end + a tiny non-radio MCU (e.g. CH32V003 ~$0.10, or an
STM32C0/PY32) + the OLED. Smallest, cheapest, longest battery — but you lose the phone companion
apps, which are a big part of this project's UX. Only pick this if the device is meant to be
self-contained buttons-and-screen. (Could also keep a *removable* BLE path via USB dongle.)

### 4.4 Single-chip sub-GHz SoC (eliminate the 2nd chip)
If dropping BLE: TI CC1310/CC1312 (M3/M4 + integrated sub-GHz) or Si106x (EZRadioPRO + 8051) put the
MCU and sub-GHz radio in one package. You lose BLE and the phone app, gain a smaller board. Niche;
listed for completeness.

---

## 5. Display — getting off the hard-to-source SSD1306

The generic 0.96"/1.3" SPI OLED *modules* are flaky to source as real line items (many LCSC pages
show Discontinued / Out of Stock). Options, cheapest-robust first:

| Option | Example part (verify live) | Interface | Notes |
| --- | --- | --- | --- |
| **SH1106 1.3" module** | HS `HS13L03W2C01` (C7465997, I²C) / `HS13L01W4S01` (C5139764, SPI) | I²C or SPI | In stock (~545 in snapshot). **SH1106 ≠ SSD1306 command set** — small driver change. Bigger 1.3" glass, nicer to read. |
| **SSD1306 module, LCSC-stocked** | Wisevision `N096-2864KSWEG01` (C2890596) / JLCPCB `VG-2864KSWEG01` (C194313) | I²C/SPI | Same controller as today = **no firmware change**, but some listings are "Discontinued, immediate ship" = buy-ahead risk. |
| **Buy the raw OLED glass + drive SSD1306/SH1106 directly** | panel-only COG parts | SPI | Removes the flaky *module* middleman; needs the controller on your own PCB (FPC connector, caps). More layout work, best long-term availability. |
| **Switch tech: ST7567/UC1701 128×64 STN LCD** | common FSTN modules | SPI | LCDs are far better stocked than OLEDs and sip power (with backlight off), at the cost of contrast/looks. Driver re-port, but availability is excellent. |
| **E-paper 1.54"/2.13"** | SSD1680-class | SPI | Ultra-low power for a mostly-static pager UI; slow refresh kills live RF waveforms. Good for a "glance" build, bad for the scope/analyzer screens. |

**Recommendation:** For least pain *and* least firmware change, buy-ahead a batch of the
LCSC-stocked SSD1306 module. For long-term robustness, design for **SH1106 1.3" SPI** (small driver
tweak, better stock, bigger screen) or move to an **ST7567 LCD** if availability is the top priority.
Abstract the display behind a tiny `display_*` interface in firmware so the controller choice is a
build-time option, not a rewrite.

---

## 6. Power: USB charging + single-cell Li management

Pick based on whether you also need **boost** (3.7 V cell → 3.3 V rail is usually a buck/LDO;
3.7 V → 5 V only if something needs 5 V).

| Part | Role | Charge I | Package | Protection? | Notes |
| --- | --- | --- | --- | --- | --- |
| **TP4056** | Linear charger | up to 1 A | SOP-8 | ✗ (pair with DW01+FS8205) | Cheapest, ubiquitous, needs USB-C + ESD + a separate protection IC. The "default". |
| **MCP73831** | Linear charger | ≤500 mA | SOT-23-5 | ✗ | Tiny, great for a compact board; single resistor sets current. No protection. |
| **BQ25185 / BQ24075** | Charger + **power-path** | 1–1.5 A | — | partial | Power-path = device runs from USB while charging, cleaner than TP4056. TI; a bit more $. "Modern TP4056 successor." |
| **IP5306** | Charger **+ boost + fuel gauge** | ~2 A | — | yes-ish | All-in-one powerbank IC (USB-C in, 5 V boost out, button, LEDs). Overkill unless you want a powerbank-style UX. |
| **CN3065** | Solar/linear charger | ~500 mA | — | ✗ | if solar top-up ever wanted |

**Recommended power stack (tiny BLE pager):**
- **USB-C receptacle** with 5.1 kΩ CC pull-downs (so it actually negotiates 5 V as a sink).
- **MCP73831** (compact) or **TP4056** (if you want 1 A), + a **DW01A + FS8205** protection pair
  (over-charge/discharge/short) — *essential* for a Li cell that leaves the bench.
- 3.3 V rail from a **low-Iq LDO** (e.g. sub-µA-quiescent part) — this quiescent current, not the
  MCU, is what the board-level sleep measurements above were tripping over. Choose the LDO's Iq
  deliberately.
- Battery sense: a divider to an ADC pin (the firmware already reserves GPIO2 for this on H2).

For a **Flipper-lite** that wants a 5 V rail and powerbank feel, **IP5306** collapses charger +
boost + gauge + button into one chip.

---

## 7. Peripherals — "Flipper-like, but max cost-efficiency"

Add only what earns its board space. Everything here is optional and bus-shareable (SPI/I²C).

| Peripheral | Cheap part | Bus | Cost | Reality check |
| --- | --- | --- | --- | --- |
| **NFC / RFID 13.56 MHz** | **MFRC522** (ISO-14443A only, MIFARE) | SPI | ~$1 modules | Cheapest. Reads/clones basic MIFARE. **Not** FeliCa/15693. |
| ″ (more standards) | **PN532** | SPI/I²C/UART | ~$3–5 | Adds 14443B, FeliCa, P2P, card emulation. The Flipper-ish choice. |
| ″ (widest) | **PN5180** | SPI | ~$8 | + ISO-15693. Highest power/complexity; POS-grade. Probably more than this project needs. |
| ″ (on-die) | **WCH CH585** NFC block | — | free w/ MCU | If you pick CH585, NFC is already there — strongest cost-efficiency angle. |
| **125 kHz LF RFID** (EM4100/HID) | EM4095 + coil, or RDM6300 read-only | — | ~$1–3 | Separate antenna/coil; the "other" Flipper RFID band. Niche. |
| **IR TX/RX** | IR LED + TSOP38238 | GPIO | <$0.50 | Trivially cheap "TV-B-Gone"/remote capture. Great value-per-cent. |
| **iButton / 1-Wire** | DS9092 contact + 1-Wire | GPIO | cheap | Flipper-style but very niche. |
| **Buzzer** | (already in tree, GPIO22) | — | — | done |

**Cost-efficiency ranking for a Flipper-lite:** sub-GHz (have it) → **IR** (cents, high fun/$) →
**MFRC522 NFC** ($1, covers the common case) → PN532 only if FeliCa/emulation matters →
LF-RFID/iButton only on demand. Put each on a shared SPI bus with its own CS so they're populate-or-not
BOM options on one PCB.

---

## 8. Firmware porting effort (so the matrix costs are concrete)

What actually has to change, by axis:

**Radio swap (CC1101 → CMT2300A), same MCU:**
- Rewrite `main/pager_cc1101.c` + header against the CMT2300A register map (totally different).
- Re-derive every preset in `pager_presets.c` (OOK650/270, FSK, GFSK, POCSAG) for CMT2300A's
  config model.
- **Verify async/direct-mode RX** gives a GDO0-equivalent bitstream for `pager_ook.c` /
  `pager_rfcode.c` capture-replay. ← biggest risk.
- rfcat/Flipper interop (`pager_rfcat.c`, tools/) assumes CC1101 semantics; audit what leaks.
- Everything above the radio HAL (BLE protocol, menu, scripting, companions) is unaffected.

**MCU swap (ESP32-H2 → nRF52 / WCH / Telink), same radio:**
- New toolchain + build system (ESP-IDF → Zephyr/nRF SDK, or WCH SDK). CMakeLists, sdkconfig,
  partitions, devcontainer all change.
- Re-port BLE: `pager_ble.c` is ESP-IDF NimBLE/Bluedroid; becomes Zephyr BLE / WCH BLE. The *GATT
  service/characteristic layout and command strings* can be preserved so **both companion apps keep
  working unchanged** — make that a hard requirement of the port.
- GPIO/SPI/ADC/LEDC(buzzer)/NeoPixel HAL all re-map (the pin-optimality notes in the README are
  H2-specific and must be redone per chip).
- Filesystem (`.sub`/`.scr` storage) re-hosted on the new flash.
- Watch flash/RAM budget on 192 KB parts (nRF52810) vs current feature set.

**Both at once:** sum of the two, plus the debugging-ambiguity tax in §4.2. Avoid.

**Keep stable across any port (design rule):** the **BLE command protocol** (`docs/BLE_PROTOCOL.md`)
and the `.sub`/`.scr`/`.ook` file formats. Those are the contract with the web + Android companions;
holding them fixed means a hardware migration never touches the app code.

---

## 9. Bottom-line recommendations

1. **If the goal is availability + a little better RF, minimum risk:** keep ESP32-H2, swap
   **CC1101 → CMT2300A** (after the async-RX check), and design the display around **SH1106 1.3"
   SPI** or a buy-ahead SSD1306. Add **MCP73831 + protection + low-Iq LDO + USB-C** for battery.
   This is one radio-driver rewrite and a PCB, no toolchain change.

2. **If the goal is battery life:** port to **nRF52832**, keep the radio logic you already trust,
   hold the BLE protocol + file formats constant so the apps don't change. Chase the board-level
   quiescent current (LDO Iq, charger Iq), which matters more than the MCU.

3. **If the goal is cheapest Flipper-lite:** **CH585 + CMT2300A** (NFC on-die, cheap USB MCU,
   strong cheap radio) + IR LED + MFRC522-or-skip, powered by **IP5306**. Highest effort (WCH
   ecosystem + dual port), lowest unit cost, most features.

4. **If the goal is smallest/longest-running 433 appliance:** drop BLE, use a sub-$ non-radio MCU
   + CMT2300A + LCD. Loses the phone apps — only if the device is meant to stand alone.

Across all four: **abstract display and radio behind thin HALs now**, and **freeze the BLE command
protocol and file formats**, so hardware choices become build options instead of rewrites.

---

## 10. Sources (re-verify live before ordering)

MCUs:
- [Nordic nRF52810 product page](https://www.nordicsemi.com/products/nrf52810)
- [LCSC nRF52810-QCAA-R (C519278)](https://www.lcsc.com/product-detail/image/nRF52810-QCAA-R_C519278.html)
- [Digi-Key nRF52 Series Bluetooth 5 highlight](https://www.digikey.com/en/product-highlight/n/nordic-semi/nrf52-bluetooth-5)
- [CNX Software: WCH CH572 RISC-V BLE MCU](https://www.cnx-software.com/2019/02/16/wch-ch572-risc-v-mcu-bluetooth-le/)
- [CNX Software: CH583 Bluetooth 5.3 LE](https://www.cnx-software.com/2021/12/30/ch583-risc-v-microcontroller-supports-bluetooth-5-3-le/)
- [CH572 datasheet (mirror)](https://www.mikrocontroller.net/attachment/670693/CH572DS1_en.PDF)
- [LCSC CH582M (C2920766)](https://www.lcsc.com/product-detail/microcontrollers-mcu-mpu-soc_wch-jiangsu-qin-heng-ch582m_C2920766.html)
- [LCSC CH585F (C42381475)](https://www.lcsc.com/product-detail/C42381475.html)
- [WeAct WCH-BLE-Core (CH582/CH592 specs)](https://github.com/WeActStudio/WeActStudio.WCH-BLE-Core)
- [Telink TLSR825x product page](https://www.telink-semi.com/products/zigbee/tlsr825x)
- [Nordic nRF54L15 datasheet key features](https://docs.nordicsemi.com/r/bundle/ps_nrf54l15/page/keyfeatures_html5.html)
- [Nordic nRF52840 product page](https://www.nordicsemi.com/Products/nrF52840)

Sub-GHz radios:
- [LCSC CMT2300A-EQR (C192930) + datasheet](https://lcsc.com/product-detail/RF-Transceiver-ICs_HopeRF-Micro-electronics-CMT2300A-EQR_C192930.html)
- [CMT2300A datasheet (HopeRF)](https://download.kamami.pl/p587675-cmt2300a.pdf)
- [LCSC CMT2310A-EQR (C32713219)](https://www.lcsc.com/product-image/C32713219.html)
- [TI CC1101 product page](https://www.ti.com/product/cc1101)
- [TI CC1100 "not recommended for new designs"](https://www.ti.com/product/cc1100)
- [ESPHome CC1101 component (modulation/rate summary)](https://esphome.io/components/cc1101/)
- [openelab CMT2300A module ("replacement for CC1101/SI4463")](https://openelab.io/de/products/433m-wireless-communication-rf-smd-module)
- [Nordic DevZone: nRF5x sub-GHz needs separate radio](https://devzone.nordicsemi.com/f/nordic-q-a/30288/nrf9e5-and-low-band)
- [Elecrow nRFLR2012 (nRF52840 + Semtech sub-GHz)](https://www.elecrow.com/wiki/Elecrow_nRFLR2012_Wireless_Module.html)

Displays:
- [LCSC SH1106 1.3" I²C (C7465997)](https://lcsc.com/product-detail/OLED-Display_HS-HS13L03W2C01_C7465997.html)
- [LCSC SH1106 1.3" SPI (C5139764)](https://www.lcsc.com/product-detail/C5139764.html)
- [LCSC SSD1306 module Wisevision (C2890596)](https://www.lcsc.com/product-detail/C2890596.html)
- [JLCPCB SSD1306 VG-2864KSWEG01 (C194313)](https://jlcpcb.com/partdetail/Wisechip-VG2864KSWEG01/C194313)
- [Pololu note: SH1106 vs SSD1306 command-set difference](https://www.pololu.com/product/3761)

Power:
- [TP4056 vs MCP73831 comparison](https://zbotic.in/tp4056-vs-mcp73831-li-ion-charging-ic-comparison/)
- [LCSC MCP73831 design guide](https://www.lcsc.com/blog/mcp73831-battery-charger-ic-guide/)
- [Hackaday: "Is it time to retire the TP4056?" (BQ25185)](https://hackaday.com/2025/08/08/is-it-time-to-retire-the-tp4056)
- [TI single-cell charger app note (SLUAAM6)](https://www.ti.com/lit/pdf/sluaam6)

NFC / peripherals:
- [Digi-Key: NFC chips & modules guide](https://forum.digikey.com/t/nfc-chips-and-modules-a-complete-guide-to-key-products-and-applications/53098/1)
- [microcontrollerslab: RFID/NFC module buying guide](https://microcontrollerslab.com/best-rfid-nfc-modules-buying-guide/)
- [NXP PN5180 datasheet](https://www.nxp.com/docs/en/data-sheet/PN5180A0XX_C3_C4.pdf)

Power consumption / battery:
- [ESP-IDF current-consumption measurement (ESP32-H2)](https://docs.espressif.com/projects/esp-idf/en/v5.3.3/esp32h2/api-guides/current-consumption-measurement-modules.html)
- [ESP32-H2 datasheet](https://www.espressif.com/sites/default/files/documentation/esp32-h2_datasheet_en.pdf)
- [BLE power optimization (nRF52 advertising current est.)](https://applied-ee.github.io/embedded/docs/networking/bluetooth-ble/ble-power-optimization/)
- [HA forum: ESP32-H2 SuperMini deep-sleep current teardown](https://community.home-assistant.io/t/esp32-h2-thread-with-deep-sleep-for-cheap-esp32-battery-sensors/919132/16)
