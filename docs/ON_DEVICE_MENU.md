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

Reached by holding BOOT from the live screen. Ten items (Up/Down to move,
Select/BOOT-hold to enter):

1. **FILTER: MY RIC / ALL RIC** — toggle the history filter.
2. **FREQ <n> MHZ** — enter the tuning screen (`UI_TUNE`).
3. **MY RIC <n>** — set the RIC used by `FILTER MY`.
4. **TX TEST PRESETS** — the transmit screen (`UI_TX`).
5. **RF TOOLS** — the SubGHz tool submenu (`UI_RF`, below).
6. **LIVE DISPLAY** — back to the live pager screen.
7. **MESSAGE HISTORY** — browse decoded messages (`UI_HISTORY`).
8. **SLEEP: ON / OFF (USB)** — light-sleep toggle.
9. **BLE: …** — BLE status / advertising.
10. **RETURN** — back to live.

## RF TOOLS submenu (`UI_RF`)

A single cycle-through-actions screen: BOOT/Select **tap** moves to the
next action, BOOT/Select **hold** runs the highlighted one. Each action
below runs the exact same path the phone's BLE command uses, so on-device
and app behaviour cannot drift. Actions that aren't built into the current
`pager_config.h` show `… : NOT BUILT`.

| # | Action | What it does (BLE equivalent) |
|---|---|---|
| 0 | LOGGER: START/STOP | passive flash logger (`RFLOG ON/OFF`) |
| 1 | SCAN + DECODE | capture + decode once |
| 2 | REPLAY LAST SCAN | `RFPLAY` |
| 3 | VIEW SAVED LOG | opens the saved-log browser (`UI_RFLOG`) |
| 4 | CLEAR SAVED LOG | `RFLOGCLEAR` |
| 5 | GIMMICK ROLL REPLAY | `RFROLLREPLAY` (novelty; **not** RollJam) |
| 6 | RFCAT: START/STOP | USB rfcat bridge |
| 7 | BUZZER TEST | test chirp |
| 8 | **MOD: &lt;preset&gt;** | cycle & apply the CC1101 modulation preset (OOK/FSK/GFSK/POCSAG…) on-device |
| 9 | **WAIT + CAPTURE** | `RFWAIT`; shows `N PULSES  −xx dBm` (or `NO SIGNAL`) using the live RSSI |
| 10 | **RECORD: START/STOP** | unattended stream-to-flash recording (`RFREC`) |
| 11 | **HUNTER: START/STOP** | noise-filtered hunter (`RFHUNT START/STOP`) |
| 12 | **BROWSE FILES** | opens the file browser (`UI_FS`, below) over `.sub`/`.ook`/`.txt` |
| 13 | **RUN SCRIPT** | opens the browser (`UI_FS`) over `.scr` |

Items 8–13 are the on-device parity additions: before them, modulation
presets, record, the hunter, the file browser and the script runner were
phone-only.

## File / script browser (`UI_FS`)

Opened by RF TOOLS **BROWSE FILES** (lists `.sub`/`.ook`/`.txt`) or **RUN
SCRIPT** (lists `.scr`). It enumerates SPIFFS and shows one entry at a
time:

- **Up/Down**, or **BOOT tap** — pick the next/previous file.
- **Select tap** — the primary action for the entry:
  - `.sub` / `.ook` → **load + replay** (`RFLOAD` then `RFPLAY`).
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
