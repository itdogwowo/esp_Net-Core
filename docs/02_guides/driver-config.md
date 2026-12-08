# `driver.json`：應用硬件（device）層設定指南

> **這一頁給誰**：要微調 `/data/config/driver.json`（尤其 LED）的人。
> **一句話**：**腳位永遠在 `hardware.json`**；`driver.json` 只講「用邊個 backend、引用邊條 bus、
> 幾多 lane、每 lane 幾粒、線材格式、時序」。
>
> 目前 firmware **只有 LED 已實作**（另有 `WS2812`／`led` 別名）。TFT／PCA9685／SDcard／
> PCA9685／GT1151Q／HUSB238／uartMotor／XL9555 寫 `enable=1` 會開機大聲 warn、唔會生效。
>
> 生成狀態：[`ports/presets/STATUS.md`](../../ports/presets/STATUS.md)（兩個中央示範的實際值）
> ｜schema 一覽：[`config-schema.md`](config-schema.md) §1
> ｜權威 code：`firmware/components/sys/config/nc_cfg_load.c` 的 `apply_devices()`／`apply_dev_led()`

---

## 1. 三個位置、邊個贏

| 次序 | 位置 | 邊個改 | 幾時生效 | 備註 |
|---|---|---|---|---|
| 1（最高） | 裝置 FAT `/data/config/driver.json` | USB MSC／WebMaster／`nc4_file.py` | **reboot** | B02 讀；舊名 `devices.json` 都接受（只限 FAT） |
| 2 | `ports/project/<chip>/<board>/data/config/driver.json`（project 鏡像） | 開發者 | rebuild＋OTA；裝置已有舊檔要 `fs_format` 才重新 seed | CMake 優先嵌入這個檔；由 `sync_driver_presets.py` 從板層生成 |
| 3（build-time 真相） | `ports/hardware/<chip>/<board>/driver.json` | 開發者 | rebuild（`--fresh`） | `ncportgen` 生成 `preset_driver.json` 嵌入；板子換了就是改這裡 |

- **seed 只補缺**：FAT 已有 `driver.json` 就永遠唔覆蓋；要出廠狀態：
  `nc4_file.py set '{"System":{"fs_format":1}}' 1` → reboot。
- **腳位不在這裡**：LED 的資料腳在 `hardware.json` 的 `I80.list[]`／`SPI.list[]`；
  `driver.json` 用 `bus:{type,index}` 引用。改腳位要改 `hardware.json`（runtime 可改，reboot 生效）。
- 驗證一致性：`status cfg` 的 `act.match`（FAT 的 hardware／driver 同 build 預置一唔一致）、
  `schema.bad`（code 造出的 record 同 schema 有冇 drift）。

---

## 1.5 定案形狀：`LED_WS2812`（2026-11-28；2026-12-03 加 RMT）

> **新 project／新 pair 一律用這個形狀**。legacy `LED` 段仍然接受（過渡；
> 時脈式燈 WS2801／APA102 目前仍然用 `LED`），但唔應該再喺新設定度出現。

```json
{
  "version": 1,
  "LED_WS2812": {
    "enable": 1,
    "list": [
      { "bus": { "type": "i80", "index": 0 }, "px": 256, "order": "GRB", "d_stay": 0 },
      { "bus": { "type": "i80", "index": 1 }, "px": 256, "order": "GRB", "d_stay": 0 }
    ]
  }
}
```

- **一份 `LED_WS2812` 只表達一個 backend**（legacy `nc_led_cfg_t` 只有一個 bus）：
  `list[0].bus.type` 決定 family，其餘 item 一定要一致。
- `bus` 引用 hardware 層**同一個名的 list**（腳位永遠不在這裡）：

  | `bus.type` | `bus.index` 意思 | `list` 限制 |
  |---|---|---|
  | `i80` | 第幾條 data line（0..N-1，對 `wiring.I80.list[0].data[]`） | 1..16 項；`lanes` = 項數 |
  | `rmt` | `wiring.RMT.list[]` 的通道 index（gpio 在該通道） | **只可以 1 項**（一條通道一條線；多線 RMT 要等 render 支援多後端） |

- `px` = 每條線幾顆：
  - i80：每條線可以有自己內容／不同 px（frame = Σpx、DMA 時間 = max(px)、短線尾出 reset）；
  - rmt：一條線，`px` 就是整條。
- `order`：`GRB`／`RGB` → `ws2812`；`GRBW`／`RGBW` → `ws2812w`。
- **冇 `timing`／`format`／`backend`／`lanes`**：格式由 `order` 決定、時序由 driver 內建預設。
- `enable=0` = 整組明確唔用（`list` 可以空）；`enable=1` 但 list 空 = invalid。
- runtime：FAT 的 `/data/config/driver.json` 同一個形狀；`apply_devices()` 優先讀
  `LED_WS2812`，冇才讀 legacy `LED`（`devices.json` 係舊名，仍然接受）。
- 其他系列（`LED_PWM`／`LED_PCA9685`／`LED_APA102`）config 已預留，backend 未實作。

## 2. 完整可複製範例

### A. S3 + 1 lane × 256 px WS2812（GPIO1，直驅 I80）— 你手上 Zero 類

`hardware.json`（腳位）：

```json
"I80": {
  "enable": 1,
  "list": [ { "data": [1], "freq": 80000000 } ]
}
```

`driver.json`：

```json
{
  "version": 1,
  "LED": {
    "enable": 1,
    "backend": "i80",
    "bus": { "type": "i80", "index": 0 },
    "lanes": 1,
    "px": 256,
    "format": "ws2812",
    "timing": { "pclk_hz": 2500000, "bit_cells": 3, "t0h": 1, "t1h": 2 }
  }
}
```

build 層要開直驅＋相同幾何（`sdkconfig.defaults`；改完 `--fresh`）：

```text
CONFIG_NETCORE_PIXEL=y
CONFIG_NETCORE_PIXEL_I80=y
CONFIG_NETCORE_PIXEL_I80_DIRECT=y
CONFIG_NETCORE_PIXEL_I80_PINS="1"       # 同 hardware.json data 對上（Kconfig 是 fallback）
CONFIG_NETCORE_PIXEL_I80_LANES=1
CONFIG_NETCORE_PIXEL_LEDS=256
CONFIG_NETCORE_CONTENT=y
```

> 直驅版只 route 真正接燈的 lane；`data` 之外的 dummy 腳唔會出現在波形（真面板走 esp_lcd，
> 要齊 data／WR／DC，見 [`pixel-i80-pin-schema.md`](../03_notes/pixel-i80-pin-schema.md)）。

### B. 2 lane × 256 px（中央示範 `s3-generic-psram`）

```json
{
  "version": 1,
  "LED": {
    "enable": 1, "backend": "i80", "bus": { "type": "i80", "index": 0 },
    "lanes": 2, "px": 256, "format": "ws2812",
    "timing": { "pclk_hz": 2500000, "bit_cells": 3, "t0h": 1, "t1h": 2 }
  }
}
```

- `hardware.json` 的 `I80.list[0].data` 要有 **≥ 2 支**（例：`[14, 15]`）。
- 總像素 = `lanes × px` = 512；`system.json` 的 `num_pixels` 寫 512（資訊用，方便核對）。
- 環大小 = `64 B 表頭 + px×4` × 3 格 × lane 數。

### C. SPI 時脈式燈（APA102／WS2801）

```json
{
  "LED": {
    "enable": 1, "backend": "spi", "bus": { "type": "spi", "index": 0 },
    "lanes": 1, "px": 300, "format": "apa102",
    "timing": { "pclk_hz": 4000000 }
  }
}
```

- `hardware.json` 的 `SPI.list[0]` 要 `enable=1`、`mosi`／`sck` ≥ 0（可選 `baud`；driver 的
  `pclk_hz` 有寫就蓋過 `baud`）。
- 時脈式格式（`ws2801`／`apa102`）一定走 SPI；歸零碼格式（`ws2812*`／`ws2815`）走 I80 或 RMT。

### C2. RMT 單線歸零碼（WS2812／WS2812W／WS2815；2026-12-03）

`hardware.json`（`wiring.json` 同一個形狀；**腳位永遠在這裡**）：

```json
"RMT": { "enable": 1, "list": [ { "gpio": 48, "mode": "tx" } ] }
```

- **`dma` 唔寫＝自動**：driver 按「一幀幾多 symbol」（bytes × 8）決定——
  ≤ 48（通道自己的硬件 RAM）就 no-DMA、唔佔 GDMA；更大才向 GDMA 攞，攞唔到會
  明示降級（W＋照跑）。要強制就寫 `"dma": 0`／`"dma": 1`（escape hatch）。

`driver.json`（定案形狀 `LED_WS2812`）：

```json
{
  "version": 1,
  "LED_WS2812": {
    "enable": 1,
    "list": [
      { "bus": { "type": "rmt", "index": 0 }, "px": 1, "order": "GRB", "d_stay": 0 }
    ]
  }
}
```

- `bus.index` = `RMT.list[]` 的通道 index；**一個通道一條線，list 只可以 1 項**
  （要兩條 RMT 線就要兩份 config／等 render 支援多後端）。
- 格式由 `order` 決定（`GRB`→`ws2812`、`GRBW`→`ws2812w`）；有時脈線的燈
  （WS2801／APA102）**唔可以**走 rmt，一定用 SPI。
- 時序用 driver 內建預設（2.5 MHz × 3 cells：bit 1.2 µs、T0H 0.4、T1H 0.8）；
  RMT tick 解析度係 `CONFIG_NETCORE_PIXEL_RMT_RESOLUTION_HZ`（預設 40 MHz）。
- image 要編 `CONFIG_NETCORE_PIXEL_RMT=y`（**project** 的 sdkconfig.defaults；預設 n，
  大約 +21 KB）。冇編就上板會大聲報錯並跳過 lane。
- RMT 係**單線**：600 px 一幀 ≈ 17.3 ms。大畫面用 I80（多線並行），RMT 留給小鏈
  同「唔想用 I80 一堆 dummy 腳」的板。
- 驗收 project：[`ESP32-S3-SuperMini-RMT`](../../ports/project/S3/ESP32-S3-SuperMini-RMT/project.json)
  （1 px、GPIO48；status §7.551）。

### D. 唔點燈但要量 CPU（EffectPerf 類）

```json
{ "LED": { "enable": 1, "backend": "mock", "lanes": 1, "px": 9600, "format": "ws2812" } }
```

或直接 `enable:0`（有宣告但唔用燈）→ render 只留 mock lane。兩者都唔會碰 GPIO。

---

## 2.5 TFT 面板（2026-12-05 起支援）

> 分層規矩同 LED 一樣：**腳位在 `hardware.json`，參數在 `driver.json`**。
> 唔係「揀 mode」——SPI／QSPI 線寬由 `wiring.json` 的 `SPI.list[].GPIO.data[]` 長度自動決定。

### 位置一：`wiring.json`（腳位，唯一出處）

```json
"SPI": { "enable": 1, "list": [
  { "baudrate": 80000000, "phase": 0, "polarity": 0,
    "GPIO": { "sck": 21, "miso": -1, "data": [14] } }
] },
"TFT": { "enable": 1, "bus": { "type": "spi", "index": 0 },
         "GPIO": { "cs": 11, "dc": 12, "rst": 13, "bl": 10 } }
```

- `SPI.list[i].GPIO.data[]`：1／2／4／8 條 → 線寬自動（`mosi` 係 `data[0]` 的別名）。
- `TFT.bus.type`：`"spi"` → index 指 `SPI.list`（含 QSPI）；`"i80"` → index 指 `I80.list`
  （data[]／wr／dc／freq 由 I80 段提供，TFT 只補 cs／rst／bl）。
- `TFT.GPIO`：`cs` 必填；`dc` SPI 可 -1（QSPI）、I80 用 I80 段的 dc；`rst`／`bl` 可 -1。
- **TFT 四支腳唔可以再放 `PIN.list`**（兩個 owner claim 同一支腳＝開機 hwcheck 衝突）。

### 位置二：`driver.json`（裝置參數，唔准寫腳位）

```json
"TFT": { "enable": 1, "bus": { "type": "spi", "index": 0 },
         "profile": "ST7789", "width": 240, "height": 320,
         "rotation": 90, "color_order": "RGB", "invert": 0, "init_variant": 0 }
```

| 欄位 | 意思 | 合法值 |
|---|---|---|
| `profile` | 面板型號 → **完整 descriptor 檔**（init／display regs／模式／variants） | `ports/_panels/<PROFILE>.json`（schema 見 `ports/_panels/README.md`；目前 ST7789） |
| `width`／`height` | raw（直向）解析度；只作 board 覆核（renderer 用 descriptor 值） | 同 descriptor 一致；例外／窗口版先好改 |
| `rotation` | UI 方向 | 0／90／180／270（本板橫屏＝90；MADCTL 由 driver 算，UI 唔准再送） |
| `color_order` | RGB／BGR | 顏色紅藍互換時改 |
| `invert` | inversion | 0／1 |
| `init_variant` | 初始化深度（ST7789 0–3） | variant 0＝本板（舊專案真機驗證） |
| `brightness` | 背光亮度 0–100（預設 100；只係**出廠預設**） | renderer LEDC PWM（GPIO10）；失敗 fallback GPIO 兩級。UI slider 改亮度會經 state manager 寫 NVS（`display/bright`），reboot 保留；想回復預設：`brightness.set 100` 或清 NVS |

### `driver.json:TFT.pipeline`（顯示緩衝管線；可選，2026-12-06）

```json
"TFT": { "enable": 1, "profile": "ST7789", "width": 240, "height": 320,
         "rotation": 90, "color_order": "RGB", "invert": 0, "init_variant": 0,
         "pipeline": {
           "slots": 3, "tile_lines": 20,
           "stages": [
             { "stage": "fmt" },
             { "stage": "brightness", "percent": 80 },
             { "stage": "gamma", "gamma": 220, "brightness": 100 },
             { "stage": "border", "color": 63488, "width": 2 },
             { "stage": "checksum" }
           ] } }
```

- 缺 `pipeline` 段 = 預設 `["fmt","brightness"(100%)]`、slots 3、tile 20 行。
- `slots` 0–6（0=預設 3）；`tile_lines` 0–24（0=預設 20；LVGL partial 高度＋環 payload 一齊變）。
- stage 按 array 次序執行，全部只食 buffer、in-place；`fmt` 的 target 由 panel descriptor 決定（唔准寫）。
- 可用 stage：`fmt`／`brightness`(percent)／`gamma`(gamma,brightness)／`contrast`(percent)／
  `gain`(r,g,b)／`posterize`(step)／`invert`／`fill`(color)／`border`(color,width)／`checksum`。
- `color` 係 RGB565 0..65535（例 63488 = 0xF800 紅、31 = 0x001F 藍）。
- 改完 `/data/config/driver.json`（NC4 FILE `/config/driver.json`）＋reboot 生效；
  `status display.pipe` 會顯示 `lines`／`slots`／`stages`（例 `fmt,brightness,gamma`）。
- 解析錯（未知 stage／參數超範圍）：`status cfg` invalid＋開機 log 大聲講；可用 stage 照用。

### build gate：`project.json "display": true`

只有 `display:true` 的 project 會 fetch／編 LVGL（`-DNC_DISPLAY=ON`）；其他 project 完全唔見。
project `sdkconfig.defaults` 有 LVGL pool／refresh 兩個選項（見 project 檔註解）。

### 驗證

```bash
python3 tools/nc4.py --port <PORT> --addr 0x<CID> status display
# {"display":{"en":1,"panel":"ST7789","src":"embed","w":320,"h":240,"rot":90,
#             "madctl":96,"fmt":1,"qspi":0,"fps":5,"draws":N,"px":N,"fail":0,"flush_fail":0,
#             "ui":{...}}}
python3 tools/nc4.py --port <PORT> --addr 0x<CID> status cfg     # act.run 應有 tft
```

> panel descriptor 可以 runtime 覆蓋：FAT `/data/panels/<PROFILE>.json`（壞檔 fallback 內嵌＋log）。
> `src` = `embed`／`fat`；`fmt` = 0 RGB565_LE／1 RGB565_BE／2 RGB888。
> `profile` 選 descriptor；descriptor 的 `transport.kind` 會同 config 揀嘅 backend 核對，
> SPI descriptor 掛 I80／I80 descriptor 掛 SPI 會直接拒絕（唔會靜默錯協議）。

> ⚠ STATUS 預設用**單播**（`--addr`）；FF 廣播 STATUS 預設 DROP（2026-12 政策），
> 「廣播冇回覆」唔代表板死。

### 常見陷阱

| 症狀 | 原因 | 處理 |
|---|---|---|
| 板起但 `status display.en=0` | `wiring.TFT.enable=0`／`driver.json TFT.enable=0`／`display` 任務 level=-1 | 兩處 enable=1；`tasks.json` 加 display entry（或 `fs_format` 重 seed） |
| 黑屏但 `draws` 增加 | 背光／面板供電／接線；或 `bl` 冇填而面板要控制 | 睇硬體；`TFT.GPIO.bl` 填好；比對舊專案接線 |
| 顏色反／方向錯 | `color_order`／`rotation` | 改 `driver.json`（唔使改 code） |
| 開機 hwcheck 腳位衝突 | TFT 腳同時在 `PIN.list` | 由 `PIN.list` 搬去 `TFT.GPIO` |
| `status display` 冇呢個 key | image 唔係 `display:true` 的 project（NC_DISPLAY=OFF） | 確認 project.json＋rebuild |

### 2.6 ENC（旋轉編碼器＋兩鍵；2026-12-06 typed）

`wiring.json`（腳位唯一出處）：

```json
"ENC": { "enable": 1, "list": [
  { "GPIO": { "a": 41, "b": 42, "confirm": 2, "back": 1 },
    "invert": false, "steps": 1 }
] }
```

| 欄位 | 意思 |
|---|---|
| `a`／`b` | 正交 A/B（必填，且唔可以同腳） |
| `confirm` | 旋鈕按下（-1 = 冇；本板 GPIO2，舊名 encC） |
| `back` | 返回鍵（-1 = 冇；本板 GPIO1，舊名 btn） |
| `invert` | 反轉旋轉方向 |
| `steps` | 每格步數 1–4（0 = 1） |

- `nc_cfg_load` 會 typed 解析（`nc_enc_cfg_t`）；hwcheck 會 claim 四支腳（`enc` owner）。
- `drv_enc`：A/B 任一 edge 入 ISR，4-state 表解碼（`nc_enc_decode_step`）；按鈕 falling edge＋
  30 ms debounce latch。API：`nc_enc_drv_take_delta/confirm/back`。
- UI 映射（display_task）：轉→`nc_ui_focus_next`、confirm→`nc_ui_confirm()`、back→`nc_ui_exit()`
  （= page.back）。`status display.input` 有 `en/edges/presses/longs/virt/raw/pos`
  （`pos` ＝累計 detent 步數；每次有 delta 會 log `ENC delta=%+d pos=%d`，對齊舊
  ControlPanelTask 的 `enc_pos`／`[CP] enc_delta`，2026-12-08）。
- 原 `PIN.list` 的 `encC`／`btn` 已搬入 `ENC.GPIO`（避免兩層 claim 同一腳）。

## 3. LED 10 個 schema key（`driver.json:LED.*`）

| key | JSON 路徑 | 型別 | schema 範圍／enum | 實際 parser（`nc_cfg_load.c`） | 作用 |
|---|---|---|---|---|---|
| `LED_ENABLE` | `LED.enable` | bool | 0..1 | 收 `true/false` 或 `1/0` | 1 = 用這組燈 |
| `LED_BACKEND` | `LED.backend` | enum | none／i80／spi／rmt／parlio／direct／mock | 未知字串 → invalid＋**停用**；缺 → 只留 mock | i80／spi／rmt 係 production；parlio 未實作（lane 停用＋log）；direct／mock 量測用 |
| `LED_BUS` | `LED.bus.index` | i8 | -1..15 | **-1..1**（第 3 點，見 §4） | 引用 `hardware.I80[.]`／`hardware.SPI[.]`；-1 = 冇 bus |
| `LED_LANES` | `LED.lanes` | u8 | 1..16 | 1..16；I80 會 clamp 到實際有效腳數 | 幾條並行資料線（SPI 只 1） |
| `LED_PX` | `LED.px` | u16 | 1..65535 | 1..65535 | **每條 lane** 幾顆；總數 = lanes × px |
| `LED_FMT` | `LED.format` | enum | ws2812／ws2812w／ws2815／ws2801／apa102 | 未知 → invalid＋回落 `ws2812` | 線材格式（GRB／GRBW／時脈式） |
| `LED_CLK` | `LED.timing.pclk_hz` | u32 | 1,000,000..80,000,000 | **100,000..80,000,000**；別名 `clk_hz` | I80 取樣時鐘；SPI 時鐘 |
| `LED_BIT_CELLS` | `LED.timing.bit_cells` | u8 | 1..64 | **0..8**；0 = 用格式預設 | 一個 bit 幾個時鐘 |
| `LED_T0H` | `LED.timing.t0h` | u8 | 0..64 | **0..8**；0 = 用格式預設 | 0 碼高電平 cell 數 |
| `LED_T1H` | `LED.timing.t1h` | u8 | 0..64 | **0..8**；0 = 用格式預設 | 1 碼高電平 cell 數 |

- timing **唔寫／寫 0** → 用格式預設（`nc_px_wave_default()`）；WS2812 常用
  `pclk_hz 2,500,000、bit_cells 3、t0h 1、t1h 2`（1.2 µs/bit）。
- `backend` 同 `bus.type` 要一致（i80 ↔ `"i80"`、spi ↔ `"spi"`、rmt ↔ `"rmt"`）；
  唔一致 → invalid＋停用。
- `bus.index` 指唔到／`hardware` 的對應 bus `enable=false`／腳位不全 → **該 lane 停用＋log**，唔會靜默退 mock。

---

## 4. 已知：schema 範圍同 parser 有出入（2026-11-27）

`nc_state_set_*()` 只驗 schema；`nc_cfg_load.c` 的 JSON parser 有自己一套範圍。兩者未完全對齊：

| 欄位 | schema | parser 實際 | 後果／建議 |
|---|---|---|---|
| `LED.timing.bit_cells` | 1..64 | 0..8 | >8 會被 parser 當 invalid（保留 0 → 用格式預設）。**寫 2..8** |
| `LED.timing.t0h`／`t1h` | 0..64 | 0..8 | 同上；WS2812 通常 1／2 |
| `LED.timing.pclk_hz` | ≥ 1 MHz | ≥ 100 kHz | 寫 ≥1 MHz 最安全 |
| `LED.bus.index` | -1..15 | -1..1 | 現時硬件每個 chip 最多 1–2 條 I80；用 0 最穩 |
| `LED.px`／`lanes` | 1..65535／1..16 | 相同 | ✅ |

> 經 `status set`／`nc_state_set_*()` 寫入的值只驗 schema；如果寫咗 parser 唔收的範圍，
> boot 時 state override 可能直接套入 cfg（繞過 parser）。**微調時以本表「parser 實際」為準**，
> 長遠要對齊 schema ↔ parser（已列入待修）。

---

## 5. 驗證（改完 driver 之後）

```bash
# 1) 靜態：JSON／schema 範圍／四層四任務
python3 tools/preset_check.py
# 2) 裝置：config 有冇 parse 問題、state hit、schema drift
python3 tools/nc4.py --port <PORT> status cfg
#    → cfg.dev 的 miss/bad/inv/unk；state.hit／schema.bad；act.match
# 3) 燈有冇真係出：show 映像用 0xF06B 取最近一幀
python3 tools/show_verify.py --via http://127.0.0.1:8011 --max-led 40
#    或 python3 tools/nc4.py --port <PORT> raw 0xF06B
# 4) 記憶體：環／packed 在 PSRAM 定 internal
python3 tools/nc4.py --port <PORT> status mem
# 5) 任務：四層四任務 level=4 started=1 running=1
python3 tools/nc4.py --port <PORT> status tasks
```

開機 log 會印（tag `devices`／`render`）：

```text
devices: /data/config/driver.json（led=開 px=256 lanes=1 backend=i80；未支援已開=0）
render: 輸出層就緒：1 道 lane、50 fps（frame_interval_ms=20）；lane0 = i80（環 i80.prd）
```

- `inv` > 0＝有欄位超範圍／型別錯（parser 會用預設值或停用該組）；
- `unk` > 0＝未知欄位（打錯名／未支援段）；
- `未支援已開` > 0＝寫了未實作的 device，firmware 大聲 warn、唔會生效。

---

## 6. 常見陷阱

| 症狀 | 原因 | 處理 |
|---|---|---|
| 燈全黑但 `status tasks` 四條 running | `backend` 寫了未實作值（parlio）→ lane 停用；或 `hardware.I80.enable=0`；或 backend=rmt 但 image 冇編 `CONFIG_NETCORE_PIXEL_RMT` | 改回 `i80`／`spi`／`rmt`（並確認對應 Kconfig）；check log「這道 lane 停用」 |
| 只著一部分 | `lanes` > hardware data 有效腳數（I80 會 clamp）；`px` 同實際鏈長不符 | 對齊 `I80.list[].data` 長度同 `px` |
| 顏色次序錯（紅藍互換） | `format` 寫 `ws2812w`（GRBW）但線材係 GRB | 改 `ws2812`；白通道格式才用 `ws2812w` |
| 改咗 FAT `driver.json` 冇效 | 改錯 layer（改 project 鏡像但冇 rebuild＋`fs_format`） | 直接改 FAT 就 reboot；或 rebuild 後 `fs_format` 重 seed |
| `act.match=0` | FAT 的 driver／hardware 同 build 預置唔同 | 正常（改過 FAT）；想一致就改 build 層或 `fs_format` |
| `px` 改了但畫面舊 | `/data/pixel` 內容、ring 幾何或 `system.num_pixels` 未同步 | 改 system.num_pixels（資訊）＋重上 show 內容；`fs_format` 重 seed |
| 寫 `enable:1` 的 PCA9685／SDcard／GT1151Q 冇反應 | 未實作 | 預期；log 有 warn（鐵律 9：唔靜默） |

---

## 7. 相關

- 中央示範：`ports/presets/s3-generic-psram/`（有 PSRAM）、`s3-generic-nopsram/`（冇 PSRAM）；
  實際值＋驗證狀態：[`ports/presets/STATUS.md`](../../ports/presets/STATUS.md)
- key 一覽：[`config-schema.md`](config-schema.md)｜分層理由：[`config-layers.md`](../03_notes/config-layers.md)
- I80 腳位／直驅 vs esp_lcd：[`pixel-i80-pin-schema.md`](../03_notes/pixel-i80-pin-schema.md)
- runtime driver 化歷史：status §7.291–.303、`docs/03_notes/state-system.md`
