# player_mix_task：播放器 display session／合成器（2026-12-26 新 flow）。
# 只有 NC_PLAYER=ON（且 NC_TFT=ON）先 build；唔依賴 LVGL／lvgl_task。
idf_component_register(
    SRCS "nc_player_mix_task.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES freertos task tft
    WHOLE_ARCHIVE
)
