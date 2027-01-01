# 模式目錄（NCMODES）：全板唯一一本模式清單；0x31xx 指令入口住 action/pixel_action。
# 為什麼目錄要在 sys 層而不是 pixel 任務：控制面板冇 pixel，但仍然要答得到。
idf_component_register(
    SRCS "nc_mode_catalog.c" "nc_mode_action.c" "nc_mode_state.c" "nc_mode_media_state.c"
         "nc_mode_media_prep.c"
    INCLUDE_DIRS "include"
    REQUIRES nc4 config cache
    WHOLE_ARCHIVE      # 指令表靠 constructor 登記；唔加會被 linker 丟掉
)
