// SD 驅動本體：只存「而家係邊張卡、VFS 叫咩、raw sector 點讀寫」。
//
// 刻意唔喺呢度開卡／掛 FAT：兩件事都要 hardware.json（腳位、頻率）同 store
// （FAT 擁有權、USB MSC 交接）一齊決定，屬組裝層責任（見 driver-layer.md §3 規則 4）。
// 呢個 component 只係「卡嘅 handle 放邊度」＋「點用佢讀寫」。
#include <string.h>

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

bool nc_drv_sd_id(nc_drv_sd_id_t *out)
{
    if (s_card == NULL || out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->mfg_id = s_card->cid.mfg_id;
    out->oem_id = s_card->cid.oem_id;
    memcpy(out->name, s_card->cid.name, sizeof(out->name) - 1);
    out->revision = s_card->cid.revision;
    out->serial = s_card->cid.serial;
    out->date = s_card->cid.date;
    out->tr_speed = s_card->csd.tr_speed;
    out->cmd_class = s_card->csd.card_command_class;
    out->csd_ver = s_card->csd.csd_ver;
    out->max_freq_khz = (int)s_card->max_freq_khz;
    out->real_freq_khz = s_card->real_freq_khz;
    out->is_uhs1 = s_card->is_uhs1;
    out->log_bus_width = (int)s_card->log_bus_width;
    out->ssr_alloc_unit_kb = s_card->ssr.alloc_unit_kb;
    out->ssr_erase_size_au = s_card->ssr.erase_size_au;
    out->ssr_erase_timeout = s_card->ssr.erase_timeout;
    out->ssr_erase_offset = s_card->ssr.erase_offset;
    out->ssr_discard = s_card->ssr.discard_support;
    out->ssr_fule = s_card->ssr.fule_support;
    return true;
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
