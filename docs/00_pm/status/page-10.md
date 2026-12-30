# status · 第 10 頁 / 共 11 頁（§7.901–§7.1000）

> **分頁**：[← 上一頁](page-09.md) · [索引](../status.md) · [下一頁 →](page-11.md)
> **日期**：2026-12-22 – 2026-12-30　｜　**節數**：100　｜　每頁 100 個 §；原封由 `status.md` 切出。

---
<a id="7-901"></a>

### 7.901 2026-12-22（`drv_i2c` async submit worker：省 render_task ~1.8ms/frame）

- 用家：async 有必要——i80 畫波／其他任務需要時間，現時 output path 差不多用
  四分一時間；能省一點就一點。實作 **async submit**（唔用 IDF 單一 async
  device callback）：
  - `drv_i2c` 新增 `nc_i2c_drv_write_async(bus,addr,data,len,cb,ctx)`：data
    複製入 queue（depth 4、max 96 bytes），caller 即刻返回；driver 內部
    `i2c_w` worker task（core0、prio5、stack 3072）逐個做 sync write；完成後
    喺 **worker task context**（唔係 ISR）叫 `cb(ctx, err)`。另有
    `nc_i2c_drv_async_pending()`／`nc_i2c_drv_async_idle()`。
  - 好處：唔受 IDF「每 bus 只一個 async device」限制；buffer 由 driver copy，
    caller 可即刻重用；callback 可以安全 give semaphore／操作 backend；同 I80
    lane／reclaim 可以重疊。代價：一個 3 KB stack task＋一次 context switch。
  - 實作係 app-level worker，唔係 IDF `i2c_master_register_event_callbacks`；
    I2C ISR／wire time 不變（同 §7.900：66B≈3 次 ISR、avg 5.43µs、max 15µs）。
- **真機測試**（臨時 `lane_submit` 每 frame 用 async 寫 66 bytes 去 QMI8658
  0x6B；測完已還原；原 source 已 commit async driver）：
  - 10.01s：`render.frames` +501＝**50.04 fps**；`tx_us` **109 µs**
    （sync 版係 1913 µs；省咗 ~1.8 ms/frame，即 render_task blocked 由
    ~9.5% 降到 ~0.5%；省到嘅係 render_task 時間，唔係 wire time）。
  - callback：502 次／10.01s（≈1/frame）、**cb_err 0**；callback 平均
    **3.1 µs**、最大 **483 µs**（callback 喺 worker task context，被高 prio
    task／ISR preempt 嘅 wall time；body 只係 counter＋timer；唔係 ISR）。
  - 其他渲染任務：`eff avg 36.0→37.7 µs`、`pair avg 82.0→96.5 µs`（比 sync
    嘅 39.8／100.5 略低；仍然係微）；`F082 avg 19999 µs／sd 447／max 22514／
    bad0／late0／starved106`、`enc_us` last 918；FPS 50.04 不變。
  - `rt` 見到新 task `i2c_w`；heap 169411→164063（3 KB worker stack 差額）。
  - 對照 sync 版實測（§7.900）：相同 66B/frame、50 fps；sync 令 render_task
    blocked 1.9 ms，async 令 render_task 只做 copy+queue（~0.1 ms）。
- **CPU 預算澄清**：如果「四分一」係講 output path wall：I80 wire ~1.92 ms
  （DMA，唔係 CPU）＋ sync I2C 1.9 ms（task blocked，唔係 CPU）＋ encode/paint
  ~0.9 ms ≈ 4.7 ms／20 ms ≈ 24%。Async 唔會令 wire time 消失，但會令 I80
  submit/reclaim 唔再排喺 I2C 後面，render_task 每秒省 ~1.8ms；CPU 本身只係
  ~1 ms/frame（約 5% core1）＋ ISR 0.08%。結論：async 值得做（尤其 I80＋PCA
  多 lane／i80 畫波優先）；但唔可以期望 FPS 由 50 升，亦唔可以當佢係
  「CPU 25%→變少」。
- 下一步：PCA9685 device driver（12-bit／d_stay／0x70）＋ `LED_PCA9685` backend
  直接用 `nc_i2c_drv_write_async()`；backend 要有 double buffer／completion flag。
  I2C LCD 仍未支援。

<a id="7-902"></a>

### 7.902 2026-12-22（統一講清楚：線速／sync 等待／async 等待；100k×4 PCA 唔係 50fps）

- 之前把「線速時間」「sync call 阻塞」「async 後 render_task 等待」同唔同
  baud／device 數混住講，造成誤解；以下用單一標準：**傳輸期間 render_task
  可唔可以做其他事？**
- **名詞**：
  - **wire time（真實傳輸時間）**：I2C bus 上送 66 bytes 嘅時間（400k＝1.49ms、
    100k＝5.94ms、1MHz＝0.59ms，理論值；以 66 bytes×9 bits @baud 計）。
  - **sync 等待**：`nc_i2c_drv_write()` 阻塞 caller task 直至完成。400k 實測
    整個 `tx_us`（I80 submit＋I2C）＝**1913 µs**；期間 render_task 自己唔做得
    其他事（其他 task 仍可跑，CPU 唔忙）。
  - **async 等待**：`nc_i2c_drv_write_async()` 只 copy 66B＋入 queue 即返回。
    實測 `tx_us`（I80 submit＋async submit）＝**109 µs**（其中 I80 約 60–70 µs；
    render_task 真正等嘅只係 ~40–50 µs）。真正 1.9ms 傳輸由 `i2c_w` worker
    喺背景做；render_task **可以即刻做其他嘢**（I80 submit／reclaim／其他 lane）。
- **實測（1 塊 16ch @400k，QMI8658 66B ACK write；同 PCA 16ch 同線長）**：
  - wire ≈1.49ms；sync `tx_us` 1913µs；async `tx_us` 109µs；FPS 50.02→50.04；
    ISR 3 次/frame、avg5.43µs、max15µs（0.08% core）；async callback avg3.1µs。
  - 即 async 後 render_task 等待約 **0.1ms**，而傳輸時間約 **1.9ms**（約 1/19
    = 5%；符合「只用傳輸時間十分之一左右」嘅標準）。
- **邊個配置係幾多（唔好再混）**：

  | 配置 | 每 frame 總線速（理論） | Sync render 等待 | Async render 等待 | 實際／模型 FPS |
  |---|---:|---:|---:|---:|
  | 1×PCA @400k | 1.49 ms | 1.9 ms（實測） | **0.1 ms（實測）** | 50（兩者實測） |
  | 1×PCA @100k | 5.94 ms | ~6.4 ms（模型） | ~0.1 ms | 50（模型） |
  | 2×PCA @100k | 11.88 ms | ~12.3 ms | ~0.1 ms | 50（模型） |
  | 4×PCA @400k | 5.94 ms（單塊實測 1.9ms×4≈7.6ms） | ~7.6 ms | ~0.1 ms | 50（模型；未真機） |
  | **4×PCA @100k** | **23.76 ms** | **>20 ms → 掉 FPS** | **>20 ms → 掉 FPS** | **~42（模型；sync 實測 24ms→41.66）** |

- **更正**：之前講「100k 支援 4 個 PCA」係唔準確——**4 塊 @100k = 23.76ms／
  frame > 20ms → 最多 ~42fps，唔係 50fps**；「1.9ms 實測」係 **1 塊 @400k**，
  唔係 100k×4。100k 可以 50fps 嘅係 1 塊（5.94ms）或 2 塊（11.88ms）；4 塊要
  400k（5.94ms）或以上。
- **Async 可以／唔可以做到乜**：
  - ✅ 傳輸期間 render_task 做其他事（I80 submit/reclaim／其他 lane／下個
    ready）；cpu 空出；task-level overlap。
  - ❌ 唔會令 wire time 變短、唔會令 100k×4 由 23.76ms 變 <20ms、唔會增加 FPS
    上限；I2C bus 同一時間仍然係串行；async 唔會令 ISR 次數減少（仍 3 次/
    frame）。
  - 結論：用 async 係啱（尤其 I80＋PCA 多 lane）；但如果你嘅要求係 4 塊 @100k
    都要 50fps，硬件線速做唔到，需要 400k（或減少每 frame bytes／dirty channel）。

<a id="7-903"></a>

### 7.903 2026-12-22（更正：ALLCALL 廣播 vs unique address；「PCA×10」計法）

- 用家指出「以前計法可支援 PCA×10」同我講嘅 4×100k 衝突。查舊 mpy：
  - `mp_Net-Core/slave/driver/pca9685_drv.py`：`address:["0xFF"]` →
    掃到實體板後**只建一個 0x70 ALLCALL 廣播 controller**；每 frame `show()` 對
    0x70 寫**一筆** 64 bytes，bus 上**所有 PCA 同時收同一份資料**（舊 CP-F config
    正是 `address:["0xFF"]`）。`0x40/0x41` 才係單塊 address；多塊獨立要逐塊寫。
  - 所以舊「10 塊」計法基於 **broadcast**：10 塊唔會令 wire time ×10。
- **我嘅計算**：每塊每 frame `address(1) + reg 0x06(1) + 16ch×4 bytes(64) = 66 bytes`；
  每 byte 8 data＋1 ACK＝9 bits；`wire_us = 66×9×N / baud`：
  - 100k：5.94ms／塊；400k：1.49ms／塊；1MHz：0.59ms／塊。
  - **ALLCALL（0x70）**：N 塊收同一份 → **N 當 1**：100k 5.94ms、400k 1.49ms，
    所以 **10 塊 ALLCALL @100k = 50fps 可行**（模型；未真機 10 塊）；@400k 更鬆。
  - **unique address（每塊獨立）**：N 份 → 4×100k＝23.76ms → ~42fps；
    10×100k＝59.4ms → ~16.9fps；10×400k＝14.85ms → 50fps 模型（但實測單塊 sync
    wall 1.9ms → 10×≈19ms，好緊，建議 1MHz／多 bus／只寫 dirty）。
  - 之前講「4×100k=23.76ms／42fps」係 **unique address**，冇錯；
    但「100k 支援 4 塊」對 **ALLCALL** 嚟講係錯（ALLCALL 10 塊 @100k 都 5.94ms）。
    兩者係唔同 address mode，之前冇分開講，係我漏咗。
- **已更新模型** `tools/bench/render_i2c_bench.py`：加 `broadcast=True`；
  新 scenario：`PCA 10 塊 ALLCALL @100k → 5.94ms、50.00fps`；
  `PCA 10 塊 unique @400k → 14.85ms、50fps`；
  `PCA 10 塊 unique @100k → 59.4ms、16.85fps`；`4 塊 unique @100k → 42.10fps`。
- **新 PCA driver 要做**：照舊 mpy 支援 `address:["0xFF"]`（scan＋ALLCALL 0x70
  廣播）／`["0x70"]`／`["0x40"]`；先用實體 address 喚醒每塊（MODE1 0x31→prescale
  →0xA1，ALLCALL 位）再寫 0x70；UI 可切單塊 address，播放用廣播。
  ALLCALL 代價：**所有板收到同一份 16ch 資料**（唔係 10 塊獨立 160ch）；
  10 塊 @100k 實際仍受 bus capacitance／pull-up 影響（舊計法假設理想電線），
  真機要再驗。若你要 10 塊**獨立**內容，@100k 係 16.9fps；@400k 約 19ms
  實測外推好緊，1MHz 或分 bus／只寫改動 channel 先穩。

<a id="7-904"></a>

### 7.904 2026-12-22（用家模式：唔係 ALLCALL；逐塊 block write 已喺 66B 計法內）

- 用家澄清：唔係 ALLCALL 廣播；係**每塊 PCA 一次 block write 16 個 channel**
  （一次 address+reg 0x06+64 data），唔逐 channel 寫，所以 save 咗每 channel
  嘅 header。**我哋條式一直就係 block write**：
  - 每塊每 frame = address(1) + reg 0x06(1) + 64 data = **66 bytes**（header
    每塊只 2 bytes，唔係每 channel 2 bytes）；
  - 如果逐 channel 寫：16 × (address+reg+4 data) = 96 bytes＋每次 start/stop，
    時間多約 45%；舊 mpy `show()` 都係一次寫 64B，所以 old calc 應該同呢個一致。
- **差異來自 baud，唔係 header**：舊 `mp_Net-Core/ports/S3/ESP32-S3-Control_Panel_F/config.json`
  嘅 I2C `freq` 係 **400000**。如果舊「PCA×10」係 @**400k**、獨立 address、block：
  - 每塊 66B → 1.49 ms；10 塊 = **14.85 ms** < 20 ms → **50fps 可行**（模型）；
    同你以前計法接近。@1MHz 更鬆（10 塊 5.94 ms）。
  - 若 @**100k**：1 塊 5.94ms；4 塊 23.76ms→42fps；**10 塊 59.4ms→16.85fps**
    → 50fps 唔可能。之前我用 100k 嗰列去講「4 塊／10 塊」，同你舊 400k 計法
    對唔上，係我冇先問清 baud，抱歉。
- **實測 vs 理論**：400k 1 塊實測 sync wall **1.9ms**（QMI8658；包括 I80 submit
  約 60µs＋IDF sync chunk wakeup；純 wire 理論 1.49ms）。若 10 塊 @400k：
  理論 14.85ms，但用實測 overhead 外推 10×≈18.5–19ms／20ms → **好緊、冇乜
  margin**；PCA9685 唔似 QMI 會 clock stretch，實機可能近 1.5–1.6ms/塊，
  但要真有 10 塊才知。建議 10 塊 @400k 先用 async（render_task 唔使等）＋
  真機量；或 1MHz／分兩條 I2C bus／只寫有改動 channel。
- **Async 同 10 塊 @400k**：async 令 render_task 只等 ~0.1ms；但 `i2c_w` worker
  仍然要 serial 寫 10 塊（15–19ms）→ 接近 20ms 週期，worker 會長期忙；
  async 唔會令 10 塊變快，只係 render_task 可以喺傳輸期間做其他嘢；要確認
  worker 能否喺 20ms 內完成（真機 10 塊才知）。10 塊 @100k 用 async 都係
  16.85fps 上限。
- `tools/bench/render_i2c_bench.py` 已把 scenario 改名為
  `block/獨立 addr`，docstring 明寫 66B 係 block write（唔逐 channel）；
  `PCA 10 塊 block/獨立 addr @400k → 14.85ms、50fps`（模型）；
  `@100k → 59.4ms、16.85fps`。

<a id="7-905"></a>

### 7.905 2026-12-22（LED_PCA9685 第一版：write-only pca backend／pca_w task／render_task 不碰 I2C）

- **用家定案流程**（見 `docs/superpowers/plans/2026-12-22-pca9685-async-output.md`）：
  - LED 輸出係 **write-only channel**：`pca` backend `submit()` 只 copy snapshot 入
    queue（非阻塞），`reclaim` 即還 ring 格；獨立 `pca_w` task（core0 prio5）逐塊
    block write（address+0x06+64B=66B），唔等 reply；queue 滿＝drop（計數），
    **render_task 唔做 I2C、唔等 ACK**；其他 lane／效果不被阻塞。
  - 要 reply 的 I2C（scan／sensor read／control）留喺 `drv_i2c` 控制通道
    （hw_action/decode task），唔入 render_task。
  - 唔用 ALLCALL 廣播；每塊獨立 address；`px` 1..16（default 16）；canonical
    frame = Σ px；W byte → duty `(w<<4)|(w>>4)`；`d_stay` 12-bit。
- **新增**：
  - `firmware/components/exdriver/pca9685`：`nc_pca9685_put_duty()`／`prescale()`／
    `init()`（MODE1 0x31→PRESCALE→0xA1）／`write()`（block 64B）／`set_channel()`；
    `tools/hosttest/pca_test`（9/9）。
  - `nc_cfg_types.h`：`NC_LED_BACKEND_PCA9685`、`pca_n/pca_bus/pca_addr/pca_px/pca_dstay`；
    `nc_cfg_load.c apply_led_pca9685()`（逐塊 address；0x70/0xFF reject；px/d_stay；
    flatten）；`ncportgen._gen_led_pca9685()`＋`gen_led()` 優先分支。
  - `nc_pixel_backend_pca.c`（pca_w task、snapshot queue depth2、json=kind pca/
    frames/done/err/drop）；`nc_render.h` `nc_px_pca_cfg_t`；
    `nc_render_task.c` `led_backend_name`/`setup_backends` pca 分支；CMake 加
    `exdriver/pca9685`/`drv_i2c`；`ncportgen` fmt=ws2812w（codec unused）。
- **測試**：host `pca_test` 9/9、`cfgstruct_test` 275/275（LED_PCA9685 parse：
  3 塊／px total 40／dStay；0x70 reject）、`portgen_test`（generator pca_* 表／
  0x70 error）、`run_all` **全部通過**；Matrix build 927.9 KB（`0xe7f80`）pass；
  `sync_hardware --check` 只餘 CP-F 既有 RMT drift。
- **真機 proxy 驗證（臨時把 Matrix driver.json 加 LED_PCA9685，4 個 address 全用
  0x6B QMI8658 做 66B ACK target；測完已還原 driver.json／重建／OTA）**：
  - proxy build `app=2a2fd8fe`：`rt` 見到 `pca_w`(5)＋`i2c_w`(5)；`0xF071` ring =
    **pca.prd**、`tx_us 16 µs`、`enc_us 17 µs`（render_task 冇等 I2C）；
    `0xF082 avg 19999 µs`、n500；`0xF079` pca lane
    `{"kind":"pca","boards":4,"frames":5437,"done":5437,"err":0,"drop":93}`
    → 4×65 data bytes 實際經 I2C ACK 完成，err0；render 50fps tick 維持。
  - 限制：proxy 用 QMI 0x6B（不是 PCA9685；但 66B ACK 時序／ISR 同線長）；
    proxy boot 後 `/data` 寫入 error busy，pixel 資產未成功上傳 → `effect/pair` n0、
    mode 空，**未驗 PCA 效果畫面**；F079 pca json 缺 closing brace 已修（final
    build `a641c999` 含；proxy 是用未修 build 測，所以當時 F079 被截；F071 及
    pca 統計來自 raw F079）。
  - 還原 baseline：`app=a641c999`、i80 lane、mode rainbow、px64、
    frames 1476、late0、enc648µs、tx67µs；WebMaster 已收回 COM5。
- **未做**：真正 PCA9685 硬件 ×10、PCA UI（`pca.available`／scan target／channel
  output）、LED_PWM／LED_APA102 backend；`PCA9685` legacy device 仍 unimpl；
  proxy 未驗效果視覺；真機 10 塊 @400k 的實測 margin 待硬件。

<a id="7-906"></a>

### 7.906 2026-12-22（更正：render_task 必須掌握所有渲染；pca 係 lane，async 只係 I2C transport）

- **用家更正**：上一版把「LED 輸出脫離 render_task」講錯；**render_task 必須掌握所有
  渲染流程（LED／LCD）**。需要 reply 的 I2C 裝置由用家另開一條線／其他 task 管理；
  LED 這類唔需要 reply 的輸出應該進入 render_task；I2C async 係必要（爭取 CPU／時間）。
  → 修正方向：**唔要獨立 `pca_w` 渲染 task**；`pca` backend 係 render_task 一條 lane；
  async 只用於 I2C transport。
- **最終實作（本 commit）**：
  - `nc_pixel_backend_pca.c`：render_task 的 pca backend 擁有 acquire／encode／submit／
    reclaim；`submit` 逐塊 build 65B block、call `nc_i2c_drv_write_async()` 即返；
    `done_cb` 喺 `i2c_w` task context 更新 done/err；queue 滿 drop；`reclaim` 即 release
    ring；**冇 pca_w task、冇獨立 queue/snapshot task**。
  - `drv_i2c`：async queue 由 4 → **32 entries**；`i2c_w`（core0 prio5）做 async transport
    （sync IDF write 喺 worker 內；data 由 caller copy 入 queue）。控制 scan／read 留
    `drv_i2c` 同步控制 channel，由其他 task 呼叫，唔入 render_task。
  - `exdriver/pca9685`：新增 `nc_pca9685_build_block()`；`init`／d_stay neutral 在 backend
    建立時一次（非 frame path）。
- **新 proxy 真機驗證**（temp LED_PCA9685 4×0x6B QMI；pixel 6 檔成功上傳）：
  - `app=c42642cd`，fw `849c38e8-dirty`；`rt` 只有 **`i2c_w`**（冇 pca_w）；
  - `0xF079` lane：`be:"pca"`, `ring:"pca.prd"`, `px:64`,
    `{"kind":"pca","boards":4,"pending":2,"frames":7392,"done":7390,"err":0,"drop":120}`；
  - `0xF071`：mode **rgb_breath**（pixel 效果有行）、`enc_us 20`、`tx_us 111`、
    FPS **50.05**（501/10.01s）；`F082 avg19999 / sd267 / max21430 / bad0 / late0`；
    `eff avg 35.9`、`pair avg 103.0`。
  - 即：render_task 掌握 pca lane；效果／pair 有行；I2C 傳輸由 `i2c_w` async 做；
    render_task 唔使等 1.9ms。`drop120/7512` 板寫（~1.6%）係 QMI proxy＋queue32 下
    觀察；真 PCA ×10 要再 balance／可能需要更大 queue。
  - 測完還原 baseline：driver.json revert、rebuild、OTA **app `77cd6cea`**、
    i80 rainbow 64px（late1 at sample）、WebMaster 收回 COM5。
- **未做**：真 PCA9685 ×10 @400k、PCA UI、LED_PWM／LED_APA102。細節設計已更新
  `docs/superpowers/plans/2026-12-22-pca9685-async-output.md`（移除 pca_w／脫離 render_task 講法）。

<a id="7-907"></a>

### 7.907 2026-12-22（driver 同 hw 分家：`drv_pca9685` → `components/exdriver/pca9685`）

- 用家問 PCA9685 放 `components/driver/drv_pca9685` 好尷尬：佢係「具體晶片」定
  「硬件 driver」？查 `docs/03_notes/behavior-taxonomy.md`／`driver-layer.md` 權威表：
  - **`driver/drv_*`** = 周邊／匯流排（install／scan／read／write／腳位／baud；
    `drv_i2c`、`drv_i80`、`drv_spi`、`drv_rmt`…）；只知自己那條周邊。
  - **`hw/<chip>/`** = 具體晶片（用 bus 讀寫寄存器／晶片序列；例：
    `components/hw/<chip>/` → `pca9685`）；`hw` 可以依賴 bus／driver，唔可以反向。
  - `hw/` 之前刻意未建（「等第二顆具體晶片才建」）；PCA9685 就係第一顆。
- **已搬**：`firmware/components/driver/drv_pca9685/` →
  **`firmware/components/exdriver/pca9685/`**（component 名 `pca9685`）；`firmware/CMakeLists.txt`
  加 `components/hw` 到 EXTRA_COMPONENT_DIRS；`render_task` PRIV_REQUIRES 改
  `pca9685`；`tools/hosttest/pca_test/run.sh` 路徑更新；docs（component-layout／
  behavior-taxonomy／driver-layer）更新。
- **責任邊界（最終）**：
  - `firmware/components/exdriver/pca9685`：PCA9685 寄存器 map、prescale、init 序列、
    `put_duty`／`build_block`／block write；**只經 `drv_i2c` 做 bus transaction**；
    唔開 task、唔讀 config、唔知 render/NC4。
  - `firmware/components/tasks/render_task/nc_pixel_backend_pca.c`：**render_task
    所有渲染流程嘅 pca lane**（acquire／encode／submit／reclaim；用 async
    `nc_i2c_drv_write_async`，render_task 唔等 I2C）——所以 driver 搬走唔影響
    「render_task 掌握所有渲染」。
  - `firmware/components/driver/drv_i2c`：I2C bus controller＋async transport；
    控制 scan/read 留呢層，由其他 task 管。
- **WS2812 點解唔搬入 hw/**：WS2812／APA102 係 **wire protocol**，冇寄存器 map；
  現行設計係 `sw/pixel` 共用 codec（waveform／bit stream；host test 同一份）＋
  `driver/drv_i80`／`drv_rmt`／`drv_spi` 通用 bus＋`tasks/render_task` backend
  轉接。所以唔係「晶片 driver」；除非將來有 chip-specific 初始化序列，才考慮
  `hw/ws2812`。TFT／ST7789 目前是 `sw/tft` panel＋bus；唔屬今次 move。
- 驗證：Matrix build pass **928.1 KB（0xe8070）**；`pca_test` **11/11**；
  path-only move 唔改行為，board 仍然 baseline app `77cd6cea`（i80 rainbow）。

<a id="7-908"></a>

### 7.908 2026-12-22（再簡化：`hw/` → `exdriver/`；外部硬件 driver 一個家）

- 用家再澄清：PCA9685 經 I2C 操作，本質就係**軟件 driver**；唔想太多概念
  （driver／hw／sw…）。如果要有個家，傾向 `components/exhw` 或者 `exdriver`，
  WS2812／APA102 都係控制外部硬件，也可以放進去。
- **決定**：用 **`components/exdriver/`** = 外部硬件 driver（晶片／協議；軟件）。
  已將 `components/hw/pca9685` → **`components/exdriver/pca9685`**；移除 `hw/`
  概念；firmware CMake extra dir 改 `components/exdriver`；component 名
  `pca9685` 不變；render_task `PRIV_REQUIRES pca9685` 不變；pca_test path 更新；
  docs（component-layout／behavior-taxonomy／driver-layer）用 exdriver 措辭。
- **簡化後所有權**：
  - `driver/drv_*`：bus／周邊（drv_i2c／drv_i80／drv_spi／drv_rmt…）。
  - `exdriver/<chip>`：外部硬件 driver（PCA9685；將來 XL9555／GT1151Q 等）；
    用 bus 讀寫外部晶片／協議，係軟件；唔開 task／唔讀 config／唔管 render。
  - `tasks/render_task`：所有渲染流程（pca 係其中一條 lane；async submit）。
  - `sw/pixel`：純 codec／環／engine 工具。
  - 即係唔再分「hw vs 軟件」；只分「bus driver vs 外部硬件 driver vs render flow」。
- **WS2812／APA102**：概念上都屬外部硬件 driver，可以搬入 `exdriver/`。但現時
  protocol codec 係 `sw/pixel/nc_pixel_encode.c`（~1120 行，I80／RMT／SPI 三條
  bus 共用，host `pixel_test` 同 `nc_pixel_bench.c` 直接編它）；若搬去
  `exdriver/led_protocol` 要同時拆 bench／改 CMake／改 host test paths 同
  pipeline contract，唔係單純 rename。今次先搬 PCA（新 chip 第一顆），
  WS2812／APA102 搬入 exdriver 留作下一 refactor（或你指定要即刻搬我就做）。
- 驗證：build pass **928.1 KB（0xe8070）**；`pca_test` **11/11**；
  path-only rename 唔改行為；board 仍 baseline app `77cd6cea`。

<a id="7-909"></a>

### 7.909 2026-12-22（定案命名／分類：`driver/drv_*` vs `exdriver/drv_*` vs `sw`）

- 用家拍板：
  - 命名要統一 **`drv_*`**（例如 `drv_enc`、`drv_i2c`）；
  - **`drv_enc` 都應該搬去 `exdriver`**（佢係外部旋轉編碼器／按鍵 device driver，
    雖然用 PCNT／GPIO 周邊）；
  - **`led_protocol` 屬 `sw`**；之前搬去 exdriver 係錯，已搬返 `sw/pixel`；
    WS2812／APA102 protocol codec＋bench 留在 `sw/pixel`。
- **最終分類（只記呢三層）**：
  | 位置 | 係乜 | 例子 |
  |---|---|---|
  | `driver/drv_*` | ESP32 **內建周邊／匯流排 controller**（線路點行） | `drv_i2c`、`drv_i80`、`drv_spi`、`drv_rmt`、`drv_uart`、`drv_pwm`、`drv_sd`、`drv_usb` |
  | `exdriver/drv_*` | **外部硬件 device driver**（外部晶片／裝置點用；用 driver；軟件） | `drv_pca9685`、`drv_enc`；將來 XL9555 等 |
  | `sw/` | **純軟件工具／protocol codec**（唔碰 bus／GPIO／task） | `sw/pixel/nc_pixel_encode.c`（WS2812／APA102）、bench、環、engine |
  - `tasks/render_task`：所有渲染流程（pca lane）；`nc_pixel_backend_pca.c` 用
    `exdriver/drv_pca9685`；async 由 `driver/drv_i2c` transport。`hw/` 概念已冇。
- **已做**：
  - `firmware/components/exdriver/pca9685` → **`exdriver/drv_pca9685`**（component 名
    `drv_pca9685`）；render_task PRIV_REQUIRES 改 `drv_pca9685`；pca_test path；
    docs 路徑更新。
  - `firmware/components/driver/drv_enc` → **`exdriver/drv_enc`**（component 名不變
    `drv_enc`；enc_test path 更新）。
  - `led_protocol`（codec＋bench）已搬返 `sw/pixel`；sw/pixel CMake、render_task／
    main CMake、pixel_test 全部還原；`led_protocol` component 刪除。
- 驗證：Matrix build **928.1 KB（`0xe8070`）** pass；`pca_test` **11/11**、
  `enc_test` **20/20**、`pixel_test` **434 passed**；board 仍 baseline
  `app=77cd6cea`；WebMaster COM5。

<a id="7-910"></a>

### 7.910 2026-12-22（WS2812／APA102 分離入 exdriver；effects 搬入 sw/effects）

- 用家要求：
  - **WS2812／APA102 分離**出 `sw/pixel` → `exdriver/drv_ws2812`、
    `exdriver/drv_apa102`；
  - `firmware/components/effects` → **`firmware/components/sw/effects`**；
  - 處理完做測試。
- **已做**：
  - 新增 `exdriver/drv_ws2812`：`nc_pixel_encode.c`（共用 codec base／format table／
    dither／lane order＋WS2812／WS2812W／WS2815 zero-code waveform、I80 bus packing）；
    `include/nc_pixel_codec_priv.h` 放共用 struct（private）。
  - 新增 `exdriver/drv_apa102`：`nc_apa102_codec.c`（由原檔抽出
    `nc_px_codec_spi_frame`：APA102／WS2801 clocked SPI conversion）；PRIV_REQUIRES
    `drv_ws2812`。
  - `sw/pixel`：移除 `nc_pixel_encode.c`；保留環（buffer）／engine／bench；
    `PRIV_REQUIRES drv_ws2812 drv_apa102`（bench 用）。`render_task`／`main` CMake
    加 `drv_ws2812 drv_apa102`；host `pixel_test` 編兩個 driver 檔。
  - `components/effects` → **`components/sw/effects`**（`pixel_effects/` 不變）；
    `firmware/CMakeLists.txt`、`pxEngine_test` path、相關 docs 更新。
    CMake 收 `components/sw/effects/pixel_effects`；`components/effects` 已冇。
  - `nc_pixel_encode.c`／`nc_pixel_core.h`／`board.py`／`ncportgen.py`／docs 路徑更新。
- **測試**（全部通過）：
  - `bash tools/hosttest/run_all.sh` → **全部通過**；
  - `pixel_test` **434 passed, 0 failed**；
  - Matrix build **928.1 KB（`0xe8070`）** pass（+0 B；功能不變）；
  - 真機 OTA：`app=16fc64aa`；重上 pixel 資產後 mode `rainbow`、px64、
    **49.97 fps**（500 frames／10.01s）、`enc 633µs`／`tx 65µs`、i80 lane
    submitted 2063 == done 2063、fail0；`F082 avg19999 / bad0`；WebMaster 收回 COM5。

<a id="7-911"></a>

### 7.911 2026-12-22（文件：逐檔歸類指南 `docs/03_notes/file-placement.md`）

- 用家要求：更新文件，講清楚每個檔點解住喺個位／應該點歸類。
- 新增 **`docs/03_notes/file-placement.md`**：一句話判準、決策順序、逐層逐檔表
  （driver／exdriver／sw/pixel／sw/effects／tasks/render_task）、10 個邊界判斷例子、
  加新檔規則、舊名對照。
  - `driver/drv_*`＝ESP32 內建周邊／匯流排（drv_i2c／i80／spi／rmt／pwm／uart／sd／usb）；
  - `exdriver/drv_*`＝外部硬件 driver（drv_pca9685／drv_ws2812／drv_apa102／drv_enc）；
  - `sw/pixel`＝pixel 任務緩衝（環）／契約 header／engine／bench；
  - `sw/effects/pixel_effects`＝效果實作；
  - `tasks/render_task`＝所有渲染 flow（pca 係 lane；async 喺 drv_i2c `i2c_w`）。
- 更新 `docs/README.md` 索引（加 file-placement、更新 driver-layer／component-layout 描述）、
  `component-layout.md`、`behavior-taxonomy.md`、`driver-layer.md` 連結與過時行。
- 程式無改動；前節測試結果維持：`run_all` 全過、pixel_test 434、Matrix build 928.1KB、
  真機 app=16fc64aa i80 rainbow 49.97fps。

<a id="7-912"></a>

### 7.912 2026-12-22（共用 codec base 放返 `sw/pixel`；drivers 只留 protocol）

- 用家修正：有共用嘅嘢就應該放返 `sw/pixel`，因為呢層確實係共用 pixel 工具；
  `drv_ws2812`／`drv_apa102` 只做 protocol（zero-code vs clocked）。
- **最終分工**：
  - `sw/pixel/nc_pixel_codec.c`：共用 LED codec base（format table／`nc_px_format_*`／
    `nc_px_wave_default`／dither／lane order／codec object `nc_px_codec_init/new/free/frame/...`）；
  - `sw/pixel/include/nc_pixel_codec_priv.h`：內部 struct；
  - `drv_ws2812/nc_ws2812_codec.c`：WS2812／WS2812W／WS2815 zero-code waveform＋
    I80 bus packing；`drv_ws2812/nc_pixel_bench.c`（bench 要 WS＋APA 兩個 protocol，
    所以跟 protocol drivers；避免 sw→drv 循環）；
  - `drv_apa102/nc_apa102_codec.c`：APA102／WS2801 clocked SPI；`PRIV_REQUIRES pixel`
    （唔再依賴 drv_ws2812）。
  - `sw/pixel` 唔再 `PRIV_REQUIRES` drivers；`drv_ws2812` `PRIV_REQUIRES pixel drv_apa102
    esp_timer heap`；`render_task`／`main` 仍 require 兩個 drivers。
  - `file-placement.md`／component-layout／driver-layer／README／comments 全部更新。
- **測試**：`run_all` 全部通過；`pixel_test` **434 passed**；Matrix build **928.1 KB
  （`0xe8090`）** pass；真機 OTA **`app=ab592876`**：mode `rainbow`、px64、
  **49.97 fps**（500/10.01s）、`enc 668µs`／`tx 61µs`、i80 submitted 2065 == done 2065、
  fail0；`F082 avg19999 / bad0`；WebMaster 收回 COM5。

<a id="7-913"></a>

### 7.913 2026-12-22（8×8 單像素乒乓 NCE `pong8_effects`；Matrix `--tests` 映像；64 LED「只亮前 8 位」測試）

> 同日更新：用家覺得 pong8 只沿一條對角來回太無聊 → §7.914 以 `dvd_effects`
> （W×H／speed／jitter 可調、DVD 式微調）取代；`pong8_effects` 已刪。

- 用家：交第一個乾淨版之前做小測試——(1) 64 粒 LED 只亮鏈索引 0..7；(2) NCE 8×8 乒乓：
  一粒像素喺 8×8 彈、其他全黑（冇背景光）、每撞一次邊界轉一次色。
- **新增 `modules/effects/pong8_effects/`**：`pong8_effects.wat`、`build.json`
  （kind=effect abi=2 mem=65536 px=64 layer=4）、`README.md`、`pong8_sim.mjs`。
  `python3 tools/ncm_build.py pong8_effects` → `modules/out/pong8_effects.nce`
  **1048 B**（wasm 968 B；sha256 `332691ea…`）。
  - OUT region 0 = **192 B = 64 px × 3 B**（row-major `y*8+x`、RGB）；IN params 16 B；
    extras schema 24 B（`ball_speed` 1..8 def3 → interval = 120000/speed µs，每 tick 讀）。
  - 每 tick 清 192 B 再畫 **1 粒**；8 色 palette（紅橙黃綠青藍紫粉）。起始 (0,1)、
    vx=vy=1；撞邊 clamp＋反轉 → **32-step 週期**（16 格路徑、8 次撞邊）；
    x−y 奇數斜線 → **永遠唔撞角**（每次碰撞只轉一次色）。預設 speed3 = 40 ms／步。
  - Host sim `node modules/effects/pong8_effects/pong8_sim.mjs`：**16606 assertions PASS**
    （逐 tick 只 1 粒非黑、位置／palette 對 model；64 s 回起點；動態 speed 唔 reset；
    0／99 clamp 做 1／8；t 過 32-bit µs wrap 照行）。
- **Matrix 嘅 NCE 要 `--tests` 映像**：release（當時 app `ab592876`／fw `7ab92449-dirty`）
  冇 NCM（`NC_ENABLE_TESTS` 才編 `sw/plugin`＋`sys/ncm`；release `EXCLUDE_COMPONENTS ncm`）→
  上 `.nce` 後 `status ncm {}`、`nce pub 0`、`NCE skip_prog：bar64_effects mailbox nv=0`。
  要真機測 NCE：Windows native IDF（`.testenv/idf.cmd`；今次 WSL `E_ACCESSDENIED`）
  build `ESP32-S3-Matrix-LED-Textkit --tests`（`NC_TEST_IDS=0,3,4`、`NC_DISPLAY=OFF`）→
  image **1,089,968 B（0x10a1b0）**、app 分區 0x180000 尚餘 31%、sha256 `db612aad…`；
  備份 `artifacts/backup/matrix_tests_4308f150_20261222.bin`；舊 release 備份
  `artifacts/backup/matrix_release_ab592876_20261222.bin`。
  - Windows build 注意：`TEMP/TMP` 要指去 workspace（預設 %TEMP% 被拒 → GCC
    `Cannot create temporary file`）；subprocess pipe 要 sandbox 放寬（WinError 5）。
  - WebMaster OTA → `fw=4308f150`、`app=b545dc6c`、`idf=v6.1.1`、`rst=3`；換 fw hash →
    `fw_new=1` → `/data` wipe；`/data/pixel` 唔喺 project seed → 要重上 baseline `/pixel` 樹
    （effects.json／map／3 modes／README）＋測試檔。pixel 目錄唔齊時 `show_nlist 0`、mode 空白。
  - tests 映像都係**開機時** `ncm_declare` 掃 `/data/pixel/effects` 嘅 `.nce` 決定 ncm arena：
    冇 `.nce` → arena=0 → ncm 任務唔啟動（`started=0`）；之後再 upload `.nce` 都唔會 load → 要 reboot。
- **first8 測試**：`bar64_effects.nce`（618 B；width=8、level=160、reverse=0）＋
  `first8` mode（id70、pixel_n 192、`write:"rgb"`）＋registry `["first8"]`；reboot 後：
  0xF06B slice [0,64)：**index 0..7 = `a0a0a0`（灰白 160），index 8..63 = `000000`**
  （連續 3 張一致）；`0xF079` mode=first8、jobs1 runs1 skipped0；`nce` pub 497→2464 px192；
  `ncm` live bar64_effects bad0。用家肉眼確認「有一條邊邊 8 粒、純次序亮起」。
  映射採 **row-major `index = y*8+x`**：Zephyr `led-strip-matrix` DTS `circulative`＋driver
  `y*8+x`、Waveshare Color/Game demo `row*8+col`、xcr4k／Draeger 實機報告
  （index0 左上 → index63 右下）；Waveshare Font demo 用 `NEO_MATRIX_COLUMNS` 係 stale／不一致，唔跟。
- **pong8 真機**（刪 bar64／first8；只留 `pong8_effects.nce`＋`pong8` mode id71＋registry
  `["pong8"]`；reboot；tests image）：
  - `0xF079`：mode `pong8`、px64、jobs1 runs1 naprog1 **skipped0**；`0xF071`：eff avg **51 µs**／
    pair 93 µs／render `frame_us` 20003。
  - `0xF081` clear→10.08 s：**n=504（50.0 fps）、avg 20002 µs、sd 298、min 18106、
    max 21906、bad0**。
  - `status ncm`：live pong8_effects、backend wamr、**bad0 strikes0**、us 687、
    `p[192,1,0,1,0,0]`＋np1（ball_speed=3）；`nce` `pub 14160 px192`；
    `effect_registry.ncst` assets8 有 `pong8_effects` nce params（`ball_speed` 1..8 def3）。
  - **412 張 0xF06B snapshot／19.95 s（seq 1225..2220）**：每張 exactly 1 粒非黑、
    其餘 63 粒 000000；RGB 全中 8 色 palette、W=0；覆蓋 32-step 週期全部 32 個 state／
    16 個位置／8 色；k 非遞減（dk：0×15、1×316、2×79），0 backward；410 個 transition
    對照 model 撞邊次數（共 **120 次**）→ **0 colour mismatch**。→ 證實每撞一次邊界轉一次色。
    （0xF06B 第一次 call 會回上一個 snapshot（stale）；分析已丟第一筆。）
  - ⚠ **熱 upload／reload 會錯殺 NCE**：wall 超 16 ms 連續 8 次 → `連續 8 次超支 → 停用`
    （bad=1；`slot_tick` 20 s 開機寬限只包開機，包唔到之後 upload 觸發嘅 reload／prebuild）。
    今次一次 upload registry 後 pong8 被停用，reboot 後回復。另一次熱上載 `pong8.json`
    中途 **`rst=4`（panic）** 重開（當時 live 係 bar64，未係 pong8；重開後正常）。
    → 今次流程：**一次過放好檔案再 reboot**；tests 映像熱 reload 穩定性待查。
- 未做：用家講明之後才做「大掃除」test-only 項目（盤點：`main.c` dead test defines、
  無條件編入嘅 pixel bench／診斷、`nc_ui_demo`、ModeTest／EffectPerf／lab 等；今次冇刪）。
  `/cache/effect_registry.ncst` 嘅 `[效果] wave · builtin_c` 係 capability registry 嘅
  builtin C descriptor（wave／solid／ramp），同 live 效果／NCE assets 分開。

<a id="7-914"></a>

### 7.914 2026-12-22（`pong8_effects` → `dvd_effects`：DVD 式單像素彈跳，W×H／speed／jitter 可調）

- 用家：pong8 一直只喺同一條對角線來回「太無聊」；要舊式 DVD 螢幕保護嗰種——「大致有方向
  但會有少少微調」，唔好永遠同一條對角；速度可調；要可以輸入矩陣闊高（而家 8×8，下次 16×16）。
- **刪 `modules/effects/pong8_effects/`（4 檔）；新增 `modules/effects/dvd_effects/`**：
  `dvd_effects.wat`、`build.json`（abi2 mem65536 px256 layer4）、`README.md`、`dvd_sim.mjs`。
  `python3 tools/ncm_build.py dvd_effects` → `modules/out/dvd_effects.nce` **1781 B**
  （wasm 1701 B；sha256 `93628982…`）。
  - OUT 768 B = 256 px × 3 B（row-major `y*W+x`、RGB）；只用 W×H，其餘每 tick 清 0。
  - extras（slot6..9）：`width` 2..64 def8、`height` 2..64 def8（W*H>256 → h=256/w）、
    `ball_speed` 1..8 def3（interval=120000/speed µs）、`jitter` 0..8 def4。
    **`pixel_n` 要 = W*H*3**（8×8 192、16×16 768）。
  - 運動：16 subpx = 1 px；x 固定 ±16（1 px/step）、y ±{4,8,12}（0.25–0.75 px/step）；
    每次撞牆（非撞角）50% 機會 ±jitter 調 |vy|（clamp 4..12）→ 斜率游走；LCG seed 0x12345678。
    撞角兩軸反轉、只轉一色（略過 jitter）。起始格中心、方向右下、色 0。
    W/H 改 → 置中 reset；speed／jitter 改唔 reset。
  - `jitter=0` = 固定 2:1 斜線（8×8 只 27 格、會循環）；預設 4 會巡勻。
- **Host sim `node modules/effects/dvd_effects/dvd_sim.mjs`：69792 assertions PASS**
  - 8×8 64 s：每 tick 1 格非黑、位置/色對 model；1600 步／325 撞邊／21 撞角／**64/64 格**。
  - 16×16 64 s：**253/256 格**、156 撞邊、2 撞角；10×16：158/160；32×32 → clamp 32×8。
  - jitter=0 → 24 格；開返 4 → 64/64；8×8→16×16→8×8（reset）；speed 動態／0／99 clamp；u32 wrap。
- **真機（Matrix 64 px，tests 映像 fw4308f150／app b545dc6c）**：upload `dvd_effects.nce`、
  `dvd8` mode id72（pixel_n192 width8 height8 ball_speed3 jitter4）、registry `["dvd8"]`；
  刪 `pong8_effects.nce`／`pong8.json`；reboot → mode dvd8；冇 crash；boot 20 s 後幾次超支
  warning 之後回復（bad0 strikes0）。
  - `0xF079`：mode dvd8、px64、jobs1 runs1 naprog1 **skipped0**；`status ncm`：live dvd_effects、
    backend wamr、**bad0 strikes0**、us 653、max_us 280940、`p[192,1,0,1,0,0]` np4；
    `nce` pub 10413 px768；registry assets 有 dvd_effects keys
    `[…,width,height,ball_speed,jitter]`。
  - **0xF06B 515 張 snapshots／24.98 s（seq 455..2719）**：每張 exactly 1 粒非黑、其餘 63 黑；
    8 色齊；觀察到 63/64 格（model segment 64/64）。**494 段連續狀態 run 完全對中
    deterministic model（step 876..1473，598 步；gap 0:391／1:102／2:1）** → 包括 LCG jitter
    路徑 100% 命中、0 mismatch；段內 124 次轉色全部係 model 撞邊事件。→ 證實唔再困死對角、
    撞邊轉色。（第一張 snapshot 係 stale，分析已丟。）
  - `0xF081` clear→10.08 s：**n=504 → 50.0 fps**、avg 20000 µs、sd 402、min 17223、max 22798、bad0。
- 16×16 真機未做（Matrix 只有 64 px；要有 16×16 map，例如 `matrix16.full`；mode 範例
  喺 `dvd_effects/README.md`：pixel_n 768、width16、height16）。舊 pong8 嘅 §7.913 保留歷史。
- 未做：大掃除。

<a id="7-915"></a>

### 7.915 2026-12-22（`dvd_effects` 加 `brightness`；NCE 建置／上載規則釐清）

- 用家：效果太光 → 「讓我輸入參數控制亮度」；驗證時設 ~1/3 光（75–100）就夠。
- **`dvd_effects` 新增 extra `brightness` 0..255 def 85**：輸出 RGB = `palette × brightness / 255`
  （0 = 全黑、85 = 1/3、255 = 原本全光）。extras 5 個（width／height／ball_speed／jitter／
  brightness = slot 6..10）；IN params **24 B**、schema **91 B**；state +32820；每 tick 讀，
  改 brightness 唔 reset 位置。`dvd_effects.nce` **1964 B**。
- host sim `node modules/effects/dvd_effects/dvd_sim.mjs`：**70461 assertions PASS**
  （加 brightness 255／85／0／300-clamp）。
- 真機：upload 新 `dvd_effects.nce` + `dvd8` mode（brightness=85）→ **reboot**（同 fw／app，
  `fw_new=0`，/data 保留）→
  - `0xF06B` **533 snaps／24.98 s**：每張 exactly 1 粒非黑；8 色 hex 全部 = `palette×85/255`
    （`551010／552e08／554d10／155520／104c55／152555／381c55／551842`，max channel 85）；
    觀察 63/64 格；對中 model step 511..1106（506 runs，gap 0×416／1×90）→ 64/64 格、
    115 次轉色、0 mismatch。
  - `0xF081` n=503、avg 19999 µs、sd 523、bad0（~50 fps）；`status ncm` bad0 strikes0 us724、np5；
    registry asset `dvd_effects` params 尾 5 個有 `brightness 0..255 def 85`。
- **NCE／NCT 建置同部署（用家釐清）**：
  - `python3 tools/ncm_build.py <name>` **只 build 一個 `.nce`** → `modules/out/`；
    **唔使 build firmware、唔使 OTA**。`--tests` 映像只係「runtime 有 NCM／WAMR」嘅一次性前提；
    之後改 effect 只需 rebuild 個 `.nce`。
  - 上載 `.nce`＋mode JSON＋registry 之後 **reboot** 係正常程序；「熱 upload」唔存在／唔靠佢
    （auto-reload／0xF06F 只係附帶路徑，可以搶佔／出錯；改完檔案 reboot 一次最乾淨）。

<a id="7-916"></a>

### 7.916 2026-12-22（大掃除 ①：`ports/project` 只留 14 個硬件 default project）

- 用家定案：`ports/project/` 只保留 14 個「同板同名」default project（每塊硬件基準）；刪 11 個
  test／demo／bench 變體：`ESP32-S3-Control-Panel-F-ModeTest`、`ESP32-S3-Matrix-EffectPerf`、
  `-Matrix-LED-Textkit`、`-Matrix-Show`、`-SuperMini-16lane`、`-16lane-espnow`、`-LED-Textkit`、
  `-RMT`、`-SP485`、`-Zero-Show2400`、`-Show9600`。`ports/hardware` 不變。
- 修引用：`tools/bench/lvgl_matrix.sh`（→ CP-F default）、`docs/02_guides/build_and_flash.md`、
  `driver-config.md`、`test-environment.md`、`firmware/main/Kconfig.projbuild`、
  `ports/hardware/S3/ESP32-S3-SuperMini/driver.json`。
- `portgen_test/test_led_schema.py`：兩個「project 覆寫 pixel → 讓位」測試原本靠已刪 project →
  改喺 `artifacts/hosttest_led/` 建臨時 project（sdkconfig fixture）；**test_led_schema OK**。
- 順手修 `tools/board.py check` 舊 error：CP-F project `sdkconfig.defaults` 嘅
  `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0` 搬去 hardware CP-F（512→0，記 2026-12-20 調整原因）
  → **0 errors**（21 warnings 不變）。
- 未逐個改：`modules/lab/*` 有啲 lab script 仍引用已刪 project 名（歷史 lab；要跑再對）。

<a id="7-917"></a>

### 7.917 2026-12-22（文件大掃除：`status.md` 分頁系統）

- 用家：唔好刪文件，要整理；累積太多 → 設計分頁；例：status 太長，舊嘅分批。
- status 原檔 1.9 MB／27,660 行／906 節 → **`docs/00_pm/status.md` 變分頁索引**；
  原 §7.x 原封搬去 `docs/00_pm/status/page-NN.md`，**每頁 100 個 §**：
  page-01 §7.1–7.100 … page-10 §7.901–7.1000（現 10 頁）；頭部「1–9 總覽」→ `status/overview.md`。
  每頁有 prev／index／next nav＋每節 `<a id="7-N"></a>`（重號 7.472／7.630 → 後者 `-2`）。
  Index：最新 § 清單、頁碼表（範圍／日期／大小）、全 § 目錄（連 page anchor）。
- `tools/status_pages.py`：`split`（一次性）、`index`（重建 index）、`check`
  （頁範圍／連續／anchor／index）、`find <N>`（§→頁／anchor）。
  `python3 tools/status_pages.py check` → OK。
- 之後新增 §：加去最後一頁尾（現 page-10）→ `python3 tools/status_pages.py index`；
  §7.1000 後開 page-11。規則同步：`AGENTS.md` 鐵律 5、`docs/00_pm/README.md`、`docs/README.md`。
- 其他大檔（AGENTS 317 KB、cache-files 91 KB…）今次未分頁；status 係最大；之後可照同一方式。

<a id="7-918"></a>

### 7.918 2026-12-22（`example/matrix-dvd8` 完整範例；`modules/lab` 一次性 lab 大掃除）

- 用家：加 `example/` 範例（例如 `dvd_effects.nce`）——把板上 pixel 檔完整保留，上載就重現；
  第一個版本要有短說明。另問 `modules/` 超多測試要唔要全留做證據 → 定案：一次性 lab 唔使留，
  方法／結果留 docs 就夠。
- **`example/matrix-dvd8/`**：
  - `pixel/` = 2026-12-22 由板上 `/pixel/` 原封抄嘅 12 個檔（size／sha 對 manifest）：
    `registry.json`（list dvd8）、`effects/effects.json`、`effects/dvd_effects.nce`（1964 B）、
    `map/matrix.json`、`modes/{dvd8,rgb_breath,rainbow,white_breath}.json`＋READMEs。
  - `upload.py`：對 manifest 只上載未一致檔；若板上有 `.nce` 運行緊，先刪 `/pixel/effects/*.nce`
    → reboot（冇 `.nce` 開機唔起 NCM）→ 上載 pending → reboot → `0xF06B` 驗 `dvd8`／1 粒非黑／
    scaled hex 85 → `✓ 重現成功`。一致就 skip 上載直接 reboot＋驗。
  - `README.md`＋`example/README.md`：硬件（Matrix 8×8、GPIO14）、`--tests` 映像前提、檔案表、
    參數（brightness 85 等）、重現步驟、驗證數字。
  - **實測**：delete `/pixel/modes/README.md` 模擬不一致 → 執行 upload.py：
    1 個 pending → 有 `.nce` → 刪 nce、reboot(up_s 11) → 2 pending 上載 → reboot(up_s 10) →
    `✓ 重現成功：mode=dvd8、seq=34、(2,3) 色 155520`；再跑一次（0 pending）→ reboot →
    `✓ 重現成功：seq=180、(1,7) 色 381c55`。
  - ⚠ 直接熱上載 12 檔（唔先清 `.nce`）實測會 timeout／`rst=4`／`plan 冇有效 job`；
    清 `.nce`→reboot 再上載就 OK（tests 映像嘅 pixel 自動 reload 老問題；正常程序係上載完 reboot）。
- **`modules/lab` 大掃除**：刪 12 個一次性 lab（`bench_lab`、`espnow_lab`、`fps_sync_lab`、
  `log_tick_lab`、`net_rx_lab`、`onewire_ota_lab`、`p4_nano_cp_ota`、`p4_nano_net_lab`、
  `p4_wifi6_db_c5_ota`、`sp485_lab`、`state_format_lab`、`sync_lab`；~1.1 MB）；方法／結果
  已記喺 docs（`modules/lab/README.md` 有對照表；相關 10 份 docs 頂部加大掃除 banner）。
  保留 build/test 依賴：`components/`（tests／EffectPerf）、`native_effects_lab/`（pxEngine test）、
  `data/`；＋細嘅 golden/reference labs（api_cost／bench_compare／plugin_v2×2／memclass／
  state_schema／i80_pack）。`modules/effects` 8 個 effect 源碼（<100 KB）保留作 NCE 範例／docs 引用。
- `modules/out`／`build`（gitignored）`--clean` 後重建：移除舊 `pong8_effects.*`，現有 14 個
  對應模組；`dvd_effects.nce` 仍 1964 B（sha 0ba3f306…）。
- 未改：tests 映像 auto-reload code（要 rebuild 映像＋失效 project，今次唔掂）；其他大檔未分頁。

<a id="7-919"></a>

### 7.919 2026-12-22（AGENTS.md 重整：326 KB → 86 KB；刪歷史堆疊、更新現況、§0.7 方向）

- 用家：AGENTS 好長、似有過期／衝突 → 整理到最新；有明顯衝突先問。
- **AGENTS 326 KB／1,839 行 → 86 KB／~1,289 行**：
  - 刪：頂部全部舊「最新更新」堆疊、§17 900 行歷史表（原本亂序，中間仲插咗 `modules/lab` 一節）、
    尾段 7.838–7.918 blockquote。**唔另開 history 文件**（用家：status 已經有 → 唔好重複）；
    歷史睇 status 分頁／git。
  - 新：header 現況快照、**§0.7 第一個版本方向**（用家定案）、§10.7 最新分層／NCE、
    鐵律 11 改「一次性 lab 唔需要留」、新增鐵律 13「上載完 reboot」、§17 縮短。
  - 修過期：host tests 46→**47 支**（總 51）；移除／標註已刪 projects（ModeTest／EffectPerf／
    Matrix-LED-Textkit 等）嘅命令；目錄圖（`example/`、`components/exdriver`、`components/sw/effects`、
    `ports/TFT`、`modules/lab` 現況、`status/`）；`test_ncm_action` → `modules/lab/components/`；
    `ports/panels` → `ports/TFT`；Windows 本機 build 方法註記。
- **用家講清楚嘅 conflict**：
  - `--tests` 影響：`NC_ENABLE_TESTS` 加 0xF0xx 測試指令＋lab components＋plugin/ncm/WAMR；
    Matrix 現成對照 release **950,416 B** → tests **1,089,968 B**（**+139,552 B≈+136 KB**）；
    NCE 只係其中 WAMR 部分。**方向：NCE 由 `--tests` 分離、release 都要用到**（待辦）。
  - `tasks.json`：`level` 合法 **-1..7**；`-1` = 唔啟動；`level >= 0`＋affinity 非 `[0,0]` 才跑（慣例 4）。
    **`65535` 唔係 magic**（超範圍 → invalid → 當冇寫 → fallback 固件 default）；用 `-1`／`4` 就得。
    方向：pixel 預設編入所有（支援）固件、`tasks.json` 開關（§0.7 待辦；今次未改 code）。
- `status_pages check`：10 頁、910 節、索引 113 KB OK。

<a id="7-920"></a>

### 7.920 2026-12-22（§0.7 澄清：build 唔讀 `tasks.json`；NCE 要連 `test_ncm_action` 一齊搬）

- 用家問：NCM／WAMR 係咪應該攞返出嚟用？build 係咪跟 `tasks.json` 決定寫唔寫入？定係不管三七二十一全部寫？
- **事實（2026-12-22 未改之前）**：**build 唔讀 `tasks.json`**。build 由 sdkconfig 定：
  `CONFIG_NETCORE_PIXEL`（逐板；5 個 S3 板有）、`CONFIG_NETCORE_CONTENT`（default n；現時
  Generic-16IO／NoPSRAM／PSRAM／Zero 有；Matrix 要靠 project 但已刪）、`NC_ENABLE_TESTS`（`--tests`：
  測試指令＋lab components＋`sw/plugin`／`sys/ncm`／WAMR）。`tasks.json` 只係 runtime：
  已 compile 但 `level:-1` 仍會喺 `status tasks` 見到（只係唔跑）；未 compile 嘅 task 本身唔會出現。
- 用家語義：**如果 build 係逐 project 獨立定製，就應該跟 `ports/.../data/config/tasks.json`**——
  ports 設 `level:-1` → 該 task 直接唔 build／板上面見唔到；板上 runtime 設 `-1` → 只係關閉。
  （目前 ports -1 只係 runtime 唔跑；待辦，見 AGENTS §0.7。）
- 用家問 NCM/WAMR：**應抽出 `--tests` 畀 release 用**。但唔止 `sw/plugin`＋`sys/ncm`＋WAMR：
  `modules/lab/components/test_ncm_action/nc_ncm_boot.c`（NCM 開機接線＋`ncm_effect_load` hook，22 KB）
  都係 `test_` component，只喺 tests 收 → 要一齊搬去 production（例如 `components/sys/ncm_boot/`）＋
  開 `NC_ENABLE_NCM`，release 先真係載入到 `.nce`。未做（§0.7 待辦①）。
- AGENTS §0.7 已更新呢兩點。

<a id="7-921"></a>

### 7.921 2026-12-22（NCE／NCM／WAMR 入 release；`tasks.json` 做 build-time task 開關；Matrix 可重建 pixel＋NCE）

- 用家定案：NCM／WAMR 係系統基礎能力（唔使 `--tests`、唔使開關）；`tasks.json` 要列齊全部 task；
  build 跟 `tasks.json`：ports `level:-1` → 唔 build／板上見唔到；board runtime `level:-1` → 關閉。
- **Build 改動**：
  - `firmware/CMakeLists.txt`：`sw/plugin` 一律加入；`sys/ncm` 唔再 `EXCLUDE_COMPONENTS`；
    **`components/sys/ncm_boot/`**（由 `modules/lab/components/test_ncm_action/` 搬入，22 KB、WHOLE_ARCHIVE）。
    S3 全部 build 讀 WAMR defaults＋patch（`sdkconfig.tests.defaults` 檔名 legacy）；非 S3 plugin stub。
  - task components：build 讀 `ports/project/<...>/data/config/tasks.json`（CMake string(JSON)）→ `NC_TASK_OFF`；
    `level==-1` → 該 component 唔加入；缺 entry／`--no-project` → 舊行為加入；`lvgl_task` 同跟。
    `firmware/main/CMakeLists.txt` 嘅 trigger／schedule／render REQUIRES 跟 `NC_TASK_OFF`；`main.c` 嘅
    schedule/render include／call 加 `NC_TASK_NO_*` guard。
  - `Kconfig NETCORE_CONTENT default y`；Matrix hardware 加 `CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192`、
    `CONFIG_NETCORE_PIXEL_PACK_PSRAM=y`（原先喺已刪 LED-Textkit project）；Matrix `system.json` usb0 **msc 1→0**；
    Matrix tasks.json：render/encode/paint/effect 4、trigger 2、lvgl -1、schedule -1。
  - **14 個 default project tasks.json 全部列齊 7 個 task**（render_task／pixel_encode_task／pixel_paint_task／
    pixel_effect_task／lvgl_task／trigger_task／schedule_task；保留既有 level，缺嘅補 -1/預設）。canonical JSON。
- **Build 數字**（default `ESP32-S3-Matrix` project，idf v6.1.1）：
  - tests `fw=398b34b4-dirty`／app `ddcbe5c2`：**1,081,712 B**（sha `6c8f3c16…`）；
    **release app `2307712f`：1,054,032 B**（sha `70fc5d82…`）。
  - 舊 tests 1,089,968 → 新 tests **−8,256 B**；舊 release 950,416 → 新 release **+103,616 B（+10.9%）**；
    **release→tests 而家只差 +27,680 B**（0xF0xx tests）。
  - 備份：`artifacts/backup/matrix_release_new_398b34b4_20261222.bin`、`matrix_tests_new_398b34b4_20261222.bin`
    （舊 `matrix_tests_4308f150_20261222.bin`、`matrix_release_ab592876_20261222.bin` 仍留）。
- **真機**（Matrix 64 px，COM5）：
  - 第一次 OTA default Matrix build：`system.json` msc=1 → storage `usb`、FAT 交 host → `/pixel` 讀唔到；
    改 msc 0 再 OTA。再發現 main stack 3,072 → `render/encode/paint/effect started=0`、`rst=4`；
    補 stack 8192＋`PACK_PSRAM=y` 後 0x1005 四 task started1。
  - **release 映像**：`0x1005` 見 render_task／pixel_encode_task／pixel_paint_task／pixel_effect_task started1，
    **冇 lvgl_task／schedule_task**（tasks.json level=-1 → 唔 build 真生效）；`ncm` 有登記（無 `.nce` 時 started0）。
  - 上載 `example/matrix-dvd8/pixel/` 12 檔 → reboot → **`mode=dvd8`**；`status ncm` live `dvd_effects`、backend wamr、
    **bad0 strikes0**、us 692、p `[192,1,0,1,0,0]` np5；`nce` pub 830 px 768；`0xF079` jobs1 runs1 naprog1 **skipped0**；
    40 張 snapshot 每張 1 粒非黑／dvd8、8 色、29 cells；`rst=3`。**→ NCE 唔使 `--tests` 都用到。**
  - 現時板上：**release** `fw=398b34b4-dirty`／app `2307712f`；`/pixel`＝example 12 檔；`/config`＝Matrix default seed。
- **AGENTS/docs**：§0.7 改「已實作」；header／§5／§7／§10.7／鐵律 11/13／故障表更新；
  `example/README.md`、`example/matrix-dvd8/README.md`、`modules/effects/dvd_effects/README.md`、`modules/lab/README.md`
  由「`--tests` 先有 NCE」改「2026-12-22 起 release 都有」；plugin/sdkconfig 註解更新。
- 未做：`CONFIG_NETCORE_PIXEL` 未開到全部板（CP-F／SuperMini／N16R8 等）；AOT 未定仍唔包；
  `schedule_task` 所有 default 預設 -1（要用就改 level＋rebuild）；未 push。

<a id="7-922"></a>

### 7.922 2026-12-22（v0.1.0 release prep：fresh-clone host tests、status gate、script mode、入口文件）

- 用家：想合 main 再發第一個版本；先做快手 release blockers（未 merge／未 tag／未 push／未上板）。
- **fresh clone host tests**：4 支 cJSON test（cfgstruct／panel／tft／portgen）改由已追蹤的
  `web_tools/wasm/cJSON.c/h`（同 managed cJSON 1.7.19 同 hash）編譯，fresh clone 不用 IDF；
  `firmware/main/idf_component.yml` pin cjson `1.7.19~2`／esp_tinyusb `3.0.1`，
  plugin pin WAMR `2.4.0~1`；舊「WAMR 只喺 tests」註解更正。
- **status gate**：`status_pages.py` 的 KB 用正規化 LF bytes（唔再跟 checkout 換行）；
  `status.md` 索引重建；page-10 頁頭改 22 節；`check` OK。
- **WebMaster**：2 個 stale tests 更新（CP-F `SPIRAM_MALLOC_ALWAYSINTERNAL=0` 已移去
  hardware sdkconfig，test 要 project＋hardware 一齊讀；tasks.json 大掃除後 14 個 default）；
  pytest 424 passed、1 skipped。
- **scripts**：30 個 `.sh`／`.command` 由 100644 → 100755。
- **docs**：README 元件樹／現況（Matrix＋Control-Panel-F、47 tests、24 JS、8011）、
  build_and_flash v6.1.1／三 target／WAMR、tools README 47 tests、WebMaster README 425 tests；
  修 entry docs 3 條壞 link。
- **CI**：workflow 草稿準備好，但 GitHub OAuth 憑證無 `workflow` scope，推送 `.github/workflows/ci.yml` 被拒；為咗出 v0.1.0，今次 release cut 唔包含 CI workflow，之後用有 scope 嘅憑證加返。
- 驗證：`status_pages check` OK；`bash tools/hosttest/run_all.sh` 47/47；
  pytest 424 passed／1 skipped；`make.py build ESP32-S3-Matrix --fresh` 成功，
  1,054,032 B（`0x101550`、分區剩 33%）。
- **未修（下一 task，不可當 finished）**：跨 decoder handler 共用 static 的 S3／P4 race
  （2 個 S3 default：Mini-Nano／N16R8；3 個 P4 default 有 decode1 route）；另有未根治
  TLSF heap／`rst=4`。v0.1.0 只可作 developer preview。

<a id="7-923"></a>

### 7.923 2026-12-22（用家定案：雙 decoder shared-static 列 v0.1.0 known limitation；先發第一版）

- 用家定案：兩核獨立、唯一接口係緩衝／queue、核心之間唔可以直接溝通係硬規則，高於一切；
  雙 decoder 同時用嘅機會好低、NC4 指令密度低、兩邊同時撞同一 command 機會極低；
  v0.1.0 唔加全域 cross-core lock，先留文件提示，再發第一個版本。
- 文件：新增 `docs/03_notes/dual-decoder-reentrancy.md`（觸發條件、受影響 default、
  workaround、新 handler 規則、日後 per-decoder context／queue 方向）；
  `CHANGELOG.md`、README §6、AGENTS header 都有明示；唔當成一般路徑／v0.1.0 blocker。
- Release：先做 release 快修，再由 `v0.1.0` tag clean build Matrix release；
  SHA-256／`fw`／`app` 喺 GitHub Release。

<a id="7-924"></a>

### 7.924 2026-12-22（v0.1.0 真・第一版：default 全部 decode0；雙 decoder 留 future／opt-in）

- 用家：雙 decoder 分兩個核心係之前測試嘅一部分；第一個版本先放返 core0，
  再把 `v0.1.0` tag 移去新位置重新發佈。
- 改五個 default project 嘅 `system.json` routes：`decode1` → `decode0`
  （S3 Mini-Nano／N16R8、P4-ETH／NANO／WIFI6-DB）；其他 default 本身已係 decode0。
  **v0.1.0 出貨全部 default 都係單 decoder（core0）**；decode1 code 保留，日後要再試先自行 opt-in。
- `docs/03_notes/dual-decoder-reentrancy.md` 改為 future／opt-in known limitation；
  README §6、CHANGELOG、AGENTS header 同步。之前 §7.923 嘅 accepted limitation 只再適用於
  自行開 decode1 嘅情況。
- `v0.1.0` tag 移到新 commit 並重建 release artifact（SHA／app／size 見 GitHub Release）。
  原 release assets 已替換；main 仍係唯一 branch。

<a id="7-925"></a>

### 7.925 2026-12-23（dve：USB MSC media-ready 閘門——FAT 可讀 + disconnect 後才對 Windows 報 ready）

- 用家截圖：Windows 開機見到 `D:\` 但彈「位置無法使用」，懷疑 firmware 太早提交自己
  係 USB drive；要求通訊（CDC）可以早啲，但碟要格式化完成、讀得到先報 ready。
- **根因（舊 `open_usb`／`switch_to`）**：先 `wl_mount → tinyusb_msc_new_storage_spiflash`
  （即 map LUN；上游 TUR 只睇 mount_point=USB 就 true、READ_CAPACITY 直接報 raw sectors）
  → 之後才 `ro_open()` 驗 FAT（失敗亦唔收回 LUN）→ 成功後排 `usb_reconnect`：等 800 ms
  → `tud_disconnect` → 300 ms → `tud_connect`。即 Windows 可以在 800 ms 窗口见到 ready 的
  D:，跟住 USB 被 firmware 自己拉低再彈「位置無法使用」。開機第一次交碟同一條路。
- **修正（dve branch）**：
  - 新增 `tools/patch_tinyusb_msc.py`，`firmware/CMakeLists.txt` 喺 `project()` 後自動套
    esp_tinyusb 3.0.1（managed_components gitignored）。加 manual media-ready：
    `user_flags.manual_media_ready`＋`tinyusb_msc_set_media_ready(handle, ready)`；
    未 ready 時 TUR=false（NOT READY／MEDIUM NOT PRESENT）、capacity=0、
    READ10/WRITE10 拒絕（async＋sync）；冇開 flag 的舊 caller 照舊 immediate ready。
  - `nc_store`：driver 開 manual flag；`open_usb()` 先 `wl_mount → ro_open()` 驗 FAT 可讀
    成功才建立／map storage（失敗即清 WL，唔建立 LUN）；storage 起初 NOT READY。
    `reconnect_task()` 等 800 ms ack flush → `tud_disconnect()` → 才 arm ready（flash＋SD
    兩個 LUN）→ 300 ms → `tud_connect()`；`close_usb()` 先 disarm；`s_lock` 防 setter／delete 撞。
  - CDC／TinyUSB task 照 B09 `usb_init()` 早起；media-ready 只係 storage gate。
    文件：`docs/03_notes/fat-ownership.md` §7、`usb-layers.md`、`nc_store.h`、AGENTS header。
- **真機（ESP32-S3-Matrix，COM5／0x24a0，Windows，idf=v6.1.1 Windows 原生）**：
  - 修前 v0.1.0 app `eed1e36d`：Windows poll D: 見 `OK(2.51 s)→ERR(2.75 s)→OK(3.47 s)`。
  - 修後（候選 app `204edd9e` 及最終 clean rebuild app `18a95dcc`，`fw=dve-media-ready-1`）：
    映像 1,054,944 B（0x1018e0，+912 B vs v0.1.0），
    sha256 `51829049be0a7bb21ddd870d8cd418667526321e1b1b126693e7a75e6ae3f3ad`。
    多次開機：D: 第一次可讀 2.37–3.31 s，之後 12–20 s 連續 OK，**冇再 OK→ERR**。
    runtime `file_mode=0`（APP→USB）：ack 後 0.02 s ERR 裝置未就緒、1.36 s ERR 路徑未找到
    （disconnect）、**1.62 s 第一次 OK**，之後 10 s 穩定（候選一次量到 0.83 s／1.53 s）；
    disconnect 前完全冇 OK。
    `file_mode=1`（USB→APP）storage.mode=app／app_ready=1 即時生效；D: 有短暫 host cache。
  - 已用 D: 直接寫回 upgrade 前 `/pixel` 12 檔，逐檔 SHA 對回；`/config/system.json` 對回；
    board manifest 32 檔、/pixel 12 檔全部 hash 對回。任務 4 條 pixel＋ncm started=1、rst=3、
    fw/app 同上。WebMaster 已重新 connected。最終 clean rebuild 已喺板上；dve branch
    本地 commit `d4ffca5`（未 push）。
- **驗證限制**：Windows 原生 IDF build rc=0（只有既有 `reply_bin` unused-function warning）；Python gates 過；
  host tests 在 Git Bash 跑到 1/47（ncm_test OK），其餘 46 支未 compile 到：本機 MinGW
  GCC 16.1.0 安裝缺 `cc1.exe`（`fatal error: cannot execute 'cc1'`）——環境 blocked，
  唔當測過。另案：經 WebMaster 上載 `/pixel` 時 pixel auto-reload／NCE 仍會 rst=4/5
  （例 `FILE_BEGIN white_breath` 後 panic）；已按 example 清 `.nce`→reboot，最後用 MSC D:
  抄檔完成還原，呢個 race 未修。

<a id="7-926"></a>

### 7.926 2026-12-23（feat/lv-json-base 第一刀：external page 熱更新變交易式）

- 用家定案：唔照抄 mpy，直接以現有 `nc_ui_spec`（JSON→LVGL）做自家翻譯器基座；
  現有 8 頁 JSON 已係第一批 migration corpus。計劃：`docs/00_pm/lv-json-base-plan.md`。
- **盤點真正缺口**：pages/theme/icons/fonts/OSD 已可熱載；但 current 由內嵌供應時，
  同名 FAT page 新出現唔會被 watch；FAT override 刪除唔會即時回內嵌；
  `build_page()` 有 spec error 仍回 true；失敗將舊 screen 清咗／fallback 去內嵌，
  唔係保留現畫面；同一個壞檔每秒重試。
- **改 `nc_ui_spec.c`**：
  - `build_page()` 要 `page_errors==0 && widgets>0` 才算成功。
  - `load_page_from_fat()` 先留上一頁 JSON；新頁被拒且已 destruct → 由 RAM 副本
    rebuild rollback 上一頁（focus 還原；page-local 其他 state 會 reset）。壞版本
    mtime／size 記住，檔案唔再變就只試一次。
  - current page 無論 embed／FAT 都監察同名 `pages/<id>.json`：出現即覆蓋、有變重載、
    刪除即回內嵌（唔再 call `load_page_any()` 將壞檔 silent fallback 內嵌）。
  - 更新 `nc_ui_spec.h`、`lvgl-ui-framework.md`；計劃 Phase 1 的前 3 個 code item 已做。
- **驗證**：CP-F `S3/ESP32-S3-Control-Panel-F`（`NC_DISPLAY=ON`、release）原生 IDF
  v6.1.1 build **rc=0**；映像 **2,373,120 B（0x243600）**、sha256
  `ac4cae57fb78a7e56d907066ae2f82f7b3b41a0d561047256fd9db6c4546ae9f`；
  只有既有 LVGL deprecation／ncm_boot unused warning。`ui_spec.py check` PASS（8 頁、0 error）。
  **未上板**：COM5 仍係 Matrix（`lvgl_task` level=-1），未有 display 板可 OTA，
  hot-reload 時序未量。Host C compiler 仍 blocked（缺 cc1）。
- **下一刀**：`ui.json` 熱更新（categories／refresh，壞檔保留舊）→ runtime 校驗 external
  actions/bindings → generic behavior primitives → page reuse/cache → 逐頁 migrate。

<a id="7-927"></a>

### 7.927 2026-12-23（feat/lv-json-base Phase 2a：ui.json transaction 熱更新）

- `nc_ui_registry.c`：`load_ui_cfg()` 改為 parse 入 temporary `ui_cfg_t`，成功才
  `ui_cfg_commit()` 落 `s_start/s_refresh_ms/s_page_cache/s_mode_on_end/s_cat`；
  壞 FAT 只會喺開機 fallback 內嵌；執行期 `ui_cfg_watch_file()` 喺 registry tick
  1 秒睇 `/data/ui/ui.json` mtime/size：
  - 有效新版 → commit、`s_gen++` → `nc_ui_tick` 按 gen 重建 launcher（categories／
    start 生效）；`on_end` 每次即時讀。`refresh_ms`／`page_cache` 會更新並有 getter，
    但目前 runtime 未接 consumer（如實記）。
  - 壞 JSON → 保留上一份已生效 cfg、記住壞 mtime/size，檔案再變才重試，不 fallback。
  - 刪檔 → 回內嵌 ui.json；一樣 gen++。
  - `refresh_ms` 等 optional 欄位無效／缺失行為同原本 boot parse baseline（defaults），
    只係 FAT parse 失敗才保留舊。
- **驗證**：CP-F `NC_DISPLAY=ON` IDF v6.1.1 increment build **rc=0**；
  映像 **2,373,968 B（0x243950）**、sha256
  `b10d346356295bc5d90c1a752736c95967999f35e280d46f67fc11f0d3115c6c`，binary 含
  `熱載入 ui.json`。第一次 build 因為 `cJSON_Delete` 接到 const pointer 被
  `-Werror=discarded-qualifiers` 擋，已修 `cJSON *root`；再 build 綠。
- 未上板（仍冇 display 板）；host C compiler 仍缺 cc1。未做：external
  actions／bindings runtime 驗證、generic behavior primitives、page cache／逐頁 migrate。

<a id="7-928"></a>

### 7.928 2026-12-23（feat/lv-json-base Round 3：direct command `state:<key>` 引用驗證）

- 盤點：runtime `bind`／具名 action 已經對 C tables 檢查，但 direct command descriptor
  `on_press:{cmd,data:["state:<key>"]}` 嘅 `state:<key>` 未 check——打錯 key 會執行時
  `nc_ui_key_u32()` return false、v 靜靜變 0；`tools/ui_spec.py` 亦只睇字首 `state:`，
  `{from:...}` 任意字串都放行。呢個係「未知 key 要大聲 reject」的最後缺口。
- `nc_ui_spec.c` `cmd_arg_parse()`：`state:<key>` 要 `nc_ui_key_known(from+6)`，
  否則 return false → `attach_action`／`build_page` s_errors → 整頁 reject；
  Phase 1 嘅 FAT rollback 會保留上一頁。
- `tools/ui_spec.py` `_check_cmd_spec()`：string `state:<key>` 同 `{from:"state:<key>"}`
  都對 `bindings.json` 檢查；`from` 僅准 `self.value`／`item.id`／`state:<known>`／
  數字，與 runtime 一致。
- 否決：`actions.json`／`bindings.json` 不作為 runtime 可覆寫 allowlist；runtime
  真相係已編譯 C tables（避免 JSON 宣告 C 未 implement 的 action）。設計契約繼續係
  build-time `ui_spec.py` gate。
- **驗證**：`ui_spec.py check` PASS（8 頁 0 error）；負向測試臨時 copy 將 launcher
  `mode_card.on_press.data` 改成 `state:no.such.key` → `ui_spec.py check` **rc=1**，
  report 指住 `mode_card: on_press.data state:no.such.key 唔在 bindings.json`；
  CP-F `NC_DISPLAY=ON` IDF v6.1.1 increment build **rc=0**；映像 **2,374,128 B
  （0x2439f0）**、sha256 `77a17f9a583730633e04c789b9280bb40470b4a8d26438745b2f6cbf63e1e797`，
  含 `未知 state key` marker。未上板；host C compiler 仍缺 cc1。

<a id="7-929"></a>

### 7.929 2026-12-23（feat/lv-json-base Round 4：portable Zig host-test fallback，34/47）

- 目的：之前 46/47 host tests 因本機 MinGW gcc 16.1 缺 `cc1.exe` compile 唔到。
  今次冇改 tracked firmware source；喺 ignored `artifacts/build/_tmp/zigpkg` pip 裝
  **portable Zig 0.17.1**，用 workspace wrapper `cc` 行 `zig cc`。Zig 預設寫
  AppData temp／cache 被拒 → 全部用 workspace 內 TMP／TEMP／TMPDIR／
  `ZIG_GLOBAL_CACHE_DIR`／`ZIG_LOCAL_CACHE_DIR`。
- 加 ignored `zig-compat.h`（只測試工具鏈，唔 commit）：windows-gnu 冇 POSIX
  `fsync` → `_commit(fd)`；2-arg `mkdir(path,mode)` → `_mkdir(path)`。
- 結果 `tools/hosttest/run_all.sh`：**34 OK、13 FAIL（unique）**（未修 shim 前 29 OK
  → 加 shim 後 34 OK）。其餘：`posix_memalign` 未提供（buf／hub）、`mkdtemp`
  未提供（stateFile／ncStore／cacheFile）、tests 硬編 `/tmp`（ncManif／cacheDict 等）、
  hw_action LLD 想寫 AppData temp 權限失敗，以及少量 Windows assertion。
  **13 支失敗未算通過，host suite 未全綠**。
- Python gates 仍然：`ui_spec.py check` 8 頁 0 error／baseline OK／status check OK。
  CP-F LVGL build 上一輪 rc=0，本輪冇 source change 未重 build。COM5 仍 Matrix，
  未有 display 板，真機 OTA／壞檔 rollback 時序仍未量。

<a id="7-930"></a>

### 7.930 2026-12-23（feat/lv-json-base Round 5：acceptance audit，hardware gate blocker）

- **Acceptance audit（實際 parse JSON／C tables）**：
  - `firmware/components/ui/lvgl/pages/` = **8 頁**：launcher、now_setting、
    pixel_controller、pixel_lab_apa、pixel_lab_pca、pixel_lab_rgb、remote、settings。
  - `actions.json` **40** 個 name ↔ `nc_ui_data.c k_actions[]` **40** 個：doc-only []
    / C-only []。40/40 有 runtime implementation（flow 已存在，唔係 placeholder JSON）。
  - `bindings.json` **27** = C scalar `k_keys` **22** ＋ items providers **5**
    （ui.pages、pixel.modes、nc4.links、nc4.routes、ui.categories）：doc-only []
    / C-only []。
  - `ui_spec.py check` PASS 8 頁 0 error；baseline OK；status check OK；
    CP-F `NC_DISPLAY=ON` 最後一次有 code 的 build（Round 3）rc=0。
- **已交 core**：current page embed↔FAT 即時 coverage、壞 spec rollback、ui.json
  transactional 熱更新、未知 command state key reject。所有 commit 只本機 `feat/lv-json-base`，
  **未 push**。
- **未驗／未完（唔可以當 complete）**：
  - 由 Round 1 起 COM5 一直只有 ESP32-S3-Matrix（冇 TFT／lvgl_task level=-1），
    未有 display 板，真機 OTA、實際 FAT 熱更新／壞檔保留畫面時序全部未量。
  - Host suite portable Zig fallback **34/47**，13 支 Windows/POSIX portability fail，
    未全綠；runtime hot-reload 亦未有 display 真機 coverage。
  - optional Phase 3–5（generic behavior primitive、page cache、WebMaster 一鍵套用）未做；
    唔係今次 blocked 的原因，係後續延伸。
- **Blocked reason**：要完成 objective 的真機 OTA／還原驗證，需要一塊有顯示的
  ESP32-S3 Control-Panel-F（或同等有 LVGL task 的板）接上；接返之後 resume 做實機
  overlay→壞檔→修復／刪除測試，再量 rollback 時序同錯誤 log 次數。

<a id="7-931"></a>

### 7.931 2026-12-23（feat/lv-json-base 真機驗收＋final lv-json-base-2）

- 用家換板：COM11、VID 303A:1001 USB-Serial-JTAG、舊 fw `9da5816e-dirty` / app `711941e0`。
  NC4 STATUS 要單播 CID `0xEAB4`；broadcast 唔答。舊 `/data` 備份：22 個存在檔案
  （config／tft／pixel mixed_demo assets／ui／4 caches），per-file SHA manifest；
  FILE_SCAN manifest 舊 firmware 本身 SHA scan error，候選 absent 已由 manifest 剔走。
- 舊 fw USB NC4 OTA 4 次（4096 54.2 KB/s、1024 51.0、sleep10 ms47.6、20ms42.0）都
  100% WRITE、software SHA 收齊，但 raw log 見 `esp_ota_end: ESP_ERR_OTA_VALIDATE_FAILED`
  （`New image failed verification`），未 apply。fallback：USB-Serial-JTAG esptool
  自動 reset（唔使 BOOT），寫 app 落 ota_0 hash verified＋initial otadata；舊 app 留
  ota_1，舊 otadata／partition table 備份相同（ota0 0x20000/4M、ota1 0x420000/4M、
  data 0x820000/7M）。呢個舊 fw OTA path failure 未修。
- **真機捉到並修 hotfix** `nc_ui_registry.c parse_page_meta fail` 原本清 FAT metadata→
  registry gen++→nc_ui_tick rebuild fallback embed，壞 syntax 令 src 變 embed；
  valid JSON semantic error 時 registry mtime gen++ 再 `load_page_any()` fallback embed。
  修：registry parse fail 保留上次 valid metadata（只更新壞 mtime/size 並 seen=true）；
  current launcher／category 若 s_from_fat，只准 `load_page_from_fat()` transaction reload。
  commit 見 branch HEAD。
- **Final build**：舊板 runtime 有 pixel tasks；repo 12/22 CP-F default tasks 係 display-only。
  暫用舊板備份 tasks 表 build（完成後 tracked default 還原），sdkconfig 開
  `NETCORE_PIXEL=y`／`CONTENT=y`、`PIXEL_RING_PSRAM=y`，關 `NETCORE_WIFI`（同舊 firmware
  boot）。RING_PSRAM 後仍 432 B DRAM overflow，關 WiFi 後 fit；final image 1,969,312 B
  `0x1e0ca0`、file sha256 `60ad125b…cde66bf3`、image validation valid、app status
  `cbcc5516`、fw `lv-json-base-2`。tracked tasks 已 git checkout 還原；build flags 只
  喺 ignored sdkconfig，文件有此記錄。
- **真機 tests（最終 pixel+LVGL image 上重跑）**：
  - boot UI baseline embed launcher、pages8 widgets10 nav7 errors0 reloads0；panel ST7789
    draws21 fail0 flush_fail0。
  - valid launcher FAT `put`：2.242 s 後 status `src=fat, reloads=1, errors=0`；file readback
    sha 對 source。
  - bad syntax：0.682 s 後 `errors 0→1`、保持 `src=fat, reloads=1, widgets=10`；2.4 s
    後 errors/reloads 不變（只試一次），冇 reboot。
  - valid JSON + unknown widget：2.268 s 後 rollback 舊 FAT，`errors 1→2`、
    reloads 仍1、widgets10；2.4 s 後不變。
  - delete override：2.329 s 後 `src fat→embed`，page launcher widgets10 errors不變。
  - `ui.json`（用非 reset open_serial capture raw live logs）：valid 更新見
    `熱載入 ui.json：start=launcher、refresh=33 ms、page_cache=2、on_end=0、categories=3`；
    壞檔見 `新版無效 → 保留上一份`；undo 回33/2/0；delete 見 `已刪 → 回到內嵌設定`；
    restore 見16/3/2。
- **真機 OTA 最終成功**：新 final firmware 用 USB NC4 OTA 同一 image 去 inactive slot：
  WRITE 35.2 s 54.6 KB/s → END ok（驗證通過）→ APPLY；總 41.2 s，rc=0。reboot 後
  sys fw/app 同上、up13 rst3；/data 冇被 reset（fw hash 相同）18/18 non-cache 舊檔 hash
  吻合；display mixed_demo `steps133/144 state0`、heap internal 46,479 B、UI embed
  launcher 8 pages reloads0 errors0。最新1.5 s live log仍有1條 display timing warning，
  唔報 warning-free。舊 fw OTA failure 係舊 firmware 問題；新 firmware OTA 已真機證實。
- host suite 仍 **34/47** partial（13 Windows/POSIX portability）；`ui_spec.py check`
  PASS8頁0error、baseline/status check見下。未 push。

<a id="7-932"></a>

### 7.932 2026-12-23（feat/lv-json-base correction：8 頁真正 seed 入 `/data/ui`；final v4）

- 用家：「仍然在 ui 下面看是空的…不是應該把現在頁面搬進去嗎」。查 WebMaster
  `/api/manifest` 真係 `/ui/pages` 只有 README；之前 runtime FAT override 只係
  optional，8 頁只喺 embedded pack → **migration 未完成**。
- `nc_ui_spec.c` 加 `seed_fat_file_if_missing()`／`seed_fat_ui_files()`，`nc_ui_init()`
  最早、registry_init／load_fonts 之前：由 embed pack 寫 missing pages 去
  `/data/ui/pages/<id>.json`，theme.json／icons.json／osd.json／3 fonts 一樣寫去 FAT。
  只補缺失或 0-byte；已有 user-edited external 檔唔覆蓋。Fresh boot 直接由 FAT 讀
  startup page／theme／fonts。
- `tools/ui_page_pack.py`：pages pack 改保留 source 原文（保留 CRLF→C `\r`、縮排），
  唔再 minify；所以 seed 出嚟同 repo page 檔 byte-for-byte 一致。
- Build/OTA：先 `lv-json-base-3`（auto seed 成功但 pages minify 6499 B）→改 generator
  → final **`lv-json-base-4`**，image **2,028,656 B（0x1ef470）**、sha256
  `377767c3daf363d87b37acfd205cd18945e413775eb5aa2d1348985fa6071689`、
  validation valid。USB NC4 OTA WRITE 35.1 s 56.5 KB/s、END ok、APPLY；app hash 變
  真正 factory reset。冇人手 upload 下 **14/14 seeded FAT 檔同 repo 源檔 SHA 相同**：
  8 pages（launcher16311／now_setting13500／pixel_controller18024／lab apa10279／
  lab pca10916／lab rgb11409／remote11864／settings9488）、theme873／icons1045／
  osd445、zh_hant_16 139136／zh_hant_12 18516／icons_16 8436。UI status
  `fw=lv-json-base-4 app=30535984 src=fat page=launcher pages8 widgets10 reloads3
  errors0 font=fat/fat`，panel draws23 fail0。
- 還原 18 個舊非 cache config／pixel files（hash 18/18 OK）；reboot final sys
  app30535984 heap46471、display mode `steps80/144 state0`（mixed_demo 播放中）、
  draws25 fail0、UI `src=fat launcher pages8 widgets10 nav7 reloads5 errors0
  theme=traework font=fat/fat`。WebMaster `/api/port/reclaim` 200，UI manifest 見齊
  8 pages＋theme/icons/OSD/3 fonts；COM11 active 正常俾用家睇。
- 中途用 WebMaster PUT 上載 pages 曾 504 timeout→30 s err_busy，retry 全部成功；
  該 manual upload 已被 v4 factory reset 清走，fresh boot 證實全部由 firmware seeder
  自動產生。未 push。

<a id="7-933"></a>

### 7.933 2026-12-23（launcher 正名 home；WebMaster `.bin` binfont inspector；final v5）

- 用家指 `/ui/pages/launcher.json` 應叫主頁／home，以及 `.bin` 要可以直接在頁面
  解讀、檢查缺漏。改 design：`pages/launcher.json` → `pages/home.json`，`meta.id=home`、
  `meta.title=主頁`；`project.json` pages/start、`ui.json.start`、`bindings.json` sample／
  註解、`baseline.json` 全部 regenerate。`ui_spec.py check` PASS 8 頁 0 error／baseline OK。
- Runtime：`nc_ui_spec.c` / `nc_ui_registry.c` 所有 current/start/home fallback 字串
  改 `"home"`，helper 內部 rename `flow_home_sync`；registry `parse_ui_cfg` 將舊 FAT
  `ui.json.start=launcher` 自動 normalize 去 home（舊檔相容），`hidden_id` 保留 legacy
  `launcher` 隱藏避免舊 FAT 檔變重複頁。`tools/ui_preview.py`、WebMaster studio
  page filter 同時用 home／launcher compatibility。
- Build/OTA **`lv-json-base-5`**：image **2,028,672 B（0x1ef480）**、file sha256
  `1b59f2c7c1841c4c4f98adc374b480c639edd3f53ec8bb288e08f18ffaa0ea40`、validation valid。
  USB NC4 OTA WRITE 35.3 s 56.1 KB/s、END ok、APPLY。app hash 變 → factory reset；
  **未手動 upload** 下 seeded `/ui/pages/home.json` 16,304 B、SHA
  `bf95a56b…5277b949` 同 repo 一致，`/ui/pages/launcher.json` **exists=0**；status
  `fw=lv-json-base-5 app=3f5e6a30 ui.src=fat page=home pages=8 widgets=10 nav=7
  reloads=11 errors=0 theme=traework font=fat/fat`、draws31 fail0。
- 還原舊 17 非 cache 檔（**唔還原舊 `/ui/ui.json`**，保留新 home start），hash17/17 OK；
  reboot final heap46471、mixed_demo `steps18/144 state0` 播放中、draws23 fail0、
  UI `src=fat page=home pages8 widgets10 nav7 reloads3 errors0 font=fat/fat`。
  WebMaster `/api/port/reclaim` 200；manifest page files 係 home／now_setting／
  pixel_controller／pixel_lab_apa／pca／rgb／remote／settings（無 launcher）。
- **WebMaster binfont inspector**：新增 static `41-fontbin.js`，`40-files.js openFile`
  將 `.bin` 轉去 inspector；index 加 fontInspectorCard（metadata、cmap 全部字元、
  搜尋）＋ script/test 清單。用既有 `78-lvfont.js` BinFont 前端解析，不需 backend。
  inspector 直接顯示 v1/bpp/lineHeight/ascent/descent/glyphCount/cmap/compression/bytes；
  逐 codepoint 列出；搜尋輸入字／U+xxxx／0xhex 顯示 gid/advance/bbox；自動 scan
  裝置 `/ui/pages/*.json` literal label（role=zh／zh_s／icon），retry per-page 504，
  顯示缺字。只計 literal，註明 runtime binding 動態字元唔在內。
  - 真 WebMaster browser 實測（running 8011）：zh_hant_16 meta `中文主字型(zh)·16px`、
    summary `version1 bpp4 lineHeight19 ascent15 descent-4 glyphCount1217 cmap1216
    compression0 bytes139136`；coverage 8/8 pages、25 zh labels、41 unique、缺0。
    搜「中」→ `✓ U+4E2D gid=157 advance=16 bbox=12×14 ofs=(2,2)`；搜「龘」→
    `✗ U+9F98 唔在 cmap（真機會缺字方塊）`。
  - zh_hant_12：bpp4 lineHeight14 glyphCount268 cmap267；8/8 pages、109 zh_s labels、
    108 unique、缺0。icons_16：bpp4 lineHeight18 glyphCount95 cmap94；8/8 pages、
    7 icon labels、7 unique、缺0。home 改名後再開 inspector pageFiles 見 home
    （無 launcher），zh coverage 仍8/8、25 labels、41 unique、缺0。
  - frontend `node --check` PASS；`pytest -q test_frontend.py test_lvgl_studio.py`
    （PYTHONUTF8=1）**35 passed**；server studio filter／home 改名 test expectations
    已更新；`py_compile` PASS。未 push。

<a id="7-934"></a>

### 7.934 2026-12-23（WebMaster `.bin` 唔可以自動下載，只用下載掣；cache bust）

- 用家：「重新啟動伺服器他都是下載了，不要讓我自動下載，這裏本來就有下載按鈕」。
  原因兩層：(1) `index.html` 只 bump 咗 `41-fontbin.js` 的 query，`40-files.js`
  仍舊 `v=20261211a`，browser HTTP cache 繼續用舊 openFile → binary fallback
  自動 `downloadFile()`；(2) 我保留嘅 fallback 本身仍然會自動下載，違反用家規則。
- Fix：`40-files.js openFile` 非文字檔 fallback 改只 toast「二進位檔：唔會自動下載；
  請用『下載』掣」並 return，唔再 call downloadFile。`80-ide.js ideOpen` 同樣移除
  自動下載；IDE 打開 font `.bin` 直接 switch files＋FontBinViewer。所有下載只剩
  用家主動按：file row 下載、editor 下載、IDE 下載、font inspector 下載掣。
- Cache bust：index 三個相關 script query bump `40-files…20261223c`、
  `41-fontbin…20261223c`、`80-ide…20261223c`。`node --check` 3 支 PASS；
  `test_frontend.py` 8 passed（全套 frontend＋studio 之前已35 passed）。
- 真 browser（8011 reload `?nocache=fontfix1`）確認載到 c 版本；monkeypatch
  `downloadFile` 計數：`openFile('/ui/fonts/zh_hant_16.bin')` → dl **0**、
  inspector 顯示 zh coverage 8/8 pages 25 labels 41 unique 缺0；強制 decodeText
  null open `/ui/ui.json` → dl **0**、只見 toast「唔會自動下載；請用『下載』掣」；
  `ideOpen('/ui/fonts/icons_16.bin')` → dl **0**、inspector title icons_16.bin。
- 今次只改 WebMaster static JS／index／docs，唔改 firmware，board 仍
  `lv-json-base-5/app=3f5e6a30 page=home src=fat`。未 push。

<a id="7-935"></a>

### 7.935 2026-12-23（UI 熱載入 log 分層：修 theme／icons 共用 stat 的 1 s 重載迴圈）

- **症狀（用家真機 log）**：`ui_spec` 每秒 `熱載入：theme.json 有變` →
  `theme：13 色／3 radius…` → `icons：29 個` → `OSD 配置（FAT）…` →
  `page pixel_controller（fat）：46 widgets…` 全層 rebuild。真機 status
  `reloads=1237 / up_s=1243`（每秒都 reload）；同時 `計時`／`UI 倒數`／
  pixel per-pass `plan gen`／`值流 pool`／`重播 mode`／`mode mirror` 全在
  INFO，冇分層。
- **根因**：`nc_ui_tick` 的 1 s watcher 只用同一個 `struct stat tst`：先
  `stat(UI_THEME_PATH,&tst)` 再 `stat(UI_ICONS_PATH,&tst)` 覆蓋，跟住 theme
  比較其實攞咗 icons 的 mtime／size → theme 永遠「有變」；該 branch 每次再
  重讀 icons／OSD＋full page。唔係真正檔案變更。
- **修（分層）**：新增 `firmware/components/tasks/lvgl_task/include/nc_ui_watch.h`
  （`nc_ui_file_stamp_t`：present＋mtime＋size 比較）＋每層一個 stamp。
  `ui_watch_layers()` 只對真正變（或出現／消失）的 layer 叫 loader：
  theme→只 load theme（成功才叫 OSD 重算顏色）；icons→只 load icons；
  fonts→只 load 字型；theme／icons／fonts 任何成功變更 → 同一個 tick 用
  記憶體 page JSON rebuild 一次；OSD 自己 watch、獨立套用。theme／icons
  先 parse 落 temporary、通過驗證才一次過 commit；壞版本（mtime＋size）
  記住只試一次、只 warn 一次。
- **Log 分層**：default INFO 只留 commit 摘要一行（例：
  `UI 熱載入：theme.json → page home 已重建`）、page 切換、生命週期、
  WARN／ERROR。theme 色數、icons、binfont、OSD 幾何、page widgets、
  每秒計時／倒數、`mode mirror`，以及 pixel per-pass `plan gen`／
  `值流 pool`／`重播 mode`／`mode 步數`／`mode self-step` 改 `ESP_LOGD`；
  最初 build `CONFIG_LOG_MAXIMUM_LEVEL=3` 把 DEBUG compile 走；用家提醒
  原有 `log_debug_mode` runtime 設定後，見 §7.936 改成 max DEBUG＋
  quiet/full runtime gate（final v8）。冇變更時 UI／pixel routine log 0 行。
- **Host**：新增 `tools/hosttest/uiWatch_test`（獨立 stamp、mtime／size／
  存在性變化、壞版本只一次）PASS；`run_all.sh` `TESTS` 47→**48** 支。
  portable Zig final：**35 OK／13 FAIL**（之前 baseline 34/47；同一批 13 支
  仍係 Windows/POSIX portability已知限制：task/mod/hub/buf/pxEngine/
  pxScan/pxLayout/stateFile/ncStore/ncManif/hw_action/cacheFile/cacheDict；
  新 test +1 OK）。Python gates 仍過。
- **Build／OTA**：CP-F `NC_DISPLAY=ON` IDF v6.1.1（IGNORED build dir 沿用
  pixel tasks；build 時暫改 project tasks.json level=4，finally 還原；
  tracked 檔無被改動）。image **2,028,672 B**、sha256
  `d19c1533b91c741745869360012568e6a35ed722ade1f46509577cbad6aa3bca`、
  fw `lv-json-base-6`、app `c5f394ab`。WebMaster USB NC4 OTA
  40.24 s → END ok → APPLY。factory reset 後 pre-OTA backup 還原
  31/32 非 cache 檔（hardware.json 保留新 fresh generated 預設；舊備份
  只差新 ENC／PWM 預設欄位），再 reboot `rst=3 up_s=8`。
- **真機驗證（final）**：`fw=lv-json-base-6 app=c5f394ab ui.src=fat
  page=home theme=traework widgets=10 errors=0`、heap 43,083、FAT free
  6.69 MB、mixed_demo 播放中。boot 後 10 s quiet window：**ui_spec／
  px_effect／px_content 0 行、total log 0 行**，`reloads=1→1`、draws
  21→21、mode steps 74/144 有前進。之後強制改一次 `/ui/theme.json`
  （同內容重寫）：3 s 內只有 **1** 行
  `ui_spec: UI 熱載入：theme.json → page home 已重建`，draws 21→22、
  errors=0；之後 5 s UI／pixel **0 行**、reloads 1→1、total 0 行。
- 此版本地 commit `6d0aaac1`；之後用家提醒 `log_debug_mode`，見 §7.936。

<a id="7-936"></a>

### 7.936 2026-12-23（用家提醒：既有 `log_debug_mode` 要真正控制 DEBUG 層；final v8）

- 用家：「我記得我有一個設定是設定不同 print log 的等級的」→
  `system.json:log_debug_mode`（0=簡 E/W/I、1=詳全部）本來就有，經
  `0x1103 STATUS_SET` 可即時切、NVS 記住下次開機。問題是
  `CONFIG_LOG_MAXIMUM_LEVEL=3`（INFO）把 §7.935 降級的 `ESP_LOGD`
  在 compile time 剪走，所以 `log_debug_mode=1` 根本見唔到新 DEBUG 細節，
  談唔上 runtime 分層。
- Fix：`firmware/sdkconfig.defaults` 加 `CONFIG_LOG_MAXIMUM_LEVEL_DEBUG=y`
  （default level 仍 INFO，max=4）。`nc_log.c apply_level()`／
  `nc_log_capture()` 不再永遠叫 `esp_log_level_set("*", ESP_LOG_VERBOSE)`：
  quiet → `ESP_LOG_INFO`＋mask E/W/I（2 KB／512 B）；full →
  `ESP_LOG_VERBOSE`＋mask ALL（8 KB／1 KB）。quiet 時 `ESP_LOGD` 在
  runtime gate 被擋、連 nclog hook 都唔入；full 才放行。0↔1 即時生效、
  無需 rebuild。
- Cost：CP-F image v6 2,028,672 → v8 **2,062,336 B（+33,664 B）**；
  app partition 仍 51% free；boot 後 heap 42,123 B（v6 43,083 B，少
  ~0.96 KB，因 DEBUG 編入）。
- Build／OTA：`lv-json-base-8`、app `959e3098`、sha256
  `595df6cdf1277d2015a26a8b7ccbb8502c6c35436fb46a91fc290f9dbe64378e`；
  IDF v6.1.1 (Windows .idf) build rc=0。WebMaster USB NC4 OTA 40.8 s
  success。factory reset 後 pre-OTA backup 還原 **32/32** 非 cache 檔
  （hash 全 match），再 reboot `rst=3 up_s=7`。
- 真機（`fw=lv-json-base-8 app=959e3098 page=home src=fat theme=traework
  widgets=10 errors=0`）：default `status log` = `lvl=0 mask=7
  buf=[2048,512]`，8 s quiet **0 行**；`0x1103 STATUS_SET
  {"System":{"log_debug_mode":1}}` → `0x1104`，`lvl=1 mask=31
  buf=[8192,1024]`，3 s 收到 **186 行**，D 級見 `ui_spec: mode mirror ev=…`、
  `px_effect: plan gen=…`／`值流 pool`／`mode self-step`、
  `px_content: 重播 mode`／`mode 步數`（IDF `wl_flash`／`vfs_fat`
  DEBUG 亦會出，量係診斷級）。設返 `log_debug_mode=0` → `lvl=0 mask=7
  buf=[2048,512]`，6 s **0 行**、`errors=0`、draws=22、mixed_demo
  steps 46/144。
  之後 quiet 下重寫一次 `/ui/theme.json`：3 s 內 3 行（2 行 FILE_BEGIN／END
  ＋ **1 行** `ui_spec: UI 熱載入：theme.json → page home 已重建`），
  draws 22→23、errors=0；再 5 s **0 行**。

<a id="7-937"></a>

### 7.937 2026-12-23（16 MB CP-F WiFi 要編入映像，但 `wifi.enable=0` 真係唔啟動；final v9）

- 用家：「wifi 在十六 mb 版本的是要有的,只是不啓動」。之前 v8 的 ignored build
  sdkconfig 係 `CONFIG_NETCORE_WIFI=n` → `status.wifi.compiled=0`，唔符合產品要求。
- **Build config**（tracked `ports/project/S3/ESP32-S3-Control-Panel-F/sdkconfig.defaults`）：
  `CONFIG_NETCORE_WIFI=y`（原本已有）＋ `CONFIG_ESP_WIFI_REMOTE_ENABLED=n`（S3 原生
  radio，唔要 remote shim）＋ 關 `CONFIG_ESP_WIFI_IRAM_OPT`／`CONFIG_ESP_WIFI_RX_IRAM_OPT`
  （約省 18 KB DIRAM；WiFi 仍可用，IRAM speed 少少慢）。ignored build sdkconfig 同步
  一樣；pixel tasks 仍是 build preset 臨時啟用（tracked default 還原）。
- **真係唔啟動**：`nc4_espnow.c` 的 `nc4_espnow_boot()` 加
  `if (!nc_wifi_used()) return ESP_ERR_INVALID_STATE`：`wifi.enable=0` 時
  `nc_wifi_boot()` 唔 init，ESP-NOW boot 亦唔可以繞過佢 `esp_wifi_init/start`。
  未加 gate 前 v9 一 boot 就被 ESP-NOW 偷開 WiFi，internal heap 跌到 3,099 B、
  UI `page="-" src="none"` 起唔到。
- **DRAM 空間**（WiFi 編入後 linker 最初 `dram0_0_seg` overflow 4,464 B）：
  1. `nc_ui_spec.c` theme／icons parse temporary（~3.4 KB）由 static BSS 改
     malloc/free；2. `s_cmd_binds`（18,208 B static）改第一次有 direct command
     descriptor 才由 `heap_caps_malloc(SPIRAM)` 配（default 8 頁 0 個 → 0 B；事件
     callback 指針 lifetime 到 reboot）；3. `nc_wifi.c` `s_aps[32]`（2,944 B）
     改在 `wifi_mgr_task` 內 malloc（只有 WiFi 真開才有）；4. 以上 IRAM opt n。
  最後 DIRAM 303,426 / 341,760 B（88.78%，剩 38,334 B），boot 後 internal heap
  **30,871 B**。
- **Build／OTA**：`lv-json-base-9`、app `e4ab5425`、image **2,613,696 B**
  (`0x27e1c0`)、sha256 `8cb0c4d3e9857e5f7a97fe581d76b241f11f6024dc0476ca72a825a9d3095142`；
  IDF v6.1.1（Windows .idf）rc=0；`idf.py size`: Flash Code 1,616,028 B、Flash Data
  864,700 B、Total 2,613,582 B（.bin pad 114 B）、DIRAM 303,426 B（剩 38,334 B）。
  4 MB app partition 剩 `0x181e40` = 1,581,632 B（37.71%）。USB NC4 OTA 52.69 s
  success；factory reset 後 pre-OTA backup 還原 32/32 非 cache 檔（hash 全 match），
  reboot 後 `up_s=7`、heap 30,871。
- **真機（final）**：`fw=lv-json-base-9 app=e4ab5425`、`ui.src=fat page=home
  theme=traework widgets=10 reloads=1 errors=0 draws=21`、mixed_demo
  `steps 113/144 state0` 播放中；`status wifi` = `{compiled:1, state:"off_config",
  enabled:0, ssid:"", ip:0}`；`display.ui.espnow={ready:0, stage:-1, err:259}`。
  boot log 見 `wifi: Wi-Fi：wifi.enable=0 → 唔初始化（0 B 靜態以外、0 B heap）`、
  `espnow: Wi-Fi 未啟用（network.json wifi.enable=0）→ 唔啟動 Wi-Fi／ESP-NOW`、
  `netcore: ESP-NOW boot：ESP_ERR_INVALID_STATE`；冇 `esp_wifi_init`／WiFi driver task。
- 註：此 16 MB CP-F 的 pixel+LVGL＋WiFi 編入，只驗 `wifi.enable=0`（唔啟動）；
  `wifi.enable=1`／ESP-NOW 實際起 radio 的 heap 餘裕未在此 build 驗。
- Host suite final：35 OK／13 FAIL（同前 13 個 Windows/POSIX portability fail 相同；
  `uiWatch_test` PASS）；`ui_spec.py check-baseline` OK、status 分頁 928 節 check OK。

<a id="7-938"></a>

### 7.938 2026-12-23（CP-F 系統級能力預設齊全；USB 改 OTG CDC；PSRAM BSS 補 internal RAM）

- 用家：「我也沒法在這裏啓動 usb cdc；除了 WiFi 之外，其他基礎能力都預設有（只系統級）；
  至於任務，要另一個快速編寫方式（現時 tasks 填法太難）」。最後一項見本節尾，未動任務格式。
- **根因**：CP-F hardware `wiring.json` 的 `USB.phy` 一直係 `usj-fs`（`board.json
  console=usb-serial-jtag`）→ `kind:"usb",index:0` 解析成 `usb_jtag`；
  `system.json usb.cdc_log=1` 只對 OTG 生效。S3 的 USJ／OTG 共用 GPIO19/20 同一條 FS
  PHY，**只能二選一**；就算 `CONFIG_NETCORE_USB_OTG=y`、`TINYUSB_CDC_ENABLED=y` 都已
  編入，USJ 模式都唔會出現 CDC。
- **改動**（tracked hardware defaults）：
  - `wiring.json`: USB.list[0] `phy:"usj-fs"`→`"otg-fs"`；`board.json console`→`"none"`。
  - `sdkconfig.defaults`: `CONFIG_ESP_CONSOLE_NONE=y`＋`SECONDARY_NONE=y`（之前
    `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`），comment 記錄 binary 用 TinyUSB OTG CDC。
  - ignored build sdkconfig 同步；`ncport_gen/nc_port.c` 見到
    `s_usb_kinds[1] = { NC_LINK_CDC }`。`system.json` 不用改：`usb0 kind:"usb",index:0`
    自動變 CDC、`usb.cdc_log=1` active。MSC descriptor / TinyUSB MSC 仍編入（`msc:0`
    per-link 唔交碟；要交碟可 runtime config 改）。
  - **System-level capability audit**：`NETCORE_USB_OTG=y`、`TINYUSB_CDC_ENABLED=y`、
    `CONFIG_TINYUSB_CDC_COUNT=1`、`TINYUSB_MSC_ENABLED=y`、`NETCORE_WIFI=y`、
    `NETCORE_PIXEL=y`、`NETCORE_CONTENT=y`、`LOG_MAXIMUM_LEVEL_DEBUG=y`。未開嘅只有
    test-only `PXBENCH`／`EFFECT_BENCH`、S3 不適用 `USB_OTG_HS`／`CONSOLE_TEE`／
    `WIFI_HOSTED`；任務係另一層（`tasks.json`），冇因為今次改動而預設全開。
- **USB CDC 的記憶體代價**：OTG 真正初始化 TinyUSB 之後，v10 未改 PSRAM 前 boot 後
  `heap=6,223 B`（fresh）；還原 pixel 熱載入時 `rst=6`。`s_parse_scratch` 係 16,410 B
  static scratch；加 `CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y`（CP-F hardware
  defaults）＋ `nc4.c` 的 `s_parse_scratch ... EXT_RAM_BSS_ATTR`。build 顯示
  `.ext_ram.bss` **30,196 B**（0x75f4；NC4 16,410 ＋ IDF 自動搬 lwip／net80211／libpp
  等 BSS）。DIRAM 由 303,126 → **272,982 / 341,760 B（79.88%，剩 68,778）**；
  fresh boot heap 36,411 → 還原舊 tasks 後 reboot 最高 **55,343 B**（up=115 s、
  mixed_demo 142/144、errors=0、reloads=1、draws=21 穩定）。
- **真機 OTG CDC**：Windows 見 `COM6`，`USB VID:PID=303A:4003`（CDC+MSC），舊
  COM11 303A:1001 USJ 消失；WebMaster active 已改 COM6、cid 0xEAB4。經 CDC 的
  `POST /api/firmware` OTA **16.12 s** success（之前 USJ 51.34 s）。factory reset 後
  pre-OTA backup 還原（32/32 non-cache hash match，最後 diff=0），reboot `rst=3`。
  `status sys`：`fw=lv-json-base-10 app=60ea5c8f cid=60084 up_s=115 heap=55,343
  h_dma=43,455`；`status wifi={compiled:1,state:"off_config",enabled:0}`；
  `display.ui={page:"home",src:"fat",theme:"traework",widgets:10,reloads:1,errors:0}`；
  log `lvl=0 mask=7 buf=[2048,512]`；espnow `ready:0 err:259`（wifi.enable=0 gate）。
- **Build**：`lv-json-base-10`、app `60ea5c8f`、image **2,610,624 B** (`0x27d5c0`)、
  sha256 `001688d4de43e08294018be7a1d6824fd9744bb38db0bd354cf2be1fda17b433`；
  `idf.py size`: Flash Code 1,613,428、Flash Data 864,396、Total 2,610,506 B（pad 118）、
  DIRAM 272,982／341,760（79.88%，剩 68,778）、`.ext_ram.bss` 30,196。app partition
  free `0x182a40` = 1,583,680 B（37.76%）。host suite same **35 OK／13 FAIL**（同一組
  Windows/POSIX portability；`uiWatch_test` PASS）、`board.py check` 0 error（21 warnings）、
  `status_pages check` OK。
- **注意／未完成**：
  - 現在 USB PHY 係 OTG CDC（`console=none`），早期 bootloader／USJ log 唔見；
    要返 USJ 就要改 `wiring.json` phy＋`board.json console`＋hardware sdkconfig 再
    rebuild（不能兩者同時）。若新 firmware 唔 enumerate，復原要 BOOT strap 入 ROM。
  - 還原途中 factory-reset 後內嵌 `tasks.json` 有 `watchdog=true`（lvgl/render）；多次
    pixel 檔熱 reload 曾 reboot 一次（`rst=4`）；還原 pre-OTA tasks（無 watchdog），
    reboot 後連續 115 s stable。呢個亦係下面 task 快速編寫要處理嘅坑。
  - 用家另外要求：任務要「另一個方式快速編寫」（現時 `tasks.json` level／affinity／
    prio／watchdog 手填太難）——本節未改 task schema／UI；下一步建議 WebMaster
    Task Studio 表單或 CLI preset，待用家揀方向。

<a id="7-939"></a>

### 7.939 2026-12-23 v11（ESP-NOW 系統能力預設恢復 active；WiFi STA/AP 仍 off_config）

- §7.938 加了 PSRAM BSS 後 heap 夠，重新檢視「除了 WiFi 之外，其他系統級能力預設有」：
  CP-F `system.json` 的 `ESPNOW` link 係 `enable:1` 的系統級 capability；v9／v10 為咗
  省 heap 把 `nc4_espnow_boot()` gate 在 `nc_wifi_used()`，結果 `espnow.ready=0`，
  同「所有其他系統級能力預設有」矛盾。v11 移除該 gate、恢復原本預設（WiFi STA/AP 由
  `nc_wifi_boot()` 的 `wifi.enable=0 → off_config` 管，ESP-NOW 用同一條 radio 照跑）。
- **實機 v11**：`status wifi={compiled:1,state:"off_config",enabled:0,ssid:"",ip:0}`；
  `display.ui.espnow={ready:1,stage:99,err:0,enabled:1,ch:1,enc:0,peers:0,bound:0,
  target:65535}`（未做 scan／bind 實測，只係 boot 成功 ready）。`ui.page=home
  src=fat theme=traework widgets=10 reloads=1 errors=0 draws=21`、mixed_demo
  `steps 109/144`、log `lvl=0 mask=7`、host heap **24,067 B**（up=73 s 穩定，ESP-NOW
  active 減 ~31 KB），`rst=3`。USB CDC 仍是 COM6 303A:4003。
- Build `lv-json-base-11`、app `e80b05f4`、image 2,610,352 B (`0x27d4b0`)、sha256
  `d79b98807f78230d99e55f4c88d205a9f39849dd76869801ac3d54f65ec9a7a3`；`idf.py size`
  Flash Code 1,613,236、Flash Data 864,316、Total 2,610,234（pad 118）、DIRAM
  272,982／341,760（79.88%，剩 68,778）；COM6 CDC OTA 15.94 s success。
  pre-OTA backup 還原；tasks/driver 經 runtime 正規化後 hash 不同但 JSON 核心相等。
  **重要**：factory reset 後 build 內嵌 tasks 的 `watchdog=true` 會喺大量 pixel 熱載入
  觸發 reboot；先上 tasks（backup 冇 watchdog）＋reboot 後 heap 24,479，再上 pixel
  檔（map→mode→effects→registry，每步 8 s）全部 OK、errors=0。今次 build 的 temp
  tasks 已順手將 watchdog 全設 false（tracked default 還原）；正式 task 格式未改。
- 註：`wifi.enable=0` 只代表 **WiFi STA/AP 唔啟動**；ESP-NOW 會叫 `esp_wifi_init/
  start`。若用家要求嚴格到 WiFi driver 完全唔 init，就要再 gate ESP-NOW（由系統能力
  預設清單剔除）；現時選擇保留 ESP-NOW 預設能力。host suite 未因少量 comment 改動
  重跑（前 §7.938 35 OK/13 FAIL baseline 不變）；`board.py check` 和 status check
  已在本輪通過（本 status 修改後再跑 index）。

<a id="7-940"></a>

### 7.940 2026-12-23 v15（澄清：tasks.json 係控制「邊啲 task 編入 firmware」；自動 reconfigure）

- 用家再澄清：「我的意思是控制那些編進去 firmware，因為我完全拒絕用 CMakeLists 這種方法」。
  之前 v14 方向（全部 task 一律編入）理解錯用家意思，**已撤回**：恢復
  `tasks.json` 做 build 開關——**project `tasks.json` 寫 `level:-1` → 該 `*_task` 唔編入
  firmware**；`level>=0` → 編入，runtime 再按 level／affinity 決定跑唔跑。用家只需改
  tasks.json；不用改 CMakeLists。所有 14 project 嘅 tasks.json 已經列齊 7 個 `*_task`。
- 回復 `NC_TASK_OFF` gate（top-level CMake 讀 project tasks.json → task component
  / main PRIV_REQUIRES / main.c `NC_TASK_NO_*` guards 全部照舊）；另加
  `CMAKE_CONFIGURE_DEPENDS` 對 project tasks.json，所以改完 level **普通 build 會自動
  reconfigure**（唔使 `--fresh`／清 build dir／改 CMake）。`main.c`／`main CMakeLists`
  guard 已還原；`s_binds` 8,064 B → PSRAM BSS 保留（v14 時為所有 task 編入而加，對
  internal heap 有益；唔影響 build gate）。
- **實際 operation（用家問的開關）**：
  1. 編輯 `ports/project/S3/ESP32-S3-Control-Panel-F/data/config/tasks.json`（或其它
     project 同名檔）。要唔編入：把該 `*_task` 的 `"level"` 改 `-1`；要編入：改 `4`
     （pixel/render/lvgl）或合法 `>=0`，`affinity` 要非 `[0,0]` 才會 runtime 跑。
  2. 直接 build（Windows session 用 `.testenv/idf.cmd`；普通 `make.py build` 亦可）。
     log 應見 `-- tasks.json level=-1 → 唔編 task：<names>`；改 tasks.json 會自動
     `Re-running CMake...`。
  3. flash／OTA。被編入嘅 task 先會出現在 `0x1005`（`STATUS_GET keys=tasks` 太大會
     `block_too_big`，用 0x1005 或 `tools/nc4.py ... raw 0x1101`）。
  4. runtime 檔 `/data/config/tasks.json` 只控制已編入 task 嘅啟動（再設 `-1`）；
     如果 build 已經將 component 剔走，runtime 寫 level 都唔會變返出嚟。
- **實測（CP-F）**：
  - 第一次 v15 build（tracked CP-F tasks 仍 pixel_* -1、schedule -1）：CMake log
    `tasks.json level=-1 → 唔編 task：pixel_encode_task;pixel_paint_task;pixel_effect_task;schedule_task`；
    map 冇 pixel 三條／schedule，只有 render、lvgl、trigger。
  - 只改 project tasks.json：pixel_encode/paint/effect `-1→4`、lvgl/render watchdog
    `true→false`（schedule 留 `-1`），**冇改任何 CMakeLists**，普通 build → log
    `[1/2] Re-running CMake...`、`tasks.json level=-1 → 唔編 task：schedule_task`；
    map 有 pixel_*、render、lvgl，`schedule_task` absent。由「改 tasks.json」到
    reconfigure/build 成功自動完成。
  - final CP-F v15：`lv-json-base-15`、app `9bfd07ac`、image **2,609,936 B** (0x27d310)、
    sha256 `384a10aee0685283e3b5c588389761768263f5a95c6845c6f14c977abd57f529`；
    COM6 USB CDC OTA 15.89 s success；fresh `0x1005`：pixel_encode/paint/effect 4
    started1，`schedule_task` 唔出現（因 level -1 無編入），render 4、lvgl 4、trigger 2、
    ncm 4 有；`heap=13,131`；`ui.page=home errors=0 reloads=1`、espnow ready1、
    wifi compiled1 off_config enabled0。還原 pre-OTA driver＋pixel 4 檔後 `up=70 s`、
    `heap=12,719`、mixed_demo `46/144`、`draws=21`、errors0。
  - final size：Flash Code 1,613,236、Flash Data 863,900、Total 2,609,818（pad 118）、
    DIRAM 264,918／341,760（77.52%，剩 76,842）。host suite final **35 OK／13 FAIL**
    （同前 13 個 Windows/POSIX portability baseline；`uiWatch_test` PASS）；
    `ui_spec.py check-baseline` OK、`board.py check` 0 error（21 warnings）、
    status 分頁 931 節 check OK。
- 註：`hello` 係 N16R8 tasks.json 歷史 entry（component 已冇），不影響 gate。
  `lvgl_task` 仍然要 display project 才會加入 build；其它 task 的 gate 就係 tasks.json。

<a id="7-941"></a>

### 7.941 2026-12-24 v16（level 語義拆分：-2 = project build gate；-1 = runtime 開關）

- 用家澄清：之前（v15）用 project `tasks.json` 嘅 `level:-1` 表示「唔編入 firmware」；
  而家改為 **`-2` 先係 build gate**；**`-1` 回歸普通 runtime 開關**（已編入、預設唔啟動）；
  `>=0` = 編入、runtime 按 level／affinity 跑。`-2` 只喺建立 project／build 時用；
  firmware（runtime）冇 build gate，見到 `-2` 只當負數 → 唔跑。
- 改動：
  - `firmware/CMakeLists.txt`／`firmware/main/CMakeLists.txt`：build 過濾由 `level == -1`
    改為 `level == -2`；log 改 `tasks.json level=-2 → 唔編 task：...`；註解跟新語義。
  - `firmware/components/sys/config/nc_cfg_load.c`：runtime parser 接受 `level` -2..7
    （之前 -1..7）；`has_level=true`、`level=-2`，`slot_will_run()` 見 < 0 → 唔 declare／唔
    啟動。咁 project seed 落去嘅 `-2` 唔會因為「超範圍 → 當冇寫」而 fallback 固件預設 level 4
    反而跑。`-3` 仍超範圍 → 當冇寫。
  - 14 個 default project `tasks.json`：原本 59 個做 build gate 嘅 `level:-1` 全部改 `-2`
    （build 清單不變）；`_comment` 更新。現時無 project 有 `-1`（保留嚟做 runtime 開關）。
  - host tests：`cfgstruct_test` 加 -2 有 has_level／level、-1／-2 都唔算 invalid、-3 超範圍；
    `task_test` 加 level=-2 → runtime 唔啟動（唔 fallback）。
- 驗證（macOS，idf=v6.1.1；`python3 tools/tenv.py brief`：host 可跑、board unknown）：
  - `bash tools/hosttest/run_all.sh` → **48/48 OK**（`cfgstruct_test` 278/278；`task_test`
    ALL PASS）。
  - CP-F release build（`--no-doctor`，用現有 macOS build dir；doctor 的舊 SuperMini build
    dir pixel-ring warning 與本次無關）：CMake log `tasks.json level=-2 → 唔編 task：
    schedule_task`；map `schedule_task=0`、`pixel_effect_task=18`、`render_task=338`、
    `lvgl_task=1639`、`trigger_task=60`；image 2,477,744 B（0x25ceb0）、sha256
    `66fbbb56…ab108`。
  - 臨時把 CP-F `schedule_task` 改 `-1`（其餘不變）→ 普通 build `[1/2] Re-running CMake...`、
    冇 `-2` gate log；map `schedule_task=141` → 已編入；image +8,256 B。還原 `-2` → 再 build：
    gate log 返嚟、map `schedule_task=0`、image sha 回到同一粒 → `-1` 可編入／`-2` 剔走。
  - 未 OTA／未上板（序列埠讀唔到）；上面係 host＋build 結果。

<a id="7-942"></a>

### 7.942 2026-12-24 14 project 設定盤點＋第一批統一（CDC／預設／seed／stale）

- 用家要求整體睇 14 個 default project 嘅出廠設定，找出長期開發累積嘅不一致，按
  「大家都有嘅基礎能力共用／driver 跟返硬件」原則統一。本節係盤點結果＋已做嘅低風險清理。
- **盤點（改之前）**：
  - USB CDC：有效可用只有 8/14（7 塊用 otg-fs／otg-hs 嘅 S3 ＋ P4-WIFI6-DB）。
    N16R8／SuperMini 仍 `usj-fs`＋`console=usb-serial-jtag`；FireBeetle2 link 指
    `USB.list[0]=usj-fs`（第二條 OTG HS 冇用）。P4-NANO USB 全關（HS 同 ETH ref_clk
    撞腳、schematic 未核）；P4-ETH 冇 USB PHY；C3 只有 USJ 冇 OTG。
  - WiFi：compile 只有 5/13 WiFi 板（CP-F、N16R8、FireBeetle2、P4-NANO、WIFI6-DB）；
    FireBeetle2／WIFI6-DB `wifi.enable=1` 連 `NETCORE-TEST`／`netcore123` 測試憑證，
    其餘 WiFi project 係 enable 0。
  - Tasks：14 個 project 都列齊 7 個 `*_task`；但 CP-F 嘅 pixel_encode／paint／effect
    係 level 4，而 CP-F `CONFIG_NETCORE_PIXEL=n`（2026-12-23 v15 build-gate 測試後
    未還原）；N16R8 多咗歷史 `hello`（component 已冇）。
  - 其他：CP-F hardware.json 仍係舊 usj-fs／冇 RMT（wiring 已改 otg-fs 未 sync）；
    project.json `seed` 同實際 data/config 檔唔一致；4 個 hardware driver.json＋鏡像
    仍有冇人讀嘅 USB 段（board.py 4 個 unknown-key warning）；P4-NANO 漏 resources.json；
    FireBeetle2／WIFI6-DB system.json 漏 cID；Mini-Nano usb0 msc=1（其他 S3 係 0）。
  - network.json schema 形狀仍有 8 個 S3 project 只有 wifi 段（缺 hostname／priority／
    lan／bt／espnow）——未改，待拍板用邊份做 canonical。
- **已做（低風險清理）**：
  - **CDC 對齊**：N16R8／SuperMini wiring `usb.phy` usj-fs→otg-fs、board console
    usb-serial-jtag→none、sdkconfig `CONFIG_ESP_CONSOLE_NONE=y`＋SECONDARY_NONE；
    FireBeetle2 system.json link 由 `usb0`（index 0=usj-fs）改 `usb1`（index 1=otg-hs），
    route in 跟住改。之後 11/14 有效 CDC；剩 C3／P4-ETH／P4-NANO 如上述硬件原因。
  - FireBeetle2／WIFI6-DB `wifi.enable=0`、清空 `NETCORE-TEST` 嘅 ssid／ssid_pw。
  - CP-F pixel 三個 task level 4→-2（跟 capability 對齊）；N16R8 刪 `hello`。
  - 全部 project.json seed 依實際 data/config 檔重寫；P4-NANO 補 resources.json；
    FireBeetle2／WIFI6-DB 補 cID:""；Mini-Nano usb0 msc:1→0。
  - 刪 4 份 hardware driver.json＋project 鏡像嘅死 USB 段（P4-ETH／Matrix／N16R8／
    Zero），`sync_driver_presets` 重寫鏡像；board.py warning 21→17。
  - `sync_hardware_presets` 重新同步 CP-F（hardware.json 由舊 usj-fs→otg-fs、
    補 RMT）；其他 13 個都 sync。
- **驗證**（macOS，idf=v6.1.1）：
  - `bash tools/hosttest/run_all.sh` → 48/48 OK；`board.py check` 0 error；
    `sync_hardware_presets.py --check`／`sync_driver_presets.py --check` 全對。
  - N16R8 fresh build rc=0（1,501,232 B、sha `6ed2dacc…`、sdkconfig CONSOLE_NONE）；
    SuperMini fresh build rc=0（944,624 B、sha `6ada3465…`）；CP-F build rc=0、CMake
    `tasks.json level=-2 → 唔編 task：pixel_encode_task;pixel_paint_task;pixel_effect_task;schedule_task`
    → map 三條 pixel 同 schedule 都 0；image 2,481,136 B、sha `9717057e…`。
  - **P4 FireBeetle2 `--fresh` build 失敗（未過）**：於 `drv_i80/nc_i80_drv_direct.c`
    編譯錯（`__DECLARE_RCC_ATOMIC_ENV` undeclared、`LCD_DATA_OUT0_IDX`／`LCD_PCLK_IDX`
    等 undeclared）；屬 P4 direct-I80 今日嘅 build 狀況，同本次 config 改動無關。
    因此 P4 方面只係 config-level 改動＋JSON 驗證，未 build／未上板。
  - 未 OTA／未上板（序列埠讀唔到）。
- **未決（下一步想用家拍板）**：
  1. WiFi build：4MB 板（5 個有 pixel）冇 `CONFIG_NETCORE_WIFI`；16MB Mini-Nano 都冇。
     要唔要「16MB 全部補 WiFi」？4MB 係咪因 app partition 1.5MB 唔開？
  2. Pixel capability：`CONFIG_NETCORE_PIXEL`／`CONFIG_NETCORE_CONTENT` 係 Kconfig 的
     compile-time feature gate，唔係另一個 runtime switch。tasks.json level 4 只會
     加入 component；Kconfig 未開時 pixel_effect_task source 被
     `#if CONFIG_NETCORE_CONTENT` 包成空 object、pixel_encode_task 被
     `#if CONFIG_NETCORE_PIXEL` 包成空 object → 唔會 `NC_TASK_AUTO_REG`，runtime 冇
     呢個 task。要真正有 pixel：Kconfig 開 **＋** task level>=0 兩層都要。目前 5 塊
     S3 已開；CP-F／N16R8／Mini-Nano／SuperMini 未開 `CONFIG_NETCORE_PIXEL`（CP-F
     之前 level 4 就係咁樣唔生效）。要唔要全部 S3 開？
  3. 共用方式：CP-F／N16R8 嘅 `CONFIG_NETCORE_WIFI=y` 寫喺 project sdkconfig；
     P4 用 profile；要唔要搬去一個共用 native-wifi profile／hardware defaults？
  4. network.json 8 個 S3 project 仲係舊 minimal 形狀；要唔要用 N16R8 嗰份做 canonical。

<a id="7-943"></a>

### 7.943 2026-12-24 project.json 簡單開關（pixel／wifi／display）

- 用家：兩層 gate（Kconfig capability＋tasks.json level）太複雜、手改 sdkconfig 好難看；
  要一個 project 層、更簡單嘅開關。
- `ports/project/<chip>/<board>/project.json` 加 top-level boolean（唔寫 = 沿用
  hardware／profile defaults，舊 project 兼容）：
  - `display`（原有）：true → `-DNC_DISPLAY=ON`。
  - `pixel`：true → `CONFIG_NETCORE_PIXEL=y`（CONTENT default y）；false →
    `CONFIG_NETCORE_PIXEL`／`CONFIG_NETCORE_CONTENT` not set。
  - `wifi`：true → `CONFIG_NETCORE_WIFI=y`；false → `CONFIG_NETCORE_WIFI` not set。
  - 14 個 project.json 已按現時實際 capability 寫齊 flag：pixel true 5 塊 S3；
    wifi true 5 塊（CP-F／N16R8／FireBeetle2／NANO／WIFI6-DB）；行為不變。
- 實作：`tools/ncbuild/builder.py` 讀 `project.json` → 寫
  `<build>/project_features.defaults` → 經 `NC_EXTRA_DEFAULTS` 排喺所有 defaults 最後
  （`--wifi`／`--no-wifi` 更後，仍然贏）；同 sdkconfig 唔一致會自動刪 sdkconfig 重套
  defaults（唔使手動 --fresh）。`firmware/CMakeLists.txt` 加 project.json 至
  `CMAKE_CONFIGURE_DEPENDS`；`tools/board.py` 收呢三個 key（非 bool → error）及文件更新。
- 注意：`pixel`／`wifi` 係 compile gate，任務仍由 `tasks.json` level 決定（pixel true
  唔會自動改 level；兩層都要）。`render_task` 係公用輸出層，唔依賴 pixel Kconfig。
- 驗證（macOS，idf v6.1.1）：
  - `board.py check` 0 error；host suite 48/48 OK；helper unit：flags／defaults／mismatch。
  - CP-F build 讀到 `project_features.defaults`、no mismatch、rc=0（2,477,952 B、
    sha `093a3b48…`）。
  - 臨時 CP-F `"pixel": false→true`：builder 印
    `project.json 開關同 sdkconfig 唔一致（pixel: sdkconfig=0 → project.json=1）` →
    刪 sdkconfig 自動 fresh → rc=0、sdkconfig `CONFIG_NETCORE_PIXEL=y`（2,534,112 B）。
    還原 false → 自動 fresh 返、`CONFIG_NETCORE_PIXEL is not set`、2,477,952 B。
  - 未 OTA／未上板。

<a id="7-944"></a>

### 7.944 2026-12-24 CP-F USB-CDC OTA 驗證（新 project.json 開關版本）

- 用家要求「嘗試啓動現在連着 USB 的這個安裝新版本」。
- 建置：`git 621b68f2`（clean）→ CP-F release `2,477,952 B`、sha256
  `3a81b901a6db2c1aff75b67741f79cdffeb8fcac5bd6b2af2220057d549ba67d`、
  `fw=v0.1.0-22-g621b68f2`。
- OTA：`/dev/cu.usbmodem11401`、`--addr 0x9830`、image 2,477,952 B；
  BEGIN 3.1 s（erase 2420 KB）→ WRITE 44.9 s（53.9 KB/s）→ END ok → APPLY reboot。
- OTA 前：`fw=7c953a5c-dirty`、`app=01eb1b1e`。
- reboot 後 USB CDC 重新枚舉為 `/dev/cu.usbmodem68EE8F4198301`；`status sys`：
  `fw=v0.1.0-22-g621b68f2`、`app=ccc5624c`、`cid=38960`、`rst=3`、`up_s=61`、
  `heap=81,783`、`h_dma=73,995`、`h_ps=7,427,492`。
- 其他 post-OTA 檢查：`status wifi` `{compiled:1,state:"off_config",enabled:0}`；
  `status display` `en=1 panel=ST7789 src=cache fail=0 errors=0 draws=59`；
  `0x1005` 見 render_task/lvgl_task/trigger_task started；冇 pixel／schedule
  （pixel=false、level -2，如 project.json 開關所定）。
- `python3 tools/tenv.py stamp`：`env=macOS_主力 idf=v6.1.1
  board=ESP32-S3-Control-Panel-F cid=9830 fw=v0.1.0-22-g621b68f2 app=ccc5624c
  git=621b68f2`。

<a id="7-945"></a>

### 7.945 2026-12-24 澄清：系統 USB CDC driver（唔係 project.json 開關）

- 用家澄清：「我沒有看見 CDC USB 的增加」係講 system 的 CDC／USB driver，唔係要
  project.json 加 `cdc` 開關。前一個 commit 7de707c0（project.json cdc 開關）已
  revert（58126ec2），不留低。
- 實際檢查（CP-F，已 OTA `v0.1.0-22-g621b68f2`）：
  - live `/data/config/system.json` 有 `usb: {cdc_log: 1}`（讀返 1,259 B 檔確認）。
  - macOS `ioreg`：`esp_Net-Core` USB，idVendor=12346（0x303A）／idProduct=16387
    （0x4003）／serial=68EE8F419830；`IOUSBHostDevice` active；`/dev/cu.usbmodem68EE8F4198301`
    與 `/dev/tty.usbmodem68EE8F4198301` 都在，經該 port `status sys` 成功。
  - `status rt` 有 `cdc.rx`（prio 7、core 0）＋`TinyUSB`（prio 5、core 0）；`status
    provides` 有 `usb.rx`（4128 B、owner nc4）。USB CDC driver 實際有跑。
  - `status sys` 本身就冇 `usb` 欄位（status keys 只有 sys/storage/cfg/cache/log/rt/
    mem/provides/tasks/wifi/cmds/net/display/pages/clock/ncm）——在 status sys 見唔到
    USB 唔代表冇 driver。
- 如用家睇嘅係 Windows Device Manager／macOS System Information 另一個位置，需再問清楚。

<a id="7-946"></a>

### 7.946 2026-12-24 CP-F 開 USB 磁碟（usb0 msc:1）＋CDC 並存

- 用家澄清：要嘅係「USB 手指」——主機見到可掛載嘅 USB 磁碟（MSC）。之前所講
  「S3 要 CDC 唔要 USB」係指 personality：S3 用 OTG CDC，唔係 USB-Serial-JTAG；
  `kind:"usb"` 只係 hardware class，經 `USB.list[0].phy=otg-fs` 解析成 CDC。
- 改動：`ports/project/S3/ESP32-S3-Control-Panel-F/data/config/system.json`
  的 `usb0` link `"msc": 0 → 1`（同 link 仍係 CDC），build（image 2,477,952 B、
  sha256 `1c3eeb01…`）再 OTA。CDC 與 MSC 同一 composite device（303A:4003）並存。
- OTA：BEGIN 2.8 s → WRITE 11.3 s（213.4 KB/s）→ END ok → APPLY reboot；新
  `fw=v0.1.0-26-gbc5e3863-dirty`、`app=b7f6ce43`、`cid=38960`、`heap=64,451`、
  `h_dma=56,663`、`up_s=31`。
- 結果：macOS 見 **`/Volumes/NC-9830`**（6.9 MB，FAT，內容 cache／config／pixel／
  tasks／tft／ui），可以 host 讀寫（host-write test OK）；`status storage` =
  `mode:"usb"`、`app_ready:0`、`boot.fw_new:1`（換版 factory reset 後 seed 了 msc:1）。
  CDC 仍在 `/dev/cu.usbmodem68EE8F4198301`，status sys 可用。display `en=1 src=cache
  fail=0`；ui 因 storage=usb 用 embed fallback（page home、src embed、errors 0）。
- 注意：USB host 擁有 FAT 時，裝置寫檔要先 `STATUS_SET {"System":{"file_mode":1}}`
  claim，寫完 `file_mode:0` 交返碟；`/data` 唯讀視圖 `/ro` 仍可讀。今次只改 CP-F；
  其他 S3 項目未改（用家可再決定要唔要全部預設 msc:1）。

<a id="7-947"></a>

### 7.947 2026-12-24 全部 S3 都設 USB 磁碟（usb0 msc:1）

- 用家：「我全部都要設定 usb 磁碟」。接 §7.946，9 塊 S3 嘅 `system.json` 現在全部
  `usb0 msc:1`：CP-F 已有；其餘 8 塊（16IO／NoPSRAM／PSRAM／Matrix／Mini-Nano／
  N16R8／SuperMini／Zero-Show）由 0 改 1，N16R8／SuperMini 原本缺省（預設 0）
  補上 `"msc":1`。CDC 設定維持全 S3：`otg-fs`／`console:none`／`cdc_log:1`。
- 注意：`msc:1` 開機 `storage.mode=usb`，FAT 由 USB host 擁有；device `app_ready=0`、
  UI 用 embed fallback、讀 `/ro`、寫檔要先 `file_mode=1`。Matrix 之前為 pixel 讀
  `/data` 特意 `msc:0`，現按用家要求跟其他 S3 一樣改 1。
- 驗證：board.py check 0 error；JSON 全 valid；Matrix build rc=0（`0x108e10` = 1,084,944 B、
  sha `363f5311…`、修 `msc:1` 後帶 dirty）。其他 8 塊未逐塊 OTA（只有 CP-F 連接住）。
  CP-F 仍然係已經 OTA 嘅 `fw=v0.1.0-26-gbc5e3863-dirty`、`app=b7f6ce43`、`/Volumes/NC-9830`。

<a id="7-948"></a>

### 7.948 2026-12-24 WebMaster：WSL 自動查找＋Windows 原生 IDF build（真 build 98s）

**① 起因（先實測，唔靠估）**：`#env` 舊 formula 只睇 `idf`／`cmake`／`ninja`／工具鏈
`status` → 呢部機顯示「建置 firmware：可用」，但 `POST /api/build` 其實 0.53 s 就
`ok:false rc:1`：`make.py` doctor 內 `bash -c ...` 回
`Bash/E_ACCESSDENIED`。原因：Windows 的 `bash` 係 WSL；WSL 裝了 Ubuntu（WSL2）但
`wsl.exe -d Ubuntu` 回 `Wsl/E_ACCESSDENIED`，所以 build 唔止未用 WSL，係完全行唔到。
WSL 入面有冇 ESP-IDF，之前 env 頁完全冇探。

**② 改動**
- 新增 `web_tools/webmaster/wsl_env.py`：Windows registry `HKCU\...\Lxss` 拎 distro
  （名／WSL1|2／預設）；`wsl.exe -d <distro> -- sh -c ...` 只讀探測
  `$HOME/esp/esp-idf`、`$HOME/esp-idf`、`/opt/esp-idf`、`$HOME/esp/esp-idf-*` 有冇
  `tools/idf.py`、見唔見到 repo（Windows→`/mnt/<drive>/...`）、有冇 `python3`。
  每 distro 有 state（ok／error／no-idf／no-repo／no-python）＋error；`WSL_UTF8=1`
  解 wsl.exe 的錯誤輸出；60 s cache。
- `env.py` report 加 `wsl{...}`、`build{backends[],ready}`；`ready.build_firmware`
  改跟真正行得通的 backend（Windows：`native_build_ready()`＝IDF `tools/idf.py`
  ＋IDF Python env＋env PATH 有 cmake／ninja；或者 WSL usable）。`idf_env()` 補
  bundled ninja／idf-exe 的版本目錄、`ESP_ROM_ELF_DIR`、`IDF_COMPONENT_CACHE_PATH`。
- `tools/ncbuild/env.py`：Windows 的 `idf_run()`／`idf_capture()` 用 IDF 自己的 Python
  （`IDF_PYTHON_ENV_PATH`）＋`idf_env()` PATH（bundled cmake／ninja／gcc）直接跑
  `tools/idf.py`，唔經 bash；`idf_version`／`git_rev`／`project_ver`／`git_dirty`
  改 direct `subprocess`（唔經 `bash_capture`）；builder 的 args 改 argv list
  （POSIX 才由 `idf_shell_command()` shlex.quote）；doctor 的 board check／pyserial／
  `idf.py --version`／`python -m esptool version` 全部 direct 或 IDF python。
- `server.py`：`/api/build/info` 加 `backends[]`／`defaultBackend`／`canBuild`＝
  有冇 ok backend（唔再係檔案存在）；`POST /api/build` 加 optional `backend`
  （`auto` 預設，或 `make`／`wsl:<distro>`；指定唔可用 → 400 + 原因）。WSL backend
  係 `wsl.exe -d <distro> -- bash -lc 'cd /mnt/... && env IDF_PATH=... python3 make.py build ...'`；
  回傳加 `backend`／`backendLabel`／`backendKind`，`last_build` 亦記低。`/api/env?refresh=1`
  會強制重探 WSL（UI「重新檢查」）。
- 前端：`#env` 新增「WSL 建置環境（自動查找）」卡（distro／路徑／錯誤／可用狀態）；
  固件頁 Build 卡新增 `#buildBackend`（自動＝本機 make.py 優先，其次 WSL；唔可用
  distro disabled）＋ backend hint；`61-build.js`／`90-env.js` cache-bust
  `v=20261224b`。`index.html` 的 Build `buildState` 改睇 `canBuild`。
  `env._check_toolchain()` 亦改為先睇 `idf_env()` 的 PATH——bundled gcc 搵到就報
  OK（之前本土 PATH 冇 gcc 就 warn「已安裝但未 export」＋叫跑 export.ps1，誤導）。

**③ 驗證**
- `GET /api/build/info`：`canBuild:true`、`defaultBackend:"make"`；
  backends＝`make ok:true`（Windows 原生 IDF，`IDF Python：python.exe`）＋
  `wsl:Ubuntu ok:false`（`存取被拒。錯誤碼: Wsl/E_ACCESSDENIED`）。`#env` 卡
  顯示「未搵到可用／Ubuntu WSL2（預設）／用唔到／E_ACCESSDENIED」，唔會扮得。
- **真 build（經 WebMaster API，Windows 原生）**：`POST /api/build`
  `{"board":"ESP32-S3-Matrix","backend":"auto"}` → `ok:true rc:0 elapsed:98.19 s
  backend:"make" kind:"local"`、artifact `artifacts/ESP32-S3-Matrix.bin`
  **1,084,944 B**（0x108e10，分區剩 31%）、sha256
  `9688421c39065fae5963099765fd52ff5168ce16ee70fe97a8335a737210e4a6`、lines 1882、
  idf v6.1.1（Windows 原生）。build dir `artifacts/build/S3_ESP32-S3-Matrix`
  （新 dir，Windows 路徑；log `artifacts/logs/ESP32-S3-Matrix_2026_12_24_11_19_40.log`）。
  同一次 run 係經 server 的 unsandboxed 子進程；喺 DSH 沙箱內直接跑同一 command
  會在 idf.py 的 cmake asyncio pipe 撞 `WinError 5`（沙箱限制，唔係產品 bug）。
- `python make.py doctor ESP32-S3-Matrix`（非 quick）：`idf.py ESP-IDF v6.1.1`、
  `esptool v5.6.0`、`pyserial 3.5`、板子設定 0 error，全部經 direct 路徑 PASS。
- WebMaster pytest：**431 passed／2 skipped**（baseline 415 passed）＋新 16 個測試
  （`test_wsl_env.py` 8、`test_build_api.py` 4、`test_env.py` 4）；全量仍有 2 failed
  與 6 errors，同 baseline 完全一樣（`test_lvgl_studio` 的舊 watchdog／Unicode
  assertion 同 pytest tmp ACL，非本改動引入）。`test_frontend.py`／
  `test_frontend_build.py`／`test_env*`／`test_build_api.py` 全過。
- 前端 reload 後：`#flash` 的 `#buildBackend` options＝auto／make（可用）／
  `wsl:Ubuntu（唔可用，disabled）`；`#buildState`「就緒（14 塊板）」；
  `#env` WSL 卡內容如上。Server 由 `run.py --no-open` 重開，COM6 自動重連
  （online、device app、free 6.45 MiB）。

**④ 備註**：WSL 的 IDF（如果日後修好 WSL 權限）只會探到就列 backend；本機
WSL 現時用唔到，所以 Windows 原生係今次真正用嚟完成 build 嘅路。冇改任何 firmware
／冇 OTA／冇上板燒錄；只係本機 build 驗證。

<a id="7-949"></a>

### 7.949 2026-12-24 WSL 真因＝Low integrity（唔使 admin）＋WSL 真 build 111.77 s

**① 跟進 §7.948（用家：「我應該有 WSL 環境，睇下有冇辦法提權」）**
- 由未受限 shell 實測：`wsl -l -v` 見到 **Ubuntu／WSL2**（Stopped → 啟動後 Running）；
  `wsl -d Ubuntu -- bash -lc 'echo OK; id -un'` → `OK`／`user`。Ubuntu 入面
  `/home/user/esp/esp-idf` **v6.1.1**（`tools/idf.py` 在）、`~/.espressif` 有
  `python_env/idf6.1_py3.12_env`、xtensa／riscv gcc、esp-rom-elfs；
  `. ./export.sh && idf.py --version` → **ESP-IDF v6.1.1**。
- 之前 `Wsl/E_ACCESSDENIED` **唔係 WSL 冇裝**，亦唔係要 UAC／admin：`whoami` 係
  `tvb-oa\bl24847`，`IsInRole(Administrator)`＝False（Administrators group
  「Group used for deny only」＝UAC filtered medium token）。冇做過 runas／UAC。

**② 真因與修法（Windows integrity level）**
- `icacls` 睇 workspace 內 exe（`.venv\Scripts\python.exe`、artifacts 下的 copy）：
  `Mandatory Label\Low Mandatory Level:(I)(NW)`（DSH workspace-write 沙箱設定，檔案繼承）。
  由呢啲 exe 啟動嘅 process 係 Low integrity；WSL 服務拒絕 Low integrity caller →
  `Wsl/E_ACCESSDENIED`。
- 對照實驗：同一份 `python.exe` 放喺 `C:\Python314`（Medium）→ WSL 正常；copy 入
  workspace → E_ACCESSDENIED；copy 去 `Documents\wsl_probe_exe`（Medium）→ 正常；
  用 temp venv 的 python.exe 做 `icacls ... /setintegritylevel Medium` → 立即
  `wsl -d Ubuntu ...` rc=0。**唔使 admin，亦冇改 access control list／owner**；
  只係將使用者自己 workspace 內的 venv python.exe 由 Low 調返正常 Medium。
- 實際做法：`icacls web_tools\webmaster\.venv\Scripts\python.exe /setintegritylevel Medium`，
  之後用同一個 venv python 重開 WebMaster server（原本 running 的 Low process 要
  重開才生效）。注意：如果之後 DSH 再用 workspace-write 沙箱建立／標記 workspace
  檔案，label 可能再變 Low；由正常 shell 的 `web.ps1` 啟動 server 就冇此問題。
- `wsl_env.probe_distro()` 遇到 `E_ACCESSDENIED` 會加 `hint`（「用正常權限 Python
  啟動／setintegritylevel Medium」），UI WSL 卡會顯示（cache-bust `90-env.js`
  升 `20261224c`）。

**③ 驗證期間順手修到的 4 個真 bug**
1. **WSL probe 用 `sh -c <多行 script>` 會被 wsl.exe 的 Windows command line 拆爛**
   （實測 `$d` 變空 → `IDF` 永遠探唔到、`REPO_OK 0` 假陰性；即使 WSL 權限正常）。
   改 `wsl.exe -d <name> -- sh -s`，script 由 **stdin** 餵入；`probe_distro` 用
   `win_to_wsl()` 後的 `/mnt/c/...`。修後探到 `/home/user/esp/esp-idf` v6.1.1。
2. `env.idf_env(idf_dir)` 的 `d = Path(idf_dir or ... if ... else default_idf_dir())`
   優先次序錯：`_idf_candidates()` 空時**忽略傳入的 idf_dir**，走錯 default
   `~/esp/esp-idf` → native backend 忽然話「搵唔到 IDF Python env」。改為
   `if idf_dir is not None: d = Path(idf_dir)`。
3. `env._idf_candidates()` 漏了 repo 內 `.idf/esp-idf`：正常（Medium）權限時
   `default_idf_dir()` 揀可寫的 `~/esp/esp-idf`（未安裝），舊邏輯就話「搵唔到 IDF」
   （以前只喺受限沙箱因家目錄唔可寫而偶然 work）。已把 `REPO_ROOT/.idf/esp-idf`
   加入候選；`idf_toolchain` 亦經 `idf_env()` 的 PATH 認得 bundled gcc，恢復
   「全部就緒」、missing/warn 空。
4. Windows 原生（`NC_BUILD_SUFFIX` 未設）同 WSL backend 原本共用
   `artifacts/build/<slug>`；CMakeCache 內絕對路徑唔可以跨 OS 共用。WSL backend
   加 `NC_BUILD_SUFFIX=__wsl` → build dir `artifacts/build/<slug>__wsl`，兩邊
   cache 分開。（`tools/ncbuild/env.py::build_dir()` 支援該 env。）

**④ 真 build 驗證（WSL backend，經 WebMaster API）**
- `POST /api/build {"board":"ESP32-S3-Matrix","backend":"wsl:Ubuntu"}` →
  **ok:true／rc:0／elapsed 111.77 s**（make.py 內部印 94 s）／artifact
  `artifacts/ESP32-S3-Matrix.bin` **1,084,944 B**（0x108e10、分區剩 31%）／
  sha256 `3e05705e911435415ecaf628d6f68d8db2aa33f689176e6281f4555bad68f4c6`／
  lines 1853／`backend:"wsl:Ubuntu"`／`idf:"/home/user/esp/esp-idf"`；
  build dir `artifacts/build/S3_ESP32-S3-Matrix__wsl`（S3_ESP32-S3-Matrix 原生 dir
  仍保留）；log `artifacts/logs/ESP32-S3-Matrix_2026_12_24_12_04_04.log`。
- 先前§7.948 的 Windows 原生 build（98.19 s，1,084,944 B，rc=0）仍有效；兩邊
  size 相同；sha 不同係因為 §7.948 時 `PROJECT_VER=v0.1.0-28-g3d64ab85-dirty`，
  今次 WSL 係 `v0.1.0-29-gf7bdfbc4-dirty`（commit 多咗一個），唔可以當同一 binary。
- `GET /api/build/info` 而家：`canBuild:true`、`defaultBackend:"make"`；
  backends＝`make ok:true`＋`wsl:Ubuntu ok:true`（IDF `/home/user/esp/esp-idf` v6.1.1）。
  `GET /api/env?refresh=1`：`ready.build_firmware:true`、`missing:[]`、`warn:[]`、
  `wsl.usable:true`。`auto` 仍先用本機 Windows 原生（快啲）；Build 卡
  `#buildBackend` 兩個選項都 enabled，可揀「WSL · Ubuntu」。
- 另外試過 C3 default project 用 WSL：WSL 路徑本身行到 CMake，但 C3 target 撞
  `espressif__esp_tinyusb` optional／not compatible（drv_usb 仍 require）→ 失敗；
  屬舊 C3／component manager 依賴問題，唔係 WSL 本身（唔計 pass；gitignored
  `dependencies.lock` 被暫時改成 esp32c3，之後 Matrix build 已回復 esp32s3）。
- WebMaster pytest（danger-full-access，非 sandbox）：**439 passed／2 skipped／
  2 failed**（baseline 415；新加 18 個測試：`test_wsl_env.py` 8、`test_build_api.py` 4、
  `test_env.py` 6）。2 failed 同 baseline 同一對 `test_lvgl_studio` 舊 assertion；
  §7.948 見到的 6 個 pytest tmp ACL errors 喺 full-access 下已消失。

**⑤ Follow-up 改動檔案**：`web_tools/webmaster/wsl_env.py`（stdin probe＋hint）、
`env.py`（`idf_env` 優先次序＋repo `.idf` 候選）、`server.py`（`NC_BUILD_SUFFIX=__wsl`）、
`tools/ncbuild/env.py`（`NC_BUILD_SUFFIX`）、`static/index.html`＋`static/js/90-env.js`
（hint、cache-bust 20261224c）、相應 tests（+2 env、更新 WSL probe tests）。冇改
firmware／冇 OTA／冇上板；server 最後用 Medium-integrity 的 venv python 重開，
COM6 仍 online（auto reconnect）。

<a id="7-950"></a>

### 7.950 2026-12-24 WebMaster 網頁 Build 真 run（WSL backend）＋即時進度條

**① 用家要求**：「試試能不能透過網頁工具來建立固件，最好能讓我看見進度」。
舊 UI 用 sync `POST /api/build`：按 Build 後 1–2 分鐘只顯示「建置中…（最長 600s）」
＋固定 header，`lines` 要等 build 完才一次過返，睇唔到進度。

**② 改動**
- `server.py`：新增 `BuildJob`（`state.build_job`）；拆 `_prepare_build()`／
  `_finalize_build()` 畀 sync `/api/build` 同 background 共用。
  - `POST /api/build/start`（**202**）即刻回 `{ok:true,data:{id,running,lines…}}`；
    worker thread 用 `subprocess.Popen` 逐行讀 stdout+stderr（`PYTHONUNBUFFERED=1`；
    WSL script 都有），append job lines；600s timer kill；完成 `_finalize_build`
    → `job.result`＋`state.last_build`＋activity。
  - `GET /api/build/job?since=N` → `data{id,running,lines[],total,since,elapsed,
    board,project,backend,backendLabel,result,error}`；`since`＝已讀行數（增量）。
  - `/api/build/info` 加 `buildRunning`／`buildJobId`。Sync `/api/build` 保持
    blocking 回 result（API／AI／tests 不變）。
- `static/js/61-build.js`：`build()` 改 call `/api/build/start` → 每 500ms poll
  `/api/build/job`；每 poll append 新行落 `#buildLog`（最多 render 1200 行）。
  `#buildProgressWrap`／`#buildProgress`／`#buildProgressText`：configure 顯示
  「配置中／準備中…（已讀 N 行，X s）」；有 ninja `[k/n]` 就出 %（**以最大 n 為主**，
  避免 bootloader 子 ninja 的 x/x 令進度提早 100%；running 上限 99%）；完成 bar
  轉綠 100%「✔ 建置完成，用時…（N 行）」／失敗轉紅。Build 按鈕 busy 變
  「建置中…」disabled。
  reload 後 `restoreBuildJob()` 自動 `GET /api/build/job?since=0` 黐返 running job
  （或顯示上一次完成結果），backend 下拉亦跟返 job 的 backend。
- `tests/test_build_api.py` +3：`start` 202→stream lines→result；lock held→409；
  job idle。frontend token test 跟新 endpoints／progress IDs。
- cache-bust：`61-build.js?v=20261224e`（`90-env.js` 仍 c）。

**③ 真網頁操作（本機 browser，經 UI 按 Build）**
- reload `http://127.0.0.1:8011/#flash` → board `ESP32-S3-Matrix` default、
  建置方式揀 `WSL · Ubuntu`、剔 `--fresh`、按 **Build**。
- 進度實際觀察：4.6 s「配置中／準備中…（已讀 0 行）」→ 30.8 s 41 行 →
  51.9 s 239 行（Configuring done 16.1 s）→ 約 75 s「建置中… 49%（已讀 912 行，
  1.2 min）」bar 49% → 1.6 min main ninja 到 1200+ 行。第一次實測曾見 sub-ninja
  令 % 提早 100%，已改「最大 n」邏輯。
- **reload 實測**：build 中途 reload 頁面，JS 自動 reattach running job：
  「建置中…（2.0 min）」、已讀 1829 行、main ninja `[1332/1335]`，繼續更新；
  `61-build.js?v=20261224e` 載入後正常。
- **完成**：`state.lastBuild = {board:"ESP32-S3-Matrix", fresh:true, ok:true,
  returncode:0, elapsed:128.58, artifact:"artifacts/ESP32-S3-Matrix.bin",
  size:1084944, backend:"wsl:Ubuntu", backendLabel:"WSL · Ubuntu · WSL2"}`；
  job id `b-1798090791901`、1853 行、日誌
  `artifacts/logs/ESP32-S3-Matrix_2026_12_24_13_40_13.log`；artifact sha256
  `476ae4a3cbbdbbe9a46fb457bf8ad5c0fcec5edb82f12c4e627da8a96daa3ab4`。
  畫面：state chip「建置成功（2.1 min）」、bar 綠 100%「✔ 建置完成，用時 2.1 min
  （1853 行）」、artifact chip `artifacts/ESP32-S3-Matrix.bin · 1.03 MiB`、
  terminal 有 `BUILD 完成：ESP32-S3-Matrix（WSL · Ubuntu · WSL2） →
  artifacts/ESP32-S3-Matrix.bin`。
- 完成後再 reload：`restoreBuildJob` 見 finished job 的 `snap.result`，仍顯示
  「建置成功（2.1 min）」／綠色 bar／完整 lines（1853 行，畫面顯示最後 1200 行）；
  refresh 唔會丟失結果。
- 注意：WSL stdout 經 wsl.exe 係分塊到（pipe buffering），configure 30–50 s 之間
  係一段段更新而唔係每行即時；elapsed／已讀行數／% 仍然清楚見到進展。
  冇 OTA／冇 flash（只 build）。Device 全程 online／app（COM6）。

**④ pytest**：442 passed／2 skipped／2 failed（2 failed 同 baseline 同一對
`test_lvgl_studio` 舊 assertion；`tests/test_build_api.py`／`tests/test_wsl_env.py`／
`tests/test_env.py`／`tests/test_frontend*.py` 全過）。

<a id="7-951"></a>

### 7.951 2026-12-24 用家指示：auto backend 改 **WSL 優先**（本機 fallback）

- 用家：「應該是 wsl 優先吧，因為本機的無法安裝 6.1.1」。之前 `auto` 揀第一個
  `ok` backend（`make` 排前）→ 會用本機 Windows 原生 IDF；改為 requested＝
  `"auto"` 時**先揀 `ok` 且 `kind=="wsl"` 的 backend**，冇可用 WSL 才 fallback
  第一個 `ok`（本機 `make`）。指定 backend id 不變（仍可强制 `make`／`wsl:Ubuntu`）。
  `defaultBackend` 由 `make` 變 `wsl:Ubuntu`。
- `static/js/61-build.js`：auto option 字樣改「自動（WSL 優先，本機後備）」；
  hint 自動 → WSL · Ubuntu · WSL2：`/home/user/esp/esp-idf`（v6.1.1）；cache-bust
  `61-build.js?v=20261224f`。README／AGENTS 現況同步。
- tests：`test_build_info_lists_backends_and_auto_prefers_wsl`（改 assert
  `defaultBackend=="wsl:Ubuntu"`）；新增 `test_build_info_auto_falls_back_to_local_when_no_wsl`
  同 `test_build_auto_runs_wsl_when_available`（`POST /api/build` 冇指定 backend 都
  真係行 `wsl.exe`）。pytest **444 passed／2 skipped／2 failed**（同一對舊
  `test_lvgl_studio` assertion；`test_build_api.py` 73 passed with frontend）。
- 實機／網頁驗證：restart server → `GET /api/build/info`：`canBuild:true`、
  `defaultBackend:"wsl:Ubuntu"`；backends 仍有 `make ok:true`＋`wsl:Ubuntu ok:true`。
  reload `#flash`：select 顯示「自動（WSL 優先，本機後備）」、hint
  「自動 → WSL · Ubuntu · WSL2：/home/user/esp/esp-idf（v6.1.1）」。**唔改 backend、
  唔搵平 `--fresh`，直接按 Build** → job id `b-1798091453519`、`result.backend =
  "wsl:Ubuntu"`（job result 確認；terminal 都有 `BUILD 完成：…（WSL · Ubuntu ·
  WSL2）`）、**ok rc:0、66.98 s、261 行、1,084,944 B**、artifact
  `artifacts/ESP32-S3-Matrix.bin`、sha256
  `68e78de630a05cb0f165053416ae821f9cbbfa2746b370ba5ee181f66ccc5fd5`；畫面
  「建置成功（1.1 min）」／綠色 bar。冇 OTA／冇 flash。

<a id="7-952"></a>

### 7.952 2026-12-24 修 `.chip` 太矮（`.led` 8px 圓點撞 `chip led`）— IDF chip 20px 正常

- 用家指出 `<span id="buildIdf" class="chip led">IDF 已找到</span>` 太矮／文字溢出。
   Browser computed style 實測：`#buildIdf` rect **height 8px**，但 font line-height 16px
  ＋ padding 1px 6px＋border 1px → 應為 20px。原因：全局 `.led { width:8px; height:8px }`
  係狀態圓點；綠色 chip 用 `class="chip led"` 撞名 → `.led` 的 `height:8px` 無被
  `.chip` override。所有綠色 chip（`#buildState`、`#sideMode`、`#buildIdf`…）都中招。
- 修：`.chip { ... height: auto; }`（`.chip` 在 `.led` 之後，同 specificity，後者贏）。
  修後實測：`#buildIdf` 62.14×**20px**、`#buildState` 20px、`#sideMode` 20px；
  scrollHeight/clientHeight 都 fit（18/18 content）。Page reload 後 screenshot 正常。
- Regression test：`test_chip_height_not_clipped_by_led_dot_rule`（assert `.chip`
  block 有 `height: auto`）。pytest **445 passed／2 skipped／2 failed**（仍係同一對
  舊 `test_lvgl_studio` assertion）。只改 `static/index.html`（inline CSS）＋test，
  唔使 restart server（reload 已生效）；冇 OTA／冇 flash。

<a id="7-953"></a>

### 7.953 2026-12-24 WebMaster 中央工具第一刀：build ports 副本同主程式 `ports/` 隔離

**① 用家方向**：「幫我強化呢度功能…建立成一個中央工具…要同主程式嘅 ports 隔離
分開，所有嘢喺網頁內部有獨立一份」。目標：WebMaster 的 board/project 選項同 build
輸入，全部讀網頁自己一份；主程式 `ports/` 點改都唔會偷偷影響中央工具。

**② 實作（first milestone）**
- 新增 `web_tools/webmaster/web_catalog.py`＋`web_tools/webmaster/catalog/ports/`
  （由主程式 `ports/` 完整快照：hardware／project／_profiles／_chips／TFT／README，
  **224 檔／511,472 B**，14 boards／14 projects）＋`catalog/meta.json`
  （schema=1、source=`ports/`、capturedAt=`2026-12-24T14:03:37+0800`、
  treeHash=`27c9d964…`、files=224）。主程式 ports 本身冇改。
- Server：`/api/build/info` 的 boards／projects 改讀 `web_catalog.load_catalog()`
  （唔再掃主程式 ports）；回傳多 `catalog{exists,path,boardCount,projectCount,
  files,capturedAt,treeHash,sourceChanged,sourceExists,sourceHash,…}`。新增
  `GET /api/build/catalog`（完整副本＋來源狀態）＋`POST /api/build/catalog/sync`
  body `{confirm:true}` 才由主程式 `ports/` 快照覆蓋網頁副本（唯一寫副本入口；
  冇 confirm→400；唔會寫主程式）。`sourceChanged` 只係唯讀 tree hash 比較提示。
  舊 `_scan_build_targets` 已移除；`_chip_hint` 同 LVGL demo 的 proj_dir 都改讀
  web catalog；webmaster 正常操作唔再直接讀主程式 `ports/`（除 sync／source 比較）。
- **Build 本身用副本**：`_prepare_build` 傳 `NC_PORTS_ROOT=<web_catalog.PORTS_DIR>`；
  WSL backend 的 script 亦帶 `NC_PORTS_ROOT=/mnt/c/.../web_tools/webmaster/catalog/ports`。
  `tools/board.py` 的 `PORTS`／`PANELS` 讀 `NC_PORTS_ROOT`；`firmware/CMakeLists.txt`
  的 `PORT_DIR`／`NC_PROJECT_DIR` 改用 `NC_PORTS_ROOT`（env 未設＝主程式 repo
  ports，舊 CLI／`make.py`／host 行為不變）。所以 profiles／sdkconfig.defaults／
  tasks.json／project flags 都嚟自網頁副本；build 產物仍寫 repo `artifacts/`。
- UI `61-build.js`（cache-bust `v=20261224g`）＋`index.html`：Build 卡新增
  `#buildCatalogInfo`「選項來源：WebMaster 自有 ports 副本（14 板／14 project，
  224 檔；匯入 2026-12-24 14:03:37）— build 用副本，唔讀主程式 ports」＋
  `#btnBuildCatalogSync`「⟳ 匯入 ports」（confirm 後 POST sync，再 loadInfo）。
  主程式 ports 有更新→`sourceChanged` 令文字轉 amber 提示，但唔會自動 sync；
  catalog 未建立時 Build 按鈕 disabled，狀態「ports 副本未建立」。
- tests：新增 `tests/test_web_catalog.py` 3 個（sync 獨立副本／missing／排序）；
  `test_build_api.py` 加 `test_build_catalog_isolated_from_repo_ports_until_sync`
  （主程式 ports 加新 board → /api/build/info 唔變、sourceChanged true；
  未 confirm sync 400；confirm sync 後才見到新 board）＋既有 build tests 加
  `NC_PORTS_ROOT` 斷言；fake_repo fixture 用獨立 temp catalog。pytest
  **449 passed／2 skipped／2 failed**（同一對舊 `test_lvgl_studio` assertion）。

**③ 真 build（經網頁 UI，auto→WSL，catalog 副本）**
- server restart → `/api/build/info`：boards=14、projects=14、catalog.exists=true、
  sourceChanged=false；reload UI 見到上方「選項來源…」文字＋「⟳ 匯入 ports」掣。
- 直接按 Build（auto，fresh 冇剔）→ job `b-1798092365226`、backend=`wsl:Ubuntu`、
  **ok rc:0、70.64 s、271 行、1,084,944 B**、artifact `artifacts/ESP32-S3-Matrix.bin`、
  sha256 `e59dec04bca50f131b77267945cc689dcf8e4267239e7bad9999e80345cbaa60`。
- 證實真係用 catalog：`artifacts/build/S3_ESP32-S3-Matrix__wsl/project_description.json`
  的 `config_defaults` 係 `…/web_tools/webmaster/catalog/ports/hardware/S3/
  ESP32-S3-Matrix/sdkconfig.defaults`；build log 都有 `Loading defaults file
  …/web_tools/webmaster/catalog/ports/hardware/S3/ESP32-S3-Matrix/sdkconfig.defaults…`；
  `VerifyGlobs.cmake` 都指去 catalog 的 TFT 目錄。build 後 `sourceChanged:false`
  （build 冇改到副本／主程式 ports）。
- 備註：`sourceChanged` 用整個 ports tree hash 比較；目前 source 同 copy hash 一樣
  (`27c9d964…`)。若日後主程式 ports 改動，WebMaster 會提示 amber，但要按
  「匯入 ports」confirm 才會更新副本。呢個係中央工具隔離的第一步；其餘
  （更多中央選項／profiles 管理等）可再喺同一 objective 下加強。

<a id="7-954"></a>

### 7.954 2026-12-24 WebMaster 中央工具：Project 細節設定＋新增 project（只寫網頁副本）

**① 用家方向**：「我應該仲有一些選擇和選項可以設定，例如 project 裡邊嘅細節設定…
而家已獨立分開，可以內部做更多客製化設定，例如新增一個 project，喺選擇完版型之後」。

**② 後端（`web_catalog.py`＋`server.py`；全部只寫 `web_tools/webmaster/catalog/ports`）**
- `get_project(board, project|None)`：讀 project.json（預設 project 可傳空）＋
  `files`／`editableFiles`（project 內 `.json`／`.defaults`，唔包 project.json）＋
  `seed`。新 API：`GET /api/build/catalog/project?board=…&project=…`。
- `save_project(board, project, patch)`：只准 `display`／`pixel`／`wifi`（bool）＋
  `seed`（非空字串 list）；唔准改 `name`／`hardware`；寫 project.json 後 refresh
  meta treeHash/files（capturedAt 保留）。API：`POST /api/build/catalog/project/save`。
- `read_project_file`／`write_project_file`：只准 project 目錄內 `.json`／`.defaults`；
  擋 `..`／absolute／`project.json`／非文字；`.json` 先 `json.loads`（invalid→400，
  成功後 canonical indent 2）；atomic write。API：`GET`／`POST /api/build/catalog/project/file`。
- `create_project(board, name, template?, fields?)`：name 2–64 字元
  `[A-Za-z][A-Za-z0-9._-]*`；由同一塊板嘅 template（預設該板 default project）copy
  成 `catalog/ports/project/<chip>/<name>/`；`project.json` 改 name／hardware、
  `default:false`，套 fields（display／pixel／wifi）；重複／錯名 400；只寫 web 副本，
  主程式 `ports/` 唔存在新 dir。API：`POST /api/build/catalog/project/new`
  （要 `{confirm:true}`）。
- **build 進行中**（`state.build_job.running`）所有 project 寫入 API → 409；
  GET 照得。改完任何副本檔會更新 meta treeHash，所以 `sourceChanged` 對比主程式
  會係 true（amber = 副本同 source 有差異／可能已客製化；唔再寫「主程式有更新」）。
- `/api/ai` 已加上述 endpoint 文件。

**③ UI（`index.html`＋新 `static/js/62-catalog.js`；cache-bust 62-catalog v=20261224a、61-build v=20261224h）**
- Build 卡下新增 `#projCatalogCard`「0b · Project 細節設定（WebMaster ports 副本）」：
  - 跟 `#buildBoard`／`#buildProject` 的選擇（61-build.js 經 `espwm:build-selection`
    / `espwm:build-info` events）讀 project 細節。
  - 表單：`projName`／`projBoard`（唯讀）、`projDisplay`／`projPixel`／`projWifi`、
    `projSeed`（逗號分隔）；「儲存 project.json」→ save API → reload info。
  - 細節檔：`projFileSelect`（6 個 data/config/*.json＋sdkconfig.defaults…）、
    「讀取」／「儲存檔案」＋ `projFileContent` textarea；JSON 無效 server 400。
  - 新增 project：`newProjName`、`newProjTemplate`（同一塊板的 projects）、
    `newProjDisplay/Pixel/Wifi`、`btnProjCreate`（confirm）；成功後自動 reload
    info、`#buildProject` 揀新 project、`#projName` 顯示新名、細節載入。
  - Build 進行中 server 會 409；UI 正常顯示錯誤 toast。
- 額外：`61-build.js` fillProjects 加 onchange notify；`catalogInfo` 差異字句改
  「副本同主程式 ports 有差異（可能已客製化）；按『匯入 ports』會用主程式覆蓋副本」。
  `test_frontend.py` EXPECTED 加 `62-catalog.js`。

**④ 驗證**
- pytest：**454 passed／2 skipped／2 failed**（2 failed 同 baseline 同一對舊
  `test_lvgl_studio` assertion）；新增 `test_web_catalog.py` 3 個（get/save 欄位、
  檔案 validation、create copy）＋ API edit/create/isolation/blocked-while-building 2 個；
  `test_frontend` 模組清單更新後全過。
- 真 UI（browser，`#projCatalogCard`；之後已還原）：
  - 預設 `ESP32-S3-Matrix`：`pixel:true`／`display:false`／`wifi:false`、seed 6 層、
    6 個 data/config 檔；自動讀入 `data/config/system.json`。
  - 按「儲存 project.json」→ hint「已儲存到 WebMaster 副本；再按 Build 才會影響
    firmware。」；主程式 `ports` 的 project.json 不變。
  - 填 `WebMaster-Test`、template `ESP32-S3-Matrix`、pixel=true → 成功；`#buildProject`
    自動揀新 project、`#projName`＝WebMaster-Test、catalogInfo 變「14 板／15 project，
    231 檔」＋amber 差異提示；主程式 `ports/project/S3/WebMaster-Test` 唔存在。
  - 測試後已刪 `WebMaster-Test` 並 `git checkout -- web_tools/webmaster/catalog` 還原
    （clean tree、sourceChanged 返 false）。冇改任何 firmware；冇 OTA／flash。

<a id="7-955"></a>

### 7.955 2026-12-24 WebMaster 固件頁引導流程第一版：Step 0 燒錄（預設）／建立固件＋來源／方法分流

**① 用家描述的完整流程（本輪理解）**
- 第一步揀 **燒錄**（預設）或者 **建立固件**，唔好再一版過晒所有工具。
- 燒錄：先揀 **板＋project**（用已 build 映像）**或者自己上傳 .bin**；再揀燒錄方法
  （NC4 OTA／Server ESPTOOL／Web Serial 頁面燒錄）；然後正式燒錄。
- 建立固件：同樣先揀版型；因為已用網頁自己的 ports 副本，可以 **新增版型、新增
  project**；再設定／修改內部細節（config、開唔開 wifi、IO 設定等）→ Build。
- 現時固件頁係一版過，太多工具／太趕；要分區/引導。詳細 implementation plan 寫咗喺
  `docs/superpowers/plans/2026-12-24-webmaster-guided-flow.md`。

**② 本輪已做（第一 slice；保留所有舊 id／行為）**
- 後端：`web_catalog.artifact_owner_name(board, project)`（同 ncbuild Port.output_name
  一致：default → board 名；非 default → `board__project`）；server
  `_list_build_artifacts` 由 `artifacts/*.json` sidecar 配 `.bin`，回
  `{board,project,outputName,items:[{path,name,size,builtAt,mtime,chip,sha256,git,latest}]}`，
  新→舊、cap 30。新 API `GET /api/build/artifacts?board=&project=`（board 缺→400；
  unknown→400；冇 items→[]）；已加 `/api/ai`。
- HTML（`index.html`）＋ CSS `.flow-mode-btn`：
  - `#flashModeCard`（Step 0）`#btnFlowModeFlash`（預設 active）／`#btnFlowModeBuild`；
    `#flowModeState`、`#flowModeHint`。注意：舊 mode 頁已有 `#btnFlowBuild`／
    `#btnFlowOta`（showFlowCard），所以新 flow mode 掣用 **`btnFlowMode*`** 唔撞名。
  - `#flowBuild`（初始 `hidden`）包住 buildCard＋projCatalogCard；
    `#flowFlash` 預設顯示包住燒錄 cards。
  - `#flashSourceCard`：`#flashBoard`、`#flashProject`、`#flashArtifactSelect`、
    `#btnFlashUseArtifact`、`#flashSourceState`、`#flashSourceHint`。
    原本 `1 · 揀 .bin` 改「或者：自己上傳 .bin」（`#fwUploadCard`；保留
    `#fwDrop`／`#fwPicker`／`#fwInfo`）。
  - `#flashMethodCard`（Step 2）`#btnMethodOta` 預設／`#btnMethodEsp`／`#btnMethodBrowser`；
    `#flashOtaPanel`（OTA options）、`#espCard`（`.flash-method hidden`）、
    `#browserFlashCard`（同樣 hidden／class）。label 改成不用號碼嘅 method 名。
- 新 `static/js/63-flow.js`（`FlowUI`，load 次序 61→62→63→65）：
  - `setMode`（flash 預設）toggle groups/active/aria/hints；`setMethod` toggle
    `.flash-method[data-flash-method]` 同 buttons（OTA 預設）。
  - 監聽 `espwm:build-info`（61-build 已 dispatch）→ 填 `#flashBoard`／
    `#flashProject`（同 web catalog）→ `refreshFlashArtifacts`（`/api/build/artifacts`）
    → `#flashArtifactSelect` 最新排先標「最新 · …」；冇 items hint「未搵到已 build
    嘅映像…自己上傳或去建立固件」。
  - `#btnFlashUseArtifact` → `GET /api/build/artifact?path=…` blob → File →
    `pickFirmware(file)`＋`pickEspFile(file)`（兩個 state 同步）→ source state
    「已揀映像」。
  - `#fwPicker` change／`#fwDrop` drop 加 listener → 也 `pickEspFile`＋source hint
    「已揀上傳 .bin」。
  - `65-browser-flash.js`：`const file = state.fwFile || await bfPickBin();`
    （有 source 就用，冇就照舊自己揀）。
- tests：`test_build_api.py` 新 artifact list test（default/non-default project、
  outputName mapping、latest 排先、400、empty）；`test_frontend_build.py`
  `GUIDED_FLOW_IDS` 存在／唯一 + mode default test；`test_frontend.py` EXPECTED
  加 `63-flow.js`。pytest **479 passed／2 skipped／2 failed**（同一對舊
  `test_lvgl_studio` assertion）。

**③ 真 UI 驗證（ego page；冇真 flash）**
- reload `#flash`：`flowModeState=燒錄`、`flowFlash` 可見、`flowBuild` hidden；
  `#flashSourceCard` + `#flashMethodCard` + OTA panel 見；buildCard 唔見。
- 預設 `flashBoard=ESP32-S3-Matrix`；`/api/build/artifacts` 回 7 個映像，第一
  「最新 · ESP32-S3-Matrix.bin · 1.03 MiB · 2026-12-24 14:07」；sourceHint
  「搵到 7 個映像；最新：ESP32-S3-Matrix.bin」。
- 按「用呢個映像」→ `state.fwFile` 同 `state.espFile` 都係 `ESP32-S3-Matrix.bin`
  1,084,944 B；`#fwInfo` 顯示 sha256 `e59dec04…`；`#espFileInfo` 同步；
  source state「已揀映像」；btnOta／btnEspFlash enabled。
- 上傳 dummy `upload-test.bin` via `#fwPicker` change → 兩 state 都係 4 B file；
  source state「已揀上傳 .bin」。
- `btnMethodEsp` → 只 `#espCard` 可見；`btnMethodBrowser` → 只
  `#browserFlashCard`；`btnMethodOta` → 只 `#flashOtaPanel`；state 字樣跟住變。
- `btnFlowModeBuild` → flowFlash hidden、flowBuild 顯示 buildCard＋projCatalogCard、
  `#projCatalogState=已載入（default project）`；再按 flash 返嚟。冇 JS error；
  冇做任何燒錄。

**④ 未做（下一輪）**：新增版型（board）UI／API（由 template copy board 入 web
catalog）、更細 config 表單（wifi／GPIO／tasks 等）、build 完成後自動帶去燒錄
flow 的已 build 映像、responsive／a11y pass。本輪冇改 firmware、冇 OTA／flash。

<a id="7-956"></a>

### 7.956 2026-12-24 WebMaster 建立固件 flow：新增版型（copy board＋default project）＋真 build 修好 main CMake NC_PORTS_ROOT

**① 目標（來自用家流程）**：建立固件模式可以「新增版型、新增項目」；新版型要即刻
有預設 project、可改細節、可 Build，而且只寫 web catalog 副本（主程式 ports 唔變）。

**② 後端（`web_catalog.py`＋`server.py`）**
- `create_board(template, name)`：
  - template 必須係 web catalog 現有 board；name 2–64、`BOARD_NAME_RE`、需跟
    `CHIP_NAME_PREFIX`（例 esp32s3→`ESP32-S3-`）；不可重名。
  - copy 整個 `catalog/ports/hardware/<chip>/<template>/` → 新目錄；`board.json.name`
    改新名、刪舊 `aliases`、notes 加「WebMaster 由 template 複製」。
  - 由 template board 的 default project copy → 新 board 同名 default project
    `catalog/ports/project/<chip>/<name>/`，project.json name/hardware 改新、
    `default:true`，data/config 等一齊 copy；失敗會清兩邊 dest。
  - 成功 `_refresh_catalog_meta()`；回 `{board: new record, project: name or None}`。
  - 新 `get_board(board_query)` helper；`artifact_owner_name` 之前已存在。
- 新 API `POST /api/build/catalog/board/new` body
  `{template, name, confirm:true}`；`_catalog_write_guard`（build 中→409）、
  confirm 冇→400、ValueError→400；成功 activity `build/board-new`；`/api/ai` 已加。
- **重要 bug（真 build 搵到）**：`firmware/main/CMakeLists.txt` 的 component-context
  fallback 仍用 `${CMAKE_CURRENT_LIST_DIR}/../../ports/hardware/${PORT}`（同 project），
  `_chips` glob 亦係 repo ports → 新 board 只喺 web catalog 時 CMake 話
  `hardware port not found or incomplete ... firmware/main/../../ports/hardware/S3/ESP32-S3-WebTest`。
  已改 main CMakeLists：component context 重新讀 `ENV{NC_PORTS_ROOT}`，定
  `NC_PORTS_ROOT`（env 未設＝repo ports），`PORT_DIR`／`NC_PROJECT_DIR`／
  `_chips/*.json` glob 全部用 `${NC_PORTS_ROOT}`。top-level CMakeLists 上一輪已改。

**③ UI（`index.html`＋新 `64-board.js`）**
- `flowBuild` 內 buildCard 後新增 `#newBoardCard`：
  - `#newBoardTemplate`（所有 board，預設跟 `#buildBoard`；14 個）／`#newBoardName`／
    `#btnBoardCreate`／`#newBoardState`／`#newBoardHint`。
  - 新 `static/js/64-board.js`（BoardUI；load order 63→64→65；`test_frontend.py`
    EXPECTED 加 64-board.js）：
    - 聽 `espwm:build-info` refresh template select；`newBoardHint` 顯示模板 chip＋
      前綴提示；input placeholder 自動變 `例如 ESP32-S3-MyBoard`。
    - click → confirm → POST board/new → toast／log → `BuildApi.loadInfo(true)` →
      `#buildBoard` 設新版型＋dispatch change → 自動揀 default project、62-catalog
      載入 project 細節（`#projName=新版型名`、`#projCatalogState=已載入（default project）`）。
- GUIDED_FLOW_IDS 已加 6 個 newBoard ids（總 GUIDED_FLOW_IDS 29）。

**④ 驗證**
- pytest：**488 passed／2 skipped／2 failed**（同 baseline 同一對舊
  `test_lvgl_studio` assertion）；新 test：web_catalog create_board（board 改名／無
  aliases／default project copy／主程式唔變／前綴錯／重複）＋ CMake NC_PORTS_ROOT
  static test；build_api board/new（confirm、15 板/15project、project GET、主程式
  唔變、錯名／重複 400）；frontend id 清單加新 ids。
- 真 UI（browser）：
  - build mode → `#newBoardCard` 14 templates、`#newBoardTemplate=ESP32-S3-Matrix`、
    hint 前綴提示；填 `ESP32-S3-WebTest`、confirm → `#newBoardState=已新增 …`、
    `#buildBoard=ESP32-S3-WebTest`、board options 15、project options 有
    `ESP32-S3-WebTest`、`#projName=ESP32-S3-WebTest`、`projCatalogState=已載入（default project）`、
    catalogInfo「15 板／15 project，237 檔」＋差異 amber。
  - `NC_PORTS_ROOT=catalog python tools/board.py check` → **0 個錯誤、18 warnings**（exit 0）。
  - 第一次 UI Build：job `b-1798094819432` **failed rc2 28.2 s**，log 係上面 main
    CMake `hardware port not found`；fix main CMake 後第二次 Build：
    job `b-1798094874062` **ok rc0、128.8 s、1851 行、1,084,944 B**、
    artifact `artifacts/ESP32-S3-WebTest.bin`、
    sha256 `2ac0dbdd745f5ee895dc51eccf235cd495a957affdac1301b8136daabeb730ee`；
    `artifacts/build/S3_ESP32-S3-WebTest__wsl/project_description.json` 的
    config_defaults 見 `.../web_tools/webmaster/catalog/ports/hardware/S3/ESP32-S3-WebTest/sdkconfig.defaults`；
    build log 都有 `Loading defaults file .../catalog/ports/.../ESP32-S3-WebTest/sdkconfig.defaults`。
  - 完成後：刪 `catalog/.../ESP32-S3-WebTest` board＋project dir、artifacts
    `ESP32-S3-WebTest.bin/.json`、build dir `S3_ESP32-S3-WebTest__wsl`、該兩份 log，
    `git checkout -- web_tools/webmaster/catalog` 還原 meta → 14 板／14 project／224 檔、
    sourceChanged false；server 會 restart 清 last_build 後再 reload（見 commit 前）。
  - 冇 OTA／flash。

**⑤ 下一輪**：更細 config 表單（wifi／GPIO／tasks）、build 完自動帶到燒錄 flow 的
已 build 映像、responsive／a11y。

<a id="7-957"></a>

### 7.957 2026-12-24 修復：切換燒錄 method tab 時綠色 highlight 唔跟住走

- 用家報：`#btnMethodOta`（NC4 OTA）係綠色；切去 `#btnMethodBrowser`（class 有
  `active`、aria-pressed=true）佢都仲係綠色，唔會跟住轉。
- 原因：初時 `btnMethodOta` 的綠色係靜態 `.btn.primary` class；`63-flow.js`
  `setMethod()` 只 toggle `.active`／aria-pressed，冇搬走 `.primary`；同時冇
  `.btn.active` 的 CSS。所以 OTA 永遠有 primary 綠、新 active 掣只係深色。
- 修：`setMethod()` 對每個 method button 做
  `btn.classList.toggle("active", on); btn.classList.toggle("primary", on);`
  （OTA 初時 primary 留低；一 setMethod 就由 active method 單獨持有）。
  cache-bust `63-flow.js?v=20261224b`（之前係 a，避免舊 JS cache）。
- 新增 regression test：`test_frontend_build.py::test_method_toggle_moves_primary_highlight`
  assert JS 有 toggle active＋primary。
- 真 browser 驗（reload）：initial `btnMethodOta` cls=`btn sm primary active`、
  color `rgb(47, 224, 168)`；click browser 後（等 500ms transition）→
  browser cls=`btn sm active primary`／green，OTA & ESP 都 `btn sm`／
  color `rgb(228, 232, 239)`／bg `rgb(27, 31, 38)`；click esp 亦一樣只 esp 綠；
  click ota 回 OTA 綠。aria-pressed 同步正確。pytest（frontend）81 passed；
  full pytest 489 passed／2 skipped／2 failed（同 baseline 同一對舊 lvgl assertion）。

<a id="7-958"></a>

### 7.958 2026-12-24 已 build 映像位置＋燒錄來源只列 WebMaster build（CLI build 唔列；artifacts 不進 git）

**用家問／建議**：「已 build 嘅映像你是放在哪裏的，我建議用網頁建立的才放進去，不要指令的也放進去，
並且也不會上傳 git」。

**答：映像位置**
- Repo 根 `artifacts/`：
  - 最新 `artifacts/<outputName>.bin`（default project → board 名；非 default →
    `<board>__<project>`）；
  - 舊 archive `artifacts/<outputName>_<timestamp>.bin`；
  - 每個 `.bin` 有同名 `.json` sidecar（board／file／size／sha256／built_at／git／chip…
    `origin=webmaster` 係新加 mark，見下）；
  - build 中間檔 `artifacts/build/`、log `artifacts/logs/`。
- 全部 gitignored：`.gitignore` 第 32 行 `artifacts/`；`git ls-files artifacts` = **0 個**；
  commit 冇任何映像／sidecar／log。

**改動**
- Server `_finalize_build`：成功（`returncode == 0` 且 `_find_artifact` 搵到 artifact）之後
  叫 `_mark_webmaster_artifact(result["artifact"], prep, x_actor)` → 讀同路徑 `.json`
  sidecar，加 `origin:"webmaster"` 同 `webmaster:{actor, board, project, backend,
  backendLabel, tests, fresh, marked_at}`，atomic（tmp→os.replace）寫返 sidecar。
  sync `POST /api/build` 同背景 `POST /api/build/start` 都會經 `_finalize_build`，兩者都 mark。
  呢啲改動只寫 `artifacts/`（ignored）；唔掂 ports、唔 commit。
- `_list_build_artifacts`：加 filter `meta.get("origin") == "webmaster"` →
  `GET /api/build/artifacts` 只列經 WebMaster（UI／API）成功 build 嘅映像；
  CLI `python make.py build` 寫的 sidecar 冇 origin → 唔會出現（即使有 `.bin`）。
  舊 artifacts（改動前 build，全部冇 marker）都唔會列 → 清單暫時空；rebuild 一次
  via WebMaster 就會出現新嘅一個，舊歷史檔唔會補 mark。
- UI：label 改「已 build 嘅映像（只列 WebMaster build）」；空清單 hint 改
  「未搵到 WebMaster build 過嘅映像 — 可以用下面自己上傳 .bin，或者去『建立固件』。」；
  found hint「搵到 N 個 WebMaster 映像；最新：…」；cache-bust `63-flow.js?v=20261224c`。
- tests：`test_build_api.py` success build 加 assert sidecar origin=webmaster +
  webmaster board/project/backend；artifact list test 加 CLI sidecar（冇 origin）assert
  唔出現；新 `test_webmaster_build_enters_artifact_list_cli_build_does_not`。

**驗證**
- pytest：**490 passed／2 skipped／2 failed**（同 baseline 同一對舊
  `test_lvgl_studio` assertion）。
- restart server 之後：`/api/build/artifacts?board=ESP32-S3-Matrix` = **0 items**；
  reload UI（63-flow?v=20261224c）見 label 新字、select「（未有已 build 映像）」、
  hint 新字。
- 經 UI 一次真 Build（build mode、ESP32-S3-Matrix、auto→WSL）：ok rc0 **65.4 s**、
  1,084,944 B、artifact `artifacts/ESP32-S3-Matrix.bin`；sidecar 讀到
  `origin=webmaster`、`webmaster.actor=ui`、`webmaster.board=ESP32-S3-Matrix`、
  `webmaster.backend=wsl:Ubuntu`；切返燒錄 flow → 清單 **1 item**
  「最新 · ESP32-S3-Matrix.bin · 1.03 MiB · 2026-12-24 15:19」；
  舊 7 個（改動前）Matrix artifacts 冇 origin，全部唔出現。
- `git status` 乾淨（artifacts 全部 ignored）；冇 OTA／flash。

<a id="7-959"></a>

### 7.959 2026-12-24 減少同主程式交集：WebMaster 自己嘅 build 映像庫（唔再改主程式 sidecar）

**用家方向**：「唔太希望同主程式有過多交集，兩者係相互獨立嘅。」上半場把
`origin=webmaster` 寫入主程式 artifacts sidecar 太交疊；改為 WebMaster 完全自己
一個 build 映像庫。

**改動：兩個輸出目錄徹底分開**
- `tools/ncbuild/env.py`：`artifacts_dir(cfg)` 加 `NC_ARTIFACTS_DIR` env override；
  `build_root(cfg)` 加 `NC_BUILD_ROOT` env override（未設＝舊 cfg／default，CLI 不變）。
- Server 新 `_web_builds_dir()` = `REPO_ROOT/web_tools/webmaster/builds`；
  `_prepare_build` local branch 設 `NC_ARTIFACTS_DIR=<builds>`、
  `NC_BUILD_ROOT=<builds>/build`，並 mkdir；`_wsl_build_cmd` 的 env line 亦帶
  `NC_ARTIFACTS_DIR`／`NC_BUILD_ROOT`（WSL POSIX path）。
- 所以經 WebMaster build 嘅 `.bin`／`.json` sidecar／logs／CMake build dir 全部喺
  `web_tools/webmaster/builds/`；**主程式 `artifacts/` 完全唔會被寫或改**。
  `.gitignore` 加 `web_tools/webmaster/builds/`（line 56）→ 永遠唔 commit。
- **移除**上輪 `_mark_webmaster_artifact`／`origin` sidecar marker／list filter：
  而家 `_list_build_artifacts` **只掃 `_web_builds_dir()`**，唔再靠 sidecar metadata；
  CLI `make.py build` 寫主程式 `artifacts/` 自然唔會被掃到 → 唔會出現喺燒錄清單。
  之前寫入 `artifacts/ESP32-S3-Matrix.json` 的 origin／webmaster key 已用 script 清走
  （artifacts ignored）；主程式 sidecar 回歸原狀。
- `_safe_artifact_path` 准 `repo/artifacts` 或 `web_tools/webmaster/builds` 內 `.bin`
  （舊 endpoint 照 work；新 path 都 work；仍然擋 traversal）。
- UI：source intro 加「存喺 web_tools/webmaster/builds/，唔入 git」；label／hint 不變；
  63-flow 仍 v=c。
- tests：fake_repo 的 WebMaster builds 改去 fake root 的 `web_tools/webmaster/builds`；
  artifact list test 加一顆主程式 `artifacts/` CLI 影像 assert 唔列；成功 build test
  加 NC_ARTIFACTS_DIR／NC_BUILD_ROOT env assert；WSL script test 加兩個 env；
  `test_web_catalog.py` 加 ncbuild env static test。

**驗證**
- pytest **491 passed／2 skipped／2 failed**（同一對舊 `test_lvgl_studio` assertion）。
- restart 後 `/api/build/artifacts` 0 items、build dir 未存在；reload UI 見新 intro。
- 真 UI Build（auto→WSL）`job=b-1798097214518` **ok rc0、116.1 s、1851 行、
  1,084,944 B**（新 build dir 係第一次，所以耐啲）→
  artifact `web_tools/webmaster/builds/ESP32-S3-Matrix.bin`；
  `web_tools/webmaster/builds/` 有 `build/`、`logs/`、`ESP32-S3-Matrix/`（flash 分區）
  ＋ bin + json；新 sidecar **冇 origin key**；主程式 `artifacts/ESP32-S3-Matrix.bin`
  仍係 15:19 舊檔、冇被動；`git check-ignore` 顯示 builds/ 被 .gitignore 第 56 行 ignore。
- `/api/build/artifacts` items=1、path=`web_tools/webmaster/builds/ESP32-S3-Matrix.bin`；
  `/api/build/artifact?path=web_tools/...` HTTP 200（1,084,944 B）；UI 清單 1 item
  「最新 · ESP32-S3-Matrix.bin · 1.03 MiB · 2026-12-24 15:28」；按「用呢個映像」→
  `state.fwFile`／`state.espFile` 都係 `ESP32-S3-Matrix.bin`；冇 OTA／flash。
- 現時兩個目錄：主程式 CLI `artifacts/`（舊，ignored）；WebMaster
  `web_tools/webmaster/builds/`（新，ignored）。互不重疊。

<a id="7-960"></a>

### 7.960 2026-12-24 查 API：引導流程係咪全部可以用 API 控制？→ 補齊 /api/ai 文件、guided_flow＋API-only 實測

**用家問**：「查 API 係咪全部都做好，即係可以透過佢來控制，對吧？」

**審核**：`/api/ai` 原本 43 entries，新流程的核心 endpoint 大部分已有
（build／catalog／project／board／artifacts／firmware／flash esptool），但：
- 冇 port 管理 endpoints（`/api/ports`、`/api/connect`、`/api/disconnect`、
  `/api/port/state`、`/api/port/release`、`/api/port/reclaim`）；
- `/api/build/artifact` 例子仍寫舊 path `artifacts/ESP32-S3-Matrix.bin`（而家 WebMaster
  build 係 `web_tools/webmaster/builds/ESP32-S3-Matrix.bin`）；
- 冇一個「引導流程操作次序」mapping 俾 AI 跟。

**改動（server `api_ai`＋info）**
- `/api/ai` endpoints 加 6 個 port 管理 entries → 總數 **49**；artifact 例子改新
  web builds path。
- `/api/ai` 新增 `guided_flow`：`flash{sources,ota,esptool,web_serial}`、
  `build{info,start,poll,catalog,catalog_sync,project,project_save,project_new,
  project_file_get,project_file_save,board_new}`、`ui_only[Step 0 choice, method tab,
  browser Web Serial flash]`、`note` 講明 UI state 只係前端、AI 用 OTA／esptool。
- `/api/build/info` data 加 `webBuildsDir: "web_tools/webmaster/builds"`。
- tests：`test_ai_documents_guided_flow_and_connection_apis`（assert 49 條中有
  ports／connect／disconnect／port state／build start/job／artifacts／board new／
  flash esptool／firmware、guided_flow keys、webBuildsDir）。pytest **492 passed／
  2 skipped／2 failed**（同一對舊 lvgl assertion）。

**API-only 實測（唔經 UI click，X-Actor: ai）**
- `POST /api/build/start` body `{board:"ESP32-S3-Matrix",backend:"auto"}` →
  **HTTP 202** job `b-1798098010586`（running=true）。
- poll `GET /api/build/job?since=0` → **ok rc0、99.8 s、265 行、1,084,944 B**、
  artifact `web_tools/webmaster/builds/ESP32-S3-Matrix.bin`。
- `GET /api/build/artifacts?board=ESP32-S3-Matrix` → 2 items（最新＋歷史；WebMaster
  builds 自己 archive）；`GET /api/build/artifact?path=web_tools/webmaster/builds/…`
  HTTP 200／1,084,944 B（上輪已驗，new path）。
- 之後冇真 flash；endpoint `POST /api/firmware` 同 `POST /api/flash/esptool` 在文件中已
  list，但呢輪只確認 route／docs，冇發射寫入裝置。
- 註：之前另一個 job（`b-1798097629441`, board ESP32-S3-Control-Panel-F）完成後
  先輪到呢個：ok、370.5 s、2,482,304 B、artifact
  `web_tools/webmaster/builds/ESP32-S3-Control-Panel-F.bin` — 睇落係 UI／其他流程
  build，亦成功寫入同一 web builds dir。
- **唔經 API／UI-only**：Step 0 揀「燒錄／建立固件」、method tab active state
  （純 client JS）、browser Web Serial（Chrome／Edge Web Serial API 只有 browser 有）。
  AI 燒錄要用 OTA 或 server esptool。其他 subsystem（LVGL／drive／test／env）嘅
  routes 仍唔在 `/api/ai`，唔屬今次引導流程。

<a id="7-961"></a>

### 7.961 2026-12-24 環境頁加 WebMaster server「重啟／停止」按鈕（唔使去 terminal）

**用家**：大部分功能唔係核心開發時需要；「重啟／停止 WebMaster server，你直接在頁面
當中建立呢個按鈕」——URL `#env`。

**實作**
- `run.py`：由 `uvicorn.run(...)` 改為 `uvicorn.Server(uvicorn.Config(...))`，
  存 `app.state.uvicorn_server`、`app.state.server_host`、`app.state.server_port`；
  `uv_server.run()`。兩個 endpoint 之後可以 set `should_exit=True` 做 graceful shutdown。
- 新 `server_ctl.py`：
  - `restart_command()`：用原本 `sys.argv`（run.py＋原本 flags）＋強制 `--no-open`。
  - `spawn_restart_helper(pid, host, port, cmd, cwd)`：detached helper 子進程（Windows
    `DETACHED_PROCESS|CREATE_NEW_PROCESS_GROUP|CREATE_NO_WINDOW`，POSIX
    `start_new_session`），環境變量 `ESPWM_SERVER_CTL` 傳 JSON。
  - helper 等舊 PID 死＋port 放返（`OpenProcess` 查 PID；socket connect 查 port；
    最多 45s）→ 再 detached 開 run.py（log 去 `%TEMP%/esp-webmaster-server.log`）。
  - Stop 唔要 helper：endpoint 直接等 0.35s 後 set `uvicorn_server.should_exit=True`。
- `server.py` 新 endpoints（先 confirm）：
  - `POST /api/server/restart {confirm:true}` → check guards → spawn helper →
    response `{restarting:true, host, port, helperPid}` → 0.35s 後 should_exit。
  - `POST /api/server/stop {confirm:true}` → response `{stopping:true}` → 0.35s 後
    should_exit。
  - guard：`state.build_job.running` 或 `env.INSTALLER.running` → 409；
    `app.state.uvicorn_server` 唔存在（TestClient／非 run.py）→ 409；冇 confirm → 400。
  - `/api/ai` endpoints 加兩個 server control entries（現在 51）。
- `index.html` `#env` 最底新增 `#serverCtlCard`：`#btnServerRestart`「↻ 重啟 server」、
  `#btnServerStop`「■ 停止 server」、`#serverCtlState`、`#serverCtlHint`；
  `90-env.js`（cache-bust v=20261224d）加 `serverRestart()`／`serverStop()`：
  confirm → POST → 重啟時每 1.2s fetch `/api/info`（90s timeout）等 server 返 →
  `location.reload()`；停止成功 → state「已停止」、兩掣 disabled、hint 講要 run.py。
- tests：新 `tests/test_server_ctl.py`（7 tests）。

**驗證**
- pytest：**499 passed／2 skipped／2 failed**（同一對舊 lvgl assertion）。
- 真 browser `#env`：見到「WebMaster server 控制」卡（state 運行中）。
  - 舊 listener PID 6008 → click 重啟（confirm override）→ 觀察到 server 短暫 down →
    listener 新 PID **13924**；page 自動 reload 返 `#env`、connected=true、state 運行中。
  - click 停止 → 0.5s 內 listener 消失、`/api/info` unreachable；DOM state「已停止」、
    hint「WebMaster server 已停止…要再開請執行 run.py」、btn restarts/stop disabled。
  - 手動 `Start-Process` run.py 再開 → 新 listener **20452**；reload `#env` →
    connected=true、state 運行中。
  - screenshot：`artifacts/webmaster-server-control.png`（gitignored）。
- 目前 server 係手動 run.py 起返嘅 listener 20452（最新 code）；page 留在 `#env`。

<a id="7-962"></a>

### 7.962 2026-12-24 CP-F JPEG 解碼量測：官方 esp_new_jpeg 1.0.2（--tests）

**用家**：「建立幾張垃圾圖片，讓他解碼；官方出了新的解碼器是非常快的，不要用傳統
網上舊的那個 nanojpeg 什麼的。」今次只量 decoder，未接 LVGL／display／SPI。

**新增（lab 嘢；release 唔會見）**
- [`modules/lab/components/jpeg_bench/`](../../../modules/lab/components/jpeg_bench/nc_jpeg_bench.c)：
  `idf_component.yml` 拉 `espressif/esp_new_jpeg@1.0.2`；`nc_jpeg_bench.c` 註冊
  **`0xF090 JPEGBENCH` → `0xF091`**。掃 `/data/jpeg_bench/*.jpg`；
  payload `[reps:u16 LE]`（預設 5、1..64）。每張圖每次 fresh decoder handle
  （open → parse header → process → close），**只計 `jpeg_dec_process`**；
  輸出 `RGB565_LE`；每次 output 比 FNV-1a（`stable`），JSON 回報
  `w/h/in/out/n/min/med/avg/fps/chk/stable`。
- [`modules/lab/data/jpeg_bench/`](../../../modules/lab/data/jpeg_bench/)：5 張 PIL
  生成 baseline JPEG（4:2:0、q80、fixed seed）＋ `manifest.json`＋
  `result-cp-f-20261224.json`：160×120 bars／320×240 gradient／320×240 shapes／
  320×240 noise／640×480 noise。
- [`tools/bench/jpeg_bench.py`](../../../tools/bench/jpeg_bench.py)：送 0xF090＋等
  0xF091，print 表。
- `modules/lab/components/test_action/nc_test_action.c`：`0xF089 NCETEST` 嗰段用
  `#if CONFIG_NETCORE_PIXEL` 包住（k_actions 亦然）—— CP-F display-only 的
  `--tests` 之前 compile 唔過（`nc_px_cat_head_t` 等類型不存在），今次一齊修。

**建置／上板**
- `IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-Control-Panel-F --tests --tests-ids 0 --no-doctor`
  → rc=0（34 s）、image **2,561,536 B (0x271600)**、sha256 `a05ef4ec…170cd0`、
  `fw=v0.1.0-42-gada8ff2c-dirty`、`app=35df3a02`、idf **v6.1.1**（macOS）。
- USB CDC OTA（`--addr 0x9830`、port `/dev/cu.usbmodem68EE8F4198301`）：BEGIN 3.1 s、
  WRITE 11.2 s（223.2 KB/s）、END 驗證通過。boot 後 `rst=3`、`heap=46,607`。
- 圖片經 `tools/nc4_file.py claim`（file_mode=1）上 `/jpeg_bench/`；跑
  `tools/bench/jpeg_bench.py … --addr 0x9830 --reps 10`。
- `bash tools/hosttest/run_all.sh` → **48/48 OK**。

**實測（ESP32-S3 240 MHz，RGB565_LE，rotate 0，reps=10，只計 jpeg_dec_process）**

| 圖 | 尺寸 | JPEG B | out B | min µs | med µs | avg µs | fps (med) |
|---|---:|---:|---:|---:|---:|---:|---:|
| junk_bars_160x120.jpg | 160×120 | 3,087 | 38,400 | 2,476 | 2,482 | 2,522 | 402.9 |
| junk_gradient_320x240.jpg | 320×240 | 4,245 | 153,600 | 8,900 | 8,914 | 8,973 | 112.2 |
| junk_shapes_320x240.jpg | 320×240 | 16,999 | 153,600 | 13,697 | 13,705 | 13,739 | 73.0 |
| junk_noise_320x240.jpg | 320×240 | 51,990 | 153,600 | 33,418 | 33,424 | 33,452 | 29.9 |
| junk_noise_640x480.jpg | 640×480 | 205,658 | 614,400 | 134,343 | 134,390 | 134,435 | 7.4 |

- 五次 `chk` 全部 n=10 一樣（`stable=1`；各圖 chk 見 result json）。
- 對照官方 README（S3@240、320×240 4:2:0、q60）：**66.28 fps／≈15 ms**。
  我哋 gradient 112 fps、shapes 73 fps、noise 29.9 fps —— **decoder 時間隨「圖
  內容熵」差距好大**；噪聲圖是 stress 最壞情況，唔可以拿單一圖做「player fps」。
- 未包：LVGL draw、display stage／lcd_out／SPI 送出；亦未量 block（streaming）
  decoder。MAX 640×480 噪聲解碼用 output buffer 614,400 B（PSRAM 足夠）。

<a id="7-963"></a>

### 7.963 2026-12-24 100% 雪花 stress：esp_new_jpeg vs esp_jpeg vs libjpeg-turbo

**用家**：「希望是 100% 的雪花圖，這樣才是真正的壓力測試，順便把其他解碼器也對比一下。」

**新圖（全部固定 seed、baseline、整張 100% random；`modules/lab/data/jpeg_bench/`）**

| 圖 | 尺寸 | B | 內容 |
|---|---:|---:|---|
| snow_160x120_q80_420.jpg | 160×120 | 13,613 | random RGB, q80, 4:2:0 |
| snow_320x240_q80_420.jpg | 320×240 | 51,884 | 同上 |
| snow_640x480_q80_420.jpg | 640×480 | 205,689 | 同上 |
| snow_320x240_q100_444.jpg | 320×240 | 316,195 | **q100 4:4:4**（最大 entropy，最壞） |
| snow_gray_320x240_q100_444.jpg | 320×240 | 121,304 | 灰度 random, q100 4:4:4 |

**三個 decoder（同一個 0xF090，payload 加 `[decoder:u8]`）**

- `0` = **esp_new_jpeg 1.0.2**：tot = open＋parse＋process＋close；core = `jpeg_dec_process`。
- `1` = **esp_jpeg 1.3.2**（TJpgDec；S3 的 `CONFIG_JD_USE_ROM=1` → ROM 版）：tot = core = `esp_jpeg_decode`。
- `2` = **libjpeg-turbo 3.2.0~1**：`JCS_RGB565`、`CONFIG_LIBJPEG_TURBO_ALLOC_PREFER_SPIRAM=1`；
  tot = create→read_header→decode→destroy；core = `jpeg_start_decompress`→`finish`。

`tools/bench/jpeg_bench.py` 加 `--decoder new|esp_jpeg|libjpeg`。三個都輸出 RGB565_LE。
（`esp_jpeg` 對灰度 4:4:4 圖回 `ERR -1`。）

**實測（CP-F、fw v0.1.0-43-g92aebddf-dirty／app 7b2b28a4、idf v6.1.1、reps=3、med µs／fps）**

| 雪花圖 | esp_new_jpeg | esp_jpeg (ROM TJpgDec) | libjpeg-turbo |
|---|---:|---:|---:|
| 160×120 q80 420 | **8,511 µs／117.5** | 32,817／30.5 | 18,860／53.0 |
| 320×240 q80 420 | **33,668／29.7** | 127,628／7.8 | 70,854／14.1 |
| 320×240 q100 444 | **96,551／10.4** | 447,392／2.2 | 133,577／7.5 |
| 640×480 q80 420 | **134,674／7.4** | 510,623／2.0 | 282,075／3.5 |
| 320×240 gray q100 444 | **36,248／27.6** | ERR | 46,978／21.3 |

- esp_new_jpeg 最快：比 esp_jpeg 快 **3.8–4.6×**（灰度無得比），比 libjpeg-turbo 快
  **1.3–2.2×**。
- **100% 雪花真係好重**：320×240 q80 420 都得 29.7 fps；q100 4:4:4 得 10.4 fps。
  之前 mixed-content gradient／shapes 112／73 fps 唔可以用嚟當 worst case。
- 第一次跑 esp_jpeg 時，q100 444 單次 decode >5 s，decode0 的 task WDT 5 s 無得
  reset → rst=6 重開。修正：benchmark 期間 `esp_task_wdt_delete(NULL)` 退訂、
  loop 完 `esp_task_wdt_add(NULL)` 訂返（只係 lab；新 decoder 本身 <100 ms）。
- build：`--tests --tests-ids 0`，image **2,709,472 B**、sha256 `a9754ec3…ed97`；
  OTA 12.4 s（214.2 KB/s）。圖片上 `/data/jpeg_bench/`（舊 junk_* 已唔上）。
- 結果 JSON：`result-snow-new-20261224.json`／`result-snow-esp_jpeg-20261224.json`／
  `result-snow-libjpeg-20261224.json`（各 reps=3；n=3 checksum stable）。

<a id="7-964"></a>

### 7.964 2026-12-24 SD 卡 raw 直出（跳過 decode）：320×240 RGB565_BE

**用家**：「你有 SD 卡的試吓 SD 卡直出，因為讀取速度很快這個也可以看看，試試跳過解碼。」

**做法**
- 新 raw 資料：`modules/lab/data/jpeg_bench/raw_snow_320x240_rgb565be.bin`
  （4 frames × 153,600 B，全部 random RGB565_BE；`*.json` 記 metadata）＋
  `tools/bench/rawsd_bench.py`。
- `0xF094 RAWSDBENCH`（payload `[frames:u16]`，回覆同 JPEGBENCH 共用 0xF091）：
  - read-only 先量 `fseek→fread` 一個 153,600 B frame；
  - 之後 `nc_task_enable("lvgl_task",false)`＋200 ms → `nc_task_stop("render_task",2000)`
    （確保只有一個 panel writer）→ 逐 frame `fread → nc_tft_submit(RGB565_BE)` →
    `nc_task_start("render_task")`＋`nc_task_enable("lvgl_task",true)` 還原。
  - 第一次冇 `/sd` 檔會由 `/data/raw_snow_320x240_rgb565be.bin` copy（NC4 FILE 上載去
    `/data`；NC4 FILE 唔可以寫 `/sd`）。
- `nc_tft_submit` 就係 display-only 的 `nc_display_backend_step` 背後同一個 TFT API；
  今次**完全冇 decode、冇 LVGL draw**。完結後畫面係最後一張 raw；叫 `reboot` 恢復
  UI（實測 `draws=22`、`page=home`）。

**實測（CP-F, fw v0.1.0-44-g417b9f72-dirty／app cc999ea4, idf v6.1.1, frames=20）**

| 階段 | median | 換算 |
|---|---:|---:|
| SD FAT `fread` only（153,600 B/frame） | 19,800 µs | 50.5 fps／7.76 MB/s |
| `nc_tft_submit` only（RGB565_BE 全頁） | 17,991 µs | 55.6 fps |
| 順序 fread→submit | 37,657 µs | **26.6 fps** |

- draws 65→85（+20）、fail 0→0、restored=1。
- 26.6 fps < 30：**單 buffer 順序** read 完才 submit，係 serial 加起來。若 double buffer
  把下一張 fread 同上一張 submit 重疊，理論上限 ≈ min(50.5, 55.6)≈50 fps；今次未實作
  overlap，唔好當已驗證。
- read-only 7.76 MB/s 低過之前 `sd_bench` 乾淨 File 64KB chunk 的 14.3 MB/s；
  未歸因（檔案／cluster／VFS fread 路徑）。呢個係目前 50.5 fps ceiling 的主因。
- build：`--tests --tests-ids 0`，image **2,712,448 B**、sha256 `591f2c8b…6918`；
  OTA CDC。測完 reboot，UI 正常。

<a id="7-965"></a>

### 7.965 2026-12-24 PSRAM 多 buffer 重疊：SD raw 直出 26.6 → 47.9 fps

**用家**：「你大把 PSRAM 有冇好好嘅運用？」

**實作：`0xF096 RAWSDPIPE`**（payload `[frames:u16][nbuf:u8]`、nbuf 2..8，預設 4）
- `nbuf × 153,600 B` 全部 `heap_caps_malloc(..., MALLOC_CAP_SPIRAM)`。
- 同一流程，但今次真係兩條 context：
  - **reader task**（core1、stack 4096、prio 5）：free queue 拎 slot → `fread`
    （`/sd/raw_snow_320x240_rgb565be.bin`）→ ready queue；
  - **decode0 handler**（core0）：ready queue 拎 slot → `nc_tft_submit(RGB565_BE)`
    → free queue。仍然先停 `lvgl_task` + `render_task`（唯一 TFT writer）；完再開返。
- 全程 read 同 submit 係兩個 task，並行等各自嘅 DMA。

**實測（CP-F、fw v0.1.0-45-g8f186b60-dirty／app 0889fec6、idf v6.1.1、frames=20）**

| nbuf | PSRAM | read med | submit med | total → fps |
|---:|---:|---:|---:|---:|
| 2 | 307 KB | 20,031 µs | 19,114 µs | 419,110 µs → **47.7 fps** |
| 4 | 614 KB | 20,066 µs | 19,024 µs | 420,113 µs → **47.6 fps** |
| 8 | 1,229 KB | 20,139 µs | 19,053 µs | 420,133 µs → **47.6 fps** |

- 40-frame 版：total 835,248 µs → **47.9 fps**（read_med 20,123、sub_med 19,251µs；
  read_err=0、got=40）。
- 之前單 buffer 順序 = 26.6 fps → 而家 ≈ `max(read, submit)` 的 48 fps，
  同理論 50fps 差 ~4%（task/queue overhead＋兩個 DMA 爭 PSRAM）。
- nbuf 加到 8 冇再快：**read 係 limit**（20.1ms > submit 19.0ms）；2 個 buffer 已足夠。
  開機 free PSRAM ≈ 7.44 MB，4 buffer 只 0.61 MB（8%）。
- 完咗照舊 `reboot` 回 UI（`draws=22`、`page=home`）。build 2,715,136 B、sha
  `f473c329…d911`。
- helper：`tools/bench/rawsd_bench.py --pipe --nbuf 4 --frames 20`；
  結果：`result-rawsd-pipe-20261224.json`。

<a id="7-966"></a>

### 7.966 2026-12-24 player 媒體庫第一刀：nc_media（raw／JPEG seq／MJPEG AVI）＋ 0xF098 MEDIASCAN

**用家方向**：一個媒體目錄同時掃 `/sd/media` 同 Flash `/data/media`；格式＝純 raw、
排序 `.jpg` sequence、MJPEG AVI；之後 player 分 LV UI 模式同 fullscreen 模式。

**新增 `firmware/components/sw/player/`（純 C，host test 可 compile）**
- `nc_media_scan_roots()`：多 root 掃描（遞歸 depth 4）→ `uri`
  `media://sd/…`（source 0）／`media://flash/…`（source 1）。
- AVI：RIFF `hdrl` 讀 `strh`（fccType=vids、fccHandler=MJPG、dwScale/dwRate、dwLength）
  ＋`strf`（w/h）；線性掃 `movi` 的 `00dc`；只接受 MJPEG（其他 handler 回 fail）；
  `idx1` 未用、OpenDML AVIX 未支援。`nc_media_avi_next()` 回 JPEG，會驗 FFD8。
- JPEG sequence：folder 內排序 `.jpg`／`.jpeg` count，第一個 JPEG 讀 SOF w/h；
  fps＝`manifest.json` 或 `fps.json` 的 `fps`，冇就 10。單張 `.jpg` 唔當 scenario（skip）。
- raw：`.raw`＋`.raw.json` sidecar（w/h/fps/frames）；少過一 frame 唔收。
- `tools/hosttest/media_test`：新 host test（fixtures 160×120/4 frame MJPEG AVI、32×24 3 張 jpg、
  8×4 raw）：scan→3 entries（source／uri／kind／w／h／fps／frames）、AVI 4 frames
  FF D8…FF D9、JPEG SOF。**media_test ALL PASS**；`run_all.sh` 加入後共 49 支全過。
- `firmware/CMakeLists.txt`：display block 加入 components/sw/player（唔想影響 pixel-only build）。
- `0xF098 MEDIASCAN`（lab）：掃 `/sd/media`＋`/data/media` 回 JSON。上 `clip.avi`、
  `seq/001…003.jpg`＋manifest、`thing.raw`＋json 去 `/data/media`（NC4 FILE；要先 claim）；
  真機回 `n=3 skipped=0`：
  `media://flash/clip.avi` mjpeg_avi 160×120 fps10 frames4；
  `media://flash/seq` jpeg_seq 32×24 fps12 frames3；
  `media://flash/thing.raw` raw_rgb565 8×4 fps12 frames1。
  （SD 的 `/sd/media` 未實際寫過——host test 已覆盖 source 0 URI。）
- Build CP-F `--tests --tests-ids 0`：2,719,328 B、sha256 `64a91740…4bcb48`、
  fw v0.1.0-46-gd53cbc57-dirty／app 5004e04f、idf v6.1.1。

<a id="7-967"></a>

### 7.967 2026-12-24 player_task v0 功能驗證：fullscreen 播 raw／JPEG seq／MJPEG AVI

**新 component `firmware/components/tasks/player_task/`**
- `nc_player_play_uri(uri, mode)`：由媒體庫 URI 開 playback job（queue）；現階段只
  `NC_PLAYER_MODE_FULLSCREEN`，`UI` 模式回 `ESP_ERR_NOT_SUPPORTED`。
- fullscreen 流程：scan media → 找 entry → PSRAM frame/JPEG buffer →
  `nc_task_enable("lvgl_task",false)` → 等 200ms → `nc_task_stop("render_task",2000)`
  → 逐 frame：raw fread／JPEG seq（排序 folder）／AVI `nc_media_avi_next` →
  `esp_new_jpeg` RGB565_BE → `nc_tft_submit` → 按 fps pacing →
  `nc_task_start("render_task")` → `nc_task_enable("lvgl_task",true)` →
  `nc_ui_request_reload()` 重繪 UI。
- `0xF099 PPLAY`（payload=URI）＋ `0xF09A PSTOP`＋ `0xF09B PSTATUS`（全都共用 0xF091）。
- tasks.json：14 個 default project 都加 `player_task`；CP-F **level 4**（已跑），其他 -2；
  `firmware/CMakeLists.txt` 的 `NC_TASK_COMPONENT_NAMES` 加入 `player_task`。
  component 自己 `idf_component.yml` 拉 `espressif/esp_new_jpeg 1.0.2`。

**真機循序（CP-F、所有 fixture 上 `/data/media`、NC4 FILE claim）**
- `media://flash/clip.avi`：PSTATUS → `busy:0, err:0, done:4, total:4, w:160,h:120`
- `media://flash/seq`：`done:3, total:3, 32×24`（fps 12）
- `media://flash/thing.raw`：`done:1, total:1, 8×4`
- 三個播完 `status display` 都見 `page:"home"` → `nc_ui_request_reload()` 有重繪返 UI。

**debug：第一次 PPLAY 即 reboot（rst=4 panic）**
- 第一次 build heap after boot 只 16,267（MEDIASCAN 有一個 15KB static list）；player_loop
  stack=4096。
- 改：MEDIASCAN list 改 heap PSRAM malloc/free（heap → 29,847 after boot）；
  player_loop stack 4096 → 6144（status rt hwm 4248 after boot）。之後三格式通。
  （推斷係 stack overflow；改完後 heap 仲充足，play 後 heap 47,179。）
- build `--tests --tests-ids 0`：2,723,568 B、sha256 `cbe1e2ae…f66d`、
  fw v0.1.0-47-g556aed9a-dirty／app 3ea31f22、idf v6.1.1。

**未做**：UI 模式（LVGL 下共存／媒體清單 UI）、正式 display source queue／仲裁、
player task 嘅 UI 選片。fullscreen 現時用 stop render_task 嘅借用 writer 方法（功能驗證）。

<a id="7-968"></a>

### 7.968 2026-12-24 LV UI 選片：player.media provider＋媒體頁＋UI confirm 播放

- `nc_ui_data.c` 新 items provider **`player.media`**：lazy cache （heap PSRAM）掃
  `/sd/media`＋`/data/media`（用 `nc_media_scan_roots`）；`items_get()` 嘅 id＝index（唔用 URI，
  因為 UI_ITEM_STR_MAX=24）；title=filename、desc=`AVI/JPG/RAW w×h`。
- 新 actions：**`player.play`**（arg=index；weak call `nc_player_play_uri(uri, FULLSCREEN)`）
  ＋ **`player.media_rescan`**（清 cache → scan → reload）。
- 新頁 **`pages/media.json`**：`list items:player.media`（row_h 40、show_desc、flat）＋
  「掃描」／「返回」；`home.json` menu 加 `row_media`（play icon，y 314）；
  `project.json` pages + `actions.json` / `bindings.json` 新 key；UI baseline 更新。
  `ui_spec.py check` → **9 pages, 0 errors**。
- 測試（用 UI 官方 dev 熱切頁）：寫 `/data/ui/start`=`media` → status display
  `page:media, nav:5, widgets:3, errors:0, focus:0`；寫 `/data/ui/action`=`ui.confirm`
  → 觸發 list 第一行 → `PSTATUS {busy:0, err:0, done:4, total:4, w:160,h:120,
  uri:media://flash/clip.avi}` → 播完全 screen 返回 `page:media`。
- **debug**：第一次載 media 頁 WDT reboot (`rst=7`)：lvgl_loop stack 6144 開機 hwm 只剩 844，
  scan 遞歸＋`probe_path` 1024B buffer 爆棧。改：
  lvgl_loop stack **8192**（media 頁後 hwm 1868）、`scan_one` entry 改 heap、
  sidecar buffer 1024→512。再試 OK，無再 reset。
- 完係清理 `/data/ui/start`、`/data/ui/action` → reboot → `page:home, widgets:11, errors:0`。
- build 2,729,824 B、sha256 `ac238a18…800c`、fw v0.1.0-48-g09c92fd5-dirty／app 79dd682f。
- **未有**：真正 LVGL 內 video preview／display source queue；呢個「LV UI 模式」係 UI 媒體
  清單選片 → 全屏（fullscreen）播放。

<a id="7-969"></a>

### 7.969 2026-12-24 SD 320×240 全屏驗證：SD＋Flash 同時掃、AppleDouble 隱藏檔 bug

- 用 USB MSC（`/Volumes/NCSD-9830`）放 SD 測試素材：`/sd/media/sdclip320.avi`
  （320×240、10fps、4 frames、198,904 B）＋`/sd/media/sdseq320/{1,2,3}.jpg`
  （320×240 q80 4:2:0 snow；manifest fps=10、3 frames）。Flash `/data/media` 原有 3 項。
- claim 後 `0xF098 MEDIASCAN`：**n=5**（`media://flash/clip.avi`、`…/seq`、`…/thing.raw`、
  `media://sd/sdclip320.avi`、`media://sd/sdseq320`）→ 「同時掃 SD＋Flash」真機確認。
- `media` UI page: `nav:7`（5 rows＋掃描／返回）、`widgets:3`、`errors:0`。
  `player.play 3` → sdclip320.avi **done 4/4、err 0、320×240**。
- **bug**：`player.play 4` → sdseq320 即 `err -1 done 0`；加 PSTATUS 暫時欄位
  `stage`／`jerr`: **jerr=-5 = JPEG_ERR_BAD_DATA，done=0**。
  原因：`seq_load()` 冇 skip 以 `.` 開頭嘅檔（scan 有 skip）。macOS 寫 SD 會整
  AppleDouble `._1.jpg`；`.`（0x2E）排先過 `1`，被當第一張 JPEG 喂 decoder → BAD_DATA。
  修：`seq_load()` 對 `d_name[0]=='.'` continue。之後 sdseq320 **done 3/3、err 0、jerr 0**。
- 另外 player decoder 改為 **RGB565_LE（bench 已驗證）→ in-place byteswap → RGB565_BE**
  （唔靠 decoder 未量過嘅 BE path）。上改後再試 sdclip320 done 4/4、sdseq320 done 3/3。
- PSTATUS 加 `stage`、`jerr` 永久 debug 欄（例如 stage 5=已停 lvgl、9=submit 前等）。
- Build 2,730,016 B、sha256 `88a6fb7e…a38d`、fw v0.1.0-49-g6ec7e652-dirty／app 74ec0718。
- 補：SD `/sd/media/snow320.raw`（614,400 B = 4×320×240 RGB565_BE）＋`.raw.json`
  (w/h/fps/frames)；`0xF099 PPLAY media://sd/snow320.raw` → **done 4/4、err 0、320×240**。
  即 raw／JPEG seq／MJPEG AVI 三種格式都有 320×240 fullscreen 證據。
- 完咗刪 `/data/ui/start`＋`/data/ui/action` → reboot → `page:home, widgets:11`。
  SD 嘅 `/sd/media/...` 測試素材保留。

<a id="7-970"></a>

### 7.970 2026-12-25 JSON input 變量參數：`var:<name>` → NCSTATE store（全部 input 位）

**用家方向**：更完整完成 LV JSON 輸入系統；所有 input 參數都可以填變量；變量只從
狀態管理員（NCSTATE store，class=value）讀；統一域讀取。

- 新 **`nc_state_var.h/.c`**：`nc_state_var_key()`／`get_i64()`／`get_str()`。
  名接受 ① schema C 名 `NC_KEY_SYS_FRAME_MS` ② key id（0x00000002／十進位）
  ③ 人讀 alias：`sys.frame_interval_ms`、`led.px`（unit＋path leaf）。只讀
  `nc_state_get_*` 的 store；BYTES／sparse／unknown → false。
  （唯一度：`schema/state-keys.json` 26 個 class=value；其他 struct key 不開放。）
- `nc_ui_spec.c`：新 `var:<name>` 支援全部 input 位
  - direct command `data`（string 或 `{"from":"var:..."}`）→ 新 `CMD_ARG_STATEVAR`；
    讀唔到 → warn + 跳過該 command step。
  - named action `arg`／page timer `arg` → event/tick 當下用 `ui_arg_resolve()` 解析。
  - bind string／`fmt.args` → `ui_value_str/u32/bool()` 逢 `var:` 讀 NCSTATE；
    其他繼續舊 `nc_ui_key_*`。
  - page load 時未知 var → s_errors → 整頁 reject。
- `tools/ui_spec.py`：讀 `schema/state-keys.json` class=value（名／alias／id）驗證
  上述所有位；未知 var 報錯。現有 9 頁 PASS。
- 查到 display-only CP-F 冇 pixel render_tick，`nc_timer_tick()` 從來冇人叫
  → JSON page timers 永遠唔 due（`status clock.timer.events=0`）。改
  `render_task` `lcd_only_loop` 每 10 ms 叫 `nc_timer_tick(now)`；之後 timer 正常。
- **真機驗證**（CP-F，var_test 頁以 FAT `media.json` override）：
  - 頁載入 `page:media, errors:0, bind:1, focus_id:var_btn, nav:2`（bind fmt args 用
    `var:sys.frame_interval_ms`）。
  - named action `brightness.set` arg `var:sys.frame_interval_ms`（=20）→ confirm →
    `status display bright=20`（100→20）。
  - page timer `after:5000` action `brightness.set` arg `var:sys.log_debug_mode`（=0）
    → 載入後 timer active1 events0；6s 後 `bright=0`、timer events1 active0。
  - direct cmd `0x1101` data `{"from":"var:sys.frame_interval_ms"}`：`ui.rotate 1`
    → focus1；ui.confirm → 捕获 log `cmd 0x1101 → nctx（1 B）`（var 解析成功）。
  - 完：`brightness.set 100` 回復亮度；刪 FAT override／start／action → reboot →
    `page:home, widgets:11, errors:0, bright:100`。
- Build 2,732,288 B、sha256 `79e5e12a…61e1`、fw v0.1.0-50-g1f37e17f-dirty／
  app 8a103402。status §7.970。

<a id="7-971"></a>

### 7.971 2026-12-25 SD raw 47.9 vs 50.5 fps 差距歸因（0xF096 instrument）

**用家**：「我們 SD raw 直出我也想追查一下為什麼我們無法上五十……2-3 fps 到底去了哪裡，係唔係硬件上限？」

`0xF096 RAWSDPIPE` 新增 per-frame fields：`seek_us`（fseek）、`send_us`（reader xQueueSend）、
`freewait_us`（reader 等 free buffer）、`wait_us`（consumer xQueueReceive）、`first_ready_us`、
`steady_us`／`steady_fps`（扣除第一個 frame 的 steady-state）。40 frames、nbuf4、JPEG bench
build（fw v0.1.0-51-g153a3621-dirty / app 061abcbc）：

| 指標 | 數值 |
|---|---:|
| headline `read_fps`（1e6/read_med） | 50.0 fps（舊 50.5） |
| read_avg（1e6/avg） | 20,130 µs → 49.7 fps |
| pipe read_avg（同場 overlap） | 20,355 µs → 49.1 fps |
| seek_avg | 48 µs |
| reader xQueueSend / free-buffer wait | 6 µs / 4 µs |
| consumer wait_avg + sub_avg（= steady cycle） | 1,768 + 19,107 = 20,875 µs（實測 steady 20,883 µs → 47.9 fps） |
| first_ready_us（首 frame 起始延遲） | 20,987 µs（40 frames 攤分 0.52 ms/frame） |

- **唔係硬件上限**：舊 sd_bench FAT 讀 14.3 MB/s → 153.6KB 只需 ~10.7ms（可 ~93fps），
  raw raw read 16 MB/s 更高。我們 20.1-20.3ms／7.5-7.6MB/s 是 VFS/fread 路徑 bottleneck。
- 差距拆法（同 build）：50.0（med 換算）→ 49.7（用 avg 代替 med）→ 49.1（overlap 時
  read_avg 20,355 vs 20,130，+225µs 競爭、約 −0.6fps）→ +seek 48µs → 餘下
  ~470µs/frame 的 scheduler/loop wake 開銷（未歸到 seek/send/freewait；已量到 send/freewait
  只 10µs）→ 47.9。
- 即係「50.5」唔係實測 steady ceiling：它是 1e6/read_med 的 decode-only-like 指標，
  未計 avg skew、fseek、queue/wake、及 overlap 時 SD 讀速略降。真 steady ceiling ≈47.9。
- 進一步可做：同一 buffer ring 嘅 wake-up 成本（xTaskNotify / 同 core / busy-poll）同 SD
  read path（VFS vs direct FAT）再量；今次未改 sync 方式。
- 新 data：`result-rawsd-gap-20261225.json`。

<a id="7-972"></a>

### 7.972 2026-12-25 H.264 量測（esp_h264 decode）＋ esp_player MP4 bench WIP

**素材**：`snow320_30.h264.mp4`／AnnexB `.h264`（320×240、30fps、60 frames、2s；
H.264 Constrained Baseline、yuv420p、crf23、gop30、bf0、1394 kb/s）。用 imageio-ffmpeg
（libx264）由 `snow_320x240_q80_420.jpg` 產生。`modules/lab/data/h264_bench/`。

**`0xF09C H264BENCH`：esp_h264 SW decoder decode-only**
- `esp_h264_dec_sw_new` (`pic_type=I420`) → `esp_h264_dec_process` 逐 NAL；整個 AnnexB
  一次餵，60 out frames / 60 calls / err0。
- 1 rep: total 1,430,801 µs、avg 23,846 µs → **41.9 fps**；2 reps: 120 frames /
  2,861,853 µs → 41.9 fps（一致）。
- 官方 esp_h264 README 對照：320×192 SW decoder mono 23 fps／dual 27 fps；
  esp_player 320×240 H.264 端到端最大 **18 fps**（官網 README）。
  我們今次係 **decode-only**、320×240、snow baseline clip；`CONFIG_ESP_H264_DUAL_TASK`
  未 enable。唔可直接同 end-to-end 18fps 對比。
- build 3,126,944 B、sha256 `5ea6878b…eb87`、fw v0.1.0-52-g631e7398-dirty／app 7a7414b1（twdt 前後 heap etc 見 status）。build 用臨時 artifacts sdkconfig：esp_player audio／HTTP／HLS off（唔 tracked）。
- 新增 dependency: `espressif/esp_player 1.2.0~1`（拉入 esp_h264、esp_video_render、gmf 等）。
  測試 sdkconfig 曾 disable `CONFIG_ESP_PLAYER_ENABLE_AUDIO/HTTP_IO/HLS_IO`（artifacts only）。

**`0xF09D MP4BENCH`（esp_player end-to-end）— WIP，未成功**
- 自製 `esp_video_render_backend_ops_t`（YUV420P 320×240、PSRAM fb、with_gram、
  write_fb 只計 frame）。建立 GMF pool、esp_video_render（pool、fps=255）、
  esp_player_init(video_render_hd)、set_event_cb、set_data_src(`file:///data/h264_bench/…mp4`,
  MASK_VIDEO, sync NONE)，然後 `esp_player_run_to_end`。
- 不成功：0xF09D 令裝置 panic reset（rst=4，stage=5 即 `esp_player_run_to_end`，
  已掛 event callback 但 evt=0 — 未有任何 PLAYED／TRACK／ERROR event）；write_fb
  frames=0。試過 without pool、GMF pool（empty）、worker 8192B stack、
  audio off sdkconfig → 同一 stage5。`0xF09E MP4STAGE` 讀 RTC stage debug。
- 仍未量到 esp_player end-to-end；下一步要搵 stage5 crash（可能 stack/heap/stream
  config；未有 panic log）。esp_h264 decode-only 41.9fps 已量。
- 追加：call run_to_end 前 `nc_task_enable("lvgl_task", false)`→200ms→`nc_task_stop("render_task", 2000)` 再量 internal heap＝15,287 B；仍然 stage5、evt0。試後 auto reset 因為 panic 冇 restore。

<a id="7-973"></a>

### 7.973 2026-12-25 esp_player end-to-end 成功：SD 24.8–24.9 fps；兩個 crash 根因

接 §7.972：esp_player 之前 stage5 panic 已解。最終 build `839bb4a0`（fw
`v0.1.0-54-gfee31530-dirty`、image 3,126,944 B、sha256 `f20ce465…ce20`）。

**兩個 crash 根因（用 panic_abort details + RTC frame 解到）**
1. **TinyUSB task stack overflow**：`***ERROR*** A stack overflow in task TinyUSB has been detected.`
   串流開始時 esp_player 嘅 ESP_LOGI burst 經 CDC 出，1280 B 唔夠（2026-11-06 曾量 976 B 峰值）。
   `firmware/main/main.c` 的 `TINYUSB_TASK_STACK` 由 1280 升返 4096（IDF default）後過。
2. 升 stack 後變成 assert：
   `spi_flash_disable_interrupts_caches_and_other_cpu cache_utils.c:125
   (esp_task_stack_is_sane_cache_disabled)`。原因：esp_player 的 GMF tasks 預設
   `stack_in_ext=1`（PSRAM stack）；讀 `/data`（SPI flash FAT）會行 flash cache disable 路徑 →
   assert。**MP4 放 SD `/sd/h264_bench/snow320_30.h264.mp4` 就過。**（/data 路徑本身唔可以）
   （之前試 pool / audio off / 8KB worker，全部無關。）

**最終量測（0xF09D MP4BENCH，build clean 後）**
- 自定 video_render backend：display YUV420P 320×240、fb PSRAM、`with_gram`、`write_fb` 只 count；
  `esp_video_render` fps cfg=255；player sync NONE、VIDEO mask；停 lvgl/render 才 run；
  audio path off（臨時 artifacts sdkconfig）。
- 4 個 run：post-OTA 第一次 **21.1 fps**（2,893,767µs）；之後 **24.9／24.9／24.8 fps**
  （2,451,935／2,449,654／2,455,732µs）。每 run `write_fb` **61 次**（clip 60 frames，多 1 次
  likely flush）；按 60 frame 計 warm **24.5 fps**。
- 官方 README：esp_player MP4 H.264 320×240 end-to-end **18 fps**。我們 24.8–24.9 係
  demux→H264 decode→video_render→YUV write_fb（未包 RGB 轉換／TFT），所以係「比官方
  benchmark 精簡」版本；仍然證明 CP-F esp_player 路徑明顯高過 18 嘅官方參考。
- 清理 debug instrumentation 後重跑 esp_h264 `0xF09C` → 60 frames / 1,426,870µs → **42.1 fps**
  （之前 41.9），consistent。
- data: `modules/lab/data/h264_bench/result-mp4-player-20261225.json`。

<a id="7-974"></a>

### 7.974 2026-12-25 esp_player 24.9 之謎：steady 26.5、30fps pacing、dual-core 分配、仲有 ~10ms 未拆

延續 §7.973 再加 `first_us`／`steady_us`／`steady_fps`（first→last write_fb，
`(frames-1)*1e6/steady_us`），同埋 `esp_player_set_task_config()` 試 4 個核心排法；
另臨時關咗 `player_sync_video_fps_sync()`（測完已還原）。

- **24.9 唔係 pure steady**：default build `77639eed`，post-OTA total 20.7 fps
  （first 298,299µs、steady 22.7）；warm total 24.9/25.1/24.7、first
  152.8/152.8/153.0ms、steady **26.2/26.4/25.9**。Warm 24.9 入面 ~153ms 係 start-up。
- **FPS pacing**：file source 會 auto 開 `player_sync_enable_video_fps_sync(fps=30)`
  （即使 sync NONE）。臨時 off：default steady 27.1–27.3（+~0.7fps）、
  mode3 steady 29.5–29.6（+~1.3）。pacing 唔係 42→25 嘅全部原因。
- **Task core 分配**（default：extractor core0、video_decoder core0、video_render core1，
  全部 prio5）：pacing on 時 default steady 26.5 → mode1（ext1/dec0/ren1）27.6–28.0
  → mode2（ext1/dec0/ren0）27.5–27.6 → **mode3（ext0/dec1/ren0）28.3** →
  mode4 all core0 26.3。即 decoder 唔同 extractor 搶 core0 有 +1.8fps 幫助，但未補完。
- **仲有 ~10ms/frame 未歸因**：最好的 steady 29.6（33.75ms）vs decode-only 42.1
  （23.78ms）。候選：extractor/demux、GMF 多 task queue handoff、render layer、
  PSRAM task context switch。未有 per-stage timer，未可以斷定係邊個。
- **Buffers**：default extractor video pool 100KB、video frame queue 128 slots
  （source constants）；video render 我哋 `cached=false` 行 direct。冇 buffer 饑餓證據，
  「雙緩衝不足」唔似係主因；未做 buffer-size sweep。
- 測完還原 pacing，rebuild+OTA：fw v0.1.0-55-g95dc70ba-dirty、app 8fe37f91、
  image 3,128,528 B、sha256 `eb31bc99…5ec8`。default 3 runs total 25.0/25.1/25.1、
  first 179.6/152.5/151.7ms、steady 26.6/26.3/26.3。
- data：`result-mp4-player-breakdown-20261225.json`。

<a id="7-975"></a>

### 7.975 2026-12-25 esp_player per-stage：demux 8.94ms／I420 copy 4.38ms／render 0.35ms

用臨時 timer（reverted）量 `esp_extractor_read_frame`、GMF `esp_video_dec_process`、
`esp_h264_dec_process`、`copy_output_frame`、`esp_video_render_stream_write`；
stage build app `11343528`、fw `v0.1.0-56-gffe8dd47-dirty`。default warm 2 runs：

| stage | total（60 frames） | per frame |
|---|---:|---:|
| `esp_extractor_read_frame`（91 calls） | 536,158 µs | **8.94 ms** |
| GMF `esp_video_dec_process`（60 calls） | 2,146,354 µs | 35.77 ms |
| ├ `esp_h264_dec_process`（60 calls） | 1,987,619 µs | 33.13 ms |
| └ 解碼輸出 I420 memcpy | 263,011 µs | 4.38 ms |
| `esp_video_render_stream_write`（60 calls） | 21,248 µs | 0.35 ms |
| steady total | 2,270,544 µs | **37.84 ms → 26.4 fps** |

- `h264_us` wall 包含被 extractor 同 core0 preempt 嘅時間：`33.13−8.94 = 24.19 ms`，
  同 standalone decode-only 23.78 ms 幾乎一樣 → **decoder 本身冇變慢；係 extractor 佔咗佢約 9ms/frame。**
- 加返：`23.78 (decode) + 8.94 (extract) + 4.38 (I420 copy) + 0.35 (render) = 37.45ms`
  → 對得上實測 steady 37.84ms（差 0.39ms）。即 **decode-only → player 差 14.06ms，
  demux 約 64%、I420 copy 約 31%、render 約 2.5%**。
- mode3（decoder core1）warm：ext 314,168µs（5.24ms/f）、h264 30.13ms/f、
  copy 4.37ms/f、render 0.33ms/f → steady 2,109,794µs → 28.4 fps。
- **回答「係唔係要預處理」：是，runtime 抽 MP4 出 H.264 真係最主要額外成本（~9ms/f）；
  另外 decode 後再 copy 一次完整 I420（115,200B）都要 ~4.4ms/f。** 唔係單純 5.8KB H264 copy。
  `video_render` 幾乎免費。 Temporary instrumentation 已還原；clean rebuild+OTA →
  app `d1d0d6a3`、fw `v0.1.0-56-gffe8dd47`；default 再量 steady 26.4。
- data: `result-mp4-player-stages-20261225.json`。
- 依賴：`espressif/esp_player` → `espressif/esp_video_codec` → `espressif/esp_h264`；
  用 esp_player 只需 declare esp_player，esp_h264 自動拉入（dependencies.lock 有）。

<a id="7-976"></a>

### 7.976 2026-12-25 MP3 decode／兩路重疊（decode＋mix only；未 I2S／未 audio_render）

用家要求量 MP3 解碼成本、兩段聲音重疊運算消耗；目前 **I2S 未有驅動**，所以今次只用
`esp_audio_codec` 的 direct MP3 decoder，**停在 PCM**，唔包 esp_player audio path／
audio_render／I2S。素材：MPEG1 Layer III、44.1k stereo、128kbps CBR、1150 frames、
30.041s、480,653B（a=440Hz、b=660Hz sine，ffmpeg libmp3lame）。`0xF09F MP3BENCH`。

做咗：整條 MP3 先讀入 PSRAM＋預掃 frame boundary（唔計時）；worker stack 24576 B PSRAM；
停 lvgl/render；`esp_mp3_dec_open`→逐 frame `esp_mp3_dec_decode`→close。
每 32 frames `vTaskDelay(1)` 讓 idle 有機會 reset task WDT（stock 5s；中途用完 60s
WDT 試過，最後已還原 5s，final build 全部過）。

| 模式 | 結果（30.04s 音訊） | CPU（1 core 計） | realtime |
|---|---:|---:|---:|
| **0：單一路 decode** | decode 3,160,562µs（2.75ms/frame） | **10.52%** | x9.5 |
| **1：同一 task 順序解 A、B＋16-bit mix** | A 3,376,267＋B 3,208,822＋mix 257,784 = 6.88s wall | **22.78%** | x4.4 |
| **2：A/core0＋B/core1 並行** | 每路 decode 4.60–4.67s，wall **4.72s**；decode 總和 9.27s | **30.9%**（1-core eq） | wall x6.4 |

- **mix cost 好細**：257,784µs / 30.04s = **0.86%** 1 core；~0.224ms/frame。**兩路順序
  decode+mix ≈ 2× 單路 + 0.86%。**
- **兩核並行唔係 2×**：單路 3.16s → 並行每路 4.60–4.67s；兩路 wall 4.72s，
  相對單 task 兩路 6.88s 只快 **1.46×**（共享 PSRAM／decoder 內部 contention；未拆）。
  並行時每 core 在 4.72s 內差唔多全程 decode。
- 官方 `esp_audio_codec` README：MP3 44.1k stereo 28KB、CPU loading 8.17%（佢哋嘅
  real audio 樣本）；我哋 tone 檔 10.5% 同級。
- Direct `esp_mp3_dec`，**唔係 esp_player完整 audio pipeline**；未 I2S／DMA／audio_render。
  真正播放要再做 audio path + I2S driver。
- deps：jpeg_bench manifest 加 `espressif/esp_audio_codec 2.7.0`、`media_lib_sal 1.0.2`；
  build media_lib_sal 之前靠舊 audio-enabled lock 存在，audio off 重新 resolve 後要補宣告。
- final build：app `c64e8e80`、fw `v0.1.0-57-g322fc3cd-dirty`、image 3,186,208 B、
  sha256 `66a84c37…86cd`。data: `result-mp3-20261225.json`。

<a id="7-977"></a>

### 7.977 2026-12-25 MP3 純 mix（N=2..5）＋ 4/5 段 decode+mix 極端情況

用家要：**單純合成（唔要 decode）**嘅時間，以及 **4–5 段合成**極端情況。加
`0xF0A0 MIXBENCH`（payload `[n]` 2..5；純 16-bit saturating mix、3 reps、無 decoder）＋
`0xF09F` mode4/5（4/5 段順序 decode + mix）。

**A. 純 mix-only**（xorshift int16 2304 samples/frame × 1150 frames = 30.041s；輸出 checksum
穩定；停 lvgl/render）：

| N streams | avg µs / 30.041s | ms/frame | CPU (1 core) |
|---:|---:|---:|---:|
| 2 | 151,425 | 0.132 | 0.50% |
| 3 | 204,081 | 0.177 | 0.68% |
| 4 | **227,223** | 0.198 | **0.76%** |
| 5 | **288,648** | 0.251 | **0.96%** |

PSRAM-stack worker 純 mix 只慢 ~2%（154,084／232,197／294,842µs for 2/4/5），stack 唔係主要。
**純合成本身好便宜：5 路都只 ~1% 一個 core。**

**B. 極端：4/5 段順序 decode+mix（真 pipeline）**

| 段數 | decode µs | mix µs | sum | CPU (1 core) | wall | xRT(wall) |
|---:|---:|---:|---:|---:|---:|---:|
| 2 | 6,498,096 | 230,849 | 6.73 s | 22.40% | 6.76 s | 4.5× |
| 4 | 13,084,047 | 457,508 | 13.54 s | **45.08%** | 13.58 s | 2.2× |
| 5 | 16,312,139 | 618,580 | 16.93 s | **56.36%** | 16.98 s | 1.8× |

- 4/5 路都 1150/1150 frames ok、err0、`mix_samples=2,649,600`（=2304×1150）。
- 每路 decode 平均 3.26–3.27s（同 1 路 3.16s 接近）→ 看似**大約線性**。5 路 decode+mix
  約 56.4% 一個 core；即係單核都夠做，但 30fps 播放 5 路要 ~57% core。
- 整合時 mix 成本（0.458／0.619s）比純 mix（0.227／0.289s）大 1.5–2.1×——因為每 frame decode
  之後 PCM buffer 變 cold／同 decoder 交替；仍只佔總時間 3–4%。
- **重要 correction**：第一次 integrated 用 `MP3_OUT_CAP=16KB`（power-of-two）PCM buffers，
  mix 變 2.07s（4 路）／6.85s（5 路）；改成 exact 4608B buffers 後變 0.458／0.619s。
  係 cache-set conflict 引起，唔係 decode 成本；pure mix 數字唔受影響。
- final build：app `0e8632a7`、fw `v0.1.0-58-g2d1abe05-dirty`、image 3,189,920 B、
  sha `e89cb098…a7b9`。data: `result-mp3-mix-20261225.json`。

<a id="7-978"></a>

### 7.978 2026-12-26 render_task display-only 試作：lcd_dispatch → lcd_out 流水線

跟「燈效流水作業」試做 CP-F display-only render_task 第一刀：舊 `lcd_only_loop` 一個 loop
包 stage＋blocking `nc_tft_submit`（~19–20ms）＋10ms timer tick。今次拆成：

- **`lcd_dispatch`**：等 job → stage（copy／format／overlay）→ 交 descriptor 入 queue
  （depth 2）；10ms `nc_timer_tick` 都喺呢度打；**唔再做 submit**。
- **`lcd_out`**：由 queue 取 descriptor → 阻塞 `nc_tft_submit` → 完成後
  `nc_display_page_done()` 還 page slot／報 stats。
- 為咗 memory：`nc_task_loop_t` 加 `stack_in_ext`，`lcd_dispatch` stack 3072 放
  PSRAM；`lcd_out` stack 3072→2048。`status display.pipe` 加
  `tick_n/tick_gap_max_us/tick_gap_avg_us` 診斷。
- `0xF0A1 DISPPIPE`（lab）：payload `u16 count + u8 mode`（0=pipeline、1=舊 serial
  `nc_display_backend_step` 對照）；由 `lvgl_task` 用現有 page slots 直送 N 張
  320×240 RGB565 全頁，量 render pipeline（唔經 LVGL rebuild）。

**Synthetic full-page（200 頁／run、同 build 對照，全部 sent=done=200、drops=0、fail=0）**

| mode | pages/s | wall | stage_avg | out_avg |
|---|---:|---:|---:|---:|
| pipeline | 50.6 / 50.7 | 3.95s | 3.57–3.59ms | 19.66–19.69ms |
| serial（舊） | 41.4 / 41.4 | 4.83s | 5.69ms | 18.41ms |

- 穩定 pipeline **50.6–50.7 頁/s**（19.73ms/頁）vs serial **41.4**（24.16ms/頁）
  → **+22.5%**；pipeline 每頁時間 ≈ `out_avg`，證明 stage（~3.6ms）藏咗喺 submit 的
  19.7ms 裡面。第一次 warmup 後 pipeline 44.1、serial 40.3；後續穩定為上面 pair。
- **UI scroll 工作負載**（8.4s 交替 enc_delta ±2）：before 7.0 頁/s／after 7.72 頁/s
  （之前未 instrument baseline 7.95），差異唔顯著——LVGL scroll 本身 ~130ms/page
  係瓶頸；`tick_gap_max` 仍 38.4ms vs baseline 39.1ms，**未證到節拍 jitter 改善**。
- **Memory 好緊**：兩個新 loop stack 用 internal SRAM 時 LVGL 8KB task 起唔到
  （`lvgl_loop` 消失、UI page `'-'`；heap 4.6–7.7k）。加 `stack_in_ext`＋
  lcd_out 2048 後 LVGL 返嚟（page home、scroll 65 頁 errors0）；boot heap 3.8k、
  h_dma 2.2k、lcd_out stack hwm 528B。**冇做到舊 build fresh-boot A/B，唔可以
  全歸因 split；之後要再量 memory margin。**
- 未做：lcd_out 仍係 blocking submit；真正 async token／completion（M1b）同
  I2S channel 下一步。data：`result-render-pipe-20261226.json`。
- final build：app `c9079d1b`、fw `v0.1.0-59-g026671bc-dirty`、image 3,192,128 B、
  sha `07074c73…e1fc`。

<a id="7-979"></a>

### 7.979 2026-12-26 兩個 render loop stack 都放 PSRAM（用家提醒：樽頸唔在 stack 速度）

用家提醒：之前討論過 stack 可以放 PSRAM，性能差不多，因為樽頸唔在緩衝速度。跟做：

- `lcd_out` stack 由 internal **2048 → PSRAM 3072**（`.stack_in_ext=true`）；`lcd_dispatch`
  本身已經係 PSRAM 3072。兩個新 loop 都由 `xTaskCreatePinnedToCoreWithCaps`
  （MALLOC_CAP_SPIRAM）開，唔再佔內部 SRAM stack。
- OTA 後真機：`lvgl_loop` 正常、page home、errors0；boot **heap 3827→5879**、
  **h_dma 2187→4239**；`lcd_out` stack hwm **528→1676**、`lcd_dispatch` hwm2064。
- Same synthetic 0xF0A1（200 頁／run）：
  - **pipeline 49.0／49.9／49.9／49.9 pages/s**（stage 3.48–3.92ms；out 19.97–20.30ms）
  - **serial 41.4／41.4／41.4**（stage 5.65ms；out 18.42–18.43ms）
  - 之前（lcd_out internal 2048）pipeline 50.6／50.7、serial 41.4。**改兩 stack 都 PSRAM
    後 pipeline 低約 1.4%**（大概同之前 MP3 PSRAM-stack ~2% 一致，屬小成本），但仍然
    **比 serial 高 20.5%**；全部 sent=done=200、drops0、fail0。值唔值：換到 +2KB heap／
    +2KB h_dma 同 stack margin，抵。
- build app `59bfecdb`、fw `v0.1.0-60-g9228a8fb-dirty`、image 3,192,128 B、
  sha `bbacd34b…3041`。data 已更新 `result-render-pipe-20261226.json`。

<a id="7-980"></a>

### 7.980 2026-12-26 SRAM 審計：5.9KB 主因係 `--tests` lab build；release 48.9KB

用家問 5.9KB 係咪測試任務／stack 給多咗。查完：

- **冇測試 worker 常駐**：`status rt` 冇 mp3/rawsd/mp4bench 等；`effect_bench`
  component 內嘅 `ebench` task 冇 build／冇跑。running task 只有新增嘅
  `lcd_dispatch`（同舊 `lcd_out`），兩個 stack 已經 PSRAM，唔佔 internal SRAM。
- **主因：`--tests` build 的 lab 靜態資料／依賴**。`nm`：`jpeg_bench.a` .bss
  **17,395 B**＋`test_action.a` .bss **5,597 B**（合計 ~23KB static；`test_file`
  未計）。另外 tests build 會拉 esp_player／h264／audio 等 libs 嘅 static；總之差額更大。
- **做咗**：
  - `player_task/CMakeLists.txt` 移除冇用嘅 `espressif__esp_jpeg` 依賴（code 用
    `esp_new_jpeg`）；之前依賴只由 jpeg_bench manifest 拉，release build 會
    `Failed to resolve component 'espressif__esp_jpeg'` — 修好後 release 可 build。
  - `jpeg_bench raw_sd_copy` 個 `static uint8_t buf[8192]` → PSRAM heap（tests build
    下次可省 ~8KB；今次未 OTA tests 量）。
- **OTA release（冇 --tests）真機**：`app fb2ec8bd`、fw `v0.1.0-61-g73812c4d-dirty`、
  image 2,565,904 B、sha `d48cf221…794e`；boot **heap 48,867 / h_dma 41,079 /
  h_ps 7,427,516**（之前 tests build 5,879 / 4,239）→ **+42,988 B internal SRAM**；
  UI home、errors0、fail0。注意 **而家板上係 release，0xF0A1 等 tests 指令暫時冇**；
  再量要 OTA tests build。
- **Stack 審計（release `status rt` hwm；hwm = 最小剩餘 bytes）**：est 過大：
  `main` 12,288→hwm 5,876（用 ~6.4KB）；`swdraw` 8,192→6,628（用~1.56KB）；
  `player_loop` 6,144→4,252（用~1.89KB）；`wifi` 6,656→4,496；`esp_timer`
  3,584→3,196；`TinyUSB` 4,096→3,040；`tcpip` 3,072→2,440；`i2c_w` 3,072→2,272；
  `espnow_rx` 4,096→3,060；`decode0` 5,120→2,232；`lvgl_loop` 8,192→2,896；
  `lcd_dispatch`（PSRAM）3,072→2,064；`lcd_out`（PSRAM）3,072→1,676。
  **確實有不少 preexisting stack 好鬆**，但 hwm 只係已見峰值，未改住（要 stress 過先減）；
  release 48.9KB 之後，唔急。data 已更新 `result-render-pipe-20261226.json`。

<a id="7-981"></a>

### 7.981 2026-12-26 SD copy 8KB buffer：internal SRAM vs PSRAM A/B

用家問：將 `raw_sd_copy` 嘅 8KB buffer 搬 PSRAM 要唔要實測，因為傳送量大。做咗 **`0xF0A2 SDCOPY`**
（同一 614,400 B `/data/raw_snow_320x240_rgb565be.bin` → `/sd/sdcopy_dst.bin`、
8KB buffer、internal vs PSRAM 交替、計 fopen/fread/fwrite/fclose）：

| reps | internal avg | PSRAM avg | PSRAM 慢 |
|---:|---:|---:|---:|
| 3 | 279,967 µs | 293,891 µs | +4.97% |
| 5 | 290,371 µs | 292,451 µs | +0.72% |
| 全部 8 run | **286,469 µs**（2.14 MB/s） | **292,991 µs**（2.10 MB/s） | **+2.28%** |

- 8 次平均慢 ~2.3%（median：internal276,411 vs PSRAM289,405，+4.7%；一次 internal 335ms outlier）。
- 614KB copy 約 **0.29s**；呢個係一次性 setup（唔喺播放 hot path），**保留 PSRAM buffer**
  換 8KB SRAM，覺得值得。
- 之後修復 tests build：release build prune 咗 esp_player conditional video deps，令
  `espressif__esp_h264` 等無法 resolve；喺 `jpeg_bench/idf_component.yml` 明確加
  esp_h264 1.5.2／esp_video_codec 0.5.7／esp_video_render 1.2.0~1／gmf_video 1.2.0／
  esp_image_effects 1.2.2 → tests build 可重現（3,363,120 B，+797,216 vs release）。
- 搬 buffer 後 tests boot heap **10,647 B**（之前 5,879）；上載檔／bench 後 27,979 B。
  build app `22218a20`、fw `v0.1.0-62-gae099482-dirty`、sha `e0b61ea0…1f88`。
  data 加入 `sdcopy_ab_20261226`。

<a id="7-982"></a>

### 7.982 2026-12-26 新 fullscreen flow：player_mix_task 整合；LVGL 休息；back 退出返 UI

按照用家定案做第一章「新 flow」：

- **新 `*_task`：`player_mix_task`**（`firmware/components/tasks/player_mix_task/`）。
  有 request queue 嘅 session task：`begin → frame → end`；現階段 **fullscreen
  pass-through**（未做 UI+video overlay 合成）。加咗去 `NC_TASK_COMPONENT_NAMES`；
  14 個 project tasks.json 都有（CP-F level4、其餘 -2）。
- **`lvgl_task` 加 external frame 路徑**（`nc_display_out.h`）：
  `nc_display_external_submit()`（caller 自己嘅 RGB565 buffer；**唔 copy**，共用
  page ring／queue；`drain()` 前 caller 唔可以重用 px）＋ `nc_display_external_drain()`。
  **`render_task` 一行都冇改**——仍然 lcd_dispatch→stage→lcd_out push。
  加 **`nc_display_pause(bool)`** flag。
- **`player_task` fullscreen 改為新 flow**：唔再 `nc_tft_submit`／唔再 stop
  render_task；改 `nc_player_mix_begin()` → 每 frame `nc_player_mix_frame()` →
  `nc_player_mix_end()`。播放中 **back／confirm／enc_home** 由 `hw_action` weak hook
  接住 → `nc_player_stop()`（唔注入 UI）。
- **Bug 發現**：`nc_task_enable("lvgl_task", false)` **停唔到** long-running
  `display_loop`（loop 唔會返去 trampoline 睇 enabled）；未加 flag 前量到播放中
  `lv_n` 仍然 +328/1.5s。加 `nc_display_pause` 後：pre 2971 → mid 3083 → mid 3083
  → post 3638 —— **播放期間 lv_n 完全凍結，完結後恢復**。
- **`status rt` 修復**：加 `player_mix_loop` 後系統 task 25 個，`status_put_rt()` 原本
  `TaskStatus_t st[24]` → `uxTaskGetSystemState` 回 0（rt 空）；改 st[40] 後正常見
  lvgl_loop／player_loop／player_mix_loop／lcd_dispatch／lcd_out。
- **真機測試**（CP-F tests build app `f9902818`、fw `v0.1.0-63-gc9f9305f-dirty`、
  3,365,104 B、sha `ff8fceb1…c70c`；/data/media/playtest.raw = 320×240×4 frames fps1）：
  - PPLAY → PSTATUS busy1 done1…4 err0 → busy0 done4 stage15；draws 23→28、
    pipe pages3→8；ui.reloads1→2；page home、errors0。播放期間 lv_n 3083→3083。
  - **back 退出**：PPLAY 後 0.35s 注入 0x1401 VBTN back（active-low 0→1）；
    PSTATUS 即刻 busy0 done1（提早停）；ui.reloads 有加；page home errors0。
  - 停完再 PPLAY 同一 URI：queued ok、done4 busy0 —— 可返 UI 再揀片。
- Task 數：CP-F active `*_task` **5**（+player_mix_task）；tasks.json 總 entries9；
  runtime FreeRTOS tasks **25**（含 system）。
- 未做：player_read_task／player_decode_task 仍未有（player_task 兼讀入＋decode）；
  overlay 合成；把 stage chain 搬離 render_task；封面縮圖（now media page 而已）。
  data：`modules/lab/data/jpeg_bench/result-playmix-20261226.json`。
- **UI click path**：`0xF098 MEDIASCAN` index0 = `media://flash/playtest.raw`；寫
  `/data/ui/action` = `player.play 0` → PSTATUS busy1 done1…4 → busy0 err0；
  ui.reloads 4→5、page home errors0。即 existing UI action／media page 照用，
  只係 fullscreen 期間 LVGL pause（唔預播、唔經 LVGL draw）。

<a id="7-983"></a>

### 7.983 2026-12-26 player pipeline 拆到 read/decode stage（7 個 active `*_task`）

接 §7.982：再按「pixel 四層」精神拆 read／decode 出嚟（**第一版係同步 service**）：

- **新 `player_read_task`**：`read_loop`。`open(entry)` 開 raw／AVI／JPEG seq，
  `next(dst,cap)` 讀下一 frame bytes；同步 request queue（waiter notify）。
  檔案讀入（含 `/data` SPI flash）→ **必須 internal stack**。
- **新 `player_decode_task`**：`decode_loop`。由 player_task 搬出
  `jpeg_to_rgb565_be`（esp_new_jpeg），JPEG → RGB565_BE；同步 request。
  唔掂 flash → stack 可 PSRAM（8192，hwm 剩 7336）。
- **`player_task`**：變 orchestration（media scan、read_open/next、decode、mix_frame、
  fps pacing、back-stop、status）；唔再自己 fread／decode。
  `frame`／`inbuf` 用 `heap_caps_aligned_alloc(16, …, PSRAM)`。
- 14 個 tasks.json 加 `player_read_task`／`player_decode_task`（CP-F level4，其餘 -2）；
  `NC_TASK_COMPONENT_NAMES` 更新。**CP-F active `*_task` = 7**：
  render／lvgl／trigger／player／player_mix／player_read／player_decode；
  tasks.json entries 11；runtime FreeRTOS tasks **27**。
- `player_task` idf_component.yml 冇再拉 esp_new_jpeg；改由 `player_decode_task` manifest 拉。
  Loop FreeRTOS 名改短做 `read_loop`／`decode_loop`（`player_read_loop` 會被 15-char 截斷）。

**debug：拆完第一次 build `7e50e2b4`，PPLAY `/data/media/playtest.raw` 即 reboot（rst=4 panic）**
- 根因：`read_loop` 用 **PSRAM stack** 行 `fread()` 讀 `/data`（SPI flash）；
  flash cache disable 路徑 assert（同 §7.973 係同一類）。
- 修：`read_loop` 改 `stack_in_ext=false`、4096 B **internal**；SD 讀唔受影響，之後 `/data`
  raw 正常，rst 保持 3。`read_loop` hwm 剩 2048。成本：boot heap 4939→（claim 後）22243；
  比未拆前 claim 後 26523 少 ~4.3 KB（read stack internal）。
- 注意：`/data` 讀一定要 internal stack；decode 唔讀 flash，可 PSRAM。

**測試（CP-F tests build、app `5f449b62`、fw `v0.1.0-64-gf59476c8-dirty`、
3,366,320 B、sha `ffedfa90…8571`）**
- SD：`sdclip320.avi` done4/4 err0；`sdseq320` done3/3 err0；`snow320.raw` done4/4 err0。
- `/data`：playtest.raw 307200 B、2 frames fps1 → done2/2 err0、
  rst 保持 3、page home errors0。
- **LVGL 暫停**（同一 CDC session 密密問 status）：t0.31–2.13 busy1、`lv_n=16121` **完全唔郁**；
  done1→2 at 1.52（draws32→33、pages12→13）；2.42 busy0 done2、reloads4→5、lv_n→16122。
- **back 退出**（分拆後）：busy1 done1 時注入 0x1401 VBTN back → busy0 done1、reloads++、
  page home errors0。
- hwm（測試後）：read_loop 2048、decode_loop 7336、player_loop **1164**（6144 用咗~4980，
  唔好亂減）、player_mix_loop 1944、lvgl_loop 2896、lcd_dispatch 2064、lcd_out 1516。
- 已驗：host tests 全過；`git diff --check`。
- **未做**：read/decode **重疊 ring**（依家係 player_task 順序 call：read→decode→mix）；
  player_read 用同步 service，未有 queue interlock；overlay 合成；stage 搬離 render_task。
- data：`modules/lab/data/jpeg_bench/result-playmix-split-20261226.json`。

<a id="7-984"></a>

### 7.984 2026-12-26 player read-ahead 雙 buffer：讀下一格同 decode／mix 當前格重疊

接 §7.983（read/decode 分拆但係順序 call）→ 今次加 **read-ahead**：

- `player_read_task` 加 **`nc_player_read_start()` / `nc_player_read_wait()`**：
  `start` 即刻排 NEXT request（唔等讀完）；`wait` 等 task notify。一次最多一個 pending。
  `nc_player_read_next()` 變成 start+wait wrapper；`close` 前會 drain pending。
- `player_task` 用 **雙 buffer**：`frame[2]`＋（非 raw）`inbuf[2]`。流程：
  wait frame i → **即刻 start read i+1 入另一 buffer** → decode i → mix i（TFT 交頁）→
  pacing → swap；所以 **read i+1 同 decode i／mix i 重疊**。
  timeout 時 pending 留住畀 cleanup 再等，唔會 free 咗 buffer 被 read task 寫。
- **仍未 async decode**：decode 由 player_task 同步 call player_decode_task；decode i 同 mix i
  未重疊（read i+1 有重疊）。下一步可做 decode/mix async ring。

**真機（CP-F tests build、app `98c385cc`、fw `v0.1.0-65-g3b797fc3-dirty`、
3,366,832 B、sha `e3909721…305c`）**
- SD：`sdclip320.avi` done4/4 err0（**第一次 OTA+claim 後即播曾 err=-1 done0**；之後
  重試＋5 次重複＋再 claim 後 2 次，**8/8 done4/4**，未重現；留意 SD 喺 claim 後未完全就緒）；
  `sdseq320` done3/3 err0；`snow320.raw` done4/4 err0。
- `/data` playtest.raw 2 frames fps1：done2/2 err0、rst 保持 3（read stack internal 修正有效）。
- LVGL 暫停（同一 CDC 密集 sample）：t0.33–1.93 busy1、`lv_n=9521` 唔郁 → 2.32 busy0 done2、
  `lv_n→9522`；done1→2 at1.51；player frames draws64→65、pages44→45。
- back：busy1 done1 → VBTN back → busy0 done1；page home errors0；reloads12。
- hwm（測試後）：**read_loop 1376**（4K 用多咗；唔好再剪）、decode_loop 7128、player_loop 1100、
  player_mix_loop 1944、lvgl_loop 2896、lcd_dispatch 2064、lcd_out 1564。
  heap：boot 4895、claim 後 22227、h_ps 7,410,296（冇明顯 leak）。
- host tests 全過；`git diff --check` OK。
- data：`modules/lab/data/jpeg_bench/result-readahead-20261226.json`。

<a id="7-985"></a>

### 7.985 2026-12-26 async mix submit/wait：decode i+1 同 display mix i 重疊；修 task-notification 撞通知

接 §7.984（read-ahead 只重疊 read）→ 今次將 mix 都拆 async：

- **`player_mix_task` 加 `nc_player_mix_submit()` / `nc_player_mix_wait()`**：
  submit 只交 frame 入 page ring（唔等 TFT）；wait 等 drain；`nc_player_mix_frame()`
  保留＝submit+wait。`s_frame_pending` 保證一次最多一 frame outstanding。
- **`player_task` pipeline**：prologue：wait read0 → start read1 → decode0 → submit mix0；
  然後喺 **mix i 進行中**：wait read i+1 →（JPEG）start read i+2 → decode i+1 →
  wait mix i → pacing → submit mix i+1。即係 **read/decode i+1 同 display mix i 重疊**。
  梗頸／出錯 cleanup 先等 pending read／mix 才 free buffer。
- **debug：第一次 async build `1e3a40a8` 出現「notification 撞車」**：
  AVI 播到 done2 就停喺 stage8（>6s 仲 busy）；下一個 PPLAY `queued0 err259`；
  snow raw err=-1 done0。根因：read async completion、decode、mix 全部用
  `xTaskNotifyGive(player_task)`／`ulTaskNotifyTake`——同一個 task notification
  冇 source tag，read 完成通知會被 decode/mix wait 食咗。
  **修**：每個 service 自己一個 **binary semaphore `s_done`**（read／decode／mix 各一），
  API 只等自己嗰個→ rebuild `e75d3559`；SD 5×AVI＋3×seq＋raw 全過。

**真機（CP-F tests build、app `e75d3559`、fw `v0.1.0-66-g86a8929b-dirty`、
3,367,488 B、sha `849d9203…95fe`）**
- SD：sdclip320.avi **5/5 done4/4 err0**（0.77–0.79s）；sdseq320 **3/3 done3/3**（0.62–0.63s）；
  snow320.raw done4/4 err0（0.83s）。
- `/data` playtest.raw 2 frames fps1：done2/2 err0；LVGL 暫停 sample：t0.32–1.93 busy1、
  `lv_n=6778` 唔郁 → 2.32 busy0 done2、`lv_n→6779`；done1→2 at1.52；draws 38→39、
  pages 18→19。back：busy1 done1 → VBTN back → busy0 done1；page home errors0；reloads6。
- heap：boot(pre-claim) **4619**、claim 後 21951、h_dma 21339、h_ps 7,410,140；
  rst 3；27 tasks。
- hwm：read_loop **1312**（4K，仲係偏緊）、decode_loop 6952、player_loop 1100、
  player_mix_loop 1944、lvgl_loop 2896，其餘同前。
- host tests 全過；`git diff --check`。
- data：`modules/lab/data/jpeg_bench/result-asyncmix-20261226.json`。
- 未做：stage chain 搬離 render_task；overlay 合成；封面縮圖。

<a id="7-986"></a>

### 7.986 2026-12-27 搬 stage 鏈出 render_task：producer `page_send` 做，render 只 validate＋push

接 §7.985 → 做用戶一直講嘅「render_task 唔應該有合成／stage」：

- **新 `lvgl_task/nc_disp_pipeline.c/.h`**（producer side stage）：由 backend copy 過嚟
  嘅 chain builder（driver.json TFT.pipeline：fmt／brightness／gamma／contrast／gain／
  posterize／invert／fill／border／checksum）＋ OSD overlay。
- **`nc_display_out.h`**：`nc_disp_job_t` 加 `flags`＋`prep_us`；新
  `NC_DISP_JOB_PRESTAGED` flag。
- **`page_send()`**（lvgl_task；UI page、player external frame、bench 都經）：
  display-only（`!CONFIG_NETCORE_PIXEL`）→ 先 `nc_disp_pipeline_apply(job)`，成功後
  `flags|=PRESTAGED`、`prep_us=stage時間`；再入 queue。shared stage／overlay 用 mutex。
  `display_start()` 喺 tft boot 後 `nc_disp_pipeline_init()`（stage pool＋overlay 擺
  **PSRAM**）。
- **render backend**：`nc_display_backend_stage`／`step` 見到 `PRESTAGED` flag →
  validation＋forward／submit，**唔再跑 stage／overlay**；用 `job.fmt`、`job.prep_us`。
  brightness request／hardware、validation、submit、pacing 照舊。
- **pixel path** 用 `#if !CONFIG_NETCORE_PIXEL` guard，仍然行 backend 舊 stage（backend
  stage code 保留）；CP-F display-only 路徑 runtime 真正跳過。
- **debug**：第一版 producer stage 用 static BSS stage pool（同 backend 重覆）→ boot heap
  4619→**1559**；將 pool＋overlay 改 PSRAM heap 後 boot heap **4343**。
- 新 status：`display.pipe.prestaged`（producer stage 頁數）證明有行。

**真機（CP-F tests build、app `3b520a24`、fw `v0.1.0-67-g0b774452-dirty`、
3,369,536 B、sha `3cb2bb98…9602`）**
- Boot＋claim：page home errors0 reloads1；`prestaged=3 = pages_done=3`；
  stage_desc `fmt,brightness,overlay`。
- SD：AVI done4/4、seq done3/3、raw done4/4；之後 `prestaged=17 = pages_done=17`；
  stage_avg 1181us（UI page ~3.2ms、player BE frame 平好多；混合平均唔係 A/B）。
- UI action `player.play 0`→AVI：busy1 done3 → busy0 done4 err0；reloads 有加。
- `/data` 2f raw：done2/2 err0；LVGL 暂停 `lv_n 7530` 凍結→done2 7531；back busy0 done1；
  page home errors0 reloads7；`prestaged27=pages27`；rst3。
- DISPPIPE bench：mode0（pipeline）／mode1（serial）各20 pages 都 **49.9 pages/s**、
  drops0 fail0（wall 401183／400983us；stage_avg3437／3438us、out_avg19605／19563us）。
- hwm：lvgl_loop 2896（同之前）、player_mix_loop 1940、read_loop 1552、decode7192、
  player1100、lcd_dispatch **1516**（低咗，因為唔再跑 stage）、lcd_out1640。
  heap：boot4343、claim 後21675、h_dma21063、h_ps7391808。
- host tests 全過；status pages check OK。
- **未做**：backend 舊 stage code 仍未刪（pixel path／fallback 用）；overlay 合成；
  封面縮圖；`lcd_dispatch` 仍係一個 validation-forward loop（未 merge 入 `lcd_out`）。
- data：`modules/lab/data/jpeg_bench/result-stagemove-20261227.json`。

<a id="7-987"></a>

### 7.987 2026-12-27 驗收關：render_task 單一 lcd_out loop＋LVGL stack 保底＋accept_player_flow.py PASS

接 §7.986，做最後收口：

- **render_task display-only 合併做一個 `lcd_out` loop**：拎走 `lcd_dispatch`／
  stage queue／`xQueueSend` 中介；`lcd_out` 自己 `backend_stage(5)`（PRESTAGED → 只
  validate）→ `submit` → `page_done`／first frame。原本 `lcd_dispatch` 嘅 **10ms
  `nc_timer_tick` / tick_gap** 搬入 `lcd_out`。序列模式（DISPPIPE mode1）照用 `step`。
  runtime FreeRTOS tasks **27→26**；display-only render_task 真係只有推送節拍。
- **lvgl_loop stack 8192→9216**：media page＋producer stage 之後 hwm 由 2916 跌到 **1460 B**；
  加 1KB 後 hwm **2468 B**（boot heap 4643→3619、claim 後 20963）。其他 hwm：
  player_loop1008、read_loop1376、decode_loop7048、player_mix1944、lcd_out1580。
- **新 `tools/accept_player_flow.py`**（驗收腳本；前置：已 claim、板喺 media page、
  `/data/media/playtest.raw` 2f fps1 + SD 三 fixture）。實機最後 build
  **app `231bb619`**、fw `v0.1.0-68-g10cda715-dirty`、3,369,280 B、sha `175fe602…ecb1`：
  **ACCEPT PASS（rc=0）**：
  - board on media page、errors0、prestaged==pages_done
  - sdclip320.avi done4/4、sdseq320 done3/3、snow320.raw done4/4 → 全部返 media errors0
  - slow `/data` playtest.raw：0.34／0.72／1.13s samples 都 busy1、`lv_n=9904` 唔郁
    → VBTN back：busy0 err0 done1<2 → 返 media errors0
  - back 後 replay sdseq done3/3 err0
  - rt 26 tasks：有 `lcd_out`、冇 `lcd_dispatch`；lvgl/read/decode/player/mix loops 齊
  - hwm：lvgl2468、player1008、read1376、decode7048、mix1944、lcd_out1580
  - heap：boot3619、claim 後20963、h_dma20351、h_ps7431892
- **DISPPIPE**（單 loop 後）：mode0 20 pages 49.4 pages/s、mode1 49.9、drops0 fail0。
- 現時板 state：**page=media、errors0、prestaged==pages_done**；`/data/media/playtest.raw`
  + SD 三 fixture 在；`/ui/action` 係 `page.enter media`（無害）。
- 已知界線（fullscreen flow 驗收範圍）：`player_mix_task` 仍係 fullscreen pass-through（冇
  UI overlay 合成）；封面＝existing media page（清單，冇縮圖／冇預播）；backend 舊 stage
  code 仍留畀 pixel path；`render_task` pixel 分支唔受影響（只改 display-only 分支）。
- data：`modules/lab/data/jpeg_bench/result-acceptance-20261227.json`。

<a id="7-988"></a>

### 7.988 2026-12-27 清 stage fork：pixel 同 display-only 共用一份 `nc_disp_stage_chain`

接 §7.987：用家指出 pixel 同 display-only 應該係獨立兩條路，唔應該為「唔影響舊 code」留
一條 fallback／fork。今次清走：

- **新 `sw/tft/nc_disp_stage_chain.c/.h`**：唯一 stage chain builder（driver.json
  TFT.pipeline）＋PSRAM stage pool＋mutex＋OSD overlay。
  - pixel LCD：`render_task/nc_display_backend.c` 嘅 `nc_display_stage_apply()` wrapper
    呼叫它（`lcd_encode` band path 不變）；
  - display-only：`lvgl_task` `page_send()` 直接呼叫它。
- **刪除重覆**：
  - render backend 內 `s_stage_pool`／`build_stage_chain`／`stage_kind_name`／stage_desc 等；
  - `lvgl_task/nc_disp_pipeline.c/.h`（連 CMake source）；
  - `NC_DISP_JOB_PRESTAGED` flag／`job.flags` 同所有 fallback 分支。
- **流程**：
  - display-only `page_send()`：`nc_disp_stage_chain_ready()` → build bf → apply chain →
    `job.fmt=bf.fmt`、`prep_us`；未 ready 直接 drop（唔再 fallback）。
  - `nc_display_backend_stage()`：只 validate＋forward（stage_us=job.prep_us）；
    `nc_display_backend_step()`（serial 對照）只 validate＋submit。
  - pixel `lcd_encode`：仍然經 `nc_display_stage_apply()`→shared chain，band 流程不變。
  - `nc_disp_stage_chain_init()` 喺 backend boot（tft init 後）叫；desc 由 shared chain 出。
- tft CMake 加 `config` PRIV_REQUIRES＋新 source。Image **−1136 B**；boot heap
  3619→**6531**（stage pool 由 internal BSS 搬 PSRAM；claim 後 **23875**、h_dma 19163）。

**驗收（CP-F tests build、app `12a7f2a5`、fw `v0.1.0-69-ge66b3857-dirty`、
3,368,144 B、sha `4f20bf6e…f483`）**
- `tools/accept_player_flow.py` → **ACCEPT PASS**：page media errors0；
  prestaged==pages_done；SD avi4/4 seq3/3 raw4/4；`/data` 播放 `lv_n=3542` 凍結；
  back busy0 done1、返 media；replay OK；rt 26 tasks、只有 lcd_out。
- DISPPIPE：mode0 20 pages **50.2 pages/s**、mode1 49.8、drops0 fail0。
- hwm：lvgl2320、lcd_out1552、decode7192、player1020、read1560、mix1948。
- pixel compile check：`python3 make.py build ESP32-S3-Matrix --no-doctor` rc0、
  +496 B（但 Matrix 冇 LCD，pixel LCD `lcd_encode` branch 未 compile 到；冇 default
  project 同時 pixel＋LCD，所以呢段只做源碼一致性檢查）。
- host tests 全過；status pages check OK。
- **未做**：色彩格式單一來源＋decoder auto-match（565／888／666）；overlay 合成；
  封面縮圖。
- data：`modules/lab/data/jpeg_bench/result-stageunify-20261227.json`。

<a id="7-989"></a>

### 7.989 2026-12-27 修動態選單焦點：home 顯示 8 行但 nav[] 只 7 → 旋鈕去唔到「媒體播放」

用家：「可選的位置不會隨着選單自動增多；UI 睇到多咗，但旋鈕去唔到媒體播放」。

- **Root cause**：`home.json` 有 8 個 `row_*` on_press widgets（…row_settings＋**row_media**），
  但 `nav[]` 只列 7 個；`load_nav()` 只讀 explicit nav → `s_nnav=7`。
  UI 畫到 8 行，但 focus 最多 index6；所以旋鈕永遠去唔到 row_media。
  （`ui.pages.count` 同 pages_count_txt 本身係 dynamic：page=9，text 已經係9。）
- **Fix（generic）**：
  - `nc_ui_spec.c load_nav()`：page 有 `nav_auto_rows:true` → 將 **所有未列嘅 `row_*`
    widget** 按 build 次序自動補入 `s_nav`（explicit nav 項目優先，動態 rows 跟後）。
    以後再加 row 唔使再手改 nav[]。
  - `home.json` 加 `"nav_auto_rows": true`。
  - `UI_MAX_NAV` **12→32**（media list 等動態 items 多啲都唔會爆 nav）。
- `ui_spec.py check` → **PASS 9 pages 0 err 0 warn**。
- **真機（app `bc78ba63`、fw `v0.1.0-70-gcfa2cbeb-dirty`、3,368,544 B、
  sha `f52a791a…6489`）**：
  - Before: page home nav7 focus6 row_settings scroll_y168。
  - After: page home **nav8** focus0 row_pixel_controller errors0 pages9 widgets11。
  - 注入 0x1401 `enc_delta +7` → **focus7 / focus_id=row_media / scroll_y167** errors0。
  - 注入 VBTN id1 confirm → **page media**（nav5＝3 SD items＋2 buttons）errors0。
  - VBTN id0 back → **home nav8 focus7 row_media scroll_y170** errors0（focus 記憶保持）。
  - heap boot 6479 → claim 後 23823；rst3；26 tasks；板最後停喺 home focus row_media。
- data：`modules/lab/data/jpeg_bench/result-navfix-20261227.json`。

<a id="7-990"></a>

### 7.990 2026-12-27 再收：首頁 nav 完全自動（nav[] 清空；任何 on_press widget 自動可選）

用家再問：可否真係動態，唔好要維護太多「位置」？→ 再做深一層：

- `remember_widget()` 記低每個 widget 有冇 `on_press`（`s_widget_press[]`）。
- `load_nav()` 嘅 `nav_auto_rows:true` 改為：**所有有 on_press 嘅 widget** 未喺 nav
  就按 build 次序自動補入，**唔再靠 `row_*` 命名**。
- `home.json` 嘅 **`nav[]` 清空**（`"nav": []`）＋`nav_auto_rows:true`：8 個 on_press
  row 全部自動成為 focus 位置；以後加 row 只需加 widget，唔使再改 nav／改名。
- 其他 page 冇開 `nav_auto_rows`，佢哋嘅 explicit nav／edit ordering 不變。
- UI baseline 更新；`ui_spec.py check` PASS、host tests 全過。

**真機（app `85cb2ce1`、fw `v0.1.0-71-g34ffb71b-dirty`、3,368,112 B、
sha `ffe97de4…5b77`）**
- Home：`nav=8`（雖然 JSON `nav:[]`）、focus0 row_pixel_controller、errors0。
- 注入 enc_delta +7 → focus7 **row_media**、scroll_y136、errors0。
- confirm → **page media**（nav5＝3 SD items＋2 buttons）、errors0；back → home
  nav8 focus7 row_media scroll_y170、errors0。
- heap boot6383 → claim 後23727；h_dma19015；h_ps7396140；rst3。
- 板最後停喺 **home、focus row_media**。
- data：`modules/lab/data/jpeg_bench/result-navfix2-20261227.json`。

<a id="7-991"></a>

### 7.991 2026-12-28 WebMaster 續整理：catalog 同步、#flash project flags、結構化 config、build→燒錄

**用家方向**：繼續整理網頁工具（`#flash`、`ports/project`）；記得之前有個 `.json`
決定 LV（TFT/LVGL）／WiFi 會唔會寫入 firmware。用家揀齊四項：同步 WebMaster ports
副本、`#flash` 顯示 LV/wifi 開關、結構化 project config 編輯、build 完自動帶去燒錄。

**① catalog 同步**
- `POST /api/build/catalog/sync {confirm:true}` 由主程式 `ports/` 快照入
  `web_tools/webmaster/catalog/ports/`：**14 板／14 project／224 檔**；14 個
  `tasks.json` 帶入 12/26 新增的 4 個 player task（每個 project 11 個 task）；
  `project.json` 的 display／pixel／wifi flag 不變；`sourceChanged=false`。主程式
  `ports/` 未被改。最終 `meta.capturedAt=2026-12-28T12:12:13+0800`、treeHash 對齊
  主程式（`daff47ea…3eb52`）。測試後再 sync 一次還原測試期間的改動。

**② `#flash` 頁顯示 project 的 LVGL／WiFi／pixel 開關**
- `index.html` 的 `#flashSourceCard` 加 `#flashProjectFlagsRow`：
  `#flashFlagDisplay`（LVGL）、`#flashFlagWifi`、`#flashFlagPixel`、`#flashFlagsHint`。
- `63-flow.js` 新 `refreshProjectFlags()`：跟 `#flashBoard`／`#flashProject` 讀
  `GET /api/build/catalog/project` → `projectJson.{display,pixel,wifi}`；on＝
  `chip led`（「LVGL 開／WiFi 開／pixel 開」）、off＝「關」；hint 講明只讀、
  改 flag 去「建立固件」→ 0b Project 細節設定再 Build。board/project 切換、
  `project.json` 儲存（經 build-info）、catalog sync 都會 refresh。
- 真 UI：Matrix default＝LVGL 關／WiFi 關／pixel 開；切 CP-F＝LVGL 開／WiFi 開／
  pixel 關；把 Matrix project.json wifi 設 true 儲存後 `#flashFlagWifi` 變「WiFi 開」、
  `#structWifiHint` 的 amber 警告消失（之後已 sync 還原）。

**③ 結構化 project config（tasks／WiFi／GPIO）**
- 新 `web_tools/webmaster/project_config.py`：對齊 firmware parser 驗證，回 warnings
  或 raise ValueError（API 400）。
  - tasks.json：version 1；tasks array／最多 20 條；name 非空 <24 bytes／唔重複；
    level -2..7；prio 1..6；watchdog bool；affinity [0/1,0/1] 且唔可以 [1,1]；
    缺 level／缺 affinity／缺標準 task／非標準 task 回 warning（11 個標準名：
    render／pixel_encode／pixel_paint／pixel_effect／lvgl／trigger／schedule／
    player／player_read／player_decode／player_mix）；顯式 version:null 都拒。
  - network.json（WiFi）：enable bool 或 0/1；mode sta／ap；timeout_s 1..600；
    STA ssid <=32／ssid_pw/password <=64 bytes；AP ssid <=31／密碼 <=63 bytes
    （AP 密碼 1–7 bytes warning 會變開放熱點、AP 唔用 credentials）；
    credentials[] 基本驗＋>10 組／缺 key warning；bool enable warning（UI 只讀
    number，表單一律寫 1／0）；`project.json wifi=false` 時 warning「未編入，
    enable=1 只會 off_compile」；STA enable=1 但冇 ssid／credentials 警告。
  - hardware.json：GPIO scalar -1..54／null；ETH 及 SDIO sck/cmd（get_int）唔收
    null；SDIO/I80 data array 支援 -1 稀疏（SDIO 最多 4、SPI 最多 8）；
    ETH.GPIO.spi index -1..8；section enable bool/0/1、list 上限（PIN 16／SPI 2／
    I80 2／ENC 2／RMT 8…）；ENC a/b、TFT cs、SPI sck/mosi/data、I80 data、RMT gpio
    軟提示、TFT.bus 引用、I2C sda≠scl；chip-aware pin 上限（S3≤48／C3≤21／P4≤54）；
    I80 data ≤16；USB／I2S／XL9555 enable=1 未型別化 hint；重複 GPIO 警告
    （SPI mosi＝data[0] alias、UART tx==rx 半雙工唔誤報）。
- `web_catalog.write_project_file` 對上述三份檔呼叫 validator；成功回
  `{path,size,warnings}`；raw 編輯器 `62-catalog.js` 亦顯示 warnings；結構化表單
  儲存走既有 `POST /api/build/catalog/project/file`（只寫網頁副本）。
- 新 `static/js/62-config.js`（`ProjectConfigUI`；載入次序 62-catalog →
  62-config → 63-flow）：`#projCatalogCard` 加「結構化設定」與 `#structKind`
  （tasks／WiFi／GPIO mapping）：
  - tasks：`#structTaskRows` 逐 task：level select、affinity select
    （唔跑/core0/core1）、prio 1..6、watchdog；name 唯讀；保留未寫欄位等。
  - WiFi：`#structWifiEnable`／`#structWifiMode`／`#structWifiSsid`／
    `#structWifiPw`／`#structWifiTimeout`；顯示 project wifi flag 警告。
  - hardware：`#structHwSections` 每 section enable checkbox＋GPIO 輸入
    （GPIO object/scalar、RMT.gpio、I80 data/wr/dc/cs）、null/-1 提示、未型別化/
    重複提醒；`#structHwWarn`。
  - 儲存前 client validation（例如 ssid UTF-8 >32 bytes、GPIO 99）＋server 再驗；
    raw 儲存 dispatch `espwm:project-file-saved`、catalog sync dispatch
    `espwm:catalog-synced`，結構化表單跟住 reload。
- 真 UI 驗證（Windows，server 經 `/api/server/restart` 重啟＋reload）：
  - Matrix tasks 11 行；hardware 12 section／32 GPIO 欄；WiFi enable=false、
    mode=sta、timeout=60；raw 檔案可繼續編輯。AP 密碼／bool enable／chip 上限等
    規則由 unit tests 覆蓋（見下）。
  - 改 ssid 11 個中文字（33 bytes）→ client「ssid 最多 32 bytes」；I2C scl=99 →
    「要係 -1..54 整數」（input 標紅）；合法儲存 tasks／network／hardware 成功；
    hardware USB 未型別化 warning 顯示「已儲存（有提醒）」。API 直測 invalid
    tasks affinity [1,1] → HTTP 400。所有測試改動已由 catalog sync 還原。

**④ Build 成功自動帶去燒錄**
- `61-build.js` pollBuildOnce 成功後 dispatch `espwm:build-done`（detail=result）。
- `63-flow.js` 聽事件：`setMode("flash")`、揀返 build 的 board/project、refresh
  flags/artifacts、找 `result.artifact` 對應項目、預選並自動 `useFlashArtifact()`
  載入 `state.fwFile`／`state.espFile`；hint「Build 完成 → 已帶到燒錄並預選 …」。
- 真 UI Build（Matrix default，auto→WSL）：job `b-1798430935642` **ok rc0、
  78.09 s、318 行、1,087,264 B**、artifact `web_tools/webmaster/builds/ESP32-S3-Matrix.bin`
  → UI 自動切「燒錄」、`#flowModeState=燒錄`、`#flashSourceState=已揀映像`、
  artifact select 最新項、`#fwInfo` sha256 `d41a810c…afa2de`、`#espFileInfo` 同步、
  `#btnOta` enabled、flags 顯示 Matrix（LVGL 關／WiFi 關／pixel 開）。**冇 OTA／
  flash**。

**測試／文件**
- 新 `tests/test_project_config.py`（tasks／network／hardware unit＋
  `write_project_file` integration）、`test_build_api.py`
  `test_catalog_structured_config_validation_api`、`test_frontend*.py` 新 ids／
  模組次序／事件鏈 assertions。
- 相關 pytest（project_config／build_api／web_catalog／frontend*）：
  **179 passed**；full pytest **551 passed／2 skipped／2 failed**（同一對舊
  `test_lvgl_studio` assertion：cp950 讀檔 / 舊 CP-F watchdog true 期望）＋
  **6 errors**（pytest tmp_path ACL，環境；非本次程式）；`node --check`
  61／62-catalog／62-config／63-flow 全過。
- Host suite（WSL `bash tools/hosttest/run_all.sh`）：**48/49**；唯一 FAIL 係
  `media_test` 編譯 `firmware/components/sw/player/nc_media.c:430` 的既有
  `-Werror=format-truncation`（今次冇改 firmware；同呢次 WebMaster 改動無關），
  其餘全 OK。
- 最終 server：`http://127.0.0.1:8011` 正常；`/api/build/info`
  `defaultBackend=wsl:Ubuntu`（`make`／`wsl:Ubuntu` 都 ok）、catalog
  `sourceChanged=false`。（以 Normal/Medium 完整性起，避免 workspace-write
  Low integrity 令 WSL probe 回 `Wsl/E_ACCESSDENIED`。）
- 更新 `web_tools/README.md`、`AGENTS.md` 頂部、`server.py /api/ai guided_flow`
  （project_file_save validation／project_flags）。

<a id="7-992"></a>

### 7.992 2026-12-28 project flags 拆 tft／lvgl／player（新播放器入 project 開關）

**用家**：新加嘅播放器要加入 project 開關；LVGL 同 TFT 應該分開。之前
`project.json` 只有單一 `display`（同時 gate TFT＋LVGL），新 `player` 功能亦未有
project flag（只靠 tasks.json level）。

**① 新 project flags／向後兼容**
- `tft` → `NC_TFT`：TFT 面板層＋display page ring＋render display backend；TFT-only
  可以冇 LVGL／player。
- `lvgl` → `NC_LVGL`：LVGL UI／`lvgl_task`（要 `tft=true`）。
- `player` → `NC_PLAYER`：`sw/player`＋`player_task`／`player_read_task`／
  `player_decode_task`／`player_mix_task`（要 `tft=true`；唔依賴 LVGL）。
- 舊 `display` 只喺新 `tft`／`lvgl` 都冇寫時 map `tft=lvgl=display`；builder、
  board.py、web_catalog 都兼容，WebMaster 寫入會 migrate 走 display。
- 14 個 main `ports/project/*/project.json` 明確列 `tft/lvgl/player/pixel/wifi`
  （CP-F tft/lvgl/player=true；其餘 false），用 `tools/json_fmt.py` canonical；
  catalog 已 sync。

**② firmware 分拆**
- top-level `firmware/CMakeLists.txt`：移除 `NC_DISPLAY`；新 `NC_TFT`／`NC_LVGL`／
  `NC_PLAYER`（default OFF）；`NC_LVGL`／`NC_PLAYER` 而 `NC_TFT=OFF` → `FATAL_ERROR`；
  `sdkconfig.display.defaults` 只 `NC_LVGL` append。
- `sw/tft` 只 `NC_TFT`；`sw/player` 若 `NC_LVGL OR NC_PLAYER`；`lvgl_task` 只
  `NC_LVGL`（跟 tasks.json -2）；`NC_PLAYER=OFF` 時所有 `player*_task` 唔加入（即使
  tasks level>=0）；`player` true 仍要 tasks player levels>=0 先真正編入（兩層閘）。
- 新 `sw/tft/nc_display_out.c`：由 `nc_lvgl_task.c` 抽出 display page ring（slot／
  queue／stats／hist／tick gap／external submit／drain／pause／`nc_display_pages_json`）；
  新 `nc_display_settings.c`：亮度 NVS `disp.bright`＋`nc_display_take_brightness`；
  headers 搬去 `sw/tft/include/`。`lvgl_task` 改用 ring producer API；OSD 仍留
  lvgl_task（`osd_settings_init` 在 display_start 登記 `disp.osd`；亮度 weak hook
  `nc_display_brightness_changed` 維持 `s_force_full_band`）。`nc_display_pages_json`
  由 tft 提供；TFT-only 冇 `nc_display_status_json`（main weak fallback `en=0`）。
- `render_task`：`if(NC_TFT)` include/link `idf::tft`、`NC_HAS_LCD=1`，唔再 link
  lvgl_task；display backend boot 加 `nc_display_ring_init()`（失敗 teardown）。
- `player_mix_task`：`PRIV_REQUIRES freertos task tft`（移除 lvgl_task）；加 weak
  `nc_ui_request_reload()` no-op（有 LVGL 時 strong override）。`player_task`：
  `REQUIRES task tft player`（移除 lvgl_task）。`player_mix`／`player` 用 tft ring。

**③ Builder／board／WebMaster**
- `tools/ncbuild/builder.py`：`_project_flags` 讀 5 flags＋legacy display；
  `_idf_args` 每次明確傳 `-DNC_TFT`／`-DNC_LVGL`／`-DNC_PLAYER`（唔再 `NC_DISPLAY`）；
  build dir `project_flags.json` marker：tft／lvgl／player 改變 → 自動 fresh。
- `tools/board.py`：allowlist 加 tft／lvgl／player，bool 檢查，lvgl／player 而
  tft=false → error；legacy display 照兼容。
- `web_catalog.py`：`PROJECT_FIELDS=tft,lvgl,player,pixel,wifi`；save／create／
  create_board 驗證 dependency、legacy display migrate；`get_project` 回 migrated。
  `server.py /api/ai` examples／project_flags 更新。
- UI：`#projTft`／`#projLvgl`／`#projPlayer`／`#projPixel`／`#projWifi`（新 project
  同名 `#newProj*`）；client＋server 拒 lvgl／player 而冇 tft；`#flash` chips 改
  `#flashFlagTft`／`#flashFlagLvgl`／`#flashFlagPlayer`／`#flashFlagWifi`／
  `#flashFlagPixel`。project file warnings 加 tasks vs project flag 兩層閘（lvgl=true
  但 lvgl_task -2；player=true 但所有 player tasks -2；反向旗開 task 都會 warn）。
- 真 UI（2026-12-28 reload）：Matrix＝TFT/LVGL/player/WiFi 關、pixel 開；CP-F＝TFT/
  LVGL/player/WiFi 開、pixel 關；build form CP-F 五個 checkbox 對；uncheck tft 而
  lvgl/player 開 → hint「lvgl／player 要 tft=true」且唔寫入。

**④ 驗證（CLI，WSL，IDF v6.1.1，全部 `--fresh`）**
- CP-F（tft+lvgl+player）：**ok rc=0、366 s、0x275490（2,576,528 B）**；
  CMake 見 `-DNC_TFT=ON -DNC_LVGL=ON -DNC_PLAYER=ON`；log
  `顯示：TFT 已加入建置（LVGL=ON、PLAYER=ON）`；player task objects 有 build。
- Matrix（tft/lvgl/player=false）：**ok rc=0、129 s、0x109000（1,085,440 B）**。
- 臨時 CP-F-NoLvgl（`tft=true、lvgl=false、player=true`）：**ok rc=0、94 s、
  0x1957c0（1,660,864 B，60% free）**——證明 TFT＋player 唔使 LVGL；temp project
  已刪。
- WebMaster full pytest：**575 passed／2 skipped／2 failed**（同一對舊
  `test_lvgl_studio`：renderdock cp950 讀檔／CP-F watchdog true 期望）；兩個 static
  test 已跟 ring API 更新（`nc_display_ring_claim_slot()`、新 slice marker）；
  新 `tests/test_project_flags.py`（builder new flags／legacy display／NC_TFT 等 args／
  flag marker fresh）＋ project_catalog dependency tests。
- Host suite：**48/49**；唯一 `media_test` 係既有 `nc_media.c:430`
  `-Werror=format-truncation`（同今次改動無關）；`portgen_test` 初次因新
  project.json 未 canonical fail，json_fmt 後 PASS。
- `node --check` 改動 JS OK；`git diff --check` OK。**冇 OTA／flash**。

<a id="7-993"></a>

### 7.993 2026-12-29 WebMaster 固件建立頁 UI 重整（Step 1／2／3＋管理面板＋分頁）

**用家**：`/ui-ux-pro-max`「繼續重整 #flash 固件頁；有些區塊邏輯不好，UI／UX 混亂、
不夠流暢；例如剛才選的『新增版型』位置和其他地方可能重疊，功能有但理解成本太高。」

**① 資訊架構**
- `#flowBuild` 頂部新增 `#buildSteps` 三步驟 pill（1 版型／Project → 2 Project 設定 →
  3 Build 與結果）；原本 Build 卡拆成：
  - **Step 1 `#buildCard`**：版型／project 選擇、建置選項、環境、backend、catalog 來源、
    「＋ 新增版型」／「＋ 新增 project」管理列。
  - **Step 2 `#projCatalogCard`**：Project 設定三分頁（見下）。
  - **Step 3 `#buildRunCard`**：`#buildState`、`#btnBuild`／`#btnBuildOta`、
    `buildProgress`／`buildLog`／`buildArtifact` 全部搬入呢張卡。
- 「新增版型」`#newBoardCard` 同「新增 project」`#newProjectCard` 由原本常駐多張卡／
  堆疊表單，改成 Step 1 管理列下面的 `.manage-card`，**預設 `.hidden`**；按
  `#btnToggleNewBoard`／`#btnToggleNewProject` 展開，`aria-expanded` 同步，
  `61-build.js` 的 `toggleManage(panelSel, btn)` 係 accordion（開一個自動收另一個，
  另一粒掣同時 `aria-expanded=false` 取消 active）、開完 scrollIntoView
  （跟 `prefers-reduced-motion`）。舊表單 id／建立 API／catalog refresh 全部保留，
  只係位置搬出 Project 設定卡，唔再同分頁內容重疊。
- Step 2 改 `#projTabs`（`role=tablist`）：`#projTabBtnFeatures`（功能開關，預設）／
  `#projTabBtnStructured`（結構化設定）／`#projTabBtnRaw`（原始檔案），對應
  `#projPaneFeatures`／`#projPaneStructured`／`#projPaneRaw`；`62-catalog.js` 新
  `setProjTab()` toggle `.hidden`／`.active`／`aria-selected`／`tabindex`，左右方向鍵
  可切換。舊分頁／卡內所有欄位、儲存 API、`62-config.js` 行為不變。
- CSS：加 `.flow-steps`／`.fs-item`／`.manage-row`／`.manage-card`／`.proj-tabs`／
  `.proj-tab`／`.proj-pane`／`.form-hint`；`.grid2 > *`／`.grid3 > *` `min-width:0`；
  `.field select`／`input` 100% 寬、`.field .sel` 取消 240px 上限（板名唔再被截）。
- copy 全部對齊新步驟（`Step 1 揀版型／Project`、`再按 Step 3 Build`、
  `『原始檔案』分頁`、`Step 2『功能開關』`）；`63-flow.js` 的 build／flash hint 改
  流程式描述（build 完成自動帶去燒錄並預選新映像）。
- Step 3 產物 chip：初始由無標籤「—」改「產物：未建置」；build 完成後顯示
  `產物：<artifact> · <size>`，加 `.chip.build-artifact` ellipsis 避免長路徑撐爆
  button row。Build 卡「重新讀取」按鈕加文字。
- 保留既有 DOM id／API／`make.py build` 文案／`#buildCard` 入面 flash section
  的測試契約；script cache-bust `20261229a`。

**② 測試**
- `tests/test_frontend_build.py`：`FIRMWARE_LAYOUT_IDS` 加入新 ids 並驗唯一；
  新 test `test_build_flow_has_clear_steps_and_contextual_manage_panels`
  （三步標題／manage hidden／Build 動作住 Step 3／artifact chip／`toggleManage`＋
  reduced-motion＋accordion）、
  `test_project_settings_use_tabs_and_move_new_project_out`（tablist／panes／
  `newProjName` 已搬離 Project 設定／`setProjTab`）。`test_frontend_build.py`＋
  `test_frontend.py`：**135 passed**。
- 真瀏覽器 reload（`20261229a`）：預設 build mode 見三步驟 pill；Step 1／2／3 順序
  `top≈368／804／1241`；兩個 manage card 預設 hidden、`aria-expanded=false`；
  展開新版型→ aria-expanded=true、收起→ false；展開新增 project→ 另一張已收、
  模板 default flags 同步（accordion）；再開新版型→ project 自動收起；
  分頁 features（預設）→ structured（tasks 讀到、`structHint`
  ok）→ raw（`data/config/system.json` 1,686 chars）→ 左右鍵切換 active focus；
  最後還原 features＋兩個面板收起。截圖存 `artifacts/ui-after-*.png`（唔 commit）。
- WebMaster full pytest：**589 passed／2 skipped／2 failed**（同一對舊
  `test_lvgl_studio`：renderdock cp950 讀檔／CP-F watchdog true 期望）；相比上次
  575 passed 多 14 個新 frontend assertions／params。
- 靜態：`node --check` 61-build／62-catalog／62-config／63-flow／64-board 全 OK；
  flash section 154 個 id 無重複、div 150/150 平衡。

**③ 未做**：冇改任何 server API／firmware；冇 OTA／flash；未 push。

<a id="7-994"></a>

### 7.994 2026-12-29 WebMaster：移除 seed 欄位，runtime 設定層自動推導

**用家**：問完 `seed`（`hardware, system, network, tasks, resources, driver`）後
定案——呢啲能力大部分係系統本身必定有（除 WiFi；而 WiFi 已在上面 flags 揀咗），
所以 `seed` 唔應該要用户逐層記錄／填，應該預設有、唔好干擾用户。

**① 實作**
- `web_tools/webmaster/web_catalog.py`：
  - 新增 `SEED_ORDER`＋`project_seed_names(pdir)`：由 `data/config/*.json` 實際
    檔案推導 layer 清單（hardware／system／network／tasks／resources／driver 次序，
    其他 `.json` 排在後）。seed manifest 仍然寫入 project.json 作相容 metadata，
    但唔再由人填、亦唔會影響 build（firmware CMake 照舊逐個嵌入實際檔案）。
  - `scan_ports()`／`get_project()` 回傳推導的 seed；`save_project()` 每次寫入
    project.json 前重算 seed；`create_project()`（WebMaster 新增 project）同
    `create_board()`（新版型附帶 default project）同樣自動帶入。
  - `PROJECT_EDIT_KEYS` 移除 `seed`：save API patch 帶 `seed` → 400；其他 flags／
    `display` legacy map／project file API 不變。
- UI：Step 2「功能開關」分頁移除 `#projSeed`（文字輸入），加唯讀提示
  `#projSeedAutoHint`：「Runtime 設定層會按 project 的 data/config 自動帶入…毋須
  逐層填；WiFi／TFT 等能力由上面的 flags 控制」。`62-catalog.js` 唔再讀／送 seed，
  cache-bust `62-catalog.js?v=20261229b`；功能開關只剩 tft／lvgl／player／pixel／wifi
  五個 checkbox。
- 冇改 firmware／CMake／其餘 API；`tools/board.py` 對主程式 project.json seed
  的驗證不變（主程式 14 個 project.json 本身已一致，未改）。

**② 驗證**
- 前端＋catalog/api pytest：`tests/test_build_api.py`＋`tests/test_web_catalog.py`＋
  `tests/test_frontend_build.py` **169 passed**。更新：
  `test_build_api` 儲存 flags 後 assert `pj["seed"] == ["system"]`（fake project
  實際只有 system.json），patch seed → 400；`test_web_catalog` get 回推導 seed、
  save 唔再送 seed 且 project.json 自動寫回 `["system"]`、source 保持舊 `["hardware"]`、
  新增 project seed 自動、patch seed 被拒；新 frontend test
  `test_seed_is_automatic_and_not_user_input`（冇 `#projSeed`／`projSeed` JS 引用、
  有 `#projSeedAutoHint`）。`test_build_api`＋`test_web_catalog`＋`test_frontend_build`
  合計 **169 passed**。
- 真瀏覽器 reload（server restart 後）：build mode Step 2 功能開關見五個 flag、
  冇 seed 輸入、`#projSeedAutoHint` 顯示；`62-catalog.js?v=20261229b`；按
  「儲存 project.json」成功 hint「已儲存到 WebMaster 副本；再按 Step 3 Build…」。
  測試儲存令副本 formatting 唔同（seed array 展開）→ `sourceChanged=true`；已
  `git restore` 還原 `catalog/meta.json`＋該 project.json，API 回 `sourceChanged=false`。
  截圖 `artifacts/ui-after-seed-auto.png`（唔 commit）。
- 全 WebMaster pytest：**590 passed／2 skipped／2 failed**（同一對舊
  `test_lvgl_studio`：renderdock cp950／watchdog 舊期望）；`node --check` 62-catalog OK。

<a id="7-995"></a>

### 7.995 2026-12-29 WebMaster：Step 2 與「新增 project」UX 重疊整理

**用家**：`/ui-ux-pro-max`「呢度（Step 2 · Project 設定，功能開關／project 名稱／
儲存）同『新增 project』係咪重疊？我在呢度設定咗，仲有必要新增？」——兩邊都有
tft／lvgl／player／pixel／wifi 五個 flags checkbox，令人以為改 flag 等於要另開
project，理解成本高。

**UX 判斷**：兩者**語意上唔重疊，但介面重疊**——
- Step 2 = 改「目前所選 project」嘅設定（只寫該 project 嘅 WebMaster 副本）。
- 新增 project = 由同一塊板嘅模板 copy 一個新 project（保留原本）；係「想做另一個
  變體」先用，唔係改 flag 嘅必要步驟。
- 問題根源：新增表單重複一組 flags、兩處都冇講清楚 scope／handoff，所以睇落好似
  同一件事做兩次。

**① 實作**
- `#newProjectCard`：移除重複 flags checkbox（`#newProjTft`／`#newProjLvgl`／
  `#newProjPlayer`／`#newProjPixel`／`#newProjWifi`），只留 `#newProjName`＋
  `#newProjTemplate`（預設目前 project）＋`#btnProjCreate`。copy 改「由同一塊板
  模板複製一份新 project（連功能開關 flags 同 data/config）；唔改原本 project 或
  主程式；建立後自動揀選，再到 Step 2 改功能開關」。
- `62-catalog.js`：`renderDetails()` 唔再同步 `newProj*` flags；`createProject()`
  唔再讀／送 `fields`，POST body 只有 `{board,name,template,confirm:true}`。
  建立成功後：`BuildApi.loadInfo(true)` → 設 `#buildProject` 為新名 → dispatch
  change → `setProjTab("features")` → 按 `#btnToggleNewProject`（aria-expanded=true）
  收合 panel；成功 hint「已新增 … 並自動揀選；已帶到 Step 2『功能開關』」。
  新增 confirm 文案亦講明 flags、data/config 一齊 copy，原本 project／主程式唔改。
- Step 2 scope 文案：`projCatalogHint`「只改所選 project 的 WebMaster ports 副本…」；
  `projSaveHint`「只儲存到所選 project（WebMaster 副本）；要保留原本另開新變體，
  先用 Step 1『＋ 新增 project』」。功能開關 label 改「所選 project 的 build flags」。
  唯一改 flags 嘅地方＝Step 2；「新增 project」＝命名＋複製模板。
- Server API 不變：`/api/build/catalog/project/new` 仍接受 optional `fields`
  （工具／舊 caller 兼容）；UI 唔再送。cache-bust `62-catalog.js?v=20261229c`。

**② 測試**
- `test_frontend_build.py`：`GUIDED_FLOW_IDS` 移除 5 個 `newProj*` id；
  `test_project_flag_form_separates_tft_lvgl_player_and_legacy_display` 改為 Step 2
  有五個 flags、新增表單冇任何 flag 輸入；新
  `test_new_project_is_clone_only_and_hands_off_to_step2`（panel 只有名稱／模板／
  建立掣、copy 提 Step 2、`createProject()` 唔提 `newProj*`／`fields`、有
  `setProjTab("features")`＋自動收合）。`test_frontend_build.py`＋`test_frontend.py`：
  **132 passed**。
- 真瀏覽器 reload：Step 2 features 正常、五個 flags；開「＋ 新增 project」只見名稱
  ＋模板（default 目前 project）＋建立掣、零 flags；填 `UiDemo-Copy` 建立 → 自動
  `#buildProject=UiDemo-Copy`、panel hidden／aria-expanded=false、active tab
  「功能開關」、pane features 可見、flags 跟模板（pixel=true 其餘 false）、
  hint 顯示。之後已刪除測試 project 目錄＋`git restore catalog/meta.json`，
  `sourceChanged=false`、14 projects。截圖
  `artifacts/ui-after-newproject-simplified.png`、`ui-after-newproject-handoff.png`
  （唔 commit）。
- 全 WebMaster pytest：**586 passed／2 skipped／2 failed**（同一對舊
  `test_lvgl_studio`：renderdock cp950／watchdog 舊期望；比上次 590 少 4 個係
  GUIDED_FLOW_IDS 移除 5 個 parametrized id＋新增 1 個 frontend test）。

**③ 未做**：冇改 server API／firmware／CMake；冇 OTA／flash；未 push。

<a id="7-996"></a>

### 7.996 2026-12-29 WebMaster：project flags → tasks.json level 聯動

**用家**：「做少少聯動——例如 pixel 預設關閉時你幫我結構化設定都關閉；但當我
選取咗之後，順便幫我把它們轉為 -1 或者正常 level。」

**UX 決定**
- Step 2 功能開關唔再只改 project.json、要另外去結構化設定改 tasks：儲存 flags
  時 server 順便更新同一個 project 的 `data/config/tasks.json` level。
- Mapping：
  - `pixel` ↔ `pixel_encode_task`／`pixel_paint_task`／`pixel_effect_task`
  - `lvgl` ↔ `lvgl_task`
  - `player` ↔ `player_task`／`player_read_task`／`player_decode_task`／`player_mix_task`
  - `render_task` ↔ `tft OR pixel`（pixel 輸出唔一定要 TFT；Matrix pixel=true、tft=false
    有 render_task=4；tft 開 pixel 關都保持 render_task=4）
- 規則：flag 關 → 對應 task level=-2（唔編入）；flag 開 → 原本 -2 才轉 4（正常
  運行；已手動設 -1／>=0 保留，不覆蓋）；只喺 flag 真正改變時觸發（只改 wifi
  唔碰 tasks）；其他 task、affinity／prio／watchdog 不變；tasks.json 唔存在／壞
  就唔改。WiFi flag 只 gate build，network.json 的 enable／SSID 仍由用戶自己設。

**① 實作**
- `web_catalog.py`：
  - 新 `TASK_SYNC_ON_LEVEL=4`／`TASK_SYNC_OFF_LEVEL=-2`／`TASK_SYNC_GROUPS`；
  - 新 `sync_tasks_with_project_flags(pdir, before, after) -> [{name,from,to}]`，
    讀 tasks.json、逐個 flag group 比較 before／after、改 level、寫回；
  - `save_project()`：migrate 後記低 before flags；validate 後寫 project.json；
    after flags → sync；save response 加 `taskSync` 陣列（無 tasks 檔＝[]）。
- UI：
  - `#projFlagSyncHint`（features pane）寫明 mapping／-2↔4／-1 保留。
  - `62-catalog.js` saveProject 讀 `r.data.taskSync`：toast／log 寫聯動；
    `#projSaveHint` 顯示「已儲存所選 project；tasks.json 已聯動：render_task、
    pixel_* → level 4／-2。再按 Step 3 Build…」；dispatch
    `espwm:project-file-saved`（detail.path=`data/config/tasks.json`），令
    62-config 若正在看 tasks 會 reload 最新 level。cache-bust `62-catalog.js?v=20261229d`。
- API 兼容：其他 fields／display／file API 不變；`taskSync` 係新增 response 欄位。

**② 測試**
- `tests/test_web_catalog.py` 新
  `test_save_project_syncs_task_levels_with_flag_changes`：pixel 關→開（pixel_*＋
  render -2→4，affinity／prio 保留、trigger／lvgl 不受影響）；pixel 關但 tft 開
  （pixel_*→-2、render 保持 4）；tft 關（render→-2）；原本 -1 開 flag 時保留；
  -1→關→-2、再開→4；只改 wifi → taskSync=[]。舊 `test_get_and_save...` 加
  `taskSync == []`（冇 tasks.json）。
- `tests/test_frontend_build.py` 新
  `test_flag_save_syncs_tasks_ui_and_reloads_structured_tab`；`FIRMWARE_LAYOUT_IDS`
  加 `projFlagSyncHint`。frontend 兩檔：**134 passed**。
- 全 WebMaster pytest：**589 passed／2 skipped／2 failed**（同一對舊
  `test_lvgl_studio`：renderdock cp950／watchdog 舊期望；比上次 586 多 3 個：
  web_catalog 新 test、frontend 新 test、新 layout id param）。
- 真瀏覽器（Matrix，default project，pixel 預設 true／tasks 4）：
  1) pixel 取消＋儲存 → hint「tasks.json 已聯動：render_task、pixel_encode_task、
     pixel_paint_task、pixel_effect_task → level -2」；開結構化設定 → 四個 task
     真係 -2；
  2) pixel 再勾＋儲存 → hint「… → level 4」；結構化設定四個 task 係 4。
     Matrix catalog project.json／tasks.json 測試後已 `git restore`；meta 用
     `_refresh_catalog_meta()` 重算。
- 期間使用者正用 CP-F 做 pixel=true＋pixel tasks=-1 的 build（job b-1798513096641，
  492 s ok）；等 build 完成先 restart server，**冇覆蓋使用者 CP-F catalog 修改**
  （CP-F project.json／tasks.json 保持其修改；sourceChanged=true）。
- `node --check` 62-catalog、status_pages check、`git diff --check` OK。

**③ 未做**：冇改 firmware／CMake；冇 OTA／flash；未 push。

<a id="7-997"></a>

### 7.997 2026-12-29 WebMaster OTA 中斷自動清理、APPLY 自動重連、完整更新掣

**用家**：另一個地點／另一塊板上次 OTA 可能被中斷，之後按 OTA 好像冇更新；
而且現在只有「開始 OTA」一個掣，有時可能要完整更新（bootloader＋分割表＋app）。

**① 實作**
- `web_tools/webmaster/ota.py`：
  - 新 `query_state()`（0x221A）／`abort_session()`（0x2205）／`reset_session()`；
    OTA BEGIN 之前先查 STATE，見到上次殘留 writing／verified session 自動送
    OTA_ABORT 清走；BEGIN 若仍回 `err_begin_partition_conflict` 會清一次再重試。
  - BEGIN timeout 跟影像大小估算（`max(30, 10 + size/100000)`）；ACK 遲到但
    STATE 已 writing／verified 當作已開始；回傳 notes（UI terminal 顯示自動清理）。
- `web_tools/webmaster/sim.py`：SimLink 支援 0x221A／0x2205；未 ABORT 的
  BEGIN 會回 `err_begin_partition_conflict`，令中斷情境可自動化測試。
- `web_tools/webmaster/server.py`：
  - `POST /api/firmware` 成功 APPLY 後即刻放低 link，令 UI 確實知道要重連；
    OTA 自動清理訊息經 activity/terminal 廣播。
  - 新 `POST /api/flash/full?path=<artifact .bin>`：解析 WebMaster build folder
    的 `flash_args`，一次過用 esptool 寫 bootloader／分割表／ota_data_initial／
    app；只准 `web_tools/webmaster/builds/` 的 WebMaster build，缺檔／path
    traversal 明示 400，不靜默漏燒。完成後放開序列埠再嘗試連返。
  - `/api/build/artifacts` item 加 `full`（有完整 flash 檔）。
- `web_tools/webmaster/flash.py`：`parse_flash_args()`／`build_full_cmd()`；
  支援 IDF 收集後攤平的檔案、--flash_mode/freq/size 選項；沿用 usb_reset 後
  watchdog_reset。
- 前端：
  - OTA APPLY 後用 `waitForReconnect()`（每秒查 `/api/info` → `/api/connect`，
    要 STATUS_GET 有回應才算好）自動重連；`state.lastPort` 記住最後連線 port，
    OTA／重啟期間板 port 短暫消失都唔會被下拉選單跳去 debug-console。
  - `#flashOtaPanel` 加第二個掣 `#btnFullFlash`「完整更新（bootloader＋分割表＋
    app）」＋ `#fullUpdateHint`／`#fullProgress*`／`#fullResult`；只對有完整
    flash 檔的 WebMaster build 啟用；自己上傳的單一 .bin 會清 artifact 標記。
    OTA 掣改字「開始 OTA（只更新 app）」＋加入自動清理提示。
  - 快取 bust 00-core／10-connection／60-flash／63-flow／75-shell = 20261229e。

**② 測試**
- pytest 針對 `test_ota.py`＋`test_flash.py`＋`test_frontend_build.py`：
  **147 passed**（新 test：Sim 中斷 session 自動 ABORT、完整更新 command／缺檔／
  traversal／sim 409、前端接線）。全套 WebMaster pytest：**602 passed／1 skipped／
  1 failed**（同 baseline 的舊 `test_lvgl_studio` watchdog 期望，非本次改動）。
- 真板（CP-F，經 WebMaster UI）：
  - 先以 quick command 留一個 4 KB 未完成 OTA session（state=writing），再在畫面
    按 OTA；terminal 顯示「偵測到上次殘留 session → 自動 ABORT 清理」，之後
    2712960 B OTA 15.47 s 成功（apply=false）。
  - OTA APPLY：15.78 s、applied=true；畫面自動重新連線、port 保持正確、板上
    firmware `v0.1.0-79-g7e3d88c8`；冇手動按「連線」。
  - 新映像（CP-F catalog：pixel=true、pixel_* tasks=-1）可 build（2,712,960 B、
    1.9 min）並 OTA 上板；status tasks 顯示 pixel_* 已編入但 level -1（預期）。
- `node --check` 五個改動 JS、`py_compile`、`git diff --check` OK。

**③ 未做**：完整更新掣只完成 command／API／UI 測試，未在真機 download mode
實燒（板在 app CDC 模式；要 BOOT／DFU 入 ROM 再揀 ROM port）；未改 firmware／
CMake；未 push（等用家同意）。

<a id="7-998"></a>

### 7.998 2026-12-29 CP-F 黑屏：msc=1 開機交 FAT 令 LVGL UI 起唔到；catalog 改 msc=0

**現象**：新 CP-F 映像 OTA 後屏幕黑；`status display` = en1／draws 20／fps 0，
但 `ui.spec=0, src=none, page="-", widgets=0`；`status storage` mode=usb。
五個 build flags（tft／lvgl／player／pixel／wifi）在 catalog 全部 true，唔係
選擇冇生效。

**根因／處理**
- CP-F catalog `data/config/system.json` 的 `usb0 msc=1`：開機時 USB host 先
  拿到 FAT，`/data/ui` 未載入，LVGL JSON spec 起唔到（返回 0 → 冇畫面）。
- 透過 WebMaster 接管 FAT（`file_mode=1`）後 UI 仍唔重試；reboot 又因 msc=1
  返 usb。改用 `msc=0` + reboot：mode=app、`ui.spec=1 / src=fat / page=home /
  draws=21`，屏幕正常。
- 已把 WebMaster catalog CP-F `system.json` `usb0 msc` 1→0（經 WebMaster
  project file API，格式跟 server 重寫），Build 38.3 s、OTA APPLY 16.69 s；
  commit 後再用 app Build 36.9 s、OTA APPLY 16.73 s，板上
  `fw=v0.1.0-81-g006d6b3a`、app `a9bf06d1`、mode app、`ui.spec=1 src=fat
  page=home`（draws 21）。
  USB 磁碟仍可 runtime 用 WebMaster「交還 FAT」交返 host；只係唔再開機自動交。
- `pixel_*` 三個 runtime task 保持 -1（已編入、runtime 關）：實驗設 level 4
  + reboot（msc=0）會令 `ui.spec` 再次變 0／黑屏；已 revert。所以「全部 flag
  true」≠「pixel tasks 4」；要 pixel 真正跑住仲要處理記憶體／初始化衝突。

**驗證**：device status（sys/storage/display）＋0x1005 tasks；catalog project
flags 全部 true；`node --check`、`git diff --check`、status_pages check OK。

<a id="7-999"></a>

### 7.999 2026-12-29 CP-F 黑屏真因：pixel=true 嘅預設 I80 lane 搶 TFT SPI GPIO14

- 用家確認「黑屏（有背光、無內容）」係最初想跟進的問題；A/B 對照：舊映像
  `fw=v0.1.0-71-g34ffb71b-dirty`／`app=85cb2ce1` 有畫面；新 firmware 即使
  `msc=0`、`ui.spec=1`、`pages_done`／`draws` 有增加，仍全黑（背光有亮）。
- 真因：CP-F `driver.json` 冇 `LED_WS2812` 宣告；`pixel=true` 令 render_task
  用 Kconfig 預設 lanes（i80＋mock），安裝 pixel I80 lane 並用
  `CONFIG_NETCORE_PIXEL_I80_PINS`（含 GPIO14）。GPIO14 同時係 CP-F TFT SPI 的
  data 線 → 面板資料被搶，TFT 只收到全黑/無效畫面。舊映像 pixel=false 所以正常。
- 中間試過喺 CP-F driver.json 加 `LED_WS2812:{enable:0,list:[]}` 作 workaround，
  螢幕確實正常；但用家指出腳位應跟 config，唔應該靠 Kconfig 預設硬開 i80，
  所以最終移除該假宣告，改 firmware：
  - `render_task` 的 `plan_lanes()`：driver 冇 LED 宣告時，如果 hardware 冇任何
    enabled I80（CP-F `I80.enable=false` → parser n_i80=0），預設只留 mock lane，
    唔再讀 Kconfig 的 `CONFIG_NETCORE_PIXEL_I80_PINS` 自行安裝 i80；
  - `i80_src()`：hardware 有 I80 段就用 hardware 腳位；全部 disabled 就停用；
    只有完全冇 hardware I80 段的 legacy 板才保留 Kconfig fallback。
- 最終 driver.json 冇 LED_WS2812 宣告、pixel=true、五 flags 全 true；經
  WebMaster UI Build 15.8 s、OTA APPLY 16.71 s：board `mode=app`、
  `ui.spec=1 src=fat page=home`、app `fc0d7007`、畫面正常（用家確認）。
  pixel_* tasks 保持 -1（已編入、runtime 關）。
- 用家再追問為何 build 時會「預先觸發」GPIO：GPIO 並冇喺 build 時設定，
  真正安裝係開機 B08 `ph_start()` → `nc_task_start_all()` → render_task
  `px_start()` → `setup_backends()`；build 只決定 backend 有冇編入同 Kconfig
  常數字符串。舊 bug 係開機時冇 LED 宣告而誤信 build-time 預設，才在
  `setup_backends()` 安裝 i80 lane 搶腳。故再收緊 build 預設：
  `CONFIG_NETCORE_PIXEL_I80` 由 `default y` 改 `default n`，只有明示要 I80 的
  板（Matrix／Generic-16IO 等 sdkconfig）才開；CP-F 新 build 的 sdkconfig
  只有 `# CONFIG_NETCORE_PIXEL_I80 is not set`，完全冇 `_I80_PINS`。
  關閉 I80 後 `nc_pixel_bench.c` 同 `codec_cfg_of()` 仍會引用
  `PCLK_HZ`／`BIT_CELLS`／`T0H`／`T1H`（它們 depends on I80）而編譯失敗；
  已用 `#if CONFIG_NETCORE_PIXEL_I80` 包住，關閉時用
  `nc_px_wave_default()` 內建時序（唔涉 GPIO）。
- 最終 clean build（--fresh）1.5 min 成功、artifact 2,690,000 B、比上顆少
  約 24 KB；OTA APPLY 16.14 s → board `fw=v0.1.0-85-gdd9f02fb-dirty`／
  app `349f92cb`、`mode=app`、`ui.spec=1 src=fat page=home`、heap 19.1 KiB、
  pixel=true、五 flags 全 true；畫面正常（用家確認）。
- WebMaster pytest 602 passed／1 skipped／1 failed（舊 watchdog 期望）；A/B 舊
  映像有畫面；status_pages check／git diff --check OK。

<a id="7-1000"></a>

### 7.1000 2026-12-30（pixel.json 8 條集中到 action/pixel_action；action 缺口盤點）

**為什麼**：用戶要求 `firmware/components/action` 支援 mp
`slave/schema/pixel.json` 系列，並問 action 有冇缺漏。核對後：8 條其實都已
實作，但散落 `sys/mode`（0x3101／0x3102／0x3107／0x3108）同 `render_task`
（0x3103／0x3105／0x3106）；`components/action/` 只有 file／hw／ota。

**改動**
- 新 `components/action/pixel_action/`（`nc_pixel_action.c`＋header＋CMake，
  table=`pixel`，`WHOLE_ARCHIVE`）：
  - 永遠編入：`0x3101`／`0x3102`／`0x3107`／`0x3108`（模式目錄查詢＋remote feed；
    冇 pixel 的控制面板都要答得到）；
  - 條件編入：`0x3103`／`0x3105`／`0x3106`（mode manager；`0x3104` 由 3103 回覆）。
    top-level CMake 按 tasks.json 設 `ENV{NC_RENDER_TASK_BUILT}`；
    component CMake 有 render_task 才 `REQUIRES render_task`＋
    `NC_PIXEL_ACTION_CONTENT=1`，再由 `#if CONFIG_NETCORE_CONTENT` 收窄；
  - `0x3105`／`0x3106` 廣播規則（EXEC_SILENT）一齊搬入；
  - `0x3102`／`0x3108` 仍兼作 remote feed 接收端，本地有 local 目錄就唔食。
- `sys/mode/nc_mode_action.c` 只留 `0xF085`／`0xF086`（0xF0xx 測試域）；
  self-fetch 仍經 decoder dispatch 表搵 pixel_action 的 3101／3107 handler。
- `render_task/nc_px_content_action.c` 只留 `0xF06D`／`0xF06F`／`0xF087`；
  `pixel_paint_task` 刪走 0x31xx defines 同已無用的 `reply_bin`。
- 文件：`AGENTS.md`、`commands.md`（§1.1.3 實作位置、§2、**新增 §4 逐群組
  覆蓋盤點**）、`command-matrix.md`（pixel／bench／hw／status 過時格校正）、
  `file-placement.md`、`behavior-taxonomy.md`、`task-boundaries.md`、
  `mode-frame-tag-consensus.md`、`README.md`、`firmware/README.md`。

**驗證**（`idf=v6.1.1`，Windows 原生 `make.py`，`--fresh`）
- `ESP32-S3-Matrix`（render 4＋content）：**ok 88 s**、image 0x109250
  （1,086,032 B）；ELF 有 `on_mode_list/detail/feed`＋`on_mode_get/set/stop`。
- `ESP32-S3-Mini-Nano`（tasks.json render=-2）：**ok 79 s**、image 0xe72a0
  （946,848 B）；`NC_PIXEL_ACTION_CONTENT` 冇定義，ELF 只有 list/detail/feed，
  冇 get/set/stop。
- `ESP32-S3-Control-Panel-F`（render 4、pixel=false→CONTENT 未開）：**ok 147 s**、
  image 0x275500（2,577,664 B）；`NC_PIXEL_ACTION_CONTENT=1` 但
  `CONFIG_NETCORE_CONTENT` 未開，ELF 只有 list/detail/feed。
- 清走 `nc_mode_action.c` unused TAG、paint unused `reply_bin` 之後增量 build
  Matrix：**ok 16 s、0 warning**、image 0x109250 不變。
- `ESP32-C3-DevKitM`：configure 階段失敗（`drv_usb` 要求
  `espressif__esp_tinyusb` 解唔到），同本改動無關，該分支未驗證。
- `bash tools/hosttest/run_all.sh`（WSL）：**48/49 OK**；唯一 FAIL 係
  `media_test` 既有 `nc_media.c:430` format-truncation warning（本次冇改
  player／media 檔）。
- `git diff --check`、`status_pages.py check` OK。**未上真機**（今次只做
  build／host 驗證）。

**action 缺口（詳表 commands.md §4）**：mp 12 個 schema 共 113 條；esp release
有 content 時 ID 級覆蓋 **49 條**（＋`--tests` bench 4 條＝53），完全缺 64。
`components/action/` 現有 file／hw／ota／pixel；mp 12 個 action 模組中只有
file／hw／pixel 有對應（ota 係 esp 有、mp 冇 action 模組），尚欠 sys／status／
bench／net／audio／stream／now／heartbeat／waiting_to_trash 9 個 component。
sys 6 handler＋1 回覆仍住 `main.c` core table（其中 `0x1002`／`0x100D`／
`0x100E` 同 mp 有版本差、`0x1016` 只做 `master_cid`）；status 的 `0x1101`
住 main.c、`0x1103`／`0x1104` 暫住 file_action；bench 4 條只在 `--tests`；
audio 13／stream 8／now 3／heartbeat 2／WTT 2 完全未實作；file 缺
`0x200D`／`0x200E`／`0x200F`／`0x2011`，ota 缺 `0x2212`–`0x2217`，
`0x1403`–`0x1408` 係定案唔遷移。pixel 語義偏差（brightness 未支援、
MODE_STOP 冇 ACK、list count 250、type=0 接受、DEV 未做）維持不變。

---

[← 上一頁](page-09.md) · [索引](../status.md) · [下一頁 →](page-11.md)
