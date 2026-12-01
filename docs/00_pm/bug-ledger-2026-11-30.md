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
- **第一次修法（事後檢討：唔理想）**：`21d681f` 曾加「最多等 200 ms」的 bounded TX。
  用家指出 **唔應該用時間常數遮問題**（原始設計係「有嘢入就 copy、塞唔落就明示失敗」）。
- **最終修法（2026-11-30，依 `tx-path-design §9.2`）**：`nc_uart_drv_write()` 先查
  `uart_get_tx_buffer_free_size()`：環夠位 → 一次 copy 入 ring 即刻返回（µs）；
  **唔夠位 → 立即 `return -1`**，由 `nc4_link` 計 drops。**零時間常數、零 `vTaskDelay`**。
  環 16,384 B（`hardware.json` 的 `txbuf`）≥ 4 幀 4 KB，正常操作唔會撞滿。
- **根因補充（用家分析正確）**：WDT 係「對面 UART 未接通 → 主機收唔到回覆 →
  重試灌大幀 → 環滿 → `uart_write_bytes()` 等入環 → decode block >5 s」的
  **測試條件 × transport fallback 行為**組合，唔係 UART 本身慢。
- **證據**：真機 19200 flood 20×4,109 B → **冇 WDT／冇 reboot**，`drops` 有計；
  921600 → 全送、drops 0（經橋 OTA 唔受影響）。
- **commit**：`21d681f`（初版）→ 本輪改成即時 drop（commit 見本文件末）。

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

---

## 附錄：用家四個質疑的詳細回答（2026-11-30）

### A. B2「點解會有這個問題？之前 UART 應該唔係阻塞」

用家直覺正確：**設計上唔應該阻塞**——正確語義係「環有位就 copy 入去（µs），
硬件背景送」。但 `uart_write_bytes()` 有一個 **fallback**：當 TX 環唔夠位放整幀時，
佢會**等**到整幀入環為止（同一個 function 內部）。所以：
1. 正常情況（環 16 KB ≥ 4 幀）→ 寫入係即時，正如用家預期；
2. 但當時單線未接通 → 主機送 FILE 幀 → 對面冇回覆 → 主機重試／繼續送 →
   UART 環塞滿（16 KB / 4 KB = 4 幀）→ 第 5 幀開始 `uart_write_bytes()` 就等；
   19200 下每 4 KB 要 ~2 s，連續幾幀 → decode 卡死 > 5 s → task WDT。
3. 所以根因係「**無回覆重試 × transport 滿時的等待行為**」，唔係 UART 慢，
   亦唔係接線本身；但 driver 唔應該把呢個等待帶入 decode 任務。
最終決定：**滿即丟（return -1）＋ link 計 drops**，冇時間常數。

### B. B3「回覆風暴會唔會係 test log／NC4 指令數據污染？log 會唔會經解碼核心路由出去？」

**唔會。** 兩條路完全分開（原始碼可查）：
- **log 路徑**：`esp_log_set_vprintf(log_hook)` → 每核一個 ring（`nc_log` 模組）→
  專用 `nc_log` task（prio 2，pin 喺 config 指定核，USJ 預設 core0）→
  `s_tx`（`usb_jtag_tx_text` / `cdc_tx_text`）→ **直接寫 USJ／CDC**。
  log **冇經** `nc4_parser`、**冇經** router／link 表、**冇經** decode 任務。
- **NC4 路徑**：parser 只食「由 link 讀入嘅 RX bytes」（`usb_jtag_read`、
  UART read、ESP-NOW recv callback 入 queue）。log 係 TX 方向，從來唔會倒灌 parser。
- **共用點**：log 同 NC4 回覆共用 USJ TX FIFO → 主機側會見到文字行同 NC4 幀交錯；
  主機 parser 靠 `NC` SOF 重新同步（呢個係 host 側復原，唔關裝置事）。
- **風暴證據**：`s_now_reply_calls` 只在 `now_send_reply()`（parser send fn）內 ++；
  log 路徑唔會 call 佢。修前 1 次 inject → reply **2003**；修後 1→1、10→10。
  即係風暴係真嘅 `esp_now_send` 次數，唔係 log／測試數據造成。
- **仍會做的驗證（等板返嚟）**：同一 inject 測試分別喺 log FULL／QUIET 各跑一次，
  reply 計數應同為 1；並 capture USB raw，確認 log 只係文字、host parser 正常 resync。

### C. B4「幽靈 UART bus 詳解；唔好為一次過蒼莽建立修復方法、脫離環境理念」

**環境理念（config 係真相）**：`system.json` 的 `links[]` 用 `name + kind` 宣告線路；
`kind` 話俾 main 知「**呢條線邊個擁有 transport**」：
| kind | 誰建 transport／bus | 例子 |
|---|---|---|
| `usb_jtag` / `cdc` | main 建 USB bus＋link 出口 | `usb0` |
| `uart` | main 建 UART bus＋`nc_uart_drv_send` link 出口 | `uart0` |
| `tcp` / `net` | main（P4＋ETH）建 TCP | `tcp0` |
| `espnow`（新） | **模組自己**（lab `test_action` 開機 `esp_wifi_init`＋`esp_now_init`＋`nc4_link_register("ESPNOW")`＋自建 parser） | `ESPNOW` |

router 只按**名字**查 link 出口，所以 config 想 route 去 ESPNOW，就必須有一個叫
`ESPNOW` 嘅 link 喺 registry——但 main 唔應該因此建 transport。

**出事原因**：config 用咗 `{name:"ESPNOW", kind:"uart", enable:true}` 做佔位。
main ③ 掃 config 揀 `kind==uart` 的 line 做 `s_uart_name` → 揀中「ESPNOW」；
之後 hardware 啟用 UART（tests fallback TX7/RX8）→ main 真係建咗一條
**叫 ESPNOW 的 UART bus**，並將佢加入 decoder topology。後果：
1. bus 永遠 `bus_has_ready()`（有 producer 但冇 data）→ decode0 喺
   `else if (bus_has_ready()) continue;` 分支冇 delay 空轉 → IDLE0 餓死 → task WDT；
2. 概念上多咗一條假線，audit／logs／schema 全部誤導。

**修法（唔係 hack）**：新增真嘅 enum `NC_LINK_ESPNOW`：
- `nc_cfg_types.h` 加 enum；`nc_cfg_load.c` 認 `"espnow"`；`nc_cfg.c` kind_name；
- main 唯一會建 transport 的地方係按 kind 分支，`espnow` 唔會命中任何分支
  → **唔建 bus／唔註冊出口**（出口由模組 `nc4_link_register` 負責）；
- `schema/state-keys.json` 8 個 `link*_kind` values 加 `"espnow"`，
  `tools/gen_state_keys.py` 重新生成 C＋doc（`--check` crc 0x09970283）；
- config 三個角色檔改 `"kind":"espnow"`。

**為何唔用其他做法**：
- `kind:uart, enable:false`：仍然會令 main 揀錯 `s_uart_name`（第一條 kind=uart），
  亦在 audit 顯示有一條唔存在嘅 UART 線；同「config=真相」矛盾。
- main 特判名字 `"ESPNOW"`：名字魔法，改 config 名就爆。
- `kind:net/tcp`：main 會嘗試建 TCP transport（要 ETH），錯得更遠。
- 通用 `NC_LINK_EXTERNAL`：日後可以加；但現階段明確 `espnow` 更可讀。

**驗證**：新映像 `status net` bus 只剩 `usb0`；4 分鐘 WDT 監控 0 reboot。

### D. B6「ESP-NOW 兩個 task 嘅核心／CPU 用法詳解（核心要分開、CPU 要少）」

現況（lab `test_action`，只喺 `--tests` 映像存在）：
| 元件 | 核 | 優先級 | 做什麼 | 何時耗 CPU |
|---|---|---|---|---|
| WiFi driver 內部 task | core0（IDF 固定） | 高 | 射頻、ESP-NOW ACK/retry | 有收發時 |
| `espnow_rx`（now_task） | core0 | 5 | 由 queue 拿 frame → `nc4_parser_frame()`（即 router＋handler＋回覆 enqueue） | 每收一幀一次（µs 級＋handler） |
| `espnow_tx`（now_tx_task） | core0 | 5 | 由 TX queue 拿 frame → `esp_now_send`，pacing 1 ms；每 1.5 s 一個 hello | 每送一幀 1 次；idle 2 次/s |
| `decode0`（主線） | core0 | 由 planner 定 | NC4 解碼、USB／UART bus pull | 正常 |

- 兩個 task 大部分時間**阻塞喺 queue**（`xQueueReceive`），idle CPU 佔用遠低於 1%；
  代價係 2 × 4 KB stack（內部 RAM）。實測 pixel 完全冇影響：
  同步測試時 `0xF081 avg=19,999 µs／sd≈190／overrun=1`。
- 為何 RX 要獨立 task：ESP-NOW recv callback 喺 **WiFi task context**，只可以
  memcpy 入 queue（短、唔可以 parse／唔可以 call 會阻塞嘅 API）。
- 為何 TX 要獨立 task：所有 `esp_now_send` 必須**單一出口＋有序＋有間隔**；
  修風暴前，回覆同轉寄分別喺 decode0／其他 context 直接 send，會互相重疊、
  亦難去重（同一個 20 ms 內重複幀）。
- **同用家理念一致**：handlers（FAT／USB／decoder lock）留喺 decode 核（core0），
  唔搬去 core1 避免跨核鎖；pixel 任務一直釘 core1。若想再省：
  (a) 合併 TX 入 RX task（少一個 task、少 4 KB stack，TX 用 20 ms timeout 抽）；
  (b) 兩個 lab task 降到 decode0 之下嘅優先級（已係 5，可再降）。
  (c) 移 TX task 去 core1（可行，`esp_now_send` 線程安全，但多一層跨核）。
  我建議 (a)+(b) 留待你決定，唔會擅自改。

### E. B6 與回覆風暴的關係（澄清）

風暴的**真正修法**係 `esp_err_t` 契約修正（B3）；TX queue／pacing 只係
「單一出口＋去重」的整理，唔係風暴的必要條件。如果嫌兩個 task 多，
可以回到「handler 直接 send（用 esp_err_t wrapper）＋保留去重」，我再同你確認。

---

## 附錄 2：2026-12-01 新增 bug（昨晚 sync 測試期間定位）

### B16. 失敗的 FILE_END 留低 `.tmp`／`.bak` → 之後同路徑上傳必敗（err_write_fail／err_busy）

- **症狀**：`nc4_file.py put` 中途失敗（例如斷線／超時）之後，同一路徑再 put
  會在 rename 階段回 `err_write_fail`（即使檔案只有 8 B），session 卡 `err_busy`。
- **根因**：`on_file_end()` 的 commit 流程係 `remove(.bak) → rename(full→.bak) →
  rename(temp→full)`；失敗時會留低 `<full>.tmp`／`<full>.bak`。下一次寫入同一個
  路徑時，`on_file_begin` 開 `.tmp` 檔仍然成功，但 `FILE_END` 的 rename 因為
  舊 `.bak` 存在／狀態唔一致而失敗；錯誤 session 亦唔會自動清。
- **Workaround（已寫入 sync-test doc）**：
  `nc4_file.py delete <path>.tmp`、`delete <path>.bak`，再 put；session 卡住就
  reboot 板（新版 `tools/ota.py` 會自動 ABORT／REBOOT，但 FILE 工具未有）。
- **建議 firmware 修法（未做）**：
  1. `on_file_begin()` 對目標路徑先 `remove(temp)`、`remove(bak)`（清上次殘留）；
  2. 或開機初始化 FAT 完成後掃 `/data` 一次清 `*.tmp`／`*.bak`；
  3. `tools/nc4_file.py put` 遇到 `err_write_fail` 時自動 delete `.tmp/.bak` 再重試一次。
- **出處**：`docs/03_notes/sync-test-2026-12.md` §4（2026-12-01）。
- **狀態**：⏳ 未修（有 workaround）。

---

## 附錄 3：2026-12-01 新增 bug（轉寄 staging 實作期間）

### B17. 新 TX task 搶先執行 → `xQueueReceive(NULL)` assert（boot loop）

- **症狀**：刷入轉寄 staging 版本後，板每次開機 ~700 ms 即 panic reboot；
  安全模式「連續 98 次早崩」；serial 見到
  `assert failed: xQueueReceive queue.c:1531 (( pxQueue ))`。
- **根因**：`link_txq_build()` 先 `xTaskCreatePinnedToCore(link_tx_task, …, prio 3)`
  再賦值 `l->tx_q = tq`。新 task（prio 3 > main task prio 1）建立後**即刻搶先執行**，
  第一句就係 `xQueueReceive(l->tx_q, …)`，此時 `l->tx_q` 仍然係 NULL → assert。
  （addr2line 證實：`link_tx_task nc4_link.c:149`。）
- **第一層修法（防禦）**：先賦值所有 task 會用到的欄位，最後才建立 task；
  建立失敗逐項還原。
- **更根本（2026-12-01 用家指正）**：**生命週期違規**——呢個 task 喺「安排階段」
  （B10 link setup）就建立，先至會被 preempt。正確做法係分兩段：
  - 安排階段只**準備**（`nc4_link_enable_txq()` allocate queue／buffer／owner core，
    唔建 task）；
  - **啟動階段**（`nc_task_boot()` 之後）才 `nc4_link_start_txq_all()` 建 task
    ——同 UART producer 完全一樣嘅理由（見 main.c 同一段註解）。
  兩層都要保留：階段規則防止「未安排完就見到 runtime task」，賦值次序係 task
  建立時的硬性防禦。
- **可觀察**：link JSON 加 `"txrun":0/1`；真機 boot 後 `uart0/usb0` 都係
  `txq=4、txrun=1`，純解碼配置 `txq=0/txrun=0`。
- **教訓**：FreeRTOS 建 task 之前，共享狀態一定要初始化完成；但**更應該問「呢個
  task 係咪應該喺呢個階段存在」**——階段錯，就算欄位齊都係偷偷搶 CPU。
- **commit**：`dbb09cc`（staging＋兩段式）。
