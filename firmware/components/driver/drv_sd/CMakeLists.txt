# SD（sdmmc）驅動：卡嘅真相＋raw sector 存取＋（測試映像）link-time sector 計數。
#
# ★ `-Wl,--wrap=sdmmc_*` 同 `__wrap_sdmmc_*` 的定義一定要同一個 component：
#   wrapper 住 nc_drv_sd_io.c，這裡一齊開／關（NC_ENABLE_TESTS）。
#   之前 flags 喺 main/CMakeLists、wrapper 定義喺 main.c，兩邊 gate 唔同
#   （NC_HAS_USB）就試過 release link 失敗（undefined reference to
#   `__wrap_sdmmc_write_sectors`，status §7.111 附近有記錄）。
idf_component_register(
    SRCS "nc_drv_sd.c" "nc_drv_sd_io.c"
    INCLUDE_DIRS "include"
    # header 用 sdmmc_card_t（匿名 typedef，唔可以前置宣告）→ 公開依賴。
    REQUIRES sdmmc
)

# IDF 6.1 的 component_get_requirements 會用 `cmake -P`（script mode）再 include
# 這份檔：target_*／idf_build_set_property 全部不是 scriptable，要 guard。
if(NOT CMAKE_SCRIPT_MODE_FILE)
    if(NC_ENABLE_TESTS)
        # 只有測試映像要 sector 計數（0xF013 的 calls/sectors 證明 FATFS batch）。
        target_compile_definitions(${COMPONENT_LIB} PRIVATE NC_ENABLE_TESTS=1)
        idf_build_set_property(LINK_OPTIONS "-Wl,--wrap=sdmmc_write_sectors" APPEND)
        idf_build_set_property(LINK_OPTIONS "-Wl,--wrap=sdmmc_read_sectors" APPEND)
    endif()
endif()
