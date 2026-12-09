# UI／顯示功能總覽（2026-12-06）

> 2026-12-09：component `display_renderer` 改名 `sw/tft`；`nc_renderer_*` → `nc_tft_*`（下文歷史名稱保留）。


> 呢份係「一次過建立咗啲乜、點樣組合配置」嘅總表。權威現況仍然係
> [`status.md`](status.md) §7.58x–§7.61x；設計 schema 見 [`../02_guides/ui-design.md`](../02_guides/ui-design.md)、
> [`../../ui_design/README.md`](../../ui_design/README.md)；管線見 [`../03_notes/display-pipeline.md`](../03_notes/display-pipeline.md)。

## 1. 硬體／板

| 項 | 值 |
|---|---|
| 板 | ESP32-S3 Control-Panel-F（cid 0x9830） |
| 面板 | ST7789 240×320 SPI（rot90 → 320×240 view）、80 MHz mode0 |
| 背光 | GPIO10，LEDC PWM 5 kHz／10-bit（失敗 fallback GPIO 兩級） |
| 旋鈕 | A=41／B=42、confirm=2、back=1；ISR 正交解碼＋30 ms debounce＋長按 700 ms |
| 顯示路徑 | LVGL flush → tile ring（3 格）→ stage 鏈 → `display_renderer` → SPI |

## 2. 11 頁（`ui_design/pages/`，全部可 FAT 熱載入）

| # | page id | 標題 | 內容／資料 |
|---|---|---|---|
| 0 | `launcher` | 首頁 | `ui.pages` list 自動生成（加頁自動出現；list 可滾動） |
| 1 | `settings` | 系統設定 | Wi-Fi switch、hostname／fw／IDF／MAC、切換主題、OSD 顯示 |
| 2 | `control_panel` | 控制面板 | 亮度 slider（真 LEDC PWM＋NVS）、節拍／開機／heap |
| 3 | `pixel_controller` | Pixel 控制 | `pixel.modes` list（子系統未編，誠實標示） |
| 4 | `pixel_lab_rgb` | PixelLab RGB | 設計版／未啟用 |
| 5 | `pixel_lab_apa` | PixelLab APA | 設計版／未啟用 |
| 6 | `pixel_lab_pca` | PixelLab PWM | 設計版／未啟用 |
| 7 | `now_setting` | ESP-NOW 設定 | 設計版／未啟用 |
| 8 | `remote` | 遠端遙控 | 設計版；link 數由 `net.links` 顯示 |
| 9 | `ports` | 線路／路由 | **真 config**：`nc4.links`＋`nc4.routes` list |
| 10 | `system` | 系統狀態 | **即時 chart**：free heap 歷史＋節拍／開機秒 |

## 3. Widget／binding 能力

| widget | 重點 |
|---|---|
| `screen`／`obj`／`label`／`icon` | theme token、radius、border、bind text（`%s` fmt） |
| `switch` | bind checked、on_change action（wifi.toggle） |
| `slider` | bind value、on_change 傳值、旋鈕 edit 模式 |
| `bar`／`arc` | bind value |
| `button` | kind primary/secondary/danger、on_press action |
| `list` | `items` provider、自動 nav、自動 item.id arg、`scroll`、on_press |
| `chart` | `source` 數值 key、`div`、`points`、`range_max`、持續 sample |

- items providers：`ui.pages`（build meta）、`pixel.modes`、`nc4.links`、`nc4.routes`。
- actions：`wifi.toggle`／`ui.reload`／`page.enter`／`page.back`／`page.home`／
  `brightness.set`／`theme.toggle`／`theme.set`／`osd.toggle`；dev 模擬：`ui.rotate/confirm/back`、
  `test.pages/themes/fonts/input/osd/slider`。

## 4. 熱載入／持久化矩陣

| 項目 | 熱載入 | 備註 |
|---|---|---|
| 頁面 JSON | ✅ FAT `/ui/pages/<id>.json`（1 s watch）／`/ui/start` 切頁 | dev `ui.action` |
| theme／icons | ✅ FAT `/ui/theme.json`／`icons.json`（1 s watch、刪除都回復內嵌） | light／dark 內嵌＋NVS 記住 |
| 字型 | ✅ FAT `/ui/fonts/zh_hant_16.bin`／`icons_16.bin`（1 s watch） | rebuild 後先 destroy 舊字型 |
| OSD | ✅ FAT `/ui/osd.json`（1 s watch）；設計檔 `ui_design/osd.json` | 幾何／欄位／顏色／bars |
| 亮度 | NVS（`display/bright`）reboot 保留；config `TFT.brightness` 只係預設 | UI slider／action |
| OSD 開關 | NVS（`display/osd`） | ON 才 allocate（OFF 釋放 ≈23 KB heap） |
| theme 模式 | NVS（`display/theme`） | FAT theme 有檔時優先 |
| pipeline stage 鏈 | ❌ 要改 `driver.json:TFT.pipeline`＋reboot | 8 個 config stage＋overlay |
| TFT 幾何／mapping | ❌ config＋reboot | descriptor＋board override |

## 5. 輸入模型

| 實體 | 行為 |
|---|---|
| 轉旋鈕 | 非 edit：focus 下一個（list 會 scroll into view）；edit（slider）：±1 改值＋觸發 on_change |
| confirm | slider：入／出 edit；switch：切換；卡／list row／button：click（行 item.id 做 arg） |
| back 短按 | edit 先退出；否則 page.back（history 8 層） |
| back 長按 700 ms | 清 history 回 launcher（Home） |

## 6. 驗證／工具

```bash
# 建置／上板
IDF_PATH=~/esp/esp-idf python3 make.py build ESP32-S3-Control-Panel-F --project ESP32-S3-Control-Panel-F
# gate
python3 tools/ui_spec.py check && python3 tools/ui_spec.py check-baseline
bash tools/hosttest/run_all.sh
python3 tools/board.py check
# 板子 soak（非阻塞；kind=pages/themes/fonts/input/osd/slider）
python3 tools/ui_soak.py --port /dev/cu.usbmodem11201 --addr 0x9830 --kind pages --cycles 20
```

實測（fw `060ec88`／app `68df27fd`）：
- boot：pages=11、launcher nav=10、theme=traework、font=embed/embed、bright=100、osd=0、errors=0、drops=0。
- `pages` 50 輪／700 頁：0 fail、0 error、heap 穩定、rst 不變。
- `themes`／`fonts` 各 50 次：0 fail；PSRAM 8,242,544 B 完全回到 baseline（binfont 零漏）。
- `input` 40 輪、`slider` 23 次、`osd` 40 次：0 fail、PSRAM Δ0、heap 幾乎全還。
- `system` chart：6 s 內 draws 59→125、drops=0。

## 7.5 WebMaster LVGL Studio（2026-12-06）

- WebMaster 的「LVGL」rail ＝ SPA 內的 `#lvgl` view（**唔係獨立頁／iframe**）：
  頂部「設計項目（風格）」**下拉選單**（一個風格一個項目，切換時模擬器＋設計目標一齊切）；
  頂部「設計項目」下拉（一個風格＝一個項目，切換時左右同步）；左邊＝**設計模擬器**
  （HTML 設計稿＋focus／旋鈕導覽，可操作），右邊＝**HTML 設計目標**（320×240 預覽／編輯）。
  先用 HTML 改好風格，之後 agent 逐頁翻譯去 `ui_design` → build／上板。
- 右邊**預設 HTML 預覽**（設計稿固定坐喺「設計目標」位置，唔浮動）：320×240；
  **多個設計項目**（一整個設計；唔同風格各自一個項目），每個項目**自己一組分頁**；
  預覽 footer 有 `＋ 項目`；按模擬器 header `✎ 編輯` 切去寫 HTML／CSS（CodeMirror）；
  改完 1.2 s 自動儲存（Ctrl/Cmd+S 即刻存）→ `ui_design/targets/<項目>/`（**唔入 build**）。
- **分頁角色**：`role=home`（主控畫面／開機預設進入）／`role=page`（分頁）；一個項目只有
  一個主控，可以係任何一頁（例如播放器）；`★ 設為主控` 即時切換。
- **冇 UI 返回掣**：返回係實體操作（旋鈕按鍵），分頁標題置中、唔畫「‹ 返回」。
- **工具定位**：呢個 view 係「設計＋模擬器」工具，**唔負責 firmware 整合**；左右都顯示同一份
  HTML 設計（左可操作、右可編輯），改好之後下一步才翻譯去 `ui_design/pages/*.json`／C。
- 模擬器 header 的 `⇄ JSON 設計` 切回原本功能：頁面 JSON 編輯／元件樹／設計版本
  （快照 → `ui_design/variants/`）。
- 用返外殼的 bench token 同元件（`.card`／`.btn`／`.chip`／`.sel`／CodeMirror），
  **共用** top strip 連線狀態、底部終端（真機送出會 log）同「活動」分頁。
- 底部兩組操作**分開**：模擬 UI（只影響 canvas）／真機硬件（經既有 `0x1401 HW_CTL`
  操作實板；連模擬裝置時 disabled）。
- 檔案：`static/js/78-lvfont.js`（字型）＋`static/js/79-lvgl.js`（view）＋`index.html`
  內的 markup／CSS；舊 `/lvgl` 307 → `/#lvgl`。
- 詳見 [../02_guides/lvgl-studio.md](../02_guides/lvgl-studio.md)。

## 8. 未做（可選下一批）

- async DMA 輸出（P3；目前 sync submit，producer／consumer 已分 thread 重疊）。
- list runtime refresh（config 改仍然要 reboot；items provider 已 runtime 讀 struct）。
- chart 多 series／時間軸 label；OSD 多行／自訂格式。
- pixel／ESP-NOW／PCA9685 子系統頁只係設計版（本 project 未編該等子系統）。
- touch（硬體冇）、直接編輯 config 嘅 UI。
- LVGL Studio 只覆蓋目前 widget 子集；未有 flex/動畫真正 scroll、未做「直接套用去 FAT/repo page」。
