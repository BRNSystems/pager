# `.scr` scripting reference

A script is a plain-text file in SPIFFS, run one line per main-loop tick
by the firmware's script engine (`script_tick()` in `main.c`, gated by
`SCRIPT_ENABLE` in `pager_config.h`). Any line that isn't a control
keyword is treated as a BLE command — the same command a phone could
send — so a script is a recorded, repeatable sequence of button presses.

Run with `SCRIPT RUN <name>` (or the "Run"/"▶ Run" button in either
companion app). Only one script runs at a time. `SCRIPT STOP` aborts it,
`SCRIPT STATUS` reports RUNNING/IDLE, `SCRIPT LIST` lists `.scr` files in
SPIFFS.

Create or edit one with `RFPUT <name>` (see `docs/BLE_PROTOCOL.md`), or
with the "+ New script"/"Edit" buttons in either companion app.

## Syntax

- **Comments**: a line whose first non-blank character is `#` is
  ignored. Blank lines are ignored too.
- **Everything else**: sent verbatim (after variable substitution, below)
  to the firmware's BLE command dispatcher, exactly as if you'd typed it
  in the CLI tab. Any command from `docs/BLE_PROTOCOL.md` is valid here —
  `SEND`, `RFCAP`, `RFCODESEND`, `BUZZER BEEP`, etc.

### Control keywords

| Keyword | Effect |
|---|---|
| `DELAY <ms>` | Pause the script for `ms` milliseconds before the next line. |
| `LOOP [n]` | Marks a loop start. `n` omitted or `0` loops forever; otherwise repeats the block `n` times. Loops nest up to `SCRIPT_LOOP_DEPTH`. |
| `ENDLOOP` | Marks the matching loop's end; jumps back to the `LOOP` line until the count is exhausted. |
| `IF <$VAR> <op> <value>` | Conditionally skips to the matching `ELSE`/`ENDIF` if false. `op` is one of `> < >= <= == !=`. |
| `ELSE` | Else-branch for the preceding `IF`. |
| `ENDIF` | Ends an `IF`/`ELSE` block. |
| `PRINT <text>` | Sends `SCRIPT: <text>` back over BLE (shows up in both companion apps' log). |
| `STOP` | Ends the script early (same as running off the end: sends `SCRIPT DONE`). |

### Variables

Substituted anywhere a command line contains `$NAME` (no braces, no
spaces in the name):

| Variable | Meaning |
|---|---|
| `$PULSES` | Pulse count from the last raw RF capture (`rf_raw_count`). |
| `$DECODED` | 1 if the last capture/`RFLOOP` decoded to a known fixed-code protocol, else 0. |
| `$CODE` | The decoded code value, as hex, from the last successful decode. |
| `$PROTO` | The decoded protocol name string from the last successful decode. |

These are also what `IF` conditions test, e.g. `IF $DECODED == 1`.

### Example

```
# Capture, and if it decodes, replay it 3x with a short gap.
RFCAP 1000
IF $DECODED == 1
  PRINT got $PROTO code $CODE
  LOOP 3
    RFCODESEND $PROTO $CODE
    DELAY 400
  ENDLOOP
ELSE
  PRINT no decode, $PULSES pulses captured
ENDIF
STOP
```

(Indentation above is only for readability — the engine doesn't care
about leading whitespace beyond skipping it.)

## Limits

- Max line length: `SCRIPT_LINE_MAX` (see `pager_config.h`).
- Max loop nesting: `SCRIPT_LOOP_DEPTH`.
- One command executes per main-loop tick, so a script's wall-clock
  pacing is "as fast as the main loop goes" unless you add `DELAY`.
