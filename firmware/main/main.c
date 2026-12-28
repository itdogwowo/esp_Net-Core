// esp_Net-Core — 主程式（開機階段表 ＋ USB 應用層）
//
// USB 一條線可以同時提供：
//   • MSC  → 一個隨身碟，內容是 data 分區（config / pixel assets）—— 預設唔交（links[].msc=0）
//   • CDC  → 一個 COM port，當 console 或 NC4 通道（OTG 時）；USJ 時係另一條 driver
//
// 開機順序（使用者不需要手動格式化）：
//   第一次／fs_format=1／換韌體（fw_hash 變）→ 格式化 → 寫入 F.preset（出廠預置）
//   → 之後只讀 F.live。換韌體等於 factory reset（2026-12-10 用家定案）。
//
// 逃生門：Windows 端要重燒時，USB 被 TinyUSB 佔住，esptool 進不了 download mode。
// 兩個軟體路徑可解，都不需要精確按鍵時機：
//   1. 按住 BOOT 3 秒 → 拉低 GPIO0 + hold + restart → ROM 進 download mode
//   2. CDC 收到字串 "DFU" → 同上
//
// 量測：心跳印「絕對 µs + 間隔」。複製大檔時看 dt，若出現 ~900ms 缺口就是 async IO 沒生效。

// **sdkconfig.h 必須最先 include**：下面幾個能力巨集（NC_HAS_USB／NC_HAS_ETH／
// NC_PLAN_CLS_BULK）用 CONFIG_* 做條件編譯。ESP-IDF 6 已經**不再**替你 -include
// sdkconfig.h（v5 時代的隱含行為），所以晚過這裡 include 的話，`#if CONFIG_SPIRAM`
// 會當成 0 —— 2026-11-17 實測：S3（8 MB PSRAM）的 NC_PLAN_CLS_BULK 靜靜變成
// INTERNAL，nc4 回覆幀（2×2,615 B）落在內部 RAM，而 ncm 的 512 KB arena 直接
// 「要內部 RAM 512 KB」→ plan fail → ncm 任務唔啟動。編譯零 warning，只有 status
// 的 plan 帳看到 fail；這一 include 是那個 bug 的修正。
#include "sdkconfig.h"

// ── USB 能力（TinyUSB／CDC）─────────────────────────────────────
// 由 Kconfig 的 NETCORE_USB_OTG 決定，而它的 default 跟官方的 SOC_USB_OTG_SUPPORTED：
//   有 OTG 的晶片（S3／S2／P4）→ 自動 y，整組 USB 服務組編入；
//   冇的（C3／C6／H2）→ 自動 n，連定義都不編（省 ~21.7 KB）。
// 所以這裡不再有任何 CONFIG_IDF_TARGET_* —— 晶片差異留在 Kconfig，
// 執行期開不開由 system.json 的 "usb" 段決定。
#define NC_HAS_USB CONFIG_NETCORE_USB_OTG

// ── ETH 能力 ─────────────────────────────────────────────────
// 2026-11-11：這裡以前用 `#if !NC_HAS_USB` 借代「P4」—— 把 ETH、TCP/WS/UDP、
// SD、雙核全部掛在 USB 這個巨集下面。結果是：P4 一旦有 USB，ETH 就整組被編掉；
// 而 C3（真的沒有 USB）卻會把所有 P4 專屬的東西都編進來。
// 現在 ETH 有自己的巨集：CONFIG_ETH_ENABLED 由 profile（eth-rmii）決定開不開。
// 現在 ETH 有自己的巨集：以 **SOC 能力**判斷（C3／C6 冇 EMAC）。
// 注意唔可以用 CONFIG_ETH_ENABLED：它只是「driver 元件存在」的開關，
// 在 C3 一樣是 y（元件通用），但 emac 的實作是空的。
#define NC_HAS_ETH CONFIG_SOC_EMAC_SUPPORTED

// ── 核心數 ───────────────────────────────────────────────────
// 雙核（S3／P4）與單核（C3／C6／H2）共用同一份程式碼：任何「擺去 core1」
// 的地方都收斂成 macro，單核時自動變 0 —— 不在散落的地方寫 #if。
#define NC_CORE_COUNT   CONFIG_FREERTOS_NUMBER_OF_CORES
#define NC_ROUTE_CORE1  ((NC_CORE_COUNT > 1) ? 1 : 0)

// ── 大而冷的緩衝要放哪裡 ─────────────────────────────────────
// macro 已搬去 nc_plan.h（2026-11-28）：ncm 接線搬出 main 之後兩邊都要用。

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include "driver/gpio.h"
#include "driver/uart.h"

#if NC_HAS_ETH
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "lwip/sockets.h"
#endif
#include "driver/rtc_io.h"
#include "esp_check.h"
#include "esp_app_desc.h"      // esp_app_get_description()：韌體指紋（換版時格式化 data）
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_memory_utils.h"   // esp_ptr_external_ram()：STATUS 要講回覆幀係唔係在 PSRAM
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_private/esp_clk.h"
#include "esp_psram.h"
#include <ctype.h>
#include <errno.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "wear_levelling.h"

#include "ff.h"
#include "nc4.h"
#include "nc_action.h"
#include "nc4_bus.h"
#include "nc4_link.h"
#include "nc4_defer.h"
#include "nc4_discovery.h"
#include "nc4_espnow.h"
#include "nc4_line_net.h"
#include "nc_net_lines.h"
#include "nc_net_raw.h"

#include "nc4_web.h"
#include "nc4_router.h"
#include "nc_task.h"
#include "nc_prio.h"
#ifndef NC_TASK_NO_SCHEDULE
#include "nc_schedule.h"       // 定時排程的虛擬線 sched（tasks/schedule_task）
#endif
#ifndef NC_TASK_NO_RENDER
#include "nc_render.h"         // 公用輸出層 render_task（tasks/render_task）
#endif
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_mac.h"
#include "nc_mem.h"
#include "nc_plan.h"
#include "nc_hub.h"
#include "nc_uart_drv.h"
#include "nc_pwm_drv.h"
#include "nc_i2c_drv.h"
#include "nc_drv_sd.h"        // SD 卡 handle 交 driver（bench 由 lab 經呢個取；audit §7）
#include "nc_hw.h"

#include "nc_buf.h"
#include "nc_ota_action.h"
#include "nc4_ws.h"
#include "nc4_udp.h"
#include "nc_cfg.h"
#include "nc_port.h"          // build-time 由 hardware/board.json + _chips/*.json 產生
#include "nc_tft_seed.h"      // build-time 由 project data/tft/*.json 產生（只做 FAT seed）

// nc_cfg_defaults.c 以 weak 方式引用 generated nc_port_usb_kind()：weak undefined
// symbol **唔會**令 linker 由 libmain.a 抽出 nc_port.o，於是 nc_cfg_usb_default_kind()
// 永遠行 fallback（CDC），即使 wiring 寫 usj-fs（2026-11-17 P4 實測）。
// 呢個指標係**強引用**（真函數位址），負責把 nc_port.o 拉入；usb_resolve() 會真讀
// 一次做 config／hardware 交叉核對，順便證明佢唔係死碼。
//
// 唔用 __attribute__((retain))：xtensa GCC 15（IDF 6.0.3）冇實作佢，會報
// 'retain' attribute ignored [-Werror=attributes]，整個 build 失敗。
extern uint8_t nc_port_usb_kind(uint8_t idx);
static uint8_t (*const s_usb_kind_lookup)(uint8_t) = nc_port_usb_kind;
#include "cJSON.h"
#include "nc_store.h"
#include "boot.h"

#include "diskio_impl.h"     // ff_diskio_get_drive / ff_diskio_unregister
#include "diskio_sdmmc.h"    // ff_diskio_register_sdmmc
#include "driver/sdmmc_host.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "nc_boot.h"
#include "nc_log.h"
#include "nc_state.h"
#include "nc_state_api.h"
#include "nc_state_boot.h"
#include "nc_cred.h"        // 權威 DB：WiFi 憑證（多組 SSID），開機一定讀
#include "nc_state_db.h"    // NCSTORE：權威 DB 的記錄數／generation（status cfg.db）
#include "nc_cache_tbl.h"   // 統一快取狀態表：Phase A 只登記狀態＋status cache
#include "nc_cache_dict.h"  // 統一 cache key 字典（NCDICT；所有 cache .ncst）
#include "nc_mode_catalog.h" // 模式目錄（NCMODES）：全板唯一一本模式清單
#include "nc_state_file.h"
#include "nc_state_schema.h"
#include "nc4_diag.h"
#include "nc_file_action.h"
#include "nc_status.h"
// .nce 值流信箱係 pixel effect 任務嘅一部分（writer=ncm 模組任務、
// reader=effect 任務；單 writer／單 reader 雙緩衝）。pixel 關就完全唔 link。
#if defined(CONFIG_NETCORE_PIXEL) && CONFIG_NETCORE_PIXEL
#include "nc_px_nce.h"
#endif
#include "nc_wifi.h"
#include "nc_core.h"
#ifdef NC_ENABLE_TESTS
#endif

#if NC_HAS_USB
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tinyusb_console.h"
#include "tinyusb_default_config.h"
#include "tinyusb_msc.h"
#include "tusb.h"              // tud_cdc_n_connected()：log 出口要知主機有冇開 port
#endif

static const char *TAG = "netcore";

// 開機階段 HWM：main 究竟邊一段用最多 stack（之後決定 stack 大細）
#define MAIN_HWM(tag) ESP_LOGW(TAG, "main hwm %-10s = %u", tag, \
                                (unsigned)uxTaskGetStackHighWaterMark(NULL))

// 解碼跑在哪個核心：router 決定（`nc4.routes[].out` 的第一個 `decodeN`），沒有編譯期巨集。

// UART 迴路（lazy 初始化：只有跑 UART 測試時才碰 IO7/8）
// UART 的狀態由 driver 管（nc_uart_drv_ready()）。

static uint16_t s_cid = NC4_ADDR_BROADCAST;   // 自己的 2B 協議位址
// master_cid 只存「這次開機讀到的值」：decoder 要到 B06 才建立，
// 所以身份一定要記住、等建立之後再套（見 ph_declare 的 decoders_set_identity）。
static uint16_t s_master_cid = NC4_ADDR_BROADCAST;

// 這顆晶片的 USB 能力（編譯期表，runtime 只讀）：app_main 最前面由
// CONFIG_IDF_TARGET 查一次，之後預設、decoder 數量、STATUS 都用它。
// NULL = 表裡沒有這個 target（新晶片）→ 一律走保守預設並在開機 log 講清楚。
static const nc_cfg_chip_t *s_chip;

// 零複製：RX task 一次 recv 進「剛好一整幀」，decode task 直接在插槽上解析
// （PUSH 模式才有意義；NVS net/frame_align，預設 1）
static bool s_frame_align = true;
static volatile uint32_t s_rx_resync;   // 丟掉幾個 byte 才重新同步（正常應該 0）
// RX 診斷（0xF008 會一起回）：看出時間花在「等資料」還是「等插槽」
static volatile uint32_t s_rx_hub_full;      // push_begin 拿不到格子
static volatile uint32_t s_rx_sel;           // select() 次數
static volatile uint32_t s_rx_sel_to;        // select() 逾時次數
static volatile uint64_t s_rx_fill_us;       // fill_frame 總耗時
static volatile uint32_t s_rx_frames;        // 成功收到的幀數

#define BOOT_BUTTON_GPIO   GPIO_NUM_0
#define MSC_MOUNT_POINT    "/data"
#define SD_MOUNT_POINT     NC_STORE_SD_MOUNT   // 定義喺 nc_store.h，跟 FILE_QUERY 共用
#define PRESET_DIR          MSC_MOUNT_POINT "/config"
#define PRESET_HARDWARE_PATH PRESET_DIR "/hardware.json"
#define PRESET_SYSTEM_PATH  PRESET_DIR "/system.json"
#define PRESET_NETWORK_PATH PRESET_DIR "/network.json"
#define PRESET_TASKS_PATH   PRESET_DIR "/tasks.json"
#define PRESET_RESOURCES_PATH PRESET_DIR "/resources.json"
#define PRESET_DRIVER_PATH    PRESET_DIR "/driver.json"
// 卷標 = 品牌縮寫 + "-" + 16-bit CID（FAT 卷標上限 11 字元）：
//   "NC-" + "A57C" → "NC-A57C"
// 不能寫成 Net-Core_A57C（14 字元，f_setlabel 會回 FR_INVALID_NAME）。
#define VOLUME_PREFIX      "NC-"

// UART 測試迴路（IO7 / IO8 外部短接）：速度動態可調
#define UART_TEST_PORT     UART_NUM_1
#define UART_TEST_TX_PIN   7
#define UART_TEST_RX_PIN   8
// UART 的緩衝照 CDC 的形狀：8 KB TX／4 KB RX 的環是「照抄放大」年代留下的。
// 實測（921600 baud、迴路）：producer 每次最多搬 242 B；一幀 18 B 的指令
// 以前的 1 KB slot 會令 read 等到填滿才返回（見 uart_bus_read 的註解）。
// 1 KB ≈ 線速 11 ms。對照實驗（buffer-tightening §4.5）：1 KB 與 2 KB 在同樣的
// 98% 線速混合 soak 都是「約每 1,500 循環 1 次 CRC」（1 KB：3/4,135；2 KB：1/1,620），
// 而且兩者 slot_full 都是 0 → 那個偶發不是環容量問題，所以留貼身的 1 KB。
#define UART_TEST_RX_BUF   1024
#define UART_TEST_TX_BUF   1024      // TX 只由測試指令用（UART 的 send 未接）；1 KB 已足夠
#define UART_TEST_DEF_BAUD 921600

// ── 專屬測試域 0xFxxx（不屬於任何產品功能，可隨時刪）──
// 0xF001 DEV_BENCH  size(u16) iters(u16) mode(u8) → 0xF002 DEV_RSP (str_u16len JSON)
//   mode 0 = decode、1 = pack（純 CPU，不碰 flash／網路）
//   （mode 2/3/4 擦寫 OTA 分區，已移除：任何通道打一幀就能擦 OTA slot）
#define NC4_CMD_DEV_BENCH  0xF001
#define NC4_CMD_DEV_RSP    0xF002
// 0xF003 HUB_BENCH  iters(u32) → 0xF004 HUB_RSP (str JSON)
//   雙核交換：writer 固定 core 1、reader 固定 core 0
#define NC4_CMD_HUB_BENCH  0xF003
#define NC4_CMD_HUB_RSP    0xF004
// 0xF00A NET_TUNE  split(u8) core(u8) → 寫 NVS，下次開機生效
#define NC4_CMD_NET_TUNE   0xF00A
// 0xF008 BUS_STATS  [reset:u8] → 0xF009 {"bus":[...],"resync":N}
//   每條 bus 的 frames / mb / copied / parse_ms / us_per_frame（copied=0 就是零複製）
#define NC4_CMD_BUS_STATS  0xF008
#define NC4_CMD_BUS_RSP    0xF009
// 0xF00D CDC_TX_BENCH  bytes(u32) chunk(u16) mode(u8) → 0xF002 DEV_RSP
//   量「裝置 → 主機」CDC 吞吐；log 管道要幾大個 ring 由這支決定。
//   mode 0 = 連續寫、最後 flush 一次（理想吞吐）
//   mode 1 = 每個 chunk flush 一次（模擬「一行 flush 一次」的成本）
#define NC4_CMD_CDC_TX_BENCH 0xF00D

// bench 域（對齊 slave/schema/bench.json）
#define NC4_CMD_BENCH_READY   0x1811
#define NC4_CMD_BENCH_DATA    0x1812
#define NC4_CMD_BENCH_RESULT  0x1813
#define NC4_CMD_BENCH_REPORT  0x1814

// sys 域（sys.json）
#define NC4_CMD_SET_MASTER 0x1016
#define NC4_CMD_SYS_TASK_QUERY 0x1005
// 節點發現（搜尋掃描）——吸收 mp_Net-Core 2026-10 真機定案
#define NC4_CMD_SLAVE_ANNOUNCE 0x1002
#define NC4_CMD_IDENTIFY_REQ   0x100D
#define NC4_CMD_IDENTIFY_RSP   0x100E

#define NC4_DISC_RETRY_K      1       // 節點回覆重試次數（舊項目預設 1：漏的靠主控再掃）
#define NC4_DISC_FF_KEEP      4
#define NC4_CMD_SYS_TASK_RSP   0x1006

// status 域：0x1101–0x1104 已用（GET / RSP / SET / ACK），路由器由 0x1105 開始
#define NC4_CMD_ROUTE_GET 0x1105
#define NC4_CMD_ROUTE_RSP 0x1106

// project/data/config/*.json 由 EMBED_FILES 嵌進 firmware（一個層一個檔）
// hardware.json 不是手寫檔案：它由 tools/ncportgen.py 從 hardware/wiring.json 產生，
// 內容是「這塊板的完整硬體預設」，用戶插上 USB 就看得到可以改的欄位。
extern const uint8_t preset_hardware_start[] asm("_binary_preset_hardware_json_start");
extern const uint8_t preset_hardware_end[]   asm("_binary_preset_hardware_json_end");
#if NETCORE_HAS_PRESET_SYSTEM
extern const uint8_t preset_system_start[]  asm("_binary_preset_system_json_start");
extern const uint8_t preset_system_end[]    asm("_binary_preset_system_json_end");
#endif
#if NETCORE_HAS_PRESET_NETWORK
extern const uint8_t preset_network_start[] asm("_binary_preset_network_json_start");
extern const uint8_t preset_network_end[]   asm("_binary_preset_network_json_end");
#endif

#if NETCORE_HAS_PRESET_TASKS
extern const uint8_t preset_tasks_start[]   asm("_binary_preset_tasks_json_start");
extern const uint8_t preset_tasks_end[]     asm("_binary_preset_tasks_json_end");
#endif
#if NETCORE_HAS_PRESET_RESOURCES
extern const uint8_t preset_resources_start[] asm("_binary_preset_resources_json_start");
extern const uint8_t preset_resources_end[]   asm("_binary_preset_resources_json_end");
#endif
// 應用硬件（device）層：generated（由 driver.json）→ 第一次開機 seed 到 FAT；
// 之後用戶改 /data/config/devices.json 即係改 device 設定（reboot 生效）。
#if NETCORE_HAS_PRESET_DRIVER
extern const uint8_t preset_driver_start[] asm("_binary_preset_driver_json_start");
extern const uint8_t preset_driver_end[]   asm("_binary_preset_driver_json_end");
#endif

// ── UI／pixel 的框架（2026-12-10 用家要求）──
// 換韌體會清 /data（見 nc_boot.c），如果連目錄都冇，用戶就睇唔到「應該擺邊」。
// 所以開機 seed 目錄＋最小合法檔，但**唔放具體內容**：有骨架、冇資料。
#define UI_CFG_SEED_PATH     MSC_MOUNT_POINT "/ui/ui.json"
#define PIXEL_REG_SEED_PATH  MSC_MOUNT_POINT "/pixel/registry.json"

// 系統預設 ui.json：firmware 正式版本 firmware/components/ui/lvgl/ui.json，由 main/CMakeLists 嵌入，
// 同 project／有冇 display 完全無關（見 CMakeLists 的說明）。
extern const uint8_t preset_ui_start[] asm("_binary_preset_ui_json_start");
extern const uint8_t preset_ui_end[]   asm("_binary_preset_ui_json_end");

// /pixel/registry.json 骨架：合法但空（auto_play=0 唔會自己播）。
// on_end／hold_ms 只係把可用旋鈕寫出來，值同「缺欄位時的預設」一樣。
static const char k_min_pixel_registry[] =
    "{\n  \"auto_play\": 0,\"on_end\": \"loop\",\"hold_ms\": 0,\"list\": []\n}\n";

// 效果檔的空骨架：掃描器認得 effects.json（多個效果）＋ catalog 會回寫這裡。
static const char k_min_effects_json[] =
    "{\n  \"version\": 1,\"effects\": []\n}\n";

// 每個目錄一份說明：目錄唔係空，用戶一睇就知要擺乜、格式係點。
// 掃描器只讀 *.json／*.nce，README.md 唔會被當成內容。
static const char k_readme_effects[] =
    "# effects/ — 波形（效果）\n"
    "\n"
    "開機掃描三種載體（同一張表，key = name）：\n"
    "  effects.json   多個效果（現有一支空殼，貼入 effects 陣列即可）\n"
    "  <name>.json     單一效果，檔名就係 name\n"
    "  <name>.nce      WAMR 插件模組\n"
    "\n"
    "最小單一效果（複製改名）：\n"
    "  {\"name\":\"demo\",\"program\":[{\"type\":\"math_now\",\"F\":10,\"end_Time\":256}]}\n"
    "\n"
    "「有冇效果」同「會唔會播」係兩件事：播放由 /pixel/registry.json ＋ modes 決定。\n";

static const char k_readme_map[] =
    "# map/ — 像素映射（邊粒燈屬於邊一組）\n"
    "\n"
    "一個檔一張 map，最小範例（複製改名）：\n"
    "  {\"id\":1,\"name\":\"matrix\",\"groups\":[\n"
    "    {\"id\":1,\"name\":\"full\",\"sel\":[{\"type\":\"ws2812\",\"sel\":\":\"}]}]}\n"
    "\n"
    "mode 用 \"mapping\":\"<map 名>\" ＋ \"map\":[{\"group\":\"<map>.<group>\",\n"
    "\"effect\":\"<效果名>\",\"write\":\"rgb\"}] 引用。\n"
    "夾內冇檔＝未定義任何 map（pair 只會 W log，唔會 boot loop）。\n";

static const char k_readme_modes[] =
    "# modes/ — 模式（效果 × 映射 × 播放參數）\n"
    "\n"
    "一個檔一個 mode，最小範例（複製改名）：\n"
    "  {\"id\":2,\"name\":\"color\",\"mapping\":\"matrix\",\"maxF\":0,\n"
    "   \"map\":[{\"group\":\"matrix.full\",\"effect\":\"breathe\",\"write\":\"rgb\"}]}\n"
    "\n"
    "次序／自動播放由 /pixel/registry.json（list、auto_play、hold_ms、on_end）決定；\n"
    "UI 模式卡同 0x3101／0x3103 讀同一份。夾內冇檔＝冇模式可播。\n";

static const char k_readme_ui_pages[] =
    "# pages/ — FAT 頁面覆蓋（熱載入）\n"
    "\n"
    "放 <id>.json 會 1 秒內自動登記；同名覆蓋內嵌頁、刪檔回復內嵌。\n"
    "最小頁面（複製改名）：\n"
    "  {\"meta\":{\"id\":\"lab\",\"title\":\"Lab\",\"category\":\"system\"},\n"
    "   \"root\":{\"type\":\"screen\",\"children\":[{\"type\":\"label\",\"text\":\"Lab\",\"x\":14,\"y\":8}]}}\n"
    "\n"
    "內嵌 12 頁由 firmware/components/ui/lvgl/pages/*.json 打包（build 時）；呢個夾只放覆蓋／實驗頁。\n";

static const char k_readme_ui_fonts[] =
    "# fonts/ — FAT 字型（熱載入）\n"
    "\n"
    "放 <name>.bin 會被當成 binfont 讀入：\n"
    "  zh_hant_16.bin  中文 16 px（主字型）\n"
    "  zh_hant_12.bin  中文 12 px（小字）\n"
    "  icons_16.bin    圖示 16 px\n"
    "冇檔就用內嵌字型。\n";

// TFT 驅動來源目錄：boot 由 tft_cache 掃描 → `/data/cache/tft.ncst`（loader 只讀 cache）。
// 出廠預置由 project data/tft seed（每次開機缺檔補回）。
static const char k_readme_tft[] =
    "# tft/ — TFT 面板驅動（FAT）\n"
    "\n"
    "一個檔一個型號：<ID>.json。檔名＝driver.json 的 TFT.profile（JSON 內唔使 id）。\n"
    "boot 時 tft_cache 會將所選 <ID>.json 打包成 /data/cache/tft.ncst；loader 只讀 cache。\n"
    "有有效 cache 之後，刪 <ID>.json 都照 boot；改 <ID>.json 內容會自動 rebuild。\n"
    "來源同 cache 都冇＝panel 唔存在（冇內嵌 driver／冇 fallback）。\n"
    "上傳／切換：tools/panel_use.py --port <PORT> --profile <ID>；或 USB MSC／WebMaster。\n"
    "微調：複製一份改名（例 ST7789_slow.json）、改內容、TFT.profile 改嗰個名。\n";

// 框架檔（缺檔才寫、唔覆蓋）。加減 skeleton 只需要改這張表。
static const struct {
    const char *path;
    const char *text;
} k_frame_files[] = {
    { MSC_MOUNT_POINT "/pixel/registry.json",       k_min_pixel_registry },
    { MSC_MOUNT_POINT "/pixel/effects/effects.json", k_min_effects_json },
    { MSC_MOUNT_POINT "/pixel/effects/README.md",   k_readme_effects },
    { MSC_MOUNT_POINT "/pixel/map/README.md",       k_readme_map },
    { MSC_MOUNT_POINT "/pixel/modes/README.md",     k_readme_modes },
    { MSC_MOUNT_POINT "/ui/pages/README.md",        k_readme_ui_pages },
    { MSC_MOUNT_POINT "/ui/fonts/README.md",        k_readme_ui_fonts },
    { MSC_MOUNT_POINT "/tft/README.md",             k_readme_tft },
};


// ── MSC 事件 ──
static const esp_partition_t *find_data_partition(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                    ESP_PARTITION_SUBTYPE_DATA_FAT, "data");
}

// ── 出廠預置：缺檔才寫，不覆蓋使用者改過的內容 ──
static void seed_bytes(const char *path, const uint8_t *buf, size_t len)
{
    struct stat st;
    if (stat(path, &st) == 0) {
        ESP_LOGI(TAG, "預置已存在（%s, %d B），不動它", path, (int)st.st_size);
        return;
    }

    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        ESP_LOGE(TAG, "寫入預置失敗：開不了 %s", path);
        return;
    }
    const size_t written = fwrite(buf, 1, len, f);
    fclose(f);
    ESP_LOGI(TAG, "已寫入預置 %s（%u B）", path, (unsigned)written);
}

static void seed_file(const char *path, const uint8_t *start, const uint8_t *end)
{
    seed_bytes(path, start, (size_t)(end - start));
}

// 內建最小預設：沒有板級 seed 時，仍然令 /data/config 每個檔都存在，
// 使用者插上 USB 就看得到該改哪一個。內容 = 「全部用程式預設」。
//
// 有 project preset 的層就唔需要呢個骨架（main/CMakeLists 會 define
// NETCORE_HAS_PRESET_*），所以逐個用 #if 包住：否則 -Werror=unused-const-variable
// 會在「四個 preset 齊全」的 build（例如 P4-ETH 的 default project）直接失敗。
// seed_text 一樣要包：全 preset 齊的 build 唔會用到它。
#if !NETCORE_HAS_PRESET_SYSTEM || !NETCORE_HAS_PRESET_NETWORK || \
    !NETCORE_HAS_PRESET_TASKS || !NETCORE_HAS_PRESET_RESOURCES
static void seed_text(const char *path, const char *text)
{
    seed_bytes(path, (const uint8_t *)text, strlen(text));
}
#endif

#if !NETCORE_HAS_PRESET_SYSTEM
static const char k_min_system[] =
    "{\n  \"version\": 1,\"cID\": \"\",\"frame_interval_ms\": 20,\"num_pixels\": 0\n}\n";
#endif
#if !NETCORE_HAS_PRESET_NETWORK
static const char k_min_network[] =
    "{\n  \"version\": 1,\"hostname\": \"\",\"priority\": [\"lan\"]\n}\n";
#endif
#if !NETCORE_HAS_PRESET_TASKS
static const char k_min_tasks[] =
    "{\n  \"version\": 1,\"tasks\": []\n}\n";
#endif
#if !NETCORE_HAS_PRESET_RESOURCES
static const char k_min_resources[] =
    "{\n  \"version\": 1,\"resources\": []\n}\n";
#endif

// 目錄結構也是「出廠內容」的一部分：config/ 與 pixel/effects/ 先建好，
// 使用者插上隨身碟就看得到該把東西放哪裡。
static void seed_dirs(void)
{
    static const char *const dirs[] = {
        PRESET_DIR,
        MSC_MOUNT_POINT "/pixel",
        MSC_MOUNT_POINT "/pixel/effects",
        // pair 任務的四層資料：map／modes 的目錄要先存在（FILE_BEGIN 不會 mkdir 父目錄）
        MSC_MOUNT_POINT "/pixel/map",
        MSC_MOUNT_POINT "/pixel/modes",
        // UI 框架（2026-12-10 用家要求）：開機就有目錄，唔使先靠上傳撞出嚟。
        // pages＝FAT 頁面覆蓋（<id>.json）；fonts＝FAT 字型（*.bin）。
        MSC_MOUNT_POINT "/ui",
        MSC_MOUNT_POINT "/ui/pages",
        MSC_MOUNT_POINT "/ui/fonts",
        // 外部任務（.nct）放這裡；ncm 開機掃描 /data/pixel/effects + /data/tasks。
        MSC_MOUNT_POINT "/tasks",
        // TFT 驅動來源（2026-12-17 FAT 來源＋cache）：<ID>.json → boot 打包 /data/cache/tft.ncst；
        // 出廠預置由 project data/tft seed。
        MSC_MOUNT_POINT "/tft",
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        if (mkdir(dirs[i], 0777) != 0 && errno != EEXIST) {
            ESP_LOGW(TAG, "建目錄失敗 %s（errno %d）", dirs[i], errno);
        }
    }
}

static void seed_presets(void)
{
    seed_dirs();
    seed_file(PRESET_HARDWARE_PATH, preset_hardware_start, preset_hardware_end);
#if NETCORE_HAS_PRESET_SYSTEM
    seed_file(PRESET_SYSTEM_PATH, preset_system_start, preset_system_end);
#else
    seed_text(PRESET_SYSTEM_PATH, k_min_system);
#endif
#if NETCORE_HAS_PRESET_NETWORK
    seed_file(PRESET_NETWORK_PATH, preset_network_start, preset_network_end);
#else
    seed_text(PRESET_NETWORK_PATH, k_min_network);
#endif
#if NETCORE_HAS_PRESET_TASKS
    seed_file(PRESET_TASKS_PATH, preset_tasks_start, preset_tasks_end);
#else
    seed_text(PRESET_TASKS_PATH, k_min_tasks);
#endif
#if NETCORE_HAS_PRESET_DRIVER
    // 應用硬件（device）層：FAT 上的 driver.json 係最高權威（改完 reboot 生效）；
    // 缺檔／壞檔時 render 自動回 build-time generated 的 nc_port_led()。
    seed_file(PRESET_DRIVER_PATH, preset_driver_start, preset_driver_end);
#endif
#if NETCORE_HAS_PRESET_RESOURCES
    seed_file(PRESET_RESOURCES_PATH, preset_resources_start, preset_resources_end);
#else
    seed_text(PRESET_RESOURCES_PATH, k_min_resources);
#endif

    // TFT 出廠預置（project data/tft/*.json → FAT /data/tft/<name>.json）：
    // 只係「燒錄時預先放去 FAT」；boot 由 tft_cache 打包 /data/cache/tft.ncst，loader 只讀 cache。
    {
        size_t n_tft = 0;
        const nc_tft_seed_t *seeds = nc_tft_seeds_all(&n_tft);
        for (size_t i = 0; i < n_tft; i++) {
            char path[64];
            const int pn = snprintf(path, sizeof path, MSC_MOUNT_POINT "/tft/%s.json",
                                    seeds[i].name);
            if (pn <= 0 || (size_t)pn >= sizeof path) {
                ESP_LOGW(TAG, "TFT seed 名太長：%s", seeds[i].name);
                continue;
            }
            seed_bytes(path, (const uint8_t *)seeds[i].json, seeds[i].len);
        }
    }

    // UI／pixel 的框架：只建立骨架、唔覆蓋（seed_bytes 見檔就唔動）。
    // 具體內容由用戶／WebMaster 上傳；換韌體清 /data 之後仍然有「擺位＋格式」可依。
    for (size_t i = 0; i < sizeof(k_frame_files) / sizeof(k_frame_files[0]); i++) {
        seed_bytes(k_frame_files[i].path, (const uint8_t *)k_frame_files[i].text,
                   strlen(k_frame_files[i].text));
    }
    // ui.json 用內嵌檔（唔係執行期字串）：同 project／display 開關無關。
    seed_file(UI_CFG_SEED_PATH, preset_ui_start, preset_ui_end);
}
// ── 卷標：預設叫 NETCORE，不是 NO NAME ──
// 這個卷標是不是「我們自己產生的」（可以隨 cID 更新）。
// 使用者自己取的名字（例如 "MYBOARD"）一律不動。
static bool label_is_ours(const char *label, const char *prefix)
{
    if (label == NULL || label[0] == '\0') {
        return true;
    }
    if (strcmp(label, "NO NAME") == 0 || strcmp(label, "NETCORE") == 0) {
        return true;
    }
    if (strcmp(label, prefix) == 0) {
        return true;          // 只有前綴：cid 未定時寫下的，可以更新
    }
    const size_t plen = strlen(prefix);
    if (strncmp(label, prefix, plen) != 0) {
        return false;
    }
    const char *p = label + plen;
    for (int i = 0; i < 4; i++) {
        if (!isxdigit((unsigned char)p[i])) {
            return false;
        }
    }
    return p[4] == '\0';
}

// ── 設定正規化：已移除（2026-11-06）──
// 以前開機把 network.json 的 bt.pin 正規化之後**寫回用戶的檔**。
// 按「firmware 只寫用戶無法掌握的資訊」的規則，這不合法：
// 用戶打的 PIN 是他自己的輸入，格式不合法應該在**讀取端**當場處理（RAM），
// 不應該改他的檔。而且現時沒有任何程式會讀 bt.pin（BLE 未實作），
// 所以這段「寫回」只是純粹的副作用。等 BT 真的接上，正規化寫在讀取處。

// 卷標規則：prefix + CID 後 4 碼。
//   flash data → "NC-D5F4"
//   SD 卡      → "NCSD-D5F4"（11 字元上限之內）
// 只覆寫「我們自己產生的」名字（空白 / NO NAME / NETCORE / 同 prefix），
// 使用者自己命名過就不動 —— 呢個係之前定落嘅規則。
static void ensure_volume_label_drive(const char *drive, const char *prefix)
{
#if FF_USE_LABEL
    char label[24] = {0};
    DWORD sn = 0;
    if (f_getlabel(drive, label, &sn) != FR_OK) {
        ESP_LOGW(TAG, "讀不到卷標（%s）", drive);
        return;
    }
    char want[12] = {0};
    if (s_cid != NC4_ADDR_BROADCAST) {
        snprintf(want, sizeof(want), "%s%04X", prefix, (unsigned)s_cid);  // ≤11 字元
    } else {
        snprintf(want, sizeof(want), "%s", prefix);
    }

    if (strcmp(label, want) == 0) {
        return;
    }
    if (!label_is_ours(label, prefix)) {
        ESP_LOGI(TAG, "卷標 \"%s\" 由使用者命名，不動（%s）", label, drive);
        return;
    }

    char cmd[20];
    snprintf(cmd, sizeof(cmd), "%s%s", drive, want);
    if (f_setlabel(cmd) == FR_OK) {
        ESP_LOGI(TAG, "卷標（%s）: \"%s\" → \"%s\"", drive, label, want);
    } else {
        ESP_LOGW(TAG, "設定卷標失敗（%s，原 \"%s\" → \"%s\"）", drive, label, want);
    }
#else
    (void)drive;
    (void)prefix;
    ESP_LOGW(TAG, "CONFIG_FATFS_USE_LABEL 未開，卷標會停在 NO NAME");
#endif
}

static void ensure_volume_label(void)
{
    ensure_volume_label_drive("0:", VOLUME_PREFIX);
}

// ── data 分區的生命週期（2026-11-06 改）──
// 以前這裡有四個旗標（fs_init / fs_format / fw_fp / s_fs_first）＋「換版刪 config 檔」。
// 它們其實都在答同一條問題：「這塊分區而家喺生命週期的哪一步？」
// 現在全部由 state manager 的一條 NVS 記錄（nc_boot）回答：
//   PROVISIONED     初始化過、底座已寫 → 之後唔准自動格式化
//   FORMAT_PENDING  明確重建（用戶指令 fs_format=1、換韌體、或第一次開機）
//
// 換韌體**會**重建：fw_hash 變 → nc_boot 落 FORMAT_PENDING → 下次開機抹 data。
// 2026-12-10 用家定案，換版等於 factory reset；否則舊 F.live 永遠贏過新 project
// 預設，出現「新固件好似冇生效」。連帶清掉 /data/pixel 資產同 WiFi 憑證係預期代價。
static int s_fmt_err = -99;          // -99 = 未嘗試，0 = 正常／已重建，>0 = esp_err_t

static esp_err_t storage_init(void)
{
    const esp_partition_t *part = find_data_partition();
    if (part == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGI(TAG, "data 分區: offset 0x%08" PRIx32 ", size %" PRIu32 " KB",
             part->address, (uint32_t)(part->size / 1024));

    // 一個記錄管住生命週期（provisioned / fmt_pending / degraded / fw_hash）。
    // 換韌體會在這裡被偵測到：唔再係「刪 config 檔」，而係回到起點重建。
    nc_boot_init();
    const bool first = !nc_boot_provisioned();
    const bool force = nc_boot_format_pending();
    ESP_LOGI(TAG, "data 初始化：%s（provisioned=%d fmt_pending=%d fw_new=%d）",
             first ? "第一次／重建，允許格式化" : "已初始化過，唔會自動格式化",
             nc_boot_provisioned() ? 1 : 0, force ? 1 : 0,
             nc_boot_fw_changed() ? 1 : 0);

    // WL / FatFS / MSC 的整個生命週期都由 store 管 —— 它有辦法在 claim 時
    // 把 LUN 拆掉，否則主機在 APP 模式仍然寫得進同一塊 flash。
    esp_err_t serr;
    if (force) {
        // 明確重建：換韌體，或用戶下了 STATUS_SET fs_format=1。
        // 只喺開機（tasks 未起）消費，唔會喺解碼路徑抹 7 MB。
        ESP_LOGW(TAG, "%s → 抹 data 分區並重建 FAT",
                 nc_boot_fw_changed() ? "換韌體" : "System.fs_format=1");
        serr = nc_store_format(part);
        s_fmt_err = (serr == ESP_OK) ? 0 : (int)serr;
    } else {
        serr = nc_store_init(part, first);

        if (serr != ESP_OK && first) {
            // **只有「第一次／重建」才允許抹分區**。之後掛唔上就保持原狀，
            // 由 host 端格式化／修復；唔會因為一次 mount 失敗清掉使用者資料。
            ESP_LOGW(TAG, "/data 第一次初始化掛唔上（%s）→ 抹分區重建 FAT",
                     esp_err_to_name(serr));
            serr = nc_store_format(part);
            s_fmt_err = (serr == ESP_OK) ? 0 : (int)serr;
        }
    }
    // 冇走 nc_store_format() 就保持 -99（= 這次開機冇重建）。
    // 這個數字是「這次開機到底有冇抹」的唯一證據，唔好用成功／失敗去蓋掉它。

    if (serr != ESP_OK) {
        ESP_LOGE(TAG, "/data 初始化失敗：%s（用 STATUS_SET System.fs_format=1 "
                      "＋ REBOOT 可要求下次開機重建）", esp_err_to_name(serr));
        // 唔 commit：FORMAT_PENDING 留返，下次開機再試。
        return serr;
    }

    // 底座（seed）：缺檔才寫；已有的檔一律不動（seed_file 自己檢查）。
    // 換韌體走的是「格式化 → 這裡自然寫回」同一條路，唔需要另寫刪檔邏輯。
    seed_presets();

    if (nc_store_app_ready()) {
        if (first || force) {
            nc_boot_mark_provisioned();   // PROVISIONED=1、FORMAT_PENDING=0
        }
        (void)nc_boot_commit();           // 新的 fw_hash 亦喺呢度落盤
    }
    return ESP_OK;
}

// ── link 的核歸屬與 rx 參數（定義在下方「link 啟用狀態」一節）──
// 唯一真相是 system.json：
//   核   = routes[].out[] 裡面第一個 decodeN
//   參數 = links[].cfg.rx.{region,chunk,budget,slots,slot_size}
// 代碼裡面唔准再有硬編碼 fallback —— 打錯名就會靜靜跑喺錯嘅核，最難查。
// 注意：呢個 typedef 唔可以擺喺 #if !P4 裡面，因為 P4 都要用。
typedef struct {
    size_t   region;   // parser 緩衝大小（會拿去 plan 宣告）
    size_t   chunk;    // 一次 read 最多拿幾多 bytes
    uint32_t budget;   // 一條線一輪最多讀幾次
    size_t   slots;    // PUSH 模式插槽數
    size_t   slot;     // PUSH 模式每格大小
} link_rx_t;

static bool link_core(const char *line, int *out);
static int link_rx(const char *name, link_rx_t *rx);   // 回傳 config 實際套用了幾多個欄位

// ── USB：開機模式（決定寫在 capability 階段，結果放在 boot ctx）──────────
//
// 三個問題、一個答案：
//   ① 這顆 MCU 有沒有 USB OTG 控制器        → 編譯期能力（NC_HAS_USB）
//   ② 冇 OTG 的話，有沒有 USB-Serial-JTAG   → 編譯期能力（SOC_USB_SERIAL_JTAG_SUPPORTED）
//   ③ 用戶要不要 log／要不要把碟交出去      → 執行期 config（system.json 的 usb.*）
//
// 結果寫進 nc_boot_ctx()（usb_mode／usb_link／usb_log／usb_msc），
// 之後 declare／ph_usb／ph_channels／router_defaults 全部讀 ctx —— 唔再各自 #if 猜。
// 編譯期的 #if 從此只負責「這段程式碼存不存在」，唔負責「要不要用」。
// 先宣告：真正的定義在 USB 傳輸那一段（宣告階段之後），但 capability 階段要用。
static bool usb_nc4_available(nc_link_kind_t kind);
static const nc_link_cfg_t *usb_nc4_link(void);

static void usb_resolve(void)
{
    nc_boot_ctx_t *b = nc_boot_ctx();
    const nc_system_cfg_t *scfg = nc_cfg_system();
    const bool want_log = (scfg == NULL) || (scfg->usb_cdc_log != 0);

    // ① 用戶在 links[] 揀了哪條 USB？（kind=cdc／usb_jtag；enable 才算）
    //    預設本身一定有一條（晶片表決定 name／kind），所以「揀唔到」只有一個意思：
    //    用戶明確寫了一份沒有 USB link 的 links[] —— 那就是「唔要」。
    const nc_link_cfg_t *usb = usb_nc4_link();
    // want_msc：只睇這條 USB link 的 msc（預設 0 = 唔交碟）。
    // global system.json 的 usb.msc 已經停用 —— 舊寫法冇作用，所以明講一次，
    // 免得「我明明寫咗 msc=1」查半日。
#if CONFIG_NETCORE_USB_MSC_FORCE_OFF
    const bool want_msc = false;      // recovery：唔交碟，FAT 留返畀裝置
#else
    const bool want_msc = (usb != NULL) && (usb->msc != 0);
#endif
    if (usb != NULL && !want_msc && scfg != NULL && scfg->usb_msc != 0) {
        ESP_LOGW(TAG, "system.json 的 usb.msc=%u 已停用 → 要交碟請寫 links[].msc:1",
                 (unsigned)scfg->usb_msc);
    }
    // config 的 kind 應由 hardware 的 USB.list 決定；唔一致就講清楚（以 config 為準）。
    // 呢個讀取同時係 s_usb_kind_lookup 的真用途 —— 唔可以刪，否則 nc_port.o 冇人拉。
    if (usb != NULL && usb->usb_port != NC_CFG_USB_PORT_NONE) {
        const uint8_t hw_kind = s_usb_kind_lookup(usb->usb_port);
        if (hw_kind < (uint8_t)NC_LINK_KIND_MAX && hw_kind != (uint8_t)usb->kind) {
            ESP_LOGW(TAG, "USB：link %s kind=%s ≠ hardware USB.list[%u]=%s（跟 config）",
                     usb->name, nc_cfg_kind_name(usb->kind), (unsigned)usb->usb_port,
                     nc_cfg_kind_name((nc_link_kind_t)hw_kind));
        }
    }
    if (usb == NULL) {
        b->usb_mode = NC_USB_NONE;
        b->usb_link = NULL;
        b->usb_log = false;
        b->usb_msc = false;
        ESP_LOGW(TAG, "USB：config 冇 enable 的 USB link → 唔建立（0 B）");
        return;
    }

    // ② 這個 build 有沒有實作該 transport？冇就**唔建立**，唔會偷偷換 driver。
    //    （C3 寫 kind=cdc、S2 寫 kind=usb_jtag 都會在這裡停；audit 會另外指路。）
    if (!usb_nc4_available(usb->kind)) {
        b->usb_mode = NC_USB_NONE;
        b->usb_link = NULL;
        b->usb_log = false;
        b->usb_msc = false;
        ESP_LOGE(TAG, "USB：link %s 的 kind=%s 在這個 build 冇實作 → 唔建立",
                 usb->name, nc_cfg_kind_name(usb->kind));
        return;
    }

    b->usb_mode = (usb->kind == NC_LINK_USBJTAG) ? NC_USB_JTAG : NC_USB_OTG;
    b->usb_link = usb->name;
    // log 管道：OTG 受 usb.cdc_log 管；JTAG 那條永遠開（它同時是唯一看得到開機的出口）。
    b->usb_log = (b->usb_mode == NC_USB_JTAG) ? true : want_log;
    // 碟（MSC）只有 OTG 有；JTAG 那條是純序列埠。
    b->usb_msc = (b->usb_mode == NC_USB_OTG) && want_msc;

    const bool msc_ignored = want_msc && b->usb_mode != NC_USB_OTG;
    const bool log_forced = (b->usb_mode == NC_USB_JTAG) && !want_log;
    ESP_LOGW(TAG, "USB：mode=%s｜link=%s（kind=%s）｜log=%d｜msc=%d（config: cdc_log=%d msc=%d）%s%s",
             nc_usb_mode_name(b->usb_mode), b->usb_link, nc_cfg_kind_name(usb->kind),
             b->usb_log ? 1 : 0, b->usb_msc ? 1 : 0,
             want_log ? 1 : 0, want_msc ? 1 : 0,
             msc_ignored ? "｜msc 忽略：USJ 冇 MSC" : "",
             log_forced ? "｜JTAG log 永遠開" : "");
}

// ── USB（TinyUSB）由能力巨集 NC_HAS_USB 決定，唔再綁死晶片 ──
// 2026-11-11 更正：P4 的 OTG 走 HS PHY（pin 50/49），會枚舉成 303A:4003，
// 所以 P4 一樣會編這一組。唯一的差別是 usb_install() 裡要明確揀埠。
// 下游的代價：它們在初始器裡被取址（cdc_bus.read/.send），linker 就一路把
// tinyusb 拉進來：_cdcd_itf 12,532 + _mscd_epbuf 8,192 + _cdcd_epbuf 1,024
// ≈ 21.7 KB —— NC_HAS_USB=0 的建置連「定義」都唔編，唔單止唔呼叫。
#if NC_HAS_USB
// USB 服務組：device stack + CDC + console（+ MSC）全部喺同一個核安裝。
// 核心由 router 決定（system.json 的 CDC 行），唔寫死。
// TinyUSB task stack（位元組）。2026-11-06 實測峰值 976 B → 曾收到 1,280；
// 2026-12-25 esp_player 播放 log burst 經 CDC 輸出時，TinyUSB task stack overflow
// （"stack overflow in task TinyUSB"）→ 升返 IDF 預設 4,096 後正常。
#ifndef TINYUSB_TASK_STACK
#define TINYUSB_TASK_STACK 4096
#endif

static esp_err_t usb_install(void *arg)
{
    const int core = (int)(intptr_t)arg;
#if NC_HAS_USB
    // MSC 都屬於 USB 服務組：同一個核、TinyUSB 之前。
    // 條件用能力巨集，唔可以用 CONFIG_IDF_TARGET_ESP32S3 —— 寫死 S3 的話，
    // P4 一樣會行 USB 服務組（NC_HAS_USB=1），但永遠冇人裝 MSC driver，
    // 之後 nc_store 的 switch_to() 見 s_driver_installed=0 就回
    // ESP_ERR_NOT_SUPPORTED（2026-11-11 實測：CDC 有、MSC 冇、storage 交唔到）。
    // ⚠️ MSC driver 仍然無條件安裝（2026-11-13 實測）：TinyUSB 的 descriptor 係
    // 編譯期決定（CONFIG_TINYUSB_MSC_ENABLED），跳過 driver 會令 MSC interface
    // 有 descriptor 但冇 backing → 枚舉失敗／reboot loop（CDC 模式下實測）。
    // 「msc=0 就唔裝」要連 descriptor 一起關，屬於 Phase 2 的工作。
    ESP_RETURN_ON_ERROR(nc_store_usb_driver(), TAG, "MSC driver 安裝失敗");
#endif
    tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG();
    // P4 的預設埠係 HIGH_SPEED_0（pin 49/50）；呢塊板嘅 USB-C 接喺 FS（GPIO26/27），
    // 唔明確揀 FULL_SPEED_0 就會 init 成功但主機見唔到裝置（2026-11-11 實測）。
    // 走哪條 PHY 是板子事實（P4 三條 PHY 都可選），由 profile 開這個符號。
    // S3／S2 只有 FS，符號不會開，這一段直接不存在。
#if CONFIG_NETCORE_USB_OTG_HS
    tusb_cfg.port = TINYUSB_PORT_HIGH_SPEED_0;   // 「USB OTG 2.0」孔 = HS PHY (pin 50/49)
#endif
    tusb_cfg.task.xCoreID = core;
    // 量出來才決定，不是抄預設：2026-11-06 壓力測試（開機列舉、6.3 MB MSC 寫、
    // 1,000 個 CDC 請求／回覆、3 次重新列舉）峰值只用 976 B，4096 是 4 倍。
    // 收到 2,048 仍留 2 倍餘裕；之後若加介面／改 descriptor，要重跑同一組壓力測試。
    tusb_cfg.task.size = TINYUSB_TASK_STACK;
    ESP_RETURN_ON_ERROR(tinyusb_driver_install(&tusb_cfg), TAG, "TinyUSB driver 安裝失敗");

    const tinyusb_config_cdcacm_t acm_cfg = { .cdc_port = TINYUSB_CDC_ACM_0 };
    ESP_RETURN_ON_ERROR(tinyusb_cdcacm_init(&acm_cfg), TAG, "CDC-ACM 初始化失敗");
#if CONFIG_TINYUSB_CDC_COUNT >= 2
    // 第二條 CDC：一條獨立 bulk IN/OUT endpoint。
    // 用途只有一個 —— 量「每條 endpoint 4 MB/s」這個上限是不是真的（0xF00D mode 3 兩條交替）。
    // 預設 CONFIG_TINYUSB_CDC_COUNT=1，所以出貨映像冇這個介面。
    const tinyusb_config_cdcacm_t acm_cfg1 = { .cdc_port = TINYUSB_CDC_ACM_1 };
    ESP_RETURN_ON_ERROR(tinyusb_cdcacm_init(&acm_cfg1), TAG, "CDC-ACM#1 初始化失敗");
#endif

    // **故意不呼叫 tinyusb_console_init()**：
    // console 留在 USB-Serial-JTAG（開機即存在、唔靠 TinyUSB），
    // 咁就算 TinyUSB / FAT / 任何後續初始化卡死，仍然有 log 可以睇。
    // 以前把 console 搬去 CDC，結果 usb_init() 之後任何 hang 都完全冇輸出 ——
    // 2026-11-05 就係咁樣變成「裝置身完全冇反應」。
    return ESP_OK;
}

static esp_err_t usb_init(void)
{
    const nc_boot_ctx_t *b = nc_boot_ctx();     // USB 的組（B05 已定）
    // USB 服務組（TinyUSB + CDC + console）跟 USB 那條線所屬的組。
    // 未路由時 USB 仍然要初始化（console 要活），退回 core0 並明確記錄。
    int cdc_core = 0;
    if (b->usb_core != NC4_ROUTE_NONE) {
        cdc_core = nc_core_clamp(b->usb_core);
    } else {
        ESP_LOGW(TAG, "CDC 未路由 → USB 服務組放 core0");
    }
    ESP_LOGI(TAG, "USB 服務組（TinyUSB + CDC + console）→ core %d", cdc_core);
    // 喺 CDC 所屬核執行：USB ISR、TinyUSB task、RX callback 之後全部同核
    return nc_core_run_on(cdc_core, usb_install, (void *)(intptr_t)cdc_core);
}
#endif   // !CONFIG_IDF_TARGET_ESP32P4 —— 上半：TinyUSB／CDC（真正只有 S3 有）

// ── SD 卡（hardware.json 的 SDIO 段；enable=0 時一個 byte 都唔配）──
//
// 為什麼不在上面的 S3 區塊：SDMMC 兩顆晶片都有，P4 這塊板只是「冇卡座」
// （SDIO.enable=0 → sd_boot 直接返回）。用晶片擋會令 P4 永遠接不到 SD；
// 用 config 擋，將來換一塊有卡座的 P4 只要填腳位。
//
// S3 的 slot0 係 IOMUX 固定腳（CLK36/CMD35/D37/D138/D233/D334）；
// 只要 config 指定了 sck/cmd，就代表走 GPIO matrix → slot1。
// SD（sd_boot 與 STATUS 共用；-100 = 未嘗試、-1 = 未啟用）
#if CONFIG_SOC_SDMMC_HOST_SUPPORTED
static sdmmc_card_t *s_sd_card;
#endif
static int s_sd_err = -100;
static uint64_t s_sd_mb;      // 卡片容量（CSD）
static uint64_t s_sd_vfs_mb;  // VFS 看到的 FAT 容量（正常 ≈ 卡片容量）
static int s_sd_probe_errno = -1;  // fopen(/sd/.nc_probe) 的 errno（0 = 通）
static int s_sd_statvfs_errno = 0;
static char s_sd_drive[8] = "-";   // 實際拿到的 FATFS 磁碟號（"N:"）
static FATFS *s_sd_fs;             // /sd 的 FATFS 物件
static BYTE s_sd_pdrv;             // /sd 用的 diskio 槽
static bool s_sd_vfs_mounted;      // /sd 的 VFS 現在掛住？
static int s_sd_fr = -1;           // f_mount 的 FRESULT

// 0xF012–0xF019 的 SD bench（連 64 KB 緩衝）已搬去
// modules/lab/components/test_action（2026-11-30 audit §7）；
// main 只留 production：卡、VFS、STATUS。bench 經 nc_drv_sd_* 取卡／讀寫。

// ── /sd 的 VFS：掛上／卸下 ──
// 交去 USB 之前一定要卸（兩邊同時寫同一份 FAT 會爛）；收回之後再掛。
// 磁碟號每次都重新拿，唔可以假設同一個。
// SD 的唯一真相來源：hardware.json 的 SDIO[0]。
// system.json 已經冇 SDcard 選項 —— SD 是匯流排上的裝置，跟 ETH 一樣只宣告一次；
// 「enable + 腳位 + 頻率 + 寬度」重複兩份只會出現「兩邊打架」的情況。
static const nc_sdio_cfg_t *sd_hw(void)
{
    const nc_hardware_cfg_t *hw = nc_cfg_hardware();
    if (hw == NULL || hw->n_sdio <= 0) {
        return NULL;      // 冇 SDIO，或者 enable=0（n_sdio 會是 0）
    }
    return &hw->sdio[0];
}

#if CONFIG_SOC_SDMMC_HOST_SUPPORTED
static esp_err_t sd_vfs_mount(void *arg)
{
    (void)arg;
    if (s_sd_card == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_sd_vfs_mounted) {
        return ESP_OK;
    }
    BYTE pdrv = 0;
    esp_err_t err = ff_diskio_get_drive(&pdrv);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SD：冇空 diskio 槽（FF_VOLUMES=%d）", (int)FF_VOLUMES);
        return err;
    }
    ff_diskio_register_sdmmc(pdrv, s_sd_card);
    s_sd_pdrv = pdrv;
    snprintf(s_sd_drive, sizeof(s_sd_drive), "%d:", (int)pdrv);

    const esp_vfs_fat_conf_t conf = {
        .base_path = SD_MOUNT_POINT,
        .fat_drive = s_sd_drive,
        .max_files = 8,
    };
    err = esp_vfs_fat_register(&conf, &s_sd_fs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SD：VFS 註冊失敗（%s，%s）", SD_MOUNT_POINT, esp_err_to_name(err));
        ff_diskio_unregister(pdrv);
        return err;
    }
    const FRESULT fr = f_mount(s_sd_fs, s_sd_drive, 1);
    s_sd_fr = (int)fr;
    if (fr != FR_OK) {
        ESP_LOGE(TAG, "SD：f_mount(%s) 失敗（FRESULT %d）", s_sd_drive, (int)fr);
        esp_vfs_fat_unregister_path(SD_MOUNT_POINT);
        ff_diskio_unregister(pdrv);
        s_sd_fs = NULL;
        return ESP_FAIL;
    }
    s_sd_vfs_mounted = true;
    ensure_volume_label_drive(s_sd_drive, "NCSD-");   // 主機看到的名字（FAT 卷標）
    nc_drv_sd_set_drive(s_sd_drive);   // 交實際磁碟號俾 driver（bench／診斷用）

    // 掛得上唔代表掛對卡：真的開一次檔，並記下 errno。
    s_sd_probe_errno = 0;
    errno = 0;
    FILE *pf = fopen(SD_MOUNT_POINT "/.nc_probe", "wb");
    if (pf == NULL) {
        s_sd_probe_errno = errno;
    } else {
        fputc('x', pf);
        fclose(pf);
        (void)remove(SD_MOUNT_POINT "/.nc_probe");
    }
    ESP_LOGW(TAG, "SD 已掛載 %s ← %s（probe errno=%d）", SD_MOUNT_POINT, s_sd_drive, s_sd_probe_errno);
    return ESP_OK;
}

static esp_err_t sd_vfs_unmount(void *arg)
{
    (void)arg;
    if (!s_sd_vfs_mounted) {
        return ESP_OK;
    }
    f_mount(NULL, s_sd_drive, 0);
    esp_vfs_fat_unregister_path(SD_MOUNT_POINT);
    ff_diskio_unregister(s_sd_pdrv);
    s_sd_fs = NULL;
    s_sd_vfs_mounted = false;
    nc_drv_sd_set_drive(NULL);   // 磁碟號只喺掛住時有效
    ESP_LOGW(TAG, "SD VFS 已卸載（%s）", SD_MOUNT_POINT);
    return ESP_OK;
}

static esp_err_t sd_boot(void)
{
    const nc_sdio_cfg_t *e = sd_hw();
    if (e == NULL) {
        s_sd_err = -1;                   // hardware.json 沒有啟用 SDIO：不是錯誤
        return ESP_ERR_NOT_SUPPORTED;
    }
    const int bi = 0;

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    if (e->freq_hz >= 400000) {
        host.max_freq_khz = (int)(e->freq_hz / 1000);
    }
    // S3 的 slot0 係 IOMUX 固定腳；指定了 GPIO 就一定要走 slot1（GPIO matrix）。
    host.slot = (e->clk >= 0 || e->cmd >= 0) ? SDMMC_HOST_SLOT_1 : SDMMC_HOST_SLOT_0;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = (e->width == 1) ? 1 : 4;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    if (e->clk >= 0 || e->cmd >= 0) {
        slot.clk = (gpio_num_t)e->clk;
        slot.cmd = (gpio_num_t)e->cmd;
        slot.d0 = (gpio_num_t)e->d[0];
        if (slot.width == 4) {
            slot.d1 = (gpio_num_t)e->d[1];
            slot.d2 = (gpio_num_t)e->d[2];
            slot.d3 = (gpio_num_t)e->d[3];
        }
    }

    // ── 自己指定磁碟號 ──
    // 唔用 esp_vfs_fat_sdmmc_mount 的「第一個空槽」：磁碟號係全域資源，
    // 靠猜就會同別的掛載撞，而 ff_diskio_register() 對已佔用的槽係靜靜覆寫。
    // 自己拿到號碼、自己註冊、自己 mount —— 每一步都驗得、講得出。
    esp_err_t err = (*host.init)();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SD：host init 失敗（%s）", esp_err_to_name(err));
    }
    if (err == ESP_OK) {
        err = sdmmc_host_init_slot(host.slot, &slot);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "SD：slot init 失敗（%s）", esp_err_to_name(err));
        }
    }
    s_sd_card = calloc(1, sizeof(sdmmc_card_t));
    if (err == ESP_OK) {
        err = (s_sd_card != NULL) ? sdmmc_card_init(&host, s_sd_card) : ESP_ERR_NO_MEM;
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "SD：card init 失敗（%s）", esp_err_to_name(err));
        }
    }
    if (err != ESP_OK) {
        s_sd_err = (int)err;
        ESP_LOGE(TAG, "SD 初始化失敗（sdio[%d] %d-bit %d kHz）：%s", bi, (int)slot.width,
                 host.max_freq_khz, esp_err_to_name(err));
        if (s_sd_card != NULL) {
            free(s_sd_card);
            s_sd_card = NULL;
        }
        return err;
    }

    // 把實際用的腳位印出來：data[] 的次序是 D0,D1,D2,D3（1-bit 只用 D0）。
    // 這一行是「config 與硬體對不對得上」最便宜的證據。
    if (slot.width == 4) {
        ESP_LOGW(TAG, "SD 腳位：CLK=%d CMD=%d D0=%d D1=%d D2=%d D3=%d",
                 (int)slot.clk, (int)slot.cmd, (int)slot.d0, (int)slot.d1, (int)slot.d2, (int)slot.d3);
    } else {
        ESP_LOGW(TAG, "SD 腳位：CLK=%d CMD=%d D0=%d（1-bit，只用 data[0]）",
                 (int)slot.clk, (int)slot.cmd, (int)slot.d0);
    }

    s_sd_err = 0;
    s_sd_mb = ((uint64_t)s_sd_card->csd.capacity * s_sd_card->csd.sector_size) / (1024ull * 1024ull);
    ESP_LOGW(TAG, "SD 卡已初始化：%llu MB（sdio[%d]、%u-bit、%d kHz、sector %u B）",
             (unsigned long long)s_sd_mb, bi, (unsigned)e->width, host.max_freq_khz,
             (unsigned)s_sd_card->csd.sector_size);

    // 卡交 driver：lab 的 0xF012–0xF019 用 nc_drv_sd_* 讀 raw sector／取 bus 資訊。
    // 只交 handle，唔交所有權（建立／釋放仍然喺呢度）。
    nc_drv_sd_attach(s_sd_card, SD_MOUNT_POINT);

    // 登記成 store 的第二個 LUN：app 模式自己掛 VFS，usb 模式由 store 建 LUN。
    (void)nc_store_sd_attach(s_sd_card, sd_vfs_mount, sd_vfs_unmount, NULL);
    if (nc_store_app_ready()) {
        const esp_err_t merr = sd_vfs_mount(NULL);
        if (merr != ESP_OK) {
            s_sd_err = (int)merr;
            return merr;
        }
    } else {
        ESP_LOGW(TAG, "SD 由 host 持有 → 裝置唔掛 %s", SD_MOUNT_POINT);
    }
    return ESP_OK;
}

#else   // !CONFIG_SOC_SDMMC_HOST_SUPPORTED —— C3／C6／H2 沒有 SDMMC host

// SD 永遠不會啟動；sd_err = -1（未啟用），STATUS 看起來與「hardware.json 沒開 SDIO」一樣。
static esp_err_t sd_boot(void)
{
    s_sd_err = -1;
    return ESP_ERR_NOT_SUPPORTED;
}

#endif  // CONFIG_SOC_SDMMC_HOST_SUPPORTED

#if NC_HAS_USB
// MSC／CDC 出口只在 S3 有（P4 這塊板冇 OTG，見 failure-policy §4）。
// SD 已經在上面編完 —— 它與晶片無關，只由 hardware.json 決定。
static esp_err_t storage_hand_over_to_usb(void)
{
    // 交出去之後裝置只剩唯讀視圖（/ro）；要拿回來請把 System.file_mode 設成 1
    //（store 會把 LUN 拆掉，主機的碟會消失、再出現）。
    return nc_store_release_usb();
}

// ── CDC 出口仲裁（一個出口、兩個入口）──
//
// 為什麼需要：TinyUSB 的 write_queue 沒有鎖（直接寫 FIFO）。回覆（decode 任務）
// 和 log（log 任務）是兩個 writer，交錯起來可以切斷一幀。
//
// 規則（唔用 mutex，只有本核幾 µs 的 critical section）：
//   · 回覆優先：整幀獨佔出口（s_tx_reply），FIFO 滿時讓出 CPU 等 TinyUSB 排空。
//   · log 永遠唔跨「等待」持有出口：空間不夠就整行稍後再試，唔會卡住回覆。
//   · 兩個 writer 都在 CDC 核，所以 s_tx_reply 只會由同一核讀寫。
static portMUX_TYPE s_tx_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_tx_reply;      // 回覆正在寫一整幀
static uint32_t s_tx_stalls;          // 回覆等 FIFO 的次數（可觀察）

#define CDC_TX_WAIT_US  100000        // 回覆最多等 100 ms；超過就丟，避免卡死 decode

// 貼身化量測：回覆的最大／平均大小（由 nc4_bus 的統計轉出，不改變行為）
static nc4_bus_handle_t s_cdc_bus_for_stats;

// 整幀獨佔（跨核轉寄之後必要）：CDC 的解碼在 core0，但 routes[].out 可以令
// core1 把一幀轉寄過來。以前只有 core0 呼叫 cdc_send，所以「分 chunk 寫 FIFO」是安全的；
// 現在兩個核都可以寫，沒有這把鎖，兩個幀的 chunk 會在 4 KB FIFO 裡交錯，變成兩條壞幀。
// log 路徑**唔會**攞這把鎖（它用 s_tx_reply 的 critical section），所以 log 永遠唔會卡住回覆。
static SemaphoreHandle_t s_cdc_tx_lock;

static esp_err_t cdc_send(void *arg, const uint8_t *frame, size_t len)
{
    (void)arg;
    if (frame == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_cdc_tx_lock != NULL) {
        xSemaphoreTake(s_cdc_tx_lock, portMAX_DELAY);
    }
    nc4_bus_note_tx(s_cdc_bus_for_stats, len);
    portENTER_CRITICAL(&s_tx_mux);
    s_tx_reply = true;          // 同一個 critical section：另一個核的 log 才看得到
    portEXIT_CRITICAL(&s_tx_mux);
    size_t off = 0;
    const int64_t deadline = esp_timer_get_time() + CDC_TX_WAIT_US;
    while (off < len) {
        size_t k = 0;
        portENTER_CRITICAL(&s_tx_mux);
        k = tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, frame + off, len - off);
        portEXIT_CRITICAL(&s_tx_mux);
        if (k == 0) {
            // FIFO 滿：一定要讓出 CPU，TinyUSB task（prio 5）高過 decode（4）
            s_tx_stalls++;
            if (esp_timer_get_time() > deadline) {
                portENTER_CRITICAL(&s_tx_mux);
                s_tx_reply = false;
                portEXIT_CRITICAL(&s_tx_mux);
                if (s_cdc_tx_lock != NULL) {
                    xSemaphoreGive(s_cdc_tx_lock);
                }
                ESP_LOGW(TAG, "CDC TX 塞住 → 丟回覆（%u B 未送）", (unsigned)(len - off));
                return ESP_ERR_TIMEOUT;
            }
            vTaskDelay(1);
            continue;
        }
        off += k;
    }
    portENTER_CRITICAL(&s_tx_mux);
    s_tx_reply = false;
    portEXIT_CRITICAL(&s_tx_mux);
    // flush(timeout=0) 回 ESP_ERR_TIMEOUT 係「未 flush 完」，唔等於未送到 ——
    // 資料已經入咗 FIFO。以前當成失敗 → 上一層重送 → 頁面長度越疊越大。
    (void)tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, 0);
    if (s_cdc_tx_lock != NULL) {
        xSemaphoreGive(s_cdc_tx_lock);
    }
    return ESP_OK;
}

// 轉寄出口：cdc_send 本身就係「整幀 copy 入 TinyUSB FIFO 就返回」
// （只有 FIFO 滿先等，最多 100 ms），所以 link 層唔需要再加一層等待。
static int cdc_link_write(void *arg, const uint8_t *frame, size_t len)
{
    return (cdc_send(arg, frame, len) == ESP_OK) ? (int)len : -1;
}

// log 入口：整行一次寫；回覆正在用出口、或者 FIFO 空間不夠 → BUSY（稍後再試）。
// 主機未開 port → OFFLINE：consumer 會保留資料，唔會白白掉走開機 log。
// 這裡必然在 critical section 內完成「檢查 + 寫入」，所以不會切開回覆的幀。
static nc_log_tx_result_t cdc_tx_text(const char *buf, size_t len)
{
    // 上限要對得起一「批」：batch 最多 NC_LOG_BATCH_BYTES(512)，
    // 加一行餘裕；TinyUSB TX FIFO 是 4 KB，一次寫 1 KB 完全冇問題。
    if (buf == NULL || len == 0 || len > 1024) {
        return NC_LOG_TX_BUSY;
    }
    if (!tud_cdc_n_connected(TINYUSB_CDC_ACM_0)) {
        return NC_LOG_TX_OFFLINE;      // 主機未開這個 port（DTR 未拉高）
    }
    bool ok = false;
    portENTER_CRITICAL(&s_tx_mux);
    if (!s_tx_reply) {
        ok = (tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, (const uint8_t *)buf, len) == len);
    }
    portEXIT_CRITICAL(&s_tx_mux);
    if (ok) {
        (void)tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, 0);
        return NC_LOG_TX_OK;
    }
    return NC_LOG_TX_BUSY;
}
#endif   // !CONFIG_IDF_TARGET_ESP32P4

// ── USB-Serial-JTAG 資料通道（C3／C6／H2；S3／P4 也可以選它）────────
// 2026-11-11：C3 沒有 OTG，但 USB-Serial-JTAG 這個 peripheral **本身就是一個
// CDC-ACM**（303A:1001），有自己的 RX/TX FIFO → 可以直接當 NC4 通道用。
// 以前只用了 TX 那一半（當 console 印 log），RX 完全沒有人讀，
// 所以主機送進去的幀爛在 FIFO 裡（看起來像「沒有 CDC」，其實是沒有消費者）。
// 這就是 status.md #9「USB-Serial-JTAG 指令通道」。
#if CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
// 用 LL（直接操作 peripheral FIFO）而唔用 usb_serial_jtag_driver_install()：
//   · driver 會接管中斷，同 console 的 USB-Serial-JTAG 輸出衝突
//   · 冇裝 driver 就呼叫 usb_serial_jtag_write_bytes() 會 null-deref
//     → 2026-11-11 實測：Guru Meditation (Load access fault)，一開機就 reboot loop
// LL 版本只讀寫 FIFO 暫存器，同 console 共存。
#include "hal/usb_serial_jtag_ll.h"

// 一條線、兩個 writer（回覆 + log）→ 用一把鎖保證整幀／整行獨佔。
static SemaphoreHandle_t s_jtag_tx_lock;

static void jtag_tx_lock_init(void)
{
    if (s_jtag_tx_lock == NULL) {
        s_jtag_tx_lock = xSemaphoreCreateMutex();
    }
}

// 寫一段（非阻塞）：FIFO 滿就回短寫，由呼叫端重試。
static size_t jtag_write(const uint8_t *p, size_t len, int64_t deadline_us)
{
    size_t off = 0;
    while (off < len) {
        const int n = usb_serial_jtag_ll_write_txfifo(p + off, (uint32_t)(len - off));
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (esp_timer_get_time() > deadline_us) {
            break;
        }
        vTaskDelay(1);          // FIFO 滿：讓 USB 那邊排空
    }
    usb_serial_jtag_ll_txfifo_flush();

    // ★ 整段剛好 64 的倍數時，最後一次寫入把 64 B FIFO 填滿，硬體自動 flush，
    //   主機會把它當成「未完成的 USB transaction」而扣押 —— 資料要等下一個
    //   transfer（或 ZLP）才送得到。ESP-IDF 自己的 HAL 註解就是這樣寫
    //   （usb_serial_jtag_ll.h：txfifo_flush 的 note），正解是 **等 FIFO 空再
    //   flush 一次**＝補一個 zero-length packet。
    //
    //   2026-12-07 上板實測（CP-F / fw 1b08942）：回覆幀 64／128／192／320 B
    //   全部收不到；127／129／198／262 B 即到。最痛的一個：FILE_READ 一個
    //   109 B 檔（store.ncst）→ 回覆幀剛好 128 B → WebMaster 永遠下載唔到。
    if (len > 0 && (len % 64u) == 0u) {
        while (!usb_serial_jtag_ll_txfifo_writable()) {
            if (esp_timer_get_time() > deadline_us) {
                break;
            }
            vTaskDelay(1);
        }
        usb_serial_jtag_ll_txfifo_flush();      // ZLP：正式結束這個 transaction
    }
    return off;
}

// NC4 回覆出口（整幀獨佔）
static esp_err_t usb_jtag_send(void *arg, const uint8_t *frame, size_t len)
{
    (void)arg;
    if (frame == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    jtag_tx_lock_init();
    if (s_jtag_tx_lock != NULL) {
        xSemaphoreTake(s_jtag_tx_lock, portMAX_DELAY);
    }
    const size_t n = jtag_write(frame, len, esp_timer_get_time() + 100000);  // 100 ms
    if (s_jtag_tx_lock != NULL) {
        xSemaphoreGive(s_jtag_tx_lock);
    }
    return (n == len) ? ESP_OK : ESP_ERR_TIMEOUT;
}

// log 出口：主機沒開這個 port 時 FIFO 仍然收（USB-Serial-JTAG 沒有 DTR 概念），
// 所以永遠回 OK/BUSY，不會 OFFLINE。
static nc_log_tx_result_t usb_jtag_tx_text(const char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return NC_LOG_TX_BUSY;
    }
    jtag_tx_lock_init();
    if (s_jtag_tx_lock != NULL) {
        xSemaphoreTake(s_jtag_tx_lock, portMAX_DELAY);
    }
    const size_t n = jtag_write((const uint8_t *)buf, len, esp_timer_get_time() + 20000);
    if (s_jtag_tx_lock != NULL) {
        xSemaphoreGive(s_jtag_tx_lock);
    }
    return (n == len) ? NC_LOG_TX_OK : NC_LOG_TX_BUSY;
}

// NC4 入口（PULL 模式：由 decode 任務直接呼叫，非阻塞）
static int usb_jtag_read(void *arg, uint8_t *buf, size_t cap)
{
    (void)arg;
    return usb_serial_jtag_ll_read_rxfifo(buf, (uint32_t)cap);
}

static int usb_jtag_link_write(void *arg, const uint8_t *frame, size_t len)
{
    return (usb_jtag_send(arg, frame, len) == ESP_OK) ? (int)len : -1;
}
#endif  // SOC_USB_SERIAL_JTAG_SUPPORTED

// str_u16len 編碼（與 schema 的 str_u16len 一致：2B 長度前綴 + UTF-8）
//
// 回覆直接砌入 TX 幀：DATA = [len u16][json]，中間冇獨立工作區。
// 緩衝由 **decoder** 持有（`nc4_decoder_reply_buf()`，預設 PSRAM）：
// 每個 decode 任務私有、互不相撞，而且不再佔任務棧（以前每個 decode 棧上有 2,615 B）。
//
// 回覆建構器：整塊幀在呼叫者棧上。
//   nc4_reply_t r; char *j = reply_open(&r, ctx, CMD); …寫 j…; reply_send(&r, len);
// 兩個 decoder 各自一份，所以「砌 JSON」這件事本身不再需要全域鎖。
typedef struct {
    nc4_ctx_t *ctx;
    uint16_t cmd;
    uint8_t *frame;        // → nc4_decoder_reply_buf()，不在棧上
} nc4_reply_t;

// 回傳可寫的 JSON 區（容量 NC4_REPLY_JSON_MAX + 1，已清空）
static char *reply_open(nc4_reply_t *r, nc4_ctx_t *ctx, uint16_t cmd)
{
    r->ctx = ctx;
    r->cmd = cmd;
    r->frame = nc4_decoder_reply_buf(ctx->decoder);
    if (r->frame == NULL) {
        return NULL;      // decoder 建立時已經配置好，正常唔會發生
    }
    char *json = (char *)r->frame + NC4_HDR_LEN + 2;
    // ★ 整段清空：分頁會重用同一塊 frame，上一頁較長的殘留會令 strnlen 量到
    //   舊資料（真機見到 n=416 = 新 JSON 404 + 上一頁殘留 12 B → extra data）。
    memset(json, 0, NC4_REPLY_JSON_MAX + 1);
    return json;
}

static void reply_send(nc4_reply_t *r, size_t len)
{
    if (r->ctx == NULL || r->ctx->send == NULL || r->frame == NULL) {
        return;
    }
    if (len > NC4_REPLY_JSON_MAX) {
        // ⚠️ 超限是**缺陷**，不是「盡量送」：以前 clamp 之後送出半截 JSON，
        // 主機一定 parse 失敗，而且外面完全唔知發生咩事（見 tx-path-design §7）。
        // 現在回一個合法、帶數字的錯誤物件：主機可以照 parse，亦知道要分批問。
        const size_t need = len;
        char *json = (char *)r->frame + NC4_HDR_LEN + 2;
        len = (size_t)snprintf(json, NC4_REPLY_JSON_MAX + 1,
                               "{\"err\":\"reply_too_big\",\"need\":%u,\"cap\":%u}",
                               (unsigned)need, (unsigned)NC4_REPLY_JSON_MAX);
        ESP_LOGW(TAG, "[%s] 回覆超限（cmd 0x%04X）：需要 %u B > 上限 %u → 回錯誤物件",
                 r->ctx->source, (unsigned)r->cmd, (unsigned)need,
                 (unsigned)NC4_REPLY_JSON_MAX);
    }
    uint8_t *data = r->frame + NC4_HDR_LEN;   // DATA 區：2B 長度前綴 + JSON
    data[0] = (uint8_t)len;
    data[1] = (uint8_t)(len >> 8);

    // 就地打包：payload 指向 frame 自己的 DATA 區（pack_into 用 memmove，安全）
    const int total = nc4_pack_into(r->frame, NC4_REPLY_FRAME_MAX, r->cmd,
                                    nc4_reply_addr(r->ctx), data, 2 + len);
    if (total > 0) {
        r->ctx->send(r->ctx->send_arg, r->frame, (size_t)total);
    }
}

// 跟 schema 的 STATUS_RSP：payload = [len:u16][json][more:u8][timeout_ms:u16 LE]
// len 只包 JSON；尾段喺字串之外（mp_Net-Core/slave/schema/status.json）。
static esp_err_t reply_send_tail(nc4_reply_t *r, size_t json_len, uint8_t more, uint16_t timeout_ms)
{
    if (r->ctx == NULL || r->ctx->send == NULL || r->frame == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    // 用實際字串長度覆核：任何 jappend／snprintf 截斷都會令「回報長度」≠「實際長度」，
    // 主機就會讀多幾 byte（JSON extra data）。以 strlen 為準，唔一致就 log。
    {
        const char *jb = (const char *)r->frame + NC4_HDR_LEN + 2;
        const size_t real = strnlen(jb, NC4_REPLY_JSON_MAX);
        if (real < json_len) {
            ESP_LOGW(TAG, "status：頁長度校正 %u → %u", (unsigned)json_len, (unsigned)real);
            json_len = real;          // 只准縮：尾段本身會令 strnlen 多 2，唔可以跟佢脹
        }
    }
    if (json_len + 3 > NC4_REPLY_JSON_MAX) {
        reply_send(r, json_len);              // 超限：交返舊路徑（會回錯誤物件）
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t *data = r->frame + NC4_HDR_LEN;
    data[0] = (uint8_t)json_len;
    data[1] = (uint8_t)(json_len >> 8);
    uint8_t *tail = data + 2 + json_len;
    memset(tail, 0, 4);               // 舊尾段殘留會令下一頁 strnlen 量錯
    tail[0] = more;
    tail[1] = (uint8_t)timeout_ms;
    tail[2] = (uint8_t)(timeout_ms >> 8);
    const int total = nc4_pack_into(r->frame, NC4_REPLY_FRAME_MAX, r->cmd,
                                    nc4_reply_addr(r->ctx), data, 2 + json_len + 3);
    if (total <= 0) {
        return ESP_ERR_INVALID_SIZE;
    }
    // ★ 一定要檢查：link TX 滿了會回錯誤（nc4_link_send 會 drops++）。
    //   以前丟棄回傳值 → 頁面靜靜消失，主機只收到前面幾頁。
    return r->ctx->send(r->ctx->send_arg, r->frame, (size_t)total);
}

// 舊介面：已經有現成字串的（多數 handler）走這條
static void reply_json(nc4_ctx_t *ctx, uint16_t cmd, const char *json)
{
    if (ctx->send == NULL) {
        return;
    }
    nc4_reply_t r;
    char *dst = reply_open(&r, ctx, cmd);
    if (dst == NULL) {
        return;
    }
    const size_t n = strlen(json);
    if (n > NC4_REPLY_JSON_MAX) {
        // 唔可以截斷再送（會變成無效 JSON），亦唔可以 copy 落去（會越界）：
        // 直接交畀 reply_send 換成錯誤物件。
        reply_send(&r, n);
        return;
    }
    memcpy(dst, json, n);
    reply_send(&r, n);
}

static void on_reboot(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint32_t delay_ms = 0;
    if (f->len >= 4) {
        delay_ms = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
                   ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
    }
    ESP_LOGW(TAG, "[%s] NC4 REBOOT (0x100F) delay=%ums", ctx->source, (unsigned)delay_ms);
    // S3：reboot 前把「今次改過」的 state 落盤（冇 dirty 就唔寫，避免無謂 WL 寫盤）。
    if (nc_state_dirty_count() > 0 || nc_state_persist_pending()) {
        const esp_err_t se = nc_state_persist();
        ESP_LOGW(TAG, "state commit：%s（dirty=%u）",
                 esp_err_to_name(se), (unsigned)nc_state_dirty_count());
    }
    vTaskDelay(pdMS_TO_TICKS(delay_ms + 50));
    esp_restart();
}

// 測試映像一定要有 PXBENCH（以前的測試實作已刪，改由這裡提供；NC_TEST_ALLOW_0
// 係 CMake 喺 NC_ENABLE_TESTS=ON 時一定定義的宏）。
// ★ 一定要再 gate CONFIG_NETCORE_PIXEL：pixel 管線關掉的 project（例如 N16R8）唔會
//   編 nc_px_bench_json()，只有 NC_ENABLE_TESTS 的話 tests 映像會 link 失敗
//   （release 冇事，所以之前一直冇人撞到）。2026-11-30 搬 SD bench 時實測。
#if CONFIG_NETCORE_PIXEL && (CONFIG_NETCORE_PXBENCH || defined(NC_TEST_ALLOW_0))
// 0xF062 PXBENCH：像素編碼吞吐量測（release 映像也可用；見 nc_pixel_bench.c）。
// payload [lanes:u8][px:u16 LE][frames:u8] → {"…","sram":1/0,…}
#define NC4_CMD_PXBENCH 0xF062
static void on_pxbench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    char j[512];
    if (f->len < 4) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const uint8_t lanes = f->data[0];
    const uint16_t px = (uint16_t)(f->data[1] | ((uint16_t)f->data[2] << 8));
    const uint8_t frames = f->data[3];
    if (nc_px_bench_json(lanes, px, frames, j, sizeof(j)) == 0) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"mem\"}");
        return;
    }
    reply_json(ctx, NC4_CMD_HUB_RSP, j);
}
static const nc_action_t s_pxbench_actions[] = {
    { NC4_CMD_PXBENCH, on_pxbench, "bench" },
};
NC_ACTION_TABLE_DEF(s_pxbench_table, "bench", s_pxbench_actions);
#endif

// ── 0x1101 STATUS_GET → 0x1102 STATUS_RSP ──
// keys 語義照 mp 版：空 = 全部、"? "= 目錄、其餘逗號分隔

// ── 有界 JSON append ──
// snprintf 回的是「本來想寫多少」，off 可能超過 cap；直接拿 cap - off 下去會 size_t 下溢。
// 所有 status 區塊都走這裡。
static void jappend(char *buf, size_t cap, size_t *off, const char *fmt, ...)
{
    if (*off >= cap) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf + *off, cap - *off, fmt, ap);
    va_end(ap);
    if (n > 0) {
        *off += (size_t)n;
        if (*off >= cap) {
            *off = cap - 1;      // 截斷：保住 NUL，不要再往後寫
        }
    }
}

// 把子系統的 JSON 直接接到 buf + *off。
// 這些函式（nc_plan_json / nc_task_json / nc_mod_status_json …）都回傳「實際寫了幾多」，
// 所以**不需要中間緩衝**——這正是以前那些 static char plan[700] 存在的原因。
typedef size_t (*nc_json_fn)(char *buf, size_t cap);

static void jchain(char *buf, size_t cap, size_t *off, nc_json_fn fn)
{
    if (*off >= cap) {
        return;
    }
    *off += fn(buf + *off, cap - *off);
    if (*off >= cap) {
        *off = cap - 1;
    }
}

// 把一個 status 區塊接上去（自動補逗號）。以前是「砌入 part[] 再 jappend("%s")」，
// 現在直接接在同一個緩衝，少一次複製、少一塊 static。
static void status_add(char *buf, size_t cap, size_t *off, bool *first, nc_json_fn fn)
{
    if (*off >= cap) {
        return;
    }
    if (!*first) {
        jappend(buf, cap, off, ",");
    }
    jchain(buf, cap, off, fn);
    *first = false;
}

// ── status 的各區塊 ──
// 全部改成「寫入呼叫者給的緩衝並回傳長度」：沒有 static，所以兩個 decoder 同時
// 問 STATUS_GET 也不會互相踩（以前那 ~10 KB static 正是「開第二個 decoder」的硬阻塞）。

// log 管道（兩個核的 ESP_LOG → 每核 ring → 單一 consumer → CDC 出口）
static size_t status_put_log(char *buf, size_t cap)
{
    size_t off = 0;
    char lj[256];
    nc_log_json(lj, sizeof(lj));
    jappend(buf, cap, &off, "\"log\":%s", lj);
    return off;
}

// 執行期任務表（名稱 / 核 / 優先序 / stack 剩餘）。需要 CONFIG_FREERTOS_USE_TRACE_FACILITY。
// 用途：判斷每個 task 的 stack 到底用幾多，唔好靠估。
// CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y 時多兩個欄位：
//   · `rt_us`：兩核累計執行時間（µs，esp_timer 1 MHz）——主機取兩次樣本差額做分母；
//   · 每任務 `run`：累計執行時間（µs）。兩個都係累計值，唔係百分比。
#if CONFIG_FREERTOS_USE_TRACE_FACILITY
static size_t status_put_rt(char *buf, size_t cap)
{
    // 2026-12-26：新增 player_mix_loop 後系統 task 去到 25 個；原本 24 唔夠 →
    // uxTaskGetSystemState 回 0（status rt 空）。加到 40。
    static TaskStatus_t st[40];
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    configRUN_TIME_COUNTER_TYPE total = 0;
    const UBaseType_t n = uxTaskGetSystemState(st, 40, &total);
#else
    const UBaseType_t n = uxTaskGetSystemState(st, 40, NULL);
#endif
    size_t off = 0;
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    jappend(buf, cap, &off, "\"rt_us\":%lu,\"rt\":[", (unsigned long)total);
#else
    jappend(buf, cap, &off, "\"rt\":[");
#endif
    for (UBaseType_t i = 0; i < n && off < cap; i++) {
        // xCoreID = affinity（tskNO_AFFINITY = 可遷移；0/1 = 固定）。
        // 需要 CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID=y（本板已開）。
        // 顯示時把 tskNO_AFFINITY（0x7FFFFFFF）收成 -1，主機／文件統一講 -1。
#if (configTASKLIST_INCLUDE_COREID == 1)
        int core = (int)st[i].xCoreID;
        if (core == (int)tskNO_AFFINITY) {
            core = -1;
        }
        jappend(buf, cap, &off, "%s{\"n\":\"%s\",\"prio\":%u,\"core\":%d,\"hwm\":%u",
                (i != 0) ? "," : "", st[i].pcTaskName,
                (unsigned)st[i].uxCurrentPriority,
                core,
                (unsigned)st[i].usStackHighWaterMark);
#else
        jappend(buf, cap, &off, "%s{\"n\":\"%s\",\"prio\":%u,\"hwm\":%u",
                (i != 0) ? "," : "", st[i].pcTaskName,
                (unsigned)st[i].uxCurrentPriority,
                (unsigned)st[i].usStackHighWaterMark);
#endif
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
        jappend(buf, cap, &off, ",\"run\":%lu}",
                (unsigned long)st[i].ulRunTimeCounter);
#else
        jappend(buf, cap, &off, "}");
#endif
    }
    jappend(buf, cap, &off, "]");
    return off;
}
#endif

// ── config 探測結果（宣告階段填一次，STATUS 回報）──
// -1 = 未探測；app_ready = 探測當刻 FAT 有冇掛上；errno = fopen 失敗原因。
static int s_cfg_app_ready = -1;
static int s_cfg_errno;
static int s_cfg_open_ok;            // nc_cfg_open("system") 有冇成功（0 = NULL）
static uint32_t s_cfg_hdr;           // 檔案頭 4 bytes（偵測 BOM／亂碼）
// USB parser 的 rx 參數在「宣告階段」套用了幾多項（0 = 全部用預設）。
// 兩種 transport（cdc／usb_jtag）共用同一個計數：同一時間只會有一條。
static int s_usb_cfg_src = -9;

// 設定檔宣稱的腳位對照（照 hardware.json，不是實測值）：
//   "CLK7 CMD6 D0=15 D1=16 D2=4 D3=5"
// 用途：一眼看出 config 與手冊/原理圖是否同一個次序（data[0..3] = D0..D3）。
static const char *sd_pins_txt(void)
{
    static char t[64];
    const nc_sdio_cfg_t *e = sd_hw();
    if (e == NULL) {
        return "-";
    }
    if (e->width == 4) {
        snprintf(t, sizeof(t), "CLK%d CMD%d D0=%d D1=%d D2=%d D3=%d", (int)e->clk, (int)e->cmd,
                 (int)e->d[0], (int)e->d[1], (int)e->d[2], (int)e->d[3]);
    } else {
        snprintf(t, sizeof(t), "CLK%d CMD%d D0=%d（1-bit，只用 data[0]）", (int)e->clk, (int)e->cmd,
                 (int)e->d[0]);
    }
    return t;
}

// SD 卡現在的 FAT 卷標（主機看到的名字）；讀不到就 "-"
static const char *sd_label_now(void)
{
    static char lbl[16];
    snprintf(lbl, sizeof(lbl), "-");
    if (s_sd_vfs_mounted) {
        if (f_getlabel(s_sd_drive, lbl, NULL) != FR_OK) {
            snprintf(lbl, sizeof(lbl), "?");
        }
    }
    return lbl;
}

// 每一個 FatFS 邏輯磁碟的實況：FRESULT + 容量。
// 這係「/sd 到底掛到邊個磁碟」唯一講得清的地方 —— 價格很便宜。
static const char *sd_drives_json(void)
{
    static char js[192];
    size_t off = 0;
    js[off++] = '[';
    for (int d = 0; d < 3; d++) {
        char drv[4];
        snprintf(drv, sizeof(drv), "%d:", d);
        FATFS *fs = NULL;
        DWORD nclst = 0;
        const FRESULT fr = f_getfree(drv, &nclst, &fs);
        uint64_t mb = 0;
        if (fr == FR_OK && fs != NULL) {
            mb = (uint64_t)nclst * fs->csize * fs->ssize / (1024ull * 1024ull);
        }
        off += (size_t)snprintf(js + off, sizeof(js) - off, "%s{\"d\":%d,\"fr\":%d,\"mb\":%llu}",
                                (d == 0) ? "" : ",", d, (int)fr, (unsigned long long)mb);
        if (off >= sizeof(js) - 48) {
            break;
        }
    }
    if (off < sizeof(js) - 2) {
        js[off++] = ']';
        js[off] = '\0';
    }
    return js;
}

static size_t status_put_storage(char *buf, size_t cap)
{
    size_t off = 0;
    char boot[96];
    nc_boot_json(boot, sizeof(boot));   // {"prov":1,"fmtq":0,"degr":0,"fw_new":0}

    // UI 要一個「Free / Total」meter。f_getfree 回 free clusters；
    // total = (n_fatent - 2) × cluster size（FatFS 的保留區）。單位 = bytes（同 UI 一致）。
    uint32_t free_b = 0;
    uint32_t total_b = 0;
    const char *drv = nc_store_fs_drive();
    if (drv != NULL) {
        FATFS *fs = NULL;
        DWORD nclst = 0;
        if (f_getfree(drv, &nclst, &fs) == FR_OK && fs != NULL) {
            const uint64_t csize = (uint64_t)fs->csize * fs->ssize;
            free_b = (uint32_t)((uint64_t)nclst * csize);
            total_b = (uint32_t)((uint64_t)(fs->n_fatent > 2 ? fs->n_fatent - 2 : 0) * csize);
        }
    }

    // FAT 現在在誰手上、裝置能不能直接讀；app_decl / cfg_errno = 宣告階段的探測結果。
    // boot = state manager 的開機狀態（provisioned / format_pending / degraded / fw_new）
    jappend(buf, cap, &off,
            "\"storage\":{\"mode\":\"%s\",\"app_ready\":%d,\"boot\":%s,"
            "\"free\":%u,\"total\":%u,"
            "\"app_decl\":%d,\"cfg_errno\":%d,\"cfg_open\":%d,"
            "\"cfg_hdr\":\"%02X%02X%02X%02X\",\"fmt\":%d,\"reconn_hwm\":%u,"
            "\"sd\":{\"en\":%d,\"mnt\":\"%s\",\"mb\":%llu,\"vfs_mb\":%llu,"
            "\"pins\":\"%s\",\"lbl\":\"%s\",\"host\":%d,\"drv\":\"%s\",\"fr\":%d,\"probe\":%d,"
            "\"sv_err\":%d,\"err\":%d,"
            "\"drives\":%s}}",
            nc_store_mode_name(), nc_store_app_ready() ? 1 : 0, boot,
            (unsigned)free_b, (unsigned)total_b,
            s_cfg_app_ready, s_cfg_errno, s_cfg_open_ok,
            (unsigned)(s_cfg_hdr & 0xFF), (unsigned)((s_cfg_hdr >> 8) & 0xFF),
            (unsigned)((s_cfg_hdr >> 16) & 0xFF), (unsigned)((s_cfg_hdr >> 24) & 0xFF),
            s_fmt_err, (unsigned)nc_store_reconn_hwm(),
            sd_hw() != NULL ? 1 : 0,
            SD_MOUNT_POINT,
            (unsigned long long)s_sd_mb, (unsigned long long)s_sd_vfs_mb,
            sd_pins_txt(), sd_label_now(), nc_store_sd_on_usb() ? 1 : 0,
            s_sd_drive, s_sd_fr, s_sd_probe_errno, s_sd_statvfs_errno, s_sd_err,
            sd_drives_json());
    return off;
}

// config 的載入結果（哪一層用咗預設、有冇壞檔、有幾多不合法）——呢啲數字
// 以前只係「睇 code 推」；現在每次開機都答得出來。
// build-time 預置 vs FAT 的 hash 比對（定義喺 ph_storage 前；status 先用）。
static uint32_t s_cfg_fat_hash;
static int s_cfg_fat_match = -1;   // -1 = 未計／讀唔到
// B02 分段計時（us）：決定「hit 時跳過 JSON parse」值唔值得做。
static uint32_t s_cfg_parse_us;    // nc_cfg_boot()：讀 JSON + cJSON + 型別化
static uint32_t s_state_sync_us;   // nc_state_boot_sync()：hash + 讀寫 state.ncst
static uint32_t s_cred_boot_us;    // nc_cred_boot()：讀 store.ncst（權威 DB）
static uint32_t s_state_apply_n;   // nc_state_apply_to_cfg()：套用幾多筆 override

static size_t status_put_cfg(char *buf, size_t cap)
{
    size_t off = 0;
    char cj[512];
    nc_cfg_json(cj, sizeof(cj));
    jappend(buf, cap, &off, "\"cfg\":%s", cj);
    {
        // act：build-time 表只作對照；**run**=今次開機真正生效（由 typed cfg 計）。
        size_t act_n = 0;
        const nc_port_act_t *act = nc_port_activation(&act_n);
        size_t build_en = 0;
        for (size_t i = 0; act != NULL && i < act_n; i++) {
            if (act[i].enabled) {
                build_en++;
            }
        }
        const nc_hardware_cfg_t *hw = nc_cfg_hardware();
        const nc_devices_cfg_t *dev = nc_cfg_devices();
        bool rt_eth = false, rt_spi = false, rt_uart = false, rt_led = false;
        bool rt_i2c = false;
        bool rt_tft = false;
        size_t rt_pin = 0, rt_sdio = 0, rt_pwm = 0, rt_i80 = 0;
        if (hw != NULL) {
            rt_eth = hw->eth.enable;
            rt_pin = hw->n_pin;
            rt_sdio = hw->n_sdio;
            rt_pwm = hw->n_pwm;
            rt_i80 = hw->n_i80;
            for (uint8_t i = 0; i < hw->n_spi; i++) rt_spi = rt_spi || hw->spi[i].enable;
            for (uint8_t i = 0; i < hw->n_i2c; i++) rt_i2c = rt_i2c || hw->i2c[i].enable;
            for (uint8_t i = 0; i < hw->n_uart; i++) rt_uart = rt_uart || hw->uart[i].enable;
        }
        if (dev != NULL && dev->present && dev->led_decl) {
            rt_led = dev->led.enable;
        }
        if (dev != NULL && hw != NULL) {
            rt_tft = hw->tft.enable && dev->tft.present && dev->tft.enable;
        }
        char run_units[80] = {0};
        size_t rl = 0, run_en = 0;
#define RT_UNIT(on, name)                                                       \
        do {                                                                    \
            if (on) {                                                           \
                run_en++;                                                       \
                const int w_ = snprintf(run_units + rl, sizeof(run_units) - rl,  \
                                        "%s%s", (rl > 0) ? "," : "", name);     \
                if (w_ > 0 && (size_t)w_ < sizeof(run_units) - rl) {            \
                    rl += (size_t)w_;                                           \
                }                                                               \
            }                                                                   \
        } while (0)
        RT_UNIT(rt_pin > 0, "pin");
        RT_UNIT(rt_sdio > 0, "sdio");
        RT_UNIT(rt_eth, "eth");
        RT_UNIT(rt_spi, "spi");
        RT_UNIT(rt_i2c, "i2c");
        RT_UNIT(rt_uart, "uart");
        RT_UNIT(rt_pwm > 0, "pwm");
        RT_UNIT(rt_i80 > 0, "i80");
        RT_UNIT(rt_led, "led");
        RT_UNIT(rt_tft, "tft");
        RT_UNIT(true, "usb");
#undef RT_UNIT
        jappend(buf, cap, &off,
                ",\"act\":{\"src\":%u,\"n\":%u,\"build_en\":%u,"
                "\"run_en\":%u,\"run\":\"%s\",\"fat\":%u,\"match\":%d}",
                (unsigned)nc_port_activation_src_hash(), (unsigned)act_n,
                (unsigned)build_en, (unsigned)run_en, run_units,
                (unsigned)s_cfg_fat_hash, s_cfg_fat_match);
    }
    jappend(buf, cap, &off,
            ",\"t\":{\"cfg_us\":%u,\"state_us\":%u,\"store_us\":%u}",
            (unsigned)s_cfg_parse_us, (unsigned)s_state_sync_us,
            (unsigned)s_cred_boot_us);
    if (nc_cfg_system() != NULL) {
        uint32_t fmv = 0;
        const bool fm_ok = nc_state_get_u32(NC_KEY_SYS_FRAME_MS, &fmv);
        jappend(buf, cap, &off, ",\"fm\":%d,\"dirty\":%u",
                fm_ok ? (int)fmv : -1, (unsigned)nc_state_dirty_count());
        jappend(buf, cap, &off,
                ",\"sys\":{\"frame_ms\":%u,\"px\":%u,\"log\":%u,\"cid\":\"%s\"}",
                (unsigned)nc_cfg_system()->frame_interval_ms,
                (unsigned)nc_cfg_system()->num_pixels,
                (unsigned)nc_cfg_system()->log_debug_mode,
                nc_cfg_system()->cid);
    }
    const nc_state_boot_result_t *st = nc_state_boot_last();
    if (st != NULL) {
        jappend(buf, cap, &off,
                ",\"state\":{\"hit\":%u,\"cmp_ok\":%u,\"rebuilt\":%u,\"fast\":%u,"
                "\"fp\":%u,\"nfiles\":%u,"
                "\"src\":%u,\"n\":%u,\"bytes\":%u,\"mism\":%u,\"first\":%u,"
                "\"store\":%u,\"cap\":%u,\"apply\":%u,\"inactive\":%u}",
                st->hit ? 1u : 0u, st->cmp_ok ? 1u : 0u, st->rebuilt ? 1u : 0u,
                st->fast_path ? 1u : 0u,
                (unsigned)nc_state_boot_file_fp(), (unsigned)nc_state_boot_n_files(),
                (unsigned)st->src_hash, (unsigned)st->n_records,
                (unsigned)st->bytes, (unsigned)st->n_mismatch,
                (unsigned)st->first_diff,
                (unsigned)((nc_state_boot_store() != NULL)
                               ? nc_state_boot_store()->n : 0u),
                (unsigned)nc_state_store_cap(nc_state_boot_store()),
                (unsigned)s_state_apply_n,
                (unsigned)((st != NULL) ? st->n_inactive : 0u));
    }
    // 權威 DB（NCSTORE）：n／gen／dirty。
    //   gen 每次成功 flush +1；同值寫入唔算 dirty，所以「重開機 gen 不變」
    //   就證明冇白白重寫 FAT（憑證 mark_good 那條路）。
    jappend(buf, cap, &off,
            ",\"db\":{\"n\":%u,\"gen\":%u,\"dirty\":%u}",
            (unsigned)(nc_db_ready() ? nc_db_count() : 0u),
            (unsigned)(nc_db_ready() ? nc_db_generation() : 0u),
            nc_db_dirty() ? 1u : 0u);
    // 模式目錄（NCMODES）：source（0 無／1 local／2 remote）＋筆數。
    jappend(buf, cap, &off, ",\"modes\":{\"src\":%u,\"n\":%u}",
            (unsigned)nc_mode_catalog_source(),
            (unsigned)nc_mode_catalog_count());
    // schema registry：一份宣告（schema/state-keys.json）→ 生成的表。
    //   ver／crc 同 build 對數；bad = 由 cfg 造的 record 同 schema 唔一致（要修）；
    //   dirty = 今次開機經 nc_state_set_* 改過幾個 key（只改 RAM，reboot 會重算）。
    jappend(buf, cap, &off,
            ",\"schema\":{\"ver\":%u,\"crc\":%u,\"keys\":%u,\"units\":%u,"
            "\"bad\":%u,\"dirty\":%u}",
            (unsigned)nc_state_schema_version(), (unsigned)nc_state_schema_crc(),
            (unsigned)nc_state_key_count(), (unsigned)nc_state_unit_count(),
            (unsigned)((st != NULL) ? st->n_schema_bad : 0u),
            (unsigned)nc_state_dirty_count());
    return off;
}

// **每個核心一個 decoder**：接收（parser 的鎖、位址過濾、回覆幀）與發送（回覆緩衝）
// 都是每個核自己的，所以兩個 decode 任務的 handler 可以**同時**執行。
// 以前兩個 decode 共用一個 decoder + 一把鎖 → 完全序列化：一條 CDC 指令執行時，
// core1 的 UART 指令只能等（實測跨核負載時 RTT 1.1 → 2.3 ms）。
// 指令表（nc_action）是唯讀、全程序共用，所以 decoder 只管「執行與回覆」的狀態。
//
// 2026-11-13：**個數由核數決定**。單核（C3／C6／H2）只有一個 decode 任務，
// 第二個 decoder 同它的回覆幀（2,615 B 內部 RAM，無 PSRAM）一生都用不到。
// 陣列用編譯期上限，實際個數由 B06 決定（s_ndec），唔再問 core 數 ——
// 「有幾多核」同「實際起咗幾個 decoder」係兩件事（雙核但 core1 冇線 → 只有 1 個）。
#define NC4_DECODER_SLOTS 2      // 陣列上限 = 框架支援的最大核數
static nc4_decoder_t *s_decoder[NC4_DECODER_SLOTS];
// 實際建立的 decoder 數（ph_declare 在 router 之後才算）：雙核而且 core1 有線 → 2。
static int s_ndec = 1;

// 「要 core N 的解碼器」→ 實際有嘅 decoder slot。
//
// 只有一個 decoder 時，core1 的解碼要求全部落到 decoder0（連核都係 0）。
// 呢個收斂**只准喺呢度做**：bus 的 cfg.core、producer 的釘核、回覆幀的索引
// 全部跟它。否則會出現最難查的一種死線 —— bus 記住 core1、但 core1 冇
// decode 任務：owner_init 永遠唔會跑，decode0 又只會巡自己嗰核。
// 只警告一次：開機期間同一個要求會被問幾次，每次都印會蓋過第一因。
static int decoder_slot(int core)
{
    static uint8_t s_warned;
    if (core != 1) {
        return 0;
    }
    // s_decoder[1] 真的存在才算有第二個 decoder：建立失敗（OOM）時
    // 一樣要收斂，否則 bus 會記住 core1 而用 decoder0（跨核鎖，慢而難查）。
    if (s_ndec > 1 && s_decoder[1] != NULL) {
        return 1;
    }
    if ((s_warned & 1u) == 0) {
        s_warned |= 1u;
        ESP_LOGW(TAG, "decoder：本機只有 1 個 decoder（core0）→ core1 的解碼要求併入 decoder0");
    }
    return 0;
}

// 某個 decoder 實際跑喺邊個核。decoder 是每核一個，所以 slot 就係核。
// 保留成獨立函式：將來 decoder 唔再「一核一個」時，只改這裡。
static int decoder_core(int core)
{
    return decoder_slot(core);
}

// 取某個核的 decoder。第二個建立失敗（或只有一個）時退回 decoder0
//（退化：回到共用鎖，但功能正常），建立時已經印過 ESP_LOGE。
static nc4_decoder_t *decoder_for_core(int core)
{
    const int idx = decoder_slot(core);
    const nc4_decoder_t *d = s_decoder[idx];
    return (nc4_decoder_t *)(d != NULL ? d : s_decoder[0]);
}

// 實際有幾個 decoder（身份／master 要套用到**真正存在**的那幾個）。
// 以前這裡回核數：雙核但只建 1 個 decoder 時，它仍然說 2 —— 兩個真相。
static int nc4_decoders(void)
{
    return s_ndec;
}

// 所有 decoder 共用同一個身份：cid 過濾與 master_cid（回覆位址）必須一致。
// ⚠️ 時序：呼叫點一定要在 nc4_decoder_create() **之後**（B06）——
// node_identity_init() 喺 B02 跑，那時 s_decoder[] 全部係 NULL，
// 喺那裡設定等於把 cid／master 掉進黑洞（decoder 一生都用 0xFFFF）。
static void decoders_set_identity(uint16_t cid, uint16_t master)
{
    for (int i = 0; i < nc4_decoders(); i++) {
        if (s_decoder[i] != NULL) {
            nc4_decoder_set_cid(s_decoder[i], cid);
            nc4_decoder_set_master_cid(s_decoder[i], master);
        }
    }
}

static void decoders_set_master(uint16_t master)
{
    for (int i = 0; i < nc4_decoders(); i++) {
        if (s_decoder[i] != NULL) {
            nc4_decoder_set_master_cid(s_decoder[i], master);
        }
    }
}

// 已註冊指令清單：{"c":0x1101,"o":"core"}。
// 用途：主機可以逐條打一次，令 HWM 覆蓋**全部** handler ——
// 間接呼叫（函數指標）令靜態呼叫圖看不到這一段，唯一可靠的方法就是把表列出來跑一遍。
static size_t status_put_cmds(char *buf, size_t cap)
{
    size_t off = 0;
    jappend(buf, cap, &off, "\"cmds\":[");
    // 順便做完整性檢查：排序 + 每條都查得回自己（= dispatch 找得到）。
    // 呢個係「加咗一條指令但靜靜咁冇人叫到」最便宜的防護。
    unsigned n = 0, unsorted = 0, lookup_bad = 0, null_fn = 0;
    uint16_t prev = 0;
    nc4_decoder_t *d0 = decoder_for_core(0);
    for (size_t i = 0; d0 != NULL && i < nc4_decoder_count(d0); i++) {
        uint16_t cmd = 0;
        const char *owner = NULL;
        nc4_handler_t h = NULL;
        if (!nc4_decoder_at(d0, i, &cmd, &owner, &h)) {
            continue;
        }
        if (h == NULL) {
            null_fn++;
        }
        if (nc_action_find(cmd) != h) {
            lookup_bad++;
        }
        if (n > 0 && cmd < prev) {
            unsorted++;
        }
        prev = cmd;
        n++;
        jappend(buf, cap, &off, "%s{\"c\":%u,\"o\":\"%s\"}",
                (n > 1) ? "," : "", (unsigned)cmd, owner ? owner : "-");
    }
    jappend(buf, cap, &off,
            "],\"verify\":{\"n\":%u,\"unsorted\":%u,\"lookup_bad\":%u,\"null_fn\":%u,\"bytes\":%u}",
            n, unsorted, lookup_bad, null_fn, (unsigned)nc_action_bytes());
    return off;
}


static size_t status_put_sys(char *buf, size_t cap)
{
    size_t off = 0;
    // 版本只有一個來源：app descriptor 的 PROJECT_VER（build 時由 git describe 注入）。
    // 唔好再硬編 "0.1.2"——否則 status／OTA／image 三方版本會唔一致。
    const esp_app_desc_t *app = esp_app_get_description();
    const char *fw_ver = (app != NULL && app->version[0] != '\0') ? app->version : "?";
    jappend(buf, cap, &off,
            "\"sys\":{\"chip\":\"%s\",\"fw\":\"%s\",\"app\":\"%02x%02x%02x%02x\",\"heap\":%u,\"up_s\":%lld,"
            "\"idf\":\"%s\",\"cid\":%u,\"ndec\":%d,"
            // 三種 heap 分開報：內部 / DMA 用 / PSRAM。冇呢三個數字，
            // 「搬去 PSRAM 到底有冇用」只能靠估。
            "\"h_int\":%u,\"h_dma\":%u,\"h_ps\":%u,\"rep_ps\":%d,\"rst\":%d}",
            CONFIG_IDF_TARGET,
            fw_ver,
            (unsigned)esp_app_get_description()->app_elf_sha256[0],
            (unsigned)esp_app_get_description()->app_elf_sha256[1],
            (unsigned)esp_app_get_description()->app_elf_sha256[2],
            (unsigned)esp_app_get_description()->app_elf_sha256[3],
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
            (long long)(esp_timer_get_time() / 1000000),
            esp_get_idf_version(), (unsigned)s_cid, s_ndec,
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
            (s_decoder[0] != NULL && nc4_decoder_reply_buf(s_decoder[0]) != NULL &&
             esp_ptr_external_ram(nc4_decoder_reply_buf(s_decoder[0]))) ? 1 : 0,
            (int)esp_reset_reason());
    return off;
}

// 靜態／動態分開報（2026-11-27）：`.bss`＋`.data` 係**開機前就定死**的靜態量，
// plan 的 carve 才係「按 cfg／掃描量度」申請的動態量。用 linker symbol 量，唔靠估算。
extern char _bss_start, _bss_end, _data_start, _data_end;

static size_t status_put_mem(char *buf, size_t cap)
{
    size_t off = 0;
    const size_t bss = (size_t)(&_bss_end - &_bss_start);
    const size_t data = (size_t)(&_data_end - &_data_start);
    jappend(buf, cap, &off, "\"mem\":{\"static\":{\"bss\":%u,\"data\":%u,\"total\":%u},\"plan\":",
            (unsigned)bss, (unsigned)data, (unsigned)(bss + data));
    jchain(buf, cap, &off, nc_plan_json);
    jappend(buf, cap, &off, ",\"hub\":");
    jchain(buf, cap, &off, nc_hub_registry_json);
    // 統一緩衝（nc_buf）：格數／位置／off·len／換手 gén／四方向 copy 帳。
    // 設計見 docs/03_notes/buffers.md；用法模式見 buffer-patterns.md。
    jappend(buf, cap, &off, ",\"buf\":");
    jchain(buf, cap, &off, nc_buf_json);
    jappend(buf, cap, &off, "}");
    return off;
}

static size_t status_put_provides(char *buf, size_t cap)
{
    size_t off = 0;
    jappend(buf, cap, &off, "\"provides\":");
    jchain(buf, cap, &off, nc_provide_list_json);
    return off;
}

// nc_wifi_json 只回物件本體（模組不認得 STATUS 的 key），外層要補 "wifi": 前綴。
// 以前直接 status_add(nc_wifi_json) → 出咗 `...],{"compiled":0,...}` 呢個無 key 的成員，
// 整份 STATUS 即刻變成非法 JSON。
static size_t status_put_wifi(char *buf, size_t cap)
{
    size_t off = 0;
    jappend(buf, cap, &off, "\"wifi\":");
    jchain(buf, cap, &off, nc_wifi_json);
    return off;
}

// bus 統計（S3／P4 都要；WS／UDP 只有 P4 有）
static size_t status_put_net(char *buf, size_t cap)
{
    size_t off = 0;
    jappend(buf, cap, &off, "\"net\":{\"bus\":");
    jchain(buf, cap, &off, nc4_bus_stats_json);
    // 出口（轉寄）統計：frames = 成功交出的幀、drops = 目的通道拒收／短送。
    // 轉寄的資料來源 handler 返回後就失效，所以 drops 只可以記錄，唔可以重試。
    jappend(buf, cap, &off, ",\"links\":");
    jchain(buf, cap, &off, nc4_link_json);
    jappend(buf, cap, &off, ",\"fwd\":");
    jchain(buf, cap, &off, nc4_fwd_json);
#if NC_HAS_ETH
    jappend(buf, cap, &off, ",\"ws\":");
    jchain(buf, cap, &off, nc4_ws_json);
    jappend(buf, cap, &off, ",\"udp\":");
    jchain(buf, cap, &off, nc4_udp_json);
#endif
    jappend(buf, cap, &off, "}");
    return off;
}

// 任務表（含每個 loop 的核心、量測）。"task" / "modules" / "svc" 都是舊名，照樣接受。
static size_t status_put_tasks(char *buf, size_t cap)
{
    size_t off = 0;
    jappend(buf, cap, &off, "\"tasks\":");
    jchain(buf, cap, &off, nc_task_json);
    return off;
}

static bool keys_want(const char *keys, const char *name)
{
    if (keys == NULL || keys[0] == '\0' || strcmp(keys, "all") == 0) {
        return true;
    }
    size_t n = strlen(name);
    const char *p = keys;
    while (*p) {
        while (*p == ',' || *p == ' ') p++;
        if (strncmp(p, name, n) == 0) {
            return true;
        }
        while (*p && *p != ',') p++;
    }
    return false;
}

// ── 0x1101 STATUS_GET → 0x1102 STATUS_RSP ──
// keys 語義照 mp 版：空 = 全部、"? "= 目錄、其餘逗號分隔
static size_t status_put_ncm(char *buf, size_t cap);   // 定義喺下面（自註冊區塊）
#if defined(CONFIG_NETCORE_PIXEL) && CONFIG_NETCORE_PIXEL
static size_t status_put_nce(char *buf, size_t cap);   // .nce 值流信箱（診斷）
#endif

// status 區塊的固定次序（＝分頁次序）。主機只靠 `more` 決定仲要唔要收下一幀，
// 所以次序一定要穩定：唔可以跟容量或時間變。
typedef struct {
    const char *name;
    size_t (*fn)(char *buf, size_t cap);
    // 已知可能超過一頁的 block（實測上限）。大過 cap 就**唔叫 fn**，
    // 直接回 block_too_big —— 唔係省時間，係防止 fn 寫爆 frame（會令後面的頁消失）。
    uint16_t known_max;
} status_block_t;

// 放唔落一頁的 block：告訴主機要用哪條專用指令（唔好只講「太大」）。
static const char *status_hint(const char *key)
{
    if (key == NULL) {
        return NULL;
    }
    if (strcmp(key, "tasks") == 0) {
        return "0x1005";
    }
    if (strcmp(key, "cmds") == 0) {
        return "nc4.py raw 0x1101 可分批；或用專用指令";
    }
    return NULL;
}

// 顯示（TFT＋LVGL）：NC_TFT／NC_LVGL 建置才有；main.c 唔 include UI/driver 標頭，
// 用 weak symbol 由 component 自己填 JSON（冇就回 en=0）。
__attribute__((weak)) size_t nc_display_status_json(char *buf, size_t cap);
__attribute__((weak)) size_t nc_display_pages_json(char *buf, size_t cap);
__attribute__((weak)) size_t nc_clock_json(char *buf, size_t cap);

static size_t status_put_clock(char *buf, size_t cap)
{
    if (nc_clock_json != NULL) {
        return nc_clock_json(buf, cap);
    }
    const int n = snprintf(buf, cap, "\"clock\":{\"en\":0}");
    return (n > 0) ? (size_t)n : 0;
}

static size_t status_put_pages(char *buf, size_t cap)
{
    if (nc_display_pages_json != NULL) {
        return nc_display_pages_json(buf, cap);
    }
    const int n = snprintf(buf, cap, "\"pages\":{\"en\":0}");
    return (n > 0) ? (size_t)n : 0;
}

static size_t status_put_display(char *buf, size_t cap)
{
    if (nc_display_status_json != NULL) {
        return nc_display_status_json(buf, cap);
    }
    const int n = snprintf(buf, cap, "\"display\":{\"en\":0}");
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}

static size_t status_put_cache(char *buf, size_t cap)
{
    return nc_cache_tbl_status_json(buf, cap);
}

static const status_block_t k_status_blocks[] = {
    { "sys", status_put_sys, 0 },
    { "storage", status_put_storage, 0 },
    { "cfg", status_put_cfg, 0 },
    { "cache", status_put_cache, 0 },
    { "log", status_put_log, 0 },
#if CONFIG_FREERTOS_USE_TRACE_FACILITY
    { "rt", status_put_rt, 0 },
#endif
    { "mem", status_put_mem, 1700 },
    { "provides", status_put_provides, 0 },
    { "tasks", status_put_tasks, 3200 },
    { "wifi", status_put_wifi, 0 },
    { "cmds", status_put_cmds, 5000 },
    { "net", status_put_net, 0 },
    { "display", status_put_display, 0 },
    { "pages", status_put_pages, 0 },
    { "clock", status_put_clock, 0 },
#if defined(CONFIG_NETCORE_PIXEL) && CONFIG_NETCORE_PIXEL
    { "nce", status_put_nce, 0 },      // .nce 值流信箱：pub 次數＋bytes
#endif
    { "ncm", status_put_ncm, 0 },      // 自註冊區塊（test-only）排最後，頁界穩定
};
#define NC_STATUS_BLOCKS (sizeof(k_status_blocks) / sizeof(k_status_blocks[0]))

// 元件自註冊的區塊（目前只有 ncm，test-only）。值由 nc_status 取，
// main 唔需要識佢係邊個 —— 冇註冊就寫 {}（合法性優先）。
#if defined(CONFIG_NETCORE_PIXEL) && CONFIG_NETCORE_PIXEL
// ⚠ 唯讀 32-bit 計數，**唔 copy payload**：nce 係「單 writer（ncm 模組任務）／
// 單 reader（pixel effect 任務）」雙緩衝契約；status 喺 decode 任務讀，如果又
// copy 一份就變第二個 reader（跨核競態）。要睇值用 pixel 自己嘅診斷。
static size_t status_put_nce(char *buf, size_t cap)
{
    const int k = snprintf(buf, cap, "\"nce\":{\"pub\":%u,\"px\":%u}",
                           (unsigned)nc_px_nce_seq(), (unsigned)nc_px_nce_bytes());
    return (k > 0) ? (size_t)k : 0;
}
#endif

static size_t status_put_ncm(char *buf, size_t cap)
{
    // ⚠ 契約：每個 status_put_* **自己寫 "key":**（jchain 只接字串，唔補 key）。
    // 之前只回 "{}" → 整頁變成 {{}}（非法 JSON）。
    const int k = snprintf(buf, cap, "\"ncm\":");
    if (k < 0 || (size_t)k >= cap) {
        return 0;
    }
    const size_t room = cap - (size_t)k;
    const size_t n = nc_status_value("ncm", buf + k, room);
    // 防禦：provider 回的長度一定要 < room（唔可以等於／超過），否則整頁會爆界、
    // 之後的 jappend 會踩到 frame 外面 → 主機一頁都收唔到（真機 sys,ncm 就係咁）。
    if (n > 0 && n < room) {
        buf[k + n] = '\0';
        return (size_t)k + n;
    }
    const int e = snprintf(buf + k, room, "{}");
    return (e > 0 && (size_t)e < room) ? ((size_t)k + (size_t)e) : 0;
}

static bool status_block_wanted(const status_block_t *b, const char *keys)
{
    return keys_want(keys, b->name) ||
           (strcmp(b->name, "tasks") == 0 && keys_want(keys, "task"));
}

static void on_status_get(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    // keys 是 str_u16len：2B 長度 + 內容
    char keys[64] = {0};
    if (f->len >= 2) {
        uint16_t klen = (uint16_t)(f->data[0] | (f->data[1] << 8));
        if (klen < sizeof(keys) && 2 + klen <= f->len) {
            memcpy(keys, f->data + 2, klen);
        }
    }

    if (strcmp(keys, "?") == 0) {
        // 目錄由 k_status_blocks 即時砌（包 cache／display／pages／clock／nce 等
        // 條件 block）——唔好再手抄一份：2026-12-14 加 cache 就係手抄漏咗。
        char list[256] = {0};
        size_t lo = 0;
        bool first = true;
        for (size_t i = 0; i < NC_STATUS_BLOCKS; i++) {
            const int w = snprintf(list + lo, sizeof(list) - lo, "%s\"%s\"",
                                   first ? "" : ",", k_status_blocks[i].name);
            if (w <= 0 || (size_t)w >= sizeof(list) - lo) {
                break;
            }
            lo += (size_t)w;
            first = false;
        }
        char out[320];
        const int n = snprintf(out, sizeof(out), "{\"keys\":[%s]}", list);
        if (n > 0 && (size_t)n < sizeof(out)) {
            reply_json(ctx, NC4_CMD_STATUS_RSP, out);
        } else {
            reply_json(ctx, NC4_CMD_STATUS_RSP, "{\"keys\":[]}");
        }
        return;
    }

    // 尾段 3 B：more(u8) ＋ timeout_ms(u16 LE)。JSON **永遠唔准食到佢**
    // （協議見 docs/03_notes/reply-paging.md；schema 在 mp_Net-Core/slave/schema/status.json）。
    const size_t cap = NC4_REPLY_JSON_MAX + 1 - 3;

    // 由便宜排到貴：真係放唔落的時候，至少前面幾項係完整嘅。
    // （全部 key 加埋大約 5.8 KB，一個 2.6 KB 的幀一定裝唔落 —— 所以「空 keys」係
    //   「盡量裝」，唔係「保證全部」。要齊就分批問。）
    // 分頁：一頁一個 key，逐幀送出（裝置推）。more=1 = 仲有下一幀，
    // 主機唔使問、只係繼續收。timeout_ms 暫 0（burst：下一幀已經喺路上）。
    size_t wanted = 0;
    for (size_t i = 0; i < NC_STATUS_BLOCKS; i++) {
        if (status_block_wanted(&k_status_blocks[i], keys)) {
            wanted++;
        }
    }
    if (wanted == 0) {
        reply_json(ctx, NC4_CMD_STATUS_RSP, "{}");
        return;
    }
    size_t sent = 0;
    for (size_t i = 0; i < NC_STATUS_BLOCKS; i++) {
        if (!status_block_wanted(&k_status_blocks[i], keys)) {
            continue;
        }
        sent++;
        nc4_reply_t rr;
        char *j = reply_open(&rr, ctx, NC4_CMD_STATUS_RSP);
        if (j == NULL) {
            return;
        }
        size_t o = 0;
        bool f1 = true;
        jappend(j, cap, &o, "{");
        if (k_status_blocks[i].known_max != 0 && k_status_blocks[i].known_max > cap - 32) {
            // 已知放唔落：唔叫 fn（佢可能寫爆 frame）；明示、但仍然繼續下一頁。
            const char *hint = status_hint(k_status_blocks[i].name);
            if (hint != NULL) {
                jappend(j, cap, &o,
                        "\"err\":\"block_too_big\",\"key\":\"%s\",\"hint\":\"%s\"",
                        k_status_blocks[i].name, hint);
            } else {
                jappend(j, cap, &o, "\"err\":\"block_too_big\",\"key\":\"%s\"",
                        k_status_blocks[i].name);
            }
            // 唔喺度收尾：下面統一的 else 會補 "}"（重複會變 extra data）。
        } else {
            status_add(j, cap, &o, &f1, k_status_blocks[i].fn);
        }
        if (o >= cap - 1) {
            // 單一 block 自己就爆（例如 cmds 4.9 KB）：**唔可以 return**，
            // 否則後面所有 key（net／ncm）永遠收唔到。回一個合法錯誤頁，
            // 但仍然保留 more（仲有下一頁）。
            o = 0;
            const char *hint2 = status_hint(k_status_blocks[i].name);
            if (hint2 != NULL) {
                jappend(j, cap, &o,
                        "{\"err\":\"block_too_big\",\"key\":\"%s\",\"hint\":\"%s\"}",
                        k_status_blocks[i].name, hint2);
            } else {
                jappend(j, cap, &o, "{\"err\":\"block_too_big\",\"key\":\"%s\"}",
                        k_status_blocks[i].name);
            }
        } else {
            jappend(j, cap, &o, "}");
        }
        // 逐頁送；TX 滿就讓一讓（vTaskDelay(1)）再試。
        // timeout_ms 報 10 ms：主機見到 more=1 就等呢個時間再收。
        const uint8_t more = (sent < wanted) ? 1 : 0;
        // 主機會一直等「下一頁」或者「冇了」。所以**唔用重試次數**（魔法數字）：
        // 一直重試到 link 接受為止（本地 link，正常幾 ms 就排空），上限用**時間**
        // 而唔係次數。真係送唔出 → 一定要補一頁 more=0 講清楚，唔可以無聲消失。
        esp_err_t serr = reply_send_tail(&rr, o, more, 10);
        const int64_t t_begin = esp_timer_get_time();
        while (serr != ESP_OK && (esp_timer_get_time() - t_begin) < 2000000) {
            vTaskDelay(1);
            serr = reply_send_tail(&rr, o, more, 10);
        }
        if (serr != ESP_OK) {
            ESP_LOGW(TAG, "status：第 %u 頁送唔出（%s）→ 補一頁 more=0 收尾",
                     (unsigned)sent, esp_err_to_name(serr));
            nc4_reply_t ra;
            char *ja = reply_open(&ra, ctx, NC4_CMD_STATUS_RSP);
            if (ja != NULL) {
                size_t oa = 0;
                jappend(ja, cap, &oa, "{\"err\":\"paging_abort\"}");
                (void)reply_send_tail(&ra, oa, 0, 0);
            }
            return;
        }
    }
}


static void on_sys_task_query(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    // 緊湊清單（name/level/affinity/started/loops），保證合法 JSON。
    // 以前用 768 B 裝完整逐 loop JSON → 一定截斷成無效 JSON。
    char json[1024];
    nc_task_list_json(json, sizeof(json));
    reply_json(ctx, NC4_CMD_SYS_TASK_RSP, json);
}

// 0x1105 MEM_QUERY → 0x1106 MEM_RSP（plan + buf 一起回）

// ── 身份：cid（自己的 2B 協議位址）+ master_cid（上級）──

static uint16_t derive_cid_from_mac(void)
{
    uint8_t mac[6] = {0};
    if (esp_efuse_mac_get_default(mac) != ESP_OK) {
        return NC4_ADDR_BROADCAST;
    }
    return (uint16_t)((mac[4] << 8) | mac[5]);
}

// NVS 只初始化一次；而且必須在「讀任何設定」之前
// （踩過：load_net_tuning 比 node_identity_init 早跑，nvs_open 一定失敗 →
//  0xF00A 寫的 rx_split 從來沒有在開機時生效過）
static void nvs_boot_init(void)
{
    static bool done;
    if (done) {
        return;
    }
    done = true;
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS 初始化失敗: %s", esp_err_to_name(err));
    }
}

static void node_identity_init(void)
{
    nvs_boot_init();

    // cID 的真相在 config/system.json（已由 nc_cfg_boot 型別化）：
    //   有值 → 用使用者的；空的 → 用 MAC 末 2 bytes 推導，並寫回 config。
    // 寫回是允許的（FW_FILL 規則）：用戶睇唔到 MAC，冇辦法自己填這個值。
    uint16_t cid = NC4_ADDR_BROADCAST;
    bool present = false;

    const nc_system_cfg_t *sys = nc_cfg_system();
    if (sys != NULL && sys->cid[0] != '\0') {
        char *endp = NULL;
        const unsigned long x = strtoul(sys->cid, &endp, 16);
        if (endp != NULL && *endp == '\0' && x <= 0xFFFF) {
            cid = (uint16_t)x;
            present = true;
        } else {
            ESP_LOGW(TAG, "cID \"%s\" 不是 4 位 hex → 改由 MAC 推導", sys->cid);
        }
    }

    if (!present) {
        cid = derive_cid_from_mac();
        char hex[8];
        snprintf(hex, sizeof(hex), "%04X", (unsigned)cid);
        nc_cfg_set_string("system", "cID", hex);   // 寫回失敗不影響這次的值
    }

    // master_cid 是「我跟誰」，不是「我是誰」→ 仍然放 NVS
    uint16_t master = NC4_ADDR_BROADCAST;
    nvs_handle_t h = 0;
    if (nvs_open("node", NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_get_u16(h, "master_cid", &master) != ESP_OK) {
            master = NC4_ADDR_BROADCAST;
            nvs_set_u16(h, "master_cid", master);
            nvs_commit(h);
        }
        nvs_close(h);
    }

    s_cid = cid;
    s_master_cid = master;
    // decoder 喺 B06 才建立 → 這裡只記住身份；套用喺 ph_declare（建立之後）。
    // 以前喺這裡呼叫 decoders_set_identity()：s_decoder[] 全部係 NULL，
    // 等於冇做 —— decoder 一生都用 0xFFFF，單播到本機 cid 的幀會被丟。
    ESP_LOGI(TAG, "cid=0x%04X（config） master_cid=0x%04X（NVS，B06 套到 decoder）",
             cid, master);
}

static void on_set_master(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 2) {
        return;
    }
    const uint16_t master = (uint16_t)(f->data[0] | (f->data[1] << 8));

    nvs_handle_t h = 0;
    if (nvs_open("node", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u16(h, "master_cid", master);
        nvs_commit(h);
        nvs_close(h);
    }
    decoders_set_master(master);     // 兩個核的回覆位址必須一致
    ESP_LOGW(TAG, "[%s] SET_MASTER → 0x%04X（之後回覆都填它）", ctx->source, master);
}


// nc4_link 的出口簽名帶 arg；driver 那支唔需要 → 薄轉接
static int nc_uart_link_adapter(void *arg, const uint8_t *frame, size_t len)
{
    (void)arg;
    return nc_uart_drv_write(frame, len);
}

// bus 的 driver 初始化：只會在 UART bus 所屬的那個核上跑（owner_init）。
static esp_err_t uart_owner_init(void *arg)
{
    (void)arg;
    const nc_hardware_cfg_t *hw = nc_cfg_hardware();
    const nc_uart_cfg_t *u = NULL;
    if (hw != NULL) {
        for (uint8_t i = 0; i < hw->n_uart; i++) {
            if (hw->uart[i].enable) {
                u = &hw->uart[i];
                break;
            }
        }
    }

    int port;
    int tx;
    int rx;
    int en = -1;
    uint32_t baud;
    int rx_ring;
    int tx_ring;
    uint16_t settle = 1;
    if (u != NULL) {
        port = u->id;
        tx = u->tx;
        rx = u->rx;
        en = u->en;
        baud = u->baud;
        rx_ring = (int)u->rxbuf;
        tx_ring = (int)u->txbuf;
        settle = u->en_settle_ms;
        ESP_LOGW(TAG, "UART：由 hardware.json 啟用（port %d TX %d RX %d DE %d）",
                 port, tx, rx, en);
    } else {
#ifdef NC_ENABLE_TESTS
        // 測試映像保留舊的 7/8 迴路；正式映像不再硬編碼腳位。
        port = UART_TEST_PORT;
        tx = UART_TEST_TX_PIN;
        rx = UART_TEST_RX_PIN;
        baud = UART_TEST_DEF_BAUD;
        rx_ring = UART_TEST_RX_BUF;
        tx_ring = UART_TEST_TX_BUF;
#else
        ESP_LOGW(TAG, "UART：hardware.json 沒有 enabled 的 UART → 不安裝");
        return ESP_ERR_NOT_SUPPORTED;
#endif
    }

    // GPIO7 = SD 的 CLK。UART 一旦搶走腳位，SD 交易會以 0x107 失敗，
    // 而症狀完全不像腳位問題；所以這裡先擋。
    const nc_sdio_cfg_t *e = sd_hw();
    if (e != NULL) {
        const bool clash = (e->clk == tx) || (e->clk == rx) ||
                           (e->cmd == tx) || (e->cmd == rx) ||
                           (e->clk == en) || (e->cmd == en);
        if (clash) {
            ESP_LOGE(TAG, "UART 唔啟動：TX=%d RX=%d DE=%d 同 SD clk/cmd 衝突",
                     tx, rx, en);
            return ESP_ERR_INVALID_STATE;
        }
    }
    const nc_uart_drv_cfg_t ucfg = {
        .port = port, .tx_pin = tx, .rx_pin = rx,
        .rx_ring = rx_ring, .tx_ring = tx_ring,
        .en_pin = en, .en_settle_ms = settle,
        .loopback = (u != NULL) ? u->loopback : false,
        .open_drain = (u != NULL) ? u->open_drain : false,
        .invert_tx = (u != NULL) ? u->invert_tx : false,
        .invert_rx = (u != NULL) ? u->invert_rx : false,
    };
    if (ucfg.open_drain) {
        ESP_LOGW(TAG, "UART：單線半雙工（open-drain，TX=%d RX=%d%s）", tx, rx,
                 (tx == rx) ? "，同一支腳" : "");
    }
    if (ucfg.invert_tx || ucfg.invert_rx) {
        ESP_LOGW(TAG, "UART：反相（invert_tx=%d invert_rx=%d；MOSFET 單線驅動）",
                 ucfg.invert_tx ? 1 : 0, ucfg.invert_rx ? 1 : 0);
    }
    return nc_uart_drv_install(&ucfg, baud);
}

// ── USB 的 rx 預設（OTG CDC 與 USB-Serial-JTAG 共用同一個語義）────────
// 4,128 = 容得落 FILE_CHUNK 最大幀，而且係 32 對齊的貼身值：
//   9（NC4 header）+ 6（chunk 子標頭）+ 4,096（data）+ 4（CRC）= 4,115 B → 4,128。
// （OTA 的子標頭是 4 B → 4,113；FILE 的比較大，所以取 4,115 做下限。）
// 兩種 transport 用同一個數字，主機才不用分「這塊板是 OTG 還是 JTAG」。
#define USB_RX_REGION_DEF  NC_CFG_USB_RX_REGION
// 安全上限只係協議層的理智檢查（一個幀唔可能大過 NC4_MAX_FRAME），唔係政策。
#define USB_RX_REGION_CEIL NC4_MAX_FRAME

// 一種夾、兩種 transport 共用。以前只有 CDC 走這裡，JTAG 直接吃 config ——
// 一份寫錯的 system.json 可以在 C3（無 PSRAM）上一次要 8.3 KB 內部 RAM。
static size_t usb_region(size_t want)
{
    if (want == 0) {
        return USB_RX_REGION_DEF;
    }
    if (want > USB_RX_REGION_CEIL) {
        ESP_LOGW(TAG, "USB rx.region %u 超過協議上限 → 夾到 %u",
                 (unsigned)want, (unsigned)USB_RX_REGION_CEIL);
        return USB_RX_REGION_CEIL;
    }
    return want;
}

#if NC_HAS_USB
static int cdc_read(void *arg, uint8_t *buf, size_t cap)
{
    (void)arg;
    size_t n = 0;
    if (tinyusb_cdcacm_read(TINYUSB_CDC_ACM_0, buf, cap, &n) != ESP_OK) {
        return -1;
    }
    return (int)n;
}

// CDC 的 rx 參數：唔需要寫入 config —— 已經量測好，直接做 code 預設。
// （定義搬到 `usb_region()` 旁邊：OTG 與 JTAG 共用同一個 4,192。）
// config 仍然可以覆寫（links[].cfg.rx.region 等），但正常情況唔應該寫。

// ── CDC 接收任務（receiver）：一條總線一條 task ──
// decode 唔再親自讀 CDC（PULL 嘅 10 ms 輪詢，實測 RTT = 10.0 ms）。
// 呢條 task 只做「讀走 → 放環」，唔做解析；解析仍然由 decode 嘅 parser 做。
//
// 喚醒：TinyUSB 嘅 CDC_EVENT_RX callback（喺 TinyUSB task 內、同核）→ xTaskNotifyGive。
// 安全網：ulTaskNotifyTake 帶 2 tick 超時 —— 就算 callback 冇註冊成功，CDC 仍然會
// 每 2 ms 自己醒一次，唔會斷線（RX 一斷就冇辦法用 OTA 救返呢點很關鍵）。
#define CDC_RX_SLOT       256        // 實測每次 push 平均 68 B（USB FS 64 B 封包）⇒ 256 已有 3.7× 餘裕
#define CDC_RX_SLOTS      4          // 4 × 256 = 1 KB（實測峰值 3 格）
// ⚠️ 一定要 **低於 decode**（decode = 4）。2026-11-10 實測：producer 5 > decode 4 時，
// producer 會一路讀到冇資料才讓 decode 接手 → kick→decode 的平均喚醒延遲 478 µs、
// 最大 1.77 ms。倒過來之後 producer 只在 decode 睡著（等 kick）時才跑。
// 用保留區常數（見 nc_prio.h）：producer 一定要低過 decode。
#define CDC_RX_TASK_PRIO  NC_PRIO_PRODUCER
#define CDC_RX_TASK_STACK 1280       // 實測 844 B（4 KB 洪水下 HWM 692）；1280 留 436 B 餘裕
#define CDC_RX_WAIT_MS    2

static TaskHandle_t s_cdc_rx_task = NULL;

static void cdc_rx_notify(int itf, cdcacm_event_t *ev)
{
    (void)itf;
    (void)ev;
    const TaskHandle_t t = s_cdc_rx_task;      // 喺 TinyUSB task（task context，同核）
    if (t != NULL) {
        xTaskNotifyGive(t);
    }
}

static void cdc_rx_task(void *arg)
{
    nc4_bus_handle_t bus = (nc4_bus_handle_t)arg;
    // 每次搬一格，格大小由 bus 自己答（config 可以改 rx.slot_size，不用改這裡）
    const size_t slot = nc4_bus_slot_size(bus);

    for (;;) {
        if (ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(CDC_RX_WAIT_MS)) == 0) {
            // 超時：安全網。正常情況下面嘅 RX callback 會即刻叫醒我哋。
        }
        for (;;) {
            uint8_t *dst = nc4_bus_push_begin(bus, slot);
            if (dst == NULL) {
                break;                          // 環滿：等 decode 排空
            }
            size_t off = 0;
            while (off < slot) {
                const int n = cdc_read(NULL, dst + off, slot - off);
                if (n <= 0) {
                    break;
                }
                off += (size_t)n;
            }
            if (off == 0) {
                nc4_bus_push_abort(bus);
                break;
            }
            nc4_bus_push_commit(bus, off);
            nc4_bus_kick(bus);                  // 同核 notify decode
        }
    }
}
#endif   // !CONFIG_IDF_TARGET_ESP32P4

// ── 資源宣告（模組在宣告期寫「我要多少」，main 不介入）──
// 收/解是否分核（NVS: net/rx_split, net/rx_core；預設 0 / 1）
#if NC_HAS_ETH
// 只有 P4 有 ETH；S3 上呢兩個永遠冇人讀，唔 guard 就會 -Wunused-variable
static bool s_eth_ok;              // 硬體/驅動真的起來了才宣告網路資源
#endif
static void load_net_tuning(void)
{
    // 核心歸屬只有一個來源：router（system.json 的 routes[].out）。
    // 以前呢度有 rx_split / rx_core 兩個 NVS 旋鈕，正好同 router 打架 → 已刪。
    nvs_handle_t h;
    if (nvs_open("net", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint8_t v = 1;
    if (nvs_get_u8(h, "frame_align", &v) == ESP_OK) {
        s_frame_align = (v != 0);
    }
    nvs_close(h);
    ESP_LOGW(TAG, "net tuning: frame_align=%d（NVS）", s_frame_align ? 1 : 0);
}

static void *s_nc4_rx_region;
static size_t s_nc4_rx_bytes;
static nc_buf_t *s_usb_rx_buf;      // usb.rx（STREAM，管理器建立；唔分 CDC／USJ）
static nc_buf_t *s_uart_rx_buf;     // uart.rx
static void *s_uart_rx_region;
// UART 的 line 名：B03 由 config 的 kind=uart 查出。name 可以由 kind+index 生成，
// 所以 code 唔可以再寫死 "UART"；用戶改 name 之後，router／bus／forward 全部跟同一個名。
static const char *s_uart_name;

// UART 的所有 TX（轉寄＋本機回覆）都經同一條 link 路徑：
//   · echo 表自然覆蓋「所有 TX」，唔使為回覆加 special case；
//   · 半雙工線的 TX／echo 有 link 鎖，唔會兩個 core 同時寫／race。
// driver 仍然只做 byte 層；link 的 write 係 nc_uart_link_adapter。
static esp_err_t uart_link_send_bus(void *arg, const uint8_t *frame, size_t len)
{
    // 每條 UART bus 帶自己的 link 名（arg），唔用單一 global：
    // S3 有多個 UART，reply 一定要經返「呢條 bus 自己的 ID」。
    const char *name = (const char *)arg;
    if (name == NULL || name[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }
    return nc4_link_send(name, frame, len);
}

#if NC_HAS_ETH
// TCP line 名同理：router_defaults() 唔可以再寫死 "TCP"。
static const char *s_tcp_name;
#endif
// UART 的 producer 要延後到 decode 任務起咗之後才建立（見 app_main 的說明）。
static nc4_bus_handle_t s_uart_bus;
#if NC_HAS_ETH
static nc_buf_t *s_tcp_rx_buf;      // tcp.rx
static void *s_tcp_rx_region;      // 同上：S3 冇 TCP 通道
#endif

// ── 對外提供（provides）──
// claims[] 是「我要什麼」，provides[] 是「我給什麼」。
// 查詢端一律走 nc_provide_*；提供者 stop/detach 之後就查不到，不會拿到懸空指標。
static bool prov_nc4_rx(void **ptr, size_t *bytes)
{
    if (s_nc4_rx_region == NULL) {
        return false;
    }
    *ptr = s_nc4_rx_region;
    *bytes = s_nc4_rx_bytes;
    return true;
}

static const nc_task_provide_t s_nc4_provides[] = {
    { .name = "usb.rx", .kind = NC_PROVIDE_BUF, .desc = "USB（CDC／USJ）parser 緩衝",
      .buf = prov_nc4_rx },
    { .name = "nc4.busstats", .kind = NC_PROVIDE_JSON, .desc = "每條通道的 frames/copied",
      .json = nc4_bus_stats_json },
};

// ── link 啟用狀態：config 是唯一真相 ──
// system.json 的 nc4.links[] 每一條有 "enable"（缺省 = 1，向後相容）。
// 開機讀到之後就決定「這條線存不存在」：
//   冇登記（links[] 冇這個名字）→ **唔宣告緩衝**（0 B）、唔建立 bus、路由表跳過嗰行
//   有登記但 enable=0        → 同上
//   要中途開啟 → 改 config 再重啟（runtime 開開關關正是碎片來源）
//
// 2026-11-13 改語義：以前「links[] 冇這個名字」會當成啟用（怕 config 壞掉連通道都沒有），
// 結果用戶把 CDC／UART 從 links[] 刪掉，緩衝照樣佔住 ——「冇註冊就唔佔」是空話。
// 現在**預設**一定會砌齊 USB ＋ UART（見 nc_cfg_defaults.c），所以「查不到」
// 只可能係用戶明確寫了一份沒有這條線的 links[]：那就是「唔要」。
//
// 為什麼要喺宣告之前問：宣告就係「向 plan 要記憶體」，
// 一旦要咗就開機到 reset 都收唔返。
static bool link_enabled(const char *name)
{
    const nc_link_cfg_t *l = nc_cfg_link(name);
    if (l == NULL) {
        return false;   // 冇登記 = 唔建立
    }
    return l->enable;
}

// 核歸屬：routes[].out[] 是唯一真相。取唔到就唔建立該通道（fail-visible）。
static bool link_core(const char *line, int *out)
{
    const int c = nc4_router_core(line);
    if (c == NC4_ROUTE_NONE) {
        ESP_LOGE(TAG, "link %s：routes[] 冇指去任何 decodeN → 唔建立"
                      "（核歸屬只由 system.json 決定，code 冇 fallback）", line);
        return false;
    }
    if (out != NULL) {
        *out = c;
    }
    return true;
}

// rx 參數：直接由 struct 拿（不再逐項覆寫呼叫端的預設）。
// 回傳「config 真的寫了幾個欄位」（rx_mask 的位數），給 STATUS 的 cfg_src 用。
// 找不到這條 link 回 -2；struct 未載入回 -1。
static int link_rx(const char *name, link_rx_t *rx)
{
    if (rx == NULL) {
        return -3;
    }
    const nc_link_cfg_t *l = nc_cfg_link(name);
    if (l == NULL) {
        return -1;
    }
    rx->region = l->rx.region;
    rx->chunk = l->rx.chunk;
    rx->budget = l->rx.budget;
    rx->slots = l->rx.slots;
    rx->slot = l->rx.slot_size;

    int applied = 0;
    for (int i = 0; i < 5; i++) {
        if (l->rx_mask & (1u << i)) {
            applied++;
        }
    }
    return applied;
}

// ── 兩種 USB transport 是**不同驅動**，刻意分開（2026-11-13 定案）──
//
//   kind=cdc      TinyUSB／OTG：一個 device stack 可以同時有 CDC-ACM 與 MSC；
//                 links[].msc／usb.cdc_log 只對它有意義。
//   kind=usb_jtag USB-Serial-JTAG：原生 CDC-ACM，冇 MSC、冇第二條 endpoint；
//                 log 與 NC4 共用同一條 TX（RS 前綴由 nc_log 的 arbiter 分流）。
//
// 出廠預設由晶片表決定（**有 USJ 就用 USJ**，冇才用 OTG）；用戶改 links[] 的 kind
// 就是「換 personality」，重啟後由這裡揀 driver。兩條不會同時 init（S3 共用 PHY）。
static bool usb_nc4_available(nc_link_kind_t kind)
{
    switch (kind) {
    case NC_LINK_CDC:
#if NC_HAS_USB
        return true;
#else
        return false;
#endif
    case NC_LINK_USBJTAG:
#if CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
        return true;
#else
        return false;
#endif
    default:
        return false;
    }
}

// config 揀的那條 USB link：第一條 enable 的 USB kind。
// 同時寫兩條（P4 將來）→ 只取第一條並 warning；真正並存是 Phase 2。
static const nc_link_cfg_t *usb_nc4_link(void)
{
    const nc_system_cfg_t *sys = nc_cfg_system();
    const nc_link_cfg_t *first = NULL;
    int n = 0;
    if (sys == NULL) {
        return NULL;
    }
    for (uint8_t i = 0; i < sys->n_links; i++) {
        const nc_link_cfg_t *l = &sys->links[i];
        if ((l->kind != NC_LINK_CDC && l->kind != NC_LINK_USBJTAG) || !l->enable) {
            continue;
        }
        if (first == NULL) {
            first = l;
        }
        n++;
    }
    if (n > 1) {
        ESP_LOGW(TAG, "config 有 %d 條 USB link → 暫時只用第一條 %s（兩條並存未實作）",
                 n, first->name);
    }
    return first;
}

// 開機稽核：config 寫的 USB kind 這個 build 冇 → 明講可以用哪一條；
// 另加「link 的 msc 只對 OTG 有意義」的提醒。
static void usb_links_audit(void)
{
    const nc_system_cfg_t *sys = nc_cfg_system();
    if (sys == NULL) {
        return;
    }
    for (uint8_t i = 0; i < sys->n_links; i++) {
        const nc_link_cfg_t *l = &sys->links[i];
        if (l->kind != NC_LINK_CDC && l->kind != NC_LINK_USBJTAG) {
            continue;
        }
        if (usb_nc4_available(l->kind)) {
            continue;
        }
        ESP_LOGE(TAG, "link %s：kind=%s 在這個 build 冇實作 → 唔會建立",
                 l->name, nc_cfg_kind_name(l->kind));
        if (l->kind == NC_LINK_CDC) {
            if (s_chip != NULL && s_chip->usb_serial_jtag) {
                ESP_LOGE(TAG, "  %s 冇 OTG：USB 通道要寫 kind=usb_jtag（USJ 就是 CDC-ACM）",
                         s_chip->id);
            } else {
                ESP_LOGE(TAG, "  這顆晶片冇 USB OTG；請確認 target 與 sdkconfig");
            }
        } else if (s_chip != NULL && s_chip->usb_otg) {
            ESP_LOGE(TAG, "  %s 冇 USJ：USB 通道要寫 kind=cdc（OTG）", s_chip->id);
        } else {
            ESP_LOGE(TAG, "  這個 build 冇 USJ transport；請確認 target");
        }
    }
    // msc 只在「選了 OTG」時有意義：USJ 沒有 MSC。per-link 制（預設 0）。
    const nc_link_cfg_t *usb = usb_nc4_link();
#if CONFIG_NETCORE_USB_MSC_FORCE_OFF
    const bool want_msc = false;      // recovery：唔交碟，FAT 留返畀裝置
#else
    const bool want_msc = (usb != NULL) && (usb->msc != 0);
#endif
    if (want_msc && usb->kind != NC_LINK_CDC) {
        ESP_LOGW(TAG, "USB link msc=1 但 personality 不是 OTG（USJ 冇 MSC）→ 跳過");
    }
}

// ── config 探測：一次性，結果經 STATUS 回報（開機 log 搶唔到，因為 USB 會重列舉）──
static void cfg_probe_once(void)
{
    if (s_cfg_app_ready >= 0) {
        return;
    }
    s_cfg_app_ready = nc_store_app_ready() ? 1 : 0;
    errno = 0;
    FILE *f = fopen("/data/config/system.json", "rb");
    s_cfg_errno = (f != NULL) ? 0 : errno;
    if (f != NULL) {
        uint8_t hdr[4] = {0};
        if (fread(hdr, 1, 4, f) == 4) {
            s_cfg_hdr = ((uint32_t)hdr[0]) | ((uint32_t)hdr[1] << 8) |
                        ((uint32_t)hdr[2] << 16) | ((uint32_t)hdr[3] << 24);
        }
        fclose(f);
    }
    cfg_file_t *c = nc_cfg_open("system");
    s_cfg_open_ok = (c != NULL) ? 1 : 0;
    if (c != NULL) {
        nc_cfg_close(c);
    }
    ESP_LOGI(TAG, "cfg 探測：app_ready=%d fopen_errno=%d open_ok=%d hdr=%08x",
             s_cfg_app_ready, s_cfg_errno, s_cfg_open_ok, (unsigned)s_cfg_hdr);
}

// ── nc4：CDC 那條線的 parser 緩衝 ──
// P4 冇 USB OTG → CDC 永遠唔會建立，所以**唔宣告**（以前照宣告 8,205 B，永遠冇人用）。
// 回覆幀的名字：每核一條（plan 要的是 static 字串指標）
static const char *const k_reply_name[NC4_DECODER_SLOTS] = { "nc4.reply0", "nc4.reply1" };

static int task_nc4_declare(nc_task_res_t *out, int max)
{
    const nc_boot_ctx_t *b = nc_boot_ctx();
    int n = 0;
    // 回覆幀：每核一條（P，2,615 B）。以前係 decoder 自己 heap_caps_malloc，
    // 所以 mem.buf 見唔到它；搬進 plan 之後帳面完整（契約 C8）。
    // 個數由核數決定：單核只宣告一條（第二條永遠冇人用，C3 冇 PSRAM 更是實錢）。
    for (int i = 0; i < s_ndec && n < max; i++) {
        out[n++] = (nc_task_res_t){
            .name = k_reply_name[i], .bytes = NC4_REPLY_FRAME_MAX,
            .cls = NC_PLAN_CLS_BULK, .align = 64,
            // P5：講「一格幾大、幾多格」，由管理器建成 nc_buf 交過來
            .slot_bytes = NC4_REPLY_FRAME_MAX, .n = 1, .flags = 0,
        };
    }
    // USB 那條：模式／名字由 capability 階段（usb_resolve）寫進 ctx；
    // 它屬於哪一組由 B05 的「線 → 組」表寫進 ctx（b->usb_core）。
    // 條件：link 啟用（ctx 已選）＋ 有路由；少一個都唔佔 RAM。
    if (b->usb_link != NULL && n < max && link_enabled(b->usb_link) &&
        b->usb_core != NC4_ROUTE_NONE) {
        const nc_link_cfg_t *ul = nc_cfg_link(b->usb_link);
        const nc_link_kind_t kind = (ul != NULL) ? ul->kind : NC_LINK_CDC;
        nc_link_rx_t d;
        nc_cfg_rx_default(kind, &d);
        link_rx_t rx = { .region = d.region, .chunk = d.chunk, .budget = d.budget,
                         .slots = d.slots, .slot = d.slot_size };
        cfg_probe_once();
        s_usb_cfg_src = link_rx(b->usb_link, &rx);
        rx.region = usb_region(rx.region);
        out[n++] = (nc_task_res_t){
            // 兩種 USB 人格共用同一個 plan 名（見 docs/03_notes/buffers.md §2.3）。
            .name = "usb.rx",
            .bytes = rx.region, .cls = NC_PLAN_INTERNAL, .align = 32,
            // parser 環＝一條 STREAM 緩衝區（P5：由管理器建，bus 直接用它）
            .slot_bytes = (uint32_t)rx.region, .n = 1, .flags = NC_BUF_F_STREAM,
        };
    }
    return n;
}

static esp_err_t task_nc4_start(const nc_task_res_view_t *res, int n)
{
    const nc_boot_ctx_t *b = nc_boot_ctx();
    // 用 plan 名字取，不用 view 次序：冇宣告 / 被 shed 就係 NULL（天然嘅「冇就唔要」）
    // 回覆幀：管理器已按「格 × 格數」建好 nc_buf（P5），這裡只接管
    for (int i = 0; i < s_ndec && (size_t)i < (size_t)n; i++) {
        nc_buf_t *rb = res[i].buf;
        if (rb == NULL || s_decoder[i] == NULL) {
            // decoder 自己唔配回覆幀（見 nc4_decoder_create 的說明），所以冇 plan
            // 緩衝 = 這個 decoder 收得到指令但回唔到。正常唔會發生：資源拿不到時
            // gather_resources() 會令整個 nc4 任務不啟動。
            ESP_LOGE(TAG, "回覆幀 %s：plan 冇提供 → 這個 decoder 唔會回覆", k_reply_name[i]);
            continue;
        }
        if (nc4_decoder_set_reply(s_decoder[i], nc_buf_raw(rb, 0)) != ESP_OK) {
            ESP_LOGE(TAG, "回覆幀 %s：接管失敗 → 這個 decoder 唔會回覆", k_reply_name[i]);
        }
    }

    // usb.rx：宣告次序 = reply0、（雙核）reply1、USB 那條。
    // 「第幾個」一定要用 nc4_decoders()：單核只宣告一條回覆幀，
    // 用固定 2 會指去 usb 那條的 buffer（靜靜讀錯記憶體）。
    if (n > s_ndec) {
        s_usb_rx_buf = res[s_ndec].buf;
        s_nc4_rx_region = res[s_ndec].ptr;
    } else {
        s_usb_rx_buf = NULL;
        s_nc4_rx_region = NULL;
    }
    cfg_probe_once();          // STATUS 要的探測結果
    // parser 大小：同宣告時一樣由 link ＋ kind 預設推，兩邊不會各自硬編碼。
    s_nc4_rx_bytes = 0;
    if (s_nc4_rx_region != NULL && b->usb_link != NULL) {
        const nc_link_cfg_t *ul = nc_cfg_link(b->usb_link);
        const nc_link_kind_t kind = (ul != NULL) ? ul->kind : NC_LINK_CDC;
        nc_link_rx_t d;
        nc_cfg_rx_default(kind, &d);
        link_rx_t rx = { .region = d.region, .chunk = d.chunk, .budget = d.budget,
                         .slots = d.slots, .slot = d.slot_size };
        (void)link_rx(b->usb_link, &rx);
        s_nc4_rx_bytes = usb_region(rx.region);
        ESP_LOGI(TAG, "svc nc4: parser 緩衝 %u B（%s / kind=%s）",
                 (unsigned)s_nc4_rx_bytes, b->usb_link, nc_cfg_kind_name(kind));
    } else {
        ESP_LOGW(TAG, "svc nc4: 冇 parser 緩衝（%s 未啟用／未路由）",
                 (b->usb_link != NULL) ? b->usb_link : "usb");
    }
    return ESP_OK;
}

// ── net：UART / TCP 的 parser 緩衝（TCP 只在 P4）──
// 只宣告**真的會建立**嘅 bus；冇啟用就 0 B。
static int task_net_declare(nc_task_res_t *out, int max)
{
    int n = 0;
    // 同 CDC 一樣：enable ＋ 有路由，兩樣都有才宣告（否則 bus 唔會建立）。
    if (n < max && s_uart_name != NULL && link_enabled(s_uart_name) &&
        nc4_router_core(s_uart_name) != NC4_ROUTE_NONE) {
        link_rx_t rx = { .region = 1024 };
        link_rx(s_uart_name, &rx);
        out[n++] = (nc_task_res_t){
            .name = "uart.rx", .bytes = rx.region, .cls = NC_PLAN_INTERNAL, .align = 32,
            .slot_bytes = (uint32_t)rx.region, .n = 1, .flags = NC_BUF_F_STREAM,
        };
    }
#if NC_HAS_ETH
    // 三個條件：硬體真的起來（ETH）＋ config 有啟用（TCP）＋ **legacy TCP 路徑**
    // （net lines 接管時，每條 line 已自己配 rx；這條 tcp.rx 是舊 bus 專用，
    //  以前冇 check net_lines，令有線板白佔 16,410 B internal——2026-12-04 修）。
    if (n < max && !nc_net_lines_enabled() && s_eth_ok && s_tcp_name != NULL &&
        link_enabled(s_tcp_name) && nc4_router_core(s_tcp_name) != NC4_ROUTE_NONE) {
        link_rx_t rx = { .region = 16410 };   // 2 幀：跨讀時需要餘裕
        link_rx(s_tcp_name, &rx);
        out[n++] = (nc_task_res_t){
            .name = "tcp.rx", .bytes = rx.region, .cls = NC_PLAN_INTERNAL, .align = 32,
            .slot_bytes = (uint32_t)rx.region, .n = 1, .flags = NC_BUF_F_STREAM,
        };
    }
#endif
    return n;
}

static esp_err_t task_net_start(const nc_task_res_view_t *res, int n)
{
    (void)n;
    // 宣告次序 = uart.rx、（P4）tcp.rx
    s_uart_rx_buf = (res != NULL) ? res[0].buf : NULL;
    s_uart_rx_region = (res != NULL) ? res[0].ptr : NULL;
    // 注意：UART driver **唔在這裡裝**。bus 綁邊個核，就由嗰個核的 decode task
    // 在開 loop 之前初始化（nc4_bus_cfg_t.owner_init）。
#if NC_HAS_ETH
    s_tcp_rx_buf = (res != NULL && n > 1) ? res[1].buf : NULL;
    s_tcp_rx_region = (res != NULL && n > 1) ? res[1].ptr : NULL;
#endif
    ESP_LOGI(TAG, "svc net: parser 緩衝 uart=%s tcp=%s",
             s_uart_rx_region ? "ok" : "-",
#if NC_HAS_ETH
             s_tcp_rx_region ? "ok" : "-"
#else
             "-"
#endif
    );
    return ESP_OK;
}


// ── 任務宣告（裝配層）──
//
// 這裡是「誰存在、誰先起、誰吃什麼、誰擁有哪條指令」的唯一答案。
// 任務管理器（nc_task）負責：宣告記憶體 → 帳本檢查 → 依 level 啟動 →
// 註冊指令（帶擁有權）→ 開 loop。main 只回答「有哪些任務」。
//
// 三種 kind 的分工：
//   system  = 硬體 / driver / 通道 / ncm 載入器（固定順序、不可卸載、唔入 tasks.json）
//   normal  = 一般任務（以前的 service 就是這個；probe、hello）
//   effect  = 由 .nct / .nce 載入的任務（在 nc_mod_load 裡 attach，不在這張表）
//
// 租戶（normal / effect）的 level / affinity 由 /data/config/tasks.json 決定；
// 未設定 = (0,0) = 唔跑。核心（system）永遠照這裡的宣告跑。

// ① nc4（System L0）：CDC parser 緩衝 + 兩核的解碼任務
//
// decode0 / decode1 開唔開，由路由器答：冇線去嗰核就索性唔建立，
// 棧同 parser 緩衝由頭到尾都唔存在。呢個開關係固件宣告，
// config 改唔到（SYSTEM 任務唔讀 tasks.json，見 nc_task.c 的 load_cfg）。
//
// 4,096 而不是 6,144：兩塊最大的一直在棧上 —— 回覆幀 2,615 B 和
// SHA-256 的 2 KB 讀取緩衝 —— 現在分別歸 decoder（PSRAM）和 heap。
// 實測最差 2,876 B（FILE_QUERY + 完整 STATUS），留 1.2 KB 餘裕。
static bool nc4_want_core0(void) { return nc4_router_core_used(0); }
// 單核板連 core1 都不存在：唔止「冇線就唔開」，係根本上唔准開。
// decode1 任務只在「真的有 decoder1 而且 core1 有線」時建立：
// decoder1 建立失敗（OOM）時一樣唔建立 —— 否則會多一個永遠冇 bus 的任務。
static bool nc4_want_core1(void)
{
    return s_ndec > 1 && s_decoder[1] != NULL && nc4_router_core_used(1);
}

static const nc_task_loop_t s_nc4_loops[] = {
    { .name = "decode0", .fn = nc4_bus_task_entry, .arg = (void *)0,
      // 棧：全 handler 走遍實測 2,260 B（stack_cover）；但 FILE_SCAN 係遞歸掃目錄
      // ＋逐檔 PSA SHA-256，3,072 B 會爆（2026-11-29 真機 rst=4）。
      // 重建係 decoder 自己完成（唔另開 task）→ 棧加到 5,120 B。
      .stack = 5120, .prio = NC_PRIO_DECODE, .core = 0, .layer = 1,
      .enabled = nc4_want_core0, .watchdog = true },
    { .name = "decode1", .fn = nc4_bus_task_entry, .arg = (void *)1,
      .stack = 5120, .prio = NC_PRIO_DECODE, .core = 1, .layer = 1,
      .enabled = nc4_want_core1, .watchdog = true },
};

static const nc_task_t s_task_nc4 = {
    .name = "nc4", .kind = NC_TASK_SYSTEM, .level = 0, .order = 10,
    .declare = task_nc4_declare, .on_start = task_nc4_start,
    .loops = s_nc4_loops, .nloops = sizeof(s_nc4_loops) / sizeof(s_nc4_loops[0]),
    .provides = s_nc4_provides,
    .nprovides = sizeof(s_nc4_provides) / sizeof(s_nc4_provides[0]),
};
NC_TASK_AUTO_REG(nc4, &s_task_nc4);


// ② net（System L1）：UART / TCP 的 parser 緩衝（照實際硬體宣告）
static const nc_task_t s_task_net = {
    .name = "net", .kind = NC_TASK_SYSTEM, .level = 1, .order = 10,
    .declare = task_net_declare, .on_start = task_net_start,
};
NC_TASK_AUTO_REG(net, &s_task_net);


// ④ Action：NC4 指令（核心執行能力，不屬於任何任務）
//
// 指令是 decoder 的表；開機時註冊一次，之後 decode task 只負責收發與分派。
// 任務不擁有指令 —— 任務只是把「已經存在的執行能力」恆常化、排程化。
static void on_route_get(nc4_ctx_t *ctx, const nc4_frame_t *f);   // 定義喺下面

// ── 節點發現（搜尋掃描）：0x1002／0x100D／0x100E ──────────────────────
//
// 用家定案（2026-12-01）：FF（廣播）絕大多數情況**唔回應**，暫時只有 0x100D
// 會令節點回覆；而且回覆係「抖動後單播去 reply_cid」，唔會用 FF 回，
// 否則 N 台同一瞬間回 → 撞線／撞 air。
//
// 舊項目（mp_Net-Core）踩過嘅坑，呢度直接繼承：
//   · 身分（你是誰）≠ 方向（我聽誰）：回覆位址只作用於「這一封」，
//     **唔准為咗回 0x100E 而改 master_cid**（否則掃描 = 認主）。
//   · 非阻塞：handler 只排程（nc4_defer），由解碼迴圈到期送出。
//   · 抖動要用真隨機（esp_random）；用開機時鐘做隨機源會令同時上電的板聚集。

static uint32_t disc_fnv1a32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static void disc_fill_node(nc4_disc_node_t *n)
{
    memset(n, 0, sizeof(*n));
    n->cid = s_cid;
    // 角色：沿用本專案慣例（master.json = cid 0x0001）；其餘當 slave。
    n->role = (s_cid == 0x0001) ? NC4_DISC_ROLE_MASTER : NC4_DISC_ROLE_SLAVE;
    if (esp_read_mac(n->mac, ESP_MAC_WIFI_STA) != ESP_OK) {
        memset(n->mac, 0, sizeof(n->mac));
    }
    const esp_app_desc_t *app = esp_app_get_description();
    if (app != NULL) {
        n->fw_hash = disc_fnv1a32(app->version, strnlen(app->version, sizeof(app->version)));
        // app hash = ELF sha256 頭 4 bytes（big-endian）→ 同 status 的 app 欄位
        // 顯示順序一致（例：status app=5e1d93c4 ⇔ 呢度 0x5e1d93c4）。
        n->app_hash = ((uint32_t)app->app_elf_sha256[0] << 24) |
                      ((uint32_t)app->app_elf_sha256[1] << 16) |
                      ((uint32_t)app->app_elf_sha256[2] << 8) |
                      ((uint32_t)app->app_elf_sha256[3]);
    }
    n->up_s = (uint32_t)(esp_timer_get_time() / 1000000);
    const char *names[NC4_LINK_MAX];
    const size_t nn = nc4_link_names(names, NC4_LINK_MAX);
    for (size_t i = 0; i < nn; i++) {
        if (names[i] == NULL) {
            continue;
        }
        if (strncmp(names[i], "uart", 4) == 0) {
            n->caps |= 1u << 0;
        } else if (strcmp(names[i], "ESPNOW") == 0) {
            n->caps |= 1u << 1;
        }
    }
}

// FF 廣播回覆節流 —— 照舊項目（mp_Net-Core）：
//   · 鍵 = **問者 MAC**（唔係 bool；否則第二台遲開機嘅主控永遠收唔到）
//   · 只記最近 4 個問者；**冇時間窗**（本次開機內有效）
//   · `force=1` → 清除該問者記錄，重新自我介紹
// core 見唔到 MAC 時（UART／USB）fallback 用來源 link 名。
typedef struct {
    char key[20];
} disc_ff_t;
static disc_ff_t s_disc_ff[NC4_DISC_FF_KEEP];
static uint8_t s_disc_ff_next;

static void disc_ff_key(const nc4_ctx_t *ctx, char *out, size_t cap)
{
    uint8_t mac[6];
    if (nc4_rx_source_mac(mac)) {
        snprintf(out, cap, "%02X%02X%02X%02X%02X%02X",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        return;
    }
    snprintf(out, cap, "link:%s", (ctx != NULL && ctx->source != NULL) ? ctx->source : "?");
}

static bool disc_ff_recent(const char *key)
{
    for (size_t i = 0; i < NC4_DISC_FF_KEEP; i++) {
        if (s_disc_ff[i].key[0] != '\0' && strcmp(s_disc_ff[i].key, key) == 0) {
            return true;
        }
    }
    return false;
}

static void disc_ff_del(const char *key)
{
    for (size_t i = 0; i < NC4_DISC_FF_KEEP; i++) {
        if (s_disc_ff[i].key[0] != '\0' && strcmp(s_disc_ff[i].key, key) == 0) {
            s_disc_ff[i].key[0] = '\0';
        }
    }
}

static void disc_ff_mark(const char *key)
{
    if (disc_ff_recent(key)) {
        return;
    }
    snprintf(s_disc_ff[s_disc_ff_next % NC4_DISC_FF_KEEP].key,
             sizeof(s_disc_ff[0].key), "%s", key);
    s_disc_ff_next++;
}

// 0x1002：節點開機公告（單向、不回）
static void on_slave_announce(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    nc4_disc_node_t n;
    if (!nc4_disc_parse_announce(f->data, f->len, &n)) {
        return;
    }
    ESP_LOGI(TAG, "📣 announce @%s：cid=0x%04X role=%u fw=%08" PRIx32 " app=%08" PRIx32
             "（單向公告，唔回覆）",
             (ctx != NULL && ctx->source != NULL) ? ctx->source : "?", (unsigned)n.cid,
             (unsigned)n.role, n.fw_hash, n.app_hash);
}

// 0x100D：廣播點名。節點只在抖動窗內用 reply_cid 單播回 0x100E。
static void on_identify_req(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    nc4_disc_req_t req;
    if (!nc4_disc_parse_req(f->data, f->len, &req)) {
        return;                    // 版本唔對 → 唔回（唔好亂應）
    }
    const bool ff = (req.reply_cid == NC4_ADDR_BROADCAST) || (req.reply_cid == 0);
    char ff_key[20] = "";
    if (ff) {
        disc_ff_key(ctx, ff_key, sizeof(ff_key));
        if (req.force) {
            disc_ff_del(ff_key);       // 強制：清記錄再回
        } else if (disc_ff_recent(ff_key)) {
            return;                    // 同一個問者已經回過（舊項目預設：唔重複）
        }
        disc_ff_mark(ff_key);
    }

    nc4_disc_node_t n;
    disc_fill_node(&n);
    uint8_t payload[NC4_DISC_RSP_LEN];
    const size_t plen = nc4_disc_encode_rsp(payload, sizeof(payload), &n);
    if (plen == 0) {
        return;
    }
    uint8_t frame[NC4_HDR_LEN + NC4_DISC_RSP_LEN + NC4_CRC_LEN];
    const int total = nc4_pack_into(frame, sizeof(frame), NC4_CMD_IDENTIFY_RSP,
                                    ff ? NC4_ADDR_BROADCAST : req.reply_cid, payload, plen);
    if (total <= 0) {
        return;
    }
    if (ctx->send == NULL) {
        return;
    }
    if (req.timeout_ms == 0) {
        // 舊客戶端：唔抖動、立即回
        (void)ctx->send(ctx->send_arg, frame, (size_t)total);
        return;
    }
    // 抖動＋重試：k 個獨立隨機時刻，全部喺同一個 timeout_ms 窗內完成。
    uint16_t delays[8];
    const size_t k = nc4_disc_random_delays(req.timeout_ms, NC4_DISC_RETRY_K,
                                            nc4_defer_rand, delays);
    for (size_t i = 0; i < k; i++) {
        (void)nc4_defer_enqueue(ctx->send, ctx->send_arg, frame, (size_t)total, delays[i]);
    }
}

// 開機公告：links 都起好之後，向所有非 USB 出口廣播一次 0x1002。
// （USB 出口係 PC 工具，唔需要收到公告；只會製造雜訊。）
static void nc4_discovery_announce(void)
{
    nc4_disc_node_t n;
    disc_fill_node(&n);
    uint8_t payload[NC4_DISC_ANN_LEN];
    const size_t plen = nc4_disc_encode_announce(payload, sizeof(payload), &n);
    if (plen == 0) {
        return;
    }
    uint8_t frame[NC4_HDR_LEN + NC4_DISC_ANN_LEN + NC4_CRC_LEN];
    const int total = nc4_pack_into(frame, sizeof(frame), NC4_CMD_SLAVE_ANNOUNCE,
                                    NC4_ADDR_BROADCAST, payload, plen);
    if (total <= 0) {
        return;
    }
    const char *names[NC4_LINK_MAX];
    const size_t nn = nc4_link_names(names, NC4_LINK_MAX);
    int sent = 0;
    for (size_t i = 0; i < nn; i++) {
        if (names[i] == NULL || strncmp(names[i], "usb", 3) == 0) {
            continue;
        }
        if (nc4_link_send(names[i], frame, (size_t)total) == ESP_OK) {
            sent++;
        }
    }
    ESP_LOGI(TAG, "📣 開機公告：cid=0x%04X → %d 條 link（唔等回覆）", (unsigned)s_cid, sent);
}

// 0x100E IDENTIFY_RSP（主控側）：記 cid＋MAC，畀 remote UI scan 之後有節點清單。
static void on_identify_rsp(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)ctx;
    nc4_disc_node_t n;
    if (!nc4_disc_parse_rsp(f->data, f->len, &n)) return;
    nc4_espnow_note_identify_rsp(&n, NULL);
    ESP_LOGI(TAG, "IDENTIFY_RSP：cid=0x%04X role=%u mac=%02X:%02X:%02X:%02X:%02X:%02X",
             (unsigned)n.cid, (unsigned)n.role,
             n.mac[0], n.mac[1], n.mac[2], n.mac[3], n.mac[4], n.mac[5]);
}

typedef struct {
    uint16_t cmd;
    nc4_handler_t fn;
} core_action_t;

static const nc_action_t s_core_actions[] = {
    { NC4_CMD_REBOOT,            on_reboot,            "core" },
    { NC4_CMD_STATUS_GET,        on_status_get,        "core" },
    { NC4_CMD_ROUTE_GET,         on_route_get,         "core" },
    { NC4_CMD_SET_MASTER,        on_set_master,        "core" },
    { NC4_CMD_SYS_TASK_QUERY,    on_sys_task_query,    "core" },
    { NC4_CMD_SLAVE_ANNOUNCE,    on_slave_announce,    "core" },
    { NC4_CMD_IDENTIFY_REQ,      on_identify_req,      "core" },
    { NC4_CMD_IDENTIFY_RSP,      on_identify_rsp,      "core" },
};

// 廣播政策例外（預設 DROP）：只有呢兩條可以喺 FF 下做嘢；
// 其中 0x100D 係唯一會產生回覆嘅（handler 用 reply_cid 單播回）。
static const nc_bcast_rule_t s_core_bcast_rules[] = {
    { NC4_CMD_SLAVE_ANNOUNCE, NC_ACT_BCAST_EXEC_SILENT },
    { NC4_CMD_IDENTIFY_REQ,   NC_ACT_BCAST_REPLY },
    { NC4_CMD_IDENTIFY_RSP,   NC_ACT_BCAST_EXEC_SILENT },
};
NC_ACTION_BCAST_DEF(s_core_bcast_rules);

NC_ACTION_TABLE_DEF(s_core_action_table, "core", s_core_actions);

// 開機把三組 action 註冊進 decoder：core（上面這張）、ota（0x22xx）、file（0x2005/0x1103）。
// 沒有任務參與 —— 這就是「指令是核心、任務是表面」的實際長相。

// 測試指令要讀的 RX 診斷（住喺通道裝配層）
static uint32_t test_rx_counter(int idx)
{
    switch (idx) {
    case 0: return s_rx_resync;
    case 1: return s_rx_frames;
    case 2: return s_rx_hub_full;
    case 3: return s_rx_sel;
    case 4: return s_rx_sel_to;
    default: return 0;
    }
}
static uint64_t test_rx_fill_us(void) { return s_rx_fill_us; }
static void test_rx_reset(void)
{
    s_rx_resync = 0;
    s_rx_frames = 0;
    s_rx_hub_full = 0;
    s_rx_sel = 0;
    s_rx_sel_to = 0;
    s_rx_fill_us = 0;
}
static bool test_frame_align(void) { return s_frame_align; }
static const nc4_diag_hooks_t s_test_hooks = {
    .rx_counter = test_rx_counter,
    .rx_fill_us = test_rx_fill_us,
    .frame_align = test_frame_align,
    .reset_rx = test_rx_reset,
};

// 診斷 hooks：production 註冊，lab 測試組件經 nc4_diag 讀取。


// ── 0x1105 ROUTE_GET → 0x1106 ROUTE_RSP ──
// 查「邊條線去邊個核」。表本身在 nc4_router，開機時由 system.json 的 nc4.routes[] 填。
// 以前只有開機 log 印一次，出貨之後查唔到；現在可以隨時問。
static void on_route_get(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    nc4_reply_t r;
    char *json = reply_open(&r, ctx, NC4_CMD_ROUTE_RSP);
    const size_t n = nc4_router_json(json, NC4_REPLY_JSON_MAX + 1);
    reply_send(&r, n);
}


static void actions_init(void)
{
    // 冇清單：每張表由自己嗰個 component 的 NC_ACTION_TABLE_DEF（constructor）
    // 在 app_main 之前登記好；main 只需要叫一次 init。
    // 「有冇這條指令」＝「嗰個 component 有冇 link 進來」，唔再由 main 決定。
    const esp_err_t err = nc_action_init_all();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "指令表建立失敗：%s", esp_err_to_name(err));
        return;
    }
    nc4_diag_set_hooks(&s_test_hooks);       // 診斷 hooks（lab 組件自己讀）
    nc_ota_action_init();
    nc_file_action_init();
    ESP_LOGI(TAG, "actions：%u 條（%u B）", (unsigned)nc_action_count(),
             (unsigned)nc_action_bytes());
}

// ── 路由器：張表由邊度嚟 ──
//
// 真相在 `config/system.json` 的 `nc4.routes[]`（一列一個來源）。這裡只讀「這一列喺邊個核」：
// `out` 裡第一個 `decodeN` 就是它。冇 `decodeN`（只轉發／丟棄）→ 唔需要本地 decoder，跳過。
//
// 今日只實作 `in → decodeN` 這一段；`out` 裡的 link（轉發）同 `outbound` 未實作。
//
// 一條 link 的 **RX 解碼核同時就係它的 TX 打包核**：decode 任務收幀、解幀、回覆／打包
// 都在同一個核上做，所以 `out:["decode1"]` 一次決定兩個方向，唔需要另外寫。
// router 的名稱池：cJSON 樹喺 router_from_cfg() 結尾就會 free，
// 但 nc4_router_set() 係 caller 之後才呼叫 —— 借 cJSON 的指標會 use-after-free。
// 所以名稱先抄一份入呢個 pool；表開機只讀一次，生命週期 = 整個開機。
static char s_route_names[NC4_ROUTE_MAX][NC4_ROUTE_NAME_MAX];
// 開機印一次的路由表。放 .bss 而不是 app_main 的棧：8 列 ×（line＋core＋out）約 420 B，
// main 棧只有 3 KB，而且這份 JSON 只在開機印一次（唔需要每次進函式都佔）。
static char s_route_json[768];

// 開機一次性文字緩衝（plan JSON／任務帳本）。刻意用 static 而唔係 malloc：
// plan carve 之後再 malloc／free，會在 heap 中間留一個洞，之後任務用不同大小
// 再申請就會開始碎片化。緩衝的原則是「開機一次要齊、永不釋放」——
// 這兩行 log 也遵守同一條。兩個階段先後使用，所以共用一塊就夠。
static char s_boot_txt[900];

static int router_from_cfg(nc4_route_t *out, int max)
{
    const nc_system_cfg_t *sys = nc_cfg_system();
    if (sys == NULL || sys->n_routes == 0) {
        return 0;
    }
    int n = 0;
    for (uint8_t i = 0; i < sys->n_routes && n < max && n < NC4_ROUTE_MAX; i++) {
        const nc_route_cfg_t *row = &sys->routes[i];
        // 呢條 link 冇啟用 → 佢唔會存在，路由都唔應該令嗰個核「有嘢做」
        // `nctx`／`outbound` 係 pseudo-source（routing.md §2.1）：本機產生的幀
        // （排程／將來 UI）注入 `nctx`；config 的 links[] 唔會有它們。
        if (strcmp(row->in, "nctx") != 0 && strcmp(row->in, "outbound") != 0 &&
            !link_enabled(row->in)) {
            ESP_LOGW(TAG, "router：%s 不存在或未啟用 → 跳過呢行", row->in);
            continue;
        }
        int core = NC4_ROUTE_NONE;
        const char *outs[NC4_ROUTE_OUT_MAX];
        uint8_t n_out = 0;
        for (uint8_t k = 0; k < row->n_out; k++) {
            const char *s = row->out[k];
            const bool is_decode = (strncmp(s, "decode", 6) == 0 &&
                                    (s[6] == '0' || s[6] == '1') && s[7] == '\0');
            if (is_decode) {
                // 第一個 decodeN = 本地解碼核。第二個 decodeN（兩個核都要解）
                // 目前做唔到：一個 parser 只服務一個核 —— 警告＋忽略，唔好靜靜當真。
                //
                // 核數是硬體事實：單核板上寫 decode1 會被收斂成 decode0。
                // **名字要一齊換**，否則 nc4_router_set() 會因為
                // 「out=decode1 但 core=0」矛盾而整張表拒收（→ 一條線都冇）。
                // B03 已把 config 的 decode1 改成 decode0；這裡的 clamp 是留給
                // router_defaults／其他來源的最後防線（正常路徑上係 no-op）。
                int want_core = s[6] - '0';
                const int got_core = nc_core_clamp(want_core);
                if (got_core != want_core) {
                    s = (got_core == 0) ? "decode0" : "decode1";
                    want_core = got_core;
                }
                if (core == NC4_ROUTE_NONE) {
                    core = want_core;
                    if (n_out < NC4_ROUTE_OUT_MAX) {
                        outs[n_out++] = s;
                    }
                } else if (core != want_core) {
                    ESP_LOGW(TAG, "router：%s 的 out 指去兩個核 → 只取 decode%d，忽略 %s",
                             row->in, core, s);
                }
                continue;
            }
            // link 名 = 轉寄目的地。router 本身唔應該認識 transport，但 config 冇
            // 這條線（或它未啟用）時，這格直接忽略 —— 一個打錯的名字不應該令
            // 整張路由表被拒收／令開機停。
            const nc_link_cfg_t *ol = nc_cfg_link(s);
            if (ol == NULL || !ol->enable) {
                ESP_LOGW(TAG, "router：%s → %s 不存在或未啟用 → 忽略這格",
                         row->in, s);
                continue;
            }
            if (n_out >= NC4_ROUTE_OUT_MAX) {
                ESP_LOGW(TAG, "router：%s 的 out 超過 %d 個 → 忽略 %s",
                         row->in, NC4_ROUTE_OUT_MAX, s);
                continue;
            }
            outs[n_out++] = s;
        }
        if (core == NC4_ROUTE_NONE) {
            // `outbound` 係部機自己產生、要送去外面嘅幀 —— 佢冇 decodeN 都應該
            // 保留（「本機 → 外」唔需要本地 decoder）。core 只係 router 表的
            // 欄位，畀 nc4_bus cfg 知 producer 喺邊個核（同 nctx 一樣 = 0）：
            // outbound 的 entry 只有 link 出口，唔會叫 decoder 做嘢。
            if (strcmp(row->in, "outbound") == 0 && n_out > 0) {
                core = nc_core_clamp(0);
            } else {
                continue;   // 其他 forward-only 尚未支援，見 routing.md
            }
        }
        // 名字已喺 struct 裡面（壽命 = 程式執行期），但仍抄入 router 自己的 pool：
        // router 的介面契約是「唔借 caller 的字串」。
        const size_t nlen = strlen(row->in);
        if (nlen >= NC4_ROUTE_NAME_MAX) {
            ESP_LOGW(TAG, "router：線名太長（%u）→ 跳過", (unsigned)nlen);
            continue;
        }
        memcpy(s_route_names[n], row->in, nlen + 1);
        out[n].line = s_route_names[n];
        out[n].core = core;
        out[n].n_out = n_out;
        for (uint8_t k = 0; k < n_out; k++) {
            out[n].out[k] = outs[k];
        }
        n++;
    }
#if defined(NC_ENABLE_TESTS) && CONFIG_NETCORE_WIFI
    // 測試版：config 冇 ESPNOW 行時自動補一條，否則收到的 ESPNOW 幀冇人解。
    bool has_espnow = false;
    for (int i = 0; i < n; i++) {
        if (strcmp(out[i].line, "ESPNOW") == 0) {
            has_espnow = true;
            break;
        }
    }
    if (!has_espnow && n < max && n < NC4_ROUTE_MAX) {
        out[n].line = "ESPNOW";
        out[n].core = 0;
        out[n].n_out = 1;
        out[n].out[0] = "decode0";
        n++;
        ESP_LOGW(TAG, "router：測試版自動補 ESPNOW -> decode0");
    }
#endif
    if (n > 0) {
        ESP_LOGI(TAG, "router：由 config 讀到 %d 列", n);
    }
    return n;
}

// 預設表：照「實際探測到的硬體」決定。核心分配是這份表的職責，
// 不是編譯期的事 —— 換晶片只換 config，不改這裡的邏輯。
static int router_defaults(nc4_route_t *out, int max)
{
    const nc_boot_ctx_t *b = nc_boot_ctx();
    int n = 0;
    // USB 那條永遠有預設路由：名字由 ph_capability 決定（usb_jtag0／cdc0）。
    // 以前這裡分兩種 #if，結果「config 壞掉的 C3」連唯一那條 USB 通道都沒有 ——
    // 而這份表存在的理由正是「config 壞掉時仍然要有一條線」。
    if (b->usb_link != NULL && n < max) {
        out[n++] = (nc4_route_t){ .line = b->usb_link, .core = 0 };
    }
#if NC_HAS_ETH
    // 有乙太網：TCP 走 core0。雙核時 UART 擺 core1，單核時全部 core0。
    if (s_eth_ok) {
        if (s_tcp_name != NULL && n < max) {
            out[n++] = (nc4_route_t){ .line = s_tcp_name, .core = 0 };
        }
        if (s_uart_name != NULL && n < max) {
            out[n++] = (nc4_route_t){ .line = s_uart_name, .core = NC_ROUTE_CORE1 };
        }
    } else
#endif
    {
        // 冇乙太網（或冇 ETH）：core0 閒置，UART 搬去 core0；core1 索性唔開，
        // 省一個 6 KB 棧同一個 parser 緩衝。單核晶片（C3）永遠走這裡。
        if (s_uart_name != NULL && n < max) {
            out[n++] = (nc4_route_t){ .line = s_uart_name, .core = 0 };
        }
    }
    return n;
}

// RX 前置過濾：parser 只分幀；半雙工回音由 link 自己認（link 擁有 echo 表）。
// 呢個 hook 係 parser 唯一入口，唔會四處漏；全雙工線 echo=0 直接 false。
static bool link_rx_filter(const char *source, const uint8_t *frame,
                           size_t len, void *arg)
{
    (void)arg;
    return nc4_link_is_echo(source, frame, len);
}

// 半雙工回音抑制：config 的 links[].echo=1 只對「真的登記了出口」的線生效。
// 由一個地方套（開機一次性、decode 任務未起），唔會四處漏。
// 有寫但通道冇建立 → 大聲講，唔好靜靜當無事（該線根本收不到，問題更大）。
static void link_apply_echo(void)
{
    const nc_system_cfg_t *sys = nc_cfg_system();
    if (sys == NULL) {
        return;
    }
    for (uint8_t i = 0; i < sys->n_links; i++) {
        const nc_link_cfg_t *l = &sys->links[i];
        if (!l->echo) {
            continue;
        }
        if (!nc4_link_has(l->name)) {
            ESP_LOGW(TAG, "link %s：config 要半雙工回音抑制，但出口未建立 → 忽略", l->name);
            continue;
        }
        const esp_err_t e = nc4_link_set_echo(l->name, true);
        ESP_LOGW(TAG, "link %s：半雙工回音抑制 %s", l->name, esp_err_to_name(e));
    }
}

// ── 本機來源 `nctx` 的 bus（2026-12-01）──────────────────────────────
// routing.md §2.1：本機產生的幀走 `nctx`（舊專案叫 `self`；`vbus` 已明確移除，
// 因為「一條總線」同 `self` 的語意重疊）。定時排程（components/tasks/schedule_task）
// 係第一個 producer：把預先 pack 好的整幀 push 入來，decodeN 當普通來源消費，
// 出口由 `{ "in": "nctx", "out": [...] }` 決定 —— 路由政策／ADDR 過濾／echo 抑制
// 全部沿用，唔會變成第二套規則。
// 冇 nctx 路由列 = 冇人路由本機幀（連 bus 都唔建，0 B）。
static nc4_bus_handle_t s_nctx_bus;
static nc4_bus_handle_t s_outbound_bus;

static nc4_bus_handle_t nctx_bus_setup(void)
{
    const int line_core = nc4_router_core("nctx");
    if (line_core == NC4_ROUTE_NONE) {
        ESP_LOGI(TAG, "本機來源 nctx：routes[] 冇 nctx 列 → 唔建立");
        return NULL;
    }
    const int core = decoder_core(nc_core_clamp(line_core));
    const nc4_bus_cfg_t cfg = {
        .name = "nctx",
        .mode = NC4_BUS_PUSH,     // producer = 排程（將來：UI／其他本機來源）
        .core = core,             // 由 routes[].out 的 decodeN 決定
        .send = NULL,             // 本機幀的回覆由 handler 經原本來源送
        .rx_ring_size = 256,      // 本機幀細（MODE_SET 18 B）；256 已經好鬆
        .rx_slots = 4,
        .max_frame = 256,
    };
    nc4_bus_handle_t h = (nc4_bus_handle_t)0;
    const esp_err_t e = nc4_bus_add(decoder_for_core(core), &cfg, &h);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "本機來源 nctx 建立失敗：%s", esp_err_to_name(e));
        return NULL;
    }
    ESP_LOGI(TAG, "本機來源 nctx：decode%d、4 槽 × 256 B", core);
    return h;
}

// 本機 → 外（routing.md §2.1）。同 nctx 分開：nctx 係「本機 → 自己」，
// outbound 先用 caller 指定的 addr（peer cid）＋ route 表嘅 link 出口。
// 以前 outbound 只有一列空 out（冇 transport）—— 而家 ESPNOW 係第一條用佢嘅線。
static nc4_bus_handle_t outbound_bus_setup(void)
{
    const int line_core = nc4_router_core("outbound");
    if (line_core == NC4_ROUTE_NONE) {
        ESP_LOGI(TAG, "本機外送 outbound：routes[] 冇 outbound 列 → 唔建立");
        return NULL;
    }
    const int core = decoder_core(nc_core_clamp(line_core));
    const nc4_bus_cfg_t cfg = {
        .name = "outbound",
        .mode = NC4_BUS_PUSH,
        .core = core,
        .send = NULL,             // 對方回覆走返佢自己的來源（ESPNOW parser）
        .rx_ring_size = 256,
        .rx_slots = 4,
        .max_frame = 256,
    };
    nc4_bus_handle_t h = (nc4_bus_handle_t)0;
    const esp_err_t e = nc4_bus_add(decoder_for_core(core), &cfg, &h);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "本機外送 outbound 建立失敗：%s", esp_err_to_name(e));
        return NULL;
    }
    ESP_LOGI(TAG, "本機外送 outbound：decode%d、4 槽 × 256 B", core);
    return h;
}

// 轉寄稽核：routes[].out 寫了 link 名，但嗰條通道今次冇建立（未啟用／硬體唔在／
// 名字打錯）→ 這一幀會靜靜咁被丟。開機一次講清楚，唔好等到「點解轉唔到」才查。
static void link_audit(void)
{
    int n_ok = 0;
    int n_bad = 0;
    for (int i = 0; i < nc4_router_count(); i++) {
        const char *line = nc4_router_line(i);
        const char *outs[NC4_ROUTE_OUT_MAX];
        const int n = nc4_router_links(line, outs, NC4_ROUTE_OUT_MAX);
        for (int k = 0; k < n; k++) {
            if (nc4_link_has(outs[k])) {
                ESP_LOGI(TAG, "轉寄：%s → %s ok", line, outs[k]);
                n_ok++;
            } else {
                ESP_LOGW(TAG, "轉寄：%s → %s 冇出口（channel 未建立）→ 忽略",
                         line, outs[k]);
                n_bad++;
            }
        }
    }
    ESP_LOGI(TAG, "轉寄：%d 條可用、%d 條冇出口（出口登記 %u 個）",
             n_ok, n_bad, (unsigned)nc4_link_count());
}

// 轉寄 staging（2026-12-01 用家定案）：開機時按路由表決定要唔要「放得落完整指令」
// 的 PSRAM TX queue。以前用最小內部 SRAM 追求速度 → 轉寄時放唔落完整幀；
// 有轉寄出口就申請 PSRAM staging（慢一點但容量足），source／destination
// 兩邊唔會互相阻塞。全部 out 都係 decodeN（冇轉寄）就完全唔申請。
static void link_apply_fwd_staging(void)
{
    const char *seen[NC4_LINK_MAX];
    int n_seen = 0;
    int n_ok = 0;
    int n_fail = 0;
    for (int i = 0; i < nc4_router_count(); i++) {
        const char *line = nc4_router_line(i);
        const int src_core = nc4_router_core(line);
        if (src_core == NC4_ROUTE_NONE) {
            continue;
        }
        const char *outs[NC4_ROUTE_OUT_MAX];
        const int n = nc4_router_links(line, outs, NC4_ROUTE_OUT_MAX);
        for (int k = 0; k < n; k++) {
            if (strncmp(outs[k], "decode", 6) == 0) {
                continue;                       // 本地解碼，唔使 staging
            }
            if (!nc4_link_has(outs[k])) {
                n_fail++;                       // link_audit() 已經講咗
                continue;
            }
            bool dup = false;
            for (int d = 0; d < n_seen; d++) {
                if (strcmp(seen[d], outs[k]) == 0) {
                    dup = true;
                    break;
                }
            }
            if (dup) {
                continue;
            }
            if (n_seen < NC4_LINK_MAX) {
                seen[n_seen++] = outs[k];
            }
            if (nc4_link_enable_txq(outs[k], src_core) == ESP_OK) {
                n_ok++;
            } else {
                n_fail++;
            }
        }
    }
    if (n_ok == 0 && n_fail == 0) {
        ESP_LOGI(TAG, "轉寄 staging：路由表冇轉寄出口 → 唔申請 PSRAM（全部本地解碼）");
    } else {
        ESP_LOGI(TAG, "轉寄 staging：%d 條 link 有 PSRAM TX queue、%d 條冇（開機按路由表決定）",
                 n_ok, n_fail);
    }
}


#if NC_HAS_ETH
// ── P4：RMII 乙太網（IP101）──
// 腳位的真相在 ports/P4/ESP32-P4-ETH/data/config/hardware.json 的 ETH 段。
// 下面四個只是「config 冇寫 ETH 段」時的內建值（hardware.json 缺檔／壞掉時仍要上得了網）；
// 有寫 ETH 段時佢們完全唔會被讀 —— 改 config 就係改行為，唔會再有第二個真相。
#define ETH_MDC_GPIO_DEFAULT     31
#define ETH_MDIO_GPIO_DEFAULT    52
#define ETH_REFCLK_GPIO_DEFAULT  50
#define ETH_PHY_ADDR_DEFAULT     1
#define TCP_SINK_PORT    5000
#define TCP_NC4_PORT     6000

// config → driver 的解析結果（一次，開機時）。
typedef struct {
    bool        enable;
    uint8_t     driver;        // nc_eth_driver_t
    int8_t      mdc;
    int8_t      mdio;
    int8_t      ref_clk;
    int8_t      spi_idx;
    int8_t      cs;
    int8_t      rst;
    int8_t      int_pin;
    int8_t      addr;
    const char *type;
    bool        from_cfg;      // true = 值來自 hardware.json
} eth_cfg_t;

static eth_cfg_t eth_cfg_resolve(void)
{
    const nc_hardware_cfg_t *hw = nc_cfg_hardware();
    if (hw != NULL && hw->eth.present) {
        return (eth_cfg_t){
            .enable  = hw->eth.enable,
            .driver  = hw->eth.driver,
            .mdc     = hw->eth.mdc,
            .mdio    = hw->eth.mdio,
            .ref_clk = hw->eth.ref_clk,
            .spi_idx = hw->eth.spi_idx,
            .cs      = hw->eth.cs,
            .rst     = hw->eth.rst,
            .int_pin = hw->eth.int_pin,
            .addr    = hw->eth.phy_addr,
            .type    = nc_cfg_phy_name(hw->eth.phy_type),
            .from_cfg = true,
        };
    }
    ESP_LOGW(TAG, "hardware.json 冇 ETH 段 → 用編譯期內建腳位（mdc=%d mdio=%d refclk=%d）",
             ETH_MDC_GPIO_DEFAULT, ETH_MDIO_GPIO_DEFAULT, ETH_REFCLK_GPIO_DEFAULT);
    return (eth_cfg_t){
        .enable  = true,
        .driver  = NC_ETH_DRIVER_RMII,
        .mdc     = ETH_MDC_GPIO_DEFAULT,
        .mdio    = ETH_MDIO_GPIO_DEFAULT,
        .ref_clk = ETH_REFCLK_GPIO_DEFAULT,
        .spi_idx = -1, .cs = -1, .rst = -1, .int_pin = -1,
        .addr    = ETH_PHY_ADDR_DEFAULT,
        .type    = "IP101",
        .from_cfg = false,
    };
}

// NC4 over TCP：一個連線 = 一條 bus
static volatile int s_tcp_nc4_fd = -1;
static nc4_bus_handle_t s_tcp_nc4_bus;
// 整幀獨佔：TCP bus 的解碼在它的核，但 routes[].out 可以令另一個核轉寄過來。
// send() 可能短送（我們再送其餘部分），兩個核交錯就會把兩幀切爛。
static SemaphoreHandle_t s_tcp_tx_lock;

// 收掉連線（唯一出口：fd 先歸零，accept task 才接得到下一條）
static void tcp_nc4_close(const char *why)
{
    const int fd = s_tcp_nc4_fd;
    if (fd < 0) {
        return;
    }
    s_tcp_nc4_fd = -1;
    close(fd);
    ESP_LOGW(TAG, "NC4/TCP 關閉連線（%s）", why);
}

static int tcp_nc4_read(void *arg, uint8_t *buf, size_t cap)
{
    (void)arg;
    const int fd = s_tcp_nc4_fd;
    if (fd < 0) {
        return 0;
    }
    int n = recv(fd, buf, cap, MSG_DONTWAIT);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;                 // 暫時沒資料：不是錯誤
        }
        // RST / 逾時等真錯誤：一定要收掉 socket。
        // 只回 -1 不收線的話，s_tcp_nc4_fd 永遠 >= 0 → accept task 卡在等它 → 再也接不到新連線。
        tcp_nc4_close("recv 錯誤");
        return 0;
    }
    if (n == 0) {                 // peer 關閉
        tcp_nc4_close("peer 關閉");
        return 0;
    }
    return n;
}

static int tcp_nc4_send(void *arg, const uint8_t *buf, size_t len)
{
    (void)arg;
    const int fd = s_tcp_nc4_fd;
    if (fd < 0) {
        return -1;
    }
    if (s_tcp_tx_lock != NULL) {
        xSemaphoreTake(s_tcp_tx_lock, portMAX_DELAY);
    }
    size_t off = 0;
    while (off < len) {
        int w = send(fd, buf + off, len - off, 0);
        if (w <= 0) {
            // 送不出去就沒有「之後」了：半截 frame 會讓對端永遠對不上，直接斷
            tcp_nc4_close("send 失敗");
            if (s_tcp_tx_lock != NULL) {
                xSemaphoreGive(s_tcp_tx_lock);
            }
            return -1;
        }
        off += (size_t)w;
    }
    if (s_tcp_tx_lock != NULL) {
        xSemaphoreGive(s_tcp_tx_lock);
    }
    return (int)len;
}

// 轉寄出口：tcp_nc4_send 已經係「整幀 send 迴圈」——資料 copy 入 socket sndbuf
// （5,760 B）就返回；塞唔落就阻塞到對端 ACK（8 KB 幀在 100 Mbps 上 ~1 ms，慢對端會更長）。
static int tcp_link_write(void *arg, const uint8_t *frame, size_t len)
{
    return tcp_nc4_send(arg, frame, len);
}

static void tcp_nc4_accept_task(void *arg)
{
    (void)arg;
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    int yes = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_port = htons(TCP_NC4_PORT),
    };
    if (bind(ls, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(ls, 2) != 0) {
        ESP_LOGE(TAG, "NC4/TCP bind 失敗");
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGW(TAG, "NC4 over TCP 在 %d 等連線", TCP_NC4_PORT);
    for (;;) {
        int c = accept(ls, NULL, NULL);
        if (c < 0) {
            vTaskDelay(10);
            continue;
        }
        if (s_tcp_nc4_fd >= 0) {       // 只服務一個連線
            close(c);
            continue;
        }
        int one = 1;
        setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        // send 不准無限等：對端不讀時，decode task 會卡在 send 裡（還握著 dispatch mutex）
        struct timeval snd_to = { .tv_sec = 1, .tv_usec = 0 };
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &snd_to, sizeof(snd_to));
        // 新連線 = 新的位元組流：上一條連線可能停在半個 frame 中間，
        // 那些殘留 bytes 會把這一條的小指令全部吞掉（看起來像「卡住」）→ 先清掉，
        // 而且要在 fd 交出去之前清（fd >= 0 之後 decode task 就會開始讀）
        nc4_bus_reset(s_tcp_nc4_bus);
        s_tcp_nc4_fd = c;
        ESP_LOGW(TAG, "NC4/TCP 連線進來（parser 已重置）");
        while (s_tcp_nc4_fd >= 0) {
            vTaskDelay(50);
        }
        // 斷線後也清一次：殘幀不跨連線，下一條從乾淨的狀態開始
        nc4_bus_reset(s_tcp_nc4_bus);
        ESP_LOGW(TAG, "NC4/TCP 連線結束");
    }
}

static void eth_event_cb(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)data;
    if (id == ETHERNET_EVENT_CONNECTED) {
        ESP_LOGW(TAG, "ETH link up");
    } else if (id == ETHERNET_EVENT_DISCONNECTED) {
        ESP_LOGW(TAG, "ETH link down");
    }
}

static void got_ip_cb(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id;
    const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
    ESP_LOGW(TAG, "ETH IP: " IPSTR "  gw: " IPSTR, IP2STR(&e->ip_info.ip),
             IP2STR(&e->ip_info.gw));
}

static esp_err_t net_eth_start(void)
{
    // 1) config 先決定「有冇 ETH」與「腳位在哪」。enable=0 就唔會建立 netif，
    //    上層見 ESP_ERR_NOT_SUPPORTED 就唔宣告 TCP 通道（見 ph_hardware）。
    const eth_cfg_t eth = eth_cfg_resolve();
    if (!eth.enable) {
        ESP_LOGW(TAG, "ETH 未啟用（hardware.json 的 ETH.enable=0）→ 唔建立 netif、唔宣告 TCP");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (eth.driver == NC_ETH_DRIVER_SPI) {
        // 兩種模式：RMII（現行）與 SPI（W5500 類）。SPI driver 未實作，
        // 但 config 已經可以寫 driver:"spi"；這裡要明確報，不可以靜靜當 RMII。
        ESP_LOGE(TAG, "ETH driver=SPI：SPI PHY 未實作（spi_list[%d] cs=%d rst=%d int=%d）→ 唔啟動；"
                 "SPI 線由 hardware.json 的 SPI.list 註冊，ETH 只 claim index",
                 eth.spi_idx, eth.cs, eth.rst, eth.int_pin);
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (eth.addr < 0) {
        ESP_LOGE(TAG, "ETH RMII phy_addr 未設定（%d）→ 唔啟動", eth.addr);
        return ESP_ERR_INVALID_ARG;
    }
    if (eth.mdc < 0 || eth.mdio < 0 || eth.ref_clk < 0) {
        // enable=1 但腳位留 -1：這是最常見的「填一半」。講清楚缺哪一條，唔好交給 driver 靜靜失敗。
        ESP_LOGE(TAG, "ETH 腳位不完整（mdc=%d mdio=%d refclk=%d）→ 唔啟動",
                 eth.mdc, eth.mdio, eth.ref_clk);
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "netif init");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "event loop");

    esp_netif_config_t ncfg = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *netif = esp_netif_new(&ncfg);
    if (netif == NULL) {
        return ESP_ERR_NO_MEM;
    }

    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_esp32_emac_config_t emac_cfg = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    emac_cfg.smi_gpio.mdc_num = eth.mdc;
    emac_cfg.smi_gpio.mdio_num = eth.mdio;
    emac_cfg.interface = EMAC_DATA_INTERFACE_RMII;
    emac_cfg.clock_config.rmii.clock_mode = EMAC_CLK_EXT_IN;
    emac_cfg.clock_config.rmii.clock_gpio = eth.ref_clk;

    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac_cfg, &mac_cfg);
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = eth.addr;
    phy_cfg.reset_gpio_num = -1;
    esp_eth_phy_t *phy = esp_eth_phy_new_generic(&phy_cfg);   // IDF 6 只留 generic 802.3 PHY
    if (mac == NULL || phy == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_eth_config_t eth_cfg = ETH_DEFAULT_CONFIG(mac, phy);
    esp_eth_handle_t handle = NULL;
    ESP_RETURN_ON_ERROR(esp_eth_driver_install(&eth_cfg, &handle), TAG, "eth install");
    ESP_RETURN_ON_ERROR(esp_netif_attach(netif, esp_eth_new_netif_glue(handle)), TAG, "glue");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID,
                                                   eth_event_cb, NULL), TAG, "eth evt");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP,
                                                   got_ip_cb, NULL), TAG, "ip evt");
    ESP_RETURN_ON_ERROR(esp_eth_start(handle), TAG, "eth start");
    ESP_LOGW(TAG, "ETH started (RMII, %s@%u, mdc=%d mdio=%d refclk=%d, 來源=%s)",
             eth.type, (unsigned)eth.addr, eth.mdc, eth.mdio, eth.ref_clk,
             eth.from_cfg ? "hardware.json" : "內建");

    // IP：預設 DHCP（esp_netif 的 DHCP client 已經在 netif 建立時啟動）。
    // 唔再在這裡寫死 10.10.1.50；static 要等 network.json 的 lan.ip 接上 typed parser。
    ESP_LOGW(TAG, "ETH IP: DHCP（預設；network.json 的 static 未實作）");
    {   // 印 link 速度，確認是 100M 還是 10M
        eth_speed_t speed = ETH_SPEED_100M;
        eth_duplex_t duplex = ETH_DUPLEX_FULL;
        esp_eth_ioctl(handle, ETH_CMD_G_SPEED, &speed);
        esp_eth_ioctl(handle, ETH_CMD_G_DUPLEX_MODE, &duplex);
        ESP_LOGW(TAG, "ETH link: %d Mbps, %s duplex", speed == ETH_SPEED_100M ? 100 : 10,
                 duplex == ETH_DUPLEX_FULL ? "full" : "half");

        // ★ 自動協商失敗會掉到 10M half（雙工不匹配 → 幾乎不通）。
        //   IP101 沒有 reset GPIO，MCU 重開不會重置 PHY，所以這裡主動重啟 autoneg。
        if (speed != ETH_SPEED_100M || duplex != ETH_DUPLEX_FULL) {
            uint32_t bmcr = 0;
            esp_eth_phy_reg_rw_data_t rw = { .reg_addr = 0, .reg_value_p = &bmcr };
            if (esp_eth_ioctl(handle, ETH_CMD_READ_PHY_REG, &rw) == ESP_OK) {
                bmcr = (bmcr & ~(1u << 8)) | (1u << 9) | (1u << 12);   // 清 power-down、啟用+重啟 autoneg
                rw.reg_value_p = &bmcr;
                if (esp_eth_ioctl(handle, ETH_CMD_WRITE_PHY_REG, &rw) == ESP_OK) {
                    ESP_LOGW(TAG, "ETH: 重啟 PHY autoneg（BMCR=0x%04x）", (unsigned)bmcr);
                    vTaskDelay(pdMS_TO_TICKS(3000));
                    speed = ETH_SPEED_100M;
                    duplex = ETH_DUPLEX_FULL;
                    esp_eth_ioctl(handle, ETH_CMD_G_SPEED, &speed);
                    esp_eth_ioctl(handle, ETH_CMD_G_DUPLEX_MODE, &duplex);
                    ESP_LOGW(TAG, "ETH link（重試後）: %d Mbps, %s duplex",
                             speed == ETH_SPEED_100M ? 100 : 10,
                             duplex == ETH_DUPLEX_FULL ? "full" : "half");
                }
            }
        }
        if (speed != ETH_SPEED_100M || duplex != ETH_DUPLEX_FULL) {
            ESP_LOGE(TAG, "ETH 鏈路不是 100M full（雙工不匹配會完全不通）");
            return ESP_ERR_INVALID_STATE;
        }
    }
    return ESP_OK;
}


#endif

// 開機階段：banner+nvs
static esp_err_t ph_boot(void)
{
    // 清掉上個 cycle 留下的 hold（否則板子會一直卡在 download mode）
    // C3／C6 這類沒有 RTC IO hold 的晶片：只有數位 gpio_hold，沒有 rtc_gpio_*。
#if CONFIG_SOC_RTCIO_HOLD_SUPPORTED
    rtc_gpio_hold_dis(BOOT_BUTTON_GPIO);
    rtc_gpio_deinit(BOOT_BUTTON_GPIO);
#endif
    gpio_hold_dis(BOOT_BUTTON_GPIO);

    // ★ NVS 要先起來：log 的開機模式（runtime/boot/debug）存在 NVS，
    //   而 log 擷取要最早開始（見下面理由），所以次序是 NVS → log → 其他。
    nvs_boot_init();

    // ★ log 擷取要最早開始：
    //   S3 的 USB-Serial-JTAG 同 OTG 共用 PHY，usb_init() 之後 JTAG 的 port 會消失，
    //   之後才裝 hook 的話，NVS／storage／config／router 這整段開機 log 都會冇。
    //   這裡只裝 hook（寫入 RAM ring）；consumer 要到 usb_init() 之後才有出口。
    (void)nc_log_capture();

    esp_chip_info_t chip;
    esp_chip_info(&chip);
    ESP_LOGI(TAG, "esp_Net-Core boot — ESP-IDF %s", esp_get_idf_version());
    ESP_LOGI(TAG, "chip: %s rev %d, %d core(s)",
             CONFIG_IDF_TARGET, chip.revision, chip.cores);
#if CONFIG_SPIRAM
    ESP_LOGW(TAG, "PSRAM: %u MB", (unsigned)(esp_psram_get_size() / (1024 * 1024)));
#endif
    ESP_LOGW(TAG, "頻率：CPU=%u MHz  APB=%u MHz  XTAL=%u MHz",
             (unsigned)(esp_clk_cpu_freq() / 1000000),
             (unsigned)(esp_clk_apb_freq() / 1000000),
             (unsigned)(esp_clk_xtal_freq() / 1000000));

    // ── NVS → /data 掛載 → config 型別化 → 身份 → 卷標 ──
    // 次序是硬性的：config 的檔案就住在 data 分區，所以「掛載」一定先過「讀 config」。
    // 而 config 之後只讀一次（struct），任何人再用都唔會再碰檔案 ——
    // 所以「FAT 交咗俾 host 之後 config 讀唔到」這個舊問題由設計上消失。
    // nvs_boot_init() 已在 app_main 最前面（log 需要讀 NVS 設定）
    return ESP_OK;
}

// build-time 預置（hardware.json＋driver.json）同 FAT 上實際 JSON 的 hash 比對。
// 唔同 = 用戶現場改過 config：activation 表（生成期決定）唔會跟住變；
// 值同已型別 enable 改完 reboot 即生效；未型別段要加型別＋driver。
// 比對結果喺 status cfg 的 act.fat / act.match 見到。
static void cfg_fat_hash_sync(void)
{
    const uint32_t h = nc_cfg_raw_hash_hw_drv();
    if (nc_cfg_raw_hash_files() == 0) {
        s_cfg_fat_match = -1;
        return;
    }
    s_cfg_fat_hash = h;
    s_cfg_fat_match = (h == nc_port_config_hash()) ? 1 : 0;
    if (s_cfg_fat_match == 0) {
        ESP_LOGW(TAG, "config：FAT 的 hardware/driver.json 同 build-time 預置唔同"
                      "（fat=0x%08x build=0x%08x）→ 值同已型別 driver 嘅 enable "
                      "改完 reboot 即生效（唔使重 build）；未型別段（I2S／"
                      "XL9555…）要加型別＋driver 先會生效",
                 (unsigned)h, (unsigned)nc_port_config_hash());
    }
}

// 2026-12-20：舊 mp_Net-Core 的 PIN.list 將 tft_bl 寫 initial=0，boot 最早期就叫
// PIN 驅動拉低。新 hardware layer 的 TFT.GPIO.bl 唔經 PIN.list；如果等到
// render_task on_start 的 nc_tft_install 才第一次設 output，開機最初幾秒 BL 可能
// 浮高／保持上一輪電平，背光就會喺 init 前即刻亮。呢個 helper 用同一原則：
// 一讀到 pin 就將輸出 latch 寫 0，再開 output；app_main 先用 build-time 預設做一次，
// nc_cfg_boot() 讀到實際 hardware.json 後再做一次。
// 現時 ports/TFT 全部 9 個 descriptor 都係 backlight_active=1（active-high）；
// 若日後有 active-low panel，要先把 polarity 放入 config 才能做呢個最早關燈。
static void tft_backlight_early_off(const nc_hardware_cfg_t *hw)
{
    if (hw == NULL || !hw->tft.enable || hw->tft.bl < 0 || hw->tft.bl > 48) {
        return;
    }
    const int pin = hw->tft.bl;
    (void)gpio_set_level((gpio_num_t)pin, 0);   // 先寫 latch，先唔好開 output
    const gpio_config_t io = {
        .pin_bit_mask = (1ULL << pin),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    (void)gpio_config(&io);
    (void)gpio_set_level((gpio_num_t)pin, 0);
}

// 2026-12-21：CP-F 的 WS2812 用 GPIO3；GPIO3 係 S3 strapping、reset 時 floating。
// 由 reset 到 RMT 接手前 DIN 浮空 → WS2812 會將雜訊當成 data（開機全屏亂亮／一色），
// 之後 64 px frame 只覆蓋頭 64 粒，後面就「填滿」咁亮住。同 TFT 背光同一個原則：
// app_main 最早用 build-time wiring 的 RMT TX 腳拉低，cfg 讀完再用實際 hardware.json 一次。
static void rmt_tx_data_early_low(const nc_hardware_cfg_t *hw)
{
    if (hw == NULL) {
        return;
    }
    for (uint8_t i = 0; i < hw->n_rmt && i < NC_CFG_MAX_RMT; i++) {
        const nc_rmt_cfg_t *r = &hw->rmt[i];
        if (!r->enable || r->mode != NC_RMT_MODE_TX || r->gpio < 0 || r->gpio > 48) {
            continue;
        }
        const int pin = r->gpio;
        (void)gpio_set_level((gpio_num_t)pin, 0);   // 先寫 latch，先唔好開 output
        const gpio_config_t io = {
            .pin_bit_mask = (1ULL << pin),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_ENABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        (void)gpio_config(&io);
        (void)gpio_set_level((gpio_num_t)pin, 0);
    }
}

// 開機階段：storage+cfg
static esp_err_t ph_storage(void)
{
    MAIN_HWM("pre-storage");
    esp_err_t err = storage_init();
    MAIN_HWM("post-storage");
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "storage 初始化失敗: %s", esp_err_to_name(err));
    }
    // 統一 cache key 字典（/data/cache/keys.ncst）：先於 cfg／state／pixel／UI cache。
    // 固定 key 由 firmware predeclare；dynamic entries（layout／mode metadata）由 owner 更新。
    {
        const esp_err_t derr_d = nc_cache_dict_init("/data/cache");
        if (derr_d != ESP_OK) {
            ESP_LOGW(TAG, "cache dictionary 初始化失敗：%s", esp_err_to_name(derr_d));
        }
    }
    // 硬體預設（nc_port.c）已經是這塊板的 wiring 編譯結果；用戶 hardware.json
    // 只覆蓋差異。沒有 wiring 檔或舊板的 host test 會自動退回內建預設。
    {
        const int64_t t0 = esp_timer_get_time();
        (void)nc_cfg_boot();    // 永遠成功：最差 = 全部用預設
        s_cfg_parse_us = (uint32_t)(esp_timer_get_time() - t0);
        tft_backlight_early_off(nc_cfg_hardware());
        rmt_tx_data_early_low(nc_cfg_hardware());
    }
    {
        const int64_t t0 = esp_timer_get_time();
        // 派生狀態快取：hash 對得上就 hit；唔對就由 config 重建（舊檔 → .bak）。
        (void)nc_state_boot_sync(NULL);
        s_state_sync_us = (uint32_t)(esp_timer_get_time() - t0);
    }
    {
        // 權威 DB（/data/cache/store.ncst，NCSTORE）：憑證住這裡。
        // 一定讀，**同 CONFIG_NETCORE_WIFI 無關**——冇編 WiFi 都要睇得到／寫得入
        // （換 firmware 之後即刻用得著，而且網頁工具可以直接檢視）。
        const int64_t t0 = esp_timer_get_time();
        esp_err_t derr = nc_cred_boot();
        s_cred_boot_us = (uint32_t)(esp_timer_get_time() - t0);
        ESP_LOGI(TAG, "NCSTORE：%d 組 WiFi 憑證（last=%s）%s（%u us）",
                 nc_cred_count(), nc_cred_last_good(),
                 (derr == ESP_OK) ? "" : "［壞檔：唔會覆寫，等改動時才重生］",
                 (unsigned)s_cred_boot_us);
    }
    {
        // 模式目錄（/data/cache/modes.ncst）：local 掃描同 remote 查詢都寫入這本，
        // UI／0x3101 只讀它。開機只讀檔（缺檔＝空目錄），pixel 稍後掃描會覆蓋。
        const int64_t t0 = esp_timer_get_time();
        (void)nc_mode_catalog_boot();
        ESP_LOGI(TAG, "模式目錄：source=%u、%u 筆（%u us）",
                 (unsigned)nc_mode_catalog_source(),
                 (unsigned)nc_mode_catalog_count(),
                 (unsigned)(esp_timer_get_time() - t0));
    }
    // S2：把 state override 蓋回 cfg —— **一定要喺 B05（hardware）之前**，
    // 因為 driver 裝機時讀的是 cfg；太遲套 = pin／freq 類 override 靜默失效。
    s_state_apply_n = nc_state_apply_to_cfg();
    ESP_LOGI(TAG, "state→cfg：套用 %u 筆 override（B05 之前）", (unsigned)s_state_apply_n);
    cfg_fat_hash_sync();
    // Phase A：只登記（零行為改動）。key 用現成 hw/driver hash；任何一層缺檔／壞檔
    // 就報 DEFAULT（真係用緊出廠預設），唔好扮成 VALID。
    // ⚠ driver 層一定要查：佢既 hash 入 cfg.key，又決定 TFT／LED 裝置；2026-12-14
    //   壞 driver.json 時曾靜靜報 VALID（display 消失但 cfg=valid）。
    const bool cfg_bad = nc_cfg_layer_bad("system") || nc_cfg_layer_bad("tasks") ||
                         nc_cfg_layer_bad("resources") || nc_cfg_layer_bad("hardware") ||
                         nc_cfg_layer_bad("driver");
    {
        uint32_t ckey = nc_cfg_raw_hash();
        if (ckey == 0) {
            ckey = s_cfg_fat_hash;
        }
        (void)nc_cache_tbl_publish(NC_CACHE_TBL_CFG, NC_CACHE_TBL_OWNER_BOOT,
                                   cfg_bad ? NC_CACHE_TBL_DEFAULT : NC_CACHE_TBL_VALID,
                                   ckey, 0, s_cfg_parse_us, 0);
    }
    // system.json 的 "log_debug_mode"：
    //   0 = 正常（INFO、2 KB、USB 起來之後開始記 → 看到服務/bus 啟動）
    //   1 = 除錯（全部等級、8 KB、第一行開始）
    {
        const nc_system_cfg_t *sys = nc_cfg_system();
        uint8_t cur = 0;
        nc_log_get_levels(&cur);
        if (sys != NULL && sys->log_debug_mode != cur) {
            (void)nc_log_set_levels(sys->log_debug_mode);
            ESP_LOGW(TAG, "log_debug_mode=%u（即時生效，並記住下次開機）",
                     (unsigned)sys->log_debug_mode);
        }
    }
    // 一行講清楚「這次開機的 config 到底登記了什麼」：之後所有宣告（緩衝、bus、
    // USB 服務組）都照這一行；想用 CDC 但這塊板沒有 OTG，在這裡就看得見。
    {
        const nc_system_cfg_t *sys = nc_cfg_system();
        const nc_link_cfg_t *usb = NULL;
        for (uint8_t i = 0; sys != NULL && i < sys->n_links; i++) {
            const nc_link_cfg_t *l = &sys->links[i];
            if (l->kind == NC_LINK_CDC || l->kind == NC_LINK_USBJTAG) {
                usb = l;
                if (l->enable) {
                    break;      // 優先報 enable 那條
                }
            }
        }
        ESP_LOGW(TAG, "cfg 生效：usb=%s(%s) msc=%d log=%u links=%u routes=%u",
                 (usb != NULL) ? usb->name : "冇",
                 (usb != NULL) ? (usb->enable ? "on" : "off") : "-",
                 (usb != NULL) ? (int)usb->msc : -1,
                 (unsigned)((sys != NULL) ? sys->usb_cdc_log : 0),
                 (unsigned)((sys != NULL) ? sys->n_links : 0),
                 (unsigned)((sys != NULL) ? sys->n_routes : 0));
    }
    usb_links_audit();        // 寫錯 USB kind（C3 寫 cdc／S3 寫 usb_jtag）→ 開機就講
    node_identity_init();     // 要先有 cID：SD 的卷標（NCSD-XXXX）同 flash 一樣靠它
    (void)sd_boot();          // enable=0 → 直接返回，不佔 RAM、不碰 GPIO
    MAIN_HWM("post-ident");
    ensure_volume_label();
    load_net_tuning();
    return ESP_OK;
}

// 開機階段：capability
//
// **開機的第一個決定**：這塊板實際上能做什麼。之後每一個階段都只服從它，
// 唔再各自看 #if、各自再猜一次 config。次序固定，三步：
//   ① 核數（1／2）    → nc_core_count()（硬體事實）
//   ② 核數的後果      → 單核：把 config 的「兩核」一次過併成一核
//                        （routes 的 decode1、tasks 的 core1；只改 RAM）
//   ③ USB 人格        → ctx 的 usb_*；declare、ph_usb、ph_channels 讀它
//
// ② 排在 ③ 之前是刻意的：先把「硬體事實的後果」全部落地，再決定「用哪一條人格」
//    （CDC ／ USJ）。之後 B05 router／B06 declare／B08 start 讀到的都是**同一份
//    已收斂的表**，唔會各自再夾一次（以前那件事散在 router、decoder 個數、
//    任務管理器、USB 服務組四個地方）。
//
// 位置有兩個限制：放在 storage+cfg 之後（② 要讀 config），放在 declare 之前
// （declare 要問 ③ 才知道要宣告哪一條 parser 緩衝）。
static esp_err_t ph_capability(void)
{
    nc_boot_ctx_t *b = nc_boot_ctx();

    // ① 核數：唯一的真相是 nc_core_count()（晶片表只係「預設用幾多核」）。
    b->cores = nc_core_probe();

    // ② 單核：把「兩個核」的要求併成一核。只改 RAM；/data/config/*.json 不變。
    //    雙核時 merge 一定係 0，唔會靜靜改咗用戶寫的東西。
    const nc_cfg_merge_t merge = nc_cfg_merge_cores(b->cores);
    if (b->cores > 1) {
        ESP_LOGW(TAG, "能力：%d 核 → core0／core1 都可以派任務", b->cores);
    } else if (merge.routes == 0 && merge.tasks == 0) {
        ESP_LOGW(TAG, "能力：單核 → config 已經是單核形狀（冇 decode1／core1 要併）");
    } else {
        ESP_LOGW(TAG, "能力：單核 → config 的兩核要求併成一核"
                      "（routes %u 條 decode1→decode0、任務 %u 條 core1→core0；"
                      "之後唔再各自夾）",
                 (unsigned)merge.routes, (unsigned)merge.tasks);
    }

    // ③ UART 的 line 名：由 config 的 kind=uart 查出，唔寫死 "UART"。
    //    name 可以由 kind+index 生成（uart0），亦可以用戶覆寫；之後 router、
    //    buffer 宣告、bus、forward 出口全部用這一個名。
    s_uart_name = NULL;
#if NC_HAS_ETH
    s_tcp_name = NULL;
#endif
    const nc_system_cfg_t *sys = nc_cfg_system();
    if (sys != NULL) {
        for (uint8_t i = 0; i < sys->n_links; i++) {
            const nc_link_cfg_t *l = &sys->links[i];
            if (l->kind == NC_LINK_UART && s_uart_name == NULL) {
                s_uart_name = l->name;
            }
#if NC_HAS_ETH
            // NC4 的 TCP 線（:80 是 web、:8080 是 WS，兩者都不是 NC4 fallback）
            else if (l->kind == NC_LINK_TCP && s_tcp_name == NULL &&
                     l->port != 80 && l->port != 8080) {
                s_tcp_name = l->name;
            }
#endif
        }
    }

    // ④ USB：CDC（OTG）定 USB-Serial-JTAG；log／msc 兩個閘。讀的是已收斂的 config。
    usb_resolve();
    return ESP_OK;
}

// 開機階段：hwcheck
//
// 只做「由 config 收集腳位 → claim → 檢查」，不 init 任何硬體。
// 真正的 owner 在 nc_task 的 on_start 才登記 resource；這裡先建立 claim 帳本，
// 令腳位衝突在開機就 fail-visible，而不是等到 driver init 才爆。
static char s_hw_json[768];

static esp_err_t ph_hwcheck(void)
{
    // 容量＝有幾多用幾多：這裡只開帳本（claim 表按需倍增），
    // B08 之後 nc_hw_freeze() 收縮到實際條數。
    (void)nc_hw_init(0);
    const nc_hardware_cfg_t *hw = nc_cfg_hardware();
    if (hw != NULL) {
        for (uint8_t i = 0; i < hw->n_sdio; i++) {
            const nc_sdio_cfg_t *sd = &hw->sdio[i];
            if (!sd->enable) {
                continue;
            }
            (void)nc_hw_claim(sd->clk, "sdio", "clk", NC_HW_CLAIM_WRITE);
            (void)nc_hw_claim(sd->cmd, "sdio", "cmd", NC_HW_CLAIM_WRITE);
            for (int d = 0; d < sd->width && d < 4; d++) {
                (void)nc_hw_claim(sd->d[d], "sdio", "data", NC_HW_CLAIM_WRITE);
            }
        }
        if (hw->eth.enable) {
            // claim 要跟 driver 走：RMII 用 mdc/mdio/ref_clk；SPI（W5500 類）用
            // cs/rst/int（spi_idx 是 bus index，不是腳位，唔入 GPIO 帳本）。
            // 以前一律 claim RMII 三條，SPI 模式下三條都係 -1 → nc_hw_claim 靜靜
            // 回 INVALID_ARG，等於 CS/RST/INT 冇入帳本，將來衝突偵測唔到。
            if (hw->eth.driver == NC_ETH_DRIVER_SPI) {
                (void)nc_hw_claim(hw->eth.cs, "eth", "cs", NC_HW_CLAIM_WRITE);
                (void)nc_hw_claim(hw->eth.rst, "eth", "rst", NC_HW_CLAIM_WRITE);
                (void)nc_hw_claim(hw->eth.int_pin, "eth", "int", NC_HW_CLAIM_READ);
            } else {
                (void)nc_hw_claim(hw->eth.mdc, "eth", "mdc", NC_HW_CLAIM_WRITE);
                (void)nc_hw_claim(hw->eth.mdio, "eth", "mdio", NC_HW_CLAIM_WRITE);
                (void)nc_hw_claim(hw->eth.ref_clk, "eth", "ref_clk", NC_HW_CLAIM_WRITE);
            }
        }
        // I2C（2026-12-22）：SDA／SCL 兩個方向都要 claim；PCA9685／IMU 等共用這條 bus。
        for (uint8_t i = 0; i < hw->n_i2c; i++) {
            const nc_i2c_cfg_t *b = &hw->i2c[i];
            (void)nc_hw_claim(b->sda, "i2c", "sda",
                              NC_HW_CLAIM_READ | NC_HW_CLAIM_WRITE);
            (void)nc_hw_claim(b->scl, "i2c", "scl",
                              NC_HW_CLAIM_READ | NC_HW_CLAIM_WRITE);
        }
        // TFT 面板（2026-12-05）：控制腳 claim 入帳本，將來同其他 driver 撞腳查得到。
        // QSPI 冇 DC、冇背光都合法（>=0 才 claim）。
        if (hw->tft.enable) {
            (void)nc_hw_claim(hw->tft.cs, "display", "tft_cs", NC_HW_CLAIM_WRITE);
            if (hw->tft.dc >= 0) {
                (void)nc_hw_claim(hw->tft.dc, "display", "tft_dc", NC_HW_CLAIM_WRITE);
            }
            if (hw->tft.rst >= 0) {
                (void)nc_hw_claim(hw->tft.rst, "display", "tft_rst", NC_HW_CLAIM_WRITE);
            }
            if (hw->tft.bl >= 0) {
                (void)nc_hw_claim(hw->tft.bl, "display", "tft_bl", NC_HW_CLAIM_WRITE);
            }
        }
        // ENC（2026-12-06）：旋鈕 A/B＋confirm／back 都 claim 入帳本。
        for (uint8_t i = 0; i < hw->n_enc; i++) {
            const nc_enc_cfg_t *e = &hw->enc[i];
            (void)nc_hw_claim(e->a, "enc", "a", NC_HW_CLAIM_READ);
            (void)nc_hw_claim(e->b, "enc", "b", NC_HW_CLAIM_READ);
            (void)nc_hw_claim(e->confirm, "enc", "confirm", NC_HW_CLAIM_READ);
            (void)nc_hw_claim(e->back, "enc", "back", NC_HW_CLAIM_READ);
        }
        for (uint8_t i = 0; i < hw->n_pin; i++) {
            (void)nc_hw_claim(hw->pin[i].pin, "gpio", hw->pin[i].label,
                              (hw->pin[i].mode == 1) ? NC_HW_CLAIM_READ
                                                     : NC_HW_CLAIM_WRITE);
        }
        for (uint8_t i = 0; i < hw->n_pwm; i++) {
            (void)nc_hw_claim(hw->pwm[i].pin, "pwm", "out", NC_HW_CLAIM_WRITE);
        }
        for (uint8_t i = 0; i < hw->n_uart; i++) {
            (void)nc_hw_claim(hw->uart[i].tx, "uart", "tx", NC_HW_CLAIM_WRITE);
            (void)nc_hw_claim(hw->uart[i].rx, "uart", "rx", NC_HW_CLAIM_READ);
            if (hw->uart[i].en >= 0) {
                (void)nc_hw_claim(hw->uart[i].en, "uart", "en", NC_HW_CLAIM_WRITE);
            }
        }
    }
    (void)nc_hw_json(s_hw_json, sizeof(s_hw_json));
    ESP_LOGI(TAG, "hwcheck: %s", s_hw_json);
    if (!nc_hw_claim_ok()) {
        ESP_LOGE(TAG, "hwcheck：有腳位衝突／保留腳位（仍然開機，但相關 driver 會 fail）");
    }
    return ESP_OK;
}

// I2C：由 typed hardware.json 的 I2C.list 安裝 master bus；enable=0 / 空 list → 0 bus。
static esp_err_t i2c_boot(void)
{
    const nc_hardware_cfg_t *hw = nc_cfg_hardware();
    if (hw == NULL || hw->n_i2c == 0) {
        ESP_LOGI(TAG, "I2C：未啟用／沒有 bus");
        return ESP_OK;
    }
    nc_i2c_drv_cfg_t cfgs[NC_CFG_MAX_I2C];
    for (uint8_t i = 0; i < hw->n_i2c; i++) {
        cfgs[i].sda = hw->i2c[i].sda;
        cfgs[i].scl = hw->i2c[i].scl;
        cfgs[i].freq_hz = hw->i2c[i].freq_hz;
    }
    const esp_err_t e = nc_i2c_drv_install(cfgs, hw->n_i2c);
    ESP_LOGW(TAG, "I2C：%s（%u bus）", esp_err_to_name(e), (unsigned)hw->n_i2c);
    return e;
}

// PWM：由 typed hardware.json 的 PWM.list 安裝；enable=0 / 空 list → 0 通道。
static esp_err_t pwm_boot(void)
{
    const nc_hardware_cfg_t *hw = nc_cfg_hardware();
    if (hw == NULL || hw->n_pwm == 0) {
        ESP_LOGI(TAG, "PWM：未啟用／沒有通道");
        return ESP_OK;
    }
    nc_pwm_drv_cfg_t cfgs[NC_CFG_MAX_PWM];
    for (uint8_t i = 0; i < hw->n_pwm; i++) {
        cfgs[i].pin = hw->pwm[i].pin;
        cfgs[i].freq_hz = hw->pwm[i].freq_hz;
        cfgs[i].resolution_bits = hw->pwm[i].resolution_bits;
        cfgs[i].duty = hw->pwm[i].duty;
        cfgs[i].d_stay = hw->pwm[i].d_stay;
    }
    const esp_err_t e = nc_pwm_drv_install(cfgs, hw->n_pwm);
    ESP_LOGW(TAG, "PWM：%s（%u 通道）", esp_err_to_name(e), (unsigned)hw->n_pwm);
    return e;
}

// 舊 hardware.json PIN.list 的開機 GPIO 初始化。以前由 hw_gpio task 做；
// 2026-12-18 之後 GPIO owner task 已退役，改由 B05 直接套用（唔使 task）。
static esp_err_t gpio_boot(void)
{
    const nc_hardware_cfg_t *hw = nc_cfg_hardware();
    if (hw == NULL || hw->n_pin == 0) {
        return ESP_OK;
    }
    for (uint8_t i = 0; i < hw->n_pin; i++) {
        const nc_pin_cfg_t *p = &hw->pin[i];
        if (p->pin < 0 || p->pin > 48 || nc_hw_reserved(p->pin) ||
            nc_hw_pin_claimed_by_other(p->pin, "gpio")) {
            ESP_LOGW(TAG, "PIN %d（%s）→ 被拒（保留／已 claim）",
                     (int)p->pin, p->label);
            continue;
        }
        const gpio_config_t io = {
            .pin_bit_mask = (1ULL << p->pin),
            .mode = p->mode ? GPIO_MODE_INPUT : GPIO_MODE_OUTPUT,
            .pull_up_en = (p->pull == 1) ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
            .pull_down_en = (p->pull == 2) ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        esp_err_t e = gpio_config(&io);
        if (e == ESP_OK && p->mode == 0) {
            e = gpio_set_level((gpio_num_t)p->pin, p->initial ? 1 : 0);
        }
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "PIN %d（%s）→ %s", (int)p->pin, p->label,
                     esp_err_to_name(e));
        }
    }
    return ESP_OK;
}

// 開機階段：hardware
static esp_err_t ph_hardware(void)
{
    (void)i2c_boot();
    (void)pwm_boot();
    (void)gpio_boot();
    // ── ③④ 硬體 / Driver：先確認「有沒有這個硬體」──
#if NC_HAS_ETH
    esp_err_t nerr = net_eth_start();
    s_eth_ok = (nerr == ESP_OK);
    if (s_eth_ok) {
        if (!nc_net_lines_enabled()) {
            xTaskCreatePinnedToCore(tcp_nc4_accept_task, "tcp_nc4", 6144, NULL, 9, NULL, 0);
        }
    } else if (nerr == ESP_ERR_NOT_SUPPORTED) {
        // 「config 冇開」、「driver 未實作」與「硬體/驅動壞了」要分得清：
        // 一個是政策，一個是缺口，一個是故障。SPI PHY（W5500）driver 未實作，
        // 唔可以再印「未啟用（want=0）」—— 那會令人以為係自己寫錯 config。
        const nc_hardware_cfg_t *hwx = nc_cfg_hardware();
        if (hwx != NULL && hwx->eth.driver == NC_ETH_DRIVER_SPI) {
            ESP_LOGW(TAG, "ETH driver=SPI（SPI PHY driver 未實作）→ 不宣告/不啟動 TCP 通道");
        } else {
            ESP_LOGW(TAG, "ETH 未啟用（want=0）→ 不宣告/不啟動 TCP 通道");
        }
    } else {
        ESP_LOGE(TAG, "乙太網啟動失敗: %s → 不宣告/不啟動 TCP 通道", esp_err_to_name(nerr));
    }
#endif

    // ── 路由器：邊條線由邊個核服務（探測完硬體才決定）──
    // 呢張表係「線 → 核」唯一嘅決定處；bus 只係查表，唔自己諗。
    // 冇線去某一核 → 嗰核嘅 decode 任務連棧都唔會建立（見 s_nc4_loops）。
    {
        nc4_route_t routes[NC4_ROUTE_MAX];
        int n = router_from_cfg(routes, NC4_ROUTE_MAX);
        if (n <= 0) {
            n = router_defaults(routes, NC4_ROUTE_MAX);
            ESP_LOGW(TAG, "router：system.json 冇有效 routes[] → 用預設表（%d 列）", n);
        }
        // 單核板的 decode1 → decode0 已經喺 B03 capability 一次過收斂（config 的
        // routes 已被改寫）；這裡唔再逐條夾 —— 同一件事喺兩個階段各做一次，
        // 只會令人以為「夾」係 router 的職責。router_from_cfg() 仍然保留
        // nc_core_clamp() 作最後防線（router_defaults 的路由唔經 config）。
        const esp_err_t rerr = nc4_router_set(routes, n);
        if (rerr != ESP_OK) {
            ESP_LOGE(TAG, "路由表無效: %s → 只保留 core0", esp_err_to_name(rerr));
            nc4_router_reset();
        }
        if (!nc4_router_core_used(0) && !nc4_router_core_used(1)) {
            nc4_router_keep(0);   // 一條線都冇：至少留一個 decode 任務答「點解冇線」
        }
        nc4_router_json(s_route_json, sizeof(s_route_json));
        ESP_LOGI(TAG, "router: %s", s_route_json);

        // USB 那條線屬於哪一組：就在這張表裡，**這裡一次講清楚**。
        // 之後 B06（回覆幀）、B09（TinyUSB／log）、B10（bus＋producer）全部讀
        // ctx 的 usb_core，唔再各自問一次 router（以前問四次，仲各自帶 fallback）。
        // USB 的人格（CDC／USJ、log／msc）是 B03 的事；「入邊一組」是這張表的事 ——
        // 兩件事分開，唔係重複決定 USB。
        nc_boot_ctx_t *b = nc_boot_ctx();
        b->usb_core = (b->usb_link != NULL) ? nc4_router_core(b->usb_link)
                                            : NC4_ROUTE_NONE;
        ESP_LOGW(TAG, "線→組：USB=%s → %s",
                 (b->usb_link != NULL) ? b->usb_link : "（冇）",
                 (b->usb_core == NC4_ROUTE_NONE) ? "未路由"
                                                 : ((b->usb_core == 1) ? "core1" : "core0"));
    }
    return ESP_OK;
}

// 開機階段：declare
static esp_err_t ph_declare(void)
{
    // ── ⑤ 宣告（照「實際存在的硬體」決定）──
    // 這個 registry 管兩件事：記憶體（nc_plan）、迴圈（nc_task）。
    // 指令不在這裡 —— 它是 decoder 的表，下面 actions_register() 一次註冊完。

    // 幾多個 decoder 由**核數**決定，而且一定要在 nc_task_declare_all() 之前定好：
    // task_nc4_declare 用同一個數字決定要向 plan 要幾多塊回覆幀。
    // 只有「雙核」而且「真係有線去 core1」才建第二個 decoder／回覆幀。
    // 以前只看核數：S3 把 UART 刪掉之後 decode1 唔開，但 reply1 仍然佔 2,615 B。
    // 核數讀 B03 的 ctx（= nc_core_count()）；以前讀晶片表，等於第二個真相。
    {
        const nc_boot_ctx_t *b = nc_boot_ctx();
        const bool two_cores = (b->cores > 1);
        s_ndec = (two_cores && nc4_router_core_used(1)) ? NC4_DECODER_SLOTS : 1;
    }

    nc_plan_reset();
    // 唔可以喺呢度 nc_task_reset()：任務已經由 NC_TASK_AUTO_REG（constructor）
    // 喺 app_main 之前登記好，reset 會把它們全部清空（2026-11-19 踩過：0 個任務）。

    // 每個核心一個 decoder：兩個 decode 任務的 handler 可以同時執行（互不等待）。
    // 指令表只有一份（唯讀）；第二份 decoder 只多 2.6 KB 回覆幀 ——
    // 而且只有真的可能有第二個 decode 任務時才建立（單核建立第二份是純浪費）。
    for (int i = 0; i < s_ndec; i++) {
        s_decoder[i] = nc4_decoder_create();
        if (s_decoder[i] == NULL) {
            ESP_LOGE(TAG, "decoder%d 建立失敗%s", i,
                     (i == 1) ? "（core1 會退回共用 decoder0）" : " → 裝置收不到任何指令");
        }
    }
    // decoder 的「身上設定」只能在建立之後套：cid（ADDR 過濾）＋ master_cid（回覆位址）。
    // B02 的 node_identity_init() 只把值記住，這裡才真正落到 decoder 上。
    decoders_set_identity(s_cid, s_master_cid);
    ESP_LOGW(TAG, "decoder：%d 個（core0%s）｜cid=0x%04X master=0x%04X",
             s_ndec, (s_ndec > 1) ? "、core1" : "；core1 的解碼要求併入 decoder0",
             (unsigned)s_cid, (unsigned)s_master_cid);
    if (s_decoder[0] != NULL) {
        actions_init();                    // 統計 → 一次配置 → 封存（不需要任何任務）
    }
    // 任務註冊已經改成「component 自己現身」（NC_TASK_AUTO_REG，constructor），
    // 呢度唔再有清單。次序由 nc_task_t 的 (level, order) 決定：
    // render order=10 先 on_start 建立環／lane／節拍，然後
    // pixel_encode_task 11、pixel_paint_task 21、pixel_effect_task 22。
#ifdef NC_ENABLE_TESTS
    // 測試「功能」改用外掛模組（/data/tasks/*.nct，動態加載）——
    // hello／probe 等唔再入固件；bench_a/b/c 與 tcp_sink/src 已於 2026-11-19 刪除
    // （量測用 0xF0xx 指令＋nc_net_raw，見 commands.md）。
#endif

    // 外掛模組（.nct／.nce）的掃描／arena 宣告，由元件喺自己嘅 declare() 做
    // （見 components/action/test_ncm_action）——main 唔知有 ncm。
    nc_task_declare_all();       // → nc_plan_declare + 帳本檢查
    return ESP_OK;
}

// 開機階段：commit
static esp_err_t ph_commit(void)
{
    // ── ② 探測可用量，一次 commit（每 class 一次 carve）──
    size_t avail[NC_PLAN_CLASSES] = {0};
    avail[NC_PLAN_DMA] = heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    avail[NC_PLAN_INTERNAL] = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    avail[NC_PLAN_PSRAM] = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    esp_err_t perr = nc_plan_commit(avail, false);
    {
        // 共用 static 文字緩衝（見 s_boot_txt 的說明）：唔喺 carve 之後碰 heap。
        nc_plan_json(s_boot_txt, sizeof(s_boot_txt));
        ESP_LOGI(TAG, "plan(%s): %s", esp_err_to_name(perr), s_boot_txt);
    }

    // Wi-Fi 已移到 B10（ph_channels）：S3 的 Wi-Fi init crash 若在 B07 發生，
    // USB/log（B09）未起，會完全靜默；移到 USB/log 之後先可以見到 crash/panic。
    // net lines／Wi-Fi driver 亦搬 B10；B10 先 nc_wifi_boot()，再 net lines declare，
    // 然後 nc_net_lines_wifi_ready()（main 的 runtime 閘）。
    nc4_diag_set_active_decoder(s_decoder[0]);
    nc4_diag_run_boot_hook();               // lab 組件自行 boot（release 為 no-op）
    return ESP_OK;
}

// 開機階段：start

static esp_err_t ph_start(void)
{
    // ── ③ 任務啟動：資源 → on_start → 指令 → 準備 loop（還不開）──
    nc_task_start_all();

    // ④ 元件自註冊的 post-start（例如測試能力 ncm：載入 .nct / .nce 並 attach）。
    //    必須喺 start_all 之後：attach 會插入 registry，唔可以同 start_all 同時走。
    nc_task_post_run();

    // ⑤ resource／claim 帳本收口：開機期間按需倍增，這裡收縮到實際條數並關閘。
    //    之後再有 register／claim = 程式 bug（要大聲），因為「加減＝改 config ＋重啟」。
    nc_hw_freeze();

    {
        nc_task_ledger(s_boot_txt, sizeof(s_boot_txt));
        ESP_LOGI(TAG, "帳本：\n%s", s_boot_txt);
    }
    return ESP_OK;
}

// 開機階段：usb
//
// 開機階段：usb
//
// 只負責「按決定去做」。模式／link／log／msc 由 capability 階段（usb_resolve）
// 寫進 ctx；這裡只加兩個只有這裡才知道的條件：
//   · S3 的 USJ 要先重指 PHY mux（mux 跨軟重啟保留）
//   · OTG 只有「CDC 有登記」或「msc=1」才裝 TinyUSB
static esp_err_t ph_usb(void)
{
    // 每次開機**只會走到這裡一次**：driver／線由 B03 讀 config 決定，B09 init。
    // 沒有 runtime 切換 —— 要換線就改 config 再重啟（下次 B03 重算、B09 重新 init）。
    const nc_boot_ctx_t *b = nc_boot_ctx();
    esp_err_t err = ESP_ERR_NOT_SUPPORTED;
    (void)err;   // 冇 OTG 的建置只有 JTAG 分支，err 唔會被讀

    if (b->usb_mode == NC_USB_JTAG) {
#if CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
#if CONFIG_IDF_TARGET_ESP32S3
        // S3：OTG 與 USJ 共用同一條 FSLS PHY。**開哪一個是 build-time 決定的**
        // （wiring.json 的 USB.list[].phy："usj-fs"／"otg-fs" → 生成的
        // nc_port_usb_kind() → B03 的 ctx），所以同一份映像只會有一個 driver 去
        // init，唔存在兩個 driver 搶 —— 這裡寫 mux 唔係為了解決競爭，原因有兩個：
        //
        // ① 我們走 LL（見上面 jtag_write 的說明，冇 usb_serial_jtag_driver_install），
        //    而 IDF 的 USJ driver 是在 install 時才寫 mux；我們冇 install，所以要自己寫。
        //    對應的 OTG 方向由 usb_new_phy() 負責（見下面 OTG 分支的註解）。
        // ② mux 在 RTC domain（RTCCNTL.usb_conf），**軟重啟不會清**：上一次開機若跑
        //    過 TinyUSB，軟重啟之後 PHY 仍然指住 OTG → USJ 完全不會枚舉（2026-11-13
        //    實測：主機見不到裝置，只有拔電才回來）。power-on 預設雖然是 USJ，但
        //    不可以靠它 —— 所以每次走到這一支都明確寫一次。
        //    （`usb_serial_jtag_ll_phy_enable_external(false)` → RTCCNTL.usb_conf 的
        //      sw_hw_usb_phy_sel=1、sw_usb_phy_sel=0＝內部 FSLS PHY 歸 USJ。）
        usb_serial_jtag_ll_phy_enable_external(false);
#endif
        if (b->usb_log) {
            const esp_err_t lerr = nc_log_start(nc_core_clamp(0), usb_jtag_tx_text);
            if (lerr != ESP_OK) {
                ESP_LOGW(TAG, "log 管道未啟動：%s → 仍然直出 console", esp_err_to_name(lerr));
            } else {
                ESP_LOGI(TAG, "USB：log 走 USB-Serial-JTAG（NC4＋log 共用 TX）");
            }
        }
#endif
        // 沒有 OTG → 不要把 FAT 交給 USB，否則裝置自己與網路都讀不到 /data。
        ESP_LOGW(TAG, "無 USB OTG → /data 留在 APP；設定請經 NC4 指令（WebSocket /nc4）");
        return ESP_OK;
    }

    if (b->usb_mode == NC_USB_OTG) {
#if NC_HAS_USB
        // cdc_wanted：USB 線存在、啟用、而且有組（B05 已把它的落點寫入 ctx）。
        const bool cdc_wanted = (b->usb_link != NULL) && link_enabled(b->usb_link) &&
                                b->usb_core != NC4_ROUTE_NONE;
        if (!cdc_wanted && !b->usb_msc) {
            ESP_LOGW(TAG, "config 冇 USB 服務（CDC 未登記、msc=0）→ 唔裝 TinyUSB");
            return ESP_OK;
        }
        // S3 的 PHY mux 在這裡**故意不碰**：`usb_new_phy(USB_PHY_CTRL_OTG, …INT)` →
        // usb_wrap_hal_phy_set_external(hal, false) → usb_wrap_ll_phy_enable_external()
        // 已經把 RTCCNTL.usb_conf 設成 sw_usb_phy_sel=1（內部 FSLS PHY 歸 USB Wrap）。
        // 再寫一次只會重複同一個值；反之若在這裡硬寫 USJ 的值，反而會弄壞。
        //
        // 層次分清楚：B03（ctx 的 usb_mode／usb_kind）決定「這次開機用哪一條線」，
        // 而「這條線」是 build-time 由 wiring.json 的 phy 定死的 → 一份映像只會
        // init 一個 USB 驅動，唔會有 runtime 爭奪。PHY 的歸屬只是那個 driver
        // 開機時順帶寫低的寄存器狀態（而且跨軟重啟殘留，見 JTAG 分支的註解）。
        err = usb_init();
        MAIN_HWM("post-usb");
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "USB OTG 初始化失敗: %s → /data 留在 APP（唔交 FAT）",
                     esp_err_to_name(err));
            return ESP_OK;
        }
        if (b->usb_log && cdc_wanted) {
            const int lc = b->usb_core;   // B05 已定；cdc_wanted 保證唔係 NONE
            const esp_err_t lerr = nc_log_start(nc_core_clamp(lc), cdc_tx_text);
            if (lerr != ESP_OK) {
                ESP_LOGW(TAG, "log 管道未啟動：%s → 仍然直出 console", esp_err_to_name(lerr));
            }
        } else if (!b->usb_log) {
            ESP_LOGI(TAG, "usb.cdc_log=0 → log 只走 console");
        }
        if (b->usb_msc) {
            const esp_err_t herr = storage_hand_over_to_usb();
            ESP_LOGI(TAG, "碟交給 host: %s", esp_err_to_name(herr));
        } else {
            ESP_LOGI(TAG, "links[].msc=0 → /data 留在 APP（唔交 FAT）");
        }
#else
        ESP_LOGE(TAG, "USB：判定為 OTG，但這份映像冇編入 OTG（不應該發生）");
#endif
        return ESP_OK;
    }

    ESP_LOGW(TAG, "冇 USB（OTG／JTAG 都冇）→ /data 留在 APP");
    return ESP_OK;
}

// 開機階段：channels
static esp_err_t ph_channels(void)
{
    const nc_boot_ctx_t *b = nc_boot_ctx();     // USB 那條叫什麼／走哪條 transport
    // ── 網絡線緩衝先 carve，之後才開 Wi-Fi driver ──
    // 反過來（Wi-Fi 先）會令 S3 冇 PSRAM 時 line buffers 配不到；線路是固定成本，
    // Wi-Fi 是可選項，所以線先。整段由 B07 搬來 B10，係為咗 crash 時 USB/log 已經起
    // （原本在 B07 出事會完全靜默），次序本身不變。
    if (nc_net_lines_enabled()) {
        const esp_err_t lerr = nc_net_lines_declare(decoder_for_core);
        ESP_LOGW(TAG, "net lines declare：%s", esp_err_to_name(lerr));
    }
    // ── Wi-Fi：兩道閘（編譯期 CONFIG_NETCORE_WIFI ＋ network.json wifi.enable）──
    nc_wifi_boot();
    // 編譯咗 Wi-Fi 唔等於起咗：enable=0／init 失敗時 iface=wifi 的線要跳過，
    // 否則 start 會喺冇 lwIP 的情況下 bind → assert → boot loop（main 的 runtime 閘）。
    nc_net_lines_wifi_ready(nc_wifi_used());
#if CONFIG_NETCORE_WIFI
    if (!nc_net_lines_enabled() && nc_wifi_used() && s_decoder[0] != NULL) {
        const esp_err_t lerr = nc4_line_net_declare(s_decoder[0], 0);
        ESP_LOGW(TAG, "network line declare：%s", esp_err_to_name(lerr));
    }
#endif
    // parser 的 transport 前置過濾（半雙工 echo）：一次裝好，所有 parser 共用。
    nc4_set_rx_filter(link_rx_filter, NULL);
#if CONFIG_NETCORE_WIFI
    if (!nc_net_lines_enabled() && nc_wifi_used()) {
        const esp_err_t nerr = nc4_line_net_start();
        ESP_LOGW(TAG, "network line start：%s", esp_err_to_name(nerr));
        httpd_handle_t h = nc4_line_net_httpd();
        if (h != NULL) {
            (void)nc4_web_register(h);
        }
    }
#endif
    // 解碼器已在 ⑤ 宣告期建立；核心指令由 cmds 模組註冊（帶擁有權）。
    // 這裡只掛「需要硬體」的通道。
    if (s_decoder[0] != NULL) {
#if NC_HAS_ETH
        if (!nc_net_lines_enabled() && s_eth_ok) {
            // NC4 over WebSocket（訊息即一幀；直接解析，不經 bus）—— httpd 在 core0
            esp_err_t werr = nc4_ws_start(decoder_for_core(0), 8080);
            ESP_LOGW(TAG, "NC4 over WS: %s", esp_err_to_name(werr));
            // UDP 可以喺 config 關掉；WS 暫時唔提供關閉（同一個 httpd 亦係 HTTP 設定頁）
            esp_err_t uerr = ESP_ERR_NOT_SUPPORTED;
            if (link_enabled("UDP")) {
                uerr = nc4_udp_start(decoder_for_core(1), 6001);   // udp task 釘在 core1
            } else {
                ESP_LOGW(TAG, "UDP：links[].enable=0 → 唔建立（0 B）");
            }
            ESP_LOGW(TAG, "NC4 over UDP: %s", esp_err_to_name(uerr));
        } else {
            ESP_LOGW(TAG, "舊 ETH 通道不啟動（新 net lines 已接管或沒有乙太網）");
        }
#endif
    }

    if (s_decoder[0] != NULL) {
        // berr = 「USB 那條線建得成唔成」；最後與 usb_jtag 一起印一行（見下面）。
        esp_err_t berr = ESP_ERR_NOT_SUPPORTED;
#if NC_HAS_USB
        // 模式由 ph_capability 決定：只有 mode=otg 才走這條（TinyUSB CDC）。
        if (b->usb_mode == NC_USB_OTG && link_enabled(b->usb_link)) {
            int cdc_core = 0;
            // config 已型別化：link_rx 只係由 struct 抄數，冇檔案 I/O，
            // 所以「FAT 交咗俾 host」唔再影響這裡（舊問題已消失）。
            link_rx_t rx = { .region = USB_RX_REGION_DEF };
            (void)link_rx(b->usb_link, &rx);
            rx.region = usb_region(rx.region);
            // 這條線屬於哪一組：B05 已經寫入 ctx（唔再自己問 router）。
            if (s_nc4_rx_region == NULL || b->usb_core == NC4_ROUTE_NONE) {
                if (s_nc4_rx_region != NULL) {
                    ESP_LOGE(TAG, "link %s：routes[] 冇指去任何 decodeN → 唔建立", b->usb_link);
                }
                berr = ESP_ERR_INVALID_STATE;   // 冇緩衝，或者未路由
            } else {
                cdc_core = nc_core_clamp(b->usb_core);
                // 呢條線的解碼核 = 實際有嘅 decoder 嗰核（只有 1 個 decoder 時係 core0）。
                // bus 的 core、producer 的釘核、decoder 的索引三者必須同一個數。
                cdc_core = decoder_core(cdc_core);
                const nc4_bus_cfg_t cdc_bus = {
                    .name = b->usb_link,
                    // PUSH：由 cdc_rx_task（同核）讀走放環，decode 只消費。
                    // 之前係 PULL → decode 每 10 ms 親自讀一次，實測 RTT = 10.0 ms。
                    // 2026-11-10 更正：當時主機端 Reader 用阻塞式 read(N)，每次量測多算
                    // 一個埠 timeout（+10～50 ms）。修好之後 PUSH 的真實 RTT = 1.6 ms
                    // （p95 1.8 / max 2.6，n=60）；PULL 的 10 ms 仍然成立，因為那是
                    // decode 迴圈自己睡 10 ms（DEFAULT_POLL_MS），係裝置側的輪詢。
                    .mode = NC4_BUS_PUSH,
                    .core = cdc_core,
                    .read = cdc_read,       // 由 cdc_rx_task 呼叫（非阻塞）
                    .send = cdc_send,
                    .rx_region = s_nc4_rx_region,     // plan 給的區域
                    .rx_buf = s_usb_rx_buf,          // 管理器建好的 STREAM 環（usb.rx）
                    .rx_region_bytes = s_nc4_rx_bytes,
                    .read_chunk = rx.chunk,
                    .budget_per_pass = rx.budget,
                    .rx_ring_size = rx.slot,
                    .rx_slots = rx.slots,
                };
                nc4_bus_handle_t cdc_handle = (nc4_bus_handle_t)0;
                berr = nc4_bus_add(decoder_for_core(cdc_core), &cdc_bus, &cdc_handle);
                if (berr == ESP_OK) {
                    s_cdc_bus_for_stats = cdc_handle;   // 只給 TX 尺寸量測用
                    s_cdc_tx_lock = xSemaphoreCreateMutex();   // 跨核轉寄的整幀獨佔
                    const esp_err_t lerr = nc4_link_register(b->usb_link, cdc_link_write, NULL);
                    ESP_LOGI(TAG, "link %s 出口：%s", b->usb_link, esp_err_to_name(lerr));
                }
                if (berr == ESP_OK && cdc_handle != NULL) {
                    if (xTaskCreatePinnedToCore(cdc_rx_task, "cdc.rx", CDC_RX_TASK_STACK,
                                                cdc_handle, CDC_RX_TASK_PRIO,
                                                &s_cdc_rx_task,
                                                (BaseType_t)cdc_core) != pdPASS) {
                        ESP_LOGE(TAG, "cdc.rx 建立失敗");
                        berr = ESP_ERR_NO_MEM;
                    } else {
                        nc4_bus_set_producer(cdc_handle, (void *)s_cdc_rx_task);
                        nc4_bus_set_cfg_src(cdc_handle, s_usb_cfg_src);
                        // 核心隔離的開機自檢：receiver 同 decode 必須同核，
                        // 否則 kick 會變成跨核 notify（設計禁止）。
                        const int rcore = (int)xTaskGetCoreID(s_cdc_rx_task);
                        if (rcore != cdc_core) {
                            ESP_LOGE(TAG, "核隔離失敗：cdc.rx 喺 core %d，但 bus 屬於 core %d",
                                     rcore, cdc_core);
                        } else {
                            ESP_LOGI(TAG, "核隔離：cdc.rx 同 decode%d 同喺 core %d",
                                     cdc_core, cdc_core);
                        }
                        const esp_err_t rerr = tinyusb_cdcacm_register_callback(
                            TINYUSB_CDC_ACM_0, CDC_EVENT_RX, cdc_rx_notify);
                        ESP_LOGI(TAG, "CDC receiver：core %d、%d 槽 × %d B、RX callback %s",
                                 cdc_core, CDC_RX_SLOTS, CDC_RX_SLOT,
                                 esp_err_to_name(rerr));
                    }
                }
            }
        } else if (b->usb_mode == NC_USB_OTG) {
            ESP_LOGW(TAG, "%s：links[].enable=0 → 唔建立（連緩衝都冇要）", b->usb_link);
        }
#else
        // 沒有 OTG：連 initializer 都不要有 ——
        // 一旦喺 initializer 取 cdc_read/cdc_send 的址，linker 就會拉入 tinyusb（21.7 KB）。
#endif

        int uart_core = -1;
        if (s_uart_rx_region != NULL && s_uart_name != NULL &&
            link_core(s_uart_name, &uart_core)) {
            // 解碼核 = 實際有嘅 decoder 嗰核。bus 的 core、owner_init 的核、
            // producer 的核都由這一個數決定（唔可以同 decoder 索引分家）。
            uart_core = decoder_core(uart_core);
            // 實測：max_read 242 B、slot 峰值 1 格、slot_full 0 → 4×256 就貼身。
            // region 保留 1024（可收 ≤1011 B 的指令；要 4 KB 指令就改 config）。
            link_rx_t rx = { .region = 1024, .chunk = 256, .budget = 8, .slots = 4, .slot = 256 };
            const int uapplied = link_rx(s_uart_name, &rx);   // config 真的寫了幾個 rx 欄位
            const nc4_bus_cfg_t uart_bus = {
                .name = s_uart_name,
                // PUSH：driver 由 owner core 的 producer 讀，讀到就 push + kick（同核）
                // kind=uart：driver 的 read 會阻塞，所以一定要 producer，唔可以 PULL。
                .mode = NC4_BUS_PUSH,
                .core = uart_core,
                .owner_init = uart_owner_init,   // driver 喺 bus 所屬核初始化
                .read = nc_uart_drv_read,
                .rx_region = s_uart_rx_region,
                .rx_buf = s_uart_rx_buf,         // 管理器建好的 STREAM 環
                .rx_region_bytes = rx.region,
                // UART 以前是 NULL（只收不回）。接上之後：
                //   · UART 上的指令會有回覆
                //   · routes[].out 寫 s_uart_name 的轉寄有出口
                // 環仍然 1 KB（零 RAM 成本）→ 4 KB 轉寄會阻塞 ~44 ms，見 tx-path-design §4。
                .send = uart_link_send_bus,
                .send_arg = (void *)s_uart_name,   // 呢條 bus 自己的 link 名
                .read_chunk = rx.chunk,
                .budget_per_pass = rx.budget,
                .rx_ring_size = rx.slot,
                .rx_slots = rx.slots,
            };
            nc4_bus_handle_t uart_handle = (nc4_bus_handle_t)0;
            esp_err_t uerr = nc4_bus_add(decoder_for_core(uart_core), &uart_bus, &uart_handle);
            if (uerr == ESP_OK) {
                // producer **唔喺這裡建立**：要等 decode 任務起咗（owner_init 裝 driver）
                // 才可以開始讀。見 nc_task_boot() 之後的說明。
                s_uart_bus = uart_handle;
                nc4_bus_set_cfg_src(uart_handle, uapplied);   // STATUS 的 cfg_src
                const esp_err_t lerr = nc4_link_register(s_uart_name,
                                                     nc_uart_link_adapter, NULL);
                if (lerr == ESP_OK) {
                    // echo 線由呢個 core 的 TX task 擁有（echo 表唔跨核）。
                    const esp_err_t oerr = nc4_link_set_owner(s_uart_name, uart_core);
                    ESP_LOGI(TAG, "link %s owner core %d：%s", s_uart_name, uart_core,
                             esp_err_to_name(oerr));
                }
                // 環大小由 uart_drv 自己的日誌講（佢知道實際值）；呢度以前印
                // UART_TEST_TX_BUF（1024）—— config 寫 16384 都照印 1024，誤導。
                ESP_LOGI(TAG, "link %s 出口：%s", s_uart_name, esp_err_to_name(lerr));
            }
            ESP_LOGI(TAG, "UART bus: %s", esp_err_to_name(uerr));
        } else {
            ESP_LOGW(TAG, "%s：未啟用（links[].enable=0）或冇緩衝 → 唔建立",
                     (s_uart_name != NULL) ? s_uart_name : "(no uart)");
        }

#if CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
        // USB-Serial-JTAG：PULL 模式（read 非阻塞，不需要 producer task）。
        // 名字／region 由 capability 階段決定；組由 B05 寫入 ctx。
        int jtag_core = -1;
        if (b->usb_mode == NC_USB_JTAG && b->usb_link != NULL && s_nc4_rx_region != NULL &&
            b->usb_core != NC4_ROUTE_NONE) {
            jtag_core = decoder_core(b->usb_core);   // 解碼核 = 實際 decoder 嗰核
            link_rx_t rx = { .region = USB_RX_REGION_DEF, .chunk = 256, .budget = 8 };
            (void)link_rx(b->usb_link, &rx);
            const nc4_bus_cfg_t jtag_bus = {
                .name = b->usb_link,
                .mode = NC4_BUS_PULL,
                .core = jtag_core,
                .read = usb_jtag_read,
                .send = usb_jtag_send,
                .rx_region = s_nc4_rx_region,
                .rx_region_bytes = s_nc4_rx_bytes,
                .read_chunk = rx.chunk,
                .budget_per_pass = rx.budget,
            };
            nc4_bus_handle_t jtag_handle = (nc4_bus_handle_t)0;
            const esp_err_t jerr = nc4_bus_add(decoder_for_core(jtag_core), &jtag_bus, &jtag_handle);
            berr = jerr;
            if (jerr == ESP_OK) {
                const esp_err_t lerr = nc4_link_register(b->usb_link, usb_jtag_link_write, NULL);
                ESP_LOGI(TAG, "link %s 出口：%s（core %d）", b->usb_link,
                         esp_err_to_name(lerr), jtag_core);
            }
            ESP_LOGI(TAG, "%s bus: %s（parser %u B、chunk %u）", b->usb_link,
                     esp_err_to_name(jerr), (unsigned)s_nc4_rx_bytes, (unsigned)rx.chunk);
        } else if (b->usb_mode == NC_USB_JTAG) {
            // 只有 USJ 走這條；OTG 已在上面建立，唔好再 warning 誤導。
            ESP_LOGW(TAG, "%s：USJ 未啟用或冇 parser 緩衝 → 唔建立",
                     (b->usb_link != NULL) ? b->usb_link : "usb");
        }
#endif

#if NC_HAS_ETH
        // TCP 傳輸只在 P4（乙太網）且「ETH 真的起來」時建立
        int tcp_core = -1;
        if (!nc_net_lines_enabled() && s_eth_ok && s_tcp_rx_region != NULL &&
            s_tcp_name != NULL && link_core(s_tcp_name, &tcp_core)) {
            tcp_core = decoder_core(tcp_core);   // 解碼核 = 實際 decoder 嗰核
            link_rx_t rx = { .region = 16410, .chunk = 8192, .budget = 8, .slots = 8, .slot = 8205 };
            link_rx(s_tcp_name, &rx);
            const nc4_bus_cfg_t tcp_bus = {
                .name = s_tcp_name,
                .mode = NC4_BUS_PULL,          // pull：decode 喺 bus 所屬核直接 recv（非阻塞）
                .core = tcp_core,
                .read = tcp_nc4_read,          // 只在 PULL 模式使用
                .rx_ring_size = rx.slot,        // 每格剛好一幀（PUSH 模式用；留著等將來）
                .rx_slots = rx.slots,
                .send = tcp_nc4_send,
                .rx_region = s_tcp_rx_region,
                .rx_region_bytes = rx.region,
                .read_chunk = rx.chunk,
                .budget_per_pass = rx.budget,
                .frame_aligned = s_frame_align ? 1 : 0,
            };
            nc4_bus_handle_t tcp_handle = (nc4_bus_handle_t)0;
            esp_err_t terr = nc4_bus_add(decoder_for_core(tcp_core), &tcp_bus, &tcp_handle);
            ESP_LOGI(TAG, "NC4/TCP bus: %s", esp_err_to_name(terr));
            s_tcp_nc4_bus = tcp_handle;
            if (terr == ESP_OK) {
                s_tcp_tx_lock = xSemaphoreCreateMutex();   // 跨核轉寄的整幀獨佔
                const esp_err_t lerr = nc4_link_register(s_tcp_name, tcp_link_write, NULL);
                ESP_LOGI(TAG, "link %s 出口：%s", s_tcp_name, esp_err_to_name(lerr));
            }
            ESP_LOGW(TAG, "NC4/TCP：PULL（decode 喺 bus 所屬核讀 socket）%s",
                     s_frame_align ? "，frame-aligned" : "");
        }
#endif
        ESP_LOGI(TAG, "NC4 通道: %s", esp_err_to_name(berr));
        // ESP-NOW 要喺 nc_task_boot() 之前初始化：WiFi 要一段連續 internal RAM。
        // 等 lvgl_loop 起咗先 call，heap 得 ~63K（largest < WiFi 要求）→ ESP_ERR_NO_MEM。
        // 而且要喺 link_audit()／link_apply_fwd_staging() 之前：佢登記 "ESPNOW"
        // link 之後，outbound → ESPNOW 的轉寄出口才存在（router 的 route 早就 set）。
        {
            const esp_err_t nerr = nc4_espnow_boot(s_decoder[0]);
            ESP_LOGW(TAG, "ESP-NOW boot：%s%s", esp_err_to_name(nerr),
                     nc4_espnow_ready() ? "（ready）" : "");
        }
        link_audit();     // routes[].out 的 link 名逐個對出口（未建立 → 開機就講）
        // 轉寄 staging 要在 echo 之前：staging 用 4 格（放得落完整幀），echo 只會
        // 沿用已存在的 queue（唔會縮返做 2 格）。反過來就會令轉寄出口只有 2 格。
        link_apply_fwd_staging();
        link_apply_echo();  // 半雙工回音抑制（config links[].echo）：所有出口都登記完才套

        // 本機來源 `nctx`（routing.md §2.1）：定時排程是第一個 producer。
        // 出口由 config 的 `{ "in": "nctx", "out": [...] }` 決定。
        s_nctx_bus = nctx_bus_setup();
        if (s_nctx_bus != NULL) {
#ifndef NC_TASK_NO_SCHEDULE
            (void)nc_schedule_bind_bus(s_nctx_bus);
#endif
            nc4_bus_set_local(s_nctx_bus);
        }
        s_outbound_bus = outbound_bus_setup();
        if (s_outbound_bus != NULL) {
            nc4_bus_set_outbound(s_outbound_bus);
        }
        // 任務已經由各模組在 start 時登記（decode0/1、ncm、log）；
        // 這裡只負責「依 layer 啟動」，不再手動 xTaskCreate 任何 loop。
        nc_task_boot();
        MAIN_HWM("post-boot");

        // 安排階段（B10 前半）只準備 link TX queue／buffer；runtime task 一律等
        // nc_task_boot() 之後才建立 —— 同下面 UART producer 同一個理由：
        // decode／planner 未起之前唔應該有 task 搶 CPU（2026-12-01 真機踩過：
        // 喺安排階段建 prio 3 task，佢即刻 preempt，見到未賦值的 l->tx_q → assert）。
        nc4_link_start_txq_all();

        // 節點公告（0x1002）：links／TX task 都起好之後廣播一次。
        // 唔係 runtime task、唔阻塞：只係將一幀交去每條出口。
        nc4_discovery_announce();

        // producer 一定要喺 decode 起咗之後才建立：
        //   decode 的 entry 會跑 owner_init（裝 UART driver）才開始等；
        //   太早建立 producer，佢會喺「driver 未好」時自旋，而且優先級一旦高過
        //   decode 就會把整個核餓死（實測：開機停在 USB 已列舉、但冇任何回應）。
        // prio 由 nc4_bus_start_producer 夾到 decode 之下（不變式寫在那裡）。
        if (s_uart_bus != NULL) {
            // producer 只做「等第一個 byte → 搬走環裡有的 → push」：實測 884 B。
            // 以前是 4096，純粹是照 decode 的數字抄過來。
            const esp_err_t perr = nc4_bus_start_producer(s_uart_bus, "uart.rx",
                                                 NC_PRIO_PRODUCER, 1536);
            ESP_LOGI(TAG, "UART producer: %s", esp_err_to_name(perr));
        }
    }
    // 即使只有 HTTP（冇 decoder）都要開 web service。
    if (nc_net_lines_enabled()) {
        const esp_err_t nerr = nc_net_lines_start();
        ESP_LOGW(TAG, "net lines start：%s", esp_err_to_name(nerr));
    }
    nc_net_raw_start_if_configured();
    return ESP_OK;
}

// 開機階段：account
static esp_err_t ph_account(void)
{
    // ── 開機帳：所有初始化／任務都起完之後，實際仲剩幾多 ──
    // 兩個數字要分開睇：
    //   free     = 現在仲可以 malloc 幾多（會隨任務／連線變動）
    //   largest  = 最大連續塊（決定「仲配唔配到一個大緩衝」）
    {
        const size_t in_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        const size_t in_big = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
        const size_t ps_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        const size_t ps_big = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
        ESP_LOGW(TAG, "開機剩餘：內部 %u B（最大連續 %u）｜PSRAM %u B（最大連續 %u）",
                 (unsigned)in_free, (unsigned)in_big, (unsigned)ps_free, (unsigned)ps_big);
    }

    return ESP_OK;
}

// ── boot-loop guard（2026-11-29）──
// 連續 3 次「開機 20 秒內就死」→ 安全模式：只起 nc4／net／trigger_task，
// pixel／render／ncm 全部跳過，保證 USB NC4 仲活住、可以 OTA 救返。
// 開機 20 秒冇死就清 guard。
#define BOOT_GUARD_MAGIC 0xB0070000u
RTC_NOINIT_ATTR static uint32_t s_boot_guard;
static esp_timer_handle_t s_guard_timer;

static void boot_guard_ok(void *arg)
{
    (void)arg;
    s_boot_guard = BOOT_GUARD_MAGIC;
}


void app_main(void)
{
#ifdef NETCORE_MINIMAL
    ESP_LOGI(TAG, "MINIMAL build start");
    int64_t prev = esp_timer_get_time();
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        int64_t now = esp_timer_get_time();
        ESP_LOGI(TAG, "t=%lld dt=%lld", (long long)now, (long long)(now - prev));
        prev = now;
    }
#endif

    // 讀 config 之前先用 build-time wiring 的預設 TFT BL pin 做最早關背光；
    // config load 後 ph_storage 會再用實際 hardware.json 一次（見 helper）。
    tft_backlight_early_off(nc_cfg_defaults_hardware());
    rmt_tx_data_early_low(nc_cfg_defaults_hardware());

    // 只計「真係早死」（panic／中斷 WDT／任務 WDT／WDT／brownout）的 reset。
    // 以前每 boot 都 ++，結果 lab 連環 reboot（OTA、改 config、量測）三次就誤入
    // 安全模式，pixel 任務全部跳過（2026-11-30 實測踩過）。軟件 reset／上電唔計。
    const esp_reset_reason_t rr = esp_reset_reason();
    const bool prev_early_death = (rr == ESP_RST_PANIC || rr == ESP_RST_INT_WDT ||
                                   rr == ESP_RST_TASK_WDT || rr == ESP_RST_WDT ||
                                   rr == ESP_RST_BROWNOUT);
    if ((s_boot_guard & 0xFFFF0000u) != BOOT_GUARD_MAGIC) {
        s_boot_guard = BOOT_GUARD_MAGIC;
    }
    if (prev_early_death) {
        s_boot_guard++;
    }
    const bool safe_mode = ((s_boot_guard & 0xFFFFu) >= 3u);
    nc_task_set_safe_mode(safe_mode);
    if (safe_mode) {
        ESP_LOGW(TAG, "安全模式（連續 %u 次早崩，reset_reason=%d）：跳過 pixel／render／ncm，等 OTA",
                 (unsigned)(s_boot_guard & 0xFFFFu), (int)rr);
    }
    const esp_timer_create_args_t guard_args = { .callback = boot_guard_ok };
    if (esp_timer_create(&guard_args, &s_guard_timer) == ESP_OK) {
        (void)esp_timer_start_once(s_guard_timer, 20ULL * 1000ULL * 1000ULL);
    }

    // ── ⓪ 晶片能力 → 預設形狀（**一定要早過任何 config 讀取**）──
    // 真正讀 config 是 ph_storage；但「缺檔／缺欄位時用什麼」是在第一次
    // nc_cfg_defaults_system() 被叫到時砌的。所以先把「這顆晶片有冇 USB、
    // 用 CDC 還是 usb_jtag、幾多核」告訴預設，之後 ph_storage 讀到的
    // 就是一份「出廠就用得到原生 USB」的 config。
    // 晶片能力的真相 = ports/hardware/_chips/<chip>.json；ncportgen 把它編成
    // nc_port_chip()。舊的 nc_cfg_chip.c 只在「這塊板沒有 generated chip」時當 fallback。
    s_chip = nc_port_chip();
    if (s_chip == NULL) {
        s_chip = nc_cfg_chip_find(CONFIG_IDF_TARGET);
    }
    if (s_chip == NULL) {
        // 未知晶片（表裡未有）：用**編譯期能力**砌一個臨時表，唔盲猜 CDC。
        // 規則同晶片表一致：有 USJ 就用 USJ（所有人的預設）；冇 USJ 才用 OTG；
        // 兩樣都冇 → 冇 USB。這樣「新 target 未入表」不會靜靜預設成 OTG。
        static nc_cfg_chip_t s_unknown_chip;
        s_unknown_chip.id = CONFIG_IDF_TARGET;
        s_unknown_chip.cores = (uint8_t)NC_CORE_COUNT;
#if CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
        s_unknown_chip.usb_serial_jtag = true;
        s_unknown_chip.usb_link = "usb_jtag0";
        s_unknown_chip.usb_kind = NC_LINK_USBJTAG;
#if NC_HAS_USB
        s_unknown_chip.usb_otg = true;
#endif
#elif NC_HAS_USB
        s_unknown_chip.usb_otg = true;
        s_unknown_chip.usb_link = "cdc0";
        s_unknown_chip.usb_kind = NC_LINK_CDC;
#endif
        s_chip = &s_unknown_chip;
        ESP_LOGW(TAG, "晶片 %s 不在 nc_cfg_chip.c 的表裡 → 用編譯期能力推預設（USB=%s）",
                 CONFIG_IDF_TARGET, (s_chip->usb_link != NULL) ? s_chip->usb_link : "冇");
    }
    nc_cfg_defaults_set_chip(s_chip);
    ESP_LOGI(TAG, "晶片能力：%s｜%u 核｜USB=%s｜OTG=%d USJ=%d%s",
             s_chip->id, (unsigned)s_chip->cores,
             (s_chip->usb_link != NULL) ? s_chip->usb_link : "冇",
             s_chip->usb_otg ? 1 : 0, s_chip->usb_serial_jtag ? 1 : 0,
             s_chip->usb_shared_phy ? "（共用 PHY：OTG/USJ 二選一）" : "");

    // 開機階段表：**順序就是資料**。加一步就在這裡加一行，
    // 唔需要再記住「它應該放喺邊」。計時與結果由 boot.c 負責。
    // 開機階段的**契約**：一張表睇完「有什麼、先後、誰要等誰」。
    //   needs／gives = 依賴（執行器驗；缺了就 SKIP 並講明缺什麼）
    //   次序仍然由這張表的行序決定 —— 但現在改錯次序，契約會喊。
    //   第六階段 pool 已於 2026-11-14 整組移除（nc4.pool 冇任何用戶）。
    //   2026-11-17 把後面的階段全部前移一號 → 現在 B01–B11 連號、冇空號
    //   （見 naming.md §7.3）；之後加減階段照樣順移，唔好再留空號。
    // 加一步：這裡加一行 + 寫一個 ph_*；搬資料：ctx 加欄位（見 boot.h 的三層說明）。
    static const nc_boot_stage_t stages[] = {
        // ID    name             needs                                        gives                           fn
        { "B01", "banner+nvs",   0,                                           NC_CAP_NVS,                      ph_boot, false },
        { "B02", "storage+cfg",  NC_CAP_NVS,                                  NC_CAP_STORAGE | NC_CAP_CONFIG,  ph_storage, false },
        { "B03", "capability",   NC_CAP_CONFIG,                               NC_CAP_CORES | NC_CAP_USB,       ph_capability, false },
        { "B04", "hwcheck",      NC_CAP_CONFIG,                               0,                               ph_hwcheck, false },
        { "B05", "hardware",     NC_CAP_CONFIG,                               NC_CAP_ROUTER,                   ph_hardware, false },
        { "B06", "declare",      NC_CAP_CONFIG | NC_CAP_CORES | NC_CAP_USB | NC_CAP_ROUTER,
                                                                             NC_CAP_DECLARED,                 ph_declare, false },
        { "B07", "commit",       NC_CAP_DECLARED,                             NC_CAP_PLAN,                     ph_commit, false },
        { "B08", "start",        NC_CAP_PLAN | NC_CAP_CONFIG,                 NC_CAP_TASKS,                    ph_start, false },
        { "B09", "usb",          NC_CAP_USB | NC_CAP_ROUTER,                  0,                               ph_usb, false },
        { "B10", "channels",     NC_CAP_TASKS | NC_CAP_USB | NC_CAP_ROUTER,   NC_CAP_CHANNELS,                 ph_channels, false },
        { "B11", "account",      0,                                           0,                               ph_account, false },
    };
    (void)nc_boot_run(stages, NC_BOOT_COUNT(stages));

    // ── 開機完成：主任務只剩心跳 ──
    // 佢**唔係**開機階段（永遠唔會返回）。以前混喺 app_main 尾部，
    // 令 app_main 睇落好似「跑完就完」，其實係一條無限迴圈。
    const TickType_t period = pdMS_TO_TICKS(1000);
    TickType_t last_wake = xTaskGetTickCount();
    int64_t prev_us = esp_timer_get_time();

    for (;;) {
        vTaskDelayUntil(&last_wake, period);

        nc_cfg_cache_tick();          // Task F：cfg cache 背景寫入（miss 後一秒內完成）

        int64_t now_us = esp_timer_get_time();
        int64_t dt_us = now_us - prev_us;
        prev_us = now_us;

        // 心跳跟**系統狀態** log_debug_mode（system.json／0x1103 STATUS_SET），
        // **預設 0＝關**；設 1 即時開（全部等級＋8 KB 環），再設 0 即時關。
        //   python tools/nc4.py ... raw 0x1103 <str_u16len('{"System":{"log_debug_mode":1}}')+01>
        // 平常的存活證據用 status sys 的 up_s／task 的 loops。
        uint8_t log_lv = NC_LOG_LEVELS_QUIET;
        nc_log_get_levels(&log_lv);
        if (log_lv == NC_LOG_LEVELS_FULL) {
            ESP_LOGI(TAG, "t=%" PRId64 " us  dt=%" PRId64 " us  heap=%" PRIu32,
                     now_us, dt_us,
                     (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        }
    }
}
