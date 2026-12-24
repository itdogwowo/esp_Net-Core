# player_task：播放器 producer（raw / JPEG sequence / MJPEG AVI）。function-verification v0。
idf_component_register(
    SRCS "nc_player.c"
    INCLUDE_DIRS "include"
    REQUIRES task tft player lvgl_task
    PRIV_REQUIRES esp_timer espressif__esp_new_jpeg espressif__esp_jpeg
    WHOLE_ARCHIVE
)
