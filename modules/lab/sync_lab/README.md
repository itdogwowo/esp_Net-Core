# sync_lab — 多板起播相位／漂移量測

量「同一個 MODE_SET 送出去之後，每一塊板實際起播相差幾多」與長時間漂移。
量法係 `start_i` 法：讀每塊板的起播時間戳（`el`），唔靠肉眼睇燈。

```bash
python3 modules/lab/sync_lab/skew.py --port COM15 --addrs 0x0011,0x0012 \
    --mode 23 --delay 0 --samples 8 --interval 15 --csv artifacts/skew.csv
```

- `--interval 15`：**每次取樣隔 15 秒**。密度再高會撞上轉寄重傳，量到的是通道延遲唔係相位。
- `--dry-run` 只讀唔送 `MODE_SET`；`--rtt-max` 把慢樣本（轉寄重傳）剔出統計。
- 前提：板子真的在出幀。內容層冇起（`0xF079` 的 `render_frames=0`、`0x3101` mode 表空）時，
  讀到的 `id=0 el=0` 係垃圾，**唔可以**當同步數據——見 `docs/00_pm/status.md` §7.543。

## 16×600 負載基線（已驗證，照抄就係）

`config/` 兩份就係 §7.544 量到「17 fps、0 drop」的那組配置。要重跑同一條件，**唔需要**再由
px 階梯重新推一次：

| 檔案 | 上傳到 |
|---|---|
| `config/hardware-i80-16x600.json` | `/config/hardware.json` |
| `config/driver-16x600.json` | `/config/driver.json` |

```bash
# 0) 映像要有 CONFIG_NETCORE_PIXEL_RING_PSRAM=y（兩個 16lane project 的 defaults 已固定）
#    建置一定要在 WSL 內跑：cmake 的 compiler probe 需要 named pipe，Windows 側會卡死
wsl.exe -e bash -lc 'cd /mnt/c/<repo> && IDF_PATH=/home/user/esp/esp-idf \
  python3 make.py build ESP32-S3-SuperMini --project ESP32-S3-SuperMini-16lane-espnow --tests --no-doctor'

# 1) 燒錄（Windows 側）
python tools/ota.py --port COM15 --addr 0x0001 \
  artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane-espnow.bin

# 2) 上配置：路徑係 store-relative，寫 /data/config/... 會 err_write_fail
python tools/nc4_file.py --port COM15 --addr 0x0001 \
  put modules/lab/sync_lab/config/hardware-i80-16x600.json /config/hardware.json
python tools/nc4_file.py --port COM15 --addr 0x0001 \
  put modules/lab/sync_lab/config/driver-16x600.json   /config/driver.json

# 3) 一定要清 derived cache（135 B 的 state.ncst 會蓋過 driver.json 的 px/lanes）
python tools/nc4_file.py --port COM15 --addr 0x0001 delete /cache/state.ncst
python tools/nc4_file.py --port COM15 --addr 0x0001 delete /cache/state.ncst.bak

# 4) reboot 並收 log
python artifacts/_invest/reboot_capture.py --port COM15 --addr 0x0001 --seconds 32
```

## 驗收（睇這幾個數，唔好靠「有燈」）

| 指標 | 16×600 正常值（S3，`ede5006c-dirty`＋`--tests`） |
|---|---|
| `tm: loop 啟動` | `7 個` |
| 開機 `cfg:` | `driver.json LED_WS2812：16 條線 × 600 px`（**唔係** 1 條 × 9,600） |
| 開機 `drv_i80:` | `I80 直驅就緒：16 lane、16-bit、pclk 2500000 Hz、一筆 86800 B（17360 µs）、3 槽` |
| `status mem` → `plan` | `ok:true`、`fail:0`、`i80.prd` 係 `cls=psram` 115,392 B、`bytes.int` 只有 4,128 |
| `0xF079` → `render` | `started:1`、`render_frames` 一直升、`fail 0`、`drop 0`、`skipped 0` |
| `0xF079` → `lanes` | `(be:i80, lanes:16, width:16, px:9600, ring:i80.prd)` |
| 幀率 | **46.7–50.9 fps**（`frame_interval_ms=16`）：`50–51` 係輪播冇踩到換場的窗、`46.7–46.9` 係完整 5 段輪播的窗（見下面「輪播成本」）。DMA 線路 17.36 ms（上限 57.6 fps）；`pair 7.8–8.1 ms`、`enc_us 12.3–15.5 ms` |
| 幀率（舊：20 ms tick） | 43–44 fps（呼吸類）、~37 fps（`sync_rainbow`）；`pair 5.3 ms`、`enc_us 11.1 ms` |
| 記憶體 | `free_int` ~52 KB、`free_ps` **988 KB–1.57 MB**（跟 current＋next 兩份 layout 大細上落；`sync_rainbow` 一份 = runs 460,800 B ＋ flat 172,800 B） |
| FAT | `free` 唔可以係 0（cache 上限／動態預算已修，見 status.md §7.546 C） |

**量幀率一定要兩次讀數相差**：`0xF075` 只 reset 管線統計（`pair`／`apply`…），
`render.frames`／`fresh`／`starved` 係由開機累積（`nc_render_stats_reset()` 只清 jitter）。
用 `artifacts/_invest/probe_delta.py --settle 45 --window 25`（開埠、等 45 s、讀兩次相差），
會直接印 fps、`s_nonew`／`s_noslot`／`s_qfull` 的增量同各段耗時。

**`starved` 三個原因要分開睇**（`0xF071` 的 `s_nonew`／`s_noslot`／`s_qfull`）：
`nonew` ＝ 環裏冇新格（生產者慢）、`noslot` ＝ 3 個 DMA 槽全在飛、`qfull` ＝ ready 隊列滿。
16×600 穩定態實測 **`noslot = 0`、`qfull = 0`，`nonew` ≈ tick 速率 − 幀率**：
即係 tick 比幀快，唔係「DMA 追唔上」。

**輪播成本（2026-12-02 量）**：`/pixel/registry.json` 係 `auto_play=true`、5 段 × 50 幀
（`sync_breath_r/g/b → sync_rainbow → sync_dark`，每段約 1 s）。每次換場都要預建下一張，
paint 會停：

| 下一張 | `runs` | `flat` | 預建時間（`next_us`） |
|---|---:|---:|---:|
| `sync_breath_*`／`sync_dark` | 1 | 57,600 B | 30–44 ms |
| `sync_rainbow` | 28,800 | 172,800 B | 241–269 ms |

一個 5 段循環（250 幀）就停 4×33 + 255 ≈ 390 ms ≈ 8% 時間 → 幀率由 50–51 跌到 46.7–46.9。
呢個係**內容**造成，唔係 PSRAM：1 run 的 mode 根本唔會讀 flat 表（
`nc_px_layout_apply()` 在 `nruns ≤ 64` 時走 run 路徑），但 `flatify()` 照樣展開，
所以每次換場都在建一張用唔到的 57.6 KB 表。

**量幀率要 reset 先量**：`starved`／`render_frames` 由開機起累積，而開機預建（9 個 mode）
要才幾秒冇幀，直接讀會把開機那幾秒計落去。`0xF079`／`0xF071` 的靜態值可以直接讀，
但**速率**一定要用 `probe_delta.py`（兩次讀數相差）：

```bash
python artifacts/_invest/probe_delta.py --port COM15 --addr 0x0001 --settle 45 --window 25
```

要連 memory／prebuild 一齊看，就再跑：

```bash
python artifacts/_invest/multi_probe.py --port COM15 --addr 0x0001 --settle 45 \
       --cmd 0xF079 --cmd-arg 0xF081:00
```

`starved` 唔再係「一直升係正常」：`s_nonew` 應該 ≈（tick 速率 − 幀率），`s_noslot`／`s_qfull` 應該係 0；
如果 `s_noslot` 升，睇 `full`（環滿等 render）同 `next_us`（換場重建）就知卡在哪。

## 已知未解

- **逐像素 layout 會爆**：`sync_rainbow`（3 entry × 9,600 px）＝ **28,800 runs**、
  flat 表 172,800 B、cache 460 KB，換場重建 373 ms（掉 ~18 幀）。
  要 run stride 壓縮（或 effect 一次過寫 rgb）才會好，見 status.md §7.546 E。
- `ncm` 在 9,600 px 之下 `plugin_v2_lab 超支 20–36 ms（strike 1–3/3）`：WASM 插件預算追唔上大畫面，
  同 pixel 管線無關，要另開。
- 三機同步量測要在**每塊板都跑同一顆映像＋同一組 config** 才有意義；A（`0x0011`）目前只答小幀。
