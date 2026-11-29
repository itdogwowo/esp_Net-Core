// SD 驅動本體：只存「而家係邊張卡、VFS 叫咩、raw sector 點讀寫」。
//
// 刻意唔喺呢度開卡／掛 FAT：兩件事都要 hardware.json（腳位、頻率）同 store
// （FAT 擁有權、USB MSC 交接）一齊決定，屬組裝層責任（見 driver-layer.md §3 規則 4）。
// 呢個 component 只係「卡嘅 handle 放邊度」＋「點用佢讀寫」。
#include "nc_drv_sd.h"

static sdmmc_card_t *s_card;
static const char *s_mount;          // NULL = 未 attach
static const char *s_drive = "-";    // "-" = 未掛 VFS

void nc_drv_sd_attach(sdmmc_card_t *card, const char *mount_point)
{
    s_card = card;
    s_mount = mount_point;
}

void nc_drv_sd_detach(void)
{
    s_card = NULL;
    s_mount = NULL;
    s_drive = "-";
}

bool nc_drv_sd_ready(void)
{
    return s_card != NULL;
}

const char *nc_drv_sd_mount(void)
{
    return s_mount;
}

void nc_drv_sd_set_drive(const char *drive)
{
    s_drive = (drive != NULL) ? drive : "-";
}

const char *nc_drv_sd_drive(void)
{
    return s_drive;
}

unsigned nc_drv_sd_bus_width(void)
{
    if (s_card == NULL) {
        return 0;
    }
    return (s_card->host.flags & SDMMC_HOST_FLAG_4BIT) ? 4 : 1;
}

int nc_drv_sd_freq_khz(void)
{
    return (s_card != NULL) ? s_card->host.max_freq_khz : -1;
}

uint32_t nc_drv_sd_sector_count(void)
{
    return (s_card != NULL) ? (uint32_t)s_card->csd.capacity : 0u;
}

esp_err_t nc_drv_sd_read_sectors(void *dst, uint32_t start_sector, size_t count)
{
    if (s_card == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return sdmmc_read_sectors(s_card, dst, start_sector, count);
}

esp_err_t nc_drv_sd_write_sectors(const void *src, uint32_t start_sector, size_t count)
{
    if (s_card == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return sdmmc_write_sectors(s_card, src, start_sector, count);
}
