idf_component_register(SRCS "audio.c" INCLUDE_DIRS "." REQUIRES board driver PRIV_REQUIRES esp_driver_i2s espressif__esp_codec_dev freertos flash_task nvs_flash)
