# 每任務 CPU 時間量測（2026-12-09；S2a 之後）

> **目的**：唔靠估，直接量每個 FreeRTOS 任務佔用幾多 CPU；用嚟判斷顯示管線
> （`lvgl_loop`／`swdraw`／`lcd_out`）同 pixel 任務的實際比重。
> **板**：ESP32-S3-Control-Panel-F（cid `0x9830`）、`idf=v6.1.1`、
> ModeTest 映像（`CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y`）。
> **工具**：[`tools/bench/cpu_tasks.py`](../../tools/bench/cpu_tasks.py)。

## 1. 方法

- `status rt`（0x1101 `"rt"`）每個任務回報 `run`（累計執行 µs）＋ `rt_us`
  （FreeRTOS 原始 counter 讀數）。`CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y` 時才有。
- 取樣兩次（相隔 ~10 s）；`delta_run / wall` = **%core**（100% = 一個核完全忙）。
- 分母用「所有任務 delta 的總和」（含 IDLE0／IDLE1）；它等於兩核總容量
  （量測到的 `2.00/2 核`）。
- `rt_us` 的差值 = wall（esp_timer 原始讀數），**唔係**兩核總和，唔好做分母。
- 兩個 IDLE 的差額 = 空閒；`100 − IDLE%` = 該核忙。
- 限制：runtime counter 用 esp_timer 1 MHz、u32（約 71 分鐘溢出；區間內差值仍正確）；
  量測本身有少量 context-switch overhead。`swdraw` 係 `tskNO_AFFINITY`，只能報總量，
  唔可以分核。

## 2. 場景同結果

### 2.1 Control panel 靜止（呼吸焦點框＋計時條＋pixel 自動播放）

10.21 s；`pipe.cons` 增加 374（36.6 頁/s）；最後一頁 48,544 B、stage 6.82 ms、out 6.61 ms。
另一個 10 s 樣本：36.6 頁/s、最後一頁 750 B、stage 0.17 ms、out 0.45 ms（細頁為主）。

| 任務 | 核 | prio | run(ms) | %core | %total |
|---|---:|---:|---:|---:|---:|
| `lvgl_loop`（LVGL 生產者） | 0 | 5 | 5,424.8 | 53.1 | 26.6 |
| `swdraw`（LVGL 繪製 thread） | -1 | 3 | 5,341.3 | 52.3 | 26.2 |
| `lcd_out`（stage＋SPI＋bounce） | 1 | 6 | 4,096.6 | 40.1 | 20.1 |
| `IDLE1` | 1 | 0 | 3,069.9 | 30.1 | 15.0 |
| `IDLE0` | 0 | 0 | 1,167.6 | 11.4 | 5.7 |
| `paint`（pixel 配對／抖動） | 1 | 5 | 534.8 | 5.2 | 2.6 |
| `enc_poll` | -1 | 10 | 185.1 | 1.8 | 0.9 |
| `decode0`（NC4 解碼） | 0 | 8 | 130.3 | 1.3 | 0.6 |
| `encode`（pixel 編碼） | 1 | 6 | 102.2 | 1.0 | 0.5 |
| `effect`（pixel 效果） | 0 | 5 | 83.4 | 0.8 | 0.4 |
| `hw_gpio` | -1 | 6 | 78.9 | 0.8 | 0.4 |
| `ipc1` | 1 | 24 | 72.9 | 0.7 | 0.4 |
| `push`（pixel 推送） | 1 | 6 | 72.3 | 0.7 | 0.4 |
| `esp_timer` | 0 | 22 | 37.1 | 0.4 | 0.2 |
| `nc_log` | 0 | 2 | 20.3 | 0.2 | 0.1 |
| 其他（ipc0／main） | — | — | ~5 | 0.0 | 0.0 |

- 兩核合計：**1.585 核忙（79.3% 容量）**；core0 88.6% 忙、core1 69.9% 忙。
- 顯示三條任務合計 = **1.455 核（72.7% 容量）**。
- 重跑數值一致（`lcd_out` 39.7%、`lvgl_loop` 52.8%、`swdraw` 52.0%）。

### 2.2 同一頁＋旋鈕注入（0x1401 `enc_delta=+2`，每 30 ms，10.53 s）

| 任務 | %core（兩次） | %total |
|---|---:|---:|
| `lcd_out` | 57.4／57.4 | 28.7 |
| `swdraw` | 51.9／51.9 | 25.9 |
| `lvgl_loop` | 43.0／43.1 | 21.5 |
| `IDLE1` | 23.8／23.8 | 11.9 |
| `decode0` | **5.4／5.4**（靜止 1.3） | 2.7 |
| `IDLE0` | 5.3／5.2 | 2.6 |
| `paint` | 4.0／4.0 | 2.0 |
| `nc_log` | 0.9／0.9 | 0.4 |

- 兩核合計 **1.71 核（85.4%）**；core0 94.7% 忙、core1 76.2% 忙。
- 注入令 `decode0`（NC4 解碼）由 1.3%→5.4%，同 `nc_log` 0.1→0.9%；
  顯示任務已經飽和，注入本身唔會再推高頁率。

### 2.3 靜態頁（`settings`）— 冇任何 invalidation

10.21 s；`pipe.cons` 完全冇變（0 頁）。

| 任務 | %core | %total |
|---|---:|---:|
| `IDLE0`／`IDLE1` | 96.2／96.6 | 48.1／48.3 |
| `paint` | 2.0 | 1.0 |
| `lvgl_loop` | 2.0 | 1.0 |
| `enc_poll` | 0.9 | 0.5 |
| `ipc1` | 0.7 | 0.4 |
| `lcd_out` | 0.3 | 0.1 |
| 其他 | ≤0.3 | ≤0.2 |

- 兩核合計 **0.072 核（3.6% 容量）**；顯示任務 0.023 核（1.15%）。
- 即係：**管線本身幾乎唔食 CPU；control panel 的持續 invalidation 才是成本**。

### 2.4 每頁成本拆帳（`lcd_out` 為什麼高）

`status display.pipe` 新加 `pages_done／stage_avg_us／out_avg_us／avg_bytes`（累計平均）。
10.21 s 窗口（control panel）：

| 項目 | 數值 |
|---|---:|
| 頁數 | 241（23.6 頁/s） |
| 平均 bytes/頁 | 107,336 B |
| 平均 `stage_us`（wall） | 15.73 ms |
| 平均 `out_us`（wall） | 13.78 ms |
| `lcd_out` CPU | 5,991 ms → **24.86 ms CPU/頁** |
| SPI 80 MHz 原始下限 | 107 KB × 8 / 80 MHz = **10.73 ms/頁** |

- `nc_spi_dev_frame()` 以前用 `spi_device_polling_transmit()`（busy-wait）：
  **傳輸 10.7 ms 期間 CPU 係被佔住**。已改成 `queue_trans`＋`get_trans_result`
  （見 §2.6）；修正後呢 10.7 ms 唔再計 CPU。
- 另外要付：PSRAM→internal bounce copy（防 underflow）、CASET／RASET／RAMWR
  命令、stage 鏈（fmt LE→BE＋brightness LUT）、每頁 queue／wakeup 固定成本。
- **頁大＝union 矩形**：呼吸焦點框（卡邊）＋計時條是分開的細區，但 producer 交的是
  一個 union 矩形（~296×190），幾乎整張卡；實際變更像素少。`nc_ui_spec.c` 的註解
  已記錄同一個現象（union 296×170＝100,640 B）。
- 同一 UI 細頁狀態（36.6 頁/s、最後一頁 750 B–48 KB）`lcd_out` 40.1% core；
  大頁狀態（23.6 頁/s、平均 107 KB）58.7% core → **成本跟 bytes 走**。

### 2.5 修正：brightness=100 唔再跑 LUT（同日）

上面 2.4 追到 stage 由**兩個 full-page pass**（fmt swap＋brightness identity LUT）組成；
`nc_disp_stage_brightness(100)` 冇 early-out。改成 `process_noop` 後，同一塊板、
同一頁狀態（10.2 s、253 頁、平均 107,030 B）：

| 指標 | 修正前 | 修正後 |
|---|---:|---:|
| `stage_avg_us` | 15.73 ms | **4.24 ms** |
| `out_avg_us` | 13.78 ms | 13.91 ms |
| `lcd_out` CPU/頁 | 24.86 ms | **15.72 ms** |
| `lcd_out` 佔核 | 58.7% | **38.9%** |
| 頁率 | 23.6 頁/s | 24.8 頁/s |
| 兩核忙 | 79.3% | 78.9% |

- 修正前每頁 PSRAM 流量 ≈ fmt 214 KB＋brightness 214 KB＋bounce 107 KB＝**535 KB**；
  20 MB/s 只夠 1× 頁（5.4 ms），但實際流量係 5×，所以「20 MB/s 唔夠」其實係
  「做多咗 4 倍搬運」。
- 修正後剩 ~321 KB/頁；`out` 13.9 ms 之中 **10.73 ms 係 SPI polling busy-wait**
  （80 MHz 107 KB 物理下限），+bounce ~2.5 ms＋commands。
- 省落的 CPU 被更多頁吸收（頁率 +5%），所以兩核仍然飽和；要減總 CPU 要
  同時減「頁數／面積」，唔只係減 per-page 成本。

### 2.6 修正：SPI data 改 interrupt queue（線路時間 ≠ CPU）

**用家指正**：提交完就走，線路時間唔應該計 CPU。正確；之前的 10.73 ms 係
`spi_device_polling_transmit()` 的 busy-wait（IDF 內部 `while (!spi_hal_usr_is_done())`）。

改法：data chunk 用 `spi_device_queue_trans()` 交 DMA，再
`spi_device_get_trans_result()` block 等完成（任務 blocked、CPU 0）；command phase
仍然 polling（1–5 B）。

| 指標 | stage fix | + async SPI |
|---|---:|---:|
| `lcd_out` CPU/頁 | 15.72 ms（107 KB） | **3.63 ms**（60.4 KB） |
| `lcd_out` 佔核 | 38.9% | **13.7%** |
| 頁率 | 24.8 頁/s | **38.2 頁/s** |
| 兩核合計 | 78.9% | **71.5%** |
| `out_avg`（wall） | 13.91 ms | 8.49 ms |
| `fail`／underflow | 0／0 | 0／0 |

- Wall time（`out_avg`）仍然存在（線路要行），但**唔再計入 CPU**；task 係 blocked
  唔係 spinning。
- 省出的 CPU 變成產能：頁率 +54%，總 CPU 反而由 78.9% 降到 71.5%。
- 頁平均 107→60 KB 係 union 狀態不同；CPU/頁跌幅（4.3×）遠超 bytes 比例（1.77×）。
- 未做：真正「submit 完即走」需要 async token／double buffer（render 交 DMA 後
  可以處理下一頁，完成回呼才 reclaim）；現時係「交 DMA → block 等 → 還格」，
  CPU 0 但仍然佔住 task 的 wall time。

### 2.7 實驗：lcd_encode／lcd_out 分層＋SPI streaming

把 stage＋copy 搬出 `lcd_out`：

```text
lvgl producer → lcd_encode（copy 入 8 KB internal band＋stage）→ lcd_out
             → nc_tft_frames_begin（窗口＋RAMWR）→ frame_chunk（DMA）→ end
```

| 任務 | CPU/10.22 s | %core | CPU/頁（107 KB） |
|---|---:|---:|---:|
| `lcd_out` | 391.4 ms | **3.8%** | **1.60 ms** |
| `lcd_encode` | 1,065.3 ms | 10.4% | 4.37 ms |

- 對照 S2a：`lcd_out` 58.7%／24.86 ms/頁；async 之後（60 KB）13.7%／3.63 ms/頁。
- 頁率 23.9 頁/s、`fail=0`、underflow 0。
- `lcd_out` 只剩：窗口（2 cmd）＋RAMWR＋14 次 chunk queue／wakeup＋reclaim。
- 限制：仍然 LVGL 專用 producer API；未抽 generic source；display-only 未搬。

## 3. 觀察

1. **顯示路徑係最大單一成本**（control panel 靜止 ~1.4 核）；pixel 四任務合計
   只 ~7.7% 核（`paint` 5.4、`effect` 1.6–2.7、`encode` 1.0、`push` 0.8）。
2. **成本跟「頁數 × 面積」走**：大頁狀態 23.6 頁/s、平均 107 KB → `lcd_out` 58.7% core
   （24.9 ms CPU/頁，SPI 下限已佔 10.7 ms，因為 polling）；細頁狀態 36.6 頁/s
   → `lcd_out` 40.1% core。細頁多亦唔平——每頁固定成本照付。
3. **呼吸焦點框**（`nc_ui_spec.c` 的 `cp_frame_pulse_start()`：border_opa 每 ~16 ms 變）
   係已知設計取捨：code 註解記錄「閒置頁率 4.3→~23 頁/s」。今次量到 23.6–36.6 頁/s
   兩種頁面狀態；靜態頁可以做到 0 頁。
4. **旋鈕注入**：`decode0` 由 1.3%→5.4%，但顯示任務已飽和；頁率唔會因注入再升。
5. `rt_us` 唔係「兩核總執行時間」，係 FreeRTOS 原始 counter；用工具的分母（任務總和）
   才正確。

## 4. 可考慮的下一步（未做）

- 降低 control panel 閒置 invalidation：呼吸框更新頻率（例如 16→100 ms）、計時條
  只在整數百分比變才設 width（或每 100 ms 一次）、細 dirty 區合併策略。
- `lcd_out` 的每頁固定成本：S2b async 只重疊 stage／SPI，唔會減少固定成本；
  要減就要 batch（多個小 dirty 合一次）或 continuous window。
- stage 鏈：OSD off 時 overlay 已係 no-op；brightness=100 可否 fast-path skip LUT
  可以再量（今次冇單獨隔離）。
