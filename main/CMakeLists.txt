idf_component_register(SRCS "main.c" "pager_presets.c" "pager_tx.c" "pocsag_bch.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_driver_gpio esp_driver_spi esp_driver_gptimer esp_hw_support esp_adc esp_rom nvs_flash led_strip)
