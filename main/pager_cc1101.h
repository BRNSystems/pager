#pragma once

/*
 * Low-level CC1101 register/strobe driver.
 *
 * This is the generic SPI-register layer the rest of the firmware is built
 * on: single-byte register access, command strobes, the PLL frequency word,
 * and the small set of named modem presets (OOK/FSK/GFSK bandwidth+rate
 * combinations) used when switching the radio between POCSAG reception and
 * a raw-OOK or packet-mode tool. It knows nothing about POCSAG, NVS, BLE,
 * or any higher-level feature; main.c (and any other module) binds it to
 * the already-configured CC1101 SPI device handle once at startup and then
 * calls these functions directly, exactly as it did when they were static
 * functions inside main.c.
 *
 * Two modules build on top of this one without touching main.c's state:
 *   - pager_radio.c/.h:  generic register peek/poke and the CC1101 packet
 *     engine (FIFO-based TX/RX with hardware sync-word/CRC), used for
 *     anything beyond async bit-banging.
 *   - pager_rfcat.c/.h:  the rfcat-compatible serial bridge.
 */

#include <stdint.h>
#include <stdbool.h>
#include "driver/spi_master.h"

/* CC1101 command strobes (subset actually used in this codebase). */
#define CC1101_STROBE_SRES   0x30U /* reset */
#define CC1101_STROBE_SCAL   0x33U /* calibrate frequency synthesizer */
#define CC1101_STROBE_SRX    0x34U /* enable RX */
#define CC1101_STROBE_STX    0x35U /* enable TX */
#define CC1101_STROBE_SIDLE  0x36U /* go to IDLE */
#define CC1101_STROBE_SFRX   0x3AU /* flush RX FIFO (must be IDLE) */
#define CC1101_STROBE_SFTX   0x3BU /* flush TX FIFO (must be IDLE) */

/* Status/config register addresses used outside this module. */
#define CC1101_REG_MARCSTATE 0x35U
#define CC1101_REG_RSSI      0x34U
#define CC1101_REG_PARTNUM   0x30U
#define CC1101_REG_VERSION   0x31U
#define CC1101_REG_TXBYTES   0x3AU /* read with the burst+status bits, see below */
#define CC1101_REG_RXBYTES   0x3BU
#define CC1101_REG_PATABLE   0x3EU
#define CC1101_REG_FIFO      0x3FU

/* Bind the already-created SPI device handle for the CC1101 chip select.
 * Call once, after main.c's setup_spi(), before any other function here. */
void pager_cc1101_bind(spi_device_handle_t dev);

/* Raw register/strobe access (single-byte, non-burst). */
void    cc_write(uint8_t reg, uint8_t val);
uint8_t cc_read_status(uint8_t reg);
void    cc_strobe(uint8_t cmd);

/* Burst (multi-byte) access, needed for the FIFO and PATABLE and for
 * generic register peek/poke ranges used by pager_radio.c/pager_rfcat.c. */
uint8_t pager_cc1101_read_reg(uint8_t addr);      /* single config register, 0x80 bit */
void    pager_cc1101_write_reg(uint8_t addr, uint8_t val);
void    pager_cc1101_read_burst(uint8_t addr, uint8_t *buf, size_t len);
void    pager_cc1101_write_burst(uint8_t addr, const uint8_t *buf, size_t len);

/* Current RSSI, converted to dBm the same way the rest of the firmware
 * already does (see RSSI_OFFSET_DBM). */
int pager_cc1101_rssi_dbm(void);

/* Load the 8-byte PATABLE (TX power ramp table); only table[0] is used by
 * the rest of this firmware, but the full burst write is exposed. */
void pager_cc1101_set_patable(const uint8_t table[8]);

/* ---- Global TX power, used by every transmit path (POCSAG send, OOK
 * replay/brute/codes, packet TX, music/walkie). The CC1101 datasheet's
 * calibrated PATABLE steps, picked per band (315/433/868/915 MHz). The
 * rfcat bridge is the exception: its host writes PATABLE itself. */
typedef enum {
    PAGER_TXPWR_M30 = 0,  /* -30 dBm, 1 uW   */
    PAGER_TXPWR_M20,      /* -20 dBm, 10 uW  */
    PAGER_TXPWR_M15,      /* -15 dBm, 32 uW  */
    PAGER_TXPWR_M10,      /* -10 dBm, 0.1 mW */
    PAGER_TXPWR_0,        /*   0 dBm, 1 mW   */
    PAGER_TXPWR_P5,       /*  +5 dBm, 3.2 mW */
    PAGER_TXPWR_P7,       /*  +7 dBm, 5 mW   */
    PAGER_TXPWR_P10,      /* +10 dBm, 10 mW  (chip maximum) */
    PAGER_TXPWR_COUNT
} pager_txpower_t;

void pager_txpower_set(pager_txpower_t p);
pager_txpower_t pager_txpower_get(void);
int pager_txpower_dbm(pager_txpower_t p);
const char *pager_txpower_name(pager_txpower_t p);        /* "+10DBM" */
/* "-30".."10" / "+7" / "7DBM", or LOW|MID|HIGH|MAX (= -10/0/+10/+10). */
pager_txpower_t pager_txpower_parse(const char *s);
/* PATABLE byte for the global power at freq_hz (0 = last tuned frequency). */
uint8_t pager_txpower_pa_byte(uint32_t freq_hz);
/* Calibration: force this PATABLE byte for every transmitter (0 = off,
 * back to the table). For boards whose PA matching makes a table step
 * misbehave: probe bytes with an SDR, then use the one that works. */
void pager_txpower_set_raw(uint8_t pa);
uint8_t pager_txpower_raw(void);

/* CC1101 frequency word: FREQ = RF * 2^16 / crystal. Returns the actual
 * (rounded) frequency applied. Does not touch MCSM/strobes. */
uint32_t cc1101_set_frequency(uint32_t frequency_hz);

/* Full reset + the async-serial POCSAG register set + initial frequency.
 * Returns the actual applied frequency (caller stores it). */
uint32_t cc1101_init(uint32_t start_freq_hz);

/* Idle -> flush RX -> retune -> recalibrate -> back to RX. Returns the
 * actual applied frequency; caller is responsible for persisting it and
 * resuming whatever higher-level reception it was doing. */
uint32_t cc1101_retune(uint32_t frequency_hz);

/* Named modem presets (OOK650/OOK270/FSK9K6/FSK2K4/GFSK9K9/POCSAG), the
 * same table every RF tool in this project already switches between. */
unsigned    cc1101_preset_count(void);
const char *cc1101_preset_name(unsigned idx);
void        cc1101_apply_preset(unsigned idx);

/*
 * Generic modulation setup for pager_radio.c/pager_rfcat.c: lets a caller
 * pick modulation, data rate and channel bandwidth directly instead of
 * through the fixed preset table. mod_sel is the raw 3-bit MDMCFG2.MOD_FORMAT
 * field (0=2-FSK, 1=GFSK, 3=ASK/OOK, 4=4-FSK, 7=MSK), matching the CC1101
 * datasheet encoding (and, not by coincidence, what rfcat's own
 * setMdmModulation() passes through).
 */
typedef enum {
    CC1101_MOD_2FSK = 0,
    CC1101_MOD_GFSK = 1,
    CC1101_MOD_ASK_OOK = 3,
    CC1101_MOD_4FSK = 4,
    CC1101_MOD_MSK = 7,
} cc1101_modulation_t;

/* drate_hz: desired symbol rate in baud; chanbw_hz: desired channel
 * bandwidth in Hz; deviation_hz: FSK/MSK deviation (ignored for ASK/OOK).
 * Computes and writes MDMCFG4/3/2 and DEVIATN from the requested values
 * (best achievable approximation; CC1101's exponent/mantissa encoding
 * cannot hit every value exactly). sync_word, if non-NULL, is written to
 * SYNC1/SYNC0 (packet-mode only; ignored for async use). */
void cc1101_configure_modem(cc1101_modulation_t mod, uint32_t drate_hz,
                             uint32_t chanbw_hz, uint32_t deviation_hz);
