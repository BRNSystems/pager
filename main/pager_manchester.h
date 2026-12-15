#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "pager_rfcode.h"

#ifndef RF_MANCHESTER_ENABLE
#define RF_MANCHESTER_ENABLE 1
#endif

#if RF_MANCHESTER_ENABLE
bool pager_manchester_decode(const uint16_t *widths_us, size_t count,
                              pager_rfcode_match_t *out);
size_t pager_manchester_encode(const char *protocol_name, uint32_t code,
                                uint32_t pulse_us, unsigned repeats,
                                uint16_t *out_widths_us, size_t max_widths);
#else
static inline bool pager_manchester_decode(const uint16_t *w, size_t c,
                                            pager_rfcode_match_t *o)
{ (void)w; (void)c; (void)o; return false; }
static inline size_t pager_manchester_encode(const char *p, uint32_t c, uint32_t t,
                                              unsigned r, uint16_t *o, size_t m)
{ (void)p; (void)c; (void)t; (void)r; (void)o; (void)m; return 0; }
#endif
