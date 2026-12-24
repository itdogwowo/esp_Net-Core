# ESP32-S3-Control-Panel-F — S3 控制面板（舊專案搬過來）

> **2026-12-23 起 USB 行為更新**：`wiring.json` USB.phy 已由 `usj-fs` 改 `otg-fs`
> （TinyUSB CDC／MSC，Windows 見 303A:4003），`board.json console=none`；USJ 303A:1001
> 不再同時出現（S3 USJ／OTG 共用同一條 FS PHY，只能二選一）。下面「實機 2026-11-29」
> 表的 USB-Serial/JTAG 係當時 ROM／舊硬體事實，現在要用 CDC 可經 WebMaster。

> 來源：舊專案 repo `mp_Net-Core/ports/S3/ESP32-S3-Control_Panel_F/config.json`
> （另一個 repo，唔喺本樹；需要時去 `../mp_Net-Core/` 睇）
> ＋實機 `esptool flash_id`。這塊板是「上一個項目的硬件」，本目錄把它接進
> 新 firmware（esp_Net-Core）的 ports 層。

## 實機（2026-11-29 用 esptool 確認）

| 項目 | 值 |
|---|---|
| 晶片 | ESP32-S3 QFN56 rev v0.2 |
| Flash | 16 MB（detected；quad 4 data lines） |
| PSRAM | **8 MB embedded**（`Embedded PSRAM 8MB (AP_3v3)`） |
| USB | 出廠 ROM 以 **USB-Serial/JTAG** 出現；MAC `68:ee:8f:41:98:30` |
| CPU | 240 MHz（board.json／sdkconfig） |

所以 `board.json`／`sdkconfig.defaults` 跟 `ESP32-S3-N16R8` 同一組硬體事實，
差別只在腳位（wiring）與 project 預置。

## 這塊板是什麼（舊專案的描述）

S3 控制面板：**ST7789 TFT（SPI，240×320）＋旋轉編碼器＋按鍵＋microSD
（slot0 / 4-bit）＋ESP-NOW**。舊專案角色是「面板只發指令，不自己執行」，
後來（2026-10-22~25）擴充成「面板＋本地燈」測試機（PixelLab：WS2812／APA102／
PCA9685 輸出）。

> ⚠️ 2026-12-05 更新：TFT 已接通（見上表）；TFT 四支腳由 `PIN.list` 搬去 `wiring.json` 的
> `TFT.GPIO`（唔可以兩邊都有——claim 會撞）。`driver.json:TFT` 只放 profile／尺寸／rotation。
>
> ⚠️ 舊 README 說「沒有本地燈效」，但 2026-10-25 的 config 已把
> `WS2812`（GPIO3，Q=2000）／`APA102`（SPI）／`PCA9685`（I2C）開成 `enable: 1`，
> 舊 boot log 是 `WS2812: 1 channel(s)`、`APA102: 0 channel(s)`、
> `PCA9685: no physical device found` —— 即以 config 為準、實際只接了 WS2812。

## 接線（`wiring.json` 已按此填）

| 模組 | 訊號 | GPIO | wiring.json 位置 |
|---|---|---|---|
| ST7789 | SCL | 21 | `SPI.list[0].GPIO.sck` |
| ST7789 | SDA | 14 | `SPI.list[0].GPIO.mosi` |
| ST7789 | RES | 13 | `PIN` → `tft_rst` |
| ST7789 | DC | 12 | `PIN` → `tft_dc` |
| ST7789 | CS | 11 | `PIN` → `tft_cs` |
| ST7789 | BLK | 10 | `PIN` → `tft_bl` |
| 旋轉編碼器 | A / B | 41 / 42 | `ENC.list[0].GPIO.a/b`（2026-12-14 改 **PCNT 硬件正交解碼**；phases=4／steps=4／filter 1 µs） |
| 旋轉編碼器 | PUSH（confirm） | 9 | `ENC.list[0].GPIO.confirm`（舊名 encC；2026-12-07 由 IO2 搬去 IO9） |
| 返回鍵 | back | 8 | `ENC.list[0].GPIO.back`（舊名 btn；2026-12-07 由 IO1 搬去 IO8） |
| 按鍵 KO | — | 1 | `PIN` → `btn` |
| microSD | CLK / CMD / D0–D3 | 7 / 6 / 15,16,4,5 | `SDIO.list[0].GPIO`（4-bit、40 MHz） |
| APA102（舊測試） | SCK / DATA | 8 / 9 | `SPI.list[1]`（driver 未啟用） |
| PCA9685（舊測試） | SCL / SDA | 18 / 17 | `I2C.list[0]`（2026-12-22 typed＋drv_i2c；PCA driver 未做） |
| WS2812（舊測試） | DATA | 3 | **未有 typed 段**：新後端要 RMT，見下 |
| UART1 | — | （39/41，舊專案已關） | `UART.enable = 0`（41 已給 encoder A） |

> `data[]` 次序是 **D0,D1,D2,D3**。舊專案寫 `[15,16,4,5]` 其實就是這個次序
> （2026-11-07 那個「反過來才通」的教訓講得很清楚）。

## 新 firmware 現時支援到什麼

| 硬體 | 狀態 | 說明 |
|---|---|---|
| **旋轉編碼器（A/B＋兩鍵）** | ✅ **PCNT 硬件解碼（2026-12-14）** | `drv_enc`：A/B 交 PCNT 硬件正交計數（`status display.input.src=pcnt`）＋無 PCNT 時 software fallback；`input` 有 cnt／edges／presses／pos；UI 映射：轉→focus／edit 改值、confirm→確認、back→返回、長按 back(≥700ms)→Home |
| **microSD（SDIO 4-bit）** | ✅ **接得起** | `sd_boot()` 掛 `/sd`；`status storage` 看得到 `mb`／`err`；SD bench `0xF012–0xF019` 可直接量（見 status §7.460） |
| USB-Serial/JTAG（NC4） | ✅ | `usb.phy = usj-fs` → link kind `usb_jtag`；`tools/nc4.py` 照常使用 |
| PIN（按鍵／編碼器 push） | ✅ 只 claim／設方向 | `PIN` 段有 typed 解析；TFT 四支腳**已搬去 `TFT.GPIO`**（唔再放 PIN，否則 claim 撞） |
| SPI 匯流排 | ✅ 已接通 | `SPI.GPIO.data[]` 長度＝線寬（1/2/4/8 自動）；LED `spi` 後端同 TFT 共用同一個通用 driver |
| **ST7789 TFT** | ✅ **已接通（2026-12-05）** | `tft`（ST7789 來源＝FAT `/data/tft/ST7789.json`；boot 由 `tft_cache` 掃描／merge 成 `/data/cache/tft.ncst`（NCTFT），loader 只讀 cache、`status display.src=cache`；repo 型號庫 `ports/TFT/`＋project seed；2026-12-17 cache 流程）＋LVGL 9.6（`display:true` project）；320×240 橫屏、`status display` 有 draws／px／fail；畫面目視待用家確認 |
| I2C | ⚠️ bus driver 已接（2026-12-22） | `nc_cfg_load` typed；B05 `i2c_boot()` 建 400 kHz bus；`0x1402 type=3 id=0` scan 得 0x40／0x70 等（PCA driver 下一步） |
| WS2812（GPIO3，單線） | ❌ 後端未實作 | 需要 `rmt` 後端（[pixel-output-backends.md §4](../../../../docs/03_notes/pixel-output-backends.md)）；`driver.json` 寫 rmt 會大聲 warn 並停用 lane |
| APA102（SPI 8/9） | ⏸ 可接但未啟用 | `spi` 後端已實作；要啟用需在 driver.json 開 `LED` 段＋project 開 pixel 設定。**未確認實機有無接燈** |

## 舊專案測試留下的性能參考（「過去的測試」）

舊專案 `doc/03_notes/23_pixel_lab_bringup_checklist.md`（2026-10-24，這塊板實測）：

- WS2812 2000 顆 `show_all()` ≈ **85 ms/幀 → ~11.7 fps**（物理上限，`FRAME_MS=20` 的
  50 fps gate 做不到）；4016 顆約 170 ms → 5.8 fps。
- 要真的 50 fps：走 **APA102/SPI**（4016×32 bit / 20 MHz ≈ 6.4 ms），或減像素。
- LVGL UI：P1 停用後 **143.9 fps**（step avg 0.54 ms）；P1 開著拖到 42.7 fps。

SD 卡（舊專案 `doc/03_notes/06_raw_sd_plan.md`）：

- MicroPython FAT 只 ~1.8 MB/s；**raw readblocks 驗收要求 ≥ 5 MB/s**（目標 5–8 MB/s）。
- 新 firmware 的 C 路徑基準（status §7.16，同款 4-bit 40 MHz SDIO）：
  FAT 寫 2 MB ≈ 9.2–10.4 MB/s、FAT 讀 ≈ 15.5–15.8 MB/s、raw 讀 ≈ 16 MB/s、
  raw 寫 ≈ 9.5–10.3 MB/s。

## 實測（2026-11-29，idf=v6.1.1，tests 映像 `NC_TEST_IDS=0,1`）

### 開機（OTA 後 reboot，log 由 USB-Serial/JTAG console 收）

```
boot[B01] 7.89 | B02 148.00 | B03 0.58 | B04 1.73 | B05 0.88 | B06 15.19
       | B07 1.69 | B08 3.30 | B09 0.65 | B10 4.44 | B11 0.17 ms   （合計 ≈185 ms）
```

- B02 148 ms 幾乎全部係 SD：`SD 卡已初始化 30436 MB（4-bit、40000 kHz、sector 512 B）`
  → `SD 已掛載 /sd ← 1:（probe errno=0）`。
- `status sys`：`fw=49cfab6`、`idf=v6.1.1`、`heap=92,031`、`h_dma=84,243`、
  `h_ps=8,371,968`、`cid=0x9830`；`status storage.sd`：`en=1 mb=30436 pins=CLK7 CMD6
  D0=15 D1=16 D2=4 D3=5 drv=1: fr=0 probe=0 err=0`。
- `hwcheck`：12 條 claim（SDIO 6 ＋ PIN 6），**零 GPIO conflict**。

### SD 吞吐（2026-11-29 晚修正後；標準協議 `prepare --yes` → `run`）

基準＝[status §7.16](../../../../docs/00_pm/status.md) 2026-11-07：同一 firmware 家族、
4-bit 40 MHz SDIO、**FAT32 64 KB cluster**、同容量（30,436 MB）卡。

| 項目 | 2026-11-07 基準 | 修正後（Control-Panel-F） | 差 |
|---|---:|---:|---:|
| FAT 建立 2 MB（64 KB chunk） | 10,282 KB/s | 10,083（另 9,666／9,811） | **−1.9%** |
| FAT 覆寫 2 MB（64 KB chunk） | 10,404 | **10,512（另 9,932／10,077）** | **+1.0%** |
| FAT 讀 2 MB | 15,557–15,807 | 15,624–15,730 | −0.5%～0 |
| FAT 讀 4K／16K／64K | 4,930／10,716／15,557 | 5,758／11,681／15,933 | **+17%／+9%／+2.4%** |
| FAT 寫 4K／16K／64K | 2,317／4,681／10,404 | 1,902／5,082／9,523 | −17.9%／**+8.6%**／**−8.5%** |
| raw 讀 4K／16K／64K | 6,398／12,178／15,981 | 6,810／12,609／**15,976** | **+6.4%／+3.5%／0%** |
| raw 寫（partition 內已 erase 區，64 KB chunk） | 10,282 | **10,059–10,237** | **−0.4～−2.2%** |
| raw 寫（同區 4K／16K／64 KB chunk） | — | 2,131／5,359／10,209 | （卡能力基準） |
| bus／freq／cluster | 4-bit／40,000 kHz／65,536 B | 一樣 | — |
| FATFS 每 call 帶嘅 sector（2 MB 寫） | ≈99（83 calls） | ≈101（81 calls） | 批次一致 |

**判讀（對照「最多接受 10%」）**

- **主要項目達標，寫入甚至超過基準**：FAT 覆寫 **+1.0%**（10,512 vs 10,404）、
  FAT 建立 −1.9%、FAT 讀 −0.5%～0、raw 寫 −0.4～−2.2%；FAT 讀 sweep 同 raw 讀 4K／16K
  **比基準更快**（+2～+17%）。
- **量測注意**：同一份協議、唔重新 format 連跑幾次，數字會慢慢跌（卡寫入 cache／GC
  用完，FAT 覆寫 10.5 → 9.0 MB/s）。基準數字係「fresh format 後第一發」，所以
  `prepare` 之後唔好連跑多發先當基準；工具 `run --reps` 多發係用嚟看穩定性，唔係
  基準值。
- **唯一未達標：4 KB chunk 連續寫**（1,888 vs 2,317，−18.5%）。證據顯示係卡本身：
  同一張卡、同一個已 erase 區、直接用 `sdmmc_write_sectors` 以 4 KB chunk 寫，
  上限只有 **2,131 KB/s**——即係**卡嘅 4 KB 順序寫能力本身就低過**基準卡嘅
  FAT 4 KB 結果（2,317），firmware 冇得追。16K／64K chunk 已經追平或更好。
- **舊專案驗收要求（`doc/03_notes/06_raw_sd_plan.md` §1.5）：raw 讀 ≥ 5 MB/s**
  → 15.98 MB/s（3.2×）**PASS**；舊 MicroPython 快取路徑參考（StreamReader 12.8、
  `Storage.write_file` 3.5 MB/s）亦全部超過。
- **正確性閘門（逐 byte）**：`0xF012` 寫入 `/sd/bench.bin`（2 MB、全部 0x5A）後，
  `tools/nc4_file.py query /sd/bench.bin` 由**裝置自己算 SHA-256** =
  `e609118b…14dc` = `sha256(2 MB × 0x5A)`，大小 2,097,152 B，**完全一致**。
- `0xF019 SD_STAGE`：4 KB 1,797 KB/s、16 KB 4,521 KB/s；
  **32 KB／64 KB 配唔到第二塊內部 DMA**（`{"err":"mem"}`）——64 KB SD bench 緩衝已在
  B07 預約，tests 映像開機後最大連續 internal 只剩 31,744 B。

**config 來源與「未型別段」規則**（2026-11-30 身體檢查）

- `ports/project/.../data/config/{hardware,driver}.json` 係**工具生成鏡像**：
  `python3 tools/sync_hardware_presets.py S3`／`sync_driver_presets.py S3`；
  唔好手改（手改會 `--check` DRIFT、board check 警告）。runtime 嘅
  `/data/config/*.json` 係用戶 override，唔會改 mirror。
- `ports/hardware/.../driver.json` 已移除舊 `USB` 段（USB 真相 = `wiring.json`
  的 USB ＋ `system.json` links；舊 driver.json USB 係 mp 年代殘留，generator
  會帶落 mirror 但 validator 唔認 → 已清）。
- **未型別化 hardware 段**（I2S／XL9555／USB 呢類 firmware 未有 struct 的段）：
  `enable=1` 會被**大聲 W**（`hardware.json 的 X 段未型別化…會被忽略`），唔會靜靜失效。
  I2C（2026-12-22）同 ENC 已 typed；本板 I2C bus 有 driver，PCA9685 device driver 仍未做。

**卡身份與「資源 vs 卡體質」**（2026-11-30 追查）

- `0xF05E SD_ID`（CID/CSD/SSR）：mfg **3＝SanDisk**、OEM `0x5344`("SD")、name **"SD32G"**、
  製造 **2025-04**、CSD `tr_speed` 50 MHz（S3 SDMMC host 上限 40 MHz；50 MHz 配置實測
  `ESP_ERR_NOT_SUPPORTED`）、非 UHS-I、AU 4 MB、支援 discard＋FULE → 主流 class 10 卡。
- **冇發現資源搶奪**：正常只得 9 個 task（decode0 prio 8／hw_gpio 6／nc_log 2／main／
  esp_timer／ipc0-1／IDLE0-1），`status log` 喺 prepare＋bench 全程 produced 23 → 23
  （0 條新 log、dropped 0），冇其他 DMA 使用者。bench task 由 core0 搬去 core1 **冇變快**
  （wr 8.8–9.2 vs 9.4–9.8 MB/s，反而稍低＝卡狀態 noise）→ core0 任務冇偷吞吐。
- **對照：真係搶 CPU 會慢**——`0xF05F CPU_LOAD`（spinner prio 9、duty 80%、core0）之下
  wr 9,422→6,847、rd 15,778→10,191 KB/s；現實冇呢個情況。
- **限制喺卡寫入體質**：raw 讀 15.98 MB/s（40 MHz 4-bit 理論 20 MB/s 的 80%，正常）；
  raw 寫（已 erase 區）4 KB→2,131、16 KB→5,359、64 KB→10,209 KB/s——64 KB 追平基準，
  細 chunk 係卡自己慢（4 KB 上限低過基準卡 FAT 4 KB 2,317）。連跑時 rd 穩定、wr 隨卡
  狀態波動（write cache／GC）→ 卡側，非系統。

**調查與修正（2026-11-29，−25% → −3～6%）**

原先量到 FAT 覆寫 −25%，追到三個「卡＋檔案系統」原因（**SD driver／production
寫入路徑冇回歸**）：

1. **FS cluster 由基準嘅 64 KB 變成 32 KB**：卡不知何時被用 `f_mkfs` 預設格式化
   （30 GB 卡預設 = 32 KB ），FATFS 每次 `disk_write` 由 ~99 sectors 跌到 ~59
   （2 MB 檔 139 calls vs 83）→ FAT 寫慢 ~11%。改回 64 KB cluster 後 calls 回復 81。
2. **data area 冇 4 KB 對齊**：預設 f_mkfs 把資料區放喺非卡頁界，64 KB cluster 寫入
   會跨頁 → 卡要做 read-modify-write；`MKFS_PARM.align=8`（4 KB）之後 FAT 寫
   +7～9%。
3. **量測協議會誤導**：microSD 對「已 erase」vs「dirty」block 嘅寫速差好遠
   （同一張卡 raw 4 KB 寫：erase 後 2,131、dirty 區 4,475–8,9xx KB/s）。舊
   `0xF015` 寫 MBR 空隙（格式化 TRIM 唔到）→ 量到卡即場 erase 嘅慢速，先至有
   「raw 寫 −13%」嘅假象。正確協議係**fresh format（f_mkfs 會 CTRL_TRIM/erase）之後
   立即量**；raw 測試亦改寫 partition 內已 erase 區。

修正（lab 命令 + host tool，production 路徑不變）：

- `0xF016` 無 payload 的預設 = **SD bench 標準準備**：firmware 自寫 MBR（partition
  起 LBA 8192，Windows/SD Formatter 風格）、`f_mkfs` 只格式化 partition 1（暫把
  `VolToPart[].pt` 指向 1）、FAT32 **64 KB cluster**、`align=8`（4 KB data 對齊）；
  格式化喺**獨立 task**做（30 GB TRIM/erase 可以幾十秒，唔可以塞喺 decode handler），
  做完自動 reboot。**reboot 之後等 5 秒再量**：卡嘅 CTRL_TRIM/erase 係背景做，
  即刻落第一發 write 會被拖到 timeout（2026-11-29 實測一次，`prepare` 已自動等）。
- `tools/sd_bench.py`：新增 `prepare --yes`（一鍵標準準備）、`fs`（睇 cluster／
  data-area 對齊／free）、`raw`（指定 LBA／chunk 的 raw 量測）、`bench`／`sweep`
  （單步量測）；`run` 見到 cluster≠64 KB 或 data 未對齊會警告「同基準唔可比」。

### 上板遇到、已修／已記嘅事

1. **esptool 直接 flash 之後，板子會停喺 download mode（冇 log、唔 boot）**：
   USB-Serial/JTAG 嘅 RTS reset **唔會重新取 boot 腳位**（esptool 官方文件明講）。
   要用 `tools/flash.sh --full`（尾段自動 `--after watchdog-reset`）或者手動
   `python -m esptool --after watchdog-reset …`；拔插電亦可。
2. **SD bench 64 KB 緩衝配唔到**：tests 映像（WAMR／任務 stack）令 largest free
   internal DMA 只剩 ~68–86 KB；等到 `0xF012` 才配就失敗（所有 SD 指令回
   `{"err":"buf"}`）。lab 已改成喺 `lab_boot()`（B07、任務未開、heap 未碎片化）
   見到 SD 已 attach 就**預約 64 KB**；release 冇 lab，不受影響。
   代價：tests 映像開機剩餘內部 92,079 B（最大連續 31,744 B）。
3. **第一次有人 enable `PIN` 段 → 撞到 cfg loader list append bug**：
   `/data/config/hardware.json` 同 build preset 一樣時，`apply_pin`（同 `apply_pwm`／
   `apply_uart`）會 append 而唔係取代 → 12 條 claim、GPIO conflict。已修
   `nc_cfg_load.c`（有寫 list 就以 JSON 為準，同 SDIO／SPI 一致）＋ `cfgstruct_test`
   加「解析數量 == JSON list 數量」回歸（203/203 通過）。
4. **macOS 的 USJ OTA 只有 6.1 KB/s**（870 KB ≈ 139 s）——同 AGENTS 記錄的 CDC 慢
   同類（主機側排程），不影響功能；量測／燒錄要預時間。

### 未驗

- **TFT 畫面目視**（顏色次序／方向／可讀性）：驅動同 flush 已上板量到（draws↑、fail=0），
  但 AI 睇唔到實體畫面；用家要目視確認。方向／紅藍可改 `driver.json:TFT.rotation`／`color_order`。
- 旋轉編碼器：PCNT 硬件解碼已接（2026-12-14）**並已上板驗**——`src=pcnt`、實體右／左轉
  log `ENC delta=±1`（每格一步、`virt=0`）、按鈕 back 正常（status §7.769）。
- I2C／WS2812 仍未接（見上表）。
- SD 32K／64K staging（內部 DMA 已被 64 KB bench 緩衝佔用；要測就要減 tests 映像 BSS）。
- 4 KB chunk 寫入要換一張基準卡做 A/B 才能確認「卡嘅 4 KB 寫上限」歸因
  （現有證據：同卡 raw 4 KB 寫 2,131 KB/s < 基準 FAT 4 KB 2,317）。

## 為什麼這塊板要留 PIN 段的 TFT 腳

`PIN` 段有 typed 解析（B04 claim、hw_gpio 設定方向），填真腳位等於把「板上有什麼」
記在唯一真相來源；TFT driver 將來落地時直接沿用，不用再猜腳位。呢個 port 亦係
**第一個 enable `PIN` 的板**，所以順手揭發了上面第 3 點。
