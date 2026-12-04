idf_component_register(SRCS "herdr_ui.c" "ui_agents.c" "ui_pair.c" "ui_widgets.c" "ui_logic.c" INCLUDE_DIRS "."
                       REQUIRES board
                       PRIV_REQUIRES json esp_driver_i2c
                       EMBED_FILES "fonts/JetBrainsMono-Regular.ttf")
