# PSRAM 單一服務管線：決策、實測、500 組模型

> 2026-11-22。這頁是 effect→pair→render 在 **固定 PSRAM 服務路徑** 下的完整紀錄：
> 為什麼改、量到什麼、500 個可變長度連續 group 的 8-bit／12-bit 成本、
> table 設計、production 仍未做的部分。
>
> 相關頁：
> [show-pipeline.md](show-pipeline.md)（三任務資料流）、
> [../03_notes/buffers.md](../03_notes/buffers.md)（HOT／BULK／DMA 政策）、
> [status.md](status.md)（§7.160–7.171）。

---

## 1. 決策摘要

用家要求：**穩定服務，無論 LED 有多少都走同一條流程；有 PSRAM 環節就全部走 PSRAM；不要 runtime 智能選擇。**

已落實：

| 類別 | 固定位置 | 內容 |
|---|---|---|
| HOT | internal SRAM | plan、asset、wave table、run／offset table |
| BULK | **PSRAM（任何 LED 數）** | content/pair canvas、Show I80 packed 波形、12-bit canvas、大 JSON |
| DMA | internal／DMA-capable | I80 真正 DMA 讀的 buffer |

- `content/pair` canvas 已 **hardcode `MALLOC_CAP_SPIRAM`**，64 px 與 9,600 px 都一樣。
- Show project 固定 `CONFIG_NETCORE_PIXEL_PACK_PSRAM=y`，packed 波形全部 PSRAM。
- **沒有**「internal 失敗才退 PSRAM」、沒有 free heap 判斷、沒有 size-based 分支。
- allocation 失敗就 log／task 失敗，不會偷偷換位置。
- `NETCORE_PIXEL_LEDS` range 已擴到 **16384**。

> **2026-12-02 註**：上表是 9,600 px **估算**的政策；16×600 落地後逐項對過一次，
> HOT 那一行（run／offset table 在 internal）**已不成立**（真機是 PSRAM，因為 run 表
> 460,800 B），DMA 那一行亦已變成 PSRAM（internal 只有 52 KB）。實況見 **§12**。

---

## 2. 實測環境

| 項目 | 值 |
|---|---|
| Board | Waveshare ESP32-S3-Zero，ESP32-S3 240 MHz，2 MB PSRAM |
| Production app | Zero-Show `d6837876`、image **705,568 B** |
| Production tasks | `render`／`pair`／`effect`（沒有 pixel／content／effect_bench） |
| Production 內容 | `/pixel` breathe、64 px、white=0 |
| Probe firmware | ESP32-S3-Matrix-EffectPerf（同一 S3；只量 CPU／記憶體，不送 9,600 燈） |
| Probe command | `0xF069`（EffectPerf） |
| Stats command | `0xF071`；burn `0xF073`；reset `0xF075` |

**設計基準（2026-11-22 明確定下）**：

| 基準 | 數字 | 用途 |
|---|---|---|
| **16 lane × 600 px** | **9,600 px** | 所有排測／配對量測的上限 |
| 真 show `tools/PC/show_test.pxld` | 37 slaves、**15,808 px**、12,444 幀、40 fps | 不規則切割的真實驗證 |
| 一個 map 的 group 數 | 目標 500 個組合（任意 `sel`） | 排版配對要表達的規模 |

**重要區分**：

- 64 px 是 production 真機輸出。
- 9,600 px 是 **CPU／memory probe**，不是 production 9,600 燈輸出。

---

## 3. 64 px production（全 PSRAM）

固定政策後重新量：

| 段 | avg | max |
|---|---:|---:|
| effect | **8 µs** | 23 µs |
| pair | **35 µs** | 86 µs |
| ├ apply | 25 µs | 47 µs |
| ├ white | 1 µs | 3 µs |
| └ commit | 9 µs | 36 µs |
| effect→pair latency | 482 µs | 491 µs |
| render encode | **363 µs** | — |
| render tx | 24 µs | — |
| render fps | **50.0** | frame 20.0 ms |

Burn 2 秒：

| 段 | 結果 |
|---|---|
| effect | **55,656 幀 / ~18,500 fps**；avg 6 µs、max 77 µs |
| pair | 257 幀（ring 限流） |
| ring full | 2,006 |
| render | 50.0 fps、enc 362 µs、tx 21 µs |

結論：64 px 走全 PSRAM **沒有破壞 50 fps**。

---

## 4. Wave table：做一次、重用

問題：之前每幀每個值都跑 program interpreter。

做法：plan 建立時預算：

```c
uint16_t wave[total];       // total 通常 256，最多 4096
wave[p] = nc_px_engine_program_value(&prog, p);
```

每幀只做 index：

```c
value = wave[(phase + i * spacing) % total];
```

| 項目 | 無 wave table | 有 wave table |
|---|---:|---:|
| 64 px effect | 46 µs | **7–8 µs** |
| 9,600 RGB gen（28,800 值） | 15.6 ms | **2.0 ms** |
| 9,600 full8 internal | 16.59 ms | **4.42 ms** |

- wave table 只在 `plan_gen` 改變時重建。
- 這是「做一次、之後重用」最值錢的一項。

---

## 5. 9,600 RGB 極限 probe

設定：

- `px=9600`
- `nv=28800`（3 值/LED，`write=rgb`）
- random permutation `table_rnd[k] = k*7919 % 9600`
- `frames=2`，每項取多次最好值
- 三次獨立 run

### 5.1 三次結果

| 項目 | run 1 | run 2 | run 3 |
|---|---:|---:|---:|
| gen（interpreter） | 15.614 ms | 15.6 ms | 15.6 ms |
| gen（wave table） | 1.996 ms | 1.99 ms | 1.99 ms |
| pair random12 | 19.968 ms | 19.967 ms | 19.968 ms |
| pair packed12 | 20.599 ms | 20.601 ms | 20.599 ms |
| pair random8（internal） | 0.971 ms | 0.971 ms | 0.971 ms |
| pair inverse8（internal） | 930 µs | 930 µs | 930 µs |
| pair block8（internal） | 967 µs | 967 µs | 967 µs |
| full random12 | 37.880 ms | 37.862 ms | 37.862 ms |
| full random8（internal） | 16.586 ms | 16.595 ms | 16.591 ms |
| **full cached8（internal）** | **4.426 ms** | **4.425 ms** | **4.409 ms** |
| mem | c12 PSRAM／c8 internal | 同左 | 同左 |

三次穩定，沒有 free heap 造成的波動。

### 5.2 為什麼 12-bit random 慢 20×

用 `esp_ptr_internal()`／`esp_ptr_external_ram()` 量到：

```text
c12_int=0  c12_ps=1   → 12-bit canvas 在 PSRAM
c8_int=1   c8_ps=0    → 8-bit canvas 在 internal（當時）
```

原因：

- 9,600 RGB 的 vals 57.6 KB ＋ c8 38.4 KB ＋ tables 38.4 KB 已佔用 internal；
  再要 76.8 KB 的 12-bit canvas 時 internal 不足，fallback 去 PSRAM。
- **不是**「四個 channel 連續但分四次 store」。
- `packed12`（2×32-bit store/px）仍是 **20.599 ms**，證明 store 數不是主因。
- 主因是 **PSRAM random write**：12-bit random 19.967 ms vs 8-bit internal random 0.970 ms。

### 5.3 固定 c8 在 PSRAM 後

| 項目 | c8 internal | c8 PSRAM |
|---|---:|---:|
| pair random8 | 0.972 ms | **10.647 ms** |
| pair inverse8 | 0.931 ms | **1.872 ms** |
| pair block8（16 px） | 0.966 ms | **1.864 ms** |
| full cached random8 | 4.423 ms | **14.060 ms** |
| **full cached inverse8** | **3.648 ms** | **4.586 ms** |
| full cached block8 | 3.689 ms | **4.583 ms** |

**固定 PSRAM 的關鍵是唔好 random write；用 destination 順序的 inverse／block，full 由 14.06 → 4.59 ms。**

---

## 6. 真實情況：一個 map 有 500 個 group（組合）

> **2026-11-22 修正**：之前這節把「500 個組合」寫成「500 條 run」，是誤讀。
> 500 是 **map 裏面 500 個 group**（組合），每個 group 係一段**有序的 `sel` 列表**
> （可以反序、隔顆、重疊、跨型別），展開就是每顆的全域 pixel index。完整推導見
> [pixel-layout-pairing.md](pixel-layout-pairing.md)。

用家澄清：

> 500 個隨機連續的組合，長度可能是 2–3 px、幾百 px、十幾 px；group 內連續，group 之間任意跳。
> 16×600 是測試基準；所有測試都基於這個設計上限。

即係 **16 lane × 600 px = 9,600 px**，由 500 個 group 任意組合而成，平均 19.2 px/group。
成本由「`sel` 段數」決定（編譯成 destination 順序的 runs 之後），唔係由 px 數或隨機程度決定。

### 6.1 內部用 destination 順序的 run 表

```c
typedef struct {
    uint32_t dst;        // 全域輸出位置（32-bit；唔再 65,535 上限）
    uint16_t src;        // 值流 index k（group 像素列表的第 k 顆）
    uint16_t count;      // 連續幾顆
    uint8_t  job;        // 邊個 mode 條目（asset／write）
} px_run_t;
```

- 由 group 的有序 pixel index 列表編譯出來：counting bucket 按 `dst` 分組，掃一次合併連續段
  （O(px+n)，唔用 qsort）；重疊寫保持 entry 次序。
- **run 數 ≈ 所有 group 的 `sel` 段數**（500 組 × 1–3 段 ≈ 500–1,500），唔係 px 數。
- 建立一次（mode／map 載入），之後每幀重用；pair 只順序掃 runs。
- 寫入次序跟 `dst` 嚴格遞增 → PSRAM 順序寫；`src` 跳只係讀值流（小 buffer）。

### 6.2 用 600 組 ×16 px 做保守 proxy

> 這是 **proxy**：600 個連續 16 px 段、段次序隨機，代表「多組、每組連續」的形狀。
> 真正的 500 個 group（任意 `sel`）要等編譯器落地後再量（見
> [pixel-layout-pairing.md](pixel-layout-pairing.md) §7）。

600 組比 500 組更多跳轉，所以量出嚟偏慢、保守：

| 情況 | pair | full（wave gen + pair） |
|---|---:|---:|
| 600×16，8-bit internal | 0.966 ms | ~3.0 ms |
| 600×16，8-bit PSRAM | 1.864 ms | ~3.9 ms |
| 完全 random，8-bit PSRAM | 10.647 ms | 14.060 ms |

500 個 group（平均 19.2 px、1–3 段）的估算：

| 路線 | pair（估） | full CPU（估） | 50 fps 佔用 |
|---|---:|---:|---:|
| **8-bit canvas（PSRAM）** | **1.5–1.9 ms** | **3.5–3.9 ms** | **18–20%** |
| **12-bit canvas + conv（PSRAM）** | **5.0–5.3 ms** | **10.4–10.7 ms** | **52–54%** |
| 12-bit values → 直接 8-bit canvas | 1.5–1.9 ms | 3.5–3.9 ms | 18–20% |

12-bit canvas 的 5.0–5.3 ms 是從 12-bit sequential range 4.9 ms + run overhead 推算；
500 個 group 的真實編譯尚未接入，這是 estimate，不是正式量測（見
[pixel-layout-pairing.md](pixel-layout-pairing.md) §7 階段 2、6）。

### 6.3 為什麼 12-bit canvas 不值得

WS2812 只有 8-bit PWM。12-bit canvas 只是中間暫存：

- 12-bit canvas = 76.8 KB PSRAM，4 次 16-bit store/px。
- 之後仍要 `nc_px_canvas12_to_8()`：**3.4 ms**。
- 12-bit canvas 版本 full **10.4–10.7 ms**，比直接 8-bit **3.5–3.9 ms** 多 6–7 ms。
- 對 WS2812 沒有好處。

**Production 正確路線：effect 12-bit values → pair 直接 `>>4` 寫 8-bit canvas。**

### 6.4 三種 table

| table | 大小 | 用途 |
|---|---:|---|
| **run table（編譯結果）** | ≈段數 × 12 B（500–1,500 → 6–18 KB） | destination 升序寫入；首選 |
| 編譯暫存（bucket／entries） | 9,600 × 6 B ≈ 57.6 KB | 換場時用，之後可重用 |
| per-pixel dest table | 9,600 × 2 B = 19.2 KB | group 原始 index 列表；編譯輸入 |
| wave table | 256 × 2 B = 512 B | 效果波形，不變 |

---

## 7. Render 的物理限制

9,600 顆 WS2812、單 lane 800 kHz：

```text
9,600 × 24 bit / 800,000 = 288 ms/幀 = 3.47 fps
```

- **16 lane × 600 px（設計基準）**：每 lane 600 × 24 bit / 800 kHz = **18 ms/幀 ≈ 55 fps**，
  16 條並行 → 9,600 px 可以 50 fps。
- 這是物理輸出限制，不是 CPU pair。
- 9,600 要 50 fps 的資料率：9,600×24×50 = 11.52 Mbit/s。
- 現時 Zero 只接一條 GPIO1 lane；16 lane 的 render 合併（next-steps §13）仍未做。

---

## 8. 目前 production 的限制

| 限制 | 現況 | 影響 |
|---|---|---|
| ~~effect frame 256 值~~ | **已解除**（§7.173：值流按 asset、`nv = pixel_n` 無上限） | — |
| ~~pair plan 8 entry／16 group／8 sel／4 range~~ | **已解除**（data-driven map／mode ＋ dst 順序 runs） | — |
| 由 group 次序直接散落寫 | 只在舊 `nc_px_pair_apply`（A/B）；production 走 runs | PSRAM random write 10.647 ms（舊路徑） |
| 9,600 random table | 只在 probe | production 未接 |
| render | 單 lane | 9,600 只有 3.47 fps（16 lane 才 ≈55 fps） |
| 64 px | 已全 PSRAM production | 50 fps 正常 |

**所以：**

- 64 px：production，effect 8 µs、pair 35 µs、render 363 µs、50 fps。
- 9,600：CPU probe；8-bit 500-run 估算 pair 1.5–1.9 ms、full 3.5–3.9 ms；
  但 production 接線（frame／run table／多 lane）未完成。
- 500 個組合（16×600）已在 **2026-11-22** 落地：data-driven map／mode ＋
  `nc_px_layout` 的 dst 順序 run 表，見 **[pixel-layout-pairing.md](pixel-layout-pairing.md)**
  §7、status §7.173。真機 probe 仍未做。

---

## 9. 指令與重現

| 指令 | 用途 |
|---|---|
| `0xF071` | 讀三任務分段計時 |
| `0xF073 [秒]` | burn（effect 全速） |
| `0xF075` | reset stats |
| `0xF069` | EffectPerf 9,600 probe |
| `0xF06B` | 讀 production 一幀 |
| `0xF06D [id]` | 切 mode |
| `0xF06F` | reload `/pixel` |

工具：

```bash
python3 tools/pipeline_stats.py --via http://127.0.0.1:8011
python3 tools/pipe_bench.py --via http://127.0.0.1:8011 --px 9600 --frames 2 --mode rgb
python3 tools/pipe_bench.py --via http://127.0.0.1:8011 --px 9600 --frames 2 --mode rgb --c8-psram
```

---

## 10. Build／測試紀錄

| 項目 | 結果 |
|---|---|
| Zero-Show | **705,568 B**、app `d6837876` |
| Matrix-Show | 689.5 KB |
| EffectPerf | 679.1 KB |
| Host tests | 20 套全綠 |
| WebMaster | 296 passed |

功能：

- 0xF06D 切 color／breathe 成功（apply 225–380 µs，視模式）
- 0xF06F reload 成功
- status tasks：只有 `render`／`pair`／`effect`

---

## 11. 一句話結論

> 所有 LED 數都走同一條 PSRAM 服務路徑：effect wave table → pair 8-bit PSRAM canvas → render PSRAM packed。  
> 64 px 實測仍然 50 fps（effect 8 µs、pair 35 µs、render 363 µs）。  
> 500 個 group（16×600 = 9,600 px）要的是一個 data-driven 的 plan ＋ destination 順序的 run 表：
> 估 pair ≈1.9 ms、full ≈3.9 ms（見 [pixel-layout-pairing.md](pixel-layout-pairing.md)）。  
> 12-bit canvas 版本約 10.4–10.7 ms，對 8-bit WS2812 沒有好處；完全 random 的 19.97 ms 只是 worst-case。  
> 9,600 真正的瓶頸是單 lane 288 ms/幀（3.47 fps），要 16 lane（每 lane 600 px、≈55 fps）才談得上 50 fps。

---

## 12. 16×600 落地審核（2026-12-02）：§1 的圖 vs 真機

§1 的政策表是按 **9,600 px 的估算**畫的（配對的成本模型、500 個 group、9,600 run 上限）。
16 lane 直驅落地之後逐項對過一次。**政策方向（BULK 全 PSRAM）成立，而且超額完成**；
偏離的是 HOT 那一行（實際全部落 PSRAM）與「編譯暫存用完即放」（實際常駐）。

真機證據：`0xF079`＋開機 log＋`0xF083`（PSRAM 槽位址 `0x3c182200`）。

| §1／圖上的項目 | 圖的假設 | 16×600 實況 | 差異原因 |
|---|---|---|---|
| HOT：wave table（internal，512 B） | 每條值流 256 值 | ✓ internal。值流長度跟 asset：`sync_breath_*` 20 值、`sync_rainbow` 3×20 = 60 值 → 40–120 B | 圖的「最多 4,096 值」從未出現；值流細到 48 KB 分支永遠唔觸發 |
| HOT：run／offset table（internal，6–18 KB） | 500 個 group × 1–3 段 | **PSRAM**：`lalloc()` 一律 `MALLOC_CAP_SPIRAM`。`sync_breath_*` 1 run = 16 B；**`sync_rainbow` 28,800 run = 460,800 B** | content 用 per-channel `sel`（≈3 run/px），唔係 500 組；圖的「最壞 9,600 run」本身低估 3× |
| BULK：canvas（PSRAM 38.4 KB） | pair 寫 canvas → 交環 | **canvas 已經冇配置**：pair 直接 `nc_px_ring_begin_ex()` 寫環格（零拷貝）。`0xF079` 的 `canvas_b` 只是 `px × 4` 算出來的數，唔係 allocation | 舊「canvas＋memset」路徑退役（`nc_px_paint_task.c` 檔頭）；`clear` 由 2.0 ms → 9–16 µs、`commit` 由 4.5 ms → 33–40 µs |
| BULK：值流 pool ×2（PSRAM 115 KB） | pixel_n = 9,600 rgb | ✓ 政策成立但**唔需要**：實際 2×60 值 = 240 B，internal | 值流是「波形表」不是「每顆一個值」（見上一行） |
| BULK：asset 表（PSRAM 8.4 KB） | — | ✓ PSRAM（`MALLOC_CAP_SPIRAM`） | 一致 |
| BULK：packed 波形（`PACK_PSRAM`） | 軟件合成 I80 波形 | **冇呢一層**：16-bit 並排直驅（LCD_CAM＋GDMA）由硬件 shift out；`CONFIG_NETCORE_PIXEL_PACK_PSRAM` 只剩歷史意義 | 直驅重寫（`lcdcam-direct-driver-plan.md`） |
| DMA：I80 緩衝「一定 internal」 | 64 px 的 3 KB 槽 | **3 × 86,800 B 全部 PSRAM**，每次 submit 前 `esp_cache_msync(86,800 B)` | 86,800×3 = 260,400 B；開機 internal 只剩 **52 KB（最大連續 31.7 KB）** → internal 根本冇可能，唔係政策選擇 |
| 編譯暫存「換場一次，之後 free」 | 355 KB 用完即放 | **常駐**：`flat` 表跟住 layout（breath 57,600 B、rainbow 172,800 B），而且 current＋next 兩份同時存在 | `flatify()` 只睇 `nruns > 0` 就展開，冇睇 `apply` 幾時會讀（`nruns ≤ 64` 走 run 路徑） |
| prd 環（4 B/px × 3 格） | — | ✓ 3 × 38,400 = 115,200 B PSRAM（`RING_PSRAM=y`） | 一致 |
| 幀率模型（pair 1.9 ms、full 3.9 ms） | 500 組、8-bit PSRAM canvas | 真機 `pair` **7.8–8.1 ms**（`apply` 佔 99%）、`enc_us` 12.3–15.5 ms；幀率 46.7–50.9 | 28,800 run × 16 B 的 run 表 + 每 run 查 job／nv；圖的 500 組模型唔適用 |

**字面上被違反的三處 size-based／fallback**（都在「細就 internal」的分支上，16×600 唔觸發）：

1. `nc_px_effect_task.c pools_alloc()`：值流 pool ≤ 48 KB → internal，否則 PSRAM。
2. `nc_i80_drv_direct.c`：DMA 槽整組 ≤ 48 KB → internal，否則 PSRAM（16×600 走後者）。
3. `nc_px_layout.c palloc()`／`lalloc()`：PSRAM 失敗會退 `malloc()`（唔會報錯）。

若要「完全照圖」，這三處要改成硬性 `MALLOC_CAP_SPIRAM`——但 16×600 的結論不會變，
因為三者在真機上都已經走了 PSRAM 分支。

**一句話**：§1 的圖在「BULK 全 PSRAM」上是對的（連 DMA 槽都落 PSRAM 了）；
唔對的是 **HOT 那行**（圖說 internal，實際係 PSRAM，因為 run 表 460 KB）同
**「編譯暫存用完即放」**（實際 flat 表常駐，而且換場時建一張用唔到的表要 33–267 ms）。
