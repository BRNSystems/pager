# Companion apps

Two independent phone-side clients talk to the device over the same BLE
command language (`docs/BLE_PROTOCOL.md`): a single-file web app and a
native Android app. There is no shared code between them — if you add a
device feature, wire it into both (see "Keeping both in sync" below).

## Web companion (`companion/index.html`)

One self-contained HTML file: inline `<style>`, inline `<script>`, no
build step, no dependencies. Open it in any browser with Web Bluetooth
support (Chrome/Edge on desktop or Android; **not** Safari/iOS — see the
iOS note in the main README) and it connects directly over Web
Bluetooth.

Rough shape of the script:
- A small `$(id)` helper and a `send()`/`log()` pair wrapping the Web
  Bluetooth GATT connection.
- One `handleFsLine()`/`maybeHandleScriptList()` pair of line-classifier
  functions that intercept specific reply shapes (file listings, script
  listings, `SUBFILE START`/`END` framing) before they fall through to
  the generic log view.
- A per-feature block of `addEventListener` calls near the bottom wiring
  each button to a `send('...')` call — this is the easiest place to see
  what maps to what, and the easiest place to add a new button.
- `openEditor()`/`showEditor()`/`putFile()` implement the file/script
  editor (`RFGET` to download into a `<textarea>` modal, `RFPUT` to
  save), both for existing files (Edit buttons on file/script rows) and
  new ones (+New buttons).

## Android companion (`companion-android/`)

A small native app, UI built with a hand-rolled Kotlin DSL (no XML
layouts, no Jetpack Compose). Files, under
`app/src/main/java/dev/brn/h2pager/`:

| File | Contents |
|---|---|
| `MainActivity.kt` | Tab order is `TABS` (Pager · SubGHz · Capture · Music · Tools · Log). The `Activity`: UI-ref/state fields, `onCreate` (builds the tab bar + status bar + edge-to-edge inset handling), tab switching, the BLE line handler (`handleLine`), the file/script browser rows and the on-device text editor (`openEditor`/`showEditDialog`/`putFile`/`newFileDialog`), and the thin `send(cmd)` facade over `CompanionService`. |
| `BleLink.kt` | The context-owned BLE central-role GATT client: permission checks, scanning, reconnecting, the NUS RX/TX characteristic pair, a write queue (one in-flight GATT write at a time), and line-buffering incoming notifications. Also the binary audio pair (`…0004` write-no-response, `…0005` notify): audio frames queue behind commands and drop-oldest when lossy, plus MTU tracking and connection-priority control. It can run from a service without an Activity. |
| `CompanionService.kt` | Foreground service that owns the single `BleLink`, reconnects while the process is backgrounded, sends location updates, broadcasts live events to the activity, and persists recent received lines for activity recreation. Also runs music mode (`ACTION_AUDIO`: mic/file stream, RX, walkie PTT, phone recordings, windowed song upload), so audio keeps going with the screen off. |
| `UiDsl.kt` | The view-building DSL as extension functions on `MainActivity`: `dp()`, `roundRect()`/`circle()`/`cardBg()`, `sectionLabel()`/`divider()`/`spacer()`/`chip()`, `spin()`/`field()`/`hrow()`, the `View.wt()`/`Spinner.wt()` layout-weight helpers, `btn()`/`primaryBtn()` (which also register into `actionButtons`, the list of buttons enabled on BLE connect), and small per-screen helpers (`freqMhz()`, `setProtoSpinner()`, `promptNum()`, `EditText.str()`). |
| `Panels.kt` | The six tab bodies (`buildPagerPanel`, `buildSubGhzPanel`, `buildCapturePanel`, `buildMusicPanel`, `buildToolsPanel`, `buildLogPanel`), the always-visible `buildRadioBar()` (frequency + modulation mode + Tune), the music-tab lists (`refreshRecordings`, `addMusicFileRow`) and the `panel {}` scaffold. |
| `Audio.kt` | Music mode on the phone: IMA-ADPCM encoder, `AudioTxStreamer` (mic / any-format file → 8 kHz ADPCM frames, paced), `decodeTo8k`, `convertToImaWav` (song → pager-storable .wav), `RxAudioPlayer` (1-bit RX → speaker, optional WAV), `WavWriter`. See `docs/AUDIO.md`. |
| `Charts.kt` | Two standalone custom `View`s: `OokWaveformView` (the captured-pulse bar chart) and `SpectrumChartView` (the frequency-analyzer/scanner line chart). |

### Why extension functions instead of normal methods

Kotlin doesn't support splitting one class's body across files. Moving
code out of `MainActivity.kt` into `Panels.kt`/`UiDsl.kt` meant turning
those functions into extension functions on `MainActivity` (e.g.
`internal fun MainActivity.buildToolsPanel()`), which only need the
fields/functions they touch to be `internal` rather than `private` — an
extension function in another file can't see a `private` member. That's
why you'll see `internal` on most of `MainActivity`'s UI-ref/state
fields: it's a visibility concession to the file split, not an
invitation to reach into them from outside the app module.

`BleLink` is a real class instead, because its GATT callback objects are
anonymous-object-valued properties with their own backing state, and
Kotlin extension *properties* can't hold backing fields — that pattern
needs a real class, not an extension.

## Shared QoL behaviours (both apps)

These are implemented independently in each app but behave the same, so a
capture or hunt session looks identical whichever client you use:

- **Auto-save captures to the phone.** A toggle (web: the *Auto-save*
  checkbox; Android: the *Auto-save: OFF/ON* button) writes each finished
  stream capture to a Flipper `.sub` on the phone without a manual Save —
  web via `exportSub(auto)` + a debounce timer flushed on `RFSTREAM OFF`;
  Android via `maybeAutoSaveCapture()` → `saveCaptureToPhone(auto=true)`
  into `getExternalFilesDir(null)`. Both also keep a manual "Save now".
- **Noise-fighting hunt table.** A code seen only once is most likely
  noise, so both dim single-hit rows (≈45% opacity) and offer a sort
  control. The sort cycles three ways: **most hits** (noise sinks to the
  bottom), **strongest** (by the `RSSI=<dbm>` the device now reports —
  strong = likely a real, intentional transmitter), and **last heard**.
  Each row shows `×hits`, the dBm when known, and pulse width. See the
  `RFHUNT emitted lines` table in `docs/BLE_PROTOCOL.md` for the field
  format the apps parse (RSSI is optional, so older firmware still works).

## Keeping both in sync

When a firmware command/feature is added, check `docs/BLE_PROTOCOL.md`'s
"Companion-app coverage" note and:
1. Decide if it deserves dedicated UI or is expert/debug-tier (CLI-only
   is fine for the latter — both apps' CLI tab/box is a full pass-through
   to every command).
2. If dedicated UI: add it to `companion/index.html`'s relevant
   `<details>` section + its event-listener block, **and** to the
   matching `build*Panel()` in `companion-android/.../Panels.kt`.
3. Update `docs/BLE_PROTOCOL.md`'s coverage note.
