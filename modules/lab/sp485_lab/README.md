# sp485_lab — 四板 RS-485 測試台（1 Master ＋ 3 Slave）

> 目的：四塊 ESP32-S3-SuperMini ＋ SP485 模組掛同一條 RS-485 總線；
> PC 經 **Master** 的 USB 進場，用 `ADDR` 決定邊塊 Slave 執行（唔使逐塊插 USB）。
> 角色係 **runtime `/data/config`**，唔使為 Slave 另建 project／另燒 image。

```
        PC（tools/nc4.py／ota.py）
         │ USB（USB-Serial-JTAG，NC4）
         ▼
   ┌──────────┐  A/B 雙絞線（＋共用 GND）
   │  Master  │──────┬──────────┬──────────┐
   │ cID 0001 │      │          │          │
   └──────────┘  ┌───────┐  ┌───────┐  ┌───────┐
                 │Slave  │  │Slave  │  │Slave  │
                 │ 0011  │  │ 0012  │  │ 0013  │
                 └───────┘  └───────┘  └───────┘
```

| 角色 | cID | usb0 route | uart0 route | 說明 |
|---|---|---|---|---|
| Master | `0001` | `[decode0, uart0]` | `[decode0, usb0]` | 橋接：USB 入的幀轉去 RS-485，Slave 回覆轉返 USB |
| Slave | `0011`… | `[decode0]` | `[decode0]` | 只本地執行；回覆由 uart0 出去 |

**總線規則**：同一時間只可以一個 Master；所有 Slave 的 `master_cid` 設 `0x0001`
（SET_MASTER 寫 NVS，重開機仍在），回覆就只會單播返 Master。

---

## 1. 前置：板子要跑 C firmware（有 UART driver）

任何近日的 `esp_Net-Core` image 都可以（UART driver 係 firmware 的一部份）；
想連出廠預置都齊（UART 9/10/11、115200）就燒
`ports/project/S3/ESP32-S3-SuperMini-SP485`：

```bash
# 建置（出 artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-SP485.bin）
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-SuperMini \
    --project ESP32-S3-SuperMini-SP485
```

如果塊板仲係 MicroPython／白板，要入 download mode 再燒：

```bash
# 1) 拔電 → 按住 BOOT（IO0）→ 插電 → 2–3 秒後放開
# 2) 找 ROM 埠（product = "USB JTAG_serial debug unit"）
ls /dev/cu.usbmodem*

# 3) erase ＋ 寫（用 IDF 的 python，esptool 5.x）
PY=/Users/user/.espressif/python_env/idf6.1_py3.12_env/bin/python
B=artifacts/build/S3_ESP32-S3-SuperMini__ESP32-S3-SuperMini-SP485
$PY -m esptool --chip esp32s3 -p <ROM_PORT> -b 460800 \
    --before no-reset --after no-reset erase-flash
(cd $B && $PY -m esptool --chip esp32s3 -p <ROM_PORT> -b 460800 \
    --before no-reset --after watchdog-reset write-flash @flash_args)
```

> ⚠ S3 由軟件入 download mode（MicroPython `machine.bootloader()`）會卡住：
> USB 仍掛住舊裝置、esptool 連不到 → **一定要拔電＋按住 BOOT 插電**。

## 2. 設定角色（每塊板做一次）

```bash
# Master（插住 USB 那塊）
python3 modules/lab/sp485_lab/setrole.py --port /dev/cu.usbmodemXXXX --role master

# Slave（插住 USB；--id 自己揀，唔好撞）
python3 modules/lab/sp485_lab/setrole.py --port /dev/cu.usbmodemXXXX --role slave --id 0012

# Slave 冇 USB、只接住 RS-485：經 Master 的橋接改（Master 要行住）
python3 modules/lab/sp485_lab/setrole.py --port <MASTER_PORT> --addr 0x0013 \
    --role slave --id 0013
```

工具做齊：找目前 cID（`--addr` 或 identify）→ 生成 `system.json` → FILE 上傳
（`--chunk 400`，過 UART 幀上限）→ reboot → 驗新 cID →（Slave）SET_MASTER `0x0001`。

- `--dry-run`：只印會寫的設定，唔上傳。
- 換角色就跑同一支工具；**唔使重 build、唔使重燒**。
- `fs_format`／換 project 會清走 `/data/config` → 角色要重設。

## 3. 驗證

```bash
# Master 自己
python3 tools/nc4.py --port <MASTER_PORT> --addr 0x0001 status sys

# 逐個 Slave（經 RS-485）
python3 tools/nc4.py --port <MASTER_PORT> --addr 0x0011 status sys
python3 tools/nc4.py --port <MASTER_PORT> --addr 0x0012 status sys
python3 tools/nc4.py --port <MASTER_PORT> --addr 0x0013 status sys

# 總線計數（Master 的 uart0 drops 應為 0）
python3 tools/nc4.py --port <MASTER_PORT> --addr 0x0001 status net
```

- **一定要帶 `--addr`**：廣播（`0xFFFF`）的查詢類指令係 DROP（唔執行、唔回）。
- 2026-12-04 起 `system.json` 的 uart0 加 `cfg.rx.region=4128／slots=16`：
  預設 1,024 B 只夠 `status sys`，`status net`／`status cfg`／FILE 讀（>1 KB）會 timeout。

## 4. 四板實測（2026-12-04）

| 項目 | 結果 |
|---|---|
| Master `0x0001`（USB） | `status sys` OK |
| Slave `0x0011`（經 RS-485） | `status sys` OK、`status net` OK、`system.json`（1,256 B）下載 OK |
| Slave `0x0012`（USB 直連設定） | cID 0x0012、routes 全 `[decode0]`、`uart0 frames` 有數、drops 0 |
| Slave `0x0013`（USB 直連設定） | cID 0x0013、routes 全 `[decode0]`、config 下載 OK |
| 10× `status sys` 到 `0x0011` | **10/10**，median RTT **9.3 ms** |
| Master `uart0` | frames 12／1,538 B／**drops 0** |

> 2026-12-04 現況：**四塊都已設定** —— `0001`（Master）、`0011`／`0012`／`0013`（Slave）。
> 驗 RS-485 全鏈路要 Master 插住 USB（佢係橋接）：`--addr 0x0011/0x0012/0x0013 status sys`。

## 5. 檔案

| 檔案 | 作用 |
|---|---|
| `setrole.py` | 角色設定（Master／Slave；USB 直連或經橋接） |
| `baud.py` | **手動提速／還原**（四塊一齊改 `hardware.json` baudrate；`--show` 睇現值） |
| 角色設定來源 | `ports/project/S3/ESP32-S3-SuperMini-SP485/data/config/system.json`（工具會改 cID／routes，其餘照抄） |
| 硬件層 | 同 project 的 `data/config/hardware.json`（UART1、TX10／RX11／EN9、**115200**；baud 由 config 決定） |

## 6. 性能實測（2026-12-04，四板在線）

設定：Master `0x0001`（USB）＋ Slave `0x0011/0012/0013`（RS-485）、UART1（baud 由 config 決定）、
`uart0 rx region 4128`。

| 測試 | 結果 |
|---|---|
| RTT `status sys`（10 次） | Master **4.0 ms**；每個 Slave **~9.0–9.1 ms**，全部 10/10 |
| FILE PUT 64 KiB（chunk 4096） | 2.2 s → **29.0 KiB/s**（wall 4.8 s，含開埠 settle 2.5 s） |
| FILE GET 64 KiB（chunk 4096） | ~2.0 s → **~32 KiB/s**（wall 4.5 s） |
| FILE 同 chunk 400 | PUT 3.2 s → 20.0 KiB/s（細 chunk 明顯慢） |
| **OTA** 712 KB（`ota.py --addr`） | **~25 s／塊**：WRITE 21.4 s = **33.2 KB/s**、END 驗 SHA 通過、APPLY 重開 |
| OTA `--window 4` | 33.2 KB/s ——**冇改善**（瓶頸唔係 ACK RTT） |
| Master `uart0` 計數 | 3 次 OTA＋檔案測試後：**1,387 幀／3,142,683 B／drops 0** |

**點解係 ~30 KB/s 而唔係線速 92 KB/s**：`--window 4` 冇變 → 唔係來回延遲；
FILE（FAT＋WL）同 OTA（raw flash＋SHA）都停在同一水平 → 裝置端寫入係瓶頸，
再加大 baud 幫助有限。要更快就要減少每幀固定成本（更大 chunk／少一次轉寄）或者
用 `--window` 之上的批次協定。

**OTA 指令**：

```bash
python3 tools/ota.py --port <MASTER_PORT> --addr 0x0011 \
    artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-SP485.bin
```

## 7. baud 曲線（2026-12-04，OTA 728,608 B）

| baud | WRITE | 吞吐 | 備註 |
|---|---|---|---|
| 921600 | 21.4 s | 33.2 KB/s | 穩定但慢 |
| 2 Mbps | 17.1 s | 41.7 KB/s | |
| **3 Mbps** | **15.9 s** | **44.9 KB/s** | 連做 3 次 44.8／44.8／41.8 → **手動提速上限（建議）** |
| 4 Mbps | 15.2 s | 46.9 KB/s | 另一次 95.6 s／7.4 KB/s，仲有一次 master 卡死（要 RTS 重置）|
| 4.5 Mbps | 15.0 s | 47.3 KB/s | 一次成功，未重測 |
| 5 Mbps | 75.1 s | 9.5 KB/s | FILE 在 @20480 冇回覆 |

- **5 Mbps 係 C firmware 的懸崖**：MicroPython 時代 5 Mbps byte-perfect，但果時係 1 KB 幀、
  單向 stream；C 係 4 KB 幀過 uart0 PUSH（4×256 slot、budget 8）再轉 USB，5 Mbps 追唔上 → 掉幀重送。
- **4 Mbps 已經邊緣**：快起上嚟 47 KB/s，但會忽然變 7 KB/s，甚至 master 卡死。
- chunk 上限：OTA `caps max_chunk=4096`、FILE >4096 回 `err_write_fail`；加大 `rx.region`
  （8,256）冇用，已還原 4,128。想再快就要改 firmware（更大 chunk／少一次轉寄）。
- 廣播掃描（4 塊同時回）：2 輪搵齊 4 個節點、4 個重複回覆去重、0 漏。

## 8. baud 慣例（2026-12-05 用家定案）

- **baudrate 一律由 config 決定**（`hardware.json` 的 `UART.list[].baudrate`），同 NC4 協議無關。
- 慣例：**冇寫 = 9600（真正預設）** → **一般部署 115200** → 特殊情況手動調高。
- 大批傳輸（OTA／大檔）之前，用戶可以手動把 `baudrate` 調到 3 Mbps（實測穩定、44.9 KB/s），
  完成後改返 115200。**呢個係小技巧，唔係協議功能**，所以唔會加 SPEED_* 指令落 esp。
- 4 Mbps 已踩邊界（一次 47 KB/s、一次 7.4 KB/s 仲卡死 master）；5 Mbps 會掉幀。上限建議 3 Mbps。

## 9. 手動提速驗證（2026-12-05 實跑）

```bash
python3 modules/lab/sp485_lab/baud.py --port <MASTER_PORT> --show          # 睇四塊 baud
python3 modules/lab/sp485_lab/baud.py --port <MASTER_PORT> --baud 3000000 # 提速
python3 modules/lab/sp485_lab/baud.py --port <MASTER_PORT> --baud 115200  # 改返
```

| 步驟 | 實測 |
|---|---|
| 115200 → 3 Mbps（四塊：3 Slave 先、Master 後） | **26.4 s**（含逐塊驗證；初次 41.7 s 係 `nc4_file.py` 2.5 s settle，已加 `--settle 0.5`） |
| 3 Mbps → 115200 | **24.8 s** |
| OTA 712 KB @3 Mbps | 15.8 s WRITE = **44.9 KB/s**（總 20.0 s） |
| OTA 712 KB @115200 | 78.7 s WRITE = **9.0 KB/s**（總 84.8 s） |
| RTT @3 Mbps | Master 4.0 ms、Slave 7.8–8.3 ms |

**值唔值**：切換成本雙程約 **51 s**。
- 1 塊：115200 84.8 s vs 提速 51+20=71 s → 邊際。
- 2 塊以上：2×84.8=170 s vs 51+40=91 s → 值；4 塊：339 s vs 131 s → **抵**。
所以「多塊／大批」之前手動提速，單塊細改就咁用 115200。
