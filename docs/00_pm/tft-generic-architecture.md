# TFT／顯示架構通用化（2026-12-09 起草）

> **用家指示**：「TFT 的架構問題。`mp_Net-Core`、`mp_lcd_bus` 這些是參考資料，
> 我想把大多數東西保持通用。」
>
> **狀態（2026-12-09）**：**S1（契約 v2＋控制腳抽象）＋ S1.5（改名 sw/tft＋型號 class）＋
> S2a（display backend 搬入 render_task＋雙頁 ring）已落地並上板驗證**（status §7.741–§7.743）；
> S2b（async token／continuous window／32 KB chunk 統一）起逐期做。
> 呢份文件係現況審計＋目標架構＋分期；每期都要 build＋host test＋上板回歸。
>
> **參考**：
> - `C:\...\mp_Net-Core`：`slave/lib/hw/TFT.py`（通用 TFT＋panel 子類）、
>   `slave/lib/sys/bus_adapter.py`（SPI/I80/I2C/RGB adapter 同一組 API）、
>   `doc/02_guides/04_lcd_bus.md`／`05_tft_usage.md`（async DMA、chunk、present）。
> - `C:\...\mp_lcd_bus`：C 層通用總線模組（SPI/I80/RGB/DSI/I2C）、非同步 queue、
>   frame_buffer／flush、off-bus control pins。
> - 本 repo 現有：`docs/00_pm/panel-descriptor-plan.md`（R1/R2 已完成）、
>   `docs/00_pm/display-pipeline-plan.md`、`docs/03_notes/tft-display.md`。

---

## 1. 現況（2026-12-09，S2a 之後）

```
lvgl_task（只生產）── job／2 頁 ring（PSRAM slot）──► render_task
  · LVGL＋UI                                · display backend（nc_display_backend.c）
  · 持久整頁 frame／dirty rect                 · 面板 boot／背光／stage 鏈／OSD overlay
  · OSD 內容（文字／bars）                     · tft submit → bus_spi／bus_i80
                                                     ├─ panel descriptor JSON（ports/_panels）
                                                     ├─ cmd／write_pixels（nc_tft_bus_ops_t）
                                                     └─ RST／背光 GPIO＋LEDC（tft ctrl）
```

- **輸出層只有一個**：`render_task` 的 `lcd_out` loop；`lvgl_task` 唔再摸 panel／總線／
  stage 鏈，只交 `{slot,px,rect,fmt,seq,OSD overlay}` job（`include/nc_display_out.h`）。
- **雙頁 ring**：2 個整頁 slot（PSRAM，各 153,600 B）＋queue；render stage／submit
  上一頁時，LVGL 可以畫下一頁。冇空 slot 就保留 dirty（背壓，唔掉頁）。
- **stage 鏈**（`nc_disp_stage`，純 C）搬入 `sw/tft`，由 render 的 display backend
  按 `driver.json:TFT.pipeline` 建鏈；overlay 每頁由 job 帶入。
- **PSRAM DMA 陷阱（上板實測）**：雙頁 ring 之後 CPU（LVGL／pack／stage）同 SPI DMA
  同時讀寫 PSRAM，`spi_master` 報 `DMA TX underflow`；`drv_spi` 加 16 KB internal
  bounce（PSRAM 來源先 copy 再 DMA）後 fail=0。代價 `h_int` 48.5→31.6 KB。
```

- **面板型號＝資料**：`ports/_panels/<ID>.json` 的 init／regs／MADCTL／COLMOD／variants；
  加型號唔使改 C（R1/R2 已完成）。
- **總線種類＝backend**：`nc_tft_bus_ops_t` 只有 `cmd()`／`write_pixels()`／
  `lanes()`／`has_dc()`；renderer 自己砌 CASET／RASET／RAMWR／offset／rotation。
- **輸出**：同步；`nc_tft_submit()` 回嚟＝整筆送完。pipeline 有 3 格 tile 環，
  但 output loop 仍然逐塊等 SPI／I80 完成。
- **控制腳**：RST／BL 由 renderer 直接 GPIO／LEDC；`main.c` 用 B04 claim。
- **支援度**：SPI（1/2/4/8 線）／I80 命令面板；RGB／DSI 只有 enum，冇 backend。
- **實測**（Control-Panel-F ST7789 320×240 SPI）：`fail=0／flush_fail=0`；
  動畫 busy 時 ~23 頁/s（見 status §7.676 之後），有撕裂／殘影風險。

## 2. 架構問題（通用性）

| # | 問題 | 證據／影響 |
|---|---|---|
| P1 | **window／RAMWR 協議綁死 renderer** | `tft.c` 直接送 CASET／RASET／RAMWR；RGB／DSI 面板冇呢組命令（framebuffer 直接掃描），所以加 backend 都入唔到 renderer。 |
| P2 | **bus 契約太窄** | `nc_tft_bus_ops_t` 冇「視窗」「present」「完成等待」「能力」概念；總線差異（SPI 命令相位／I80 DC／RGB no-op）滲入 renderer。 |
| P3 | **同步輸出、冇 async token** | `write_pixels()` 阻塞；舊專案 `write→wait/pending`＋double buffer 可令 DMA 同 stage／LVGL 重疊（舊專案 25→31 fps）。 |
| P4 | **冇 TE／vsync 同步** | 動畫更新同 panel scan 冇對齊 → 撕裂／殘影；舊專案 RGB 有 VSYNC 回調，I80 有 `on_color_trans_done`。 |
| P5 | **panel 控制（RST／BL／TE）直接 GPIO＋LEDC** | 板子用 I2C expander（XL9555）／PMIC 就唔通用；亦令 `sw/` 直接摸 GPIO，違反「硬件擁有權」。 |
| P6 | **panel descriptor 只覆蓋 command panel** | 冇 `mode: framebuffer`／frame buffer 尺寸／porch／pclk 等 RGB／DSI 參數；RGB 面板資料無處可放。 |
| P7 | **read-ID／自動選型未做** | 同一 firmware 換 panel 要改 `driver.json`；舊專案有 read-ID probe 計劃（R3）。 |
| P8 | **型號庫太少** | 只有 ST7789／ST7796；舊專案 9 個控制器（ST7735／GC9A01／ILI9341／NV3030B／RM67162／SH8601…）。 |
| P9 | **chunk／PSRAM 記憶體策略散落** | 32 KB 分塊、PSRAM 直送、DMA-capable buffer 規則喺各 backend／task 各寫一次；舊專案有 `buffer_alloc`／chunked session 統一。 |

## 2.5 輸出層邊界（用家提醒 2026-12-09）

> 「留意 `firmware/components/tasks/render_task`，最終會有他來交出所有緩衝。」

- **`render_task` 係最終唯一嘅 buffer 交付者**：pixel／LED 同 LCD／TFT 都經佢交硬件；
  `lvgl_task` 只負責生產頁面 buffer（同 pixel 生產者對等），唔應該自己摸 panel／總線。
- 而家嘅 `render_task.lcd_out` 已經係「硬體提交喺 render 任務 context」；但
  `nc_display_out_step()` 仍住喺 `lvgl_task`（stage 鏈＋renderer submit）。呢個係過渡：
  目標係將「display backend」搬入 `render_task`（同 pixel backend 同一個輸出層），
  `lvgl_task` 只交 `{px,x,y,w,h,bytes,fmt,seq,ready}` job／環格。
- 所以下面嘅 `display_core`（panel＋bus ops＋panel ctrl）**唔會**再開一條自己嘅
  輸出 loop／task；佢只係 render_task 其中一個 backend 用嘅**面板／總線庫**。
  分期 S2（render_task display backend）就係完成呢個邊界。

```
lvgl_task（生產頁面） ──job/環──► render_task（唯一輸出層）
                                   ├─ pixel backend（LED）
                                   └─ display backend（TFT；用 display_core）
```

## 3. 目標架構（通用核心）

```
board wiring.json / driver.json        ← 只有「事實」：腳位、bus index、panel profile、控制腳
        │
        ▼
┌──────────────────────────────────────────────────────────────┐
│ display_core（與 chip／board 無關）                           │
│                                                              │
│  nc_panel_t（descriptor）                                    │
│    · command panel：init／regs／MADCTL／COLMOD／offset        │
│    · framebuffer panel：width/height/porch/pclk/TE            │
│    · mode：command | framebuffer                              │
│                                                              │
│  nc_tft_bus_ops_t（總線能力＋動作）                        │
│    caps：WINDOW_CMD | FRAMEBUFFER | ASYNC | TE                │
│    cmd()                                                      │
│    set_window(win_desc, x,y,w,h)   ← 命令總線送 CASET/RASET； │
│    write_pixels(rect, buf, bytes)      RGB 只記 rect／no-op    │
│    present()／wait(token)          ← framebuffer flush／DMA   │
│    lanes()／has_dc()                                          │
│                                                              │
│  nc_tft_ctrl_ops_t（控制腳抽象）                            │
│    reset(pulse)  backlight(on,pct)  wait_te(timeout)          │
│    實作：GPIO/LEDC、I2C expander（XL9555）、PMIC（AXP）…       │
└──────────────────────────────────────────────────────────────┘
        │
        ▼
bus_spi / bus_i80 / bus_rgb / bus_dsi（司機層；esp_lcd 或自研）
```

**責任邊界**
- `display_core` 只識 descriptor＋caps＋ops；唔識 GPIO／SPI 寄存器／board 名。
- 總線 backend 只識「送命令」「送資料」「等完成」「framebuffer flush」；
  唔識面板型號（descriptor 話俾佢聽 window 命令）。
- 控制腳由 board 提供 `nc_tft_ctrl_ops_t`；renderer 唔再 `gpio_set_level`。
- UI／pipeline／pixel 全部唔變：`nc_tft_submit({pixels,rect,fmt})` 仍是唯一入口。

**相容策略**
- SPI／I80 命令面板：`caps=WINDOW_CMD`，行為同今日一樣（CASET/RASET 由 backend 送，
  RAMWR 仍由 `write_pixels` 帶）；舊 descriptor 唔使改。
- RGB／DSI：`caps=FRAMEBUFFER|TE`，`set_window` 只記 rect，`write_pixels` blit 入
  frame buffer，`present()` 等 vsync；renderer 自動唔送 CASET／RASET。
- 控制腳：`nc_tft_cfg_t` 新增 `ctrl`（NULL＝今日的 GPIO/LEDC 預設實作），
  舊 board 零改動。

## 4. 分期

| 期 | 內容 | 驗收 |
|---|---|---|
| **S1 ✅** | 契約 v2：`caps`／`set_window`／`present`／`wait`（optional）；SPI／I80 backend 實作；renderer 唔再砌 CASET／RASET；`nc_tft_ctrl` 抽象＋GPIO/LEDC 預設實作 | S3 ST7789 行為不變（`status display` 同一組數字、上板目視）；renderer_test／panel_test／i80_backend_test 全綠；build 0 warning |
| **S1.5 ✅** | 型號 class 改名／落地：component `display_renderer`→`sw/tft`；`nc_renderer_*`→`nc_tft_*`；`st7789.c`／`st7796.c` class＋`nc_tft_class_t` registry；bus adapter→`tft_bus_spi.c`／`tft_bus_i80.c`；控制腳→`tft_ctrl_gpio.c` |
| **S2a ✅** | display backend 搬入 `render_task`（面板／stage 鏈／overlay／submit／亮度）；`lvgl_task` 只生產頁面 job；2 頁 ring（PSRAM double buffer）＋背壓；PSRAM→SPI internal bounce | 已達：host 41/41、build 0x18a5f0；上板 `fail=0`／`drops=0`、underflow 0；滾動頁率 13.4→18.5 頁/s（+38%）、靜止 14.1→20.6（+46%）；`h_int` 48.5→31.6 KB（最終 lazy 30.9）；display-only（pixel=n）補 LCD-only render task，production OTA `en=1/fail=0` |
| **S2b** | async 輸出：`write_pixels` 回 token；backend 用 double buffer／等待上一筆完成；continuous window（`begin/present`）；chunk 32 KB 統一 | stage 同 SPI 真重疊；`fail=0`；host test＋上板 soak |
| **S3** | RGB framebuffer backend（P4 用 esp_lcd／IDF 6.1）＋ TE 同步；descriptor schema 加 framebuffer 段 | P4 RGB 面板上板（有硬件才做）；模擬／host 測試 |
| **S4** | 面板型號庫（由舊專案搬 9 個 controller）＋ read-ID probe＋自動選 profile | panel_check／host 測試；有面板就上板 |
| **S5** | 多 display／mirror／rotation 組合（如需要） | 按需求 |

## 5. 主要風險

| 風險 | 對策 |
|---|---|
| 改 window 責任會影響所有 panel | S1 保持命令序列 byte-for-byte 一致；用 renderer_test mock 驗 CASET/RASET 順序，再上板對照 |
| async 令 buffer 生命週期複雜 | token＋pipeline slot 擁有權；timeout／error 明示；先 S3（S3 板）後 P4 |
| 控制腳抽象拖慢現有板 | 預設 GPIO/LEDC 實作同今日一樣；board 唔提供 ctrl 就自動用預設 |
| RGB／DSI 冇硬件 | 只落 backend＋unit test；有 P4 面板才上板，唔靠估 |
| 一次改太多 | 每期獨立可 build／可回退；S1 唔 touch pipeline／UI |

## 6. 需要用家拍板

1. **總線責任**：同意「window／present／wait 由 bus ops 負責，renderer 變薄」？
   （舊專案做法；推薦）
2. **先做邊期**：S1（契約＋控制抽象，低風險）→ S2（async／TE）→ S3（RGB/DSI）？
3. 有冇**具體痛點**要優先：P4 RGB 上屏？S3 動畫撕裂？expander 控制腳？型號庫？
