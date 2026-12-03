# Pixel 輸出後端（pixel_encode_task 的硬件格式）

> 2026-11-25。第三層原本叫 `pixel_wave_task`；但「wave」只描述 WS2812 波形，
> 同一個任務其實要出多種硬件的線材格式，所以改名 `pixel_encode_task`（編碼）。

## 1. 角色

```text
pixel_paint_task 寫環（4 B/px：R,G,B,W）
        │
pixel_encode_task：環 → 該後端的格式（bus word／bitstream／RMT symbol／PARLIO word）
        │  只傳「格索引」隊列
render_task：DMA 完成還格 → submit → 硬件
```

`pixel_encode_task` **唔知**硬件長什麼樣：它只叫 `render` 對每條 lane 做
`acquire → encode → 入隊`；encode 由後端自己實作。新增一種硬件 = 新增一個
`nc_pixel_backend_t`，任務／`tasks.json` 不用改。

## 2. 支援矩陣

| backend 名 | 硬件 | IDF 驅動 | 狀態 |
|---|---|---|---|
| `i80` | LCD_CAM 8080（8／16 lane 並行） | `esp_lcd` + `drv_i80` | **已實作**（production） |
| `spi` | WS2801／APA102（MOSI+SCLK） | `drv_spi`（2026-12-03 由 drv_spi_led 改名） | **已實作**（production） |
| `rmt` | WS2812／WS2812W／WS2815（單線） | `drv_rmt`（2026-12-03） | **已實作**（上板驗收見 status §7.551） |
| `parlio` | P4 並行輸出（1–16 data + clk） | `esp_driver_parlio` | **未實作**（後端 adapter + pins 待做） |
| `direct` | 軟件 relay（量測） | — | 已實作 |
| `mock` | 只計數（量 CPU） | — | 已實作 |

> `driver.json` 的 `LED.backend` 由 2026-12-03 起 `rmt` 真的有 firmware 後端；
> `parlio` 仍然會大聲講「未有 firmware 支援」並停用該 lane —— 唔會靜默退到 mock。
>
> **driver 同應用分家**（2026-12-03 用家指正）：`drv_i80`／`drv_spi`／`drv_rmt`
> 都只管硬體；「這串位元是 WS2812 抑或面板」由 `render_task` 的
> `nc_i80_out.c`／`nc_pixel_backend_spi.c`／`nc_pixel_backend_rmt.c` 決定。
> 舊名 `drv_spi_led` 把應用寫進 driver，已改名。
>
> **I80 的腳位 schema**（稀疏 `data`、`-1`＝未用、自動 8↔16-bit、自動補 dummy、
> `wr`／`dc` 可省）見 [`pixel-i80-pin-schema.md`](pixel-i80-pin-schema.md)（2026-11-26 設計稿，未實作）。

## 3. 後端契約（`nc_pixel_backend_t`，見 `nc_render.h`）

每個後端要交：

- `acquire(post_seq)`：拿一條比 `post_seq` 新的環格（唔 release；hold 到 done）
- `encode(slot)`：把該格寫成硬件格式（bus word／symbol／bitstream）
- `submit(slot, seq)`：交給硬件（async；成敗要回報）
- `reclaim()`：**DMA／發射完成才** release 環格（提前還 = torn frame）
- `json()`：狀態（可選）

## 4. RMT（C 系列／S3／P4；2026-12-03 落地）

- 每條 lane 一個 RMT TX channel；driver `drv_rmt` 建 channel ＋ slots，
  adapter `nc_pixel_backend_rmt.c` 決定波形（WS2812 家族）。
- **IDF v6.1.1 的 API**：`rmt_new_tx_channel()` ＋ `rmt_new_bytes_encoder()`
  （bit0／bit1 兩個 symbol）＋ `rmt_transmit()`；完成係 `on_trans_done` 回呼。
  舊版 `rmt_config_t`／`rmt_item32_t` 已經冇。`rmt_transmit` 要求 payload 在
  internal RAM。
- 時序：`driver.json` 的 `timing`（`clk_hz`／`bit_cells`／`t0h`／`t1h`）換成
  tick（`CONFIG_NETCORE_PIXEL_RMT_RESOLUTION_HZ`，預設 40 MHz）。預設值 =
  2.5 MHz × 3 cells ⇒ bit 1.2 µs、T0H 0.4、T1H 0.8（16／32／48 tick）。
- 線材 byte 次序由 codec 決定（WS2812 = GRB；WS2812W = GRBW）。
- **reset 由「幀間 idle low」提供**：bytes encoder 送完保持低電平；render 節拍
  20 ms ≫ 50 µs。後端拒絕「上一幀未送完就排隊」（`busy_drop`）及
  「距上一幀送完 < reset 就交」（`gap_drop`），因為排隊會令兩幀之間冇 low gap。
- 腳位：`hardware.json` 的 `RMT.list[]`（`gpio`／`mode`／`dma`）；
  `driver.json` 用 `bus:{type:"rmt",index:N}`。未型別化 project 有
  `CONFIG_NETCORE_PIXEL_RMT_PIN` 過渡。
- **GDMA 係共用的（2026-12-03 釐清）**：S3 的 i80（LCD_CAM）同 RMT TX 都係
  `gdma_new_ahb_channel()` 由**同一個 AHB GDMA 池**（S3：1 組 × 5 對 = 5 TX＋5 RX）
  動態攞一條，`gdma_del_channel()` 還。**週邊通道**本身唔相交（S3 RMT 8 ch／其中 4 條
  TX-capable；i80 屬 LCD_CAM），但**DMA 通道會爭**：同時用爆 5 條 TX 就
  `ESP_ERR_NOT_FOUND`（install 時明示失敗，唔會靜默）。`dma=0` 的 RMT 只用自己
  48-word RAM，完全唔碰 GDMA。
- **DMA 由應用自動決定**（同一個 commit）：`wiring` 唔使寫 `dma`；driver 按
  frame symbols（bytes × 8）≤ 48 就用 no-DMA（1 px 燈鏈唔白佔 GDMA），更大才
  攞 GDMA，攞唔到明示降級。`dma:0/1` 只係 escape hatch。
- **成本**：600 px 一幀 ≈ 17.3 ms、9,600 px 288 ms（單線）→ RMT 係小鏈直路；
  大畫面仍然 I80。`CONFIG_NETCORE_PIXEL_RMT=y` 對 Matrix image 係 **+21,008 B**
  （esp_driver_rmt 本身）。

## 5. PARLIO（P4）

- P4 的 `esp_driver_parlio`：`parlio_new_tx_unit()` 建 data_width（1–16）＋
  output clock；`parlio_tx_unit_transmit()` 收整段 bus word，完成 callback 還格。
- 編碼與 I80 相同：`nc_px_codec_pack_bus()` 逐 tick 出 bus word（8／16-bit），
  PARLIO 的 clock 就是 bit clock。
- 與 I80 的分別：PARLIO 係 P4 新增周邊，clock／valid 可配置，唔佔 LCD_CAM；
  將來 LCD 都可以用同一條 render 輸出層。
- 腳位：`data[]`＋`clk`；`hardware.json` 未有 PARLIO typed 段（待加）。

## 6. 未做（實作順序）

1. ~~`drv_rmt` component ＋ `nc_pixel_backend_rmt.c` adapter~~ ✅ 2026-12-03（S3 上板見
   status §7.551；C3／C6 未有板）。
2. ~~`hardware.json` 加 `RMT` typed 段~~ ✅ 2026-12-03（`RMT.list[]`：
   `gpio`／`mode`／`dma`；`ncportgen`／`nc_cfg_load`／state override 已接）。
3. `drv_parlio` component（IDF `esp_driver_parlio`）＋ `nc_parlio_out.c` adapter；
   P4 板驗證。
4. `hardware.json` 加 `PARLIO` typed 段（`data[]`／`clk`／`freq`）。
5. PARLIO 要有 `bus_ok`／checksum 閘門與真機數字，才寫入 status「已支援」。
