// nc_ui_spec.h — UI runtime：`firmware/components/ui/lvgl/` 的 JSON spec → LVGL widget。
//
// 設計↔代碼分離的「解釋器」：
//   · 設計資料：theme.json／icons.json／pages/*.json（firmware/components/ui/lvgl/，人改）；
//   · C 只做「解釋」：JSON → LVGL 物件；行為＝具名 action（nc_ui_data.c 註冊）；
//   · 資料＝具名 binding key（nc_ui_data.c 提供）。
// 所以改版面／文字／顏色唔使 rebuild：FAT `/data/ui/*.json` 熱載入（mtime 監測），
// 冇 FAT 檔就用 firmware 內嵌的設計（開機一定有畫面）。
//
// Page 熱更新 contract（2026-12-23）：
//   · current 無論內嵌／FAT，每秒監察同名 `/data/ui/pages/<id>.json`：
//     出現＝即時覆蓋、有變＝重載、刪除＝即時回內嵌。
//   · 新 page 有任何 parse／spec error 都唔 commit；已清嘅畫面由上一頁 RAM JSON
//     重建 rollback，保留舊畫面（page-local 狀態會 reset），同一個壞版本只試一次。
//
// 只可以由 display task 呼叫（LVGL 唔係 thread-safe）。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool     loaded;        // 有 page 生效
    bool     from_fat;      // 用 FAT 覆蓋（否則內嵌 pack）
    const char *page_id;    // "home"／"settings"…（runtime 內部字串）
    const char *src;        // "fat"／"embed"
    const char *theme;      // 現時 theme id（"traework"／"traework-dark"…）
    const char *theme_mode; // 內嵌偏好："light"／"dark"（FAT 有檔時仍會顯示偏好）
    const char *font_zh;    // "fat"／"embed"
    const char *font_icon;  // "fat"／"embed"
    const char *font_zh_s;  // "fat"／"embed"（12px 細字）
    int      widgets;
    uint32_t selftest_pages;   // 累計自測載入頁數
    uint32_t selftest_fails;   // 自測載入失敗次數
    uint32_t selftest_left;    // 未完成頁數（0 = 冇跑）
    uint32_t selftest_themes;  // theme rebuild 次數
    uint32_t selftest_fonts;   // font reload 次數
    uint32_t selftest_theme_left;
    uint32_t selftest_font_left;
    uint32_t selftest_inputs;       // 模擬輸入 cycle 數
    uint32_t selftest_input_left;
    uint32_t selftest_input_fails;
    uint32_t selftest_sliders;      // slider edit soak 次數
    uint32_t selftest_slider_left;
    uint32_t selftest_slider_fails;
    int      bindings;
    int      nav;
    int      pages;         // 內嵌 pack 有幾多頁
    int      history;       // page 返回棧深度
    int      focus;         // 當前 nav focus index（CP：section 0/1）
    bool     editing;       // 而家喺第二層 edit
    const char *focus_id;   // 當前 focus widget id（方便 WebMaster 驗證）
    uint32_t reloads;
    uint32_t errors;
    uint32_t loads;
} nc_ui_stat_t;

// 一次性 init：theme／icons／字型（內嵌；FAT 有就用 FAT）。
bool nc_ui_init(void);
// 開機載入 start page：FAT `/data/ui/start`（純文字 page id，dev 用）→
// 內嵌 pack 的 project start page。回 widget 數，0 = 失敗（呼叫端要 fallback）。
int  nc_ui_load(void);
// 直接載入指定 page（FAT `/data/ui/pages/<id>.json` → 內嵌 pack）；0 = 失敗。
int  nc_ui_load_page(const char *id);

// 多頁導覽（action `page.enter`／`page.back` 用；UI 只可以由 display task 呼叫）。
bool nc_ui_page_enter(const char *id);
bool nc_ui_page_back(void);
// 回 Home：清 history，載入 project 的 start page（長按返回鍵用）。
bool nc_ui_home(void);

// 自測（dev／自動化）：非阻塞，每個 tick 只 load 一頁，連續 cycles 輪後還原原本頁。
// 原因：同步 200 次 rebuild 會阻塞 UI loop >5 s → task watchdog reboot（實測 rst=6）。
void nc_ui_selftest_start(int cycles);

// ── OSD 設計資料（firmware/components/ui/lvgl/osd.json；FAT /data/ui/osd.json 熱載入）──
#define NC_UI_OSD_FIELDS_MAX 3
typedef struct {
    bool     bars;          // 是否畫 pipeline overlay 三條 bar
    uint8_t  align;         // 0 = top、1 = bottom
    int16_t  x, y;
    uint16_t w, h;
    uint16_t bg565;         // theme token 解析後 RGB565（overlay layer 用）
    uint16_t fg565;
    uint16_t bar565[3];
    uint8_t  n_bars;
    uint8_t  n_fields;
    char     fields[NC_UI_OSD_FIELDS_MAX][12];  // "heap"／"bright"／"fps"
    char     prefix[16];
} nc_ui_osd_cfg_t;

// 現時 OSD 配置；gen 每次 reload +1（lvgl_task 用嚟 rebuild 幾何）。
const nc_ui_osd_cfg_t *nc_ui_osd_cfg(void);
uint32_t nc_ui_osd_gen(void);

// 現時 zh 字型（OSD／其他 C 側文字用；NULL = 未載入）。
const lv_font_t *nc_ui_font_zh(void);

// 主題（內嵌 light／dark 雙份；FAT /ui/theme.json 有檔時優先）。toggle 會寫 NVS。
bool nc_ui_theme_toggle(void);
bool nc_ui_theme_set(const char *mode);     // "light"／"dark"
// soak（dev／自動化；非阻塞，每 tick 做一次，原因同 selftest：同步會 TWDT）
void nc_ui_theme_soak_start(int times);
void nc_ui_font_soak_start(int times);
// 輸入路徑 soak：每 tick 一個 step（home→rotate→confirm→back），完成 cycles 輪。
void nc_ui_input_soak_start(int cycles);
// slider edit soak：載入 pixel_controller→confirm 入 edit→轉±5→退出，還原亮度（volatile）。
void nc_ui_slider_soak_start(int cycles);
// soak 進行中（brightness action 會用 volatile，避免寫 NVS）
bool nc_ui_soak_active(void);
const char *nc_ui_theme_mode(void);
const char *nc_ui_page_current(void);
int  nc_ui_page_count(void);
// 每 loop tick：套 bindings（每 page.update.every 次）／監測 FAT 熱載入。
void nc_ui_tick(uint32_t now_ms);
// 要求下一個 tick 重載（例如來自 action／開發指令）。
void nc_ui_request_reload(void);

// 輸入介面（lvgl_task 由 ENC 事件呼叫）：
//   轉 → nc_ui_adjust()（焦點移動；edit 模式改 slider 值）
//   按 → nc_ui_confirm()（slider 進入/退出 edit；switch 切換；卡／button 觸發）
//   返回 → nc_ui_exit()（edit 退出；否則 page.back）
void nc_ui_focus_next(int delta);
void nc_ui_confirm(void);
bool nc_ui_exit(void);
void nc_ui_adjust(int delta);
bool nc_ui_editing(void);
// 外部模式設定（display-only build 的 NC4 0x3105 handler 用）：可由其他任務呼叫；
// 實際套用喺下一個 nc_ui_tick()（LVGL 只可以由 lvgl_task 操作）。delay_ms 後生效；
// brightness=255 表示不變。mode_id 係目錄 id（例如 0x0103）。
void nc_ui_mode_request(uint16_t mode_id, uint16_t delay_ms, uint8_t brightness);
// 診斷：目前 focus 所在 scroll container 的 y 偏移（-1 = 冇 container）。
int  nc_ui_scroll_y(void);

// RenderDock 的 ESP-NOW／remote UI flow（唔係 hardware backend；由 nc_ui_data action 轉入）。
bool nc_ui_flow_action(const char *action, const char *arg);
void nc_ui_flow_wifi_sync(void);

void nc_ui_stat(nc_ui_stat_t *out);

#ifdef __cplusplus
}
#endif
