// State manager 的 FAT resource 索引（Phase 1）。
//
// 只做「有哪些檔、幾大、幾時改、係咩 kind」；唔讀 payload、唔 hash、唔 parse、
// 唔存 handle。JSON domain 自己 parse；.nce／.nct 由 effect／task manager 拿
// path 後自己 open／validate／load。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NC_STATE_FILE_MAX      96
#define NC_STATE_FILE_PATH_MAX 96

typedef enum {
    NC_STATE_FILE_JSON = 0,
    NC_STATE_FILE_NCE,
    NC_STATE_FILE_NCT,
    NC_STATE_FILE_BIN,
    NC_STATE_FILE_OTHER,
} nc_state_file_kind_t;

typedef struct {
    char     path[NC_STATE_FILE_PATH_MAX];   // 絕對 path（/data/...）
    uint32_t size;
    uint32_t mtime;
    uint8_t  kind;                            // nc_state_file_kind_t
} nc_state_file_t;

// 掛 FAT／seed 之後、任何 domain 讀 resource 之前叫一次。
esp_err_t nc_state_files_boot(void);

// 每 2 s 由 file_action tick 叫；有變更才 gen++。
void nc_state_files_tick(void);

uint32_t nc_state_files_gen(void);
size_t   nc_state_files_count(void);
const nc_state_file_t *nc_state_files_at(size_t i);
const nc_state_file_t *nc_state_files_find(const char *path);
size_t   nc_state_files_count_kind(nc_state_file_kind_t kind);

// file action／task manager 寫完檔後通知；NULL = 即刻重掃全部。
// 只更新 metadata／gen，唔會 parse 內容。
esp_err_t nc_state_files_notify(const char *path);

const char *nc_state_files_kind_name(nc_state_file_kind_t kind);

#ifdef __cplusplus
}
#endif
