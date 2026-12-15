#include "pager_rfcode.h"

#include <stdio.h>
#include <string.h>

#include "pager_config.h"

#define FRAME_WIDTHS_MIN  (2U + 12U * 2U) /* sync pair + smallest (12-bit) frame */
#define MIN_PULSE_US  60U
#define MAX_PULSE_US  1500U

typedef struct {
    const char *name;
    uint32_t sync_on_mult, sync_off_mult;
    uint32_t zero_on_mult, zero_off_mult;
    uint32_t one_on_mult, one_off_mult;
    unsigned bits; /* 0 → use PAGER_RFCODE_BITS (24) */
} protocol_def_t;

/*
 * Ratio table for fixed-code OOK/PWM remotes (one short pulse T; sync and
 * each data bit are an on/off pair expressed as multiples of T).
 *
 * "Princeton"/PT2262/EV1527 is the best-documented 24-bit standard.
 * CAME, NICE, BFT and similar European barrier/gate protocols use 12-bit
 * codes with different timing ratios. The others are generic ratio variants
 * seen across cheap encoders of the same family.
 *
 * bits == 0 means 24 (PAGER_RFCODE_BITS).
 * Wide tolerance (RF_PRINCETON_TOLERANCE_PCT) is applied to all entries.
 */
static const protocol_def_t protocols[] = {
    /* ---- 24-bit PWM family ---- */
    {"PRINCETON", 1, 31, 1, 3, 3, 1, 0},   /* PT2262 / EV1527 */
    {"HT6P20B",   1, 43, 1, 3, 3, 1, 0},   /* HT6P20B: longer sync gap */
    {"SMC5326",   1, 32, 1, 2, 2, 1, 0},   /* SMC5326 / SMC918 */
    {"FIXED-B",   1, 10, 1, 2, 2, 1, 0},
    {"FIXED-C",   1,  6, 1, 3, 3, 1, 0},
    {"FIXED-D",   2, 62, 1, 6, 6, 1, 0},
    /* ---- 12-bit European barrier/gate family ---- */
    {"CAME",      1, 71, 1, 3, 3, 1, 12},  /* CAME 12-bit (T≈320 µs) */
    {"NICE",      2,  2, 2, 1, 1, 2, 12},  /* NICE/BFT bi-phase 12-bit */
    /* ---- Additional PWM fixed-code protocols ---- */
    {"NICE-FLO",  1, 33, 1, 2, 2, 1, 12},  /* NICE FLO 12-bit  T≈500 µs */
    {"HT12E",     1, 71, 1, 3, 3, 1, 12},  /* HT12E 12-bit (same sync class as CAME) */
    {"KANGTAI",   1, 25, 1, 2, 2, 1, 12},  /* Kangtai/KEELOQ clone 12-bit */
    {"AIRFORCE",  2, 46, 1, 3, 3, 1, 12},  /* Airforce 12-bit barrier */
    {"DOITRAND",  1, 10, 1, 2, 2, 1, 12},  /* Doitrand 12-bit short sync */
    {"CAME24",    1, 36, 1, 3, 3, 1,  0},  /* CAME 24-bit long-sync variant */
    {"CAME-TWIN", 1, 71, 1, 2, 2, 1,  0},  /* CAME twin-button 24-bit */
    {"GIBIDI",    1, 32, 1, 3, 3, 1,  0},  /* Gibidi/Nixia/Brink 24-bit */
    {"CLEMSA",    1, 25, 1, 3, 3, 1,  0},  /* Clemsa/Doorhan 24-bit */
    {"NICE24",    2,  2, 2, 1, 1, 2,  0},  /* NICE 24-bit bi-phase */
    {"BETT",      1, 36, 1, 2, 2, 1,  0},  /* Bett 24-bit */
    {"LINEAR",    1, 20, 1, 2, 2, 1,  0},  /* Linear/Multi-code 24-bit */
    {"INFRA",     2, 10, 1, 2, 2, 1,  0},  /* Infra 24-bit long sync */
    {"SOMMER",    1, 10, 1, 1, 1, 3,  0},  /* Sommer 24-bit (inverted timing) */
    {"FIXED-E",   1, 15, 1, 3, 3, 1,  0},  /* generic 1T/15T sync */
    {"FIXED-F",   1, 20, 1, 3, 3, 1,  0},  /* generic 1T/20T sync */
    {"FIXED-G",   1, 25, 1, 3, 3, 1,  0},  /* generic 1T/25T sync */
    {"FIXED-H",   3,  3, 1, 3, 3, 1,  0},  /* 3T/3T sync variant */
    {"FIXED-I",   1,  8, 1, 2, 2, 1,  0},  /* 1T/8T short sync */
    /* ---- rc-switch's remaining two numbered protocols (3 and 5; 1/2/4/7
     * above are already equivalent to FIXED-B/FIXED-C/FIXED-D/PRINCETON,
     * same widely-reused "rc-switch"/"sc5262"-style ratio tables found in
     * countless cheap sockets, doorbells and PIRs) ---- */
    {"RCSWITCH3", 30, 71, 4, 11, 9, 6,  0}, /* rc-switch protocol 3 */
    {"RCSWITCH5",  6, 14, 1,  2, 2, 1,  0}, /* rc-switch protocol 5 */
    /* ---- more generic 24-bit PWM ratio variants: same rationale as
     * FIXED-B..I above, broadening the odds of matching some cheap
     * encoder this table doesn't have a specific name for ---- */
    {"FIXED-J",   1, 12, 1,  4, 4, 1,  0},
    {"FIXED-K",   1, 18, 1,  2, 3, 1,  0},
    {"FIXED-L",   1, 24, 1,  3, 2, 1,  0},
    {"FIXED-M",   2, 20, 1,  2, 2, 1,  0},
    {"FIXED-N",   4,  4, 1,  3, 3, 1,  0},  /* symmetric sync */
    {"FIXED-O",   1, 36, 1,  3, 3, 1,  0},
    {"FIXED-P",   1, 40, 1,  2, 2, 1,  0},
    {"FIXED-Q",   3, 30, 1,  3, 3, 1,  0},
    {"FIXED-R",   1, 50, 1,  4, 4, 1,  0},
    {"FIXED-S",   1,  9, 1,  2, 2, 1,  0},  /* very short sync */
    {"FIXED-T",   5,  5, 1,  2, 2, 1,  0},  /* symmetric sync */
    /* ---- more generic 12-bit ratio variants, same rationale, for the
     * CAME/NICE-style short European barrier/gate family ---- */
    {"FIXED-U12", 1, 20, 1,  2, 2, 1, 12},
    {"FIXED-V12", 1, 45, 1,  3, 3, 1, 12},
    {"FIXED-W12", 2, 30, 1,  2, 2, 1, 12},
};
#define PROTOCOL_COUNT (sizeof(protocols) / sizeof(protocols[0]))

static bool within_pct(uint32_t value, uint32_t target, unsigned pct)
{
    uint32_t tol = (target * pct) / 100U;
    if (tol < 1U)
        tol = 1U;
    return value + tol >= target && value <= target + tol;
}

/* Decode one frame starting right after a sync pair at widths_us[at]. */
static bool decode_frame(const uint16_t *widths_us, size_t count, size_t at,
                         const protocol_def_t *p, uint32_t pulse_us,
                         uint32_t *out_code)
{
    unsigned nbits = p->bits ? p->bits : PAGER_RFCODE_BITS;
    if (at + nbits * 2U > count)
        return false;
    uint32_t code = 0;
    for (unsigned bit = 0; bit < nbits; bit++) {
        uint32_t on = widths_us[at + bit * 2U];
        uint32_t off = widths_us[at + bit * 2U + 1U];
        bool is_one;
        if (within_pct(on, pulse_us * p->zero_on_mult, RF_PRINCETON_TOLERANCE_PCT) &&
            within_pct(off, pulse_us * p->zero_off_mult, RF_PRINCETON_TOLERANCE_PCT)) {
            is_one = false;
        } else if (within_pct(on, pulse_us * p->one_on_mult, RF_PRINCETON_TOLERANCE_PCT) &&
                   within_pct(off, pulse_us * p->one_off_mult, RF_PRINCETON_TOLERANCE_PCT)) {
            is_one = true;
        } else {
            return false;
        }
        code = (code << 1) | (is_one ? 1U : 0U);
    }
    *out_code = code;
    return true;
}

static bool decode_with(const uint16_t *widths_us, size_t count,
                        const protocol_def_t *p, pager_rfcode_match_t *out)
{
    uint32_t best_code = 0, best_pulse = 0;
    unsigned best_repeats = 0;
    size_t best_start = 0, best_len = 0;
    /* Every matched run (start, end, code) so the trim span can cover all the
     * repeated bursts of the winning code, not only the longest unbroken one. */
    struct { size_t start, end; uint32_t code; } runs[24];
    unsigned nruns = 0;

    for (size_t i = 0; i + 1U < count; i++) {
        uint32_t on = widths_us[i];
        uint32_t off = widths_us[i + 1U];
        if (on < p->sync_on_mult || on % p->sync_on_mult != 0U)
            continue; /* cheap pre-filter; real check is the tolerance below */
        uint32_t pulse_us = on / p->sync_on_mult;
        if (pulse_us < MIN_PULSE_US || pulse_us > MAX_PULSE_US)
            continue;
        if (!within_pct(off, pulse_us * p->sync_off_mult, RF_PRINCETON_TOLERANCE_PCT))
            continue;

        uint32_t code;
        if (!decode_frame(widths_us, count, i + 2U, p, pulse_us, &code))
            continue;

        unsigned nbits = p->bits ? p->bits : PAGER_RFCODE_BITS;
        unsigned repeats = 1U;
        size_t j = i + 2U + nbits * 2U;
        while (j + 1U < count) {
            uint32_t on2 = widths_us[j];
            uint32_t off2 = widths_us[j + 1U];
            if (!within_pct(on2, pulse_us * p->sync_on_mult, RF_PRINCETON_TOLERANCE_PCT) ||
                !within_pct(off2, pulse_us * p->sync_off_mult, RF_PRINCETON_TOLERANCE_PCT))
                break;
            uint32_t code2;
            if (!decode_frame(widths_us, count, j + 2U, p, pulse_us, &code2) ||
                code2 != code)
                break;
            repeats++;
            j += 2U + nbits * 2U;
        }

        if (nruns < sizeof(runs) / sizeof(runs[0])) {
            runs[nruns].start = i;
            runs[nruns].end = j;
            runs[nruns].code = code;
            nruns++;
        }
        if (repeats > best_repeats) {
            best_repeats = repeats;
            best_code = code;
            best_pulse = pulse_us;
            best_start = i;
            best_len = j - i;
        }

        /* Skip past the full matched run to avoid re-processing it */
        i = j - 1U;
    }

    if (best_repeats == 0U)
        return false;
    /* Widen the kept span to the first and last run carrying the winning code:
     * remotes often send several bursts separated by a longer gap, and the
     * decoder run only covers one of them. */
    size_t span_start = best_start, span_end = best_start + best_len;
    for (unsigned r = 0; r < nruns; r++) {
        if (runs[r].code != best_code)
            continue;
        if (runs[r].start < span_start) span_start = runs[r].start;
        if (runs[r].end > span_end) span_end = runs[r].end;
    }
    out->code = best_code;
    out->pulse_us = best_pulse;
    out->repeats = best_repeats;
    out->start = span_start;
    out->len = span_end - span_start;
    out->bits = p->bits ? p->bits : PAGER_RFCODE_BITS;
    strlcpy(out->name, p->name, sizeof(out->name));
    return true;
}

bool pager_rfcode_decode(const uint16_t *widths_us, size_t count,
                         pager_rfcode_match_t *out)
{
    if (!widths_us || !out || count < FRAME_WIDTHS_MIN)
        return false;

    pager_rfcode_match_t best = {0};
    bool found = false;
    for (size_t p = 0; p < PROTOCOL_COUNT; p++) {
        pager_rfcode_match_t m;
        if (decode_with(widths_us, count, &protocols[p], &m) &&
            (!found || m.repeats > best.repeats)) {
            best = m;
            found = true;
        }
    }
    if (found)
        *out = best;
    return found;
}

static const protocol_def_t *find_protocol(const char *name)
{
    if (!name)
        return NULL;
    for (size_t i = 0; i < PROTOCOL_COUNT; i++) {
        if (!strcasecmp(name, protocols[i].name))
            return &protocols[i];
    }
    return NULL;
}

size_t pager_rfcode_encode(const char *protocol_name, uint32_t code24,
                           uint32_t pulse_us, unsigned repeats,
                           uint16_t *out_widths_us, size_t max_widths)
{
    if (!protocol_name || !out_widths_us || !pulse_us || !repeats)
        return 0U;
    const protocol_def_t *p = find_protocol(protocol_name);
    if (!p)
        return 0U;

    unsigned enc_bits = p->bits ? p->bits : PAGER_RFCODE_BITS;
    size_t frame_widths = 2U + enc_bits * 2U;

    uint32_t mults[6] = {p->sync_on_mult, p->sync_off_mult, p->zero_on_mult,
                        p->zero_off_mult, p->one_on_mult, p->one_off_mult};
    uint32_t max_mult = 0;
    for (size_t i = 0; i < 6U; i++)
        if (mults[i] > max_mult)
            max_mult = mults[i];
    if (pulse_us * max_mult > 0xFFFFU)
        return 0U;

    size_t idx = 0;
    for (unsigned r = 0; r < repeats; r++) {
        if (idx + frame_widths > max_widths)
            break;
        out_widths_us[idx++] = (uint16_t)(pulse_us * p->sync_on_mult);
        out_widths_us[idx++] = (uint16_t)(pulse_us * p->sync_off_mult);
        for (int bit = (int)enc_bits - 1; bit >= 0; bit--) {
            bool is_one = ((code24 >> bit) & 1U) != 0U;
            out_widths_us[idx++] = (uint16_t)(pulse_us *
                (is_one ? p->one_on_mult : p->zero_on_mult));
            out_widths_us[idx++] = (uint16_t)(pulse_us *
                (is_one ? p->one_off_mult : p->zero_off_mult));
        }
    }
    return idx;
}

int pager_rfcode_protocol_bits(const char *protocol_name)
{
    const protocol_def_t *p = find_protocol(protocol_name);
    return p ? (int)(p->bits ? p->bits : PAGER_RFCODE_BITS) : -1;
}

size_t pager_rfcode_encode_stream(const char *protocol_name,
                                  const uint8_t *bits, size_t nbits,
                                  uint32_t pulse_us,
                                  uint16_t *out_widths_us, size_t max_widths)
{
    if (!out_widths_us || max_widths < 2U || !pulse_us)
        return 0U;
    const protocol_def_t *p = find_protocol(protocol_name);
    if (!p)
        return 0U;

    uint32_t mults[6] = {p->sync_on_mult, p->sync_off_mult, p->zero_on_mult,
                        p->zero_off_mult, p->one_on_mult, p->one_off_mult};
    for (size_t i = 0; i < 6U; i++)
        if (pulse_us * mults[i] > 0xFFFFU)
            return 0U;

    size_t idx = 0;
    out_widths_us[idx++] = (uint16_t)(pulse_us * p->sync_on_mult);
    out_widths_us[idx++] = (uint16_t)(pulse_us * p->sync_off_mult);
    for (size_t b = 0; b < nbits && idx + 2U <= max_widths; b++) {
        bool is_one = bits && bits[b] != 0U;
        out_widths_us[idx++] = (uint16_t)(pulse_us *
            (is_one ? p->one_on_mult : p->zero_on_mult));
        out_widths_us[idx++] = (uint16_t)(pulse_us *
            (is_one ? p->one_off_mult : p->zero_off_mult));
    }
    return idx;
}

/*
 * Binary de Bruijn sequence B(2, bits), generated with the standard FKM
 * (Fredricksen-Kessler-Maiorana) construction: recursively extend a
 * "prenecklace" a[1..t], and whenever its length t reaches `bits` and
 * divides evenly into the current period p, its first p symbols are a
 * fragment of the sequence. Concatenating every such fragment in the
 * order they're generated yields the full cyclic sequence of length
 * 2^bits. This is the same classic algorithm Flipper Zero's own
 * de-Bruijn bruteforce is built on; recursion depth is bounded by
 * `bits` (capped well below any stack concern by RF_BRUTE_MAX_BITS).
 */
static void debruijn_db(uint8_t *a, uint8_t *seq, size_t *seq_len,
                        unsigned bits, unsigned t, unsigned p)
{
    if (t > bits) {
        if (bits % p == 0U) {
            for (unsigned i = 1; i <= p; i++)
                seq[(*seq_len)++] = a[i];
        }
        return;
    }
    a[t] = a[t - p];
    debruijn_db(a, seq, seq_len, bits, t + 1U, p);
    for (unsigned j = (unsigned)a[t - p] + 1U; j < 2U; j++) {
        a[t] = (uint8_t)j;
        debruijn_db(a, seq, seq_len, bits, t + 1U, t);
    }
}

bool pager_rfcode_debruijn_bits(unsigned bits, uint8_t *out_bits,
                                size_t max_bits, size_t *out_len)
{
    if (!bits || bits > 24U || !out_bits || !out_len)
        return false;
    size_t cyclic_len = (size_t)1U << bits;
    size_t linear_len = cyclic_len + bits - 1U;
    if (max_bits < linear_len)
        return false;

    uint8_t a[25] = {0}; /* a[0..bits], all start at 0 */
    size_t n = 0;
    debruijn_db(a, out_bits, &n, bits, 1U, 1U);
    if (n != cyclic_len)
        return false; /* shouldn't happen; defensive */

    /* Linearise: append the first (bits-1) symbols again so every
     * bits-wide window, including the ones that would otherwise wrap
     * past the end, appears somewhere without wraparound. */
    for (unsigned i = 0; i < bits - 1U; i++)
        out_bits[n++] = out_bits[i];
    *out_len = n;
    return true;
}

#define RF_ROLLING_MIN_PULSES              60U  /* ~30 bits: past any fixed-code protocol here */
#define RF_ROLLING_MIN_DIGITAL_FRACTION_PCT 55U /* how much of the train must look "bit-shaped" */

bool pager_rfcode_rolling_hint(const uint16_t *widths_us, size_t count,
                               char *reason, size_t reason_len)
{
    if (!widths_us || count < RF_ROLLING_MIN_PULSES)
        return false;

    /* Base unit candidate: the smallest pulse that isn't implausibly short. */
    uint32_t base = 0xFFFFFFFFU;
    for (size_t i = 0; i < count; i++) {
        if (widths_us[i] >= MIN_PULSE_US && widths_us[i] < base)
            base = widths_us[i];
    }
    if (base == 0xFFFFFFFFU || base > MAX_PULSE_US)
        return false;

    size_t digital = 0;
    for (size_t i = 0; i < count; i++) {
        for (unsigned k = 1; k <= 8U; k++) {
            if (within_pct(widths_us[i], base * k, RF_PRINCETON_TOLERANCE_PCT)) {
                digital++;
                break;
            }
        }
    }
    if (digital * 100U < count * RF_ROLLING_MIN_DIGITAL_FRACTION_PCT)
        return false; /* too irregular to call it a real bitstream, let alone rolling */

    /*
     * Named guess, not a decode: KeeLoq's over-the-air frame (a fixed
     * 32-bit serial + 32-bit encrypted counter/button block, plus a
     * couple of status/parity bits) is consistently cited across public
     * documentation as ~64-70 bits once preamble/guard bits settle out,
     * and KeeLoq is by far the most common rolling-code chip behind
     * garage/gate/car remotes that would otherwise land in this
     * detector. A match in that band is called out by name; anything
     * else that still looks bit-shaped but isn't fixed-code just gets
     * the generic message below -- naming a *specific* protocol outside
     * that one reasonably-well-grounded band would be guessing dressed
     * up as a fact, which this project tries hard not to do.
     */
    unsigned approx_bits = (unsigned)(count / 2U);
    const char *family = (approx_bits >= 60U && approx_bits <= 70U)
                          ? "KeeLoq-shaped (most common rolling-code chip at this frame length)"
                          : "unidentified rolling-code shape";

    if (reason && reason_len)
        snprintf(reason, reason_len,
                 "~%u bits, base~%luus, %s, no fixed-code match",
                 approx_bits, (unsigned long)base, family);
    return true;
}

const char *pager_rfcode_protocol_names(void)
{
    static char names[PROTOCOL_COUNT * (PAGER_RFCODE_NAME_LEN + 1U)];
    if (!names[0]) {
        size_t pos = 0;
        for (size_t i = 0; i < PROTOCOL_COUNT; i++) {
            int n = snprintf(names + pos, sizeof(names) - pos, "%s%s",
                             i ? "," : "", protocols[i].name);
            if (n > 0)
                pos += (size_t)n;
        }
    }
    return names;
}
