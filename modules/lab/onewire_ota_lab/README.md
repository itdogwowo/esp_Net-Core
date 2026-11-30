# onewire_ota_lab — 一線半雙工匯流排：Master 橋接 ＋ 按 ADDR 做 Slave OTA

> **狀態**：環境／配置／工具已就緒；**2026-11-30 真機**：合併模式（單線 UART
> IO1/IO2 ＋ 板載 RGB LED GPIO48 同時）在 Master／Slave B 兩塊 SuperMini 上
> **PASS**（四條 pixel 任務、0xF081、I80 1 lane×8-bit×px1、UART link 全部起齊；
> 60 s 基線 missing +0／overrun 0）。三塊板齊線之後照 §5.7／§5.8 跑全鏈路。
> **範圍**：這一包只做「測試台」——配置、角色切換、掃位址、回音量測。
> OTA 本身用 production 工具 `tools/ota.py --addr`（本 lab 只加了 `--addr` 這一格）。

---

## 1. 目的

用家三塊 SuperMini，其中一塊做 Master：

```
        PC（tools/nc4.py／ota.py）
         │ USB（USB-Serial-JTAG，NC4）
         ▼
   ┌──────────┐   IO1 TX ─┐
   │  Master  │   IO2 RX ─┴── 一條線（半雙工）──┬──────────┬──────────┐
   │ cID 0001 │                                │          │          │
   └──────────┘                          ┌─────────┐ ┌─────────┐ ┌─────────┐
                                        │ Slave A │ │ Slave B │ │  預留   │
                                        │  0011   │ │  0012   │ │         │
                                        └─────────┘ └─────────┘ └─────────┘
```

Master 做兩件事（同一條 route，兩件事互不影響）：

1. **轉寄**：`usb0 → [decode0, uart0]` —— 所有由 USB 入的幀原樣送去 UART。
   轉寄發生在 **ADDR 過濾之前**（`nc4.c` 的 `parser_dispatch`），所以 PC 送
   `ADDR=0x0011` 的幀，Master 會照樣轉出去。
2. **自己解碼**：同一條 route 的第一格 `decode0` —— ADDR 係自己（0x0001）或
   廣播的幀，Master 本地執行。

回程：Slave 的 handler 回覆經「收到幀的那條 bus 的 send」＝ UART TX 出去；
Master 由 `uart0` 收到，route `uart0 → [decode0, usb0]` 把它轉去 USB，PC 就見到。

> 重點：**ADDR 決定邊塊板執行**，不是靠邊條線。同一條匯流排可以掛很多塊。

---

## 2. 為什麼用 runtime 配置（唔另外 build 一個 project）

三塊板跑**同一個 image**（`ESP32-S3-SuperMini.bin`），角色只用 `/data/config/` 分：

| 檔 | 內容 | 什麼時候生效 |
|---|---|---|
| `hardware.json` | UART0：TX=IO1、RX=IO2、921600、16 KB ring | reboot |
| `system.json` | `cID`、`links[]`、`routes[]` | reboot |

- 配置層規矩：`ports/project/.../data/config/*.json` 只是出廠預置；`/data` 上的
  live 檔永遠最高優先（只建立、不覆蓋）。本 lab 用 `nc4_file.py put` 直接寫 live 檔。
  ⚠ **FILE API 的路徑是 store-relative**：要寫 `/data/config/system.json` 就上傳去
  `/config/system.json`。寫成 `/data/config/system.json` 會落到
  `/data/data/config/system.json`（上傳／FILE_QUERY 都成功，但開機 cfg 仍然讀舊檔；
  2026-11-30 真機踩過）。
- 好處：同一支 firmware 可以互換角色；改 baud／位址不用重 build，也不會污染
  `ports/`（`board.py check`／`sync_* --check` 的閘門不用動）。
- 代價：換板／`fs_format` 之後要重新上傳角色配置（見 §5.1）。

---

## 3. 位址與配置

| 角色 | cID | usb0 route | uart0 route | echo | 檔案 |
|---|---|---|---|---|---|
| Master | `0x0001` | `[decode0, uart0]` | `[decode0, usb0]` | **1** | `config/master.json` |
| Slave A | `0x0011` | `[decode0]` | `[decode0]` | 0 | `config/slave-a.json` |
| Slave B | `0x0012` | `[decode0]` | `[decode0]` | 0 | `config/slave-b.json` |

`hardware-uart.json`（三塊一樣）：

```json
"UART": {"enable": 1, "list": [{
  "id": 0, "baudrate": 921600, "rxbuf": 16384, "txbuf": 16384,
  "GPIO": {"tx": 1, "rx": 2, "en": -1}}]}
```

- **`rx.region = 4224`**：要收得落一整幀 OTA WRITE（`9 + 4 + 4096 + 4 = 4113` B）。
  用預設 1,024 會令 4 KB 幀永遠重同步失敗 —— 第一個要記住的坑。
- **`echo: 1`**：一線半雙工，Master 會由自己的 RX 聽到自己剛送出的幀。開了之後
  `nc4_link` 會認出（指紋 = 長度＋CRC 欄）並整幀丟棄：唔會重複執行、唔會把
  請求 echo 返主機。`status net` 的 `links.echo_drop` 就是丟了幾幀。
- **`en: -1`**：如果之後換 RS485 收發器（MAX485 等），把 `en` 改成 DE 腳；
  driver 會拉高 DE → 送 → 等 TX 排空 → 放低（`nc_uart_drv.c`）。

### 3.1 硬件假設（上板前先確認）

| 假設 | 如果唔係 |
|---|---|
| 兩塊板的 TX／RX 都接同一條線，任一時間只有一個講 | 要加 direction control（`en`）或改成兩線全雙工 |
| Master 的 RX 聽得到自己的 TX（半雙工天線） | 冇回音 → `echo:1` 無害（只是不會有 `echo_drop`） |
| 3.3 V TTL 電平、共地 | 電平唔對會亂碼；長線要加收發器／終端 |
| Slave 由 3V3 供電（USB 只作燒錄） | 用 USB 供電亦可，但不要同時插兩台電腦 |

**未確認的一點**：如果硬件是「TX 直drive 同一條線」而 RX 又永遠接著，
TX 空閒時會把線拉高（UART idle high），Slave 一樣拉高 → 不會撞，但 Master
講話時 Slave 的 TX 必須放開（高阻抗）。如果用的是單線半雙工模組／二極管＋上拉，
就冇問題。這點在第一次接線時用 `owlab.py echo` 驗（見 §5.3）。

---

## 4. 檔案

| 檔案 | 作用 |
|---|---|
| `config/hardware-uart.json` | UART0 腳位／baud／ring |
| `config/hardware-uart-i80-48.json` | 上面＋I80 直驅 **1 條 data = GPIO48**（板載 RGB LED），令 UART 同 LED 可以同時 |
| `config/hardware-uart-i80-48-loopback.json` | 同上但 `loopback=1`：冇 Slave 時自測 RX／parser／轉寄／回音抑制 |
| `config/driver-led48.json` | `/config/driver.json`：`LED_WS2812` 1 條線 × 1 px（板載單顆 RGB） |
| `config/master.json`、`slave-a.json`、`slave-b.json` | system 層（cID／links／routes） |
| `owlab.py` | `role`／`scan`／`echo`／`show`／**`ota`**（經橋 OTA＋驗 fw/app）／**`pixel`**（合併模式上配置＋OTA＋驗收）／**`verify`**／**`loopback`**／**`modesync`** |
| `flash3.py` | 三塊板一次過準備（派角色→先配置後 OTA→按 cID 驗證） |
| `flash_raw.py` | **非 NC4** 板：全清重燒 bridge 映像＋派角色（erase→flash→配置→驗 cID） |

---

## 5. 步驟

### 5.1 燒 image（第一次；之後用 OTA）

```bash
# 環境（macOS）
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-SuperMini
# → artifacts/ESP32-S3-SuperMini.bin

# 三塊板都推同一個 image（直接插 USB）
python3 tools/ota.py --port /dev/cu.usbmodemXXXX artifacts/ESP32-S3-SuperMini.bin
```

第一次可以由空白板／Arduino 板轉過來就要 download mode（BOOT＋插電），
見 `AGENTS.md` §8.2；之後一律 OTA，唔使按 BOOT。

### 5.2 上角色配置

> port 名用 `python3 make.py ports` 查（每次插拔可能改號）；下面的 `usbmodemM` 等
> 只是佔位。

```bash
# Master
python3 modules/lab/onewire_ota_lab/owlab.py role \
    --port /dev/cu.usbmodemM --role master

# Slave A / B（各自插 USB）
python3 modules/lab/onewire_ota_lab/owlab.py role \
    --port /dev/cu.usbmodemA --role slave-a
python3 modules/lab/onewire_ota_lab/owlab.py role \
    --port /dev/cu.usbmodemB --role slave-b
```

`role` 會：上傳 `hardware.json` → 上傳 `system.json` → reboot → 用新 cID 等 20 s
確認起身（印 `cid/fw/app/rst`）。**次序是有意的**：hardware 先、system 後；
UART 起唔到都仲有 USB 可以救。

> ⚠ 改完 `system.json` 之後 USB 一定仲要有一條 `usb0` route，否則 reboot 後
> 冇 USB 通道，只可以入 download mode。三份 config 都已經有。

### 5.3 驗匯流排

把 Slave 的 USB 拔掉（只用 3V3 供電），只留 Master USB：

```bash
# 1) 掃位址（Master 自己 + 兩塊 Slave）
python3 modules/lab/onewire_ota_lab/owlab.py scan --port /dev/cu.usbmodemM
#   0x0001  … cid=0x0001 fw=… app=… rst=… up=…s
#   0x0011  … cid=0x0011 …
#   0x0012  … cid=0x0012 …

# 2) 回音（Master 聽唔聽到自己）
python3 modules/lab/onewire_ota_lab/owlab.py echo --port /dev/cu.usbmodemM
#   echo_drop 之前 = 0 → 之後 = 1 → 結論：這條線會 echo（已抑制）

# 3) 出口統計（frames／drops／echo_drop）
python3 modules/lab/onewire_ota_lab/owlab.py show --port /dev/cu.usbmodemM
```

如果 scan 冇回覆：

| 現象 | 先查 |
|---|---|
| 連 0x0001 都冇 | Master 自己 USB／cID；`status sys` 直插 Master |
| 0x0001 有、slave 冇 | Slave 有冇電？IO1/IO2 有冇對調？baud 一樣？`hardware.json` 上到未？ |
| 時得時唔得 | 線太長／冇共地／TX 搶線；降到 115200 再試（`role --baud 115200`） |

### 5.3b 未有 Slave 時：內部 loopback 自測 RX／回音

冇 Slave 都可以驗 bridge 的 RX 路徑同回音抑制（UART TX 內部回 RX）：

```bash
# 1) 上 loopback 配置（loopback=1）＋reboot
python3 tools/nc4_file.py --port <master> put \
    modules/lab/onewire_ota_lab/config/hardware-uart-loopback.json /config/hardware.json
python3 tools/nc4.py --port <master> reboot

# 2) 送一個自己位址的 status：正常只會回 1 個（echo 被抑制）
python3 tools/nc4.py --port <master> --addr 0x0001 status sys

# 3) 睇 RX／回音計數
python3 tools/nc4.py --port <master> status net   # uart0 bus max_ok/max_dlen、links.echo_drop

# 4) 測完還原（loopback=0）＋reboot
python3 tools/nc4_file.py --port <master> put \
    modules/lab/onewire_ota_lab/config/hardware-uart.json /config/hardware.json
python3 tools/nc4.py --port <master> reboot
```

2026-11-30 真機：42 B payload 收到 `max_ok=42`、`echo_drop=4`、自己 status 只回 1 個；
還原後 `uart bus frames=0`。詳細數字見 status §7.478。

---

### 5.3c 長時間浸泡（`soak.py`，唔需要 Slave）

```bash
python3 modules/lab/onewire_ota_lab/soak.py --port <master> --minutes 30
```

每 10 s 送 8 個 4,113 B（＝OTA WRITE）幀去死位址，之後讀 `status sys/net`；
記錄 up_s／reboot、uart link drops、USB/UART CRC、echo_drop、heap。
2026-11-30 真機 30 分鐘：1,440 幀（5.65 MB）、0 drop／0 CRC／0 reboot、heap 平。

---

### 5.4 經 Master 做 Slave OTA

```bash
# 推去 Slave A（cID 0x0011）；Master 只做轉寄
python3 tools/ota.py --port /dev/cu.usbmodemM --addr 0x0011 \
    artifacts/ESP32-S3-SuperMini.bin

# 或者用 owlab 的薄包裝：自動 OTA → 失敗 abort → 重啟後驗 fw/app
python3 modules/lab/onewire_ota_lab/owlab.py ota --port /dev/cu.usbmodemM \
    --addr 0x0011 --image artifacts/ESP32-S3-SuperMini.bin
```

預期：`caps` 回 `max_chunk=4096` → `BEGIN` 抹分區（幾秒）→ `WRITE` →
`END` 驗 SHA → `APPLY` → Slave 重啟。

> **吞吐未量**（冇板）。理論上限＝baud/10：921600 → **92 KB/s**；停等（window=1）
> 加每 chunk 一來一回，實測應該低一些。1.2 MB image 粗算 15–20 s，第一次跑要記
> 實際 KB/s（`WRITE ok（… s，… KB/s）`）。

驗證：

```bash
python3 modules/lab/onewire_ota_lab/owlab.py scan --port /dev/cu.usbmodemM
#  0x0011 的 app hash 要變、up_s 重新計
```

### 5.5 三塊板一次過準備（`flash3.py`）

```bash
# 三塊板插 USB（可同一 hub）；先乾跑看計劃（唔會改任何東西）
python3 modules/lab/onewire_ota_lab/flash3.py

# 真的做：派角色 → 上配置 → OTA → 按 cID 驗證
python3 modules/lab/onewire_ota_lab/flash3.py --go
```

- 派角色：**已經 cID=0x0001 的板 = Master**（用家講現在接着那塊是 Master）；
  其餘兩塊按 port 名 → `slave-a`（0x0011）／`slave-b`（0x0012）。也可以用
  `--master PORT`／`--slave-a PORT`／`--slave-b PORT` 明確指定。
- 每塊板的次序是 **先上角色配置、後 OTA**：配置寫入 FAT，OTA 的 APPLY reboot
  之後即刻生效；咁就唔需要在 OTA 後再搵返可能改名的 port。
- 未回答 NC4 的板（空白／Arduino）會標「冇 NC4 回應」：要 download mode
  （拔 USB → 按住 BOOT → 插 USB 2–3 s → 放開），再
  `make.py flash ESP32-S3-SuperMini --project … --port <ROM port> --full`。
- `--skip-ota` 只上配置；`--force-ota` 連 fw 一樣都照推。

---

## 5.6 可用指令（mp_Net-Core 的 schema；**唔另開新指令**）

用家 2026-11-30 指定：指令表以 `mp_Net-Core/slave/schema/*.json` 為準，尽量不加新
指令；三機同步「設置模式」就夠。本 firmware 用到／實作了的既有指令：

| 指令 | ID | 用途 | 在哪個映像 |
|---|---|---|---|
| STATUS_GET／RSP | 0x1101／0x1102 | 板上狀態（cid／fw／net／tasks…） | 全部 |
| REBOOT | 0x100F | 重啟（delay_ms u32） | 全部 |
| SET_MASTER | 0x1016 | 設定回覆位址（master_cid u16） | 全部 |
| OTA_BEGIN…APPLY | 0x2201–0x2220 | OTA（`tools/ota.py --addr`） | 全部 |
| MODE_LIST_QUERY | 0x3101 → 0x3102 | 模式清單（type,count,entries u16 LE） | **pixel 映像** |
| MODE_GET | 0x3103 → 0x3104 | 目前模式／elapsed／running | **pixel 映像** |
| MODE_SET | 0x3105 | 設定模式＋`start_delay_ms`（同步起播）＋brightness | **pixel 映像** |
| MODE_STOP | 0x3106 | 停模式（下一個幀邊界轉黑） | **pixel 映像** |
| RENDER_STATS | 0xF081 → 0xF082 | 逐幀間隔／overrun／starved（量測） | **pixel 映像** |

- `MODE_SET` **冇 ACK**（mp 語義）；要確認就發 `0x3103`，睇 `running=1`。
- `mode_type`：0=全部、1=LED（我們只有 LED）；`mode_id` 係 `modes/*.json` 的 id。
- `brightness`：255 = 不改；其他值 **明確 log 未支援**（show 走 12-bit 零拷貝，
  冇 per-pixel 亮度乘），唔會靜靜當冇事。
- 兩個映像：**bridge**（plain `ESP32-S3-SuperMini`，冇 pixel，做 UART／OTA 測試）／
  **pixel**（`ESP32-S3-SuperMini-16lane`，有 MODE_*／0xF081，做 FPS／同步測試）。
  換測試用 OTA 換 image；MODE_* 只在 pixel 映像存在。

---

## 5.7 三塊板當日流程（checklist）

```bash
# 0) 硬件：三塊 USB；IO1(TX)/IO2(RX) 同一條線＋共地；Master = 之前 …59:60
ls /dev/cu.usbmodem*                     # 應該三個

# 1) 派角色＋先配置後 OTA＋按 cID 驗證（Master 0x0001／A 0x0011／B 0x0012）
python3 modules/lab/onewire_ota_lab/flash3.py          # 先乾跑
python3 modules/lab/onewire_ota_lab/flash3.py --go

# 2) 三塊都應答？
python3 modules/lab/onewire_ota_lab/owlab.py scan --port <master>
python3 modules/lab/onewire_ota_lab/owlab.py echo --port <master>

# 3) 真 Slave 經橋 OTA（window=1；記 KB/s）
python3 modules/lab/onewire_ota_lab/owlab.py ota --port <master> \
    --addr 0x0011 --image artifacts/ESP32-S3-SuperMini.bin

# 4) 兩個 Slave 同時回覆（半雙工碰撞，預期會撞／要協調）
python3 tools/nc4.py --port <master> --addr 0xFFFF status sys   # 觀察

# 5) 轉 pixel（三塊各自做）＋同一個 start_delay
python3 modules/lab/fps_sync_lab/switch_image.py --port <p1> --to pixel
python3 modules/lab/fps_sync_lab/switch_image.py --port <p2> --to pixel
python3 modules/lab/fps_sync_lab/switch_image.py --port <p3> --to pixel
python3 modules/lab/fps_sync_lab/fps_sync.py --dev <p1> --dev <p2> --dev <p3> \
    --mode 2 --delay 1000 --seconds 3600 --interval 60 --csv /tmp/fps3.csv

# 6) 摘要
python3 modules/lab/fps_sync_lab/summarize.py --csv /tmp/fps3.csv --title "3 板 1 h"
```

注意：**舊做法** pixel 映像冇 UART0（I80 D0/D1 = GPIO1/2 撞腳），第 5 步之後要各自
插 USB、bridge／pixel 分兩輪做。**2026-11-30 起用 §5.8 的合併模式可以同時做**（I80
只留 GPIO48 一支 data 腳）。

## 5.8 合併模式：單線 UART ＋ 板載 RGB LED（GPIO48）同一時間（真機 PASS）

**為什麼**：用家接線係 tx=IO1／rx=IO2／RGB LED=IO48，而且要求「一個 Master 控制兩個
Slave，三塊都要跑 LED 燈效驗同步」——即係 bridge 轉寄同 pixel 燈效要**同時**存在。
原本 16lane 映像的 I80 D0/D1（GPIO1/2）同 UART0 TX/RX 撞腳，所以把 I80 收窄到只剩
板載 LED 那一支：

| 層 | 檔案 | 內容 |
|---|---|---|
| hardware | `/config/hardware.json` ← `config/hardware-uart-i80-48.json` | UART0 TX=1 RX=2 921600、I80 `data=[48]`（1 支有效 → 8-bit bus、wr/dc/cs=-1） |
| device | `/config/driver.json` ← `config/driver-led48.json` | `LED_WS2812` 1 條線 × 1 px（板載單顆 RGB） |
| 角色 | `/config/system.json` ← `master.json`／`slave-a/b.json` | cID、links（uart0 echo）、routes |
| 任務 | `/config/tasks.json` ← 16lane project | 四層四任務（render／pixel_encode／pixel_paint／pixel_effect） |
| 映像 | `artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane.bin` | NC4＋pixel＋MODE_*／0xF081，**三塊板同一支** |

render 會優先讀 runtime 的 `/data/config/driver.json`，唔再讀 build-time 的 16 lane ×
600 px；開機 log 會印 `drv_i80: I80 直驅就緒：1 lane、8-bit、…一筆 272 B、3 槽`。

### 上配置（每塊板各自插 USB 一次；之後可以只 3V3 供電）

```bash
# Master 自己插 USB：FILE／OTA 都要 **單播**（--addr 0x0001）。廣播幀會被 Master 轉寄，
# 再由匯流排上所有板一齊執行 FILE／OTA（2026-11-30 實測過：broadcast 會 double-execute）。
python3 modules/lab/onewire_ota_lab/owlab.py pixel --port COM15 --role master --addr 0x0001

# Slave A／B 各自插 USB（slave 的 usb0 唔轉寄，broadcast 只會打到自己）
python3 modules/lab/onewire_ota_lab/owlab.py pixel --port COM17 --role slave-b
```

`pixel` 會：上合併 hardware → driver → 角色 system → 16lane tasks → `/pixel` 六個資產
→ OTA 16lane 映像 → reboot → 驗收（cID／UART link／四條 pixel 任務／0xF081／I80 lane）。
之後用 `owlab.py verify --port <port> --addr 0x00xx` 可以重驗。

### 2026-11-30 真機結果（兩塊 SuperMini，合併模式）

| 板 | poll port | cID | fw／app | UART links | pixel 任務 | 0xF079 |
|---|---|---|---|---|---|---|
| Master（MAC …59:60） | COM15 | 0x0001 | ae32f902／7b410129 | uart0 **echo=1**＋usb0 | 四條 lv4／st1／loop1 | px=1、i80 1lane/8bit/px1、fail=0 |
| Slave B（MAC …2C:30） | COM17 | 0x0012 | ae32f902／7b410129 | uart0 echo=0＋usb0 | 四條 lv4／st1／loop1 | 同上 |

- 60 s 基線（Master，UART 已開、線上空閒）：`n=2500 frames=2500 missing=+0、
  avg=20000 µs、sd=16、overrun/starved/late/bad=0、ring drops=0`。
- 合併模式**唔會**令 pixel 掉幀：UART 只係另一條 link，idle 時零成本。

### 接線自檢（單線一定會聽到自己）

單線半雙工的物理意義：**每塊板的 IO1（TX）同 IO2（RX）都並埋同一條線**，任何一塊
講嘢時其他塊（包括自己）都聽到。所以接線正確時，Master 送一個幀會喺自己的 RX 見到
回音（`links.echo_drop` 會加）。

```bash
python3 modules/lab/onewire_ota_lab/owlab.py echo --port COM15
# 正常（線通）：
#   TX：link.uart0 frames +2、bytes +36
#   RX：uart0 bus copied +… B、max_ok +…；echo_drop +2
#   → 結論：這條線會 echo（回音抑制生效）
# 線唔通（2026-11-30 實測）：
#   TX：link.uart0 frames +2、bytes +36
#   RX：uart0 bus copied +0 B、max_ok +0；echo_drop +0
#   → 結論：RX 完全冇字 → IO2 冇並埋同一條 net／線未接實／對面冇電
```

判讀：**TX 有加**（`link.uart0` frames／bytes）＝firmware 同 UART 腳有出；
**RX 冇加**（`uart0 bus copied`／`max_ok` 不變）＝問題在線，唔在程式。
最直接的單板測試：用一條杜邦線把 **Master 自己的 IO1 短去 IO2**，再跑一次 `echo`
—— 見到 `echo_drop +2` 就證明 pin／驅動正常，剩返係多板並聯那段線。

### 一條命令跑完全套驗收（`full`）

```bash
python3 modules/lab/onewire_ota_lab/owlab.py full --port COM15 \
    --addrs 0001,0011,0012 --image artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane.bin
# 步驟：Master 合併模式 → scan → 回音／接線 → 經橋 OTA 去每塊 Slave → 廣播 MODE_SET＋相位
# --skip-ota / --mode / --delay / --chunk 可調
```

2026-11-30 master-only 試跑：`Master 合併模式 PASS、scan 1/3 FAIL、回音 FAIL（RX 0 字）、
廣播 FAIL（冇 Slave）`——即係工具會逐項講清楚邊一步未通。

### 遠端接線診斷（`wirediag`，要 tests 映像）

如果 `echo` 已經顯示 **RX 完全冇字**，想確認「線究竟插喺邊支腳」，可以用 tests 映像
的 GPIO 指令（`0xF025` CFG／`0xF027` GET）遠端量：

```bash
# 1) 建 tests 映像（多 0xF0xx 指令），上 master（單播）
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-SuperMini \
    --project ESP32-S3-SuperMini-16lane --tests
python3 modules/lab/onewire_ota_lab/owlab.py pixel --port COM15 --role master \
    --addr 0x0001

# 2) 診斷：逐支安全腳改 input＋pull-down，讀返電平
python3 modules/lab/onewire_ota_lab/owlab.py wirediag --port COM15
#   ② 讀到高電平的腳 = 接住「被其它板 idle TX 拉高」的匯流排
#   ③ pull-up 仍讀 0 的腳 = 被拉低／short GND
#   最後自動 reboot 還原 UART 腳位
```

- 原理：另外兩塊板通電後，UART TX idle 是 push-pull **high**，會把匯流排拉高；把
  master 的腳改成 input＋pull-down 再讀，讀到 1 就代表真有接上那條線。逐支掃描
  可以證實 IO1／IO2 有沒有接上，甚至找出「其實插咗喺其它腳」。
- ⚠ 診斷會改 GPIO 的 IO MUX（UART 會暫時斷），所以 `wirediag` 最後會自動 reboot；
  `--no-reboot` 只 suggestion 用。
- 掃描清單刻意避開 26–37（flash／PSRAM）、19/20（USB）、43/44（console）、
  0/3/45/46（strapping）、48（板載 LED）——錯腳位會 crash 或者整死 USB。

### 單線半雙工的外部電路（必要）＋ **IO2 唔可以用**

2026-11-30 用 tests 映像（0xF025–0xF027 GPIO 指令）遠端量過，兩塊板結果一樣：

| 量測 | 結果 | 意思 |
|---|---|---|
| IO1 pull-down / pull-up | 0 / 1 | 乾淨、浮空正常（TX 用 OK） |
| **IO2** pull-down / pull-up | 0 / **0** | 板上有 onboard LED／負載接到 GND，內部 pull-up 都拉唔高 → **UART RX 唔可以 idle high** |
| IO4–IO8、IO15–IO18、IO21、IO38–IO47 | 0 / 1 | 乾淨，可做 RX |
| `wiremap.py`（master↔slave 逐腳驅動＋讀） | **冇任何一對 GPIO 跟住變** | 兩塊板之間冇 GPIO 真係接埋（線未接／插錯位／接咗電源腳） |

**為什麼唔可以純粹 TX/RX 直接並聯**：UART idle 是 push-pull **high**；一塊板講嘢時其他
板的 TX 仍然 push high，會同講嘢那塊打架（線停喺 ~1.6 V，接收端讀唔準）。所以單線
一定要「唔講嘢時放開條線」的外部電路；而 **IO2 自己有負載**，即使加 pull-up 都上唔到
idle high，所以 RX 一定要換腳。

**三個可行方案（揀一個）**

| 方案 | 外部零件 | Firmware | 備註 |
|---|---|---|---|
| A. 二極管 OR ＋ pull-up | 每塊板 1 粒 1N4148／BAT85；匯流排 1 粒 1k–2.2kΩ 上拉去 3V3 | 唔使改 | TX → 二極管陽極、陰極 → bus；RX 直接接 bus |
| **B. Open-drain TX（真·單線）（已實作）** | **匯流排 1 粒 1k–2.2kΩ pull-up** | `GPIO.tx == GPIO.rx`＋`open_drain:1` | 每塊板只接**一支腳**去匯流排；最省零件 |
| C. RS485 收發器（MAX485 等） | 每塊板 1 個 module（A/B 兩線） | 已有 `UART.en`（DE）支援 | 唔算「單線」，但距離最遠最穩 |

**雙腳版（方案 A 之二極管 OR／或兩支腳外部並埋）**：TX 保持 **IO1**、RX 改 **IO4**
（`config/hardware-uart-i80-48-rx4.json`；`owlab.py pixel … --hw <file>` 可直接用）。
速度：二極管＋pull-up 的單線 TTL，921600 有機會 rise time 唔夠；先試 460800／230400。

### 用家的 AO3400 MOSFET 單線（`invert_tx=1`）—— 2026-11-30 用家講清

用家實際硬件（`s = gnd` 讀成 S=GND）：

```
每塊板：IO1 ── G(gate)  AO3400  D(drain) ── IO2（RX）──┐
                S(source) ── GND                       ├── 同一條 bus（所有板並埋）
                                                       └── 1 kΩ 上拉去 3V3
```

- N-MOSFET 會把 TX **反相**：TX idle 要 **LOW** → FET off → bus 由 1k 拉高（idle HIGH）；
  送 bit 時反相驅動 FET → bus 上就是**標準 UART**（start bit low、bit1 high）。
- 所以 firmware：**`invert_tx=1`、`invert_rx=0`、`open_drain=0`**（TX 推 gate，唔係直接
  drive bus）。master 的 `links[].uart0.echo=1` 照舊有效（自己的 TX 經 bus 回到 RX）。
- config：`config/hardware-uart-i80-48-mosfet.json`（TX=IO1、RX=IO2、921600）。
  如果 IO2 的 onboard LED 負載令 bus idle 上唔到 high（§上面量到 IO2 有負載），
  用 `config/hardware-uart-i80-48-mosfet-rx4.json`（RX 改 IO4）。
- 速度：1 kΩ＋AO3400 短線可 921600；唔穩先降 460800／230400。

### 真·單線模式（open-drain，TX=RX 同一支腳）—— 已實作

```jsonc
// /config/hardware.json 的 UART 段（3 塊板同一份）
"UART": {"enable": 1, "list": [{
  "id": 0, "baudrate": 921600, "rxbuf": 16384, "txbuf": 16384,
  "GPIO": {"tx": 1, "rx": 1, "en": -1},   // ← 同一支腳 = 一條線
  "open_drain": 1                          // ← 只拉低，idle 靠 pull-up
}]}
```

- 接法：所有板的 **IO1（或任何乾淨 GPIO）並埋同一條線**，加 **一粒 1–2.2 kΩ
  pull-up 去 3V3**（冇電阻時，internal ~45 kΩ 只夠 19200／115200 低 baud 測試）。
- 為什麼得：`open_drain` 令 TX 只「拉低」，放開時由 pull-up 拉高 → 唔會同其它板
  push-high 打架；`tx == rx` 時 IDF 用 GPIO matrix 同時 route 同一支腳的 TX 出／RX 入，
  所以板自己會聽到自己的 TX（echo），master 角色照舊要 `links[].uart0.echo=1`。
- 已備 config：`config/hardware-uart-i80-48-1wire.json`（115200 版，內建 pull-up 測試用；
  上外部電阻之後改 `baudrate` 做 921600 再上）。
- 自測（**唔需要接線**）：上好 1wire 配置＋reboot 之後跑
  `owlab.py echo --port COM15` → 因為 TX/RX 同一支腳，應該即刻見到 `echo_drop` 上升
  （證明 open-drain／同腳路由／回音抑制全部 work）。
  **2026-11-30 真機**：19200 → `RX copied +36 B、max_ok +5、crc_err 0、echo_drop +2` PASS；
  115200 → 只收到 19 B、`max_ok +0`（internal 45 kΩ rise time 唔夠，要外接 pull-up）。
- **三塊板接法**：每塊板只需要 **IO1（header pin 6）** 一條線並埋同一條匯流排；
  GND 一定要共地（Slave 由 Master 5V/GND 借電就已經共地）。
  冇外接電阻先跑 19200；加一粒 1–2.2 kΩ 由匯流排去 3V3 就可以上 921600。
- ⚠ **經橋 OTA 唔好喺低 baud 做**：Master 會將所有 USB 入嘅幀（**包括 OTA 的 4 KB
  WRITE**）轉寄去 UART；19200 排空 4 KB 要 ~2 s，會塞爆 16 KB TX ring 兼卡住 decode，
  實測 WRITE 喺 ~40 KB 就 timeout。要經橋 OTA 就先上 921600（外接 pull-up），
  或者臨時拆走 usb0→uart0 的 forward。

### 冇 Slave 時：loopback 自測（RX／parser／轉寄／回音抑制，combined）

```bash
python3 modules/lab/onewire_ota_lab/owlab.py loopback --port COM15 --addr 0x0001
```

真機（Master、pixel 同時跑）：自己位址 STATUS_GET **只回 1 次**、uart0 bus
`max_ok=5`、`echo_drop=2`、pixel `n=79／fail=0`；還原 loopback=0 之後
`uart0 frames=0、echo_drop=0`。

### 三塊板同步起播／相位比較

```bash
python3 modules/lab/onewire_ota_lab/owlab.py modesync --port COM15 --mode 2 --delay 1000 \
    --addrs 0001,0011,0012 --samples 3 --interval 2
```

廣播 `MODE_SET`（同一個 `start_delay_ms`）→ 逐板 `MODE_GET` 比 `elapsed`：第一輪差
＝起播對齊差；之後的增長差＝各板晶振 ppm（物理限制見 `fps_sync_lab/README.md` §5.1）。

### ⚠ Windows：開 COM port 會 reset 板子（已修，2026-11-30）

pyserial 喺 Windows 開 port 預設拉高 DTR／RTS，ESP32-S3 的 USB-Serial-JTAG 當成 reset
序列 → **每開一次 port 板子就重啟**（`rst=11`、`up_s` 歸零）。更麻煩的是它會餵大
boot-loop guard（連續 3 次 20 s 內死 → **安全模式跳過 pixel／render，等 OTA**）；
症狀係「四條 pixel 任務 `level=4` 但 `started=0`、`0xF081 target_us=0`、`0xF079 px=0`」。
2026-11-30 實測喺 config／OTA 一輪多次連線後累積到 **28 次假早崩**。

修法：`tools/nc4_demux.py` 新增 `open_serial()`（先 `dtr=False; rts=False` 再 `open()`），
`nc4.py`／`nc4_file.py`／`ota.py`／`owlab.py`／`fps_sync.py` 全部改用它。修完 `up_s`
唔會再無故歸零；安全模式自己喺開機 20 s 後清 guard，reboot 一次就返正常。

## 6. 驗收標準（第一次跑要逐項填）

- [ ] 三塊板都上到角色配置，`role` 印得出 `cid`／`fw`／`app`。
- [ ] `scan` 3/3 有回覆，cid 與配置一致。
- [ ] `echo` 顯示 `echo_drop +1`（或明確證明硬件有方向控制、冇回音）。
- [ ] `ota.py --addr 0x0011` 完成，Slave A 的 `app` hash 變、`fw` 與 image 一致。
- [ ] 同一支 image 再推一次（idempotent）仍然 OK。
- [ ] Master 自己 `status sys` 只回一次（唔會被 echo 觸發第二次）。
- [ ] 記錄：image sha256、`idf=`、三塊板 MAC、baud、實際 KB/s、`echo_drop`。

量測記錄貼在 `docs/00_pm/status.md`（新 §7.x），唔好只留在對話。

---

## 7. 已知限制／下一步

- **半雙工沒有仲裁**：兩個 Slave 同時回覆會撞。目前測試一次只問一塊板。
- **回覆 ADDR = `master_cid`**（NVS，預設 `0xFFFF` 廣播）。所以多塊 Slave 同時
  回覆時，PC 只能靠內容（`status sys` 的 `cid`）分辨。要嚴格分源，先對每塊
  Slave 送 `0x1016 SET_MASTER` 設成 Master 的 cid，或等協議加 source 欄位。
- **OTA 期間別斷電**：rollback 未開（`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` 冇開），
  推壞 image 要 BOOT 重燒。
- **`echo` 只抑制「經 nc4_link_send 送出的幀」**：handler 的回覆不經這張表。
  如果將來 Slave 也要 route `uart0 → usb0`，它的回覆回音會再進來一次（廣播 addr
  → 冇 handler，無害，但會多一次 parse）。
- 下一步（有硬件之後）：量 921600／460800／115200 的實際 OTA 吞吐；
  量兩塊 Slave 的同時回覆碰撞率；加 `SET_MASTER` 讓回覆帶 Master cid。
