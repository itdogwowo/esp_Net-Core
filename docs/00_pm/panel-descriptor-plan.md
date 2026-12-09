# 面板文件化＋統一渲染器 — 設計與落地計劃

> 2026-12-09：component `display_renderer` 改名 `sw/tft`；`nc_renderer_*` → `nc_tft_*`；型號 class 目錄後續加（下文歷史名稱保留）。


> **狀態**：2026-12-06 起草；**R1 ✔**（SPI/QSPI＋ST7789 文件化＋renderer，上板，status §7.589）；
> **R2 ✔**（I80 backend＋config 鏈＋ST7796 I80 descriptor，host 驗證，status §7.591；本板冇 I80 硬件未實機驗）。
> **目標板**：`ports/hardware/S3/ESP32-S3-Control-Panel-F`（ST7789 240×320 SPI）。
> **前置**：M1/M2 已完成（`drv_spi`＋`drv_tft`＋LVGL＋JSON UI runtime；status §7.587／§7.588）。

## 0. 用家定案（2026-12-06）

> 「型號之間的差異其實只有**初始化指令**、**顯示指令**兩種，然後就是**設定模式**這些，
> 所以完全可以用文件表達一個型號的驅動。……另一個設計就是**渲染器**，我們應該透過渲染器
> 來顯示；我的目標是**所有這些總線都會透過它來顯示**。」

⇒ 兩個正交的「多樣性」要分開：

| 多樣性 | 放邊 | 表達方式 |
|---|---|---|
| **總線種類**：SPI／QSPI／OPI／I80／RGB／DSI／I2C | **renderer bus backend**（C，少量） | 一個 backend 一組 ops；renderer 唔知線材細節 |
| **面板型號**：ST7789／ST7735／GC9A01／ILI9341… | **panel descriptor file**（JSON，多份） | init／display／mode 全部資料化；加型號＝加 JSON |

## 1. Panel descriptor v1（`ports/_panels/<ID>.json`）

一份 descriptor = 一個型號嘅完整驅動資料。分四塊：

```jsonc
{
  "version": 1,
  "id": "ST7789",
  "desc": "240×320 SPI 面板（本板 Control-Panel-F）",

  // ① 介面（renderer 用；腳位仍然只在 wiring.json）
  "transport": {
    "kind": "spi",              // spi | i80 | rgb | dsi（backend 家族）
    "lanes": 1,                 // 1/2/4/8 → 線寬自動
    "dc": true,                 // 4-wire SPI（false = QSPI 協議）
    "qspi": { "cmd_opcode": "0x02", "write_opcode": "0x32" }
  },

  // ② 設定模式（board 可 override；預設放呢度）
  "panel": {
    "width": 240, "height": 320,
    "x_offset": 0, "y_offset": 0,
    "rotation": 90,             // 0/90/180/270
    "color_order": "RGB",       // RGB｜BGR
    "invert": false,
    "color_format": "RGB565_BE",
    "init_variant": 0,
    "backlight_active": 1
  },

  // ③ 顯示指令（regs：opcode 對照）＋ ④ 初始化指令（init：有序 sequence）
  "regs": {
    "slpout": "0x11", "madctl": "0x36", "colmod": "0x3A",
    "caset": "0x2A", "raset": "0x2B", "ramwr": "0x2C",
    "inv_on": "0x21", "inv_off": "0x20", "dispon": "0x29"
  },
  "init": [
    { "op": "cmd", "cmd": "slpout", "delay_ms": 120 },
    { "op": "cmd", "cmd": "madctl", "mode": "madctl" },   // 值由模式設定計
    { "op": "cmd", "cmd": "colmod", "mode": "colmod" },
    { "op": "variant" },                                   // 展開 variants[N]
    { "op": "inv" },                                       // inv_on／inv_off
    { "op": "cmd", "cmd": "dispon", "delay_ms": 50 }
  ],
  "variants": {
    "1": [ { "cmd": "0xB2", "data": ["0x0C","0x0C","0x00","0x33","0x33"] } ],
    "2": [ ... ], "3": [ ... ]
  },

  // ⑤ 顯示層參數（window 格式；多數面板 2-byte 座標）
  "display": { "xy_bytes": 2 }
}
```

- 數值接受 `"0x.."` 字串或十進位；`cmd` 可以係 `regs` 名或直接數值（特殊命令）。
- `op` 種類：`cmd`（raw 命令）、`variant`（展開 variant 表）、`inv`（按模式選 inv_on/off）、
  `delay`（純延時）。
- 新增型號 = 加一份 JSON（＋`panel_check` 驗證＋上板目視）；**唔使改 C**。
- 新增總線 = 加一個 renderer backend（`cmd`／`write_pixels`／`wait`）。

## 2. 渲染器（renderer）

```
LVGL / UI / JPEG / 任何畫面來源
        │  draw_bitmap(x,y,w,h,pixels)（native 或指定 format）
        ▼
┌───────────────────────────────────────────────┐
│ components/display/renderer                    │
│  · panel descriptor 解讀（madctl/colmod/inv）  │
│  · RST／背光 GPIO、init sequence、delay        │
│  · set_window：caset/raset（+offset）          │
│  · draw：ramwr＋像素（色彩格式轉換）           │
│  · 統計／last_err／status                      │
├───────────────────────────────────────────────┤
│ nc_render_bus_ops_t（每個總線一個 backend）     │
│  cmd(cmd,param,n)  write_pixels(ramwr,buf,len) │
└───────┬──────────────┬──────────────┬──────────┘
     bus_spi        bus_i80        bus_rgb/dsi…
   （nc_spi_bus）  （nc_i80_drv）    （後續）
```

- **LVGL 只識 renderer**（不再直接 call drv_spi／drv_tft）。
- renderer 唔識 pixel／LED／NC4；renderer 唔直接寫 register（交 backend）。
- 腳位仍然只在 `wiring.json`；descriptor 唔准有腳位（`panel_check` 會擋）。
- panel 選擇：`driver.json:TFT.profile` → descriptor id；runtime 可以 FAT
  `/data/panels/<id>.json` 覆蓋（壞檔 fallback 內嵌＋大聲 log，避免 boot loop）。

## 3. 檔案佈局（目標）

```
ports/_panels/
  README.md                 schema／規則
  ST7789.json               ← 由 drv_tft 的 C 表搬過來（真值）
  ST7735.json ...           之後逐型號加
firmware/components/display/renderer/
  include/nc_renderer.h     public API（display_task 用）
  include/nc_render_bus.h   backend contract（bus_spi／bus_i80…實作）
  nc_renderer.c             init／window／draw／backlight／stats
  nc_renderer_panel.c       descriptor JSON → struct（可 host test）
  bus_spi.c                 SPI/QSPI backend（nc_spi_bus）
  bus_i80.c                 R2：I80 backend（nc_i80_drv）
  nc_panels_gen.c           由 tools/panel_pack.py 生成（所有 descriptor 內嵌）
tools/panel_pack.py         ports/_panels/*.json → C 表（build 時）
tools/panel_check.py        schema／規則驗證（run_all gate）
```

**移除**：`firmware/components/driver/drv_tft/`（C profile 表退役；邏輯搬 renderer）。

## 4. 驗收（R1：SPI/QSPI＋ST7789）

- [x] `panel_check` 全 PASS；ST7789 descriptor 同舊 C 表數值一致（panel_test 24/24）。
- [x] `panel_pack` 生成表；renderer 由 JSON 完成 init／window／draw。
- [x] display_task 只用 renderer；LVGL flush 照舊；`status display` 加 `panel`／`src`／`fmt`。
- [x] build 0 warning；host tests 全綠（panel_test 改 parser／pack 測試；run_all 33/33）。
- [x] 上板：畫面與 §7.588 一致（中文 settings 頁）、`draws=6 fail=0`、reboot 穩定；
      UI 熱載入不受影響。
- [x] 改 descriptor：FAT `/data/panels/ST7789.json` 改 `color_format` → `status display.fmt` 1→0；
      刪檔 reboot 回復 `embed/fmt=1`（證明文件驅動，唔使 rebuild）。

## 5. 里程碑

| 階段 | 內容 |
|---|---|
| **R1** | descriptor schema＋packer＋renderer＋SPI/QSPI backend；ST7789 文件化；上板回歸 |
| **R2 ✔** | I80 backend（同一 renderer／descriptor；`transport.kind=i80`）＋config 鏈（TFT.bus.type）＋ST7796 descriptor；drv_i80 補 cmd 相位 API；host 驗（renderer_test 71／i80_backend_test 22）；真機待 I80 面板 |
| **R3** | RGB/DSI backend 介面預留（P4）、read-ID probe（有 MISO 時自動選 profile）、多 panel 同時？、descriptor 熱載入 |
| **R4** | 舊專案 9 個控制器表逐個搬＋硬件驗（ST7735 offsets／GC9A01 round／ILI9341…） |

## 6. 風險

| 風險 | 對策 |
|---|---|
| FAT descriptor 壞 → 開機黑屏 | 內嵌 fallback＋明示 log；只喺 parse 成功先取代內嵌 |
| JSON 解析喺 main task（8 KB stack） | R1 上板量 main HWM；必要時 renderer init 搬 display task loop |
| descriptor 表達力不足（業界面板有奇葩命令） | `regs` 只係常用名；`init` 准直接數值 cmd；真係唔够就升 `schema version` 加 op |
| 移除 drv_tft 影響其他 board | 只有 display:true project 用；其他 project 唔編 display；`drv_tft` 無其他引用（先 grep 確認） |
| 行為回歸 | 上板目視＋`status display` draws／fail／spec 對照 §7.588 |
