# Player compositor（播放器最終合成器）— 2027-01-02

> **用家定案**：LV 同播放器分開；LVGL 有自己嘅合成器，但最終輸出交 player 合成器；
> video 由 player 自己交入；pixel 系列只管理狀態／告知 player 要執行乜播放任務，
> **係 player 用家，唔直接交 compositor resource**。合成器負責檢查有幾多資源、
> 係乜嘢資源、輸入位置，再統一決定 direct push 或 blend。
> **狀態**：TFT player compositor 核心＋VIDEO／UI channel＋async LVGL page 交接＋
> `status comp` 已實作；CP-F 真機驗過正常 UI、page 切換、OSD fallback、fullscreen
> video、video→UI 返回；BLEND 用臨時 instrumentation 驗過（已刪）。
> **已本地 commit**（`75c12301`），未 push。

---

## 1. 分層／資料流

```
LVGL 自己合成器（LVGL render）
   │ 已合成好嘅 page（ring slot job；rect / fmt / OSD 欄位）
   ▼
nc_player_mix_ui_page()  ──async queue──┐
                                        │
player_task decode（RGB565 frame）──────┼──► player_mix_task
                                        │      nc_player_comp（資源表）
UI channel（lazy；owner "lvgl"）────────┤        · channels／layers
VIDEO channel（player 預留）────────────┘        · inspect／plan
                                                 · DIRECT／BLEND
                                                 ▼
                         nc_display_ring_submit_slot()（DIRECT 原 ring job）
                         或 nc_display_external_submit()（BLEND output／video direct）
                                                 ▼
                                    render_task → panel
```

- **LVGL 唔再係直接 producer（有 player_mix_task build 時）**：正常 UI page 先交
  `nc_player_mix_ui_page()`；player compositor 做 UI input channel 登記、inspect／plan。
  單一 UI resource → **DIRECT**：合成器直接將原本 ring job（同一個 ring slot／
  OSD 欄位）交 `nc_display_ring_submit_slot()`，**零 copy、零額外 slot**。
- **player video**：`nc_player_mix_submit()`／`frame()` 內部自動登記 VIDEO layer；
  fullscreen session 期間 UI channel 已被釋放，所以合成器只見到 VIDEO 一個 resource
  → DIRECT 原 video buffer。
- **pixel 系列**：維持原本「只管理 state／發佈 `nc_mode_media_state`／告知 player」
  角色；**唔係 compositor producer**。`NC_COMP_KIND_PIXEL` 只係預留畀日後 player
  自己 render 的 pixel 輸出（內部保留，外部 `channel_request` 會拒 VIDEO／PIXEL）。
  LED／`pixel.tracks` 經 player 直接播放係另一條 LED target 工作，本輪未做。
- **render_task 仍然係最後 panel push owner**；compositor 只交已合成／已決定的
  frame 落 page ring，唔直接摸 SPI／I80。

## 2. 輸入通道／resource 模型

檔案：[`nc_player_comp.h`](../../firmware/components/tasks/player_mix_task/include/nc_player_comp.h)＋
[`nc_player_comp.c`](../../firmware/components/tasks/player_mix_task/nc_player_comp.c)（純 C17；
host 同一份）。channel 表 6 slots；external client 可申請 **UI／EXTRA**，**VIDEO／PIXEL**
係 player 內部保留。

| API（`nc_player_comp_*`） | 作用 |
|---|---|
| `channel_request(kind, owner)` | 申請輸入通道；回 channel id／-1 |
| `channel_set(ch, layer)` | 放 resource（descriptor；唔 copy／唔 pin caller buffer） |
| `channel_clear`／`clear_layers` | 清 resource（channel 仍 requested） |
| `channel_release` | 釋放 channel |
| `snapshot`／`plan` | inspect（counts／位置／flags）＋決策（NONE／DIRECT／BLEND） |
| `render_plan`／`build` | BLEND 時清背景、按 z clip＋alpha blend 出 RGB565_LE |

`nc_comp_layer_t`：`px/w/h/stride`（bytes，0=w*2）、`x/y`（可負／可超出去 clip）、
`fmt`（LE／BE RGB565）、`alpha`（0–255）、`z`（越大越上層）、`seq`。channel kind／id
由 channel_set 自動填。

決策（`plan`）：

1. 收集有效 layer（有 px、w/h>0、stride 有效、fmt RGB565、alpha>0、同 canvas 有交集）。
2. 按 `z` 升序、tie-break channel index 升序（stable）。
3. **遮擋優化**：由最高層向下搵第一個 `alpha==255` 且完全覆蓋 canvas 嘅 layer；佢下面
   全部 candidates 被完全遮住（hidden），effective = 佢同上面嘅 layers。
4. `0 visible` → NONE；`1 visible` 而且 alpha=255、緊湊 stride、完全喺 canvas 內、
   RGB565 → **DIRECT**（直接用 caller buffer，保留原 fmt）；其他 → **BLEND**：
   full-canvas RGB565_LE output（黑底），逐層 clip＋alpha blend（公式同
   `nc_disp_stage.c` 的 `blend565`）。
5. `n_hidden = n_resources - n_visible`（alpha=0、唔 intersect、被遮）。

例子（真機 fullscreen video）：UI channel 已釋放、冇 UI resource → 合成器見到
`channels=1 resources=1`、唯一 VIDEO layer 完全覆蓋 160×120 → DIRECT：
`comp：DIRECT ch=1 res=1 vis=1 hid=0 fmt=BE out=0,0,160x120 | video 160x120@0,0 a=255 z=0`。

### 2.1 身份／buffer ownership 規則

- caller 擁有 layer buffer；`channel_set` 只存 descriptor，唔 copy／唔 pin。
- caller 要保持 buffer 有效直到下一次 set／clear／release／session end，或包含佢嘅
  commit／present／video wait 完成（output drained）。
- **DIRECT 成功後會清走該 non-VIDEO layer**：非 pixel build 的 producer stage chain
  （fmt／brightness／overlay）會**原地改** caller buffer，唔可以留一個 stale
  descriptor 指向已改／重用 buffer。VIDEO layer 由 player 的 submit／wait lifecycle
  管理（wait／frame 後清）。
- BLEND 唔郁 source layers；output 用合成器自己嘅 PSRAM buffer（lazy alloc；
  CP-F 320×240 = 153,600 B）。
- session begin／end 清走所有 resource（external channel 申請保留）；video layer 喺
  wait／frame 完成後清。external channel 要 overlay 就 session begin 後重新 set。

## 3. 合成器任務 API／生命週期

檔案：[`nc_player_mix.h`](../../firmware/components/tasks/player_mix_task/include/nc_player_mix.h)＋
[`nc_player_mix_task.c`](../../firmware/components/tasks/player_mix_task/nc_player_mix_task.c)。

- **session／video（相容舊 caller）**：`begin/frame/submit/wait/end`。`begin` 經通用
  UI suspend hook 停 LVGL（冇 LVGL build／UI 未起就跳過；唔再固定等 200 ms），drain
  舊 UI page，釋放 UI channel（`s_ui_ch`），再開 session；`end` drain、清 resources、
  resume UI、`nc_ui_request_reload()`。
- **channel API**：`channel_request/release/set/clear/commit/present`；全部經 mix task
  queue＋API mutex 序列化；`timeout_ms=0` 用預設 1000 ms。`channel_commit` ＝ set＋
  present（sync drain）；`present` 用現時所有 resources 出圖（唔需要 video session）。
- **LVGL page 交接**：`nc_player_mix_ui_page(const nc_disp_job_t *job)`（async，見 §4）。
- **`status comp`**（weak `nc_player_mix_comp_json`）：`nc_status_action.c` 新 block；
  回 `en/session/builds/direct/blend/none/fails/last{...}/channels[...]`，timeout 300 ms；
  NC_PLAYER 未 build 回 `en=0`。
- `player_mix_loop` stack hwm 約 1,580 B（真機 status rt；3072 B stack）。

## 4. LVGL page 交接（async；2027-01-02）

檔案：[`nc_lvgl_task.c`](../../firmware/components/tasks/lvgl_task/nc_lvgl_task.c)。

- LVGL PARTIAL／FULL 兩種模式，claim ring slot、填好 `nc_disp_job_t`（px／rect／
  OSD 欄位）之後，正常路徑由 `ui_page_send()` 交 `nc_player_mix_ui_page()`。
- **ownership**：回 true = `job->slot` 所有權已交 mix task（之後由 mix task direct
  submit 或 blend；render 完成還格；caller 唔再碰）。回 false = 未交（task 未 ready／
  queue 滿／session transition／UI-only build weak NULL），caller fallback 舊
  `nc_display_ring_submit_slot()`，保持 UI 可用。
- **DIRECT 熱路徑**：mix task 設 UI layer（z=10）→ plan 見到單一 UI resource →
  直接 `nc_display_ring_submit_slot(job)`（原本 slot／OSD 欄位），零 copy、零額外 slot；
  完成後清 UI layer。
- **其他情況**（有其它 layer／UI 被高層遮／要 clip）：`comp_emit_plan()` sync blend＋
  drain，然後還 UI ring slot＋清 UI layer。含 OSD overlay 的 page 暫行舊 ring stage
  路徑（OSD buffer double-buffer 生命週期）；真機 OSD on 已驗舊路徑正常。
- **UI channel**：第一頁 UI 交入時 lazy `channel_request(UI, "lvgl")`；fullscreen
  `begin` 釋放佢（所以 fullscreen 合成器只見到 VIDEO channel）；resume 後第一頁再
  lazy 申請。
- **session transition 防呆**：
  · public `nc_player_mix_begin()` 設 `s_begin_req`；期間 UI page 行舊 ring 路徑，
    唔會排喺 BEGIN 後面。
  · `mix_begin_impl` 在 suspend ack 後 `drop_queued_ui_pages()`，將 queue 頭殘留
    UI page 還格，再 drain，避免 drain 等一個未處理 page 而 timeout。
  · mix task 喺 session 中收到 UI page 會喺自己 context 還格／drop（唔輸出）。
- **queue**：`s_q` 深度 4；async UI page `req_id=0`，唔會 give `s_done`／污染 sync
  response；sync API 用 `req_id` 標記，timeout 後殘留 completion 會被忽略。

### 4.1 OSD／UI 限制

- OSD bars 仍然用舊 `s_osd_buf` double buffer + ring stage chain；含 OSD 的 UI page
  唔交 compositor（避免 async queue 之後 OSD buffer 已 swap）。fullscreen video 時
  LVGL 被 suspend，OSD bars 同以前一樣唔會上 video；冇新增 OSD overlay video 功能。
- 目前 fullscreen video 仍然 suspend LVGL，**冇** UI overlay＋video 同時合成（機制
  已備：external UI／EXTRA channel 可以喺 session 中 set layer，video submit 會同佢
  合成；但 LVGL 未接呢個 overlay 模式）。UI overlay 若要 per-pixel alpha／key，
  compositor 目前只有 per-layer 全局 alpha。

## 5. Pixel 角色（用家 2027-01-02 釐清）

- pixel 系列（effect／paint／encode／content）只管理狀態、告知 player 要執行乜播放
  任務，實際上唔需要太參與播放任務，**只係 player 用家**。
- 因此本輪**唔改** pixel pipeline、`pixel.tracks` raw `.bin` 播放（仍住
  `pixel_paint_task`，LED 輸出層），亦冇將 pixel 當 compositor resource producer。
- 將來要「pixel 用 player 直接播放」：player 要有 LED sink／target abstraction，
  並且 pixel-only build（`tft=false`、未 build player）要有 fallback；屬另一項工作。

## 6. 驗證（2027-01-02）

### Host

- 新 `tools/hosttest/playerComp_test/`：**290 checks ALL PASS**（單一 DIRECT 零 copy／
  BE 保留、partial rect、alpha blend、z-order、full-canvas opaque 遮擋 hidden、
  BE/LE 混合、stride>w*2、負座標 clip、buffer guard、out_cap 太細、snapshot flags、
  reuse output buffer 等）；`-Werror` 零 warning；ASan／UBSan 另跑過。
- `tools/hosttest/run_all.sh`：**52 支全過**（含 `playerComp_test`、`modeMedia_test`、
  `audio_test` 5780 checks）。

### Build（commit 前 dirty 工作樹；image 版本帶 `-dirty`）

| Build | Image | sha256 |
|---|---:|---|
| CP-F final | 2,613,360 B | `4dc5f9ba6c6e677783ecf52650915f8f917b9043eeaec39e0f6ba0fc385b0da7` |
| Matrix | 1,093,824 B | `3901a1e44e1b4aa0600db0d86d32fa8e89cad68c7bb4d5ae7ec2665d6a2dd95f` |
| 臨時 combined（TFT+LVGL+player+pixel+content） | 2,728,624 B | `195f14ae8efb6925d79a845e13b66497094c4e77afe2ff0d3089feb31b423dac` |
| 臨時 NoLvgl（TFT+player） | 1,681,200 B | `7ad9c19f978aa3f747a9643183e2fe94f93b6ded783f19fbc83cd6e34a9c1fed` |
| 臨時 UiOnly（TFT+LVGL，冇 player） | 2,510,912 B | `10341dce27f8f1a55c50f067377f13dc7135559046839718520e6f2dc6181936` |

- 臨時 variant project build 完即刪。UiOnly 證明 weak `nc_player_mix_ui_page` NULL 都
  link 到（fallback 舊 ring）；NoLvgl 證明冇 LVGL 時 compositor／UI hook 路徑照 build。
- CP-F final `fw=v0.1.0-101-gef04edee-dirty`／`app=c48e6afe`（build 時未 commit，
  所以版本帶 `-dirty`；commit 後未重新 build／OTA）；
  IDF v6.1.1、macOS。

### CP-F 真機（CID 0x9830，ST7789 320×240）

最終 image（`app=c48e6afe`）：

- boot：`display.ui spec=1 src=fat page=home font=fat/fat font_s=fat errors=0`、
  draws 21 fail 0、osd 0；`status comp`：`builds=1 direct=1 blend=0 none=0 fails=0`，
  `DIRECT ch=2 res=1 vis=1 ... | ui 320x240@0,0 a=255 z=10`（正常 UI 經合成器
  DIRECT）。free heap 52,791 B；`player_mix_loop` hwm 1,580 B。
- `ui.reload`／`page.enter settings`：UI 正常換頁；comp 計數增加、errors=0、fail=0。
- fullscreen video（`/media/a.avi` 160×120、8 格）：action 37657 → session begin
  37738（**81 ms**，包 media scan）；`session begin（UI=suspended、comp channels=1）`
  → `comp：DIRECT ch=1 res=1 vis=1 hid=0 fmt=BE out=0,0,160x120 | video …`；
  session end → UI resumed → UI reload → `comp：DIRECT ch=2 res=1 ... | ui 320x240@0,0`。
  之後 `status comp`：builds 10／direct 10／blend 0／none 0／fails 0；`page.enter
  settings` 後 `page=settings errors=0 reloads=3`、draws 31 fail 0。**證明 fullscreen 時 UI channel 已釋放、合成器只見
  VIDEO 一個 resource → DIRECT；返 UI 後 UI resource → DIRECT。**
- OSD fallback（最終 image）：`osd.toggle` on → `osd=1 osd_n=5 draws=25 fail=0
  ui.errors=0`，comp builds 維持 1（含 OSD 的 page 行舊 ring stage）；toggle off →
  `osd=0 osd_n=6 draws=27 fail=0`，comp builds→2 direct→2（UI 返回 compositor
  DIRECT）。測完 OSD 已 off。
- **BLEND 真機**（臨時 instrumentation：session begin 加一個 64×64、alpha=160、
  pos 40,30、z=20 的 EXTRA layer；該 instrumentation 已由工作樹刪除，最終 image 冇）：
  臨時 build image 2,613,456 B、sha `2082ed3e…`、`app=ba34e02d`；
  `comp：BLEND ch=2 res=2 vis=2 hid=0 fmt=LE out=0,0,320x240 | video 160x120@0,0
  a=255 z=0 ; extra 64x64@40,30 a=160 z=20`；lazy PSRAM output buffer 153,600 B；
  8 個 video frames：builds 8／blend 8／direct 0／none 0／fails 0；**blend_us last
  7,393 µs、max 9,051 µs**（CP-F，320×240 full-canvas，2 layers）。OSD off 後 UI
  返回 compositor DIRECT（comp 累計 builds 10/direct 2/blend 8）。冇讀 framebuffer，
  所以**只證明合成器決策／流程／時間，冇逐像素肉眼驗**（像素公式由 host tests 驗）。
- 收尾：測試 `/media/a.avi` 已刪；`/config/tasks.json`（2961 B sha `a58bed17…`）＋
  `/cache/state.ncst`（93 B sha `9c9de582…`）由備份還原；reboot 後 `fw=v0.1.0-101-
  gef04edee-dirty`／`app=c48e6afe`／`display errors=0 draws=21 fail=0`／osd=0。

## 7. 限制／下一步

- 已本地 commit（`75c12301`）、未 push；`tools/_board_update_tmp.py` 仍係原有
  untracked，唔關事。
- 未讀 framebuffer；BLEND 只經 host 逐像素測試＋真機決策／時間／無 fail 驗證。
- UI overlay＋video 同時顯示未做（fullscreen 仍然 suspend LVGL）；UI overlay 需要
  per-layer alpha／buffer 穩定 lifecycle，external channel API 已準備但未有 production
  client。
- OSD 頁暫時繞過 compositor（舊 ring stage）；如要 OSD 都交合成器，要處理 OSD
  buffer 生命週期（copy／double buffer／async handoff）。
- pixel／LED 經 player 直接播放未做（player 要有 LED target／sink；pixel-only build
  要 fallback）；`NC_COMP_KIND_PIXEL` 只係預留。
- 合成器核心／channel API 現住 `player_mix_task`；日後可搬去共用 component（例如
  `sw/display_comp`）令 LVGL／player／pixel 用同一個 library interface，減少
  reverse include。
- 未做 UI FPS／latency 正式 A/B；`ui_page` async handoff 觀察到 boot／page 切換正常、
  errors=0；DIRECT 熱路徑零 copy／零額外 slot，但比舊直接 ring submit 多一個 queue
  hop（真機換頁正常）。

## 8. 檔案一覽

- 新增：[`nc_player_comp.h`](../../firmware/components/tasks/player_mix_task/include/nc_player_comp.h)、
  [`nc_player_comp.c`](../../firmware/components/tasks/player_mix_task/nc_player_comp.c)、
  [`playerComp_test`](../../tools/hosttest/playerComp_test/)（`comp_test.c`、`run.sh`）。
- 改：[`nc_player_mix.h`](../../firmware/components/tasks/player_mix_task/include/nc_player_mix.h)、
  [`nc_player_mix_task.c`](../../firmware/components/tasks/player_mix_task/nc_player_mix_task.c)、
  [`player_mix_task/CMakeLists.txt`](../../firmware/components/tasks/player_mix_task/CMakeLists.txt)、
  [`nc_lvgl_task.c`](../../firmware/components/tasks/lvgl_task/nc_lvgl_task.c)、
  [`nc_status_action.c`](../../firmware/components/action/status_action/nc_status_action.c)、
  [`nc_player.h`](../../firmware/components/tasks/player_task/include/nc_player.h)、
  [`tools/hosttest/run_all.sh`](../../tools/hosttest/run_all.sh)。
