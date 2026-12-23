# S3 Wi-Fi bring-up 與 C5 3.1.0 嘗試（2026-12-05）

> **2026-12-22 大掃除**：本文件引用嘅 `modules/lab/*` 一次性 lab 已移除（清單／方法見 [modules/lab/README.md](../../modules/lab/README.md)）；方法同結果保留喺本文件。

本文件記錄 2026-12-05 一日的工作：S3（ESP32-S3-N16R8 與 Generic-NoPSRAM）
Wi-Fi 啟動問題的根因與修正，以及 ESP32-P4-WIFI6-DB（板載 ESP32-C5）3.1.0
升級嘗試的完整結論。所有數字只列本 session 實際量到或 log 見到的。

## 1. S3 Wi-Fi double-init（根因與修正）

### 症狀

- Wi-Fi build（`CONFIG_NETCORE_WIFI=y`）+ `network.json` `wifi.enable=1`：
  app boot 後 Wi-Fi 初始化報
  `wifi_init: Failed to init, WiFi is initialized by esp_wifi_init`
  → `Wi-Fi 初始化失敗 ESP_ERR_INVALID_STATE → 已回收`。
- 在 `nc_wifi_boot()` 之前 `esp_wifi_get_mode()` 已經 `ESP_OK`、`mode=STA`；
  即 WiFi 早在 `nc_wifi_boot()` 之前被其他人初始化。

### 根因

- B07 `ph_commit()` 呼叫 `nc4_diag_run_boot_hook()`；
- lab 組件 `modules/lab/components/test_action/nc_test_action.c` 的
  `lab_boot()` 內有 `nc_test_action_espnow_boot(d)`；
- ESP-NOW boot 先做了 `esp_wifi_init()` + `set_mode(STA)` + `esp_wifi_start()`；
- 到 B10 `nc_wifi_boot()` 再 init 就 `ESP_ERR_INVALID_STATE`。

### 修正（已在本分支）

1. `nc_test_action.c`：暫時停用 `lab_boot()` 內的 `nc_test_action_espnow_boot(d)`
   （註解保留原因；ESP-NOW 測試要用時再開）。
2. `nc_wifi.c`：兩處 `esp_wifi_init()` 加 `s_inited` guard（AP/STA path 共用）。
3. `nc_wifi.c`：`esp_wifi_init()` 移到 `esp_netif_create_default_wifi_*()` 之前。
4. `main.c`：net lines declare 由 B07 搬到 B10（USB/log 之後），
   Wi-Fi boot 亦在 B10；加 early raw USJ probe 與 `wifi_mode_probe()`。
5. S3 build 關閉 ESP-Hosted remote（`CONFIG_ESP_WIFI_REMOTE_ENABLED=n`）；
   另外 IDF 本體的 `components/esp_wifi/remote/Kconfig.remote`
   `ESP_WIFI_REMOTE_IN_IDF` 由 default y 改 default n（非 repo 檔案，換 IDF 要重做）。

### 修正後實測

- `Wi-Fi STA init 前：esp_wifi_get_mode=ESP_ERR_WIFI_NOT_INIT mode=0`；
- `Wi-Fi STA init 後：err=ESP_OK`；
- `Wi-Fi 啟動：manager 掃描／配對（憑證 1 組）`；
- 掃到 `MT3600BE`（RSSI −22／−32）、`WIFI_EVENT_STA_START`（raw `EVT` print）。
- 但 **app 的 USB NC4 `usb0` 完全冇回覆**：
  - `tools/nc4.py --port ... status` → `沒有收到 STATUS_RSP`；
  - `tools/ota.py ... --reboot` → `REBOOT 後 20s 收唔到 STATE`；
  - 因此 S3 Wi-Fi connect/IP、NC4 8K/raw、`mem` PSRAM/SRAM A/B 未完成。

## 2. C5 3.1.0 升級嘗試（結論：不改電子下放棄）

- 官方 C5 slave firmware＝Waveshare `esp32-c5-slave-260623.bin`，內容版本 **2.12.9**
  （板上現有版本）；官方文件明言 P4 flash 不會更新 C5、C5 slave 要與 host
  ESP-Hosted 版本匹配，且不能當 P4 固件燒。
- 自製 C5 slave app image：`artifacts/c5_cp/eh_cp_ota_coprocessor_ota.bin`
  （ESP32-C5、Chip ID 23、4MB、1,164,336 B；bootloader/partition-table/app 齊）。
- Host-performs-slave-OTA 嘗試（2.9.1 V1，DB 正確 C5 腳位
  CLK18/CMD19/D0 14/D1 15/D2 16/D3 17/RESET 54）：
  - SDIO Card init 成功、`Function 0/1 Blocksize 512`；
  - 但 `sdio_card_fn_init failed` → `Not able to connect with ESP-Hosted slave device`；
  - C6 target、C5 target、LDO-only-once patch 全部試過，function init 仍 fail。
- 3.1.0 host 的 V2 OTA 對 C5 2.12.9（V1）不相容。
- 結論：不改電子、不接 C5 UART 的前提下，host OTA 路線全部撞完；只剩 C5 UART
  （C5_U0RXD/U0TXD、C5_BOOT、C5_CHIP_PU=GPIO54）。C5 保持官方 **2.12.9**；
  早前 5G 已量到 **3.83–3.93 MB/s、0 lost**（RSSI −49、IP 192.168.8.174）。

## 3. DB（P4-WIFI6-DB）現況

- 已重 flash Net-Core 3.1.0；boot 到 P4 rev 302；
- 但 WiFi（C5 hosted）init `ESP_FAIL`；esptool 連不上（app USB 模式）；
  5G 未重新確認（需要 reset／拔電重插後再 capture）。

## 4. 未完成 / 下一步

1. S3：USB NC4 `usb0` 冇回覆 → 需要 UART0（GPIO43/44，115200，GND）
   看 boot log／panic，或再 BOOT+RESET 後重試 flash；
2. S3：修好 `usb0` 後跑 Wi-Fi connect/IP、NC4 8K/raw、
   N16R8 `mem` PSRAM/SRAM A/B、普通版 SRAM baseline；
3. DB：reset／拔電重插後確認 C5/SDIO/5G 恢復；
4. C5：要 3.1.0 就接 C5 UART 燒 `artifacts/c5_cp` 的 slave（bootloader→table→app）；
   否則保持 2.12.9。

## 5. 相關檔案

- `firmware/main/main.c`：net lines B10、WiFi boot B10、early USJ probe、`wifi_mode_probe`。
- `firmware/main/nc_wifi.c`：`s_inited` guard、init 在 netif 之前、`wifi_event_cb` raw USJ print。
- `modules/lab/components/test_action/nc_test_action.c`：停用 `nc_test_action_espnow_boot`。
- `modules/lab/p4_wifi6_db_c5_ota/`：C5 OTA lab（2.9.1 V1、C5 target、DB 腳位、LDO patch）。
- `ports/project/S3/ESP32-S3-N16R8/sdkconfig.defaults`：S3 Wi-Fi build 設定。

## 4. 後續（同日 19:5x）：清理 debug scaffold，NC4 恢復

第 1 節最後「app 的 USB NC4 `usb0` 完全冇回覆」已查清並修好。

### 根因

- 量測期間加的 debug scaffold **直接寫 USB-Serial-JTAG TX FIFO**：
  `wifi_mode_probe()`／每階段 `jtag_write("B01"…"B11")`（main.c）、`S0` raw print、
  以及 `wifi_event_cb` 的 `EVT base=.. id=..`（nc_wifi.c）。
- S3 的 NC4 回覆同 log 共用同一條 USJ TX；raw 寫入同 NC4 幀互相穿插 → 主機收到爛幀
  → `沒有收到 STATUS_RSP`。`jtag_write` 的 200 ms deadline 亦會逐階段拖慢 boot。

### 處理

1. 移除全部 debug scaffold（包括 `wifi_mode_probe`、每階段 `jtag_write`、`S0`、`EVT` raw、
   `init 前後` log）。保留 `ph_usb` 的 USJ PHY mux 修正（RTC domain、軟重啟不清）。
2. B10 內次序還原：`nc_net_lines_declare()` → `nc_wifi_boot()` → `nc_net_lines_wifi_ready()`
   （原本「線先、Wi-Fi 後」的不變量；搬 B10 只為 crash 可見性）。
3. `ports/project/S3/ESP32-S3-N16R8/sdkconfig.defaults` 只留 `CONFIG_NETCORE_WIFI=y`＋
   `CONFIG_ESP_WIFI_REMOTE_ENABLED=n`，硬體事實交返 `ports/hardware/`（`board.py check` 0 error）。

### 驗證（N16R8、IDF v6.1.1）

- NC4 over USB：`status sys` 正常、`h_int 101,551`。
- NC4 over Wi-Fi TCP：30/30、RTT p50 7.31 ms；Wi-Fi 連上 `MT3600BE`（RSSI −14）。
- boot log 乾淨；host test 全綠；`--fresh` build 1.2 MB。
- 對應 status §7.586。

### 環境

- 另一條線改過 IDF 本體 `components/esp_wifi/remote/Kconfig.remote`（`ESP_WIFI_REMOTE_IN_IDF`
  default y→n）。repo 層已用 `CONFIG_ESP_WIFI_REMOTE_ENABLED=n` 擋住；建議還原 IDF 改動。

## 2026-12-23 後續：16 MB CP-F 都要編入 WiFi（runtime off）

- CP-F 係 16 MB flash＋8 MB PSRAM 的 S3，產品要求 WiFi **編譯入映像**，但
  `network.json:wifi.enable=0` 時唔可以 `esp_wifi_init/start`。
- `ports/project/S3/ESP32-S3-Control-Panel-F/sdkconfig.defaults` 用返原生 S3 路徑
  （`CONFIG_NETCORE_WIFI=y`、`CONFIG_ESP_WIFI_REMOTE_ENABLED=n`）；為 pixel+LVGL
  internal RAM 關 `ESP_WIFI_IRAM_OPT`／`ESP_WIFI_RX_IRAM_OPT`；PSRAM BSS 加
  `CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y`＋NC4 parse scratch 放 PSRAM。
- v9 曾 gate `nc4_espnow_boot()` 在 `nc_wifi_used()`，wifi.enable=0 時連 ESP-NOW 都唔開；
  v11 因 heap 夠，恢復 ESP-NOW 系統能力預設 active（ready=1）而 WiFi STA/AP 仍
  `off_config`（`wifi.enable=0`）。實測 final `lv-json-base-11`：heap 24,067 B、
  UI page=home errors=0、mixed_demo 播放中。詳細 build 數字／memory 改動見 status
  §7.937–§7.939；USB 改 OTG CDC 見 §7.938。
