// 任務與任務管理器 —— 這是系統裡「跑東西」的唯一入口。
//
// 對照 mp_Net-Core 的 task.py / task_manager.py：
//   一個 Task  = 身份 + 資源 + 生命週期 + 一到數個 loop
//   TaskManager = 登記 → 宣告資源 → 依 level 啟動 → 依 layer 開 loop → 量測 → 狀態
//
// **task 與 service 是同一件事**（舊版分了兩層，是命名造成的誤會）：
// 兩者都只是「會被管理器啟動、可能跑迴圈、可能吃資源的東西」。
// 所以這裡只有一種單位：`nc_task_t`。差別只剩 kind：
//
//   SYSTEM  韌體的一部分（硬體/通道/指令表），固定順序、不可卸載
//   NORMAL  一般任務（含以前的「服務」）
//   EFFECT  由檔案載入的任務（.nct / .nce），runtime 可 attach/detach
//
// 你只要寫一個 `nc_task_t` 並呼叫 `nc_task_register()`，其餘（plan 宣告、
// loop 建立、層級排序、核心綁定、停止、量測、狀態）都由管理器做。
//
// **指令不在這裡**：NC4 指令是核心執行能力（action），由 decoder 直接持有，
// 開機時註冊一次；任務只負責「把它們恆常化、排程化」（見 docs/03_notes/writing-a-task.md §3.2）。
//
// ⚠️ 執行緒：管理器沒有鎖。開機路徑由 app_main 單執行緒走完；runtime 的
//    attach/detach 目前只從 ncm task 呼叫；status 讀取可能看到「正在搬家」的瞬間
//    （最多少一個/重複一個），不會越界。要從 decode task 直接載入 .nct / .nce 之前先補鎖。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nc_plan.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NC_TASK_MAX        20      // 管理器最多幾個任務
#define NC_TASK_LAYERS     8       // 開機層（0 = 最先）
#define NC_TASK_LOOPS_MAX  3       // 一個任務最多幾個 loop（例：decode 兩核＋LCD encode／out）
#define NC_TASK_MEM_MAX    8
#define NC_TASK_CLAIM_MAX  8
#define NC_TASK_PROV_MAX   8
#define NC_PROVIDE_MAX     24
#define NC_TASK_CORE_ANY   (-1)

typedef enum {
    NC_TASK_SYSTEM = 0,   // 硬體 / driver / 通道 / 指令表：固定順序、不可卸載
    NC_TASK_NORMAL,       // 一般任務（以前的 service 也是這個）
    NC_TASK_EFFECT,       // 檔案載入的任務（.nct / .nce），runtime 可換
    NC_TASK_KIND_COUNT
} nc_task_kind_t;

const char *nc_task_kind_name(nc_task_kind_t kind);
bool nc_task_kind_parse(const char *s, nc_task_kind_t *out);
// 可以由 attach 進來的 kind（system 不行：它由韌體決定、不可卸載）
bool nc_task_kind_is_runtime(nc_task_kind_t kind);

// ── 資源（declare → commit → 由 on_start 接收）──
typedef struct {
    const char *name;        // 全系統唯一："ncm.arena"
    size_t      bytes;
    nc_plan_class_t cls;
    size_t      align;       // 0 → 32
    // ── 2026-11-10（P5 第一刀）：宣告「格 × 格數」──
    // slot_bytes > 0 → 管理器會把它建成一條 nc_buf，並在 on_start 交 `buf` 給你；
    // = 0 → 保持舊行為（只交 ptr/len，由任務自己 nc_buf_at／parser_create_in 接管）。
    uint32_t    slot_bytes;
    uint16_t    n;
    uint32_t    flags;       // nc_buf flags（NC_BUF_F_STREAM / NC_BUF_F_FIFO）
} nc_task_res_t;

struct nc_buf;               // 見 nc_buf.h；用前置宣告避免硬依賴

typedef struct {
    void  *ptr;
    size_t len;
    struct nc_buf *buf;      // 非 NULL = 管理器已按 slot_bytes×n 建好
} nc_task_res_view_t;

// ── 接線宣告（誰要什麼）──
typedef struct {
    const char *id;          // "pin:16" / "bus:spi1" / "display:tft"
    bool exclusive;
} nc_task_claim_t;

// ── 對外提供（別人可以讀什麼）──
typedef enum {
    NC_PROVIDE_BUF = 0,      // 一塊記憶體
    NC_PROVIDE_JSON,         // 即時查詢
    NC_PROVIDE_U32,          // 單一數值
} nc_provide_kind_t;

const char *nc_provide_kind_name(nc_provide_kind_t kind);

typedef struct {
    const char *name;        // 全系統唯一："usb.rx" / "ncm.info"
    nc_provide_kind_t kind;
    const char *desc;
    bool   (*buf)(void **ptr, size_t *bytes);   // BUF：回 false = 目前沒有
    size_t (*json)(char *out, size_t cap);      // JSON
    bool   (*u32)(uint32_t *out);               // U32
} nc_task_provide_t;

// ── 一個 loop（任務的執行單位）──
// 通常一個任務只有一個 loop；nc4 這種「兩核各一個解碼迴圈」才會有兩個。
//
// core 完全由你選（-1 = 不指定）。框架不做「硬體歸屬 → 強制某核」這種事：
//   · USB：TinyUSB 的 ISR 會留在 install 的那一核（通常是 core0），
//     但 tud_task/CDC 讀寫可以跑在另一核 —— 只要「同一時間只有一個 task 呼叫 TinyUSB」。
//   · Flash：寫入時 IDF 會用 IPC 把另一核停住（不是限制你的核，是全局停頓），
//     所以兩個核都能寫，只是別把它放進高頻迴圈。
//   · 共用週邊的互斥屬於 claims[]（宣告「我要獨占 pin:16」），不是靠釘核解決。
typedef struct {
    const char *name;        // FreeRTOS task 名（全系統唯一）
    void (*fn)(void *arg);   // 迴圈本體；用 nc_task_exit_requested() 判斷要不要結束
    void *arg;
    uint32_t stack;
    UBaseType_t prio;
    int core;                // NC_TASK_CORE_ANY / 0 / 1
    int layer;               // 0..NC_TASK_LAYERS-1，小的先啟動
    uint32_t period_ms;      // >0 = 管理器每輪幫你延遲；0 = loop 自己阻塞
    bool run_once;           // 只跑一次（開機自測那種）
    // 系統級 Task Watchdog（ESP-IDF TWDT，5 s、panic）的 **firmware 預設**：
    // true = trampoline 將呢個 OS task 訂閱 TWDT；loop 要定時 call nc_task_beat()
    // （會 esp_task_wdt_reset()）。唔好開喺合法阻塞 >5 s 嘅 loop（例如 paint 的
    // layout build）。NORMAL/EFFECT 任務的 tasks.json 條目可以寫 `"watchdog": true|false`
    // 覆蓋呢個預設（task 層級，套用該 task 全部 loop；唔寫 = 預設 false → 唔監）。
    // SYSTEM 任務唔讀 tasks.json，仍用呢個 firmware 預設。
    // 放喺 task manager 而唔係 UI 自己：所有 loop 都經呢條路，WDT 只有一把。
    bool watchdog;
    // 房東自己話事嘅開關：回 false = 呢個 loop 唔建立（連棧都唔配置）。
    // NULL = 永遠開。config 管唔到 —— 呢個係固件宣告嘅一部分。
    bool (*enabled)(void);
    // true = 呢個 loop 嘅 task stack 由 PSRAM 配（xTaskCreatePinnedToCoreWithCaps）。
    // 內部 SRAM 好緊（CP-F h_int ~20KB），大棧或新 helper loop 放 PSRAM 可以
    // 避免搶走 LVGL task 的 8KB stack；CPU 執行慢少少但呢啲 loop 唔係 hot math。
    bool stack_in_ext;
} nc_task_loop_t;

// ── 一個任務的完整宣告 ──
// 全部欄位都可以留空（NULL / 0），只有 name、kind 必填。
typedef struct nc_task {
    const char *name;        // 全系統唯一
    nc_task_kind_t kind;
    int level;               // 小的先宣告、先啟動
    int order;               // 同 level 的次序（小的先）；0 = 未指定，排最後
    // 「任務」嘅明確定義：firmware/components/tasks/<name>_task 嘅 task component
    // （＋ runtime 掃描 attach 嘅 .nct）。只有 is_task 嘅 s_slots 會自動入
    // tasks.json；main 嘅 nc4／net、tests 嘅 ncm、lab 工具等其他 service 唔算。
    bool is_task;

    // 資源
    const nc_task_res_t *mem; // 靜態需求（可留空）
    int nmem;
    int (*declare)(nc_task_res_t *out, int max);  // 動態需求（照實際硬體算）

    // 接線 / 對外提供（指令不在這裡：動作是 decoder 的事，見 docs）
    const nc_task_claim_t *claims;
    int nclaims;
    const nc_task_provide_t *provides;
    int nprovides;

    // 執行
    const nc_task_loop_t *loops;
    int nloops;

    // 生命週期：資源到手 → on_start；loop 結束 → on_stop
    esp_err_t (*on_start)(const nc_task_res_view_t *res, int nres);
    void (*on_stop)(void);
} nc_task_t;

// ═══════════════════════ 任務管理器 ═══════════════════════
// 「註冊 → 宣告 → 啟動 → 開 loop」四步。開機由 main 依序呼叫；
// runtime 只有 effect 可以 attach / detach。

void nc_task_reset(void);                                   // 清空（重開機用）

// ① 登記一個任務（只登記，不啟動）。重名回 ESP_ERR_INVALID_STATE。
esp_err_t nc_task_register(const nc_task_t *task);

// 任務自己登記（constructor，app_main 之前跑完）：component 有 link 就有這個任務。
// 第一個參數只是 C 識別字（用來命名 constructor），第二個是任務宣告。
#define NC_TASK_AUTO_REG(_tag, _task_expr) \
    static void __attribute__((constructor, used)) _nc_task_reg_##_tag(void) \
    { \
        (void)nc_task_register(_task_expr); \
    }

// 補寫：把「固件有／runtime attach 了、但 tasks.json 沒有」的任務補進去
// （所有 s_slots：NORMAL／EFFECT 可設定；SYSTEM 只係唯讀鏡像）。
int nc_task_sync_cfg(void);

// ② 宣告資源 → nc_plan（同時跑帳本檢查：重名 / 接線）
int nc_task_declare_all(void);

// ③ 資源到手 → on_start → 準備 loop（還不開 loop）
int nc_task_start_all(void);
// 安全模式（boot-loop guard）：跳過 level >= 3 的重任務（pixel／render／ncm），
// 只留 nc4／net／trigger_task，令 USB OTA 仍然救得返。
void nc_task_set_safe_mode(bool on);
// ── 核心讓路閘（per-core；唔係 OTA 專用）──
// 任何「大數據／獨佔」操作（OTA、批量傳輸）可以 hold 住指定核心：
// 其他任務每圈 nc_task_beat() 會收慢 10 ms，申請者自己唔受影響。
// 申請者**必須自己 release**（唔係自動清）；規則罕用，只適合真係要讓路嘅場合。
//   core_mask：bit0 = core0、bit1 = core1
// 三個有意義嘅申請：core0、core1、兩個一齊（mask 組合）。
#define NC_TASK_PAUSE_CORE0 0x1u
#define NC_TASK_PAUSE_CORE1 0x2u
#define NC_TASK_PAUSE_ALL   0x3u

// 排他：同一個核有人 hold 住就申請唔到（回 false）。誰申請誰交還。
bool nc_task_core_pause_hold(uint32_t core_mask);
void nc_task_core_pause_release(uint32_t core_mask);

// ④ 依 layer 開 loop（0 先）。可重複呼叫，已開的跳過。
int nc_task_boot(void);

// ⑤ start_all 之後的一次性回呼：runtime 載入／引擎 init 要等所有 on_start 走完
//    （attach 租戶會插入 registry，唔可以同 start_all 同時走）。
//    component 喺自己 on_start 註冊；main 喺 nc_task_start_all() 之後叫 run 一次。
#define NC_TASK_POST_MAX 4
typedef void (*nc_task_post_fn)(void);
esp_err_t nc_task_post_register(nc_task_post_fn fn);
void      nc_task_post_run(void);

// 反向：停 loop → on_stop → 收回 provide
void nc_task_stop_all(void);

// ── runtime（只有 kind = EFFECT）──
// attach：檢查 → 登記 → on_start → 直接開 loop。
// 記憶體：plan 已 commit，runtime 任務請留空 mem[]；要用記憶體就從父層 arena 切。
esp_err_t nc_task_attach(const nc_task_t *task);
// Runtime .nct：帶入 tasks.json 已解密嘅租約值（level／affinity／prio）。
// aff 兩個 bit 必須 0/1 而且唔可以 (1,1)（[0,0] = 已登記但唔開 loop）。
// 之前 runtime slot 由 insert_slot() 清 0 → cfg_aff=(0,0) → prepare_loops() 永遠
// enabled=false；呢個入口就係將 module 真正嘅任務設定帶入 slot。
esp_err_t nc_task_attach_cfg(const nc_task_t *task, int level, int aff0, int aff1, int prio);
esp_err_t nc_task_detach(const char *name);

// ── 單一任務控制（管理器代管）──
esp_err_t nc_task_start(const char *name);                 // 開這個任務的所有 loop
esp_err_t nc_task_stop(const char *name, uint32_t wait_ms);// 合作式停止（等它自己返回）
esp_err_t nc_task_enable(const char *name, bool on);       // 暫停/恢復（loop 還活著，只是不呼叫）
// 冇 nc_task_set_core()：**跑在哪個核是開機時決定的**（宣告的 affinity ＋ router），
// 執行期換核會同 router 的決定打架，而且「停 → 改 → 起」中間的狀態極難收拾。
// 要換核就改宣告／改 config，然後重開機。
bool      nc_task_exit_requested(void);                    // loop 裡查：有人請你結束
// 心跳：**長跑**的 loop（fn 係 for(;;) 永遠唔返回，例如 decode0/1）要在每輪自己叫一次，
// 否則管理器只會在進入 fn 之前計一次（看起來永遠係 1）。短 fn 由管理器自動計。
// 停滯偵測由主機比對兩次 STATUS keys=tasks 的 `b` 差值 —— 板子唔開計時器、唔開任務。
void      nc_task_beat(void);

// ── 查詢 / 狀態 ──
const nc_task_t *nc_task_find(const char *name);
bool nc_task_started(const char *name);
nc_task_kind_t nc_task_kind_of(const char *name);
int  nc_task_count(void);

// 一張表（開機印一次）：name / kind / level / mem / loops(核心·層)
size_t nc_task_ledger(char *buf, size_t cap);
// 狀態：任務 + 資源 + 每個 loop 的實際核心與量測（count / last / avg / max / over / wrap）
size_t nc_task_json(char *buf, size_t cap);

// 緊湊清單（給 0x1005 SYS_TASK_QUERY 用）：
//   [{"name","level","aff":[c0,c1],"started","loops"},…]
// 保證回傳合法 JSON：放不下就回 [{"truncated":1,"cap":N}]
size_t nc_task_list_json(char *buf, size_t cap);

// ── 對外提供的查詢（消費端）──
// 只查「已啟動任務」的 provide；找不到（或提供者已卸載）一律回 false / 0 / NULL。
// BUF 的生命週期綁在提供者身上：拿到之後不要跨它的 stop/detach 使用。
const nc_task_provide_t *nc_provide_find(const char *name);
const char *nc_provide_owner(const char *name);
bool   nc_provide_buf(const char *name, void **ptr, size_t *bytes);
size_t nc_provide_json(const char *name, char *out, size_t cap);
bool   nc_provide_u32(const char *name, uint32_t *out);
int    nc_provide_count(void);
size_t nc_provide_list_json(char *buf, size_t cap);

#ifdef __cplusplus
}
#endif
