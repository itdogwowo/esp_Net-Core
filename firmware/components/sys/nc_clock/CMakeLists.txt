idf_component_register(
    SRCS "nc_clock.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_timer freertos
)
