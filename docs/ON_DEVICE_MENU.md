# On-device menu (OLED + buttons)

Everything the companion apps can drive is also reachable from the device
itself, with no phone attached. This is the map of the on-device UI as
drawn on the 128×64 OLED and driven by the buttons.

## Buttons and the one-button fallback

Four inputs exist (Up / Down / Select / BOOT), but the whole UI is usable
with **BOOT alone** — the single-button fallback for a reed-switch build:

| Input | Short (tap) | Long (hold) |
|---|---|---|
| **BOOT** | Next item / next page / advance list cursor | Context action: on an action screen = GO; elsewhere = open/return to MENU |
| **Up / Down** | Move the cursor / change the selected value | — |
| **Select** | Context "next" (same as BOOT tap on most screens) | Context GO (same as BOOT hold's action) |

A long press always shows a "release to select" hold-cue first, so a hold
never fires by accident — this doubles as the confirm for destructive
actions (e.g. deleting a file).

## Main menu (`UI_MENU`)

Hold BOOT from any screen to open it. Most-used items come first, and the
cursor stays where you left it, so getting back to the last tool is a
single hold. The title shows `MENU n/13`.

1. **LIVE DISPLAY** — the live pager screen.
2. **RF TOOLS** — the SubGHz tool screen (`UI_RF`, below); reopens on the
   last-used action.
3. **MODE: &lt;preset&gt;** — hold to cycle and apply the CC1101 modulation
   preset (OOK650/OOK270/FSK9K6/FSK2K4/GFSK9K9/POCSAG) straight from the
   menu. It stays in sync with the phone's `RFPRESET`.
4. **FREQ &lt;n&gt; MHZ** — the tuning screen (`UI_TUNE`).
5. **TX POWER &lt;n&gt;DBM**: hold to step the **global** TX power through −30/−20/−15/−10/0/+5/+7/+10 dBm. Every transmitter uses it (POCSAG send, OOK replay/codes/brute, packet TX, music/walkie). Saved in NVS.
6. **MUSIC (NFM TX)** — music / audio screen (`UI_AUDIO`, below).
7. **PAGE TX PRESETS** — the POCSAG transmit screen (`UI_TX`).
8. **MESSAGE HISTORY** — decoded messages (`UI_HISTORY`).
9. **FILTER: MY RIC / ALL RIC**
10. **MY RIC &lt;n&gt;**
11. **SLEEP: ON / OFF (USB)**
12. **BLE: …**
13. **BACK** — return to the screen the menu was opened from.

## RF TOOLS (`UI_RF`)

The header shows the current frequency, the modulation preset and the
`n/14` position. Tap moves to the next action and hold runs it. The display
order puts mode selection and everyday tools first (internally the action
ids are unchanged, see `rf_order[]` in `main.c`):

| # | Action | What it does (BLE equivalent) |
|---|---|---|
| 1 | **MOD: &lt;preset&gt;** | cycle & apply the CC1101 modulation preset |
| 2 | WAIT + CAPTURE | `RFWAIT`; shows `N PULSES  −xx dBm` or `NO SIGNAL` |
| 3 | SCAN + DECODE | capture + decode once |
| 4 | REPLAY LAST SCAN | `RFPLAY` |
| 5 | BROWSE FILES | file browser over `.sub/.ook/.txt/.wav/.u8/.rtttl` |
| 6 | HUNTER: START/STOP | `RFHUNT START/STOP` |
| 7 | RECORD: START/STOP | `RFREC` |
| 8 | LOGGER: START/STOP | `RFLOG ON/OFF` |
| 9 | VIEW SAVED LOG | saved-log browser (`UI_RFLOG`) |
| 10 | RUN SCRIPT | browser over `.scr` |
| 11 | CLEAR SAVED LOG | `RFLOGCLEAR` |
| 12 | RFCAT: START/STOP | USB rfcat bridge |
| 13 | BUZZER TEST | test chirp |
| 14 | GIMMICK ROLL REPLAY | `RFROLLREPLAY` (novelty; **not** RollJam) |

## MUSIC (`UI_AUDIO`)

The header shows the music frequency. Tap/Down moves to the next row, Up
to the previous one, and hold/Select-hold runs the row. Rows:

- every built-in tune (`PLAY: SCALE`, `ODE JOY`, …)
- `TEST TONE 1 KHZ`
- `STREAM FROM PHONE`
- `RX AUDIO TO PHONE`
- `POWER: LOW/MID/HIGH`
- `STOP`

`ON AIR / OFF AIR` and the live status (`MELODY 12/40`, `STREAM 340 UR0`,
`RX -71 DBM`, …) are shown below. See `docs/AUDIO.md`.

## File / script browser (`UI_FS`)

Opened by RF TOOLS **BROWSE FILES** (lists `.sub`/`.ook`/`.txt`/`.wav`/`.u8`/`.rtttl`) or **RUN
SCRIPT** (lists `.scr`). It enumerates SPIFFS and shows one entry at a
time:

- **Up/Down**, or **BOOT tap** — pick the next/previous file.
- **Select tap** — the primary action for the entry:
  - `.sub` / `.ook` → **load + replay** (`RFLOAD` then `RFPLAY`).
  - `.wav` / `.u8` / `.rtttl` → **play over NFM** (`AUDIO PLAY`); tap again to stop.
  - `.txt` → **peek the note**: the first ~160 bytes are word-wrapped
    across the screen (a fun on-device notepad — drop any `.txt` on the
    device over `RFPUT`/the app editors and read it here). Up/Down or a
    BOOT tap backs out of the note.
  - `.scr` (scripts mode) → **run** (`SCRIPT RUN <name>`).
- **Select hold** — the secondary action:
  - files → **delete** (`RFRM <name>`, confirmed by the hold-cue; the
    list reloads).
  - scripts → **stop** the running script (`SCRIPT STOP`).
- **BOOT hold** — back to the menu.

Editing file contents stays phone-only (it needs real text entry); the
device does list / replay / run / delete / peek.

## RSSI, for fighting noise

The CC1101 RSSI is surfaced on-device in **WAIT + CAPTURE** (action 9) and
is carried through the hunter's stored entries and `RFHUNT` lines, where a
stronger signal flags a more likely real transmitter. The companion apps
use the same data to rank the hunt table ("Sort: strongest"). See
`docs/BLE_PROTOCOL.md` → *RFHUNT emitted lines*.
