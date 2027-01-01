# player_task：播放器 producer（raw / JPEG sequence / MJPEG AVI）。function-verification v0。
idf_component_register(
    SRCS "nc_player.c" "nc_player_mode.c"
    INCLUDE_DIRS "include"
    REQUIRES task tft player
    PRIV_REQUIRES esp_timer player_mix_task player_read_task player_decode_task
                  audio mode pixel
    WHOLE_ARCHIVE
)
