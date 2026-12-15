#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <limits.h>

#ifndef RF_SENSOR_ENABLE
#define RF_SENSOR_ENABLE 1
#endif

#define SENSOR_TEMP_INVALID  INT16_MIN   /* temp_c10 sentinel: no temperature */
#define SENSOR_HUM_INVALID   (-1)        /* humidity sentinel: no humidity     */

typedef struct {
    char     protocol[16];   /* "NEXUS", "WH2", "OREGON-V1", "OREGON-V2", etc. */
    uint16_t sensor_id;      /* device identifier from the packet */
    int16_t  temp_c10;       /* temperature × 10 (e.g. 234 = 23.4 °C), or SENSOR_TEMP_INVALID */
    int8_t   humidity;       /* 0–100 %, or SENSOR_HUM_INVALID */
    int8_t   channel;        /* 1–3, or -1 if not present */
    uint8_t  battery_ok;     /* 1 = good, 0 = low, 0xFF = unknown */
    uint8_t  event;          /* bit 0 = button, bit 1 = motion, bit 2 = tamper */
} pager_sensor_t;

#if RF_SENSOR_ENABLE
/*
 * Try to decode raw OOK pulse widths as a known sensor protocol.
 * Tries: Nexus/Rubicson (36-bit PWM), Fine Offset WH2 (40-bit Manchester),
 *        Oregon Scientific v1 (32-bit nibble-Manchester),
 *        Oregon Scientific v2.1 (nibble-Manchester, variable length).
 * Returns true and fills *out on success.
 */
bool pager_sensor_decode(const uint16_t *widths_us, size_t count,
                          pager_sensor_t *out);
#else
static inline bool pager_sensor_decode(const uint16_t *w, size_t n,
                                        pager_sensor_t *o)
{ (void)w; (void)n; (void)o; return false; }
#endif /* RF_SENSOR_ENABLE */
