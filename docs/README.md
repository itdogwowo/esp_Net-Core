# esp_Net-Core 文件索引

> **用途**：全部文件的單一入口。依「你是誰」分五類，從這裡找你要的。
> **最後整理**：2026-12-17（TFT 驅動統一＋FAT 來源／cache 流程：來源 `/data/tft/<ID>.json`、boot 打包 `/data/cache/tft.ncst`（NCTFT）、loader 只讀 cache（`src=cache`）、repo 型號庫 `ports/TFT/`、project `data/tft/` seed、`TFT.profile`＝檔名（JSON 冇 `id`）、`tools/panel_use.py`、移除型號 class 層；統一 cache key 字典 Option A（fixed 9，新增 `tft`）＋WebMaster 快取頁；`.ncc`／`.ncr` 退役；**§7.789 ST7789 真機 USB 驗證：OTA→`src=cache`、cache-only 開機、`panel_use` PASS、claim bug `00c7f3bf`**；**UI 設計分家 §7.791：`firmware/components/ui/lvgl/` 正式＋`web_tools/ui_design/` 工具工作區，舊 root `ui_design/` 冇咗**）
>
> **快取系統（cache）入口**：最終權威 → [`03_notes/cache-files.md`](03_notes/cache-files.md)；
> NCDICT 格式／API／lifecycle → [`03_notes/cache-dictionary.md`](03_notes/cache-dictionary.md)；
> 舊 final v2 設計（歷史） → [`00_pm/px-cache-plan.md`](00_pm/px-cache-plan.md)；
> 舊 plan 歷史 → [`04_evolution/cache-plan-history.md`](04_evolution/cache-plan-history.md)；
> 最終驗證數字 → [`00_pm/status.md`](00_pm/status.md) §7.778–§7.784（2026-12-15 Option A build／OTA／上板／Web live；§7.781 layout 4 位 hex 檔名補正；§7.782 WebMaster 機器檔檢視器；§7.783 cache 最終審計 close-out；§7.784 cache 正式收尾；未觸發項目有明示）。下一階段 state producer 方向草案 → [`00_pm/state-ownership-plan.md`](00_pm/state-ownership-plan.md)。
>
> **TFT 驅動（2026-12-17 統一＋FAT 來源＋cache 流程）入口**：設計契約 → [`00_pm/tft-driver-unification.md`](00_pm/tft-driver-unification.md)；
> 設定（`TFT.profile`＝檔名／`ports/TFT/`／project `data/tft/`／`panel_use.py`／cache `tft.ncst`）→
> [`02_guides/driver-config.md`](02_guides/driver-config.md) §2.5；
> 現況架構 → [`03_notes/tft-display.md`](03_notes/tft-display.md)；
> cache 流程（`tft.ncst`／NCTFT／字典 `tft`）→ [`03_notes/cache-files.md`](03_notes/cache-files.md) §2.12；
> 驗證數字＋未上板聲明 → [`00_pm/status.md`](00_pm/status.md) §7.789（ST7789 真機 USB 驗證）；§7.788（cache 流程 host／build）、§7.787（FAT-only 來源版）、§7.786（首版 embedded）係歷史。
>
> **UI 設計（2026-12-17 工具／firmware 分家）入口**：firmware 正式版本 snapshot → [`firmware/components/ui/lvgl/`](../firmware/components/ui/lvgl/README.md)（build 唯一來源；冇 targets／variants）；WebMaster 工具工作區 → [`web_tools/ui_design/`](../web_tools/ui_design/README.md)（targets／variants／工具 pages；獨立、唔自動入 build）；指南 → [`02_guides/ui-design.md`](02_guides/ui-design.md)、[`02_guides/lvgl-studio.md`](02_guides/lvgl-studio.md)；現況 → [`00_pm/status.md`](00_pm/status.md) §7.791；流程＝工具揀 `targets/<name>/fw/*.json` → 抄去 `firmware/components/ui/lvgl/pages/` → `ui_spec.py check` → build。 風格目錄／展示頁 → [`00_pm/ui-style-warehouse.html`](00_pm/ui-style-warehouse.html)（20 風格・22 零件・70 同類開源）；深挖 → [`03_notes/ui-style-warehouse-deepdive-2026-12-22.md`](03_notes/ui-style-warehouse-deepdive-2026-12-22.md)；20 個真 LVGL 風格 target → `s01`–`s16`＋原 4 個 target（WebMaster → LVGL 揀）。

## 五個分類怎麼選

| 分類 | 看什麼的人 | 內容 | 份數 |
|---|---|---|---|
| **00_pm** 項目管理 | 想知道「做到哪、接下來做什麼」的人 | 現況、路線圖、決策與待辦 | 36 |
| **01_protocol** 協議層 | 對接方 / 寫 transport / 寫 PC 工具的人 | NC4 在哪些通道上跑、每個通道要自己做什麼 | 4 |
| **02_guides** 使用教學 | 要 build / 燒錄 / 跑測試 / 選連線 / 改設定 / 改 UI 的人 | 工具怎麼用、測試怎麼跑、**每台機的測試環境怎樣識別**、連線怎麼選、**設定放哪怎樣生效**、**可以設定什麼**、**UI 設計怎樣迭代**、數字怎麼判讀 | 14 |
| **03_notes** 設計筆記 | 維護者 / 想了解設計脈絡的人 | 架構、分層、路由、任務模型、記憶體、研究、上板紀錄 | 132 |
| **04_evolution** 進化日誌 | 想知道「為什麼變快、試過什麼、失敗過什麼」的人 | 時間線、每步數字、負結果、量測點 | 4 |

> 份數＝該目錄 Markdown 檔數（2026-12-17 清點）；`00_pm` 另有 7 個 HTML／圖檔、`03_notes`／`04_evolution` 另有圖檔。

> **趕時間先看**：[00_pm/status.md](00_pm/status.md) —— **分頁索引**（2026-12-22 起）；最新一節＋頁碼表，內容喺 `00_pm/status/page-NN.md`（每頁 100 個 §）。涵蓋「已驗證的數字、已定案的架構、還沒做的事、要測的場景」。

---

## 00_pm — 項目管理

| 文件 | 內容 |
|---|---|
| [status.md](00_pm/status.md) | **分頁索引（2026-12-22 起）**：最新 §／頁碼表／全 § 目錄；內容頁 `00_pm/status/page-01…10.md`（每頁 100 個 §，原 § 編號不變）＋`status/overview.md`（原 1–9 總覽）；已驗證數字、已定案架構、未完成事項、待測場景 |
| [px-cache-plan.md](00_pm/px-cache-plan.md) | **（已被統一 dictionary 取代，保留作歷史）快取系統 final v2 設計／收尾（2026-12-15）**：`.ncc` 年代嘅 status／architecture／decisions；現行睇 `03_notes/cache-files.md`＋`03_notes/cache-dictionary.md`；更舊 plan 在 `04_evolution/cache-plan-history.md` |
| [display-lvgl-plan.md](00_pm/display-lvgl-plan.md) | **顯示＋LVGL 正式項目計劃（2026-12-05）**：SPI／QSPI 通用匯流排（唔綁 LCD、線寬自動）、面板層（M1 `drv_tft` → R1 `tft`）、LVGL port、JSON UI spec＋熱載入；M1/M2/M3 分期、風險同已拍板決定（S2a 2026-12-09 已上板） |
| [panel-descriptor-plan.md](00_pm/panel-descriptor-plan.md) | **面板文件化＋統一渲染器計劃（2026-12-06）**：panel descriptor JSON schema（init／display regs／模式／variants）、`tft` 與 bus backend 契約、R1–R4 里程碑；**R4 ✔（2026-12-17）**：schema v2、9 個 controller 文件化、型號 class 層退場；**FAT 來源＋cache 流程**（**ST7789 真機 USB 驗證 PASS，§7.789**）（`ports/TFT/` 型號庫、來源 `/data/tft/`、cache `/data/cache/tft.ncst`（NCTFT）、loader 只讀 cache、project seed）；只有 ST7789 已上板（§1–§6 係歷史，現況見 §7） |
| [tft-generic-architecture.md](00_pm/tft-generic-architecture.md) | **TFT 通用化（2026-12-09）**：現況 P1–P9、目標三層（panel／bus／ctrl）、S1–S5 分期；**S1＋S1.5＋S2a 已上板**（display backend 搬入 render、雙頁 ring、PSRAM DMA bounce）；**R4／型號庫（2026-12-17）＋FAT 來源＋cache 流程、型號 class 層退場**；只有 ST7789 已上板（**cache 流程／seed／`panel_use` 真機 PASS，§7.789**）；S2b async／S3 RGB 待做 |
| [tft-driver-unification.md](00_pm/tft-driver-unification.md) | **TFT 驅動統一＋FAT 來源＋cache 流程（2026-12-17 定案）**：firmware 唔打包驅動；來源 FAT `/data/tft/<ID>.json`；boot 由 `tft_cache.c` 掃描／merge → `/data/cache/tft.ncst`（NCTFT ver 1；多 profile）；loader 只讀 cache（`src=cache`）；有 cache 後刪來源照 boot；repo 型號庫 `ports/TFT/`（9 個）；project `data/tft/` seed；`TFT.profile`＝檔名（JSON 冇 `id`）；schema v2；`tools/panel_use.py`；字典 fixed `tft`（11）／owner `tft`（10）；移除型號 class 層；冇 embed／fallback／`panel_pack`／labs；**ST7789 真機 USB 驗證 PASS（§7.789）**；只有 ST7789 已上板，ST7796（I80）／其餘 7 個／QSPI 未上板 |
| [gap-review.md](00_pm/gap-review.md) | **固件缺口清單（2026-11-28）**：10 條硬缺口（RMT／PARLIO／真面板／ETH-SPI／NC4 轉發／外掛指令／device 層／OTA rollback／跨機同步／UI-BLE）＋半成品＋工程債；§6 記錄「`host` 唔應該獨立存在」的方向同兩個合規落位 |
| [effect-perf.md](00_pm/effect-perf.md) | **純效果效能專案（EffectPerf）**：只測 program／配對／12→8／抖動／分塊／多 job，不開 render／pixel／tests；64／960／4,096／9,600 px 的 internal vs PSRAM 真機數字 |
| [next-steps.md](00_pm/next-steps.md) | **下一步計劃（依序）**：已完成／已撤回／待決定的項目、每項的大小與風險、需要使用者拍板的清單。**§9 是緩衝工具收斂（`nc_buf`）的 P0–P5** |
| [roadmap.md](00_pm/roadmap.md) | **重寫計劃（歷史分期）**：背景、已定案、非目標、Phase 0–5 現況、開放決策。Phase 0／1 已完成，近期清單看 status.md §7 |
| [handoff-2026-11-04.md](00_pm/handoff-2026-11-04.md) | **交接單**：當時的系統全貌、五個未解問題、下一步建議（歷史文件，結論已併入 status／next-steps） |
| [disposition.md](00_pm/disposition.md) | **死碼與文件處置表**：哪些留、哪些刪、哪些標為歷史（B2b／B3／B4／B5／B6） |
| [config-state-flow.html](00_pm/config-state-flow.html) | **動畫解釋頁（19 步）**：config → state（NCSTATE／schema）→ pixel JSON（sel／runs／flat6／NCLAYOUT）→ 緩衝／管理器／工具，逐步講「做咩、點做、數字」；瀏覽器直接開，←／→ 切換、空白暫停 |
| [ui-style-warehouse.html](00_pm/ui-style-warehouse.html) | **LVGL UI 風格倉庫展示頁（2026-12-22；2026-12-23 live）**：**20 個風格**（16 新 S01–S16＋已收納 4：renderdock-glass／ashare-amoled／dumpling-jade／設計目標）；撳開即場跑**真 LVGL wasm 模擬器，唔用截圖**（click 展示模式 ← →、focus／頁內導覽）；70 個同類開源（4 family＋搜尋）；22 件零件；設計邊界／方法；WebMaster LVGL 頂部「風格倉庫 ↗」→ /static/style-warehouse/00_pm/ui-style-warehouse.html |
| [README.md](00_pm/README.md) | 這一層放什麼、不放什麼（判準） |

## 01_protocol — 協議層

| 文件 | 內容 |
|---|---|
| [commands.md](01_protocol/commands.md) | **指令現況與新增規則**：三條規則（先查舊 schema / 不開新域 / 測試放 0xFxxx）、已實作清單、**`0xFxxx` 整個區段都是假指令**、上游 `sys` 域逐條對照（含 `0x1007 SYS_TASK_SET` 未做） |
| [frame.md](01_protocol/frame.md) | **幀格式與協議參數**：`SOF / VER / ADDR / CMD / LEN / DATA / CRC32` 逐欄、CRC 覆蓋範圍、`8192` 是經驗參數不是規格、`MAX_PAYLOAD` / `RX_BUF_SIZE` / `SEND_CAP` 三個數字別搞混、`DATA` 與「回覆緩衝」的分別 |
| [transports.md](01_protocol/transports.md) | **通道支援範圍**：PULL / PUSH 兩種驅動、USB CDC / UART / TCP / ESP-NOW / I2C / SPI / CAN 各自要做的分段與時序、加一條通道的成本 |

> 封包格式 / CRC / 定址模型已寫入 `frame.md`；schema 驅動的 `DATA` 欄位仍以上游
> `slave/schema/*.json` 為權威表。

---

## 02_guides — 使用教學

| 文件 | 內容 |
|---|---|
| [build_and_flash.md](02_guides/build_and_flash.md) | **建置與燒錄**：IDF **v6.1.1** 安裝、macOS 26 的兩個地雷（libexpat / pip truststore）、`app-flash` vs `flash`、**OTA＝factory reset（換版抹 `/data`）**、疑難排解 |
| [usb-backup-update-restore.md](02_guides/usb-backup-update-restore.md) | **USB 板標準工序**：`tools/board_update.py update --yes`＝先備份 `/data` 檔案、建置、NC4 OTA、factory reset 後還原、`ui.json` 遷移、逐檔 SHA 驗證；附可複製的 AI 提示詞 |
| [configuration.md](02_guides/configuration.md) | **配置實務**：一個設定放哪（build 層 vs runtime 層）、**WiFi 的兩道閘**、**LED 的 Kconfig／runtime 分工**、開機 B01–B11 邊一步讀它、改完怎樣驗證 |
| [config-schema.md](02_guides/config-schema.md) | **可以設定什麼、在哪裡設（schema registry）**：`schema/state-keys.json` 生成的 key 一覽（type／範圍／config 路徑）、三種「有冇入 schema」狀態、三種設定路徑、驗證清單；配 [設定流轉圖](00_pm/config-layers.svg)／[schema registry 圖](00_pm/schema-registry.svg) |
| [driver-config.md](02_guides/driver-config.md) | **`driver.json` 微調指南**：三個位置同權威、LED 10 個 key（含實際 parser 範圍 vs schema 差異）、1 lane／2 lane／SPI／mock 完整範例、**TFT 面板（§2.5：FAT 來源＋cache 流程、`TFT.profile`＝檔名、`ports/TFT/`、project seed、`panel_use.py` 切換、`src=cache`、微調 copy、schema v2 上限）**、驗證步驟、常見陷阱；實際值以 project `data/config/` 為準（`ports/presets/` 已移除）；coverage 見 [`schema-coverage.md`](03_notes/schema-coverage.md)（`tools/schema_coverage.py` 生成） |
| [testing.md](02_guides/testing.md) | **測試方法與結果**：環境、9 個解碼器 case、benchmark 怎麼打、OTA 怎麼推、怎麼重跑、未測清單、紀錄表 |
| [test-environment.md](02_guides/test-environment.md) | **每台機的測試環境（tenv）**：政策／本機紀錄／現場探測三層、`tenv brief`／`plan`／`stamp`／`verify`、IDF 與板 cid 漂移怎樣判、`.testenv/` 為何不進 git |
| [measurement-method.md](02_guides/measurement-method.md) | **量測方法（可重跑）**：四條原則（含**用物理上限當參考線／達標率**）、S0–S7 流程、`buf_probe.py` 每個子命令回答什麼、尺寸公式（region/slot/slots/stack/環）、雙核＋同核隔離驗收、偶發事件追法、**十條踩過的陷阱**、紀錄模板（多了「物理上限／達標率」兩欄）、OTA-only 的安全規則 |
| [connectivity.md](02_guides/connectivity.md) | **連線方式怎麼選**：`lan` / `wifi` / `bt` / `espnow` 的分別、每個參數的意思、能力矩陣（哪塊板支援什麼）、一起開會怎樣、藍牙專章 |
| [esp-webmaster-test.md](02_guides/esp-webmaster-test.md) | **ESP WebMaster 上板驗收（CDC FAT）**：build/flash、COM 選擇（P4 JTAG vs OTG）、列出／上傳／pending／confirm／undo／下載／刪除／OTA 的逐步預期結果、失敗模式對照、要留低嘅證據 |
| [lvgl-studio.md](02_guides/lvgl-studio.md) | **WebMaster LVGL Studio（2026-12-06；已併入 SPA；2026-12-17 工具工作區獨立於 firmware）**：rail「LVGL」＝`#lvgl` view，左邊真機 `.bin` 字型**真 LVGL（wasm）**模擬項目的復現頁（冇 JS canvas 切換）；右邊**HTML 設計目標**（預覽固定在設計目標位置；`✎ 編輯` 寫稿、`JSON` 切回；多項目×多分頁、自動儲存）同可切換的 JSON／元件樹／設計版本；共用外殼連線狀態同終端；真機 `0x1401 HW_CTL` 與模擬操作分開 |
| [ui-feature-matrix.md](00_pm/ui-feature-matrix.md) | **UI／顯示功能總覽（2026-12-06；2026-12-17 分家註；2026-12-18 收斂 10 頁）**：10 頁（`firmware/components/ui/lvgl/pages/`）、widget／items／chart、輸入模型、熱載入／NVS 矩陣、驗證工具同實測數字、未做清單 |
| [ui-design.md](02_guides/ui-design.md) | **LVGL UI 設計系統（2026-12-05；2026-12-06 多頁；2026-12-17 分家）**：**`firmware/components/ui/lvgl/` 正式版本 snapshot（build 唯一來源）／`web_tools/ui_design/` WebMaster 工具工作區**（targets／variants；獨立）；JSON spec（theme token／action／binding）、真機 `.bin` 字型、`ui_spec.py` 驗證（預設讀 `firmware/components/ui/lvgl/`；工具工作區用 `--ui-dir web_tools/ui_design`；爆界／缺字／未知 token 全擋）、PNG 預覽、baseline；**10 頁**（2026-12-18，start=launcher）＋page packer＋多頁導覽（`page.enter/back`、FAT 熱切頁、list 滾動） |
| [fps-stability.md](02_guides/fps-stability.md) | **FPS 穩定度量測**：`nc_fps_clock` 的時間緩衝、`0xF081`／`0xF082`、四支工具（快測／ppm／長跑／夜間）的用法 |

---

## 03_notes — 設計筆記

| 文件 | 內容 |
|---|---|
| [cache-files.md](03_notes/cache-files.md) | **快取系統現行權威文件（2026-12-15 Option A）**：定義／不變量、manager（registry／diagnostics，唔係 owner；無 data／KV）、7 slots、`keys.ncst` 字典＋全部 `.ncst` 檔案表（cfg ver2／state／store 權威／modes ver3／ui_registry NCRED ver2／names／`layout_<mode_id:04x>` NCLAYOUT ver5／schedule／manifest）、失效／索引／reconcile、clear／rebuild／delete／verify、failure semantics、remaining debt、tests、新 cache checklist |
| [espnow-pairing-flow.md](03_notes/espnow-pairing-flow.md) | **ESP-NOW 配對 → 線路配對 → 模式 0x3101／0x3107／0x3105（2026-12-21）**：now_setting 真 backend、outbound→ESPNOW、remote 模式；實機驗證 |
| [cache-dictionary.md](03_notes/cache-dictionary.md) | **統一 cache key 字典（NCDICT v1）設計與現況**：Option A、wire format、kinds／flags／attrs、fixed vs dynamic、lifecycle／API、owner／payload 對照、MODE／LAYOUT reconcile、legacy migration、WebMaster API／UI、host tests、限制 |
| [driver-layer.md](03_notes/driver-layer.md) | **驅動與匯流排層（`driver/` / `exdriver/` / `bus/`）**：舊專案 `slave/driver/*_drv.py` 怎麼落地；**`bus/` 是通用匯流排（NC4／LED(SPI)／LCD(I80) 都係它的 personality，唔綁 NC4）**；driver／exdriver／bus／sys 判準、六條 driver 規則、遷移順序 |
| [file-placement.md](03_notes/file-placement.md) | **檔案歸類指南（逐檔）**：`driver/`＝ESP32 內建周邊／匯流排；`exdriver/`＝外部硬件 protocol driver（`drv_pca9685`、`drv_enc`、`drv_ws2812`、`drv_apa102`）；`sw/pixel`＝buffer＋**共用 codec base**＋engine；`sw/effects`＝效果實作；`render_task`＝渲染 flow；每個檔咩意思＋決策樹＋邊界例子 |
| [ui-style-directions-2026-12-06.md](03_notes/ui-style-directions-2026-12-06.md) | **UI 風格提案（2026-12-06；已選 RenderDock 玻璃膠囊）**：RenderDock／A股 AMOLED／餃子游三系，各 2 頁 320×240 HTML 設計稿（歷史；設計稿現喺工具工作區 `web_tools/ui_design/targets/`）＋色板／節奏／LVGL 落地需求 |
| [ui-style-warehouse-2026-12-22.md](03_notes/ui-style-warehouse-2026-12-22.md) | **LVGL UI 風格倉庫＋零件目錄（2026-12-22 網上調研）**：16 個新風格方向（Signal Mono／Rack Panel／Avionics／Pixel／Bento／E-Ink Broadsheet 等）＋22 個可砌零件（K01–K22，對照今日 spec 支援）＋59 條來源・字型／授權提醒；**只係揀款目錄，未實作** |
| [ui-style-warehouse-deepdive-2026-12-22.md](03_notes/ui-style-warehouse-deepdive-2026-12-22.md) | **LVGL UI 風格倉庫 — 同類開源深挖（2026-12-22）**：由 4 個 target 出發，4 family × 70 個同類／相關來源（RenderDock→玻璃浮艙、A股→黑底行情、餃子游→青玉金圓屏、設計目標→通用模板系）；逐個核存在／license／★；附查詢方法的深挖紀錄（另見展示頁） |
| [hw-ownership.md](03_notes/hw-ownership.md) | **硬體門面 `nc_hw`（owner／command／snapshot）**：中央只做目錄＋命令入口＋最新 snapshot；真正寫硬體的是 owner task；UI／NC4 只讀 snapshot 或送 command；GPIO owner 已上板、`ph_hwcheck` 第一版、claim／保留腳位 |
| [hw-pwm-uart.md](03_notes/hw-pwm-uart.md) | **PWM／UART／PIN 硬體設定與驅動**：舊專案 config 風格、typed `hardware.json`、LEDC PWM、UART／RS485 DE、`0xF039`–`0xF03B`；A 板上板結果 |
| [led-controller-plan.md](03_notes/led-controller-plan.md) | **LED Controller 規劃（C 版，無 OOP）**：`nc_led` struct＋ops、frame／dStay、I80/SPI/PCA9685 backend、50 FPS 閘門；**尚未實作，等硬件** |
| [rgb-matrix-dither.md](03_notes/rgb-matrix-dither.md) | **8×8 WS2812 矩陣（I80 ＋ 分區時間抖動）**：GPIO14 一條鏈、4 MHz／5 cycles 的 WS2812 波形、7,936 B ≈ 1.98 ms → 450 fps 閘門、8.8 定點＋誤差回饋抖動、8 區不同 rate／phase、`0xF060` 指令與上板驗證次序；**測試任務，未上板** |
| [pixel-subframe-modes.md](03_notes/pixel-subframe-modes.md) | **子幀模式（8-bit ↔ 10-bit 抖動）點開**：現況要改 4 處（3 個要重 build）、兩個獨立輸入（visual_fps／dither_bits）推導其餘、線時間 ≤ 子幀週期的物理上限、`CONFIG_NETCORE_PIXEL_FPS` 語義衝突、半自動設計與實作清單；**設計稿，未實作** |
| [pixel-paint-cost-2026-12-02.md](03_notes/pixel-paint-cost-2026-12-02.md) | **paint（配對＋清格）成本拆帳**：16×600 由 5.3 ms 變 18.6 ms 的真機量測、兩個量法陷阱（`pair` 係加總、`apply` 包住 `clear`）、撤回「單通道唔清格」的代價、**清格改成每環格一次＋無重疊 layout 寫整 word** 的設計與改動位置、回家重試與驗收門檻；**設計稿，code 未改** |
| [mode-frame-tag-consensus.md](03_notes/mode-frame-tag-consensus.md) | **模式生命週期 → render_task＋pixel ring mode/step tag（2026-12-16 已實作＋上板）**：header `mode`／`step` 兩個 u16（0xFFFF 中性）、paint commit 步數權威／4 子幀共用 tag、render push loop observe＋換場；LVGL／效果器影響、限制同 CPU 量測（push +0.123% core、render loops 合計 −0.070% core）見 §12 |
| [net-lines.md](03_notes/net-lines.md) | **統一網絡線路 TCP／UDP／WS → nc4_bus**：read/send 介面、單一 parser、S3 WiFi 上板 RTT（TCP 12.2 ms／UDP 11.9 ms／WS 21.4 ms）、burst 限制、P4 後續 |
| [ota-web.md](03_notes/ota-web.md) | **網絡 OTA 與網頁 v0**：`POST /ota` raw `.bin`、`GET /` 最小頁、`/config.json`；**已上板：`/` 200、`/ota` 0.1.1→0.1.2**；安全只限可信 LAN |
| [file-transfer.md](03_notes/file-transfer.md) | **CDC FAT（檔案指令）**：`0x2001–0x200B`（含 `FILE_SCAN` + `/manifest.json`）；`.part`→sha256→`.bak` 的寫入流程、pending／confirm／undo、FAT 擁有權、UI 對接欄位；**給冇 USB driver、只得 CDC 的 MCU** |
| [usb-config.md](03_notes/usb-config.md) | **USB 配置與出廠基線**：晶片 USB 能力表（S2/S3/P4/C3/C5/C6/C61/H2）、開機次序（晶片能力→config→B03 capability（核數→單核併核→USB 人格）→宣告→start→usb）、出廠＝USJ 先（msc=0，OTG 由 config 換）、「冇登記就唔佔」的 link 語義、貼身 4,128 B parser；P4 多 PHY 與 `max_chunk` 協商係下一步 |
| [boot-log.md](03_notes/boot-log.md) | **開機 log 的兩個出口**：console（通電就有）vs nc_log 管道（B09 才開）；正常／除錯模式差別、S3 換 OTG 時舊 USJ 的行不會補到新 CDC、C3 UART0 在 B09 後停、冇 USB 板＋debug=1 會完全冇 output |
| [buffer-topology.md](03_notes/buffer-topology.md) | **目前緩衝結構**：`mem.buf` 14 個 buffer、SRAM／PSRAM 配置、CDC/UART 256 B×4 vs network 2 KB／24 KB、zero-copy producer 資料流 |
| [contracts.md](03_notes/contracts.md) | **契約總表（單一入口）**：任務管理器界線與硬上限、任務↔緩衝區（C1–C11 摘要）、**優先級保留區 7–15**、解碼器／動作（handler 唔可以重入）、通道／路由、**初次開機與配置生命週期**、現況盤點、待決定清單 |
| [glossary.md](03_notes/glossary.md) | **字彙表（術語一句話）**：任務 vs 線程、`level` vs `layer`、緩衝區／格／arena／S·P·DMA／S2P 四組合、退役的詞（hub／pool／環／plan）與改用什麼。**新名詞先查這裡** |
| [buffers.md](03_notes/buffers.md) | **緩衝區 `nc_buf`（全項目唯一緩衝工具）**：三條鐵律（開機一次要齊／永不釋放／只管切）、為什麼冇碎片、S2S·S2P·P2S·P2P 四組合與成本、**佈局與搭配七原則＋S3 逐條 buffer 表**、`mem.buf` 帳、P0–P5 遷移。**取代下面 buffer-manager／buffer-manager-status／buffer-pool／comm-buffers 的設計部分** |
| [buffer-patterns.md](03_notes/buffer-patterns.md) | **緩衝用法模式（10 個）＋ 小技巧 16 條**：什麼該進工具、什麼寫成模式；RX 流水／命令 staging／回覆打包／TX 環／跨核轉寄／LED 大頁／I80 波形／LCD 分塊／`.nct` / `.nce` 換場／OTA 輪替，各自形狀、流程、陷阱與數字。**實作前先讀這份** |
| [architecture-flow.md](03_notes/architecture-flow.md) | **執行期流程**：mode 決策、NC4 檔案編輯、frame pipeline、ownership matrix |
| [execution-model.md](03_notes/execution-model.md) | **執行模型**：FreeRTOS 每 loop 一條 task vs 每核合作式大循環，兩者的取捨與選擇 |
| [execution-rules.md](03_notes/execution-rules.md) | **執行規則**：搶佔的條件、核心隔離（跨核只准有資料、唔准有喚醒）、等待的三種形態、熱路徑零 log、緩衝與堆疊的宣告流程、測試歸類 |
| [test-build-levels.md](03_notes/test-build-levels.md) | **測試編譯層（設計）**：`NC_ENABLE_TESTS` 一個 boolean 控制 58 條指令會互相污染 → 改成累加式 `NC_TEST_LEVEL`（0 release／1 measure／2 network／3 pixel／4 ncm）＋工具與驗收 |
| [core-isolation.md](03_notes/core-isolation.md) | **核隔離不變式（2026-11-04 定義）**：兩個核各自擁有什麼、什麼可以跨、違規清單 |
| [system-model.md](03_notes/system-model.md) | **系統模型（設計理念）**：System 組件 → 每個核一個「核心組」（解碼器是根＋其上任務）；兩組完全分離；落點只有一條規則（核不存在 → 整組落 core0）；與 B01–B11 的對照、現況落差 |
| [cross-core.md](03_notes/cross-core.md) | **跨核心：邊些中斷會打到另一個核**：中斷親和性與實際干擾來源 |
| [decode-routes.md](03_notes/decode-routes.md) | **解碼路線與接收緩衝（現況）**：五條通道各自跑在哪一核、用哪塊緩衝、分派路徑；「執行完才能收下一個」對一半；heap/BSS 的隱形緩衝清單與優先序 |
| [task-model.md](03_notes/task-model.md) | **任務模型（房東／租戶）**：核心 vs 任務的分界、三個 component、開機流程、`tasks.json` 格式與補寫規則、`.nct` / `.nce` 怎麼變任務、已驗證清單 |
| [task-lifecycle.md](03_notes/task-lifecycle.md) | **任務生命週期**：建立前要準備什麼（欄位／上限）、四步各做什麼與失敗路徑（**全有或全無**）、資源怎麼加總與建立、`level` vs `layer` 的實際保證（含缺口）、停止順序與**歸還表**（緩衝區不還，靠 `handover` 換手）、狀態機與 log 對照、6 個已知缺口 |
| [task-mod-open-questions.md](03_notes/task-mod-open-questions.md) | **任務與 ncm 的未定問題清單**：已定的 20 條、待決定、已移出的 ncm 細節 |
| [routing.md](03_notes/routing.md) | **解碼路由表（Router × 引擎 × 任務）**：舊專案 `self` / `vbus` 在分什麼、引擎為何不用宣告（decode 由 routes 推、ncm 由 manifest 推）、`out` 四種組合、舊→新對照、優先權與配額、開機表、`.nct` / `.nce` 與 manifest 兩個格式、與現況程式的六項落差 |
| [naming.md](03_notes/naming.md) | **命名慣例**：一個子系統一個前綴（`nc4_`/`nc_plan_`/`nc_task_`/`nc_store_`/`nc4_ws_`/`nc_mod_`）、**`<域>_task`／`<域>_action`／`<域>_effects` 後綴**（同名域不混淆，例 pixel）、檔名＝前綴＋角色、型別與列舉規則、新舊對照、**§5 術語表（NCM 引擎／NCM 模組／NCM 容器／pixel 渲染器）** |
| [behavior-taxonomy.md](03_notes/behavior-taxonomy.md) | **行為分類與落位（權威，設計階段）**：參考 `mp_Net-Core/slave` 的設計哲學 → **三平面模型 CORE／USER／DATA**、**引擎／實作／資產／呼叫方四個名分開**（`sw/pixel/engine/` vs `effects/` vs `sw/pixel/asset/` vs `tasks·action·host`）、角色 × 平面表、決策樹、**效果器三種交付（DATA program／CORE C／USER `.nce`）＋四層資料（effect／map／mode／playlist）**、契約六條、依賴圍欄、現況 vs MP 差距、Q1–Q10 待定、M1–M8 遷移、反模式 |
| [component-layout.md](03_notes/component-layout.md) | **CORE 平面佈局**：driver/**exdriver**/bus/sys/sw（pixel＋effects）/action/tasks/host/ui/schema、`ports/` 專案層、箭頭方向、五條機械規則。逐檔歸類見 [file-placement.md](03_notes/file-placement.md)；三平面（CORE／USER／DATA）與角色判定以 behavior-taxonomy.md 為權威 |
| [file-write-path.md](03_notes/file-write-path.md) | **分段寫入可行性**：mp 版 `.tmp`→`sha256`→`.bak`→rename 演算法、空間預算（覆蓋要 2×）、實測 141 KB/s、斷電恢復、四個必做條件 |
| [tx-path-design.md](03_notes/tx-path-design.md) | **發送／轉寄路徑（2026-11-08 討論＋同日落地）**：各通道「交出去」的緩衝與阻塞行為（CDC 4 KB FIFO 不用等、UART 1 KB ring 會排空、P4 TCP >5.7 KB 會等）、`nc4_link` 出口表、`routes[].out` 轉寄（同步、先轉寄後本地）、零複製 vs copy-into-ring vs pin 插槽、4 KB／8 KB 的成本表、DMA 的事實（UART 無 TX DMA）、PSRAM 與 flash 停頓、**上板量測結果與仍未做的清單** |
| [fat-ownership.md](03_notes/fat-ownership.md) | **FAT 擁有者（互斥模型）**：為什麼不能同時掛碟與讀檔、為什麼只切 mount_point 不夠、LUN 拆建＋USB 重新列舉、實測數據 |
| [config-layers.md](03_notes/config-layers.md) | **配置分層（一個層一個檔案）**：`config/hardware.json`→`driver`→`system`→`network`→`tasks`→`effects`→`ui`；每層自己讀、缺檔用預設、壞檔只退化該層；開機順序（硬體先起來才讀分配）；`system.json` 的 `links[]` / `routes[]` 與 `tasks.json` 怎麼寫 |
| [ports-layout.md](03_notes/ports-layout.md) | **ports 兩層（hardware／project）＋ OTA 分割表**：`hardware/<chip>/<board>` 是硬體事實、`project/<chip>/<board>` 是項目選擇；`ncportgen` 把 wiring 編成 firmware 預設（字典→數值）；build 怎麼指定任一層；**OTA 不能改分割表**、為什麼 4 MB slot 不浪費、P4 32 MB 分割表怎麼釘住 app 不後移 |
| [p4-bringup.md](03_notes/p4-bringup.md) | **ESP32-P4 上板紀錄**：IDF 版本、console/PSRAM 陷阱、乙太網吞吐調校（1.1 → 8 MB/s） |
| [failure-policy.md](03_notes/failure-policy.md) | **失敗處理**：config 壞掉/超範圍、PHY 協商失敗、拔線、USB MSC 不支援時的替代路徑（HTTP/NC4 file） |
| [writing-a-task.md](03_notes/writing-a-task.md) | **怎麼寫一個 Task（C）**：`nc_task_register()` 之後全交給管理器（建立**緩衝區** / 開 loop / 狀態）；身份（kind）/接線（mem·claims·**provides**）/執行（loops：core·layer·節奏）/生命（on_start·on_stop·attach·detach）；**§3.1 資源＝緩衝區（契約 C1–C11）**、**§3.2 指令＝action，不是任務的財產** |
| [hardware-bus.md](03_notes/hardware-bus.md) | **硬體歸屬（設計紀錄，未實作）**：現在是裝配層人工分配（一裝置一 owner）、為什麼不需要執行期仲裁、哪天要做時的形狀與位置（task 層），以及三個觸發條件 |
| [rx-architecture.md](03_notes/rx-architecture.md) | **收／解路徑正式架構（規劃）**：分核／零複製的能力邊界、缺什麼、component 切法、config 與記憶體、P0–P5 遷移 |
| [buffer-manager-status.md](03_notes/buffer-manager-status.md) | **（設計已併入 [buffers.md](03_notes/buffers.md)）** 緩衝管理器實作現況：三個原語、N 的語義、不變量、測試結果、已知缺陷 |
| [buffer-pool.md](03_notes/buffer-pool.md) | **（`nc4.pool` 已於 2026-11-14 整組移除；設計已併入 [buffers.md](03_notes/buffers.md)，本頁保留量測）** 共用緩衝池與 PSRAM 實測（2026-11-09）：三個 size class（small／bulk／forward）、descriptor／refcount、`nc4.pool` 設定、跨核轉寄 queue、`0xF01C` 量到的 internal 240 MB/s vs PSRAM 21–33 MB/s、38.4 KB frame 的可行性計算、限制與未做 |
| [psram-surface.md](03_notes/psram-surface.md) | **PSRAM surface／pass 管理器（設計）**：什麼叫「用對 PSRAM」（數 pass、internal tile、分塊 bound latency，不是切細就快）、`nc_surface` 的 buffer／tile／sink／stats API、direct vs staging、38.4 KB frame 的預算、決策矩陣與落地順序 |
| [comm-buffers.md](03_notes/comm-buffers.md) | **（設計已併入 [buffers.md](03_notes/buffers.md)）** 通訊緩衝定案（2026-11-09）：RX 留 internal、轉發走 PSRAM 的 `nc_hub`（per 目的 link × 來源核、strict FIFO、writer mutex）、`nc_pool.forward` 取消、S3 138 KB／P4 132 KB PSRAM、失敗政策與 P0–P4 遷移 |
| [wifi-espnow-led-tests.md](03_notes/wifi-espnow-led-tests.md) | **Wi-Fi／ESP-NOW／I80 測試紀錄（2026-11-09）**：ESP-NOW P2P＋router 閉環、AP 模式、STA DHCP 未取 IP、本地 AP reset、GRBW/NeoPixelBus vs I80 16-lane 的判斷、16×600 50 FPS 預算與量測結構、PSRAM 競爭數據 |
| [wifi-credentials.md](03_notes/wifi-credentials.md) | **Wi-Fi 憑證管理（SSID／Password，10 組）**：儲存已由 NVS 移到 **NCSTORE**（`/data/cache/store.ncst`）；move-to-end、`credentials[]` 只 seed 一次、掃描 RSSI 配對／hidden 盲連、失敗只試一輪；寫入走 `0x1103 STATUS_SET {"wifi":{"cred":…}}`（lab 的 `0xF038` 仍可用，兩者同一個 DB） |
| [state-storage-format.md](03_notes/state-storage-format.md) | **儲存格式總表**：`NCSTATE` ver 2（派生）／`NCSTORE` ver 2（權威 DB）／`NCMANIF`／`NCDICT` ver 1／`NCMODES` ver 3／`NCNAMES`／`NCLAYOUT` ver 5／`NCRED` ver 2（UI）／`NCCFGC` ver 2（cfg）／`NCSCHED` 等 magic 與格式；`file_fp` vs `src_hash`、`.bak` 復原、manifest CRC／validate／reconcile；cache 系統行為以 `cache-files.md` 為準 |
| [state-schema.md](03_notes/state-schema.md) | **狀態 schema**：路徑字典 → `(u32 id, 值)`、domain／unit／index／field 佈局、value vs struct class、schema 版本與 enum 字典；**新 key 先查這份** |
| [memory-budget.md](03_notes/memory-budget.md) | **記憶體預算（S3 實測 map）**：內部 SRAM 126 KB 靜態 + 40 KB 執行期、開機剩 ~168 KB、與 MicroPython 對比、**開 WiFi 的 90–120 KB 成本**（Espressif 官方表）、怎麼自己量 |
| [memory-vs-micropython.md](03_notes/memory-vs-micropython.md) | **記憶體實測對照**：本專案 vs MicroPython（mp_Net-Core）的靜態／執行期用量 |
| [buffer-tightening.md](03_notes/buffer-tightening.md) | **緩衝區貼身化（2026-11-08 實測）**：每條 link／任務的緩衝逐一量測再收斂（UART 4×256、RX/TX 1 KB、棧 1.5 KB；decode/main 3 KB）；抓到 UART「等收滿才返回」、測試回覆幀 2.6 KB 上棧兩個真問題；雙核隔離與前後吞吐對照 |
| [buffer-manager.md](03_notes/buffer-manager.md) | **（設計已被 [buffers.md](03_notes/buffers.md) 取代，保留作歷史）** 三階段 declare→commit→take、四種機制、三層 tier、撇除規則、S3 記憶體圖、P0–P4 分期 |
| [memory.md](03_notes/memory.md) | **記憶體原語**：pool / arena 兩種壽命、三種 heap class、為什麼熱路徑不 malloc、緩衝能不能靠 config 改 |
| [display-pipeline.md](03_notes/display-pipeline.md) | **顯示緩衝管線（2026-12-06 P1 上板；2026-12-09 S2a）**：LVGL 生產頁面 job（2 個整頁 slot）→ render_task display backend → stage 鏈（fmt／brightness／overlay）→ `nc_tft_submit`；雙頁重疊、背壓；host 41/41＋真機 A/B（+38%） |
| [tft-display.md](03_notes/tft-display.md) | **TFT 顯示（2026-12-05 上板；2026-12-09 S2a；2026-12-17 驅動統一＋FAT 來源＋cache 流程＋真機 USB 驗證）**：通用 SPI／QSPI 匯流排 → `sw/tft`（panel descriptor schema v2；來源 `/data/tft/<ID>.json` → boot 打包 `/data/cache/tft.ncst`（NCTFT；loader 只讀；`src=cache`）；`ports/TFT/`＋project seed；型號 class 層已移除；冇 embed／fallback）→ `lvgl_task` → `render_task` display backend；PSRAM→SPI DMA bounce、上板實測（fail=0、underflow 0）；**ST7789 cache 流程／seed／`panel_use` 真機 PASS（§7.789）**、未上板（ST7796（I80）／其餘 7 個／QSPI／GC9D01 rotation 180/270／NV3030B 旋轉 offset／跨硬件切換） |
| [cpu-profile-20261209.md](03_notes/cpu-profile-20261209.md) | **每任務 CPU 時間（2026-12-09）**：`status rt` run counter＋`tools/bench/cpu_tasks.py`；control panel 靜止 79.3% 兩核忙（顯示三任務 72.7%）、旋鈕注入 85.4%、靜態 settings 只 3.6%／0 頁；成本來自持續 invalidation，唔係管線本身。修正 brightness=100 no-op 後 stage 15.7→4.2 ms/頁；SPI data 改 interrupt queue 後 lcd_out 38.9→13.7%、頁率 24.8→38.2 頁/s |
| [extension-architecture.md](03_notes/extension-architecture.md) | **擴充架構（兩個插槽、一個帳本、三個仲裁）**：為什麼 TFT 吃 config、LVGL 必須是 code；把 gpio_claim / hw=("lcd") / nc_plan 收斂成一個 ledger；接線 / 排程 / 畫面三個仲裁；六個現在就存在的衝突；P0–P5 計劃 |
| [ncm-contract.md](03_notes/ncm-contract.md) | **NCM 模組契約**：安全邊界（模組只能碰自己的線性記憶體）、交接緩衝區佈局與時序、ABI 表、失敗模型、狀態機、P0–P4 計劃 |
| [ncm-format.md](03_notes/ncm-format.md) | **NCM 格式標準（`.nct` / `.nce`）**：48 B 檔頭、40 B manifest、**meta 區塊（name / desc / usage / requires / provides）**、指令表、wasm/aot、kind 規則、驗證順序與錯誤碼、版本規則 |
| [ncm-loader.md](03_notes/ncm-loader.md) | **NCM 容器格式與載入流程**：`.nct` / `.nce` 48 B 檔頭、**§3.1 manifest（模組自我宣告：kind / core / layer / fps / px / 預算 / 指令）**、載入六步 C 骨架、原子指標交換、八種失敗模式對照表、資料驅動替代方案、M1–M5 里程碑、**§10 服務化（三層：wasm / ncm / module）與「彈性」的邊界** |
| [ncm-engine.md](03_notes/ncm-engine.md) | **NCM 引擎是什麼**：**延後綁定**機制（把本來要重燒才能改的功能變成換檔案就換）；什麼時候用／不要用（UI → 驅動 → 效果）；六件專責；三個規則（單一 active / tick / 預算 strike）；arena 是宣告值、只給被載入的模組；與 task manager / plan / backend 的接口；名詞表 |
| [effect-language.md](03_notes/effect-language.md) | **分離式固件與燈效語言**：什麼進固件、什麼是檔案（+ 什麼時候才要再燒一次）、六條路線比較（params / IR / 自訂 DSL / WASM AOT / 原生 ELF / mpy）、為什麼選 WAMR + TinyGo、**效果模組 ABI v0**、記憶體放哪裡、P0 spike 清單 |
| [schedule.md](03_notes/schedule.md) | **定時排程（`/schedule.json` − 本機來源 `nctx`）**：抄 `mp_Net-Core/ScheduleTask` 的三個決定（檔案即註冊表／只注入自己解碼鏈／trace 檔）；檔案格式（`repeat`／`ms`／`addr`／`cmds`）；`nctx` = PUSH bus 冇 transport（routing.md §2.1；舊專案 vbus 已移除），路由列 `\{in:"nctx", out:["decode0","ESPNOW"]\}`；**`NCSCHED` 二進位快取**（`/data/cache/schedule.ncst`，header 32 B ＋ 8 B/item ＋ 完整 NC4 幀，開機 stat 對 size/mtime 命中即用）；可觀察與邊界 |

---

## 04_evolution — 進化日誌

| 文件 | 內容 |
|---|---|
| [README.md](04_evolution/README.md) | **這一層的入口**：判準（幾時入 03_notes、幾時入 04_evolution）、兩份文件分工、按問題導航、維護規則、新增主線的骨架 |
| [tech-evolution.md](04_evolution/tech-evolution.md) | **全樹技術進化日誌**：9 條主線（NC4 收發／通道吞吐／緩衝貼身化／任務棧／效果層／配對／編碼／USB-FAT／建置），每條有 commit、之前→之後、量測點；另有**跨主線負結果表**（12 條做過但無效的方向）與量測方法規矩。**要答「這棵樹快在哪」先讀這份** |
| [pixel-evolution.md](04_evolution/pixel-evolution.md) | **Pixel 技術進化日誌（專文）**：編碼 143 ms → 6.36 ms 的每一步（含 8×8 SWAR 圖解、1.22× 失敗實驗、1-lane 回歸）、配對 6 B 表擺位反轉（0.60×→2.13×）、環／FPS 兩條主線、**負結果清單**、量測點警告 |
| [cache-plan-history.md](04_evolution/cache-plan-history.md) | **快取計劃歷史（2026-12-14 v4 plan 全文；已過時，只作紀錄）**：舊 Task A–F 流動計劃／接手狀態、`assets_gen`／KV／`data`／32 KB 等已放棄假設；**唔好照做**；現行睇 `03_notes/cache-files.md`＋`00_pm/px-cache-plan.md` |

---

## 相關（不在 docs/ 下）

| 位置 | 內容 |
|---|---|
| [../README.md](../README.md) | 專案入口：兩層地圖 + 四種配置在哪 |
| [../firmware/README.md](../firmware/README.md) | ESP-IDF 工程：目錄、配置疊層、出廠預置怎麼進裝置 |
| [../tools/README.md](../tools/README.md) | 主機端工具：哪支工具、需要板子嗎 |
| [../ports/README.md](../ports/README.md) | 板子配置：怎麼加一塊新板子 |
| [../ports/TFT/README.md](../ports/TFT/README.md) | 面板型號庫（`ports/TFT/`；schema v2、冇 `id`、FAT 來源→cache 流程、新增型號／微調、`panel_check` 規則、未上板聲明） |
| `firmware/components/sys/nc4/` | NC4 framing + 解碼器 + 通道框架 |
| `firmware/components/sys/mem/` | pool / arena + config 驅動的尺寸 |
| `firmware/components/action/ota_action/` | OTA 0x22xx（action） |
| `firmware/components/action/file_action/` | 檔案查詢 / STATUS_SET（action） |
