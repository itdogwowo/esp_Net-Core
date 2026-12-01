// 節點發現（搜尋掃描）payload 編解碼 —— 純邏輯、冇 platform 依賴，host 可測。
//
// 參考 mp_Net-Core（2026-10 真機定案）：
//   0x1002 SLAVE_ANNOUNCE  節點 → 廣播（單向、不回）
//   0x100D IDENTIFY_REQ    主控 → 廣播（reply_cid / timeout_ms / force）
//   0x100E IDENTIFY_RSP    節點 → reply_cid（抖動後單播回）
//
// 教訓：
//   · 身分（你是誰）≠ 方向（我聽誰）；回覆位址只作用於「這一封」。
//   · 廣播點名會令所有節點同一瞬間回話 → 用 timeout_ms 抖動視窗＋重試攤平。
//   · 舊客戶端（MicroPython）payload 冇 `ver` → 本版加 ver 欄位，唔追求 bit 兼容。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NC4_DISC_VER            1

#define NC4_DISC_ROLE_UNKNOWN   0
#define NC4_DISC_ROLE_MASTER    1
#define NC4_DISC_ROLE_SLAVE     2

// payload 長度（固定、little-endian；逐欄位手寫，避免 struct padding）
#define NC4_DISC_REQ_LEN        6    // ver u8, reply_cid u16, timeout_ms u16, force u8
#define NC4_DISC_RSP_LEN        26   // ver, cid u16, role u8, mac[6], fw u32, app u32, up_s u32, caps u32
#define NC4_DISC_ANN_LEN        18   // ver, cid u16, role u8, mac[6], fw u32, app u32

typedef struct {
    uint16_t reply_cid;      // 0xFFFF = 廣播回覆模式
    uint16_t timeout_ms;     // 抖動視窗；0 = 立即回（兼容）
    uint8_t  force;          // FF 模式：強制重新自我介紹
} nc4_disc_req_t;

typedef struct {
    uint16_t cid;
    uint8_t  role;
    uint8_t  mac[6];
    uint32_t fw_hash;
    uint32_t app_hash;
    uint32_t up_s;
    uint32_t caps;           // bit0 uart, bit1 espnow, bit2 pixel, bit3 file, bit4 ota
} nc4_disc_node_t;

size_t nc4_disc_encode_req(uint8_t *buf, size_t cap, const nc4_disc_req_t *r);
bool   nc4_disc_parse_req(const uint8_t *buf, size_t len, nc4_disc_req_t *out);

size_t nc4_disc_encode_rsp(uint8_t *buf, size_t cap, const nc4_disc_node_t *n);
bool   nc4_disc_parse_rsp(const uint8_t *buf, size_t len, nc4_disc_node_t *out);

size_t nc4_disc_encode_announce(uint8_t *buf, size_t cap, const nc4_disc_node_t *n);
bool   nc4_disc_parse_announce(const uint8_t *buf, size_t len, nc4_disc_node_t *out);

// k 次獨立隨機延遲（毫秒，含端點）——同一節點的重試用自己抽的隨機，
// 唔可以固定間隔（固定間隔會令兩次都撞同一批節點）。
// `rnd` 由呼叫端提供（firmware: esp_random；host: 可注入）。
// 回傳實際寫入 out 的個數（k 上限 8）。
size_t nc4_disc_random_delays(uint16_t timeout_ms, uint8_t k,
                              uint32_t (*rnd)(void), uint16_t *out);

#ifdef __cplusplus
}
#endif
