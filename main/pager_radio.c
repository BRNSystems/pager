#include "pager_radio.h"
#include "pager_cc1101.h"
#include "pager_config.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "pager_radio";
static pager_radio_packet_cfg_t s_cfg;

void pager_radio_packet_configure(const pager_radio_packet_cfg_t *cfg)
{
    s_cfg = *cfg;

    cc_strobe(CC1101_STROBE_SIDLE);
    cc_strobe(CC1101_STROBE_SFRX);
    cc_strobe(CC1101_STROBE_SFTX);

    if (cfg->freq_hz)
        cc1101_set_frequency(cfg->freq_hz);

    cc1101_configure_modem(cfg->modulation, cfg->drate_hz, cfg->chanbw_hz,
                           cfg->deviation_hz);

    /* MDMCFG2: MOD_FORMAT already set by cc1101_configure_modem; OR in the
     * sync-word mode bits (bits 2:0). 3 = 16/16 sync bits checked, 0 = no
     * preamble/sync search. */
    uint8_t mdmcfg2 = pager_cc1101_read_reg(0x12);
    mdmcfg2 = (uint8_t)((mdmcfg2 & 0xF8U) | (cfg->use_sync ? 0x03U : 0x00U));
    cc_write(0x12, mdmcfg2);

    if (cfg->use_sync) {
        cc_write(0x04, (uint8_t)(cfg->sync_word >> 8));   /* SYNC1 */
        cc_write(0x05, (uint8_t)(cfg->sync_word & 0xFFU)); /* SYNC0 */
    }

    cc_write(0x06, cfg->packet_len ? cfg->packet_len : 0xFFU); /* PKTLEN */

    uint8_t pktctrl0 = (uint8_t)(cfg->fixed_length ? 0x00U : 0x01U); /* LENGTH_CONFIG */
    if (cfg->use_crc)
        pktctrl0 |= 0x04U; /* CRC_EN */
    cc_write(0x08, pktctrl0);

    /* PKTCTRL1: APPEND_STATUS (RSSI+LQI/CRC_OK byte pair) always on so RX
     * callers get a signal-quality readout; CRC auto-flush on bad CRC. */
    cc_write(0x07, cfg->use_crc ? 0x0CU : 0x04U);

    cc_strobe(CC1101_STROBE_SCAL);
    vTaskDelay(pdMS_TO_TICKS(5));
}

bool pager_radio_packet_tx(const uint8_t *data, uint8_t len, uint32_t timeout_ms)
{
    if (!data && len)
        return false;
    if (len > 61U) /* 64-byte FIFO minus length prefix minus headroom */
        return false;

    cc_strobe(CC1101_STROBE_SIDLE);
    cc_strobe(CC1101_STROBE_SFTX);

    if (!s_cfg.fixed_length) {
        uint8_t len_byte = len;
        pager_cc1101_write_burst(CC1101_REG_FIFO, &len_byte, 1);
    }
    if (len)
        pager_cc1101_write_burst(CC1101_REG_FIFO, data, len);

    /* Global TX power. OOK needs PATABLE[0]=off/[1]=on with PA_POWER=1. */
    {
        uint8_t pa[8] = {0};
        bool ook = s_cfg.modulation == CC1101_MOD_ASK_OOK;
        pa[ook ? 1 : 0] = pager_txpower_pa_byte(0);
        pager_cc1101_set_patable(pa);
        cc_write(0x22, ook ? 0x11 : 0x10);   /* FREND0 PA_POWER */
    }
    cc_strobe(CC1101_STROBE_STX);

    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms ? timeout_ms : 2000U);
    bool done = false;
    while ((int32_t)(xTaskGetTickCount() - deadline) < 0) {
        uint8_t marc = cc_read_status(CC1101_REG_MARCSTATE) & 0x1FU;
        if (marc == 0x01U) { /* back to IDLE: TX finished */
            done = true;
            break;
        }
        if (marc == 0x16U) { /* TXFIFO_UNDERFLOW */
            ESP_LOGW(TAG, "TX FIFO underflow");
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    cc_strobe(CC1101_STROBE_SIDLE);
    return done;
}

bool pager_radio_packet_rx(uint8_t *buf, uint8_t max_len, uint8_t *out_len,
                           int *out_rssi_dbm, uint8_t *out_lqi,
                           uint32_t timeout_ms)
{
    if (!buf || !max_len)
        return false;

    cc_strobe(CC1101_STROBE_SIDLE);
    cc_strobe(CC1101_STROBE_SFRX);
    cc_strobe(CC1101_STROBE_SRX);

    TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms ? timeout_ms : 2000U);
    uint8_t rxbytes = 0, prev = 0;
    bool settled = false;
    while ((int32_t)(xTaskGetTickCount() - deadline) < 0) {
        rxbytes = cc_read_status(CC1101_REG_RXBYTES) & 0x7FU; /* bit7=overflow */
        if (rxbytes > 0U) {
            if (rxbytes == prev) { /* unchanged since last poll: frame done */
                settled = true;
                break;
            }
            prev = rxbytes;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    if (!settled || !rxbytes) {
        cc_strobe(CC1101_STROBE_SIDLE);
        return false;
    }

    uint8_t payload_len;
    uint8_t avail = rxbytes;
    if (s_cfg.fixed_length) {
        payload_len = s_cfg.packet_len;
    } else {
        uint8_t len_byte = 0;
        pager_cc1101_read_burst(CC1101_REG_FIFO, &len_byte, 1);
        avail--;
        payload_len = len_byte;
    }
    if (payload_len > max_len)
        payload_len = max_len;
    if (payload_len > avail)
        payload_len = avail;

    pager_cc1101_read_burst(CC1101_REG_FIFO, buf, payload_len);

    /* Drain + interpret the two APPEND_STATUS bytes (RSSI, LQI|CRC_OK) if
     * they are present in the FIFO (they always are when PKTCTRL1 bit1 is
     * set, which pager_radio_packet_configure() always does). */
    long remaining = (long)avail - (long)payload_len;
    uint8_t status[2] = {0, 0};
    if (remaining >= 2) {
        uint8_t junk[32];
        long skip = remaining - 2;
        while (skip > 0) {
            uint8_t n = (uint8_t)(skip > 32 ? 32 : skip);
            pager_cc1101_read_burst(CC1101_REG_FIFO, junk, n);
            skip -= n;
        }
        pager_cc1101_read_burst(CC1101_REG_FIFO, status, 2);
    }

    if (out_len) *out_len = payload_len;
    if (out_rssi_dbm) {
        int raw = status[0];
        *out_rssi_dbm = (raw >= 128 ? raw - 256 : raw) / 2 - RSSI_OFFSET_DBM;
    }
    if (out_lqi) *out_lqi = status[1];

    cc_strobe(CC1101_STROBE_SIDLE);
    return true;
}

void pager_radio_packet_idle(void)
{
    cc_strobe(CC1101_STROBE_SIDLE);
    cc_strobe(CC1101_STROBE_SFRX);
    cc_strobe(CC1101_STROBE_SFTX);
}

uint8_t pager_radio_peek(uint8_t addr)
{
    return pager_cc1101_read_reg((uint8_t)(addr & 0x3FU));
}

void pager_radio_poke(uint8_t addr, uint8_t val)
{
    pager_cc1101_write_reg((uint8_t)(addr & 0x3FU), val);
}

void pager_radio_strobe(uint8_t cmd)
{
    cc_strobe(cmd);
}
