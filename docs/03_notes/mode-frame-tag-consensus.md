# 模式生命週期移入 render_task＋pixel ring mode/step tag（共識＋實作，2026-12-16；schedule mirror 2026-12-17）

> **狀態：** 2026-12-16 已實作＋host build／上板驗證；CPU 量測見 §12。
> **2026-12-17：** mode schedule × subscriber mirror 已實作、host 46/46、上板 matrix 最終 91/91；LVGL 已改跟 manager observed step，見 §13／status §7.797。
> 目的：固定資料契約同 ownership，並驗證呢個設計可以流暢支援
> **LVGL（display 路徑）** 同 **pixel_effect_task（效果器）**。
> 相關文件：`task-boundaries.md`、`state-ownership-plan.md`、`pixel-renderer.md`。

---

## 0. 一句話

**Pixel ring 每一格自帶 `mode`＋`step`（兩個 u16，合共 32 bit）metadata；模式生命週期
（目前叫 `nc_px_content` 嘅嘢，唔係 `sys/mode` 模式目錄）由 `render_task` 擁有；
paint 保留「layout＋配對＋抖動＋commit 計步」；效果器繼續只消費 aprog／plan。**

---

## 1. 名詞同現況（2026-12-15 討論時；實作後現況見 §12）

- **模式管理器／模式生命週期**：現時冇一個正式叫「模式管理器」的 component。
  我哋講嘅係 `firmware/components/tasks/pixel_effect_task/nc_px_content.{c,h}`：
  目前 mode、registry／單一佇列、play_loop／play_count／play_interval／maxF、on_end、
  hold_ms、播放狀態、pending 倒數、步數計時、目錄 feed、六條模式指令。
- **`sys/mode` NCMODES 目錄**：`0x3101`／`0x3107` 的模式清單；佢係獨立目錄，
  唔係今次講嘅播放生命週期。
- **步數權威**：現時 paint 成功 commit 一個視覺幀時叫
  `nc_content_step_done()`；`steps_played`／`steps_total` 在 code 係 u32。
- **render_task**：現時擁有 pixel ring／lane／backend、20 ms beat（`render_tick`）、
  encode 編排、push（submit／reclaim）、LCD 的 `lcd_encode`／`lcd_out`。
- **LVGL 路徑**：`lvgl_task` → 頁面 job → `render_task` 的 `lcd_encode` → `lcd_out`。
  呢條路徑同 pixel ring 分開，冇 mode 概念。
- **效果器**：`pixel_effect_task` 按 `aprog`／效果 program evaluate 12-bit 值流；
  自己亦有一個本地 `s_step`（效果相位），同 `nc_px_content` 的 `steps_played` 唔係同一本帳。
- **Ring header**：`nc_px_hdr_t` 現在 24 B，有 `_rsv[8]`；payload offset 仍然 64 B，
  slot 大小只由 `px × 4 B` 同 64 B 對齊決定。

---

## 2. 已討論／暫定嘅決定

### 2.1 已定方向

1. **模式生命週期交給 `render_task`**（用家定案；細節介面／tick 位置另議）。
2. **步數權威仍然係 paint commit**：paint 成功 commit 一個視覺幀才係一步；
   render_task 唔自己另計一個步數。
3. **Ring 每格加兩個 u16**：`mode`＋`step`，合共 32 bit，放入 header 的預留位置；
   header 仍然 24 B、slot 記憶體不變、payload offset 不變。
4. **4 子幀共用同一個 mode＋step**：4 個子幀屬同一個視覺幀；ring 本身係嚴格 FIFO，
   `seq` 每 commit 一格 +1，次序已經由 ring 保證。唔另加「下一個可讀 block id」；
   只有 renderer 要「每個視覺幀一次 event」時才需要 frame-end flag／已知子幀數。
5. **唔加 65535 步硬限制**：正常 mode 唔會長到咁；header 用 u16，內部
   `steps_played`／`steps_total` 同 0x3103 計時仍然 u32。
6. **metadata 跟 frame 由生產者傳到消費者**：唔比 consumer 事後重讀 producer 的
   mutable state，避免「UI 已經跳 mode，燈仲出舊 frame」。
7. **換場由 render_task 觸發**：render_task 讀 ring metadata 的 observed step；
   當步數滿足（到頂／到下一個 boundary）就由 render_task 發布新的模式。Paint 唔係
   自己決定下一個 mode 的 owner；佢只係維持自己 mode 的步數同停止點（詳見 §4.2）。

### 2.2 暫定值（2026-12-16 已按此落地）

| 項目 | 暫定 | 備註 |
|---|---|---|
| `mode` 欄位 | u16；`0xFFFF`＝**無 mode／中性** | 已落 `NC_PX_MODE_NONE`；中性 frame 唔計步、唔觸發換場 |
| `mode` namespace | 協議 id `(mode_type << 8) \| mode_id`，例如 LED `0x01xx` | paint 用 `0x0100 \| (mode->id & 0xFF)`；同 NCMODES／0x3103 一致 |
| `step` 欄位 | u16；`0`＝冇；正常 frame 由 `1` 起，係 mode 內視覺幀報數 | 4 子幀共用同一個值 |
| 中性 frame（host／fallback／熄燈） | `mode=0xFFFF`、`step=0`，唔計步、唔觸發換場 | 由頭到尾一致 |
| pause／freeze／hold 最後一格 | 保留目前 mode 的 tag | 畫面仍然係該 mode |
| epoch／cycle | header 現有 `gen`（paint `s_plan_gen` 低 16 位） | 同一個 mode 重播 bump plan_gen；manager 用 epoch 過濾舊 frame |

---

## 3. Ring header 具體形狀

```c
// nc_pixel_core.h，仍然 24 B；只係用返 _rsv 的其中 4 B
typedef struct {
    uint32_t seq;
    uint32_t ts_us;
    uint16_t gen;
    uint8_t  src;
    uint8_t  flags;
    uint32_t drops;
    uint16_t mode;      // 0xFFFF = 無 mode／中性
    uint16_t step;      // 0 = 冇；1..65535 = mode 內視覺幀報數
    uint8_t  _rsv[4];   // 剩 4 B 保留（epoch／flags 將來用）
} nc_px_hdr_t;
```

- `sizeof(nc_px_hdr_t) == 24` 不變；`nc_px_payload_off()` 仍然 64；slot 大小不變。
- `nc_px_engine_core.c` 的 `prd_hdr_t` mirror 要一齊改（而家冇用 mode／step）。
- 生產者寫入時序：先寫 payload、`mode`、`step`、其他 header 欄位，**最後**才由
  `commit` 寫 `seq`；reader acquire `seq` 後讀 metadata，保證 coherent。
- `nc_px_ring_put_ts()`／`nc_px_put()` 呢類 API 要決定係加 mode 參數定留低做
  `0xFFFF`；唔加就當中性 frame，唔可以留 garbage 喺 `_rsv`。
- **唔係 `nc_buf` 的 `off`／`len`**：`nc_buf` 每個 slot 有 u32 `off`／`len` 控制實際
  讀取範圍；pixel ring 係自己的 `nc_pixel_q`，每格係固定完整 frame，目前冇部分讀取
  範圍。若日後 pixel ring 要 partial range，要另外定義，唔好同 mode／step 混淆。

### 3.1 寫入語義

- **paint** 寫：`mode = 實際 layout 的 mode id`（唔係 render 的 requested target）；
  `step = 成功 commit 一個視覺幀後的 1-based steps_played`。
- SUBFRAMES > 1：同一個視覺幀的所有子幀寫**同一組** `mode`＋`step`；
  `nc_px_content_step_done()` 仍然在一次視覺幀完成後才 +1。
- 4 子幀次序：SPSC、單一 writer、嚴格 FIFO；write 次序由 paint 同一個 loop
  `sf=0..ns-1` 保證；環滿就由 `s_sf_done` 續，唔重交、唔跳格。
- **中性**：host raw push／舊 engine／fallback／熄燈未有 layout 可以寫
  `0xFFFF`＋`0`；pause／freeze 保持最後一格時保留該 mode tag。

### 3.2 Renderer 消費語義

- Renderer 只需要維護 **observed** state：`observed_mode = hdr->mode`、
  `observed_step = hdr->step`（重複的子幀用 assignment 係 idempotent，唔會變 4 步）。
- 如果要「每視覺幀一次 event」或判斷圈尾，才需要 grouping：
  用 step 值變化（同 mode／epoch 一齊比較）或加 `LAST_SUB` flag／子幀數。
- Renderer 唔好再自己 increment 一個與 paint 平行的步數；authority 只有 paint commit。

---

## 4. 全流程傳遞

### 4.0 實際拓撲：唔係 effect task → render_task 一條 ring

```text
pixel_effect_task
   │  effect pool（2 格雙緩衝；nc_pipe_effect_frame_t，只有 seq／plan_gen／值流）
   ▼
pixel_paint_task（抖動層＋配對層；同一個 task；唯一 ring writer）
   │  寫 nc_px_hdr_t + payload（R,G,B,W）
   ▼
nc_pixel_q pixel ring（render_task 宣告／init；SPSC，嚴格 FIFO）
   │  pixel_encode_task（畫波層；經 nc_render_encode_tick／acquire 讀）
   ▼
px_ready_t ready queue（現在只有 lane／slot／seq）
   ▼
render_task push（submit／reclaim）
```

- **中間係三層、兩個 task**：paint 一個 task 做抖動層＋配對層（`apply_dither` 在
  配對內圈），encode 一個 task 做畫波層；ring 夾在 paint（寫）同 encode／render（讀）
  中間。Effect task 再前一段，用 effect pool 交值流畀 paint。
- **Ring 唔係由 effect task 傳 pointer 畀 render_task**：ring region 係 render_task
  在 `px_declare`／`px_start` 宣告、`nc_px_ring_init()` 建立，paint 用
  `find_prd_ring()` 找回同一個 SPSC ring 做唯一 writer；encode／render 做 reader。
- **effect task 同 render_task 中間隔住 paint**，而且 effect→paint 是 effect pool
  （`nc_pipe_effect_frame_t`），唔係 pixel ring。現時 effect frame 只有
  `seq`／`plan_gen`／值流，冇 mode／step。
- 所以「paint commit 寫入 ring header 的 mode／step」只係由 ring 開始向後傳；
  如果要由 **effect task 一路帶到 render_task**，要先喺 `nc_pipe_effect_frame_t`
  都加對應 metadata，再接落 ring header。但因為步數權威仍然是 paint commit，
  effect 最多只可以帶 mode／plan_gen；最終 `step` 一定要 paint 寫。
- Ring 本身係 shared memory（唔係 message copy）；payload 仍然 zero-copy。
  metadata 係 header 的一部分，同一 SPSC／seq 發布契約底下跟住 slot 走。

#### 4.0.1 四個 task 的執行 context（唔可以當 encode task 係透明）

| 工作 | 實際執行 context | code 位置 |
|---|---|---|
| effect 值流 evaluate | `pixel_effect_task` | `tasks/pixel_effect_task/nc_px_effect_task.c` |
| layout／抖動＋配對／ring commit | `pixel_paint_task` | `tasks/pixel_paint_task/nc_px_paint_task.c` |
| ring acquire → backend encode → ready queue 入列 | **`pixel_encode_task`** | `tasks/render_task/nc_render_task.c` 的 `nc_render_encode_tick()`／`lane_encode()`，但由 encode task 的 loop 呼叫 |
| submit／reclaim／mode observed | `render_task` push loop | 同檔的 `px_push_loop()`／`lane_submit()`／`reclaim_all()` |

實際次序：

1. `pixel_effect_task` 出 effect frame → 寫入 effect pool（`nc_pipe_effect_frame_t`）。
2. `pixel_paint_task` 由 pool 取 frame，做 layout／配對／抖動，`nc_px_ring_begin_ex()` 取 ring 格，寫 `hdr->mode`／`hdr->step`＋payload，`nc_px_ring_commit()` 發布。
3. `pixel_encode_task` 每個 loop 做 `nc_render_encode_wait()`（等 render 的 timer beat）→ `nc_render_encode_tick()`。呢個 function 雖然住喺 render_task component，**係喺 encode task context 執行**：
   - `lane_encode()` 叫 backend 的 `acquire()`；
   - `acquire()` 內部 `nc_px_ring_take()` 由 ring 取下一格；
   - encode 完把 `px_ready_t` 放入 `s_px.ready` queue（queue 係 pixel_encode_task → render_task）。
4. `render_task` push loop：`reclaim_all()`（DMA 完成還 ring 格）→ `xQueueReceive(s_px.ready)` → `lane_submit()`（backend submit）。Observed step 就係喺呢邊由 `px_ready_t` 的 metadata snapshot 更新，唔係喺 paint 或 encode 時計。

> 所以係兩段通道：**effect pool（effect→paint）**、**pixel ring（paint→encode）**、
> 再加 **ready queue（encode→render）**。唔係 effect→render 一條 ring。

### 4.1 由 paint 起的全流程

```text
模式狀態（render_task 擁有）
   │  目標 mode／cycle（publish；request）
   ▼
pixel_paint_task（layout＋配對＋抖動＋commit）
   │  hdr->mode = 實際 layout 的 mode
   │  hdr->step = 1-based steps_played
   ▼
nc_pixel_q ring（FIFO，header 跟住 slot，唔 copy 像素）
   ▼
pixel_encode_task（acquire；把 mode／step／seq snapshot 落 px_ready_t）
   ▼
render_task push（submit／reclaim；mode manager 讀 snapshot，唔重讀 paint global）
   ▼
observed mode／step → UI／0x3103／status／mode 換場決策
```

- **snapshot 點**：`acquire()` 而家只交 payload／seq；metadata 要在 encode 前讀一次
  並放入 `px_ready_t`（或等價 item）。唔可以等到 DMA 完成／release 之後才讀 header，
  因為格可能已重用。
- 每 stage 只複製細小 metadata（4 B 起），唔複製像素；zero-copy 契約不變。
- **效果器（上游）唔可以靠 ring metadata**：ring 係輸出之後才有的資料；效果器
  產生第 N 幀時，ring 的第 N 幀未存在。若效果器要消費 mode／step 狀態，必須另外由
  mode manager publish 一個 read-only snapshot（或者改成 demand-driven），
  唔可以同 ring tag 混為一談。
- 模式目錄 `sys/mode`、cache dictionary owner、`store.ncst` 的 ownership 完全唔改；
  ring metadata 唔入 NCDICT。

### 4.2 換場 trigger：render_task 數 observed step 後發布新 mode

```text
render_task（mode manager）
   │  publish target mode／cycle
   ▼
paint（建 layout）→ 逐視覺幀 commit：hdr->mode + hdr->step
   ▼
ring → encode → render
   │  observed step = hdr->step（同一個 step 重複子幀只會覆寫同一個值）
   ▼
observed step 滿足 → render_task 發布下一個 mode／cycle（queue／on_end）
```

- Render_task 唔自己 increment step；佢用 paint 寫入 ring metadata 的
  authoritative observed step 判斷「滿足未」。
- Paint 對自己目前 mode 的步數負責：計到 `steps_total` 就停（唔好再產生超過
  目前 mode 的 frame），再由 render_task 收到 observed step 到頂後發布下一個 mode；
  否則 render 決定換場時，ring 可能已經積咗舊 mode 的多餘 frames。
- 同一個 mode 重播（step 由 1 再開始）要有 epoch／cycle 分辨；render_task 發布
  新 cycle，paint 重置 step，ring／UI 唔會將新一圈誤認成舊一圈。
- `steps_total` 由邊度來仍然要定：NCMODES（`steps`／`maxF`）／mode metadata 跟
  target 一起發布／paint 自己查 mode 表。Render_task 發新 mode 前一定要知道
  目標總步數或下一個 boundary。

### 4.3 具體 ring／mode 交界設計（提案）

1. **Header 預設值**：`ring_begin()` 目前會 `memset` 整個 header；我們喺 memset 之後
   預設 `mode = 0xFFFF`、`step = 0`，paint 再覆蓋成實際 mode／step。咁所有唔識
   mode 的 producer（host push、舊 engine、fallback）自動變中性，唔會讀到上一個
   slot 的殘留值。
2. **Producer（paint）**：每次 commit 前填 `hdr->mode`、`hdr->step`；4 子幀共用
   同一組值；`hdr->seq` 仍然由 `commit()` 最後發布。Paint 的 per-mode 步數用
   u32 計，header 只係寫 u16；到 `steps_total` 就停，唔再產生下一個視覺幀。
3. **Consumer 讀 metadata**：backend 的 `acquire()` 而家叫
   `nc_px_ring_take(..., NULL, seq)`（丟棄 header）；改成交返 header／metadata，
   `lane_encode()` 把 `mode／step／epoch` snapshot 落 `px_ready_t` 再交 push。
   I80 chunk 模式同一個 seq 會出現多個 ready item，所以 renderer 用
   `(mode, epoch, step)` 去重；同一 step 重複唔會重複計。
4. **Renderer observed**：正常路徑 `lane_submit()` 每次 submit 後（成功或失敗）叫
   mode manager 的 `observe(mode, epoch, step)`；encode failure／ready-queue full 的
   direct submit path 亦有 observe，避免最後一步失敗時 paint 已停而 manager 永遠等唔到
   total。佢只做 idempotent 更新，唔自己 increment。
   （`px_ready_t` 的 metadata 已喺 encode 前 snapshot；如要求 DMA 真正完成才算
   observed，就改在 reclaim 前讀 header。）
5. **換場 trigger**：mode manager 記住目前 target 的 `mode／epoch／steps_total`；
   observed step 到 `steps_total`，才由 render_task 選下一個 queue item／on_end
   行為，發布新 target＋新 epoch。Paint 收到新 target 才建新 layout；ring 舊 mode
   frames 仍然按 FIFO 出完。Render 可以提早俾 paint 一個 next preview 做 layout
   預建（保留現時 content 的 `prepare_next` 能力），避免換場 gap。
6. **Tick 位置（第一版建議）**：mode manager tick 放 push loop（submit／reclaim
   同一個 context），唔加新 loop，避免 `NC_TASK_LOOPS_MAX == 3` 同避免影響 LVGL 的
   `lcd_encode`／`lcd_out`。若實測 pending／hold 精度不足，再考慮獨立 mode loop。
7. **Effect boundary**：effect pool 唔加 mode／step（第一步）；effect 仍然只消費
   aprog／plan_gen。若以後要 effect task 真正消費 mode／step，另外 publish
   read-only snapshot，唔用 ring metadata（§4.1 已有解釋）。

---

## 5. Mode manager 喺 render_task 的形狀（未拍板部分）

### 5.1 要解決嘅介面

- `nc_px_content` 現時直接叫 paint 的 `nc_px_paint_apply_mode()`／
  `nc_px_paint_restart_plan()`／`nc_px_paint_fallback()`（effect layer → paint）。
  若搬入 render_task，**唔可以**由 render loop 直接拿 paint 的 `s_plan_mtx` 做長工作，
  會拖慢 push／lcd 輸出；要改成 mailbox／request，由 paint 自己任務執行。
- 模式狀態機（pending／stop／圈尾／queue／on_end）可以搬；layout build、plan／cache、
  配對、抖動留 paint；step 計數留 paint；effect 的 aprog／plan_gen handshake 保留。
- UI／指令的 request（0x3105、0x3106、0xF087…）仍然由 request entry 入；
  唔好變成 decode task 直接改 render task 的 mutable struct；要 request queue／volatile
  entry 的既有模式統一。

### 5.2 Tick／loop 的位置（已落地）

- `render_task` 現在（有 pixel＋LCD）有 3 個 loop：`push`、`lcd_encode`、`lcd_out`；
  `NC_TASK_LOOPS_MAX == 3`。**唔可以靜靜加第 4 個 loop**。
- 兩個可行方向（要揀）：
  1. **mode loop**：raise `NC_TASK_LOOPS_MAX`（檢查 task manager array／host tests），
     只在 `CONFIG_NETCORE_CONTENT` build 加；mode loop 係獨立 OS task，避免阻塞 lcd loops。
  2. **重用 push loop**：每圈順手 tick，唔加 loop；push loop 原本有 10 ms queue wait，
     pending／hold 精度會變 10 ms 级，亦要確保唔影響 submit／reclaim 節拍。
- `render_tick()` 係 esp_timer callback（ISR-like context），唔可以放 mode 狀態機／log／
  queue 操作；最多只可 give semaphore 喚醒 loop。
- 不管揀邊個，mode manager tick 都唔可以拿 paint 的長 lock、唔可以佈長 log；
  apply layout 嘅重工作要交返 paint。
- **2026-12-16 實作揀咗重用 push loop**：`px_push_loop()` 每圈（submit／reclaim 之後）
  叫 `nc_content_tick()`；唔加 loop、`NC_TASK_LOOPS_MAX` 保持 3，LCD loop 不受影響。

### 5.3 render↔paint↔effect 的 ownership

- `render_task` = 模式選擇／queue／on_end／published desired／observed state。
- `paint` = 實際 layout、mode 表、layout cache、步數計算（authority）、ring commit；
  對目前 mode 計到 `steps_total` 就停，等 renderer 收到 observed step 後發布下一個
  mode／cycle。
  Paint 仍然需要 mode 表同 plan；如果 mode manager 搬走，paint 要由 request 得到
  target mode id，再自己建 layout。
- `effect` = aprog／program evaluate；例如仍需 `plan_gen` 換場重建 wave table／pool。
  **效果器唔應該反過來控制 mode 決策**；佢只係狀態的 consumer（如果要做 step consumer，
  另議 §4 的 upstream state）。
- `lvgl_task` = 頁面生產者；唔掂 pixel ring／mode 狀態；只透過 weakly-linked
  `nc_px_paint_*`（或搬後的新 facade）讀 mode／step，唔好直接讀 render_task 的 static。

---

## 6. 呢個設計對 LVGL 嘅支援評估

**Metadata 本身**：`mode`＋`step` 只加在 pixel ring header，不涉及 LCD job 結構、
LVGL page buffer、stage 鏈；zero-copy 同 page slot 的 ownership 不變。所以論
「ring tag 改動」，LVGL 路徑**不受影響**。

**但搬 mode manager 入 render_task 有兩點要處理**：

1. **Loop／優先權**：見 §5.2。`render_task` 已經有 `push`＋`lcd_encode`＋`lcd_out` 三條；
   加新 loop 要 raise `NC_TASK_LOOPS_MAX`（或重用 push loop）。新 work 唔可以令
   `lcd_encode`／`lcd_out` 等待，否則 LVGL 頁率／互動會卡。Mode tick 唔可以拿
   paint 長 lock；apply layout 交返 paint。
2. **UI／指令 API**：`lvgl_task` 現時用 weak `nc_px_paint_*` 讀 `steps_played`／
   `steps_total`／`current_mode`（`nc_lvgl_task.c`、`nc_ui_spec.c`）。搬 ownership 後
   要保留 compatibility wrapper，或者統一改一個 read facade；`display-only` project
   （冇 pixel、只 LCD）仍然要 link 到 weak symbol（NULL 或 0），唔可以 link fail。
   Action table／0x3103 等如果跟 mode manager 搬去 render_task component，要注意
   render_task 目前冇 `nc4`／`mode` dependency；要加而不可以有 include cycle。

**結論**：LVGL 的資料流本身唔會被 ring tag 影響；但要真正做到「非常流暢」，必須
先解決 loop 上限／mode loop 排程同 UI facade 兼容，再上板量頁率、drops、fail。

---

## 7. 呢個設計對效果器嘅支援評估

- 效果器現時每個 loop 叫 `nc_content_tick()`；搬走後 effect loop 唔再有模式決策，
  只保留 aprog／wave table／值流，loop 更單純、理論上更省 CPU。
- 模式換場現時靠 `plan_gen`：paint 重建 aprog，effect snapshot 到新 gen 後重置
  `s_step`、rebuild wave；呢個 handshake **必須保留**，否則舊 mode values 會同新 layout
  混用。
- 效果器本地 `s_step` 係 program 相位，唔係 `steps_played`；ring 的 `step` 唔會自動
  成為 effect 相位。呢個分清楚就唔會雙重計數。
- **限制**：ring `mode`／`step` 係下游（paint→ring→render）事實；效果器係上游，
  唔可以聲稱「效果器消費 ring 的 step」而期待同一幀一致。若效果器要讀
  mode／step 來控制自己輸出，要由 mode manager publish 一個 read-only state，
  或者在 pipeline 改成 demand-driven；後者係另一個等級的改動。
- 換場時 ring 裡已有舊 mode frames：paint 要在 `steps_total` 到頂後停住（或由
  mode manager 明確 request），ring FIFO 會照順序出完；renderer 用 tag 分辨；
  新 mode 只可以喺 paint apply 完之後才 tag 新 frame。邊個時點更新 UI 的
  current mode（target／applied／observed）要定。

**結論**：保持現有 aprog／plan_gen handshake 的話，效果器核心運算路徑唔變、可以流暢；
但「效果器作為模式狀態 consumer」仍然要另外定義 read-only state，唔可以靠 ring tag。

---

## 8. 測試／驗收（實作時）

### Host

- header layout：`sizeof(nc_px_hdr_t)==24`、payload offset 64、slot 大小不變；
- `mode`／`step` write→commit→acquire round-trip；`0xFFFF`／`0` 中性 frame；
- 4 子幀全部同 tag、FIFO 次序、`seq` 仍每格 +1；
- ring full→resume 子幀唔重交；`px_ready_t` snapshot 唔會讀到被重用 header；
- mode lifecycle state machine（queue、play_count／loop／interval、on_end、
  hold、pause／stop、pending）搬出純 C 後加 host tests；
- 現有 45 支 host tests 全綠。

### Build

- pixel-only、pixel+LCD、display-only（LVGL 頁面）、content-off、release／tests；
- 如果 raise `NC_TASK_LOOPS_MAX`：task manager 陣列／host tests／boot 對齊；
- 確認 render_task 新增 dependency 冇 include cycle、冇把 display-only 拉入 pixel 依賴。

### 上板（未做；要另外安排）

- LVGL：頁率／`draws`／`fail`／`drops`／`errors`、旋鈕操作、OSD；
- pixel：四任務 running、50 fps、`starved`／`late`／`fail`／`drop`；
- 模式：0x3103、0x3105／0x3106、0xF06D／0xF06F／0xF087、on_end loop／next／stop；
- 注意 OTA 換版會 factory reset `/data`，要備份／還原 config、pixel、UI 資産。

---

## 9. 未決清單

> **2026-12-16 實作後：** `0xFFFF` 中性、協議 id、header `gen` 做 epoch、
> push-loop tick、`render_task` 直接擁有 content source、paint apply request、
> paint 自己停在 total、UI current mode 在 apply_done 更新 都已按下方方向落地。
> 仍未做：effect 真正消費 mode／step 的 read-only state；如果日後要做，另開設計。

1. `0xFFFF` 的正式語義＝「無 mode／中性」？
2. mode id 用協議 16-bit `0x01xx` 定 paint raw id？
3. `epoch／cycle` 用現有 `gen` 定另加？
4. mode manager 喺 render_task 的 tick 係新 loop（raise `NC_TASK_LOOPS_MAX`）
   定重用 push loop？
5. render_task 直接擁有 content source，定獨立 module 由 render_task 驅動？
6. render→paint 的 target apply 用 callback registration、weak symbol，定另有
   request API？
7. 效果器要唔要真正消費 mode／step state？如果係，read-only snapshot 定
   demand-driven？
8. 模式圈尾／換場：用家方向係 renderer 用 observed step 滿足後發布新 mode；
   具體 `steps_total` 由邊度取得、paint 幾時停、buffer 內舊 mode frame 點處理？
9. UI／0x3103 的 current mode 係 target、applied 定 observed？

---

## 10. 粗略落地次序（拍板後）

1. **只加 metadata**：ring header `mode`／`step`、paint stamp、4 子幀、ready snapshot、
   host tests；唔搬 ownership、唔改 LVGL／effect 行為。
2. **抽模式狀態機**：`nc_px_content` 抽成可 host test 的狀態機；切換 tick driver 到
   render_task（tick 位置／loop 方案已定）；保留舊 weak API facade。
3. **接 observed state／換場**：renderer 讀 tag、UI／status 讀 observed state；paint
   停止／apply 的 handshake；LVGL 回歸。
4. **效果器 consumer**（如需要）：另外 publish mode／step state；再評估 demand-driven。

---

## 11. 程式碼證據（現況）

- ring header：`firmware/components/sw/pixel/include/nc_pixel_core.h`
- ring FIFO／commit：`firmware/components/sw/pixel/nc_pixel_q.c`
- paint 寫 ring／子幀／commit 計步：`firmware/components/tasks/pixel_paint_task/nc_px_paint_task.c`
- 模式生命週期：`firmware/components/tasks/pixel_effect_task/nc_px_content.{c,h}`
- 六條模式指令：`firmware/components/tasks/pixel_effect_task/nc_px_content_action.c`
  （歷史；2026-12-16 搬 render_task，2026-12-30 0x31xx 產品指令再搬
  `firmware/components/action/pixel_action/nc_pixel_action.c`）
- effect loop 現時叫 `nc_content_tick()`：`firmware/components/tasks/pixel_effect_task/nc_px_effect_task.c`
- render loops／beat／push：`firmware/components/tasks/render_task/nc_render_task.c`
- LVGL 頁面／weak API：`firmware/components/tasks/lvgl_task/nc_lvgl_task.c`、
  `firmware/components/tasks/lvgl_task/nc_ui_spec.c`
- task loop 上限：`firmware/components/sys/task/include/nc_task.h`（`NC_TASK_LOOPS_MAX = 3`）
- 可見光 LVGL job contract：`firmware/components/tasks/lvgl_task/include/nc_display_out.h`

---

## 12. 實作結果與量測（2026-12-16）

### 12.1 落地內容

- `nc_px_content.{c,h}` 同 `nc_px_content_action.c` 由 `pixel_effect_task` 搬入
  `render_task`；effect task 唔再叫 `nc_content_tick()`；mode manager tick 改由
  `nc_render_task.c` 的 `px_push_loop()` 每圈叫。
- `nc_px_hdr_t` 加 `mode`（u16，`0xFFFF`＝中性）＋`step`（u16，0＝冇），仍然 24 B；
  `nc_px_ring_begin()` 預設兩格 metadata；新增 `nc_px_ring_hdr(q, seq)` 供 encode
  snapshot；engine 的 `prd_hdr_t` mirror 同步。
- paint 加本地 `mode_tag／steps_done／steps_total`：每次 commit 前寫
  `hdr->mode`、`hdr->step`、`hdr->gen`（epoch＝`s_plan_gen` 低 16 位），到 total
  就 freeze／停；4 子幀共用同一個 tag。paint 係唯一 ring writer。
- render：`px_ready_t` 帶 mode／step／epoch；`lane_submit()`（同 encode failure／
  direct fallback）叫 `nc_content_observe()`；manager idempotent 更新 observed step，
  到 observed total 後由 render push context 發布下一個 mode／cycle。
- paint 同 manager 之間改用 `nc_content_take_request()`：APPLY／RESTART／OFF；
  `nc_content_apply_done(ok, epoch, steps_total)` 回報。舊 `nc_px_paint_hook.h`
  及三個 paint callback 已刪；UI 用的 `nc_px_paint_*` 相容層保留。
- 順手修 `nc_px_ring_abort()`：原本 `SLOT_FREE` 嗰句被一個字面 `\n` 打斷變成註解，
  abort 後格永遠 FILLING；新的 abort／重用測試暴露咗，已改正。

### 12.2 驗證

- Host：`bash tools/hosttest/run_all.sh` → **45/45 全部通過**；`pixel_test`
  **415 passed, 0 failed**（新增 ring mode/step metadata、`ring_hdr()`、abort 重用）。
- Build（WSL，`idf=v6.1.1`）：
  - `ESP32-S3-Control-Panel-F --project ESP32-S3-Control-Panel-F-ModeTest`（pixel＋content＋LCD）✔
  - `ESP32-S3-Matrix --project ESP32-S3-Matrix-LED-Textkit`（pixel＋content）✔
  - `ESP32-S3-Control-Panel-F`（display-only）✔
- 上板（CP-F cid EAB4，ModeTest）：
  - 舊 baseline 係 `fw=3321fa24`／`app=52dc0e79`；新 image `fw=c514c87f-dirty`／
    `app=93886330`（WSL 建置）。
  - 新 image boot OK；mode 1 `demo_eyes` 160 步 × 20 ms＝3.2 s 正常播放／重播；
    `0x3103` 報 running、steps 前進；`0x3106 action=0` pause、`action=1` off／
    steps 0、`0x3105` set mode 恢復 running 全部通過。
  - LVGL：`control_panel` 正常、fps 48、`fail=0`、`flush_fail=0`、`pipe.drops=0`、
    `pipe.fail=0`、`ui.errors=0`；顯示 draws 增長同 baseline 接近。
  - OTA factory reset 後由 `.devtmp/board-backup-2026-12-16/` 還原 18 個
    config／pixel／ui 檔，hash 全部對上。

### 12.3 `render_task` CPU 量測

方法：經 WebMaster HTTP `GET /api/status?keys=rt`（`X-Actor: ai`）取
`run`（µs）前後差；每張 image **3 個 30 s window、由 reboot 後開始**；board
CP-F、ModeTest、控制面板 UI（`control_panel`）＋mode 1 `demo_eyes` 重播；
舊 image 同新 image 都用同一個備份資料；比較 `draws` delta 確認 workload
（舊 4,331／90 s、新 4,277／90 s，差約 1.2%）。`idf=v6.1.1 (WSL)` 兩邊一致。
`run` 係 u32，量測有做 wrap mask；唔用 `rt_us` 做分母。

| task（30 s window median） | 舊 `3321fa24` | 新 `c514c87f-dirty` | Δ |
|---|---:|---:|---:|
| `push` | 165.6 ms（0.551% core） | 202.5 ms（0.674% core） | **+36.9 ms／30 s＝+1.23 ms/s＝+0.123% 一個 core** |
| `lcd_encode` | 590.6 ms | 587.7 ms | −2.9 ms |
| `lcd_out` | 912.5 ms | 862.7 ms | −49.7 ms |
| **render loops 合計**（push＋lcd_encode＋lcd_out） | 1,672.3 ms（5.57% core） | 1,651.2 ms（5.50% core） | **−21.1 ms／30 s＝−0.070% core** |
| `effect` | 751.1 ms | 255.3 ms | −495.9 ms |
| `encode` | 243.7 ms | 251.4 ms | +7.7 ms |
| `paint` | 1,978.7 ms | 2,293.2 ms | +314.5 ms |
| `lvgl_loop` | 6,866.8 ms | 7,004.6 ms | +137.8 ms |
| `swdraw` | 4,370.2 ms | 4,301.9 ms | −68.3 ms |

- 直接答目標：**`render_task` 的 push loop 增加約 36.9 ms／30 s
  （1.23 ms 每秒、0.123% 一個 core、約 0.062% 兩核總容量）**；三個 window 的
  `push` 分別係舊 160.1／171.3／160.0 ms、新 200.3／202.5／208.8 ms（範圍唔重疊）。
- 同一時間 `effect` 減少約 495.9 ms／30 s（`nc_content_tick()` 已搬出 effect loop），
  `encode` 加約 7.7 ms（metadata snapshot）；`paint` 加約 314.5 ms。
  所以如果你問「render_task 整條」：push 增加、`lcd_out` 少約 50 ms，
  render loops 合計反而 **−21.1 ms／30 s（−0.070% core）**，冇整體變慢。
- 量測檔（本機、唔入 git）：`artifacts/mode_cpu_baseline_active.json`
  （舊）／`artifacts/mode_cpu_after.json`（新）。

### 12.4 仍然限制

- 未有 mode manager 狀態機的專用 host test（需要 ESP shim）；board 已覆蓋基本
  boot／loop／play／pause／off／set mode。
- effect 未真正消費 mode／step；ring metadata 只去 paint→encode→render，冇加
  `nc_pipe_effect_frame_t`。若要做 effect 的 step consumer，另設計 read-only state。
- mode manager tick 在 push loop，最壞約 10 ms（queue wait）精度；pending／hold
  用 wall-clock，日常 mode 步數仍由 paint commit 決定。
- `step` 係 u16（內部 u32）；`mode` 協議 id 用低 8 位；`gen` epoch 用低 16 位；
  冇加 65535 步硬限制（按用家定案）。

---

## 13. Mode schedule × subscriber mirror（2026-12-17）

> 用家在同日較早定案：mode manager 主要做 queue，同埋「話畀訂閱者知」現在／下一個 mode
> 同總步數；`pixel_effect_task`、`lvgl_task` 各自 cache、自己數自己的步、對比後自己
> 行動。**唔用 completion callback／唔回報**。Paint／encode 仍然係流水線；manager
> 自己嘅 observed step（paint 寫 ring metadata）保留，因為用家已確認「寫 step 的是
> pixel_paint_task」。

### 13.1 Shared state（`firmware/components/sys/mode/nc_mode_state.{h,c}`）

- `nc_mode_state_t`（publisher → subscribers 唯讀）：
  `seq`、`token`、`mode`（protocol id，0=off）、`frame_ms`、
  `step`／`steps_total`（manager 自己的 observed progress）、
  `next_mode`／`next_steps_total`／`next_token`（`flags` NEXT_VALID）、
  `play_state`、`on_end`。
- Publisher 單 writer：`nc_mode_state_publish()` 用 sequence lock（odd seq＝寫緊）；
  `nc_mode_state_get()` 可以跨 task/core 取 coherent snapshot。Snapshot 係 derived state，
  queue 仍只在 `nc_px_content`。
- `nc_mode_mirror_t` 係 subscriber 私有 cache + local step：
  - `nc_mode_mirror_sync()` 只喺 snapshot／seq 有變時處理，回傳 bitmask event。
  - `nc_mode_mirror_step(n)` 係「subscriber 自己做完 n 步」。到 total 有 next 就
    local token/mode switch（ADVANCE）；冇 next 就 clamp＋END，等 manager。
  - pause／stopped／mode 0 唔 step；`steps_total=0`（未知）唔自己 switch。
- Events：`INIT`（第一次 sync）、`RESYNC`（manager current 變／local 跟）、
  `ADVANCE`（local 自己到下一 instance）、`NEXT`（next info 變）、`STATE`
  （play_state／on_end／frame_ms 變）、`STOP`（active → mode 0）、`END`
  （local 到頂但未知 next）。全部 edge-triggered；mode 0 每 tick publish 只會第一次
  發 STOP（初版每 tick STOP 的 log flood 已修）。`follow_observed` flag（LVGL 用）
  停用 sync auto-advance／`nc_mode_mirror_step`，改為每 tick
  `nc_mode_mirror_reconcile_step` 跟 manager observed step。

### 13.2 Token／next 規則（避免同 mode 重播被誤讀）

- Manager `s_c.token` 只喺 `nc_content_apply_done(ok=true)` 成功後 +1（新 apply 或
  RESTART、同一 mode 重播都係新 instance）；`next_token = token + 1`。
- `peek_next_mode()` 用 `qview_t` 副本計 next：play_count 重播、single queue 的
  on_end next/stop、registry q_scan／appear／play_loop／play_interval；唔改 queue
  state。`q_scan(true)` 實際執行的規則保持原樣。
- **Pending apply window**：mode end 後 `q_scan(true)` 已推前，但 apply_done 未到、
  token 未 +1。呢段時間 publisher 用 `s_applying` 當 next（即將 apply 嘅 mode），
  唔用 queue 再下一格；token 仍係 current+1。避免 subscriber 提早 advance 去錯
  mode、apply 後要 RESYNC。
- Mirror idempotence：
  - local 自己 advance 去 token T+1（manager 仍 T）：見 `m->token == st->token + 1`
    → 保留 local current，唔將 manager 嘅 next（= local current）當再下一格。
  - manager 之後追上 T+1（token/mode 一樣）：同 instance，唔再 reset local step；
    只更新 next（NEXT）。
  - manager 前過 local 或跳多過一格（例如外來 set）：RESYNC 去 manager current/step。
  - 同 token 但 mode 唔同：以 manager 為準（token 重用／預測落空）→ RESYNC。
  - mode 0：STOP（只由 active 轉入時）＋local step/next 清；next valid 只在
    current 存在、ready、未 stop 時發。
- Manager 的 `step` 欄位仍然係 observed step（paint ring）；subscriber step 係自己
  數，唔靠 manager step 去 drive；呢個欄位只做 snapshot／比較／重 sync 參考。

### 13.3 Subscriber 怎樣用

- **pixel_effect_task**：每圈 `nc_mode_state_get()`＋`nc_mode_mirror_sync()`；每次
  成功 publish 一個視覺幀後 `nc_mode_mirror_step(1)`。當自己到 total（mirror ADVANCE
  或 END）、mode 0、paused/stopped、或 local token／mode 未同 manager 對上 →
  停產等 manager token；新 token 出現先繼續。冇 completion 送出。
  Manager token 在 paint apply_done 之後（下一個 push tick publish）才追上；effect
  會提早停喺自己 total（等於通常 paint 已經到 total／freeze），避免多產 frame。
- **lvgl_task**（實際喺 `nc_ui_spec.c` 的 `nc_ui_tick()`）：**唔用 elapsed／fps 計步**。
  每 tick sync mirror 後用 `nc_mode_mirror_reconcile_step()` 跟 manager 發佈的
  observed step；token／mode 只跟 manager（`follow_observed` mode：sync 唔自動
  advance、`nc_mode_mirror_step()` no-op）。`cp_update_timer()`／CP 綠點讀 mirror
  current mode/step/total；冇 pixel／mirror 冇 mode 就舊 weak `nc_px_paint_*` →
  catalog preview fallback。LVGL fps 只影響 UI 幾時讀到新 snapshot（實測 token
  update 12–16 ms），唔影響步數／mode 時間。
- Paint／encode／ring contract 冇改；observed step→manager→queue→apply 既路線保留。

### 13.4 驗證（2026-12-17，本機 final）

- Host：`bash tools/hosttest/run_all.sh` → 46/46；`tools/hosttest/modeState_test`
  **78 checks**（publisher roundtrip／seq、self-step、same-mode new token、manager
  ahead／behind、END→next-late、pause／stop／off、unknown total、STOP event 重發、
  follow_observed 唔自己 advance／reconcile only 同 token 校 step 等）。
- Board：`python3 tools/mode_matrix_test.py --base http://127.0.0.1:8011` →
  **91/91**（firmware `fw=c058e313-dirty`、app `4d413c60`；log 見 status §7.797）。
  覆蓋 mode 指令（0x3101/0x3103/0x3105/0x3106/0x3107/0xF06D/0xF06F/0xF087）、
  payload／type／id／empty 邊界、delay／pending 覆蓋／pause 取消 pending、on_end
  loop/stop/next、broadcast 0x3105/0x3106、local feed 忽略、self-fetch、
  auto_play queue（mmqa→mmqb→mmqc→mmqa、play_count=2、play_loop=1 skip）。
- Mirror health window（0.8 s 正常 loop，修正後）：`effect self-step 3`、LVGL self-step
  **0**、UI mirror token 更新 3 次、effect RESYNC 0、STOP-event flood 0。LVGL token
  lag（manager `mode 步數` → UI mirror RESYNC log）**[16, 12, 16] ms，max 16 ms**。
  Manual：self-fetch 2 → remote，feed 7 ids → 0xF085 7 modes reply
  `ok=1 n=7 named=7 src=2`（1.27 s），再 reload 返 local 2 modes。
- 相關上板 build/image：1,691,392 B（0x19cf00）、sha
  `b2a9e1debd6a1560f7ffeea79dfe41478032dda73c477076b0f946480031194b`。

### 13.5 限制／未做

- LVGL 已唔用 elapsed 自己數步（見 §13.3）：每 tick reconcile 到 manager observed
  step，token 更新量測 12–16 ms；舊 0.4–0.6 s 領先已移除。LVGL 自身 fps 唔再進入
  範圍計算。未見長期 timer 累積誤差；係因為 step 直接跟 manager。
- Effect 到 local total 後停產等 manager token；正常 boot／set／reload／auto
  queue 過，未做長時間 soak／manager 嚴重延遲 stress。
- `hold_ms` timing、`play_interval` 獨立 sequence 未逐項 assert；queue 基本語義
  （play_count／play_loop／on_end／auto_play）有。
- 外部 GPIO 0/1 adapter 仍未實作（pin／edge／debounce／local-vs-broadcast 未定）；
  UI confirm 仍直接 call `nc_px_paint_request_mode()`，未經 NC4 內部 command queue。
  Mode 指令本身已全部經 NC4 action queue；外部入口統一仲有呢部分未做。
- WebMaster file upload 仍偶爾 timeout waiting 0x2002／reload 慢，測試 script 用
  retry／等待；唔係今次 firmware 改動。
