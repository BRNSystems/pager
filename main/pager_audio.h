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
#include "pager_cc1101.h"

#if AUDIO_ENABLE

/* TX power is global (pager_txpower_*, TXPOWER command): see pager_cc1101.h. */
typedef pager_txpower_t pager_audio_power_t;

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
uint32_t pager_audio_stream_buf_ms(void);
uint32_t pager_audio_isr_hz(void);            /* measured sample rate (call twice >= 0.2 s apart) */   /* jitter-buffer capacity */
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
/* Stream frame format for the next stream_begin(): false = self-contained
 * IMA-ADPCM blocks (4 bit, default), true = raw signed 8-bit PCM (2x the
 * data, no ADPCM artefacts; the PDM path is 8-bit anyway, so this is the
 * best the transmitter can do). */
void pager_audio_stream_format(bool pcm8);
bool pager_audio_stream_is_pcm8(void);
/* RX squelch: audio is only sent while RSSI >= threshold (3 dB hysteresis).
 * PAGER_AUDIO_SQL_OFF = always open. */
#define PAGER_AUDIO_SQL_OFF (-200)
#define PAGER_AUDIO_SQL_AUTO 0          /* open 10 dB above the learned noise floor */
void pager_audio_rx_squelch(int dbm);
int pager_audio_rx_squelch_get(void);
/* Last RX readings: RSSI, frequency offset of the received carrier (Hz,
 * from FREQEST while the squelch is open), squelch state. */
void pager_audio_rx_signal(int *rssi_dbm, int *offset_hz, bool *open);
int pager_audio_rx_floor(void);
/* Share of 1s from the slicer while the squelch is open (last second).
 * ~50 = signal centred; near 0 or 100 = carrier is off-frequency. */
int pager_audio_rx_duty(void);
/* Slicer oversampling (16-128 kHz, default 32 k; 64 k+ is CPU-heavy) and the CC1101 data-rate
 * setting used in RX (affects the demodulator's post-filter; default 100 kBd).
 * Both apply at the next AUDIO RX. */
void pager_audio_rx_oversample(uint32_t hz);
uint32_t pager_audio_rx_oversample_get(void);
void pager_audio_rx_drate(uint32_t baud);
uint32_t pager_audio_rx_drate_get(void);
/* EXPERIMENTAL: the piezo buzzer as a speaker (2nd SDM channel, PDM; the
 * piezo is the low-pass filter: loud near its ~2.7 kHz resonance, tinny,
 * but intelligible). RX = hear AUDIO RX on the pager itself (squelched),
 * TX = monitor what is being transmitted. Applies from the next start. */
typedef enum { PAGER_SPK_OFF = 0, PAGER_SPK_RX = 1, PAGER_SPK_TX = 2, PAGER_SPK_BOTH = 3 } pager_spk_t;
void pager_audio_speaker(pager_spk_t mode, int volume /* 1-4, 0 = keep */);
pager_spk_t pager_audio_speaker_mode(void);
int pager_audio_speaker_volume(void);
/* LOCAL: tones/files/streams play on the buzzer only; the radio stays off
 * (no RF, so no SRD limits apply). Applies from the next start. */
void pager_audio_local(bool on);
/* RX autotune: the CC1101 FOC runs only while the squelch is open; when it
 * closes, the measured offset is folded into FSCTRL0 (1.59 kHz steps, max
 * +-24 kHz) so the next transmission starts centred. Off by default (user reports: worse on voice). */
void pager_audio_rx_autotune(bool on);
bool pager_audio_rx_autotune_get(void);
int pager_audio_rx_trim_hz(void);
uint32_t pager_audio_rx_freq(void);
/* RSSI sweep of +-span around the RX frequency (RX must be running); on a
 * carrier >= floor+6 dB, retunes there and returns ESP_OK. Blocks ~0.4 s. */
int pager_audio_rx_scan_median(void);
uint32_t pager_audio_rx_scan_coarse(void);
int pager_audio_rx_scan_fine(void);
esp_err_t pager_audio_rx_scan(uint32_t span_hz, uint32_t step_hz, uint32_t *peak_hz, int *peak_dbm);
bool pager_audio_local_get(void);
/* CC1101 frequency-offset compensation during audio RX. Off by default: on
 * an empty channel the loop drifts to its +-14 kHz stop, and a narrow FM
 * signal then sits off the slicer centre (noise only). */
void pager_audio_rx_afc(bool on);
bool pager_audio_rx_afc_get(void);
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
#define PAGER_AUDIO_RX_RATE 8000U       /* PCM8 output rate of AUDIO RX */

/* Call every main-loop tick: steps melodies, refills PCM, enforces max_s.
 * Returns false once playback has ended on its own (stop was called). */
bool pager_audio_service(void);

/* One-line state for STATUS lines and the OLED, e.g. "MELODY 12/40". */
const char *pager_audio_status(void);

/* Built-in public-domain melodies (RTTTL). */
unsigned    pager_audio_tune_count(void);
const char *pager_audio_tune_name(unsigned idx);
const char *pager_audio_tune(unsigned idx);



#endif /* AUDIO_ENABLE */
