idf_component_register(SRCS "camera_scan.c" INCLUDE_DIRS "." REQUIRES board PRIV_REQUIRES espressif__esp32-camera espressif__quirc esp_timer freertos)
