idf_component_register(SRCS "pager_sensor.c" "pager_manchester.c" "pager_rfcode.c" "main.c" "pager_presets.c" "pager_ble.c" "pager_ook.c" "pager_tx.c" "pocsag_bch.c"
                    "pager_cc1101.c" "pager_radio.c" "pager_rfcat.c" "pager_brute.c" "pager_buzzer.c" "pager_audio.c"
                    INCLUDE_DIRS "."
                    REQUIRES bt esp_driver_gpio esp_driver_spi esp_driver_gptimer esp_driver_ledc esp_driver_sdm esp_hal_gpio esp_driver_usb_serial_jtag esp_timer esp_hw_support esp_adc esp_rom nvs_flash led_strip spiffs)
