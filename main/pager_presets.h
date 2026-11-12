#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *label;
    uint32_t ric;
} ric_preset_t;

typedef struct {
    const char *label;
    const char *text;
    bool system_status;
} tx_message_preset_t;

extern const ric_preset_t ric_presets[];
extern const size_t ric_preset_count;
extern const tx_message_preset_t tx_message_presets[];
extern const size_t tx_message_preset_count;
