idf_component_register(SRCS "main.c" "supervisor.c" "debug_http.c" INCLUDE_DIRS "."
                       REQUIRES board ui audio camera_scan pairing wifi bridge_link http_service
                       PRIV_REQUIRES esp_http_server esp_wifi esp_timer esp_system freertos nvs_flash)
