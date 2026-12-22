# 設計目標（一個項目＝一套 HTML ＋ 一套 LVGL 復現）

> **工具工作區（`web_tools/ui_design/`）**：呢度係 WebMaster 設計側，獨立於 firmware；
> firmware 正式版本喺 `firmware/components/ui/lvgl/`（build 唯一來源）。呢度嘅改動**唔會自動入 build**。

> **風格倉庫 20 個（2026-12-23）**：16 個新方向 `s01`–`s16`＋已收納 4 個原本 target
> （`renderdock-glass`、`ashare-amoled`、`dumpling-jade`、`設計目標`）。`s01`–`s16` 每個
> `pages/home.html`（320×240 HTML 設計源稿）＋`fw/home.json`（真 LVGL wasm 復現；只用
> obj／label／slider／bar，`nav:[]` 靜態樣板）。2026-12-23 新增 `dumpling-jade/fw/home.json`
> 及 `設計目標/fw/page-1.json`；`renderdock-glass` 8 頁、`ashare-amoled` home 已有 fw。
> 展示目錄 → [`docs/00_pm/ui-style-warehouse.html`](../../../docs/00_pm/ui-style-warehouse.html)：
> 撳開即場載入真 LVGL wasm。直接開 `#lvgl?t=s01-signal-mono`。呢批係工具側 target，未入 firmware snapshot。

WebMaster「LVGL」view 的左右兩邊都跟住**同一個設計項目**：

- 右邊 **HTML 設計**（設計稿，人睇／人改）
- 左邊 **LVGL 模擬器**（同一套設計的 **真實復現**：真 LVGL 畫的 widget 樹）

- 一個資料夾＝一整個**設計項目**；項目入面自己一組**分頁**，每頁可以自己一頁復現：

  ```
  targets/<項目>/
    project.json          name／home（主控畫面）／pages[{id,title,role,file}]／fw{start,bind}
    pages/<id>.html       每個分頁一份 HTML（320×240）
    fw/<id>.json          該分頁的 LVGL 復現（同 firmware/components/ui/lvgl/pages 同一種 spec）
  ```

- **一個項目＝一整個設計**；唔同風格／唔同完整設計用**唔同項目**，唔好塞同一項目嘅分頁。
- 每頁有 `role`：`home`＝主控畫面（項目一打開／真機開機直接入呢頁，可以係播放器而唔係
  control panel）；`page`＝由主控分支入去嘅分頁。一個項目只有一個 `home`。

## HTML 分頁 ⇄ 復現頁（`fw/`）

- **預設同名綁定**：`pages/control.html` ⇄ `fw/control.json`。
- 唔同名就喺 `project.json` 寫死：

  ```json
  "fw": { "start": "control_panel", "bind": { "control": "control_panel" } }
  ```

  `start`＝呢個項目在模擬器打開時先畫邊頁；`bind`＝HTML 分頁 id → 復現頁 id。
- **冇 `fw/` 就等於「未復現」**：左邊會出「呢個設計項目未有 LVGL 復現」空狀態，
  唔會偷偷顯示另一個項目或者工具工作區 pages 嘅舊頁。項目列有 `復現 n 頁 · 覆蓋 x/y` chip。
- 喺 studio 可以直接：`＋ 復現`（開一頁，跟目前 HTML 分頁同名）、`匯入`（由工具工作區
  `web_tools/ui_design/pages` 抄）、`刪復現`；也可以喺「JSON」分頁改完按「套用到模擬」→ 即時
  寫入 `fw/<id>.json` 並叫真 LVGL 重畫。
- 復現頁**唔會**入 firmware build（`ui_page_pack.py` 只讀 `firmware/components/ui/lvgl/pages/*.json`）。
  要落地去韌體：揀啱 `targets/<name>/fw/*.json` 抄去 `firmware/components/ui/lvgl/pages/`（＋project pages）→
  `python3 tools/ui_spec.py check` → build。
- **renderer（2026-12-09 重寫）**：左 pane **只有真 LVGL（wasm）**——通用 interpreter
  令所有復現頁都有 focus／scroll 容器／四操作；`control_panel` 頁保留輪式模式＋亮度
  harness。**冇 JS canvas 切換**（JS 版對照＝右邊 HTML 設計）。
  `fw.nav` 列定 focus 次序；`on_press` 的 action 會 `postMessage` 返 WebMaster
  （`page.enter`＝換頁／左右一齊切＋寫 URL；其他 action＝JS toast／狀態）。
  復現頁仍只可以寫 wasm 畫得到的類型（`obj`／`label`／`slider`／`bar`）。
- **scroll 容器**：`obj` 加 `"scroll": true`＝可捲 viewport（子座標係內容
  座標；wasm 會 clip＋跟 focus 自動捲）。
- **分層操作**：`nav` 只列第一層「區塊」（清單容器、數值區、掣）。可編輯區塊
  confirm 入第二層（wasm `sim_set_edit` 將焦點框轉琥珀），旋鈕改值／搬清單游標，
  再 confirm 或 back 收返第一層；第一層 back 才返上一頁。`79-lvgl.js` 有
  `now_setting`／`remote`／`pixel_lab_pca` 三組 flow；RGB／APA 跟舊 `SimplePage`
  係轉動即套用。詳見 `docs/02_guides/lvgl-studio.md` §3.2。

## 寫復現 JSON 的四個硬限制（用真 LVGL wasm 就要知）

1. **顏色只認 hex**：`"bg": "0x07080C"`（可 8 位帶 alpha `0xRRGGBBAA`）。`wasm` 唔會
   resolve theme token（`"bg"`／`"text"`），寫 token 會變成默認色。
2. **字型只有兩級中文**：`zh`＝`zh_hant_16.bin`（cmap 1213）、`zh_s`＝`zh_hant_12.bin`
   （**只有 224 個字**）；數字用 `numS/numM/numL/numXL`（montserrat）。`zh_s` 冇的字
   （例如「連續競價」「時鐘」「手動順序」）要改用 `zh`，或者會畫空白。
   目前 wasm 的 `numS`＝12px；`numL`＝22px；`numXL`＝48px Montserrat（要 build 開
   `LV_FONT_MONTSERRAT_22`／`_48`，冇開 fallback `zh`；只限 ASCII）。PWM H 版的
   選中 channel 大字就是用 `numXL`。
3. **真 LVGL wasm 只建 `obj`／`label`／`slider`／`bar`**（＋`scroll` 容器）：
   `list`／`switch`／`chart`／`icon` 唔會出現喺真 LVGL 模擬器（右邊 HTML 設計仍可
   見到）。復現稿想模擬器完整重現就要用呢四類砌（例如用 obj＋label 砌行）。
4. `pixel_controller`（wasm 內部舊名 `control_panel`）係**專用 harness**（輪式模式／
   亮度／焦點框）；WebMaster 會寫一份 `control_panel.json` 別名再載入，唔使重 build
   wasm。其他頁係通用 interpreter（`doc.nav` focus、`on_press` action、scroll）。
   設定／ESP-NOW／remote／PixelLab 嘅操作流程 handler 住 `79-lvgl.js`，只影響左邊
   模擬器、唔寫 firmware。

## 寫稿與版本

- 用家喺 WebMaster 直接寫 HTML／CSS，浮動預覽即時 render；改完 1.2 s 自動儲存
  （`Ctrl/Cmd+S` 即刻存）。項目／分頁可以新增、切換、刪除。
- 可以入 git 做版本／比較；刪除項目＝刪呢個資料夾。

## 模擬器約定（HTML 分頁用）

在 HTML 上加呢啲屬性，模擬器就會模擬真機操作（唔使寫 JS）：

| 屬性 | 行為 |
|---|---|
| `data-page="<pageId>"` | 確認／點擊＝跳去該分頁 |
| `data-action="home"` | 確認／點擊＝返主控畫面（**唔好用嚟畫返回掣**：返回係機身操作，UI 上唔應出現） |
| `data-nav` | 可聚焦，但確認唔跳頁 |

> **UI 上冇「返回」**：返回係實體操作（旋鈕/按鍵），唔係畫面元素；分頁標題置中，唔好畫返回掣。
| `button`／`a`／`[role=button]` | 自動加入聚焦清單 |

- 旋鈕 ◀／▶（←→）＝移動 focus；確認（Enter）＝跳頁／click；返回（Esc）＝返主控。
- focus 環係模擬器注入，唔會寫入 HTML 檔。
