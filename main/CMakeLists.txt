idf_component_register(SRCS "main.c" "speaker.c"
                       PRIV_REQUIRES p4_tts esp_driver_uart esp_driver_i2s esp_driver_i2c esp_rom esp_timer heap vfs)
