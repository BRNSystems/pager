/* CC1101 raw OOK/ASK capture and replay; called only from explicit BLE/menu actions. */
#include "pager_ook.h"

#include <string.h>

#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "pager_config.h"
#include "pager_cc1101.h"

#if RF_RAW_ENABLE

#define CC_MDMCFG2_OOK      0x30U   /* MOD_FORMAT=ASK/OOK, no Manchester, no sync word */
#define CC_PATABLE_BURST    0x7EU

static esp_err_t spi_write(spi_device_handle_t radio, uint8_t addr, uint8_t val)
{
    uint8_t bytes[2] = {addr, val};
    spi_transaction_t t = {.length = sizeof(bytes) * 8U, .tx_buffer = bytes};
    return spi_device_polling_transmit(radio, &t);
}

static esp_err_t spi_strobe(spi_device_handle_t radio, uint8_t cmd)
{
    spi_transaction_t t = {.length = 8, .tx_buffer = &cmd};
    return spi_device_polling_transmit(radio, &t);
}

static esp_err_t spi_read(spi_device_handle_t radio, uint8_t addr, uint8_t *val)
{
    uint8_t tx[2] = {(uint8_t)(addr | 0x80U), 0};
    uint8_t rx[2] = {0};
    spi_transaction_t t = {.length = sizeof(tx) * 8U, .tx_buffer = tx, .rx_buffer = rx};
    esp_err_t err = spi_device_polling_transmit(radio, &t);
    *val = rx[1];
    return err;
}

static esp_err_t pa_table_write(spi_device_handle_t radio, uint8_t off, uint8_t on)
{
    uint8_t bytes[3] = {CC_PATABLE_BURST, off, on};
    spi_transaction_t t = {.length = sizeof(bytes) * 8U, .tx_buffer = bytes};
    return spi_device_polling_transmit(radio, &t);
}

typedef struct {
    uint8_t freq2, freq1, freq0, mdmcfg2, mdmcfg4, agcctrl2;
} cc_saved_regs_t;

static esp_err_t save_regs(spi_device_handle_t radio, cc_saved_regs_t *saved)
{
    esp_err_t err = spi_read(radio, 0x0D, &saved->freq2);
    if (err == ESP_OK) err = spi_read(radio, 0x0E, &saved->freq1);
    if (err == ESP_OK) err = spi_read(radio, 0x0F, &saved->freq0);
    if (err == ESP_OK) err = spi_read(radio, 0x12, &saved->mdmcfg2);
    if (err == ESP_OK) err = spi_read(radio, 0x10, &saved->mdmcfg4);
    if (err == ESP_OK) err = spi_read(radio, 0x1B, &saved->agcctrl2);
    return err;
}

static esp_err_t apply_frequency(spi_device_handle_t radio, uint32_t frequency_hz)
{
    uint64_t numerator = ((uint64_t)frequency_hz << 16) + (CC1101_XTAL_HZ / 2U);
    uint32_t word = (uint32_t)(numerator / CC1101_XTAL_HZ);
    esp_err_t err = spi_write(radio, 0x0D, (uint8_t)(word >> 16));
    if (err == ESP_OK) err = spi_write(radio, 0x0E, (uint8_t)(word >> 8));
    if (err == ESP_OK) err = spi_write(radio, 0x0F, (uint8_t)word);
    return err;
}

/* Restore the CC1101 to the async 2-FSK POCSAG receiver configuration. */
static void restore_rx(spi_device_handle_t radio, gpio_num_t data_gpio,
                       const cc_saved_regs_t *saved)
{
    gpio_set_direction(data_gpio, GPIO_MODE_INPUT);
    spi_strobe(radio, 0x36);  /* SIDLE */
    spi_write(radio, 0x10, saved->mdmcfg4);  /* restore BW + data-rate exponent */
    spi_write(radio, 0x12, saved->mdmcfg2);
    spi_write(radio, 0x1B, saved->agcctrl2);  /* restore AGC */
    spi_write(radio, 0x0D, saved->freq2);
    spi_write(radio, 0x0E, saved->freq1);
    spi_write(radio, 0x0F, saved->freq0);
    spi_write(radio, 0x02, 0x0D); /* GDO0: asynchronous data */
    spi_strobe(radio, 0x33);  /* SCAL */
    vTaskDelay(pdMS_TO_TICKS(5));
    spi_strobe(radio, 0x3A);  /* SFRX */
    spi_strobe(radio, 0x34);  /* SRX */
}

/* Apply OOK-optimised CC1101 settings: Flipper OOK650 BW, max AGC sensitivity. */
static void apply_ook_settings(spi_device_handle_t radio)
{
    spi_write(radio, 0x10, 0x17);  /* MDMCFG4: 650 kHz BW (Flipper OOK650 bandwidth) */
    spi_write(radio, 0x12, CC_MDMCFG2_OOK);
    /* AGCCTRL2 = 0x07: no DVGA attenuation limit, max LNA gain, 42 dB amplitude
     * target — maximum OOK sensitivity, same as Flipper's OOK preset. */
    spi_write(radio, 0x1B, 0x07);
}

/* -------------------------------- capture -------------------------------- */

static volatile uint32_t *cap_widths32;  /* microsecond deltas, written by the ISR */
static volatile size_t cap_count;
static volatile size_t cap_max;
static volatile int64_t cap_last_edge_us;

static void IRAM_ATTR capture_isr(void *arg)
{
    gpio_num_t pin = (gpio_num_t)(intptr_t)arg;
    int64_t now = esp_timer_get_time();
    (void)pin;
    if (cap_count < cap_max) {
        int64_t delta = now - cap_last_edge_us;
        cap_widths32[cap_count++] = delta > 0 ? (uint32_t)delta : 0U;
    }
    cap_last_edge_us = now;
}

esp_err_t pager_ook_capture(spi_device_handle_t radio, gpio_num_t data_gpio,
                            uint32_t freq_hz, uint32_t duration_ms,
                            uint16_t *out_widths_us, size_t max_widths,
                            size_t *out_count)
{
    if (!radio || !out_widths_us || !out_count || max_widths == 0U)
        return ESP_ERR_INVALID_ARG;
    *out_count = 0;

    cc_saved_regs_t saved;
    esp_err_t err = save_regs(radio, &saved);
    if (err != ESP_OK)
        return err;

    uint32_t *widths32 = malloc(max_widths * sizeof(uint32_t));
    if (!widths32)
        return ESP_ERR_NO_MEM;

    spi_strobe(radio, 0x36); /* SIDLE */
    if (freq_hz)
        apply_frequency(radio, freq_hz);
    apply_ook_settings(radio);
    spi_write(radio, 0x02, 0x0D); /* GDO0: asynchronous data */
    spi_strobe(radio, 0x33); /* SCAL */
    vTaskDelay(pdMS_TO_TICKS(5));
    spi_strobe(radio, 0x3A); /* SFRX */
    spi_strobe(radio, 0x34); /* SRX */
    gpio_set_direction(data_gpio, GPIO_MODE_INPUT);

    esp_err_t isr_err = gpio_install_isr_service(0);
    bool isr_service_new = (isr_err == ESP_OK);
    if (isr_err != ESP_OK && isr_err != ESP_ERR_INVALID_STATE) {
        free(widths32);
        restore_rx(radio, data_gpio, &saved);
        return isr_err;
    }

    gpio_set_intr_type(data_gpio, GPIO_INTR_ANYEDGE);
    cap_widths32 = widths32;
    cap_count = 0;
    cap_max = max_widths;
    cap_last_edge_us = esp_timer_get_time();
    int initial_level = gpio_get_level(data_gpio);
    gpio_isr_handler_add(data_gpio, capture_isr, (void *)(intptr_t)data_gpio);

    vTaskDelay(pdMS_TO_TICKS(duration_ms));

    gpio_isr_handler_remove(data_gpio);
    gpio_set_intr_type(data_gpio, GPIO_INTR_DISABLE);
    if (isr_service_new)
        gpio_uninstall_isr_service();

    /* widths32[0] is the time from capture start to the first edge. If the
     * line was idle-low that is a gap, not carrier; drop it so index 0 is
     * "carrier on", which is what pager_ook_transmit() expects on replay. */
    size_t first = (initial_level == 0 && cap_count > 0) ? 1U : 0U;
    size_t count = cap_count - first;
    for (size_t i = 0; i < count; i++) {
        uint32_t w = widths32[i + first];
        out_widths_us[i] = w > 0xFFFFU ? 0xFFFFU : (uint16_t)w;
    }
    *out_count = count;
    free(widths32);

    restore_rx(radio, data_gpio, &saved);
    return ESP_OK;
}

/* ------------------------------- transmit --------------------------------- */

static int64_t tx_start_us;

static void ook_pulse(gpio_num_t pin, bool on, uint32_t width_us, int64_t *due_us)
{
    gpio_set_level(pin, on ? 1 : 0);
    *due_us += (int64_t)width_us;
    while (esp_timer_get_time() < *due_us) {
    }
}

esp_err_t pager_ook_transmit(spi_device_handle_t radio, gpio_num_t data_gpio,
                             uint32_t freq_hz, const uint16_t *widths_us,
                             size_t count)
{
    if (!radio || !widths_us || count == 0U)
        return ESP_ERR_INVALID_ARG;

    cc_saved_regs_t saved;
    esp_err_t err = save_regs(radio, &saved);
    if (err != ESP_OK)
        return err;

    /* FREND0 resets to 0x10 (PA_POWER=0): ASK/OOK would then only ever use
     * PATABLE[0], which is the "off" entry, so nothing was transmitted.
     * PA_POWER=1 makes OOK send PATABLE[0] for 0 and PATABLE[1] for 1. */
    uint8_t saved_frend0 = 0x10;
    spi_read(radio, 0x22, &saved_frend0);

    spi_strobe(radio, 0x36); /* SIDLE */
    if (freq_hz)
        apply_frequency(radio, freq_hz);
    spi_write(radio, 0x12, CC_MDMCFG2_OOK);
    spi_write(radio, 0x22, 0x11); /* FREND0: PA_POWER = 1 */
    spi_write(radio, 0x02, 0x2E); /* GDO0: high-Z -- the ESP drives it as async TX data.
                                   * 0x0E is carrier-sense OUTPUT and would fight the ESP pin. */
    pa_table_write(radio, 0x00, pager_txpower_pa_byte(freq_hz)); /* PATABLE[0]=off, [1]=on (global power) */
    gpio_set_direction(data_gpio, GPIO_MODE_OUTPUT);
    gpio_set_level(data_gpio, 0);
    spi_strobe(radio, 0x33); /* SCAL */
    vTaskDelay(pdMS_TO_TICKS(5));
    spi_strobe(radio, 0x35); /* STX */

    /* STX returns before the PLL has settled (auto-calibration on the
     * IDLE->TX transition takes ~0.7 ms). Starting the pulse train
     * immediately would clip the first pulses, so wait for MARCSTATE=TX. */
    {
        int64_t settle_deadline = esp_timer_get_time() + 5000;
        uint8_t marc = 0;
        do {
            uint8_t tx[2] = {(uint8_t)(0x35U | 0xC0U), 0}; /* status reg: burst+read */
            uint8_t rx[2] = {0};
            spi_transaction_t t = {.length = 16, .tx_buffer = tx, .rx_buffer = rx};
            spi_device_polling_transmit(radio, &t);
            marc = rx[1] & 0x1FU;
        } while (marc != 0x13U && esp_timer_get_time() < settle_deadline);
    }

    tx_start_us = esp_timer_get_time();
    int64_t due = tx_start_us;
    for (size_t i = 0; i < count; i++)
        ook_pulse(data_gpio, (i & 1U) == 0U, widths_us[i], &due);
    gpio_set_level(data_gpio, 0);

    spi_strobe(radio, 0x36); /* SIDLE before touching FREND0 */
    spi_write(radio, 0x22, saved_frend0);
    restore_rx(radio, data_gpio, &saved);
    return ESP_OK;
}

/* ----------------------------- streaming ---------------------------------- */

#define STREAM_BUF_SIZE RF_STREAM_BUF_SAMPLES

static volatile uint32_t stream_ring[STREAM_BUF_SIZE];
static volatile size_t stream_wr, stream_rd;
static volatile bool stream_running;
static volatile int64_t stream_last_edge_us;
static cc_saved_regs_t stream_saved;
static gpio_num_t stream_gpio;
static bool stream_isr_service_owned;

static void IRAM_ATTR stream_isr(void *arg)
{
    (void)arg;
    int64_t now = esp_timer_get_time();
    size_t wr = stream_wr;
    size_t next_wr = (wr + 1U) % STREAM_BUF_SIZE;
    if (next_wr != stream_rd) {
        int64_t delta = now - stream_last_edge_us;
        stream_ring[wr] = delta > 0 ? (uint32_t)delta : 0U;
        stream_wr = next_wr;
    }
    stream_last_edge_us = now;
}

esp_err_t pager_ook_stream_start(spi_device_handle_t radio, gpio_num_t data_gpio,
                                  uint32_t freq_hz)
{
    if (!radio)
        return ESP_ERR_INVALID_ARG;

    esp_err_t err = save_regs(radio, &stream_saved);
    if (err != ESP_OK)
        return err;

    spi_strobe(radio, 0x36);
    if (freq_hz)
        apply_frequency(radio, freq_hz);
    apply_ook_settings(radio);
    spi_write(radio, 0x02, 0x0D);
    spi_strobe(radio, 0x33);
    vTaskDelay(pdMS_TO_TICKS(5));
    spi_strobe(radio, 0x3A);
    spi_strobe(radio, 0x34);
    gpio_set_direction(data_gpio, GPIO_MODE_INPUT);

    esp_err_t isr_err = gpio_install_isr_service(0);
    stream_isr_service_owned = (isr_err == ESP_OK);
    if (isr_err != ESP_OK && isr_err != ESP_ERR_INVALID_STATE) {
        restore_rx(radio, data_gpio, &stream_saved);
        return isr_err;
    }

    stream_gpio = data_gpio;
    stream_wr = 0;
    stream_rd = 0;
    stream_last_edge_us = esp_timer_get_time();
    stream_running = true;
    gpio_set_intr_type(data_gpio, GPIO_INTR_ANYEDGE);
    gpio_isr_handler_add(data_gpio, stream_isr, NULL);
    return ESP_OK;
}

bool pager_ook_stream_poll(uint16_t *out_widths_us, size_t max_widths,
                            size_t *out_count)
{
    *out_count = 0;
    if (!stream_running)
        return false;
    while (*out_count < max_widths) {
        size_t rd = stream_rd;
        if (rd == stream_wr)
            break;
        uint32_t v = stream_ring[rd];
        out_widths_us[(*out_count)++] = v > 0xFFFFU ? 0xFFFFU : (uint16_t)v;
        stream_rd = (rd + 1U) % STREAM_BUF_SIZE;
    }
    return true;
}

void pager_ook_stream_stop(spi_device_handle_t radio, gpio_num_t data_gpio)
{
    stream_running = false;
    gpio_isr_handler_remove(data_gpio);
    gpio_set_intr_type(data_gpio, GPIO_INTR_DISABLE);
    if (stream_isr_service_owned)
        gpio_uninstall_isr_service();
    restore_rx(radio, data_gpio, &stream_saved);
}

#else /* !RF_RAW_ENABLE */

esp_err_t pager_ook_capture(spi_device_handle_t radio, gpio_num_t data_gpio,
                            uint32_t freq_hz, uint32_t duration_ms,
                            uint16_t *out_widths_us, size_t max_widths,
                            size_t *out_count)
{
    (void)radio; (void)data_gpio; (void)freq_hz; (void)duration_ms;
    (void)out_widths_us; (void)max_widths;
    if (out_count) *out_count = 0;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t pager_ook_transmit(spi_device_handle_t radio, gpio_num_t data_gpio,
                             uint32_t freq_hz, const uint16_t *widths_us,
                             size_t count)
{
    (void)radio; (void)data_gpio; (void)freq_hz; (void)widths_us; (void)count;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t pager_ook_stream_start(spi_device_handle_t radio, gpio_num_t data_gpio,
                                  uint32_t freq_hz)
{
    (void)radio; (void)data_gpio; (void)freq_hz;
    return ESP_ERR_NOT_SUPPORTED;
}

bool pager_ook_stream_poll(uint16_t *out_widths_us, size_t max_widths,
                            size_t *out_count)
{
    (void)out_widths_us; (void)max_widths;
    if (out_count) *out_count = 0;
    return false;
}

void pager_ook_stream_stop(spi_device_handle_t radio, gpio_num_t data_gpio)
{
    (void)radio; (void)data_gpio;
}

#endif
