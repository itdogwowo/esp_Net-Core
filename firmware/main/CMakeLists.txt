# 出廠預置：直接嵌進 firmware，開機時寫進 data 分區的 config/。
#
# 為什麼不用 fatfs_create_partition_image 預先燒映像：
#   MSC 走 wear levelling，WL 會把分區開頭拿去放自己的 metadata，
#   所以「燒在分區 offset 0 的 FAT 映像」經過 WL 之後對不上 —— 碟會顯示「沒有檔案系統」。
#   改成：firmware 內嵌 → 第一次開機自動格式化 → 寫入預置 → 交給 host。
#   使用者不需要手動格式化；換預置只要改 project/.../data/config/*.json 再 build。
#
# 兩層分工：
#   hardware/wiring.json → 由 tools/ncportgen.py 編成 C 預設（nc_port.c）＋ 產生
#                          hardware.json 出廠預置；**不是**在 runtime 解析 JSON。
#   project/data/config/ → 原樣嵌進 firmware，開機 seed 到 /data/config/。
# 一個層一個檔：system / network / tasks（存在才嵌）；缺的層由 firmware 的預設補。

# IDF 的 component_get_requirements 會在另一個 CMake context 重新 include 這份檔，
# 那時 top-level CMakeLists 的普通變數（PORT_DIR／NC_PROJECT_DIR）唔一定繼承；
# -DPORT/-DPROJECT 的 cache 變數也不一定見得到。唯一可靠的是環境變數 NC_PORT／NC_PROJECT。
if(NOT PORT)
    set(PORT "$ENV{NC_PORT}")
endif()
if(NOT PROJECT)
    set(PROJECT "$ENV{NC_PROJECT}")
endif()
# 同 top-level：WebMaster 中央工具用 NC_PORTS_ROOT 指住網頁 ports 副本；
# env 冇設就係 repo ports（舊行為）。呢個 context 唔一定繼承 top-level 普通變數，
# 所以由 env 重新砌一次。
if(DEFINED ENV{NC_PORTS_ROOT} AND NOT "$ENV{NC_PORTS_ROOT}" STREQUAL "")
    set(NC_PORTS_ROOT "$ENV{NC_PORTS_ROOT}")
else()
    set(NC_PORTS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../ports")
endif()
if(NOT PORT_DIR)
    set(PORT_DIR "${NC_PORTS_ROOT}/hardware/${PORT}")
endif()
# 同 top-level 一樣：用 NC_PROJECT_DIR，唔好用 PROJECT_DIR（CMake project() 會蓋）。
if(NOT NC_PROJECT_DIR AND PROJECT)
    set(NC_PROJECT_DIR "${NC_PORTS_ROOT}/project/${PROJECT}")
endif()
if(NOT EXISTS "${PORT_DIR}/board.json")
    message(FATAL_ERROR "hardware port not found or incomplete: ${PORT_DIR} (PORT=${PORT})")
endif()

# ── main 對 task components 嘅 REQUIRES 跟 project tasks.json（同 top-level 一樣）──
# 被 level=-2（build gate）過濾走嘅 task component 唔存在 → main 唔可以再 require 佢。
set(_nc_task_off "")
if(NC_PROJECT_DIR AND EXISTS "${NC_PROJECT_DIR}/data/config/tasks.json")
    file(READ "${NC_PROJECT_DIR}/data/config/tasks.json" _nc_tasks_json)
    string(JSON _nc_tasks_n ERROR_VARIABLE _nc_tasks_err LENGTH "${_nc_tasks_json}" tasks)
    if(NOT _nc_tasks_err)
        math(EXPR _nc_tasks_last "${_nc_tasks_n} - 1")
        if(_nc_tasks_n GREATER 0)
            foreach(_i RANGE ${_nc_tasks_last})
                string(JSON _nc_tname ERROR_VARIABLE _nc_name_err GET "${_nc_tasks_json}" tasks ${_i} name)
                string(JSON _nc_tlevel ERROR_VARIABLE _nc_lv_err GET "${_nc_tasks_json}" tasks ${_i} level)
                if(NOT _nc_name_err AND NOT _nc_lv_err AND "${_nc_tlevel}" STREQUAL "-2")
                    list(APPEND _nc_task_off "${_nc_tname}")
                endif()
            endforeach()
        endif()
    endif()
endif()
set(_nc_task_reqs "")
foreach(_t IN ITEMS render_task schedule_task trigger_task)
    list(FIND _nc_task_off "${_t}" _off)
    if(_off EQUAL -1)
        list(APPEND _nc_task_reqs "${_t}")
    endif()
endforeach()


# ── 硬體層 → firmware 預設（build-time codegen）──
# 輸出的 nc_port.c 直接是 nc_hardware_cfg_t 的 static const：
#   · 字典字串（OUT/IN、UP/DOWN、IP101、spi/i2c…）在這裡對標成數值
#   · 只有數值，沒有 JSON 文字；比同時嵌 wiring.json ＋ hardware.json 少一半以上
#   · nc_cfg_defaults.c 透過 weak symbol 取用它；host test 沒有生成檔時自動退回內建表
find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(_gen_dir "${CMAKE_CURRENT_BINARY_DIR}/ncport_gen")
set(_gen_c   "${_gen_dir}/nc_port.c")
set(_gen_h   "${_gen_dir}/nc_port.h")
set(_gen_hw  "${_gen_dir}/preset_hardware.json")
set(_gen_dev "${_gen_dir}/preset_driver.json")
set(_gen_dep "${PORT_DIR}/board.json" "${PORT_DIR}/wiring.json"
             "${CMAKE_CURRENT_LIST_DIR}/../../tools/ncportgen.py")
# 晶片能力表（cores／USB link）也是 ncportgen 的輸入；漏了它，改 _chips/*.json
# 不會觸發 regen，生成的 nc_port.c 會與 _chips 講的唔同（曾經發生）。
# CONFIGURE_DEPENDS 只可以在正常 configure 用；script mode（component_get_requirements）
# 會 reject，所以整段要 guard。
if(NOT CMAKE_SCRIPT_MODE_FILE)
    file(GLOB _chip_caps CONFIGURE_DEPENDS "${NC_PORTS_ROOT}/hardware/_chips/*.json")
    list(APPEND _gen_dep ${_chip_caps})
endif()
if(EXISTS "${PORT_DIR}/driver.json")
    list(APPEND _gen_dep "${PORT_DIR}/driver.json")
endif()
# project 的 sdkconfig.defaults 會決定「外接燈具由誰講」：project 一旦覆寫
# CONFIG_NETCORE_PIXEL_*，board 的 driver.json LED 段就讓位（見 ncportgen.py）。
# 所以它也是生成物的輸入 —— 漏了它，改了 project 的 pixel 設定而 nc_port.c 不會重生成。
set(_gen_project_arg)
if(NC_PROJECT_DIR)
    list(APPEND _gen_project_arg --project "${NC_PROJECT_DIR}")
    if(EXISTS "${NC_PROJECT_DIR}/sdkconfig.defaults")
        list(APPEND _gen_dep "${NC_PROJECT_DIR}/sdkconfig.defaults")
    endif()
endif()
# configure 時先跑一次：確保 EMBED_FILES 在 configure 階段就見得到檔案；
# build 時再由下面的 custom command 按 JSON mtime 重新產生。
execute_process(
    COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_LIST_DIR}/../../tools/ncportgen.py"
            --hardware "${PORT_DIR}" --out "${_gen_dir}" ${_gen_project_arg}
    RESULT_VARIABLE _gen_rc)
if(NOT _gen_rc EQUAL 0)
    message(FATAL_ERROR "ncportgen failed for ${PORT_DIR}")
endif()
if(NOT CMAKE_SCRIPT_MODE_FILE)
    add_custom_command(
        OUTPUT  "${_gen_c}" "${_gen_h}" "${_gen_hw}" "${_gen_dev}"
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_LIST_DIR}/../../tools/ncportgen.py"
                --hardware "${PORT_DIR}" --out "${_gen_dir}" ${_gen_project_arg}
        DEPENDS ${_gen_dep}
        COMMENT "hardware JSON → firmware 預設（nc_port.c）"
        VERBATIM)
    add_custom_target(ncport_gen DEPENDS "${_gen_c}" "${_gen_h}" "${_gen_hw}" "${_gen_dev}")
endif()

# hardware.json：如果 project 層有手寫／已提交的檔案，優先用它（用戶空間看得到、改得到）；
# 否則用 ncportgen 由 wiring.json 產生的 preset_hardware.json。
set(_preset_hw "${_gen_hw}")
if(NC_PROJECT_DIR AND EXISTS "${NC_PROJECT_DIR}/data/config/hardware.json")
    set(_preset_hw "${CMAKE_CURRENT_BINARY_DIR}/preset_hardware.json")
    # configure 階段先複製一份，EMBED_FILES 才見得到
    execute_process(
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${NC_PROJECT_DIR}/data/config/hardware.json" "${_preset_hw}")
    if(NOT CMAKE_SCRIPT_MODE_FILE)
        add_custom_command(
            OUTPUT  "${_preset_hw}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${NC_PROJECT_DIR}/data/config/hardware.json" "${_preset_hw}"
            DEPENDS "${NC_PROJECT_DIR}/data/config/hardware.json"
            COMMENT "預置 hardware.json → build")
    endif()
endif()
# driver.json：同 hardware.json 一樣，project 有鏡像就優先嵌入
# （repo 鏡像由 tools/sync_driver_presets.py 生成；冇就用 ncportgen 即時產生）。
# FAT 上的 /data/config/driver.json 係 runtime 最高權威；build-time 只做回退。
set(_preset_dev "${_gen_dev}")
if(NC_PROJECT_DIR AND EXISTS "${NC_PROJECT_DIR}/data/config/driver.json")
    set(_preset_dev "${CMAKE_CURRENT_BINARY_DIR}/preset_driver.json")
    execute_process(
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${NC_PROJECT_DIR}/data/config/driver.json" "${_preset_dev}")
    if(NOT CMAKE_SCRIPT_MODE_FILE)
        add_custom_command(
            OUTPUT  "${_preset_dev}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${NC_PROJECT_DIR}/data/config/driver.json" "${_preset_dev}"
            DEPENDS "${NC_PROJECT_DIR}/data/config/driver.json"
            COMMENT "預置 driver.json → build")
    endif()
endif()
set(_preset_embed "${_preset_hw}" "${_preset_dev}")
foreach(_cfg system network tasks resources)
    if(NC_PROJECT_DIR AND EXISTS "${NC_PROJECT_DIR}/data/config/${_cfg}.json")
        # 用 build-time 的 copy_if_different，而唔係 configure_file：
        # configure_file 只在「CMake 重跑」時複製，只改 JSON 內容唔會觸發
        # ⇒ 嵌進 firmware 的預置會係舊版（實測：改了 routes 但 seed 出嚟仍係舊值）。
        set(_preset_out "${CMAKE_CURRENT_BINARY_DIR}/preset_${_cfg}.json")
        if(NOT CMAKE_SCRIPT_MODE_FILE)
            add_custom_command(
                OUTPUT  "${_preset_out}"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${NC_PROJECT_DIR}/data/config/${_cfg}.json" "${_preset_out}"
                DEPENDS "${NC_PROJECT_DIR}/data/config/${_cfg}.json"
                COMMENT "預置 ${_cfg}.json → build")
        endif()
        list(APPEND _preset_embed "${_preset_out}")
    endif()
endforeach()
# ── TFT 出廠預置（project data/tft/*.json → FAT /data/tft/ seed）──
# ⚠ 呢個唔係 driver pack／runtime fallback：只係「燒錄時預先放去 FAT」嘅 seed。
# firmware 嘅 TFT loader 只讀 FAT `/data/tft/<profile>.json`，冇內嵌 driver、冇 fallback。
# 冇 project data/tft/＝空表（唔影響 build）；用家要預置就放 JSON 入 project data/tft/。
set(_gen_tft_seed "${CMAKE_CURRENT_BINARY_DIR}/tft_seed")
set(_tft_seed_dir "")
if(NC_PROJECT_DIR)
    set(_tft_seed_dir "${NC_PROJECT_DIR}/data/tft")
endif()
set(_tft_seed_json "")
if(NOT CMAKE_SCRIPT_MODE_FILE AND NC_PROJECT_DIR)
    file(GLOB _tft_seed_json CONFIGURE_DEPENDS "${_tft_seed_dir}/*.json")
endif()
execute_process(
    COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_LIST_DIR}/../../tools/tft_seed_gen.py"
            --dir "${_tft_seed_dir}" --out "${_gen_tft_seed}"
    RESULT_VARIABLE _tft_seed_rc)
if(NOT _tft_seed_rc EQUAL 0)
    message(FATAL_ERROR "tft_seed_gen 失敗（project data/tft）")
endif()
if(NOT CMAKE_SCRIPT_MODE_FILE)
    add_custom_command(
        OUTPUT "${_gen_tft_seed}/nc_tft_seed.c" "${_gen_tft_seed}/nc_tft_seed.h"
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_LIST_DIR}/../../tools/tft_seed_gen.py"
                --dir "${_tft_seed_dir}" --out "${_gen_tft_seed}"
        DEPENDS ${_tft_seed_json} "${CMAKE_CURRENT_LIST_DIR}/../../tools/tft_seed_gen.py"
        COMMENT "project data/tft → TFT 出廠 seed"
        VERBATIM)
endif()
# ── 系統最基礎的預設形狀（同 project 無關）──
# ui.json 是 firmware 正式版本 firmware/components/ui/lvgl/ui.json，不是 project 資產；不論這個 project
# 有沒有 UI（NC_LVGL），都嵌入並在開機 seed 到 /data/ui/ui.json。
# 為什麼不靠 lvgl_task 的內嵌版本（nc_ui_global_json）：冇 display 的 build 冇
# 呢個 component，骨架就會少一支 —— 同一份「系統預設形狀」在不同 project 之間
# 就唔一致，而用家要的正正係「所有 project 一樣」。
set(_preset_ui "${CMAKE_CURRENT_BINARY_DIR}/preset_ui.json")
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../components/ui/lvgl/ui.json")
    # configure 階段先複製：EMBED_FILES 在 configure 就要見得到檔。
    execute_process(
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_LIST_DIR}/../components/ui/lvgl/ui.json" "${_preset_ui}")
    if(NOT CMAKE_SCRIPT_MODE_FILE)
        add_custom_command(
            OUTPUT  "${_preset_ui}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${CMAKE_CURRENT_LIST_DIR}/../components/ui/lvgl/ui.json" "${_preset_ui}"
            DEPENDS "${CMAKE_CURRENT_LIST_DIR}/../components/ui/lvgl/ui.json"
            COMMENT "系統預設 ui.json → build")
    endif()
    list(APPEND _preset_embed "${_preset_ui}")
endif()

if(_preset_embed)
    set(_preset_args EMBED_FILES ${_preset_embed})
endif()

if(NC_PROJECT_DIR AND EXISTS "${NC_PROJECT_DIR}/data/config/system.json")
    set(_has_system_preset 1)
else()
    set(_has_system_preset 0)
endif()
if(NC_PROJECT_DIR AND EXISTS "${NC_PROJECT_DIR}/data/config/network.json")
    set(_has_network_preset 1)
else()
    set(_has_network_preset 0)
endif()
if(NC_PROJECT_DIR AND EXISTS "${NC_PROJECT_DIR}/data/config/tasks.json")
    set(_has_tasks_preset 1)
else()
    set(_has_tasks_preset 0)
endif()
if(NC_PROJECT_DIR AND EXISTS "${NC_PROJECT_DIR}/data/config/resources.json")
    set(_has_resources_preset 1)
else()
    set(_has_resources_preset 0)
endif()

# esp_wifi 是「編譯期可得」的相依：P4 冇 radio 所以唔要原生 esp_wifi；
# 非 P4（S3）一定要有，否則 CONFIG_NETCORE_WIFI=y 時 nc_wifi.c 編唔過。
# P4 走外掛協處理器時改要 esp_wifi_remote：它提供**同一個** esp_wifi.h，
# 所以 nc_wifi.c 不需要任何 #ifdef。真正決定「有冇 link 入 image」的仍然是
# CONFIG_NETCORE_WIFI：關閉 → nc_wifi.c 只編 stub → linker 唔會拉入（0 B）。
set(_nc_priv_extra)
if(NOT "${IDF_TARGET}" STREQUAL "esp32p4")
    list(APPEND _nc_priv_extra esp_wifi)
else()
    # P4：esp_wifi 是 remote shim，esp_hosted 才是傳輸層。兩個都列 —— 不能用
    # CONFIG_NETCORE_WIFI_HOSTED 判斷：component CMake 第一輪 configure 睇唔到 CONFIG_*。
    list(APPEND _nc_priv_extra esp_wifi esp_wifi_remote)
endif()
# USB（TinyUSB）只在有 USB OTG 控制器的晶片上存在。用 IDF_TARGET 而不是
# CONFIG_NETCORE_USB_OTG：第一次 configure 時 CONFIG_* 還未生成（同上面 Wi-Fi 的理由）。
# C3／C6／H2 沒有 OTG，TinyUSB 本身就編不過（tusb_mcu.h #error）→ 不能進依賴圖。
if(IDF_TARGET STREQUAL "esp32s3" OR IDF_TARGET STREQUAL "esp32s2" OR IDF_TARGET STREQUAL "esp32p4")
    list(APPEND _nc_priv_extra espressif__esp_tinyusb)
endif()
# 外部任務宿主（plugin＋ncm）只在 NC_ENABLE_TESTS 時存在；release 連 component 都冇。
# （原本還有一個 `_nc_test_reqs` 變數收集 ncm／test_*_tasks，但佢從來冇進
#   PRIV_REQUIRES，2026-11-19 清掉。）

idf_component_register(
    SRCS "main.c" "nc_wifi.c" "nc4_espnow.c" "boot.c" ${_gen_c} "${_gen_tft_seed}/nc_tft_seed.c"
    INCLUDE_DIRS "." "${_gen_dir}" "${_gen_tft_seed}"
    PRIV_REQUIRES fatfs esp_timer esp_partition esp_driver_gpio esp_driver_uart esp_driver_sdmmc
              wear_levelling esp_eth esp_netif lwip esp_event esp_psram nvs_flash
              # driver/：匯流排驅動器（對照舊專案 slave/driver/*_drv.py）
              drv_uart drv_pwm drv_i2c drv_sd bus_core bus_uart hw
                   nc4 mem config ota_action task core bus_net store state nclog file_action
                   sys_action status_action
                   cache
                   # task components（render_task／schedule_task／trigger_task）由 tasks.json 決定：
                   # level=-2 唔 build → 呢度唔 require。見 top-level NC_TASK_OFF。
                   ${_nc_task_reqs}
                   drv_ws2812 drv_apa102
                   esp_driver_usb_serial_jtag
                   ${_nc_priv_extra}
    ${_preset_args}
)
# IDF 6.1 的 component_get_requirements 會用 `cmake -P`（script mode）include 這份檔，
# 那時 add_custom_command／add_dependencies／target_* 全部不是 scriptable。
# 只有 idf_component_register 要在 script mode 跑（它會記錄 requirements）；
# 其餘 build-system 命令一律跳過。
if(NOT CMAKE_SCRIPT_MODE_FILE)
    add_dependencies(${COMPONENT_LIB} ncport_gen)


    target_compile_definitions(${COMPONENT_LIB} PRIVATE NETCORE_HAS_PRESET_TASKS=${_has_tasks_preset})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NETCORE_HAS_PRESET_SYSTEM=${_has_system_preset})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NETCORE_HAS_PRESET_NETWORK=${_has_network_preset})
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NETCORE_HAS_PRESET_RESOURCES=${_has_resources_preset})
# 應用硬件（device）層預置：由 ncportgen 由 driver.json 生成，一定有 → 1
target_compile_definitions(${COMPONENT_LIB} PRIVATE NETCORE_HAS_PRESET_DRIVER=1)
    if(NC_ENABLE_TESTS)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE NC_ENABLE_TESTS=1 ${NC_TEST_ID_DEFS})
    endif()
    # task 被 tasks.json level=-2 過濾走 → main.c 嘅 include／call 要跟住 guard
    if("schedule_task" IN_LIST _nc_task_off)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE NC_TASK_NO_SCHEDULE=1)
    endif()
    if("render_task" IN_LIST _nc_task_off)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE NC_TASK_NO_RENDER=1)
    endif()

    # 最小映像（只印心跳，不碰 USB/MSC/ETH）：用來確認新板子的基礎能不能跑
    if(NETCORE_MINIMAL)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE NETCORE_MINIMAL=1)
    endif()

    # SD sector 計數的 `-Wl,--wrap=sdmmc_*` 已搬去 driver/drv_sd 的 CMakeLists
    #（wrapper 定義同旗標必須同一個 component，2026-11-30 audit §7）。
endif()
