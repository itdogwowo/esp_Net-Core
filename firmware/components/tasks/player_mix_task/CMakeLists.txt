# player_mix_task：播放器 display session／最終合成器（player compositor）。
# 只有 NC_PLAYER=ON（且 NC_TFT=ON）先 build；唔依賴 LVGL／lvgl_task。
# nc_player_comp 係純 C 合成核心（host 同一份）；nc_player_mix_task.c 係 session／
# channel service（queue＋VIDEO resource＋output buffer＋render ring 交接）。
idf_component_register(
    SRCS "nc_player_mix_task.c" "nc_player_comp.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES freertos task tft
    WHOLE_ARCHIVE
)
