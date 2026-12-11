// nc_px_content.h — 模式／內容生命週期（效果層擁有；2026-12-08 用家定案）。
//
// 為什麼要抽出來：以前「模式表／播放佇列／on_end／步數計時」全部住喺
// pixel_paint_task（配對＋抖動層），令 paint 同時做「揀播邊隻」同「點畫」。
// 用家定案：**效果管理屬效果層**；paint 只做 layout＋配對＋抖動。
//
// 分工：
//   · 本模組（由 pixel_effect_task 的 loop 每圈叫 nc_content_tick()）：
//     模式表、registry 次序／單一 mode 佇列、on_end、步數與計時、目錄 feed、
//     播放狀態（PLAYING／PAUSED／STOPPED）、圈尾保持。
//   · pixel_paint_task：收到 nc_content_take_apply() 的 mode → 建 layout；每頁
//     配對＋抖動；成功送出一頁就叫 nc_content_step_done()。
//
// 兩邊都係任務：所有狀態改動都喺**自己任務**做，跨任務只用單字／旗標握手
// （apply request、step done、ready／fallback），唔共享可變結構。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "nc_px_asset.h"
#include "nc_px_layer.h"

#ifdef __cplusplus
extern "C" {
#endif

// 播放狀態（同舊 paint API 一致）
enum { NC_CONTENT_PLAYING = 0, NC_CONTENT_PAUSED = 1, NC_CONTENT_STOPPED = 2 };

// ── 生命週期 ────────────────────────────────────────────────────
// paint 掃完四層（喺 paint 任務做，因為 layer 表由 paint／effect 共用、
// 唔可以同時被另一任務重掃）之後叫：餵目錄＋揀起播 mode＋排 apply。
// `dir` = /data/pixel（content 保存，reload 用）。
esp_err_t nc_content_boot_after_scan(const char *dir);

// effect loop 每圈叫：處理 pending mode／stop、圈尾保持、換場。
void nc_content_tick(void);

// paint 掃完四層之後由 paint 叫：揀起播 mode＋排佇列＋排 apply。
// registry=true → 按 registry list 次序；false → 單一 mode 佇列。
esp_err_t nc_content_start_mode(const nc_px_mode_t *mode, bool registry);

// 排 reload（0xF06F）。真正重掃由 paint 做；完成後 paint 叫 nc_content_on_scan_done()。
void nc_content_reload(void);

// ── paint ↔ content 握手 ────────────────────────────────────────
// paint 每圈問：有冇新 mode 要套用？有就回 pointer（並清掉 request），冇就 NULL。
const nc_px_mode_t *nc_content_take_apply(void);
// paint 回報：layout 建好（ok=true）／失敗（ok=false）。
void nc_content_apply_done(bool ok);
// paint 每成功送出一頁／一格就回報（= 效果行了一步）。
void nc_content_step_done(void);
// paint 匯報自己狀態（ring／canvas 未 ready 時 content 唔會推進）。
void nc_content_note_paint_ready(bool ready);
// 診斷：paint 是否已交 ring／canvas（false = effect tick 不會推進 pending mode）。
bool nc_content_paint_ready(void);
// 診斷：最近一次 0xF06F 四層載入結果（ESP_OK=成功）。
void nc_content_note_reload_err(int err);
int  nc_content_reload_err(void);
void nc_content_note_fallback(void);

// paint 每圈問：而家應該畫新一頁（true）定凍結最後一格（false）。
bool nc_content_should_paint(void);
// 圈尾保持中（bar 0／00:00）；paint 見到就 freeze。
bool nc_content_hold(void);
// 正在播（PLAYING 且未到圈尾）。
bool nc_content_playing(void);

// 預建下一張用：下一個會播的 mode（唔改狀態）；NULL = 冇。
const nc_px_mode_t *nc_content_next_preview(void);
// paint 收到 0xF06F 之後叫：排 reload。真正重掃由 paint 做，見 nc_content_on_scan_done()。
bool nc_content_take_reload(void);
void nc_content_on_scan_done(bool ok);

// ── UI／指令入口 ───────────────────────────────────────────────
// 同 0x3105 語義：delay_ms 之後才套 mode（UI confirm／指令共用同一條隊）。
esp_err_t nc_content_request_mode(uint16_t id, uint16_t delay_ms);
// 同 0x3106：action 0=暫停（保持最後一格）、1=熄燈。
void nc_content_stop(uint8_t action);
// 目前播放中的 mode（目錄命名空間 0x01xx；0 = 未播）。
uint16_t nc_content_current_mode(void);
// 排隊中（未生效）的 mode（0xFFFF = 冇）。
uint16_t nc_content_pending_mode(void);
// 排隊中仲有幾多 ms（<0 = 冇）。
int32_t nc_content_pending_ms(void);
// 步數／時間（效果以步定義；時間 = 步 × interval）。
uint32_t nc_content_steps_played(void);
uint32_t nc_content_steps_total(void);
uint16_t nc_content_interval_ms(void);
uint8_t nc_content_play_state(void);
uint8_t nc_content_on_end(void);
// 目前套用 mode 的 white_mix（0..100；0xF06D 診斷回覆用）。
uint8_t nc_content_white(void);
void nc_content_set_on_end(uint8_t v);

#ifdef __cplusplus
}
#endif
