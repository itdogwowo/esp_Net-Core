# 三機同步測試（GPIO48 板載 RGB）— 2026-12-01

> **狀態**：效能／燈效已在 master 驗到；**三機同時長跑未完成**（slave 部署＋FILE 上傳受阻）。
> 目標：三塊板同一個 3 段 1 秒燈效，啟動只送一次 MODE_SET，觀察一段時間的丟步／漂移。

## 1. 燈效（純 JSON，唔改 C）

| 段 | 內容 | mode id | 幀數 |
|---|---|---|---|
| 1 | RGB 呼吸（正弦、三通道 120°） | 20 `sync_breath` | 150 |
| 2 | 快速彩虹（色環每 1 s 一圈） | 21 `sync_rainbow` | 150 |
| 3 | 全暗 | 22 `sync_dark` | 150 |

> **為什麼係 150 幀**：effect／paint 係 buffer-driven（冇 20 ms period），實測約
> 150 fps 自由跑；render 才係 50 fps。`maxF=50` 會變成每 0.33 s 換段（log 證實），
> `maxF=150` 才 ≈1.0 s（log：1220→2220→3220 ms，每段 1000 ms）。

- effects：`data/pixel/effects/sync_effects.json`（id 20–26；獨立檔，避免 effects.json 過大）
- modes：`data/pixel/modes/sync_{breath,rainbow,dark}.json`，`maxF=50`
- registry：`auto_play=true`，list `[sync_breath, sync_rainbow, sync_dark]`
- 起播：一次 `MODE_SET`（0x3105，`mode_type=1, mode_id=20, delay, brightness=255`）；
  之後由 `content_auto_advance()` 每 50 幀換下一段，冇週期 resync。
- 核心分配（`data/config/tasks.json`）：effect core0；paint／encode／render core1；
  target 20 ms（50 fps）。

## 2. 板／配置

| 板 | cID | 配置 | 硬件 |
|---|---|---|---|
| Master | 0x0001 | `espnow-master.json` | `hardware-i80-48-no-uart.json` ＋ `driver-led48.json` |
| Slave A | 0x0011 | `espnow-slave-a.json` | 同上 |
| Slave B | 0x0012 | `espnow-slave-b.json` | 同上 |

映像：`ESP32-S3-SuperMini-16lane-espnow`（tests）＝ pixel 任務＋ESP-NOW link。
上板工具：`modules/lab/espnow_lab/espnow_lab.py setup`（已把 sync assets 加入 ASSETS）
／`modules/lab/fps_sync_lab/fpslab_assets.py`（上載整個 data/pixel）。

## 3. 觀察方法

- 讀 `0xF081`（render 節拍）＋`MODE_GET`（0x3103/0x3104：mode_id、elapsed、running）。
- `fps_sync.py --dev PORT@ADDR --mode 20 --delay … --seconds N --interval 1`
  只喺開始送 MODE_SET；之後只讀，冇再寫。
- 三塊板同一個起播 delay → 同一時間窗比較 mode elapsed／missing steps／ppm；
  板載 LED 用肉眼睇 3 段循環有冇邊塊板停／跳／暗錯。

## 4. 2026-12-01 實測（master 0x0001，app `bd8dd641`）

- `nc4_log` 證實 auto_play 正常：
  `sync_breath → sync_rainbow（每 50 幀）`、`sync_rainbow → sync_dark`、
  `sync_dark → sync_breath`，每段約 1 s（log 時間戳 904→1549→28561 ms）。
- `MODE_SET` id=20 後 `MODE_GET` 回 `running=1`、elapsed 增加；
  板載 GPIO48 LED 按 3 段循環；log 換段間隔 **1000 ms**（見上）。
- `0xF081` 可讀（target 20000 µs）；host 端 fps_sync 摘要正常。
- 單板 20 s 基線（`fps_sync --mode 20 --delay 1000 --seconds 20`）：
  `n=801, frames=770, missing=-1, avg=19999 µs, sd=205, overrun=1,
  starved=31, bad=0, ring full=12814`。→ render 節拍穩，但 effect／paint
  producer 有 31 次趕唔上（starved）；三機比較前要留意。
- **未完成**：slave A／B 上同一個 3 段資產＋同步長跑。第三塊（slave A）之前有
  bootloader 卡住紀錄（espnow_lab/README §7.3）；slave B 未切去 espnow pixel 配置。
- **FILE 上傳問題（已定位）**：失敗的 `FILE_END` 會留低
  `<path>.tmp`／`<path>.bak`；之後同一路徑再 upload 會在 rename 階段回
  `err_write_fail`（大細無關，8 B 都可能中），而且 session 卡住變 `err_busy`。
  **解法**：先 `nc4_file.py delete <path>.tmp/.bak`，再 put；reboot 可清
  session。清理後 tasks.json、sync_effects、modes、registry 全部上載成功。
- slave B（11401）仍係舊 bridge app（`1b9dbbaf`，cid 1），未切 espnow pixel
  配置；setup 上傳時 port 反覆 reset（termios Errno 6），未完成。
- slave A（0x0011）未接／bootloader 舊問題。

## 5. 下一次要跑

1. 三塊板各自 USB（或先上資產再切 ESP-NOW）確保 `/pixel` 有 sync 檔。
2. 三塊板同一個 `MODE_SET` delay 起播，之後不再寫；只讀 `0xF081`／MODE_GET。
3. 長跑 ≥30 min，記錄每板 `n/frames/missing/overrun/starved/sd/phase`；
   板間 ppm／相位差；LED 肉眼有冇跳段。

## 6. 2026-12-01 追記：板身份／部署

- **1 秒一段已驗**：改 `maxF=150` 後，master log 換段
  `1220→2220→3220 ms`（每段 1000 ms），LED 3 段循環。
- **Slave B（MAC `2c:2c:30`，cid 0x0012）**：已 OTA 同一 `bd8dd641` 映像，
  上 `espnow-slave-b`／`hardware-i80-48-no-uart`／`driver-led48`／tasks，
  以及 sync_effects/map/modes/registry；boot log 證實 auto_play 每 150 幀一段。
- **Master（原 1401）**：切去 ESP-NOW master 時遇到 **FAT config 寫入後
  fetch 仍舊**；現在 `/dev/cu.usbmodem1401` 的板 MAC `2c:59:60`、cid 0x5960、
  config 係 default（`nctx`/`outbound`，I80/UART 全關），未係 master。
- **`/dev/cu.usbmodem*` 會跟插拔次序換板**：11401 現為 MAC `2c:2c:30`
  （slave B），1401 為 MAC `2c:59:60`（default）。要先用
  `esptool flash_id`／`status sys cid` 認板，唔可以靠 port 名。
- 因為 master 配置未上到，ESP-NOW probe `0x0012` 0/5；三機長跑仍未開始。
- **FILE 上傳**：`.tmp/.bak` 清掉後大部分檔案可上；但 master 的
  `system.json` 寫入後 fetch 仍舊，原因未定位（可能寫錯板／config 驗證後回退）。
  下一步用「先 fetch 確認、再 reboot、再 fetch」逐步驗，唔好靠一次 OK。

## 7. 2026-12-01 兩板同步（各自 USB，無 ESP-NOW master）

因為 master ESP-NOW 配置寫入受阻，改用**兩塊板各自 USB**：
11401（cid 0x0012，MAC 2c:2c:30）＋1401（cid 0x5960，MAC 2c:59:60）。
兩塊都上同一個 `bd8dd641` 映像、`driver-led48`、`tasks.json`（effect core0、
paint/encode/render core1）、同一組 sync 資產；`fps_sync.py` 對每塊板只送一次
MODE_SET（mode 20，delay 1000 ms），之後只讀 0xF081。

### 30 秒結果

| 板 | n | frames | missing | avg | sd | overrun | starved | bad |
|---|---|---|---|---|---|---|---|---|
| 11401 @0012 | 1251 | 1203 | −1 | 19999 µs | 205 | 0 | 48 | 0 |
| 1401 @5960 | 1252 | 1205 | −2 | 20000 µs | 53 | 0 | 47 | 0 |

- 板間相對速率 **−800 ppm**（11401 比 1401 慢約 0.8 ms/s）。
- MODE elapsed 起播差：第一個樣本 281 ms → 最後 415 ms（start_delay 對齊＋晶振漂移）；
  30 s 內相位差 415 ms，主要係起播量測差，需要更長跑分離晶振漂移。
- 兩板 render 節拍都穩（overrun 0、bad 0）；starved 各 ~47 次（producer 趕不上）。
- ring full 約 20k（背壓，非 drop）。

> 注意：`missing` 負數 = 板跑得比主機時鐘預期多，係主機量測窗口／開機時間差，
> 唔係真丟步；長跑看斜率才有意義。

### 60 秒兩板（第二次，兩塊都成功取樣）

| 板 | n | frames | missing | avg | sd | overrun | starved | bad | ppm |
|---|---|---|---|---|---|---|---|---|---|
| 11401 @0012 | 2751 | 2675 | −1 | 20000 µs | 49 | 0 | 76 | 0 | +363.6 |
| 1401 @5960 | 2752 | 2647 | −2 | 20000 µs | 67 | 0 | 105 | 0 | +727.3 |

- 相對速率 **−363.6 ppm**；MODE elapsed 差 263→411 ms（55 s）。
- 兩板 `overrun=0`、`bad=0`、`sd<70 µs`；render 節拍穩。
- `starved` 每板 76／105 次（producer 趕唔上 render 的拍），`ring full` 約 45k
  （背壓，不是 drop）。
- 5 分鐘長跑只有 1401 取樣成功（11401 中途 drop）：`n=14501, frames=13980,
  missing=-1, avg=19999, sd=205, overrun=0, starved=524, +69 ppm`。

## 8. 2026-12-01 08:xx 第三塊板 OTA＋slave A 配置

- 用 `/tmp/ota_slow.py` 對 **1401（MAC 2c:59:60）** OTA 同一
  `ESP32-S3-SuperMini-16lane-espnow` 映像（app `bd8dd641`，WRITE 27.6 s／
  51.5 KB/s，END 驗證通過）。
- `espnow_lab.py setup --role slave-a --no-ota`：cid **0x0011**、pixel 任務
  `render/encode/paint/effect` 全部 lv4/loop1；`0xF079` mode=sync_breath、
  px=1、lane0=i80/1lane/8bit/px1；`0xF081` target=20000 µs。
- 11041（原 slave B）已改 master 0x0001；ESP-NOW probe `0x0011` **0/5**
  （slave link frames=0），所以**經 ESP-NOW 的 OTA／同步仍未通**。
- 用兩塊板各自 USB 做 master/slave 同步：
  | 板 | n | frames | missing | avg | sd | overrun | starved | ppm |
  |---|---|---|---|---|---|---|---|---|
  | 11401 @0001 | 1251 | 1248 | −1 | 19999 | 195 | 0 | 3 | +800 |
  | 1401 @0011 | 1252 | 1211 | −2 | 19999 | 205 | 0 | 41 | +1600 |
  相對 −800 ppm；MODE elapsed 差 271→414 ms（25 s）。
- **實體板數**：`/dev/cu.usbmodem*` 只有 11401、1401 兩塊；第三塊
  （原本 0x0012）目前冇枚舉到。所以「三機」仍欠一塊。
