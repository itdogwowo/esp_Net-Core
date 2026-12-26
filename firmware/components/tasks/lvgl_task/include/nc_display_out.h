// nc_display_out.h — 「一頁」交接契約（display 生產者 ↔ render 輸出層）。
//
// 任務邊界（2026-12-08 用家定案、2026-12-09 S2 收緊）：
//   · lvgl_task **只生產頁面 buffer**：LVGL 畫完 → pack 一個矩形 → 交 job；
//   · render_task 的 display backend 擁有 stage 鏈＋面板 submit＋亮度硬件；
//   · 兩邊只傳 slot／指標（同 pixel 環同一精神），唔複製整頁。
//
// 所有權：
//   · job 由生產者配置（每個 slot 一個 descriptor）；放上 queue 之後 render 擁有，
//     直到 `nc_display_page_done()` 回報完成，生產者才可以重用該 slot 的 buffer。
//   · 生產者永遠唔會同時改一個 in-flight job 的內容（double buffer：2 個 slot）。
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

// 2026-12-26：job 已由生產者跑完 stage 鏈（fmt→panel fmt、brightness、overlay）。
// render backend 見到呢個 flag 就只做 validation＋submit，唔再 stage。
#define NC_DISP_JOB_PRESTAGED 0x01u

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
    // 生產者 stage 結果（2026-12-26 搬 stage 出 render）
    uint8_t   flags;       // NC_DISP_JOB_PRESTAGED
    uint32_t  prep_us;     // producer stage 耗時（status stage_avg_us 用）
} nc_disp_job_t;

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
// 亮度請求（-1 = 冇）；硬件由 render 上下文套用。
int  nc_display_take_brightness(void);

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

#ifdef __cplusplus
}
#endif
