#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "pager_cc1101.h"

/*
 * Generic CC1101 packet-mode engine, built on pager_cc1101.c's register
 * driver. This is the tier between the async bit-timed tools this project
 * already had (pager_ook.c raw capture/replay, pager_tx.c POCSAG framing)
 * and raw register peek/poke: pick a modulation/rate/bandwidth/sync word
 * and send or receive ordinary byte packets through the chip's own FIFO,
 * hardware sync-word search and (optional) CRC -- the way a generic
 * CC1101-based sensor, remote, or SDR dongle protocol actually uses the
 * radio, rather than bit-banging GDO0.
 *
 * Deliberately out of scope, same as the rest of this project: no rolling
 * code / crypto / challenge-response support. This only moves bytes;
 * anything a protocol encrypts or rotates stays encrypted and rotated.
 *
 * Best-effort packet completion detection (RX): the CC1101 can signal
 * "packet received" on GDO0/GDO2 in hardware, but this driver polls
 * RXBYTES instead (simpler, no extra GPIO wiring requirement beyond the
 * existing GDO0 pin, which this module does not touch at all -- it only
 * uses the SPI register/FIFO interface). That makes RX slightly slower
 * to recognize a finished packet than a hardware-interrupt approach would
 * be; acceptable for the manual/one-shot use this is built for.
 */

typedef struct {
    cc1101_modulation_t modulation;
    uint32_t freq_hz;       /* 0 = leave frequency as currently set */
    uint32_t drate_hz;      /* symbol rate, e.g. 38400 */
    uint32_t chanbw_hz;     /* receiver channel bandwidth, e.g. 200000 */
    uint32_t deviation_hz;  /* FSK/MSK deviation; ignored for ASK/OOK */
    uint16_t sync_word;     /* SYNC1:SYNC0, big-endian as transmitted */
    bool use_sync;          /* false = no sync-word qualification (noisy) */
    bool use_crc;           /* CC1101 hardware CRC-16/CCITT */
    bool fixed_length;      /* true: packet_len is the fixed frame length.
                              * false: variable length, first payload byte
                              * is the length (as rfcat/most CC1101 code
                              * expects); packet_len is then the maximum. */
    uint8_t packet_len;
} pager_radio_packet_cfg_t;

/* Applies the configuration (IDLE, write registers, flush FIFOs, SCAL if
 * freq_hz was given). Leaves the radio IDLE; call pager_radio_packet_tx/
 * rx afterward, which each (re-)enter TX/RX themselves. */
void pager_radio_packet_configure(const pager_radio_packet_cfg_t *cfg);

/* Transmits one packet (<= 61 bytes payload: must fit the 64-byte TX
 * FIFO alongside the length prefix byte in variable-length mode). Blocks
 * until the chip reports TX done or timeout_ms elapses. Leaves the radio
 * IDLE. */
bool pager_radio_packet_tx(const uint8_t *data, uint8_t len, uint32_t timeout_ms);

/* Receives one packet into buf (capacity max_len). Blocks up to
 * timeout_ms waiting for a full frame. On success, *out_len is the
 * payload length, *out_rssi_dbm the CC1101 RSSI at reception (from the
 * appended status bytes) and *out_lqi bit7=CRC_OK, bits6:0=LQI. Leaves
 * the radio IDLE. */
bool pager_radio_packet_rx(uint8_t *buf, uint8_t max_len, uint8_t *out_len,
                           int *out_rssi_dbm, uint8_t *out_lqi,
                           uint32_t timeout_ms);

/* IDLE + flush both FIFOs. Does not restore any other mode; the caller
 * (main.c) still owns re-entering POCSAG/raw-OOK RX afterward. */
void pager_radio_packet_idle(void);

/* -------------------------- Generic register access -------------------------
 * Thin, deliberately unrestricted wrappers around pager_cc1101.c for BLE's
 * RFPEEK/RFPOKE/RFSTROBE commands and the rfcat bridge. No bounds-checking
 * beyond the 6-bit register address/0x3F FIFO/0x3E PATABLE range the SPI
 * protocol itself enforces: a command here can misconfigure the radio
 * exactly like writing CC1101 registers from a Python rfcat script can.
 */
uint8_t pager_radio_peek(uint8_t addr);
void    pager_radio_poke(uint8_t addr, uint8_t val);
void    pager_radio_strobe(uint8_t cmd);
