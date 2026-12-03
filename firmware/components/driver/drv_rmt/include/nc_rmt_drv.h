// nc_rmt_drv.h — RMT TX 驅動：一條通道、幾個 DMA 槽、兩種 encoder。
//
// 這一層**只知道硬體**：
//   · 一條 RMT TX channel（GPIO、tick 解析度、記憶體／DMA 緩衝、傳輸隊列）；
//   · 幾個槽、每個槽幾多 byte；
//   · 送出去、等完成、把緩衝交回。
// 唔知道 WS2812、像素、顏色次序、環、任務 —— 那些是上層（應用）的事。
//
// 波形（bit0／bit1 的高低位寬）由呼叫端用 `nc_rmt_drv_set_bits()` 提供，
// 單位是 RMT tick（見 `nc_rmt_drv_resolution()`）。所以同一支 driver 可以出
// WS2812、WS2812W、WS2815、DShot、IR……差別只在兩個 symbol。
//
// 使用次序（上層 adapter 負責）：
//   install(cfg) → set_bits(bit0,bit1,msb) → 拿 slot_buf(i) 填資料 →
//   submit_bytes(i,n) → slot_done(i) → 可重用
//
// 為什麼 slots／done 是這個形狀（同 `nc_i80_drv_*` 一樣）：
//   RMT 的 `rmt_transmit` 只把 transaction 排入隊列，encoder 在 ISR 才逐段讀
//   payload；所以 **payload 要留到傳輸完成**，完成之前唔可以重用個槽。
//   完成回呼只會按提交次序回來，所以 driver 內部用一個細 FIFO 對應 slot。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/rmt_types.h"   // rmt_symbol_word_t（公開的 IDF 型別）
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NC_RMT_DRV_SLOTS_MAX 3

typedef struct {
    int      pin;                 // TX GPIO；-1 = 唔 route（量測／loopback）
    uint32_t resolution_hz;       // tick 解析度；0 = 40 MHz（25 ns／tick）
    uint32_t slot_bytes;          // 每槽 payload 上限（bytes encoder 用）
    uint16_t mem_block_symbols;   // RMT 內部記憶體／DMA 緩衝（symbol 數；0 = 1024）
    uint8_t  slots;               // 2..NC_RMT_DRV_SLOTS_MAX
    // DMA：-1 = **自動**（預設；frame 放得落通道自己的 48-word RAM 就 no-DMA，
    //        更大才向 GDMA 攞；攞唔到會明示降級），0 = 強制 no-DMA，1 = 強制 DMA。
    // 為什麼係自動：GDMA 池係 i80／SPI／RMT 共用（S3 5 對），一條 1 px 燈鏈
    // 唔應該白佔一條；用唔用應該由「應用要送幾多」決定，唔係由 wiring 寫死。
    int8_t   dma;
    bool     invert_out;
} nc_rmt_drv_cfg_t;

esp_err_t nc_rmt_drv_install(const nc_rmt_drv_cfg_t *cfg);
void      nc_rmt_drv_uninstall(void);
bool      nc_rmt_drv_ready(void);

int       nc_rmt_drv_slots(void);
uint32_t  nc_rmt_drv_slot_bytes(void);
uint8_t  *nc_rmt_drv_slot_buf(int slot);      // DMA-capable internal；NULL = 未就緒
uint32_t  nc_rmt_drv_resolution(void);        // 實際 tick 解析度（Hz）
bool      nc_rmt_drv_dma(void);

// 一個 bit = 兩段電平（level0/duration0、level1/duration1），單位 tick。
// duration 一定要 > 0：RMT 用 duration=0 當「傳輸結束」，唔係「0 秒」。
// 波形係應用知識：driver 只負責照樣送。
esp_err_t nc_rmt_drv_set_bits(const rmt_symbol_word_t *bit0,
                              const rmt_symbol_word_t *bit1, bool msb_first);

// 送 slot 的前 nbytes 個 byte（每個 byte 8 個 bit symbol，MSB/LSB 由 set_bits 決定）。
bool      nc_rmt_drv_submit_bytes(int slot, uint32_t nbytes);
// 送 slot 的前 nsym 個 raw symbol（copy encoder；唔經 bit 展開，IR／自訂波形用）。
// 注意：一個 symbol 佔 sizeof(rmt_symbol_word_t)，所以 nsym ≤ slot_bytes/4。
bool      nc_rmt_drv_submit_symbols(int slot, uint32_t nsym);

// 傳輸完成了嗎？回 true 時順便清標記（此後槽可以重用）。
bool      nc_rmt_drv_slot_done(int slot);

// 帳面（狀態 JSON 用）
uint32_t  nc_rmt_drv_submitted(void);
uint32_t  nc_rmt_drv_done_count(void);
uint32_t  nc_rmt_drv_fail(void);
uint32_t  nc_rmt_drv_inflight(void);

#ifdef __cplusplus
}
#endif
