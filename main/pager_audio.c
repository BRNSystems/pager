/* NFM "music mode" over the CC1101 -- see pager_audio.h for the theory. */
#include "pager_audio.h"

#if AUDIO_ENABLE

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "driver/gptimer.h"
#include "driver/sdm.h"
#include "hal/sdm_ll.h"
#include "soc/gpio_struct.h"
#include "soc/gpio_sig_map.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pager_cc1101.h"
#include "pager_ble.h"
#include "pager_config.h"
#if BUZZER_ENABLE
#include "pager_buzzer.h"
#endif

static const char *TAG = "audio";

/* Per mode: PDM bit rate on GDO0, CC1101 data rate (it samples GDO0 at 8x
 * this), stream rate, jitter ring (power of two, 8-bit samples), audio
 * bandwidth and pre-emphasis (tenths: y = x - k/10 * x[-1]). */
typedef struct {
    const char *name;
    uint32_t sdm_hz, drate, rate, ring, dev, audio_bw;
    int32_t pre_k;
} mode_info_t;
static const mode_info_t k_modes[PAGER_AUDIO_MODE_COUNT] = {
    /* SDM rate: the CC1101 hops +-dev at the PDM rate, which leaves a faint
     * noise pedestal ~+-fs/2 wide around the carrier; its level falls with
     * fs^3, so 1 MHz (as WFM) is ~9 dB cleaner than the old 500 kHz. */
    [PAGER_AUDIO_MODE_NFM]  = { "NFM",  1000000U, 500000U,  8000U,  4096U,  2500U,  3000U, 6 },
    [PAGER_AUDIO_MODE_WIDE] = { "WIDE", 1000000U, 500000U, 16000U,  8192U,  5000U,  6000U, 6 },
    [PAGER_AUDIO_MODE_WFM]  = { "WFM", 1000000U, 500000U, 32000U, 16384U, 75000U, 15000U, 5 },
};
/* 8 MHz divides both possible timer sources (32 MHz XTAL / 48 MHz PLL) and
 * gives <0.05 % rate error for 8/11.025/16/22.05/32 kHz. The old 1 MHz made
 * 16 kHz run at 16.13 kHz: wrong pitch and a slowly draining stream. */
#define AUDIO_TIMER_HZ      8000000U
#define AUDIO_RATE_MAX      32000U
static uint32_t s_ring_size = 4096U, s_ring_mask = 4095U;
#define AUDIO_RING_SIZE     s_ring_size
#define AUDIO_RING_MASK     s_ring_mask
#define AUDIO_TONE_AMP      110       /* of 127: leaves headroom for CTCSS */
#define AUDIO_MAX_NOTES     256U


typedef enum { SRC_SILENT, SRC_TONE, SRC_MELODY, SRC_PCM, SRC_STREAM, SRC_RX } audio_src_t;

/* ---- ISR-shared state ---- */
static int8_t s_sine[64];
static volatile audio_src_t s_src;
static volatile uint32_t s_phase, s_step;
static volatile uint32_t s_ctcss_phase, s_ctcss_step;
static int8_t *s_ring;                    /* heap, only while active */
static volatile uint32_t s_wr, s_rd;
static sdm_channel_handle_t s_sdm;
/* Hardware channel numbers, so the sample ISR can write the duty register
 * directly: sdm_channel_set_pulse_density() takes a spinlock and does atomic
 * FSM checks on every call, which at 32 kHz (x2 with the buzzer) made the
 * ISR miss every other alarm = WFM played at half speed. -1 = use driver. */
static int s_sdm_ch = -1, s_spk_ch = -1;

static int sdm_hw_channel(gpio_num_t gpio)
{
    int ch = (int)GPIO.func_out_sel_cfg[gpio].out_sel - GPIO_SD0_OUT_IDX;
    return ch >= 0 && ch < 4 ? ch : -1;
}

static inline void IRAM_ATTR sdm_put(sdm_channel_handle_t h, int ch, int8_t d)
{
    if (ch >= 0) sdm_ll_set_pulse_density(&SDM, ch, d);
    else sdm_channel_set_pulse_density(h, d);
}
static sdm_channel_handle_t s_spk;          /* buzzer-as-speaker, or NULL */
static pager_spk_t s_spk_mode = PAGER_SPK_OFF;
static int s_spk_vol = 3;                    /* 1..4 */
static volatile bool s_spk_rx_open;          /* squelch mirror for the ISR */
static bool s_local;                         /* buzzer only, radio off */
static bool s_autotune = false;          /* hurts more than it helps on voice */
static int s_trim;                           /* FSCTRL0 steps from base */
static int8_t s_off_base;
static uint32_t s_rx_freq;
static int s_scan_median;
static uint32_t s_scan_coarse;
static int s_scan_fine_hz;
uint32_t pager_audio_rx_scan_coarse(void) { return s_scan_coarse; }
int pager_audio_rx_scan_fine(void) { return s_scan_fine_hz; }
int pager_audio_rx_scan_median(void) { return s_scan_median; }
#define TRIM_STEP_HZ 1587                    /* 26 MHz / 2^14 */
#define TRIM_MAX 15                          /* +-24 kHz */
static bool s_foc_on;                        /* FOC currently enabled in the chip */
static bool s_ofs_valid;
static int64_t s_meas_until;
static int32_t s_meas_sum, s_meas_cnt;

static int read_freqest_hz(void)
{
    return (int)((int64_t)(int8_t)cc_read_status(0x32) * 26000000 / 16384);
}

/* Switch the hardware FOC on/off and restart RX so it starts from zero. */
static void rx_set_foc(bool on)
{
    s_foc_on = on;
    cc_strobe(CC1101_STROBE_SIDLE);
    cc_write(0x0C, (uint8_t)(int8_t)(s_off_base + s_trim));
    cc_write(0x19, on ? 0x16 : 0x14);
    cc_strobe(CC1101_STROBE_SRX);
}
void pager_audio_rx_autotune(bool on) { s_autotune = on; }
bool pager_audio_rx_autotune_get(void) { return s_autotune; }
int pager_audio_rx_trim_hz(void) { return s_trim * TRIM_STEP_HZ; }
uint32_t pager_audio_rx_freq(void) { return s_rx_freq; }

void pager_audio_local(bool on) { s_local = on; }
bool pager_audio_local_get(void) { return s_local; }
void pager_audio_speaker(pager_spk_t m, int vol)
{
    s_spk_mode = m;
    if (vol >= 1 && vol <= 4) s_spk_vol = vol;
}
pager_spk_t pager_audio_speaker_mode(void) { return s_spk_mode; }
int pager_audio_speaker_volume(void) { return s_spk_vol; }

static void spk_open(bool rx)
{
#if BUZZER_ENABLE
    if (s_spk || (!(s_spk_mode & (rx ? PAGER_SPK_RX : PAGER_SPK_TX)) && !(s_local && !rx))) return;
    pager_buzzer_release();
    sdm_config_t sc = { .gpio_num = PIN_BUZZER, .clk_src = SDM_CLK_SRC_DEFAULT, .sample_rate_hz = 1000000U };
    if (sdm_new_channel(&sc, &s_spk) != ESP_OK) { s_spk = NULL; pager_buzzer_reclaim(); return; }
    sdm_channel_enable(s_spk);
    sdm_channel_set_pulse_density(s_spk, 0);
    s_spk_ch = sdm_hw_channel(PIN_BUZZER);
#else
    (void)rx;
#endif
}

static void spk_close(void)
{
#if BUZZER_ENABLE
    if (!s_spk) return;
    sdm_channel_handle_t h = s_spk;
    s_spk = NULL;
    s_spk_ch = -1;
    sdm_channel_disable(h);
    sdm_del_channel(h);
    pager_buzzer_reclaim();
#endif
}
static volatile bool s_buffering;           /* stream: wait for prefill */
static gpio_num_t s_isr_gpio;
static uint8_t *s_rx_ring;                  /* RX: packed 1-bit samples (aliases s_ring) */
#define AUDIO_RX_RING_SIZE 4096U          /* 8-bit samples: 0.5 s at 8 kHz */
#define RX_OUT_RATE 8000U                  /* PCM8 to the phone */
static volatile uint32_t s_rx_wr, s_rx_rd;
static uint32_t s_rx_acc, s_rx_bits;
/* RX: slicer oversampled at s_rx_os Hz, CIC2-decimated to 8 kHz PCM8 (the
 * old 16 kHz 1-bit stream folded all noise above 8 kHz into the voice band). */
static uint32_t s_rx_os = 32000U, s_rx_dec = 4U;   /* 64 k+ starves the CPU next to BLE */
static uint32_t s_cic_i1, s_cic_i2, s_cic_c1p, s_cic_i2p;
static int32_t s_spk_de;                     /* buzzer de-emphasis state */
static uint32_t s_rx_drate = 100000U;
void pager_audio_rx_oversample(uint32_t hz)
{
    if (hz < 16000U) hz = 16000U;
    if (hz > 128000U) hz = 128000U;
    s_rx_dec = hz / RX_OUT_RATE;
    s_rx_os = s_rx_dec * RX_OUT_RATE;
}
uint32_t pager_audio_rx_oversample_get(void) { return s_rx_os; }
void pager_audio_rx_drate(uint32_t baud) { s_rx_drate = baud < 1000U ? 1000U : baud > 500000U ? 500000U : baud; }
uint32_t pager_audio_rx_drate_get(void) { return s_rx_drate; }
static volatile uint32_t s_underruns, s_stream_frames;
static volatile uint32_t s_prefill;         /* samples to buffer before playing */
static volatile int32_t s_last;             /* last sample, faded out on underrun */
static int32_t s_pre_k = 6;
#define AUDIO_PREFILL_MS      200U          /* first start */
#define AUDIO_REBUFFER_STEP   50U           /* +50 ms after every underrun */
#define AUDIO_PREFILL_MAX_MS  400U

/* ---- task-side state ---- */
static gptimer_handle_t s_timer;
static bool s_active;
static gpio_num_t s_gpio = GPIO_NUM_NC;
static pager_audio_cfg_t s_cfg;
static uint32_t s_rate = 8000U;
static int64_t s_started_us;
static char s_status[40] = "OFF";
static int s_sql_dbm = PAGER_AUDIO_SQL_AUTO;
static bool s_rx_afc;
static int32_t s_floor_x10 = -1000;     /* learned noise floor, 0.1 dB */
static int64_t s_floor_us, s_sql_hang_us;
static int32_t s_rssi_x10 = -1000;      /* smoothed RSSI, 0.1 dB */
static uint32_t s_ones, s_bits_seen;    /* slicer duty while open */
static int s_duty_pct = 50;
int pager_audio_rx_duty(void) { return s_duty_pct; }
void pager_audio_rx_afc(bool on) { s_rx_afc = on; }
bool pager_audio_rx_afc_get(void) { return s_rx_afc; }
int pager_audio_rx_floor(void) { return (int)(s_floor_x10 / 10); }
static bool s_sql_open;
static int s_rx_rssi = -130, s_rx_ofs_hz;
void pager_audio_rx_squelch(int dbm) { s_sql_dbm = dbm; }
int pager_audio_rx_squelch_get(void) { return s_sql_dbm; }
void pager_audio_rx_signal(int *rssi_dbm, int *offset_hz, bool *open)
{
    if (rssi_dbm) *rssi_dbm = s_rx_rssi;
    if (offset_hz) *offset_hz = s_rx_ofs_hz;
    if (open) *open = s_sql_open;
}

typedef struct { uint16_t hz; uint16_t ms; } note_t;
static note_t *s_notes;                   /* heap, only while active */
#define AUDIO_SCRATCH_SIZE 2048U
static uint8_t *s_scratch;                /* rtttl text / ADPCM block */
static unsigned s_note_count, s_note_idx;
static int64_t s_note_end_us, s_gap_at_us;

static FILE *s_file;
static uint8_t s_file_bits = 8, s_file_channels = 1;
static bool s_file_adpcm;
static uint16_t s_file_block = 256;
static uint32_t s_file_left;      /* data bytes still to read */
static int32_t s_pre_prev;        /* pre-emphasis state */

/* Saved CC1101 registers, restored on stop. */
static const uint8_t k_saved_regs[] = { 0x02, 0x08, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x15, 0x19, 0x22 };
static uint8_t s_saved[sizeof(k_saved_regs)];

static bool buffers_alloc(uint32_t ring)
{
    if (s_ring && s_ring_size != ring) { free(s_ring); s_ring = NULL; }
    /* Big rings may not fit next to BLE: halve until one does (>= 4 KB). */
    while (!s_ring && ring >= 4096U) {
        s_ring = malloc(ring);
        if (!s_ring) ring /= 2U;
    }
    if (s_ring) { s_ring_size = ring; s_ring_mask = ring - 1U; }
    if (!s_notes) s_notes = malloc(sizeof(note_t) * AUDIO_MAX_NOTES);
    if (!s_scratch) s_scratch = malloc(AUDIO_SCRATCH_SIZE);
    s_rx_ring = (uint8_t *)s_ring;
    return s_ring && s_notes && s_scratch;
}

static void buffers_free(void)
{
    free(s_ring); free(s_notes); free(s_scratch);
    s_ring = NULL; s_notes = NULL; s_scratch = NULL; s_rx_ring = NULL;
}

static inline uint32_t phase_step(uint32_t centi_hz)
{
    /* step = f * 2^32 / rate, f given in 0.01 Hz */
    return (uint32_t)(((uint64_t)centi_hz << 32) / ((uint64_t)s_rate * 100U));
}

static volatile uint32_t s_isr_count;
static uint32_t s_isr_last_count, s_isr_hz;
static int64_t s_isr_last_us;
uint32_t pager_audio_isr_hz(void)
{
    /* measured sample-ISR rate; compare with the mode's rate (half = missed alarms) */
    int64_t now = esp_timer_get_time();
    if (now - s_isr_last_us >= 200000) {
        uint32_t c = s_isr_count;
        if (s_isr_last_us) s_isr_hz = (uint32_t)((uint64_t)(c - s_isr_last_count) * 1000000ULL / (uint64_t)(now - s_isr_last_us));
        s_isr_last_count = c; s_isr_last_us = now;
    }
    return s_active ? s_isr_hz : 0U;
}

static bool IRAM_ATTR on_sample(gptimer_handle_t timer, const gptimer_alarm_event_data_t *edata, void *ctx)
{
    (void)timer; (void)edata; (void)ctx;
    s_isr_count++;
    int32_t v = 0;
    audio_src_t src = s_src;
    if (src == SRC_RX) {
        uint32_t bit = (uint32_t)gpio_get_level(s_isr_gpio);
        s_cic_i1 += bit;                     /* CIC order 2: integrators... */
        s_cic_i2 += s_cic_i1;
        if (++s_rx_bits >= s_rx_dec) {       /* ...combs at the output rate */
            s_rx_bits = 0;
            uint32_t c1 = s_cic_i2 - s_cic_i2p; s_cic_i2p = s_cic_i2;
            uint32_t c2 = c1 - s_cic_c1p;       s_cic_c1p = c1;
            int32_t full = (int32_t)(s_rx_dec * s_rx_dec);          /* c2 in 0..dec^2 */
            int32_t v = ((int32_t)c2 * 2 - full) * 128 / full;
            if (v > 127) v = 127;
            if (v < -128) v = -128;
            if (s_rx_wr - s_rx_rd < AUDIO_RX_RING_SIZE)
                s_rx_ring[s_rx_wr++ % AUDIO_RX_RING_SIZE] = (uint8_t)(int8_t)v;
            if (s_spk) {
                s_spk_de += (v * 256 - s_spk_de) >> 3;              /* ~1 ms de-emphasis */
                int32_t o = s_spk_rx_open ? (s_spk_de >> 8) * 3 * s_spk_vol / 4 : 0;
                if (o > 127) o = 127;
                if (o < -128) o = -128;
                sdm_put(s_spk, s_spk_ch, (int8_t)o);
            }
        }
        return false;
    }
    if (src == SRC_STREAM) {
        uint32_t fill = s_wr - s_rd;
        if (s_buffering && fill >= s_prefill)
            s_buffering = false;
        if (!s_buffering && fill) {
            v = s_ring[s_rd & AUDIO_RING_MASK];
            s_rd++;
            s_last = v;
        } else {
            if (!s_buffering) {              /* underrun: re-buffer a bit more */
                s_buffering = true;
                s_underruns++;
                uint32_t step = s_rate * AUDIO_REBUFFER_STEP / 1000U;
                uint32_t cap = s_rate * AUDIO_PREFILL_MAX_MS / 1000U;
                if (cap > s_ring_size / 2U) cap = s_ring_size / 2U;   /* long refills sound like slow-downs */
                s_prefill = s_prefill + step > cap ? cap : s_prefill + step;
            }
            s_last = (s_last * 15) / 16;     /* fade instead of a click */
            v = s_last;
        }
    } else if ((src == SRC_TONE || src == SRC_MELODY) && s_step) {
        s_phase += s_step;
        v = (s_sine[s_phase >> 26] * AUDIO_TONE_AMP) / 127;
    } else if (src == SRC_PCM && s_rd != s_wr) {
        v = s_ring[s_rd & AUDIO_RING_MASK];
        s_rd++;
    }
    if (s_ctcss_step) {
        s_ctcss_phase += s_ctcss_step;
        v = (v * 85) / 100 + (s_sine[s_ctcss_phase >> 26] * 15) / 100;
    }
    if (v > 127) v = 127;
    if (v < -128) v = -128;
    if (s_sdm) sdm_put(s_sdm, s_sdm_ch, (int8_t)v);
    if (s_spk) sdm_put(s_spk, s_spk_ch, (int8_t)((v * s_spk_vol) / 4));
    return false;
}

static void set_rate(uint32_t rate)
{
    if (rate < 4000U) rate = 4000U;
    if (rate > AUDIO_RATE_MAX) rate = AUDIO_RATE_MAX;
    s_rate = rate;
    gptimer_alarm_config_t alarm = {
        .alarm_count = (AUDIO_TIMER_HZ + rate / 2U) / rate,
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };
    gptimer_set_alarm_action(s_timer, &alarm);
    s_ctcss_step = s_cfg.ctcss_dhz ? phase_step(s_cfg.ctcss_dhz * 10U) : 0U;
}

static void close_file(void)
{
    if (s_file) {
        fclose(s_file);
        s_file = NULL;
    }
    s_file_left = 0;
}

void pager_audio_silence(void)
{
    s_src = SRC_SILENT;
    s_step = 0;
    close_file();
    s_note_count = s_note_idx = 0;
    s_rd = s_wr;
    if (s_active)
        strlcpy(s_status, s_local ? "LOCAL" : "CARRIER", sizeof(s_status));
}

esp_err_t pager_audio_start(gpio_num_t data_gpio, const pager_audio_cfg_t *cfg)
{
    if (!cfg || !cfg->freq_hz)
        return ESP_ERR_INVALID_ARG;
    if (s_active)
        pager_audio_stop();

    for (unsigned i = 0; i < 64U; i++)
        s_sine[i] = (int8_t)lrintf(127.0f * sinf((float)i * 2.0f * (float)M_PI / 64.0f));

    pager_audio_mode_t mode = cfg->mode < PAGER_AUDIO_MODE_COUNT ? cfg->mode : PAGER_AUDIO_MODE_NFM;
    if (!buffers_alloc(k_modes[mode].ring)) {
        buffers_free();
        return ESP_ERR_NO_MEM;
    }
    s_cfg = *cfg;
    s_cfg.mode = mode;
    s_pre_k = k_modes[mode].pre_k;
    if (!s_cfg.deviation_hz) s_cfg.deviation_hz = AUDIO_DEFAULT_DEV_HZ;
    if (!s_cfg.max_s || s_cfg.max_s > AUDIO_MAX_S) s_cfg.max_s = AUDIO_MAX_S;
    s_gpio = data_gpio;

    for (size_t i = 0; i < sizeof(k_saved_regs); i++)
        s_saved[i] = pager_cc1101_read_reg(k_saved_regs[i]);

    esp_err_t err = ESP_OK;
    if (s_local) {                            /* buzzer only: leave the radio idle */
        spk_open(false);
        if (!s_spk) err = ESP_ERR_NOT_SUPPORTED;
        goto timer;
    }
    /* Radio: async serial 2-FSK, fast data-rate so GDO0 is oversampled. */
    cc_strobe(CC1101_STROBE_SIDLE);
    cc1101_set_frequency(s_cfg.freq_hz);
    cc_write(0x08, 0x32);                     /* PKTCTRL0: async serial, infinite */
    cc1101_configure_modem(CC1101_MOD_2FSK, k_modes[mode].drate, 812000U, s_cfg.deviation_hz);
    cc_write(0x22, 0x10);                     /* FREND0: FSK uses PATABLE[0] */
    uint8_t pa[8] = { pager_txpower_pa_byte(s_cfg.freq_hz) };   /* global TX power */
    pager_cc1101_set_patable(pa);
    cc_write(0x02, 0x2E);                     /* GDO0 high-Z: the ESP drives it */

    /* PDM output on GDO0 (must come after any gpio_set_direction call,
     * which would re-route the pin back to plain GPIO output). */
    sdm_config_t sc = {
        .gpio_num = data_gpio,
        .clk_src = SDM_CLK_SRC_DEFAULT,
        .sample_rate_hz = k_modes[mode].sdm_hz,
    };
    err = sdm_new_channel(&sc, &s_sdm);
    if (err == ESP_OK) err = sdm_channel_enable(s_sdm);
    if (err == ESP_OK) sdm_channel_set_pulse_density(s_sdm, 0);
    if (err == ESP_OK) s_sdm_ch = sdm_hw_channel(data_gpio);
    if (err == ESP_OK) spk_open(false);

timer:;

    gptimer_config_t tc = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = AUDIO_TIMER_HZ,
    };
    if (err == ESP_OK) err = gptimer_new_timer(&tc, &s_timer);
    if (err == ESP_OK) {
        gptimer_event_callbacks_t cbs = { .on_alarm = on_sample };
        err = gptimer_register_event_callbacks(s_timer, &cbs, NULL);
    }
    if (err == ESP_OK) err = gptimer_enable(s_timer);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "start failed: %s", esp_err_to_name(err));
        s_active = true;                      /* let stop() unwind what exists */
        pager_audio_stop();
        return err;
    }

    s_src = SRC_SILENT;
    s_step = 0;
    s_wr = s_rd = 0;
    set_rate(8000U);
    gptimer_start(s_timer);

    if (!s_local) {
        cc_strobe(CC1101_STROBE_SCAL);
        vTaskDelay(pdMS_TO_TICKS(2));
        cc_strobe(CC1101_STROBE_STX);
        int64_t deadline = esp_timer_get_time() + 5000;
        while ((cc_read_status(CC1101_REG_MARCSTATE) & 0x1FU) != 0x13U &&
               esp_timer_get_time() < deadline) {
        }
    }

    s_active = true;
    s_started_us = esp_timer_get_time();
    strlcpy(s_status, s_local ? "LOCAL" : "CARRIER", sizeof(s_status));
    ESP_LOGI(TAG, "%s TX %lu Hz dev %lu Hz pwr %s ring %lu", k_modes[mode].name,
             (unsigned long)s_cfg.freq_hz, (unsigned long)s_cfg.deviation_hz,
             pager_txpower_name(pager_txpower_get()), (unsigned long)s_ring_size);
    return ESP_OK;
}

void pager_audio_stop(void)
{
    if (!s_active)
        return;
    s_active = false;
    s_src = SRC_SILENT;
    s_step = 0;
    s_ctcss_step = 0;
    close_file();
    s_note_count = s_note_idx = 0;

    cc_strobe(CC1101_STROBE_SIDLE);
    if (s_timer) {
        gptimer_stop(s_timer);
        gptimer_disable(s_timer);
        gptimer_del_timer(s_timer);
        s_timer = NULL;
    }
    if (s_sdm) {
        s_sdm_ch = -1;
        sdm_channel_disable(s_sdm);
        sdm_del_channel(s_sdm);
        s_sdm = NULL;
    }
    spk_close();
    if (s_gpio != GPIO_NUM_NC)
        gpio_set_direction(s_gpio, GPIO_MODE_INPUT);

    for (size_t i = 0; i < sizeof(k_saved_regs); i++)
        cc_write(k_saved_regs[i], s_saved[i]);
    /* A BLE audio write may still be inside stream_push on the host task
     * (it checked s_active just before we cleared it); let it finish. */
    vTaskDelay(pdMS_TO_TICKS(5));
    buffers_free();
    strlcpy(s_status, "OFF", sizeof(s_status));
}

bool pager_audio_active(void) { return s_active; }

void pager_audio_tone(uint32_t hz)
{
    if (!s_active) return;
    pager_audio_silence();
    if (!hz) return;
    if (hz > 4000U) hz = 4000U;
    s_step = phase_step(hz * 100U);
    s_src = SRC_TONE;
    snprintf(s_status, sizeof(s_status), "TONE %lu HZ", (unsigned long)hz);
}

esp_err_t pager_audio_rx_start(gpio_num_t data_gpio, uint32_t freq_hz, uint32_t deviation_hz)
{
    if (!freq_hz) return ESP_ERR_INVALID_ARG;
    if (s_active) pager_audio_stop();
    if (!buffers_alloc(4096U)) {
        buffers_free();
        return ESP_ERR_NO_MEM;
    }
    s_gpio = data_gpio;
    s_isr_gpio = data_gpio;
    for (size_t i = 0; i < sizeof(k_saved_regs); i++)
        s_saved[i] = pager_cc1101_read_reg(k_saved_regs[i]);

    cc_strobe(CC1101_STROBE_SIDLE);
    cc1101_set_frequency(freq_hz);
    cc_write(0x08, 0x32);                     /* async serial */
    /* Narrowest RX filter (58 kHz), fast data rate so the slicer output
     * isn't smoothed below audio frequencies. */
    cc1101_configure_modem(CC1101_MOD_2FSK, s_rx_drate, 58000U,
                           deviation_hz ? deviation_hz : AUDIO_DEFAULT_DEV_HZ);
    cc_write(0x02, 0x0D);                     /* GDO0: async data out */
    /* FOCCFG: AFC +-BW/4, or limit 0 = fixed slicer centre (default). */
    cc_write(0x19, s_rx_afc ? 0x16 : 0x14);
    s_foc_on = s_rx_afc; s_ofs_valid = false;
    gpio_set_direction(data_gpio, GPIO_MODE_INPUT);

    gptimer_config_t tc = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = AUDIO_TIMER_HZ,
    };
    esp_err_t err = gptimer_new_timer(&tc, &s_timer);
    if (err == ESP_OK) {
        gptimer_event_callbacks_t cbs = { .on_alarm = on_sample };
        err = gptimer_register_event_callbacks(s_timer, &cbs, NULL);
    }
    if (err == ESP_OK) err = gptimer_enable(s_timer);
    s_active = true;
    s_cfg.max_s = AUDIO_MAX_S;
    if (err != ESP_OK) {
        pager_audio_stop();
        return err;
    }
    s_rx_wr = s_rx_rd = s_rx_acc = s_rx_bits = 0;
    s_cic_i1 = s_cic_i2 = s_cic_c1p = s_cic_i2p = 0; s_spk_de = 0;
    s_sql_open = false; s_rx_ofs_hz = 0;
    s_floor_x10 = 0; s_floor_us = s_sql_hang_us = esp_timer_get_time();   /* first reading sets it */
    s_rssi_x10 = -1000; s_ones = s_bits_seen = 0; s_duty_pct = 50;
    s_ctcss_step = 0;
    s_spk_rx_open = false;
    s_rx_freq = freq_hz;
    s_trim = 0;
    s_off_base = (int8_t)pager_cc1101_read_reg(0x0C);
    spk_open(true);
    s_src = SRC_RX;
    s_rate = s_rx_os;
    {
        gptimer_alarm_config_t alarm = {
            .alarm_count = (AUDIO_TIMER_HZ + s_rx_os / 2U) / s_rx_os,
            .reload_count = 0,
            .flags.auto_reload_on_alarm = true,
        };
        gptimer_set_alarm_action(s_timer, &alarm);
    }
    s_ctcss_step = 0;
    gptimer_start(s_timer);
    cc_strobe(CC1101_STROBE_SFRX);
    cc_strobe(CC1101_STROBE_SRX);
    s_started_us = esp_timer_get_time();
    strlcpy(s_status, "RX", sizeof(s_status));
    return ESP_OK;
}

bool pager_audio_rx_active(void) { return s_active && s_src == SRC_RX; }

static int scan_rssi_at(uint32_t f)
{
    cc_strobe(CC1101_STROBE_SIDLE);
    cc1101_set_frequency(f);
    cc_write(0x0C, (uint8_t)s_off_base);
    cc_strobe(CC1101_STROBE_SRX);
    int64_t dl = esp_timer_get_time() + 3000;
    while ((cc_read_status(CC1101_REG_MARCSTATE) & 0x1FU) != 0x0DU && esp_timer_get_time() < dl) {}
    esp_rom_delay_us(1500);                  /* AGC + RSSI settle */
    int a = pager_cc1101_rssi_dbm();
    esp_rom_delay_us(300);
    return (a + pager_cc1101_rssi_dbm()) / 2;
}

/* The RX filter is 58 kHz wide, so a carrier lights up a ~60 kHz "hill"
 * and a narrow sweep sees it everywhere. So: sweep at least +-60 kHz, compare
 * against reference bins well off-channel (+-150/200 kHz), and take the
 * centre as the midpoint of the hill's -6 dB edges. */
esp_err_t pager_audio_rx_scan(uint32_t span_hz, uint32_t step_hz, uint32_t *peak_hz, int *peak_dbm)
{
    if (!pager_audio_rx_active()) return ESP_ERR_INVALID_STATE;
    if (span_hz < 60000U) span_hz = 60000U;
    if (span_hz > 100000U) span_hz = 100000U;
    if (!step_hz) step_hz = 2000U;
    unsigned n = (unsigned)(2U * span_hz / step_hz) + 1U;
    if (n > 101U) { n = 101U; step_hz = 2U * span_hz / 100U; }
    int32_t acc[101] = { 0 };
    const int passes = 3;
    bool was_open = s_sql_open;
    s_spk_rx_open = false;                   /* mute the buzzer during the sweep */
    uint32_t c = s_rx_freq;
    uint32_t f0 = c - span_hz;
    static const int32_t k_ref[4] = { -200000, -150000, 150000, 200000 };
    int32_t ref[4] = { 0 };
    for (int p = 0; p < passes; p++) {
        for (unsigned r = 0; r < 4; r++) ref[r] += scan_rssi_at((uint32_t)((int32_t)c + k_ref[r]));
        for (unsigned i = 0; i < n; i++) acc[i] += scan_rssi_at(f0 + i * step_hz);
    }
    int32_t best = -100000; unsigned bi = 0;
    for (unsigned i = 0; i < n; i++) if (acc[i] > best) { best = acc[i]; bi = i; }
    /* Noise reference: the quieter half of the off-channel bins (one of
     * them may land on another signal). */
    int32_t r0 = ref[0], r1 = ref[1];
    for (unsigned r = 0; r < 4; r++) {
        if (ref[r] < r0) { r1 = r0; r0 = ref[r]; }
        else if (ref[r] < r1 && r != 0) r1 = ref[r];
    }
    s_scan_median = (int)((r0 + r1) / 2 / passes);
    /* -6 dB edges, walking out from the peak */
    int32_t edge = best - 6 * passes;
    unsigned lo = bi, hi = bi;
    while (lo > 0 && acc[lo - 1] >= edge) lo--;
    while (hi + 1 < n && acc[hi + 1] >= edge) hi++;
    uint32_t peak = f0 + (uint32_t)(((lo + hi) * step_hz) / 2U);
    int pdbm = (int)(best / passes);
    if (peak_hz) *peak_hz = peak;
    if (peak_dbm) *peak_dbm = pdbm;
    bool found = pdbm >= s_scan_median + 6;
    s_scan_coarse = peak;
    s_scan_fine_hz = 0;
    if (found) {
        /* Fine stage: park on the coarse peak with the FOC on (fresh), let it
         * lock, average FREQEST; good to ~1.6 kHz instead of the hill's ~5. */
        cc_strobe(CC1101_STROBE_SIDLE);
        cc1101_set_frequency(peak);
        cc_write(0x0C, (uint8_t)s_off_base);
        cc_write(0x19, 0x16);
        cc_strobe(CC1101_STROBE_SRX);
        vTaskDelay(pdMS_TO_TICKS(30));
        int sum = 0, k = 0;
        for (int i = 0; i < 8; i++) {
            vTaskDelay(pdMS_TO_TICKS(5));
            if (pager_cc1101_rssi_dbm() >= s_scan_median + 6) { sum += read_freqest_hz(); k++; }
        }
        if (k >= 4) {
            s_scan_fine_hz = sum / k;
            peak = (uint32_t)((int32_t)peak + s_scan_fine_hz);
            if (peak_hz) *peak_hz = peak;
        }
        s_rx_freq = peak;
    }
    s_trim = 0;
    s_foc_on = s_rx_afc;
    cc_strobe(CC1101_STROBE_SIDLE);
    cc1101_set_frequency(s_rx_freq);
    cc_write(0x0C, (uint8_t)s_off_base);
    cc_write(0x19, s_rx_afc ? 0x16 : 0x14);
    cc_strobe(CC1101_STROBE_SRX);
    s_rx_rd = s_rx_wr;                       /* drop audio buffered during the sweep */
    s_ones = s_bits_seen = 0;
    s_sql_open = was_open && found;
    return found ? ESP_OK : ESP_ERR_NOT_FOUND;
}

/* ------------------------------- RTTTL ----------------------------------- */

/* Note frequencies, octave 4, in 0.01 Hz: c c# d d# e f f# g g# a a# b */
static const uint32_t k_oct4_chz[12] = {
    26163, 27718, 29366, 31113, 32963, 34923, 36999, 39200, 41530, 44000, 46616, 49388
};

static unsigned parse_uint(const char **p)
{
    unsigned v = 0;
    while (isdigit((unsigned char)**p)) v = v * 10U + (unsigned)(*(*p)++ - '0');
    return v;
}

/* RTTTL: "name:d=4,o=5,b=120:8e6,8d#6,4p,..." -> s_notes. hz==0 is a rest. */
static bool rtttl_parse(const char *src)
{
    const char *p = strchr(src, ':');
    if (!p) return false;
    p++;
    unsigned def_d = 4, def_o = 6, bpm = 63;
    while (*p && *p != ':') {
        while (*p == ' ' || *p == ',') p++;
        char key = (char)tolower((unsigned char)*p);
        if (key && p[1] == '=') {
            p += 2;
            unsigned v = parse_uint(&p);
            if (key == 'd' && v) def_d = v;
            else if (key == 'o' && v) def_o = v;
            else if (key == 'b' && v) bpm = v;
        } else if (*p) {
            p++;
        }
    }
    if (*p != ':') return false;
    p++;
    uint32_t whole_ms = (60000U * 4U) / bpm;

    s_note_count = 0;
    while (*p && s_note_count < AUDIO_MAX_NOTES) {
        while (*p == ' ' || *p == ',' || *p == '\n' || *p == '\r') p++;
        if (!*p) break;
        unsigned d = parse_uint(&p);
        if (!d) d = def_d;
        char n = (char)tolower((unsigned char)*p);
        int semi;
        switch (n) {
        case 'c': semi = 0; break;  case 'd': semi = 2; break;
        case 'e': semi = 4; break;  case 'f': semi = 5; break;
        case 'g': semi = 7; break;  case 'a': semi = 9; break;
        case 'b': case 'h': semi = 11; break;
        case 'p': semi = -1; break;
        default: p++; continue;     /* skip junk */
        }
        p++;
        if (*p == '#') { semi++; p++; }
        bool dotted = false;
        if (*p == '.') { dotted = true; p++; }
        unsigned o = isdigit((unsigned char)*p) ? parse_uint(&p) : def_o;
        if (*p == '.') { dotted = true; p++; }
        uint32_t ms = whole_ms / d;
        if (dotted) ms += ms / 2U;
        uint32_t chz = 0;
        if (semi >= 0) {
            if (semi == 12) { semi = 0; o++; }
            chz = k_oct4_chz[semi];
            for (unsigned k = 4; k < o && k < 9; k++) chz *= 2U;
            for (unsigned k = o; k < 4; k++) chz /= 2U;
        }
        s_notes[s_note_count].hz = (uint16_t)((chz + 50U) / 100U);
        s_notes[s_note_count].ms = (uint16_t)(ms > 65535U ? 65535U : ms);
        s_note_count++;
        while (*p && *p != ',') p++;
    }
    return s_note_count > 0;
}

static void melody_begin_note(int64_t now)
{
    const note_t *n = &s_notes[s_note_idx];
    s_step = n->hz ? phase_step((uint32_t)n->hz * 100U) : 0U;
    s_note_end_us = now + (int64_t)n->ms * 1000;
    s_gap_at_us = s_note_end_us - (int64_t)n->ms * 100;   /* 10% articulation gap */
    snprintf(s_status, sizeof(s_status), "MELODY %u/%u", s_note_idx + 1U, s_note_count);
}

bool pager_audio_play_rtttl(const char *rtttl)
{
    if (!s_active || !rtttl) return false;
    pager_audio_silence();
    if (!rtttl_parse(rtttl)) return false;
    set_rate(8000U);
    s_note_idx = 0;
    melody_begin_note(esp_timer_get_time());
    s_src = SRC_MELODY;
    return true;
}

/* -------------------------------- PCM ------------------------------------ */

static uint32_t rd_le(const uint8_t *b, unsigned n)
{
    uint32_t v = 0;
    for (unsigned i = 0; i < n; i++) v |= (uint32_t)b[i] << (8U * i);
    return v;
}

static bool wav_open(FILE *f, uint32_t *rate)
{
    uint8_t hdr[12];
    if (fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4))
        return false;
    bool have_fmt = false;
    for (;;) {
        uint8_t ch[8];
        if (fread(ch, 1, 8, f) != 8) return false;
        uint32_t len = rd_le(ch + 4, 4);
        if (!memcmp(ch, "fmt ", 4)) {
            uint8_t fmt[16];
            if (len < 16 || fread(fmt, 1, 16, f) != 16) return false;
            uint32_t tag = rd_le(fmt, 2);
            s_file_channels = (uint8_t)rd_le(fmt + 2, 2);
            *rate = rd_le(fmt + 4, 4);
            s_file_block = (uint16_t)rd_le(fmt + 12, 2);
            s_file_bits = (uint8_t)rd_le(fmt + 14, 2);
            if (tag == 0x11U) {                                /* IMA ADPCM, mono */
                s_file_adpcm = true;
                if (s_file_channels != 1 || s_file_block < 8U || s_file_block > 2048U)
                    return false;
            } else if (tag != 1U || (s_file_bits != 8 && s_file_bits != 16) ||
                       !s_file_channels || s_file_channels > 2) {
                return false;                                  /* PCM or IMA only */
            }
            if (*rate < 4000U || *rate > AUDIO_RATE_MAX)
                return false;                                  /* would play at the wrong pitch */
            fseek(f, (long)(len - 16U + (len & 1U)), SEEK_CUR);
            have_fmt = true;
        } else if (!memcmp(ch, "data", 4)) {
            s_file_left = len;
            return have_fmt;
        } else {
            fseek(f, (long)(len + (len & 1U)), SEEK_CUR);
        }
    }
}

static bool ends_with(const char *s, const char *suf)
{
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && !strcasecmp(s + a - b, suf);
}

bool pager_audio_play_file(const char *path)
{
    if (!s_active || !path) return false;
    pager_audio_silence();

    if (ends_with(path, ".rtttl") || ends_with(path, ".rtx") || ends_with(path, ".txt")) {
        FILE *f = fopen(path, "r");
        if (!f) return false;
        char *buf = (char *)s_scratch;
        size_t got = fread(buf, 1, AUDIO_SCRATCH_SIZE - 1U, f);
        fclose(f);
        buf[got] = '\0';
        return pager_audio_play_rtttl(buf);
    }

    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint32_t rate = 8000U;
    s_file_bits = 8; s_file_channels = 1; s_file_adpcm = false;
    if (ends_with(path, ".wav")) {
        if (!wav_open(f, &rate)) { fclose(f); return false; }
    } else {                                   /* raw unsigned 8-bit mono 8 kHz */
        fseek(f, 0, SEEK_END);
        s_file_left = (uint32_t)ftell(f);
        fseek(f, 0, SEEK_SET);
    }
    s_file = f;
    s_pre_prev = 0;
    s_wr = s_rd = 0;
    set_rate(rate);
    s_src = SRC_PCM;
    const char *base = strrchr(path, '/');
    snprintf(s_status, sizeof(s_status), "PCM %.20s", base ? base + 1 : path);
    return true;
}

/* ------------------------------ IMA ADPCM -------------------------------- */
static const int16_t k_ima_step[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
    253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
    3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
    11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
    32767
};
static const int8_t k_ima_index[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };

typedef struct { int32_t pred; int32_t idx; } ima_state_t;

static int32_t ima_decode(ima_state_t *st, unsigned nib)
{
    int32_t step = k_ima_step[st->idx];
    int32_t diff = step >> 3;
    if (nib & 1) diff += step >> 2;
    if (nib & 2) diff += step >> 1;
    if (nib & 4) diff += step;
    st->pred += (nib & 8) ? -diff : diff;
    if (st->pred > 32767) st->pred = 32767;
    if (st->pred < -32768) st->pred = -32768;
    st->idx += k_ima_index[nib & 15];
    if (st->idx < 0) st->idx = 0;
    if (st->idx > 88) st->idx = 88;
    return st->pred;
}

/* 16-bit sample in -> pre-emphasised int8 into the ring. Single producer
 * at a time (file refill on the main task, or the BLE host task). */
static inline void ring_push16(int32_t x)
{
    int32_t y = x - (s_pre_prev * s_pre_k) / 10;   /* pre-emphasis */
    s_pre_prev = x;
    y = (y * 6) / 10 / 256;                  /* headroom, back to 8-bit */
    if (y > 127) y = 127;
    if (y < -128) y = -128;
    s_ring[s_wr & AUDIO_RING_MASK] = (int8_t)y;
    s_wr++;
}

/* One self-contained IMA block: int16 LE first sample, uint8 step index,
 * uint8 reserved, then nibbles low-first. Same layout as one mono block of
 * an IMA-ADPCM .wav and as one BLE stream frame. */
static void ima_block(const uint8_t *b, size_t len)
{
    if (len < 4U) return;
    ima_state_t st = { (int16_t)(b[0] | (b[1] << 8)), b[2] > 88 ? 88 : b[2] };
    if (AUDIO_RING_SIZE - (s_wr - s_rd) < 1U + (len - 4U) * 2U) {
        s_underruns++;                       /* overrun: drop the frame */
        return;
    }
    ring_push16(st.pred);
    for (size_t i = 4; i < len; i++) {
        ring_push16(ima_decode(&st, b[i] & 0x0FU));
        ring_push16(ima_decode(&st, b[i] >> 4));
    }
}

static volatile int64_t s_last_frame_us;
#define STREAM_IDLE_US 2500000               /* no frames for 2.5 s = stream over: unkey */

static bool s_stream_pcm8;
void pager_audio_stream_format(bool pcm8) { s_stream_pcm8 = pcm8; }
bool pager_audio_stream_is_pcm8(void) { return s_stream_pcm8; }

void pager_audio_stream_begin(void)
{
    if (!s_active) return;
    pager_audio_silence();
    s_pre_prev = 0;
    s_underruns = s_stream_frames = 0;
    s_last = 0;
    set_rate(k_modes[s_cfg.mode].rate);
    s_prefill = s_rate * AUDIO_PREFILL_MS / 1000U;
    if (s_prefill > s_ring_size / 2U) s_prefill = s_ring_size / 2U;
    s_buffering = true;
    s_last_frame_us = esp_timer_get_time();
    s_src = SRC_STREAM;
    strlcpy(s_status, "STREAM BUFFERING", sizeof(s_status));
}

void pager_audio_stream_push(const uint8_t *frame, size_t len)
{
    if (!s_active || s_src != SRC_STREAM) return;
    s_last_frame_us = esp_timer_get_time();
    if (s_stream_pcm8) {
        if (AUDIO_RING_SIZE - (s_wr - s_rd) < len) { s_underruns++; return; }   /* overrun: drop */
        for (size_t i = 0; i < len; i++) ring_push16((int32_t)(int8_t)frame[i] * 256);
    } else {
        ima_block(frame, len);
    }
    s_stream_frames++;
}

/* Read up to n frames, convert to int8 with mild pre-emphasis (NFM radios
 * de-emphasise, so un-emphasised audio sounds muffled), push to the ring. */
static void pcm_refill(void)
{
    uint32_t space = AUDIO_RING_SIZE - (s_wr - s_rd);
    if (!s_file || !s_file_left)
        return;
    if (s_file_adpcm) {
        uint8_t *blk = s_scratch;
        while (s_file_left && AUDIO_RING_SIZE - (s_wr - s_rd) >= (uint32_t)(s_file_block - 4U) * 2U + 1U) {
            uint32_t want = s_file_left < s_file_block ? s_file_left : s_file_block;
            size_t got = fread(blk, 1, want, s_file);
            s_file_left = got < want ? 0 : s_file_left - (uint32_t)got;
            ima_block(blk, got);
        }
        return;
    }
    if (space < 256U)
        return;
    uint8_t raw[512];
    unsigned frame = (unsigned)(s_file_bits / 8U) * s_file_channels;
    uint32_t frames = space;
    if (frames > sizeof(raw) / frame) frames = sizeof(raw) / frame;
    uint32_t want = frames * frame;
    if (want > s_file_left) want = s_file_left;
    size_t got = fread(raw, 1, want, s_file);
    s_file_left = got < want ? 0 : s_file_left - (uint32_t)got;
    for (size_t i = 0; i + frame <= got; i += frame)
        ring_push16(s_file_bits == 8 ? ((int32_t)raw[i] - 128) * 256
                                     : (int16_t)(raw[i] | (raw[i + 1] << 8)));
}

bool pager_audio_service(void)
{
    if (!s_active) return false;
    int64_t now = esp_timer_get_time();
    if (s_src != SRC_RX && now - s_started_us > (int64_t)s_cfg.max_s * 1000000) {  /* TX-only cap */
        ESP_LOGW(TAG, "max %lus reached, stopping", (unsigned long)s_cfg.max_s);
        pager_audio_stop();
        strlcpy(s_status, "TIME LIMIT", sizeof(s_status));
        return false;
    }
    if (s_src == SRC_MELODY) {
        if (now >= s_note_end_us) {
            if (++s_note_idx >= s_note_count) {
                pager_audio_stop();              /* unkey once the tune ends */
                strlcpy(s_status, "MELODY DONE", sizeof(s_status));
                return false;
            } else {
                melody_begin_note(now);
            }
        } else if (now >= s_gap_at_us) {
            s_step = 0;
        }
    } else if (s_src == SRC_STREAM) {
        /* The phone finished (or vanished) without AUDIO STOP: don't leave
         * an unmodulated carrier on until the max-time cap. */
        if (s_wr == s_rd && now - s_last_frame_us > STREAM_IDLE_US) {
            pager_audio_stop();
            strlcpy(s_status, "STREAM ENDED", sizeof(s_status));
            pager_ble_send("OK AUDIO STOP (stream ended, carrier off)\n");
            return false;
        }
        snprintf(s_status, sizeof(s_status), s_buffering ? "STREAM BUF %lu" : "STREAM %lu UR%lu",
                 (unsigned long)s_stream_frames, (unsigned long)s_underruns);
    } else if (s_src == SRC_RX) {
        uint16_t mtu = pager_ble_mtu();
        size_t chunk = mtu > 23U ? (size_t)(mtu - 3U) : 20U;
        if (chunk > 240U) chunk = 240U;      /* 30 ms per frame at 8 kHz: fewer notifies */
        /* Squelch: the 1-bit slicer turns an empty channel into full-scale
         * hiss, so frames are only sent while a carrier is present. */
        int64_t tnow = esp_timer_get_time();
        /* RSSI jumps +-8 dB on an empty channel: smooth it (EMA 1/8). */
        int32_t raw10 = pager_cc1101_rssi_dbm() * 10;
        s_rssi_x10 = s_rssi_x10 <= -1000 ? raw10 : s_rssi_x10 + (raw10 - s_rssi_x10) / 8;
        s_rx_rssi = (int)(s_rssi_x10 / 10);
        /* Noise floor: follows dips at once, creeps up 1 dB/s (so a long
         * transmission doesn't become the "floor" quickly). */
        /* Floor = slow average of RSSI while closed (this board's own noise
         * ripples ~10 dB, so the minimum is far too optimistic); frozen while
         * open, except a 1 dB/s creep so a stuck-open squelch recovers. */
        int32_t r10 = s_rssi_x10;
        if (s_floor_x10 == 0) s_floor_x10 = r10;
        else if (!s_sql_open) s_floor_x10 += (r10 - s_floor_x10) / 64;
        else if (tnow - s_floor_us >= 100000) { s_floor_x10 += 1; s_floor_us = tnow; }
        int thr = s_sql_dbm == PAGER_AUDIO_SQL_AUTO ? (int)(s_floor_x10 / 10) + 10 : s_sql_dbm;
        bool was = s_sql_open;
        if (s_sql_dbm <= PAGER_AUDIO_SQL_OFF) s_sql_open = true;
        else if (s_rx_rssi >= thr) { s_sql_open = true; s_sql_hang_us = tnow; }
        else if (s_rx_rssi >= thr - 3) s_sql_hang_us = tnow;
        else if (tnow - s_sql_hang_us > 400000) s_sql_open = false;      /* 400 ms hang */
        /* Autotune: the CC1101 FOC is a packet-data loop with a sub-ms time
         * constant; left on during FM voice it tracks the speech itself and
         * cancels it (noise only). So it runs for just 150 ms at the start of
         * each transmission: FREQEST is averaged (speech averages out, the
         * carrier offset stays), folded into FSCTRL0, and the FOC goes off. */
        if (s_sql_open != was && !s_rx_afc && s_autotune && s_sql_dbm > PAGER_AUDIO_SQL_OFF) {
            if (s_sql_open) {
                s_meas_sum = s_meas_cnt = 0;
                s_meas_until = tnow + 150000;
                rx_set_foc(true);
            } else if (s_foc_on) {
                rx_set_foc(false);                   /* ended mid-measurement */
            }
        }
        if (s_foc_on && !s_rx_afc) {
            if (s_rx_rssi >= thr) { s_meas_sum += read_freqest_hz(); s_meas_cnt++; }
            if (tnow >= s_meas_until) {
                if (s_meas_cnt >= 3) {
                    int avg = (int)(s_meas_sum / s_meas_cnt);
                    s_rx_ofs_hz = avg; s_ofs_valid = true;
                    /* near the +-14.5 kHz FOC stop = not a real lock: ignore */
                    if (avg > -12000 && avg < 12000) {
                        int st = (avg + (avg >= 0 ? TRIM_STEP_HZ / 2 : -TRIM_STEP_HZ / 2)) / TRIM_STEP_HZ;
                        int nt = s_trim + st;
                        if (nt > TRIM_MAX) nt = TRIM_MAX;
                        if (nt < -TRIM_MAX) nt = -TRIM_MAX;
                        if (nt != s_trim) {
                            s_trim = nt;
                            pager_ble_printf("AUDIO TUNE %+d HZ (measured %+d, now %lu HZ)\n", s_trim * TRIM_STEP_HZ,
                                             avg, (unsigned long)(s_rx_freq + s_trim * TRIM_STEP_HZ));
                        }
                    }
                }
                rx_set_foc(false);                   /* applies the new trim */
            }
        } else if (s_foc_on && s_sql_open && s_rx_rssi >= thr) {
            s_rx_ofs_hz = read_freqest_hz();         /* AUDIO AFC ON: report only */
            s_ofs_valid = true;
        }
        s_spk_rx_open = s_sql_open;
        if (s_sql_open != was && s_sql_dbm > PAGER_AUDIO_SQL_OFF) {
            if (s_sql_open) pager_ble_printf("AUDIO SQL OPEN %d DBM\n", s_rx_rssi);
            else pager_ble_printf("AUDIO SQL CLOSED %d DBM DUTY %d%%\n", s_rx_rssi, s_duty_pct);
            s_ones = s_bits_seen = 0;
        }
        while (s_rx_wr - s_rx_rd >= chunk) {
            uint8_t out[240];
            for (size_t i = 0; i < chunk; i++)
                out[i] = s_rx_ring[(s_rx_rd + i) % AUDIO_RX_RING_SIZE];
            s_rx_rd += (uint32_t)chunk;
            if (s_sql_open) {
                /* Slicer duty: ~50 % = carrier centred; far off = retune. */
                for (size_t i = 0; i < chunk; i++) s_ones += (uint32_t)((int32_t)(int8_t)out[i] + 128);
                s_bits_seen += (uint32_t)chunk * 256U;
                if (s_bits_seen >= RX_OUT_RATE * 256U) {
                    s_duty_pct = (int)(s_ones * 100U / s_bits_seen);
                    s_ones = s_bits_seen = 0;
                }
                pager_ble_send_audio(out, chunk);
            }
        }
        snprintf(s_status, sizeof(s_status), "RX %d DBM %s DUTY %d%%", s_rx_rssi,
                 s_sql_open ? "OPEN" : "SQL", s_duty_pct);
    } else if (s_src == SRC_PCM) {
        pcm_refill();
        if (!s_file_left && s_rd == s_wr) {
            pager_audio_stop();
            strlcpy(s_status, "FILE DONE", sizeof(s_status));
            return false;
        }
    }
    return true;
}

const char *pager_audio_status(void) { return s_status; }

const char *pager_audio_mode_name(pager_audio_mode_t m)
{
    return m < PAGER_AUDIO_MODE_COUNT ? k_modes[m].name : "?";
}
uint32_t pager_audio_mode_rate(pager_audio_mode_t m) { return k_modes[m < PAGER_AUDIO_MODE_COUNT ? m : 0].rate; }
uint32_t pager_audio_mode_default_dev(pager_audio_mode_t m) { return k_modes[m < PAGER_AUDIO_MODE_COUNT ? m : 0].dev; }
uint32_t pager_audio_mode_audio_bw(pager_audio_mode_t m) { return k_modes[m < PAGER_AUDIO_MODE_COUNT ? m : 0].audio_bw; }
bool pager_audio_streaming(void) { return s_active && s_src == SRC_STREAM; }
uint32_t pager_audio_rate(void) { return s_rate; }
uint32_t pager_audio_stream_underruns(void) { return s_underruns; }
uint32_t pager_audio_stream_buf_ms(void) { return s_rate ? s_ring_size * 1000U / s_rate : 0U; }
uint32_t pager_audio_stream_fill_ms(void)
{
    if (!pager_audio_streaming() || !s_rate) return 0;
    return (s_wr - s_rd) * 1000U / s_rate;
}


/* ------------------------- built-in melodies ------------------------------ */
/* All public-domain compositions, transcribed here as RTTTL. */
static const char *const k_tunes[][2] = {
    { "SCALE",    "Scale:d=8,o=5,b=140:c,d,e,f,g,a,b,c6,4p,c6,b,a,g,f,e,d,4c" },
    { "ODE JOY",  "OdeToJoy:d=4,o=5,b=120:e,e,f,g,g,f,e,d,c,c,d,e,e.,8d,2d,"
                  "e,e,f,g,g,f,e,d,c,c,d,e,d.,8c,2c" },
    { "TWINKLE",  "Twinkle:d=4,o=5,b=120:c,c,g,g,a,a,2g,f,f,e,e,d,d,2c,"
                  "g,g,f,f,e,e,2d,g,g,f,f,e,e,2d,c,c,g,g,a,a,2g,f,f,e,e,d,d,2c" },
    { "FUR ELISE","FurElise:d=8,o=5,b=125:e6,d#6,e6,d#6,e6,b,d6,c6,4a,p,c,e,a,4b,p,"
                  "e,g#,b,4c6,p,e,e6,d#6,e6,d#6,e6,b,d6,c6,4a,p,c,e,a,4b,p,e,c6,b,2a" },
    { "GREENSLV", "Greensleeves:d=8,o=5,b=140:4a,c6,4d6,e.6,16f6,e6,4d6,b,g.,16a,b,"
                  "4c6,a,4a,g#,a,4b,g#,4e,4a,c6,4d6,e.6,16f6,e6,4d6,b,g.,16a,b,"
                  "c6,b,a,g#,f#,g#,2a" },
    { "CANCAN",   "CanCan:d=8,o=5,b=180:4c,4d,f,e,d,f,4f,4f,g,c6,b,a,g,4g,4g,a,4f,"
                  "4e,d,4c,4c,4d,f,e,d,f,4f,4f,g,c6,b,a,g,4g,4g,a,f,c6,4e,4d,2c" },
};

unsigned pager_audio_tune_count(void) { return sizeof(k_tunes) / sizeof(k_tunes[0]); }
const char *pager_audio_tune_name(unsigned idx) { return idx < pager_audio_tune_count() ? k_tunes[idx][0] : ""; }
const char *pager_audio_tune(unsigned idx) { return idx < pager_audio_tune_count() ? k_tunes[idx][1] : NULL; }

#endif /* AUDIO_ENABLE */
