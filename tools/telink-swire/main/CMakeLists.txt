idf_component_register(SRCS "swire_rmt.c" "main.c"
                       INCLUDE_DIRS "."
                       REQUIRES esp_driver_gpio esp_driver_rmt esp_timer)
