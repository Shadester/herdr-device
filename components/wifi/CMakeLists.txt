idf_component_register(SRCS "wifi.c" "wifi_qr.c" INCLUDE_DIRS "." REQUIRES flash_task PRIV_REQUIRES esp_wifi esp_event esp_netif nvs_flash freertos)
