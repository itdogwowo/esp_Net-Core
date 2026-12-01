// NC4 解碼器（傳輸無關）
//
// 架構（與 mp_Net-Core 的 BusSources → bus_decode → dispatch 同形）：
//
//   transport A ─┐
//   transport B ─┼─► nc4_parser_feed() ─► 解碼 ─► dispatch 表 ─► handler
//   transport C ─┘        （每個通道一個 parser）      （全域共用一個 decoder）
//
// 為什麼 parser 是「每個通道一個」而不是全域共用：
//   黏包／拆包的狀態屬於**單一連線**。兩個通道的半個幀混在同一個緩衝裡，
//   重同步會互相污染 —— MP 版也是每個 bus 各一個 StreamParser，共用同一個 Dispatcher。
//
// 解碼器不知道 bytes 從哪來；來源只透過 ctx 傳給 handler（logging / 回覆用）。

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "nc_buf.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NC4_SOF_0            0x4E   // 'N'
#define NC4_SOF_1            0x43   // 'C'
#define NC4_VERSION          4
#define NC4_HDR_LEN          9      // SOF(2) + VER(1) + ADDR(2) + CMD(2) + LEN(2)
#define NC4_CRC_LEN          4      // CRC32：覆蓋 VER..DATA，不含 SOF
// 單幀 DATA 上限。**經驗參數（magic number），不是協議限制** ——
// 協議的 LEN 是 uint16，最大 65535。8192 = 上游實測甜蜜點再加少少出界餘量。
// 它的作用是配 parser 緩衝（NC4_MAX_FRAME = 8205）。改它要同步上游 proto.py 的 MAX_PAYLOAD。
#define NC4_MAX_PAYLOAD      8192
#define NC4_MAX_FRAME        (NC4_HDR_LEN + NC4_MAX_PAYLOAD + NC4_CRC_LEN)
// 指令表的格數。**要對得起實際註冊量**：core 5 + test 11 + test bench 9 +
// ota 9 + file 10 = 44（測試映像）。曾經是 32 → 最後 4 條靜靜咁註冊失敗
// （STATUS_SET / FILE_QUERY 永遠答不到）。塞爆會印 ESP_LOGE（見 nc4.c）。
// 回覆幀的 JSON 上限。
//
// 2026-11-28 兩步：
//   ① 曾經改成「推到 frame 上限」（= payload-2），想避免被細數字卡停；
//   ② 但真正解法係**分頁**（0x1102 尾段 more＋timeout_ms，見
//      docs/03_notes/reply-paging.md）—— 放唔落就停、主機續頁，
//      所以緩衝**唔需要**同 frame 一樣大，回到細的。
// 這樣每個 decoder 由 8,211 B 回到 2,615 B（兩個 decoder 省 ~11.2 KB）。
// 這塊緩衝由 decoder 持有（plan 的 BULK class），**不放任務棧**。
#define NC4_REPLY_JSON_MAX   2600
#define NC4_REPLY_FRAME_MAX  (NC4_HDR_LEN + 2 + NC4_REPLY_JSON_MAX + NC4_CRC_LEN)

// 不變量：回覆幀永遠唔可以大過協議容許的 frame（推導錯就會喺編譯期爆）。
_Static_assert(NC4_REPLY_FRAME_MAX <= NC4_MAX_FRAME, "回覆幀大過 NC4_MAX_FRAME");
#define NC4_MAX_HANDLERS     48
#define NC4_ADDR_BROADCAST   0xFFFF

// ── 指令碼（與 slave/schema/*.json 對齊）──
#define NC4_CMD_REBOOT             0x100F
#define NC4_CMD_STATUS_GET         0x1101
#define NC4_CMD_STATUS_RSP         0x1102
// 0x1019 是空號，保留給 ASSET_RELOAD（見 docs/01_protocol/commands.md §3）。
// 它一度被定義成 RESET_TO_DOWNLOAD，從未實作，已刪。

typedef struct {
    uint16_t addr;
    uint16_t cmd;
    const uint8_t *data;   // payload 視圖（handler 返回後失效）
    uint16_t len;
} nc4_frame_t;

typedef struct nc4_decoder nc4_decoder_t;

// 回覆函式：transport 提供，負責把已打包好的整幀送出去
typedef esp_err_t (*nc4_send_fn)(void *arg, const uint8_t *frame, size_t len);

typedef struct {
    nc4_decoder_t *decoder;
    nc4_send_fn send;      // 可為 NULL（純接收的通道）
    void *send_arg;
    const char *source;    // "CDC" / "UART" / "WS" …
} nc4_ctx_t;

typedef void (*nc4_handler_t)(nc4_ctx_t *ctx, const nc4_frame_t *frame);

typedef struct nc4_parser nc4_parser_t;

// ── decoder：指令表（全域一個）──
nc4_decoder_t *nc4_decoder_create(void);
void nc4_decoder_destroy(nc4_decoder_t *decoder);

// 指令表是**靜態**的：新增指令請寫在模組的 const 表（見 nc_action.h），
// 由 nc_action_init() 在開機時統計＋一次配置。
// 以前有 nc4_decoder_on() / on_owner() / off_owner() 三個執行期註冊 API ——
// 已刪：留著只會讓人以為可以註冊，而實際上行不通（靜靜失敗正是之前最貴的 bug）。

// 給帳本／狀態用：目前註冊了幾條、第 i 條是誰的、某條 cmd 有沒有主人
size_t nc4_decoder_count(const nc4_decoder_t *decoder);
bool nc4_decoder_at(const nc4_decoder_t *decoder, size_t i, uint16_t *cmd,
                    const char **owner, nc4_handler_t *handler);
bool nc4_decoder_has(const nc4_decoder_t *decoder, uint16_t cmd);

// ── 位址模型（與 mp 版 §5 一致）──
// cid        我自己（協議層 2B）；未設定 = 0xFFFF = 什麼都收
// master_cid 我的上級；回覆預設填它，未設定 = 0xFFFF（廣播）
void nc4_decoder_set_cid(nc4_decoder_t *decoder, uint16_t cid);
uint16_t nc4_decoder_cid(const nc4_decoder_t *decoder);
void nc4_decoder_set_master_cid(nc4_decoder_t *decoder, uint16_t master_cid);
uint16_t nc4_decoder_master_cid(const nc4_decoder_t *decoder);

// 回覆位址：有 master_cid 用 master_cid，否則廣播
uint16_t nc4_reply_addr(const nc4_ctx_t *ctx);

// ── 收到幀的射頻來源 MAC（ESP-NOW 用）──────────────────────────
// 舊項目（mp_Net-Core）用「問者 MAC」做 FF 廣播回覆的節流鍵（_FF_REPLIED）。
// 我們的 core 只見到 link 名；所以傳輸層喺 feed 之前記低來源 MAC，
// handler 喺同一個 task 內查（ESP-NOW now_task → parser_frame → handler）。
// UART／USB 冇 MAC → 回 false，呼叫端 fallback 用 link 名。
void nc4_note_rx_source_mac(const uint8_t mac[6]);
bool nc4_rx_source_mac(uint8_t mac[6]);

// 診斷：廣播（FF）被政策 DROP 的累計次數。
uint32_t nc4_bcast_dropped(void);

// 這個 decoder 的回覆幀緩衝（NC4_REPLY_FRAME_MAX B，建立時配置好）。
// 由 decoder 獨佔：同一個 decoder 一次只跑一個 handler（有鎖），所以安全。
uint8_t *nc4_decoder_reply_buf(nc4_decoder_t *decoder);

// 接管外部提供的回覆幀（2026-11-10：plan 的 nc4.replyN → nc_buf）。
// 傳入之後 decoder 唔會再 free 它（生命週期由 plan／nc_buf 擁有）。
esp_err_t nc4_decoder_set_reply(nc4_decoder_t *decoder, void *buf);

// ── parser：每個通道一個 ──
// max_frame = 這條通道的 parser 緩衝大小；0 → NC4_MAX_FRAME
nc4_parser_t *nc4_parser_create(nc4_decoder_t *decoder, nc4_send_fn send, void *send_arg,
                                const char *source, size_t max_frame);

// 用一條已存在的 nc_buf（STREAM）當 parser 環 —— 管理器建好的 buffer 走這條
nc4_parser_t *nc4_parser_create_buf(nc_buf_t *ring, nc4_decoder_t *decoder,
                                    nc4_send_fn send, void *send_arg,
                                    const char *source);

// 在「外部已配好的區域」上建 parser（legacy：按 name 自己建 nc_buf）
nc4_parser_t *nc4_parser_create_in(void *region, size_t region_bytes,
                                   nc4_decoder_t *decoder, nc4_send_fn send,
                                   void *send_arg, const char *source);
void nc4_parser_destroy(nc4_parser_t *parser);

// 丟入任意長度的位元組流；處理黏包／拆包／錯位重同步
esp_err_t nc4_parser_feed(nc4_parser_t *parser, const uint8_t *data, size_t len);

// ── RX 前置過濾（transport 層用）──
// parser 只負責分幀；半雙工回音、線路簽名之類的「這幀是不是外來的」由
// transport 決定。回 true = 整幀丟棄（唔會轉寄、唔會 dispatch）。
// 由 main 在開機時裝一次（例：link 的 echo 表）。
typedef bool (*nc4_rx_filter_fn)(const char *source, const uint8_t *frame,
                                 size_t len, void *arg);
void nc4_set_rx_filter(nc4_rx_filter_fn fn, void *arg);

// ── 零複製（frame-aligned）──
// 看 9 B 表頭判斷整幀長度；不是合法表頭（SOF/VER/LEN）回 0。
// transport 可以「先 peek 表頭、再 recv 剛好一整幀」，於是 parser 不必有 ring。
size_t nc4_header_total(const uint8_t *hdr);

// 直接解析一個完整 frame：buf 必須從 SOF 開始，len == 13 + LEN。
// 不複製、不進 ring；handler 執行期間 frame.data 指向 buf+9，回傳後失效。
// 回傳 ESP_OK / ESP_ERR_INVALID_SIZE（不是一幀）/ ESP_ERR_INVALID_CRC。
esp_err_t nc4_parser_frame(nc4_parser_t *parser, const uint8_t *buf, size_t len);

// 清掉「半個 frame」的殘留。
// TCP 斷線時若正好停在一幀中間，parser 會留著那個殘幀等後續 bytes；
// 下一條連線的資料會被接在它後面，於是小指令全被吞掉（看起來像「卡住」）。
// 新連線 = 新位元組流 → 這條一定要呼叫。
void nc4_parser_reset(nc4_parser_t *parser);

// 壞幀統計（指標可為 NULL）。以前 CRC 錯了只會靜靜前移 1 byte，
// 外面完全看不出來 —— 現在至少數得到。
//   crc_err：CRC32 對不上（雜訊 / 撕裂 / 對端算錯）
//   bad_hdr：VER 不對或 LEN 超上限（多半是根本沒對上 SOF）
void nc4_parser_errors(const nc4_parser_t *parser, uint32_t *crc_err, uint32_t *bad_hdr);

// 自我測試：建立一個小 RING parser，餵兩個 frame（第二個跨環），
// 檢查 CRC／header 都對、max payload 有更新。回 true = 通過。
bool nc4_parser_selftest(void);

// A/B：同一批 frame 分別餵 RING parser 與線性 STREAM parser，量 us 與完成幀數。
// 只在 tests 指令用；回 true = 兩邊都完成 frames 幀。
bool nc4_parser_bench(uint32_t frames, uint32_t payload,
                      uint32_t *ring_us, uint32_t *lin_us,
                      uint32_t *ring_n, uint32_t *lin_n);

// 尺寸量測：這條線收過的最大 payload（max_dlen 含被丟棄的超大幀，max_ok 只算成功 dispatch 的）。
// 用途：parser region = 13 + max_dlen + 餘裕 —— 用實測取代「先給 8 KB」。
void nc4_parser_peaks(const nc4_parser_t *parser, uint32_t *max_dlen, uint32_t *max_ok);

// 清空統計（crc_err / bad_hdr / 峰值）。量測工具用它把 before/after 的窗口對齊。
void nc4_parser_reset_stats(nc4_parser_t *parser);

// ── 跨核轉寄 queue（2026-11-09）──
// 目的核 decode loop 每輪呼叫；回傳這次送了幾幀。
int nc4_fwd_poll(int core);
// STATUS 用：{"core0":{"frames":..,"drops":..,"err":..},"core1":{...}}
size_t nc4_fwd_json(char *buf, size_t cap);

// ── 打包（給 transport 當 send 用；也可給 handler 產生回覆）──
// 回傳實際長度；容量不足回 -1（不寫、不 raise）
int nc4_pack_into(uint8_t *buf, size_t cap, uint16_t cmd, uint16_t addr,
                  const uint8_t *payload, size_t payload_len);

#ifdef __cplusplus
}
#endif
