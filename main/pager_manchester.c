#include "pager_manchester.h"
#include "pager_config.h"

#if RF_MANCHESTER_ENABLE

#include <string.h>

#define MANCH_MIN_T_US    80U
#define MANCH_MAX_T_US    3000U
#define MANCH_HIST_BINS   64U
#define MANCH_HIST_STEP   ((MANCH_MAX_T_US - MANCH_MIN_T_US) / MANCH_HIST_BINS)
#define MANCH_TOL_PCT     35U
#define MANCH_MIN_REPEATS 2U
#define MANCH_HB_MAX      2048U

/* Find the fundamental pulse period T by histogram peak of all widths. */
static uint32_t find_T(const uint16_t *widths, size_t count)
{
    uint32_t hist[MANCH_HIST_BINS] = {0};
    uint32_t sum[MANCH_HIST_BINS]  = {0};

    for (size_t i = 0; i < count; i++) {
        uint32_t w = widths[i];
        if (w < MANCH_MIN_T_US || w > MANCH_MAX_T_US)
            continue;
        unsigned bin = (w - MANCH_MIN_T_US) / MANCH_HIST_STEP;
        if (bin >= MANCH_HIST_BINS)
            bin = MANCH_HIST_BINS - 1U;
        hist[bin]++;
        sum[bin] += w;
    }

    uint32_t peak = 0;
    unsigned peak_bin = 0;
    for (unsigned b = 0; b < MANCH_HIST_BINS; b++) {
        if (hist[b] > peak) {
            peak = hist[b];
            peak_bin = b;
        }
    }
    return peak ? sum[peak_bin] / hist[peak_bin] : 0U;
}

static bool in_pct(uint32_t v, uint32_t target, unsigned pct)
{
    uint32_t tol = (target * pct) / 100U;
    if (!tol) tol = 1U;
    return v + tol >= target && v <= target + tol;
}

/*
 * Expand the OOK width stream into half-bits (each half-bit = T duration).
 * levels[i] = 1 if the half-bit period is carrier-on (high), 0 if off.
 * Short pulse (≈T)   → one half-bit at this level.
 * Long pulse  (≈2T)  → two consecutive half-bits at this level.
 * Any pulse outside ±35 % of T or 2T stops the expansion.
 */
static size_t to_halfbits(const uint16_t *widths, size_t count,
                           uint32_t T_us, uint8_t *levels, size_t max_hb)
{
    size_t nhb = 0;
    for (size_t i = 0; i < count && nhb < max_hb; i++) {
        uint32_t w = widths[i];
        uint8_t lv = (i & 1U) ? 0U : 1U; /* even index = ON = high */
        if (in_pct(w, T_us, MANCH_TOL_PCT)) {
            levels[nhb++] = lv;
        } else if (in_pct(w, T_us * 2U, MANCH_TOL_PCT)) {
            if (nhb + 2U > max_hb)
                break;
            levels[nhb++] = lv;
            levels[nhb++] = lv;
        } else {
            break;
        }
    }
    return nhb;
}

/*
 * IEEE 802.3 Manchester decode from the half-bit level stream.
 * First half HIGH → bit 0.  First half LOW → bit 1.
 * With invert=true: first half HIGH → bit 1 (G.E. Thomas convention).
 */
static bool decode_word(const uint8_t *lv, size_t nhb, unsigned start,
                         unsigned nbits, bool invert, uint32_t *out)
{
    if ((size_t)(start + nbits * 2U) > nhb)
        return false;
    uint32_t code = 0;
    for (unsigned i = 0; i < nbits; i++) {
        unsigned first = lv[start + i * 2U];
        unsigned bit   = (first == 0U) ? 1U : 0U;
        if (invert)
            bit ^= 1U;
        code = (code << 1) | bit;
    }
    *out = code;
    return true;
}

bool pager_manchester_decode(const uint16_t *widths_us, size_t count,
                              pager_rfcode_match_t *out)
{
    if (!widths_us || !out || count < 24U)
        return false;

    uint32_t T = find_T(widths_us, count);
    if (!T)
        return false;

    static uint8_t hb[MANCH_HB_MAX];
    size_t nhb = to_halfbits(widths_us, count, T, hb, MANCH_HB_MAX);
    if (nhb < 24U)
        return false;

    static const unsigned try_bits[] = {12U, 24U, 32U};
    pager_rfcode_match_t best = {0};
    bool found = false;

    for (unsigned pi = 0; pi < 2U; pi++) {       /* polarity */
        for (unsigned bi = 0; bi < 3U; bi++) {   /* bit width */
            unsigned nbits    = try_bits[bi];
            unsigned frame_hb = nbits * 2U;
            if (nhb < frame_hb)
                continue;
            for (unsigned start = 0; start <= 1U; start++) {
                if ((size_t)(start + frame_hb) > nhb)
                    continue;
                uint32_t code;
                if (!decode_word(hb, nhb, start, nbits, pi != 0U, &code))
                    continue;
                unsigned repeats = 1U;
                unsigned pos = start + frame_hb;
                while ((size_t)(pos + frame_hb) <= nhb) {
                    uint32_t code2;
                    if (decode_word(hb, nhb, pos, nbits, pi != 0U, &code2) &&
                        code2 == code) {
                        repeats++;
                        pos += frame_hb;
                    } else {
                        break;
                    }
                }
                if (repeats >= MANCH_MIN_REPEATS &&
                    (!found || repeats > best.repeats)) {
                    best.code    = code;
                    best.pulse_us = T;
                    best.repeats  = repeats;
                    best.bits     = nbits;
                    if (nbits == 12U)
                        strlcpy(best.name, "NICE-FLO-M", sizeof(best.name));
                    else if (nbits == 24U)
                        strlcpy(best.name, "CAME-FIB-M", sizeof(best.name));
                    else
                        strlcpy(best.name, "MANCH-32", sizeof(best.name));
                    found = true;
                }
            }
        }
    }
    if (found)
        *out = best;
    return found;
}

size_t pager_manchester_encode(const char *protocol_name, uint32_t code,
                                uint32_t pulse_us, unsigned repeats,
                                uint16_t *out_widths_us, size_t max_widths)
{
    if (!protocol_name || !out_widths_us || !pulse_us || !repeats)
        return 0U;

    unsigned nbits = 24U;
    if (!strcasecmp(protocol_name, "NICE-FLO-M"))
        nbits = 12U;
    else if (!strcasecmp(protocol_name, "MANCH-32"))
        nbits = 32U;

    /* Build the half-bit level sequence: 8-bit preamble + data */
    uint8_t hb[2U * (8U + 32U)];
    size_t nhb = 0;

    /* Preamble: 8 × bit-0 (HI then LO) */
    for (unsigned p = 0; p < 8U; p++) {
        hb[nhb++] = 1U;
        hb[nhb++] = 0U;
    }
    /* Data bits MSB first: 0 → HI,LO ; 1 → LO,HI */
    for (int b = (int)nbits - 1; b >= 0; b--) {
        unsigned bit = (code >> (unsigned)b) & 1U;
        hb[nhb++] = bit ? 0U : 1U;
        hb[nhb++] = bit ? 1U : 0U;
    }

    /* Convert half-bit stream to on/off widths, merging consecutive same-level half-bits. */
    size_t idx = 0;
    for (unsigned r = 0; r < repeats; r++) {
        uint8_t  cur_lv  = hb[0];
        uint32_t cur_dur = pulse_us;
        for (size_t h = 1; h < nhb; h++) {
            if (hb[h] == cur_lv) {
                cur_dur += pulse_us;
            } else {
                if (idx >= max_widths)
                    return idx;
                out_widths_us[idx++] = (uint16_t)(cur_dur > 0xFFFFU ? 0xFFFFU : cur_dur);
                cur_lv  = hb[h];
                cur_dur = pulse_us;
            }
        }
        if (idx < max_widths)
            out_widths_us[idx++] = (uint16_t)(cur_dur > 0xFFFFU ? 0xFFFFU : cur_dur);
    }
    return idx;
}

#endif /* RF_MANCHESTER_ENABLE */
