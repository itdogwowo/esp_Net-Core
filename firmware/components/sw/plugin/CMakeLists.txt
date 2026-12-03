# 插件工具（解碼＋運行）：認得 .nct／.nce、實例化、每 tick 跑、收工。
# 只有 NC_ENABLE_TESTS 建置才會加入（同 sys/ncm 一齊）；release 唔編、亦唔 fetch WAMR。
#
# 這裡係唯一識 WAMR 的地方：換引擎（AOT／其他 runtime）只換 nc_plugin_wamr.c。
#
# WAMR 的 IDF 依賴只喺 esp32s3 fetch（見 idf_component.yml 的 rule）。P4／C3 的
# 測試建置一樣要 plugin 外殼（ncm 同 test_ncm_action 都要 link 它），所以非 S3
# 改編 nc_plugin_wamr_stub.c：backend 明確回「不支援」，唔會靜靜當成功。
if(IDF_TARGET STREQUAL "esp32s3")
    set(_nc_plugin_srcs "nc_plugin.c" "nc_plugin_wamr.c" "nc_ncd.c" "nc_meta.c")
    set(_nc_plugin_req espressif__wasm-micro-runtime)
else()
    set(_nc_plugin_srcs "nc_plugin.c" "nc_plugin_wamr_stub.c" "nc_ncd.c" "nc_meta.c")
    set(_nc_plugin_req "")
endif()

idf_component_register(
    SRCS ${_nc_plugin_srcs}
    INCLUDE_DIRS "include"
    REQUIRES log heap esp_timer esp_driver_gpio soc ${_nc_plugin_req}
)
