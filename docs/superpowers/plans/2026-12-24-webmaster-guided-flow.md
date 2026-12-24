# WebMaster 固件頁引導流程 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 把 WebMaster 固件頁由一版過的長表單，改成按「燒錄（預設）／建立固件」分流的引導流程：燒錄可用板＋project 的現成映像或用家上傳 .bin，再揀 NC4 OTA／Server ESPTOOL／Web Serial；建立固件可揀板／project、改 project 內部設定、Build。

**Architecture:** 保留現有卡片、DOM id、API 同測試覆蓋的行為；新增一層純前端流程控制器 `static/js/63-flow.js`（`FlowUI`），用 `hidden` 控制既有 cards 的顯示。HTML 只加 Step 0 mode card、燒錄來源 card、方法 tab，並把既有 cards 包入 `#flowFlash`／`#flowBuild` 兩個 flow group。伺服器加一個唯讀 endpoint `GET /api/build/artifacts?board=&project=` 用既有 `artifacts/*.json` sidecar 找該 board／project 的已 build 映像。

**Tech Stack:** FastAPI、vanilla JS（非 module）、現有 HTML inline CSS；`python` pytest；真實瀏覽器（ego 頁面）＋ node --check。

---

### Task 1: 已 build 映像 lookup API

**Files:**
- Modify: `web_tools/webmaster/web_catalog.py` (`artifact_owner_name`)
- Modify: `web_tools/webmaster/server.py` (`_list_build_artifacts`, `GET /api/build/artifacts`, `/api/ai` list)
- Test: `web_tools/webmaster/tests/test_build_api.py`

- [ ] 寫 failing test：fake repo 建 `artifacts/ESP32-S3-Matrix.bin+.json` 同舊 `.bin+.json`；`GET /api/build/artifacts?board=ESP32-S3-Matrix` 返回 2 個、最新先；非 default project `ESP32-S3-Matrix-Show` 對應 output name `ESP32-S3-Matrix__ESP32-S3-Matrix-Show`；冇 artifact → `items: []`；缺 board → 400。
- [ ] 實作 `artifact_owner_name`（default project → board 名；非 default → `board__project`）＋ server `_list_build_artifacts`（掃 `artifacts/*.json`，配對同名 `.bin`，slim meta：path/name/size/builtAt/mtime/chip/sha256/git/latest，sort mtime 降序，最多 30）。
- [ ] 跑 `tests/test_build_api.py`、`tests/test_web_catalog.py` 全 PASS。
- [ ] Commit: `feat(webmaster): 已 build 映像 lookup API（燒錄來源用）`。

### Task 2: 固件頁引導殼層（HTML/CSS）

**Files:**
- Modify: `web_tools/webmaster/static/index.html`
- Add CSS: `.flow-mode-btn`、`.flow-mode-btn.active`、`.flow-group.hidden` 依賴現有 `.hidden`。

- [ ] 在 buildCard 前加 `#flashModeCard`：兩個 mode button `#btnFlowFlash`（預設 active）／`#btnFlowBuild`、`#flowModeState`、`#flowModeHint`。
- [ ] 包 `#flowBuild` around buildCard + projCatalogCard（初始 hidden）。
- [ ] 包 `#flowFlash` around 燒錄 cards（初始顯示）。
- [ ] 在 flowFlash 最前加 `#flashSourceCard`：`#flashBoard`／`#flashProject`／`#flashArtifactSelect`／`#btnFlashUseArtifact`／`#flashSourceState`／`#flashSourceHint`。
- [ ] 既有 `.bin` upload card 保持 `#fwDrop`／`#fwPicker`／`#fwInfo` ids，label 改「或者：自己上傳 .bin」。
- [ ] 加 `#flashMethodCard`：三個 method button `#btnMethodOta`（預設 active）／`#btnMethodEsp`／`#btnMethodBrowser`；`#flashMethodState`、`#flashMethodHint`。
- [ ] `#flashOtaPanel` wrapper around OTA options card；ESPTOOL card 加 id `espCard` + class `flash-method hidden` data-flash-method=`esptool`；`#browserFlashCard` 加 class `flash-method hidden` data-flash-method=`browser`。
- [ ] label 改：`NC4 OTA 設定`、`Server ESPTOOL（ROM／USB-Serial-JTAG）`、`頁面燒錄（esptool-js／Web Serial）`。
- [ ] 不要在 HTML 刪任何既有 id；`test_frontend.py` 靜態 id 檢查要繼續過。

### Task 3: `63-flow.js` 流程控制器

**Files:**
- Create: `web_tools/webmaster/static/js/63-flow.js`
- Modify: `web_tools/webmaster/static/index.html` script tag
- Modify: `web_tools/webmaster/tests/test_frontend.py` EXPECTED

- [ ] `FlowUI.setMode(mode)`: `flash` 預設；toggle `#flowFlash`／`#flowBuild` hidden、button `.active`、`aria-pressed`；更新 `#flowModeState`／`#flowModeHint`。
- [ ] `FlowUI.setMethod(method)`: `ota` 預設；toggle `.flash-method` hidden、button active、state/hint。
- [ ] Populate `#flashBoard`／`#flashProject` from `BuildApi.info()` on `espwm:build-info`；`flashBoard.onchange` 重 fill project + refresh artifacts。
- [ ] `refreshFlashArtifacts()` → fetch `/api/build/artifacts?board=…&project=…`；fill `#flashArtifactSelect`（label 最新標「最新」、builtAt、size）；無資料 hint「未搵到已 build 嘅映像 — 可以用下面自己上傳 .bin，或去『建立固件』」；enable/disable use button。
- [ ] `useFlashArtifact()` → fetch `/api/build/artifact?path=…` blob → `new File([blob], name, {type:"application/octet-stream"})` → `pickFirmware(file)` + `pickEspFile(file)` → state「已揀映像」；`flashSourceHint` 顯示名字／size。
- [ ] 上傳 file：bind second `change` listener on `#fwPicker` and second `drop` on `#fwDrop` → `pickEspFile` 令 ESPTOOL 都用同一份；`pickFirmware` 本身已設定 state.fwFile。
- [ ] `65-browser-flash.js` bfFlash: `const file = state.fwFile || await bfPickBin();` 讓 Web Serial 都用同一來源。
- [ ] Use `window.confirm` only in existing paths; no new network writes。
- [ ] node --check + tests。

### Task 4: Tests + 真 UI 驗證

- [ ] `tests/test_flow_ui.py`（或加入 `test_frontend`）：assert HTML 有 flow mode ids、script 清單含 `63-flow.js`、`#flowBuild` 有 hidden、`#flowFlash` 冇；JS 的 `$("#id")` 全存在。
- [ ] `node --check`；full pytest（baseline 2 個舊 lvgl assertions 不變）。
- [ ] Browser reload `#flash`：預設見「燒錄」、唔見 build cards；切「建立固件」見 buildCard/projCatalogCard；切返燒錄見 source/method/OTA；切 ESPTOOL／browser 只顯示對應 panel；artifact select 有 `ESP32-S3-Matrix` 最新映像，按「用呢個映像」→ fwInfo 有檔名+size，ESPTOOL fileInfo 同步；唔真 flash。
- [ ] screenshot `artifacts/webmaster-flow-*.png`（唔 commit，gitignored）。
- [ ] docs：`README`、`AGENTS.md` 頂部、`docs/00_pm/status/page-10.md` 新 §7.955、`status_pages.py index/check`。
- [ ] Commit（local only；不要 push）。

### Task 5: 下一轮（未做，先留空）

- 新增版型（board）UI／API：由 template 複製 board 入 web catalog，`board.json` chip 等。
- `config` 的更細結構化編輯（wifi／GPIO mapping／tasks）——目前已可經 raw data/config/*.json 編輯；下一步可加表單同驗證。
- 把「建立固件」build 完自動帶去「燒錄」flow 的現成映像（同 preselected artifact）。
- 版面 responsive ／ a11y 檢查。

---

## 驗收標準

1. 進入固件頁（reload）預設係「燒錄」；build cards 隱藏，燒錄 cards 顯示。
2. 燒錄 flow 有「板＋project → 已 build 映像」同「自己上傳 .bin」兩種來源；揀完有統一 `state.fwFile`（同 `state.espFile`）。
3. 三個燒錄方法（NC4 OTA／Server ESPTOOL／Web Serial）由 tab 揀，一次只顯示一個 panel；default OTA。
4. 建立固件 flow 見原本 build＋project 細節卡（所有 id／行為不變、可以新增 project）。
5. 所有舊有 pytest 覆蓋不倒退；新增 backend artifact list tests 過。
6. 文件有寫明此 flow 係第一版，未完成：新增版型、更細 config 表單等。
