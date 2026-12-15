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
    size_t start;        /* index of the first matched width in the input */
    size_t len;          /* widths covered by the matched repeats (0 = unknown) */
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

/*
 * De Bruijn-sequence keyspace coverage: the same trick Flipper Zero's
 * fixed-code bruteforce uses. Walking every n-bit code as its own
 * discrete sync+frame transmission takes 2^n full frames; many cheap
 * fixed-code receiver chips, however, just continuously shift incoming
 * bits through a comparator register and fire as soon as any n
 * consecutive bits match the stored code -- they don't require a fresh
 * sync pulse before every comparison window. For a receiver shaped like
 * that, one continuous bitstream whose every n-bit window is a distinct
 * value (a de Bruijn sequence B(2,n), length 2^n, linearised to
 * 2^n + n - 1 bits so no window wraps) covers the whole n-bit keyspace
 * in roughly 1/n the transmission time of sending each code as its own
 * framed transmission. This is a real, well-understood combinatorial
 * trick (nothing RF-specific or uncertain about the sequence itself);
 * what's a genuine assumption is that the *target* decodes that way --
 * it won't help against a receiver that insists on a fresh sync pulse
 * (or a specific repeat count) before each comparison, and it is of
 * course still only for a fixed code, never a rolling one.
 */

/* Fills out_bits[0..*out_len) with the linearised de Bruijn sequence
 * B(2, bits) (length 2^bits + bits - 1). out_bits must hold at least
 * that many bytes (each 0 or 1). Returns false if bits is 0, too large
 * for max_bits, or the buffer is too small. */
bool pager_rfcode_debruijn_bits(unsigned bits, uint8_t *out_bits,
                                size_t max_bits, size_t *out_len);

/* Encodes a raw 0/1 bit array as ONE continuous transmission in the
 * named protocol: a single leading sync pair, then one on/off pulse
 * pair per bit, with no sync or gap re-inserted between bits -- unlike
 * pager_rfcode_encode(), which frames and repeats a single fixed code.
 * Returns the number of widths written, or 0 on an unknown protocol or
 * a buffer too small for even the sync pair. Truncates (rather than
 * failing) if out_widths_us is too small for every bit; the caller
 * should size it for 2 + 2*nbits. */
size_t pager_rfcode_encode_stream(const char *protocol_name,
                                  const uint8_t *bits, size_t nbits,
                                  uint32_t pulse_us,
                                  uint16_t *out_widths_us, size_t max_widths);

/* Bit width (12 or 24) of a named protocol, or -1 if unknown. Used by the
 * fixed-code keyspace bruteforcer to size its loop. */
int pager_rfcode_protocol_bits(const char *protocol_name);

/*
 * Rolling-code *detection*, not defeat: called on a capture that no known
 * fixed-code protocol matched. This project never attempts to replay or
 * predict a rolling code (and can't, without a second radio for RollJam-
 * style capture); this only flags the shape of the signal so the user
 * isn't left thinking "NO MATCH" means "try again" when it actually means
 * "this is a rolling-code transmitter; raw replay will not open anything".
 *
 * Heuristic (best-effort, not exhaustive): a long run of pulses (more bits
 * than any fixed-code protocol here uses) whose widths mostly cluster as
 * small integer multiples of one base unit -- i.e. it looks like a real
 * digital bitstream, not RF noise, but is far longer than a 12/24-bit
 * fixed code. That shape is exactly what KeeLoq-style and most automotive
 * rolling-code frames look like (40-130 bits). If the frame length lands
 * in KeeLoq's well-documented ~64-70-bit band specifically, `reason`
 * names it as "KeeLoq-shaped" -- still a guess from frame length alone,
 * not a real decode of its (encrypted) payload, but KeeLoq is common
 * enough and that figure well-sourced enough to be worth naming; outside
 * that band it stays a generic "unidentified rolling-code shape" rather
 * than guessing a specific protocol on weaker grounds. On a match,
 * `reason` (if non-NULL) gets a short human-readable explanation.
 */
bool pager_rfcode_rolling_hint(const uint16_t *widths_us, size_t count,
                               char *reason, size_t reason_len);
