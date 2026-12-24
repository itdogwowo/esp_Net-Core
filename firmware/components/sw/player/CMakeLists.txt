# sw/player：播放器媒體庫＋raw／JPEG sequence／MJPEG AVI input adapter（純 C）。
# 只係 library；真正 player_task 喺 components/tasks（下一步）。
idf_component_register(
    SRCS "nc_media.c"
    INCLUDE_DIRS "include"
)
