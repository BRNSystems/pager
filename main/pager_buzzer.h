#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "pager_config.h"

/*
 * Piezo buzzer on PIN_BUZZER, driven as a simple square wave via one LEDC
 * channel -- not audio, just a tone generator for alert/feedback beeps.
 * Every function here is compiled out entirely when BUZZER_ENABLE is 0,
 * same convention as pager_sensor.h/RF_SENSOR_ENABLE: wrap call sites in
 * "#if BUZZER_ENABLE" rather than relying on a no-op stub.
 */
#if BUZZER_ENABLE

void pager_buzzer_init(void);

/* Starts a tone at freq_hz; it auto-stops after ms (serviced by
 * pager_buzzer_tick(), so call that from the main loop). A new call
 * replaces whatever tone is currently playing. freq_hz == 0 or ms == 0
 * just stops the buzzer. */
void pager_buzzer_beep(uint32_t freq_hz, uint32_t ms);

/* A short two-tone "chirp", used for incoming-page alerts and the
 * manual BUZZER TEST command. */
void pager_buzzer_chirp(void);

void pager_buzzer_stop(void);
/* Hand the pin to another peripheral (audio speaker mode) and take it back.
 * Beeps are ignored while released. */
void pager_buzzer_release(void);
void pager_buzzer_reclaim(void);

/* Call every main-loop tick; stops an expired tone / advances a chirp. */
void pager_buzzer_tick(void);

bool pager_buzzer_active(void);

#endif /* BUZZER_ENABLE */
