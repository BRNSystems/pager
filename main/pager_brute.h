#pragma once

#include <stdint.h>
#include <stdbool.h>

/*
 * Fixed-code keyspace bruteforce.
 *
 * Sequentially transmits every code in [start_code..end_code] for one
 * named pager_rfcode.c protocol -- e.g. walking all 4096 values of a
 * 12-bit CAME/NICE barrier remote, or a narrowed range of a 24-bit
 * Princeton code once some bits are known (DIP switches, partial capture).
 * This is a legitimate pentest/ownership-check tool for your own
 * fixed-code hardware; it is explicitly NOT usable against rolling codes
 * (KeeLoq and similar): those are out of scope for this project and this
 * module only knows how to encode the fixed-ratio protocols in
 * pager_rfcode.c, so there is nothing to "bruteforce" for an unsupported
 * protocol -- pager_brute_start() simply refuses it.
 *
 * This module holds no radio state itself: the caller supplies a send
 * callback (typically pager_rfcode_encode() followed by whatever OOK
 * transmit primitive it already uses) and calls pager_brute_tick() from
 * its main loop; pacing (delay_ms between codes) is handled here.
 */

typedef void (*pager_brute_send_fn)(const char *protocol, uint32_t code,
                                    uint32_t pulse_us, unsigned repeats,
                                    uint32_t freq_hz);

/* Starts a run. Returns false if already running, the protocol is
 * unknown, or the range is invalid (start > end, or end exceeds what
 * `bits` can represent). */
bool pager_brute_start(const char *protocol, unsigned bits,
                       uint32_t start_code, uint32_t end_code,
                       uint32_t pulse_us, unsigned repeats, uint32_t freq_hz,
                       uint32_t delay_ms, pager_brute_send_fn send_fn);

void pager_brute_stop(void);
bool pager_brute_active(void);

typedef enum {
    PAGER_BRUTE_IDLE = 0, /* not running, or waiting out the pacing delay */
    PAGER_BRUTE_SENT,     /* one code was just sent */
    PAGER_BRUTE_DONE,     /* that was the last code in range; run stopped */
} pager_brute_tick_t;

/* Call every main-loop iteration while pager_brute_active(). */
pager_brute_tick_t pager_brute_tick(void);

/* Code just sent (valid after PAGER_BRUTE_SENT/DONE) and how far through
 * the range the run is, for progress reporting. */
uint32_t pager_brute_last_code(void);
uint32_t pager_brute_progress(uint32_t *out_total);
const char *pager_brute_protocol(void);
