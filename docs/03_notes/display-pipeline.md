# 顯示緩衝管線（LED 式「buffer 層層傳遞＋效果器」）— 2026-12-06 P1 落地

> 2026-12-09：component `display_renderer` 改名 `sw/tft`；`nc_renderer_*` → `nc_tft_*`（下文歷史名稱保留）。


> 用家定案：「參考 LED 的做法，完全透過緩衝區來傳遞，也是分開幾層來完成渲染，
> 只需要知道傳遞過來的緩衝就可以了，其他處理應該像效果器一樣處理完後傳遞過去。」
> 計劃／里程碑：[`docs/00_pm/display-pipeline-plan.md`](../00_pm/display-pipeline-plan.md)。

## 0. TL;DR

```
LVGL flush（partial 20 行、draw buf 已按 area 重排）
   │ copy 到 tile slot（唔出 panel）
   ▼
nc_disp_q：3 格 SPSC 環（header 32 B＋payload 12.8 KB；seq／FIFO／背壓）
   │ 獨立 loop 消費
   ▼
stage 鏈（in-place、只收 buffer）：
   · stage.fmt          RGB565 LE → panel descriptor 格式（ST7789 → BE）
   · stage.brightness   γ／亮度 LUT（100% = no-op；效果器示範）
   ▼
nc_renderer_submit({pixels, x,y,w,h, format})
   │ renderer 只認 buffer＋rect＋format；格式唔配就拒絕
   ▼
ST7789
```

## 1. 三層責任

| 層 | 檔案 | 知咩 | 唔知咩 |
|---|---|---|---|
| UI 生產 | `lvgl_task/nc_lvgl_task.c`（`display` loop） | LVGL、UI spec | panel／總線／stage 實作 |
| 緩衝／效果 | `display_pipeline/`（`nc_disp_q.c`、`nc_disp_stage.c`、`nc_disp_pipeline.c`） | tile buffer、seq、stage 鏈 | LVGL、panel descriptor、總線 |
| 輸出 | `display_renderer/nc_renderer.c`（`display_out` loop） | buffer＋rect＋format；descriptor regs／window／背光 | LVGL、stage、UI |

- **UI loop**＝生產者：flush callback 只做 `copy + commit`，之後即刻 `lv_display_flush_ready`。
- **輸出 loop**＝消費者：`next → run_stages → nc_renderer_submit → release`；與 UI 重疊（同一 task 兩個 FreeRTOS loop）。
- **renderer 唔再 swap／轉格式**：`nc_renderer_submit()` 只收已處理好嘅 buffer；`format` 同 panel
  descriptor 唔配就 `ESP_ERR_INVALID_ARG`（唔會靜默轉）。

## 2. 環（`nc_disp_q`）語義（同 LED `nc_pixel_q` 對齊）

- 一格 = header（`seq/ts/x/y/w/h/stride/fmt/bytes`，32 B）＋payload（offset 64；12,800 B）。
- **SPSC、嚴格 FIFO**：seq 由 1 單調遞增；consumer 一定要逐格取（唔會跳格）。
- **環滿＝背壓**：`pipeline_begin()` 會等（200 ms deadline）；timeout 回 NULL → 呼叫端大聲報錯
  ＋計 `drops`（唔可以靜默丟格，同 LED 2026-12-01 用家定案一致）。
- 單一生產者／單一消費者，狀態用 atomic；commit 會 `xTaskNotifyGive` 輸出 loop（5 ms 安全網）。

## 3. Stage 契約（同 LED 效果器同一精神）

```c
typedef struct nc_disp_stage {
    const char *name;
    bool (*process)(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload);
    ...
} nc_disp_stage_t;
```

- 只收 `(frame, payload)`；payload = `f->bytes`；**in-place**。
- 唔准：`malloc`、IO（log／driver／FS）、開 task、改幾何（x/y/w/h）。
- 可以改 `f->fmt`（格式轉換 stage）；處理完只係「交下一層」——下一層再係同樣介面。
- 新增效果＝新增一個 `process` ＋ 一條 `nc_disp_stage_t`（之後由 config 揀，見計劃 P2）。

### 內建效果庫（2026-12-06 一次過建齊；等 config 揀鏈）

| stage | 初始化 | 作用 | host test |
|---|---|---|---|
| `fmt` | `nc_disp_stage_fmt(target)` | RGB565 LE↔BE，更新 `f->fmt` | ✔ |
| `brightness` | `nc_disp_stage_brightness(%)` | 每通道 LUT 亮度（100=no-op） | ✔ |
| `gamma` | `nc_disp_stage_gamma(γ×100, 亮度%)` | pow 曲線（γ 0.2..3.0） | ✔ |
| `contrast` | `nc_disp_stage_contrast(%)` | 對比（100=原值） | ✔ |
| `gain` | `nc_disp_stage_gain(r%,g%,b%)` | 每通道增益（tint 都靠佢） | ✔ |
| `posterize` | `nc_disp_stage_posterize(step)` | 色階量化（5-bit 單位） | ✔ |
| `invert` | `nc_disp_stage_invert()` | RGB565 xor（唔理 LE/BE） | ✔ |
| `fill` | `nc_disp_stage_fill(565色)` | 全 tile 填色（除錯／底色） | ✔ |
| `border` | `nc_disp_stage_border(色,寬,畫面w,h)` | 畫面邊框（只畫掂到邊緣嘅 tile） | ✔ |
| `overlay` | `nc_disp_stage_overlay(src,w,h,x,y,fmt,alpha)` | RGB565 layer alpha 混合＋clip | ✔ |
| `checksum` | `nc_disp_stage_checksum()` | 逐 byte 加總（驗 buffer／debug） | ✔ |

全部 in-place、尊重 frame 的 `fmt`、唔准 malloc／IO／改幾何。測試：`disp_pipeline_test` 53/53。
### 配置（P2-b ✔ 2026-12-06）

`driver.json:TFT.pipeline` 直接寫 stage 鏈（array 次序＝執行次序）、`slots`、`tile_lines`；
FAT `/data/config/driver.json` 覆蓋＋reboot 即生效，唔使 rebuild。例：

```json
"pipeline": { "slots": 3, "tile_lines": 20,
  "stages": [ {"stage":"fmt"}, {"stage":"brightness","percent":80},
              {"stage":"gamma","gamma":220,"brightness":100},
              {"stage":"border","color":63488,"width":2} ] }
```

`status display.pipe` 會回報 `lines`／`slots`／`stages`（例 `fmt,brightness,gamma,border`）。
未知 stage／參數超範圍 → config invalid＋開機 log；有效 stage 照用（`errors` 計數）。
實測：FAT driver.json 寫 5 個 stage（fmt/brightness80/gamma220/contrast110/checksum）、
slots 2、tile 16 → reboot 後 `pipe.lines=16 slots=2 stages=...`、`waits=4`、`drops=0`、UI errors=0；
刪檔 reboot 回復預設 `fmt,brightness`。

## 4. Renderer 只認 buffer

```c
typedef struct {
    const void *pixels;
    uint16_t    x, y, w, h;
    uint8_t     format;     // nc_render_fmt_t
} nc_renderer_frame_t;
esp_err_t nc_renderer_submit(const nc_renderer_frame_t *frame);
```

`submit` = 驗 format／邊界 → `CASET/RASET` → `RAMWR`＋像素；panel 語義仍然由 descriptor 決定。
`nc_renderer_draw_bitmap()` 已移除（舊路徑）；LVGL 唔再直接 call renderer。

## 5. P1 實測（Control-Panel-F、ST7789 320×240、fw `bcc8eef-dirty`／app `868dcae0`）

| 項目 | 結果 |
|---|---|
| build | 1,404,832 B、0 warning |
| host | `disp_pipeline_test 32/32`（環 FIFO／背壓／重入、stage fmt／brightness／鏈）＋`renderer_test 72/72`＋`i80_backend_test 22/22`；run_all 36 支 |
| 靜態頁 | `pipe.en=1 slots=3 payload=12800；puts=12 cons=12 drops=0 waits=0 fail=0`；`draws=12 px=76800 fail=0`；stage avg 150 µs／tile、out avg 1,935 µs／tile |
| 動態頁（熱載入 uptime binding） | `fps=1`、puts／cons 每幀同步增加、drops=0；UI `errors=0` |
| 資源 | heap 100,863 B（LVGL buffer 25.6 KB＋tile ring 38.6 KB）、bss 90,960 B；LVGL partial 20 行 |
| 回歸 | 中文 settings 頁正常；刪 FAT page＋reboot 回復 embed |

**教訓**：新增第二個 loop 要改 `.nloops`（原本 hardcode 1）——否則只有生產者 loop、環即刻滿、
所有 tile 被丟（今次真機 log `顯示環滿` 即刻抓到）。

## 6. 未做（P2／P3）

- stage 由 config 揀（現在固定 fmt＋brightness 100%）、γ／dither／invert 效果、overlay 合成層。
- async SPI DMA：submit 返嚟即刻 release（同步）；下一步 DMA 完成才還格（多格 flight）。
- full-frame 模式（完全無撕裂）、frame pacing、fps／latency 量測。
- 顯示 render 與 pixel render 共用節拍／背壓策略。

## 7. 可調背光（2026-12-06）

- renderer install 時對 `wiring.TFT.GPIO.bl` 配置 **LEDC PWM**（5 kHz、10-bit，GPIO10）；
  失敗先用 GPIO 開／關（log 明示 `pwm=0`）。`driver.json:TFT.brightness` 0–100 開機預設。
- API：`nc_renderer_set_brightness(%)`／`brightness()`／`pwm_backlight()`；
  `status display.bright`／`pwm`。UI slider（`disp.brightness`＋`brightness.set`）即時調。

## 8. OSD overlay 圖層（2026-12-06）

- pipeline stage 鏈尾永遠有一條 `overlay` stage（alpha 0 = no-op；`pipe.stages` 會顯示）。
  UI 側（display_task）用 **雙緩衝** 畫 OSD bar：RGB565 320×18，每秒 redraw，
  寫非 active buffer → swap → 更新 stage src pointer（stage 讀 old buffer 都仍然 valid）。
- OSD 內容：三條 bar（green=free internal heap / yellow=brightness / blue=fps）。
  UI 每秒 `lv_obj_invalidate()` 令靜態頁都會重新 flush，OSD 先會真上屏。
- `nc_display_osd_toggle()`（action `osd.toggle`）：ON 時 lazy 配 2×buffer（≈11.5 KB internal）；
  OFF 時 alpha=0＋invalidate 清走舊 bar。`status display.osd/osd_n`。
- overlay stage 已優化：先計 tile∩layer 交集，只掃交集像素；完全唔重疊 → 直接真（成本近乎零）。
- host：disp_pipeline_test 加 3 項（唔重疊 no-op／關閉 no-op／tile offset 交集）→ 56/56。
- 真機：boot `osd=0 osd_n=0 stages=fmt,brightness,overlay`；`osd.toggle`→`osd=1 osd_n=5`、
  draws 60、errors=0；再 toggle→`osd=0 osd_n=7`、draws 96、errors=0。
- 順手修 dev action watcher：之前用「內容字串」去重，同一個 action 連續叫人做會 skip；
  改成只靠 mtime／size（同一 action 可以連續觸發，例：兩次 osd.toggle）。

## 9. OSD 文字＋NVS 偏好（2026-12-06）

- OSD 除咗 pipeline overlay 三條 bar，仲有一條 **LVGL top layer** 狀態列
  （`lv_layer_top()`，320×18）：`OSD  heap 81K   bright 100%   fps 11`（zh 字型 ascii）。
  top layer 喺 page 之上、唔受 page rebuild／熱載入影響；每秒 label 更新＋invalidate。
- OSD 開關由 `osd.toggle` 控制；狀態寫 NVS（state `disp.osd`，ns display/key osd）；
  開機 `nc_display_settings_init` 讀回，UI 起好後自動恢復（status `osd/osd_text/osd_n`）。
- 真機：boot osd=0 osd_text=0；toggle→osd=1 osd_text=1 osd_n=5 draws60；
  reboot 自動回復 osd=1 osd_text=1 osd_n=7 draws84；再 toggle→osd=0 osd_text=0 errors=0。

## 10. OSD 設計資料（2026-12-06）

- OSD 幾何／顏色／欄位由 `ui_design/osd.json` 描述（runtime 讀 FAT `/data/ui/osd.json` 或內嵌）；
  theme token 由 `nc_ui_spec` 解析成 RGB565 俾 overlay layer，同時文字 top layer 用 LVGL color。
- 配置版本 `nc_ui_osd_gen()`：display_task 偵測版本變就 rebuild buffers／top layer／overlay rect。
- 真機：osd_gen 2→3（上傳 bottom h24）→4（刪檔回內嵌）；h 18→24→18；osd_n 5→13→20；
  text 保持；errors=0。
