# 模式目錄（NCMODES）：全板唯一一本模式清單＋0x3101／0x3107 回答端。
# 為什麼要在 sys 層而不是 pixel 任務：控制面板冇 pixel，但仍然要答得到。
idf_component_register(
    SRCS "nc_mode_catalog.c" "nc_mode_action.c"
    INCLUDE_DIRS "include"
    REQUIRES nc4 config state espressif__cjson
    WHOLE_ARCHIVE      # 指令表靠 constructor 登記；唔加會被 linker 丟掉
)
