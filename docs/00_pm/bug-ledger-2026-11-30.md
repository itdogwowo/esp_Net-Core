# 實驗台 Bug 帳目（2026-11-30：ESP-NOW／AO3400 單線／三機同步）

> 用途：把今次真機測試期間**實際撞到嘅 bug**逐條記錄（症狀 → 根因 → 修法 → 證據 →
> commit → 狀態），同時定下「做實驗嘅規矩」，避免下次再用幾輪去撞同一件事。
> 全部 commit 都係本機，**未 push**。

---

## 1. 一覽（總數）

| 類別 | 數量 | 已修 | 部分修 | 未修 |
|---|---:|---:|---:|---:|
| A. 工具／環境 | 3 | 2 | 1 | 0 |
| B. Firmware（真 bug） | 6 | 6 | 0 | 0 |
| C. 配置／量測方法 | 3 | 3 | 0 | 0 |
| D. 已知限制（未修） | 3 | 0 | 1 | 2 |
| **合計** | **15** | **11** | **2** | **2** |

真 bug 集中在兩類：**① usb/USJ 同 decode 任務的阻塞**、**② ESP-NOW lab 層同
`main.c` 之間嘅 API 契約**。硬件（AO3400）本身冇壞，問題係「第三塊板 UART 停用
→ gate floating → 夾死 bus」。

---

## 2. A. 工具／環境 bug

### A1. Windows 開 COM port 會 reset ESP32-S3（DTR/RTS）
- **症狀**：每次用 Python（pyserial）開 port 問 status，板都 reboot：`rst=11、up_s=0`；
  lab 內連環 reboot 令 boot guard 誤入安全模式，pixel 任務 `started=0`、
  `0xF081 target_us=0`、`0xF079 px=0`（睇落似「燈效死咗」）。
- **根因**：pyserial 開 port 時預設拉 DTR/RTS，S3 的 USB-Serial-JTAG 會解讀成 reset。
- **修法**：`tools/nc4_demux.py` 加 `open_serial()`（`dtr=False; rts=False` 先於 `open()`），
  所有工具（nc4.py／nc4_file.py／ota.py／fps_sync／lab 全部）改用它。
- **證據**：修完之後連續 query 板唔會再 reboot（up_s 正常遞增）。
- **commit**：`e805e15`（同合併模式一齊落）。

### A2. `subprocess` 抓輸出 cp950 UnicodeDecodeError
- **症狀**：lab 工具用 `subprocess.run(capture_output=True)` 抓孩子進程輸出時，
  Windows 預設 cp950 解碼失敗，整個命令 traceback。
- **修法**：所有 `subprocess.run` 加 `encoding="utf-8", errors="replace"`。
- **commit**：`e805e15` 之後嘅 lab 工具版本。

### A3. FILE session 卡住（`err_busy`）
- **症狀**：橋上／低 baud 推檔案失 ACK 之後，裝置仍然「寫入中」，下一次 put 直接
  `FILE_BEGIN 失敗：err_busy`；嚴重時要 reboot 板先清得走。
- **修法**：`tools/ota.py --abort`；新工具 `bridge_push.py` 遇到 `err_busy`／
  `err_not_active` **自動送 REBOOT 清 session 再重試**。
- **狀態**：已修（流程層），commit `1f5652b`。

---

## 3. B. Firmware 真 bug

### B1. Boot guard 誤判 → 安全模式跳過 pixel
- **症狀**：lab 連續 reboot 3 次後，pixel 四任務全部冇起（`0xF081 target_us=0`）。
- **根因**：boot guard 每次開機都 ++，**軟件 reboot 都計**，於是正常測試 = 連環 crash。
- **修法**：`firmware/main/main.c` 只計真正異常 reset（panic／INT_WDT／TASK_WDT／WDT／
  BROWNOUT，用 `esp_reset_reason()`），軟件 reboot 唔再累積；順便 log reset reason。
- **commit**：`b6cb1c2`。

### B2. 低 baud 轉寄大幀 → decode 卡死 → task WDT（rst=6）
- **症狀**：19200 baud 下，master 轉寄 4 KB FILE／OTA 幀，board 會 `rst=6`（task WDT）。
- **根因**：`uart_write_bytes()` 會 block 到整幀入 TX ring；4 KB @19200 ≈ 2 s，
  連續幾幀就把 decode 任務卡死 > 5 s。
- **修法**：`drv_uart` bounded TX——最多等 200 ms（每 2 ms 讓 CPU），仍然塞唔落就
  `return -1`，等 link 計 drop（**明示失敗，唔靜默卡住**）。
- **證據**：真機 19200 flood 20×4,109 B → **冇 WDT／冇 reboot**，`drops +15`；
  921600 同樣測試 → 82,216 B 全送、**drops 0**（經橋 OTA 唔受影響）。
- **commit**：`21d681f`。

### B3. ESP-NOW 回覆風暴（一個 request → 2000 次 esp_now_send）
- **症狀**：slave 收到一個 request，會 call `esp_now_send()` 幾百至 2000 次；
  master rx 爆、queue drop，slave 之後 reboot。
- **根因**：`nc4_send_fn` 契約係 **`esp_err_t`**，lab 卻把「回 bytes」嘅
  `int now_link_write()` 塞畀 parser。`main.c` status 分頁
  `while (serr != ESP_OK && <2s) { vTaskDelay(1); 重試; }` 於是每 1 ms 重試，
  2 秒 ≈ 2000 次。
- **修法**：新增 `now_send_reply()`（`esp_err_t`）畀 parser 用；`now_link_write`
  （int bytes）只留做 `nc4_link_register` 的 link 出口。另加 TX queue＋去重（見 B6）。
- **證據**：單板驗證指令 `0xF02B ESP-NOW INJECT`（把 NC4 幀直接餵入 parser，唔經 air）：
  修之前 1 次 inject → reply **2003**；修之後 1 次 → **1**、10 次 → **10**、dup 0。
- **commit**：`4b5899c`。

### B4. 幽靈 UART bus → decode0 空轉 → task WDT（連 idle 都 reboot）
- **症狀**：新版 ESP-NOW 映像開機後，`rst=6` 隨機 reboot（idle 都會）。
  Backtrace：`decode0 → nc4_bus_task_entry → usb_jtag_read`；task_wdt 顯示 IDLE0 餓死。
- **根因**：為了令 router 接受 `routes[].out="ESPNOW"`，config 放咗一條
  **佔位 link kind=uart**（name=ESPNOW）。main 見到 kind=uart 就起一條真 UART bus
  （tests fallback TX7/RX8）叫 "ESPNOW"；該 bus `bus_has_ready()` 永遠 true，
  decode0 喺 `else if (bus_has_ready()) continue;` 分支無 delay 空轉。
- **修法**：新增真正嘅 link kind **`NC_LINK_ESPNOW`**（config 佔位、main 唔建
  transport／bus）；`schema/state-keys.json` 加 `espnow` 並用 `gen_state_keys.py`
  重新生成 C＋doc（`--check` crc 0x09970283）；configs 佔位 link 改 `kind:"espnow"`。
- **證據**：新映像 `status net` bus 只剩 `usb0`；master **4 分鐘監控 0 次 reboot**、
  uptime 295 s 穩定；router／`0xF02B` 正常。
- **commit**：`61132ba`。

### B5. `0xF02B` inject 由 handler 直接 call parser → decoder lock 遞歸死鎖
- **症狀**：第一次實作 inject 喺 action handler 內 call `nc4_parser_frame()`，
  結果 decode 任務 hang（板仍然 USB 在，但所有 NC4 命令都冇反應）。
- **根因**：handler 已經喺 `parser_dispatch` 內持有 decoder lock；再 call
  `nc4_parser_frame()` → `parser_dispatch` 再 lock → 非遞歸 mutex 死鎖。
- **修法**：inject 改成**放入 RX queue**，由 `now_task` 喺 dispatch 之外解析。
- **證據**：修完 10 次 inject → reply 10、板冇 hang。
- **commit**：`4b5899c`（inject 指令）＋之後嘅 queue 版本。

### B6. ESP-NOW 轉寄唔可靠（broadcast 無 ACK、TX 直接喺 RX task 發射）
- **症狀**：橋上 FILE 間歇 `FILE_CHUNK @224 冇回覆`；slave rx 計數少過 master
  enqueue 數；廣播（0xFFFF）轉寄 slave 經常收唔到。
- **根因**（逐步查出）：
  1. `now_link_write` 喺 RX task（handler 回覆）context 直接 `esp_now_send`，又冇
     檢查回傳值；失敗就靜靜消失。
  2. 全部用 broadcast MAC（無 ACK／retry），容易失幀。
  3. 多 slave 時唔知對方 cid／MAC。
- **修法（已完成部分）**：
  - TX 集中化：`now_txq`＋`now_tx_task`（1 ms pacing），所有發射只得一個出口。
  - 回覆改 **unicast 返最後 sender**；轉寄改 **cid-aware**（單播幀只送 cid 對得上
    嘅 peer；廣播幀逐個 peer unicast；未知 cid fallback broadcast）。
  - **hello 廣播**（`'L','A',cid_lo,cid_hi`，每 1.5 s）令 master 自動學 peer MAC／cid；
    另加指令 **`0xF02F ESP-NOW PEER`**（`[mac:6][cid:u16?]`）手動登記（舊映像用）。
  - 新工具 `bridge_push.py`：chunk 級 ARQ 重傳＋用 error payload 的 `written` 判斷
    「其實已寫入」＋busy 自動 reboot，成功經 ESP-NOW 橋推 config 俾無 USB 嘅 Slave A。
- **證據**：三機 `scan 3/3`；三機同步（ESP-NOW）相位差 **2–6 ms**；橋推 1,882 B／
  1,401 B config 成功。
- **狀態**：**部分修**（FILE 已可靠到可用；**整幀 OTA 的 ARQ 未做**，見 D1）。
- **commit**：`8842ed0`、`204a718`、`1f5652b`。

---

## 4. C. 配置／量測方法 bug（唔係 firmware，但令人查錯方向）

### C1. AO3400 單線：第三塊板 gate floating 夾死 bus
- **症狀**：bus 永遠 0（master IO2 連 internal pull-up 都拉唔高、drive IO1 完全唔動）；
  之前一切單線測試都失敗。
- **根因**：Slave A 當時跑 **ESP-NOW 配置（UART 停用）** → 佢嘅 `IO1`（AO3400 Gate）
  **floating** → FET 導通 → 把整條 bus 拉落 GND（其他板點 drive 都冇用）。
- **修法**：令 A 用 mosfet 單線配置（`TX=IO1、RX=IO2、invert_tx=1、19200`），
  gate idle low → FET off；配置經 **ESP-NOW 橋**推（A 無 USB）＋經橋 reboot。
- **證據**：A gate 拉低之後 master pin2 即刻讀 1、self-echo PASS；三機單線
  `scan 3/3`；單線廣播 MODE_SET 三機同步 **0–4 ms**。
- **commit**：`55e4302`、`1f5652b`。

### C2. `wiremap` 假陰性
- **症狀**：逐支腳驅動／對面板讀，32 支腳全部「冇連接」——以為完全冇線。
- **根因**：同 C1 一樣：gate floating 令 FET 導通，bus 一直係 low；driver 拉 low／high
  都唔會令 reader 腳變。**量測方法被電路狀態污染**。
- **修法（規矩）**：量 AO3400 單線之前，**先令所有板 gate idle low（UART 配置或
  暫時 GPIO output low）**，再量 bus idle 應該係 high；之後先做 wiremap。
- **狀態**：已記錄成規矩（見 §6）。

### C3. `tasks.json` affinity 語意誤解（我寫錯，已更正）
- **症狀**：一度以為 `[0,1]`＝只准 core0，把 render/encode/paint 改咗去 core0。
- **根因**：`nc_cfg_types.h`：`bool aff[2]; // [core0, core1]`；`[0,1]`＝**只准 core1**。
  用家指正後，對 code 核實（`nc_task.c:723–737`），改回原意並更正文件。
- **證據**：真機 `status tasks` 顯示 render/encode/paint `aff:[0,1]`、effect `[1,0]`；
  30 s `0xF081 avg=20000 µs、sd=87、overrun=1`。
- **commit**：`feb76fc`（更正；`8580381` 係錯誤版本，保留歷史）。

---

## 5. D. 已知限制（未修）

### D1. 經橋 OTA 整幀可靠性（ESP-NOW）
- ESP-NOW 單幀 payload 250 B → OTA_WRITE 要用 `--chunk 224`（frame 19+224=243）。
  橋上失幀仍會令單次 OTA 失敗；`bridge_push.py` 的 ARQ 只覆蓋 **FILE**。
- **下一步**：把 ARQ（重送 ×3＋接收端 src+crc 49 ms 去重）加入轉寄層，或 OTA 工具
  支援逐 chunk 重送（裝置 offset 檢查已具備）。

### D2. `0xF081` 經橋讀唔到
- 回覆 JSON > 250 B，超過 ESP-NOW payload → 經橋查 FPS 會失敗。
- **做法**：經橋用 `MODE_GET`（細回覆）比同步相位；FPS 直接插 USB 讀。

### D3. 單線 baud 19200 太慢，經橋 OTA 未實用
- 現時 AO3400＋1k 上拉 @19200 穩定（三機 scan／同步都通）。
- **下一步**：試 115200／460800，確認 bus 上升時間頂得住，再跑單線經橋 OTA。

---

## 6. 做實驗嘅規矩（由上面 bug 歸納）

1. **一切連板工具都用 `open_serial()`**（唔好直接 `serial.Serial(...)`），否則開 port
   就 reset 板，會出現假 crash／安全模式。
2. **低 baud 唔好推大檔／OTA**：19200 只做控制指令；大幀用 921600（或 `--chunk 224`）。
3. **量 AO3400 單線之前**：先確認所有板 gate idle low（FET off）、bus idle = high
   （master IO2 讀 1），否則所有量測（包括 wiremap）都係假陰性。
4. **ESP-NOW lab 改動後**要驗四樣：`0xF02A init=1`、`0xF02B inject` 1:1、`scan` 全 reply、
   `0x1105` router 表。任何 reply 路徑改動都要睇 `reply`／`dup` counters。
5. **橋上可疑遺失**：睇 slave `rx/parse` vs master `ESPNOW link frames`；
   若 master enqueue 有、slave parse 冇 → 轉寄方向（唔係 USB）。
6. **FILE session 卡住**：`tools/ota.py --abort`；再唔得就 reboot 板；
   橋上推檔用 `bridge_push.py`（有 ARQ）。
7. **每次大改動**：device build 一定要過；host tests（`tools/hosttest/run_all.sh`）要跑；
   status.md 記低真機證據＋commit；**push 之前一定要問用家**。
8. **記錄原則**：只寫「真機量到」嘅數字；推測要標明；失敗的嘗試都要記（包括自己引入
   嘅 bug，例如 B5）。

---

## 7. 未跟足嘅規矩（誠實記錄）

- 最後幾輪改 lab firmware（`nc_test_action.c`）只做 device build，**未重跑 host
  `run_all`**（該檔唔喺 host test 覆蓋範圍，但按規矩應該跑一次）。
- `artifacts/` 的 release 映像仍係較舊版本（近期只 flash tests 映像）；最終驗收前要
  rebuild release 並兩塊板重 flash。
- 所有 commit **未 push**；要 push 會先問。
