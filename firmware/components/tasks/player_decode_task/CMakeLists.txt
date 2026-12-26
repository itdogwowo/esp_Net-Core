# player_decode_task：播放器 JPEG decode stage（esp_new_jpeg → RGB565_BE frame）。
idf_component_register(
    SRCS "nc_player_decode_task.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES freertos task espressif__esp_new_jpeg
    WHOLE_ARCHIVE
)
