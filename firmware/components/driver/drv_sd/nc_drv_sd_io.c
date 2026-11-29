// SD sector 計數：link-time `--wrap`，證明 FATFS 每次 disk_write 帶幾個 sector。
//
// 為什麼放喺 driver：
//   · 之前 wrapper 定義喺 main.c、`-Wl,--wrap` 旗標喺 main/CMakeLists，
//     兩邊用唔同 gate（wrapper 喺 `#if NC_HAS_USB` 內、旗標睇 NC_ENABLE_TESTS），
//     2026-11-27 就撞過 release link 失敗（undefined __wrap_sdmmc_write_sectors）。
//   · 現在 wrapper 同旗標都喺呢個 component，同一個開關（NC_ENABLE_TESTS）：
//     測試映像 → 有 wrapper＋有 --wrap；release → 兩樣都冇。
//   · lab 只經 nc_drv_sd_io_stat() 讀數字，唔需要識 sdmmc 型別。
#include "nc_drv_sd.h"

// 計數器本身 release 都保留（stat 回 0）；只有 wrapper 被 gate。
// 唔好把呢兩個 static 搬入 #if：nc_drv_sd_io_stat() 兩個 build 都要有定義。
static volatile uint32_t s_wr_calls;
static volatile uint32_t s_wr_sectors;
static volatile uint32_t s_rd_calls;
static volatile uint32_t s_rd_sectors;

void nc_drv_sd_io_stat(nc_sd_io_stat_t *out)
{
    if (out == NULL) {
        return;
    }
    out->wr_calls = s_wr_calls;
    out->wr_sectors = s_wr_sectors;
    out->rd_calls = s_rd_calls;
    out->rd_sectors = s_rd_sectors;
}

#if defined(NC_ENABLE_TESTS) && NC_ENABLE_TESTS

#include "sdmmc_cmd.h"

// __real_* 由 linker 的 --wrap 解析：`--wrap=sdmmc_write_sectors` 會把
// 所有呼叫重新指向 __wrap_…，而 __real_… 指回原本的 sdmmc_write_sectors。
// 所以呢兩個宣告唔可以自己 include 一個真的定義。
esp_err_t __real_sdmmc_write_sectors(sdmmc_card_t *card, const void *src,
                                     size_t start_sector, size_t sector_count);
esp_err_t __real_sdmmc_read_sectors(sdmmc_card_t *card, void *dst,
                                    size_t start_sector, size_t sector_count);

esp_err_t __wrap_sdmmc_write_sectors(sdmmc_card_t *card, const void *src,
                                     size_t start_sector, size_t sector_count)
{
    s_wr_calls++;
    s_wr_sectors += (uint32_t)sector_count;
    return __real_sdmmc_write_sectors(card, src, start_sector, sector_count);
}

esp_err_t __wrap_sdmmc_read_sectors(sdmmc_card_t *card, void *dst,
                                    size_t start_sector, size_t sector_count)
{
    s_rd_calls++;
    s_rd_sectors += (uint32_t)sector_count;
    return __real_sdmmc_read_sectors(card, dst, start_sector, sector_count);
}

#endif  // NC_ENABLE_TESTS
