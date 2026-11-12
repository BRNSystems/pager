#pragma once

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_err.h"

/* Send one bounded alpha test page; returns NOT_SUPPORTED if build TX is disabled. */
esp_err_t pager_tx_send(spi_device_handle_t radio, gpio_num_t data_gpio,
                        uint32_t ric, const char *text);
