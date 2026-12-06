# LVGL Studio（WebMaster 內建模擬器＋設計目標）

> **一句話**：左邊用真機 `.bin` 字型喺 canvas 即時模擬 `ui_design`，右邊直接改／睇設計目標；
> 下面「模擬 UI」同「真機硬件」兩組操作完全分開，真機經既有 NC4 `0x1401 HW_CTL`。
>
> **2026-12-06 改版**：Studio 已經**併入 WebMaster 的 SPA 外殼**——rail 的「LVGL」＝
> `#lvgl` view，同 IDE／模式／波形同一級；唔再係 `/lvgl` 獨立頁＋iframe。
> 顏色、按鈕、chip、select 全部用返外殼的 bench token，連線狀態共用外殼，
> 真機 HW_CTL 送出會寫入終端，server 的 activity 亦會入「活動」分頁。

## 1. 開啟

```bash
./web_tools/web.sh                  # 跟 settings.json（預設 8010／8011）
# 或者：cd web_tools/webmaster && python3 launch.py --sim   （冇板都可以試）
```

- WebMaster 左邊 rail 按「LVGL」，或者直接開 `http://127.0.0.1:8010/#lvgl`。
- 舊網址 `/lvgl` 仍然可用：server 會 **307 轉去 `/#lvgl`**（唔會再有第二份 HTML／iframe）。

![LVGL Studio 已併入 WebMaster view](../assets/lvgl-studio-integrated-2026-12-06.png)

## 2. 介面

| 區 | 做什麼 |
|---|---|
| 左：JS 模擬器 | 320×240 canvas，真機 `zh_hant_16.bin`／`icons_16.bin` 字型；list 自動 nav／滾動；focus 藍框；`theme` 可切 light／dark；頁面 select／重新載入；footer 顯示頁面 meta／焦點／history |
| 右：設計目標 | `頁面 JSON`（可直接改，按「套用到模擬」）／`元件樹`（型別、id、位置尺寸）／`設計版本`（儲存／載入／刪除／匯出） |
| 下左：模擬 UI 操作 | 旋鈕 ◀／▶、確認、返回，只影響左邊 JS 模擬；鍵盤 ← →／Enter／Esc |
| 下右：真機硬件操作 | 同一組操作，但會送 `0x1401 HW_CTL` 去已連接實板；**唔會**影響左邊模擬 |
| 外殼（共用） | rail／頂部連線 strip／底部終端＋活動／status bar 都係 WebMaster 本身，唔再係 Studio 自己一套 |

- 真機操作只有外殼連到**實板**才啟用；連「模擬裝置」時會 disable 並講明原因
  （真機按鈕讀外殼的 `state.connected`／`state.sim`，唔會自己 poll `/api/info`）。
- 真機送出會喺終端見到 `LVGL 真機：… （0x1401 …）`；server 的 activity 亦會寫入
  「活動」分頁（同其他工具有同一條審計線）。
- Studio 是 SPA view：切去其他 view 再回來會保留頁面／焦點／JSON 工作副本；
  「⟳ 重新載入」只重讀 `ui_design/`，唔會 reload 成個 WebMaster。

## 3. 檔案／載入次序（同外殼一致，零 build step）

| 檔案 | 作用 |
|---|---|
| `static/index.html` 的 `<style>` | view CSS：`.lvgl-shell`／`.lvgl-stage`／`.lvgl-editor`…（全部用 `--bench-*` token） |
| `static/index.html` 的 `<section data-view="lvgl">` | view markup（模擬器／設計目標／兩組操作） |
| `static/js/78-lvfont.js` | 真機 `.bin` 字型解析＋量測＋繪製（原 `static/lvgl/lib/font.js`，改成傳統 script 掛 `window.LVFontLib`） |
| `static/js/79-lvgl.js` | view 模組：layout／render／設計目標／API；直接用外殼的 `$`／`state`／`toast`／`api`／`logLine` |
| `static/js/75-shell.js` | `switchView("lvgl")` 叫 `LvglStudio.onShow()` |
| `static/js/10-connection.js` | `setConnected()` 之後叫 `LvglStudio.syncConnection()`（真機按鈕開關） |

## 4. 設計版本（儲存不同設計）

1. 改右邊 JSON →「套用到模擬」；
2. 去「設計版本」分頁 → 輸入名（例 `ui-v2`）→「儲存目前設計」；
3. 檔案寫入 `ui_design/variants/<slug>.json`（包晒所有 page＋theme mode＋start）；
4. 之後在清單「載入」／「刪除」，或者「匯出 JSON」帶走。

呢個只係設計快照，**唔會自動改 firmware build**；要採用就把對應 page 手動 copy 去
`ui_design/pages/`，再跑 `python3 tools/ui_spec.py check`／`baseline`。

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
| `GET /api/lvgl/designs` | 列設計版本 |
| `POST /api/lvgl/designs` | `{name, design}` → 寫 `ui_design/variants/*.json` |
| `GET /api/lvgl/designs/{file}` | 載入版本 |
| `DELETE /api/lvgl/designs/{file}` | 刪除版本 |
| `POST /api/lvgl/hw` | `{type,id,label,value}` → 送 0x1401（單向，不等回覆） |
| `GET /lvgl` | 相容轉向：307 → `/#lvgl`（舊連結、書籤用） |

## 7. 限制

- 模擬器只覆蓋目前頁面用到的 widget：`screen/obj/label/icon/button/switch/slider/bar/list/chart`；
  冇 flex/grid、動畫、touch、真正 scroll 容器（list 有簡化焦點捲動）。
- binding 的數據係模擬值（heap／uptime 會動；network／subsystem 用假值或「—」）。
- 右邊 JSON 直接改係**工作副本**；套用後只影響模擬器，要儲存設計版本／手動 copy 才入 repo。
- 真機 HW_CTL 需要 firmware 已包含 `action/hw_action`（fw `0ed125c` 之後）。
- view 內的 `重新載入` 只重讀 `ui_design/`；WebMaster 的設定／連線由外殼 top strip 處理。
