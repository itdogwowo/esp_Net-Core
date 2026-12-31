# USB 板標準工序：備份 `/data` → 更新韌體 → 還原上傳

> **範圍**：ESP32-S3-Control-Panel-F（USB-Serial-JTAG、ST7789、LVGL UI）。
> 已用**同一組底層指令**在本機真板手動跑完整個流程（兩次 OTA＋還原）；2026-12-29 起整合成
> `tools/board_update.py`；同日已在 CP-F 真板用新 wrapper 跑過一次 end-to-end（備份 22 檔 →
> fresh build → OTA → factory reset → 還原 → reboot → 驗證）。過程中發現 `ui_registry.ncst`
> 係 firmware 自己重建嘅 cache，SHA 同備份唔同係正常，工具已改為容忍（見下表）。

## 一句話

```bash
# 先睇工具認到邊塊板（唔會寫板、唔 build）
python3 tools/board_update.py --port /dev/cu.usbmodemXXXX update --dry-run

# 標準全流程：備份 /data → --fresh build → OTA → 等新 firmware → 還原 → reboot → 驗證
python3 tools/board_update.py --port /dev/cu.usbmodemXXXX update --yes

# 只備份（唔 build、唔 OTA；仍會叫一次 FILE_SCAN 重建 /data 索引）
python3 tools/board_update.py --port /dev/cu.usbmodemXXXX backup

# 只還原手上備份（會上傳、confirm、reboot、逐檔對 SHA）
python3 tools/board_update.py --port /dev/cu.usbmodemXXXX restore \
    --backup artifacts/backup/<board>_<mac>_<timestamp> --yes
```

- `--port` 唔填：只有一個 `/dev/cu.usbmodem*` 時自動揀；多過一個一定要指定。
- `--addr` 唔填：用 `tools/nc4_identify.py --json` 自動搵 CID。CP-F 的 `status` 要單播
  （廣播 `STATUS_GET` 會 drop），工具所有 NC4 FILE／status 都用該 CID。
- 預設 `--board ESP32-S3-Control-Panel-F`、`--project` 同 board。`update` 預設 `--fresh`；
  `--incremental` 可省時間；`--image <bin>` 可跳過 build 用指定映像。
- `--yes` 一定要有（或喺 TTY 打 `y`）先會 OTA／寫板；`--dry-run` 只讀一次 identify。

## 標準流程實際做乜

1. **識別**：`0x100D` 返回 MAC／CID／fw／app；記錄落 `meta.json`。
2. **備份（檔案層級，唔做 raw flash dump）**
   - `0x200B FILE_SCAN 00` 叫板重建 `/data/cache/manifest.ncst`。
   - 下載 `/cache/manifest.ncst`（NCMANIF v1）；逐筆驗 CRC，套用 SET／DEL／FLAG。
   - 逐個 path 用 `0x2007 FILE_READ` 下載，寫入
     `artifacts/backup/<board>_<mac>_<YYYYMMDD-HHMMSS>/data/...`（跟 FAT 根 `/data` 的目錄）。
   - 每檔對 **size＋SHA-256**；再寫 `meta.json`（MAC／CID／fw／app／port／時間／逐檔 hash）
     及 `SHA256SUMS`。備份會連 `/cache/*` 一齊；`manifest.ncst` 另存喺備份根。
   - 用 `.partial` 臨時目錄，成功先 rename 成正式目錄；半途失敗唔會扮成完整備份。
3. **Build**：`IDF_PATH` 用環境值，冇就 `~/esp/esp-idf`（v6.1.1）；`python3 make.py build
   <board> --project <project> --fresh`。由新映像的 ESP app descriptor 讀 `version` 同
   ELF SHA-256（`status sys.app` 的 8 hex 來自呢個）。
4. **OTA**：`python3 tools/ota.py --port <PORT> --addr <CID> <image>`；工具 capture 輸出，
   失敗留 error tail。`BEGIN`／抹分區慢係正常；OTA 完 board 自動 reboot。
5. **等新 firmware**：poll `status sys`，要求 `fw == image version` 而且
   `app == image app hash` 先算成功（唔只睇「reboot 後有回應」）。
6. **還原**
   - 新 firmware `fw_hash` 一變就 factory reset `/data`；之後把備份檔案上傳回同一 path。
   - **UI 遷移**：`/ui/ui.json` 舊 `start="control_panel"` → `"pixel_controller"`；
     `categories` 跟目前 `firmware/components/ui/lvgl/ui.json`（新 firmware 已冇 `control`）。
     保留舊檔其他欄位；舊 start 唔在新頁面清單就 fallback 新版 `start` 並大聲 log。
   - **略過舊 cache**：`/cache/ui_registry.ncr` 係舊檔名（新 firmware 用
     `/cache/ui_registry.ncst`，會自動清 `.ncr`）；備份仍保留，但唔上傳。
   - 每個檔案 `FILE_END` 後 `confirm`（刪 `.bak`），再 `reboot`。
   - 其他 cache（`/cache/modes.ncst`、`/cache/state.ncst`）照備份還原；新 firmware
     自己會建新的 `cfg.ncst`／`tft.ncst`／`ui_registry.ncst`，唔會刪。
7. **收尾驗證**
   - reboot 後再 `FILE_SCAN` 拎 manifest；逐檔 readback 對 SHA-256。
   - `config/tasks.json` 容忍新 firmware 自動補 task 條目：舊條目（`level`／`affinity`／`prio`）
     要全部保留，新增條目允許。
   - `status display.ui`：`page ==` 遷移後 `ui.json.start`、`errors == 0`（有 display 才驗）。
   - 全部不符會列明並 return 1；任何一步 fail 都會保留已做好的備份位置喺輸出。

## 遷移與已知邊界

| 項目 | 做法 |
|---|---|
| `/ui/ui.json` | 舊 `control_panel` → 新 `pixel_controller`；categories 跟新版預設；其他欄位保留 |
| `/cache/ui_registry.ncr` | 舊 cache 唔上傳；新 firmware 會用／重建 `ui_registry.ncst` |
| `/config/tasks.json` | 照上傳；新 firmware 會自動補新 task（例如 `trigger_task`）；驗證容忍新增、要求舊條目保留 |
| 字型 | 新 firmware 內嵌 `zh_hant_16`／`zh_hant_12`；2026-12-31 WGS 模式名補字後 cmap 1218／450（見 status §7.938；之前 §7.931 為 zh_s 446）。舊 FAT `*.bin` 有備份就照還原；正常 `/ui/fonts` 只有 README |
| 亮度 | 新 firmware 內定燈效亮度 31/31，唔使上傳 |
| UART 一線接法 | 若板上 UART 接咗 AO3400 單線，`/config/hardware.json` 必須有 `invert_tx:1`（RX normal）＋ `system.json` 的 `uart0` link 加 `echo:1`；舊備份通常冇 `invert_tx`，照還原會變「完全收唔到」。詳見 [`configuration.md`](configuration.md) §3.5.1 同 status §7.934 |
| firmware 重建 cache | `/cache/ui_registry.ncst`、`/cache/cfg.ncst`、`/cache/tft.ncst` 係 firmware 開機／reboot 自己重建（例如新字型→UI hash 變→ui_registry 重建）；SHA 唔同屬正常，唔計還原失敗（工具 `DERIVED_CACHE_PATHS` 容忍） |
| 分割表／bootloader／NVS | **唔會備份／還原**；本工序只做 app OTA 同 `/data` 檔案 |

### 唔好做

- 唔好因為 OTA 慢就叫用家按 BOOT；USJ OTA 本身就慢（約 61 KB/s，2.3 MB 約 38 s），先睇 log。
- 唔好推完 OTA 就即刻上傳；要等新 firmware 真正 boot 到（`fw`＋`app` hash 對上）先還原。
- 唔好將舊 firmware 的 `ui_registry.ncr` 當新 cache 上傳（工具已略過）。
- 唔好未有備份就 OTA；換版＝factory reset `/data`。
- USB 中途消失（例如只認到一瞬）就即刻停：工具會 fail；先檢查線／供電，唔好重試寫入。
- 唔好 force push；本工序只改板同 `artifacts/backup/`，repo code 要另行 commit。

## 驗證（工具層，唔使板）

```bash
python3 tools/board_update.py selftest
# 覆蓋：NCMANIF SET/FLAG/DEL+CRC、ui.json control_panel→pixel_controller 遷移、
#       app descriptor version/ELF hash 讀取
```

實機手動流程（2026-12-28）已驗：`/data` 檔案 17 個備份、完整 OTA 後 factory reset、備份還原、
framebuffer 確認中文模式名及亮度 31/31；詳情 status §7.930／§7.931。

## AI 提示詞（下次可直接複製）

```text
你用呢個 repo 的標準工序，幫我對接住嘅 ESP32-S3-Control-Panel-F 做
「先備份 /data 檔案 → 更新最新韌體 → 還原上傳 → 驗證」。

先讀 AGENTS.md 同 docs/02_guides/usb-backup-update-restore.md，跟住：
1. 確認只有目標板（ls /dev/cu.usbmodem*；多過一個就問我）。先跑
   python3 tools/board_update.py update --dry-run（如需要加 --port），回報認到嘅 MAC／CID／fw／app。
2. 跑 python3 tools/board_update.py --port <PORT> update --yes；
   唔好自己逐條試 NC4，唔好用 raw flash dump；保留 artifacts/backup/… 備份。
3. 只有工具報成功，而且新 fw／app hash 對上、還原後逐檔 SHA 對上、display.ui.page=pixel_controller、
   errors=0，才當完成。失敗就停，貼出錯誤同備份位置，唔好反覆重試寫入。
4. 最後用繁中總結：舊／新 fw＋app、備份路徑、檔案數、做過嘅遷移、任何未驗證項目；唔好 push。
```

## 檔案

- 工具：`tools/board_update.py`（`update`／`backup`／`restore`／`selftest`）
- 備份預設：`artifacts/backup/<board>_<mac>_<timestamp>/`（`artifacts/` 已 gitignore）
- 相關：`tools/ota.py`、`tools/nc4_file.py`、`tools/nc4_identify.py`、`make.py`
