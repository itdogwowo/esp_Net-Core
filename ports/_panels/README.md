# `_panels/` — 面板 descriptor（文件化面板驅動，2026-12-06 起）

> **一句話**：一份 JSON = 一個型號的完整驅動（初始化指令＋顯示指令＋模式設定）。
> 加型號＝加檔案；`tools/panel_pack.py` build 時打包內嵌，renderer 按 id 取用。
> 腳位**永遠**在 `ports/hardware/<chip>/<board>/wiring.json`，descriptor 唔准有腳位。

## 檔案規則

- 檔名 = `id`（大小寫不敏感），例 `ST7789.json`。
- 由 `tools/panel_check.py` 驗（run_all 有閘）；由 `tools/panel_pack.py` 打包。
- firmware 內建全部 descriptor；runtime 可以用 FAT `/data/panels/<id>.json` 覆蓋
  （壞檔 fallback 內嵌＋大聲 log，避免黑屏 boot loop）。
- `driver.json:TFT.profile` 選型號；`width/height/rotation/color_order/invert/init_variant`
  係 board 層 override（預設值喺 descriptor `panel` 段）。

## Schema（v1）

```jsonc
{
  "version": 1,
  "id": "ST7789",
  "desc": "人看的說明",
  "transport": {                 // ① 介面（renderer backend 交叉核對）
    "kind": "spi",               // spi | i80 | rgb | dsi
    "lanes": 1,                  // 1/2/4/8（I80 = 8/16）
    "dc": true,                  // 4-wire SPI（false + lanes>1 = QSPI）
    "qspi": { "cmd_opcode": "0x02", "write_opcode": "0x32" }
  },
  "panel": {                     // ② 模式設定（board 可 override）
    "width": 240, "height": 320, // raw（直向）
    "x_offset": 0, "y_offset": 0,
    "rotation": 90, "color_order": "RGB", "invert": false,
    "color_format": "RGB565_BE", // RGB565_BE / RGB565_LE / RGB888
    "init_variant": 0,           // 0..3 → variants[N]
    "backlight_active": 1
  },
  "madctl": { "rot": ["0x00","0x60","0xC0","0xA0"], "bgr_bit": "0x08" },
  "colmod": { "RGB565": "0x55", "RGB888": "0x66" },
  "regs": {                      // ③ 顯示指令 opcode
    "slpout": "0x11", "madctl": "0x36", "colmod": "0x3A",
    "caset": "0x2A", "raset": "0x2B", "ramwr": "0x2C",
    "inv_on": "0x21", "inv_off": "0x20", "dispon": "0x29"
  },
  "init": [                      // ④ 初始化指令（有序）
    { "op": "cmd", "cmd": "slpout", "delay_ms": 120 },
    { "op": "cmd", "cmd": "madctl", "mode": "madctl" }, // 值由 rotation/color_order 計
    { "op": "cmd", "cmd": "colmod", "mode": "colmod" }, // 值由 color_format 揀
    { "op": "variant" },                                // 展開 variants[init_variant]
    { "op": "inv" },                                    // 按 invert 送 inv_on/off
    { "op": "cmd", "cmd": "dispon", "delay_ms": 50 }
  ],
  "variants": {                  // 同型號不同面板（電壓／porch／gamma）
    "1": [ { "cmd": "0xB2", "data": ["0x0C"] } ],
    "2": [], "3": []
  },
  "display": { "xy_bytes": 2 }   // CASET/RASET 座標 byte 數
}
```

數值可以係 int 或 `"0x.."`；`cmd` 可以係 `regs` 名或直接 `"0x.."`。

## 新增型號流程

1. 加 `<ID>.json`（照上面 schema；初始化序列由面板 datasheet／廠商 demo 抄）。
2. `python3 tools/panel_check.py` → PASS。
3. `driver.json`：`"profile":"<ID>"`、尺寸／rotation；板子 `wiring.json` 腳位照舊。
4. build＋上板目視（顏色／方向／窗口）；QSPI 面板就把 `SPI.GPIO.data` 填 4 條、`TFT.GPIO.dc=-1`。
5. 有同型號不同面板 → 用 `variants`（多份 init 深度）或另加一個 descriptor id。
