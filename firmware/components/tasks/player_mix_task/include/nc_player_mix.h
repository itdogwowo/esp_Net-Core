// nc_player_mix.h — 播放器 display session／最終合成器（player compositor）API。
//
// 分層（2027-01-02 用家定案）：
//   · LVGL 同 player 分開：LVGL 有自己合成器，合成好嘅 UI 頁先交呢個合成器；
//   · player video 由 player 自己交入呢個合成器；pixel 系列只管理 state／告知
//     player 要執行乜播放任務（係 player 用家），唔直接交 compositor resource；
//   · 所有最終合成（clip／z-order／alpha blend／決定 direct push）由 `player_mix_task`
//     內的 nc_player_comp 做，render_task 仍然只係最後 push 落面板的 owner。
//
// 資源 = 輸入通道（channel）上的一個 layer（見 nc_player_comp.h）：
//   · VIDEO：player_task 內部用（session begin 前已申請，external 唔可以碰）；
//   · UI：LVGL 自己合成好的 page／overlay；
//   · PIXEL：player 自己 render 的 pixel 輸出（內部保留；pixel 系列唔直接交）；
//   · EXTRA：其他 overlay。
//   外部 client 可申請 UI／EXTRA；VIDEO／PIXEL 係 player 內部保留。
//   client 要先 `nc_player_mix_channel_request()` 申請通道，再 set／commit layer。
//   冇申請 UI channel ＝ 合成器完全見唔到 UI resource；例如 fullscreen video 時
//   LVGL 被停用／冇交 UI layer，合成器只有一個 video resource → DIRECT（直接推送
//   caller buffer，零 copy／零 blend）。
//
// ── 舊 fullscreen video session（保持向後相容）──────────────────────────────
//   begin：通用 UI suspend（冇 LVGL／UI 未起就跳過）＋drain 舊 UI page → 開 session
//   frame：player decode 出 RGB565_BE frame → 合成器（VIDEO resource）→ render_task
//   submit/wait：async 版本；wait 完之前 caller 唔可以重用 pixels buffer
//   end  ：drain → 清 resources → resume UI（如有）→ nc_ui_request_reload() 返 UI
//
// ── channel API（2027-01-02 player compositor）─────────────────────────────
//   所有 channel API 都經 player_mix_task queue 序列化，timeout_ms=0 用預設 1000 ms。
//   layer->px 係 caller 擁有：合成器唔 copy／唔 pin；caller 必須保持 buffer 有效，
//   直到 (a) 下次 channel_set／clear／release／session end，或 (b) 包含呢層的
//   commit／present／video wait 完成（output 已 drain）。buffer 可能被 display
//   stage chain 原地處理（同現有 external frame 一樣），唔好當 read-only。
//   · channel_set：只更新 resource，唔輸出。
//   · channel_clear：清走該 channel 的 resource（channel 仍已申請）。
//   · channel_commit：set layer 後即刻合成＋推送＋drain。BLEND 成功後 layer 會
//     留在 channel，之後其他 channel 的 commit 可以再同佢合成（caller 要繼續
//     保持 buffer 有效）；DIRECT 成功後該 layer 會被清走（display stage 可能原地
//     改 buffer；要再用就重新 set）。VIDEO layer 由 player 自己管理。
//   · present：唔改 resource，用現時所有 channel 合成＋推送＋drain。
//   · session begin／end 會清走所有 resource（channel 申請保留）；external channel
//     要喺 session begin 之後重新 set。video layer 喺 wait／frame 完成後清走。
//   · 若 video frame 仲 pending（submit 未 wait），channel_commit／present 會拒絕，
//     避免同 async video output 撞。
//   · 單一 opaque、緊湊 stride、完全在畫布內、RGB565 的 layer → DIRECT：合成器
//     直接交 caller buffer 畀 render（唔 copy）；其他情況 → BLEND 入合成器 output
//     buffer（PSRAM，lazy alloc；清背景後按 z clip＋alpha blend，RGB565_LE）。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nc_display_out.h"   // nc_disp_job_t（LVGL page 交接）
#include "nc_player_comp.h"

#ifdef __cplusplus
extern "C" {
#endif

// ── session／video（相容原有 caller）─────────────────────────────────────
bool nc_player_mix_begin(void);
bool nc_player_mix_frame(const uint8_t *pixels, uint16_t w, uint16_t h,
                         uint8_t fmt, uint32_t timeout_ms);
bool nc_player_mix_submit(const uint8_t *pixels, uint16_t w, uint16_t h,
                          uint8_t fmt, uint32_t timeout_ms);
bool nc_player_mix_wait(uint32_t timeout_ms);
bool nc_player_mix_end(void);

// ── resource channel API（player compositor）──────────────────────────────
// 申請輸入通道：成功回 channel id（>=0），失敗回 -1。owner 只作 diagnostics。
int  nc_player_mix_channel_request(uint8_t kind, const char *owner,
                                   uint32_t timeout_ms);
bool nc_player_mix_channel_release(int ch, uint32_t timeout_ms);
bool nc_player_mix_channel_set(int ch, const nc_comp_layer_t *layer,
                               uint32_t timeout_ms);
bool nc_player_mix_channel_clear(int ch, uint32_t timeout_ms);
bool nc_player_mix_channel_commit(int ch, const nc_comp_layer_t *layer,
                                  uint32_t timeout_ms);
bool nc_player_mix_present(uint32_t timeout_ms);

// ── LVGL page 交接（async；UI producer 用）─────────────────────────────────
// LVGL 已經用自己合成器畫好一頁、claim 咗 ring slot S 並填好 job（px／rect／
// OSD 欄位）。交呢個 API：
//   · 回 true  = job->slot 所有權已交 player_mix_task（佢會做 UI input channel
//                登記 → plan → DIRECT 直接 push／BLEND 合成；之後由 ring
//                render 完成還格）。caller 唔可以再碰呢個 slot。
//   · 回 false = 未交（task 未 ready／queue 滿／session transition），caller 保留
//               slot，可以 fallback `nc_display_ring_submit_slot(job)`。
// UI input channel 由 player_mix_task 喺第一頁 UI 交入時 lazy 申請（owner "lvgl"）；
// fullscreen session begin 會釋放 UI channel／清 layer，所以 fullscreen video 時
// 合成器只見到 VIDEO 一個 channel／resource。LVGL 被 suspend 時交嚟嘅 page 會即刻
// 還格、唔會輸出。含 OSD overlay 的頁由 LVGL 自己行舊 ring stage 路徑（OSD buffer
// double-buffer 生命週期問題），唔會交呢度。
bool nc_player_mix_ui_page(const nc_disp_job_t *job);

// ── inspect／stats（診斷用）───────────────────────────────────────────────
// comp_stats：合成器最近一次輸出的決策／計數（queue-safe snapshot）。
// comp_inspect：目前所有 channel／resource 的 inspect（flags：requested／
// has_layer／visible／hidden；visible/hidden 按現時 canvas 計）。
typedef struct {
    uint8_t session;          // 1 = fullscreen session active
    uint8_t last_mode;        // NC_COMP_MODE_*
    uint8_t last_channels;    // 最近一次輸出時的 channel 數
    uint8_t last_resources;   // 已 set layer 數
    uint8_t last_visible;     // 實際參與輸出的 layer 數（遮擋後）
    uint8_t last_hidden;      // 被 clip／alpha0／遮住的 resource 數
    uint8_t last_fmt;         // 輸出 fmt（DIRECT = layer fmt；BLEND = LE）
    uint8_t pad;
    uint16_t last_x, last_y, last_w, last_h;
    uint32_t builds;          // 有做 plan／輸出嘗試的次數
    uint32_t direct;          // 成功 DIRECT push 次數
    uint32_t blend;           // 成功 BLEND push 次數
    uint32_t none;            // plan = NONE（冇 visible resource）次數
    uint32_t fails;           // plan／buffer／submit／drain 失敗次數
    uint32_t last_blend_us;   // 最近一次 BLEND render 用時
    uint32_t max_blend_us;
    uint32_t last_seq;        // 最近輸出對應的 resource seq（layers 最高 seq）
    char     last_desc[160];  // 最近輸出摘要（mode／counts／layers）
} nc_player_mix_comp_stats_t;

bool nc_player_mix_comp_stats(nc_player_mix_comp_stats_t *out,
                              uint32_t timeout_ms);
bool nc_player_mix_comp_inspect(nc_comp_snapshot_t *out, uint32_t timeout_ms);

// status block（`status comp`；nc_status_action 以 weak symbol 引用）：
// 回傳完整 `"comp":{...}` JSON；player_mix_task 未起／查詢 timeout 回 en=0。
// cap 太細就回 minimal `"comp":{"en":1,"truncated":1}`，唔會半截 JSON。
size_t nc_player_mix_comp_json(char *buf, size_t cap);

#ifdef __cplusplus
}
#endif
