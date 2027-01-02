# UI 設計指南（`firmware/components/ui/lvgl/` 正式版 ＋ `web_tools/ui_design/` 工具工作區 ＋ `tools/ui_*`）

> **這一頁給誰**：要改 LVGL 畫面、但又唔想每次 rebuild／燒錄的人。
> **一句話**：UI 係**資料**（JSON）唔係 C；正式版本喺 **`firmware/components/ui/lvgl/`**（firmware build 唯一來源）；
> WebMaster 設計工作區喺 **`web_tools/ui_design/`**（工具側；同 firmware **完全獨立、唔共享**）。
> **狀態**：設計系統 v1（2026-12-05）已落地；pilot 頁 `settings`。LVGL runtime 係
> `docs/00_pm/display-lvgl-plan.md` 嘅 M2。
>
> **2026-12-17 用家定案（分家）**：舊 root `ui_design/` 已拆成兩邊——`firmware/components/ui/lvgl/`＝正式運行版本
> snapshot（`project.json`／`ui.json`／`theme*.json`／`icons.json`／`osd.json`／`actions.json`／
> `bindings.json`／`fonts/*.bin`／`pages/*.json`／`baseline.json`；**冇** `targets/`／`variants/`）；
> `web_tools/ui_design/`＝WebMaster 工具工作區（`targets/` HTML 設計項目、`variants/` 快照、工具 `pages/`
> 工作副本、themes／fonts；**唔會自動入 firmware**）。兩邊唔會互相讀寫；喺工具做好設計 → 用家揀邊份 →
> agent／人手抄 `targets/<name>/fw/*.json` 去 `firmware/components/ui/lvgl/pages/`（＋`project.json` pages）→
> `ui_spec.py check` → build。`tools/ui_*` **預設讀 `firmware/components/ui/lvgl/`**；工具工作區要 `--ui-dir web_tools/ui_design`。
>
> **位置（2026-12-17 用家跟參考專案擺法定案）**：`firmware/components/ui/lvgl/` **只係 UI 設計 data
> snapshot**（**唔係 IDF component**：冇 CMakeLists／唔編譯）；UI runtime／task／display wrapper 仍由
> **`firmware/components/tasks/lvgl_task/`** 一手處理；**冇** `components/sw/lvgl`／另開 tool component；
> LVGL 9.6 仍由 `tasks/lvgl_task/idf_component.yml` managed component fetch。

---

## 1. 三個檔案角色

| 位置 | 角色 | 邊個改 |
|---|---|---|
| **`firmware/components/ui/lvgl/`** | **firmware 正式版本 snapshot**（data only／非 IDF component；版面、文字、風格 token、字型、icon、action 名；build 唯一來源；**冇** targets／variants） | agent／人手由工具工作區揀稿抄入 |
| **`web_tools/ui_design/`** | **WebMaster 工具工作區**（HTML 設計 `targets/`、`variants/` 快照、工具 `pages/` 工作副本；獨立於 firmware；改動唔會自動入 build） | 你／WebMaster LVGL Studio |
| `tools/ui_fontbin.py` | 真機 `.bin` 字型解析（量度＋繪製）；預覽同 C 版共用同一份字型 | 唔使改 |
| `tools/ui_spec.py` / `ui_preview.py` | 驗證／基線／PNG 預覽 | 唔使改 |
| `firmware/components/ui/ui_app/` | **代碼**（runtime：JSON → LVGL；具名 action 實作） | 開發者（M2） |

**紅線**：`pages/*.json` 唔准寫程式碼。行為只可以引用 `actions.json` 嘅名；
資料只可以引用 `bindings.json` 嘅 key。所以設計檔可以熱載入、唔會跑爛部機。

---

## 2. 改一次畫面（5 步）

```bash
# ⓪ 工具工作區（WebMaster）：改 web_tools/ui_design/targets/<design>/…；定稿揀 targets/<design>/fw/*.json
#   抄去 firmware/components/ui/lvgl/pages/<page>.json ＋更新 firmware/components/ui/lvgl/project.json pages[]
# ① 改正式設計：firmware/components/ui/lvgl/pages/<page>.json、theme.json…（工具工作區檢查用 --ui-dir web_tools/ui_design）
# ② 驗證（幾何／token／字型／icon／action／binding／缺字；預設讀 firmware/components/ui/lvgl/）
python3 tools/ui_spec.py check

# ③ 預覽（同真機同一份字型；PNG 出 artifacts/ui_preview/）
python3 tools/ui_preview.py --scale 2                 # 全部頁
python3 tools/ui_preview.py --page settings --focus wifi_sw

# ④ 設計定稿 → 更新基線（之後 CI 擋漂移）
python3 tools/ui_spec.py baseline

# ⑤ 交收／CI
python3 tools/ui_spec.py check-baseline
```

- 預覽需要 Pillow（`pip install pillow`）；`ui_spec.py` 零依賴。
- 預覽器用**真機 `.bin` 字型**（同一個 line height 19），所以「爆框／缺字」喺設計階段就見到。
- 預覽器畫唔到：動畫、滾動、runtime 行為、同埋 `numS/M/L/XL`（LVGL 內建 Montserrat，
  預覽用近似字型，只可以當大概）。

---

## 3. 常見改動

| 想改 | 改邊度 | 注意 |
|---|---|---|
| 顏色／圓角／焦點框 | `theme.json` | 頁面只准引用 token；換 theme 頁面零改動（已用 dark theme demo 驗證） |
| 版面／文字 | `pages/<page>.json` | 座標 320×240；`ui_spec.py` 會擋爆界 |
| 新 icon | `icons.json` | 碼點要喺 `icons_16.bin` 覆蓋範圍內（validator 會查） |
| 新字 | `tools/ui_font_extend.py extend <base.bin> <out.bin> <ttf> <idx> <chars>` | 只要喺 `zh_hant_16.bin`／`zh_hant_12.bin` 子集入面；唔喺 → validator fail。用 `ui_font_extend.py` 補 glyph（保留舊 glyph＋kern；16px ofs_y=2、12px 自動對齊；zh_hant_12 `advance_width_format=1` 要 raw=px×16）；firmware／web_tools 兩份＋baseline 同步再 build |
| 新動作 | `actions.json` ＋ C 實作 | JSON 只寫名；缺 C 實作 = 開機大聲報錯（唔准靜默） |
| 新資料欄位 | `bindings.json` ＋ C resolver | 同上；`sample` 只係預覽用 |

---

## 4. 為什麼唔用 `.nct` 做 UI

`.nct`／`.nce` 係 WASM 沙箱模組，ABI v0 嘅 **host import 係 0 個**
（`docs/03_notes/ncm-contract.md` §5），冇 LVGL；而且 WAMR 係 test-only、release 完全冇。
要做 UI 等於重開一條 LVGL ABI，成本遠高於寫一個 JSON 解釋器。正路係
`docs/03_notes/ncm-loader.md` §1 嘅 **E（不編譯／資料驅動）**：設計檔＋runtime 求值器。

---

## 5. 檔案清單（會碰什麼）

| 檔案 | 角色 |
|---|---|
| `firmware/components/ui/lvgl/project.json` | display 尺寸、theme 綁定、字型、pages 清單 |
| `firmware/components/ui/lvgl/theme.json` | traework v1.0.0 token（13 色／radii／字級／focus） |
| `firmware/components/ui/lvgl/pages/*.json` | 頁面 widget 樹（schema v1，見 `firmware/components/ui/lvgl/README.md`） |
| `firmware/components/ui/lvgl/actions.json` / `bindings.json` | 設計↔C 嘅行為／資料契約 |
| `firmware/components/ui/lvgl/icons.json` / `fonts/*.bin` | 圖示碼點／真機字型（sha256 記在 baseline） |
| `firmware/components/ui/lvgl/baseline.json` | 設計基線（`ui_spec.py baseline` 生成；CI 比對） |
| `web_tools/ui_design/targets/<design>/` | WebMaster 設計目標（HTML＋`fw/*.json` 復現；工具側，唔入 build） |
| `tools/ui_fontbin.py` | LVGL bin 字型解析＋Pillow 繪製 |
| `tools/ui_spec.py` | 驗證器＋基線工具 |
| `tools/ui_preview.py` | JSON → PNG 預覽（320×240、2× 放大） |

---

## 6. 已驗證

2026-12-05（macOS、Pillow 12.3）：

- `ui_spec.py check` PASS（1 page／0 error／0 warning）；缺字 0。
- 字型實測：zh `lineH=19 ascent=15 descent=-4 bpp=4 cmap=1213`；
  icon `lineH=18 ascent=16 descent=-2 cmap=94`。
- 負面測試（故意改壞）：未知 token／幾何爆界／未知 action／未知 binding／缺字 —— 5 個全部擋到。
- theme 交換 demo：同一個 `settings.json`，只換 `theme.json` 就出 dark 版：
  ![theme 交換](assets/ui-theme-compare-2026-12-05.png)
- pilot 頁預覽：![pilot settings](assets/ui-pilot-settings-2026-12-05.png)

---

## 7. Runtime／多頁（2026-12-06）

- `firmware/components/tasks/display_task/nc_ui_spec.c` 係解釋器：pages 由
  `firmware/components/ui/lvgl/project.json` 的 `pages[]` 列出，`tools/ui_page_pack.py`（預設讀
  `firmware/components/ui/lvgl/`）build 時打包成 `nc_ui_pages_gen.c`（加頁＝加 JSON＋project.json 一行，唔使改 CMake／C）。
- 開機頁：FAT `/data/ui/start`（純文字 page id，dev）→ `project.start` → pages[0]。
- 單頁熱載入：FAT `/data/ui/pages/<id>.json` 按 mtime 重載當前頁；`/ui/start` 有變 → 1 秒內切頁
  （dev／自動化用）。
- 多頁 action：`page.enter`（`{"action":"page.enter","arg":"settings"}`）／`page.back`，
  history 最多 8 層；`nc_ui_exit()` = back。
- `status display.ui`：`page/pages/history/widgets/bind/reloads/errors`。
- 現有 8 頁（2026-12-20 RenderDock 搬入）：launcher（主頁）＋pixel_controller＋pixel_lab_pca/rgb/apa＋
  now_setting＋remote＋settings；ports／system 已移除。`pixel_controller` 仍用舊 CP 兩層輪式 harness；
  `now_setting`／`remote` 兩頁新增 C flow（channel／opt／sel／node list 第二層；state UI memory）；
  `pixel_lab_*`／`settings` 其他新頁動作只登記 placeholder（功能待補）。`nav kind:"row"`、scroll 子項
  可以超界；theme `numXL=48`（Montserrat 48）＋display sdkconfig 已開。

## 8. 旋鈕輸入（2026-12-06）

- 硬體：`ENC.GPIO.a=41/b=42/confirm=2/back=1`（typed `nc_enc_cfg_t`）。
- `drv_enc`：A/B any-edge ISR 4-state 解碼（`nc_enc_decode_step`）＋按鈕 30 ms debounce latch。
- display_task 映射：轉＝`nc_ui_focus_next`、confirm＝`nc_ui_confirm()`（卡→page.enter、
  按鈕→動作、switch→切換）、back＝`nc_ui_exit()`（= page.back）。
- `status display.input{en,edges,presses,longs,virt,raw,pos}`：`pos` ＝ **累計邏輯步數**
  （detent；invert／steps 已套，虛擬注入都計）；每次 `delta≠0` 會 log
  `ENC delta=%+d pos=%d`——對齊舊專案 `control_panel.py` 的 `enc_pos`＋`[CP] enc_delta pos=`
  （2026-12-08 補）。`/ui/start` dev 檔仍然保留做自動化測試。
- **control_panel 底部「計時」卡（2026-12-08 由示範變真）**：效果一直係用**步**（視覺幀）
  定義，實際時間 = **步數 × `system.json:frame_interval_ms`**（預設 20 ms）。
  label 顯示剩餘 `MM:SS`（每圈重數）、chip＝待機／倒數中／計時中、bar＝圈內進度；
  每 250 ms 由步數更新（秒變才重畫），每秒 log
  `計時：MM:SS（步 N/總 × ms = 總 X ms、mode Y）`。
  `status display.mode{steps,total,ms,elapsed_ms,total_ms}` 可以對數；冇 pixel 的
  build（weak 符號 NULL）保持示範值。頁面 JSON 新增 id `timer_val/timer_chip/timer_bar`。

## 9. Slider／編輯模式／dev action（2026-12-06）

- 新 widget `slider`：`{type:"slider", id, w,h, color,track,knob, bind:{value:"state:disp.brightness"},
  on_change:"brightness.set"}`；支援 nav kind `slider`。
- 旋鈕編輯：focus 到 slider → confirm 進入 edit（warning 色外框）→ 轉旋鈕 ±1 改值
  （每轉一次觸發 `on_change`，arg = 當前值）→ confirm 退出；返回鍵先退出 edit 再 page.back。
- dev 自動化：FAT `/data/ui/action`（純文字 `"action [arg]"`）1 秒內觸發具名 action，
  例 `brightness.set 40`／`page.enter remote`／`page.back`；只係開發／測試用。
- **亮度持久化**：`brightness.set` 會經 `nc_state`（NVS namespace `display`／key `bright`）落盤；
  reboot 保留。`driver.json:TFT.brightness` 只係第一次開機／NVS 未有值時的預設。
- 實測：`brightness.set 40` → `status display.bright=40`（LEDC PWM 真調光）；
  `page.enter remote`／`page.back` → page/history 正確。

## 10. Theme 熱載入／長按 Home（2026-12-06）

- FAT `/ui/theme.json`（或 `/ui/icons.json`）有變／刪除 → 1 秒內重載＋rebuild 當前頁；
  `ui.reload` action 亦會先重載 theme。`theme_dark.json` 係同 schema 的 dark 示範。
- 實測：上傳 `theme_dark.json` → `status display.ui.theme=traework-dark`、errors=0、draws 增加；
  刪檔 → 回復 `traework`。
- `page.home` action／長按返回鍵（≥700 ms）＝清 history、回 start page；
  `status display.input.longs` 計長按次數。

## 11. 字型／文字系統（2027-01-02 現況）

- 三顆字型：`zh`＝`zh_hant_16.bin`（16px）、`zh_s`＝`zh_hant_12.bin`（12px）、
  `icon`＝`icons_16.bin`。FAT `/data/ui/fonts/*.bin` 有就用（開機讀）；runtime 每秒睇
  mtime／size，有變、出現、刪除 → 重建 LVGL binfont＋rebuild 當前頁（三顆都有 watch；
  失敗保留舊字型）。
- 做法：讀檔入 buffer → `lv_binfont_create_ex`（static glyph load）→ free buffer；新字型
  成功先 swap，rebuild 後才 `lv_binfont_destroy` 舊字型（順序錯會 UAF）。FAT 檔壞 →
  明示 warn 再用內嵌；三顆任何一顆兩邊都載入失敗 → `nc_ui_init()` fail（fallback demo）。
- `status display.ui.font`：`"zh/icon"` 來源；新增 `font_s`：`zh_s` 來源
  （例 `font="embed/embed"`、`font_s="embed"` → `fat/fat`＋`font_s="fat"`）。
- **cmap lookup 要跟 LVGL**：`tools/ui_fontbin.py` 已照
  `get_glyph_dsc_id()`「第一個覆蓋 range 嘅 cmap 表就係唯一候選」語義；
  `font.has_char()`／`font.shadowed` 唔再係 union 表。`tools/ui_spec.py check` 會擋
  cmap 遮蔽，亦會掃 `lvgl_task` C runtime 非 log 中文字串，要求 zh／zh_s 兩顆都覆蓋。
- **動態文字來源**（唔係字型檔）：mode 名由 mode catalog（`/data/cache/modes.ncst`；
  本地 `/pixel/modes/*.json`＋`registry.json` 掃描，或 `0x3101`／`0x3107` / remote feed
  寫入）提供；頁面 title／desc／category 由 `ui.pages`／`ui.categories`（page meta）提供；
  links／routes／media 由 config／scan provider 提供。`ui_registry.ncst` 只係
  page metadata cache（可由 `/data/ui/pages/*.json` 重建），**唔係字型註冊表**，唔使燒錄。
- 真機缺字：`ui_spec.py check` 擋到靜態 layout／C runtime 字串；動態 mode 名如果含有
  字型冇嘅字，runtime `ui_warn_missing_glyphs()` 會 `ESP_LOGW`（同一字串只 warn 一次）。
- 實測（2026-12-06 舊機制）：上傳字型 → `font=fat/fat`、errors=0、draws↑；刪除 →
  `embed/embed`、errors=0；重開機仍按 FAT 有冇檔決定來源。2027-01-02 新增 zh_s watch／
  `font_s` 欄位；FAT 壞檔改為 warn＋內嵌 fallback（見 status §7.1004）。
  （同時修好：`page_reset()` 冇重設 `s_n_action_binds`，多次 rebuild 後 action 綁定表爆 24 條
  會令 launcher 8 個卡全部報錯——8 個 error 就係呢個 bug。）

## 12. `items` binding／list widget（2026-12-06）

- 新 widget `list`：由 **items provider** 生成列（每列 icon＋title＋chevron），每列自動加入 nav；
  `on_press` 寫 action 名或 `{action}`，每列自動用 `item.id` 做 arg。
- Providers（C 側 `nc_ui_data.c`；JSON 只寫名）：
  - `ui.pages`：build-time page meta（排除 launcher、按 meta.order）；**加頁自動入 launcher**。
  - `pixel.modes`：示範 provider（Solid/Breath/Wave/Rainbow/Zone）。
- launcher 已改成 list（所有頁自動生成）；pixel_controller 用 `pixel.modes` list；
  ports 頁用 `nc4.links`／`nc4.routes` list（真 config 資料）。
- validator：list 的 `items` 要喺 bindings.json 且 `type=items`；`page.enter` 喺 list 可以冇 arg。
- 自動化輸入 action：`ui.rotate N`／`ui.confirm`／`ui.back`（dev `/ui/action`）——可以完全冇手
  咁驗證 focus／list 導覽。
- 實測：launcher nav=8；`ui.confirm`（focus0）→ pixel_controller（nav=6、history=1）；
  `ui.back` → launcher（nav=8、history=0）；`ui.rotate 2`＋confirm → pixel_lab_pca。errors=0。

## 13. OSD overlay（2026-12-06）

- `osd.toggle` action（dev `/ui/action` 可用）：ON 後畫面頂部有 18 px OSD bar，
  三條進度（free heap／brightness／fps）由 pipeline 嘅 overlay stage 合成；OFF 即清。
- `status display.osd/osd_n`；pipeline `stages` 字串尾會多 `overlay`。
- OSD 係獨立 layer（UI 側雙緩衝＋LVGL top layer 文字），同 page 內容無關；page 切換／熱載入都唔影響。
- 文字列：`OSD heap 81K bright 100% fps 11`（top layer）；開關狀態寫 NVS，reboot 自動恢復。

## 14. Light／Dark 主題切換（2026-12-06）

- 兩份 theme 都內嵌：`theme.json`（traework light）＋`theme_dark.json`（traework-dark）；
  `theme.toggle`／`theme.set light|dark` 即時重載＋rebuild，**偏好寫 NVS**（`display/theme`），reboot 保留。
- 設定頁有「切換主題」同「OSD 顯示」button（nav 可旋鈕選到）；dev `/ui/action` 亦可
  `theme.toggle`／`osd.toggle`。
- FAT `/ui/theme.json` 有檔時仍優先（上傳第三方主題）；刪檔後回復內嵌偏好。
- `status display.ui.theme`／`theme_mode`；實測 light→dark→reboot 仍 dark→`theme.set light` 回復。

## 15. OSD 設計資料（`osd.json`，2026-12-06）

- OSD 外觀唔再硬寫：`firmware/components/ui/lvgl/osd.json`（內嵌）＋FAT `/data/ui/osd.json`（熱載入，1 秒內）。
  欄位：`align`（top／bottom）、`x`／`y`／`w`／`h`、`bg`／`fg`（theme token 或 `0xRRGGBB`）、
  `prefix`、`fields`（`heap`／`bright`／`fps`，最多 3）、`bars`、`bar_colors`。
- runtime：top-layer 文字列＋pipeline overlay bars 都跟配置重建；theme 換色後會重新解析 token。
- `status display.osd_gen`（已套用配置版本）／`osd_h`；dev `/ui/action` `osd.toggle` 開關。
- 實測：toggle→h=18；上傳 bottom／h=24／fields=bright,fps → 1 秒內 osd_gen+1、h=24、errors=0；
  刪檔 → 回內嵌 h=18、gen+1；無效 JSON 保留舊配置。

## 16. List 動態 provider／滾動／第 10 頁（2026-12-06）

- items providers 擴充（`nc_ui_data.c`， runtime 讀 config）：
  - `nc4.links`：`system.json` 的 `nc4.links[]`（name／kind／index／enable／managed）。
  - `nc4.routes`：`nc4.routes[]`（in → out，多個 out 用逗號）。
- 新頁 `ports`（線路／路由）：兩個 list 疊喺同一頁；加咗 `project.json` 一行即自動入 launcher，
  **唔使改 launcher JSON**（items provider 自動列出）。
- list widget 加 `scroll`；頁面 h 固定時可以滾動。nav 焦點轉到畫面外嘅 row 會
  `lv_obj_scroll_to_view()` 自動滾入視野（launcher 10 頁用）。
- 實測：pages=10、launcher nav=9；`page.enter ports` nav=5（links1＋routes3＋back）、
  widgets=3、history=1、errors=0；`ui.rotate 8`＋confirm 由 launcher 直接入 ports。

## 17. UI rebuild 自測／soak（2026-12-06）

- dev action `test.pages N`：**非阻塞**自測——每 tick rebuild 一頁，連續 N 輪（全部頁面），
  完成後還原原本頁；`status ui.selftest_pages/selftest_fails/selftest_left`。
- 為何非阻塞：同步版 200 次 rebuild 塞住 UI loop >5 s → task watchdog reboot（實測 `rst=6`）。
  改成每 tick 1 頁後 50 輪（700 頁累計）完成、0 fail、0 error、heap 穩定、`rst` 不變。
- 工具：`python3 tools/ui_soak.py --port … --addr 0x9830 --cycles 20`
  （自動上傳 `/ui/action`、poll 到完成、比對 heap/errors/drops/rst，PASS/FAIL）。
- 呢個 soak 針對 page rebuild（widget／binding／nav／list）；theme／font 另有非阻塞 soak：
  - `test.themes N`：換 theme＋rebuild（**唔寫 NVS**），status `selftest_themes/selftest_theme_left`。
  - `test.fonts N`：重建 binfont（內嵌或 FAT）＋rebuild，status `selftest_fonts/selftest_font_left`。
- 兩者都係每 tick 做一次：同步版 `test.fonts 30` 實測 **task watchdog reboot（rst=6）**；
  改非阻塞後 50 次完成、0 fail、PSRAM 完全回到 baseline（8,242,544 B，冇漏）。
- `test.input N`：輸入路徑 soak——每 tick 一個 step（home→rotate→confirm→back），
  逐頁經 list nav 入頁再返回；status `selftest_inputs/selftest_input_fails/selftest_input_left`。
- `test.osd N`：OSD 開關 soak（volatile，唔寫 NVS）；status `display.osd_soak/osd_soak_left`。
  OSD OFF 會釋放 buffer＋top layer（約 23 KB heap 還原）；40 次開關後 heap Δ−108 B、PSRAM Δ0。
- `test.slider N`：slider edit 路徑 soak——載入 control_panel → confirm 入 edit → 轉 ±5 →
  confirm 退出，重複 N 次後還原亮度；soak 期間 `brightness.set` 用 **volatile**（唔寫 NVS）。
  status `selftest_sliders/fails/left`。實測 23 次：fails0、brightness 保持 40%、reboot NVS 仍 40%。
- `tools/ui_soak.py --kind pages|themes|fonts|input --cycles N` 會自動比對
  heap／PSRAM／errors／drops／rst。

## 18. Chart widget／第 11 頁 system（2026-12-06）

- 新 widget `chart`：LVGL line chart；`source` 係數值 binding key（例 `sys.heap`）、
  `div`（raw ÷ div，heap bytes→KB）、`points`、`range_max`。
- 每次 `update.every` tick 推一個 sample（`lv_chart_set_next_value`）；只食 data key，
  同 label／switch／slider 一樣係設計↔資料分離。
- 新頁 `system`：heap 歷史 chart＋節拍／開機秒；加 `project.json` 一行即自動入 launcher（11 頁）。
- validator 檢查 chart source 係已登記、非字串／items 嘅數值 key；preview 畫 grid＋曲線佔位。
- 實測：boot pages=11／launcher nav=10；`page.enter system` nav=1、widgets=3、errors=0；
  6 秒內 draws 59→125（chart 持續更新）、drops=0。
