# ESP32-S3-SuperMini-SP485 — 兩塊板 RS-485（SP485）測試台

> 用途：同一支 image 跑在兩塊 SuperMini，用外掛 SP485 模組互相收發；
> PC 經 USB 做 Master，RS-485 另一端做 Slave。
> 2026-12-03 硬件已實測（MicroPython 側、同一組腳位）：**雙向 10/10、5/5，無掉幀**。

---

## 1. 接線（兩塊板一樣）

| ESP32-S3 | SP485 模組 | 說明 |
|---|---|---|
| GPIO9 | EN（DE+RE 併埋） | **active-high**：1=發送（DE 拉高）、0=接收。模組如果 DE／RE 分開，兩支一齊接 GPIO9。 |
| GPIO10 | DI（TX） | ESP32 TX → 模組資料入 |
| GPIO11 | RO（RX） | 模組資料出 → ESP32 RX |
| 5V / GND | VCC / GND | 模組 5V；**兩塊板一定要共 GND** |
| A、B | A、B | 雙絞線，A 接 A、B 接 B；長線兩端加 120Ω 終端 |

- 板子供電：兩塊板各自 USB（或獨立 5V）。USB 只插一塊都可以，另一塊用獨立電源。
- **TX/RX 已經確認**：GPIO10=TX、GPIO11=RX，不需要對調（對調會完全收不到）。

## 2. 設定（已寫好）

`data/config/hardware.json`：

```json
"UART": {
  "enable": 1,
  "list": [{
    "id": 1, "baudrate": 115200, "rxbuf": 16384, "txbuf": 16384,
    "en_settle_ms": 1, "invert_tx": false, "invert_rx": false,
    "GPIO": { "tx": 10, "rx": 11, "en": 9 }
  }]
}
```

- UART1、8N1、**baudrate 一律由 config 決定**（同協議無關）。慣例：
  **真正預設 9600**（冇寫 baudrate 時）→ **一般部署 115200**（本 project 預設）→
  **特殊情況（大批傳輸前）用戶手動調高**，做完改返 115200。
- 手動提速實測（2026-12-04，OTA 712 KB）：3 Mbps **44.9 KB/s（穩定，建議上限）**、
  921600 33.2、4 Mbps 邊緣（會卡）、5 Mbps 會掉幀（9.5 KB/s）。曲線見 §8。
- `en_settle_ms=1`：DE 拉高後等 1 ms 才送（0 ms 會吃 start bit）。
- EN 由 `nc_uart_drv_write()` 自動切：拉高 → settle → 寫 → `uart_wait_tx_done` → 放低。
- `echo` 預設關：SP485 發送時 RE 一齊關，聽不到自己；量到 self-echo 才開 `links[].echo=1`。

`data/config/system.json`（出廠 = Master 橋接）：

| 來源 | 去哪裡 | 意思 |
|---|---|---|
| `usb0` | `[decode0, uart0]` | PC 入的幀先轉寄 RS-485，再本地執行（ADDR 決定邊塊做） |
| `uart0` | `[decode0, usb0]` | Slave 回覆經 RS-485 返到，原樣轉 USB 給 PC |

轉寄在 ADDR 過濾**之前**，所以 PC 送 `ADDR=<Slave cID>` 的幀會照樣出 uart0。

## 3. 建置／燒錄

```bash
# 建置（出 artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-SP485.bin）
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-SuperMini \
    --project ESP32-S3-SuperMini-SP485

# OTA（板子已經有 NC4；唔使 BOOT）
python3 tools/ota.py --port /dev/cu.usbmodemXXXX \
    artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-SP485.bin

# 換 project 之後建議重 seed（會清 /data）
python3 tools/nc4_file.py --port <PORT> set '{"System":{"fs_format":1}}' 1
python3 tools/nc4.py --port <PORT> reboot
```

> 兩塊板燒**同一支 image**，角色只用 `/data/config/` 分。

## 4. 角色（1 Master ＋ 3 Slave）

四塊板燒**同一支 image**，角色只係 `/data/config/system.json` 的 cID＋routes；
用 `modules/lab/sp485_lab/setrole.py` 一次過改（唔使重 build、唔使重燒）：

```bash
# 接住 USB 那塊做 Master（cID 0001、橋接）
python3 modules/lab/sp485_lab/setrole.py --port /dev/cu.usbmodemXXXX --role master

# 其餘三塊 Slave（cID 0011／0012／0013；插住 USB 做）
python3 modules/lab/sp485_lab/setrole.py --port /dev/cu.usbmodemXXXX --role slave --id 0012

# Slave 冇 USB、只接住 RS-485：經 Master 橋接改
python3 modules/lab/sp485_lab/setrole.py --port <MASTER_PORT> --addr 0x0013 \
    --role slave --id 0013
```

| 角色 | cID | usb0 | uart0 |
|---|---|---|---|
| Master | `0001` | `[decode0, uart0]` | `[decode0, usb0]` |
| Slave | `0011`… | `[decode0]` | `[decode0]` |

- Slave 的 `master_cid` 由 SET_MASTER（`0x1016`）寫 NVS = `0x0001`，回覆單播返 Master。
- Master 出廠預設**已經**係橋接版；`setrole.py --role master` 會順手把 cID 固定成 `0001`。
- 詳細教學、四板實測數字：`modules/lab/sp485_lab/README.md`。
- `fs_format`／換 project 會清走 `/data/config` → 角色要重設。

## 5. 測試

```bash
# Master 自己
python3 tools/nc4.py --port <MASTER_PORT> --addr 0x0001 status sys

# 經 Master 打 Slave（ADDR = Slave 的 cID）
python3 tools/nc4.py --port <MASTER_PORT> --addr 0x0011 status sys

# 看兩條線的計數（frames／drops／err）
python3 tools/nc4.py --port <MASTER_PORT> --addr 0x0001 status net
```

預期：`status net` 見到 `uart0.frames` 上升、`drops=0`；`--addr` 的 `status sys` 回的是 Slave 的 cID／fw。
**查詢一定要帶 `--addr`**：廣播（`0xFFFF`）的查詢類指令係 DROP，唔會回。

## 6. 速度（2026-12-03 同接線實測，MicroPython 側、byte-perfect）

單向 32 KB、逐 byte 校驗（sum 全對，0 掉幀）：

| baud | 實測吞吐 | 說明 |
|---|---|---|
| 115200 | 11.5 KB/s | 保底 |
| 460800 | 46.1 KB/s | |
| 921600 | **92.2 KB/s** | 舊預設（OTA 只有 33 KB/s） |
| 2 Mbps | 198.6 KB/s | |
| 3 Mbps | 299.7 KB/s | |
| 5 Mbps | 498.0 KB/s | 這條短線仍然 byte-perfect |

app 層（每幀切 DE、1 KB 幀）反而受固定開銷限制：115200 → 10.6 KB/s、
921600 → 58 KB/s、3 Mbps → 96 KB/s（每幀約 6 ms：listen-before-talk 3 ms＋settle 1 ms＋尾巴 1–2 ms）。
所以**大幀／連續流**才追得到線速；細幀會被方向切換開銷主導。

## 7. 已知限制

- 不要把 UART 寫進 `ports/hardware/S3/ESP32-S3-SuperMini/wiring.json`：GPIO9/10/11
  同 `ESP32-S3-SuperMini-16lane` 的 dummy I80 lane 撞。
- 同一塊板換 project／`fs_format` 之後，`/data/config` 會重 seed；角色改動要重新上傳。
- 半雙工：同一時間只可以一邊發。Master 轉寄時會排隊等 UART TX 完成（`uart_wait_tx_done`），
  唔會斷幀；但 3 Mbps 下一幀 4 KB 要 ~11 ms、115200 要 ~360 ms，連續大幀會拉高 USB 回覆延遲。

## 8. 上板實測（2026-12-03，C firmware `app=ae40bfce`、fw `5368840`、IDF v6.1.1）

兩塊板都燒同一支 image（esptool `--full`，erase 後寫入），A（cID `0x6410`）USB 接 PC，
B（cID `0x9E9C`）做 Slave；A 出廠配置就是 Master 橋接。

```
A：nc4.py --port A --addr 0x9E9C status sys   ← 經 RS-485 問 B
→ 回 cid 40604（B），20 次連續 20/20
RTT min／median／max = 10.7／13.2／17.1 ms（188 B payload）
status cfg（666 B）經 RS-485 回：24.5 ms → 明確快過 115200（115200 光傳 666 B 就要 58 ms）
```

- 開機 `hwcheck` 證實腳位：`{"pin":10,"owner":"uart","label":"tx"},
  {"pin":11,"owner":"uart","label":"rx"},{"pin":9,"owner":"uart","label":"en"}`。
- `status net`：A `uart0 frames=32 drops=0`、B `uart0 frames=30 drops=0` —— RS-485 兩邊都冇掉幀。
- **`status` 一定要帶 `--addr <cID>`**：廣播（`0xFFFF`）的查詢類指令照 2026-12-01 的
  廣播政策係 **DROP**（唔執行、唔回），所以 `nc4.py status` 唔加 `--addr` 會以為「沒回應」。
- 橋接係「所有 USB 入嘅幀都出 RS-485」（轉寄在 ADDR 過濾之前），所以總線上會見到
  連發給自己的指令；Slave 收到會 drop。如果覺得嘈，把 Slave 的 `usb0`／`uart0`
  route 改做 `[decode0]`（唔轉寄）就只做本地執行。
- 換 project／`fs_format` 之後 `/data/config` 會重新 seed；**seed 只會在檔案不存在時寫**，
  所以由其他 project 轉過來要 `fs_format` 一次，否則仍然係舊 hardware.json（UART 未開）。
- S3 由軟件入 ROM download mode（MicroPython `machine.bootloader()`）之後，USB 仍然
  掛住舊裝置、esptool 連不到 —— **要拔電、按住 BOOT 再插電**（今次實測）。
