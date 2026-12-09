# TFT 顯示：通用 SPI／QSPI 匯流排＋面板驅動＋LVGL（2026-12-05 落地）

> **用途**：解釋顯示子系統的分層、契約、配置形狀、量測與未做事項。
> **狀態**：M1（驅動＋LVGL＋示波器外可驗的部分）已上板；**QSPI 面板未有硬件**、
> async DMA 與 JSON UI runtime 屬 M1b／M2。
> **相關**：[`driver-config.md`](../02_guides/driver-config.md)（TFT 設定章）、
> [`display-lvgl-plan.md`](../00_pm/display-lvgl-plan.md)（分期）、`ui_design/README.md`（UI 設計層）。

---

## 0. TL;DR

> **2026-12-06 更新（R1/R2）**：面板層由 C `drv_tft` profile 表改成
> **`tft`＋文件化 panel descriptor**（`ports/_panels/*.json`）；
> **SPI／QSPI／I80 已走同一個 renderer**（I80 未實機驗，見 §5），RGB／DSI 只加 bus backend。
> 舊 `drv_tft` 已移除；新契約見 §2.2、§3.4 同 [`panel-descriptor-plan.md`](../00_pm/panel-descriptor-plan.md)。
>
> **2026-12-09 更新（S2a）**：`lvgl_task` 只做 LVGL＋頁面生產；**stage 鏈、panel submit、
> 背光全部搬入 `render_task` 的 display backend**（`nc_display_backend.c`）。兩個整頁
> job slot（PSRAM）令 stage／SPI 同 LVGL 下一頁重疊。真機頁率 +38%（status §7.743）。

- **四層（現況）**：`drv_spi`（匯流排）→ **`tft`**（panel descriptor＋init/window/draw＋
  stage 鏈）→ `lvgl_task`（LVGL／UI／頁面生產者）→ `render_task`（display backend：stage＋submit）。
- **線寬／協議自動**：由「bus 有幾條 data 線＋device 有冇 DC」決定；config 唔使揀 mode：
  | bus data 線 | DC | 行為 |
  |---|---|---|
  | 1 | 有 | 傳統 4-wire SPI：cmd 時 DC=0、param/data DC=1 |
  | 1 | 冇 | 純串流（燈鏈／sensor） |
  | 2/4/8 | 冇 | QSPI/OPI 面板協議：`0x02`+addr（cmd）、`0x32`+addr（RAMWR）、data 多線 |
- **driver 唔綁 LCD**：`drv_spi` 只識 bus／device／相位；`tft` 只識
  panel descriptor 同 backend ops；LVGL 在 `display_task`。
- **面板命令序列係資料（文件）**：`ports/_panels/<ID>.json` 的 init／variants 表
  （ST7789 variant 0–3 照舊專案真機值），換型號＝加 JSON，唔使改驅動邏輯。
- **上板實測**（Control-Panel-F、ST7789 240×320 橫屏）：`panel ST7789 320×240 rot90 MADCTL 0x60`、
  `draws` 持續增加、`fail/flush_fail=0`、45 s soak 0 panic／0 WDT。
  2026-12-06 R1 再驗：同一 firmware 用 FAT `/data/panels/ST7789.json` 改 `color_format`
  → `status display.fmt` 1→0（檔案驅動行為），刪檔 reboot 回復。
  2026-12-06 R2 再驗（host，冇 I80 硬件）：`renderer_test` 用 mock I80 backend＋`ST7796.json`
  跑同一 renderer（init／MADCTL／CASET-RASET／RAMWR／BE swap）71/71；
  `i80_backend_test` 驗 chunk（10 B → 4+4+2）、RAMWR 前導、timeout 22/22。

---

## 1. 檔案與責任

| 檔案 | 責任 | 唔應該做 |
|---|---|---|
| `firmware/components/driver/drv_spi/nc_spi_bus.c` `.h` | host install（1/2/4/8 data 自動）＋device（CS／DC）＋`cmd`／`frame` 多相位 transaction | 唔識面板／像素／LVGL |
| `drv_spi/nc_spi_drv.c` `.h` | 舊「同步送位元流」介面（LED 後端）＝新 bus 的相容層 | 唔好再加新功能（新代碼用 `nc_spi_bus.h`） |
| `firmware/components/sw/tft/tft.c` | `nc_tft_*`（install／init／window／draw／backlight／stats）；**所有總線共用** | 唔識 LVGL／UI／任務／具體總線 |
| `tft/tft_panel.c` | descriptor JSON → struct（純 cJSON，host test 可編） | 唔識硬件 |
| `tft/st7789.c`／`st7796.c`＋`tft_class.c` | 型號 class（舊項目 `class ST7789(TFT)` 等）＋註冊表；預設＝descriptor，class 只覆寫特殊行為 | 唔識硬件 |
| `tft/tft_ctrl_gpio.c` | 預設面板控制腳（RST／背光 GPIO／LEDC）；board 可換 expander／PMIC | 唔識面板協議 |
| `tft/tft_bus_spi.c` | SPI／QSPI backend（`nc_spi_bus`） | 唔識面板語義 |
| `tft/tft_bus_i80.c` | I80 backend（`nc_i80_drv`；分 chunk＋同步等 DMA） | 唔識面板語義 |
| `ports/_panels/<ID>.json` | 型號真值：init sequence／display regs／模式設定／variants | 唔准有腳位 |
| `tft/nc_disp_stage.c` `.h` | 顯示 stage 鏈（fmt／brightness／γ／overlay…；純 C） | 唔識面板／硬件 |
| `firmware/components/tasks/lvgl_task/` | LVGL init、UI、flush cb、頁 ring（2 個整頁 slot）＋queue、5 ms 節拍、status JSON | 唔直接改 pixel／NC4；**唔碰 panel／spi／i80／stage** |
| `firmware/components/tasks/render_task/nc_display_backend.c` | display backend：panel boot、stage 鏈、OSD overlay、背光、`nc_tft_submit`、亮度請求 | 唔識 LVGL／UI |
| `firmware/main/main.c` | B04 claim TFT 四支腳；status `cfg.act` 的 `tft` unit；status `display` weak block | 唔直接碰面板 |

**腳位 claim**：TFT 四支腳由 `wiring.json` 的 `TFT.GPIO` 提供，B04 用 owner `display` claim；
唔再放 `PIN.list`（2026-12-05 之前的形狀會撞 `hw_gpio` 的 `gpio` owner——第一次 enable PIN 時踩過）。

---

## 2. 契約

### 2.1 `nc_spi_bus_*`（面板與非面板共用）

```c
nc_spi_bus_install(&(nc_spi_bus_cfg_t){ .sck=21, .data={14,-1,...}, .n_data=1,
                                        .clock_hz=80000000, .mode=0 }, &bus);
nc_spi_dev_add(bus, &(nc_spi_dev_cfg_t){ .cs=11, .dc=12 }, &dev);
nc_spi_dev_cmd(dev, 0x2A, caset, 4);            // 命令＋參數（1-lane 用 DC 分相位；QSPI 用 0x02）
nc_spi_dev_frame(dev, 0x2C, rgb565_be, bytes);  // RAMWR＋像素（QSPI 用 0x32 前導＋多線）
nc_spi_dev_raw_tx(dev, bits, nbits);            // 燈鏈用：純位元流
```

- **同步語義**（M1）：`cmd`／`frame` 回來＝整筆送完、CS 已放。非同步 DMA（flush 與 render 重疊）
  係 M1b，契約會另加，唔會偷偷改語義。
- **CS 時序**：同一筆 command 的 cmd／params 用 `SPI_TRANS_CS_KEEP_ACTIVE` 夾住；最後一段放開；
  frame 前導＋分 chunk 資料一樣（單筆上限 32,768 B，會自動分 chunk）。
- **PSRAM buffer**：v6.1.1 的 `spi_master` 對 PSRAM tx buffer 會自動 `heap_caps` 搬內部 + memcpy；
  大幀（LVGL partial 25.6 KB）放 internal DMA，避免每次 copy。

### 2.2 `nc_tft_*`（渲染器；所有總線共用）

```c
// backend（每個總線一份；本例 SPI）
nc_tft_bus_spi_cfg_t sp = { .bus = { .sck=21, .data={14}, .n_data=1,
                                    .clock_hz=80000000, .mode=0 },
                           .dev = { .cs=11, .dc=12 } };
const nc_tft_bus_ops_t *bus;
void *bus_ctx;
nc_tft_bus_spi_install(&sp, &bus, &bus_ctx);

// renderer（panel descriptor 由 driver.json:TFT.profile 揀）
nc_tft_install(&(nc_tft_cfg_t){
    .panel_id = "ST7789", .bus = bus,
    .pin_rst = 13, .pin_bl = 10,
    .rotation = 90, .color_order = 0, .invert = 0, .init_variant = 0 });
nc_tft_init();                              // BL→RST→descriptor init→全屏 window
nc_tft_draw_bitmap(x, y, w, h, rgb565);     // set_window + RAMWR + 像素（格式轉換）
nc_tft_set_window(x0,y0,x1,y1);             // CASET/RASET（+offset）
nc_tft_write_pixels(buf, bytes);            // RAMWR＋資料（partial flush）
```

- **descriptor ↔ backend 交叉核對**：transport kind／lanes／dc 同 backend 唔配就
  `ESP_ERR_INVALID_ARG`（唔會靜默用錯協議）。
- **MADCTL 只准一邊送**：renderer 按 rotation／color_order 算一次；UI 層唔准再送。
- **顏色**：LVGL native RGB565 LE；renderer 按 descriptor `color_format`
  （`RGB565_BE`／`LE`）做 swap。RGB888 暫未支援（明示 NOT_SUPPORTED）。
- **腳位**：RST／BL 由 renderer 管（GPIO）；CS／DC／SCK／data 由 backend／wiring。
- **FAT 覆蓋**：`/data/panels/<ID>.json` 優先；壞檔 fallback 內嵌 pack＋大聲 log。
- **backend 選擇**：`wiring.json:TFT.bus.type`（spi／i80）＋`index` 決定；
  SPI 腳位喺 `SPI.list`、I80 腳位喺 `I80.list`（data／wr／dc）＋`TFT.GPIO`（cs／rst／bl）。
- **I80（R2 ✔）**：`tft_bus_i80.c` 把 pixels 分 `slot_bytes` chunk、首 chunk 帶 RAMWR、
  逐 chunk 等 `slot_done`（1 s timeout）；cmd 走 `nc_i80_drv_tx_param`（同步、可 0 param）。
- **未做**：RGB/DSI（R3）、read-ID 自動選型號、I80 真機面板。
- **緩衝管線（2026-12-06 P1 ✔）**：LVGL flush 只 copy 入 tile 環（3 格），獨立輸出 loop 跑
  stage 鏈（fmt／brightness）再 `nc_tft_submit(buffer)`；renderer 唔再識 LVGL、唔再轉格式。
  見 [`display-pipeline.md`](display-pipeline.md)、status §7.592。

---

## 3. 配置（三處，各司其職）

```jsonc
// ports/hardware/.../wiring.json（腳位唯一出處）
"SPI": { "enable": 1, "list": [
  { "baudrate": 80000000, "phase": 0, "polarity": 0,
    "GPIO": { "sck": 21, "miso": -1, "data": [14] }, "host": -1 } ] },
"TFT": { "enable": 1, "bus": { "type": "spi", "index": 0 },
         "GPIO": { "cs": 11, "dc": 12, "rst": 13, "bl": 10 } }

// ports/hardware/.../driver.json（裝置參數，唔准寫腳位）
"TFT": { "enable": 1, "bus": { "type": "spi", "index": 0 }, "profile": "ST7789",
         "width": 240, "height": 320, "rotation": 90, "color_order": "RGB",
         "invert": 0, "init_variant": 0 }

// ports/project/.../project.json + sdkconfig.defaults（build gate）
"display": true                          // → make.py 傳 -DNC_DISPLAY=ON
CONFIG_LV_MEM_SIZE=98304                 // LVGL 內建 pool；RGB565 partial 由 task 自己配置
CONFIG_LV_DEF_REFR_PERIOD=16
```

- `SPI.GPIO.data[]` 長度＝線寬；QSPI 寫 4 條就自動切協議（`mosi` 係 `data[0]` 的別名）。
- `NC_DISPLAY` 係 **CMake option** 而唔係 Kconfig：LVGL 係 managed component，
  component manager 喺 `project()` 內先 resolve 依賴，top-level 讀唔到 `CONFIG_*`。
  只有 `display:true` 的 project 會 fetch／編 LVGL（其他板零成本）。
- `profile` 指向 `ports/_panels/<ID>.json`（完整 descriptor：init／display regs／模式／variants）；`board.py` 驗證存在同尺寸。

---

## 4. 記憶體與成本（實測）

| 項目 | 數值 |
|---|---:|
| app image（LVGL＋display task） | **1.1 MB**（0x110010；+380 KB vs 純 NC4 716 KB） |
| static bss | 173,760 B（含 LVGL pool 96 KB） |
| data | 39,691 B |
| LVGL draw buffer | 2 × 25,600 B internal DMA（320×40×2） |
| display task stack | 6,144 B（HWM 1,740 B） |
| 開機剩餘 internal heap | 89,403 B（display 已起） |
| boot B08（含面板 init＋LVGL＋UI build） | 400 ms（首次／之後同級） |
| flush／draw | partial flush；45 s soak draws 300、px 913,104、`fail=0`、`fill_fail=0` |

> LVGL 刷新率睇 UI 改動量：靜態 demo 的 `status display.fps` 係 **flush 次數／秒（5）**，
> 唔係 60 Hz 上限；loop 節拍 197 次／秒（5 ms）。

---

## 5. 驗證清單（2026-12-05）

| 閘門 | 結果 |
|---|---|
| `make.py build ESP32-S3-Control-Panel-F --project ESP32-S3-Control-Panel-F` | ✔ 1.1 MB、0 warning |
| `bash tools/hosttest/run_all.sh`（33 支＋新 `panel_test`＋TFT cfg 測試） | ✔ 全綠 |
| 上板 boot | B01–B11 ok；`renderer: init 完成 variant 0`；`顯示就緒：panel ST7789（embed）320×240` |
| `status display`（單播 `--addr 0x9830`） | `en=1 panel=ST7789 src=embed 320×240 rot=90 madctl=0x60 fmt=1 qspi=0 draws↑ fail=0` |
| `status cfg.act.run` | `pin,sdio,spi,tft,usb`（`tft` 已計入） |
| 45 s soak console | 0 panic／0 WDT；UI log 連續；`flush_fail=0` |
| 畫面顏色／方向／可讀性 | **未由 AI 目視確認**（見 §6） |
| QSPI 面板 | **未上板**（冇硬件；架構／host test 已覆蓋） |

**關鍵陷阱（真機踩過／查證）**
1. esptool 直接 flash 完，USJ 板會停 download mode（`boot:0x3 DOWNLOAD`）→ 一定要
   `--after watchdog-reset` 或拔插電；唔係 firmware 死。
2. `NC4` 廣播（addr `0xFFFF`）STATUS 預設 **DROP**（2026-12 的 FF 廣播政策）→ 要
   `tools/nc4.py --addr 0x9830` 單播；廣播查詢「冇回覆」唔等於板死。
3. `display_task` 一定要 `WHOLE_ARCHIVE`：任務用 constructor 自我登記，冇 WHOLE_ARCHIVE
   會被 linker 丟掉——image size 唔會變（好易漏，第一次就中）。
4. renderer 的公開標頭 `nc_tft_bus_spi.h` 用 `nc_spi_bus_cfg_t`，所以 CMake 要 `REQUIRES drv_spi`（唔係 PRIV）。
5. TFT 腳唔可以同時放 `PIN.list`（兩個 owner claim 同一支腳）。

---

## 6. 未做／下一步

- **S2b（下一步）**：`write_pixels` async token＋backend 內 double buffer（stage 同 SPI
  互相重疊）、continuous window（`begin/present`）、32 KB chunk 統一。
  已做 S2a：display backend 搬入 render、兩頁 ring、PSRAM DMA bounce（真機 +38%）。
- **PSRAM→SPI DMA 陷阱（2026-12-09 上板實測）**：S3 由 PSRAM 直 DMA，CPU 同時大量
  讀寫 PSRAM（LVGL 繪頁／pack job／stage）時會出 `spi_master: DMA TX underflow`；
  `spi_device_polling_transmit` 回 `ESP_ERR_INVALID_STATE`，整頁報廢（實測 42%）。
  `drv_spi` 現在對 PSRAM 來源先 copy 入 16 KB internal bounce 再送（lazy：第一次 PSRAM frame 才配）；代價 `h_int` −16 KB。
- **M1b**：非同步 DMA flush（`lv_display_flush_ready` 等 DMA 完成），量重疊前後 FPS。
- **輸入**：旋轉編碼器（ENC 段未型別化）＋兩鍵未接；M2 的 UI 要能操作就要補 `drv_enc`／
  GPIO 輪詢 decoder ＋ LVGL indev。
- **M2 ✔（2026-12-06）**：`ui_design/` JSON spec runtime＋FAT `/data/ui/page.json` 熱載入＋真機
  中文 binfont（內嵌）。實測 `status display.ui`：`src=embed→fat、reloads=1、errors=0`；詳見
  [status §7.588](../00_pm/status.md) 同 [ui-design.md](../02_guides/ui-design.md)。
- **面板目視驗證**：顏色次序、方向（rotation 90／MADCTL 0x60）、背光、文字清晰度要人眼確認；
  如果方向相反改 `driver.json TFT.rotation`（0/180/270）即可，唔使改 code。
- **QSPI**：等 RM67162／SH8601 類硬件到手，照 §2.1 協議上板驗（host test 只驗 profile 表）。
