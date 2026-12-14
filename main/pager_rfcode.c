#include "pager_rfcode.h"

#include <stdio.h>
#include <string.h>

#include "pager_config.h"

#define FRAME_WIDTHS  (2U + PAGER_RFCODE_BITS * 2U) /* sync pair + 24 bit pairs */
#define MIN_PULSE_US  60U
#define MAX_PULSE_US  1500U

typedef struct {
    const char *name;
    uint32_t sync_on_mult, sync_off_mult;
    uint32_t zero_on_mult, zero_off_mult;
    uint32_t one_on_mult, one_off_mult;
} protocol_def_t;

/*
 * Ratio table for the common fixed-code PWM family (one short pulse T; sync
 * and each data bit are an on/off pair expressed as a multiple of T). Only
 * PRINCETON (PT2262/EV1527) is a widely documented, named standard; the
 * others are generic ratio variants seen across similar cheap encoders,
 * kept broad on purpose with a wide decode tolerance rather than claiming
 * exact compatibility with one specific chip.
 */
static const protocol_def_t protocols[] = {
    {"PRINCETON", 1, 31, 1, 3, 3, 1},
    {"FIXED-B",   1, 10, 1, 2, 2, 1},
    {"FIXED-C",   1,  6, 1, 3, 3, 1},
    {"FIXED-D",   2, 62, 1, 6, 6, 1},
};
#define PROTOCOL_COUNT (sizeof(protocols) / sizeof(protocols[0]))

static bool within_pct(uint32_t value, uint32_t target, unsigned pct)
{
    uint32_t tol = (target * pct) / 100U;
    if (tol < 1U)
        tol = 1U;
    return value + tol >= target && value <= target + tol;
}

/* Decode one 24-bit frame starting right after a sync pair at widths_us[at]. */
static bool decode_frame(const uint16_t *widths_us, size_t count, size_t at,
                         const protocol_def_t *p, uint32_t pulse_us,
                         uint32_t *out_code)
{
    if (at + PAGER_RFCODE_BITS * 2U > count)
        return false;
    uint32_t code = 0;
    for (unsigned bit = 0; bit < PAGER_RFCODE_BITS; bit++) {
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

        unsigned repeats = 1U;
        size_t j = i + 2U + PAGER_RFCODE_BITS * 2U;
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
            j += 2U + PAGER_RFCODE_BITS * 2U;
        }

        if (repeats > best_repeats) {
            best_repeats = repeats;
            best_code = code;
            best_pulse = pulse_us;
        }
    }

    if (best_repeats == 0U)
        return false;
    out->code = best_code;
    out->pulse_us = best_pulse;
    out->repeats = best_repeats;
    strlcpy(out->name, p->name, sizeof(out->name));
    return true;
}

bool pager_rfcode_decode(const uint16_t *widths_us, size_t count,
                         pager_rfcode_match_t *out)
{
    if (!widths_us || !out || count < FRAME_WIDTHS)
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

size_t pager_rfcode_encode(const char *protocol_name, uint32_t code24,
                           uint32_t pulse_us, unsigned repeats,
                           uint16_t *out_widths_us, size_t max_widths)
{
    if (!protocol_name || !out_widths_us || !pulse_us || !repeats)
        return 0U;
    const protocol_def_t *p = NULL;
    for (size_t i = 0; i < PROTOCOL_COUNT; i++) {
        if (!strcasecmp(protocol_name, protocols[i].name)) {
            p = &protocols[i];
            break;
        }
    }
    if (!p)
        return 0U;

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
        if (idx + FRAME_WIDTHS > max_widths)
            break;
        out_widths_us[idx++] = (uint16_t)(pulse_us * p->sync_on_mult);
        out_widths_us[idx++] = (uint16_t)(pulse_us * p->sync_off_mult);
        for (int bit = (int)PAGER_RFCODE_BITS - 1; bit >= 0; bit--) {
            bool is_one = ((code24 >> bit) & 1U) != 0U;
            out_widths_us[idx++] = (uint16_t)(pulse_us *
                (is_one ? p->one_on_mult : p->zero_on_mult));
            out_widths_us[idx++] = (uint16_t)(pulse_us *
                (is_one ? p->one_off_mult : p->zero_off_mult));
        }
    }
    return idx;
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
