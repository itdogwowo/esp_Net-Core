// nc_display_out.h — 「一頁」交接契約（display 生產者 ↔ render 輸出層）。
//
// 任務邊界（2026-12-08 用家定案、2026-12-09 S2 收緊）：
//   · lvgl_task／player 只生產頁面 buffer：LVGL 畫完 → pack 一個矩形 → 交 job；
//     player decode 完亦可以經 external API 交 caller 持有嘅整頁；
//   · render_task 的 display backend 擁有面板 submit＋亮度硬件；
//   · 頁 ring（slot／queue／stats／external submit／pause）住 tft 層，
//     TFT-only（冇 LVGL／player）都要有 slots 令 render 的 lcd_out loop 正常空等；
//   · 兩邊只傳 slot／指標（同 pixel 環同一精神），唔複製整頁。
//
// 所有權：
//   · job 由生產者填好；放上 queue 之後 render 擁有，直到 `nc_display_page_done()`
//     回報完成，生產者才可以重用該 slot 的 buffer（external caller 則重用 px）。
//   · 生產者永遠唔會同時改一個 in-flight job 的內容（double buffer：2 個 slot）。
//   · ring 由 render backend boot（`nc_display_ring_init()`）建立；lvgl_task
//     display_start 只 `nc_display_ring_open()` 重設，唔會 free slot buffer。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// 頁 ring 的 slot 數（double buffer：stage／SPI 同 LVGL 下一頁重疊）。
#define NC_DISP_PAGE_SLOTS 2u

// `bright` 的「唔改」值；render 每步用 nc_display_take_brightness() 取請求。
#define NC_DISP_BRIGHT_NONE 255u

typedef struct {
    // ── 生產者填 ──
    uint8_t   slot;        // 0..NC_DISP_PAGE_SLOTS-1（done 時用來還格）
    uint8_t  *px;          // 該 slot 的整頁 buffer（PSRAM）；rect 由左上角開始緊湊排列
    uint16_t  x, y;        // panel view 座標
    uint16_t  w, h;        // 更新矩形
    uint32_t  bytes;       // 必須 = w*h*2（render 會再核對）
    uint8_t   fmt;         // 生產者格式（NC_DISP_FMT_RGB565_LE）
    uint32_t  seq;         // 單調序號（log／驗證配對）
    // OSD overlay（stage 鏈尾；NULL／alpha 0 = 冇）
    const uint8_t *ov_src;
    uint16_t  ov_w, ov_h;
    int16_t   ov_x, ov_y;
    uint8_t   ov_fmt;
    uint8_t   ov_alpha;
    // 生產者 stage 結果（2026-12-27 單一 shared stage chain）
    uint32_t  prep_us;     // producer stage 耗時（status stage_avg_us 用）
} nc_disp_job_t;

// 頁 ring 統計快照（status JSON／bench 用）。一次過 copy，避免跨 task 散讀。
typedef struct {
    uint32_t puts;              // 生產者交頁次數
    uint32_t cons;              // 實際成功送出頁數
    uint32_t pages_done;        // render 完成頁數（含失敗）
    uint32_t drops;             // 冇空 slot／queue 滿／producer stage 失敗
    uint32_t in_flight;         // 已 claim、未 page_done 的頁數
    uint32_t stage_us;          // 最近一頁 stage 時間
    uint32_t out_us;            // 最近一頁 submit 時間
    uint64_t stage_us_sum;      // 累計 stage 時間
    uint64_t out_us_sum;        // 累計 submit 時間
    uint64_t bytes_sum;         // 累計 bytes
    uint32_t flush_fail;        // render 輸出失敗累計
    uint32_t prestaged;         // 經 producer stage 嘅頁數
    uint32_t tick_gap_n;        // render 節拍 jitter 樣本數
    uint32_t tick_gap_max_us;
    uint64_t tick_gap_sum_us;
    uint32_t fps;               // ring 最近一秒輸出頁率
    nc_disp_job_t last_job;     // 最近完成的一頁
    char     stage_desc[96];    // render backend 回報的 stage 鏈描述
} nc_display_ring_stats_t;

// ── ring 生命週期（tft 層）────────────────────────────────────────────────
// init：配置 2 個整頁 slot／queue／回執 semaphore（冪等）；由 render boot 呼叫，
//       TFT-only 冇 lvgl 都成功。成功＝ring 可以收 job；失敗（未裝面板／冇位）回 false。
bool nc_display_ring_init(void);
// open：lvgl_task display_start 用：drain／清 queue／重設統計，然後開 producer。
//       唔會 free slot buffer（buffer 屬 tft／render，跨 lvgl_task 重啟重用）。
bool nc_display_ring_open(void);
// close：producer 停止（只落 flag；buffer／queue 保留）。
void nc_display_ring_close(void);
// producer 是否已開（open=true）／TFT-only 初始化後亦為 true。
bool nc_display_ring_started(void);

// ── producer API（lvgl_task／bench）───────────────────────────────────────
int      nc_display_ring_claim_slot(void);
int      nc_display_ring_claim_slot_wait(uint32_t timeout_ms);
uint8_t *nc_display_ring_slot_buf(int slot);
// 用 ring slot 清空並填一個 job（px／bytes／fmt；seq 由 submit 配）；OSD 欄位由 caller 之後填。
bool     nc_display_ring_prepare_job(nc_disp_job_t *job, int slot,
                                     uint16_t x, uint16_t y, uint16_t w, uint16_t h);
// stage（!CONFIG_NETCORE_PIXEL）＋enqueue；失敗會自動還格／記 drop。job->seq=0 時配新序號。
bool     nc_display_ring_submit_slot(nc_disp_job_t *job);
// 已 claim 但唔交：還格（唔算 drop）。
void     nc_display_ring_release_slot(int slot);
// 生產者自己知有頁 drop（例如 FULL mode claim timeout）。
void     nc_display_ring_note_drop(void);
bool     nc_display_ring_drain(uint32_t timeout_ms);
void     nc_display_ring_stats(nc_display_ring_stats_t *out);

// ── render（display backend）呼叫 ──
// 等一頁（最多 wait_ms）→ 有就複製 descriptor 出去、回 true。
bool nc_display_page_take(nc_disp_job_t *out, uint32_t wait_ms);
// 一頁完成：回報結果同耗時；生產者還格（有緩衝才再交頁）。
void nc_display_page_done(const nc_disp_job_t *job, bool ok,
                          uint32_t stage_us, uint32_t out_us);
// backend boot 時把 stage 鏈描述交返生產者（status／log 顯示用）。
void nc_display_note_stages(const char *desc);
// render 節拍 jitter：lcd_only scheduler 每次 timer tick 報實際間隔（status display pipe.tick_*）。
void nc_display_note_tick_gap(uint32_t gap_us);

// ── 外部（player）frame 路徑（2026-12-26 新 flow 試作）──
// 同 LVGL page ring 共用 2 個 slot／queue，但 px 由 caller 持有（唔 copy 入 slot）；
// caller 必須等 `nc_display_external_drain()` 回 true 後才可重用 px。
// 呼叫前要先停 lvgl_task loop；render_task 唔使改：frame 照樣經 lcd_dispatch→stage→lcd_out。
bool nc_display_external_submit(const uint8_t *px, uint16_t x, uint16_t y,
                                uint16_t w, uint16_t h, uint8_t fmt,
                                uint32_t timeout_ms);
bool nc_display_external_drain(uint32_t timeout_ms);
// 暫停／恢復 LVGL display_loop（player fullscreen session）。
// 注意：nc_task_enable("lvgl_task", false) 對 long-running loop 無效；要用呢個 flag。
void nc_display_pause(bool on);
bool nc_display_paused(void);

#ifdef __cplusplus
}
#endif
