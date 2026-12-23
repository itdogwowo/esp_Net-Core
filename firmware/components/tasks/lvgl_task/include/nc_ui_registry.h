// nc_ui_registry — page 自動登記（embedded pages ＋ FAT /data/ui/pages/*.json）。
//
// 目的：加一頁 = 放一個 JSON（build-time 放 firmware/components/ui/lvgl/pages/，runtime 放 FAT），
// 佢自動成為 Home／Category 的一個選擇；唔需要改 C／project.pages[]／import 清單。
//
// 契約：
//   · 每個 entry 只存 meta；頁面 JSON 在真正 enter 時才讀。
//   · FAT 同名頁覆蓋 embedded；刪 FAT 回復 embedded。
//   · 掃描只讀有變的檔案（mtime/size）；1 秒一次。
//   · hidden（home／category）唔出現在 Home／Category 清單。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NC_UI_REG_MAX      32
#define NC_UI_REG_ID_MAX   24
#define NC_UI_REG_STR_MAX  48
#define NC_UI_CAT_MAX      8

typedef struct {
    char     id[NC_UI_REG_ID_MAX];
    char     title[NC_UI_REG_STR_MAX];
    char     desc[NC_UI_REG_STR_MAX];
    char     icon[24];
    char     accent[16];
    char     category[NC_UI_REG_ID_MAX];
    uint16_t order;
    bool     fat;          // true = FAT 覆蓋／新增
    bool     hidden;       // home／category
    bool     valid;
    uint32_t mtime;
    long     size;
} nc_ui_reg_entry_t;

typedef struct {
    char     id[NC_UI_REG_ID_MAX];
    char     title[NC_UI_REG_STR_MAX];
    char     icon[24];
    uint16_t order;
    int      count;        // visible pages
} nc_ui_reg_cat_t;

// 開機一次：讀 ui.json（FAT→embedded）、抄 embedded meta、掃 FAT。
void nc_ui_registry_init(void);
// 週期掃描（1 s）；gen 變 = 有加／刪／改。
void nc_ui_registry_tick(uint32_t now_ms);

uint32_t nc_ui_registry_gen(void);
int      nc_ui_registry_count(void);
const nc_ui_reg_entry_t *nc_ui_registry_at(int idx);
const nc_ui_reg_entry_t *nc_ui_registry_find(const char *id);
bool     nc_ui_registry_visible(const nc_ui_reg_entry_t *e);

// 分類（由 ui.json categories ＋ page meta 自動統計；main 隱藏）。
int      nc_ui_registry_categories(nc_ui_reg_cat_t *out, int cap);
const nc_ui_reg_cat_t *nc_ui_registry_category(const char *id);
const char *nc_ui_registry_category_title(const char *id);

// 目前 category 頁的 filter（"" = 無；provider ui.pages 用它）。
void     nc_ui_registry_set_category(const char *id);
const char *nc_ui_registry_get_category(void);

// 全域 ui.json（LV settings）。
const char *nc_ui_registry_start_page(void);
// ui.json 的 on_end（-1 未設、0 loop、1 next、2 stop；CP-F display-only 預覽倒數用）
int8_t nc_ui_registry_mode_on_end(void);
uint32_t    nc_ui_registry_refresh_ms(void);
uint32_t    nc_ui_registry_page_cache(void);

#ifdef __cplusplus
}
#endif
