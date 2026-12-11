// 模組載入器（ncm）—— 三層裡的中間那層：政策 + 實例表。
//
// 三層（見 docs/03_notes/ncm-loader.md §10）：
//   wasm   runtime 能力（init / instantiate）      boot 內單例
//   ncm    政策：arena + live 指標 + 看門狗 + task  boot → 可停   ← 這支
//   module 一個模組                                 載入 → 卸載  ← 實例表，不是服務
//
// 為什麼 module 不是服務：服務註冊表是 boot-time 扁平清單、沒有卸載語義；
//   模組是 runtime 產生的，50 個模組 = 50 個服務項。註冊表存 ID，實例隨時增減
//   （同 rx-architecture.md 的結論）。
//
// 檔案系統就是模組的註冊表：/data/pixel/effects/*.nce、/data/tasks/*.nct
// 就是「有哪些模組」。
//
// v1：每個 .nct / .nce 可以帶 manifest（nc_ncd.h）宣告「我是什麼、跑哪一核、
//     要多少記憶體」。載入時解碼 → 驗證 → 用 nc_task_attach() 登記成租戶。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "nc_meta.h"
#include "nc_mod_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

// arena 上限（從 nc_plan 要；PSRAM 優先）。載入時再依模組的 mem_bytes 切。
#define NC_MOD_ARENA_MAX   (512 * 1024)
#define NC_MOD_MAX_MODULES 8
#define NC_MOD_NAME_MAX    24
#define NC_MOD_PATH_MAX    80
#define NC_MOD_MAX_CMDS    8      // manifest 最多宣告幾條指令（模組層另有上限）

// 載入器（政策）＝載入／卸載／選用／預算；真正「跑」插件係 nc_plugin（sw/plugin）。
typedef struct nc_mod nc_mod_t;

// ── 生命週期 ──
// ① 初始化（commit 之後、task start 之前）。arena 由 plan 給。
esp_err_t nc_mod_init(void *arena, size_t bytes);
// ② 掃目錄把找到的 .nct / .nce 載入（此時 FAT 仍歸裝置）
int nc_mod_scan(const char *dir);

// render task 會跑在哪一核（module 宣告的 core 必須跟它一致，除非寫 -1）。
// 在 nc_mod_init 之前呼叫；main 的 ncm 模組用這個介面固定排程。
void nc_mod_set_task_placement(int core, int prio);
int  nc_mod_task_core(void);
// 目前 live 模組的幀週期（ms）；沒有 manifest 就回預設 10 ms。
uint32_t nc_mod_period_ms(void);

// ── 實例操作 ──
esp_err_t nc_mod_load(const char *path);
esp_err_t nc_mod_select(const char *name);      // NULL = 停止
esp_err_t nc_mod_unload(const char *name);

// ── 生命週期（用家定案 2026-11-29）──
// 啟動 → 運行 → 停止 → 關閉；外部只可以喺呢四個之間轉，唔干涉模組內部執行。
typedef enum {
    NC_MOD_ST_DECLARED = 0,   // 已掃描／已開插件，未 start
    NC_MOD_ST_STARTED  = 1,   // start 咗，未跑第一格
    NC_MOD_ST_RUNNING  = 2,   // 跑過至少一格
    NC_MOD_ST_STOPPED  = 3,   // 停止（保留狀態，可再 start）
    NC_MOD_ST_CLOSED   = 4,   // 已卸載
} nc_mod_state_t;

// core：-2 用模組自述／-1 不限／0／1 指定；-1／0／1 係「外部決定」。
esp_err_t nc_mod_start(const char *name, int core);
esp_err_t nc_mod_stop(const char *name, uint32_t wait_ms);
esp_err_t nc_mod_close(const char *name);
nc_mod_state_t nc_mod_state(const char *name);
nc_mod_t  *nc_mod_live(void);
// 這顆晶片吃的 AOT target（NC_MOD_TARGET_*）；0 = 未知（只收 wasm）。
// loader 用它擋錯架構的 AOT；host 測試會覆寫。
int       nc_mod_arch_target(void);

// 解碼後的宣告（給狀態與診斷看；host 測試也會用）
typedef struct {
    bool     has_manifest;
    uint16_t ver;          // manifest 版本（1 = 舊；2 = 統一 ABI）
    uint8_t  kind;         // NC_NCD_KIND_*
    int      core;         // -1 = 不限
    int      layer;
    int      prio;
    uint32_t stack;
    uint32_t px;
    uint32_t budget_us;
    uint32_t mem_bytes;
    int      ncmds;
} nc_mod_decl_t;
bool nc_mod_decl(const nc_mod_t *ncm, nc_mod_decl_t *out);
// 按名查已載入模組的宣告（state／stack／core 診斷用）
bool nc_mod_decl_of(const char *name, nc_mod_decl_t *out);
bool nc_mod_cmd_at(const nc_mod_t *ncm, int i, uint16_t *cmd);

// ── 掃描階段：只讀檔頭 + manifest，不碰 payload / arena ──
// 這是「先掃描、再讀 tasks.json、合併、最後啟動」的那個掃描。
typedef struct {
    char     name[NC_MOD_NAME_MAX];
    uint8_t  fmt;          // NC_MOD_FMT_*
    uint32_t target_id;
    nc_mod_decl_t decl;
    uint16_t cmds[NC_MOD_MAX_CMDS];
    nc_meta_t meta;        // 自我描述（name / desc / usage / requires / provides）
} nc_mod_probe_t;
esp_err_t nc_mod_probe(const char *path, nc_mod_probe_t *out);

// ── 開機框架：掃描 → 合併 tasks.json → 載入 ──
// ① 掃描：只讀 header + manifest，不碰 payload / arena（B06 declare 之前）。
// ② 合併：對 tasks.json；缺的補 [0,0]，已有的套 level / affinity。
// ③ 載入：commit + start_all 之後，逐個載入 payload 並 attach。
#define NC_MOD_MAX_ENTRIES 16

typedef struct {
    char           path[NC_MOD_PATH_MAX];
    nc_mod_probe_t probe;
    int            level;      // 合併後：-1 = 停用
    int            aff[2];     // 合併後：[core0, core1]
    bool           enabled;    // level >= 0 && (aff[0] || aff[1])
} nc_mod_entry_t;

typedef struct {
    nc_mod_entry_t entries[NC_MOD_MAX_ENTRIES];
    int            count;
    int            bad;        // 被拒的檔案數
    size_t         bytes;      // 掃到的檔案總大小（payload+容器），用嚟計 arena
} nc_mod_scan_t;

// 掃一個目錄，append 到 out（不 reset）。回傳成功加入的數量。
int nc_mod_scan_dir(const char *dir, nc_mod_scan_t *out);
// 由 caller 提供的絕對 path 清單 append 到 out；唔 opendir。
// state index／task manager 用：自己決定要邊幾個 .nct／.nce，再交 ncm probe。
int nc_mod_scan_paths(const char *const *paths, size_t n, nc_mod_scan_t *out);
// 掃 /data/pixel/effects + /data/tasks，reset 後重新填。
int nc_mod_scan_all(nc_mod_scan_t *out);
// 分組掃描（2026-11-30：「任務管理器叫 ncm 掃 .nct；效果器叫 ncm 掃 .nce」）
int nc_mod_scan_tasks(nc_mod_scan_t *out);     // /data/tasks + /data/lab/tasks
int nc_mod_scan_effects(nc_mod_scan_t *out);   // /data/pixel/effects + /data/lab/effects
// 把掃描結果合併進 tasks.json（只加不改），並把 level / affinity 寫回 entry。
int nc_mod_merge_cfg(nc_mod_scan_t *scan);
// 依掃描結果載入 payload（commit + start_all 之後）。
int nc_mod_load_all(const nc_mod_scan_t *scan);
// 把掃描結果的 provides / requires 加進 nc_res 表（B06，nc_res_build 之後）。
int nc_mod_declare_res(const nc_mod_scan_t *scan);
// arena 要幾大：掃到幾多就宣告幾多（＋每模組 1 KB overhead、32 B 對齊），
// 夾在 [NC_MOD_ARENA_MIN, NC_MOD_ARENA_MAX]。冇模組 → MIN（唔再無條件 512 KB）。
#define NC_MOD_ARENA_MIN (32u * 1024u)
size_t nc_mod_arena_bytes(const nc_mod_scan_t *scan);

// 指定 level 的載入（nc_mod_load 是 level=5 的包裝）。
esp_err_t nc_mod_load_ex(const char *path, int level);

// ── task ──
void nc_mod_task(void *arg);          // FreeRTOS 迴圈（host 測試不編）
uint32_t nc_mod_tick(void);           // 一幀：退休 + render + 預算；host 測試直接呼叫

// 每 tick step 完之後叫一次（給上層把 framebuffer 交出去，例如 .nce 值流）。
// plugin 係插件把手（opaque），上層自己轉做 nc_plugin_frame()。
typedef void (*nc_mod_tick_hook_t)(void *plugin);
void nc_mod_set_tick_hook(nc_mod_tick_hook_t fn);
uint32_t nc_mod_frame_id(void);

// ── 狀態 / 診斷 ──
// info：物件本身 {"arena":…}（給 provide 用）
// status：加上 "ncm": 前置（給 STATUS_GET 用）
size_t nc_mod_info_json(char *buf, size_t cap);
size_t nc_mod_status_json(char *buf, size_t cap);

// ── 效果參數（2026-12-03／12-04 v2：可變長度）──
// 標準 slot 0..5 由 firmware 內建；extras（slot 6..count-1）由模組**自述**：
// 模組喺一個 OUT region（name_id = NC_MOD_PARAMS_SCHEMA_ID）寫入名／type／範圍，
// host 喺 load 時讀一次、copy 入 host RAM（動態 array）。名永遠唔入熱路徑
// （runtime 只讀 slot）；JSON 用名 → 靠這份「字典表」的次序映射 slot。
// slot 數上限 255（params block 的 u8 count），唔再固定 16。
#define NC_MOD_PARAM_KEY_MAX 16

typedef struct {
    char     key[NC_MOD_PARAM_KEY_MAX];
    uint8_t  type;      // NC_MOD_PARAM_TYPE_*
    uint16_t def;
    uint16_t min;
    uint16_t max;
} nc_mod_param_t;

// 解 extras schema region（純函式；host 測試直接叫）。
//   buf／bytes = schema region
//   out／cap   = 呼叫者的陣列（cap ≤ NC_MOD_PARAMS_MAX_EXTRAS）；out=NULL、cap=0
//                → 只驗證＋數目（唔 copy 名）
//   *n         = extras 個數（0..NC_MOD_PARAMS_MAX_EXTRAS）
// 回 ESP_OK；count／名／type／範圍有問題 → INVALID_ARG／INVALID_SIZE；
// U32 今日未支援 → NOT_SUPPORTED；COLOR 收（值 = 顏色表 ID）。
esp_err_t nc_mod_params_parse(const uint8_t *buf, uint32_t bytes,
                              nc_mod_param_t *out, uint8_t cap, uint8_t *n);

// 目錄（catalog）用：已載入模組的自述（唔存在／冇 params block → false）。
//   head：ok／px／nparam（總 slot 數，含標準 6 個）
//   at(i)：第 i 個 slot 自述（i 0..nparam-1；標準 6 個由 firmware 內建）
bool nc_mod_param_head(const char *name, uint32_t *px, bool *ok, uint8_t *nparam);
bool nc_mod_param_at(const char *name, uint8_t i, nc_mod_param_t *out);

// 效果參數（2026-12-03）：mode JSON 的 params 經 hook 入嚟。
// key = 標準名（pixel_n／speed／reverse／step／spacing／offset）
//       或模組自述的 extra 名（次序 = slot 6..）；值 clamp 入 schema 範圍（W log）。
// 回 ESP_OK；模組唔存在／冇 params block → NOT_FOUND；未知 key → INVALID_ARG。
esp_err_t nc_mod_set_param(const char *name, const char *key, uint32_t value);

#ifdef __cplusplus
}
#endif
