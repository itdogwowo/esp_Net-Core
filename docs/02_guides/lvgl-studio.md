# LVGL Studio（左：設計模擬器；右：HTML 設計目標）

> **一句話**：左邊＝**設計模擬器**（跑你嘅 HTML 設計稿，focus 環＋四個操作）；
> 右邊＝**HTML 設計目標**（320×240 預覽／編輯；一個風格＝一個項目）。
> 兩邊顯示**同一個項目／分頁**：左邊用嚟行／試操作，右邊用嚟睇稿同改稿。
> 先用 HTML 改風格，之後 agent 逐頁翻譯去 `ui_design/pages/*.json` → build／上板。
> 底下「模擬 UI」同「真機硬件」兩組操作完全分開（真機經 `0x1401 HW_CTL`）。

## 1. 開啟

```bash
./web_tools/web.sh                  # 跟 settings.json（預設 8010／8011）
# 或者：cd web_tools/webmaster && python3 launch.py --sim   （冇板都可以試）
```

- WebMaster 左邊 rail 按「LVGL」，或者直接開 `http://127.0.0.1:8010/#lvgl`。
- 舊網址 `/lvgl` 仍然可用：server 會 **307 轉去 `/#lvgl`**（唔會再有第二份 HTML）。

![LVGL Studio 已併入 WebMaster view](../assets/lvgl-studio-integrated-2026-12-06.png)

## 2. 介面（左右都顯示設計）

| 區 | 做什麼 |
|---|---|
| 頂：設計項目 | **下拉選單**：每個風格／完整設計一個項目（例：`RenderDock 玻璃膠囊（9 頁）`）；揀一個＝**左右兩邊同時切**去該項目的主控畫面；右邊 `＋ 項目` 新增 |
| 左：設計模擬器 | 跑你嘅 **HTML 設計稿**（320×240）：focus 環、`data-page`／`data-action` 導覽、清單自動捲；header 有分頁 select；footer 顯示頁名／焦點／主控或分頁 |
| 右：HTML 設計目標 | **預覽固定在這個位置**（唔浮動）；header 有分頁下拉；`編輯` 切去寫 HTML、`JSON` 睇 ui_design 的 JSON／元件樹／設計版本；footer `★ 設為主控` |
| 下左：模擬 UI 操作 | 旋鈕 ◀／旋鈕 ▶／確認／返回 → **只影響左邊設計模擬器**；鍵盤 ← →／Enter／Esc 一樣；**四個操作，畫面唔接受滑鼠點擊**（同舊項目 encoder 理念） |
| 下右：真機硬件操作 | 同一組操作，但會送 `0x1401 HW_CTL` 去已連接實板；**唔會**影響左邊模擬 |
| 外殼（共用） | rail／頂部連線 strip／底部終端＋活動／status bar 都係 WebMaster 本身；真機送出會入終端同「活動」 |

- 版面：頂部項目下拉 ＋ 左右**各半**（1fr／1fr，右邊最少 340px）；兩邊**畫面一樣大、上下對齊**。
- **同一個設計、兩個視圖**：左邊可操作模擬（focus／旋鈕／確認／返回），右邊係設計目標
  （預覽固定；`編輯` 改 HTML）。切項目／分頁兩邊同步，唔會各自顯示唔同版本。
- **HTML 先行**：改風格／排版／文案用右邊 HTML（快、彈性大）；改好之後才由 agent 逐步
  翻譯去 `ui_design/pages/*.json`，再 build／上板（LV 版本到時同呢份設計對齊）。
- **主控頁＝滾動選單**：320×240 一屏大約 3–4 行，其他分頁向下捲；唔好逼一頁顯示晒所有嘢。
- **操作只有四個**：旋鈕 ◀／旋鈕 ▶／確認／返回；設計稿只考慮 encoder 導覽，唔靠 touch／滑鼠。
- **UI 上冇「返回」**：返回係實體操作（旋鈕按鍵），唔係畫面元素——分頁標題置中，
  設計稿唔好畫返回掣；模擬器／真機嘅「返回」操作會直接返主控。
- 窄窗（≤1000px）會自動改成上下排、可捲。
- 右邊內容切換：`編輯`（HTML 預覽 ⇄ 編輯器）、`JSON`（ui_design JSON／元件樹／設計版本）。
- 真機操作只有外殼連到**實板**才啟用；連「模擬裝置」時 disable 並講明原因。
- Studio 是 SPA view：切去其他 view 再回來會保留頁面／焦點／工作副本。

## 3. HTML 設計（右邊）

**概念**：一個**設計項目**＝一整個設計（一個完整 UI）；項目入面自己一組**分頁**（tabs）。
**唔同風格／唔同完整設計各自一個項目**（例如 `renderdock-glass`、`ashare-amoled`），
唔好塞同一個項目嘅不同分頁——咁樣最易理解、亦最容易分別演進。
可以同時有多個項目，頂部「設計項目」下拉直接揀；`＋ 項目` 開新（頂部 bar 或編輯 toolbar）。

### 3.0 分頁有兩種角色：主控畫面／分頁

每個分頁都有一個 `role`：

| role | 意思 | 顯示 |
|---|---|---|
| `home` | **主控畫面**——項目一打開（真機＝開機）直接入呢一頁 | ★ 標記（分頁 dropdown／tabs 前面） |
| `page` | **分頁**——由主控畫面分支入去嘅頁 | 冇標記 |

- 一個項目**永遠只有一個** `home`（server 會 normalize：冇就第一頁，多過一個只留第一個）。
- **主控畫面唔一定係 control panel**：可以係播放器。用家要「開機直接做播放器」時，
  把播放器頁設為主控就得（例：`renderdock-glass` 的 `player`）。
- 設定方法：預覽 footer 的 `★ 設為主控`（或編輯模式分頁列 `★ 主控`）——
  把**目前分頁**升為主控，原本主控自動變返普通分頁；即時自動儲存。
- 工具入項目會自動入 `home`；喺項目內切換睇其他分頁**唔會**改主控。

![左右都顯示設計：左邊可操作模擬器／右邊 HTML 設計目標（RenderDock）](../assets/ui-simulator-2026-12-06.png)

| 操作 | 位置／做法 |
|---|---|
| 揀項目／開新項目／刪除項目 | 頂部「設計項目」下拉；`＋ 項目`；刪除喺編輯 toolbar `刪除` |
| 切分頁／加分頁／刪分頁 | 左右分頁 select（同步）；編輯 mode tabs、`＋ 分頁`、`✕ 分頁` |
| 設主控畫面（開機進入） | 預覽 footer `★ 設為主控` 或編輯分頁列 `★ 主控`；★ 表示而家係主控 |
| 寫 HTML | 按 header `編輯` → 同一個位置變編輯器（CodeMirror，HTML tag 高亮）；`Ctrl/Cmd+S` 即刻存 |
| 預覽 | 按 `預覽` 返回：設計稿固定坐喺「設計目標」位置，**同左邊模擬器一樣按可用空間等比放大、上下置中** |
| 模擬 | 左邊設計模擬器＋下面四個操作：旋鈕 ◀／旋鈕 ▶／確認／返回 |
| 儲存 | 改完 **1.2 秒自動儲存**；`儲存`／`Ctrl/Cmd+S` 立即寫檔；dirty chip 顯示「未儲存／已同步」 |
| 重新載入 | `重新載入` 由 `ui_design/targets/` 重讀（有未存改動會先問） |

**檔案格式**（喺 repo，可以入 git）：

```text
ui_design/targets/<項目>/
  project.json      version=2／id／name／home／pages[{id,title,role,file}]／updated_at
  pages/<id>.html   每個分頁一份 HTML（320×240 設計稿）
```

```jsonc
// project.json（v2）
{ "version": 2, "id": "renderdock-glass", "name": "RenderDock 玻璃膠囊",
  "home": "home",                       // 主控畫面（開機預設進入）
  "pages": [
    { "id": "home",   "title": "主頁",     "role": "home", "file": "pages/home.html" },
    { "id": "player", "title": "播放器",   "role": "page", "file": "pages/player.html" }
  ] }
```

- 舊格式（只有 `start`、冇 `role`）會自動 migrate：`start` 嗰頁當 `home`。

- 呢啲係**設計目標**，**唔會**入 firmware build（`ui_page_pack.py` 只讀
  `ui_design/project.json` 列出的 `pages/*.json`；`ui_spec.py` 只掃 `pages/*.json`）。
- 傾好之後，agent 照 HTML 稿翻譯去 `ui_design/pages/*.json`，再跑
  `python3 tools/ui_spec.py check`＋baseline，最後 build／上板。
- 詳見 [`ui_design/targets/README.md`](../../ui_design/targets/README.md)。

### 3.1 設計稿約定（給模擬器；唔使寫 JS）

| 屬性 | 模擬器行為 |
|---|---|
| `data-page="<pageId>"` | 確認 = 跳去該分頁（左右一起切） |
| `data-action="home"` | 確認 = 返主控畫面（**但 UI 唔好畫返回掣**：返回係機身操作） |
| `data-nav` | 可聚焦，但確認唔跳頁（交俾稿內 JS） |
| `data-edit="mode"`／`"brightness"` | 選取 = 整個外框；確認 = **進入調整**（頁面可亮內框）；調整中旋鈕 = `window.simAdjust(kind, ±1)` 改待選值；確認 = `window.simCommit(kind)` 才真正套用，再退出調整 |
| `button`／`a`／`[role=button]` | 自動加入聚焦清單 |
| （冇上述屬性） | 純顯示，唔會入焦點 |

- **兩段式操作**（同舊 project）：旋鈕選區塊 → 確認進入調整（focus 環變琥珀）→
  旋鈕改數值 → 確認完成；返回鍵喺調整中先離開調整，再按才返主控。
- 調整區塊要有 `data-edit`；頁面自己實作 `window.simEnter/simAdjust/simCommit(kind, …)`
  更新畫面（例：控制面板的模式輪：選擇中只移動游標，確認才切換；亮度 0–31），
  模擬器只負責焦點同按鍵，唔會寫入你份稿。
- 旋鈕 ◀／▶（或鍵盤 ←→）＝移 focus（清單會自動捲）／調整中改值；
  確認（Enter）＝入去／完成；返回（Esc／機身鍵）＝離開調整／返主控。
- **UI 上冇「返回」**：分頁唔畫「‹ 返回」，標題置中；返上一層純粹係實體操作。
- focus 環係模擬器注入的 **inset box-shadow**（畫喺元素內部），**唔會**寫入你份稿；
  咁樣滾動時環唔會被 `overflow` 容器剪走。
- 滾動清單要有 `padding`＋`scroll-padding`（同 `scroll-margin`）：最頂／最底嗰項嘅
  淺色邊框同 focus 環都要完整顯示，唔好貼住 scrollport 邊。

## 4. JSON 設計（原本的功能，冇拎走）

右邊按 `JSON` 切去 ui_design 的頁面 JSON／元件樹／設計版本；呢個係 firmware 的資料源，
同右邊 HTML 設計項目係兩套嘢（HTML 唔會自動改到 JSON）。

## 5. 操作

| 意圖 | 模擬（左邊） | 真機 |
|---|---|---|
| 選區塊／改值 | 旋鈕 ◀／旋鈕 ▶（←→） | 同左，經 `0x1401 HW_CTL` |
| 確認／入去／完成 | 確認（Enter） | 同左 |
| 返回／離開調整 | 返回（Esc） | 同左 |

- **兩段式**：先選區塊（模式輪／亮度），確認進入調整，再旋鈕改值，確認完成。
- **只有四個操作**；模擬畫面 **唔接受滑鼠點擊**（唔會因為誤觸而改頁面）。
- 真機操作要外殼連到實板才啟用；模擬裝置時 disable 並講原因。

## 6. Server API（Studio 用）

| Endpoint | 用途 |
|---|---|
| `GET /api/lvgl/design` | 讀 `ui_design` 全部頁面 JSON（toolbar「⟳」重讀） |
| `GET /api/lvgl/font/{name}` | 真機 `.bin` 字型（zh_hant_16／icons_16…） |
| `GET /api/lvgl/designs` | 已存的設計版本（`ui_design/variants/*.json`） |
| `GET /api/lvgl/targets` | 列設計項目（HTML 設計稿；含 `home`＝主控畫面） |
| `POST /api/lvgl/targets` | `{name}` → 建立項目＋預設分頁（starter HTML） |
| `GET /api/lvgl/targets/{slug}` | 讀整個項目（meta＋`home`＋每個分頁 HTML＋`role`） |
| `PUT /api/lvgl/targets/{slug}` | `{name?,home?,pages:[{id,title,role,html}]}` → 儲存（刪走嘅分頁檔一齊清；舊 `start` 仍接受＝設主控） |
| `DELETE /api/lvgl/targets/{slug}` | 刪除整個項目 |
| `POST /api/lvgl/hw` | `{type,id,label,value}` → 送 0x1401（單向，不等回覆） |
| `GET /lvgl` | 相容轉向：307 → `/#lvgl` |

## 7. 檔案／載入次序（同外殼一致，零 build step）

| 檔案 | 作用 |
|---|---|
| `static/index.html` 的 `<style>` | view CSS：`.lvgl-shell`／`.lvgl-stage`／`.lvgl-target-*`／`.lvgl-preview`…（全部用 `--bench-*` token） |
| `static/index.html` 的 `<section data-view="lvgl">` | view markup（項目下拉／設計模擬器／HTML 設計目標／兩組操作） |
| `static/js/79-lvgl.js` | view 模組：設計模擬器（HTML iframe＋focus/nav）／HTML 設計目標（預覽／編輯／項目／設計版本）／JSON 模式／API；用外殼的 `$`／`state`／`toast`／`api`／`logLine` |
| `static/js/75-shell.js` | `switchView("lvgl")` 叫 `LvglStudio.onShow()` |
| `static/js/10-connection.js` | `setConnected()` 之後叫 `LvglStudio.syncConnection()`（真機按鈕開關） |

## 8. 限制

- 設計模擬器係 HTML 稿的互動模擬，唔係 firmware 本身：LV 版本要 agent 翻譯 `ui_design/pages/*.json` 才落地。
- 操作只有四個，focus 只走有標 `data-page`／`data-action`／`data-nav`（或 button/a）的元素。
- HTML 稿係**設計目標**：唔會自動變 LVGL JSON／firmware；要 agent 翻譯＋跑 ui_spec 才落地。
- 兩邊都用同源 iframe（`srcdoc`，模擬器唔加 sandbox 先可以注入 focus 環）；字型用系統字型，
  同真機字型的 px 會有少少差。
- 真機 HW_CTL 需要 firmware 已包含 `action/hw_action`（fw `0ed125c` 之後）。
