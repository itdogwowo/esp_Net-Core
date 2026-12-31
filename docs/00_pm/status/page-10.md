# status · 第 10 頁 / 共 10 頁（§7.901–§7.929）

> **分頁**：[← 上一頁](page-09.md) · [索引](../status.md) · 最後一頁 →
> **日期**：2026-12-22 – 2026-12-23　｜　**節數**：29　｜　每頁 100 個 §；原封由 `status.md` 切出。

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

### 7.925 2026-12-22（LVGL UI 風格倉庫＋零件目錄：網上調研，16 個方向／22 件零件）

- 用家：項目試過好多 LVGL UI 風格，想上網搜多啲設計風格／零件，擴充「倉庫」揀款。
- 新增 [`docs/03_notes/ui-style-warehouse-2026-12-22.md`](../03_notes/ui-style-warehouse-2026-12-22.md)：
  16 個未試過嘅方向（S01 Signal Mono／S02 Rack Panel／S03 Avionics Cluster／S04 Cyber HUD／
  S05 TTY／S06 Pixel Handheld／S07 Metro Tiles／S08 Bento Grid／S09 Editorial Almanac／
  S10 Swiss Grid／S11 E-Ink Broadsheet／S12 Neo-Brutalist／S13 Dot Matrix／S14 Blueprint／
  S15 Node Map／S16 Bauhaus Blocks）＋22 件零件（K01–K22，標明今日 spec 做唔做到）＋
  頁×風格揀款表＋59 條來源（LVGL demos／lvgl_theme_shadcn／HelixScreen／Passport OS／
  HomeTiles／SimpleVescDisplay／Pixel Handheld 等）＋字型／授權提醒。
- 現況盤點：8 頁 315 節點＝156 obj／150 label／1 slider／8 screen；7 種 widget 未用；
  RenderDock 稿每頁 43–74 個寫死 hex → 淨換 `theme.json` 唔會換到風格。瓶頸：arc／bar 未綁
  value、無 letter_space／text_align、無 line／image widget。
- **只係調研文件**：冇改 firmware UI／`web_tools/ui_design/`／build／baseline；未實作任何方向。
- 驗證：`status_pages check` OK；`ui_spec.py check` 8 頁 0 error 0 warning、`check-baseline` OK。

<a id="7-926"></a>

### 7.926 2026-12-22（風格倉庫展示頁＋同類開源深挖：4 family × 70 來源）

- 用家第二輪：想要「方便展示嘅頁面」，並指出上次由原本 4 個風格出發應該搵到更多同類開源。
- 新增 [`docs/00_pm/ui-style-warehouse.html`](../00_pm/ui-style-warehouse.html)：單檔離線展示頁。
  4 個 tab：16 個方向（320×240 CSS preview、filter/search、`▶ 展示模式` dialog ← →／ESC、
  色盤／招牌零件／LVGL 落法／來源）、70 個同類開源（4 family＋搜尋）、22 件零件、
  設計邊界＋方法。純 HTML/CSS/JS，無外部依賴；唔係 firmware UI。
- 新增 [`docs/03_notes/ui-style-warehouse-deepdive-2026-12-22.md`](../03_notes/ui-style-warehouse-deepdive-2026-12-22.md)：
  由 RenderDock／A股 AMOLED／餃子游＋`設計目標` 模板出發，4 family 70 個同類（RD 20／AS 17／
  DG 17／TPL 16）；逐個核存在、license、★、語言；記查詢方法同「最值得先開」。
- 澄清：repo 只記錄 3 個真 reference；第 4 格 `設計目標` 係工具模板。已喺頁面同 note 明示。
- 第一份 59 源報告加第二輪 link、docs index 加入 HTML／deepdive 兩行。
- 驗證：Playwright headless Chrome — 16 cards、ready filter 7、search、dialog ArrowRight
  S01→S02、Esc 關閉、70 sources、search `round` 5、22 parts、390px 無 horizontal overflow、
  0 console error；HTTP 連結核對；`status_pages check` OK、`ui_spec check` 8 頁 PASS、hosttest 47/47。
- 純 docs；未改 firmware UI／targets／build／baseline。

<a id="7-927"></a>

### 7.927 2026-12-22（用家：展示頁要真 LVGL 模擬，唔要 HTML 風格；16 個風格 target 落 wasm）

- 用家：之前展示頁只係 HTML／CSS 預覽，唔係網頁工具嗰個真 LVGL 模擬器。處理：把 16 個方向
  全部做成 `web_tools/ui_design/targets/s01-signal-mono` … `s16-bauhaus-blocks` 真 LVGL targets。
- 每個 target：`project.json`（S01…S16 名稱／home）、`pages/home.html`（320×240 HTML 設計源稿）＋
  `fw/home.json`（**真 LVGL wasm 復現**；只可用 obj／label／slider／bar，arc／chart 用 ring／bar
  近似）。`#lvgl?t=<slug>&p=home` 直接去真 sim。
- 展示頁 `docs/00_pm/ui-style-warehouse.html`：16 張卡改晒用 WebMaster 真 LVGL wasm 輸出的
  320×240 截圖（`docs/assets/ui-style-warehouse-lvgl/*.png`）；stage 加「▶ 真 LVGL 模擬器（WebMaster）」
  link 同 HTML 源稿 link、`wasm 只用 4 類 widget` 註；文案／about 更新。舊 CSS mock 留作 HTML 源稿，
  唔再係預覽。
- 新 `web_tools/webmaster/tests/test_lvgl_style_warehouse.py`：16 targets 齊／HTML↔fw 覆蓋／
  只用 wasm widget／hex、id、nav、字型 glyph 全 PASS（2 tests）。
- 驗證：WebMaster wasm 16 個 target 實 render；Playwright 16 張 `.lvshot`、click stage、← →、
  filter=7、stage link、0 console error；hosttest 47/47、`ui_spec check` 8 頁 PASS、
  `status_pages check` OK。純工具工作區，不改 firmware snapshot／build／baseline。
- 未 push。

<a id="7-928"></a>

### 7.928 2026-12-23（WebMaster LVGL 頂部導航「風格倉庫 ↗」＋ static mirror）

- 用家：把展示頁放入網頁工具，喺 `#lvgl?t=renderdock-glass&p=home` 加一個導航睇展示。
- `web_tools/webmaster/static/index.html` 的 `.lvgl-projbar` 加
  `<a id="lvglWarehouseLink" class="btn sm" href="/static/style-warehouse/00_pm/ui-style-warehouse.html"
  target="_blank">風格倉庫 ↗</a>`（設計項目＋項目掣右邊）。click 新分頁開展示頁。
- WebMaster 只有 `/static`、冇 docs route 亦唔重啟 server：新增
  `web_tools/webmaster/static/style-warehouse/` mirror（38 files／~1.5MB，保持相對路徑）：
  `00_pm/ui-style-warehouse.html`、2 份 md、cover／contact／16 張 LVGL 截圖、targets README、
  16 個 target `pages/home.html`；頁內「文字版」「HTML 源稿」link 都通。
- `tools/sync_style_warehouse.py`：改完 docs page／assets／target pages 後一鍵 re-copy mirror。
- `test_lvgl_style_warehouse.py` 加 nav link＋mirror 測試（3 tests 全 PASS）。
- 驗證：Playwright 撳 `#lvglWarehouseLink` → popup URL 正確、title、16 cards、真 LVGL 截圖；
  static 頁 16 lvshot 全 load、0 page error（favicon 404 忽略）；pytest 426→427 passed／1 skipped；
  hosttest 47/47、ui_spec 8 頁 PASS、status_pages OK。未改 firmware snapshot／build／baseline。
- 未 push。

<a id="7-929"></a>

### 7.929 2026-12-23（展示頁改真 LVGL wasm 即場模擬；收納原本 4 個 target → 20 風格）

- 用家：唔用截圖，要真 wasm 模擬；亦要收納現有 4 個 target。
- 展示頁 `docs/00_pm/ui-style-warehouse.html`：卡片唔再用 320×240 截圖，改 palette「真 LVGL」launch tile；
  click → stage 內共用 `#simFrame`（`/static/wasm/lvgl/index_20261220c.html`）真實 wasm。用
  `/api/lvgl/targets/<slug>/fw` 讀 doc，寫入 `/data/pages/wh_<id>_<page>.json` 再 `sim_load_page`；
  ← →／下一個風格只重新 inject，唔 reload 整頁。Stage 顯示 page／focus count，有 nav 嘅頁（如
  renderdock-glass）出 ◀旋鈕／旋鈕▶／確認／返回＋focus；message `dsh-lvgl` 的 `page.enter` 做基本頁內導讀。
- 收納 4 個現有 target 入 STYLES：H01 `renderdock-glass`、H02 `ashare-amoled`、H03 `dumpling-jade`、
  H04 `設計目標`（template）；加 filter「已收納 4」，全部 20；hero／tab／section／footer count 20；
  TARGET_SLUGS 20；H04 startPage=page-1。
- 新增真 fw：`dumpling-jade/fw/home.json`（青玉／奶油金／金圈、320×240 橫向）＋
  `設計目標/fw/page-1.json`（白卡藍掣 template）；`project.json` 補 `fw.start`（ashare-amoled 亦補）。
  `renderdock-glass` 8 頁、`ashare-amoled` home 原有 fw 照用。
- 更新 sync script（加 4 個起始 pages）→ static mirror 43 files（42 sync＋README）；test 加 held／glyph 測試（4 tests PASS）。
- 驗證：Playwright 20 cards、0 `<img>`、held filter=4；S01 stage live wasm；H01 confirm→pixel_controller
  →back→home（focus 7→4→7）；H02／H03／H04 全部真 wasm 載入；arrow wrap S01；pytest 428 passed
  1 skipped；hosttest 47/47、ui_spec 8 頁 PASS、status_pages OK。未改 firmware snapshot／build／baseline。
- 未 push。

<a id="7-930"></a>

### 7.930 2026-12-28（CP-F 真機：模式名稱中文字型角色修正＋亮度預設 31）

- **現場**：USB 板（ESP32-S3 CP-F，MAC AC:A7:04:0A:91:2C）由舊版 OTA 到 v0.1.0-6-g601ad0f0 後，
  用家見模式輪盤的中文字消失／變方框、數字正常，且亮度起始應為 31（原本顯示 20 / 31）。
- **根因（framebuffer 實證）**：GDB 讀 RAM `s_slot_buf[0..1]`（各 153600 B）→ RGB565 big-endian 轉 PNG：
  固定中文標籤（模式／亮度／計時）正常；`pixel_controller` 的 `mode_prev`／`mode_cur`／`mode_next`
  三個動態 mode 名稱 label 用了 `numS`／`numM`（Montserrat，冇 CJK）→ 中文全部方框。字型檔本身
  （embed 與 FAT 載入、cmap、glyph bitmap）正常，`ui.errors=0`；`cp_setup_cells()` 註解亦本身寫
  中心 16px／上下 zh_s 12px，RenderDock 設計搬入時 JSON 的 font role 設錯。
- **修正**：`firmware/components/ui/lvgl/pages/pixel_controller.json`：`mode_prev`／`mode_next`
  → `zh_s`、`mode_cur` → `zh`；同步 `web_tools/ui_design/targets/renderdock-glass/fw/pixel_controller.json`
  與 firmware UI baseline。亮度：`nc_ui_data.c` `s_pixel_bright` 20→31、`nc_ui_spec.c` CP init 的
  `s_cp_bright`／`pb` fallback 20→31、`bindings.json` sample→31（燈效亮度 0..31，非螢幕背光）。
- **驗證**：`ui_spec check` firmware 8 頁 PASS＋baseline OK、工具工作區 12 頁 PASS＋baseline OK；
  `test_lvgl_studio.py` **27 passed**；`hosttest` 全部通過；CP-F build **2,371,136 B**、sha256
  `dc532cfc05d93ec1a1761bd441e0edf8d3dfadf22ef062b37ccbcee60e9a3c1e`；OTA applied（`app=af452561`、
  `fw=v0.1.0-6-g601ad0f0-dirty`、idf v6.1.1）。重啟後 `page=pixel_controller`、`font=embed/embed`、
  `ui.errors=0`；framebuffer 實見模式名「維修模式」等中文正常、亮度 **31 / 31**。備份檔 16 個已還原；
  `/ui/ui.json` 用新版 3 categories＋`start=pixel_controller`；`/ui/fonts` 無 FAT `.bin` override。
- **未做／界線**：修正只針對 CP-F 模式輪盤動態中文 label 的 font role；未重跑 72 分鐘 UI soak（見 §7.874 修正已包含在韌體）。
  本地 commit，未 push。

<a id="7-931"></a>

### 7.931 2026-12-28（CP-F 補字：zh_hant_12 欠 179 個 UI 可見中文字；app de2664b9）

- **用家回報**：上一版仍有幾個中文字未顯示成功（模式輪盤上下行等）。
- **根因**：§7.930 只把中央 mode label 改用 `zh`；上下行仍是 `zh_s`＝`zh_hant_12.bin` 舊子集
  （267 glyphs）。舊 `/cache/modes.ncst` 11 個 mode 名包含「維修／甦醒／覺醒／儲能／戰爭／閒置／脈動」
  等字唔在子集；`timer_chip` 的「停止」亦缺「止」。掃描頁面 JSON＋runtime C 字串共 301 個 CJK
  字，原本 zh_s 缺 179 個（`ui_spec` 的靜態頁 coverage 唔會掃到 runtime mode 目錄名）。
- **修正**：用原本 `NotoSansSC-Regular.ttf` 以 `lv_font_conv --size 12 --bpp 4 --format bin
  --no-compress` 重建 `zh_hant_12.bin`——保留原有 267 個 cmap＋補齊 179 個 UI 可見中文字
  （**cmap 446、33,060 B**）。既有 glyph 的 metrics／bitmap 與舊檔逐個核對相同（space 除外）。
  firmware 與 web_tools/ui_design 兩份字型同步、兩邊 baseline 重生；版面唔變：上下行仍
  `zh_s` 12px、中央仍 `zh` 16px；`cp_setup_cells()` 註解更新。
- **驗證**：`ui_spec check`＋baseline（firmware 8 頁／工具工作區 12 頁）PASS；`test_lvgl_studio.py`
  **27 passed**；`hosttest` 全通過；CP-F build **2,385,680 B**、sha256
  `389ff806088e1055e4acdbaa1d30e3277038a7ff35af31e564a68a45301ee1f2`；OTA applied →
  **app=`de2664b9`、fw=`v0.1.0-7-g00655bbf-dirty`**（idf v6.1.1）。重啟後 `page=pixel_controller`、
  `font=embed/embed`、`ui.errors=0`；GDB framebuffer 實見上下 mode 名（脈動模式／亮點模式）
  正常、亮度 **31 / 31**；「停止」等動態狀態字已在 zh_s cmap 覆蓋檢查中確認。備份 16 檔案＋修正後 `/ui/ui.json`（3 categories、
  `start=pixel_controller`）已還原；`/ui/fonts` 無 FAT `.bin` override（全用內嵌）。
- **未做／界線**：未重跑 72 分鐘 UI soak；本地 commit，未 push。

<a id="7-932"></a>

### 7.932 2026-12-29（標準化工序：`tools/board_update.py` 一鍵備份→build→OTA→還原；指南＋AI 提示詞）

- **用家要求**：把今次「先備份 `/data` → 更新 firmware → 還原上傳」整合成標準工序，下次唔好再反覆試錯。
- **工具 `tools/board_update.py`**（subcommands `update`／`backup`／`restore`／`selftest`）：
  - 自動搵唯一 USB port／`0x100D` NC4 CID；預設 board＝`ESP32-S3-Control-Panel-F`。
  - 備份：`FILE_SCAN`→拉 `NCMANIF` manifest（逐筆 CRC）→逐檔下載→size＋SHA-256 校驗；
    寫 `.partial` 成功先 rename；輸出 `artifacts/backup/<board>_<mac>_<ts>/`（`data/`、`meta.json`、`SHA256SUMS`）。
  - Build：`make.py build <board> --fresh`（可 `--incremental`／`--image`）；讀 app descriptor 的
    version＋ELF SHA 作驗收。
  - OTA：`tools/ota.py --addr <CID>`；poll `status sys` 要 `fw` 同 `app` hash 都對上新 image。
  - 還原：`ui.json` 遷移（`control_panel`→`pixel_controller`、categories 跟新 default）＋略過舊
    `cache/ui_registry.ncr`；逐檔 put／confirm→reboot→`FILE_SCAN`→逐檔 readback 對 SHA；
    `config/tasks.json` 容忍新 firmware 自動補 task 條目、舊條目（level／affinity／prio）要保留；
    `display.ui.page ==` 遷移後 start、`errors=0`。`--dry-run`、`--yes` 安全閘。
- **文件**：新增 [`docs/02_guides/usb-backup-update-restore.md`](../../02_guides/usb-backup-update-restore.md)
  （用法、流程、遷移表、邊界、可直接複製 AI 提示詞）；AGENTS §8.1 同 docs/README 加咗入口。
- **驗證**：`python3 tools/board_update.py selftest` PASS（NCMANIF SET/FLAG/DEL+CRC、ui.json 遷移、
  app descriptor version/ELF hash）；用真備份資料做離線 mirror 測試：backup 17 檔／restore 16 檔
  （略過舊 ncr）＋tasks 自動補項容忍，全部 verify OK。**未用新 wrapper 在實體板跑 end-to-end**
  （當時板離線；底層同一組 tool 已在 2026-12-28 真板手動驗過 §7.930／§7.931）。未 push。

<a id="7-933"></a>

### 7.933 2026-12-29（CP-F UART1 GPIO17/18 方向實測：TX=18／RX=17 才收到）

- **用家要求**：板而家用一線方法接 UART1（IO17／IO18），懷疑接線反轉，要求兩個 TX/RX 方向都測。
- **方法**：暫改 `/config/system.json` 的 `usb0` route 加 `uart0` 輸出；由 USB 送一條
  `0x1002` 測試幀（broadcast），再對比 `status net` 的 `bus uart0 frames`／`reads`；
  （`links.uart0.frames` 係 TX 成功交出的幀數，bus frames 係 UART RX 解到的幀）。
- **結果**：
  - **TX=GPIO17／RX=GPIO18**（原設定）：`links.uart0.frames` 1→3、TX 成功，但
    `bus uart0 frames`／`reads` 一直 **0／0** → RX 收唔到。
  - **TX=GPIO18／RX=GPIO17**（對調）：baseline RX 1 frame；送 probe 後 `bus uart0 frames` **1→29**、
    `reads` **2→58**、`crc_err=0`、`max_ok=200` → RX 收到有效 NC4 幀。
  - 結論：呢條一線連接只喺 **TX=GPIO18／RX=GPIO17** 方向通。
- **板上最終狀態**：已將 `/data/config/hardware.json` UART1（enable=1、115200、id=1）GPIO 改為
  `tx=18`、`rx=17`；`/config/system.json` 還原原本 route（`usb0→decode0`，冇測試用
  `uart0` 轉發）；reboot 後 readback 確認上述設定，`page=pixel_controller`、`ui.errors=0`。
- **備註**：repo `wiring.json` ／舊備份 `config/hardware.json` 仍然係 `TX=17/RX=18`（未改），
  如果由舊備份還原會重現反向問題；如確認係一線半雙工，`uart0` link 可以考慮加 `"echo":1`
  （今次未加，因為用家講明接線方式唔重要）。未 push。

<a id="7-934"></a>

### 7.934 2026-12-29（CP-F ↔ 新 ESP32-S3：fastLED NC4 單線固定 UART1 43/44；AO3400 要 `invert_tx=1`）

- **用家要求**：查 fastLED 對端點樣實作通訊口；用新連接嘅 ESP32-S3（原廠 TX／RX＝GPIO43／GPIO44）測 CP-F UART；之後要透過 S3 送模式指令令 CP-F 模式跳轉，並記錄 `invert_tx=1`／AO3400 設定。
- **新裝置**：USB 序號 `B8:F8:62:D8:15:60`（ESP32-S3FH4R2：4 MB flash＋2 MB PSRAM、USB-Serial-JTAG）
  → `/dev/cu.usbmodem11201`；燒 `ESP32-S3-SuperMini` 韌體（`fw=v0.1.0-10-g65c58f59`、
  `app=bdd418ff`、CID `0x1560`），UART1 設 TX=GPIO43／RX=GPIO44、115200，做 USB↔UART 橋。
- **fastLED 對端方法**：NC4 單線**固定 UART1、TX=GPIO43、RX=GPIO44、115200**
  （`firmware/shared/include/config/configSlaveTransport.h` static_assert 固定；
  `nc4_one_wire_phy.h` 用 `uart_set_line_inverse(... UART_SIGNAL_TXD_INV)` 反相 TX；
  `platformio_local.ini` master 設 `NC4_ONE_WIRE_MASTER_TX_INVERT=1`，slave 預設
  `NC4_ONE_WIRE_TX_INVERT=1`；回音由 `Nc4OneWireEcho` 過濾）。`touch_lcd_controller`
  亦用 `HardwareSerial(1)`（RX44／TX43）。→ **兩邊都要 `invert_tx=1`、RX normal**。
- **測試過程**：正常極性（`invert_tx=0`）時試新 S3／CP-F 兩邊 TX/RX 對調四種配對，
  全部只收到自己回音、收唔到對方；改成兩邊 `invert_tx=1` 後即通。最終板上設定：
  - **CP-F**：UART1 `id=1`、TX=GPIO17／RX=GPIO18、115200、`invert_tx=1`、`invert_rx=0`；
    `system.json` 的 `uart0` link 加 `echo:1`；route 暫留 `uart0→[decode0, usb0]` 作監看。
  - **新 S3**：UART1 `id=1`、TX=GPIO43／RX=GPIO44、115200、`invert_tx=1`、`invert_rx=0`；
    `uart0` link `echo:1`、`rx:{region:4096, chunk:512, budget:8, slots:4, slot_size:1024}`；
    routes `usb0→[decode0,uart0]`、`uart0→[decode0,usb0]`（bridge）。
  - 舊備份／repo 的 `hardware.json` 係 TX=17／RX=18 但冇 `invert_tx`；還原舊備份會重現
    「完全收唔到」；新 S3 的 hwcheck 仍會印 `claim pin 43/44 → 保留腳位，拒絕`
    （`nc_hw_reserved()` 把 43/44 當 UART0 console 保留），但 UART1 照跑，loopback 實測 35 幀／`crc_err=0`。
- **驗證**：經新 S3 查 CP-F `status sys` 成功（`fw=v0.1.0-7-g00655bbf-dirty`、`app=de2664b9`）；
  CP-F USB listener 實見 UART 收到 `0x1101 STATUS_GET`（display／net）；加大 S3 RX region 後
  `status display`／`status net` 經橋成功；`echo_drop` 有數。
- **模式測試／界線**：CP-F 係 **display-only** build（`CONFIG_NETCORE_PIXEL is not set`，
  任務表冇 pixel/content，`0x3105 MODE_SET` 冇 handler）。經 S3 送 `0x3105`（例如
  `01 02 00 00 ff`）CP-F UART 有收到 frame，但唔會執行／跳 mode。改用 CP-F 內建
  `/data/ui/action`（dev 自動化）：經 S3 寫入 `ui.confirm` → `ui.rotate 1` → `ui.confirm`，
  CP-F log 見 `CP 選 mode 258：本機冇 pixel 管線…只顯示`、`計時（預覽）：mode 0x0102、36000 ms`；
  UI 由 **0x0101 維修模式**跳到 **0x0102 亮點模式1**（NCSTORE 記住 last_mode）。要真正由
  `0x3105` 驅動 CP-F UI／內容，需重建 CP-F 開 `CONFIG_NETCORE_PIXEL`（或加 display-only handler）。
- **文件**：[`docs/02_guides/configuration.md`](../../02_guides/configuration.md) §3.5.1 加咗
  fastLED 固定腳位、`invert_tx=1`、`echo` 同 RX buffer 注意；本機狀態：CP-F hardware 已改，
  system 暫有 mirror；新 S3 設定同上；`/ui/action` 測試檔會清。未 push。

<a id="7-935"></a>

### 7.935 2026-12-29（「甦」方格根因：zh_hant_16 cmap range 遮蔽；SPARSE_FULL 合併修正；CP-F 新 firmware＋board_update 真板 E2E）

- **用家回報**：模式跳到 0x0103 甦醒模式後，「甦」顯示方格；另外見到焦點框由綠轉橙（因用 `/data/ui/action` 模擬轉盤，`ui.confirm` 第一次入 edit 模式 → `cp_place_frame` 用橙框 `0xF5A83C`；唔係 NC4 `0x3105`）。
- **根因（cmap 遮蔽）**：`zh_hant_16.bin` 原 table1（SPARSE_TINY，range 0xA7–0xFF5E、1118 字）嘅 range 已覆蓋 U+6230 戰／U+7526 甦／U+89BA 覺，但呢 3 個字只放喺 table2。LVGL 9.6 `get_glyph_dsc_id()` 一搵到覆蓋 range 嘅表就 `return glyph_id`（bsearch 唔到 → 0），唔會再試 table2 → 真機方格。之前只修 table2 `range_length` 唔夠，被 table1 遮蔽。
- **修正**：重建 cmap 為 ASCII FORMAT0_TINY ＋ 其餘一個 SPARSE_FULL（`unicode_list`＋`glyph_id_ofs_list` 明確指去 gid）；`zh_hant_16.bin` 139,136→**141,360 B**、cmap 1216 唔變、glyph bitmap／metrics 逐個相同、sha256 `79c5a4aaa87708c5…409fd0`；firmware 同 web_tools 兩份字型＋兩邊 baseline 更新。`tools/ui_font_extend.py` 亦改為合併 SPARSE_FULL（防止新字再被舊 range 遮蔽），roundtrip 對新字型 bit-exact。
- **驗證**：Python 模擬 LVGL lookup：修正前 U+7526／89BA／6230 → **0**，修正後 → **1215／1216／1214**；`ui_spec check` PASS（8 頁、fonts zh 1216／zh_s 446）。
- **板上 E2E**：`tools/board_update.py --port /dev/cu.usbmodem11301 update --yes`：備份 22 檔 → fresh build（2,387,904 B）→ OTA → **fw=v0.1.0-11-gc97d2384-dirty、app=6d750409** → 還原 22 檔 → reboot。首次驗證見 `/cache/ui_registry.ncst` SHA 唔同（新 firmware 自己重建 cache）；已加 `DERIVED_CACHE_PATHS` 容忍（ui_registry.ncst／cfg.ncst／tft.ncst），strict SHA 21/22、UI `page=pixel_controller`、`errors=0`、`font=embed/embed`。UART 設定（TX=17／RX=18、`invert_tx=1`）同 system echo／mirror route 已保留；UI log 見 `計時（預覽）：mode 0x0103、80000 ms`。
- **未做／界線**：0x3105 仍未由 CP-F 執行（display-only）；模式跳轉仍靠 `/data/ui/action`；要真正由 0x3105 控制 UI 要開 `CONFIG_NETCORE_PIXEL`／加 handler。未 push。（**2026-12-29 §7.936 已加 display-only 0x3105 handler，呢個界線已解除**。）

<a id="7-936"></a>

### 7.936 2026-12-29（CP-F display-only 加 NC4 `0x3105 MODE_SET` handler：S3 一條指令直接跳模式，唔再模擬 edit／rotate）

- **用家要求**：直接經 S3 發「設置模式指令」，唔要用 `/data/ui/action` 做 `ui.confirm` → `ui.rotate` → `ui.confirm` 嘅編輯／下一格模擬；見到橙色 edit 框唔啱。
- **根因**：`0x3105 MODE_SET` 嘅 handler 住喺 `render_task/nc_px_content_action.c`，整個檔由 `#if CONFIG_NETCORE_CONTENT` 包住。CP-F 係 **display-only**（`CONFIG_NETCORE_CONTENT`／`CONFIG_NETCORE_PIXEL` 都未開）→ render_task 嘅 content action 冇編入 → CP-F 收到 0x3105 frame 但完全冇 handler，所以之前「送到但唔跳」。
- **修正（display-only layer）**：
  - 新增 `firmware/components/tasks/lvgl_task/nc_ui_mode_cmd.c`：`#if !CONFIG_NETCORE_CONTENT` 時登記 NC4 `0x3105` action（連 broadcast `EXEC_SILENT`；唔會同 content build 重複登記）。payload 同 content 版本一致：`[type u8 (1=LED／0=全部), mode_id u8, start_delay_ms u16 LE, brightness u8 (255=不變)]`；`mode_id` 係目錄 id 低 byte（例：`0x03` → `0x0103` 甦醒模式）。handler 只 parse＋交 request，唔直接碰 LVGL。
  - `nc_ui_spec.c`：新增 `nc_ui_mode_request()`（seqlock 交 pending request 畀 LVGL loop）＋ `ui_ext_mode_poll()`（每 tick 收 request）。`cp_apply_external_mode()` 同 UI confirm 一樣更新 `s_cp_active_idx`／記 NCSTORE `last_mode`／重設 preview 倒數／畫輪盤，但**清 edit、唔郁游標、直接套用**（保持綠框），並支援 `start_delay_ms` 排程；`brightness≠255` 同 content 版一樣 warn 並維持原亮度。若當時唔喺 `pixel_controller`，照樣記 last mode，入返頁面會還原。
  - CMake 加 `nc_ui_mode_cmd.c`；`nc_ui_spec.h` 加 `nc_ui_mode_request()` 宣告。
- **驗證（真板）**：
  - build 成功（21 s）；`tools/hosttest/run_all.sh` 全通過；`tools/ui_spec.py check` PASS（8 頁）。
  - `tools/board_update.py --port /dev/cu.usbmodem11301 update --yes`：備份 23 檔 → fresh build → OTA → **`fw=v0.1.0-12-g3ac5800e-dirty`、`app=37898331`** → 還原 23 檔 → reboot；strict SHA 22/23（1 個 `ui_registry.ncst` firmware 重建 cache 容忍）、`page=pixel_controller`、`errors=0`、`font=embed/embed`。
  - **S3 直接指令實測**：只經 `/dev/cu.usbmodem11201` 向 `0x912C` 送一條 `0x3105` frame（`raw 0x3105 01030000ff`；冇任何 `/ui/action` 寫入）。用 S3 讀回 CP-F `/cache/store.ncst`（key `0x4D4F4445`）：**`last_mode` 261 (0x0105 亮點模式2) → 259 (0x0103 甦醒模式)**；`status display` 經 S3 見 `page=pixel_controller`、`errors=0`、`draws=466`、`fail=0`。證明 display-only 0x3105 handler 真正執行，UI 直接跳模式。
  - 舊 `/ui/action` 測試檔已經 S3 刪除（`exists 0`）。
- **用法**：`python3 tools/nc4.py --port /dev/cu.usbmodem11201 --addr 0x912C raw 0x3105 01030000ff`；例：`01 04 00 00 ff` → 0x0104 覺醒模式；`01 05 b8 0b ff` → 3 秒後 0x0105 亮點模式2。詳見 [`configuration.md`](../../02_guides/configuration.md) §3.5.1。
- **界線**：今次只補 `0x3105 MODE_SET`；`0x3103 MODE_GET`／`0x3106 MODE_STOP`／`0xF06D`／`0xF06F`／`0xF087` 仍只喺 content build 有；brightness≠255 未支援（warn、不變）；0x3105 協議本身冇 ACK。未 push。

<a id="7-937"></a>

### 7.937 2026-12-31（第二塊 CP-F 空板：esptool 全片燒錄同一 firmware＋套回舊板 runtime 設定）

- **新硬件**：另一塊 CP-F（USB-Serial/JTAG），serial／MAC `AC:A7:04:0B:26:C4`；esptool 實讀 **ESP32-S3 QFN56 rev v0.2、16 MB flash、8 MB embedded PSRAM（AP_3v3）**，同原 CP-F 硬體規格一致。讀 `0x0`／`0x8000`／`0xf000`／`0x20000` 全部 `0xFF` → **完全空片**（連 bootloader／分割表都冇）。
- **全片燒錄**（用現有 CP-F 映像，即舊板同一份 `app=37898331`、含字型修正＋display-only 0x3105 handler）：
  ```bash
  A=artifacts/ESP32-S3-Control-Panel-F
  python -m esptool --chip esp32s3 -p /dev/cu.usbmodem11301 -b 460800 \
    --before no-reset --after no-reset write-flash -fm dio -ff 80m -fs 16MB \
    0x0 "$A/bootloader.bin" 0x8000 "$A/partition-table.bin" \
    0xf000 "$A/ota_data_initial.bin" 0x20000 "$A/esp_net_core.bin"
  python -m esptool --chip esp32s3 -p /dev/cu.usbmodem11301 \
    --before no-reset --after watchdog-reset read-mac
  ```
  燒錄 2,389,632 B、hash verified、`Staying in bootloader`；watchdog-reset 後正常入 app。
- **首次開機（factory seed）**：`boot 完成：已具備 0x03ff`、ST7789 就緒、`app=37898331`、CID **`0x26C4`**（MAC 尾兩 byte，同舊板 0x912C 唔同）；UI 開 `launcher`，UART 未開、`/cache/modes.ncst` 唔存在（manifest 20 檔）。
- **套回舊 CP-F runtime 設定**（令新板行為同舊板一致；**cID 保留新板 `26C4`**，冇照抄舊板 `912C`）：
  - `/config/hardware.json`：`I2C.enable=0`（讓出 GPIO17／18）＋ UART1 `enable=1`、`tx=17/rx=18`、`invert_tx=true`、`rxbuf=8192/txbuf=4096`（沿用舊板設定）。
  - `/config/system.json`：舊板同一組 `usb0`＋`uart0`（`echo:1`）links、`uart0→[decode0,usb0]` mirror routes；`cID` 改 `26C4`。
  - `/ui/ui.json`：`start=pixel_controller`、categories／`on_end=stop` 同舊板。
  - `/cache/modes.ncst`：複製舊板 11 個模式目錄（253 B）；**冇**複製舊板 `/ui/action` 同 `store.ncst`。
- **驗證**：重開後 `status net` 見 `uart0` bus＋link；`status display` 見 `page=pixel_controller`、`errors=0`、`font=embed/embed`、`src=embed`、`draws=128`、`fail=0`。再經 USB NC4 送直接 `0x3105`（payload `01 03 00 00 ff`）→ `/cache/store.ncst` `last_mode=259 (0x0103 甦醒模式)`、`status display` `errors=0`、`draws=188`、`fail=0`；螢幕顯示甦醒模式。capabilities 報 `uart+espnow`（系統仍有 ESPNOW transport；UART bridge 已生效）。
- **備註**：新板 CID 同 MAC 以自己硬件為準（`26C4`），S3 bridge 如果同時接兩塊 CP-F，要用返對應 CID（舊板 `0x912C`／新板 `0x26C4`）。未 push。

<a id="7-938"></a>

### 7.938 2026-12-31（CP-F 換成 WGS Desert Honest LED StoryMode 模式目錄；補 蘇／氣／訊／號 glyph）

- **用家提供**：`WGS_Desert_Honest LED StoryMode` 每輪 11:39（10 個模式＋兩段 30 秒全關休息；閒置後返訊號模式）。對照 fastLED repo（branch `dev_WGS_Desert_Honest`）：`config/master.json` 的 `ledPlaylist`、`led` 時長、`restDurationMs:30000` 同 `storyModeController.cpp` 的 `restAfter=true`（亮點模式 v1／儲氣模式）本身已完全對齊呢張表；**fastLED 側唔使改**。要改嘅係新 CP-F 由舊板備份帶落嚟嘅 NCMODES 模式目錄（舊：維修模式 60s、甦醒模式 80s、呼吸 90s、多一個 0x0113 脈動模式；缺 訊號／儲氣／亮點 v1/v2）。
- **新 CP-F 模式目錄**（`/cache/modes.ncst`，NCMODES v3 source=2 remote、10 筆、238 B、record CRC OK；sha256 `d2ef3b679be67fa6…`；按 id 升序，同 remote 目錄規則）：
  | id | 名稱 | 時長 | steps（×20 ms） |
  |---|---|---:|---:|
  | 0x0101 | 訊號模式 | 32 s | 1600 |
  | 0x0102 | 亮點模式 v1 | 36 s | 1800 |
  | 0x0103 | 蘇醒模式 3 | 63 s | 3150 |
  | 0x0104 | 覺醒模式 | 60 s | 3000 |
  | 0x0105 | 亮點模式 v2 | 32 s | 1600 |
  | 0x0106 | 儲氣模式 | 38 s | 1900 |
  | 0x0107 | 開機模式 | 87 s | 4350 |
  | 0x0109 | 戰爭模式 | 78 s | 3900 |
  | 0x010a | 呼吸模式 | 153 s | 7650 |
  | 0x010b | 閒置模式 | 60 s | 3000 |
  - 10 個模式合計 639 s；兩段 30 s 休息由 Master 喺 0x0102（亮點模式 v1）同 0x0106（儲氣模式）後自動插入 → 699 s＝**11:39**。休息唔列入目錄（正常 Master 冇 mode 14；`all_off` 只係 standalone build 模式），所以 CP-F 仍只列可選 StoryMode。
  - `steps = duration_ms / frame_interval_ms(20)`；`maxF=0`（remote 協議冇 maxF）；`0x3101/0x3107` 會由呢份目錄答返新名同 total_ms。
- **字型補字（新名需要）**：
  - `zh_hant_16.bin` 加 **蘇**（U+8607）、**氣**（U+6C23）：141,360→**141,624 B**、cmap 1216→**1218**、sha256 `7a4b8cd7414caff0…`。
  - `zh_hant_12.bin` 加 **蘇／氣／訊**（U+8A0A）**／號**（U+865F）：33,060→**34,088 B**、cmap 446→**450**、sha256 `2d38949e1e590b7d…`；12px 原有 glyph／offset／kern 全部保持不變（只 cmap 由 SPARSE_TINY 重建為 SPARSE_FULL，避免新字被舊 range 遮蔽）。
  - firmware 同 `web_tools/ui_design` 兩份字型＋兩邊 `baseline.json` 同步；`ui_spec check` PASS（zh 1218／zh_s 450）；hosttest 全通過。用 Pillow 預覽 16px／12px 全部新名正常。
  - `tools/ui_font_extend.py` 修正：支援 `zh_hant_12`（`advance_width_format=1` FP4、`index_to_loc_format=0` u16 loca、保留 `kern` table），另修正 12px glyph 垂直對齊；roundtrip 16px byte-identical，12px 舊 glyph／kern byte-identical（cmap 重建所以唔係 byte-identical）。
- **部署／事故**：
  - 先上傳新 `/cache/modes.ncst`（未 reload）→ `board_update.py update --yes` 備份 22 檔（已包含新目錄）→ fresh build（**app=405de9b9、fw=462b84bd**）→ NC4 OTA 推到約 75% 時 USB 突然 `Device not configured`；板停喺 ROM bootloader。
  - 修復：用 `esptool write-flash` 燒新 artifacts 四件（0x0／0x8000／0xf000／0x20000，hash verified）＋watchdog reset → 新 firmware 正常開機（換版 factory reset `/data`，預期）；再用 backup 還原，`board_update.py restore` 中途又遇同類 USB 短斷（停喺 `/config/system.json`），改為逐檔重試上傳 22/22 成功 → reboot。USB 短斷仍未根因（之前用家懷疑供電／電壓）；之後 OTA 要預備重試或 esptool 全片回復。
- **驗證**：
  - 開機 log：`binfont zh：141624 B（embed）`、`binfont zh_s：34088 B（embed）`、`UI start page：pixel_controller`、`page pixel_controller errors 0`、`計時（預覽）：00:32（mode 0x0101、32000 ms 一圈）`；`boot 完成：已具備 0x03ff`。
  - NC4 經 USB：CID `0x26C4`、`fw=462b84bd`、`app=405de9b9`、`caps=uart+espnow`；`status display` `page=pixel_controller`、`errors=0`、`font=embed/embed`、`draws=180`、`fail=0`；`status net` 見 `uart0` bus＋link；讀回 `/cache/modes.ncst` 238 B、count 10、CRC OK。
  - 直接 `0x3105`（payload `01 01 00 00 ff`）→ `store.ncst` `last_mode` 259 (0x0103 蘇醒模式 3) → **257 (0x0101 訊號模式)**；UI log 見 `計時（預覽）：00:31（mode 0x0101、32000 ms 一圈）`。現時螢幕顯示 `訊號模式`。

---

[← 上一頁](page-09.md) · [索引](../status.md) · 最後一頁 →
