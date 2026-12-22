/*
 * ESP32-H2 + CC1101 POCSAG pager receiver
 * Native ESP-IDF; no third-party libraries.
 *
 * Hardware:
 *   CC1101: SCLK=GPIO4, MOSI=GPIO5, MISO=GPIO0, CSN=GPIO1, GDO0=GPIO3
 *   SPI SSD1306 128x64: SCLK=GPIO4, MOSI=GPIO5, CS=GPIO10,
 *                       DC=GPIO11, RESET=GPIO12
 *
 * Assumptions:
 *   - CC1101 module has a 26 MHz crystal.
 *   - RF centre frequency is set with RF_FREQ_HZ below.
 *   - OLED is a 7-pin SPI SSD1306 (not I2C, not SH1106).
 *
 * This is an experimental receiver. It does not guarantee reception
 * under weak/noisy signals. Validate RF frequency, deviation, polarity,
 * and timing against a known-good POCSAG transmitter.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <ctype.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/time.h>   /* gettimeofday / settimeofday — ESP32-H2 RTC */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_err.h"
#include "esp_log.h"
#include "esp_attr.h"
#include "esp_sleep.h"
#include "esp_random.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/gptimer.h"
#include "led_strip.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali_scheme.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_spiffs.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "pager_ble.h"
#include "pager_brute.h"
#include "pager_buzzer.h"
#include "pager_cc1101.h"
#include "pager_config.h"
#include "pager_manchester.h"
#include "pager_sensor.h"
#include "pager_ook.h"
#include "pager_presets.h"
#include "pager_radio.h"
#include "pager_rfcat.h"
#include "pager_rfcode.h"
#include "pager_tx.h"
#include "pager_audio.h"
#include "pocsag_bch.h"

static const char *TAG = "pager";

/* Heap-integrity checkpoint (needs CONFIG_HEAP_POISONING_COMPREHENSIVE to be
 * meaningful): logs the first step after which the heap is found corrupt. */
#include "esp_heap_caps.h"
static void heap_checkpoint(const char *where)
{
    if (!heap_caps_check_integrity_all(true))
        ESP_LOGE(TAG, "HEAP CORRUPT after %s", where);
    else
        ESP_LOGI(TAG, "heap ok after %s", where);
}

#define OWN_RIC_VALUE_NVS_KEY "own_ric32"
#define FREQ_NVS_KEY "freq_hz"
#define FILTER_NVS_KEY "monitor"
#define BLE_NVS_KEY "ble_en"
#define RFCAT_NVS_KEY "rfcat_en"
static void setting_save_u32(const char *key, uint32_t value);
static void setting_save_u8(const char *key, uint8_t value);
#define TXPOWER_NVS_KEY "tx_pwr"
/* Global TX power: set + remember (every transmit path reads it). */
static void txpower_apply(pager_txpower_t p)
{
    pager_txpower_set(p);
    setting_save_u8(TXPOWER_NVS_KEY, (uint8_t)p);
}
static void txpower_step(void)
{
    txpower_apply((pager_txpower_t)((pager_txpower_get() + 1U) % PAGER_TXPWR_COUNT));
}

/* ---------------------------- SPI devices ---------------------------- */

static spi_device_handle_t cc_dev;
static spi_device_handle_t oled_dev;
static gptimer_handle_t sample_timer;
static led_strip_handle_t neopixel;
static unsigned display_baud;
static uint32_t radio_frequency_hz = RF_FREQ_HZ;
static bool oled_is_on = true;
static TickType_t ui_last_activity;
static uint32_t my_ric = MY_RIC;
static unsigned my_ric_preset_index;
static unsigned tx_ric_preset_index;
static unsigned tx_message_index;
static TickType_t tx_last_sent;
static bool tx_has_sent;
static const char *tx_status_text = "HOLD TO SEND";
static bool oled_inverted;
static unsigned rx_flash_toggles;
static TickType_t rx_flash_next_toggle;
static bool hold_cue_visible;
static uint8_t hold_cue_button;

#if BATTERY_MONITOR_ENABLE
static bool battery_voltage_valid;
static uint32_t battery_voltage_mv;
static adc_oneshot_unit_handle_t battery_adc_unit;
static adc_cali_handle_t battery_adc_calibration;
static adc_channel_t battery_adc_channel;
static bool battery_adc_ready;
#endif

#if BATTERY_MONITOR_ENABLE
static unsigned battery_percent_now(void)
{
    if (battery_voltage_mv <= BATTERY_EMPTY_MV)
        return 0U;
    if (battery_voltage_mv >= BATTERY_FULL_MV)
        return 100U;
    return (unsigned)(((battery_voltage_mv - BATTERY_EMPTY_MV) * 100U) /
                      (BATTERY_FULL_MV - BATTERY_EMPTY_MV));
}
#endif

static esp_err_t spi_tx(spi_device_handle_t dev,
                        const uint8_t *data, size_t len)
{
    spi_transaction_t t = {
        .length = len * 8,
        .tx_buffer = data,
    };
    return spi_device_polling_transmit(dev, &t);
}

static void setup_spi(void)
{
    spi_bus_config_t bus = {
        .mosi_io_num = PIN_SPI_MOSI,
        .miso_io_num = PIN_SPI_MISO,
        .sclk_io_num = PIN_SPI_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = SPI_TRANSFER_CHUNK,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI_HOST_USED, &bus, SPI_DMA_DISABLED));

    spi_device_interface_config_t cc_cfg = {
        .clock_speed_hz = 1000000,
        .mode = 0,
        .spics_io_num = PIN_CC1101_CS,
        .queue_size = 1,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(SPI_HOST_USED, &cc_cfg, &cc_dev));

    spi_device_interface_config_t oled_cfg = {
        .clock_speed_hz = 4000000,
        .mode = 0,
        .spics_io_num = PIN_OLED_CS,
        .queue_size = 1,
    };
    ESP_ERROR_CHECK(spi_bus_add_device(SPI_HOST_USED, &oled_cfg, &oled_dev));
}

/* ------------------------------- CC1101 -------------------------------
 * Register/strobe driver, frequency word, named modem presets: all in
 * pager_cc1101.c/.h now. main.c binds it to cc_dev once in app_main() and
 * calls cc_write/cc_read_status/cc_strobe/cc1101_set_frequency/
 * cc1101_init/cc1101_retune/cc1101_apply_preset exactly as before.
 * ------------------------------------------------------------------- */

/* ------------------------------ SSD1306 ------------------------------ */

static uint8_t fb[1024];

/* Small 5x7 font for uppercase letters, digits and common punctuation.
 * Lowercase input is converted to uppercase on display. */
static const uint8_t font[][5] = {
    {0,0,0,0,0},                 /* space */
    {0,0,0x5F,0,0},              /* ! */
    {0x03,0x00,0x03,0x00,0},     /* " */
    {0x14,0x7F,0x14,0x7F,0x14},  /* # */
    {0x24,0x2A,0x7F,0x2A,0x12},  /* $ */
    {0x23,0x13,0x08,0x64,0x62},  /* % */
    {0x36,0x49,0x55,0x22,0x50},  /* & */
    {0x05,0x03,0,0,0},           /* ' */
    {0x1C,0x22,0x41,0,0},        /* ( */
    {0x41,0x22,0x1C,0,0},        /* ) */
    {0x14,0x08,0x3E,0x08,0x14},  /* * */
    {0x08,0x08,0x3E,0x08,0x08},  /* + */
    {0x50,0x30,0,0,0},           /* , */
    {0x08,0x08,0x08,0x08,0x08},  /* - */
    {0x60,0x60,0,0,0},            /* . */
    {0x20,0x10,0x08,0x04,0x02},  /* / */
    {0x3E,0x51,0x49,0x45,0x3E},  /* 0 */
    {0x00,0x42,0x7F,0x40,0x00},  /* 1 */
    {0x42,0x61,0x51,0x49,0x46},  /* 2 */
    {0x21,0x41,0x45,0x4B,0x31},  /* 3 */
    {0x18,0x14,0x12,0x7F,0x10},  /* 4 */
    {0x27,0x45,0x45,0x45,0x39},  /* 5 */
    {0x3C,0x4A,0x49,0x49,0x30},  /* 6 */
    {0x01,0x71,0x09,0x05,0x03},  /* 7 */
    {0x36,0x49,0x49,0x49,0x36},  /* 8 */
    {0x06,0x49,0x49,0x29,0x1E},  /* 9 */
    {0x7E,0x11,0x11,0x11,0x7E},  /* A */
    {0x7F,0x49,0x49,0x49,0x36},  /* B */
    {0x3E,0x41,0x41,0x41,0x22},  /* C */
    {0x7F,0x41,0x41,0x22,0x1C},  /* D */
    {0x7F,0x49,0x49,0x49,0x41},  /* E */
    {0x7F,0x09,0x09,0x09,0x01},  /* F */
    {0x3E,0x41,0x49,0x49,0x7A},  /* G */
    {0x7F,0x08,0x08,0x08,0x7F},  /* H */
    {0x00,0x41,0x7F,0x41,0x00},  /* I */
    {0x20,0x40,0x41,0x3F,0x01},  /* J */
    {0x7F,0x08,0x14,0x22,0x41},  /* K */
    {0x7F,0x40,0x40,0x40,0x40},  /* L */
    {0x7F,0x02,0x0C,0x02,0x7F},  /* M */
    {0x7F,0x04,0x08,0x10,0x7F},  /* N */
    {0x3E,0x41,0x41,0x41,0x3E},  /* O */
    {0x7F,0x09,0x09,0x09,0x06},  /* P */
    {0x3E,0x41,0x51,0x21,0x5E},  /* Q */
    {0x7F,0x09,0x19,0x29,0x46},  /* R */
    {0x46,0x49,0x49,0x49,0x31},  /* S */
    {0x01,0x01,0x7F,0x01,0x01},  /* T */
    {0x3F,0x40,0x40,0x40,0x3F},  /* U */
    {0x1F,0x20,0x40,0x20,0x1F},  /* V */
    {0x3F,0x40,0x38,0x40,0x3F},  /* W */
    {0x63,0x14,0x08,0x14,0x63},  /* X */
    {0x07,0x08,0x70,0x08,0x07},  /* Y */
    {0x61,0x51,0x49,0x45,0x43},  /* Z */
    {0x7F,0x41,0x41,0,0},        /* [ */
    {0x02,0x04,0x08,0x10,0x20},  /* backslash */
    {0,0x41,0x41,0x7F,0},        /* ] */
    {0x04,0x02,0x01,0x02,0x04},  /* ^ */
    {0x40,0x40,0x40,0x40,0x40},  /* _ */
    {0x01,0x02,0x04,0,0},        /* ` */
    {0x20,0x54,0x54,0x54,0x78},  /* a */
    {0x7F,0x48,0x44,0x44,0x38},  /* b */
    {0x38,0x44,0x44,0x44,0x20},  /* c */
    {0x38,0x44,0x44,0x48,0x7F},  /* d */
    {0x38,0x54,0x54,0x54,0x18},  /* e */
    {0x08,0x7E,0x09,0x01,0x02},  /* f */
    {0x0C,0x52,0x52,0x52,0x3E},  /* g */
    {0x7F,0x08,0x04,0x04,0x78},  /* h */
    {0,0x44,0x7D,0x40,0},        /* i */
    {0x20,0x40,0x44,0x3D,0},     /* j */
    {0x7F,0x10,0x28,0x44,0},     /* k */
    {0,0x41,0x7F,0x40,0},        /* l */
    {0x7C,0x04,0x18,0x04,0x78},  /* m */
    {0x7C,0x08,0x04,0x04,0x78},  /* n */
    {0x38,0x44,0x44,0x44,0x38},  /* o */
    {0x7C,0x14,0x14,0x14,0x08},  /* p */
    {0x08,0x14,0x14,0x18,0x7C},  /* q */
    {0x7C,0x08,0x04,0x04,0x08},  /* r */
    {0x48,0x54,0x54,0x54,0x20},  /* s */
    {0x04,0x3F,0x44,0x40,0x20},  /* t */
    {0x3C,0x40,0x40,0x20,0x7C},  /* u */
    {0x1C,0x20,0x40,0x20,0x1C},  /* v */
    {0x3C,0x40,0x30,0x40,0x3C},  /* w */
    {0x44,0x28,0x10,0x28,0x44},  /* x */
    {0x0C,0x50,0x50,0x50,0x3C},  /* y */
    {0x44,0x64,0x54,0x4C,0x44},  /* z */
};

static void oled_cmd(uint8_t cmd)
{
    gpio_set_level(PIN_OLED_DC, 0);
    ESP_ERROR_CHECK(spi_tx(oled_dev, &cmd, 1));
}

static void oled_power_on(void)
{
    if (!oled_is_on) {
        oled_cmd(0xAF);
        oled_is_on = true;
    }
}

static void oled_power_off(void)
{
    if (oled_is_on) {
        oled_cmd(0xAE);
        oled_is_on = false;
    }
}

static void oled_set_inverted(bool inverted)
{
    if (oled_inverted == inverted)
        return;
    oled_cmd(inverted ? 0xA7 : 0xA6);
    oled_inverted = inverted;
}

static void oled_data(const uint8_t *data, size_t len)
{
    gpio_set_level(PIN_OLED_DC, 1);
    while (len > 0) {
        size_t chunk = len > SPI_TRANSFER_CHUNK ? SPI_TRANSFER_CHUNK : len;
        ESP_ERROR_CHECK(spi_tx(oled_dev, data, chunk));
        data += chunk;
        len -= chunk;
    }
}

static void oled_init(void)
{
    gpio_config_t out = {
        .pin_bit_mask = (1ULL << PIN_OLED_DC) | (1ULL << PIN_OLED_RESET),
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&out));

    gpio_set_level(PIN_OLED_RESET, 0);
    vTaskDelay(pdMS_TO_TICKS(30));
    gpio_set_level(PIN_OLED_RESET, 1);
    vTaskDelay(pdMS_TO_TICKS(30));

    const uint8_t init_seq[] = {
        0xAE, 0xD5, 0x80, 0xA8, 0x3F, 0xD3, 0x00,
        0x40, 0x8D, 0x14, 0x20, 0x00, 0xA1, 0xC8,
        0xDA, 0x12, 0x81, 0x7F, 0xD9, 0xF1, 0xDB,
        0x40, 0xA4, 0xA6, 0xAF
    };
    for (size_t i = 0; i < sizeof(init_seq); i++)
        oled_cmd(init_seq[i]);

    memset(fb, 0, sizeof(fb));
}

static void oled_flush(void)
{
    oled_cmd(0x21); oled_cmd(0); oled_cmd(127);
    oled_cmd(0x22); oled_cmd(0); oled_cmd(7);
    oled_data(fb, sizeof(fb));
}

static void oled_clear(void)
{
    memset(fb, 0, sizeof(fb));
}

static void oled_pixel(int x, int y)
{
    if (x < 0 || x >= 128 || y < 0 || y >= 64)
        return;
    fb[(y / 8) * 128 + x] |= (uint8_t)(1U << (y & 7));
}

static void oled_char(int x, int y, char c)
{
    if (c >= 'a' && c <= 'z')
        c = (char)(c - 'a' + 'A');

    unsigned idx;
    if (c == ' ')
        idx = 0;
    else if (c >= '!' && c <= '/')
        idx = (unsigned)(c - ' ');
    else if (c >= '0' && c <= '9')
        idx = 16U + (unsigned)(c - '0');
    else if (c >= 'A' && c <= 'Z')
        idx = 26U + (unsigned)(c - 'A');
    else if (c >= '[' && c <= '`')
        idx = 52U + (unsigned)(c - '[');
    else
        idx = 0;

    if (idx >= sizeof(font) / sizeof(font[0]))
        idx = 0;

    for (int col = 0; col < 5; col++) {
        uint8_t bits = font[idx][col];
        for (int row = 0; row < 7; row++)
            if (bits & (1U << row))
                oled_pixel(x + col, y + row);
    }
}

static void oled_text(int x, int y, const char *s)
{
    while (*s && x <= 122) {
        oled_char(x, y, *s++);
        x += 6;
    }
}

/* -------------------------- Message history -------------------------- */

typedef struct {
    uint32_t ric;
    unsigned baud;
    unsigned function;
    int8_t   rssi_dbm;
    uint8_t  _pad[3];
    float    lat;
    float    lon;
    uint32_t time_s;   /* Unix epoch from phone, 0 = unknown */
    char text[MESSAGE_SIZE];
} pager_message_t;

static pager_message_t history[HISTORY_COUNT];
static unsigned history_count = 0;
static unsigned history_head = 0;
static unsigned history_cursor;
static bool monitor_mode = MONITOR_MODE_DEFAULT;
static bool ble_enabled = BLE_DEFAULT_ENABLE;
static uint32_t ble_shown_passkey;
#if RFCAT_ENABLE
static bool rfcat_wanted = RFCAT_DEFAULT_ENABLE; /* persisted; actual state is pager_rfcat_active() */
#endif
#if RF_RAW_ENABLE && RF_LOG_ENABLE
static bool rf_log_active; /* blocks light sleep; see ui_allows_light_sleep() */
#endif
#if RF_RAW_ENABLE
static bool rf_stream_active; /* streaming capture to BLE; also blocks light sleep */
static uint16_t rf_stream_chunk[RF_STREAM_CHUNK_SIZE];
static bool rf_rec_active;    /* recording stream to SPIFFS binary .ook */
static FILE *rf_rec_file;
static uint32_t rf_rec_count;
static char rf_rec_fname[64];
#endif

/* RFHUNT and Script engine forward declarations (bodies defined later). */
#if RF_HUNT_ENABLE && RF_PRINCETON_ENABLE
static bool rf_hunt_active;
#endif
#if SCRIPT_ENABLE
typedef struct { FILE *f; bool active; TickType_t resume_at;
                 long loop_fpos[4]; uint32_t loop_rem[4]; int loop_sp;
                 int skip_depth; int if_depth;
                 int32_t v_pulses, v_decoded, v_code;
                 char v_proto[12]; } script_ctx_t;
static script_ctx_t sct;
#endif

/* Frequency analyzer state. */
#if FA_BINS > 0
static bool    rf_fa_active;
static bool    rf_fa_ble;        /* stream results over BLE after each sweep */
static int8_t  fa_rssi[FA_BINS];
static uint32_t fa_center_hz;
static uint32_t fa_step_hz;
static uint32_t rf_fa_saved_freq;
#endif

/* True if some other RF tool already owns the CC1101 for an extended
 * run -- the same "stop that first" rule the logger/hunt/FA/stream tools
 * already enforce on each other, now also covering the new generic
 * packet/bruteforce/rfcat-bridge commands below. Script-engine lines
 * aren't included here: the script itself dispatches ordinary commands,
 * which already check this on their own. */
static bool radio_tool_busy(void)
{
    return false
#if RF_RAW_ENABLE && RF_LOG_ENABLE
        || rf_log_active
#endif
#if RF_RAW_ENABLE
        || rf_stream_active || rf_rec_active
#endif
#if FA_BINS > 0
        || rf_fa_active
#endif
#if RF_HUNT_ENABLE && RF_PRINCETON_ENABLE
        || rf_hunt_active
#endif
#if RF_BRUTE_ENABLE
        || pager_brute_active()
#endif
#if AUDIO_ENABLE
        || pager_audio_active()
#endif
        ;
}

static unsigned ui_screen;
static unsigned menu_cursor;
static bool live_page;
static unsigned text_page;
static nvs_handle_t history_nvs;
static bool history_nvs_ready;
static bool light_sleep_enabled = LIGHT_SLEEP_DEFAULT_ENABLE;

/* GPS state pushed by the phone via the GPS BLE command.
 * Time is kept by the ESP32-H2 RTC (set once by the phone, then self-sufficient). */
static bool  wardrive_gps_valid;
static float wardrive_lat;
static float wardrive_lon;

/* Returns the current Unix epoch from the ESP32-H2 RTC.
 * Returns 0 when the clock has never been set (default boot epoch is 0 or small). */
static uint32_t rtc_now(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    /* Accept any time ≥ 2020-01-01 as "set"; otherwise the RTC hasn't been
     * synchronised yet and we return 0 so callers know the time is unknown. */
    return (tv.tv_sec >= 1577836800L) ? (uint32_t)tv.tv_sec : 0U;
}

#define MENU_ITEM_COUNT 13U

#define HISTORY_STORAGE_VERSION 2U        /* bumped: struct grew + moved to SPIFFS */
#define HISTORY_NVS_NAMESPACE "pager"
#define HISTORY_NVS_KEY "history"         /* kept for compat but no longer written */
#define OWN_RIC_NVS_KEY "own_ric"
#define SLEEP_NVS_KEY "sleep_en"
#define HISTORY_SPIFFS_PATH "/spiffs/history.bin"
#define PAGER_CSV_PATH      "/spiffs/pager.csv"

static void ui_render(void);
static void ui_note_activity(void);
static void tx_send_selected(void);

static void setting_save_u32(const char *key, uint32_t value)
{
    if (!history_nvs_ready)
        return;
    esp_err_t err = nvs_set_u32(history_nvs, key, value);
    if (err == ESP_OK)
        err = nvs_commit(history_nvs);
    if (err != ESP_OK)
        ESP_LOGE(TAG, "Could not save %s: %s", key, esp_err_to_name(err));
}

static void setting_save_u8(const char *key, uint8_t value)
{
    if (!history_nvs_ready)
        return;
    esp_err_t err = nvs_set_u8(history_nvs, key, value);
    if (err == ESP_OK)
        err = nvs_commit(history_nvs);
    if (err != ESP_OK)
        ESP_LOGE(TAG, "Could not save %s: %s", key, esp_err_to_name(err));
}

static void ui_set_my_ric(uint32_t ric)
{
    my_ric = ric;
    my_ric_preset_index = 0;
    for (unsigned i = 0; i < ric_preset_count; i++) {
        if (ric_presets[i].ric == ric) {
            my_ric_preset_index = i;
            break;
        }
    }
    setting_save_u32(OWN_RIC_VALUE_NVS_KEY, ric);
}

static void ui_select_next_my_ric(void)
{
    my_ric_preset_index = (my_ric_preset_index + 1U) % ric_preset_count;
    ui_set_my_ric(ric_presets[my_ric_preset_index].ric);
}

static void ui_toggle_ble(void)
{
    if (!pager_ble_supported())
        return;
    if (pager_ble_active()) {
        pager_ble_stop();
        ble_enabled = false;
    } else {
        ble_enabled = pager_ble_start() == ESP_OK;
    }
    setting_save_u8(BLE_NVS_KEY, ble_enabled ? 1U : 0U);
}

static void ui_toggle_light_sleep(void)
{
    light_sleep_enabled = !light_sleep_enabled;
    ESP_LOGI(TAG, "Light sleep %s", light_sleep_enabled ? "enabled" : "disabled");
    if (history_nvs_ready) {
        ESP_ERROR_CHECK(nvs_set_u8(history_nvs, SLEEP_NVS_KEY,
                                   light_sleep_enabled ? 1U : 0U));
        ESP_ERROR_CHECK(nvs_commit(history_nvs));
    }
}

static void history_storage_save(void)
{
    FILE *f = fopen(HISTORY_SPIFFS_PATH, "wb");
    if (!f) return;
    uint32_t hdr[3] = { HISTORY_STORAGE_VERSION,
                        (uint32_t)history_count, (uint32_t)history_head };
    fwrite(hdr, sizeof(uint32_t), 3, f);
    fwrite(history, sizeof(pager_message_t), HISTORY_COUNT, f);
    fclose(f);
}

#if AUDIO_ENABLE
static pager_audio_cfg_t audio_cfg;          /* defined (initialised) below */
#endif
static void history_storage_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
        err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    ESP_ERROR_CHECK(nvs_open(HISTORY_NVS_NAMESPACE, NVS_READWRITE,
                             &history_nvs));
    history_nvs_ready = true;

    uint8_t saved_pwr;
    if (nvs_get_u8(history_nvs, TXPOWER_NVS_KEY, &saved_pwr) == ESP_OK && saved_pwr < PAGER_TXPWR_COUNT)
        pager_txpower_set((pager_txpower_t)saved_pwr);
#if AUDIO_ENABLE
    /* Listen settings: squelch (stored +200), speaker mode|vol<<4, autotune */
    uint8_t a8;
    if (nvs_get_u8(history_nvs, "aud_sql", &a8) == ESP_OK) pager_audio_rx_squelch((int)a8 - 200);
    /* Buzzer speaker always boots OFF (it must not get in the way); only
     * its volume is remembered. */
    if (nvs_get_u8(history_nvs, "aud_spk", &a8) == ESP_OK) pager_audio_speaker(PAGER_SPK_OFF, a8 >> 4);
    if (nvs_get_u8(history_nvs, "aud_atune", &a8) == ESP_OK) pager_audio_rx_autotune(a8 != 0);
    /* Audio mode survives reboots (a silent revert to NFM made the phone's
     * 16/32 kHz audio play at half speed). */
    if (nvs_get_u8(history_nvs, "aud_mode", &a8) == ESP_OK && a8 < PAGER_AUDIO_MODE_COUNT &&
        a8 != PAGER_AUDIO_MODE_WFM) {                       /* WFM (~180 kHz) never sticks */
        audio_cfg.mode = (pager_audio_mode_t)a8;
        audio_cfg.deviation_hz = pager_audio_mode_default_dev(audio_cfg.mode);
    }
#endif

    uint8_t saved_ric_index;
    if (nvs_get_u8(history_nvs, OWN_RIC_NVS_KEY, &saved_ric_index) == ESP_OK &&
        saved_ric_index < ric_preset_count) {
        my_ric_preset_index = saved_ric_index;
        my_ric = ric_presets[my_ric_preset_index].ric;
    }

    uint32_t saved_ric;
    if (nvs_get_u32(history_nvs, OWN_RIC_VALUE_NVS_KEY, &saved_ric) == ESP_OK &&
        saved_ric <= 0x1FFFFFU) {
        my_ric = saved_ric;
        my_ric_preset_index = 0;
        for (unsigned i = 0; i < ric_preset_count; i++) {
            if (ric_presets[i].ric == saved_ric)
                my_ric_preset_index = i;
        }
    }

    uint32_t saved_freq;
    if (nvs_get_u32(history_nvs, FREQ_NVS_KEY, &saved_freq) == ESP_OK &&
        saved_freq >= TUNE_MIN_HZ && saved_freq <= TUNE_MAX_HZ)
        radio_frequency_hz = saved_freq;

    uint8_t saved_flag;
    if (nvs_get_u8(history_nvs, FILTER_NVS_KEY, &saved_flag) == ESP_OK)
        monitor_mode = saved_flag != 0U;
#if RFCAT_ENABLE
    if (nvs_get_u8(history_nvs, RFCAT_NVS_KEY, &saved_flag) == ESP_OK)
        rfcat_wanted = saved_flag != 0U;
#endif
    if (nvs_get_u8(history_nvs, BLE_NVS_KEY, &saved_flag) == ESP_OK)
        ble_enabled = saved_flag != 0U;

    uint8_t saved_sleep;
    if (nvs_get_u8(history_nvs, SLEEP_NVS_KEY, &saved_sleep) == ESP_OK)
        light_sleep_enabled = saved_sleep != 0U;

    /* History is now stored in SPIFFS, not NVS blobs. */
    FILE *hf = fopen(HISTORY_SPIFFS_PATH, "rb");
    if (!hf) return;
    uint32_t hdr[3];
    if (fread(hdr, sizeof(uint32_t), 3, hf) != 3 ||
        hdr[0] != HISTORY_STORAGE_VERSION ||
        hdr[1] > HISTORY_COUNT || hdr[2] >= HISTORY_COUNT) {
        fclose(hf);
        ESP_LOGW(TAG, "Saved history invalid or old format; starting fresh");
        return;
    }
    history_count = hdr[1];
    history_head  = hdr[2];
    fread(history, sizeof(pager_message_t), HISTORY_COUNT, hf);
    fclose(hf);
    for (unsigned i = 0; i < HISTORY_COUNT; i++)
        history[i].text[MESSAGE_SIZE - 1U] = '\0';
    ESP_LOGI(TAG, "Restored %u saved messages", history_count);
}

static void history_add(uint32_t ric, unsigned baud, unsigned function,
                        const char *text, int8_t rssi_dbm)
{
    if (!text || !text[0])
        return;
    if (!monitor_mode && ric != my_ric)
        return;

    pager_message_t *m = &history[history_head];
    m->ric      = ric;
    m->baud     = baud;
    m->function = function;
    m->rssi_dbm = rssi_dbm;
    m->lat      = wardrive_gps_valid ? wardrive_lat : 0.0f;
    m->lon      = wardrive_gps_valid ? wardrive_lon : 0.0f;
    m->time_s   = rtc_now();
    strlcpy(m->text, text, sizeof(m->text));

    history_head = (history_head + 1) % HISTORY_COUNT;
    if (history_count < HISTORY_COUNT)
        history_count++;

    history_cursor = 0;
    history_storage_save();

    /* Append to unlimited SPIFFS CSV for wardrive log. */
    uint32_t now = rtc_now();
    FILE *cf = fopen(PAGER_CSV_PATH, "a");
    if (cf) {
        if (wardrive_gps_valid)
            fprintf(cf, "%lu,%lu,%d,%u,%u,%.6f,%.6f,%lu,%s\n",
                    (unsigned long)ric, (unsigned long)radio_frequency_hz,
                    rssi_dbm, baud, function,
                    wardrive_lat, wardrive_lon, (unsigned long)now, text);
        else
            fprintf(cf, "%lu,%lu,%d,%u,%u,,,,%lu,%s\n",
                    (unsigned long)ric, (unsigned long)radio_frequency_hz,
                    rssi_dbm, baud, function, (unsigned long)now, text);
        fclose(cf);
    }

#if BLE_NOTIFY_RX
    if (BLE_NOTIFY_ALL_RICS || ric == my_ric) {
        pager_ble_printf("RX %lu F%u %s\n", (unsigned long)ric, function, text);
        if (wardrive_gps_valid || now)
            pager_ble_printf("RXGPS RIC=%lu FREQ=%lu RSSI=%d LAT=%.6f LON=%.6f TIME=%lu\n",
                             (unsigned long)ric, (unsigned long)radio_frequency_hz,
                             rssi_dbm, wardrive_lat, wardrive_lon, (unsigned long)now);
    }
#endif
    ESP_LOGI(TAG, "PAGER RIC=%lu function=%u baud=%u RSSI=%d: %s",
             (unsigned long)ric, function, baud, rssi_dbm, text);
    if (oled_is_on) {
        ui_note_activity();
        ui_render();
    }
}

#define POCSAG_SYNC 0x7CD215D8UL
#define POCSAG_IDLE 0x7A89C197UL
/* ---------------------------- POCSAG decode --------------------------- */

typedef enum {
    RATE_UNKNOWN = 0,
    RATE_512 = 512,
    RATE_1200 = 1200,
    RATE_2400 = 2400
} baud_t;

static baud_t current_baud = RATE_UNKNOWN;
static TickType_t baud_detected_at;
static uint32_t bit_period_q16;
static uint32_t phase_q16;

static uint32_t edge_samples;
static unsigned hit512, hit1200, hit2400;
static uint8_t last_sample;
static uint32_t observed_edges;
static unsigned best_baud_run;     /* longest run of in-window edges this status period */
static uint32_t edges_in_window;   /* edges whose spacing fit any baud window */
static uint32_t edge_period_sum;
static uint32_t edge_period_min = UINT32_MAX;
static uint32_t edge_period_max;
static unsigned edge_period_count;

static uint32_t sync_shift;
static unsigned sync_bits;
static bool batch_locked;
static bool invert_bits;

static uint32_t codeword_shift;
static unsigned codeword_bits;
static unsigned batch_word_index;

static uint32_t current_ric;
static unsigned current_function;
static bool message_active;
static char message[MESSAGE_SIZE];
static size_t message_len;

static uint32_t alpha_acc;
static unsigned alpha_nbits;

static unsigned numeric_nibble_count;
static const char numeric_chars[16] = {
    '0','1','2','3','4','5','6','7',
    '8','9','U',' ','-','[',']','?'
};

enum {
    UI_LIVE,
    UI_HISTORY,
    UI_MENU,
    UI_TUNE,
    UI_TX,
    UI_RF,     /* "RF TOOLS": one-button access to the logger/scan/replay */
    UI_RFLOG,  /* browse the saved RF log, same pattern as UI_HISTORY */
    UI_FA,     /* frequency analyzer / spectrum view */
    UI_FS,     /* browse saved files (.sub/.ook) or scripts (.scr) */
    UI_AUDIO   /* music mode: NFM tones/tunes/stream out of the CC1101 */
};

/* Main-menu rows, most-used first (the old order buried RF tools, the
 * modulation mode and the frequency behind settings). */
enum {
    MENU_LIVE, MENU_RF, MENU_MODE, MENU_FREQ, MENU_POWER, MENU_AUDIO, MENU_TX,
    MENU_HISTORY, MENU_FILTER, MENU_MYRIC, MENU_SLEEP, MENU_BLE, MENU_BACK
};

static TickType_t page_alert_until;
static TickType_t alert_toggle_at;
static bool alert_led_on;
static bool alert_output_state;
static bool alert_output_initialized;
static unsigned menu_return_screen;
static uint32_t tune_candidate_hz;
static unsigned menu_scroll;
static unsigned rf_action_index;
static unsigned rf_preset_index;   /* cursor for the on-device modulation-preset cycle */
static unsigned audio_item;        /* cursor on the MUSIC screen */
#if AUDIO_ENABLE
static pager_audio_cfg_t audio_cfg = {
    .freq_hz = AUDIO_DEFAULT_FREQ_HZ,
    .deviation_hz = AUDIO_DEFAULT_DEV_HZ,
    .ctcss_dhz = 0,
    .max_s = AUDIO_MAX_S,
    .mode = PAGER_AUDIO_MODE_NFM,
};
static bool audio_ensure_tx(bool voice);
/* Music/walkie frequency: 0 = follow the global radio frequency (FREQ /
 * the phone's radio bar), else "AUDIO FREQ <MHz>" override. */
static uint32_t audio_freq_override = AUDIO_DEFAULT_FREQ_HZ;
static uint32_t audio_freq(void);
static void audio_stop_all(void);
static bool audio_start_rx(uint32_t freq_hz);
static bool audio_play(const char *what);
static char audio_err[48] = ""; /* why the last audio start failed */
static bool audio_override;     /* user accepted the SRD warning this session */
static uint32_t audio_warn_tick; /* on-device: SEL again within 10 s = override */
#endif
static unsigned rflog_cursor;
static char rf_status_text[32] = "TAP: NEXT; HOLD: GO";

/* On-device file / script browser (UI_FS). */
#define FS_BROWSE_MAX 24
static char fs_names[FS_BROWSE_MAX][40];
static unsigned fs_count;
static unsigned fs_cursor;
static bool fs_is_scripts;          /* true = listing .scr, false = .sub/.ook/.txt */
static char fs_preview[160];        /* first bytes of a .txt note, shown on the OLED */
static bool fs_preview_active;      /* true while a .txt peek is on screen */
static void fs_browse_load(bool scripts);
static void fs_execute(bool long_press);
static void ui_draw_fs(void);

typedef enum {
    BUTTON_BOOT,
    BUTTON_UP,
    BUTTON_DOWN,
    BUTTON_SELECT,
    BUTTON_COUNT
} ui_button_id_t;

typedef struct {
    gpio_num_t pin;
    int last_level;
    bool down;
    TickType_t debounce_at;
    TickType_t pressed_at;
} ui_button_state_t;

static ui_button_state_t ui_buttons[BUTTON_COUNT] = {
    [BUTTON_BOOT] = {.pin = PIN_BUTTON_BOOT, .last_level = 1},
    [BUTTON_UP] = {.pin = PIN_BUTTON_UP, .last_level = 1},
    [BUTTON_DOWN] = {.pin = PIN_BUTTON_DOWN, .last_level = 1},
    [BUTTON_SELECT] = {.pin = PIN_BUTTON_SELECT, .last_level = 1},
};

static pager_message_t *history_at_age(unsigned age)
{
    if (age >= history_count)
        return NULL;
    unsigned index = (history_head + HISTORY_COUNT - 1U - age)
                     % HISTORY_COUNT;
    return &history[index];
}

static void ui_note_activity(void)
{
    ui_last_activity = xTaskGetTickCount();
    oled_power_on();
}

static unsigned text_page_count(size_t length)
{
    return length ? (unsigned)((length + 83U) / 84U) : 1U;
}

static void oled_draw_text_page(int y, const char *text, unsigned page)
{
    size_t offset = (size_t)page * 84U;
    size_t length = strlen(text);
    if (offset >= length)
        return;

    text += offset;
    for (unsigned row = 0; row < 4U && *text; row++) {
        char line[22];
        size_t count = strnlen(text, 21U);
        memcpy(line, text, count);
        line[count] = '\0';
        oled_text(0, y + (int)row * 8, line);
        text += count;
    }
}

static void ui_draw_live(void)
{
    char line[32];
    oled_text(0, 0, monitor_mode ? "POCSAG MONITOR" : "MY PAGER");
#if BATTERY_MONITOR_ENABLE
    if (battery_voltage_valid) {
        unsigned battery_percent = battery_percent_now();
        snprintf(line, sizeof(line), "RIC %lu BAT %u%%",
                 (unsigned long)my_ric, battery_percent);
    } else {
        snprintf(line, sizeof(line), "RIC %lu BAT --", (unsigned long)my_ric);
    }
#else
    snprintf(line, sizeof(line), "RIC %lu", (unsigned long)my_ric);
#endif
    oled_text(0, 9, line);
    if (pager_ble_active())
        oled_text(110, 0, pager_ble_authorized() ? "BT*" : "BT");

    if (live_page && message_active) {
        unsigned pages = text_page_count(message_len);
        if (text_page >= pages)
            text_page = 0;
        snprintf(line, sizeof(line), "RX %lu F%u %u/%u",
                 (unsigned long)current_ric, current_function,
                 text_page + 1U, pages);
        oled_text(0, 18, line);
        oled_draw_text_page(27, message, text_page);
        return;
    }

    pager_message_t *latest = history_at_age(0);
    if (latest) {
        snprintf(line, sizeof(line), "LAST %lu F%u",
                 (unsigned long)latest->ric, latest->function);
        oled_text(0, 20, line);
        unsigned pages = text_page_count(strlen(latest->text));
        if (text_page >= pages)
            text_page = 0;
        snprintf(line, sizeof(line), "PAGE %u/%u", text_page + 1U, pages);
        oled_text(78, 20, line);
        oled_draw_text_page(31, latest->text, text_page);
    } else {
        oled_text(0, 25, display_baud ? "WAITING FOR PAGE" : "WAITING FOR RF");
    }
}

static void ui_draw_history(void)
{
    char line[24];
    pager_message_t *entry = history_at_age(history_cursor);
    oled_text(0, 0, "MESSAGE HISTORY");
    if (!entry) {
        oled_text(0, 18, "NO SAVED PAGES");
        oled_text(0, 52, "HOLD FOR MENU");
        return;
    }

    snprintf(line, sizeof(line), "%u/%u RIC %lu", history_cursor + 1U,
             history_count, (unsigned long)entry->ric);
    oled_text(0, 10, line);
    snprintf(line, sizeof(line), "F%u %u BAUD", entry->function, entry->baud);
    oled_text(0, 19, line);
    unsigned pages = text_page_count(strlen(entry->text));
    if (text_page >= pages)
        text_page = 0;
    snprintf(line, sizeof(line), "PAGE %u/%u", text_page + 1U, pages);
    oled_text(78, 19, line);
    oled_draw_text_page(30, entry->text, text_page);
}

static void ui_draw_menu(void)
{
    static const uint8_t cursor_rows[7] = {
        0x01, 0x02, 0x04, 0x08, 0x04, 0x02, 0x01
    };
    char frequency_item[24];
    snprintf(frequency_item, sizeof(frequency_item), "FREQ %lu.%03lu MHZ",
             (unsigned long)(radio_frequency_hz / 1000000UL),
             (unsigned long)((radio_frequency_hz / 1000UL) % 1000UL));
    char own_ric_item[24];
    snprintf(own_ric_item, sizeof(own_ric_item), "MY RIC %lu",
             (unsigned long)my_ric);
    const char *ble_item = !pager_ble_supported() ? "BLE: NOT BUILT" :
        !pager_ble_active() ? "BLE: OFF" :
        pager_ble_authorized() ? "BLE: PHONE LINKED" :
        pager_ble_connected() ? "BLE: PAIRING" : NULL;
    char ble_adv_item[28];
    if (!ble_item) {   /* advertising: show which name to pick on the phone */
        snprintf(ble_adv_item, sizeof(ble_adv_item), "BLE %s", pager_ble_name());
        ble_item = ble_adv_item;
    }
    char power_item[24];
    snprintf(power_item, sizeof(power_item), "TX POWER %s", pager_txpower_name(pager_txpower_get()));
    char mode_item[24];
    snprintf(mode_item, sizeof(mode_item), "MODE: %s",
             cc1101_preset_count() ? cc1101_preset_name(rf_preset_index) : "-");
    const char *items[MENU_ITEM_COUNT] = {
        [MENU_LIVE] = "LIVE DISPLAY",
        [MENU_RF] = "RF TOOLS",
        [MENU_MODE] = mode_item,
        [MENU_FREQ] = frequency_item,
        [MENU_POWER] = power_item,
        [MENU_AUDIO] = AUDIO_ENABLE ? "MUSIC (NFM TX)" : "MUSIC: NOT BUILT",
        [MENU_TX] = "PAGE TX PRESETS",
        [MENU_HISTORY] = "MESSAGE HISTORY",
        [MENU_FILTER] = monitor_mode ? "FILTER: ALL RIC" : "FILTER: MY RIC",
        [MENU_MYRIC] = own_ric_item,
        [MENU_SLEEP] = light_sleep_enabled ? "SLEEP: ON" : "SLEEP: OFF (USB)",
        [MENU_BLE] = ble_item,
        [MENU_BACK] = "BACK",
    };
    char title[24];
    snprintf(title, sizeof(title), "MENU %u/%u", menu_cursor + 1U, MENU_ITEM_COUNT);
    oled_text(0, 0, title);
    for (unsigned row = 0; row < 5U; row++) {
        unsigned item = menu_scroll + row;
        if (item >= MENU_ITEM_COUNT)
            break;
        int y = 8 + (int)row * 8;
        if (item == menu_cursor) {
            for (int row = 0; row < 7; row++) {
                for (int col = 0; col < 5; col++) {
                    if (cursor_rows[row] & (1U << col))
                        oled_pixel(col, y + row);
                }
            }
        }
        oled_text(8, y, items[item]);
    }
    oled_text(0, 49, "UP/DN MOVE; SEL OK");
    oled_text(0, 57, "BOOT TAP NEXT / HOLD");
}

#if AUDIO_ENABLE
/* MUSIC rows: every built-in tune, then the fixed actions below. */
enum { AUDIO_ROW_TONE, AUDIO_ROW_STREAM, AUDIO_ROW_RX, AUDIO_ROW_POWER, AUDIO_ROW_MODE, AUDIO_ROW_STOP, AUDIO_FIXED_ROWS };
static unsigned audio_row_count(void) { return pager_audio_tune_count() + AUDIO_FIXED_ROWS; }

static void ui_draw_audio(void)
{
    char line[28];
    snprintf(line, sizeof(line), "MUSIC %lu.%03lu NFM",
             (unsigned long)(audio_freq() / 1000000UL),
             (unsigned long)((audio_freq() / 1000UL) % 1000UL));
    oled_text(0, 0, line);
    unsigned tunes = pager_audio_tune_count();
    if (audio_item < tunes) {
        snprintf(line, sizeof(line), "PLAY: %s", pager_audio_tune_name(audio_item));
    } else {
        switch (audio_item - tunes) {
        case AUDIO_ROW_TONE:   strlcpy(line, "TEST TONE 1 KHZ", sizeof(line)); break;
        case AUDIO_ROW_STREAM: strlcpy(line, "STREAM FROM PHONE", sizeof(line)); break;
        case AUDIO_ROW_RX:     strlcpy(line, "RX AUDIO TO PHONE", sizeof(line)); break;
        case AUDIO_ROW_POWER:
            snprintf(line, sizeof(line), "TX POWER: %s", pager_txpower_name(pager_txpower_get()));
            break;
        case AUDIO_ROW_MODE:
            snprintf(line, sizeof(line), "MODE: %s %luK", pager_audio_mode_name(audio_cfg.mode),
                     (unsigned long)(pager_audio_mode_rate(audio_cfg.mode) / 1000U));
            break;
        default:               strlcpy(line, "STOP", sizeof(line)); break;
        }
    }
    oled_text(0, 14, line);
    snprintf(line, sizeof(line), "%u/%u", (audio_item + 1U) % 100U, audio_row_count() % 100U);
    oled_text(104, 14, line);
    oled_text(0, 30, pager_audio_active() ? "ON AIR" : "OFF AIR");
    if (!pager_audio_active() && !strncmp(audio_err, "REG ", 4)) {
        oled_text(0, 39, audio_err + 4);
        oled_text(0, 49, "!! SEL AGAIN = TX ANYWAY");
    } else {
        oled_text(0, 39, pager_audio_status());
        oled_text(0, 49, "UP/DN PICK; SEL GO");
    }
    oled_text(0, 57, "BOOT TAP NEXT / HOLD");
}

static void audio_execute(void)
{
    unsigned tunes = pager_audio_tune_count();
    /* A regulatory warning is on screen: pressing SEL again within 10 s
     * means "transmit anyway" (one shot, like the phone's dialog). */
    bool was_override = audio_override;
    if (!strncmp(audio_err, "REG ", 4) && xTaskGetTickCount() - audio_warn_tick < pdMS_TO_TICKS(10000))
        audio_override = true;
    audio_err[0] = '\0';
    if (audio_item < tunes) {
        char idx[12];
        snprintf(idx, sizeof(idx), "%u", audio_item);
        audio_play(idx);
    } else switch (audio_item - tunes) {
    case AUDIO_ROW_TONE:
        if (audio_ensure_tx(false)) pager_audio_tone(1000U);
        break;
    case AUDIO_ROW_STREAM:
        if (audio_ensure_tx(false)) pager_audio_stream_begin();
        break;
    case AUDIO_ROW_RX:
        audio_start_rx(audio_freq());
        break;
    case AUDIO_ROW_POWER:
        txpower_step();
        break;
    case AUDIO_ROW_MODE:
        audio_cfg.mode = (pager_audio_mode_t)((audio_cfg.mode + 1U) % PAGER_AUDIO_MODE_COUNT);
        if (audio_cfg.mode != PAGER_AUDIO_MODE_WFM) setting_save_u8("aud_mode", (uint8_t)audio_cfg.mode);
        audio_cfg.deviation_hz = pager_audio_mode_default_dev(audio_cfg.mode);
        break;
    default:
        audio_stop_all();
        break;
    }
    if (!strncmp(audio_err, "REG ", 4)) audio_warn_tick = xTaskGetTickCount();
    audio_override = was_override;
}
#endif /* AUDIO_ENABLE */

static void ui_draw_tune(void)
{
    char line[24];
    oled_text(0, 0, "RECEIVER TUNING");
    snprintf(line, sizeof(line), "%lu.%03lu MHZ",
             (unsigned long)(tune_candidate_hz / 1000000UL),
             (unsigned long)((tune_candidate_hz / 1000UL) % 1000UL));
    oled_text(0, 19, line);
    oled_text(0, 32, "STEP 25 KHZ");
    oled_text(0, 49, "TAP NEXT / HOLD SET");
}

static void ui_draw_tx(void)
{
    char line[24];
    const ric_preset_t *target = &ric_presets[tx_ric_preset_index];
    const tx_message_preset_t *preset = &tx_message_presets[tx_message_index];
    oled_text(0, 0, POCSAG_TX_ENABLE ? "TX TEST PRESETS" : "TX DISABLED BUILD");
    snprintf(line, sizeof(line), "TO %s", target->label);
    oled_text(0, 12, line);
    snprintf(line, sizeof(line), "RIC %lu", (unsigned long)target->ric);
    oled_text(0, 21, line);
    snprintf(line, sizeof(line), "MSG %s", preset->label);
    oled_text(0, 27, line);
    oled_text(0, 36, preset->system_status ? "LIVE SYSTEM SNAPSHOT" : preset->text);
    oled_text(0, 45, "UP/DN RIC; SEL MSG");
    oled_text(0, 55, POCSAG_TX_ENABLE ? tx_status_text : "TX OFF IN BUILD CONFIG");
}

#define RF_ACTION_COUNT 14U
/* Display order of the RF TOOLS actions (values are the action ids used by
 * rf_action_label()/rf_tools_execute()). Mode select and the everyday
 * capture/replay tools come first; maintenance and novelty last. */
static const uint8_t rf_order[RF_ACTION_COUNT] = {
    8,  /* MOD: preset          */
    9,  /* WAIT + CAPTURE        */
    1,  /* SCAN + DECODE         */
    2,  /* REPLAY LAST SCAN      */
    12, /* BROWSE FILES          */
    11, /* HUNTER                */
    10, /* RECORD                */
    0,  /* LOGGER                */
    3,  /* VIEW SAVED LOG        */
    13, /* RUN SCRIPT            */
    4,  /* CLEAR SAVED LOG       */
    6,  /* RFCAT                 */
    7,  /* BUZZER TEST           */
    5,  /* GIMMICK ROLL REPLAY   */
};
static const char *rf_action_label(unsigned index)
{
#if !RF_RAW_ENABLE
    (void)index;
    return "RF: NOT BUILT";
#else
    switch (index) {
    case 0:
#if RF_LOG_ENABLE
        return rf_log_active ? "LOGGER: STOP" : "LOGGER: START";
#else
        return "LOGGER: NOT BUILT";
#endif
    case 1: return "SCAN + DECODE";
    case 2: return "REPLAY LAST SCAN";
    case 3: return "VIEW SAVED LOG";
    case 4: return "CLEAR SAVED LOG";
    case 5: return "GIMMICK ROLL REPLAY";
    case 6:
#if RFCAT_ENABLE
        return pager_rfcat_active() ? "RFCAT: STOP" : "RFCAT: START";
#else
        return "RFCAT: NOT BUILT";
#endif
    case 7:
#if BUZZER_ENABLE
        return "BUZZER TEST";
#else
        return "BUZZER: NOT BUILT";
#endif
    case 8: {
        static char pbuf[28];
        snprintf(pbuf, sizeof(pbuf), "MOD: %s", cc1101_preset_name(rf_preset_index));
        return pbuf;
    }
    case 9: return "WAIT + CAPTURE";
    case 10: return rf_rec_active ? "RECORD: STOP" : "RECORD: START";
    case 11:
#if RF_HUNT_ENABLE && RF_PRINCETON_ENABLE
        return rf_hunt_active ? "HUNTER: STOP" : "HUNTER: START";
#else
        return "HUNTER: NOT BUILT";
#endif
    case 12: return "BROWSE FILES";
    case 13:
#if SCRIPT_ENABLE
        return "RUN SCRIPT";
#else
        return "SCRIPTS: NOT BUILT";
#endif
    default: return "";
    }
#endif /* RF_RAW_ENABLE */
}

static void ui_draw_rf(void)
{
    char head[28];
    snprintf(head, sizeof(head), "RF %lu.%03lu %s",
             (unsigned long)(radio_frequency_hz / 1000000UL),
             (unsigned long)((radio_frequency_hz / 1000UL) % 1000UL),
             cc1101_preset_count() ? cc1101_preset_name(rf_preset_index) : "");
    oled_text(0, 0, head);
    char pos[12];
    snprintf(pos, sizeof(pos), "%u/%u", rf_action_index + 1U, RF_ACTION_COUNT);
    oled_text(104, 0, pos);
    oled_text(0, 16, rf_action_label(rf_order[rf_action_index]));
    oled_text(0, 32, rf_status_text);
    oled_text(0, 49, "UP/DN ACTION; SEL GO");
    oled_text(0, 57, "BOOT TAP NEXT / HOLD");
}

#if FA_BINS > 0
static void ui_draw_fa(void)
{
    char line[24];
    snprintf(line, sizeof(line), "SPECTRUM %lu.%02luM",
             (unsigned long)(fa_center_hz / 1000000UL),
             (unsigned long)((fa_center_hz / 10000UL) % 100UL));
    oled_text(0, 0, line);

    for (unsigned b = 0; b < FA_BINS; b++) {
        int rssi = fa_rssi[b];
        if (rssi < FA_RSSI_MIN) rssi = FA_RSSI_MIN;
        if (rssi > FA_RSSI_MAX) rssi = FA_RSSI_MAX;
        int bar_h = (rssi - FA_RSSI_MIN) * 54 / (FA_RSSI_MAX - FA_RSSI_MIN);
        if (bar_h < 0)  bar_h = 0;
        if (bar_h > 54) bar_h = 54;
        int x = (int)b * 2;
        for (int y = 63; y >= 64 - bar_h; y--) {
            oled_pixel(x,     y);
            oled_pixel(x + 1, y);
        }
    }
}
#endif /* FA_BINS > 0 */

/* Defined later, once the RF log storage below exists; forward-declared
 * near the other early UI prototypes so ui_render()/ui_short_press() can
 * reach them here. */
#if RF_RAW_ENABLE && RF_LOG_ENABLE
static void ui_draw_rflog(void);
static unsigned rf_log_count;
#endif
static void rf_tools_execute(void);

static void ui_render(void)
{
    if (!oled_is_on)
        return;
    oled_clear();
    uint32_t pin = pager_ble_passkey();
    if (pin) {
        char pin_line[24];
        snprintf(pin_line, sizeof(pin_line), "PIN %06lu", (unsigned long)pin);
        oled_text(0, 0, "BLE PAIRING REQUEST");
        oled_text(0, 20, "ENTER THIS PIN ON");
        oled_text(0, 29, "YOUR PHONE:");
        oled_text(0, 44, pin_line);
        oled_flush();
        return;
    }
    if (ui_screen == UI_MENU)
        ui_draw_menu();
    else if (ui_screen == UI_HISTORY)
        ui_draw_history();
    else if (ui_screen == UI_TUNE)
        ui_draw_tune();
    else if (ui_screen == UI_TX)
        ui_draw_tx();
    else if (ui_screen == UI_RF)
        ui_draw_rf();
#if RF_RAW_ENABLE && RF_LOG_ENABLE
    else if (ui_screen == UI_RFLOG)
        ui_draw_rflog();
#endif
#if FA_BINS > 0
    else if (ui_screen == UI_FA)
        ui_draw_fa();
#endif
    else if (ui_screen == UI_FS)
        ui_draw_fs();
#if AUDIO_ENABLE
    else if (ui_screen == UI_AUDIO)
        ui_draw_audio();
#endif
    else
        ui_draw_live();
    if (hold_cue_visible) {
        memset(&fb[7U * 128U], 0, 128U);
        oled_text(0, 56, hold_cue_button == BUTTON_BOOT
                         ? "RELEASE TO CONTINUE"
                         : "RELEASE TO SELECT");
    }
    oled_flush();
}

static void oled_draw_history(void)
{
    if (oled_is_on)
        ui_render();
}

static void ui_move_menu(int direction)
{
    menu_cursor = direction < 0
        ? (menu_cursor + MENU_ITEM_COUNT - 1U) % MENU_ITEM_COUNT
        : (menu_cursor + 1U) % MENU_ITEM_COUNT;
    if (menu_cursor < menu_scroll)
        menu_scroll = menu_cursor;
    else if (menu_cursor >= menu_scroll + 5U)
        menu_scroll = menu_cursor - 4U;
}

static void ui_next_tx_message(void)
{
    tx_message_index = (tx_message_index + 1U) % tx_message_preset_count;
}

static void ui_short_press(void)
{
    ui_note_activity();
    if (ui_screen == UI_MENU) {
        ui_move_menu(1);
    } else if (ui_screen == UI_TUNE) {
        tune_candidate_hz += TUNE_STEP_HZ;
        if (tune_candidate_hz > TUNE_MAX_HZ)
            tune_candidate_hz = TUNE_MIN_HZ;
    } else if (ui_screen == UI_TX) {
        ui_next_tx_message();
    } else if (ui_screen == UI_RF) {
        rf_action_index = (rf_action_index + 1U) % RF_ACTION_COUNT;
#if AUDIO_ENABLE
    } else if (ui_screen == UI_AUDIO) {
        audio_item = (audio_item + 1U) % audio_row_count();
#endif
#if RF_RAW_ENABLE && RF_LOG_ENABLE
    } else if (ui_screen == UI_RFLOG) {
        if (rf_log_count)
            rflog_cursor = (rflog_cursor + 1U) % rf_log_count;
#endif
    } else if (ui_screen == UI_FS) {
        if (fs_preview_active) fs_preview_active = false;   /* tap backs out of a note */
        else if (fs_count)
            fs_cursor = (fs_cursor + 1U) % fs_count;
    } else if (ui_screen == UI_LIVE) {
        if (live_page && message_active &&
            text_page + 1U < text_page_count(message_len)) {
            text_page++;
        } else {
            ui_screen = UI_HISTORY;
            history_cursor = 0;
            text_page = 0;
        }
    } else if (history_count) {
        pager_message_t *entry = history_at_age(history_cursor);
        if (entry && text_page + 1U < text_page_count(strlen(entry->text))) {
            text_page++;
        } else {
            history_cursor = (history_cursor + 1U) % history_count;
            text_page = 0;
        }
    } else {
        ui_screen = UI_LIVE;
    }
    ui_render();
}

static void ui_long_press(void)
{
    ui_note_activity();
    if (ui_screen == UI_TX) {
        tx_send_selected();
        ui_render();
        return;
    }
    if (ui_screen == UI_TUNE) {
        radio_frequency_hz = cc1101_retune(tune_candidate_hz);
        setting_save_u32(FREQ_NVS_KEY, radio_frequency_hz);
        ui_screen = UI_MENU;
        ui_render();
        return;
    }
    if (ui_screen == UI_RF) {
        rf_tools_execute();
        ui_render();
        return;
    }
#if AUDIO_ENABLE
    if (ui_screen == UI_AUDIO) {
        audio_execute();
        ui_render();
        return;
    }
#endif
    if (ui_screen != UI_MENU) {
        /* The cursor is kept where it was: re-entering the tool you just
         * left is one hold, not a scroll through the whole list. */
        menu_return_screen = ui_screen;
        ui_screen = UI_MENU;
        ui_render();
        return;
    }

    switch (menu_cursor) {
    case MENU_FILTER:
        monitor_mode = !monitor_mode;
        history_count = 0;
        history_head = 0;
        history_cursor = 0;
        text_page = 0;
        history_storage_save();
        setting_save_u8(FILTER_NVS_KEY, monitor_mode ? 1U : 0U);
        break;
    case MENU_FREQ:
        tune_candidate_hz = radio_frequency_hz;
        ui_screen = UI_TUNE;
        break;
    case MENU_POWER:                      /* global: every transmitter uses it */
        txpower_step();
        break;
    case MENU_MYRIC:
        ui_select_next_my_ric();
        break;
    case MENU_TX:
        tx_ric_preset_index = my_ric_preset_index;
        tx_message_index = 0;
        ui_screen = UI_TX;
        break;
    case MENU_RF:
        strlcpy(rf_status_text, "TAP: NEXT; HOLD: GO", sizeof(rf_status_text));
        ui_screen = UI_RF;                /* keeps the last-used action */
        break;
    case MENU_MODE:                       /* cycle + apply the modulation preset */
        if (cc1101_preset_count()) {
            rf_preset_index = (rf_preset_index + 1U) % cc1101_preset_count();
            cc1101_apply_preset(rf_preset_index);
        }
        break;
    case MENU_AUDIO:
#if AUDIO_ENABLE
        ui_screen = UI_AUDIO;
#endif
        break;
    case MENU_LIVE:
        ui_screen = UI_LIVE;
        break;
    case MENU_HISTORY:
        ui_screen = UI_HISTORY;
        history_cursor = 0;
        text_page = 0;
        break;
    case MENU_SLEEP:
        ui_toggle_light_sleep();
        break;
    case MENU_BLE:
        ui_toggle_ble();
        break;
    default:
        ui_screen = menu_return_screen;
        break;
    }
    ui_render();
}

static void ui_handle_button(ui_button_id_t button, bool long_press)
{
    if (button == BUTTON_BOOT) {
        if (long_press)
            ui_long_press();
        else
            ui_short_press();
        return;
    }

    if (button == BUTTON_SELECT) {
        if (ui_screen == UI_TX) {
            if (long_press)
                tx_send_selected();
            else
                ui_next_tx_message();
            ui_note_activity();
            ui_render();
        } else if (ui_screen == UI_RF) {
            if (long_press)
                rf_tools_execute();
            else
                rf_action_index = (rf_action_index + 1U) % RF_ACTION_COUNT;
            ui_note_activity();
            ui_render();
        } else if (ui_screen == UI_FS) {
            fs_execute(long_press);
            ui_note_activity();
            ui_render();
#if AUDIO_ENABLE
        } else if (ui_screen == UI_AUDIO) {
            if (long_press)
                audio_execute();
            else
                audio_item = (audio_item + 1U) % audio_row_count();
            ui_note_activity();
            ui_render();
#endif
        } else if (ui_screen == UI_MENU || ui_screen == UI_TUNE) {
            ui_long_press();
        } else if (ui_screen == UI_HISTORY) {
            ui_screen = UI_LIVE;
            ui_note_activity();
            ui_render();
        } else {
            ui_screen = UI_HISTORY;
            history_cursor = 0;
            text_page = 0;
            ui_note_activity();
            ui_render();
        }
        return;
    }

    ui_note_activity();
    if (ui_screen == UI_MENU) {
        if (button == BUTTON_UP)
            ui_move_menu(-1);
        else
            ui_move_menu(1);
    } else if (ui_screen == UI_TUNE) {
        if (button == BUTTON_UP) {
            tune_candidate_hz = tune_candidate_hz <= TUNE_MIN_HZ + TUNE_STEP_HZ
                ? TUNE_MAX_HZ : tune_candidate_hz - TUNE_STEP_HZ;
        } else {
            tune_candidate_hz = tune_candidate_hz >= TUNE_MAX_HZ
                ? TUNE_MIN_HZ : tune_candidate_hz + TUNE_STEP_HZ;
        }
    } else if (ui_screen == UI_TX) {
        if (button == BUTTON_UP)
            tx_ric_preset_index = (tx_ric_preset_index + ric_preset_count - 1U)
                                  % ric_preset_count;
        else
            tx_ric_preset_index = (tx_ric_preset_index + 1U) % ric_preset_count;
    } else if (ui_screen == UI_RF) {
        rf_action_index = button == BUTTON_UP
            ? (rf_action_index + RF_ACTION_COUNT - 1U) % RF_ACTION_COUNT
            : (rf_action_index + 1U) % RF_ACTION_COUNT;
#if AUDIO_ENABLE
    } else if (ui_screen == UI_AUDIO) {
        audio_item = button == BUTTON_UP
            ? (audio_item + audio_row_count() - 1U) % audio_row_count()
            : (audio_item + 1U) % audio_row_count();
#endif
#if RF_RAW_ENABLE && RF_LOG_ENABLE
    } else if (ui_screen == UI_RFLOG) {
        if (rf_log_count)
            rflog_cursor = button == BUTTON_UP
                ? (rflog_cursor + rf_log_count - 1U) % rf_log_count
                : (rflog_cursor + 1U) % rf_log_count;
#endif
    } else if (ui_screen == UI_FS) {
        if (fs_preview_active) fs_preview_active = false;   /* back out of a note */
        else if (fs_count)
            fs_cursor = button == BUTTON_UP
                ? (fs_cursor + fs_count - 1U) % fs_count
                : (fs_cursor + 1U) % fs_count;
    } else if (history_count) {
        if (ui_screen == UI_LIVE) {
            ui_screen = UI_HISTORY;
            history_cursor = 0;
        } else if (button == BUTTON_UP) {
            history_cursor = (history_cursor + 1U) % history_count;
        } else {
            history_cursor = (history_cursor + history_count - 1U)
                             % history_count;
        }
        text_page = 0;
    }
    ui_render();
}

static void ui_poll_button(void)
{
    TickType_t now = xTaskGetTickCount();
    for (unsigned i = 0; i < BUTTON_COUNT; i++) {
        ui_button_state_t *button = &ui_buttons[i];
        int level = gpio_get_level(button->pin);
        if (level != button->last_level) {
            button->last_level = level;
            button->debounce_at = now;
            continue;
        }
        if (now - button->debounce_at < pdMS_TO_TICKS(BUTTON_DEBOUNCE_MS))
            continue;

        if (level == 0 && !button->down) {
            button->down = true;
            button->pressed_at = now;
#if BUZZER_ENABLE && BUZZER_BUTTON_FEEDBACK_ENABLE
            pager_buzzer_beep(BUZZER_FREQ_HZ, 15U);
#endif
        } else if (level != 0 && button->down) {
            button->down = false;
            if (hold_cue_visible && hold_cue_button == i) {
                hold_cue_visible = false;
                ui_render();
            }
            bool long_press = now - button->pressed_at >= pdMS_TO_TICKS(BUTTON_LONG_PRESS_MS);
            ui_handle_button((ui_button_id_t)i, long_press);
        } else if (level == 0 && button->down &&
                   (i == BUTTON_BOOT || i == BUTTON_SELECT) &&
                   !hold_cue_visible &&
                   now - button->pressed_at >= pdMS_TO_TICKS(BUTTON_LONG_PRESS_MS)) {
            hold_cue_visible = true;
            hold_cue_button = (uint8_t)i;
            ui_note_activity();
            ui_render();
        }
    }
}

static void ui_idle_power_down(void)
{
    if (oled_is_on && !pager_ble_passkey() &&
        xTaskGetTickCount() - ui_last_activity >= pdMS_TO_TICKS(OLED_IDLE_OFF_MS))
        oled_power_off();
}

static void ui_start_own_page_alert(void)
{
    TickType_t now = xTaskGetTickCount();
    page_alert_until = now + pdMS_TO_TICKS(OWN_PAGE_ALERT_MS);
    alert_toggle_at = now;
    alert_led_on = false;
#if BUZZER_ENABLE
    pager_buzzer_chirp();
#endif
}

static void ui_start_display_flash(void)
{
    if (!oled_is_on)
        oled_power_on();
    oled_set_inverted(true);
    rx_flash_toggles = RX_DISPLAY_FLASHES;
    rx_flash_next_toggle = xTaskGetTickCount() +
                           pdMS_TO_TICKS(RX_DISPLAY_FLASH_MS);
}

static void ui_update_display_flash(void)
{
    TickType_t now = xTaskGetTickCount();
    if (!rx_flash_toggles || (int32_t)(now - rx_flash_next_toggle) < 0)
        return;

    oled_set_inverted(!oled_inverted);
    rx_flash_toggles--;
    if (!rx_flash_toggles)
        oled_set_inverted(false);
    rx_flash_next_toggle = now + pdMS_TO_TICKS(RX_DISPLAY_FLASH_MS);
}

static void ui_update_alert(void)
{
    TickType_t now = xTaskGetTickCount();
    if ((int32_t)(now - page_alert_until) >= 0) {
        alert_led_on = false;
    } else if ((int32_t)(now - alert_toggle_at) >= 0) {
        alert_led_on = !alert_led_on;
        alert_toggle_at = now + pdMS_TO_TICKS(150);
    }
    bool changed = !alert_output_initialized || alert_led_on != alert_output_state;
    if (changed) {
        gpio_set_level(PIN_STATUS_LED, alert_led_on ? 1 : 0);
        if (alert_led_on)
            ESP_ERROR_CHECK(led_strip_set_pixel(neopixel, 0, 255, 24, 0));
        else
            ESP_ERROR_CHECK(led_strip_clear(neopixel));
        ESP_ERROR_CHECK(led_strip_refresh(neopixel));
        alert_output_state = alert_led_on;
        alert_output_initialized = true;
    }
}

static void ui_hardware_init(void)
{
    gpio_config_t button_cfg = {
        .pin_bit_mask = (1ULL << PIN_BUTTON_BOOT) |
                        (1ULL << PIN_BUTTON_UP) |
                        (1ULL << PIN_BUTTON_DOWN) |
                        (1ULL << PIN_BUTTON_SELECT),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&button_cfg));

    gpio_config_t led_cfg = {
        .pin_bit_mask = 1ULL << PIN_STATUS_LED,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&led_cfg));
    gpio_set_level(PIN_STATUS_LED, 0);

    led_strip_config_t strip_cfg = {
        .strip_gpio_num = PIN_NEOPIXEL,
        .max_leds = 1,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .flags.invert_out = false,
    };
    led_strip_rmt_config_t rmt_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10000000,
        .mem_block_symbols = 64,
        .flags.with_dma = false,
    };
    ESP_ERROR_CHECK(led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &neopixel));
    ESP_ERROR_CHECK(led_strip_clear(neopixel));
    ESP_ERROR_CHECK(led_strip_refresh(neopixel));
    TickType_t now = xTaskGetTickCount();
    for (unsigned i = 0; i < BUTTON_COUNT; i++) {
        ui_buttons[i].last_level = gpio_get_level(ui_buttons[i].pin);
        ui_buttons[i].debounce_at = now;
    }
    ui_last_activity = now;
}

static void battery_adc_init(void)
{
#if BATTERY_MONITOR_ENABLE
    adc_unit_t unit;
    ESP_ERROR_CHECK(adc_oneshot_io_to_channel(PIN_BATTERY_ADC,
                                               &unit,
                                               &battery_adc_channel));

    adc_oneshot_unit_init_cfg_t unit_config = {
        .unit_id = unit,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_config, &battery_adc_unit));

    adc_oneshot_chan_cfg_t channel_config = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(battery_adc_unit,
                                                battery_adc_channel,
                                                &channel_config));

    adc_cali_curve_fitting_config_t calibration_config = {
        .unit_id = unit,
        .chan = battery_adc_channel,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    esp_err_t err = adc_cali_create_scheme_curve_fitting(
        &calibration_config, &battery_adc_calibration);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Battery ADC calibration unavailable: %s",
                 esp_err_to_name(err));
        return;
    }

    battery_adc_ready = true;
#endif
}

static void battery_adc_update(void)
{
#if BATTERY_MONITOR_ENABLE
    if (!battery_adc_ready)
        return;

    int adc_pin_mv;
    esp_err_t err = adc_oneshot_get_calibrated_result(battery_adc_unit,
                                                       battery_adc_calibration,
                                                       battery_adc_channel,
                                                       &adc_pin_mv);
    if (err != ESP_OK)
        return;

    uint64_t divider_total = (uint64_t)BATTERY_DIVIDER_TOP_OHMS +
                             BATTERY_DIVIDER_BOTTOM_OHMS;
    battery_voltage_mv = (uint32_t)(((uint64_t)adc_pin_mv * divider_total +
                                     BATTERY_DIVIDER_BOTTOM_OHMS / 2U) /
                                    BATTERY_DIVIDER_BOTTOM_OHMS);
    battery_voltage_valid = true;
    ESP_LOGI(TAG, "Battery: %u mV", (unsigned)battery_voltage_mv);
    if (ui_screen == UI_LIVE)
        ui_render();
#endif
}

static void message_finish(void)
{
    if (message_active && message_len) {
        message[message_len] = '\0';
        uint8_t raw_rssi = cc_read_status(0x34);
        int8_t rssi_dbm = (int8_t)(
            (raw_rssi >= 128 ? (int)raw_rssi - 256 : (int)raw_rssi) / 2
            - RSSI_OFFSET_DBM);
        history_add(current_ric, (unsigned)current_baud, current_function,
                    message, rssi_dbm);
        oled_draw_history();
    }

    message_active = false;
    current_ric = 0;
    current_function = 0;
    message_len = 0;
    memset(message, 0, sizeof(message));
    alpha_acc = 0;
    alpha_nbits = 0;
    numeric_nibble_count = 0;
    live_page = false;
    text_page = 0;
    ui_render();
}

static void message_abort(void)
{
    message_active = false;
    current_ric = 0;
    current_function = 0;
    message_len = 0;
    memset(message, 0, sizeof(message));
    alpha_acc = 0;
    alpha_nbits = 0;
    numeric_nibble_count = 0;
    live_page = false;
}

static void append_message_char(char c)
{
    if (message_len < MESSAGE_SIZE - 1)
        message[message_len++] = c;
}

static void decode_numeric(uint32_t payload)
{
    for (int shift = 16; shift >= 0; shift -= 4) {
        unsigned nibble = (payload >> shift) & 0xF;
        char c = numeric_chars[nibble];

        /* POCSAG numeric filler/padding. */
        if (nibble == 0xF)
            continue;

        append_message_char(c);
        numeric_nibble_count++;
    }
}

static void decode_alpha(uint32_t payload)
{
    /* Codewords arrive MSB first, but each 7-bit ASCII character is
       transmitted least-significant bit first. Keep the character
       accumulator across codeword boundaries. */
    for (int bit = 19; bit >= 0; bit--) {
        unsigned incoming = (payload >> bit) & 1U;
        alpha_acc |= incoming << alpha_nbits;
        alpha_nbits++;

        if (alpha_nbits == 7U) {
            unsigned ch = alpha_acc & 0x7FU;
            alpha_acc = 0;
            alpha_nbits = 0;

            if (ch == 0x0DU || ch == 0x0AU)
                append_message_char(' ');
            else if (ch >= 0x20U && ch <= 0x7EU)
                append_message_char((char)ch);
        }
    }
}

static void decode_codeword(uint32_t raw, unsigned slot)
{
    if (raw == POCSAG_IDLE) {
        message_finish();
        return;
    }

    unsigned fixed = 0;
    if (!pocsag_bch_correct(&raw, &fixed)) {
        ESP_LOGW(TAG, "BCH failure, raw=%08lX",
                 (unsigned long)raw);
        message_abort();
        batch_locked = false;
        sync_bits = 0;
        sync_shift = 0;
        codeword_bits = 0;
        codeword_shift = 0;
        return;
    }

    if (fixed)
        ESP_LOGD(TAG, "Corrected %u bit(s)", fixed);

    if (raw == POCSAG_IDLE) {
        message_finish();
        return;
    }

    unsigned is_message = (raw >> 31) & 1U;
    uint32_t payload = (raw >> 11) & 0xFFFFFU;

    if (!is_message) {
        message_finish();

        unsigned address = payload >> 2;
        current_function = payload & 3U;
        unsigned frame = (slot / 2U) & 7U;
        current_ric = (address << 3) | frame;

        /*
         * POCSAG function bits:
         *   00 / 01: numeric format
         *   10 / 11: alphanumeric format
         *
         * A tone-only page is represented by an address with
         * no subsequent message codewords, not by function 00.
         */
        message_active = true;
        message_len = 0;
        alpha_acc = 0;
        alpha_nbits = 0;
        numeric_nibble_count = 0;
        live_page = monitor_mode || current_ric == my_ric;
        text_page = 0;
        if (current_ric == my_ric)
            ui_start_own_page_alert();
        if (live_page) {
            ui_screen = UI_LIVE;
            ui_note_activity();
            ui_start_display_flash();
        }

        if (monitor_mode || current_ric == my_ric) {
            ESP_LOGI(TAG, "Address RIC=%lu function=%u",
                     (unsigned long)current_ric, current_function);
        }
        if (live_page)
            ui_render();
    } else if (message_active) {
        if (current_function <= 1)
            decode_numeric(payload);
        else
            decode_alpha(payload);
        if (live_page && ui_screen == UI_LIVE && oled_is_on) {
            ui_note_activity();
            ui_render();
        }
    }
}

#define SYNC_MAX_BIT_ERRORS 2U

static void process_bit(uint8_t bit)
{
    if (invert_bits)
        bit ^= 1U;

    if (!batch_locked) {
        sync_shift = (sync_shift << 1) | bit;
        if (sync_bits < 32)
            sync_bits++;

        if (sync_bits == 32) {
            /* Accept up to SYNC_MAX_BIT_ERRORS wrong bits, like multimon-ng: one bad
             * bit in an exact match drops the whole batch. invert_bits is already
             * applied, so an inverted match flips the current polarity. */
            const unsigned errors = (unsigned)__builtin_popcount(sync_shift ^ POCSAG_SYNC);
            if (errors <= SYNC_MAX_BIT_ERRORS) {
                batch_locked = true;
                batch_word_index = 0;
                codeword_bits = 0;
                codeword_shift = 0;
                ESP_LOGI(TAG, "POCSAG sync (%u bit errors)", errors);
            } else if (32U - errors <= SYNC_MAX_BIT_ERRORS) {
                invert_bits = !invert_bits;
                batch_locked = true;
                batch_word_index = 0;
                codeword_bits = 0;
                codeword_shift = 0;
                ESP_LOGI(TAG, "POCSAG sync (inverted)");
            }
        }
        return;
    }

    codeword_shift = (codeword_shift << 1) | bit;
    codeword_bits++;

    if (codeword_bits == 32) {
        decode_codeword(codeword_shift, batch_word_index);
        batch_word_index++;
        codeword_bits = 0;
        codeword_shift = 0;

        if (batch_word_index == 16) {
            batch_locked = false;
            sync_bits = 0;
            sync_shift = 0;
        }
    }
}

static void set_detected_baud(baud_t rate)
{
    if (current_baud != RATE_UNKNOWN)
        return;

    current_baud = rate;
    baud_detected_at = xTaskGetTickCount();
    bit_period_q16 = (uint32_t)(((uint64_t)SAMPLE_RATE_HZ << 16) /
                                (unsigned)rate);
    phase_q16 = bit_period_q16 / 2U;

    sync_shift = 0;
    sync_bits = 0;
    batch_locked = false;

    display_baud = (unsigned)rate;
    ESP_LOGI(TAG, "Detected baud: %u", (unsigned)rate);
    oled_draw_history();
}

static void process_sample(uint8_t sample)
{
    if (current_baud == RATE_UNKNOWN) {
        edge_samples++;

        if (sample != last_sample) {
            observed_edges++;
            if (edge_samples <= 200) {
                edge_period_sum += edge_samples;
                edge_period_count++;
                if (edge_samples < edge_period_min)
                    edge_period_min = edge_samples;
                if (edge_samples > edge_period_max)
                    edge_period_max = edge_samples;
            }

            if (edge_samples >= 34 && edge_samples <= 42) {
                hit512++; hit1200 = hit2400 = 0;
            } else if (edge_samples >= 14 && edge_samples <= 18) {
                hit1200++; hit512 = hit2400 = 0;
            } else if (edge_samples >= 7 && edge_samples <= 10) {
                hit2400++; hit512 = hit1200 = 0;
            } else {
                hit512 = hit1200 = hit2400 = 0;
            }

            if (hit512 || hit1200 || hit2400)
                edges_in_window++;
            unsigned run = hit512 + hit1200 + hit2400; /* only one is non-zero */
            if (run > best_baud_run)
                best_baud_run = run;

            edge_samples = 0;
            last_sample = sample;

            if (hit512 >= 12) set_detected_baud(RATE_512);
            else if (hit1200 >= 12) set_detected_baud(RATE_1200);
            else if (hit2400 >= 12) set_detected_baud(RATE_2400);
        }
        return;
    }

    /* Clock recovery: at an edge the next sample point should be half a bit away.
     * Pull the phase a quarter of the way there, so transmitter rate offset and
     * jitter do not walk the sample point off the bit over a long page. */
    if (sample != last_sample) {
        last_sample = sample;
        int32_t error = (int32_t)(bit_period_q16 / 2U) - (int32_t)phase_q16;
        phase_q16 = (uint32_t)((int32_t)phase_q16 + error / 4);
    }

    phase_q16 += 65536U;
    if (phase_q16 >= bit_period_q16) {
        phase_q16 -= bit_period_q16;
        process_bit(sample);
    }
}

/* ------------------------------ GPTimer ------------------------------- */

static uint8_t sample_buf[SAMPLE_BUF_SIZE];
static volatile uint32_t sample_wr;
static volatile uint32_t sample_rd;
static volatile uint32_t sample_drops;

static bool IRAM_ATTR sample_alarm_cb(gptimer_handle_t timer,
                                      const gptimer_alarm_event_data_t *edata,
                                      void *ctx)
{
    (void)timer; (void)edata; (void)ctx;

    uint32_t wr = sample_wr;
    uint32_t rd = sample_rd;

    if ((uint32_t)(wr - rd) < SAMPLE_BUF_SIZE) {
        sample_buf[wr & SAMPLE_BUF_MASK] =
            gpio_get_level(PIN_CC1101_GDO0) ? 1 : 0;
        sample_wr = wr + 1;
    } else {
        sample_drops++;
    }
    return false;
}

static void start_sampler(void)
{
    gptimer_config_t cfg = {
        .clk_src = GPTIMER_CLK_SRC_DEFAULT,
        .direction = GPTIMER_COUNT_UP,
        .resolution_hz = SAMPLE_TIMER_HZ,
    };
    ESP_ERROR_CHECK(gptimer_new_timer(&cfg, &sample_timer));

    gptimer_event_callbacks_t cbs = {
        .on_alarm = sample_alarm_cb,
    };
    ESP_ERROR_CHECK(gptimer_register_event_callbacks(sample_timer, &cbs, NULL));

    gptimer_alarm_config_t alarm = {
        .alarm_count = SAMPLE_PERIOD_TICKS,
        .reload_count = 0,
        .flags.auto_reload_on_alarm = true,
    };
    ESP_ERROR_CHECK(gptimer_set_alarm_action(sample_timer, &alarm));
    ESP_ERROR_CHECK(gptimer_enable(sample_timer));
    ESP_ERROR_CHECK(gptimer_start(sample_timer));

    ESP_LOGI(TAG, "Sample rate nominally %lu Hz",
             (unsigned long)SAMPLE_RATE_HZ);
}

static bool ui_allows_light_sleep(TickType_t now)
{
    if (oled_is_on || rx_flash_toggles || hold_cue_visible ||
        pager_ble_connected() ||
#if RF_RAW_ENABLE && RF_LOG_ENABLE
        rf_log_active ||
#endif
#if RF_RAW_ENABLE
        rf_stream_active || rf_rec_active ||
#endif
#if FA_BINS > 0
        rf_fa_active ||
#endif
#if RF_HUNT_ENABLE && RF_PRINCETON_ENABLE
        rf_hunt_active ||
#endif
#if SCRIPT_ENABLE
        sct.active ||
#endif
#if RF_BRUTE_ENABLE
        pager_brute_active() ||
#endif
#if RFCAT_ENABLE
        pager_rfcat_active() ||
#endif
#if AUDIO_ENABLE
        pager_audio_active() ||
#endif
        message_active || batch_locked ||
        (int32_t)(now - page_alert_until) < 0 ||
        now - ui_last_activity < pdMS_TO_TICKS(OLED_IDLE_OFF_MS))
        return false;

    for (unsigned i = 0; i < BUTTON_COUNT; i++) {
        if (ui_buttons[i].down || gpio_get_level(ui_buttons[i].pin) == 0)
            return false;
    }
    return true;
}

static void reset_receiver_after_wake(void)
{
    sample_wr = 0;
    sample_rd = 0;
    current_baud = RATE_UNKNOWN;
    baud_detected_at = 0;
    bit_period_q16 = 0;
    phase_q16 = 0;
    edge_samples = 0;
    hit512 = 0;
    hit1200 = 0;
    hit2400 = 0;
    last_sample = gpio_get_level(PIN_CC1101_GDO0) ? 1U : 0U;
    sync_shift = 0;
    sync_bits = 0;
    batch_locked = false;
    invert_bits = false;
    codeword_shift = 0;
    codeword_bits = 0;
    batch_word_index = 0;
    message_abort();
}

static void reset_sync_after_carrier_probe(void)
{
    sample_wr = 0;
    sample_rd = 0;
    edge_samples = 0;
    hit512 = 0;
    hit1200 = 0;
    hit2400 = 0;
    last_sample = gpio_get_level(PIN_CC1101_GDO0) ? 1U : 0U;
    if (current_baud != RATE_UNKNOWN) {
        phase_q16 = bit_period_q16 / 2U;
        sync_shift = 0;
        sync_bits = 0;
        codeword_shift = 0;
        codeword_bits = 0;
        batch_word_index = 0;
    }
}

static void receiver_light_sleep_check(void)
{
    static TickType_t last_check;
    TickType_t now = xTaskGetTickCount();
    if (!light_sleep_enabled || now - last_check < pdMS_TO_TICKS(100) ||
        !ui_allows_light_sleep(now))
        return;
    if (current_baud != RATE_UNKNOWN) {
        TickType_t acquisition_guard = pdMS_TO_TICKS(
            1152000U / (unsigned)current_baud + 50U);
        if (now - baud_detected_at < acquisition_guard)
            return;
    }
    last_check = now;

    ESP_ERROR_CHECK(gptimer_stop(sample_timer));
    ESP_ERROR_CHECK(gptimer_disable(sample_timer));
    cc_write(0x02, 0x0E); /* GDO0: carrier sense while the MCU sleeps */
    vTaskDelay(pdMS_TO_TICKS(1));

    bool carrier_detected = gpio_get_level(PIN_CC1101_GDO0) != 0;
    if (carrier_detected || !ui_allows_light_sleep(xTaskGetTickCount())) {
        cc_write(0x02, 0x0D); /* GDO0: asynchronous data */
        reset_sync_after_carrier_probe();
        ESP_ERROR_CHECK(gptimer_enable(sample_timer));
        ESP_ERROR_CHECK(gptimer_start(sample_timer));
        return;
    }

    if (pager_ble_active())
        ESP_ERROR_CHECK(esp_sleep_enable_bt_wakeup()); /* keep advertising / accept connects */
    ESP_ERROR_CHECK(esp_light_sleep_start());

    cc_write(0x02, 0x0D); /* Restore data output before sampling */
    reset_receiver_after_wake();
    ESP_ERROR_CHECK(gptimer_enable(sample_timer));
    ESP_ERROR_CHECK(gptimer_start(sample_timer));
}

static void configure_light_sleep_wakeup(void)
{
    ESP_ERROR_CHECK(gpio_wakeup_enable(PIN_CC1101_GDO0, GPIO_INTR_HIGH_LEVEL));
    for (unsigned i = 0; i < BUTTON_COUNT; i++)
        ESP_ERROR_CHECK(gpio_wakeup_enable(ui_buttons[i].pin, GPIO_INTR_LOW_LEVEL));
    ESP_ERROR_CHECK(esp_sleep_enable_gpio_wakeup());
}

/* Pause sampling so our own RF cannot enter RX decode; shared by the menu and BLE. */
static esp_err_t tx_send_page(uint32_t ric, const char *text)
{
#if !POCSAG_TX_ENABLE
    (void)ric; (void)text;
    tx_status_text = "ENABLE TX IN CONFIG";
    ESP_LOGW(TAG, "TX is disabled; set POCSAG_TX_ENABLE in pager_config.h");
    return ESP_ERR_NOT_SUPPORTED;
#else
    TickType_t now = xTaskGetTickCount();
    if (tx_has_sent && now - tx_last_sent < pdMS_TO_TICKS(TX_MIN_INTERVAL_MS)) {
        tx_status_text = "WAIT FOR TX INTERVAL";
        return ESP_ERR_INVALID_STATE;
    }

    tx_status_text = "TRANSMITTING";
    ui_render();
    ESP_ERROR_CHECK(gptimer_stop(sample_timer));
    esp_err_t err = pager_tx_send(cc_dev, PIN_CC1101_GDO0, ric, text);
    sample_wr = 0;
    sample_rd = 0;
    sync_shift = 0;
    sync_bits = 0;
    batch_locked = false;
    codeword_bits = 0;
    codeword_shift = 0;
    ESP_ERROR_CHECK(gptimer_start(sample_timer));

    if (err == ESP_OK) {
        tx_has_sent = true;
        tx_last_sent = xTaskGetTickCount();
        tx_status_text = "PAGE SENT";
        ESP_LOGI(TAG, "Sent page to RIC %lu", (unsigned long)ric);
    } else {
        tx_status_text = "TX ERROR";
        ESP_LOGE(TAG, "TX failed: %s", esp_err_to_name(err));
    }
    return err;
#endif
}

static void tx_send_selected(void)
{
    char system_message[TX_MAX_MESSAGE_CHARS + 1U];
    const tx_message_preset_t *preset = &tx_message_presets[tx_message_index];
    const char *selected_text = preset->text;
    if (preset->system_status) {
#if BATTERY_MONITOR_ENABLE
        if (battery_voltage_valid) {
            snprintf(system_message, sizeof(system_message),
                     "SYS %luM %uB H%u BAT%u",
                     (unsigned long)(radio_frequency_hz / 1000000UL),
                     (unsigned)current_baud, history_count, battery_percent_now());
        } else
#endif
        {
            snprintf(system_message, sizeof(system_message), "SYS %luM %uB H%u",
                     (unsigned long)(radio_frequency_hz / 1000000UL),
                     (unsigned)current_baud, history_count);
        }
        selected_text = system_message;
    }
    tx_send_page(ric_presets[tx_ric_preset_index].ric, selected_text);
}

/* ------------------------- RF raw capture/replay ----------------------- */

static bool parse_u32(const char *text, uint32_t max, uint32_t *out);

#if RF_RAW_ENABLE
static uint16_t rf_raw_widths[RF_RAW_MAX_SAMPLES];
static size_t rf_raw_count;
static uint32_t rf_raw_freq_hz;
#if RF_PRINCETON_ENABLE
static pager_rfcode_match_t rf_last_decoded_match; /* saved by any decode path */
static bool                 rf_last_decoded_valid;
#endif

/* Pause the POCSAG sampler around any raw-RF call: it drives the same GDO0
 * line and would otherwise decode garbage mid-capture/replay. */
static void rf_raw_begin(void)
{
    ESP_ERROR_CHECK(gptimer_stop(sample_timer));
}

static void rf_raw_end(void)
{
    sample_wr = 0;
    sample_rd = 0;
    sync_shift = 0;
    sync_bits = 0;
    batch_locked = false;
    codeword_bits = 0;
    codeword_shift = 0;
    ESP_ERROR_CHECK(gptimer_start(sample_timer));
    reset_receiver_after_wake();
}


#if AUDIO_ENABLE
/* ------------------------------ music mode -------------------------------- */

/* Why the last audio start failed, for the "ERR ..." reply. */


static const char *radio_busy_reason(void)
{
#if RF_RAW_ENABLE && RF_LOG_ENABLE
    if (rf_log_active) return "RF LOGGER ON (RFLOG OFF)";
#endif
#if RF_RAW_ENABLE
    if (rf_stream_active) return "RF STREAM ON (RFSTREAM STOP)";
    if (rf_rec_active) return "RF RECORD ON (RFREC STOP)";
#endif
#if FA_BINS > 0
    if (rf_fa_active) return "ANALYZER ON (RFFAN STOP)";
#endif
#if RF_HUNT_ENABLE && RF_PRINCETON_ENABLE
    if (rf_hunt_active) return "HUNTER ON (RFHUNT STOP)";
#endif
#if RF_BRUTE_ENABLE
    if (pager_brute_active()) return "BRUTE ON (RFBRUTE STOP)";
#endif
#if AUDIO_ENABLE
    if (pager_audio_active()) return "AUDIO ON (AUDIO STOP)";
#endif
    return "RADIO BUSY";
}

/* SK VPR-02/2022 (EU 2022/180) SRD check for an audio transmission.
 * voice = microphone / walkie; anything else (tunes, files, songs, tones) is
 * "other audio", which every SRD row excludes. NULL = fine. Advisory only:
 * the user can override (AUDIO OVERRIDE ON / confirm dialog / SEL again). */
static const char *audio_reg_problem(uint32_t f, pager_audio_power_t pwr, bool voice)
{
    if (audio_cfg.mode == PAGER_AUDIO_MODE_WFM)
        return "WFM ~180KHZ: HAM/BENCH ONLY";
    /* Carson bandwidth of the current deviation + mode audio bandwidth */
    uint32_t occ = 2U * (audio_cfg.deviation_hz + pager_audio_mode_audio_bw(audio_cfg.mode));
    bool b433 = f >= 433050000UL && f <= 434790000UL;
    bool b869v = f >= 869700000UL && f <= 870000000UL;
    if (!b433 && !b869v)
        return (f >= 863000000UL && f <= 870000000UL) ? "NO AUDIO IN THIS SRD BAND"
                                                      : "OUTSIDE SRD BANDS (HAM ONLY)";
    if (!voice)
        return "MUSIC/TONES BANNED ON SRD";
    int dbm = pager_txpower_dbm(pwr);
    if (b433 && f < 434040000UL && dbm > 0)
        return "VOICE <434.04 MAX 1MW (0DBM)";
    if (b433 && f >= 434040000UL && occ > 25000U)
        return "CHANNEL >25KHZ (LOWER DEV/MODE)";
    if (b869v && dbm > 7)
        return "869.7-870 MAX 5MW (+7DBM)";
    return NULL;
}

static uint32_t audio_freq(void)
{
    return audio_freq_override ? audio_freq_override : radio_frequency_hz;
}

/* Key up the NFM transmitter if it isn't already (pauses POCSAG RX). */
static bool audio_ensure_tx(bool voice)
{
    if (!pager_audio_active()) audio_cfg.freq_hz = audio_freq();
    const char *reg = pager_audio_local_get() ? NULL      /* buzzer only: no RF */
                      : audio_reg_problem(audio_cfg.freq_hz, pager_txpower_get(), voice);
    if (reg && !audio_override) {
        snprintf(audio_err, sizeof(audio_err), "REG %s", reg);
        return false;
    }
    if (reg)
        ESP_LOGW(TAG, "audio TX outside SRD rules (overridden): %s", reg);
    if (pager_audio_active() && !pager_audio_rx_active())
        return true;
    if (pager_audio_rx_active()) {
        pager_audio_stop();
    } else {
        if (radio_tool_busy()) {
            strlcpy(audio_err, radio_busy_reason(), sizeof(audio_err));
            return false;
        }
        rf_raw_begin();
    }
    esp_err_t err = pager_audio_start(PIN_CC1101_GDO0, &audio_cfg);
    if (err != ESP_OK) {
        snprintf(audio_err, sizeof(audio_err), "TX START %s", esp_err_to_name(err));
        rf_raw_end();
        return false;
    }
    return true;
}

static void audio_stop_all(void)
{
    if (!pager_audio_active())
        return;
    pager_audio_stop();
    rf_raw_end();
    pager_ble_set_fast(false);
}

static bool audio_start_rx(uint32_t freq_hz)
{
    if (pager_audio_active()) {
        pager_audio_stop();
    } else if (radio_tool_busy()) {
        strlcpy(audio_err, radio_busy_reason(), sizeof(audio_err));
        return false;
    } else {
        rf_raw_begin();
    }
    esp_err_t err = pager_audio_rx_start(PIN_CC1101_GDO0, freq_hz, audio_cfg.deviation_hz);
    if (err != ESP_OK) {
        snprintf(audio_err, sizeof(audio_err), "RX START %s", esp_err_to_name(err));
        rf_raw_end();
        return false;
    }
    pager_ble_set_fast(true);                /* 16 kbit/s of notifications */
    return true;
}

/* Play a built-in tune by index or name, or a SPIFFS file by name. */
static bool audio_play(const char *what)
{
    char *end = NULL;
    unsigned long idx = strtoul(what, &end, 10);
    const char *tune = NULL;
    if (end && end != what && !*end)
        tune = pager_audio_tune((unsigned)idx);
    for (unsigned i = 0; !tune && i < pager_audio_tune_count(); i++)
        if (!strcasecmp(what, pager_audio_tune_name(i)))
            tune = pager_audio_tune(i);
    if (!tune && strchr(what, ':') && strchr(what, '=')) /* inline RTTTL */
        tune = what;
    if (!audio_ensure_tx(false))
        return false;
    bool ok;
    if (tune) {
        ok = pager_audio_play_rtttl(tune);
    } else {
        char path[72];
        snprintf(path, sizeof(path), "/spiffs/%s", what);
        ok = pager_audio_play_file(path);
    }
    if (!ok)
        audio_stop_all();
    return ok;
}
#endif /* AUDIO_ENABLE */


#if AUDIO_ENABLE
/* ---- binary upload over the BLE audio-in characteristic ----
 * AUDIO UPLOAD <name> <bytes>: the following writes on audio-in are raw file
 * bytes instead of ADPCM frames. The host task only copies into a ring; the
 * main loop does the (slow, blocking) SPIFFS writes and acknowledges every
 * 2 KB with "UPLOAD <received>", which the phone uses as its send window. */
#define UPLOAD_RING_SIZE 12288U   /* window = 8 KB, acks every 1 KB */
#define UPLOAD_WINDOW    8192U
#define UPLOAD_CHUNK     1024U
static uint8_t *upload_ring;
static volatile uint32_t upload_wr, upload_rd;
static volatile bool upload_overflow;
static FILE *upload_fp;
static uint32_t upload_left, upload_done, upload_acked;
static char upload_name[48];

static void ble_audio_sink(const uint8_t *data, size_t len)
{
    if (upload_fp && upload_ring) {
        if (UPLOAD_RING_SIZE - (upload_wr - upload_rd) < len) { upload_overflow = true; return; }
        uint32_t wr = upload_wr;
        for (size_t i = 0; i < len; i++) upload_ring[(wr + i) % UPLOAD_RING_SIZE] = data[i];
        upload_wr = wr + (uint32_t)len;
        return;
    }
    pager_audio_stream_push(data, len);
}

static void upload_finish(const char *result)
{
    if (upload_fp) fclose(upload_fp);
    upload_fp = NULL;
    free(upload_ring);
    upload_ring = NULL;
    if (!pager_audio_active()) pager_ble_set_fast(false);
    pager_ble_printf("%s %s %lu\n", result, upload_name, (unsigned long)upload_done);
}

static void upload_service(void)
{
    if (!upload_fp) return;
    if (upload_overflow) {
        upload_finish("ERR UPLOAD OVERFLOW");
        return;
    }
    uint8_t *chunk = upload_ring + UPLOAD_RING_SIZE;   /* scratch after the ring */
    while (upload_rd != upload_wr && upload_left) {
        uint32_t n = 0;
        while (n < UPLOAD_CHUNK && upload_rd + n != upload_wr && n < upload_left) {
            chunk[n] = upload_ring[(upload_rd + n) % UPLOAD_RING_SIZE];
            n++;
        }
        if (fwrite(chunk, 1, n, upload_fp) != n) { upload_finish("ERR UPLOAD WRITE (flash full?)"); return; }
        upload_rd += n;
        upload_left -= n;
        upload_done += n;
    }
    if (!upload_left) {
        upload_finish("OK UPLOADED");
    } else if (upload_done - upload_acked >= 1024U) {
        upload_acked = upload_done;
        pager_ble_printf("UPLOAD %lu\n", (unsigned long)upload_done);
    }
}
#endif

/* Send widths as one or more "<prefix> w1,w2,w3,...\n" notification lines. */
static void ble_send_widths(const char *prefix, const uint16_t *widths, size_t count)
{
    char line[200];
    size_t i = 0;
    while (i < count) {
        int n = snprintf(line, sizeof(line), "%s ", prefix);
        while (i < count && (size_t)n < sizeof(line) - 8U) {
            n += snprintf(line + n, sizeof(line) - (size_t)n,
                          i + 1U < count ? "%u," : "%u\n", widths[i]);
            i++;
        }
        pager_ble_send(line);
    }
}

static bool parse_width_csv(char *csv, uint16_t *out, size_t max, size_t *out_count)
{
    size_t count = 0;
    char *save = NULL;
    for (char *tok = strtok_r(csv, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        uint32_t value;
        if (count >= max || !parse_u32(tok, 0xFFFFU, &value) || value == 0U)
            return false;
        out[count++] = (uint16_t)value;
    }
    *out_count = count;
    return count > 0U;
}

#if RF_PRINCETON_ENABLE
/* Try all known fixed-code and Manchester protocols; report all matches. */
static bool rf_raw_report_decode(void)
{
    bool any = false;
    pager_rfcode_match_t m;
    if (pager_rfcode_decode(rf_raw_widths, rf_raw_count, &m)) {
        pager_ble_printf("%s %06lX T=%lu REPEATS=%u BITS=%u\n", m.name,
                         (unsigned long)m.code, (unsigned long)m.pulse_us,
                         m.repeats, m.bits);
        rf_last_decoded_match = m;
        rf_last_decoded_valid = true;
        any = true;
        /* A raw capture also holds receiver noise before and after the
         * remote's burst; replaying it re-transmits that noise. Keep only the
         * decoded frames so RFPLAY/RFSAVE/replay send just the signal. */
        if (m.len >= 8U && m.len < rf_raw_count) {
            size_t before = rf_raw_count;
            memmove(rf_raw_widths, rf_raw_widths + m.start, m.len * sizeof(rf_raw_widths[0]));
            rf_raw_count = m.len;
            pager_ble_printf("TRIMMED %u -> %u PULSES (noise removed)\n",
                             (unsigned)before, (unsigned)rf_raw_count);
        }
    }
#if RF_MANCHESTER_ENABLE
    pager_rfcode_match_t mm;
    if (pager_manchester_decode(rf_raw_widths, rf_raw_count, &mm)) {
        pager_ble_printf("%s %06lX T=%lu REPEATS=%u BITS=%u\n", mm.name,
                         (unsigned long)mm.code, (unsigned long)mm.pulse_us,
                         mm.repeats, mm.bits);
        any = true;
    }
#endif
#if RF_SENSOR_ENABLE
    pager_sensor_t sens;
    if (pager_sensor_decode(rf_raw_widths, rf_raw_count, &sens)) {
        char sensor_line[80];
        int pos = snprintf(sensor_line, sizeof(sensor_line),
                           "SENSOR %s ID=%04X", sens.protocol, sens.sensor_id);
        if (sens.temp_c10 != SENSOR_TEMP_INVALID)
            pos += snprintf(sensor_line + pos, sizeof(sensor_line) - (size_t)pos,
                            " TEMP=%d.%dC",
                            sens.temp_c10 / 10,
                            (int)(sens.temp_c10 < 0 ? -sens.temp_c10 : sens.temp_c10) % 10);
        if (sens.humidity != SENSOR_HUM_INVALID)
            pos += snprintf(sensor_line + pos, sizeof(sensor_line) - (size_t)pos,
                            " HUM=%d%%", (int)sens.humidity);
        if (sens.channel != -1)
            pos += snprintf(sensor_line + pos, sizeof(sensor_line) - (size_t)pos,
                            " CH=%d", (int)sens.channel);
        if (sens.battery_ok != 0xFF)
            pos += snprintf(sensor_line + pos, sizeof(sensor_line) - (size_t)pos,
                            " BATT=%s", sens.battery_ok ? "OK" : "LOW");
        (void)pos;
        pager_ble_send(sensor_line);
        pager_ble_send("\n");
        any = true;
    }
#endif
    if (!any) {
        /* Nothing matched a fixed-code/Manchester/sensor protocol: check
         * whether the shape of the capture suggests a rolling code instead
         * of noise, so "NO MATCH" doesn't get read as "try capturing
         * again". Detection only -- no attempt to replay or predict it. */
        char reason[64];
        if (pager_rfcode_rolling_hint(rf_raw_widths, rf_raw_count, reason, sizeof(reason))) {
            pager_ble_printf("ROLLING CODE SUSPECTED (%s)\n", reason);
            any = true;
        }
    }
    return any;
}

/* Write straight to the file descriptor instead of through stdio.
 * The libc stdio path used here (many small fprintf/fputs/fputc calls) was
 * measured overflowing the FILE buffer by one byte on fclose(), corrupting the
 * heap and crashing the chip a moment later. Building a line in a local buffer
 * and write()ing it avoids that path entirely. */
static void file_write_all(FILE *f, const char *data, size_t len)
{
    int fd = fileno(f);
    while (len) {
        ssize_t w = write(fd, data, len);
        if (w <= 0)
            break;
        data += w;
        len -= (size_t)w;
    }
}

/* Flipper-style RAW .sub text of rf_raw_widths, written to an open file. */
static void write_raw_sub(FILE *f)
{
    char buf[160];
    int n = snprintf(buf, sizeof(buf),
                     "Filetype: Flipper SubGhz RAW File\nVersion: 1\nFrequency: %lu\n"
                     "Preset: FuriHalSubGhzPresetOok650Async\nProtocol: RAW\n",
                     (unsigned long)rf_raw_freq_hz);
    file_write_all(f, buf, (size_t)n);
    char line[10 + 80 * 8 + 2];   /* "RAW_Data:" + 80 x " -65535" + "\n" */
    for (size_t si = 0; si < rf_raw_count; ) {
        size_t pos = (size_t)snprintf(line, sizeof(line), "RAW_Data:");
        for (unsigned col = 0; col < 80U && si < rf_raw_count; col++, si++) {
            int sign = ((si & 1U) == 0U) ? 1 : -1;
            pos += (size_t)snprintf(line + pos, sizeof(line) - pos, " %d",
                                    sign * (int)(uint32_t)rf_raw_widths[si]);
        }
        line[pos++] = '\n';
        file_write_all(f, line, pos);
    }
}

/* Auto-save rf_raw_widths to SPIFFS (called after long captures). */
static void rf_raw_autosave(void)
{
    char fname[64];
    snprintf(fname, sizeof(fname), "/spiffs/auto_%lu.sub",
             (unsigned long)(xTaskGetTickCount() / 1000U));
    FILE *f = fopen(fname, "w");
    if (!f) return;
    write_raw_sub(f);
    fclose(f);
    pager_ble_printf("AUTO-SAVED %s (%u pulses)\n",
                     fname + 8U /* skip "/spiffs/" */, (unsigned)rf_raw_count);
}

/* Binary .ook format: 4-byte magic "OOK\x01" + uint32_t freq_hz, then raw
 * uint16_t pulse widths until EOF.  ~3× smaller than Flipper .sub text. */
static bool ook_bin_save(const char *fname, const uint16_t *w, size_t n, uint32_t freq)
{
    FILE *f = fopen(fname, "wb");
    if (!f) return false;
    const uint8_t magic[4] = {'O','O','K',1};
    bool ok = fwrite(magic, 1, 4, f) == 4 &&
              fwrite(&freq, 4, 1, f) == 1 &&
              fwrite(w, 2, n, f) == n;
    fclose(f);
    return ok;
}

static bool ook_bin_load(const char *fname, uint16_t *w, size_t max,
                          size_t *out_n, uint32_t *out_freq)
{
    FILE *f = fopen(fname, "rb");
    if (!f) return false;
    uint8_t magic[4];
    uint32_t freq;
    if (fread(magic, 1, 4, f) != 4 || magic[0]!='O' || magic[1]!='O' ||
        magic[2]!='K' || magic[3]!=1 || fread(&freq, 4, 1, f) != 1) {
        fclose(f); return false;
    }
    *out_freq = freq;
    *out_n = fread(w, 2, max, f);
    fclose(f);
    return *out_n > 0;
}

static bool parse_hex_u32(const char *text, uint32_t max, uint32_t *out)
{
    char *end;
    if (!text || !*text)
        return false;
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
        text += 2;
    unsigned long long v = strtoull(text, &end, 16);
    if (*end || v > max)
        return false;
    *out = (uint32_t)v;
    return true;
}
#endif /* RF_PRINCETON_ENABLE */

/* ------------------------- RF remote logger (flash) --------------------- */
#if RF_LOG_ENABLE
typedef struct {
    char     protocol[PAGER_RFCODE_NAME_LEN];
    uint32_t code;
    uint32_t pulse_us;
    uint32_t freq_hz;
    uint32_t seq;      /* sequence number as of the most recent sighting */
    uint32_t count;    /* times seen; >1 = real remote, 1 = possible noise */
    float    lat;      /* GPS lat at first sighting (0 if unknown) */
    float    lon;
    uint32_t time_s;   /* epoch at first sighting (0 if RTC not set) */
} rf_log_entry_t;

#define RF_LOG_STORAGE_VERSION 3U         /* bumped: struct grew + moved to SPIFFS */
#define RF_LOG_SPIFFS_PATH  "/spiffs/rflog.bin"
#define RF_LOG_CSV_PATH     "/spiffs/rflog.csv"

static rf_log_entry_t rf_log[RF_LOG_COUNT];
static unsigned rf_log_count, rf_log_head;
static uint32_t rf_log_next_seq = 1U;
static char rf_log_last_protocol[PAGER_RFCODE_NAME_LEN];
static uint32_t rf_log_last_code;
static TickType_t rf_log_last_seen;

static void rf_log_save(void)
{
    FILE *f = fopen(RF_LOG_SPIFFS_PATH, "wb");
    if (!f) return;
    uint32_t hdr[4] = { RF_LOG_STORAGE_VERSION,
                        (uint32_t)rf_log_count, (uint32_t)rf_log_head,
                        rf_log_next_seq };
    fwrite(hdr, sizeof(uint32_t), 4, f);
    fwrite(rf_log, sizeof(rf_log_entry_t), RF_LOG_COUNT, f);
    fclose(f);
}

static void rf_log_load(void)
{
    FILE *f = fopen(RF_LOG_SPIFFS_PATH, "rb");
    if (!f) return;
    uint32_t hdr[4];
    if (fread(hdr, sizeof(uint32_t), 4, f) != 4 ||
        hdr[0] != RF_LOG_STORAGE_VERSION ||
        hdr[1] > RF_LOG_COUNT || hdr[2] >= RF_LOG_COUNT) {
        fclose(f); return;
    }
    rf_log_count    = hdr[1];
    rf_log_head     = hdr[2];
    rf_log_next_seq = hdr[3] ? hdr[3] : 1U;
    fread(rf_log, sizeof(rf_log_entry_t), RF_LOG_COUNT, f);
    fclose(f);
    for (unsigned i = 0; i < RF_LOG_COUNT; i++)
        rf_log[i].protocol[PAGER_RFCODE_NAME_LEN - 1U] = '\0';
}

/* Oldest-first ring, same shape as the message history above. */
static rf_log_entry_t *rf_log_at_age(unsigned age)
{
    if (age >= rf_log_count)
        return NULL;
    unsigned index = (rf_log_head + RF_LOG_COUNT - 1U - age) % RF_LOG_COUNT;
    return &rf_log[index];
}

/* Find an existing entry for this exact protocol+code, anywhere in the
 * ring (not just the most recent one), so repeats of the same remote over
 * time accumulate a count instead of filling the ring with duplicates. */
static rf_log_entry_t *rf_log_find(const char *protocol, uint32_t code)
{
    for (unsigned age = 0; age < rf_log_count; age++) {
        rf_log_entry_t *e = rf_log_at_age(age);
        if (e && e->code == code && !strcmp(e->protocol, protocol))
            return e;
    }
    return NULL;
}

static void rf_log_add(const char *protocol, uint32_t code, uint32_t pulse_us,
                       uint32_t freq_hz)
{
    rf_log_entry_t *e = rf_log_find(protocol, code);
    bool is_new = (e == NULL);
    if (!e) {
        e = &rf_log[rf_log_head];
        strlcpy(e->protocol, protocol, sizeof(e->protocol));
        e->count   = 0;
        e->lat     = wardrive_gps_valid ? wardrive_lat : 0.0f;
        e->lon     = wardrive_gps_valid ? wardrive_lon : 0.0f;
        e->time_s  = rtc_now();
        rf_log_head = (rf_log_head + 1U) % RF_LOG_COUNT;
        if (rf_log_count < RF_LOG_COUNT)
            rf_log_count++;
    }
    e->code     = code;
    e->pulse_us = pulse_us;
    e->freq_hz  = freq_hz;
    e->seq      = rf_log_next_seq++;
    e->count++;
    rf_log_save();

    /* Push new sighting over BLE immediately (phone gets it in real time). */
    uint32_t now = e->time_s ? e->time_s : rtc_now();
    if (is_new) {
        char gps[64] = "";
        if (wardrive_gps_valid)
            snprintf(gps, sizeof(gps), " LAT=%.6f LON=%.6f", e->lat, e->lon);
        char ts[24] = "";
        if (now) snprintf(ts, sizeof(ts), " TIME=%lu", (unsigned long)now);
        pager_ble_printf("RFLOG NEW %s CODE=%06lX FREQ=%lu%s%s\n",
                         protocol, (unsigned long)code, (unsigned long)freq_hz,
                         gps, ts);

        /* Append to unlimited SPIFFS CSV. */
        FILE *cf = fopen(RF_LOG_CSV_PATH, "a");
        if (cf) {
            fprintf(cf, "%s,%06lX,%lu,%lu,%.6f,%.6f,%lu\n",
                    protocol, (unsigned long)code, (unsigned long)pulse_us,
                    (unsigned long)freq_hz, e->lat, e->lon, (unsigned long)now);
            fclose(cf);
        }
    } else {
        pager_ble_printf("RFLOG UPD %s CODE=%06lX COUNT=%lu\n",
                         protocol, (unsigned long)code, (unsigned long)e->count);
    }
    ESP_LOGI(TAG, "RF log: %s %06lX T=%luus %lu.%03luMHz count=%lu%s", protocol,
             (unsigned long)code, (unsigned long)pulse_us,
             (unsigned long)(freq_hz / 1000000UL),
             (unsigned long)((freq_hz / 1000UL) % 1000UL),
             (unsigned long)e->count, is_new ? " (new)" : "");
}

/* One short listen window; called repeatedly from the main loop while the
 * logger is on. Each call blocks for RF_LOG_WINDOW_MS, same as a manual
 * RFCAP, so the UI/BLE command loop is sluggish for as long as the logger
 * runs -- turn it back off (RFLOG OFF) when done listening. */
static void rf_log_poll(void)
{
    size_t count = 0;
    esp_err_t err = pager_ook_capture(cc_dev, PIN_CC1101_GDO0, 0, RF_LOG_WINDOW_MS,
                                      rf_raw_widths, RF_RAW_MAX_SAMPLES, &count);
    if (err != ESP_OK || count == 0U)
        return;
    pager_rfcode_match_t m;
    if (!pager_rfcode_decode(rf_raw_widths, count, &m))
        return;
    rf_last_decoded_match = m;
    rf_last_decoded_valid = true;
    TickType_t now = xTaskGetTickCount();
    if (!strcmp(m.name, rf_log_last_protocol) && m.code == rf_log_last_code &&
        now - rf_log_last_seen < pdMS_TO_TICKS(RF_LOG_DEBOUNCE_MS))
        return; /* same button still held / auto-repeating; don't wear the flash */
    strlcpy(rf_log_last_protocol, m.name, sizeof(rf_log_last_protocol));
    rf_log_last_code = m.code;
    rf_log_last_seen = now;
    rf_log_add(m.name, m.code, m.pulse_us, radio_frequency_hz);
}

/* Shared by the RFLOG BLE command and the "RF TOOLS" menu action. */
static void rf_log_set_active(bool on)
{
    if (on && !rf_log_active) {
        rf_raw_begin();
        rf_log_active = true;
        rf_log_last_protocol[0] = '\0';
    } else if (!on && rf_log_active) {
        rf_log_active = false;
        rf_raw_end();
    }
}

/* =====================================================================
 * RFHUNT — noise-filtered long-run passive remote collection
 * ===================================================================== */
#if RF_HUNT_ENABLE && RF_PRINCETON_ENABLE

typedef struct {
    uint32_t code;
    char     proto[PAGER_RFCODE_NAME_LEN];
    uint32_t pulse_us;
    uint32_t hits;
    uint32_t freq_hz;
    int32_t  rssi_dbm;  /* strongest RSSI seen for this code: strong = likely intentional */
    float    lat;      /* GPS at first sighting */
    float    lon;
    uint32_t time_s;   /* epoch at first sighting */
} rfhunt_entry_t;

static rfhunt_entry_t  rf_hunt_table[RFHUNT_MAX_CODES];
static uint32_t        rf_hunt_count;
static uint32_t        rf_hunt_min_hits;
static uint32_t        rf_hunt_cap_ms;
static TickType_t      rf_hunt_end_tick;
/* rf_hunt_active declared at top-of-file */

#define RF_HUNT_STORAGE_VERSION 2U   /* bumped: entry now carries rssi_dbm */
#define RF_HUNT_SPIFFS_PATH  "/spiffs/rfhunt.bin"
#define RF_HUNT_CSV_PATH     "/spiffs/rfhunt.csv"

static void rf_hunt_save(void)
{
    FILE *f = fopen(RF_HUNT_SPIFFS_PATH, "wb");
    if (!f) return;
    uint32_t hdr[2] = { RF_HUNT_STORAGE_VERSION, rf_hunt_count };
    fwrite(hdr, sizeof(uint32_t), 2, f);
    fwrite(rf_hunt_table, sizeof(rfhunt_entry_t), rf_hunt_count, f);
    fclose(f);
}

static void rf_hunt_load(void)
{
    FILE *f = fopen(RF_HUNT_SPIFFS_PATH, "rb");
    if (!f) return;
    uint32_t hdr[2];
    if (fread(hdr, sizeof(uint32_t), 2, f) != 2 ||
        hdr[0] != RF_HUNT_STORAGE_VERSION || hdr[1] > RFHUNT_MAX_CODES)
        { fclose(f); return; }
    rf_hunt_count = hdr[1];
    fread(rf_hunt_table, sizeof(rfhunt_entry_t), rf_hunt_count, f);
    fclose(f);
    for (uint32_t i = 0; i < rf_hunt_count; i++)
        rf_hunt_table[i].proto[PAGER_RFCODE_NAME_LEN - 1U] = '\0';
    ESP_LOGI(TAG, "Restored %lu RF hunt entries", (unsigned long)rf_hunt_count);
}

static void rf_hunt_poll(void)
{
    size_t cnt = 0;
    if (pager_ook_capture(cc_dev, PIN_CC1101_GDO0, 0,
                          rf_hunt_cap_ms, rf_raw_widths,
                          RF_RAW_MAX_SAMPLES, &cnt) != ESP_OK || cnt == 0)
        return;

    pager_rfcode_match_t m;
    bool got = pager_rfcode_decode(rf_raw_widths, cnt, &m);
#if RF_MANCHESTER_ENABLE
    if (!got) got = pager_manchester_decode(rf_raw_widths, cnt, &m);
#endif
    if (!got) return;

    /* Sample RSSI right after the decode: a stronger signal is more likely a
     * real, nearby, intentional transmitter than stray noise that happened to
     * decode. Tracked per code (strongest wins) so it can rank/filter later. */
    int rssi = pager_cc1101_rssi_dbm();

    /* Dedup by proto+code */
    for (uint32_t i = 0; i < rf_hunt_count; i++) {
        if (rf_hunt_table[i].code == m.code &&
            !strcmp(rf_hunt_table[i].proto, m.name)) {
            uint32_t prev = rf_hunt_table[i].hits++;
            if (rssi > rf_hunt_table[i].rssi_dbm) rf_hunt_table[i].rssi_dbm = rssi;
            if (prev + 1 == rf_hunt_min_hits)
                pager_ble_printf("RFHUNT HIT %s CODE=%06lX HITS=%lu RSSI=%ld\n",
                                 m.name, (unsigned long)m.code,
                                 (unsigned long)(prev + 1),
                                 (long)rf_hunt_table[i].rssi_dbm);
            else if (rf_hunt_min_hits > 0 && (prev + 1) % 10 == 0)
                pager_ble_printf("RFHUNT UPDATE %s CODE=%06lX HITS=%lu RSSI=%ld\n",
                                 m.name, (unsigned long)m.code,
                                 (unsigned long)(prev + 1),
                                 (long)rf_hunt_table[i].rssi_dbm);
            return;
        }
    }
    if (rf_hunt_count >= RFHUNT_MAX_CODES) return; /* table full */
    rfhunt_entry_t *e = &rf_hunt_table[rf_hunt_count++];
    strlcpy(e->proto, m.name, sizeof(e->proto));
    e->code     = m.code;
    e->pulse_us = m.pulse_us;
    e->hits     = 1;
    e->rssi_dbm = rssi;
    e->freq_hz  = radio_frequency_hz;
    e->lat      = wardrive_gps_valid ? wardrive_lat : 0.0f;
    e->lon      = wardrive_gps_valid ? wardrive_lon : 0.0f;
    e->time_s   = rtc_now();
    rf_hunt_save();

    /* Append to unlimited SPIFFS CSV. */
    FILE *hcf = fopen(RF_HUNT_CSV_PATH, "a");
    if (hcf) {
        fprintf(hcf, "%s,%06lX,%lu,%lu,%ld,%.6f,%.6f,%lu\n",
                m.name, (unsigned long)m.code, (unsigned long)m.pulse_us,
                (unsigned long)e->freq_hz, (long)e->rssi_dbm, e->lat, e->lon,
                (unsigned long)e->time_s);
        fclose(hcf);
    }

    /* Always report newly-seen codes so the companion can track them */
    char gps[64] = "";
    if (wardrive_gps_valid)
        snprintf(gps, sizeof(gps), " LAT=%.6f LON=%.6f", e->lat, e->lon);
    char ts[24] = "";
    if (e->time_s) snprintf(ts, sizeof(ts), " TIME=%lu", (unsigned long)e->time_s);
    pager_ble_printf("RFHUNT NEW %s CODE=%06lX T=%luus FREQ=%lu RSSI=%ld%s%s\n",
                     m.name, (unsigned long)m.code,
                     (unsigned long)m.pulse_us, (unsigned long)e->freq_hz,
                     (long)e->rssi_dbm, gps, ts);
}

static void rf_hunt_print_results(void)
{
    uint32_t confirmed = 0;
    for (uint32_t i = 0; i < rf_hunt_count; i++)
        if (rf_hunt_table[i].hits >= rf_hunt_min_hits) confirmed++;
    pager_ble_printf("RFHUNT DONE CODES=%lu CONFIRMED=%lu\n",
                     (unsigned long)rf_hunt_count, (unsigned long)confirmed);
    for (uint32_t i = 0; i < rf_hunt_count; i++) {
        rfhunt_entry_t *e = &rf_hunt_table[i];
        if (e->hits >= rf_hunt_min_hits)
            pager_ble_printf("RFHUNT R %s CODE=%06lX HITS=%lu T=%luus RSSI=%ld\n",
                             e->proto, (unsigned long)e->code,
                             (unsigned long)e->hits, (unsigned long)e->pulse_us,
                             (long)e->rssi_dbm);
    }
}

#endif /* RF_HUNT_ENABLE && RF_PRINCETON_ENABLE */

/* ===================== Named RF remote presets ("universal remote") ======
 * Stored in /spiffs/remotes.bin.  Each entry is a named fixed-code preset
 * that can be transmitted on demand: REMOTE SEND <name>.
 * REMOTE SAVE <name> saves the last RFCAP/decoded code as a preset.
 * ======================================================================== */
#if RF_PRINCETON_ENABLE

typedef struct {
    char     name[RF_REMOTE_MAX_NAME];
    char     proto[PAGER_RFCODE_NAME_LEN];
    uint32_t code;
    uint32_t pulse_us;
    uint8_t  repeats;
    uint8_t  _pad[3];
} rf_remote_t;

#define RF_REMOTE_STORAGE_VERSION 1U
#define RF_REMOTE_SPIFFS_PATH "/spiffs/remotes.bin"

static rf_remote_t rf_remotes[RF_REMOTE_PRESETS_MAX];
static unsigned    rf_remote_count;

static void rf_remote_save(void)
{
    FILE *f = fopen(RF_REMOTE_SPIFFS_PATH, "wb");
    if (!f) return;
    uint32_t hdr[2] = { RF_REMOTE_STORAGE_VERSION, (uint32_t)rf_remote_count };
    fwrite(hdr, sizeof(uint32_t), 2, f);
    fwrite(rf_remotes, sizeof(rf_remote_t), rf_remote_count, f);
    fclose(f);
}

static void rf_remote_load(void)
{
    FILE *f = fopen(RF_REMOTE_SPIFFS_PATH, "rb");
    if (!f) return;
    uint32_t hdr[2];
    if (fread(hdr, sizeof(uint32_t), 2, f) != 2 ||
        hdr[0] != RF_REMOTE_STORAGE_VERSION || hdr[1] > RF_REMOTE_PRESETS_MAX)
        { fclose(f); return; }
    rf_remote_count = hdr[1];
    fread(rf_remotes, sizeof(rf_remote_t), rf_remote_count, f);
    fclose(f);
    for (unsigned i = 0; i < rf_remote_count; i++) {
        rf_remotes[i].name[RF_REMOTE_MAX_NAME - 1U]      = '\0';
        rf_remotes[i].proto[PAGER_RFCODE_NAME_LEN - 1U]  = '\0';
    }
    ESP_LOGI(TAG, "Restored %u remote presets", rf_remote_count);
}

static rf_remote_t *rf_remote_find(const char *name)
{
    for (unsigned i = 0; i < rf_remote_count; i++)
        if (!strcasecmp(rf_remotes[i].name, name))
            return &rf_remotes[i];
    return NULL;
}

#endif /* RF_PRINCETON_ENABLE */

#if RF_BRUTE_ENABLE && RF_PRINCETON_ENABLE
/* pager_brute.c's send callback: encode one code in the named fixed-code
 * protocol and transmit it, exactly like RFCODESEND does for a single
 * code. */
/* One encode-then-transmit pulse buffer shared by brute force, RFCODESEND,
 * RFLOGPLAY and remote playback. They all run on the main task and never
 * overlap; four private 5-7 KB statics used to eat ~26 KB of DRAM, which
 * starved the heap (BLE advertising updates and music mode failed). */
#define RF_TX_SCRATCH_LEN (RF_PRINCETON_MAX_REPEATS * 70U)
static uint16_t rf_tx_scratch[RF_TX_SCRATCH_LEN];

static void rf_brute_send(const char *protocol, uint32_t code,
                          uint32_t pulse_us, unsigned repeats, uint32_t freq_hz)
{
    uint16_t *widths = rf_tx_scratch;
    size_t count = pager_rfcode_encode(protocol, code, pulse_us, repeats,
                                       widths, RF_TX_SCRATCH_LEN);
    if (!count)
        return;
    pager_ook_transmit(cc_dev, PIN_CC1101_GDO0, freq_hz, widths, count);
}
#endif

/* =====================================================================
 * Script engine — coroutine executed one line per main-loop tick
 * ===================================================================== */
#if SCRIPT_ENABLE
static void ble_handle_command(char *line); /* forward declaration */

/* script_ctx_t and sct declared at top-of-file */

/* Substitute $PULSES / $DECODED / $CODE / $PROTO into src → dst. */
static void sct_subst(char *dst, size_t dstsz, const char *src)
{
    size_t di = 0;
    for (size_t si = 0; src[si] && di + 1 < dstsz; si++) {
        if (src[si] != '$') { dst[di++] = src[si]; continue; }
        const char *var = src + si + 1;
        const char *repl = NULL;
        char numbuf[16];
        if (!strncmp(var, "PULSES", 6))  { snprintf(numbuf, sizeof(numbuf), "%ld", (long)sct.v_pulses); repl = numbuf; si += 6; }
        else if (!strncmp(var, "DECODED", 7)) { snprintf(numbuf, sizeof(numbuf), "%ld", (long)sct.v_decoded); repl = numbuf; si += 7; }
        else if (!strncmp(var, "CODE", 4))    { snprintf(numbuf, sizeof(numbuf), "%lX", (long)sct.v_code); repl = numbuf; si += 4; }
        else if (!strncmp(var, "PROTO", 5))   { repl = sct.v_proto; si += 5; }
        else { dst[di++] = '$'; continue; }
        while (repl && *repl && di + 1 < dstsz) dst[di++] = *repl++;
    }
    dst[di] = '\0';
}

/* Evaluate a simple condition: "$VAR OP value" */
static bool sct_eval(const char *expr)
{
    char vname[12] = ""; long lhs = 0, rhs = 0;
    char op[3] = "";
    char rhs_s[32] = "";
    if (sscanf(expr, "%11s %2s %31s", vname, op, rhs_s) < 3) return false;
    if (!strcmp(vname, "$PULSES"))  lhs = sct.v_pulses;
    else if (!strcmp(vname, "$DECODED")) lhs = sct.v_decoded;
    else if (!strcmp(vname, "$CODE"))    lhs = sct.v_code;
    else return false;
    rhs = atol(rhs_s);
    if (!strcmp(op, ">"))  return lhs >  rhs;
    if (!strcmp(op, "<"))  return lhs <  rhs;
    if (!strcmp(op, ">=")) return lhs >= rhs;
    if (!strcmp(op, "<=")) return lhs <= rhs;
    if (!strcmp(op, "==")) return lhs == rhs;
    if (!strcmp(op, "!=")) return lhs != rhs;
    return false;
}

/* Sync variables from globals after a command executes. */
static void sct_sync_vars(void)
{
    sct.v_pulses  = (int32_t)rf_raw_count;
    /* v_decoded / v_code / v_proto updated by RFDECODE/RFLOOP success path
     * via script_set_decoded() called from rf_raw_report_decode wrapper. */
}

static void sct_stop(void)
{
    if (sct.f) { fclose(sct.f); sct.f = NULL; }
    sct.active    = false;
    sct.loop_sp   = 0;
    sct.skip_depth = 0;
    sct.if_depth  = 0;
}

/* Called from the main loop — executes one script line. */
static void script_tick(void)
{
    if (!sct.f) { sct.active = false; return; }
    if ((int32_t)(xTaskGetTickCount() - sct.resume_at) < 0) return; /* delay active */

    char raw[SCRIPT_LINE_MAX];
    while (fgets(raw, sizeof(raw), sct.f)) {
        /* Strip trailing newline/CR */
        size_t l = strlen(raw);
        while (l > 0 && (raw[l-1] == '\n' || raw[l-1] == '\r')) raw[--l] = '\0';
        /* Skip blank lines and comments */
        const char *p = raw;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '#') continue;

        /* While skipping (false IF branch), only track IF/ELSE/ENDIF nesting */
        if (sct.skip_depth > 0) {
            if (!strncasecmp(p, "IF ", 3)) sct.if_depth++;
            else if (!strcasecmp(p, "ELSE") && sct.if_depth == 0 && sct.skip_depth == 1) {
                sct.skip_depth = 0; /* entered else branch */
            } else if (!strcasecmp(p, "ENDIF")) {
                if (sct.if_depth > 0) sct.if_depth--;
                else sct.skip_depth--;
            }
            return; /* only one line per tick even when skipping */
        }

        /* Script-only keywords */
        if (!strncasecmp(p, "DELAY ", 6)) {
            uint32_t ms = (uint32_t)atoi(p + 6);
            sct.resume_at = xTaskGetTickCount() + pdMS_TO_TICKS(ms);
            return;
        }
        if (!strncasecmp(p, "LOOP", 4) && (p[4]==' ' || p[4]=='\0')) {
            if (sct.loop_sp >= (int)SCRIPT_LOOP_DEPTH) {
                pager_ble_send("SCRIPT ERR LOOP TOO DEEP\n"); sct_stop(); return;
            }
            long pos = ftell(sct.f);
            uint32_t cnt = (p[4]==' ') ? (uint32_t)atoi(p + 5) : 0;
            sct.loop_fpos[sct.loop_sp] = pos;
            sct.loop_rem[sct.loop_sp]  = cnt ? cnt - 1 : 0; /* 0 = infinite */
            sct.loop_sp++;
            return;
        }
        if (!strcasecmp(p, "ENDLOOP")) {
            if (sct.loop_sp <= 0) {
                pager_ble_send("SCRIPT ERR ENDLOOP WITHOUT LOOP\n"); sct_stop(); return;
            }
            int top = sct.loop_sp - 1;
            if (sct.loop_rem[top] == 0 && sct.loop_fpos[top] != 0) {
                /* Infinite or iteration remaining — seek back */
                fseek(sct.f, sct.loop_fpos[top], SEEK_SET);
            } else if (sct.loop_rem[top] > 0) {
                sct.loop_rem[top]--;
                fseek(sct.f, sct.loop_fpos[top], SEEK_SET);
            } else {
                sct.loop_sp--; /* loop finished */
            }
            return;
        }
        if (!strncasecmp(p, "IF ", 3)) {
            bool cond = sct_eval(p + 3);
            if (!cond) { sct.skip_depth = 1; sct.if_depth = 0; }
            return;
        }
        if (!strcasecmp(p, "ELSE")) {
            /* We're in a true branch — skip to ENDIF */
            sct.skip_depth = 1; sct.if_depth = 0;
            return;
        }
        if (!strcasecmp(p, "ENDIF")) {
            /* Nothing to do (not skipping) */ return;
        }
        if (!strcasecmp(p, "STOP")) {
            pager_ble_send("SCRIPT DONE\n"); sct_stop(); return;
        }
        if (!strncasecmp(p, "PRINT ", 6)) {
            pager_ble_printf("SCRIPT: %s\n", p + 6); return;
        }

        /* Any other line: substitute variables and dispatch as a BLE command */
        char expanded[SCRIPT_LINE_MAX];
        sct_subst(expanded, sizeof(expanded), p);
        ble_handle_command(expanded);
        sct_sync_vars();
        return; /* one command per tick */
    }
    /* EOF */
    pager_ble_send("SCRIPT DONE\n");
    sct_stop();
}

#endif /* SCRIPT_ENABLE */

static void ui_draw_rflog(void)
{
    char line[48];
    oled_text(0, 0, "SAVED RF LOG");
    if (!rf_log_count) {
        oled_text(0, 20, "EMPTY");
        oled_text(0, 49, "TAP/HOLD: BACK");
        return;
    }
    rf_log_entry_t *e = rf_log_at_age(rflog_cursor);
    snprintf(line, sizeof(line), "%u/%u  %.11s", rflog_cursor + 1U, rf_log_count,
             e ? e->protocol : "");
    oled_text(0, 12, line);
    if (e) {
        snprintf(line, sizeof(line), "CODE %06lX", (unsigned long)e->code);
        oled_text(0, 24, line);
        snprintf(line, sizeof(line), "T=%luUS COUNT=%lu",
                 (unsigned long)e->pulse_us, (unsigned long)e->count);
        oled_text(0, 34, line);
        snprintf(line, sizeof(line), "%lu.%03luMHZ",
                 (unsigned long)(e->freq_hz / 1000000UL),
                 (unsigned long)((e->freq_hz / 1000UL) % 1000UL));
        oled_text(0, 44, line);
    }
    oled_text(0, 57, "TAP NEXT / HOLD BACK");
}
#endif /* RF_LOG_ENABLE */
#endif /* RF_RAW_ENABLE */

/* Runs the action currently highlighted on the "RF TOOLS" menu screen (BOOT
 * hold). Mirrors the RFCAP/RFPLAY/RFLOG BLE commands but reports through
 * rf_status_text on the OLED instead of over BLE, so the whole feature set
 * is reachable with one button and no phone. */
static void rf_tools_execute(void)
{
#if !RF_RAW_ENABLE
    strlcpy(rf_status_text, "RF: NOT BUILT", sizeof(rf_status_text));
#else
#if RF_LOG_ENABLE
    unsigned rf_act = rf_order[rf_action_index];
    if (rf_act != 0 && rf_log_active) {
        strlcpy(rf_status_text, "STOP LOGGER FIRST", sizeof(rf_status_text));
        return;
    }
#endif
    switch (rf_act) {
    case 0:
#if RF_LOG_ENABLE
        rf_log_set_active(!rf_log_active);
        strlcpy(rf_status_text, rf_log_active ? "LOGGING..." : "LOGGER STOPPED",
                sizeof(rf_status_text));
#else
        strlcpy(rf_status_text, "LOGGER NOT BUILT", sizeof(rf_status_text));
#endif
        break;
    case 1: {
        strlcpy(rf_status_text, "SCANNING...", sizeof(rf_status_text));
        ui_render();
        rf_raw_begin();
        esp_err_t err = pager_ook_capture(cc_dev, PIN_CC1101_GDO0, 0,
                                          RF_RAW_CAPTURE_DEFAULT_MS, rf_raw_widths,
                                          RF_RAW_MAX_SAMPLES, &rf_raw_count);
        rf_raw_end();
        if (err != ESP_OK || !rf_raw_count) {
            strlcpy(rf_status_text, "NO SIGNAL", sizeof(rf_status_text));
            break;
        }
        rf_raw_freq_hz = radio_frequency_hz;
#if RF_PRINCETON_ENABLE
        pager_rfcode_match_t m;
        if (pager_rfcode_decode(rf_raw_widths, rf_raw_count, &m)) {
            snprintf(rf_status_text, sizeof(rf_status_text), "%.11s %06lX",
                     m.name, (unsigned long)m.code);
            break;
        }
#endif
        {
            char reason[48];
            if (pager_rfcode_rolling_hint(rf_raw_widths, rf_raw_count, reason, sizeof(reason)))
                strlcpy(rf_status_text, "ROLLING CODE?", sizeof(rf_status_text));
            else
                snprintf(rf_status_text, sizeof(rf_status_text), "%u PULSES, NO MATCH",
                         (unsigned)rf_raw_count);
        }
        break;
    }
    case 2:
        if (!rf_raw_count) {
            strlcpy(rf_status_text, "NOTHING TO REPLAY", sizeof(rf_status_text));
            break;
        }
        rf_raw_begin();
        esp_err_t terr = pager_ook_transmit(cc_dev, PIN_CC1101_GDO0,
                                            rf_raw_freq_hz, rf_raw_widths,
                                            rf_raw_count);
        rf_raw_end();
        strlcpy(rf_status_text, terr == ESP_OK ? "SENT" : "SEND FAILED",
                sizeof(rf_status_text));
        break;
    case 3:
#if RF_LOG_ENABLE
        rflog_cursor = 0;
        ui_screen = UI_RFLOG;
#else
        strlcpy(rf_status_text, "LOGGER NOT BUILT", sizeof(rf_status_text));
#endif
        break;
    case 4:
#if RF_LOG_ENABLE
        rf_log_count = 0;
        rf_log_head = 0;
        rf_log_save();
        strlcpy(rf_status_text, "LOG CLEARED", sizeof(rf_status_text));
#else
        strlcpy(rf_status_text, "LOGGER NOT BUILT", sizeof(rf_status_text));
#endif
        break;
    case 5:
        /* Gimmick rolling-code replay -- see RFROLLREPLAY's comment.
         * Mechanically identical to case 2 (replay last capture); this
         * entry exists so the one-button menu is honest about what it's
         * doing instead of silently reusing "REPLAY LAST SCAN" for a
         * capture that was already flagged as rolling-shaped. */
        if (!rf_raw_count) {
            strlcpy(rf_status_text, "NOTHING TO REPLAY", sizeof(rf_status_text));
            break;
        }
        strlcpy(rf_status_text, "GIMMICK: NOT ROLLJAM", sizeof(rf_status_text));
        ui_render();
        rf_raw_begin();
        esp_err_t rerr = pager_ook_transmit(cc_dev, PIN_CC1101_GDO0,
                                            rf_raw_freq_hz, rf_raw_widths,
                                            rf_raw_count);
        rf_raw_end();
        strlcpy(rf_status_text, rerr == ESP_OK ? "SENT (PROBABLY REJECTED)" : "SEND FAILED",
                sizeof(rf_status_text));
        break;
    case 6:
#if RFCAT_ENABLE
        if (pager_rfcat_active()) {
            pager_rfcat_stop();
            rfcat_wanted = false;
            setting_save_u8(RFCAT_NVS_KEY, 0U);
            strlcpy(rf_status_text, "RFCAT OFF", sizeof(rf_status_text));
        } else if (pager_rfcat_start()) {
            rfcat_wanted = true;
            setting_save_u8(RFCAT_NVS_KEY, 1U);
            strlcpy(rf_status_text, "RFCAT ON", sizeof(rf_status_text));
        } else {
            strlcpy(rf_status_text, "RFCAT START FAILED", sizeof(rf_status_text));
        }
#else
        strlcpy(rf_status_text, "RFCAT NOT BUILT", sizeof(rf_status_text));
#endif
        break;
    case 7:
#if BUZZER_ENABLE
        pager_buzzer_chirp();
        strlcpy(rf_status_text, "BUZZER TEST", sizeof(rf_status_text));
#else
        strlcpy(rf_status_text, "BUZZER NOT BUILT", sizeof(rf_status_text));
#endif
        break;
    case 8: /* cycle + apply the next CC1101 modulation preset */
        if (cc1101_preset_count()) {
            rf_preset_index = (rf_preset_index + 1U) % cc1101_preset_count();
            cc1101_apply_preset(rf_preset_index);
            snprintf(rf_status_text, sizeof(rf_status_text), "PRESET %s",
                     cc1101_preset_name(rf_preset_index));
        }
        break;
    case 9: { /* wait for a carrier, then capture; show RSSI (strong = intentional) */
        char cmd[] = "RFWAIT 10 1000";
        strlcpy(rf_status_text, "WAITING FOR SIGNAL", sizeof(rf_status_text));
        ui_render();
        rf_raw_count = 0;                  /* so a timeout (which leaves it stale) reads as NO SIGNAL */
        ble_handle_command(cmd);           /* same path the phone's RFWAIT uses */
        int rssi = pager_cc1101_rssi_dbm();
        if (rf_raw_count)
            snprintf(rf_status_text, sizeof(rf_status_text), "%u PULSES %d dBm",
                     (unsigned)rf_raw_count, rssi);
        else
            strlcpy(rf_status_text, "NO SIGNAL", sizeof(rf_status_text));
        break;
    }
    case 10: { /* record the live stream straight to flash (unattended) */
        char start[] = "RFREC START", stop[] = "RFREC STOP";
        ble_handle_command(rf_rec_active ? stop : start);
        strlcpy(rf_status_text, rf_rec_active ? "RECORDING..." : "REC STOPPED",
                sizeof(rf_status_text));
        break;
    }
    case 11: /* noise-filtered RF Hunter (collects repeated = likely-real codes) */
#if RF_HUNT_ENABLE && RF_PRINCETON_ENABLE
        {
            char start[] = "RFHUNT START 0 2", stop[] = "RFHUNT STOP";
            ble_handle_command(rf_hunt_active ? stop : start);
            strlcpy(rf_status_text, rf_hunt_active ? "HUNTING..." : "HUNT STOPPED",
                    sizeof(rf_status_text));
        }
#else
        strlcpy(rf_status_text, "HUNTER NOT BUILT", sizeof(rf_status_text));
#endif
        break;
    case 12: /* open the saved-file browser (.sub/.ook) */
        fs_browse_load(false);
        ui_screen = UI_FS;
        break;
    case 13: /* open the script runner (.scr) */
#if SCRIPT_ENABLE
        fs_browse_load(true);
        ui_screen = UI_FS;
#else
        strlcpy(rf_status_text, "SCRIPTS NOT BUILT", sizeof(rf_status_text));
#endif
        break;
    }
#endif /* RF_RAW_ENABLE */
}

/* ---------------- On-device file / script browser (UI_FS) --------------- */

/* Enumerate SPIFFS, keeping only .sub/.ook (files) or .scr (scripts). */
static void fs_browse_load(bool scripts)
{
    fs_count = 0;
    fs_cursor = 0;
    fs_is_scripts = scripts;
    DIR *d = opendir("/spiffs");
    if (!d)
        return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && fs_count < FS_BROWSE_MAX) {
        const char *nm = de->d_name;
        size_t n = strlen(nm);
        bool match = scripts
            ? (n > 4 && !strcasecmp(nm + n - 4, ".scr"))
            : (n > 4 && (!strcasecmp(nm + n - 4, ".sub") ||
                         !strcasecmp(nm + n - 4, ".ook") ||
                         !strcasecmp(nm + n - 4, ".txt") ||
                         !strcasecmp(nm + n - 4, ".wav") ||
                         (n > 3 && !strcasecmp(nm + n - 3, ".u8")) ||
                         (n > 6 && !strcasecmp(nm + n - 6, ".rtttl"))));
        if (match)
            strlcpy(fs_names[fs_count++], nm, sizeof(fs_names[0]));
    }
    closedir(d);
}

/* SEL short / SEL long on the browser. Actions reuse the same command
 * dispatcher the phone drives, so behaviour is identical to the apps. */
static void fs_execute(bool long_press)
{
    if (!fs_count)
        return;
    char cmd[80];
    const char *name = fs_names[fs_cursor];
    if (fs_is_scripts) {
#if SCRIPT_ENABLE
        if (long_press) {
            char stop[] = "SCRIPT STOP";
            ble_handle_command(stop);
        } else {
            char base[40];
            strlcpy(base, name, sizeof(base));
            char *dot = strrchr(base, '.');
            if (dot) *dot = '\0';         /* SCRIPT RUN takes the name without .scr */
            snprintf(cmd, sizeof(cmd), "SCRIPT RUN %s", base);
            ble_handle_command(cmd);
        }
#endif
        return;
    }
    size_t nlen = strlen(name);
    bool is_txt = nlen > 4 && !strcasecmp(name + nlen - 4, ".txt");
#if AUDIO_ENABLE
    bool is_audio = (nlen > 4 && !strcasecmp(name + nlen - 4, ".wav")) ||
                    (nlen > 3 && !strcasecmp(name + nlen - 3, ".u8")) ||
                    (nlen > 6 && !strcasecmp(name + nlen - 6, ".rtttl"));
    if (is_audio && !long_press) {         /* play it on the NFM transmitter */
        if (pager_audio_active()) { audio_stop_all(); return; }
        bool was_override = audio_override;
        if (!strncmp(audio_err, "REG ", 4) && xTaskGetTickCount() - audio_warn_tick < pdMS_TO_TICKS(10000))
            audio_override = true;              /* second tap = TX anyway */
        audio_err[0] = '\0';
        if (!audio_play(name) && !strncmp(audio_err, "REG ", 4)) {
            audio_warn_tick = xTaskGetTickCount();
            ESP_LOGW(TAG, "%s: tap again within 10 s to transmit anyway", audio_err + 4);
#if BUZZER_ENABLE
            pager_buzzer_beep(400U, 300U);
#endif
        }
        audio_override = was_override;
        return;
    }
#endif
    if (is_txt && !long_press) {           /* peek a .txt note right on the OLED */
        char path[72];
        snprintf(path, sizeof(path), "/spiffs/%s", name);
        FILE *f = fopen(path, "r");
        if (f) {
            size_t got = fread(fs_preview, 1, sizeof(fs_preview) - 1U, f);
            fs_preview[got] = '\0';
            fclose(f);
        } else {
            strlcpy(fs_preview, "(cannot open)", sizeof(fs_preview));
        }
        fs_preview_active = true;
        return;
    }
    if (long_press) {                     /* delete (the hold-cue already confirmed it) */
        snprintf(cmd, sizeof(cmd), "RFRM %s", name);
        ble_handle_command(cmd);
        fs_browse_load(false);
    } else {                              /* load + replay (.sub/.ook) */
        snprintf(cmd, sizeof(cmd), "RFLOAD %s", name);
        ble_handle_command(cmd);
        char play[] = "RFPLAY";
        ble_handle_command(play);
    }
}

static void ui_draw_fs(void)
{
    if (fs_preview_active) {               /* .txt peek: wrap the note across the screen */
        oled_text(0, 0, fs_names[fs_cursor]);
        char lb[22];
        unsigned col = 0, y = 12;
        for (unsigned i = 0; fs_preview[i] && y <= 44; i++) {
            char c = fs_preview[i];
            if (c == '\r') continue;
            if (c == '\n' || col >= 21) {
                lb[col] = '\0';
                oled_text(0, y, lb);
                y += 10; col = 0;
                if (c == '\n') continue;
            }
            lb[col++] = c;
        }
        if (col && y <= 44) { lb[col] = '\0'; oled_text(0, y, lb); }
        oled_text(0, 57, "UP/DN: BACK");
        return;
    }
    oled_text(0, 0, fs_is_scripts ? "SCRIPTS" : "SAVED FILES");
    if (!fs_count) {
        oled_text(0, 20, "NONE FOUND");
        oled_text(0, 57, "BOOT:NEXT HOLD:MENU");
        return;
    }
    char line[24];
    snprintf(line, sizeof(line), "%u/%u", fs_cursor + 1U, fs_count);
    oled_text(0, 10, line);
    oled_text(0, 22, fs_names[fs_cursor]);
    oled_text(0, 36, fs_is_scripts ? "SEL=RUN  HOLD=STOP"
                                    : "SEL=OPEN  HOLD=DEL");
    oled_text(0, 49, "UP/DN PICK ITEM");
    oled_text(0, 57, "BOOT:NEXT HOLD:MENU");
}

/* ---------------------------- BLE commands ---------------------------- */

static bool parse_u32(const char *text, uint32_t max, uint32_t *out)
{
    char *end;
    if (!text || !*text)
        return false;
    unsigned long long v = strtoull(text, &end, 10);
    if (*end || v > max)
        return false;
    *out = (uint32_t)v;
    return true;
}

/* Accepts "433.92" (MHz) or "433920000" (Hz); a value with a dot or below 1000 is MHz. */
static bool parse_frequency(const char *text, uint32_t *out_hz)
{
    char *end;
    double v = strtod(text, &end);
    if (end == text || *end)
        return false;
    double hz = (strchr(text, '.') || v < 1000.0) ? v * 1e6 : v;
    if (hz < (double)TUNE_MIN_HZ || hz > (double)TUNE_MAX_HZ)
        return false;
    *out_hz = (uint32_t)(hz + 0.5);
    return true;
}

static void ble_cmd_status(void)
{
    char battery[16] = "";
#if BATTERY_MONITOR_ENABLE
    if (battery_voltage_valid)
        snprintf(battery, sizeof(battery), " BAT %u%%", battery_percent_now());
#endif
    pager_ble_printf("FREQ %lu.%03lu MHZ MYRIC %lu FILTER %s BAUD %u HIST %u%s\n",
                     (unsigned long)(radio_frequency_hz / 1000000UL),
                     (unsigned long)((radio_frequency_hz / 1000UL) % 1000UL),
                     (unsigned long)my_ric, monitor_mode ? "ALL" : "MY",
                     (unsigned)current_baud, history_count, battery);
}

static void ble_cmd_send(char *args)
{
#if !BLE_ALLOW_TX
    (void)args;
    pager_ble_send("ERR TX DISABLED IN BUILD\n");
#else
    char *text = args ? strchr(args, ' ') : NULL;
    uint32_t ric;
    if (text)
        *text++ = '\0';
    if (!text || !parse_u32(args, 0x1FFFFFU, &ric) || !*text) {
        pager_ble_send("ERR USAGE: SEND <ric> <text>\n");
        return;
    }
    if (strlen(text) > TX_MAX_MESSAGE_CHARS) {
        pager_ble_printf("ERR TEXT OVER %u CHARS\n", (unsigned)TX_MAX_MESSAGE_CHARS);
        return;
    }
    for (const char *c = text; *c; c++) {
        if ((unsigned char)*c < 0x20U || (unsigned char)*c > 0x7EU) {
            pager_ble_send("ERR ASCII ONLY\n");
            return;
        }
    }
    pager_ble_send("SENDING\n");
    esp_err_t err = tx_send_page(ric, text);
    pager_ble_send(err == ESP_OK ? "OK SENT\n" :
                   err == ESP_ERR_INVALID_STATE ? "ERR WAIT FOR TX INTERVAL\n" :
                   "ERR TX FAILED\n");
#endif
}

#if RF_RAW_ENABLE && BLE_ALLOW_RF_RAW
/* RFPUT upload state: while active, raw incoming BLE lines are appended
 * to rfput_fp instead of being parsed as commands (see ble_service()).
 * Mirrors RFGET's SUBFILE START/END framing, in reverse. */
#define RFPUT_MAX_LINES 4000U
static FILE *rfput_fp = NULL;
static char rfput_name[64];
static unsigned rfput_lines;

static bool rfput_active(void) { return rfput_fp != NULL; }

/* Called from ble_service() for each raw line while an RFPUT is open. */
static void rfput_feed_line(const char *line)
{
    if (!strcmp(line, "PUT END")) {
        fclose(rfput_fp);
        rfput_fp = NULL;
        pager_ble_printf("OK SAVED %s (%u lines)\n", rfput_name, rfput_lines);
        return;
    }
    if (rfput_lines >= RFPUT_MAX_LINES) {
        fclose(rfput_fp);
        rfput_fp = NULL;
        pager_ble_send("ERR PUT TOO LARGE, ABORTED\n");
        return;
    }
    file_write_all(rfput_fp, line, strlen(line));
    file_write_all(rfput_fp, "\n", 1);
    rfput_lines++;
}
#endif /* RF_RAW_ENABLE && BLE_ALLOW_RF_RAW */

static void ble_handle_command(char *line)
{
    while (*line == ' ')
        line++;
    char *args = strchr(line, ' ');
    if (args) {
        *args++ = '\0';
        while (*args == ' ')
            args++;
    }
    for (char *c = line; *c; c++)
        *c = (char)((*c >= 'a' && *c <= 'z') ? *c - 32 : *c);
    if (!*line)
        return;

    if (!strcmp(line, "HELP")) {
        pager_ble_send("STATUS | HIST [n] | RICS\n"
                       "SEND <ric> <text>\n"
                       "FREQ <MHz> | MYRIC <ric> | FILTER ALL|MY | CLEAR\n"
                       "SLEEP ON|OFF\n"
                       "NAME [text|DEFAULT] | PIN [123456|RANDOM]\n"
                       "TXPOWER [-30|-20|-15|-10|0|5|7|10] (dBm, every transmitter)\n"
                       "RFPRESET [name]\n"
                       "RFFAN START|STOP|STATUS [center_MHz] [step_kHz] [BLE]\n"
#if RF_RAW_ENABLE && BLE_ALLOW_RF_RAW
                       "RFCAP [ms] [MHz] | RFPLAY [MHz] [secs] | RFSEND <MHz> <w,w,...>\n"
                       "RFROLLREPLAY [MHz]  (gimmick replay of last capture, NOT RollJam)\n"
                       "RFSTREAM START|STOP [MHz] [SAVE [name]]  -- BLE stream, opt. save .ook\n"
                       "RFREC START [name] [MHz] | RFREC STOP | RFREC STATUS  -- flash+BLE\n"
                       "RFWAIT [timeout_s] [cap_ms] [MHz] [SAVE [name]]  -- wait for carrier\n"
                       "RFLOOP [tries] [cap_ms] [MHz]  -- repeat capture until decode\n"
                       "RFHUNT START [mins] [min_hits] [cap_ms] [MHz] | STOP | RESULTS | CLEAR\n"
                       "SCRIPT RUN <name> | LIST | STOP | STATUS  -- .scr files in SPIFFS\n"
                       "RFBUF [CLEAR|FREQ <MHz>|ADD w,...] | RFSUB\n"
                       "RFLS | RFSAVE [name] | RFSAVEB [name] | RFLOAD <name> | RFRM <name> | RFGET <name>\n"
                       "RFPUT <name>  -- upload/create/edit a file: send lines, end with \"PUT END\"\n"
                       "RFSCAN [start_MHz] [stop_MHz] [step_kHz]\n"
#if RF_PRINCETON_ENABLE
                       "RFDECODE | RFCODESEND <proto> <hex> [T us] [rpts] [MHz] [secs]\n"
#endif
#if RF_LOG_ENABLE && BLE_ALLOW_RF_LOG
                       "RFLOG ON|OFF|STATUS | RFLOGREAD [n] | RFLOGDUMP | RFLOGCLEAR\n"
#if RF_PRINCETON_ENABLE
                       "RFLOGPLAY [n] [secs]\n"
#endif
#endif
#if RF_PRINCETON_ENABLE
                       "REMOTE LIST|ADD <n> <proto> <hex> [T=us] [RPT=n]|SEND <n> [secs]|SAVE <n>|DEL <n>|INFO <n>\n"
                       "GPS <lat> <lon> [epoch_s]  -- sync RTC + set location for sighting log\n"
                       "PAGELOGDUMP | PAGELOGCLEAR  -- stream/clear POCSAG wardrive CSV\n"
#endif
#endif
#if RF_BRUTE_ENABLE && BLE_ALLOW_RF_BRUTE && RF_PRINCETON_ENABLE
                       "RFBRUTE START <proto> <bits> [start] [end] [T us] [delay_ms] [MHz]\n"
                       "        | DEBRUIJN <proto> <bits> [T us] [MHz] | STOP | STATUS\n"
#endif
#if RF_PKT_ENABLE && BLE_ALLOW_RF_PKT
                       "RFPEEK <reg> | RFPOKE <reg> <val> | RFSTROBE <cmd>\n"
                       "RFPKTCFG <2FSK|GFSK|ASK|4FSK|MSK> <drate> <chanbw> <sync hex> <maxlen> [MHz]\n"
                       "RFPKTTX <hex> | RFPKTRX [timeout_ms]\n"
#endif
#if RFCAT_ENABLE && BLE_ALLOW_RFCAT
                       "RFCAT ON|OFF|STATUS  -- rfcat-compatible bridge on the USB console link\n"
#endif
#if RF_TESTSIG_ENABLE && BLE_ALLOW_RF_TESTSIG
                       "RFTESTSIG <CW|CHIRP|NOISE> <secs> CONFIRM [MHz]  -- SDR test waveforms,\n"
                       "   NOT for jamming; disabled at build time unless RF_TESTSIG_ENABLE=1\n"
#endif
#if BUZZER_ENABLE && BLE_ALLOW_BUZZER
                       "BUZZER TEST | BEEP <freq_hz> [ms] | OFF\n"
#if AUDIO_ENABLE && BLE_ALLOW_AUDIO
                       "AUDIO STATUS|STOP|TUNES|TONE [hz]|PLAY <tune|file>|STREAM|RX [MHz]\n"
                       "AUDIO FREQ <MHz>|DEV <hz>|PWR LOW|MID|HIGH|CTCSS <hz>|OFF  -- NFM music mode\n"
                       "AUDIO UPLOAD <name> <bytes>  -- binary file upload on the audio-in char\n"
#endif
#endif
                       );
    } else if (!strcmp(line, "STATUS")) {
        ble_cmd_status();
    } else if (!strcmp(line, "RICS")) {
        for (size_t i = 0; i < ric_preset_count; i++)
            pager_ble_printf("%lu %s\n", (unsigned long)ric_presets[i].ric,
                             ric_presets[i].label);
    } else if (!strcmp(line, "HIST")) {
        uint32_t n = 3;
        if (args && *args && !parse_u32(args, HISTORY_COUNT, &n)) {
            pager_ble_send("ERR USAGE: HIST [n]\n");
            return;
        }
        if (n > history_count)
            n = history_count;
        if (!n)
            pager_ble_send("EMPTY\n");
        for (uint32_t age = 0; age < n; age++) {
            pager_message_t *m = history_at_age(age);
            if (m)
                pager_ble_printf("H%u %lu %s\n", (unsigned)age,
                                 (unsigned long)m->ric, m->text);
        }
    } else if (!strcmp(line, "SEND")) {
        ble_cmd_send(args);
#if BLE_ALLOW_CONFIG
    } else if (!strcmp(line, "FREQ")) {
        uint32_t hz;
        if (!args || !parse_frequency(args, &hz)) {
            pager_ble_printf("ERR USAGE: FREQ <%lu-%lu MHz>\n",
                             (unsigned long)(TUNE_MIN_HZ / 1000000UL),
                             (unsigned long)(TUNE_MAX_HZ / 1000000UL));
            return;
        }
        radio_frequency_hz = cc1101_retune(hz);
        setting_save_u32(FREQ_NVS_KEY, radio_frequency_hz);
        reset_receiver_after_wake();
        ble_cmd_status();
    } else if (!strcmp(line, "MYRIC")) {
        uint32_t value;
        if (!args || !parse_u32(args, 0x1FFFFFU, &value)) {
            pager_ble_send("ERR USAGE: MYRIC <0-2097151>\n");
            return;
        }
        ui_set_my_ric(value);
        ble_cmd_status();
    } else if (!strcmp(line, "FILTER")) {
        bool all;
        if (args && !strcasecmp(args, "ALL")) {
            all = true;
        } else if (args && !strcasecmp(args, "MY")) {
            all = false;
        } else {
            pager_ble_send("ERR USAGE: FILTER ALL|MY\n");
            return;
        }
        if (all != monitor_mode) {
            monitor_mode = all;
            history_count = 0;
            history_head = 0;
            history_cursor = 0;
            text_page = 0;
            history_storage_save();
            setting_save_u8(FILTER_NVS_KEY, monitor_mode ? 1U : 0U);
        }
        ble_cmd_status();
    } else if (!strcmp(line, "CLEAR")) {
        history_count = 0;
        history_head = 0;
        history_cursor = 0;
        text_page = 0;
        history_storage_save();
        pager_ble_send("OK CLEARED\n");
#endif /* BLE_ALLOW_CONFIG */
#if RF_RAW_ENABLE && BLE_ALLOW_RF_RAW
    } else if (!strcmp(line, "RFCAP")) {
#if RF_LOG_ENABLE
        if (rf_log_active) {
            pager_ble_send("ERR LOGGER IS RUNNING, RFLOG OFF FIRST\n");
            return;
        }
#endif
        char *freq_arg = args ? strchr(args, ' ') : NULL;
        if (freq_arg)
            *freq_arg++ = '\0';
        uint32_t ms = RF_RAW_CAPTURE_DEFAULT_MS;
        uint32_t freq_hz = 0;
        if (args && *args && !parse_u32(args, RF_RAW_CAPTURE_MAX_MS, &ms)) {
            pager_ble_printf("ERR USAGE: RFCAP [1-%lu ms] [MHz]\n",
                             (unsigned long)RF_RAW_CAPTURE_MAX_MS);
            return;
        }
        if (freq_arg && *freq_arg && !parse_frequency(freq_arg, &freq_hz)) {
            pager_ble_send("ERR BAD FREQUENCY\n");
            return;
        }
        if (!ms)
            ms = RF_RAW_CAPTURE_DEFAULT_MS;
        pager_ble_send("CAPTURING\n");
        rf_raw_begin();
        esp_err_t err = pager_ook_capture(cc_dev, PIN_CC1101_GDO0, freq_hz, ms,
                                          rf_raw_widths, RF_RAW_MAX_SAMPLES,
                                          &rf_raw_count);
        rf_raw_end();
        if (err != ESP_OK) {
            pager_ble_send("ERR CAPTURE FAILED\n");
        } else {
            rf_raw_freq_hz = freq_hz ? freq_hz : radio_frequency_hz;
            pager_ble_printf("RFCAP %u %lu\n", (unsigned)rf_raw_count,
                             (unsigned long)rf_raw_freq_hz);
            ble_send_widths("RFD", rf_raw_widths, rf_raw_count);
#if RF_PRINCETON_ENABLE
            rf_raw_report_decode();
#endif
            /* Auto-save and decode on long captures (> 2 s). */
            if (ms > 2000U && rf_raw_count > 50U)
                rf_raw_autosave();
        }
    } else if (!strcmp(line, "RFPLAY")) {
#if RF_LOG_ENABLE
        if (rf_log_active) {
            pager_ble_send("ERR LOGGER IS RUNNING, RFLOG OFF FIRST\n");
            return;
        }
#endif
        uint32_t freq_hz = 0;
        uint32_t secs = 0;
        if (args && *args) {
            char *secs_str = strchr(args, ' ');
            if (secs_str)
                *secs_str++ = '\0';
            if (!parse_frequency(args, &freq_hz)) {
                /* Not a valid frequency — treat as seconds */
                if (!parse_u32(args, 60U, &secs)) {
                    pager_ble_send("ERR USAGE: RFPLAY [MHz] [secs]\n");
                    return;
                }
                freq_hz = 0;
            } else if (secs_str && *secs_str) {
                while (*secs_str == ' ') secs_str++;
                if (*secs_str && !parse_u32(secs_str, 60U, &secs)) {
                    pager_ble_send("ERR USAGE: RFPLAY [MHz] [secs]\n");
                    return;
                }
            }
        }
        if (!rf_raw_count) {
            pager_ble_send("ERR NO CAPTURE YET\n");
            return;
        }
        heap_checkpoint("before RFPLAY");
        pager_ble_send(secs ? "PLAYING (REPEAT)\n" : "PLAYING\n");
        rf_raw_begin();
        uint32_t play_freq = freq_hz ? freq_hz : rf_raw_freq_hz;
        esp_err_t err = ESP_OK;
        unsigned play_times = 0;
        TickType_t play_deadline = secs
            ? xTaskGetTickCount() + pdMS_TO_TICKS((uint32_t)secs * 1000U) : 0;
        do {
            err = pager_ook_transmit(cc_dev, PIN_CC1101_GDO0, play_freq,
                                     rf_raw_widths, rf_raw_count);
            play_times++;
        } while (secs && err == ESP_OK &&
                 (int32_t)(xTaskGetTickCount() - play_deadline) < 0);
        rf_raw_end();
        heap_checkpoint("RFPLAY transmit");
        if (err == ESP_OK)
            pager_ble_printf("OK PLAYED %u TIME%s\n", play_times,
                             play_times != 1U ? "S" : "");
        else
            pager_ble_send("ERR PLAY FAILED\n");
    } else if (!strcmp(line, "RFROLLREPLAY")) {
        /*
         * Explicitly-labeled gimmick: capture a remote press out of range
         * of the receiver (RFCAP, far from the door/gate/car), walk back
         * within range later, then RFROLLREPLAY to transmit that exact
         * same captured frame. This is NOT RollJam -- RollJam needs a
         * second radio to jam the receiver while capturing so the real
         * code never reaches it, then replay that *unused* code later.
         * This project has one CC1101, so there's no jamming step: the
         * frame it replays is simply the stale one the remote already
         * sent, which almost all real rolling-code receivers reject
         * outright because its counter has already been consumed (or a
         * newer one seen since). It is offered anyway because "press
         * far away, trigger later" is a fun, harmless party trick to try
         * -- just not a working attack, and the firmware says so instead
         * of pretending otherwise.
         */
#if RF_LOG_ENABLE
        if (rf_log_active) {
            pager_ble_send("ERR LOGGER IS RUNNING, RFLOG OFF FIRST\n");
            return;
        }
#endif
        if (!rf_raw_count) {
            pager_ble_send("ERR NO CAPTURE YET (RFCAP first)\n");
            return;
        }
        uint32_t freq_hz = 0;
        if (args && *args && !parse_frequency(args, &freq_hz)) {
            pager_ble_send("ERR USAGE: RFROLLREPLAY [MHz]\n");
            return;
        }
        char reason[80];
        bool looks_rolling = pager_rfcode_rolling_hint(rf_raw_widths, rf_raw_count,
                                                        reason, sizeof(reason));
        pager_ble_send("GIMMICK REPLAY -- NOT ROLLJAM, NO JAMMING, ONE RADIO ONLY.\n"
                       "THIS REPLAYS A STALE CODE AND WILL ALMOST CERTAINLY BE\n"
                       "REJECTED BY A REAL ROLLING-CODE RECEIVER. NOVELTY ONLY.\n");
        if (looks_rolling)
            pager_ble_printf("CAPTURE LOOKS LIKE: %s\n", reason);
        else
            pager_ble_send("CAPTURE DOES NOT EVEN LOOK ROLLING-SHAPED -- "
                           "REPLAYING IT ANYWAY.\n");
        rf_raw_begin();
        uint32_t play_freq = freq_hz ? freq_hz : rf_raw_freq_hz;
        esp_err_t err = pager_ook_transmit(cc_dev, PIN_CC1101_GDO0, play_freq,
                                           rf_raw_widths, rf_raw_count);
        rf_raw_end();
        pager_ble_send(err == ESP_OK ? "OK SENT (probably rejected, as warned)\n"
                                     : "ERR SEND FAILED\n");
    } else if (!strcmp(line, "RFSEND")) {
#if RF_LOG_ENABLE
        if (rf_log_active) {
            pager_ble_send("ERR LOGGER IS RUNNING, RFLOG OFF FIRST\n");
            return;
        }
#endif
        char *csv = args ? strchr(args, ' ') : NULL;
        uint32_t freq_hz;
        if (csv)
            *csv++ = '\0';
        size_t count = 0;
        uint16_t widths[RF_RAW_SEND_MAX_PULSES];
        if (!csv || !*csv || !parse_frequency(args, &freq_hz) ||
            !parse_width_csv(csv, widths, RF_RAW_SEND_MAX_PULSES, &count)) {
            pager_ble_printf("ERR USAGE: RFSEND <MHz> <w,w,...> (max %u pulses)\n",
                             (unsigned)RF_RAW_SEND_MAX_PULSES);
            return;
        }
        pager_ble_send("SENDING\n");
        rf_raw_begin();
        esp_err_t err = pager_ook_transmit(cc_dev, PIN_CC1101_GDO0, freq_hz,
                                           widths, count);
        rf_raw_end();
        pager_ble_send(err == ESP_OK ? "OK SENT\n" : "ERR SEND FAILED\n");
    } else if (!strcmp(line, "RFSUB")) {
        /* Export the last capture as a Flipper Sub-GHz .sub file over BLE. */
        if (!rf_raw_count) {
            pager_ble_send("ERR NO CAPTURE YET\n");
            return;
        }
        pager_ble_send("Filetype: Flipper SubGhz RAW File\n"
                       "Version: 1\n");
        pager_ble_printf("Frequency: %lu\n", (unsigned long)rf_raw_freq_hz);
        pager_ble_send("Preset: FuriHalSubGhzPresetOok650Async\n"
                       "Protocol: RAW\n");
        /* Flipper RAW_Data: space-separated signed integers, positive=carrier on,
         * negative=carrier off.  Split into chunks to fit BLE notifications. */
        char sub_line[160];
        size_t sub_len = 0;
        for (size_t si = 0; si < rf_raw_count; si++) {
            int sign = ((si & 1U) == 0U) ? 1 : -1;
            int sub_n = snprintf(sub_line + sub_len, sizeof(sub_line) - sub_len,
                                 "%s%d", (si == 0U) ? "RAW_Data: " : " ",
                                 sign * (int)(uint32_t)rf_raw_widths[si]);
            if (sub_n < 0 || sub_len + (size_t)sub_n + 20U >= sizeof(sub_line) ||
                si + 1U == rf_raw_count) {
                if (si + 1U == rf_raw_count && sub_n > 0)
                    sub_len += (size_t)sub_n;
                sub_line[sub_len++] = '\n';
                sub_line[sub_len] = '\0';
                pager_ble_send(sub_line);
                sub_len = 0;
                if (si + 1U < rf_raw_count)
                    si--; /* retry this sample on the new line */
            } else {
                sub_len += (size_t)sub_n;
            }
        }
    } else if (!strcmp(line, "RFBUF")) {
        /* Load raw pulse data from the phone into rf_raw_widths so RFPLAY can replay it.
         * RFBUF CLEAR          — reset the buffer
         * RFBUF FREQ <MHz>     — set the frequency that will be used on RFPLAY
         * RFBUF ADD w1,w2,...  — append widths to the buffer */
        if (!args || !*args) {
            pager_ble_printf("RFBUF SIZE=%u FREQ=%lu\n",
                             (unsigned)rf_raw_count, (unsigned long)rf_raw_freq_hz);
        } else if (!strcasecmp(args, "CLEAR")) {
            rf_raw_count = 0;
            rf_raw_freq_hz = radio_frequency_hz;
            pager_ble_send("OK CLEARED\n");
        } else if (!strncasecmp(args, "FREQ ", 5)) {
            uint32_t buf_hz;
            if (!parse_frequency(args + 5U, &buf_hz)) {
                pager_ble_send("ERR BAD FREQUENCY\n");
                return;
            }
            rf_raw_freq_hz = buf_hz;
            pager_ble_printf("OK FREQ %lu\n", (unsigned long)rf_raw_freq_hz);
        } else if (!strncasecmp(args, "ADD ", 4)) {
            char *csv = args + 4U;
            size_t added = 0;
            if (rf_raw_count >= RF_RAW_MAX_SAMPLES) {
                pager_ble_send("ERR BUFFER FULL\n");
            } else if (!parse_width_csv(csv, rf_raw_widths + rf_raw_count,
                                        RF_RAW_MAX_SAMPLES - rf_raw_count, &added)) {
                pager_ble_send("ERR PARSE FAILED\n");
            } else {
                rf_raw_count += added;
                pager_ble_printf("OK SIZE=%u\n", (unsigned)rf_raw_count);
            }
        } else {
            pager_ble_send("ERR USAGE: RFBUF [CLEAR|FREQ <MHz>|ADD w,...]\n");
        }
    } else if (!strcmp(line, "RFSTREAM")) {
#if RF_LOG_ENABLE
        if (rf_log_active) {
            pager_ble_send("ERR LOGGER IS RUNNING, RFLOG OFF FIRST\n");
            return;
        }
#endif
        bool stream_on  = args && !strncasecmp(args, "START", 5) &&
                          (args[5]==' ' || args[5]=='\0');
        bool stream_off = args && !strcasecmp(args, "STOP");
        if (!stream_on && !stream_off) {
            pager_ble_printf("RFSTREAM %s\n", rf_stream_active ? "ON" : "OFF");
            return;
        }
        if (stream_on && !rf_stream_active) {
            if (rf_rec_active) {
                pager_ble_send("ERR RFREC ACTIVE, RFREC STOP FIRST\n");
                return;
            }
            /* Parse: RFSTREAM START [MHz] [SAVE [name]] */
            char sargs[128] = "";
            if (args[5]==' ') strlcpy(sargs, args + 6, sizeof(sargs));
            /* Look for SAVE keyword */
            char *save_p = NULL;
            {
                char *sp = sargs;
                while (*sp) {
                    if (!strncasecmp(sp, "SAVE", 4) && (sp[4]==' ' || sp[4]=='\0')) {
                        save_p = sp + 4;
                        while (*save_p == ' ') save_p++;
                        *sp = '\0';
                        break;
                    }
                    sp++;
                }
            }
            /* Frequency sits before SAVE (or is the whole arg) */
            uint32_t stream_freq = 0;
            char *freq_p = sargs;
            while (*freq_p == ' ') freq_p++;
            if (*freq_p) parse_frequency(freq_p, &stream_freq);

#if RF_REC_ENABLE
            if (save_p) {
                /* Open .ook file for RFSTREAM+SAVE mode */
                if (*save_p)
                    snprintf(rf_rec_fname, sizeof(rf_rec_fname), "%.55s.ook", save_p);
                else
                    snprintf(rf_rec_fname, sizeof(rf_rec_fname), "str_%lu.ook",
                             (unsigned long)(xTaskGetTickCount() / 1000U));
                char sfull[72];
                snprintf(sfull, sizeof(sfull), "/spiffs/%.63s", rf_rec_fname);
                FILE *sf = fopen(sfull, "wb");
                if (!sf) {
                    pager_ble_printf("ERR OPEN FAILED %s\n", rf_rec_fname);
                    return;
                }
                const uint8_t sm[4] = {'O','O','K',1};
                uint32_t shz = stream_freq ? stream_freq : radio_frequency_hz;
                fwrite(sm, 1, 4, sf);
                fwrite(&shz, 4, 1, sf);
                rf_rec_file  = sf;
                rf_rec_count = 0;
            }
#endif
            rf_raw_count = 0;
            rf_raw_freq_hz = stream_freq ? stream_freq : radio_frequency_hz;
            rf_raw_begin();
            esp_err_t serr = pager_ook_stream_start(cc_dev, PIN_CC1101_GDO0,
                                                     stream_freq);
            if (serr != ESP_OK) {
#if RF_REC_ENABLE
                if (rf_rec_file) { fclose(rf_rec_file); rf_rec_file = NULL; }
#endif
                rf_raw_end();
                pager_ble_send("ERR STREAM START FAILED\n");
                return;
            }
            rf_stream_active = true;
#if RF_REC_ENABLE
            pager_ble_printf("RFSTREAM ON %lu HZ%s\n",
                             (unsigned long)(stream_freq ? stream_freq : radio_frequency_hz),
                             rf_rec_file ? " SAVING" : "");
#else
            pager_ble_printf("RFSTREAM ON %lu HZ\n",
                             (unsigned long)(stream_freq ? stream_freq : radio_frequency_hz));
#endif
        } else if (stream_off && rf_stream_active) {
            pager_ook_stream_stop(cc_dev, PIN_CC1101_GDO0);
            rf_stream_active = false;
#if RF_REC_ENABLE
            if (rf_rec_file) {
                /* Drain remaining ring buffer into file */
                size_t last_n;
                while (pager_ook_stream_poll(rf_stream_chunk, RF_STREAM_CHUNK_SIZE,
                                             &last_n) && last_n > 0) {
                    fwrite(rf_stream_chunk, 2U, last_n, rf_rec_file);
                    rf_rec_count += (uint32_t)last_n;
                }
                fclose(rf_rec_file);
                rf_rec_file = NULL;
                pager_ble_printf("RFSTREAM OFF SAVED %s COUNT=%lu\n",
                                 rf_rec_fname, (unsigned long)rf_rec_count);
                rf_rec_count = 0;
            } else {
                pager_ble_send("RFSTREAM OFF\n");
            }
#else
            pager_ble_send("RFSTREAM OFF\n");
#endif
            rf_raw_end();
#if RF_PRINCETON_ENABLE
            if (rf_raw_count > 0U)
                rf_raw_report_decode();
            if (rf_raw_count > 50U)
                rf_raw_autosave();
#endif
        } else {
            pager_ble_printf("RFSTREAM %s\n", rf_stream_active ? "ON" : "OFF");
        }
#if RF_REC_ENABLE
    } else if (!strcmp(line, "RFREC")) {
        /* Long OOK recording to SPIFFS binary .ook file.
         * RFREC START [name] [MHz]  — open file and start streaming ISR
         * RFREC STOP                — drain, close, restore POCSAG RX
         * RFREC STATUS              — report pulse count so far */
#if RF_LOG_ENABLE
        if (rf_log_active) {
            pager_ble_send("ERR LOGGER IS RUNNING, RFLOG OFF FIRST\n");
            return;
        }
#endif
        if (!args || !*args || !strcasecmp(args, "STATUS")) {
            if (rf_rec_active)
                pager_ble_printf("REC ON %s COUNT=%lu\n", rf_rec_fname,
                                 (unsigned long)rf_rec_count);
            else
                pager_ble_send("REC OFF\n");
        } else if (!strcasecmp(args, "STOP")) {
            if (!rf_rec_active) {
                pager_ble_send("ERR NOT RECORDING\n");
            } else {
                size_t last_n;
                while (pager_ook_stream_poll(rf_stream_chunk, RF_STREAM_CHUNK_SIZE,
                                             &last_n) && last_n > 0) {
                    fwrite(rf_stream_chunk, 2U, last_n, rf_rec_file);
                    rf_rec_count += (uint32_t)last_n;
                }
                pager_ook_stream_stop(cc_dev, PIN_CC1101_GDO0);
                fclose(rf_rec_file);
                rf_rec_file = NULL;
                rf_rec_active = false;
                rf_raw_end();
                pager_ble_printf("OK REC STOP %s COUNT=%lu\n",
                                 rf_rec_fname, (unsigned long)rf_rec_count);
            }
        } else {
            /* START [name] [MHz] */
            if (rf_stream_active) {
                pager_ble_send("ERR RFSTREAM ACTIVE, STOP FIRST\n");
                return;
            }
            if (rf_rec_active) {
                pager_ble_send("ERR ALREADY RECORDING, RFREC STOP FIRST\n");
                return;
            }
            /* Skip leading "START" keyword if present */
            char *p = args;
            if (!strncasecmp(p, "START", 5) && (p[5]==' ' || p[5]=='\0'))
                p += 5;
            while (*p == ' ') p++;

            /* Parse: optional trailing frequency token */
            char name_buf[48] = "";
            uint32_t rec_freq = 0;
            char *last_sp = strrchr(p, ' ');
            if (last_sp) {
                uint32_t f;
                if (parse_frequency(last_sp + 1, &f)) {
                    rec_freq = f;
                    size_t nlen = (size_t)(last_sp - p);
                    if (nlen >= sizeof(name_buf)) nlen = sizeof(name_buf) - 1;
                    memcpy(name_buf, p, nlen);
                    name_buf[nlen] = '\0';
                } else {
                    strlcpy(name_buf, p, sizeof(name_buf));
                }
            } else if (*p) {
                uint32_t f;
                if (parse_frequency(p, &f))
                    rec_freq = f;
                else
                    strlcpy(name_buf, p, sizeof(name_buf));
            }

            if (name_buf[0])
                snprintf(rf_rec_fname, sizeof(rf_rec_fname), "%.55s.ook", name_buf);
            else
                snprintf(rf_rec_fname, sizeof(rf_rec_fname), "rec_%lu.ook",
                         (unsigned long)(xTaskGetTickCount() / 1000U));

            char full_path[72];
            snprintf(full_path, sizeof(full_path), "/spiffs/%.63s", rf_rec_fname);
            FILE *rf = fopen(full_path, "wb");
            if (!rf) {
                pager_ble_printf("ERR OPEN FAILED %s\n", rf_rec_fname);
                return;
            }
            const uint8_t ook_magic[4] = {'O','O','K',1};
            uint32_t hdr_freq = rec_freq ? rec_freq : radio_frequency_hz;
            fwrite(ook_magic, 1, 4, rf);
            fwrite(&hdr_freq, 4, 1, rf);

            rf_raw_begin();
            esp_err_t rec_err = pager_ook_stream_start(cc_dev, PIN_CC1101_GDO0, rec_freq);
            if (rec_err != ESP_OK) {
                fclose(rf);
                remove(full_path);
                rf_raw_end();
                pager_ble_send("ERR STREAM START FAILED\n");
                return;
            }
            rf_rec_file = rf;
            rf_rec_count = 0;
            rf_rec_active = true;
            pager_ble_printf("OK REC START %s %lu HZ\n",
                             rf_rec_fname, (unsigned long)hdr_freq);
        }
#endif /* RF_REC_ENABLE */
    } else if (!strcmp(line, "RFWAIT")) {
        /* Wait for OOK carrier, then capture.
         * RFWAIT [timeout_s] [capture_ms] [MHz] [SAVE [name]]
         * Defaults: timeout=10 s, capture=1000 ms, current freq.
         * Sets up OOK RX, polls GDO0 for signal, then captures (RFREC if
         * SAVE given, RFCAP otherwise).  While waiting, 'RFS WAIT ...' lines
         * report RSSI every second so the phone can show a live bar. */
#if RF_LOG_ENABLE
        if (rf_log_active) { pager_ble_send("ERR LOGGER IS RUNNING\n"); return; }
#endif
        if (rf_stream_active || rf_rec_active) {
            pager_ble_send("ERR STREAM/REC ACTIVE\n"); return;
        }
        /* Parse args: [timeout_s] [capture_ms] [MHz] [SAVE [name]] */
        uint32_t wait_timeout_s = 10;
        uint32_t wait_cap_ms    = 1000;
        uint32_t wait_freq      = 0;
        char     wait_save_name[64] = "";
        bool     wait_save = false;
        if (args && *args) {
            char wa[256] = "";
            strlcpy(wa, args, sizeof(wa));
            /* Strip SAVE [name] */
            char *sp = wa;
            while (*sp) {
                if (!strncasecmp(sp, "SAVE", 4) && (sp[4]==' '||sp[4]=='\0')) {
                    wait_save = true;
                    char *np = sp + 4;
                    while (*np == ' ') np++;
                    strlcpy(wait_save_name, np, sizeof(wait_save_name));
                    *sp = '\0';
                    break;
                }
                sp++;
            }
            /* Remaining tokens: up to 3 numbers */
            uint32_t v[3] = {0,0,0}; int vi = 0;
            char *tok = strtok(wa, " ");
            while (tok && vi < 3) {
                uint32_t f;
                if (parse_frequency(tok, &f)) { wait_freq = f; }
                else { uint32_t n; if (parse_u32(tok, 60000U, &n)) v[vi++] = n; }
                tok = strtok(NULL, " ");
            }
            if (v[0]) wait_timeout_s = v[0];
            if (v[1]) wait_cap_ms    = v[1];
            if (wait_cap_ms > RF_RAW_CAPTURE_MAX_MS) wait_cap_ms = RF_RAW_CAPTURE_MAX_MS;
        }
        /* Stop POCSAG sampler while we listen for OOK carrier.
         * CC1101 stays in 2-FSK RX; we read PKTSTATUS.CS (bit 6 of 0x38)
         * which asserts when RSSI exceeds the carrier-sense threshold.
         * Tuning to wait_freq lets us detect OOK on a different channel. */
        rf_raw_begin();
        if (wait_freq) cc1101_set_frequency(wait_freq);
        pager_ble_printf("RFWAIT LISTEN %lus AT %lu HZ\n",
                         (unsigned long)wait_timeout_s,
                         (unsigned long)(wait_freq ? wait_freq : radio_frequency_hz));
        bool found = false;
        TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(wait_timeout_s * 1000U);
        TickType_t last_rssi_tick = xTaskGetTickCount();
        while ((int32_t)(xTaskGetTickCount() - deadline) < 0) {
            /* PKTSTATUS bit 6 = CS (carrier sense above threshold) */
            if (cc_read_status(0x38) & 0x40U) { found = true; break; }
            if ((uint32_t)(xTaskGetTickCount() - last_rssi_tick) >= pdMS_TO_TICKS(1000)) {
                uint8_t raw = cc_read_status(0x34);
                int dbm = (raw >= 128 ? (int)raw - 256 : (int)raw) / 2 - RSSI_OFFSET_DBM;
                pager_ble_printf("RFS WAIT RSSI=%d\n", dbm);
                last_rssi_tick = xTaskGetTickCount();
            }
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (!found) {
            if (wait_freq) cc1101_set_frequency(radio_frequency_hz);
            rf_raw_end();
            pager_ble_send("RFWAIT TIMEOUT\n");
        } else {
            /* Restore POCSAG freq so pager_ook_capture/stream_start save_regs captures
         * the correct POCSAG freq to restore on return. */
        if (wait_freq) cc1101_set_frequency(radio_frequency_hz);
        pager_ble_send("RFWAIT SIGNAL\n");
#if RF_REC_ENABLE
            if (wait_save) {
                /* Long recording to SPIFFS — stays in rf_rec_active until RFREC STOP */
                if (*wait_save_name)
                    snprintf(rf_rec_fname, sizeof(rf_rec_fname), "%.55s.ook", wait_save_name);
                else
                    snprintf(rf_rec_fname, sizeof(rf_rec_fname), "wait_%lu.ook",
                             (unsigned long)(xTaskGetTickCount() / 1000U));
                char wfp[72];
                snprintf(wfp, sizeof(wfp), "/spiffs/%.63s", rf_rec_fname);
                FILE *wf = fopen(wfp, "wb");
                if (!wf) {
                    rf_raw_end();
                    pager_ble_printf("ERR OPEN FAILED %s\n", rf_rec_fname);
                } else {
                    const uint8_t wm[4] = {'O','O','K',1};
                    uint32_t whz = wait_freq ? wait_freq : radio_frequency_hz;
                    fwrite(wm, 1, 4, wf);
                    fwrite(&whz, 4, 1, wf);
                    rf_raw_count = 0;
                    /* Pass wait_freq so pager_ook.c tunes CC1101 to it */
                    esp_err_t we = pager_ook_stream_start(cc_dev, PIN_CC1101_GDO0, whz);
                    if (we != ESP_OK) {
                        fclose(wf); remove(wfp); rf_raw_end();
                        pager_ble_send("ERR STREAM START FAILED\n");
                    } else {
                        rf_rec_file = wf; rf_rec_count = 0; rf_rec_active = true;
                        pager_ble_printf("OK REC START %s\n", rf_rec_fname);
                    }
                }
            } else
#endif
            {
                /* Short RAM capture; pass explicit freq so capture runs on-channel */
                if (wait_cap_ms == 0) wait_cap_ms = RF_RAW_CAPTURE_DEFAULT_MS;
                rf_raw_count = 0;
                rf_raw_freq_hz = wait_freq ? wait_freq : radio_frequency_hz;
                esp_err_t ce = pager_ook_capture(cc_dev, PIN_CC1101_GDO0,
                                                  rf_raw_freq_hz,
                                                  wait_cap_ms,
                                                  rf_raw_widths,
                                                  RF_RAW_MAX_SAMPLES,
                                                  &rf_raw_count);
                rf_raw_end();
                if (ce != ESP_OK) {
                    pager_ble_send("ERR CAPTURE FAILED\n");
                } else {
                    pager_ble_printf("OK CAPTURED %u PULSES\n",
                                     (unsigned)rf_raw_count);
#if RF_PRINCETON_ENABLE
                    heap_checkpoint("RFWAIT capture");
                    if (rf_raw_count > 0U) rf_raw_report_decode();
                    heap_checkpoint("decode+trim");
                    if (rf_raw_count > 50U) rf_raw_autosave();
                    heap_checkpoint("autosave");
#endif
                }
            }
        }
    } else if (!strcmp(line, "RFLOOP")) {
        /* Repeatedly capture until a known protocol decodes or max tries reached.
         * RFLOOP [tries] [capture_ms] [MHz]
         * Defaults: tries=10, capture=500 ms. Reports each attempt. */
#if RF_PRINCETON_ENABLE
#if RF_LOG_ENABLE
        if (rf_log_active) { pager_ble_send("ERR LOGGER IS RUNNING\n"); return; }
#endif
        if (rf_stream_active || rf_rec_active) {
            pager_ble_send("ERR STREAM/REC ACTIVE\n"); return;
        }
        uint32_t loop_tries   = 10;
        uint32_t loop_cap_ms  = 500;
        uint32_t loop_freq    = 0;
        if (args && *args) {
            uint32_t v0, v1; uint32_t lf = 0;
            char la[128] = ""; strlcpy(la, args, sizeof(la));
            char *t0 = strtok(la, " ");
            char *t1 = t0 ? strtok(NULL, " ") : NULL;
            char *t2 = t1 ? strtok(NULL, " ") : NULL;
            if (t0) { if (parse_frequency(t0,&lf)) loop_freq=lf; else if (parse_u32(t0,100,&v0)) loop_tries=v0; }
            if (t1) { if (parse_frequency(t1,&lf)) loop_freq=lf; else if (parse_u32(t1,RF_RAW_CAPTURE_MAX_MS,&v1)) loop_cap_ms=v1; }
            if (t2 && parse_frequency(t2,&lf)) loop_freq=lf;
        }
        if (loop_cap_ms < 50) loop_cap_ms = 50;
        pager_ble_printf("RFLOOP TRIES=%lu CAP=%lu MS\n",
                         (unsigned long)loop_tries, (unsigned long)loop_cap_ms);
        bool decoded = false;
        for (uint32_t attempt = 1; attempt <= loop_tries && !decoded; attempt++) {
            rf_raw_count = 0;
            rf_raw_freq_hz = loop_freq ? loop_freq : radio_frequency_hz;
            rf_raw_begin();
            esp_err_t le = pager_ook_capture(cc_dev, PIN_CC1101_GDO0,
                                              loop_freq, loop_cap_ms,
                                              rf_raw_widths,
                                              RF_RAW_MAX_SAMPLES,
                                              &rf_raw_count);
            rf_raw_end();
            if (le != ESP_OK) { pager_ble_printf("RFLOOP ERR #%lu\n", (unsigned long)attempt); continue; }
            pager_ble_printf("RFLOOP #%lu PULSES=%u\n", (unsigned long)attempt, (unsigned)rf_raw_count);
            if (rf_raw_count > 0U) {
                pager_rfcode_match_t m;
                bool got = pager_rfcode_decode(rf_raw_widths, rf_raw_count, &m);
#if RF_MANCHESTER_ENABLE
                if (!got) {
                    pager_rfcode_match_t mm;
                    if (pager_manchester_decode(rf_raw_widths, rf_raw_count, &mm)) {
                        got = true;
                        m = mm;
                    }
                }
#endif
                if (got) {
                    pager_ble_printf("RFDEC %s CODE=%06lX T=%luus REP=%u\n",
                                     m.name, (unsigned long)m.code,
                                     (unsigned long)m.pulse_us, m.repeats);
                    rf_raw_autosave();
                    decoded = true;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        if (!decoded) pager_ble_send("RFLOOP NO DECODE\n");
#else
        pager_ble_send("ERR RFPRINCETON DISABLED\n");
#endif

#if RF_HUNT_ENABLE && RF_PRINCETON_ENABLE && RF_RAW_ENABLE
    } else if (!strcmp(line, "RFHUNT")) {
        /* Noise-filtered long-run passive collection.
         * RFHUNT START [mins] [min_hits] [cap_ms] [MHz]
         * RFHUNT STOP | STATUS | RESULTS | CLEAR */
#if RF_LOG_ENABLE
        if (rf_log_active) { pager_ble_send("ERR LOGGER IS RUNNING\n"); return; }
#endif
        if (!args || !*args || !strcasecmp(args, "STATUS")) {
            if (rf_hunt_active)
                pager_ble_printf("RFHUNT ON CODES=%lu MIN_HITS=%lu\n",
                                 (unsigned long)rf_hunt_count,
                                 (unsigned long)rf_hunt_min_hits);
            else
                pager_ble_printf("RFHUNT OFF CODES=%lu\n", (unsigned long)rf_hunt_count);
        } else if (!strcasecmp(args, "STOP")) {
            if (!rf_hunt_active) { pager_ble_send("ERR NOT RUNNING\n"); return; }
            rf_hunt_active = false;
            rf_raw_end();
            rf_hunt_print_results();
        } else if (!strcasecmp(args, "RESULTS")) {
            rf_hunt_print_results();
        } else if (!strcasecmp(args, "CLEAR")) {
            if (rf_hunt_active) { pager_ble_send("ERR RUNNING, STOP FIRST\n"); return; }
            memset(rf_hunt_table, 0, sizeof(rf_hunt_table));
            rf_hunt_count = 0;
            pager_ble_send("OK HUNT CLEARED\n");
        } else {
            /* START [mins] [min_hits] [cap_ms] [MHz] */
            if (rf_stream_active || rf_rec_active || rf_hunt_active) {
                pager_ble_send("ERR STREAM/REC/HUNT ACTIVE\n"); return;
            }
            char ha[128] = ""; strlcpy(ha, args, sizeof(ha));
            if (!strncasecmp(ha, "START", 5)) memmove(ha, ha+5, strlen(ha+5)+1);
            uint32_t hv[3] = {0,0,0}; int hvi = 0; uint32_t hfreq = 0;
            char *tok = strtok(ha, " ");
            while (tok && hvi < 3) {
                uint32_t f;
                if (parse_frequency(tok, &f)) hfreq = f;
                else { uint32_t n; if (parse_u32(tok, 1440, &n)) hv[hvi++] = n; }
                tok = strtok(NULL, " ");
            }
            uint32_t mins     = hv[0] ? hv[0] : 0;      /* 0 = run until STOP */
            uint32_t minhits  = hv[1] ? hv[1] : 2;
            uint32_t capms    = hv[2] ? hv[2] : RFHUNT_DEFAULT_CAP_MS;
            if (capms < 50) capms = 50;
            if (hfreq) cc1101_set_frequency(hfreq);
            memset(rf_hunt_table, 0, sizeof(rf_hunt_table));
            rf_hunt_count = 0;
            rf_hunt_min_hits = minhits;
            rf_hunt_cap_ms   = capms;
            rf_hunt_end_tick = mins ? xTaskGetTickCount() + pdMS_TO_TICKS(mins * 60000UL) : 0;
            rf_raw_begin();
            rf_hunt_active = true;
            pager_ble_printf("RFHUNT START MINS=%lu MIN_HITS=%lu CAP=%lu MS\n",
                             (unsigned long)mins, (unsigned long)minhits,
                             (unsigned long)capms);
        }
#endif /* RF_HUNT_ENABLE */

#if SCRIPT_ENABLE
    } else if (!strcmp(line, "SCRIPT")) {
        /* SCRIPT LIST | RUN <name> | STOP | STATUS */
        if (!args || !*args || !strcasecmp(args, "STATUS")) {
            if (sct.active)
                pager_ble_send("SCRIPT RUNNING\n");
            else
                pager_ble_send("SCRIPT IDLE\n");
        } else if (!strcasecmp(args, "STOP")) {
            if (!sct.active) { pager_ble_send("ERR NO SCRIPT\n"); return; }
            sct_stop();
            pager_ble_send("SCRIPT STOPPED\n");
        } else if (!strcasecmp(args, "LIST")) {
            DIR *d = opendir("/spiffs");
            if (!d) { pager_ble_send("ERR SPIFFS\n"); return; }
            struct dirent *de;
            while ((de = readdir(d))) {
                size_t nl = strlen(de->d_name);
                if (nl > 4 && !strcmp(de->d_name + nl - 4, ".scr"))
                    pager_ble_printf("%s\n", de->d_name);
            }
            closedir(d);
        } else {
            /* RUN <name> */
            if (sct.active) { pager_ble_send("ERR SCRIPT ALREADY RUNNING\n"); return; }
            char *name = args;
            if (!strncasecmp(name, "RUN ", 4)) name += 4;
            while (*name == ' ') name++;
            char spath[72];
            if (strstr(name, ".scr"))
                snprintf(spath, sizeof(spath), "/spiffs/%.63s", name);
            else
                snprintf(spath, sizeof(spath), "/spiffs/%.59s.scr", name);
            FILE *sf = fopen(spath, "r");
            if (!sf) { pager_ble_printf("ERR NOT FOUND %s\n", name); return; }
            memset(&sct, 0, sizeof(sct));
            sct.f      = sf;
            sct.active = true;
            sct.resume_at = xTaskGetTickCount();
            pager_ble_printf("SCRIPT START %s\n", name);
        }
#endif /* SCRIPT_ENABLE */

#if RF_PRINCETON_ENABLE
    } else if (!strcmp(line, "RFDECODE")) {
#if RF_LOG_ENABLE
        if (rf_log_active) {
            pager_ble_send("ERR LOGGER IS RUNNING, RFLOG OFF FIRST\n");
            return;
        }
#endif
        if (!rf_raw_count) {
            pager_ble_send("ERR NO CAPTURE YET\n");
        } else if (!rf_raw_report_decode()) {
            pager_ble_send("ERR NO MATCH\n");
        }
    } else if (!strcmp(line, "RFCODESEND")) {
#if RF_LOG_ENABLE
        if (rf_log_active) {
            pager_ble_send("ERR LOGGER IS RUNNING, RFLOG OFF FIRST\n");
            return;
        }
#endif
        char *proto = args ? strchr(args, ' ') : NULL;
        if (proto)
            *proto++ = '\0';
        char *rest = proto ? strchr(proto, ' ') : NULL;
        if (rest)
            *rest++ = '\0';
        uint32_t code;
        if (!args || !*args || !proto || !*proto || !parse_hex_u32(proto, 0xFFFFFFU, &code)) {
            pager_ble_printf("ERR USAGE: RFCODESEND <protocol> <hex> [T us] [repeats] [MHz]\n"
                             "PROTOCOLS: %s\n", pager_rfcode_protocol_names());
            return;
        }
        const char *protocol_name = args;
        uint32_t pulse_us = RF_PRINCETON_DEFAULT_PULSE_US;
        uint32_t repeats = RF_PRINCETON_DEFAULT_REPEATS;
        uint32_t freq_hz = 0;
        uint32_t secs = 0;
        char *tok = rest;
        for (int field = 0; tok && *tok; field++) {
            char *next = strchr(tok, ' ');
            if (next)
                *next++ = '\0';
            bool ok = (field == 0) ? parse_u32(tok, 0xFFFFU, &pulse_us) :
                      (field == 1) ? parse_u32(tok, RF_PRINCETON_MAX_REPEATS, &repeats) :
                      (field == 2) ? (!strcmp(tok, "0") ? (freq_hz = 0, true)  /* 0 = current freq */
                                   : parse_frequency(tok, &freq_hz)) :
                      (field == 3) ? parse_u32(tok, 60U, &secs) : false;
            if (!ok || field > 3) {
                pager_ble_send("ERR USAGE: RFCODESEND <protocol> <hex> [T us] [repeats] [MHz] [secs]\n");
                return;
            }
            tok = next;
        }
        if (!pulse_us)
            pulse_us = RF_PRINCETON_DEFAULT_PULSE_US;
        if (!repeats)
            repeats = RF_PRINCETON_DEFAULT_REPEATS;
        uint16_t *code_widths = rf_tx_scratch; /* 70/repeat ≥ 2+33*2 for any protocol */
        size_t count = pager_rfcode_encode(protocol_name, code, pulse_us, repeats,
                                           code_widths,
                                           RF_TX_SCRATCH_LEN);
        if (!count) {
            pager_ble_printf("ERR UNKNOWN PROTOCOL OR ENCODE FAILED. PROTOCOLS: %s\n",
                             pager_rfcode_protocol_names());
            return;
        }
        pager_ble_send(secs ? "SENDING (REPEAT)\n" : "SENDING\n");
        rf_raw_begin();
        esp_err_t err = ESP_OK;
        unsigned code_times = 0;
        TickType_t code_deadline = secs
            ? xTaskGetTickCount() + pdMS_TO_TICKS((uint32_t)secs * 1000U) : 0;
        do {
            err = pager_ook_transmit(cc_dev, PIN_CC1101_GDO0, freq_hz,
                                     code_widths, count);
            code_times++;
        } while (secs && err == ESP_OK &&
                 (int32_t)(xTaskGetTickCount() - code_deadline) < 0);
        rf_raw_end();
        if (err == ESP_OK)
            pager_ble_printf("OK SENT %u TIME%s\n", code_times,
                             code_times != 1U ? "S" : "");
        else
            pager_ble_send("ERR SEND FAILED\n");
#endif /* RF_PRINCETON_ENABLE */
#if RF_LOG_ENABLE && BLE_ALLOW_RF_LOG
    } else if (!strcmp(line, "RFLOG")) {
        if (args && !strcasecmp(args, "ON")) {
            rf_log_set_active(true);
            pager_ble_send("OK LOGGER ON\n");
        } else if (args && !strcasecmp(args, "OFF")) {
            rf_log_set_active(false);
            pager_ble_send("OK LOGGER OFF\n");
        } else {
            pager_ble_printf("LOGGER %s, %u STORED\n", rf_log_active ? "ON" : "OFF",
                             rf_log_count);
        }
    } else if (!strcmp(line, "RFLOGREAD")) {
        uint32_t n = RF_LOG_COUNT;
        if (args && *args && !parse_u32(args, RF_LOG_COUNT, &n)) {
            pager_ble_send("ERR USAGE: RFLOGREAD [n]\n");
            return;
        }
        if (n > rf_log_count)
            n = rf_log_count;
        if (!n)
            pager_ble_send("EMPTY\n");
        for (uint32_t age = 0; age < n; age++) {
            rf_log_entry_t *e = rf_log_at_age(age);
            if (!e) continue;
            char gps[64] = "";
            if (e->lat != 0.0f || e->lon != 0.0f)
                snprintf(gps, sizeof(gps), " GPS=%.6f,%.6f", e->lat, e->lon);
            char ts[24] = "";
            if (e->time_s)
                snprintf(ts, sizeof(ts), " TIME=%lu", (unsigned long)e->time_s);
            pager_ble_printf("LOG#%lu %s %06lX T=%lu %lu.%03luMHZ COUNT=%lu%s%s\n",
                             (unsigned long)e->seq, e->protocol,
                             (unsigned long)e->code, (unsigned long)e->pulse_us,
                             (unsigned long)(e->freq_hz / 1000000UL),
                             (unsigned long)((e->freq_hz / 1000UL) % 1000UL),
                             (unsigned long)e->count, gps, ts);
        }
    } else if (!strcmp(line, "RFLOGDUMP")) {
        /* Stream the full unlimited SPIFFS CSV log to phone. */
        FILE *df = fopen(RF_LOG_CSV_PATH, "r");
        if (!df) { pager_ble_send("EMPTY\n"); return; }
        char lbuf[128];
        while (fgets(lbuf, sizeof(lbuf), df))
            pager_ble_send(lbuf);
        fclose(df);
        pager_ble_send("OK DUMP DONE\n");
    } else if (!strcmp(line, "RFLOGCLEAR")) {
        rf_log_count = 0;
        rf_log_head = 0;
        rf_log_save();
        remove(RF_LOG_CSV_PATH);
        pager_ble_send("OK LOG CLEARED\n");
#if RF_PRINCETON_ENABLE
    } else if (!strcmp(line, "RFLOGPLAY")) {
        if (rf_log_active) {
            pager_ble_send("ERR LOGGER RUNNING, RFLOG OFF FIRST\n");
            return;
        }
        if (!rf_log_count) {
            pager_ble_send("ERR LOG EMPTY\n");
            return;
        }
        char *secs_str = args ? strchr(args, ' ') : NULL;
        if (secs_str)
            *secs_str++ = '\0';
        uint32_t log_n = 0, log_secs = 0;
        if (args && *args && !parse_u32(args, (uint32_t)(rf_log_count - 1U), &log_n)) {
            pager_ble_send("ERR USAGE: RFLOGPLAY [n] [secs]\n");
            return;
        }
        if (secs_str && *secs_str) {
            while (*secs_str == ' ') secs_str++;
            if (*secs_str && !parse_u32(secs_str, 60U, &log_secs)) {
                pager_ble_send("ERR USAGE: RFLOGPLAY [n] [secs]\n");
                return;
            }
        }
        rf_log_entry_t *lpe = rf_log_at_age((unsigned)log_n);
        if (!lpe) { pager_ble_send("ERR NO SUCH ENTRY\n"); return; }
        uint16_t *logplay_widths = rf_tx_scratch;
        size_t lp_count = pager_rfcode_encode(lpe->protocol, lpe->code, lpe->pulse_us,
                                              RF_PRINCETON_DEFAULT_REPEATS,
                                              logplay_widths,
                                              RF_TX_SCRATCH_LEN);
        if (!lp_count) { pager_ble_send("ERR ENCODE FAILED\n"); return; }
        pager_ble_printf("PLAYING %s %06lX\n", lpe->protocol, (unsigned long)lpe->code);
        rf_raw_begin();
        esp_err_t lp_err = ESP_OK;
        unsigned lp_times = 0;
        TickType_t lp_deadline = log_secs
            ? xTaskGetTickCount() + pdMS_TO_TICKS((uint32_t)log_secs * 1000U) : 0;
        do {
            lp_err = pager_ook_transmit(cc_dev, PIN_CC1101_GDO0, lpe->freq_hz,
                                        logplay_widths, lp_count);
            lp_times++;
        } while (log_secs && lp_err == ESP_OK &&
                 (int32_t)(xTaskGetTickCount() - lp_deadline) < 0);
        rf_raw_end();
        if (lp_err == ESP_OK)
            pager_ble_printf("OK PLAYED %u TIME%s\n", lp_times,
                             lp_times != 1U ? "S" : "");
        else
            pager_ble_send("ERR PLAY FAILED\n");
#endif /* RF_PRINCETON_ENABLE */
#endif /* RF_LOG_ENABLE && BLE_ALLOW_RF_LOG */

    /* ---- SPIFFS-backed .sub file management (always inside RF_RAW guard) ---- */

    } else if (!strcmp(line, "RFLS")) {
        /* List all files stored in SPIFFS with sizes. */
        DIR *d = opendir("/spiffs");
        if (!d) { pager_ble_send("ERR NO FS\n"); return; }
        struct dirent *de;
        unsigned count = 0;
        while ((de = readdir(d)) != NULL) {
            char fpath[272]; /* "/spiffs/" (8) + NAME_MAX (255) + NUL */
            struct stat st;
            snprintf(fpath, sizeof(fpath), "/spiffs/%s", de->d_name);
            if (stat(fpath, &st) == 0)
                pager_ble_printf("%s %ld\n", de->d_name, (long)st.st_size);
            else
                pager_ble_printf("%s\n", de->d_name);
            count++;
        }
        closedir(d);
        pager_ble_printf("OK %u FILES\n", count);

    } else if (!strcmp(line, "RFSAVE")) {
        /* Save current rf_raw_widths to SPIFFS as a Flipper .sub file.
         * RFSAVE [name]  — name without extension; auto-generated if omitted. */
        if (!rf_raw_count) { pager_ble_send("ERR NO CAPTURE\n"); return; }
        char fname[72];
        if (args && *args)
            snprintf(fname, sizeof(fname), "/spiffs/%.55s.sub", args);
        else
            snprintf(fname, sizeof(fname), "/spiffs/cap_%lu.sub",
                     (unsigned long)(xTaskGetTickCount() / 1000U));
        FILE *f = fopen(fname, "w");
        if (!f) { pager_ble_printf("ERR OPEN FAILED %s\n", fname); return; }
        write_raw_sub(f);
        fclose(f);
        pager_ble_printf("OK SAVED %s (%u pulses)\n",
                         fname + 8U /* skip "/spiffs/" */, (unsigned)rf_raw_count);

    } else if (!strcmp(line, "RFSAVEB")) {
        /* Save current rf_raw_widths as compact binary .ook (3× smaller than .sub). */
        if (!rf_raw_count) { pager_ble_send("ERR NO CAPTURE\n"); return; }
        char fname[72];
        if (args && *args)
            snprintf(fname, sizeof(fname), "/spiffs/%.55s.ook", args);
        else
            snprintf(fname, sizeof(fname), "/spiffs/cap_%lu.ook",
                     (unsigned long)(xTaskGetTickCount() / 1000U));
        if (ook_bin_save(fname, rf_raw_widths, rf_raw_count, rf_raw_freq_hz))
            pager_ble_printf("OK SAVED %s (%u pulses)\n",
                             fname + 8U, (unsigned)rf_raw_count);
        else
            pager_ble_printf("ERR OPEN FAILED %s\n", fname + 8U);

    } else if (!strcmp(line, "RFLOAD")) {
        /* Load a file from SPIFFS into rf_raw_widths for RFPLAY.
         * Auto-detects binary .ook (magic "OOK\x01") or Flipper .sub text. */
        if (!args || !*args) { pager_ble_send("ERR USAGE: RFLOAD <name>\n"); return; }
        char fname[64];
        snprintf(fname, sizeof(fname), "/spiffs/%.55s", args);
        /* Try binary .ook first */
        {
            size_t bin_n = 0;
            uint32_t bin_freq = 0;
            if (ook_bin_load(fname, rf_raw_widths, RF_RAW_MAX_SAMPLES, &bin_n, &bin_freq)) {
                rf_raw_count = bin_n;
                rf_raw_freq_hz = bin_freq;
                pager_ble_printf("OK LOADED %s (%u pulses, %lu Hz)\n",
                                 args, (unsigned)rf_raw_count, (unsigned long)rf_raw_freq_hz);
                goto rfload_done;
            }
        }
        /* Fallback: Flipper .sub text */
        {
            FILE *f = fopen(fname, "r");
            if (!f) { pager_ble_printf("ERR NOT FOUND: %s\n", args); return; }
            char fline[256];
            size_t loaded = 0;
            uint32_t sub_freq = radio_frequency_hz;
            while (fgets(fline, sizeof(fline), f)) {
                if (!strncmp(fline, "Frequency:", 10))
                    sub_freq = (uint32_t)strtoul(fline + 10, NULL, 10);
                if (!strncmp(fline, "RAW_Data:", 9)) {
                    char *p = fline + 9;
                    while (*p && loaded < RF_RAW_MAX_SAMPLES) {
                        while (*p == ' ' || *p == '\t') p++;
                        if (!*p || *p == '\r' || *p == '\n') break;
                        long v = strtol(p, &p, 10);
                        if (v != 0 && loaded < RF_RAW_MAX_SAMPLES)
                            rf_raw_widths[loaded++] = (uint16_t)
                                (v < 0 ? (-v > 0xFFFFU ? 0xFFFFU : (uint16_t)-v)
                                       : (v  > 0xFFFFU ? 0xFFFFU : (uint16_t)v));
                    }
                }
            }
            fclose(f);
            rf_raw_count = loaded;
            rf_raw_freq_hz = sub_freq;
            pager_ble_printf("OK LOADED %s (%u pulses, %lu Hz)\n",
                             args, (unsigned)rf_raw_count, (unsigned long)rf_raw_freq_hz);
        }
        rfload_done:;

    } else if (!strcmp(line, "RFRM")) {
        /* Delete a .sub file from SPIFFS. */
        if (!args || !*args) { pager_ble_send("ERR USAGE: RFRM <name>\n"); return; }
        char fname[64];
        snprintf(fname, sizeof(fname), "/spiffs/%.55s", args);
        if (remove(fname) == 0)
            pager_ble_printf("OK DELETED %s\n", args);
        else
            pager_ble_printf("ERR NOT FOUND: %s\n", args);

    } else if (!strcmp(line, "RFGET")) {
        /* Stream a .sub file from SPIFFS to the phone over BLE. */
        if (!args || !*args) { pager_ble_send("ERR USAGE: RFGET <name>\n"); return; }
        char fname[64];
        snprintf(fname, sizeof(fname), "/spiffs/%.55s", args);
        FILE *f = fopen(fname, "r");
        if (!f) { pager_ble_printf("ERR NOT FOUND: %s\n", args); return; }
        pager_ble_printf("SUBFILE START %s\n", args);
        char fline[256];
        unsigned get_line_n = 0;
        while (fgets(fline, sizeof(fline), f)) {
            pager_ble_send(fline);
            if (++get_line_n % 8U == 0U)
                vTaskDelay(1); /* yield every 8 lines to keep BLE stack healthy */
        }
        fclose(f);
        pager_ble_send("SUBFILE END\n");

    } else if (!strcmp(line, "RFPUT")) {
        /* Upload/create/edit a text file (script or otherwise) in SPIFFS.
         * RFPUT <name>  -- device replies "PUT START <name>", then every
         * following line is appended verbatim until a line that reads
         * exactly "PUT END" closes and saves the file. Overwrites any
         * existing file of the same name (so this also edits one: GET,
         * change, PUT back). */
        if (rfput_active()) { pager_ble_send("ERR PUT ALREADY IN PROGRESS\n"); return; }
        if (!args || !*args) { pager_ble_send("ERR USAGE: RFPUT <name>\n"); return; }
        char fname[64];
        snprintf(fname, sizeof(fname), "/spiffs/%.55s", args);
        FILE *f = fopen(fname, "w");
        if (!f) { pager_ble_printf("ERR OPEN FAILED %s\n", args); return; }
        rfput_fp = f;
        rfput_lines = 0;
        strlcpy(rfput_name, args, sizeof(rfput_name));
        pager_ble_printf("PUT START %s\n", args);

    } else if (!strcmp(line, "RFSCAN")) {
        /* Sweep a frequency range measuring RSSI at each step.
         * RFSCAN [start_MHz] [stop_MHz] [step_kHz]
         * Default: 433.0 – 434.0 MHz in 50 kHz steps. */
        uint32_t scan_start = 433000000U, scan_stop = 434000000U, scan_step = 50000U;
        if (args && *args) {
            char a1[32] = {0}, a2[32] = {0}, a3[32] = {0};
            sscanf(args, "%31s %31s %31s", a1, a2, a3);
            if (*a1) parse_frequency(a1, &scan_start);
            if (*a2) parse_frequency(a2, &scan_stop);
            if (*a3) {
                uint32_t step_khz;
                if (parse_u32(a3, 10000U, &step_khz))
                    scan_step = step_khz * 1000U;
            }
        }
        if (scan_start >= scan_stop || scan_step == 0U) {
            pager_ble_send("ERR BAD RANGE\n");
            return;
        }
        pager_ble_printf("SCAN %lu-%lu step %lu Hz\n",
                         (unsigned long)scan_start, (unsigned long)scan_stop,
                         (unsigned long)scan_step);
        cc_strobe(0x36); /* SIDLE before frequency changes */
        for (uint32_t f = scan_start; f <= scan_stop; f += scan_step) {
            cc_strobe(0x36); /* SIDLE */
            cc1101_set_frequency(f);
            cc_strobe(0x34); /* SRX */
            vTaskDelay(pdMS_TO_TICKS(5)); /* AGC settle ~2 ms */
            uint8_t raw = cc_read_status(0x34); /* RSSI */
            int rssi_dbm = (raw >= 128 ? (int)raw - 256 : (int)raw) / 2 - RSSI_OFFSET_DBM;
            pager_ble_printf("%.3f %d\n", (double)f / 1e6, rssi_dbm);
            vTaskDelay(pdMS_TO_TICKS(2)); /* yield to BLE stack */
        }
        /* Restore original frequency and RX mode. */
        cc_strobe(0x36);
        cc1101_set_frequency(radio_frequency_hz);
        cc_strobe(0x34);
        pager_ble_send("SCAN DONE\n");

#endif /* RF_RAW_ENABLE && BLE_ALLOW_RF_RAW */
    } else if (!strcmp(line, "RFPRESET")) {
        /* Apply a CC1101 register preset.  RFPRESET alone lists available presets. */
        if (!args || !*args) {
            char plist[128] = "";
            for (unsigned pi = 0; pi < cc1101_preset_count(); pi++) {
                if (pi) strlcat(plist, ",", sizeof(plist));
                strlcat(plist, cc1101_preset_name(pi), sizeof(plist));
            }
            pager_ble_printf("PRESETS: %s\n", plist);
        } else {
            bool found_p = false;
            for (unsigned pi = 0; pi < cc1101_preset_count(); pi++) {
                if (!strcasecmp(args, cc1101_preset_name(pi))) {
                    cc1101_apply_preset(pi);
                    rf_preset_index = pi;     /* keep the OLED MODE row in sync */
                    reset_receiver_after_wake();
                    pager_ble_printf("OK PRESET %s\n", cc1101_preset_name(pi));
                    found_p = true;
                    break;
                }
            }
            if (!found_p)
                pager_ble_send("ERR UNKNOWN PRESET\n");
        }
    } else if (!strcmp(line, "RFFAN")) {
#if FA_BINS > 0
        /* Frequency Analyzer: RFFAN START [center_MHz] [step_kHz] [BLE]
         *                      RFFAN STOP */
        if (args && !strcasecmp(args, "STOP")) {
            if (rf_fa_active) {
                rf_fa_active = false;
                rf_fa_ble = false;
                cc_strobe(0x36);
                cc1101_set_frequency(rf_fa_saved_freq);
                cc_strobe(0x34);
                reset_receiver_after_wake();
                pager_ble_send("RFFAN OFF\n");
            } else {
                pager_ble_send("RFFAN OFF\n");
            }
        } else if (!args || !strcasecmp(args, "STATUS")) {
            pager_ble_printf("RFFAN %s CENTER %lu STEP %lu\n",
                             rf_fa_active ? "ON" : "OFF",
                             (unsigned long)fa_center_hz,
                             (unsigned long)fa_step_hz);
        } else {
            /* START [center_MHz] [step_kHz] [BLE] */
            char *p1 = args;
            if (!strncasecmp(p1, "START", 5))
                p1 += 5;
            while (*p1 == ' ') p1++;
            uint32_t center = radio_frequency_hz;
            uint32_t step   = FA_STEP_HZ;
            bool ble_stream = false;
            char a1[32]={0}, a2[32]={0}, a3[32]={0};
            sscanf(p1, "%31s %31s %31s", a1, a2, a3);
            if (*a1 && strcasecmp(a1, "BLE")) parse_frequency(a1, &center);
            if (*a2 && strcasecmp(a2, "BLE")) {
                uint32_t skh;
                if (parse_u32(a2, 10000U, &skh)) step = skh * 1000U;
            }
            if (!strcasecmp(a1,"BLE") || !strcasecmp(a2,"BLE") ||
                !strcasecmp(a3,"BLE"))
                ble_stream = true;
            if (!step) step = FA_STEP_HZ;
            if (rf_fa_active) {
                rf_fa_active = false;
                cc_strobe(0x36);
                cc1101_set_frequency(rf_fa_saved_freq);
                cc_strobe(0x34);
                reset_receiver_after_wake();
            }
            rf_fa_saved_freq = radio_frequency_hz;
            fa_center_hz     = center;
            fa_step_hz       = step;
            rf_fa_ble        = ble_stream;
            memset(fa_rssi, (int8_t)FA_RSSI_MIN, sizeof(fa_rssi));
            rf_fa_active = true;
            ui_screen = UI_FA;
            ui_note_activity();
            pager_ble_printf("RFFAN ON CENTER %lu STEP %lu\n",
                             (unsigned long)center, (unsigned long)step);
        }
#else
        pager_ble_send("ERR FA NOT BUILT\n");
#endif
#if RF_PKT_ENABLE && BLE_ALLOW_RF_PKT
    } else if (!strcmp(line, "RFPEEK")) {
        uint32_t addr;
        if (radio_tool_busy()) { pager_ble_printf("ERR BUSY: %s\n", radio_busy_reason()); return; }
        if (!args || !parse_u32(args, 0x3FU, &addr)) {
            pager_ble_send("ERR USAGE: RFPEEK <reg 0-63>\n");
            return;
        }
        pager_ble_printf("PEEK %02lX=%02X\n", (unsigned long)addr,
                         pager_radio_peek((uint8_t)addr));
    } else if (!strcmp(line, "RFPOKE")) {
        if (radio_tool_busy()) { pager_ble_printf("ERR BUSY: %s\n", radio_busy_reason()); return; }
        char *val_s = args ? strchr(args, ' ') : NULL;
        uint32_t addr, val;
        if (val_s) *val_s++ = '\0';
        if (!args || !val_s || !parse_u32(args, 0x3FU, &addr) || !parse_u32(val_s, 0xFFU, &val)) {
            pager_ble_send("ERR USAGE: RFPOKE <reg 0-63> <value 0-255>\n");
            return;
        }
        pager_radio_poke((uint8_t)addr, (uint8_t)val);
        pager_ble_send("OK\n");
    } else if (!strcmp(line, "RFSTROBE")) {
        uint32_t cmdb;
        if (radio_tool_busy()) { pager_ble_printf("ERR BUSY: %s\n", radio_busy_reason()); return; }
        if (!args || !parse_u32(args, 0xFFU, &cmdb)) {
            pager_ble_send("ERR USAGE: RFSTROBE <strobe byte, hex or dec>\n");
            return;
        }
        pager_radio_strobe((uint8_t)cmdb);
        pager_ble_printf("OK MARCSTATE=%02X\n", cc_read_status(CC1101_REG_MARCSTATE) & 0x1FU);
    } else if (!strcmp(line, "RFPKTCFG")) {
        /* RFPKTCFG <2fsk|gfsk|ask|4fsk|msk> <drate> <chanbw> <sync_hex> <len> [MHz] */
        if (radio_tool_busy()) { pager_ble_printf("ERR BUSY: %s\n", radio_busy_reason()); return; }
        char *toks[6] = {0};
        char *tok = args;
        unsigned nt = 0;
        while (tok && *tok && nt < 6U) {
            toks[nt++] = tok;
            char *next = strchr(tok, ' ');
            if (next) *next++ = '\0';
            tok = next;
        }
        uint32_t drate, chanbw, sync, plen, freq_hz = 0;
        cc1101_modulation_t mod = CC1101_MOD_2FSK;
        bool ok = nt >= 5U;
        if (ok) {
            if (!strcasecmp(toks[0], "2FSK")) mod = CC1101_MOD_2FSK;
            else if (!strcasecmp(toks[0], "GFSK")) mod = CC1101_MOD_GFSK;
            else if (!strcasecmp(toks[0], "ASK") || !strcasecmp(toks[0], "OOK")) mod = CC1101_MOD_ASK_OOK;
            else if (!strcasecmp(toks[0], "4FSK")) mod = CC1101_MOD_4FSK;
            else if (!strcasecmp(toks[0], "MSK")) mod = CC1101_MOD_MSK;
            else ok = false;
        }
        ok = ok && parse_u32(toks[1], 500000U, &drate) &&
             parse_u32(toks[2], 800000U, &chanbw) &&
             parse_hex_u32(toks[3], 0xFFFFU, &sync) &&
             parse_u32(toks[4], 61U, &plen);
        if (ok && nt >= 6U)
            ok = parse_frequency(toks[5], &freq_hz);
        if (!ok) {
            pager_ble_send("ERR USAGE: RFPKTCFG <2FSK|GFSK|ASK|4FSK|MSK> <drate> <chanbw> <sync hex> <maxlen> [MHz]\n");
            return;
        }
        pager_radio_packet_cfg_t cfg = {
            .modulation = mod, .freq_hz = freq_hz, .drate_hz = drate,
            .chanbw_hz = chanbw, .deviation_hz = 47000U, .sync_word = (uint16_t)sync,
            .use_sync = true, .use_crc = true, .fixed_length = false,
            .packet_len = (uint8_t)plen,
        };
        pager_radio_packet_configure(&cfg);
        pager_ble_send("OK PKTCFG\n");
    } else if (!strcmp(line, "RFPKTTX")) {
        /* RFPKTTX <hex bytes, no spaces> */
        if (radio_tool_busy()) { pager_ble_printf("ERR BUSY: %s\n", radio_busy_reason()); return; }
        if (!args || !*args || (strlen(args) & 1U) || strlen(args) > 122U) {
            pager_ble_send("ERR USAGE: RFPKTTX <even-length hex, <=122 chars>\n");
            return;
        }
        uint8_t data[61];
        size_t n = 0;
        for (char *h = args; *h; h += 2, n++) {
            uint32_t byte;
            char two[3] = { h[0], h[1], 0 };
            if (!parse_hex_u32(two, 0xFFU, &byte)) {
                pager_ble_send("ERR BAD HEX\n");
                return;
            }
            data[n] = (uint8_t)byte;
        }
        bool ok = pager_radio_packet_tx(data, (uint8_t)n, 2000U);
        pager_ble_send(ok ? "OK SENT\n" : "ERR SEND FAILED\n");
    } else if (!strcmp(line, "RFPKTRX")) {
        uint32_t timeout_ms = 1000U;
        if (radio_tool_busy()) { pager_ble_printf("ERR BUSY: %s\n", radio_busy_reason()); return; }
        if (args && *args && !parse_u32(args, 60000U, &timeout_ms)) {
            pager_ble_send("ERR USAGE: RFPKTRX [timeout_ms]\n");
            return;
        }
        uint8_t buf[64], len = 0, lqi = 0;
        int rssi = 0;
        if (pager_radio_packet_rx(buf, sizeof(buf), &len, &rssi, &lqi, timeout_ms)) {
            char hex[64 * 2 + 1];
            for (unsigned i = 0; i < len; i++)
                snprintf(hex + i * 2U, 3, "%02X", buf[i]);
            pager_ble_printf("RX %s RSSI=%d LQI=%u CRC=%s\n", hex, rssi,
                             (unsigned)(lqi & 0x7FU), (lqi & 0x80U) ? "OK" : "BAD");
        } else {
            pager_ble_send("ERR NO PACKET\n");
        }
#endif /* RF_PKT_ENABLE && BLE_ALLOW_RF_PKT */
#if RF_BRUTE_ENABLE && BLE_ALLOW_RF_BRUTE && RF_PRINCETON_ENABLE
    } else if (!strcmp(line, "RFBRUTE")) {
        /* RFBRUTE START <protocol> <bits> [start] [end] [T us] [delay_ms] [MHz]
         * RFBRUTE STOP | STATUS */
        char *sub = args ? strchr(args, ' ') : NULL;
        if (sub) *sub++ = '\0';
        if (args && !strcasecmp(args, "STOP")) {
            pager_brute_stop();
            pager_ble_send("OK STOPPED\n");
        } else if (args && !strcasecmp(args, "STATUS")) {
            if (!pager_brute_active()) {
                pager_ble_send("BRUTE IDLE\n");
            } else {
                uint32_t total;
                uint32_t done = pager_brute_progress(&total);
                pager_ble_printf("BRUTE RUNNING %s %lu/%lu LAST=%06lX\n",
                                 pager_brute_protocol(), (unsigned long)done,
                                 (unsigned long)total, (unsigned long)pager_brute_last_code());
            }
        } else if (args && !strcasecmp(args, "START") && sub) {
            if (radio_tool_busy()) { pager_ble_printf("ERR BUSY: %s\n", radio_busy_reason()); return; }
            char *toks[7] = {0};
            char *tok = sub;
            unsigned nt = 0;
            while (tok && *tok && nt < 7U) {
                toks[nt++] = tok;
                char *next = strchr(tok, ' ');
                if (next) *next++ = '\0';
                tok = next;
            }
            uint32_t bits, start_c = 0, end_c, pulse_us = RF_PRINCETON_DEFAULT_PULSE_US;
            uint32_t delay_ms = RF_BRUTE_DEFAULT_DELAY_MS, freq_hz = 0;
            int pb = nt >= 2U ? pager_rfcode_protocol_bits(toks[0]) : -1;
            bool ok = nt >= 2U && pb > 0 && parse_u32(toks[1], RF_BRUTE_MAX_BITS, &bits) && bits > 0U;
            end_c = ok ? ((bits >= 32U) ? 0xFFFFFFFFU : ((1UL << bits) - 1UL)) : 0;
            if (ok && nt >= 3U) ok = parse_u32(toks[2], end_c, &start_c);
            if (ok && nt >= 4U) ok = parse_u32(toks[3], end_c, &end_c);
            if (ok && nt >= 5U) ok = parse_u32(toks[4], 0xFFFFU, &pulse_us);
            if (ok && nt >= 6U) ok = parse_u32(toks[5], 60000U, &delay_ms);
            if (ok && nt >= 7U) ok = parse_frequency(toks[6], &freq_hz);
            if (!ok) {
                pager_ble_printf("ERR USAGE: RFBRUTE START <protocol> <bits> [start] [end] [T us] [delay_ms] [MHz]\n"
                                 "PROTOCOLS: %s\n", pager_rfcode_protocol_names());
                return;
            }
            if (!pager_brute_start(toks[0], (unsigned)bits, start_c, end_c, pulse_us,
                                   RF_PRINCETON_DEFAULT_REPEATS, freq_hz, delay_ms,
                                   rf_brute_send)) {
                pager_ble_send("ERR COULD NOT START (already running or bad range?)\n");
                return;
            }
            pager_ble_printf("OK BRUTE STARTED %s %lu codes\n", toks[0],
                             (unsigned long)(end_c - start_c + 1U));
        } else if (args && !strcasecmp(args, "DEBRUIJN") && sub) {
            /* RFBRUTE DEBRUIJN <protocol> <bits> [T us] [MHz]
             * One continuous transmission covering the whole <bits>
             * keyspace -- see pager_rfcode.h. Not paced like START: it
             * is a single bounded send, done by the time this returns. */
            if (radio_tool_busy()) { pager_ble_printf("ERR BUSY: %s\n", radio_busy_reason()); return; }
            char *toks[4] = {0};
            char *tok = sub;
            unsigned nt = 0;
            while (tok && *tok && nt < 4U) {
                toks[nt++] = tok;
                char *next = strchr(tok, ' ');
                if (next) *next++ = '\0';
                tok = next;
            }
            uint32_t bits, pulse_us = RF_PRINCETON_DEFAULT_PULSE_US, freq_hz = 0;
            int pb = nt >= 2U ? pager_rfcode_protocol_bits(toks[0]) : -1;
            bool ok = nt >= 2U && pb > 0 &&
                      parse_u32(toks[1], RF_BRUTE_DEBRUIJN_MAX_BITS, &bits) && bits > 0U;
            if (ok && nt >= 3U) ok = parse_u32(toks[2], 0xFFFFU, &pulse_us);
            if (ok && nt >= 4U) ok = parse_frequency(toks[3], &freq_hz);
            if (!ok) {
                pager_ble_printf("ERR USAGE: RFBRUTE DEBRUIJN <protocol> <bits 1-%u> [T us] [MHz]\n"
                                 "PROTOCOLS: %s\n", (unsigned)RF_BRUTE_DEBRUIJN_MAX_BITS,
                                 pager_rfcode_protocol_names());
                return;
            }
            size_t seq_cap = ((size_t)1U << bits) + bits;
            uint8_t *seq = malloc(seq_cap);
            if (!seq) { pager_ble_send("ERR OUT OF MEMORY\n"); return; }
            size_t seq_len = 0;
            if (!pager_rfcode_debruijn_bits((unsigned)bits, seq, seq_cap, &seq_len)) {
                free(seq);
                pager_ble_send("ERR SEQUENCE GENERATION FAILED\n");
                return;
            }
            size_t widths_cap = (seq_len + 1U) * 2U;
            uint16_t *widths = malloc(widths_cap * sizeof(uint16_t));
            if (!widths) {
                free(seq);
                pager_ble_send("ERR OUT OF MEMORY\n");
                return;
            }
            size_t count = pager_rfcode_encode_stream(toks[0], seq, seq_len, pulse_us,
                                                       widths, widths_cap);
            free(seq);
            if (!count) {
                free(widths);
                pager_ble_send("ERR ENCODE FAILED\n");
                return;
            }
            pager_ble_printf("SENDING DEBRUIJN %s %u-bit (%u codes in %u bits, vs %lu bits framed)\n",
                             toks[0], (unsigned)bits, (unsigned)(1UL << bits),
                             (unsigned)seq_len,
                             (unsigned long)(1UL << bits) * (2UL + bits));
            rf_raw_begin();
            esp_err_t derr = pager_ook_transmit(cc_dev, PIN_CC1101_GDO0, freq_hz, widths, count);
            rf_raw_end();
            free(widths);
            pager_ble_send(derr == ESP_OK ? "OK SENT\n" : "ERR SEND FAILED\n");
        } else {
            pager_ble_send("ERR USAGE: RFBRUTE START <protocol> <bits> [start] [end] [T us] [delay_ms] [MHz]"
                           " | DEBRUIJN <protocol> <bits> [T us] [MHz] | STOP | STATUS\n");
        }
#endif /* RF_BRUTE_ENABLE && BLE_ALLOW_RF_BRUTE && RF_PRINCETON_ENABLE */
#if RF_TESTSIG_ENABLE && BLE_ALLOW_RF_TESTSIG
    } else if (!strcmp(line, "RFTESTSIG")) {
        /*
         * RFTESTSIG <CW|CHIRP|NOISE> <seconds> CONFIRM [MHz]
         *
         * Reference waveforms for testing YOUR OWN SDR/receiver, not a
         * jamming tool -- see the disclaimer in pager_config.h. Refuses
         * to run at all without the literal CONFIRM token, always prints
         * the disclaimer, always caps duration, always enforces a
         * cooldown between bursts.
         */
        static TickType_t s_testsig_last;
        char *toks[4] = {0};
        char *tok = args;
        unsigned nt = 0;
        while (tok && *tok && nt < 4U) {
            toks[nt++] = tok;
            char *next = strchr(tok, ' ');
            if (next) *next++ = '\0';
            tok = next;
        }
        bool usage_ok = nt >= 3U && !strcasecmp(toks[2], "CONFIRM") &&
                        (!strcasecmp(toks[0], "CW") || !strcasecmp(toks[0], "CHIRP") ||
                         !strcasecmp(toks[0], "NOISE"));
        uint32_t secs = 0, freq_hz = 0;
        if (usage_ok) usage_ok = parse_u32(toks[1], RF_TESTSIG_MAX_S, &secs) && secs > 0U;
        if (usage_ok && nt >= 4U) usage_ok = parse_frequency(toks[3], &freq_hz);
        if (!usage_ok) {
            pager_ble_printf(
                "RFTESTSIG: reference waveforms for testing YOUR OWN SDR/receiver.\n"
                "NOT a jamming tool -- never aim this at anyone else's equipment.\n"
                "Broadcasting RF energy is governed by your local spectrum regulator\n"
                "(e.g. FCC Part 15 in the US); that is YOUR responsibility to know\n"
                "and follow, on YOUR hardware, not this firmware's to enforce.\n"
                "USAGE: RFTESTSIG <CW|CHIRP|NOISE> <1-%u secs> CONFIRM [MHz]\n",
                (unsigned)RF_TESTSIG_MAX_S);
            return;
        }
        if (radio_tool_busy()) { pager_ble_printf("ERR BUSY: %s\n", radio_busy_reason()); return; }
        TickType_t now = xTaskGetTickCount();
        if (s_testsig_last && (now - s_testsig_last) < pdMS_TO_TICKS(RF_TESTSIG_COOLDOWN_MS)) {
            pager_ble_printf("ERR COOLDOWN, WAIT %lu MORE MS\n",
                             (unsigned long)(pdMS_TO_TICKS(RF_TESTSIG_COOLDOWN_MS) -
                                             (now - s_testsig_last)) * portTICK_PERIOD_MS);
            return;
        }
        s_testsig_last = now;
        uint32_t base_freq = freq_hz ? freq_hz : radio_frequency_hz;
        pager_ble_printf("SENDING %s FOR %lu s ON %lu Hz -- YOUR SDR, YOUR RESPONSIBILITY\n",
                         toks[0], (unsigned long)secs, (unsigned long)base_freq);
        rf_raw_begin();
        TickType_t deadline = now + pdMS_TO_TICKS(secs * 1000U);
        esp_err_t terr = ESP_OK;
        if (!strcasecmp(toks[0], "CW")) {
            uint16_t widths[2] = {60000U, 1U};
            do {
                terr = pager_ook_transmit(cc_dev, PIN_CC1101_GDO0, base_freq, widths, 2U);
            } while (terr == ESP_OK && (int32_t)(xTaskGetTickCount() - deadline) < 0);
        } else if (!strcasecmp(toks[0], "NOISE")) {
            uint16_t widths[48];
            do {
                for (size_t i = 0; i < 48U; i++)
                    widths[i] = (uint16_t)(50U + (esp_random() % 1950U));
                terr = pager_ook_transmit(cc_dev, PIN_CC1101_GDO0, base_freq, widths, 48U);
            } while (terr == ESP_OK && (int32_t)(xTaskGetTickCount() - deadline) < 0);
        } else { /* CHIRP */
            uint16_t burst[2] = {3000U, 300U};
            int32_t step = 0, dir = 1;
            int32_t steps = (int32_t)RF_TESTSIG_CHIRP_STEPS;
            do {
                uint32_t f = base_freq - RF_TESTSIG_CHIRP_SPAN_HZ / 2U +
                             (uint32_t)((int64_t)RF_TESTSIG_CHIRP_SPAN_HZ * step / steps);
                terr = pager_ook_transmit(cc_dev, PIN_CC1101_GDO0, f, burst, 2U);
                step += dir;
                if (step >= steps || step <= 0) dir = -dir;
            } while (terr == ESP_OK && (int32_t)(xTaskGetTickCount() - deadline) < 0);
            cc1101_set_frequency(radio_frequency_hz); /* retune back home */
        }
        rf_raw_end();
        pager_ble_send(terr == ESP_OK ? "OK DONE\n" : "ERR SEND FAILED\n");
#endif /* RF_TESTSIG_ENABLE && BLE_ALLOW_RF_TESTSIG */
#if RFCAT_ENABLE && BLE_ALLOW_RFCAT
    } else if (!strcmp(line, "RFCAT")) {
        if (args && !strcasecmp(args, "ON")) {
            if (radio_tool_busy()) {
                pager_ble_printf("ERR BUSY: %s\n", radio_busy_reason());
            } else if (pager_rfcat_start()) {
                rfcat_wanted = true;
                setting_save_u8(RFCAT_NVS_KEY, 1U);
                pager_ble_send("OK RFCAT ON (console logging turned down)\n");
            } else {
                pager_ble_send("ERR COULD NOT START\n");
            }
        } else if (args && !strcasecmp(args, "OFF")) {
            pager_rfcat_stop();
            rfcat_wanted = false;
            setting_save_u8(RFCAT_NVS_KEY, 0U);
            pager_ble_send("OK RFCAT OFF\n");
        } else {
            pager_ble_printf("RFCAT %s\n", pager_rfcat_active() ? "ON" : "OFF");
        }
#endif /* RFCAT_ENABLE && BLE_ALLOW_RFCAT */
#if BUZZER_ENABLE && BLE_ALLOW_BUZZER
    } else if (!strcmp(line, "BUZZER")) {
        /* BUZZER TEST | BEEP <freq_hz> <ms> | OFF */
        if (args && !strcasecmp(args, "TEST")) {
            pager_buzzer_chirp();
            pager_ble_send("OK\n");
        } else if (args && !strcasecmp(args, "OFF")) {
            pager_buzzer_stop();
            pager_ble_send("OK\n");
        } else if (args && !strncasecmp(args, "BEEP", 4U)) {
            char *rest = args + 4U;
            while (*rest == ' ') rest++;
            char *ms_str = strchr(rest, ' ');
            if (ms_str) *ms_str++ = '\0';
            uint32_t freq_hz = 0, ms = 0;
            bool ok = *rest && parse_u32(rest, 20000U, &freq_hz) && freq_hz > 0U;
            if (ok && ms_str && *ms_str)
                ok = parse_u32(ms_str, BUZZER_MAX_MS, &ms);
            if (!ok || !ms) ms = 150U;
            if (!ok) {
                pager_ble_send("ERR USAGE: BUZZER BEEP <freq_hz> [ms]\n");
                return;
            }
            pager_buzzer_beep(freq_hz, ms);
            pager_ble_send("OK\n");
        } else {
            pager_ble_send("ERR USAGE: BUZZER TEST | BEEP <freq_hz> [ms] | OFF\n");
        }
#endif /* BUZZER_ENABLE && BLE_ALLOW_BUZZER */
#if AUDIO_ENABLE && BLE_ALLOW_AUDIO
    } else if (!strcmp(line, "AUDIO")) {
        char *sub = args ? args : (char *)"STATUS";
        char *val = strchr(sub, ' ');
        if (val) { *val++ = '\0'; while (*val == ' ') val++; }
        for (char *c = sub; *c; c++) *c = (char)toupper((unsigned char)*c);
        /* A refused TX remembers itself so "AUDIO OVERRIDE ON" can replay it. */
        static char reg_pending[96];
#define AUDIO_TX_FAIL(cmdtext) do { \
            if (!strncmp(audio_err, "REG ", 4)) { \
                snprintf(reg_pending, sizeof(reg_pending), "%s", (cmdtext)); \
                pager_ble_printf("ERR AUDIO REG %s | %s (AUDIO OVERRIDE ON = TX ANYWAY)\n", audio_err + 4, reg_pending); \
            } else pager_ble_printf("ERR AUDIO %s\n", audio_err); \
        } while (0)
        if (!strcmp(sub, "OVERRIDE")) {
            if (val && !strcasecmp(val, "OFF")) {
                audio_override = false; reg_pending[0] = '\0';
                pager_ble_send("OK AUDIO OVERRIDE OFF\n");
            } else if (val && !strcasecmp(val, "ON")) {
                audio_override = true;
                pager_ble_send("OK AUDIO OVERRIDE ON (SRD warnings ignored until OFF/reboot)\n");
                if (reg_pending[0]) {
                    char replay[104];
                    snprintf(replay, sizeof(replay), "AUDIO %s", reg_pending);
                    reg_pending[0] = '\0';
                    ble_handle_command(replay);
                }
            } else {
                pager_ble_printf("AUDIO OVERRIDE %s\n", audio_override ? "ON" : "OFF");
            }
            return;
        }
        if (!pager_audio_active()) audio_cfg.freq_hz = audio_freq();
        if (!strcmp(sub, "STATUS")) {
            pager_ble_printf("HEAP free=%u largest=%u min=%u\n", (unsigned)esp_get_free_heap_size(),
                             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                             (unsigned)esp_get_minimum_free_heap_size());
            {
                const char *rv = audio_reg_problem(audio_cfg.freq_hz, pager_txpower_get(), true);
                const char *rm = audio_reg_problem(audio_cfg.freq_hz, pager_txpower_get(), false);
                pager_ble_printf("AUDIO SRD VOICE=%s MUSIC=%s OVERRIDE=%s\n", rv ? rv : "OK",
                                 rm ? rm : "OK", audio_override ? "ON" : "OFF");
            }
            pager_audio_isr_hz();
            vTaskDelay(pdMS_TO_TICKS(250));
            pager_ble_printf("AUDIO MODE=%s RATE=%lu ISR=%lu LINK %s\n", pager_audio_mode_name(audio_cfg.mode),
                             (unsigned long)pager_audio_mode_rate(audio_cfg.mode),
                             (unsigned long)pager_audio_isr_hz(), pager_ble_link_info());
            pager_ble_printf("AUDIO %s %s FREQ=%lu DEV=%lu PWR=%s CTCSS=%lu.%lu\n",
                             pager_audio_active() ? "ON" : "OFF", pager_audio_status(),
                             (unsigned long)audio_cfg.freq_hz, (unsigned long)audio_cfg.deviation_hz,
                             pager_txpower_name(pager_txpower_get()),
                             (unsigned long)(audio_cfg.ctcss_dhz / 10U), (unsigned long)(audio_cfg.ctcss_dhz % 10U));
        } else if (!strcmp(sub, "STOP")) {
            audio_stop_all();
            pager_ble_send("OK AUDIO STOP\n");
        } else if (!strcmp(sub, "UPLOAD")) {
            char name[48]; unsigned long size = 0;
            if (!val || sscanf(val, "%47s %lu", name, &size) != 2 || !size || strchr(name, '/')) {
                pager_ble_send("ERR USAGE: AUDIO UPLOAD <name> <bytes>\n"); return;
            }
            if (upload_fp) { pager_ble_send("ERR UPLOAD IN PROGRESS\n"); return; }
            size_t total = 0, used = 0;
            if (esp_spiffs_info(NULL, &total, &used) == ESP_OK && size + 8192U > total - used) {
                pager_ble_printf("ERR NO SPACE (%lu free)\n", (unsigned long)(total - used)); return;
            }
            char path[72];
            snprintf(path, sizeof(path), "/spiffs/%s", name);
            upload_ring = malloc(UPLOAD_RING_SIZE + UPLOAD_CHUNK);
            upload_fp = upload_ring ? fopen(path, "wb") : NULL;
            if (!upload_fp) { free(upload_ring); upload_ring = NULL; pager_ble_send("ERR UPLOAD OPEN\n"); return; }
            strlcpy(upload_name, name, sizeof(upload_name));
            upload_wr = upload_rd = 0; upload_overflow = false;
            upload_left = (uint32_t)size; upload_done = upload_acked = 0;
            pager_ble_set_fast(true);
            pager_ble_printf("OK UPLOAD READY %s %lu WINDOW %u\n", name, size, UPLOAD_WINDOW);
        } else if (!strcmp(sub, "UPLOAD_ABORT")) {
            if (upload_fp) upload_finish("ERR UPLOAD ABORTED");
        } else if (!strcmp(sub, "TUNES")) {
            for (unsigned i = 0; i < pager_audio_tune_count(); i++)
                pager_ble_printf("TUNE %u %s\n", i, pager_audio_tune_name(i));
        } else if (!strcmp(sub, "TONE")) {
            uint32_t hz = 1000U;
            if (val && *val && !parse_u32(val, 4000U, &hz)) { pager_ble_send("ERR USAGE: AUDIO TONE <hz 0-4000>\n"); return; }
            if (!audio_ensure_tx(false)) {
                char c[24]; snprintf(c, sizeof(c), "TONE %lu", (unsigned long)hz); AUDIO_TX_FAIL(c); return;
            }
            pager_audio_tone(hz);
            pager_ble_printf("OK AUDIO TONE %lu\n", (unsigned long)hz);
        } else if (!strcmp(sub, "PLAY")) {
            if (!val || !*val) { pager_ble_send("ERR USAGE: AUDIO PLAY <tune#|name|file|rtttl>\n"); return; }
            audio_err[0] = '\0';
            char pc[88]; snprintf(pc, sizeof(pc), "PLAY %s", val);
            if (audio_play(val)) pager_ble_send("OK AUDIO PLAY\n");
            else if (!strncmp(audio_err, "REG ", 4)) AUDIO_TX_FAIL(pc);
            else pager_ble_printf("ERR AUDIO PLAY %s\n", audio_err[0] ? audio_err : "UNKNOWN TUNE OR BAD FILE");
        } else if (!strcmp(sub, "STREAM")) {
            /* AUDIO STREAM [VOICE] [PCM8]: VOICE = mic/walkie (else music),
             * PCM8 = raw 8-bit frames instead of IMA-ADPCM. */
            bool voice = val && strcasestr(val, "VOICE");
            bool pcm8 = val && strcasestr(val, "PCM8");
            char sc[32];
            snprintf(sc, sizeof(sc), "STREAM%s%s", voice ? " VOICE" : "", pcm8 ? " PCM8" : "");
            if (!audio_ensure_tx(voice)) { AUDIO_TX_FAIL(sc); return; }
            pager_audio_stream_format(pcm8);
            pager_audio_stream_begin();
            pager_ble_set_fast(true);
            /* BUF: pager jitter buffer in ms, so the phone paces to it (WFM
             * at 32 kHz only has 256-512 ms; overfilling drops frames). */
            pager_ble_printf("OK AUDIO STREAM %s %lu BUF %lu\n", pcm8 ? "PCM8" : "IMA4",
                             (unsigned long)pager_audio_rate(), (unsigned long)pager_audio_stream_buf_ms());
        } else if (!strcmp(sub, "RX")) {
            float mhz = 0.0f;
            uint32_t hz = val && *val && sscanf(val, "%f", &mhz) == 1 && mhz > 280.0f
                ? (uint32_t)(mhz * 1000000.0f + 0.5f) : audio_freq();
            if (audio_start_rx(hz))
                pager_ble_printf("OK AUDIO RX %lu PCM8 %u OS %lu DR %lu\n", (unsigned long)hz, PAGER_AUDIO_RX_RATE,
                                 (unsigned long)pager_audio_rx_oversample_get(),
                                 (unsigned long)pager_audio_rx_drate_get());
            else
                pager_ble_printf("ERR AUDIO %s\n", audio_err);
        } else if (!strcmp(sub, "SQL")) {
            /* AUDIO SQL [<dBm>|OFF]: RX squelch threshold */
            int d;
            if (val && !strcasecmp(val, "OFF")) pager_audio_rx_squelch(PAGER_AUDIO_SQL_OFF);
            else if (val && !strcasecmp(val, "AUTO")) pager_audio_rx_squelch(PAGER_AUDIO_SQL_AUTO);
            else if (val && sscanf(val, "%d", &d) == 1 && d >= -130 && d <= -20) pager_audio_rx_squelch(d);
            else if (val && *val) { pager_ble_send("ERR AUDIO SQL AUTO|OFF|<-130..-20 dBm>\n"); return; }
            if (val && *val) setting_save_u8("aud_sql", (uint8_t)(pager_audio_rx_squelch_get() + 200));
            int r, o; bool op;
            pager_audio_rx_signal(&r, &o, &op);
            int q = pager_audio_rx_squelch_get();
            char qs[24];
            if (q <= PAGER_AUDIO_SQL_OFF) strlcpy(qs, "OFF", sizeof(qs));
            else if (q == PAGER_AUDIO_SQL_AUTO) snprintf(qs, sizeof(qs), "AUTO(%d)", pager_audio_rx_floor() + 10);
            else snprintf(qs, sizeof(qs), "%d", q);
            if (pager_audio_rx_afc_get())
                pager_ble_printf("OK AUDIO SQL %s RSSI %d FLOOR %d %s DUTY %d%% AFC ON OFS %+d HZ\n", qs, r,
                                 pager_audio_rx_floor(), op ? "OPEN" : "CLOSED", pager_audio_rx_duty(), o);
            else
                pager_ble_printf("OK AUDIO SQL %s RSSI %d FLOOR %d %s DUTY %d%% AFC OFF\n", qs, r,
                                 pager_audio_rx_floor(), op ? "OPEN" : "CLOSED", pager_audio_rx_duty());
        } else if (!strcmp(sub, "RXOS") || !strcmp(sub, "RXDR")) {
            /* AUDIO RXOS <kHz> (slicer oversampling) / AUDIO RXDR <baud>: experiments */
            unsigned long v2 = 0;
            if (val && sscanf(val, "%lu", &v2) == 1) {
                if (!strcmp(sub, "RXOS")) pager_audio_rx_oversample(v2 < 1000UL ? v2 * 1000UL : v2);
                else pager_audio_rx_drate(v2);
            }
            pager_ble_printf("OK AUDIO RXOS %lu RXDR %lu (next AUDIO RX)\n",
                             (unsigned long)pager_audio_rx_oversample_get(), (unsigned long)pager_audio_rx_drate_get());
        } else if (!strcmp(sub, "AUTOTUNE")) {
            if (val && !strcasecmp(val, "ON")) pager_audio_rx_autotune(true);
            else if (val && !strcasecmp(val, "OFF")) pager_audio_rx_autotune(false);
            if (val && *val) setting_save_u8("aud_atune", pager_audio_rx_autotune_get() ? 1U : 0U);
            pager_ble_printf("OK AUDIO AUTOTUNE %s TRIM %+d HZ\n", pager_audio_rx_autotune_get() ? "ON" : "OFF",
                             pager_audio_rx_trim_hz());
        } else if (!strcmp(sub, "SCAN")) {
            /* AUDIO SCAN [span kHz]: find the carrier near the music freq */
            unsigned span_k = 60;
            if (val && *val && (sscanf(val, "%u", &span_k) != 1 || span_k < 2 || span_k > 100)) {
                pager_ble_send("ERR AUDIO SCAN [60-100 kHz]\n"); return;
            }
            if (!pager_audio_rx_active() && !audio_start_rx(audio_freq())) {
                pager_ble_printf("ERR AUDIO %s\n", audio_err); return;
            }
            if (!pager_audio_rx_active()) { pager_ble_send("ERR AUDIO SCAN NEEDS RX\n"); return; }
            vTaskDelay(pdMS_TO_TICKS(300));      /* let the floor tracker see the channel */
            pager_audio_service();
            uint32_t pk = 0; int db = 0;
            esp_err_t se = pager_audio_rx_scan(span_k * 1000U, 2000U, &pk, &db);
            if (se == ESP_OK)
                pager_ble_printf("OK AUDIO SCAN FOUND %lu HZ %d DBM (NOISE %d, COARSE %lu FINE %+d), LISTENING THERE\n",
                                 (unsigned long)pk, db, pager_audio_rx_scan_median(),
                                 (unsigned long)pager_audio_rx_scan_coarse(), pager_audio_rx_scan_fine());
            else
                pager_ble_printf("OK AUDIO SCAN NOTHING (BEST %lu HZ %d DBM, NOISE %d) -- KEY THE TX AND RETRY\n",
                                 (unsigned long)pk, db, pager_audio_rx_scan_median());
        } else if (!strcmp(sub, "LOCAL")) {
            if (val && !strcasecmp(val, "ON")) pager_audio_local(true);
            else if (val && !strcasecmp(val, "OFF")) pager_audio_local(false);
            pager_ble_printf("OK AUDIO LOCAL %s%s\n", pager_audio_local_get() ? "ON" : "OFF",
                             pager_audio_local_get() ? " (BUZZER ONLY, NO RF, from next start)" : "");
        } else if (!strcmp(sub, "SPK")) {
            /* AUDIO SPK [OFF|RX|TX|ON] [1-4]: EXPERIMENTAL buzzer speaker */
            char w[8] = ""; int vol = 0;
            if (val) sscanf(val, "%7s %d", w, &vol);
            if (val && sscanf(val, "%d", &vol) == 1) w[0] = 0;       /* "AUDIO SPK 3" = volume only */
            pager_spk_t m = pager_audio_speaker_mode();
            if (!strcasecmp(w, "OFF")) m = PAGER_SPK_OFF;
            else if (!strcasecmp(w, "RX")) m = PAGER_SPK_RX;
            else if (!strcasecmp(w, "TX")) m = PAGER_SPK_TX;
            else if (!strcasecmp(w, "ON") || !strcasecmp(w, "BOTH")) m = PAGER_SPK_BOTH;
            else if (w[0]) { pager_ble_send("ERR AUDIO SPK OFF|RX|TX|ON [1-4]\n"); return; }
            pager_audio_speaker(m, vol);
            setting_save_u8("aud_spk", (uint8_t)((unsigned)pager_audio_speaker_mode() |
                                                 ((unsigned)pager_audio_speaker_volume() << 4)));
            static const char *const k_spk[] = { "OFF", "RX", "TX", "ON" };
            pager_ble_printf("OK AUDIO SPK %s VOL %d (EXPERIMENTAL, from next start, OFF after reboot)\n",
                             k_spk[pager_audio_speaker_mode()], pager_audio_speaker_volume());
        } else if (!strcmp(sub, "AFC")) {
            if (val && !strcasecmp(val, "ON")) pager_audio_rx_afc(true);
            else if (val && !strcasecmp(val, "OFF")) pager_audio_rx_afc(false);
            pager_ble_printf("OK AUDIO AFC %s (applies at next AUDIO RX)\n", pager_audio_rx_afc_get() ? "ON" : "OFF");
        } else if (!strcmp(sub, "FREQ")) {
            float mhz = 0.0f;
            if (val && !strcasecmp(val, "GLOBAL")) {
                audio_freq_override = 0;
                pager_ble_printf("OK AUDIO FREQ GLOBAL %lu (follows FREQ)\n", (unsigned long)audio_freq());
                return;
            }
            if (!val || sscanf(val, "%f", &mhz) != 1 || mhz < 280.0f || mhz > 960.0f) {
                pager_ble_printf("AUDIO FREQ %lu %s (AUDIO FREQ <MHz>|GLOBAL)\n", (unsigned long)audio_freq(),
                                 audio_freq_override ? "OVERRIDE" : "GLOBAL");
                return;
            }
            audio_freq_override = (uint32_t)(mhz * 1000000.0f + 0.5f);
            pager_ble_printf("OK AUDIO FREQ %lu OVERRIDE (AUDIO FREQ GLOBAL = follow FREQ)\n", (unsigned long)audio_freq_override);
        } else if (!strcmp(sub, "MODE")) {
            unsigned m = PAGER_AUDIO_MODE_COUNT;
            for (unsigned i = 0; val && i < PAGER_AUDIO_MODE_COUNT; i++)
                if (!strcasecmp(val, pager_audio_mode_name((pager_audio_mode_t)i))) m = i;
            if (m == PAGER_AUDIO_MODE_COUNT) {
                pager_ble_printf("AUDIO MODE %s %lu DEV %lu (NFM|WIDE|WFM)\n", pager_audio_mode_name(audio_cfg.mode),
                                 (unsigned long)pager_audio_mode_rate(audio_cfg.mode), (unsigned long)audio_cfg.deviation_hz);
                return;
            }
            audio_cfg.mode = (pager_audio_mode_t)m;
            if (m != PAGER_AUDIO_MODE_WFM) setting_save_u8("aud_mode", (uint8_t)m);   /* WFM: until reboot */
            audio_cfg.deviation_hz = pager_audio_mode_default_dev(audio_cfg.mode);
            pager_ble_printf("OK AUDIO MODE %s %lu DEV %lu (applies on next start)\n", pager_audio_mode_name(audio_cfg.mode),
                             (unsigned long)pager_audio_mode_rate(audio_cfg.mode), (unsigned long)audio_cfg.deviation_hz);
        } else if (!strcmp(sub, "DEV")) {
            uint32_t hz;
            if (!val || !parse_u32(val, 100000U, &hz) || hz < 1600U) { pager_ble_send("ERR USAGE: AUDIO DEV <1600-100000 Hz>\n"); return; }
            audio_cfg.deviation_hz = hz;
            pager_ble_printf("OK AUDIO DEV %lu\n", (unsigned long)hz);
        } else if (!strcmp(sub, "PWR")) {
            /* Kept for old apps/scripts: same as the global TXPOWER. */
            char cmd[32]; snprintf(cmd, sizeof(cmd), "TXPOWER %s", val ? val : "");
            ble_handle_command(cmd);
        } else if (!strcmp(sub, "CTCSS")) {
            float hz = 0.0f;
            if (val && !strcasecmp(val, "OFF")) hz = 0.0f;
            else if (!val || sscanf(val, "%f", &hz) != 1 || hz < 60.0f || hz > 260.0f) {
                pager_ble_send("ERR USAGE: AUDIO CTCSS <67.0-254.1>|OFF\n"); return;
            }
            audio_cfg.ctcss_dhz = (uint32_t)(hz * 10.0f + 0.5f);
            pager_ble_send("OK AUDIO CTCSS (applies on next start)\n");
        } else {
            pager_ble_send("ERR USAGE: AUDIO STATUS|STOP|TUNES|TONE [hz]|PLAY <x>|STREAM [VOICE] [PCM8]|RX [MHz]|SQL [AUTO|OFF|dBm]|AFC ON|OFF|SPK OFF|RX|TX|ON [1-4]|LOCAL ON|OFF|SCAN [kHz]|AUTOTUNE ON|OFF|RXOS <kHz>|RXDR <baud>|FREQ|DEV|PWR|CTCSS|MODE NFM|WIDE|WFM|OVERRIDE ON|OFF\n");
        }
#undef AUDIO_TX_FAIL
#endif /* AUDIO_ENABLE && BLE_ALLOW_AUDIO */
    } else if (!strcmp(line, "TXPOWER")) {
        /* TXPOWER            -> current global TX power
         * TXPOWER <dBm>      -> -30|-20|-15|-10|0|5|7|10 (also LOW/MID/HIGH) */
        if (args && !strncasecmp(args, "RAW", 3)) {
            /* TXPOWER RAW <0x01-0xFF> | RAW OFF: calibration override, not saved */
            const char *v = args + 3; while (*v == ' ') v++;
            unsigned long b = strtoul(v, NULL, 0);
            if (!strcasecmp(v, "OFF") || !*v) b = 0;
            if (b > 0xFFUL) { pager_ble_send("ERR USAGE: TXPOWER RAW <0x01-0xFF>|OFF\n"); return; }
            pager_txpower_set_raw((uint8_t)b);
            if (b) pager_ble_printf("OK TXPOWER RAW 0x%02lX (all transmitters, until TXPOWER <dBm> or reboot)\n", b);
            else pager_ble_printf("OK TXPOWER RAW OFF (%s, PA 0x%02X)\n", pager_txpower_name(pager_txpower_get()),
                                  pager_txpower_pa_byte(0));
        } else if (args && *args) {
            pager_txpower_t p = pager_txpower_parse(args);
            if (p == PAGER_TXPWR_COUNT) {
                pager_ble_send("ERR USAGE: TXPOWER -30|-20|-15|-10|0|5|7|10 (dBm) or LOW|MID|HIGH\n");
                return;
            }
            txpower_apply(p);
            pager_ble_printf("OK TXPOWER %s PA 0x%02X (all transmitters)\n", pager_txpower_name(p),
                             pager_txpower_pa_byte(0));
        } else {
            if (pager_txpower_raw())
                pager_ble_printf("TXPOWER RAW 0x%02X\n", pager_txpower_raw());
            else
                pager_ble_printf("TXPOWER %s PA 0x%02X\n", pager_txpower_name(pager_txpower_get()),
                                 pager_txpower_pa_byte(0));
        }
    } else if (!strcmp(line, "NAME")) {
        /* NAME            -> current advertised name
         * NAME <text>     -> rename (1-20 printable chars), saved in NVS
         * NAME DEFAULT    -> back to "H2 Pager XXXX" */
        if (!args || !*args) {
            pager_ble_printf("NAME %s\n", pager_ble_name());
            return;
        }
        bool def = !strcasecmp(args, "DEFAULT");
        size_t n = strlen(args);
        bool ok = def || (n <= BLE_NAME_MAX);
        for (size_t i = 0; ok && !def && i < n; i++)
            ok = args[i] >= 0x20 && args[i] < 0x7F;
        if (!ok) { pager_ble_printf("ERR USAGE: NAME <1-%u printable chars>|DEFAULT\n", BLE_NAME_MAX); return; }
        pager_ble_set_name(def ? NULL : args);
        if (history_nvs_ready) {
            if (def) nvs_erase_key(history_nvs, "ble_name");
            else nvs_set_str(history_nvs, "ble_name", args);
            nvs_commit(history_nvs);
        }
        pager_ble_printf("OK NAME %s (phone sees it after reconnecting)\n", pager_ble_name());
    } else if (!strcmp(line, "PIN")) {
        /* PIN             -> RANDOM or FIXED
         * PIN <1-999999>  -> fixed pairing PIN for display-less use (NVS)
         * PIN RANDOM      -> new random PIN each pairing (OLED + console) */
        if (!args || !*args) {
            uint32_t p = pager_ble_pin_setting();
            if (p) pager_ble_printf("PIN FIXED %06lu\n", (unsigned long)p);
            else pager_ble_send("PIN RANDOM (shown on OLED + USB console when pairing)\n");
            return;
        }
        uint32_t p = 0;
        if (strcasecmp(args, "RANDOM") && (!parse_u32(args, 999999U, &p) || !p)) {
            pager_ble_send("ERR USAGE: PIN <1-999999>|RANDOM\n"); return;
        }
        pager_ble_set_pin(p);
        if (history_nvs_ready) {
            if (p) nvs_set_u32(history_nvs, "ble_pin", p); else nvs_erase_key(history_nvs, "ble_pin");
            nvs_commit(history_nvs);
        }
        if (p) pager_ble_printf("OK PIN FIXED %06lu (new pairings only)\n", (unsigned long)p);
        else pager_ble_send("OK PIN RANDOM\n");
    } else if (!strcmp(line, "SLEEP")) {
        if (args && !strcasecmp(args, "ON")) {
            light_sleep_enabled = true;
            setting_save_u8(SLEEP_NVS_KEY, 1U);
        } else if (args && !strcasecmp(args, "OFF")) {
            light_sleep_enabled = false;
            setting_save_u8(SLEEP_NVS_KEY, 0U);
        }
        pager_ble_printf("SLEEP %s\n", light_sleep_enabled ? "ON" : "OFF");

    /* ---- GPS: phone pushes current location + syncs RTC ---- */
    } else if (!strcmp(line, "GPS")) {
        if (!args || !*args) {
            uint32_t now = rtc_now();
            if (wardrive_gps_valid)
                pager_ble_printf("GPS %.6f %.6f TIME=%lu\n",
                                 wardrive_lat, wardrive_lon, (unsigned long)now);
            else if (now)
                pager_ble_printf("GPS NONE TIME=%lu\n", (unsigned long)now);
            else
                pager_ble_send("GPS NONE\n");
        } else {
            /* GPS <lat> <lon> [epoch_s] */
            float lat, lon; uint32_t epoch = 0;
            if (sscanf(args, "%f %f %lu", &lat, &lon, (unsigned long *)&epoch) < 2) {
                pager_ble_send("ERR USAGE: GPS <lat> <lon> [epoch_s]\n");
            } else {
                wardrive_lat       = lat;
                wardrive_lon       = lon;
                wardrive_gps_valid = true;
                if (epoch >= 1577836800UL) {
                    struct timeval tv = { .tv_sec = (time_t)epoch, .tv_usec = 0 };
                    settimeofday(&tv, NULL);
                }
                pager_ble_printf("OK GPS %.6f %.6f TIME=%lu\n",
                                 lat, lon, (unsigned long)rtc_now());
            }
        }

#if RF_PRINCETON_ENABLE
    /* ---- REMOTE: named universal-remote presets ---- */
    } else if (!strcmp(line, "REMOTE")) {
        if (!args || !*args || !strcasecmp(args, "LIST")) {
            if (!rf_remote_count) { pager_ble_send("EMPTY\n"); }
            for (unsigned ri = 0; ri < rf_remote_count; ri++)
                pager_ble_printf("REMOTE %u %s %s %06lX T=%lu RPT=%u\n",
                                 ri, rf_remotes[ri].name, rf_remotes[ri].proto,
                                 (unsigned long)rf_remotes[ri].code,
                                 (unsigned long)rf_remotes[ri].pulse_us,
                                 rf_remotes[ri].repeats);
        } else if (!strncasecmp(args, "INFO ", 5)) {
            const char *rname = args + 5;
            rf_remote_t *r = rf_remote_find(rname);
            if (!r) { pager_ble_send("ERR NOT FOUND\n"); }
            else pager_ble_printf("REMOTE %s %s %06lX T=%lu RPT=%u\n",
                                  r->name, r->proto, (unsigned long)r->code,
                                  (unsigned long)r->pulse_us, r->repeats);
        } else if (!strncasecmp(args, "DEL ", 4)) {
            const char *rname = args + 4;
            rf_remote_t *r = rf_remote_find(rname);
            if (!r) { pager_ble_send("ERR NOT FOUND\n"); }
            else {
                unsigned idx = (unsigned)(r - rf_remotes);
                memmove(rf_remotes + idx, rf_remotes + idx + 1,
                        (rf_remote_count - idx - 1) * sizeof(rf_remote_t));
                rf_remote_count--;
                rf_remote_save();
                pager_ble_printf("OK REMOTE DELETED %s\n", rname);
            }
        } else if (!strncasecmp(args, "SAVE ", 5)) {
            const char *rname = args + 5;
            if (!rf_last_decoded_valid) {
                pager_ble_send("ERR NO DECODED CODE — capture first with RFCAP\n");
            } else if (rf_remote_count >= RF_REMOTE_PRESETS_MAX) {
                pager_ble_send("ERR PRESETS FULL\n");
            } else {
                rf_remote_t *old = rf_remote_find(rname);
                rf_remote_t *r = old ? old : &rf_remotes[rf_remote_count];
                strlcpy(r->name, rname, sizeof(r->name));
                strlcpy(r->proto, rf_last_decoded_match.name, sizeof(r->proto));
                r->code     = rf_last_decoded_match.code;
                r->pulse_us = rf_last_decoded_match.pulse_us;
                r->repeats  = RF_PRINCETON_DEFAULT_REPEATS;
                if (!old) rf_remote_count++;
                rf_remote_save();
                pager_ble_printf("OK REMOTE SAVED %s %s %06lX\n",
                                 r->name, r->proto, (unsigned long)r->code);
            }
        } else if (!strncasecmp(args, "ADD ", 4)) {
            /* ADD <name> <proto> <hexcode> [T=<us>] [RPT=<n>] */
            char abuf[128]; strlcpy(abuf, args + 4, sizeof(abuf));
            char *aname  = strtok(abuf, " ");
            char *aproto = strtok(NULL, " ");
            char *ahex   = strtok(NULL, " ");
            uint32_t acode;
            if (!aname || !aproto || !ahex || !parse_hex_u32(ahex, 0xFFFFFFU, &acode)) {
                pager_ble_send("ERR USAGE: REMOTE ADD <name> <proto> <hexcode> [T=<us>] [RPT=<n>]\n");
            } else if (rf_remote_count >= RF_REMOTE_PRESETS_MAX) {
                pager_ble_send("ERR PRESETS FULL\n");
            } else {
                uint32_t pulse_us = RF_PRINCETON_DEFAULT_PULSE_US;
                uint8_t  repeats  = RF_PRINCETON_DEFAULT_REPEATS;
                char *tok;
                while ((tok = strtok(NULL, " ")) != NULL) {
                    uint32_t v;
                    if (!strncasecmp(tok, "T=", 2) && parse_u32(tok+2, 0xFFFFU, &v))
                        pulse_us = v;
                    else if (!strncasecmp(tok, "RPT=", 4) && parse_u32(tok+4, RF_PRINCETON_MAX_REPEATS, &v))
                        repeats = (uint8_t)v;
                }
                rf_remote_t *old = rf_remote_find(aname);
                rf_remote_t *r = old ? old : &rf_remotes[rf_remote_count];
                strlcpy(r->name, aname, sizeof(r->name));
                strlcpy(r->proto, aproto, sizeof(r->proto));
                r->code     = acode;
                r->pulse_us = pulse_us;
                r->repeats  = repeats;
                if (!old) rf_remote_count++;
                rf_remote_save();
                pager_ble_printf("OK REMOTE ADDED %s %s %06lX T=%lu RPT=%u\n",
                                 r->name, r->proto, (unsigned long)r->code,
                                 (unsigned long)r->pulse_us, r->repeats);
            }
        } else if (!strncasecmp(args, "SEND ", 5)) {
            /* SEND <name> [secs] */
            char sbuf[64]; strlcpy(sbuf, args + 5, sizeof(sbuf));
            char *sname = strtok(sbuf, " ");
            char *ssecs = strtok(NULL, " ");
            uint32_t secs = 0;
            if (ssecs) parse_u32(ssecs, 60U, &secs);
            rf_remote_t *r = sname ? rf_remote_find(sname) : NULL;
            if (!r) { pager_ble_send("ERR NOT FOUND\n"); }
            else if (radio_tool_busy()) { pager_ble_send("ERR RF TOOL BUSY\n"); }
            else {
                uint16_t *rw = rf_tx_scratch;
                size_t rcnt = pager_rfcode_encode(r->proto, r->code, r->pulse_us,
                                                   r->repeats, rw,
                                                   RF_TX_SCRATCH_LEN);
                if (!rcnt) { pager_ble_send("ERR ENCODE FAILED\n"); }
                else {
                    pager_ble_printf("%s\n", secs ? "SENDING (REPEAT)" : "SENDING");
                    rf_raw_begin();
                    unsigned rtimes = 0;
                    TickType_t rdl = secs
                        ? xTaskGetTickCount() + pdMS_TO_TICKS(secs * 1000U) : 0;
                    esp_err_t rerr;
                    do {
                        rerr = pager_ook_transmit(cc_dev, PIN_CC1101_GDO0, 0, rw, rcnt);
                        rtimes++;
                    } while (secs && rerr == ESP_OK &&
                             (int32_t)(xTaskGetTickCount() - rdl) < 0);
                    rf_raw_end();
                    if (rerr == ESP_OK)
                        pager_ble_printf("OK SENT %u TIME%s\n", rtimes, rtimes != 1U ? "S" : "");
                    else
                        pager_ble_send("ERR SEND FAILED\n");
                }
            }
        } else {
            pager_ble_send("ERR USAGE: REMOTE LIST|ADD|SEND|SAVE|DEL|INFO\n");
        }

    /* ---- PAGELOGDUMP / PAGELOGCLEAR: stream/clear the POCSAG wardrive CSV ---- */
    } else if (!strcmp(line, "PAGELOGDUMP")) {
        FILE *plf = fopen(PAGER_CSV_PATH, "r");
        if (!plf) { pager_ble_send("EMPTY\n"); }
        else {
            char lbuf[200];
            while (fgets(lbuf, sizeof(lbuf), plf))
                pager_ble_send(lbuf);
            fclose(plf);
            pager_ble_send("OK DUMP DONE\n");
        }
    } else if (!strcmp(line, "PAGELOGCLEAR")) {
        remove(PAGER_CSV_PATH);
        pager_ble_send("OK CLEARED\n");
#endif /* RF_PRINCETON_ENABLE */

    } else {
        pager_ble_send("ERR UNKNOWN COMMAND, TRY HELP\n");
    }
    ui_render();
}

static void ble_service(void)
{
    uint32_t pin = pager_ble_passkey();
    if (pin != ble_shown_passkey) {
        ble_shown_passkey = pin;
        ui_note_activity();
        ui_render();
    }

    char line[BLE_CMD_MAX_LEN];
    while (pager_ble_next_command(line, sizeof(line))) {
        char *save = NULL;
        for (char *part = strtok_r(line, "\r\n", &save); part;
             part = strtok_r(NULL, "\r\n", &save)) {
#if RF_RAW_ENABLE && BLE_ALLOW_RF_RAW
            if (rfput_active()) { rfput_feed_line(part); continue; }
#endif
            ble_handle_command(part);
        }
    }
}

/* Plain-text command console on the same USB-Serial/JTAG link idf.py
 * monitor uses: every BLE command (FREQ, SEND, RFCAP, RFCAT ON, ...)
 * also works from a terminal with no phone/BLE involved. This is also
 * what makes tools/rfcat_serial_shim.py's enable_bridge() work: it
 * writes "RFCAT ON\n" to the serial port expecting exactly this reader
 * to pick it up and flip the link into the rfcat binary bridge, which
 * then takes stdin over for itself (see the pager_rfcat_active() guard
 * below) -- without this, that write had nowhere to go. Replies aren't
 * echoed back here (pager_ble_send only notifies BLE), but RFCAT ON's
 * own ESP_LOGW confirmation prints before logging is turned down, and
 * anything else can be confirmed with the matching STATUS command. */
static void serial_console_service(void)
{
#if RFCAT_ENABLE && BLE_ALLOW_RFCAT
    if (pager_rfcat_active())
        return; /* stdin belongs to the binary frame reader now */
#endif
    static char buf[BLE_CMD_MAX_LEN];
    static size_t len;
    uint8_t c;
    while (read(fileno(stdin), &c, 1) == 1) {
        if (c == '\n' || c == '\r') {
            if (len) {
                buf[len] = '\0';
                ble_handle_command(buf);
                len = 0;
            }
        } else if (len + 1 < sizeof(buf)) {
            buf[len++] = (char)c;
        }
    }
}

/* -------------------------------- main -------------------------------- */

void app_main(void)
{
    ESP_LOGI(TAG, "ESP32-H2 POCSAG pager receiver");
    /* The USB-Serial/JTAG console only *receives* once its driver is
     * installed and the VFS is switched to it; the default driver-less mode
     * is output-only, which silently broke the serial command console and
     * the rfcat bridge. */
    {
        usb_serial_jtag_driver_config_t usj = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
        usj.rx_buffer_size = 1024;
        usj.tx_buffer_size = 1024;
        if (usb_serial_jtag_driver_install(&usj) == ESP_OK)
            usb_serial_jtag_vfs_use_driver();
    }
    /* Non-blocking so serial_console_service()'s poll-every-loop read()
     * never stalls the main loop waiting for a byte that isn't coming. */
    {
        int fd = fileno(stdin);
        int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    /* Mount SPIFFS first — history, RF log, hunt and remote loads all read from it. */
    esp_vfs_spiffs_conf_t spiffs_conf = {
        .base_path = "/spiffs",
        .partition_label = NULL,
        .max_files = 10,
        .format_if_mount_failed = true,
    };
    esp_err_t spiffs_err = esp_vfs_spiffs_register(&spiffs_conf);
    if (spiffs_err != ESP_OK)
        ESP_LOGW(TAG, "SPIFFS mount failed: %s (continuing without it)",
                 esp_err_to_name(spiffs_err));

    history_storage_init();
#if RF_RAW_ENABLE && RF_LOG_ENABLE
    rf_log_load();
#endif
#if RF_HUNT_ENABLE && RF_PRINCETON_ENABLE
    rf_hunt_load();
#endif
#if RF_PRINCETON_ENABLE
    rf_remote_load();
#endif

    gpio_config_t gdo_cfg = {
        .pin_bit_mask = 1ULL << PIN_CC1101_GDO0,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&gdo_cfg));

    gpio_config_t oled_cs_cfg = {
        .pin_bit_mask = 1ULL << PIN_OLED_CS,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&oled_cs_cfg));
    gpio_set_level(PIN_OLED_CS, 1);

    setup_spi();
    pager_cc1101_bind(cc_dev);
    oled_init();
    ui_hardware_init();
#if BUZZER_ENABLE
    pager_buzzer_init();
#endif
    configure_light_sleep_wakeup();
    battery_adc_init();
    ui_screen = UI_LIVE;
    ui_render();

    pocsag_bch_init();
    radio_frequency_hz = cc1101_init(radio_frequency_hz);
    ui_render();

    start_sampler();

#if AUDIO_ENABLE
    pager_ble_set_audio_sink(ble_audio_sink);
#endif
    {   /* NAME / PIN set from the phone or the serial console survive reboots */
        char nm[BLE_NAME_MAX + 1]; size_t nl = sizeof(nm); uint32_t pin;
        if (history_nvs_ready && nvs_get_str(history_nvs, "ble_name", nm, &nl) == ESP_OK)
            pager_ble_set_name(nm);
        if (history_nvs_ready && nvs_get_u32(history_nvs, "ble_pin", &pin) == ESP_OK)
            pager_ble_set_pin(pin);
    }
    if (ble_enabled && pager_ble_start() != ESP_OK)
        ble_enabled = false;

#if RFCAT_ENABLE
    pager_rfcat_set_busy_check(radio_tool_busy);
    if (rfcat_wanted)
        pager_rfcat_start();
#endif

    TickType_t last_status = xTaskGetTickCount();
    TickType_t last_battery_read = last_status;
    int rssi_peak_dbm = -200;

    while (1) {
        {
            uint8_t raw = cc_read_status(0x34); /* RSSI */
            int dbm = (raw >= 128 ? (int)raw - 256 : (int)raw) / 2 - RSSI_OFFSET_DBM;
            if (dbm > rssi_peak_dbm)
                rssi_peak_dbm = dbm;
        }

        while (sample_rd != sample_wr) {
            uint32_t rd = sample_rd;
            uint8_t s = sample_buf[rd & SAMPLE_BUF_MASK];
            sample_rd = rd + 1;
            process_sample(s);
        }

        ble_service();
        serial_console_service();
#if RF_RAW_ENABLE && RF_LOG_ENABLE
        if (rf_log_active)
            rf_log_poll();
#endif
#if RF_HUNT_ENABLE && RF_PRINCETON_ENABLE && RF_RAW_ENABLE
        if (rf_hunt_active) {
            if (rf_hunt_end_tick && (int32_t)(xTaskGetTickCount() - rf_hunt_end_tick) >= 0) {
                rf_hunt_print_results();
                rf_hunt_active = false;
                rf_raw_end();
            } else {
                rf_hunt_poll();
            }
        }
#endif
#if SCRIPT_ENABLE
        if (sct.active)
            script_tick();
#endif
#if RF_BRUTE_ENABLE && RF_PRINCETON_ENABLE
        if (pager_brute_active()) {
            pager_brute_tick_t bt = pager_brute_tick();
            if (bt == PAGER_BRUTE_DONE)
                pager_ble_printf("BRUTE DONE, LAST=%06lX\n",
                                 (unsigned long)pager_brute_last_code());
        }
#endif
#if RFCAT_ENABLE
        pager_rfcat_service();
#endif
#if BUZZER_ENABLE
        pager_buzzer_tick();
#endif
#if AUDIO_ENABLE
        upload_service();
        {   /* jitter-buffer level for the phone's pacing, 4x a second */
            static TickType_t last_fill;
            if (pager_audio_streaming() && xTaskGetTickCount() - last_fill >= pdMS_TO_TICKS(250)) {
                last_fill = xTaskGetTickCount();
                pager_ble_printf("AUDIO FILL %lu UR%lu\n", (unsigned long)pager_audio_stream_fill_ms(),
                                 (unsigned long)pager_audio_stream_underruns());
            }
        }
        if (pager_audio_active() && !pager_audio_service()) {
            rf_raw_end();                    /* tune/file finished or time limit */
            pager_ble_set_fast(false);
            pager_ble_printf("AUDIO END %s\n", pager_audio_status());
        }
#endif
#if RF_RAW_ENABLE
        if (rf_stream_active) {
            size_t stream_n = 0;
            if (pager_ook_stream_poll(rf_stream_chunk, RF_STREAM_CHUNK_SIZE,
                                      &stream_n) && stream_n > 0) {
                ble_send_widths("RFS", rf_stream_chunk, stream_n);
                for (size_t si = 0; si < stream_n && rf_raw_count < RF_RAW_MAX_SAMPLES; si++)
                    rf_raw_widths[rf_raw_count++] = rf_stream_chunk[si];
#if RF_REC_ENABLE
                /* RFSTREAM + SAVE: file is open when user passed SAVE to RFSTREAM START */
                if (rf_rec_file) {
                    fwrite(rf_stream_chunk, 2U, stream_n, rf_rec_file);
                    rf_rec_count += (uint32_t)stream_n;
                }
#endif
            }
        }
#if RF_REC_ENABLE
        if (rf_rec_active && rf_rec_file) {
            size_t rec_n = 0;
            if (pager_ook_stream_poll(rf_stream_chunk, RF_STREAM_CHUNK_SIZE,
                                      &rec_n) && rec_n > 0) {
                fwrite(rf_stream_chunk, 2U, rec_n, rf_rec_file);
                rf_rec_count += (uint32_t)rec_n;
                /* Live-stream to phone for real-time preview and phone-side storage */
                if (pager_ble_authorized())
                    ble_send_widths("RFS", rf_stream_chunk, rec_n);
            }
        }
#endif
#endif
#if FA_BINS > 0
        if (rf_fa_active) {
            /* One full sweep: FA_BINS × (5 ms settle + RSSI read). */
            for (unsigned fa_b = 0; fa_b < FA_BINS; fa_b++) {
                int32_t offset = (int32_t)fa_b - (int32_t)(FA_BINS / 2U);
                uint32_t bin_f = (uint32_t)((int32_t)fa_center_hz +
                                            offset * (int32_t)fa_step_hz);
                if (bin_f >= 300000000UL && bin_f <= 500000000UL) {
                    cc_strobe(0x36);
                    cc1101_set_frequency(bin_f);
                    cc_strobe(0x34);
                    vTaskDelay(pdMS_TO_TICKS(5));
                    uint8_t raw = cc_read_status(0x34); /* RSSI */
                    int dbm = (raw >= 128 ? (int)raw - 256 : (int)raw) / 2 - RSSI_OFFSET_DBM;
                    fa_rssi[fa_b] = (int8_t)(dbm < -128 ? -128 : dbm > 127 ? 127 : dbm);
                } else {
                    fa_rssi[fa_b] = (int8_t)FA_RSSI_MIN;
                }
            }
            /* Restore listen frequency. */
            cc_strobe(0x36);
            cc1101_set_frequency(rf_fa_saved_freq);
            cc_strobe(0x34);
            if (ui_screen == UI_FA)
                ui_render();
            if (rf_fa_ble && pager_ble_authorized()) {
                for (unsigned fa_b = 0; fa_b < FA_BINS; fa_b++) {
                    int32_t off2 = (int32_t)fa_b - (int32_t)(FA_BINS / 2U);
                    uint32_t bf2 = (uint32_t)((int32_t)fa_center_hz +
                                              off2 * (int32_t)fa_step_hz);
                    pager_ble_printf("FA %lu %d\n",
                                     (unsigned long)bf2, (int)fa_rssi[fa_b]);
                }
                pager_ble_send("FA DONE\n");
            }
        }
#endif
        ui_poll_button();
        ui_update_alert();
        ui_update_display_flash();
        ui_idle_power_down();
        receiver_light_sleep_check();

        if (xTaskGetTickCount() - last_battery_read >= pdMS_TO_TICKS(BATTERY_READ_INTERVAL_MS)) {
            last_battery_read = xTaskGetTickCount();
            battery_adc_update();
        }

        if (xTaskGetTickCount() - last_status >= pdMS_TO_TICKS(STATUS_LOG_INTERVAL_MS)) {
            last_status = xTaskGetTickCount();
            unsigned edge_period_avg = edge_period_count
                ? edge_period_sum / edge_period_count : 0;
            ESP_LOGI(TAG,
                     "baud=%u samples=%lu dropped=%lu history=%u "
                     "GDO_edges=%lu period_samples=%lu..%lu avg=%u "
                     "in_window=%lu best_run=%u/12 rssi_peak=%d dBm marc=0x%02X",
                     (unsigned)current_baud,
                     (unsigned long)sample_wr,
                     (unsigned long)sample_drops,
                     history_count,
                     (unsigned long)observed_edges,
                     (unsigned long)(edge_period_count ? edge_period_min : 0),
                     (unsigned long)edge_period_max,
                     edge_period_avg,
                     (unsigned long)edges_in_window,
                     best_baud_run,
                     rssi_peak_dbm,
                     cc_read_status(0x35) & 0x1FU); /* MARCSTATE, 0x0D = RX */
            observed_edges = 0;
            edges_in_window = 0;
            best_baud_run = 0;
            rssi_peak_dbm = -200;
            edge_period_sum = 0;
            edge_period_min = UINT32_MAX;
            edge_period_max = 0;
            edge_period_count = 0;
        }

        vTaskDelay(1);
    }
}
