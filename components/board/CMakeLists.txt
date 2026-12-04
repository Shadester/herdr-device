idf_component_register(SRCS "board.c" INCLUDE_DIRS "."
                       PRIV_REQUIRES esp_lcd esp_driver_spi esp_driver_gpio esp_driver_ledc
                       REQUIRES driver esp_driver_i2c)
