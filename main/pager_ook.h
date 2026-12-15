#pragma once

#include <stddef.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"

/*
 * Raw OOK/ASK capture and replay for simple 433 MHz remotes (garage doors,
 * doorbells, sockets, weather sensors, ...). This is NOT a protocol decoder:
 * it records/replays the raw pulse train (alternating on/off durations in
 * microseconds) and leaves decoding to the phone app or the user. The CC1101
 * is switched to ASK/OOK for the call and restored to the POCSAG 2-FSK
 * receiver configuration before returning, whatever the outcome.
 */

/* Capture up to max_widths pulse widths (us) for duration_ms, or until the
 * buffer fills. freq_hz == 0 keeps the CC1101's current frequency. */
esp_err_t pager_ook_capture(spi_device_handle_t radio, gpio_num_t data_gpio,
                            uint32_t freq_hz, uint32_t duration_ms,
                            uint16_t *out_widths_us, size_t max_widths,
                            size_t *out_count);

/* Replay a pulse train: widths_us[0] is the first "carrier on" duration,
 * alternating off/on after that. freq_hz == 0 keeps the current frequency. */
esp_err_t pager_ook_transmit(spi_device_handle_t radio, gpio_num_t data_gpio,
                             uint32_t freq_hz, const uint16_t *widths_us,
                             size_t count);

/*
 * Streaming (long / continuous) capture: the ISR fills a ring buffer and
 * pager_ook_stream_poll() drains it in chunks from the main loop, so captures
 * can run indefinitely (limited only by BLE throughput).
 *
 * Typical usage:
 *   pager_ook_stream_start(...)    -- begin capturing; call once
 *   loop:
 *     pager_ook_stream_poll(buf, N, &n)  -- drain up to N widths into buf
 *     send buf[0..n-1] over BLE
 *   pager_ook_stream_stop(...)     -- stop capturing and restore RX
 *
 * freq_hz == 0 keeps the current CC1101 frequency.
 * Returns ESP_ERR_NO_MEM if the ring buffer could not be allocated.
 */
esp_err_t pager_ook_stream_start(spi_device_handle_t radio, gpio_num_t data_gpio,
                                  uint32_t freq_hz);
/* Copy up to max_widths widths from the ring buffer; returns true while the
 * stream is running (even when out_count is 0 — means buffer empty). */
bool pager_ook_stream_poll(uint16_t *out_widths_us, size_t max_widths,
                            size_t *out_count);
/* Stop streaming and restore the CC1101 to POCSAG-RX mode. */
void pager_ook_stream_stop(spi_device_handle_t radio, gpio_num_t data_gpio);
