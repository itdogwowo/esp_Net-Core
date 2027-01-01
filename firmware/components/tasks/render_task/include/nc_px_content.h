// nc_px_content.h — 模式生命週期（mode manager；render_task 擁有；2026-12-16）。
//
// 2026-12-16 用家定案：模式生命週期搬入 render_task，因為 renderer 係睇 ring
// mode/step metadata、判斷步數滿足後發布下一個 mode 的地方。分工：
//   · render_task：模式選擇／queue／on_end／pending／hold／play_state／catalog feed；
//     nc_content_tick() 由 render push loop 叫；ring observed step 由 render 經
//     nc_content_observe() 傳入。
//   · pixel_paint_task：layout＋配對＋抖動＋ring commit；步數權威係 paint commit，
//     佢自己持每 mode 的 steps_done／steps_total，寫 ring header 的 mode/step，
//     到 total 就停。Paint 用 nc_content_take_request() 收 apply／restart／off 請求。
//   · pixel_effect_task：只 evaluate aprog／plan；唔再叫 content tick。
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
enum {
    NC_CONTENT_PLAYING = 0,
    NC_CONTENT_PAUSED = 1,
    NC_CONTENT_STOPPED = 2,
    NC_CONTENT_PREPARING = 3,   // media files 預備中；時間軸未起步（2027-01-02）
};

// mode manager → paint 的 request（paint 自己任務消費；manager 唔直接拿 paint lock）。
typedef enum {
    NC_CONTENT_REQ_NONE = 0,
    NC_CONTENT_REQ_APPLY,     // 建／切去 mode（可能用預建 next layout）
    NC_CONTENT_REQ_RESTART,   // 同一個 mode 重播：bump plan gen、步數歸零
    NC_CONTENT_REQ_OFF,       // 熄燈：paint fallback 黑畫面、tag = 0xFFFF
} nc_content_req_kind_t;

typedef struct {
    nc_content_req_kind_t kind;
    const nc_px_mode_t   *mode;   // APPLY／RESTART 用；OFF = NULL
} nc_content_req_t;

// ── 生命週期 ────────────────────────────────────────────────────
// paint 掃完四層（喺 paint 任務做，因為 layer 表由 paint／effect 共用、
// 唔可以同時被另一任務重掃）之後叫：餵目錄＋揀起播 mode＋排 apply。
// `dir` = /data/pixel（content 保存，reload 用）。
esp_err_t nc_content_boot_after_scan(const char *dir);

// render push loop 每圈叫：處理 pending mode／stop、圈尾保持、換場。
void nc_content_tick(void);

// paint 掃完四層之後由 paint 叫：揀起播 mode＋排佇列＋排 apply。
// registry=true → 按 registry list 次序；false → 單一 mode 佇列。
esp_err_t nc_content_start_mode(const nc_px_mode_t *mode, bool registry);

// 排 reload（0xF06F）。真正重掃由 paint 做；完成後 paint 叫 nc_content_on_scan_done()。
void nc_content_reload(void);

// ── paint ↔ content 握手 ────────────────────────────────────────
// paint 每圈問：有冇 apply／restart／off 請求？有就交一個出來並清掉。
bool nc_content_take_request(nc_content_req_t *out);
// paint 回報 layout 建好（ok=true）／失敗（ok=false），同埋 paint 的實際
// steps_total／新 epoch（plan_gen），manager 用它們 reset observed 計時。
void nc_content_apply_done(bool ok, uint16_t epoch, uint32_t steps_total);
// render_task：由 ring ready item 的 metadata 更新 observed step（idempotent）。
// 只接受目前 mode＋目前 epoch 的 frame；4 子幀／i80 chunk 重複同一個 step 唔會再加。
void nc_content_observe(uint16_t mode, uint16_t epoch, uint16_t step);
// paint 匯報自己狀態（ring／canvas 未 ready 時 content 唔會推進）。
void nc_content_note_paint_ready(bool ready);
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
