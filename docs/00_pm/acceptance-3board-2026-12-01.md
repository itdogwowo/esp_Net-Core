# 三機驗收 runbook（同步＋轉寄 OTA）— 2026-12-01

> 目標：**三塊板同一套 sync 燈效**（MODE_SET 一次起播、量相位差）＋**經 bridge 的
> OTA**（master 轉寄去 slave，推完 verify app hash）。
> 工具：`modules/lab/onewire_ota_lab/accept3.py`（已完成、可 `identify`／`sync`／`ota`）。
> 限制：用家最多同時 **2 條 USB**。所以安排係 **master＋Slave B 插 USB，Slave A 只靠
> ESP-NOW 在線**；A 已經係 slave A 配置（2026-12-01 12:00 狀態）。

---

## 0. 前置

- 映像：`artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane-espnow.bin`
  （tests；`fw dbb09ccd-dirty / app 673be1da`，已含轉寄 staging＋生命週期修正）。
- 三塊板同一組 sync 資產（`sync_breath/sync_rainbow/sync_dark` 20–22、maxF=150）。
- Slave A：現時 COM15 上（MAC `2c:59:60`、cid 0x0011、app 673be1da）——如果換咗插位，
  先用 `accept3.py identify`／`esptool flash_id` 認板，**唔好靠 COM 號**。

```powershell
cd C:\Users\bl24847\Documents\code\git\esp_Net-Core
python modules/lab/onewire_ota_lab/accept3.py identify
```

期望：兩塊 USB 板（master 候選＋Slave B 候選）＋A 喺空中（identify 只見 USB 板）。

---

## 1. 上映像＋角色（2 條 USB）

假設 `identify` 見到 `COMm`、`COMs`（其中一塊之後做 master、另一塊做 Slave B）：

```powershell
# 1a) 兩塊都先上同一個 tests 映像（唔知 cid 就用 broadcast 0xFFFF；每次一條 port）
python tools/ota.py --port COMm --addr 0xFFFF artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane-espnow.bin
python tools/ota.py --port COMs --addr 0xFFFF artifacts/.../ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane-espnow.bin

# 1b) 角色：master / slave B（setup 會上 hardware no-uart＋system＋driver-led48＋tasks＋sync 資產）
python modules/lab/espnow_lab/espnow_lab.py setup --port COMm --role master  --no-ota
python modules/lab/espnow_lab/espnow_lab.py setup --port COMs --role slave-b --no-ota
```

> 如果 setup 因為 FILE session 卡住（`err_busy`）失敗：跑一次
> `tools/ota.py --port <port> --abort` 或 reboot，再 `nc4_file.py delete <path>.tmp`／
> `.bak`（bug #16），然後重試。

確認三塊都在線（A 經 master 轉寄）：

```powershell
python modules/lab/onewire_ota_lab/accept3.py sync --port COMm --dry-run
```

期望：`0x0001`（master 自己）、`0x0011`（A）、`0x0012`（B）三個都答到 status。

---

## 2. 同步驗收（ESP-NOW，MODE_SET 一次）

```powershell
python modules/lab/onewire_ota_lab/accept3.py sync --port COMm `
  --addrs 0001,0011,0012 --mode 20 --delay 1500 --samples 12 --interval 5
```

**PASS 準則**
- 第一 round：三塊 `mode_id` 都 = 20（若否：資產未上齊／板未重啟）。
- 同一 round 內相位差（board elapsed − master elapsed）**±10 ms 內**；
  長跑 12 round（≈1 min）睇漂移；LED 肉眼 3 段循環同步、無板停／跳。
- 記錄：每 round 三塊 `elapsed`、skew、有冇 missing。

> 備註：slave 經 master 轉寄查詢會多幾 ms 網絡延遲；呢支工具係同一個 round 內
> 順序讀，skew 已包含讀取差，量級幾 ms，足夠分辨「同步／唔同步」。

---

## 3. 轉寄 OTA 驗收（兩條路，任選／最好兩條都做）

### 3.1 ESP-NOW 橋（唔使換線，最方便）

```powershell
# 目標 Slave A（無 USB，純空中）
python modules/lab/onewire_ota_lab/accept3.py ota --port COMm --addr 0x0011 `
  --chunk 224 --image artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane-espnow.bin
```

- ESP-NOW 幀上限 250 B → **chunk 224**；速度慢（約 1–5 KB/s），要耐心。
- 新版 `tools/ota.py` 已容錯（自動清 session／offset mismatch／重開）；中途失 ACK
  會重試，唔會留污染。
- 期望：`END ok（驗證通過）` → APPLY → 等 8 s → status `app` 有變 → ✅。

### 3.2 單線橋（較快；已多次驗證 ~26–32 KB/s）

需要 master＋B 換單線配置，A 都要換（A 無 USB，先經 ESP-NOW 推 config 再 reboot）：

```powershell
# (a) 先（master 仍係 ESP-NOW 配置時）經橋推 A 的單線配置
python modules/lab/onewire_ota_lab/bridge_push.py --port COMm --addr 0x0011 `
  modules/lab/onewire_ota_lab/config/hardware-uart-i80-48-mosfet.json /config/hardware.json
python modules/lab/onewire_ota_lab/bridge_push.py --port COMm --addr 0x0011 `
  modules/lab/onewire_ota_lab/config/slave-a.json /config/system.json
python tools/nc4.py --port COMm --addr 0x0011 reboot

# (b) master＋B 換單線配置（各自 USB）
python tools/nc4_file.py --port COMm --addr 0x0001 put modules/lab/onewire_ota_lab/config/hardware-uart-i80-48-mosfet.json /config/hardware.json
python tools/nc4_file.py --port COMm --addr 0x0001 put modules/lab/onewire_ota_lab/config/master.json /config/system.json
python tools/nc4.py --port COMm --addr 0x0001 reboot
# 對 COMs 做同樣兩步，system 用 slave-b.json

# (c) 單線 scan 3/3
python modules/lab/onewire_ota_lab/owlab.py scan --port COMm

# (d) 經單線橋 OTA（chunk 4096）
python modules/lab/onewire_ota_lab/accept3.py ota --port COMm --addr 0x0011 `
  --chunk 4096 --image artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane-espnow.bin
```

**PASS 準則**：`WRITE ok`（≈26–32 KB/s）＋`END ok（驗證通過）`＋目標 `app` 有變。

---

## 4. 驗收記錄（貼返 status §7.528）

| 項目 | 命令 | 結果（PASS／FAIL＋數字） |
|---|---|---|
| 三機在線 | `accept3.py sync --dry-run` | |
| 同步（MODE_SET 20/delay） | `accept3.py sync` | skew 範圍、missing、漂移 |
| 轉寄 OTA（ESP-NOW） | `accept3.py ota --chunk 224` | 時間、KB/s、app before→after |
| 轉寄 OTA（單線） | `accept3.py ota --chunk 4096` | 時間、KB/s、app before→after |
| LED 肉眼 | — | 3 段 1 s 循環、無停／跳／暗錯 |

---

## 5. 疑難排解

1. **`accept3.py identify` 見到 1 塊或 0 塊**：USB 未插實／板仲 bootloop（換 USB 線／
   用 esptool `chip_id` 認板，MAC 尾六位對角色）。
2. **`sync` 有板 missing**：master 的 routes 未包含該 cID 方向，或板 cid 未設好；
   先 `--dry-run`，再查 master `0x1105 ROUTE_GET`。
3. **OTA mid-way 失敗**：新版工具會自動 ABORT／REBOOT；重跑即可。連續失敗就檢查
   `status net` 的 `drops`／log 有冇「轉寄 → ... 失敗」。
4. **FILE `err_busy`／`err_write_fail`**：見 bug #16（`.tmp/.bak` 殘留）；
   `nc4_file.py delete` 清走再上。
5. **Windows `UnicodeEncodeError`**：所有命令前設 `$env:PYTHONIOENCODING='utf-8'`。
