#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

/*
 * BLE phone control over a Nordic-UART-style GATT service.
 *
 * The BLE host runs in its own task and never touches the radio, display or
 * NVS. Writes are queued as text lines; the main loop drains them with
 * pager_ble_next_command() and answers with pager_ble_printf().
 */

/* True when the build includes BLE (BLE_ENABLE). */
bool pager_ble_supported(void);

/* Bring the stack up and start advertising / shut it down again. */
esp_err_t pager_ble_start(void);
void pager_ble_stop(void);

bool pager_ble_active(void);
/* A phone is connected and (if required) paired + encrypted. */
bool pager_ble_authorized(void);
bool pager_ble_connected(void);
/* Non-zero while a pairing PIN must be shown to the user; changes on new PIN. */
uint32_t pager_ble_passkey(void);

/* Advertised device name. set_name() works before or after start; an
 * empty/NULL name restores the default (BLE_DEVICE_NAME [+ MAC suffix]).
 * Takes effect on the next advertisement (now, if nobody is connected). */
void pager_ble_set_name(const char *name);
const char *pager_ble_name(void);
/* Pairing PIN policy: 0 = random per pairing, 1..999999 = fixed. */
void pager_ble_set_pin(uint32_t pin);
uint32_t pager_ble_pin_setting(void);

/* Pop one queued command line (NUL-terminated). Returns false when empty. */
bool pager_ble_next_command(char *out, size_t out_len);

/* Send text to the phone (split across notifications). No-op if not authorized. */
void pager_ble_send(const char *text);
void pager_ble_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Binary audio side-channel (see pager_audio.h). The sink is called on the
 * NimBLE host task for every write to the audio-in characteristic. */
typedef void (*pager_ble_audio_sink_t)(const uint8_t *data, size_t len);
void pager_ble_set_audio_sink(pager_ble_audio_sink_t sink);
/* Notify one frame on the audio-out characteristic; drops it (returns
 * false) instead of blocking when the controller is backed up. */
bool pager_ble_send_audio(const uint8_t *data, size_t len);
uint16_t pager_ble_mtu(void);
/* Streaming/upload: ask for a 7.5-15 ms interval, 2M PHY and 251-byte
 * packets; off = relaxed 30-50 ms (saves power). Safe to call any time. */
void pager_ble_set_fast(bool fast);
/* "ITVL 11.25MS PHY 2M MTU 247" for STATUS lines. */
const char *pager_ble_link_info(void);
