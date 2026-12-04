idf_component_register(SRCS "pairing.c" INCLUDE_DIRS "." REQUIRES flash_task david-cermak__libssh PRIV_REQUIRES json mbedtls lwip nvs_flash esp_timer)

# pairing.c wraps getnameinfo (see the comment there)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=getnameinfo")
