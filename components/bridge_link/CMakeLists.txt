idf_component_register(SRCS "bridge_link.c" INCLUDE_DIRS "." REQUIRES pairing flash_task PRIV_REQUIRES mbedtls freertos
                       EMBED_TXTFILES "../../bridge/herdr_device.py")
