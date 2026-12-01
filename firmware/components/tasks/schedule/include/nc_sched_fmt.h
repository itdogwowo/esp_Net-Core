// NCSCHED：`/schedule.json` 的二進位快取（derived cache；可刪，會自動重建）
//
// 為什麼要快取（2026-12-01 用家定案）：
//   排程檔係人手改嘅 JSON，開機要即刻用；每次開機 parse 一次 JSON 既花時間
//   又要暫存。做法同 `state.ncst`／`<key>.ncc` 完全一樣：
//     ① 開機只 **stat** 檔案（size ＋ mtime），同 cache header 對得上就
//        直接用 cache（放 PSRAM，需要時讀）；
//     ② 對唔上（改過／冇 cache／壞）才 parse JSON、重新 encode、原子寫檔。
//
// 為什麼存「完整 NC4 幀」而唔係 cmd/payload：排程真正要送出的東西就是一幀
//   bytes。預先 pack 好之後，runtime 只係 push 一串 bytes，唔使再諗 CRC、
//   endianness 同 hex 解析；cache 亦係最小體積（8 B 索引 ＋ 幀 bytes）。
//
// Header（32 B，全 LE；crc 永遠最後一個 field）：
//   magic[8] = "NCSCHED\0"
//   ver       u16 = 1
//   n_items   u16
//   repeat    i16  （0 = 播完一次、-1 = 無限循環、N>0 = 循環 N 次）
//   rsv       u16  （0；留給 flags）
//   src_size  u32  （/schedule.json 的 byte 數）
//   src_mtime u32  （/schedule.json 的 mtime）
//   frames_len u32 （frames blob 總長）
//   crc       u32  （CRC32 over header[0..28) ＋ item 表 ＋ frames）
//
// Item 表（每筆 8 B）：ms u32 | off u16 | len u16
//   off 相對 frames 起點，必須順序遞增（canonical；防篡改／錯位）。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NC_SCHED_MAGIC_BYTES 8
#define NC_SCHED_VER         1
#define NC_SCHED_HDR         32
#define NC_SCHED_ITEM        8
// 排程係人手寫；64 筆已經好誇張。上限寫死係為咗 decode 時可以即刻判唔合理。
#define NC_SCHED_MAX_ITEMS   64
// 一幀最細：SOF(2)+VER(1)+ADDR(2)+CMD(2)+LEN(2)+CRC(4)
#define NC_SCHED_MIN_FRAME   13

typedef struct {
    int16_t  repeat;      // 0 = 播完一次；-1 = 無限循環；N>0 = 循環 N 次
    uint32_t src_size;    // /schedule.json 的 byte 數
    uint32_t src_mtime;   // /schedule.json 的 mtime
    uint32_t frames_len;  // frames blob 的總 bytes（encode 時由呼叫端填）
} nc_sched_meta_t;

// 一筆排程：幾時送、送哪一整幀（幀由呼叫端預先 pack 好）
typedef struct {
    uint32_t ms;          // 由排程起點計的毫秒
    const uint8_t *frame; // 完整 NC4 幀（SOF..CRC）
    uint16_t len;
} nc_sched_item_t;

// 這個 decoded blob 的視圖（全部指向 caller 的緩衝，冇複製）
typedef struct {
    nc_sched_meta_t meta;
    uint32_t n_items;
    const uint8_t *items;    // item 表起點（8 B × n）
    const uint8_t *frames;   // frames blob 起點
} nc_sched_blob_t;

// CRC32（IEEE 802.3，反射、init 0xFFFFFFFF、xorout 0xFFFFFFFF）。
// 自己實作而唔用 esp_rom_crc32_le：呢個模組要喺 host test 直接編譯。
uint32_t nc_sched_crc32(const void *data, size_t len);

// encode 出嚟會幾大（唔含 cap 檢查）。參數非法回 0。
size_t nc_sched_size(const nc_sched_meta_t *meta, const nc_sched_item_t *items, size_t n);

// encode 成 cache blob；成功回寫入 byte 數，cap 唔夠／參數非法回 0。
// meta 的 frames_len 會由這裡計好寫入（caller 唔需要自己加）。
size_t nc_sched_encode(uint8_t *out, size_t cap, const nc_sched_meta_t *meta,
                       const nc_sched_item_t *items, size_t n);

// decode ＋ 完整驗證（magic／ver／長度／CRC／item 範圍／幀長下限）。
// 失敗：ESP_ERR_INVALID_ARG（NULL）／ESP_ERR_INVALID_SIZE（截斷／長度不符／
//       item 越界／幀太短）／ESP_ERR_INVALID_STATE（magic／ver 唔夾）／ESP_FAIL（CRC）。
esp_err_t nc_sched_decode(const uint8_t *buf, size_t len, nc_sched_blob_t *out);

// 第 i 筆（已驗證的 blob）：送出時刻（ms）。
uint32_t nc_sched_item_ms(const nc_sched_blob_t *b, size_t i);

// 第 i 筆的整幀（指標指向 blob 內部，冇複製）。
esp_err_t nc_sched_item_frame(const nc_sched_blob_t *b, size_t i,
                              const uint8_t **frame, size_t *len);

#ifdef __cplusplus
}
#endif
