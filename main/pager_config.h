#pragma once

#include "driver/gpio.h"
#include "driver/gptimer.h"
#include "driver/spi_master.h"

/* Board wiring: ESP32-H2 SuperMini, CC1101, SPI SSD1306, buttons, and LEDs. */
#define SPI_HOST_USED       SPI2_HOST
#define PIN_SPI_SCLK        GPIO_NUM_4
#define PIN_SPI_MOSI        GPIO_NUM_5
#define PIN_SPI_MISO        GPIO_NUM_0
#define PIN_CC1101_CS       GPIO_NUM_1
#define PIN_CC1101_GDO0     GPIO_NUM_3
#define PIN_OLED_CS         GPIO_NUM_10
#define PIN_OLED_DC         GPIO_NUM_11
#define PIN_OLED_RESET      GPIO_NUM_12
#define PIN_BUTTON_BOOT     GPIO_NUM_9
#define PIN_BUTTON_UP       GPIO_NUM_6
#define PIN_BUTTON_DOWN     GPIO_NUM_7
#define PIN_BUTTON_SELECT   GPIO_NUM_14
#define PIN_BATTERY_ADC     GPIO_NUM_2
#define PIN_STATUS_LED      GPIO_NUM_13
#define PIN_NEOPIXEL        GPIO_NUM_8
/* GPIO22: confirmed free on the ESP32-H2 SuperMini (not a strapping pin,
 * not in-package flash, not claimed above) -- see README hardware section. */
#define PIN_BUZZER          GPIO_NUM_22

/*
 * Build-time configuration.
 *
 * Every tunable below is wrapped in #ifndef, so you can override any of them
 * without editing this file, e.g. in main/CMakeLists.txt:
 *     target_compile_definitions(${COMPONENT_LIB} PRIVATE BLE_DEVICE_NAME="MyPager")
 * Values that the user can also change at run time (menu / BLE) are marked
 * [NVS]; the macro then only sets the first-boot default.
 */

/* ------------------------------ Radio -------------------------------- */
#ifndef RF_FREQ_HZ
#define RF_FREQ_HZ          433920000UL   /* [NVS] startup frequency */
#endif
#ifndef CC1101_XTAL_HZ
#define CC1101_XTAL_HZ      26000000UL    /* crystal fitted on the CC1101 module */
#endif
#ifndef TUNE_MIN_HZ
#define TUNE_MIN_HZ         387000000UL   /* tuner / BLE FREQ lower bound */
#endif
#ifndef TUNE_MAX_HZ
#define TUNE_MAX_HZ         464000000UL   /* tuner / BLE FREQ upper bound */
#endif
#ifndef TUNE_STEP_HZ
#define TUNE_STEP_HZ        25000UL
#endif
#ifndef MY_RIC
#define MY_RIC              1234567UL     /* default own address */
#endif
#ifndef CC1101_MDMCFG4
#define CC1101_MDMCFG4      0xB5          /* channel bandwidth + data-rate exponent */
#endif
#ifndef CC1101_MDMCFG3
#define CC1101_MDMCFG3      0x83          /* data-rate mantissa */
#endif
#ifndef CC1101_DEVIATN
#define CC1101_DEVIATN      0x15          /* FSK deviation (receiver) */
#endif
#ifndef RSSI_OFFSET_DBM
#define RSSI_OFFSET_DBM     74            /* CC1101 RSSI offset, 433 MHz */
#endif

/* ---------------------------- Transmitter ---------------------------- */
/* Add the test RICs you control in pager_presets.c. */
#ifndef POCSAG_TX_ENABLE
#define POCSAG_TX_ENABLE    1
#endif
#ifndef TX_MIN_INTERVAL_MS
#define TX_MIN_INTERVAL_MS  10000U        /* duty-cycle guard between sends */
#endif
#ifndef TX_MAX_MESSAGE_CHARS
#define TX_MAX_MESSAGE_CHARS 32U
#endif
#ifndef TX_PATABLE_VALUE
#define TX_PATABLE_VALUE    0xC0U         /* high-power entry for the 433 MHz band */
#endif
#ifndef TX_BATCH_COUNT
#define TX_BATCH_COUNT      3U            /* 16 codewords per batch */
#endif
#ifndef TX_PREAMBLE_BITS
#define TX_PREAMBLE_BITS    576U          /* POCSAG standard: 576 alternating bits */
#endif
#ifndef TX_BAUD_RATE
#define TX_BAUD_RATE        1200U
#endif

/* ----------------------- UI, alerts and power ------------------------ */
#ifndef OLED_IDLE_OFF_MS
#define OLED_IDLE_OFF_MS    5000U
#endif
/* Light sleep drops the USB-Serial/JTAG link; toggle at runtime in the menu. */
#ifndef LIGHT_SLEEP_DEFAULT_ENABLE
#define LIGHT_SLEEP_DEFAULT_ENABLE 1      /* [NVS] */
#endif
#ifndef MONITOR_MODE_DEFAULT
#define MONITOR_MODE_DEFAULT 1            /* [NVS] 1 = show every RIC, 0 = own RIC only */
#endif
#ifndef OWN_PAGE_ALERT_MS
#define OWN_PAGE_ALERT_MS   3000U
#endif
#ifndef RX_DISPLAY_FLASHES
#define RX_DISPLAY_FLASHES  4U
#endif
#ifndef RX_DISPLAY_FLASH_MS
#define RX_DISPLAY_FLASH_MS 120U
#endif
#ifndef BUTTON_DEBOUNCE_MS
#define BUTTON_DEBOUNCE_MS  30U
#endif
#ifndef BUTTON_LONG_PRESS_MS
#define BUTTON_LONG_PRESS_MS 700U
#endif
#ifndef STATUS_LOG_INTERVAL_MS
#define STATUS_LOG_INTERVAL_MS 5000U      /* serial RX statistics line */
#endif

/* ------------------------------ Battery ------------------------------ */
/* Needs a battery divider wired BAT+ -> GPIO2 -> GND to read anything
 * meaningful; enabled by default here regardless -- without that divider
 * wired, the ADC just reads whatever GPIO2 is floating/pulled to, so the
 * reported percentage is meaningless but harmless. Set back to 0 if no
 * divider is wired and the bogus reading is distracting. */
#ifndef BATTERY_MONITOR_ENABLE
#define BATTERY_MONITOR_ENABLE 1
#endif
#ifndef BATTERY_DIVIDER_TOP_OHMS
#define BATTERY_DIVIDER_TOP_OHMS    100000U
#endif
#ifndef BATTERY_DIVIDER_BOTTOM_OHMS
#define BATTERY_DIVIDER_BOTTOM_OHMS 100000U
#endif
#ifndef BATTERY_EMPTY_MV
#define BATTERY_EMPTY_MV    3300U         /* reported as 0 % */
#endif
#ifndef BATTERY_FULL_MV
#define BATTERY_FULL_MV     4200U         /* reported as 100 % */
#endif
#ifndef BATTERY_READ_INTERVAL_MS
#define BATTERY_READ_INTERVAL_MS 5000U
#endif

/* ------------------------- BLE phone control ------------------------- */
/*
 * BLE_ENABLE=0 compiles the whole BLE stack out (no radio, no RAM, light
 * sleep unaffected). With BLE_ENABLE=1 BLE is still OFF at first boot unless
 * BLE_DEFAULT_ENABLE=1; toggle it from the menu ("BLE: ON/OFF").
 * Light sleep is blocked only while a phone is connected; advertising alone
 * lets the MCU sleep (BT wakeup), with some added connect latency.
 *
 * Service: Nordic UART (NUS) layout, works with nRF Connect, Serial Bluetooth
 * Terminal, etc. Write text commands to RX, read replies/pages from TX
 * notifications. Send HELP for the command list.
 */
#ifndef BLE_ENABLE
#define BLE_ENABLE          1
#endif
#ifndef BLE_DEFAULT_ENABLE
#define BLE_DEFAULT_ENABLE  1             /* [NVS] */
#endif
#ifndef BLE_DEVICE_NAME
#define BLE_DEVICE_NAME     "H2 Pager"
#endif
/* Pairing: 1 = require an encrypted, MITM-protected link before any command.
 * The phone must enter the 6-digit PIN that the OLED shows during pairing.
 * Leave on: an unauthenticated peer could otherwise key the transmitter. */
#ifndef BLE_REQUIRE_PAIRING
#define BLE_REQUIRE_PAIRING 1
#endif
/* 0 = random PIN each pairing (shown on the OLED *and* printed on the USB
 * serial console, so a display-less build can still pair); 1..999999 =
 * fixed PIN for headless units. Runtime override: "PIN <6 digits>|RANDOM"
 * (stored in NVS). A fixed PIN is weaker: anyone who knows it can pair
 * while the pager advertises. */
#ifndef BLE_FIXED_PASSKEY
#define BLE_FIXED_PASSKEY   0
#endif
/* Append the last 2 bytes of the BT MAC to the default name ("H2 Pager
 * 1A2B") so several pagers can be told apart. "NAME <x>" renames (NVS). */
#ifndef BLE_NAME_MAC_SUFFIX
#define BLE_NAME_MAC_SUFFIX 1
#endif
#define BLE_NAME_MAX        20            /* fits the 31-byte scan response */
#ifndef BLE_BONDING
#define BLE_BONDING         1             /* remember paired phones in NVS */
#endif
#ifndef BLE_ALLOW_TX
#define BLE_ALLOW_TX        1             /* allow the SEND command */
#endif
#ifndef BLE_ALLOW_CONFIG
#define BLE_ALLOW_CONFIG    1             /* allow FREQ / MYRIC / FILTER / CLEAR */
#endif
#ifndef BLE_NOTIFY_RX
#define BLE_NOTIFY_RX       1             /* push each decoded page to the phone */
#endif
#ifndef BLE_NOTIFY_ALL_RICS
#define BLE_NOTIFY_ALL_RICS 1             /* 0 = only pages for my RIC */
#endif
#ifndef BLE_ADV_INTERVAL_MS
#define BLE_ADV_INTERVAL_MS 100
#endif
#ifndef BLE_CMD_MAX_LEN
#define BLE_CMD_MAX_LEN     220U          /* longest command line, sized for a short RFSEND */
#endif
#ifndef BLE_CMD_QUEUE_DEPTH
#define BLE_CMD_QUEUE_DEPTH 16U       /* writes arriving while a long RF command blocks the main loop; 4 dropped them */
#endif
#ifndef BLE_PREFERRED_MTU
#define BLE_PREFERRED_MTU   247           /* also set CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU */
#endif

/* --------------------- RF raw capture/replay (OOK) -------------------- */
/*
 * "Flipper-style" 433 MHz raw capture/replay, offloaded to the phone: the
 * firmware only records or replays pulse widths (microseconds, alternating
 * on/off) over BLE via pager_ook.c; most protocols are left for the phone
 * to decode. RFCAP captures, RFPLAY replays the last capture (no re-upload
 * needed), RFSEND replays a pulse list the phone sends. Builds on top of
 * POCSAG_TX_ENABLE's CC1101 wiring but needs no POCSAG TX; see
 * BLE_ALLOW_RF_RAW to gate it separately from SEND.
 */
#ifndef RF_RAW_ENABLE
#define RF_RAW_ENABLE            1
#endif
#ifndef RF_RAW_MAX_SAMPLES
#define RF_RAW_MAX_SAMPLES       1024U    /* pulse widths kept per capture (2 bytes each) */
#endif
#ifndef RF_RAW_CAPTURE_DEFAULT_MS
#define RF_RAW_CAPTURE_DEFAULT_MS 1000U
#endif
#ifndef RF_RAW_CAPTURE_MAX_MS
#define RF_RAW_CAPTURE_MAX_MS    8000U
#endif
#ifndef RF_RAW_SEND_MAX_PULSES
#define RF_RAW_SEND_MAX_PULSES   96U      /* pulses accepted directly in one RFSEND line */
#endif
#ifndef BLE_ALLOW_RF_RAW
#define BLE_ALLOW_RF_RAW         1        /* allow RFCAP / RFPLAY / RFSEND / RFSTREAM */
#endif
/* Ring-buffer depth for RFSTREAM (each slot = 4 bytes while streaming).
 * 4096 slots ≈ several seconds of a typical OOK remote. */
#ifndef RF_STREAM_BUF_SAMPLES
#define RF_STREAM_BUF_SAMPLES    4096U
#endif
/* How many samples to drain per main-loop iteration and ship over BLE. */
#ifndef RF_STREAM_CHUNK_SIZE
#define RF_STREAM_CHUNK_SIZE     64U
#endif

/* A family of fixed-code (non-rolling) protocols decoded/encoded on-device
 * (pager_rfcode.c): one short pulse T, a sync pair, then 24 data bits each
 * an on/off pair whose ratio tells 0 from 1, sent several times back to
 * back. This covers most cheap 433 MHz sockets, doorbells, PIRs and
 * garage/barrier remotes. "Princeton" (PT2262/EV1527) is the one widely
 * documented, named member; the handful of sibling ratio variants in
 * pager_rfcode.c are generic best-effort matches, not a promise of exact
 * compatibility with a specific chip. Rolling-code remotes (most car keys,
 * many newer garage openers) are out of scope on purpose. RFCAP auto-
 * decodes whatever protocol matches; RFDECODE re-checks the last capture;
 * RFCODESEND transmits a 24-bit code directly, no raw pulse list needed.
 * Anything none of these match still works via raw RFCAP/RFPLAY/RFSEND.
 */
#ifndef RF_PRINCETON_ENABLE
#define RF_PRINCETON_ENABLE          1
#endif
#ifndef RF_PRINCETON_TOLERANCE_PCT
#define RF_PRINCETON_TOLERANCE_PCT   45U  /* +/- slop allowed vs. the ideal T/3T pulse */
#endif
#ifndef RF_PRINCETON_DEFAULT_PULSE_US
#define RF_PRINCETON_DEFAULT_PULSE_US 350U
#endif
#ifndef RF_PRINCETON_DEFAULT_REPEATS
#define RF_PRINCETON_DEFAULT_REPEATS  4U
#endif
#ifndef RF_PRINCETON_MAX_REPEATS
#define RF_PRINCETON_MAX_REPEATS     50U  /* bounds the RFCODESEND encode buffer */
#endif

/* -------------------- Manchester / bi-phase OOK decode ------------------- */
#ifndef RF_MANCHESTER_ENABLE
#define RF_MANCHESTER_ENABLE         1
#endif

/* --------------------- Frequency analyzer (live RSSI) -------------------- */
/* Number of sweep bins for RFFAN / UI_FA.  128/2=64 fits the 128-px OLED. */
#ifndef FA_BINS
#define FA_BINS                      64U
#endif
/* Frequency step between adjacent bins (Hz). */
#ifndef FA_STEP_HZ
#define FA_STEP_HZ                   50000UL
#endif
/* RSSI floor and ceiling for the OLED bar chart (dBm). */
#ifndef FA_RSSI_MIN
#define FA_RSSI_MIN                  (-100)
#endif
#ifndef FA_RSSI_MAX
#define FA_RSSI_MAX                  (-20)
#endif

/* --------------------- RF remote logger (flash) ----------------------- */
/*
 * Background sniffer for the fixed-code protocols above: while RFLOG is ON
 * it repeats short listen windows (RF_LOG_WINDOW_MS each) instead of
 * POCSAG reception, decodes whatever it hears, and keeps the last
 * RF_LOG_COUNT distinct sightings in flash (NVS) -- read back any time,
 * connected or not, with RFLOGREAD. A repeat of the same code within
 * RF_LOG_DEBOUNCE_MS (a button held down, or auto-repeat) is not re-logged,
 * to limit flash writes. The UI and BLE command loop are sluggish for as
 * long as the logger runs, since each window blocks the main task; turn it
 * back off (RFLOG OFF) when done listening.
 */
#ifndef RF_LOG_ENABLE
#define RF_LOG_ENABLE            1
#endif
#ifndef RF_LOG_COUNT
#define RF_LOG_COUNT             512U     /* in-RAM dedup ring; SPIFFS rflog.csv holds unlimited */
#endif
#ifndef RF_LOG_WINDOW_MS
#define RF_LOG_WINDOW_MS         400U
#endif
#ifndef RF_LOG_DEBOUNCE_MS
#define RF_LOG_DEBOUNCE_MS       1500U
#endif
#ifndef BLE_ALLOW_RF_LOG
#define BLE_ALLOW_RF_LOG         1        /* allow RFLOG / RFLOGREAD / RFLOGCLEAR / RFLOGDUMP */
#endif

/* -------------------- Named RF remote presets ("universal remote") ---- */
/*
 * Saved named fixed-code presets stored in SPIFFS (remotes.bin).
 * REMOTE ADD <name> <proto> <hex> [T=<us>] [RPT=<n>]
 * REMOTE SEND <name> [secs]
 * REMOTE SAVE <name>  (saves last captured/decoded code)
 * REMOTE DEL <name> | REMOTE LIST | REMOTE INFO <name>
 */
#ifndef RF_REMOTE_PRESETS_MAX
#define RF_REMOTE_PRESETS_MAX   256U
#endif
#ifndef RF_REMOTE_MAX_NAME
#define RF_REMOTE_MAX_NAME      20U
#endif

/* ---- Long-run noise-filtered remote hunting (in-RAM dedup table) ---- */
/*
 * RFHUNT runs repeated short OOK windows for up to N minutes.  Every decoded
 * code is tracked in a RAM table; a code is only forwarded over BLE once it
 * has been seen at least min_hits times, so single-shot noise decodes are
 * silently dropped.  Useful for grabbing remotes from busy environments.
 */
#ifndef RF_HUNT_ENABLE
#define RF_HUNT_ENABLE          1
#endif
#ifndef RFHUNT_MAX_CODES
#define RFHUNT_MAX_CODES        512U  /* unique code slots; hunt results also saved to SPIFFS */
#endif
#ifndef RFHUNT_DEFAULT_CAP_MS
#define RFHUNT_DEFAULT_CAP_MS   400U  /* per-window capture length */
#endif

/* ---------------------- On-device script engine ----------------------- */
/*
 * Scripts are plain-text .scr files in SPIFFS (one command per line).
 * Most lines are BLE commands dispatched verbatim.  Additional keywords:
 *   DELAY <ms>              — sleep without blocking BLE
 *   LOOP [n]                — repeat n times (omit for forever)
 *   ENDLOOP
 *   IF $VAR OP val          — $PULSES / $DECODED / $CODE
 *   ELSE  /  ENDIF
 *   PRINT <text>            — send "SCRIPT: text\n" over BLE
 *   STOP                    — end script
 * Variable substitution: $PULSES $DECODED $CODE $PROTO are replaced before
 * dispatching each command line.
 */
#ifndef SCRIPT_ENABLE
#define SCRIPT_ENABLE           1
#endif
#ifndef SCRIPT_LOOP_DEPTH
#define SCRIPT_LOOP_DEPTH       4U
#endif
#ifndef SCRIPT_LINE_MAX
#define SCRIPT_LINE_MAX         128U
#endif

/* ------------- Generic CC1101 packet mode + register access ----------- */
/*
 * Everything the raw-OOK/fixed-code/logger tools above don't cover: the
 * CC1101's own hardware packet engine (FIFO, sync-word search, optional
 * CRC -- see pager_radio.c) and direct register peek/poke/strobe (see
 * pager_cc1101.c), reachable over BLE as RFPEEK/RFPOKE/RFSTROBE and
 * RFPKTCFG/RFPKTTX/RFPKTRX. This is the generic/manual tier: no framing
 * assumptions beyond what you configure, so it is also what the rfcat
 * bridge below is built on. Still no rolling-code support.
 */
#ifndef RF_PKT_ENABLE
#define RF_PKT_ENABLE            1
#endif
#ifndef BLE_ALLOW_RF_PKT
#define BLE_ALLOW_RF_PKT         1        /* allow RFPEEK/RFPOKE/RFSTROBE/RFPKT* */
#endif

/* ----------------- Fixed-code keyspace bruteforce (RFBRUTE) ----------- */
/*
 * Sequentially transmits every code in a bit range for one fixed-code
 * protocol (pager_rfcode.c / pager_brute.c) -- testing your own DIP-switch
 * garage/gate/socket remote's full keyspace. Not usable on rolling codes:
 * pager_brute_start() refuses any protocol pager_rfcode.c cannot encode.
 */
#ifndef RF_BRUTE_ENABLE
#define RF_BRUTE_ENABLE          1
#endif
#ifndef RF_BRUTE_MAX_BITS
#define RF_BRUTE_MAX_BITS        24U      /* matches PAGER_RFCODE_BITS */
#endif
#ifndef RF_BRUTE_DEFAULT_DELAY_MS
#define RF_BRUTE_DEFAULT_DELAY_MS 150U    /* pacing between codes */
#endif
#ifndef BLE_ALLOW_RF_BRUTE
#define BLE_ALLOW_RF_BRUTE       1        /* allow RFBRUTE */
#endif
/*
 * RFBRUTE DEBRUIJN mode: one continuous transmission whose every N-bit
 * window is a distinct code (a de Bruijn sequence), instead of 2^N
 * discrete framed transmissions -- see pager_rfcode.h. Needs a
 * malloc'd bit buffer (2^bits + bits bytes) and widths buffer
 * (~2x that in uint16_t), freed right after the one-shot send, so the
 * practical ceiling here is a memory/time tradeoff, not a protocol
 * one; pager_rfcode_debruijn_bits() itself allows up to 24 bits as an
 * absolute sanity ceiling, but this default keeps it fast and modest
 * on an ESP32-H2's heap.
 */
#ifndef RF_BRUTE_DEBRUIJN_MAX_BITS
#define RF_BRUTE_DEBRUIJN_MAX_BITS 14U     /* 2^14=16384-entry sequence */
#endif

/* ------------------------------ Buzzer --------------------------------- */
/* Piezo buzzer on PIN_BUZZER (pager_config.h, top), one LEDC channel.
 * Used for the incoming-page alert (alongside the existing LED flash) and
 * for the BUZZER TEST / BUZZER BEEP BLE commands. */
#ifndef BUZZER_ENABLE
#define BUZZER_ENABLE            1
#endif
#ifndef BUZZER_FREQ_HZ
#define BUZZER_FREQ_HZ           2700U     /* initial LEDC timer frequency */
#endif
#ifndef BUZZER_MAX_MS
#define BUZZER_MAX_MS            5000U     /* hard cap on any single beep */
#endif
#ifndef BUZZER_ALERT_FREQ_HZ
#define BUZZER_ALERT_FREQ_HZ     2700U     /* incoming-page alert tone */
#endif
#ifndef BUZZER_ALERT_MS
#define BUZZER_ALERT_MS          120U      /* per-chirp duration on alert */
#endif
#ifndef BUZZER_CHIRP_FREQ1_HZ
#define BUZZER_CHIRP_FREQ1_HZ    2700U
#endif
#ifndef BUZZER_CHIRP_FREQ2_HZ
#define BUZZER_CHIRP_FREQ2_HZ    3400U
#endif
#ifndef BUZZER_CHIRP_STEP_MS
#define BUZZER_CHIRP_STEP_MS     90U
#endif
#ifndef BUZZER_BUTTON_FEEDBACK_ENABLE
#define BUZZER_BUTTON_FEEDBACK_ENABLE 1   /* a short click per button press */
#endif
#ifndef BLE_ALLOW_BUZZER
#define BLE_ALLOW_BUZZER         1        /* allow BUZZER TEST/BEEP/OFF */
#endif

/* ------------------------- Music mode (NFM audio TX) ------------------ */
/*
 * pager_audio.c: narrow-band FM audio out of the CC1101 (tones, RTTTL
 * melodies, WAV/IMA-ADPCM files, live ADPCM stream from the phone) plus an
 * experimental clipped-audio RX stream. Listen on a 70 cm NFM handheld or
 * an SDR. See docs/AUDIO.md for the legal side: in most of Europe voice on
 * 433.05-434.79 MHz SRD is restricted, so LOW power (~-20 dBm, a few metres
 * to a few tens of metres) is the default, and anything more needs an
 * amateur licence (430-440 MHz) or a band where it is allowed.
 */
#ifndef AUDIO_ENABLE
#define AUDIO_ENABLE             1
#endif
#ifndef AUDIO_DEFAULT_FREQ_HZ
#define AUDIO_DEFAULT_FREQ_HZ    0UL  /* 0 = follow the global FREQ; else a fixed music/walkie frequency (e.g. 434500000 = LPD ch58, SRD voice) */
#endif
#ifndef AUDIO_DEFAULT_DEV_HZ
#define AUDIO_DEFAULT_DEV_HZ     2500U      /* 12.5 kHz NFM; 5000 = wide (25 kHz) */
#endif
#ifndef AUDIO_MAX_S
#define AUDIO_MAX_S              900U       /* hard auto-stop per session */
#endif
#ifndef BLE_ALLOW_AUDIO
#define BLE_ALLOW_AUDIO          1
#endif

/* ------------------------- RF test-signal generator -------------------- */
/*
 * RFTESTSIG: short, bounded reference waveforms (a steady tone, a swept
 * tone, a pseudo-random burst pattern) for checking YOUR OWN SDR
 * receiver's AGC/waterfall/demodulator against signal shapes commonly
 * associated with RF jamming -- NOT a jamming tool. It only ever runs a
 * single bounded burst (RF_TESTSIG_MAX_S seconds, hard-capped below
 * regardless of what's asked for) with a mandatory cooldown between runs,
 * and only after the caller types the literal CONFIRM token, printing a
 * disclaimer every time. There is no "leave it on" mode.
 *
 * Transmitting significant RF energy -- at any power, on any pattern --
 * is subject to your local spectrum/telecom regulator's rules (e.g. FCC
 * Part 15 in the US) wherever you operate this hardware, and those rules
 * are yours to know and follow, not this project's to enforce. This
 * feature exists for testing receive equipment you own, with a
 * transmitter you own, where you are legally allowed to transmit; it is
 * not a substitute for understanding those rules, and it must never be
 * aimed at interfering with anyone else's equipment or communications.
 * Built in by default at this project owner's explicit request; the
 * runtime safety rails above (CONFIRM token, hard-capped duration,
 * cooldown, disclaimer every run) are unconditional and stay in effect
 * regardless of this build flag. Building it OUT entirely is still the
 * safer choice for anyone redistributing this firmware to someone else's
 * hardware, where that acknowledgment of responsibility can't be assumed.
 */
#ifndef RF_TESTSIG_ENABLE
#define RF_TESTSIG_ENABLE        1
#endif
#ifndef RF_TESTSIG_MAX_S
#define RF_TESTSIG_MAX_S         60U        /* hard cap per burst */
#endif
#ifndef RF_TESTSIG_COOLDOWN_MS
#define RF_TESTSIG_COOLDOWN_MS   50U     /* min gap between bursts */
#endif
#ifndef RF_TESTSIG_CHIRP_SPAN_HZ
#define RF_TESTSIG_CHIRP_SPAN_HZ 200000U    /* +-100kHz sweep around freq */
#endif
#ifndef RF_TESTSIG_CHIRP_STEPS
#define RF_TESTSIG_CHIRP_STEPS   20U
#endif
#ifndef BLE_ALLOW_RF_TESTSIG
#define BLE_ALLOW_RF_TESTSIG     1
#endif

/* --------------------- rfcat-compatible serial bridge ----------------- */
/*
 * See pager_rfcat.h for the framing and tools/rfcat_serial_shim.py for
 * the Python side. Rides the same native USB-Serial/JTAG link as the
 * console/idf.py monitor -- no second UART, no extra wiring, just the one
 * USB cable already used to flash and monitor this board. Off at first
 * boot; toggle at runtime with "RFCAT ON|OFF|STATUS" (menu or BLE).
 *
 * Trade-off of sharing the console link instead of a dedicated UART:
 * while RFCAT is ON, ESP_LOG output on that same link is turned down
 * (RFCAT_LOG_LEVEL) so plain-text log lines don't land inside a binary
 * frame; idf.py monitor will go quiet for as long as the bridge runs.
 * The frame format's 0xAA 0x55 preamble + checksum (pager_rfcat.h) is
 * also deliberately resynchronizing, so any text that still slips through
 * is dropped as a bad frame rather than misread. Light sleep is blocked
 * while RFCAT is on, same as it already is for an active BLE connection.
 */
#ifndef RFCAT_ENABLE
#define RFCAT_ENABLE             1
#endif
/* Left OFF at first boot (unlike the other defaults here): the bridge
 * itself (RFCAT_ENABLE) is built in by default, but tools/rfcat_serial_shim.py
 * already sends "RFCAT ON" itself when it connects, so defaulting this to
 * 1 too would just turn the console's logging down from the moment the
 * device boots, before any shim or BLE client ever asks for it. */
#ifndef RFCAT_DEFAULT_ENABLE
#define RFCAT_DEFAULT_ENABLE     0        /* [NVS] */
#endif
#ifndef RFCAT_LOG_LEVEL
#define RFCAT_LOG_LEVEL          ESP_LOG_WARN /* log level while the bridge is active */
#endif
#ifndef BLE_ALLOW_RFCAT
#define BLE_ALLOW_RFCAT          1        /* allow the RFCAT ON|OFF|STATUS command */
#endif

/* -------------------- OOK binary flash recording --------------------- */
/*
 * Long, continuous OOK recording directly to SPIFFS.  RFREC START/STOP
 * drives the same streaming ring buffer as RFSTREAM but drains it into a
 * compact binary .ook file: 8-byte header (magic "OOK\x01" + freq_hz) then
 * raw uint16_t pulse widths.  ~3× smaller than Flipper .sub ASCII.
 * After stopping, RFLOAD <name> loads the file into the replay buffer so
 * RFPLAY / RFDECODE / RFSAVE all work on the recorded data.
 * RFSTREAM and RFREC are mutually exclusive (they share the ISR ring).
 */
#ifndef RF_REC_ENABLE
#define RF_REC_ENABLE   1
#endif

/* ----------------------------- Receiver ------------------------------ */
#define SAMPLE_TIMER_HZ     1000000UL
#ifndef SAMPLE_PERIOD_TICKS
#define SAMPLE_PERIOD_TICKS 52UL
#endif
#define SAMPLE_RATE_HZ      (SAMPLE_TIMER_HZ / SAMPLE_PERIOD_TICKS)
#define SAMPLE_BUF_SIZE     16384U        /* must be a power of two */
#define SAMPLE_BUF_MASK     (SAMPLE_BUF_SIZE - 1U)
#define SPI_TRANSFER_CHUNK  64U
#ifndef HISTORY_COUNT
#define HISTORY_COUNT       100           /* in-RAM browsable ring; SPIFFS pager.csv holds unlimited */
#endif
#define MESSAGE_SIZE        160
