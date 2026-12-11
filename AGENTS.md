# 雷霆大文件 — esp_Net-Core 專案總覽（所有 AI 必讀）

> **這份是咩**：呢個 repo 的 AI onboarding 總文件。任何人（AI 或新維護者）第一次接觸
> 這個專案，**先由頭讀到落尾**，再開始改任何東西。細節文件在 `docs/`，但方向、鐵律、
> 工作流程、最常踩的坑全部在這一份。
>
> **最後更新**：2026-12-09（**TFT S2a**：display backend（stage／submit／背光）搬入 `render_task`＋2 頁 ring；上板滾動頁率 +38%、`fail=0`；`drv_spi` PSRAM→internal DMA bounce；host 41 支；見 §7.743）；**儲存**：NCSTATE ver 2（`file_fp` 快路徑）＋NCSTORE 權威 DB（WiFi 憑證、`.bak` 復原、同值唔寫）；host test **41 支**（disp_pipeline 56 項；hw_action 16/16）；WebMaster **LVGL Studio（設計＋模擬器工具）**（rail view＝`#lvgl`；頂部「設計項目（風格）」下拉選單，切換時左右一齊切；左右都顯示同一份 HTML 設計：左邊 **設計模擬器**（可操作、四操作）、右邊 **HTML 設計目標**（預覽／編輯），大小對齊；JSON 模式保留 ui_design JSON／樹／版本；共用連線狀態／終端 log；未負責 firmware 整合；**2026-12-09：renderdock-glass 9 頁復現由 HTML 稿重畫（`fw/`）、左右一齊切＋四操作導覽、zh_s 字型入 JS canvas；主頁放大成 42 px 滾動選單＋品牌綠選定框（scroll 容器／focus_color）；晚上真 LVGL wasm 重寫（通用 interpreter：9 頁全部 focus／scroll／四操作、左 pane 永遠真 LVGL（冇 JS canvas 切換）、iframe 放大到可用尺寸、控制面板輪式 harness 保留；同日修正字型（LV_USE_FS_MEMFS））**）；UI：11 頁＋items/list／chart＋旋鈕／slider edit＋theme light/dark＋icons／fonts／OSD 熱載入＋亮度／OSD NVS＋六種非阻塞 soak＋NC4 0x1401 HW_CTL（舊 hw_actions 遷移）；總覽見 docs/00_pm/ui-feature-matrix.md、§7.595–§7.704）
> **維護規則**：每次架構／流程／工具改變，先改這份；過期內容直接覆蓋，唔好累積兩套講法。

---

## 0. 30 秒摘要

- **專案**：ESP32-P4（另有 ESP32-S3 port）上的 **NC4 通訊核心**：多條 transport →
  分核解碼 → 指令執行；外加 **pixel 效果 → 抖動＋配對 → 編碼 → 推送 → I80／SPI／RMT／PARLIO 送燈** 管線。
- **語言／工具**：C17、ESP-IDF（macOS／Windows `.idf`／WSL **全部 v6.1.1**；見 §0.5，
  **三個環境版本要統一**）、FreeRTOS、`python3 make.py`、host 測試（唔需要板）。
- **兩個世界**：
  1. **NC4／緩衝／任務／網絡**：協議、通道、分核、`nc_buf`。
  2. **Pixel**：12-bit 效果 → 抖動／配對 → 8-bit 環 → I80／SPI 後端。
- **板子差異**在 `ports/hardware/`，**跑咩**在 `ports/project/`，**runtime 設定**在
  裝置 FAT 的 `/data/config/*.json`。
- **平時更新 firmware 用 USB NC4 OTA**（`tools/ota.py`），**唔使** download mode／
  唔使叫用家按 BOOT。詳見 §2。

---

## 0.5 快速開始：環境、更新、測試

### 環境（三個地方；**版本一定要統一**）

| 環境 | 用途 | ESP-IDF | IDF 路徑 | 工具鏈 |
|---|---|---|---|---|
| macOS（Apple Silicon） | 主要開發／量測 | **v6.1.1** | `~/esp/esp-idf` | `~/.espressif` |
| Windows | 這台機的 repo `.idf/` | **v6.1.1** | `<repo>/.idf/esp-idf` | `<repo>/.idf/tools`（Windows exe） |
| WSL Ubuntu 24.04（20 核） | 跑 host test／build | **v6.1.1** | `/home/user/esp/esp-idf` | `~/.espressif`（Linux） |

- Python 3.12；建置入口 `python3 make.py`（**不要**直接跑 `idf.py`）。
- 板子：ESP32-S3（4 MB flash／2 MB PSRAM；USB CDC）；另有 P4／C3 port。
- ⚠ **三個地方版本唔同 = 兩個唔同的 image**（統一前實測同一份 code：Matrix 差 9,584 B、
  P4-ETH 差 24,688 B）。2026-11-25 起三個環境都係 **v6.1.1**；記錄仍然要寫
  `idf=` 同**邊個環境**（見 §0.5「版本一致性」與鐵律 12）。

### Windows 主機：先確認 PATH 上的 `bash` 係邊個

`make.py`／`doctor`／host test 全部用 `bash -c` 跑，而且會傳 **Windows 絕對路徑**
（`cd "<repo>\firmware"`、`-B "<repo>\artifacts\build\…"`）。所以：

| PATH 上的 bash | 會發生咩 | 點做 |
|---|---|---|
| **Git Bash**（MSYS） | bash 讀唔到 `C:\…`（會當成檔名）→ build 前置就失敗；`doctor` 的 board check 會**誤報 FAIL**（顯示「0 個錯誤」）、pyserial 也讀不到 | 改用 WSL：見下一行 |
| **WSL 的 bash**（`C:\Windows\system32\bash.exe`） | Windows 側下指令傳 `C:\` 進去一樣失敗 | 建置／host test **在 WSL 內跑**：<br>`bash -lc 'cd /mnt/c/<repo> && IDF_PATH=/home/user/esp/esp-idf python3 make.py build …'`<br>OTA／NC4／board 用 Windows 側 `python3 tools/…` ＋ `COM*` |

- 2026-11-26 實測：這台 Windows 機是後者（repo `.idf/esp-idf` 也是 v6.1.1，但 Windows 側
  `make.py` 的 bash 指令帶 `C:\` 一律失敗）。建置記錄一樣要寫 `idf=v6.1.1 (WSL)`。
- 判斷方法：`bash -c 'uname -a'`（見到 `microsoft-standard-WSL2` 就是 WSL）＋
  `(Get-Command bash).Source`。
- **版本要小心 `-dirty`**：Windows 的 git 通常 `core.autocrlf=true`（checkout 成 CRLF）；
  WSL 的 git 預設冇設，會把整棵樹當成「改過」→ WSL 內 build 的 `PROJECT_VER` 永遠帶
  `-dirty`（2026-11-26 實際撞到：乾淨樹出 `fw=61293b7-dirty`）。
  修法：在 repo 內 `git config core.autocrlf true`（Windows／WSL 共用同一份 `.git/config`），
  之後 `git describe --dirty` 在兩邊一致。
- 這台機的實際值記在 `.testenv/machine.json` 的 `notes`（`tenv set notes …`），
  不進 git。


**升級／重裝 IDF（2026-11-27 macOS 實做過 v6.0.3 → v6.1.1）**：

```bash
git -C ~/esp/esp-idf fetch --tags
git -C ~/esp/esp-idf checkout v6.1.1
git -C ~/esp/esp-idf submodule update --init --recursive   # ★ 一定要
cd ~/esp/esp-idf && ./install.sh esp32s3 esp32p4 esp32c3
```

- **`checkout` tag 唔會更新 submodule**（lib_esp32／nimble／openthread…11 個）→
  `idf.py --version` 會變成 **`v6.1.1-dirty`**、lib 版本同 tag 對唔上。跑完
  `submodule update` 就乾淨。
- 換 IDF 版本之後，舊 build dir 的 sdkconfig 一律當失效 → 建置加 `--fresh`。
- 實測版本差（2026-11-27，同一份 code、`--fresh`）：`SuperMini-LED-Textkit`
  **702.6 KB → 729.0 KB（+27,008 B）**。所以跨版本 build size 唔可以當「有冇改到 code」用。

```bash
python3 make.py doctor          # IDF／esptool／板子／磁碟
python3 make.py ports           # /dev/cu.usbmodem*
python3 make.py projects        # 板 × project
```

> `make.py doctor` 如果話找不到 `.idf/esp-idf`，係因為它預設看 repo 內的路徑；
> 用 `IDF_PATH=$HOME/esp/esp-idf` 或在 `make_config.json` 設 `idf.path`。

### 更新 firmware（USB NC4 OTA；唔使 BOOT）

```bash
# 1) 建置
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-Matrix \
    --project ESP32-S3-Matrix-LED-Textkit

# 2) OTA 推上板（image 在 artifacts/<board>__<project>.bin）
python3 tools/ota.py --port /dev/cu.usbmodemXXXX \
    artifacts/ESP32-S3-Matrix__ESP32-S3-Matrix-LED-Textkit.bin

# 3) 驗證
python3 tools/nc4.py --port /dev/cu.usbmodemXXXX status sys
python3 tools/nc4.py --port /dev/cu.usbmodemXXXX status tasks
```

- 預期：`BEGIN` 2–4 s（同步抹分區）→ `WRITE` 約 150 KB/s → `END` 驗 SHA →
  `APPLY` 重啟；`status sys` 的 `app` hash 會變、`rst=3`。
- **速度睇 transport（唔再係「macOS 慢」）**：CDC（TinyUSB）映像 ~158 KB/s；
  **USJ（USB-Serial-JTAG）PULL** 上限 ≈64 KB/s（64 B／1 ms），2026-11-30 修完
  decode-loop poll bug 後實測 **51–55 KB/s**（709,824 B／12.7–13.6 s，status §7.473）。
  以前 macOS 側量到 ~6.4 KB/s（64 B／10 ms）已追到係 **firmware** `last_data_us`
  變數 lifetime（每輪重設）令 1 ms 快速輪詢失效，唔係主機排程——舊講法已撤回。
  量測記錄要寫 `port=`、`transport=`（cdc／usj）。
- OTA 失敗先 `tools/ota.py --port <PORT> --abort`，再重推。
- ⚠ **OTA＝factory reset**（2026-12-10 用家定案）：`fw_hash` 一變，下次開機就抹 `/data`
  再 seed——config／pixel 資產／cache／WiFi 憑證全部清。要保留資料就唔好換映像。
- **唔好**因為 `esptool` 連不上就叫用家按 BOOT；見 §1 鐵律 1。

### 做測試

```bash
# 主機測試（唔需要板；41 支，全部 -Werror）
bash tools/hosttest/run_all.sh

# 上板 smoke
python3 tools/nc4.py --port <PORT> status sys
python3 tools/nc4.py --port <PORT> status tasks
python3 tools/nc4.py --port <PORT> status mem

# render 統計（要 tests 映像；NC_ENABLE_TESTS）
python3 tools/nc4.py --port <PORT> raw 0xF061 00

# 配對／I80 A/B（要 EffectPerf 映像；一次性 lab 工具）
python3 modules/lab/i80_pack_lab/run_ab.py --port <PORT> --px 9600 --variant 17 --reps 8

# 效果層量測（EffectPerf 映像）
python3 tools/effect_bench.py --port <PORT>
```

- Show 映像要 `pixel_effect_task`／`pixel_paint_task`／`pixel_encode_task`／`render`
  全部 `level=4`、`started=1`、`running=1`；否則 `fs_format` 重 seed。
- 量測要記錄：同一塊板、同一映像、reps、min/median、`bus_ok`／checksum。
- 冇板就明講「未上板」，唔好把 host 數字外推。

### 版本一致性（每次測試都要對）

- **只有一個韌體版本來源**：`PROJECT_VER`（build 時 `git describe --tags --always --dirty`）。
  以下三者必須一樣：
  1. `status sys` 的 `fw`
  2. OTA `0x2207` 回的 version
  3. image app descriptor 的 version（`tools/ota.py` 的 `version:` 行）
- `make.py` 每次 build 都明確傳 `-DPROJECT_VER=...`，所以 build dir cache 不會
  沿用舊版本（今次真係撞過：同一份 code，EffectPerf 係 `197e1e0`、release 係
  `197e1e0-dirty`）。
- `tools/ota.py` 預設讀 image 的 app descriptor；要例外覆寫用 `--fw-ver`。
- 每次測試記錄：image path＋sha256、`fw`、`app`、`idf`、板 MAC；
  A/B 一定要同一 image、同一板。
- **IDF 版本以 `idf.py --version` 為準，而且三個環境要統一**（用家 2026-11-25 明確要求）：
  - 現時：macOS `~/esp/esp-idf`、Windows `.idf/`、WSL **全部 v6.1.1**（2026-11-25 實測
    `git -C ~/esp/esp-idf describe --tags`；見 §0.5 環境表）——**已統一**。
  - 唔同版 = 同一份 code 出兩個 image（實測 Matrix 差 9,584 B、P4-ETH 差 24,688 B），
    **數字唔可以互相對比**。
  - 升級／降級要**一次過升齊**；未升齊之前，每次記錄都要寫 `idf=` 同喺邊個環境跑。
    記錄格式：`idf=v6.1.1 (WSL)`。
  - `v6.1.0` 這個 tag **不存在**（只有 `v6.1`／`v6.1.1`）；以 `git describe --tags` 為準。

### 0.6 測試環境：每台機唔同（開工第一件事）

同一個 repo 會喺 macOS／Windows／WSL 之間走，三邊的 IDF、有冇板、板上 image／task 都
唔同。**唔可以靠記憶或上一節的版本表當成「現在」**；先跑：

```bash
python3 tools/tenv.py brief        # 一頁：IDF／板／image＋邊條 lane 跑得
python3 tools/tenv.py plan -v      # 每條 lane 的前置、指令、閘門
```

- 三層：`tools/testenv/policy.json`（團隊政策，進 git）／`.testenv/`（這台機的
  `machine.json`＋`last-probe.json`，**唔進 git**）／每次 probe（IDF、serial、
  `status cmds`、`status tasks`、`status ncm`）。
- `runnable` 才照 `command` 跑；`blocked`／`unknown` **唔等於測過**，唔可以寫「應該得」。
- 回報任何數字前貼 `python3 tools/tenv.py stamp`（`env=`／`idf=`／`board=`／`cid=`／
  `fw=`／`app=`／`img=`）。跨 IDF 版本數字唔可以互相對比（鐵律 12）。
- 第一次在這台機：`python3 tools/tenv.py init --label "…"`；接板後
  `python3 tools/tenv.py bind <board> [--project …]`。主機型機器（WSL／CI）：
  `python3 tools/tenv.py set absent-ok true`。
- 完整協議（狀態語義、lane 表、`machine.json` schema、故障排查）：
  [`docs/02_guides/test-environment.md`](docs/02_guides/test-environment.md)。

---

## 1. 使用者反覆提醒的鐵律（先讀這一節）

> 以下係用家最常要提醒 AI 的幾件事。**違反任何一條，就算功能「做到」都算做錯。**

### 鐵律 1：更新 firmware 用 USB NC4 OTA，唔好叫用家按 BOOT

**正常情況**（99%）：

```bash
# 1) 建置（會自動出 artifacts/<board>__<project>.bin）
IDF_PATH=$HOME/esp/esp-idf python3 make.py build <board> --project <project>

# 2) 用 NC4 OTA 推上板（唔使 download mode、唔使拆線）
python3 tools/ota.py --port /dev/cu.usbmodemXXXX \
    artifacts/<board>__<project>.bin
```

- OTA 走 **NC4 0x22xx**：`BEGIN`（同步抹目標分區）→ `WRITE`（4 KB chunk）→
  `END`（驗 SHA-256）→ `APPLY`（寫 boot 旗標＋重啟）。
- 實測速度：**Windows 側 150–174 KB/s**（663 KB 的 `BEGIN` 約 2.9 s、`WRITE` 約 4.3 s）；
  **macOS 側 ~6.4 KB/s**（729 KB 要 ~110 s，`--window` 冇用；見 status §7.290）。
  `BEGIN` 等幾秒係正常，唔係死機。
- 推完之後 port 可能短暫消失再出現；用 `status sys` 確認 `app` hash 變了、
  `rst=3`（software reset）係正常。
- 中斷／超時：先 `python3 tools/ota.py --port <PORT> --abort` 清 session，
  再推。否則下一次 `BEGIN` 會回 `err_begin_partition_conflict`。
- 只想驗證唔切換：加 `--no-apply`。

**為什麼唔用 esptool／`make.py flash` 做日常更新**：

- S3 的 app 跑 **TinyUSB composite（MSC+CDC）**，唔會實作 Espressif download mode
  的 reset 序列。`esptool` 會回 `No serial data received`——**呢個係預期，唔係壞板**。
- 只有以下情況才需要 download mode：
  - 換 bootloader／分割表／flash 大小；
  - OTA 推咗壞 image，板卡在 boot loop；
  - 第一次由完全空白／Arduino 韌體轉過來。
- 入 download mode 的方法（今次實測有效）：
  1. **拔 USB**；
  2. **按住 BOOT（IO0）**；
  3. **插回 USB**，保持按住 2–3 秒；
  4. 放開 BOOT。ROM 會用另一個 USB 介面（今次係 `/dev/cu.usbmodem111401`），
     `esptool`／`make.py flash` 就連得到。
- 之後：
  ```bash
  IDF_PATH=$HOME/esp/esp-idf python3 make.py flash <board> --project <project> \
      --port /dev/cu.usbmodemXXXX --full
  ```
  `--full` 會寫 bootloader＋分割表＋app；只換 app 可用 `app-flash`（`make.py flash`
  預設），但**分割表唔同就一定要 `--full`**。
- 文獻有寫 CDC 收字串 `DFU` 可以入 download mode；**今次未驗證**，唔好當主要方法。
  最可靠仍然係 BOOT＋插電。

> **AI 行為要求**：唔好一遇到 `No serial data received` 就叫用家按 BOOT。
> 先問「有冇 NC4 port？可唔可以 OTA？」；只有 OTA 都做唔到才要求 recovery。

### 鐵律 2：改完一定要跑全套 host 測試

```bash
bash tools/hosttest/run_all.sh
```

- 41 支測試（`cfg_test` … `hw_action_test`；權威清單＝`run_all.sh` 的 `TESTS`），全部 `-Wall -Wextra -Werror`。
- 每次跑之前會 `rm -rf <test>/build`，所以 header 改動唔會被舊 binary 遮住。
- **唔好只跑你改的那一支**；共用 header／codec／config 的影響經常在別處爆。
- 測試失敗先修，唔好「先 commit 再算」。

### 鐵律 3：要真機數字，唔要估算

- 用家講過好多次：「唔好講估算，直接用 USB（OTA＋nc4）驗證」。
- 量測工具：
  - `tools/layout_bench.py`（0xF077，EffectPerf 映像）
  - `tools/effect_bench.py`（0xF065，EffectPerf）
  - `tools/nc4.py raw <cmd> <payload>`（任何 0xF0xx）
  - `tools/nc4.py status ...`（sys／tasks／mem／storage）
- 冇板／冇某個配置就**明講未量**，唔好把 host x86 數字外推成 S3 數字。
- 每次量測記錄：同一塊板、同一映像、reps、min/median、`bus_ok`／checksum 之類的
  正確性閘門。

### 鐵律 4：Pixel 管線零拷貝、唔清畫布、唔補黑

- 配對層直接寫「硬件即將讀取的環槽」：
  `nc_px_ring_begin()` → `nc_px_layout_apply*()` → `nc_px_ring_commit()`。
- **冇 canvas、冇 memset、冇「畫完再複製」**。開機只寫黑一次（初始化）。
- 用户寫什麼就顯示什麼；唔好加「自動黑畫面」「自動補黑」「每幀清畫布」。
- 搜尋 `memset(s_content.canvas` 應該係 0 筆。
- 呢個係定案，唔係 optimisation 建議；改動前先讀
  [`docs/00_pm/pixel-tiers-plan.md`](docs/00_pm/pixel-tiers-plan.md) 的「已定案」。

### 鐵律 5：文件要同步，`status.md` 係快照唔係日誌

- 完成一個 Task：勾計劃的 `- [x]`，並在 `docs/00_pm/status.md` 加一節（§7.x）。
- **`status.md` 係快照**：舊數字直接覆蓋，唔好把過期數字堆在同一頁；要留歷史用 git。
- 新設計／量測 → `docs/03_notes/`；協議 → `docs/01_protocol/`；操作 → `docs/02_guides/`。
- 用戶看的文件用**繁體中文／粵語書面**；code comment 也一樣，解釋「為什麼」。

### 鐵律 6：換 project／config 舊了，用 `fs_format` 重新 seed

換 project 後 `/data/config/tasks.json` 可能仍是舊 level（`render`／`pixel_encode_task = -1`），
板子起來但唔點燈。處理：

```bash
python3 tools/nc4_file.py --port <PORT> set '{"System":{"fs_format":1}}' 1
python3 tools/nc4.py --port <PORT> reboot
```

- 會**清空 `/data`** 並重建 FAT，再由 project 的出廠預置重新 seed。
- 只在「換 project／config 壞／要出廠狀態」時用；一般更新 firmware 唔會清 `/data`。
- 之後用 `status tasks` 確認四條 pixel 任務 `level=4`、`started=1`、`running=1`。

### 鐵律 7：用 `make.py`，唔好自己亂跑 `idf.py`

- 建置入口：`python3 make.py build <board> [--project <name>] [--tests] [--fresh]`。
- 每塊板有自己的 build dir／sdkconfig：`artifacts/build/<chip>_<board>/sdkconfig`。
- 改 `sdkconfig.defaults` 後唔生效 → `--fresh`（只清這塊板的 build dir）。
- 唔好把 `firmware/sdkconfig` 留低；`make.py clean` 會清舊物。
- 建置前可跑 `python3 make.py doctor`、`python3 make.py projects`、`python3 make.py ports`。

### 鐵律 8：Decode handler／中斷路徑唔好放大的 stack buffer

- `decode0` 任務 stack 只有 **3,072 B**；`main` 預設 3,072 B（Show 類 project 覆寫成 8,192）；`pixel_encode_task` 4,096 B、`render`（push）3,072 B。
- 任何 handler 的 JSON／大暫存用 `static` 或 heap，**唔好** `char j[1200]` 放 stack。
- 2026-11-24 真的爆過：`on_layoutbench` 的 `j[1200]` 令 frame 2,272 B，
  任何 `0xF077` 都 panic。改成 `static` 後 1,168 B 正常。
- 同類教訓見 `nc_effect_bench.c`、`nc_file_action.c` 的註解。

### 鐵律 9：唔好靜默降級／靜默截斷

- 記憶體唔夠、表太大、欄位超限：**明示失敗**（`skipped++`、`err_*`、log），
  唔好靜靜行另一條更慢的路或截斷資料。
- 例：`nc_px_layout_flatify()` 只准 internal；唔夠就唔建表、行 runs，
  唔會靜默放 PSRAM（放 PSRAM 實測慢過 runs）。
- 例：舊 `nc_px_plan_t` 容量唔夠會計 `skipped`，唔會靜靜 drop。

### 鐵律 10：未經同意唔好 push

- 可以本地 commit（repo 文化係每個 Task 一個 commit），但 `git push` 前要問。
- Commit message 用繁中，講「為什麼」＋量測數字；唔好只寫 "fix"。
- 改完先 `git diff --check`、`git status`，確認冇 build artifact／暫存檔。

### 鐵律 11：一次性工具放 `modules/lab/`，唔好污染主體

- **一次性實驗／量測** → `modules/lab/<name>_lab/`：
  - 一個資料夾＝README（目的／結果／怎麼跑）＋腳本或 patch；
  - 量完可以整包移除；數字記錄在 `docs/00_pm/status.md`／`test-register.md`。
- **`tools/` 只放永久主機工具**（`nc4.py`、`ota.py`、`layout_bench.py`…）；
  lab 專用 variant／一次性流程唔好加進去。
- **`firmware/` 只放 production／driver／正式 bench**；`components/bench/` 係
  test-only，但仍然是 firmware 樹，只放「需要跟 firmware 一起編」的量測。
- 本次 Task 6 的 `0xF077` variant 17／18 就係 lab instrumentation：
  firmware 側留在 test-only bench，host 側 orchestration 搬去
  `modules/lab/i80_pack_lab/`；`tools/layout_bench.py` 保持通用。
- 16-lane 驗證完，firmware 側的 lab variant 可以移除（或留 patch 在 lab）。

### 鐵律 12：版本要統一（IDF ＋ 韌體）

- 同一個 repo 有**三個環境**（macOS／Windows `.idf`／WSL），**IDF 版本必須一致**。
  現時 macOS／Windows `.idf`／WSL **全部 v6.1.1**（已統一；見 §0.5 環境表）。
- 升級／降級要**一次過升齊**；唔好長期兩版並存，更唔好一邊 6.0 一邊 6.1 去比數字。
- 記錄任何 build／量測／OTA 之前，先寫 **`idf=`**（`idf.py --version`）同**邊個環境**：
  `idf=v6.1.1 (WSL)`。冇寫 = 呢個數字唔可以同其他數字比較。
- 統一前實測：同一份 code，6.0.3 vs 6.1.1 的 image 差 **Matrix +9,584 B、P4-ETH +24,688 B**
  （歷史數字；而家三個環境同版，唔再有這個差）。
- 韌體版本仍然只有一個來源：`PROJECT_VER`（見 §0.5），`status`／OTA／image 三者要一樣。
- 部機**冇板**時唔緊要（build 唔需要板），但 `idf=` 唔可以漏。

---

## 2. 這個專案是什麼（給第一次接觸的人）

### 2.1 一句話

**NC4** 是一條「多通道 → 分核解碼 → 指令 → 回應」的通訊核心；**Pixel** 是建在它上面的
一條即時管線：效果層算 12-bit 值 → 配對層寫環 → 編碼層出該硬件的線材格式
（I80／SPI／RMT／PARLIO）→ 輸出層送燈。

### 2.2 兩個子系統

| 子系統 | 做什麼 | 主要位置 |
|---|---|---|
| **NC4** | USB／UART／TCP／UDP／WS／ESP-NOW／I2C／SPI／CAN 收幀；CRC；分核 decode；router；回覆 | `firmware/components/sys/nc4/`、`main.c` |
| **Pixel** | 效果（program interpreter）→ 抖動＋配對（layout）→ 編碼（encode，多種硬件格式）→ 推送 → I80／SPI／RMT／PARLIO → 燈 | `firmware/components/sw/pixel/`、`tasks/pixel_effect_task/`、`tasks/pixel_paint_task/`、`tasks/pixel_encode_task/`、`tasks/render_task/`（公用）、`driver/drv_i80/` |

### 2.3 不是什麼

- 不是 Linux／POSIX 應用；冇 file system API 之外的抽象。
- 不是「全部 config 都可以 runtime 改」：build-time（L1/L2）與 runtime（L3）分開，
  見 §9。
- 不是「所有板子都有同一組 capability」：ETH／WiFi／PSRAM／USB 人格由板子決定。

---

## 3. 目錄地圖（去哪裡找什麼）

```text
esp_Net-Core/
├─ AGENTS.md                 ← 你在這裡（AI 總文件）
├─ README.md                 人類入口／目錄地圖
├─ make.py                   建置入口
├─ docs/
│  ├─ 00_pm/                 現況、計劃、量測、路線圖
│  │  ├─ status.md           ★ 單頁現況（數字＋已定案＋未做）
│  │  ├─ pixel-tiers-plan.md ★ pixel 三層落地計劃（Task 1–8）
│  │  ├─ effect-perf.md      EffectPerf 專案與量測
│  │  └─ night-report-*.md   夜間執行報告
│  ├─ 01_protocol/           frame、commands、transports
│  ├─ 02_guides/             build/flash、testing、configuration、connectivity
│  ├─ 03_notes/              架構／設計／量測筆記（task-model、buffers、config-layers…）
│  └─ 04_evolution/          進化日誌（tech-evolution ★ 全樹 9 條主線、pixel-evolution ★ 專文）
├─ firmware/
│  ├─ main/main.c            開機 B01–B11、USB、router 裝配
│  ├─ components/sys/nc4/    framing、decoder、bus、router、link
│  ├─ components/sys/task*/  任務模型＋管理器
│  ├─ components/sys/mem/    nc_buf、plan arena
│  ├─ components/sys/ncm/   載入器政策：掃描／arena／live／預算／attach（test-only）
│  ├─ components/action/test_ncm_action/  ncm 的開機接線：declare/post-start/status（test-only）
│  ├─ components/action/     file／ota／test 指令表
│  ├─ components/sw/pixel/   環、codec、layout、engine（純 C）
│  ├─ components/sw/plugin/  插件工具：解碼 .nct／.nce ＋ 實例化 ＋ tick（唯一識 WAMR）
│  ├─ components/tasks/      pixel_*_task、lvgl_task（LVGL／UI／頁面生產者）、
│  │                         render_task（公用輸出層：pixel backend＋display backend）
│  ├─ components/effects/    內建效果
│  ├─ components/driver/     drv_i80、drv_spi、drv_rmt、drv_uart、drv_usb、drv_sd
│  ├─ components/sw/tft/     tft（panel descriptor＋init/window/draw＋bus backend）
│  │                         ＋ nc_disp_stage（stage 鏈：fmt／brightness／γ／overlay）
│  └─ components/bench/      0xF065／0xF077 量測
├─ ports/
│  ├─ hardware/<chip>/<board>/   board.json／wiring.json／driver.json／sdkconfig
│  ├─ project/<chip>/<board>/    project.json＋data/config＋data/pixel
│  ├─ presets/                   中央示範設定（唔綁板；S3 有／冇 PSRAM 兩版＋STATUS.md 生成快照）
│  └─ _profiles/                 能力碎片（eth-rmii、nc4-ws…）
├─ ui_design/                UI 設計層（JSON spec＋真機字型＋theme／osd；11 頁／多頁導覽／list provider／chart；同 C 實作分離）
├─ tools/                    主機工具（nc4.py、ota.py、layout_bench.py、ui_spec.py、hosttest/…）
├─ web_tools/                ESP WebMaster（REST／WS／檔案／OTA）
├─ modules/                  外掛 .nct／.nce ＋ lab/ 一次性實驗
└─ artifacts/                建置產物（gitignore）
```

**找東西的優先次序**：

1. 想知「現在點」→ `docs/00_pm/status.md`
2. 想知「下一個 Task」→ `docs/00_pm/pixel-tiers-plan.md`（或 `roadmap.md`／`next-steps.md`）
3. 想知「協議」→ `docs/01_protocol/commands.md`、`frame.md`；
   狀態系統（NCSTATE）→ `docs/03_notes/state-system.md`（總結）
   規格 → `docs/03_notes/state-storage-format.md`
4. 想知「點 build／flash／test」→ `docs/02_guides/`
5. 想知「為什麼這樣設計」→ `docs/03_notes/`
6. 想知「為什麼變快／每一步試過什麼／失敗過什麼」→ `docs/04_evolution/`
   （`tech-evolution.md` 全樹 9 條主線；`pixel-evolution.md` pixel 逐階段細節，含 8×8 SWAR 圖解）

---

## 4. 開機流程 B01–B11（main.c）

| 階段 | 名字 | 做什麼 | 失敗的意義 |
|---|---|---|---|
| B01 | banner+nvs | 印 banner、開 NVS | NVS 壞 → 後面全部受影響 |
| B02 | storage+cfg | 掛 FAT／WL、boot record、seed 出廠 preset、讀 config | 失敗 → config 唔 give，B03 之後 SKIP；B11 仍跑 |
| B03 | capability | 核數收斂、USB 人格（OTG vs USJ）由晶片＋config 定 | 人格錯 → 冇 USB／燒錄／console |
| B04 | hwcheck | claim 範圍檢查（SDIO／ETH／PIN／PWM／UART） | 腳位衝突 |
| B05 | hardware | 安裝 driver（PWM、ETH enable…） | 硬件起不來 |
| B06 | declare | 登記任務、讀 `tasks.json` 的 level／affinity | 任務唔 declare |
| B07 | commit | 資源 commit（`nc_buf` arena／plan） | 記憶體不足 |
| B08 | start | `on_start()`、按 layer 開 loop | 任務起不來 |
| B09 | usb | USB service（MSC／CDC） | 冇 USB 通道 |
| B10 | channels | net lines start（TCP／UDP／WS／HTTP）＋ bus | 冇網絡通道 |
| B11 | account | 印記憶體帳、boot 摘要 | 只影響報告 |

- Log 例：`boot[B02] storage+cfg 126.92 ms ok`；摘要 `B01 9.66 | B02 126.92 | …`。
- **B02 總閘**：storage+cfg 失敗 → CONFIG 唔 give；但壞 config ≠ storage 失敗，
  degraded 仍會開機（核心任務照跑）。
- 核心任務（`nc4`／`net`／`core`）**不受 `tasks.json` 管**；
  NCM 引擎唔再係核心：佢係 **test-only** component（`action/test_ncm_action`），release 完全冇。
  config 只管租戶。

---

## 5. 任務模型（房東／租戶）

- **核心（房東）**：`nc4`、`net`、`core`；`kind=NC_TASK_SYSTEM`；
  （NCM 引擎自 2026-11-28 起係測試 component，唔喺核心清單。）
  C 宣告，唔寫入 `tasks.json`。
- **租戶**：一般任務、`.nct` 載入的模組；`kind=NC_TASK_NORMAL`／`EFFECT`；
  `tasks.json` 管 `level`／`affinity`。
- `level=-1` = 唔啟動；同一 level 按註冊次序。
- `affinity=[core0,core1]`，只可以一個 1；`[0,0]` = 唔跑。
- **未設定 = `[0,0]`**：條目缺失／冇寫 affinity → `on_start` 照跑、loop 唔開。
- 缺席的租戶會自動補寫 `[0,0]`，**只加不改**。
- Pixel 四層四任務（2026-11-25 正名）：`pixel_effect_task`（效果值）→
  `pixel_paint_task`（抖動＋配對）→ `pixel_encode_task`（編碼）→ `render_task`（公用推送／渲染）。
  `render_task` order 10 先 on_start（建立環／lane／節拍），其餘按 order 跟；
  四條都要 `level=4`、`running=1`；少一條就唔點燈。舊名 `effect`／`pair` 由
  `nc_task.c` 的 alias 讀取（`render` 係現名），OTA 後不會被關掉。

### `.nct` / `.nce`

- `/data/pixel/effects/*.nce`（效果）、`/data/tasks/*.nct`（任務）。
- 掃到 → 載入器 `nc_mod_load()` → 驗證 → 切 arena → `nc_task_attach()`。
  接去開機框架那一段住 `components/action/test_ncm_action/`（tasks-only）。
- 改容器格式／manifest 先讀 `docs/03_notes/ncm-contract.md`、`ncm-loader.md`。

---

## 6. NC4 協議與主機工具

### 6.1 Frame

```text
"NC" | VER=4 | ADDR(2 LE) | CMD(2 LE) | LEN(2 LE) | DATA | CRC32(4 LE)
CRC 範圍 = VER..DATA（不含 SOF、不含 CRC）
```

- 回覆 JSON 上限 **2,600 B**；超過回 `{"err":"reply_too_big","need":N,"cap":2600}`。
- `STATUS_GET` 很多 key 會令回覆超過上限；要分批問。
- **`ADDR` 只係目的地；幀冇 source**：回覆位址由 `nc4_reply_addr()`＝`master_cid`
  （未設＝`0xFFFF` 廣播）決定 → **slave 唔可以主動發查詢**（回覆冇處可去）。
  所以模式清單只可以 master 拉（`0x3101`／`0x3107`）或 master 主動投喂：
  **沿用 `0x3102`／`0x3108` 反向單播推**（方向 extension、用家定案唔加新 ID；
  **已定案未實作**）。接收端按「清單收斂＋單筆更新」處理，冪等、無 ACK。
  詳見 `docs/01_protocol/commands.md` §1.1.3／§1.1.3b、`docs/01_protocol/frame.md` §1.1。
- 詳細：`docs/01_protocol/frame.md`。

### 6.2 常用主機命令

```bash
ls /dev/cu.usbmodem*                      # 找 port；每次插拔可能改名
python3 make.py ports                     # 哪個 port 空閒
python3 tools/nc4.py --port <PORT> status sys
python3 tools/nc4.py --port <PORT> status tasks
python3 tools/nc4.py --port <PORT> status mem
python3 tools/nc4.py --port <PORT> status storage
python3 tools/nc4.py --port <PORT> reboot
python3 tools/nc4.py --port <PORT> raw 0xF061 00
```

- `status sys`：`app`（image hash）、`up_s`、`rst`、`heap`、`h_int`、`h_dma`、`h_ps`。
- `status tasks`：每任務的 `level`／`cfg_level`／`started`／`running`／`b`。
- `status pages`：顯示頁大小直方圖（7 bucket：pages／bytes／stage／out，累計）；
  配 `tools/bench/page_sizes.py` 取兩次差額＝每種大小的成本。
- `status rt`：每任務 `prio`／`core`／`hwm`（stack 剩餘）。**量測映像**（ModeTest，
  開 `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS`）另有 `rt_us`＋每任務 `run`（累計 µs）；
  用 `python3 tools/bench/cpu_tasks.py --port … --seconds 10` 取兩次差額算每任務 CPU%。
- `rst` 代碼：1=power-on、3=software、4=panic、5=int WDT、6=task WDT、11=USB。
- `status cfg`：parse 錯／預設數；`status storage`：FAT／MSC 狀態；
  `status display`（`display:true` 的 project）：panel／src（embed/fat）／w·h／rotation／MADCTL／fmt／draws／fail／ui。

### 6.3 命令域

| 域 | 用途 | 權威 |
|---|---|---|
| `0x10xx` | system／reboot／status | `main.c`、`commands.md` |
| `0x11xx` | STATUS_GET／SET／ACK | `main.c` |
| `0x20xx` | FILE（FAT 上傳／查詢） | `file_action` |
| `0x22xx` | OTA（BEGIN／WRITE／END／APPLY／ABORT） | `ota_action` |
| `0xF0xx` | **測試／量測指令**（release 多數唔編） | `test_action`、各 bench |

- **`0xFxxx` 區段係測試域**：唔好把 production 功能加進去；新指令先查舊 schema，
  唔好開新域。
- 常用測試指令：
  - `0xF060 MATRIX`：效果生產者 stats／設定（pixel 任務）
  - `0xF061 RENDER`：render stats（**只在 `NC_ENABLE_TESTS` 映像**）
  - `0xF062 PXBENCH`：編碼吞吐（`CONFIG_NETCORE_PXBENCH`）
  - `0xF065 EFBENCH`：效果層量測（EffectPerf）
  - `0xF06B SHOWFRAME`：檔案驅動 show 的 live frame
  - `0xF077 LAYOUTBENCH`：配對／I80 合成量測（EffectPerf）
  - `0xF079 PIXDIAG`：pixel 記憶體／配置診斷（pair）

### 6.4 USB 的兩個世界

- **USJ／USB-Serial-JTAG**：ROM 的；download mode 用；console 可走這裡。
- **TinyUSB OTG composite**：app 的；MSC（FAT 隨身碟）＋ CDC（NC4／log）。
- 兩者共用 PHY，一次開機只會有一個人格；由 B03 決定。
- **MSC 開關**係 per-link：`system.json` 的 `links[].msc`（預設 0）。
- FAT 擁有權：host 掛載 vs device；寫檔前要 `file_mode=1`（`nc4_file.py claim`）。
- 詳細：`docs/03_notes/usb-layers.md`、`usb-config.md`、`fat-ownership.md`。

---

## 7. 建置（make.py）

```bash
# 環境
python3 make.py doctor
python3 make.py projects          # 板 × project
python3 make.py ports             # 連接的序列埠

# 建置（release）
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-Matrix \
    --project ESP32-S3-Matrix-LED-Textkit

# 建置（tests：多 58 條 0xF0xx，0xF061 只在這裡）
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-Matrix \
    --project ESP32-S3-Matrix-LED-Textkit --tests

# 改過 sdkconfig.defaults 唔生效
IDF_PATH=$HOME/esp/esp-idf python3 make.py build <board> --project <project> --fresh
```

- 產物：
  - `artifacts/<board>__<project>.bin`（**OTA 用這個**）
  - `artifacts/<board>.bin`（最新 app）
  - `artifacts/build/<chip>_<board>/`（build dir／sdkconfig）
  - `artifacts/logs/...`（建置 log）
- Project 選擇：
  - `ESP32-S3-Matrix-EffectPerf`：**只測效果**，輸出層關；`0xF065`／`0xF077`。
  - `ESP32-S3-Matrix-LED-Textkit`：內建效果＋render（production，1 lane I80）。
  - `ESP32-S3-Matrix-Show`：檔案驅動（pixel_effect／pair／wave／render），要 `/data/pixel` 四層資產。
  - `ESP32-S3-Zero-Show9600`／`Show2400`：9,600／2,400 px 驗收。
- `--tests` 會**覆蓋**同一 path 的 `.bin`；之後要 release 記得重建。
- 建置前確認 `IDF_PATH`：macOS `$HOME/esp/esp-idf`（**v6.1.1**）；WSL
  `/home/user/esp/esp-idf`（**v6.1.1**）——記錄要寫 `idf=`（見鐵律 12）。

---

## 8. 燒錄、OTA、回復（最重要的一節）

### 8.1 日常：NC4 OTA

```bash
python3 tools/ota.py --port /dev/cu.usbmodemXXXX \
    artifacts/ESP32-S3-Matrix__ESP32-S3-Matrix-LED-Textkit.bin
```

流程與預期：

1. `caps`／`state`：`idle=1`、`max_chunk=4096`。
2. `BEGIN`：裝置先 `esp_ota_begin()` **同步抹目標分區**，663 KB 約 2.9 s；
   工具 timeout = `10 s + size/100 KB`。
3. `WRITE`：4 KB chunk，stop-and-wait；CDC ~158 KB/s、**USJ 51–55 KB/s**（2026-11-30
   修完 poll bug 之後；以前 macOS 的 6.4 KB/s 係 firmware bug，見 status §7.473）。
4. `END`：`esp_ota_end()` 驗 SHA-256＋image；失敗回 `err_end_validate_fail`。
5. `APPLY`：設 boot 分區＋重啟；`rst=3`。
6. 驗證：`status sys` 的 `app` hash 變了、`up_s` 重新計、`status tasks` 正常。

失敗處理：

| 症狀 | 原因 | 處理 |
|---|---|---|
| `BEGIN` 回 `err_begin_partition_conflict` | 上次 OTA 中斷，state=writing | `tools/ota.py --abort`，再推 |
| `BEGIN` 等很久／no reply | erase 比估算慢 | 先 `status` 查 state；必要時加大 timeout |
| `WRITE` 中途斷 | USB 拔線／host timeout | `--abort` 後重推；image 已驗 SHA，唔會半截切換 |
| `APPLY` 後板唔起 | image 壞／分區唔夠 | 入 download mode，`make.py flash --full` 重燒 |
| `END` SHA 不符 | 檔案傳輸錯／讀錯 image | 重推；確認 image 與 build 一致 |

> **Rollback 未開**：`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` 冇開，推壞 image 會卡住。
> 所以 OTA 前要保留可入 download mode 的方法（BOOT 按鍵）。

### 8.2 Recovery：入 download mode

1. 拔 USB；
2. 按住 **BOOT／IO0**；
3. 插 USB，保持按住 2–3 秒；
4. 放開。port 會變成 ROM 的 USJ（今次係 `111401`，app 的 CDC 係 `24EC...`）。
5. 燒：
   ```bash
   IDF_PATH=$HOME/esp/esp-idf python3 make.py flash <board> --project <project> \
       --port /dev/cu.usbmodem111401 --full
   ```
6. 燒完拔插一次（唔好按 BOOT）返 app。

- `--full` = bootloader＋分割表＋app；換分割表／flash 大小一定要。
- app-only = `make.py flash` 預設（`app-flash`），保留 NVS／`/data`。
- `tools/flash.sh` 會自己找 ROM port＋watchdog-reset，但本專案日常用 OTA 就夠。

### 8.3 什麼時候**不要**用 OTA

- 換 bootloader／分割表／flash size；
- OTA 分區放唔落（image > slot，Matrix 係 1.5 MB）；
- 板卡在 boot loop／panic loop，USB CDC 起不來；
- 第一次由 Arduino／空白板轉過來。

---

## 9. 配置四層（改哪裡？）

| 層 | 檔案 | 換它要 rebuild？ | 例子 |
|---|---|---|---|
| L1 硬體事實 | `ports/hardware/<chip>/<board>/board.json`＋`sdkconfig.defaults` | ✅ | flash/PSRAM/CPU/ETH/console |
| L2 能力碎片 | `ports/_profiles/*.defaults` | ✅ | `eth-rmii`、`nc4-ws`、`nc4-udp` |
| L3 project 預置 | `ports/project/<chip>/<board>/data/config/*.json` | ❌（build 時 embed，但 runtime 可覆蓋） | 腳位、links、tasks |
| L3 live | 裝置 `/data/config/*.json` | ❌ | 用戶改過的值 |

- **`F.live` 永遠最高優先**；檔案存在就唔會被 seed 覆蓋（只建立、不覆蓋）。
- `fs_format=1` 會清 `/data` 並重新 seed；**換韌體（`fw_hash` 變）亦一樣**（2026-12-10 定案，
  見 §8.1，OTA 即 factory reset）。
- `wiring.json` 在 build 時生成 `nc_port.c`；改完要跑
  `python3 tools/sync_hardware_presets.py`（如有）。
- `tasks.json` 只管租戶；核心任務照 C 宣告。
- `system.json` 的 `links[].enable` 控制通道存在性；未 enable = 唔宣告緩衝、唔建 bus。
- `system.json` 的 **`links[].echo: 1`** = 一線半雙工的回音抑制（TX／RX 同一條線時，
  自己送出的幀會被自己的 RX 收回；`nc4_link` 用 `(長度, CRC)` 認出並整幀丟棄）。
  預設關：USB／TCP 冇回音，UART TX↔RX 迴路測試反而要靠回音。觀察：`status net`
  的 `links.echo_drop`。設計見 [`transports.md`](docs/01_protocol/transports.md) §3.1。
- WiFi **兩道閘**：build-time `CONFIG_NETCORE_WIFI`＋runtime `network.json wifi.enable`。
- `hardware.json` 已 typed：ETH／SDIO／PIN／PWM／UART／**I80／SPI／TFT**（TFT 2026-12-05 加入）；
  `I2C`／`I2S`／`ENC`／`XL9555` 仍然未 parse。**`I80` 由 2026-11-24 起真的生效**：
  `/data/config/hardware.json` 的 `I80.list[]`（`data`／`wr`／`dc`／`cs`／`freq`；
  `bus_width` 由 `len(data)` 推出）開機由 `nc_cfg_apply_hardware()` 讀，改腳位唔使重 build。
- **應用硬件（device）層（2026-11-26）**：`/data/config/driver.json`（runtime **最高權威**，改完 reboot 生效；壞檔／缺檔才回 build-time `driver.json`）；`nc_cfg_devices()` 解析，render 優先讀它；未支援 device 寫 `enable=1` 會大聲 warn。目前只有 LED 有 runtime device 支援；**LED 的定案形狀 = `LED_WS2812`**（每 item 一條線、`bus` 引用 hardware 的 list；`i80`／`rmt` 都收），完整規則見 [`driver-config.md`](docs/02_guides/driver-config.md) §1.5。
- **硬件能力要 per-chip**：大表（[`hw-matrix.md`](docs/03_notes/hw-matrix.md)）＋真實資源對照
  （[`hw-coverage.md`](docs/03_notes/hw-coverage.md)）；S3 冇 ETH MAC（只可 SPI PHY）、C3 冇
  PCNT／MCPWM／SDIO／LCD／PARLIO／touch，RMT 只有 4；用單一最大值會靜默越界。
- **key id 佈局（2026-11-27）**：u32 = `domain(8b)｜unit(8b)｜index(8b)｜field(8b)`；
  例 `0x00070005`＝i80 的 freq、`0x000C0005`＝LED 的 px。PIN 48 支、P4 多 bus 都放得落；
  id 0 保留＝未設定／未啟動。生成器驗「id≠0」＋「unit byte 對齊」。
- **設定值的 key 名單／型別／範圍只有一份**：`schema/state-keys.json`（schema registry，
  2026-11-26）。加／減能力＝改呢個 JSON＋跑 `python3 tools/gen_state_keys.py`；
  firmware 經 `nc_state_schema`／`nc_state_api` 查表、驗證、讀寫，見
  [`state-schema.md`](docs/03_notes/state-schema.md) §8。
- **可以設定什麼＝一份表**：`docs/02_guides/config-schema.md`（key 一覽由
  `schema/state-keys.json` 生成）＋圖 [`config-layers.svg`](docs/00_pm/config-layers.svg)／
  [`schema-registry.svg`](docs/00_pm/schema-registry.svg)（`python3 tools/config_diagram.py`）。
  開新 project 由 [`ports/presets/`](ports/presets/README.md) 起步（**中央基準版本**）；
  `python3 tools/preset_check.py` 驗 JSON／schema 範圍；`--write-status` 生成
  [`ports/presets/STATUS.md`](ports/presets/STATUS.md)（實際值／覆蓋率／driver LED），
  run_all 用 `--check-status` 擋過期。
  **driver.json 微調**（LED 10 個 key、實際 parser 範圍、範例、陷阱）→
  [`docs/02_guides/driver-config.md`](docs/02_guides/driver-config.md)。
- `driver.json` **只有 `LED` 段會被讀**（build 時 `ncportgen` → `nc_led_cfg_t`）；
  其餘段（TFT／SDcard／PCA9685…）仍然冇人讀。規矩：**driver 層唔准寫腳位**，
  腳位只在 hardware 層；`driver.json` 用 `bus:{type,index}` 引用。

---

## 10. Pixel 管線（效果 → 抖動＋配對 → 編碼 → 推送）

### 10.1 四層四任務＋環

```text
pixel_effect_task（50 fps；core 由 tasks.json）
  └─ 每條 aprog evaluate program → 12-bit 值流（雙 pool＋ack，防撕裂）
        │  只傳指標（nc_pipe_effect_frame_t），唔複製值流
        ▼
pixel_paint_task（core 由 tasks.json）
  └─ nc_px_layout_apply()／apply12()／apply4()／apply_dither()
        │  抖動在配對內圈（9,600 px 5.4 ms、零中間 buffer）
        ▼
環（i80.prd；64 B 前綴（24 B 表頭＋padding）＋px×4 B）        ← 零拷貝：直接寫硬件即將讀的格
        │
pixel_encode_task（core 由 tasks.json；order 11）
  └─ 取最新格 → 該硬件格式（I80 bus word／SPI bit／RMT symbol／PARLIO word）
     → 入「格索引」隊列（8 格，唔 copy）
        │
render_task（公用輸出層；core 由 tasks.json；order 10；環／lane／節拍的主人）
  └─ DMA 完成還格 → submit → I80／SPI／RMT／PARLIO → 燈
     lcd_out loop：lvgl_task 交頁面 job → stage 鏈 → nc_tft_submit → TFT 面板
```

- **核心唔係 C 寫死，係 `tasks.json` 決定**（2026-11-30 用家定案；之前圖中的
  core0／core1 只係測試階段的預設示例）。`tasks.json` 的 `affinity:[a,b]`＝
  「准唔准跑 core0／core1」，只可以一個 1；冇 entry＝`(0,0)`＝唔跑。
  `hw_gpio` 等 SYSTEM 任務目前仍然係 C 宣告、未入 `tasks.json`（待辦，見
  `docs/03_notes/architecture-audit-2026-11-29.md` D4）。
- 四個任務全部要 `tasks.json` 有 entry 且 `level=4`；`render_task` 先 on_start
  （建立環／後端／節拍），其餘按 order 跟。少一條就唔點燈。
- `pixel_effect_task`／`pixel_paint_task` 只在 `CONFIG_NETCORE_CONTENT=y` 存在；
  `pixel_encode_task`／`render_task` 屬 `CONFIG_NETCORE_PIXEL`，release 都有；
  `render_task` 係公用輸出層（LCD 共用），唔屬 pixel 系列。
- **LCD／TFT 通道（S2a，2026-12-09）**：`lvgl_task` 只生產頁面 job（2 個整頁 slot、
  PSRAM）；`render_task` 的 display backend 擁有 panel boot、stage 鏈、OSD overlay、
  背光、`nc_tft_submit`。詳細邊界見 [`task-boundaries.md`](docs/03_notes/task-boundaries.md)
  §1.1、[`tft-generic-architecture.md`](docs/00_pm/tft-generic-architecture.md)。
- **display-only project（例如 CP-F）的 `tasks.json` 一定要有 `render_task`**
  （`level=4`、affinity 揀一個核）＋`lvgl_task`：缺席的租戶會被 task manager 自動補
  `level=-1／[0,0]` → 冇人 boot 面板、`status display.en=0`（2026-12-10 全新 CP-F
  實測；`tools/board.py check` 已加靜態閘門，`run_all.sh` 會跑）。
- 後端支援矩陣：`i80`／`spi`／`rmt`（2026-12-03 起，S3／P4／C6）已實作；
  `parlio`（P4）嘅 adapter／pins 仍然待做，見
  [`pixel-output-backends.md`](docs/03_notes/pixel-output-backends.md)。
  `driver.json` 寫了未實作的 backend 會大聲報錯、停用 lane，唔會靜默退 mock。
- 環契約：`begin_ex()` 拿的那一格才寫；`commit()` 只發布同一格；
  encode 不可再 peek；**DMA 完成才 reclaim**（reclaim 在 push loop）。
  四段 handoff、三種「滿了」策略同待拍板問題見
  [`pixel-ring-flow.md`](docs/03_notes/pixel-ring-flow.md)。
- 舊 `pixel`（8×8 內建引擎）2026-11-25 **已退役**：它只是測試用生產者。
  舊 `effect`／`pair` 任務名由 `nc_task.c` 的 alias 讀取；`render` 係現名，
  OTA 後不會熄燈。

### 10.2 零拷貝／唔清畫布

- 舊路徑（已刪）：canvas 寫入 → 複製到環；每幀 memset。
- 現在：`nc_px_ring_begin()` → `nc_px_layout_apply()` → `nc_px_ring_commit()`。
- 開機只寫黑一次（init），之後每幀覆蓋；用戶寫什麼就顯示什麼。
- 冇「補黑」、冇「自動黑畫面」、冇隱藏行為。

### 10.3 配對表

- `nc_px_layout`：runs → 6 B 單表（`dst16/src16/write8/aprog8`）。
- 6 B 表**只准 internal**；唔夠就唔建表、行 runs（唔靜默降級去 PSRAM）。
- 9,600 px 的 6 B 表 57.6 KB；`flat_int` 可查位置。
- `apply`（8-bit）／`apply12`（12-bit）／`apply4`（4 子幀一次掃）／`apply_dither`（單子幀）。
- 重疊語義：dst 升序、後寫覆蓋先寫；唔可以按 write 分組（會改畫面語義）。
- 快取：`/pixel/cache/<key>.layout`（NetCore Layout Table；2026-11-26 由 `.pxlt` 改名，避免同舊專案 PXLD 撞名），≤32 KB 才存；開機補建缺的。

### 10.4 I80 波形合成（Task 6，已接 production）

- 舊：每條 lane `wave_pack` 成 packed bitstream（16×600：16×5,400 B），再 `merge8` 轉置。
- 新：`nc_px_codec_pack_bus()` 每顆即時取 lane 位元組 → 8×8 SWAR 轉置 → 逐 tick 寫 bus word。
- 8-bit／無抖動：廣播快路徑；有 dither：完整轉置。
- **1 lane／8-bit 例外**：逐 tick 廣播比舊 `merge8` 慢，所以用
  `nc_px_codec_wave_frame()` 的 LUT memcpy（64 px：840 → 139–165 µs）。
- 實測（ESP32-S3、EffectPerf）：9,600 px 24,018 → **6,365 µs（3.77×）**；
  2,400 px 4,765 → **1,166 µs（4.09×）**；`bus_ok=1`。
- 16-lane × 16-bit 實機仍未做（冇板）；bench 係同一份 C 在板上跑。
- **pipeline 冇固定 32 上限**：aprog／frame 按 naprog 動態配置（40 個效果真機驗證）。
- **playlist 預建**：`registry.list` 次序預測下一個 mode，播放時預建 layout＋flat；
  切換 swap 實測 **246 µs**（原本 rebuild 40–150 ms）。
- **MSC 預設 0**：`nc4.links[].msc=1` 會把 FAT 交畀 USB host，之後上傳／刪檔全部
  `err_busy`。recovery：`CONFIG_NETCORE_USB_MSC_FORCE_OFF=y` 臨時唔交碟。
- **I80 有兩個實作、同一個 `nc_i80_drv_*` 契約**（2026-11-26）：`esp_lcd` 版（面板
  用，要齊 data＋WR＋DC）／**直驅版**（`CONFIG_NETCORE_PIXEL_I80_DIRECT`，只 route
  真正接燈的 lane，Matrix 只需 GPIO14 一支；`hal/lcd_ll.h`＋AHB GDMA 直接寫 LCD_CAM）。
  **設計紅線：唔可以把它異化成只for燈**——真熒幕（LCD 面板）能力要保留；直驅已完整
  LCD 化：`nc_i80_drv_submit_cmd(slot, lcd_cmd, bytes)`（cmd phase＋param phase）、
  `cmd_bits`、DC 四段電平、CS assert／de-assert；`wr`／`dc`／`cs` **全部可選**
  （≥0 才 route，唔填 -1 唔影響 LED），唔會像 esp_lcd 缺一就整條 lane 唔建立。
  面板**未有硬件驗證**（冇面板；cmd／DC 時序要示波器）。見
  [`pixel-i80-pin-schema.md`](docs/03_notes/pixel-i80-pin-schema.md) §8.4、status §7.255。
- 16-bit 高位 byte 用 store（唔用 OR），否則 lane 變暗會殘留。
- **每一步的歷史（含失敗實驗與數字）見
  [`docs/04_evolution/pixel-evolution.md`](docs/04_evolution/pixel-evolution.md)**；
  本節只講現況。

### 10.4b RMT（單線歸零碼；2026-12-03）

- 分層同 I80 一樣：`driver/drv_rmt` 只管 channel／tick／記憶體／encoder／完成；
  `render_task/nc_pixel_backend_rmt.c` 才是「WS2812 應用」（波形、reset、環）。
- `drv_rmt` 對外係通用 RMT：`nc_rmt_drv_set_bits(bit0,bit1,msb)` ＋
  `submit_bytes()`／`submit_symbols()`（copy encoder）＋ `slot_done()`；
  driver 唔知 WS2812／IR／DShot 的分別。
- **IDF v6.1.1 的 API 同舊版好唔同**：冇 `rmt_config_t`／`rmt_item32_t`；要
  `rmt_new_tx_channel()` ＋ `rmt_new_bytes_encoder()`／`rmt_new_copy_encoder()`
  ＋ `rmt_transmit()`，完成由 `on_trans_done` 回呼通知。`rmt_transmit` 明文
  要求 payload 在 **internal RAM**（唔可以靜默放 PSRAM）。
- 時序：`driver.json` 的 `timing`（`clk_hz`／`bit_cells`／`t0h`／`t1h`）換成
  RMT tick（40 MHz＝25 ns；0.4／0.8 µs＝16／32 tick，bit 週期 48 tick）。
- **reset 唔寫入波形**：bytes encoder 送完保持 `eot_level=0`（低），而 render 節拍
  20 ms（4 子幀 5 ms）遠大於 50 µs。後端只做兩件事：上一幀未送完唔准排隊
  （`busy_drop`）、距上一幀送完 < reset 唔交（`gap_drop`）—— 排隊會令兩幀之間
  冇 low gap，燈鏈會當成同一幀。
- 一條 RMT 通道＝一條 lane。腳位在 `hardware.json` 的 `RMT.list[]`
  （`gpio`／`mode`／`dma`；schema 由 2026-11-27 大表已有 `rmt0..7`）。
  裝置用**定案形狀** `LED_WS2812.list[].bus={type:"rmt",index:N}` 引用
  （一個通道一條線，`list` 只可以 1 項）；`CONFIG_NETCORE_PIXEL_RMT_PIN`
  只係未型別化 project 的過渡。形狀全文見
  [`driver-config.md`](docs/02_guides/driver-config.md) §1.5。
- **`dma` 係模式開關，唔係分配**：GDMA 通道／descriptor／緩衝由 IDF 喺
  `rmt_new_tx_channel()` 動態攞（同 i80 共用同一個 AHB GDMA 池：S3 5 對 TX／RX）。
  **2026-12-03 起唔使喺 wiring 寫 `dma`**：driver 按「一幀幾多 symbol」（bytes × 8）
  自動決定——≤ 48（通道自己的 RAM）就 no-DMA、唔佔 GDMA；更大才攞 GDMA，攞唔到
  明示降級（W＋照跑）。wiring 的 `dma` 只留做 escape hatch（0／1 強制）。
- **成本**：600 px 一幀 ≈ 17.3 ms（800 kHz 歸零碼），50 fps 只剩 2.7 ms 餘裕；
  9,600 px 要 288 ms —— RMT 係小鏈直路，大畫面仍然用 I80。開後端
  （`CONFIG_NETCORE_PIXEL_RMT=y`）令 Matrix image **+21,008 B**（esp_driver_rmt）。
- `drv_spi_led` 同日改名 **`drv_spi`**：同 I80 一樣，driver 通用；
  「用 SPI 推 WS2801／APA102」係 `nc_pixel_backend_spi.c` 的應用決定。

### 10.5 抖動

- `CONFIG_NETCORE_PIXEL_DITHER=0`、`DITHER_BITS=8` 預設：8-bit 直出。
- 4 子幀只用於 2,400 px（16×150）＋子幀率 ≥200 Hz；9,600 px 用單子幀。
- `apply4` 一次掃 4 份；production 逐子幀 `apply_dither`。
- **點開、要改幾多處、推導公式同物理上限**（`subframes / interval_ms / ring_slots / px/lane`
  四個數要一致，錯咗唔會響）→ [`03_notes/pixel-subframe-modes.md`](docs/03_notes/pixel-subframe-modes.md)。
- 環的取格政策：多子幀＝逐格 FIFO（背壓，四格全部送）、單子幀＝最新優先；
  見 [`pixel-ring-flow.md`](docs/03_notes/pixel-ring-flow.md) §2.3。

### 10.5b FPS 穩定度（時間緩衝）

- 節拍**仍然由 `esp_timer_start_periodic(frame_interval_ms)` 控制**；唔會追趕、唔改週期。
- `nc_fps_clock`：早完成存 slack、遲到由 slack 吸收；上限
  `CONFIG_NETCORE_PIXEL_SLACK_MS`（預設 50 ms，**初始全滿**）。
- 長期 `overrun` → 改效果或降 FPS，**唔好加大 cap**。
- 量測：`0xF081` → `0xF082`（`avg/sd/min/max/bad/slack/catchup/overrun/hist`）。
- 工具：`tools/fps_trace.py`（快測）、`fps_drift.py`（ppm）、
  `fps_longrun.py`（小時級）、`fps_night.sh`（一鍵）。
- 指南：`docs/02_guides/fps-stability.md`；整合報告：
  `docs/00_pm/fps-report-2026-11-25.md`。

### 10.6 相關指令

- `0xF060 MATRIX`：生產者 stats／effect／dither／color／gain／fps／zone…
- `0xF061 RENDER`：輸出層 stats（wave＋push；tests 映像）
- `0xF06B SHOWFRAME`：live frame hex（檔案驅動 show）
- `0xF079 PIXDIAG`：pixel 記憶體／配置
- `0xF077 LAYOUTBENCH`：配對＋I80 合成量測（EffectPerf）

---

## 11. 緩衝與記憶體

### 11.1 `nc_buf`：全專案唯一緩衝工具

- 一個工具：N 個等長格＋每格狀態；「在哪個記憶體」（S／P／DMA）同「是否串流」係參數。
- 三條鐵律：
  1. **開機一次要齊**：所有 buffer 開機建立，格數／格大小定死。
  2. **永不釋放**：冇 destroy；runtime buffer 例外，可用 `release()`。
  3. **執行期只切不租**：只可在預留 arena 內 carve，唔准向 heap 要。
- 代價：執行期唔可以加大 buffer；要加大就改宣告＋重開機。
- 詳細：`docs/03_notes/buffers.md`（C1–C11 契約）。

### 11.2 internal vs PSRAM（預設政策）

| 東西 | 位置 | 原因 |
|---|---|---|
| 環（i80.prd） | PSRAM（大 px） | 容量；DMA 讀取前會 msync |
| 效果值流／canvas | PSRAM | 9,600 px × 4 B／8 B |
| 6 B 配對表 | **internal only** | PSRAM 版慢過 runs（實測） |
| I80 DMA 槽 | internal（≤48 KB 時） | DMA 需要 |
| 回覆幀／parser | internal | 細、熱 |
| 任務 stack | internal | FreeRTOS |

- 不要靜默 fallback；policy 寫在 Kconfig／project defaults。
- `status sys` 的 `h_int`／`h_dma`／`h_ps` 看剩餘；`status mem` 看 buffer 帳。
- 9,600 px 的環 3 槽 ≈ 115 KB；16×600 I80 一槽 86.8 KB。
- **flat 表（6 B/px）一律 PSRAM**（`nc_px_layout_flatify()` 預設）；current＋next 兩張
  ≈115 KB。internal 只做功能緩衝（chunk 預取，Kconfig 預設關）。
- 開機 scan 入 RAM 的是 **map 定義**（共用、~30 KB），唔係每個 mode 的 flat 表。

### 11.3 常見 OOM／爆棧

- Decode handler stack 3,072 B：大 JSON／暫存用 static／heap。
- `0xF077` 一次過量 9,600 px × 4 通道會 OOM（entry 記憶體）——用 2,400 px。
- 全尺寸值流＋9,600 entry 一次過量會 OOM（≈2.4 MB > 2 MB PSRAM）——分兩段量。
- PSRAM 2 MB 的板：唔好同時開太大 canvas／packed／entry。

---

## 12. 測試與量測

### 12.1 Host 測試（唔需要板）

```bash
bash tools/hosttest/run_all.sh
```

- **41 支**（權威清單＝`tools/hosttest/run_all.sh` 的 `TESTS` 變數；改測試請改那裡，
  唔好在此重抄一份）。全部 `-Wall -Wextra -Werror`；失敗先修，唔好選擇性跑。
- ⚠ 數字要講清楚：`tools/hosttest/*/run.sh` 有 **45 支**，`run_all.sh` 跑 **41 支**；
  其餘 4 支係**量測 bench**（`gamma_bench`、`program_bench`、`pxMap_bench`、`sin_bench`），
  唔係正確性測試，所以唔入 run_all。講「41/41」係指 run_all；總數係 45 支，兩者唔好混。

### 12.2 上板 smoke test

```bash
python3 tools/nc4.py --port <PORT> status sys
python3 tools/nc4.py --port <PORT> status tasks
python3 tools/nc4.py --port <PORT> status mem
```

- `render`／`pixel_encode_task`／`pixel_paint_task`／`pixel_effect_task`：
  `level=4`、`started=1`、`running=1`。
- `status sys`：`rst` 不應該係 4（panic）；`up_s` 穩定。
- 有 tests 映像才可用 `0xF061`；有 EffectPerf 才可用 `0xF077`／`0xF065`。

### 12.3 量測原則

- 同一塊板、同一時段、同一 workload；checksum／`bus_ok` 要一致。
- 取 min／median；reps 要寫出來。
- 用物理上限做參考線（例如 16×600 線路 18 ms），唔好只看 relative。
- Host x86 數字只代表相對成本，唔可以外推 S3。
- 量測腳本：`tools/layout_bench.py`（通用）、`tools/effect_bench.py`、
  `tools/bench/cpu_tasks.py`（每任務 CPU%）、`tools/bench/page_sizes.py`（頁大小成本）、`tools/bench/`；
  一次性 lab：`modules/lab/i80_pack_lab/run_ab.py`。
- 每任務 CPU：要量測映像（`CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y`，ModeTest 已開）；
  分母用所有任務 delta 的總和（含 IDLE0／IDLE1＝兩核容量），唔好用 `rt_us`。

### 12.4 已驗證基準（2026-11-24）

| 項目 | 數字 |
|---|---:|
| 9,600 px 配對（500 組，6 B 表） | 2,954 µs（舊 runs 3,745） |
| 9,600 px 完全隨機（9,598 段） | 3,007 µs（舊 11,950） |
| 每粒燈一個 group（9,600 job） | 3,009 µs（舊 19,025，6.32×） |
| 16×600 I80 合成（新） | 6,365 µs（舊 24,018，3.77×） |
| 64 px、1 lane encode | 139–165 µs（舊 357） |
| 2,400 px × 4 子幀 | apply4 0.95 ms／視覺幀；CPU 6.3 ms |

> 呢啲數字會變；以 `status.md` 最新一節為準。

---

## 13. 常見故障排查

| 症狀 | 最可能原因 | 處理 |
|---|---|---|
| `No serial data received`（esptool） | app 跑 TinyUSB，esptool 入唔到 download | 用 OTA；或 BOOT＋插電入 ROM |
| `status` 冇回覆 | port 錯／app 未起／USJ vs CDC | `ls /dev/cu.usbmodem*`；等 2 s；試另一個 port |
| port busy | 另一程式（monitor／screen／WebMaster）佔住 | 關掉；`make.py ports` 看空閒 |
| OTA `err_begin_partition_conflict` | 上次中斷，state=writing | `tools/ota.py --abort` |
| 板重啟、`rst=4` | panic（爆棧／assert／heap） | 看 log；`CONSOLE_NONE` 冇 backtrace，改用 USJ console build |
| `rst=6` | task WDT（卡住 >5 s） | 找哪個 loop 卡住；`status tasks`。2026-11-30 實測：decode0 持續忙（bridge 轉寄 4 KB 洪水）令 **IDLE0 冇機會餵 WDT** → 已修（每 256 輪 `vTaskDelay(1)`，commit `2886e5b`） |
| 板子**完全唔答**（port 仍在） | decode 被長期阻塞／WDT 後 USJ 卡住（2026-11-30 撞過 90 s） | `esptool --before default_reset --after hard_reset --no-stub chip_id`（USJ 的 RTS hard reset），唔使 BOOT／唔使重燒 |
| pixel 任務 `level=-1` | `/data/config/tasks.json` 舊 | `fs_format` 重 seed（alias 已可讀舊名） |
| 板起但唔點燈 | render 未跑／腳位錯／I80 未 enable | `status tasks`、`0xF061`、hardware config |
| 換 project 後行為舊 | `/data` 仍是舊 preset | `fs_format`；確認 `status tasks` |
| 改了 sdkconfig 冇效 | build dir 的 sdkconfig 已存在 | `make.py build ... --fresh` |
| **OTA 後板子完全冇 USB、燈全黑** | build 重用舊 build dir 的 sdkconfig（例：`ESP_MAIN_TASK_STACK_SIZE` 仍 3,072 → main task 爆棧 reboot loop；正常開機高水位 4,980 B） | `--fresh` 重建再推；image size 差幾十 B 唔代表 config 一樣 |
| 建置 target 不符 | 殘留 `firmware/sdkconfig` | `make.py clean` 或刪舊檔 |
| 0xF077 任何 variant 都 panic | decode stack 爆（j[1200]） | 大 buffer 改 static（已修，見 §1 鐵律 8） |
| OTA 後 image 冇變 | 推錯 `.bin`（tests/release 同名） | 確認 `artifacts/<board>__<project>.bin` 時間／hash |
| **用 esptool 直接 flash 之後板子冇 log、唔起**（S3 USB-Serial/JTAG 板） | USJ 的 RTS reset **唔會重新取 boot 腳位** → 晶片停喺 download mode | 用 `tools/flash.sh`（尾段已 `--after watchdog-reset`），或 `python -m esptool … --after watchdog-reset`；拔插電亦得 |
| `/Volumes/NC-*` 看到但寫入失敗 | FAT 由 host 掛住，device 未接管 | `nc4_file.py claim` 或 release |
| 9,600 px 量測 OOM | entry／值流太大 | 用 2,400 px 或分兩段量 |
| **display 任務 level=4 但 `status display.en=0`**／log `安全模式：跳過 display` | boot guard 連續 3 次早崩（常見：main task 3,072 B 爆棧；display on_start 要跑 LVGL／字型／cJSON） | project `sdkconfig.defaults` 加 `CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192`；正常開機 20 s 後 guard 自動清 |
| **`renderer: panel XXX 唔存在`**／FAT descriptor 壞 | `driver.json:TFT.profile` 對唔到 `ports/_panels/<ID>.json`；或 FAT `/data/panels/<ID>.json` 解析失敗 | 睇 log（會講 fallback）；`python3 tools/panel_check.py`；FAT 檔錯就刪 `/data/panels/<ID>.json` |
| **`transport 同 backend 唔配`**／`lanes 同 backend 唔配` | descriptor 寫錯介面（例 QSPI descriptor 但 wiring 係 1-line + DC） | 修 `ports/_panels/<ID>.json` 或 `wiring.json`；renderer 故意拒絕，避免靜默錯協議 |
| **`status`／`nc4.py` 冇回覆但板活住** | 2026-12 FF 廣播政策：STATUS_GET 廣播預設 **DROP**（只有 0x100D 等例外） | 用單播 `--addr 0x<CID>`（例 `--addr 0x9830`） |

---

## 14. AI 工作流程（照這個做）

### 14.1 開工前

> **先跑 `python3 tools/tenv.py brief`**（§0.6）：它講這台機的 IDF／板／image 同邊條
> lane 跑得。下面第 6 步的 `make.py ports` 只是其中一項事實；`blocked` lane 唔可以當跑得。

1. 讀 **`AGENTS.md`（本文件）**。
2. 讀相關計劃：`docs/00_pm/pixel-tiers-plan.md`／`roadmap.md`／`next-steps.md`。
3. 讀 `docs/00_pm/status.md` 最新一節，確認「現在點」。
4. `git status`／`git log -5`；確認工作樹乾淨、冇未 commit 的他人的改動。
5. 找出「這件事的權威文件」：協議→`commands.md`；設計→`03_notes/`；操作→`02_guides/`。
6. 有板就 `python3 make.py ports`；冇板就明講「未上板」。

### 14.2 改動時

- 先寫／改測試（host）再改實作，或至少同步加測試。
- 保持語義：zero-copy、dst 升序、後寫覆蓋、唔靜默降級。
- 改 header 後跑全套 host test（harness 會強制重建）。
- 改 production 路徑前，先確認有冇 bench／host 覆蓋。
- 大 buffer 唔好放 decode stack。

### 14.3 驗證

> 先 `python3 tools/tenv.py brief`；plan 說 `blocked`／`unknown` 的 lane **唔可以當驗證過**。
> 回報時貼 `python3 tools/tenv.py stamp`。

1. `bash tools/hosttest/run_all.sh` → 41/41。
2. `make.py build ...` → rc=0。
3. `tools/ota.py` → 推上板（唔使 BOOT）。
4. `status sys`／`status tasks`／相關 0xF0xx → 數字＋正確性閘門。
5. 冇板／未量 → 文件寫「未量」，唔好寫「應該」。
6. 交收前可跑 `python3 tools/verify_checks.py ...`，再開 `docs/00_pm/verify.html`
   匯入 JSON 逐項剔；自動項之外只有「睇燈」「匯出」兩項要人做。

### 14.4 收尾

1. 更新計劃 checkbox 與 `docs/00_pm/status.md`（新 §7.x）。
2. 需要時更新 `03_notes/`（設計）／`commands.md`（協議）。
3. `git diff --check`；確認冇 artifact。
4. Commit（繁中 message，講為什麼＋數字）。
5. **唔好 push**，除非用家明講。

### 14.5 Definition of Done

- [ ] 功能／修正符合原 Task 的驗收條件。
- [ ] Host tests 全綠（41/41）。
- [ ] 目標 board／project 建置成功。
- [ ] 有上板驗證（或明确標示未上板）。
- [ ] 逐 byte／checksum 類正確性閘門有過。
- [ ] 計劃／status／相關 note 已更新。
- [ ] 冇未處理的 warning、冇靜默降級。
- [ ] Commit 完成（未 push）。

---

## 15. 快速命令卡

```bash
# 測試環境（每台機唔同；先睇這個）
python3 tools/tenv.py brief
python3 tools/tenv.py plan -v
python3 tools/tenv.py stamp

# 找板／建置
python3 make.py doctor
python3 make.py ports
python3 make.py projects
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-Matrix \
    --project ESP32-S3-Matrix-LED-Textkit

# 日常更新（OTA；唔使 BOOT）
python3 tools/ota.py --port /dev/cu.usbmodemXXXX \
    artifacts/ESP32-S3-Matrix__ESP32-S3-Matrix-LED-Textkit.bin

# OTA 失敗
python3 tools/ota.py --port /dev/cu.usbmodemXXXX --abort

# 板上狀態
python3 tools/nc4.py --port /dev/cu.usbmodemXXXX status sys
python3 tools/nc4.py --port /dev/cu.usbmodemXXXX status tasks
python3 tools/nc4.py --port /dev/cu.usbmodemXXXX status mem
python3 tools/nc4.py --port /dev/cu.usbmodemXXXX reboot

# 重 seed config（會清 /data）
python3 tools/nc4_file.py --port /dev/cu.usbmodemXXXX \
    set '{"System":{"fs_format":1}}' 1
python3 tools/nc4.py --port /dev/cu.usbmodemXXXX reboot

# Host 測試
bash tools/hosttest/run_all.sh

# 驗收清單（自動跑命令類項目；網頁 docs/00_pm/verify.html 匯入 JSON）
python3 tools/verify_checks.py --port /dev/cu.usbmodemXXXX \
    --board ESP32-S3-SuperMini --project ESP32-S3-SuperMini-16lane \
    --mode 1 --perf-lanes 16 --perf-px 600 --no-build

# 測試台（人手逐項：送出 → 觀察 → 交接；計劃在 web_tools/testplans/）
./web_tools/web.sh --no-open
# 開 http://127.0.0.1:8011/#test

# 中央示範設定（ports/presets）：狀態快照／驗過期
python3 tools/preset_check.py --status
python3 tools/preset_check.py --write-status    # 改 preset／schema 後重跑；run_all 會驗

# 量測（EffectPerf 映像）
python3 modules/lab/i80_pack_lab/run_ab.py --port /dev/cu.usbmodemXXXX --px 9600 --variant 17 --reps 8
python3 tools/layout_bench.py --port /dev/cu.usbmodemXXXX --px 9600 --all

# 每任務 CPU（量測映像；10 s 窗口；加 --enc-delta 2 --enc-every-ms 30 模擬滾動）
python3 tools/bench/cpu_tasks.py --port /dev/cu.usbmodemXXXX --addr 0x9830 --seconds 10
# 頁大小分佈／每種大小的 stage/out（status pages）
python3 tools/bench/page_sizes.py --port /dev/cu.usbmodemXXXX --addr 0x9830 --seconds 20

# Recovery（OTA 都做唔到才用）
# 拔 USB → 按住 BOOT → 插 USB → 2–3 s 後放開 → 用 ROM port
IDF_PATH=$HOME/esp/esp-idf python3 make.py flash ESP32-S3-Matrix \
    --project ESP32-S3-Matrix-LED-Textkit --port /dev/cu.usbmodem111401 --full
```

---

## 16. 文件權威順序

1. **程式碼＋實測**（`firmware/`、`tools/`、上板 log／`status`）
2. **`docs/00_pm/status.md`**（最新快照）
3. **`docs/01_protocol/`**（協議契約）
4. **`docs/02_guides/`**（操作）
5. **`docs/03_notes/`**（設計理由：現況機制）
6. **`docs/04_evolution/`**（歷史：點行到呢度；數字只作導航，現況仍以 status 為準）
7. 舊 handoff／night report（歷史；結論已併入 status）

衝突時：**程式碼＋最新量測 > status > protocol／guides > notes > evolution > 舊文件**。發現文件過期，順手修正並在
commit message 說明。

---

## 17. 這份文件的維護

- 新增／改變「鐵律」、建置／OTA 流程、板子清單、指令域 → 改這份。
- 一次只保留一套講法；舊做法直接刪，唔好留「以前係…」在正文（歷史交給 git）。
- 每次改完在下面加一行：

| 日期 | 改什麼 | 誰 |
|---|---|---|
| 2026-11-24 | 初版：專案總覽、10 條鐵律、OTA／建置／測試／pixel／troubleshooting、AI SOP | lead（AI） |
| 2026-11-24 | 版本一致性：`status fw`／OTA／image 同一個 `PROJECT_VER`；`make.py` 每次傳 `-DPROJECT_VER`；記錄 IDF v6.1.0 不存在 | lead（AI） |
| 2026-11-24 | 配置分層：`driver.json` 只放裝置參數（只有 `LED` 段會被讀）；`I80`／`SPI` 型別化入 `hardware.json`，`/data/config/hardware.json` 的 `I80` 由死段變真 | lead（AI） |
| 2026-11-25 | **鐵律 12「版本要統一」**：三個環境（macOS v6.0.3／Windows `.idf` v6.1.1／WSL v6.1.1）要一致；記錄要寫 `idf=` 同環境；附 6.0.3 vs 6.1.1 的 image 差異實測。順手把 host test 由 20 支更新為 21 支（加入 `fpsclock_test`） | lead（AI） |
| 2026-11-25 | **pixel 四層四任務正名**：`pixel_effect_task`／`pixel_paint_task`／`pixel_encode_task`／`render`；wave 獨立 component、render 係公用輸出層（唔屬 pixel）；舊 `pixel_task` 退役；`nc_task.c` 加 alias 鏈（OTA 不熄燈） | lead（AI） |
| 2026-11-25 | **`pair` → `pixel_paint_task`**：pair 唔夠直觀，改成「上色」；loop `paint`；alias `pixel_paint_task→pair→content→show`。同時把 RMT（C 系列）／PARLIO（P4）寫入 pixel-tiers-plan Task 9／next-steps §15，並新增 `pixel-ring-flow.md` 討論環的協同 | lead（AI） |
| 2026-11-25 | **`pixel_wave_task` → `pixel_encode_task`**：wave 只涵蓋 WS2812 波形，實際要出 I80／SPI／RMT（C 系列）／PARLIO（P4）多種格式；API 改 `nc_render_encode_*`；後端矩陣見 `docs/03_notes/pixel-output-backends.md` | lead（AI） |
| 2026-11-25 | **任務邊界更正**：`pixel_encode_task` 拆獨立 component（四個 component／四條任務）；`render_task` 改回公用名（唔屬 pixel 系列），encode 經 `nc_render_encode_*` 用它的環／lane／節拍 | lead（AI） |
| 2026-11-25 | **IDF 版本已統一 v6.1.1**：macOS `~/esp/esp-idf` `git describe` = v6.1.1，三個環境同版；6.0.3 的對照數字保留作歷史 | lead（AI） |
| 2026-11-25 | **數據修正（A/B 驗證後）**：P4-ETH 的 6.1.1−6.0.3 image 差由 `+30,992 B` 更正為 **`+24,688 B`**（原本係對住更舊產物）；Matrix `+9,584 B` 證實正確。另註明 25 支 `run.sh` 之中只有 21 支係測試（4 支係 bench） | lead（AI） |
| 2026-11-26 | **新增技術進化日誌 [`pixel-evolution.md`](docs/04_evolution/pixel-evolution.md)**：編碼 143 ms → 6.36 ms 的每一步（含 1.22× 失敗實驗、1-lane 回歸）、配對／環／FPS 三條主線、負結果清單、量測點警告。§3 目錄地圖、找東西次序加第 6 條、§10.4 加指針 | lead（AI） |
| 2026-11-26 | **新增測試環境層 [`tenv`](docs/02_guides/test-environment.md)**：`tools/tenv.py`（init／bind／brief／plan／stamp／verify／selftest）＋`tools/testenv/policy.json`（IDF 要求、host test 支數）＋`.testenv/`（本機意圖／事實，唔進 git）。§0.6 新章、§14.1／§14.3 開工先跑、§15 命令卡；同時修 `ncbuild/env.py` 的空 `.idf` 遮住真 IDF、Windows COM 列舉 | lead（AI） |
| 2026-11-26 | **再加全樹版 [`tech-evolution.md`](docs/04_evolution/tech-evolution.md)**：9 條主線（NC4 收發／通道／緩衝／任務棧／效果層／配對／編碼／USB-FAT／建置）＋§11 跨主線負結果（12 條）＋§12 量測規矩；pixel 專文保留做細節。找東西第 6 條改成「全樹→專文」兩層 | lead（AI） |
| 2026-11-26 | **進化日誌獨立成層 `docs/04_evolution/`**：`tech-evolution.md`＋`pixel-evolution.md` 由 `03_notes` 搬入（`git mv`，歷史保留），新增 [`04_evolution/README.md`](docs/04_evolution/README.md)（判準／導航／維護規則／新主線骨架）。§3 目錄地圖、找東西第 6 條、§10.4、§16 權威順序、§17 一齊改 | lead（AI） |
| 2026-11-26 | **I80 兩個實作（esp_lcd／直驅）＋設計紅線**：直驅只 route 真正接燈的 lane（Matrix 由 10 支腳變 1 支，50 fps／drops=0），但**不得異化成只for燈**——cfg 保留 `wr_pin`／`dc_pin`／`cs_pin`，真熒幕仍走 esp_lcd；直驅的 cmd phase／多 device 未做且明講（見 pixel-i80-pin-schema.md §8.4、status §7.254） | lead（AI） |
| 2026-11-26 | **我們自己的 I80 驅動完整 LCD 化**：`nc_i80_drv_submit_cmd()`（cmd phase＋param phase）、`cmd_bits`、DC 四段電平、CS assert／de-assert；`wr`／`dc`／`cs` **全部可選**（唔填 -1 唔影響 LED），唔會像 esp_lcd 缺一就整條 lane 唔建立。LED 快路徑加 phase 形狀快取：enc_us 209→186、tx_us 38→32，50 fps／drops=0。面板未上板（冇硬件）。status §7.255 | lead（AI） |
| 2026-11-26 | **跑分全面重跑＋出圖**：`modules/lab/bench_lab/`（`bench_rerun.py` 抽 0xF071×10／0xF06B×3 mode／status，`draw_bench.py` 用 Pillow 畫圖，唔需要 matplotlib）。現況：fw `a7aad43`、50.0 fps、drops=0、一幀 CPU 256 µs（1.3%）、線路 1.84 ms（9.2%）、idle 89.5%；圖 [`bench-2026-11-26.png`](docs/assets/bench-2026-11-26.png)，完整記錄 status §7.258 | lead（AI） |
| 2026-11-26 | **狀態格式統一 [`NCSTATE`](docs/03_notes/state-storage-format.md)**：唯一狀態格式（header 26 B＋自描述 record type/key/len/value）＋pixel 例外 `.layout`（magic `NCLAYOUT`）；新增 host test `stateBlob_test`（round-trip、CRC、未知 type 跳過），host test 21→22 支 | lead（AI） |
| 2026-11-26 | **統一狀態系統（NCSTATE）整理＋總結**：`state.ncst`（唯一狀態格式、自描述、sparse、src_hash／CRC、`.bak`）、RAM store＋對拍 self-heal、render LED 由 state 讀值、生成期 activation const 表、FAT config hash 比對、開機量測（cfg 30.1 ms／state hit 8.2 ms／寫檔 762 ms→值一樣唔寫）；總結見 [`state-system.md`](docs/03_notes/state-system.md) | lead（AI） |
| 2026-11-26 | **schema registry（一個位置讀寫 schema）**：`schema/state-keys.json` v2（units＋type／min／max／enum／max_len）→ 生成器出 `nc_state_keys.h`／`nc_state_schema_data.[ch]`；新增 `nc_state_schema`（查表／驗證）／`nc_state_api`（get／set，取代 `nc_state_read`）；boot 對 schema 驗 records（`status cfg.schema.bad`）；host test 25 支。實測 `schema {ver:2,crc:4062868727,keys:25,units:4,bad:0}`。同一日撞到「舊 sdkconfig → main stack 3,072 → 爆棧唔開機」，排查表加一行 | lead（AI） |
| 2026-11-26 | **config 行為可視化＋中央示範設定**：新增 `tools/config_diagram.py` → `docs/00_pm/config-layers.svg`（三來源→B02→cfg→消費者→state 快取→三種改法）／`schema-registry.svg`（一個 JSON→生成表／API，讀 schema 生成）；新增 `docs/02_guides/config-schema.md`（key 一覽由 `gen_state_keys.py --doc` 生成、`--check` 驗同步）；新增 `ports/presets/s3-generic-{psram,nopsram}/`＋`tools/preset_check.py`（JSON／schema 範圍／四層四任務，run_all 開頭跑） | lead（AI） |
| 2026-11-26 | **Windows 主機的 bash 陷阱**：`make.py`／`doctor` 用 `bash -c` 傳 `C:\…` 路徑，Git Bash 同 WSL bash 都會失敗（doctor 的 board check 會假報 FAIL）。§0.5 新增一節講點判斷、建置改在 WSL 內跑（`bash -lc 'cd /mnt/c/… && IDF_PATH=/home/user/esp/esp-idf python3 make.py …'`）、OTA／NC4 留在 Windows 側。同時記錄 Matrix-LED-Textkit 全面 JSON 化（見 status §7.253） | lead（AI） |
| 2026-11-27 | **macOS IDF 升 v6.1.1**（v6.0.3 → v6.1.1）：`fetch --tags`＋`checkout`＋**`submodule update`**＋`install.sh esp32s3 esp32p4 esp32c3`；記錄 submodule 陷阱（唔 update 會 `-dirty`）同實測 image 差 **+27,008 B**。§0.5 加「升級／重裝 IDF」段、status §7.289 | lead（AI） |
| 2026-11-27 | **板上 firmware 推齊 6.1.1＋OTA 速度查清**：重建 `fw=787baa5`（+0 B）→ OTA → `status sys fw=787baa5／app=94d81499／rst=3`，四條 pixel 任務 `level=4`。查清 macOS 側 ~6.4 KB/s ＝ **64 B／10 ms**（payload 線性；`--window 4` 冇用 → 唔係往返延遲），係 USB-Serial-JTAG VCP 的主機側排程，唔關 hub／線材／firmware；Windows 同板同線 168–173 KB/s。§0.5／§8.1 三處速度描述改「分主機」，status §7.290 | lead（AI） |
| 2026-11-27 | **state 地基三改＋硬件覆蓋率**：key id u16→u32（8/8/8/8，PIN 48／P4 55 放得落）；`src_hash` 由 JSON bytes 改成**值集** CRC（改註解唔再清回寫值）；hit 只看值（hash 降級診斷）；新增 `nc_state_bind_u32/i32()`（熱路徑直接位址）。上板：舊 blob `mism=2` 自動重建、`bytes 48→50`、兩次開機 `hit=1`。新增 [`hw-coverage.md`](docs/03_notes/hw-coverage.md)：三顆晶片真實資源 vs 380-key 大表（4 個 unit 上限寫錯、S3 ETH rmii 無效、缺 9 類資源 +185 key）。status §7.291 | lead（AI） |
| 2026-11-27 | **狀態系統三合一圖（帶動畫）**：`tools/state_diagram.py` → [`state-flow.svg`](docs/00_pm/state-flow.svg)（緩存 18 KB→1.7 KB 前後對比／開機次序 B02→state→apply_to_cfg→B05→B08／路線圖 S0–S6＋四個不變量）；PNG 截圖 [`state-flow-2026-11-27.png`](docs/assets/state-flow-2026-11-27.png)。status §7.292 | lead（AI） |
| 2026-11-27 | **省 SRAM：只用一次的 768 B 搬 PSRAM＋store 64→96 筆**：`s_recs` 改 `heap_caps_malloc(MALLOC_CAP_SPIRAM)`（無 PSRAM 板 compile-time 回 internal；失敗明示跳過）；`NC_STATE_STORE_MAX` 64→96（Matrix 典型 70 筆）。`nm`：`s_store` 772→1,156 B、`s_recs` 768→4 B → **state 佔 SRAM 2,820→1,160 B（−59%）**；上板 `h_ps` −760 B、`hit=1`／`bad=0`。字典表 900 B 仍在 flash（0 RAM，唔使搬）。status §7.294 | lead（AI） |
| 2026-11-27 | **緩衝位置＋干擾調查**：新增 `tools/buffer_locations.py` → [`buffer-locations.svg`](docs/00_pm/buffer-locations.svg)＋[`buffer-interference.md`](docs/03_notes/buffer-interference.md)；六條干擾路徑（PSRAM 帶寬／internal／DMA／flash cache／鎖／量測自身）同統計規矩（記 where＋同場模組、一次量一個子系統）。status §7.303 | lead（AI） |
| 2026-11-27 | **arena 0 模組 = 0 B**：`nc_mod_arena_bytes()` count==0 → 0；declare 唔宣告；`task_ncm_start` 明示「冇模組唔啟動」。tests 映像 plan 5→4 項、psram 35,383→2,615 B。（32 KB 係 PSRAM，唔係 SRAM。）status §7.302 | lead（AI） |
| 2026-11-27 | **查清 usb.rx／usb0.rx**：同一塊 region 被 USJ parser 用 link 名再包一次（plan→`nc_buf_at`、`create_in`→`nc_buf_at` 同指標），唔係兩份記憶體、亦唔係 P4 多介面預留。加 `nc_buf_find_region()` 去重 → `nc_buf` 5 條 12,023 B 變 **4 條 7,895 B**（＝plan bytes）；動態實際佔 5.2%。status §7.301、buffers.md §12.4 | lead（AI） |
| 2026-11-27 | **緩衝地圖＋調查**：`tools/buffer_diagram.py` → [`buffer-map.svg`](docs/00_pm/buffer-map.svg)；實測靜態 143,559 B（92.3%）／plan 7,895 B／額外 usb0.rx 4,128 B／flash 字典 12,404 B。四個發現：`usb.rx` 與 `usb0.rx` 各 4,128（疑似重複 parser 環）、`mock.prd` 576 B 仍在 release、arena 已係掃描量、reply0 跟核數。status §7.300 | lead（AI） |
| 2026-11-27 | **模組 arena 由掃描量決定**：`nc_mod_scan_t.bytes`（掃描時累加檔案大小）＋`nc_mod_arena_bytes()` = clamp(合計＋N×1 KB, 32 KB, 512 KB)；`ncm.arena` 唔再無條件 512 KB。tests 映像實測 32,768 B（原 524,288 B，省 480 KB PSRAM）。status §7.299 | lead（AI） |
| 2026-11-27 | **靜態／動態緩衝分界**：`status mem` 加 `static:{bss,data}`（linker symbol 實量）；查清 plan 一直是「宣告→加總→每 class 一次 carve」的動態層（SuperMini：static bss 104,272＋data 39,287 B；plan int 5,280／psram 2,615；buf 12,023 B）。分界規則寫入 `buffers.md` §12。status §7.298 | lead（AI） |
| 2026-11-27 | **task 移出字典（用家指正）**：任務管理器會熱插拔（`.nct`）、效果器（`.nce`）同類——靜態 index 一插就錯位，字典一定失效。移除 task unit（60 key）→ **286 key／16 unit**、image −5,264 B；新增動態 key（`key = 0xF0<<24｜hash24(name)`、`nc_state_dyn_*`、prune 保留 0xF0 域）。設計見 [`state-dynamic-keys.md`](docs/03_notes/state-dynamic-keys.md)，status §7.297 | lead（AI） |
| 2026-11-27 | **S2–S6 落地**：`nc_state_apply_to_cfg()`（B05 前套 override，render 手寫讀取刪走）；`nc_state_commit()`＋`STATUS_SET {"state"}` persist；**開機語義修正**（src_hash 同 → state 贏、唔同 → JSON 贏，否則回寫值一 reboot 就冇）；activation mask（未啟動→`not_active`，inactive=22）；大表 +185 key（rmt/pcnt/adc/twai/mcpwm/parlio/lcd/touch/cam）→ **346 key／17 unit**；`tools/schema_coverage.py`（覆蓋率＋模板）。上板：set 25 persist → reboot 仍然 25、LED→not_active。status §7.296 | lead（AI） |
| 2026-11-27 | **字典覆蓋剩餘配置＋class（value／struct）**：新增 unit net（3）／link（64）／route（8）／task（60）＋`sys.cID`（value）；schema **25→161 key、4→8 unit**；字典表 900→**5,796 B**（仍 `.flash.rodata`、0 SRAM），value/struct＝26/135，store 不變（struct 唔入）。image +13,120 B；`preset_check` 容許數值 key 空字串（`cID:""`＝由 MAC 推導）。status §7.295 | lead（AI） |
| 2026-11-27 | **儲存格式清點＋狀態預算工具**：新增 `docs/03_notes/state-storage-budget.md`（生成）＋`tools/state_budget.py`（由 schema 計 NCSTATE；26 個 value key＝**174–209 B**，典型 **187 B**；假設 286 key 全 value 會 1,981 B／store 3,436 B 超過 96 格）；`state-storage-format.md` 加 §1.5 全專案格式一覽（6 款 config JSON＋NCSTATE／NCLAYOUT／.nct／.bin 分工）；`run_all.sh` 加預算文件過期閘門 | lead（AI） |
| 2026-11-28 | **cache 根升至 `/data/cache`**：pixel cache 全部在 /data/cache；舊 /data/pixel/cache migration 清空；config/state 可共用；真機 cache4/4、names.ncc5,244B。 |
| 2026-11-28 | **cache 自我描述**：`.ncc` 只是外層；內部 magic `NCNAMES\0`／`NCLAYOUT`＋version/key/CRC；loader 驗 magic/version/key/長度/CRC，錯 type 安全重建；storage doc 加 header 表。 |
| 2026-11-28 | **cache 全部集中 `/pixel/cache`**：runtime names.ncc＋<key>.ncc；bench_layout.ncc 亦搬入；舊 names.ncd/*.layout 已清；.part/.tmp/.bak 非 cache、留目標旁。 |
| 2026-11-28 | **cache 副檔名統一 `.ncc`**：names.ncd＋<key>.layout → names.ncc＋<key>.ncc；header magic 分辨；cleanup/trim skip names；舊檔 migration；文件 docs/03_notes/pixel-storage-layout.md。16IO cache4/4、names.ncc 5,244B、刪 names→重建清4 cache；host全綠、18/18 build。status §7.335 | lead（AI） |
| 2026-11-28 | **name dictionary 最終驗證 PASS**：18/18 build、host全綠、board 0err/22warn；names.ncd 5,244B/369名；prebuild4/4/26ms；frame19.99ms/50fps、pair3.12、apply2.35、encode9.39、PSRAM1.82MB；刪names→清舊cache→重建；54B中文名完整。status §7.334 | lead（AI） |
| 2026-11-28 | **name dictionary Phase2/3 PASS**：asset/map/group/mode/entry/show 全用 uint32 name_id；names.ncd 5,244B／369名；手動刪→重建清舊cache；名長54B中文完整（無24B cap）；reload cache4/4/26ms、frame20.01ms/50fps、pair3.04、apply2.27、PSRAM1.82MB；18/18 build、host tests全綠。status §7.333 | lead（AI） |
| 2026-11-28 | **name dictionary Phase1**：新增 nc_px_name_dict（UTF-8→id、hash lookup、intern/intern_id 同id不同名覆蓋、atomic save/load CRC、缺失重建）；nameDict_test 全 PASS、加入 run_all；16IO build OK。尚未接入 struct；Phase2 改 name_id＋cache。status §7.332 | lead（AI） |
| 2026-11-28 | **UTF-8＋結構改寬重測**：name/JSON raw UTF-8＋`\u` 解碼；cap 截斷 UTF-8 boundary trim（24B=7中文，8字乾淨截7）；pxAsset UTF-8 tests pass；asset42→44B、map/mode host不變、MCU估算mode+4/asset+2；16IO +76B、1000 modes +6KB、65k +0.4MB；重測frame20.00ms/50fps、pair3.11、apply2.34、PSRAM1.81MB、FAT648KiB。status §7.331 | lead（AI） |
| 2026-11-28 | **全會話驗收 PASS**：18/18 project build、host/gates 全綠；board.py 0 errors/22 warnings；selftest 18/21（3 個專案環境預期）；真機 cfg29.8ms/state9.8ms/NCSTATE hit/19筆139B/schema286、pixel frame20.59ms/50fps、cache4/4、FAT648KiB、PSRAM1.8MB。修正 uint8 溢位/id截斷/2-byte mode id/seg_off/cache pre-clean。報告 acceptance-2026-11-28.md、status §7.330 | lead（AI） |
| 2026-11-28 | **全面驗收 PASS**：動態表 uint8 溢位、id 截斷、mode id 1-byte、seg_off uint16、cache pre-clean 5 個隱藏問題已修；build matrix/Host/preset gates 全綠；16IO frame20.59ms/50fps、apply2.26、encode9.96、cache present4/built0/26ms、swap188us、FAT free648KiB、PSRAM free1.8MB。報告 docs/00_pm/acceptance-2026-11-28.md、status §7.329 | lead（AI） |
| 2026-11-28 | **清 cache 魔法數字**：單張32KB/總量128KB預設0不限；移除 payload 1MB clamp/上限，改實際檔案大小驗證；legacy `NC_PX_MODE_ENTRY_MAX`→`NC_PX_LEGACY_JOB_MAX`、`NC_PX_LAYOUT_ASSET_MAX`→`NC_PX_BENCH_ASSET_MAX`（只show/bench）；production 動態。build/host tests 綠、present4/built0/28ms、50fps。status §7.328 | lead（AI） |
| 2026-11-28 | **單張 cache 上限可調**：新增 `NETCORE_PIXEL_LAYOUT_CACHE_FILE_KB` 預設0（不限），舊32KB只是效能政策非格式；真正上限只剩 payload1MB＋FAT free。16IO present4/built0/28ms、50fps。status §7.327 | lead（AI） |
| 2026-11-28 | **FAT cache 預設不限**：`NETCORE_PIXEL_LAYOUT_CACHE_KB` 預設0（16IO明寫0）；cache 係 FAT/flash 檔案，唔關 PSRAM/SRAM；舊 key cleanup 防累積；單張32KB仍係效能門檻。真機 present4/built0/28ms、FAT free648KiB、50fps。status §7.326 | lead（AI） |
| 2026-11-28 | **cache 政策釐清＋舊 key 清理**：32 KB（單張）／128 KB（總量）係可調政策，唔係格式上限；cache 公式白話化。prebuild 全部 mode 時收集有效 key，`cache_cleanup_stale()` 刪舊 `.layout`（effects/map/mode 一改 key 變就清）；真機 deadbeef.layout reload 後 exists=0，有效 cache present4/built0。status §7.325 | lead（AI） |
| 2026-11-28 | **啟動預建全部 mode**：`NETCORE_PIXEL_LAYOUT_PREBUILD_MAX` 預設 0=全部，16IO 明寫0；reload 後亦預建全部。fs_format 首開 built3/present1/1238ms；第二次開機 present4/built0/25ms；next hit5.8ms、swap206us。runtime 不再 build（除非 cache 超128KB被LRU或layout>32KB）。status §7.324 | lead（AI） |
| 2026-11-28 | **全 PSRAM 定案**：`NETCORE_PIXEL_HOT_SRAM_KB` 預設 0、16IO 明寫 0；pixel 全部資料 PSRAM，internal 不再為 pixel 容量負責。16IO 全 PSRAM 實測：pair3.08ms／apply2.33ms／encode9.41ms／frame19.97ms／50fps；cache hit swap193us。9600 單lane 288ms；16×600 並行估算 line18ms＋CPU14.8ms<20ms。極限圖 artifacts/pixel-final-timing.png。status §7.323 | lead（AI） |
| 2026-11-28 | **NCLAYOUT hash/cache 修正＋SRAM 預測**：prefetch/prebuild key 錯用 active assets_hash（改用 next/tmp）；next build 後冇 save cache（已補）。實測 cache_b=7,456B、FAT讀~2ms、flatify631µs、cache hit~2.6ms、預熱swap817µs；next第一次23.9ms、cache hit6.85ms。free_int148K、budget64K：16IO flat24K可放2張、9600 57.6K放1張。status §7.322 | lead（AI） |
| 2026-11-28 | **熱／冷分層**：Kconfig `NETCORE_PIXEL_HOT_SRAM_KB=64`＋`hot_flat_place()` 只把 active mode 6 B flat 放 internal（budget=min(Kconfig, free_int−48KB)，失敗 fallback PSRAM）；其他全部 PSRAM。A/B 4096px internal716–726µs vs PSRAM1787–1853；9600px 2439 vs4443；16IO apply 2009→1519µs，50fps。舊 719 vs3070 係不同 mode/條件；格式更新不影響 flat 熱路徑。status §7.320 | lead（AI） |
| 2026-11-28 | **program 段數動態**：asset `seg[16]`→全域 segment pool＋`seg_off`；`nc_px_prog_t.seg` 改 pointer（compile alloc／free）；NCLAYOUT ver2 variable-length segments；layout/show plan 釋放；map/mode id uint8→uint16；移除 `SCAN_FILE_MAX` 256KB；名稱仍 24／檔名64固定 char array。host tests 綠、16IO 50fps。status §7.319 | lead（AI） |
| 2026-11-28 | **拆掉 pixel 8/16/16/16 硬上限**：map/mode 表改 `{n,cap,item*}` 動態（掃到幾多配幾多，OOM 才停）；目錄 `.json` 檔名 array 動態（原本 32）；show list 改 dynamic realloc；paint prebuild 候選按 modes->n malloc。mode entries/effects/groups/sels 本來已動態。剩：program 16 段（asset/prog inline array，待 refactor）、map/mode id uint8 0–255。16IO build＋host tests 綠。status §7.318 | lead（AI） |
| 2026-11-28 | **NCLAYOUT 快取上限**：確認 max 8 maps／16 modes、每個 mode 一個 `.layout`（非 Cartesian）；原本開機預建全部、無 eviction（最壞 16×32KB≈512KB、16×build 39–137ms）。加 Kconfig `CACHE_KB=128`（mtime LRU 刪最舊）＋`PREBUILD_MAX=4`（其餘切 mode 才建）；16IO 實測 prebuild present4/built0/35ms、50fps。pixdiag 加 cache 欄位會撞 decode task 細 stack（已回退，改 log）。status §7.317 | lead（AI） |
| 2026-11-28 | **16IO 測試內容擴充**：28 effects 覆蓋 6 種 program type；4 modes（grid4 預設／test 全 type／grid16／sync），map groups 16/64/256；`0xF06D` 切 mode。show_upload check 9 檔 OK、已 reload、50 fps。group 是線性 chain 分段，唔係 2D 幾何格。status §7.315 | lead（AI） |
| 2026-11-28 | **修正單通道 write 殘留**：`nc_px_layout` 的 `write=r/g/b/w` 只寫自己通道，環格重用令上一幀 RGB 殘留 → 切色後仍然白／綠閃。保留配對層通道可組合語義（pxLayout/pxShow tests 驗 R 來自 job0、G 來自 job1）；paint 用 `nc_px_layout_needs_clear()` 按需要清 canvas：單通道 write／未覆蓋全部 px 才清，全 rgb/rgbw full coverage 唔清。16IO 實測 clear 0.76 ms、pair 3.12 ms、enc 9.49 ms、~49 fps；clear 係正確性必要成本，唔清 DMA、只清環格。status §7.314 | lead（AI） |
| 2026-11-28 | **16 IO × 16×16 功能測試 project**：`S3/ESP32-S3-Generic-16IO`＋同名 project；16 條 I80 直驅 lane、每條 256 px、`LED_WS2812.list` 16 線；pixel 16 group／16 個不同 effect（4 個長 end_Time 8,192–32,768 幀、play_loop=-1、低亮度）。Build 772.2 KB、show_upload --check 4 檔全 OK、board check 0 error。已改 Zero 可用 16 腳（1,2,4..15,21,38）並 **OTA 上 Zero 成功**：act.match=1、四個 pixel task running、plan PSRAM 51,959 B；未有 16 條實體燈鏈所以視覺未驗。status §7.312 | lead（AI） |
| 2026-11-28 | **LED_WS2812 每線獨立內容＋16×600 極限 benchmark**：frame=Σpx、DMA=maxpx；`pack_bus_seg` 逐線 offset／active mask；`pack_bus_seg_mask`＋DMA 槽預填（只寫中間 mask）；fast16 一次砌 3×64-bit lane word。host 402 checks；16×600 獨立 **10.37 ms**（舊同內容 6.45 ms；初版 19.44，32-bit/load、O3、unroll 皆冇幫助）。仍 <20ms 預算；舊 broadcast 測試全部保留。status §7.311 | lead（AI） |
| 2026-11-28 | **LED_WS2812 系列正式落地（只改設定定義）**：driver.json `LED_WS2812.list[]` 每 item 一條線（`bus.index`=線號、`px`、`order`、`d_stay`；冇 timing/format/backend/lanes）；`ncportgen`／runtime parser 都轉成 legacy `nc_led_cfg_t` 餵現有 I80 16-line driver，driver 零改動。schema `LED_CLK/BIT_CELLS` min 0=driver 預設。新 pair（754.0／748.1 KB）＋presets 已遷移；Zero 實測新格式 `hit=1`、`bytes=137`、`schema.bad=0`。status §7.310 | lead（AI） |
| 2026-11-28 | **兩個中央示範「監察 pair」**：新增 `ports/hardware/S3/ESP32-S3-Generic-{PSRAM,NoPSRAM}`＋同名 project（完整 6 檔、可 build／OTA／status），由 preset 作 runtime 真相；`tools/sync_preset_pairs.py --check` 擋 project 只更新一部分（run_all 閘門）。建置：PSRAM 752.4 KB、NoPSRAM 746.6 KB，`board.py check` 0 error；sync_hardware／driver 全部 OK。 | lead（AI） |
| 2026-11-28 | **state store 改開機掃描→動態配置**（用家要求、呼應 §7.298）：`nc_state_store_t` 由固定 96 格（1,156 B）改成 pointer＋cap（8 B），B02 掃 records／舊 blob 筆數＋8 reserve 後 `heap_caps_malloc(INTERNAL)` 一次；`status cfg.state.cap` 可見。Zero 實測 static bss **104,208→103,056 B（−1,152）**、heap +324 B（cap 27），淨 +~808 B；state 19 筆／140 B、`hit=1` 不變；host 25/25。status §7.308 | lead（AI） |
| 2026-11-28 | **遮罩機制前後拆解**：class 遮罩（286→26 value key）令 store 由 3,432 B→1,156 B（實際 228 B／全開 312 B）、blob 1,981→140／184 B；activation mask 只省 record／blob（固定 array 不變）；真正 SRAM 下降係 entry 32→12（−1,280）＋s_recs 搬 PSRAM（−764）＋96 格（+384）＝ 2,820→1,160 B。對比舊 JSON 模式最終仍 +2,640 B（§7.305）。status §7.307 | lead（AI） |
| 2026-11-28 | **狀態前後對比工具＋真機實測**：新增 `tools/state_dump.py`（解 NCSTATE、逐 key 對 JSON 標 同／OVERRIDE／衍生、列未入 blob 的 key）＋`nc4_file.py get`（FILE_READ 下載）。Zero 實測：原狀 19 筆／140 B、全部同 JSON；`STATUS_SET state{key:2,value:25,persist:1}`→reboot：state 25 vs JSON 20（OVERRIDE、`cmp_ok=0`、JSON sha 不變、src_hash 不變、blob_crc 變、size 仍 140 B）；還原 20 後 blob CRC 同原狀完全一樣。status §7.306 | lead（AI） |
| 2026-11-28 | **A/B 實測「舊 JSON vs NCSTATE」**：同板同 IDF 6.1.1 各建一次（舊 `bd70185` vs HEAD）→ **+2,640 B SRAM（bss）／+42,640 B flash**；SRAM＝s_store 1,156＋dirty 384＋crc 表 1,024＋雜項；flash＝state code ~10 KB＋schema 字典 29,735（keys 10,296＋字串 18,071）。FAT JSON 11,872 B 仍在＋state.ncst 140–184 B；cJSON 暫態一樣（hit 仍 parse）；現階段未省 RAM，未來 skip parse／store 取代 cfg 才省（−3.5 KB SRAM、−20–35 KB 暫態）。**更正**舊文件「flash 字典 12,404 B」漏字串；buffer 圖／note 已改。status §7.305 | lead（AI） |
| 2026-11-27 | **真機驗證 6.1.1 ＋ NCSTATE 預算**：Zero 用 IDF **v6.1.1** 建置（759.7 KB）＋ OTA（777,904 B／5.2 s＝145.9 KB/s）→ `idf=v6.1.1`、`fw=1d75fea-dirty`、`app=263862e7`；`fs_format` 重新 seed 後 state **19 筆／140 B**、`hit=1`；把 hardware SPI 開齊後 **26 筆／184 B**、`inactive=0`——同 `tools/state_budget.py` 公式完全一致。新增 `tools/nc4_file.py put/delete`（NC4 FILE 協定）做真機上傳。status §7.304 | lead（AI） |
| 2026-11-27 | **driver.json 微調指南＋中央示範「最新狀態」機制**：新增 `docs/02_guides/driver-config.md`（3 個位置／權威、LED 10 key、schema 與 parser 範圍差異、1／2 lane／SPI／mock 範例、驗證）；`tools/preset_check.py` 加 `--status／--write-status／--check-status` 生成 `ports/presets/STATUS.md`（檔案齊全、schema 覆蓋率、driver LED 實際值、兩版差異），`run_all.sh` 驗冇過期。修正「config 四個檔」舊講法（實際 6 個）、preset README 的 flat6 政策（PSRAM）。 | lead（AI） |
| 2026-11-27 | **state 只存數值（entry 32→12 B）**：`LED_FMT` 由 `str` 改 `enum`（名字留字典）；`nc_state_ent_t` 去掉 `bytes[16]`、`u/i` 改 union → 12 B；BYTES 明示拒絕；新增 `nc_state_enum_id()`、`get_str/set_str` 退場。`nm` 量到 `s_store` **2,052→772 B**（−1,280 B RAM）、image +32 B；host 25/25、上板 `hit=1`／`bad=0`。Matrix 典型 70 筆 → 840 B，S4 要把上限提到 96 筆（1,156 B）。status §7.293 | lead（AI） |
| 2026-11-28 | **拆出插件工具 `sw/plugin`**：`nc_ncd`／`nc_meta`／WAMR 引擎由 `host/ncm` 搬入，新 `nc_plugin.c` 做 backend 註冊／暫停閘／四個動詞（`set_arena`／`set_backend`／`open`／`step`／`close`）；插件把手係 opaque `nc_plugin_t`，引擎唔再識 `nc_mod_t`、唔再 include `ota_action`（最後一條反向依賴消失）。`nc_mod.c` 只剩政策（掃描／arena／live／預算／attach）。順手修好 `--tests` 映像：`nc_test_action.c` 的 `0xF064` 仍在用 `asset.seg[]`（已改 `nc_px_asset_seg_add()`）。驗證：host 26/26、tests build ✔、release build 799,680 B；未上板。 | lead（AI） |
| 2026-11-30 | **SD bench 搬 lab＋新 `driver/drv_sd`**：卡 registry／raw sector／`__wrap_sdmmc_*` 計數（`--wrap` flag 同 wrapper 同一個 component、同一個 `NC_ENABLE_TESTS` gate）；`main.c` 刪 SD bench block（551 行；0xF012–0xF019 表）＋64 KB 緩衝；handlers 住 lab test_action；順手修 N16R8 tests 的 PXBENCH link gate 同 WebMaster FILE_MKDIR 0x200C 同步。host 30/30、pytest 295 過 1 skip、lab_gate OK；SuperMini-16lane／N16R8 tests＋release 建置綠；上板 8 條指令註冊正常；真 SD 卡資料路徑未驗（本機冇卡座）。status §7.459 | lead（AI） |
| 2026-11-29 | **新測試板 `ESP32-S3-Control-Panel-F` 落地＋真 SD 卡首測**：由舊專案 `mp_Net-Core/ports/S3/ESP32-S3-Control_Panel_F` 搬 ports/hardware＋project（S3 16 MB／8 MB octal PSRAM、microSD 4-bit 40 MHz、TFT/encoder/I2C 腳位只記錄）；新增 `tools/sd_bench.py`。第一次用真卡跑 0xF012–0xF019：**raw 讀 15,977 KB/s（舊專案驗收 ≥5 MB/s → 3.2× PASS）**、FAT 讀 14,296、FAT 寫 7,806、raw 寫 8,962 KB/s、每 call ~59 sector；`/sd/bench.bin` 2 MB 全 0x5A，裝置 SHA-256 與 host 一致。FAT 寫比 §7.16 慢 25%（未歸因，疑卡／板；raw 讀持平）。上板撞到三件事並修：USJ flash 後停 download mode（用 watchdog-reset）、tests 映像 64 KB internal DMA 配唔到（lab 改 B07 預約）、cfg loader `apply_pin/apply_pwm/apply_uart` list append bug（PIN 第一次 enable 就 12 條 claim；cfgstruct 加回歸）。status §7.460 | lead（AI） |
| 2026-11-29 | **SD 吞吐回歸調查＋修正（−25% → −3～6%）**：追到三個原因——(1) 卡被 `f_mkfs` 預設格式化做 **32 KB cluster**（基準 64 KB）令 FATFS 每 2 MB 寫入由 83 calls 變 139、FAT 寫 −25%；(2) **data area 未 4 KB 對齊**，64 KB cluster 寫跨卡頁 → RMW，加 `MKFS_PARM.align=8` 後 +7～9%；(3) 量測協議：microSD 對 dirty／未 TRIM block 寫速差好遠，舊 0xF015 MBR 空隙另有假象（同卡 raw 4 KB：erase 後 2,131、dirty 4,475–8,9xx）。修正＝`0xF016` 預設＝標準準備（自寫 MBR partition 8192＋64 KB cluster＋4 KB data 對齊，獨立 task ＋reboot）、`tools/sd_bench.py prepare/fs/raw`、`run` 加可比性警告。修正後同 §7.16：FAT 覆寫 −3～4.5%、建立 −4.6～6%、讀 −1.4%～0、raw 寫 −1.8%，FAT 讀 sweep／raw 讀 4K-16K 反而 +2～17%；4 KB chunk 寫 −18.5% 係卡硬件（raw 4 KB 上限 2,131 < 基準 2,317）。status §7.461 | lead（AI） |
| 2026-11-30 | **SD「資源搶奪 vs 卡體質」實驗＋診斷工具**：正常只有 9 tasks、prepare+bench 全程 log 0 新行、bench pin core1 冇變快 → 冇資源搶奪；故意 CPU_LOAD（prio 9／80%）令 wr −27%、rd −35%（對照）。卡身份 `0xF05E SD_ID`：SanDisk SD32G、2025-04、CSD 50 MHz（S3 上限 40）、AU 4 MB、discard+FULE；raw 寫 chunk 曲線 4K 2,131／16K 5,359／64K 10,209 KB/s（64K ≈ 基準 10,282）。新增 `0xF05E SD_ID`、`0xF05F CPU_LOAD`（lab）、`0xF012` bench core、`tools/sd_bench.py id／load／bench --core`、`drv_sd nc_drv_sd_id()`。status §7.462 | lead（AI） |
| 2026-11-30 | **全面身體檢查**：效能誠實分佈（median −7～8%、最好 +1.0%，全部 ≤10%）＋逐項歸因（cluster 64KB +14～20%、data 4KB 對齊 +7～9%、fresh-format 協議）；runtime 9 tasks 全部 pinned（core0 7 個、core1 只有 IDLE1+ipc1）、冇 unpinned；修 `/data/cache` 從來冇人建（NCSTATE 寫入失敗）→ boot 由 410 ms 變 149.9 ms；`status rt` 加 core 欄（開 FREERTOS_VTASKLIST_INCLUDE_COREID）；未清：tests 映像 link I80（lab 0xF030）、pixel nce 0.6KB、drv_i80 死代碼、SPI/I2C/ENC enable 冇 driver、ncm on_start E log、config hash 唔一致。status §7.463 | lead（AI） |
| 2026-11-30 | **按用戶指正清 pixel/I80 殘留**：nce 屬 pixel effect 任務 → main 嘅 nce include／status block gated 喺 `CONFIG_NETCORE_PIXEL`（pixel 關：ELF 0 個 `nc_px_*`、status 冇 "nce" key）、status 只讀 pub/px 計數唔 copy payload（保住單 writer／單 reader 契約）；lab `test_ncm_action` 嘅 nce init/publish 同樣 gate。lab 舊 `0xF030 I80_DMA`（用 esp_lcd）移除 → tests 映像 `esp_lcd_*` 符號 0 個（production 用自家 `drv_i80` DIRECT，preset 已開）。仍跨核：nce writer=`ncm` task（core1）→ consumer=`pixel_effect_task`（core0），三個做法待決策（見 §7.464）。另：FAT create 只有 64 KB chunk 一種（sweep 係覆寫）；hardware/wiring config 唔係資源 cache、亦唔關跨核。status §7.464 | lead（AI） |
| 2026-11-30 | **ncm 核心交任務管理器＋0xF043 create sweep**：移除 `NCM_TASK_CORE=1`，ncm loop／module placement 改 `NC_TASK_CORE_ANY`（插件任務核由 tasks.json、effect 跟 ncm task 所在核、manifest core 只提示）；冇模組時 arena=0 唔宣告、on_start NOT_FOUND 喺 tm 降做 W「未啟動：冇工作」。新 lab `0xF043 SD_CREATE_SWEEP`：建檔 4/8/16/32/64 KB chunk = 2,034／3,413／4,912／7,752／9,662 KB/s（32 KB = 64 K 的 80%，甜蜜點）。`.ncc` 只喺 pixel 開啟＋有 mode 時由 paint task 寫、stale 自動刪；I80 舊 0xF030 測試完全捨棄。status §7.465 | lead（AI） |
| 2026-11-30 | **config runtime 生效實測＋status act 分 build/run**：hardware.json 改 `PIN.enable` 1→0，上傳＋reboot（冇 rebuild）→ hwcheck claims 12→6，改回 1 → 12；證明已型別段 enable 改檔案即生效。未型別段（I2C／I2S／ENC／XL9555）寫 enable=1 都唔生效（要加型別＋driver）。`status cfg.act` 加 `run_en/run`（typed cfg 實效）同 `build_en`（build 表對照）；警告文字改正。nce 更正：只有 pixel_effect_task 讀 nce；資料流 effect器→配對(pixel_paint_task)→畫波(pixel_encode_task)→reader(render_task)，之前 writer→reader 講法唔準。status §7.466 | lead（AI） |
| 2026-11-30 | **ncm 常駐分析**：ncm task = 有 live effect 期間的 host／ticker（effect 專用；task 類模組自己 loop、publish_hook=false、唔經 nce）；單一全域 arena／WAMR／s_live。tm 目前**冇 runtime set_core**（核開機定案），所以「隨時搬核」現時唔會發生。若將來要：建議 (A) 臨時 host（effect 單 live，borrow/return 核心）而非 (B) 雙核常駐（需 per-core context、RAM×2）。已加 ncm host core 診斷 log（實際 core／manifest 宣告不符會 W）。status §7.467 | lead（AI） |
| 2026-11-30 | **效果插件改由 pixel_effect_task 控制**：新增 sw/pixel `nc_px_effect_hook`（單 slot）；effect_loop 每圈叫 hook（自己 core）→ ncm `on_start` 註冊 `ncm_effect_tick()`（manifest fps rate-limit 後 `nc_mod_tick()`）；CONTENT 開時 ncm task `nloops=0`（只做載入器，冇常駐 host loop）；CONTENT 關保住舊 ncm loop fallback（本板）。nce publish 同 effect 同 core。驗證：content-off build/flash OK；content-on compile check rc=0（有 hook 符號）。未驗：真機 effect 路徑（要 pixel 板＋.nce 模組）。status §7.468 | lead（AI） |
| 2026-11-30 | **ncm 完整模型：tm 掃 .nct／效果器掃 .nce、之後各自獨立**：nc_mod 加 `nc_mod_scan_tasks()`／`nc_mod_scan_effects()`；post-start（tm）→ `ncm_load_tasks()` 掃 .nct＋merge tasks.json＋`nc_task_attach()`（各自 loop 獨立）；pixel_effect_task loop 前叫 load hook → `ncm_effect_load()` 掃 .nce＋select live，之後每圈 tick hook（rate-limit `nc_mod_tick()`）。CONTENT 開時 ncm 冇常駐 loop（只 API＋開機處理）；CONTENT 關保留舊 fallback。驗證：兩 config build rc=0、content-off flash 開機正常（app 59f4ec1c）。未驗：真機 .nct/.nce（需 pixel 板＋模組檔）。status §7.469 | lead（AI） |
| 2026-11-30 | **最終身體檢查（對設計理念逐條審計）**：修 7 項——status rt affinity 映射（tskNO_AFFINITY→-1）、hw_gpio 去掉硬編 core0（CORE_ANY）、未型別 hardware 段 enable=1 加大聲 W、移除 port driver.json stale USB＋重生 project mirrors（board 0 warn、sync 0 drift、cfg.act.match=1）、build warnings 0、stale 註解、覆核前輪（nce/I80/ncm/config）。待決 8 項：pixel pipeline 默認 core 寫死、SYSTEM task 不可 config、nc_mod 無鎖、ncm 單 arena、沒模組仍宣告、dead component 編譯（不入 ELF）、status tasks block_too_big、真機 plugin 流程未驗。driver 層純淨 0、release 0 lab symbols（712,912 B）、host/board/sync/preset/build gates 全綠。status §7.470 | lead（AI） |
| 2026-11-30 | **測試環境就緒（一線半雙工 bridge／按 ADDR OTA／3 板 FPS 長跑；未上板）**：`links[].echo` 回音抑制（opt-in；指紋＝長度＋尾 4 B CRC，parser 在轉寄／ADDR 過濾前丟棄；`status net.links.echo_drop`）；`tools/ota.py --addr`；新 lab `modules/lab/onewire_ota_lab`（IO1=TX／IO2=RX、Master 轉寄＋按 ADDR 做 Slave OTA）與 `modules/lab/fps_sync_lab`（0xF081 多板長跑、missing steps／ppm／相位）。host 30/30、兩個 image build 綠（709,888 B／803,632 B，`--fresh`）。status §7.472 | lead（AI） |
| 2026-11-30 | **真機首跑（Master）＋兩個 firmware bug**：USJ PULL 每 10 ms 只讀 64 B（`last_data_us` 喺 `for(;;)` 內宣告，1 ms 快速輪詢失效）→ OTA 6.0→50.8 KB/s（8.5×，`95dcebf`）；持續資料令 IDLE0 餓死 → task WDT（`rst=6`，backtrace `nc4_bus_task_entry`）→ busy 分支每 256 輪 `vTaskDelay(1)`（`2886e5b`）。另修 lab 的 FILE store-relative 路徑（`/config`，寫 `/data/config` 會落 `/data/data/config`，`9dbd869`）。上板：cid 0x0001、uart0 IO1/IO2 921600、4 KB 轉寄 +4,115 B/0 drop、OTA 54.8 KB/s（經 master 配置）、回音量測 0。**未有 Slave**。status §7.473 | lead（AI） |
| 2026-11-30 | **按用家指定改用 mp schema 既有指令**：加 `0x3101–0x3106` MODE_LIST／GET／SET／STOP（payload 跟 `mp_Net-Core/slave/schema/pixel.json`；MODE_SET 有 `start_delay_ms`，三機同步起播；**冇開新指令**；brightness≠255 明示未支援）；新 lab `flash3.py`（三塊板：派角色→先配置後 OTA→按 cID 驗證）。產物 `f08dbdf`：bridge 709,824 B、16lane 805,344 B；Master 已上 `f08dbdf`。未上板：MODE_*。status §7.474 | lead（AI） |
| 2026-11-30 | **UART 內部 loopback 驗證（未有 Slave）**：`hardware.json` `UART.list[].loopback`（`uart_set_loop_back`，預設 0）模擬「自己 TX 回自己 RX」，一次過驗 RX／parser／轉寄／回音抑制。真機：自己位址 STATUS_GET 只回 **1** 個（無抑制會 2）、`max_dlen/max_ok=42`、`echo_drop=4`、`drops=0`；還原後 RX 0／echo 0。產物 `f13cc82`：plain 710,128 B、16lane 805,648 B。status §7.478 | lead（AI） |
| 2026-11-30 | **pixel pipeline 核心全部交 tasks.json**：effect/paint/encode/render 四個 loop `.core` 改 `NC_TASK_CORE_ANY`（NORMAL task 由 tasks.json affinity 決定；冇 entry = (0,0) 唔跑；tm 自動補模板 `level:-1, affinity:[0,0], prio:3`）；移除已無用 `CONFIG_NETCORE_PIXEL_CORE`（Kconfig＋2 project override）。SYSTEM 輕量檢視：nc4=per-core decoder、net loops=0、ncm CONTENT 開 nloops=0、hw_gpio CORE_ANY。接受/不做：ncm 單 arena 不拆、ncm 冇模組宣告一輪保留、dead core component 不 gate。下一輪：status tasks block_too_big UX、真機 .nct/.nce 流程。意外：Control-Panel-F USJ 消失時誤燒 SuperMini（4MB）→ 已用 SuperMini build 完整 image 恢復；Control-Panel-F 今次未重新連上，最新 firmware runtime 未驗（只有 build+gates）。status §7.471 | lead（AI） |
| 2026-11-30 | **tasks.json 自動模板 prio 跟原本設計**：`append_missing_to_cfg()` 用 `def->loops[0].prio`（effect/paint=5、encode/render=6）；ncm 模組 attach loop 同 cfg 補寫跟 manifest `decl.prio`（fallback 3）。順手修 `nc4_line_net.c` WS unused warnings（CONFIG_HTTPD_WS_SUPPORT guard）→ content-off/on build 0 warnings。兩塊板重新連上：11401=Control-Panel-F（16MB/8MB PSRAM/cid 0x9830，已 flash app 1eb8698e，9 tasks、hw_gpio core=-1、cfg.act match=1）；1401=SuperMini（4MB，已恢復）。host/board/sync/preset gates 全綠。下一輪：status tasks UX、真機 .nct/.nce 流程。status §7.472 | lead（AI） |
| 2026-11-30 | **合併模式（單線半雙工 UART＋板載 RGB LED GPIO48）＋ Windows 連線陷阱**：同一支 16lane 映像，用 runtime `/data/config/{hardware,driver,system,tasks}.json` 把 I80 收窄到 1 條 data=GPIO48（8-bit bus、1 px），bridge 轉寄（UART RX 4224）同 pixel 燈效終於可以**同時**；`owlab.py` 加 `pixel／verify／loopback／modesync`、`nc4_file.py` 加 `--addr`。真機：Master 0x0001＋Slave B 0x0012 合併模式 PASS（四任務／0xF081／I80 1lane/8bit/px1）、loopback PASS、60 s missing +0。另修 **Windows 開 COM port 會 reset 板子**（pyserial 拉 DTR/RTS → USJ reset → boot guard 安全模式，實測 28 次假早崩）：`nc4_demux.open_serial()` 統一 `nc4.py／nc4_file.py／ota.py／owlab.py／fps_sync.py`；host shim `_POSIX_C_SOURCE`、pxEngine golden CRLF 正規化（WSL／Windows 閘門）。總線仍未通（Master RX 0 字、echo 0）→ 等接線。status §7.486 | lead（AI） |
| 2026-11-30 | **第二輪身體檢查（今日 70 個 commit：緩衝／核心分離／數據流）**：2 高 5 中 4 低。★高 **D1**：`nc_mod_scan_t`（`sizeof=11,664`、ELF frame **11,712 B**）今日被放上 stack，而 `ncm.boot` **8 KB**、`pixel_effect_task` **4 KB** → 只要 FAT 有 `.nct`／`.nce` 就必然 overflow（content-on 只做過 compile check、板上冇模組檔所以未爆）。★高 **D2**：WAMR tick（＋instantiate）搬入 4 KB effect stack；舊 ncm loop 8 KB 且註明「4 KB 太貼」。中：**D3** `0x31xx MODE_*` 產品域 handler 住 paint task＋decode 跨核讀寫私有狀態／mode table reload 會 free／`static p[502]` 共用；**D4** `hw_gpio` 改 CORE_ANY＝unpinned（§7.470 判斷係修錯方向）；**D5** pixel 四 loop CORE_ANY 對 NORMAL 任務行為零改變，但 AGENTS §10.1 仍寫死 core；**D6** link 回音表無鎖；**D7** UART TX check-then-write。低：MODE_STOP 借用 fallback、`0x31xx` 未入 commands.md、5 個新 config key 未入 schema、stale 註解／schema 重排。驗證：host 30/30、schema check、content-on release 789.9 KB 0 warnings、tests 1.4 MB 0 warnings（反匯編證據）；**未上板**（1401 打唔開）、當時未改 code（同日已修，見下兩行）。status §7.511 | lead（AI） |
| 2026-11-30 | **D1／D2 修復（身體檢查 §9）**：ncm 掃描表 11,664 B 由 stack／.bss 改成 **PSRAM 動態**（用家定案；`heap_caps_calloc(MALLOC_CAP_SPIRAM)` → internal `W` fallback；同 FILE_SCAN `s_scan` pattern）；B06 長住、`.nct`／`.nce` loader 各自配置＋free；effect stack 曾 4096→8192 做 A/B；量到 peak 2,792 B（hwm 5400＝free）→ **最終回 4096**。證據：tests ELF `ncm_effect_load` 48 B／`ncm_boot` 64 B／`effect_loop` 112 B／`ncm_effect_tick` 64 B（原本 11,712 B），`s_scan` 符號 4 B；release 789.9 KB、tests 1.4 MB、0 warnings、host 30/30。**真機驗證**（SuperMini `usbmodem1401`、idf=v6.1.1）：OTA tests 映像（最終 `app=6fa1a8fb`）＋ `/pixel/effects/plugin_v2_lab.nce` → boot log `掃描表 11660 B @0x3c167868（PSRAM）`；`status ncm` arena=32768／live=plugin_v2_lab／frames 51→72；`status rt` stack 8192 A/B `hwm=5400`（free）→ peak 2,792；最終 4 KB `hwm=1304`（free）、plugin live、冇 overflow；`status mem` ncm.arena 32768 psram；多次 reboot 冇 overflow／panic。未 push。status §7.512 | lead（AI） |
| 2026-11-30 | **mp_Net-Core 權威對照（0x31xx／D3／D8–D11；D4／D5 修正）**：0x31xx 冇新指令；我們 6 條（0x3107/8 未做），唯一「超出 mp 參考實現」＝0x3103/0x3104（schema 有、mp code 冇 handler，mp 文件自相矛盾）；未達 mp：brightness 0–254/255=不改、MODE_STOP action 0/1＋單播 ACK、list count 255、type=0 應拒絕、DEV。mp handler 住 action 層＋gmode（mode_id/seq/start_at）→ D3；stop_mode → D8；mp UART 冇 invert/open_drain/loopback、亦冇 link echo → D10 係我們 extension。D5 修正：核心由 tasks.json（AGENTS §10.1 已改）；D4 正解＝hw_gpio 入 tasks.json（mp 每個 task 都有 default_affinity＋0x1007）。D6/D7 維持（mp 冇對應）。文件：commands.md §1.1.3、audit §9.8。未改 code、未 push。status §7.513 | lead（AI） |
| 2026-11-30 | **線路擁有權定案（D6／D7）**：用家指正——echo 記錄係半雙工物理回音（排隊卡只解決 concurrency）；200 ms 係上層過度發送的 band-aid。定案：一條線一個 owner（task/core）、TX 有界 queue＋明示 backpressure、唔准時間常數／等待；echo 屬 transport（單線由 owner 喺 RX 入口過濾，`parser_dispatch` 唔查）。新 docs/03_notes/link-ownership.md；tx-path-design §9.2／§11；audit D6/D7 更新。未改 code、未 push。status §7.514 | lead（AI） |
| 2026-11-30 | **半雙工協議契約（D6／D7 再修正）**：用家指正——問題係同一／不同核心同時向同一 bus 發送；mutex 只係實作工具，**協議上半雙工除 master 外唔應連續發**。定案：同一時間只一個 transaction（master 發→等 reply／查 status→下一個；slave 只回覆；bridge 等完成）；busy 第二個 send 回 `ESP_ERR_INVALID_STATE`／`err_busy`，半雙工 queue 最多 1 格（唔准 deep queue）；echo 仍屬 transport。200 ms 按用家指示撤銷（`21d681f` 加、`2c9b2df` 已移除，HEAD 冇）。文件：link-ownership §2.5、tx-path §9.2／§11、audit D7。未改 code、未 push。status §7.515 | lead（AI） |
| 2026-11-30 | **修正 §7.515：queue 係允許的實作**：用家澄清——code 可以建排隊卡，令指令一個一個、FIFO、唔混淆地發送；其他問題係用家自己注意 router 唔好寫得亂／成環。定案：wire 一次一幀；有界 queue（4–8；半雙工 1–4）、滿了明示；queue 唔等於 protocol 許可，master 等回覆／router 防環係上層責任；transport 唔加時間常數。文件：link-ownership §2.5／§3／§5／§6、tx-path §9.2／§11、audit D7。未改 code、未 push。status §7.516 | lead（AI） |
| 2026-11-30 | **設計原則：框架自然保護（唔好逐場景 special case）**：用家指正——唔好為 single outstanding 硬編 1 格 echo 表、唔好分開轉寄／回覆路徑；讓框架自然形成保護。定案：所有 TX 經同一條 link TX 路徑、RX 同一入口；owner＋有界 FIFO queue 自然一次一幀；echo 記錄係 TX 路徑副產品（所有 TX）；queue 深度／表大小係參數，協議（等回覆／router 防環）係上層責任；唔用 timer／poll；special case 係 smell。文件：link-ownership §0、audit D6。未改 code、未 push。status §7.517 | lead（AI） |
| 2026-11-30 | **實作 step 1（線路擁有權）**：`nc4_link` echo 線加 per-link mutex（send write+record；is_echo consume；set_echo 建鎖）；新增通用 `nc4_set_rx_filter()`，`parser_dispatch()` 唔再識 echo，main 裝 `link_rx_filter`；UART bus `.send` 改 `uart_link_send_bus` → `nc4_link_send`（回覆＋轉寄同一 TX 路徑，echo 表自然覆蓋）；`drv_uart` free-size 查詢失敗 W＋−1。驗證：host 30/30、release 790.2 KB／tests 1.4 MB 0 warnings；真機 `app=1e2952a2` loopback 轉寄 1 幀 → `links.uart0.frames=2/33 B`、`echo_drop=1`、`bus.uart0.frames=2`，冇重複/panic；已還原 mosfet config。未做 queue/backpressure、router 防環（上層）、回覆 runtime 專項。未 push。status §7.518 | lead（AI） |
| 2026-11-30 | **step 1b：半雙工 TX 鎖非阻塞**：`nc4_link_send()` echo 線 TX 鎖改 `xSemaphoreTake(...,0)`；busy → `drops++`、`last_err=ESP_ERR_INVALID_STATE`、回 `ESP_ERR_INVALID_STATE`（協議上第二個送唔應存在，明示拒絕唔 block decode）。host 30/30、release 790.2 KB／tests 1.4 MB 0 warnings；OTA `app=89e14018` 起返正常。未做 queue/backpressure（step 2）；未 push。status §7.519 | lead（AI） |
| 2026-12-01 | **step 2（echo owner queue）＋per-UART link＋三機同步燈效**：`nc4_link_set_owner()`；echo 線建 2 格 PSRAM queue＋owner TX task，send 只 enqueue，write/echo_record 單核；queue 滿 `ESP_ERR_NO_MEM`；UART bus `send_arg` 用自己的 link 名。同步資產：`effects/sync_effects.json`（id20–26）、`modes/sync_{breath,rainbow,dark}.json`（maxF=50）、registry auto_play。驗證：host 30/30、release 791.2 KB／tests 1.4 MB 0 warnings；app `bd8dd641` log owner core0/TX task queue2；loopback echo_drop=1；master auto_play 3 段每 50 幀（~1 s）已由 nc4_log 證實。三機長跑未完成（slave A boot 問題、slave B 未切配置、ESP-NOW 下 FILE 大檔 err_write_fail/err_busy）；板留 ESP-NOW master/no-UART＋sync 燈效。未 push。status §7.520 | lead（AI） |
| 2026-12-01 | **兩板同步 baseline（各自 USB）**：1 秒 3 段燈效（sync modes maxF=150）已在 11401@0012／1401@5960 驗到；`fps_sync` 每板只送一次 MODE_SET，30 s：n=1251/1252、avg 19999/20000、sd 205/53、overrun 0/0、starved 48/47、missing −1/−2、相對 −800 ppm、MODE elapsed 差 281→415 ms。三機未做（第三板未接、master ESP-NOW 配置未上）。文件 sync-test-2026-12 §7、status §7.522。未 push。 | lead（AI） |
| 2026-12-01 | **兩板 60 秒同步**：11401@0012／1401@5960，各 USB；每板一次 MODE_SET（mode20、delay1000）；結果 n=2751/2752、frames=2675/2647、missing−1/−2、avg=20000/20000、sd=49/67、overrun 0/0、starved 76/105、bad 0/0、ppm +363.6/+727.3、相對−363.6 ppm、MODE elapsed 差 263→411 ms（55 s）。5 分鐘只有 1401 成功（11401 中途斷；n=14501 missing−1 starved524 +69 ppm）。三機未做（第三板未接）。status §7.523。未 push。 | lead（AI） |
| 2026-12-01 | **第三塊板 OTA＋slave A**：1401（MAC 2c:59:60）OTA `bd8dd641`（27.6 s／51.5 KB/s，END 驗證通過），配置 slave-a cid0011、pixel 任務 lv4/loop1、0xF079 sync_breath、0xF081 20000 µs；11401 改 master 0001。ESP-NOW probe 0011 0/5（slave link frames=0）未通。兩板各自 USB 30 s：n=1251/1252、frames=1248/1211、missing−1/−2、avg=19999/19999、sd=195/205、overrun 0/0、starved 3/41、相對−800 ppm、MODE elapsed 差 271→414 ms。只有兩塊 USB 板，第三塊 0x0012 未枚舉。status §7.524。未 push。 | lead（AI） |
| 2026-12-04 | **網絡 RX 緩衝實測（P4 上板）**：managed line 其實配兩份——slot FIFO ＋ parser ring（`max(region, slot×slots)`），預設 TCP 總量 **32,820 B** 而唔係文件寫的 16,410；S3-Matrix 三條 TCP＋UDP= 82,050 B，才是「S3 爆炸」來源。`0xF040` 掃描（P4-ETH、8K 幀、3–5 reps）：預設 4.48–5.12 MB/s／0 掉幀；20.5 KB（region 12,320／4,115×2）3.9 MB/s（−13%）；14 KB 2.8；10 KB 0.9。ring 必須 ≥ max_frame+slot，只做一幀會掉 97%。舊「1 slot 必掉 493/500」係 PULL 時代，PUSH net line 1 slot 零掉幀（慢 ~14%）。順手修好 P4/C3 `--tests` build（WAMR 只給 S3 → 非 S3 stub）＋`make.py --tests-ids`（0xF040 之前被編走）。host 全綠、S3 tests build OK；文件 `net-rx-buffer-2026-12-04.md`、status §7.565 | lead（AI） |
| 2026-12-04 | **追查「為何不是 7 MB/s」**：7.37 係舊 MPY（NC4 fast pack），C 版上限 5.55；C 的 net line 同核做 recv＋decode（`tcp_task` 釘 `ln->core`），MPY 係 RX core1＋decode core0 零複製 → 所以 8 KB 夠用。實測 `us_per_frame≈880 µs`、`kick_us≈245 µs`、4 slots 無提升（5.2–5.4）。今次 Wi-Fi RTT p90 38.9 ms，65 KB window p90 只剩 1.6 MB/s。另外 rawbench 開 4 個 listener 撞 MAX_SOCKETS=10 → 全部 TCP reset（清 NVS＋FAT 頭恢復）；已還原預設 rx。status §7.566 | lead（AI） |
| 2026-12-04 | **重現 9 MB（用家堅持）**：raw-only config（只留 6000）＋rawbench，`raw_tcp_dual.py` 5 次：upload 中位 **10.28**、download **9.72** MB/s（文件 9.221/9.545）；同一刻 NC4 8K **5.73–5.80**。之前同日 raw 8.0／NC4 4.5–5.1 係網絡擁塞（同日差 25%）。網絡好時重跑緩衝：預設 5.82、20.5 KB 4.83、24.6 KB 4.78 → 排序不變。raw 繞過 NC4 緩衝，9 MB 唔證明 rx 可細。status §7.568 | lead（AI） |
| 2026-12-04 | **單雙核量測**：單 stream 由 core0 搬 core1（只改 routes）A/B/A：4,551 → **6,272 kbps（+37.8%）**；再量 core1 6.24／core0 5.03 MB/s。core1 之下 20.5 KB buffer 仍只有 74.4%（需求不變）。雙核雙 stream（6000→core1、6002→core0）aggregate **7.08–7.14 MB/s**，只 +14%；raw 雙 stream 10.28/9.72。建議單 stream 放 core1；buffer 同核心係兩個獨立軸。status §7.570 | lead（AI） |
| 2026-12-04 | **core1 緩衝曲線＋甜蜜點**：core1/8K A/B/A：32.8 KB=100%、24.6 KB=86.2%、20.5 KB=84.1%、14.3 KB=50.9%、49.2 KB=105.2%；4K：16.5 KB=75.5%、10.3 KB=50.7%。跑滿 ~6.2 MB/s 要 32.8 KB；只要 5 MB/s 就 20.5–24.6 KB（省 25–37%），但一定要 core1（core0 同 20.5 KB 只有 3.6）。低過 16 KB 懸崖。status §7.571 | lead（AI） |
| 2026-12-04 | **NC4 上限與緩衝需求（完整表）**：core1、8K、10 reps：2×8,205（32.8 KB）p50 6.27／max 6.46；3×8,205（49.2 KB）6.66／6.77（97%）；4×8,205（65.6 KB）**6.79／6.90（100%）**；5×／6× 回落。效率膝點 32.8 KB（91%）；5 MB/s 只需 24.6 KB；低過 16 KB 懸崖。core0 預設 4.4–5.0；raw 雙 10.28／9.72 → NC4 上限 ≈ raw 67%。status §7.572 | lead（AI） |
| 2026-12-04 | **PSRAM vs SRAM 擺位＋標籤修正**：A/B/A（core1、8K）32.8 KB PSRAM 6,265 vs SRAM 6,294（+0.5%）、24.6 KB −3.9%（噪音）→ **放 PSRAM 冇速度代價**；heap 差額證實 mem=sram 搬 66 KB 去 internal。`mem=auto` 預設已 PSRAM。順手修 `nc4_parser_create_in` 硬寫 NC_BUF_SRAM 的誤導標籤（status 由 S→P，用 esp_ptr_external_ram 判斷）。status §7.573 | lead（AI） |
| 2026-12-04 | **PSRAM 充裕版極限**：core1、8K、10 reps：2×12,288（total 49,152）p50 6.71／max 7.03；4×8,205（65,640）6.62；2×16,384（65,536）6.64；3×16,384（98,304）6.16 回落。A/B/A：48 KB＝65.6 KB 的 99.2%。→ 跑滿 ~7 MB/s 用 **48 KB／line**，唔好超過 ~65 KB。5 MB/s 仍用 24.6 KB。status §7.574 | lead（AI） |
| 2026-12-04 | **三協議最終**：TCP core1＋48 KB（2×12,288 r24,576）~7 MB/s；WS 保持預設 32.8 KB（預設 4.94–5.07，core1/48 KB 反而 4.7–4.8）；UDP 保持 16.4 KB，1 KB/2 ms 零掉（0.31 MB/s）、1 ms 掉 6–9%、8 KB datagram 0 幀（分片失敗）。UDP 8 slots 131 KB 仍掉 → 唔係緩衝問題。status §7.575、note §17 | lead（AI） |
| 2026-12-04 | **最終實測＋PSRAM 位址**：status mem 加 addr；eth_tcp1.rx `0x48007034`、slots `0x4800d080`（PSRAM），uart.rx `0x4ff6…`（internal）→ 真 PSRAM。同一時段 10×500：core0 32.8 KB p50 **4.52**（max 5.04）；core1 48 KB p50 **6.58**（max 6.66），lost=0 → +45.6%。WS 3.86/3.87/5.00；UDP 1 KB 2 ms 1,000/1,000（0.32 MB/s）。status §7.576、note §18 | lead（AI） |
| 2026-12-04 | **ETH／WiFi 分開＋tcp.rx 重複**：config／route 逐條 link 分開（eth_tcp* vs wifi_tcp*），rx 各自配、唔共享（同一 PSRAM heap／decoder；socket bind INADDR_ANY 同 port 未可靠分離）。`enable=0`／缺 route／缺 WiFi 編譯 → 跳過。修 `task_net_declare()` 無條件宣告 legacy `tcp.rx`（16,410 B internal）→ 加 `!nc_net_lines_enabled()`；build OK 但板離線未 flash。status §7.577、note §19 | lead（AI） |
| 2026-12-04 | **新板 Waveshare ESP32-P4-NANO（P4 rev v1.3／16 MB／32 MB／IP101 100M／板載 C6 SDIO）＋有線 vs Wi-Fi 實測**：ETH NC4 5.72–5.90 MB/s（49.2 KB RX 跑滿）、Wi-Fi 2.33 MB/s（14–20 KB RX 已到頂）→ Wi-Fi 慢 ~2.5×、**唔需要照抄 48 KB**；Wi-Fi 慢過 11.3 KB 才崩。出廠 C6 `coprocessor=0.0.0` 會送 2048/5120 B SDIO aggregate，host 3.1.0 staging 1536 會拒收令 Wi-Fi 一送大流量就卡死（連 ETH 控制一齊死）→ `modules/lab/p4_nano_net_lab/patch_hosted_staging.py` 強制 16 KB staging（2×16 KB DMA；heap 274→207 KB）。新 ports/hardware＋project；`board.py check` 0 errors。note `p4-nano-net-2026-12-04.md`、status §7.584 | lead（AI） |
| 2026-12-03 | **RMT 驅動落地＋`drv_spi_led` → `drv_spi`**：`driver/drv_rmt`（通用 TX：`set_bits`／`submit_bytes`／`slot_done`；IDF v6.1.1 的 channel＋encoder API）＋`nc_pixel_backend_rmt.c`（WS2812 應用層：timing→40 MHz tick、reset gap 檢查）＋`hardware.json` `RMT.list[]` 型別化（`gpio`／`mode`／`dma`）＋驗收 project `ESP32-S3-SuperMini-RMT`（1 px、GPIO48）。上板：四任務 running、環 `rmt.prd`、LED 實際呼吸變色；`CONFIG_NETCORE_PIXEL_RMT` +21,008 B。順手修 esp_lcd I80 缺 `nc_i80_drv_underrun` 的 link error、mock 後端改嚴格 FIFO、pxLayout_test 對齊按需 flatify | lead（AI） |
| 2026-12-05 | **S3 緩衝：`nc_hw` 有幾多用幾多＋Wi-Fi runtime 閘；Wi-Fi 成本與 PSRAM 頻寬實測**：`s_res` 32×552 B → 一 owner 一 node（32 B＋2×snap_max）、claim 開機倍增／B08 `nc_hw_freeze()` 收縮；**`.bss` −21,232 B、上板 `h_int` +20,996 B**。net-lines 加 `nc_net_lines_wifi_ready()`（編譯咗 Wi-Fi 但 `enable=0` → 跳過 wifi 線，避免冇 lwIP 就 bind → boot loop；上板 `enable=0` `h_int 190,091` 冇 loop）。Wi-Fi（N16R8 8 MB octal）連線後 `h_int` **101,415–101,687**、NC4 over Wi-Fi TCP RTT p50 **7.54 ms**；三條 Wi-Fi 線緩衝**已在 PSRAM**（82,050 B），縮到 4 KB region 後 buf 94,736→**32,206**、RTT 唔變；`mem:"sram"` 只快 bulk +18%（245 vs 207 fps）。PSRAM 實測 memset 34／read 40／copy 22 MB/s（raw 160）。限制：tests＋Wi-Fi 撞死（ESP-NOW hook，`h_int 8,027`），純流量要再 gate。status §7.585、note `s3-wifi-budget-2026-12-05.md` | lead（AI） |
| 2026-12-05 | **合併後清理：S3 Wi-Fi double-init 修正保留、debug scaffold 移除**：`7cda49f` 帶入 lab ESP-NOW boot 停用（B07 搶先 init WiFi → B10 double-init）、`nc_wifi.c` `s_inited` guard、`esp_wifi_init()` 移到 netif 之前、net lines／Wi-Fi 搬 B10；但同時留低 raw USJ debug 寫入（`wifi_mode_probe`／`jtag_write("B01"…"B11")`／`EVT`），同 NC4 回覆爭同一條 USJ TX → `usb0` 完全冇回覆。清理：移除全部 scaffold、B10 次序還原「線先 carve → Wi-Fi → wifi_ready」、project `sdkconfig.defaults` 只留 `NETCORE_WIFI=y`＋`WIFI_REMOTE_ENABLED=n`（`board.py check` 0 error）。實測：NC4 over USB `status` OK、`h_int 101,551`；NC4 over Wi-Fi 30/30、p50 7.31 ms。另：有人改過 IDF 本體 `Kconfig.remote` default，建議還原。status §7.586 | lead（AI） |
| 2026-12-05 | **Display M1：通用 SPI／QSPI 驅動＋ST7789＋LVGL 首次上板**；`drv_spi` 通用 bus（1/2/4/8 data 自動、cmd／frame 多相位、QSPI opcode）、`drv_tft` panel-agnostic＋ST7789 profile、`display_task`（LVGL 9.6 managed component，NC_DISPLAY gate）、wiring `TFT` 段＋`nc_tft_cfg_t`＋ncportgen／board.py、`status display`、`panel_test`；1.1 MB、0 warning、flush_fail=0、45 s soak 零 panic（§7.587、docs/03_notes/tft-display.md） | lead（AI） |
| 2026-12-06 | **Display M2：JSON UI runtime＋FAT 熱載入＋真機 binfont（設計↔C 正式分離）**：`nc_ui_spec.c`（spec v1→LVGL；bind/checked/value、on_change→具名 action、nav focus、update.every）＋`nc_ui_data.c`（10 key／3 action）；`ui_design/` theme/icons/page/fonts 以 binary EMBED，FAT `/data/ui/page.json` 每秒 mtime 熱載入；`status display.ui`。實測：src=embed→fat reloads=1 errors=0、bss 87,456 B、h_int 123,631、main stack 8192（3,072 爆棧教訓）。status §7.588、docs/02_guides/ui-design.md | lead（AI） |
| 2026-12-06 | **Display R1：面板文件化（descriptor JSON）＋`display_renderer` 統一總線**：`ports/_panels/ST7789.json`（transport／panel 模式／madctl/colmod／regs／init／variants／display）、`tools/panel_check.py`（schema gate）＋`tools/panel_pack.py`（build 打包內嵌）、`display_renderer`（nc_renderer.c／nc_renderer_panel.c／bus_spi.c；descriptor↔backend 交叉核對、FAT `/data/panels/<ID>.json` 覆蓋 fallback）、`display_task` 改用 renderer、移除 `drv_tft`；`panel_test` 24/24、`renderer_test` 50/50（mock backend／HAL 驗 init/window/draw／交叉核對）。實測：src=fat 改 color_format → status `fmt` 1→0；刪檔 reboot 回復 embed；status §7.589、docs/03_notes/tft-display.md | lead（AI） |
| 2026-12-06 | **Display R2：I80 backend 入同一 renderer＋TFT bus_kind config 鏈**：`drv_i80` 加 `tx_param`（cmd 相位、可 0 param）＋install 用 cfg cs/cmd_bits/dc_levels；`bus_i80.c` 分 chunk／RAMWR 前導／同步等 slot_done；`nc_tft_cfg_t.bus_kind`＋wiring `TFT.bus.type` spi/i80＋cfg_load／portgen／board.py；`ST7796.json` I80 descriptor；`panel_check` i80 規則；renderer_test 71/71、新 i80_backend_test 22/22、run_all 35 支。真機 SPI 回歸 draws=6 fail=0；I80 未實機（冇面板）。status §7.591 | lead（AI） |
| 2026-12-06 | **Display P1：LED 式緩衝管線（上板）**：`display_pipeline`——`nc_disp_q` tile 環（SPSC／FIFO／背壓、header 32 B＋payload）、`nc_disp_stage` 效果器契約（fmt／brightness LUT、in-place）、`nc_disp_pipeline` glue；display_task 兩 loop（LVGL 生產／輸出消費），renderer 改 `submit(buffer＋rect＋format)`、唔再轉格式；status `pipe{}`。build 1,404,832 B、host 36 支（dispPipeline 32/32、renderer 72/72、i80 22/22）、真機 draws=12 fail=0 drops=0、動態頁 fps=1。status §7.592 | lead（AI） |
| 2026-12-06 | **Display P2-a：效果器庫建齊**：`nc_disp_stage` 11 個 stage（fmt／brightness／gamma／contrast／gain／posterize／invert／fill／border／overlay／checksum），全部 in-place、尊重 LE/BE、只食 buffer；disp_pipeline_test 32→53 項全 PASS；firmware build +48 B、真機行為不變；下一步 config 揀鏈（TFT.pipeline）。status §7.593 | lead（AI） |
| 2026-12-06 | **Display P2-b：stage 鏈配置化（真機驗）**：`TFT.pipeline{slots,tile_lines,stages[]}` → cfg struct／parser（未知 stage 記 invalid+errors）／display_task.build_stage_chain；FAT `/config/driver.json` 覆蓋＋reboot 即換鏈；status `pipe.lines/stages`。實測 5-stage 鏈（fmt/brightness80/gamma220/contrast110/checksum）slots2/tile16、waits4/drops0、UI errors=0；刪檔回復預設。status §7.594 | lead（AI） |
| 2026-12-06 | **UI 多頁 P2（真機逐頁驗）**：`ui_design/pages/` 9 頁（launcher＋控制面板／Pixel／3 個 lab／ESP-NOW／remote／settings）；`tools/ui_page_pack.py` build 打包內嵌；runtime 多頁（FAT pages/<id>.json → 內嵌 pack、`/ui/start` dev 熱切、`page.enter/back`＋history、validator 支援 action arg）；未接子系統頁老實標「未啟用」＋availability keys。真機：開機 launcher errors=0，逐頁切換 8 頁全部 errors=0、pipe drops=0；ui_spec 9 頁 0 error。status §7.595 | lead（AI） |
| 2026-12-06 | **ENC 旋鈕輸入（真機 init 驗）**：`nc_enc_cfg_t` typed＋`apply_enc`＋portgen／board／hwcheck claims；`drv_enc`（A/B any-edge ISR 4-state 解碼、按鈕 30ms debounce latch）；display_task 映射 focus／confirm／back；`status display.input`；enc_test 11/11、cfgstruct 247/247、run_all 37 支。真機 input.en=1、9 頁 errors=0。status §7.596 | lead（AI） |
| 2026-12-06 | **可調背光＋slider edit（真機驗）**：`TFT.brightness` typed；renderer LEDC PWM（fallback GPIO）；slider widget＋旋鈕 edit（confirm 進出、adjust 改值、on_change 傳值）；`brightness.set`／`disp.brightness`；dev `/ui/action` hook。真機 bright=100→40→100、page.enter/back history 正確、errors=0；renderer_test 78/78。status §7.597 | lead（AI） |
| 2026-12-06 | **Theme/icons 熱載入＋長按 Home（真機驗）**：FAT `/ui/theme.json`／`icons.json` mtime watch→重載＋rebuild page，`ui.reload` 同效；`theme_dark.json` 示範（status `ui.theme`）；`page.home` action＋長按返回鍵 700ms→`nc_ui_home()`；status `input.longs`。真機：traework→dark→traework、errors=0 draws↑；page.enter settings→page.home history 正確。status §7.598 | lead（AI） |
| 2026-12-06 | **字型熱載入（真機驗）**：FAT `/ui/fonts/*.bin`（zh 138KB／icon 8KB）→ 1 秒內重建 binfont＋rebuild page（swap 後 destroy 舊字型）；status `ui.font=zh/icon`。順手修 `page_reset()` 未清 `s_n_action_binds`（多次 rebuild 後 launcher 8 卡爆 24 條綁定 → 8 errors）。實測 embed→fat/fat→embed、errors=0、draws 12→...、重開機按 FAT 有冇檔。status §7.599 | lead（AI） |
| 2026-12-06 | **亮度持久化（真機驗）**：`nc_state` 加 `nc_state_load_one()`；display_task 登記`disp.bright`（NVS display/bright）→ 開機讀回覆蓋 config 預設；`brightness.set` 寫入＋commit；API `nc_display_settings_init/brightness_apply/get`。真機：bright 100→set 40→reboot 仍 40→set 100；errors=0、pwm=1。status §7.600 | lead（AI） |
| 2026-12-06 | **items binding／list widget（真機驗）**：page packer 生成 page meta 表；`nc_ui_data` items providers（`ui.pages` 排除 launcher 按 order／`pixel.modes`）；list widget（自動 nav、每列 item.id 做 action arg）；launcher 改 list 自動生成、pixel_controller 用 modes list；新 dev actions `ui.rotate/ui.confirm/ui.back` 模擬旋鈕。真機：launcher nav=8，confirm→pixel_controller（nav6 history1），back→launcher，rotate2+confirm→pixel_lab_pca，errors=0。status §7.601 | lead（AI） |
| 2026-12-06 | **OSD overlay 圖層（真機驗）**：pipeline 鏈尾固定 overlay stage（alpha0=no-op）；display_task 雙緩衝 320×18 OSD（heap/brightness/fps 三 bar、每秒 redraw＋invalidate）；`osd.toggle` action、`status osd/osd_n`；overlay stage 先計 tile∩layer 交集（唔重疊 no-op）；修 dev action watcher 只靠 mtime/size（同一 action 可連續觸發）。真機：osd 0→1→0、osd_n 5→7、draws 60→96、errors=0；disp_pipeline_test 56/56。status §7.602 | lead（AI） |
| 2026-12-06 | **Light／Dark 主題切換（真機驗）**：dark theme 內嵌（CMake binary）＋`nc_ui_theme_toggle/set`；設定頁「切換主題」button；偏好 nc_state NVS（display/theme）；FAT theme 仍優先；status theme_mode。真機：light→dark（draws 12→24）→reboot 仍 dark→theme.set light；settings nav=3 widgets=9 errors=0。status §7.603 | lead（AI） |
| 2026-12-06 | **OSD 文字＋NVS 偏好（真機驗）**：`lv_layer_top()` 320×18 狀態列（OSD heap/bright/fps，zh ascii）＋pipeline overlay bars；`nc_ui_font_zh()` 暴露；osd 偏好 nc_state NVS（display/osd）開機自動恢復；status osd_text。真機：toggle→osd1 osd_text1 osd_n5 draws60；reboot 自動回復；再 toggle→osd0 osd_text0 errors0。status §7.604 | lead（AI） |
| 2026-12-06 | **設計驅動 OSD（真機驗）**：`ui_design/osd.json`（align/x/y/w/h/bg/fg/prefix/fields/bars/bar_colors）內嵌＋FAT 熱載入；theme token→RGB565；`nc_ui_osd_cfg/gen`；top-layer 文字／overlay bars 跟配置 rebuild；validator＋baseline 收 osd.json。真機 toggle→gen2 h18；上傳 bottom h24 fields=bright,fps→gen3 h24 errors0；刪檔→gen4 h18；osd_n 5→13→20。status §7.605 | lead（AI） |
| 2026-12-06 | **list 動態 provider＋第 10 頁（真機驗）**：items providers 加 `nc4.links`／`nc4.routes`（直接讀 system.json name/kind/enable／in→out）；新頁 `ports`（線路／路由）由兩個 list 組成、project.json 加頁即自動入 launcher（launcher 改滾動 h190）；list widget 加 `scroll`＋focus `lv_obj_scroll_to_view`。真機：pages 10、launcher nav=9；rotate8+confirm→ports（nav=5、widgets=3、history=1）；back→launcher；errors=0。status §7.606 | lead（AI） |
| 2026-12-06 | **UI rebuild 自測／soak（真機驗＋修 watchdog）**：`nc_ui_selftest_start`非阻塞（每 tick 1 頁）＋ `test.pages N` action＋status `ui.selftest_*`；`tools/ui_soak.py`自動上傳／poll／比對 heap/errors/drops/rst。教訓：同步 200 次 rebuild 塞 UI loop >5s → task watchdog reboot（rst=6），改非阻塞後 50 輪／700 頁 0 fail 0 error、heap 98,471 B、rst 不變。status §7.607 | lead（AI） |
| 2026-12-06 | **theme／fonts 熱載入 soak（真機驗＋再修 TWDT）**：`test.themes`／`test.fonts`非阻塞狀態機（每 tick 一次；同步版 fonts30 實測 rst=6 task watchdog）；status `selftest_themes/fonts/*_left`；`ui_soak.py --kind pages|themes|fonts` 比對 heap/PSRAM/rst。真機：fonts50／themes50 0 fail、errors0、PSRAM 8,242,544 完全回到 baseline（冇漏）、rst 不變。status §7.608 | lead（AI） |
| 2026-12-06 | **輸入路徑 soak（真機驗）**：`test.input N` 非阻塞狀態機（每 tick home→rotate→confirm→back），經 launcher list nav 逐頁入頁／返回；status `selftest_inputs/fails/left`；`ui_soak.py --kind input` 加比對。真機 40 輪：fails0 errors0 drops0、PSRAM Δ0、rst 不變、heap Δ−348 B、約25s。status §7.609 | lead（AI） |
| 2026-12-06 | **OSD 開關 soak＋設定頁按鈕（真機驗）**：OSD OFF 改為釋放 buffer／top layer（省 ~23 KB heap）；`osd.toggle_volatile`＋`test.osd N` 非阻塞 soak；設定頁加「OSD 顯示」button（nav4）。真機 40 次開關：fails0 errors0 rst 不變、heap Δ−108 B、PSRAM Δ0、settings nav=4 widgets=10 errors=0。status §7.610 | lead（AI） |
| 2026-12-06 | **slider edit soak（真機驗）**：`test.slider N` 非阻塞（control_panel→confirm→±5→退出），soak 期間 `brightness.set` 用 volatile 唔寫 NVS；status `selftest_slider*`；ui_soak --kind slider（順手修工具「未開始就當完成」race）。實測 23 次 fails0、brightness 保持 40%、reboot NVS 仍 40%、PSRAM Δ0、rst 不變。status §7.611 | lead（AI） |
| 2026-12-06 | **chart widget＋第 11 頁 system（真機驗）**：新 widget `chart`（LVGL line chart、source=數值 binding key、div/points/range_max、每 update 推 sample）；新頁 system（heap 歷史＋節拍／開機秒）自動入 launcher；validator／preview 支援。真機：pages=11、launcher nav=10、page.enter system nav=1 widgets=3 errors=0、draws 59→125（chart 持續更新）、drops=0。status §7.612 | lead（AI） |
| 2026-12-06 | **探索性建置收尾**：`docs/00_pm/ui-feature-matrix.md` 總覽（11 頁／widget／items／chart／輸入模型／熱載入＋NVS 矩陣／工具／未做）；最後 smoke＋quick soak（input3/osd3 PASS、清 dev 檔）；fw=060ec88 app=68df27fd、pages11 nav10 errors0 drops0。status §7.613 | lead（AI） |
| 2026-12-06 | **NC4 0x1401 HW_CTL／0x1402 HW_QUERY 遷移（真機驗）**：照舊 `mp_Net-Core/slave/schema/hw.json` 同 `hw_actions.py` 實作（冇新 ID）：type PIN/PWM/I2C/VBTN/0xFE＋label；enc_delta signed u16、VBTN0=back/VBTN1=confirm；注入 `drv_enc` 同一 counters（status input.virt）；0x1402→0x1409；0x1401 廣播 EXEC_SILENT。host hw_action_test 16/16、run_all 38 支。真機：HW_CTL enc_delta 9＋VBTN1 → launcher 轉去 system（nav1/history1）；VBTN0 back、PIN encC confirm、HW_QUERY PWM 都驗過。status §7.614 | lead（AI） |
| 2026-12-06 | **WebMaster LVGL Studio（模擬＋設計目標＋真機操作分開）**：WebMaster 加 LVGL rail／view；`static/lvgl/` 用真機 `.bin` 字型 canvas 模擬 11 頁（focus／list／switch／slider／chart），右邊 JSON 編輯＋元件樹＋設計版本（`ui_design/variants/`）；server 加 `/api/lvgl/{design,font,designs,hw}`；真機按鈕只喺連實板時經既有 0x1401 HW_CTL 操作，模擬 UI 完全獨立。真機：硬體旋鈕 9 格＋確認 → board launcher→system、VBTN back 回 launcher，模擬 focus 不影響板；4 個 API test PASS、webmaster 303 全綠。docs/02_guides/lvgl-studio.md | lead（AI） |
| 2026-12-06 | **LVGL Studio 由 iframe 併入 WebMaster SPA**：刪 `static/lvgl/`／`.lvgl-frame`，rail「LVGL」＝`#lvgl` view（`79-lvgl.js`＋`78-lvfont.js`＋index.html CSS／markup，全部用 bench token）；共用 `setConnected()` 狀態、終端 logLine、activity；`/lvgl` 307→`/#lvgl`；修 `measure()` NaN 同 apply 後 meta 唔更新；pytest **305 passed, 1 skipped**、headless Chrome 實測 | lead（AI） |
| 2026-12-06 | **設計目標＝HTML 稿（可編輯＋即時預覽）＋多項目×多分頁**：右邊預設 HTML 設計目標（CodeMirror＋浮動預覽 srcdoc 320×240、1×/2×、可拖；1.2 s 自動儲存／Ctrl+S）；多個設計項目、每項目自己分頁；模擬器 header `⇄ JSON 設計` 切回原 JSON／樹／版本（記住模式）。Server `/api/lvgl/targets` CRUD，存 `ui_design/targets/`（唔入 build：page pack 11 pages／ui_spec 0 err／baseline 18 檔一致）。pytest **308 passed, 1 skipped**、headless Chrome 全流程實測 | lead（AI） |
| 2026-12-06 | **HTML 預覽固定在「設計目標」位置（唔再浮動）**：右邊預設＝320×240 設計稿預覽；模擬器 header 兩個掣 `✎ 編輯`（⇄ 預覽）／`JSON`（JSON 設計），模式 localStorage 記住；預覽改 data URL render（修切模式後白畫面）。pytest **308 passed, 1 skipped**、headless Chrome 預覽↔編輯↔JSON 來回實測 | lead（AI） |
| 2026-12-06 | **LVGL 版面兩欄平均 1fr/1fr**：模擬器 320×240 用唔到 1.18fr 嘅寬度，改 1fr／minmax(340px,1fr)（1280 實測 445/445）；header 收窄、footer 單行 ellipsis；canvas 386×290→411×308、編輯器 353→443 寬；≤1000px stacked 改 auto rows＋可捲＋min-height。pytest 308 passed, 1 skipped | lead（AI） |
| 2026-12-06 | **LVGL 左右畫面同大／對齊**：`fitPreview()` 以左邊 canvas 實際闊度做 reference 等比縮放（canvas 405×304、preview 404×303、top 同為 y136）；預覽模式 toolbar／tabs 收埋，項目／分頁改用 header dropdown，編輯模式才出工具列；header 固定 40px；`fitCanvas` 扣 device chrome 修正 canvas 輕微變形。pytest 全綠、headless Chrome 實測 | lead（AI） |
| 2026-12-06 | **UI 風格提案（三系參考 → HTML 設計項目）**：RenderDock 玻璃膠囊／A股 AMOLED 純黑行情／餃子游青玉金，各自 2 頁 320×240（`ui_design/targets/<slug>/`）；設計文件 `docs/03_notes/ui-style-directions-2026-12-06.md`（色板／節奏／LVGL 落地需求）；對比圖 docs/assets/ui-style-{proposals,secondary}-2026-12-06.png。未揀方向、未轉 pages／未上板 | lead（AI） |
| 2026-12-06 | **設計目標結構：一項目＝一完整設計；分頁 role=主控／分頁；＋項目返嚟**：`project.json` v2（`home`＋`pages[].role`）、舊 `start` 自動 migrate；開項目／開機＝入主控（可以係播放器）；預覽 footer 補 `＋ 項目`＋`★ 設為主控`，★ 出現喺 dropdown／tabs。RenderDock 項目重做 4 頁（主控控制台／播放器／設定／系統狀態）。pytest **309 passed, 1 skipped**、headless Chrome 驗證主控切換＋reload 直入播放器 | lead（AI） |
| 2026-12-06 | **LVGL 工具化：設計項目（風格）bar＋左邊 HTML 設計模擬器**：頂部每個風格一個掣（切換時專案／分頁／左右一齊切）＋`＋項目`；左邊同右邊同尺寸對齊，focus 環／旋鈕／確認／返回按 `data-page`／`data-action` 導覽；移除舊 canvas 模擬器＋78-lvfont；JSON 模式保留。pytest 309 passed, 1 skipped、headless Chrome 全流程（切項目→確認入播放器→返回）| lead（AI） |
| 2026-12-06 | **設計項目選擇改下拉選單**（唔用膠囊按鈕）：`#lvglProjSel` `<select>`（名稱（N 頁））＋`＋項目`；保留「揀項目→模擬器＋設計目標＋分頁一齊切」。pytest 309 passed, 1 skipped、headless Chrome 切換驗證 | lead（AI） |
| 2026-12-06 | **RenderDock 設計項目 9 頁補齊**：主控控制台（8 行分頁清單）＋播放器／控制面板／Pixel 實驗／PixelLab／網路／遠端遙控／系統狀態／設定；每頁 320×240、玻璃風格、`data-action=home` 返回、底部 3 格 mini tiles；全部可喺模擬器行主控↔分頁。pytest 309 passed, 1 skipped、9 頁無溢出 | lead（AI） |
| 2026-12-06 | **LVGL 工具收斂：一個模擬器／主控滾動選單／四個操作**：取消右邊第二個預覽（右邊只做 HTML 編輯器／JSON）；模擬器唔食滑鼠，只留旋鈕◀／▶、確認、返回；主控頁改滾動選單（一屏 3–4 行）。pytest 309 passed, 1 skipped、headless Chrome （scroll 70px／focus 6/8／確認入 remote／返回主控）| lead（AI） |
| 2026-12-06 | **回到兩種格式：左 LVGL 模擬器／右 HTML 設計**：還原 canvas LV 模擬（ui_design JSON＋.bin 字型）、右邊 HTML 預覽／編輯＋項目下拉；保留 HTML 滾動主控選單、四操作、canvas 唔食滑鼠；兩邊獨立唔互相拉動。pytest 309 passed, 1 skipped、headless Chrome（左 focus 1/10、右 RenderDock 9 頁）| lead（AI） |
| 2026-12-06 | **回到「左右都顯示設計」那版（9 頁＋頂部風格下拉）**：撤回 LV canvas 模擬器，還原設計模擬器＋HTML 設計目標兩邊同步；保留滾動主控選單、四操作、模擬畫面唔食滑鼠。pytest 309 passed, 1 skipped、headless Chrome（揀 RenderDock → 左右 home → 確認入 player）| lead（AI） |
| 2026-12-06 | **UI 移除返回掣**：返回係機身操作（旋鈕按鍵），唔係畫面元素；RenderDock 8 個分頁＋A股／餃子游設定頁移除「‹ 返回」，標題置中；保留 data-action 支援但文件寫明唔用嚟畫返回。pytest 309 passed, 1 skipped、9 頁無溢出且返回操作仍可返主控 | lead（AI） |
| 2026-12-06 | **滾動選單 focus 環被 clip 修正**：`.list` padding 8×7／scroll-margin 9×7，最頂第一行及最底一行的 focus 環（3px outline＋2px offset＋6px 光暈）完整顯示；pytest 309 passed, 1 skipped、9 頁無溢出 | lead（AI） |
| 2026-12-06 | **第一頁＝控制面板**（RenderDock 由 9→7 頁）：home 重寫成模式（4 個，可聚焦）／計時（00:30）／亮度（65%），暫時冇播放器、冇其他按鈕；刪 player／control 頁；版面收到 240px 一頁顯示。pytest 309 passed, 1 skipped、模擬器焦點 1/4 Sweet Rain | lead（AI） |
| 2026-12-06 | **保留控制台選單、第一項＝控制面板**：修正 7.631（選單要保留）；home 選單 7 項、第一項控制面板（data-page=control），新增 control 分頁（模式／計時／亮度），播放器移除；共 8 頁。pytest 309 passed, 1 skipped、確認入 control／返回主頁 | lead（AI） |
| 2026-12-06 | **控制面板改 iOS 輪式模式選擇＋亮度**：上一個／目前（置中焦點）／下一個，加可調亮度 65%＋計時；對照 mp_Net-Core control_panel 的「模式＋亮度」控制；焦點 2 項（模式輪／亮度）。pytest 309 passed, 1 skipped、8 頁無溢出 | lead（AI） |
| 2026-12-06 | **控制面板兩段式操作＋保留列表版**：`data-edit` 確認入調整、旋鈕呼叫頁面 `window.simAdjust` 改值、確認完成（琥珀環）；輪式控制面板模式輪／亮度都可調；新增 `control-list` 保留上一個列表版（9 頁）。pytest 309 passed, 1 skipped、模式 65→70% 實測 | lead（AI） |
| 2026-12-06 | **控制面板修正：外框選取／確認才切換／原點／計時進度／亮度 0–31**：旋鈕只移待選值，原點留在運行模式，確認（simCommit）才切換；確認入調整時亮內框；計時加回進度條；亮度 20/31。pytest 309 passed, 1 skipped、9 頁無溢出 | lead（AI） |
| 2026-12-06 | **控制面板收斂**：內框唔再變色（外框已示切換）；移除「執行中」chip；三行固定左邊灰點、選中才綠（唔再左右跳）；確認後綠點移新行；計時進度條修正（flex 收縮）。pytest 309 passed, 1 skipped、9 頁無溢出 | lead（AI） |
| 2026-12-06 | **控制面板排版細節**：量度模式名最長闊度→共同欄寬、文字居中、三粒點對齊（實測 96/96/96）；亮度改 31 格 segmented（0–31、逐格加減）。pytest 309 passed, 1 skipped、9 頁無溢出 | lead（AI） |
| 2026-12-06 | **模式輪回復半弧形**：上下行 rotateX(±24deg)、scale(.9)、opacity(.62)＋中心半圓 pill（radius 23）＋上下漸變遮罩；點仍量度欄寬（中心 96、上下約 102＝弧形收攏）。pytest 309 passed, 1 skipped、9 頁無溢出 | lead（AI） |
| 2026-12-06 | **模式輪＝真 iOS 日期輪**：中間大字（17.5px）／上下細字（8.5px）、點隨尺寸自然向外/向內（中心 103、上下 143）；取消綠色膠囊，改成左右貫穿淺色漸變帶；保留 rotateX/scale/遮罩。pytest 309 passed, 1 skipped、9 頁無溢出 | lead（AI） |
| 2026-12-06 | **iOS 弧形＋點穩定**：按行大小各自量度最長模式名做固定欄寬（中心約 129、上下約 84），換模式名點都唔跳（實測 132/101/132），同時保留中心點向外 31px 的弧形。pytest 309 passed, 1 skipped、9 頁無溢出 | lead（AI） |
| 2026-12-06 | **模式輪加輕微滾動動畫**：撥動時 .wcell 內容 ±5px 滾入 160ms、190ms 後移除 roll-up/down；點固定唔郁；中心點變綠加 pulse。pytest 309 passed, 1 skipped、9 頁無溢出 | lead（AI） |
| 2026-12-06 | **實機 Control-Panel-F 上屏＋盤點**：MAC `68:EE:8F:41:98:30`、cid 0x9830；RenderDock 控制面板翻 LVGL spec 經 FAT `/ui/pages` 熱載入（page=control_panel, src=fat, errors=0）。配對：0x100D/0x1016/0x3101 有，0x3107＋配對語意未搬；記錄於 docs/03_notes。 | lead（AI） |
| 2026-12-06 | **實機改用網頁 API**：`/api/cmd 0x100D` → `0x100E` 取 MAC `68:EE:8F:41:98:30`（同 esptool 一致、免額外權限）；connect／status／file／reboot 全走 HTTP。status §7.643 | lead（AI） |
| 2026-12-06 | **兩塊實機配對實驗**：CP（0x9830／68:EE:8F:41:98:30）＋SM（0x52E4／b4:3A:45:AD:52:E4）重燒 fw 9064b16 tests+WiFi；ESP-NOW ch1；0x100D→0x100E 發現成功；定向 0x1016 後回覆位址變 master 0x9830、FFFF 可解除。CP display+WiFi heap 不足→bare。細節 docs/03_notes/pairing-lab-2026-12-06.md | lead（AI） |
| 2026-12-06 | **實機控制面板排版修正**：翻譯稿按 16px 中文字重排（模式卡 prev/中心/next y22/40/84、計時 00:30→numM、bar y40），消除重疊/裁切；CP 重燒 release display＋FAT 頁，errors=0；nav 仍 0（下一步加 nav/action）。status §7.645 | lead（AI） |
| 2026-12-06 | **預設雙版面還原**：由 c9a0d44 還原 index.html／78-lvfont.js／79-lvgl.js；左＝LVGL JS canvas 模擬器、右＝HTML 設計；翻譯稿載入 ui_design control_panel（baseline 更新）。左仍係 JS 子集、nav=0。截圖 docs/assets/tool-lvgl-html-2026-12-06.png；status §7.646 | lead（AI） |
| 2026-12-06 | **設計項目頂欄還原＋LVGL JS 調研**：`#lvglProjSel`＋`＋項目` 接回 HTML 項目切換；左 canvas／右 HTML 不變。開源真 LVGL 需 wasm（lv_web_emscripten／esp-claw 預編），非 drop-in。截圖 docs/assets/tool-lvgl-html-projbar-2026-12-06.png；status §7.647 | lead（AI） |
| 2026-12-06 | **真 LVGL wasm 起步**：emsdk 7.0.3＋lv_web_emscripten＋LVGL v9.6.0；關 thorvg/lottie、關 SINGLE_FILE，build 出 index.js 360K／wasm 1.5M，瀏覽器實跑 Widgets demo。下一步 sim_main（JSON／binfont／輸入）接入左 pane。status §7.648、docs/03_notes/lvgl-wasm-simulator.md | lead（AI） |
| 2026-12-06 | **真 LVGL wasm 接入左 pane**：sim_main.c（SDL 320×240／cJSON／binfont）build 出 wasm，iframe 載入；control_panel JSON 真 LVGL 上畫。下一步 page 切換／rotary＋confirm 接 group。status §7.649、web_tools/wasm/README.md | lead（AI） |
| 2026-12-06 | **wasm 頁面切換＋四操作**：打包 11 頁＋sim_load_page/sim_rotary/sim_confirm/sim_back；左 pane 切頁通知 wasm；slider 加入 group，confirm→rot+ 65→66（橙框）。尚未：模式 label 入 group、項目同步、label 綁值。status §7.650 | lead（AI） |
| 2026-12-06 | **wasm 模式列＋亮度綁定**：page 加 mode_*/bright_val id、slider 0–31；mode 入 group、confirm 選中轉白；slider 改值即更新 label（實測 22/31）。未做：mode focus 外框、2/4 計數、項目同步。status §7.651 | lead（AI） |
| 2026-12-06 | **wasm focus 外框＋2/4 計數＋項目同步**：focus 只處理 FOCUSED/DEFOCUSED；mode_count 更新 1/4；renderdock-glass→control_panel 自動切；wasm 改版本化檔名避 cache。status §7.652 | lead（AI） |
| 2026-12-06 | **wasm／HTML 分頁雙向同步**：右分頁→PW 頁 mapping（pixel→pixel_controller 等）＋左頁→右分頁反向；實測互相跟隨。status §7.653 | lead（AI） |
| 2026-12-06 | **wasm 輪式模式**：MODE_NAMES/active；confirm 後中心字輪換、上下行、1/4、dot；加 __lvready gate 修 runtime 未 init ccall abort（左 pane 空白）。status §7.654 | lead（AI） |
| 2026-12-06 | **實機視覺修正＋HTML→LV 搬遷（版面）**：firmware 數字 radius／pad 修正；頁面加 nav=4；LV 版面改 mode96/亮度38/計時38＋footer hint；wasm h。下一步 wheel cursor/active、亮度 segments。status §7.655 | lead（AI） |
| 2026-12-06 | **HTML→LV 第 2 步**：實作 LVGL 漸變（bg2/grad）／opacity／shadow；新增 zh_s 12px 字型；dots 改圓形 obj、計時 chip、亮度 31 格 segments（wasm 實時更新）。仍未：firmware zh_s／segments 同步、wheel cursor/active＋roll。status §7.656 | lead（AI） |
| 2026-12-06 | **依回饋修中心帶**：長條 pill（w288、無框）＋48 條中間亮兩邊暗漸變；移除 footer；卡片重排對齊（mode30/亮度138/計時182）。wasm 版本 p。仍未 firmware zh_s／segments、wheel 兩態。status §7.657 | lead（AI） |
| 2026-12-06 | **文字對齊**：新增 align:center（label/obj）firmware＋wasm；運行中/倒數中/中心模式字/prev-next/dot 全部用 LVGL 對齊；firmware build OK。仍未 fixed-cell 精準、firmware zh_s/segments。status §7.658 | lead（AI） |
| 2026-12-06 | **wasm 兩層操作**：section（mode/brightness）→ confirm edit（琥珀框）→ rotary 改 cursor/亮度 → confirm 提交／back 取消；移除 group focus。firmware 仍 flat nav，未搬。status §7.659 | lead（AI） |
| 2026-12-06 | **更豐富漸變＋roll 動畫**：模式帶綠→藍 overlay、計時 fill 綠→藍、segments 綠→藍插值；wheel edit rotary ±6px/160ms roll。wasm 版本 s。firmware 未搬。status §7.660 | lead（AI） |
| 2026-12-06 | **中心帶貼邊方形**：59 條 5px strip x0–295（卡闊 296），色由卡底 0x121722→中心 0x223A30→回卡底，opa204；無 pill/overlay。wasm 版本 t。firmware 未設 clip_corner。status §7.661 | lead（AI） |
| 2026-12-06 | **圓點動畫**：roll_wheel 同時 animate 3 個 dot ±6px/160ms；中心 dot transform_scale 256→300→256 pulse。wasm 版本 u。firmware 未搬。status §7.662 | lead（AI） |
| 2026-12-06 | **外框動畫**：focus_sections 180ms 寬度動畫＋選中卡片 outline_opa 140↔255／700ms 無限呼吸；切換時清舊 anim。wasm 版本 v。firmware 未搬。status §7.663 | lead（AI） |
| 2026-12-06 | **選擇框飛行**：單一 top-layer frame，x/y/w/h 240ms ease-in-out 由 mode 卡飛到 brightness 卡；edit 轉琥珀；保留呼吸。wasm 版本 w。firmware 未搬。status §7.664 | lead（AI） |
| 2026-12-06 | **飛框 easing 改 back**：x/y/w/h 用 custom bezier＋EASE_OUT_BACK、260ms，起步加速／中段 overshoot／末段 settle。wasm 版本 x。firmware 未搬。status §7.665 | lead（AI） |
| 2026-12-06 | **文字 roll 改 back**：label/dot ±7px、190ms、custom bezier＋EASE_OUT_BACK；dot pulse reverse 140ms 同曲線。wasm 版本 y。firmware 未搬。status §7.666 | lead（AI） |
| 2026-12-06 | **兩層操作＋動畫入 firmware**：nc_ui_spec 加 control_panel state machine／floating frame／roll／pulse／segments；新增 zh_s 12px 字型；page 縮至 17KB 令 FAT 載入成功。實機 bright 100→68 驗證。status §7.667 | lead（AI） |
| 2026-12-06 | **實機 back／亮度指令修正**：nc_ui_exit hook cp_back；亮度改走brightness.set action；對照舊項目確認面板應發 0x1501 WTT_CTL（新 firmware 未實作）。status §7.668 | lead（AI） |
| 2026-12-07 | **修 flush tile 超出環上限**：LVGL partial flush 高度隨 invalidated 寬度變大（296 寬→21 行），ring max_h 只 20 → 每幀被拒、畫面唔更新。改 max_h=lines+8，fail=0。status §7.669 | lead（AI） |
| 2026-12-07 | **圓點動態對齊**：dot 改 align_to(label, OUT_LEFT_MID,-8)（wasm＋fw）。性能數據 fps76/drops0/waits0/fail0 → 動畫唔順非性能或緩衝飢餓。status §7.670 | lead（AI） |
| 2026-12-07 | **文字重新置中＋dot 貼字**：label 改字後 lv_obj_align(CENTER,dy)，dot align_to(label,OUT_LEFT_MID,-8)。wasm 20261207b＋firmware 已重燒。status §7.671 | lead（AI） |
| 2026-12-07 | **中心凸起焦點＋圓點固定**：center bulge 卡 228×38 shadow；dot dx 固定（prev/next -38、cur -103），文字重新置中。wasm c＋firmware 已重燒。status §7.672 | lead（AI） |
| 2026-12-07 | **修窄 tile flush**：flush_cb 按 max_h 分段 copy，唔再丟 119x33；移除膠囊凸起卡、圓點改回貼文字。wasm d＋firmware 已重燒，fail=0。status §7.673 | lead（AI） |
| 2026-12-07 | **固定 cell 綠點＋幀同步**：label 固定 92/120px＋text center，dot align_to 左邊固定；display_loop 等 pipeline puts==cons 先再 render。wasm e＋firmware 已重燒。status §7.674 | lead（AI） |
| 2026-12-07 | **焦點框改 4 幼邊**：只 invalidate 2px 邊條，w/h 用 cubic（無 overshoot）；fps≈133、fail=0。firmware 已重燒。status §7.675 | lead（AI） |
| 2026-12-07 | **焦點框圓角＋encoder polling**：4 邊＋4 個 24px arc 圓角；encoder/button 改 display loop poll（唔再用 GPIO ISR）。firmware 已重燒。status §7.676 | lead（AI） |
| 2026-12-07 | **圓角藍點修正＋input.raw**：arc remove_style_all 清 knob；status 加 raw bitmask（A/B/C/K），加 raw log。實機 raw=3、edges=10、presses=0。status §7.677 | lead（AI） |
| 2026-12-07 | **encoder 除數＋按鈕極性**：steps 4 累加器（每格 4 edge→1 步）；idle 低自動 active-high。raw=3、edges=14、presses=0，待按鈕實測。status §7.678 | lead（AI） |
| 2026-12-07 | **input 唔再被 frame gate 餓死**；實測 IO1/IO2 raw 冇變化、presses=0，A/B edges 自己增加（可能浮空）。需確認實際 GPIO／接線。status §7.679 | lead（AI） |
| 2026-12-07 | **隱藏初始圓角弧＋mode 框 y+2**：弧建立時 hidden，place 後才顯示；mode 卡框下移 2px。上拉/下拉已開，但 IO1/2 無電平變化。status §7.680 | lead（AI） |
| 2026-12-07 | **初始框延後 layout＋單一 progress 動畫**：s_cp_pending_init 喺 tick 放；x/y/w/h 一條 anim 插值＋completed snap，修動畫跳框／未歸位。firmware 已重燒。status §7.681 | lead（AI） |
| 2026-12-07 | **取消 frame gate 停頓動畫 timer**；encoder 只收合法單 bit 正交轉換，忽略 11→00 noise。firmware 已重燒。status §7.682 | lead（AI） |
| 2026-12-07 | **初始框強制 layout**：update_layout 後才 place，修左上 ¼ 圓；取消 mode +2 offset；動畫 220ms。IO8/9 待改 ENC pin。status §7.683 | lead（AI） |
| 2026-12-07 | **encoder resync＋初始框 invalidate＋按鈕 GPIO8/9**：永遠更新 last，invalid 跳變只 resync；raw=15 確認 8/9 讀到。firmware 已重燒。status §7.684 | lead（AI） |
| 2026-12-07 | **encoder 1kHz task＋按鈕對調＋圓角延後建立**：獨立 task 讀 A/B；confirm=9/back=8；cp_make_corners 喺 place 時建。raw=15、edges=0。status §7.685 | lead（AI） |
| 2026-12-07 | **動畫 170ms＋初始全屏重畫**；仍未解：左上 ¼ 綠圓、上下移動線條時幼時闊、encoder 漏格（已 1kHz task 未實測）。詳見 status §7.686 跟進清單 | lead（AI） |
| 2026-12-07 | **最後一格冇推送→動畫完成強制 final refresh**：callback 設 flag，tick 內 invalidate＋lv_refr_now；動畫 170ms。firmware 已重燒。status §7.687 | lead（AI） |
| 2026-12-07 | **¼ 圓來源：初始 card 0×0**：pending 只在 width/height>0 才 place，cp_place_frame 亦 guard，唔喺 (0,0) 建 arc。firmware 已重燒。status §7.688 | lead（AI） |
| 2026-12-07 | **左上角背景遮蓋＋動畫完成重新 place**：cover 28×28 0x07080C；tick 用 target card fresh coords snap。firmware 已重燒。status §7.689 | lead（AI） |
| 2026-12-07 | **移除黑遮蓋／bar+arc，改單一 rounded outline frame**：直接跟 card coords；動畫單一 progress；完成 fresh place。firmware 已重燒。status §7.690 | lead（AI） |
| 2026-12-07 | **今日回顧＋混合焦點框**：靜止 rounded outline、動畫 4 幼邊（無 arc），完成 fresh place；build OK、device 未連線未 flash。status §7.691 | lead（AI） |
| 2026-12-06 | **滾動 focus 環唔再被遮**：focus 由 outline 改 inset box-shadow；主控清單加padding／scroll-padding／scroll-margin，最頂最底邊框完整。pytest 309 passed, 1 skipped、focus 1/8 與 8/8 截圖驗證 | lead（AI） |


---

> **最後一句**：呢個 repo 的默認狀態係「有計劃、有量測、有文件」。
> 你加的每一行 code，最後都要能夠回答三個問題：
> **為什麼這樣做？點證明它work？邊份文件記錄了？**
| 2026-11-28 | **`.nce` 的 ABI descriptor**：`nc_plugin_src_t` 加 `px`／`mem_bytes`；`nc_plugin_desc_build()`（純函式）＋ WAMR backend instantiate 後寫 28 B 去 guest offset 0、`nce_init(0)` 帶參數。fb 放唔落 → 拒絕開插件（唔開一定會 trap 的）。`status ncm` 文件同步：欄位改成實際值、註明係模組診斷唔係播放模式、排喺內建區塊之後。host 28/28、tests ✔、release 799,376 B；未上板。 | lead（AI） |

---

## 測試／實驗一律住 `modules/lab`（2026-11-29 用家定案，架構鐵律）

**firmware 只放產品。測試、量測、實驗、示範全部住 `modules/lab/`。**

| 東西 | 位置 |
|---|---|
| 測試 C 組件（test_action、test_ncm_action…） | `modules/lab/components/<name>/` |
| 實驗／量測組件（effect_bench…） | `modules/lab/components/<name>/` |
| 測試資產（diag 模式、測試 map…） | `modules/lab/data/` |
| 測試指令／任務 | 放 lab 組件；唔好再開 `components/**/test_*` |

- 建置：`make.py build … --tests` 會自動把 `modules/lab/components` 加入
  `EXTRA_COMPONENT_DIRS`；release／production **完全唔掃**（連目錄都唔見）。
- 檢查：`bash tools/lab_gate.sh` —— firmware 一旦出現 `test_*` 目錄或
  `components/bench/` 就 fail。
- 新增測試＝喺 `modules/lab/components/` 開 component，**唔使改
  `firmware/CMakeLists.txt`**；需要 production 組件就用 `REQUIRES`。
- 例外（暫留）：`firmware/main/main.c` 內仲有 `#ifdef NC_ENABLE_TESTS` 的小量 block
  （UART 7/8 迴路 fallback、ESPNOW 自動 route）—— 屬下一階段搬遷，release 唔會編。
- **CDC bench（0xF00D／0xF011）同 SD bench（0xF012–0xF019）已經搬晒去 lab**：
  CDC 經 production `driver/drv_usb`，SD 經 production `driver/drv_sd`
  （卡 registry＋raw sector＋`__wrap_sdmmc_*` 計數），見 status §7.459。
| 2026-12-07 | **NCSTATE ver 2（兩個 CRC）＋FILE_FP 快路徑＋WebMaster NC 檔檢視器**：header 26→**30 B**（加 `file_fp`＝config 檔案 bytes CRC＋schema 版本；`flags` 低 8 bit＝讀到幾個 config 檔）；開機三條路（① fp 同→fast 唔 build／唔對拍／唔寫 ② 檔案數變少→保留快取 ③ 造 records→src_hash 同→hit／唔同→重建）；`save` 加 fsync；`status cfg.state` 加 `fast/fp/nfiles`。真機 `state_us` **9.6→4.3 ms**（fast，一次開檔讀完）、miss 一次 93 B；WebMaster 新增 `ncbin.py`／`/api/ncbin`／`86-ncbin.js`，IDE 點 `.ncst`／`.ncc` 由下載改成睇（magic 決定身份）。status §7.692 | lead（AI） |
| 2026-12-07 | **NCSTORE 收尾**：`.bak` 復原（主檔壞救 last-known-good、復原後唔蓋備份）、同值寫入唔算 dirty（`status cfg.db.gen`）、`clear` 連 `.bak` 刪；補 NCSTORE 格式／magic／`wifi.cred` 協議文件；清走誤 commit 的 `.devtmp` 35 檔。host 38/38、build +784 B、web 327 passed。status §7.693 | lead（AI） |
| 2026-12-07 | **上板驗證 §7.693＋修兩個傳輸 bug**：① USJ 回覆幀剛好 64 的倍數（64/128/192/320 B）被主機扣押 → `jtag_write` 補 ZLP（`store.ncst` 109 B 中招，WebMaster 檢視器開唔到）；② WebMaster 重連丟了 cid（0x100D 唔回係設計正確）→ 記住 cid＋驗證，未知才 force 點名。實測 fast 4.16 ms、同值唔寫（gen 不變）、`.bak` 復原、clear 刪 `.bak`。host 38/38、web 327、OTA 1,495,072 B。status §7.694 | lead（AI） |
| 2026-12-07 | **store.ncst 搬去 `/data/cache`**：`/data/config` 只放人改的 JSON，機器寫入／累積一律 cache（用家定案）；一次性 `rename` 遷移（連 `.bak`，失敗照讀舊檔）＋寫入前自建 cache 目錄；上板驗 `/config` 404／`/cache` 200、`db` 不變、寫入／重開機／clear 正常。status §7.695 | lead（AI） |
| 2026-12-07 | **manifest → `NCMANIF`＋自動記錄**：`/cache/manifest.ncst`（header 16 B、SET／DEL／FLAG、逐筆 CRC、append-only）；`FILE_END`／`DELETE`／`CONFIRM` 排隊、tick 套用（實測 0.5 s），`UNDO`／開機冇檔才全量重建；舊 `manifest.json` 自動刪。WebMaster 新 `ncmanif.py`（API 形狀不變）＋檢視器支援。host 39/39（golden bytes）、web 333。status §7.696 | lead（AI） |
| 2026-12-07 | **WebMaster 刷新／重建分開**：檔案頁「⟳ 刷新」（只讀索引）＋「重建索引」（FILE_SCAN）；IDE 拆成 ⟳／⟲；存檔／上傳／刪除改為只刷新（§7.696 自動記錄），undo 等 1.2 s。實測 toast「12 個檔」、重建 compact 1044→776 B。status §7.697 | lead（AI） |
| 2026-12-07 | **模式目錄（`NCMODES`）**：抽 `components/sys/mode`，local 掃描／remote 查詢寫同一本（單一目錄、last-writer-wins、先 id 後詳情）；`0x3101/0x3107` 由它答（pixel 重複 handler 刪）；pixel 掃描後 `set_local()`；B02 開機載目錄。CP-F 上板：`0x3101` timeout→回 count 0。Matrix build OK。status §7.698 | lead（AI） |
| 2026-12-07 | **模式測試 harness**：`tools/mode_test.py`（clean／json／set／buffer／fetch）；CP-F 乾淨底實測（0x3101=0、clean PASS）。建 `...-ModeTest` project（pixel+mock）跑流程，但開 pixel 即 heap panic（FAT 讀取時 heap walk），已刷返 display 映像並清理。status §7.699 | lead（AI） |
| 2026-12-07 | **CP-F 模式管線跑通＋UI 讀目錄**：panic 真因＝paint on_start 在 main task 爆棧（測試 project 補 `CONFIG_ESP_MAIN_TASK_STACK_SIZE=12288`）；`mode_test.py all` 全 PASS（JSON→倒數→緩衝→取回）；UI 模式卡／items 改讀 NCMODES（空目錄顯示「未有任何模式」）。status §7.700 | lead（AI） |
| 2026-12-08 | **UI＋模式融合**：paint 對外 `nc_px_paint_request_mode/current_mode`（weak，產品冇 pixel 只顯示）；UI confirm 套用＋3s 倒數＋NCSTORE last_mode_id；id 命名空間修正。display loop 建立失敗真因＝內部 RAM 用盡 → pipeline slots=2/lines=16。板上驗證 `UI 請求 mode=260 → 3s 後 demo_buf 開播`。OTA `esp_ota_end` 驗證失敗待查（今次 USB 直刷）。status §7.701 | lead（AI） |
| 2026-12-08 | **UI 倒數＋指令模式反映**：paint 暴露 pending mode/ms；UI 250ms 更新倒數（demo_buf 3 s）；0x3105 與 UI confirm 同一條隊。**內部 RAM 見底**（sdmmc allocate_dma_buf 0x101、manifest 變 16 B）→ SPIRAM_MALLOC_ALWAYSINTERNAL=512＋RESERVE_INTERNAL=32768，h_int 3 KB→45 KB，索引重建 22 檔。板上 A/B 兩路倒數驗證通過。status §7.702 | lead（AI） |
| 2026-12-08 | **NCMODES 檢視＋自我取得／注入**：`ncbin.py` 支援 `NCMODES`（nccatalog，3 測試）；新 `0xF085 MODE_FETCH_SELF`（dispatch 自問自答 0x3101/0x3107，細節先收後整份換）＋`0xF086` reload；目錄加 gen，UI 注入後 1 秒重畫。板上驗證 self-fetch `{n:2,src:2}`、注入 INJ-A/B 後 0x3101/0x3107 與 UI 重畫 log。status §7.703 | lead（AI） |
| 2026-12-08 | **modes.ncst 消失＝FatFS rename 不覆蓋**：失敗路徑把主檔搬走後沒補回 → 加 remove+retry＋直接寫 fallback（free 次序修正）。檔案回復 38 B、重開機與重存都在、manifest 22 項含它。**OTA 不是太大**（分區 4 MB／映像 1.6 MB）：同版 1,599,664 B OTA 成功並重開機生效；之前 validate fail 與存檔失敗拖累 flash 狀態有關。status §7.704 | lead（AI） |
| 2026-12-08 | **NCSTORE 憑證層文件化＋CP-F 實測（WiFi 冇編都存取）**：`state-storage-format` §13.2／13.3（憑證語義、`nc_cred_*` API、`STATUS_SET` 介面、實測 41／62／86／93 B、`j_truthy()` 收 `"clear":1`）、magic 表補 `NCNAMES`、路徑統一 `/data/cache/store.ncst`；`wifi-credentials` §8 上板紀錄（2 組 → 重開機 `cred:2`、`store_us 3150`、清空 41 B）；`build_and_flash` §5.4 三個坑（WebMaster 佔埠／pyserial 開埠＝reset／WSL 要 `IDF_PATH`）。另修 **`last_good` 跟 slot 移位**（add／remove 後用 ssid 重定位，host test §5b）＋WebMaster 檢視器**密碼遮蔽**。status §7.705 | lead（AI） |
| 2026-12-08 | **新第二塊 CP-F（MAC `58:e6:c5:6a:ea:b4`／cid `0xEAB4`）更新到 HEAD＋模式傳遞／檢測修復**：doctor 閘門修好（`SPIRAM_MALLOC_*` 由 project 搬去 hardware 層）；USB 直刷（`--after watchdog-reset`）與 **WebMaster API NC4 OTA**（1,601,024 B／30.6 s≈52 KB/s、目標 ota_1）兩條路徑都驗過。修 2 個真 bug：① UI confirm 寫 NCSTORE `last_mode` 後**冇 `nc_db_flush()`**（`/cache/store.ncst` 根本冇檔，重開機即丟）；② 開機／`0xF06F` reload／auto_play 換場**冇寫 `s_cur_mode_id`**（板在播但 `0x3103`／UI 綠點回 0）→ 加 `content_note_mode()`、開機起播次序改「NCSTORE 上次選擇 → registry `list[0]` → mode 表第一個」，key `NC_MODE_DB_KEY_LAST` 兩邊共用。實測目錄 cache（`modes.ncst` 3 筆）＋上次選擇（`store.ncst` 39 B）**跨重開機＋跨 OTA 都保留**。`web_tools/webmaster/flash.py` 的 esptool `--after` 對 USJ 改 watchdog reset（+4 pytest，339 passed／2 skip）。host 39 全綠、build 0 warning、status §7.706 | lead（AI） |
| 2026-12-08 | **`tenv` probe 修好（新 firmware 的 FF 廣播政策）**：以前 `tools/testenv/probe.py` 直接 broadcast `STATUS_GET`；新 firmware 對 FF 一律 DROP（只有 `0x100D` 例外）→ 任何板都 probe 唔到。改：① `0x100D` 點名拿 cid，之後全部單播；② `status tasks` 撞 `block_too_big` → fallback `0x1005 SYS_TASK_QUERY`（0x1006 `loops` 係整數，兩種格式都收）；③ 開 port 改用 `nc4_demux.open_serial()`（避免每次 probe reset 板）。本機 `.testenv` 綁 CP-F cid EAB4，`tenv brief` board／pixel／ota ✔（tests／effect-perf 仍 unknown：`status cmds` 未做窄查詢）。docs/02_guides/test-environment.md §3 | lead（AI） |
| 2026-12-08 | **旋鈕「步數」記錄（對齊舊專案 `enc_pos`）**：查 `mp_Net-Core/slave/tasks/control_panel.py`——`log_schema=["enc_pos"]`＋每 detent `[CP] enc_delta=±1 pos=N`＋`hw_sample_task log_schema=["hw_enc0","hw_pin_btn"]`；本地 LVGL UI 走**完整累加 delta**（每次最多 ±1 只出現在舊 ESP-NOW 廣播那條）。我們之前只有 `edges`，冇累計步數 → `drv_enc` 加 `pos`（`nc_enc_drv_steps()`；invert／steps 已套、虛擬注入都計）、`status display.input.pos`、每步 log `ENC delta=%+d pos=%d`。上板：注入 +3 → `pos=3`、−1 → `pos=2`；host 全綠、build +128 B。status §7.707 | lead（AI） |
| 2026-12-08 | **效果步數 → 實際時間（計時卡／MODE_GET）**：用家定義「效果以步數定義，步數 × 間隔 = 實際時間」。paint 新增 `steps_played`（成功 commit 的視覺幀）、`steps_total`（`speed × program.total / gcd(step,total)` 取最大；`maxF` 封頂）、`frame_ms`；新 API `nc_px_paint_steps_played/steps_total/interval_ms`。`0x3103` 的 `elapsed_ms/total_ms` 改由步數推（唔再 wall clock／固定 0）；`status display.mode{steps,total,ms,elapsed_ms,total_ms}`；control_panel「計時」卡由靜態示範變真（`timer_val/timer_chip/timer_bar`，MM:SS＋進度＋每秒 log）。上板 breathe 256 步×20 ms＝5,120 ms、`0x3103` 1 秒 Δ1000 ms、UI `計時：00:04（步 831/256）`；host 全綠（baseline 更新）、build +1,552 B。status §7.708、commands.md 0x3103/0x3107 同步 | lead（AI） |
| 2026-12-08 | **模式「報數」：目錄記 steps → `0x3107/0x3108 total_ms`**：查 mp 原項目——mode 長度係**步數**（`maxF`／效果 `end_Time` 都係幀；`timer.py` 明文講效果長度係幀數），協議 `0x3105` **只設 `start_delay_ms`（時間，起播對齊）＋brightness，冇長度欄位**；`0x3104`／`0x3108` 才回報時間。加 `nc_px_mode_steps()`（`speed×total/gcd` 取最大、`maxF` 封頂）；NCMODES **ver 2** record 多 `steps`（v1 可讀）；`0x3107 total_ms=steps×interval`；`0xF085` 由 total_ms 還原步數＋`set_remote()` 整份一次換（消滅 41B→57B 空目錄中間態）；`ncbin` v1/v2＋檢視器步數欄。上板：ver2 steps_sum=768、`0x3107 demo total_ms=5120`、self-fetch 後即 57 B 保住 768；host 全綠、web 341 passed。status §7.709、mode-catalog §4/§5/§9、commands.md 0x3105/0x3107 | lead（AI） |
| 2026-12-08 | **模式卡／計時卡對齊真正播放中 mode**（用家：時間倒數同模式斷開、無法設置模式）：① 轉盤中央 label 改為非編輯時跟隨 active（外部 0x3105／0xF06D／開機 restore 後唔再停舊選擇；log `CP 轉盤跟隨播放中 mode`）；② 計時卡 chip 改顯示播放中 mode 名（待機＝待機），每秒 log 帶名；③ `0xF06D` 回覆由舊 `s_content.mode_name` 改查表答目標名。驗證：0xF06D→`{"mode":"color"}`、0x3105→跟隨 breathe＋計時帶名、errors=0。提醒 0x3105 冇 ACK（/api/cmd 504 係預期，用 0x3103 確認）。status §7.710 | lead（AI） |
| 2026-12-08 | **模式播放參數＋registry 次序 auto-play**（用家：內部有參數可設循環／次序自動播放）：對齊 mp pixel_task 語義——play_loop（總出現次數，-1 預設每循環；0 唔播；N 上限）、play_count（同一次出現連播，-1 無限、預設 1）、play_interval（隔幾多循環）、maxF（每次播放上限，效果波長封頂）；
c_px_mode_t 加 play_count/play_interval 並修正 play_loop 預設（之前錯設 1）；paint 加播放佇列（registry list 次序／手動單一 mode），每次播完 steps_total 步：play_count 未滿→重播（bump plan gen 歸零效果相位）、否則 q_scan 揀下一個（pass/出現次數過濾）；prepare_next 用同一預覽。上板：id 1→2→3→1 每 5.12 s；play_count=2 有 重播 mode；play_loop=1 只第一圈出現；host 全綠。status §7.711 | lead（AI） |
| 2026-12-08 | **設置模式跳返之前 mode＋倒數實測／同一 mode 重播優化**：`0xF06D id=1` 由 demo(id3) 即跳 breathe——`0x3103` id=3→1、elapsed 3540→840、total 5120、`計時：00:06→00:01` 每圈重數；手動設定＝單一 mode 佇列循環（mp `_apply_target`），返 registry 次序用 `0xF06F` reload。修：`q_scan()` 揀到同一個 mode 時只 `content_play_restart_current()`（bump plan gen），唔再 full rebuild（之前每圈 5–40 ms＋「選中 mode」log）。status §7.712 | lead（AI） |
| 2026-12-08 | **計時準確度＋模式卡／計時卡同步**（用家：計時準唔準？見到先計時後轉畫面）：時基 steps×20ms 實測 10.016 s（跨 2 圈）等效 10,020 ms、誤差 +4 ms；主因是模式卡以前 1 s 掃一次 cur、計時卡 250 ms → 換 mode 最多遲 1 s。修：模式卡檢查固定 250 ms，cur／目錄變更時同一個 LVGL tick 先 cp_draw_wheel() 再即時 cp_update_timer()；實測 0xF06D color 後 173 ms 內兩張卡一齊（相差 4 ms）。status §7.713 | lead（AI） |
| 2026-12-08 | **手動選 mode 播完之後可選：循環／下一個／停止（on_end）**（用家：倒數完不斷循環，想揀跳下一個或停）：新增 on_end 政策 loop（預設 mp 語義）／next（按 registry 次序）／stop（熄燈、id=0、steps 清 0）；0xF087 payload 0/1/2（空＝查詢）→ 0xF088 JSON；
egistry.json 加 on_end 可持久；status display.mode.on_end；WebMaster 模式頁加「倒數完」下拉。上板：next→color 播完跳 demo、stop→id=0 running=0、loop→原地重播；status §7.714、commands.md 0xF087、mode-catalog §9c | lead（AI） |
| 2026-12-08 | **NCMODES ver 3：目錄記錄 maxF**（用家：記錄當中係咪冇 maxF？）：之前 record 只有 id/steps/name，steps 係封頂後結果、maxF 本身冇入目錄（只在 mode JSON／log）。ver 3 record 加 maxF u16（id|maxF|steps|len|name）；ver1/2 讀得並重寫；remote/self-fetch 協議冇 maxF→0；paint 掃描填 maxF；ncbin.py＋檢視器支援 v3、「maxF」欄。上板：demo maxF=100 → record maxF=100 steps=100、0x3107 total_ms=2000；還原 0 → 256。status §7.715、mode-catalog §4 | lead（AI） |
| 2026-12-08 | **WebMaster「倒數完」下拉搵唔到 → 獨立一行＋index no-store**：控制項 #modeOnEnd 原本塞喺模式頁第一行最右、只有 tooltip；而且 GET / 冇 Cache-Control，舊 tab 見唔到。改：搬去第二行加可見 label「套用 mode 倒數完之後」＋選項文字「循環同一隻／跳下一個 mode／停止（熄燈）」＋hint；server.py GET / 加 Cache-Control: no-store。瀏覽器實測：UI 揀 next → display.mode.on_end=1、0xF087 回 next；位置圖 .devtmp/onend-location.png。status §7.716 | lead（AI） |
| 2026-12-08 | **「停」＝真停、保持最後一格（唔熄燈）＋pause/off 語義＋播放狀態 report**（用家：停只是真停不用熄燈；顯示器理解同實際燈效係兩層；模式的指令要處理狀態）：on_end=stop 改凍結最後一格（PLAY_STOPPED、保留 mode/steps、每 20ms 重交 canvas）；0x3106 action 0＝暫停（凍結、保留）、1＝熄燈（黑、id=0、steps 清 0）；新 
c_px_paint_play_state()＋status display.mode.state；0x3103 pause/stop 後仍報 mode/elapsed/total、running=0；UI chip 顯示停止／暫停。上板：stop 後 frame 非零 192/256、off 後全 0、set mode 恢復；host 全綠。status §7.717、commands.md 0x3106 | lead（AI） |
| 2026-12-08 | **計時卡真倒數（floor、見到 00:00）＋status remaining_ms**（用家：時間要倒數，現在係加）：之前 ceil 令 5.12 s 圈只由 00:06 落到 00:01（永遠冇 0），status 只見 elapsed_ms。改 TFT 用 floor（00:05→…→00:00）；status display.mode.remaining_ms=(total-steps)×interval。上板：remaining 4540→3500→2460→1420→380；log 00:03→00:02→00:00→換 mode 00:04。status §7.718 | lead（AI） |
| 2026-12-08 | **on_end=stop 文案對齊（真停、保持畫面、唔熄燈）**：行為 §7.717 已係凍結最後一格；今次改 WebMaster 選項「停止（熄燈）」→「停止（保持畫面）」＋hint 真熄燈用 0x3106 action=1；commands.md 0xF087、status §7.714/§7.716 舊句同步。status §7.719 | lead（AI） |
| 2026-12-08 | **計時卡進度條改減**（用家：不是數字，是進度條越播越長）：	imer_bar 由已播比例 pos×276/total 改剩餘比例 (total−pos)×276/total（圈頭滿、圈尾 0；未知長度保持滿）；每秒 log 加 ar N/276。上板 breathe：bar 209→101→46（縮向 0），換 mode 新圈 214。status §7.720 | lead（AI） |
| 2026-12-08 | **進度條右端固定（貼住 track 尾）**（用家：上一步令條唔會貼到最底）：LVGL 縮 width 係左對齊 → 右端離開 track 尾；改同時 lv_obj_set_x = 10 + (276−w)，右端固定 x=286，條由左縮入。log 加 x；上板 bar 265→211→103→49、x 21→75→183→237（x+W=286 恆定）。status §7.721 | lead（AI） |
| 2026-12-08 | **進度條回歸「由右減到左」＋圈尾 600ms 保持 0**（用家：要原本方向、0 要隱形、而家直接跳 100%）：撤回右端固定（x=10、只改 width）；修 UI cache 只比 secs 令 bar 7→0 被吞（加 bar_w 比較，log 同步）；paint 加圈尾 hold 600ms（凍結最後一格、00:00／bar 0）先重播/換場/停。上板：bar 39→12→0（600ms）→新圈 266；stop 保持 0。status §7.722 | lead（AI） |
| 2026-12-08 | **UI 計時卡收尾＋協議／目錄收尾**：進度條滿寬／左邊界改由設計稿 `timer_track`（`w`／`x`）讀，唔再寫死 276／10（舊版面 fallback；設計 JSON `timer_bar` 165→276）；log 由每 250 ms 一條收斂成每秒＋圈尾／新圈邊界；`0xF085`／`0xF086` 回覆改 `str_u16` JSON（`/api/cmd` json 欄解得到）；新 `nc_mode_catalog_fill_known()`（**0 = 未知，唔好清走已知** steps／maxF／名，否則 `0x3107` 變 total_ms=0）；新 host `modecat_test`（26 項）、run_all 41 支；上板 fw `137872b-dirty`／app `b6a50eb8`、OTA 63.6 KB/s、bar 258→0/276＋600 ms 保持＋新圈 276、self-fetch 後 `0x3107` 仍 5120。status §7.723 | lead（AI） |
| 2026-12-08 | **WebMaster JSON 格式化「最內層一行過」**（用家：最裏面一層要一行過）：`formatting.py` 自寫 `dump_json()`——最內層 object 成員擠同一行、scalar array `[0,1]`、巢狀照多行再遞歸、>120 欄唔壓、`sort_keys` 修好；前端 `00-core.js` 加 `fmtJson()`（同一套規則）並套落 7 處顯示（原始 STATUS／指令／OTA／LVGL／registry／測試），`?v=` 全 bump。pytest **346 passed / 1 skipped**；IDE 開板上 `/config/tasks.json` 格式化 401→482 B、逐 task 一行。status §7.724 | lead（AI） |
| 2026-12-08 | **JSON 摺疊修正：改「摺得落就摺」**（用家：好像還差一點點）：原本只摺最內層，`hardware.json` SPI item 有 `GPIO` 巢狀就唔摺；改成 object 成員全部 inline 得（巢狀一齊擠）且 ≤240 欄 → 一行，唔得就一員一行再遞歸；**array-of-object 仍然一項一行**（tasks／list 每項各自）。板上 `/config/hardware.json` 格式化 4,426→3,564 B、SPI 兩個 item 各一行、GPIO inline。test_format 16 條、pytest 349 passed。status §7.724 | lead（AI） |
| 2026-12-08 | **JSON 摺疊上限校準 240→140**（用家：表現不穩定／ETH 過分極端）：ETH 148 字、TFT 187 唔摺（一員一行＋巢狀 block 自己摺）；SPI item 102／UART 105／I2S 128 照摺。板上 hardware.json 4,426→3,635 B、ETH 分層、SPI item 一行；STATUS `sys` （194）改為一員一行。test_format 18 條、pytest 351 passed。status §7.724 | lead（AI） |
| 2026-12-08 | **JSON 排版命名＋參數化**（用家：叫咩名？有冇參數調？）：名＝ **fit-to-width pretty printing**（Wadler–Leijen `group`/`fits`，俗稱 compact-if-fits）＋**array-of-object 永不放行**＝record per line；新參數 `format.inline_max`（140，0=唔摺）／`format.min_depth`（0=由根，2=只摺第 2 層以下）／`format.sort_keys`，settings.json 每次 request 重讀（唔使重啟）、`/api/format` 可單次覆寫並驗範圍；前端 `fmtJson(opts)` 同參數。格式化大小：hardware 4,426→3,635 B（−17.9%，原檔一員一行）、tasks 401→482 B（+20.2%，原檔 minify）——格式化≠壓縮。pytest 354 passed。status §7.725 | lead（AI） |
| 2026-12-08 | **IDE tab 兩粒橙點合併**（用家：橙點同修改點重疊）：`.tab-dot`（類型，JSON `#f0a53c`）同 `.dot`（未儲存，`--amber` 都係 `#f0a53c`）並排睇落重複；改成每 tab **一粒點**（`--ext` 類型色），`dirty` 只變形狀＝空心圈（1.5px 邊框／50%），title 加「（未儲存）」；工具列 chip 保留。實測乾淨＝實心方點、dirty＝空心圈、dots=1。status §7.726 | lead（AI） |
| 2026-12-08 | **P1 任務邊界：模式生命週期搬去效果層**：新 `pixel_effect_task/{include/nc_px_content.h,nc_px_content.c}`（模式表／佇列／on_end／步數計時／圈尾 600 ms／目錄 feed），效果 loop 每圈 `nc_content_tick()`；paint 每圈只 `take_apply→layout→畫/凍結→step_done`，加 3 個 callback（`nc_px_paint_hook.h`）；舊 `nc_px_paint_*` 變相容層，指令暫留 paint 只轉發。paint **−670 行**。上板 fw `4db44ed-dirty`／app `68986594`：0x3105 delay=3000 正確延時、0x3106 pause/off、on_end next demo→demo_buf、stop 凍結 elapsed 5120／running=0、四任務 level=4。status §7.727、docs/03_notes/task-boundaries.md | lead（AI） |
| 2026-12-08 | **P2a display 一頁一頁（LVGL FULL＋2×153,600 B PSRAM）**：flush 交整頁、等回執（有緩衝才更新）；輸出 loop 整頁跑 stage→submit；tile 環退役；`drv_spi` 對 PSRAM tx 加 `SPI_TRANS_DMA_USE_PSRAM`（唔加會逐筆配 32 KB internal bounce → NO_MEM）。上板 `draws=cons`、`fail=0`、`drops=0`、頁成本 stage 19 + tx 17 ms（~28 fps 上限）；`h_int 88,979`、`h_ps 7,883,128`。status §7.728 | lead（AI） |
| 2026-12-08 | **P2b：LCD 輸出 loop 搬去 render**：display抇走 `display_out`（loops 2→1，只生產整頁）；新 API `nc_display_out_bind()/step()`；render 加 loop `lcd_out`（loops 1→2，同 push 同一個任務）；CMake 只在 `NC_DISPLAY` 時 include／link `idf::display_task`（`REQUIRES ${var}` 同 `-l` 兩種寫法都失敗過）。上板：render loops=2／display loops=1、draws=cons、fail=0、drops=0、UI 互動正常；LED-only Matrix build 839.8 KB 照過、host 全綠。status §7.729 | lead（AI） |
| 2026-12-08 | **P1b 模式指令搬去效果層 action table**：新 `pixel_effect_task/nc_px_content_action.c`（0x3103/0x3105/0x3106／0xF06D／0xF06F／0xF087，table=`content`，MODE_SET/STOP 廣播 EXEC_SILENT）；paint 刪 handler／table 六條／bcast 規則，0xF06D 的 white 改用 content 自記（effect 唔再 include paint header）。上板：六條指令全通、UI 互動 draws↑ errors0 drops0、host 全綠、LED build +80 B 照過。status §7.730 | lead（AI） |
| 2026-12-08 | **P2c：面板通道 boot 歸 render（邊界收尾）**：display_start 的 panel cfg→bus→renderer install→亮度 NVS→init 抽成 `nc_display_panel_boot()`（冪等）＋teardown；render 的 `lcd_out` loop 開頭叫佢、display_start 亦叫（邊個先都只 init 一次）。撞到 varargs 地雷：log 兩個 `%s` 只傳一個參數 → 開機 rst=4 panic；修好後rst=3、`display.en=1`、bright 71、draws=cons、errors 0、render loops=2／display loops=1。host 全綠、LED-only build 照過。status §7.731 | lead（AI） |
| 2026-12-09 | **LVGL 效能矩陣報告**（docs/03_notes/lvgl-perf-20261209.md）：PARTIAL 23.1 頁/s vs FULL 12.4（1.86×）；scratch 24/60/240＝23.1/23.0/22.4（加大冇用）；雙 draw unit 只對 FULL +11%、PARTIAL 無影響；D-cache 64KB 慢 4% 且 internal 風險。量產維持 PARTIAL/24/2units/cache32。另記：benchmark 映像 h_int 8.5 KB（疑 bootloader cache 設定，待完整 flash 確認）。工具 tools/bench/{lvgl_bench.py,lvgl_matrix.sh}。status §7.732 | lead（AI） |
| 2026-12-09 | **LVGL 量產設定定案**：PARTIAL＋scratch24＋**1 draw unit**＋cache32＋64B line；實測 22.7 頁/s、stage 6.5、SPI 6.9、h_int 47.5 KB、drops/fail 0（雙 unit 只對 FULL 有益）。移除 tick 內 `lv_refr_now()`：尖峰 17–48→0.1–0.5 ms、頁率不變。事故：2 units build internal 8.5 KB → OTA `err_end_validate_fail`；以 tasks.json 暫關 lvgl_task→reboot→OTA→還原處理。報告 docs/03_notes/lvgl-perf-20261209.md、status §7.733 | lead（AI） |
| 2026-12-09 | **LVGL 改名／歸位＋純局部提交＋硬件擁有權**：任務/component/目錄/源檔 `display*` → `lvgl_task`；`render` → `render_task`；`display_renderer` 搬去 `components/sw`（軟件層）；`display_pipeline` 死碼刪除、stage 併入 `lvgl_task`；硬件只由 `render_task` boot/提交/teardown/亮度；job 結構帶 rect＋bytes＋seq＋ready；SPI 只送 dirty rect（~61 KB/頁）。上板 22.7 頁/s、h_int 47.5 KB、drops/fail 0。報告 docs/03_notes/lvgl-perf-20261209.md、status §7.734 | lead（AI） |
| 2026-12-09 | **LVGL Studio：renderdock-glass 9 頁復現重建＋四操作可用**：`targets/renderdock-glass/fw/` 由 9 份 HTML 稿重畫（obj／label＋真機字型＋hex 顏色；home 7 行選單）；刪走 8 個韌體內建重複頁、`fw.start=home`。Studio：renderer 自動選（控制面板→真 LVGL wasm、其餘→JS canvas，手動選擇保留）、`page.enter`／返回支援 fw 頁＋左右一齊切＋網址 `p=`、四掣同鍵盤共用 `simOp`（wasm 非調整中「返回」＝換頁）、deep link 任何右邊模式都跟、zh_s 入 canvas（FP4÷16）、canvas 支援 bg2／grad／bg opa。webmaster pytest **348 passed, 2 skipped**（6 個 sandbox temp ACL error）、lvgl_studio 12 passed、ui_spec 11 頁 0 err／baseline 一致；headless Chrome 9 頁全通。status §7.735 | lead（AI） |
| 2026-12-09 | **主頁放大＋滾動選單（設計＋fw 同步）**：home 頁頭頁數 28 px／標題 16 px；玻璃卡 190 px、7 行選單行高 42 px（icon 30 px、標題 16 px、狀態 chip），一屏 4 行＋第 5 行露 8 px；刪 `50 fps` chip 同底部 ★ 主控畫面／旋鈕提示／heap 98K 整行。Studio 新 canvas 功能：通用 **scroll 容器**（obj `scroll:true`，clip＋跟 focus 自動捲）＋ doc 頂層 **`focus_color`**（renderdock 9 頁全綠，對齊 wasm harness）。headless Chrome 主頁 focus 1→7 捲動／入 settings／返主控全通、wasm 靜態 4 行無爆版。status §7.736 | lead（AI） |
| 2026-12-09 | **真 LVGL wasm 重寫（通用 interpreter）**：舊 build 只有 control_panel harness，其他 8 頁靜態→Studio 被迫用 JS canvas、掣似冇用、畫面縮成 320×240。新 `sim_main.c`（emsdk 7.0.4＋LVGL 9.6）：`doc.nav` focus、**scroll 容器自動捲**、焦點框喺 `lv_layer_top()`（綠／編輯琥珀）、確認＝`postMessage` 上報 `on_press` action（`page.enter` 由 WebMaster `enterPage()` 換頁；其他交 `runAction`）、`kind:'focus'` 更新 footer；control_panel 保留輪式模式＋亮度 harness。左 pane **永遠真 LVGL（wasm）**（初版 toggle 同日移除，見下一行）、iframe canvas 注入 CSS 放大到可用尺寸（pixelated）。版本化 `static/wasm/lvgl/index_20261209b.*`（舊 20261207e 刪）、`WASM_SRC`＋script `?v=20261209d`、`lv_obj_update_layout()` 修正焦點框 0×0。webmaster pytest **13 passed**（新增 wasm 產物／export 測試），headless Chrome 9 頁真 LVGL 全通。status §7.737 | lead（AI） |
| 2026-12-09 | **LVGL Studio：移除「真 LVGL ⇄ JS canvas」切換**：用家只要真 LVGL；JS 版對照＝右邊 HTML 設計，左 pane 再畫 canvas 只會混淆。刪 `#lvglWasmToggle`＋`LV.renderer`／localStorage 選擇；`showWasm()` 第一次載入 iframe、之後換頁只 `sim_load_page`；`simOp` 四操作全入 wasm（冇 canvas fallback）；iframe 一律顯示、`.lvgl-device` 一律 `display:none`；左卡片標題「真 LVGL 模擬器」。測試改為擋 toggle 番發；`pytest test_lvgl_studio.py` 13 passed、headless Chrome 9 頁真 LVGL 全通。status §7.738 | lead（AI） |
| 2026-12-09 | **真 LVGL 文字變方格修正**：新 lv_conf 由 9.6 template 生成時 `LV_USE_FS_MEMFS` 預設 0，`lv_binfont_create_ex(buffer)` 直接 return NULL→fallback montserrat 冇 CJK→中文全方格。修：`LV_USE_FS_MEMFS 1`＋`LV_FS_MEMFS_LETTER 65`（lv_init 自動 init memfs）；重 build 版本化 `index_20261209d.*`；shell 加 `window.__lvglLog`、加 `sim_font_info()` debug。驗證三字型 line=19/14/18、控/台/A box_w 16/14/12、標題由空心方框變真筆畫；webmaster 355 passed。status §7.739 | lead（AI） |
| 2026-12-09 | **真 LVGL 動畫補回**：重寫 sim_main.c 時通用 focus helper 蓋走咗舊 harness 動畫——恢復焦點框呼吸（border opa 140↔255、700ms）＋260ms ease-out-back 滑動；control_panel 模式輪 190ms roll（label＋綠點 translate_y ±7→0）＋中間綠點 scale 256→300 脈衝；generic 頁 focus 都用 animate。版本 `index_20261209e`／`?v=20261209h`／rev h。驗證：opacity 220→192→170、frame y 28→77→114→145→136 overshoot settle、字型照舊；pytest 355 passed。status §7.740 | lead（AI） |
| 2026-12-09 | **TFT 通用化 S1（契約 v2＋控制腳抽象）**：`nc_render_bus_ops_t` 加 caps（WINDOW_CMD／FRAMEBUF／ASYNC／TE）、`set_window`／`present`／`wait_idle`、`nc_render_window_t`；SPI／I80 backend 實作，renderer 唔再砌 CASET/RASET（舊 mock fallback）；`nc_panel_ctrl_ops_t`＋`panel_ctrl_gpio.c` 把 RST／背光／LEDC 抽出，board 可換 expander／PMIC。計劃 `docs/00_pm/tft-generic-architecture.md`：render_task 係最終 buffer 交付者（display backend 下一步搬入）。verification：renderer_test 78/78、host 全綠、firmware build 0x18a1f0（+352 B）。未上板。status §7.741 | lead（AI） |
| 2026-12-09 | **TFT 改名＋型號 class**：`sw/display_renderer`→`sw/tft`；`nc_renderer_*`→`nc_tft_*`、`nc_render_bus_*`→`nc_tft_bus_*`；`st7789.c`／`st7796.c` 實作 `nc_tft_class_t`（同舊 `TFT.py` class 名），generic descriptor 留低；bus kind 避開 config 用 `NC_TFT_LINK_*`、cfg 用 `nc_tft_install_cfg_t`。host test 改名 `tft_test`（78/78）、run_all 全綠；firmware build 0x18a3a0（+432 B）。status §7.742 | lead（AI） |
| 2026-12-09 | **TFT S2a：display backend 搬入 render_task＋雙頁 ring（上板）**：`lvgl_task` 只生產頁面 job（2 個整頁 PSRAM slot＋queue，唔等完成）；`render_task/nc_display_backend.c` 接管 panel boot／stage 鏈（`nc_disp_stage` 搬入 `sw/tft`）／OSD overlay／背光／`nc_tft_submit`；新 `nc_display_out.h` 契約（`nc_display_page_take/done/note_stages/take_brightness`）。`drv_spi` 對 PSRAM 來源加 **16 KB internal DMA bounce**——真機雙頁並行時 `spi_master DMA TX underflow` 令 294/704 頁（42%）報廢，修後 fail=0。A/B（同板同 UI、各 3 次）：滾動 **13.4→18.5 頁/s（+38%）**、靜止 **14.1→20.6（+46%）**；`h_int` 48.5→31.6 KB（最終 lazy bounce 30.9）；host 41/41、build 0x18a5f0；S2 之下 OTA `END ok`。同時補回 display-only build（production CP-F，pixel=n）的 **LCD-only render task**（之前冇人 boot 面板）——production OTA 驗 `en=1/fail=0`。status §7.743 | lead（AI） |
| 2026-12-09 | **每任務 CPU 量測**：`status rt` 在 `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y` 時加 `rt_us`＋每任務 `run`（累計 µs；u32／esp_timer 1 MHz）；ModeTest project 開（production 唔開）；新 `tools/bench/cpu_tasks.py` 兩次取樣算 `%core`／`%total`（分母＝所有任務 delta 總和＝兩核容量）。實測 CP-F（10 s）：control panel 靜止兩核 79.3% 忙（`lvgl_loop` 53.1%／`swdraw` 52.3%／`lcd_out` 40.1% of one core）、旋鈕注入 85.4%（`decode0` 1.3→5.4%）、靜態 settings 頁只 3.6%（0 頁）→ 成本來自持續 invalidation，唔係管線本身。報告 docs/03_notes/cpu-profile-20261209.md、status §7.744 | lead（AI） |
| 2026-12-09 | **stage 鏈修正：brightness 100% no-op**：量 CPU 時發現 `lcd_out` 24.86 ms/頁，拆帳 stage 15.73（fmt swap＋brightness identity LUT 兩個 full pass）＋out 13.78（SPI polling 10.73＋bounce）。`nc_disp_stage_brightness(100)` 改 `process_noop`（identity 唔使做）。真機（253 頁、107 KB）：stage **15.73→4.24 ms/頁**、`lcd_out` CPU **24.86→15.72 ms/頁**、佔核 **58.7→38.9%**；頁率 23.6→24.8（總 CPU 仍飽和）。剩 out 13.9 ms 主要係 SPI busy-wait，下一步 S2b async。host 41/41、production 0x1720e0／ModeTest 0x18a7f0。status §7.745、cpu-profile §2.5 | lead（AI） |
| 2026-12-09 | **SPI data 改 interrupt queue（線路時間唔再計 CPU）**：`nc_spi_dev_frame()` 的 data chunk 由 `spi_device_polling_transmit()`（IDF 內部 `while(!usr_is_done)` busy-wait）改成 `spi_device_queue_trans()`＋`spi_device_get_trans_result()`（block 等完成、CPU 0）；command phase 仍 polling。真機（10.2 s、兩次）：`lcd_out` CPU/頁 **15.72→3.63 ms**、佔核 **38.9→13.7%**、頁率 **24.8→38.2 頁/s**、兩核忙 **78.9→71.5%**；`out_avg` wall 仍 8.49 ms（線路時間存在但唔計 CPU）；fail／underflow 0。host 41/41、production 0x1723c0、bare 0x136200、ModeTest 0x18aaf0。status §7.746、cpu-profile §2.6 | lead（AI） |
| 2026-12-09 | **實驗：lcd_encode／lcd_out 分層＋SPI chunk streaming**：新 `lcd_encode` OS task（`NC_TASK_LOOPS_MAX` 2→3）將 PSRAM 頁逐 8 KB band copy 入 internal＋stage；`lcd_out` 只 `nc_tft_frames_begin/chunk/end`（窗口＋DMA＋reclaim）。`drv_spi` 加 streaming（acquire＋RAMWR、chunk queue→block、CS 保持），tft 加 frames API；I80 未實作 streaming 會退回逐 band submit。真機（10.22 s、244 頁、107 KB）：`lcd_out` **3.8% core／1.60 ms/頁**（S2a 58.7%／24.86、async 13.7%／3.63）；`lcd_encode` 10.4%／4.37 ms；合計 14.2%；fail=0、underflow 0；`h_int 21.2 KB`。限制：未抽 generic source（LVGL job 仍專用）、display-only 未搬、未接節拍。status §7.747、cpu-profile §2.7 | lead（AI） |
| 2026-12-09 | **頁大小分佈＋剩餘資源**：`status pages` 加 7 bucket 直方圖（pages／bytes／stage／out，cumulative）＋`tools/bench/page_sizes.py`。真機（20 s）：idle 442 頁／21.9 頁/s／2.32 MB/s，93% 係 112.5 KB 大頁，細頁（<4 KB）只 4.5% 頁數但每 KB 貴 3–10 倍（固定 ~0.45 ms/頁）；scroll 399 頁全 112.5 KB；全屏 153.6 KB out 17.81 ms（wire floor 15.36）、render CPU 2.27 ms/頁、encode 6.54 ms/頁。剩餘：兩核 25.9% idle（core0 15%／core1 49.5%）、h_int 17.2 KB（production ~98 KB）、PSRAM 7.73 MB、SPI 80 MHz 上限 10 MB/s（全屏 30 fps 46%、50 fps 77%、60 fps 92%）。status §7.748 | lead（AI） |
| 2026-12-10 | **UI 框架第一批**：`ui.json` 全域（start／refresh／cache／categories）＋pages/*.json 自動 glob；新 `nc_ui_registry.c`（embedded＋FAT `/ui/pages` scan、FAT 覆蓋、category、gen）；`ui.pages`／`ui.categories` provider；`category.enter`＋category 模板；launcher 改 categories；開機頁 `/ui/start`→`ui.json.start`→`project.start`。真機：FAT 放 page 1 秒內自動入 Home／Category；ui.json.start 可開機入 launcher／control_panel；status pages=registry count。未做：page cache／command descriptor／representation cache／clock。status §7.749、docs/lvgl-ui-framework.md | lead（AI） |
| 2026-12-10 | **UI command descriptor**：page JSON `on_press` 可直接寫 `{cmd,data}`（或 1–4 steps array），唔使先包 action；`data` 支援 literal／self.value／item.id／state:<key>；新 `nc4_bus_local_send()`（pack→nctx push）；main 綁 local bus；`ui_spec.py` 驗 cmd/data。真機 lab_cmd errors=0。限制：target／白名單／schema 未做。status §7.750 | lead（AI） |
| 2026-12-10 | **Representation cache**：新 `sys/nc_cache`（32B header、CRC、atomic tmp/rename/.bak、codec=none）＋UI registry metadata cache `/data/cache/ui_registry.ncr`（fingerprint=page JSON name/mtime/size＋ui.json；hit decode 2.5KB vs ~100KB JSON；corrupt 自動刪／重建）。真機 12 頁 2,484B；加頁→2,688B／reboot hit；亂碼 cache→header CRC 擋、scan 重建。`tools/cache_admin.py` 可檢查。現有 schedule/pixel/names/modes 保留自己格式。status §7.751 | lead（AI） |
| 2026-12-10 | **nc_clock 時間源**：`sys/nc_clock`（`now_us` read-only hardware counter＋render beat seqlock snapshot）；render `render_tick`（20ms）publish；`status clock`。真機 tick 378→521/2.87s≈50Hz、age 0–10ms、interval 20,000us。未做 timer 表／due event queue。status §7.752 | lead（AI） |
| 2026-12-10 | **Render timer 表**：`nc_timer_add/cancel`、`nc_timer_tick`（render beat 掃 absolute due）、event ring `nc_timer_take_due`、24/32 上限、`status clock.timer`；dev `timer.test 500` 真機 events=1/active=0。未做 JSON timers／page-scoped／consumer。status §7.753 | lead（AI） |
| 2026-12-10 | **Page JSON timers**：`timers:[{after/every,action,arg}]`（≤8、≥50ms）；load 時 nc_timer_add、page_reset cancel；UI tick drain→nc_ui_action_call；ui_spec 驗證。真機 lab_timer after 1s→page.home 成功。限制：固定 interval、動態時間仍用 provider/behavior。status §7.754 | lead（AI） |
| 2026-12-10 | **UI 框架本輪收貨**：四項指定（兩種 JSON／導航自動登記／`nc_cache`＋registry cache／command 動態參數）全部落地，另加開機頁、nc_clock、render timer、page JSON timers。真機 launcher 12 頁 errors 0、cache 2,484B hit、clock 50Hz、timer events=1。下一階段：page cache／behavior 分層、compiled page cache、command target/whitelist。status §7.755 | lead（AI） |
| 2026-12-10 | **Seed 精簡（用家定案）**：UI／pixel 只開目錄（`/ui`、`/ui/pages`、`/ui/fonts`、`/pixel/{effects,map,modes}`）＋`/pixel/registry.json` 內容 `{}`；刪所有 README／`effects.json` 空殼／`/ui/ui.json` seed（UI 用內嵌 fallback）；main CMake 移除 `_preset_ui`。ModeTest／production／bare 建置 OK、host 41/41；未上板（換韌體會清 /data）。status §7.762、contracts §6 | lead（AI） |
| 2026-12-11 | **Seed 修正（可用性）**：恢復 `/ui/ui.json`（552B 全域設定）＋每個空目錄 0-byte `.keep`（`/ui/pages`、`/ui/fonts`、`/pixel/{effects,map,modes}`、`/tasks`），令 WebMaster manifest 見到目錄；`/pixel/registry.json` 仍 `{}` 3B；scanner 不讀 `.keep`。真機 0x9830 OTA 31.58s，manifest 見到全部；UI launcher 12 頁 errors 0。status §7.763、contracts §6 | lead（AI） |
| 2026-12-11 | **移除 `.keep`，WebMaster known-dir 顯示空目錄**：用家定案 .keep 不需要；seed 只剩 `/pixel/registry.json` `{}`＋`/ui/ui.json`；`40-files.js` 加 `KNOWN_DIRS`（ui/pages/fonts、pixel/effects/map/modes、tasks）令空目錄在檔案頁可見，index JS version 20261211a。待 build／上板。status §7.764 | lead（AI） |
| 2026-12-11 | **IDE 樹補骨架目錄＋資料夾上載**：`80-ide.js` 加 `IDE_KNOWN_DIRS`／`ideEnsureDir()`，空目錄在 IDE 檔案樹可見；點資料夾設 `state.ideCwd`，`ideUpload()` 寫入該目錄（之前一律 `/檔名`）。`index` `80-ide.js?v=20261211b`。WebMaster hard refresh 後實測見到 ui/fonts、pages、pixel/effects、map、modes、tasks。無 firmware 改動。status §7.765 | lead（AI） |
| 2026-12-11 | **registry 基礎設定**：`/pixel/registry.json` seed 由 `{}` 改成 explicit `version/auto_play:false/on_end:loop/hold_ms:0/list:[]`（91 B），即使冇模式都見到關閉／結尾設定；仍無 .keep。真機 OTA 31.50s，manifest 91 B；UI launcher 12 頁 errors0。status §7.766 | lead（AI） |
| 2026-12-11 | **Home 改回單層**：launcher `items` 由 `ui.categories` 改回 `ui.pages`、count `ui.pages.count`、on_press `page.enter`；build launcher 前清 category filter；category 模板／action 保留 hidden 可選，預設導航不再兩層。建置／host 41/41／ui_spec PASS；baseline 待更新。status §7.767 | lead（AI） |
| 2026-12-11 | **Home 還原 renderdock 視覺**：28px 圓圈、y42/h190 玻璃卡＋shadow、row_h44（高42/gap2/pad6）、30×30 accent icon tile、標題x46/描述y25；registry/item 加 accent（cache v2）；list 加 pad/row_opa/row_bg/row_radius/icon_tile。真機 launcher nav10 errors0。仍差設計稿的 per-row chip／7頁硬編碼；目前自動10頁。status §7.768 | lead（AI） |
| 2026-12-11 | **Home 顏色／動畫／scrollbar**：page accent 改 renderdock 霓虹色（0x42C2FF／F5A83C／6D5BD0／3DDC97／AEB6C4／B18CFF）；page `focus_color` 解析（launcher 0x3DDC97）；list focus scroll `LV_ANIM_ON`；list `LV_SCROLLBAR_MODE_OFF`；registry cache v2 加 accent。真機 nav10 errors0。未做 per-row chip。status §7.769 | lead（AI） |
| 2026-12-11 | **Focus 選取框動畫**：`focus_apply` 改 150ms ease-out outline width/pad/opa 展開＋fade in；每次 focus 先 cancel 舊 anim／清所有 nav；page_reset 對 nav `lv_anim_delete` 防 UAF；保留 scroll `LV_ANIM_ON`。真機 nav10 errors0。未做跨行 moving frame。status §7.770 | lead（AI） |
| 2026-12-11 | **Launcher 移動 focus frame＋CP back 修復**：launcher 用 list box child 的單一 frame，focus 切換 160ms ease-out 由上一行移到新行（跟 scroll）；`nc_ui_page_back` CP 非 edit 時 fall through history，history=0 fallback launcher；`nc_ui_exit` 不再卡死。真機進入 CP→back 返 launcher（history 1→0、nav10 errors0）。status §7.771 | lead（AI） |
| 2026-12-11 | **模式投喂接收端**：實作 `0x3102`／`0x3108` feed handlers（`fill_known`＋`set_remote`／`set_remote_name`，source LOCAL 忽略）；板上 0x3101 原本 0 筆，feed 2 筆＋detail 後 query 返 2 筆／名／4000ms。未做正式預設清單、host test、WebMaster feeder。status §7.772、mode-catalog §10、commands §1.1.3b | lead（AI） |
| 2026-12-11 | **CP 藍框／中文方格**：control_panel 的 generic nav 藍色 outline 同自訂綠框重疊 → `s_cp_page` 抑制 + `nav:[]`；mode_prev/cur/next＋timer_chip 由 numS/numM（Montserrat）改 `zh`（CJK+ASCII），修中文 mode 名 tofu。真機 CP nav0 errors0。status §7.773 | lead（AI） |
| 2026-12-11 | **Feed 後 manifest／CP 時間／燈效亮度**：WebMaster feed timeout 後自動 FILE_SCAN；CP timer 無 pixel 時 fallback 目錄 steps（4000ms→00:04）；CP brightness 由 disp.brightness 改 pixel.brightness（0..31）＋pixel.brightness.set（engine gain；CP-F 無 engine 只更新 state，不改螢幕）。真機 manifest 見 modes.ncst、timer 00:04、action log 10/31。status §7.774 | lead（AI） |
| 2026-12-11 | **計時 chip 去重**：CP timer chip 由 mode 名改成狀態（待機／倒數中／計時中／暫停／停止），模式名只在模式卡；真機 timer 00:04、chip 待機。status §7.775 | lead（AI） |
| 2026-12-11 | **Mode JSON 開機 watcher**：`sys/mode` 獨立掃 `/pixel/modes/*.json`（開機＋每 2s fingerprint），有檔 `set_local`（覆蓋 feed；steps 先用 maxF）、刪光 `clear`（source none）；`feed_accept` local 0 筆仍可 feed。真機：上傳 id9 → 0x0109；刪 → 0；再 feed 4 筆成功。status §7.776、mode-catalog §6 | lead（AI） |
| 2026-12-11 | **更新開機流程圖**：`tools/boot_diagram.py` 重寫為 B01–B11×State manager 資料層（S1 FAT index／S2 JSON domains／S3 .nce/.nct／write-back 邊界）；輸出 boot.svg＋PNG。status §7.777 | lead（AI） |
| 2026-12-11 | **State manager FAT index Phase 1**：新增 `nc_state_files`（boot／2s tick／gen／notify，只 path/kind/size/mtime，96 entries）；main B02 boot、file_action tick；mode catalog local scan 改讀 index，不再自己掃 `/pixel/modes`；`.json/.nce/.nct` 都 index、不 parse。Host stateFiles_test；真機 8→11（json9/nce1/nct1）→刪回 8，mode local/feed 正常。Phase 2/3 未做。status §7.778、state-file-plan | lead（AI） |
| 2026-12-11 | **State index Phase 2a（UI registry）**：`scan_fat`／fingerprint 改讀 `nc_state_files` 的 `/data/ui/pages` entries；tick 跟 state gen，移除 1s opendir。真機上傳 lab.json → UI 12→13、刪→12、errors0；state files 8→9→8。Host 全過。Phase 2b pixel effects/map 未接。status §7.779、state-file-plan | lead（AI） |
| 2026-12-11 | **State index Phase 2b-1（pixel effects）**：`nc_px_asset_scan_names`＋`nc_px_layer_load_all_effects`；pixel_paint content_reload 由 state index 取 `/pixel/effects` basenames，空則 fallback 舊 scan。map/modes 未接；CP-F 冇 pixel task，未上板驗證 branch；build/host 全過。status §7.780、state-file-plan | lead（AI） |
| 2026-12-11 | **State index Phase 2b-2（pixel map/modes）**：`nc_px_map_scan_names`／`nc_px_mode_scan_names`＋`nc_px_layer_load_all_files`；pixel_paint 由 state index 收 effects/map/modes basenames，全空 fallback。Host pxScan 加 case；全 host 過；build 全過。CP-F 冇 pixel task 未上板。status §7.781、plan Phase 2b 完成 | lead（AI） |
| 2026-12-11 | **State index Phase 3a（ncm paths）**：`nc_mod_scan_paths(paths,n,out)` 由 caller 給 `.nce/.nct`，ncm 唔再 opendir；host mod_test 加 case。Firmware 未接 boot caller，effect/task manager 仍未建立；Phase 3b 待定。status §7.782、plan | lead（AI） |
| 2026-12-11 | **Phase 3b test boot shape probe**：`NC_ENABLE_TESTS` 下 main B02 由 state index 收 `.nce/.nct` → `nc_mod_scan_paths()`，只 probe/log，不 load/start；production/bare 不編 ncm。`--tests` build OK、production/bare OK、host 全過。真機 test image OTA 後 status timeout，未確認 runtime log；待 reset 再驗。status §7.783、plan | lead（AI） |
| 2026-12-11 | **ncm test image 分區錯配＋恢復**：app-only `--tests` flash 寫 0x20000，板上 app 在 0x26000 → 板無回應。停 WebMaster、full flash production 分割表／app，再 full flash ModeTest 恢復；display en1、12 pages、errors0。Phase 3b ncm runtime 仍未驗證；test image 要 `--full` 或同 layout OTA。status §7.784 | lead（AI） |
| 2026-12-11 | **Phase 2b 驗收（partial）**：ModeTest 上傳 effects/map/modes/registry；state files 8→11、mode catalog local 1（0x0101 demo_eyes）、UI 12 pages errors0。`0xF06F` queued 但 pixel reload 未 consume，mode.state=2；屬 ModeTest 已知 paint 問題，pixel named loader 未驗。status §7.785 | lead（AI） |
| 2026-12-11 | **Phase 2b 另 project 驗收失敗**：no-display ModeTest 只見 content_loop take_reload，冇 content_start/pixel_tree；Matrix-Show 全燒 CP-F 後 NC4 無回應，已 usb_reset full flash 恢復 ModeTest（display1/12 pages/errors0）。pixel runtime 仍 blocked；需修 on_start 或真正 LED 板。status §7.786 | lead（AI） |
| 2026-12-12 | **GPIO3 16×16 RMT 嘗試**：wiring/driver/sdkconfig 加 RMT GPIO3、256px GRB；plan 有 rmt.prd，但 render_task start_err=-1、px_start 冇 log；display true/false 都一樣。全部 revert，full flash 恢復 ModeTest（display1/12 pages/errors0）。status §7.787 | lead（AI） |
| 2026-12-12 | **no-display ModeTest 四層 PASS；GPIO3 RMT FAIL**：display=false+mock 時 render_task 起、push 有；0xF06D 回 demo_eyes/n=2，證明 state-index modes/map 載入。同一 build 加 RMT GPIO3 後 render_task start_err=-1、冇 push/px_start，矩陣未亮。已 revert，full flash 恢復 ModeTest（display1/12/0）。status §7.788 | lead（AI） |
| 2026-12-12 | **GPIO3 改 I80 測試 FAIL**：I80 GPIO3 sparse direct、256px LED_WS2812、display=false；plan 有 i80.prd 但 render_task start_err=-1、冇 push；同 RMT 一樣，mock 才正常。已 revert，full flash 恢復 ModeTest（display1/12/0）。問題在任何非 mock backend 的 render_task start。status §7.789 | lead（AI） |
| 2026-12-12 | **I80 GPIO3 render PASS／content 未出 frame**：display=true + I80 加診斷，0xF081 started1/stage100/frames99；push 有跑。但 0xF06D 只 queued、0x3103 mode_id0、0xF06B nodata，paint 仍 fallback。已 revert，full flash 恢復 ModeTest（display1/12/0）。status §7.790 | lead（AI） |
| 2026-12-12 | **I80 白色 fallback 實驗**：暫改 fallback 全白，I80 frames 97+；0x3103 仍 0、0xF06B nodata；未收到現場視覺確認。已 revert，full flash 恢復 ModeTest（display1/12/0）。status §7.791 | lead（AI） |
| 2026-12-12 | **Control panel 預覽倒數**：唔加新頁，現有 timer 在冇 pixel steps 時用 mode catalog 總長＋wall clock 倒數；實機 00:10→00:01、bar 276→27、errors0。`ready:0`，真正 content apply 仍未通。status §7.792 | lead（AI） |
| 2026-12-12 | **Control panel 平滑倒數＋假播放**：bar 改 ms 計，不再一秒跳一格；paint 未 ready 時 content 以 mode catalog steps 每 interval 推進（假播放、不輸出），0x3103 steps/remaining 有進度。實機 control_panel/12 pages/errors0。status §7.793 | lead（AI） |
| 2026-12-10 | **換韌體改成 factory reset（恢復 2026-11-11 之前的語義）**：用家指正「每次開機檢查係咪第一次，係就清一次」——重查發現 `769d0c39` 把「`fw_hash` 變 → FORMAT_PENDING」改成「保留 data、只補缺檔」，`nc_boot.h` 註解卻仍寫舊政策。改回：`nc_boot_init()` 見到 `fw_hash` 變（且已 provisioned）就落 FORMAT_PENDING，下次開機抹 `/data` 再 seed。同步修正 `main.c` 兩處註解、`contracts.md` §6、`glossary.md`、`hw-pwm-uart.md`、status 舊節加指針。驗證：native build → OTA → `status storage.boot={prov:1,fmtq:0,fw_new:0}`、`fmt=0`（本次有抹）、/data 重 seed、UI pages 12 errors 0。代價：WiFi 憑證／pixel 資產／state 一併清。status §7.756 | lead（AI） |
| 2026-12-10 | **`/ui`／`/pixel` 開機框架**：`seed_dirs()` 加 `/ui`、`/ui/pages`、`/ui/fonts`；`seed_presets()` 補 `/ui/ui.json`（內嵌預設原文，weak `nc_ui_global_json`）＋`/pixel/registry.json`（空清單骨架），`seed_bytes` 缺檔才寫。真機：清 /data 後 8→10 檔、`/ui/pages` 熱載入 12→13→12、`/pixel/modes` 可寫、`errors=0`。status §7.757 | lead（AI） |
| 2026-12-10 | **`/pixel` 三個子夾＋`/ui` 各加說明**（用家指正）：`k_frame_files[]` 表驅動 seed —— `/pixel/registry.json`、`/pixel/effects/effects.json`（空殼）、`/pixel/{effects,map,modes}/README.md`（各夾角色＋可複製範例）、`/ui/{pages,fonts}/README.md`。掃描器只讀 `*.json`／`*.nce`，README 唔會被當內容。真機：清 /data 後 **16 檔**、UI 仍 pages 12 errors 0。過程撞到 OTA WRITE 超時 → `0x2205 ABORT` 後重推成功（31.77 s）。status §7.757 | lead（AI） |
| 2026-12-10 | **預設形狀統一（系統層）**：用家指正「所有 project 的預設要一樣」。骨架全部住 `main.c`；project 只決定 `/config` 內容。修掉唯一不一致：`/ui/ui.json` 由 weak `nc_ui_global_json()`（只 display build 有）改成 **main 嵌入 repo 全域 `ui_design/ui.json`**（CMake `_preset_ui`）。驗證：Matrix（非 display）建置 OK、image 內 `"page_cache"`×1 證明嵌入；CP-F 16 檔、`ui.json` 565 B 同原檔 byte 相同。status §7.757 | lead（AI） |
| 2026-12-10 | **開機直入重頁**：`nc_ui_load()` 由 `on_start` 延後到 loop 第二個 tick（`nc_ui_init()` 留 on_start；第一版連 init 一齊搬 → `rst=4` panic，已回滾重做）；`NC_LVGL_SCRATCH_LINES` 24→12、`LCD_BAND_SLOTS` 3→2。真機：開機直入 `control_panel`、`h_int 6,959 B`、上傳／旋鈕可用、19.5 頁/s、`drops/fail=0`。status §7.758 | lead（AI） |
| 2026-12-10 | **WebMaster 重啟按鈕**：頂部 `⟳ 重啟`＋IDE「儲存＋重啟」；共用 `rebootDevice()`（送 `/api/reboot` 後自動 poll 重連 40 s）、`ideSaveReboot()` 儲存失敗唔重啟。實測按鈕→板子重開。status §7.758 | lead（AI） |
| 2026-12-10 | **NC4 方向模型定案**：幀冇 source、回覆去 `master_cid` → **slave 唔可以主動查詢**；master 可主動**投喂**——**沿用 `0x3102`／`0x3108` 反向單播推**（用家定案盡量唔加新指令；已定案未實作；接收端清單收斂＋冪等）（§6.1、commands.md §1.1.3／1.1.3b、frame.md §1.1、mode-catalog.md §10） | lead（AI） |
