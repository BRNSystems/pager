#include "pager_sensor.h"
#include "pager_config.h"
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <limits.h>

#if RF_SENSOR_ENABLE

/* ---- shared helpers -------------------------------------------------------- */

/* CRC-8, polynomial 0x31, init 0 — Fine Offset family */
static uint8_t crc8_p31(const uint8_t *d, size_t n)
{
    uint8_t crc = 0;
    for (size_t i = 0; i < n; i++) {
        crc ^= d[i];
        for (unsigned b = 0; b < 8; b++)
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
    }
    return crc;
}

/* Histogram-based base-period estimator.  Returns 0 if no clear peak. */
static uint32_t est_T(const uint16_t *w, size_t n, uint32_t lo, uint32_t hi)
{
    uint16_t hist[64] = {0};
    uint32_t sum[64]  = {0};
    uint32_t range = hi - lo + 1;
    for (size_t i = 0; i < n; i++) {
        if (w[i] < lo || w[i] > hi) continue;
        uint8_t b = (uint8_t)((uint64_t)(w[i] - lo) * 64 / range);
        if (b >= 64) b = 63;
        hist[b]++;
        sum[b] += w[i];
    }
    uint8_t pk = 0;
    for (uint8_t i = 1; i < 64; i++)
        if (hist[i] > hist[pk]) pk = i;
    return hist[pk] ? sum[pk] / hist[pk] : 0;
}

/* ±40 % tolerance check */
#define TOL(w, t)  ((uint32_t)(w) * 10 >= (uint32_t)(t) * 6 && \
                    (uint32_t)(w) * 10 <= (uint32_t)(t) * 14)

/* Decode n_bits PWM bits starting at index s.
 * bit-0 = short-ON + long-OFF, bit-1 = long-ON + short-OFF (Nexus convention). */
static bool pwm_decode(const uint16_t *w, size_t nw, size_t s,
                        uint32_t T, unsigned n_bits, uint64_t *out)
{
    uint64_t code = 0;
    for (unsigned b = 0; b < n_bits; b++) {
        size_t i = s + (size_t)b * 2;
        if (i + 1 >= nw) return false;
        if      (TOL(w[i], T) && TOL(w[i+1], 2*T)) code = code << 1;
        else if (TOL(w[i], 2*T) && TOL(w[i+1], T)) code = (code << 1) | 1;
        else return false;
    }
    *out = code;
    return true;
}

/* Expand raw OOK pulses → half-bit level array for Manchester decoding. */
static size_t to_hbits(const uint16_t *w, size_t nw, uint32_t T,
                        uint8_t *hb, size_t max_hb)
{
    size_t nhb = 0;
    uint8_t lv  = 1;
    for (size_t i = 0; i < nw && nhb + 2 <= max_hb; i++) {
        if      (TOL(w[i], T))   { hb[nhb++] = lv; }
        else if (TOL(w[i], 2*T)) { hb[nhb++] = lv; hb[nhb++] = lv; }
        else break;
        lv ^= 1;
    }
    return nhb;
}

/* Decode n_bits Manchester bits from hb starting at s.
 * IEEE: [H,L]=1, [L,H]=0.  Returns false on invalid pair. */
static bool manch_decode(const uint8_t *hb, size_t nhb, size_t s,
                          unsigned n_bits, uint64_t *out)
{
    uint64_t code = 0;
    for (unsigned b = 0; b < n_bits; b++) {
        size_t i = s + (size_t)b * 2;
        if (i + 1 >= nhb) return false;
        if      (hb[i] && !hb[i+1]) code = (code << 1) | 1;
        else if (!hb[i] && hb[i+1]) code = code << 1;
        else return false;
    }
    *out = code;
    return true;
}

/* Convert NRZ pulse stream (from FSK/GFSK async output) to raw bytes.
 * Each pulse = run of same-level bits; lv flips after each pulse.
 * Returns number of bytes extracted. */
static size_t nrz_bytes(const uint16_t *w, size_t nw, uint32_t T,
                          uint8_t *bytes, size_t max_bytes)
{
    size_t byte_idx = 0;
    uint8_t cur = 0;
    unsigned bit_pos = 0;
    uint8_t lv = 1;
    uint32_t tol = T / 2;

    for (size_t i = 0; i < nw && byte_idx < max_bytes; i++) {
        uint32_t bits = (w[i] + tol) / T;
        if (bits == 0) bits = 1;
        if (bits > 16) bits = 16;
        for (uint32_t b = 0; b < bits && byte_idx < max_bytes; b++) {
            cur |= (uint8_t)(lv << (7 - bit_pos));
            if (++bit_pos == 8) { bytes[byte_idx++] = cur; cur = 0; bit_pos = 0; }
        }
        lv ^= 1;
    }
    return byte_idx;
}

/* ---- Nexus / Rubicson / Alecto / Hama EWS / TFA 30.3221 (36-bit PWM) ---- */
/*
 * T ≈ 500 µs OOK.  Bit-0 = short-ON + long-OFF, bit-1 = long-ON + short-OFF.
 * Payload (MSB first):
 *   [35:28] random device ID
 *   [27]    separator = 1
 *   [26:25] channel (0-based, display as +1)
 *   [24]    battery low flag (1 = low)
 *   [23:20] unknown
 *   [19:8]  temperature, signed 12-bit, ×10 °C
 *   [7:0]   humidity 0-100 %
 * Sold under: Nexus, Rubicson, Alecto WS-1200, Hama EWS, TFA 30.3192, TCM.
 */
static bool decode_nexus(const uint16_t *w, size_t n, pager_sensor_t *out)
{
    uint32_t T = est_T(w, n, 200, 1500);
    if (!T) return false;

    for (size_t s = 0; s + 72 <= n; s++) {
        if (w[s] > T * 5) continue;    /* skip inter-packet gaps */

        uint64_t code;
        if (!pwm_decode(w, n, s, T, 36, &code)) continue;

        uint8_t sep = (uint8_t)((code >> 27) & 1);
        int16_t tmp = (int16_t)((code >> 8) & 0xFFF);
        if (tmp & 0x800) tmp = (int16_t)(tmp | (int16_t)0xF000);
        uint8_t hum = (uint8_t)(code & 0xFF);

        if (sep != 1 || hum > 100 || tmp < -500 || tmp > 700) continue;

        strlcpy(out->protocol, "NEXUS", sizeof(out->protocol));
        out->sensor_id  = (uint16_t)((code >> 28) & 0xFF);
        out->channel    = (int8_t)(((code >> 25) & 3) + 1);
        out->battery_ok = (uint8_t)(((code >> 24) & 1) ? 0 : 1);
        out->temp_c10   = tmp;
        out->humidity   = (int8_t)hum;
        return true;
    }
    return false;
}

/* ---- Fine Offset WH2 / Ambient Weather / Froggit / Sainlogic (40-bit) ---- */
/*
 * T ≈ 500 µs OOK Manchester.  5 bytes after preamble:
 *   byte[0]   device ID
 *   byte[1]   humidity 0-100 %
 *   byte[2]   sign(bit7) | temp_hi[3:0]
 *   byte[3]   temp_lo[7:0]       temperature = ((b[2]&0x0F)<<8|b[3]), sign at b[2]&0x80
 *   byte[4]   CRC-8/poly=0x31
 */
static bool decode_wh2(const uint16_t *w, size_t nw, pager_sensor_t *out)
{
    uint32_t T = est_T(w, nw, 100, 1000);
    if (!T) return false;

    uint8_t hbuf[256];
    size_t nhb = to_hbits(w, nw, T, hbuf, sizeof(hbuf));
    if (nhb < 80) return false;

    for (size_t s = 0; s + 80 <= nhb; s += 2) {
        uint64_t code;
        if (!manch_decode(hbuf, nhb, s, 40, &code)) continue;

        uint8_t b[5];
        for (int k = 0; k < 5; k++)
            b[k] = (uint8_t)(code >> (32 - k * 8));

        if (b[4] != crc8_p31(b, 4)) continue;

        uint16_t raw_t = (uint16_t)(((uint16_t)(b[2] & 0x0F) << 8) | b[3]);
        int16_t  tmp   = (int16_t)((b[2] & 0x80) ? -(int16_t)raw_t : (int16_t)raw_t);
        uint8_t  hum   = b[1];

        if (hum > 100 || tmp < -500 || tmp > 700) continue;

        strlcpy(out->protocol, "WH2", sizeof(out->protocol));
        out->sensor_id  = b[0];
        out->temp_c10   = tmp;
        out->humidity   = (int8_t)hum;
        out->channel    = -1;
        out->battery_ok = 0xFF;
        return true;
    }
    return false;
}

/* ---- Oregon Scientific v2.1 nibble-reversed Manchester OOK ---- */
/*
 * T ≈ 500 µs (each Manchester half-bit period).
 * Nibbles sent LSB-first; preamble = 24+ '1' bits; sync = 0x0A nibble.
 * Covers THGN132N (0xEC40), THGR228N (0x1D20), THGR810 (0xCA48),
 *         THGR122N (0xFA28), THN122N (0xAE04).
 */
static uint8_t or_nibble(const uint8_t *hb, size_t nhb, size_t s)
{
    uint8_t v = 0;
    for (unsigned b = 0; b < 4; b++) {
        size_t i = s + (size_t)b * 2;
        if (i + 1 >= nhb) return 0xFF;
        if      (hb[i] && !hb[i+1]) v |= (uint8_t)(1 << b);  /* LSB first */
        else if (!hb[i] && hb[i+1]) { /* bit = 0 */ }
        else return 0xFF;
    }
    return v;
}

static bool decode_oregon_v2(const uint16_t *w, size_t nw, pager_sensor_t *out)
{
    uint32_t T = est_T(w, nw, 200, 1500);
    if (!T) return false;

    uint8_t hbuf[384];
    size_t nhb = to_hbits(w, nw, T, hbuf, sizeof(hbuf));
    if (nhb < 128) return false;

    for (size_t s = 0; s + 128 <= nhb; s += 2) {
        /* sync nibble = 0x0A */
        if (or_nibble(hbuf, nhb, s) != 0x0A) continue;

        uint8_t slo = or_nibble(hbuf, nhb, s +  8);
        uint8_t shi = or_nibble(hbuf, nhb, s + 16);
        if (slo == 0xFF || shi == 0xFF) continue;

        uint16_t stype = (uint16_t)((shi << 4) | slo);

        /* Only try known T/H sensor types */
        const char *name;
        switch (stype & 0xFF0) {
            case 0xEC0: name = "OR-THGN132"; break;
            case 0x1D0: name = "OR-THGR228"; break;
            case 0xCA0: name = "OR-THGR810"; break;
            case 0xFA0: name = "OR-THGR122"; break;
            case 0xAE0: name = "OR-THN122";  break;
            default:    name = "OREGON-V2";  break;
        }

        uint8_t chan_roll = or_nibble(hbuf, nhb, s + 24);
        uint8_t flags    = or_nibble(hbuf, nhb, s + 32);
        if (chan_roll == 0xFF || flags == 0xFF) continue;

        /* Temperature: three BCD nibbles + sign nibble (n9=sign bit 3) */
        uint8_t t0 = or_nibble(hbuf, nhb, s + 40);
        uint8_t t1 = or_nibble(hbuf, nhb, s + 48);
        uint8_t t2 = or_nibble(hbuf, nhb, s + 56);
        uint8_t ts = or_nibble(hbuf, nhb, s + 64);
        if (t0 > 9 || t1 > 9 || t2 > 9 || ts == 0xFF) continue;

        int16_t tmp = (int16_t)((uint16_t)t2 * 100 + (uint16_t)t1 * 10 + t0);
        if (ts & 8) tmp = -tmp;
        if (tmp < -500 || tmp > 700) continue;

        uint8_t h0 = or_nibble(hbuf, nhb, s + 72);
        uint8_t h1 = or_nibble(hbuf, nhb, s + 80);
        if (h0 > 9 || h1 > 9) continue;
        uint8_t hum = (uint8_t)(h1 * 10 + h0);
        if (hum > 100) continue;

        strlcpy(out->protocol, name, sizeof(out->protocol));
        out->sensor_id  = (uint16_t)((stype << 4) | (chan_roll & 0xF));
        out->temp_c10   = tmp;
        out->humidity   = (int8_t)hum;
        out->channel    = (int8_t)((chan_roll >> 4) + 1);
        out->battery_ok = (uint8_t)((flags & 4) ? 0 : 1);
        return true;
    }
    return false;
}

/* ---- Oregon Scientific v3 (GFSK 9.6 kbps) --------------------------------- */
/*
 * CC1101 in GFSK preset demodulates and outputs NRZ bits on GDO0.
 * Preamble: 0xAA... bytes; sync word: 0x2DD4.
 * Payload: sensor_type(16) channel_flags(8) temp_hi(8) temp_lo(8) humidity(8) ...
 * Covers: THGR888 (0xF824), THGN132N over GFSK, UV800, WGR800.
 */
static bool decode_oregon_v3(const uint16_t *w, size_t nw, uint32_t T,
                               pager_sensor_t *out)
{
    uint8_t raw[32];
    size_t nb = nrz_bytes(w, nw, T, raw, sizeof(raw));
    if (nb < 10) return false;

    /* Find 0x2D 0xD4 sync word */
    for (size_t i = 0; i + 8 < nb; i++) {
        if (raw[i] != 0x2D || raw[i+1] != 0xD4) continue;
        const uint8_t *d = raw + i + 2;
        if (d + 6 > raw + nb) break;

        uint16_t stype = (uint16_t)((d[0] << 8) | d[1]);
        uint8_t  chan  = (uint8_t)((d[2] >> 4) + 1);
        int16_t  tmp   = (int16_t)(((uint16_t)(d[3] & 0x0F) << 8) | d[4]);
        if (d[3] & 0x80) tmp = -tmp;
        uint8_t  hum   = d[5];
        uint8_t  bat   = (uint8_t)((d[2] & 4) ? 0 : 1);

        if (hum > 100 || tmp < -500 || tmp > 700) continue;

        const char *name = "OR-V3";
        if      (stype == 0xF824) name = "OR-THGR888";
        else if (stype == 0xEC40) name = "OR-THGN132";
        else if (stype == 0x2A19) name = "OR-THN132N";
        else if (stype == 0xCA48) name = "OR-THGR810";

        strlcpy(out->protocol, name, sizeof(out->protocol));
        out->sensor_id  = (uint16_t)((stype ^ d[2]) & 0xFFFF);
        out->temp_c10   = tmp;
        out->humidity   = (int8_t)hum;
        out->channel    = (int8_t)chan;
        out->battery_ok = bat;
        return true;
    }
    return false;
}

/* ---- ELV / LaCrosse TX141-Bv2 (OOK or FSK Manchester, 25-bit) ------------ */
/*
 * T ≈ 500 µs (OOK variant common at 433 MHz).
 * 25 bits: type(4) id(4) battery(1) temp_raw(12) even_parity(1) | humidity(8) + ...
 * Temperature in Fahrenheit/10, subtract 400 for F offset, then convert C.
 * Sold under: LaCrosse, AcuRite 606TX (similar), some IoT shields.
 */
static bool decode_lacrosse(const uint16_t *w, size_t nw, pager_sensor_t *out)
{
    uint32_t T = est_T(w, nw, 100, 800);
    if (!T) return false;

    uint8_t hbuf[128];
    size_t nhb = to_hbits(w, nw, T, hbuf, sizeof(hbuf));
    if (nhb < 50) return false;

    for (size_t s = 0; s + 50 <= nhb; s += 2) {
        uint64_t code;
        if (!manch_decode(hbuf, nhb, s, 25, &code)) continue;

        uint8_t type = (uint8_t)((code >> 24) & 0xF);
        if (type > 1) continue;

        uint8_t  id  = (uint8_t)((code >> 20) & 0xF);
        uint8_t  bat = (uint8_t)((code >> 19) & 1);
        uint16_t raw = (uint16_t)((code >> 7) & 0xFFF);

        /* Temperature: raw is in 0.1 °F with 400 offset: T_F_x10 = raw - 400 */
        int32_t tf10 = (int32_t)raw - 400;
        /* Convert to °C × 10: C = (F - 32) * 5/9 */
        int16_t tmp  = (int16_t)((tf10 - 320) * 5 / 9);
        if (tmp < -500 || tmp > 700) continue;

        /* Parity check (even parity of bits 24..1) */
        uint32_t v = (uint32_t)(code >> 1);
        unsigned parity = 0;
        for (unsigned b = 0; b < 24; b++) parity ^= (v >> b) & 1;
        if (parity != (unsigned)(code & 1)) continue;

        strlcpy(out->protocol, "LaCrosse", sizeof(out->protocol));
        out->sensor_id  = id;
        out->temp_c10   = tmp;
        out->humidity   = SENSOR_HUM_INVALID;
        out->channel    = -1;
        out->battery_ok = (uint8_t)(bat ? 0 : 1);
        return true;
    }
    return false;
}

/* ---- Hideki / TFA / Cresta biphase OOK sensor ----------------------------- */
/*
 * T ≈ 400 µs (biphase / differential Manchester).
 * Each bit is a pair of half-periods; a transition at mid-bit = 1, no transition = 0.
 * Preamble: 0x75 (alternating), payload variable length.
 * Used in Hideki 077 series, TFA 30.3060, Cresta sensors.
 */
static bool decode_hideki(const uint16_t *w, size_t nw, pager_sensor_t *out)
{
    uint32_t T = est_T(w, nw, 150, 900);
    if (!T) return false;

    uint8_t hbuf[256];
    size_t nhb = to_hbits(w, nw, T, hbuf, sizeof(hbuf));
    if (nhb < 80) return false;

    for (size_t s = 0; s + 80 <= nhb; s += 2) {
        /* Differential decode: bit = XOR of consecutive half-bits */
        uint8_t bits[32];
        unsigned nb = 0;
        for (size_t i = s; i + 1 < nhb && nb < 32; i += 2)
            bits[nb++] = (uint8_t)(hbuf[i] ^ hbuf[i+1]);

        if (nb < 24) continue;

        /* Pack to bytes */
        uint8_t b[4] = {0};
        for (unsigned i = 0; i < 32 && i / 8 < 4; i++)
            b[i/8] |= (uint8_t)(bits[i] << (7 - (i % 8)));

        /* Preamble byte = 0x75 */
        if (b[0] != 0x75) continue;

        /* byte[1] = sensor type (0x1E = temp channel, 0x1F = temp+hum) */
        if (b[1] != 0x1E && b[1] != 0x1F) continue;

        /* byte[2] = channel(3:0) | battery(4) | unknown(7:5) */
        uint8_t chan = (uint8_t)((b[2] & 0x0F) + 1);
        uint8_t bat  = (uint8_t)((b[2] >> 4) & 1);

        /* byte[3][7:4] = temp tens, byte[3][3:0] = temp units, byte[4] = temp tenths + sign */
        if (nb < 32) continue;  /* need more bits for temp */
        uint8_t b4 = 0;
        for (unsigned i = 24; i < 32; i++) b4 |= (uint8_t)(bits[i] << (7 - (i % 8)));

        int16_t tmp = (int16_t)((uint16_t)((b[3] >> 4) & 0xF) * 100 +
                                (uint16_t)(b[3] & 0xF) * 10 +
                                (uint16_t)((b4 >> 4) & 0xF));
        if (b4 & 0x08) tmp = -tmp;
        if (tmp < -500 || tmp > 700) continue;

        strlcpy(out->protocol, "HIDEKI", sizeof(out->protocol));
        out->sensor_id  = b[2];
        out->temp_c10   = tmp;
        out->humidity   = SENSOR_HUM_INVALID;
        out->channel    = (int8_t)chan;
        out->battery_ok = (uint8_t)(bat ? 0 : 1);
        return true;
    }
    return false;
}

/* ---- Acurite 592TXR / 606TX (56-bit or 25-bit Manchester OOK) ------------- */
/*
 * 592TXR: T ≈ 200 µs, Manchester, 56 bits.
 *   byte[0] = device_id hi, byte[1] = device_id lo, byte[2] = channel+battery,
 *   byte[3] = temp_hi, byte[4] = temp_lo, byte[5] = humidity, byte[6] = checksum.
 *   Temp = ((byte[3]&0x1F)<<7 | byte[4]>>1) − 1000, in °F × 10 form.
 * 606TX: handled by decode_lacrosse() above.
 */
static bool decode_acurite(const uint16_t *w, size_t nw, pager_sensor_t *out)
{
    uint32_t T = est_T(w, nw, 100, 600);
    if (!T) return false;

    uint8_t hbuf[256];
    size_t nhb = to_hbits(w, nw, T, hbuf, sizeof(hbuf));
    if (nhb < 112) return false;

    for (size_t s = 0; s + 112 <= nhb; s += 2) {
        uint64_t lo = 0, hi = 0;
        if (!manch_decode(hbuf, nhb, s,      32, &hi)) continue;
        if (!manch_decode(hbuf, nhb, s + 64, 24, &lo)) continue;

        uint8_t b[7];
        for (int k = 0; k < 4; k++) b[k] = (uint8_t)(hi >> (24 - k*8));
        for (int k = 0; k < 3; k++) b[4+k] = (uint8_t)(lo >> (16 - k*8));

        /* Checksum: sum of bytes 0-5 & 0xFF */
        uint8_t sum = 0;
        for (int k = 0; k < 6; k++) sum += b[k];
        if (sum != b[6]) continue;

        uint16_t dev_id = (uint16_t)((b[0] << 8) | b[1]);
        uint8_t  chan   = (uint8_t)(((b[2] & 0xC0) >> 6) + 1);
        uint8_t  bat   = (uint8_t)((b[2] >> 5) & 1);
        int16_t  raw_t = (int16_t)(((uint16_t)(b[3] & 0x1F) << 7) | (b[4] >> 1));
        int16_t  tf10  = (int16_t)(raw_t - 1000);            /* °F × 10 */
        int16_t  tmp   = (int16_t)((int32_t)(tf10 - 320) * 5 / 9);  /* →°C × 10 */
        uint8_t  hum   = (uint8_t)(b[5] & 0x7F);

        if (hum > 100 || tmp < -500 || tmp > 700) continue;

        strlcpy(out->protocol, "ACURITE", sizeof(out->protocol));
        out->sensor_id  = dev_id;
        out->temp_c10   = tmp;
        out->humidity   = (int8_t)hum;
        out->channel    = (int8_t)chan;
        out->battery_ok = (uint8_t)(bat ? 0 : 1);
        return true;
    }
    return false;
}

/* ---- Generic FSK / GFSK sensor scan ----------------------------------------
 *
 * When CC1101 is in FSK9K6 or GFSK9K9 preset, GDO0 outputs demodulated NRZ.
 * T ≈ 1/data_rate.  Tries Oregon v3, then a heuristic sweep for temp/hum bytes.
 * Also handles 2.4 kbps FSK sensors (T ≈ 417 µs).
 */
static bool decode_fsk_sensor(const uint16_t *w, size_t nw, pager_sensor_t *out)
{
    /* FSK bit periods: 9600 bps → ~104 µs, 2400 bps → ~417 µs */
    uint32_t T = est_T(w, nw, 80, 500);
    if (!T) return false;

    /* Heuristic: at least 60 % of pulses should be short (1-3 × T) */
    unsigned short_cnt = 0;
    size_t check = nw < 60 ? nw : 60;
    for (size_t i = 0; i < check; i++)
        if (w[i] < T * 4) short_cnt++;
    if (short_cnt < (unsigned)(check * 60 / 100)) return false;

    /* Try Oregon v3 (most common GFSK sensor) */
    if (decode_oregon_v3(w, nw, T, out)) return true;

    /* Generic NRZ sweep: scan byte stream for valid temp+hum + simple checksum */
    uint8_t bytes[32];
    size_t nb = nrz_bytes(w, nw, T, bytes, sizeof(bytes));
    if (nb < 6) return false;

    for (size_t i = 2; i + 4 < nb; i++) {
        int16_t tmp = (int16_t)((int16_t)(bytes[i] << 8) | bytes[i+1]);
        uint8_t hum = bytes[i+2];
        if (tmp < -500 || tmp > 700 || hum > 100) continue;

        uint8_t sum_check = (uint8_t)(bytes[i] + bytes[i+1] + bytes[i+2]);
        uint8_t xor_check = (uint8_t)(bytes[i] ^ bytes[i+1] ^ bytes[i+2]);
        if (bytes[i+3] != sum_check && bytes[i+3] != xor_check &&
            bytes[i+3] != (uint8_t)(sum_check ^ 0xFF)) continue;

        strlcpy(out->protocol, "FSK-TEMP", sizeof(out->protocol));
        out->sensor_id  = (uint16_t)(i > 0 ? bytes[i-1] : 0);
        out->temp_c10   = tmp;
        out->humidity   = (int8_t)hum;
        out->channel    = -1;
        out->battery_ok = 0xFF;
        return true;
    }
    return false;
}

/* ---- Main entry point ------------------------------------------------------ */

bool pager_sensor_decode(const uint16_t *w, size_t n, pager_sensor_t *out)
{
    if (!w || !out || n < 20) return false;
    memset(out, 0, sizeof(*out));
    out->temp_c10   = SENSOR_TEMP_INVALID;
    out->humidity   = SENSOR_HUM_INVALID;
    out->channel    = -1;
    out->battery_ok = 0xFF;

    /* OOK protocols — most common first */
    if (decode_nexus(w, n, out))      return true;  /* Nexus/Rubicson/Alecto   */
    if (decode_wh2(w, n, out))        return true;  /* Fine Offset WH2 family  */
    if (decode_oregon_v2(w, n, out))  return true;  /* Oregon Scientific v2.1  */
    if (decode_lacrosse(w, n, out))   return true;  /* LaCrosse TX141 / 606TX  */
    if (decode_acurite(w, n, out))    return true;  /* Acurite 592TXR          */
    if (decode_hideki(w, n, out))     return true;  /* Hideki/TFA/Cresta       */

    /* FSK/GFSK protocols (needs CC1101 in FSK preset) */
    if (decode_fsk_sensor(w, n, out)) return true;  /* Oregon v3 + generic FSK */

    return false;
}

#endif /* RF_SENSOR_ENABLE */
