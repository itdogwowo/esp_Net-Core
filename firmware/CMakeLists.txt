cmake_minimum_required(VERSION 3.16)

# ── 兩層 port：硬體板（ports/hardware/）＋ project（ports/project/）──
# 硬體板 = 這塊板「有什麼」；project = 這塊板「跑什麼」。
# 這個 CMakeLists 是 ESP-IDF 工程的根；idf.py 必須在 firmware/ 下跑（或 idf.py -C firmware）。
set(PORT "S3/ESP32-S3-N16R8" CACHE STRING "Hardware board under <repo>/ports/hardware/")
set(PROJECT "" CACHE STRING "Project under <repo>/ports/project/ (optional)")
# ports root：預設主程式 repo ports/；WebMaster 中央工具會用環境變數
# NC_PORTS_ROOT 指去網頁內部獨立副本（web_tools/webmaster/catalog/ports），
# 咁 build 選項同 build 本身都唔使讀主程式 ports。
if(DEFINED ENV{NC_PORTS_ROOT} AND NOT "$ENV{NC_PORTS_ROOT}" STREQUAL "")
    set(NC_PORTS_ROOT "$ENV{NC_PORTS_ROOT}")
else()
    set(NC_PORTS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../ports")
endif()
set(PORT_DIR "${NC_PORTS_ROOT}/hardware/${PORT}")

if(NOT EXISTS "${PORT_DIR}")
    message(FATAL_ERROR "hardware port not found: ${PORT_DIR}")
endif()

# ⚠️ 唔可以叫 PROJECT_DIR：CMake 的 project() 會把 PROJECT_DIR 設成「本 project
# 的 source dir」（= firmware/），子目錄的 CMakeLists 見到的是被蓋掉的值。
# 所以我們的 project 路徑一定要用 NC_ 前綴。
set(NC_PROJECT_DIR "")
if(PROJECT)
    set(NC_PROJECT_DIR "${NC_PORTS_ROOT}/project/${PROJECT}")
    if(NOT EXISTS "${NC_PROJECT_DIR}")
        message(FATAL_ERROR "project not found: ${NC_PROJECT_DIR}")
    endif()
endif()

# IDF 6.1 的 component_get_requirements 在另一個 context 重新 include 元件 CMake；
# 那裡看不到上面的普通變數。把身分放進環境，子 CMake 一定繼承得到。
set(ENV{NC_PORT} "${PORT}")
set(ENV{NC_PROJECT} "${PROJECT}")

# ── 用家定案：task 嘅 build 開關就係 project 嘅 tasks.json（唔使改 CMakeLists）──
# 所有 default project 嘅 tasks.json 都列齊全部 task：
#   · 條目 level == -2 → 呢個 task component **唔加入 build**（板上 status tasks 見唔到）
#   · 條目 level == -1 → 加入 build，runtime 預設唔啟動（普通開關）
#   · 條目 level >= 0 → 加入 build（跑唔跑再由 runtime level／affinity 定）
#   · 冇 tasks.json（--no-project）→ 跟舊行為，全部 task component 加入
# -2 只係 project build gate；firmware runtime 唔做 build，見到 -2 當負數（唔跑）。
# 注意：tasks.json 缺一條 task 時仍然「加入」（backward compat）；新 project 請列齊。
set(NC_TASK_COMPONENT_NAMES lvgl_task player_task player_mix_task player_read_task player_decode_task pixel_effect_task pixel_paint_task pixel_encode_task render_task schedule_task trigger_task audio_task)
if(NC_PROJECT_DIR AND EXISTS "${NC_PROJECT_DIR}/data/config/tasks.json")
    # 改 level 之後下次 idf.py build 會自動 reconfigure（唔使手動改 CMake 或清 build dir）。
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 "${NC_PROJECT_DIR}/data/config/tasks.json")
endif()
if(NC_PROJECT_DIR AND EXISTS "${NC_PROJECT_DIR}/project.json")
    # project.json 的 display／pixel／wifi 開關；改完 make.py 會自動 fresh/rebuild。
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                 "${NC_PROJECT_DIR}/project.json")
endif()
set(NC_TASK_OFF "")
if(NC_PROJECT_DIR AND EXISTS "${NC_PROJECT_DIR}/data/config/tasks.json")
    file(READ "${NC_PROJECT_DIR}/data/config/tasks.json" _nc_tasks_json)
    string(JSON _nc_tasks_n ERROR_VARIABLE _nc_tasks_err LENGTH "${_nc_tasks_json}" tasks)
    if(_nc_tasks_err)
        message(WARNING "tasks.json 讀唔到 tasks 陣列：${_nc_tasks_err}")
    else()
        math(EXPR _nc_tasks_last "${_nc_tasks_n} - 1")
        if(_nc_tasks_n GREATER 0)
            foreach(_i RANGE ${_nc_tasks_last})
                string(JSON _nc_tname ERROR_VARIABLE _nc_name_err GET "${_nc_tasks_json}" tasks ${_i} name)
                string(JSON _nc_tlevel ERROR_VARIABLE _nc_lv_err GET "${_nc_tasks_json}" tasks ${_i} level)
                if(NOT _nc_name_err AND NOT _nc_lv_err AND "${_nc_tlevel}" STREQUAL "-2")
                    list(APPEND NC_TASK_OFF "${_nc_tname}")
                endif()
            endforeach()
        endif()
    endif()
endif()
if(NC_TASK_OFF)
    list(REMOVE_DUPLICATES NC_TASK_OFF)
    message(STATUS "tasks.json level=-2 → 唔編 task：${NC_TASK_OFF}")
endif()

# action/pixel_action 要唔要 include render_task 的 content handler（0x3103/05/06）？
# component CMake 喺 component_get_requirements 的另一個 context 重新 include，
# 睇唔到呢度的普通變數；env 一定繼承得到（同 NC_PORT／NC_PROJECT 一樣）。
if("render_task" IN_LIST NC_TASK_OFF)
    set(ENV{NC_RENDER_TASK_BUILT} "0")
else()
    set(ENV{NC_RENDER_TASK_BUILT} "1")
endif()

# 建置設定（SDKCONFIG_DEFAULTS）＝ 共通預設 → 硬體板覆蓋 → project 覆蓋（後者勝）。
# project 主要是 runtime 設定（project.json ＋ data/config）；但同一塊硬體可以掛
# 不同的外接組合（例如 SuperMini ＋ LED Textkit 佔 GPIO1–5），那組腳位是 build-time
# 的事實，所以 project 可以選擇性帶一份 sdkconfig.defaults 覆寫。沒有這個檔的
# project（絕大多數）行為完全不變。
# 注意：sdkconfig 已經存在時改 defaults 不會自動生效 —— 要 `make.py build … --fresh`。
# 能力碎片（eth-rmii／wifi-hosted-*／nc4-ws／nc4-udp）
# 仍然寫在 board.json 的 profiles，由 tools/ncbuild 用 -DSDKCONFIG_DEFAULTS 傳入。
set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")
if(EXISTS "${PORT_DIR}/sdkconfig.defaults")
    list(APPEND SDKCONFIG_DEFAULTS "${PORT_DIR}/sdkconfig.defaults")
endif()
if(PROJECT AND EXISTS "${NC_PROJECT_DIR}/sdkconfig.defaults")
    list(APPEND SDKCONFIG_DEFAULTS "${NC_PROJECT_DIR}/sdkconfig.defaults")
endif()
# 臨時／實驗覆寫：-DNC_EXTRA_DEFAULTS="a.defaults;b.defaults" 追加在最後（後者勝）。
# 用途：不改 ports/ 的正式設定就跑一次極限配置（例如 16×600）。
# 注意：呢個變數一定要 append 喺上面三段之後，否則會被 set() 蓋掉。
if(NC_EXTRA_DEFAULTS)
    list(APPEND SDKCONFIG_DEFAULTS ${NC_EXTRA_DEFAULTS})
endif()

# ── 測試（名字就是分類：test_*）──
# 測試唔另開「用途資料夾」：目錄名 `test_` 開頭就係測試，後綴決定住邊一層
#   · `test_*_action` → components/action/（指令表）
#   · `test_*_tasks`  → components/tasks/（任務）
# 「測試」同「行為」係同一個座標系：同層，靠名字分辨，唔另開用途資料夾。
# OFF 時呢啲元件**唔加入 EXTRA_COMPONENT_DIRS**：唔編譯、唔 link、唔註冊 ——
# 「唔存在」而唔係靠命名或 runtime 開關。
# 約定：
#   · 測試「功能」→ 用外掛模組（.nct，動態加載）驗證，唔入固件；
#   · 測試「指令」（0xF0xx 量測）→ components/action/test_action（名字帶 test_）；
#   · 效能任務（bench_a/b/c、tcp_sink/src）2026-11-19 已刪 —— 量測改用 0xF0xx
#     指令＋nc_net_raw（rawbench）；
#   · 宿主能力（ncm loader／WAMR）2026-12-22 起已係 S3 production 的一部分，唔再屬 tests。
option(NC_ENABLE_TESTS "測試元件（components/<層>/test_*）" OFF)
# 2026-12-22：NCM／WAMR 係基礎能力 → S3 全部 build（無論 tests／release）都讀
# sdkconfig.tests.defaults（檔名 legacy）；非 S3 只用 stub，唔加入（WAMR Kconfig 唔存在）。
if((NC_ENABLE_TESTS OR IDF_TARGET STREQUAL "esp32s3") AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.tests.defaults")
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.tests.defaults")
endif()
# 測試 ID（分類；**只在 NC_ENABLE_TESTS=ON 時有意義**）：
#   0 = 公共（所有 build 都收，永遠允許）
#   1 = measure    2 = network    3 = pixel    4 = ncm    5..7 保留
# 用法：-DNC_TEST_IDS=0,2,3（0 會自動加入）
# 一個模組可以屬於多個 ID：native 在 build.json 寫 "test_ids": [..]（任何一個被允許就收）；
# C 碼用 #if NC_TEST_ALLOW_<id>。完整契約見 docs/03_notes/test-ids.md。
set(NC_TEST_IDS "0" CACHE STRING "允許的測試 ID（逗號分隔；0=公共，永遠允許）")
set(NC_TEST_ID_DEFS "")
if(NC_ENABLE_TESTS)
    string(REPLACE "," ";" _nc_ids "${NC_TEST_IDS}")
    string(REPLACE " " ";" _nc_ids "${_nc_ids}")
    list(APPEND _nc_ids 0)
    list(REMOVE_DUPLICATES _nc_ids)
    foreach(_id RANGE 0 7)
        list(FIND _nc_ids "${_id}" _pos)
        if(_pos GREATER -1)
            list(APPEND NC_TEST_ID_DEFS "NC_TEST_ALLOW_${_id}=1")
        else()
            list(APPEND NC_TEST_ID_DEFS "NC_TEST_ALLOW_${_id}=0")
        endif()
    endforeach()
    message(STATUS "測試 ID：${_nc_ids}（0 = 公共）")
endif()
option(NC_STACK_ANALYSIS "產生 .su/.ci（給 tools/stack_depth.py 算最壞棧深）" OFF)

# 正式組件（永遠編譯）
set(_nc_extra_dirs
    "${CMAKE_CURRENT_LIST_DIR}/components/sys"
    "${CMAKE_CURRENT_LIST_DIR}/components/action/file_action"
    "${CMAKE_CURRENT_LIST_DIR}/components/action/hw_action"
    "${CMAKE_CURRENT_LIST_DIR}/components/action/ota_action"
    "${CMAKE_CURRENT_LIST_DIR}/components/action/pixel_action"
    "${CMAKE_CURRENT_LIST_DIR}/components/action/sys_action"
    "${CMAKE_CURRENT_LIST_DIR}/components/action/status_action"
    # ── 匯流排驅動器（對照舊專案 slave/driver/*_drv.py）──
    # 一個周邊一個組件：driver/drv_uart、driver/drv_usb、driver/drv_sd、driver/drv_eth
    "${CMAKE_CURRENT_LIST_DIR}/components/driver"
    # ── 外部硬件 driver（用 bus 操作外部晶片／協議；唔係 bus 本身）──
    # 對照舊 mpy lib/hw/*.py；2026-12-22 第一顆：pca9685（I2C 16ch PWM）。
    # 命名：driver=線路／周邊；exdriver=控制外部硬件（晶片／協議）嘅 driver。
    "${CMAKE_CURRENT_LIST_DIR}/components/exdriver"
    # ── 匯流排（通用：NC4 幀、LED(SPI)、LCD(I80) 都會用）──
    # 一個「線的實作」一個組件：bus/net（TCP/WS/UDP）、之後 bus/nc4、bus/led、bus/lcd
    "${CMAKE_CURRENT_LIST_DIR}/components/bus"
    # ── 軟件（工具：演算法／math；唔碰硬體、唔開任務、唔養行為）──
    # pixel：環＋編碼器＋效果引擎（契約／registry／interpreter／抖動）。
    # 具體效果唔喺這裡：它們住 components/sw/effects/<域>_effects/（見下一段）。
    "${CMAKE_CURRENT_LIST_DIR}/components/sw/pixel"
    # mode JSON audio.tracks 播放 engine（WAV／4 軌混音／soft limiter／timeline）。
    # 預設 CONFIG_NETCORE_AUDIO=n：component 仍可 build，audio_task 係空 object、
    # 唔會登記；要開聲先喺 project sdkconfig + tasks.json 開 audio_task（見 sw/audio Kconfig）。
    "${CMAKE_CURRENT_LIST_DIR}/components/sw/audio"
    # ── 效果實作（時間＋參數 → canonical 畫面）──
    # 一個域一個 component：components/sw/effects/<域>_effects/。
    # 規則見 docs/03_notes/behavior-taxonomy.md §2.0（引擎 vs 實作）／§3。
    "${CMAKE_CURRENT_LIST_DIR}/components/sw/effects/pixel_effects"
    # 模式目錄（NCMODES）：local 掃描同 remote 查詢都寫入同一本；0x31xx 指令住 action/pixel_action。
    "${CMAKE_CURRENT_LIST_DIR}/components/sys/mode")

# ── 任務（生產任務）：邊個 task component 加入，睇上面 NC_TASK_OFF（project tasks.json）──
# ── 顯示（TFT／LVGL／player 三分）：CMake option gate ──
# 為什麼用 CMake option 而唔用 Kconfig：
#   top-level 喺 project() 之前讀唔到 CONFIG_*；而且 LVGL 係 managed component，
#   component manager 喺 project() 內 resolve 依賴，所以要喺加入 EXTRA_COMPONENT_DIRS
#   之前就決定「呢個 build 要唔要 lvgl_task／player tasks」。builder 每次明確傳
#   -DNC_TFT=ON/OFF -DNC_LVGL=ON/OFF -DNC_PLAYER=ON/OFF（cache 會記舊值）。
# 語義：
#   · NC_TFT    ：TFT 面板層＋display page ring＋render display backend（NC_HAS_LCD）。
#   · NC_LVGL   ：LVGL UI／lvgl_task；必須 NC_TFT=ON（亦係唯一追加 display defaults 的開關）。
#   · NC_PLAYER ：player 媒體庫／player tasks；必須 NC_TFT=ON；唔依賴 LVGL。
# option 一定要喺 task loop 之前定義：下面要即時用 NC_PLAYER 過濾 player*_task。
option(NC_TFT "TFT 面板層／display page ring（project.json tft=true）" OFF)
option(NC_LVGL "LVGL UI／lvgl_task（project.json lvgl=true；需要 NC_TFT）" OFF)
option(NC_PLAYER "播放器 pipeline／player tasks（project.json player=true；需要 NC_TFT）" OFF)
if(NC_LVGL AND NOT NC_TFT)
    message(FATAL_ERROR "NC_LVGL=ON 需要 NC_TFT=ON（LVGL 唔可以獨立於 TFT）")
endif()
if(NC_PLAYER AND NOT NC_TFT)
    message(FATAL_ERROR "NC_PLAYER=ON 需要 NC_TFT=ON（player 經 TFT page ring 輸出）")
endif()

# pixel 管線四層四任務（2026-11-25）：pixel_effect_task → pixel_paint_task →
# pixel_encode_task → render_task（公用推送／渲染）；另有 trigger_task／schedule_task；
# lvgl_task／player_*_task 喺下面 display feature blocks 加入（同樣跟 NC_TASK_OFF／
# NC_LVGL／NC_PLAYER；NC_PLAYER=OFF 時就算 tasks.json level>=0 都唔加 player task）。
foreach(_t IN LISTS NC_TASK_COMPONENT_NAMES)
    if(_t STREQUAL "lvgl_task")
        continue()
    endif()
    if(_t MATCHES "^player.*_task$" AND NOT NC_PLAYER)
        continue()
    endif()
    list(FIND NC_TASK_OFF "${_t}" _off)
    if(_off EQUAL -1)
        list(APPEND _nc_extra_dirs "${CMAKE_CURRENT_LIST_DIR}/components/tasks/${_t}")
    endif()
endforeach()
# effect_bench：純效果效能（0xF065），**測試／量測專用**。
# 只有建置 EffectPerf project 才加入 component；production／Show 映像連目錄都唔掃。
# 用 NC_PROJECT 環境變數（builder 每次 idf.py 都會帶）判定，避免 CONFIG_* 未載入
# 前（project() 之前）就讀 Kconfig 的時序問題。
if(DEFINED ENV{NC_PROJECT} AND "$ENV{NC_PROJECT}" MATCHES "EffectPerf")
    list(APPEND _nc_extra_dirs
         "${CMAKE_CURRENT_LIST_DIR}/../modules/lab/components/effect_bench")
endif()
# 外部任務宿主（2026-12-22 用家定案：NCM／WAMR／.nce 係系統基礎能力，release 都要有）：
#   sw/plugin（WAMR 解碼／執行；非 S3 用 stub）＋ sys/ncm／sys/ncm_boot（components/sys 自動掃到）。
# 唔再只喺 NC_ENABLE_TESTS 才加入；--tests 只加測試指令／lab components。
list(APPEND _nc_extra_dirs
     "${CMAKE_CURRENT_LIST_DIR}/components/sw/plugin")
# 測試元件：唔逐一列出 —— 名字 `test_` 開頭就係登記。
# 位置由後綴決定（test_*_action 在 action/、test_*_tasks 在 tasks/），
# 所以新增測試元件只要放對層、叫對名，唔使再改呢個檔。
# NC_ENABLE_TESTS=OFF 時一個都唔加入 → 唔編譯、唔 link、唔存在。
if(NC_ENABLE_TESTS)
    # 測試／實驗一律住 modules/lab（2026-11-29 用家定案：firmware 只放產品）。
    list(APPEND _nc_extra_dirs
         "${CMAKE_CURRENT_LIST_DIR}/../modules/lab/components")
    file(GLOB _nc_test_dirs CONFIGURE_DEPENDS
         "${CMAKE_CURRENT_LIST_DIR}/components/*/test_*")
    foreach(_nc_test_dir IN LISTS _nc_test_dirs)
        if(IS_DIRECTORY "${_nc_test_dir}"
           AND EXISTS "${_nc_test_dir}/CMakeLists.txt")
            list(APPEND _nc_extra_dirs "${_nc_test_dir}")
        endif()
    endforeach()
    unset(_nc_test_dirs)
    unset(_nc_test_dir)
endif()
# ── 顯示 feature blocks（EXTRA_COMPONENT_DIRS）──
# LVGL 公共 build 設定：只喺 NC_LVGL build 追加（LVGL Kconfig 先存在）；
# project 唔再各自抄一份；LV_OS／font／cache policy 全部 project 共用。
if(NC_LVGL AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.display.defaults")
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.display.defaults")
endif()
if(NC_TFT)
    # LCD 面板層（panel init／rotation／亮度／rect submit、page ring、亮度偏好）係軟件
    # → components/sw；純硬體（SPI／I80 匯流排）住 components/driver，唔含面板邏輯。
    list(APPEND _nc_extra_dirs "${CMAKE_CURRENT_LIST_DIR}/components/sw/tft")
endif()
if(NC_LVGL OR NC_PLAYER)
    # 播放器媒體庫／輸入 adapter（純 C library；lvgl_task 的 nc_ui_data 用 nc_media）。
    list(APPEND _nc_extra_dirs "${CMAKE_CURRENT_LIST_DIR}/components/sw/player")
endif()
if(NC_LVGL)
    # 任務層（同 pixel_*_task 一樣住 components/tasks）；同樣跟 tasks.json level=-2 過濾。
    list(FIND NC_TASK_OFF "lvgl_task" _lvgl_off)
    if(_lvgl_off EQUAL -1)
        list(APPEND _nc_extra_dirs "${CMAKE_CURRENT_LIST_DIR}/components/tasks/lvgl_task")
    endif()
endif()
if(NC_TFT)
    message(STATUS "顯示：TFT 已加入建置（LVGL=${NC_LVGL}、PLAYER=${NC_PLAYER}）")
endif()
set(EXTRA_COMPONENT_DIRS ${_nc_extra_dirs})

# ── 靜態棧深分析（tools/stack_depth.py）──
# 每個 .c 額外產生 .su（每個函數的框大小）與 .ci（呼叫圖，含框大小）。
# 有它們就可以「算」出最壞情況深度，而唔係靠 runtime 採樣（HWM 只覆蓋走過的路）。
# 必須在 project() 之前設定，才會套用到所有組件。
if(NC_STACK_ANALYSIS)
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -fstack-usage -fcallgraph-info=su")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fstack-usage -fcallgraph-info=su")
endif()

# ncm／ncm_boot 住喺 components/sys/ 之下 → IDF 一定會掃到（2026-12-22 起 release 都有；
# plugin 亦已一律加入，唔再需要 EXCLUDE_COMPONENTS ncm）。

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp_net_core)

# ── 第三方 component 的 IDF 6 補丁（WAMR）────────────────────────
# managed_components/ 唔入 git：依賴 resolver 喺 configure（project() 裡面）抓一份
# 乾淨的上游落嚟。呢度喺 project() 之後、真正編譯之前套補丁；腳本 idempotent，
# 已補過唔會再改（唔會令 WAMR 每次 configure 都重新編譯）。
# 詳情同四個補丁位見 tools/patch_wamr.py 頂部註解。
set(_nc_wamr_dir "${CMAKE_CURRENT_LIST_DIR}/managed_components/espressif__wasm-micro-runtime")
if(NOT CMAKE_SCRIPT_MODE_FILE AND EXISTS "${_nc_wamr_dir}")
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        execute_process(
            COMMAND ${Python3_EXECUTABLE}
                    "${CMAKE_CURRENT_LIST_DIR}/../tools/patch_wamr.py"
                    --component "${_nc_wamr_dir}"
            RESULT_VARIABLE _wamr_patch_rc
            OUTPUT_VARIABLE _wamr_patch_out)
        if(NOT _wamr_patch_rc EQUAL 0)
            message(WARNING "WAMR 補丁套用失敗：${_wamr_patch_out}")
        endif()
    endif()
endif()

# ── 第三方 component 的 MSC media-ready 閘門（esp_tinyusb 3.0.1）────────────
# managed_components/ 唔入 git；同 WAMR 一樣喺 project() 後、編譯前自動補。
# 未 ready 的 storage 唔可以對 Windows 講 TEST UNIT READY／報容量；
# 詳情同所有補丁位見 tools/patch_tinyusb_msc.py 頂部註解。呢個係必要補丁，
# 套唔到就 configure fail（唔好靜默用返舊行為，否則又會太早派 drive letter）。
set(_nc_tinyusb_dir "${CMAKE_CURRENT_LIST_DIR}/managed_components/espressif__esp_tinyusb")
if(NOT CMAKE_SCRIPT_MODE_FILE AND EXISTS "${_nc_tinyusb_dir}")
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        execute_process(
            COMMAND ${Python3_EXECUTABLE}
                    "${CMAKE_CURRENT_LIST_DIR}/../tools/patch_tinyusb_msc.py"
                    --component "${_nc_tinyusb_dir}"
            RESULT_VARIABLE _nc_tusb_patch_rc
            OUTPUT_VARIABLE _nc_tusb_patch_out)
        if(NOT _nc_tusb_patch_rc EQUAL 0)
            message(FATAL_ERROR "esp_tinyusb MSC media-ready 補丁套用失敗：${_nc_tusb_patch_out}")
        endif()
    else()
        message(FATAL_ERROR "搵唔到 Python3，套用唔到 esp_tinyusb MSC media-ready 補丁")
    endif()
endif()
