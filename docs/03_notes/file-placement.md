# 檔案歸類指南（CORE：邊個檔應該住邊度）

> **狀態**：2026-12-22（跟隨 `driver/exdriver/sw/effects` 重組後的新常態）
> **用途**：新增／搬檔前，一眼判斷「呢個檔係邊個角色、應該住邊個 component」。
> **權威**：角色／平面規則見 [behavior-taxonomy.md](behavior-taxonomy.md)；CORE 目錄與依賴方向見
> [component-layout.md](component-layout.md)；driver 規則見 [driver-layer.md](driver-layer.md)。
> 本文係呢幾份文件嘅**逐檔落地版**：講清楚每個現有檔點解住喺而家個位。

---

## 1. 一句話判準

**先問「呢個檔知唔知自己喺邊條線／邊顆晶片？」再問「佢係緩衝、轉換、定係流程？」**

| 你寫緊嘅嘢 | 住邊 | 例子 |
|---|---|---|
| 操作 **ESP32 內建周邊／匯流排 controller**（腳位、baud、DMA、register、ISR） | **`components/driver/drv_*`** | `drv_i2c`、`drv_i80`、`drv_spi`、`drv_rmt`、`drv_pwm`、`drv_uart`、`drv_sd`、`drv_usb` |
| 操作 **外部硬件裝置／protocol**（晶片 register map、wire format；經上面啲 bus） | **`components/exdriver/drv_*`** | `drv_pca9685`、`drv_ws2812`、`drv_apa102`、`drv_enc` |
| **pixel 任務用嘅緩衝（環）／共用契約／engine**（純軟件、唔碰 bus/GPIO） | **`components/sw/pixel/`** | `nc_pixel_q.c`、`engine/*`、`asset/*`、`include/nc_pixel_core.h`（bench `nc_pixel_bench.c` 住 `exdriver/drv_ws2812`） |
| **效果實作**（時間＋參數 → canonical 畫面） | **`components/sw/effects/pixel_effects/`** | `nc_effect_wave.c`、`nc_effect_solid.c`、`nc_effect_ramp.c` |
| **渲染流程 owner**（環 → encode → lane → submit/reclaim、時間線、後端） | **`components/tasks/render_task/`** | `nc_render_task.c`、`nc_pixel_backend_pca.c`、`nc_i80_out.c` |
| 其他任務 loop（獨立 task、stack、priority） | **`components/tasks/<name>_task/`** | `pixel_effect_task/`、`pixel_paint_task/`、`trigger_task/` |
| NC4 指令／政策 handler | **`components/action/<name>_action/`** | `hw_action/`、`file_action/`、`ota_action/`、`pixel_action/`、`sys_action/`、`status_action/` |
| 協議／config／state／記憶體／任務管理／store | **`components/sys/<name>/`** | `sys/nc4/`、`sys/config/`、`sys/state/`、`sys/task/` |
| 多條線共用嘅線語義（NC4 over TCP／WS 等） | **`components/bus/`** | `bus_net/` |
| 頁面／觸控 | **`components/ui/`** | `ui/lvgl/` |
| 測試／模擬（唔入 firmware） | **`tools/hosttest/<name>/`** | `pixel_test/`、`pca_test/`、`enc_test/` |

### 決策順序

1. **係唔係 task loop？** → `tasks/<name>_task/`（render 流程例外，見 4）。
2. **係唔係 NC4 指令政策？** → `action/<name>_action/`。
3. **淨係純算法／資料結構（唔知 bus／GPIO／task）？** → `sw/pixel/`（pixel 域）或 `sw/effects/`（效果實作）。
4. **係 render 嘅流程／lane／後端／節拍？** → `tasks/render_task/`。
5. **直接操作 ESP32 內建周邊／匯流排？** → `driver/drv_*`。
6. **經 bus 操作外部晶片／protocol？** → `exdriver/drv_*`。
7. **以上都唔係** → `sys/`（協議、config、state、記憶體…）。

> **唔好再開 `hw/`**：`hw/` 同 `exdriver/` 係同一角色，已收斂為 `exdriver/`。
> **唔好再開 `led_protocol/`**：WS2812／APA102 protocol 已分入
> `exdriver/drv_ws2812`、`exdriver/drv_apa102`。

---

## 2. `components/driver/` — 內建周邊／匯流排

> 知道「條線點行」；唔知道外面接咗咩晶片。component 名一律 `drv_*`。

| 檔案／component | 意思 |
|---|---|
| `drv_i2c/nc_i2c_drv.c`＋`include/nc_i2c_drv.h` | I2C master bus：install、scan、read/write、reg、sync/async write worker（`i2c_w`）。**唔知 PCA9685**；reply-needing 裝置嘅 scan/read 經呢層，由其他 task 呼叫 |
| `drv_i80/nc_i80_drv_direct.c`＋header | I80（LCD_CAM 8080）＋GDMA：腳位／PCLK／DMA 槽／完成 callback |
| `drv_spi/nc_spi_drv.c`、`nc_spi_bus.c`＋headers | SPI 主機／通用 SPI bus：clock、mode、DMA 槽；**唔知 APA102／WS2801** |
| `drv_rmt/nc_rmt_drv.c`＋header | RMT TX：channel、tick、bytes、copy encoder、完成 callback；**唔知 WS2812**（波形由應用給） |
| `drv_pwm/nc_pwm_drv.c`＋header | LEDC／PWM 輸出（硬體 PWM LED 等） |
| `drv_uart/nc_uart_drv.c`＋header | UART 原生 API（install/read/write/send） |
| `drv_sd/nc_drv_sd.c`、`nc_drv_sd_io.c`＋header | SD 卡 registry／raw sector／bus 資訊／mount |
| `drv_usb/nc_drv_usb.c`＋header | USB CDC 送出／flush（生產側） |

---

## 3. `components/exdriver/` — 外部硬件 driver（軟件）

> 知道「外面嗰件嘢點用」；經 `driver/` 嘅 bus／周邊操作；**唔開 task、唔讀 config、唔管 render**。
> Component 名一律 `drv_*`；呢層唔係「硬件」，係**控制外部硬件嘅軟件 driver**。

### `exdriver/drv_ws2812/`

| 檔案 | 意思 |
|---|---|
| `nc_ws2812_codec.c` | **WS2812／WS2812W／WS2815** zero-code（歸零碼）protocol conversion：wave LUT、`wave_of`、`nc_px_codec_wave_frame*`、`nc_px_codec_wave_pack`、I80 多 lane bus packing（`nc_px_codec_pack_bus*`、`pack_merge8*`）；用 `sw/pixel` 共用 base |
| `nc_pixel_bench.c` | 編碼吞吐量測 bench（0xF062）；要同時量 WS 與 APA102，所以跟 protocol drivers 住（唔搬去 sw/pixel，避免 sw→drv 循環依賴） |
| `CMakeLists.txt` | component `drv_ws2812`；`PRIV_REQUIRES pixel drv_apa102 esp_timer heap` |

> **共用 base 已經唔喺呢度**：format table／dither／lane order／codec object 已放返
> **`sw/pixel/nc_pixel_codec.c`**（`sw/pixel` 係共用 pixel 工具）；`drv_ws2812` 只做
> WS2812 系列 protocol（zero-code）。

### `exdriver/drv_apa102/`

| 檔案 | 意思 |
|---|---|
| `nc_apa102_codec.c` | **APA102／WS2801** clocked（SPI 時脈式）conversion：`nc_px_codec_spi_frame`（頭部＋每顆燈＋尾部 → 位元樣本）；用 `sw/pixel` 共用 base（lane_px／dither／format table） |
| `CMakeLists.txt` | component `drv_apa102`；`PRIV_REQUIRES drv_ws2812` |

### `exdriver/drv_pca9685/`

| 檔案 | 意思 |
|---|---|
| `nc_pca9685.c`＋`include/nc_pca9685.h` | PCA9685 16ch×12-bit 晶片 driver：`put_duty`／`prescale`／`init`（MODE1 0x31→PRESCALE→0xA1）／`nc_pca9685_write`／`build_block`／`set_channel`；經 `drv_i2c`；**唔管 render** |
| `CMakeLists.txt` | component `drv_pca9685`；`PRIV_REQUIRES drv_i2c freertos` |

### `exdriver/drv_enc/`

| 檔案 | 意思 |
|---|---|
| `nc_enc_drv.c`＋`include/nc_enc_drv.h` | 旋轉編碼器 A/B＋按鍵 **外部 device driver**：PCNT 硬件正交解碼、filter、steps、overflow 補償；無 PCNT 時軟件輪詢 fallback |
| `CMakeLists.txt` | component `drv_enc`（由 `driver/drv_enc` 搬入；名字不變） |

---

## 4. `components/sw/pixel/` — 緩衝、契約、engine、bench（**唔再放 codec**）

> `sw/pixel` 係「pixel 任務透過佢嚟緩衝」同「引擎工具」；**buffer 嘅實際 protocol 轉換**
> （WS2812／APA102）已經搬去 `exdriver`。**唔碰 bus／GPIO／ESP-IDF 硬件。**

| 檔案 | 意思 |
|---|---|
| `nc_pixel_q.c` | **環（ring buffer）**：格、表頭、take/release、多 lane 隊列語義（pixel 任務寫、render 讀） |
| `nc_pixel_codec.c` | **共用 LED codec base**：format table／`nc_px_format_*`／`nc_px_wave_default`／dither／lane order／codec object（`nc_px_codec_init/new/free/frame/spec/lane_px/...`）；protocol 實作喺 exdriver drivers |
| `include/nc_pixel_codec_priv.h` | `struct nc_pixel_codec` 內部 struct；只供共用 base＋`drv_ws2812`／`drv_apa102` 用（唔係公開 ABI） |
| `include/nc_pixel_core.h` | **公開契約 header**：canonical frame 型別／常數／格式 enum／codec API 宣告；實作分佈喺 sw/pixel base＋exdriver drivers |
| `nc_pixel_registry.c` | pixel 域 registry（效果／map／mode／show 等資產關聯） |
| `nc_px_nce.c`、`nc_px_effect_hook.c` | `.nce`／效果 hook 接口（sw 工具） |
| `engine/nc_px_engine_core.c` | 效果引擎本體：registry／衝突檢查／eval 流程 |
| `engine/nc_px_engine_tables.c` | 引擎表格／內建 primitive 表 |
| `engine/nc_px_engine_program.c` | DATA program 解釋器 |
| `asset/nc_px_asset*.c`、`nc_px_catalog.c`、`nc_px_json.c`、`nc_px_layer*.c`、`nc_px_layout.c`、`nc_px_name_dict.c`、`nc_px_registry.c`、`nc_px_show.c` | FAT 上 pixel 資料（效果／map／mode／playlist／layout）嘅掃描、解析、目錄、層 |
| `include/nc_px_*.h` | 上述 engine／asset／contract 嘅公開 header |
| `CMakeLists.txt` | component `pixel`；`PRIV_REQUIRES ... drv_ws2812 drv_apa102`（bench 用） |

**已經唔喺 `sw/pixel`：** protocol conversion 已分到 `exdriver/drv_ws2812`（WS2812 系列）同
`exdriver/drv_apa102`（APA102／WS2801）；`sw/pixel` 保留共用 base（`nc_pixel_codec.c`）＋環／engine。
`nc_pixel_bench.c` 搬去 `drv_ws2812`（要兩個 protocol driver，避免循環依賴）。

---

## 5. `components/sw/effects/pixel_effects/` — 效果實作

| 檔案 | 意思 |
|---|---|
| `nc_effect_wave.c`、`nc_effect_solid.c`、`nc_effect_ramp.c`、`nc_effect_table.c` | 內建效果實作（時間＋參數 → canonical 畫面），登記入 engine registry |
| `include/nc_pixel_effects.h` | 內建效果登記介面（`nc_pixel_effects_register()`） |
| `CMakeLists.txt` | component `pixel_effects`（由舊 `components/effects/pixel_effects` 搬入 `sw/effects`） |

> 效果引擎（`sw/pixel/engine/`）＝工具；效果實作（呢度）＝內容；DATA 資產＝FAT `pixel/`。
> 三樣唔好混。

---

## 6. `components/tasks/render_task/` — 所有渲染流程 owner

> `render_task` 掌握所有 LED／LCD 渲染流程：環格 → encode → lane → submit → reclaim；
> 後端只負責「點送」，唔負責「轉換」；pca 係其中一條 lane，唔另開渲染 task。

| 檔案 | 意思 |
|---|---|
| `nc_render_task.c` | 渲染主 task：plan lane／ring／push loop／reclaim／stats（`0xF071`／`0xF079`）；`setup_backends`／`led_backend_name` |
| `include/nc_render.h` | render 對外 API／backend interface／各後端 cfg struct（包含 `nc_px_pca_cfg_t`） |
| `nc_i80_out.c` | I80 後端（LCD_CAM＋GDMA）：codec wave／pack bus → DMA；用 `driver/drv_i80` |
| `nc_pixel_backend_rmt.c` | RMT 後端（WS2812 等）：用 `driver/drv_rmt` |
| `nc_pixel_backend_spi.c` | SPI 後端（APA102／WS2801）：用 `driver/drv_spi` |
| `nc_pixel_backend_pca.c` | **PCA9685 lane**：acquire／encode（W→12-bit）／submit（`nc_i2c_drv_write_async`，唔等 I2C）／reclaim；用 `exdriver/drv_pca9685`＋`driver/drv_i2c` |
| `nc_pixel_backend_direct.c` | direct 後端（host 測試／單線 waveform 參考） |
| `nc_pixel_backend_mock.c` | mock 後端（host 測試） |
| `nc_display_backend.c`、`.h` | LCD／display backend 接線 |
| `nc_render_clock.c`、`.h` | render 節拍／時間 |
| `nc_px_content.c`、`include/nc_px_content.h` | render 內 pixel content／mode manager（生命週期＋狀態） |
| `nc_px_content_action.c` | 0xF0xx 內容輔助指令（0xF06D SHOWMODE／0xF06F RELOAD／0xF087 PLAY_END_SET）；0x31xx 產品指令已搬 `action/pixel_action/`（2026-12-30） |
| `CMakeLists.txt` | component `render_task`；`REQUIRES ... pixel ...`；`PRIV_REQUIRES ... drv_pca9685 drv_i2c drv_ws2812 drv_apa102 ...` |

**唔好放喺 render_task：** PCA9685 register 編碼（→ `exdriver/drv_pca9685`）、I2C bus 實作
（→ `driver/drv_i2c`）、WS2812/APA102 protocol conversion（→ `exdriver/drv_ws2812`／`drv_apa102`）。
**唔好另開 `pca_w`／獨立渲染 task**；async I2C transport 係 driver 內部 `i2c_w`（`drv_i2c`）。

---

## 7. 邊界判斷例子（最易放錯）

| 檔案／功能 | 應該住 | 唔應該住 | 原因 |
|---|---|---|---|
| `nc_pca9685.c`（register 編碼、init、block write） | `exdriver/drv_pca9685` | `driver/`、`sw/pixel` | 外部晶片 protocol，經 `drv_i2c`；唔係 bus |
| `nc_ws2812_codec.c`／`nc_apa102_codec.c`（protocol conversion） | `exdriver/drv_ws2812`／`drv_apa102` | `sw/pixel` | 係 buffer 嘅 protocol 轉換工具，唔係 buffer 本身 |
| `nc_pixel_codec.c`（format table／dither／lane order／codec base） | `sw/pixel` | `exdriver`／`driver` | 兩個 protocol driver 共用嘅 pixel 工具（唔識 bus／protocol 細節） |
| `nc_pixel_q.c`（環） | `sw/pixel` | `exdriver` | pixel 任務用嘅緩衝；唔知 protocol／bus |
| `nc_effect_wave.c` | `sw/effects/pixel_effects` | `components/effects`、`engine/` | 效果實作內容；引擎係工具 |
| `nc_pixel_backend_pca.c` | `tasks/render_task` | `exdriver/drv_pca9685` | render lane／submit／reclaim 屬 render flow |
| `nc_render_task.c` | `tasks/render_task` | `sw/pixel` | 渲染流程 owner |
| `nc_enc_drv.c` | `exdriver/drv_enc` | `driver/` | 外部旋轉編碼器／按鍵 device driver（用 PCNT／GPIO 周邊） |
| `nc_i2c_drv.c` | `driver/drv_i2c` | `exdriver/` | I2C controller／bus，唔知 PCA9685 |
| `nc_i80_drv_direct.c` | `driver/drv_i80` | `exdriver/` | 內建 I80 controller／DMA |
| `drv_uart`、`drv_pwm`、`drv_sd`… | `driver/` | `exdriver/` | ESP32 內建周邊 |
| `nc_pixel_bench.c` | `exdriver/drv_ws2812` | `sw/pixel` | 量測 bench 要用 WS＋APA 兩個 driver，避免 sw→drv 循環 |

---

## 8. 加新檔案時要跟

1. **命名**：driver component 一律 `drv_*`（`drv_pca9685`、`drv_ws2812`、`drv_apa102`、`drv_enc`）。
2. **新外部晶片／protocol** → `components/exdriver/drv_<name>/`；新 bus／controller → `components/driver/drv_<name>/`。
3. **純算法／buffer／引擎** → `components/sw/pixel/`；效果實作 → `components/sw/effects/pixel_effects/`。
4. **新 render lane／backend** → `components/tasks/render_task/`（並喺 `include/nc_render.h` 加 cfg／interface）。
5. **唔好**再開 `hw/`、`led_protocol/`、或第二個渲染 task。
6. 搬檔／改名要同步：`firmware/CMakeLists.txt`（EXTRA_COMPONENT_DIRS source）、相關 component `CMakeLists.txt`、
   `tools/hosttest/*/run.sh` 源檔 path、`docs/`（component-layout／driver-layer／本文）、
   再跑 `bash tools/hosttest/run_all.sh` 同 Matrix build。
7. 新 component 加完，記得返嚟本文加一行「檔案 → 意思」。

---

## 9. 舊名對照

| 舊名稱 | 現況 |
|---|---|
| `components/hw/pca9685`／`components/driver/drv_pca9685` | `components/exdriver/drv_pca9685` |
| `components/driver/drv_enc` | `components/exdriver/drv_enc` |
| `sw/pixel/nc_pixel_encode.c` | 拆成 `sw/pixel/nc_pixel_codec.c`（共用 base）＋`exdriver/drv_ws2812/nc_ws2812_codec.c`（WS2812）＋`exdriver/drv_apa102/nc_apa102_codec.c`（APA102） |
| `components/effects/pixel_effects` | `components/sw/effects/pixel_effects` |
| `exdriver/led_protocol` | 已取消（曾短暫存在；WS2812/APA102 已分入上面兩個 drv） |
| `pca_w` 獨立渲染 task | 已取消；pca 係 `render_task` lane，async 由 `drv_i2c` `i2c_w` transport |
