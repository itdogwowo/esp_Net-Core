# 任務邊界重構（2026-12-08 用家定案）

> 2026-12-09：component `display_renderer` 改名 `sw/tft`；`nc_renderer_*` → `nc_tft_*`（下文歷史名稱保留）。
> **2026-12-09（S2a）**：`lvgl_task` 已經變成純生產者（LVGL 頁面 job），stage 鏈／panel
> submit／亮度全部搬入 `render_task` 的 display backend；兩個整頁 slot（PSRAM）重疊。
> 下面 §1 係 `ab4088a` 的歷史快照；**現況**見 §1.1、`docs/00_pm/status.md` §7.743。
> **2026-12-16**：模式生命週期 `nc_px_content` 已由 `pixel_effect_task` 搬入
> `render_task`（mode manager＋push-loop tick）；paint 仍然係 layout／抖動／配對／
> ring commit，亦係步數權威＋ ring `mode/step` metadata writer；effect 只 evaluate
> aprog。下面 §1.1／§2／§3 的 P1（模式生命週期→效果層）係 **2026-12-08 歷史**；
> 現況見 §1.2 同 [`mode-frame-tag-consensus.md`](mode-frame-tag-consensus.md)。


> **2026-12-08 歷史一句話**（已被上面 2026-12-16 更新取代）：模式生命週期搬去**效果層**（`pixel_effect_task`）；`display` 只做「一頁一頁
> 生產＋提交緩衝」；`render` 接管**所有輸出硬件**（pixel I80／SPI／RMT／PARLIO ＋
> TFT 專用 LCD 通道）；`pixel_paint_task` 只剩**配對＋抖動**。

---

## 0. 用家原話（定案）

- 「模式的處理器是透過 pixel_paint_task，給這個任務的定義是配對和抖動，效果的
  管理應該是效果層……他應該是不會在在這裏管理的。」
- 「lvgl 集中在一個任務當中處理，這也是我不期待的方向，他是一個任務不斷把緩衝
  提交出去和其他任務一樣。」
- 「render 專門處理所有問題……可能 lcd 會比較複雜他要走專用的 lcd 通道，所以應該
  大部份硬件也是歸他管理的。」
- 「我不打算一小部份一小部份更新，我打算**一頁一頁更新**，所以應該提交的緩衝就是
  **一頁的大小**了，這部分是可控和可預期的，就能夠繼續我們『有緩衝才更新』的理念。」

---

## 1. 現況（2026-12-08 代碼事實，commit `ab4088a`）

| 任務 | 現在真正做什麼 | 證據 |
|---|---|---|
| `pixel_effect_task` | **只** evaluate aprog → 值流；冇模式概念 | 562 行；`nc_mode_catalog` 出現 0 次 |
| `pixel_paint_task` | 模式表／目錄 feed／播放佇列／`on_end`／步數／計時 ＋ 配對＋抖動＋環＋`aprog` 發佈 ＋ 5 條指令 | 3,177 行；`modecat_feed_local` L1101、UI API L211–263、佇列 L311–477、指令 L2541–2740 |
| `display` | LVGL 生產 ＋ tile 管線 ＋ 面板 renderer ＋ **硬件提交**（2 個 loop） | `s_loops[]` L1157：`display`（LVGL, 5 ms）＋ `display_out`（submit, prio 6） |
| `render` | 只有 pixel 環／lane／backend（I80/SPI/RMT/mock）；LCD 只係註解「將來」 | L1235 行、`s_push_loops[]` 只有 `push` |

**結論**：三個問題全部成立（用家所指）。

### 1.1 現況（2026-12-09 S2a 之後）

| 任務 | 現在真正做什麼 | 證據 |
|---|---|---|
| `lvgl_task` | LVGL／UI＋**頁面生產者**：flush → 持久整頁 frame → pack dirty rect 入 2 個 job slot → queue；唔碰硬件 | `s_loops[]` 只有 `lvgl_loop`；`nc_display_page_take/done` 實作在此 |
| `render_task` | pixel 環／lane／backend＋**display backend**：面板 boot／stage 鏈／OSD overlay／背光／`nc_tft_submit`；`lcd_out` loop | `nc_display_backend.c`、`s_push_loops[]`：`push`＋`lcd_out` |
| `pixel_paint_task` | 配對＋抖動＋環；模式生命週期已搬去 `pixel_effect_task`（P1） | 同 §3 |

- **所有權**：job 填好放上 queue 之後歸 render；`nc_display_page_done()` 回報完成才還格。
- **重疊**：2 個 slot；render stage／SPI 上一頁時，LVGL 可以畫下一頁。冇空 slot 就保留
  dirty（背壓，唔掉頁）。
- **PSRAM DMA**：`drv_spi` 對 PSRAM 來源先 copy 入 16 KB internal bounce；否則雙頁並行時
  `spi_master` TX underflow（上板實測 42% 頁報廢）。
- **量測**：滾動頁率 13.4→18.5 頁/s（+38%）、靜止 14.1→20.6（+46%）；host 41/41、
  `fail=0`（status §7.743）。

### 1.2 現況（2026-12-16 mode manager 搬入 render_task 之後）

| 任務 | 現在真正做什麼 |
|---|---|
| `pixel_effect_task` | 只 evaluate aprog → 12-bit 值流；唔再叫 `nc_content_tick()`、唔管模式生命週期。 |
| `pixel_paint_task` | layout／抖動／配對／ring commit；**步數權威**：本地 `steps_done` 每視覺幀 +1，commit 前寫 ring header `mode`／`step`／`gen`（4 子幀共用），到 `steps_total` freeze／停；收 render mode manager 的 APPLY／RESTART／OFF request。 |
| `pixel_encode_task` | 環 acquire → backend encode → `px_ready_t`（帶 mode／step／epoch snapshot）→ ready queue；實際 `nc_render_encode_tick()` code 住 render_task component 但喺 encode task context 執行。 |
| `render_task` | 環／lane／backend／節拍／LCD；push loop submit／reclaim 後叫 `nc_content_tick()`；由 ready metadata 叫 `nc_content_observe()`，observed step 到 total 後發布下一 mode／cycle。Mode manager／六條模式指令住呢個 component。 |
| `lvgl_task` | LVGL／UI 頁面生產者；display job 唔帶 ring mode/step；UI 仍經 `nc_px_paint_*` 相容 API 讀 mode／步數。 |

> Ring header 的 `mode`／`step` 只屬於 pixel ring；`pixel_effect_task` 上游仍用
> effect pool（`nc_pipe_effect_frame_t`，冇 mode／step）。要 effect 消費模式狀態
> 需要另加 read-only publish（見 consensus §4.1／§12.4）。

---

## 2. 目標邊界

```text
pixel_effect_task（效果層）
  └─ 模式目錄／掃描結果、播放佇列（registry 次序／單一 mode）、on_end、
     步數與計時、aprog 發佈        ← 由 paint 搬過嚟
        │  發佈：目前 mode／gen／steps／state
        ▼
pixel_paint_task（只做「畫」）
  └─ 收到「換 mode」→ 建 layout（map/asset/flat）→ 每頁配對＋抖動 → 寫環
        ▼
pixel_encode_task → render_task（硬件層）
  └─ pixel：I80／SPI／RMT／PARLIO lane＋環
  └─ LCD ：**專用通道**，一頁一頁 submit（見 §5）
        ▲
display（UI 層）
  └─ 只有 LVGL：產生「一整頁」緩衝，交出去（唔碰硬件、唔碰管線擁有權）
```

| 組件 | 擁有 | 禁止 |
|---|---|---|
| `pixel_effect_task` | 模式生命週期、佇列、`on_end`、步數／計時、`0x3105/0x3106/0xF06D/0xF06F/0xF087` | 配對、抖動、環、硬件 |
| `pixel_paint_task` | layout 編譯、配對、抖動、寫環、`0xF06B` 快照 | 模式選擇／目錄／播放狀態 |
| `render_task` | 所有輸出硬件（pixel lane＋LCD 通道）、tile/page 消費、submit／reclaim | UI、模式 |
| `display` | LVGL、頁面緩衝、UI 狀態機 | 硬件 init／submit、環擁有權 |

---

## 3. P1：模式／內容 → 效果層

### 3.1 介面（新 `tasks/pixel_effect_task/include/nc_px_content.h`）

```c
// 生命週期
esp_err_t nc_content_boot(const char *pixel_dir);   // 掃四層＋餵目錄＋揀起播 mode
esp_err_t nc_content_reload(void);                  // 0xF06F：重掃＋重建
void      nc_content_tick(void);                    // effect loop 每圈叫（pending／hold／換場）
// paint ↔ content 握手
const nc_px_mode_t *nc_content_take_apply(void);    // paint 取「要套用的 mode」；NULL=冇
void      nc_content_apply_done(bool ok);           // paint 回報：layout 建好／失敗
void      nc_content_step_done(void);               // paint 每成功送出一頁
bool      nc_content_should_paint(void);            // true=畫新一頁；false=凍結最後一格
bool      nc_content_hold(void);                     // 圈尾 600 ms 保持
// 狀態（UI／指令）
uint16_t  nc_content_current_mode(void);            // 0x01xx；0=未播
uint16_t  nc_content_pending_mode(void);
uint32_t  nc_content_steps_played(void);
uint32_t  nc_content_steps_total(void);
uint16_t  nc_content_interval_ms(void);
uint8_t   nc_content_play_state(void);              // 0/1/2
uint8_t   nc_content_on_end(void);
void      nc_content_set_on_end(uint8_t v);
esp_err_t nc_content_request_mode(uint16_t id, uint16_t delay_ms);
void      nc_content_stop(uint8_t action);
```

### 3.2 搬遷清單（保持函式體不變，逐段 cut→paste）

| 由 paint 搬出 | 位置（`ab4088a`） | 去向 |
|---|---|---|
| `s_cur_mode_id`／`s_cur_mode_start_ms`／pending statics | L171–186 | content |
| `PLAY_*`、`PLAY_END_HOLD_MS` | L92–96 | content |
| `mode_request`／`content_note_mode`／`mode_find_by_id` | L263–310 | content |
| 佇列 `q_len/q_mode_at/q_appear_*/q_should/q_scan` | L311–410 | content |
| `content_play_start_single/registry` | L412–477 | content |
| `content_play_restart_current`（狀態部分） | L483–508 | content；plan 重啟交 `nc_px_paint_restart_plan()` |
| `modecat_feed_local` | L1101–1130 | content |
| `content_refresh_timing` | L1605–1625 | content |
| `content_play_promote_after`／`content_stop_playback`／`content_auto_advance` | L1886–2010 | content |
| 指令 `on_mode_get/set/stop`、`on_showmode`、`on_playend`、`on_reload` | L2541–2740 | content（新 action table） |
| UI API `nc_px_paint_request_mode/current_mode/pending_mode/steps_*/interval_ms/on_end/play_state` | L211–263 | content（`nc_content_*`） |

**留在 paint**：`content_apply_mode*`、`content_swap_next`、`build_asset_tbl*`、`select_map`、
`content_prepare_next`（改用 `nc_content_preview_next()` 取下一隻）、`content_frame_once/freeze`、
`content_set_fallback`、`hot_flat_place`、cache、`aprog` 發佈、`0xF06B` 快照。
→ paint 匯出 3 個 callback：`nc_px_paint_apply_mode()`／`nc_px_paint_restart_plan()`／
`nc_px_paint_fallback()`。

### 3.3 paint loop 改造（`content_loop` → `paint_loop`）

```c
if (nc_content_take_apply(&mode)) {
    const bool ok = (paint_apply_mode(mode) == ESP_OK);
    nc_content_apply_done(ok);                       // content 記 mode／計時／fallback
}
const bool frozen = !nc_content_should_paint();
const bool ok = frozen ? paint_frame_freeze() : paint_frame_once();
if (ok && !frozen) nc_content_step_done();           // 一頁＝一步
...
if (nc_content_playing()) paint_prepare_next(nc_content_preview_next());
```

### 3.4 驗證（上板）

- `0x3101/0x3107` 目錄不變；`0x3105` 倒數 → 起播；`0x3106` 0=暫停、1=熄燈。
- `on_end` loop／next／stop 三種行為與 §7.714–§7.722 一致（含圈尾 600 ms 保持）。
- UI 模式卡／計時卡／倒數／綠點；`status display.mode{state,steps,remaining_ms}`。
- `paint` 只出現 layout 相關 log（冇「重播 mode」等——那些搬去 effect）。

---

## 4. P2：一頁一頁（full page）＋ render 接管 LCD

### 4.1 緩衝（用家定案形狀）

- 頁＝`320 × 240 × 2 B = 153,600 B`；**兩個頁緩衝**＝307,200 B（PSRAM）。
- LVGL：`LV_DISPLAY_RENDER_MODE_FULL`、`lv_display_set_buffers(disp, pageA, pageB, 153600, FULL)`。
  每次刷新只 call 一次 `flush_cb`（整頁）。
- **有緩衝才更新**：`flush_cb` 把頁交出去、等 render 完成回執（有 timeout）才
  `lv_display_flush_ready()`——天然背壓，唔會追幀、唔會撕裂。
- 頻寬：SPI 80 MHz → `153,600×8/80e6 = 15.4 ms/頁`（上限 ~65 fps）；40 MHz → 30.7 ms。
  I80 更高。**不再有 tile 拆切**（`nc_disp_q` 的 tile 環退役）。

### 4.2 搬遷

| 由 display 搬出 | 去向 |
|---|---|
| `display_out_loop`（環消費 → stage → renderer submit） | `render_task` 新 loop `lcd_out` |
| `nc_renderer_*` boot（panel init、bus） | `render_task`（`nc_lcd_channel.c`）；display 只問尺寸／格式 |
| `nc_disp_pipeline`（tile 環） | 退役，改「頁 mailbox」（2 頁） |

`display` 保留：LVGL、UI spec、input、OSD、頁面緩衝；`flush_cb` 只係交頁＋等回執。

### 4.3 驗證

- `status display`：`draws` 上升、`fail=0`、`flush_fail=0`、`pipe.drops=0`。
- 換頁／旋鈕／slider／OSD 操作正常；`fps` 符合 15.4 ms 上限。
- `status tasks`：`render` 多一個 loop；`display` 只剩一個 loop。
- 記憶體：`h_ps` 減 ~307 KB、`h_int` 不變（唔再喺 internal 開 2×tile buffer）。

---

## 5. 風險與做法

| 風險 | 做法 |
|---|---|
| 模式狀態機係 2026-12-08 逐個 bug 調出嚟（hold 600 ms、pause、on_end、步數） | **copy-move**（函式體不改寫），只改 state 歸屬；逐段 diff 對照 |
| 兩層同時改壞難定位 | 分兩個 commit：P1（模式）先上板驗一輪，再做 P2（顯示） |
| 頁緩衝佔 PSRAM 307 KB | 已量 PSRAM 8 MB；同時檢查 `h_ps` |
| LVGL FULL 模式每帧全畫面重繪 | 320×240 細；實測先算，>20 ms 才考慮 hybrid（只紅框局部）——但用家要「一頁」，先照做 |

## 6. 落地次序（兩段都做，但分兩個可驗證 commit）

1. **P1（✅ 2026-12-08 完成）**：`nc_px_content`（模式表／佇列／on_end／步數計時／
   圈尾保持／目錄 feed）搬入 `pixel_effect_task`；效果 loop 每圈 `nc_content_tick()`；
   paint 只留 `take_apply → layout → 畫/凍結 → step_done`＋3 個 callback
   （`nc_px_paint_hook.h`）。舊 `nc_px_paint_*` 變相容層；指令暫留 paint 只轉發。
   上板驗證見 status §7.727（fw `4db44ed-dirty`／app `68986594`）。
   **P1b（✅ 2026-12-08）**：六條模式指令＋廣播規則搬去 effect 的 action table
   （`nc_px_content_action.c`，table=`content`）；paint 完全唔再識 0x3105 系列
   （status §7.730）。**2026-12-30 再收斂**：0x31xx 產品指令搬入
   `components/action/pixel_action/`；content table 只留 0xF06D／0xF06F／0xF087 測試域指令。
2. **P2（✅ 2026-12-08 完成）**：
   - P2a：LVGL FULL＋2×153,600 B PSRAM 全頁緩衝；flush 交整頁＋等回執（有緩衝才更新）；
     stage 鏈跑整頁；tile 環退役（status §7.728）。
   - P2b：`display_out` loop 搬去 render 的 `lcd_out`（同 push 同一任務）；display 只
     生產頁（status §7.729）。
   - P2c（✅ 2026-12-08）：panel／bus／renderer **boot** 抽成 `nc_display_panel_boot()`
     （冪等），由 render 的 `lcd_out` loop 或 display_start 先到先做；teardown 對稱
     （status §7.731）。**邊界重構完成**。
3. 文件：`AGENTS §10.1`／`status`／`ui-feature-matrix` 對齊。

---

## 6. 2026-12-09 完成＋改名（最終狀態）

### 6.1 名字（避免同 LVGL／renderer 專用詞撞）

| 之前 | 之後 | 備註 |
|---|---|---|
| 任務 `display`／component `display_task` | **`lvgl_task`**（任務＋component＋目錄＋`nc_lvgl_task.c`） | 住 `components/tasks/lvgl_task/` |
| 任務 `render` | **`render_task`**（component 同名） | push ＋ `lcd_out` ＋ 緩衝流水線 |
| `components/display/display_renderer` | **`components/sw/display_renderer`** | panel init／rotation／亮度／rect submit ＝**軟件**，唔屬驅動 |
| `components/display/display_pipeline` | **刪除** | queue／pipeline 零外部使用者；`nc_disp_stage.c` 併入 `lvgl_task` |

### 6.2 硬件擁有權：只有 `render_task` 掂硬件

- `render_task` 的 `px_start()`：面板／bus／renderer **boot**（`nc_display_panel_boot`）；唯一硬件入口。
- `render_task` 的 `lcd_out` loop：每頁 `nc_renderer_submit({x,y,w,h})`。
- 亮度：`lvgl_task` 只記 `s_bright_pending`，由 `lcd_out`（render 上下文）套用。
- `px_stop()`：`nc_display_panel_teardown()`（對稱收機）。
- `lvgl_task` 只做唯讀查詢（view 尺寸／color format／panel id）＋排請求。

### 6.3 提交模型：純局部（PARTIAL）

- LVGL `RENDER_MODE_PARTIAL` 只畫 dirty 區到 scratch → blit 入持久整頁 frame。
- `flush_cb` 記 dirty 矩形 union；`lvgl_task` 由 frame **pack 出該矩形**（連續緩衝），
  只 stage 該矩形，交 job。
- **job 結構**（`nc_disp_job_t`）：`px/x/y/w/h/bytes/fmt/seq/ready`——
  `ready=true` 代表完整、可讀；`x/y/w/h` 就是區域；`bytes` 驗證長度；
  render 接手後 copy 整份 job、清 ready，送完給 semaphore 回執。
- SPI 只送該矩形；**冇整頁傳送**（除亮度／OSD／切頁等 force-full）。

### 6.4 效能（詳見 docs/03_notes/lvgl-perf-20261209.md）

- PARTIAL 23.1 頁/s vs FULL 12.4；量產定案 PARTIAL＋scratch24＋**1 draw unit**＋cache32。
- 上板：22.7 頁/s、stage 6.5 ms、SPI 6.9 ms、`h_int 47.5 KB`、drops/fail 0。
