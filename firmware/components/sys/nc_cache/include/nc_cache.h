// nc_cache — 通用 representation artifact cache。
//
// 用途：把「已 compile／已 mask 的表示」存落 FAT，開機只驗 source fingerprint；
// 命中就直接用，唔命中／壞檔就 rebuild。不是 zlib：payload 由 caller 決定
// （names 字典、mode 表、compiled UI IR…），decode 通常只是 index／apply。
//
// 檔案格式（32 B header，little-endian）：
//   0  magic "NCRED\0\0\0"
//   8  version u16
//   10 codec u8（0=none／representation）
//   11 reserved
//   12 src_size u32
//   16 src_mtime u32（兩個 field 由 caller 定義；例如 hash／count）
//   20 payload_len u32
//   24 payload_crc u32
//   28 hdr_crc u32（bytes 0..27）
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NC_CACHE_HDR_BYTES 32u
#define NC_CACHE_VERSION   1u
#define NC_CACHE_CODEC_NONE 0u

typedef struct {
    uint16_t version;
    uint8_t  codec;
    uint32_t src_size;
    uint32_t src_mtime;
} nc_cache_key_t;

typedef struct {
    uint16_t version;
    uint8_t  codec;
    uint32_t src_size;
    uint32_t src_mtime;
    uint32_t payload_len;
    bool     stale;        // key 唔夾但 allow_stale=true
} nc_cache_info_t;

// 讀 cache。payload 由 malloc 配置，caller free。
// key=NULL = 唔驗 fingerprint。
// key 唔夾：allow_stale=false → ESP_ERR_INVALID_STATE（唔回 payload）；
//             allow_stale=true  → 回 payload＋info.stale=true。
// header／CRC 壞：刪檔＋ESP_ERR_INVALID_STATE。
esp_err_t nc_cache_load(const char *path, const nc_cache_key_t *key,
                        bool allow_stale, uint8_t **payload, size_t *len,
                        nc_cache_info_t *info);
// atomic tmp→rename（有舊檔先留 .bak）。
esp_err_t nc_cache_save(const char *path, const nc_cache_key_t *key,
                        const void *payload, size_t len);
// 刪 cache（corruption／手動）。
esp_err_t nc_cache_drop(const char *path);

#ifdef __cplusplus
}
#endif
