#include "pager_brute.h"
#include "pager_rfcode.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static struct {
    bool active;
    char protocol[PAGER_RFCODE_NAME_LEN];
    uint32_t cur, start, end, last_sent;
    uint32_t pulse_us, freq_hz;
    unsigned repeats;
    uint32_t delay_ms;
    TickType_t next_at;
    pager_brute_send_fn send_fn;
} s;

bool pager_brute_start(const char *protocol, unsigned bits,
                       uint32_t start_code, uint32_t end_code,
                       uint32_t pulse_us, unsigned repeats, uint32_t freq_hz,
                       uint32_t delay_ms, pager_brute_send_fn send_fn)
{
    if (s.active || !protocol || !send_fn || !pulse_us || !repeats)
        return false;
    if (pager_rfcode_protocol_bits(protocol) < 0)
        return false; /* not a fixed-code protocol this project can encode */
    if (!bits || bits > 32U)
        return false;
    uint32_t max_code = (bits >= 32U) ? 0xFFFFFFFFU : ((1UL << bits) - 1UL);
    if (start_code > max_code || end_code > max_code || start_code > end_code)
        return false;

    memset(&s, 0, sizeof(s));
    strlcpy(s.protocol, protocol, sizeof(s.protocol));
    s.cur = start_code;
    s.start = start_code;
    s.end = end_code;
    s.pulse_us = pulse_us;
    s.repeats = repeats;
    s.freq_hz = freq_hz;
    s.delay_ms = delay_ms ? delay_ms : 1U;
    s.send_fn = send_fn;
    s.next_at = xTaskGetTickCount();
    s.active = true;
    return true;
}

void pager_brute_stop(void)
{
    s.active = false;
}

bool pager_brute_active(void)
{
    return s.active;
}

pager_brute_tick_t pager_brute_tick(void)
{
    if (!s.active)
        return PAGER_BRUTE_IDLE;
    if ((int32_t)(xTaskGetTickCount() - s.next_at) < 0)
        return PAGER_BRUTE_IDLE;

    s.send_fn(s.protocol, s.cur, s.pulse_us, s.repeats, s.freq_hz);
    s.last_sent = s.cur;
    s.next_at = xTaskGetTickCount() + pdMS_TO_TICKS(s.delay_ms);

    if (s.cur >= s.end) {
        s.active = false;
        return PAGER_BRUTE_DONE;
    }
    s.cur++;
    return PAGER_BRUTE_SENT;
}

uint32_t pager_brute_last_code(void)
{
    return s.last_sent;
}

uint32_t pager_brute_progress(uint32_t *out_total)
{
    if (out_total)
        *out_total = s.end - s.start + 1U;
    return s.last_sent - s.start + 1U;
}

const char *pager_brute_protocol(void)
{
    return s.protocol;
}
