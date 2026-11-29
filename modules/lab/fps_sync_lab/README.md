# fps_sync_lab — 多塊 MCU 的長時間 FPS／同步長跑（0xF081）

> **狀態**：工具就緒（2026-11-30），**未上板**。硬件一到就照 §4 跑。
> **前提**：板上的 image 要開 `CONFIG_NETCORE_PIXEL` ＋ `CONFIG_NETCORE_CONTENT`
> （`0xF081` 由 pixel_paint_task 註冊）。用 `ESP32-S3-SuperMini-16lane` 或
> `ESP32-S3-SuperMini-LED-Textkit`，**唔係** `ESP32-S3-SuperMini`（冇 pixel）。

---

## 1. 要驗的是什麼

用家的模型：**render 忠實執行設定的播放間隔，效果每一格照設定生產 → render 控制好
消費節奏，就完全掌控 fps**。所以測試唔應該只看「平均 50 fps」，要看：

| 指標（0xF081 回傳） | 意思 | 出問題代表 |
|---|---|---|
| `target_us` | 設定節拍（`system.json frame_interval_ms × 1000`） | — |
| `n` | 已記錄的幀間隔數（render 實際跑了幾拍） | 對比「主機經過時間 / target」→ **丟步** |
| `frames` | render 實際推送的幀數 | 比 `n` 少 = 生產／環來不及（`starved`） |
| `avg_us` / `sd_us` / `max_us` | 逐拍間隔的平均／標準差／最長 | sd 大 = 抖動；max 大 = 卡頓 |
| `bad` | `|dt − target| > 20%` 的次數 | 節拍唔準 |
| `starved` | render 想取新格但環冇 | 生產者跟不上（effect／paint） |
| `late` | 這一輪做超過一個 period | 某一層超時 |
| `overrun` | 尖峰超出時間緩衝（slack） | 真正的丟拍 |
| `catchup` | 用時間緩衝吸收掉的尖峰 | 有尖峰但吸收得到 |
| `slack_us` | 時間銀行餘額（上限 `NETCORE_PIXEL_SLACK_MS`） | 長期見底 = 一直遲到 |

**丟步（missing steps）** = `主機經過時間 / target_us − n`。
三塊板各自跑，所以同時比較「每塊板的 n 對同一個主機時間」→ 板間相對速率（ppm）。

---

## 2. 三塊板怎麼接

### A. 直接 USB（建議第一次用這個）

三塊板各自插 USB（同一個 hub 也可以），每塊板一個 port：

```bash
python3 modules/lab/fps_sync_lab/fps_sync.py \
    --dev /dev/cu.usbmodemA@0001 \
    --dev /dev/cu.usbmodemB@0011 \
    --dev /dev/cu.usbmodemC@0012 \
    --hours 8 --interval 60
```

- `@ADDR` 可以省（＝廣播）；寫了就是對那個 cID 單播。
- 三塊板的 `frame_interval_ms` 要一樣（預設 20 ms）；用 `system.json` 改。

### B. 經 1-wire 橋（一個 USB、多個 ADDR）

如果三塊板都已經上了 `onewire_ota_lab` 的橋配置，而且 image 有 pixel：

```bash
python3 modules/lab/fps_sync_lab/fps_sync.py \
    --dev /dev/cu.usbmodemM@0001 \
    --dev /dev/cu.usbmodemM@0011 \
    --dev /dev/cu.usbmodemM@0012 --hours 8
```

> 注意：橋接配置的 image 要同時有 pixel（`0xF081`）＋ UART route。
> `ESP32-S3-SuperMini-16lane` 預設 UART 未開，要用 `owlab.py role` 上
> `hardware-uart.json`＋slave 的 `system.json`（但 slave 的 `system.json`
> 要保留 `frame_interval_ms` 與 pixel 資產；本 lab 只改 link／route，不動 pixel）。

---

## 3. 讓畫面真的有在生產（可選）

`render` 冇內容都照樣每拍跑（`n` 會增長），但 `frames=0`、`starved` 一直加。
要量「每一格真的有生產」，把 16lane 的 mode 資產上傳：

```bash
python3 modules/lab/fps_sync_lab/fpslab_assets.py \
    --port /dev/cu.usbmodemA \
    --src ports/project/S3/ESP32-S3-SuperMini-16lane/data/pixel
# → 上傳 effects/map/modes/registry 到 /pixel（store-relative ⇒ 裝置 /data/pixel），
#   最後送 0xF06F reload
```

三塊板都要做一次（或做一次之後用 bridge 的 FILE？目前 FILE 只走 USB，逐一插）。
`auto_play=false` 的 registry 會停在目前 mode；要確定有 mode，跑
`python3 tools/nc4.py --port P raw 0xF06D <mode_id>`（mode id 見 modes/*.json）。

---

## 4. 跑法

### 4.1 先確認有 tick（5 秒）

```bash
python3 modules/lab/fps_sync_lab/fps_sync.py --dev /dev/cu.usbmodemA --check
#  清／讀 0xF081：target_us=20000 n=0 frames=… overrun=…
#  +249 個間隔 / 5 s（≈49.8 fps；avg 20013 µs）   ← 50 fps × 5 s 的預期值，未量
```

- `target_us=0` 或冇回覆 → pixel 任務未開（`status tasks` 四條要 `running=1`）。
- `n` 增長但 `frames` 唔動 → 冇內容（正常，見 §3）。
- `avg` 同 `target` 差很遠 → 先查 `frame_interval_ms`。

### 4.2 長跑（背景）

```bash
nohup python3 modules/lab/fps_sync_lab/fps_sync.py \
    --dev /dev/cu.usbmodemA@0001 \
    --dev /dev/cu.usbmodemB@0011 \
    --dev /dev/cu.usbmodemC@0012 \
    --hours 8 --interval 30 --csv /tmp/fps_sync_8h.csv \
    > /tmp/fps_sync_8h.log 2>&1 &
```

- 開始時三塊板同一刻清零 0xF081（相差幾 ms，這是本測試的解像度上限）。
- 每 30 s 取樣一次；斷線／重連會計 `fail`，CSV 有 gap。
- 收工（或 SIGTERM）印摘要：每塊板的 n／frames／missing／overrun／starved／bad／
  速率 ppm；板與板的相對 ppm、相位差。

### 4.3 CSV 欄位

`t_s, dev, addr, n, frames, avg_us, sd_us, min_us, max_us, bad, overrun, catchup,
starved, late, phase_ms, missing_steps`

---

## 5. 判讀

| 觀察 | 結論 |
|---|---|
| `missing` 隨時間線性增長，`overrun` 同步增加 | 真正的丟步：某一層超時／過載。看 `max_us`、`starved`、`late` 找是哪一層 |
| `n` 準，但板間 ppm 差 > 20 | 晶振差異（正常）；需要 resync 週期或硬同步線 |
| `avg_us` 穩定但 `sd` 大、`bad` 多 | 抖動：查 USB／Wi-Fi／SD 等干擾（見 `docs/03_notes/buffer-interference.md`） |
| `starved` 一直加、`frames` < `n` | 生產者（effect／paint）跟不上 render；不是 render 的錯 |
| `slack_us` 長期見底 | 一直遲到；`overrun` 會跟著上升。**唔好加大 cap**（AGENTS §10.5b） |

### 5.1 「同步」的物理限制（要講清楚）

三塊板各自用自己的晶振，典型 ±10 ppm：

- 10 ppm ≈ **36 ms / 小時**、**0.86 s / 日**。
- 所以「同步」只能做到：**同一刻清零、同一個時間窗比較**。板間相位會隨時間漂，
  呢個係物理，不是 bug。
- 要長時間鎖相（例如三塊板要同一個畫面）只有三條路：
  1. 一條硬 sync 線（GPIO 脈衝／VSYNC）——最準；
  2. master 週期廣播 frame tick（經 1-wire bus）——受 bus 延遲同丟幀影響；
  3. 容忍漂移，週期 resync（依 ppm 算週期，見 `tools/fps_longrun.py` 的建議公式）。
- 本工具量的是「每塊板有冇忠實跑自己嘅節拍」＋「板間相對速率」；它**不會**
  假裝三塊板鎖相。

---

## 5.1 已驗證流程（2026-11-30 單板）

pixel 映像（16lane）上板＋`/pixel` 資產之後，實測：

```bash
# 設模式（三塊板同一個 delay = 同一個時間起播）+ 清零 + 取樣
python3 modules/lab/fps_sync_lab/fps_sync.py --dev /dev/cu.usbmodemX \
    --mode 2 --delay 300 --seconds 12 --interval 2
```

- `MODE_SET`（0x3105）無 ACK；工具之後用 `MODE_GET`（0x3103）確認：
  真機 `id=2, running=1, elapsed` 隨時間增加。
- 單板 50 fps：`n=501, frames=501, avg=20000 µs, sd=6 µs, overrun=0`。
- `0xF081` 的 reset 只清 jit；`overrun/starved` 係累計值 → 工具已改為由 reset 起計 delta。

## 5.2 45 分鐘單板基線（2026-11-30，真機）

`fps_sync.py --mode 2 --delay 1000 --seconds 2700 --interval 60`：

| 指標 | 結果 |
|---|---|
| intervals / frames | 131,997 / 131,997 |
| missing | +3 步（-22.7 ppm vs Mac 時鐘） |
| avg / sd | 19,999 / 200 µs |
| min / max | 19,937 / 20,074 µs |
| overrun / starved / bad | 0 / 0 / 0 |
| ring drops / full | 0 / 2,243,947（full = 背壓） |
| MODE elapsed | 2,640,266 ms |

- CSV 的 `overrun/catchup/starved/late/bad/ring_*` 係**絕對值**（工具保留原始讀數）；摘要
  印的是「由 reset 起計」的差值。`mode_elapsed_ms` 係該板自己 MODE_SET 之後的毫秒數，
  同一刻比較三塊板就係起播對齊＋晶振漂移。
- 檔案每輪 flush，長跑中途 kill 都唔會冇數據。

## 5.3 長跑 CSV 摘要（`summarize.py`）

```bash
python3 modules/lab/fps_sync_lab/summarize.py --csv /tmp/fps_sync_8h.csv \
    --title "3 板 8 h"
```

- 逐板：intervals／frames／expected／missing／ppm／avg·sd／min·max／overrun／
  starved／ring drops／MODE elapsed；多板再加相對 ppm、MODE 相位差、各板相位。
- 只讀 CSV，唔連板；累計值會減第一個樣本（等同「由 reset 起計」）。
- 45 分鐘單板基線就是它出的（missing +3、-22.7 ppm、overrun 0、ring drops 0）。

## 5.4 映像切換（`switch_image.py`）

bridge／pixel 兩個映像不能同時（I80 lane 撞 UART0 GPIO1/2）。一支命令做齊：
上 FAT 配置（＋pixel 資產）→ OTA 對應映像 → 驗。

```bash
# 切去 pixel（上 16lane 配置＋/pixel 資產，OTA 16lane，驗任務／0xF081）
python3 modules/lab/fps_sync_lab/switch_image.py --port P --to pixel
# 切返 bridge（角色配置＋plain 映像，驗 cid）
python3 modules/lab/fps_sync_lab/switch_image.py --port P --to bridge --role master
```

2026-11-30 實測（同一塊板）：→ pixel 39 s（四條任務、0xF081 ticking）；
→ bridge 28 s（cid 0x0001、uart0 echo=1）。

## 6. 驗收標準（第一次跑要逐項填）

- [ ] 三塊板 `status tasks`：`render`／`pixel_encode_task`／`pixel_paint_task`／
      `pixel_effect_task` 全部 `level=4`、`started=1`、`running=1`。
- [ ] `--check` 三塊板都 `target_us=20000`、5 秒 ≈ +249 拍（50 fps 的預期值）。
- [ ] 8 小時長跑：`overrun`、`missing` 的數字（不是「應該冇」）。
- [ ] 記錄每塊板的 `missing`／`overrun`／`starved`／`bad`／ppm／相位差。
- [ ] 記錄 image sha256、`idf=`、三塊板 MAC、`frame_interval_ms`、取樣間隔。
- [ ] 結果貼 `docs/00_pm/status.md` 新 §7.x。

---

## 7. 已知限制

- `0xF081` 的分頁／回覆上限 2,600 B：hist 64 格已經佔不少，但實測正常。
- `n` 是「render 跑的拍數」，不是「畫面變化的次數」（內容靜止都照跑）。
- 長跑期間如果 reboot，`frames` 會由 0 再計；CSV 會見到 `n` 倒退 → 工具只記
  最後一次讀值，摘要會偏高。要嚴格就分段跑（或看 CSV 的 `t_s` 斷點）。
- USB 重連會令 `--dev` 的 port 名可能變（macOS 的 `usbmodem*` 每次插拔可能改號）；
  長跑前先固定 hub／線，或中途用 `--check` 重建。
