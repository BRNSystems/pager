#include "pager_cc1101.h"
#include <strings.h>
#include <stdlib.h>
#include "pager_config.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_log.h"

static const char *TAG = "cc1101";

static spi_device_handle_t s_dev;

void pager_cc1101_bind(spi_device_handle_t dev)
{
    s_dev = dev;
}

/* Minimal local SPI helpers, deliberately not shared with main.c's OLED
 * transfers: keeps this module a self-contained CC1101 driver. */
static esp_err_t spi_tx(const uint8_t *data, size_t len)
{
    spi_transaction_t t = { .length = len * 8, .tx_buffer = data };
    return spi_device_polling_transmit(s_dev, &t);
}

static esp_err_t spi_txrx(const uint8_t *tx, uint8_t *rx, size_t len)
{
    spi_transaction_t t = { .length = len * 8, .tx_buffer = tx, .rx_buffer = rx };
    return spi_device_polling_transmit(s_dev, &t);
}

void cc_write(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    ESP_ERROR_CHECK(spi_tx(b, sizeof(b)));
}

uint8_t cc_read_status(uint8_t reg)
{
    uint8_t tx[2] = { (uint8_t)(reg | 0xC0), 0 };
    uint8_t rx[2] = { 0 };
    ESP_ERROR_CHECK(spi_txrx(tx, rx, sizeof(tx)));
    return rx[1];
}

void cc_strobe(uint8_t cmd)
{
    ESP_ERROR_CHECK(spi_tx(&cmd, 1));
}

uint8_t pager_cc1101_read_reg(uint8_t addr)
{
    uint8_t tx[2] = { (uint8_t)(addr | 0x80), 0 };
    uint8_t rx[2] = { 0 };
    ESP_ERROR_CHECK(spi_txrx(tx, rx, sizeof(tx)));
    return rx[1];
}

void pager_cc1101_write_reg(uint8_t addr, uint8_t val)
{
    cc_write((uint8_t)(addr & 0x3FU), val);
}

/* Burst access MUST be one SPI transaction: every polling_transmit raises
 * CSn afterwards, which ends a CC1101 burst. The old header-then-data split
 * made the chip read the first data byte as a new address byte, e.g. a
 * PATABLE write of {0x0E,...} (-20 dBm) became "FREQ1 = 0x00" and moved the
 * carrier by MHz; FIFO bursts (RFPKT) and rfcat PATABLE writes were hit too. */
#define CC_BURST_MAX 64U

void pager_cc1101_read_burst(uint8_t addr, uint8_t *buf, size_t len)
{
    while (len) {
        size_t n = len > CC_BURST_MAX ? CC_BURST_MAX : len;
        uint8_t tx[CC_BURST_MAX + 1] = { (uint8_t)(addr | 0xC0) };  /* read + burst */
        uint8_t rx[CC_BURST_MAX + 1];
        ESP_ERROR_CHECK(spi_txrx(tx, rx, n + 1U));
        memcpy(buf, rx + 1, n);
        buf += n; len -= n;
    }
}

void pager_cc1101_write_burst(uint8_t addr, const uint8_t *buf, size_t len)
{
    do {
        size_t n = len > CC_BURST_MAX ? CC_BURST_MAX : len;
        uint8_t tx[CC_BURST_MAX + 1];
        tx[0] = (uint8_t)(addr | 0x40);                          /* write + burst */
        if (n) memcpy(tx + 1, buf, n);
        ESP_ERROR_CHECK(spi_tx(tx, n + 1U));
        buf += n; len -= n;
    } while (len);
}

int pager_cc1101_rssi_dbm(void)
{
    uint8_t raw = cc_read_status(CC1101_REG_RSSI);
    return (raw >= 128 ? (int)raw - 256 : (int)raw) / 2 - RSSI_OFFSET_DBM;
}

void pager_cc1101_set_patable(const uint8_t table[8])
{
    pager_cc1101_write_burst(CC1101_REG_PATABLE, table, 8);
}

static const uint8_t k_pa_table[4][PAGER_TXPWR_COUNT] = {
    { 0x12, 0x0D, 0x1C, 0x34, 0x51, 0x85, 0xCB, 0xC2 },   /* 315 MHz */
    { 0x12, 0x0E, 0x1D, 0x34, 0x60, 0x84, 0xC8, 0xC0 },   /* 433 MHz */
    { 0x03, 0x0F, 0x1E, 0x27, 0x50, 0x81, 0xCB, 0xC2 },   /* 868 MHz */
    { 0x03, 0x0E, 0x1E, 0x27, 0x8E, 0xCD, 0xC7, 0xC0 },   /* 915 MHz */
};
static const int8_t k_pa_dbm[PAGER_TXPWR_COUNT] = { -30, -20, -15, -10, 0, 5, 7, 10 };
static const char *const k_pa_names[PAGER_TXPWR_COUNT] = {
    "-30DBM", "-20DBM", "-15DBM", "-10DBM", "0DBM", "+5DBM", "+7DBM", "+10DBM" };
static pager_txpower_t s_txpower = PAGER_TXPWR_P10;   /* old fixed TX_PATABLE_VALUE */
static uint32_t s_last_freq_hz = 433920000UL;

static uint8_t s_txpower_raw;
void pager_txpower_set(pager_txpower_t p) { if (p < PAGER_TXPWR_COUNT) { s_txpower = p; s_txpower_raw = 0; } }
void pager_txpower_set_raw(uint8_t pa) { s_txpower_raw = pa; }
uint8_t pager_txpower_raw(void) { return s_txpower_raw; }
pager_txpower_t pager_txpower_get(void) { return s_txpower; }
int pager_txpower_dbm(pager_txpower_t p) { return p < PAGER_TXPWR_COUNT ? k_pa_dbm[p] : 0; }
const char *pager_txpower_name(pager_txpower_t p) { return p < PAGER_TXPWR_COUNT ? k_pa_names[p] : "?"; }

pager_txpower_t pager_txpower_parse(const char *s)
{
    if (!s || !*s) return PAGER_TXPWR_COUNT;
    if (!strcasecmp(s, "LOW")) return PAGER_TXPWR_M10;
    if (!strcasecmp(s, "MID")) return PAGER_TXPWR_0;
    if (!strcasecmp(s, "HIGH") || !strcasecmp(s, "MAX")) return PAGER_TXPWR_P10;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || (*end && strncasecmp(end, "DBM", 3) && strncasecmp(end, " DBM", 4)))
        return PAGER_TXPWR_COUNT;
    for (unsigned i = 0; i < PAGER_TXPWR_COUNT; i++)
        if (k_pa_dbm[i] == v) return (pager_txpower_t)i;
    return PAGER_TXPWR_COUNT;
}

uint8_t pager_txpower_pa_byte(uint32_t freq_hz)
{
    if (s_txpower_raw) return s_txpower_raw;
    uint32_t f = freq_hz ? freq_hz : s_last_freq_hz;
    unsigned band = f < 400000000UL ? 0U : f < 600000000UL ? 1U : f < 890000000UL ? 2U : 3U;
    return k_pa_table[band][s_txpower];
}

uint32_t cc1101_set_frequency(uint32_t frequency_hz)
{
    s_last_freq_hz = frequency_hz;
    uint64_t numerator = ((uint64_t)frequency_hz << 16) +
                         (CC1101_XTAL_HZ / 2U);
    uint32_t word = (uint32_t)(numerator / CC1101_XTAL_HZ);

    cc_write(0x0D, (uint8_t)(word >> 16));
    cc_write(0x0E, (uint8_t)(word >> 8));
    cc_write(0x0F, (uint8_t)word);

    return (uint32_t)(((uint64_t)word * CC1101_XTAL_HZ + 32768U) >> 16);
}

uint32_t cc1101_init(uint32_t start_freq_hz)
{
    ESP_LOGI(TAG, "Resetting CC1101");
    cc_strobe(CC1101_STROBE_SRES);
    vTaskDelay(pdMS_TO_TICKS(10));

    /*
     * Async serial output on GDO0. Packet engine is bypassed.
     * MDMCFG4/3 select a wide receiver bandwidth and a 1200-baud
     * modem rate; software validates the POCSAG preamble rate.
     */
    const uint8_t regs[][2] = {
        {0x00, 0x0D},                 /* IOCFG2 */
        {0x01, 0x2E},                 /* IOCFG1 */
        {0x02, 0x0D},                 /* IOCFG0: async data */
        {0x06, 0xFF},                 /* PKTLEN */
        {0x07, 0x04},                 /* PKTCTRL1 */
        {0x08, 0x32},                 /* PKTCTRL0: async serial */
        {0x0B, 0x06},                 /* FSCTRL1 */
        {0x0C, 0x00},                 /* FSCTRL0 */
        {0x10, CC1101_MDMCFG4},        /* MDMCFG4: 1200 baud, wide channel BW */
        {0x11, CC1101_MDMCFG3},        /* MDMCFG3 */
        {0x12, 0x00},                 /* MDMCFG2: 2-FSK */
        {0x13, 0x22},                 /* MDMCFG1 */
        {0x14, 0xF8},                 /* MDMCFG0 */
        {0x15, CC1101_DEVIATN},        /* DEVIATN */
        {0x18, 0x18},                 /* MCSM0 */
        {0x19, 0x16},                 /* FOCCFG */
        {0x1A, 0x6C},                 /* BSCFG */
        {0x1B, 0x43},                 /* AGCCTRL2 */
        {0x1C, 0x40},                 /* AGCCTRL1 */
        {0x1D, 0x91},                 /* AGCCTRL0 */
    };

    for (size_t i = 0; i < sizeof(regs) / sizeof(regs[0]); i++)
        cc_write(regs[i][0], regs[i][1]);

    uint32_t actual_hz = cc1101_set_frequency(start_freq_hz);
    ESP_LOGI(TAG, "RF target=%lu Hz, actual=%lu Hz, crystal=%lu Hz",
             (unsigned long)start_freq_hz,
             (unsigned long)actual_hz,
             (unsigned long)CC1101_XTAL_HZ);

    cc_strobe(CC1101_STROBE_SCAL);
    vTaskDelay(pdMS_TO_TICKS(5));
    cc_strobe(CC1101_STROBE_SFRX);
    cc_strobe(CC1101_STROBE_SRX);

    ESP_LOGI(TAG, "CC1101 PARTNUM=0x%02X VERSION=0x%02X",
             cc_read_status(CC1101_REG_PARTNUM), cc_read_status(CC1101_REG_VERSION));

    return actual_hz;
}

uint32_t cc1101_retune(uint32_t frequency_hz)
{
    cc_strobe(CC1101_STROBE_SIDLE);
    cc_strobe(CC1101_STROBE_SFRX);
    uint32_t actual_hz = cc1101_set_frequency(frequency_hz);
    cc_strobe(CC1101_STROBE_SCAL);
    vTaskDelay(pdMS_TO_TICKS(5));
    cc_strobe(CC1101_STROBE_SRX);
    ESP_LOGI(TAG, "Receiver tuned to %lu Hz", (unsigned long)actual_hz);
    return actual_hz;
}

/* CC1101 register presets for different modulation modes. */
typedef struct {
    const char *name;
    uint8_t mdmcfg4; /* BW + DRATE_E */
    uint8_t mdmcfg3; /* DRATE_M */
    uint8_t mdmcfg2; /* modulation / sync */
    uint8_t deviatn;
    uint8_t pktctrl0; /* 0x32=async, 0x00=packet */
} cc_preset_t;
static const cc_preset_t cc_presets[] = {
    {"OOK650",  0x17, 0x32, 0x30, 0x00, 0x32},  /* OOK 650 kHz BW (Flipper OOK650) */
    {"OOK270",  0x67, 0x32, 0x30, 0x00, 0x32},  /* OOK 270 kHz BW (Flipper OOK270) */
    {"FSK9K6",  0x27, 0xCA, 0x02, 0x15, 0x32},  /* 2-FSK 9600 baud async */
    {"FSK2K4",  0x96, 0x83, 0x02, 0x15, 0x32},  /* 2-FSK 2400 baud async */
    {"GFSK9K9", 0xC8, 0x93, 0x12, 0x34, 0x32},  /* Gaussian FSK 9.99 kbps (sensors, Oregon v3) */
    {"POCSAG",  CC1101_MDMCFG4, CC1101_MDMCFG3, 0x00, CC1101_DEVIATN, 0x32},
};
#define CC_PRESET_COUNT (sizeof(cc_presets) / sizeof(cc_presets[0]))

unsigned cc1101_preset_count(void)
{
    return (unsigned)CC_PRESET_COUNT;
}

const char *cc1101_preset_name(unsigned idx)
{
    return idx < CC_PRESET_COUNT ? cc_presets[idx].name : NULL;
}

void cc1101_apply_preset(unsigned idx)
{
    if (idx >= CC_PRESET_COUNT)
        return;
    const cc_preset_t *p = &cc_presets[idx];
    cc_strobe(CC1101_STROBE_SIDLE);
    cc_write(0x08, p->pktctrl0);
    cc_write(0x10, p->mdmcfg4);
    cc_write(0x11, p->mdmcfg3);
    cc_write(0x12, p->mdmcfg2);
    cc_write(0x15, p->deviatn);
    cc_strobe(CC1101_STROBE_SCAL);
    vTaskDelay(pdMS_TO_TICKS(5));
    cc_strobe(CC1101_STROBE_SRX);
    ESP_LOGI(TAG, "CC1101 preset applied: %s", p->name);
}

/* ---- Generic modulation/datarate/bandwidth config (packet mode, rfcat) ---- */

/* CHANBW = fxosc / (8 * (4+CHANBW_M) * 2^CHANBW_E); pick the (E,M) pair
 * giving a bandwidth closest to (and not narrower than) the request. */
static void pick_chanbw(uint32_t want_hz, uint8_t *e_out, uint8_t *m_out)
{
    uint8_t best_e = 0, best_m = 0;
    uint32_t best_bw = 0;
    uint32_t best_diff = 0xFFFFFFFFU;
    for (uint8_t e = 0; e < 4; e++) {
        for (uint8_t m = 0; m < 4; m++) {
            uint32_t div = 8UL * (4UL + m) * (1UL << e);
            uint32_t bw = (uint32_t)(((uint64_t)CC1101_XTAL_HZ) / div);
            uint32_t diff = (bw > want_hz) ? (bw - want_hz) : (want_hz - bw);
            if (diff < best_diff) {
                best_diff = diff;
                best_e = e; best_m = m; best_bw = bw;
            }
        }
    }
    (void)best_bw;
    *e_out = best_e;
    *m_out = best_m;
}

/* DRATE = (256+DRATE_M) * 2^DRATE_E * fxosc / 2^28 */
static void pick_drate(uint32_t want_hz, uint8_t *e_out, uint8_t *m_out)
{
    uint8_t best_e = 0, best_m = 0;
    uint32_t best_diff = 0xFFFFFFFFU;
    for (uint8_t e = 0; e < 16; e++) {
        double m_f = ((double)want_hz * 268435456.0 /
                      ((double)CC1101_XTAL_HZ * (double)(1UL << e))) - 256.0;
        if (m_f < 0.0 || m_f > 255.0)
            continue;
        uint8_t m = (uint8_t)(m_f + 0.5);
        double rate = (256.0 + m) * (double)(1UL << e) *
                      (double)CC1101_XTAL_HZ / 268435456.0;
        uint32_t diff = (uint32_t)(rate > want_hz ? rate - want_hz : want_hz - rate);
        if (diff < best_diff) {
            best_diff = diff;
            best_e = e; best_m = m;
        }
    }
    *e_out = best_e;
    *m_out = best_m;
}

/* DEVIATION = (fxosc/2^17) * (8+DEVIATION_M) * 2^DEVIATION_E */
static void pick_deviation(uint32_t want_hz, uint8_t *e_out, uint8_t *m_out)
{
    uint8_t best_e = 0, best_m = 0;
    uint32_t best_diff = 0xFFFFFFFFU;
    for (uint8_t e = 0; e < 8; e++) {
        for (uint8_t m = 0; m < 8; m++) {
            double dev = ((double)CC1101_XTAL_HZ / 131072.0) *
                         (8.0 + m) * (double)(1UL << e);
            uint32_t diff = (uint32_t)(dev > want_hz ? dev - want_hz : want_hz - dev);
            if (diff < best_diff) {
                best_diff = diff;
                best_e = e; best_m = m;
            }
        }
    }
    *e_out = best_e;
    *m_out = best_m;
}

void cc1101_configure_modem(cc1101_modulation_t mod, uint32_t drate_hz,
                             uint32_t chanbw_hz, uint32_t deviation_hz)
{
    if (!drate_hz) drate_hz = 100000U;
    if (!chanbw_hz) chanbw_hz = 200000U;

    uint8_t bw_e, bw_m, dr_e, dr_m, dev_e, dev_m;
    pick_chanbw(chanbw_hz, &bw_e, &bw_m);
    pick_drate(drate_hz, &dr_e, &dr_m);
    pick_deviation(deviation_hz ? deviation_hz : 47000U, &dev_e, &dev_m);

    uint8_t mdmcfg4 = (uint8_t)((bw_e << 6) | (bw_m << 4) | dr_e);
    uint8_t mdmcfg2 = (uint8_t)((mod & 0x07U) << 4); /* sync mode bits left at 0 */

    cc_strobe(CC1101_STROBE_SIDLE);
    cc_write(0x10, mdmcfg4);
    cc_write(0x11, dr_m);
    cc_write(0x12, mdmcfg2);
    if (mod != CC1101_MOD_ASK_OOK)
        cc_write(0x15, (uint8_t)((dev_e << 4) | dev_m));
    cc_strobe(CC1101_STROBE_SCAL);
    vTaskDelay(pdMS_TO_TICKS(5));
}
