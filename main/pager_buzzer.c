#include "pager_buzzer.h"

#if BUZZER_ENABLE

#include "driver/ledc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"

#define BUZZER_LEDC_TIMER    LEDC_TIMER_0
#define BUZZER_LEDC_MODE     LEDC_LOW_SPEED_MODE
#define BUZZER_LEDC_CHANNEL  LEDC_CHANNEL_0
#define BUZZER_LEDC_RES_BITS LEDC_TIMER_10_BIT
#define BUZZER_LEDC_DUTY_50  (1U << 9)  /* 50% of a 10-bit duty range */

static bool s_inited;
static bool s_playing;
static TickType_t s_stop_at;
static uint8_t s_chirp_step; /* 0 = no chirp in flight, 1 = first tone playing */

static void set_tone(uint32_t freq_hz)
{
    if (!freq_hz) {
        ledc_set_duty(BUZZER_LEDC_MODE, BUZZER_LEDC_CHANNEL, 0);
        ledc_update_duty(BUZZER_LEDC_MODE, BUZZER_LEDC_CHANNEL);
        s_playing = false;
        return;
    }
    ledc_set_freq(BUZZER_LEDC_MODE, BUZZER_LEDC_TIMER, freq_hz);
    ledc_set_duty(BUZZER_LEDC_MODE, BUZZER_LEDC_CHANNEL, BUZZER_LEDC_DUTY_50);
    ledc_update_duty(BUZZER_LEDC_MODE, BUZZER_LEDC_CHANNEL);
    s_playing = true;
}

void pager_buzzer_init(void)
{
    ledc_timer_config_t tcfg = {
        .speed_mode      = BUZZER_LEDC_MODE,
        .duty_resolution = BUZZER_LEDC_RES_BITS,
        .timer_num       = BUZZER_LEDC_TIMER,
        .freq_hz         = BUZZER_FREQ_HZ,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&tcfg));

    ledc_channel_config_t ccfg = {
        .gpio_num   = PIN_BUZZER,
        .speed_mode = BUZZER_LEDC_MODE,
        .channel    = BUZZER_LEDC_CHANNEL,
        .timer_sel  = BUZZER_LEDC_TIMER,
        .duty       = 0,
        .hpoint     = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ccfg));
    s_inited = true;
}

void pager_buzzer_beep(uint32_t freq_hz, uint32_t ms)
{
    if (!s_inited)
        return;
    s_chirp_step = 0;
    if (!freq_hz || !ms) {
        set_tone(0);
        return;
    }
    if (ms > BUZZER_MAX_MS)
        ms = BUZZER_MAX_MS;
    set_tone(freq_hz);
    s_stop_at = xTaskGetTickCount() + pdMS_TO_TICKS(ms);
}

void pager_buzzer_chirp(void)
{
    if (!s_inited)
        return;
    set_tone(BUZZER_CHIRP_FREQ1_HZ);
    s_stop_at = xTaskGetTickCount() + pdMS_TO_TICKS(BUZZER_CHIRP_STEP_MS);
    s_chirp_step = 1;
}

void pager_buzzer_release(void)
{
    if (!s_inited) return;
    pager_buzzer_stop();
    ledc_stop(BUZZER_LEDC_MODE, BUZZER_LEDC_CHANNEL, 0);
    s_inited = false;
}

void pager_buzzer_reclaim(void)
{
    if (s_inited) return;
    ledc_channel_config_t ccfg = {
        .gpio_num   = PIN_BUZZER,
        .speed_mode = BUZZER_LEDC_MODE,
        .channel    = BUZZER_LEDC_CHANNEL,
        .timer_sel  = BUZZER_LEDC_TIMER,
        .duty       = 0,
        .hpoint     = 0,
    };
    if (ledc_channel_config(&ccfg) == ESP_OK) s_inited = true;
}

void pager_buzzer_stop(void)
{
    if (!s_inited)
        return;
    s_chirp_step = 0;
    set_tone(0);
}

void pager_buzzer_tick(void)
{
    if (!s_inited || !s_playing)
        return;
    TickType_t now = xTaskGetTickCount();
    if ((int32_t)(now - s_stop_at) < 0)
        return;
    if (s_chirp_step == 1U) {
        set_tone(BUZZER_CHIRP_FREQ2_HZ);
        s_stop_at = now + pdMS_TO_TICKS(BUZZER_CHIRP_STEP_MS);
        s_chirp_step = 2U;
    } else {
        set_tone(0);
    }
}

bool pager_buzzer_active(void)
{
    return s_inited && s_playing;
}

#endif /* BUZZER_ENABLE */
