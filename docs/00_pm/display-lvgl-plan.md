# 顯示（SPI／QSPI 通用匯流排）＋ LVGL UI — 正式項目計劃

> 2026-12-09：component `display_renderer` 改名 `sw/tft`；`nc_renderer_*` → `nc_tft_*`（下文歷史名稱保留）。


> **給 agentic worker**：用 checkbox 追蹤；每一步都有明確驗收。硬體驗證的閘門唔可以跳。
> **狀態**：2026-12-05 已拍板：UI 模式 **D（先 pilot 一頁）**、行為 **A（具名 action＋state binding）**、
> 分期 **C（先做設計系統）**。
> **進度**：設計系統 v1 ✔（`ui_design/`＋`tools/ui_*`，commit `45d2b3c`）；
> **M1 顯示 ✔ 已上板**（drv_spi／drv_tft／LVGL／display task；1.1 MB、flush_fail=0、45 s soak 零 panic；
> 見 [status §7.587](status.md) 同 [tft-display.md](../03_notes/tft-display.md)）。
> **M2 JSON UI runtime ✔ 已上板**（2026-12-06）：spec 解釋器＋具名 action/binding＋真機 binfont＋
> FAT `/data/ui/page.json` 熱載入（實測 `src=fat reloads=1 errors=0`）；見 [status §7.588](status.md)。
> **R1（2026-12-06）**：面板層由 `drv_tft` C 表改成**文件化 panel descriptor** + `display_renderer`
> （status §7.589、panel-descriptor-plan.md）；之後 I80／RGB 等只加 bus backend。
> **S2a（2026-12-09）✔ 已上板**：display backend（stage／panel submit／背光）搬入
> `render_task`，`lvgl_task` 只交頁面 job；雙頁 ring 重疊 LVGL／輸出。滾動頁率 +38%
> （status §7.743）。下一步：S2b async token／continuous window；M3 多頁＋旋鈕輸入已做。
> **目標板**：`ports/hardware/S3/ESP32-S3-Control-Panel-F`（ESP32-S3、16 MB flash、8 MB octal PSRAM、ST7789 240×320 SPI、旋轉編碼器、microSD、USB-Serial-JTAG）
> **目標 project**：`ports/project/S3/ESP32-S3-Control-Panel-F`（由「舊測試 port」升級成正式項目）

---

## 0. 背景與目標

用家 2026-12-05 定案：唔再當測試，正式建立項目。兩件事都未跑通：**LVGL UI** 同 **SPI 顯示**。

| # | 目標 | 明確含義 |
|---|---|---|
| G1 | **全新獨立通用顯示匯流排驅動** | 唔綁死 LCD／某型號面板；SPI 1／2／4／8 線同 QSPI 協議**按腳位自動切換**，唔係喺 config 揀 mode；相容 IDF v6.1.1（自己管，唔靠 esp_lcd panel IO） |
| G2 | **LVGL UI（設計 ↔ 代碼分離）** | 設計稿（版面／風格／字型清單）同 C 實作分開存放；C 側只負責行為／綁定；改設計唔使改驅動 |
| G3 | **正式 project** | ports 兩層（hardware／project）＋ Kconfig／CMake 閘門＋host test＋上板驗證；文件同步（status §7.x） |

**非目標（今輪）**：
- 唔重寫 pixel／I80／RMT 輸出管線；`drv_i80` 保持原狀。
- 唔做 touch（本板冇 touch；GT1151Q 段保留 `enable=0`）。
- 唔做 UI 全自動生成器（除非 §8 Q1 揀 B）。

---

## 1. 已查證事實（唔可以再猜）

### 1.1 硬體（`ports/hardware/S3/ESP32-S3-Control-Panel-F/`＋舊專案）

| 項目 | 值 |
|---|---|
| 面板 | ST7789，raw 240×320；UI 用 **320×240 橫屏** |
| SPI | host=SPI2／1、**80 MHz**、mode 0（phase 0／polarity 0）、SCK=21、MOSI=14 |
| 控制腳 | CS=11（idle 1）、DC=12、RST=13、BL=10（**先開 BL 再 init**） |
| SD | SDMMC 4-bit、CLK7／CMD6／D0–3=15,16,4,5、40 MHz（唔關 SPI） |
| 輸入 | 旋鈕 A/B=41/42（ENC 段）＋PUSH encC=2、KO btn=1（active-low、pull-up） |
| PSRAM | 8 MB octal；internal heap 開機約 184 KB |

### 1.2 舊專案權威行為（MicroPython，已驗證）
- ST7789 init（variant 0）：`0x11` →120 ms→ `0x36`(MADCTL 0) → `0x3A`(0x55) → `0x20` → `0x29` →50 ms→ set_window(0,0)。
- **MADCTL 只准一邊送**：LVGL 層送 0x60（橫屏），`TFT.rotation` 必須 0，否則 double-rotate。
- LVGL：PARTIAL 單緩衝 **320×40×2 = 25,600 B**；flush 做 RGB565 byte swap；tick 用真實時間差。
- UI：7 頁（pixel_controller／pixel_lab_pca／pixel_lab_rgb／pixel_lab_apa／remote／now_setting／settings）＋launcher；`Nav` 兩層焦點狀態機；encoder delta 累加＋兩鍵消費式邊沿；30 fps（33 ms）。
- 字型：`zh_hant_16.bin`（1,213 碼點、lineH 19）＋`icons_16.bin`（94 碼點、Material PUA），**子集冇 fallback，缺字＝方塊**；theme=traework（13 色 token）。
- 設計系統 `mp_LVGL/lvgl-console-ui`：JS 頁面 1:1 鏡像裝置頁、canvas 預覽、`cli/validate.py` 驗證 theme／缺字；**冇 C 生成器**。

### 1.3 新 repo 現況差距
| 東西 | 現況 |
|---|---|
| `drv_spi` | 只係「同步送位元」：slot buffer＋`spi_device_transmit`，冇 DC／cmd phase／async queue／多線；`pin_mosi`/`pin_sclk` 單線 |
| `nc_spi_cfg_t` | `{baud, phase, polarity, sck, mosi, miso}` — 冇 data[]／host／max_transfer |
| TFT config | `driver.json:TFT` 存在但 `enable=0`；`nc_cfg_load.c` 把 `"TFT"` 放入 `k_unimpl`（enable=1 只 warn） |
| 腳位 claim | TFT 四支腳現時在 `PIN.list`，owner `"gpio"` claim；新 driver claim 會撞 |
| LVGL | 完全冇；managed_components 只有 cjson／esp_tinyusb（網絡可 fetch，registry 已驗 200） |
| 任務 | `render_task` 係 pixel 語義，唔可以原封推 LCD；要獨立 display task |

---

## 2. 架構（四層，跟 repo 現有分層）

```
┌─ 應用／UI ────────────────────────────────────────────────┐
│ components/ui/ui_app    頁面、Nav、theme、launcher        │
│ components/ui/ui_port   LVGL 初始化、flush、tick、輸入     │
├─ 顯示裝置層（panel-agnostic）─────────────────────────────┤
│ components/driver/drv_tft                                 │
│   nc_tft_t：install／init／set_window／draw_bitmap／bl    │
│   profile 表（ST7789 等）＝純資料；驅動唔識面板型號        │
├─ 通用匯流排層（不綁 LCD）─────────────────────────────────┤
│ components/driver/drv_spi                                 │
│   bus（host／lane 自動 1/2/4/8）＋ device（CS／DC／clock）│
│   sync／async DMA queue／completion callback／stats        │
├─ 硬體 ────────────────────────────────────────────────────┤
│ ESP-IDF driver/spi_master（v6.1.1，API 無重大變更）        │
└───────────────────────────────────────────────────────────┘
```

**分層紅線**：`drv_spi` 唔知「LCD／面板／像素」；`drv_tft` 唔知「LVGL／UI」；`ui_*` 唔直接 call driver，只經 `nc_tft_*`。

### 2.1 `drv_spi` 新契約（草案）

```c
#define NC_SPI_LANES_MAX 8
#define NC_SPI_SLOTS_MAX 4

typedef struct {
    int      host;                 // SPI2_HOST／SPI3_HOST；-1 = 自動
    int      sck;
    int      data[NC_SPI_LANES_MAX]; // 1/2/4/8 支 → 線寬自動；第 0 支 = MOSI
    int      n_data;               // 由 data[] 非負數量推出
    int      miso;                 // 1-lane 全雙工才用；-1 = 無
    int      quadwp, quadhd;       // QSPI 用；-1 = 由 data[2]/data[3] 給
    uint32_t clock_hz;
    uint8_t  mode;                 // spi mode 0..3
    uint32_t max_transfer;         // 0 = driver 自動（32 KB 上限）
} nc_spi_bus_cfg_t;

typedef struct {
    int      pin_cs;               // -1 = 由上層自己控制 CS
    int      pin_dc;               // -1 = 冇 DC（QSPI 協議）
    uint32_t clock_hz;             // 0 = 跟 bus
    uint8_t  mode;
    uint8_t  cmd_bits, addr_bits;  // 硬件 comand/address phase（QSPI 用）
} nc_spi_dev_cfg_t;

esp_err_t nc_spi_bus_install(const nc_spi_bus_cfg_t *cfg);
void      nc_spi_bus_uninstall(void);
nc_spi_dev_t *nc_spi_dev_add(const nc_spi_dev_cfg_t *cfg);
esp_err_t nc_spi_dev_remove(nc_spi_dev_t *dev);

// 同步單筆（cmd/addr/dummy/data 由 flags 決定線寬）
esp_err_t nc_spi_tx(nc_spi_dev_t *dev, const nc_spi_tx_t *tx, uint32_t timeout_ms);

// 非同步 DMA（顯示 flush 用）：slot 由 driver 管，done 回呼在 ISR/task 通知
int       nc_spi_slot_acquire(nc_spi_dev_t *dev, uint32_t timeout_ms);  // -1 = 滿
uint8_t  *nc_spi_slot_buf(nc_spi_dev_t *dev, int slot);
esp_err_t nc_spi_submit(nc_spi_dev_t *dev, int slot, uint32_t bytes,
                        nc_spi_done_cb_t done, void *arg);
```

**自動切換規則（核心）**：
| hardware 形態 | 自動結果 |
|---|---|
| `n_data==1` 有 DC | 傳統 4-wire SPI：cmd 時 DC=0、param/data 時 DC=1；CS 由 device 管 |
| `n_data==1` 冇 DC | 純串流 SPI（燈鏈／sensor） |
| `n_data==2/4/8` 冇 DC | QSPI/OPI 面板協議：`0x02` write-command＋24-bit addr（cmd<<8）、`0x32` RAMWR、cmd/addr 單線→data 多線；張數由 `n_data` 決定 |
| `n_data>=2` 有 DC | 保留（少見）；以 DC 為準、data 多線 |

**線寬切換**：`spi_transaction_t.flags` 的 `SPI_TRANS_MULTILINE_CMD/ADDR`＋`SPI_TRANS_MODE_QIO/OCT`＋`SPI_TRANS_CS_KEEP_ACTIVE`（拆 transaction 時要 `spi_device_acquire_bus`）。呢個寫法同 IDF esp_lcd 內部一致，但由我哋自己控制 CS 時序（IDF v6.1.1 公開 API 冇改簽名，風險可控）。

### 2.2 `drv_tft` 新契約（草案）

```c
typedef struct {
    int8_t   bus;                 // hardware 層 SPI.list index
    int      pin_cs, pin_dc;
    int      pin_rst, pin_bl;     // -1 = 無
    uint16_t width, height;
    uint8_t  rotation;            // 0/90/180/270；與 MADCTL 只可一邊送
    uint8_t  color_order;         // RGB/BGR
    uint8_t  invert;
    uint8_t  pixel_format;        // RGB565_BE（預設）
    const char *profile;          // "ST7789"
    uint16_t init_variant;        // ST7789 variant 0..3
} nc_tft_cfg_t;

esp_err_t nc_tft_install(const nc_tft_cfg_t *cfg);
void      nc_tft_uninstall(void);
bool      nc_tft_ready(void);
esp_err_t nc_tft_init(void);              // RST 序列＋init＋（可選）清屏
esp_err_t nc_tft_backlight(bool on);
esp_err_t nc_tft_set_window(int x0, int y0, int x1, int y1);
esp_err_t nc_tft_draw_bitmap(int x, int y, int w, int h,
                             const void *rgb565_be, nc_tft_done_cb_t done, void *arg);
esp_err_t nc_tft_wait(uint32_t timeout_ms);
```

- profile 表係 `static const nc_panel_profile_t`：cmd/param 序列＋delay＋MADCTL 對照＋COLMOD 值。**ST7789 先行**（variant 0 預設）；ST7735／ST7796／GC9A01／ILI9341 之後照舊專案資料補。
- pixel format：RGB565 big-endian（flush 前 swap，或用 LVGL `RGB565_SWAP` 格式，二選一，以實測為準）。

### 2.3 `ui_port`（LVGL 接縫）
- `lvgl/lvgl` 用 **managed component**（pin `~9.6`，component 自己的 `idf_component.yml`），**唔放 main/idf_component.yml**，避免所有 S3 build 都 fetch＋編。
- gate：CMake option `NC_DISPLAY`（由 make.py 每次明確傳，同 `NC_ENABLE_TESTS` 同一個坑）；Kconfig `NETCORE_DISPLAY`／`NETCORE_LVGL` 控制 runtime 編譯內容。
- LVGL：`lv_init` → `lv_display_create(320,240)` → `LV_COLOR_FORMAT_RGB565` → 雙 partial buffer（320×40×2 each，internal DMA）→ flush cb：swap→`nc_tft_set_window`→`nc_tft_draw_bitmap`→DMA 完成時 `lv_display_flush_ready`。
- tick：`esp_timer` 1 ms → `lv_tick_inc(1)`；顯示任務 loop `lv_timer_handler()`（不做 busy loop；`nc_task_t` 由 tasks.json 控制 level／affinity）。
- 輸入：encoder（PCNT 或 GPIO 輪詢，先做 GPIO 輪詢＋去抖，夠用就唔加 drv_enc）＋兩鍵消費式邊沿；映射到 LVGL indev（group／keypad）由 ui_app 決定。
- thread safety：LVGL 只由 display task 觸碰；其他 task 改 UI 要走 `lv_async_call`／queue（之後 UI 需要先加）。

### 2.4 UI 層（設計 ↔ 代碼分離）— 已拍板：JSON spec＋C runtime

- **設計層（人改，唔入 firmware）**：`ui_design/`
  - `project.json`（display／theme 綁定／fonts／pages）
  - `theme.json`（traework v1.0.0：13 色＋radii＋字型角色＋focus）
  - `pages/*.json`（widget 樹＋style token＋文字＋nav＋update 節奏；**唔准內嵌程式碼**）
  - `actions.json`（具名 action 契約）／`bindings.json`（具名 data key 契約）
  - `fonts/*.bin`（真機字型）／`icons.json`（圖示碼點）／`baseline.json`（sha256 防漂移）
- **代碼層（C）**：runtime 只做「解釋」——JSON → LVGL widget；行為＝具名 action（C 註冊）；
  資料＝bindings（C resolver）。**複雜互動頁可以用 native C page 逃生門**（M3 再逐頁決定）。
- **快速迭代**：FAT `/data/ui/*.json` 為 runtime 最高權威（同 config 四層一致）；上傳＋reload
  即見，唔使 rebuild／OTA。壞檔／未知 action → 保留上一份可用 UI＋大聲 log（鐵律 9）。
- **設計閘門（已實作）**：
  - `python3 tools/ui_spec.py check`：幾何爆界、未知 token／font／icon／action／binding、缺字；
  - `python3 tools/ui_preview.py`：同真機同一份 `.bin` 字型＋320×240 座標 → PNG 預覽；
  - `python3 tools/ui_spec.py baseline` / `check-baseline`：設計漂移閘門。
- **pilot 頁**：`settings`（1:1 舊 `settings.py`）率先落地，批核後才落 runtime。
  預覽：[pilot 頁](assets/ui-pilot-settings-2026-12-05.png)、[theme 交換 demo](assets/ui-theme-compare-2026-12-05.png)。
  設計規則／schema 全文：`ui_design/README.md`；操作指南：`docs/02_guides/ui-design.md`。

### 2.5 配置形狀（兩層各司其職）

`ports/hardware/.../wiring.json`（腳位唯一出處，新增／調整）：
```json
"SPI": { "enable": 1, "list": [
  { "host": 2, "baudrate": 80000000, "phase": 0, "polarity": 0,
    "GPIO": { "sck": 21, "data": [14], "miso": -1 } } ] },
"TFT": { "enable": 1, "bus": { "type": "spi", "index": 0 },
  "GPIO": { "cs": 11, "dc": 12, "rst": 13, "bl": 10 } }
```
- TFT 四支腳由 `PIN.list` **搬去** TFT 段（避免同 `hw_gpio` claim 撞）。`PIN.list` 只留 `encC`／`btn`。

`ports/hardware/.../driver.json`（裝置參數，唔寫腳位）：
```json
"TFT": { "enable": 1, "bus": { "type": "spi", "index": 0 },
  "profile": "ST7789", "width": 240, "height": 320, "rotation": 0,
  "color_order": "RGB", "invert": 0, "pixel_format": "RGB565_BE", "init_variant": 0 }
```
- `enable=1` 之後唔再入 `k_unimpl`（要改 `nc_cfg_load.c` 的 `is_known_device`＋`apply_dev_tft`）。

---

## 3. 任務分解（每步可獨立驗收）

### T1 — 通用 SPI/QSPI 驅動（`drv_spi` 擴充）✔（同步；async 係 M1b）
- [x] `nc_spi_cfg_t` 擴充（`data[]`／`n_data`／`host`／`max_transfer`；舊 `mosi` 兼容）
- [x] `nc_spi_drv.c`：bus install（lane 由 data 數目推導＋`SPICOMMON_BUSFLAG_*` 驗證）、device add/remove、sync tx（cmd/addr/dummy/data＋線寬 flags）、async DMA slots＋done 回呼、stats
- [x] 保留舊 `nc_spi_drv_*`（LED 後端）語義或同步遷移 `nc_pixel_backend_spi.c`
- [x] Host test：`spi_test`（lane 推導、flags 組合、超限拒絕；唔需要 IDF）
- 驗收：build 綠、host test 綠、LED SPI 後端行為不變。

### T2 — 顯示裝置層（`drv_tft`）✔
- [x] `nc_tft_drv.h`＋`nc_tft_drv.c`（install／init／window／draw_bitmap async／wait／bl／stats）
- [x] `nc_tft_panel.c`：profile 表（ST7789 variant 0–3）＋init 序列＋MADCTL 對照
- [x] 背光先開、RST 序列、DISPON waits 照 §1.2
- [x] 單元測試：profile 表合法性（`panel_test` 15 項）（w/h、rotation、init 非空、COLMOD 值）
- 驗收：build＋host test；上板見 T5。

### T3 — 配置管線（wiring／driver／schema／codegen）✔（state schema keys 未加，屬 M2）
- [x] `nc_cfg_types.h`：`nc_spi_cfg_t` 擴充＋`nc_tft_cfg_t`
- [x] `nc_cfg_load.c`：`apply_tft()`；`"TFT"` 移出 `k_unimpl`；`is_known_device` 加 TFT
- [x] `ncportgen.py`：wiring SPI data[]／TFT 段 → `nc_port.c`；driver.json TFT → 預置
- [ ] `schema/state-keys.json`：tft unit keys（M2；目前 runtime 直接讀 typed cfg）（class=struct）＋重生成
- [x] `ports/hardware`＋`project` 鏡像＋`sync_*_presets.py`／`board.py check`／`preset_check.py` 全綠
- 驗收：三層 config 測試＋`cfgstruct_test` 加 TFT case；`status cfg.act` 見 `tft`。

### T4 — LVGL port＋顯示任務 ✔（sync flush）
- [x] CMake／Kconfig gate（`NC_DISPLAY`／`NETCORE_DISPLAY`／`NETCORE_LVGL`）
- [x] `ui_port`：lv_init／display／buffer／flush／tick／task loop；輸入（encoder 輪詢＋兩鍵）
- [x] `tasks/display_task`：`nc_task_t` 註冊、level/affinity 跟 tasks.json
- [x] 顯示測試頁（色條＋計數器＋FPS）先跑通（英文 demo；中文 M2）
- 驗收：build 綠；有板就 OTA 見畫面＋FPS。

### T7 — 面板文件化＋renderer（2026-12-06）— R1 ✔ SPI/QSPI＋ST7789
- [x] descriptor JSON schema＋check／pack 工具＋renderer＋SPI backend；drv_tft 退役
- [ ] R2 I80 backend；R3 RGB/DSI＋read-ID；R4 舊 9 個控制器表移植

## T5 — UI（設計先行）— 設計系統 ✔／C runtime（pilot）✔
- [x] `ui_design/`（theme／頁面 JSON／字型／baseline）＋`tools/ui_check.py`
- [x] UI runtime：`nc_ui_spec.c`＋`nc_ui_data.c`（JSON→LVGL、bindings、actions、熱載入）
- [ ] `ui_app`：registry／launcher／Nav／theme token／字型載入（bin→`lv_binfont_create`）＋（Q1=B 才）`ui_gen.py`
- [x] 頁面：settings（pilot）已由 JSON 驅動上板；launcher／其餘 6 頁待 M3
- 驗收：設計 JSON 與 C 版面一致（hash/check）；缺字 0；上板可操作。

### T6 — 正式 project＋驗收 ✔（M1/M2 上板）
- [x] project `sdkconfig.defaults`（顯示／LVGL 開關）＋`make.py build … --fresh` 綠
- [x] `bash tools/hosttest/run_all.sh` 全綠（33 支）（現 31 支＋新增）
- [x] 上板：面板 init／LVGL／flush／JSON UI／熱載入／stable（畫面目視＋旋鈕屬 M3）
- [x] 文件：`status.md` §7.587、`driver-config.md` TFT 章、`03_notes/tft-display.md`、`config-schema.md` 重生成
- 驗收：Definition of Done（AGENTS §14.5）。

---

## 4. 記憶體／效能預算（先講明，上板對數）

| 東西 | 大小 | 位置 | 理由 |
|---|---:|---|---|
| LVGL draw buffer ×2 | 2×25,600 B | internal DMA | SPI DMA 需要 internal；partial 40 行同舊版對齊 |
| LVGL 核心／物件／字型 cache | 約 40–80 KB | internal heap | 開機 internal 約 184 KB，夠 |
| SPI async slots | 2×32 KB 上限 | internal | 單筆硬體上限 32,768 B |
| 全屏 frame（如需） | 153,600 B | PSRAM | 唔行 DMA 直讀；只做對照 |

- 目標：30 fps（33 ms）＋ flush 與 render 重疊；CPU 佔用 < 20%。
- 每步量測記錄：`idf=`、image size、`status mem`、FPS、flush/telemetry。

## 5. 風險

| 風險 | 影響 | 對策 |
|---|---|---|
| TFT 腳 claim 撞 `PIN.list` | 開機 hwcheck 衝突、driver 起唔到 | T1 前先改 wiring 形狀（T3 提前做 §2.5） |
| LVGL managed component 網絡 | 首次 build 失敗 | 已驗 registry 可達；pin 版本；失敗明示 |
| 多線／QSPI 無硬件可驗 | 只能 host test＋設計保證 | 明寫「未上板」；架構先對，等有 QSPI 板再驗 |
| SPI 80 MHz 訊號完整性 | 花屏／init 失敗 | 先 40 MHz 起，逐步升；記錄實際頻率 |
| MADCTL 雙旋轉 | 畫面旋轉錯 | 單一來源：driver rotation=0，UI 層送一次 0x60 |
| 缺字靜默 | 方塊 | `ui_check.py` 對字型碼點＋CI 閘門 |
| 沙盒封 USB | 無法 OTA 驗證 | 需用家批准放寬；否則明寫「未上板」 |

## 6. 未決（等用家拍板）

見下一節 §8。

## 7. 參考（已讀，唔重複內容）

- 偵察報告：`artifacts/recon/old-ui.md`、`artifacts/recon/lcd-bus.md`、`artifacts/recon/netcore-integration.md`
- 舊專案：`mp_Net-Core/slave/lib/hw/TFT.py`、`slave/ui/lvgl/lvgl_init.py`、`slave/lib/sys/bus_adapter.py`
- 設計系統：`mp_LVGL/lvgl-console-ui/`（theme `traework`、`docs/porting-guide.md`）
- 新 repo：`firmware/components/driver/drv_spi/`、`drv_i80/`、`docs/02_guides/driver-config.md`

## 8. 已拍板（2026-12-05 用家）

| 問題 | 決定 |
|---|---|
| UI 設計↔代碼分離 | **D：先 pilot 一頁**（用 JSON spec＋C runtime 路線做 `settings`）；睇過預覽再決定係咪全套沿用 |
| JSON 行為模型 | **A：具名 action＋state binding**（JSON 唔准內嵌程式碼；缺 action 大聲報錯） |
| 分期 | **C：先做設計系統**（JSON schema／預覽器／字型流程）；驅動＋LVGL 係下一輪 M1 |
| 上板驗證 | 已批准放寬沙盒；板已確認上線（`fw=49cfab6`／`app=1eb8698e`，Control-Panel-F） |
| QSPI 硬件 | 只有 ST7789（SPI 1-lane）；QSPI 架構照做、標「未上板」 |

### 下一步（M1，下一輪開工）

1. `drv_spi` 擴充：1/2/4/8 線自動、cmd/addr/data 多 phase、async DMA queue（T1）
2. `drv_tft`：ST7789 profile＋init／window／draw_bitmap（T2）
3. 配置管線：wiring TFT 段、`nc_tft_cfg_t`、`apply_tft`、ncportgen（T3）
4. LVGL port＋display task（T4）
5. 上板：pilot 頁之外先出「色條／FPS／旋鈕」測試頁，驗驅動（M1 驗收）
6. M2 才做 JSON spec runtime＋FAT 熱載入；M3 逐頁移植＋native 逃生門。

### 答用家原問題（.nct 可唔可以做 UI）

唔可以：`.nct`／`.nce` 係 **WASM 沙箱模組**，ABI v0 嘅 host import 係 **0 個**
（`docs/03_notes/ncm-contract.md` §5），冇 LVGL API；而且 WAMR 係 test-only、release 完全冇。
要做 UI 就要重開一條 LVGL ABI，成本遠高於寫一個 JSON interpreter；亦違反「release 唔帶 WAMR」。
正路就係 `ncm-loader.md` §1 表入面嘅 **E（不編譯／資料驅動）**：設計檔＋runtime 求值器。
