# pixel paint 成本：5.3 ms → 18.6 ms 的拆帳與修正（2026-12-02・16×600）

> **一句話**：16×600 呼吸類的 `pair` 由 5.3 ms 變 18.6 ms，係**撤回「單通道 write 唔清格」那個優化**
> 之後的必然結果（每幀多一次 38,400 B memset，單通道寫法又由「整 word 順寫」變「隔 4 byte 寫 1 byte」）。
> 硬件、DMA、線路時間完全冇變。正解係**「清格一次（換 layout）」＋「無重疊 layout 可以整 word 寫」**，
> 唔係每幀 memset。
>
> 狀態：**量測＋設計稿，code 未改**。數字全部係真機（S3、COM15、`app=bce658e5`、`fw=ede5006c-dirty`）。

---

## 1. 量到的數字

模式 `sync_breath_b`（`write:"b"`、1 job、1 run、9,600 px）、`frame_interval_ms=16`：

| 來源 | 欄位 | 值 |
|---|---|---|
| `0xF071` | `pair.avg_us` | **18,644** |
| | `clear.avg_us` | **4,607** |
| | `apply.avg_us` | **14,012**（見 §2：內含 clear，實際 ≈ 9.4 ms） |
| | `white` ／ `commit` | 2 ／ 22 µs |
| | `render.enc_us` | 10,707–13,195 |
| | `render.frame_us` | 18,549–26,712 |
| | `render.starved` | 49,775／116,366（43%，全部 `s_nonew`） |
| `0xF079` | `px`／`runs`／`flat_n` | 9,600／1／9,600（`flat_b` 57,600） |
| `0xF07F` | `apply_ps_us` | **4,379**（單獨 bench，cache 熱） |
| `0xF07F` | `path_diff` | 4294967295（= 自檢冇跑，見 §8） |
| `0xF083` | DMA 槽 `memset`（86,800 B） | 10,235 µs（8.5 MB/s） |
| | canvas `memset`（38,400 B） | 1,965 µs（19.6 MB/s） |

對照 §7.546 同一個 16×600 的記錄：`pair 5,348 µs`（`clear 7 µs` ＋ `apply 5,319 µs`）。

## 2. 兩個量法陷阱（唔搞清楚會一直對唔上）

1. **`pair` 係加總**：`pair_last_us = clear + apply + white + commit`
   （`nc_px_effect_task/nc_px_pipe_stats.c:77`）。所以 18,644 = 4,607 + 14,012 + 2 + 22。
2. **`apply` 內含 `clear`**：paint 的 `a0` 取在 `nc_px_ring_begin_ex()` **之前**
   （`nc_px_paint_task.c:661`），`a1` 取在 apply 之後（:682）→ `apply_us` 包住 memset。
   真實 apply ≈ 14,012 − 4,607 ≈ **9.4 ms**，同 §1 bench 的 4.4 ms 差 2×，
   差額就係「memset 之後 38.4 KB 把 cache 洗走 → apply 要重新 fill 每條線」。

> 修正：`a0` 應該移到 memset 之後（同 `clr1` 同一個點）。呢個唔影響行為，但之後所有
> `apply` 數字都會同 bench 對得上。

## 3. 錢花在邊

### 3.1 每幀一次 38,400 B memset（`clear` 4.6 ms）

`nc_px_layout_needs_clear()`（`nc_px_layout.c:814`）現在見到 `write = r/g/b/w`
一律回 `true`；`sync_breath_b` 係 `write:"b"` → 每幀都清。9,600 px × 4 B。

### 3.2 單通道寫法由「整 word」變「隔 4 byte 寫 1 byte」

撤回路徑（`apply_runs`，`nc_px_layout.c:959`）的 `NC_PX_WRITE_B` 只寫 `o[2]`，
其餘 3 個通道靠 memset 蓋。效果：每 32 B cache line **只寫 4 B** → line 要先由 PSRAM
fill 入 cache，改完再 writeback。9,600 px ＝ 1,200 條線 × 2 次交易 ≈ 9 ms。

5.3 ms 那版做的是相反：單通道順手把其餘 3 個通道寫 0（一次 32-bit store），
整線順寫、唔使 fill → `apply 5,319 µs`。

### 3.3 bench 佐證

| 動作 | 大小 | 時間 | 換算 |
|---|---|---|---|
| DMA 槽 `memset` | 86,800 B | 10,235 µs | 8.5 MB/s |
| DMA 槽 `u32` 順寫 | 86,800 B | 6,002 µs | 14.5 MB/s |
| canvas `memset` | 38,400 B | 1,965 µs | 19.6 MB/s |
| canvas `read16` | 38,400 B | 1,005 µs | 38 MB/s |

同一條規律（§7.547 A）：**成本係摸到幾多條 32 B cache line，唔係寫幾多 byte**。
所以「只寫 1 個通道」冇慳，反而多一次 fill。

## 4. 為什麼會撤回（唔係亂改）

`sync_rainbow` 的三個 entry（r／g／b）打**同一組** 9,600 px（runs = 3 × 9,600 = 28,800），
係 compose 語義：R 寫 R、G 寫 G、B 寫 B，疊成彩色。
如果每個 entry 都順手把其餘通道清 0，後寫的 entry 會抹走先寫的通道 → 彩色塌成單色。

所以撤回係對的；錯的是補救方式——用「每幀清格」去換正確性，代價就係 §3 的 4.6 + 4~5 ms。

## 5. 正確設計

### 5.1 不變式

layout 係**靜態**：同一個 mode 之下，每個 px 每幀寫的通道組合固定（runs 由 build 決定）。
所以「永遠唔會被寫」的通道，只要喺**最後一次 layout 改變之後清一次 0**，之後就永遠係 0。
→ **唔需要每幀清格。**

### 5.2 清格時機：每個環格一次

- 環有 3 格；paint 每次 `nc_px_ring_begin_ex()` 拿到可能是任何一格。
- 做法：paint 記住「每個 slot 上次清係邊個 `plan_gen`」；第一次用（或 `plan_gen` 變）就
  `memset(p, 0, px*4)` 一次，之後嗰格唔再清。
- 需要一個由 payload 指標反查 slot index 的小 API，例如
  `int nc_px_ring_slot_of(nc_pixel_q_t *q, const uint8_t *payload)`。
- 簡單版（少一個 API）：換 layout 時由 paint 清**全部 3 格**（3 × 38,400 = 115,200 B，
  ≈ 14 ms，一次）；代價係換場瞬間可能 tear 一兩幀，但換場本身已經會黑一下。

### 5.3 寫入寬度：按「有冇重疊」分兩種

| layout | 判斷（build 時） | 寫法 | 效果 |
|---|---|---|---|
| **無重疊**：每個 px 只有一個 run 覆蓋（breath／純色／單通道） | owner count 全部 == 1 | 單通道都可以寫**整 32-bit word**（值放自己通道、其餘 0） | 整線順寫，`apply` 回到 ~5 ms |
| **有重疊**：多個 job 寫同一 px（rainbow） | 有 px owner > 1 | 只寫自己嘅 byte，靠 5.2 嘅「清一次」保證其餘通道係 0 | `apply` 維持 ~7.7 ms，但唔再每幀清 → 慳 4.6 ms |

### 5.4 重疊判斷怎麼做

`nc_px_layout_build()` 收尾（runs／flat 都建好之後）：

1. `uint8_t *own = heap_caps_calloc(px, 1, SPIRAM)`（9,600 B，build 一次，之後 free）；
2. 逐個 run、逐個 px `own[run->dst + x]++`；
3. 對每個 run：全部 px `own == 1` → `run->excl = 1`；否則 0。
4. flat 表路徑（runs > 64）用同一份 `own` 生成 `l->excl` bitmap（px/8 = 1,200 B），
   `apply_flat` 查 bitmap 決定寫 1 byte 定 4 byte。

`NC_PX_APPLY_RUNS_MAX (64)` 的門檻維持不變。

### 5.5 `needs_clear()` 的去向

刪掉「每次 apply 前問一次」的用法；保留函數只作 debug 或直接移除。清格責任搬去 5.2。

## 6. 改動清單（精確位置）

| 檔案 | 位置 | 改什麼 |
|---|---|---|
| `firmware/components/sw/pixel/include/nc_px_layout.h` | `nc_px_lrun_t` | 加 `uint8_t excl;`（padding 有位） |
| | `nc_px_layout_t` | 加 `uint8_t *excl;`（bitmap，`flatify` 一併配置／釋放） |
| `nc_px_layout.c` | `nc_px_layout_build()` 收尾 | §5.4 的 owner count → `run->excl`／`l->excl` |
| | `apply_runs()` 單通道 case（:947–970） | `excl` 時寫整 u32（例：B → `0x00FF0000` 形式的 word 寫入，其餘通道 0） |
| | `apply_flat()` 單通道 case（:871–879） | 查 `l->excl` bitmap，同上 |
| | `nc_px_layout_needs_clear()`（:814） | 只留 debug 用途；production 唔再叫 |
| `firmware/components/tasks/pixel_paint_task/nc_px_paint_task.c` | :661–682 | ① `a0` 移到 memset 之後；② 用 §5.2 的 per-slot 清格取代每幀 `memset` |
| `firmware/components/sw/pixel/nc_pixel_q.c`／`include` | 新 API | `nc_px_ring_slot_of(q, payload)`（由 payload 反查 0..slots-1） |

## 7. 預期數字（驗收門檻）

| 情境 | 現在 | 改完預期 |
|---|---|---|
| `sync_breath_b`（write=b、1 run） | `pair` 18.6 ms（clear 4.6 ＋ apply 9.4） | **`pair` ≈ 5.3 ms**（clear ≈ 0、apply ≈ 5.3） |
| `sync_rainbow`（28,800 runs、3 重疊） | `pair` ≈ 12.3 ms（clear 4.6 ＋ apply 7.7） | **`pair` ≈ 7.7 ms**（clear ≈ 0） |
| 幀率 | 43–50 fps | breath **50+ fps**、rainbow 46–50 fps |
| 顏色 gate | — | rainbow **必須三色**；breath 唔可以有殘色 |

## 8. 回家重試步驟

```bash
# 0) 建置（一定要 WSL：cmake 的 compiler probe 需要 named pipe）
wsl.exe -e bash -lc 'cd /mnt/c/<repo> && IDF_PATH=/home/user/esp/esp-idf \
  python3 make.py build ESP32-S3-SuperMini --project ESP32-S3-SuperMini-16lane-espnow --tests --no-doctor'

# 1) 燒錄
python tools/ota.py --port COM15 --addr 0x0001 \
  artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane-espnow.bin

# 2) 16×600 配置（store-relative 路徑；寫 /data/config/... 會 err_write_fail）
python tools/nc4_file.py --port COM15 --addr 0x0001 put modules/lab/sync_lab/config/hardware-i80-16x600.json /config/hardware.json
python tools/nc4_file.py --port COM15 --addr 0x0001 put modules/lab/sync_lab/config/driver-16x600.json   /config/driver.json
python tools/nc4_file.py --port COM15 --addr 0x0001 delete /cache/state.ncst
python tools/nc4_file.py --port COM15 --addr 0x0001 delete /cache/state.ncst.bak

# 3) 量穩定態（reset 統計 → 等 25 s → 讀）
python artifacts/_invest/multi_probe.py --port COM15 --addr 0x0001 --settle 15 \
  --cmd-arg 0xF081:01 --cmd 0xF075 --reset-wait 25 --cmd 0xF071 --cmd 0xF079 --cmd 0xF07F
```

驗收看這幾欄，唔好靠「有燈」：

- `clear.avg_us` **≈ 0**（只會在換場那一幀大）
- `apply.avg_us` 呼吸類 **4.4–5.5 ms**、rainbow **7–8 ms**
- `pair.avg_us` 呼吸類 **≈ 5.3 ms**
- `render.frame_us` 呼吸類 **≈ 18.5 ms 以下**、`starved` 的 `s_nonew` 佔比下降
- `0xF07F` 的 `path_diff` **= 0**（flat 表同 run 迴圈輸出一致）

## 9. 未解／要留意

1. **`0xF07F` 的 `path_diff` 回 0xFFFFFFFF**：函數的前置條件失敗（`flat == NULL` 或 buffer NULL）。
   呢個自檢本來就係用嚟防「兩條 apply 路徑寫出唔同結果」——彩虹單色事件就係呢類 bug。
   要查係邊個前置條件唔成立（可能係 `flat` 指去 hot place 之後為 NULL，或者量測那一刻
   layout 未 ready）。
2. **apply 9.4 ms vs bench 4.4 ms**：主要係 memset 洗 cache 之後的 re-fill；§5 的做法應該
   一併消除，但要實測確認。
3. **DMA 槽 memset 特別慢**（86,800 B 要 10.2 ms，canvas 同尺寸比例只需 4.4 ms）：
   可能同 `esp_cache_msync(86,800 B)` 或 DMA 讀取競爭有關；如果之後要開 chunk（§7.547 D），
   呢條數會直接影響可行性。
4. 呢份只係設計稿。`chunk_px` pump（DMA 完成驅動）仍然係下一個結構性工作，
   同本文件嘅改動唔衝突。

---

## 附：本次量測用過的指令

```bash
python artifacts/_invest/multi_probe.py --port COM15 --addr 0x0001 --settle 20 --cmd 0xF071 --cmd 0xF079
python artifacts/_invest/multi_probe.py --port COM15 --addr 0x0001 --settle 12 --cmd 0xF07F --cmd 0xF083
python tools/nc4.py --port COM15 --addr 0x0001 status sys
python tools/nc4_file.py --port COM15 --addr 0x0001 get /pixel/modes/sync_breath_b.json artifacts/_invest/breath_b.json
```
