# tft：純軟件面板層（舊項目 TFT class 家族）——panel descriptor 解讀＋
# init／rotation／window／draw＋總線 adapter（SpiBusAdapter／I80BusAdapter）。
#
# panel 型號差異預設喺 ports/_panels/*.json；build 時由 tools/panel_pack.py
# 打包成 nc_panels_gen.c 內嵌（runtime 可被 FAT /data/panels/<id>.json 覆蓋）。
# 型號 class（st7789.c／st7796.c）只覆寫需要 code 的行為；加型號＝加 JSON（＋class）。
set(_nc_tft_root "${CMAKE_CURRENT_LIST_DIR}/../../../..")

find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(_nc_panel_gen "${CMAKE_CURRENT_BINARY_DIR}/panel_gen")
if(CMAKE_SCRIPT_MODE_FILE)
    file(GLOB _nc_panel_json "${_nc_tft_root}/ports/_panels/*.json")
else()
    file(GLOB _nc_panel_json CONFIGURE_DEPENDS
         "${_nc_tft_root}/ports/_panels/*.json")
endif()
execute_process(
    COMMAND ${Python3_EXECUTABLE} "${_nc_tft_root}/tools/panel_pack.py"
            --dir "${_nc_tft_root}/ports/_panels" --out "${_nc_panel_gen}"
    RESULT_VARIABLE _nc_panel_pack_rc)
if(NOT _nc_panel_pack_rc EQUAL 0)
    message(FATAL_ERROR "panel_pack 失敗（ports/_panels/*.json）")
endif()
if(NOT CMAKE_SCRIPT_MODE_FILE)
    add_custom_command(
        OUTPUT "${_nc_panel_gen}/nc_panels_gen.c" "${_nc_panel_gen}/nc_panels_gen.h"
        COMMAND ${Python3_EXECUTABLE} "${_nc_tft_root}/tools/panel_pack.py"
                --dir "${_nc_tft_root}/ports/_panels" --out "${_nc_panel_gen}"
        DEPENDS ${_nc_panel_json} "${_nc_tft_root}/tools/panel_pack.py"
        VERBATIM)
endif()

idf_component_register(
    SRCS "tft.c" "tft_panel.c" "tft_ctrl_gpio.c" "tft_bus_spi.c" "tft_bus_i80.c"
         "tft_class.c" "st7789.c" "st7796.c"
         # stage 鏈（純 C、只食 buffer）由 render 的 display backend 執行；
         # 放喺 tft 係因為佢同 panel／frame 格式係同一層軟件（唔碰硬件）。
         "nc_disp_stage.c"
         "${_nc_panel_gen}/nc_panels_gen.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "." "${_nc_panel_gen}"
    # 公開標頭 nc_tft_bus_spi.h 用 nc_spi_bus_* → drv_spi 要 public（transitive include）
    REQUIRES drv_spi
    PRIV_REQUIRES espressif__cjson esp_driver_gpio esp_driver_ledc esp_timer drv_i80 log
)
