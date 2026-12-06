# LVGL Studio（WebMaster 內建模擬器＋HTML 設計目標）

> **一句話**：左邊用真機 `.bin` 字型喺 canvas 模擬 `ui_design`；右邊用 **HTML 設計稿**
> 表達「想要嘅畫面」（右邊固定位置即時預覽），傾好之後 agent 照稿轉 LVGL JSON；
> 底部「模擬 UI」同「真機硬件」兩組操作完全分開（真機經 `0x1401 HW_CTL`）。
>
> **2026-12-06 兩次改版**
> 1. Studio 由 `/lvgl` 獨立頁＋iframe **併入 WebMaster SPA 外殼**（rail 的「LVGL」
>    ＝ `#lvgl` view；同 IDE／模式／波形同一級；共用 bench token／連線狀態／終端）。
> 2. 右邊「設計目標」的真意＝**HTML 版**：預覽固定坐喺「設計目標」位置（唔再浮動），
>    「✎ 編輯」切去寫 HTML；原本的 JSON／元件樹／設計版本仍然保留，用「JSON」切換。

## 1. 開啟

```bash
./web_tools/web.sh                  # 跟 settings.json（預設 8010／8011）
# 或者：cd web_tools/webmaster && python3 launch.py --sim   （冇板都可以試）
```

- WebMaster 左邊 rail 按「LVGL」，或者直接開 `http://127.0.0.1:8010/#lvgl`。
- 舊網址 `/lvgl` 仍然可用：server 會 **307 轉去 `/#lvgl`**（唔會再有第二份 HTML）。

![LVGL Studio 已併入 WebMaster view](../assets/lvgl-studio-integrated-2026-12-06.png)

## 2. 介面

| 區 | 做什麼 |
|---|---|
| 頂：設計項目（風格） | **下拉選單**：每個風格／完整設計一個項目（例：`RenderDock 玻璃膠囊（4 頁）`、`A股 AMOLED 看板（2 頁）`、`餃子游 青玉金（2 頁）`）；揀一個**模擬器＋設計目標一齊切**；右邊 `＋ 項目` 新增 |
| 左：設計模擬器 | 直接模擬目前項目／分頁的 **HTML 設計稿**（320×240），有 focus 環、旋鈕／確認／返回可操作；footer 顯示頁名／焦點／主控或分頁 |
| 右：設計目標 | **預設 HTML 預覽**（同左邊同一個項目／分頁、大小同高度對齊）；`✎ 編輯` 切去寫 HTML、`JSON` 切去 ui_design 的頁面 JSON／元件樹／設計版本（舊功能保留） |
| 下左：模擬 UI 操作 | 旋鈕 ◀／▶、確認、返回 → **左邊設計模擬器**；鍵盤 ← →／Enter／Esc 一樣 |
| 下右：真機硬件操作 | 同一組操作，但會送 `0x1401 HW_CTL` 去已連接實板；**唔會**影響左邊模擬 |
| 外殼（共用） | rail／頂部連線 strip／底部終端＋活動／status bar 都係 WebMaster 本身；真機送出會入終端同「活動」 |

- 版面：頂部項目下拉 ＋ 左右**各半**（1fr／1fr，右邊最少 340px）。
- 兩邊**畫面一樣大、上下對齊**：`fitScreens()` 用同一個 scale（同時受 stage／pane 尺寸限制），
  右邊再按實際高度差 `translateY` 對齊 top。
- 預覽模式 header 直接放「分頁」dropdown；管理工具列（＋分頁／刪除項目…）只喺**編輯模式**出現。
- 窄窗（≤1000px）會自動改成上下排、可捲，預覽唔會被夾扁。
- **呢個工具係用嚟設計＋模擬，唔負責拼入 firmware**：左邊模擬器做好「主控／分頁＋旋鈕操作」
  模擬之後，下一步才翻譯去 `ui_design/pages/*.json`／C。
- 切換右邊位置：模擬器 header 的 **`✎ 編輯`**（HTML 預覽 ⇄ 編輯）同 **`JSON`**（JSON 設計）；
  記住上次模式（預覽／編輯／JSON）。
- 真機操作只有外殼連到**實板**才啟用；連「模擬裝置」時 disable 並講明原因。
- Studio 是 SPA view：切去其他 view 再回來會保留頁面／焦點／工作副本。

## 3. HTML 設計目標（右邊預設：預覽）

**概念**：一個**設計項目**＝一整個設計（一個完整 UI）；項目入面自己一組**分頁**（tabs）。
**唔同風格／唔同完整設計各自一個項目**（例如 `renderdock-glass`、`ashare-amoled`），
唔好塞同一個項目嘅不同分頁——咁樣最易理解、亦最容易分別演進。
可以同時有多個項目，預覽 header 直接揀；`＋ 項目` 開新（預覽 footer 或編輯 toolbar）。

### 3.0 儲存模型：一個風格＝一個項目

- 每個**風格／完整設計**各自一個**項目**（唔好塞同一個項目嘅分頁）：頂部「設計項目」**下拉**
  揀邊個就切邊個——**模擬器同設計目標一齊切**，唔會左邊還原舊設計。
- 項目入面才有「分頁」；分頁有 **主控畫面**／**分頁**兩種角色（見下）。

### 3.0.1 模擬器（左邊）嘅操作約定

左邊模擬器會讀你 HTML 稿裡面的屬性來模擬真機操作（**唔使寫 JS**）：

| 屬性 | 模擬器行為 |
|---|---|
| `data-page="<pageId>"` | 確認／點擊 = 跳去該分頁（模擬器＋右邊一起切） |
| `data-action="home"` | 確認／點擊 = 返主控畫面 |
| `data-nav` | 可以聚焦，但確認唔跳頁（交俾稿內 JS） |
| `button`／`a`／`[role=button]` | 自動加入聚焦清單 |
| （冇上述屬性） | 純顯示，唔會入焦點 |

- 旋鈕 ◀／▶（或鍵盤 ←→）：移動 focus；確認（Enter）：按上面規則跳頁／click；
  返回（Esc）：返主控畫面（已經喺主控就唔動）。
- focus 環係模擬器注入的 `outline`，**唔會**寫入你份稿。

### 3.1 分頁有兩種角色：主控畫面／分頁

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

![HTML 設計目標：預覽固定在「設計目標」位置](../assets/lvgl-html-target-2026-12-06.png)

| 操作 | 位置／做法 |
|---|---|
| 揀項目／開新項目／刪除項目 | 預覽 header `設計項目` select；footer `＋ 項目`；刪除喺編輯 toolbar `刪除` |
| 切分頁／加分頁／刪分頁 | 預覽 header `分頁` select；編輯模式 tabs、`＋ 分頁`、`✕ 分頁` |
| 設主控畫面（開機進入） | 預覽 footer `★ 設為主控` 或編輯分頁列 `★ 主控`；★ 表示而家係主控 |
| 寫 HTML | 按模擬器 header `✎ 編輯` → 同一個位置變編輯器（CodeMirror，HTML tag 高亮）；`Ctrl/Cmd+S` 即刻存 |
| 預覽 | 按 `◱ 預覽` 返回：設計稿固定坐喺「設計目標」位置（唔浮動），**同左邊模擬器一樣按可用空間等比放大、上下置中**（兩邊畫面大小／高度對齊）；標題列可直接揀項目／分頁 |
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

## 4. JSON 設計（原本的功能，冇拎走）

按模擬器 header 的 `⇄ JSON 設計` 切過去：

| 分頁 | 做什麼 |
|---|---|
| 頁面 JSON | 目前模擬頁的 `ui_design/pages/*.json` 工作副本；「套用到模擬」／格式化／還原；`Ctrl/Cmd+S`＝套用 |
| 元件樹 | 目前頁面的 type／id／位置尺寸（同真機 layout 對應） |
| 設計版本 | 儲存／載入／刪除／匯出設計快照 → `ui_design/variants/<slug>.json`（快照；唔會自動入 build） |

## 5. 真機操作 wire 格式

真機按鈕經 Server API `POST /api/lvgl/hw` 送旧 `hw_actions` 的 `0x1401 HW_CTL`
（不是新 command ID）：

| 按鈕 | payload |
|---|---|
| 旋鈕 ◀／▶ | `type=0xFE, id=0, label="enc_delta", value=0xFFFF/0x0001` |
| 確認 | `type=8 VBTN, id=1, label="vbtn", value=0→1` |
| 返回 | `type=8 VBTN, id=0, label="vbtn", value=0→1` |

Firmware `hw_action` 收到後注入 `drv_enc` 同一組 counters，UI 當成實體旋鈕／按鍵處理；
詳見 [../01_protocol/commands.md](../01_protocol/commands.md) §1.1.1b、[../00_pm/status.md](../00_pm/status.md) §7.614。

## 6. Server API（Studio 用）

| API | 作用 |
|---|---|
| `GET /api/lvgl/design` | 讀 `ui_design/`（project／11 pages／theme light+dark／icons／osd／items providers） |
| `GET /api/lvgl/font?role=zh\|icon` | 回真機 `.bin` 字型 |
| `GET /api/lvgl/designs`／`POST`／`GET {file}`／`DELETE {file}` | 設計版本（JSON 模式的快照） |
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
| `static/index.html` 的 `<section data-view="lvgl">` | view markup（項目 bar／設計模擬器／右邊三種模式：預覽／編輯／JSON／兩組操作） |
| `static/js/79-lvgl.js` | view 模組：設計模擬器（HTML iframe＋focus/nav）／設計項目 bar／HTML 編輯預覽／JSON 模式／API；用外殼的 `$`／`state`／`toast`／`api`／`logLine` |
| `static/js/75-shell.js` | `switchView("lvgl")` 叫 `LvglStudio.onShow()` |
| `static/js/10-connection.js` | `setConnected()` 之後叫 `LvglStudio.syncConnection()`（真機按鈕開關） |

## 8. 限制

- 模擬器只覆蓋目前頁面用到的 widget：`screen/obj/label/icon/button/switch/slider/bar/list/chart`；
  冇 flex/grid、動畫、touch、真正 scroll 容器（list 有簡化焦點捲動）。
- binding 的數據係模擬值（heap／uptime 會動；network／subsystem 用假值或「—」）。
- HTML 目標係**設計稿**：唔會自動變 LVGL JSON／firmware；要 agent 翻譯＋跑 ui_spec 才落地。
- HTML 預覽係獨立 iframe（`sandbox`；用 data URL 每次真導航，避免切模式後白畫面）；字型用系統字型，同真機 `.bin` 字型的 px 會有少少差。
- 真機 HW_CTL 需要 firmware 已包含 `action/hw_action`（fw `0ed125c` 之後）。
