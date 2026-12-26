# player_read_task：播放器讀入 stage（media file／AVI／JPEG seq → caller buffer）。
idf_component_register(
    SRCS "nc_player_read_task.c"
    INCLUDE_DIRS "include"
    REQUIRES player
    PRIV_REQUIRES freertos task
    WHOLE_ARCHIVE
)
