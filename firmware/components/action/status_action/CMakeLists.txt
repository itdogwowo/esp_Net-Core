# status 域（0x11xx）指令：對齊 mp_Net-Core slave/schema/status.json。
#   0x1101 STATUS_GET → 0x1102 STATUS_RSP（分頁；keys 目錄／逗號分隔）
#   0x1103 STATUS_SET → 0x1104 STATUS_ACK（System.file_mode／fs_format／log_debug_mode、
#                                        state、wifi.cred）
#   0x1105 ROUTE_GET  → 0x1106 ROUTE_RSP（esp 擴充：開機路由表）
# 2026-12-30 由 main.c（0x1101／0x1105）同 file_action（0x1103／0x1104）搬入。
# status 區塊（sys/storage/cfg/...）同 main 嘅宣告探測結果之間，用 main.c 提供嘅
# 弱 hook nc_status_info_get() 傳數；STATUS_SET 嘅 state／cred 寫入仍然經 state 層。
idf_component_register(
    SRCS "nc_status_action.c"
    INCLUDE_DIRS "include"
    REQUIRES nc4 mem task config state store mode cache nclog pixel fatfs cjson log
             esp_timer esp_app_format esp_hw_support esp_system
    PRIV_REQUIRES freertos bus_net
    # 指令表靠 NC_ACTION_TABLE_DEF 的 constructor 自己登記；冇 main 引用 →
    # 唔加 WHOLE_ARCHIVE 就會成個 object 被 linker 丟掉。
    WHOLE_ARCHIVE
)
