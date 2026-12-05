// nc_disp_q.h — 顯示 tile 環（純 C；host test 編同一份）。
//
// 同 LED 的 nc_pixel_q 同一精神：生產者寫一格 → commit(seq) 發布；消費者按 seq 嚴格
// FIFO 取；環滿生產者要等（**唔可以靜默跳格**）。差別：
//   · 一格係「一塊畫面 tile」：header（x/y/w/h/format/bytes）＋像素；
//   · header 同 payload 同一格（header 32 B，payload 由 offset 64 開始）；
//   · 消費者是顯示輸出 loop（renderer 只認 buffer＋rect＋format）。
//
// 生命週期：begin() → 填 header／payload → commit()；consumer：next() → 用 → release()。
// 單一生產者／單一消費者（SPSC）；seq 由 1 開始單調遞增。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NC_DISP_Q_MAX_SLOTS   6u
#define NC_DISP_PAYLOAD_OFF   64u    // header 32 B；payload 起點對齊 64
#define NC_DISP_HDR_SIZE      32u

typedef enum {
    NC_DISP_FMT_RGB565_LE = 0,       // ESP32 native（LVGL buffer）
    NC_DISP_FMT_RGB565_BE = 1,       // SPI 面板（ST7789 等）
} nc_disp_fmt_t;

typedef struct {
    uint32_t seq;        // commit 時由環填（1 起）；0 = 未發布
    uint32_t ts_us;      // 生產者填：內容時間
    uint16_t x, y;       // 畫面座標（view space）
    uint16_t w, h;       // tile 尺寸
    uint16_t stride;     // bytes per row（= w*2；保留給將來非緊湊 buffer）
    uint8_t  fmt;        // nc_disp_fmt_t（stage 可以改）
    uint8_t  flags;      // 保留（CLEAR／STILL 類）
    uint32_t bytes;      // payload 實際 bytes（= w*h*2）
    uint8_t  _rsv[4];
} nc_disp_frame_t;

_Static_assert(sizeof(nc_disp_frame_t) <= NC_DISP_HDR_SIZE, "frame header 太大");

typedef struct {
    uint8_t *region;          // 呼叫端提供；slots × slot_bytes
    uint32_t region_bytes;
    uint32_t payload_bytes;   // 每格最大 payload
    uint8_t  slots;           // 2..NC_DISP_Q_MAX_SLOTS
} nc_disp_q_cfg_t;

typedef struct {
    uint8_t *region;
    uint32_t region_bytes;
    uint32_t payload_bytes;
    uint32_t slot_bytes;
    uint8_t  slots;

    _Atomic uint8_t  state[NC_DISP_Q_MAX_SLOTS];  // FREE／FILLING／READY／CONSUMING
    _Atomic uint32_t pub_seq;                     // 最新已發布 seq（0 = 未有）
    _Atomic uint32_t rd_seq;                      // 消費者已還 seq
    uint32_t puts;                                // 成功 commit
    uint32_t drops;                               // begin 時環滿
    uint32_t overruns;                            // 生產者重入（錯誤用法）
} nc_disp_q_t;

typedef struct {
    uint32_t puts;
    uint32_t drops;
    uint32_t overruns;
    uint32_t fill;        // 現時 READY 格數
} nc_disp_q_stat_t;

uint32_t nc_disp_q_slot_bytes(uint32_t payload_bytes);
bool     nc_disp_q_init(nc_disp_q_t *q, const nc_disp_q_cfg_t *cfg);
void     nc_disp_q_deinit(nc_disp_q_t *q);
uint32_t nc_disp_q_slots(const nc_disp_q_t *q);
uint32_t nc_disp_q_payload_bytes(const nc_disp_q_t *q);
uint8_t *nc_disp_q_payload(nc_disp_q_t *q, const nc_disp_frame_t *f);

// 生產者：拿下一格。環滿回 NULL（呼叫端決定等／報錯；唔會覆蓋已有 READY 格）。
nc_disp_frame_t *nc_disp_q_begin(nc_disp_q_t *q);
// 發布剛 begin 的那一格（seq 由環遞增寫入 header）。
void nc_disp_q_commit(nc_disp_q_t *q);
// 生產者放棄剛 begin 的那一格（例如 copy 失敗）。
void nc_disp_q_abort(nc_disp_q_t *q);

// 消費者：取 seq = after_seq+1 的格；未有／未 READY 回 NULL。
nc_disp_frame_t *nc_disp_q_next(nc_disp_q_t *q, uint32_t after_seq, uint8_t **payload);
// 還格（一定要還，否則生產者會停）。
void nc_disp_q_release(nc_disp_q_t *q, uint32_t seq);

void nc_disp_q_stats(const nc_disp_q_t *q, nc_disp_q_stat_t *out);

#ifdef __cplusplus
}
#endif
