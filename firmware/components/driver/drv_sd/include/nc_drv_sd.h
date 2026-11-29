// SD（sdmmc）驅動：卡本身的真相 ＋ raw sector 存取 ＋（測試映像）link-time 計數。
//
// 為什麼要切這一層（2026-11-30，audit §7／handover §3）：
//   · 卡的建立／持有仍然喺 main 的 sd_boot()（佢要 hardware.json、store、VFS 三樣一齊
//     決定），但**量測**（0xF012–0xF019）要同一張卡，唔可以再寫喺 main.c。
//   · driver 唔知道 NC4、唔知道命令、唔知道 bench；只回答「係邊張卡、sector 點讀寫、
//     數到幾多 sector」。上層（main／lab）自己決定咩時候用（同 drv_uart 的邊界一樣）。
//   · `__wrap_sdmmc_*` 一定要有 component 同時放 linker flag 同 wrapper 定義，
//     兩邊 gate 同一個開關（NC_ENABLE_TESTS）先唔會出現「release link 失敗」。
//     見 nc_drv_sd_io.c／CMakeLists.txt。
//
// 生命週期：main 開機 sd_boot() 成功後 nc_drv_sd_attach()；VFS 掛載成功後
// nc_drv_sd_set_drive()。呢個 component 唔配置任何記憶體（buffers 由用家負責，
// 見 docs/03_notes/driver-layer.md 規則 6）。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
// sdmmc_card_t 係匿名的 typedef struct（sd_protocol_types.h），冇 struct tag，
// 唔可以前置宣告 —— 所以 header 直接帶 sdmmc 的公開型別。main 本身已經有同樣
// 的 include（sd_boot 用 sdmmc_card_t），唔會多一層相依。
#include "sdmmc_cmd.h"

#ifdef __cplusplus
extern "C" {
#endif

// link-time wrap 計到的 sector 數（累計；測試映像以外恆 0）
typedef struct {
    uint32_t wr_calls;      // sdmmc_write_sectors 被呼叫幾次
    uint32_t wr_sectors;    // 累計寫了幾個 512 B sector
    uint32_t rd_calls;      // 讀同上
    uint32_t rd_sectors;
} nc_sd_io_stat_t;

// ── 登記（main 在 sd_boot／sd_vfs_mount 時交出來）──
// mount_point 係 VFS 前綴（例如 "/sd"）；只存指標，呼叫端要保證字串長命（main 用
// macro 字面值／static array）。
void nc_drv_sd_attach(sdmmc_card_t *card, const char *mount_point);
void nc_drv_sd_detach(void);

bool nc_drv_sd_ready(void);            // 有卡（已 card init）＝true；同 VFS 有冇掛無關
const char *nc_drv_sd_mount(void);     // 未 attach 時回 NULL
void nc_drv_sd_set_drive(const char *drive);   // FATFS 磁碟號（"0:"、"1:"…）
const char *nc_drv_sd_drive(void);     // 未掛 VFS 時回 "-"

// 卡嘅實際匯流排（給量測輸出用）：未 attach 時 width=0、freq=-1
unsigned nc_drv_sd_bus_width(void);
// 卡片 sector 總數（CSD capacity）；未 attach 時回 0
uint32_t nc_drv_sd_sector_count(void);

// 卡身份／能力（診斷「卡體質」用；未 attach 回 false）
typedef struct {
    int  mfg_id;          // manufacturer id
    int  oem_id;          // OEM/product id
    char name[9];         // product name（CID 8 chars + NUL）
    int  revision;
    int  serial;
    int  date;            // 製造日期（CID 編碼，見 lab 0xF05E 解碼）
    int  tr_speed;        // CSD 最大 transfer speed 欄位
    int  cmd_class;       // CSD card command class
    int  csd_ver;
    int  max_freq_khz;    // 卡支援最高頻率
    int  real_freq_khz;   // 實際工作頻率
    bool is_uhs1;
    int  log_bus_width;   // log2(支援 bus width)
    uint32_t ssr_alloc_unit_kb;
    uint32_t ssr_erase_size_au;
    uint32_t ssr_erase_timeout;
    uint32_t ssr_erase_offset;
    bool ssr_discard;
    bool ssr_fule;
} nc_drv_sd_id_t;
bool nc_drv_sd_id(nc_drv_sd_id_t *out);
int nc_drv_sd_freq_khz(void);

// ── raw sector 存取（繞過 FATFS；量測分辨「卡慢」定「FATFS 慢」）──
// 阻塞語義：同 sdmmc_read_sectors()／sdmmc_write_sectors() —— 完成才返回。
// 未 attach → ESP_ERR_INVALID_STATE。
esp_err_t nc_drv_sd_read_sectors(void *dst, uint32_t start_sector, size_t count);
esp_err_t nc_drv_sd_write_sectors(const void *src, uint32_t start_sector, size_t count);

// 讀累計計數（測試映像才有 wrapper；release 全部 0）
void nc_drv_sd_io_stat(nc_sd_io_stat_t *out);

#ifdef __cplusplus
}
#endif
