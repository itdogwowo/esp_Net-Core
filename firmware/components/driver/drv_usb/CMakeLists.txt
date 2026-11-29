idf_component_register(
    SRCS "nc_drv_usb.c"
    INCLUDE_DIRS "include"
    REQUIRES espressif__esp_tinyusb
    PRIV_REQUIRES freertos esp_timer log
)
