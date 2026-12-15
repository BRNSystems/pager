#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

/*
 * Fixed-code (non-rolling) 433 MHz PWM decoder/encoder, covering the family
 * of cheap tri-state/binary remote encoders behind most sockets, doorbells,
 * PIRs and garage/barrier remotes: one short pulse T, a sync pair, then 24
 * data bits, each an (n*T on, m*T off) pair whose ratio tells 0 from 1, sent
 * several times back to back. "Princeton"/EV1527 is the best known member
 * and the only one named individually; the rest are told apart only by
 * their pulse-ratio table (modeled on the common rc-switch-style protocol
 * set) and labelled generically (FIXED-B..). These are best-effort ratios
 * for a widely used *family* of chips, not a guarantee of exact
 * byte-for-byte compatibility with every specific part number.
 *
 * Nothing here touches the radio; it only looks at / produces the same raw
 * pulse-width arrays pager_ook.c captures and replays. Rolling-code remotes
 * (most modern car keys, many newer garage openers) are deliberately out of
 * scope: a fixed decode/replay of those does not open anything and this
 * project does not attempt to defeat rolling codes.
 */

#define PAGER_RFCODE_BITS       24U
#define PAGER_RFCODE_NAME_LEN   12U

typedef struct {
    char name[PAGER_RFCODE_NAME_LEN];
    uint32_t code;       /* payload, MSB first (may be 12 or 24 bits depending on protocol) */
    uint32_t pulse_us;   /* base pulse width T this frame was sent at */
    unsigned repeats;    /* back-to-back identical frames found */
    unsigned bits;       /* bit count (12 or 24) */
} pager_rfcode_match_t;

/* Scan widths_us (alternating on/off, starting "on") for the longest run of
 * identical repeated frames in any known protocol. Returns false if none
 * matched. */
bool pager_rfcode_decode(const uint16_t *widths_us, size_t count,
                         pager_rfcode_match_t *out);

/* Build `repeats` back-to-back frames for a 24-bit code in the named
 * protocol (case-insensitive) at the given base pulse width. Returns the
 * number of widths written, or 0 if the protocol is unknown or the buffer
 * is too small. */
size_t pager_rfcode_encode(const char *protocol_name, uint32_t code24,
                           uint32_t pulse_us, unsigned repeats,
                           uint16_t *out_widths_us, size_t max_widths);

/* Comma-separated list of known protocol names, for HELP/error text. */
const char *pager_rfcode_protocol_names(void);
