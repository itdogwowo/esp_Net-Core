# display_task：顯示輸出（display_renderer ＋ LVGL ＋ JSON UI runtime）＋顯示任務。
#
# 只有 NC_DISPLAY=ON 的建置才會被加入 EXTRA_COMPONENT_DIRS（見 firmware/CMakeLists.txt）；
# LVGL 依賴寫在本 component 的 idf_component.yml → 其他 project 完全唔 fetch／唔編。
#
# UI 設計層（ui_design/）以 binary 內嵌：FAT /data/ui/page.json 有就用 FAT（熱載入），
# 否則用內嵌版（開機一定有畫面）。內嵌符號名由 RENAME_TO 固定（predictable）。
idf_component_register(
    SRCS "nc_display_task.c" "nc_ui_demo.c" "nc_ui_spec.c" "nc_ui_data.c"
    INCLUDE_DIRS "include"
    REQUIRES task hw config log
    PRIV_REQUIRES display_renderer display_pipeline esp_timer esp_app_format lvgl__lvgl espressif__cjson
    # 任務用 constructor 自我登記（NC_TASK_AUTO_REG）；唔用 WHOLE_ARCHIVE 會被
    # linker 當冇人引用而丟掉 —— 開機就冇 display 任務（而且 size 一樣，好易漏）。
    WHOLE_ARCHIVE
)

set(_nc_ui_dir "${CMAKE_CURRENT_LIST_DIR}/../../../../ui_design")  # repo/ui_design

# 設計檔內嵌（FAT 冇檔時的出廠版；改 ui_design/*.json 要 rebuild 才會更新內嵌版）
target_add_binary_data(${COMPONENT_LIB}
    "${_nc_ui_dir}/theme.json" BINARY RENAME_TO ui_theme_json)
target_add_binary_data(${COMPONENT_LIB}
    "${_nc_ui_dir}/icons.json" BINARY RENAME_TO ui_icons_json)
target_add_binary_data(${COMPONENT_LIB}
    "${_nc_ui_dir}/pages/settings.json" BINARY RENAME_TO ui_page_settings_json)
target_add_binary_data(${COMPONENT_LIB}
    "${_nc_ui_dir}/fonts/zh_hant_16.bin" BINARY RENAME_TO ui_font_zh_bin)
target_add_binary_data(${COMPONENT_LIB}
    "${_nc_ui_dir}/fonts/icons_16.bin" BINARY RENAME_TO ui_font_icon_bin)
