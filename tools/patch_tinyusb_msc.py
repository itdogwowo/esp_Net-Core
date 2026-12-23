#!/usr/bin/env python3
"""加一個 media-ready 閘門俾 esp_tinyusb 3.0.1 的 MSC（管理組件唔入 git）。

為什麼要呢個檔：
  `firmware/managed_components/` 唔入 git；component manager 喺 configure 時會抓
  esp_tinyusb 3.0.1。上游 `tud_msc_test_unit_ready_cb()` 只係睇 storage 有冇 map 到
  LUN 同 mount_point == USB，READ_CAPACITY 就直接報 raw medium 的 sector count。
  即係 storage 一 map 就對 Windows 講「media ready」，但嗰刻 FAT 可能仲未 mount、
  未驗證可讀。Windows 會先派 drive letter，之後 USB 重連／I/O 失敗就出
  「位置無法使用」。

  呢個 project 用 TinyUSB 之前會自己 wl_mount + FatFS 做 owner 仲裁。所以加一個
  explicit media-ready 狀態：driver 由 nc_store 安裝時開 manual_media_ready，
  新 storage 預設 NOT READY；直到 nc_store 驗完 FAT 可讀、并且喺 disconnect 之後
  才叫 tinyusb_msc_set_media_ready(handle, true)，再 tud_connect() 令 host 用
  clean enumeration 見到一顆真正準備好的碟：
    - TEST UNIT READY：未 ready 回 NOT READY；ready 才 true
    - READ CAPACITY：未 ready 回 0 sectors；ready 才報實際容量
    - READ10／WRITE10：未 ready 一律拒絕（async 同 sync path 都係）
  CDC（NC4）唔受影響，仍然可以早啲 enumerate —— 分開「通訊」同「碟 ready」兩件事。

  冇開 manual_media_ready 的舊 caller 照舊一建立就 ready，唔改上游預設語義。

呼叫方式：
    tools/patch_tinyusb_msc.py
    tools/patch_tinyusb_msc.py --component <espressif__esp_tinyusb 目錄>
    tools/patch_tinyusb_msc.py --check     # 0 = 已補齊，1 = 未補

firmware/CMakeLists.txt 喺 project() 之後自動叫呢支；腳本 idempotent，已補過唔會
再寫檔，正常 configure 唔會令 component 每次重新編譯。
"""
from __future__ import annotations

import argparse
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_COMPONENT = ROOT / "firmware" / "managed_components" / "espressif__esp_tinyusb"
MARK = "nc-media-ready"

# 每項 = (相對檔案, 說明, 原文, 補丁後)。原文必須在該版本上游檔案恰好出現一次；
# 已補過就以「補丁後」整段仍在檔案裡面判斷，唔靠單一 marker（同檔有多個 hunk）。
PATCHES: list[tuple[str, str, str, str]] = []


def add(rel: str, what: str, old: str, new: str) -> None:
    PATCHES.append((rel, what, old, new))


HEADER = "include/tinyusb_msc.h"
SOURCE = "tinyusb_msc.c"


add(
    HEADER,
    "driver flag：由 caller 控制 media ready",
    """        struct {
            uint16_t auto_mount_off: 1;     /*!< Disable automatic remounting on USB connect and disconnect. */
            uint16_t reserved15: 15;        /*!< Reserved, set to 0. */
        };
""",
    """        struct {
            uint16_t auto_mount_off: 1;     /*!< Disable automatic remounting on USB connect and disconnect. */
            /* nc-media-ready: caller controls readiness with tinyusb_msc_set_media_ready(). */
            uint16_t manual_media_ready: 1;
            uint16_t reserved14: 14;        /*!< Reserved, set to 0. */
        };
""",
)

add(
    HEADER,
    "public API：tinyusb_msc_set_media_ready()",
    """esp_err_t tinyusb_msc_set_storage_callback(tusb_msc_callback_t callback, void *arg);

/**
 * @brief Format a storage instance with a FAT filesystem.
""",
    """esp_err_t tinyusb_msc_set_storage_callback(tusb_msc_callback_t callback, void *arg);

/**
 * @brief nc-media-ready: tell TinyUSB whether this storage is ready for host I/O.
 *
 * When the driver is installed with user_flags.manual_media_ready = 1, a new storage
 * starts NOT READY. Until this is called with ready=true, TEST UNIT READY reports
 * NOT READY, READ CAPACITY reports zero, and READ10/WRITE10 are refused. This lets
 * the owner finish mounting and checking the filesystem before the host sees a drive.
 *
 * @param[in] handle Storage handle returned by a storage creation function.
 * @param[in] ready  true = media is fully prepared for host access.
 *
 * @return ESP_OK; ESP_ERR_INVALID_STATE if the MSC driver or storage is not initialised.
 */
esp_err_t tinyusb_msc_set_media_ready(tinyusb_msc_storage_handle_t handle, bool ready);

/**
 * @brief Format a storage instance with a FAT filesystem.
""",
)

add(
    SOURCE,
    "internal driver flags 對應 public manual_media_ready bit",
    """            struct {
                // User config - 16 bits
                uint32_t auto_mount_off: 1;         /**< If true, turn off automatically mount on USB host connection */
                uint32_t user_reserved15: 15;       /**< Reserved for future use */
                // Internal config - 16 bits
""",
    """            struct {
                // User config - 16 bits
                uint32_t auto_mount_off: 1;         /**< If true, turn off automatically mount on USB host connection */
                /* nc-media-ready: bit 1; nc_store sets this through tinyusb_msc_driver_config_t.user_flags. */
                uint32_t manual_media_ready: 1;
                uint32_t user_reserved14: 14;       /**< Reserved for future use */
                // Internal config - 16 bits
""",
)

add(
    SOURCE,
    "storage object 加 media_ready 狀態",
    """    tinyusb_msc_mount_point_t mount_point;      /*!< Current mount point type (application or USB host). */
    // Optimisation purpose
""",
    """    tinyusb_msc_mount_point_t mount_point;      /*!< Current mount point type (application or USB host). */
    bool media_ready;                           /*!< nc-media-ready: host may access the medium only when true. */
    // Optimisation purpose
""",
)

add(
    SOURCE,
    "新 storage 預設 ready；manual flag 時預設 NOT READY",
    """    storage_obj->medium = medium;
    storage_obj->mount_point = TINYUSB_MSC_STORAGE_MOUNT_USB; // Default mount point is USB host
    storage_obj->deffered_writes = 0;
""",
    """    storage_obj->medium = medium;
    storage_obj->mount_point = TINYUSB_MSC_STORAGE_MOUNT_USB; // Default mount point is USB host
    /* nc-media-ready: legacy callers stay ready immediately; nc_store opts into explicit gating. */
    storage_obj->media_ready = !p_msc_driver->constant.flags.manual_media_ready;
    storage_obj->deffered_writes = 0;
""",
)

add(
    SOURCE,
    "setter：tinyusb_msc_set_media_ready()",
    """esp_err_t tinyusb_msc_install_driver(const tinyusb_msc_driver_config_t *config)
{
    return msc_driver_install(config, false);
}
""",
    """/* nc-media-ready: nc_store calls this only after FAT is mounted and readable. */
esp_err_t tinyusb_msc_set_media_ready(tinyusb_msc_storage_handle_t handle, bool ready)
{
    ESP_RETURN_ON_FALSE(p_msc_driver != NULL, ESP_ERR_INVALID_STATE, TAG, "MSC driver is not initialized");
    ESP_RETURN_ON_FALSE(handle != NULL, ESP_ERR_INVALID_STATE, TAG, "MSC storage is not initialized");
    msc_storage_obj_t *storage = (msc_storage_obj_t *)handle;
    MSC_ENTER_CRITICAL();
    storage->media_ready = ready;
    MSC_EXIT_CRITICAL();
    return ESP_OK;
}

esp_err_t tinyusb_msc_install_driver(const tinyusb_msc_driver_config_t *config)
{
    return msc_driver_install(config, false);
}
""",
)

add(
    SOURCE,
    "async host I/O：media_ready=false 時拒絕 READ/WRITE",
    """    MSC_ENTER_CRITICAL();
    bool found = _msc_storage_get_by_lun(lun, &storage);
    const bool blocked = found && storage != NULL && storage->host_io_blocked;
    if (found && storage != NULL && !blocked) {
""",
    """    MSC_ENTER_CRITICAL();
    bool found = _msc_storage_get_by_lun(lun, &storage);
    /* nc-media-ready: mapped LUN is not enough; no host I/O before the owner arms media. */
    const bool blocked = found && storage != NULL &&
                         (!storage->media_ready || storage->host_io_blocked);
    if (found && storage != NULL && !blocked) {
""",
)

add(
    SOURCE,
    "TEST UNIT READY：要 media_ready 才答 true",
    """bool tud_msc_test_unit_ready_cb(uint8_t lun)
{
    msc_storage_obj_t *storage = NULL;
    bool host_io_blocked = false;

    MSC_ENTER_CRITICAL();
    bool found = _msc_storage_get_by_lun(lun, &storage);
#if (CONFIG_TINYUSB_MSC_ASYNC_IO)
    // Being mounted for the application: report it like a storage already mounted there
    host_io_blocked = found && (storage != NULL) && storage->host_io_blocked;
#endif // CONFIG_TINYUSB_MSC_ASYNC_IO
    MSC_EXIT_CRITICAL();

    if (found && (storage != NULL) && (storage->mount_point == TINYUSB_MSC_STORAGE_MOUNT_USB) && !host_io_blocked) {
""",
    """bool tud_msc_test_unit_ready_cb(uint8_t lun)
{
    msc_storage_obj_t *storage = NULL;
    bool host_io_blocked = false;
    bool media_ready = false;

    MSC_ENTER_CRITICAL();
    bool found = _msc_storage_get_by_lun(lun, &storage);
#if (CONFIG_TINYUSB_MSC_ASYNC_IO)
    // Being mounted for the application: report it like a storage already mounted there
    host_io_blocked = found && (storage != NULL) && storage->host_io_blocked;
#endif // CONFIG_TINYUSB_MSC_ASYNC_IO
    /* nc-media-ready: only an explicitly armed storage is a ready USB drive. */
    media_ready = found && (storage != NULL) && storage->media_ready;
    MSC_EXIT_CRITICAL();

    if (found && (storage != NULL) && (storage->mount_point == TINYUSB_MSC_STORAGE_MOUNT_USB) && !host_io_blocked && media_ready) {
""",
)

add(
    SOURCE,
    "READ CAPACITY：未 ready 報 0 sector，ready 才報真實容量",
    """    MSC_ENTER_CRITICAL();
    bool found = _msc_storage_get_by_lun(lun, &storage);
    MSC_EXIT_CRITICAL();

    if (found && storage != NULL) {
        // Do not verify the error, if the storage is not initialized
        tinyusb_msc_get_storage_capacity((tinyusb_msc_storage_handle_t) storage, &capacity);
        tinyusb_msc_get_storage_sector_size((tinyusb_msc_storage_handle_t) storage, &sec_size);
    }
""",
    """    bool media_ready = false;
    MSC_ENTER_CRITICAL();
    bool found = _msc_storage_get_by_lun(lun, &storage);
    /* nc-media-ready: do not advertise a capacity for media the host cannot use yet. */
    media_ready = found && storage != NULL && storage->media_ready;
    MSC_EXIT_CRITICAL();

    if (found && storage != NULL && media_ready) {
        // Do not verify the error, if the storage is not initialized
        tinyusb_msc_get_storage_capacity((tinyusb_msc_storage_handle_t) storage, &capacity);
        tinyusb_msc_get_storage_sector_size((tinyusb_msc_storage_handle_t) storage, &sec_size);
    }
""",
)

add(
    SOURCE,
    "READ10／WRITE10 入口：media_ready 閘門",
    """// Invoked when received SCSI READ10 command
// - Address = lba * BLOCK_SIZE + offset
// - Application fill the buffer (up to bufsize) with address contents and return number of read byte.
int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize)
{
#if (CONFIG_TINYUSB_MSC_ASYNC_IO)
    return msc_async_io_submit(lun, false, lba, offset, buffer, bufsize);
#else
    esp_err_t err = msc_storage_read_sector(lun, lba, offset, bufsize, buffer);
""",
    """/* nc-media-ready: same gate for sync and async host I/O. */
static bool msc_storage_host_io_allowed(uint8_t lun)
{
    msc_storage_obj_t *storage = NULL;
    MSC_ENTER_CRITICAL();
    bool found = _msc_storage_get_by_lun(lun, &storage);
    bool allowed = found && storage != NULL &&
                   storage->mount_point == TINYUSB_MSC_STORAGE_MOUNT_USB && storage->media_ready;
#if (CONFIG_TINYUSB_MSC_ASYNC_IO)
    allowed = allowed && !storage->host_io_blocked;
#endif
    MSC_EXIT_CRITICAL();
    return allowed;
}

// Invoked when received SCSI READ10 command
// - Address = lba * BLOCK_SIZE + offset
// - Application fill the buffer (up to bufsize) with address contents and return number of read byte.
int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize)
{
    if (!msc_storage_host_io_allowed(lun)) {
        tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, SCSI_CODE_ASC_MEDIUM_NOT_PRESENT, SCSI_CODE_ASCQ);
        return TUD_MSC_RET_ERROR;
    }
#if (CONFIG_TINYUSB_MSC_ASYNC_IO)
    return msc_async_io_submit(lun, false, lba, offset, buffer, bufsize);
#else
    esp_err_t err = msc_storage_read_sector(lun, lba, offset, bufsize, buffer);
""",
)

add(
    SOURCE,
    "WRITE10 入口：media_ready 閘門",
    """int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t bufsize)
{
#if (CONFIG_TINYUSB_MSC_ASYNC_IO)
    return msc_async_io_submit(lun, true, lba, offset, buffer, bufsize);
#else
""",
    """int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t bufsize)
{
    if (!msc_storage_host_io_allowed(lun)) {
        tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, SCSI_CODE_ASC_MEDIUM_NOT_PRESENT, SCSI_CODE_ASCQ);
        return TUD_MSC_RET_ERROR;
    }
#if (CONFIG_TINYUSB_MSC_ASYNC_IO)
    return msc_async_io_submit(lun, true, lba, offset, buffer, bufsize);
#else
""",
)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--component", default=str(DEFAULT_COMPONENT),
                    help="espressif__esp_tinyusb component 目錄")
    ap.add_argument("--check", action="store_true", help="只檢查，不寫入")
    args = ap.parse_args()

    comp = Path(args.component)
    if not comp.is_dir():
        print(f"patch_tinyusb_msc: {comp} 不存在 → 跳過（呢個 target 冇 USB OTG）")
        return 0

    files: dict[str, str] = {}
    originals: dict[str, str] = {}
    pending = 0
    for rel, what, old, new in PATCHES:
        path = comp / rel
        if rel not in files:
            if not path.is_file():
                print(f"patch_tinyusb_msc: !! 缺少 {rel}")
                return 1
            files[rel] = originals[rel] = path.read_text(encoding="utf-8")
        text = files[rel]
        if new in text:
            print(f"patch_tinyusb_msc: 已補 {rel} — {what}")
            continue
        if text.count(old) != 1:
            print(f"patch_tinyusb_msc: !! {rel} 找不到預期原文（上游改過？）：{what}")
            return 1
        pending += 1
        files[rel] = text.replace(old, new, 1)
        print(f"patch_tinyusb_msc: {'未補' if args.check else '補上'} {rel} — {what}")

    if pending and not args.check:
        for rel, text in files.items():
            if text != originals[rel]:
                # Always LF: same source file on Windows/Linux, no spurious full-file diff.
                (comp / rel).write_text(text, encoding="utf-8", newline="\n")

    if args.check:
        return 0 if pending == 0 else 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
