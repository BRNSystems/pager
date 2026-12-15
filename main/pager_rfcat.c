#include "pager_rfcat.h"
#include "pager_config.h"
#include "pager_cc1101.h"
#include "pager_radio.h"

#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include "esp_log.h"

static const char *TAG = "rfcat";

/* Transport: the same native USB-Serial/JTAG link the console/idf.py
 * monitor already uses (stdin/stdout), not a second dedicated UART -- see
 * the big comment in pager_config.h's rfcat section for the trade-off. */

/* Command opcodes. See pager_rfcat.h for the framing and
 * tools/rfcat_serial_shim.py for the matching Python side. */
enum {
    RFCAT_CMD_PING            = 0x01,
    RFCAT_CMD_PEEK            = 0x02,
    RFCAT_CMD_POKE            = 0x03,
    RFCAT_CMD_STROBE          = 0x04,
    RFCAT_CMD_SET_FREQ        = 0x05,
    RFCAT_CMD_GET_FREQ        = 0x06,
    RFCAT_CMD_SET_MOD         = 0x07,
    RFCAT_CMD_SET_DRATE       = 0x08,
    RFCAT_CMD_SET_CHANBW      = 0x09,
    RFCAT_CMD_SET_SYNC        = 0x0A,
    RFCAT_CMD_SET_DEVIATN     = 0x0B,
    RFCAT_CMD_SET_POWER       = 0x0C,
    RFCAT_CMD_SET_PKTCFG      = 0x0D,
    RFCAT_CMD_RFXMIT          = 0x0E,
    RFCAT_CMD_RFRECV          = 0x0F,
    RFCAT_CMD_GET_RSSI        = 0x10,
    RFCAT_CMD_IDLE            = 0x11,
};

#define RFCAT_OK  0x00U
#define RFCAT_ERR_BUSY   0x01U
#define RFCAT_ERR_RANGE  0x02U
#define RFCAT_ERR_FAIL   0x03U

static bool (*s_busy_fn)(void);
static bool s_active;
static uint32_t s_cur_freq_hz = RF_FREQ_HZ;
static pager_radio_packet_cfg_t s_pkt = {
    .modulation = CC1101_MOD_2FSK,
    .freq_hz = 0,
    .drate_hz = 38400U,
    .chanbw_hz = 200000U,
    .deviation_hz = 47000U,
    .sync_word = 0xD391U,
    .use_sync = true,
    .use_crc = true,
    .fixed_length = false,
    .packet_len = 60U,
};

void pager_rfcat_set_busy_check(bool (*radio_busy_fn)(void))
{
    s_busy_fn = radio_busy_fn;
}

static bool radio_busy(void)
{
    return s_busy_fn && s_busy_fn();
}

bool pager_rfcat_start(void)
{
    if (s_active)
        return true;

    /* Make stdin (the console's USB-Serial/JTAG fd) non-blocking so
     * service() can poll it from the main loop instead of stalling it. */
    int fd = fileno(stdin);
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    /* Turn log output on this same link down so plain-text log lines
     * don't land inside a binary frame; restored (to the project's
     * normal default) on stop(). */
    ESP_LOGW(TAG, "rfcat bridge up on the USB console link; logging turned down");
    esp_log_level_set("*", RFCAT_LOG_LEVEL);

    s_active = true;
    return true;
}

void pager_rfcat_stop(void)
{
    if (!s_active)
        return;
    esp_log_level_set("*", ESP_LOG_INFO);
    int fd = fileno(stdin);
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags & ~O_NONBLOCK);
    s_active = false;
    ESP_LOGI(TAG, "rfcat bridge down, console logging restored");
}

bool pager_rfcat_active(void)
{
    return s_active;
}

/* ------------------------------ framing ------------------------------- */

static void send_frame(uint8_t cmd, const uint8_t *payload, uint8_t len)
{
    uint8_t hdr[4] = { 0xAA, 0x55, cmd, len };
    uint8_t chk = (uint8_t)(cmd ^ len);
    for (uint8_t i = 0; i < len; i++)
        chk ^= payload[i];
    int out = fileno(stdout);
    write(out, hdr, sizeof(hdr));
    if (len)
        write(out, payload, len);
    write(out, &chk, 1);
}

static void send_status(uint8_t cmd, uint8_t status)
{
    send_frame(cmd, &status, 1);
}

static void apply_pkt_cfg(void)
{
    pager_radio_packet_configure(&s_pkt);
}

static void dispatch(uint8_t cmd, const uint8_t *p, uint8_t len)
{
    switch (cmd) {
    case RFCAT_CMD_PING: {
        const char *id = "PAGER-RFCAT 1.0";
        send_frame(cmd, (const uint8_t *)id, (uint8_t)strlen(id));
        break;
    }
    case RFCAT_CMD_PEEK: {
        if (len < 1) { send_status(cmd, RFCAT_ERR_RANGE); break; }
        if (radio_busy()) { send_status(cmd, RFCAT_ERR_BUSY); break; }
        uint8_t v = pager_radio_peek(p[0]);
        send_frame(cmd, &v, 1);
        break;
    }
    case RFCAT_CMD_POKE:
        if (len < 2) { send_status(cmd, RFCAT_ERR_RANGE); break; }
        if (radio_busy()) { send_status(cmd, RFCAT_ERR_BUSY); break; }
        pager_radio_poke(p[0], p[1]);
        send_status(cmd, RFCAT_OK);
        break;
    case RFCAT_CMD_STROBE:
        if (len < 1) { send_status(cmd, RFCAT_ERR_RANGE); break; }
        if (radio_busy()) { send_status(cmd, RFCAT_ERR_BUSY); break; }
        pager_radio_strobe(p[0]);
        send_status(cmd, RFCAT_OK);
        break;
    case RFCAT_CMD_SET_FREQ:
        if (len < 4) { send_status(cmd, RFCAT_ERR_RANGE); break; }
        if (radio_busy()) { send_status(cmd, RFCAT_ERR_BUSY); break; }
        s_cur_freq_hz = ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) |
                        ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        s_cur_freq_hz = cc1101_set_frequency(s_cur_freq_hz);
        {
            uint8_t rb[4] = { (uint8_t)s_cur_freq_hz, (uint8_t)(s_cur_freq_hz >> 8),
                              (uint8_t)(s_cur_freq_hz >> 16), (uint8_t)(s_cur_freq_hz >> 24) };
            send_frame(cmd, rb, 4);
        }
        break;
    case RFCAT_CMD_GET_FREQ: {
        uint8_t rb[4] = { (uint8_t)s_cur_freq_hz, (uint8_t)(s_cur_freq_hz >> 8),
                          (uint8_t)(s_cur_freq_hz >> 16), (uint8_t)(s_cur_freq_hz >> 24) };
        send_frame(cmd, rb, 4);
        break;
    }
    case RFCAT_CMD_SET_MOD:
        if (len < 1) { send_status(cmd, RFCAT_ERR_RANGE); break; }
        s_pkt.modulation = (cc1101_modulation_t)p[0];
        if (!radio_busy()) apply_pkt_cfg();
        send_status(cmd, radio_busy() ? RFCAT_ERR_BUSY : RFCAT_OK);
        break;
    case RFCAT_CMD_SET_DRATE:
        if (len < 4) { send_status(cmd, RFCAT_ERR_RANGE); break; }
        s_pkt.drate_hz = ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) |
                         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        if (!radio_busy()) apply_pkt_cfg();
        send_status(cmd, radio_busy() ? RFCAT_ERR_BUSY : RFCAT_OK);
        break;
    case RFCAT_CMD_SET_CHANBW:
        if (len < 4) { send_status(cmd, RFCAT_ERR_RANGE); break; }
        s_pkt.chanbw_hz = ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) |
                          ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        if (!radio_busy()) apply_pkt_cfg();
        send_status(cmd, radio_busy() ? RFCAT_ERR_BUSY : RFCAT_OK);
        break;
    case RFCAT_CMD_SET_SYNC:
        if (len < 2) { send_status(cmd, RFCAT_ERR_RANGE); break; }
        s_pkt.sync_word = (uint16_t)(p[0] | (p[1] << 8));
        s_pkt.use_sync = true;
        if (!radio_busy()) apply_pkt_cfg();
        send_status(cmd, radio_busy() ? RFCAT_ERR_BUSY : RFCAT_OK);
        break;
    case RFCAT_CMD_SET_DEVIATN:
        if (len < 4) { send_status(cmd, RFCAT_ERR_RANGE); break; }
        s_pkt.deviation_hz = ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) |
                             ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        if (!radio_busy()) apply_pkt_cfg();
        send_status(cmd, radio_busy() ? RFCAT_ERR_BUSY : RFCAT_OK);
        break;
    case RFCAT_CMD_SET_POWER: {
        if (len < 1) { send_status(cmd, RFCAT_ERR_RANGE); break; }
        if (radio_busy()) { send_status(cmd, RFCAT_ERR_BUSY); break; }
        uint8_t table[8] = { p[0], 0, 0, 0, 0, 0, 0, 0 };
        pager_cc1101_set_patable(table);
        send_status(cmd, RFCAT_OK);
        break;
    }
    case RFCAT_CMD_SET_PKTCFG:
        if (len < 3) { send_status(cmd, RFCAT_ERR_RANGE); break; }
        s_pkt.fixed_length = p[0] != 0U;
        s_pkt.use_crc = p[1] != 0U;
        s_pkt.packet_len = p[2];
        if (!radio_busy()) apply_pkt_cfg();
        send_status(cmd, radio_busy() ? RFCAT_ERR_BUSY : RFCAT_OK);
        break;
    case RFCAT_CMD_RFXMIT:
        if (radio_busy()) { send_status(cmd, RFCAT_ERR_BUSY); break; }
        send_status(cmd, pager_radio_packet_tx(p, len, 2000U) ? RFCAT_OK : RFCAT_ERR_FAIL);
        break;
    case RFCAT_CMD_RFRECV: {
        if (radio_busy()) { send_status(cmd, RFCAT_ERR_BUSY); break; }
        uint32_t timeout_ms = len >= 2 ? (uint32_t)(p[0] | (p[1] << 8)) : 1000U;
        uint8_t buf[64], outlen = 0, lqi = 0;
        int rssi = 0;
        if (pager_radio_packet_rx(buf, sizeof(buf), &outlen, &rssi, &lqi, timeout_ms)) {
            uint8_t rb[64 + 2];
            memcpy(rb, buf, outlen);
            rb[outlen] = (uint8_t)rssi;
            rb[outlen + 1] = lqi;
            send_frame(cmd, rb, (uint8_t)(outlen + 2));
        } else {
            send_status(cmd, RFCAT_ERR_FAIL);
        }
        break;
    }
    case RFCAT_CMD_GET_RSSI: {
        uint8_t v = (uint8_t)pager_cc1101_rssi_dbm();
        send_frame(cmd, &v, 1);
        break;
    }
    case RFCAT_CMD_IDLE:
        if (!radio_busy())
            pager_radio_packet_idle();
        send_status(cmd, radio_busy() ? RFCAT_ERR_BUSY : RFCAT_OK);
        break;
    default:
        send_status(cmd, RFCAT_ERR_RANGE);
        break;
    }
}

/* ---------------------------- frame parser ----------------------------
 * Tiny byte-at-a-time state machine, fed from whatever read(stdin)
 * returns each service() call -- no assumption about how many bytes
 * arrive per poll. Two-byte 0xAA 0x55 preamble to resync after any noise
 * or a dropped byte. */
typedef enum { PA_WAIT_AA, PA_WAIT_55, PA_CMD, PA_LEN, PA_PAYLOAD, PA_CHK } pstate_t;
static pstate_t ps = PA_WAIT_AA;
static uint8_t s_cmd, s_len, s_got, s_payload[255];

static void parser_feed(uint8_t b)
{
    switch (ps) {
    case PA_WAIT_AA:
        if (b == 0xAAU) ps = PA_WAIT_55;
        break;
    case PA_WAIT_55:
        ps = (b == 0x55U) ? PA_CMD : PA_WAIT_AA;
        break;
    case PA_CMD:
        s_cmd = b;
        ps = PA_LEN;
        break;
    case PA_LEN:
        s_len = b;
        s_got = 0;
        ps = (s_len == 0U) ? PA_CHK : PA_PAYLOAD;
        break;
    case PA_PAYLOAD:
        s_payload[s_got++] = b;
        if (s_got >= s_len)
            ps = PA_CHK;
        break;
    case PA_CHK: {
        uint8_t chk = (uint8_t)(s_cmd ^ s_len);
        for (uint8_t i = 0; i < s_len; i++)
            chk ^= s_payload[i];
        if (chk == b)
            dispatch(s_cmd, s_payload, s_len);
        else
            ESP_LOGW(TAG, "bad checksum, frame dropped");
        ps = PA_WAIT_AA;
        break;
    }
    }
}

void pager_rfcat_service(void)
{
    if (!s_active)
        return;
    uint8_t buf[64];
    ssize_t n;
    while ((n = read(fileno(stdin), buf, sizeof(buf))) > 0) {
        for (ssize_t i = 0; i < n; i++)
            parser_feed(buf[i]);
    }
}
