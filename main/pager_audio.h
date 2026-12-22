#pragma once

/*
 * "Music mode": narrow-band FM audio out of the CC1101.
 *
 * The CC1101 has no analog FM input, but in asynchronous 2-FSK mode its
 * carrier sits at +DEV while GDO0 is high and -DEV while it is low. Driving
 * GDO0 with the ESP32-H2's sigma-delta (PDM) peripheral at ~500 kHz makes
 * the *average* carrier offset follow the PDM density. Any NFM receiver's
 * IF filter removes the 500 kHz switching sidebands, so what's left is
 * ordinary FM whose instantaneous deviation tracks the audio sample:
 *
 *     audio sample (8 kHz, gptimer ISR) -> SDM density -> GDO0 -> 2-FSK
 *
 * Listen with a 70 cm handheld (e.g. any UV-5R-class radio) in NFM, or an
 * SDR in NFM/12.5 kHz mode, tuned to the same frequency. It is NOT audible
 * on a broadcast FM radio: the CC1101 cannot tune 88-108 MHz (its bands are
 * 300-348, 387-464 and 779-928 MHz).
 *
 * Sources: a test tone, an RTTTL melody (built-in or a .rtttl/.txt file), or
 * a PCM file on SPIFFS (.wav 8/16-bit mono/stereo 4-16 kHz, or raw .u8 =
 * unsigned 8-bit mono 8 kHz). An optional CTCSS sub-tone can be mixed in so
 * radios with tone squelch open.
 *
 * The module only touches the radio between start and stop; the caller is
 * responsible for pausing its own receiver first (main.c: rf_raw_begin/end).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "esp_err.h"
#include "pager_config.h"

#if AUDIO_ENABLE

typedef enum {
    PAGER_AUDIO_PWR_LOW = 0,  /* ~-20 dBm: same room / garden */
    PAGER_AUDIO_PWR_MID,      /* ~0 dBm   */
    PAGER_AUDIO_PWR_HIGH,     /* ~+10 dBm: needs a licence or SRD compliance */
    PAGER_AUDIO_PWR_COUNT
} pager_audio_power_t;

/* Audio modes (stream sample rate / PDM rate / pre-emphasis):
 *  NFM  : 8 kHz,  12.5 kHz channel, +-2.5 kHz dev, ~3 kHz audio (handhelds)
 *  WIDE : 16 kHz, 25 kHz channel,   +-5 kHz dev,   ~6 kHz audio (SDR / wide RX)
 *  WFM  : 32 kHz, ~180 kHz wide,    +-75 kHz dev,  ~15 kHz audio, 1 MHz PDM.
 *         Amateur / shielded-bench use only (never fits SRD). */
typedef enum {
    PAGER_AUDIO_MODE_NFM = 0,
    PAGER_AUDIO_MODE_WIDE,
    PAGER_AUDIO_MODE_WFM,
    PAGER_AUDIO_MODE_COUNT
} pager_audio_mode_t;

typedef struct {
    uint32_t freq_hz;        /* carrier frequency                     */
    uint32_t deviation_hz;   /* peak FM deviation (2500 = 12.5 kHz NFM) */
    pager_audio_power_t power;
    uint32_t ctcss_dhz;      /* CTCSS tone in 0.1 Hz (885 = 88.5 Hz), 0 = off */
    uint32_t max_s;          /* auto-stop after this many seconds     */
    pager_audio_mode_t mode; /* stream rate / PDM rate, see above     */
} pager_audio_cfg_t;

const char *pager_audio_mode_name(pager_audio_mode_t m);
uint32_t pager_audio_mode_rate(pager_audio_mode_t m);      /* stream sample rate */
uint32_t pager_audio_mode_default_dev(pager_audio_mode_t m);
uint32_t pager_audio_mode_audio_bw(pager_audio_mode_t m);  /* top audio frequency */
/* Stream jitter buffer: fill in ms and underrun count (for pacing). */
uint32_t pager_audio_stream_fill_ms(void);
uint32_t pager_audio_stream_underruns(void);
bool pager_audio_streaming(void);
uint32_t pager_audio_rate(void);

/* Key the carrier (silent) and start the sample engine. */
esp_err_t pager_audio_start(gpio_num_t data_gpio, const pager_audio_cfg_t *cfg);
/* Stop everything and leave the CC1101 idle (caller restores RX). */
void pager_audio_stop(void);
bool pager_audio_active(void);

/* Sources. Each replaces whatever is currently playing. */
/* Live stream from the phone: IMA-ADPCM frames on the BLE audio-in
 * characteristic (format in docs/AUDIO.md). Buffers ~200 ms, then plays. */
void pager_audio_stream_begin(void);
/* Feed one BLE frame (called from the NimBLE host task). */
void pager_audio_stream_push(const uint8_t *frame, size_t len);
void pager_audio_tone(uint32_t hz);                 /* 0 = silent carrier */
bool pager_audio_play_rtttl(const char *rtttl);     /* copied internally */
bool pager_audio_play_file(const char *path);       /* .wav / .u8 / .rtttl */
void pager_audio_silence(void);

/*
 * Experimental audio RX: CC1101 in async 2-FSK RX, GDO0 (the FSK slicer,
 * i.e. the *sign* of the instantaneous frequency offset) sampled at 16 kHz,
 * packed 8 samples/byte MSB-first and notified on audio-out. That is
 * "infinitely clipped" audio: speech on a strong NFM signal stays mostly
 * intelligible, music sounds like a fuzz pedal. The phone low-passes it.
 */
esp_err_t pager_audio_rx_start(gpio_num_t data_gpio, uint32_t freq_hz, uint32_t deviation_hz);
bool pager_audio_rx_active(void);
#define PAGER_AUDIO_RX_RATE 16000U

/* Call every main-loop tick: steps melodies, refills PCM, enforces max_s.
 * Returns false once playback has ended on its own (stop was called). */
bool pager_audio_service(void);

/* One-line state for STATUS lines and the OLED, e.g. "MELODY 12/40". */
const char *pager_audio_status(void);

/* Built-in public-domain melodies (RTTTL). */
unsigned    pager_audio_tune_count(void);
const char *pager_audio_tune_name(unsigned idx);
const char *pager_audio_tune(unsigned idx);

const char *pager_audio_power_name(pager_audio_power_t p);

#endif /* AUDIO_ENABLE */
