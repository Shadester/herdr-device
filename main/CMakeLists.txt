idf_component_register(SRCS "main.c" "net.c" "herdr_ui.c" "ui_agents.c" "ui_pair.c" "ui_widgets.c" "ui_logic.c" "scan.c" "pair.c" "ota.c" "beep.c" INCLUDE_DIRS "."
                       REQUIRES driver esp_lcd esp_wifi esp_event esp_netif nvs_flash json mbedtls esp_http_server app_update esp_system esp_timer esp_driver_i2s
                       EMBED_TXTFILES "../bridge/herdr_device.py"
                       EMBED_FILES "fonts/JetBrainsMono-Regular.ttf")

target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=getnameinfo")
