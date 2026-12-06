# UI 風格提案：三個參考系的落地設計（2026-12-06）

> **這份是什麼**：用家提供三個「有特色、設計得不錯」的專案做參考，要求按它們的風格設計。
> 我們把它們各自的視覺語言抽出來，落成 **320×240、繁體中文、可行到 LVGL 的 HTML 設計稿**，
> 每系 2 頁（主頁＋設定／狀態），已存成 WebMaster LVGL Studio 的「設計項目」，
> 可以直接在 WebMaster 的 `/#lvgl` 預覽、修改、比較。**原創設計，只借鑒風格語彙，無抄襲版面／素材。**

![三系主頁對比](../assets/ui-style-proposals-2026-12-06.png)

> **2026-12-06 工作模式**：工具**左右都顯示同一份 HTML 設計**——左邊可操作模擬（focus／
> 四個操作）、右邊設計目標預覽／編輯；頂部「設計項目」下拉揀風格（一個項目＝一個完整設計）。
> 先用 HTML 改好風格，之後才逐頁翻譯去 `ui_design/pages/*.json`／C。
>
> **2026-12-06 決定**：用家選咗 **RenderDock 玻璃膠囊**。目前項目 **8 頁**：
> `home`＝**控制台選單**（★ 主控／開機進入；滾動選單，**第一項＝控制面板**），其餘分頁
> `control`（控制面板·輪式：**iOS 輪式模式選擇**（上一個／游標／下一個；每行左邊灰點、選中才綠；
> ＋**iOS 日期輪**（中心大字、上下細字變暗；中心點自然向外、上下點向內收；每個行大小量度
> 最長模式名做固定欄寬 → 文字長短唔會推走原點；唔再用膠囊、中心用左右貫穿漸變帶）＋
> **亮度 0–31 逐格（31 格）**＋計時進度條；
> 兩段式：選外框→確認入調整→旋鈕改待選值（綠點留在運行模式）→**確認才切換**）／
> `control-list`（控制面板·列表，上一版保留）／
> `pixel`（Pixel 實驗）／
> `lab`（PixelLab RGB·APA·PWM）／`network`（網路／ESP-NOW）／`remote`（遠端遙控）／
> `status`（系統狀態）／`settings`（設定）。
> 每頁都可以用 `★ 設為主控` 變成開機頁；**UI 上冇返回掣**（返回係機身操作），標題置中；
> 模擬器操作只有四個（旋鈕◀／▶、確認、返回），唔用滑鼠點擊。

![RenderDock 目前 8 頁（home 選單第一項＝控制面板）](../assets/ui-renderdock-pages-2026-12-06.png)

| 設計項目（`ui_design/targets/`） | 分頁 | 參考 |
|---|---|---|
| `renderdock-glass`（RenderDock 玻璃膠囊） | `home` 主頁 · `status` 系統狀態 | [RenderDock](https://github.com/JarnoNiu/RenderDock)（macOS render 監控） |
| `ashare-amoled`（A股 AMOLED 看板） | `home` 主頁·行情 · `settings` 設定 | [A股看板](https://github.com/Hunter-Han-SF/ESP32-S3-Touch-AMOLED-A-TradingView) |
| `dumpling-jade`（餃子游 青玉金） | `home` 主頁 · `settings` 設定 | [餃子游](https://github.com/alvin-whn/dumpling-go) |

次頁：![三系次頁對比](../assets/ui-style-secondary-2026-12-06.png)

---

## A. RenderDock 玻璃膠囊

**參考語彙**：macOS 原生浮動 panel；深色玻璃卡（半透明＋極細 1px 描邊）、
24 px 圓角、薄荷綠＝進行中／琥珀＝暫停／藍＝佇列；小寫圓點＋狀態 chip；
分段 pip 顯示工作量；扁平進度條；底部 4 格系統指標＋迷你 sparkline；數字用等寬字。

| 色彩 | 值 |
|---|---|
| 底 | `#07080c` ＋ 紫/綠 radial glow |
| 玻璃卡 | `rgba(18,23,34,.80)`、描邊 `rgba(255,255,255,.08)` |
| 主（執行） | `#3ddc97`（暗 `#63d8a6`） |
| 次（編碼／資訊） | `#42c2ff` |
| 暫停 | `#f5a83c` |
| 記憶體 | `#b18cff` |
| 主文字／弱文字 | `#e9eef7` / `#8b95a8` |

**節奏**：卡片內 2–3 px 細行距、8 px 卡內距、chip 8 px 字；數字 13 px 粗等寬；
標題 12.5 px 700。所有「狀態」都用「圓點＋同色半透明 chip」表達。

**我們的落法**：`home`＝渲染任務卡（Pixel 主鏈／Show 佇列）＋底部 CPU/Heap/PSRAM/Temp；
`status`＝管線四段（效果→配對→編碼→輸出）＋最近完成清單。
**LVGL 落地**：需要「半透明卡＋描邊」（obj bg_opa／border）、圓角、progress bar、
小 svg 走勢→可用 `chart` 或自繪；等寬數字需要新的 **mono 字型**（或 zh 16 內已有数字，夠用但唔等寬）。

---

## B. A股 AMOLED 純黑行情

**參考語彙**：480×480 純黑 AMOLED；高對比白字；**紅漲綠跌**的大號等寬數字（14 px+）；
每行「名稱＋代碼 → 迷你走勢 → 現價＋漲跌幅」；細 1 px 分隔線；底部 5 個 tab＋
同色底線；設定頁用「彩色 group label（紫／藍／琥珀）＋行＋右側值＋›」的分組列表。

| 色彩 | 值 |
|---|---|
| 底 | `#000000` |
| 主文字／弱 | `#f2f4f6` / `#8b929c`（次要 `#7f858e`） |
| 漲（危險／警示） | `#ff5a6e` |
| 跌（安全） | `#35c98b` |
| 資訊藍 | `#8fc9ff` |
| 分組：紫／藍／琥珀 | `#a78bfa` / `#4a9eff` / `#f0b35a` |
| 分隔線 | `#15181d` |

**節奏**：行高約 40 px（含 2 px 上下 padding）、數字右對齊；tab 8.5 px；
色彩**只出現在數字、走勢、分組 label、tab 底線**，其他一律黑白灰。

**我們的落法**：`home`＝把「主頁儀表」做成行情：Pixel 幀率／Heap／PSRAM／節拍四行，
各帶紅綠走勢＋大號數字＋漲跌幅（把「上升」對應好／壞的語義講清楚）；
`settings`＝A股分組設定頁（顯示／連接／燈效 三組）。
**LVGL 落地**：純黑底 already；需要「彩色 group label、行分隔線、右對齊值」——
現有 JSON spec 的 list/row 可以砌；走勢用 `chart`（帶顏色）；等寬數字同上。

---

## C. 餃子游 青玉金

**參考語彙**：466×466 圓屏 AMOLED；墨黑底＋**青玉綠**面板＋**奶油金**按鈕；
金色「餃」護符 emblem；大圓形操作鍵（中央 play／mic）；上下 pills
（已連接／電量）、底部兩個 pill 按鈕；設定頁＝**彩色圓形入口矩陣**＋奶油金「返回」pill。

| 色彩 | 值 |
|---|---|
| 底 | `#040605`（radial 青綠） |
| 青玉面板 | `#1c352c`／`#14251f`、描邊 `#2f5246` |
| 奶油金 | `#f4e7c4` → `#e6d3a4` |
| 金 | `#d5b46a`（描邊／emblem） |
| 文字 | `#f2ead6`、弱 `#9fb8a8` |
| 彩色圓 | 藍 `#3466a8`／綠 `#2a6a56`／玫紅 `#8a2f57`／橙 `#b56a32`／黃 `#c2a23c`／青 `#6fb8c9` |

**節奏**：大字距標題（0.12 em）、圓形元素直徑 72 px、pill 高度 28–30 px、
所有圓形入口「同尺寸、同色階（徑向高光在左上）」；只用青玉／奶油／金三主色系，
彩色圓只出現在設定入口。

**我們的落法**：`home`＝青玉面板（燈鏈／效果／亮度 三個 pill 列）＋奶油金「實時渲染」
大圓鍵＋底部「時鐘／設定」pills；`settings`＝六個彩色圓形入口（亮度／音量／網絡／
燈效／時間／關於）＋奶油金返回 pill。
**LVGL 落地**：需要**圓形按鈕**（radius=50%＋背景色）、**漸層**（linear/radial gradient）、
**pill 按鈕**；現有 spec 只有 button/obj 圓角，要加 gradient 與「圓形 + icon」樣式；
中文字 16 px 可，但「實時渲染」用 11.5 px 需要細一級字型（或 16 px 簡化字數）。

---

## 怎麼在工具裡看／改

1. `./web_tools/web.sh`（或已開著的 http://127.0.0.1:8011/#lvgl）
2. 右邊預覽 header 的「設計項目」選單揀上面三個之一；「分頁」選 `home`／`status`／`settings`
3. 按模擬器 header 的 `✎ 編輯` 可以直接改 HTML（1.2 s 自動儲存／Ctrl+S），
   改完按 `◱ 預覽` 即時看

## 下一步建議

1. **方向已選 RenderDock**；下一步把它落成 `ui_design/pages/*.json`＋theme token，
   跑 `ui_spec check` → build → 上板（主控畫面／分頁角色一齊對應 `project.json.start`）。
2. 三個方向都各有 1–2 個「LVGL 目前 spec 未支援」的點（見上：mono 數字、漸層、
   正圓按鈕、彩色 group label）；揀定方向後我可以先補 spec／widget，再實作。
3. 這些 HTML 稿係設計目標（唔入 build）；`ui_design/targets/` 可以入 git 做版本比較。
