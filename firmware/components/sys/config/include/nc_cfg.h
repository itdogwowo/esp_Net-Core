// 分層設定：一個層一個檔（/data/config/<layer>.json），一個層一個 struct。
//
// 三個階段（不要混在一起）：
//   seed  —— 分區空白時，用「最基礎的形狀」產生第一份 JSON（一次性）
//   load  —— 開機讀一次，JSON → struct；之後全系統只讀 struct
//   save  —— 用戶明確要求時，struct → JSON（目前只有「補值」，全量寫入下一步）
//
// 規則（2026-11-06 定案）：
//   · **預設不是常駐覆蓋層**：寫完底座之後 JSON 就是唯一真相。
//   · 缺檔 → 重建底座；壞檔 → 整層用預設（RAM），**唔改用戶的檔**。
//   · 缺欄位／型別錯／超範圍 → 用預設（RAM），只計數。
//   · firmware 只會寫「用戶無法掌握」的值（cID 由 MAC 推導、tasks 補條目）。
//   · 所有設定都是**重啟後才生效**。
#pragma once

#include <stdbool.h>

#include "cJSON.h"
#include "esp_err.h"
#include "nc_cfg_chip.h"
#include "nc_cfg_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct cfg_file cfg_file_t;

// ───────────────────────── 檔案（低階） ─────────────────────────

// 開檔並解析；"system" → /data/config/system.json。
// exists 非 NULL 時回報「檔案本身在不在」（用來分辨「缺檔」同「壞檔」）。
cfg_file_t *nc_cfg_open_ex(const char *layer, bool *exists);
cfg_file_t *nc_cfg_open(const char *layer);
void nc_cfg_close(cfg_file_t *cfg);
const cJSON *nc_cfg_root(const cfg_file_t *cfg);

const char *nc_cfg_str(const cJSON *root, const char *key, const char *def);
int nc_cfg_int(const cJSON *root, const char *key, int def);

// 補值：把 key 設成字串並寫回（先 .tmp 再 rename，舊檔留 .bak）。
// 只用在「用戶無法掌握」的資訊（目前是 cID）；不重排其他內容。
bool nc_cfg_set_string(const char *layer, const char *key, const char *value);

// 補條目：把一個 JSON 物件插進 array 尾端（保留原排版，只加不改）。
// 用於 tasks.json：固件有、config 沒有的任務。
bool nc_cfg_append_obj(const char *layer, const char *array_key, const char *obj_json);

// ───────────────────────── 型別化（struct = schema） ─────────────────────────

// 預設（最基礎的形狀）。指標有效期限 = 程式執行期。
const nc_system_cfg_t *nc_cfg_defaults_system(void);
const nc_tasks_cfg_t  *nc_cfg_defaults_tasks(void);
const nc_resources_cfg_t *nc_cfg_defaults_resources(void);
const nc_hardware_cfg_t *nc_cfg_defaults_hardware(void);

// driver 層（build-time driver.json）宣告的燈鏈。NULL = 這塊板冇宣告
// （或 present=0）→ render 用 CONFIG_NETCORE_PIXEL_*，行為跟舊版一樣。
// 由 tools/ncportgen.py 生成 nc_port_led()；host test 冇生成檔時回 NULL。
const nc_led_cfg_t *nc_cfg_defaults_led(void);

// USB hardware.json 的 USB.list[index] → internal link kind（NC_LINK_CDC／USBJTAG）；
// 0xFF = 這塊板冇這條 USB port。
uint8_t nc_cfg_usb_default_kind(uint8_t idx);

// 這塊板有沒有 build-time 產生的硬體預設（nc_port.c）？
// 有 → /data/config/hardware.json 缺失不算 degraded（generated 表就是出廠預設）。
bool nc_cfg_hw_has_port_defaults(void);

// 告訴預設「現在是哪顆晶片」：有 USJ 的用 usb_jtag、只有 OTG 的用 CDC、
// boot 期間順便累計的原始 JSON hash（同名+NUL+內容；**唔使再重讀檔**）。
// 次序 = nc_cfg_boot() 開檔次序（system、hardware、tasks、resources、driver）。
void     nc_cfg_raw_hash_begin(void);
void     nc_cfg_raw_hash_end(void);
uint32_t nc_cfg_raw_hash(void);         // 全部 layer（state.ncst 的 src_hash 用）
uint32_t nc_cfg_raw_hash_hw_drv(void);  // 只 hardware+driver（同 ncportgen cfg hash 對）
uint16_t nc_cfg_raw_hash_files(void);   // 累計到幾個檔

// 單核板唔砌 decode1。**要在 nc_cfg_boot() 之前呼叫**（main 在 app_main 最前面做）。
// chip = NULL 或未知 → 保守用「CDC + 2 核」（跟舊行為一致）。
// 已載入的 config 不受影響：這只改「缺檔／缺欄位時」的預設。
void nc_cfg_defaults_set_chip(const nc_cfg_chip_t *chip);

// 依 kind 給一條 link 的 rx 預設（config 只寫 name/kind/enable 時用）。
void nc_cfg_rx_default(nc_link_kind_t kind, nc_link_rx_t *rx);

// 純解析：cJSON root → struct（起點是預設）。root = NULL → 全部預設、missing=1。
// 抽出來是為了 host test 可以不用檔案系統直接驗。
esp_err_t nc_cfg_apply_system(const cJSON *root, nc_system_cfg_t *out, nc_cfg_stat_t *st);
esp_err_t nc_cfg_apply_tasks(const cJSON *root, nc_tasks_cfg_t *out, nc_cfg_stat_t *st);
esp_err_t nc_cfg_apply_resources(const cJSON *root, nc_resources_cfg_t *out, nc_cfg_stat_t *st);
esp_err_t nc_cfg_apply_hardware(const cJSON *root, nc_hardware_cfg_t *out, nc_cfg_stat_t *st);
esp_err_t nc_cfg_apply_devices(const cJSON *root, nc_devices_cfg_t *out, nc_cfg_stat_t *st);

// 開機載入一次（永遠回 ESP_OK：最差 = 全部預設）。
// hw_base_json = build-time 的 wiring.json；用戶 /data/config/hardware.json 逐欄位覆蓋。
esp_err_t nc_cfg_boot_ex(const char *hw_base_json, size_t hw_base_len);
esp_err_t nc_cfg_boot(void);

// 之後全系統只讀這些。
const nc_system_cfg_t *nc_cfg_system(void);
const nc_tasks_cfg_t  *nc_cfg_tasks(void);
const nc_resources_cfg_t *nc_cfg_resources(void);
const nc_hardware_cfg_t *nc_cfg_hardware(void);
// 應用硬件（device）層：/data/config/devices.json（runtime 可改；缺檔 → present=false，
// render 會退回 build-time generated 的 nc_port_led()）。
const nc_devices_cfg_t *nc_cfg_devices(void);
// **只准開機階段**（B02 之後、B05 之前）用：state 套用 override 時要改 cfg。
// 執行期一律用上面的 const 版本（唔好喺 task 入面改 cfg）。
nc_system_cfg_t   *nc_cfg_system_mut(void);
nc_hardware_cfg_t *nc_cfg_hardware_mut(void);
nc_devices_cfg_t  *nc_cfg_devices_mut(void);

const nc_cfg_stat_t   *nc_cfg_stat_of(const char *layer);   // "system" / "tasks" / "resources"

// ───────────────────── 核數收斂：單核板的「兩核 → 一核」 ─────────────────────
// config 是按「最多幾多核」寫的（S3 的 system.json 寫 decode1）；同一份檔搬到
// 單核板（C3／C6／H2）時，要在同一個地方收斂成硬體真的有的核數。
//
// **為什麼在 config 層做**：這是「用戶的要求 vs 硬體的事實」的決定，唔應該由每個
// 消費者（router、decoder 個數、任務管理器、USB 服務組）各自再夾一次 —— 那樣同一個
// 決定會喺四個地方各判一次、各印一句，時間同講法都唔同。
//
// 收斂的兩件事（cores < 2 時）：
//   · routes[].out[] 的 decode1 → decode0
//   · tasks[].affinity 的 core1 → core0（兩核的任務併成一核；(1,1) 亦只留 core0）
// 只改 RAM 裡的 struct，**唔寫返 /data/config**：檔案永遠是用戶那一份，
// 每塊板各自按自己的核數開機（換板、換 build 都唔會改到用戶的設定）。
typedef struct {
    uint8_t routes;   // 幾條 route 的 decode1 被收斂
    uint8_t tasks;    // 幾條任務的 affinity 被搬到 core0
} nc_cfg_merge_t;

// 純函數（host test 用）：對任意兩份 struct 收斂。cores >= 2 → 全 0、一個 byte 都唔改。
// sys／tasks 可以傳 NULL（只想處理其中一層）。
nc_cfg_merge_t nc_cfg_merge_cores_in(nc_system_cfg_t *sys, nc_tasks_cfg_t *tasks,
                                     int cores);

// 對這次開機載入的 config 套用同一件事（B03 capability 呼叫一次）。
nc_cfg_merge_t nc_cfg_merge_cores(int cores);

// link kind 的字串名（"cdc" / "usb_jtag" …）；只給 log／STATUS，不參與解析。
const char *nc_cfg_kind_name(nc_link_kind_t kind);

// 字典欄位的「數值 → 字串」方向；只給 log／STATUS。
const char *nc_cfg_iface_name(uint8_t iface);      // nc_iface_t
const char *nc_cfg_service_name(uint8_t service);  // nc_service_t
const char *nc_cfg_mem_name(uint8_t mem);          // nc_mem_t
const char *nc_cfg_phy_name(uint8_t phy);          // nc_phy_type_t

// 查一條 link / 一列 route（找不到回 NULL）
const nc_link_cfg_t  *nc_cfg_link(const char *name);
const nc_route_cfg_t *nc_cfg_route(const char *name);

// 一層的載入結果是否「有問題」（缺檔／壞檔）—— 給 degraded 用。
bool nc_cfg_layer_bad(const char *layer);

// STATUS 用：{"sys":{"miss":0,"bad":0,"def":0,"inv":0,"unk":0},"tasks":{...}}
void nc_cfg_json(char *buf, size_t cap);

#ifdef __cplusplus
}
#endif
