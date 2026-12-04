idf_component_register(SRCS "http_service.c" INCLUDE_DIRS "." REQUIRES esp_http_server flash_task PRIV_REQUIRES app_update nvs_flash esp_system freertos)
