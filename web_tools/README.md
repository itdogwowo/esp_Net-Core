# ESP WebMaster（網頁工具，全部喺呢個資料夾）

獨立嘅 ESP 專用 NC4 工作臺（唔依賴 mp_Net-Core）。UI 跟 `mp_Tools` 的 workbench 版面：
左邊 activity rail、頂部 device strip、左側裝置面板、底部終端／活動、status bar。

**核心設計：一個 server 可以同時連多台裝置；每台由 server 獨佔自己嗰條序列埠，
Web UI 同 AI 都經同一個 API 讀同一份 log／activity。**
所以唔會再出現「你連咗我就連唔到」或者「兩邊各自開 COM port 搶線」；
亦唔需要為第二塊板再開一個 server。UI 用 header 的 device selector 切換；
AI 用 `POST /api/select` 切 active，讀指定裝置 log 再加 `device=`。
人用瀏覽器、AI 用 REST（帶 `X-Actor: ai`）。

## 呢個資料夾有咩

網頁工具**全部收喺 `web_tools/`**；repo 根只留建置工具（`make.py`／`build.sh`／`make.bat`）。

```text
web_tools/
├─ README.md               ← 你在這裡（唯一入口文件）
├─ settings.json           ★ 基礎數值（port／host／預設連邊個裝置／esptool／UI 首頁）
├─ settings.local.json     ★ 只係我部機的覆寫（選用，gitignore）
├─ WebMaster.bat           Windows 雙擊開（→ web.ps1）
├─ web.ps1                 Windows 完整啟動器
├─ web.sh                  macOS／Linux 一鍵開
├─ run_web.sh              Linux 通用入口（用絕對路徑叫 web.sh）
├─ WebMaster.command       macOS 雙擊開
└─ webmaster/              ← server ＋ 前端（唔應該直接雙擊呢度）
   ├─ settings.py          讀設定／驗證／合併（＋內建預設池）
   ├─ run.py  launch.py    起 server／自動建 venv
   ├─ server.py            REST／WS
   ├─ scripts.py           啟動腳本清單（「啟動」頁的來源）
   ├─ formatting.py        JSON 格式化（server 係唯一真相）
   ├─ container.py         .nct／.nce／.nca 容器解析
   ├─ files.py link.py nc4.py sim.py flash.py ota.py recover.py events.py
   ├─ env.py               環境自檢＋安裝（doctor／IDF）
   ├─ console.py           Windows 控制台編碼保護（cp950）
   ├─ static/
   │  ├─ index.html        外殼＋樣式（單頁）
   │  ├─ style.css
   │  └─ js/               24 個模組（見下面「前端結構」，零 build step）
├─ wasm/                  ← 真 LVGL 模擬器 source（sim_main.c／CMakeLists.txt／shell.html）＋重建 README
│  └─ wb/                 ← 本機 wasm build 沙盒（emsdk／lv_web／log；gitignored、~2.4 GB；只為重建）
├─ tests/               pytest（425 個：424 passed ＋ 1 skipped；見下面「測試」）
   ├─ requirements.txt     執行期依賴
   └─ .simfs/  .venv/      ← 生成物（gitignore）
```

> **設定檔為咩放喺 `web_tools/` 而唔係 `webmaster/`**：改 port／預設裝置係
> 「打開工具」那一層的事，你打開 `web_tools/` 就應該見到，唔需要入程式目錄搵。
> 程式入面只有**預設池**（`settings.py` 的 `DEFAULTS`），冇填的 key 就落返預設。

## 設定檔（基礎數值）

所有「數字／開關」集中喺 **`web_tools/settings.json`**（同啟動器同層），
唔再散落喺 shell、PowerShell、Python 三處各有各預設（以前改咗設定但仍然報
8011 被佔用，就係咁嚟）。

**可以只寫你想改的 key**——其餘自動落返程式的預設池（深層合併）：

```jsonc
// web_tools/settings.json（節錄；完整的檔有註解）
{
  "server": {
    "host": "127.0.0.1",
    "port": 8011,          // HTTP port
    "auto_port": true,     // ★ port 被佔用 → 自動揀下一個（唔會卡住啟動）
    "auto_port_scan": 20,  //   最多試幾個
    "open_browser": true,  //   啟動後開瀏覽器
    "log_level": "info"
  },
  "device": {
    // "auto" = 自動連插住嘅真板（搵唔到就唔連，唔會偷偷開模擬）
    // "sim" / "COM13" / "/dev/cu.usbmodem…" / null（開 UI 自己揀）
    "autoconnect": "auto",
    "prefer_port": null,   // auto 時優先揀呢個埠（例如 "COM20"）
    "baud": 115200,
    "sim_dir": null
  },
  "flash": {               // 固件頁 ESPTOOL 卡的預設值
    "esptool_chip": "",    // 空 = 自動判斷
    "esptool_baud": 460800,
    "esptool_before": "usb_reset",
    "esptool_offset": "0x0"
  },
  "ui": { "default_view": "launch" }   // 冇 hash 時開邊一頁
}
```

只改 port 就寫咁多就夠：

```jsonc
{ "server": { "port": 8020 } }   // 其餘全部照預設池
```

**優先次序：命令列 > `settings.local.json` > `settings.json` > 程式內建預設池。**

| 想做 | 點做 |
|---|---|
| 改 port | 改 `server.port`（或者 `--port 8011`；命令列永遠贏） |
| 唔想自動換 port | `"auto_port": false` → 被佔用會直接報錯並提示換埠 |
| 開機就連真板 | 預設就係 `"autoconnect": "auto"`：自動揀插住的 ESP（VID 白名單），冇板就唔連 |
| 固定一個埠 | `"autoconnect": "COM20"`，或者 `"prefer_port": "COM20"` |
| 想用模擬 | `"autoconnect": "sim"`（或者啟動時 `--sim`） |
| 只係我部機唔同 | 開 `web_tools/settings.local.json` 寫覆寫（**唔入 git**） |
| 睇而家真正生效 | `python run.py --print-config` 或 UI「啟動」頁的**目前設定**卡 |
| 重設成預設 | `python run.py --write-config --force` |

**壞值要大聲**：打錯 key 名／型別錯／port 超出範圍 → 直接報錯並指出係邊個 key 同邊個檔
（`server.port` 收到 `"8011"` 會即刻講，唔會靜靜用 8011）。未知的 key 只警告
（一路容忍 `_comment` 之類）。環境變數 `ESPWM_PORT`／`ESPWM_HOST`／
`ESPWM_AUTOCONNECT`／`ESPWM_LOG_LEVEL` 亦可以覆寫。

## 啟動（最簡單）

**先揀你部機嘅平台**——同一件事每個平台都有一個專屬檔，唔會再用錯。

| 平台 | 開網頁工作臺（`web_tools/` 內） | 建置／燒錄（repo 根） |
|---|---|---|
| **Windows** | 雙擊 **`WebMaster.bat`**（或 `web.ps1`） | `make.bat doctor`／`make.bat build s3` |
| **macOS** | 雙擊 **`WebMaster.command`**（或 `./web.sh`） | `./build.sh doctor`／`./build.sh build s3` |
| **Linux** | `./web.sh`（或 `./run_web.sh`） | `./build.sh …` |

```powershell
# 由 repo 根跑（Windows）：雙擊 web_tools\WebMaster.bat 就係最快路徑
.\web_tools\web.ps1                         # 模擬裝置（免硬件）＋開瀏覽器
.\web_tools\web.ps1 -Serial COM13           # 真板（S3 原生 USB CDC）
.\web_tools\web.ps1 -Serial COM13 -Port 8011 -AutoPort
.\web_tools\web.ps1 -Fresh                  # venv 壞咗：刪掉重建
```

```bash
# 由 repo 根跑（macOS／Linux）
./web_tools/web.sh                 # 自動建 venv＋裝 deps＋開瀏覽器（預設 port 8011）
./web_tools/web.sh --sim           # 用模擬裝置，唔使板
./web_tools/web.sh --serial /dev/cu.usbmodemXXXX --port 8011
```

- **`WebMaster.bat` 唔會要你改 ExecutionPolicy**：佢只揀一個 Python（`py -3` → `python` → `python3`）
  再交棒俾 `web.ps1`（`-ExecutionPolicy Bypass` 只作用於該次 Process）。
  `.bat` 刻意保持純 ASCII——cmd.exe 用主控台代碼頁解 `.bat`，UTF-8 中文會變亂碼甚至爆語法；
  中文訊息全部由 `web.ps1`（UTF-8 + BOM）輸出。
- **launcher 唔再自己寫死 port／`--open`**：佢只把你明確俾的參數轉交 `run.py`，
  其餘全部跟 `settings.json`。所以改完設定檔，用返同一個雙擊檔就會生效。
  （`web.ps1` 會先用 `run.py --print-config` 印一行「設定檔：port=… autoconnect=…」，
  方便一眼確認讀到邊個檔。）
- Windows 第一次跑會建 `web_tools\webmaster\.venv` 並 `pip install -r requirements.txt`
  （用 `--no-cache-dir`：本機 pip 快取目錄可能被 ACL 鎖住，寫 wheel 快取會令整個 install 失敗）。
- 手動（任何平台，已有 deps）：

```bash
cd web_tools/webmaster
python run.py --port 8012 --sim   # 第二個 sim server（唔碰 8011 真板連線）
python run.py --serial COM13 --port 8011 --open
python run.py --print-config        # 睇實際設定（唔會起 server）
```

瀏覽器開 `http://127.0.0.1:8011/`（或者 `--print-config` 見到的那個 port）。

## 真板優先（唔會偷偷開模擬）

`device.autoconnect` 預設 **`"auto"`**。啟動時會**掃一次**序列埠，然後揀一塊板連上去。

### 掃描做咩、唔做咩

| | 內容 |
|---|---|
| **會** | 讀 `serial.tools.list_ports.comports()` 的**中繼資料**（埠名、description、VID／PID、序列號）。Windows 上是問 SetupAPI／registry，**幾十毫秒**、一次性。 |
| **唔會** | **唔會逐個埠開一次試**。開埠會打斷板上正在跑的程式，也可能搶走別的程式（Arduino 監控／PuTTY）正在用的連線。真正開埠只會開最後揀中的那一個。 |
| **判斷** | 只認有 VID 的 USB 序列，白名單 `0x303A`(Espressif 原生 USB)／`0x10C4`(CP210x)／`0x1A86`(CH34x)／`0x0403`(FTDI)／`0x1B4F`／`0x2341`；**排除** Intel AMT SOL、藍牙 SPP（有 VID 都排除）、冇 VID 的虛擬埠。 |
| **排序** | Espressif 原生 USB 優先，其後按埠名。想指定就用 `device.prefer_port` 或 `--serial`。 |
| **揀唔到** | **唔連**（唔會 fallback 模擬）；log 會列出每個被跳過的原因。 |

### 啟動時你會見到

```text
[esp_webmaster] 掃描序列埠：共 4 個 -> 疑似板 1 個（只讀 USB 中繼資料，唔會逐個開埠試）
[esp_webmaster]    選中 COM20（Espressif 303A:1001）
[esp_webmaster]    跳過：COM3=Intel AMT SOL、COM32=藍牙序列埠、COM33=藍牙序列埠
```

插了兩塊板時會多一行「另一個板 COM21（CP210x）—— 要指定就 --serial COM21」。
冇板時只有掃描行＋「（冇疑似板：確認 USB 線插好、板有電、驅動正常）」。

想**只看偵測結果、唔起 server**：

```bash
python run.py --list-ports
# 或
curl -s http://127.0.0.1:8011/api/ports | python -m json.tool
# → data[].board=true / suggested="COM20"
```

UI 用同一套判斷（`/api/ports` 的 `board`／`suggested`）：真板有 **★**、排最前、
下拉預設選中佢；「模擬」按鈕寫明 **模擬（無硬件）**，裝置下拉顯示「模擬裝置（無硬件）」
唔會再同真板撈亂。

## 頁面

| 頁 | 內容 |
|---|---|
| ⚙ 設備 | sys / storage / log；接管／交還 FAT、重建 FAT、除錯 log、重啟 |
| **⌨ IDE** | **檔案頁已併入這裡**：樹狀總管＋多 tab＋CodeMirror（JSON/C/Python/XML/Markdown/Shell）＋JSON lint／格式化／主題；開檔／新檔／拖拉上載／下載／刪除／確認／復原／FILE_SCAN；打開 `.ncst`／`.ncc` 會顯示**機器檔檢視器**（NCCFGC／NCRED／NCSCHED／NCDICT／NCMANIF／NCMODES／NCNAMES／NCSTATE／NCSTORE／NCLAYOUT；未知 magic 標「重建性未知」，唔會扮權威） |
| 💾 隨身碟 | 可選（有 USB 的板）：交還 FAT → 揀電腦上嘅碟 → 直接拖拉／編輯 → 接管 FAT |
| 🗄 **快取** | **NCDICT v1 字典**（`/cache/keys.ncst`）：summary by kind／state、filter／search、entry 詳情（MODE attrs：name_id／mapping_id／assets_hash／layout_key）、Refresh／Scan／Verify／Delete（只准 dynamic／非 pinned）；冇字典（舊 firmware）有清楚提示 |
| 🔥 固件 | **建置＋三條燒錄路徑**：第 0 卡 **Build**（repo 根 `make.py build`：板／project／`--tests`／`--fresh`，輸出即時睇，成功一鍵 OTA）；① NC4 OTA ② server 側 ESPTOOL（ROM／USJ）③ **頁面燒錄（esptool-js／Web Serial）**；晶片探測、offset／baud／erase／flashMode／flashFreq／flashSize |
| 🧩 模式 | **四層合成預覽**（registry→mode→map→effect）＋**8×8 燈泡模擬器**（64 px RGBW＋white mix）＋**Show 全流程**（載入 `/pixel`→預覽→Build→OTA→讀 device frame） |
| 🌊 波形 | 七工具波形模擬器：即時預覽 `effects.json` program／段編輯／存回裝置 |
| ⌨ 指令 | 任意 NC4 cmd + hex payload + expect；底部 `>>>` 快速指令 |
| ⚙ **環境** | **doctor＋一鍵補齊**：開機自動檢查一次；列出 11 項工具（缺咗有咩後果、點補）、5 種「能力」（開 server／NC4 OTA／server esptool／頁面燒錄／建置 firmware）；可一鍵跑官方安裝（`deps`／`esptool`／`ESP-IDF`），輸出即時串流。 |
| 📦 容器 | 在 IDE 檔案樹打開 `.nct`／`.nce`／`.nca` 會顯示**容器檢視器**（唔開二進位編輯器）：檔頭／manifest（kind、target、core、layer、prio、fps、px、mem、stack、budget）／meta（name、desc、usage、requires、provides）／宣告指令／payload CRC／原始位元組。 |

## 前端結構（`static/js/`，零 build step）

UI 拆成 24 個模組，用傳統 `<script>` 按次序載入（唔用 ES module、唔需要打包）。
**載入次序＝檔案名數字**：`00-core` 一定第一，`99-app` 最後。

```text
static/
├─ index.html          外殼＋內嵌樣式（單頁）
├─ style.css
└─ js/
   ├─ 00-core.js        state、$／$$、fmt*、toast、api（fetch 包裝）
   ├─ 10-connection.js  序列埠、裝置切換、WebSocket、handleEvent
   ├─ 20-terminal.js    logLine（終端）、activityLine（AI 操作）、showPanelTab
   ├─ 30-status.js      refreshStatus：sys／storage／log 三張卡
   ├─ 40-files.js       manifest、上傳／下載／刪除（CDC FAT）
   ├─ 45-cache.js       快取字典（NCDICT）＋ `.ncst` 管理（summary／filter／detail／verify／delete）
   ├─ 50-drive.js       隨身碟（MSC 捷徑）
   ├─ 60-flash.js       NC4 OTA ＋ server 側 ESPTOOL
   ├─ 61-build.js       Build API（make.py build）＋一鍵 OTA（BuildApi）
   ├─ 65-browser-flash.js 頁面燒錄（esptool-js／Web Serial）＋序列埠交接
   ├─ 66-flash-request.js  AI 請求燒錄：橫幅、claim、執行、回報
   ├─ 70-console.js     NC4 console、快速指令、parseStatusAck／statusSet
   ├─ 71-mode-manual.js 指令頁的模式手動設定（0x3105／0x3106）
   ├─ 75-shell.js       switchView（rail）＋ bindUI（所有按鈕）
   ├─ 78-lvfont.js      LVGL 二進位字型（.bin）載入／量測／繪製
   ├─ 79-lvgl.js        LVGL Studio（模擬器＋設計目標＋真機操作）
   ├─ 80-ide.js         IDE：檔案樹、多 tab、CodeMirror、lint、格式化
   ├─ 85-container.js   NCM 容器檢視器（.nct／.nce／.nca）
   ├─ 86-ncbin.js       NC 機器檔檢視器（.ncst／.ncc）：NCCFGC／NCRED／NCSCHED／NCDICT／NCMANIF／NCMODES／NCNAMES／NCSTATE／NCSTORE／NCLAYOUT
   ├─ 90-env.js         環境頁（doctor＋安裝進度）
   ├─ 95-wave.js        波形模擬器（七工具合成）
   ├─ 96-mode.js        模式預覽＋8×8 燈泡模擬器＋讀 device frame（0xF06B）
   ├─ 97-test.js        測試台（一鍵送指令 → 觀察 → 交接報告）
   └─ 99-app.js         init、deep link、鍵盤快捷鍵
```

**分工原則**：瀏覽器 JS 只做畫面；**碰作業系統／硬體的事一律在 server（Python）**——
序列埠、檔案系統、`settings.json`、esptool。所以同一份 UI 在 Windows／macOS／Linux
完全一樣，平台差異只出現在 `link.py`／`flash.py`（`serial.tools.list_ports` 已處理）。

- JS 不自己判斷「這個埠是不是板子」：`GET /api/ports` 回 `board`／`suggested`，
  前端只負責排序與顯示（避免兩套 heuristic 打架）。
- `tests/test_frontend.py` 會檢查：模組清單與載入次序、每個檔有 `"use strict"`、
  `node --check` 語法、**JS 用到的 `$("#id")` 全部存在於 index.html**（漏 id 是拆檔
  後最容易中的錯）。
- 鍵盤：`1`–`5` = 設備／IDE／隨身碟／固件／指令。

## 啟動腳本 API（無 UI）

「啟動腳本」頁面已移除（你已經打開了工具，站內再教一次啟動是多餘的）。
但 `GET /api/scripts`／`GET /api/scripts/one?rel=…` 仍然保留，給 AI／CLI 用：

```bash
curl -s http://127.0.0.1:8011/api/scripts | python -m json.tool | head -30
# → 分類（webmaster/build/device/ai）× 平台 × 摘要 × 指令
```

## 建置固件（Build API，`#flash` 第 0 卡）

完整流程係「改 `/pixel` → build → OTA → 睇燈」。build 一定要喺 repo 根跑
`make.py`（板子真相喺 `ports/`、project 喺 `ports/project/`），所以由 server
開子進程：**唔用 `shell=True`**，本機路徑係 `sys.executable make.py build …`，
cwd＝repo 根、timeout 600s。

**Windows 上 `make.py` 唔再經 bash**（2026-12-24）：`tools/ncbuild/env.py` 的
`idf_run()` 會用 IDF 自己個 Python（`IDF_PYTHON_ENV_PATH`）＋ `idf_env()` 砌的
PATH（bundled cmake／ninja／gcc、`IDF_COMPONENT_CACHE_PATH`、`ESP_ROM_ELF_DIR`）
直接跑 `tools/idf.py`。原因：Windows 的 `bash` 通常係 WSL，讀唔到 `C:\...` 路徑；
實測 WSL 服務／權限失敗時 `make.py build` 會在 doctor 就直接
`Bash/E_ACCESSDENIED`。而家同一部機都可以 Windows 原生建置（唔使 WSL）。

**建置方式（backend）自動查找**：`GET /api/build/info` 回 `backends[]`，
每項 `{id, label, kind, ok, detail, idf, …}`：

| id | 意思 |
|---|---|
| `make` | 本機 `make.py`；Windows 用原生 IDF（上面），macOS／Linux 用 `export.sh` |
| `wsl:<distro>` | WSL 入面（`$HOME/esp/esp-idf` 等）有 IDF，喺 distro 內用 `python3 make.py build …`；會帶 `NC_BUILD_SUFFIX=__wsl`，build dir 係 `artifacts/build/<slug>__wsl`（Windows 原生同 WSL 的 CMakeCache 絕對路徑唔可以共用） |

`defaultBackend` 係 **auto 會揀的**：**WSL 可用就 WSL 優先**（用家：本機 Windows
裝唔到 ESP-IDF 6.1.1），冇可用 WSL 才 fallback 本機 `make`；`canBuild` 係
「有至少一個 `ok`」而唔再係「檔案存在」。`POST /api/build` 加 optional
`backend`（預設 `"auto"`；指定唔可用會 400 + 原因）。WSL 路徑係
`wsl.exe -d <distro> -- bash -lc 'cd /mnt/... && env IDF_PATH=... python3 make.py …'`，
回傳多 `backend`／`backendLabel`／`backendKind`。UI 固件頁第 0 卡有「建置方式」
下拉（`#buildBackend`）：自動（WSL → 本機）或者指定某個 distro（唔可用會 disabled）。
指定 `backend:"make"` 仍可强制用本機 Windows 原生。

**中央工具：WebMaster 自己的 ports 副本（2026-12-24）**

- 選項（boards／projects）唔再掃主程式 `ports/`：WebMaster 讀自己嗰份
  `web_tools/webmaster/catalog/ports/`（完整副本：hardware／project／_profiles／
  _chips／TFT／README；224 檔、約 0.5 MB）＋`catalog/meta.json`
  （schema／source／capturedAt／treeHash／files）。
- 正常 build 由 server 傳 **`NC_PORTS_ROOT`** 指住呢份副本（Windows 係本機
  路徑；WSL 係 `/mnt/<drive>/.../web_tools/webmaster/catalog/ports`）；
  `tools/board.py` 同 `firmware/CMakeLists.txt` 都識讀（env 未設＝主程式 repo
  `ports/`，舊 CLI／`make.py` 行為不變）。boards／projects／profiles／
  `sdkconfig.defaults`／`tasks.json`／project flags 全部嚟自網頁副本；build
  唔讀主程式 ports。產物仍然寫 repo 的 `artifacts/`（唔屬 ports）。
- `GET /api/build/info` 多 `catalog{exists,path,boardCount,projectCount,files,
  capturedAt,treeHash,sourceChanged,…}`；`GET /api/build/catalog` 回完整選項＋
  meta；`POST /api/build/catalog/sync` body `{confirm:true}` 先會由主程式 `ports/`
  快照覆蓋網頁副本（唯一寫副本入口；唔會寫主程式）。`sourceChanged` 只係唯讀
  比較主程式 ports 的內容 hash，用嚟提示有更新；**唔會自動同步**。
- UI Build 卡顯示「選項來源：WebMaster 自有 ports 副本（14 板／14 project，
  224 檔；匯入時間）— build 用副本，唔讀主程式 ports」＋「⟳ 匯入 ports」掣
  （confirm）；副本同主程式 ports 有差異（可能已客製化）會轉 amber 提示。
- 測試：`tests/test_web_catalog.py`＋API isolation test（fake repo 加 board 後
  WebMaster 選項唔變，直到 confirm sync）。實機：經 UI auto→WSL build 成功
  70.64 s、1,084,944 B、rc0；build log／`project_description.json` 證實
  SDKCONFIG defaults 嚟自 `web_tools/webmaster/catalog/ports/...`；
  `sourceChanged:false`。

**中央工具：Project 細節設定（2026-12-24）**

- Build 卡下面新增 `#projCatalogCard`（`static/js/62-catalog.js`）：
  - 跟住上面揀嘅 board／project 讀 `GET /api/build/catalog/project?board=…&project=…`
    → 顯示 `projName`／`projBoard`、`project.json` 的 `tft`／`lvgl`／`player`／`pixel`／`wifi`
    ＋可編輯細節檔清單（`data/config/*.json`、`sdkconfig.defaults`…）。`seed` manifest
    由 `data/config/*.json` 自動推導，唔再係 UI 欄位。
  - 「儲存 project.json」→ `POST /api/build/catalog/project/save`
    body `{board, project, patch:{tft?, lvgl?, player?, pixel?, wifi?}}`；只准呢啲
    key，bool 要正確；`lvgl`／`player` 要 `tft=true`；舊 `display` 仍收
    （map 去 tft+lvgl）；`seed` 唔可經 patch 改（會自動推導）；改完會 rehash meta。
    `name`／`hardware` 唯讀。
  - 細節檔：`GET /api/build/catalog/project/file?board=…&project=…&path=…` 讀、
    `POST /api/build/catalog/project/file` body `{board, project, path, content}` 寫。
    只准 project 目錄內 `.json`／`.defaults`，唔准 `project.json`、`..`、absolute、
    非文字；`.json` 會先 `json.loads` validate（parse 後 canonical indent 2）。
  - 「＋ 新增 project」→ `POST /api/build/catalog/project/new`
    body `{board, name, template?, fields?:{tft?,lvgl?,player?,pixel?,wifi?}, confirm:true}`。
    `name` 2–64 字元 `[A-Za-z][A-Za-z0-9._-]*`；由同一塊板嘅 template（預設該板
    default project）copy 一份入 `catalog/ports/project/<chip>/<name>/`，
    `project.json` 改 `name`／`hardware`、`default:false`、套 fields；重複／錯名
    400；**唔會寫主程式 `ports/`**。UI（2026-12-29 三）唔再送 `fields`：
    新增表單只揀名稱＋模板，複製模板本身嘅 flags／data/config；建立後自動 build-info
    refresh、揀新 project、收合新增面板、跳去 Step 2「功能開關」再改。API 的
    `fields?` 保留畀工具／舊 caller；`fields` 唔再係 UI 第二組 flags。
  - **build 進行中**（`state.build_job.running`）所有 project 寫入 API → 409；
    診斷／讀取照得。
  - 改完 project 後 `sourceChanged`（copy hash vs source hash）會變 true amber；
    因為副本已客製化，唔代表主程式有更新。想還原就用「匯入 ports」（confirm，
    會覆蓋副本；主程式不受影響）。
- 實機 UI 測試（之後已還原）：
  - `#projCatalogCard` 顯示 `ESP32-S3-Matrix` default：`tft:false`、`lvgl:false`、
    `player:false`、`pixel:true`、`wifi:false`、seed 自動 6 層、6 個 data/config 檔；`data/config/system.json` 自動
    讀入。
  - 按「儲存 project.json」→ hint「已儲存到 WebMaster 副本；再按 Build 才會影響
    firmware。」（只有副本改，主程式 project.json 不變）。
  - 填新名 `WebMaster-Test`，template `ESP32-S3-Matrix`、pixel=true → 新增成功，
    `#buildProject` 自動揀新 project、`#projName` 顯示 WebMaster-Test、catalogInfo
    變「14 板／15 project，231 檔」＋差異 amber 提示；確認主程式
    `ports/project/S3/WebMaster-Test` 唔存在。之後已刪測試 project 並
    `git checkout -- web_tools/webmaster/catalog` 還原。
  - pytest：**454 passed／2 skipped／2 failed**（同 baseline 同一對舊
    `test_lvgl_studio` assertion）；新 tests：`test_web_catalog.py`（get/save 欄位、
    檔案 validation、create template copy）＋ API edit/create/isolation/blocked-while-
    building；`test_frontend.py` 模組清單加 `62-catalog.js`。

**固件頁引導流程（2026-12-24，第一版）**

- 100% 前端控制：新增 `static/js/63-flow.js`（`FlowUI`）同 HTML 外層 wrapper，
  **保留所有既有 id／按鈕行為**（Build、project 設定、OTA/esptool/browser flash 不變）。
  - Step 0 `#flashModeCard`：`#btnFlowModeFlash`（預設 active）／`#btnFlowModeBuild`；
    `#flowFlash` 預設顯示、`#flowBuild` 初始 `hidden`。`#flowModeState`／
    `#flowModeHint` 會跟 mode 更新。
  - 燒錄流程：`#flashSourceCard`（Step 1 來源）→ `#fwUploadCard`（自己上傳 .bin）→
    `#flashMethodCard`（Step 2 方法 tabs：`#btnMethodOta` 預設、`#btnMethodEsp`、
    `#btnMethodBrowser`）→ 對應 panel `.flash-method[data-flash-method]`
    （OTA `#flashOtaPanel`；ESPTOOL `#espCard`；Web Serial `#browserFlashCard`）。
  - 建立固件流程（2026-12-29 重整）：`#flowBuild` 開頭 `#buildSteps` 三步驟提示；
    Step 1 `#buildCard`（版型／project 揀選＋建置選項）、Step 2
    `#projCatalogCard`（Project 設定的三個分頁）、Step 3 `#buildRunCard`
    （Build／OTA／progress／log）。「新增版型」`#newBoardCard` 同「新增 project」
    `#newProjectCard` 收去 Step 1 下面的管理面板，預設 hidden，按
    `#btnToggleNewBoard`／`#btnToggleNewProject` 先展開（`aria-expanded`／
    `toggleManage()`；一次只展開一個，兩個都會自動收起）。原有 id／API／
    `#btnBuild` 行為不變。
  - Step 2 分頁 `#projTabs`（`role=tablist`）：`#projTabBtnFeatures`
    （功能開關，預設）／`#projTabBtnStructured`（結構化設定）／`#projTabBtnRaw`
    （原始檔案）；對應 `#projPaneFeatures`／`#projPaneStructured`／`#projPaneRaw`，
    一次只顯示一個 pane（`setProjTab()`，支援左右鍵）。舊「新增 project」表單已
    搬離 Project 設定卡，去 Step 1 的管理面板。
  - Project 設定（2026-12-29 二）：**移除 `#projSeed` 欄位**——`seed` 只係 project
    manifest，唔影響 build（CMake 逐個嵌入實際 `data/config/*.json`）；UI 只留唯讀提示
    `#projSeedAutoHint`，唔再叫用家逐層填。`web_catalog.project_seed_names()` 由實際
    `data/config/*.json` 推導 seed（次序 hardware／system／network／tasks／resources／
    driver，其他檔排在後）；`/api/build/catalog/project` 回傳、save 寫回、create_project／
    create_board 都自動帶入。`seed` 由 `PROJECT_EDIT_KEYS` 移除，直接 patch `seed` → 400；
    其餘 flags／display／檔案 API 不變。
  - Step 2 與新增 project 的 UX 分工（2026-12-29 三）：Step 2 功能開關係**唯一**
    改 flags 的地方，只改「目前揀選的 project」；`#newProjectCard` 移除重複的
    `newProjTft`／`newProjLvgl`／`newProjPlayer`／`newProjPixel`／`newProjWifi`
    五個 checkbox，只保留名稱＋模板（預設目前 project）＋建立掣。建立成功後
    `createProject()` 自動揀新 project、`setProjTab("features")`、收合 panel；
    copy 明示「建立後自動揀選，再到 Step 2 改功能開關」「要保留原本另開新變體，
    先用 Step 1『＋ 新增 project』」。`projCatalogHint`／`projSaveHint` 都改為
    「所選 project（WebMaster 副本）」，避免用戶以為改 flag 就要新增 project。
  - Flag → tasks 聯動（2026-12-29 四）：儲存 Step 2 flags 時，server
    `sync_tasks_with_project_flags()` 順便改該 project 的 `data/config/tasks.json`
    level，唔使去結構化設定再改一次：
    - `pixel` ↔ `pixel_encode_task`／`pixel_paint_task`／`pixel_effect_task`
    - `lvgl` ↔ `lvgl_task`
    - `player` ↔ `player_task`／`player_read_task`／`player_decode_task`／`player_mix_task`
    - `render_task` ↔ `tft OR pixel`（pixel 輸出唔一定需要 TFT）
    - flag 關 → 對應 task level=-2；flag 開 → 原本 -2 才變 4（正常運行），
      原本 -1／>=0 保留；其他 task、`affinity`／`prio`／`watchdog` 不變；
      tasks.json 唔存在／壞就唔改。只在 flag 真正改變時觸發（只改 wifi 唔碰 tasks）。
    - save response 加 `taskSync: [{name,from,to}]`；UI `#projSaveHint` 顯示
      「tasks.json 已聯動：… → level 4／-2」，並 dispatch `espwm:project-file-saved`
      （path `data/config/tasks.json`）令 62-config 若正顯示 tasks 會即時 reload。
      `#projFlagSyncHint` 預先講明 mapping／level 規則；cache-bust 62-catalog `20261229d`。
  - **OTA 中斷自動清理＋APPLY 自動重連＋完整更新（2026-12-29 五）**：
    - WebMaster OTA client（`ota.py`）開始前會查 OTA STATE（0x221A）；上次 OTA
      被中斷留下 writing／verified session 就自動送 OTA_ABORT（0x2205）清走，
      再 BEGIN；BEGIN 仍回 `err_begin_partition_conflict` 會清一次再重試，
      terminal 會顯示「自動 ABORT 清理」。Simulator 亦支援 STATE／ABORT，未
      ABORT 的 BEGIN 會回 conflict，方便測試。
    - OTA APPLY 後 server 即刻放低 link；前端 `waitForReconnect()` 每秒
      `/api/info` → `/api/connect`，要 STATUS_GET 有回應才算好，然後自動開返
      WS／refresh。`state.lastPort` 記住最後連線 port，板重開期間 port 清單
      短暫消失唔會再被跳去 debug-console。
    - `#flashOtaPanel` 新增 `#btnFullFlash`「完整更新（bootloader＋分割表＋
      app）」；OTA 掣字眼改「開始 OTA（只更新 app）」。完整更新 API
      `POST /api/flash/full?path=<artifact .bin>` 解析 WebMaster build folder
      的 `flash_args`（收集後攤平），一次過用 esptool 寫 bootloader／分割表／
      ota_data_initial／app；只准 WebMaster builds，缺檔／traversal 明示 400。
      掣只對有 `full` 的 WebMaster build 啟用；自己上傳的單一 .bin 只可用 OTA／
      ESPTOOL。**要 download mode／ROM port**（S3 要 BOOT 或 DFU），會換分割表
      同 OTA 分區。
    - 驗證：真板 CP-F 經 UI 留一個 writing session → OTA 自動 ABORT 後成功；
      OTA APPLY 15.78 s 後畫面自動重連、port 保持正確、板上 firmware 已換；
      targeted pytest 147 passed；全套 602 passed／1 skipped／1 failed（同一舊
      `test_lvgl_studio` watchdog 期望）。完整更新的 esptool 全片 command／API／
      UI 有 unit 測試，未在真機 download mode 實燒。
  - **CP-F 黑屏修正（2026-12-29 六）**：catalog CP-F `system.json` 的
    `usb0 msc=1` 開機會先把 FAT 交 USB host，LVGL 未載入 `/data/ui` 就
    `ui.spec=0` 黑屏；catalog 經 WebMaster 改成 `msc=0`（USB 磁碟仍可用
    「交還 FAT」runtime 開）。Build 38.3 s＋OTA 16.69 s 後板上 mode=app、
    `ui.spec=1 src=fat page=home`。五個 project flags 全部 true；`pixel_*`
    runtime tasks 仍 -1（實測改 level 4 會再次黑屏，待處理）。詳情 status §7.998。
  - **CP-F 全黑真因（2026-12-29 七）**：CP-F `driver.json` 冇 LED 宣告，
    `pixel=true` 時 render 用 Kconfig 預設 i80 lane（GPIO14）搶咗 TFT SPI
    data → 有背光全黑；舊映像 pixel=false 正常。最終修正 firmware：
    `render_task plan_lanes()` 在冇 LED 宣告且 hardware 冇 enabled I80（CP-F
    I80.enable=false）時只留 mock lane；`i80_src()` 有 hardware I80 就用
    hardware 腳位、全部 disabled 就停用，唔再自行讀 Kconfig pin string。
    `CONFIG_NETCORE_PIXEL_I80` Kconfig 預設亦改為 `n`（只有明示的板才開）；
    關閉後 timing 編譯依賴已修，CP-F clean build sdkconfig 冇 I80／PINS。
    Build 15.8 s／OTA 16.71 s，pixel=true＋五 flags 全 true 有正常 UI
    （driver.json 冇加假 LED 宣告）；之後 clean build 1.5 min／OTA 16.14 s
    再確認；pixel_* runtime tasks 仍 -1。詳情 status §7.999。
- **燒錄來源「板＋project 的已 build 映像」**：
  - 新 API `GET /api/build/artifacts?board=<name>&project=<name or empty>` →
    `{board,project,outputName,items:[{path,name,size,builtAt,mtime,chip,sha256,git,latest}]}`。
    只掃 **WebMaster 自己的 build 映像庫 `web_tools/webmaster/builds/`** 的
    `*.json` sidecar＋同名 `.bin`；主程式 CLI `make.py build` 寫嘅 `artifacts/`
    係另一個目錄，唔會被掃到 → 唔會在燒錄來源清單出現。`latest` = canonical
    `<outputName>.bin`；sort mtime 新→舊、cap 30。`outputName` 同 ncbuild
    `Port.output_name` 一致：default project → board 名；非 default →
    `board__project`。搵唔到 project/board → 400；冇 items → `items:[]`。
  - UI：`#flashBoard`／`#flashProject` 由 `BuildApi.info()`（web catalog）填；
    `#flashArtifactSelect` 顯示最新排先；`#btnFlashUseArtifact` →
    `GET /api/build/artifact?path=…` blob → `new File` →
    `pickFirmware(file)`＋`pickEspFile(file)`，`state.fwFile`／`state.espFile` 同步；
    `#flashSourceState`／`#flashSourceHint` 顯示狀態。
  - 自己上傳：原本 `#fwPicker`／`#fwDrop` 加 listener，會額外 `pickEspFile`，
    等 ESPTOOL 方法用同一份；`65-browser-flash.js` 的 `bfFlash` 改
    `state.fwFile || await bfPickBin()`（有揀來源就用同一份，冇就照舊自己揀）。

**WebMaster 自己的 build 映像庫（2026-12-24；同主程式 artifacts/ 分開）**

- 用家方向：唔想同主程式有過多交集，兩者係獨立嘅。
  - 主程式 CLI `make.py build` 繼續寫 repo `artifacts/`（舊路徑不變）。
  - WebMaster build 用 env override：`NC_ARTIFACTS_DIR=<repo>/web_tools/webmaster/builds`、
    `NC_BUILD_ROOT=<repo>/web_tools/webmaster/builds/build`；`tools/ncbuild/env.py`
    嘅 `artifacts_dir()`／`build_root()` 支援呢兩個 env（未設＝舊 cfg／default 行為）。
  - 所以經 WebMaster build 嘅 `.bin`／`.json` sidecar／logs／build dir 全部喺
    `web_tools/webmaster/builds/`（`.gitignore` 已加呢行）→ **唔會寫／改主程式
    `artifacts/`**，唔會 commit；主程式 CLI build 嘅映像亦唔會入 WebMaster 清單。
  - 上一輪曾將 `origin=webmaster` 寫入主程式 sidecar：**已取消呢個做法**；之前寫過落
    `artifacts/ESP32-S3-Matrix.json` 嘅 origin／webmaster key 亦已清走。
- Server：
  - `_web_builds_dir()` = `<REPO_ROOT>/web_tools/webmaster/builds`；
  - `_prepare_build` local branch 設 `NC_ARTIFACTS_DIR`／`NC_BUILD_ROOT`；WSL
    `_wsl_build_cmd` env line 都帶 `.../builds` 同 `.../builds/build`；
  - `_list_build_artifacts` 只掃 `_web_builds_dir()`（唔掃 `artifacts/`）；item path
    係 repo-relative（`web_tools/webmaster/builds/<name>.bin`）；
  - `_safe_artifact_path` 准 `repo/artifacts` 或 `web_tools/webmaster/builds` 內 `.bin`
    （舊 `/api/build/artifact?path=artifacts/...` 仍 work；新 path 都 work；仍擋 traversal）；
  - 已刪 `_mark_webmaster_artifact`／origin marker／origin filter。
- UI：source intro 加「存喺 web_tools/webmaster/builds/，唔入 git」；label 仍
  「已 build 嘅映像（只列 WebMaster build）」；空清單 hint 不變；63-flow 仍 v=c。
- 位置總結：
  - WebMaster build：`web_tools/webmaster/builds/<outputName>.bin`＋同名 `.json` sidecar；
    舊 archive、`builds/logs/`、`builds/build/` 全部喺同一目錄。
  - 主程式 CLI build：repo `artifacts/...`（`.gitignore` line 32 `artifacts/`；
    `git ls-files artifacts` = 0）。
  - `git check-ignore -v web_tools/webmaster/builds/ESP32-S3-Matrix.bin` →
    `.gitignore:56:web_tools/webmaster/builds/`。
- Tests：fake_repo fixture 的 WebMaster builds 係 fake root 的
  `web_tools/webmaster/builds`；artifact list test 只掃 builds/（另加一顆主程式
  `artifacts/` CLI 影像唔會列）；`test_webmaster_build_enters_artifact_list_cli_build_does_not`
  測 `NC_ARTIFACTS_DIR`／`NC_BUILD_ROOT` env＋list；成功 build test 加 env 斷言；
  WSL script test 加兩個 env；`test_web_catalog.py` 加 ncbuild env static test。
  pytest **491 passed／2 skipped／2 failed**（同一對舊 `test_lvgl_studio` assertion）。
- 實測：restart 後 `/api/build/artifacts` 0 items、builds dir 未存在；reload UI 見新
  intro；UI Build（auto→WSL）`job=b-1798097214518` **ok rc0、116.1 s、1851 行、
  1,084,944 B** → artifact `web_tools/webmaster/builds/ESP32-S3-Matrix.bin`；
  builds/ 有 `build/`、`logs/`、`ESP32-S3-Matrix/`（flash 分區檔案）＋bin/json；
  新 sidecar 冇 origin key；主程式 `artifacts/ESP32-S3-Matrix.bin` 仍係 15:19 的舊檔
  （冇被動）；`/api/build/artifacts` items=1、path=`web_tools/webmaster/builds/...`；
  `/api/build/artifact?path=web_tools/...` HTTP 200、1,084,944 B；UI source list 1 item，
  撳「用呢個映像」→ `state.fwFile`／`state.espFile` 都係 `ESP32-S3-Matrix.bin`。
  冇 OTA／flash。

**即時進度（2026-12-24）**：UI 唔再等 sync `POST /api/build` 回覆才見嘢。按 Build
會 `POST /api/build/start`（202 Accepted，即刻回 job），之後每 500ms
`GET /api/build/job?since=N` 拎新 output 行；snapshot＝
`{id, running, lines[], total, since, elapsed, board, project, backend, backendLabel, result, error}`。
`#buildProgressWrap`／`#buildProgress`／`#buildProgressText` 顯示尼龍（progress bar）、
百分比、已讀行數、已用秒數；百分比由 ninja 的 `[k/n]` 解析（取最大 n 為主，避免
bootloader 細 ninja 當 100%）。configure 未有 ninja 時顯示「配置中／準備中…已讀 N 行」。
完成後 bar 轉綠／失敗轉紅，結果（artifact／size／elapsed／backendLabel）同 sync API 一樣。
Build 按鈕 busy 變「建置中…」disabled；**reload 頁面會自動黐返 running job**
（`GET /api/build/job?since=0` → `restoreBuildJob`，連已讀行數都追返）。
子進程有 `PYTHONUNBUFFERED=1`（WSL script 都有）；async worker 用
`subprocess.Popen` 逐行讀 stdout＋stderr，600s timeout 會 kill。Sync `/api/build`
仍然保留畀 API／AI（blocking，回完整 result）；兩條路共用 `_prepare_build`／
`_finalize_build`。`/api/build/info` 另加 `buildRunning`／`buildJobId`。

**2026-12-28 續整理：catalog 同步／`#flash` project flags／結構化 config／build → 燒錄**

- catalog 重新由主程式 `ports/` 同步：**14 板／14 project／224 檔**；主程式 12/26 新增的
  `player_task`／`player_read_task`／`player_decode_task`／`player_mix_task` 已帶入 14 個
  `tasks.json`（每個 11 個 task）；`sourceChanged=false`；只寫網頁副本，主程式 `ports/` 不變。
- `#flash` 來源卡加 `#flashProjectFlagsRow`（`#flashFlagTft`／`#flashFlagLvgl`／
  `#flashFlagPlayer`／`#flashFlagWifi`／`#flashFlagPixel`）：跟所選 board/project 讀
  `GET /api/build/catalog/project` → `projectJson.{tft,lvgl,player,pixel,wifi}`，綠 chip
  顯示「TFT 開／LVGL 開／player 開／WiFi 開／pixel 開」、off 顯示「關」；
  `#flashFlagsHint` 註明只讀、改 flag 去「建立固件」→ Project 細節設定再 Build。board/project
  切換、`project.json` 儲存、catalog sync 都會 refresh。例：Matrix＝TFT/LVGL/player/WiFi 關、pixel 開；
  CP-F＝TFT/LVGL/player/WiFi 開、pixel 關。
- 新增 `static/js/62-config.js`（`ProjectConfigUI`）＋ server `project_config.py`：
  - `#projCatalogCard` 加「結構化設定」：`#structKind` 揀 `tasks.json`／`network.json`（WiFi）／
    `hardware.json`（GPIO mapping）。
  - tasks：逐 task 表單（name 唯讀；level select -2/-1/0..7；affinity select 唔跑/core0/core1；
    prio 1..6；watchdog checkbox）；保留 `_comment`、未寫欄位唔亂加；缺標準 task／非標準 task 提示。
  - WiFi：enable、mode（sta/ap）、ssid（<=32 bytes）、ssid_pw（<=64 bytes）、timeout_s（1..600）；
    `project.json wifi=false` 時提示「未編入，enable=1 只會 off_compile」；credentials[] 等保留。
    AP 模式 ssid ≤31／密碼 ≤63 bytes、密碼 1–7 bytes 警告會變開放熱點；enable 一律寫數字 1／0
    （firmware UI 只讀 number）；timeout_s 目前 connect 未讀（硬編碼 15 s）提示。
  - hardware：每個 section enable checkbox＋GPIO 欄位（GPIO object／scalar、RMT.gpio、
    I80 data/wr/dc/cs）；null／-1 規則提示；未型別化 USB／I2S／XL9555 提示；重複 GPIO 提醒。
  - 儲存仍走既有 `POST /api/build/catalog/project/file`；server 對 tasks／network／hardware 對齊
    firmware parser 驗證（tasks level/prio/affinity/watchdog/name/20 條；ssid/pw 長度、mode、
    timeout、enable；GPIO -1..54/null、ETH／SDIO get_int 欄唔收 null、SPI／SDIO／I80 array 上限、
    ENC／TFT／SPI／I80／RMT 必要腳位軟提示、TFT bus 引用、I2C sda≠scl、chip-aware pin 上限
    （S3≤48／C3≤21／P4≤54）、I80 data ≤16）；tasks 缺 level/affinity 提醒；SPI mosi＝data[0]
    alias ／UART tx==rx 唔會誤報重複。不合法 400，成功回 `data.warnings[]`；raw 儲存都會顯示
    warnings。
  - raw 檔案儲存→ `espwm:project-file-saved` 令結構化表單 reload；catalog sync→
    `espwm:catalog-synced`。
- Build 成功（`61-build.js` pollBuildOnce）dispatch `espwm:build-done`；`63-flow.js` 收到後
  `setMode("flash")`、揀返 build 的 board/project、refresh flags/artifacts、選中剛 build 的 artifact，
  並自動 `useFlashArtifact()` 載入 `state.fwFile`／`state.espFile`（`#flashSourceState=已揀映像`）。
- 真 UI 驗證（2026-12-28，Windows；server 經 `/api/server/restart` 重啟、page reload）：
  - Matrix default：TFT/LVGL/player/WiFi 關、pixel 開；切 CP-F：TFT/LVGL/player/WiFi 開、pixel 關；將
    project.json wifi=true 儲存後 `#flashFlagWifi` 變 WiFi 開、WiFi 提示的 amber 警告消失
    （測試後已重新同步 catalog 還原）。
  - 結構化表單：Matrix tasks 11 行；hardware 12 section／32 GPIO 欄；ssid 11 個中文字（33 bytes）
    → client「ssid 最多 32 bytes」；I2C scl=99 →「要係 -1..54 整數」；合法儲存成功，hardware
    USB 未型別化 warning 顯示為「已儲存（有提醒）」。
  - 真 Build（UI Build，auto→WSL）：job `b-1798430935642` **ok rc0、78.09 s、318 行、1,087,264 B**、
    artifact `web_tools/webmaster/builds/ESP32-S3-Matrix.bin`；完成後 UI 自動切「燒錄」、
    `#flashSourceState=已揀映像`、最新 artifact 被選、`#fwInfo` sha256 `d41a810c…afa2de`、
    `#espFileInfo` 同步、`#btnOta` enabled；冇 OTA／flash。
  - 測試：新增 `tests/test_project_config.py`＋ `test_build_api.py` 新 API 測試＋
    `test_frontend*.py`（新 ids／模組次序／事件鏈）；相關 179 passed。Full pytest
    **551 passed／2 skipped／2 failed**（同一對舊 `test_lvgl_studio` assertion）＋6 errors
    （pytest tmp_path ACL，環境；非本次程式）；`node --check` 四個改動 JS 全過。
  - 測試後 `POST /api/build/catalog/sync {confirm:true}` 重新同步主程式（14/14/224、
    `sourceChanged=false`）。

**2026-12-28 續整理（二）：project flags 拆 `tft`／`lvgl`／`player`（新播放器入開關）**

- 用家：新加嘅播放器要入 project 開關；LVGL 同 TFT 應該分開。`project.json` 舊單一
  `display` 拆成三個 independent build flags：
  - `tft` → `NC_TFT`：TFT 面板層＋display page ring＋render display backend
    （TFT-only 可以冇 LVGL／player）。
  - `lvgl` → `NC_LVGL`：LVGL UI／`lvgl_task`（要 `tft=true`）。
  - `player` → `NC_PLAYER`：新播放器 `sw/player`＋`player_task`／`read`／`decode`／`mix`
    tasks（要 `tft=true`；唔依賴 LVGL）。
  - 舊 `display` 兼容：builder／board.py／WebMaster 見到舊檔只有 display 就 map
    `tft=lvgl=display`；14 個 main `project.json` 已 migrate（CP-F tft/lvgl/player=true；
    其餘 false），每個 project 明確列 `tft/lvgl/player/pixel/wifi` 五個 bool。
- Builder（`tools/ncbuild/builder.py`）：`_project_flags` 讀五 flags＋legacy display
  fallback；`_idf_args` 每次明確傳 `-DNC_TFT`／`-DNC_LVGL`／`-DNC_PLAYER`（唔再傳
  `NC_DISPLAY`）；build dir 加 `project_flags.json` marker，tft／lvgl／player 改變
  自動 `--fresh`（避免 CMake cache／sdkconfig 沿用）。
- Firmware（`firmware/CMakeLists.txt` 等）：
  - `NC_TFT`／`NC_LVGL`／`NC_PLAYER` options；lvgl／player 而 tft=off → CMake
    `FATAL_ERROR`；`sdkconfig.display.defaults` 只喺 `NC_LVGL` append。
  - `sw/tft` 只喺 `NC_TFT`；`sw/player` 喺 `NC_LVGL OR NC_PLAYER`；`lvgl_task` 只喺
    `NC_LVGL`（仍跟 tasks.json `level=-2`）；`NC_PLAYER=OFF` 時 player*_task 全部
    唔加入（即使 tasks.json level>=0）。
  - display page ring（slot／queue／stats／external frame／pause／`nc_display_pages_json`）
    ＋亮度 NVS 由 `lvgl_task` 搬入 `sw/tft`（新 `nc_display_out.c`／`nc_display_settings.c`）；
    OSD 仍留 lvgl_task。`render_task` 只 include/link `tft`（唔再 link `lvgl_task`）；
    `player_mix_task`／`player_task` 移除 `lvgl_task` 依賴；player_mix 加 weak
    `nc_ui_request_reload` no-op stub（有 LVGL 時 strong override）。
  - TFT-only 冇 `nc_display_status_json`（main weak fallback `display.en=0`）；`status pages`
    由 tft ring 提供。LVGL build status 行為不變。
- WebMaster UI／API：
  - `#projCatalogCard` flags 改 `#projTft`／`#projLvgl`／`#projPlayer`／`#projPixel`／
    `#projWifi`（新 project `#newProjTft`／`Lvgl`／`Player`…）；client／server 都拒
    lvgl／player=true 而 tft=false；舊 display patch 仍收並 migrate。`#flash` chips 改
    `#flashFlagTft`／`#flashFlagLvgl`／`#flashFlagPlayer`／`#flashFlagWifi`／`#flashFlagPixel`。
  - project file warnings 加 tasks level／project flag 兩層閘提醒（例：lvgl=true 但
    lvgl_task -2；player=true 但所有 player tasks -2）。
- 真 build 驗證（CLI，WSL IDF v6.1.1，fresh）：
  - CP-F `tft+lvgl+player`：**ok rc=0、366 s、0x275490（2,576,528 B）**；log 見
    `-DNC_TFT=ON -DNC_LVGL=ON -DNC_PLAYER=ON`、`顯示：TFT 已加入建置（LVGL=ON、PLAYER=ON）`。
  - Matrix `tft/lvgl/player=false`：**ok rc=0、129 s、0x109000（1,085,440 B）**。
  - 臨時 CP-F-NoLvgl project（`tft=true、lvgl=false、player=true`）：**ok rc=0、94 s、
    0x1957c0（1,660,864 B）** — 證明 TFT＋player 真係唔使 LVGL；temp project 已刪。
  - WebMaster full pytest：**575 passed／2 skipped／2 failed**（同一對舊 `test_lvgl_studio`
    assertion；其中兩個 static test 已跟 ring API 搬遷更新）；host suite：**48/49**
    （唯一 `media_test` 係既有 `nc_media.c:430` format-truncation，非今次改動）。
  - 真 UI reload：Matrix＝TFT 關／LVGL 關／player 關／WiFi 關／pixel 開；CP-F＝五個
    （除 pixel 外）開；project flags form 讀到相同值；tft 關而 lvgl/player 開時 client
    顯示「lvgl／player 要 tft=true」並拒絕儲存；catalog sync 後 `sourceChanged=false`。

| API | 作用 |
|---|---|
| `GET /api/build/info` | repo／make.py 存在／IDF 路徑＋候選／boards／projects／**`backends[]`／`defaultBackend`**／上次 build |
| `POST /api/build` | body `{board, project?, tests?, fresh?, backend?, board_query?}` → `{ok, returncode, lines, artifact, size, elapsed, timeout, chip, cmd, backend, backendLabel, backendKind}` |
| `POST /api/build/start` | 同上面 body；background 開始（202）→ `{ok:true, data:{id,running,lines…}}` |
| `GET /api/build/job?since=N` | 背景 build 進度：`{data:{running,lines[],total,elapsed,result,…}}`；`since`＝已讀行數 |
| `GET /api/build/catalog` | WebMaster ports 副本：完整 boards／projects／meta＋`sourceChanged` |
| `POST /api/build/catalog/sync` | body `{confirm:true}`；由主程式 `ports/` 快照覆蓋 WebMaster 副本（唔改主程式） |
| `GET /api/build/catalog/project?board=…&project=…` | project.json、自動推導的 seed、可編輯檔案清單（空 project＝default） |
| `POST /api/build/catalog/project/save` | body `{board, project, patch:{tft?,lvgl?,player?,pixel?,wifi?}}`；lvgl／player 要 tft=true；舊 display map；seed 自動推導、唔可 patch；flag 改變會聯動 tasks.json 並回 `taskSync[]`；只改副本 |
| `POST /api/build/catalog/project/new` | body `{board, name, template?, fields?, confirm:true}`；copy 新 project 入副本 |
| `GET /api/build/catalog/project/file?board=…&project=…&path=…` | 讀 project 內 `.json`／`.defaults` 文字檔 |
| `POST /api/build/catalog/project/file` | body `{board, project, path, content}`；validate JSON 後寫副本；tasks／network／hardware 另做 firmware-aligned validation，成功回 `data.warnings[]` |
| `POST /api/build/catalog/board/new` | body `{template, name, confirm:true}`；copy 新版型＋預設 project 入 web 副本 |
| `GET /api/build/artifact?path=…` | 讀 `repo/artifacts/*.bin`（一鍵 OTA 用；只准 artifacts 內 `.bin`，擋 path traversal） |
| `GET /api/build/artifacts?board=…&project=…` | 燒錄來源：掃 WebMaster 自己的 `web_tools/webmaster/builds/`（主程式 `artifacts/` CLI build 唔列；最新排先） |

```bash
# 可建咩（唔會 build，快）
curl -s http://127.0.0.1:8011/api/build/info | python -m json.tool

# build：S3 Matrix 的 Show project（最長 600s；artifact 係 repo 相對路徑）
curl -s -X POST http://127.0.0.1:8011/api/build \
  -H 'Content-Type: application/json' -H 'X-Actor: ai' \
  -d '{"board":"ESP32-S3-Matrix","project":"ESP32-S3-Matrix-Show","fresh":false}' \
  | python -c "import json,sys; d=json.load(sys.stdin); print(d['ok'], d['returncode'], d['artifact'], d['size'], d['elapsed'])"

# 一鍵 OTA：拿 artifact → POST 現有 /api/firmware（binary body）
curl -s "http://127.0.0.1:8011/api/build/artifact?path=artifacts/ESP32-S3-Matrix-Show.bin" -o /tmp/fw.bin
curl -s -X POST "http://127.0.0.1:8011/api/firmware?apply=1&expect_chip=esp32s3" \
  -H 'Content-Type: application/octet-stream' -H 'X-Actor: ai' --data-binary @/tmp/fw.bin
```

- `IDF_PATH` 解析次序：`IDF_PATH` 環境變數 → `settings.local.json` 的
  `env.idf_dir` → `~/esp/esp-idf` → `<repo>/.idf/esp-idf`。子進程 env 會帶住；
  另外加 `PYTHONUTF8=1`（Windows cp950 唔會爛輸出）＋`PYTHONUNBUFFERED=1`
  （UI 進度要每行即時 flush，唔好等 8KB buffer）。
- 輸出：`stdout`＋`stderr` 合併（保留次序），`lines` 上限 4000 行（超過會截前面）。
- build **失敗唔係 HTTP error**：照回 200 + `ok:false` + `lines`（同 make.py 一樣，
  UI 直接顯示）；只有參數錯／make.py 缺失／已有 build 喺跑才 4xx。
- 同一時間只准一個 build（第二個 → 409）。結果記入 `state.last_build`，
  `/api/build/info` 會帶返出嚟，UI refresh 都知上次 build 咩事。
- UI「OTA 剛建好的 image」＝ `GET /api/build/artifact` 拿 blob →
  `POST /api/firmware`（`apply` 跟固件頁 checkbox；`expect_chip` 用 sidecar 的 chip）。
- **唔會改 firmware／唔會跑喺瀏覽器**：所有檔案系統／子進程都係 server 側。

## 模式預覽（四層合成，`#mode`）

pixel 子系統係**四層**，唔好混：

| 層 | 檔案 | 內容 |
|---|---|---|
| effect | `pixel/effects/effects.json` | 波形 program（七工具）＋空間參數 |
| mapping | `pixel/map/*.json` | 群組排列（`groups[].sel` 按硬體型別選燈） |
| mode | `pixel/modes/*.json` | `map:[{group, effect, write, range}]` ＋ `mapping`／`play_loop`／`maxF` |
| 播放清單 | `pixel/registry.json` | `list`（mode 序列）＋ `auto_play` |

「🧩 模式」頁：載入裝置 `/pixel` 樹（registry＋modes＋map＋effects）→ 選 mode →
照 `pixel_task` 的 scatter 語義合成整條鏈：

- 單通道（`r/g/b/w`）讀 `vals[k]`；`rgb` 讀 `vals[3k..3k+2]`；`rgbw` 讀 `vals[4k..]`
  （同 `pixel_layout._scatter_*` 一致）
- `range` 用 Python slice 語義（`0:16`、`16:32`、`:`…），燈鏈長度會自動跟 range 最大值
- 50 fps 播放／step 0；下面列出 mode.map[] 同 registry.json 原文

> **限制**：離線預覽假設「群組 = 整條鏈、順序排列」（硬件 controller 數量在板上面）。
> 多 controller／跳線的實際 offsets 要連板用 `pixel_layout` 的 controller 表才知。

### 8×8 燈泡模擬器＋white mix

同一頁再落有 **8×8 圓形燈泡**（canvas `#modeMatrix`，64 px＝8×8）：

- 用上面 `composeFrame()` 的 64 px RGBW 畫；黑底＋燈座＋可選 glow（`#modeGlow`）。
- `White mix` 滑桿 `#modeWhite` 0..100（HTML 初始 80；**載入 mode 後跟該 mode 的
  `white`**，例如 `breathe` = 0）：`out = out*(100-w)/100 + 255*w/100`，
  **R/G/B/W 四通道都做**（同 firmware）。w=0 = 純效果；w=80 = 80% 白＋20% 效果。
- `顯示 ×8`（`#modeGain`，預設開）只放大預覽，唔改 firmware；chip 會標明「顯示×8」。
  低亮度 `breathe` 實際只有 0–23/255，開增益才容易睇到呼吸。
- 顯示係 RGBW→RGB（W 併入三色）；1D strip（`#modeStrip`）保留、用同一份 frame。
- **重新載入 /pixel**（`#btnModeReload`）：`0xF06F`，改檔不用重開。
- **讀取裝置 frame**（`#btnModeRead`）：`POST /api/cmd`
  `{"cmd":"0xF06B","payload_hex":"","expect":["0xF06C"],"timeout":5}`，回覆 JSON
  `{"px":64,"seq":N,"hex":"…512 hex…"}` → 每 4 B 一顆（R,G,B,W）畫**實際** frame。
  firmware 未支援就只出 toast＋`modeFrameInfo` 顯示失敗，唔會 crash。
- **模擬模式**（`--sim`）也支援 `0xF06B`／`0xF06D`／`0xF06F`，所以無板都可以把
  「載入 → 預覽 → 讀 frame → 切 mode → reload → Build → OTA」整條 UI 跑一次。

```bash
# 讀 firmware 最近一幀（64 px × 4 B = 512 hex）
curl -s -X POST http://127.0.0.1:8011/api/cmd -H 'Content-Type: application/json' \
  -d '{"cmd":"0xF06B","payload_hex":"","expect":["0xF06C"],"timeout":5}'
```

### Show 全流程卡（`#mode`）

「載入 `/pixel` → 8×8 預覽 → Build → OTA → 讀 device frame」一卡走完：

1. **載入 /pixel**：同「載入裝置 pixel 樹」（manifest → modes／map／effects／registry）
2. **預覽 8×8**：即時用合成 frame（white mix 跟滑桿）
3. **Build**：`BuildApi.build()`（同固件頁 Build 卡一樣：`/api/build/start` → `/api/build/job`，即時進度；板／project 用固件頁揀的）——唔使跳頁
4. **OTA**：`GET /api/build/artifact` → `POST /api/firmware`（需要已連線）
5. **讀 device frame**：`0xF06B` 讀 firmware 實際送出的 64 px

`flowLog` 會逐步寫低每一步（成功／失敗都唔會斷）。只想手動做，固件頁第 0 卡
一樣有齊 Build／OTA；兩邊共用同一份 `BuildApi`（`61-build.js`）。

## 波形模擬器（七工具合成，`#wave`）

左邊 rail「🌊 波形」＝離線波形預覽：讀 `program`（`keep`／`math_now`／`square_wave_now`／
`tri_now`／`pulse_wave`／`pulse`／`starter`），用**同 firmware 一樣嘅公式**（`nc_px_engine_program`）
即時算波表，畫整條燈鏈＋時間曲線＋段組合，50 fps 播放。**唔使連板**。

| 入口 | 用法 |
|---|---|
| 貼 JSON | effects.json／單一效果／純 program 陣列 → 「解析／預覽」 |
| 讀取裝置檔案 | 填路徑（例如 `/pixel/effects/effects.json`）→ 經 `/api/file` |
| 列出裝置效果 | 由 manifest 篩 `/pixel/effects/*.json` → 下拉即載（要連線） |
| 開啟本機檔 | 直接揀 `.json` |
| IDE | 開檔後按工具列「🌊 波形」→ **由裝置路徑直接讀同一個檔**（唔使貼），URL 變成 `#wave?file=…`，refresh 都仲喺同一條效果 |

- **段編輯**：表格即場改 `type／end_Time／l_max／l_lim／F／phi`，畫面即時更新；
  「＋段」「✕」增刪；「複製 JSON」帶走。
- **存到裝置**：`PUT /api/file?path=…`（預設 `/pixel/effects/effects.json`），
  會保留原檔的 `version`／其他效果，只換被編輯嗰條。
- deep link：`#wave`（空白）或 `#wave?file=/pixel/effects/effects.json`（自動讀裝置檔）。
- `static/index.html` 的 js／css 有 `?v=` 版本戳，改前端之後唔會食到舊 cache。

## 容器檢視（`.nct` / `.nce` / `.nca`）

IDE 左邊檔案樹揀 `.nct`／`.nce`（或任何帶 NCM magic 的 `.nca`）→ 右邊會出容器摘要：

- **檔頭**：magic／ABI／flags（AOT／MANIFEST）／payload offset+size+CRC／target／manifest offset；
- **manifest**：kind（task／effect）、core／layer／prio、fps／px、mem／stack／budget、宣告指令（外掛私有 cmd）；
- **meta**：name／desc／usage、`requires`（type／name／bytes／exclusive）、`provides`；
- **驗證**：magic／版本／payload CRC／區塊界線；有問題會逐條列出（仍然會顯示已讀到的部分）；
- `.nca` 等未知副檔名會照樣解析，但會提示「裝置只掃 `.nct`／`.nce`，唔會載入」。

API：`GET /api/container?path=/tasks/xxx.nct`（server-side 讀 FAT，唔會把整份檔落瀏覽器）。
解析器在 `container.py`（純 Python，同 `tools/ncm.py`／`nc_ncd.h` 對齊）。

## 共享 log／AI API（重點）

序列埠由 server 擁有；AI **唔會**再開第二條 COM port。所有操作經 REST：

```bash
# 看最近 100 行（同一份 ring：line／frame／activity）
curl -s 'http://127.0.0.1:8011/api/log/tail?n=100'

# AI 讀狀態（活動面板會見到 [ai] GET /api/status）
curl -s -H 'X-Actor: ai' 'http://127.0.0.1:8011/api/status?keys=sys'

# AI 改檔（server 會自動 confirm；活動面板見到 [ai] PUT /api/file）
curl -s -X PUT -H 'X-Actor: ai' --data-binary @config.json \
  'http://127.0.0.1:8011/api/file?path=/config/config.json'

# AI 留一句話（純活動記錄）
curl -s -X POST -H 'X-Actor: ai' -H 'Content-Type: application/json' \
  -d '{"text":"檢查 /config/system.json"}' 'http://127.0.0.1:8011/api/log/note'

# AI 能力清單
curl -s 'http://127.0.0.1:8011/api/ai'
```

- 讀取只會回最近 ring（預設 4,000 個事件）；`since=<seq>` 可以增量拿。
- 多裝置：`GET /api/devices`、`POST /api/select {"device":"..."}`；
  讀指定裝置 log 用 `GET /api/log/tail?device=/dev/cu.usbmodem1401&n=200`。
- UI 會跟隨 server 的 active device（AI 切換時 UI 會自動切）；如果 IDE 有未儲存檔案，
  會提示並切回原裝置，避免覆蓋。
- WebSocket `/ws/log` 連上會先收到 `backlog`，之後即時；事件帶 `device`，
  UI 只顯示 active 裝置；多個瀏覽器可以同時看。
- 所有 mutating API 同 `X-Actor: ai` 的讀取都會寫入 `activity`；UI 底部「活動」分頁即時顯示。
- UI 右上角會顯示誰在做什麼（actor）；AI 的操作唔會再隱形。
- 檔案寫入會廣播 `file_changed`：IDE 有開同一個檔會自動 reload；如果本地有未儲存修改，
  會提示「AI 改了這個檔，儲存會覆蓋」——兩邊同時編輯不會靜默蓋掉。

### AI 控制新引導流程（2026-12-24）

`GET /api/ai` 而家有 **49** 個 endpoint entries，並加咗 `guided_flow` 說明：

- `GET /api/build/info` 多咗 `webBuildsDir: "web_tools/webmaster/builds"`。
- **建置**：`POST /api/build/start` body `{board, project?, backend:"auto", tests?, fresh?}`
  → 202 job snapshot（有 `id`）→ `GET /api/build/job?since=N` 逐段 poll（`lines[]`；
  completed 時有 `result`）→ `ok`／`rc`／`artifact`。sync `POST /api/build` 仍保留。
- **揀已 build 映像**：`GET /api/build/artifacts?board=<>&project=<>` → `items[].path` →
  `GET /api/build/artifact?path=<path>` 拿 `.bin`。
- **燒錄**（AI 用 server 兩種；唔好自己開 COM port）：
  - `POST /api/firmware?apply=1&expect_chip=esp32s3`（body＝app .bin）；
  - `POST /api/flash/esptool?offset=0x0&baud=460800&chip=esp32s3&before=usb_reset`
    （body＝.bin）。
  - `POST /api/flash/full?path=<WebMaster build .bin>&baud=460800&before=usb_reset`
    （安裝完整 bootloader＋分割表＋ota_data＋app；要 ROM／download mode 的 port）。
  - **Web Serial 頁面燒錄係 Chrome／Edge 瀏覽器限定，AI 用唔到**；AI 用上面 OTA／esptool。
- **Catalog／板／project**：`GET /api/build/catalog`、`POST /api/build/catalog/sync
  {confirm:true}`、`GET/POST /api/build/catalog/project/*`、`POST
  /api/build/catalog/board/new` 全部已有 docs entry；`guided_flow.build` 有 mapping。
- **連線／port 管理**已補入 `/api/ai`：`GET /api/ports`、`POST /api/connect
  {port:"COM6",activate:true}`、`POST /api/disconnect`、`GET /api/port/state`、
  `POST /api/port/release`、`POST /api/port/reclaim`。
- **UI-only**（唔經 server API）：Step 0 的「燒錄／建立固件」切換、method tab 的
  前端 active state、browser Web Serial 燒錄。其餘做嘢嘅 endpoint 全部有。
- 其餘非此 flow 的 subsystem（LVGL／drive／test／env）仍然唔在 `/api/ai` 清單；佢哋
  各自有 route／UI，唔屬今次引導流程。

API-only 實測：

```bash
curl -s -X POST -H 'X-Actor: ai' -H 'Content-Type: application/json' \
  -d '{"board":"ESP32-S3-Matrix","backend":"auto"}' \
  http://127.0.0.1:8011/api/build/start
# → 202 {"id":"b-…","running":true,…}
curl -s 'http://127.0.0.1:8011/api/build/job?since=0'
# → running=false, result.ok=true, result.artifact="web_tools/webmaster/builds/ESP32-S3-Matrix.bin"
curl -s 'http://127.0.0.1:8011/api/build/artifacts?board=ESP32-S3-Matrix'
```

### Deep link

```
http://127.0.0.1:8011/#launch                                   # 啟動腳本頁（入門頁）
http://127.0.0.1:8011/?file=/config/system.json#ide             # IDE 直接開檔
http://127.0.0.1:8011/?panel=activity#ide                       # 預設顯示活動分頁
```

`#launch` 啟動頁；`#ide` 開 IDE；`file=` 自動開檔；`panel=activity` 預設顯示活動分頁。

> 冇 hash 時預設開 **`#launch`**（入門頁）；如果連上裝置就自動跳去 `#device`。
> 鍵盤 `1`–`6` 依次係 啟動／設備／IDE／隨身碟／固件／指令。

## IDE

- 左邊樹由 `/manifest.json` 砌；`⟳` = `FILE_SCAN(0x200B)`；檔案有 **JSON／C／PY／MD／JS／BIN 顏色分類**。
- 多 tab；每個 tab **只有一粒點**：顏色＝檔案類型（JSON 橙／C 藍／PY 綠／MD 紫／JS 黃／BIN 紅）、**空心圈＝未儲存**（2026-12-08 用家：以前類型點同未儲存點都係 `#f0a53c`，並排睇落重複）；工具列另有「未儲存」chip。`Ctrl/Cmd-S` 儲存、`確認`／`復原`（.bak）、下載、**刪除**。
- **JSON lint**：即時標紅、gutter 標記、`JSON ✓ / ✗`；**格式化**（`Ctrl/Cmd-Shift-F`）。
  格式化一律經 `POST /api/format`（`formatting.py`，server 係唯一真相）：壞 JSON **唔會改內容**，
  只回報「第幾行、第幾欄」；副檔名唔係 `.json` 或檔案 >1 MiB 直接拒絕。
- **排版風格「摺得落就摺」**（用家 2026-12-08 定案）：object 的成員可以擠成一行
  （巢狀 object 一齊 inline）而且 ≤ `INLINE_MAX`（140 欄）→ `{`／`}` 各自一行、
  **成員擠同一行**；唔摺得就一員一行、個別成員再遞歸摺。**array-of-object 一定
  一項一行**（`"tasks": [`／`"list": [`）；scalar array 一行 `[0,1]`。例如板上
  `/config/hardware.json` 的 SPI：

  ```json
  "ETH": {
    "enable": 0,
    "driver": "rmii",
    "phy_type": "IP101",
    "phy_addr": 1,
    "GPIO": {
      "mdc": -1,"mdio": -1,"ref_clk": -1,"spi": -1,"cs": -1,"rst": -1,"int": -1
    }
  },
  "SPI": {
    "enable": 1,
    "list": [
      {
        "baudrate": 80000000,"phase": 0,"polarity": 0,"GPIO": {"sck": 21,"miso": -1,"data": [14]},"host": -1
      },
      {
        "baudrate": 40000000,"phase": 0,"polarity": 0,"GPIO": {"sck": 8,"mosi": 9,"miso": -1}
      }
    ]
  },
  ```

  前端顯示（原始 STATUS／指令結果／LVGL JSON／registry）用 `00-core.js` 的
  `fmtJson()`，**同 Python 側同一套規則**；server 仍然係編輯器「格式化」的唯一真相。
- **叫咩名**：呢種排版係 **fit-to-width pretty printing**（Wadler–Leijen pretty printer
  的 `group`／`fits`：塞得落就「flat」一行、塞唔落就「break」多行），俗稱
  **compact-if-fits**；我們額外加「array-of-object 永不放行」＝ record per line。
- **可調參數**（`web_tools/settings.json` 的 `format` 段；`/api/format` 單次亦可覆寫，
  settings 每次 request 重讀，改完**唔使重啟**）：

  | 參數 | 預設 | 作用 |
  |---|---:|---|
  | `format.inline_max` | 140 | 一行最多幾多字；**0 = 完全唔摺**（回復一員一行） |
  | `format.min_depth` | 0 | 幾深先開始摺；`2` = 只摺第 2 層或以下（section 唔摺、record 摺） |
  | `format.sort_keys` | false | 輸出時按 key 排序 |

  例：`{"inline_max": 0}` 完全唔摺；`{"min_depth": 2}` 用「深度」而唔係「長度」控制
  邊一層摺；`{"inline_max": 200, "min_depth": 2}` 深層 record 可以長到 200 字。
- **主題**：Bench／Material／Dracula／Nord／Solarized（離線 CSS；記在 localStorage）。
- **拖拉上載**到整個 IDE；上載／儲存都走 CDC FAT `BEGIN → CHUNK → END`，server END 後自動 `FILE_CONFIRM`。
- CodeMirror 5、lint addon、主題全部 vendor 在 `static/vendor/codemirror/`（離線可用，含 LICENSE）。
- 二進位檔會自動改為下載。

## 燒錄：三條路徑（揀對那條）

| | ① NC4 OTA | ② server esptool | ③ 頁面燒錄（esptool-js） |
|---|---|---|---|
| API | `POST /api/firmware` | `POST /api/flash/esptool` | `POST /api/port/release` → 瀏覽器 → `/api/port/reclaim` |
| 協議 | `0x2210` caps → `0x2201` BEGIN → `0x2202`×N → `0x2203` END → `0x2220` APPLY | esptool ROM（`--no-stub`） | esptool-js（Web Serial） |
| 要放開序列埠 | **唔需要** | 需要（server 自動做） | **需要**（手動交接） |
| 要 download mode | 唔需要 | 需要（或 USJ） | 需要（或 USJ） |
| 速度 | 實測 194–213 KB/s | P4 ~1 MB/17 s | 視 USB／baud |
| AI／CLI 可用 | ✅ | ✅ | ✅ **可發起**（`POST /api/flash/request`；最後一下要人按） |
| 適用 | S3／C3 日常更新 | P4、救磚、首燒 bootloader | 零安裝、Chrome／Edge |

**建議**：S3 日常用 ①；P4／救磚用 ②；想純瀏覽器不裝 Python 用 ③。

### 頁面燒錄的序列埠交接（③ 的關鍵）

COM 埠同一時間只有一個主人。所以 UI 是「三步」而不是一個按鈕：

```
1 · 交出序列埠   POST /api/port/release   → server 關 link，記住 State.handover
2 · 揀埠並燒錄   navigator.serial.requestPort() → ESPLoader.main() → writeFlash()
3 · 交還序列埠   POST /api/port/reclaim   → server 重新連線（自動）
```

- 交接期間 server **唔會**偷偷重開埠（否則就是搶埠）；其他 API 會回
  `409 序列埠已交畀瀏覽器（頁面燒錄中）`，唔會靜靜 timeout。

### AI 也可以發起頁面燒錄（人在最後按一下）

**為什麼不能全自動**：Web Serial 的 `navigator.serial.requestPort()` 必須由
**user gesture** 觸發——這是瀏覽器安全模型，任何網站都繞不過，不是我們的限制。
所以做成「AI 下指令 → 人按一下 → 結果回 AI」：

```bash
# 1) AI 排隊（上傳 .bin bytes）
curl -s -X POST 'http://127.0.0.1:8011/api/flash/request?offset=0x0&mode=dio&freq=40m&size=4MB' \
     -H 'X-Actor: ai' --data-binary @app.bin
# → {"data":{"id":"1a1e…","status":"pending", …}}

# 2) UI 會自動彈出「AI 請求燒錄」橫幅（WS 事件 flash_request）；
#    人按「執行」→ 自動 release 埠 → 選埠 → 燒 → reclaim → 回報

# 3) AI 事後查結果
curl -s http://127.0.0.1:8011/api/flash/request
# → {"data": null, "history": [{"id":"1a1e…","status":"done"}]}
```

| API | 用途 |
|---|---|
| `GET /api/flash/paths` | 三條路徑邊條 AI 用得到、要唔要交接、`humanGestureRequired` |
| `POST /api/flash/request` | AI 排隊；**同一時間只准一個 pending**；上限 8 MiB |
| `GET /api/flash/request` | 目前 pending ＋ 最近 5 條歷史（AI 讀結果） |
| `GET /api/flash/request/{id}/image` | 瀏覽器下載映像去燒 |
| `POST .../claim` / `.../result` / `.../cancel` | UI 接手／回報（ok,error）／拒絕 |

安全與整潔：映像存 `webmaster/.flashq/`（gitignore），**燒完或取消即刪**；
請求帶 `by`（來源）、`note`、`offset`、mode／freq／size／eraseAll。

- `GET /api/port/state` 回 `{handover, port, ageSec, stale, browserFlash}`；
  `stale` = 超過 10 分鐘冇交還（頁面可能關了），可以手動 reclaim。
- 設 `flash.browser_flash=false` 可以整張卡停用。
- 瀏覽器只會列出 ESP 相關 VID（303A／10C4／1A86／0403）；**Safari／Firefox 沒有 Web Serial**。

### esptool-js 是 vendored 的

`static/vendor/esptool-js/`（308.5 KB，Apache-2.0，含 `LICENSE.txt` 與 `VENDOR.md`）。
`bundle.js` 是 **ES module**，所以多一層 `loader.js` 掛到 `window.esptooljs`
（本專案其他 JS 都是傳統 script，不用打包）。想改內部行為請改上游再重新 vendor；
本專案在 `65-browser-flash.js` 外面包一層（進度、錯誤、交接、自檢）。

## ESPTOOL 燒錄

- 頁面「固件」第 3 卡：offset／baud／chip／before／erase／揀 `.bin`。
- server 會**先放開序列埠**，跑 `esptool`（ROM／USJ），完成後自動重新連線；UI 同 AI 都不用自己搶 port。
- 「探測晶片」= `esptool --no-stub flash_id`（只讀，安全）。
- **S3 的 TinyUSB CDC 請用上面的 NC4 OTA**；ESPTOOL 適用於 P4 USJ、ROM download mode、或已經入 bootloader 的板。
- 已實測（P4-C6，`/dev/cu.usbmodem1401`）：探測回 `ESP32-P4`、16 MB flash；
  `offset=0x20000` 寫入 P4 app（1.0 MB）rc=0、約 17 s，完成後自動重連、STATUS 正常。
- esptool 寫入用 `--no-stub`（ROM）；P4 USJ 的 stub 上載會爛（`Invalid head of packet`），
  所以 server 固定走 ROM 路徑，速度慢一點但穩定。
- 為什麼不是瀏覽器的 Web Serial（esptool-js）：Web Serial 會同共享 broker 搶同一個 port，
  這樣就違背「UI／AI 同時用」；server-side esptool 用同一個 ROM 協議，功能等同但唔會搶線。

## CDC 檔案流程

1. USB 插住板，UI 連 CDC。
2. 「檔案」頁 → **重建索引**（`0x200B FILE_SCAN`）→ 讀 `/manifest.json` 砌樹。
3. 拖拉上傳：`BEGIN → CHUNK×N → END`（每包 4 KB，等 ACK）。
4. 覆蓋舊檔時 device 先留 `<path>.bak`；server 喺 END 成功後自動送
   `0x2008 FILE_CONFIRM`，所以正常唔會見到「待確認」。
5. 下載／編輯：`FILE_QUERY` → `FILE_READ` → 文字檔可直接改；儲存經同一 PUT，亦會自動 confirm。
6. 寫入需要裝置擁有 FAT；如果 `storage.mode=usb`，先按 **接管 FAT**
   （`0x1103 {"System":{"file_mode":1}}`）。

協議細節見 [`docs/03_notes/file-transfer.md`](../docs/03_notes/file-transfer.md)；
上板驗收見 [`docs/02_guides/esp-webmaster-test.md`](../docs/02_guides/esp-webmaster-test.md)。

## 快取字典（NCDICT v1；`#cache`）

Option A 之後所有 cache 檔都係 ID-addressed `.ncst`，由 `/cache/keys.ncst` 統一講
`(kind, id) → 屬性＋payload`。左邊 rail「快取」直接讀呢個字典（`keys.ncst` 自己唔入
NCMANIF，所以唔靠 manifest）：

| API | 作用 |
|---|---|
| `GET /api/cache` | 下載 `/cache/keys.ncst` → `{ok, dictionary, entries, summary, issues}`；`entries` 有 kind／owner／flags／state／payload／size／source_fp／ver／gen／updated_ms／attrs（MODE：name_id／mapping_id／assets_hash／layout_key）；`removable` 只對 dynamic／非 pinned 為 true |
| `POST /api/cache/scan` | 送 `0xF06F` pixel reload（expect `0xF070`）＋ `0x200B FILE_SCAN`（冇 ack）；兩個獨立試，回 `{ok, partial, sent:{reload,scan}, reload, scan}` |
| `POST /api/cache/delete` | body `{kind, id}`（kind 可係 id 或名）；只准 dynamic／非 pinned → 刪字典指明的 `/cache/<payload>` → 送 `0xF06F` 等 owner reconcile；fixed／pinned 回 409；payload 一定由字典取，唔接受 caller 路徑 |
| `POST /api/cache/verify` | 下載字典＋manifest → 逐條檢查 payload 存在／大小／檔頭 magic＋ver／manifest；回 `{ok, checks[], issues[], summary}`；missing／size mismatch／magic／ver 係 error，manifest／legacy／孤兒檔係 warning |

- 字典唔存在（舊 firmware／cache 未 init）或損壞：`GET /api/cache`、`verify` 都回 **200 + `ok:false`**＋`detail`＋`issues`（UI 顯示「字典缺失／損壞」，唔當連線失敗）。
- 字典 **fixed 9**：cfg／state／store／ui_registry／schedule／mode_catalog／name_dict／
  file_index，加 **`tft`**（kind 11／owner 10／payload `tft.ncst`＝NCTFT v1：boot 由
  `/data/tft/*.json` 打包嘅多 profile TFT cache；詳見
  [`ports/TFT/README.md`](../ports/TFT/README.md)）。`tft` 係 fixed，唔可以喺
  WebMaster 刪；`tft.ncst` 寫成功後會入 NCMANIF（`/cache/tft.ncst`）。
- `0xF06F` 只係**排隊**：owner（paint 等）喺背景 reconcile，所以 Scan／Delete 之後 UI 等約 1 秒再 Refresh 先見到字典更新。
- Verify 只讀 payload 頭 64 B（唔成個下載）；`payload_crc` 只顯示字典值，唔重算。manifest 讀唔到只 warning，仍做直接 `FILE_QUERY` 探測。
- 冇字典／舊 firmware 時 UI 照開，顯示提示；`scan` 仍可試（若 firmware 支援 0xF06F）。

## 協議

| 指令 | 用途 |
|---|---|
| `0x1101` STATUS_GET | sys / storage / log |
| `0x1103` STATUS_SET | `System.file_mode`（0=交還、1=接管）、`fs_format`、`log_debug_mode` |
| `0x100F` REBOOT | 重啟 |
| `0x2001–0x2004` | 上傳（BEGIN/CHUNK/END/ACK） |
| `0x2005` FILE_QUERY | 單檔 metadata |
| `0x2007` FILE_READ | 下載（回 `0x2002`） |
| `0x2008/0x2009/0x200A` | CONFIRM / DELETE / UNDO |
| `0x200B` FILE_SCAN | 重建 `/manifest.json` |
| `0x22xx` OTA | 固件更新（`0x2210` caps；`0x2201/0x2202/0x2203/0x2220`） |

所有 device 操作經一把 lock 序列化；log 行（`0x1E`）同 NC4 幀由同一個嚴格分幀器分流。

## 環境自檢與安裝（`env.py`／`/api/env*`）

開機時自動檢查一次（只讀，不寫任何東西），缺的項目會印出來並指向「環境」頁。

```bash
curl -s http://127.0.0.1:8011/api/env | python -m json.tool | head -40
```

回傳要點：

- `tools[]`：11 項（python／pip／deps／esptool／git／cmake／ninja／node／
  **idf**／**idf_toolchain**／serial_driver），每項有 `status`（ok／warn／missing）、
  `version`、`impact`（缺咗有咩後果）、`fix`（點補）。
- `ready{}`：**五種能力分開講**，因為「燒得到」不等於「建置得到」：
  `run_server`／`flash_nc4_ota`／`flash_esptool`／`flash_browser`／`build_firmware`。
  例如沒有 ESP-IDF 時 `build_firmware=false`，但三種燒錄仍然 `true`。
- `wsl{}`：**WSL 自動探測**（只讀）——`{supported, exe, distros[], usable, error, checkedAt}`。
  每個 distro 有 `name`／`version`／`default`／`state`（`ok`／`error`／`no-idf`／
  `no-repo`／`no-python`）／`usable`／`error`／`idfs[{path,version}]`／`wslRepo`。
  探測方法：Windows 註冊表拎 distro 清單 → `wsl.exe -d <name> -- sh -s`（script 由
  **stdin** 餵入；唔可以用 `sh -c <多行 script>`——wsl.exe 經 Windows command line
  會拆爛 `$d`／引號，實測 IDF 永遠探唔到）睇 `$HOME/esp/esp-idf`、`$HOME/esp-idf`、
  `/opt/esp-idf`、`$HOME/esp/esp-idf-*` 有冇 `tools/idf.py`、repo 路徑見到未、
  有冇 `python3`。**唔會**自動裝 WSL／改設定。
  有 60s cache；撳「重新檢查」會 `GET /api/env?refresh=1` 強制再探。實測
  `Wsl/E_ACCESSDENIED` 會如實顯示喺該 distro 的 `error`（唔會扮搵到／扮可用）；
  如因 **Low Mandatory Level**（DSH workspace-write 沙箱把 workspace 內 exe 標低
  integrity；由此 exe 啟動嘅 Python 叫 wsl.exe 會被拒）會多一個 `hint`。修法：
  `icacls <venv>\Scripts\python.exe /setintegritylevel Medium`，再由佢重開 server。
  UI「環境」頁有「WSL 建置環境（自動查找）」卡（`#envWslCard`）。
- `build{backends[], ready}`：每個 backend 有 `{id, label, ok, detail}`。
  **`ready.build_firmware` 會跟真正行得通的 backend**：Windows 要
  `native_build_ready()`（IDF `tools/idf.py`＋IDF Python env＋env PATH 有 cmake／ninja）
  或者 WSL `usable`；POSIX 就 IDF＋cmake＋ninja＋工具鏈。以前 Windows 上 IDF／gcc
  存在但 `bash` 唔可用，舊公式照報「可用」＝假陽性；已修。
- `installDir`：IDF 預設安裝位置（`~/esp/esp-idf`，可用 `ESPWM_IDF_DIR` 覆寫）。

安裝（**一定要 `confirm: true`**，一次只准一個工作，輸出即時可讀）：

```bash
# 只裝 Web deps（幾十秒）
curl -s -X POST http://127.0.0.1:8011/api/env/install   -H 'Content-Type: application/json'   -d '{"what":"deps","confirm":true}'

# 裝 / 補齊 esptool
curl -s -X POST .../api/env/install -d '{"what":"esptool","confirm":true}'

# 裝 ESP-IDF（clone 官方 repo + install 腳本，10–30 分鐘）
curl -s -X POST .../api/env/install   -d '{"what":"idf","target":"esp32s3","confirm":true}'

# 追進度（since = 已讀行數）
curl -s 'http://127.0.0.1:8011/api/env/install?since=0'
```

#### 版本新鮮度：唔止「有冇裝」，仲要講「係唔係最新」

之前只顯示 `esptool OK v5.6.0`，用戶會以為「冇幫我更新」。現在會問 PyPI
（快取 6 小時，離線不報錯）並顯示：

| 顯示 | 意思 |
|---|---|
| `已是最新` | 已安裝 == PyPI 最新 |
| `5.3.1 → 5.6.0（可更新）` | 有新版本；行尾有「更新」按鈕 |
| `未知（離線？）` | 問唔到 PyPI，唔會當失敗 |

- 監看：`esptool`／`fastapi`／`uvicorn`／`pyserial`。
- `esptool` 的安裝命令已改成 `pip install --upgrade esptool`（**更新**，唔止安裝）。
- `auto_install` 為 `safe`／`all` 時，**esptool 有新版本也會自動更新**。

#### 開機自動安裝「做了什麼／為何冇做」——UI 睇得到

`/api/env` 回 `auto: {mode, plan, last}`，UI「環境」頁最上面一張卡會顯示：

```
開機自動安裝                        [all（含 ESP-IDF）]
  ❌ 唔可以自動補 idf：建置 firmware 唔可用，但冇可寫的安裝位置
  　→ 所有預設位置都唔可寫：… 請喺 settings.json 設 "env": {"idf_dir": "D:/esp/esp-idf"}
  套件版本：全部已是最新
```

- `plan` 就係「按你嘅模式，開機時會做咩」；`blocked:true` 會帶 `hint`。
- `last` 係上次自動安裝結果（成功／失敗＋時間）。
- 工具表每一行都有動作按鈕：缺的→「安裝」、可更新的→「更新」，
  一按就帶你去安裝卡並預選項目。

#### UI 一鍵設定（寫 `settings.local.json`，唔會改團隊的 `settings.json`）

- 「用可寫位置」：由 server **實測**每個候選的寫入權限，填第一個真正可寫的。
- 「儲存到本機設定」：把 `idf_dir`／`idf_version`／`idf_targets` 寫入
  `web_tools/settings.local.json`（API：`POST /api/env/config`），重開即生效。

#### 開機自動檢查與自動補齊（`env.auto_install`）

開機時一定做一次檢查；**會不會自動裝**由 `settings.json` 決定：

| 模式 | 行為 |
|---|---|
| `off` | 只檢查、只報告 |
| `safe` | 自動補 **deps／esptool**（便宜、必需）；**不會**自動裝 1–2 GB 的 IDF |
| `all` | 連 **ESP-IDF** 都自動裝（背景執行，不會阻住開機；用 `env.idf_version`／`idf_targets`／`idf_dir`） |

- 自動安裝**在背景 thread 跑**，server 照樣起；進度喺 UI「環境」頁即時睇。
- **失敗冷卻 6 小時**（`.env-auto.json`，gitignore）：避免每次開機重試拖慢啟動。
- 只缺 IDF 時會明確講「唔影響燒錄」，唔會嚇你。
- 預設就是 `all`（開機就檢查＋裝）；想只檢查 → `"env": { "auto_install": "off" }`。

#### 目標晶片：S／C／P 系列（清單由 ESP-IDF 本身提供）

> **重要（實際踩過的錯）**：晶片清單**不可以寫死**。使用者需要 `esp32s31`，
> 但寫死的清單沒有 → 程式報「唔認識嘅晶片」而令自動安裝失敗。
> 事實：IDF v6.1 的 `components/soc/` 就有 `esp32s31`（連 `c5`／`c61`／`h4`／`h21`）。

現在的做法（三層，**以 IDF 為準**）：

1. 已安裝 IDF → 讀 `components/soc/esp32*` 目錄（最快最準，不用 subprocess）；
2. 未安裝 → 讀 GitHub API 的 `components/soc`（快取 1 小時）；
3. 都失敗（離線）→ 用內建清單（含 s31／c5／c61／h4／h21，可能仍會過時）。

UI 的 chip 由 `GET /api/env` 的 `targets.live` **動態產生**（實測 13 款），
所以之後出新晶片會自動出現，不用改前端。預設勾選順序：
**UI 上次選擇 → 設定檔 `env.idf_targets` → 內建預設（S3／C3／C6／P4）**。

**未知名字唔會直接丟**：寬鬆模式（開機自動安裝／設定檔）會**保留並警告**，
交 IDF 自己判斷；只有 API 的嚴格模式才會拒絕明顯打錯的名字（並列出可用值）。

#### IDF 裝喺邊：會自動揀可寫位置

有些環境唔准寫家目錄（公司機／受控資料夾；本專案沙箱實測
`[WinError 5] 存取被拒: C:\Users\<user>\esp`）。所以：

- 候選順序：`ESPWM_IDF_DIR`／`IDF_INSTALL_DIR` → `~/esp/esp-idf` →
  `%LOCALAPPDATA%\esp\esp-idf`（Windows）／`~/.local/share/esp/esp-idf` →
  `~/.espressif/esp-idf` → **`<repo>/.idf/esp-idf`**（workspace 內，一定寫得入）→
  `%TEMP%/esp/esp-idf`；
- 會**實際試寫**一個檔案才當可用；
- **一個都唔可寫**時，開機不會白白跑 1–2 GB，而是直接講：
  `所有預設位置都唔可寫…請喺 settings.json 設 "env": {"idf_dir": "D:/esp/esp-idf"}`；
- 環境類失敗（權限／缺 git）**不記錄 6 小時冷卻**——修好設定重開就即刻再試。
- **`IDF_TOOLS_PATH` 會指去 `<idf_dir>/../tools`**：IDF 的工具鏈默認裝在
  `~/.espressif`，同樣會被受限環境擋住。指到同一個可寫位置，日後清理就係刪一個資料夾。
- 用 repo 內兜底時，1–2 GB 會落在 `<repo>/.idf/`（已 `.gitignore`）；
  想搬走就刪掉，或用「用可寫位置」揀返 `~/esp`。

```bash
# 多晶片（逗號）
curl -s -X POST http://127.0.0.1:8011/api/env/install -H 'Content-Type: application/json' \
  -d '{"what":"idf","version":"v6.1.1","target":"esp32s3,esp32c3,esp32c6,esp32p4","confirm":true}'

# 或用 preset
-d '{"what":"idf","target":"scp_mainstream","confirm":true}'
# 或用陣列
-d '{"what":"idf","target":["esp32s3","esp32p4"],"confirm":true}'
```

| preset | 內容 |
|---|---|
| `scp_mainstream` | s3／c3／c6／p4 |
| `s_only` | s2／s3 |
| `c_only` | c2／c3／c6 |
| `p_only` | p4 |
| `all` | 全部（很大） |

晶片名會驗證（不認識會列出可用值）；`all` 不可與其他混用；重複會去重。

#### ESP-IDF 的版本與「虛擬環境」實情

| 問題 | 答案 |
|---|---|
| IDF 有 Windows 版嗎？ | **有，官方支援**：`install.ps1`（本次安裝用）＋ `export.ps1`。macOS／Linux 用 `install.sh`／`export.sh`。 |
| 可以裝進 WebMaster 的 `.venv` 嗎？ | **不可以，也不需要**。IDF 會在 `%USERPROFILE%\.espressif\python_env\idfX.Y_py3.NN_env` **自建**一個 Python 環境，工具鏈在 `.espressif\tools\`。我們的 `.venv` 只服務 web server。 |
| Python 版本要求 | **3.10–3.14**（[官方 EIM 先決條件](https://docs.espressif.com/projects/idf-im-ui/en/latest/prerequisites.html)：3.14 已在 Windows／macOS／Linux 完整支援）。本機 3.14.6 ✓ |
| 有 `v6.1.0` 嗎？ | **沒有**。ESP-IDF 的 tag 慣例是 `v6.1`（發佈）＋ `v6.1.1`（修補），**沒有 `.0`**。要 6.1 系列請揀 `v6.1` 或 `v6.1.1`。 |
| 怎樣指定版本 | UI「環境」頁有**版本下拉**（由 GitHub 實時拉 tag，快取 1 小時）；API 用 `version` 參數。打 `6.1.0` 會自動翻譯成 `v6.1` 並在日誌說明。 |

```bash
# 版本清單（真實 tag）
curl -s 'http://127.0.0.1:8011/api/env/idf/versions' | python -m json.tool | head -20

# 指定版本安裝（用 v6.1.1；寫 6.1.0 會自動變 v6.1）
curl -s -X POST http://127.0.0.1:8011/api/env/install \
  -H 'Content-Type: application/json' \
  -d '{"what":"idf","target":"esp32s3","version":"v6.1.1","confirm":true}'
```

裝完之後 `make.py` 要知 IDF 在哪：

```powershell
# Windows（每次開新終端都要 export；或寫入 make_config.json 的 idf.path）
C:\Users\<你>\esp\esp-idf\export.ps1
```

```json
// make_config.json
{ "idf": { "path": "C:/Users/<你>/esp/esp-idf" } }
```

#### 實際安裝結果（本機，2026-11-18）

| 項目 | 結果 |
|---|---|
| ESP-IDF | **v6.1.1** @ `<repo>/.idf/esp-idf`（家目錄唔可寫 → 自動落到 repo 內，已 gitignore） |
| 工具鏈 | 5 個 target（s3／s31／c3／c6／p4）＋ cmake／ninja／openocd，**約 6.1 GB** @ `<repo>/.idf/tools` |
| IDF Python 環境 | `idf6.1_py3.14_env`（Python 3.14.6） |
| 結果 | 五種能力全部可用（含 `build_firmware`） |

> 體積比預期大：多 target 的工具鏈（xtensa／riscv gcc、clangd、openocd、cmake、ninja）
> 合共 **約 6 GB**。想搬去其他碟：刪掉 `<repo>/.idf`，用「用可寫位置」揀
> `D:\esp\esp-idf` 再重裝。

安裝時會自動處理兩個坑（都會被受限環境擋）：

1. `IDF_TOOLS_PATH` → 指去 `<idf_dir>/../tools`（預設喺 `~/.espressif`）。
2. `PIP_CACHE_DIR`／`TMP`／`TEMP` → 指去 `<tools>/pip-cache`、`<tools>/tmp`
   （否則 pip 建 wheel 時會 `[WinError 5]` 而整個安裝失敗，實測見過）。

#### Windows 原生 vs WSL（本機實測）

| 項目 | Windows 原生 | WSL2（ext4） | WSL2（/mnt/c） |
|---|---|---|---|
| 進程建立（300 次 `git`） | **14,980 ms** | **254 ms** | — |
| 小檔 I/O（300 個） | **180 ms** | **196 ms** | **1,583 ms** |
| hello_world 清建置 | **27.7 s** | 未裝 | — |

- 差異主要來自**進程建立**（Windows 慢約 59×），所以專案越大差距越明顯；
  小專案（hello_world）只係 27.7 s，唔算「慢好多」。
- **最差組合**：原始碼放 `C:` 但用 WSL 建置（`/mnt/c` I/O 慢 8 倍）。
- WSL 燒錄要 `usbipd-win` 轉發埠，多一層脆弱點；本工具本質係 Windows（COM＋UI）。
- **2026-12-24 起**：WebMaster 會自動探 WSL（`env.py` 的 `wsl` 報告）並列出可用
  distro 做 backend；如果 WSL 權限唔得（`Wsl/E_ACCESSDENIED`），WSL 下拉會
  disabled，自動改用 Windows 原生 IDF（`make.py` → `ncbuild/env.py::idf_run()`，
  唔經 bash／WSL）。Windows 原生建置需要 IDF 自己的 Python env；`idf_env()` 自己
  砌 PATH（bundled cmake／ninja／gcc）。`make.py doctor` 亦改成 direct
  subprocess（board check／pyserial／idf.py --version／esptool）。
  **實測本機真因**：DSH 沙箱的 workspace exe 繼承 `Low Mandatory Level` → 由佢啟動
  嘅 Python 叫 `wsl.exe` 回 `E_ACCESSDENIED`；`icacls ... /setintegritylevel Medium`
  之後（唔使 admin）WSL Ubuntu（`/home/user/esp/esp-idf` v6.1.1）真 build 成功
  （Matrix 111.77 s／1,084,944 B／rc=0）。Windows 原生同 WSL 兩條 backend 都可用；
  2026-12-24 用家指示 **`auto` 改 WSL 優先**（本機 Windows 裝唔到 6.1.1），WSL
  唔可用才 fallback 本機；UI backend 下拉仍可指定 `make.py`／`WSL · Ubuntu`。
- 想加速（Windows 上）：開 `ccache`（IDF 支援 `CCACHE_ENABLE`）、
  把 `.idf` 同 `build` 目錄加入防毒排除。

#### `export.ps1` 的限制與替代

`export.ps1` 會用 `psutil` 偵測父 shell；在非互動／短命進程（由 server 起的子進程）
會 `psutil.NoSuchProcess` 而失敗。所以：

```powershell
# 互動終端（正常用法；要 -ExecutionPolicy Bypass）
$env:IDF_TOOLS_PATH='<repo>\.idf	ools'
powershell -ExecutionPolicy Bypass -File '<repo>\.idf\esp-idf\export.ps1'
```

工具內部唔靠 export：`env.idf_env()` 自己砌 `IDF_PATH`／`IDF_TOOLS_PATH`／
`IDF_PYTHON_ENV_PATH` 同 `PATH`，所以「檢查」同「建置」都唔需要先 export。
`make.py` 亦已識搵 `<repo>/.idf/esp-idf`（`tools/ncbuild/env.py::idf_path_for`）。

安全設計：

- **不覆蓋非空目錄**：`idf` 安裝若目標資料夾存在又非空、又不是 IDF repo → 停手並報錯
  （`rc=-2`），不會刪你的檔案。已存在的 repo **不會**自動切版本（會提示你自己換）。
- 目標晶片名會驗證（只准 `[a-z0-9,_-]`），且命令以 list 形式傳給 `Popen`，不經 shell。
- 安裝命令全部可在 `env.install_command()` 檢視（不執行）。

### WebMaster server 重啟／停止（環境頁，2026-12-24）

- `#env` 最底新增 `#serverCtlCard`：
  - `#btnServerRestart`「↻ 重啟 server」：confirm → `POST /api/server/restart {confirm:true}`；
    UI 會見「重啟中…」，之後每 1.2 s poll `GET /api/info`（最多 90 s），server 返嚟就
    自動 `location.reload()`。
  - `#btnServerStop`「■ 停止 server」：confirm → `POST /api/server/stop {confirm:true}`；
    成功後 state「已停止」、兩個掣 disabled；再開要手動執行 `run.py`。
  - `#serverCtlState`／`#serverCtlHint` 顯示狀態。
- Server：`run.py` 唔再用 `uvicorn.run()`，改 `uvicorn.Config`＋`uvicorn.Server`，
  並將 `app.state.uvicorn_server`（Server object）、`server_host`、`server_port`
  放入 app.state；兩個 endpoint 都是 `time.sleep(0.35)` 之後 set `uv.should_exit=True`
  （等 response 送出）做 graceful shutdown。
- 守門：`confirm:true` 要；`state.build_job.running` 或 `env.INSTALLER.running` → 409；
  冇 `uvicorn_server`（唔係用 run.py 啟動，例如 TestClient）→ 409。
- 重啟 helper `server_ctl.py`：endpoint 用 detached helper 子進程（env `ESPWM_SERVER_CTL`
  傳 pid／host／port／cmd／cwd／log），helper 等舊 PID 死＋port 放返（最多 45s），
  再用原本 sys.argv 加 `--no-open`（避免重複開 tab）重新開 run.py；stdout/stderr
  去 `%TEMP%/esp-webmaster-server.log`。Stop 唔需要 helper。
- `/api/ai` endpoints 加 `POST /api/server/restart`／`POST /api/server/stop`
  （body 都係 `{confirm:true}`）。
- Tests：新 `tests/test_server_ctl.py` 7 個（restart_command args＋--no-open、兩個
  endpoint confirm 400、restart helper called + should_exit、stop should_exit、
  build 中→409、冇 uvicorn_server→409、`/api/ai` 有兩個 endpoint）。
  pytest **499 passed／2 skipped／2 failed**（同一對舊 lvgl assertion）。
- 真 browser 驗（`#env`；script 90-env v=20261224d）：
  - 舊 server listener PID 6008；按重啟→見到 server down → 新 listener **13924**；
    page 自動 reload 返 `#env`，`connected=true`、`serverCtlState=運行中`。
  - 按停止→0.5s 內 listener 消失／`/api/info` 連唔到；DOM
    `serverCtlState=已停止`、hint 顯示要 run.py 再開、兩個掣 disabled。
  - 手動 `Start-Process` run.py 再開 → 新 listener **20452**；reload `#env` →
    `connected=true`、state 運行中。Screenshot：`artifacts/webmaster-server-control.png`
    （gitignored）。

## 測試

```bash
cd webmaster
python -m pytest -q
```

**425 個測試**（macOS 2026-12-22：424 passed ＋ 1 skipped；Windows 無管理員權限時
多個 symlink 測試可能 skip）：
NC4 codec／分幀、模擬裝置檔案協議、OTA、REST/WS、drive API、
共享 log／activity／AI actor、esptool 命令組裝、firmware ↔ UI 指令碼契約、C 語法 parse、
**容器解析**（`.nct` header／manifest／CRC）、**啟動腳本**（分類／平台／防穿越）、
**快取字典**（NCDICT golden bytes／CRC／壞檔／安全 payload 名／API／delete 防護／verify 問題分類）、
**機器檔**（NCCFGC cfg 快照／NCRED UI registry／NCSCHED／NCDICT；未知 magic 唔扮權威）、
**JSON 格式化**（正確輸出／壞 JSON 帶行欄／非 JSON 拒絕）、**設定檔**（優先次序／預設池／壞值帶 key 名／auto_port／位置在啟動器同層）、
**真板偵測**（VID 白名單／排除 AMT 藍牙／prefer_port）、
**前端模組**（載入次序／use strict／語法／$("#id") 都存在）、
**序列埠交接**（release／reclaim／409 文案／交還後重連）、
**環境自檢與安裝**（報告形狀／唔會偷裝／confirm 必填／唔覆蓋非空目錄／命令組裝）、
**AI 燒錄請求**（佇列／映像回讀／claim→result／取消／上限／同時只准一個）、
**IDF 版本**（`v6.1.0`→`v6.1` 翻譯／系列取最新修補／未知版本警告／clone 帶 `--branch`）、
**多晶片與自動補齊**（S／C／P 預設／preset／去重／未知晶片／off-safe-all 決策／6 小時冷卻）、
**新晶片容錯**（S31 接受／清單以 IDF 為準／未知名字保留而唔丟／內建清單含 c5·c61·h4·h21）、
**版本新鮮度**（PyPI 比較／離線不報錯）、**env 設定 API**（寫 local／唔改團隊檔／schema 驗證）。

> Windows 上用 `python -m pytest -q` 即可；測試**唔用** pytest 的 `tmp_path`
> （sandbox 會為它加只俾建立者的 ACL，之後 `scandir` 會 WinError 5），
> 一律用 `tests/conftest.py` 的 `workdir` fixture。

## 限制

- 一個 server 可以連多台（每台一條序列埠）；UI 用 header 的 device selector 切換，
  AI 用 `device=`／`/api/select`。唔使再為第二塊板開第二個 server。
- server 獨佔 port 時，**唔好**再開 `nc4.py`、`esptool` 或第二個終端直接連；AI 用 REST。
- 上傳係 4 KB chunk + 逐包 ACK（stop-and-wait）。
- 每次改檔後 UI 自動 `FILE_SCAN`；FAT 很大時會慢少少。
- 未做斷點續傳、`FILE_MOVE`、SD 寫入；拖完檔仍然要 `REBOOT` 才生效。
- `--sim` 用 `.simfs/` 做虛擬碟；ESPTOOL 在 sim 模式會被拒絕。
- P4 的 NC4 OTA（`0x2201` BEGIN）目前回 `err_begin_partition_conflict`：板上運行的 partition table
  不是這份 16 MB（ota_0/ota_1）表。要 P4 用 NC4 OTA，先用 ESPTOOL 燒 bootloader＋partition table；
  否則 P4 請用 ESPTOOL，S3 用 NC4 OTA。
