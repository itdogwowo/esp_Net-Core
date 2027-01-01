// nc_mode_media_prep.h — mode media 檔案預備 barrier 的 owner ack（2027-01-02）。
//
// 分層：
//   · content（render_task）發佈 PREPARE intent（prep_id＋need_mask）之後，
//     等 player_task（video／audio owner）真正做好檔案預備才 release 時間軸。
//   · 每個 owner 一個 ack slot（32-bit atomic）：prep_id = OK；prep_id | FAIL = 失敗。
//     一個 slot 只有一個 writer；content 只讀。prep_id 每次 prepare 遞增，
//     舊 ack／舊 prep 自然唔匹配（pause／stop／reload／新 apply 都安全）。
//   · 「改完 state」唔算 ready：owner 要真正做到 video 首幀 decode／audio 開檔
//     驗證 armed 才寫 OK。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NC_MODE_PREP_VIDEO 0x01u
#define NC_MODE_PREP_AUDIO 0x02u
#define NC_MODE_PREP_PIXEL 0x04u

#define NC_MODE_PREP_FAIL_BIT 0x80000000u

// content：開新一輪 prepare（清舊 ack）。
void nc_mode_media_prep_begin(uint32_t prep_id, uint8_t need_mask);

// owner：video（player_task）／audio（player_task）／pixel（paint）預備完成後叫。
void nc_mode_media_prep_ack(uint8_t owner, uint32_t prep_id, bool ok);

// content：poll ack。回傳 ready bits（需要 bit 全部 ack OK），*fail_mask 為失敗 bits。
uint8_t nc_mode_media_prep_poll(uint32_t prep_id, uint8_t need_mask,
                                uint8_t *fail_mask);

void nc_mode_media_prep_reset(void);

#ifdef __cplusplus
}
#endif
