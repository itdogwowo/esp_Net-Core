#pragma once

#include <stdbool.h>
#include <stdint.h>

// UI 每個 FAT 圖層各自記住「上次處理／嘗試過的版本」。
// 為何要獨立 stamp：theme 同 icons 係兩個檔，唔可以共用同一個 stat 結果；
// 亦要記住壞版本（mtime/size），同一個壞檔唔好每秒重試洗 log。
typedef struct {
    bool     present;
    uint32_t mtime;
    long     size;
} nc_ui_file_stamp_t;

static inline bool nc_ui_stamp_changed(const nc_ui_file_stamp_t *seen,
                                       const nc_ui_file_stamp_t *now)
{
    if (seen->present != now->present) {
        return true;
    }
    if (!now->present) {
        return false;
    }
    return seen->mtime != now->mtime || seen->size != now->size;
}

static inline void nc_ui_stamp_store(nc_ui_file_stamp_t *seen,
                                     const nc_ui_file_stamp_t *now)
{
    *seen = *now;
}
