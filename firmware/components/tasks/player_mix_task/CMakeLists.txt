# player_mix_task：播放器 display session／合成器（2026-12-26 新 flow）。
# 只有 display project 先 build（tasks.json level=-2 其他 project → 被 NC_TASK_OFF 移走）。
idf_component_register(
    SRCS "nc_player_mix_task.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES freertos task lvgl_task
    WHOLE_ARCHIVE
)
