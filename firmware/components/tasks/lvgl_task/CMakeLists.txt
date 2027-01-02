# lvgl_task：LVGL 任務（tft ＋ stage 鏈 ＋ LVGL ＋ JSON UI runtime）。
#
# 只有 NC_LVGL=ON（且 NC_TFT=ON）的建置才會被加入 EXTRA_COMPONENT_DIRS（見 firmware/CMakeLists.txt）；
# LVGL 依賴寫在本 component 的 idf_component.yml → 其他 project 完全唔 fetch／唔編。
#
# UI 設計層（firmware/components/ui/lvgl/＝正式運行版本 snapshot；同 web_tools/ui_design/ 工具工作區獨立）
# 以 binary 內嵌：FAT /data/ui/* 有就用 FAT（熱載入），
# 否則用內嵌版（開機一定有畫面）。頁面由 tools/ui_page_pack.py 打包成 C 表
# （加頁＝加 pages/*.json，packer 自動 glob；唔使改 C／CMake）。

set(_nc_ui_dir "${CMAKE_CURRENT_LIST_DIR}/../../ui/lvgl")
set(_nc_ui_root "${CMAKE_CURRENT_LIST_DIR}/../../../..")
set(_nc_ui_page_gen "${CMAKE_CURRENT_BINARY_DIR}/ui_page_gen")

# UI pages：project.json pages[] → 內嵌 C 表（script mode 有 guard）
find_package(Python3 COMPONENTS Interpreter REQUIRED)
if(CMAKE_SCRIPT_MODE_FILE)
    file(GLOB _nc_ui_pages "${_nc_ui_dir}/pages/*.json")
else()
    file(GLOB _nc_ui_pages CONFIGURE_DEPENDS "${_nc_ui_dir}/pages/*.json")
endif()
execute_process(
    COMMAND ${Python3_EXECUTABLE} "${_nc_ui_root}/tools/ui_page_pack.py"
            --ui "${_nc_ui_dir}" --out "${_nc_ui_page_gen}"
    RESULT_VARIABLE _nc_ui_pack_rc)
if(NOT _nc_ui_pack_rc EQUAL 0)
    message(FATAL_ERROR "ui_page_pack 失敗（firmware/components/ui/lvgl/pages/*.json＋ui.json）")
endif()
if(NOT CMAKE_SCRIPT_MODE_FILE)
    add_custom_command(
        OUTPUT "${_nc_ui_page_gen}/nc_ui_pages_gen.c"
               "${_nc_ui_page_gen}/nc_ui_pages_gen.h"
        COMMAND ${Python3_EXECUTABLE} "${_nc_ui_root}/tools/ui_page_pack.py"
                --ui "${_nc_ui_dir}" --out "${_nc_ui_page_gen}"
        DEPENDS ${_nc_ui_pages} "${_nc_ui_dir}/project.json" "${_nc_ui_dir}/ui.json"
                "${_nc_ui_root}/tools/ui_page_pack.py"
        VERBATIM)
endif()

idf_component_register(
    SRCS "nc_lvgl_task.c" "nc_ui_demo.c" "nc_ui_spec.c" "nc_ui_data.c" "nc_ui_registry.c"
         "nc_ui_mode_cmd.c"
         "${_nc_ui_page_gen}/nc_ui_pages_gen.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "${_nc_ui_page_gen}"
    REQUIRES task hw config log mode
    PRIV_REQUIRES tft drv_enc state esp_timer esp_app_format nc4 nc_clock cache
                  player lvgl__lvgl espressif__cjson
    # 任務用 constructor 自我登記（NC_TASK_AUTO_REG）；唔用 WHOLE_ARCHIVE 會被
    # linker 當冇人引用而丟掉 —— 開機就冇 display 任務（而且 size 一樣，好易漏）。
    WHOLE_ARCHIVE
)

# 設計檔內嵌（FAT 冇檔時的出廠版；改 firmware/components/ui/lvgl/*.json 要 rebuild 才會更新內嵌版）
target_add_binary_data(${COMPONENT_LIB}
    "${_nc_ui_dir}/theme.json" BINARY RENAME_TO ui_theme_json)
target_add_binary_data(${COMPONENT_LIB}
    "${_nc_ui_dir}/theme_dark.json" BINARY RENAME_TO ui_theme_dark_json)
target_add_binary_data(${COMPONENT_LIB}
    "${_nc_ui_dir}/icons.json" BINARY RENAME_TO ui_icons_json)
target_add_binary_data(${COMPONENT_LIB}
    "${_nc_ui_dir}/osd.json" BINARY RENAME_TO ui_osd_json)
target_add_binary_data(${COMPONENT_LIB}
    "${_nc_ui_dir}/fonts/zh_hant_16.bin" BINARY RENAME_TO ui_font_zh_bin)
target_add_binary_data(${COMPONENT_LIB}
    "${_nc_ui_dir}/fonts/icons_16.bin" BINARY RENAME_TO ui_font_icon_bin)
target_add_binary_data(${COMPONENT_LIB}
    "${_nc_ui_dir}/fonts/zh_hant_12.bin" BINARY RENAME_TO ui_font_zh_s_bin)
