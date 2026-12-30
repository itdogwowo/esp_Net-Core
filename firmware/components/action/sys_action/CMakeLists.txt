# sys 域（0x10xx）指令：對齊 mp_Net-Core slave/schema/sys.json。
#   0x1002 SLAVE_ANNOUNCE（廣播公告；由 nc_sys_action_announce 開機發）
#   0x1005 SYS_TASK_QUERY → 0x1006 SYS_TASK_RSP
#   0x100D IDENTIFY_REQ → 0x100E IDENTIFY_RSP（抖動後單播／廣播）
#   0x100F REBOOT
#   0x1016 SET_MASTER
# 2026-12-30 由 main.c 的 s_core_actions（owner "core"）搬入；discovery 嘅
# 靜態狀態／helper 一齊搬，main 只喺開機叫 nc_sys_action_announce()。
idf_component_register(
    SRCS "nc_sys_action.c"
    INCLUDE_DIRS "include"
    REQUIRES nc4 state task nvs_flash esp_app_format esp_timer esp_hw_support log
    PRIV_REQUIRES freertos
    # 指令表靠 NC_ACTION_TABLE_DEF 的 constructor 自己登記；冇 main 引用 →
    # 唔加 WHOLE_ARCHIVE 就會成個 object 被 linker 丟掉。
    WHOLE_ARCHIVE
)
