#include "pager_config.h"
#include "pager_presets.h"

/* Keep the editable receiver/transmitter RIC allowlist in one place. */
const ric_preset_t ric_presets[] = {
    {"MY PAGER", MY_RIC},
    {"TEST RIC 1", 1234568UL},
};
const size_t ric_preset_count = sizeof(ric_presets) / sizeof(ric_presets[0]);

const tx_message_preset_t tx_message_presets[] = {
    {"TEST", "POCSAG TEST", false},
    {"HELLO", "HELLO FROM H2", false},
    {"SYSTEM STATE", NULL, true},
};
const size_t tx_message_preset_count =
    sizeof(tx_message_presets) / sizeof(tx_message_presets[0]);
