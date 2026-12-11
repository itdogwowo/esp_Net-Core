# 專案現況總結（單頁）

> **用途**：所有「已經驗證的事實、已定案的設計、還沒做的事」集中在這一頁；
> 細節都連到對應文件。**最後更新**：2026-11-25。

---

## 1. 這是什麼

ESP32-P4（另有 S3 port）上的 **NC4 通訊核心**：多條傳輸通道 → 解碼 → 指令執行，
外加分核（RX core1 / decode core0）、零複製、可調的緩衝管理。

| 面向 | 狀態 |
|---|---|
| 晶片 | ESP32-P4 rev1.3（ECO2）、360 MHz、32 MB PSRAM、IDF 6.0.3 |
| 網路 | 100 Mbps full duplex（RMII + IP101），**DHCP**（2026-11-17 起唔再寫死靜態 IP；`network.json` 的 `lan.ip.mode=static` 未實作） |
| 通道 | TCP :6000、UDP :6001、WS :8080/nc4、HTTP **:80**（static GET/HEAD；冇設定端點） |
| 解碼 | 分核、零複製（一格一整幀）、task notification |
| 架構 | 系統任務（硬體→driver→通道）＋ 一般任務（生命週期）已分層，兩者同一套任務管理器 |
| 任務模型 | **核心（房東）／任務（租戶）**：`tasks.json` 只管租戶；`level` / `affinity` 由 config 定，**未設定 = `[0,0]` = 唔跑**；缺的條目開機自動補寫（寫 `[0,0]`，預設關閉）（[task-model.md](../03_notes/task-model.md)） |
| .nct / .nce | 掃 `/data/pixel/effects/` 與 `/data/tasks/`，attach 成 runtime 任務；**WAMR 執行引擎未接** |
| 通道存在性 | `system.json` 的 `links[].enable`（缺省 1）：未啟用 → **不宣告緩衝、不建 bus、路由跳過**；要開就改 config ＋ 重啟（2026-11-04） |
| Wi-Fi | **兩道閘**：編譯期 `CONFIG_NETCORE_WIFI`（預設 n）＋ 執行期 `network.json` `wifi.enable`（不啟用 = 0 heap）。⚠️ 2026-11-08 更正：IDF 6 的 `CONFIG_ESP_WIFI_ENABLED` 是**無 prompt** 符號（S3 強制 y），blobs 用 linker fragment whole-archive 拉入 → **即使 `NETCORE_WIFI=n`，S3 映像仍含 WiFi**（實測 +75 KB flash、−18 KB 內部 RAM，見 §7.26） |

---

## 2. 已驗證的數字（2026-11-02，同一台板子）

### 通道吞吐（16 MB/筆，MB/s）

| 通道 | 下載 1K / 4K / 8K | 上傳 1K / 4K / 8K | RTT |
|---|---|---|---|
| **TCP**（分核＋零複製） | 5.65 / 7.13 / **7.40** | 6.05 / 7.43 / **7.42** | **3.56 ms** |
| **WS**（多幀 batch） | 4.30 / 5.72 / 5.26 | 4.99 / — / 6.98 | 6.87 ms |
| **UDP**（≤ MTU） | 1.93（掉 16%）/ ✗ / ✗ | **8.51**（掉 0%）/ ✗ / ✗ | **3.73 ms** |

### 上限與參考

| 項目 | 數值 | 卡在 |
|---|---|---|
| **NC4 單向上限** | **7.5–8.5 MB/s** | TCP 視窗 65,535 ÷ RTT；UDP 卡 MTU |
| TCP 全雙工 | 11.9–12.4 MB/s | 100 Mbps PHY（97–99%） |
| TCP 雙 stream | 9.4–9.9 MB/s | 同上 |
| 純解析（CPU） | 30.7 MB/s（267 µs/8 KB） | CRC32 |
| 純打包（CPU） | 28.8 MB/s（285 µs/8 KB） | CRC32 |
| hub 交換 | 326k–517k /s、torn=0 | 系統負載 |

### 零複製

| 模式 | `copied` | 每幀解析 | 吞吐 |
|---|---|---|---|
| PUSH-slot（兩次複製） | 33.5 MB / 16 MB | 495 µs | 7.18–7.87 |
| **PUSH-frame（零複製）** | **0 B** | **406–418 µs（−18%）** | 7.41–7.53 |

- soak：10 輪 × 16.4 MB → 20,020 幀全到、`resync=0`。
- 真正讓吞吐提升的是「**不要 10 ms 輪詢**」（task notification）：1 KB 幀 0.78 → 5.65 MB/s，
  RTT 10.1 → 3.6 ms。

### 建置驗證（2026-11-03，S3）

| 項目 | 結果 |
|---|---|
| 工具鏈 | ESP-IDF **v6.1**（WSL 內；`v6.1.0` tag 不存在，見 §7.103），target `esp32s3` |
| 結果 | **0 error、0 warning**，`esp_net_core.bin` = 408,256 B（398.7 KB） |
| 靜態 RAM | **108,463 B（105.9 KB）**＝ DRAM 段 31.7%（清 handler static 之前是 127,583 B） |
| 開機 heap | **233,296 B（227.8 KB）**（之前 214,176 B） |
| 涵蓋 | `nc4.c` / `nc4_bus.c` / **`nc4_router.c`（新檔）** / `main.c` / `nc_task.c` / `nc_cfg.c` / `nc_mod.c` / `nc_file_action.c` |

> 這次 build 順手修好一個**會令 CMake configure 直接失敗**的問題：
> `components/sys/task_manager/CMakeLists.txt` 宣告了 `INCLUDE_DIRS "include"`，
> 但該元件根本沒有 `include/` 目錄（`nc_task.h` 屬於 `../task`）。
> 因為 `build/` 是舊的、ninja 沒有重新 configure，所以一直沒人發現 ——
> **任何人 clone 之後第一次 build 都會撞**。已移除該行並在檔案內註明原因。
> 記憶體細節見 [memory-budget.md](../03_notes/memory-budget.md)。

### 建置驗證（2026-11-04，S3 ＋ P4；**最新數字以此為準**）

| 項目 | S3 | P4 |
|---|---:|---:|
| DIRAM 已用（靜態） | **98,761 B** | **129,863 B** |
| DIRAM 剩餘（heap 上限） | **242,999 B（237 KB）** | **442,505 B（432 KB）** |
| `.bss` / `.data` | 33,328 / 23,246 | 39,880 / 21,837 |
| flash `.bin` | 406,736（Wi-Fi 未編入） | 685,680 |
| 開機後實際剩（估） | ~184–194 KB | ~330 KB |

> 這是 **Phase 1 之後**的數字（epoch／bench／monitor／測試 task 開關）。
> 上一個 commit（只有 epoch／bench）是 97,929 / 129,023；差值主要是 monitor 與 0x1005 的程式碼。

- 與 11-03 相比：S3 靜態 **−9,792 B**；P4 把 WS/UDP/測試殘留搬出 SRAM **≈ −54.8 KB**（逐符號計算）。
- Wi-Fi 編入但 `enable=0`：S3 **+48,992 B 靜態 ＋ 548,768 B flash**；所以預設 `CONFIG_NETCORE_WIFI=n`。
- 完整量測與「怎麼讀」見 [handoff-2026-11-04.md](handoff-2026-11-04.md) §2、[memory-budget.md](../03_notes/memory-budget.md) §9。

---

## 3. 已定案的架構

| 主題 | 一句話 | 文件 |
|---|---|---|
| **系統任務 vs 一般任務** | 硬體/driver/NC4 通道是 `kind=system`（固定順序、不可卸載）；效果/UI 是 `kind=normal`（有生命週期）。**service 與 task 是同一件事** | [config-layers.md](../03_notes/config-layers.md) |
| **開機順序** | 硬體 → driver → **宣告（看實際硬體）** → carve → 通道 → 模組 → 任務 | 同上 |
| **任務模型** | 一份宣告寫完身份/接線/執行/生命：`kind`（system·normal·effect）、`level`、`mem[]`、`claims[]`、`provides[]`、`loops[]`、`on_start/on_stop`；管理器負責排序、開 loop、量測。**指令是 action，不在任務上** | [writing-a-task.md](../03_notes/writing-a-task.md) |
| **帳本** | 開機檢查重名 / 指令重複 / 接線獨占衝突 → 印一張表；衝突逐項擋，其他人照跑 | 同上 |
| **資源管理器** | `nc_plan`：declare → commit → get（沒有 release；runtime 模組改用父層 arena） | [buffer-manager.md](../03_notes/buffer-manager.md) |
| **收/解路徑** | 傳輸總線（ID 註冊表）→ 解碼引擎（可換核/可多實例）→ 執行 | [rx-architecture.md](../03_notes/rx-architecture.md) |
| **配置分層** | System / Hardware / Driver / Network / Tasks / Effects / UI | [config-layers.md](../03_notes/config-layers.md) |

**現況**：`main.c` 只剩一張任務表（核心 `nc4` / `net` / `core` / `ncm` ＋ 測試用 `probe` / `hello` / `bench_a/b/c`；
後者在 `NC_ENABLE_TESTS=OFF` 時完全不存在）＋ 一個指令表清單 ＋ 六行生命週期呼叫（register → declare → start → boot）。
service 與 task 已合併成同一個 `nc_task_t`。
`tasks.json` 已接（含補寫）；`system.json` 已接 `cID` / `links[]` / `routes[]` / `log_debug_mode`；
`hardware.json` 已接 **ETH 與 SDIO** 兩段（其餘段只計 unknown，**改它無效**，見 §7.24）；
`network.json` 只讀 `bt.pin`；`driver.json` **未 embed、未讀**。slots 還沒走 plan。

---

## 4. 失敗處理（已實作 / 待做）

| 類別 | 政策 | 狀態 |
|---|---|---|
| config 壞掉 | 用預設、驗證後才寫、壞的不覆蓋 | 🟡 讀寫已通（HTTP），載入未做 |
| PHY 協商失敗 | 讀寫 BMCR 重啟 autoneg，仍失敗就不啟用通道 | ✅ 實測救回 |
| 拔線 / link down | 關連線、停 accept，link up 重建 | 🟡 只有 log |
| 傳輸錯誤 | 錯誤一律收線、reset parser、閒著 ≠ 壞線 | ✅ |
| 服務失敗 | 逐項失敗，該服務不啟動、其他照跑 | ✅ |
| USB 不支援 | 走 HTTP / USB-JTAG 替代 | 🟡 HTTP 已做 |

詳細：[failure-policy.md](../03_notes/failure-policy.md)。

---

## 5. 硬體事實（踩過才知道）

| 事實 | 影響 |
|---|---|
| P4 這塊板的 USB-C **只接 USB-Serial-JTAG**，沒有接 USB-OTG | TinyUSB（CDC/MSC）永遠列舉不到；但**燒錄/reset 完全正常** |
| 啟用 TinyUSB 後 `tinyusb_console_init()` 會把 console 搬走 | 連 log 都看不到 → 已關閉 |
| **DTR/RTS → GPIO0/EN**（USB 橋或 USB-JTAG 都一樣） | 開埠時動到控制線 → reset + 下載模式（實測：`dtr=False,rts=False` 直接進下載） |
| 下載模式只看「reset 時 GPIO0 的電平」 | **送資料本身永遠不會觸發下載模式** |
| PHY 沒有 reset GPIO | MCU reset 不會重置 PHY → 需要軟體重啟 autoneg |
| UART 數量 | **P4 = 6 條、S3 = 3 條**；console 佔 UART0，其餘可給應用 |
| P4 console 腳位 | GPIO37/38（不是 S3 的 43/44） |
| ESP↔ESP 不能用 USB 對接 | 兩個都是 device，沒有 host；VBUS 還會互灌 → 請走 UART1/2 |
| S3 上 TinyUSB 一跑，`/dev/cu.usbmodem*` 就係**應用 CDC**，唔再係 ROM 的 USB-Serial-JTAG | `make.py flash` 會 `No serial data received`；日常更新走 OTA（`tools/ota.py`），實體燒錄要按住 BOOT 再 reset |

USB 的完整分析：[failure-policy.md §4](../03_notes/failure-policy.md)。

---

## 6. 工具

| 工具 | 用途 |
|---|---|
| `tools/board.sh` / `tools/board.py` | 建置/燒錄（會自動切 target）。`board.py --help` 在 Windows cp950 主控台會因 `↔` 編碼失敗，設 `PYTHONIOENCODING=utf-8` 可繞過 |
| `tools/bench/bench_all.py` | TCP 全表：純 TCP / NC4 上下傳 / CPU / hub |
| `tools/bench/nc4_tcp.py` / `nc4_tx_bench.py` | TCP 下載 / 上傳 |
| `tools/bench/nc4_ws_test.py` | WS：RTT / 吞吐 / 碎片 / 重連 / 並存（10 項） |
| `tools/bench/nc4_udp_test.py` | UDP：RTT / 吞吐 / 掉包 |
| `tools/bench/nc4_stats.py` | 零複製驗證（`copied` 應為 0）+ 邊界測試 |
| `tools/bench/hub_bench.py` | `0xF003` 雙核 hub 交換 |
| `tools/ncm.py pack / dump` | 打包 / 檢視 `.nct` / `.nce`（header + manifest + payload + 指令表） |
| `tools/nc4_demux.py` | **NC4 協議唯一實作**：`\x1e`…`\n` = log 行；`"NC"`+VER/LEN/CRC32 才算幀，失敗只前進 1 byte |
| `tools/nc4_log.py` | 看 log 管道（log 與幀共用 CDC） |
| `tools/tenv.py` | **每台機的測試環境**：探測 IDF／板／image 能力，對照 `tools/testenv/policy.json` 講邊條 lane 跑得（`brief`／`plan`／`stamp`／`verify`）；紀錄在 `.testenv/`（不進 git）。協議見 [test-environment.md](../02_guides/test-environment.md) |
| `tools/bench/cdc_tx.py` | CDC TX 壓測（log／回覆爭出口時的行為） |
| `bash tools/hosttest/run_all.sh` | 一次跑完 21 支 host test（見 §12.1／`run_all.sh` 的 `TESTS=`），全綠 = 冇 error 亦冇 warning |
| `tools/hosttest/*/run.sh` | 單支 host 測試，不用板子也不用 IDF：hub / plan / mod / **ncd** / **task** / **cfg** / **router**。Windows 上只有 `cfg` / `ncd` / `task` / `router` 有 `run.bat` |
| **ESP-IDF 環境** | macOS：`~/esp/esp-idf` **v6.0.3**（2026-11-24 實測 `idf.py --version`；可以直接 `make.py build` ＋ OTA）；Windows：WSL 內 v6.1／v6.1.1（Windows 本身冇 IDF；`v6.1.0` tag 不存在）。`firmware/build/` 兩邊共用，看 map 時留意是哪邊 build 的 |
| `curl http://10.10.1.50:8080/config.json` | 讀寫設定（GET/PUT） |

---

## 7. 還沒做（依優先序）

| # | 項目 | 為什麼 |
|---|---|---|
| 1 | **link down/up state machine** | 拔線/插線後能自己恢復（目前只有 log） |
| 2 | **config loader**（含 clamp/預設） | 現在寫入只影響下次開機 |
| 3 | **指令搬進 `action/`**（`sys_action` / `status_action` / `bench_action` / `test_action`） | `main.c` 有 14 條 handler（10 條是測試）；搬完「看到 `action/` 就知道有指令」，`main.c` 只剩裝配。規則見 [commands.md](../01_protocol/commands.md) §1 |
| 4 | **內建最小預設**（每層一個骨架字串） | 某塊板冇 `ports/<board>/data/config/tasks.json` 時，那個檔**永遠不會被建立**（`NETCORE_HAS_PRESET_TASKS=0`）；見 [config-layers.md](../03_notes/config-layers.md) §0.5 |
| 5 | **慢工作佇列接真實工作**：`esp_ota_end`（整片 SHA-256）搬出解碼路徑 | 現在佇列只有假工作（`0xF005`/`0xF006`）；`esp_ota_end` 是真的會卡住兩核解碼的那種慢 |
| 6 | **loop ready barrier**（`nc_task_ready()`） | layer N 的 loop 未就緒就開 layer N+1；見 [task-lifecycle.md](../03_notes/task-lifecycle.md) §7 |
| 7 | **`nc4.routes[]`（路由器）** | ✅ 表已在固件（`nc4_router.c`，2026-11-03），`decode0/1` 由它決定開唔開；**未接 config**（`system.json` 的 `routes[]` 仍是下一步） |
| 8 | **目錄拆分**（tcp_nc4 / eth 抽成 component） | `main.c` 還是很大 |
| 9 | **USB-Serial-JTAG 指令通道** | P4 就能用 USB 送指令（不用 TinyUSB） |
| 10 | UART0 救援視窗（開機 1.5 s） | 所有路徑都壞時的最後一條 |
| 11 | HTTP `/fs/`（列表/上傳）+ NC4 file service | 沒有 MSC 時換 assets |
| 12 | slots 走 plan | 讓通道緩衝也由宣告決定（`nc_task_stop` 已完成） |
| 13 | 硬體管理器（**等真的有共享才做**） | 現在一裝置一 owner、人工分配就夠；觸發條件見 [hardware-bus.md](../03_notes/hardware-bus.md) |
| 14 | S3 實機重燒 + 長時 soak | 迴歸 |

### 7.1 架構審視：核心基建仍未做 / 漏洞（2026-11-03）

| # | 項目 | 狀態 | 影響 |
|---|---|---|---|
| A | **handler 的 static 緩衝** | ✅ **已清完（2026-11-03）** | 一共 −19,120 B：`reply_json` 2,102 ＋ status/bus 8,864 ＋ file_action `s_tx[8,205]`/`buf[2,048]`。做法：回覆一律砌入**呼叫者棧上的回覆幀**（`reply_open`/`reply_send`），或送出時才 `malloc`。所以兩個 decoder 同時回覆**唔會再撞** |
| B | **任務棧 high-water 量測** | ❌ 冇 | 6,144 夠唔夠全靠估；`nc_task.h` 註解寫「量測」但未實作 |
| C | **`nc_task_set_core()` 死 API** | ✅ **已刪（2026-11-03）** | 它是「停 → 改 core → 起」的**執行期換核**，0 呼叫者，而且同 router 的「開機決定邊個核開 decoder」互相矛盾。已由 `nc_task.h` 與 `nc_task.c` 移除，原位留註解說明「核心在開機時定死」。`nc_task_enable()` 保留（它只是開關，唔換核） |
| D | **router 未接 config、亦未接對外 JSON** | ✅ **已接（2026-11-03）** | 開機 ④ 由 `router_from_cfg()` 讀 `system.json` 的 `routes[]`，每行第一個 `decodeN` 決定那條線由第 N 核解；`decode0`/`decode1` 任務存在與否、CDC/UART/TCP 三條 bus 掛哪核，全部由此推導。讀不到就 `router_defaults()` 退回板子預設並印 `ESP_LOGW`。另加 `0x1105 ROUTE_GET` / `0x1106 ROUTE_RSP` 線上查表。**未做**：`out` 的 link 轉發、兩核各自一個 decoder |
| E | **`hardware.json` / `driver.json` 未接線** | 🟡 部分 | `hardware.json` 已 embed，**ETH 與 SDIO 兩段真的會被讀**（2026-11-08，見 §7.24）；其餘段只計 unknown、改它冇效。`driver.json` 仍然**冇 embed、冇人讀** |
| F | **S3 冇 WiFi** | ❌ | 只有 P4 有 ETH；S3 的無線能力未接。~~目前 image 完全冇 link Wi-Fi~~ **2026-11-08 更正**：乾淨的 sdkconfig 下 IDF 6 會把 `libesp_wifi`／`libnet80211` 用 linker fragment 整包拉入（+75 KB flash、−18 KB 內部 RAM），`CONFIG_NETCORE_WIFI=n` 只保證**不初始化**（runtime heap 仍是 0）。舊的 sdkconfig 剛好關了 `ESP_WIFI_ENABLED` 才有「0 B」的數字；那個符號沒有 prompt，sdkconfig／Kconfig／CMake 都改不動（實測）。見 §7.26 |
| G | **WS / UDP 緩衝未入 plan**（41 KB BSS，P4 專屬） | ⚠️ | 只在 P4 link 進來；未宣告、不可見 |
| H | **TCP PUSH 插槽 65,640 B 未入 plan** | ⚠️ | `calloc`，`keys=mem` 看不到 |
| I | **OTA `esp_ota_end` 仍在解碼路徑** | ❌ | **更正**：唔係「兩核都卡」—— OTA 只會喺一個核跑。真正問題係**收 `OTA_END` 嗰條線嘅解碼迴圈**會停幾百 ms：ACK 遲到、主機可能 timeout 重送，同埋同一條線後面排隊的幀一齊等。佇列（`slow_job_t` + `nc_hub` 8 格）已經存在但未用 |
| J | **NCM 引擎冇執行後端** | ❌ 下一步計劃 | `.nct` / `.nce` 載入成功但永遠唔跑（WAMR 未接）。**已寫進 [ncm-engine.md](../03_notes/ncm-engine.md)**，屬於下一階段，不是本輪的 bug |
| K | **`level` 只影響宣告/啟動次序，唔係 barrier** | ⚠️ 設計如此 | `level` 保證「呼叫次序」，唔保證「上一層真係開始跑」（`xTaskCreate` 返嚟唔等於 task body 已執行）。要「上一層 ready 才開下一層」就要 `nc_task_ready()`（見 [task-lifecycle.md](../03_notes/task-lifecycle.md) §7） |
| L | **CRC / 壞表頭統計** | ✅ 已加（2026-11-03） | `nc4_parser_errors()`，`BUS_STATS` 會出 `crc_err` / `bad_hdr` |
| M | **`task_manager` 宣告不存在的 `include/`** | ✅ 已修（2026-11-03） | 會令 CMake configure 直接失敗；舊 `build/` 掩蓋了它，**新 clone 第一次 build 必撞** |
| N | **tinyusb 佔 21.2 KB BSS**（`_cdcd_itf` 12,532 + `_mscd_epbuf` 8,192 + `_cdcd_epbuf` 1,024） | ⚠️ 未處理 | 清完 handler static 之後，它變成**我們這邊最大的單一項**；要再省 SRAM 應該先問「USB 一定要開嗎」 |
| O | **`build/` 跨平台共用** | ⚠️ | Windows 冇 IDF，build 只能在 WSL 做；在 Windows 開 `build/` 只會見到上次 WSL 的殘留，容易誤判「已經 build 過」 |
| P | **shell 腳本 CRLF → Linux 全掛** | ✅ 已修（2026-11-03） | `tools/{board,flash}.sh` ＋ `hosttest/{mod,hub,plan}_test/run.sh` 五行尾是 CRLF，在 WSL 跑就 `$'\r': command not found`。已全部轉 LF ＋ 加 `.gitattributes`（`*.sh` 強制 LF、`*.bat` 強制 CRLF） |
| Q | **`nc_mod_scan()` 路徑截斷** | ✅ 已修（2026-11-03） | `char path[NC_MOD_PATH_MAX]`＝80 B，但 `d_name` 最長 255 ＋ `dir` 無上限 → 截斷後會**靜靜開到另一個前綴相同的檔**。現在先驗 `snprintf` 回傳值，放唔落就跳過並計入 `bad` |
| R | **FX 狀態 JSON 會送出半截** | ✅ 已修（2026-11-03） | 每個模組 ≈250 B 的 JSON，8 個 ≈2,000 B > 舊的 `part[1,900]` → 主機收到無效 JSON。現在偵測到放唔落就改寫一個**合法**的精簡物件（`"truncated":1` ＋ `"mods":N`） |
| S | **`STATUS_GET` 完整回覆本身會爆** | ✅ 已修（2026-11-03） | 完整 status ≈2.4 KB，但 `NC4_REPLY_JSON_MAX` 只有 2,100 → **一直靜靜截斷**。已提到 2,600，並改成「砌入回覆幀」 |

### 7.2 2026-11-04 追加（記憶體／通道閘）

| # | 項目 | 狀態 | 影響 |
|---|---|---|---|
| T | **`router_from_cfg()` use-after-free** | ✅ **已修（2026-11-04）** | 名稱先抄入 `s_route_names[]` 再 `nc_cfg_close()`；`nc4_router_set()` 之後拿到的是有效字串。太長的名字直接跳過（不再截斷） |
| U | **P4 測試 task（4 條）** | ✅ 已加開關（2026-11-04） | `tcp_sink`×2 / `tcp_src`×2 = 4 × 6,144 = **24,576 B**；`CONFIG_NETCORE_TEST_TASKS` 預設 **n**。`tcp_nc4_accept` 係正式通道，不在其中 |
| V | **P4 tinyusb 仍被 link（21,748 B）** | ❌ | 不是 main.c；`nc_store.c` 仍然建 MSC LUN。要 guard 整個 MSC 段 |
| W | `NC_TASK_MAX` 20 格（`s_slots` 7,680 B） | ❌ 不可縮 | 10 個固定任務 ＋ 8 個 `.nct` = 18；縮到 12 會令 `.nct` attach 失敗（靜默） |
| X | **狀態管理器（三層：熱／冷／封存）** | 🟡 只定案未實作 | 三層、fast 區純數字、字典放 rodata＋PSRAM、`keys` 解析鏈。**不會省 RAM**（+256 B），價值在單一事實 |
| Y | WS/UDP 改 PSRAM 後的吞吐 | ⚠️ 未量 | 要跑 `tools/bench/nc4_ws_test.py`；P4 的 PSRAM 較快，S3 沒 link 這兩條 |
| Z | `ssid_pw` 明文在 FAT | ⚠️ | 上游搬 btree／NVS；我們應搬 NVS |

### 7.3 2026-11-04 晚（Phase 1）

| # | 項目 | 狀態 | 說明 |
|---|---|---|---|
| A1 | P4 測試 task 開關 | ✅ | `CONFIG_NETCORE_TEST_TASKS`（預設 n）；4 條 task＝24,576 B runtime |
| A2 | `0x1005` 截斷 | ✅ | 改用緊湊清單 `nc_task_list_json()`（name/level/affinity/started/loops）；保證合法 JSON，放不下回 `{"truncated":1}` |
| A3 | round watchdog | ✅ | 新 SYSTEM 任務 `monitor`（core0、1 s、`no_epoch`）：`epoch.rounds` 停滯 5 s → log（含任務清單）；預設**不重啟** |
| A4 | `NC_TASK_MAX` 20→12 | ❌ 取消 | 10 固定 ＋ 8 `.nct` / `.nce` = 18，20 格必要 |

> A3 的代價：monitor 自己一條 3,072 B 棧（runtime）。淨效果：P4 測試 task −24,576、
> monitor +3,072 → **約 −21.5 KB**。

### 7.4 2026-11-04 晚（死碼清理，行為不變）

依 [disposition.md](disposition.md) 的 B 節執行「真正該移除」那一批：

| # | 移除 | 說明 |
|---|---|---|
| B2b | `DEV_BENCH` mode 2/3/4 | erase／write OTA 分區：任何通道一幀就能擦 OTA slot。現在送 >1 的 mode 回 `{"err":"mode"}`（不再靜默當成 decode） |
| B3 | `NC_DECODE_CORE` 巨集 | router 已取代；原位留一行指出「核由 `routes[].out` 決定」 |
| B4 | `nc4_bus_start()` | 連 header 宣告、`s_task`、`DEFAULT_TASK_STACK/PRIO` 一起刪；decode0/1 由任務管理器建立 |
| B5 | `NC4_CMD_RESET_TO_DOWNLOAD` | 0x1019 在 `nc4.h` 留註解：保留給 `ASSET_RELOAD` |
| B6 | 重複 `#include "nc_task.h"` | — |

驗證：S3／P4 皆零 warning 建置成功；`tools/hosttest/run_all.sh` 8 項全過。
DIRAM 不變（S3 98,761／P4 129,863），flash 略減。

### 7.5 2026-11-04 晚（刪 slow_worker，落實 execution-rules §7）

| # | 項目 | 狀態 | 說明 |
|---|---|---|---|
| A1 | `slow_worker` + `s_task_core` | ✅ 已刪 | 指令層嚴格一問一答，「慢指令擋住後面」天然不存在（execution-rules §7 早已裁決） |
| A2 | plan `"jobs"`（8 槽）＋ `s_job_hub` | ✅ 已刪 | 少一個 hub、少 4 KB stack、少每秒 1000 次喚醒 |
| A3 | `0xF005 DEV_SLOW` / `0xF006 UART_BENCH` | ✅ 已刪 | `s_core_actions[]` 15 → 13 條 |
| A4 | UART driver 改開機安裝 | ✅ 修 bug | 以前只由 `UART_BENCH` lazy init → **UART 通道要打過 bench 才會通**；現由 `task_net_start()` 安裝 |

> flash：S3 −3,936 B（406,208 → 402,272）、P4 −4,992 B（685,072 → 680,080）。

### 7.6 2026-11-04 晚（測試歸位：`test_*_tasks` ＋ `NC_ENABLE_TESTS`）

按 [execution-rules §6](../03_notes/execution-rules.md) 的約定落實「測試唔污染功能結構」：

| 動作 | 內容 |
|---|---|
| 搬目錄 | `app/tasks/bench` → `app/test_bench_tasks`；`app/tasks/hello` → `app/test_hello_tasks`；`app/fx` → `app/test_mod_tasks`；`sys/monitor` → `app/test_monitor_tasks` |
| 分類 | `ncm`（POC 燈效引擎）同 `monitor`（實驗 watchdog）都歸測試；release 唔出 |
| 開關 | `option(NC_ENABLE_TESTS … OFF)`：OFF = `components/tasks` 唔加入編譯（唔係 runtime 關） |
| 移除 | `CONFIG_NETCORE_TEST_TASKS`（合併入上面嘅開關） |
| main.c | 測試相關 include／宣告／註冊／`nc_mod_scan` 全部 `#ifdef NC_ENABLE_TESTS` |

建置矩陣（全部零 warning）：

| | tests OFF | tests ON |
|---|---:|---:|
| S3 | 390,928 B | 402,272 B |
| P4 | 667,424 B | 682,112 B |

> **未搬**（下一步）：`test_action` 的 8 條 `0xF00x` handler 同 `hub_w/r`、`tx_pack`。

### 7.7 2026-11-04 晚（續搬：probe／tcp 測試任務，刪 monitor）

| 動作 | 內容 |
|---|---|
| 新增 `app/test_probe_tasks/` | `probe` 由 `main.c` 搬出（declare/start/hub 自測），對外只係 `nc_test_probe_task()` |
| 新增 `app/test_tcp_tasks/` | `tcp_sink0/3`、`tcp_src0/1` 由 `main.c` 搬出，對外 `nc_test_tcp_start()`（P4 ETH 起來才呼叫） |
| 刪除 `app/test_monitor_tasks/` | monitor 只有一行 log；`epoch`／`STATUS_GET` 已可即時查；省 3 KB stack 同每秒跨核讀 |

建置（零 warning）：S3 OFF 390,928／ON 401,712；P4 OFF 667,424／ON 681,488。

### 7.8 2026-11-04 晚（最後一批：`test_action`）

| 動作 | 內容 |
|---|---|
| 新增 `action/test_action/` | 8 條測試指令（`DEV_BENCH`／`HUB_BENCH`／`TX_BENCH`／`BUS_STATS`／`NET_TUNE`／`BENCH_READY·DATA·RESULT`）＋ `hub_w`／`hub_r`／`tx_pack` 三條測試 task |
| 對外 | `nc_test_action_register(dec, hooks)`；hooks 只提供 RX 診斷計數（`rx_counter`／`rx_fill_us`／`frame_align`／`reset_rx`） |
| `main.c` | `s_core_actions[]` 只剩 **5 條真指令**；測試 handler 全部移走 |
| 效果 | tests OFF 時連 handler 都唔存在：**S3 −6,512 B、P4 −6,800 B**（之前 8 條 handler 一直編入正式映像） |

建置（零 warning）：S3 OFF **384,416**／ON **402,144**；P4 OFF **660,512**／ON **682,016**。hosttest 8/8。

### 7.9 2026-11-05 凌晨（bus 所有權：driver 喺所屬核初始化）

| 動作 | 內容 |
|---|---|
| 新增 `nc4_bus_cfg_t.owner_init` | bus 綁邊個核，就由嗰個核的 decode task **開 loop 之前**初始化 driver（UART 已改用它） |
| 刪 `rx_split` / `rx_core` | 核心歸屬只剩一個來源：router（`routes[].out` 的 `decodeN`）；NVS 兩個旋鈕作廢 |
| TCP | 固定 PULL（由 bus 所屬核的 decode 直接讀 socket）；刪 `tcp_nc4_rx_task`、`tcp_nc4_fill_frame`、`rx_wait_readable` |
| `0xF00A NET_TUNE` | 只再寫 `frame_align`（其餘兩個 key 已無意義） |

建置（零 warning）：S3 OFF **383,648**／ON **401,776**；P4 OFF **658,800**／ON **679,136**。

### 7.10 2026-11-05 凌晨（producer ＋ 條件式無限等）

| 動作 | 內容 |
|---|---|
| 新增 `nc4_bus_start_producer()` | 同核 task：讀 driver → push 插槽 → `kick`（同核 notify）；插槽滿／冇資料用 `taskYIELD()`（**唔用 vTaskDelay**，避免 core1 跨核 tick） |
| UART 改 PUSH | `mode = NC4_BUS_PUSH`、`uart_bus_read` 改 `portMAX_DELAY`（ISR 同核）；producer 名 `uart.rx`（prio 5） |
| decode 等待策略 | 該核**全部係 PUSH** → `portMAX_DELAY`（只等同核 kick）；有 PULL bus → 保留 10 ms（本核輪詢） |
| 預期 | core1（UART）**唔再**每秒 100 次跨核中斷；core0（CDC／TCP 仍 PULL）保持本地 10 ms |

建置（零 warning）：S3 OFF **385,872**／ON **402,480**；P4 OFF **659,632**／ON **681,504**。hosttest 8/8。

> ⚠️ 上板驗證未做：本沙盒冇 USB/serial 裝置權限（`/dev/cu.*` open 回 EPERM）。
> 開機應見 `core 1 等待策略：PUSH（portMAX_DELAY）`；要驗 UART 通道仍通。

### 7.11 2026-11-05（USB 服務組跟 router；`nc_core_run_on`）

| 動作 | 內容 |
|---|---|
| 新增 `sys/core`：`nc_core_run_on(core, fn, arg)` | 一次性 init 派送；同核直接跑，跨核用 `esp_ipc_call_blocking`（**只准開機 init**） |
| `usb_init` → `usb_install()` | TinyUSB device stack ＋ CDC-ACM ＋ console 全部喺 **CDC 所屬核**（router 的 CDC 行）執行 → USB ISR、TinyUSB task、之後的 RX callback／producer／kick 同核 |
| 原則 | 核心歸屬**唯一來源 = router**（唔加 `cores` map）；服務以「組」為單位綁核：USB 組（TinyUSB+CDC+console+MSC）、網絡組（ETH+lwIP+TCP+httpd，未來） |

建置（零 warning）：S3 OFF **385,584**／ON **402,704**；P4 不變（659,632／681,504）。

> 已補（2026-11-05 晚）：MSC driver install 已延後到 router 之後；`msc_async_io` 同
> `usb_reconn` 都釘喺 USB 服務組的核心（見 §7.13）。

---

## 8. 待測場景（等使用者提供）

以下需要**實體接線/操作**才能確認，程式面已就緒或已避開：

| 場景 | 想確認什麼 | 需要的條件 |
|---|---|---|
| 拔線 / 插線 | link down→up 後通道是否自動恢復 | 可插拔的網路線 |
| ESP↔ESP（UART1/2） | 下載模式是否還會發生 | 兩塊板、只共地、不接 USB |
| 同一條 UART0 收指令 | console 與資料共存是否穩定 | USB 拔掉、只剩 UART0 RX |
| 壞 config | 開機是否仍能起來 | 手動改壞 `/data/config/{system,network}.json` |
| 電源不穩 | 是否 brownout | 可調電源 |

---

## 9. 文件索引

| 類別 | 文件 |
|---|---|
| 協議 | [commands.md](../01_protocol/commands.md)、[transports.md](../01_protocol/transports.md)、[frame.md](../01_protocol/frame.md)（幀格式權威版） |
| 交接 | [disposition.md](disposition.md)（移除／新做法／保留／待決）｜[next-steps.md](next-steps.md)（排序、決策點、驗收）｜[handoff-2026-11-04.md](handoff-2026-11-04.md)（2026-11-04：記憶體清理、link 閘、Wi-Fi 兩道閘、量測與待辦） |
| 教學 | [build_and_flash.md](../02_guides/build_and_flash.md)、[testing.md](../02_guides/testing.md)（§2.13–2.16 是量測總表） |
| 筆記 | [execution-model.md](../03_notes/execution-model.md)（A/B 執行模型取捨與 group 改裝）、[core-isolation.md](../03_notes/core-isolation.md)（核隔離不變式：唯一接口係緩衝）、[cross-core.md](../03_notes/cross-core.md)（跨核中斷與共享狀態清單）、[config-layers.md](../03_notes/config-layers.md)、[writing-a-task.md](../03_notes/writing-a-task.md)、[task-lifecycle.md](../03_notes/task-lifecycle.md)、[rx-architecture.md](../03_notes/rx-architecture.md)、[failure-policy.md](../03_notes/failure-policy.md)、[p4-bringup.md](../03_notes/p4-bringup.md)、[buffer-manager.md](../03_notes/buffer-manager.md)、[memory.md](../03_notes/memory.md)、[memory-budget.md](../03_notes/memory-budget.md)（SRAM 帳）、[decode-routes.md](../03_notes/decode-routes.md)、[naming.md](../03_notes/naming.md)、[component-layout.md](../03_notes/component-layout.md)、[architecture-flow.md](../03_notes/architecture-flow.md)、[roadmap.md](roadmap.md) |
| 研究 | [effect-language.md](../03_notes/effect-language.md)、[extension-architecture.md](../03_notes/extension-architecture.md)、[ncm-loader.md](../03_notes/ncm-loader.md) |

### 7.12 2026-11-05 早上（實機測試：USB 通，UART 迴路抓到漏 kick）

**在板子上做的**（S3，USB CDC，經 `tools/ota.py` OTA 上板兩次）

| 測試 | 結果 |
|---|---|
| `STATUS_GET keys=?` | ✅ 71 B |
| `keys=sys` / `mem` / `sys,mem` / `storage` | ✅ keys 過濾有效 |
| `keys=epoch` | ❌→✅ 修好 `status_put_epoch()`（`nc_epoch_json` 係整份物件，要加 `"epoch":` 前綴） |
| `keys=tasks` | ✅ 2357 B |
| `0x1005 SYS_TASK_QUERY` | ✅ 556 B、9 個任務（768 B 截斷 bug 已消失） |
| `0xF001 DEV_BENCH` | ✅ 回 `0xF002`，test_action 生效 |
| **UART 迴路（IO7↔IO8 短接）** | ❌ `sent=100, rx=0`；`BUS_STATS` 顯示 UART `slots=[4,0,0,0] frames=0` |

**UART 判讀**：producer 成功（driver 在 core1 安裝、讀到資料、push 滿 4 格），
但 **decode1 從未消費**。原因：producer 喺 decode1 啟動前就 push（`s_decode_task[1]==NULL`
→ `nc4_bus_kick()` 直接 return）；插槽滿之後 producer 冇得再 push，decode1 就永遠等。

**修法（未做）**：
1. `nc4_bus_task_entry` 設完 `s_decode_task[core]` 後，先 drain 自己核每條 PUSH bus（唔等 kick）
2. `nc4_bus_kick()` 對未就緒 handle 記 pending，decode 起動時補發
3. producer 插槽滿時改用「decode 釋放插槽 → 通知 producer」，唔自旋

**另一未修 bug**：`epoch.rounds` 永遠 0 —— `decode0/1` 的 `fn` 係 `for(;;)` 永不返回，
trampoline 只喺 `fn` 返回後才 `nc_epoch_mark`，所以該核永遠完成唔到一輪。

**新增測試指令**（`action/test_action`，受 `NC_ENABLE_TESTS` gate）：
`0xF00B UART_LOOP`（寫 N 幀去 UART1）、`0xF00C LOOP_STAT`（讀收回幀數）、`0xF0FE LOOP_PING`（接收計數）。

### 7.13 2026-11-05 晚（USB 隨身碟初始化、P4 建置）

| 症狀 | 根因 | 修法 |
|---|---|---|
| 碟停在「需要格式化」／主機完全冇碟 | 原本的後備在 `nc_store_init()` 失敗時永遠到不了；而且用 `fw_new` 當條件，同 FAT 健不健康無關 | NVS `boot/fs_init`：**只有第一次初始化**才允許格式化；NVS `boot/fs_format`：`STATUS_SET` 的明確請求，下次開機重建。`nc_store_format()` 只在這些路徑呼叫，日常 mount 失敗唔會清資料 |
| 主機拔插／`file_mode` 切換後碟唔返 | `usb_reconn`、`msc_async_io` 冇 pin 核，同 TinyUSB task 跨核爭 USB 狀態 | 兩者都釘喺 MSC driver 安裝核（USB 服務組） |
| 同一個 WL handle 被掛到多個 pdrv | esp_tinyusb 預設喺 `tud_mount_cb`／`tud_umount_cb` 自動換 mount point，繞過 store | `auto_mount_off = 1`；主人只由 `switch_to()` 決定 |
| 指紋相同時 NVS handle 漏 close | `fw_fp_changed()` 只喺變更時交回 handle | 相同就即刻 close |
| 掛載失敗後 WL handle 漏／分區仍被佔 | IDF 的 `esp_vfs_fat_spiflash_mount_rw_wl()` 失敗路徑只 unregister pdrv／VFS，唔會 `wl_unmount` | `open_app()` 失敗時自己 `wl_unmount`，之後 `nc_store_format()` 才可以乾淨重掛 |
| P4 建置失敗（`cdc_region` implicit declaration） | `task_nc4_start()` 喺 P4 仍引用只在 `!P4` 定義的 CDC 符號 | 加 `#if` guard；`cfg_probe_once()` 兩塊板都呼叫 |

建置：S3 **381.4 KB**、P4 **649.9 KB**，零 warning。

> **兩個獨立旗標（NVS `boot` namespace）：**
> - `fs_init`：第一次初始化。未設 → `nc_store_init(part, true)`（真的掛唔上才 `nc_store_format()`）；
>   已設 → `nc_store_init(part, false)`，掛唔上保持原狀、**唔清資料**。
> - `fs_format`：**明確請求**。由 `0x1103 STATUS_SET {"System":{"fs_format":1}}` 設定；
>   下次開機 `nc_store_format()` 抹分區重建，成功後清旗標。`STATUS_GET storage` 的 `req` 可看。
> - `fw_new` 只決定「要不要刪 config」。
> - 用法：`STATUS_SET {"System":{"fs_format":1}} persist=1` → `0x100F REBOOT`。
>   工具：`tools/nc4_file.py ... set '{"System":{"fs_format":1}}' 1`，之後 `tools/nc4.py ... reboot`。

**上板實測（2026-11-05 晚，S3；CDC 指令通道）**

| 測試 | 結果 |
|---|---|
| 燒錄後重開 | ✅ 複合裝置 `esp_Net_Core` 列舉；`NC-2B4C` 7.3 MB 自動掛載 |
| 碟內容 | ✅ `config/{system,network,tasks}.json` 都係合法 JSON（2701／3451／768 B） |
| 主機寫入 → reboot | ✅ `test.txt` 重開後仍讀得返 |
| `file_mode=1`（claim） | ✅ `storage.mode=app`、`app_ready=1`；LUN 已拆 |
| `file_mode=0`（release） | ✅ 回 `mode=usb`，碟重新出現，`test.txt` 仍在 |
| 第一次開機（NVS 無 `fs_init`） | ✅ `storage.first=1`；FAT 有效所以唔抹，直接掛載並落旗標 |
| 第二次開機（旗標已落） | ✅ `storage.first=0`、`fmt=-99`；碟照常出現 |
| OTA 0.1.0 → 0.1.1 | ✅ 388,704 B／2.0–2.7 s（142–191 KB/s）；reboot 後 `sys.fw=0.1.1`、`first=1`（OTA 後第一次）、`fmt=0`（config reset 有生效） |
| host 把 FAT 改成 MBR/FAT32 → reboot（`first=0`） | ✅ 裝置**冇抹除**：反而掛上 host 建的 FAT32 分區、seed `config/`／`pixel/`；`first` 保持 0 |
| `STATUS_SET {"System":{"fs_format":1}}` → reboot | ✅ ACK `fs_format=1; 下次開機抹 data 分區並重建 FAT`；`storage.req=1` → reboot 後 `req=0`、`fmt=0`，碟以 `NC-2B4C` 回來、config 重新 seed |

> `nc_store_format()` 已由 `STATUS_SET → reboot` 實際呼叫（上表）。未測的只剩
> 「開機第一次 init 就掛唔上」這個入口 —— 要 raw erase `data` 的 WL metadata 才觸發得到
> （需要下載模式）；正常、第一次、第二次開機、host 改壞 FAT、STATUS_SET 明確格式化都已上板證實。

### 7.14 2026-11-06（log 管道、型別化 config、boot record；epoch 量測層移除）

> 上游 `35f0e51` 一次改了四層；同日本機審查、上板驗證，並按用戶決定移除 `epoch`／`count`。
> **§7.13 的三個 NVS 旗標（`fs_init`／`fs_format`／`fw_new`）已被本節的 boot record 取代。**

| 層 | 之前 | 之後 | 檔案 |
|---|---|---|---|
| log | 每行直落 console，兩核爭同一個出口；USB 起來前那幾行收唔到 | 每核一個可變長 byte ring（只存文字、4 B header），單一 consumer 合批送 CDC；出口 OFFLINE 就唔消費 ring | `components/sys/nclog/` |
| config | 每次 `nc_cfg_open()` + 自己 parse cJSON（router UAF 來源） | `types`（struct = schema，無指標）／`defaults`／`load`（解析一次） | `config/nc_cfg_{types,defaults,load}.c` |
| 開機狀態 | 多個散旗標 | 一條 8 B `boot/record`（PROVISIONED／FORMAT_PENDING／DEGRADED／fw_hash）＋狀態管理器 | `state/nc_boot.c`、`state/nc_state.c` |
| 主機工具 | 各工具各自 framing | `nc4_demux.py` 唯一實作：`\x1e`…`\n` = log 行；`"NC"` + VER/LEN/**CRC32** 才算幀，失敗只前進 1 byte | `tools/nc4_demux.py` |

**行為變化**

1. `system.json` 的 `log_debug_mode`：0 = 簡（E/W/I、2 KB／512 B、USB 起來之後才記）；
   1 = 詳（全部等級、8 KB／1 KB、第一行開始記）。即時生效，並寫回 NVS（`boot/log`）。
2. log 與 NC4 幀**共用同一條 CDC**：每行 `\x1e` ＋ 核號 ＋ 空格。
3. **換韌體 = factory reset**：`app_elf_sha256` 前 4 B 改變 → 下次開機格式化 data 分區再 provision
   （`/data/pixel` 會清空）。
4. config 預設只寫一次；缺檔重建底座、壞檔用預設並標記 `degraded`。
5. **2 KB 環是刻意設定**（用戶只需要開機後的資訊）：有 host 讀時 `peak=1.4 KB`、`dropped=0`；
   冇 host 約 30 秒滿（設計上的 backlog 上限）。

**驗證（S3，2026-11-06）**

| 項目 | 結果 |
|---|---|
| hosttest | ✅ 8/8（`epoch_test` 已隨量測層移除） |
| S3／P4 建置 | ✅ 391.6 KB／661.3 KB，零 warning |
| OTA 上板 | ✅ 400,992 B／2.8 s（140.4 KB/s）、`END ok` |
| 換版偵測 | ✅ `storage.boot={prov:1,fmtq:0,degr:0,fw_new:1}`、`fmt=0` → 真的格式化重建 |
| `keys=?` | ✅ 11 個 KEY（冇 `epoch`） |
| `nc4_log.py` | ✅ log 行與 STATUS 幀共存，`crc_err=0 junk=0` |
| `keys=tasks` | ✅ loop 只回結構（name/core/layer/prio/period_ms/running/enabled） |

**審查發現（已修）**

| # | 問題 | 修法 |
|---|---|---|
| L1 | `ring_put` 環尾剩 1–3 B 時寫唔落 PAD，consumer 照讀 4 B → 讀過緩衝尾、垃圾 header | `ring_at`／`ring_migrate` 見 `off+4>cap` 當繞回 0 |
| L2 | `nc_log_json` 在 capture 前被問到 → `ring_used` 除零 | `cap==0` 回 0 |
| L3 | demux 丟棄被讀取切開的半個 SOF（`"N"`）→ 白丟一幀 | 留住尾端 `N`，`k<=0` 就 break |
| L4 | `nc_log.h` 級別註解（E/W、6 KB）同實作唔一致 | 改正註解 |
| L5 | `keys=?` 漏報 `cfg`／`log`／`rt` | 補齊（實機 11 KEY） |

**epoch／count：整層移除（2026-11-06）**

`decode0/1` 的 `fn` 係 `for(;;)`，trampoline 只喺 `fn` **返回後**才計數／mark → `rounds`、`count` 永遠 0。
留一個永遠 0 的指標比冇更差。已刪 `components/sys/epoch/`、`keys=epoch`、
`budget_us`／`no_epoch`、`count`／`avg_us`／`max_us`／`over`／`wrap_us`、`tools/hosttest/epoch_test`。
image 各少約 2.4 KB（S3 391.6 KB、P4 661.3 KB）。

**TinyUSB task stack：4,096 → 1,280**

壓力：開機列舉、MSC 4–6.3 MB 寫（65–76 KB/s）、CDC 400–1,000 請求/回覆、
**8 MB 的 8 KB 幀（0.47 MB/s，RAM 環路徑）**、OTA 上傳、2–3 次重新列舉。峰值 **976–1,008 B**。

| 設定 | 峰值已用 | 餘裕 | 判斷 |
|---|---:|---:|---|
| 4,096 | 976 | 3,120（76%） | 浪費 |
| 1,024 | 976–1,008 | 16–48（1–5%） | ❌ 少於一個中斷 frame，panic 風險 |
| **1,280（現在）** | **976** | **304（24%）** | ✅ 全部壓力測試通過 |
| 1,536 | 976 | 560（36%） | 安全但多 256 B |

**decode 是動態綁定（實測）**

`routes[].out` 的 `decodeN` 是唯一真相：`link_core()` 只查表（冇 fallback），bus 的 `cfg.core`
由它決定；decode 任務由 `nc4_router_core_used(N)` 決定開唔開。**冇「CDC→decode0」硬綁定**。

| 設定 | 開機 log 證據 | 結果 |
|---|---|---|
| CDC→decode0、UART→decode1（預設） | `cdc.rx 同 decode0 同喺 core 0`、`[UART] owner_init on core 1` | 兩條 decode 都建立 |
| CDC→decode1、UART→decode0（對調） | `cdc.rx 同 decode1 同喺 core 1`、`[UART] owner_init on core 0` | 跟住換 |
| 兩條都→decode0 | 只有 `解碼任務啟動（core 0）` | decode1 唔建立；heap +6,260 B（≈6,144 棧） |

緩衝同綁定無關：三組 `keys=mem` 都係 `usb.rx 4,192` ＋ `uart.rx 1,024` ＝ 5,216 B（每條 link 一份）。

**decode stack：6,144 → 5,120**

峰值 4,680 B（91% 用盡），主要係固定成本：回覆 JSON 緩衝 2,601 B ＋ `nc4_ctx` ＋ 分派框架。

| 情境（decode0） | 已用 | 餘裕（5,120） |
|---|---:|---:|
| 開機後閒置 | 4,000 | 1,120 |
| 1,000 個 STATUS 回覆（tasks/mem/混合） | 4,680 | 440 |
| 8 MB 的 8 KB 幀 | 4,680 | 440 |
| OTA 上傳（400 KB） | 4,008 | 1,112 |

`decode1`（UART）目前只有 idle 數據（1,164 B）；有流量版本要 IO7↔IO8 短接。

### 7.15 2026-11-07（SD 卡：sdmmc 4-bit 上板成功）

新增 `SDcard` 層（`system.json`）：`enable`／`phat`（掛載點）／`config{slot,width,freq}`／
`GPIO{sck,cmd,data[4]}`。`enable=0` 時不初始化、不佔 RAM；指定 GPIO 時自動走 slot1（GPIO matrix，
因為 S3 的 slot0 係 IOMUX 固定腳）。`STATUS storage` 多了 `sd{en,mnt,mb,err}`。

**上板結果（S3，SD 卡 30,436 MB）**

| 嘗試 | 結果 |
|---|---|
| 腳位 `[5,4,16,15]`（照舊專案寫法）、4-bit 40 MHz | ❌ `send_scr` timeout（CMD1 過、SCR 讀不到） |
| 1-bit 400 kHz、同一組腳位 | ❌ 一樣 |
| **腳位 `[15,16,4,5]`**（即舊寫法反過來）、4-bit **40 MHz** | ✅ **`SD 已掛載 /sd：30436 MB（4-bit、40000 kHz、sector 512 B）`** |
| `STATUS storage` | ✅ `sd{en:1,mnt:"/sd",mb:30436,err:0}` |

**根因**：舊專案的 `data[]` 順序是 **D3,D2,D1,D0**，本韌體按 **D0,D1,D2,D3** 解讀。
另外第一張卡在 CMD1 就 timeout（`0x107`），換卡後 CMD1 才過 —— 即「卡冇插好／第一張卡有問題」＋「腳位次序錯」兩件事疊在一起。

**要注意**

1. `sck=7` 同 **UART1 TX=7** 撞腳：開 SD 就要在 `system.json` 把 `links[UART].enable` 設 0（實測這樣兩者都正常，UART 那條 decode1 也不會建立）。
2. 掛載點 `/sd` 目前只是掛起＋可由 STATUS 看到；NC4 的檔案指令仍然只認 `/data`（要對 `/sd` 讀寫要另外加 path 參數）。
3. 開 SD 令 image 由 391.6 → **440.4 KB**（+48.8 KB：sdmmc driver + VFS/FAT 路徑）。

### 7.16 2026-11-07（SD 的「慢」是假的：/sd 一直在讀寫內部 flash）

§7.15 之後一直以為 SD 寫入只有 **148 KB/s**、讀 6.4 MB/s，並由此懷疑「USB 隨身碟佔住 FAT」。
實測推翻了全部前提：**那些數字是內部 flash 的速度，SD 卡一次都沒有被 FAT 碰過。**

**三個獨立證據**

| 證據 | 觀察 |
|---|---|
| 檔案指紋 | bench 寫 `/sd/bench.bin` 2 MB；`FILE_QUERY /bench.bin`（讀 `/data`）找到**同一個大小、同一個 sha256** |
| 驅動計數 | 2 MB FAT 讀寫期間 `sdmmc_write_sectors` 被呼叫 **0 次**（反組譯確認 `ff_sdmmc_write` 確實 `call8 __wrap_sdmmc_write_sectors`，wrap 有效） |
| 主機視角 | `ls -f /Volumes/NC-D5F4` 直接看到 `bench.bin` 在隨身碟根目錄 |

**根因 1：FATFS 磁碟號被搶**

`store` 的唯讀視圖寫死 `RO_PDRV=1`／`RO_DRIVE="1:"`；SD 用 `esp_vfs_fat_sdmmc_mount()` 取「第一個
空槽」—— 開機次序剛好也是 1。`ff_diskio_register()` 對已佔用的槽是**靜靜覆寫 + free 舊 impl**，
不會報錯。於是 `/sd` 的每一次讀寫都落到 flash 的唯讀視圖上。

⇒ 唯讀視圖改成 `ff_diskio_get_drive()` 動態取槽；`CONFIG_FATFS_VOLUME_COUNT` 2 → 3
（flash / SD / 唯讀視圖各一個）。塞爆時 `ESP_LOGE`。

**根因 2：GPIO7 同時係 SD CLK 同 UART1 TX**

`sd_boot()` 成功（mount、`fopen` 探測都通），幾百 ms 之後 SD 全死；`sdmmc_send_cmd` 回 `0x107`
（`ESP_ERR_INVALID_STATE`）。開機 log 給出答案：

```
UART 迴路已啟動：TX=7 RX=8 baud=921600     ← 測試迴路把 GPIO7 變成 UART1 TX
SD: sck=7 cmd=6 d0..d3=15,16,4,5           ← 同一支腳
```

⇒ `uart_owner_init()` 見到 SD 已啟用且 clk/cmd 撞到 7/8 就**不啟動**測試迴路（`ESP_ERR_INVALID_STATE`）。
這也解釋了為何 SD 只在 `sd_boot()` 內正常：UART 那條 bus 比 SD 晚初始化。

**根因 3（順手）：NC4 指令表 32 格但註冊 36 條**

`core 5 + test 11 + test bench 9 + ota 9 + file 2 = 36`：最後 4 條靜靜失敗，
`STATUS_SET (0x1103)` 和 `FILE_QUERY (0x2005)` 完全冇反應（症狀同「線路壞」一模一樣）。
⇒ `NC4_MAX_HANDLERS` 32 → 48，滿了 `ESP_LOGE`。

**真正的 SD 速度（4-bit / 40 MHz、FAT32 64 KB cluster）**

| 項目 | KB/s |
|---|---|
| FAT 建立 2 MB 檔 | 9,241 |
| FAT 覆寫 2 MB（64 KB 區塊） | 8,947 ～ 9,262 |
| FAT 讀 2 MB | 15,557 ～ 15,807 |
| FAT 讀 4K / 16K / 64K | 5,159 / 11,162 / 15,695 |
| FAT 寫 4K / 16K / 64K | 1,835 / 4,330 / 9,144 |
| raw（繞過 FAT）讀 / 寫 | 16,001 / 9,538 |

**A/B：USB 隨身碟在不在，對 SD 零影響**

| 模式 | 寫 | 讀 |
|---|---|---|
| `mode=usb`（碟交給主機） | 8,947 KB/s | 15,807 KB/s |
| `mode=app`（裝置自己持有 FAT） | 9,262 KB/s | 15,557 KB/s |

差別在噪音範圍內。之前「轉手令 FAT 變慢」的假設不成立 —— 因為 SD 從來沒進過那條路。

**其他**

- `calls=83 / sectors=8211`：64 KB 區塊之下 FATFS 每次 `disk_write` 已經帶 ~99 個 sector
  （multi-block 正常）。慢的一直是「區塊細」而唔係「冇 batch」。
- `STATUS storage` 的 `sd` 新增 `drv`（實際磁碟號）、`fr`（f_mount FRESULT）、`probe`
  （開機時真的開一次檔的 errno）、`drives`（每個 FatFS 磁碟的 FRESULT + 容量）——
  同類「掛錯卡」以後一眼看得出來。
- `statvfs()` 對 FATFS 回 `ENOTSUP`，所以容量對帳改用 `f_getfree` + `probe`。
- 板子預設改成 `SDIO.enable=1`、`SDcard.enable=1`（換韌體會重建 `/data`，不然 SD 又關掉）。

#### 7.16.1 順帶：64 KB bench 緩衝搬離 .bss（PSRAM 實測）

`s_sd_bench_buf[64 KB]` 一直係 `.bss`（`0x3fc9b600`，佔 `.dram0.bss` 109,360 B 的 58%），
而 SD 那幾條測試指令只在 `NC_ENABLE_TESTS` 才註冊。改成**按需配置**、預設內部 DMA：

```c
heap_caps_aligned_alloc(512, 64*1024, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
```

| 項目 | 之前 | 之後 |
|---|---|---|
| `.dram0.bss` | 109,360 B | **44,096 B** |
| 開機剩餘（內部） | 211,623 B | **276,959 B**（+65,336） |
| 最大連續（內部） | 139,264 B | **204,800 B**（+65,536） |

**PSRAM 可不可以放？實測給出答案：可以放，但慢 2～3 倍**

| 緩衝位置 | 寫 | 讀 | 建立 |
|---|---|---|---|
| 內部 DMA（預設） | 9,152 KB/s | 15,304 KB/s | 9,263 KB/s |
| **PSRAM** | **3,271 KB/s** | **7,011 KB/s** | 3,151 KB/s |

原因寫在 IDF 原始碼裡：`SOC_SDMMC_PSRAM_DMA_CAPABLE` **只有 ESP32-P4 是 1**，S3 的
SDMMC DMA 到不了 PSRAM，所以 `sd_host_check_buffer_alignment()` 直接回 `false`，
協議層改用內部 bounce buffer 再複製一次（`calls` 由 87 升到 170、每次帶的 sector 由
~94 跌到 ~97/65）。同理，任何真正要搬檔案的 SD buffer 都應該留在內部 RAM。

PSRAM 適合的是「唔經 SD／唔需要外設 DMA 讀它」的大塊緩衝（JSON/HTTP 暫存、影像、
純 CPU 計算）。`0xF012` 第二個 byte = 1 可以即時切去 PSRAM 做對照。

**「細內部 + 大 PSRAM」值唔值？（0xF019 SD_STAGE，源頭 128 KB PSRAM）**

| 內部 staging | 寫入 | 佔滿速 | memcpy 佔用 |
|---|---|---|---|
| 4 KB | 2,124 KB/s | 23% | 40.9 / 964 ms |
| 16 KB | 4,216 KB/s | 46% | 39.3 / 486 ms |
| 32 KB | 5,970 KB/s | 65% | 39.4 / 343 ms |
| 64 KB | **8,460 KB/s** | **92%** | 38.7 / 242 ms |
| （對照）64 KB 全程內部 | 9,152 KB/s | 100% | — |
| （對照）PSRAM 直接寫（IDF 8 KB bounce） | 3,271 KB/s | 36% | — |

結論：**PSRAM 代替不了那 64 KB 內部 RAM**。2 MB 的 PSRAM→內部 memcpy 固定約 39 ms
（≈52 MB/s），佔比由 4 KB 的 4% 升到 64 KB 的 16% —— 真正的差別在**每次寫入的 chunk 大小**，
唔係複製本身。4 KB 只有 23% 速度，而且比「整塊 PSRAM 直接寫」更差（IDF 自己用 8 KB bounce）。

⇒ 設計原則：內部 DMA 一次只需「一個 chunk」；chunk ≥ 32 KB 才有意義，64 KB 才接近滿速。
其餘資料放 PSRAM（128 KB / 1 MB 都可以），每次搬 64 KB 入內部再寫。

**更正（2026-11-07）：bench 迴圈的 `vTaskDelay(1)` 污染了 4K/16K 數字**

`0xF012`/`0xF014`/`0xF015`/`0xF018` 的計時迴圈每個 chunk 都 `vTaskDelay(1)`，
而 `CONFIG_FREERTOS_HZ=1000` → **1 tick = 1 ms**。4 KB chunk 寫 2 MB = 512 次 = 512 ms，
佔總時間 1,142 ms 的 45%。已經全部移除（計時迴圈內唔可以讓 CPU）。

| 項目 | 舊（有延遲） | 新（移除後） |
|---|---|---|
| FAT 寫 4K | 1,835 | **2,317** |
| FAT 寫 16K | 4,330 | **4,681** |
| FAT 寫 64K | 9,144 | **10,404** |
| FAT 建立 2 MB | 9,263 | **10,282** |
| raw 寫（MBR 空隙） | 9,538 | **10,282** |
| raw 讀 64K | 16,001 | 15,981（讀本來就冇延遲） |
| FAT 讀 4K / 16K / 64K | 5,159 / 11,162 / 15,695 | 4,930 / 10,716 / 15,557（變異） |

`0xF019 SD_STAGE` 本來就冇延遲，所以 staging 那組不受影響（2,124 → 2,189 屬變異）。
正確的比較是 **2,189（staging 4 KB，含 memcpy）vs 2,317（直接 4 KB）**，即複製成本約 5%。

**修正後的結論更清楚**：64 KB chunk 之下 raw 寫（10,282）同 FAT 寫（10,404）已經打平 ——
瓶頸純粹是卡本身，FAT 一層冇額外成本。

**1-bit 對照（同卡、同 40 MHz、`hardware.json` 的 `width` 1 ↔ 4）**

| 項目 | 1-bit | 4-bit | 倍數 |
|---|---|---|---|
| raw 讀 4K / 16K / 64K | 3,391 / 4,391 / **4,655** | 6,398 / 12,178 / **15,981** | 3.4× |
| raw 寫 | **4,073** | **10,282** | 2.5× |
| FAT 讀 2 MB | **4,678** | **15,604** | 3.3× |
| FAT 寫 2 MB | **4,021** | **10,459** | 2.6× |
| FAT 建立 2 MB | 3,918 | 10,282 | 2.6× |

**判讀**：1-bit @ 40 MHz 的理論上限是 40 MHz ÷ 8 = **5,000 KB/s**，實測讀 4,655 = **93%**
—— 即 1-bit 係**匯流排飽和**，卡本身仲有餘力。4-bit @ 40 MHz 理論 20,000 KB/s，實測讀
15,604 = 78%，**呢邊才是卡的天花板**。所以 1-bit 換 4-bit 拿到 3.3～3.4×（唔到 4×，
因為 1-bit 那側受制於理論上限)。

寫比讀慢（10,282 vs 15,981）係卡本身的 program 時間，兩種寬度都一樣。

註：切換寬度要先改 `ports/S3/ESP32-S3-N16R8/data/config/hardware.json` 的 `SDIO.list[0].width`
再換韌體（SD 只在開機掛載一次）。量完已改回 4。

### 7.17 2026-11-07（SD 當第二個 LUN：主機看到兩顆磁碟）

**為什麼不是 `NC-D5F4/sd/`**：FAT 冇 mount point 呢個概念。主機看到的是 MSC 交出去的
**磁區**，而 `NC-D5F4` 就是 flash data 分割區的全部磁區；要它裡面再出現另一個檔案系統，
等於一個 FAT 磁碟裡面放另一個 FAT 磁碟，協議層做不到。（§7.16 之前那個「看起來有」的
`/sd` 其實是別名到 flash 的 bug。）

**參考實作：CircuitPython 的 `CIRCUITPY_SDCARD_USB`** —— 同一個模型：`LUN_COUNT = 2`，
主機看到 `CIRCUITPY` + `SDCARD` 兩顆獨立磁碟（[issue #10965](https://github.com/adafruit/circuitpython/issues/10965)、
[TinyUSB MSC Dual LUN](https://docs.tinyusb.org/en/stable/examples/device/msc_dual_lun.html)）。
同一份 issue 亦記錄了 **macOS 對 LUN 1 的 probe 有坑**（RP2040 上完全不 probe；RP2350 正常）。

**實作**（esp_tinyusb 本來就支援 `TINYUSB_MSC_STORAGE_MAX_LUNS = 2`）

- `nc_store.h` 新增 `nc_store_sd_attach(card, mount_app, unmount_app, arg)`：main 做完
  `sdmmc_card_init()` 之後把卡交進來，store 負責「交給 host ↔ 收回」。
- 交出（usb）：`sd_vfs_unmount()` → `tinyusb_msc_new_storage_sdmmc()`。
  收回（app）：`tinyusb_msc_delete_storage()` → `sd_vfs_mount()`。
- 次序不可反：兩邊同時寫同一份 FAT 一定爛，所以**永遠只有一邊掛住**。
- 磁碟號每次都重新 `ff_diskio_get_drive()`（唔可以假設同一個）。

**實測（S3 + macOS 26）**

```
/dev/disk5  external physical   ← flash（NC-D5F4）
/dev/disk6  external physical   ← SD 卡（31.9 GB、FDisk_partition_scheme、DOS_FAT_32 "NO NAME"）
```

來回都通：

| 方向 | 結果 |
|---|---|
| 裝置 → 主機 | 裝置寫的 `/sd/bench.bin`、`/sd/stage.bin`（各 2 MB）出現在主機磁碟上 |
| 主機 → 裝置 | 主機寫的 `from_mac.txt` 在裝置收回後同一張卡上可見（Free 30,425 → 30,421 MB） |

**兩個實際坑**

1. `STATUS_SET file_mode` 切換會**等主機做完手上的 I/O**（macOS 在 Spotlight 索引時可以幾秒），
   原本 `nc4_file.py` 只等 2 秒 → 收不到 ACK（但切換其實成功了）。已改成等 ACK 最多 10 秒。
2. release 之後 macOS 偶爾留住舊的 mount（`Permission denied`）：
   `diskutil unmount force /dev/diskN` 再 `diskutil mount /dev/diskN` 就回來。

**現況**：開機預設交出（跟 flash 一樣），所以主機一插上就看到兩顆碟；`/sd` 在
`mode=usb` 時裝置端不可用（`drives` 會顯示 `fr=12`），claim 之後才掛回。

### 7.17.1 調校：速度、名稱、內部路徑

**速度（host ↔ SD，8 MB `dd`，重新掛載後無快取）**

| 方向 | 實測 | USB FS 理論上限 | 佔比 |
|---|---|---|---|
| 主機寫入 | 1,027 KB/s | 1,216 KB/s | 84% |
| 主機讀取 | 914 KB/s | 1,216 KB/s | 75% |

SD 卡本身有 10 MB/s，所以瓶頸 **100% 在 USB FS**（S3 只有 FS，沒有 HS PHY）。
`CONFIG_TINYUSB_MSC_BUFSIZE` 在 S3 的 Kconfig range 是 `64..8192` —— **8192 已經係上限**。

> 踩過的坑：改成 16384 會被 clamp 成 **512**，而 `tinyusb_msc_new_storage_spiflash()`
> 要求緩衝 ≥ WL sector（4096）→ 建立 storage 失敗 → **flash 碟完全唔出現**，裝置靜靜
> 回落 app 模式（log 只有一行 `建立 USB storage 失敗：ESP_ERR_NOT_SUPPORTED`）。已改回 8192。

**名稱**

SD 的 FAT 卷標由裝置寫入：**`NCSD-D5F4`**（規則同 flash 的 `NC-D5F4`：prefix + cID 後 4 碼；
使用者自己命名過就不覆寫）。修了兩件事：

1. `label_is_ours()` 只認 `NC-` 前綴 → SD 的 `NCSD-` 會被當成「使用者命名」而永不更新。
   改成按傳入的 prefix 判斷，並且「只有前綴」（cid 未定時寫下的）也視為自己的。
2. `sd_boot()` 原本排在 `node_identity_init()` **之前** → 當時 `s_cid` 還是 0xFFFF，
   卷標只寫成 `NCSD-`。已把身分初始化移到 SD 之前。

現在開機 macOS 直接掛成 `NCSD-D5F4`，唔再需要 `diskutil unmount force` 重掛。

**內部路徑**

- 掛載點集中定義：`NC_STORE_SD_MOUNT "/sd"`（`nc_store.h`），main 與 file_action 共用。
- **`FILE_QUERY` 支援 `/sd/…`**：app 模式下讀的是真值；主機持有時回 busy（唔會假裝有答案）。
  ```
  /sd/bench.bin     2,097,152 B  sha e609118b…   ← 裝置自己寫的
  /sd/from_mac.txt  44 B         sha 6bdbd872…   ← 主機透過 MSC 寫的
  ```
  `free` 對 `/sd` 回 0：`f_getfree()` 要磁碟號，而 VFS 唔會暴露；`size`/`sha` 才是重點。
- `STATUS storage` 的 `sd` 多了 `lbl`（卷標）與 `host`（主機持有中 = 1）。

### 7.18 2026-11-07（SD 設定收斂：只在 hardware.json 宣告一次）

`system.json` 的 `SDcard { enable, bus:{type,index} }` 已刪 —— 它是「SPI 與 SDIO 二選一」年代
的產物；SDSPI 路徑根本沒有實作，而 SDIO 的 `width: 1|4` 已經涵蓋「一線版本」，所以那個
bus 引用純粹是重複。`driver.json` 裡面那份死的 `SDcard`（enable=0）也一起刪。

現在 SD 跟 ETH 一樣**只宣告一次**：

```json
"SDIO": { "enable": 1, "list": [ { "freq": 40000000, "width": 4,
                                  "GPIO": { "sck": 7, "cmd": 6, "data": [15,16,4,5] } } ] }
```

程式側：`nc_sd_cfg_t` / `parse_sd()` 移除；`sd_boot()` 只看 `hw->n_sdio`（enable=0 時 n_sdio=0）。
掛載點固定 `/sd`（`NC_STORE_SD_MOUNT`）。

**`GPIO.data` 的次序是 D0,D1,D2,D3**（跟舊專案的 D3..D0 相反）

- 程式：`slot.d0 = e->d[0]; slot.d1 = e->d[1]; slot.d2 = e->d[2]; slot.d3 = e->d[3];`
- 實證：1-bit 模式（只用 D0）用同一份 config 跑出 4,655 KB/s —— 次序若反了，1-bit 會去用
  GPIO5 而完全不通（§7.16 的 1-bit 對照）。
- 所以 `[15,16,4,5]` = **D0=15, D1=16, D2=4, D3=5**。
- `STATUS storage` 新增 `sd.pins` 直接顯示這個對照，唔需要翻 config：
  `"pins":"CLK7 CMD6 D0=15 D1=16 D2=4 D3=5"`

順手修掉一個 JSON bug：`sd.drives` 之前是被引號包住的字串（裡面又有 `"`），整個
`STATUS storage` 回覆其實不是合法 JSON。已改成真正的陣列。

### 7.19 2026-11-07（main 的棧：把兩塊大緩衝搬離任務棧）

`main.c` 的靜態緩衝其實早就清得差不多（`.bss` 只剩 4,374 B，其中 4,096 是測試用的
`s_bench_pat`）。真正有問題的是**放在任務棧上的兩塊**：

| 緩衝 | 大小 | 原本住哪裡 | 現在 |
|---|---|---|---|
| NC4 回覆幀（`nc4_reply_t.frame`） | 2,615 B | 每個 handler 的區域變數 → decode 棧 | decoder 持有（**PSRAM**，每 decoder 一份） |
| SHA-256 讀取緩衝（`sha256_of`） | 2,048 B | 區塊內 `uint8_t buf[2048]` | 每次呼叫 `malloc`，用完即還 |

**為什麼一定要搬**：`FILE_QUERY` 之後 decode0 只剩 **256 B** 餘裕（5,120 B 的棧用了 4,864）。
一次深一點的呼叫就會爆。搬完之後：

| 項目 | 之前 | 之後 |
|---|---|---|
| decode0 峰值 | 4,864 B（剩 256） | **2,844 B（剩 1,252）** |
| decode1 峰值 | — | 1,184 B（剩 2,912） |
| decode 棧 | 5,120 | **4,096**（−1 KB × 2 核） |

回覆幀放在 decoder 上是安全的：同一個 decoder 一次只跑一個 handler（有鎖），而且它只被
CPU 讀寫、不經 DMA（CDC 是 memcpy 入 FIFO）。`STATUS sys` 新增 `rep_ps` 直接確認它真的在
PSRAM（目前 `rep_ps: 1`）。

**順手抓到的第二個問題：main 任務的棧幾乎見底**

`CONFIG_ESP_MAIN_TASK_STACK_SIZE` 是 2,560，實測 `main` 只剩 **424 B**（某些路徑 **56 B**）。
開機路徑（cJSON 解析 + store + 網絡 + TinyUSB）把它吃到 2,504。已改成 **4,096**，
現在剩 1,512 B。呢個唔係「省 RAM」，係**避免一次深呼叫就 panic**。

**代價／收益**：內部 RAM 幾乎打平（decode 棧 −2 KB、main 棧 +1.5 KB），
但兩個危險的餘裕（256 B / 56 B）變成 1.2 KB / 1.5 KB。

`STATUS sys` 亦加了三個 heap 數字（`h_int` / `h_dma` / `h_ps`）—— 以後講「搬去 PSRAM
有冇用」不用再靠估。

### 7.20 2026-11-07（棧深：由「採樣」改成「算 + 走遍」）

HWM 只覆蓋走過的路 —— 這個說法容易被聽成「不可預測」。其實呼叫是明確的，
問題在**用什麼方法**取得。兩個新工具：

**1. `tools/stack_depth.py`（靜態算）**

用 GCC 的 `-fcallgraph-info=su` 產生的 `.ci`（945 個、9,558 個函數）併成呼叫圖，
從任務入口算最壞路徑。

| 根 | 靜態最壞 | 實測 |
|---|---|---|
| `app_main` | 2,352 B | 2,056（開機）～2,584（運行中） |
| `nc4_bus_task_entry` | **1,408 B** | **2,944 B** ← 差很遠 |

**為什麼 decode 差這麼多（重點）**：handler 是**函數指標**（`entry.handler(ctx, f)`）。
在整份圖裡，`on_file_query` **一條入邊都沒有**，所有間接呼叫都變成指向
`__indirect_call`（2,431 條邊）。也就是說 decode 最深的那一段（VFS → FATFS → SDMMC）
在靜態圖上**不存在**。這不是「不確定」，是「這個方法看不到」。

**2. `tools/stack_cover.py`（走遍）**

既然看不到，就改成列舉：新加 `STATUS keys=cmds` 回傳已註冊的 37 條指令（含 owner），
工具逐條打一次，HWM 就覆蓋全部 handler —— 有限、可重複，不再是抽樣。

第一次跑就抓到問題：**`0xF003`（HUB_BENCH）會令板子重啟** —— 它會開兩個 task 跑 3 秒，
主機在它未完之前再打一條，等於同一個 static 狀態被兩邊同時用。測試指令，已整段跳過。

覆蓋結果（跳過測試/OTA）：**decode0 用 2,236／4,096（剩 1,860）、decode1 用 1,184**。
OTA 那 9 條不敢亂打，但今天十幾次 OTA 都在 4,096 的棧上成功 —— 實務上已覆蓋。

**結論**：靜態算得到「直接呼叫」的上界，間接呼叫要靠列舉；兩者合起來才是完整答案。
`tools/stack_cover.py` 之後每次改 handler 都可以重跑一次。

### 7.21 2026-11-07（指令是怎樣被支援的；加一條指令要幾多資源）

**流程（一條指令從進來到執行完）**

```
CDC ISR / UART task
  └ nc4_bus_push()        插槽（CDC 4×256 B、UART 4×1,024 B）
      └ decodeN 任務（core N，4,096 B 棧）
          └ 取插槽 → 抄入該通道的 parser ring（CDC 4,192 B、UART 1,024 B）
              └ nc4_parser_feed：找 SOF、驗 CRC32、跳過垃圾
                  └ parser_dispatch
                      ├ ADDR 過濾（廣播，或 = 我的 cID）
                      ├ decoder_lookup（線性掃 ≤48 格）
                      └ decoder_lock → handler(ctx, frame) → unlock
```

- **零複製**：`frame.data` 直接指向 parser ring，handler 回傳後失效。
- **一個 decoder、一把鎖**：decode0/decode1 是兩個 worker，但 handler 執行是**序列化**的
  —— 第二核平行的是「解析」，不是「執行 handler」。
- 回覆：`reply_open()` 拿的是 **decoder 持有的那一塊**（`NC4_REPLY_FRAME_MAX` = 2,615 B，
  在 PSRAM），不在任務棧上。

**4 KB 指令夠不夠？分通道**

| 通道 | parser 緩衝 | 可收的最大 payload | 4,096 B 指令 |
|---|---|---|---|
| CDC | 4,192 B | 4,192 − 9 − 4 = **4,179 B** | ✅ 收得下 |
| UART | 1,024 B | **1,011 B** | ❌ **靜靜丟棄**（`total > parser->cap` → `start += 1`、`n_bad_hdr++`、節流警告） |

回覆上限是 decoder 的 2,600 B（`NC4_REPLY_JSON_MAX`）。所以「4 KB 指令」在 CDC 上完整可行，
在 UART 上不行 —— 要就改 `system.json` 的 `links[UART].region`（plan 會跟），要就唔好走 UART。

**加一條指令要幾多資源：0**

- 指令表是**固定陣列**：`nc4_entry_t table[48]`，每格 `cmd(2) + handler(4) + owner(4)` = 12 B，
  整個 decoder 約 600 B，建立時一次過配置。
- 每加一條只佔**陣列裡面的一格**，不會新增任何緩衝、不會新增任務、不會新增棧。
- 唯一的成本是那條 handler **執行時**用到的棧（跟其他 handler 共用 decode 的 4,096 B），
  以及它自己 malloc 的東西。
- 上限 48 格（測試映像 37 條、正式映像 16 條）；滿了會 `ESP_LOGE` 並註冊失敗。

**設計上「怪」的地方（老實講）**

~~兩個 decode 任務共用同一個 decoder，所以 handler 永遠不會並行~~ →
**已於 §7.26 改成每個核心一個 decoder**（指令表仍然只有一份、唯讀）。

### 7.22 2026-11-07（Action 管理器：統計 → 一次配置 → 封存）

**問題**：指令表以前是 decoder 內部寫死的 `table[48]`，各模組用 `on_owner()` 逐條塞。
48 是魔術數字；滿了只會靜靜失敗（真的發生過：STATUS_SET / FILE_QUERY 完全冇反應）。

**改法**：模組**宣告**自己的 `const` 表（放 flash），管理器在開機時統計總數，
**一次 malloc 剛好大小**、填入、按 cmd 排序、封存。

```
core   5 條 ┐
bench 10 條 ┤
test  11 條 ├─ nc_action_init() → 統計 37 → malloc(37 × 12 = 444 B) → 排序 → 封存
ota    9 條 ┤
file   2 條 ┘
```

| | 之前 | 之後 |
|---|---|---|
| 表格 | `.bss` 固定 48 格 = 576 B | heap **444 B**（剛好 37 格） |
| 上限 | 48（魔術數字） | 無 —— 加一行就自動變大 |
| 查找 | 線性掃描 | **二分搜尋**（已排序） |
| 滿了 | 靜靜失敗 → 現在會 log | 不會發生；重複 cmd 會 `ESP_LOGE` 並合併 |
| 開機內部 RAM | 268,895 B | **269,031 B**（+136） |

**形狀**：
- `nc_action_table_t {svc, list, count}`，每個模組一個（`nc_ota_action_table` 等）。
- `main` 只負責列出「有邊幾張表」（5 行），統計／配置／排序全在管理器內。
- `nc4_decoder_on*()` 保留簽名但回 `ESP_ERR_NOT_SUPPORTED` —— 表是靜態的，唔應該執行期改。
- `nc_action_find()` 二分搜尋；`STATUS keys=cmds` 直接遍歷排序後的表。

**為什麼不會碎片**：整個生命週期只有一次 `malloc`、永不 `free`、永不 `realloc`，
大小由「所有表的總和」決定 —— 加指令只會令這唯一一次配置大一點。

驗證：37 條（core 15 / test 11 / ota 9 / file 2）；FILE_QUERY、0xF014、STATUS 全部正常。

**驗證（Action 管理器改完之後）**

`STATUS keys=cmds` 現在附自我檢查：

```json
"verify": {"n":37, "unsorted":0, "lookup_bad":0, "null_fn":0, "bytes":444}
```

`lookup_bad: 0` = 每一條都查得回自己（二分搜尋與表一致）；`unsorted: 0` = 排序正確。

| 類別 | 指令 | 怎樣驗的 |
|---|---|---|
| 核心查詢 | 0x1005 / 0x1016 / 0x1101 / 0x1105 | 剛才逐條打，全部有回應 |
| 檔案 | 0x1103 / 0x2005 | 剛才逐條打（claim/release、FILE_QUERY 回正確 sha） |
| OTA 查詢 | 0x2206 / 0x2210 / 0x2218 / 0x221A | 剛才逐條打 |
| OTA 寫入 | 0x2201/02/03/05/20 | 今日 20+ 次真實 OTA 都成功 |
| SD bench | 0xF012–0xF019 | 今日實測（有速度數字，見 §7.16） |
| CDC bench | 0xF00D / 0xF011 | 今日實測（0xF00D 缺參數會回 err，dispatch 正常） |
| 其餘測試 | 0xF001/03/07/08/0A/0B/0C/0FE、0x1811-13 | **未逐一執行**（會開 task／跑數秒）；其中 0xF003 有問題 |

**已知問題：`0xF003`（HUB_BENCH）會令板子重啟** —— 單獨打也一樣（不是重疊造成的）。
它會開兩個 4 KB 任務跑 3 秒；懷疑是 hub_w/hub_r 的棧或 hub 內部 assert。測試指令，
不在產品路徑上，先記錄未修。

### 7.23 2026-11-08（開機階段拆出來：boot.c 管順序／計時／政策）

`app_main` 以前是一支 420 行的直落函數，所有階段靠註解分段；「邊一步失敗會點」
散落在各個 `if` 裡面，出事之後冇一個地方可以一眼看到跑到邊。

現在：**順序變成資料**。

```c
// main.c
static const nc_boot_phase_t phases[] = {
    { "banner+nvs", ph_boot },      { "storage+cfg", ph_storage },
    { "hardware",   ph_hardware },  { "declare",     ph_declare },
    { "commit",     ph_commit },    { "start",       ph_start },
    { "usb",        ph_usb },       { "channels",    ph_channels },
    { "account",    ph_account },
};
(void)nc_boot_run(phases, NC_BOOT_COUNT(phases));   // boot.c
```

- `boot.c`：只負責跑 + 計時 + 記錄（**零硬體知識**）。失敗唔會自動停 —— 政策留給呼叫者。
- `main.c`：每個階段一支 `static esp_err_t ph_xxx(void)`，內容同以前一樣。
- 加一步 = 表加一行；唔需要再記住「它應該放喺邊」。

**實測（開機一行睇完）**

```
boot 摘要：9.66 | 126.92 | 0.33 | 10.45 | 0.76 | 5.39 | 52.01 | 1.81 | 0.19 ms（9 個階段）
           banner  storage  hw   declare  commit  start   usb   channels account
```

最大的兩塊：`storage+cfg` 126.9 ms（flash 掛載＋config 解析）、`usb` 52.0 ms（列舉）。
總共約 **207 ms**。

**順手發現的一件事**：`app_main` 尾部那條 `for(;;)` 心跳迴圈被「account」階段吞了，
所以 `boot[9/9]` 永遠唔會印 —— 現在明確搬去階段之後（佢唔係階段，永遠唔返回）。

**未做**：階段實作仍然住喺 `main.c`（因為佢們共用 20+ 個 static）。下一步可以逐個搬去
`boot.c`，但每次都要連同它用到的 static 一齊決定歸屬，所以分開做。

### 7.24 2026-11-08（hardware.json 的 ETH 真的接上線；修 config 層三個潛在坑）

**起點**：`hardware.json` 的 ETH 段一直是裝飾品 —— 腳位在 `main.c` 寫死成
`#define ETH_MDC_GPIO 31`，`ph_hardware()` 也無條件啟動 ETH。兩邊數字剛好一樣，
所以「改了 JSON 沒反應」不會被發現。

**改法**：ETH 跟 SDIO 一樣進 `nc_hardware_cfg_t`，由 `nc_cfg_apply_hardware()` 解析；
`main.c` 只留一組**內建值**做 fallback。

| | 之前 | 之後 |
|---|---|---|
| ETH 腳位 | `main.c` 的 `#define`（唯一來源） | `hardware.json` 的 `ETH{}`；`#define` 只在「config 冇寫 ETH 段」時用 |
| `ETH.enable` | 不存在（有 ETH 就一定開） | `0` = 唔建立 netif、唔宣告 TCP 通道（log 寫 `want=0`） |
| 改 JSON | 完全冇效 | 重開機即生效 |
| 缺檔／壞檔 | （無此概念） | `present=0` → 用內建腳位並印 `ESP_LOGW`，板子仍然上得了網 |

**`present` 與 `enable` 是兩件事**（刻意分開）：
`present=0` = config 沒講 → 用內建值（fail-open，避免一個壞 JSON 就把有線網弄死）；
`present=1, enable=0` = 用戶明確關閉（fail-closed）。型別錯一律當「沒講」，不會被誤讀成「關閉」。

**順手修掉的三個坑**（都是「看起來正常，換個呼叫端就爆」）：

| 坑 | 症狀 | 修法 |
|---|---|---|
| `nc_cfg_apply_hardware()` 冇 `memset(st)` | `s_hw_stat` 是 static 所以看不出來；host test 用棧變數就拿到垃圾計數 | 跟 system／tasks 一致，入口清零；另補 `root` 不是 object → `bad_json` |
| `get_str()` 把型別錯記成 `defaulted` | STATUS 上「打錯字」與「冇填」分不出來，違反檔頭自己寫的規則 | 型別錯 → `invalid`，只有「冇寫」才是 `defaulted` |
| SDIO 的 GPIO 上限寫死 48 | P4 有 GPIO 52（MDIO 就在用）；P4 的 SDIO／ETH 一填 >48 就靜靜變 -1 | 改用 `NC_CFG_GPIO_MAX = 54` |

**同時清掉的過期敘述**（會誤導下一個人）：

- `main/CMakeLists.txt`：寫「hardware.json 沒有 embed、firmware 沒讀它」→ 實際有 embed，只是只有 ETH/SDIO 會被讀。
- status §3：寫「system.json 只讀 cID、hardware.json 尚未接線」→ 早已不是。
- `tools/board.py` 的 schema 用 `debug_level`，實際鍵是 `log_debug_mode` → `board.py check` 永遠有 3 個假警告（現為 0 error、0 warning）。
- `ports/P4/.../system.json` 仍留著 7.18 已刪的 `SDcard` 段（當時只刪了 S3）。

**意外的收穫：P4 與 release 建置本來就是壞的**

這次為了編 P4（上一次 P4 建置是 11-07 00:05、commit `35f0e51`，即 SD 改動之前）才發現：

| 問題 | 症狀 | 修法 |
|---|---|---|
| SD 段被包在 `#if !CONFIG_IDF_TARGET_ESP32P4`，但 STATUS／`uart_owner_init()`／`ph_storage()` 照樣用 `sd_hw()`／`sd_boot()`／`s_sd_*` | P4 **編不過**（6 個 `-Werror`：implicit declaration、undeclared） | SD 段移出晶片 guard —— SDMMC 兩顆晶片都有，P4 這塊板只是 `SDIO.enable=0`；用 config 擋，唔用晶片擋 |
| `-Wl,--wrap=sdmmc_*` 無條件加，但 `__wrap_sdmmc_*` 的定義在 `#ifdef NC_ENABLE_TESTS` 裡 | **release 映像 link 失敗**（`undefined reference to __wrap_sdmmc_write_sectors`）。之前的 build 目錄剛好帶著 `NC_ENABLE_TESTS=ON` 的 cache，所以一直沒撞 | `--wrap` 收窄到 `if(NC_ENABLE_TESTS)`：包住那些 sector 的是 `0xF012` 的測試指令 |
| `esp_ptr_external_ram()` 靠別的標頭間接引入 | P4 缺宣告 | 明確 `#include "esp_memory_utils.h"` |
| `sd_bench_buf_get()` 在 release 從未被呼叫 | `-Wunused-function`（P4 先爆） | 整塊 bench 緩衝包進 `#ifdef NC_ENABLE_TESTS` |

> 教訓與 §7.20 同一個：**「上次編得過」不代表現在編得過**。這次 P4 有 2 天沒建置，
> 兩個回歸都是「一方改動、另一方沒驗」。之後每次動 `main.c` 都應該兩邊各 build 一次。

**驗證**：

| 建置 | 結果 |
|---|---|
| S3 release（tests OFF） | ✅ 0 warning，**0x70a70（450.6 KB）** |
| S3 tests ON | ✅ 0 warning，0x77220（476.5 KB） |
| P4 release（tests OFF） | ✅ 0 warning，**0xb6460（729.1 KB）**（上一顆 11-07 的 0xa5530／661 KB 少了 SD／Action／boot 全部改動，+0x10F30） |

`tools/hosttest/run_all.sh` 8/8（`cfgstruct_test` 新增 38 項、合共 **93 項**：
ETH 的缺段／正常／明確關閉／型別錯／未知鍵，以及兩塊板**真的出廠 hardware.json**
零 invalid、零 unknown）；`python3 tools/board.py check` 0 錯誤、0 警告。

**未做**：`PIN/SPI/I2C/I80/UART/I2S/PWM/ENC/XL9555` 仍然只有「認得這個鍵」；
preset/merge 與 arena→PSRAM 見 [ports-layout.md](../03_notes/ports-layout.md) §4。
**P4 只在 build 層驗過**（板子不在手邊），ETH 改由 config 決定的行為要上板確認：
開機應見 `hardware: eth=開 mdc=31 mdio=52 refclk=50 IP101@1` 與 `ETH started (... 來源=hardware.json)`。

### 7.25 2026-11-08（緩衝區貼身化：UART −15 KB、測試回覆幀 −2.6 KB 棧、雙核隔離量測）

**目標**：每個緩衝都要有實測依據（不再「先給大」）；UART 照 CDC 的形狀；雙核互不干擾；
吞吐不得退步。全部在 S3 上以 [buf_probe.py](../../tools/bench/buf_probe.py) 量測。

**先抓到四件「看起來正常、其實在燒資源」的事**

| # | 問題 | 證據 | 修法 |
|---|---|---|---|
| 1 | UART 的 `uart_read_bytes(cap, portMAX_DELAY)` 會**等收滿 cap** 才返回（IDF 是 `while(length)` 迴圈） | 送 1 幀 77 B → `rx` 永遠 0 | 改成「阻塞等第一個 byte → 搬走環裡已有的」＝ CDC 的語義 |
| 2 | `test_action` 的回覆幀仍是 **2,615 B by-value struct**（7.19 只搬了 main.c 那份） | 單一條 `0xF00C` → decode0 HWM 2,580 → **364**；4 KB 洪水時只剩 **124 B** | 改用 `nc4_decoder_reply_buf()`（PSRAM） |
| 3 | UART 的環是「照抄 CDC 再放大」：slot 4×1,024、RX 4,096、TX 8,192 ＝ **16.4 KB** | 實測 `max_read=246`、slot 峰值 **1**、`slot_full=0` | 全部貼身（見下表） |
| 4 | 測試指令由 handler 直接寫 UART：揸住 decoder 鎖 → decode1 不能消費 → 溢位 | 200 幀×77 B 只收到 62/200 | 新增 `0xF00E UART_STREAM`（獨立 task） |

**尺寸（前 → 後）**：UART slot 4×1,024→**4×256**、RX ring 4,096→**1,024**、TX ring 8,192→**1,024**、
`uart.rx` 棧 4,096→**1,536**（實測 888）、`cdc.rx` 1,536→**1,280**（實測 936）、
decode0/1 4,096→**3,072**（全 handler 走遍 2,232，剩 840）、main 4,096→**3,072**（實測 2,120）、
`nc_log` 3,072→**2,560**（實測 1,804）。CDC region 4,192 **不動**（OTA 的 4,096 chunk 需要），
CDC slot 4×256 **不動**（已經是 1 KB）。
單項合計 **約 −19.7 KB**（開機實測 +8.5 KB，差額來自 FATFS/MSC 等非本次項目）。

**判「夠快」用達標率**（實測 ÷ 物理上限；方法見 [measurement-method.md §4](../02_guides/measurement-method.md)）：UART 98–100%、CDC TX ~85–100%、CDC RX ~96%、4 KB 幀 ~95%；指令 245/s 只有 ~25% 的理論上限，但單條 1.08 ms 已夠用，不是瓶頸。

**不降性能**（前後各 3 次）：UART 500×16 B 172→**161–166 ms**、200×64 B 220→**169–178 ms**、
100×256 B 339→**294–301 ms**（全部 `lost=0`，≈90 KB/s＝921600 baud 的 98%，在線速上限）；
CDC RTT 1.084→**1.07–1.13 ms**；CDC TX 1 MB 1.025→**1.024 s**；CDC RX 500×256 **500/500 不變**。

**雙核獨立**：兩條 bus 的 `remote`（跨核 kick）都是 **0**；UART 400×64 B 在 core0 狂打
STATUS（108 條、p50 2.29 ms）時由 339.9→**334.9 ms（−1.5%）**。殘留耦合是**共用一個
decoder**（handler 執行序列化）—— 反映在回覆延遲，不影響 UART 吞吐；per-core decoder
仍是未做項（§7.21）。

**soak 與 CRC 追查**：UART 在滿載混合 soak 偶發 `crc_err`。六輪對照排除了插槽（`slot_full=0`）、parser、環容量（RX 1 KB→2 KB 照樣出現）；真兇是 `ncm` 測試任務與 `uart.rx` **同優先級**（都是 3）→ 10 ms/tick 時間切片剛好壓過 1 KB 環的 11 ms。ncm 降到 prio 2 後，事件率由 ≈1/900 降到 **≈1/3,150 循環**（30 分鐘、4,460 循環、2 次；每一輪 300 幀都收齊，沒有真的掉幀）。殘留那次已排除緩衝因素，下一步是數 RX FIFO overrun。規則：**同核的租戶任務不得與 producer 同優先級**。

**靜態分區**：`s_entries`（plan 宣告）64→16 格、`s_buses` 8→4 格，合計 **−3,136 B**；
開機內部 heap `287,383 → 290,519`（正好 +3,136），`STATUS mem` 顯示 `decl=4 fail=0`、
兩條 bus 都在。滿了會回錯並印帳，不會靜默。

**未做／取捨**：CDC 4 KB 連續洪水仍受 4 格插槽限制（74/100，與改動前相同；OTA 有流控）；
UART 仍然**只收不回**（`send=NULL`，所以 TX ring 只留 1 KB；要回覆得先接 `uart_send()`）；
IO7 同時是 SD CLK 與 UART 迴路 TX，兩者不能同時用（需要換腳位）。
細節與量測表：[buffer-tightening.md](../03_notes/buffer-tightening.md)；下次照著跑的流程：[measurement-method.md](../02_guides/measurement-method.md)。

### 7.26 2026-11-08（每核一個 decoder：接收與發送都不再共用一把鎖）

**問題**：兩個 decode 任務共用**同一個** `nc4_decoder_t`，handler 執行由那一把鎖序列化
——一條 CDC 指令在跑，core1 的 UART 指令只能等（§7.21 把它列為「設計上怪的地方」）。

**改法**：每個核心一個 decoder（`s_decoder[2]`）。decoder 只管「執行與回覆」的狀態：

| 每個核自己的 | 全程序共用（唯讀） |
|---|---|
| 執行鎖（`lock`） | 指令表 `nc_action`（排序後的唯讀陣列，`nc4_decoder_lookup` 直接查它） |
| 回覆幀（2,615 B，PSRAM，每核一份） | 協定常數／CRC |
| 位址過濾狀態（cid、master_cid、dropped） | parser 的**每個 bus** 仍然獨立（本來就是） |

接線：`nc4_bus_add()` 依 bus 的核心取 decoder（CDC→core0、UART/TCP→各自核）、
WS→core0（httpd 在 core0）、UDP→core1（udp task 釘在 core1）；
`SET_MASTER` 同步到**所有** decoder（回覆位址必須一致）。指令表不用複製。

**唯一需要另外保護的**：OTA 是跨指令的狀態機（`s_ota`）——整組用一把 mutex 串起來
（`OTA_GUARD` wrapper），其他 handler 不受影響。test_action 的 bench statics 仍是測試專用，
跨核同時打同一個 bench 本來就不安全（0xF003 已知會重啟，§7.22）。

**並行性驗收**（新測試指令 `0xF00F UART_INJECT`：把任意 NC4 幀寫進 UART → 迴路 → decode1 執行）：

| 情境 | 結果 |
|---|---|
| core1 被 `0xF001 DEV_BENCH`（3,000 iter ≈ 280 ms）**完全佔住** | 同期 50 條 ping 在 core1 上一條都沒被處理（rx=0 @ 277 ms） |
| 同時間 core0 的 CDC RTT | **1.17 ms**（閒置 1.13）→ 不受影響 |
| 20 條指令排隊的吞吐 | **1.21 ms/條**（改動前 1.26） |
| UART 吞吐／CDC TX | 341.7 fps ／ 0.97 MB/s（與改動前相同） |
| 跨核 kick（`net.bus[].remote`） | 兩條 bus 都是 **0** |

**代價**：+2,615 B PSRAM（第二個回覆幀）、內部 heap −240 B、OTA 多一把 mutex。

**順帶發現（記憶體帳要更新）**：用乾淨 sdkconfig 重建後，映像由 489 KB 變 567 KB、內部 heap
由 290,479 變 271,911 —— 追下去是 **IDF 6 把 WiFi 的 binary blobs 整包 link 入 S3 映像**：
`CONFIG_ESP_WIFI_ENABLED` 是沒有 prompt 的符號（S3 `default y`），寫 sdkconfig、加 Kconfig
`depends`、在 CMake 用 normal variable 覆蓋，三種方法都被 IDF 蓋回（實測）。它用 linker
fragment whole-archive 拉入，所以即使 `CONFIG_NETCORE_WIFI=n`（無任何引用）也照樣進映像。
→ 帳面更正：S3 映像 **+75 KB flash、−18 KB 內部 RAM**；`NETCORE_WIFI=n` 保證的是
「不呼叫 esp_wifi_init」（runtime heap 0），不是「不 link」。文件已同步（§1、§7.1 F、
[memory-budget.md](../03_notes/memory-budget.md)）。

**量測時發現的坑（重要，含一次自我更正）**：CDC RX 合成洪水（2,000×256 B）在
「per-core 版本」量到 1,711 fps、在「舊的單 decoder 版本」量到 1,827 fps（−6%）。

- 先做歸因實驗：把新程式碼**只建一個 decoder** → 仍是 1,710 ⇒ 不是 per-core 架構造成的。
- 再試 `-falign-functions=64`：量到 1,772–1,789（回春 4%）。**但後來檢查發現那個 build
  的映像大小與未對齊版完全相同（0x8a8c0），代表旗標根本沒有套用到（IDF 的 toolchain
  會覆蓋 `CMAKE_C_FLAGS`）** —— 那 4% 是 **flash 與 flash 之間的量測變異**，不是對齊效果。
- 結論要保留不確定性：**同一個 binary 的數字很穩（±0.5%），但「換一次 OTA／重新列舉 USB」
  可以差到 4%**。所以 −6% 裡有多少是真的、多少是列舉變異，目前不能下定論；
  唯一確定的是**不是 decoder 的接線**（單 decoder 對照同樣慢）。
- 要再往前一步：把熱路徑（`nc4_parser_feed`／dispatch）放 `IRAM_ATTR` 做 A/B，
  並且**每次都量同一顆 binary 三次**才算一組。這也寫進
  [measurement-method.md §7 陷阱 11](../02_guides/measurement-method.md)。

### 7.27 2026-11-08（發送／轉寄路徑：今天的行為與下次的設計）

> **本節是當日早上的結論**；同日晚上 §7.28 已把 6.1／6.2／6.3／6.4 落地（UART 會發、
> link 出口與 router 轉寄已實作、回覆超限不再截斷）。下面的「未實作」保留作歷史對照。

使用者問「轉寄 4 KB 夠不夠？PSRAM 會不會中斷？要不要 DMA？是不是一定要等送完？」——
答案整理成 [tx-path-design.md](../03_notes/tx-path-design.md)。摘要：

| 通道 | 今天「交出去」的緩衝 | 要不要等送完 |
|---|---|---|
| CDC | TinyUSB FIFO **4,096 B**（>回覆上限 2,615） | **不用**（memcpy 進 FIFO 即返回；線路時間與下一指令重疊） |
| UART | `send = NULL` | 根本不發 |
| TCP（P4） | socket sndbuf **5,760 B** | **>5,760 B 要等**（8 KB 幀一定阻塞到對端 ACK） |
| 轉寄 | **未實作**（router 只有 `line → core`） | — |

- 「分三批」不會解放流水線：`frame.data` 指向 parser 環，handler 返回前不能失效。
  要解放只能 **copy 進目的 ring**（µs）或 **pin 插槽**。
- S3 **不需要** 8 KB：CDC 4,192／UART 1,024 已經對得上「命令小包、OTA 4 KB」；8 KB 只發生在 P4 TCP（16,410 region＋8×8,205 插槽）。
- DMA：UART **沒有 TX DMA**、CDC FS 沒有、P4 ETH 有；DMA 不減少緩衝需求，只改變誰排空。
- 回覆超 2,600 B 目前是**靜默截斷**（`reply_send`／`reply_json`）→ 列為要修的缺陷。

### 7.28 2026-11-08（發送路徑落地：回覆超限、link 出口、router 轉寄、UART TX）

**背景**：§7.27 的四個問題。當日把「低風險那幾項」做完，並且上板驗證。
細節與取捨：[tx-path-design.md](../03_notes/tx-path-design.md)。

| # | 項目 | 做法 | 驗收 |
|---|---|---|---|
| 6.1 | 回覆超 2,600 B 不再靜默截斷 | `reply_send` 改回合法錯誤物件 `{"err":"reply_too_big","need":N,"cap":2600}`；`reply_json` 唔再 copy 落去（避免越界） | 上板 `0xF01A 3000` → 收到該物件；`2600` → 原樣（2,602 B 幀） |
| 6.3 | **`nc4_link` 出口登記表**（新檔案） | 名字 → write fn；`nc4_link_send` = 整幀交出去，成功計 `frames/bytes`，短送／錯誤計 `drops`（**不能重試**：來源緩衝即時失效） | hosttest `link_test` 8 case；上板 `0xF01B FWD CDC` → 主機真的收到轉寄幀 |
| 6.4 | **router `out` 支援 link 轉寄** | `nc4_route_t` 存完整 out；`nc4_router_links()` 濾 `decodeN`／自我／重複；`parser_dispatch` **先轉寄、後本地 dispatch**；開機做 link 稽核 | 上板：`CDC out=["decode0","UART"]`，送 1 條 PING → `LOOP_STAT rx` **+2**（本地＋UART 迴路回來） |
| 6.2 | UART TX 接上（沿用 1 KB 環，**零 RAM**） | `uart_send` = 整幀 `uart_write_bytes`（阻塞到排空） | 上板（暫時關 SD）：`0xF01B FWD UART` → `ESP_OK`，`frames 9 / bytes 175 / drops 0` |
| — | **`make.py flash --tests` 會燒錯映像** | `flash()` 冇把 `tests` 傳給 `_idf_args()` → 先建測試版、`app-flash` 時又重編成 release 才寫入。已修 | 今天實際踩到（log 由 0x78590 變 0x71d30） |
| — | **重複指令碼行為不確定** | 原本 qsort 之後 dedupe，相等 key 次序冇保證 → 同一 cmd 在兩顆 binary 可以是不同 handler。改成填入時**先到先得＋`ESP_LOGE`** | 今天真的撞到：0xF012／0xF013 已被 SD bench 佔用 → 新測試指令改用 **0xF01A／0xF01B** |

**跨核轉寄的副作用（已處理）**：CDC／TCP 的「一幀分多個 chunk 寫」以前只在單核成立；
現在 `routes[].out` 可以令 core1 送 CDC／TCP，兩個核的 chunk 會交錯成兩條壞幀。
→ `cdc_send`／`tcp_nc4_send` 各加一把**整幀 mutex**；`s_tx_reply` 的寫入移到 critical
section（另一個核的 log 才看得到）。log 路徑**唔攞鎖**，所以 log 永遠唔會卡回覆。

**上板量測**（S3、tests 映像；暫時 `SDIO=0` 讓 GPIO7 做 UART 迴路，測完已還原）
- 直接 link：`0xF01B FWD UART`（21 B）→ `{"link":"UART","len":21,"err":"ESP_OK","frames":3,"bytes":74,"drops":0}`；`LOOP_STAT rx` 0 → 2。
- router：`CDC → ["decode0","UART"]`，主機送 1 條 21 B PING → `rx` 由 2 → 4（本地 1 ＋ 迴路 1）。
- 統計：`links.UART frames 9 / bytes 175 / drops 0`；UART bus `frames 12 / crc_err 0 / bad_hdr 0`。
- 開機稽核：`轉寄：CDC → UART ok`、`轉寄：1 條可用、0 條冇出口（出口登記 2 個）`。
- 還原後：`轉寄：0 條可用…`、`UART 測試迴路唔啟動：GPIO7/8 已經係 SD 的 clk/cmd`（與改動前一致）。

**大小**（同一棵樹、release）
| 建置 | 前 | 後 | 差 |
|---|---|---|---|
| S3 release | 0x70e80（451.6 KB） | **0x71d30（455.3 KB）** | **+3,760 B** |
| S3 tests | — | 0x78580（481.4 KB） | 含 0xF01A 的 4,097 B 測試緩衝 |
| P4 release | 0xb6460（§7.24） | **0xb7b60（734.8 KB）** | +5.8 KB（含 §7.25／7.26，不能全記在本次） |

靜態 RAM 約 **+1.6 KB**（link 表 288 B＋router out 名稱 512 B＋開機路由 JSON 768 B）；
tests 映像另有 4,097 B 的 `0xF01A` 緩衝。

**測試**：`bash tools/hosttest/run_all.sh` **9/9**（新增 `link_test`，`router_test` 加 out 的
9 個 case）；S3／P4 零 warning；上板 OTA 兩輪（含一次配置切換與還原）。

**仍未做**：UART 環 4,192（+3.2 KB，等決定）；轉寄滿了的政策（跟各 transport）；
forward-only route；環狀拓撲；OTA flash 停頓對 `uart.rx`。見
[next-steps §6](next-steps.md)。

### 7.29 2026-11-09（共用緩衝池、跨核轉寄、PSRAM 實測）

**背景**：§7.28 之後，使用者要把「每條線自己一份緩衝」收斂成共用 pool，並且問
「PSRAM 到底可不可行」。這節只記落地與量測；設計與取捨在
[buffer-pool.md](../03_notes/buffer-pool.md)。

| # | 項目 | 做法 | 驗收 |
|---|---|---|---|
| 7.1 | **`nc_pool` 共用緩衝池**（新檔案） | 三個固定 size class（small 1 KB／bulk 4 KB／forward 4 KB）＋ descriptor（state／src_link／refcnt／gen）；`portMUX` 保護 free list；`nc_pool_alloc/commit/retain/release` | 上板 `STATUS mem.pool`：small 1024×8、bulk 4160×3、forward 4160×2；`init=1`、`fails=0` |
| 7.2 | **`nc4.pool` 設定** | `system.json` 的 `nc4.pool[]`：name/size/count/where/enable；開機 `ph_pool` 一次配置；`where=psram` 可選 | S3／P4 system.json 已加；預設全 internal；P4 forward 8,208 |
| 7.3 | **跨核轉寄 queue** | `parser_forward()`：目的核 ≠ 來源核 → 借 forward slot、copy、入目的核 queue（深度 8）、`nc4_bus_kick_core()`；目的核 `nc4_fwd_poll()` 送完 release | 上板 CDC→UART：6 幀 → `fwd.core1.err=6`、`links.UART.drops=6`、`forward.peak=1`、`fails=0`（UART driver 未開，見下） |
| 7.4 | **`0xF01C MEM_BENCH`** | 量 internal／PSRAM 的 memset／read／copy MB/s＋`msync` µs | 見下表 |
| — | **PSRAM 可行性** | 實測 21–33 MB/s（不是 160）；38.4 KB 一幀 copy 1.83 ms | 60 fps 下一次 copy 11%、3 passes 33%：可行但要預算 |

**上板量測**（S3、tests、無 flash 活動；`0xF01C 256 4`／`1024 4` 結果一致）

| 區域 | 大小 | memset | read（32-bit） | copy | msync（dirty） |
|---|---:|---:|---:|---:|---:|
| internal | 32 KB | 483–507 MB/s | 42–51 MB/s | 133–252 MB/s | — |
| PSRAM | **16 KB** | 212 MB/s | 52 MB/s | **152 MB/s** | 316 µs（cache-hot） |
| PSRAM | 64 KB | 29 MB/s | 30 MB/s | **20 MB/s** | 521 µs |
| PSRAM | 256 KB／1 MB | **33 MB/s** | **32 MB/s** | **21 MB/s** | **515 µs** |

- 38.4 KB frame（整幀 streaming）：PSRAM 寫 1.16–1.32 ms、copy 1.8–1.9 ms、read 1.28 ms、msync 0.4–0.5 ms；
  internal copy 0.15–0.3 ms。
- **修正**：16 KB 的 152 MB/s 是「同一塊重複 copy」的 cache-to-cache；`0xF01D` 量到新鮮 40 KB
  分塊 copy 只有 **16 MB/s**（full 12），tiling 只快 1.3×，因為每個 byte 仍要寫入 PSRAM。
- 分塊的真正好處是 bound latency（9.6 KB flush ~0.1–0.2 ms）同 multi-pass 局部性，不是單 pass 頻寬。
- 38.4 KB frame：寫 1.2 ms＋讀 1.2 ms＋flush 0.4 ms ≈ **2.8 ms（17% @60fps）**；
  每多一個全幀 pass 多 ~1.2 ms。多 pass 效果應 copy 入 internal tile 做完再寫回一次。
- `pool` 本身 **28,992 B**＋descriptor；上板 `sys.h_int` 237,403（tests 任務有跑）／
  253,983（USB storage 模式，部分測試任務未跑）。
- 轉寄測試後 `system.json` **逐位元組還原**（sha256 `086bbbd7…`），`net.fwd` 全 0。
- 大小：S3 tests 498,896 B（OTA 138–141 KB/s）；P4 release 零 warning。
- 測試：hosttest **9/9**（`cfgstruct_test` 新增 `[22] nc4.pool` 解析：size/count/where/enable、
  `where` 打錯 → internal＋invalid）；S3／P4 建置零 warning；上板 OTA 兩輪、轉寄測試一次。
- 未做：`where=psram` 的**上板** override（USB volume 在 app 模式冇重新掛載；hosttest 已驗解析）。
- **`0xF01D TILE_BENCH`（40 KB、8 次）**：整幀 12 MB/s；tile 2–16 KB 都係 **16 MB/s**（1.3×）；
  tile 32 KB 13 MB/s。→ 單 pass streaming 是 **bus-bound**，tiling 只 bound latency／幫 multi-pass，
  不是「切 16 KB 就 150 MB/s」。設計見 [psram-surface.md](../03_notes/psram-surface.md)。


**仍未做**：TTL／leak watchdog、tap subscriber、bulk 放 PSRAM 實測、
forward 成功路徑（要 UART 腳位或第二條可送 link）、pool 接到 RX（header-first）、
多實例（UART0/1/2、I2C、SPI）。見 [buffer-pool.md §5](../03_notes/buffer-pool.md)。

### 7.30 2026-11-09（通訊緩衝定案：轉發走 PSRAM 的 nc_hub）

**背景**：`dd46be4` 的 `nc_hub` 有了 strict FIFO／generation／destroy／核心統計；
使用者接受「轉發慢一點、走 PSRAM」。這節只定案，未改 code。

| 決定 | 內容 |
|---|---|
| RX | 留在 internal（per-link parser／PUSH slots），不變 |
| 轉發 | **`nc_hub` per（目的 link × 來源核）**，PSRAM，strict FIFO，writer mutex；同核也走 hub |
| `nc_pool.forward` | **取消**；`nc_pool` 只留 small／bulk，預設 `enable:0` |
| 回覆幀 | 每核 2,615 B PSRAM（不變） |
| 記憶體 | S3 16 hubs × 2 × 4,160 = **133 KB PSRAM**（internal 新增 0）；P4 8 × 2 × 8,256 = 132 KB |
| 延遲 | 4 KB 轉發 **+0.4 ms**（PSRAM 寫＋讀）；8 KB +0.8 ms |
| 失敗 | hub 滿 → drop＋`drop_full`；send 失敗 → `drop_send`；registry 滿 → 開機 fail-visible |

- 完整設計：[comm-buffers.md](../03_notes/comm-buffers.md)。
- 下一步：`nc4_fwd` hub 版（P1），保留舊 queue 做 A/B；P2 才改預設。
- 未做：tap／refcount（用 `nc_hub_generation`）、P4 8K 上板、per-link `max_frame`。

### 7.31 2026-11-10（緩衝工具收斂成一個：`nc_buf`；先統一字眼）

**背景**：討論 P1 時發現真正的問題不是「hub 版怎麼寫」，而是**同一類東西有四個名**
（plan／pool／hub／環），`STATUS` 的帳散在四處，每加一條線都要重新決定用邊種。
使用者要求「整個項目只用一個緩衝工具，不要零散的概念」。

| 決定 | 內容 |
|---|---|
| 唯一工具 | **`nc_buf`** ＝ N 個等長格 ＋ 每格狀態。`where`（S／P／DMA）與順序（FIFO／隨機）是**參數**，不是型別 |
| 三條鐵律 | ① 開機一次要齊 ② **永不釋放**（冇 `destroy`）③ 執行期只准在 arena 內 `carve`，唔准向 heap 要 |
| 碎片 | **冇 free 就冇碎片** —— 舊文件把功勞歸給 plan 的「一次 carve」，更正為「冇 free」；plan 降級成 `nc_buf` 內部的 **arena** |
| S2P／P2S／S2S／P2P | 不是四種 buffer，是同一個 `put()` 的四種引數（格在哪 × 資料由哪來）；`DMA` class 收到 PSRAM 指標強制 copy 入 S |
| 退役 | `hub`（借來的名，易誤會成集線器）、`pool`（別處＝通用池）、`環`（兩種意思撞名）、`plan`（改名 arena） |
| 帳 | `STATUS keys=mem` 只剩一個 `mem.buf`（含 `s2p/p2s/s2s/p2p` 累計 bytes、`viol`） |
| 佈局 | 熱路徑→S、冷路徑→P、DMA→S；PSRAM 頻寬全核共用（兩核同時 copy 21→10 MB/s）；大幀用 S tile 做完再一次寫回 P |

- 完整設計與 S3 逐條佈局表：[buffers.md](../03_notes/buffers.md)；字眼：[glossary.md](../03_notes/glossary.md)。
- 取代 `buffer-manager.md`／`buffer-manager-status.md`／`buffer-pool.md`／`comm-buffers.md` 的**設計部分**
  （後三者保留量測數字）。
- 下一步 P1：`nc_buf` 核心（FIFO＋隨機＋S/P copy＋`mem.buf`）；**`NC_BUF_MAX` 滿了要回 NULL，不可靜默**
  —— 這正是 `nc_hub` 今日的缺陷（registry 滿只係唔登記）。
- 未做：可等待模式、tap／多讀者、per-link `max_frame`、arena 切法（S／P 各一個）。

### 7.32 2026-11-10（`nc_buf` 落地＋上板驗收：統一緩衝的第一步）

**背景**：§7.31 的定案（一個工具、永不 free、換手、`off`／`len`）要有可跑的實作。
今天落的是**機制**（P1）；把 plan／pool／hub 搬過去是 P2–P5，未做。

| # | 項目 | 內容 | 驗收 |
|---|---|---|---|
| 7.32.1 | `nc_buf` 核心 | `create`／`at`、FIFO／隨機、`put_begin(reserve)`／`put`／`put_end(len)`、`get`／`get_end`、`handover`、`nc_buf_json` | hosttest `buf_test`、上板 `0xF032` |
| 7.32.2 | 全部 32-bit | `cap`／`len`／`off`／`gen` 一律 **uint32**（今日 `nc_pool` 的 uint16 在 LCD 一幀會爆、`gen` 5,000 幀／秒 13 秒就 wrap） | 上板建 100,000 B 的格、`put_end(100000)` 唔截斷 |
| 7.32.3 | 每格範圍 | `off`（reserve，自己放表頭）＋`len`（實際用量）——`nc_hub` 今日完全冇 `len`，只能送滿格 | reserve 項：`off=16`、`len=100`、表頭冇被蓋 |
| 7.32.4 | S／P 記帳 | `put` 時按「格在哪 × 來源在哪」分 `s2s`／`s2p`／`p2s`／`p2p` 累計 bytes | 上板四項各記到（64／512／128／64 B） |
| 7.32.5 | 換手 | 全部格 FREE 才准；`generation++`；**記憶體位置不變** | 有格未還 → `INVALID_STATE`；還清 → OK |
| 7.32.6 | `mem.buf` | STATUS `keys=mem` 多一段；零值欄位省略、放唔落有 `truncated`、**唔會出半條 JSON** | 上板 858 B（上限 2,600） |
| 7.32.7 | 零複製監測 | `src_buf_of()` 判斷來源落在哪條 buffer；跨 buffer 的 copy 計入 **`xcopy`** —— 工具唔會自動幫你改寫，但「本來可以唔抄」會現形 | 上板 `xcopy=128`（P2S 由 `t.psram` 抄入 `t.sram`）、其餘路徑 `xcopy=0` |

**上板結果**（S3、tests 映像、2026-11-10 11:14，`0xF032` ＋ `tools/buf_test.py`）

- 9 項全 pass：`align`／`fifo`／`full`／`reserve`／`s2s`／`s2p`／`p2s`／`p2p`／`handover`，`viol=0`、`big=0`。
- 測試 buffer：`t.sram` 256×4（S）、`t.psram` 1024×2（P），合計 **3,072 B**；重跑唔會再建（registry 唔漏，`count` 一直 2）。
- `keys=mem` **858 B**（plan 360／hub 91／pool 262／buf 250 平均值 125 B 一條）；
  13 條 buffer ≈ 1,600 B，仍然放得落 2,600。
- 建置 **527.2 KB**（+336 B vs 上一顆）、**零 warning**；hosttest **10/10**。
- 板子：`app` hash `ba926135`、`h_int` 211,507、`h_ps` 7,847,272、`rep_ps=1`。
- **追加（同日）**：加 `xcopy` 之後重上板 —— 9 項仍然全 pass，`t.sram` 出現 `xcopy=128`、
  `t.psram` 冇（因為 P2P 係同一條 buffer 內部，唔算跨 buffer）。設計說明見
  [buffers.md §4.1](../03_notes/buffers.md)。

**順手修的兩個既有測試問題**（同 `nc_buf` 無關，但「全套測試」要綠才睇得到）：

- `tools/hosttest/cfgstruct_test/run.sh` 缺 `-D_POSIX_C_SOURCE=200809L` →
  `nc_cfg.c` 的 `fileno()` 在 glibc 嚴格模式變成 implicit declaration → 整支**從未跑得過**。
- 同一支測試的「4 列預設 route」已過時：預設在 11-10 加了 ESPNOW，實際 **5 列**。

**未做**：arena（把 plan 吸收進來）、把回覆幀／TX 環／pool／hub 搬到 `nc_buf`（P2–P5）、
`handover` 在生產路徑真正使用、可等待模式、tap／多讀者。

### 7.33 2026-11-10（任務 ↔ 緩衝區契約成文；三份任務文件統一）

**背景**：§7.32 把 `nc_buf` 上板了，但「任務怎麼拿緩衝區、停止之後還在不在、
誰可以換手」只散在幾份文件裡，而且寫法互相矛盾。這一節把契約寫成**一份規範**，
其餘三份任務文件改成指向它。

| 文件 | 改什麼 |
|---|---|
| [buffers.md §9](../03_notes/buffers.md) | **新增契約 C1–C11**（宣告／建立／交付／生命／擁有權／讀寫權／熱路徑／對外可見／`.nct` / `.nce`／上限／驗證）＋現況對照表＋「為什麼是這些條」 |
| [writing-a-task.md](../03_notes/writing-a-task.md) | §0／§1／§2／§3.1／§3.6／§5／§6／§7／§8 全部改講「**資源＝緩衝區**」；`pulse` 範例由 `nc_hub` 改成 `nc_buf_at` |
| [task-lifecycle.md](../03_notes/task-lifecycle.md) | 欄位表、四步圖、失敗語義、歸還表統一；**更正 `NC_PLAN_MAX_DECLS` 64 → 16**；補 `NC_BUF_MAX 32` |
| [task-model.md](../03_notes/task-model.md) | 加「記憶體＝緩衝區」指引 |
| [glossary.md](../03_notes/glossary.md) | 加「契約／宣告窗口／owner」三條 |
| [next-steps.md](next-steps.md) §9 | 加 9.10 |

**統一過程抓到的三個事實錯誤**（都已改）：

1. `task-lifecycle.md` 寫 `NC_PLAN_MAX_DECLS = 64`，實際 **16**（[nc_plan.h](../../firmware/components/sys/mem/include/nc_plan.h)）。
2. 原本的講法「逐項失敗 → 任務收到 NULL 自己退化」**是錯的**：實作是
   **全有或全無** —— 一項拿不到，整個任務不啟動、`on_start` 不被呼叫
   （[task-lifecycle.md §2 ③](../03_notes/task-lifecycle.md)）。契約已按實作改。
3. `writing-a-task.md §6` 的範例仍然教人用 `nc_hub`（那是要被取代的舊路徑）。

**契約的核心一句話**：*任務只宣告、管理器建立、`on_start` 之後只有一條指標；
停止唔會消失，要給下一個用戶就 `handover`。*

### 7.34 2026-11-10（總線盤點：工具補了 STREAM 與「唔會卡死」語義）

**背景**：問「總線那邊需不需要更新這個工具」。盤點 `nc4_bus` 之後，答案係
**總線有一份手寫的同類實作，而工具缺一個形狀**。

| 總線的東西 | 形狀 | 對 `nc_buf` |
|---|---|---|
| PUSH 插槽（TCP／WS／UDP） | `slot_state[16]` ＋ `slot_len[16]` ＋ FIFO 指標 | **同 FIFO 模式一樣** → 重複實作，應該搬 |
| PULL parser 環（CDC／UART） | 線性 ＋ `memmove` 壓實、可前移 1 byte | 需要 **STREAM 模式** |
| TX 環 | driver 自己 | 唔搬 |
| 回覆幀 | plan 的 `nc4.reply0/1`（2,615 B） | ✅ 已搬（P2） |

**工具補了兩樣**（都已上板）：

| # | 補什麼 | 為什麼 |
|---|---|---|
| 7.34.1 | **STREAM 模式**：`write`／`read_ptr`／`skip`／`pending`／`space`，尾部唔夠位自動壓實 | parser 環要「部分寫、部分讀、重同步 `skip(1)`」；`read_ptr` 保證係**一段連續** |
| 7.34.2 | **FIFO 唔標 WRITING ＋ `put_abort()`** | 總線的註解明講「少一個狀態就少一個可以卡死的地方」；工具原本 `put_begin` 會標 WRITING，producer 一死就永遠卡住 |
| 7.34.3 | `mem.buf` 加 `stream`／`space`／`abort` | 串流的可觀察性 |

**上板**（`0xF032` 擴充到 11 項）：全 pass —— `stream=1`、`abort=1`；
`t.stream` 1024 B（`stream:1`、`space:1024`、`s2s:1124`）。
建置 528.9 KB、零 warning；hosttest 仍 10/10（`buf_test` 加兩組：STREAM、abort）。

**未做**：總線真正搬過去（B1 PUSH 插槽 → B2 parser 環 → B3 回覆幀／TX），
見 [buffers.md §11.2](../03_notes/buffers.md)。

### 7.35 2026-11-10（parser 環改成 STREAM：A/B 跑分結果）

**做了什麼**：`nc4_parser` 內部由手寫 `{buf, start, end}` ＋ `memmove` 壓實，
改成**一條 `nc_buf` STREAM**（`CDC.rx`／`UART.rx`／`TCP.rx` 出現在 `mem.buf`）。
`nc4_parser_feed()` 改用 `nc_buf_write`／`read_ptr`／`skip`；framing 邏輯（SOF 掃描、
壞幀前移 1 byte、過大幀跳過）**逐行保留**。為了 runtime 生命週期，`nc_buf` 加了
`NC_BUF_F_RUNTIME` ＋ `nc_buf_release()`（只准還 runtime 建立的；開機建立的仍然拒絕）。

**A/B 方法**：同一支腳本、同一塊板、同一個 workload（500 幀 STATUS_GET，burst 16）；
「before」係把上一顆映像（`cd2e4223`）OTA 燒回去量的，「after」係新映像（`d968dc12`）。

| 指標 | BEFORE `cd2e4223` | AFTER `d968dc12` | 判讀 |
|---|---|---:|---|
| RTT p50（n=40，keys=sys） | 15.811 ms | 15.854 ms | **一樣**（+0.3%，噪音內） |
| RTT p95 | 16.226 ms | 16.765 ms | +3% |
| RTT min | 1.66 ms | 1.25 ms | 稍快 |
| 500 幀 → parser 實際見到 | 108、108 | 99、105、102 | −5%（方向一致） |
| **`copied`（固定 18,036 B）** | 18,036 | **18,036** | **完全一樣 → copy 次數冇變** |
| `parse_ms` | 222–223 | 231–237 | +4–6% |
| `slot_full` | +299／+308 | +313／+328 | +5% |
| `mem.buf` 可見性 | 冇 | **`CDC.rx` 4,192 STREAM** | 新增 |

**結論**：
1. **形狀改變係中性**：RTT 一樣、copy 次數一個 byte 都冇變（18,036 → 18,036）。
   輕微的 +4–6% 開銷來自每次 feed 多了一次空間檢查與 `account_copy` 的 registry 掃描。
2. **真正的瓶頸唔在 parser**：500 幀只有 ~100 幀入到 parser，`slot_full` 約 **300** ——
   即係**六成幀在 slot 環就被丟掉**，根本冇到 parser。這個數字 before/after 都存在。
3. **CDC 今日每個 byte 走 3 次 copy**：TinyUSB FIFO → slot → chunk → parser ring
   （`st_copied` 每幀約 167 B ≈ 3×56 B）。真正的收益在「producer 直接寫 STREAM 環」，
   可以做到 **1 次 copy ＋ 刪掉 slots**，而唔係改 parser。

**下一步（改寫 §11.2 的 B1）**：唔係「PUSH 改 PULL」，而係
**producer 讀到 bytes 就 `nc_buf_write` 入 STREAM 環，decode 直接 parse**
—— 保留事件驅動的低延遲，同時省掉 2 次 copy 與 slot 環。

### 7.36 2026-11-10（量測工具的真 bug：所有 RTT 都被多算 10–50 ms）

**症狀**：PUSH 模式的 CDC 量到 RTT p50 = **15.8 ms**，但程式註解寫 PULL 當年係 10.0 ms
—— 換成 PUSH 反而更慢，講唔通。

**真正原因**：`tools/nc4_demux.py` 的 `Reader.poll()` 用 `ser.read(4096)`。
pyserial 的 `read(N)` 在不足 N bytes 時會**等滿埠的 timeout** 才返回，
所以每次量測都多了一個 timeout（工具用 0.01～0.2 s）。**唔關 firmware 事**。

**怎麼驗證**：

| 實驗 | 結果 | 說明 |
|---|---|---|
| 一次送 4 幀，看回覆到達時間 | 15.01／15.02／15.03／15.03 ms（**一起到**） | 4 幀一齊到 → 唔係每幀慢，是一個固定延遲 |
| 改成只讀 `in_waiting`（唔用阻塞 read） | RTT p50 **1.63 / 1.68 ms**、p95 1.8–2.2、max 2.6、lost 0（n=60） | 真實延遲 |

**修正**：`Reader.poll()` 改成「有資料就 `read(in_waiting)`，冇資料就睡 1 ms」。
影響所有主機工具（nc4.py／ota.py／bench／selftest）—— 它們的延遲數字一齊變準。

**更正兩個結論**：
1. **PULL 的 10 ms 仍然成立**，但原因是**裝置側**：PULL 模式 decoder 自己
   `ulTaskNotifyTake(pdMS_TO_TICKS(10))`（`DEFAULT_POLL_MS`），所以每 10 ms 才讀一次。
   → **PUSH 比 PULL 快約 6 倍**（1.6 vs 10 ms），「PULL 比較快」係錯的。
2. §7.35 的 A/B（15.811 → 15.854）**兩邊都用舊 reader**，差值仍然有效（形狀改變中性），
   但絕對值要按這裡的修正理解。

**未變**：CDC 每個 byte 仍然走 3 次 copy；`slot_full` 在洪水下仍然六成丟幀 ——
那才是下一個要做的（producer 直接寫 STREAM 環）。

### 7.37 2026-11-10（對照使用者 2026-11-05 的事件驅動紀錄：冇回歸，差別在平台）

**背景**：[core-isolation.md §11](../03_notes/core-isolation.md) 記錄了 CDC 事件驅動 receiver 的成果
—— RTT p50 **0.59 ms**（相對 PULL 10 ms 快 19 倍）。今日用修好的 reader 量到 **1.65 ms**，
所以要查「係唔係回歸」。

**量測（同一個 reader、同一塊板、同一個 `keys=sys`）**：

| 映像 | RTT p50 | p95 | min |
|---|---:|---:|---:|
| 改 parser 之前 `cd2e4223` | **1.673 / 1.658 ms** | 1.86–1.90 | 1.23 |
| 改 parser 之後 `d968dc12` | **1.649 / 1.648 / 1.665 ms** | 1.78–1.79 | 1.22 |

→ **改 parser 唔係原因**（差 0.5%，噪音內）；`copied` 兩邊同為 18,036 B。

**0.59 → 1.65 的真正差別：平台。** `core-isolation.md §11` 那批數字係 **macOS**
（tools 原本寫死 `/dev/cu.usbmodem*`）；今日係 **Windows `usbser.sys`**，
min RTT 1.20–1.23 ms 就係它的下限。所以當年的 0.59 ms 成果仍然成立，唔需要「恢復」。

**順手更正一個危險的建議**：§7.35／§11.2 曾寫「producer 直接寫 STREAM 環」，
這是**錯的** —— STREAM 寫入會 `memmove` 壓實，而 decode 在 `parser_dispatch()`
期間仍揸住 ring 的指標；producer 一壓實，資料就喺指標腳下移動（靜默損壞）。
使用者現時的設計（producer 寫 slots、decode 自己讀）正好把讀寫分開，係**正確**的。
安全的一次性優化只剩：decode 直接由 slot 解析（省 `slot→chunk` 那一次 copy），見
[buffers.md §11.2](../03_notes/buffers.md) 的 B1。

### 7.38 2026-11-10（板內量測：撞到 decoder 互斥鎖自我死鎖）

**動機**：主機量到的 RTT 一定夾住 USB（1 ms 幀 ＋ OS 驅動），睇唔到 firmware 自己的成本。
所以加**板內量測**：專用 parser ＋ 假 send sink，一次灌 N 幀，量「解析 + dispatch + handler」；
另外在 bus 加 `kick_us`（commit → decode 接手的喚醒延遲），直接量事件驅動那段。

**踩到的坑（重要，已寫進程式註解）**：

> **handler 內唔可以再 `nc4_parser_feed()` 同一個 decoder。**
> `parser_dispatch()` 會 `decoder_lock()`，而 FreeRTOS 的 mutex **唔係遞迴**；
> handler 已經持有那把鎖，再 feed → 再 dispatch → 再 lock → **自我死鎖，永遠卡住**。
> 實測：`0xF033` 一發，整個 decoder 停住，連 `status` 都唔答；task watchdog 救唔到
> （decode 只係 block，idle 仍然跑）⇒ 要人手 RST。

**修正**：bench 改成**獨立任務**（prio 2、core 0）跑，唔喺 handler 裡面做。
`0xF033` 只負責起任務（回 `started`），`0xF034` 讀結果。

**學到什麼**：量測程式碼同樣要守「一個 decoder 一次一個 handler」的不變量；
要跑第二條解碼路徑，就一定要用**另一個 decoder** 或**另一個任務**。

### 7.39 2026-11-10（板內量測跑起來：一個優先級倒置令喚醒慢 7.7 倍、六成丟幀）

**板內量測（完全唔經 USB）**：`0xF033` 起一條獨立任務，灌 N 幀進專用 parser（假 send sink），
`0xF034` 讀結果。

| 幀 | 每幀 | 吞吐 |
|---:|---:|---:|
| 21 B | **16.5–17.5 µs** | 1.2–1.3 MB/s |
| 269 B | **44.1 µs** | 6.1 MB/s |
| 4,109 B | **460 µs** | **8.9 MB/s** |

→ 小幀成本固定（17 µs，主要係每幀一次 mutex ＋ dispatch）；大幀 460 µs 才是 CPU 上限。

**事件驅動的喚醒延遲（`kick_us`：`push_commit` → decode 接手）**：

| | 平均 | 最大 | `slot_full`（插槽滿而丟） |
|---|---:|---:|---:|
| 改之前（producer prio **5** > decode **4**） | **478 µs** | 1,772 µs | **+122**（300 幀 workload） |
| 改之後（producer prio **3** < decode **4**） | **62 µs** | 250 µs | **0** |

**根因**：producer 優先級高過 decode ⇒ 它會一路讀到冇資料才讓 decode 接手；
改成「producer 低於 decode」之後，producer 只在 decode 睡著（等 kick）時才跑，
push 完 notify 即刻被更高的 decode 搶佔。

**副作用（好的）**：`slot_full` 變 0 —— 之前「洪水六成丟幀」其實是**這個優先級問題**造成，
不是插槽太少。**唔需要**改插槽數量，也唔需要改 buffering 形狀。

**未變**：RTT 仍然 1.66 ms（下限由 USB／Windows 驅動決定，min 1.28），
`0xF032` 11/11、`selftest` 21/21、hosttest 10/10。

### 7.40 2026-11-10（把 NC 核心抬到保留區 7–15：丟幀歸零、解析成本 3× 改善）

**做法**：新增 [nc_prio.h](../../firmware/components/sys/task/include/nc_prio.h)，
把「NC 核心（收 → 解 → 回）」訂成**保留區 7–15**：`decode0/1 = 8`、bus producer = 7、
其他任務（含 TinyUSB 5／ncm 2／log 2／app 1）一律 ≤ 6。規則寫進
[execution-rules §1.3](../03_notes/execution-rules.md)。

**為什麼要保留區**：核心是整個系統的節拍來源；沒有具名常數，下一個人會直接寫 `prio = 8`
把核心擠掉，而且症狀只會是「偶爾慢」。實測也證明相對次序是硬規則（producer 高過 decode
= 478 µs 喚醒 ＋ 插槽讀爆）。

**量測（同一塊板、同一個 workload）**：

| 指標 | decode 4 / producer 3 | **decode 8 / producer 7** |
|---|---:|---:|
| 300 幀 → 實際解析到 | ~100 | **301** |
| `slot_full`（插槽滿而丟） | +122 | **0** |
| `parse`（µs/幀） | 1,311–1,843 | **510–518** |
| `kick_us`（平均 / 最大） | 62 / 250 | **42 / 130** |
| `copied`（B/幀） | 138–182 | **36** |
| RTT p50（主機，Windows） | 1.66 ms | 1.67 ms（USB 下限） |

**注意**：`kick_max` 的**累積**值會被 `selftest` 的 256 幀 burst 拉高（看到 6.7 ms）——
那是刻意的最壞情況壓力，唔係日常路徑；單獨跑 300 幀 benchmark 時最大 130 µs。

**整合測試（同日，全部綠）**：

| 測試 | 結果 |
|---|---|
| 解碼器一致性 `nc4_test.py` | **9/9**（正常／黏包／拆包／壞 CRC／假 SOF／錯 addr／錯版本／超長 LEN／純文字） |
| 專案自測 `selftest.py` | **21/21**（含 burst 128/256、OTA 資訊） |
| 統一緩衝 `0xF032` | **11/11** |
| 路由表 `0x1105` | `set=1`、core0=2／core1=1、`nctx→decode0`、`CDC→decode0`、`UART→decode1` ✅ 與 system.json 一致 |
| link 出口 `0xF01B` → UART | `ESP_FAIL`、`drops=1` —— **已知**：這塊板 SD 佔用 GPIO7/8，UART driver 未開 |
| hosttest | **10/10** |

**未做**：TCP／WS／UDP 只在 P4 才建立，S3 上冇法測那三條；UART 要等腳位。

### 7.41 2026-11-10（三項調整：管理器管優先級、移除「隨機」、緩衝先做完）

**使用者複審的三點，全部落實**：

| # | 調整 | 實作 |
|---|---|---|
| 1 | **優先級改由任務管理器管** | `nc_task_loop.c` 在開 loop 前檢查：非 `SYSTEM` 任務的 prio 落入保留區 7–15 → **夾到 6 ＋ 印警告**。`nc_task_rt_t` 加 `kind` 欄位。規則：[contracts.md §3](../03_notes/contracts.md) |
| 2 | **移除 `nc_buf` 的「隨機／任意空格」模式** | 只剩 **FIFO**（唯一格模式）＋ **STREAM**。理由：冇真實用戶，而且它要多一個 `WRITING` 狀態（writer 死掉就卡死環）。修正過程中 host test 抓到一個真 bug：`put_end`／`get_end` 只在 `FIFO` flag 存在時才推進指標，預設（flags=0）會永遠寫同一格 —— 已改成無條件推進 |
| 3 | **緩衝區先做完** | 下一步順序固定為 P2（回覆幀）→ P3（pool／hub）→ P4（TX 環），見 [buffers.md §8](../03_notes/buffers.md) |

**驗收（改完之後上板）**：

| 項目 | 結果 |
|---|---|
| 優先級階梯 | `decode0/1 = 8`、`cdc.rx = 7`、`uart.rx = 7`、`TinyUSB 5`、`ncm/nc_log 2`、`main/hello 1` ✅ |
| `0xF032` | **11/11** |
| 300 幀 burst | **301/300 幀**、`slot_full` **0**、`parse` 475 µs/幀 |
| `kick_us` | **38 / 104 µs**（平均／最大） |
| hosttest | **10/10** |
| 建置 | 零 warning |

### 7.42 2026-11-10（P2：回覆幀搬進 plan ＋ `nc_buf`；線路的緩衝現況）

**做了什麼**：`nc4.reply0`／`nc4.reply1` 由 `task_nc4_declare()` 宣告（P，各 2,615 B），
`task_nc4_start()` 用 `nc_buf_at()` 建成 n=1 的緩衝區，再經新 API
`nc4_decoder_set_reply()` 交給 decoder（`destroy` 唔會 free 外部提供的）。
plan 失敗時仍然退回原本的 heap 分配並印警告。

**上板驗收**：`plan` 見到 `nc4.reply0/1`、`mem.buf` 見到兩條 P 緩衝區（2,615 B）、
`rep_ps=1` 不變、RTT 1.678 ms、`0xF032` 11/11、`selftest` 21/21、hosttest 10/10。

**線路的緩衝：邊啲已經用 `nc_buf`**（回答「線路是不是已經用了緩衝工具」）

| 線路的緩衝 | 今日 | 用了 `nc_buf`？ |
|---|---|---|
| parser 環（RX 湊幀，CDC／UART／TCP） | `CDC.rx`／`UART.rx`（STREAM） | ✅ |
| 回覆幀（每核一條） | `nc4.reply0/1`（P，n=1） | ✅（今日 P2） |
| **PUSH 插槽環**（producer → decode） | `nc4_bus` 自己手寫 `slots` ＋ `slot_state[16]` ＋ `slot_len[16]` | ❌ |
| **`chunk`**（decode 的中轉） | `b->chunk` | ❌ |
| TX 環 | UART driver／CDC FIFO（driver 擁有） | ❌（唔搬） |
| 跨核轉寄 | `nc_pool.forward` ＋ 每核 queue | ❌（P3） |

→ **2026-11-10 晚已補齊**（見 §7.43）：插槽環亦已收進 `nc_buf`，線路只剩 TX 環（driver 擁有）。

### 7.43 2026-11-10（P3：插槽環收進 `nc_buf`；壓力測試：4002 幀零丟、copy 減半）

**做了什麼**：
- `nc4_bus` 手寫的 `slot_state[16]`／`slot_len[16]`／`slot_w`／`slot_r`／`push_idx`／`rd_idx`／`rd_off`／`frame_idx`
  全部刪除，改成一條 `nc_buf` FIFO（`<link>.slots`，例如 `CDC.slots`）。
- `push_begin/commit/abort`、`frame_begin/end`、`reset` 全部走 `nc_buf`。
- decode 迴圈 **直接由插槽解析**（`nc_buf_get` → `nc4_parser_feed(ptr)` → `nc_buf_get_end`），
  唔再經 `b->chunk` —— 少一次 copy。`st_copied` 由 `got*2` 改成 `got`。
- `nc_buf` 加三個診斷 accessor（`state_at`／`writing`／`reading`），STATUS 的 `slots` 陣列照舊有意義。

**壓力測試（同一個 reader、同一塊板）**：

| 測試 | 結果 |
|---|---|
| 2000 幀 burst 32（第一次） | **+2001 幀**、`slot_full` **0**、`copied` **18 B/幀**（改前 36）、`parse` 483 µs/幀 |
| 2000 幀 burst 32（第二次） | **+2001 幀**、`slot_full` **0**、`copied` 18 B/幀、`parse` 487 µs/幀 |
| 累積（含 selftest 的 128/256 burst） | frames 4,166、`us_per_frame` 533、`kick` 68 / 5,628 µs、`peak` 3/4、`crc_err` 2、`bad_hdr` 8（後兩者是 `nc4_test` 刻意餵的壞幀） |
| 板內解析（`0xF033`） | 小幀 **17.8 µs**、4 KB **460 µs（8.9 MB/s）** —— 與 P2 前一樣 |
| RTT | **1.663 ms**（p95 2.00、min 1.19） |
| `mem.buf` | 9 條緩衝區：`nc4.reply0/1`、`CDC.slots`、`UART.slots`、`CDC.rx`、`UART.rx`、`t.sram`、`t.psram`、`t.stream` |
| 其他測試 | `nc4_test` 9/9、`selftest` 21/21、`0xF032` 11/11、hosttest 10/10、零 warning |

**結論**：線路的接收側（parser 環、插槽環）與回覆側（reply）**100% 走同一個緩衝工具**；
只剩 TX 環（UART driver／CDC FIFO）—— 那是 driver 擁有，唔應該搬。

### 7.44 2026-11-10（P4：刪掉 `nc_pool`；轉寄改成一條 `nc_buf` FIFO；internal +32.8 KB）

**發現**：`nc_pool` 有三個 class，但 `nc_pool_alloc()` 的**唯一呼叫者**是跨核轉寄的
`NC_POOL_FORWARD`；`small`／`bulk` **零用戶**，而 `system.json` 預設 `enable:1`
—— 即係白佔 **28.3 KB internal**（8,192 + 12,480 + 8,320）。

**做法**：
1. **刪掉整個 `nc_pool`**（`nc_pool.c`／`.h` 移除，CMakeLists 同步）。
   `ph_pool()` 只留一句 log；`nc4.pool` 的 config 仍然讀得入（唔會壞檔）但唔再建池。
2. **跨核轉寄**改成每核一條 `nc_buf` FIFO（`fwd.c0`／`fwd.c1`，PSRAM、按需建立）：
   格 = `NC4_LINK_NAME_MAX`(16) ＋ `NC4_MAX_FRAME`(8,205)，深度 4；
   目的 link 名放格首（用 `put_begin(reserve)`），整幀放後面。
   多個來源 task 同時轉寄 → 每核一把 mutex（契約 C6）。
3. `net.fwd` 的 JSON 不變（frames／drops／err 照舊）。

**上板驗收**：

| 項目 | 結果 |
|---|---|
| `sys.h_int` | 209,467 → **242,239 B**（**+32.8 KB** internal） |
| `mem` 段 | 只剩 `plan`／`hub`／`buf`（`pool` 消失） |
| `net.fwd` | 仍然有 `core0/core1` 的 frames／drops／err（全 0，因為 S3 冇轉寄路由） |
| `nc4_test` | **9/9** |
| `selftest` | **21/21** |
| `0xF032` | **11/11** |
| hosttest | **10/10** |
| RTT | **1.63 ms** |
| 1000 幀 burst | 1001 幀、`slot_full` 0、`copied` 18 B/幀 |
| 建置 | 零 warning |

**未做（收尾清單）**：`nc_hub` 只剩測試用戶（probe／0xF003／0xF01F–0xF024）；
`nc_buf_carve()` 未做；`nc_plan` 公開 API 仍在（P5）；UART TX 環決定**唔加大**（RX 優先）。

### 7.45 2026-11-10（收尾：`nc_hub` 定位 ＋ loop 心跳落地）

**`nc_hub` 的處置**：它只剩測試用戶（probe 的開機自測、`0xF003`、`0xF01F`–`0xF024` 共 7 條指令），
生產路徑**零引用**。決定：**保留、明確標為測試專用**，唔搬去 `nc_buf`
（搬 7 條測試指令風險高、收益低）；`mem.hub` 只會顯示測試用的環。

**loop 心跳（停滯偵測）落地**：舊 `monitor` 任務 2026-11-04 已刪、`epoch` 2026-11-06 已移除，
之後板上**完全冇機制**發現某條 loop 卡死。現在補一個最便宜的版本：

| 項目 | 做法 |
|---|---|
| 計數 | 每 loop 一個 4 B `beats`（`nc_task_rt_t`） |
| 短 fn | 管理器 trampoline 每輪 `++` |
| **長跑 fn** | 自己叫 `nc_task_beat()`（`decode0/1`、`ncm` 已加） |
| 停滯判斷 | **主機**比對兩次 `STATUS keys=tasks` 的 `b` —— 板子零成本、零新任務 |
| 曝光 | `keys=tasks` 每個 loop 多一個 `b` 欄位 |

**上板實測（2 秒窗口）**：

| loop | 心跳 |
|---|---:|
| `decode0` / `decode1` | **42 / 40**（閒置 ~21 Hz，受 50 ms 安全網限制） |
| `ncm` | **200**（10 ms 週期 ＝ 100 Hz） |
| `hello` | 2（1 s 週期） |
| `bench_a/b/c` | 0（`affinity [0,0]` 未啟用，符合預期） |

**同時全綠**：`nc4_test` 9/9、`selftest` 21/21、`0xF032` 11/11、hosttest 10/10、
RTT 1.619 ms、零 warning。

### 7.46 2026-11-10（三個收尾：audit 文件更正、`nc_buf_carve()`、P5 第一刀）

| # | 項目 | 結果 |
|---|---|---|
| 1 | **`claims[]` audit** | 程式**早已修好**（舊寫法在迴圈 `nclaims--` → 跳過一條且刪錯條；現用 `claim_off` 位元標記），`task_test` 亦有覆蓋（`gamma` 保留 `pin:16`、`delta` 被擋）。**差的是文件** — 已更正 |
| 2 | **`nc_buf_carve()`** | ✅ 已實作：無狀態 bump（呼叫端自己保管 `size_t cursor`）、64 B 對齊、唔夠位回 NULL（唔會部分配置）、自動帶 `NC_BUF_F_RUNTIME`（可以 release）。hosttest 第 12 組 9 項全 pass |
| 3 | **P5 第一刀** | `nc_task_res_t` 加 `slot_bytes`／`n`／`flags`；宣告 `slot_bytes > 0` 的資源由**管理器**建 `nc_buf`，`on_start` 直接收 `res[i].buf`。`nc4.reply0/1` 已改成這個形狀（任務唔再自己 `nc_buf_at`） |

**上板驗收**：`nc4.reply0/1` 仍以 P 2,615 B 出現（由管理器建立）、`rep_ps=1`、
`0xF032` 11/11、`selftest` 21/21、`nc4_test` 9/9、hosttest **10/10**（`task_test` 的
run.sh 補了 `nc_buf.c`）、建置零 warning。

### 7.47 2026-11-10（P5 完成：宣告「格 × 格數」，`on_start` 直接收 `nc_buf_t *`）

| 資源 | 之前 | 現在 |
|---|---|---|
| `nc4.reply0/1` | 任務在 `on_start` 自己 `nc_buf_at()` | 宣告 `slot_bytes=2,615, n=1` → 管理器建 |
| `usb.rx` | 任務 `nc_plan_get()` → parser 自己 `nc_buf_at()` | 宣告 `slot_bytes=region, n=1, flags=STREAM` → 管理器建，bus 用 `cfg.rx_buf` 收 |
| `uart.rx`／`tcp.rx` | 同上 | 同上 |
| `ncm.arena` | 純區域 | 宣告 `slot_bytes=512 KB, n=1` → 管理器建（`.nct` / `.nce` 之後用 `nc_buf_carve()` 由它切） |
| `probe.hub` | 純區域 | 保持（probe 自己建 hub，測試專用） |

新增 API：`nc4_parser_create_buf()`（adopt 一個已存在的 STREAM buffer）＋
`nc4_bus_cfg_t.rx_buf`。

**結果：全 repo 已經冇任何任務 call `nc_plan_get()`** —— `nc_plan` 只剩管理器
（declare／get）與開機 commit（`nc_plan_commit`／`nc_plan_json`）在用，對外等於內部實作。

**上板驗收**：

```
plan: nc4.reply0, nc4.reply1, usb.rx, uart.rx, probe.hub, ncm.arena
buf : nc4.reply0/1（P 2615 n=1）、usb.rx（S 4192 stream）、uart.rx（S 1024 stream）、
      ncm.arena（P 524288 n=1）、CDC.slots、UART.slots、t.*
```

| 測試 | 結果 |
|---|---|
| `nc4_test` / `selftest` / `0xF032` / hosttest | **9/9 · 21/21 · 11/11 · 10/10** |
| RTT | **1.637 ms** |
| 1000 幀 burst | +1001、`slot_full` 0、`parse` 466 µs/幀 |
| heap | 239,347 B |
| 建置 | 零 warning |


### 7.48 2026-11-10（驅動層開工：`components/driver/`，第一個 driver = UART）

**背景**：`main.c` 3,793 行，一半是硬體細節（USB／SD／ETH／UART／GPIO 測試），同「組裝」混在一起。
舊專案 `slave/driver/*_drv.py` 的分法很清楚：**driver（匯流排）→ lib/hw（晶片）→ lib/sys（owner 帳本）**。

**做法**：
- 新增 `firmware/components/driver/`，加入 `EXTRA_COMPONENT_DIRS`
  （一個周邊一個 component，名字 `drv_<peripheral>`，避免同 IDF 撞名）。
- 第一個抽出 **`drv_uart`**：`nc_uart_drv_install/ready/read/write/send`（~120 行），
  阻塞語義（「等第一個 byte 再搬走現有的」）寫在 header。
- **政策留組裝層**：SD 佔用 GPIO7/8 → 唔啟動 UART 這條檢查仍然在 `main.c`；
  driver 只回「安裝成唔成功」。
- `nc4_bus_cfg_t.read/.send` 與 `nc4_link_register` 改指 driver 的函式
  （`nc4_link` 的簽名帶 arg，driver 那支唔需要 → 一支薄轉接）。

**驗收**：建置零 warning、hosttest 10/10、`selftest` 21/21、
UART bus 仍然存在（`mode=push-slot, core=1`，driver 未安裝 → `frames 0`，與改之前一樣）。

**文件**：[driver-layer.md](../03_notes/driver-layer.md)（三層對照、六條規則、遷移順序）。

**下一步**：SD → ETH（P4）→ **USB/CDC 最後做**（熱路徑剛調好，要重跑整套 RTT／burst）。

### 7.49 2026-11-10（分層修正：`sys/transport` 移出 sys，成為通用匯流排 `bus/`）

**背景**：使用者指出分類怪 —— 網絡相關（WiFi／transport）唔應該放 `sys`。
再討論之後定清楚：中間應該有一層 **`bus/`（通用匯流排）**，**唔綁 NC4**：
NC4 只是第一種 personality，將來 LED（SPI／I80 波形）同 LCD（I80／RGB 面板）都係同一層。

**三層判準**：

| 層 | 一句話 | 現況 |
|---|---|---|
| `driver/` | 怎麼讀寫一個硬體介面 | `drv_uart` ✅；`drv_usb`／`drv_sd`／`drv_eth` ⏸ |
| `bus/` | 一條資料流怎麼排隊、誰擁有、幾時喚醒、每輪幾多 | `bus_net` ✅（今日）；`bus_nc4` ⏸；`bus_led`／`bus_lcd` 未有 |
| `sys/` | 房東：解碼、任務、記憶體、config、store、log | 不變（但唔再放 transport） |

**今日做了**：`firmware/components/sys/transport/` → `firmware/components/bus/bus_net/`
（component 名 `bus_net`；`components/bus` 加入 `EXTRA_COMPONENT_DIRS`；
`main` 的 REQUIRES 由 `transport` 改 `bus_net`）。

**驗收**：建置零 warning、`selftest` 21/21、`0xF032` 11/11、
500 幀 burst `slot_full` 0（`parse` 490 µs/幀）、hosttest 10/10。

**未搬（下一輪）**：`sys/nc4/nc4_bus.c` ＋ `nc4_link.c` → `bus/bus_nc4`（熱路徑，要重跑整套）；
`main/nc_wifi.c` → `sys/net`（PHY，唔係一條線）；`sys/transport/nc4_http.c` → 跟 WS 一起
（設定頁同 httpd 同一個實例，暫時唔拆）。

### 7.50 2026-11-10（分層再修正：`bus` = 統一線路 API；NC4 唔綁網絡）

**使用者第二次修正**（第一次是「transport 唔應該在 sys」）：

1. `bus` 不是「一條線的實作」，而是**統一線路 API** —— 用家唔需要知道底下是什麼總線
   （對照舊專案 `lib/hw/TFT.py`：上面只管畫，下面 SPI／I80 一樣）。
2. **雙重保障**：統一 API（read／write／ioctl）＋ `nc_bus_native()` 逃生門拿原生 handle。
   唔會為統一而封印硬體能力。
3. **NC4 是幀協議，唔應該同網絡協議綁定**：`sys/nc4` 只管幀／parser／router；
   TCP／WS／UDP 只是 `bus` 的一種線（socket），NC4 是用家之一。

**今日落地**：

| 組件 | 內容 |
|---|---|
| `bus/bus_core` | `nc_bus_t`（name／kind／ops／ctx）＋ 統一 API ＋ `nc_bus_native()`；核心刻意做到最薄（只轉發＋檢查） |
| `bus/bus_uart` | UART adapter：`nc_bus_uart_open()` 把 `drv_uart` 包成統一線路；`ioctl(SET_BAUD)` 留一個例子 |
| `bus/bus_net` | 原 `sys/transport`（TCP／WS／UDP／HTTP），暫放；下一步改成 socket 線的 adapter |
| `driver/drv_uart` | 已抽（原生 API） |

**驗收**：建置零 warning、hosttest 10/10、`selftest` 21/21、`nc4_test` 9/9。

**兩個操作注意（今日實測）**：

1. **OTA 之後唔可以立即跑 burst 測試**：`up_s` 雖然已 10+ 秒，主機仍然會 write timeout；
   等 ~30–60 秒再跑就正常（`selftest` 21/21）。已排除是 crash（`up_s` 單調上升、無 panic）。
2. **未接線的組件會被 linker GC 掉**：`bus_core`／`bus_uart` 目前冇人引用 →
   映像同之前**完全一樣**（`app` hash 不變是正常的，不是 OTA 冇生效）。
   要真正驗證，下一步必須把 UART 線接上 `bus`。

**下一步**：main 的 UART 線改經 `bus_uart`（低風險，本板 UART 未安裝）；
然後 `bus_net` 改成 socket 線；最後才搬 `nc4_bus`／`nc4_link`（熱路徑）。


### 7.51 2026-11-10（`nc_hw` 第一版：owner／command／snapshot；GPIO owner 上板）

**動機**：UI 同實操會同時需要硬體，但唔想每次讀寫都經中央管理器。定案係
**中央門面＋分散執行**：owner task 係唯一 writer；UI／NC4 只送 command 或讀 snapshot。

**落地**：

| 組件 | 內容 |
|---|---|
| `sys/hw` | `nc_hw` registry（32）、command queue（8）、snapshot（256 B seqlock）、claim（64） |
| `tasks/hw_gpio` | resource `"gpio"` owner；CFG／SET、10 ms 採樣、保留腳位／已 claim 腳位拒絕 |
| `main` | `ph_hwcheck`（storage 之後、hardware 之前）：claim ETH／SDIO 腳位、validate |
| 測試 | `0xF035 HW_GPIO`、`0xF036 HW_SNAP`、`0xF037 HW_INFO` |

**上板（S3）**：

- `claims`：SDIO 7／6／15／16／4／5；
- CFG pin 21 output high → `levels=2097152`；SET low → `0`；
- SET pin 7（SD clk）被 owner 拒絕；
- `hw_gpio` heartbeat 正常；`nc4_test` 9/9、hosttest 全綠。

**未做**：全部 `hardware.json` 段的 claim（等 driver 型別化）、UI／config owner、
pixel／audio owner、board／wiring／user config 拆分。


**2026-11-10 追加（config 分家第一版）**：

- `ports/<board>/wiring.json`（build-time，CMake embed）成為板級接線 base；
- `/data/config/hardware.json` 改成用戶覆蓋層；`nc_cfg_boot_ex()` 先 base 後 merge；
- `driver.json` 移到 `ports/<board>/driver.json`（build-time；runtime 尚未讀）；
- S3 以「minimal user hardware + wiring base」開機，`0xF037` 仍見 SDIO claims；
- 2026-11-10 修正：`data/config/hardware.json` 的 seed 改成**完整 wiring 預設**
  （GPIO／PWM／SPI／I2C／I80／UART／I2S／SDIO／ENC／XL9555 都在），
  用戶可直接改；未寫的欄位仍由 wiring 補。A 板已用完整檔重開，SDIO claims 不變、WiFi 自動連線仍正常。
- P4 release build 通過；S3 tests build 通過。


**2026-11-10 追加（chip profile 表）**：

- `ports/_chips/{ST7789,GT1151Q,PCM5102,APA102,PCA9685,HUSB238,UART_MOTOR}.json`
  放「同一顆晶片的常識」；
- 兩塊板的 `driver.json` 改成 `profile`＋板級差異；`tools/board.py check` 會驗證
  `profile` 是否存在；
- `driver.json` 仍在 build-time，runtime 未讀；profile merge 仍是下一刀。


### 7.52 2026-11-10（Wi-Fi 憑證管理：NVS 最多 10 組＋掃描配對）

**移植自**舊專案 `network_manager.py`：`CRED_MAX=10`、btree 持久化、move-to-end、
掃描按 RSSI、已知 SSID 優先、hidden 盲連、成功才寫入。

**落地**：

| 項目 | 內容 |
|---|---|
| NVS | namespace `nccred`，key `creds`，blob 10 組 `{ssid[33], pw[65]}` |
| API | `nc_wifi_cred_add/remove/clear/count/json` |
| 設定 | `network.json` wifi `credentials[]`；`ssid_pw` 兼容 `password_pw`／`password` |
| manager | `wifi_mgr`（core1、prio 3、stack 6144）；掃描／配對／盲連／30 s 重試 |
| 指令 | `0xF038 WIFI_CRED`（list／add／remove／clear） |

**上板（S3 B）**：add／list／remove／clear、重開機持久化 ✅。
測試憑證只用 `TESTB`／`TESTB2`／`PERSIST`。

**自動連線已驗（A 板）**：`wifi.enable=1`、NVS 一組憑證；開機後
`state=on, ssid=TestAP, ip=1, rssi=-65, cred=1, connected=1`。
修了兩個 reset：NVS namespace `wifi` → `nccred`；`wifi_ap_record_t aps[32]`
由 task stack 移到 BSS、stack 4096→6144。
**未完成**：AP fallback、`mode=ap/apsta` 未移植；B 板測試後未重新列舉。
詳見 [wifi-credentials.md](../03_notes/wifi-credentials.md)。


### 7.53 2026-11-10（PIN／PWM／UART typed config ＋ 驅動）

**照舊專案補齊三段**：

| 段 | 內容 |
|---|---|
| `PIN` | `{GPIO,label,mode,pull,initial}`；`hw_gpio` owner 開機套用、發佈 snapshot |
| `PWM` | `{GPIO,freq,resolution,duty,label}`；LEDC driver（最多 8 通道，timer 共用；**預設 12-bit、duty 0–4095**） |
| `UART` | `{id,baudrate,rxbuf,txbuf,en_settle_ms,GPIO{tx,rx,en}}`；RS485 DE 同步切換 |

**上板（A）**：

- `0xF03B UART_INFO` → `{"ready":1,"port":1,"baud":115200}`
- `0xF03A PWM_INFO` → `count=1`；`0xF039` 設 12-bit duty 0／2048／4095 成功；`0xF03C PWM_STAY` 回 dStay=2048、`0xF03D PWM_ZERO` 回 0
- `0xF036 HW_SNAP` → pin14（input pull-up）= 1
- **OTA 換韌體後設定仍然保留**：`nc_boot` 不再因 `fw_hash` 變更格式化 data；
  用戶 hardware/network config 保留，只補缺檔。
  （**2026-12-10 已改回**：換韌體 → 格式化 `/data`，見 §7.756。）

**未 typed**：SPI／I2C／I80／I2S／ENC／XL9555；`driver.json` runtime merge 未做。
詳見 [hw-pwm-uart.md](../03_notes/hw-pwm-uart.md)。


### 7.54 2026-11-10（LED Controller 規劃，不盲寫 backend）

**背景**：目前沒有 16-lane LED 硬件可測。先寫契約，不再在沒有硬件時盲寫 I80 backend。

- `nc_led` = struct＋ops（init／show／clear／set_pixel）；`dStay` 是停止／歸零的中性值。
- `led.frame`（P，38,400×2）、`led.wave`（S，28,800×2 或 38,400×2）。
- backend 順序：mock（無硬件）→ I80 1 lane → 16 lane → pixel domain。
- 50 FPS 閘門：24-bit 18 ms／55.5 FPS；GRBW 32-bit 24 ms／41.7 FPS；未拍板。
- **只建議先做 L0**（interface＋mock＋host test）；L1 之後要真硬件。

詳見 [led-controller-plan.md](../03_notes/led-controller-plan.md)。


### 7.55 2026-11-11（TCP／UDP／WS 統一在 nc4_bus；S3 WiFi 首測）

**做法**：新增 `nc4_line_net`，三條 adapter 只提供 `read()/send()`；
NC4 framing／parser／link 全部走同一個 `nc4_bus`（**PUSH，跟 UART／CDC 一樣**）。
每條線一個 producer → slots → kick decode。`NC4_MAX_BUSES` 4→8。
S3 WiFi 連上後開 TCP 6000、UDP 6001、WS 8080。

**上板（A，WiFi）**：

| 線 | RTT p50 | p95 | reply/s |
|---|---:|---:|---:|
| TCP | **8.70 ms** | 80.51 | 57.4 |
| UDP | **8.60 ms** | 66.48 | 51.3 |
| WS | **16.75 ms** | 23.40 | 56.3 |

- 已改成 PUSH producer（同 UART／CDC），p50 由 ~12 ms 降到 8.6–8.7 ms；WS 16.8 ms。
- p95 仍 66–80 ms（WiFi／排程抖動）；burst 未重測，仍不可當高吞吐。
- 流量（window=2、20 幀、STATUS sys）：TCP 14.13 KB/s、UDP 28.36 KB/s、WS 11.17 KB/s（NC4 payload）。
- **緩衝管理器有實際用到**：`mem.buf` 見 TCP.slots／TCP.rx／UDP／WS；network 三條線約 57 KB internal，
  `h_int` 只剩約 23 KB；`TCP.slots` abort 182,061（no-client spin）。
  下一步要搬 PSRAM／縮 WS slot／修 abort，否則不可加負載。
- 下一步：P4 ETH 接同一層；buffer 搬 PSRAM；producer／slot 調校。

工具：`tools/net_bench.py`。詳見 [net-lines.md](../03_notes/net-lines.md)。


### 7.56 2026-11-11（NETBENCH 真實統計；network 測試暴露 loss）

- 新增 `0xF040 NETBENCH`：op3 一幀只記帳不回覆；op2 result 回
  `frames／bytes／seq_max／expected／lost／missing／ooo／fps／kbps`。
- **完整 batching 測試（內部 seq 驗證）**：
  有效：TCP 1024 **2.17 MB/s**、WS 4096 **7.26 MB/s**、UDP 512 paced **147 KB/s**。
  不通過：TCP 4096 39/50、WS 512 110/100、UDP 1024 invalid timer、UDP 無 pacing lost 18。
- 50 KB/s 是「一幀一次 send」的 overhead；batching 後到 MB/s 級，但矩陣未全過。
- PSRAM：network slots PSRAM，`h_int` 10.5 KB → 68 KB；lwIP 窗口／mailbox 已放大；
  WiFi `WIFI_PS_NONE`；RSSI -47 dBm，天線不是主因。
- 路由 network↔CDC 尚未完成可重現測試；repo routes 已還原。
- 工具：`tools/net_oneway.py`。


### 7.57 2026-11-11（CDC 式零複製 producer；路由測試卡住）

- TCP/UDP 改 `select → push_begin → recv 直接入 slot`，同 CDC 一樣；WS 用 queue peek＋slot。
- 有效速度：TCP 1024 **1.95 MB/s**、WS 1024 **6.57 MB/s**、UDP 512 paced **159 KB/s**。
- `h_int` 約 68 KB；network slots PSRAM；lwIP/window/socket/WiFi PS 已調。
- **路由 network↔CDC 測試失敗**：同時開 TCP/UDP/WS→CDC 與 CDC→TCP 後，
  A 板 NC4 over USB 完全冇回覆（CDC log 仍出）。已還原 A 的 routes，但未 reboot；
  需要 physical reset，之後一次只測一個方向。**路由器尚未 PASS。**


### 7.58 2026-11-11（網絡 OTA＋網頁 v0；未上板）

- `POST /ota`（raw `.bin`）→ `esp_ota_begin/write/end/set_boot` → reboot。
- `GET /` 最小頁：上傳 `.bin`、看 `/config.json` 前 4000 B。
- 同 WS／`/config.json` 共用 8080 httpd（S3）。
- 安全：**冇 auth／TLS／簽章，只可信 LAN**。
- A 板舊 image 的 8080 仍回 404（server 活著），NC4 無回應；需要 USB 重燒最新 image／physical reset 才可測。
- 完整 Web UI 是獨立任務；v0 只做「開得到、可以 OTA」。


### 7.59 2026-11-11（路由器 PASS；網絡 OTA 0.1.1→0.1.2）

- 路由：network→CDC（TCP/UDP/WS）＋ CDC→network（TCP/UDP/WS）全部 PASS，
  一次只開一個方向；測試 routes 已還原。
- 網絡 OTA：`POST /ota` raw `.bin`，1.18 MB 約 **14.8 s**，0.1.1→0.1.2，
  app hash 改變、reboot 正常；`GET /` 200。
- reboot delay 800 ms → **3 s**，避免 curl 未收到 200 就斷。
- 注意：HTTP 係 single-threaded；同時開雙向 routing 之前要再壓測。


### 7.60 2026-11-11（雙向 stress；緩衝結構；P4 確認）

- TCP↔CDC 雙向各 100 幀：**100/100、100/100**，0.567 s，板子正常。
- 全線雙向（TCP/UDP/WS↔CDC，N=50）：
  net→CDC **134/150**（有掉）；CDC→TCP/UDP/WS **50/50 each**；
  另一次跑到一半 **IWDT reset（rst=5）**。**未 PASS**，要修 CDC TX／forwarding 或降載。
- routes 已還原；A 板 0.1.2 正常。
- 緩衝：`mem.buf` 14 個、total 643 KB；network slots PSRAM，parser rx 仍 SRAM；
  `h_int` 約 80 KB。詳見 [buffer-topology.md](../03_notes/buffer-topology.md)。
- 新 USB `/dev/cu.usbmodem1401` 用 esptool 確認是 **ESP32-P4 rev1.0**（MAC <P4-MAC>）；
  **P4 冇內建 Wi-Fi**，所以「P4 Wi-Fi」不能測。若係 P4+C6 companion 或 C6 板，
  要提供型號／接法；repo 目前只有 P4 ETH 和 S3 WiFi，沒有 C6 port。


### 7.61 2026-11-11（8×8 WS2812 矩陣：I80 波形 ＋ 分區抖動，測試任務）

- 新板 `ports/S3/ESP32-S3-Matrix`（4 MB、無 PSRAM、240 MHz、GPIO14 = LED_DIN）＋
  4 MB 分割表（app 1.5 MB × 2 ＋ FAT 896 KB）。
- 新任務 `test_rgb_led_matrix_tasks`：I80（4 MHz、5 cycles/bit、D0 = GPIO14）
  送 64 顆 × 24 bit ＝ 7,936 B／幀（1.98 ms）→ 預設 **450 fps**，硬上限 460。
- 抖動：效果算出 8.8 定點亮度 → 每幀誤差回饋送 floor／ceil；8 個邏輯區
  （每區一橫行）各自 rate 1..2、phase 錯開。效果：OFF／ZONE1／BREATH／WAVE／
  SOLID／RAMP。
- 指令 `0xF060 MATRIX`（op：stats／effect／dither／color／gain／fps／zone／zmask）。
- **已上板（2026-11-11 21:00）**：USB 首次 `--full` 燒錄、之後 **OTA over NC4**
  （734 KB／4.1 s）。開機正常、CDC → decode0、`rgbmatrix` 跑 core1。
- 時序修正：4 MHz／5 cycles 實測一幀 2.44 ms（只 408 fps，**每幀 late**）——
  esp_lcd 的 I80 每筆交易有 0.24–0.45 ms 固定開銷。改成 **8.889 MHz／8 cycles**
  （12,544 B／幀）＋ **3 格 DMA buffer** → **450.0 fps、late=0、tx_err=0**，全速 606 fps。
- 配置持久化踩雷：舊 firmware 的 NVS `provisioned=1` 令第一次 boot 唔重建 FAT，
  `tasks.json` 冇 seed → `rgbmatrix` 被補成 `[0,0]`（loop 唔開）。用
  `0x1103 STATUS_SET {"System":{"fs_format":1}}` ＋ reboot 重建 FAT 之後正常。
  之後更新一律 `tools/ota.py`。
- 順手修：`tools/board.py list` 讀 `psram: null` 會 crash；C3 port 的
  board.json 與 sdkconfig 對不上（flash 40M、console UART0）→ `board.py check` 0 錯誤。
- 詳見 [rgb-matrix-dither.md](../03_notes/rgb-matrix-dither.md)。


### 7.62 2026-11-14（RING 的 SPSC 修正：consumer 唔再 reset producer）

- 覆核 §7.61 之後的 RING 提交時發現：`nc_buf_skip()` 在消費清空時把 `st_in`／`st_out`
  一齊歸零，違反「producer 只寫 in 側、consumer 只寫 out 側」的 SPSC 契約。
  producer 在 `memcpy` 與發佈 `st_in` 之間被歸零，發布的位置就會指錯。
- Host 兩 thread 重現（64 B RING、每次 1 B）：3,000,001 B 錯位 **2,226 次**；
  修正後三次都 0。
- 修法：加 `st_rd`／`st_wr` 物理位置各自維護（`nc_buf_t` +8 B），熱路徑少一次 `%`；
  `nc_buf_handover()` 同步歸零。
- 驗證：`buf_test` 新增單 thread 斷言＋`RING SPSC` 兩 thread 測試（舊實作 FAIL）；
  `run_all.sh` **10/10**；
  S3-Matrix（`--tests`）、P4-C6、C3 建置通過。**板上未驗**（今日冇接板）。
  現時 parser 係同 task 寫入＋解析，所以板上未見症狀；B1 改成跨 task 才會踩到。
- 詳見 [buffers.md §12.6](../03_notes/buffers.md)。

### 7.63 2026-11-14（上板驗證 RING 修正；0xF032 支援無 PSRAM 板）

- 兩塊板都換成含 §7.62 修正的 `--tests` 映像（S3 `08ca63ad`、P4 `359bd9b8`）。
- `0xF02F PARSER_SELFTEST`：S3／P4 都 `parser_ring:true`、2,000 幀全到
  （S3 ring 157.2 ms vs 線性 165.0 ms；P4 76.7 vs 75.2 ms）。
- `0xF032 BUF_TEST`：P4 **11/11**；S3-Matrix（4 MB、無 PSRAM）修正前因
  `t.psram` 建不到，整個測試被外層 `if` 跳過、誤報 11 項失敗。改成
  「SRAM 照跑、PSRAM 三項（s2p／p2p／p2s）標 skipped」之後，S3 回
  `fail:0, total:8, psram:0`。
- P4 第一次經 USJ OTA 1.06 MB：**175 s（~6 KB/s）**；S3 CDC 661 KB：6.8 s
  （~97 KB/s）。根因量到了：主機 raw write 4 KB 到 USJ = **640 ms**（6.4 KB/s）
  ＝ 64 B USB packet × 10 ms FreeRTOS tick；不是 flash／OTA handler。
  與 [usb-config §0.1](../03_notes/usb-config.md) 的「USJ 4 KB 上傳 0.94 s」
  同一個數量級，是拉取式輪詢的既有上限。
- P4 下載模式（ROM `rst:0x17`、`boot:0x317 DOWNLOAD`）用 esptool 燒 app 至
  `0x20000`，讀回 SHA-256 與 artifact 一致；燒完要**放開 BOOT** 才會離開
  download mode 並 boot 新 app。

### 7.64 2026-11-14（mutex 成本、atomic A/B、USJ 大回覆）

- 新測試指令 `0xF042 MUTEX_BENCH`：無競爭 mutex `take+give` 一對
  **S3 4,051 ns／P4 3,956–3,985 ns**（約 2 µs/op）。
  decoder 鎖每個有 handler 的幀一次（1 KB 幀 parse ~78 µs → ~5%）；
  forward 鎖每轉寄幀一次（＋一次 copy）。
- `NC_BUF_RING_ATOMIC`（0=plain、1=C11 atomic）A/B：
  S3 `ring_real` 261.5→259.8 MB/s（**−0.6%**）、`0xF02F` 量不到差；
  P4 的 ring／linear 同步快 5%（linear 唔經 RING），屬 build／環境變異，
  無法從 P4 分辨 macro 效果。**default 保持 plain**，見
  [buffers.md §12.7–12.8](../03_notes/buffers.md)。
- P4 USJ 的 `0xF02B`（~2–3 KB 回覆）會 timeout：`usb_jtag_send` 100 ms deadline
  截斷；`0xF02F`／`0xF032` 等小回覆正常。要量 P4 大結果，先處理 TX deadline
  或分塊回覆。

### 7.65 2026-11-16（ports 兩層：hardware／project；firmware 預設 codegen）

- `ports/` 拆成 `hardware/<chip>/<board>/`（硬體事實：board.json／wiring.json／driver.json／
  sdkconfig／partitions）與 `project/<chip>/<board>/`（項目：project.json／data/config）。
  同一塊硬體可以配多個 project；build 用 `-DPORT` ＋ `-DPROJECT`。
- 新 `tools/ncportgen.py`：build 時把 `wiring.json` 編成 `nc_port.c`（static const
  `nc_hardware_cfg_t`）＋ `preset_hardware.json`。firmware 不再 embed／runtime 解析 wiring JSON；
  `nc_cfg_defaults_hardware()` 直接回傳 generated 表（weak symbol，host test 退回 `k_hw`）。
- 字典→數值：`phy_type` → enum；link 的 `iface`／`service`／`mem` 由 char[8]/[6] → 各 1 byte
  （每個 link 省 22 B），比較不再 `strcmp`。JSON 對外仍然寫字串。
- 能力碎片分層：`eth-rmii`／`wifi-hosted-c6` 留在 hardware；`nc4-ws`／`nc4-udp` 移到 project。
  `board.py sync` 分別寫兩層的 `sdkconfig.defaults`。
- P4-ETH 補 32 MB 分割表（`hardware/P4/ESP32-P4-ETH/partitions.csv`）：app slot offset 不變，
  `data` 由 7 MB 增到 23 MB。套用要 `--full`；OTA **不能**改分割表。
- 驗證：`board.py check` 0 error；`ncportgen` 五塊板都產生成功；host 端用 Zig cc
  編譯 `cfgstruct_test` **133/133 通過**、generated `nc_port.c` 可編譯並跑出正確預設。
- **完整 IDF 6.1 build 通過**（WSL Ubuntu + `/home/user/git/s31-verify/esp-idf` v6.1）：
  P4-ETH `0xff040`（1020 KB，app 分區剩 75%）、S3-N16R8 `0x118e90`（1.1 MB，剩 73%）。
  P4 分割表實際解出 `data 0x820000 23M`，與 `partitions.csv` 一致。
- build 期間修了三個 IDF 6.1 相容問題：
  1. `component_get_requirements` 用 `cmake -P` 重新 include `main/CMakeLists.txt`，
     不能在裡面跑 `add_custom_command`／`add_dependencies`／`target_*`；
     已用 `CMAKE_SCRIPT_MODE_FILE` 分開 script mode 與正常 configure。
  2. 那個 context 也看不到 `-DPORT`／`-DPROJECT` cache 變數；`make.py` 改為在命令前
     加 `NC_PORT`／`NC_PROJECT` 環境變數，top-level CMake 亦 `set(ENV{...})` 傳下去。
  3. `NC_MEM_PSRAM` 與 `nc_mem.h` 的 heap class 撞名；config 的 enum 全部加 `NC_CFG_`
     prefix（`NC_CFG_MEM_*`／`NC_CFG_IFACE_*`／`NC_CFG_SVC_*`／`NC_CFG_PHY_*`）。
- 清理：刪除 `docs/03_notes/hardware-config.md`（preset 表設計已被 generated defaults 取代）、
  舊 `ports/<chip>/` 空目錄、`main.c.bak`、0-byte 的 `sdkconfig.p4c6`／`_p4_usb.log`。

### 7.66 2026-11-16（建置產物集中：`artifacts/build/<chip>_<board>/`）

- `firmware/build`、`build_c3`、`build_p4`、`build_p4c6`、`build_s3` 全部移除（共 ~1 GB）。
  新版 `make.py` 用 `-B artifacts/build/<chip>_<board>` 和
  `-DSDKCONFIG=.../sdkconfig`，每塊板有自己的 build dir 與 sdkconfig，不再互相洗 target。
- `.bin` 集中：`artifacts/<board>.bin`（最新 app）＋ `artifacts/<board>/`
  （`esp_net_core.bin`、`bootloader.bin`、`partition-table.bin`、`ota_data_initial.bin`、
  `flash_args`、`manifest.json` sha256）。中間檔只留在 `artifacts/build/`。
- `make.py clean` 清 `artifacts/build/`＋舊 `firmware/build*`／`sdkconfig*`；
  `--all` 連 `managed_components`／`dependencies.lock`。
- `make_config.json` 新增 `build.build_dir`（預設 `<output_dir>/build`，可指到專案外）。
- 驗證（WSL IDF 6.1）：P4-ETH `0xff040`、S3-N16R8 `0x118e90`；兩個 build dir 並存，
  S3 build 沒有再出現「target 由 esp32p4 改成 esp32s3」的清理步驟。

### 7.67 2026-11-16（config 分層：link schema 正規化＋最小預設）

- `system.json` 的 link 改成 canonical：`kind` 只寫 transport、`iface` 分開、
  `port`／`rx` 在 link 頂層；`cfg.port`／`cfg.rx` 仍然接受但 `board.py check` 會提醒。
  冇 `name` 時由 `iface+kind+index` 生成（`eth_tcp0` / `wifi_udp1`）。
- 五塊板的 project seed 已全部正規化；舊 composite kind 與 `cfg` 只留兼容路徑。
- `main.c` 補第 ① 層最小預設：冇板級 `system`／`network`／`tasks` 時，
  `seed_presets()` 會寫入 `{"version":1,...}` 骨架，`config/` 四個檔一定存在。
- 驗證：`cfgstruct_test` **140/140**；P4-ETH `0xff2e0`、S3-N16R8 `0x1190e0` 建置通過。
- 下一步缺口：`network.json` 仍然是 `nc_wifi.c`／`nc_net_lines.c`／`nc_net_raw.c`／`main.c`
  各自讀，沒有單一 typed `nc_cfg_network()`；`driver.json` 仍然 build-time。

### 7.68 2026-11-16（ports 命名公約；P4-C6 正名 FireBeetle2；新增 S3-Mini-Nano）

- **命名公約（新）**：`ports/README.md` §10。硬體板目錄名／`name`／project 名一律
  **`<CHIP>-<Identity>`**（晶片在最前、ASCII 英數與 `-`、每個詞大寫開頭）；
  品牌／型號／板本不放名字，寫 `board.json` 的 `brand`／`model`／`rev`；
  project 名 = 目錄名（多 project → `<硬體板>-<用途>`）。
  **改名必須留 `aliases`**：舊名照樣 `make.py build` 得到，alias 只影響解析，
  不改 `-DPORT`／`-DPROJECT`、不影響 `artifacts/<board>.bin`。
- `tools/board.py`：`check` 新增代號格式、晶片前綴、`name`↔目錄一致、`aliases` 格式與
  **alias 撞名** 檢查；`new` 支援 `--brand/--model/--rev/--alias`，並修正 `--wifi`
  對「晶片原生 radio」（S3／C3…）誤寫 `wifi-hosted-c6` 碎片的問題。
- **改名**：`ESP32-P4-C6` → **`ESP32-P4-FireBeetle2`**（DFRobot FireBeetle 2
  ESP32-P4／SKU **DFR1172**，ESP32-P4R32）。hardware 與 project 目錄、`name`、
  `project.json.hardware` 全部同步；`aliases` 保留
  `ESP32-P4-C6`／`P4-C6`／`ESP32-P4-FireBeetle`／`FireBeetle2`。
  實測 `board.py resolve ESP32-P4-C6`、`resolve P4-C6`、`resolve FireBeetle2`
  都命中同一塊板。
- **同一塊板的事實修正**（rename 時一併做）：
  1. `features.usb` `"otg-fs"` → **`"otg-hs"`**。2026-11-11 實測另一邊 USB-C
     枚舉 `303A:4003`，走 UTMI HS（pin 49/50）；RST 旁那個孔是 USB-Serial-JTAG
     （FS_PHY1 GPIO24/25，`303A:1001`）。兩個孔互換不了。
  2. **板子冇乙太網**（DFR1172 官方介面冇 ETH）：`features.eth` `"rmii-ip101"` →
     `"emac-only"`；`wiring.json` 的 `ETH.enable` 1→0、腳位 -1。
     `eth-rmii` profile 保留只為令 P4 的 EMAC 程式碼保持可編（`CONFIG_SOC_EMAC_SUPPORTED`），
     runtime 唔會再嘗試起 ETH。
  3. `README.md` 由 `board.py new` 模板改成真實板卡說明（兩個 USB-C 分工、hosted C6、
     TF／SDIO 腳位未從 schematic 核對）。
- **新增** `ESP32-S3-Mini-Nano`（通用白牌「S3-MINI Nano」／模組 S3-N16R8）：
  16 MB flash @80 MHz DIO、8 MB octal PSRAM @80 MHz、CPU 240 MHz、Wi-Fi。
  `console` 暫定 `usb-serial-jtag`；`wiring.json` 全部 `enable=0`（腳位未實測）。
  project seed：`system.json`（`usb_jtag` ＋ `UART` 兩條 link，decode0／decode1）、
  `network.json`（`wifi.enable=0`）。`aliases`：`S3-Mini-Nano`。
  README 寫明上板要先確認兩件事：USB 係原生（USJ）定 CH340 橋（要改 `console=uart0`）、
  GPIO 排針腳位。
- **驗證**（本機 macOS／IDF **6.0.3**，非平時的 WSL 6.1）：
  - `board.py list`：**7 塊硬體板 × 7 個 project**；
    `board.py check` **0 error**（4 個「冇 driver.json」warning，全部 USB-only 板）。
  - `ncportgen` 7 塊板全部產生成功：FireBeetle2 `ETH present=true enable=false`、
    S3-Mini-Nano 冇任何已啟用匯流排。
  - build 通過：`ESP32-S3-Mini-Nano` **`0x114f90`（1.1 MB，app 73% free）**、
    `ESP32-P4-FireBeetle2` **`0xfd5f0`（1013.5 KB，75% free，16 MB 分割表）**。
  - host tests：10/11 OK；`cfgstruct_test` 在 macOS/clang 因 weak symbol
    `nc_port_hw_defaults` 連結失敗 —— **pre-existing**（本次冇改 `sys/config`；
    `portgen_test` 反而 OK）。Linux/WSL 上應照舊全綠。
- **未做**：S3-Mini-Nano 上板（USB 型態／腳位／console 要實測才定案）；
  FireBeetle2 只改名＋修正事實，冇重燒（今日未確認接住的是哪塊板）。

### 7.69 2026-11-16（修正：project 層只放 runtime 設定；能力碎片回 hardware；清舊殘渣）

- **設計修正**：`project`（`ports/project/<chip>/<board>/`）**只放 runtime 設定**
  （`project.json` ＋ `data/config/*.json`），**冇 `sdkconfig.defaults`、冇 `profiles`**。
  理由：同一塊硬體的 build 只有一個（binary 是 per chip/board）；project 是部署／用戶設定，
  換部署不應改變 build 能力。之前把 `nc4-ws`／`nc4-udp` 放 project，等於同一塊板
  每個 project 一個 binary，與「硬體板 = 一份描述」矛盾。
- 改動：
  - 刪 `ports/project/P4/ESP32-P4-ETH/sdkconfig.defaults`。
  - `nc4-ws`／`nc4-udp` 由 `project.json.profiles` → **`hardware/P4/ESP32-P4-ETH/board.json`
    的 `profiles`**（連同原有 `eth-rmii`，共 3 個）；`board.py sync` 後 hardware
    `sdkconfig.defaults` 出現 `eth-rmii`／`nc4-ws`／`nc4-udp` 三個 marker 區塊。
  - 7 個 `project.json` 全部移除 `profiles`；`board.py check` 見到 project 有 `profiles`
    或 `sdkconfig.defaults` → **error**，`cmd_new --project` 亦唔再寫 `profiles`。
  - `firmware/CMakeLists.txt` 唔再 append project 的 sdkconfig（若見到只出 WARNING）；
    `tools/ncbuild/doctor.py` 的 defaults mtime 唔再計 project；
    `make.py config` 只顯示 hardware profiles。
  - 精確語意：project 不影響 Kconfig／能力；但其 `data/config` 會作為 `F.preset`
    **嵌進 image**，所以換 project 預置內容仍然要重 build。
- **舊殘渣清理**：
  - `firmware/build/`（**318 MB**；舊版 build，`project_description.json` 仍指向已刪的
    `ports/P4/ESP32-P4-C6`）、`firmware/sdkconfig`（112 KB）、`firmware/sdkconfig.old`（92 KB）
    → 全部刪除（新版 make.py 只用 `artifacts/build/<chip>_<board>/sdkconfig`）。
  - 舊 `ports/P4/`、`ports/S3/` 空目錄（只剩 `.DS_Store`）→ 刪除。
  - 全 repo `.DS_Store` → 刪除。
  - `artifacts/` 舊板名 `ESP32-P4-C6*`（14 個 bin/json）→ 搬到
    `artifacts/legacy/ESP32-P4-C6/`（保留可回滾，不再混在 `artifacts/` 頂層）。
- **驗證**：
  - `board.py sync` 7 塊板；`board.py check` **0 error**（4 個 USB-only 板冇 driver.json 的 warning）。
  - project 層 scan：`find ports/project -name 'sdkconfig*' -o -name '*.defaults'` → 空。
  - `python3 make.py build ESP32-P4-ETH` ✅ `0xfacd0`（1003.2 KB，app 分區 76% free）；
    IDF 6.0.3／macOS。build 後 hardware sdkconfig 三個 profile 區塊齊全。
  - `make.py config ESP32-P4-ETH` 只列 hardware profiles
    `eth-rmii, nc4-ws, nc4-udp`（project 一行唔再顯示 profiles）。
- 未做：FireBeetle2／S3-Mini-Nano 上板；`network.json` typed 層仍是缺口。

### 7.70 2026-11-16（建置可選 project：`--project`／`--no-project`／default；修 CMake preset 從未嵌入）

- **建置選擇（快捷版）**：
  - `python3 make.py build ESP32-P4-ETH` → 硬體 ＋ **default project**
  - `python3 make.py build ESP32-P4-ETH --project Demo` → 指定 project
    （短名可、不分大小寫；`demo` 會 suffix-match `ESP32-P4-ETH-Demo`）
  - `python3 make.py build ESP32-P4-ETH --no-project` → **純硬體**
  - **default 判定**：`project.json` 的 `"default": true`；否則同名 project
    （`ports/project/<chip>/<board>/`）就係慣例 default；每塊板最多一個；
    兩者都冇 → 純硬體（冇 project 預置）。
  - 7 個現有 project 已全部明寫 `"default": true`。
  - 非 default 的 build 用獨立 build dir／artifacts 名：
    `<硬體板>__<project 目錄>`；`--no-project` 而塊板有 default 時叫 `<硬體板>__bare`，
    唔會蓋走 default 的 image。
  - 建 project：`board.py new --project Demo --hardware ESP32-P4-ETH`
    → 自動命名 `ESP32-P4-ETH-Demo`；加 `--default` 就設為該板 default
    （已有 default 會拒絕並指出係邊個）。
  - 檢視：`board.py projects`／`make.py projects`（default 會標）、`board.py list`
    （default ＋ `(+N)`）、`make.py config <板> --project …` 會印輸出名。
- **修到一個大 bug：project 的 `data/config` 由 ports 兩層重構後從未嵌入 firmware。**
  - 原因：top-level `firmware/CMakeLists.txt` 用普通變數 `PROJECT_DIR` 指向
    `ports/project/...`，但 CMake 的 `project()` 會把 `PROJECT_DIR` 設成
    「本 project 的 source dir」= `firmware/`。component CMakeLists（`main/CMakeLists.txt`）
    見到嘅 `PROJECT_DIR` 已經係 `firmware`，所以
    `EXISTS "${PROJECT_DIR}/data/config/system.json"` 永遠 false →
    `NETCORE_HAS_PRESET_*=0`，seed 永遠只用 `main.c` 的內建最小骨架。
    症狀：無論揀邊個 project，燒上去的 `/data/config` 都係同一份 —— project 形同虛設。
  - 修法：改名 **`NC_PROJECT_DIR`**（top-level ＋ `main/CMakeLists.txt`），避開 CMake
    內建變數；加註解提醒。
- 連帶修 `-Werror=unused-const-variable`：preset 齊全時 `k_min_system`／`k_min_network`／
  `k_min_tasks` 同 `seed_text()` 變成 unused → 用 `#if !NETCORE_HAS_PRESET_*` 包住
  （純硬體 build 仍然用得著骨架）。
- **驗證**（IDF 6.0.3／macOS，P4-ETH）：

  | build | image | 實際嵌入的 preset（`nm` 對 ELF） |
  |---|---:|---|
  | default | `0xfcff0`（1012.0 KB，**+8,992 B**） | hardware＋system＋network＋tasks |
  | `--project Demo` | `0xfad60`（1003.3 KB） | hardware＋system＋network |
  | `--no-project` | `0xfacd0`（1003.2 KB） | hardware only |

  - 三個 build dir／artifacts 名並存，互不覆蓋；
    `ESP32-P4-ETH.bin`、`ESP32-P4-ETH__ESP32-P4-ETH-Demo.bin`、`ESP32-P4-ETH__bare.bin`。
  - `board.py check` 0 error（4 個 USB-only 板冇 driver.json 的 warning）。
  - 測試用 Demo project 與其 build／artifacts 已刪除（`board.py new --project Demo ...`
    一條指令即可重建）。
- 文件：`ports/README.md` §3／§3.1、`docs/03_notes/ports-layout.md` §3、`README.md`
  快速開始、`make.py --help`。

### 7.71 2026-11-16（回顧啟動程序；更新 boot／core-timeline／architecture 三張圖）

- **`boot.svg`**（[tools/boot_diagram.py](../../tools/boot_diagram.py)）按現行程式重寫，並補回
  最近兩個改動的影響：
  - **B02 storage+cfg**：掛 FAT／WL → boot record（首次／`fs_format` 才格式化）→
    **seed 出廠 preset（build 揀的 default／--project，嵌進 firmware）** →
    讀 config（system／hardware／tasks；network 仍由各模塊自己開檔）→ cID／SD。
  - B03：核數收斂 ＋ USB 人格由「晶片能力＋links[]」定；B04 claim 範圍寫明
    SDIO／ETH／PIN／PWM／UART；B05 改「PWM 安裝、ETH `enable=1` 才起、
    `system.routes` 定線→組」（FireBeetle 的 ETH.enable=0 是實例）；
    B06 寫明「有線到 core1 才建第二個 decoder」；B07 net lines 宣告＋Wi-Fi 兩道閘；
    B08 測試映像掃 `.nct` / `.nce`＋帳本；B10 改為 net lines start＋USB／UART bus。
  - **新增 Panel C「B02 的 seed：三個來源、一個方向」**：
    `F.default`（`nc_port.c`）→ `F.preset`（build 揀的 project）→ `F.live`
    （`/data/config`；只缺檔才寫，存在就一個 byte 都唔改）。
  - Panel A 更正：ctx = **6 個決定欄位 ＋ ready 能力位帳**（之前寫「六個欄位」）。
  - Panel B 更正位元帳：只到 B02 = **0x0007**、過 B03 = **0x001f**
    （舊圖寫 0x0017，錯）。
  - 表頭「① 階段」縮短，避免同「② 做什麼」重疊。
- **`core-timeline.svg`**（[tools/core_timeline.py](../../tools/core_timeline.py)）：
  B02 描述改為「掛 FAT／WL、boot record、seed 出廠 preset、config（system／hardware／tasks）」；
  ctx 註腳改「cores／usb_*／usb_core＋ready 帳」。
- **`architecture.svg`**（[tools/arch_diagram.py](../../tools/arch_diagram.py)）：
  Panel 05 的 storage+cfg 卡改「掛 FAT；seed→nc_port 預設」；
  footer 配置鏈改「`F.wiring`（build 時編成 `nc_port.c`）→ `F.preset`（build 揀的 project）
  → `F.live`（`/data/config`）→ NVS」。
- 連帶修正：[boot.h](../../firmware/main/boot.h) 的 ctx 欄位數與 `NC_CAP_CONFIG`
  註解（唔再寫「network 已載入」）；[naming.md](../03_notes/naming.md) 的 B02／B05 對照。
- **驗證**：三個 generator 重跑（boot 1680×1404、core-timeline 1720×1658、
  architecture 1720×1510）；用 headless Chrome 逐張 render 檢查文字冇重疊／爆格。
- **未改**：core-timeline 的 ms 數字仍是 2026-11-08 舊 build 的量測值。
  project preset 真正嵌入之後，B02 要多寫幾 KB seed（成本可能微升），要重新量才更新。

### 7.72 2026-11-16（網絡線路圖重畫：service claim＋HTTP static 邊界；修正舊模型）

- **問題**：`network-lines.svg` 同 7.71 更新過的圖仍然用舊網絡模型 ——
  HTTP 寫 `/config.json`、`/ota`、`POST .bin`；architecture 仲寫「網絡 OTA」；
  boot／core-timeline 的 B10 仲寫「net／WS／UDP」舊路徑。另外 `net-lines.md`
  寫「冇 iface、冇 service」，同最新 canonical（kind＋iface＋index）相反。
  使用者指出「圖片唔係最新設定」——正確。
- **先對照現行 code**（2026-11-16 HEAD）：
  - `nc_net_lines.c` 的 `service_claim()`：`kind=http` 或 `tcp:80` → HTTP；
    `kind=ws` 或 `tcp:8080` → WS；其他 net kind → NC4。
  - `nc4_web.c` 只剩 static GET/HEAD；`nc4_ota_http.c`／`nc4_http.c` 已刪；
    HTTP 冇任何寫入 endpoint。唯一 OTA＝NC4 `0x22xx`。
  - WS 係 line task 自己 handshake／binary frame → `nc4_bus` push slot → decoder。
  - `nc4.routes[].out` → line core；HTTP 固定 core 0。
  - `iface` 仍只係 metadata（bind `INADDR_ANY`）；legacy 路徑仍在；
    `rawbench` 係測試 endpoint；上限 `NC_CFG_MAX_LINKS`／`NET_MAX_LINES`／
    `NC4_MAX_BUSES` = 8。
- **`network-lines.svg` 重寫**（[tools/net_arch_diagram.py](../../tools/net_arch_diagram.py)，1800×1340）：
  - 01 canonical config（`kind:"tcp", iface:"wifi", index:1, port:6000, rx…` →
    `wifi_tcp1`）＋ managed line 規則。
  - 02 line 卡：TCP／UDP（NC4）、WS（自寫 handshake，NO HTTPD）、HTTP（STATIC ONLY）。
  - 03 service claim 表：`tcp:80`→HTTP、`tcp:8080`／`kind=ws`→WS、其他→NC4；
    config 的 `service` 只係 legacy／提示。
  - 04A NC4 path（socket／frame → line slots → nc4_bus → decoder → action）；
    04B web path（httpd → static handlers；NO NC4、冇 `/config.json`、冇 `/ota`）。
  - 05 boot order（B07 line buffer 先、B10 `nc_net_lines_start`）。
  - 06 限制／legacy（iface 未 bind、上限、舊路徑、rawbench）；
    07 驗證數字（P4-ETH／S3 WiFi／P4-C6，2026-11-16）。
- **其他圖／文件同步**：
  - `architecture.svg`：L2 改「bus_net：TCP／UDP／WS；HTTP 係獨立 static service」；
    動態路徑句改「NC4 的線…同一個 parser；HTTP 係獨立 static service，唔經 decoder」；
    PUSH slots 改「格數／大小由 `links[].rx` 決定」。
  - `boot.svg` B10 改「net lines start：NC4／WS service 各自 listener；HTTP 獨立 static」。
  - `core-timeline.svg` B10 改「`nc_net_lines_start()`：listener／httpd（service claim）」，
    移除舊 `nc4_udp` 描述。
  - [net-lines.md](../03_notes/net-lines.md) 重寫：canonical schema、service claim、
    HTTP 邊界、限制／legacy。 [line-identity.md](../03_notes/line-identity.md)
    加 banner：該頁「複合 kind、無 iface／service」係中間設計，已被取代。
- **驗證**：四個 generator 重跑；XML parse；headless Chrome 逐張 render 檢查，
  修正 03 service claim note 壓住最後一列、architecture 動態句子與 PUSH 卡文字。
  預覽存 `artifacts/previews/`。
- **未改**：legacy 路徑仍在 code（network-architecture-audit §2）；要 compile out 係另一步。
  `iface` 真正 bind／同 port ETH＋WiFi 分離仍未做。

### 7.73 2026-11-16（啟動階段圖詳細化：boot.svg 重畫＋新增 boot-cores.svg）

- **問題**：boot.svg 只有 11 行抽象摘要，冇講每階段實際做什麼、決定什麼、什麼條件下
  某個通道／任務才會啟動、又喺邊個核跑。使用者要求更仔細。
- **boot.svg 重畫**（[tools/boot_diagram.py](../../tools/boot_diagram.py)，1960×1702）：
  每階段五欄：① 階段（B01…）② **做什麼（實際順序）** ③ **決定／分支（◇D1–D12）**
  ④ **產出／去哪裡** ⑤ **失敗／跳過**；底部再列階段語義（needs→SKIP、fn→FAIL、
  optional→WARN）、10 個能力位、ctx 欄位、四條硬性次序。
- **新增 boot-cores.svg**（[tools/boot_cores_diagram.py](../../tools/boot_cores_diagram.py)，1960×1858）：
  - **D. 決策表（12 項）**：D1 boot record（格式化？）／D2 config 缺壞／D3 核數／
    D4 USB 人格／D5 ETH／D6 routes→核／D7 managed vs legacy／D8 每條 line 建唔建／
    D9 任務 level／affinity／D10 WiFi／D11 .nct／D12 rawbench；
    每項寫「條件（輸入）→ 決定（結果）→ 影響／落點」。
  - **C. 核落點**：6 條規則（app_main 固定 core0；line core＝routes 第一個 decodeN；
    producer 必須同 bus 同核；SYSTEM／tenant 任務核；WiFi＝core1 clamp；測試／ncm）
    ＋ core0／core1 兩條 lane，逐個 object 寫明「什麼條件下才會出現在這個核」。
  - **S. 唔啟動矩陣（9 項）**：ETH／TCP、新 net line、legacy 網絡、USB stack、MSC、
    WiFi、任務 loop、.nct、rawbench 各自的「唔啟動條件」。
  - **F. 總閘**：B02 `storage+cfg` 失敗 → CONFIG 唔 give → B03 之後全部 SKIP
    （B11 account 仍跑，之後只剩心跳）；壞 config ≠ storage 失敗，degraded 仍會開機。
- **對照來源**：`main.c` ph_boot…ph_account、`boot.c` needs/gives、`nc_task.c`
  （level／affinity／enabled／ layer）、`nc_net_lines.c`（service claim／line core／
  buffer）、`nc_wifi.c`（兩道閘／mode／credentials）、`nc4_router.c`（routes→核）、
  `nc_net_raw.c`、`nc4_web.c`。
- **驗證**：兩個 generator 重跑；XML parse；headless Chrome render 檢查
  （修 fail 欄越界、加自動斷行、決策表兩行條目間距）。
- **其他**：`docs/00_pm/README.md` 加「圖」清單；`naming.md` 圖表清單加 boot-cores.svg；
  預覽存 `artifacts/previews/`。今次只改圖／文件，冇改 firmware code。

### 7.74 2026-11-16 晚（line schema 回到 composite kind；buffer 預設改成量測值）

- **決策**：line 的身份回到 **`kind + index`**，`kind` 是 composite（`eth_tcp`／`wifi_tcp`／
  `eth_udp`／`wifi_udp`…），**config 不再寫 `iface`／`service`**；`name` 由 `kind + index`
  生成，仍然可以用 `name` 覆寫。這是 2026-11-16 凌晨 `1862675` 的方向，之後短暫改成分開
  `kind`＋`iface`，現回到 composite（`line-identity.md` 的模型）。
- **Config**：七個 project 的 `system.json` 全部轉 composite kind＋index；
  `uart`／`usb_jtag`／`cdc` 都補 `index` 並移除 `name`，全部由 `kind + index` 生成；
  firmware 的 UART lookup 已改成 by-kind（USB 本來就係）。P4-ETH／N16R8 的 `rx` 移除，
  改用預設；Matrix（4MB／無 PSRAM）保留 1-slot 覆寫。
- **硬體設定整理**：`ports/hardware/_chips/*.json` 的 `usb.link` 對齊
  `nc_cfg_chip.c` 的 `usb_jtag0`／`cdc0`；CMake 補 `_chips/*.json` dependency，
  改晶片表會真正觸發 `ncportgen`（之前改了不會 regen，生成檔與來源不一致）；
  C3 `console` 正規化為 `uart0`；S3 四塊板 CPU 預設一律 240 MHz（N16R8 由 160 改 240；
  要降頻改該板 `sdkconfig.defaults`＋`board.json`，`--fresh` 才生效）；
  Mini-Nano `system.json` 補 `usb`／`log_debug_mode`；四個未 seed `tasks` 的 project
  全部補 `tasks.json`＋seed（否則 `nc_cfg_append_obj()` 缺檔會靜默失敗）；
  清掉 `.DS_Store`；[ports/README.md](../../ports/README.md) 新增 §10.5 現有硬體設定表。
- **Buffer 預設**：`nc_cfg_rx_default()` 由舊的 TCP 8 slots／WS 4×1,024／UDP 4×1,024，
  改成 2026-11-15 量測公約數：`TCP 2×8,205`、`UDP 1×8,205`、`WS 2×8,192`
  （`net-test-matrix.md` §4.6）。4MB／無 PSRAM 的板仍然要自己覆寫 1 slot，
  否則會把內部 RAM 食光（S3 2 slots SRAM 會餓死 WiFi）。
- **Route 容錯**：`routes[].out` 指向不存在／未啟用的 link → 只忽略該格（同行
  `decode0` 照常生效）；`in` 不存在／未啟用 → 跳過該行。`link_audit()` 由 `ESP_LOGE`
  降為 warning。打錯名不再令整張路由表被拒收或令開機停。
- **`tools/board.py check`**：改為檢查目標 schema —— 網絡 kind 必須 composite、
  不可有 `iface`／`service`、必須有 `index`、`(kind,index)` 不可重複；
  舊 `cfg.port`／`cfg.rx` 仍然提醒。
- **驗證**：`python3 tools/board.py check` 0 error；S3-Matrix build 成功
  （`0x1138e0`，app 分區剩 28%）＋ P4-ETH（`0xFCFA0`，75%）
  ＋ N16R8（`0x1178c0`，73%）。文件同步：`net-lines.md`、`line-identity.md`、
  `config-layers.md`。
- **未完成**：service registry／claim API；`iface` 真正 bind（ETH／WiFi 同 port 分離）。

### 7.75 2026-11-16 晚（USB 配置地圖、S3-Matrix OTG MSC、CPU 240、NCM 前 gap）

- **文件**：
  - 新增 [usb-layers.md](../03_notes/usb-layers.md)：晶片能力 → 板子 → build → 用戶
    config 的五層、每顆晶片幾條 USB 通道、S3 開 MSC 的完整步驟與 console 取捨。
  - 新增 [cpu-frequency.md](../03_notes/cpu-frequency.md)：build-time 預設 vs 執行期
    調頻（未來測試）；現階段 S3 全部 240 MHz。
- **S3-Matrix 與 S3-Mini-Nano 改為 USB OTG MSC**：
  - `system.json`：`links[].kind="cdc"`、`usb.msc=1`、`usb.cdc_log=1`；route `cdc0→decode0`。
  - `sdkconfig.defaults`：`CONFIG_ESP_CONSOLE_NONE=y`、`CONFIG_ESP_CONSOLE_SECONDARY_NONE=y`
    （OTG 與 USJ 共用 PHY，不能同時用 USJ console）。
  - 上板後預期主機見到 `NC-xxxx` MSC ＋ CDC serial；bootloader 早期 log 冇，app log 由 CDC 出。
  - build：Matrix `0x112b10`（28% free）、Mini-Nano `0x114ab0`（73% free）。
  - **現時連接的是 Mini-Nano**（`/dev/cu.usbmodemD885ACD42F2C1`，原生 USB）；
    未 flash／未上板實測 MSC。
  - 其餘 S3（N16R8／SuperMini）仍是 USJ console、`msc=0`。
  - P4-FireBeetle2 補 `CONFIG_NETCORE_USB_OTG_HS=y`：`features.usb="otg-hs"` 之前
    只在 board.json 寫，build 沒開 HS；現在一致，build `0xfe2c0`（75% free，未上板實測）。
- **S3 CPU**：四塊全部 240 MHz（N16R8 由 160 改）；要降頻改
  `board.json`＋`sdkconfig.defaults`，`--fresh` 才生效。執行期調頻未實作。
- **圖**：`network-lines.svg`、`boot.svg`、`boot-cores.svg` 已按 composite kind、
  route 容錯、USB console／OTG、D11（WAMR 未接）重畫；`architecture.svg` 沿用。
- **NCM 前仍未做好**：
  1. NCM 執行後端（WAMR）未接；`.nct` / `.nce` 現在「登記得到、跑不到」。
  2. D9 外部任務掃描要拆「probe→declare」與「B08 load」兩步；manifest v2
     （name／level／require／provide／param／doc TLV）未做。
  3. 效果掃描（`/data/pixel/effects`）與 service registry／claim API 未做。
  4. USB 多通道（P4 三條 PHY）未做；目標改成**資源註冊＋claim**
     （`nc_usb_port_register()`／`nc_usb_claim()`），唔係 `usb.ports[]`／`functions`
     配對（2026-11-17 修正）；`usb.rx`／`msc`／`cdc_log` 仍是 global；
     `driver.json` USB 段與 `board.json features.usb` 仍未讀。
  5. iface-specific bind（同 port ETH／WiFi 分離）未做。
  6. CPU 執行期調頻（PM/DFS）未做；先維持 240。

### 7.76 2026-11-17（Network 只 claim Hardware；USB 資源模型）

- **Network 不再重複硬件**：`network.json` 的 `lan` 段移除 `driver`／`phy_type`／
  `phy_addr`／`gpio`（C3／P4-ETH／P4-FireBeetle2／N16R8 四份）。ETH 的 GPIO／PHY
  只在 `hardware.json` 的 `ETH`（由 `wiring.json` 生成），Network 只 claim／用。
  以前那幾個 key runtime 根本冇人讀，改了也沒有作用。
- **命名方向**：`hardware.json`＝Interface／Hardware；`system.json` 的 `links`＝Channels；
  `network.json`＝Connectivity（不是 Interface）。見 [config-layers.md §0.6／§0.7](../03_notes/config-layers.md)。
- **USB 資源模型**：目標是 `sys/usb` 註冊 port 能力 → consumer claim；
  **不是** `usb.ports[]`＋`functions` 配對。Router 只做 data plane，不擁有 USB port。
  見 [usb-layers.md §5.2](../03_notes/usb-layers.md)。
- **P4-FireBeetle2**：`CONFIG_NETCORE_USB_OTG_HS=y` 放在 profile 區塊外，`board.py sync`
  後 `board.py check` 0 error；build `0xfe2c0`（75% free）。
- **ETH 兩種模式**：`hardware.json` 的 `ETH.driver` 接受 `"rmii"`（現在）／`"spi"`；
  SPI 模式只寫 `GPIO.spi`（`spi_list` 的 index）＋ `GPIO.cs`／`rst`／`int`，
  **不自己填 SPI 腳位**；SPI 匯流排由 Hardware 的 `SPI.list` 註冊成 `spi_list`。
  這跟 mp_Net-Core 的「線名 + index」一致（`spi_list[GPIO.spi]`），沒有另創 `bus` 名；
  `driver:"spi"` 開機明確報「未實作」。
- **ETH 預設 DHCP**：移除 `net_eth_start()` 寫死的 10.10.1.50 static IP，回到 esp_netif
  預設 DHCP；P4-ETH 的 `network.json` `lan.ip.mode` 改 `dhcp`。static 未接。
- **硬體 JSON 進入用戶空間**：`ports/project/<chip>/<board>/data/config/hardware.json`
  由 `tools/sync_hardware_presets.py` 從 `wiring.json` 產生（generated snapshot）；
  build 時優先嵌入它，開機 seed 到 `/data/config/hardware.json`，用戶插 USB 就看得見、改得到。
- **SPI 的 `phy_addr`**：未用時寫 `-1`（不是 0）；RMII 才係 0–31。`nc_eth_cfg_t.phy_addr`
  改 `int8_t`，parser 按 driver 預設（SPI=-1、RMII=1）。
- **USB 進入 hardware.json**：七塊板的 `wiring.json` 加 `USB.list`；`phy` 只有實際值
  `usj-fs`／`otg-fs`／`otg-hs`。S3 在 `usj-fs`／`otg-fs` 二選一（Matrix／Mini=otg-fs、
  N16R8／SuperMini=usj-fs），同一對 GPIO19/20；C3 `usj-fs`、P4-ETH 空、
  P4-FireBeetle2 `usj-fs`＋`otg-hs`。`personalities`／`speed`／`fs`／`shared` 已刪除。
- **USB GPIO**：`USB.list[].GPIO` 記錄固定 `dm`／`dp`（S3 19/20、C3 18/19、
  FireBeetle2 24/25＋49/50），**唯讀、不可 remap**。`USB.list` **冇 `id`**，
  list index 就是 identity（線名 + index）。
- **name 預設 key**：**所有** link 的 config 都已經寫上生成名做預設，而且 `name`
  放 object 最前（`usb0`／`wifi_tcp0`／`eth_tcp0`／`uart0`）；用戶可以改，或寫 `""`
  fallback 生成名。`links[].msc` 是 per-link，預設 0；唔再 fallback global `usb.msc`。
- **USB link 已 migrate**：`system.json` 的 USB link 現在是
  `{ "name":"usb0", "kind":"usb", "index":0, "msc":1 }`（`name` 放最前）；
  `kind:"usb"` 由 generated `nc_port_usb_kind(index)` 解析成 CDC／USJ；
  `msc` 預設 0、per-link，USJ 冇 capability 就跳過。
  routes 用 `usb0`；舊 `cdc0`／`usb_jtag0` 已遷移。
- **其他 link 也統一 name 在前**：所有 `links[]` 的第一個 key 都是 `name`。
- **runtime**：`kind:"usb"` 已 parse（generated kind table）；`USB.list` 的 GPIO
  仍然只是 metadata，未 parse。`sys/usb` claim／多 port 未實作。
- **Build**：P4-ETH `0xfd160`（75% free）；Matrix `0x1130e0`（28% free）。
- **未做**：`lan.enable` 的 claim 仍未檢查 hardware（`hardware.json` 冇 ETH 段時仍 fallback
  內建腳位）；SPI PHY driver 未實作；`network.lan.ip` static 未接；USB `sys/usb` registry 未實作。

---

### 7.77 2026-11-17（同日）— b68795f 的收尾：build 修復、kind:"usb" 真正解析

b68795f 本身 **build 唔過**、`kind:"usb"` 亦只做了一半。同日補完：

**建置（阻斷級）**

- `ncportgen` 生成的 `nc_port_usb_kind()` 用了 `__attribute__((used, retain))`；xtensa
  GCC 15（IDF 6.0.3）未實作 `retain` → `'retain' attribute ignored [-Werror=attributes]`，
  **所有板子都 build 失敗**。改成只有 `used`；把 `nc_port.o` 拉入改用 `main.c` 的
  **強引用函數指標**（唔再靠 attribute）。
- `cfgstruct_test` 因 `usb_family` set-but-unused 在 `-Werror` 下編譯失敗；同時斷言仍是
  舊出廠名（`CDC`／`UART`／`usb_jtag`）。已更新斷言、加 USB stub 同 `[23b] kind:"usb"` 測試。
  現時 `tools/hosttest/run_all.sh` **11 支全過**。

**USB schema（commit 賣點，之前未接）**

- `nc_cfg_load.c` 的 `kind:"usb"` 以前**寫死** `NC_LINK_CDC`（S3／C3 的 USJ 會靜靜變 OTG、
  C3 直接冇 USB 通道）。現在依 `index`（或舊式 `"usb":N`）查
  `nc_cfg_usb_default_kind()` → 真 kind；查不到（`0xFF`）＝這塊板冇該 port → 該 link
  不建立並計 `invalid`。
- `msc` 兩條路徑（缺檔預設 vs `parse_links`）以前一個 `-1`、一個 `0`，`-1` 在
  `msc != 0` 之下等於 truthy → **冇 `system.json` 的板子會自動交 FAT**。兩邊統一 `0`；
  global `usb.msc` 已停用（per-link 才有效）。`main.c` 殘留的「`-1` 才 fallback global」
  分支亦一併刪（default 0 之下永遠唔會行），改成**開機一行 warning**提醒舊寫法；
  `nc_cfg_types.h`／`Kconfig.projbuild`／`usb-concepts.md`／`config-layers.md` 的註解同步。
- `hardware.json` 的 `USB` 段**仍然未 parse**（只是 generated 鏡子）；personality 只認
  build-time 的 `wiring.json`。文件已改成這樣寫，唔再叫人去改裝置上的 `hardware.json`。
- ETH `driver:"spi"`：hwcheck 以前一律 claim mdc/mdio/ref_clk（SPI 下全是 -1，靜靜漏了
  cs/rst/int）；ph_hardware 又把「未實作」印成「未啟用（want=0）」。兩處已修。

**工具鏈**

- `make.py flash`：區域變數 `build` 遮蔽 `build()` → `TypeError: 'WindowsPath' object is
  not callable`（**任何板子、任何平台**）。已改名 `bdir`。
- `make.py`／`board.py`：Windows cp950 console 遇到 `✔／✘／↔` 直接 `UnicodeEncodeError`
  （`--help`、`check`、`doctor`、`flash` 錯誤路徑全中）。入口加 `stdout.reconfigure(errors="replace")`。
- `sync_hardware_presets.py`：Windows 下 `read_text()` 用 cp950 讀 UTF-8 → 全滅；
  而且用同名目錄猜 default project。已加 encoding（read/write 都 UTF-8、比對不看行尾）、
  改用 `default_project_for_hardware()`。
- `resolve_board()`：塊板「有 project 但冇 default」時，指名 project 會被靜默降級成純硬體。
- `make.py build --all`：以前靜默忽略 `--project`／`--no-project`／`--no-doctor`；
  現在前兩者明確報錯，`--no-doctor` 生效。
- `board.py new --eth spi`：能力碎片不存在，以前會先寫一半檔案再炸，留下 `check 2 errors`
  的半塊板；現在**寫之前**就報錯。
- `board.py sync` 的 help 由「兩層」改成「hardware 層」。

**文件**

- `usb-layers.md`：personality 來源（build-time `wiring.json`，唔係裝置 `hardware.json`）、
  `msc` 口徑、`kind:"usb"` 名稱／路由、§4.5 現況、§5、§6 未做清單全部對齊程式。
- 6 份 project `system.json` 的「現時 interim kind:…,usb:0」註解（與檔案本身矛盾）已清；
  `hardware.json` 根／USB `_comment` 由 `ncportgen` 產生器改正（並重跑 sync）。
- `status.md`：日期、網路（DHCP）、HTTP :80、10 條 broken link；`config-layers.md` route
  `usb0`／USB schema／kind 清單；`line-identity.md`／`net-lines.md` 的名稱口徑；
  `buffers.svg` 的 `usb.rx` 4,192→4,128、`boot*.svg` 的 `usb.msc` → `link.msc`（改腳本重生成）。
- `tools/README.md`：hosttest 由 9 支補到 11 支（加 `run_all.sh`）、`board.py new --ws` → `--wifi`、
  補 `make.py projects`／`check`、`board.py resolve`／`projects`、`ncportgen`／
  `sync_hardware_presets.py`／圖表腳本，P4 靜態 IP 改 DHCP。`build_and_flash.md`
  疑難排解的 `rm firmware/sdkconfig` 改成 `make.py build … --fresh`；`testing.md` 的 OTA
  路徑 `firmware/build/esp_net_core.bin` 改成 `artifacts/<board>.bin`。

**仍然未做（下一輪）**

1. `hardware.json` 的 `USB` 段 typed 解析（要做 `nc_usb_port_cfg_t` ＋ `apply_usb()`，並把
   personality 由 build-time 移到 runtime decision）；`sys/usb` register／claim。
2. 多 USB 通道（P4 三條 PHY 只開一條）；`usb.rx`／`cdc_log` 仍全局。
3. `board.py`：`projects` 分不出 `default:true` 同同名慣例、`hw:`／`pj:` 前綴係 no-op、
   alias 撞名只查「硬體＋default project」、doctor 對新 build slug 的新鮮度判斷、
   `tools/esp_webmaster/recover.py` 的 board→image MAP 未跟新板（S3 16MB 有兩塊板）。
4. 舊筆記仍在用已消失的路徑（今次未動，屬舊債）：`03_notes/core-isolation.md`／`cross-core.md`
   的 `firmware/components/sys/transport/`、`p4-usb.md:219`、`usb-config.md:539` 的
   `ports/_profiles/usb-*.defaults`、`memory-budget.md`／`memory-vs-micropython.md` 的
   `firmware/build/*.map`。

**實機驗證（2026-11-17 10:30–11:05，兩塊板直接插喺 Windows 主機）**

WSL 見唔到 COM（WSL2 冇 usbipd → `/dev/ttyACM*` 全空），所以燒錄／讀 log 改用 Windows 的
`python -m esptool`（5.3.1）＋ pyserial；build 仍然喺 WSL。全程冇用 `make.py flash`
（它走 WSL，見唔到埠）。

| 板 | 燒咗 | 結果 |
|---|---|---|
| ESP32-S3 16 MB flash / 8 MB PSRAM（COM30，303A:1001 USJ） | `ESP32-S3-N16R8`（console=USJ） | ✅ 完整開機；`USB：mode=jtag｜link=usb0（kind=usb_jtag）｜log=1｜msc=0` → `{kind:"usb",index:0}` 依 `wiring.json` 的 `usj-fs` 解析成 **usb_jtag**（未修之前會變 `cdc`）|
| 同上 | `ESP32-S3-Mini-Nano`（`phy=otg-fs`、console=none） | ⚠️ 燒完**完全冇 USB 枚舉**（主機連 303A 都沒有）。呢塊板靠 RTS 復位唔生效，`--after hard-reset` 會留住 ROM download mode；要 `--after watchdog-reset` 才真開機。OTG 版冇 log 可睇 → 待查（要用 BOOT 鍵入 download mode 再燒 USJ console 版） |
| ESP32-P4（COM34 = CH343 UART0；ECO7 / **rev v3.2**；32 MB flash；周邊係 **ESP32-C5**） | `P4-ETH` / `P4-FireBeetle2` 原版 | ❌ `requires chip revision in range [v0.0 - v1.99]`；`--force` 燒得入但 **boot loop**（ROM `esp32p4-eco7` 反覆重啟）→ repo 兩個 P4 板都寫死 pre-rev3 配方 |
| 同上 | `P4-FireBeetle2` 暫時改成 `SELECTS_REV_LESS_V3=n` + `REV_MIN_301=y` | ✅ 開機到 B10（UART0 有完整 log）；`USB：mode=jtag｜link=usb0（kind=usb_jtag）｜msc=0` 一樣正確。但這塊板只引出 OTG／CH343，USJ 冇接線 → 主機見唔到 USJ。`esp_hosted` 期望 C6（0x0d）、實板係 C5（0x17）→ Wi-Fi 失敗 |

順手修：`P4-FireBeetle2` 的 `system.json` 有個**放錯層**的 `"hostname": ""`（`hostname` 屬於
`network.json`）→ 開機 log 一直 `unk=1`；已移除。`console` 與 `wiring.json` 的暫時改動已
`git checkout` 還原。

### 7.78 2026-11-17 下午（實機第二輪：S3 OTG 打通；新板 Waveshare P4-WIFI6-DB＋rev3 碎片；ESP32-C5 hosted Wi-Fi 打通）

兩塊板都直接插在 Windows 主機（WSL2 冇 usbipd，COM 只有 Windows 見得到）：**COM30＝S3
16 MB flash／8 MB octal PSRAM**（MAC `d8:85:ac:d4:2f:2c`）、**COM34＝CH343 UART0＝Waveshare
ESP32-P4-WIFI6-DB**（P4 rev **v3.2**／ECO7、32 MB flash `gd`、32 MB hex PSRAM@200 MHz、
MAC `80:f1:b2:d7:ba:f8`、協處理器 **ESP32-C5** silicon `0x17`）。build 在 WSL，燒錄／讀 log
在 Windows（`python -m esptool` 5.x ＋ pyserial；`make.py flash` 走 WSL 見唔到埠）。

**新板 `ports/hardware/P4/ESP32-P4-WIFI6-DB/` ＋ `ports/project/P4/ESP32-P4-WIFI6-DB/`**

- 硬體事實：32 MB flash（40 MHz／DIO）、hex PSRAM 200 MHz、**CPU 400 MHz**、console 走
  UART0（CH343）、USB OTG **HS**（4-pin 排針，UTMI pin 49/50）、板載 C5 走 ESP-Hosted／
  SDIO、冇 Ethernet PHY（`wiring.json` 留 ETH 但 `enable=0`，同 FireBeetle2 同一手法）。
- 32 MB 分割表另寫一份（`ota_0 @0x20000`、`ota_1 @0x420000`、`data @0x820000 size 0x1700000`），
  開機 log 見 `data 分區 size 23552 KB`。
- aliases：`P4-WIFI6-DB`／`ESP32-P4-C5`／`P4-C5`（`ESP32-P4-C6` 仍然屬 FireBeetle2）。
- 實測：階段全 `ok`（當時號碼由 B07 起跳、冇 B06；2026-11-17 已重編成連號 B01–B11，
  見 §7.80）、`hwcheck claims: []`、
  `TinyUSB Driver installed on port 1`（HS）、
  `links[].msc=0 → /data 留在 APP`。

**新能力碎片 `p4-rev3` / `p4-pre-rev3`（晶片版本也是硬體事實）**

- IDF：P4 `rev<3.0` 與 `rev>=3.0` **互斥**（`esp_hw_support/port/esp32p4/Kconfig.hw_support`
  第一行就寫死「mutually exclusive」），同一份映像只支援一邊。所以「這塊板是 rev3 還是
  pre-rev3」跟 eth／wifi 一樣用碎片表達，不再每塊板各抄兩行。
- `p4-rev3` ＝ `SELECTS_REV_LESS_V3=n` ＋ `REV_MIN_300`（揀 300 而非 IDF 預設 301：碎片要
  涵蓋所有 rev3 樣品，v3.0 不應被預設值擋）。`p4-pre-rev3` ＝ `SELECTS_REV_LESS_V3=y` ＋
  `REV_MIN_0`（pre-rev3 樣品 rev 五花八門，收緊冇好處）。
- `ESP32-P4-ETH`／`ESP32-P4-FireBeetle2` 改掛 `p4-pre-rev3`，原本手抄那兩行換成指向碎片的
  註解；Waveshare 板掛 `p4-rev3`。實測 log：`efuse_init: Min chip rev v3.0 / Max v3.99 /
  Chip rev v3.2`。

**修正①：rev3 上 `cpu_mhz:360` 根本不可達**

IDF `esp_system/port/soc/esp32p4/Kconfig.cpu` 的 `ESP_DEFAULT_CPU_FREQ_MHZ_360`
**depends on `ESP32P4_SELECTS_REV_LESS_V3`**；掛了 `p4-rev3` 之後只剩 400 可選，board.json
寫 360 會被 Kconfig 靜靜改回 400（實測 `cpu freq: 400000000 Hz`，同 board.json 唔符）。
新板改成 400、sdkconfig 亦改 `MHZ_400`。ETH／FireBeetle2 是 pre-rev3，360 保留。

**修正②：ESP-Hosted 的 SDIO 腳位放錯層 → C5 握手失敗**

- 症狀：`sdmmc_init_ocr: send_op_cond (1) returned 0x107` → `eh_sdio: card init failed` →
  `bring-up timed out (5000ms)` → `Wi-Fi 初始化失敗 ESP_FAIL`。**唔係**「C5 冇 slave
  firmware」，係 CMD5 冇人應。
- 根因：`wifi-hosted-*` 碎片裡寫了 `CONFIG_ESP_HOSTED_P4_DEV_BOARD_FUNC_BOARD=y`。這符號是
  esp_hosted 的**板子符號**，一開就決定 CLK/CMD/D0..D3 ＋ reset 整組腳位；配 C5 時它給
  官方 P4-Function-EV-Board 子板的 **33/4/20/23/21/22＋53**，而 Waveshare 實板是
  **18/19/14/15/16/17＋54**（該公司文件「ESP32-C5 ESP-Hosted 通信 SDIO」一行）。
- 修正：**碎片只留 slave target／緩衝，板子符號搬到各板 `sdkconfig.defaults`**。新板用
  `CONFIG_ESP_HOSTED_P4X_C5_DEV_BOARD_FUNC_BOARD=y`（esp_hosted 對 P4+C5 的預設值，腳位
  剛好逐隻吻合實板）。FireBeetle2 保留原本的 func-board 符號（外掛 C6 未上板驗，註解已標）。
- 修好之後：`eh_sdio: SDIO 4-bit 40000 kHz CLK=18 CMD=19 D0=14 D1=15 D2=16 D3=17 RESET=54`
  → `Card init success` → `slave chip id: 0x17 (esp32c5)` →
  `esp-hosted fw versions: host=3.1.0 coprocessor=2.12.9`。
- **Wi-Fi 真的通了**：STA 掃描經 SDIO 回報 8 個真實 AP（`MB9_IT`／`TVBWiFi`／`VIPWiFi`…，
  2.4 G 與 5 G 都有，ch=1／161）→ RPC 數據路徑 OK。連線失敗只是因為種子 config 的 SSID
  `NETCORE-TEST` 不存在（`reason=201 NO_AP_FOUND`），唔係鏈路問題。

**S3 OTG 實測（`ESP32-S3-Mini-Nano`：console=none、PHY 走 OTG-FS）**

- 之前「燒完完全冇 USB」的真因**唔係** OTG 有問題，而是板上的舊 `/data` 設定：
  `kind=usb_jtag` ＋ 這份映像 `CONFIG_ESP_CONSOLE_NONE=y` → 開機早段就 abort／reboot loop，
  主機連 `303A` 都見唔到。清掉 `data` 分割區（`0x820000` 起 `0x700000`）＋ NVS 之後即刻正常。
- 正常之後：主機枚舉 **`VID_303A&PID_4003`** → CDC `COM31`（TinyUSB 出 log）＋ MSC 磁碟區
  **`NC-2F2C`**，log `碟交給 host: ESP_OK`。即 S3 的 OTG（FSLS PHY）在 console=none 建置下
  **完全可用**。
- 三個坑（已寫入 `usb-config.md`）：① 燒錄要喺 **build dir** 跑 `write-flash "@flash_args"`
  （`artifacts/<board>/` 那層的 `flash_args` 少了 `bootloader/` 前綴）；② 用 USJ 讀 log 一開埠
  DTR/RTS 就拉重置線 → 想乾淨抓 boot log 要用 `--after watchdog-reset`／唔碰 DTR/RTS；
  ③ 燒 OTG 版會令 USJ 掉埠（CDC 重新枚舉），要重開埠搶 ROM 下載窗口。
- **用詞修正（同日）**：早前講「USJ 的 PHY 被 OTG 搶」是舊模型（`usb_jtag`／`cdc` 可以在
  runtime 揀）留下的語感。現在 `wiring.json` 的 `phy` 是 build-time 事實、`{kind:"usb"}`
  自動跟、B03 寫入 ctx —— **一份映像只有一個 USB driver 會 init，不存在爭奪**。剩下的是
  寄存器事實：`RTCCNTL.usb_conf` 的 `sw_usb_phy_sel` 由兩個 driver 各自在 init 時寫
  （OTG→1、USJ→0，見 `usb_wrap_ll_phy_enable_external()`／
  `usb_serial_jtag_ll_phy_enable_external()`），且它在 RTC domain、**軟重啟不清**，
  所以 USJ 分支每次都明確寫一次（我們走 LL、冇 `usb_serial_jtag_driver_install()`）。
  完整表見 `docs/03_notes/usb-config.md`。

**S3 再燒一次（同日下午，實測流程）**

- 機上跑 `app=3450d85a`（舊映像），source 的新 build 係 `3d3e59af` → 需要重燒。
- 流程：按 BOOT＋RESET 入 ROM download（`303A:1001`，COM30）→ 由 **build dir** 跑
  `esptool … --before no-reset write-flash "@flash_args"`（1135648 B、`Hash of data verified`）。
- ⚠ **燒完不會自己離開 ROM download**：`--after hard-reset`、以及直接拉 RTS／EN、
  esptool 自己的 hard reset 都試過 → 依然停在 `303A:1001`（ROM 回 `read-mac` 有回應，
  NC4 冇回應 ＝ 確認係 ROM 唔係 app）。download 選擇係 strapping latch（RTC domain），
  軟／EN 重啟都不會重新採樣。**正解＝`--after watchdog-reset`**（`tools/flash.sh` 已經
  这样做，今次只是再次確認），RTC WDT 一 reset 就跳返 app。
- 驗證：`303A:4003` 重新出現 → CDC `COM31` 上 NC4 `status sys` 回
  `app=3d3e59af`、`up_s=13`、`chip=esp32s3`、`idf=v6.0.3`；MSC 磁碟區 `NC-2F2C`
  （7,237,632 B）照樣出現 → 新映像確認上機。

**兩個文件／工具不一致（今輪發現，未修）**

1. `main.c` 檔頭、`docs/02_guides/build_and_flash.md`、`tools/flash.sh` 都寫「CDC 收字串
   `DFU` → 重啟入 download mode」的逃生門，但 firmware **冇實作**（全 repo 的 `DFU`
   只出現在註解／文件）。現時唯一入 download mode 的方法係實體 BOOT＋RESET。
2. WSL 的 git 會把整個工作區看成 modified（351 檔、+67736/−67736 ＝純 CRLF/LF 差異），
   所以 **WSL 建置出來的 app 版本字串永遠帶 `-dirty`**（例如 `bfd1ded-dirty`）。
   commit 在 Windows 側做，內容無影響；但版本字串不能當「工作區乾淨」的證據。

**仍未做（今輪新增）**

1. `board.py check` 未擋「兩個互斥 rev 碎片同時掛」（`p4-rev3` ＋ `p4-pre-rev3` 寫相反值，
   Kconfig 檔尾者贏 → 隨 profiles 次序漂移）。
2. `board.py check` 未驗 `board.json` 的 `cpu_mhz` 是否**真的可達**（今次 360→400 的靜默不符
   就是因為 Kconfig 只管得到自己）。
3. ESP-Hosted 的板子符號目前只能手寫在各板 `sdkconfig.defaults`，`board.json` 冇對應欄位 →
   `check` 驗唔到「這塊板的 SDIO 腳位同 esp_hosted 選的一致」。
4. 映像與裝置上舊 `/data` 設定的一致性冇稽核（`kind=usb_jtag` ＋ `CONSOLE_NONE` 可以靜靜令
   USB 全滅，S3 就是這樣「假死」的）。
5. 板上 C5 的 slave firmware 落後（`coprocessor=2.12.9` vs host `3.1.0`，可用但建議升級）；
   esp_hosted 2.6+ 有 host-performed slave OTA，未接入。
6. FireBeetle2 rev1.0 專屬的 `PM_SLEEP_CLK_ICG_ENABLE=n` 補丁未確認 rev3 是否需要 ——
   Waveshare rev3 板冇加，開機正常。
7. 逃生門「對 CDC 送 `DFU` 字串 → 重啟入 download mode」**未實作**（`main.c` 檔頭、
   `build_and_flash.md`、`tools/flash.sh` 都咁寫）。做法應該係 CDC RX 見到 `DFU` →
   `SET_PERI_REG_MASK(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT)` ＋ `esp_restart()`
   （RTC domain 保留，正好同 watchdog-reset 同一條路）。未做之前，S3 跑 OTG 版要重燒
   只能實體 BOOT＋RESET。

### 7.79 2026-11-17 傍晚（第三輪：功能面深入驗證 —— S3 存儲／NC4／日誌、P4 復位與 flash 回讀）

兩塊板照舊直接插主機（S3＝COM31 `303A:4003`，P4＝COM34 CH343）。今輪唔再燒錄，只驗行為。

**S3：MSC／FAT 與主機的「一個主人」模型**

| 驗證 | 結果 |
|---|---|
| 磁碟區 | `NC-2F2C`（FAT）7,237,632 B，total／free 同裝置 `status storage` 完全一致 |
| 內容 | `config/{system,hardware,network,tasks}.json` ＋ `system.json.bak`、`pixel/effects`；`system.json` 內 `cID:"2F2C"` → 磁碟標籤 `NC-2F2C` 由 `cID` 衍生（實測見下） |
| 裝置讀主機寫的檔 | `FILE_QUERY /config/system.json` → `exists=1 size=1351 sha256=91ebd45a…`，同主機 `Get-FileHash` **逐字節相同**（唯讀視圖真係讀 FAT，唔係快取假象）|
| claim 守衛 | `claim` → `file_mode=1 mode=app`；此時主機寫 D: **0.03 s 內失敗**（"裝置未就緒"），確認主機唔會偷偷寫爛 FAT |
| release | `release` → `file_mode=0 mode=usb`，約 4 s 後碟返嚟，`free` 由 4,046,848 回到 7,192,576（claim 期間的失效已復原）|
| 寫入吞吐 | 1 MB 花 **14.2 s（≈72 KB/s）**、3 MB 花 42.8 s（同速率）；資料 round-trip hash 一致。讀取數字（0.01 s）係 host cache，不可信 |
| 併發 | 3 MB 寫入期間同時串流 CDC 日誌：心跳最大 `dt=1.0529 s`（比 1 s 多 53 ms，冇出現 ~900 ms 停頓），heap 全程 169,995 不變 |
| `fmt` | `-99` ＝ 未嘗試（`main.c:469` 的 sentinel，唔係 bug —— 這塊板沿用既有 FAT）|

**S3：配置回環（真·由 FAT 設定驅動開機）**

改 `D:\config\system.json` 的 `cID` `"2F2C"`→`"2F2D"`（sha 由 `91ebd45a…` 變 `1087d1a0…`，
`Write-VolumeCache` 後裝置唯讀視圖即見到新 sha）→ NC4 `REBOOT (0x100F)` →
開機後 `status sys` 回 **`cid=12077`**（＝0x2F2D），磁碟標籤同時變 **`NC-2F2D`** →
還原原檔再重啟 → `cid=12076`、標籤 `NC-2F2C`、sha 回到 `91ebd45a…`。即：主機經 MSC 寫的
config 真係主導下一次開機，而且可逆。

**S3：NC4 與日誌（console=none 之下的唯一診斷管道）**

- `status` 全部 keys 正常：`sys`／`storage`／`log`／`mem`／`provides`／`tasks`／`ncm`／`cfg`；
  `log` 見 `cap=1 run=1`、`produced=[34,4]`、`sent=38`、`dropped=578`（冇人讀時正常丟棄）。
- `nc4_log.py` 串流 8 s：1 Hz 心跳、`dt` 抖動 ±100 µs、`heap=169995` 穩定。
- `REBOOT`：`up_s` 619→12、`rst` 1→3、USB 重新枚舉回 `303A:4003`、`app` hash 不變
  （即軟重啟後 OTG 棧照樣起返，PHY mux 由 driver 重新寫同一個值 —— 同 §7.78 的說明一致）。

**P4：三次復位 + flash 回讀**

- 用 pyserial 拉 RTS（EN）連續復位 3 次，每次都完整開到 **11 個階段全 `ok`**
  （當時號碼由 B07 起跳、冇 B06；2026-11-17 已重編成連號 B01–B11，見 §7.80）、
  `eh_sdio: Card init success`、
  `slave chip id 0x17 (esp32c5)`、SDIO `CLK=18 CMD=19 D0=14 D1=15 D2=16 D3=17 RESET=54`、
  `cpu freq 400000000 Hz` → 開機確定性 OK。
- `read-flash 0x20000 1038640` 回讀 app → sha256 `5472ed85…` 同
  `artifacts/build/P4_ESP32-P4-WIFI6-DB/esp_net_core.bin` **完全相同**（裝置內容＝建置產物）。
- 回讀分割表：`nvs 0x9000/0x6000`、`otadata 0xf000/0x2000`、`phy_init 0x11000/0x1000`、
  `ota_0 0x20000/0x400000`、`ota_1 0x420000/0x400000`、`data 0x820000/0x1700000`（23 MB），
  合計 31.1 MB ≤ 32 MB。

**P4 這輪做唔到的（缺硬件接線／憑證，唔係程式問題）**

- P4 的 `system.json` 只有 `usb0` link（OTG HS），**冇 uart0 link** → CH343 那個 COM34 只係
  console（單向 log），送唔到 NC4 指令；而 4-pin OTG HS 排針未接主機 → 主機見唔到 CDC／MSC。
- 所以 P4 的 NC4／MSC／網絡連線測試全部做唔到。要繼續驗，需要其中一樣：
  ① 4-pin OTG 線插主機（之後可以照 S3 同一套流程驗 CDC／MSC／配置回環）；
  ② 一個真實 AP 的 SSID／密碼（現時種子 SSID `NETCORE-TEST` 不存在，只驗到掃描）。

### 7.80 2026-11-17（B 號碼收返連號：舊編號 07–12 → 06–11；程式、文件、四張圖、實機一齊更新）

**背景：空號比連號貴**

2026-11-14 移除第六階段（pool）之後，刻意留空號（05 → 07），理由寫在
[naming.md §7.3](../03_notes/naming.md)：ID 是契約，唔為靚號碼重編。實際成本是每次講開機
（log、四張圖、每份文件）都要解釋一次「為何冇 B06」；而 §7.71 那輪寫圖時其實已經自然用
連號講（B06 declare、B07 commit…），兩種講法並存更亂。今日趁階段 ID 未有外部依賴
（未公開、log 即時看、冇存檔比對），一次過將後面六個階段前移一號。

**改動（純改名，行為零變化）**

- `firmware/main/main.c` `stages[]`：舊編號 07–12 那六行 → `B06…B11`。`needs`／`gives`／
  `ph_*`／次序全部唔動，所以 boot 時間、能力位帳、失敗語義一模一樣。
- `firmware/main/boot.h`：命名空間註解改成連號講法；`nc_boot_stage_t.id` 例子改 `"B06"`。
  順手改正一個舊錯：註解寫「B03 ＝ storage+cfg」，其實 storage+cfg 一直係 **B02**。
- 四支生成器重跑：`tools/{boot_diagram,boot_cores_diagram,core_timeline,net_arch_diagram}.py`
  → `docs/00_pm/{boot,boot-cores,core-timeline,network-lines}.svg` 四張一齊更新
  （每張的 B-token 都重新出過，唔係手改 SVG）。
- `tools/id_check.py` 的階段清單；13 份 docs；4 份 ports 文件（含 `sdkconfig.defaults` 註解）。
- 合共 **165 個 B-token** 改號。做法是單次 regex 掃換（`{7:6,8:7,9:8,10:9,11:10,12:11}`）：
  唔可以逐個 `sub`（先 B07→B06 再 B08→B07…），否則會連鎖塌落去 —— 第一次就踩過，全部
  `git checkout --` 重來。
- 規矩改：之後階段一有增減就順移，**唔好再留空號**。

**驗證**

- `tools/id_check.py`：B **11 個階段**、20 個 ID token 全部指得到 code ✓。第一次跑被
  status §7.78／§7.79 的「歷史上跳到 12」字樣叫停（歷史記載都算 ID token）→ 改寫成
  「號碼由 B07 起跳」的講法，唔再引用已消失的 token。
- `tools/hosttest/run_all.sh`：11 個 suite 全過。`tools/sync_hardware_presets.py --check`：
  8 塊板全部已同步。
- `make.py build --all --fresh --no-doctor`（WSL）：8 塊板全部建置成功；S3 Mini-Nano
  映像 1.1 MB（分區剩 28%）。
- **P4-WIFI6-DB（COM34）**：esptool 重燒後 log 見 **B01–B11 連號全 `ok`**，摘要
  「11 階：0 失敗、0 跳過、0 可選失敗」；`netcore: cid=0xBAF8（config）… （NVS，B06 套到
  decoder）` 已經用新號；SDIO 4-bit／C5 `0x17`／`fw=0x00020c09` 照樣 init 成功。
- **S3 Mini-Nano（COM31）**：用 **NC4 OTA**（[tools/ota.py](../../tools/ota.py)，0x22xx）
  推新映像 —— 唔使 download mode、唔使按鍵：1,135,648 B 以 **207 KB/s** 寫完、
  `END ok（驗證通過）`、`APPLY` 後自動重啟。`status sys` 見 `app` hash 由 `3d3e59af` →
  **`a5564178`**、`storage.boot.fw_new: 1`；重啟後 log 見 **B09 usb／B10 channels**
  （舊 B10／B11 前移後的新號）、`boot 完成：已具備 0x03ff`（能力位帳不變）。
  - 註：S3 是 `console=none`，B01–B08 全部發生在 USB 列舉之前（B09 才裝 TinyUSB），
    CDC 未接上，那幾行一定收唔到（log 環已 drop）——S3 只看得到 B09 之後。要睇全表
    就睇 P4 那條 log（P4 有 UART0 console）。
- `python tools/board.py check`：0 個錯誤（5 個「冇 driver.json」警告同之前一樣）。

### 7.81 2026-11-17 晚上（S3 接回 macOS：多輪 USB NC4 OTA、`BEGIN no reply` 假故障、`NC_PLAN_CLS_BULK` 一直是 INTERNAL）

承接 handoff 2026-11-17 的三個待辦。S3 Mini-Nano（原生 USB）接回 macOS，
用 [tools/ota.py](../../tools/ota.py) 直接 OTA（唔使 download mode、唔使按鍵）。

**① test 映像 OTA 的 `BEGIN no reply`：主機等得不夠久，唔係狀態機壞**

- 重現：release（app `8cbaf00f`）跑住，推 test 映像 1,224,272 B → caps 正常、BEGIN
  等滿 5.0 s → `no reply`。
- 但 BEGIN 其實已開始：之後 `0x221A STATE` 回 **`writing=1`、target `ota_1`**，
  `0x2218 PROGRESS` 回 `image_size=1,225,296`、`written=0`。係 ACK 遲到，唔係冇做。
- 真兇：韌體 `on_begin` 的 `esp_ota_begin()` 會**先抹整個目標分區**才回 ACK；
  1.2 MB 映像實測 **5.17 s**（≈237 KB/s、4 KB sector 逐個抹）。工具舊版硬編
  `timeout=5.0 s` —— release 映像 1,137,872 B 剛好 4.5–4.8 s「踩線過關」，test 映像
  只大 7.6% 就跌出窗口，所以症狀睇落好似「只有 test 映像 OTA 壞」。
- 修法：`tools/ota.py` / `tools/ota_tcp.py` 的 BEGIN 等待改由映像大小估
  （`10 s + size/100 KB`；1.2 MB → 22 s）；開始前先查 STATE（見到上次留下的
  `writing` 就叫用家 `--abort`）；新增 `--abort` 單獨清 session；ACK 遲到但 STATE
  已在 `writing`／`verified` → 當作已開始繼續。
- 實測（同一塊板、同一條 USB，三次全部 END ok、APPLY 後自動重啟）：

| # | 方向 | 大小 | BEGIN | WRITE | 之後 app hash |
|---|---|---|---|---|---|
| 1 | release → test | 1,224,272 B | **5.1 s** | 6.1 s（194.5 KB/s） | `b3bcfdd7` |
| 2 | test → test（修正版） | 1,224,432 B | 4.8 s | 5.6 s（213.4 KB/s） | `6abf3963` |
| 3 | test → release | 1,138,032 B | 4.5 s | 5.3 s（209.7 KB/s） | `5cfc874e` |

**② 更大的發現：`NC_PLAN_CLS_BULK` 由 IDF 6 起一直是 INTERNAL**

- 現象：test 映像 `status mem` → `plan.ok=false`、`ncm/ncm.arena`（524,288 B）`ok:false`；
  `status tasks` → `ncm started=0`；`status ncm` → `arena=0`。即 handoff 說
  「用 test image 驗 ncm 任務」在板上**由頭到尾冇起過**。
- 追查：用真的 compile command 預處理（`-E -dM`）見到
  `#define NC_PLAN_CLS_BULK NC_PLAN_INTERNAL`。原因：`main.c` 第 44 行
  `#if CONFIG_SPIRAM` 在**第一個 `#include` 之前**，而 ESP-IDF 6 唔再隱含
  `-include sdkconfig.h`（v5 時代嘅行為）→ `CONFIG_SPIRAM` 當 0 → BULK 永遠 INTERNAL。
- 後果：S3（8 MB PSRAM）所有 BULK 宣告（2×2,615 B 回覆幀）落內部 RAM；
  **512 KB ncm arena 向內部 RAM 要 → 必然失敗** → ncm 任務唔啟動。編譯零 warning，
  只有 `status mem` 的 plan 帳睇得到。
- 修法：`main.c` 最前面 `#include "sdkconfig.h"`（附註解講清楚原因）；順手令 plan 帳
  可診斷：`status mem.plan` 新增 `avail{dma,int,psram}`、`carve`（bitmask）、每項 `cls`。
- 修正後（同一塊板、test 映像）：

| 指標 | 修正前 | 修正後 |
|---|---|---|
| plan | `ok=false, fail=1` | `ok=true, fail=0` |
| `avail` | （冇印） | dma 38,912／int 38,912／psram 8,257,536 |
| `bytes` | int 10,894／psram 0 | int 5,664／psram 529,518 |
| `nc4.reply0/1` | INTERNAL | **psram** |
| `ncm.arena` | fail | ok（524,288 B） |
| `ncm` 任務 | started=0、arena=0 | **started=1、arena=524,288、loop 跑（frames 2,469）** |
| release 內部 heap | 169,035（舊 WSL 映像） | **174,015**（回覆幀搬去 PSRAM，+4,980） |

**③ `resources.json` seed（handoff 的「待下一次 OTA 驗證」）：兩次 OTA 後都係 miss=0**

- 舊 release（`8cbaf00f`）：`cfg.res.miss=1`。
- 第一次 OTA（test，含 `k_min_resources`）開機後：`miss=0`，
  `/Volumes/NC-2F2C/config/resources.json` = `{"version":1,"resources":[]}`（38 B）。
- 之後兩次 OTA（test→test、test→release）都保留（seed 只補缺檔）：release 亦
  `res.miss=0`、`def/inv/unk` 全 0。
- `ncm` key：release = `{}`（ncm 只在 `NC_ENABLE_TESTS` 建置）；test = 完整
  `{arena,used,live,frames,backend,period_ms,task_core,modules}`。與 handoff 預期一致。
- 補：`resources.json` 的 **project preset 現在真的會嵌入 firmware**（`main/CMakeLists`
  的 `foreach(_cfg system network tasks resources)` ＋ main.c 的
  `#if NETCORE_HAS_PRESET_RESOURCES`；之前 ports/project 下的 resources.json 是死檔）。
  刪掉板上的 resources.json 再開機，實測 seed 出 **519 B** 的 project preset
  （帶 `_comment` 說明；之前只有 38 B 骨架）。`make.py check` 亦把 resources.json
  加入已知層清單（13 → **5** 個警告，餘下 5 個是本來就有的「冇 driver.json」）。

**④ 主機測試（macOS）：12 支全過**

- `tools/hosttest/run_all.sh`：**12/12 OK**（之前 macOS 有 2 支失敗）。
- `mod_test`：`tools/hosttest/mod_test/include/dirent.h` 是 MSVC shim，但非 Windows
  一樣被 `-I` 搶先找到而內容係空 → `DIR` undeclared。加 `#include_next <dirent.h>`
  交返系統 header。
- `cfgstruct_test`：① macOS 的 ld64 對未定義 weak function 仍然報 undefined symbol
  → `stubs.c` 補 `nc_port_hw_defaults()`（回 NULL，語義＝冇 build-time 生成檔）；
  ② **補 resources 層測試**（handoff §5）：缺檔／正常 5 條／未知 type／名太長／
  冇 provider／負 bytes／version 不符／非陣列／空陣列／超 16 條／未知鍵，外加真的
  project preset `resources.json`；178/178 通過。
- 其餘 10 支（cfg、ncd、task、router、link、hub、plan、buf、portgen、ncm）本來就過。

**⑤ 未做**

- `fps` 由效果移除、新增 `pixel` 消費者 task（handoff 第 3 項）——未開始。
- `resources.json` 的 `provider` 對 `nc_task_started()` 的檢查已存在（`nc_res_merge`），
  但 `pixel` 未出現前表保持空；現時板上正是空表（符合 handoff 第 4 項的先後次序）。
- 本輪只驗到「ncm 任務起得返、arena 拿得到」；`.nct` / `.nce` 真正掃描→declare→attach
  仍未有樣本檔上板，留待 pixel／effect 模組可用後一併驗。

### 7.82 2026-11-17 深夜（外部任務真的跑起來：WAMR 引擎、任務模組 ABI v1、列印＋GPIO 驗證）

承接 §7.81 的下一步：**唔測效果，先測「任務管理器能唔能夠支援外部任務」**。
目標係一個由 `/data/tasks/*.nct` 載入、經執行引擎跑、可以印字同讀／反轉 GPIO 的
外部任務，並且用「驗證列印」收貨。

**① 接了什麼**

| 層 | 位置 | 內容 |
|---|---|---|
| 引擎 | `test_mod_tasks/nc_mod_engine.c` | WAMR（interp）backend：init／load／render／unload／deinit；大 allocation 去 PSRAM、細塊留 internal（custom allocator, 16-byte 對齊） |
| 介面 | `nc_mod.h` | `nc_mod_backend_t` 加可選 `load`／`unload` hook；loader 喺 payload 驗證（header／manifest／CRC）之後才叫引擎實例化 |
| ABI | `nc_mod_abi.h` | **任務模組 v1**：export `task_tick`（必需）／`task_init`（可選）；import 白名單 6 個：`nc_print`、`nc_print_i32`、`nc_print2`、`nc_gpio_read`、`nc_gpio_write`、`nc_gpio_toggle` |
| 安全 | 同上 | GPIO 只准安全腳位：0／3／45／46（strap）、7／8（本板 UART）、19／20（USB）、26–37（SPI flash／octal PSRAM）、43／44（UART0）一律拒絕；其餘 0–48 開放 |
| 排程 | `main.c` | engine init + `nc_mod_load_all()` 喺一次性 8 KB `ncm.boot` task 做（main task 只有 3 KB 棧，WAMR 會 stack overflow）；ncm loop 棧 4 KB → 8 KB |
| 目錄 | `main.c` seed | 加 `/data/tasks/`（同 `/data/pixel/effects/` 一樣係模組註冊表） |

`idf_component.yml` 加 `espressif/wasm-micro-runtime ^2.4.0`（rule: `target == esp32s3`）。
WAMR 2.4.0 對 IDF 6／picolibc 有 3 個位編唔過／跑唔起，補丁放
`tools/patch_wamr.py`，由 `firmware/CMakeLists.txt` 喺 `project()` 之後自動套
（`managed_components/` 唔入 git；腳本 idempotent，所以上游每次重新抓都補得返）：

| 補丁 | 原因 |
|---|---|
| `espidf_file.c`：`#include <sys/stat.h>`＋補 `S_IS*` 巨集＋宣告 `renameat` | IDF 6 標頭收緊、picolibc 冇呢啲；platform 係 glob 收檔，關 WASI 都照編 |
| `espidf_platform.c`：`#include <sys/stat.h>` | `fstatat()` shim 的參數用 `struct stat` |
| `espidf_thread.c`：`os_self_thread()` 改 `xTaskGetCurrentTaskHandle()` | IDF 的 `pthread_self()` 只認 `pthread_create()` 開的 thread，我哋由 FreeRTOS task 呼叫 → 直接 assert |
| `espidf_memmap.c`：`#include "esp_heap_caps.h"`＋`MALLOC_CAP_EXEC` fallback | 冇 PSRAM 的 S3 板（Matrix／SuperMini）行唔到 dual-bus 分支，而 IDF 6 個 macro 要 `CONFIG_HEAP_HAS_EXEC_HEAP` 才有 → 編唔過 |

**② 樣本模組（`tools/ncm_samples/`）**

`hello_task.wat` → `wat2wasm` → `tools/ncm.py pack --kind task --fps 1 …` →
`out/hello_task.nct`（871 B：payload 259 B wasm、meta 540 B、budget 20 ms）。
`task_tick` 每 tick 叫 `nc_print2("tick pin21 read=", gpio_read(21), " toggle=", gpio_toggle(21))`。
上板方式：複製去 MSC 的 `/tasks/` → reboot（開機掃描時載入）。

**③ 驗證（S3 Mini-Nano，USB NC4；映像 app `c066da30`，tests）**

```
$ tools/nc4.py status ncm
{"arena":524288,"used":259,"live":"hello_task","frames":…,"backend":"wamr",
 "period_ms":1000,"modules":[{"name":"hello_task","fmt":"wasm","ok":1,"bad":0,
 "kind":"task","fps":1,"budget_us":20000,…}]}

$ tools/nc4.py status tasks     # 外部模組以「租戶」登記，唔係服務
{"name":"hello_task","kind":"normal","level":4,"started":1,"runtime":1}

CDC log（1 Hz，讀 GPIO21＋反轉 GPIO21）：
  ncm.wamr: [hello_task] tick pin21 read=1  toggle=0
  ncm.wamr: [hello_task] tick pin21 read=0  toggle=1
  …交替
```

即係：檔案系統 → 掃描 → 建表 → attach → WAMR 實例化 → 定時 tick →
host import（列印／讀 GPIO／反轉 GPIO）全條鏈都通。`ok:1` 同 `backend:"wamr"`
亦令 `status` 由「登記得到、跑不到」變成真跑。

**④ 三個「只有上板才見到」的坑（全部已修）**

1. **WAMR 會 qsort 你俾佢的 NativeSymbol 陣列**：放喺 flash rodata（`const`）→
   `Cache error: Dbus write to cache rejected`，840 ms 就 panic reboot。
   backtrace 指到 `wasm_native.c: register_natives`。改成 RAM 陣列。
2. **`os_self_thread()` → `pthread_self()` assert**：`wasm_runtime_call_wasm()`
   每次都會 `wasm_exec_env_set_thread_info()`，而 IDF 的 `pthread_self()` 對非
   pthread thread 直接 assert（`pthread.c:583`）。用第三個補丁修。
3. **WAMR 由 flash 執行程式碼 ↔ OTA 抹 flash 撞 task watchdog**：
   1.3 MB 映像 OTA 期間模組照 tick（1 Hz）→ BEGIN 的同步 erase（≈5 s）／WRITE
   同另一核 park 撞 → **rst=6（TWDT）**、OTA 中斷（裝置 reboot 返舊 slot）。
   修法：`nc_ota_action_paused()`（BEGIN 一入嚟就 true，END／ABORT 清），
   engine 喺 session 期間跳過 tick。實測之後 1.3 MB OTA 帶住模組跑都成功
   （BEGIN 4.8 s、WRITE 6.0 s 215 KB/s、END ok、rst=3）。

另外 `tools/ncm.py` 有個真 bug：meta 字串用「char 截斷再 encode」，中文字
（3 bytes）會超標，令 meta 區塊由 540 B 脹到 561 B、之後全部欄位偏移。
改成 byte-level `trunc_utf8()` 並喺 `build_meta()` 斷言長度。

**⑤ 代價（S3、tests 映像）**

| 項 | 數 |
|---|---|
| flash | 1,224,432 → **~1,315,000 B**（WAMR interp＋引擎，+92 KB） |
| 內部 heap（boot 後） | **~15 KB**（WAMR runtime 結構＋每 module slot 細；linear memory 去 PSRAM） |
| PSRAM | arena 512 KB＋linear memory 64 KB／模組＋WAMR 大 allocation |
| 每 tick 成本 | task_tick＋5 個 native（實測無 strike、budget 20 ms 用唔到 1%） |

**⑥ 未做（下一步）**

- manifest 的 `cmd` 表 → 綁 guest export（模組自訂 NC4 指令）未接：而家模組只有
  `task_tick` 週期執行，不能由主機叫函數。
- AOT（`fmt=aot`／`wamrc`）未接（P3）；而家只收 wasm。
- `resources.json` 的 provides/requires 時序：B06 declare 早過 B08 attach，
  所以模組自己 provide 的資源會喺 merge 時被標「provider 未啟動」。要嘛延後
  merge，要嘛 provider 檢查放寬到「今次開機已掃到」。pixel 任務出現前一張
  空表仍然係正確次序。
- 每核一個引擎實例（P5）未做。
- `make.py build --all`：8 塊板全部建置成功（C3／P4 release 唔受影響；WAMR 只在
  S3 的依賴圖，release 唔 link）。
- `hello_task` 的 GPIO21 只係示範腳位；board 冇外接嘢，read/toggle 用
  `GPIO_MODE_INPUT_OUTPUT` 讀返自己（輸出同時保留輸入感測）——如果唔用
  INPUT_OUTPUT，`gpio_get_level()` 喺純輸出腳永遠讀 0，會令「反轉」變成
  單方向（實測踩過）。

**⑦ 診斷提示（重要，寫給下一次）**

`console=none`＋OTG 之下，B01–B08（USB 之前）的 log 同 panic backtrace 一律收
唔到，WAMR 開機 crash 的症狀只係「USB 唔見咗」。懷疑有開機 crash 時，暫時把
`ports/hardware/S3/ESP32-S3-Mini-Nano/sdkconfig.defaults` 的
`CONFIG_ESP_CONSOLE_NONE=y` 換成 `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`，
由 ROM download mode watchdog-reset 冷開機，就可以用 USJ console 拿 backtrace；
修好後還原。

### 7.83 2026-11-17 深夜（收納定案：L0 外掛 → L1 AOT → L2 原生 → L3 硬件；首次 wasm vs C 實測 14.8×）

**① 定案（模組收納流程）**

- 新功能／測試**先做外掛模組**（通用 `.nct`，L0 wasm 直譯），喺 tests 固件驗證。
- 測試冊驗收通過後，按「量到嘅性能需要」**分層收納**：
  **L0** 外掛 wasm（通用、≈15× C）→ **L1** 外掛 AOT（同容器 `fmt=aot`、per-arch、預期 2–4× C）
  → **L2** 原生 C 固件組件（熱路徑／驅動／timing）→ **L3** 硬件加速（DMA／PPA／RMT／IRAM）。
- 每升一層要引用量測；保留上一層作 golden reference／回退；AOT 仍然受 import 白名單
  （唔算「加能力」）；原生能力只可以經 **OTA 固件**加，唔可以由 FAT 載入 native code。
- 文件：[module-adoption.md](../03_notes/module-adoption.md)、
  [test-register.md](test-register.md)（測試冊；收納入固件前一定要有一行）。

**② 首次同 workload 對照（S3 Mini-Nano、240 MHz、tests 固件）**

workload：50,000 次 LCG（`v = v*1664525 + 1013904223`，同一個 checksum）：

| 形態 | 實測（5 次） | 備註 |
|---|---|---|
| **L2 原生 C**：新測試指令 `0xF050 CPU_BURN` | **1,677–1,687 µs**（均值 1,683） | `__asm__` barrier 防優化；~8 cycles/iter |
| **L0 wasm 直譯**：`tools/ncm_samples/bench_task.wat` | **24,868–24,910 µs**（均值 24,887） | tick 內用新 import `nc_now_us()` 自量 |
| **倍數** | **≈14.8×** | 同一塊板、同一時段；兩個 checksum 都係 `1919499729` |

- 有一個 335 ms outlier（USB 擷取期間；不計入均值）。純 ALU workload，locals 喺
  internal exec stack，所以呢個倍數主要係**直譯器 overhead**，唔關 PSRAM 事。
- 順帶新增：`nc_now_us()` import（白名單第 7 個，= MPY `time.ticks_us()`）、
  `0xF050 CPU_BURN`（native 對照工具）、`bench_task` 樣本。

**③ 解讀**

- L0 適合「每 tick 唔爆 budget 的邏輯」；如果 tick 用咗 >30% budget → 升 L1 AOT；
  AOT 仍然 >30% → 升 L2 原生 C。實際門檻留待 AOT 數字出爐再校準。
- **AOT 未接**（`CONFIG_WAMR_ENABLE_AOT=n`；engine 明確拒 AOT）。P3 要：`wamrc`
  編 Xtensa、S3 PSRAM dual-bus 執行路徑、量 L1 倍數。AOT 唔等於原生 C
  （仍有 wasm 記憶體模型＋bounds check），「真·原生」只有 L2。
- 純 ALU 之外（大 framebuffer／streaming）要另外量 PSRAM 成本——緩衝管理器只
  解決 host 側搬資料，唔解決 guest linear memory 喺 PSRAM。

**④ 下一步**

1. capability provider 重構（`nc_cap_gpio`／`nc_cap_time` 先；之後 `nc_cap_led`）；
2. `nc_cap_led`＋`nc_led_show/info`，LED pattern 任務 L0 → driver 留 L2；
3. AOT spike（P3）；
4. per-module loop／prio／core（manifest 已有欄位，loader 只 attach 未調度）；
5. 測試冊逐項更新（T-NCM-008 fuzz、T-NCM-009 AOT、T-NCM-010 LED…）。

### 7.84 2026-11-17 深夜（定案：終極目標 = L3 硬件加速；L1.5 native ELF 可選但失去沙箱）

**① 討論定案（記錄）**

- viper／AOT／native ELF 的分別：
  - `@micropython.viper` = **runtime native emitter**（function 定義時即場編機器碼、放 IRAM、
    原始 pointer、冇 bounds check）→ 快，但只可信自己 code，**唔係 AOT**；
  - **L1 AOT** = 離線編機器碼，同一速度級（預期 2–4× C），但**仍然有沙箱**；
  - **L1.5 native ELF** = ~1× C，但**失去沙箱**（同 firmware 同一 address space、
    冇 MMU 隔離、crash = reboot、開機自動載入會 boot loop）。
- 「失去沙箱」的意思已寫入 [module-adoption §2.5](../03_notes/module-adoption.md)：
  記憶體隔離／能力白名單／失敗隔離三層全部冇；所以只可以俾自己寫／簽名 module。
- 官方工具：Espressif 有
  [`espressif/elf_loader`](https://components.espressif.com/components/espressif/elf_loader)
  （esp-iot-solution），支援 **S3/P4 在 PSRAM 執行 ELF／`.so`**、`dlopen/dlsym`、
  custom symbol table；所以「自己寫 OS 級動態連結器」唔係唯一路（亦唔係首選）。
  我們仍要做：收窄 symbol 白名單、ABI version、簽名／allowlist、boot safe mode、
  任務管理器整合、量 PSRAM 取指速度。估算 PoC 由幾星期降到幾日，但本質風險不變。

**② 終極目標文件**

新增 [goal-hardware-acceleration.md](goal-hardware-acceleration.md)：
- 「無敵」操作定義：**加功能唔加 CPU；加解像度唔加 jitter**；
- 三級定義（L1 可更新／L2 可收納／L3 硬件化）＋每級驗收；
- S3／P4 硬件能力表（IDF v6.0.3 `soc_caps.h` 實查）：P4 有 PPA／DMA2D／JPEG／ISP／CAM，
  S3 有 RMT／LCD_CAM／I2S／ADC-DMA／GDMA；兩者都有 AES/SHA；
- 5 個目標場景（LED 矩陣／相機 pipeline／LCD／音頻／密碼校驗）；
- 里程碑 **M1–M5**：M1 已完成（L1 外掛＋14.8× 量測）→ M2 AOT → M3 L2 收納 →
  M4 第一條 L3 pipeline（S3 RMT LED 或 P4 CAM→ISP→PPA→JPEG）→ M5「無敵」驗收；
- 量測方法、前置風險（接線／driver 成熟度／PSRAM 帶寬／信任邊界／fallback）。

**③ 測試冊新增**

T-NCM-013（L1.5 native ELF 可選 PoC）、T-NCM-014（S3 RMT LED L3）、
T-NCM-015（P4 CAM→ISP→PPA→JPEG）、T-NCM-016（LCD/顯示）。

**④ 下一步（照里程碑）**

1. **M2 AOT spike**（P3）：`wamrc`→Xtensa AOT→S3 PSRAM dual-bus 執行，量 L1；
2. capability provider 重構（`nc_cap_gpio/time`）＋`nc_cap_led`；
3. **M4 第一條 L3：S3 RMT LED matrix**（fps／CPU before-after）；
4. L1.5 native ELF 只作可選 PoC（簽名＋ABI 白名單齊備先做）。

### 7.85 2026-11-17 深夜（項目／工具重組：功能測試外掛化、效能測試留 dev、任務獨立編譯工具）

**① 固件目錄重組（目標：測試唔再混在固件）**

| 前 | 後 | 說明 |
|---|---|---|
| `components/tasks/test_mod_tasks` | **`components/host/ncm`** | 外掛宿主（loader＋WAMR）升為獨立 component；新 `NC_ENABLE_NCM` 開關（tests 自動開，release 預設 OFF） |
| `components/action/test_action` | **`components/dev/test_action`** | 開發／量測指令（0xF0xx） |
| `components/tasks/test_bench_tasks` | **`components/dev/test_bench_tasks`** | 效能測試 → 留 dev |
| `components/tasks/test_rgb_led_matrix_tasks` | **`components/dev/test_rgb_led_matrix_tasks`** | 效能／視覺測試 → 留 dev |
| `components/tasks/test_tcp_tasks` | **`components/dev/test_tcp_tasks`** | 吞吐效能 → 留 dev |
| `components/tasks/test_hello_tasks` | **刪除** | 功能測試改用外掛 `hello_task.nct` |
| `components/tasks/test_probe_tasks` | **刪除** | 測 host hub 內部 → hosttest `hub_test`＋`0xF003 HUB_BENCH` 覆蓋 |
| `main/idf_component.yml` 的 WAMR 依賴 | **`components/host/ncm/idf_component.yml`** | release 建置唔再 fetch／build WAMR（clean checkout 驗證：release lock 冇 WAMR；tests 才會 resolve） |

- `firmware/CMakeLists.txt`：`NC_ENABLE_TESTS` → `components/dev`；`NC_ENABLE_NCM` →
  `components/host/ncm`；WAMR patch hook 加 `EXISTS` 檢查。
- 注意（踩過）：ncm 一度放 `components/ncm`（第一層）→ IDF 自動當 component，
  C3/P4 因 WAMR rule 只限 S3 而 resolve 失敗；**任何 optional 組件要放第二層**
  （`components/<bucket>/name`）。
- `main.c`：移除 hello／probe include 同註冊；保留 bench／rgb／tcp 效能任務。

**② 任務獨立編譯工具**

- 新增 [tools/ncm_build.py](../../tools/ncm_build.py)：WAT／WASM（C 預留）→ `.nct`，
  讀 `<name>.build.json`（fps／budget／mem…）＋`<name>.meta.json`；`--list`／`--out`／
  `--clean`／`--device`；取代 `tools/ncm_samples/build.sh`。
- 樣本加 `api_cost.wat`（API 成本量測）；`hello_task`／`bench_task`／`api_cost`
  全部由工具建出（887／872／519 B）。
- README／tools/README／build_and_flash／testing／samples README 已同步；
  ncm 相關文件路徑全部改到 `components/host/ncm`。

**③ API 呼叫成本實測（回答「API 會唔會影響性能」）**

同一個 wasm task、N=2000，量四樣（空迴圈做底，扣掉迴圈本身）：

| 項目 | 實測（多次中位數） | per-call |
|---|---|---|
| 空迴圈（increment only） | 725 µs / 2000 | 0.36 µs / iter |
| `nc_now_us()` | 4,805 µs | **≈2.04 µs / call** |
| `nc_gpio_read(21)` | 5,440 µs | **≈2.36 µs / call** |
| LCG 算術（對照 bench） | 993 µs | 0.50 µs / iter（對得上 50k=24.9 ms） |

結論：**API 成本是「每次呼叫」固定開銷（≈2 µs），唔會拖慢模組自身運算**。
每 tick／每 frame 叫幾次（例如 10 次 = 20 µs/20 ms = 0.1% budget）完全可忽略；
**每 pixel／每 element 叫就係災難**（2000 次 ≈ 4–5 ms）→ 要 batching：一次交
buffer pointer＋length，host 一次過處理。

**④ 驗證**

- `make.py build --all`：**8 塊板全過**（C3 538 KB、P4 全部、S3 全部）。
- S3 tests 映像 1.31 MB（WAMR 只在 NCM）、release 1.14 MB（clean resolve 冇 WAMR）。
- 板子：`hello_task` live、`backend:"wamr"`、`ok:1`；api_cost 量測完已還原。
- 下一步：M2 AOT spike（P3）→ capability provider → M4 S3 RMT LED pipeline。

### 7.86 2026-11-17（外掛任務移出 firmware 樹：`modules/` ＋工具預設路徑）

**定案：外掛任務源碼唔屬於 firmware 專案。**

- 路徑重定義：`tools/ncm_samples/<name>.wat` → **`modules/<name>/`**（一個任務一個資料夾：
  `<name>.wat`／`build.json`／`meta.json`）。輸出 → `modules/out/<name>.nct`（gitignore）。
- `tools/ncm_build.py`：預設讀 repo 根 `modules/`；新增 `--dir` 指向**外部任務目錄**
  （外掛任務可以住在另一個 repo／專案，只帶工具去編譯）；`--device` 直接裝到
  MSC `/tasks/`。現有 3 個任務（hello_task／bench_task／api_cost）已搬好、重編通過
  （887／872／519 B）。
- firmware 樹（`firmware/`）而家只有宿主與驅動；`modules/` 係可搬走的資料/機器碼。
- 相關文件同步：README 目錄樹、tools/README、build_and_flash、testing、
  test-register（T-NCM-002/003/017 連結、§3.1）、module-adoption、ncm-contract、
  ncm-engine、handoff；新增 [modules/README.md](../../modules/README.md)。

**（附）指令動態插入的結論**

- 外掛**私有指令**可以「像模組一樣」在**載入時**插入（boot 或手動 reload），唔係
  任意 runtime hot-plug：`nc_action_init()` 仍然係開機統計→一次配置→排序→封存，
  外掛載入早於封存就加入，之後唯讀。
- 性能：dispatch 係排序陣列的二分搜尋（`nc_action_find`）→ 加 N 條指令只多
  log2(N) 次比較（幾十條 = 6–7 次）；**核心指令的處理成本完全唔變**。真正成本係
  「插件指令 → mediator → wasm 呼叫」的沙箱邊界（≈2 µs/call＋直譯成本），所以
  插件指令適合低頻控制／查詢，唔適合高頻 data path；慢指令要 async（回覆經 ncm
  任務）＋配額／timeout。

### 7.87 2026-11-18（命名規範：外掛任務 `modules/<role>/<name>`；action＝表格＋handler，唔加 `.nca`）

**① 外掛任務改名（嚴格命名，睇路徑就知係乜）**

```
modules/
├── tasks/                   → .nct（kind=task）
│   ├── test_<name>/         測試／量測（dev only，唔會收納入固件）
│   ├── demo_<name>/         示範
│   └── <name>/              真任務（production 候選）
├── effects/                 → .nce（kind=effect；預留）
└── out/                     編譯產物（gitignore）
```

- 現有 3 個模組改名：`hello_task` → **`modules/tasks/test_hello/`**、
  `bench_task` → **`test_bench/`**、`api_cost` → **`test_api_cost/`**；
  `<name>.wat`＋`build.json`＋`meta.json`；輸出 `modules/out/test_*.nct`
  （887／872／519 B），全部重編通過。
- `tools/ncm_build.py`：支援 role 目錄（`tasks`／`effects`），`--list` 顯示
  role／kind；輸出副檔名跟 kind（`.nct`／`.nce`）；`--dir` 外部專案；
  `build.json` 新增 `"cmds": [0x3xxx]`（外掛私有指令，vendor 區）。
- 文件：新增 [naming.md §7](../03_notes/naming.md)（外掛命名規則）；
  [modules/README.md](../../modules/README.md) 重寫；README／tools/README／
  build_and_flash／testing／test-register／handoff 全部同步。

**② `action` 的定義與 `.nca` 問題（結論）**

- `action` **唔係只有表格**：表格（`nc_action_t{cmd, handler, owner}`）只係索引，
  具體功能係各域自己寫的 C handler（`on_<動詞>`）。表喺開機統計→一次配置→排序→
  封存；`nc_action_find()` 二分搜尋。
- **唔加 `.nca`**：`.nct`／`.nce` 係可載入容器；指令 handler 係固件程式碼，
  唔可以／唔應該由外部載入（安全、實時、ABI）。外掛要加自己的指令，用
  `build.json` 的 `cmds` 宣告 **0x3000–0x3FFF vendor 區**，由 ncm 受控路由
  （未實作；配額＋timeout 一齊做）。
- [commands.md §1.1／§1.2](../01_protocol/commands.md) 已加入指令 ID 分區表
  （含外掛保留區）同「action＝表格＋handler」說明；rule 4 更新為
  「產品域 → `components/action/<域>_action`；測試 → `components/dev/test_action`」。

**③ 驗證**

- `tools/ncm_build.py --list`：3 個模組 role=tasks／kind=task；
- 全部重編 887／872／519 B；hosttest 12/12；`make.py check` 0 錯 5 舊警告。
- firmware 無改動（板子仍係 app 8007da05、`test_hello` 上板只係舊檔名；
  下次換模組時用新名 `test_hello.nct` 即可）。

### 7.88 2026-11-18（外掛模組命名收緊：leaf 尾綴＝角色；out/ 只放成品）

**定案**

- `modules/` 三個角色目錄：`tasks/`（`.nct`）、`actions/`（`.nct`，kind=normal，
  `cmds` 必須非空）、`effects/`（`.nce`）。
- **leaf 名一定要以角色結尾**：`<name>_tasks`／`<name>_actions`／`<name>_effects`；
  工具會驗證（flat 目錄則由後綴反推 role），唔啱直接報錯。
- **成品／中間產物分開**：`modules/out/` 只放最終 `.nct`／`.nce`（一入去就見到
  要收集嘅嘢）；`.wasm` 中間產物放 `modules/build/`。兩者都 gitignore。
- 現有模組改名：`test_hello_tasks`、`test_bench_tasks`、`test_api_cost_tasks`
  （資料夾／payload／容器同名）；重編 887／872／519 B。
- `modules/actions/README.md`、`modules/effects/README.md` 建立，寫明角色規則
  （actions 未實作路由前係保留位）。
- 工具：`--build-dir`（預設 `<root>/build`）、`--out`（預設 `<root>/out`）、
  `--clean` 清兩者、`--list` 顯示 role／kind；`--dir` 外部專案照樣可用；
  `build.json` 的 `cmds` 會傳 `--cmd`（非 0x3000–0x3FFF 警告）。

**驗證**

- `--list`：3 個任務 role=tasks／kind=task；`modules/out/` 只有 3 個 `.nct`，
  `modules/build/` 只有 `.wasm`。
- 黑板安裝 `test_hello_tasks.nct` → `status ncm`：`live test_hello_tasks`、`ok 1`
  （舊 `test_hello.nct` 已移除）。
- 文件同步：README／tools README／modules README／build_and_flash／testing／
  test-register（模組名同連結）／module-adoption／ncm-engine／handoff／naming §7。

### 7.89 2026-11-18（量測唔做任務模組；`tasks.json` 加 prio；資源／GPIO 現況）

**① 量測模組出 tasks → 入 `lab/`**

- 原則：**量測唔係任務**。host 內部量測用 dev 固件 native 指令（`0xF050` 等）；
  量測「外掛路徑」本身（interp／AOT、API 成本）係一次性實驗，放 `modules/lab/`。
- 改名：`test_bench_tasks` → `lab/bench_compare_lab`、`test_api_cost_tasks` →
  `lab/api_cost_lab`（leaf 尾綴 `_lab`；工具新增 lab role）；`tasks/` 只剩
  `test_hello_tasks`（smoke）。
- 量測數字已入測試冊（T-003／T-017），lab 模組量完可以移除、唔會收納。

**② `tasks.json` 新增 `prio`（可選）**

- schema：`{ "name", "level", "affinity": [c0,c1], "prio": 1..24 }`；
  `level` 管啟動次序／-1 停用、`affinity` 管跑邊核、`prio` 覆寫 loop 的 FreeRTOS
  優先級（冇寫 = 用 loop 宣告值）。
- 實作：`nc_cfg_types.h` 加 `has_prio/prio`；`nc_cfg_load.c` 解析；
  `nc_task.c` 記 `cfg_prio`、`prepare_loops()` 寫入 `rt->prio_override`、
  `nc_task_rt_start()` 用 override；status loop JSON 印**生效** prio。
- 治理不變：租戶（NORMAL／EFFECT）就算寫 7–15 都會被夾到 `NC_PRIO_OTHERS_MAX`（6）；
  SYSTEM 任務照 C 宣告、不受 tasks.json 影響。
- 各 project 的 `tasks.json` `_comment` 已補 prio 說明。

**③ 資源模型（回答「請投資源／提交什麼資源」）**

| 類型 | 宣告 | 處理 |
|---|---|---|
| 記憶體 | `nc_task_t.mem[]`／`declare()` | 開機 `nc_plan` 一次 carve（class／align／bytes）；`on_start` 收 `ptr/len/buf` |
| 硬體接線 claim | `nc_task_t.claims[]`（`pin:16`、`bus:spi1`、exclusive） | `audit()` 檢查獨占衝突；失敗的 claim 標記不算，衝突要人解決 |
| 對外 provide | `nc_task_t.provides[]`（buf／json／u32） | 登記到 provides 表；`STATUS_GET` 的 `provides` 可讀 |
| 外掛資源 | manifest `requires`／`provides` ＋`resources.json` | 掃描時合併；載入前 `nc_res_check()` 擋缺資源的模組 |

**④ GPIO 現況與缺口（重要）**

- 合約係「`hw_gpio` owner 唯一 writer」：其他人用 `nc_hw_send("gpio", CFG/SET)`、
  讀 `nc_hw_snapshot()`。
- **但外掛模組的 `nc_gpio_read/write/toggle` 直接 `gpio_config／gpio_set_level`**，
  繞過 owner：唔入 snapshot、冇 claim、狀態（pull／方向／默認電平）冇得明確指定，
  只靠 pin allowlist 擋危險腳位。→ 測試冊 T-NCM-019；
  建議方案（capability＋claim＋owner 統一寫入）寫入
  [hw-ownership §9](../03_notes/hw-ownership.md)。

**⑤ 驗證**

- hosttest 12/12；`make.py build --all` 8 板全過（prio 欄位不影響 release）。
- 上板：S3 Mini-Nano tests 映像（app `6b7ca0a4`）；`/data/config/tasks.json` 寫
  `{"name":"bench_a","level":4,"affinity":[0,1],"prio":3}` → 開機後
  `status tasks`：`bench_a` loop `core:1 layer:4 prio:3 running:1 b≈1891`（5 ms 週期），
  證實 override 生效；移除 `prio` 後回復預設 `prio:2 running:0`。
- 已還原板上 config（只留 `test_hello_tasks` level 4；缺的條目由管理器補 [0,0]），
  `status ncm`：`live test_hello_tasks`、`ok:1`。

### 7.90 2026-11-18（prio 收緊到 1–6；任務資源指南）

**① `tasks.json` 的 prio 上界＝6（唔可以搶核心保留區）**

- 原因：NC 核心（收／解／回）獨佔 **7–15**（[nc_prio.h](../../firmware/components/sys/task/include/nc_prio.h)）；
  租戶 config 如果可以寫 8，就會出現「偶爾慢」呢類極難查的搶佔。
- 實作（縱深防禦三層）：
  1. `nc_cfg_types.h` 定義 `NC_CFG_TASK_PRIO_MAX = 6`；
  2. `nc_cfg_load.c` 只接受 **1–6**，其餘（0、7、24…）當無效 → 用 loop 宣告值；
  3. `nc_task.c` 加 `_Static_assert(NC_CFG_TASK_PRIO_MAX == NC_PRIO_OTHERS_MAX)`；
     runtime `nc_task_rt_start()` 仍然會夾租戶 prio 到 ≤6（SYSTEM 例外）。
- 8 個 project 的 `tasks.json` `_comment` 改做「prio：可選，1–6…」。
- 上板驗（S3 tests，app `1b275806`）：`bench_a`：
  - `prio:3` → loop `prio:3 core1 running:1`；
  - `prio:10`（無效）→ 回落 loop 宣告值 `prio:2`；
  - `prio:5` → loop `prio:5`。
  已還原板上 config（bench 任務關閉、`test_hello_tasks` live ok:1）。

**② 新增任務資源指南**

[docs/03_notes/task-resources.md](../03_notes/task-resources.md)：四類資源
（記憶體 declare／硬體 claims／provides／外掛 requires＋resources.json）的
「怎樣宣告 → 怎樣配對 → 怎樣提交」、B06/B08 配對順序、GPIO owner 契約同
現況缺口（T-NCM-019）。hw-ownership §9 已有缺口說明。

### 7.91 2026-11-18（網絡緩衝預設審核：全部對齊量測最優；用戶唔需要調）

**① 審核結果：固件預設已經是量測最優，但有三處唔一致**

| 項目 | 之前 | 之後（跟量測） |
|---|---|---|
| CDC／USB | 4,128／1,024 chunk／4×256 | 不變（已最優） |
| UART | 1,024／4×256／driver ring 1,024×2 | 不變（已最優） |
| TCP | 16,410／2×8,205 | 不變（已最優） |
| UDP | 8,205／1×8,205 | 不變（已最優） |
| **WS（config 路徑）** | 16,384／2×8,192 | **32,768／2×16,384**（高頻 batch 建議） |
| **S3-Matrix project override** | tcp1 1×8,205、tcp2 1×8,192、udp 1×4,096 | **移除 override**，跟固件預設 |
| **legacy fallback**（`nc4_line_net`／`nc4_ws`／`nc4_udp`） | TCP/UDP 8,208＋2,048×4、WS 24 KB、UDP 16 KB | 對齊共同 profile（2×8,205／1×8,205／WS 16 KB／UDP 8,205） |

- 仍然保留：`NC4_MAX_BUSES 8`（P4-ETH 同時 5 條線，唔可以減）、plan 宣告 16 格、
  UART driver ring 1,024×2（TX 只係命令／回覆用）。
- 文件：[net-results §6](../03_notes/net-results-2026-11-15.md) 新增「固件預設＝最優」
  對照表＋「幾時仍然要寫 rx」清單。

**② 用戶需唔需要設定？→ 正常唔需要**

- 預設 = 量測最優；`links[].rx` 只係 escape hatch，project 唔應該重複寫（single source
  of truth 在固件）。
- 只有五種情況值得覆寫：①換線路參數（baud／MTU／socket buffer）；②大幀 profile
  （要過 4 KB 的 OTA chunk → CDC region ≥4,115）；③RAM 壓力（C3／無 PSRAM 同時多線
  → 收細 slots）；④未量過的新 transport（BLE／ESP-NOW／自訂）；⑤診斷／實驗（臨時
  加大 slots 量 burst，量完還原）。
- 判準：先量 `STATUS keys=net` 的 `max_dlen`／`slot_full`／`peak`／`cfg_src`；達標率
  ≥90% 就停。實測證明「加大緩衝」對吞吐冇幫助（TCP slots 1 KB→4 KB 一樣 490 KB/s）。

> **路徑註記（2026-11-18 稍後）**：§7.92–§7.94 寫的是當時的佈局（`webmaster/` 在 repo 根、
> 啟動腳本散在根目錄）。同日稍後已搬到 **`web_tools/`**（程式在 `web_tools/webmaster/`）——
> 睇 §7.95。以下保留原文，當作歷史。

### 7.92 2026-11-18（網頁工具提升一級：ESP WebMaster 搬到 repo 根，一鍵開）

- `tools/esp_webmaster/` → **`/webmaster/`**（repo 根）。理由：`tools/` 太多命令，
  網頁工作臺係「人用嘅入口」唔應該埋在工具堆；搬到上層之後路徑即係功能名。
- 一鍵啟動：
  - **`./web.sh`**（macOS/Linux）：自動建 `webmaster/.venv`＋裝 deps（`launch.py`）
    ＋開瀏覽器 → http://127.0.0.1:8010/；`./web.sh --sim` 免硬件、`--serial PORT` 直連；
  - **雙擊 `WebMaster.command`**（macOS）同一個流程，Terminal 會停住俾你睇 log。
- 文檔：root README 目錄樹＋「我要找的東西」加 WebMaster 入口；tools/README 頂部
  加「快速入口」（明確講已搬走）；webmaster/README 重寫啟動段；esp-webmaster-test
  guide 同 file-transfer／usb-config 的舊路徑更新。
- `.gitignore` 加 `.venv/`、`.pytest_cache/`（launch.py／pytest 產物）。
- 驗證：`webmaster/run.py --sim` 真係起得到（curl 200）；webmaster pytest 全過；
  `bash -n web.sh WebMaster.command` 通過。

### 7.93 2026-11-18（WebMaster 可讀 `.nct`／`.nce`／`.nca` 容器：header／manifest／meta）

- 新增 `webmaster/container.py`：純 Python NCM 容器解析（48 B header＋40 B manifest＋
  cmd table＋540 B meta），驗 magic／ABI／版本／區塊界線／payload CRC；未知副檔名
  （例如 `.nca`）照樣解析但提示「裝置只掃 `.nct`／`.nce`」。
- 新 API：`GET /api/container?path=…`（server 讀 FAT，回 JSON；壞檔仍然 200 +
  `valid:false` + 錯誤原因，UI 可顯示）。
- IDE 檔案樹：`.nct`／`.nce`／`.nca` 唔再當二進位檔下載，改開**容器檢視器**：
  - 檔頭（magic／flags／payload CRC／target）；manifest（kind／core／layer／prio／
    fps／px／mem／stack／budget／宣告指令）；meta（name／desc／usage／requires／
    provides）；驗證列表＋原始位元組前 96 B；
  - 容器 tab 停用儲存／格式化／驗證（唔會改壞 binary）；下載／刪除照常。
- `--sim` 模擬裝置：如果 `modules/out/` 有樣本，會 seed 一份 `/tasks/test_hello_tasks.nct`，
  免硬件都可以試容器檢視。
- 測試：`webmaster/tests/_ncm_sample.py` 造合法／壞容器；`test_container.py`（parser）
  ＋`test_server.py::test_container_view`（API）；**pytest 50 passed**。
- 驗證：重啟 server 後 `/api/container?path=/tasks/test_hello_tasks.nct` 回傳
  `valid:true`、kind=task、meta name／requires／provides（見下方板上實測）。

### 7.94 2026-11-18（WebMaster 一級入口：啟動腳本頁、Windows 啟動、格式化收 server）

**① Windows 啟動腳本（之前只有 macOS／Linux）**

- 新增 `WebMaster.bat`（雙擊即用）＋ `web.ps1`（等同 `web.sh` 的 Windows 版）：
  揀 Python（`py -3` → `python` → `python3`，用 `--version` 探測）→ 建
  `webmaster\.venv` → `pip install -r requirements.txt` → 起 server → 開瀏覽器。
- 三個踩過的坑（全部已修，寫進檔頭）：
  - **`.ps1` 冇 BOM 會被 PowerShell 5.1 當 ANSI 讀** → 中文註解亂碼令整個檔
    `Missing closing '}'`；`.ps1` 一律存 **UTF-8 with BOM**。
  - **`.bat` 係 cmd 用主控台代碼頁解** → UTF-8 中文會亂碼／爆語法；`.bat` 一律
    **純 ASCII**（中文訊息交由 `web.ps1` 輸出）。
  - **PS 5.1 傳 `-c "…"` 給原生程式時含引號的字串會被拆爛**（Python 回
    `SyntaxError: File "<string>"`）→ 探測改用 `--version`；`-c` 的內文唔可以
    有雙引號。
  - **cmd 唔接受 `cmd1 && ( 多行 ) || ( 多行 )`**（實測「此時不應有 (」→
    整個 launcher 直接死）→ 一律用單行 `&&` 或 `if errorlevel` ＋ `goto`。
  - `pip` 用 `--no-cache-dir`：本機 pip wheel 快取目錄可能被 ACL 鎖住（WinError 5），
    寫快取會令整個 install 失敗。
- 其他平台入口補齊：`build.sh`（Linux 建置）、`run_web.sh`（Linux 通用）、
  `make.bat`（Windows 建置）；`web.sh` 檔頭加平台對照。

**② UI 新增「啟動」頁（分類層級）**

- 左邊 rail 第一項 **🚀 啟動**；冇 hash 時它係預設頁（連上裝置才跳去「設備」）。
- 三層結構：**分類 → 平台 → 腳本卡片**。分類固定四層（空分類唔顯示）：
  網頁工作臺／建置-燒錄／板子-模擬器／AI-整合。
- 平台分段（Windows／macOS／Linux／通用）＋ **自動偵測**（UA）：自己平台的卡片高亮
  「你嘅平台」，其他平台變暗；可勾「只顯示我嘅平台」。`.sh` 顯示 **macOS／Linux**。
- 每張卡有：中文摘要、**可直接複製的指令**（`.\WebMaster.bat`、`./web.sh`，唔含本機
  絕對路徑）、提示、參數 chips、**睇內容**（只讀全文，唔會執行）。
- 後端 `webmaster/scripts.py`：分類／平台／摘要／參數全部有規則可循（檔名關鍵字、
  副檔名、`param()` 區塊、檔頭註解，支援 `#`／`REM`／`::`／`<# #>`，跳過 shebang／
  `@echo off`）。已知腳本用 `KNOWN` 表給中文文案（`.bat` 只能寫英文）。
- **安全**：`read()` 只准 repo 根直屬檔、副檔名白名單、拒絕 `../`、唔跟 symlink。
- API：`GET /api/scripts`、`GET /api/scripts/one?name=…`。

**③ JSON 格式化收歸 server**

- 新增 `webmaster/formatting.py` ＋ `POST /api/format`（唯一真相；UI 由它接手）。
- 壞 JSON **唔改內容**，回 `line`／`col`；非 `.json`、>1 MiB 直接拒絕。
- UI 的 `Ctrl/Cmd-Shift-F` 同「格式化」按鈕改走 API，toast 顯示
  「第 N 行，第 M 欄」與位元組變化。

**④ 其他**

- `test_flash.py` 兩個測試由 pytest `tmp_path` 改用 `workdir` fixture：
  Windows sandbox 會為 `tmp_path` 加「只俾建立者」ACL，`scandir` 會 WinError 5
  （之前一直有 2 個 error）。
- 測試：新增 `test_scripts.py`（分類／平台／參數／防穿越）、`test_scripts_api.py`
  （API＋repo 根唔存在）、`test_format.py`（輸出／壞 JSON 位置／大小上限／API）；
  **pytest 84 passed ＋ 1 skipped**（symlink 需要管理員權限，Windows 會 skip）。

**⑤ 驗證**

- Windows 實機：雙擊流程 `WebMaster.bat → web.ps1 → venv → deps → server` 全程通；
  `.\web.ps1 -Sim -Port 8019` 起得到，`/api/info` 200。
- 瀏覽器實測（ego-browser，127.0.0.1:8019）：啟動頁 4 個分類／7 張卡、平台徽章
  `Windows`／`macOS／Linux`、自動偵測＝Windows、`2/5` 適用數、複製指令、睇內容（771 B）。
- IDE：`/config/system.json` 壓成一行 → 格式化 → 11 行標準 JSON（66 B → 104 B）；
  壞 JSON 測試 → toast「第 2 行，第 8 欄：Expecting value」且內容不變。

### 7.95 2026-11-18（網頁工具收納：全部收進 `web_tools/`，根目錄只剩建置工具）

**① 目錄定案**

之前網頁工具「散落一地」：程式在 `webmaster/`、5 個啟動腳本散在 repo 根，
同與 web 無關的 `make.py`／`build.sh`／`make.bat` 混在一起。

```text
repo/
├─ make.py  build.sh  make.bat     建置（同網頁工具無關）
└─ web_tools/                       ← 網頁工具全部喺呢度
   ├─ README.md                    唯一入口文件（原本 webmaster/README.md）
   ├─ WebMaster.bat  web.ps1       Windows
   ├─ web.sh  run_web.sh           macOS／Linux
   ├─ WebMaster.command            macOS 雙擊
   └─ webmaster/                   server ＋ 前端（程式本體）
      ├─ run.py launch.py server.py scripts.py formatting.py container.py …
      ├─ static/  tests/  requirements.txt
      └─ .venv/  .simfs/           生成物（gitignore）
```

- 全部用 `git mv`（歷史保留）；`.venv` 先刪（venv 唔可以搬，會留絕對路徑）再由
  `web.ps1` 重建。
- **根目錄唔留跳板**（用戶決定）：要雙擊就入 `web_tools/`；文件與 UI 都講清楚路徑。
- 好處：`git status`／新人都只會見到一條界線（建置 vs 網頁工具），
  唔會再問「web.ps1 同 make.py 有咩關係」。

**② 路徑假設修正（搬移唔止係 `git mv`）**

| 位置 | 之前 | 之後 |
|---|---|---|
| `server.py` REPO_ROOT | `BASE_DIR.parent`（=webmaster 上一層） | `BASE_DIR.parent.parent`（repo 根） |
| 啟動腳本掃描根 | 只有 repo 根 | **兩條**：`<repo>/web_tools` ＋ `<repo>`（新增 `script_roots()`） |
| `sim.py` 找 `modules/out` 樣本 | `parents[1]` | `parents[2]`（多了一層） |
| `tests/test_container.py` | `parents[2]` | `parents[3]` |
| `scripts.py` | 單根 `discover(root)`／`read(root, name)` | `discover(roots)` 多根；`rel` 由 repo 根起算（`web_tools/web.sh`、`make.bat`） |
| `read()` 防穿越 | 只准單檔名 | 准 `<root>/<檔名>` 或 `<root>/<一層>/<檔名>`，仍然拒絕 `..`／絕對路徑／symlink |
| API | `?name=web.sh` | `?rel=web_tools/web.sh`（亦可 `?name=` 由 server 找；兩者皆無 → 400） |
| UI 命令 | `.\WebMaster.bat` | `.\web_tools\WebMaster.bat`（由 repo 根起算，貼落終端就用得） |
| UI 卡片 | 只有平台徽章 | 多一個**位置徽章** `web_tools/`（repo 根的腳本唔顯示） |

**③ 文件同步**

- `web_tools/README.md`（原 `webmaster/README.md`）：加「呢個資料夾有咩」目錄樹、
  啟動表改為「`web_tools/` 內 vs repo 根」、API 改 `?rel=`。
- 根 `README.md`：目錄樹、啟動對照表全部改成 `web_tools/…`；「我要找的東西」加
  「網頁工具的文件／API／全部程式 → web_tools/README.md（唯一入口）」。
- `tools/README.md` 的「快速入口」、`docs/README.md`、`docs/03_notes/file-transfer.md`、
  `docs/03_notes/usb-config.md`、`docs/02_guides/esp-webmaster-test.md` 全部更新。
- §7.92–7.94 保留原本寫法（係當時的事實），但加咗「路徑已於 §7.95 搬到 web_tools/」註記。

**④ 測試與驗證**

- 測試改成真實佈局（`web_tools/` ＋ repo 根）：`test_scripts.py` 加
  「`rel` 由 repo 根起算」測試；`test_scripts_api.py` 重寫（多根、`?rel=`、
  10 種穿越全部 404、冇目標 → 400、repo 根唔存在 → 空清單而唔係 500）。
- **pytest 90 passed ＋ 1 skipped**。
- 語法：`web.sh`／`run_web.sh`／`WebMaster.command` `bash -n` 通過；
  `web.ps1` PS 5.1 parse OK、UTF-8 BOM 保持；`WebMaster.bat` 純 ASCII。
- 實機：由 repo 根跑 `web_tools\WebMaster.bat --port 8010` → 自動建 venv、裝 deps、
  起 server、開瀏覽器，`/api/info` 200。
- 瀏覽器：`/api/scripts` 回 7 個腳本、`roots = web_tools, esp_Net-Core`、
  `rel`／`location` 正確；啟動頁卡片顯示 `web_tools/` 徽章、指令係 `.\web_tools\web.ps1`。

### 7.96 2026-11-18（WebMaster 設定檔：基礎數值集中，port 被佔用自動換）

**① 問題**

`WebMaster.bat` 雙擊時報「Port 8010 已被佔用（可能係另一個 WebMaster）」並 exit 6，
要人手換埠。根因唔止係「仲有個 server 開住」，而係**四方各有預設**：
`web.ps1` 寫死 8010／`run.py` 又一個 8010／`web.sh` 寫死 `--open`／
沒有地方講「預設連 sim 定唔連」。改一個地方，其餘三個唔會跟。

**② 定案：`web_tools/settings.json`（＋`settings.local.json`）**

- **位置：`web_tools/`——同啟動器同層**（唔係收喺 `webmaster/` 入面）。改 port／預設裝置
  係「打開工具」那一層的事，打開 `web_tools/` 就見到；程式目錄只有**預設池**
  （`settings.py` 的 `DEFAULTS`），冇填的 key 就落返預設。
- 檔：`settings.json`（團隊預設，入 git）／`settings.local.json`（本機覆寫，`web_tools/.gitignore`）。
- **可以只寫想改的 key**（深層合併）：`{"server":{"port":8020}}` 就夠。
- **優先次序：命令列 > settings.local.json > settings.json > 內建預設池**；
  亦支援 `ESPWM_PORT`／`ESPWM_HOST`／`ESPWM_AUTOCONNECT`／`ESPWM_LOG_LEVEL`。
- 內容（`web_tools/webmaster/settings.py` 有完整 schema＋範圍）：

| 段 | key | 預設 | 說明 |
|---|---|---|---|
| server | `host` / `port` | 127.0.0.1 / 8010 | 綁定 |
| server | `auto_port` / `auto_port_scan` | true / 20 | **被佔用就自動揀下一個** |
| server | `open_browser` / `log_level` | true / info | |
| device | `autoconnect` | `"sim"` | `"sim"`／`"COM13"`／`null`（UI 自己揀） |
| device | `baud` / `sim_dir` | 115200 / null | |
| flash | `esptool_chip/baud/before/offset` | `""`／460800／usb_reset／0x0 | 固件頁預設 |
| ui | `default_view` | launch | 冇 hash 時開邊頁 |

- **launcher 唔再寫死任何值**：`web.ps1`／`web.sh` 只把你明確俾的參數轉交 `run.py`；
  `web.ps1` 先用 `run.py --print-config` 印一行「設定檔：port=… autoconnect=…」再啟動。
  （所以「改咗設定但仍然報 8010」呢類問題唔會再出現。）
- **壞值要大聲**：型別錯／超出範圍／枚舉錯 → 報錯並指出 key 同來源檔
  （`server.port` 收到 `"8010"` 或 `true` 都會即刻擋）；未知 key 只警告，
  `_comment` 之類靜靜容許。
- 新指令：`run.py --print-config`（睇實際值＋來源，唔起 server）、
  `--write-config [--force]`（產生帶註解的 settings.json）、`--auto-port/--no-auto-port`、
  `--no-open`、`--log-level`。
- 新 API：`GET /api/config`（唯讀，實際生效值＋邊個檔提供＋local 有冇存在）。
- UI「啟動」頁新增**目前設定**卡（11 個基礎值一眼睇完，可 ⟳ 重讀）。

**③ 行為對齊（避免改差）**

`device.autoconnect` 預設 `"sim"`：雙擊 `WebMaster.bat` 仍然「一開就有畫面（模擬裝置）」，
同之前一樣；要真板就 `-Serial COM13`（CLI 永遠贏）或改設定檔。

**④ 驗證**

- 實測自動換埠：先佔 8010 開一個 → 第二個自動去 8011；再開第三個 → 8012
  （log 有 `Port 8010 已被佔用 → 改用 8011`）。
- 設定檔：`--print-config` 正確顯示來源；`settings.local.json` 覆寫生效；
  環境變數覆寫生效；壞 JSON 報「第 N 行第 M 欄」；`"port": "8010"`／`"port": true`
  都被擋並指出 `server.port`。
- 測試：新增 `tests/test_settings.py`（18 支）——優先次序、壞值、bool≠int、
  未知 key 只警告、`write_default` 唔覆蓋、repo 內 settings.json 一定讀得通、
  `port_in_use`／`find_free_port`、`run.py` 的 CLI 預設一律 None。
  **pytest 108 passed ＋ 1 skipped**。
- UI：瀏覽器實測設定卡 11 項正確（`settings.json` 為來源、auto_port=開、autoconnect=sim）。


### 7.97 2026-11-18（WebMaster 真板優先：`autoconnect: "auto"`，唔再偷偷開模擬）

**① 問題**

`autoconnect` 預設 `"sim"`，所以每次開機都自動連一個**模擬裝置**；用戶插住真板
（COM20，`VID:PID=303A:1001` Espressif）卻見到 device strip 寫住「sim · sim」，
要自己斷線、揀 port、再連線。而 device 下拉更出現 `sim · sim` 這種重複標籤。

**② 定案：真板優先，搵唔到就唔連**

- `device.autoconnect` 預設改為 **`"auto"`**：
  - 掃 `serial.tools.list_ports`，只認**有 VID 的 USB 序列**，白名單
    `0x303A`(Espressif 原生 USB)／`0x10C4`(CP210x)／`0x1A86`(CH34x)／`0x0403`(FTDI)／
    `0x1B4F`／`0x2341`；
  - **排除**：Intel AMT SOL、藍牙 SPP（就算有 VID 都排除）、冇 VID 的虛擬／PCI 埠；
  - Espressif 原生 USB 優先；`prefer_port` 可以在 auto 時指定優先埠（但**唔會**讓
    非板埠過關）。
  - **搵唔到板 = 唔連**，log 印「未偵測到板子（USB 序列）」，UI 仍可自己揀 port。
    **唔會** fallback 去模擬。
- 新增 `settings.device.prefer_port`。
- 判斷邏輯只有一份：`webmaster/link.py` 的 `is_likely_board()`／`find_board_port()`；
  `/api/ports` 回 `board`／`suggested` 給 UI，前端唔再自己寫一套 heuristic。

**③ UI 唔再撈亂真板同模擬**

| 之前 | 之後 |
|---|---|
| device 下拉：`sim · sim` | `COM20` ／「模擬裝置（無硬件）」 |
| port 下拉：COM3（Intel AMT）排第一 | `★ COM20` 排第一並預設選中（★ = 疑似板） |
| 按鈕：模擬裝置 | 按鈕：**模擬（無硬件）**（tooltip 講明唔會碰真板） |
| 冇板時靜靜咩都唔做 | log 講「未偵測到板子」，UI 照樣可揀埠 |

**④ 驗證（真板：S3 Mini-Nano／COM20）**

- 開 `web_tools\WebMaster.bat` → log「自動偵測到板子：COM20」→ `/api/info`
  `connected:true sim:false port:COM20`。
- `/api/status?keys=sys,storage`：`chip=esp32s3`、`fw=0.1.2`、`app=08d1d1ac`、
  `heap=68,548`、`storage total=872,448 free=798,720`、`mode=app`。
- `/api/manifest`：10 個檔（`/config/*.json`、`/config/zero.txt` 等），真實 FAT。
- 終端有真板 log：`I (32486) netcore: t=… dt=1000002 us heap=67844`。
- `/api/ports`：`COM20 board=true suggested=COM20`；COM3／COM32／COM33 `board=false`。
- UI：device 下拉 `COM20`、port 下拉 `★ COM20` 排第一且被選中、ticket
  `esp32s3 / COM20 · app`、設備頁顯示真 chip／fw／heap／storage。
- 測試：新增 `tests/test_link_ports.py`（18 支）——VID 白名單、Intel AMT／藍牙排除、
  「冇 VID 唔算板」、「有 VID 但寫明藍牙都唔算」、`prefer_port` 指向系統埠時要忽略、
  Espressif 優先。**pytest 126 passed ＋ 1 skipped**。


### 7.98 2026-11-18（Windows cp950 崩潰 + 自動連線失敗要出聲）

**① `UnicodeEncodeError` 會整個程式收場（唔止亂碼）**

繁中 Windows 的 Python 用主控台代碼頁（`cp950`／Big5）輸出。只要字串有一隻
Big5 沒有的字，`print()` 就 raise `UnicodeEncodeError` —— **整個 process traceback**，
唔係「顯示亂碼」咁簡單。實測爆點：

```
run.py --print-config
  print(json.dumps(...))        # effective 裡面有 settings.json 的 _comment
  UnicodeEncodeError: 'cp950' codec can't encode character '\u55ba'
```

`\u55ba` = **「喺」**（註解文字有「插住嘅真板」「搵唔到就唔連」）。我之前的測試
全部帶了 `PYTHONIOENCODING=utf-8` 所以冇暴露——**用戶環境冇設就一定死**。

- 修 1：新增 `webmaster/console.py`（`setup()`），同 `make.py` 一樣**只放寬
  `errors="replace"`、唔改 encoding**（改 utf-8 會令 cp950 主控台整版變亂碼）。
  `run.py`／`launch.py` 一 import 就呼叫，**喺任何 print 之前**。
- 修 2：新增 `settings.public()`，把 `_comment*` 這類說明欄位從
  `--print-config` 同 `/api/config` 的輸出剔除——註解唔係設定值，少印就少一個爆點。
- 測試：`tests/test_console.py`（6 支）——先證明 cp950 stream 真係會爆，
  再驗證 `setup()` 之後「怪字變 `?`、正常中文照出」、`public()` 剝註解、
  `run.main(["--print-config"])` 在 cp950 stream 下 rc=0 且輸出無 `_comment`。

**② 自動連線失敗唔可以靜靜 `connected:false`**

場景：已經有個 WebMaster 開住 COM20，第二個實例（自動換 port 到 8012）再去開
同一個序列埠 → 開埠失敗。之前只有一行 `autoconnect 失敗：…` 印喺 console，
**UI 完全唔知**，用戶見到「未連線」會以為板壞。

- `server.py`：`State.autoconnect_error` + `_friendly_connect_error()`，把
  `Access is denied`／`busy`／`PermissionError` 翻譯成
  「個埠好似被另一個程式佔用（另一個 WebMaster／Arduino 監控／PuTTY？）」。
- `/api/info` 回 `autoconnectError`。
- UI：開機讀到就 `logLine` + `toast`（12 秒），唔會靜靜。
- 測試：`tests/test_connect_errors.py`（6 支）——佔用／timeout／未知錯誤的文案，
  以及 `/api/info` 在「連唔到」「冇設定」「連得到」三種情況的值。

**③ 驗證**

- 無 `PYTHONIOENCODING` 下 `python run.py --print-config` rc=0、純設定值。
- 無 `PYTHONIOENCODING` 下跑 `web.ps1`：`設定檔（web_tools\settings.json）：port=8011
  … autoconnect=auto` 正常印出。
- 真板（使用者把 `server.port` 設成 **8011**）：`connected:true sim:false port:COM20`、
  `chip=esp32s3 fw=0.1.2 heap=68,132`、`storage 798,720/872,448`。
- 第二個實例：`autoconnectError=連唔到 COM20：個埠好似被另一個程式佔用…`。
- **pytest 138 passed ＋ 1 skipped**。


### 7.99 2026-11-18（把自動偵測講出來：掃一次、唔逐個開埠、跳過要講原因）

**① 用戶問「係唔係一開就掃描全部，然後自動識別？」**

係——但要講清楚**掃幾多、做咩**：

- `serial.tools.list_ports.comports()` 讀的是**中繼資料**（埠名／description／
  VID-PID／序列號），Windows 上問 SetupAPI／registry，**幾十毫秒、一次性**。
- **唔會逐個埠開一次試**（開埠會打斷板上程式，亦可能搶走 Arduino 監控／PuTTY
  正在用的連線）。真正開埠只有最後揀中的那一個。
- 判斷＝有 VID 的 USB 序列＋VID 白名單（303A／10C4／1A86／0403／1B4F／2341），
  排除 Intel AMT SOL、藍牙 SPP、冇 VID 的虛擬埠；Espressif 原生 USB 優先。

**② 但之前 log 只講一句「自動偵測到板子：COM20」**

用戶唔知跳過了幾多個、為咩跳過。改成有結構的說明：

```
[esp_webmaster] 掃描序列埠：共 4 個 -> 疑似板 1 個（只讀 USB 中繼資料，唔會逐個開埠試）
[esp_webmaster]    選中 COM20（Espressif 303A:1001）
[esp_webmaster]    跳過：COM3=Intel AMT SOL、COM32=藍牙序列埠、COM33=藍牙序列埠
```

- `link.scan_ports()` 回結構化結果（total／boards／chosen／others／skipped＋原因），
  `link.format_scan()` 負責出人話；插兩塊板會多一行提示 `--serial COM21`。
- 新增 `run.py --list-ports`：只掃描並解釋，**唔起 server**。
- 用 ASCII 符號（`->`）唔用 `✓`／`·`：cp950 冇 `✓`（U+2713），一印就爆。

**③ 重定向到檔案改寫 UTF-8**

`console.setup()` 分兩種情況：

| 情況 | encoding | errors |
|---|---|---|
| 真主控台（tty） | 保持系統碼頁 cp950 | replace |
| 被 pipe／重定向到檔案 | **UTF-8** | replace |

所以 `WebMaster.bat > boot.log` 的日誌用任何編輯器都讀得明（原本寫 cp950 會亂碼）；
主控台仍然用 cp950（硬改 utf-8 會令整版中文變亂碼）。

**④ 驗證**

- `python run.py --list-ports` → 上面三行、rc=0、無 `PYTHONIOENCODING` 亦唔爆。
- 重定向到檔案後以 UTF-8 讀 → 中文完整正確。
- 所有新訊息用程式檢查過**全部可編成 cp950**。
- 真板（8011）：`connected:true sim:false port:COM20`、`autoconnectError=null`。
- **pytest 140 passed ＋ 1 skipped**（`test_console.py` 增到 8 支，涵蓋
  tty＝cp950／重定向＝UTF-8 兩條路）。


### 7.100 2026-11-18（前端拆模組；刪「啟動」頁；JS／Python 分工講清楚）

**① 刪 `#launch`（承認理解錯）**

原本把「快速啓動網頁腳本放進去瀏覽器」理解成「在 UI 裡列出 repo 的啟動腳本」，
做成 rail 第一項的「啟動」頁。實際用起來係多餘的——**你都已經打開工具了，
站內再教一次啟動有咩用**。已刪：

- HTML：rail 按鈕、`<section data-view="launch">`、對應 CSS（約 100 行）
- JS：`launch*`／`loadScripts`／`loadServerConfig`／`copyText` 全部移除
- `settings.ui.default_view` 唔再接受 `"launch"`（改成 `device|ide|drive|flash|monitor`，預設 `device`）
- 鍵盤快捷鍵改回 `1`–`5`（設備／IDE／隨身碟／固件／指令）
- **`/api/scripts` 保留**（AI／CLI 用），只係冇 UI。

**② 前端拆成 12 個模組（`static/js/`）**

本來 2,560 行單一 `app.js`，17 個區塊撈在一起。現在：

```
00-core(狀態/工具/api) 10-connection 20-terminal 30-status 40-files
50-drive 60-flash 70-console 75-shell(switchView+bindUI)
80-ide 85-container 99-app(init)
```

- **傳統 `<script>` 按檔名次序載入**，唔用 ES module、唔需要打包／build step；
  `index.html` 換成 12 個 `<script src>`，舊 `app.js` 刪除。
- 切割用行號機械式進行（唔手抄），每檔都有 `"use strict"`，`node --check` 全過。
- 新增 `tests/test_frontend.py`（8 支）：模組清單／載入次序（core 首、app 末）／
  每檔 `use strict`／`node --check`／**JS 的 `$("#id")` 必須存在於 index.html**／
  `#launch` 冇殘留／`api()` 路徑都係 `/api` 開頭。
  （拆檔最易中的錯就係「HTML 漏個 id」，瀏覽器只會 `Cannot read properties of null`。）

**③ JS／Python 分工（回答「會不會影響我 JS 的讀取」）**

| 層 | 做咩 | 平台差異 |
|---|---|---|
| 瀏覽器 JS | 只做畫面與互動 | 冇（瀏覽器本身跨平台） |
| server Python | 序列埠、檔案系統、`settings.json`、esptool、NC4 | 都集中在 `link.py`／`flash.py`；`serial.tools.list_ports` 自己處理 Win／macOS／Linux |

- 瀏覽器**冇權**讀序列埠或檔案系統，所以「讀 port／讀檔」只能在 server；
  JS 只接 JSON。
- 「這是不是板子」的判斷**只有一份**（`link.is_likely_board()`），經
  `GET /api/ports` 的 `board`／`suggested` 傳給前端；之前曾在 `app.js` 另寫一套，
  已收回。所以改 JS 不會跟後端打架。

**④ 驗證**

- 真板 8011：`connected:true sim:false port:COM20`；12 個模組全部 200；舊
  `/static/app.js` 已 404。
- 瀏覽器：rail 只剩 5 項、無 `#launch`；`window.*` 的 14 個代表函式全部係 function；
  逐頁切換（device／ide／drive／flash／monitor）都 render 正常。
- IDE 實測開真板檔案：`/config/system.json`（2,120 B、`JSON ✓`、12 個樹節點）。
- 指令頁實測真板：`0x1101` → `0x1102` 94 bytes。
- **pytest 148 passed ＋ 1 skipped**（新增 `test_frontend.py` 8 支）。


### 7.101 2026-11-18（第三條燒錄路徑：esptool-js；環境自檢＋一鍵裝 ESP-IDF）

**① 為什麼加第三條路，而不是取代第二條**

用戶問「可否用 esptool-js 燒錄，其後全靠 API」。技術上可以，但它**不會消滅**
「序列埠只能有一個主人」這個約束，只是把埠的工作從 server 搬到瀏覽器
（見 [`esptool-js` README](https://github.com/espressif/esptool-js)：建基於 Web Serial，
Chrome／Edge 89+，需 user gesture 選埠）。所以定位成**可選的第三條路**，三條並存：

| | ① NC4 OTA | ② server esptool | ③ 頁面燒錄（esptool-js） |
|---|---|---|---|
| 要放開埠 | 唔需要 | server 自動 | 手動交接 |
| AI 可燒 | ✅ | ✅ | ❌ |
| 適用 | S3／C3 日常 | P4／救磚／首燒 | 零安裝、Chrome |

**② 序列埠交接（新的狀態機）**

- `State.handover = {port, at, device, sim}`；交接期間 server **唔會**自己重開埠。
- `POST /api/port/release`（關 link、記錄交接）→ 瀏覽器 Web Serial 燒 →
  `POST /api/port/reclaim`（重連，模擬裝置亦處理）。
- `GET /api/port/state` 回 `{handover, port, ageSec, stale(>10 分鐘), browserFlash}`。
- 交接期間其他 API 回 **409 並講明原因**（原本會變成「未連線」這種誤導訊息）。
- 實測（真板 S3／COM20）：release 後**另一個 process 真的開得到 COM20**
  （證明埠真空出來）→ reclaim 後 `connected:true`。
- 設定 `flash.browser_flash`（預設 true）可整張卡停用。

**③ esptool-js vendored 而非 npm**

- `static/vendor/esptool-js/`：`bundle.js`（308.5 KB，pako 已內聯）、`LICENSE.txt`
  （Apache-2.0，vendor 必須保留）、`VENDOR.md`（版本／來源／怎樣重建）。
- `bundle.js` 是 **ES module**，本專案其餘是傳統 script → 加 `loader.js` 薄 shim
  把 export 掛上 `window.esptooljs` 並發 `esptooljs-ready` 事件。
- 要改行為就在 `static/js/65-browser-flash.js` 外面包（進度／錯誤中文化／交接／自檢），
  唔好改 minified bundle。

**④ 環境自檢＋安裝（`env.py`）**

- 11 項工具：python／pip／deps／esptool／git／cmake／ninja／node／**idf**／
  **idf_toolchain**／serial_driver；每項有 `status`／`version`／`impact`／`fix`。
- **五種能力分開講**（用戶最常混淆「燒到」與「build 到」）：
  `run_server`／`flash_nc4_ota`／`flash_esptool`／`flash_browser`／`build_firmware`。
  本機實測：`build_firmware=false`（冇 IDF），其餘四項 true。
- `cmake 4.x` 會附註「部分 IDF 版本要 `-DCMAKE_POLICY_VERSION_MINIMUM=3.5`」。
- API：`GET /api/env`、`POST /api/env/install`（**confirm 必填**）、
  `GET /api/env/install?since=N`（逐次讀新行，唔阻塞）。
- 安全：**唔會覆蓋非空又唔係 IDF repo 的資料夾**（回 `rc=-2` 並保留檔案）；
  目標晶片名驗證；命令以 list 傳 `Popen` 不經 shell；一次只准一個工作。
- 開機自動檢查一次（可用 `--no-env-check` 關），缺的項目印一句並指向 UI／API。

**⑤ UI**

- 新增 rail **「環境」**（第 6 項，鍵盤 `6`）：能力 grid、11 項工具表、
  安裝區（項目／晶片／路徑）＋即時日誌。
- 固件頁加第 4 卡「頁面燒錄」：三步按鈕、offset／baud／mode／freq／size／eraseAll、
  進度條、日誌、`?` 自檢（Web Serial／esptool-js／secure context）。
- 前端模組由 12 → **14**（+`65-browser-flash.js`、+`90-env.js`）。

**⑥ 驗證**

- pytest **174 passed ＋ 1 skipped**（+`test_port_handover.py` 8 支、`test_env.py` 18 支）。
- 真板：三條路徑能力全 true；release→外部程式開得到 COM20→reclaim 後重連；
  交接期間 `/api/status` 回 409 附「交畀瀏覽器」說明。
- 瀏覽器：`window.esptooljs` 有 22 個 export；`navigator.serial` 存在；
  環境頁顯示 11 行、能力 5 格；`#launch` 頁已不存在。
- 開機日誌：`環境：run_server=v flash_nc4_ota=v flash_esptool=v flash_browser=v build_firmware=x`。


### 7.102 2026-11-18（AI 也能發起頁面燒錄：佇列＋人在最後按一下）

**① 先釐清問題**

用戶問「頁面燒錄為什麼 AI 不能操作」。準確講法：

- **AI 本來就燒得到**（① NC4 OTA／② server esptool 兩條都係 REST）。
- ③ 頁面燒錄之所以「AI 不能」，唯一原因是 **Web Serial 的
  `navigator.serial.requestPort()` 必須有 user gesture**——這是瀏覽器安全模型，
  任何網頁都繞不過（不是本專案的限制）。
- 因此正確做法不是「讓 AI 假裝人手勢」，而是 **AI 下指令、人按一下、結果回 AI**。

**② 新增：燒錄請求佇列**

| API | 用途 |
|---|---|
| `GET /api/flash/paths` | 三條路徑的可用性＋`aiCanInvoke`＋`needsPortHandover`＋`humanGestureRequired` |
| `POST /api/flash/request` | AI 上傳 `.bin` 排隊（`offset`／`mode`／`freq`／`size`／`eraseAll`／`note`） |
| `GET /api/flash/request` | 目前 pending ＋ 最近 5 條歷史 |
| `GET /api/flash/request/{id}/image` | 瀏覽器下載映像去燒 |
| `POST .../claim`、`.../result`、`.../cancel` | UI 接手／回報（`ok`／`error`）／拒絕 |

- 狀態機：`pending → claimed → done|failed`（或 `cancelled`）；
  **同一時間只准一個 pending**，第二個回 409。
- 映像存 `webmaster/.flashq/`（gitignore、`ESPWM_FLASH_DIR` 可覆寫），
  **燒完／取消即刪**；上限 8 MiB；offset 驗證非負整數。
- UI：WS `flash_request` → 固件頁彈「AI 請求燒錄」橫幅＋toast；
  按「執行」＝claim → release 埠 → `requestPort()`（人手勢）→ `writeFlash`
  → reclaim → `result(ok)`。開頁時亦會 `GET` 一次，唔會漏掉離線期間的請求。
- 前端模組 14 → **15**（+`66-flash-request.js`）。

**③ 驗證**

- pytest **188 passed ＋ 1 skipped**（+`test_flash_request.py` 14 支：佇列／映像回讀／
  claim 兩次 409／result 成功失敗／取消／上限／空檔／壞 offset／未知 id）。
- 實機流程：`POST /api/flash/request`（X-Actor: ai，1 KiB 測試映像）→
  `GET` 見到 `pending / by=ai` → 重新載入 UI 自動彈出橫幅（截圖）＋toast
  「AI 請求燒錄（1.0 KiB）」→ 按「拒絕」→ `history: cancelled`、pending 清空。
- 員測試殘留：測試改為 monkeypatch `server.FLASH_DIR`，唔會再喺 repo 留 `.flashq/`。

**④ 定位（唔取代 ②）**

頁面燒錄仍然係「server 側冇 esptool／想用瀏覽器埠」時的備選。AI 用 ② 更快更穩；
③ 的價值是**唔需要 Python 也能燒**，以及可以由 AI 發起、人在最後確認。


### 7.103 2026-11-18（IDF 版本化安裝：v6.1.0 根本唔存在；Windows 官方支援）

**① 查證結果（唔靠記憶）**

| 問題 | 查證 | 結論 |
|---|---|---|
| IDF 有 Windows 版？ | `esp-idf/v6.1.1/docs/en/get-started/windows-setup.rst` HTTP 200；`install.ps1` 存在 | **有，官方支援** |
| `v6.1.0` tag 存在？ | GitHub API `git/ref/tags/v6.1.0` → **404**；`v6.1`、`v6.1.1` 存在 | **冇 `.0`**（慣例 `v6.1`＋`v6.1.1`） |
| Python 版本？ | EIM 先決條件頁：支援 **3.10–3.14**，「3.14 已在 Windows／macOS／Linux 完整支援」 | 本機 3.14.6 ✓ |
| 可裝進 server 的 venv？ | `install.ps1` 呼叫 `idf_tools.py install-python-env`，在 `%USERPROFILE%\.espressif\python_env\` **自建**環境 | **唔可以亦唔需要** |

**② 實作：版本化安裝**

- `env.fetch_idf_versions()`：GitHub tags，**快取 1 小時**，離線時回舊快取＋`error`（唔 raise）。
- `env.stable_versions()`：濾走 `-dev`／`-rc`／`-beta`／`-alpha`。
- `env.normalize_version()`：`latest`／精確 tag／補 `v`／**去掉 `.0`**／同系列取最新修補／
  未知版本只警告（回原文照試）。回 `(tag, 說明)`，說明會寫入安裝日誌。
- `clone_command(dir, version)` 加 `--branch <tag>`。
- `Installer.start(…, version=)`；已存在 repo **唔會**自動切版本（會提示）。
- API：`GET /api/env/idf/versions`（`force`／`prerelease`）、`POST /api/env/install` 收 `version`。
- UI：環境頁加**版本下拉**（實時 41 個 tag）＋「↻ 版本」重新拉；記住上次選擇；
  確認對話框會顯示將要裝的版本。

**③ 驗證**

- `GET /api/env/idf/versions` → `latest=v6.1.1`、40 個版本、`v6.1.0` **不在**清單、
  `v6.1`／`v6.1.1` 在。
- `normalize_version("6.1.0")` → `("v6.1", "6.1.0 唔存在（ESP-IDF 冇 .0 tag）→ 用 v6.1")`。
- 瀏覽器：下拉 41 項、首項「最新正式版（v6.1.1）」、`v6.1.0` 唔存在（與現實一致）。
- pytest **201 passed ＋ 1 skipped**（+`test_idf_version.py` 13 支）。


### 7.104 2026-11-18（開機自動補環境；S／C／P 多晶片安裝）

**① 需求**

「開機時幫我檢查，有問題就順便裝」＋「會裝主流型號：S 系列、C 系列、P 系列」。

**② 自動補齊政策（`env.auto_install`）**

| 模式 | 行為 |
|---|---|
| `off` | 只檢查／只報告 |
| **`safe`（預設）** | 自動補 **deps／esptool**；**唔會**自動裝 1–2 GB 的 IDF |
| `all` | 連 **IDF** 都自動裝（背景 thread，唔阻塞開機） |

- 為什麼預設唔係 `all`：IDF 1–2 GB／10–30 分鐘，開機偷偷跑會令人以為「卡住」。
  只缺 IDF 時會明確講「唔影響燒錄」，唔會嚇人。
- **失敗冷卻 6 小時**（`.env-auto.json`，gitignore）：唔會每次開機都重試失敗項。
- 背景執行：`env.auto_plan()` 決策 → `env.INSTALLER.start()` → 逐項等完成 →
  `env.auto_mark()` 記結果。UI「環境」頁可即時睇同一份日誌。

**③ 多晶片：S／C／P**

- `env.KNOWN_TARGETS`：esp32／s2／s3／c2／c3／c6／h2／p4（8 款主流）。
- `env.DEFAULT_TARGETS = s3／c3／c6／p4`（對應本 repo 實際有板子的三條主線）。
- `env.TARGET_PRESETS`：`scp_mainstream`（s3/c3/c6/p4）／`s_only`／`c_only`／`p_only`／`all`。
- `env.normalize_targets()`：接受 preset 名／逗號字串／陣列；驗證晶片名、去重、
  `all` 只可單獨用；不認識會列出可用值。
- API `POST /api/env/install` 的 `target` 三種形式都收（UI 傳逗號、AI 可傳陣列/preset）。
- UI：8 個勾選 chip ＋「S＋C＋P 主流／全選／清空」＋即時提示（`4 個：s3／c3／c6／p4`）。

**④ 驗證**

- `auto_plan` 三種模式（本機實測：deps/esptool 齊 → `off`/`safe` 都唔裝；
  `all` 只排 IDF）。失敗冷卻、標記讀寫、離線不崩 都有測試。
- `normalize_targets`：`scp_mainstream` → `esp32s3,esp32c3,esp32c6,esp32p4`；
  `esp32x9` → 報錯並列出可用值；`all,esp32s3` → 報錯；重複去重。
- 實機命令：`install.ps1 esp32s3,esp32c3,esp32c6,esp32p4`。
- 開機日誌（safe + 只缺 IDF）：
  `只缺 ESP-IDF（唔影響燒錄）；safe 模式唔會自動裝 1–2 GB。要開機自動裝：設 env.auto_install="all"`。
- 順手修：`settings.write_default()` 產生的 JSON 之前因為註解內有未轉義 `"` 而是壞 JSON
  （`test_write_default…` 抓到），已改成不含雙引號的寫法。
- **pytest 220 passed ＋ 1 skipped**（+`test_env_targets.py` 19 支）。


### 7.105 2026-11-18（更正：esp32s31 是真的；晶片清單改為「以 IDF 為準」）

**① 我的錯**

上一輪把 `esp32s31` 當成手誤而拒絕，令開機自動安裝失敗：

```
[esp_webmaster] 自動補 idf 出錯：唔認識嘅晶片：esp32s31；可用：esp32, esp32s2, esp32s3, …
```

查證：**IDF v6.1.1 的 `components/soc/esp32s31` 確實存在**
（同批仲有 `esp32c5`／`esp32c61`／`esp32h4`／`esp32h21`）。所以硬編碼清單＋拒絕未知
是錯的設計。

**② 改為「以 IDF 為準」的三層清單**

| 順序 | 來源 | 說明 |
|---|---|---|
| 1 | 已安裝 IDF 的 `components/soc/esp32*` | 最快最準，不用 subprocess |
| 2 | GitHub API `components/soc` | 未安裝時用，快取 1 小時 |
| 3 | 內建清單 | 離線 fallback（已補 s31／c5／c61／h4／h21） |

- `targets_known()` 回 (清單, 來源)；`report()` 多回 `targets.live`／`source`。
- **UI chip 動態產生**（實測 13 款），新晶片自動出現，前端不用改。
- 預設勾選：UI 上次選擇 → 設定檔 `env.idf_targets` → 內建預設（s3/c3/c6/p4）。
- 嚴格模式（API）只拒絕**明顯打錯**的名字並列出可用值；
  **寬鬆模式（設定檔／開機自動安裝）保留未知名字並警告**，交 IDF 判斷。

**③ 安裝位置：自動揀可寫的地方**

實測本環境（沙箱）venv python **唔可以寫** `C:\Users\<user>\esp`
（PowerShell 可以、venv python 唔可以 → `git clone` 直接 `Permission denied`, rc=128）。

- 候選：`ESPWM_IDF_DIR`／`IDF_INSTALL_DIR` → `~/esp` → `%LOCALAPPDATA%\esp` →
  `~/.espressif` → `%TEMP%/esp`；每個都**實際試寫**才算可用。
- 全部唔可寫 → **唔會**白白跑 1–2 GB，開機直接講：
  「所有預設位置都唔可寫…請喺 settings.json 設 env.idf_dir」。
- 環境類失敗（權限／缺 git）**不記 6 小時冷卻**（`Installer.env_error`），修好重開即再試。

**④ 順手修的兩個真 bug**

- `settings.DEFAULTS` 之前**冇 `env` 段**（只加在 `settings.json`）→ 若用戶的設定檔缺
  `env`，`conf["env"]` 會 KeyError。已補。
- `DEFAULTS` 的 `auto_install` 之前係 `safe`，同用戶期望（開機就裝）不符 → 改 **`all`**。

**⑤ 驗證**

- `GET /api/env` → `targets.live` 13 款（含 `esp32s31`）、`source=GitHub esp-idf`、
  `configured=[esp32s3,esp32s31,esp32c3,esp32c6,esp32p4]`、`auto.mode=all`。
- UI：13 個 chip、S31 **已勾選**、來源與模式顯示「開機自動裝（含 IDF）」。
- 開機日誌（本沙箱冇可寫位置）：清楚列出候選並指示設 `env.idf_dir`。
- `git ls-remote` 確認 `v6.1.1` tag 存在、`git clone --depth 1` 1.5 秒可連（network OK）。
- **pytest 231 passed ＋ 1 skipped**（+`test_idf_new_chips.py` 11 支）。


### 7.106 2026-11-18（版本新鮮度；自動安裝「為何冇做」看得到；UI 一鍵設 idf_dir）

**① 用戶反映：esptool 冇幫我更新；ESP-IDF 冇幫我安裝**

查證：

- venv 的 esptool = **5.6.0**，PyPI 最新亦係 **5.6.0** → **已經係最新**。
  但 UI 只顯示「OK v5.6.0」，冇講「已是最新」，所以睇落好似冇做嘢。
- ESP-IDF：`auto_install=all`、`auto_plan` 有排 idf，但**被 blocked**——
  因為對 server 這個 python 而言，**4 個候選位置全部唔可寫**
  （`~/esp`、`%LOCALAPPDATA%\esp`、`~/.espressif`、`%TEMP%\esp` 全部 `x`）。
  之前只喺 console 印一句，UI 完全睇唔到 → 用戶只會見到「缺」而不知原因。

**② 版本新鮮度（PyPI，快取 6 小時）**

- `env.pypi_latest()`／`installed_version()`／`updates()`：esptool／fastapi／uvicorn／pyserial。
- 顯示 `已是最新` / `5.3.1 → 5.6.0（可更新）` / `未知（離線？）`。
- `install_command("esptool")` 改為 `pip install --upgrade esptool`。
- `auto_plan`：esptool 有新版本也會排自動更新（safe／all）。

**③ 自動安裝狀態上 UI**

- `/api/env` 新增 `auto.plan`（按模式會做咩，含 `blocked`＋`hint`）與
  `auto.last`（上次結果），並在 `tools[]` 加 `installed/latest/outdated/updateStatus`。
- UI 新卡「開機自動安裝」：模式 chip、今次會做咩、上次結果、套件版本。
- 工具表每行加動作按鈕：缺的→「安裝」、可更新的→「更新」，一按帶到安裝卡並預選。

**④ 一鍵解決「冇可寫位置」**

- `env.writable_candidates()`：逐個候選**實測**寫入，回 `[{path, writable}]`。
- UI「用可寫位置」→ 填第一個真正可寫（冇就明講要手動填）。
- 新 API `POST /api/env/config`：把 `idf_dir`／`idf_version`／`idf_targets`
  寫入 **`settings.local.json`**（唔會改團隊的 `settings.json`），先用 schema 驗證。
- UI「儲存到本機設定」→ 一按即寫，重開生效。

**⑤ 驗證**

- `/api/env`：`updates` 四個套件全部「已是最新」；`auto.plan=[{what:idf, blocked:true, hint:…}]`；
  `installDirCandidates` 四個全部 `writable:false`（本環境實況）。
- UI：卡顯示「❌ 唔可以自動補 idf…」＋完整 hint；ESP-IDF 行有「安裝」；
  esptool 行顯示「已是最新」；按「用可寫位置」會提示「冇一個候選可寫」。
- **pytest 237 passed ＋ 1 skipped**（+`test_env_config_api.py` 6 支）。

**⑥ 給用戶的結論**

- esptool 唔需要更新（已 5.6.0 = 最新）。
- IDF 未裝係**權限**：呢部機由本工具（受沙箱限制）開的 server 寫唔到任何候選位置。
  由 Explorer 雙擊 `web_tools\WebMaster.bat` 開的 server 通常可以；
  若仍然唔得，用 UI「用可寫位置」／填一個可寫路徑再「儲存到本機設定」。


### 7.107 2026-11-18（真的裝到了：repo 內兜底 + IDF_TOOLS_PATH；沙箱寫入限制的說明）

**① 用戶回報**

按「開始安裝」後仍然失敗：

```
$ git clone ... C:\Users\bl24847\esp\esp-idf
fatal: could not create work tree dir '...': Permission denied
```

**② 診斷（唔係 ACL 壞）**

- `icacls C:\Users\bl24847\esp` 顯示 `TVB-OA\BL24847:(OI)(CI)(F)` 正常，**冇 deny ACE**。
- 用 server 的 venv python 實測：家目錄、`%LOCALAPPDATA%`、`~/.espressif`、`%TEMP%`
  **全部 PermissionError**；但 **workspace 內可以寫**。
- 結論：係 **DSH 沙箱對「workspace 以外寫入」的預期限制**（`diagnose-windows-sandbox-acl`
  技能明確講：write outside workspace 屬 expected denial，唔應該改 ACL）。
  我啟動的 server 係沙箱的子進程，所以寫唔到 `~/esp`；用戶由 Explorer 自己開的 server 唔受限。

**③ 修正：加一個「一定寫得入」的候選＋把工具鏈也搬過去**

- 候選加入 **`<repo>/.idf/esp-idf`**（workspace 內；已加 `/.idf/` 到 `.gitignore`）。
  `writable_candidates()` 實測後選中它 → `auto_plan` 不再是 `blocked`。
- **`IDF_TOOLS_PATH=<idf_dir>/../tools`**：`install.ps1` → `idf_tools.py` 默認把工具鏈
  裝到 `~/.espressif`（同樣被擋），所以安裝時用 `extra_env` 指去 `<repo>/.idf/tools`。
- 安裝完成訊息會印出帶 `IDF_TOOLS_PATH` 的 export 指令（PowerShell／bash）。

**④ 實測**

- 重開後 `auto.plan` = `idf`（唔再 blocked），自動安裝即刻開始：
  `git clone --recursive --depth 1 --branch v6.1.1 … → .idf/esp-idf`
  進行中（已 267 MB／21,058 檔案；之後會跑 `install.ps1` 下載工具鏈）。
- `git clone` 前的 `warning: refs/tags/v6.1.1 … is not a commit!` 係 annotated tag
  ＋ `--depth 1` 的正常提示，之後會 `Note: switching to '<sha>'`，唔影響。
- pytest 仍 **237 passed ＋ 1 skipped**。


### 7.108 2026-11-18（ESP-IDF 裝好並驗證：v6.1.1，五種能力全綠）

**① 真正的失敗原因（第二層）**

第一輪失敗係 `git clone` 寫唔到家目錄（沙箱限制）。改用 repo 內 `<repo>/.idf` 之後，
clone 同**工具鏈（6.1 GB）都成功**，但最後一步 `install-python-env` 失敗：

```
WARNING: Building wheel for esptool failed: [WinError 5] 存取被拒。:
         'c:\users\bl24847\appdata\local\pip\cache\wheels\f2'
```

→ **pip 的 wheel 快取仍喺家目錄**。修法：安裝時一併指定
`PIP_CACHE_DIR=<tools>/pip-cache`、`TMP`／`TEMP=<tools>/tmp`。
（`IDF_TOOLS_PATH` 之前已指去 `<idf_dir>/../tools`；唔指就寫 `~/.espressif`。）

**② 續跑就成功**

`install.ps1` 係 idempotent：已 clone 會跳過、已裝工具鏈會 `Skipping … (already installed)`，
只重做 python env。結果 **rc=0**。

**③ 偵測與可用性（兩個真相）**

- IDF 裝喺非慣例位置（`<repo>/.idf/esp-idf`），所以 `_check_idf()` 要把
  `default_idf_dir()` 也列入候選；工具鏈偵測要加 `IDF_TOOLS_PATH` 同 `<idf_dir>/../tools`。
- `idf_toolchain` 仍是 `warn`（已安裝但未 export）。**`build_firmware` 改成
  「ok 或 warn」都算可用**（只要建置前 export／用 `idf_env()`），否則永遠紅。
- `_check_idf()` 改為**真跑 `idf.py --version`**（帶 UTF-8 環境），得到 `v6.1.1`。

**④ `export.ps1` 唔可靠（非互動環境）**

會用 `psutil` 偵測父 shell → `psutil.NoSuchProcess` → `Activation script failed`。
所以新增 `env.idf_env()`：自己砌 `IDF_PATH`／`IDF_TOOLS_PATH`／`IDF_PYTHON_ENV_PATH`／
`PATH`（python env Scripts＋各工具鏈 bin），檢查與建置都唔需要 export。
另外 `export.ps1` 需要 `-ExecutionPolicy Bypass`，提示已更正。

**⑤ `make.py` 識搵新位置**

`tools/ncbuild/env.py::idf_path_for()` 加 `ESPWM_IDF_DIR`、WebMaster 設定
（`settings.local.json` → `settings.json` 的 `env.idf_dir`）、`<repo>/.idf/esp-idf`。
實測 `idf_path_for("p4")` 回 `<repo>/.idf/esp-idf`。

**⑥ 結果**

```
ready = {run_server:true, flash_nc4_ota:true, flash_esptool:true,
         flash_browser:true, build_firmware:true}
idf = ok  v6.1.1        auto.plan = []（冇嘢要再裝）
```
體積：`.idf` 約 **6.1 GB**（5 個 target 的工具鏈）。UI 顯示「上次自動安裝 idf：成功」。
pytest **237 passed ＋ 1 skipped**。


### 7.109 2026-11-18（Windows 原生 vs WSL 的實測對照；順手令建置真的可用）

**① 為什麼要量**

用戶問「Windows 版同 WSL 係唔係效率差好多」。唔用印象答，直接量。

**② 量測結果（同一台機：Intel Core Ultra 7 265，20 核，NVMe，WSL2 Ubuntu）**

| 項目 | Windows 原生 | WSL2（ext4） | WSL2（/mnt/c） |
|---|---|---|---|
| 300 × `git --version`（**進程建立**） | **14,980 ms**（≈50 ms/次） | **254 ms**（≈0.85 ms/次） | — |
| 300 個小檔 建＋刪（**I/O**） | **180 ms** | **196 ms** | **1,583 ms** |
| ESP-IDF hello_world（esp32s3）清建置 | **27.7 s**（`set-target` 另計 19.1 s） | 未裝（需另裝 ~7 GB） | — |

**結論**：

- **進程建立**係最大結構差異：Windows **慢約 59 倍**（50 ms vs 0.85 ms）。
  Ninja 建置每個編譯單元都要 spawn，所以專案越大差距越明顯；
  但 hello_world 實測只係 27.7 s——**唔係「慢好多」**，係「慢幾成到一倍」。
- **小檔 I/O**：Windows 原生（180 ms）同 WSL ext4（196 ms）**差不多**；
  但 WSL 寫 `/mnt/c`（Windows 磁碟，經 9p）慢 **8 倍**。
  → 所以「WSL 快」只在**原始碼放喺 ext4 內**成立；放喺 `C:` 再用 WSL build 係最差組合。
- WSL 燒錄要 `usbipd-win` 轉發 COM 埠，額外一層脆弱點；本工具（COM＋UI）本身係 Windows。

**建議**：留喺 Windows 原生（已裝好、27.7 s 可接受）。若日後專案大到建置時間痛，
把原始碼搬入 WSL ext4 再 build（rsync 同步），唔好喺 `/mnt/c` 上面 build。

**③ 順手修好兩個「建置其實跑唔到」的問題（之前只驗到 `--version`）**

1. `ESP_IDF_VERSION` 冇設 → 新版 component manager 會
   `Version.coerce(None)` → TypeError，連 `set-target` 都失敗。
   `idf_env()` 已由 `version.txt`／`git describe` 補上（實測 6.1.1）。
2. gcc 中間檔寫 `%TEMP%`（受限環境寫唔到）→ CMake compiler check 報
   `<gcc> - broken`。`idf_env()` 已把 `TMP`／`TEMP` 指去 `<tools>/tmp`。

修完之後：`idf.py set-target esp32s3` rc=0（19.1 s）、`idf.py build` rc=0（27.7 s），
產出 `hello_world.bin` 同可直接用的 `flash_args`。**建置能力由「偵測 OK」升級為「真的建到」。**
pytest 仍 **237 passed ＋ 1 skipped**。


### 7.110 2026-11-18（I80 燈驅動真的跑得起了：pixel 後端 11 個 bug＋LED Textkit 6×20）

**背景**：`688c0bd feat(pixel)` 把 rgbmatrix 改寫成「環＋編碼器＋多後端」，
但**從來沒有 build 過**（commit 之後立刻是 webmaster 重構）。一 build 就连环爆：

- `main.c`：`nc_pixel.h` 的 include 在 `#ifdef NC_ENABLE_TESTS` 內，但 `nc_pixel_task()`
  在測試區之外呼叫 → release 全部編不過；`pixel` 亦唔在 main 的 PRIV_REQUIRES。
- `nc_pixel_task.c`：`s_nplan` 先用後宣告；`.chain` 欄位不存在；
  `CONFIG_NETCORE_PIXEL_I80_PINS` 係字串，直接塞入 `int[]` 初始化 → 編不過。
- `nc_pixel_backend_i80.c`：`d->codec[ln]`（codec 只是一個指標）→ 編不過。
- 後端緩衝按 `NC_PX_MAX_LEDS` 靜態配置：i80 1 MB＋direct 393 KB＋spi 66 KB，
  S3（無 PSRAM）連 link 都過不了。

修完編譯之後，真正跑起來又暴露 6 個**靜默**問題（全部已修，詳見
[pixel-renderer.md](../03_notes/pixel-renderer.md) §3／§6）：

| 問題 | 現象 |
|---|---|
| i80／spi 建好後端但沒有 `nc_px_backend_register()` | `0xF061` 只見 `mock` lane，`frames=0` |
| i80／spi 的 `d->q` 從來沒有被設定 | acquire 永遠 false（`starved` 一直加） |
| 生產者綁死環的第 0 格 | 第二幀之後寫舊格、commit 新格 → 畫面黑／跳格 |
| `nc_px_json()` 把 `"prd"` 塞在 `"lanes":[` 之後 | 回覆不是合法 JSON |
| 渲染器 fps 寫死 60（Kconfig 冇作用） | 文件說 450／實際 60 |
| I80 完成回呼「掃第一個未完成的槽」 | 槽回收重排後認錯格 → 提早還格（torn） |
| GPIO3 被當保留腳 | LED Textkit（GPIO1–5）起不到 I80（只准 GPIO3 例外） |

**硬體**：ESP32-S3-SuperMini ＋ **LED Textkit：6 條 WS2812 燈鏈、每條 20 顆**
（D0..D5 = GPIO1..GPIO6；D6/D7 = GPIO7/8、WR = 9、DC = 10 是 I80 必需的 dummy）。

**專案層（新）**：`ports/project/S3/ESP32-S3-SuperMini-LED-Textkit/`
（硬體仍然係 `S3/ESP32-S3-SuperMini`；project 只帶一份**只覆寫外接裝置**的
`sdkconfig.defaults`）。`firmware/CMakeLists.txt` 的 `SDKCONFIG_DEFAULTS` 次序變成
`firmware → hardware → project`；`tools/board.py check` 會擋 project 寫
flash／PSRAM／CPU／console／分區表／target 這類硬體事實。

**上板（測試映像 0x145dc0／1.33 MB、15% free；6 lan e × 20 顆）**：

```json
{"producer":{"ready":1,"fps_x10":600,"px":20},
 "render":{"started":1,"fps":300,"frames":834,"fresh":834,"fail":0,
           "enc_us":814,"tx_us":7,"frame_us":2058,
           "lanes":[{"be":"i80","lanes":6,"px":20,"seq":835,"fill":0},
                    {"be":"mock","lanes":1,"px":20,"seq":0,"fill":0}]}}
```

- `0xF061`：i80 lane 出現、`fill=0`（有被取走）、`seq` 持續增加、`fail=0`；
  生產者 60 fps；6 條 lane × 20 顆一次新格編碼 **814 µs**。
- `0xF060`：`zone1`／`solid`／`gain`／`demo off` 都生效；`0xF061` 兩份 JSON 合法。
- **肉眼驗證**：6 條燈鏈全部亮、每條 20 顆都有光（solid 30,30,30、gain 120）。
- 內存：I80 3 槽 × 1,640 B ＋ lane 暫存 1,640 B 全部 internal。
- release 映像（無 tests／無 0xF060 命令）：**0x11dbc0（1.16 MB，分區剩 26%）**。
- host：`tools/hosttest/pixel_test` **339 passed**（已加入 `run_all.sh`）。
- 燒錄注意：USB-Serial-JTAG 有一次卡在 download mode（`esptool` sync 失敗、
  TX path down）；**拔插 USB 就恢復**。之後用 `--before=usb-reset` 直燒 app 最穩。


### 7.111 2026-11-18（分層：pixel 拆出 `sys` → `sw`／`tasks`／`driver`）

**問題**：`components/sys/pixel` 一個 component 同時裝了環、編碼器、效果、
I80／SPI 硬體與任務生命週期 —— 驅動碼在 `sys/`、任務與硬體混在一起。
分層規則（[component-layout](../03_notes/component-layout.md) §1、
[driver-layer](../03_notes/driver-layer.md)）要求「driver 唔知任務；任務唔摸匯流排」。

**新佈局**：

| 層 | 路徑 | 內容 | 依賴 |
|---|---|---|---|
| `sw` | `components/sw/pixel/` | 環（`nc_pixel_q.c`）、編碼器（`nc_pixel_encode.c`）、內建效果（`nc_pixel_producer.c`） | 只有 esp_timer／log |
| `tasks` | `components/tasks/pixel_task/` | `nc_pixel_task.c`＋後端轉接（i80／spi／direct／mock） | task、mem、hw、core、log、pixel |
| `driver` | `components/driver/drv_i80/` | I80 bus／PCLK／DMA 槽／完成回呼；`nc_i80_drv_install/submit/slot_done` | esp_lcd、heap、log（**唔靠 nc_hw**） |
| `driver` | `components/driver/drv_spi_led/` | SPI 時脈式燈（WS2801／APA102） | esp_driver_spi、heap |

**邊界**：

- 腳位 claim／保留腳政策留在 `tasks/pixel_task`（`nc_hw` 屬 sys），driver 只驗數值範圍；
- driver 擁有 DMA 緩衝（`slot_buf(i)`），task 只填資料、submit、問 `slot_done`；
- `nc_pixel_backend_t.ring` 由 `bind_lanes()` 設定；driver 完全唔知「環」。

**驗證**：

- host：`pixel_test` **339 passed**（路徑已改為 `sw/pixel`＋`tasks/pixel_task`；
  `run.sh`／`run.bat` 同步）。
- 建置：Textkit tests 映像 **0x146f10**（1.33 MB，含 0xF062）、release **0x11e470**（1.17 MB），零 pixel 相關 warning；
  component 清單見到 `pixel`（sw）、`pixel_task`（tasks）、`drv_i80`、`drv_spi_led`。
- 上板（分層後重燒）：`0xF061` → `be=i80`、`lanes=6`、`px=20`、`fill=1`、
  `fail=0`、60 fps、`enc_us≈847`；6 條鏈 × 20 顆照常亮。
- `tools/hosttest/run_all.sh` 已加入 `pixel_test`。
- **2026-11-18 晚再拆任務**：效果與渲染唔止分 loop，係分**兩個任務**（將來 LCD／LED
  共用同一個 render 任務）：
  - `render`（`tasks/render_task/`）：`render` loop，300 fps，4,096 B／prio 6；
    宣告環、建後端、只做「環 → 編碼 → 硬件」；
  - `pixel`（`tasks/pixel_task/`）：`prd` loop，60 fps，3,072 B／prio 5；
    只做效果／Map → 環；環由 render 建立，pixel 按名（含 `prd`）找回；
  - `sw/pixel` 保持純計算（環、編碼、效果函數），亦負責環註冊表。
  上板：`status tasks` 見 `render@c1`、`prd@c1` 兩條 running；`0xF061` 生產者 60.0 fps、
  `be=i80`、`lanes=6`、`px=20`、`fail=0`、`enc_us≈842–958`。
- **節奏分權（2026-11-18 晚最終）**：
  - `pixel` 任務**不控 FPS**：環有空間就瘋狂填，填滿就每 1 ms 監控一次等 renderer 還格
    （實測 ~100 格／秒、環長期 3 格全滿；生產者 JSON `fps=0` 表示自由填環）；
  - `render` 任務由 **`system.json` 的 `frame_interval_ms`** 控制（預設 20 ms = 50 fps），
    `CONFIG_NETCORE_PIXEL_FPS` 只在拿不到設定時後備；
  - render loop 用 **esp_timer 週期信號量**（唔靠 1 ms tick、唔 busy-wait），
    所以 20 ms → **50.0 fps（late=0）**；
  - 上板：render `frames` 每秒 +50、環 `fill` 保持 1–3（常滿）；生產者自由填環
    （~100 格／秒，多數格內容相同）；`fail=0`、`enc_us≈716–1052`。
- **抖動預設關**（實驗功能）：`CONFIG_NETCORE_PIXEL_DITHER=0`、`DITHER_BITS=8`、
  producer demo 預設關；要試就 `0xF060 op=2`／`op=8` 或改 Kconfig。
- **舊設備要重 seed config**：`tasks.json` 多咗 `render` 條目，舊的 data 分區只有
  `pixel` → `render` 被補成 (0,0)（on_start 有跑、loop 唔開）。用
  `tools/nc4_file.py set '{"System":{"fs_format":1}}' 1` ＋ reboot 重建 FAT。
- 交叉建置：S3-Matrix tests（1 lane／64 顆）通過；S3-Mini-Nano release（pixel 未開，
  走 `#else` stub）零 warning；C3 release（`SOC_LCD_I80_SUPPORTED=0`，driver stub）通過。


### 7.112 2026-11-18（極限測試：16 × 600 × 50 FPS 在 S3 做唔到）

新增測試指令 **`0xF062 PXBENCH`**（測試映像；payload `[lanes][px lo][px hi][frames]`），
用同一份 codec 量「逐 lane 編碼＋多 lane OR 合成」的每幀成本，payload 用變動 pattern
避開「同上一顆就抄」的快取，scratch／輸出放 PSRAM（真實 backend 要 internal，數字保守）。
S3 @240 MHz、Textkit 映像實測：

| 配置 | µs／幀 | 上限 fps | 50 fps |
|---|---:|---:|---|
| **16 × 600** | **143,166** | **6.9** | ❌（差 7.2×） |
| 8 × 600 | 72,053 | 13.8 | ❌ |
| 16 × 300 | 55,076 | 18.1 | ❌ |
| 6 × 600 | 54,153 | 18.4 | ❌ |
| 8 × 256 | 20,140 | 49.6 | ❌（臨界） |
| 8 × 200 | 11,909 | 83.9 | ✅ |
| 6 × 256 | 15,099 | 66.2 | ✅ |
| 6 × 20（現況） | 998 | 1002 | ✅ |

**三個獨立瓶頸**：

1. S3 只有一個 I80／LCD_CAM（8 條資料線）→ 16 lane 需要兩個控制器（兩顆 MCU）或
   16-bit I80（P4）；
2. 8 lane × 600 px 一幀 = 43,400 B，3 個 DMA 槽 = 130 KB **internal**；S3 開機只剩
   ~20 KB → 連 8×600 都起不到 backend；
3. CPU：143 ms／幀 vs 20 ms → 差 7.2 倍。

**可行方向**（未實作）：P4 ＋ 16-bit I80／兩條 bus；兩核各編 8 lane；顏色 pattern
快取（文字通常幾種顏色，逐像素 memcpy＋OR）；或兩塊 S3 各 8 lane 同步。
測試指令留在測試映像：`python3 tools/nc4.py --port $P raw 0xF062 10580205`。


### 7.113 2026-11-18（I80 16-bit 支援；「20 KB」係測試映像，release 有 172 KB）

**16-bit I80**（用戶指出 8/16-bit 並行輸出應該同時間）：驅動已支援
`CONFIG_NETCORE_PIXEL_I80_BUS_WIDTH=8|16`；16-bit 用 18 個腳位（D0..D15、WR、DC），
一個 PCLK 出兩個 byte（lane0–7 低位元組、lane8–15 高位元組），所以 **16 lane 的
DMA 傳輸時間同 8 lane 一樣**。S3 實測（6 lane 接同一塊 Textkit、其餘 dummy）：
I80 起得來、50 fps、`enc_us≈825`、`fail=0` → S3 硬件支援 16-bit i80。
Textkit 專案仍用 8-bit（6 lane），16-bit 係 driver 能力。

**「20 KB」之謎**：係測試映像，唔係 release：

| 映像 | h_int | h_dma |
|---|---:|---:|
| tests（NCM/WAMR＋bench＋test_action） | **20,551 B** | 12,763 B |
| release（NC_ENABLE_TESTS=OFF） | **172,663 B** | 164,875 B |

差 ~152 KB 主要係 NCM/WAMR 引擎、bench 任務與測試指令；正式映像冇呢啲。
用戶懷疑正確：之前用測試映像睇內存，低估了 release 的空間。

**但 16×600×50 仍然做唔到**：

- CPU：`0xF062` 量到 16×600 = **143 ms／幀（6.9 fps）**；16-bit 只加快傳輸，
  編碼仍然同 lane 數成正比；
- 記憶體：16-bit × 600 px 一幀 86,800 B，2 個 DMA 槽 173.6 KB > release
  DMA-capable 164.9 KB（差 ~9 KB）；1 槽＋scratch 放得落但冇 pipelining；
- 16-bit 已經解決「16 條一起出」的傳輸時間，剩低係 CPU 編碼同緩衝。

下一步（未做）：顏色 pattern 快取、兩核各編 8 lane、P4／雙 S3。


### 7.114 2026-11-18（編碼優化：波形 LUT＋direct-OR；16×600 由 6.9 → 18.6 fps）

對照舊 `mp_Net-Core/slave` 的原則（整數、固定數值域、bulk 掃 buffer、唔逐 pixel 呼叫）
重寫熱路徑：

- **波形 LUT**（256 × bit_cells×8 B，共用）：逐線材 byte 由 bit 迴圈變 memcpy；
- **8-bit／無抖動快路徑**：唔入 `dither_ch`；
- **`nc_px_codec_wave_frame_or()`**：每條 lane 直接 OR 入 I80 DMA 槽，
  **取消 43 KB lane scratch**（同時解決內部記憶體同一次讀寫）。

`0xF062`（測試映像、PSRAM 緩衝，保守值）：

| 配置 | 之前 | 之後 |
|---|---:|---:|
| 16 × 600 | 143 ms / 6.9 fps | **38.5 ms / 25.9 fps** |
| 8 × 600 | 72 ms / 13.8 fps | **19.2 ms / 52.0 fps** ✅ |
| 6 × 600 | 54 ms / 18.4 fps | **17.6 ms / 56.7 fps** ✅ |
| 16 × 300 | 55 ms / 18.1 fps | **18.9 ms / 52.9 fps** ✅ |
| 6 × 256 | 15 ms / 66 fps | **7.2 ms / 138 fps** |

上板 6×20：`enc_us` 由 ~825 降至 **514**、50 fps、`fail=0`。

**Packed bitstream＋8×8 轉置**（第三輪優化；16×600 拆分：pack 15.3 ms、merge 24.3 ms → 查表唔係瓶頸，merge／PSRAM 輸出寫入才係）：一條 lane 的波形壓成 bitstream
（每線材 byte 3 B），再 8 條 lane 一組合併；混合量由 691k 次 byte OR 降到
43k 次位元組，所以有上面嘅大躍進。I80 backend 已改用此路徑。

**結論**：**8×600 @ 50 fps ✅、16×300 @ 50 fps ✅、6×600 56.7 fps**（測試映像
PSRAM 數字，release internal 更快）。**16×600 @ 50 fps 仍然差**：packed 後 38.5 ms，
但 16-bit 一幀 86,800 B，2 個 DMA 槽 173.6 KB > release DMA-capable 164.9 KB
（差 8.7 KB）；單槽放得落但 encode 同 DMA 冇得重疊。下一步 P4／雙 S3／兩核各 8 lane。


### 7.115 2026-11-18（純 SRAM 量測：16×600 28.2 fps；瓶頸係 CPU 唔係記憶體）

`CONFIG_NETCORE_PXBENCH=y` 建 release 映像（無 NCM／測試任務），0xF062 的緩衝
全部 internal（回覆 `sram=1`、11/11）：

| 配置 | PSRAM | **純 SRAM** |
|---|---:|---:|
| 16 × 600 | 38.5 ms / 25.9 fps | **35.4 ms / 28.2 fps** |
| 8 × 600 | 19.2 ms / 52.0 | **17.8 ms / 56.2** ✅ |
| 16 × 300 | 18.9 ms / 52.9 | **17.7 ms / 56.4** ✅ |
| 6 × 600 | 17.6 ms / 56.7 | **16.1 ms / 62.0** ✅ |

**純 SRAM 只快 8–10%** → 剩低係 CPU（逐 pixel 映射＋合併），唔係 PSRAM 頻寬。
16×600 仍差 1.8×；下一步：專化 pack 熱路徑、bit-trick 8×8 轉置、兩核各 8 lane。
16-bit 雙緩衝 173.6 KB 仍然超 release DMA 164.9 KB（差 8.7 KB）。

另：今次全程用 **NC4 OTA**（無 esptool、無拔插），但 1.17 MB 用 187 s（6.1 KB/s），
比 CDC OTA 的 ~200 KB/s 慢很多，下一步要查 USJ/OTA chunk 節奏。


### 7.116 2026-11-19（OTA 6.2 KB/s 的真相：USJ 每次只讀 64 B ＋ 10 ms 輪詢）

用戶問「傳遞慢就傳少啲再解碼」。先量再改：

- **壓縮比**：app 1,174,064 B → zlib -9 **770,639 B（65.6%）**；即係就算做
  「壓縮→裝置解壓」，OTA 187 s 只會變 ~123 s（1.5×），而且要加解壓庫（IDF 冇內建）。
- **Pipelining 無用**：`tools/ota.py --window 4`（一次送 4 個 WRITE、再一次收 ACK）
  仍然 **186 s / 6.2 KB/s** → 唔係 ACK round-trip 問題。
- **真正原因**：`STATUS keys=net` 顯示 `max_read=64` —— USB USJ 一個包只 64 B；
  而 PULL decode loop 每讀完一次（FIFO 空）就 `ulTaskNotifyTake(..., 10 ms)`，
  即 **64 B / 10 ms ≈ 6.4 KB/s**，同實測完全吻合。1.17 MB 要 18,645 次讀。
- **已改（未上板驗證）**：`nc4_bus.c` 的 PULL 等待改成「20 ms 內有過資料 → 1 ms 再讀，
  否則 10 ms」；理論上 64 B/1 ms ≈ **64 KB/s（~10×）**，空閒時仍然 10 ms。
  這次 OTA 安裝失敗（BEGIN 後 WRITE 中斷），裝置已回到舊 release（app 44e0a599），
  改動只在源碼，未生效。

**結論**：先修 link 輪詢（10×），再考慮壓縮（1.5×）；壓縮的 decoder 成本／收益
暫時唔划算。像素傳輸方面本身已經係最少：主機只送 canonical RGBW（4 B/px），
裝置端再 pack／轉置。


### 7.117 2026-11-19（照 FastLED 做：pack/merge 35.4→14.33 ms；16×600 達 69.7 fps CPU）

參考 FastLED `channel_driver_lcd_clockless` + `bit_spread_lut.hpp`：

1. merge 改用 **nibble spread LUT（16×u32）＋u32 OR**（nibble 的 bit j → 第 j 個
   output byte），取代逐 unit 8 次 shift/OR；
2. pack 加 8-bit／無抖動專化：直接由 RGBW 按色序抄 3 個 LUT，唔經 `lane_px`；
3. `drv_i80` DMA 槽改 **PSRAM + MALLOC_CAP_DMA + 64 B 對齊 + esp_cache_msync(C2M)**
   （FastLED 同款；S3 `SOC_PSRAM_DMA_CAPABLE=1`），失敗才退 internal。

`0xF062`（release、純 SRAM、sram=1）：

| 配置 | 之前 | **現在** |
|---|---:|---:|
| 16×600 | 35.4 ms / 28.2 fps | **14.33 ms / 69.7 fps**（pack 7.07＋merge 7.08） |
| 8×600 | 17.8 ms / 56.2 | **7.24 ms / 138 fps** |
| 16×300 | 17.7 ms / 56.4 | **7.18 ms / 139 fps** |
| 6×600 | 16.1 ms / 62.0 | **5.88 ms / 170 fps** |

**16×600×50 的新算式**：CPU 14.33 ms；DMA 17.36 ms；兩個 PSRAM DMA 槽 overlap
→ frame = max(14.33, 17.36) = **17.36 ms（57.6 fps 上限）**，50 fps 已經過關；
DMA 傳輸成為新瓶頸。板上 app `c0787583`，6×20 正常；16 lane 實物未上板驗證。
下一步實驗清單（IRAM、lib8tion、dither、RMT、chunked DMA、ABL）見
[pixel-experiments.md](../03_notes/pixel-experiments.md)。


### 7.118 2026-11-19（結構歸位：取消 `components/dev`；測試就係名字 `test_*`）

用戶指出 `firmware/components/dev/` 唔應該存在：測試已經用**名字**分（`test_*`／
`_action`／`_tasks`）、用**路徑**分層（`components/action`、`components/tasks`、
`modules/`），`dev/` 係第三個（用途）座標 —— 同一個東西兩個位置。

| 之前 | 之後 |
|---|---|
| `components/dev/test_action/` | `components/action/test_action/` |
| `components/dev/test_bench_tasks/` | `components/tasks/test_bench_tasks/` |
| `components/dev/test_tcp_tasks/` | `components/tasks/test_tcp_tasks/` |
| `components/dev/`（整個目錄） | **刪除** |

**規則（只有兩個軸）**

- **路徑＝層**：`action/`＝指令表、`tasks/`＝任務（`sys/ bus/ driver/ sw/` 同前）。
- **名字＝種類**：`*_action`、`*_tasks`；**`test_` 開頭＝測試**。
- `NC_ENABLE_TESTS` 只係「加唔加入編譯」嘅開關，唔再兼任目錄分類。

**CMake**

- `firmware/CMakeLists.txt`：ON 時 `file(GLOB components/*/test_* CONFIGURE_DEPENDS)`
  自動收（只收有 `CMakeLists.txt` 的目錄）；OFF 時一個都唔加入。新增測試元件
  只要放對層、叫對名，唔使改 CMake。
- `firmware/main/CMakeLists.txt`：測試標頭的 include 路徑跟住搬。
- 仍然係「optional 組件放第二層」：`components/action`、`components/tasks` 本身
  冇 `CMakeLists.txt`，IDF 唔會自動收，所以 OFF 時佢哋真係唔存在（同 ncm 同理）。

**文件同步**：README、[commands.md](../01_protocol/commands.md) §1、
[execution-rules.md](../03_notes/execution-rules.md) §6、[test-register.md](test-register.md)
§3、[core-isolation.md](../03_notes/core-isolation.md)、[module-adoption.md](../03_notes/module-adoption.md)、
[testing.md](../02_guides/testing.md)。[test-register.md](test-register.md) 亦順手改正
`test_rgb_led_matrix`（2026-11-18 已由 pixel 生產者／渲染器取代）。

**驗證**（S3／`ESP32-S3-N16R8`、IDF 6.1.1、`idf.py reconfigure` 兩種旗標各建一個乾淨 build dir）

| `NC_ENABLE_TESTS` | build components | `test_*` 元件 |
|---|---:|---|
| ON | 175 | `test_action`、`test_bench_tasks`、`test_tcp_tasks`（＋`ncm`，因為 tests 會開 NCM） |
| OFF | 170 | **0 個** —— 三個都唔喺 build 圖，OFF 時真係「唔存在」 |

即係搬完之後 gate 冇漏、亦冇多收。`tools/id_check.py` 亦照跑（指令 ID 全部指得到
code ✓）。驗證用的 build dir／component cache 已清、ON 那次為 ncm 抓落的
`espressif__wasm-micro-runtime`（gitignore）已刪，維持原本的樹。

> 順帶一提：`firmware/main/CMakeLists.txt` 的 `_nc_test_reqs`（原本 append
> `ncm`／`test_bench_tasks`／`test_tcp_tasks`）**從來冇被用過**（冇進
> `PRIV_REQUIRES`），係死變數 —— 今次冇動它，要清就另開一次。


### 7.119 2026-11-19（刪掉效能測試任務：bench_a/b/c、tcp_sink/src；指令保留）

用戶：「`test_bench_tasks` 這些不太重要的任務其實可以搬去模組那邊，因為已經不用了、
棄用了，指令可以保留。」→ 拍板**直接刪除**，唔搬 `modules/`、唔留存檔（git 歷史已有）。

| 刪除 | 位置（上一版） | 為什麼 |
|---|---|---|
| `test_bench_tasks`（bench_a/b/c） | `components/tasks/test_bench_tasks/` | 註冊時預設 affinity `(0,0)`，**從來冇跑過**；native 基準改由 `0xF050 CPU_BURN` 等指令提供 |
| `test_tcp_tasks`（sink 5000/5003、src 5001/5002） | `components/tasks/test_tcp_tasks/` | 同 `components/bus/bus_net/nc_net_raw.c`（`rawbench`，:5000／:5001）重疊 |

**保留**：`components/action/test_action`（0xF0xx 55 條＋0xF050）—— 指令完全唔動。

**連帶改動**

- `main.c`：移除 `nc_bench.h`／`nc_test_tcp.h` include、`nc_test_tcp_start()` 呼叫、
  三條 `nc_task_register(nc_bench_task_*)`。`NC_ENABLE_TESTS` 區塊現只剩 ncm 註冊。
- `main/CMakeLists.txt`：移除兩個測試 include path；順手清掉 `_nc_test_reqs`
  （§7.118 提到的死變數）。
- `tools/bench/bench_all.py`：A 段（純 TCP）抽成 `section_a()` 並加 `--skip-raw`
  —— `:5002`／`:5003` 已經冇 listener，要用 rawbench（只有 :5000／:5001）。
- 文件：test-register、execution-rules §6、core-isolation（任務表與 L5 清單）、
  testing、disposition B7、execution-model、README、firmware/CMakeLists 註解。

**驗證**

- S3 `--tests` 全量 build 跑到 `nc_pixel_bench.c` 才停 —— **同今次改動無關**（見下面
  的既有問題）。`main.c` 與 `nc_test_action.c` 用同一份 `compile_commands.json` 的
  參數單獨編譯：**exit 0、0 error、0 warning**。
- `tools/id_check.py`：指令 ID 仍然全部指得到 code（模塊 35 → 33）。
- `bench_all.py` `py_compile` 通過。

> **順帶發現（既有問題，唔係今次改動造成）**：`components/sw/pixel/nc_pixel_bench.c`
> 無條件用 `CONFIG_NETCORE_PIXEL_FORMAT／PCLK_HZ／BIT_CELLS／T0H／T1H／ZONE_PX`，
> 但嗰幾個 Kconfig 只喺 `NETCORE_PIXEL_I80=y` 的板（現時只有 `S3/ESP32-S3-Matrix`
> 同 `S3/ESP32-S3-SuperMini-LED-Textkit` project）才會生成。其餘板（N16R8、
> Mini-Nano、SuperMini、P4、C3）一 build 就爆 —— 係 467af43（2026-11-19）把
> `nc_pixel_bench.c` 加進 pixel 組件 `SRCS` 時漏咗 guard。未修。


### 7.120 2026-11-19（上板重測編碼：真配置 19.44 ms，不是 14.33 ms）

之前 §7.117 的 14.33 ms 是 `sram=1`（11 個 bench 緩衝全在 internal）。這次用
SuperMini＋Textkit（project 預設 6 lane × 20 px、2.5 MHz、bit_cells=3；**實物接線
不是 6×20 —— 其中一條是 GPIO14 的 8×8 矩陣**）建 **tests 映像**
（`NC_ENABLE_TESTS=ON`，1,368,048 B），NC4 OTA 上板（218.5 s、6.1 KB/s），
用 `0xF062` 量同一塊板：

| lanes × px | `us_packed` | `us_pack` | `us_merge` | `sram` |
|---|---:|---:|---:|---:|
| 16 × 600 | **19,440–19,444 µs**（3 次） | 8,201 | 11,290 | **0（0/11）** |
| 8 × 600 | 10,162 | 4,254 | 5,999 | 0（0/11） |
| 6 × 600 | 9,109 | 3,021 | 5,995 | 0（0/11） |
| 16 × 300 | 8,881 | 3,716 | 5,504 | 0（0/11） |
| 6 × 20 | 234 | 97 | 135 | 0（6/11） |

**為何差 36%**：這塊板在真固件下 **internal 只剩 4,975 B**（`h_int`；ncm arena 在
PSRAM、WAMR／WiFi／任務已佔滿）。16×600 的工作集要 `2×43,400 + 8×5,400 + 2,400
≈ 132 KB` internal 才 `sram=1` —— 實際一個都配不到，全部落 PSRAM，所以
`us_merge` 由 7.08 → 11.29 ms（+60%）、`us_packed` 由 14.33 → **19.44 ms**。
舊的 release 固件 internal 也只有 ~64 KB（`h_int`），一樣做不到 `sram=1`。

**其他路徑（同一輪、16×600、PSRAM）**：`us_enc`（只編碼寫 scratch）49.2 ms、
`us_mix`（只 OR）74.8 ms、`us_direct`（direct-OR 全路徑）54.4 ms —— packed 在
PSRAM 下仍然是 direct-OR 的 **2.8×**，但已不是 internal 版的 3.8×。

**順帶更正**：§7.117 說「雙槽 173.6 KB > release DMA 164.9 KB 所以放不下」——
那是 *internal* DMA。`drv_i80` 的槽已經改 PSRAM（同一個 commit），這塊板
PSRAM 有 1.5 MB，3 槽 260 KB 完全放得下。**記憶體牆不成立**，真正的上限回到
CPU：`1/19.44 ms = 51.4 fps`（DMA 17.36 ms 由實測 `units=43,400 ÷ 2.5 MHz`
得出，仍比 CPU 低）。

**缺口**：真渲染任務在這塊板的 `tasks.json` 是 `enabled:0`（`render`／`pixel`
兩個 loop 都冇跑），所以 `0xF061` 的 `enc_us` 是 0。§7.117 的 514 µs（6×20）
要先把那兩個任務打開才量得到；本次只量到同尺寸的純編碼 234 µs（差 ~280 µs，
是 acquire／memset／submit 的固定開銷）。

**記憶體（同一塊板、tests 映像、開機後）**

| 項目 | 剩餘 |
|---|---:|
| internal SRAM（`h_int`） | **4,983 B** |
| DMA-capable（`h_dma`） | **3,343 B** |
| PSRAM（`h_ps`） | **1,514,152 B**（1.44 MiB／2 MiB） |
| 計劃期最大塊（`mem.plan.avail`） | int 31,744／psram 2,064,384 |

靜態佔用（map）：`.bss` 202,000 ＋ `.data` 47,799 ＋ `.iram0.text` 85,739 ＋
vectors 1,028 = **336,566 B（329 KB）**。最大幾塊 `.bss`：

| 大小 | 符號 | 誰 |
|---:|---|---|
| 17,664 | `s_res` | ncm（資源表） |
| 16,644 | `_cdcd_itf` | TinyUSB CDC |
| 16,410 | `s_parse_scratch` | nc4 parser |
| 11,656／6,400 | `s_mod_scan`／`s_mods` | ncm（模組掃描） |
| 9,120 | `s_slots` | 任務管理器 |
| 8,192×3＋4,104 | `s_bb_*`／`g_cnxMgr` | WiFi |
| 4,096×3 | `s_big$8`／`work$9`／`s_bench_pat` | test_action（只在 tests 映像） |

剩返嗰 5 KB 內部 heap 就是任務堆疊（HWM：ncm 7,588、TCP 5,200、UDP 5,136、
wifi 4,536、esp_timer 3,304…）＋ WiFi／lwIP 執行期緩衝。

**16×600 的記憶體需求**：3 個 DMA 槽 × 86,800 B = **260.4 KB PSRAM**（剩 1.44 MiB）
＋ packed scratch 43.2 KB → 放得下。**記憶體不是牆。**

**16×600 的 CPU（encode 19.44 實測 ＋ 其餘計算）**

| 項 | 值 | 依據 |
|---|---:|---|
| pack＋merge（PSRAM） | 19.44 ms | 實測 |
| memset 槽 86,800 B | 2.2–3.6 ms | quad PSRAM 80 MHz 上限 40 MB/s（2.17 ms）～實際 60–70% |
| `esp_cache_msync` 86,800 B | 0.1–0.2 ms | 估計 |
| **合計 CPU／幀** | **21.7–23.2 ms** | → **43–46 fps** |

DMA 仍然 17.36 ms（43,400 PCLK ÷ 2.5 MHz）→ 16×600 是 **CPU-bound**，
50 fps（20 ms）做不到。最直接的補法：**省掉 memset** —— 16-bit 時 group0
（lane 0–7）用 store、group1（lane 8–15）才 OR，整格唔需要先清零，
省 2.2–3.6 ms → 約 19.4–20 ms，剛好貼線。

> ⚠️ `CONFIG_NETCORE_PIXEL_I80_LANES` 是 `range 1 8`，所以 **真 backend 開不到
> 16 lane**（bench 不受此限）。要實測 16 lane 渲染，先要改 range 1..16。

### 7.121 2026-11-19（WiFi 預設改為不開：靜態 -54 KB、heap +128 KB；修 boot loop）

**改動**

- 4 塊 S3 板（SuperMini／Matrix／Mini-Nano／N16R8）的 `sdkconfig.defaults` 移除
  `CONFIG_NETCORE_WIFI=y` —— Kconfig 本身預設 `n`，係板子手寫開的。
- **開關放回 project 層**：要 WiFi 的 project 在自己的 `sdkconfig.defaults` 寫
  `CONFIG_NETCORE_WIFI=y`；`hardware/board.json` 的 `features.wifi` 只描述
  「晶片有沒有 radio」，不是開關。`tools/board.py --wifi` 不再寫 CONFIG；
  `ports/README.md` 同步（`_profiles/wifi.defaults` 已撤回）。
- **修 boot loop**：`nc_net_lines.c` 在 `CONFIG_NETCORE_WIFI=n` 時跳過 `iface=wifi`
  的線。之前照樣 bind socket，但 `esp_netif`／lwIP 係 `nc_wifi_init()` 初始化的 →
  `assert failed: tcpip_send_msg_wait_sem (Invalid mbox)` → 無限重啟
  （實測 12 秒 21 次）。修好之後開機正常。

**量測（SuperMini＋Textkit tests 映像）**

| | WiFi on | WiFi off |
|---|---:|---:|
| app image | 1,368,048 B | **841,440 B** |
| `.bss` | 202,000 | 182,752 |
| `.data` | 47,799 | 40,007 |
| IRAM | 85,739 | 58,599 |
| 靜態 SRAM | 336,566 | **282,386** |
| `h_int`（開機後） | 4,975 | **128,475–144,183** |
| `h_dma` | 3,335 | 120,687 |

`0xF062` 重測：16×600 **19,440 → 15,392 µs**（`sram=0` 但 9/11 塊 internal）；
16×300 **7,051 µs（11/11 internal，139 fps）**；8×600 7,657；6×20 210（11/11）。

**歸屬更正**：`s_bb_kf`／`s_bb_stream`／`s_bb_slot_mem`（8,192×3）係 **test_action**
的 byte-buffer 測試緩衝（8 個 1 KB slot ＋ 兩條 8 KB 流），唔係 WiFi。WiFi 係
`g_cnxMgr`（4,104）＋執行期緩衝（呢部分才是大頭，~100 KB internal）。

**新發現（未修）**

1. `0xF050` 重複註冊：`NC4_CMD_CPU_BURN`（nc_test_action.c:2489）同
   `NC4_CMD_TCP_SEND`（:4355）都用 0xF050 → 後者被丟棄（boot log 有 error）。
2. `0xF062` 16×600 第二次執行會觸發重置（第一次正常 15.39 ms；16×300／6×20 冇事）。
3. 兩次 OTA 槽內容一度不一致（bootloader 揀錯槽會見到舊的 assert）；已把兩個槽
   都刷成同一顆。

### 7.122 2026-11-19（渲染三招：store-first 免 memset、小幀槽回 internal、移除重複 msync）

**改動**

1. `nc_px_codec_pack_merge8_store()`：第一組 lane（0–7）用 **store 覆蓋**整格，
   之後的組才 OR → 每幀唔再 `memset` 整格（16×600 一幀 86,800 B，省 ~2–3.6 ms
   的 PSRAM 寫入）。`nc_pixel_backend_i80.c` 的 `encode()` 已改用它。
2. `drv_i80` 槽配置：**整組 ≤ 48 KB 先試 internal**（internal 唔經 data cache），
   大幀（16×600 一槽 86.8 KB）才落 PSRAM。之前一律 PSRAM，連 1,640 B 的小幀
   都要每幀 msync。
3. `nc_i80_drv_submit()` **移除自家的 `esp_cache_msync`** —— esp_lcd 的
   `panel_io_i80_tx_color()` 已經對 cache 管轄的緩衝做 C2M writeback，之前兩邊
   各做一次。

**實測（SuperMini＋Textkit、6 lane × 20 px、WiFi off、50 fps）**

| | 之前 | 之後 |
|---|---:|---:|
| `tx_us`（submit） | 74–76 µs | **9–13 µs** |
| `enc_us`（編碼） | 194–210 µs | 202–203 µs |
| `frame_us`／fps | 20,000 µs／50.0 | 20,000 µs／50.0 |
| `fail` | 0 | 0 |

映像 841,440 → **842,208 B**（`0xcd8e0`），分區仍剩 46%。

**備註**

- `pixel` 任務本來就係自由填（`fps=0`、`fps_x10=1000`、`render_us` 56 µs）；
  `render` 由 `system.json` 的 `frame_interval_ms` 控 50 fps —— 今次在實機確認
  兩者行為相符（`fill` 保持 2–3、`enc_us` 穩定）。
- `starved` 每秒 +51 是 **mock** lane（冇生產者）造成，不是 i80。
- 0xF061 的 `producer.frames` 與 0xF060 的 `frames`／`fps_x10` 對不上（前者 +2/s、
  後者 100 fps），計數命名要再清 —— 未修。
- 16×600 的**真渲染**仍未做：要先把 `CONFIG_NETCORE_PIXEL_I80_LANES` 由
  `range 1 8` 放寬到 16，並配 16-bit（18 個 dummy 腳）。

### 7.123 2026-11-19（16×600 極限實測：enc 18.4–20.1 ms、tx 1.16 ms、33 fps，然後 WDT 重啟）

**怎麼跑起來的**

- Kconfig 放寬：`NETCORE_PIXEL_I80_LANES` 由 `range 1 8` → `1 16`（8-bit 8、16-bit 16）。
- 新增 `-DNC_EXTRA_DEFAULTS=...`（`firmware/CMakeLists.txt`）：根 CMake 自己 set
  `SDKCONFIG_DEFAULTS`，之前命令列傳第四個 defaults 會被覆蓋 → 16×600 從來冇生效。
- 測試配置（`artifacts/16x600.defaults`，不改 ports）：LEDS=600、LANES=16、
  BUS_WIDTH=16、18 腳＝D1,2,4..18,21（避開 0/3/19/20/26–37/43/44/45/46）。
- 插槽仍有上限：DMA 3 槽、環 3 槽；16×600 一槽 86,800 B → 260.4 KB PSRAM。

**真機數字（SuperMini、16 lane × 600 px、16-bit、50 fps 目標）**

| 指標 | 值 |
|---|---:|
| `enc_us`（編碼） | **18,436–20,071 µs** |
| `tx_us`（提交＝esp_lcd 對 86,800 B 的 msync） | **1,157–1,187 µs** |
| `frame_us` | 37,853–39,581 µs（第 3 次量到 8–12 µs 是重啟後） |
| 實際幀率 | **~33–34 fps**（`render_frames` +33/34 每秒） |
| `fail` | 0 |

**穩定性：唔過關。** 跑幾秒之後會 **Task WDT panic 重啟**（每約 8 秒一次，
`up_s` 一直停在 8）。sdkconfig 證實：`CONFIG_ESP_TASK_WDT_TIMEOUT_S=5`、
`CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1=y`、`PANIC=y` —— render loop
（19.6–21.2 ms／20 ms 週期）幾乎 100% 佔住 core 1，IDLE1 餓死 → 5 秒後 panic。

**同 §7.122 的 6×20 比較**：`enc_us` 由 203 µs（120 px）變成 18.4–20.1 ms
（9,600 px）＝約 1.9–2.1 µs/px，線性；`tx_us` 由 9–13 µs 變 1.16 ms，
全部是 86.8 KB 的 PSRAM msync（≈75 MB/s 等效）。

**下一步（未做）**

1. `pixel`（生產者）釘 core 0、`render` 留 core 1 —— 效果計算 ~1.7 ms 就不再同
   編碼爭同一核，core 1 有機會回到 <20 ms。
2. chunked submit（每 4 KB msync＋DMA）把 1.16 ms 攤到 DMA 期間。
3. 若仍超支，把 `frame_interval_ms` 提到 25（40 fps）先求穩定，再逐項優化。

### 7.124 2026-11-19（WiFi on/off 緩衝前後對比；能力閘補上 ETH）

**方法**：同一個 project、同一份 config，只用 `-DNC_EXTRA_DEFAULTS` 加／不加
`CONFIG_NETCORE_WIFI=y`，各自 build → flash → 量。兩邊都係 tests 映像、6×20。

| | WiFi off | WiFi on | 差 |
|---|---:|---:|---:|
| app image | **842,128 B** | **1,368,608 B** | +526,480 |
| `.bss` | 182,752 | 202,000 | +19,248 |
| `.data` | 40,007 | 47,799 | +7,792 |
| IRAM | 58,599 | 85,739 | +27,140 |
| 靜態合計 | 281,358 | 335,538 | +54,180 |
| `h_int`（開機後） | **120,255** | **10,063** | **−110,192** |
| `h_dma` | 112,467 | 2,275 | −110,192 |
| `h_ps` | 1,560,920 | 1,560,848 | ≈0 |
| plan `int`／`psram` | 5,280／526,903 | 5,280／526,903 | 0 |

- **plan 完全一樣**：WiFi 不在 plan 裡（driver 自己 malloc），所以「宣告制」看不到它。
- 靜態 54 KB 之外，**runtime 再多 ~56 KB**（110,192 − 54,180）：`status rt` 多出
  `wifi`（HWM 4,508）、`tcpip`（2,832）、`sys_evt`（2,040）、`espnow_rx`（3,160）
  等任務與驅動緩衝。
- **更正（同日）**：這 110 KB 是 **tests 映像**的數字，其中只有 **54 KB 是「編進來」
  的靜態成本**，另外 ~56 KB 是 **測試 hook**（`nc_test_action_espnow_boot()`，main.c
  B08 之後）自動開 ESP-NOW 造成的 —— 唔係 `enable:0` 的代價。
  真正規則：`network.json` 的 `wifi.enable=0` → `nc_wifi_boot()` 在建 netif 之前就
  return（`nc_wifi.c:615-619`）→ **0 B runtime**。所以：
  - **編進來**（`CONFIG_NETCORE_WIFI=y`）＝ 靜態 54 KB ＋ flash 526 KB，無論開唔開。
  - **開啓**（`enable=1` 且有名單）＝ 才付 runtime heap ＋ 任務 stack。

**能力閘補齊**：`nc_net_lines.c` 之前只擋 `iface=wifi`（未編入時）。現在連
`iface=eth` 都檢查 `hardware.json` 的 `ETH.enable`：`0`（或冇 ETH 段）→ 跳過並
警告，不再照 bind（冇 lwIP 會 `assert: Invalid mbox`）。這是「先確保有能力、
再設定」在 network 層的落實。

### 7.125 2026-11-19（指令表＋任務都改成「自己現身」；`main.c` 冇清單）

- **Action**：`NC_ACTION_TABLE_DEF` 產生 constructor → `nc_action_add()`；`main.c`
  只叫 `nc_action_init_all()`。登記表 8 格起、滿了配大（**冇固定上限**）。
- **Task**：`NC_TASK_AUTO_REG(tag, &task)` 同樣在 constructor 登記；`main.c` 的 6 個
  `nc_task_register()` 全部刪除。次序改由 `(level, order)` 決定
  （nc4 10／net 10／hw_gpio 10／render 10／pixel 20／ncm 30 ），唔受 link 次序影響。
- **必要條件**：`file_action`／`ota_action`／`test_action`／`hw_gpio`／`render_task`／
  `pixel_task` 都要 `WHOLE_ARCHIVE` —— 冇 symbol 被 main 引用，linker 會整份丟掉
  （實測：漏加時映像少 7 KB、任務 0 個）。
- **踩到的 bug**：`app_main` 原本有 `nc_task_reset()`，在 constructor 之後把登記清空
  → 開機「0 個任務、0 條通道」。已移除並在現場留註解。
- **驗證**（S3 6×20 測試映像）：任務次序 nc4→net→hw_gpio→render→pixel→ncm、
  `cmds` 85（0xF0xx 58）、50 fps、`enc_us` 191、`h_int` 120,247。
- **方向**：`modules/` 之後放所有測試／模組化功能；build 工具在特定模式下把
  `modules/actions/` 當成 `firmware/components/action/`（tasks 同理），因為兩者都
  自行登記，所以「放進去就生效」；另一條路是編成 `.nct/.nce/.nca` 由 ncm 載入。

### 7.126 2026-11-19（Matrix 板事實修正、Matrix-LED-Textkit project、上板驗證）

- **板子定義修正**：`ports/hardware/S3/ESP32-S3-Matrix` 之前寫「無 PSRAM」，實際是
  **ESP32-S3FH4R2：4 MB flash ＋ 2 MB PSRAM（quad 80 MHz）**。
  `board.json` 的 `psram` 已補、`sdkconfig.defaults` 由 `CONFIG_SPIRAM=n` 改成
  `SPIRAM=y／QUAD／80M`；notes 補上 IMU（QMI8658，I2C SDA=11／SCL=12，來自 vendor demo）。
  來源：Waveshare 文件、CircuitPython 板頁、`ESP32-S3-Matrix-Demo`（WS_Matrix.h：GPIO14、64 顆）。
- **新 project**：`ports/project/S3/ESP32-S3-Matrix-LED-Textkit`（alias `matrix-textkit`），
  hardware = `S3/ESP32-S3-Matrix`，預置沿用 64 顆／50 fps／render+pixel core1。
- **上板驗證**（Matrix 映像 `1e23943d`，USB CDC COM24）：
  `0xF061` → `lanes=[{be:"i80",lanes:1,width:8,px:64}]`、`fps=50`、`enc_us=348`、
  `frame_us=19,985`、`h_int=102,119`、`h_ps=1,560,896`。1 lane 64 顆的 units
  ＝4,808 B（比 6×20 的 1,640 B 多），所以 enc 348 µs 是預期，不是回歸。
- **注意**：Matrix 映像 `console=none`、log 走 TinyUSB CDC ＋ MSC（VID 303A:4003），
  燒錄後 USJ 的 COM 會消失、出現新的 CDC COM。

### 7.127 2026-11-19（行為分類重新設計：三平面 CORE／USER／DATA；參考 mp_Net-Core/slave）

- **背景**：`firmware/` 冇正式位置放效果器；`sw/pixel/nc_pixel_producer.c` 一個檔做效果數學、
  抖動、demo／時間基準、參數面。文件只有零散規則，冇一份講「邊種行為放邊」。
- **參考 MP**：`mp_Net-Core/slave` 全部係 user space（`.py`＋JSON），所以只需要一個軸
  （角色）；佢有四個習慣值得照抄 —— **資料先於程式**（畫波寫 JSON，寫唔出才寫 py）、
  **框架／內容分離**（`lib/sw/effect_core.py` vs `pixel/effects/`）、**計算／播送分離**
  （`pixel_task` vs `render.py`）、**檔案系統就是註冊表**（`effects.json`／`map`／`modes`／
  `registry.json`）。
- **定案：角色 × 平面**。C 有編譯邊界，要多一個軸：
  **CORE**（`firmware/components/`，特權、開機必需）／**USER**（repo 根 `modules/`，載入、
  沙箱）／**DATA**（裝置 `/data/`，值與宣告）。**USER 只准 effect／task／action／ui 四個
  角色**；driver／bus／sys／sw／host 永遠唔准（佢哋碰硬件、記憶體、載入器）。
- **效果器**：一個角色、**三種交付**（DATA program／CORE C／USER `.nce`，同一 canonical
  frame 契約）、**四層資料**（effect／map／mode／playlist）。**框架**（契約、registry、
  program interpreter、波表）住 `sw/pixel`；**內容**住 `components/effects/<域>_effects/`；
  **mapping／modes／playlist** 住 `/data/pixel/`。
- **落地**：[behavior-taxonomy.md](../03_notes/behavior-taxonomy.md) 重寫（設計階段，
  §8 有 Q1–Q10 待定）；`firmware/components/effects/README.md`、`component-layout`、
  `docs/README` 索引、`modules/README` 已更新。CORE-only 的 component 目錄暫時只有
  README，冇 CMakeLists（加了 IDF 就會當它是一個 component）。
- **未做（M1–M8）**：拆框架／內容 → 契約＋畫布由環 px 決定（取消 64 限）→ DATA program
  ＋interpreter → mapping＋scatter → modes＋playlist → `.nce` framebuffer → `pixel_action`
  （release）＋主機推送。
- **判準一句**：加一個效果應該係「加一個 JSON／丟一個 `.nce`」；要重燒 C 才出得到，
  就代表擺錯咗平面。

### 7.128 2026-11-20（「效果」拆名：引擎／實作／呼叫方；`sw/pixel/engine/`）

- **背景**：§7.127 定咗「框架住 `sw/pixel`、內容住 `components/effects/`」，但「effects」
  一個字同時指**工具（engine）**同**實作**，文件同目錄都混住 → 擺位判斷唔到落手。
- **定案（D11）**：三個名分開 —— **引擎**（工具：契約／registry／program interpreter／
  波表）住 `firmware/components/sw/pixel/engine/`（`nc_px_engine_*`）；**實作**住
  `firmware/components/effects/<域>_effects/`（`nc_effect_<name>.c`）；**呼叫方**住
  `tasks/`·`action/`·`host/`。規則一句：**`sw/` 只放工具**，任何「用工具做出嚟嘅嘢」
  （效果實作、task、action）都唔准住 `sw/`。
- **命名**：引擎 `nc_px_engine_*`（契約 `sw/pixel/include/nc_px_engine.h`、
  `engine/nc_px_engine_core.c`／`nc_px_engine_program.c`）；實作 `nc_effect_<name>.c`
  （域由 component 名講）。**原本的 `nc_fx_*` 全部唔用**（`fx` 意思唔清楚）。
- **目錄**：`sw/pixel/` 之下 `ring/`·`encode/`·`dither/`·`engine/`；`effects/` 同
  `tasks/`·`action/` 同層（唔係 `sw/` 子目錄）。
- **落地**：[behavior-taxonomy.md](../03_notes/behavior-taxonomy.md)（新增 §2.0 詞彙、
  D11、§3.3 改「引擎 vs 實作」、§6 命名、§9 M2–M3、§12 加第四條檢查）、`naming.md`、
  `component-layout.md`、`effects/README`、`modules/README`、`docs/README` 索引。**程式未改**。
- **下一步**：Q1／Q5／Q9 拍板 → M2 拆 `nc_pixel_producer`（835 行 → 引擎＋實作＋呼叫方）。

### 7.129 2026-11-20（M2 落地：引擎 `sw/pixel/engine/` vs 實作 `components/effects/pixel_effects/`）

- **做咗**：`nc_pixel_producer.c`（835 行：效果＋抖動＋demo＋setter 混在一起）拆成三份 ——
  **引擎**（`sw/pixel/engine/nc_px_engine_core.c`＋`nc_px_engine_tables.c`；契約
  `include/nc_px_engine.h`；`nc_px_engine_*`）、**實作**（`components/effects/pixel_effects/`
  `nc_effect_{zone1,breath,wave,solid,ramp}.c` ＋ `nc_effect_table.c`；`nc_effect_*`）、
  **呼叫方**（`tasks/pixel_task`：on_start 呼叫 `nc_pixel_effects_register()`）。
- **契約**：效果收到 `nc_px_engine_in_t { px, w, h, zone, now_us, params }`，只寫
  `uint16_t rgb[px*3]`（8.8 顯示值畫布）。量化／抖動／W 通道由引擎做 —— 效果唔知道
  位數、抖動、lane、環、task。
- **驗收**：新增 `tools/hosttest/fx_test`（15 個案例 × 15 幀，FNV-1a payload hash）。
  **重構前後 15/15 hash 完全一樣**（`golden.txt` 係重構前影的）。`run_all.sh` 15 支測試中
  14 OK；`task_test` 3 個失敗係 **HEAD 已經有**（clean worktree 一樣 fail），唔關今次。
- **建置**：**8 塊板全過**（C3／P4×3／S3×4，另加 `matrix-textkit` project）；新檔案 0 warning
  （C3／Matrix 各 2 個 `nc4_line_net.c` unused 係舊有）。Mini-Nano 之前**建唔到**
  （`nc_pixel_bench.c` 冇 guard，`CONFIG_NETCORE_PIXEL_*` 未定義）→ 已加
  `#if CONFIG_NETCORE_PIXEL`（HEAD 一樣壞，屬順手修）。
- **未做（M2b／M3）**：demo＋0xF060 參數面仍住引擎（要改狀態通道才搬得去 task）；
  `ring/`·`encode/` 子目錄化（純分類）；畫布由環 px 決定（取消 8×8／64 px 寫死）。
- **判準**：加一個效果而家係「`effects/pixel_effects/` 加一個 `.c` ＋ 表加一行」——
  引擎、task、環、driver 一律唔使改。

### 7.130 2026-11-20（DATA 平面命名定案＋`fx` 全面退役；文件先行）

- **背景**：設計「用戶空間 `/data/pixel/` 要放什麼」時，我提議 `nc_px_fx_t`，被 §7.128 的
  「`nc_fx_*` 全部唔用」擋住 → 一次過把命名、檔案佈局、結構體規則寫入文件。**程式未改**
  （除新增量測工具）。
- **命名定案**：
  - `fx`／`nc_fx_*` **全面退役**：code、文件、測試目錄、CLI 一律唔再用。舊的
    `tools/hosttest/fx_test/` ＋ `fx_api.h`（M2 遺留）→ 已改名 `pxEngine_test/` ＋
    `nc_px_engine_test.h`（§7.131）。
  - **DATA 平面**的結構體：`nc_px_asset_t`（一個效果資產：`name`／`kind`／`prog`｜`nce`）、
    `nc_px_seg_t`（波形段：`type`／`f`／`l_max`／`l_lim`／`phi`／`end_f`）、
    `nc_px_asset_tbl_t`（掃描結果）；四層其餘 `nc_px_map_t`／`nc_px_mode_t`／`nc_px_show_t`。
    讀取器住 `sw/pixel/asset/`（工具），header `include/nc_px_asset.h`。
  - **三個名唔可以共用**：引擎 `nc_px_engine_*`／實作 `nc_effect_<name>`／資產 `nc_px_asset_*`
    （＋呼叫方：`tasks`／`action`／`host`）。見 behavior-taxonomy.md §2.0。
- **佈局定案**：`effects/` 同時收三種載體 —— `effects.json`（一檔多效果，快速改波）、
  `*.json`（一檔一效果，複雜結構）、`*.nce`（外掛）。三者掃入**同一張資產表**；
  key = `name`；掃描順序 `effects.json` → `*.json`（檔名排序）→ `*.nce`；撞名先到者勝＋log；
  `id` 只作 alias。**掃到就算**，用不用由 `registry.json` 的 `list` 決定。
- **結構體優先**：JSON 只在載入時讀一次（`nc_px_asset_scan()`），熱路徑只行 struct，
  唔再碰 cJSON／字串；壞檔／缺字段／超上限 = 跳過＋log＋保留 last-good。
- **出廠空骨架**：`registry.json` = `{"version":1,"auto_play":false,"list":[]}`，其餘目錄空
  （冇預設內容）；firmware 只讀，`ASSET_RELOAD` 才重掃。
- **數值域**：program 段保留 MP 的 **12-bit（0..4095）**概念；引擎提供
  `nc_px_engine_sin_q12()`（多項式，無表）；入 8.8 畫布時 `<<4`。
- **量測（新工具 `tools/hosttest/sin_bench/`，唔入 `run_all.sh`；host x86-64，MSVC／gcc 皆可）**：
  10,000 次正弦 = 查表 **0.0020 ms**／多項式 **0.0117 ms**（每幀 192 次 ≈ 0.04／0.22 µs，
  對比 16.7 ms 幀預算可忽略）。精度（1 LSB of 4095）：1024 點表 max 24.8、4096 點表 5.95、
  多項式 3.62 → **多項式更準、省 2 KB 表、免 `powf`/`sinf`**（順帶修掉 golden 綁 host libm 的風險）。
- **未做（程式）**：`nc_px_asset.*`、四層 parser、`nc_px_engine_program`（interpreter）、
  `.nce` 執行後端（WAMR）。
- **影響文件**：`naming.md` §1／§2、`behavior-taxonomy.md` §2.0／§3.2、
  `config-layers.md` §5.1／§6。

### 7.131 2026-11-20（`fx_test` → `pxEngine_test`；`sin_q12` 落地；golden 交叉驗證）

- **改名（§7.130 的收尾）**：`tools/hosttest/fx_test/` → `tools/hosttest/pxEngine_test/`；
  `fx_test.c` → `pxEngine_test.c`；接縫 header `fx_api.h` → `nc_px_engine_test.h`
  （巨集 `fx_*` → `nc_px_test_*`、`FX_ZONES` → `NC_PX_TEST_ZONES`）。`git mv` 保留歷史；
  `run_all.sh`、`sw/pixel/CMakeLists.txt`、`effects/README`、文件全部跟改。**golden 內容未動**。
- **新增 `run.bat`**（Windows／MSVC，跟 `pixel_test` 的 cl/gcc 慣例）：建置 → 跑 → `fc` 對 golden；
  `--update` 可重影。
- **新增 `nc_px_engine_sin_q12()`**（`sw/pixel/engine/nc_px_engine_tables.c`）：0..65535 相位 →
  0..4095，拋物線＋二次修正，無表無浮點；`nc_px_engine.h` 已宣告，`!CONFIG_NETCORE_PIXEL`
  分支有 no-op stub。**現有 5 個效果未用它**（所以畫面不變）。
- **驗證**：
  - `pxEngine_test` 15 個 case 的 payload hash **同 golden 逐 byte 一樣**。
  - **MSVC（19.51 / UCRT）與 glibc 得到同一串 hash** → §7.130 提到的「golden 綁 host libm」
    實測**唔成立**（至少呢 15 個 case）：表值經 `lroundf` 後一致。兩邊都可以做閘門。
  - `sin_q12` 加咗純整數斷言（15 個取樣點、0..16384 單調、上下半週期對稱）＋ Python 獨立
    計一次期望值，兩邊一致；斷言成功唔印嘢，所以 golden 不受影響。
- **新增 `nc_px_asset.h`**（`sw/pixel/include/`）：資產層的 struct 定稿 —— `nc_px_seg_t`
  （段）、`nc_px_asset_t`（一個效果資產：name／kind／nseg／pixel_hint／seg[]）、
  `nc_px_asset_tbl_t`（`NC_PX_ASSET_MAX = 32`）；API `nc_px_asset_scan/clear/count/at/find/json`。
  `map`／`modes`／`registry.json` 三層**未定**（等 resolver 一齊做，Q2–Q4 仍然開）。`/W4` 乾淨。
- **未做**：`nc_px_asset_scan()` 實作（cJSON＋store FAT）、program interpreter、`.nce` 執行後端。



### 7.132 2026-11-20（`.nce` ABI 改名：`fx_*` → `nce_*`；PoC 重 build 並實跑）

- **背景**：§7.131 留了 ABI 的 `fx_init`／`fx_render`／`fx_param` 做例外；使用者要求
  「完全唔想留一點痕跡」→ **連 ABI 一起改**。
- **改名**：`NC_MOD_EXPORT_INIT/RENDER/PARAM` = `"nce_init"`／`"nce_render"`／
  `"nce_param"`（`nc_mod_abi.h`）。`nce` = `.nce` 的簡稱 ＝ 效果的**實作**（USER 平面），
  同 `nc_effect_*`（CORE C 實作）、`nc_px_engine_*`（工具）、`nc_px_asset_*`（DATA）四邊分開。
  （同日中途試過 `pxEffect_*`，最後定 `nce_*`：`px` 係工具字頭、`Effect` 又同 C 實作撞字。）
- **影響**：記憶體佈局（desc 28 B、param +32、data +96）**冇變**，不用改 offset；舊 `.nce`
  會因為缺 `nce_render` 被拒絕載入 —— 重 build 即可。header 已寫明。
- **PoC 重 build**：用 `wat2wasm`（wabt，臨時 npm 安裝）重建三支：`mod.wasm` 367→370 B、
  `mod2` 338→341 B、`modbad` 105→108 B；`host.mjs`、PoC `README`、
  `effect-language.md` §10 的實錄同步更新。
- **驗證（實跑 `node tools/poc/mod_poc/host.mjs`）**：
  - 基本：240 幀、`nce_init ok`、checksum `0x137be526`、scratch 240 次。
  - 熱替換：`--swap mod2.wasm --at 120` → 兩段 phase 各自有 checksum，中途不重啟。
  - 壞檔：`--bad modbad.wasm` → 拒絕載入、全程用 `mod.wasm`、畫面不中斷。
  - `wasm-objdump -x`：export 只有 `mod_abi_version`／`nce_init`／`nce_render`。
- **文件**：`naming.md` 由「例外（唔准改）」改成「冇例外」；`effect-language`／
  `ncm-contract`／`ncm-loader`／`behavior-taxonomy` M7 全部跟改。
- **未做**：板上（WAMR）未重驗 —— WAMR 執行後端本身未接，今次只到 PoC／host 層。

### 7.133 2026-11-20（DATA 平面讀取器落地：`nc_px_asset` 解析 ＋ 掃目錄；新 host 測試）

- **做咗**（`firmware/components/sw/pixel/asset/`）：
  - `nc_px_asset.c`：**純解析核心**（唔碰檔案系統）——JSON 文字 → `nc_px_asset_t`，
    支援 MP 的批次形式 `{"effects":[...]}` 同單一效果 `{...}`；未知鍵跳過（`step`／
    `spacing`／`reverse` 暫時唔用）、未知段型別／超範圍 = **整個資產拒絕**（寧願唔畫，
    好過畫錯）、撞名保留第一個（`dup`）、上限 `NC_PX_ASSET_MAX = 32`／`NC_PX_SEG_MAX = 16`。
    附 `nc_px_asset_json()` 狀態（`n`／`rej`／`dup`／items）。
  - `nc_px_asset_scan.c`：**唯一有 I/O 的殼**——掃 `effects.json` → `*.json`（檔名排序）
    → `*.nce`；`*.json` 冇寫 `name` 就用檔名；`*.nce` 只登記 kind=NCE（manifest 由 ncm 解）；
    壞檔／讀唔到／大過 16 KB 跳過＋log（計入 `rejected`），唔會令整張表失效；讀檔用臨時
    `malloc`（掃描係開機／換場才做），唔佔 16 KB BSS。
  - 手寫迷你 JSON 讀取器（無 cJSON、無 malloc、深度上限 8、食 UTF-8 BOM）：解析係最容易錯的
    一段，寧願自己控制有界行為，亦令**同一份 code 可以在 PC 上測**。
- **測試**：新 `tools/hosttest/pxAsset_test/`（`run.sh` ＋ `run.bat`；入 `run_all.sh`）。
  53 個檢查全綠：批次／單檔／檔名補名／壞 JSON／未知段／`pixel_n` 超範圍／撞名／上限／
  未知鍵／BOM／狀態 JSON／**掃目錄**（先後次序、檔名 hint、`.nce`、壞檔計數）。Windows 用
  `include/win/dirent.h` shim（`_findfirst`），POSIX 用真 `dirent.h`。
- **未做**：`nc_px_engine_program`（用段落表畫畫布）、`pixel_task` 接線（`nc_store_fs_base()`
  ＋ `/pixel/effects`）、`map`／`modes`／`registry.json` 三層、`.nce` manifest 取真名。
  全部未經 IDF 建置驗證（本機冇 IDF／板）。
### 7.134 2026-11-20（正弦算法對照：host 微基準 ＋ ESP32-S3 實機 render_us）

- **背景**：要決定「查表（現時）vs 多項式（MP）」邊個留。之前只有 host 數字；今次補實機。
- **工具**：`tools/hosttest/sin_bench/sin_bench.c`（5 種算法、min/median/p99、精度、記憶體）、
  `dev_probe.py`（經 NC4 0xF060 切效果／分區，讀 `render_us`；用完還原）。
- **Host（x86-64、MSVC /O2；10k 次 = 一幀 192 次的 52 幀）**：

  | 算法 | min ns/call | median | ms/10k | max 誤差（12-bit LSB） | 表 |
  |---|---|---|---|---|---|
  | lut_1024（現時） | 0.20 | 0.20 | 0.002 | 24.76 | 2 KB |
  | lut_4096 | 0.20 | 0.20 | 0.002 | 5.95 | 8 KB |
  | poly_q12（MP） | 1.13 | 1.20 | 0.011 | **3.62** | 0 |
  | cordic_q15 | 12.12 | 12.52 | 0.121 | **1.43** | 60 B |
  | sinf（libm） | 3.35 | 3.40 | 0.033 | — | — |

- **實機（ESP32-S3、fw 0.1.2、IDF 6.1.1、64 px、8-bit、無抖動）**，`render_us`（引擎量的
  effect＋抖動＋emit），每個效果 30–40 次取 median：

  | 效果 | sine/幀 | min µs | median | p90 |
  |---|---|---|---|---|
  | OFF | 0 | 53 | 55 | 59 |
  | SOLID | 0 | 53 | 56 | 60 |
  | ZONE1 | 0 | 54 | 56 | 61 |
  | RAMP | 0 | 56 | 57 | 60 |
  | BREATH | 8 | 59 | 60 | 63 |
  | WAVE | 72 | 87 | 87 | 88 |

- **分區掃描（驗線性）**：0／16／32／64 sine → 57／64／72／87 µs，每 8 px 一區 +3.75 µs。
- **斜率**：`(87 − 55) µs ÷ 72 ≈ 444 ns`／每個「sine ＋ wave 其餘數學」（240 MHz ≈ 107 cycles）。
  基線 55 µs 係抖動＋emit（64 px × 3 通道），同效果無關。
- **結論**：
  - 64 px 之下，兩種算法都係 noise（WAVE 全部 72 次 sine 只佔一幀 0.18%）；
  - 大畫布（16×600 = 9600 px）就唔同：一樣的 per-pixel 數學 ≈ 4.3 ms/幀（50 fps 預算 20 ms 的 21%），
    所以「sine 佔幾多」值得量清楚；
  - 精度同速度係反比：poly 3.62 LSB、cordic 1.43 LSB，但 poly 慢 5.6×、cordic 慢 60×（host）。
    折衷係 4K 表（5.95 LSB、8 KB、同 1024 一樣快）。
- **未做**：實機**逐次** sine 成本（要 flash 新固件；今次只量到「sine＋其餘數學」的合成斜率）。
  建議加一條 `0xF063 SINBENCH`（10k 次 × 4 種算法），一次 flash 就有齊。
### 7.135 2026-11-20（新方法：錨點表＋線性插值「混合正弦」；`nc_px_engine_sin_lin()`）

- **動機**：§7.134 的對照顯示兩個極端 —— 查表（快、表大、最近點誤差 12.4 LSB）同多項式
  （無表、慢 5.6×、誤差 3.7 LSB）。混合就係各取一半：**表提供精確錨點，錨點之間用一次式補**。
- **算法**（`nc_px_engine_sin_lin`，Q15 錨點 → 0..4095）：
  `i = (phase >> 8) & 255`、`f = phase & 255`、
  `v = t[i] + ((t[i+1] − t[i]) · f >> 8)`（Q15 有號），最後 `(v >> 4) + 2048`。
  誤差 ∝ (2π/n)²：n=64 → 2.5 LSB、n=128 → 0.69、n=256 → 0.23。
- **Host 量測**（同 §7.134 的機器／序列，10 萬次 × 120 批，min ns/call）：

  | 方法 | 表 | min ns | ms/10k | max 誤差（0..4095） |
  |---|---|---|---|---|
  | lut_1024 | 2 KB | 0.20 | 0.002 | 12.38 |
  | lut_4096 | 8 KB | 0.20 | 0.002 | 2.97 |
  | poly_q12（MP） | 0 | 1.13 | 0.011 | 3.74 |
  | **hyb64** | **130 B** | **0.49** | **0.005** | **2.53** |
  | **hyb128** | **258 B** | **0.48** | **0.005** | **0.69** |
  | **hyb256** | **514 B** | **0.46** | **0.005** | **0.23** |
  | cordic | 60 B | 12.0 | 0.120 | 0.66 |
  | sinf | — | 3.34 | 0.033 | — |

  ⇒ 混合（256）**比多項式快 2.4×、準 16×，表只 514 B**（1024 點表的 1/4）。
- **落地**：`nc_px_engine_sin_lin()` 加咗入引擎（表在 `tables_init` 建，514 B）；
  MP 多項式保留做 `nc_px_engine_sin_q12()`（對位 MP 用，行為不變）。
- **驗收**：`pxEngine_test` golden **15/15 逐 byte 不變**（新函式冇人用），另加 10 個取值、
  0..16384 單調、上下半週期對稱的斷言（成功唔出聲）——全綠。
- **未做**：板上逐次 ns/call（要 flash；今次只有 host 數字＋§7.134 的實機合成斜率）。

### 7.136 2026-11-20（program interpreter 落地：`nc_px_engine_program_*`；波形語義對齊 MP）

- **做咗**：`sw/pixel/engine/nc_px_engine_program.c` ＋ `include/nc_px_program.h` ——
  compile（段落 → 預算值）、value（幀 → 12-bit 等級）、phase（第 t 幀起點）、
  levels（一幀的空間分布）、canvas（12-bit → 8.8 畫布：gain／gamma／顏色）。
  純函數、有界、無 malloc；compile 之後熱路徑只剩陣列索引＋加減＋一次正弦（`sin_q12`）。
- **語義權威 = MP**（`mp_Net-Core/slave/lib/sw/PixelMathMethod.py` 的 compile／value_at、
  `effect_core.py` 的 `Effect.frame`），刻意保留：
  `step_phase = (65536·F)/10/fs`（**兩次整除的次序**）、`phi4 = phi<<4`、
  `l_range = l_max − l_lim`、`gap = fs/F`、`width = pulse % gap`、
  `g0 = ((t/speed)·step + offset) % total`、之後每顆 px `g += spacing % total`（單次減法取模）、
  reverse 由尾寫起。C 唯一偏離：`l_range` clamp ≥ 0、輸出 clamp 0..4095（壞資料唔會出負數）。
- **契約加嚴（`nc_px_asset.c`）**：
  - `pulse` 入 struct（`nc_px_seg_t`，缺省 **2047** = MP 預設）；以前 `pulse` 被當未知鍵跳過，
    `pulse_wave` 會靜靜畫錯。
  - `end_Time` 必須**嚴格遞增**（0 亦唔收），否則整個資產拒絕 —— MP 的波長 = 最後一段
    `end_Time`，唔遞增的 program 畫唔出連續波形。副作用：`{"type":"keep"}`（冇 end_Time）
    以前照收但實際畫唔到，現在會大聲拒絕；`pxAsset_test` 的 fixtures 已補。
- **驗證**：新 `tools/hosttest/pxProgram_test`（入 `run_all.sh`；`run.sh`＋`run.bat`）。
  **期望值全部由 Python 版跑出來**（唔係 C 自己解釋一次）：
  3 個 program 的 compile 欄位逐項比對、320／300／128 點波表 FNV-1a 指紋、段邊界／pulse 開關／
  繞回取樣、4 組 frame（speed 1／2 × reverse）、phase、canvas（gain／gamma／顏色）、7 個拒絕路徑。
- **順手修（測試漂移）**：`task_test` 自 e0b4617（2026-11-19「自行登記」）之後一直紅 3 項 ——
  測試仍當「未設定 = 照跑」，但現行契約係「未設定 = `[0,0]` = 唔跑（連 on_start 都唔跑）」。
  已把 fixture 改成明確配置 beta／gamma／delta，並把「未設定」的期望改成唔啟動。
  `bash tools/hosttest/run_all.sh` **16 支全綠**（新增 pxProgram_test 之後）。
- **未做**：`nc_effect_program`（把選中的資產畫上畫布的效果）＋ `pixel_task` 接線
  （`nc_store_fs_base()` ＋ `/pixel/effects`）、`registry.json`／`map`／`modes` 三層、
  `.nce` manifest 取真名。全部**未經 IDF 建置**（本機冇 IDF／板）。

### 7.137 2026-11-20（算法工具收斂：sin_bench 量出貨函數、0xF063 上板量測、精度閘門）

- **問題**：`sin_bench` 自己抄了一份多項式／混合算法。固件改咗而工具冇跟，量到的就係
  另一個算法；而且「實機逐次 sine 成本」一路未量到（§7.134 的「未做」）。
- **工具改法**（`tools/hosttest/sin_bench/`）：
  - `sin_bench.c` 直接 **link `sw/pixel/engine/nc_px_engine_tables.c`**，主行就是出貨中的
    `eng_sin`／`eng_sin_lin`／`eng_sin_q12`（★ 標記）；只保留對照組
    （`lut_4096`／`hyb64`／`hyb128`／`cordic`／`sinf`）。**工具冇得再走樣**。
  - 新增 `--quick`（REP=20）、`--json`（存檔／前後對比）；輸出多 rms 誤差與表大小。
- **量到一個真問題**：`nc_px_engine_sin_lin()` 的 Q15→12-bit 用**截斷**（`>>4`），
  平均偏 −0.5 LSB → 出貨版本的 max 誤差係 **1.23 LSB**。
  ⚠️ **更正 §7.135 的「0.23 LSB」**：那只係**插值誤差**，唔計 Q15→12-bit 這一步量化。
  改成四捨五入（`(v + 8) >> 4`，峰值 clamp 4095）→ **0.72 LSB**，速度不變。
  另外：直接 link 真函數之後，`sin_lin` 同 `sin_q12` 在 host **打成平手**（≈1.8 vs 1.8 ns；
  §7.135 的「快 2.4×」係工具自己抄一份時的數字）—— `sin_lin` 的價值在**精度 5×**
  （0.72 vs 3.74 LSB）同「唔使跟 MP 的公式」，唔係速度。
  `pxEngine_test` 的 10 個 `sin_lin` 期望值同步更新（`2048→2448`、`4096→2832`、
  `40960/57344→600`）；golden 不變（冇效果用 `sin_lin`）。
- **精度定義修正**：理想值要先夾到 **[0, 4095]**（12-bit 表示不到 4096；峰值 p=16384 的
  ideal = 4096，唔夾就永遠差 1 LSB）。host bench／`pxEngine_test`／板上 0xF063 三處用同一條定義。
- **新指令 `0xF063 SINBENCH`**（`test_action`，`CONFIG_NETCORE_PIXEL` 內）：
  payload `[iters:u16 LE]`（預設 50000，夾 100..500000）→
  `{"n","smp","q12":{"ns","err"},"lin":{…},"sin":{…}}`（`err` = milli-LSB）。
  相位用 LCG、3 次取最小。配 `dev_probe.py --sin`，一次 flash 就有齊實機數字。
- **精度閘門**：`pxEngine_test` 新增 `check_sin_accuracy()` —— 三個函數對 double 的
  全相位最大誤差（sin ≤ 14.5／sin_lin ≤ 1.0／q12 ≤ 4.0 LSB）。成功唔出聲，golden 不變；
  已驗證收緊界限會即刻紅（收緊到 0.1 → max 0.72 即刻報）。
- **文件**：`commands.md` 補 `0xF062`（之前漏了）＋ `0xF063`；`sin_bench/README` 重寫。
- **未做**：上板跑 `0xF063`（要 WSL/IDF flash；本機冇 IDF）—— 數字一有就補入 §7.134／§7.135。

### 7.138 2026-11-20 晚（上板：0xF063 實機 sine 數字；OTA 兩次＋release 驗證）

- **上板環境**：ESP32-S3-SuperMini ＋ project `ESP32-S3-SuperMini-LED-Textkit`
  （6 條 WS2812、GPIO1–6、每條 20 顆），IDF **v6.0.3**、macOS 本機 `~/esp/esp-idf`。
  ⚠️ 更正 §6「只有 WSL 能 build」：macOS 一樣 build 得（`source ~/esp/esp-idf/export.sh`
  之後 `python3 make.py build …`），所以本機可以 build → OTA 一條龍。
- **實機 sine（`0xF063 SINBENCH`，iters=50000，**65536 個相位全掃**）**：

  | 算法 | host ns | 實機 ns | ≈cycles@240 MHz | max 誤差（LSB） |
  |---|---:|---:|---:|---:|
  | `nc_px_engine_sin`（1024 點 Q15） | 1.29 | **88** | 21 | 13.31 |
  | `nc_px_engine_sin_lin`（256 錨點） | 1.83 | **146** | 35 | **0.72** |
  | `nc_px_engine_sin_q12`（MP 多項式） | 1.81 | **157** | 38 | 3.74 |

  ⇒ 板上 `sin_lin` 比多項式**快 7%**、準 **5.2×**；host 兩者打平（§7.137 已更正「快 2.4×」
  係工具抄算法時的數字，作廢）。1024 查表最快，但誤差 13.3 LSB。
- **量測陷阱（已修）**：0xF063 最初每 16 個相位取樣，`sin` 報 10.37 LSB，實際 13.31 ——
  峰值剛好落在取樣點之間。改成**全掃 65536 點**（回覆 `smp:65536`，三個算法共用一次
  double `sin()`）之後，實機數字同 host **逐位一致**（0.72／3.74／13.31）。
- **OTA 驗證（同一塊板、USB CDC，`tools/ota.py`）**：

  | # | 映像 | 大小 | BEGIN | WRITE | END | 重開後 |
  |---|---|---:|---:|---:|---|---|
  | 1 | tests | 838,944 B | 3.3 s | 132.4 s（6.2 KB/s） | ✅ verified | `app ad49f374`、`h_int 120,663` |
  | 2 | release | 678,448 B | 2.6 s | 108.3 s（6.1 KB/s） | ✅ verified | `app 7a4b7e37`、`h_int 219,347` |
  | 3 | release（0xF063 修正後，dirty 樹） | 678,448 B | 2.6 s | 108.3 s | ✅ verified | `app a96af8fc` |
  | 4 | release（commit `4fb33ea`，乾淨樹） | 678,448 B | 2.6 s | 106.9 s（6.2 KB/s） | ✅ verified | `app 63c2259f`、`git_dirty=false` |

  - 三次 `APPLY` 都自動重開；`storage.boot.fw_new=1` → 換韌體照設計格式化 `/data` 再 provision
    （所以 `/data` 回到 project 預置，config 的 sha 會變）。
  - 重開後任務表全部起得來：`nc4`（`decode0` run）、`net`、`hw_gpio`、`render`（`render` run）、
    `pixel`（`prd` run）；`prd` 計數 34,779（≈1,000/s）、`render` 1,582、`decode0` 3,164。
  - `0xF060`／`0xF061` 只存在於 tests 映像；release 映像冇（符合 `NC_ENABLE_TESTS` 契約）。
- **建置**：tests 819.3 KB（分區剩 47%）、release 662.5 KB（剩 57%）；WiFi 未編入
  （project 預設 `CONFIG_NETCORE_WIFI` 註解、runtime `network.json.wifi.enable=0`）。
- **未做**：P4-ETH（`10.10.1.50` 今次不在線）未上；OTA 速度 6 KB/s 明顯低於文件記錄的
  140 KB/s（未查是 macOS 序列埠還是 chunk 設定）。

### 7.139 2026-11-20 晚（DATA 平面第二～四層：map／modes／registry 的 C 解析器）

- **問題**：ESP 側一路只有第一層（effects.json 的 program）。mp 的四層結構
  （effect／mapping／mode／registry）在 ESP 完全冇對應，所以「讀陣列分組」同
  「委派（group×effect×write×range）」都做不到。
- **做咗（資料層，未接硬件）**：
  - 抽出共用迷你 JSON reader：`include/nc_px_json.h` ＋ `asset/nc_px_json.c`
    （`nc_px_js_open/eat/str/num/skip/key/bool`；`nc_px_asset.c` 改用同一支，**行為不變**）。
  - 新 `include/nc_px_layer.h` ＋ `asset/nc_px_layer.c`：
    - `nc_px_map_t`：groups（id／name／sel[]＝hw＋slice），hw 對應
      `ws2812/apa102/pca9685/pwm/uartMotor1`。
    - `nc_px_mode_t`：`mapping`／`play_loop`（-1＝無限）／`maxF`／
      `entry[] = {group, effect, write, range}`；write 收 `r/g/b/w/ww/rgb/rgbw/wwww`。
    - `nc_px_show_t`：`auto_play` ＋ `list[]`（registry.json）。
  - 解析規則同 asset 層一致：缺欄位＝預設；未知 write／壞 range／缺 group＝**跳過該項**
    （唔會靜默用錯通道）；壞 JSON＝整份拒絕；支援 UTF-8 BOM。
  - slice 解析 `nc_px_slice_parse()`：`:`／`0:16`／`16:`／`::-1`（stop=0 代表到尾、step=0 代表 1）。
- **驗證**：
  - 新 `tools/hosttest/pxLayer_test`（入 `run_all.sh`）—— golden 直接用 mp 的真檔
    （`map/matrix.json`、`modes/demo_eyes.json`、`modes/motor_sine.json`、`registry.json`）；
    驗 `matrix.full/eyes/rgb/0:16` ＋ `matrix.full/wave/g/16:32`、`play_loop=-1`、`maxF=500` 等；
    另有壞 JSON／未知 write／壞 range／缺欄位／slice／hw／write 的負面測試。全綠。
  - `tools/hosttest/run_all.sh` **17 支全綠**（新增 pxLayer_test）。
  - IDF v6.0.3 build 通過（`nc_px_json.c`／`nc_px_layer.c` 已入 CMakeLists）。
- **未做（下一階段）**：
  - 掃描／載入：`/data/pixel/{effects,map,modes}` ＋ `registry.json` 的掃描器同表（map／mode 表）。
  - **委派執行**：group 引用解析（`matrix.full`／`3.full`／`full`）→ 用實際 controller
    offsets 展開 `offs[]`；mode 播放逐 entry 建 generator、`write` 分派、`range` 子段 scatter。
  - 上板驗 `demo_eyes`（0:16 eyes/rgb ＋ 16:32 wave/g）。

### 7.140 2026-11-20 晚（委派執行：mode plan ＋ group→offsets ＋ 逐幀合成）

- **做咗**：`include/nc_px_show.h` ＋ `asset/nc_px_show.c`
  - `nc_px_show_plan(mode, map, assets, inventory)`：
    - group 引用解析：`matrix.full`／`3.full`／`full`（用 mode.mapping 做預設）
    - 群組 = 各 `sel` 的 slice 展開（`sel` 按硬體型別查 inventory 的 base/px）
    - mode entry 的 `range` 再套一次 Python slice（`0:16`／`16:`／`::-1` 反向暫不支援）
    - 每個委派項 → 一個 job（asset＋預編譯 prog＋write＋1–4 段 `[base,count]`）
  - `nc_px_show_frame(plan, step, dst)`：program interpreter 算 vals（`step/spacing/offset/speed/reverse`）
    → 按 `write` 分派（r/g/b/w/ww/rgb/rgbw/wwww）→ 寫 4 B/px（R,G,B,W）
- **資產層補欄位**：`nc_px_asset_t` 加 `step/spacing/offset/speed/reverse`（以前被當未知鍵跳過）；
  `nc_px_asset.c` 解析；`speed=0` 當 1。
- **驗證**：新 `tools/hosttest/pxShow_test`（入 `run_all.sh`）
  - 用 mp 真檔（effects.json＋matrix.json＋demo_eyes.json）＋假 inventory
    `ws2812 base0 px32`／`uartMotor1 base32 px1`
  - plan：2 jobs、`.px=33`；`job0 = eyes(rgb) 0..15`、`job1 = wave(g) 16..31`、冇跳過
  - 逐幀 step 20：job1 只寫 G 通道且有非零；job0 的 RGB 逐顆等於
    `program_value(ph + k*spacing) >> 4`（同 scatter 語義一致）
  - `motor_sine`（自訂段型別）→ `ESP_ERR_NOT_FOUND`（等 `.nce`，唔會亂畫）
  - `bash tools/hosttest/run_all.sh` **18 支全綠**
- **未做**：掃描器（`/data/pixel/{effects,map,modes}` ＋ registry）同 pixel_task 接線
  （把 plan 接去 render backend／真 controller offsets）。

### 7.141 2026-11-20 晚（掃描／登記：map／modes／registry ＋ `nc_px_layer_load_all()`）

- **做咗**：`include/nc_px_layer_scan.h` ＋ `asset/nc_px_layer_scan.c`
  - `nc_px_map_scan(dir)`：`map/*.json` → `nc_px_map_tbl_t`（檔名排序；id／name 重複跳過）
  - `nc_px_mode_scan(dir)`：`modes/*.json` → `nc_px_mode_tbl_t`（按 `id` 排序；重複跳過）
  - `nc_px_show_load(path)`：`registry.json` → `nc_px_show_t`
  - **`nc_px_layer_load_all(base)`**：一次掃齊四層（`base = …/pixel`）——
    effects → map → modes → registry，同 MP `pixel_task` 開機流程一樣；
    effects 失敗回 `ESP_ERR_NOT_FOUND`，其餘只 warn（唔會令整棵樹失效）
  - 查詢：`nc_px_map_find()`／`nc_px_mode_find()`（name 或數字 id）
- **驗證**：新 `tools/hosttest/pxScan_test`（入 `run_all.sh`）
  - 用 mp 真檔：6 effects（`uart_motor` 自訂型別被拒）、**3 mappings**（matrix／test／gundam）、
    2 modes（排序 demo_eyes→motor_sine）、registry `auto_play=false`
  - `load_all()` → `6 effects／3 maps／2 modes／list 0`
  - 重複 id → 只收第一個（rejected=1）；目錄唔存在 → `NOT_FOUND`
  - `bash tools/hosttest/run_all.sh` **19 支全綠**
- **未做**：pixel_task 接線（用真 controller 做 inventory、按 registry 播 plan）。

### 7.142 2026-11-20（架構決定：效果／map／mode 同 pixel_task 的分工）

**問題**：`pixel_task` 應該只做「canonical canvas → 總線緩衝」；咁「燈效好幾組」＋
map／mode 委派應該擺邊？效果任務同 map 分開定一齊？

**決定：map／mode／registry 係「效果任務」的資料，唔係獨立任務。**

```
┌─ 效果任務（producer，現時 pixel_task 的 prd loop）
│    四層：effects（六工具/.nce）＋ map（group→offsets）
│          ＋ modes/registry（排程）
│    每步：plan 逐 job 算 vals → scatter → canonical canvas（px×4，R,G,B,W 0-255）
│    換場／重載：clear tables → load_all → rebuild plan（同一任務內，原子）
└─ prd 環（既有，4 B/px，格式不變）
┌─ pixel_task／render（transport）
│    只做：canvas → 編碼（lane 合併／波形單元）→ 總線緩衝 → DMA
└─ 硬件
```

理由：

1. **同一 tick 要一致**：效果與 group 對應必須同一幀對齊；map 拆去另一個任務，
   換場時會出現「新 map + 舊效果」的半幀。
2. **map 冇獨立生命週期**：只在換場／重載時重算；每幀只係查表（微秒級）。
3. **介面已經係現成的**：canonical canvas 就係 prd 環的 4 B/px；transport 側
   完全唔需要知 map／mode／效果名。

**「燈效有好幾組」**：一個 mode 的 `map[]` 就係多組（`demo_eyes` = 0:16 eyes/rgb ＋
16:32 wave/g）；`nc_px_show_plan()` 已經支援 N 個 job。只有「各組要唔同更新率／
唔同核心」時才需要拆多個 producer（代價：每組一份 canvas 再合成）。

**什麼情況才拆**：

- `.nce` 需要 sandbox（WAMR）→ 把 `.nce` 執行放另一個任務，但**介面仍然是
  「交一塊 frame buffer」**；map／mode 留在 producer。
- 雙核：producer（core1）／transport（core0）—— 呢個已經係現時 render／pixel
  的分核方式，同 map 無關。

**接線步驟（下一階段）**：

1. producer 開機：`nc_px_store_fs_base()`＋`/pixel` → `nc_px_layer_load_all()`
2. inventory：由 backend 的 controller（型別＋px）推 `{hw, base, px}`
3. `nc_px_show_plan()`：registry/mode → plan（冇 mode 就 fallback 現有內建效果）
4. 每步：`nc_px_show_frame(plan, step, canvas)` → 寫 prd 環（格式不變）
5. 換場：reload → clear → load_all → rebuild（同一任務）

### 7.143 2026-11-20（配對／排版成本量測：map 值唔值獨立一層？）

工具：`tools/hosttest/pxMap_bench/`（host x86，同一份 C 實作；量 plan 建立、逐幀 scatter、
同「純效果計算」分開報）。

| 畫布 | jobs | plan（換場一次） | frame（每幀） | eval | scatter | ns/px |
|---:|---:|---:|---:|---:|---:|---:|
| 64 px | 1 | 0.5 µs | 0.75 µs | 0.39 | 0.36 | 11.7 |
| 64 px | 4 | 0.5 µs | 2.98 µs | 1.96 | 1.03 | 46.6 |
| 960 px | 1 | 4.4 µs | 5.59 µs | 0.49 | 5.10 | 5.8 |
| 960 px | 4 | 3.6 µs | 5.35 µs | 1.65 | 3.70 | 5.6 |
| 9,600 px | 1 | 26.5 µs | 33.30 µs | 0.38 | **32.92** | 3.5 |
| 9,600 px | 4 | 24.2 µs | 24.30 µs | 1.32 | **22.98** | 2.5 |

（4 jobs 反而平過 1 job：奇數 job 係 `wave(g)` 單通道，寫入少過 RGB。）

**判讀**：

1. **每幀成本 = scatter（配對）主導**：`eval` 只係每 job `pixel_hint` 個值（64 個），
   scatter 就係 px 次寫入；9,600 px ≈ 33 µs（x86）。換算 S3（240 MHz，約 8–10×）≈
   **0.26–0.33 ms/幀 → 50 FPS 預算 1.3–1.7%**。map 唔係瓶頸。
2. **plan（排版管理）只喺換場做一次**：9,600 px 26.5 µs（x86）→ 板上約 0.2 ms；
   同「每幀」冇關，唔需要獨立任務。
3. **記憶體**：`plan` 4,424 B（8 jobs × 預編譯 prog）、`map` 2,618 B、`asset table` 8,386 B
   —— 全部放 producer 的 static 就夠，唔使跨任務共享。
4. 所以 §7.142 的結論有數據支持：**effects／map／mode 留喺同一個效果任務**；
   `pixel_task`（encode）只認 canvas。

### 7.144 2026-11-20（真機極限數據：S3 逐值／scatter／plan）

命令：`0xF064 PROGBENCH`（tests 映像；payload `[px:u16][per_led:u8]`）；
工具：`python3 tools/hosttest/sin_bench/dev_probe.py --port <PORT> --prog --px 64,960,9600 [--per-led]`。
量測條件：板上正常任務全部跑住（NC4／pixel producer／render／net），命令喺 test_action
context 執行；數字係 3 次取最小（逐值）／500 或 100 幀平均（frame）。

**逐值成本（一個 LED 一個波形值，12-bit，S3 240 MHz）**

| 型別 | ns/值 |
|---|---:|
| `keep` | 266 |
| `starter` | 199 |
| `math_now` | **482** |
| `square_wave_now` | 485 |
| `pulse_wave` | 489 |
| `pulse` | 273 |

**整幀（values ＋ scatter，RGB 一個 job 覆蓋全鏈，canvas 喺 internal SRAM）**

| 燈鏈 px | 共享 64 值（vals 循環用） | 每 LED 一個值（極限） | 極限 ns/px |
|---:|---:|---:|---:|
| 64 | 48.7 µs | 48.7 µs | 760 |
| 960 | 242.4 µs | 352.8 µs | 368 |
| **9,600** | 2,148.5 µs | **2,329.4 µs** | **243** |

- **plan（換場）**：4–5 µs（真機；比 host 26 µs 仲快，因為 9600 px 個 case 只係 1 個 job）。
- **極限情境**：9,600 px、每顆 LED 都有自己一個波形值 → **2.33 ms/幀**
  ＝ 50 FPS 預算（20 ms）的 **11.6%**；仍有一粒完整 core 的時間做編碼／送燈。
- scatter 主導：9,600 px 由 64 值升到每 LED 一值只多 181 µs（+8%），其餘係 4 B/px 寫入。
- 對照 host x86：`math_now` 7.8 ns（host）vs 482 ns（S3）≈ 62×；所以 host 數字只可作相對比較。

### 7.145 2026-11-20（配對層對齊 mp `_SCATTER`；效果交「值緩衝」）

**問題**：我原本 `nc_px_show_frame()` 自己算 vals 再寫畫布，等於把「效果輸出」同
「配對」綁死；而且兩處語義同 mp 唔同：

| 寫法 | mp 行為 | 我原本（錯） |
|---|---|---|
| `r/g/b/w` | **只改該通道，其餘不動** | 四通道全寫（清走其他效果寫的通道） |
| `ww` | `o[2]=v&0xFF`、`o[3]=v>>8`（12-bit 拆兩個 byte） | 當單通道寫 W |
| `wwww` | 同一個 `v>>4` 寫晒四通道 | 只寫 W |

**修正**：拆出通用配對層
- `nc_px_pair_apply(job, vals, nv, dst)`：任何效果器（六工具／`.nce`／未來）交
  `uint16_t *vals + nv` 就配到；八種寫法逐條照 `pixel_layout._SCATTER`。
- `nc_px_job_vals(job, step, out, cap)`：六工具用（program → vals）；未來效果器自己
  出 buffer 就跳過呢個。
- `nc_px_show_frame()` = `job_vals()` ＋ `pair_apply()`（行為不變）。

**驗證**：`pxShow_test` 加 6 條配對語義測試（單通道保留其他通道、`ww` 拆 byte、
`wwww` 四通道、`rgb` 的三值對位、重疊寫保留、**外部 buffer 直配**）；`run_all.sh` 19 支全綠。

**延伸點（未做）**：未來彩色效果器可能交 RGB8／HSV buffer（`PixelMathMethod` 已有
hsv↔rgb bulk）。到時在 `nc_px_pair_apply` 前面加一層「buffer 格式 → 12-bit 值流」，
配對層本身唔使改。

### 7.146 2026-11-20（不變量落地：效果層永遠 12-bit，位深轉換／抖動只在最尾）

**規則**（用戶確認）：所有 LED 在效果狀態都係 **12-bit（0..4095）**，再按輸出需要轉換；
數據來源必然 12-bit，呢點係將來抖動的鋪墊。

**做咗**：

- `nc_px_pair_apply12(job, vals, nv, uint16_t *dst12)`：12-bit 原生配對，
  八種寫法語義同 8-bit 版一致，但**唔做 `>>4`**（`ww` 仍然照 MP 的 byte 打包）。
- `nc_px_canvas12_to_8(src, dst, nch, dither, err[4])`：
  - `dither=false` → 四捨五入
  - `dither=true` → 1D 誤差擴散（低 4 位帶去下一顆），平均亮度守得住
  - 未來 >8-bit 輸出（apa102 16-bit／pca9685 12-bit）可以直接食 12-bit，唔使轉
- `nc_px_pair_apply()`（8-bit）保留做「已經轉好」的管線用；12-bit 版係正路。

**驗證**：`pxShow_test` 加 5 條：12-bit 原值保存、wwww 四通道、12→8 四捨五入、
抖動 0/1 交錯且總和守恆、0xFFF → 255。`run_all.sh` 19 支全綠；IDF build 通過。

**成本備註**：12-bit 畫布 = px × 4 × 2 B；9,600 px = **76.8 KB**（internal SRAM 要預留；
或者分塊 256 px 一段處理，兼顧 cache）。8-bit 畫布只 38.4 KB。

### 7.147 2026-11-20（真機：12-bit 畫布 internal vs PSRAM、抖動時間、總線預算）

**PSRAM 事實**：SuperMini = ESP32-S3FH4R2，**2 MB PSRAM（quad @ 80 MHz）**，
`CONFIG_SPIRAM=y`。實測：**9,600 px 的 12-bit 畫布（76.8 KB）internal 分配失敗**，
自動落 PSRAM；960 px（7.68 KB）就 internal 冇問題。

**真機數字（0xF064，canvas 12-bit，S3 240 MHz，正常任務全跑）**

| px | canvas | pair_apply12 | 12→8（捨入） | 12→8（抖動） |
|---:|---|---:|---:|---:|
| 960 | internal | 260.6 µs | 211.5 µs | **358.0 µs** |
| 9,600 | **PSRAM** | **5.35 ms** | 3.25 ms | **4.67 ms** |

- 960 px：12-bit 全鏈（配對＋抖動）≈ **0.62 ms/幀** → 50 FPS 預算 3%。
- 9,600 px：光配對＋抖動就 **10 ms/幀**（50% 預算），因為 PSRAM 隨機寫慢 2×
  （internal 960 px 係 271 ns/px；PSRAM 9,600 px 係 557 ns/px）。
- **結論：12-bit 畫布要分塊**（例如 256 px = 2 KB，internal＋cache hot），
  配對→抖動→交 encode→下一塊；唔好一次過 76.8 KB 落 PSRAM。

**總線預算（抖動的本質：同一畫面送 M 次）**

ws2812：30 µs/LED/幀（24 bit × 1.25 µs）。視覺更新 50 FPS（20 ms）時：

| 每條 lane 的 LED | 可送子幀 M | 有效抖動位元 |
|---:|---:|---:|
| 20（現時 6×20） | 33 | 5 bit |
| 64 | 10 | 3.3 bit |
| 120 | 5 | 2.3 bit |
| 960 | 0.7 | 連一幀都唔夠（28.8 ms） |

- 用戶的理解正確：**抖動 = 一次過送多個子幀**，緩衝區大小不變（同一塊 canvas ＋
  4 個誤差累加器），但**總線時間 × M**，所以高 FPS／多子幀之下可支援 LED 數下降。
- 6×20 = 120 顆、6 條 lane 並行：每子幀 0.6 ms → 20 ms 內可送 **33 個子幀**，
  抖動空間非常充裕；反過來 960 px 單鏈連 50 FPS 都做唔到（28.8 ms/幀）。

### 7.148 2026-11-20 晚（EffectPerf 專案：純效果量測；64／960／4,096／9,600 px 真機）

**背景**：§7.147 量到 9,600 px 的 12-bit 畫布在滿載映像落 PSRAM，配對＋抖動 10 ms/幀；
下一步要分開「畫布本身」與「其他模組佔 internal」的影響，而且用戶要一個**只測 Effect**
的專案（不要基礎燈效、不要其他測試）。

**做咗**：

- 新 `CONFIG_NETCORE_EFFECT_BENCH`（release 映像也可用，**不需要 `NC_ENABLE_TESTS`**）＋
  `firmware/components/tasks/effect_bench/`：自己一條 `0xF065 EFBENCH`／`0xF066`，
  沒有 `0xF060–0xF064`、network、ncm、其他量測。
- 新 project **`ESP32-S3-Matrix-EffectPerf`**（`ports/project/S3/`）：render／pixel
  `level=-1`（不亮燈、不初始化 I80、不跑六個內建效果），tasks.json 只開
  `effect_bench`；開機 8 秒後自動跑 64 px／2,000 幀，其餘 px 由 `0xF065` 指定。
- 量測覆蓋：program 逐值／逐幀、8／12-bit 配對、12→8 捨入／抖動、
  internal／PSRAM／混合、分塊 64／256／1024、2／4 job。
- 工具 `tools/effect_bench.py`（`--via` WebMaster REST 或 `--port` 直接 CDC）；
  詳細設計／數字見 [effect-perf.md](effect-perf.md)。

**實機數字（S3 240 MHz、IDF 6.0.3、EffectPerf 映像、nc4 跑住）**

| px | 整條 12-bit internal | 整條 12-bit PSRAM | 混合（12p→8i） | 分塊 1024 | i12 佔 20 ms |
|---:|---:|---:|---:|---:|---:|
| 64（8×8） | **63.8 µs** | 63.8 µs | 63.8 µs | 63.9 µs | **0.32%** |
| 960 | 500.6 µs | 500.6 µs | 500.6 µs | 500.7 µs | 2.5% |
| 4,096 | 2.039 ms | 3.433 ms | 2.039 ms | 2.128 ms | 10.2%（p12 17.2%） |
| **9,600** | **4.738 ms** | **11.095 ms** | **8.701 ms** | **5.005 ms** | **23.7%（p12 55.5%）** |

- **64／960 px：internal 與 PSRAM 同速**（畫布 512 B／7.7 KB，cache 吸掉）；
  PSRAM 代價由 **4,096 px（32 KB）** 開始，9,600 px 的 12-bit 配對慢 **2.03×**。
- **分塊 1024 px** 把 9,600 px 由 11.095 → **5.005 ms**（只比全 internal 慢 5.6%，
  比整塊 PSRAM 快 2.22×）；256 px 是 5.836 ms，64 px 反而 9.556 ms（固定成本太高）。
  ⇒ §7.147 的「256 px 一塊」修正為 **1024 px 一塊**。
- **EffectPerf 隔離出 ~132 KB internal**（開機 heap 234.7 KB vs tests 映像 102.1 KB）：
  同一塊 9,600 px 12-bit 畫布（76.8 KB）在 EffectPerf **internal 分得到**，
  滿載映像分不到。所以「畫布落 PSRAM」很多時候是其他模組先佔了 internal，不是畫布太大。
- 8×8 的 63.8 µs 中 **33.7 µs（53%）是算 64 個效果值**；配對＋轉換只 30 µs。
  8×8 要再快，先減 `pixel_hint`／`eval`，換畫布放置冇用。

**踩到並修正**：

1. 分塊 scratch 用了畫布絕對 `base` → 9,600 px 寫出界（960 px 剛好還在 8 KB 內）；
   改成 scratch base=0，寫完再交回 `c8 + off*4`。
2. `vTaskDelay(1)` 餵不到 idle（decode 優先級高，每個 tick 都搶先）→ 量測幾秒後
   `task_wdt`（`rst=6`）；改 `vTaskDelay(2)`，數字不變。

**驗證**：`tools/effect_bench.py --px 64,960,4096,9600` 全部回 `0xF066`；
開機自測 `ebench` 14.4 s 完成（8 s 延遲＋6 s 量測）、`loop [ebench] 結束`、無 WDT；
OTA 6 次（`app` 最後 `51b88127`、image 670.9 KB），每次 `APPLY` 自動重開。

**未做**：encode／I80 端到端（EffectPerf 不開 render）；network／ncm 同時跑的
cache 污染；temporal／spatial 抖動差異；apa102 16-bit／pca9685 12-bit 直出。

### 7.149 2026-11-20 深夜（0xF067 PSRAMBENCH：大 buffer 放 PSRAM、純搬運頻寬＋混合讀取）

**背景**：§7.148 之後的結論是「大 canvas 放 PSRAM、1024 px 分塊入 internal」；
但之前只由 effect 管線反推，未直接量 PSRAM 的純 read／write／copy。今次補一條
**只做資料搬運**的指令，確認「大資料放 PSRAM、讀取盡量快、混合使用」的實際上限。

**做咗**：

- `0xF067 PSRAMBENCH`（回 `0xF068`，同一個 `CONFIG_NETCORE_EFFECT_BENCH` component）：
  `memset`／sequential read／`memcpy`、PSRAM cold read（每次 M2C）／writeback（C2M）、
  internal↔PSRAM 混合 copy、1/4/16/64 KB chunk 讀。工具 `tools/psram_bench.py`。
- OTA 第 7 次（`app 49ff3d64`、image 673.9 KB）；`status cmds` 仍只有 `0xF065`／`0xF067`，
  冇 `0xF060–64`、network、ncm。

**真機數字（S3 240 MHz、2 MB quad PSRAM 80 MHz、buffer 64 B 對齊）**

| 大小 | internal wr/rd/cp | PSRAM wr / wr_cold | PSRAM rd / rd_cold | PSRAM cp | 混合 i2p/p2i/p2p |
|---:|---:|---:|---:|---:|---:|
| 64 KB | 725 / 129 / 361 MiB/s | 14 / 13 | 24 / 26 | 9 | 14 / 24 / 9 |
| 256 KB | internal 不足 | 13 / 13 | 25 / 26 | 9 | 13 / 25 / 9 |
| 512 KB | internal 不足 | 13 / 13 | 25 / 26 | 9 | 13 / 25 / 9 |
| **1 MB** | internal 不足 | 13 / 13 | 25 / 26 | — | 13 / 25 / — |

- **PSRAM 順序讀 25–26 MiB/s、寫 13 MiB/s、copy 9 MiB/s**；1 MB 仍然同一水平線。
  internal copy 361 MiB/s → PSRAM copy **慢 ~40×**。
- **chunk 1/4/16/64 KB 純讀全部 ~25 MiB/s**：PSRAM 係 bandwidth-bound，
  分塊細唔會慢；1–4 KB 反而 cache footprint 更細。
- cold/hot 幾乎一樣（26 vs 25）——64 KB 已超過 L1，重讀都係 PSRAM。
- `esp_cache_msync`：256 KB–1 MB 約 **C2M 17 µs、M2C 12 µs**，相對搬運可忽略；
  64 KB 第一次 178 µs 是 warm-up。
- 換算：9,600 px 12-bit 畫布 76.8 KB → 讀 **3.0 ms**、寫 **5.6 ms**、copy **8.3 ms**，
  同 §7.148 的 effect `p12 11.1 ms`／`mix 8.7 ms`／分塊 5.0 ms 對得上。
  1 MB → 讀 40 ms、寫 77 ms、copy 111 ms：**大 buffer 只可以做冷資料，唔可以每幀全掃**。

**定案（用既有 `nc_buf`，唔另開 allocator/header）**：full canvas／asset arena 等冷 buffer
放 PSRAM（`where=P`）；1,024 px chunk（8 KB 12-bit scratch）＋8-bit 輸出留 internal（`where=S`）；
DMA 槽依 backend 契約（drv_i80 大幀已有 PSRAM 槽例外）。`0xF067` 只量 raw bandwidth，
正式 buffer 用 `nc_buf` 的 `slot_bytes × n`／`reserve`／`off`／`len`／`handover`。由 PSRAM 讀入 internal 用 1–4 KB chunk 就夠；
pair/dither 在 internal 做，只把最終結果寫 PSRAM（寫比讀貴一倍）。
詳見 [effect-perf.md §9](effect-perf.md#L268)。

### 7.150 2026-11-21 凌晨（0xF069 PIPEBENCH：9,600 個波→配對→12→8 的樽頸）

**背景**：§7.148/§7.149 的 effect bench 用 `pixel_hint=64`，只代表 8×8；
16×600 要「每顆 LED 一個波」時，生成器要跑 9,600 次（RGB 28,800 次）。
今次加 `0xF069 PIPEBENCH`（回 `0xF06A`），把 **gen／pair／conv** 分開量，
RGBW→I80 編碼／送燈唔計（render backend 已有）。

**真機（9,600 px、S3 240 MHz、12-bit canvas internal、frames=2）**

| 階段 | 1 值/px（wwww） | 3 值/px（rgb） |
|---|---:|---:|
| gen（nc_px_job_vals） | **5.155 ms** | **15.587 ms** |
| pair range（pair_apply12） | 4.790 ms | 4.894 ms |
| pair 連續 table | 5.302 ms | 5.303 ms |
| pair 打亂 table | **19.941 ms** | **19.939 ms** |
| conv 12→8 | 3.425 ms | 3.426 ms |
| **full（gen＋pair＋conv）** | **13.530 ms（67.7%）** | **24.167 ms（120.8%）** |
| 50 FPS 剩餘 | **6.47 ms** | **−4.17 ms** |

- 1 值/px：gen 38%、pair 35%、conv 25% —— 三段都重要。
- 3 值/px：**gen 65%**、pair 20%、conv 14% —— 生成器是主瓶頸。
- pair 的 W 與 WWWW 同價（4.77 vs 4.79 ms）：成本在 `k % nv`／range 迴圈，不是寫 4 通道。
- 連續 table 比 range 慢 11%；**打亂 table 4.2×**（19.9 ms）——表唔貴，非連續目的地才貴；
  配對器應該用 **runs（連續段）**，唔好逐顆 table。

**下一步（未做）**

1. **波表快取**（MP `effect_core.py` 的 `_WAVE_CACHE`）：`program` 的 total=256 預算成
   `uint16_t wave[256]`，逐幀只索引；生成可望由 5.16／15.59 ms 降到 <1 ms。
2. pair 在 `nv >= nled` 時省掉 `% nv`（每幀 9,600 次除法）。
3. 非連續 group 先排成 runs 或分塊，避免 19.9 ms random scatter。
4. `full_ps`（canvas 在 PSRAM）今次 `c12p` 配不到，未取得；之前 0xF065 的
   `p12=11.1 ms`／`mix=8.7 ms` 仍有效。

**驗證**：OTA 後 `app 618f7233`；`status cmds` 只有 `0xF065`／`0xF067`／`0xF069`，
冇其他測試。詳見 [effect-perf.md §10](effect-perf.md#L315)。

### 7.151 2026-11-21 凌晨（production 檔案驅動 Show：content_task ＋ white mix ＋ 0xF06B）

**背景**：EffectPerf（§7.148–§7.150）只量效果、唔點燈；production 8×8 Matrix 要的是
**內容驅動**的 show：`/data/pixel` 四層（`effects`／`map`／`modes`／`registry`）由 Web UI
上傳，開機載入，逐幀合成後送 64 顆 WS2812B，並且要「80% 白 ＋ 20% 效果」的 white mix；
Web UI 要用一條高頻指令預覽最近一幀。

**做咗**（只動 `content_task` ＋ layer parser ＋ project ＋ docs，EffectPerf／pixel_task／
render／編碼器全部唔改）：

- 新 component `firmware/components/tasks/pixel_effect_task/nc_pair_task.c`（CONFIG 開關、
  `WHOLE_ARCHIVE`＋constructor 自己登記，`main.c` 唔使改）：
  - 任務：`show`／loop `show`／NORMAL／level 4／order 21／stack 4096／core 1／
    prio `NC_PRIO_OTHERS_MAX-1`（5，低 render 一級）／layer 5／period 0。
  - on_start：找 render 的 prd 環 → `nc_store_fs_base()`＋`/pixel` →
    **先 mkdir `pixel/map`、`pixel/modes`**（FILE_BEGIN 唔會建父目錄，新機上傳會
    `err_write_fail`）→ `nc_px_layer_load_all()` → registry `list[0]` → `mode.mapping` →
    map → 只抄 mode 引用到的 asset → `nc_px_show_plan()`（inventory
    `{WS2812,0,px}`）→ canvas（internal heap，px×4）→ log 四層數量／mode／map／white／jobs。
  - 每幀：`memset(canvas,0)` → `nc_px_show_frame(plan, step, canvas)` → white mix →
    `nc_px_ring_begin_ex()` payload（4 B/px）→ commit → `step++`；環滿 `vTaskDelay(1)`
    且唔加 step。表頭 `src=BUILTIN`、`ts_us=esp_timer_get_time()`、`drops=環滿次數`。
  - 失敗 fallback：`/data` 未掛、四層缺失／解析失敗、冇 mode／map、plan 0 job、canvas
    配置失敗 → log warning 講原因 ＋ 每幀填黑（`NC_PX_F_CLEAR`）入環，**不 crash／不 boot loop**；
    修好檔案重開即用真 plan。
  - `0xF06B SHOWFRAME`（回 `0xF06C`，指令表在同一个 component）：最近一幀 4 B/px 以 hex
    回覆 `{"px":N,"seq":M,"hex":"..."}`（64 px = 512 hex）；`nodata`／`big`（px>512 或
    hex 塞唔落 2,600 B 回覆 JSON，約 px>315）。hex 直接寫入 decoder 的回覆幀緩衝，
    decode task 嘅 5 KB 棧唔會開大 buffer；快照 2,048 B static ＋ spinlock。
- `nc_px_mode_t` 加 `uint8_t white`；`nc_px_layer.c` parser 收 JSON `"white"` 或
  `"white_mix"`（0..100，缺欄位＝0，>100／負數／字串→0 但唔整份壞）→ 舊 JSON 完全相容。
  white mix 公式（四通道都做，整數）：`out = (out*(100-w) + 255*w) / 100`。
- 新 Kconfig `CONFIG_NETCORE_CONTENT`（depends `NETCORE_PIXEL`，default n）＋
  `firmware/CMakeLists.txt` 無條件加入 component（關閉時 .c 為空 object）。
- 新 project `ports/project/S3/ESP32-S3-Matrix-Show/`：`project.json`
  （hardware S3/ESP32-S3-Matrix、aliases show／matrix-show、seed 4 層）、
  `sdkconfig.defaults`（`NETCORE_CONTENT=y`、`PXBENCH=n`、不開 tests）、
  `data/config/tasks.json`（render level4 affinity[0,1]、show level4 affinity[0,1]、
  pixel level -1）、`data/config/{system,network,hardware,resources}.json` 抄
  Matrix-LED-Textkit；`data/pixel/`（主機端內容來源，唔 embed）：`colorwave` effect、
  `matrix` map、`white80`（white=80）／`color`（white=0）兩個 mode、registry
  `list=["white80","color"]`。
- 文件：[show-pipeline.md](show-pipeline.md)（資料流、white mix、0xF06B 協議、project、排錯）。

**驗證**

- `IDF_PATH=~/esp/esp-idf python3 make.py build ESP32-S3-Matrix --project
  ESP32-S3-Matrix-Show --fresh` **成功**：image **694.8 KB**（0xadb50，分區剩 55%）、33–35 s；
  `CONFIG_NETCORE_CONTENT=y`、PXBENCH／EFFECT_BENCH not set；ELF 有
  `_nc_task_reg_content`／`_nc_action_reg_nc_pair_task_table`／`nc_pair_task_table`。
  唯一警告是既有 `bus/bus_net/nc4_line_net.c` unused-function／variable（同本改動無關）。
- Host（x86，同一份 C 實作）用真 project 內容：`load_all` → effects=1／maps=1／modes=2／
  list=2；`white80`（white=80）→ plan jobs=1 skipped=0 px=64；200 幀後 R/G/B≥204、W=204、
  有動畫；`color` W=0。`pxLayer_test`／`pxShow_test`／`pxScan_test` 全綠（white 是新增欄位，
  舊 fixture 不變）；另驗 `white_mix` 別名、>100／負數／字串→0。
- **未上真機**：實際送燈、50 fps 節奏、Web UI poll 0xF06B 未驗（OTA 由 lead 做）。

**未做／限制**

1. 只有 registry `list[0]` 一個 mode；`auto_play` 輪播／切 mode 指令未做。
2. 內容是開機載入；改檔後要重開（reload 指令未做）。
3. `.nce` 效果未接合成（program interpreter 仍只有六種段型別）。
4. white mix 整幀統一；per-mode fade／per-frame 動畫未做。
5. 0xF06B 預覽受回覆 JSON 2,600 B 限制：>315 px 回 `err=big`（production 64 px 冇影響）；
   若日後要 512 px 預覽要加大 `NC4_REPLY_JSON_MAX` 或分幀。

### 7.152 2026-11-21（Show 真機：80% 白＋0xF06B live frame＋0xF06D 切 mode；Web 全流程）

**背景**：§7.151 的 Show firmware 未上真機；今次補：
① 真機 8×8 出 80% 白 frame；② `0xF06B` live frame；③ `0xF06D` runtime 切 mode；
④ WebMaster `/api/build` 一鍵建固件＋8×8 燈泡模擬器；⑤ 修第一次上板的 stack overflow。

**真機結果（ESP32-S3-Matrix、app `ea8475dc`、image 695.5 KB、render＋show 跑住）**

- `status tasks`：`show` level 4、started=1、loop `show` running=1；`render` 同樣 running；
  `pixel` level=-1（唔跑內建六色）；`status cmds` 只有 `0xF06B`（＋公共指令）。
- `0xF06B`（white80，white=80）：`px=64`、hex 256 B；min RGBA=[204,204,204,204]、
  max=[255,255,255,204]；64 顆全部 ≥ floor 204；W 全部 204。即 **80% 白＋20% 效果**
  真機正確。
- `0xF06D` payload `02` → `{"ok":1,"queued":2,"mode":"white80","white":80}`；
  下一幀 `0xF06B`：`mode="color"`、`white=0`、W=0，效果顏色（R/G/B 0..254）；
  切回 payload `01` → `mode="white80"`、`white=80`、W=204。
- **plan rebuild（apply_us）真機 226–251 µs**（1 job、64 px）；切 mode 係「plan 重建＋
  下一幀生成」，唔使重新解析四層檔案。
- WebMaster `/api/build` 實際建 `ESP32-S3-Matrix-Show`：2.29 s、artifact
  `artifacts/ESP32-S3-Matrix__ESP32-S3-Matrix-Show.bin`、size 711,440 B；再用
  `/api/build/artifact` + `/api/firmware` 一鍵 OTA 成功（8.87 s），frame 仍然正確。
- WebMaster pytest：292 passed；host tests 20 套全綠。

**第一次上板失敗（已修）**

- 第一次 OTA 後板子完全冇 USB：根因是 `content_task` 的 `on_start` 由 **main task（3,072 B 棧）**
  呼叫 `nc_px_layer_load_all()`；`nc_px_map_scan()` 的 local `nc_px_map_t` **2,618 B**
  ＋ `nc_px_mode_t` 568 B，直接 stack overflow → boot loop。
- 修法：
  1. `nc_px_layer_scan.c` 的 `nc_px_map_t m`／`nc_px_mode_t m` 改 **static**（掃描只在
     開機／換場做，單執行緒）；
  2. Show project `sdkconfig.defaults` 加 `CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192`。
- 修好後用 **ROM download mode ＋ esptool 全片 flash**（bootloader／分割表／app）
  直接刷入，成功開機；之後 `0xF06B` 正常。**唔再靠 OTA 做未驗證 firmware 的迭代。**

**Web 全流程（已可用）**

- 固件頁 Build 卡：board／project 下拉（8 boards／12 projects，含 Matrix-Show）、
  `--tests`／`--fresh`、Build 按鈕、輸出 pre、artifact；Build 成功後可一鍵 OTA。
- `GET /api/build/info` 回 repo／IDF（`~/esp/esp-idf`）／boards／projects／lastBuild。
- mode 頁：8×8 燈泡 Canvas（圓形、glow）、`modeWhite` 0..100（預設 80）、
  「讀取裝置 frame」0xF06B、「套用到裝置」0xF06D（用目前 mode id）、
  Show 全流程 5 步（載入／pixel→預覽→Build→OTA→讀 frame）。
- 修 `_find_artifact`：之前 build log 內的 `artifacts/build/.../partition-table.bin`
  會被當成 artifact（size 3,072）；現在只認 `產物 …`／app `.bin`，排除
  partition-table／bootloader／ota_data。實測回 app 711,440 B。

**限制**

- 開機仍只選 registry `list[0]`；`auto_play` 輪播未做（手動 0xF06D 可以）。
- 改 `/pixel` 檔案後仍要重開（reload 未做）。
- `0xF06B` >315 px 會 `err=big`（64 px 冇影響）。
- white mix 是整幀統一；per-mode fade 未做。

### 7.153 2026-11-21（安全調整：80% 白太光 → 低亮度 breathe）

**現象**：§7.152 的 `white80`（white=80、8-bit 底 204）在 64 顆 WS2812B 上約 3 A，
LED 太光／受熱（用家反映「LED 甩了」）。production 8×8 不需要這個亮度。

**即時處理（唔重燒 firmware，因為 effect 係 `/pixel` 檔案）**：

- `effects/effects.json`：改成 `breathe`，`math_now`、`F=16`、`l_max=384`
  （12-bit → 8-bit 最高約 24/255，約 9%）、`end_Time=4096`（256 幀／5.1 s 一循環）。
- `modes/white80.json`：檔名保留但 mode 改名 `breathe`、**`white=0`**、
  `matrix.full × breathe × rgb`；`registry.list=["breathe"]`。
- `tools/show_upload.py --reboot` 上傳＋重開；`show` 任務重新載入，冇 OTA firmware。
- 真機 `0xF06B`：`mode=breathe`、`white=0`、max RGBA=[16,16,16,0]（連續讀 4 次
  11–18，呼吸中），遠低於 80% 白的 204。
- `tools/show_verify.py` 加 `--max-led`（例如 `--max-led 40`）同 `--white` 省略時
  自動用 frame 回報值，方便日後驗「唔太光」。

**注意**：唔好再把 `white` 設 80 同時 `l_max=4095`；要光一點應逐步加 `l_max`
（128 → 8-bit 8、256 → 16、384 → 24、512 → 32），每次用 `--max-led` 驗。

### 7.154 2026-11-21（任務改名 content_task；effect_bench 只入 EffectPerf；安全內容）

**改名**：`show_task` 嘅語意同 `render_task` 太接近（兩者都似「顯示」），production
生產者改名 **`content_task`**：

- component：`firmware/components/tasks/pixel_effect_task/`、`nc_pair_task.c`
- task／loop 名：**`content`**（`tasks.json` 同步；舊 `show` 名由 task_manager
  讀 config 時做 alias，OTA 舊 `/data/config/tasks.json` 不會令新任務自動關閉）
- Kconfig：`CONFIG_NETCORE_CONTENT`（原本 `NETCORE_SHOW`）
- 0xF06B／0xF06D 協議名保留 `SHOWFRAME`／`SHOWMODE`（它們是「顯示 frame／mode」，
  不是任務名）
- 真機未重新 OTA（板子短路，暫時不供電）；只做 build／ELF 驗證。

**測試元件隔離**：`effect_bench` 再不是 production component：

- `firmware/CMakeLists.txt` 只在 **`NC_PROJECT` 包含 `EffectPerf`** 時把
  `components/tasks/effect_bench` 加入 `EXTRA_COMPONENT_DIRS`。
- Show 映像：`CONFIG_NETCORE_CONTENT=y`、`CONFIG_NETCORE_EFFECT_BENCH` not set；
  ELF **冇** `nc_effect_bench_table`／`_nc_task_reg_effect_bench`／`_nc_action_reg_nc_effect_bench_table`。
- EffectPerf 映像：`NC_PROJECT=S3/ESP32-S3-Matrix-EffectPerf` → 仍然有
  `_nc_task_reg_effect_bench` 同 0xF065；build 676.6 KB 成功。
- `CONFIG` 未載入前（`project()` 之前）不能可靠讀 Kconfig，所以用 builder 已有的
  `NC_PROJECT` 環境變數判定；production 連目錄都唔掃。

**Build 驗證**：

- Show：`695.6 KB`（0xade70）、7 s；task symbol 只有 `_nc_task_reg_content`；
  冇 effect_bench。
- EffectPerf：`676.6 KB`（0xa9250）、39 s fresh；有 effect_bench。
- Host tests 20 套、WebMaster pytest 292 仍綠。

**安全內容**：維持 §7.153 的低亮度 `breathe`（`white=0`、`l_max=384`、8-bit 最高約 24）；
板子確認短路，未再上電、未 OTA、未讀 frame。等硬件修好後再驗改名後映像。

### 7.155 2026-11-21（content_task：auto_play＋0xF06F reload；Web reload；測試隔離完成）

- task 改名已完成：`content`（component `content_task`、`nc_pair_task.c`、
  `CONFIG_NETCORE_CONTENT`）；舊 `/data/config/tasks.json` 的 `show` 由 task_manager
  alias 遷移（exact `content` 優先，無才讀 `show`）。Show ELF 只有
  `_nc_task_reg_content`，冇 `_nc_task_reg_show`。
- `effect_bench` 只喺 `NC_PROJECT` 含 `EffectPerf` 時加入 `EXTRA_COMPONENT_DIRS`；
  Show ELF 冇 `nc_effect_bench_table`／`_nc_task_reg_effect_bench`／0xF065；
  EffectPerf fresh build 仍成功（676.7 KB、8 s incremental；fresh 39 s）。
- **auto_play**：content loop 每 `mode.maxF` 幀（0 → 500）按 registry list 次序換 mode；
  production list 只有 `breathe`，所以暫時不切。
- **0xF06F RELOAD → 0xF070**：decode task 排隊，content loop 下一幀邊界
  `nc_px_layer_load_all()`，按目前 mode 名重建 plan；改 `/pixel` 不用重開。
  Web UI 加「重新載入 /pixel」按鈕（0xF06F）。
- Show build 696.5 KB（0xae230）成功；task symbol 正確；未上電（板子短路）。
- Host tests 20 套全綠；WebMaster pytest 292 passed；docs §3.2/§3.3、commands 已更新。


### 7.156 2026-11-21（呼吸修正＋hash cache 評估）

**「到底有沒有呼吸？」** 之前板上的 `breathe` 是 **F=16、end_Time=4096**：
`step_phase = 65536*16/10/4096 = 25`，4096 幀內相位會超過 65536，波形在
4096 幀結尾跳回；短時間取樣只見 **11–16/255**，所以「有動但唔似完整呼吸」。
用家嘅懷疑正確。

已修正 `effects.json`：

```json
{"type":"math_now","F":10,"l_max":384,"l_lim":0,"phi":0,"end_Time":256}
```

- `step_phase = 65536*10/10/256 = 256`；256 幀 = 一個完整 0 → 23 → 0 循環。
- 50 fps 約 **5.12 s** 一次呼吸；8-bit 最亮 **23/255**（約 9%），安全。
- 因為板子短路，**未上傳到裝置**；只在本機／模擬器驗證。修好後
  `show_upload.py --reboot` 再上傳。
- 軟件模擬 GIF：`artifacts/breathe_preview.gif`（256 幀、20 ms/frame）；
  對應數值 `artifacts/breathe_frames.json`（min 0、max 23）。不是硬件輸出。

**Hash／cache 提案評估**

- 目前 mode 切換**不讀 JSON**：`content_apply_mode()` 只用 RAM 內的 mode／map／asset
  重建 plan；真機量到 **199–251 µs**（64 px）。所以 hash sidecar 對「切換 mode」
  幾乎冇幫助。
- Hash cache 真正有幫助的是 **開機／0xF06F reload**：可跳過 JSON parse。但
  ① 仍要讀檔算 hash（5 個小 JSON 很快）；② 仍要建 plan；③ 要處理 ABI／
  struct layout／endianness／px 格式／原子寫入／CRC。
- 若日後 9,600 px／大量 mode 令 boot/reload 變慢，建議做**binary cache**（不是
  只存 hash）：`pixel/.cache/manifest.json`（ABI、檔案 size/mtime/sha256、blob
  offset）＋ `pixel/.cache/show.bin`（maps／modes／assets／prebuilt plans 的固定
  layout，CRC）；載入時 stat 比對，變更才 parse＋重建，寫入用 `.part` rename。
- 對 64 px production，現時 plan rebuild 200 µs 不是瓶頸，暫不加入 cache；先保持
  「JSON → RAM → plan」單一路徑，減少 ABI 風險。

### 7.157 2026-11-21（Web 全流程實測：無板 sim、Build UI、OTA UI、白色跟 mode）

**目的**：確認「完全透過網頁控制」不再靠人手 curl。用 headless Chrome（CDP）在
`http://127.0.0.1:8012/`（`--sim`，無 Matrix 硬件）操作真實前端：

- `#mode`：按「載入裝置 pixel 樹」→ 1 effect／2 modes／2 mappings；
  選 `breathe` 後 slider 跟 mode 的 `white=0`（之前錯誤地停在 HTML 預設 80）。
- 8×8 預覽：未載入時是黑，不再用 white mix 把黑畫成白；低亮度顯示加
  `#modeGain`（×8，只影響預覽，chip 明示）。
- 按「播放」：6 次取樣 step 40→242，亮度 168→184→112→24→0→56，**真的在呼吸**。
- 按「讀取裝置 frame」：`0xF06B` → `0xF06C`，chip 顯示
  `seq 2 · 64 px · breathe · white 0% · apply 199 µs`；sim 回 512 hex。
- 按「套用到裝置」`0xF06D`、按「重新載入 /pixel」`0xF06F` 都成功。
- `#flash` Build 卡：board `ESP32-S3-Matrix` + project `ESP32-S3-Matrix-Show`，
  真的由 UI 建置成功（2.6–14.9 s），artifact 696.6 KiB；`BuildApi.ota()` 再
  成功 OTA 到 sim。`window.confirm` 需在 headless 測試中 override；正常桌面
  瀏覽器會出確認對話框。
- `python -m pytest`：**295 passed**（新增 `test_sim_show.py`＋前端 blank/gain/white/reload
  檢查）。Headless Chrome 截圖：`/tmp/webmaster-mode-gain.png`、
  `/tmp/webmaster-build-done.png`、`/tmp/webmaster-live-sim.png`（本機，不入 repo）。
- sim 的 seed 已加入 Show 四層（breathe、matrix、white80/color、registry），
  `loadTree` 會先 `POST /api/scan` 重建 manifest，無板都可預覽。
- 限制：sim 的 `0xF06B` 是軟件模型，不是真 LED；Matrix 硬件仍短路未供電。

### 7.158 2026-11-21（新硬件 ESP32-S3-Zero＋Zero-Show project；GPIO1）

**新硬件** `ports/hardware/S3/ESP32-S3-Zero/`（Waveshare ESP32-S3-Zero）：

- ESP32-S3FH4R2：4 MB flash、2 MB PSRAM quad 80 MHz、240 MHz；USB Type-C
  OTG FS（GPIO19/20）、console none／CDC。
- **LED 資料腳 = GPIO1**（用家指定，外部燈鏈）。官方板載 WS2812 是 GPIO21，
  本專案不用它。
- I80 設定：D0=GPIO1、D1..D7=38,39,40,41,42,47,48、WR=2、DC=4；
  dummies 會出現在排針，不要接。
- LED 鏈當 **64 顆（8×8）**；如果只接單顆，firmware 仍送 64 顆，第一顆正常，
  多出的資料會被鏈尾忽略。格式 ws2812／GRB／無 W。
- flash 4 MB、2 MB PSRAM 依 ESP32-S3FH4R2 規格；未逐項實測。

**新 project** `ports/project/S3/ESP32-S3-Zero-Show/`：

- `hardware: S3/ESP32-S3-Zero`，`default: true`，aliases `zero-show`／`zero`。
- 生產者 content_task（`/data/pixel` 四層）→ prd 環；render → I80 → GPIO1；
  pixel level=-1；不含 effect_bench／NC_ENABLE_TESTS。
- data/config 由 Matrix-Show 複製（tasks：render/content level4 [0,1]）；
  data/pixel 低亮度 breathe（F=10／end_Time=256、white=0、0–23/255）。
- `tools/board.py check`：**0 errors**；Web `/api/build/info` 已列出
  `ESP32-S3-Zero`／`ESP32-S3-Zero-Show`。

**Build**：

```bash
python3 make.py build ESP32-S3-Zero --project ESP32-S3-Zero-Show --fresh
→ ✔ 696.2 KB (0xae0b0)，33 s；artifacts/ESP32-S3-Zero.bin 712,880 B
→ CONFIG_NETCORE_CONTENT=y、PIXEL_I80_PINS="1,38,39,40,41,42,47,48,2,4"
→ ELF 有 `_nc_task_reg_content`，冇 effect_bench／0xF065
```

Web `/api/build` 也成功（14.07 s）。**板上未插 USB（`/api/ports` 冇新板）**，
所以未 flash、未驗真燈；插上後由 Web Build 卡（board Zero／project Zero-Show）
或 `tools/ota.py` 上傳。

### 7.159 2026-11-21（ESP32-S3-Zero 真板上板：GPIO1、64 px 呼吸、Web OTA）

**硬件**：USB 出現 `/dev/cu.usbmodem11201`（USB-Serial/JTAG，MAC `50:78:7d:18:8f:50`）。
esptool 確認 ESP32-S3 QFN56 v0.2、4 MB flash（XMC）、2 MB PSRAM。全片 flash
`artifacts/build/S3_ESP32-S3-Zero/flash_args` 成功；重開後 app CDC 變成
`/dev/cu.usbmodem50787D188F501`，WebMaster 認到 `esp_Net-Core`。

**Firmware**：`ESP32-S3-Zero-Show`、app `d07e166b`、image 712,880 B；
`CONFIG_NETCORE_CONTENT=y`、`PIXEL_I80_PINS="1,38,39,40,41,42,47,48,2,4"`、
`PIXEL_LEDS=64`；tasks：render／content level4、pixel -1。

**內容／真機 frame**：

- 第一次上傳遇到 `err_busy`（FAT 由 MSC host 掛住）；用 `0x1103
  {"System":{"file_mode":1}}` 接管 FAT 後 5 個 `/pixel` 檔全成功。
- `0xF06B`：`px=64`、`mode=breathe`、`white=0`、`apply_us=195`；
  連續取樣 max **21→14→0→20→15→0**，真機在呼吸（0–23 級）。
- 0xF06D 切 `color` → `white=0`、apply 278 µs；切回 breathe；0xF06F reload 成功，
  frame 仍 64 px／breathe／apply 349 µs。
- Web API OTA 同一 image：8.42 s、`applied=true`；重連後 app `d07e166b`、frame 正常。

**注意**：LED 鏈按 64 顆（8×8）設定；如實際只接單顆，第一顆仍正常，多出的資料
會被鏈尾忽略。板載 WS2812 是 GPIO21，本專案用 GPIO1 外部鏈。D1..D7／WR／DC
dummy 腳不要接東西。

### 7.160 2026-11-21（三任務：effect → pair → render；Zero 真機驗證）

用家要求把 producer 拆成三個任務；已完成並在 Zero 真機跑住：

| 任務 | 核心 | 職責 |
|---|---|---|
| **effect** | core0 | 只 evaluate program 波形值；`nc_pipe_plan_snapshot()` 取 plan 副本；輸出 fixed `nc_pipe_effect_frame_t`（8 job × 256 value、seq、plan_gen），50 fps |
| **pair** | core1 | 載 `/data/pixel`、建 plan、按 group/range/write 配對、white mix、寫 prd 環；0xF06B/0xF06D/0xF06F；auto_play |
| **render** | core1 | 現有 encode→I80→WS2812；只認 canvas |

介面 `firmware/components/tasks/pixel_effect_task/include/nc_pipeline.h`：

- `nc_pipe_plan_snapshot(plan, assets, cap, &gen)`：pair → effect；copy plan，asset 逐個
  copy 並 repoint，effect 不再持有 pair 的 asset 表 pointer。
- `nc_pipe_effect_copy(frame)`：effect → pair；mutex 保護的 fixed frame copy。
- plan mutex：pair 的 mode rebuild/reload 同 effect snapshot 互斥；effect frame 有
  `plan_gen`，pair 會丟棄換 plan 期間的舊 frame。
- pair 每幀用 `nc_px_pair_apply()`，**不再**呼叫 `nc_px_show_frame()`（後者仍是 host／
  舊 API 的合成入口）。

**建置／真機**：

- Zero image **714,192 B**、app **`25966230`**；`status tasks` 見到
  `render`／`pair`／`effect` 三條（pair level4 core1；effect level4 core0），pixel -1。
- `0xF06B`：64 px、breathe、white=0、apply_us **233**；連續 max
  **23→17→5→0→5**，呼吸正常。
- 0xF06D 切 color／切回、0xF06F reload 仍正常（pair 處理；effect snapshot 自動跟
  plan_gen）。
- Matrix-Show build 697.9 KB、EffectPerf build 676.7 KB 都成功；Show ELF 冇
  effect_bench／0xF065。
- Web UI `status` 會直接見到這三條任務；Build 卡仍可建 Zero-Show。
- 限制：effect frame 每 job cap 256 values（同舊 `nc_px_show_frame` 一致）；9,600 px
  的高密度值仍要之後放大 frame／分塊。white mix 仍是整幀。

### 7.161 2026-11-22（任務名清理＋三任務分段計時＋effect 極限 burn）

**任務清單**：Show 映像現在只有三個 production 任務，無 `pixel`／`content`／
`effect_bench`：

```text
render  level4 core1
pair    level4 core1
effect  level4 core0
```

- component 由 `content_task` 改名 **`pipeline_task`**；`pixel_task` 在
  `CONFIG_NETCORE_CONTENT` 之下不再登記（`#if PIXEL && !CONTENT`）；`effect_bench`
  移到 `firmware/components/bench/effect_bench`，只有 EffectPerf build 加入。
- `tasks.json`：`render`／`pair`〔core1〕＋`effect`〔core0〕。

**分段計時**（0xF071，Zero 真機、64 px、1 job、白 0）：

| 段 | avg | max | 說明 |
|---|---:|---:|---|
| effect evaluate | **46 µs** | 76 µs | 1 job × 64 值 |
| pair total | **34 µs** | 75 µs | apply＋white＋commit |
| ├ apply | 25 µs | 45 µs | `nc_px_pair_apply` |
| ├ white | 0 µs | 1 µs | white=0 快路 |
| └ commit | 8 µs | 31 µs | 寫 prd 環 |
| effect→pair latency | 434 µs | 443 µs | 50 fps 排程 |
| render encode | **372 µs** | — | 64 px WS2812 |
| render tx | 17 µs | — | I80 |
| render fps | 49.9 | — | frame 20.024 ms |

**極限 burn**（0xF073，3 秒；effect 不等 50 fps，pair/render 仍受環／50 fps 限制）：

| 段 | 結果 |
|---|---|
| effect | **45,646 幀 / ~4 s ≈ 11,400 fps**；avg **36 µs**、max 108 µs |
| pair | 354 幀（ring/render 限流）；apply avg26、commit avg5 |
| ring full | 2,933 |
| render | 1,236 幀、50.0 fps、enc 363 µs、tx 15 µs |

結論：64 px 的 effect/pair 只佔幾十 µs，**render 50 fps 才是主節拍**；effect 有
大量 headroom（burn 11k fps）。9,600 px 仍需另量，不能直接把這個比例外推。

**指令**：`0xF071` PIPESTATS→`0xF072`、`0xF073` PIPEBURN→`0xF074`、
`0xF075` PIPERESET→`0xF076`；Web 模式頁加「三任務計時」卡（讀 stats／3s burn／reset）。
CLI：`tools/pipeline_stats.py`。

**Build**：Zero 688.5 KB（app `41d90373` 之前；最新 stats build 705,056 B）、
Matrix-Show 689.0 KB、EffectPerf 676.8 KB；皆成功。

### 7.162 2026-11-22（極限定義：9,600 RGB、每個 LED 一個波、隨機配對）

用家澄清「極限」＝ **9,600 個 RGB LED，每個都有自己的波，完全混亂／隨機擺放，
再由配對任務放回 9,600 個輸出的位置**。生產 pipeline 目前 effect frame 每 job
cap 256 值，唔可以直接跑 28,800 值；因此用 **EffectPerf 0xF069（同一個 S3、
同一份 nc_px_job_vals／nc_px_pair_apply12）** 做極限 probe，量三階段 CPU：

設定：`px=9600`、`nv=28800`（3 值/LED，write rgb）、`frames=2`、
`table_rnd[k] = (k*7919) % 9600`（近似隨機 permutation）。

| 階段 | 時間 | 備註 |
|---|---:|---|
| gen（28,800 個 12-bit 值） | **15.600 ms** | 542 ns/值 |
| pair range（連續） | 4.909 ms | 511 ns/px |
| pair table（連續查表） | 5.301 ms | — |
| **pair random（隨機 destinations）** | **19.967 ms** | 2.08 µs/px；比 range 慢 4.07× |
| conv 12→8（捨入） | 3.424 ms | — |
| **full range** | **24.202 ms** | 121% of 20 ms；剩 −4.20 ms |
| full table | 23.948 ms | — |
| **full random** | **37.863 ms** | **189% of 20 ms；剩 −17.86 ms** |
| PSRAM 12-bit canvas | 量不到（c12p 配置失敗） | — |

判讀：

1. **光是隨機 pair 已經 19.967 ms > 50 fps 的 20 ms 預算**；即係就算
   effect 免費、render 免費，9,600 RGB 隨機映射都已經貼死 50 fps。
2. 加 gen 同 conv：**37.863 ms → 26.4 fps**；60 fps 更不可能。
3. 連續 range 的 full 是 24.202 ms，仍然超 50 fps 4.2 ms；所以「9,600 RGB 全隨機
   + 50 fps」在目前單核資料路徑上不可行。
4. 三個 production 任務在 9,600 之前要先改：
   - effect frame 由 256 值/job 擴到 28,800（或分塊／PSRAM 環）；
   - pair plan 由「最多 4 連續 ranges」扩展到 random offset table（19.2 KB），
     或先把 random 排成 runs；
   - render 9,600 顆 WS2812 單 lane 的物理時間約 **288 ms/幀（3.47 fps）**；
     要 50 fps 需要約 **15 條 800 kHz lane**（或更低 FPS／更少燈）。
5. 所以目前 64 px 的三任務數字（effect 46 µs、pair 34 µs、render 349 µs）
   不能外推到 9,600；極限是 **37.9 ms／26 fps（CPU）**，未計 1-lane 送燈。

**已恢復**：probe 後已 OTA 回 Zero-Show 三任務映像；`status tasks` 仍是
`render`／`pair`／`effect`，冇 pixel／content／effect_bench。

> **重要修正（見 §7.163）**：19.967 ms 是 **12-bit canvas** 的 random scatter；
> production pair 用 **8-bit canvas**，同一 9,600 RGB random 只需 **0.970 ms**；
> gen+pair8 = **16.571 ms**，仍可在 50 fps CPU 預算內。


### 7.163 2026-11-22（9,600 RGB random 優化：8-bit canvas 快 20×）

同一 EffectPerf probe 加了三種 8-bit 寫法（production pair 本身是 8-bit；
之前的 19.967 ms 是 **12-bit 76.8 KB canvas** 的 random RMW）：

| 寫法 | 時間（9,600 px RGB） | 相對 12-bit random |
|---|---:|---:|
| 12-bit random table | 19.967 ms | 1.00× |
| **8-bit random table** | **0.970 ms** | **20.6× 快** |
| 8-bit inverse（dest 順序寫、source 隨機讀） | 0.931 ms | 21.4× |
| 8-bit block-random（16 px 一段，近似多組別） | 0.967 ms | 20.7× |
| **gen + pair8 random（full8）** | **16.571 ms** | 50 fps 的 **82.9%** |

判讀：

1. **最大優化就是 production 已經用的 8-bit canvas**。後續用 `esp_ptr_internal()`／
   `esp_ptr_external_ram()` 證實：**12-bit canvas 落在 PSRAM**（`c12_int=0,
   c12_ps=1`），8-bit canvas 在 internal SRAM（`c8_int=1`）。20× 主要是
   **PSRAM 隨機寫入**，不是單純 4 次 16-bit store。詳見 §7.165。
2. 8-bit random 同 inverse／block 幾乎一樣（0.93–0.97 ms），所以「完全隨機」在
   8-bit 之下已經不是瓶頸；**gen 的 15.6 ms 才是主要成本**。
3. 9,600 RGB CPU full8 random **16.571 ms**：50 fps 剩 **3.43 ms**，可行但緊；
   60 fps（16.67 ms）只剩 ~0.1 ms，不可靠。
4. 真實「很多組別」用 block8（16 px/段）0.967 ms，與完全 random 差不多；group
   數量本身不是 8-bit 的主要問題。
5. 仍未計 render：9,600 顆 WS2812 單 lane 約 **288 ms/幀（3.47 fps）**；要 50 fps
   需要約 15 條 800 kHz lane。render encode CPU 亦要另量。
6. 下一步若要 production 9,600：
   - effect frame 由 256 值/job 擴到 28,800（PSRAM／分塊）；
   - pair plan 加 random offset table（19.2 KB）或 runs；
   - **保持 8-bit canvas，不要在中間建 12-bit random canvas**；
   - gen 用 wave table 快取（把 15.6 ms 壓低）才有 50 fps 餘量；
   - 多 lane 輸出。


### 7.164 2026-11-22（Wave table 重用：gen 15.6→2.0 ms；9,600 RGB full 4.41 ms）

**為什麼 12-bit／8-bit 差 20×**（2026-11-22 最終修正）：

- 用 `esp_ptr_internal()`／`esp_ptr_external_ram()` 量到：
  **12-bit canvas 在 PSRAM**（`c12_int=0, c12_ps=1`），8-bit canvas 在
  internal SRAM（`c8_int=1`）。
- 原因：9,600 RGB 的 vals（57.6 KB）＋ 8-bit canvas（38.4 KB）＋兩個 table
  （38.4 KB）已經佔用 internal；再要 76.8 KB 的 12-bit canvas 時 internal
  不足，fallback 去 PSRAM。
- **不是**「四個 channel 連續但分成四次 store」造成 20×；用 packed12
  （每顆燈兩個 32-bit store）量到 **20.600 ms**，幾乎一樣，證明 store 數不是主因。
- 真正主因：**PSRAM 的隨機寫入**。Sequential range 在 PSRAM 是 4.9 ms；
  完全 random 變成 19.97 ms；internal 的 8-bit random 只需 0.97 ms。
- 如果真的要 12-bit：保持 canvas 在 internal（減少同時配置／用 tile），
  或先做 partial 12-bit chunk；**不要**把整個 76.8 KB random canvas 放 PSRAM。

**一次預算、之後重用：wave table**：

- effect program 的總長度只有 256（或最多 4096）；把 `nc_px_engine_program_value()`
  的 0..total-1 結果預先算成 `uint16_t wave[total]`，plan 變更時建一次，
  之後每幀只做 index。
- 已實作在 `effect` 任務（`nc_effect_task.c`），64 px 真機：
  **effect avg 46 → 7 µs**（max 75 → 65 µs），burn 6 µs。
- 9,600 RGB probe（EffectPerf 加 cached wave / 8-bit full）：

| 項目 | 無 wave table | 有 wave table |
|---|---:|---:|
| gen 28,800 值 | 15.603 ms | **1.993 ms** |
| pair8 random | 0.970–1.010 ms | 0.970–1.010 ms |
| **full8 random** | **16.572 ms** | **4.408 ms** |
| 50 fps 預算 | 82.9% | **22.0%** |
| 60 fps | 99.4% | **26.4%** |

**其他可以一次過預算、重用**：

1. **permutation table／inverse**：9,600 × uint16（19.2 KB）；inverse8 0.931 ms，
   比 random8 0.970 ms 略快；12-bit 或 PSRAM 時更有價值。
2. **runs／block schedule**：真實多組別用 16 px block，0.968 ms，和完全 random 差不多。
3. **destination byte offsets**：`offs[k]<<2` 預先存，省每像素 shift。
4. **12→8 LUT** 4,096 entries（4 KB），但 8-bit pair 直接 `>>4` 已很便宜。
5. **wave table** 是最值錢：gen 的 7.8× 改善。
6. 不可重用／要每次做的：效果參數改變、mode reload、plan rebuild；wave table 要在
   plan_gen 改變時重建。

限制：這是 **CPU probe**，未計 render；9,600 單 lane 物理仍是 288 ms（3.47 fps）。
要 50 fps 仍要約 15 條 lane（或降低 FPS）。


### 7.165 2026-11-22（實測 c12 在 PSRAM；packed12 20.6 ms；修正 20× 解釋）

`0xF069` 新增 `esp_ptr_internal()`／`esp_ptr_external_ram()` 診斷，9,600 RGB：

```text
mem: c12_int=0, c12_ps=1, c8_int=1, c8_ps=0
pair_us: range=4.895ms, random12=19.968ms, packed12=20.600ms, random8=0.970ms
```

- **12-bit canvas 在 PSRAM**：76.8 KB 放不落 internal（vals 57.6 + c8 38.4 +
  tables 38.4 已佔用）；fallback PSRAM。
- **packed12 沒有改善**（20.600 ms）：每顆燈雖然由 4 次 16-bit 變 2 次 32-bit，
  但仍然是 PSRAM random write；證明「四個連續 channel 分四次 store」不是主因。
- 8-bit canvas 在 internal（38.4 KB），random8 0.970 ms；差距 ~20× 主要是
  **PSRAM vs internal**。
- 所以 production 保持 8-bit internal canvas；真要 12-bit，必須令 canvas 留在
  internal（減少並存 buffer／tile／分塊），不是換 store 寫法。
- Wave table 仍有效：gen 15.614 → **1.996 ms**；full8 random **4.409 ms**。

### 7.166 2026-11-22（固定 buffer 政策：HOT=internal、BULK=PSRAM，取消 fallback）

用家要求：不要「智能」按 free heap 動態選 internal／PSRAM；固定一套使用方法，
大資料直接 PSRAM。已改成 **build-time 固定政策**：

- **content/pair canvas 已硬編碼永遠 PSRAM**（任何 LED 數都同一條路徑），
  沒有 `NETCORE_PIPE_CANVAS_PSRAM` 分支。
- `CONFIG_NETCORE_PIXEL_PACK_PSRAM`：Show project 固定 `y`，I80 packed 波形
  所有 LED 數都用 PSRAM。
- 64 px Zero 也走 PSRAM；allocation 失敗就 task 失敗／log，不會偷偷改位置。
- `NETCORE_PIXEL_LEDS` range 由 2048 擴到 16384（9,600 必要）。
- wave table：固定 internal，plan 時建一次；OOM 才 fallback interpreter（極少數，
  屬錯誤路徑，不是正常性能路徑）。
- `nc_buf` 仍是唯一 buffer 工具；policy 只決定 class（S/P/DMA）。

效果：同一份 firmware 的 canvas／packed buffer 位置固定，latency 可預期；
9,600 要 PSRAM 就在 project sdkconfig 明確寫 y，不再靠 runtime 猜。

### 7.167 2026-11-22（固定 buffer policy 後全面重測；9,600 RGB 三次穩定）

**受測映像**：Zero-Show 固定 policy，app `431e1cb5`、image 705,584 B；
`status tasks` 只有 `render`／`pair`／`effect`。64 px `/pixel` breathe、white=0。

**64 px 三任務（0xF071，reset 後 steady）**：

| 段 | avg | max |
|---|---:|---:|
| effect | **6 µs** | 25 µs |
| pair | 49 µs | 79 µs |
| ├ apply | 33 µs | 45 µs |
| ├ white | 0 µs | 1 µs |
| └ commit | 15 µs | 35 µs |
| latency | 477 µs | 484 µs |
| render | 361 µs enc / 21 µs tx | — |
| render fps | 49.9 | frame 19.993 ms |

**64 px burn 2 秒**（0xF073）：

| 段 | 結果 |
|---|---|
| effect | **55,866 幀 / ~3 s ≈ 18,600 fps**；avg 6 µs、max 51 µs |
| pair | 411 幀（ring 限流）；apply 30 µs、commit 11 µs |
| full | 1,889 |
| render | 50.0 fps、enc 336 µs、tx 22 µs |

**9,600 RGB、28,800 值、random permutation（0xF069，3 次獨立 run）**：

| 項目 | run 1 | run 2 | run 3 |
|---|---:|---:|---:|
| gen（interpreter） | 15.614 ms | 15.6 ms | 15.6 ms |
| gen（wave table） | 1.996 ms | 1.99 ms | 1.99 ms |
| pair random12 | 19.968 ms | 19.967 ms | 19.968 ms |
| pair packed12 | 20.599 ms | 20.601 ms | 20.599 ms |
| pair random8 | **0.971 ms** | **0.971 ms** | **0.971 ms** |
| pair inverse8 | 930 µs | 930 µs | 930 µs |
| pair block8 | 967 µs | 967 µs | 967 µs |
| full random12 | 37.880 ms | 37.862 ms | 37.862 ms |
| full random8 | 16.586 ms | 16.595 ms | 16.591 ms |
| **full cached8** | **4.426 ms** | **4.425 ms** | **4.409 ms** |
| mem | c12 PSRAM／c8 internal | 同左 | 同左 |

- `c12_int=0, c12_ps=1, c8_int=1` 三次一致 → **固定位置、數據穩定**。
- full cached8 **4.41–4.43 ms**，50 fps 22%，60 fps 26.5%（CPU probe）。
- 9,600 單 lane WS2812 物理仍約 288 ms/幀；render 未計。
- production 未支援 9,600（effect frame cap 256、pair random table 未接）；
  以上是 EffectPerf fixed-policy probe，不是 production 三任務。

**功能重測**：0xF06D 切 color／breathe、0xF06F reload 成功（apply 225–231 µs），
frame 64 px 正常。

**Build／測試**：Matrix-Show 689.5 KB、EffectPerf 678.6 KB、Zero 705,584 B 全部成功；
host 20 套全綠、Web 296 passed。

### 7.168 2026-11-22（固定 policy 下 8-bit internal vs PSRAM；inverse/block 是關鍵）

用 `0xF069` 的 `--c8-psram` 明確固定 8-bit canvas 位置（不是 runtime fallback），
9,600 RGB／28,800 值、random permutation：

| 項目 | c8 internal | c8 PSRAM |
|---|---:|---:|
| random8 pair | **0.972 ms** | **10.647 ms** |
| inverse8 pair | 0.931 ms | **1.872 ms** |
| block8 pair（16 px） | 0.966 ms | **1.864 ms** |
| full8 cached（gen wave + random8） | **4.423 ms** | **14.060 ms** |
| **full8 inverse（gen wave + inverse8）** | **3.648 ms** | **4.586 ms** |
| full8 block | 3.689 ms | 4.583 ms |
| mem 診斷 | c8_int=1 | c8_ps=1 |

- 固定 PSRAM 不是世界末日：**唔好 random write**，用 destination 順序的
  inverse／block，full8 由 14.060 → **4.586 ms**。
- 64 px steady：effect **6 µs**、pair 49 µs（apply33／commit15）、render enc 361 µs、
  50.0 fps；burn 2 s：effect **55,866 幀／~18,600 fps**、avg6 µs。
- 12-bit PSRAM：random19.967、packed20.6（packed 冇用）；c12 固定 PSRAM，
  8-bit internal/PSRAM 分開量，不再靠 free heap。
- 9,600 三次 run 穩定：random12 19.967–19.968、random8(internal) 0.971、
  full cached8(internal) 4.409–4.426；mem 三次一致。
- 功能：0xF06D color/breathe、0xF06F reload 成功；app `431e1cb5`、image 705,584 B。
- Web 296 tests、host 20 套全綠。


### 7.169 2026-11-22（單一服務流程：任何 LED 數都經 PSRAM）

依用家要求改為**一條固定流程**，不再按 LED 數／free heap 選 internal 或 PSRAM：

- `content/pair` canvas：**永遠 PSRAM**（hardcode，無 Kconfig 分支）。
- Show 的 I80 `packed` 波形：**永遠 PSRAM**（Show project 固定
  `CONFIG_NETCORE_PIXEL_PACK_PSRAM=y`）。
- HOT internal 只保留 plan／asset／wave table／offset table，不再包括 64 px canvas。
- 64 px 與 9,600 px 走同一條 `effect → pair(PSRAM canvas) → render(PSRAM packed)`
  流程，只有 buffer 大小不同。

**64 px 全 PSRAM 真機重測**（app `d6837876`、image 705,568 B）：

| 段 | avg | max |
|---|---:|---:|
| effect | **8 µs** | 23 µs |
| pair | **35 µs** | 86 µs |
| ├ apply | 25 µs | 47 µs |
| ├ white | 1 µs | 3 µs |
| └ commit | 9 µs | 36 µs |
| render encode | 363 µs | — |
| render tx | 24 µs | — |
| render fps | 50.0 | — |

Burn 2 s：effect 55,656 幀（~18,500 fps）、avg6 µs；pair 257 幀（ring 限流）；
render 50 fps、enc362 µs。0xF06D/0xF06F 功能正常。

**9,600 RGB 同一 PSRAM 路徑**（EffectPerf probe，c8 PSRAM 固定）：

| 項目 | 時間 |
|---|---:|
| pair random8 | 10.647 ms |
| **pair inverse8** | **1.872 ms** |
| pair block8 | 1.864 ms |
| full cached random8 | 14.060 ms |
| **full cached inverse8** | **4.586 ms** |
| full cached block8 | 4.583 ms |
| 12-bit random12 | 19.967 ms |
| 12-bit packed12 | 20.599 ms |

結論：固定 PSRAM 之後，pair **必須用 destination 順序的 inverse／block**，不要
random write；9,600 的 CPU full 可由 14.06 ms 降到 **4.59 ms**，50 fps 仍可行。
12-bit packed 冇用，12-bit 要 tile／留在 PSRAM 但避免 random RMW。

### 7.170 2026-11-22（真實分組：500 組任意順序 ≈ 19 px/組）

用家澄清：真實排列通常分組，完全 random 只是極端。以 9,600 px／500 組計算，
每組約 **19.2 px**；組內連續、只有 500 個 group 的順序隨機。

用現有 `block8`（16 px 一組、600 組、group 順序 random）做保守 proxy：

| 配對 | c8 internal | c8 PSRAM |
|---|---:|---:|
| 16 px block（600 組） | **0.966 ms** | **1.864 ms** |
| 完全 random（9,600 destinations） | 0.972 ms | 10.647 ms |

- 500 組 ≈19 px，寫入次數同 16 px block 一樣係 9,600 次，但只有 **500 次 group
  跳轉**，不是 9,600 次 random jump；所以 pair 應該接近 block8 的 **0.97／1.86 ms**。
- full8（wave gen 1.99 ms + group pair）估 **3.0–4.6 ms**，50 fps 有空間。
- 如果用 per-pixel table：19.2 KB；用 runs table：500 × 6 B ≈ **3 KB**，而且
  每個 run 連續寫，PSRAM 友善。
- 所以 realistic 流程應該係 **runs table**，不是 9,600-entry random table；
  random table 只留作 worst-case probe。
- 現時 plan 仍限 8 mode entry／16 map group；500 組 production **未支援**，要先把
  plan 改成 run table（start/count/src）才能承接。
- 12-bit 不需要先建 12-bit canvas：pair 時 12→8 直接寫 8-bit；group 寫入順序化後，
  四次 16-bit 寫的影響遠小於 PSRAM random write。

### 7.171 2026-11-22（PSRAM 單一服務管線完整紀錄）

所有決策、實測、500 組可變長度 run 的 8-bit／12-bit 計算、table 設計、
render 物理限制、production 未完成項目，已整理成獨立頁：

→ **[psram-service-pipeline.md](psram-service-pipeline.md)**

重點：

- 所有 LED 數同一條 PSRAM 流程（canvas／packed 固定 PSRAM，無 runtime fallback）。
- 64 px production：effect 8 µs、pair 35 µs、render 363 µs、50 fps。
- 9,600 probe：8-bit full cached internal 4.4 ms、PSRAM inverse 4.59 ms；
  12-bit random 19.97 ms、packed 20.6 ms。
- 500 個可變長度連續 group：用 3 KB run table；估 8-bit pair 1.5–1.9 ms、
  full 3.5–3.9 ms；12-bit canvas full 10.4–10.7 ms（不建議）。
- 單 lane 9,600 物理 288 ms/幀；要約 15 lane 才 50 fps。

### 7.172 2026-11-22（排版配對：500 個組合的真相；設計定案）

**用家澄清兩件事（之前的理解錯）**：

1. 「500」是 **一個 map 裏面 500 個 group（組合）**，唔係 500 條 run。舊項目
   `mp_Net-Core/slave/pixel/map/*.json` 的 group 係一段**有序 `sel` 列表**：可交叉型別、
   反序（`15:10:-1`）、隔顆（`::2`）、單顆、重疊；展開 = 每顆的全域 pixel index。
   mode 的每一項 = group × effect × write × range。
2. **16×600 = 9,600 px 是所有測試的設計基準**（真實 show 檔 `tools/PC/show_test.pxld`
   係 37 slaves、**15,808 px**、12,444 幀、40 fps，每 slave 336／776／1,584 px）。
   排版配對要「越多組合越好」，但之前量到完全隨機的散落寫入不可行，所以要設計。

**排版檔案本身是自描述的**（PXLD v3 同一原則）：header 講總數、每個 slave entry 講
`{channel_start, channel_count, pixel_count, data_offset, data_length}`——切法係資料，
firmware 唔應該用固定常數假設。

**firmware 現在的失真（全部靜默截斷）**：

| 失真 | 位置 | 後果 |
|---|---|---|
| group 上限 16／每組 sel 8／mode 條目 8 | `nc_px_layer.h` | 第 17 組、第 9 段、第 9 條目消失 |
| 反序 step<0 | `nc_px_show.c: expand_slice()` | 整段變空 |
| 隔顆 step>1 | 同上（cap=4） | 600 顆只取 4 顆 |
| 每 job 4 段 | `NC_PX_JOB_RANGE_MAX` | 第 5 段起消失 |
| 值流 256 | `nc_pipe.h: NC_PIPE_VAL_MAX` | `pixel_n>256` 被切 |
| index 16-bit、base+count 連續假設 | `nc_px_job_range_t` | 65,535 上限；任意排列無法表達 |

**定案（設計寫入 [pixel-layout-pairing.md](pixel-layout-pairing.md)）**：

- 排版保持自描述（map／mode JSON 不變語義），容量由檔案決定：group 數、`sel` 段數、
  總 px、job 數、值流長度全部 data-driven；index 用 **32-bit**。
- plan 編譯成 **destination 升序的 run 表** `{dst:u32, src:u16, count:u16, job:u8}`：
  counting bucket（O(px+n)，唔用 qsort）＋ 掃一次合併連續段；重疊寫保持 entry 次序。
- pair 只順序掃 runs → PSRAM 順序寫（inverse8 實測 **1.872 ms**），唔再係 random 10.647 ms。
- run 數 ≈ `sel` 段數（500 組 × 1–3 段 ≈ 500–1,500），成本同「幾隨機」無關。
- 估 9,600 px：pair ≈1.9 ms、full（wave gen 2.0）≈3.9 ms → 50 fps 20%；15,808 px ≈3.1 ms。

**遷移（6 階段，逐步 host test 綠）**：map data-driven → 編譯器＋對拍舊 `scatter_offs`
→ pair 改讀 runs → job／值流 data-driven →（可選）PC 預編譯 `.pxlt` → 9,600／15,808 真機 probe。

**未做**：以上全部；`psram-service-pipeline.md` §6 已更正「500 條 run」的誤讀，
§2／§7 補上 16×600、37 slave／15,808 px 基準與 16 lane 的 18 ms（≈55 fps）數字。

### 7.173 2026-11-22（排版配對落地：data-driven map／mode ＋ dst 順序 run 表）

**依據**：[pixel-layout-pairing.md](pixel-layout-pairing.md) §7。把 §7.172 的設計做成代碼，
目標係「500 個 group × 16×600、任意 sel（反序／隔顆／重疊）」真正入到 production。

**做咗**：

| 層 | 改動 |
|---|---|
| map | `nc_px_map_t`／`nc_px_group_t` 改 pointer＋pool；新增 `nc_px_map_count()`／`nc_px_map_parse(pool)`（兩步、容量由檔案決定）；group／sel 唔再 16／8 上限 |
| mode | `nc_px_mode_t.entry` 改 pointer；`nc_px_mode_count()`／`nc_px_mode_parse(pool)`；條目唔再 8 上限 |
| inventory | `nc_px_hw_inv_t.base/px` 改 **uint32**（唔再 65,535 上限） |
| 新編譯器 | `nc_px_layout_build()`：group.sel → 有序全域 index（反序／隔顆／重疊照舊語義）→ range → **counting bucket 按 dst** → 合併 `{dst, src, count, job}` runs（O(px+n)，冇 qsort） |
| 配對 | `nc_px_layout_apply()`／`apply12()`：順序掃 runs 寫 canvas（PSRAM 友善）；舊 `nc_px_pair_apply` 保留 A/B |
| 值流 | `nc_px_aprog_t`：**按 asset 去重**（500 個 group 共用效果 → 唔重複算）；`nv = pixel_n`，取消 256 |
| pipeline | pair 建 layout、發佈 aprog；effect 每條值流一個 wave table／**雙 pool + ack**（pair 慢就等，唔撕裂）；pair 逐幀 `nc_px_layout_apply` |

**驗證**：

- 新 host test `tools/hosttest/pxLayout_test/`：
  - 單 group 連續鏈：新舊 path **逐 byte 相同**
  - 反序 `31:15:-1`：舊 path 整段丟棄 → 新 path 16 條 run（dst 16..31 ← src 15..0）
  - 隔顆 `::2`：舊 path 只取 4 顆 → 新 path 16 顆
  - 重疊寫：兩個 job 打同一批燈的 R／G，互不清走
  - **500 個 group、9,600 px、隨機段次序**：build **0.66–0.67 ms**、apply **0.03 ms**（host x86，3 次穩定）；
    run 覆蓋 9,600 顆、dst 非遞減、抽樣值正確
- `bash tools/hosttest/run_all.sh`：**21 套全綠**（新增 pxLayout_test）。
- 三塊 project 都建置成功：
  - Zero-Show：**688.7 KB**（0xac2a0，分區剩 55%）
  - Matrix-Show：**689.1 KB**（0xac470）
  - Matrix-EffectPerf：**679.1 KB**（0xa9c80）

**限制解除對照**（§7.172 的表）：

| 之前 | 現在 |
|---|---|
| group 16／sel 8／mode 條目 8 | 由檔案決定（pool；`NC_PX_GROUP_MAX` 只係壞檔健全性上限） |
| 反序整段丟棄 | 完整支援（dst 升序後可能拆成多條 run） |
| 隔顆只取 4 顆 | 完整支援 |
| 每 job 4 段 | 無段數限制（任意多 sel） |
| 值流 256 | `pixel_n` 無上限（pool 由 plan 計總長） |
| index 65,535／base+count 連續假設 | 32-bit per-pixel index，唔假設連續 |

**未做**：真機 probe（9,600／15,808 px，要上板）；PC 預編譯 `.pxlt`；
16 lane render（9,600 要 16 lane 才 ≈55 fps）；`pixel_n=9,600` 的 PSRAM 雙緩衝實測。

### 7.174 2026-11-22（記憶體修正：internal 靜態 62 KB → 0.8 KB；group id 16-bit）

**問題（用家指出）**：internal 總共只有 ~100 KB，唔可以一個任務食一半。
量 ELF 之後證實第一版 §7.173 有：

| 位置 | 大小 | 內容 |
|---|---:|---|
| `s_sets[2]` | 34,320 B | 兩份 aprog set（每份 32 × 536 B，含 16 段編譯 program） |
| `s_set` | 17,160 B | effect 的工作副本 |
| `s_content` | 10,644 B | pair 狀態（asset 表 8.4 KB ＋ 0xF06B 快照 2 KB） |
| **合計** | **~62 KB** | 佔 internal 六成 |

**修正**：

1. **aprog 集搬 PSRAM**：三份 set（2 發佈 ＋ 1 工作）改為 lazy `heap_caps_malloc(MALLOC_CAP_SPIRAM)`，
   用 claim flag 保證只配一次；真正留在 internal 的只有 wave table 同指標。
2. **asset 表（8.4 KB）、0xF06B 快照（2 KB）搬 PSRAM**：兩者都唔係每幀熱路徑
   （換場讀一次／主機 poll 才讀）。
3. **group id 由 uint8 → uint16**：500 組時 `id` 會超過 255，解析會回 `INVALID_ARG`
   （`nc_px_js_num(j, 255, …)`）；呢個是新增的 **JSON-level 測試**（500 組 map／mode 檔案
   → `nc_px_map_count`／`nc_px_map_parse` → `nc_px_layout_build`）抓出來的，唔是 struct 測試。

**修正後 ELF 實測（Zero-Show）**：

| symbol | 大小 |
|---|---:|
| `s_content`（pair） | **220 B** |
| `s_pub_frame` | 272 B |
| effect 指標／計數 | 280 B |
| `s_sets`／`s_set` | 4 B ＋ 4 B（指標） |
| **internal 靜態合計** | **~0.8 KB** |

- image：**678.5 KB**（0xa99e0，分區剩 56%），比修正前細 10 KB。
- wave table 仍在 internal heap（每效果 512 B；最多 8 KB），OOM 退 interpreter。
- 編譯暫存（~355 KB）只喺換場用，之後 free；runs／jobs／aprog／canvas／值流 pool 全部 PSRAM。

**驗證**：`run_all.sh` 21 套全綠；`pxLayout_test` 新增第 6 組
「500 組 map／mode JSON → parse → compile」，host **0.87 ms**（內含 JSON 解析）。
剩餘 internal（`h_int`）要上板量；目標是回到 64 px production 的 ~102 KB 以上。

**可選下一步**：runs 改 8 B（dst／src 用 uint16）放 internal（4–12 KB），省每幀 0.3–1 ms 的 PSRAM 讀取。

### 7.175 2026-11-22（真機驗證：layout 管線上板；8-bit／12-bit 數字）

**板**：Waveshare ESP32-S3-Zero（`/dev/cu.usbmodemB43A45AD52E41`，USB-Serial-JTAG）、
IDF 6.0.3、`app 637bc82c`（Zero-Show，三任務）。firmware 用 OTA 推（`tools/ota.py`，
114–135 KB/s）；esptool 直燒失敗（USB-JTAG 收唔到 reset）→ 本板之後用 OTA。

#### 7.175.1 上板先踩到：pair／effect 冇啟動

- 現象：`0xF071` 全 0、`0xF06B` 回 `nodata`；`status tasks` 見 `pair`／`effect`
  `started=0`、`loops=[]`。
- 原因：板上的 **`/config/tasks.json` 是舊 project 的檔案**（pair／effect
  `affinity:[0,0]`），開機時優先於 firmware 內嵌的 preset；`[0,0]` = 唔開 loop。
- 修正：用 WebMaster `PUT /api/file?path=/config/tasks.json` 上傳 project 版本
  （pair `[0,1]`、effect `[1,0]`、pixel `-1`）＋ `tools/show_upload.py` 上傳 `/pixel`，
  重開機後三任務正常。
- **運維注意**：換 project 時一定要同步 `/config/tasks.json`，否則「任務有登記、但唔跑」。

#### 7.175.2 Production（64 px、50 fps）

| 項目 | 數值 |
|---|---:|
| `h_int`（開機剩餘 internal） | **184,555 B（180 KB）** |
| `h_ps` | **1,998,656 B（1.9 MB）** |
| effect | avg **6 µs**、max 29 |
| pair | avg **42 µs**（apply 28／white 0／commit 12）、max 186 |
| effect→pair latency | 452 µs |
| render | **49.9 fps**、enc 357 µs、tx 16 µs |
| 0xF06B | 64 px、mode breathe、plan rebuild 4,845 µs |

對照 §7.169（舊 plan）：effect 8 µs、pair 35 µs、render 363 µs — 新 layout 只多 ~6 µs（64 px）。

#### 7.175.3 Layout 編譯／配對（0xF077，9,600 px，PSRAM canvas）

payload `[px:u16][groups:u16][variant:u8][reps:u8]`；variant 0 = 每組一段、1 = 每組兩段（跨區）。
`apply` 寫 8-bit canvas、`apply12` 寫 12-bit canvas（效果層仍然 12-bit）。

| groups | variant | runs | build | apply8 | apply12 |
|---:|---:|---:|---:|---:|---:|
| 100 | 0 | 100 | 32.4 ms | 3.17 ms | 5.39 ms |
| 500 | 0 | 500 | 39.2 ms | 3.73 ms | 5.59 ms |
| 1,000 | 0 | 1,000 | 48.0 ms | 4.17 ms | 5.82 ms |
| 100 | 1 | 200 | 32.2 ms | 3.28 ms | 5.48 ms |
| **500** | **1** | **1,000** | **40.0 ms** | **4.06 ms** | **5.87 ms** |
| 1,000 | 1 | 2,000 | 50.7 ms | 4.77 ms | 6.12 ms |

- **build 是換場一次**；optimize 前 500 組是 **65.4 ms**、1,000 組是 **162 ms**
  （每條目線性掃 group 名，O(entries×groups)，名字在 PSRAM）→ 加 name hash 後
  40／50.7 ms。固定成本 ~32 ms 是 PSRAM 上的暫存（counts／cursor／entries／runs ~350 KB）。
- **apply 每幀一次**：500 組 1,000 runs **3.7–4.1 ms**（8-bit）、**5.6–5.9 ms**（12-bit）。
  內圈已改「計數器回繞」避免 `% nv`（原本 3.7 ms，改完 4.1 ms → **唔係 modulo 瓶頸**，
  是 PSRAM 寫入頻寬：4 B/px × 9,600 = 38.4 KB，約 10–14 MB/s）。
- 12-bit 只慢 1.5–1.8×（唔再是 20×）：因為 dst 已經係升序，冇 random RMW。

#### 7.175.4 8-bit vs 12-bit（0xF069 重跑，同一顆板）

| 項目 | 數值 |
|---|---:|
| gen（interpreter／wave table） | 15.607 ms ／ **1.996 ms** |
| pair range12 | 4.883 ms |
| pair random12 | 19.967 ms |
| pair packed12 | 20.604 ms |
| pair random8（canvas internal） | 0.971 ms |
| pair inverse8／block8 | 0.930／0.968 ms |
| conv 12→8 | 3.425 ms |
| full range／random12／random8／cached8／inv8／blk8 | 24.174／37.878／16.629／**4.426**／3.647／3.689 ms |

結論同 §7.164–7.169 一致：**12-bit canvas 落 PSRAM + random 寫 = 20× 慢**；
dst 升序（runs／inverse）之後 9,600 px 的配對回到 **4 ms 級**。

#### 7.175.5 未做／可再省

- production pair 仍然係 `memset(canvas)` → apply → `memcpy` 去環：9,600 px 多 2 次 38.4 KB
  （約 4–6 ms）。可直接寫入環 payload + white mix 就地做。
- runs 16 B → 可壓到 8 B（dst／src uint16），減少 PSRAM 讀取。
- build 固定成本 ~32 ms：暫存改 uint16／分塊／部分放 internal。

### 7.176 2026-11-22（16×600 = 9,600 px 真機：production 三任務實測）

用家要求「測試 16×600，不是 64」。新增 project **`ESP32-S3-Zero-Show9600`**
（Same Zero board、GPIO1；`CONFIG_NETCORE_PIXEL_LEDS=9600`）＋ 501 組 map ＋ 三條 mode：

| mode | 內容 | 用途 |
|---|---|---|
| `full256` | 1 組全鏈 × `wave256`（pixel_n 256） | 典型 |
| `g500` | 500 組 × `wave256`（每組 18–22 px） | 真實排版 |
| `full9600` | 1 組全鏈 × `wave9600`（pixel_n 9,600、rgb 28,800 值） | 每顆一個波（極限） |

**上板先要修的（全部已修）**：

| 問題 | 修正 |
|---|---|
| `NC_PX_MAX_LEDS=2048` 擋住 9,600 → render 冇 lane（start_err=261） | 改 **16,384**；SPI codec 暫存獨立成 2,048（唔跟隨，避免 65 KB BSS） |
| prd 環 115 KB 放 internal → render `NO_MEM`（start_err=257） | 新 Kconfig **`NETCORE_PIXEL_RING_PSRAM`**（build-time 固定政策）；9600 project 開 y |
| mock 後端冇 bind 環（`m->q=NULL`）→ 永遠 starved | `bind_lanes()` 對 mock 呼叫 `nc_px_backend_mock_bind()` |
| pair 靠「名入面有 prd」揀環；i80 起唔到時餵錯環 | 新增 `nc_render_first_ring()`，pair 跟 render 實際綁到的那條 |
| map／mode 檔 >8 KB 讀唔到（`SCAN_FILE_MAX`） | `read_all()` 先問大小再配（上限 256 KB） |
| 上傳工具限制（16 組／8 條目／id 255、寫死 white80／color） | `tools/show_upload.py` 改成 data-driven（65535 組／條目、全部 modes/*.json） |
| 舊 mode 檔同名 id 衝突（9600 的 mode 與 64 px 的 mode 撞 id）→ 64 px 內容被拒 | 換 project 時要清 `/pixel/modes` 舊檔（已在流程記錄） |

**9,600 px production（render = mock，令 pair 可以 50 fps 跑）**：

| mode | effect | pair | ├ apply | └ commit | render |
|---|---:|---:|---:|---:|---:|
| full256 | **42 µs** | **9.69 ms** | 5.17 ms | 4.51 ms | 50.0 fps |
| g500（500 組） | **39 µs** | **9.65 ms** | 5.17 ms | 4.49 ms | 50.0 fps |
| full9600（28,800 值） | **365 µs** | **10.25 ms** | 5.88 ms | 4.37 ms | 50.0 fps |

- `h_int` **199,395 B**、`h_ps` **1,519,256 B**（環 115 KB ＋ canvas 38.4 KB 都在 PSRAM）。
- **9,600 px／50 fps 的 CPU 預算**：pair ≈9.7–10.3 ms（48–51%）＋ effect 0.04–0.37 ms，
  仍然在 20 ms 內；但 `apply`（5.2–5.9 ms）同 `commit`（4.4 ms）兩筆就佔了大半。
- 對照 §7.175：64 px 是 effect 5 µs、pair 43 µs — 放大 150× 後的比例合理
  （9,600/64 = 150；pair 43 µs × 150 ≈ 6.5 ms，實測 9.7 ms，多出的部分是 PSRAM 寫入）。

**Render（真 I80）在 9,600 px 未可行**：I80 packed 波形 = `px × lane_bytes × bit_cells × 8`
≈ **10 MB**（2 MB PSRAM 放唔落）→ i80 後端起唔到，所以今次用 mock 量 CPU。
16×600 要真出燈，須改 packing（streaming／tile／減少 lane 組緩衝）＋ 16 lane（每 lane 600 px，
物理 18 ms/幀 ≈55 fps）；單 lane 9,600 px 本身是 288 ms/幀（3.47 fps）。

**工具**：`tools/layout_bench.py`（0xF077）、`tools/show_upload.py`（已支援 >16 組）；
9600 project 在 `ports/project/S3/ESP32-S3-Zero-Show9600/`。

### 7.177 2026-11-22（拆掉固定上限；改成「先計算、由配置回答」）

用家指示：**唔好設定 `NC_PX_MAX_LEDS=2048` 呢類上限**；要先計算（因為板上有其他任務），
先令系統按實際配置＋實際記憶體回答。

**拆掉的上限**：

| 之前 | 之後 |
|---|---|
| `NC_PX_MAX_LEDS=16384`（ring／render／engine 都靠它擋） | **移除**；px 由 `CONFIG_NETCORE_PIXEL_LEDS` 決定，環放唔放得落由 region 大小／配置成敗回答 |
| `NC_PX_UNITS_MAX = NC_PX_MAX_LEDS×8×8`（i80 一幀 bytes 上限） | **移除**；只檢查 `units != 0`，真正的上限是配置出來的 DMA 槽 |
| SPI codec 暫存 `NC_PX_MAX_LEDS×4` | 已獨立成 2,048×4+16（SPI 只服務小鏈；I80 唔受影響） |
| 測試／bench 內的 clamp | 移除；bench 由 payload 決定 px |

**改成「先計算」：新增預算 log（由實際配置算，唔猜）**

- `i80_out`：`預算：px=… lanes=… bus=…-bit → packed X B × 8、DMA 槽 Y B × slots`
- `pair`：`pair 記憶體：canvas … 值流 … runs … jobs … aprog …`
- `0xF071` 把 pair 拆成 **clear／apply／commit**（以前 memset 混入 apply）。

**16×600 的計算（ws2812、3 bit-cells／bit、8-bit bus）**

| 項目 | 公式 | 9,600 px 單 lane | 600 px／lane（16 lane 的每條） |
|---|---|---:|---:|
| DMA 槽 | `(px×3×8×3 + 200) B` | **691.4 KB** | **43.4 KB** |
| DMA 總額（3 格） | ×3 | **2.07 MB（internal，不可能）** | **130 KB（internal，可以）** |
| packed 波形 | `px×3×3 B ×8` | 691.2 KB（PSRAM） | 43.2 KB（PSRAM） |
| prd 環 | `px×4×slots` | 115.2 KB（PSRAM） | 7.2 KB（PSRAM） |
| pair canvas | `px×4` | 38.4 KB（PSRAM） | 38.4 KB（全鏈合計） |

⇒ **16×600 應該設定成 16 lane × 600 px，不是 1 lane × 9,600 px**：DMA 由 2.07 MB 降到 130 KB，
才放得入 internal（實測開機剩 199 KB）。單 lane 9,600 px 唔只是慢，是 **DMA 記憶體上不可能**。

**9,600 px production 實測（`ESP32-S3-Zero-Show9600`，render=mock 令 pair 可 50 fps）**

| mode | effect | pair | ├ clear | ├ apply | └ commit | fps |
|---|---:|---:|---:|---:|---:|---:|
| full256（256 值） | 39–42 µs | 9.64 ms | 2.03 ms | 3.13 ms | 4.47 ms | 50.0 |
| g500（500 組） | 39 µs | 9.65–9.68 ms | 2.04 ms | 3.15 ms | 4.49 ms | 50.0 |
| full9600（9,600 值） | **1.14 ms**（log 實測；stats 平均 0.65 ms 含切換前） | 9.7–10.8 ms | 2.05 ms | 3.15 ms | 4.48 ms | 49.9 |

- `h_int` **199,331 B**（最大連續 126,976）、`h_ps` **1.52–1.69 MB**。
- pair 的三段：**clear 2.0 ms（38.4 KB memset）＋ apply 3.15 ms ＋ commit 4.47 ms**；
  即 9,600 px 的固定成本約 **9.6 ms（48% of 20 ms）**。
- 量測注意：切 mode 之後要等 3–4 s 再 `0xF075`／`0xF071`（layout rebuild ~40 ms ＋排程），
  否則會讀到切換中的 0 值。

**未做**：I80 packed／DMA 改成 tile（例如 600 px 一塊）令單 bus 可以出 9,600；
16 lane 的實際接線與 pin map；把 clear 併入 apply（直接寫環）省 2.0 + 4.47 ms。

### 7.178 2026-11-22（原則落地：無隱藏上限；超出能力要講清楚）

用家原則：**用戶要能按自己想法執行；冇隱藏神奇限制；超出能力就讓用戶知道發生什麼事。**

**做咗（診斷先行）**：

1. **移除固定上限**：`NC_PX_MAX_LEDS`、`NC_PX_UNITS_MAX` 全部刪；px／一幀 bytes 由設定同
   實際配置回答（§7.177）。
2. **新指令 `0xF079 PIXDIAG`（回 0xF07A）**：一次過答：
   `px / slots / ring_b / canvas_b / vals_b / runs_b / jobs / runs / naprog / skipped`
   ＋ **skip 原因分佈**（no_asset／no_group／bad_write／empty／asset_full／prog／oom）
   ＋ `free_int`／`free_ps` ＋ render 每條 lane（be／ring／px／seq／fill）。
   用戶睇一次就知「我要嘅 px 要幾多記憶體、而家有幾多、邊條 lane 冇起」。
3. **layout 跳過唔再靜靜**：七類原因逐項計數，pair log 會列出「effect 唔存在 X、group 唔存在 Y、…」。
4. **i80 配置失敗講數**：`packed 波形緩衝（X B × 8 = Y B）配置失敗（固定 PSRAM；free internal …、free PSRAM …）`。
5. **lane 停用講原因**：`lane N 停用：後端 i80 起唔到／環 i80.prd 未登記`。
6. `0xF071` 拆 `clear／apply／commit`，唔再把 memset 混入 apply。

**實機示例（同一個指令、兩個配置）**：

64 px（production）：`ring_b=768、canvas_b=256、free_int=184,427、free_ps=1,998,656、
lanes=[i80, mock]、fps=49.9`。

9,600 px（`Show9600`）：`px=9600、ring_b=115,200、canvas_b=38,400、free_int=199,251、
free_ps=1,519,256、lanes=[mock]` —— **i80 唔喺 lanes 入面**，即係「超出能力」，
而同一個畫面已經有 free_int／free_ps 可以對照。

**能力計算（16×600）**：DMA 槽 = `(px×3×8×3 + 200) B`。
1 lane × 9,600 px = **691.4 KB/槽 × 3 = 2.07 MB**（internal 不可能）；
16 lane × 600 px = **43.4 KB/槽 × 3 = 130 KB**（可以）。所以 16×600 要設定成
**16 lane × 600 px**，唔是 1 lane × 9,600 px；呢個結論而家可以由 PIXDIAG 直接驗證。

### 7.179 2026-11-22（用家澄清：9,600 一直係 16×600；只測效果層／配對層）

用家指正：**9,600 一直指 16 條線 × 每條 600 顆**，唔係「一條線 9,600 顆」。
分層責任：效果層只決定「有幾多像素」；硬件層才負責分開每條線。
每條線 **絕對不超過 600（上限 666.6）**，因為 600 是 50 FPS 留餘量的設定。
硬件層測試已完成、剛好滿足；現在只測**效果層＋配對層**。

**用語對照（之後文件／回覆統一用左邊）**

| 用家字眼 | 之前我寫的技術字眼 |
|---|---|
| 效果層 | effect task／nc_px_layout 之前的值流 |
| 配對層 | pair task／apply／commit |
| 硬件層 | render task／I80／lane |
| 一條線 | lane |
| 清畫布 | memset(canvas) |
| 交去硬件層 | commit（複製去環） |
| 內部記憶體 | internal（晶片內建，快、細） |
| 外掛記憶體 | PSRAM（慢少少、大，2 MB） |
| 直接搬運 | DMA（硬件自己搬，唔用 CPU） |
| 連續一段 | run |

**16×600 的效果層／配對層實測（9,600 個像素）**

| 層 | 工作 | 每格時間 |
|---|---|---:|
| 效果層 | 一個效果 256 個值 | **39 µs** |
| 效果層 | 每顆燈一個值（9,600 個） | **1.14 ms** |
| 配對層 | 清畫布 | 2.0 ms |
| 配對層 | 寫入 9,600 個位置（500 個組合都一樣） | 3.2 ms |
| 配對層 | 交去硬件層 | 4.5 ms |
| **效果＋配對** | | **9.7–10.8 ms（20 ms 的 48–54%）** |
| 硬件層（已驗證） | 16 條線 × 600 顆，每條 18 ms（≈55 FPS） | 同 CPU 重疊 |

### 7.180 2026-11-22（固定種子重測：完全隨機 vs 500 組；8 位 vs 12 位）

用家要求重測清楚（之前數字有出入，可能是隨機或測試問題）。做法：
`0xF077` 用**固定種子**排列（重跑會得到同一組落點），每組獨立跑 **3 次 × 每次 5 幀**，
報 min/median/max。三次差異 **< 0.3%**，所以之前的出入是「配置／狀態不同」，
不是隨機噪聲。

| 排列 | 段數 | 建立（換場一次） | 8 位畫布 | 12 位畫布 |
|---|---:|---:|---:|---:|
| **完全隨機**（每顆獨立落點） | 9,598 | **137.0 ms** | **12.28 ms** | **14.80 ms** |
| 500 組（每組兩段） | 1,000 | 40.0 ms | 4.06 ms | 5.85 ms |
| 500 組（每組一段） | 500 | 39.0 ms | 3.73 ms | 5.59 ms |

（9,600 像素、值流 64 個；min/median/max 差距 ≤ 0.3%）

**加上 production 的另外兩段（清畫布 2.0 ms、交去硬件層 4.5 ms）後的配對層總數**：

| 情況 | 清＋寫＋交 | 20 ms 預算 |
|---|---:|---:|
| 500 組、8 位 | 2.0 + 3.7 + 4.5 = **10.2 ms** | 51% |
| 完全隨機、8 位 | 2.0 + 12.3 + 4.5 = **18.8 ms** | **94%** |
| 完全隨機、12 位 | 4.0 + 14.8 + 3.4（轉 8 位）+ 4.5 ≈ **26.7 ms** | **>100%（不可行）** |

**判讀**：

1. 完全隨機不是「量不到」，是**每顆都要換一次段**（9,598 段 × 1 顆），
   寫入位址跳；8 位仍可（94%），12 位隨機已經超標。
2. 真實 500 組（1,000 段）只需 3.7–4.1 ms；**段數**才是配對層的成本來源，
   不是像素數。
3. 效果層：256 個值 39 µs；每顆一個值（9,600 個）1.14 ms。效果層本身不受排列影響。
4. 「12 位」是指配對層保留 12-bit 畫布（給未來 16-bit 燈）；效果層本身永遠輸出 12-bit。

**可重現**：`python3 tools/layout_bench.py --port <PORT> --all`（variant 0/1/2）。

### 7.181 2026-11-22（「換場一次」＝建立一次；組合通常播 5–10 分鐘）

用家澄清：「完全隨機」是指**一個完全隨機的組合**，但同一個組合通常會維持 5–10 分鐘。
問：之前講「換場一次」是否代表只需做一次、之後不用再做？——**是。**

**建立（組合編譯）何時做**：切 mode（0xF06D）、reload `/pixel`（0xF06F）、
自動播放換下一個組合（registry `maxF` 到）、重開機。同一組合播放期間**不會重建**。

**真機驗證（64 px，同一 mode 連續 20 秒）**：
`pair_n 203,382 → 204,408（+1,026 格，≈51 格／秒）`、`apply avg 26 µs 不變`、
`plan rebuild 4,855 µs（開機一次，之後不變）`。

**把建立成本攤到每格**（完全隨機 9,598 段 = 最壞情況；500 組 = 用家的隨機組合）：

| 情況 | 建立一次 | 攤到每格（5 分鐘 15,000 格） | 每格總計 | 20 ms 佔用 |
|---|---:|---:|---:|---:|
| 完全隨機（每顆獨立落點） | 137 ms | 0.009 ms | 18.8 ms | 94% |
| 500 組（1,000 段） | 40 ms | 0.003 ms | 10.2 ms | 51% |

⇒ 只要組合維持 5–10 分鐘，建立成本可以完全忽略；**每格只有清＋寫＋交**。

**用語更正**：「完全隨機組合」在我們的量測有兩個層次——
（a）500 個組合、組內連續、組間隨機（用家的情況）→ 1,000 段、3.7–4.1 ms；
（b）每顆燈都獨立一段（9,598 段）→ 12.3 ms，是刻意的最壞情況，不是日常。

### 7.182 2026-11-22（組合永久快取；10-bit 抖動計算）

**A. 組合快取（取代「攤分」）**

用家指正：唔可以用攤分邏輯——每個組合時間唔同，做同步時不可控。所以改成**永久儲存**：
同一組合只建立一次，寫成檔案；下次直接讀（時間固定，只取決於檔案大小）。

- 檔案：`/data/cache/<key>.pxlt`（**每個組合一個**；key = mode 內容 hash ＋ map 內容 hash
  ＋ px ＋ 格式版本，FNV/CRC 校驗）。
- 內容一改或 px 一改 → key 唔夾 → 自動重建並覆寫（唔會誤用舊組合）。
- 格式自描述：header（magic/ver/key/px/各表長度/crc）＋ 效果（名稱、值流長度、已編譯 program）
  ＋ 條目 ＋ 連續段；讀取時用 asset 名稱指回真實效果。
- 讀取失敗（檔案唔存在／版本／CRC／效果唔存在）→ 重建，唔會靜默用錯。

**實測（9,600 px = 16×600）**：

| 組合 | 無快取（重建） | 有快取（讀取） |
|---|---:|---:|
| 500 組（500 條目、500 段） | **550 ms**（含寫入快取） | **10.2 ms**（10,197 µs） |
| 單組（1 條目、1 段） | — | 3.6–4.1 ms |
| 64 px（1 條目） | — | 4.6 ms |

- 純建立（bench、無檔案寫入、無其他任務競爭）：500 組 39–40 ms。
- 所以「第一次 550 ms」主要不是建立，是 **寫入 FAT 快取**（待加分段量測確認）；
  但用家要的「下次直接讀」已達到：**10 ms，且與組合複雜度無關**。

**B. 10-bit 抖動（4 個子幀）計算**

目標 8-bit → 10-bit＝多 4 倍，用 4 個子幀（時間抖動）；每個子幀仍是 8-bit 畫布（大小不變）。

- 每條線送一個子幀：600 × 24 bit ÷ 800 kHz = **18 ms**；4 個子幀 = **72 ms／視覺幀 → 13.9 fps**。
- 要 50 fps（20 ms／視覺幀）：每子幀 ≤ 5 ms → 每條線 ≤ **166 顆**
  （公式：px ≤ 20 ms × 800 kHz ÷ (24 × 4)）。
- 9,600 像素若每條線 166 顆 → 需要 **約 58 條線**。
- CPU：效果層算一次（39 µs–1.14 ms）；配對層要寫 4 份（500 組：4 × 3.7 ≈ 14.8 ms，
  再加清畫布／交硬件層）。
- 緩衝：每個子幀 38.4 KB（不變）；一次過做 4 份 = 153.6 KB（PSRAM），或逐份重用。
- 環：4 格 = 153.6 KB（目前 3 格 = 115.2 KB）。

**結論**：4 子幀 10-bit、50 fps、每條線 600 顆，三者不可兼得；要揀
（a）降 fps 到 13.9、（b）每條線減到 ≤166 顆（多線）、或（c）改用空間抖動（不加時間、犧牲解像度）。

### 7.183 2026-11-22（完全隨機的代價；4 子幀抖動的逐幀數據）

同一支 `0xF077`、9,600 像素（16×600）、固定種子、每個配置 3 次 × 5 幀（min/median/max）。

**配對層寫入（不含清畫布／交硬件層）**

| 排列 | 段數 | 建立 | 8 位畫布 | 12 位畫布 |
|---|---:|---:|---:|---:|
| 基準：1 條連續鏈 | 1 | 38.2 ms | **2.98 ms** | 5.31 ms |
| 500 組（每組兩段） | 1,000 | 40.0 ms | **4.06 ms** | 5.85 ms |
| 完全隨機 | 9,598 | 137.1 ms | **12.29 ms** | 14.78 ms |

**相對倍數（8 位）**：

| 比較 | 倍數 |
|---|---:|
| 500 組 vs 基準 | **1.36×（+36%）** |
| 完全隨機 vs 500 組 | **3.03×（+203%）** |
| 完全隨機 vs 基準 | **4.13×（+313%）** |

12 位：500 組 1.10×、完全隨機 2.78×（相對基準）。

**加上清畫布（2.0 ms）＋交硬件層（4.5 ms）後的每格總數**：

| 排列 | 8 位 | 20 ms 佔用 | 12 位 | 20 ms 佔用 |
|---|---:|---:|---:|---:|
| 基準 | 9.5 ms | 48% | 15.2 ms | 76% |
| 500 組 | **10.6 ms** | 53% | 16.3 ms | 82% |
| 完全隨機 | **18.8 ms** | **94%** | 26.7 ms | **>100%** |

**4 子幀抖動（10-bit；每子幀仍是 8-bit 畫布）**

同一份 500 組排列，逐個子幀量（每子幀 = 清畫布 ＋ 寫入 ＋ 交硬件層）：

| 子幀 | 時間 |
|---|---:|
| 第 1 | 10.29 ms |
| 第 2 | 10.68 ms |
| 第 3 | 10.64 ms |
| 第 4 | 10.68 ms |
| **合計** | **42.28 ms** |

- **冇下降趨勢**：4 個子幀都是 ~10.3–10.7 ms（第 1 個略快是快取冷熱差），總數就是 4×。
- 「一次過生成 4 幀」不會令平均延遲變好：
  - 批次生成：第 1 幀 10.3 ms、第 4 幀 42.3 ms → 平均 **(10.3+21.3+31.9+42.7)/4 ≈ 26.5 ms**；
  - 邊生成邊送（pipeline）：每個子幀延遲 ≈ 10.6 ms，但送燈每子幀 18 ms，仍然 **72 ms／視覺幀 → 13.9 fps**。
- CPU 每子幀 10.6 ms **細過**送燈 18 ms，所以抖動時 CPU 不是瓶頸，**總線才是**。

### 7.184 2026-11-22（完全隨機值唔值得做永久表？— 結論：唔值得，已自動跳過）

用家問：完全隨機加永久表 vs 舊做法（每次重建），如果冇優勢就唔做。

**逐項數（9,600 像素）**：

| 項目 | 完全隨機 | 500 組 | 1 組 |
|---|---:|---:|---:|
| 建立（bench，無競爭） | **137 ms** | 40 ms | 38 ms |
| 表大小 | **≈231 KB**（prog 0.5 ＋條目 76.8 ＋段 153.6） | ≈12.5 KB | ≈0.6 KB |
| 讀表（實測／推算） | **≈120–190 ms（推算）** | **10.2 ms（實測）** | 3.6–4.1 ms（實測） |
| 結論 | **冇優勢（讀≈建）** | 快 4–55× | 快 10× |

- 讀表推算基礎：0.6 KB → 3.6 ms、12.5 KB → 10.2 ms（固定開銷 ~3.5 ms、之後 ~0.5 ms/KB）。
- 完全隨機的表 231 KB，讀一次 ≈ 120–190 ms，同重建 137 ms 同級；而且存表要多寫 231 KB、
  讀表要多一份 231 KB 暫存（bench 實測時觸發 OOM／重啟）。
- 所以：**完全隨機唔存快取**（用家原則：冇優勢就唔做）。

**已實作**：`nc_px_layout_cache_bytes()`；pair 只在表 ≤ **32 KB** 時存快取，
超過就 log「快取表太大（>32 KB）→ 唔存（讀表同重建差不多）」，下次直接重建。

**保留快取的範圍**：500 組（12.5 KB）→ 讀 10.2 ms（板上第一次 550 ms，含寫入）；
單組（0.6 KB）→ 讀 3.6–4.1 ms。呢兩個情況快取有明確優勢。

### 7.185 2026-11-22（兩條路線的實測數據：開機預建表；配對搬入效果層）

**A. 開機預建組合表（你定義的流程）**

實測（9,600 px、500 組的 mode，刪掉快取後第一次切換）：

| 步驟 | 時間 |
|---|---:|
| 建立組合（build） | **38 ms** |
| 寫入快取（FAT，0.6–12.5 KB 都一樣） | **265 ms** |
| 之後切換（讀快取） | **10 ms**（500 組）／3.6–4.1 ms（單組） |

⇒ 每個「缺少的組合」在第一次要 **≈300 ms**（38 建立 ＋ 265 寫檔）。
開機預建 N 個缺的組合 ≈ **N × 0.3 s**（只有第一次／內容改過才付），之後每次切換 **10 ms**。

| 缺幾個 | 開機多付 |
|---:|---:|
| 1 | 0.3 s |
| 4 | 1.2 s |
| 8 | 2.4 s |
| 16 | 4.9 s |

**B. 配對搬入效果層（配對層只留抖動）**

同一份 500 組排列、9,600 px，實測三種寫法（min of 5）：

| 寫法 | 時間 | 相對現況 |
|---|---:|---:|
| 現況：清畫布 ＋ 寫畫布 ＋ 複製去交貨區 | **7.67 ms** | — |
| 合併：直接寫交貨區（仍然清畫布） | **3.52 ms** | **省 4.15 ms（54%）** |
| 合併：直接寫交貨區（全覆蓋，唔清） | **1.36 ms** | **省 6.31 ms（82%）** |
| 4 個子幀（抖動）直接寫 | **13.8 ms** | 每子幀 3.5 ms |

- 效果層本身算值 39 µs（256 值）／1.14 ms（9,600 值），搬入去幾乎免費。
- 所以「配對搬入效果層」的真正價值是**刪掉『交去硬件層』那次複製（4.15 ms）**，
  如果組合覆蓋全部像素，連清畫布都可以省（再多 2.2 ms）。
- 抖動仍然要 4 個子幀：CPU 13.8 ms（可以），但送燈 4×18 ms = 72 ms → 13.9 fps。

### 7.186 2026-11-22（抖動批次：一次掃表寫 4 份 vs 掃 4 次）

用家觀察：完全隨機時每幀都要處理隨機組合表；抖動要 4 個子幀，理應「一次過」會快一點。
**量測證實：完全隨機時快 48%。**

| 排列 | 段數 | 4 次獨立掃表 | 一次掃表寫 4 份 | 節省 |
|---|---:|---:|---:|---:|
| 500 組 | 500 | 17.54 ms | 16.54 ms | **1.0 ms（5%）** |
| **完全隨機** | 9,598 | **59.65 ms** | **30.70 ms** | **28.95 ms（48%）** |

- 原因：完全隨機的組合表 **153.6 KB**（9,598 段 × 16 B），掃 4 次＝讀 614 KB；
  一次掃表只讀 153.6 KB，其餘是 4 份輸出寫入（4 × 38.4 KB）。
- 500 組的表只 8 KB，重讀成本細，所以批次幾乎冇分別（5%）。
- 就算批次，4 子幀仍然係 30.7 ms CPU（> 20 ms 預算）＋ 72 ms 送燈（13.9 fps）。

**結論**：如果做抖動，**一定要一次掃表同時寫 4 份**（尤其完全隨機）；但抖動的牆仍然是送燈時間。

### 7.187 2026-11-22（抖動的正確配置：150 × 16 = 2,400 px）

用家指出：抖動 4 倍，每條線的長度也要減 4 倍 → **150 顆 × 16 條線 = 2,400 像素**。

**2,400 像素實測（500 組）**：

| 項目 | 時間 |
|---|---:|
| 建立組合 | 17.9 ms |
| 配對寫入（8 位） | **0.84 ms**（1,000 段） |
| 配對寫入（12 位） | 0.88 ms |
| 完全隨機（2,395 段） | 2.69 ms |
| 4 子幀批次（一次掃表） | **3.54 ms** |
| 4 子幀批次（掃 4 次） | 4.14 ms |

**送燈（每條線 150 顆、800 kHz）**：150 × 24 bit ÷ 800 kHz = **4.5 ms／子幀**；
4 個子幀 = **18 ms／視覺幀 → 55.5 fps（50 fps 有餘）**。

**關鍵洞見：總線頻寬一樣**

| 配置 | 每視覺幀送出 | 送燈時間 | 位深 | 解像度 |
|---|---|---:|---:|---:|
| 600 × 16、1 幀 | 9,600 顆 | 18 ms | 8 | 9,600 |
| **150 × 16、4 幀** | 4 × 2,400 = 9,600 顆 | **18 ms** | **10** | **2,400** |
| 600 × 16、4 幀 | 4 × 9,600 = 38,400 顆 | 72 ms | 10 | 9,600 |

⇒ 抖動不是「多花時間」，而是**用解像度換位深**（同樣 18 ms 送 9,600 顆，只是分成 4 幀）。

**2,400 px 的記憶體**：DMA 槽 11,000 B × 3 = 33 KB（internal）；packed 10.8 KB；
環 4 格 = 38.4 KB；畫布 4 份 = 38.4 KB；組合表 8 KB（讀快取 ~5 ms）。

### 7.188 2026-11-22（兩邊都做完全隨機：8-bit 9,600 vs 10-bit 2,400）

測試環境確認後重跑，**兩邊都用完全隨機**（固定種子）：
8-bit → 16 × 600 = 9,600 px（9,598 段）；10-bit → 16 × 150 = 2,400 px（2,395 段）。

| 項目 | 8-bit 9,600 px | 10-bit 2,400 px |
|---|---:|---:|
| 組合建立（隨機） | **137.0 ms** | **22.6 ms** |
| 掃描寫入（單幀） | 12.28 ms | 2.69 ms |
| 直接寫（清＋寫，唔複製） | **14.75 ms** | **2.60 ms** |
| 4 子幀（掃 4 次） | 59.67 ms | 12.23 ms |
| **4 子幀（一次掃表寫 4 份）** | 30.70 ms | **6.30 ms** |
| 送燈（每視覺幀） | 18 ms | 18 ms（4 × 4.5） |
| 視覺 fps | 50 | 50（子幀 200 Hz） |

**判讀**：

1. 完全隨機時，**10-bit 2,400 px 的 CPU 反而低**（6.30 ms vs 14.75 ms）：
   雖然要寫 4 份，但組合表只有 38 KB（2,395 段），而 9,600 px 是 153.6 KB（9,598 段）。
   → 隨機懲罰主要來自**表的大小**，不是像素數。
2. 兩邊送燈都是 18 ms／視覺幀（9,600 顆 × 24 bit），所以 50 fps 都成立。
3. 抖動一定要「一次掃表寫 4 份」：2,400 px 由 12.23 → **6.30 ms（省 48%）**；
   9,600 px 由 59.67 → 30.70 ms（同樣省 48%）。
4. 建立成本：137 ms vs 22.6 ms（10-bit 配置細 4 倍，重建都便宜 6 倍）。

### 7.190 2026-11-22（優化：唔清畫布、零拷貝；用詞更正）

用家指出兩點：
1. 全覆蓋時唔需要清畫布；2. 「交給硬件」用詞錯——硬件係直接讀同一個緩衝區（零拷貝）。

**實測（min of 5，融合版：抖動併入配對寫入）**：

| 配置 | 現況（清＋寫＋複製） | 清＋寫 | **只寫（唔清、零拷貝）** |
|---|---:|---:|---:|
| 9,600 px、500 組 | 7.71 ms | 3.52 ms | **1.36 ms** |
| 9,600 px、完全隨機 | 18.79 ms | 14.78 ms | **12.29 ms** |
| 2,400 px、500 組 | 0.77 ms | 0.43 ms | **0.42 ms** |
| 2,400 px、完全隨機 | 3.44 ms | 2.60 ms | **2.62 ms** |

**10-bit（4 子幀、一次掃表）**：

| 配置 | 有清 | **唔清（全覆蓋）** |
|---|---:|---:|
| 9,600 px、500 組 | 16.38 ms | **5.96 ms** |
| 9,600 px、完全隨機 | 30.45 ms | **20.04 ms** |
| 2,400 px、500 組 | 3.48 ms | **0.95 ms** |
| 2,400 px、完全隨機 | 6.21 ms | **4.63 ms** |

**結論**：

1. **清畫布**只在「新一幀冇覆蓋全部像素」時才需要。建立組合時計
   `Σ run.count == px` → 全覆蓋 → 跳過清；否則只清未覆蓋的部分（換場時一次）。
   9,600 px 的清畫布成本 2.2 ms；2,400 px 只 0.1 ms。
2. **零拷貝**：配對層直接寫入硬件讀取的那個緩衝區（環的槽），冇「交」這個步驟。
   刪掉「畫布 → 環」複製，9,600 px 省 **4.15 ms**。
3. 優化後每格：8-bit 9,600（500 組）**1.36 ms**、隨機 **12.29 ms**；
   10-bit 2,400（4 子幀）500 組 **0.95 ms**、隨機 **4.63 ms**。送燈仍然 18 ms。

### 7.193 2026-11-23（16×600 各部件時間總表；加入 I80 波形合成／推送）

用家要求把**硬件推送**與 **I80 波形合成**也納入；圖：`docs/assets/pixel-pairing/parts-16x600.png`。

| 部件 | 時間（9,600 顆） | 出處 |
|---|---:|---|
| 效果層（256 值） | **0.039 ms** | §7.176 |
| 效果層（每顆一值） | **1.14 ms** | §7.186 |
| 抖動層（12→8） | **3.43 ms** | §7.175.4 conv |
| 配對層（500 組、1,000 段） | **4.06 ms** | §7.183 |
| 配對層（完全隨機、9,598 段） | **12.29 ms** | §7.183 |
| 清畫布（現況、將刪） | **2.0 ms** | §7.177 |
| 複製去環（現況、將刪） | **4.5 ms** | §7.177 |
| **I80 波形合成** | **19.44 ms**（pack 8.2 ＋ merge 11.3） | §7.122（0xF062） |
| **推送（CPU 提交 86.8 KB msync）** | **1.16 ms** | §7.123 |
| 物理送燈（16 條線 × 600 顆、800 kHz） | **18 ms**（同 CPU 重疊） | 計算 |
| 真 I80 frame | **37.9–39.6 ms → 33–34 fps** | §7.123 |

**判讀**：

1. mock 管線（只 effect／pair）10.2 ms → 50 fps；但**真 I80 的牆是波形合成 19.4 ms**。
2. 硬件層每格已 20.6 ms（合成 19.4 ＋ 推送 1.2）＝ **20 ms 預算的 103%**，
   加上效果／配對 ≈16 ms → frame 38 ms、33–34 fps（§7.123 同時觸發 Task WDT）。
3. 所以 16×600 要 50 fps，下一步不是優化配對，而是**砍波形合成**：
   pack（8.2 ms，逐 lane 位元組轉置）與 merge（11.3 ms，8 lane 合併）都要重做
   （例如 LUT/byte-shuffle、per-lane group 分開打包、減少合併次數）。

> **2026-12-02 已作廢**：這一節的「波形合成 19.4 ms」是**軟件** pack＋merge 路線的成本。
> 之後改成 16-bit 並排直驅（LCD_CAM＋AHB GDMA，見 [lcdcam-direct-driver-plan.md](lcdcam-direct-driver-plan.md)），
> 波形不再由 CPU 合成 → 這一堵牆不存在。真機現在：`enc_us` 12.3–15.5 ms（寫 PSRAM DMA 槽）、
> DMA 線路 17.36 ms、幀率 46.7–50.9。圖 `parts-16x600.png` 只剩歷史價值。

### 7.194 2026-11-23（正弦收斂：引擎只剩一個 `nc_px_engine_sin_lin()`）

用家指示：**唔要再留幾個「伏人」的方法，次次都要重新解釋** —— 直接只留一個（混合正弦）。

**刪除**（`sw/pixel/engine/nc_px_engine_tables.c`）：

| 刪除的函數 | 表 | 之前誰用 |
|---|---|---|
| `nc_px_engine_sin()` | 1024 點 Q15 查表，2 KB | 內建效果（BREATH／WAVE） |
| `nc_px_engine_sin_q12()` | 0（MP 多項式） | DATA program（MATH_NOW／SQUARE／PULSE_WAVE） |

**保留**：`nc_px_engine_sin_lin()`（256 錨點＋線性插值，514 B）＝ **唯一**正弦。

**改咗嘅 call site**

| 位置 | 之前 | 之後 |
|---|---|---|
| `nc_px_engine_program.c`（12-bit 波） | `sin_q12(ph)` | `sin_lin(ph)` |
| `nc_effect_breath.c` | `sin(ph & 1023)`（Q15） | `((int32_t)sin_lin((ph & 1023) << 6) - 2048) << 4` |
| `nc_effect_wave.c`（×2） | 同上 | 同上，再 `<<2`／`<<3`（等價縮放，保持原 Q15 單位） |

**代價（要知）**：DATA program **唔再同 MicroPython 位元級一致**（MP 用多項式）。這是刻意的取捨：
精度 0.72 LSB（sin_lin）vs 3.74 LSB（多項式）。副作用：`pxProgram_test` 的波表指紋／取樣期望值、
以及 `pxEngine_test` 的 golden（WAVE／BREATH 的 sine 變了）都要重影 —— **本機冇 host 編譯器**
（`gcc` 缺 `cc1`、無 MSVC），所以今次未跑、未重影；有編譯器的機器跑一次 `--update` 即可。

**量測（板上，2026-11-23，S3 240 MHz、SuperMini）**

| 項目 | 舊（sin_q12） | 新（sin_lin） |
|---|---:|---:|
| 正弦 ns/call（`0xF063`，50k×3 取最小） | 157 | **142** |
| 正弦 max 誤差（全相位 65536 掃） | 3.74 LSB | **0.72 LSB** |
| program `per_val_ns`（`0xF065`） | 464–468 ns/值 | **437–445 ns/值** |
| 建波表 256 個值（四段波全建） | ≈119 µs | **≈113 µs** |

每幀值流（波表快路徑，`0xF065`）。**放置政策（2026-11-24 定案）：效果層緩衝一律 PSRAM**
（唔按 px 大小分情況；只有細表——正弦 514 B、波表 512 B——留 internal 加速）：

| ev | 值流 PSRAM | 每值 | 20 ms |
|---|---:|---:|---:|
| 9,600 | 0.464 ms | 48.3 ns | 2.3% |
| 28,800 | 3.98 ms | 138.2 ns | 19.9% |
| 38,400 | **5.31 ms** | 138.2 ns | 26.5% |

（對照：值流放 internal 時 38,400 值 1.13 ms／29.4 ns —— 定案唔採用，換 internal 留給其他應用；
做完效果層 internal 仍有 211,615 B。）無波表的 interpreter 38,400 值 20.4 ms（>20 ms 超支）。

**工具／測試同步**

- `0xF063 SINBENCH` 只回 `{"n","smp","lin":{"ns","err"}}`。
- **順手修真 bug**：`on_sinbench` 冇確保 `nc_px_engine_tables_init()`。EffectPerf 映像冇開 pixel 任務時
  表係全 0 → `sin_lin` 永遠回 2048、誤差報 **2048 LSB**（今次上板第一次量就踩到）。已加自行初始化。
- `sin_bench`（host）只剩 ★ `eng_sin_lin`；`pxEngine_test` 的 sine 斷言與精度閘門只留一個；
  `dev_probe.py`、`commands.md`、`wave-performance.md`、`config-layers.md`、`testing.md` 同步。
- 驗證：bench 映像、tests 映像、tests+bench 映像三個建置 rc=0；上板 `0xF063` 回 142 ns／0.72 LSB。

### 7.197 2026-11-24（送燈要分兩部份：CPU 提交 vs WS2812 線路等待）

用家指正：「物理送燈 18 ms」其實係兩件完全唔同嘅事，要分開講。

| 部份 | 時間 | 係咩 | 佔 CPU？ |
|---|---:|---|---|
| **CPU 提交** | **1.16 ms** | 把 86.8 KB packed 交去 esp_lcd（msync） | ✅ 佔 |
| **WS2812 線路等待** | **18 ms** | 600 顆 × 24 bit ÷ 800 kHz（協議硬性） | ❌ 唔佔（CPU 可做效果／配對） |

- 16×600（1 幀）：線路 18 ms；16×150（4 子幀）：每子幀 4.5 ms × 4 ＝ **同樣 18 ms**。
- 50 fps 的硬條件是 **線路 18 ms ≤ 20 ms**（剩 2 ms 餘量），唔是 CPU。
- CPU 每格只需 1.16 ms 提交；其餘時間可以做效果（5.03 ms）、配對（4–12 ms）等。
- 圖已改成三把尺：A 每格 CPU、B 每格線路等待、C 一次性。
  `docs/assets/pixel-pairing/extreme-bars.png`、`extreme-cards.png`。

### 7.198 2026-11-24（外部靈感：I80 波形合成、隨機配對）

**現況確認**：清畫布仍在程式碼（`nc_pair_task.c:225 memset(s_content.canvas…)`），
零拷貝亦未做；兩者都是計劃 Task 1。I80 波形合成 19.44 ms、配對完全隨機 12.29 ms
是兩個最值得投資的熱點。

#### A. I80 波形合成（19.44 ms）——參考 FastLED 的 LCD/I80 時鐘less 驅動

來源：
- [FastLED `channel_driver_lcd_clockless.h`](https://github.com/FastLED/FastLED/blob/2bd00c3299ed2bc7df0b65dd93c255609e8da250/src/platforms/esp/32/drivers/lcd_spi/channel_driver_lcd_clockless.h)
- [FastLED `wave3.h`](https://github.com/FastLED/FastLED/blob/master/src/fl/channels/wave3.h)
- [FastLED lcd_cam implementation notes](https://github.com/fastled/fastled/blob/6e37141d0f70d56e7ab73bb45ad51e859e8d4256/src/platforms/esp/32/drivers/lcd_cam/implementation_notes.md)

1. **Chunked streaming DMA（最大啟發）**：FastLED 用 3 個 DMA 槽的環，每個 chunk 約
   90 個輸入 byte（30 顆 LED／lane），ISR 在 chunk 完成時「轉置下一個 chunk（約 1–2 µs）
   並即刻提交」。即係**打包同送燈重疊**：總時間 ≈ max(送燈, 打包)，而唔係相加。
   我們現在是「整幀打包 19.4 ms → 一次提交 18 ms」＝ 37.4 ms 序列。
   若改成 chunked：16×600 有機會由 33 fps 升到 ~50 fps。
2. **wave3 nibble LUT**：16 個 u16（32 B）把 4 bit 展開成 12 個 tick；再對 2／4／8／16
   lane 做轉置。我們的 merge（8 lane）可以照這個做法，改成 16 lane 一次轉成 u16 字。
3. **bits_per_pixel = 16、1 bit／lane／PCLK**：整個 frame buffer 就是「每個 tick 一個
   16-bit 字」，同我們 packed 的概念一樣，但 FastLED 是**逐 chunk 產生**，不是整幀。

#### B. 隨機配對（12.29 ms）——9,598 段、每段 1 顆

觀察：runs 已按 dst 排序，所以寫入是**順序**的；成本在「每段一次」的固定開銷
（9,598 段 × ~1.2 µs）。

1. **run 表 16 B → 8 B**（dst／src u16、count u16、job u16）：表 153.6 KB → 76.8 KB，
   PSRAM 讀取即減半。
2. **每段預先算好通道起點**（c0／c1／c2）存入 run：省 3 次 `%` 與 2 次間接（job→aprog）。
3. **count == 1 特化**：完全隨機時全部是 1 顆段；用專用迴圈直接寫一個 u32，省掉內層
   for 與邊界檢查。
4. （可選）**chunk 重疊**：配對寫入下一個環槽時，DMA 正在送上一槽（環已支援 3 槽）。

預計：隨機配對 12.29 → **6–8 ms**；合併 zero-copy（省 4.5 ms 複製、2.0 ms 清畫布）後
9,600 px 的配對層可回到「幾 ms」級。

### 7.199 2026-11-24（更正：I80 已經是 async，打包與送燈本來就重疊）

用家指正：DMA 一早已經開，為何會是 37.4 ms 序列？查證後確認**用家正確**：

- `nc_i80_drv_submit()` 用 `esp_lcd_panel_io_tx_color()`：**排進佇列即返回**（`tx_us` 1.16 ms
  只是 cache writeback，不是等 18 ms）。
- 完成由 ISR 回呼 `on_color_done()` 標記（每個槽有單調 order，避免回收後認錯格）。
- 3 個 DMA 槽 + `reclaim()`：上一幀傳輸中，下一幀可以同時 encode。
- 所以 throughput ≈ **max(encode, 線路)**，唔係相加。

**修正後的預期（16×600、現行程式碼）**：

| 項目 | 舊量測（§7.123，async 之前） | 現行預期 |
|---|---:|---:|
| encode | 19.4 ms | 19.4 ms |
| 線路 | 18 ms | 18 ms |
| frame | 37.9–39.6 ms（33 fps） | **≈ max(19.4, 18) ≈ 19.4–21 ms（48–50 fps）** |

⚠️ 這個預期**未在 16-lane 板重測**（Zero 只有 1 條 data pin，起唔到 16 lane）。
下次上 SuperMini/16-lane 板要用現行固件重測 `frame_us`／`enc_us`／`tx_us`。

**對計劃的影響**：Task 6（chunked streaming）由「必需」降為「可選」——
async 已經重疊，chunked 只在「要再削 encode（19.4 ms）或降延遲」時才做。
真正要盯的是：encode 19.4 ms 距離 20 ms 預算只剩 0.6 ms，而且同 core 的 pair 要分開核。

### 7.200 2026-11-24（原型實測：隨機配對 12.28 → 6.22 ms；波形合成可加速 5–8 倍）

**A. 隨機配對原型（0xF077 variant 9）**

在 bench 先建立「平面 8 B run 表」（每顆：dst、c0、c1、c2 都已預先算好），
再跑「讀 8 B、寫 4 B」的最小迴圈：

| 做法 | 時間（9,600 px、完全隨機 9,598 段） |
|---|---:|
| 現在 `nc_px_layout_apply`（16 B run、job→aprog、3 次 %） | **12.28 ms** |
| **平面 8 B＋預算通道起點** | **6.22 ms（−49%）** |
| 平面表建立（一次性，跟組合建立／快取一起做） | 14.8 ms |

→ 證實計劃 Task 7 的方向；混合做法（count>1 保留 16 B、count==1 用平面表）亦可。

**B. 波形合成：FastLED 唔係上限**

| 做法 | 狀態 | 時間／估算 |
|---|---|---:|
| 現在：逐 lane `wave_pack` → `merge8` 逐 byte 移位／OR | 實測 | **19.44 ms**（86.4 KB → 4.5 MB/s，CPU-bound） |
| 8×8 SWAR 轉置（64-bit 三步交換） | 估算 | **3–6 ms**（5–8 倍） |
| FastLED wave3 nibble LUT（16×u16）＋ 16-lane 轉置 | 參考 | 同類做法，LUT 32 B 常駐 cache |
| chunked DMA（3 槽、每 chunk ~30 顆） | 參考 | async 已存在；只降單次 encode 延遲 |
| RMT | **不可行** | ESP32-S3 RMT 冇 DMA；16×600 一定要 LCD_CAM（I80） |

- 參考：[FastLED lcd clockless](https://github.com/FastLED/FastLED/blob/2bd00c3299ed2bc7df0b65dd93c255609e8da250/src/platforms/esp/32/drivers/lcd_spi/channel_driver_lcd_clockless.h)、
  [wave3.h](https://github.com/FastLED/FastLED/blob/master/src/fl/channels/wave3.h)、
  [ESP RMT FAQ（S3 冇 DMA）](https://docs.espressif.com/projects/esp-faq/en/latest/software-framework/peripherals/rmt.html)。
- 圖：`docs/assets/pixel-pairing/approach-now-vs-plan.png`（現在 vs 打算）。

**下一步**：SWAR 轉置要先寫一個獨立原型（bench）對照 `merge8`，量到真實倍數才改 `nc_i80_out.c`。

### 7.201 2026-11-24（USB 實測推翻估算：SWAR 轉置只有 1.22×，不是 5–8×）

用家要求直接用 USB（OTA＋nc4）驗證，唔好講估算。做法：0xF077 variant 10，
在板上建 16 條 lane 的 packed 資料（每條 600 px → 5,400 B），比較：

| 做法 | 實測（3 次，min） | 正確性 |
|---|---:|---|
| 現況 `merge8_store` ＋ `merge8`（兩組 8 lane） | **22.52 ms** | — |
| 8×8 SWAR 轉置（64-bit 三步交換） | **18.51 ms** | **match=1（輸出逐 byte 相同）** |

即 **1.22×**，不是我之前估的 5–8×。原始回覆（USB nc4）：
`merge8=22515us swar=18516us match=1`。

**為什麼估算錯**：瓶頸不是轉置算術，是 **gather**——每個 byte index 要由 16 個
不同 lane 緩衝各讀 1 byte（PSRAM／cache），輸出 86.4 KB；算術只佔少數 cycle。
SWAR 每輪仍要做 16 次 load ＋ 組 u64 的移位，所以只得 22% 改善。

**下一步（改寫計劃 Task 6）**：真正有機會的是「**展開＋轉置一次過**」——
FastLED 的 wave3 正是每 16 個輸入 byte 直接產生 24 個 u16（48 bytes），
唔需要先 `wave_pack` 成 lane-major 再做第二次 merge。要先用原型量到真實倍數，
唔再靠估算。

### 7.202 2026-11-24（隨機配對三步實測：12.29 → 6.23 → 4.53 ms）

用家要求逐步解釋＋繼續測試。**「B」＝ byte（位元組）**：16 B ＝ 16 個位元組，唔係 16 bit。

| 做法 | 每顆資料 | 每顆要做什麼 | 實測 |
|---|---|---|---:|
| 現在 | 每「段」16 B：dst 4B／src 4B／count 4B／job 4B | 查 job → 查 aprog（兩次間接）、每顆 3 次 `%` | **12.29 ms** |
| 平面 8 B | dst 2B／c0 2B／c1 2B／c2 2B | 讀 8 B、寫 4 B；冇間接、冇 `%` | **6.23 ms** |
| **平面 4 B** | dst 2B／src 2B | 讀 4 B、3 次 `%`、寫 4 B | **4.53 ms（−63%）** |
| 平面 8 B 只讀表（唔寫入） | — | 量「讀表＋算值」成本 | 3.95 ms |

- 6.23 ms 的分解：**讀表＋算值 3.95 ms、寫入約 2.3 ms**。
- 4 B 版最快：表 76.8 → 38.4 KB，PSRAM 讀取減半；3 次 `%` 比讀 4 B 便宜。
- 建表成本 14.8 ms（一次性，跟組合建立／快取一起做）。
- 圖：`docs/assets/pixel-pairing/pairing-explained.png`。

### 7.203 2026-11-24（三種表在四種排列下的完整實測）

| 排列 | run 16 B（每段） | 平面 8 B（每顆） | 平面 4 B（每顆） |
|---|---:|---:|---:|
| 1 段（9,600 px） | 2.98 ms | 3.50 ms | **2.28 ms** |
| 500 組（500 段） | 3.73 ms | 3.29 ms | **2.38 ms** |
| 500 組（1,000 段） | 4.10 ms | — | — |
| 完全隨機（9,598 段） | 12.29 ms | 6.23 ms | **4.50 ms** |

**用家的模型檢討**：
1. 「組合內部越多越便宜」——對**表的大小**成立（段數 × 16 B），但對**執行時間**唔完全成立：
   run 版每段有固定開銷（查 job／aprog、3 次 `%`、內層 setup），所以就算 1 段都要 2.98 ms。
2. 「平面 8 B＝每顆都有自己的固定支出」——正確；但佢在「1 段」時反而慢過 run（3.50 vs 2.98），
   因為表由 16 B 變成 76.8 KB。
3. **第三個方案（4 B／顆）**：都係每顆固定支出，但只存 dst＋src，通道起點即時算；
   表 38.4 KB。**四種排列全部最快**（2.28 / 2.38 / 4.50 ms）。

**結論**：4 B 平面表係目前最佳；建表 14.8 ms 一次性、可入快取。

### 7.204 2026-11-24（平面 4 B／顆犧牲了什麼）

4 B 版最快（1 段 2.28、500 組 2.38、隨機 4.50 ms），但係用「通用性」換返嚟：

| 能力 | run 16 B | 平面 4 B |
|---|---|---|
| 每段不同**寫入型別**（rgb／rgbw／單通道／ww） | ✅ 有 `job` 指去 job（含 write） | ❌ 只支援 RGB（或每種型別一張表） |
| 一個 mode **多個效果**（各自值流） | ✅ `job`→`aprog` | ❌ 只有一個 `src`，冇 aprog 編號 |
| 覆蓋範圍／反轉／stride／跨型別 slice | ✅ 建表時展開 | ✅ 一樣（建表時已展開） |
| 效果值 12-bit | ✅ | ✅（表只存索引） |
| 像素上限 | u32（40 億） | **u16（65,535）** |
| 值索引上限 | u32 | **u16（65,535）** |
| 表大小 | 16 B × 段數（1 段 ＝ 16 B） | **4 B × 像素**（9,600 → 38.4 KB） |
| 快取檔 | 12.5 KB → 讀 10 ms | 38.4 KB → 讀約 25–40 ms（推算） |
| 建表 | 40–137 ms | **+14.8 ms**（一次性） |

**取捨**：
1. **寫入型別**：run 版每段可以是 rgb／rgbw／單通道／ww；4 B 版冇 job，只能 RGB。
2. **多效果混合**：run 版可同時引用多個效果（每段一個 aprog）；4 B 版只有一個 src，
   要合併值流（索引可能爆 65,535）或者加 byte。
3. **範圍**：dst／src 都係 2 B → 65,535。今日 9,600 px／38,400 值冇問題；
   將來超過就要 4 B 欄位（變 8 B／顆）。
4. **記憶體與快取**：表按像素增长（38.4 KB），run 表按段（1 段 16 B）。
   快取檔變大、讀取變慢；或者選擇唔快取、每次重建 14.8 ms。

**建議（保留能力）**：run 表仍然是「編譯後的正本」；載入時如果平均段長 < 門檻（例如 < 3 顆），
才展開成 4 B 平面表（+14.8 ms，可選快取）。rgbw／多效果維持 run 路徑。
如果想兩者兼得，可以試 **6 B／顆**（dst 2、src 2、aprog 1、write 1）——待原型。

### 7.205 2026-11-24（三表對比；用家指正：寫入型別重要、多效果要講清楚）

**用家指正**：
1. 「每段不同寫入型別（rgb／rgbw／單通道／ww）」是重要特性，不能丟。
2. 「一個 mode 多個效果」要講清楚：正常效果是**輪流播放**，不應該重疊；
   一個 mode 的 `map[]` 每條 = group ＋ effect ＋ write。

**釐清後的結論**：4 B 平面表可以**保留**這兩樣——只要「**每個 entry 一張表**」，
表頭帶 `write` 同 `aprog`，值流各自。所以：

| 能力 | 16 B run | 8 B／顆 | 4 B／顆 |
|---|---|---|---|
| 每段不同寫入型別 | 得（job→write） | 要分表（每表一型別） | 要分表（每表一型別） |
| 一個 mode 多個效果 | 得（job→aprog） | 要分表（每 effect 一張） | 要分表（每 effect 一張） |
| 覆蓋／反轉／stride／slice | 得 | 得 | 得 |
| 12-bit 值 | 得 | 得 | 得 |
| 像素／值索引上限 | u32 | u16（65,535） | u16（65,535） |
| 表大小（9,600 px） | 16 B × 段數 | 76.8 KB | **38.4 KB** |
| 快取讀取（推算） | 12.5 KB／10 ms | 76.8 KB／50–80 ms | 38.4 KB／25–40 ms |
| 建表 | 40–137 ms | +14.8 ms | +14.8 ms |

**實測速度**：1 段 → 2.98／3.50／**2.28**；500 組 → 3.73／3.29／**2.38**；
完全隨機 → 12.29／6.23／**4.50** ms。

**真正犧牲**（不是寫入型別／多效果）：
1. **範圍**：u16 → 65,535（今日 9,600／38,400 冇問題）。
2. **記憶體**：4 B × 像素（38.4 KB），run 表只 16 B × 段數。
3. **快取**：檔由 12.5 KB 變 38.4 KB，讀取變慢（推算 25–40 ms）。
4. **建表**：+14.8 ms（一次性）。
5. **8 B 版被 4 B 支配**：更大、冇多能力、1 段時更慢。

### 7.206 2026-11-24（重疊行為實測；分表成本實測）

**A. 群組重疊（A=0:4、B=2:5，重疊 px2、px3）**

host 測試（pxLayout_test [9]）：A 全部 0x100（>>4 = 16）、B 全部 0x200（>>4 = 32）：

| 像素 | 結果 |
|---|---|
| px0、px1（只有 A） | 16 |
| **px2、px3（A＋B）** | **32** |
| px4（只有 B） | 32 |

→ 現行行為是**後面的 entry 贏**（不是相加；相加會是 48）。所以用家想要的「最新／最後套用」**已經是現況**，
唔需要改；只需寫入文件（同一通道：後者覆蓋；不同通道：共存）。

**B. 分表成本（兩個 entry 各自一張 4 B 表）**

| 做法 | 實測（9,600 px、完全隨機） |
|---|---:|
| 單表 4 B（1 entry） | **4.50 ms** |
| 兩張表 4 B（2 entry，切半） | **6.23 ms（+1.7 ms）** |

→ 分表**唔係免費**：原型量到 +38%。原因未確定（兩個緊迴圈、同樣總寫入量），
所以「每個 entry 一張表」暫時唔可以當零成本；要再改原型（例如一次掃兩張表、共用一個迴圈）
先可以判斷係實質成本定係原型寫法造成。

**C. 8 B vs 4 B 的能力**：完全一樣（都係每顆一筆、都要分表）；4 B 只係細一半、快啲。
所以 8 B 被 4 B 支配（除非將來想要「免計算」而犧牲記憶體）。

### 7.207 2026-11-24（釐清 c0/c1/c2、寫入型別、多效果在 4 B 表的位置）

**c0/c1/c2 係咩**：現行 `nc_px_layout_apply` 只用一個 `src`，再按 write 型別算通道索引：

| write | 通道值索引 |
|---|---|
| rgb | `3×src`、`+1`、`+2`（每顆 3 個值） |
| rgbw | `4×src`、`+1`、`+2`、`+3`（每顆 4 個值） |

所以「9,600 顆 × 4 通道各自有值」**係效果層的值流**，配對層只需要「呢顆用第幾個 src」。
4 B（dst＋src）**保留這個特性**：stride 由表頭的 write 決定，src 逐顆前進。

**4 B 做不到的**：每顆的四個通道用**任意、唔連續**的值索引（例如 R 用 5、G 用 900）。
但注意：**現行 run 表都做唔到**（run 只有一個 src），所以 4 B 冇失去現有能力；
8 B（c0/c1/c2）可以做到，但我們建表時都係連續的，冇用到。

**寫入型別／多效果去邊**：搬去**表頭**（每個 entry 一張表）：
`{ write, aprog, nv, base }` ＋ 每顆 `{ dst 2B, src 2B }`。
所以 per-pixel 的 `job`／`aprog` 可以移除（用家講的「把記這個位的地方移除」＝對）。

**如果將來要「同一個 entry 內混合寫入型別」**：要加 1 B（5 B／顆），或者把群組拆開。

**未解決**：分表量到 +1.7 ms（4.50 → 6.23），要先查清楚係實質成本定係原型寫法。

### 7.208 2026-11-24（用測試決定：4 B 單表 vs 6 B 單表 vs 分表）

| 排列 | 4 B 單表（1 entry） | 4 B 兩表（2 entry） | 6 B 單表（write+aprog） |
|---|---:|---:|---:|
| 1 段（9,600 px） | **2.28 ms** | — | 2.98 ms |
| 500 組（500 段） | **2.38 ms** | — | 2.86 ms |
| 完全隨機（9,598 段） | **4.50 ms** | **6.23 ms** | **5.34 ms** |

**結論**：
1. **單 entry**（一個效果、一種 write）→ **4 B 表最快**（4.50 ms），write 放表頭。
2. **多 entry**（多效果／多 write）→ **6 B 單表**（5.34 ms）**贏過分表**（6.23 ms），
   而且 write／aprog 直接放每顆，冇分表切換。
3. 所以按 mode 決定：`nentry == 1` 用 4 B；`nentry > 1` 用 6 B。
4. 兩者都快過 run 表（run：2.98／3.73／12.29 ms，隨機最差）。

**記賬**：6 B 比 4 B 慢 0.5–0.85 ms（多讀 2 B／顆），但換來「一張表處理混合 write／多效果」。

### 7.209 2026-11-24（定案：統一用 6 B 表；4 B 只留文件做隱藏優化）

用家決定：**唔做複雜分層，統一用 6 B**（兼容性要緊；只差零點幾 ms）。
4 B 的測試只寫入文件，將來真的需要再查。

**「兩種情況」其實係咁講**（之前講得太複雜）：

| 情況 | 意思 | 之前建議 |
|---|---|---|
| 一個 mode 只有 **一個效果** | mode 的 `map[]` 只有一條 entry | 4 B 表（快 0.5–0.85 ms） |
| 一個 mode 有 **多個效果** | `map[]` 有多條 entry（不同 group／write） | 6 B 表 |

**定案**：無論幾多個效果，**一律用 6 B 單表**：
`{ dst 2B, src 2B, write 1B, aprog 1B }` ＋ 一次掃完。
- 實測（完全隨機）：**5.34 ms**（4 B 是 4.50、分表 6.23、run 12.29）。
- 兼容性：write／aprog 逐顆都有，唔需要分表。
- ⚠️ 實作注意：5.34 ms 係「全部 RGB」的量測；真正有混合 write 時，
  應該**按 write 分組**（entry 排序或預先分桶），避免每顆一個 switch。

**4 B 隱藏方法（文件備查，唔實作）**：單 entry 時 4 B 可省 0.5–0.85 ms；
若將來要追極限，查本節與 §7.208。

### 7.210 2026-11-24（為什麼 entry 上限是 8？來源與現況）

`NC_PX_MODE_ENTRY_MAX 8` 的來源：

- 它驅動 `NC_PX_JOB_MAX` → `nc_px_plan_t.job[8]`，每個 `nc_px_job_t` = **552 B**
  （含已編譯 program），所以 `nc_px_plan_t` = **4,424 B**（8 × 552 ＋ 表頭）。
- 這是**舊的 show 路徑**（`nc_px_show_plan()`）用的固定陣列；現時 grep 顯示
  **production 冇呼叫**，只有 host 測試（pxMap_bench／pxShow_test／pxLayout_test）用。

**production 實際用的 layout 路徑**（`nc_px_layout_build`）冇 8 這個限制：
entry 係動態 pool，真正的上限是：

| 項目 | 上限 | 原因 |
|---|---:|---|
| 一個 mode 的 distinct 效果（aprog） | **32** | `NC_PX_LAYOUT_ASSET_MAX`；每個 aprog 536 B（32 × 536 ≈ 17 KB） |
| 整棵樹的效果（assets） | **32** | `NC_PX_ASSET_MAX` |
| group 數 | 65,535 | `NC_PX_GROUP_MAX`（u16） |
| 像素 | 65,535 | 6 B 表的 dst 是 u16 |
| entry 數（同一效果可重複） | 動態 | 由 pool 容量／記憶體決定 |

**結論**：8 係舊路徑的殘留，唔係 production 限制；要更多效果，先要提
`NC_PX_ASSET_MAX`／`NC_PX_LAYOUT_ASSET_MAX`（aprog 536 B／個，32 個 ≈ 17 KB）。
舊 `nc_px_show_plan()` 如果冇用，可以刪或把上限改成動態。

### 7.211 2026-11-24（assets 與 aprog 是什麼；為什麼有 32／8）

**兩個名詞**：

| 名詞 | 意思 | 大小 | 現在上限 |
|---|---|---|---:|
| **assets** | `effects/effects.json` 裡的效果定義（program、pixel_n、step…）——整棵樹共用 | 262 B／個 | **32**（`item[32]`，`n` 是 uint8） |
| **aprog** | 某個 mode 引用某個效果時，**編譯出來的可執行副本**（536 B）；同一效果在同一 mode 只編一次，多條 entry 共用 | 536 B／個 | **32**（`NC_PX_LAYOUT_ASSET_MAX`） |

- 32 個 assets ≈ **8.4 KB**；32 個 aprog ≈ **17.2 KB**。
- 舊 `NC_PX_JOB_MAX 8`（plan 的 8 × 552 B = 4.4 KB）production 冇用，只有 host 測試。

**用家的原則：唔要魔法數字，用足欄位闊度**。照這個原則改：

| 項目 | 改成 | 新上限 |
|---|---|---|
| assets | 掃描 `effects.json` 數量後 lalloc | `n` uint16 → 65,535；實際由記憶體決定（262 B × N；255 個 ≈ 67 KB） |
| aprog | build 先數 distinct 效果，再 lalloc | `job.aprog` u16 → 65,535；記憶體 536 B × N（255 個 ≈ 137 KB） |
| 6 B 表 aprog | 1 B 欄位 | **255**（欄位闊度，不是魔法數字） |
| 舊 plan | 刪除或改動態 | 不再有 8 |

**耗盡時**：要明確 log（記憶體不足／欄位上限），唔好靜靜跳過。

### 7.212 2026-11-24（動態配置：寫幾多個就開幾多個）

用家要求：唔要固定 32，**寫幾個就開幾個**。查完現況：

| 位置 | 現況 | 大小 | 改成 |
|---|---|---:|---|
| `nc_px_asset.c` 的 `static nc_px_asset_tbl_t s_tbl` | 固定 32 | **8,386 B BSS** | 掃 count → lalloc（262 B × N） |
| pair 的 `s_content.assets` | 固定 32 | **8,386 B PSRAM** | 依 mode 的 distinct 效果數（最多 nentry × 262 B） |
| `layout_build` 的 aprog | 固定 32 | **17,152 B PSRAM** | 先數 distinct 效果 → 精確 lalloc（536 B × N） |
| 舊 `nc_px_plan_t` | 固定 8 | 4,424 B | 刪除（production 冇用） |

**做法**：`nc_px_asset_tbl_t` 改成 flexible array：

```c
typedef struct {
    uint16_t n;
    nc_px_asset_t item[];      // 實際數量由載入時決定
} nc_px_asset_tbl_t;

// 載入：第一次掃數，第二次 lalloc(n * sizeof(item)) 再填
```

**省幾多（常見情況）**：
- 整棵樹只有 2 個效果：8,386 → **524 B**（省 7.8 KB BSS）
- 一個 mode 用 3 個效果：8,386 → **786 B**（省 7.6 KB PSRAM）
- aprog 3 個：17,152 → **1,608 B**（省 15.5 KB PSRAM）

**上限**：`n` 用 uint16 → 65,535；實際由記憶體回答（lalloc 失敗 → 明確 log）。
**注意**：改成 flexible array 會改 ABI（`sizeof(nc_px_asset_tbl_t)` 由 8,386 變 2），
所有 `lalloc(sizeof(nc_px_asset_tbl_t))` 要改成 `sizeof + n * sizeof(item)`。

### 7.213 2026-11-24（夜間執行：零拷貝、開機預建、aprog 動態、抖動路徑）

依計劃逐個 Task 做，詳見 `docs/00_pm/night-report-2026-11-24.md`。

**完成並驗證**：
1. **零拷貝**：`ring_begin → apply → commit`，無 canvas、無 memset、無複製；
   64 px 上板 `clear=0`、`apply 31 µs`、`commit 7 µs`、**49.9 fps**；0xF06B 預覽正常。
2. **開機預建組合表**：首次缺 1 個 → `built=1, 269 ms`；第二次 → `built=0, 7 ms`；
   結果經 0xF079 的 `prebuild` 讀回。
3. **aprog 動態**：先數 distinct 效果再配置（移除固定 32）；suite 只剩兩個既有失敗。
4. **抖動**：`apply4`（多輸出）＋ `apply_dither`（逐子幀）；host 測試 [11] 過；
   2400 px × 4 子幀上板：`apply 9.06 ms`／視覺幀。
5. **Kconfig**：`SUBFRAMES`／`RING_SLOTS`／`MOCK_ONLY`；新 project Show2400 可建置。

**未完成**：mock-only lane 未生效（render 仍走 i80 → fps 13.9 係線路限制）；
assets 動態（仍 32）；6 B 單表；render 子幀接線完整驗證；chunked DMA（可選）。

**重要**：
- `pxEngine_test`／`pxProgram_test` 失敗係 **HEAD 既有**（`07cbc0c`），
  之前被舊 binary 遮住；`run_all.sh` 已改成每次強制重建。
- 裝置 FAT 寫入被鎖（`err_busy`），OTA 正常；要**斷電重插**，
  之後重新上傳 Zero-Show 的 `/pixel` 內容（目前板上係 2400 測試集）。

**補測（mock lane 生效後，2,400 px × 4 子幀）**：render **199.9 fps**（200 Hz 子幀、
視覺 50 fps）、apply **6.03 ms**／視覺幀、commit 12 µs、CPU ≈6.3 ms（31.5%）。
之前「mock lane 未生效」係 OTA 失敗、板跑舊映像，非程式問題。

### 7.214 2026-11-24（三張表：gamma／正弦／波表；gamma 實測 151 ns/值）

**問題**：使用者問「邊度來咁多表？邊張唔用？gamma 係咩、我邊度用、對效能影響幾大？」
答完之後把數字量實（`0xF065` 新增 `eff.gam_ns`／`gam_raw_ns`）。

**三張表的分工（全部在 `nc_px_engine_tables.c` ＋ `nc_effect_task.c`）**

| 表 | 大細 | 位置 | 用途 | 12-bit 路徑 |
|---|---:|---|---|---|
| gamma `s_gam[1024]` | 2,048 B | internal | linear 16-bit → 8.8（`pow 2.2`） | **唔用**（`>>4` 直接出 8-bit，同 MP 一致） |
| 正弦 `s_sin_lin[257]` | 514 B | internal | 引擎唯一正弦 | 用（建波表時） |
| 波表 `s_wave[]` | 512 B／效果 | internal | program 值的快取 | 用（每幀取值） |

冇「唔用」的表：舊 1024 點正弦表（`s_sin[1024]`，2 KB）已於 §7.135／§7.139 刪除。
gamma 只出現在 `CONFIG_NETCORE_CONTENT=n` 的 8-bit 引擎（breath／wave／zone1／ramp），
12-bit 三層路徑一次都唔會 call。

**實測（SuperMini、S3 240 MHz、EffectPerf 映像 `d60472bf`）**

| | ns/值 | 9,600 px × 4 值 |
|---|---:|---:|
| `nc_px_engine_gamma()` | **151** | **5.80 ms** |
| 對照：`>>8`（唔做 gamma） | 16.8 | 0.64 ms |

px=64（256 值）與 px=9,600（38,400 值）逐值成本一樣 → gamma 係「每值一次查表」，
同緩衝位置無關。8-bit 路徑每顆燈 call 1–3 次 → 9,600 px ≈ 1.4–4.3 ms/幀；
12-bit 路徑 = 0 次。

**踩到的坑**：我把 `effect_bench` 的改動建進 `PROJECT=S3/ESP32-S3-SuperMini` 的映像，
但 `firmware/CMakeLists.txt:129` 只在 `NC_PROJECT` 含 `EffectPerf` 時才加入那個 component
→ 0xF065 完全冇回覆（唔係 crash）。量測映像一定要 `NC_PROJECT_OVERRIDE=S3/ESP32-S3-Matrix-EffectPerf`。
另外 `tools/ota.py` 今次卡在 BEGIN（process 0 CPU、等唔到回覆）；改用
`esptool --before usb-reset --after watchdog-reset write-flash` 5 秒燒完（728,800 B）。

### 7.215 2026-11-25（Task 7：配對層改 6 B 單表）

計劃 Task 7 落地：runs 之外多一張**每顆一筆**的落點表，熱路徑唔再逐段計 `% nv`。

**形狀**（`nc_px_layout.h`）：`nc_px_flat6_t { uint16 dst; uint16 src; uint8 write; uint8 aprog; }`
＝ 6 B（`_Static_assert` 鎖住）。`src` 係**值流起點**（已經用 write 的步長換算好），
所以內圈係「讀 6 B → 查值 → 寫 4 B」，一次除法都冇。

**兩個同計劃唔同的決定**：

1. **`src` 存減約後的值流 index，唔係像素 index。** 計劃 Step 2 寫 `f[k].src = run->src + x`，
   之後每顆再 `×(3或4) % nv`；正式版建表時就算好 `(步長 × run->src) % nv`，之後每顆 +步長回繞。
   語義同 run 路徑的 `c3x/c3y/c3z` 完全一樣，但省走 9,600 次除法。
2. **唔按 write 分組。** 計劃 Step 3 想分組省 switch，但分組會改「重疊邊個贏」——run 路徑係
   dst 升序、後寫覆蓋先寫（`pxLayout_test [9]` 就係測這個）；按 write 分組之後全部 R 會排到
   全部 RGB 之前，重疊的燈就變 RGB 贏。所以保留單表 + 逐筆 switch（write 一段段咁變，
   分支預測器食得住）。要再快的下一步係「分表但另外記次序」，唔係犧牲語義。

**展開時機**：`nc_px_layout_build()` 同 `nc_px_layout_load()` 結尾自動叫 `nc_px_layout_flatify()`
（呼叫端唔使記）。表係**衍生資料**，唔入快取檔 → `NC_PX_LAYOUT_CACHE_VER` 唔使升。
讀完快取一樣重新展開，行為同 build 一模一樣。

**唔展開（退回 runs，唔會靜靜截斷）**：`px > 65,535`、`naprog > 255`、有值流 `nv > 65,535`
或 `nv == 0`、rgb 而 `nv < 3`／rgbw 而 `nv < 4`、總顆數 > 8×px（重疊太多）。
`nc_px_layout_apply()` 同 `apply_dither()` 都有兩條路；`apply4()`／`apply12()` 仍然只行 runs
（production 冇用它們；抖動 production 路徑係 `apply_dither`，已經行表）。

**記憶體**：6 B × 總顆數（9,600 px ＝ 57.6 KB，PSRAM）。runs 表照留（快取檔同退回路徑要用）。
0xF079 加 `flat_n`／`flat_b` 兩個欄位（`j` 由 900 → 1,000 B）。

**驗證**：`pxLayout_test` 新增 `test_flat6_matches_runs()`——同一份 layout「用表」同「強制
runs」各寫一次，**逐 byte 對拍**（8-bit ＋ 抖動 4 子幀 × 4 phase），再驗 `nflat == Σ run.count`、
`flat_bytes == nflat × 6`、`px > 65,535` 時拒絕展開。全套 host 測試綠；
SuperMini 映像建置 OK（36 s，esp_net_core.bin 0x9f070）。

**未做**：真機數字（用戶暫時冇硬件）。host 方向：9,600 px／500 組 6 B 表 0.012 ms vs
runs 0.023 ms ≈ **1.87×**（x86 唔可以外推 S3；等硬件返嚟跑 `tools/layout_bench.py --all`）。

### 7.216 2026-11-25（Task 8：掃描後精確配置，去魔法數字）

計劃 Task 8 落地：資產表唔再係「32 個」的固定陣列，改為**按實際數量配置**。

**形狀**（`nc_px_asset.h`）：

```c
typedef struct { uint16_t n; uint16_t cap; uint8_t owned; nc_px_asset_t *item; }
    nc_px_asset_tbl_t;        // 12 B 表頭（舊版：表頭 ＋ 32 × 262 B ＝ 8.4 KB BSS）
```

新 API：`nc_px_asset_tbl_alloc／free／use／reserve`（板上有 PSRAM 用 PSRAM；`use` 讓
呼叫端自己塞緩衝，`owned = 0` 本層唔會 free）。`reserve` 唔夠位就倍增（8 → 16 → …），
舊內容自動帶過去，所以掃描係**一次過**（唔使先數再 parse：數 `"name"` 出現次數會漏掉
靠檔名補名的效果）。

**三個呼叫點**：

1. 全域表（`nc_px_asset.c`）：`s_tbl` 由 8.4 KB BSS 變 12 B；`clear()` 保留緩衝（重掃唔使再配）。
   到 65,535（16-bit 欄位硬邊界）先明示拒絕，唔會靜靜 wrap。
2. pair 的 per-mode 表：按 `mode->nentry` 配置（distinct 效果一定 ≤ entry 數），
   `build_asset_tbl_into()` 唔再 drop 第 33 個效果；開機預建用的臨時表照樣重用。
3. aprog：本來就係先數 `ndistinct` 再精確配置（Task 8 Step 4 之前已做），今次只係確認
   `NC_PX_LAYOUT_ASSET_MAX` 唔再係硬上限。

**驗證**：`pxAsset_test` 改為「200 個全部收、第 200 個搵得到、第一個仲喺（倍增搬過都保住）、
`loaded = 200`、`rejected = 0`」（舊版係驗「只收 32 個」）；`pxLayout_test [13]` 新增 40 個
效果 × 各自 4 顆 → `naprog = 40`、`nflat = 160`、`skipped = 0`。全套 host 測試綠。
`nc_px_asset.c.obj` 的 `s_tbl` ＝ **12 B**（`nm`），EffectPerf 映像建置成功（35 s）。

**刻意未做**：`nc_px_plan_t`（舊 plan，`job[NC_PX_JOB_MAX]`）仍然存在——佢只係 A/B 對拍
同板上自測 action 用，production 走 `nc_px_layout`。拆它要連 `nc_px_show_plan／
nc_px_pair_apply` 一齊刪 ＋ 改 4 個檔，屬獨立清理（另開 Task）。現時超上限會明示
（`skipped++` ＋ log），唔會靜靜少咗。

**未做**：`status sys` 的 `h_int` 前後對比（用戶暫時冇硬件）。

### 7.217 2026-11-25（6 B 表真機量測：**擺位決定一切**；byte store 贏 word store）

Task 7 的 6 B 表上板量（SuperMini、EffectPerf 映像、9,600 px、reps=8 取最小）：

| 佈局 | 6 B 表位置 | apply（6 B 表） | apply（runs） | 倍數 |
|---|---|---|---|---|
| 100 組 1 段 | internal | 3,006 µs | 3,078 µs | 1.02× |
| 500 組 1 段 | internal | **2,954 µs** | 3,745 µs | 1.27× |
| 1000 組 1 段 | internal | 2,677 µs | 4,150 µs | 1.55× |
| 500 組 2 段 | internal | 2,684 µs | 4,012 µs | 1.49× |
| 1000 組 2 段 | internal | **2,185 µs** | 4,645 µs | **2.13×** |

**第一次量係輸的**：表放 PSRAM（`lalloc`）時 5,155／5,101／4,812 µs —— 即 **0.60–1.05×**，
慢過 runs。原因唔係算術，係頻寬：表 6 B × 9,500 ＝ 57 KB，每幀都要由 PSRAM 讀一次；
runs 表只有 8–32 KB，而且 32 KB L1 裝得落，跨幀都熱。**同一份程式、只改擺位，結果由 0.60× 變 2.13×。**

所以 `nc_px_layout_flatify()` 改成**只准 internal**（`heap_caps_malloc(MALLOC_CAP_INTERNAL)`）：
唔夠 internal 就唔建表、行返 runs（唔會靜默降級去一條更慢的路）。9,600 px ＝ 57.6 KB
internal（`h_dma` 開機 ~204 KB，扣完仲有 ~146 KB）。`0xF079` 的 `flat_int` 可以確認落咗邊。

**順手量到兩件事**：

1. **runs 在高段數時好貴**：2,000 段要 4,645 µs，比 100 段（3,078 µs）多 1.6 ms ≈ **840 ns／段**。
   每段開頭 11 次 `% nv`（Xtensa 冇硬件除，軟件除 ~20–40 cycles 一次）就係主因 —— 呢個
   正好係 6 B 表（值流起點預先算好）贏得最多的地方：段數越多，差距越大。
2. **32-bit store 反而慢**：把 rgb 的 4 個 byte store 改成一次 word store（`memcpy` 4 B），
   500 組由 2,954 → **4,393 µs（慢 1.5×）**。byte store 會被 store buffer 併入同一條 cache
   line，一次 word store 就冇了呢個好處。所以 `apply_flat` 刻意保留 4 個 byte store（已寫註解）。

**仍然未達標**：計劃驗收係「500 組 ≤ 2.5 ms」，而家 2.95 ms。剩下的成本係 canvas 本身
（9,600 px × 4 B ＝ 38.4 KB PSRAM，~310 ns/px），唔係表。要再快就要減 PSRAM 寫入量
（例如 16-bit packed canvas 或分塊 DMA），係另一個 Task。`apply12`（12-bit canvas、76.8 KB）
仍然係 5.4–6.4 ms，未展表（runs only）。

**2026-11-25 補：最極端的「完全隨機」**（9,600 px、1,067 組、每組 9 個單顆 sel
→ **9,598 條單顆 run**，dst 由固定種子 permutation 決定）：

| 路徑 | 6 B 表 | runs | 倍數 |
|---|---|---|---|
| `apply`（1 個 8-bit 幀） | **3,007 µs** | 11,950 µs | **3.97×** |
| `apply_dither`（production、4 子幀） | **19,969 µs** | 56,991 µs | 2.85× |
| `apply12`（12-bit、runs only） | — | 14,481 µs | — |

**呢個先係配對層的上限**——用戶講得對：唔可以只看 500 組連續段（1.27×），要睇
「每顆一條 run」的極端。原因就係 §7.217 上面量到的 **840 ns／段**：9,598 段 × 840 ns
≈ 8 ms 全部係 `% nv` 同表頭追蹤，換成 6 B 表之後呢筆**完全消失**。

**更值錢的一點**：6 B 表的 apply 幾乎**同佈局形狀無關**（100 組 3,006、500 組 2,954、
1000 組 2,677、2000 段 2,185、9,598 段 3,007 µs）；runs 就由 3,078 → 11,950 µs（3.9×）。
即係換表之後**幀預算唔再受 mode／map 寫法影響**——唔會因為某個 mode 寫得散就突然掉幀。

大 px 的抖動仍然貴：9,600 px × 4 子幀 ≈ 20 ms／視覺幀（4 次掃表），所以 4 子幀模式
照舊只應該配 2,400 px（16×150）用；9,600 px 用單子幀（3.0 ms）。（`apply12` 係 runs only，
完全隨機 14.5 ms——如果將來 12-bit 進 production 熱路徑，要一併展表。）

**2026-11-25 補二：真·「每一粒燈都單獨隨機」**（variant 3：**9,600 個 group，每個只有 1 粒燈**
→ 9,600 個 job、9,600 條單顆 run、dst 由固定種子 permutation 決定；比 variant 2 的
「9 粒一組」更徹底，bookkeeping 多 9 倍）：

| 路徑 | 6 B 表 | runs | 倍數 |
|---|---|---|---|
| `apply`（1 個 8-bit 幀） | **3,009 µs** | 19,025 µs | **6.32×** |
| `apply_dither`（production、4 子幀） | **19,971 µs** | 85,090 µs | 4.26× |
| `apply12`（12-bit、runs only） | — | 21,625 µs | — |

（`build_us` ＝ 312 ms，換場一次；`flat_n` ＝ 9,600、`flat_int` ＝ 1。）

**呢個數才係答案**：粒粒度越細，runs 越差（9,600 段 × 每段 11 次 `% nv` ＋ job／aprog
追蹤 → 19 ms），6 B 表就**完全不受影響**（variant 2 的 9,598 段係 3,007 µs、variant 3 的
9,600 段係 3,009 µs——一樣）。即係配對層的成本由「佈局形狀」變成「px 數」，上限被壓到
**約 3 ms／9,600 px**，同模式幾散無關。

順手修好 bench 一個真問題：`sels` 以前永遠 allocate `LB_SEL_MAX`（16,384 × 17 B ＝ 278 KB），
改成按實際需要（隨機佈局 ＝ px 個），所以 9,600 個 group 的 variant 3 才裝得落 2 MB PSRAM。

**2026-11-25 補三：通道級隨機（每個通道一條 entry）**（variant 4：`write` 依次 R／G／B／W，
同一粒燈的四個通道由四個唔同 entry 寫 → 9,600 條 entry／9599+ 條單顆 run）：

| 佈局 | 6 B 表 | runs | 倍數 |
|---|---|---|---|
| 2,400 粒 × 4 通道（9,600 條 entry） `apply` | **1,589 µs** | 12,144 µs | **7.64×** |
| 同上 `apply_dither` | 2,904 µs | 41,957 µs | 14.45×（見下註） |
| 2,400 粒 × RGB（2,400 條 entry） `apply` | 652 µs | 3,575 µs | 5.48× |
| 同上 `apply_dither` | 4,765 µs | 16,529 µs | 3.47× |

**每條 entry 的成本**：runs ≈ **1.27 µs／entry**（`% nv` ＋ job／aprog 追蹤），
6 B 表 ≈ **165 ns／entry**（讀 6 B ＋ 查值 ＋ 寫）。所以 entry 越細、越散，差距越大。

註：`apply_dither` 對 R／G／B／W 係**跳過**（同 run 路徑語義一致、唔會亂寫），所以
14.45× 主要係「跳得快」，唔係真的抖動工作；真正做抖動的係下面兩行（RGB）。

**上限總結**（9,600 條 entry 級）：配對層 apply ＝ **1.6–3.0 ms**（6 B 表）vs
**12–19 ms**（runs）。成本由「模式點寫」變成「entry 數」。

**2026-11-25 補四：一幀的總成本（最極端）**。9,600 px 一次過量「全尺寸值流 ＋ 9,600 條
entry」會 OOM／重開（entries 64 B × 9,600 ＋ groups／sels ＋ build 暫存 ≈ 2.4 MB > 2 MB
PSRAM），所以分兩段量再相加（同一塊板、同一日）：

| 最極端佈局 | 值流（效果層） | apply（配對層） | **一幀總成本** | 20 ms 預算 |
|---|---|---|---|---|
| 9,600 px、每粒一條 entry（6.32×） | 28,800 值 × 138 ns ≈ 3.98 ms | 3.01 ms | **≈ 7.0 ms** | ✅ 142 fps |
| 同上，用舊 runs 路徑 | 3.98 ms | 19.03 ms | **≈ 23.0 ms** | ❌ 43 fps |
| 2,400 px × 4 通道（7.64×） | 7,200 值 × 48 ns ≈ 0.35 ms | 1.59 ms | **≈ 1.9 ms** | ✅ |

值流單價用今次 session 早前在同一塊板量的：9,600 個值 48.3 ns／值、≥28,800 個值
138.2 ns／值（PSRAM 順序寫）。**結論：配對層換表之後，最極端佈局的一幀由 23 ms
（跌出 50 fps）變成 7 ms（142 fps）；成本重心由配對層搬去效果層的值流生成。**

### 7.218 2026-11-25（Task 7／8 收尾：舊 plan 去 8 條上限；計劃剔號補齊）

**Task 8 Step 5（舊 `nc_px_plan_t` 的 8 條上限）**：唔拆整條舊 path（`nc_px_pair_apply／
apply12／canvas12_to_8` 仍然係 `effect_bench`／`pipe_bench` 的量測基準），而係拿走
上限本身：

```c
typedef struct { uint8_t njobs, skipped; uint16_t px, jobcap; nc_px_job_t *job; } nc_px_plan_t;
esp_err_t nc_px_show_plan(..., nc_px_plan_t *out, nc_px_job_t *jobs, uint16_t jobcap);
```

容量唔夠會計入 `skipped`（明示，唔會靜靜 drop。舊版 `njobs < 8` 直接停，`skipped` 都唔加）。
4 個呼叫點按 mode entry 數提供容量：`nc_test_action`（板上的 prog_bench／bpp 自測）、
`pxShow_test`、`pxMap_bench`、`pxLayout_test`。全套 host 測試綠；EffectPerf 映像建置 OK（33 s）。

**Task 8 Step 7（上板量記憶體）**：SuperMini ＋ EffectPerf 映像、
`python tools/nc4.py --port COM29 status sys`：

| 項目 | 數值 |
|---|---|
| `s_tbl` 靜態大小（`nm --print-size nc_px_asset.c.obj`） | **12 B**（舊版 8,386 B） |
| 開機剩餘 internal（boot log） | **211,615 B**（最大連續 131,072） |
| `h_dma` | **203,827 B** |
| `h_ps` | **2,082,872 B** |

註：free heap 同改前一樣（211,615 B）——BSS 縮細嘅 8,374 B 被 linker 段對齊吸收，
唔會變成 free heap。真正的收益係「唔再有 8.4 KB 常駐 BSS」＋「效果多過 32 個唔會被 drop」。

**計劃書**：Task 1–5 的 28 個步驟已經補勾（實作 2026-11-24 完成並上板驗證，見
`night-report-2026-11-24.md`）；Task 6（可選、chunked DMA）保持未勾；Task 7 Step 5、
Task 8 Step 5／7 全部完成。計劃只剩「Task 6 可選」未做。

### 7.219 2026-11-25（Task 6 改寫：展開＋轉置一次過；host 原型逐 byte 全過）

**為什麼改寫**：原 Task 6 係 chunked DMA，但 §7.199 已證 async 已經重疊（frame ≈
max(encode, 18 ms)），chunk 只降低單次延遲；§7.201 量到 SWAR 轉置只有 1.22×
（22.52 → 18.51 ms），瓶頸係 **gather**（每個 byte index 要由 16 條 lane 各讀 1 B），
唔係移位算術。所以改成 FastLED wave3 的形狀：**每 16 個輸入 byte 直接產生 24 個 u16**
（48 B），唔經每條 lane 的 packed 中間緩衝（16×600 舊路徑要寫＋讀 172.8 KB）。

**新 API**（`nc_pixel_encode.c`／`nc_pixel_core.h`）：

```c
uint32_t nc_px_codec_pack_bus(nc_pixel_codec_t *const codec[], const uint8_t *rgbw,
                              uint32_t px, uint8_t *out, uint32_t lanes, uint32_t bus_width);
```

- 每顆燈對每條 lane 呼叫一次 `nc_px_codec_lane_px()`（抖動狀態照樣逐顆推進）；
- 每個線材 byte 做 8×8 SWAR 轉置，直接逐 tick 寫 bus word（16-bit = little-endian）；
- 唔經 `wave_pack`、唔經 `merge8`、冇 172.8 KB 中間緩衝；只寫 active ticks
  （reset 由呼叫端保持 0，同舊路徑一致）。
- **8-bit／無抖動廣播快路徑**：production 16×600 的 16 條 lane 共用同一份 payload 與
  codec 設定，`lane_px()` 對每條 lane 回同一個 byte ⇒ 只需編一次、把 mask 廣播成
  all／0；有抖動（bits>8 或 mode≠0）才逐 lane 推進＋轉置。

**Host 驗證**（`tools/hosttest/pixel_test`，新舊路徑逐 byte 對拍）：

| 配置 | 結果 |
|---|---|
| 8 lane／8-bit bus／WS2812／bc=3 | 相同 |
| 16 lane／16-bit bus／WS2812／bc=3 | 相同 |
| 16 lane／16-bit bus／WS2812W／12-bit dither／bc=3 | 相同 |
| 12 lane／16-bit bus（高 4 lane 空）／bc=4 | 相同 |
| 16 lane／16-bit bus／bc=8（高速時序） | 相同 |
| 8 lane／8-bit bus／spatial dither／bc=3 | 相同 |

`pixel_test` **360 checks 全過**（另加「全亮→全暗、16-bit 高位 byte 要清 0」的換幀測試）；
`bash tools/hosttest/run_all.sh` **20/20 全綠**。

**順手修一個真 bug（16-bit 高位殘留）**：`i80_encode` 的高位 byte 原本用
`nc_px_codec_pack_merge8()`（OR）。高位 byte 只會 0→1，lane 由亮變暗時會殘留
（16-bit 板會半邊「卡住」）；低位（off=0）與高位（off=1）是不同 byte，用
`merge8_store` 不會互相覆蓋。已改成兩組都用 store；8-bit 路徑行為不變。
呢個必須在 A/B 之前修，否則舊 path 的殘留位會被誤認為新 path 的錯。

**未做（等 16-lane 硬件）**：

- Step 0：現行 async 基線（`frame_us`／`enc_us`／`tx_us`／`inflight`）。
- Step 2：`python3 modules/lab/i80_pack_lab/run_ab.py --port <PORT> --px 9600 --variant 17 --reps 8`
  → `bus_old_us`／`bus_new_us`／`bus_ok`。
- Step 3：快 ≥20% 才接 production；現時 production 仍然係 `wave_pack` + `merge8`
  （唔想未量就換路徑）。

**Host 速度參考（x86，唔可外推）**：600 px × 16 lane、16-bit、bits=8，
舊路徑 0.117 ms → 新路徑 0.043 ms（2.72×，逐 byte 相同）。真機要等 variant 17。

**建置**：EffectPerf（704.2 KB）與 Zero-Show（685.8 KB）都 rc=0。
**Bench 已備好**：`nc_layout_bench.c` variant 17（舊路徑 vs 新 API，同一份 payload、
逐 byte 比對）；host 側 orchestration 在 `modules/lab/i80_pack_lab/run_ab.py`。

### 7.220 2026-11-24（Task 6 上板：24.0 → 6.36 ms（3.77×）；production 已接；修爆棧＋單 lane 回歸）

**板**：ESP32-S3（4 MB flash／2 MB PSRAM，MAC 24:ec:4a:2c:59:60），經 NC4 OTA
（`tools/ota.py`）上 EffectPerf／Matrix-LED-Textkit，毋須 download mode。

**先撞到一個爆棧（已修）**：任何 `0xF077`（連 variant 0）都會 panic 重啟。
decode0 任務 stack 只有 **3,072 B**，而 `on_layoutbench` 在回覆 JSON 由 `j[800]`
加到 `j[1200]` 之後，frame 係 **2,272 B**（objdump `entry a1, 0x8e0`），再加
`snprintf`／layout build／apply 就爆。改成 `static char j[1200]` 後 frame
**1,168 B**（`entry a1, 0x490`），variant 0 即刻正常。教訓：decode handler 的
大緩衝一律 static／heap，唔好放 stack。

**bench A/B（同一塊板、同一份 payload、逐 byte 對拍）**：

| px | 舊路徑 | 新路徑 | 倍數 | bus_ok |
|---|---:|---:|---:|---:|
| 9,600（16×600） | 24,018 µs | **6,365 µs** | **3.77×** | 1 |
| 2,400（16×150） | 4,765 µs | **1,166 µs** | **4.09×** | 1 |

reps=16 重跑：6,365／1,166 µs，同 reps=8 一樣。

**production 接線**（`i80_encode`）：
- 一次過 `nc_px_codec_pack_bus()`；刪走 8 個 packed 中間緩衝（16×600 省 43.2 KB PSRAM）。
- **單 lane／8-bit 專用快路徑**：1 lane 時逐 tick 廣播比舊 `merge8` 慢
  （64 px 實測 **840 µs** vs 舊 357 µs），所以 1 lane 用
  `nc_px_codec_wave_frame()` 的 LUT memcpy；之後 **139–165 µs**（快舊 ~2.2×）。
- 16-bit 高位 byte 的 OR→store 修正保留（§7.219）。

**上板驗證（Matrix、1 lane、8-bit、64 px、tests 映像 `0xF061`）**：

| 項目 | 值 |
|---|---|
| render fps | 50 |
| frames | 1,391 |
| fail | 0 |
| tx_us | 6–18 µs |
| enc_us（pack_bus 廣播） | 840 µs（回歸） |
| enc_us（單 lane 快路徑） | **139–165 µs** |

**仍然未做**：16-lane × 16-bit 實機（冇板）。bench 的 16-lane 數字係同一份 C
在板上跑，但未經真實 16 條線；Step 0 的 async 基線亦未量。

**操作筆記**：
- OTA：`python3 tools/ota.py --port <PORT> <image.bin>`；唔使 BOOT。
  本專案 TinyUSB composite 下 esptool 的自動 reset 無效，要人手 BOOT 才會入
  download mode。
- 換 project 後 `/data/config/tasks.json` 會沿用舊 level（render／pixel=-1）→
  `0x1103 STATUS_SET {"System":{"fs_format":1}}` ＋ REBOOT 重新 seed（會清 `/data`）。

### 7.221 2026-11-24（版本一致性：status／OTA／image 同一個 `PROJECT_VER`；IDF 版本寫法）

**問題（用家指正）**：每次測試的版本字串對不上。

- `status sys.fw` 硬編 **`0.1.2`**；
- OTA `0x2207`／image app descriptor 係 **`197e1e0-dirty`**；
- `tools/ota.py` 的 BEGIN `fw_ver` 又係 **`ota-YYYYMMDD-HHMMSS`**（每次不同）。
- 另外 build dir 會 cache `PROJECT_VER`：同一份 code，EffectPerf image 係
  `197e1e0`、release image 係 `197e1e0-dirty`（configure 時間不同）。

**修正**：

1. `status_put_sys()` 的 `fw` 改用 `esp_app_get_description()->version`
   （即 build 時的 `PROJECT_VER`），移除硬編 `FW_VERSION "0.1.2"`。
2. `tools/ncbuild/env.py` 新增 `project_ver()`（`git describe --tags --always --dirty`）；
   `builder.py` 每次 `idf.py` 都傳 `-DPROJECT_VER=...`，build dir 不會沿用舊值。
3. `tools/ota.py` 預設由 image 的 `esp_app_desc_t`（offset 0x30，32 B）讀 version，
   唔再用 timestamp；可用 `--fw-ver` 明確覆寫。
4. `info`：`status sys.idf` 仍然係 `esp_get_idf_version()`，即 v6.0.3。

**驗證（同一塊板、同一 image）**：

| 來源 | 版本 |
|---|---|
| image app descriptor（`tools/ota.py` 印） | `0c37516-dirty` |
| OTA `0x2207` | `0c37516-dirty` |
| `status sys.fw` | `0c37516-dirty` |
| `status sys.idf` | `v6.0.3` |

**IDF 版本**：`~/esp/esp-idf` 實測 `idf.py --version` = **v6.0.3**（git `76f5dedd`）；
`v6.1.0` tag **不存在**（只有 `v6.1`／`v6.1.1`）。文件已統一：macOS 寫 v6.0.3，
WSL 寫 v6.1／v6.1.1，唔再寫 v6.1.0。若用家想把 macOS 升到 v6.1.x，要另開 Task
（clone／install／rebuild，不能只改文件）。

### 7.222 2026-11-24（6 B 表放 internal vs PSRAM；flatify 成本；Flash 持久化評估）

真機 EffectPerf、9,600 px、0xF077 variant 20／21（min of 5）：

| 佈局 | flatify（internal） | apply（internal） | flatify（PSRAM） | apply（PSRAM） |
|---|---:|---:|---:|---:|
| 500 組（nflat 4,500） | **0.375 ms** | **1.225 ms** | 2.077 ms | 1.746 ms |
| 完全隨機（nflat 9,600） | **14.538 ms** | **3.006 ms** | 19.820 ms | 5.079 ms |

**用語（避免誤會）**：下表 `flatify` 係**建表速度**——**換場時一次性**，唔係每幀；
每幀只用 `apply` 那欄。同一個 mode 播放期間唔會再建表。

**結論**：
1. **flat 表放 internal 才快**：PSRAM 版 apply 慢 42%（500 組）／69%（隨機）；
   同之前的實作量測一致。**唔應該改放 PSRAM**。
2. **flatify 本身係換場一次性成本**：500 組 0.375 ms（可忽略）；**完全隨機 14.5 ms**
   （大過每幀 apply 的 3 ms，但只做一次）。
3. **Flash 半永久化唔值得**：EffectPerf 映像冇 `/data`（write/read = 0 µs，量唔到），
   但用快取實測推算：12.5 KB → 10 ms（≈1.25 MB/s），57.6 KB ≈ **46 ms**；
   比重新 flatify 的 14.5 ms（隨機）慢 3×，比 500 組的 0.375 ms 慢 120×。
   → **每次換場重新 flatify 就好，唔好寫 Flash。**

**pipeline 的 32 條值流**（同場確認）：係**每個 mode** 的**不同效果數**（值流條數），
唔係 mode 數；一個 mode 有 >32 個不同效果時 `nc_pipe_aprog_publish()` 會靜默 return。
最後一個固定上限，待改動態。

### 7.223 2026-11-24（Flash 持久化量測受阻：FAT 被 MSC 鎖住）

用家提出：flat 表可否半永久化存 Flash，換場前用 DMA／預讀取回，避免 14.5 ms 建表？

- 新增量測指令 **0xF07B FLATREAD**（讀 `map/matrix.json` 或 `/flat_bench.bin`，回 `{ok,bytes,us}`）。
- 上板後**讀取回 `err=open`**：`/data` 的 FAT 被 MSC 佔住（上傳／讀取都 `err_busy`），
  連讀都開唔到檔。這是之前已記錄的裝置狀態問題（要斷電重插，或把 `system.json` 的
  `links[].msc` 設 0）。
- **在解鎖之前量唔到真數字**；現有推算：快取 12.5 KB → 10 ms（≈1.25 MB/s），
  57.6 KB ≈ **46 ms**，比重新 flatify 的 14.5 ms 更慢。
- 另外：FAT 讀取走 SPI flash／cache，唔係「DMA 繞過 flash」；播放時大量讀檔會同
  XIP 爭 flash 頻寬，pair 任務亦會被阻塞（50 fps 下 46 ms ≈ 2–3 幀）。
- **結論（待解鎖後覆核）**：預讀仍然慢過重建，維持「換場時 flatify」。

### 7.224 2026-11-25（預讀可行性：57.6 KB 由 PSRAM 搬去 internal = 2.10 ms）

用家指出：預先讀取可以用背景時間，換場時就唔佔 CPU；現場 flatify 會佔 CPU。
呢個角度正確，所以量了「搬表」成本（EffectPerf、0xF077 variant 22）：

| 動作 | 時間 |
|---|---:|
| flatify（隨機、internal） | **14.5 ms**（換場時 CPU） |
| flatify（500 組） | **0.375 ms** |
| **memcpy 57.6 KB PSRAM → internal** | **2.10 ms**（≈27 MB/s） |

即係：如果表已經喺 PSRAM／flash-mmap，換場只需 **memcpy 2.1 ms**，比 flatify 隨機快 7×。

**但要先有「預讀」**：
- FAT 讀取係 CPU＋SPI flash，冇 async DMA 直入 RAM；背景讀 57.6 KB 約 46 ms（推算），
  會同 XIP／effect 爭 flash。
- 更好嘅做法係 **專用 raw partition ＋ `esp_partition_mmap`**：免 FAT、免 CPU 解檔，
  換場 memcpy 2.1 ms（或直接 XIP 用，但每幀讀 flash 會慢）。
- 真實 500 組 layout 的 flatify 只 0.375 ms，預讀只對「完全隨機 ＋ 頻繁切換」有明顯價值。

### 7.225 2026-11-25（可以放幾多張 flat 表？PSRAM／Flash 實測預算）

**實測基準（S3 Zero、9,600 px、1 lane）**：`free_ps = 1,763,092 B`（≈1.68 MB）、
`free_int = 189,767 B`（≈185 KB）、FAT `free = 667,648 B`（≈652 KB，總 852 KB）。

**每張表（6 B／顆）**：

| px | 一張 flat 表 |
|---:|---:|
| 64 | 384 B |
| 2,400 | 14,400 B（14.1 KB） |
| 9,600 | 57,600 B（56.3 KB） |

**可放張數（9,600 px）**：

| 位置 | 預算 | 張數 |
|---|---:|---:|
| PSRAM（保留 256 KB 給其他） | 256 KB | **4** |
| PSRAM（保留 512 KB） | 512 KB | **9** |
| PSRAM（用盡） | 1.68 MB | **30** |
| FAT（全部 free） | 652 KB | **11**（4 KB cluster → 實際約 10） |
| FAT（只用一半） | 326 KB | **5** |
| 專用 raw partition（要重分割） | 1 MB | **18** |

**2,400 px 版本**（14.4 KB／張）：PSRAM 512 KB → **36 張**；FAT 652 KB → **45 張**。

**實務結論**：
- 真正需要「同時存在」的只有 **當前 ＋ 下一張**：2 × 57.6 KB ＝ **115 KB PSRAM**，
  對 1.68 MB 的 free 係 6.5%，完全夠。
- 「所有 mode 都預先放好」：9,600 px 最多 FAT 約 10 張／PSRAM 30 張；
  但每張仍要 46 ms 讀（FAT）或 2.1 ms memcpy，所以張數唔係主要限制，**讀取時間才是**。
- 建議：**雙緩衝（current＋next）放 PSRAM**，切換時 memcpy 入 internal（2.1 ms）；
  要免 FAT 就開 1 MB raw partition（18 張）。

### 7.226 2026-11-25（真實配對地圖的 flatify：0.55 ms，不是 14.5 ms）

用 0xF07D 量**真實 layout**（9600 project、501 組 map、mode `full256` 覆蓋 9,600 px）：

| 指標 | 值 |
|---|---:|
| runs | 1（`full` 一條連續段） |
| nflat | 9,600 |
| flat 表大小 | 57,600 B |
| **flatify** | **537–564 µs（≈0.55 ms）** |

**修正之前的講法**：14.5 ms 係 bench 的「完全隨機 permutation」（9,598 條 1 顆 run）
worst case；**真實配對地圖係一張大表慢慢建立**，run 少而長，flatify 只 0.55 ms
（500 組 bench 亦只 0.375 ms）。所以：

- 換場 flatify **唔係問題**（<1 ms）；
- 真正貴的是 **layout 建立／快取載入**（build 40–137 ms、cache load 10 ms）；
- 「播放時預建下一張」仍然可行，但主要價值在 **預建 layout ＋ flat**（總共約 11 ms），
  唔係避免 14.5 ms；
- 一張 staging 表 57.6 KB 放 PSRAM 可以（current＋next 兩張），唔需要全部 mode 都放。

**下一步設計**：模式下播放時用 idle slice 預建下一個 mode 的 layout＋flat；
切換時 swap／memcpy（2.1 ms），達到「即時切換」。

### 7.227 2026-11-25（極端情況效能下限：隨機 9,600 px 全鏈成本）

用家要求「完全隨機」作為**性能下限**（唔係未來場景）。真機 EffectPerf、9,600 px：

| 階段 | 時間 |
|---|---:|
| layout build（9,598 條 run） | **152.1 ms** |
| flatify（runs → 6 B 表，internal） | **14.5 ms** |
| flatify（PSRAM） | 19.8 ms |
| 每幀 apply（6 B 表、internal） | **3.0 ms** |
| 每幀 apply（行 runs，冇表） | **12.0 ms** |

**切換下限（冇快取）＝ 152.1 ＋ 14.5 ＝ 166.6 ms**，之後每幀 3.0 ms。
（隨機 layout 的表 >32 KB，現行快取會跳過，所以冇「快取載入」可省。）

**分段可行性**：
- **flatify 14.5 ms**：完全可分（線性掃 runs，狀態＝run index／段內 offset／cursor／c）。
- **layout build 152 ms**：可分但複雜（bucket 填充 O(entries) + 合併 O(px)），係主要成本。
- **apply**：每幀必須掃完全部 px，**唔可以跨幀分段**（會撕裂畫面）；只可以在幀內分 chunk 串流。
- 串流來源如果係 FAT：57.6 KB × 50 fps ＝ 2.88 MB/s > FAT 實測 ~1.25 MB/s → 唔可行；
  raw partition／mmap 讀速待量（SPI flash 理論較高，可能 5–8 ms/幀）。

**記憶體**：apply 用 internal 最快；PSRAM 版 5.08 ms/幀仍然 <20 ms，可接受；
所以「一定要 PSRAM」唔成立——internal 預設，PSRAM 只係 staging。

### 7.228 2026-11-25（統一模型：flat 一律 PSRAM；真實 9,600 px 實測）

用家定案：**唔分大小，flat 表一律放 PSRAM**（6 B/px 會隨 px 長大，internal 唔係穩定容量）。

改動：`nc_px_layout_flatify()` 預設 `place_psram = true`；`flatify_place()` 留給量測／例外。
真機（9600 project、501 組 map、mode full256、9,600 px、1 run）：

| 指標 | 值 |
|---|---:|
| flatify | **550 µs** |
| apply（flat in internal） | **3.07 ms** |
| apply（flat in PSRAM） | **5.37 ms**（+2.3 ms／幀，仍然 <20 ms） |

**建表／存 Flash 的結論**：
- **唔應該開機建好全部寫 Flash**：FAT 寫 57.6 KB ≈ 1.2 s 級（12.5 KB→265 ms 推算），
  讀 57.6 KB ≈ 46 ms，比即場 flatify 0.55 ms 慢 80×；仲有磨損同 MSC 鎖問題。
- 需要同時存在嘅只有 **current ＋ next** 兩張：2 × 57.6 KB ＝ 115 KB（PSRAM free 的 6.8%）。
- 切換流程：layout 由快取 10 ms（或 build）＋ flatify 0.55 ms ≈ 11 ms；要 0 ms 就播放時預建下一張。
- map 本身開機已 scan 入 RAM，切換唔需要再讀 map 檔。

### 7.229 2026-11-25（playlist 預建下一張 ＋ swap 換場：246 µs；FAT/MSC 鎖已解）

**實作**：
- pair 常駐兩份 layout＋flat：`layout`（當前）＋ `next_layout`（playlist 下一個）。
- `content_prepare_next()`：播放時按 `registry.list` 次序預建（layout 快取／build ＋ flatify PSRAM）。
- `content_swap_next()`：切換只 swap layout／assets 指針，唔重建。
- 0xF079 加 `mode／show_nlist／next／next_ready／next_us／next_why`。
- Kconfig `NETCORE_USB_MSC_FORCE_OFF`（recovery：唔交碟，解 FAT 鎖）。

**真機（9,600 px、4 個 mode）**：

| 動作 | 時間 |
|---|---:|
| 預建下一張（g500，500 runs） | **19.7 ms** |
| 預建下一張（full9600，1 run） | **12.2 ms** |
| **切換（swap）** | **246 µs**（原本 rebuild 40–150 ms） |
| 每幀 apply（PSRAM flat） | 5.43 ms、fps 49.7–50.7 |

**FAT 被 MSC 鎖**：`system.json` 的 `nc4.links[].msc` 原為 1；用 recovery build
（FORCE_OFF）解鎖後上傳修正 config（`msc:0`），再回復正常映像；現時 `status storage`
= `mode:"app"、app_ready:1`，上傳／刪檔正常。

**注意**：device 上殘留舊 mode（id 撞）會令 playlist 的下一格載入失敗；已清走並重上
9600 內容；正式 Zero-Show 只有 1 個 mode，所以 next 為空（正常）。

### 7.230 2026-11-25（pipeline 去固定 32：40 個效果 mode 真機驗證）

`nc_pipeline.h` 的固定陣列（`nv[32]`／`aprog[32]`，3 份 ≈52 KB）改成
**按 naprog 配置／倍增**（PSRAM），frame 只傳 view 指標；effect 的 wave 指標陣列同樣動態。
冇再引用 `NC_PIPE_APROG_MAX`。

真機（9,600 px、43 個效果、mode `many40` 用 40 個不同效果）：

| 指標 | 值 |
|---|---:|
| jobs／runs／naprog | 40／40／**40** |
| effect frames | 627（有出幀） |
| fps | 49.9 |
| pair apply | 4.36 ms |
| 預建下一張 full9600 | 12.2–13.4 ms |
| 切換 full9600 | swap（jobs=1、next 已預建） |

之前 >32 會 `publish` 靜默 return（唔出 frame）；現在 40 個正常。

### 7.231 2026-11-25（flat chunk 預取：lab 有效、production 未見增益；Kconfig 預設關）

- 新增 `nc_px_layout_apply_range()`（6 B 表分段套用）＋ host 測試 [13] 逐 byte 對拍。
- pair 加 `NETCORE_PIXEL_APPLY_PIPE`（3 × 8 KB internal chunk、core0 worker memcpy，
  pair 只讀 internal；預設 **n**）。
- **bench（EffectPerf variant 23，9,600 px）**：

| 佈局 | direct PSRAM | internal | pipe 4 KB | pipe 8 KB | pipe 16 KB |
|---|---:|---:|---:|---:|---:|
| 500 組（4,500 顆） | 1,602 µs | 1,057 µs | 1,528 | 2,388 | **1,455** |
| 1 條 run（4,800 顆） | 5,027 µs | 2,653 µs | **1,587** | 2,526 | 1,638 |

- **production（9600、mode full256、9,600 px）**：`pipe=1、pipe_ok 540、pipe_fail 0`，
  但 apply 仍然 **4.99 ms**（同 direct 5.37 差不多），未達 bench 的 1.6 ms。
  懷疑 worker（core0）同 effect 爭 core／PSRAM 頻寬，或 chunk 邊界效應；
  已保留 Kconfig（預設關），未有 production 收益前不啟用。
- `flat_err`（layout + 0xF079）已加：6 B 表建唔到會 log 原因，唔再靜默降級。

### 7.232 2026-11-25（apply 優化實驗：RGB 專用／pipe core／值流 internal 全部無效）

真機 9600、mode full256（9,600 px、1 run、RGB、6 B 表 PSRAM），每項獨立量測：

| 實驗 | apply | 對照 |
|---|---:|---:|
| 基準（direct PSRAM） | 4,991–5,388 µs | — |
| uniform-RGB 專用內圈（去掉 switch） | 5,005 µs | **無增益** |
| pipe core0、8 KB chunk（ok 620、fail 0） | 5,422 µs | **無增益** |
| pipe core1、16 KB chunk | 5,422 µs | **無增益** |
| 值流 pool 放 internal（≤48 KB/塊） | 5,388 µs | **無增益**（many40 4,699） |

**解讀**：
- bench 的 pipe 1.6 ms（4,800 顆、vals 可能 internal）唔可以直接類比 production；
- production 5.4 ms ≈ 0.56 µs/px，主要係「flat 57.6 KB PSRAM 讀 + 值流 57.6 KB 讀 +
  環 38.4 KB PSRAM 寫」的合成成本，唔係 switch／單一指標；
- 5.4 ms ＝ 20 ms 預算的 27%，仍然可接受。

**保留的改動**：
- `flat_uniform`＋RGB 專用內圈（混合表照行通用路徑；無害）；
- 值流 pool：每塊 ≤48 KB 放 internal（平衡 SRAM／PSRAM，省 PSRAM；冇速度壞處）；
- pipe（`NETCORE_PIXEL_APPLY_PIPE`）預設關，只留 lab。

**下一個值得試**（未做）：uniform RGB 用 **4 B 表**（dst16＋src16，write/aprog 由 layout
統一）→ 讀取 57.6 → 38.4 KB；或量 cache miss／PSRAM 頻寬再決定。

### 7.233 2026-11-25（4 B 表 bench 潛力大；production 接線後板 USB 消失 → 已回退）

**bench（EffectPerf variant 24）**：uniform RGB、單 aprog 的 4 B 表（dst16＋src16）：

| 佈局 | 6 B（direct PSRAM） | 4 B | 比例 |
|---|---:|---:|---:|
| 500 組（4,500 顆） | 1,602 µs | **777 µs** | 2.06× |
| 1 條 run（4,800 顆） | 5,027 µs | **923 µs** | 5.45× |

→ 4 B 表值得做，但**production 接線後出事**：上板（9600、full256）後
`/dev/cu.usbmodem*` 完全消失（OS 層都冇 USB device），懷疑 app 喺 USB 初始化前
panic／卡住。因為冇 CDC 就冇 OTA，**要斷電重插；如果仍然冇 port，就要 BOOT＋插電
入 download mode，再用安全映像 flash**。

**處理**：
- 已把 production 的 4 B 表改動 **回退**（`nc_px_layout`／header／host test），
  repo 回到已驗證狀態；只保留 bench variant 24（EffectPerf 用）。
- 已重建安全映像：`artifacts/ESP32-S3-Zero.bin`（Zero-Show，64 px）。
- 板上前一次上傳的內容係 9600 測試集；恢復後要重新上傳 Zero-Show 內容。

**教訓**：新增表格式一定要先喺 EffectPerf／lab 驗證完整 boot，再入 production；
今次係直接上 9600 production，出事後冇遠端 recovery。

### 7.234 2026-11-25（零件時間圖＋FPS 穩定度工具）

- 新增 `tools/pixel_parts_time_fig.py` → `docs/assets/pixel-pairing/parts-time.png`：
  每幀 20 ms 預算、16×600 線路 18 ms vs encode 6.4 ms、一次性成本（cache 10 ms／
  build 40–152 ms／flatify 0.55–14.5 ms／預建 12 ms／swap 246 µs）、記憶體佔用。
- **FPS 穩定度**：render loop 逐幀記錄 dt（µs），統計 n／avg／sd／min／max／bad
  （|dt-target| > 20%），1 ms histogram（0–63 ms）；0xF081 讀、payload 1 清零。
- 工具 `tools/fps_trace.py`：輪詢 0xF081，印 target／avg／sd／max／bad／hist top，
  判 STABLE／BORDERLINE／UNSTABLE；可出 CSV 同 PNG（histogram＋fps 時間線）。
- **未上板驗證**：板嘅 USB 仍未返（見 §7.233），tool 只做過語法／編譯檢查。

### 7.235 2026-11-25（時間銀行：deadline 時鐘＋slack，吸收臨時尖峰）

用家要求：「空閒時儲起多餘時間（有上限），尖峰時釋放，之後再補回；平時要追得準」。

- 新模組 `nc_fps_clock`（純 C，可 host 測試）：deadline 固定在 grid；早完成 → 存
  `slack`（上限 Kconfig `NETCORE_PIXEL_SLACK_MS`，預設 50 ms）；遲到 → 先花 slack，
  deadline 留 grid（下一輪縮短等待追返）；存款不足 → `overrun`，deadline 重設
  `now + period`（唔爆追）。
- render 節拍由「固定週期 timer」改成「一次性 timer ＋ deadline 時鐘」。
- 0xF081 新增 `slack_us／catchup／overrun`；`fps_trace.py` 會顯示。
- Host 測試 `fpsclock_test`（5 組情境）＋全套測試 **全部通過**。
- **未上板**：板 USB 仍未返（§7.233）。

### 7.236 2026-11-25（修正：timer 仍然係設定週期；slack 只做緩衝／判定）

- 依用家指示：節拍**仍然係 `esp_timer_start_periodic(frame_interval_ms)`**，
  唔再用一次性 timer＋deadline 追趕；時間緩衝唔會改週期。
- slack 的用途改為「吸收判定＋指標」：早完成存入（上限 `NETCORE_PIXEL_SLACK_MS`，
  預設 50 ms，**初始就滿**）；遲到由緩衝吸收 → `catchup`；吸收唔到 → `overrun`。
- 0xF081 顯示 `slack_us／catchup／overrun`；`fps_drift.py` 可重複量 ppm，
  換算兩塊 ESP 的建議強制同步間隔。
- Host tests 全綠（含 `fpsclock_test` 5 組）；Zero-Show 建置成功。
- **未上板**：板 USB 仍未返（§7.233）。

### 7.237 2026-11-24（driver 層定案：硬件先、driver 後；LED 真係由 JSON 生效）

**起點**：`ports/hardware/S3/ESP32-S3-SuperMini/drivers.json`（未 track）—— 檔名多一個 `s`、
內容係舊專案 `slave/config.json` 的 flat 寫法（SPI／I2C／UART／PIN／I80 全部帶 GPIO）。

| 問題 | 事實 |
|---|---|
| 檔名 | 工具鏈只認 `driver.json`（`firmware/main/CMakeLists.txt`、`tools/board.py`）→ 成個檔 0 讀者 |
| 分層 | 硬件段落（PIN／SPI／I2C／I80／UART）寫入 driver 層 → 腳位有兩個出處，其中一個永遠係死資料 |
| schema | 舊 `GPIO:{spi:-1}` 寫法；新規矩係 `bus:{type,index}` ＋ `profile` |
| 空轉段 | `RMT`／`PARLIO`／`IMU` 在 firmware／`ports/_chips/` 都唔存在 |
| 真相 | LED lane 一直只係 Kconfig（`CONFIG_NETCORE_PIXEL_I80_*`）；`wiring.json` 的 I80 段得個註解 |

**定案**：driver 層**唔准寫腳位**；硬件先（`wiring.json`）→ `driver.json` 用 `bus` 引用 →
`tools/ncportgen.py` 併埋生成 `nc_led_cfg_t` → render 讀 struct（零 JSON 解析）。

**改動**：

| 檔案 | 做乜 |
|---|---|
| `firmware/components/sys/config/include/nc_cfg_types.h` | 新 `nc_led_cfg_t`（backend／bus／lanes／px／fmt／pins／timing）＋ `nc_led_backend_t` |
| `nc_cfg.h`／`nc_cfg_defaults.c` | `nc_cfg_defaults_led()`；`nc_port_led()` 用 weak（host test 冇生成檔回 NULL） |
| `tools/ncportgen.py` | 讀 `driver.json` 的 `LED`；由 `wiring.json` 的 `I80`／`SPI` 解析腳位；驗 schema（pins／lanes≤width／px／format↔order／timing）；`--project` 判斷「project 覆寫 pixel → board LED 讓位」 |
| `nc_render_task.c` | 三態：冇宣告→Kconfig；`enable=0`→只留 mock；`enable=1`→JSON 決定 backend／px／format／timing／pins。`MOCK_ONLY` 永遠贏 |
| `firmware/main/CMakeLists.txt` | ncportgen 傳 `--project`；project `sdkconfig.defaults` 加入生成物依賴 |
| `tools/board.py` | 守門：`drivers.json` 手誤、driver 層硬件段、`GPIO`（USB／`xsmt`／舊單線段例外）、`bus` 指唔到、LED schema、與 sdkconfig 的 `PIXEL_I80_*` 對帳、後端未編入 Kconfig |
| `ports/.../ESP32-S3-Matrix`、`.../ESP32-S3-Zero` | 腳位搬入 `wiring.json` 的 `I80`；`driver.json` 的 `LED` 改新 schema（值與 Kconfig 逐項相同） |
| `ports/.../ESP32-S3-SuperMini` | 刪 `drivers.json`；新 `driver.json`（全 `enable=0`，示範 schema；外接燈具仍然係 project sdkconfig） |

**行為不變的證明**：Matrix（`14,38,…`）同 Zero（`1,38,…`）的 pins／px（64）／format／lanes
與 Kconfig 逐項相同；`Zero-Show2400`／`Zero-Show9600`／`SuperMini-LED-Textkit` 的 project
覆寫了 `CONFIG_NETCORE_PIXEL_*` → `ncportgen` 生成的 `s_led.present = false` → render 完全
走舊路徑（`board.py check` 會 warn 講明邊個贏）。

**驗證**：`board.py check` 0 error；`tools/hosttest/portgen_test/test_led_schema.py` 24 項
（§7.238 加咗 I80／SPI 檢查之後係 34 項）
全過（codegen、讓位、壞 schema 要 build 失敗、分層守門、Kconfig 對帳）；`nc_port.c`
用 IDF 的 xtensa gcc 真編譯。

**未做**：`rmt`／`parlio` 後端（schema 已收，寫了會大聲報錯並跳過該 lane）；
project 層 `driver.json`（外接燈具目前只能經 project sdkconfig；下一步可以收成同一份 schema）。

### 7.238 2026-11-24（修正 §7.237：I80／SPI 型別化入 hardware.json，driver 層只剩裝置參數）

**使用者指正**：「我們不是已經有 `/data/config/hardware.json` 來處理硬件的初始化嗎？」
查證：`nc_cfg_apply_hardware()` 只有 `apply_eth / apply_sdio / apply_pin / apply_pwm /
apply_uart`；`root_keys` 有 `I80` 所以唔會計 unknown，但**冇 `apply_i80`**
→ `/data/config/hardware.json` 的 `I80.data/wr/cs` 改了**完全冇效果、連 warning 都冇**。
§7.237 把腳位生成入 `nc_led_cfg_t.pins[]`，等於繞過這個正路入口，而且多開一個出處。

**改法（照舊專案原有形狀，唔發明新欄位）**：

| 層 | 內容 |
|---|---|
| `wiring.json` → `nc_hardware_cfg_t.i80[]` | `{data[], wr, dc, cs, freq}`；**`bus_width` 由 `len(data)` 推出**（8／16），唔另設欄位；`dc` 是 esp_lcd 必要（舊專案 LCD 由 `PIN` 的 `tft_dc` 給） |
| 同樣 `SPI` → `nc_hardware_cfg_t.spi[]` | `{baud, phase, polarity, sck, mosi, miso}`；時脈式燈鏈（WS2801／APA102）用 |
| `/data/config/hardware.json` | 同一段，開機時由 `apply_i80()`／`apply_spi()` 覆蓋 → **改腳位唔使重 build** |
| `driver.json` 的 `LED` | 只剩 `backend／bus index／lanes／px／format／timing`（`pins[]`／`bus_width` 已刪） |
| `render` | 腳位由 `nc_cfg_hardware()->i80[led.bus]`／`spi[led.bus]` 取；Kconfig 仍然係 fallback |

**驗證**：`board.py check` 0 error；`test_led_schema.py` 34 項全過（§7.239 之後 38 項；含「driver 層冇再寫
pins」、「bus_width 由 data 長度推出」、「nc_cfg_load.c 有 apply_i80 且被呼叫」）；
9 塊板的 `nc_port.c` 全部生成成功；Matrix／Zero／SuperMini／P4-ETH 的 `nc_port.c`、
`nc_render_task.c`、`nc_cfg_load.c`、`nc_cfg_defaults.c` 全部用 IDF 的 xtensa gcc 編過
（-Werror）。**未跑完整 `make.py build`**：本機 sandbox 擋住 WSL（`Wsl/E_ACCESSDENIED`），
要在平日的 shell 跑一次 `python3 make.py build ESP32-S3-Matrix --fresh`。

**副作用（已處理）**：`ncportgen` 對 enable=1 但 `data` 唔係 8／16 支（或 SPI 未填
sck／mosi）的條目由「靜靜跳過」改成 **build 失敗** —— 否則 `driver.json` 的
`bus.index` 會同 `i80[]`／`spi[]` 的 index 錯位。

**遷移注意（上板前睇）**：舊裝置的 `/data/config/hardware.json` 種子是在 I80 還「未生效」
的年代寫的（`I80.enable=0`、`list:[]`）。新 firmware 會把那個 `enable=0` 當成**用戶明確
關閉** → `n_i80=0` → 燈鏈拿不到腳位。要用 **full flash**（`make.py flash … --full`）重新
seed 一次，或者手動把該檔的 I80 段改成新種子的內容。

### 7.239 2026-11-25（第一次在 WSL 真跑：抓到兩個缺陷 —— 讓位次序、產物側錄編碼）

之前只做得到「逐檔 xtensa 編譯」，今次在 **WSL Ubuntu 24.04 / IDF v6.0.3** 真跑
host test 同 build，抓到兩個真缺陷：

1. **讓位要贏過 `enable=0`**：SuperMini 的 board `LED` 是 `enable=0`，textkit project
   用 sdkconfig 開 6 條鏈。`ncportgen` 原本先判「enable=0 → present=true, enable=false」，
   令 render 當成「明確唔用燈」→ 只留 mock lane，**textkit 唔會點燈**。
   改成：project 覆寫 pixel 時，board 段**一律讓位**（`present=false` → render 用 Kconfig），
   唔理 board 段係 enabled 抑或 disabled。`test_led_schema` 加 4 項（現 **38 項**）。
2. **產物側錄 JSON 用了本機編碼**：`tools/ncbuild/artifacts.py` 的 `read_text()`／
   `write_text()` 冇指定 encoding —— Windows（cp950）寫的中文 `note`，WSL（UTF-8）讀就
   `UnicodeDecodeError`，而且係**建置成功之後**才爆在 `previous_size()`。
   改成寫入一律 UTF-8（LF），讀取逐個編碼試（UTF-8 → 本機 → cp950），舊檔仍然讀得返
   （`make.py outputs` 現在列得出 2026-11-23 那兩顆）。

**驗證（WSL，20 核）**：

| 項目 | 結果 |
|---|---|
| `bash tools/hosttest/run_all.sh` | **21/21 OK**（20 支＋上游新加的 `fpsclock_test`） |
| `make.py build ESP32-S3-Matrix --fresh` | 建置完成 **666.4 KB**（89 s） |
| `make.py build ESP32-S3-SuperMini --project …-LED-Textkit` | 建置完成 **666.6 KB** |
| 生成物（真 build 的 nc_port.c） | Matrix `.n_i80=1`（data／wr／dc 來自 wiring）；textkit `s_led = { .present = false }` ＋讓位註解 |
| 修正後重跑 build | 冇 traceback；`previous_size()` 正常顯示 `+0 B`／`-445312 B` |

註：WSL 的 git `core.autocrlf` 未設（Windows 是 `true`），所以在 WSL 看 `git diff` 會見到
全部檔案「已修改」——那是 CRLF/LF 假象（`--ignore-cr-at-eol` 之後 0 差異）。**唔好喺 WSL commit**。

### 7.240 2026-11-25（WSL 的 ESP-IDF 由 v6.0.3 升到 v6.1.1；6.1.1 建置驗證）

**環境**：WSL Ubuntu 24.04.1（WSL2、20 核、15.6 GB）。升級前 `~/esp/esp-idf` = v6.0.3
（commit `76f5dedd`）。repo 自己的 `.idf/esp-idf`（Windows）本身已經係 v6.1.1
（`051e4c4e`），所以今次係把 WSL 那邊對齊。

**做法**（shallow clone，所以用 tag 深度抓，唔重 clone）：

```bash
cd ~/esp/esp-idf
git fetch --depth=1 origin refs/tags/v6.1.1:refs/tags/v6.1.1
git checkout -f v6.1.1
git submodule update --init --recursive --depth 1
./install.sh esp32c3,esp32p4,esp32s3,esp32c6
. ./export.sh && idf.py --version     # → ESP-IDF v6.1.1
```

工具鏈**冇重新下載**：`~/.espressif` 本身已經有 6.1 需要的 `esp-15.2.0_20251204` 同
`python_env/idf6.1_py3.12_env`，所以 `install.sh` 只係核對。

**回退**（記錄用）：`git -C ~/esp/esp-idf checkout 76f5dedd && git submodule update --init --recursive`。

**6.1.1 建置驗證**（真 build，唔係只編譯；數字係 A/B 對照，見下面）：

| 板 | IDF 6.0.3 | IDF 6.1.1 | 差 |
|---|---|---|---|
| ESP32-S3-Matrix | 682,432 B（666.4 KB） | **692,016 B（675.8 KB）** | **+9,584 B** |
| ESP32-P4-ETH | 1,044,160 B（1019.7 KB） | **1,068,848 B（1043.8 KB）** | **+24,688 B** |

- 建置時間視負載：Matrix 81–129 s、P4-ETH 181–195 s（唔係固定值）。
- **6.1.1 的 size 可重現**：兩次獨立 `--fresh` 建置都係 692,016／1,068,848 B；
  sha256 會唔同（`PROJECT_VER`＝`git describe --dirty` 會嵌入 image，dirty 狀態一變就變）。
- ⚠ **更正**：本節初版寫 P4-ETH 差 `+30,992 B`，嗰個係 `previous_size()` 對住**更舊的
  產物**（唔係 6.0.3 那顆），唔係乾淨的 A/B。下面的對照方法才是準的。
- `make.py doctor`：`ESP-IDF /home/user/esp/esp-idf (v6.1.1)`、`idf.py ESP-IDF v6.1.1`、`esptool v5.7.0`
- build log **冇 deprecation**；只剩兩個本來就有的 warning（`nc4_line_net.c` 的
  `ws_producer`／`s_ws_http` unused；vendor `esp_hosted` 的 `start_req` unused）

**A/B 對照方法（可重現）**：同一份 code、同一部 WSL、兩個 IDF tag 各 `--fresh` 建一次，
量 `artifacts/build/<chip>_<board>/esp_net_core.bin` 的 byte 數：

```bash
cd ~/esp/esp-idf && git checkout -f 76f5dedd && git submodule update --init --recursive
IDF_PATH=~/esp/esp-idf python3 make.py build ESP32-S3-Matrix --fresh
IDF_PATH=~/esp/esp-idf python3 make.py build ESP32-P4-ETH    --fresh
# 記 size；再 git checkout -f v6.1.1、重複，兩邊相減
```

**6.1 的 breaking changes 對本專案的影響（逐項查過）**：

| 6.1 breaking change | 本專案 |
|---|---|
| MQTT 移去 component manager | 冇用 `esp_mqtt`／`mqtt_client` |
| 周邊 public header 移除 FreeRTOS 依賴 | 兩個 S3／P4 build 都過 |
| GPIO 巨集改名／移除（`MAX_PAD_GPIO_NUM` 等） | 冇用 |
| LCD 色彩 API 改 FourCC（取代 `bits_per_pixel`） | 專案冇用 `bits_per_pixel` |
| SPI 唔再收 `ESP_INTR_FLAG_SHARED` | 冇用 |
| `soc/uart_channel.h` 移除 | 冇 include |
| **ESP32-P4 預設 revision 改成 v3.0** | 已經有 `ports/_profiles/p4-rev3.defaults`／`p4-pre-rev3.defaults`；舊板要 `CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y` |
| MbedTLS PSA 持久金鑰格式改 | 專案冇用 PSA 持久金鑰（NVS 只存設定） |

註：**macOS 那邊仍然是 v6.0.3**（AGENTS.md §0.5 寫的環境）。兩邊版本唔同，記錄量測時要
寫清楚用邊個。
### 7.241 2026-11-25（任務整合：component 改名 `pixel_effect_task`；畫波／推送拆兩個 loop；抖動併入配對定案）

**決策（用家 2026-11-25）**：`pixel_task`（8×8 引擎＋dither＋emit）唔再擴充；新管線係
**effect → pair（抖動併入）→ wave（畫波）→ push（推送）**，同一個系列
`components/tasks/pixel_effect_task/`。

**抖動放邊一步（圖：`artifacts/dither-vs-pair-order.png`）**：

| 次序 | 9,600 px 代價 | 判斷 |
|---|---:|---|
| A 抖動先 → 配對 | 多 28.8 KB frame、多 57.6 KB 流量、**+3.4 ms** | 可行但貴 |
| B 配對先 → 抖動 | 環要 8 B/px（76.8 KB×5 格）、多一次全掃、**~12 ms** | 唔可行 |
| **C 配對內圈（現況 `apply_dither`／`apply4`）** | **5.4 ms、零中間 buffer** | **定案** |

→ 抖動唔係獨立一步，係「配對寫入那一刻的函數」；要獨立任務就只出 phase／offset。

**改動**：

| 檔案 | 做乜 |
|---|---|
| `firmware/CMakeLists.txt` | `EXTRA_COMPONENT_DIRS` 由 `tasks/pipeline_task` 改 `tasks/pixel_effect_task` |
| `tasks/pixel_effect_task/` | component 改名；`nc_effect_task.c`→`nc_px_effect_task.c`、`nc_pair_task.c`→`nc_px_pair_task.c`、`nc_pipe_stats.c`→`nc_px_pipe_stats.c` |
| 任務名 | **暫時保留 `effect`／`pair`**（`tasks.json` 兼容）；component／檔名前綴標明同一系列，改名連 config 一次過搬留待下一步 |
| `tasks/render_task/nc_render_task.c` | 新增 `CONFIG_NETCORE_PX_SPLIT_PUSH`：開啟時 render 任務多一個 `push` loop；wave→push 用 8 格「格索引」隊列（唔 copy）；隊列滿明示 `fail++` 並還格 |
| `firmware/main/Kconfig.projbuild` | `NETCORE_PX_SPLIT_PUSH`（default n；未上板驗證前唔開） |
| `ports/project/S3/ESP32-S3-Zero-Show2400/sdkconfig.defaults` | trial 開啟 split（mock 後端先驗編譯／排程） |

**驗證（WSL，idf=v6.1.1）**：

| 項目 | 結果 |
|---|---|
| `bash tools/hosttest/run_all.sh` | **21/21 OK** |
| `make.py build ESP32-S3-Matrix --project …-Show`（split off） | 建置完成 **704.5 KB**（+0 B vs 上一顆）|
| `make.py build ESP32-S3-Zero --project …-Show2400 --fresh`（split on） | 建置完成 **704.8 KB** |

**未做**：① `pixel_task` 真正退役（Textkit 冇 `/data/pixel`，要靠 8×8 engine 或 effects.json）；
② 任務名改 `px_*` 連 `tasks.json`／`nc_task.c` alias 一齊遷移；③ 分核（暫時全部 `NC_CORE_ANY`）；
④ 上板量 `0xF081`／`0xF071`（split 前後）。
### 7.242 2026-11-25（pixel 四層四任務正式落地：pixel_effect／pair／wave／render；舊 pixel_task 退役）

> **2026-11-25 更正**：用家指出 ① `render` 係公用輸出層，唔應該叫 `pixel_render_task`；
> ② 畫波要獨立 component（之前同 render 迫在同一個 component，只見到三個）。
> 現行版本見 §7.243；本節保留為第一個 commit（8e2f03f）的歷史。

**決策（用家 2026-11-25）**：pixel 管線要「流程化存在」，四層各自係一個具體任務，
名字用簡單直覺的 `pixel_*_task`；舊 `pixel`（8×8 內建六效果）**直接退役**（嗰啲只係測試）。

| 層 | 任務名 | 角色 | order | core |
|---|---|---|---:|---|
| 1 | `pixel_effect_task` | 只 evaluate program → 12-bit 值流（雙 pool＋ack） | 22 | 0 |
| 2 | `pixel_paint_task` | 抖動＋配對（layout runs）→ write → white mix → prd 環 | 21 | 1 |
| 3 | `pixel_encode_task` | 環 → codec → 後端 DMA 槽（只傳格索引，唔 copy） | 11 | 1 |
| 4 | `pixel_render_task` | DMA 完成還格 → submit → I80；環／lane／節拍的主人 | 10 | 1 |

**改動**：

| 檔案／目錄 | 做乜 |
|---|---|
| `tasks/pixel_effect_task/` | 只留 effect＋pipe stats＋`nc_pipeline.h`；任務名 `effect` → `pixel_effect_task` |
| `tasks/pixel_paint_task/`（新 component） | pair 由 pixel_effect_task 拆出；任務名 `pair` → `pixel_paint_task` |
| `tasks/render_task/` → `tasks/pixel_render_task/` | wave／push 由「同一任務兩個 loop」升格成兩個任務；`CONFIG_NETCORE_PX_SPLIT_PUSH` 移除（永遠分開） |
| `tasks/pixel_task/` | **刪除**（舊 8×8 內建效果生產者） |
| `nc_task.c` | 新增 alias 鏈：`pixel_effect_task→effect→content→show`、`pixel_paint_task→pair→content→show`、`pixel_encode_task/pixel_render_task→render`；舊 `/data` config OTA 後仍然生效 |
| `firmware/CMakeLists.txt`／`main`／`test_action` | component 清單與依賴跟住改 |
| 8 個 project 的 `tasks.json` | 全部改新名；Matrix／Textkit／SuperMini 只留輸出層；EffectPerf 輸出層 level=-1 |

**wave → push 的實作**：8 格「格索引」隊列（`px_ready_t`），唔 copy 像素；wave 先確認
隊列有位才 acquire（避免 encode 後 release 環格會令後端 DMA 槽永久洩漏）；push loop
每次先 `reclaim`（DMA 完成才 release 環格）再 submit。隊列滿／submit 失敗都明示
`fail++` 並還格，唔靜默丟。

**驗證（macOS，idf=v6.1.1＝三個環境已統一；未上板）**：

| 項目 | 結果 |
|---|---|
| `bash tools/hosttest/run_all.sh` | **21/21 OK**（另加 task_test 兩個 alias case） |
| `make.py build ESP32-S3-Matrix --project …-Show --fresh` | **705.3 KB**（0xb0510） |
| `make.py build ESP32-S3-Zero --project …-Show2400` | **705.3 KB**（0xb0540，mock／PSRAM／四任務常開） |
| `make.py build ESP32-S3-Matrix --project …-LED-Textkit` | **665.0 KB**（0xa6400；−7,536 B，舊 pixel_task 移除） |
| `make.py build ESP32-S3-Matrix --project …-EffectPerf` | **715.4 KB**（0xb2d80；輸出層 level=-1、effect_bench 照跑） |

**已知取捨**：

- Matrix／Matrix-LED-Textkit／SuperMini-LED-Textkit 現在**只有輸出層、冇生產者**（舊
  `pixel_task` 已退役）；環係空，燈唔會更新。要效果就要用 Show 管線＋`/data/pixel` 資產。
- 舊 `0xF060 MATRIX` 仍然編譯，但引擎冇人 bind（`nc_px_engine_json` 會回 `ready:0`），
  只可以讀／寫設定，唔會再生產畫面；內建效果 registry 亦冇任務登記。
- 未上板：四任務的實際排程、`0xF061`（wave＋push 合併 stats）、split 前後差異全部未量。
- `pixel_render_task` 的 loop 只叫 `push`（submit／reclaim）；環同定時器仍在它的
  `on_start` 建立，所以 config 關掉佢會連 wave 都停（預期）。

### 7.243 2026-11-25（更正：畫波獨立 `pixel_encode_task` component；render 改回公用 `render_task`）

**用家回饋**：只見到三個任務（component 層面），而且 `pixel_render_task` 唔應該入 pixel
系列——render 係公用輸出層，其他子系統（LCD 等）都會用。

| 層 | 現行任務 | component | 說明 |
|---|---|---|---|
| 1 | `pixel_effect_task` | `tasks/pixel_effect_task/` | 只算效果值 |
| 2 | `pixel_paint_task` | `tasks/pixel_paint_task/` | 抖動＋配對 |
| 3 | `pixel_encode_task` | `tasks/pixel_encode_task/`（新） | 編碼（硬件格式）；只擁有 loop／節拍／生命週期 |
| 4 | `render` | `tasks/render_task/`（公用） | 推送／渲染；環／lane／後端／節拍的主人 |

**改動**：

- `pixel_render_task` component 改回 `render_task`，任務名 `render`；佢唔再有 pixel 前綴。
- 新增 `components/tasks/pixel_encode_task/`：`pixel_encode_task` 係獨立任務（order 11），
  經 `nc_render_encode_ready()`／`nc_render_encode_wait()`／`nc_render_encode_tick()` 叫
  render 做 acquire＋encode＋入隊；render 仍然擁有環／lane／後端／timer。
- `tasks.json`：`pixel_render_task` → `render`；其餘三個不變（共四條）。
- alias：`pixel_encode_task → render`（舊 config 只有 render 一條）；
  `render` 自己直接對名，唔使 alias。
- CMake：`render_task` 由 main／test_action／pair 直接依賴；`pixel_encode_task` 依賴
  `render_task`。

**驗證（macOS，idf=v6.1.1；未上板）**：

| 項目 | 結果 |
|---|---|
| `bash tools/hosttest/run_all.sh` | **21/21 OK** |
| Matrix-Show | 705.3 KB（`0xb0560`） |
| Matrix-LED-Textkit | 665.0 KB（`0xa6430`） |
| Zero-Show2400 | 705.4 KB（`0xb05b0`） |
| EffectPerf | 715.4 KB（`0xb2db0`） |
| tests 映像（Zero-Show） | 871.8 KB（`0xd9f30`，test_action 依賴 `render_task`） |
| ELF 任務名 | `pixel_effect_task`／`pixel_paint_task`／`pixel_encode_task`／`render`（冇 `pixel_render_task`） |

**核心配置**：四條任務各自有 `tasks.json` 的 `level`／`affinity`，用家可以自行分配
core（例如 effect core0、pair／wave／render core1，或再拆）。

### 7.244 2026-11-25（`pixel_wave_task` → `pixel_encode_task`；後端支援矩陣：I80／SPI 已實作，RMT／PARLIO 待做）

**用家回饋**：`wave` 這個名字容易引人誤解；同一個任務要支援多種硬件的「波」——
P4 的 PARLIO（並行訊號輸出）同 C 系列（C3/C6）的 RMT。

**改名**：

| 舊 | 新 |
|---|---|
| `pixel_wave_task`（component／任務） | **`pixel_encode_task`** |
| loop `wave` | loop `encode` |
| `nc_render_wave_ready/wait/tick` | **`nc_render_encode_ready/wait/tick`** |
| `tasks/pixel_wave_task/` | `tasks/pixel_encode_task/`（`nc_px_encode_task.c`） |

為什麼叫 encode：同一層要出 I80／SPI 的 bus word、RMT 的 symbol、PARLIO 的並行
word；「wave」只涵蓋 WS2812 波形，所以用「把像素編成該硬件線材格式」的 encode。

**後端支援矩陣**（詳見 [pixel-output-backends.md](../03_notes/pixel-output-backends.md)）：

| backend | 硬件 | 狀態 |
|---|---|---|
| `i80` | LCD_CAM 8080（8／16 lane） | **已實作**（production） |
| `spi` | WS2801／APA102 | **已實作**（production） |
| `rmt` | WS2812／自訂波形（C3/C6/S3） | **未實作**（driver adapter + pins 待做） |
| `parlio` | P4 並行輸出（1–16 data + clk） | **未實作**（driver adapter + pins 待做） |
| `direct`／`mock` | 量測／無硬件 | 已實作 |

**未做（實作順序）**：

1. `drv_rmt`（IDF `esp_driver_rmt`）＋ `nc_rmt_out.c`：bytes encoder、WS2812 時序、
   C3 板驗證（`bus_ok`／checksum）。
2. `hardware.json` 加 `RMT` typed 段（`data[]`／`resolution`）＋ `ncportgen`。
3. `drv_parlio`（IDF `esp_driver_parlio`）＋ `nc_parlio_out.c`：P4 驗證。
4. `hardware.json` 加 `PARLIO` typed 段（`data[]`／`clk`／`freq`）。

> `driver.json` 寫 `backend:"rmt"`／`"parlio"` 目前會在建 backend 時大聲報錯並停用
> 該 lane（`setup_backends()` 的既有行為）——唔會靜默退到 mock。

**驗證（macOS，idf=v6.1.1；未上板）**：

| 項目 | 結果 |
|---|---|
| `bash tools/hosttest/run_all.sh` | **21/21 OK** |
| Matrix-Show（四任務） | **705.5 KB**（`0xb05d0`） |
| Matrix-LED-Textkit（輸出層） | **665.1 KB**（`0xa6480`） |
| C3 DevKitM（冇 pixel 任務） | **552.3 KB**（`0x8a150`） |
| Show ELF 任務名 | `pixel_effect_task`／`pixel_paint_task`／`pixel_encode_task`／`render` |

RMT／PARLIO 未有 driver，所以冇真機數字。

### 7.245 2026-11-25（`pair` → `pixel_paint_task`；RMT／PARLIO 正式入規劃；緩衝環討論文件）

**用家回饋**：
① `pair` 唔夠直觀，改一個容易想像的名字；
② PARLIO（P4 並行輸出）、RMT（C 系列）要寫進規劃；
③ 下一步討論緩衝環：四層之間怎樣溝通、怎樣協同。

**改名**：

| 舊 | 新 |
|---|---|
| `pixel_pair_task`（component／任務） | **`pixel_paint_task`**（上色：把效果值塗到環的落點） |
| loop `pair` | loop `paint` |
| `nc_px_pair_task.c` | `nc_px_paint_task.c` |
| `tasks/pixel_pair_task/` | `tasks/pixel_paint_task/` |

alias：`pixel_paint_task → pair → content → show`（舊 `/data` config OTA 後仍然生效）。

**規劃**：

- `docs/00_pm/pixel-tiers-plan.md` 新增 **Task 9**：RMT（C3/C6/S3）＋ PARLIO（P4）
  驅動、hardware typed 段、上板驗收。
- `docs/00_pm/next-steps.md` 新增 §15（15.1–15.5）。
- `docs/00_pm/goal-hardware-acceleration.md` 硬件表加 PARLIO（P4）。
- `docs/03_notes/pixel-output-backends.md`：後端矩陣／契約。

**緩衝環討論**：新增 [pixel-ring-flow.md](../03_notes/pixel-ring-flow.md) 同互動圖
[pixel-buffers.html](pixel-buffers.html)，
記錄四段 handoff（effect pool → prd 環 → DMA 槽 → ready queue）、三種滿了策略、
四個張力（最新優先、4 子幀非原子、多後端冇 fanout、節拍主人）同七條待拍板問題。

**驗證（macOS，idf=v6.1.1；未上板）**：

| 項目 | 結果 |
|---|---|
| `bash tools/hosttest/run_all.sh` | **21/21 OK** |
| Matrix-Show（四任務） | **705.5 KB**（`0xb05e0`） |
| Show ELF 任務名 | `pixel_effect_task`／`pixel_paint_task`／`pixel_encode_task`／`render` |

**未做**：RMT／PARLIO 驅動仍然未實作；環的語義（最新 vs FIFO、subframe group、
fanout）等用家拍板。

### 7.246 2026-11-26（文件：pixel 技術進化日誌獨立成文，唔再靠 git log 做偵探）

用家要求：把「一步步登出來」的經驗（每一步改了什麼方法、量到什麼數字、提升幾多）
寫成獨立文件，唔好每次叫人翻 git log 或者散在 status 各節。

**新增 [`docs/04_evolution/pixel-evolution.md`](../04_evolution/pixel-evolution.md)**（當時在 `03_notes`，2026-11-26 搬入 `04_evolution/`）：

| 節 | 內容 |
|---|---|
| §0 | 名詞（**8×8 SWAR 轉置 ≠ 8×8 燈板**，附 4×4 例子）、enc_us 定義 |
| §1 | **編碼主線**：143 → 38.5 → 35.4 → 14.33 → **6.36 ms**；含 1.22× 失敗實驗、1-lane 840 µs 回歸、量測點警告（0xF062／0xF077／production 唔可以跨表比） |
| §2 | **配對主線**：runs 11.95 → 3.0 ms；6 B 表 PSRAM 0.60× vs internal 2.13×；flat 一律 PSRAM；swap 246 µs；負結果 6 條 |
| §3 | 環／零拷貝（含 16-bit 高位 OR→store 真 bug） |
| §4 | FPS 時間銀行（唔係 throughput，係穩定度） |
| §5 | 七條跨主線教訓（先量唔好估／改資料流 > 改算術／擺位決定一切…） |
| §6–9 | 未完成＋指令對照＋維護規則＋commit 索引 |

**索引接線**：`AGENTS.md` §3 目錄地圖、找東西次序新增第 6 條、§10.4 指針、
§17 維護表；`docs/README.md` 的 03_notes 表；`pixel-renderer.md` §10 指向日誌
（一份講歷史、一份講機制），避免兩份講同一件事。

**驗證**：純文件改動，冇 code／建置影響；連結以相對路徑（`../00_pm/status.md` 等）檢查過。

### 7.247 2026-11-26（全樹技術進化日誌：9 條主線一次過收攏）

用家要求：唔止 pixel 一條線，整棵樹的技術優化要一次過寫成「一步一步」的紀錄，
有數據、有改了什麼、有提升幾多，唔好每次翻 git log。

**新增 [`docs/04_evolution/tech-evolution.md`](../04_evolution/tech-evolution.md)**（全樹版）；
pixel 專文 [`pixel-evolution.md`](../04_evolution/pixel-evolution.md) 保留（細節參考它的 §1／§2）。

| 主線 | 代表數字 |
|---|---|
| A NC4 收發核心 | 每核一個 decoder（唔再共用鎖）；hub 102k → **257k ops/s**；靜態 −3,136 B；RING 2,226 mismatch → 0 |
| B 通道與網絡 | WS RTT P4 6.5 → **3.6 ms**、S3 14–16 → **7.4 ms**；WS 1 KB 1.87 → **5.51 MB/s**；P4 雙 stream **9.22／9.55 MB/s** |
| C 緩衝貼身化 | UART **−13.3 KB**、棧 **−6.4 KB**、`.bss` **−65 KB**；SD 4K 2,124 → 64K **8,460 KB/s（92%）** |
| D 任務／棧 | `stack_cover` 實測配棧；`0xF077` frame 2,272 → 1,168 B（爆棧修） |
| E 效果層 | wave table：gen 15.6 → **2.0 ms**；full8 16.57 → **4.41 ms**；12-bit canvas 20× 慢（PSRAM random） |
| F 配對 | 零拷貝 9.86 → **3.27 ms**；6 B 表 2.13×；隨機 3.97× |
| G 編碼 | 16×600 24.0 → **6.36 ms（3.77×）** |
| H USB／FAT／OTA | OTA 142–191 KB/s（典型 150）；FAT 64 KB chunk 92% 滿速 |
| I 建置／工具 | IDF 統一 v6.1.1；tests handler −6,512／−6,800 B；bench 家族 |

另有 **§11 跨主線負結果表**（12 條做過但無效：UART 環加大、C11 atomics、PSRAM tiling、
12-bit canvas、值流 internal、SWAR 單獨、1-lane 廣播、4 B 表、chunk 預取…），
同 **§12 量測方法規矩**（物理上限／達標率、量測點唔可以跨表比）。

**索引**：AGENTS §3 目錄地圖、找東西次序第 6 條（全樹→專文兩層）、§17 維護表；
docs/README.md 03_notes 表（2026-11-26 搬去 `04_evolution/`）；`pixel-evolution.md` §8 加互相指針。

**驗證**：純文件改動；相對連結與表格欄數用腳本檢查（0 問題）。

### 7.248 2026-11-26（文件分層：進化日誌獨立成 `docs/04_evolution/`）

用家問「進化日誌值唔值得獨立一個文件夾」。答：值得——`03_notes` 已經 80+ 份，講的是
「現況機制、為什麼這樣設計」；進化日誌講「點行到呢度」，會一直 append。兩種生命周期
唔同，混在一起會互相蓋過（一個會改寫、一個只會加）。

**結構**：

```text
docs/
├─ 00_pm/         現況快照、計劃、量測
├─ 01_protocol/   協議契約
├─ 02_guides/     操作
├─ 03_notes/      設計理由（現況機制）
└─ 04_evolution/  進化日誌（時間線）★ 新
   ├─ README.md            判準／導航／維護規則／新主線骨架
   ├─ tech-evolution.md    全樹 9 條主線
   └─ pixel-evolution.md   pixel 專文
```

- 兩份文件由 `03_notes` **`git mv`** 搬入（歷史保留）；檔名唔改，舊連結只改路徑。
- `03_notes` 的相對連結改成 `../03_notes/…`（pixel-output-backends／pixel-renderer／
  pixel-ring-flow／config-layers／driver-layer／task-model）。
- 索引：AGENTS §3 目錄地圖、找東西第 6 條、§10.4、**§16 權威順序新增第 6 層**
  （evolution 在 notes 之後、舊文件之前）、§17；`docs/README.md` 由「四個分類」改
  「五個分類」，03_notes **83 → 81**、04_evolution **3**。

**驗證**：純文件搬遷，冇 code／建置影響；全 repo 相對連結＋表格欄數用腳本掃過
（0 missing、0 mismatch）。

### 7.249 2026-11-26（4 子幀抖動修好：環改成「多子幀逐格 FIFO」，paint 續傳）

用家睇緩衝圖時發現：開 4 子幀（12→10 bit 時間抖動）但 encode 每次只攞環上最新一格，
其餘 3 格喺同一輪 `peek` 被假消費 —— 即係抖動等於冇做。呢個係真 bug，唔係畫錯。

**根因**：`nc_px_ring_peek()` 的合約係「最新優先、其餘即刻釋放」，而 paint 喺同一次
`content_frame_once()` 內連續 commit `ns` 格（`for (sf…)`）。encode 每個 tick 只攞一格，
所以 4 個子幀只有最後一個送到（`skipped ≈ frames×3`）。

**修法**（兩個改動缺一不可）：

1. **逐格 FIFO**：新增 `nc_px_ring_next(after_seq)`（回 seq 最小而 > 已交那一格，
   **唔會假消費**）；`nc_px_ring_take()`／`nc_px_ring_untake()` 依
   `CONFIG_NETCORE_PIXEL_SUBFRAMES` 揀政策：多子幀 FIFO、單子幀維持 mailbox（最新優先）。
   三個後端（i80／spi／direct）改用 `take/untake`。
2. **paint 續傳**：環滿停手之後，下一輪要由 `sf = s_sf_done` 續，唔可以再由 0 開始
   （否則同一個子幀重覆入環，抖動相位亂）。

**取捨**：多子幀由「丟舊幀」變成「背壓」——環滿就 paint busy++，換嚟四個子幀全部送到。
單子幀不變（舊幀冇意義，丟咗換低延遲）。

**驗證**（`idf=v6.0.3 (macOS)`；⚠ 政策要 v6.1.1，呢部機係 6.0.3，數字只作編譯／行為檢查）：

- `tools/hosttest/run_all.sh` **21/21**；`pixel_test` 新增
  `test_ring_ordered()`（next() 次序、唔改 state、唔假消費、peek 仍然最新優先）。
- 建置：`ESP32-S3-Zero-Show2400`（subframes=4，走 FIFO 分支）✔ 696.4 KB；
  `ESP32-S3-Matrix-Show`（subframes=1，走 mailbox 分支）✔。
- 模擬（緩衝圖同一段 JS，2,000 ticks）：FIFO 模式 encode 1,995／假消費 **0**；
  peek 模式 encode 499／假消費 1,497。**未上板**（本機冇板），
  `0xF061` 的 `skipped` 應為 0 這一條要上板確認。

### 7.250 2026-11-26（Textkit 燈效全面 JSON 化：RGB 呼吸／彩虹循環）

**目標**：`ESP32-S3-SuperMini-LED-Textkit`（6 條 WS2812 × 20 顆）的燈效完全由
`/data/pixel` 的 JSON 決定，唔使改 C、唔使重燒。

**新增**（`ports/project/S3/ESP32-S3-SuperMini-LED-Textkit/data/pixel/`）：

- `effects/effects.json`：7 個效果（`breath_r/g/b`、`rainbow_r/g/b`、`breathe`）。
  全部 `math_now`（正弦），`phi` 相隔 1365（≈120°）令三個色通道沿色環輪轉；
  `spacing=13` 令 20 顆攤開約一個色環（彩虹）。
- `map/textkit.json`：`full` = 全部 `ws2812`。
- `modes/rgb_breath.json`（三相變色呼吸）、`modes/rainbow.json`（空間彩虹＋漂移）、
  `modes/white_breath.json`（單效果 `write: rgb`，真正變光暗）。
- `registry.json`：`auto_play` ＋ 三個 mode。
- `README.md`：四層說明、條式（phi／spacing／step／end_Time）、想改咩對照表、
  亮度／電流、上傳步驟。

**為何要改 sdkconfig**：Textkit 原本只有輸出層（沒有生產者），加了
`CONFIG_NETCORE_CONTENT=y`（effect＋paint）＋`ESP_MAIN_TASK_STACK_SIZE=8192`
＋`PIXEL_PACK_PSRAM=y`；要 `--fresh` 重 build。

**工具**：`tools/show_upload.py` 的 map 由寫死 `map/matrix.json` 改成掃 `map/*.json`
（`file_list` 同 `check_tree` 兩處），同 modes 一樣可以多組。

**順手修正**：`nc_px_paint_task.c` 檔頭的資料流註解仍然寫「memset(canvas) →
show_frame」，已經係舊路徑；實際係零拷貝直寫環（`nc_px_layout_apply`）。同時註明
「layout 只寫覆蓋到的通道」→ 一個 mode 最好寫齊 R/G/B。

**驗證**（`idf=v6.0.3 (macOS)`；⚠ 政策要 v6.1.1，呢部機係 6.0.3；冇接板）：

- `python3 tools/show_upload.py --src …/data/pixel --check` → **6 個檔全部 OK**
  （7 個效果 `end_Time` 嚴格遞增、兩個 map／三個 mode 的 group／effect 引用都解析到）。
- `tools/hosttest/run_all.sh` → **21/21**。
- 建置 `ESP32-S3-SuperMini__ESP32-S3-SuperMini-LED-Textkit` → ✔ 696.1 KB
  （比之前 +34,400 B＝content 管線）。
- **未上板**：`/data/pixel` 係 runtime 資產（映像冇 embed，`strings` 0 命中），
  要 `show_upload.py` 上傳再 reboot 才見效果。

### 7.251 2026-11-26（JSON 燈效上板：正弦表冇 init＝所有效果「中位平線」）

**症狀**：Textkit 上傳四層 JSON 之後，`0xF06B` 的 hex 永遠一樣（`0c0c0c00`），
改 `phi`／`F`／`end_Time` 完全冇反應；只有 `l_max` 有作用（數值＝`l_max/2`）。
管線本身健康：`pair.n` 50 fps、`apply` 29 µs、四條任務 level=4。

**根因 1（主因）**：`nc_px_engine_sin_lin()` 讀的 `s_sin_lin[]` 預設全 0，
要 `nc_px_engine_tables_init()` 才建表。呢個 function 一直只有舊 8×8 引擎
（`nc_px_engine_core.c:323`）／`effect_bench`／`test_action` 會呼叫；
**Show 的 content 路徑（pixel_effect_task）漏了**。冇表 → `sin_lin()` 永遠回 2048
→ 每條 program 都係「中位平線」，相位（phi）、相位增量（F）、波長（end_Time）全部失效，
只剩 `l_max` 的線性比例。host 對拍證實：加 init 後 breath_r 由 `192 192 192`
變成 `192 199 207 214…`，breath_g（phi 120°）由同值變成 `358 354 350…`。

**根因 2**：layout 快取 key 只計 `mode_hash + map_hash + px`，**唔計 effects**。
改 `effects.json` 而 mode／map 冇改時，key 唔變 → 讀回舊 `prog`（舊 phi／F）。
修法：`nc_px_layout_cache_key()` 加 `assets_hash` 參數；paint 用 FNV 滾
「效果名＋每段欄位＋播放參數」成 32-bit 指紋餵入。

**改動**：
- `pixel_effect_task.c`：`waves_build()` 開頭 `nc_px_engine_tables_init()`（冪等）。
- `nc_px_layout.{h,c}`：cache key 加 `assets_hash`；`nc_px_paint_task.c` 新增
  `assets_hash()` 並在三個呼叫點傳入；bench／`pxLayout_test` 傳 0。

**上板驗證**（`idf=v6.0.3`、fw `4ad63aa-dirty`、app `349e0c99`、MAC `b4:3a:45:ad:52:e4`）：

- `0xF06B`：rainbow 每幀唔同、**每顆燈唔同**（例如 `160a02` / `170705` / `170308` / `16010c`），
  breath 隨時間漸變 → 動畫正常。
- `0xF071`：`pair.n` 1533 @ **50.0 fps**、`apply` 33 µs、**`drops=0`**（修復前 15,236）、
  `frame_max_us` 20,188。
- OTA 實測 **110.6 s @ 6.4 KB/s**（比文件記載 150 KB/s 慢很多；可能 hub／線材，待查）。

**未做**：mode 冇寫 `w` 通道時，環裡的 W 會殘留舊值（WS2812 3 B/px 唔受影響；
RGBW 才要處理）；README 已提醒「一個 mode 要寫齊 R/G/B」。

### 7.252 2026-11-26（reload 第三個坑：效果表唔清 → 改 JSON 要 reboot）

**症狀**：每次 `0xF06F` reload 都見到 `撞名：breath_r（保留第一個）`，而且
`pixel 樹：effects=10`（當時真正只有 7 個，另 3 個係已刪的測試效果）。

**根因**：`nc_px_layer_clear()` 只清 maps／modes／show，**唔清效果表**；
之後 `nc_px_asset_scan()` 重讀 `effects.json`，同名效果被當重複丟掉 → 舊的留在 RAM。
後果：改 `effects.json`（最常見的改法）**要 reboot 才生效**；刪走的效果仍然存在。

**修法**：`nc_px_layer_clear()` 開頭 `nc_px_asset_clear()`。

**測試**：`pxLayer_test` 新增 `[6] reload 清表`（加 1 個效果 → `layer_clear` →
`count == 0`），`run.sh` 補 link `nc_px_asset.c`／`nc_px_asset_scan.c`／`nc_px_layer_scan.c`。

**上板驗證**（fw `30895f2` = HEAD、app `85694f7c`、`idf=v6.0.3`）：

- reload log：`effects=7`、**冇撞名**；`pixel 樹 → effects=7 maps=1 modes=3 list=3` ✅
- `0xF071`：50.0 fps、`apply` 34 µs、`drops=0`、`frame_max_us` 20,671
- `0xF06B`：rainbow 每幀／每顆燈都唔同（`14000f` / `100013` / `0d0115` / `090317`）
- OTA 103.3 s @ 6.8 KB/s（兩次都係 ~6.8，懷疑 hub／線材，未深究）

**「改 JSON → 0xF06F → 即刻見效」三個坑已全部修齊**：
① 正弦表冇 init（7.251）、② cache key 唔認 effects（7.251）、③ reload 唔清效果表（本節）。

### 7.253 2026-11-26（Matrix-LED-Textkit 8×8 全面 JSON 化＋三個環境／配置坑）

用家：先設定這台機（Windows＋WSL）的測試環境，然後測 ESP32-S3-Matrix-LED-Textkit 的
8×8 RGB 輸出（期望「現在的版本可以透過 JSON 設定」）。

**環境**：`idf=v6.1.1 (WSL)` 建置；Windows 側 OTA／NC4（COM24）；板 ESP32-S3-Matrix
`cid=0x54EC`；最終板上 `fw=61293b7`、`app=d21227fc`、`rst=3`
（中途幾次 OTA 是 `4cae17f-dirty`，見下面第 4 個坑）。

**做咗咩**

1. **tenv 首次建立**（這台 Windows 機）：`tenv init --label "Windows .idf"`＋
   `tenv bind ESP32-S3-Matrix --project ESP32-S3-Matrix-LED-Textkit`（cid 0x54EC）。
   機器特性寫入 `machine.json` 的 `notes`：**PATH 上的 `bash` 是 WSL bash**，所以
   `make.py`／host test 要用 `bash -lc 'cd /mnt/c/… && IDF_PATH=/home/user/esp/esp-idf
   python3 make.py …'` 在 WSL 內跑；Windows 側只做 OTA／NC4。**Windows 側直接跑
   `make.py` 一定失敗**（bash 收到 `C:\…`），`make.py doctor` 的 board check 還會
   誤報「0 個錯誤」的 FAIL。
2. **Matrix-LED-Textkit 加內容管線**：`sdkconfig.defaults` 加 `CONFIG_NETCORE_CONTENT=y`、
   `ESP_MAIN_TASK_STACK_SIZE=8192`、`PIXEL_PACK_PSRAM=y`；`tasks.json` 開四層四任務；
   `data/pixel/` 新增四層 JSON（7 個 math_now 效果、map `matrix`（64 px full）、
   modes `rgb_breath`／`rainbow`／`white_breath`、registry，＋README）。
   8×8 = 64 顆 → rainbow 的 `spacing=4`（256/64＝1 個色環）。
3. **建置**：713.3 KB（`0xb2550`），分區剩 54%；`--fresh` 後再增量 15 s。
4. **OTA**：730,448 B／4.2 s ＝ **168.8–173.7 KB/s**（同一塊板、同一條線；
   之前 macOS 記錄的 6.8 KB/s 應該是 hub／線材，這次無此問題）。

**三個坑（都係「板起咗但唔點燈／JSON 唔生效」）**

1. **`render` `started=0`（完全唔點燈）**：`/data/config/hardware.json` 的 `I80.enable=0`
   → `i80_src()` 回 false → 這道 lane 停用 → render 拿不到後端，整個渲染器不啟動。
   根因是 `ports/project/*/data/config/hardware.json`（wiring.json 的鏡子）**過期**：
   `tools/sync_hardware_presets.py --check` 顯示 **9 塊板全部 DRIFT**（Matrix 的鏡子
   仍然 `"I80":{"enable":0,"data":[]}`，生成的預置應該是 enable=1＋
   `data=[14,38,39,40,41,42,47,48] wr=1 dc=2`）。已用 `ncportgen` 重新生成並寫回
   Matrix 的四個 project（Matrix／Matrix-LED-Textkit／Matrix-Show／Matrix-EffectPerf）。
   **其餘 C3／P4／S3 其他板仍未修**（跑 `tools/sync_hardware_presets.py` 一次搞定）。
2. **`msc=1` 令「改 JSON 即刻生效」失效**：MSC 把 FAT 交給 USB host 之後，裝置讀唔到
   `/data/pixel` → `0xF06F` reload 會話「掃唔到 /data/pixel/effects」→ fallback 每幀填黑；
   WebMaster 上傳也會 `err_busy`。`system.json` 的 `links[].msc` 改 **0** 之後：
   上傳 6/6 OK、reload log `effects=7 maps=1 modes=3 list=3`、畫面正常。
   （改 preset 之外，live `/config/system.json` 也要改，否則 OTA／重啟後照舊。）
3. **`show_upload.py` 在 Windows 會出壞路徑**：`str(Path)` 用反斜線 → PUT
   `/pixel/map%5Cmatrix.json`（裝置當成另一個檔名）。已改成 `relative_to(src).as_posix()`。
4. **WSL 的 git 令乾淨樹也變 `-dirty`**：Windows 側 `core.autocrlf=true`（checkout 成
   CRLF），WSL 側預設冇 → WSL 的 `git describe --dirty` 見到成個 repo 都「改過」，
   `PROJECT_VER` 永遠帶 `-dirty`（第一次 OTA 就是 `fw=4cae17f-dirty`，其實工作樹是乾淨的）。
   已在 repo 的 `.git/config` 設 `core.autocrlf true`（兩個 host 共用同一份 `.git/config`），
   `git describe` 由 `61293b7-dirty` 變回 **`61293b7`**；重 build＋OTA 後板上
   `fw=61293b7`、`app=d21227fc`。

**上板驗證（`0xF071`／`0xF06B`、三種 mode）**

- `status tasks`：`render`（push）／`pixel_encode_task`（encode）／`pixel_paint_task`（paint）／
  `pixel_effect_task`（effect）全部 `level=4`、`started=1`、`running=1`。
- `0xF071`：**50.0 fps**、`apply` 40–51 µs、`pair`／`eff` n 同步增長、**`drops=0`**、
  `frame_us` 20,004、`frame_max_us` 20,203、`enc_us` 154、`tx_us` 9、`starved` 2–3；
  環 `i80.prd` 3 格。
- `0xF06B`（64 px、4 B/px）：
  - `rainbow`：**64 顆 64 種顏色**（R／G／B 各自 0..23），幀間向前漂
    （`17090300`→`17020900`…）；
  - `rgb_breath`：64 顆同色，顏色隨時間繞色環（`16020a`→`120011`→`0c0115`）；
  - `white_breath`：64 顆同色、R=G=B，亮度 22→12 漸暗（`161616`→`0c0c0c`）。
- **JSON 迴路實測**：把 `effects.json` 的 `breathe.l_max` 由 384 改成 768 →
  `show_upload.py` 上傳 → `0xF06F` reload → `white_breath` 峰值 **23 → 46（2×）**；
  還原 384 再 reload → 回到 23。**證明「改 JSON → reload → 即刻見效」，不用重燒。**
- 附帶：`0xF06D` 反應的是「切換前」的 mode（切換在下一幀邊界），所以切完 1 s 後再讀
  `0xF06B` 才準；剛切換的一兩幀可能仍然是舊 mode 的畫面。

**未做**

- 其餘 8 塊板的 hardware.json 鏡子仍然是舊版（同一類潛在「唔點燈」）；
  跑 `python3 tools/sync_hardware_presets.py` 可一次修齊（未跑，避免動到不在測的板）。
- `tenv` 的 `build` lane 仍然印 Windows `.idf` 的命令（在這台機行不通）；
  實際做法已寫入 AGENTS §0.5 與 `machine.json.notes`，tenv 未自動判斷「bash 是 WSL」。
- 8×8 的視覺確認（人眼）由用家做；上面的 `0xF06B` 只證明環裡的值正確。

### 7.254 2026-11-26（階段①：I80 直接驅動——只 route 1 支腳，零 dummy）

用家決定先換驅動（保留介面）、之後才做稀疏 config。做完之後 Matrix 的 I80 輸出
**只需要 GPIO14 一支真腳**；WR／DC／未接燈的 7 支 data 線（38–42／47／48）唔再需要
真 GPIO —— 等於 FastLED 在 S3 用 LCD_CAM 的做法。

**關鍵認知**（見 [pixel-i80-pin-schema.md](../03_notes/pixel-i80-pin-schema.md) §8.1）：
LCD_CAM 的 i80 硬件仍然係 8／16-bit 並列；「要齊 10 支腳」是 **esp_lcd panel IO 的封裝
要求**。直接寫寄存器時可以只 route 用到的 data lane，word 數只由 DMA buffer／EOF 決定
（`lcd_always_out_en`），所以 1 lane 出得。FastLED 的 S3「I2S」driver 其實就係
LCD_CAM（唔經 esp_lcd），佢做到單腳係同一原理。

**改動**（fw `58a7196`）
- 新增 `nc_i80_drv_direct.c`：LL（`hal/lcd_ll.h`）＋ AHB GDMA（trigger 5）直寫 LCD_CAM。
  時鐘：PLL_F160M 160 MHz → 群除頻 2 → LCD_CLK 80 MHz → prescale 32 ＝ **2.5 MHz**。
  只 route `lane_pins`；完成中斷用 LCD_CAM 自己的 level interrupt（唔用 GDMA EOF，
  因為 FIFO 仲可以有 ≤16 word 未出）；PSRAM 槽自己 `esp_cache_msync`。
  同一時間只跑一筆（64 px 線路 1.84 ms vs 幀距 20 ms，唔需要管線化）。
- `nc_i80_drv.h` cfg 加 `lane_pins`／`lanes`；`nc_i80_drv.c`（esp_lcd 版）保留做回退。
- `CMakeLists.txt`：`CONFIG_NETCORE_PIXEL_I80_DIRECT` 二選一。
- `nc_i80_out.c`／`nc_render_task.c`：DIRECT 時只驗證／claim `lanes` 支腳，唔要求 wr／dc。
- Matrix-LED-Textkit `sdkconfig.defaults`：開 DIRECT=y。

**上板驗證**（idf=v6.1.1 (WSL)、fw `adc72b0-dirty`、app `9bcb9247`、rst=3、cid 0x54EC）

| 項目 | esp_lcd 版（7.253） | 直驅版（本節） |
|---|---|---|
| 四任務 running | ✅ | ✅（render push 有跑 = install 成功） |
| `0xF071` fps | 50.0 | **50.0** |
| `drops` | 0 | **0** |
| `enc_us` | 159 | 209 |
| `tx_us` | 11 | **38**（多了 4 µs FIFO 等待＋mount） |
| `frame_us` | 19,992 | 20,001 |
| `0xF06B` rainbow | 64 色 | **64 色**（正常） |
| 實際佔用 GPIO | 10（D0–D7＋WR＋DC） | **1（GPIO14）** |
| image 大小 | 730,448 B | **724,432 B**（唔再 link esp_lcd i80 panel IO） |

host test 21/21。回退：`CONFIG_NETCORE_PIXEL_I80_DIRECT=n` 重 build（一分鐘）。

**之後（階段②）**：config 稀疏化 `data:[14]`／`-1`＝未用／自動 8↔16-bit／`wr`、`dc` 消失；
屆時「寫一支腳」就同實際使用一致。

### 7.255 2026-11-26（階段①b：我們自己的驅動完整 LCD 化；wr／dc 唔再強制）

用家：把我們自己的 I80 驅動做成「夠完整 LCD 化」，同時**不強行要求輸入 `wr`／`dc`**，
要更彈性，但性能要拿捏。做完之後，**同一個驅動（`nc_i80_drv_direct.c`）同時支援
LED lane 同 LCD 面板**；esp_lcd 版只做對照／回退。

**改動**（`nc_i80_drv.h`／`nc_i80_drv_direct.c`／`nc_i80_drv.c`）
- 新增面板交易 API：`nc_i80_drv_submit_cmd(slot, lcd_cmd, bytes)`
  - `lcd_cmd >= 0` → cmd phase（`lcd_ll_set_command`，`cmd_bits` 預設 8）＋ param phase
  - `lcd_cmd < 0` → 純資料（同 `nc_i80_drv_submit()` 等價，LED 走這條）
- cfg 新增可選：`cmd_bits`、`dc_idle_level`／`dc_cmd_level`／`dc_dummy_level`／
  `dc_data_level`（`lcd_ll_set_dc_level` 一次設定）
- **`wr`／`dc`／`cs` 全部可選**：`>=0` 才 route（`wr`→`LCD_PCLK_IDX`、`dc`→`LCD_DC_IDX`、
  `cs` 軟件 GPIO 逐筆 assert／完成中斷 de-assert）；唔填=`-1` 完全唔影響 LED 模式。
  **唔會**像 esp_lcd 那樣「wr／dc 缺一就整條 lane 唔建立」。
- 性能：LED 快路徑加 **phase 形狀快取**（只有 cmd/data 形狀變才重寫 `lcd_ll_set_phase_cycles`
  ＋`blank_cycles`）；cmd 值本身每筆照寫。實測 `enc_us` 209→**186**、`tx_us` 38→**32**。
- esp_lcd 版同步實作 `nc_i80_drv_submit_cmd()`（用 `esp_lcd_panel_io_tx_color()` 的
  `lcd_cmd`），所以面板換底層時語義一致。
- 兩條 Kconfig 路徑都編得過（DIRECT=y 45 s／=n 81 s，兩個都 rc=0）。

**上板驗證（LED 回歸；面板未上板——冇面板）**
- fw `2cd136e-dirty`、app `0fd4709b`、rst=3、idf=v6.1.1 (WSL)
- `0xF071`：**50.0 fps**、**drops=0**、`starved=2`、`late=0`、`frame_us` 20,019、
  `enc_us` **186**、`tx_us` **32**
- `0xF06B`：rainbow 64 顆 64 色（`00101300`/`00111200`/`00121100`…）
- 未驗證：cmd phase／DC 電平／CS 時序（要真面板＋示波器）；文件已明講。

**下一步**：階段② config 稀疏化（`data:[14]`、`-1`＝未用、自動 8↔16-bit、`wr`/`dc` 消失）。

### 7.256 2026-11-26（wr／dc 改成「有登記才生效」，同 cs 一樣）

用家：`wr:1`／`dc:2` 應該同 `cs` 一樣——**有登記（>=0）才生效**，冇寫就唔用；
然後要再對比兩條驅動的「成品」，分清係寫法、緩衝使用、定其他問題。

**改動**
- `nc_cfg_load.c apply_i80()`：**唔再**因為 `wr`／`dc` 缺就丟棄整條 I80 entry
  （原本 `e.wr<0 || e.dc<0` → `continue`）；三個控制腳一律「有就記住、冇就 -1」。
- `nc_render.h` `nc_px_i80_cfg_t` 加 `.wr`／`.dc`／`.cs`（-1 = 冇登記）；
  `nc_render_task.c i80_src()` 多一個 `cs_out`，`setup_backends()` 把三支帶入。
- `nc_i80_out.c`（DIRECT）：只 route／claim **有登記**的三支；有登記就照樣做
  「有效腳、唔重複、非保留腳」檢查。冇寫就完全唔理，唔會像 esp_lcd 缺一就整條唔建立。
- esp_lcd 版行為不變（API 本身要求 pins[] 齊 data＋WR＋DC；缺會在 install 大聲報錯）。

**注意（語義變了）**：現在 `/data/config/hardware.json` 仍然寫了 `wr:1`／`dc:2`
→ 佢哋**會生效**（route＋claim），所以實際佔用由 1 支變 **3 支（GPIO14＋1＋2）**。
想「只用一支腳」就唔好寫 `wr`／`dc`（階段② 會順手示範）。

**上板驗證**（fw `e9c69a4-dirty`、app `615ad3f4`、rst=3、idf=v6.1.1 (WSL)）
- `0xF071`：**50.0 fps**、**drops=0**、`frame_us` 20,004、`enc_us` 216、`tx_us` 15
- `0xF06B`：rainbow 64 顆 64 色（`000f1400`/`00101300`/`00111200`…）
- host test 21/21、build rc=0

**兩條驅動「成品」對比（同一板、同一 project、同一 config）**

| 項目 | esp_lcd 版 | 直驅版 | 差異來源 |
|---|---|---|---|
| 內容（0xF06B） | rainbow 64 色 | 同 | **一致**：環由 pixel_paint 寫，兩版共用 |
| fps／drops | 50／0 | 50／0 | 一致 |
| 環槽 | 320 B × 3 | 同 | **緩衝由 `nc_i80_out` 分配**，兩版共用同一段 code → 大小一樣 |
| DMA 槽 | 320 B × 3（我們自己分配） | 同 | 同上；esp_lcd 另有 trans pool／queue（多幾百 B internal） |
| `enc_us` | 159 | 186–216 | **寫法**：直驅 submit 內有 msync 判斷＋phase 快取判斷 |
| `tx_us` | 11 | 15–38 | **寫法**：esp_lcd 只入 queue；直驅即刻 mount＋`gdma_start`＋4 µs 等 FIFO |
| 佔用 GPIO | 10 | 1（現時 3：config 有登記 wr／dc） | **設定**：唔寫 wr／dc 就 1 支 |
| flash | 730,448 B | 724,592 B | esp_lcd 依賴 |

→ **內容／緩衝語義兩版一樣**；差別全部係「提交方式（寫法）」同「flash／腳位」。
殘留 W 值（`0xF06B` 見到 `…3f`）係已知 **mode 冇寫 w 通道** 的內容問題
（status §7.251 未做），唔關驅動／緩衝事。

### 7.257 2026-11-26（階段②：稀疏 I80 data；Matrix 真正變回 1 支腳）

用家批准落階段②：`data:[14]`／`-1`＝未用／自動 8↔16-bit；順手把 Matrix preset 改成
單腳，驗證「寫一支腳就等於用一支腳」。

**改動**
- `nc_cfg_load.c apply_i80()`：`data` 元素 `<0`（-1／省略）＝**未用**（唔再算錯）；
  有效腳數自動決定寬度：**<=8 → 8-bit；9..16 → 16-bit**；>16 → 錯；0 支 → 錯。
  `nc_i80_cfg_t` 加 `n_used`（真腳數；`data[0..n_used-1]` 才是真的）。
  直驅版保持稀疏；**esp_lcd 版**解析時會由安全池自動補齊 width 支 data＋WR＋DC。
  `#include "sdkconfig.h"` 加 host-test guard（cfgstruct_test 直接編這個檔）。
- `nc_render_task.c i80_src()`：直驅版用 `n_used`（`lanes = min(LED.lanes, n_used)`），
  esp_lcd 版照舊要齊 width 支。
- `tools/ncportgen.py`：I80 生成支援稀疏（`n_used`、`data = used + -1`、wr/dc 可選）；
  預置 JSON 直接鏡像 wiring（所以 `data:[14]`）。
- `tools/board.py`：check 接受稀疏；冇 wr/dc 只 **warn**（直驅唔需要），
  有登記才一齊回 pins 做 esp_lcd 對照。
- Matrix 硬體層：`wiring.json` I80 `data:[14]`、刪 wr/dc；`sdkconfig.defaults` 的
  `CONFIG_NETCORE_PIXEL_I80_PINS="14"`；四個 Matrix project 的 `hardware.json` 重新生成。
- host test：`portgen_test` 對齊新 schema（3 個 check 更新）；`run_all.sh` **21/21 全綠**
  （cfgstruct 178/178 項、portgen 全 OK）。

**上板驗證**（fw `0ed60f6-dirty`、app `d2215077`、rst=3、idf=v6.1.1 (WSL)）
- 板上 `/config/hardware.json` 上傳稀疏版（5992 B，sha256 `8109d02b…`）→ reboot
- `0xF071`：**49.9 fps、drops=0**、`frame_us` 20,013
- `0xF06B`：rainbow **64 顆 64 色**（`16010c00`/`15000d00`/`14000e00`…）
- 有效資料腳 = **1 支（GPIO14）**；冇 WR／DC／dummy —— 寫一支腳就等於用一支腳。
- 註：boot 行（`I80 直驅就緒…`）在 USB CDC 起來之前印，log ring 抓唔到；
  但 render 有 `started=1` 而且 `0xF06B` 有正常畫面 = 驅動確實用稀疏設定安裝成功。

**留意**
- esp_lcd 版（`DIRECT=n`）用同一份稀疏 JSON 都會 work（解析層自動補 dummy＋wr／dc），
  但實際佔用會變 10 支（補出來的），唔會同直驅一樣 1 支。
- 16-bit 門檻：**>8 條有效腳**；寫 16 個槽但只有 1 支有效仍然係 8-bit（設計如此）。

### 7.258 2026-11-26（跑分全面重跑＋出圖；現況總記錄）

用家要求：**寫盡記錄現況**，把之前講過的跑分**全部重跑一次**，然後**畫一次圖**睇。

#### 一、身份／環境（呢節所有數字都掛在這組身份上）

| 項目 | 值 |
|---|---|
| 板 | ESP32-S3-Matrix（4 MB flash／2 MB PSRAM）＋64×WS2812 8×8 |
| cid | `54EC`（`.testenv/machine.json` 綁定） |
| IDF | **v6.1.1 (WSL)**（`make.py` 在 WSL 跑；OTA／NC4 在 Windows 側） |
| fw／app | `a7aad43`／`6c7c1c6e`（`rst=3`＝software reset，正常） |
| image | `artifacts/ESP32-S3-Matrix__ESP32-S3-Matrix-LED-Textkit.bin`，**726,800 B**，sha256 `cbfc78e035943252ac64755fb2d1b5ec9bf6cb73abcf8301020ad8a19da1aa03` |
| 建置 | 45 s（incremental）／`--fresh` 92 s |
| OTA | **141.1 KB/s**（726,800 B 用 5.0 s） |
| host test | **21/21 全綠**（cfgstruct 178/178 項、portgen 全 OK） |
| 圖 | [`bench-2026-11-26.png`](docs/assets/bench-2026-11-26.png)（Pillow 畫；重跑方法見 `modules/lab/bench_lab/README.md`） |

> WebMaster 佔住 COM24，所以 `tenv stamp` 的 `board=`／`cid=` 會係 `-`（正常）；
> 想 tenv 探板就先 `POST /api/port/release`。

#### 二、現行設定（runtime 真值）

| 項目 | 值 |
|---|---|
| I80 | **稀疏**：`data:[14]`（1 支真腳）／8-bit／**冇 wr／dc／cs** |
| 驅動 | **直驅**（`CONFIG_NETCORE_PIXEL_I80_DIRECT=y`）；只 route／claim GPIO14 |
| 環 | `i80.prd`：**320 B × 3 格**（internal，零拷貝） |
| 像素 | 64 px × 1 lane；`fmt` WS2812 GRB；`clk_hz=2,500,000`、`bit_cells=3` |
| mode | `rgb_breath`／`rainbow`／`white_breath`（JSON 四層資產） |
| 任務閘 | `render`／`pixel_encode_task`／`pixel_paint_task`／`pixel_effect_task` 全部 `level=4`、`started=1`、`running=1` |

#### 三、上板跑分（10 個樣本，每 0.6 s；`0xF071`）

| 指標 | min | median | max | 備註 |
|---|---:|---:|---:|---|
| fps（×10） | 499 | **500** | 500 | 49.9–50.0 |
| frame_us | 19,758 | **20,003** | 20,078 | 目標 20,000 |
| frame_max_us | — | 20,276 | — | 最差幀 +276 µs |
| enc_us | 147 | **150** | 194 | 編碼本體 |
| tx_us | 15 | **18** | 47 | 提交（直驅在 task context start） |
| eff_us | 13 | **14** | 14 | 效果層 |
| pair_us | 39 | **41** | 42 | 抖動＋配對 |
| apply_us | 31 | **33** | 34 | 套用 |
| commit_us | 6 | **6** | 6 | 落格 |
| lat_us（端到端） | 460 | **461** | — | max 762 |
| starved | 2 | 2 | 2 | render 偶爾冇新格（正常） |
| drops | 0 | **0** | 0 | 冇漏幀 |
| fill | 1 | 1 | 1 | 環有 1 格在用 |

#### 四、一幀 20 ms 去了邊（圖 A）

| 段 | 時間 | 佔幀 |
|---|---:|---:|
| **CPU 全部**（eff 14＋pair 41＋apply 33＋enc 150＋tx 18） | **256 µs** | **1.3%** |
| **DMA 線路**（64 px × 24 bit × 3 cells @2.5 MHz） | **1,843 µs** | **9.2%** |
| **idle**（等下一幀） | **17,904 µs** | **89.5%** |

→ CPU 餘量 >98%；幀率鎖 50 fps 係節拍器決定，唔係性能極限。

#### 五、三個 mode 的畫面檢查（`0xF06B`，每 mode 3 幀）

| mode | 不同顏色數 | 平均亮度 | 判定 |
|---|---|---|---|
| `rgb_breath` | 1 / 1 / 1 | 11.7 / 11.7 / 11.7 | ✅ 單色呼吸 |
| `rainbow` | 1 / **64** / **64** | 11.3 / 11.5 / 11.5 | ✅ 64 顆 64 色 |
| `white_breath` | 64 / 1 / 1 | 11.5 / 20.0 / 9.0 | ✅ 單色呼吸（呼吸值 20→9 有變化） |

> 切 mode 後第一幀仍可能係舊 mode 的畫面（paint 在幀邊界換場），屬已知、正常。

#### 六、記憶體帳（`status mem`／`status sys`）

| 帳 | 值 |
|---|---|
| buffers | 4 個、共 **8,727 B**：`nc4.reply0` 2,615×1（PSRAM）、`usb.rx` 4,128×1、`i80.prd` **320×3**、`usb0.slots` 256×4 |
| heap（internal） | **185,807 B** 可用 |
| h_dma | 178,019 B |
| h_ps（PSRAM） | **2,063,768 B** |

#### 七、兩條 I80 驅動的性能 A/B（同 code、只切 Kconfig；各 5 樣本）

| | esp_lcd 版 | 直驅版 | 判斷 |
|---|---|---|---|
| enc_us（中位） | 196 | 212（兩邊 range 151–217 重疊） | 量測變異，非驅動造成 |
| tx_us（中位） | 11 | 19 | **結構性**：直驅在 task context 做 mount＋gdma_start＋4 µs FIFO 等待；esp_lcd 交 ISR |
| fps／drops | 50／0 | 50／0 | 一樣 |
| flash | 730,448 B | **724,592 B**（階段①時；現 release 726,800 B 含後續功能） | 唔 link esp_lcd i80 |
| 佔用 GPIO | 10 | **1**（稀疏設定後） | 設計目標 |

結論：**唔值得**再追呢 8–19 µs；詳見 §7.256。

#### 八、本輪（2026-11-26）已完成嘅 commit

`c493fdc`（階段①上板）→ `2cd136e`（保留真熒幕接駁位）→ `a076219`（完整 LCD 化：
cmd/DC/CS）→ `3e55192`（AGENTS）→ `e9c69a4`（照 IDF 對照修正 clk／swizzle）→
`0ed60f6`（wr／dc 有登記才生效）→ `1c78a0b`（階段②稀疏 data，Matrix 1 支腳）→
`a7aad43`（背壓／frame 邊界文件）。全部**未 push**。

#### 九、仍然未驗證／未做（誠實清單）

- **LCD 面板**：cmd phase／DC 四段電平／CS 時序未有硬件驗證（冇面板）；多 device 切換未做。
- **16-bit 資料路徑**：冇 16-bit 硬件，未上板。
- **驅動 idle gap／underrun 上報**：內部有計數但未入 `0xF071`（想量「誰等誰」要加）。
- **深睡／重啟後 DMA 狀況**：未有專門測試。
- **push**：等用家明示。

### 7.259 2026-11-26（FPS 精度：照標準重跑＋「平均要準確 50.000」）

用家要求：照過去標準跑測試；而且**平均 fps 要非常準確、盡量平均 50**（兩粒 IC 要同步，
平均值偏了會慢慢走位）。→ 照做，並**升級量測工具**（舊法量化極限 ±50 ppm，睇唔到細節）。

#### 一、標準測試（原封不動，照 `docs/02_guides/fps-stability.md`）

`fps_trace --seconds 60 --reset`（fw a7aad43、idf=v6.1.1 (WSL)）：

| 指標 | 值 |
|---|---|
| frames | 2,983 |
| avg | **20,000 µs（50.00 fps）** |
| sd | **52 µs（0.26% of target）** |
| min / max | 19,582 / 20,484 µs（max deviation 484 µs） |
| bad | **0** |
| starved / late | 3 / 0 |
| slack / catchup / overrun | 50,000 µs（滿）/ 205 / 2 |
| verdict | **STABLE** |

`fps_drift`（舊法，5×20 s）：mean **−30 ppm**、sd 24.5、worst 50 —— 但呢個係
`avg_us` 整數 µs 的 **±50 ppm 量化極限**，唔可以當真。

#### 二、工具升級：`fps_drift.py --precise`（sub-ppm）

`0xF081` 本身有 `sum_us`（累計間隔）＋`n`（幀數），用差分就避開量化：

```text
avg = (sum_us_end − sum_us_start) / (n_end − n_start)
ppm = (avg − target) / target × 1e6
```

5 輪 ×60 s（`--windows 5 --window 60 --precise`）：

| 輪 | avg（µs） | ppm |
|---|---:|---:|
| 1 | 19,999.9907 | −0.47 |
| 2 | 20,000.0343 | +1.72 |
| 3 | 19,999.9663 | −1.68 |
| 4 | 20,000.0756 | +3.78 |
| 5 | 19,999.9243 | −3.78 |
| **平均** | **≈20,000.000** | **−0.09（sd 2.63、worst 3.78）** |

→ **設備內部時間基準 = 50.000 fps**（`esp_timer` 週期 20,000 µs = 1,600,000 個 80 MHz
cycle，整數無餘，所以唔會累積漂移）。

#### 三、絕對頻率：對外部參考（host NTP）量 600 s

設備內部「自己量自己」永遠≈0 ppm；真正嘅絕對誤差只來自 **XTAL**。用
`Δframes / Δhost_time` 對 host NTP 時鐘量 10 分鐘（30,001 幀）：

- 絕對 fps = 50.0014（+28 ppm，600 s 端點法；量化 33 ppm/幀）
- 90–600 s 線性回歸：**−4.9 ±8.7 ppm**（σ 8.7 ppm；前 90 s 有 host 時鐘調整暫態）
- 設備內部：−0.29 ppm
- → **純 XTAL 誤差在 ±10 ppm 量級**（S3 40 MHz XTAL 典型 ±10 ppm）

**量測極限**：host NTP root dispersion 0.168 s、poll 4,096 s；要 <5 ppm 要 GPS PPS 或
第二塊板對量。另註：`sum_us` 係 32-bit µs，**~71.6 min 會 wrap**，precise 窗口要 <60 min。

#### 四、兩粒 IC 要同步（結論）

- 兩塊板**各自內部**平均值都係 50.000，唔會靠自己漂。
- 兩塊之間只剩 **XTAL 差異 ≈ 2×XTAL ppm（10–30 ppm 量級）**；resync 間隔：

| 相對漂移 | 1 ms | 5 ms | 20 ms |
|---|---|---|---|
| 10 ppm | 100 s | 8 min | 33 min |
| 20 ppm | 50 s | 4 min | 17 min |
| 30 ppm | 33 s | 3 min | 11 min |
| 50 ppm | 20 s | 2 min | 7 min |

- 想「長期唔使理」：需要（a）定期 resync（master 廣播 frame index／tick）或
  （b）每粒用外部參考校準 ppm。注意 **esp_timer 粒度 1 µs = 50 ppm**，要 sub-ppm
  修正要用 dither（20,000／20,001 µs 交替 N 幀）。
- 呢兩樣**未做**（等用家決定要唔要；見下面建議）。

#### 五、圖／檔案

- 圖：[`fps-precision-2026-11-26.png`](docs/assets/fps-precision-2026-11-26.png)
  （A 內部 5 輪 ppm、B 絕對 600 s、C 兩 IC resync 表、D 標準測試摘要）
- 工具：`tools/fps_drift.py --precise`（新）；`tools/fps_trace.py`（不變）
- 原法數據：CSV `artifacts/_tmp/fps_drift_precise.csv`、絕對量測 `artifacts/_tmp/abs_fps.json`

#### 六、下一步建議（兩個 IC 長期同步）

1. **resync 機制**：master 每 N 秒廣播 frame index／tick，slave 對齊（最直接，
   容許 drift 越大就 resync 越密；已有 resync 表可定 N）。
2. **每粒 ppm 校準欄**：`system.json` 加 `fps_ppm`，用 dither 實作 sub-ppm 修正；
   校準值由 host 量（今次方法）寫入。
3. 兩者可以並存：先校準（拉長 resync 間隔），再用 resync 封頂。

### 7.260 2026-11-26（應用硬件 device 層 runtime 化：`/data/config/devices.json`）

用家：「我當初設計係像 mpy 一樣**現場改動**」——device 設定（WS2812／PCA／SD…）要喺
裝置上改到，唔使重 build。今次落地：**新增 runtime device 層**，第一個接 LED。

#### 一、新層

| 層 | 檔案 | 換它要重 build？ |
|---|---|---|
| F.device（build-time 預設） | `ports/hardware/<board>/driver.json` → build 時生成 `preset_devices.json` | 改板級預設要 |
| **F.device（runtime）** | **`/data/config/devices.json`** | ❌ **改完 reboot 即生效** |

- 第一次開機 / FAT 冇檔時由 embedded preset seed（內容＝driver.json 鏡像＋解釋）；
- `nc_cfg` 新 `apply_devices()` 解析（`nc_cfg_devices()` 取用）；render 的 `led_cfg()`
  **runtime devices 優先**，冇檔／冇宣告 LED 才退回 build-time `nc_port_led()`；
- 未支援 device（TFT／PCA9685／SD…）寫 `enable=1` → 開機 **大聲 warn**（鐵律 9），
  唔會靜默；
- device 只寫 `bus:{type,index}`＋型號參數，**腳位仍然只在 hardware.json**。

#### 二、上板驗證（fw `75421da-dirty`、app `fd0d188d`、idf=v6.1.1 (WSL)）

| 操作 | 結果 |
|---|---|
| 首次開機 | `/data/config/devices.json` 自動 seed（2,828 B，driver.json 鏡像） |
| 改 `"LED".enable = 0` + reboot | 環由 `i80.prd 320B×3` → **`mock.prd 320B×3`**（燈鏈明確停用） |
| 改回 `enable = 1` + reboot | 環回到 **`i80.prd`**；`0xF071` 49.9 fps、drops 0；`0xF06B` rainbow 64 顆 64 色 |

**過程中抓到 bug**：`driver.json` 寫 `"enable": 1`（數字），但 parser 用 `cJSON_IsTrue()`
只認 `true` → seed 出嚟即刻被當成「關」。已改成 `dev_enabled()`（`true/false` 同 `1/0`
都收）。呢個係 runtime layer 的實戰教訓，已寫入註解。

#### 三、檔案

- `firmware/components/sys/config/nc_cfg_load.c`：`apply_devices()`／`nc_cfg_devices()`／boot 載入／log
- `firmware/components/sys/config/include/nc_cfg_types.h`：`nc_devices_cfg_t`
- `firmware/components/tasks/render_task/nc_render_task.c`：`led_cfg()` runtime 優先
- `firmware/main/main.c`＋`firmware/main/CMakeLists.txt`：embed＋seed `devices.json`
- `tools/ncportgen.py`：`gen_preset_devices()`（driver.json → preset_devices.json）

#### 四、未做（明講）

- 只有 **LED** 有 device driver；其餘 device 仍然「聲明但有 warn」。
- 未支援 device 冇 runtime `error` 指令回報（只有開機 log）；`status cfg` 未顯示 devices 統計。
- 未有 WebMaster 專用 device 編輯頁（用現有檔案編輯就可以）。

### 7.261 2026-11-26（devices 預置補返 repo 鏡像：同 hardware.json 對稱）

用家睇完之後問「係咪失衡？我見唔到 driver.json」。查證：
- `driver.json` **仍然存在**（`ports/hardware/<chip>/<board>/driver.json`，5 塊板，git 追蹤）；
  佢係 **build-time 板級設定**，照設計**唔會**出現在裝置 `/data/config`。
- 但 `devices.json` 之前**只有裝置上有**（build 時生成、開機 seed），repo 睇唔到 →
  同 `hardware.json`（有 `ports/project/.../data/config/hardware.json` 鏡像）**唔對稱**。
  呢個就係「失衡」嘅真正來源。

**補齊**
- 新 `tools/sync_devices_presets.py`：由 driver.json 生成預置，鏡像到
  `ports/project/<chip>/<board>/data/config/devices.json`（default project），
  `--check` 可驗同步；同 `sync_hardware_presets.py` 一個做法。
- `firmware/main/CMakeLists.txt`：project 有 `data/config/devices.json` 就優先嵌入
  （同 hardware.json 一樣）；冇就用 ncportgen 即時生成。
- 已生成 5 個鏡像：P4-ETH、S3-Matrix、S3-N16R8、S3-SuperMini、S3-Zero-Show。

**兩個檔嘅分工（唔會打架）**

| 檔案 | 層 | 邊個睇 | 幾時用 |
|---|---|---|---|
| `ports/hardware/<board>/driver.json` | build-time 板級 | ncportgen／build | 產生預設；改完要重 build |
| `ports/project/.../data/config/devices.json` | project 預置（repo 鏡像） | build 時嵌入 | 給人睇／改；改完重 build 只影響**新 seed** 的裝置 |
| `/data/config/devices.json` | runtime（F.live） | nc_cfg | 開機讀；**改完 reboot 即生效** |

**Seed 語意（重要）**：`seed_file()` 只喺檔案**唔存在**時寫入 → 已經有
`/data/config/devices.json` 的板，OTA 新 firmware **唔會**覆蓋它。要套用新預置：
刪 `devices.json`＋reboot（或 `fs_format`）。換 project 亦一樣。

**驗證**：fw `ac3555c-dirty`、app `a0bb64d0`；環 `i80.prd 320B×3`、`0xF071` 49.9 fps／drops=0。

### 7.262 2026-11-26（runtime device 層正名：`/data/config/driver.json`；FAT 最高權威）

用家要求：「想它存在於 FAT，FAT 權限高過 `ports/hardware/<chip>/<board>/driver.json`，
壞了才返回過去。」→ 照做，runtime 檔名由 `devices.json` **正名為 `driver.json`**
（舊名仍然接受，兼容今日之前產生的機）。

**優先次序（三層）**

| 次序 | 來源 | 何時用 |
|---|---|---|
| ① **FAT `/data/config/driver.json`** | 用戶／現場改 | 存在且 JSON 合法 → **最高權威**（重啟即生效） |
| ② 舊名 `/data/config/devices.json` | 今日之前 seed 落去的機 | ① 唔存在時讀（兼容） |
| ③ build-time `ports/hardware/<board>/driver.json` | 板級 generated `nc_port_led()` | ①② 都冇、或者**壞檔** → 自動回退 |

- **壞檔行為**：JSON parse 失敗 → `present=false` → 回 build-time 預設，並且**大聲 warn**
  （`/data/config/driver.json 壞檔／讀唔到 → 回 build-time driver.json 預設`，鐵律 9）。
- 腳位仍然只在 `hardware.json`（FAT）／`wiring.json`（build-time）；device 只寫 bus 引用。

**repo 鏡像**：`tools/sync_driver_presets.py`（原 `sync_devices_presets.py` 改名）由
build-time driver.json 生成 `ports/project/<chip>/<board>/data/config/driver.json`
（5 個 project：P4-ETH／S3-Matrix／N16R8／SuperMini／Zero-Show）。
`firmware/main/CMakeLists.txt`：project 有鏡像就優先嵌入，冇就用 ncportgen 生成。

**上板實測**（fw `1b802f5-dirty`、app `3bff73ea`、idf=v6.1.1 (WSL)）

| 操作 | 環 | 結論 |
|---|---|---|
| 首次開機 seed `/config/driver.json` | `i80.prd` | FAT 檔出現、正常跑 |
| FAT 改 `LED.enable=0` + reboot | **`mock.prd`** | **FAT 權威 > build-time** |
| FAT 寫壞 JSON（`{ this is not json`）+ reboot | **`i80.prd`** | **壞檔自動回 build-time** |
| 還原合法 JSON（enable=1）+ reboot | `i80.prd`；49.9 fps／drops=0 | 正常 |

**WebMaster／IDE 注意（未修）**：reboot 之後 WebMaster 條 link 會斷，要重新 connect；
`POST /api/scan` 有時會令 link 斷（manifest 409）。繞路：先 release port →
`python tools/nc4.py --port COM24 raw 0x200B 00` → reclaim → reconnect → refresh。
而家 manifest 21 個檔，包括 `/config/driver.json`。**TODO**：WebMaster reboot 後自動重連＋自動 scan。

### 7.263 2026-11-26（狀態儲存格式：JSON 只做人機介面，機存緊湊二進位）

用家定案：設定系統一律「**出廠 → FAT 微調 → 壞了回退**」；而且值會登記入
**state manager**，所以要有**緊湊、版本化、可校驗**的二進位格式，**唔好直接存 JSON**。
效果同樣：JSON 只做輸入，讀完即刻轉 runtime 緊湊形態。

**已寫入設計文件**：[`state-storage-format.md`](docs/03_notes/state-storage-format.md)

- **統一四層**：L0 出廠（embedded）→ L1 FAT JSON（人手改）→ L2 派生二進位 cache
  → L3 壞檔回退（last-known-good／L0），全部有 magic＋ver＋crc32。
- **`NCB2`**：state manager 通用狀態 blob（字典＋TLV＋zigzag varint＋CRC）。
  取代現時 `nc_state` 嘅 raw struct（raw struct 一改 size 就 drop 值）。
- **`NCC2`**：config 派生 cache（`cfg_hash` 綁 L1 JSON；正常開機唔使 cJSON）。
- **`PXA2`**：pixel assets 編譯 cache（mode／effect program）；layout 已有 `.pxlt`，唔重做。
- 落地次序 P1（NCB2+state）→ P2（NCC2 hardware/driver）→ P3（PXA2）→ P4（status 顯示），
  合計約 3–4.5 日。

**原型量測**（`modules/lab/state_format_lab/ncb2_preview.py`）：通用 JSON→NCB2 在
Matrix 7 個 config/asset 檔由 13,971 B → **8,788 B（省 37.1%）**；固定 schema 預計再細 50%+。

### 7.264 2026-11-26（layout 快取改名：`.pxlt` → `.layout`；避免同舊專案撞名）

用家問「`.pxlt` 係咩？好似同舊專案撞名」+ 提供舊 repo `tools/PC/`（有 `PXLDv3Splitter.py`）。

**`.pxlt` 係咩**：firmware 自己生成嘅 **layout 二進位快取**（magic `PXLT`），
放喺裝置 `/data/cache/<key>.pxlt`；內容係「mode＋map＋px＋assets」編譯後嘅
aprog／job／runs 表。**唔係 repo 資產**（git 冇），純快取：刪咗只會下次重建、慢一次。
舊專案冇 `.pxlt`，但有 `tools/PC/PXLDv3Splitter.py`（**PXLD** v3，MicroPython 年代的
layout 打包器）——字頭太似，容易混淆。

**改名**（避免撞名）：
- 副檔名 `.pxlt` → **`.layout`**（NetCore Layout Table）
- magic `"PXLT"`(0x544C5850) → **`"NCLAYOUT"`**(0x544C434E)
- bench 路徑 `/data/bench_layout.pxlt` → `.layout`
- 舊 `.pxlt` 會因為 magic 唔夾自動當壞檔重建；已喺板上刪除舊檔。

**上板驗證**（fw `6322f7c-dirty`、app `2b3f0c35`、idf=v6.1.1 (WSL)）
- 刪 6 個舊 `.pxlt`＋reboot＋`FILE_SCAN`：manifest **18 個檔**、冇 `.pxlt`
- 新 `.layout` 自動出現：`7c46854b.layout`、`b953219b.layout`、`db1a33bf.layout`
  → 即係 firmware 寫入新格式、舊檔唔再用
- host test 21/21 全綠；LED 正常（i80.prd、49.9 fps／drops=0）

**舊專案工具對照（避免重複）**：`tools/PC/` 嘅工具係 MicroPython/WebREPL 年代
（`NetBusMaster`、`storage_tool`、`PXLDv3Splitter`、`upload_pixel_lab`…）；
本 repo `tools/` 係 ESP NC4 協議專用（`nc4.py`、`ota.py`、`tenv.py`、`ncportgen.py`…），
**冇直接重複**。唯一概念重疊係「上傳檔案」——但協議唔同（NC4 vs WebREPL），所以保留。

### 7.265 2026-11-26（狀態 schema：路徑字典 → (id, 值)；實測省 99%）

用家提出：舊專案 `slave/schema/` 已經有「schema 做資料」嘅做法；硬件有上限
（SPI≤2、I2C≤2、UART≤3、I80≤2、GPIO≤48…），所以狀態 key 係有限集合；
不如用 schema 定義「路徑 → u16 id ＋ 型別／範圍／預設」，儲存只寫 `(id, 值)`，
唔存 key 字串。→ 已設計＋原型量測。

**已寫入**：[`state-schema.md`](docs/03_notes/state-schema.md)

- key id：`domain(4b)|unit(4b)|index(4b)|field(4b)`（u16，總共 65,536 個 key）——**2026-11-27 已改 u32 8/8/8/8，見 §7.291**。
- 格式 `NCSTATE`：header 12 B（magic/ver/count/crc）＋ `(id varint, value zigzag varint)`
  按 id 升序；**sparse，只存同 default 唔同嘅值**。
- 型別／範圍／預設全部喺 schema；超出＝parse error（唔截斷）；schema ver 一改，
  舊 blob 自動拒讀。
- 同 NCB2 分工：NCSTATE＝固定 schema（最省）；NCB2＝動態／自描述（pixel assets 等）。
- 舊專案對照：`slave/schema/*.json` 係 **command schema**（cmd+payload 型別，
  `schema_codec.py` 編 dispatch 表）——同一哲學；我哋而家補 **state schema**。

**原型實測**（`modules/lab/state_schema_lab/schema_preview.py`）：

| | JSON | NCSTATE |
|---|---:|---:|
| hardware.json＋driver.json 合計 | 8,822 B | **85 B（省 99.0%）** |

85 B = Matrix 實際改咗嘅 21 個 key（schema 25 條）；全 config 估 150–400 B。

**落地計劃**：P1 schema 編譯＋NCSTATE codec＋host test（1 日）→ P2 `nc_state` v2 用 NCSTATE
（1 日）→ P3 JSON parser 改「路徑→id」（1 日）→ P4 status 顯示（0.5 日）。

**magic 登記表**已加入文件：NCB2／NCSTATE／NCC2／PXA2／NCLAYOUT，新格式一律 `NC` 字頭。

### 7.266 2026-11-26（硬件矩陣：列出所有硬件／IO 位置 → 儲存上限可算）

用家提出：JSON 列出所有支援硬件（預設 `enable: 0`），裏面填 GPIO＋少量數值，
令快速選配＆儲存上限明確（唔好唔知幾時爆）。→ 已設計＋原型計數。

**已寫入**：[`hw-matrix.md`](docs/03_notes/hw-matrix.md)

- 矩陣：**356 keys** 覆蓋所有支援硬件（pin 48 位置 × 3＝144 最大項；i80 2×22；
  led 2×10…）；加硬件＝加 unit，加欄位＝+7 B worst/key。
- NCSTATE 上限公式：`12 + N×7` → **worst 2,504 B**、典型（i80+led）**236 B**、
  Matrix 實際 ~160 B；NVS 4 KB blob 內 OK（餘裕 36%）。
- 未來增長：`N ≤ 583`；超過就拆 blob 或用前綴壓縮。
- **GPIO 48-bit bitmap**（`uint64_t`）：enable 時佔 bit，衝突 O(1)；
  reserved mask 預載（flash 26–37、USB 19/20、console 43/44、strapping 0/3/45/46）。
- 模板 JSON（全 enable=0）約 5.1 KB，只係人睇模板；儲存用 NCSTATE sparse。
- 編譯期不變量：`static_assert(12 + NC_HW_MATRIX_KEYS*7 <= 4096)` —— 加硬件時
  一超出就 **build 失敗**（唔會 runtime 先爆）。

原型：`modules/lab/state_schema_lab/hw_matrix_preview.py`（實跑：356 keys、
worst 2,504 B、template 5,082 B、bitmap 衝突檢查 OK）。

### 7.267 2026-11-26（SPI schema 定案：照舊專案補多線／force_machine）

用家提醒「SPI 有點特別麻煩，睇舊項目點設定」。查舊 repo `slave/driver/spi_drv.py`：

- **兩條路**：`lcd_bus.SPIBus`（DMA、多線：`data_pins` 1/2/4/8 條，QSPI／octal 都得；
  單線＝`data_pins[0]` 或 `GPIO.mosi`）／`machine.SPI`（單線同步；`force_machine=1`
  或 lcd_bus 失敗時用，`data_pins[0]` fallback 當 `mosi`）。
- `data_pins: []`／`null`／缺省 **三者等效**；`force_machine` 用嚟避 DMA 撕裂（APA102）。
- claim：`sck`／`mosi`／`miso`＋每條 data 線（label `spi{id}_d{i}`）。
- S3 Octal PSRAM：GPIO33–37 不可用（板級 reserved mask 已有）。

**矩陣更新**：`hw.spi` 由 7 → **17 欄位／通道**（id、baud、phase、polarity、sck、
miso、mosi、force_machine、lines、data0..data7），2 通道＝34 keys。
全矩陣 356 → **376 keys**；NCSTATE worst 2,504 → **2,644 B**（仍 <4 KB，餘裕 35%）。

已更新 [hw-matrix.md §1.1](docs/03_notes/hw-matrix.md)（含 ESP-IDF C 對應：
`spi_bus_config_t.data0..data7`、`spi_device_polling_transmit`），原型
`hw_matrix_preview.py` 亦改 17 欄位重跑。

### 7.268 2026-11-26（SPI 模式由 `data_pins` 長度決定——照 `mp_lcd_bus` 源碼確認）

用家：想**繼續用舊 JSON 形狀**，內部點轉化冇所謂；`data_pins: [14]` 會**部分決定模式**。
查 `C:\Users\bl24847\Documents\code\git\mp_lcd_bus\esp32_src\spi_bus.c`：

| `data_pins` 有效數 n | 模式 | `spi_bus_config_t` |
|---:|---|---|
| 0／缺省／`[]`／`null` | 未設定多線 | lcd_bus 用 `(mosi,)`；machine 用 `sck+mosi` |
| **1** | 單線（TX only） | `mosi_io_num = data[0]`（APA102／WS2801） |
| 2 | 半雙工 | `mosi=data[0]`、`miso=data[1]`、`SPI_DEVICE_HALFDUPLEX` |
| 3 | quad（含 WP） | `quadwp=data[2]` |
| 4 | quad（QIO） | `quadwp=data[2]`、`quadhd=data[3]` |
| 5–8 | octal | 再加 `data4..data7`；要 `SPICOMMON_BUSFLAG_OCTAL`（lcd_bus 冇設、C 版會設） |

其他源碼事實：`data=[...]`＋`clk`（n 1..8）或 `sck`＋`mosi` 兩種寫法；`host` 有效
`1..SOC_SPI_PERIPH_NUM-1`；`freq`＝舊 `baudrate`；`phase`／`polarity` machine 版才有；
`queue_depth`、`dc` 係 lcd_bus 參數；`force_machine=1` 走同步唔用 DMA（APA102）。

**schema 更新**：每 SPI 通道 17 → **19 keys**（加 `queue_depth`、`dc`），2 通道 38 keys；
全矩陣 376 → **380 keys**；NCSTATE worst 2,504…2,672 → **2,672 B**（NVS 4 KB 仍 OK）。
**模式係衍生值**（parse 時由 data0..7 有效數算出，唔存）；n>4 而芯片唔支援 octal →
明示 error，唔靜默降級。

文件：hw-matrix.md §1.1 已重寫（含源碼對照）；原型重跑。

### 7.270 2026-11-26（狀態形態三種＋激活機制：enable=0 零成本）

用家問：「FAT 同 PSRAM 嘅形態係咪唔同？我需要激活機制，唔需要全部一開始放上去。」
→ 已定案並寫入 [`state-activation.md`](docs/03_notes/state-activation.md)。

**三種形態（同一個事實，三種表示）**
- A. **FAT JSON**：路徑名＋完整值（人改；8.8 KB）
- B. **FAT／NVS NCSTATE**：sparse `(id, 值)`＋CRC（~160 B–2.7 KB）
- C. **RAM**：`uint32_t val[380]`（1,520 B）＋valid bitmap（48 B）＝**~1.6 KB，放 internal
  RAM 而唔係 PSRAM**（PSRAM 讀取慢 ~10×；只留俾已激活 unit 嘅大 buffer）。

**激活機制：declared ≠ enabled ≠ activated**
- `declared`（schema 有 entry）→ `enabled`（config enable=1）→ `activated`（driver 裝好、
  GPIO claim、buffer allocate、任務接上）；`activated ⊆ enabled ⊆ declared`。
- `enable=0`：**零 GPIO、零 buffer、零 driver**，只佔 `val[]` 4 B＋bitmap 1 bit。
- 開機分階段：B05-core（固定核心）→ B05-cfg（parse→NCSTATE→`val[]`，唔裝 driver）
  → B05-act（只 activate enabled=1，按依賴圖 topo 排序）→ B05-defer（enable=0 唔郁）。
- 激活狀態機：`off→requested→resources→ready→running`，失敗入 error 但唔拖死 boot；
  依賴圖（pin→spi→tft/apa102、i2c→pca9685/xl9555/gt1151q/husb238、i80→led…）。
- 記憶體帳：Matrix i80+led 激活 ≈3 KB；SPI 未接裝置 0；TFT ≈16–32 KB；唔激活全部 ≈幾 KB。
- Runtime `activate`／`deactivate` 指令排第二階段（先做「只裝 enabled」＋`status hw`）。

**落地**：A1 狀態機＋B05-act（1 日）→ A2 依賴圖＋GPIO claim＋refcount（0.5 日）→
A3 `status hw`（0.5 日）→ A4 runtime 指令（1–2 日，可選）。

### 7.271 2026-11-26（激活在「生成期」決定：ncportgen 輸出 preset_activation.json）

用家定案：**激活與否在生成過程（`ports/` → ncportgen）決定**，唔係 runtime 探測／動態開。

**ncportgen 新增 `gen_activation()`**（`tools/ncportgen.py`），生成
`preset_activation.json`：

```json
{ "version": 1, "units": [
  { "unit": "pin", "level": 0, "enabled": 0, "deps": [], "missing_deps": [] },
  { "unit": "usb",  "level": 0, "enabled": 1, "deps": [] , "missing_deps": [] },
  { "unit": "i80",  "level": 1, "enabled": 1, "deps": [],    "missing_deps": [] },
  { "unit": "led",  "level": 2, "enabled": 1, "deps": ["i80"], "missing_deps": [] },
  { "unit": "spi",  "level": 1, "enabled": 0, "deps": [],    "missing_deps": [] }
]}
```

- `enabled` 來源：bus 睇 `wiring.json` 的 `enable`；device 睇 `driver.json` 的 `enable`
  （LED 由 `gen_led` 結果，已計 project 讓位）。
- `level`＝激活次序（0 平台／1 bus／2 device）；`deps`＝依賴 unit；
  **生成期已檢查 missing_deps**（例如 spi device 但 spi 冇 enable → 即刻列出），
  唔使等開機才發現。
- **bus 唔依賴 PIN**（bus 自己擁有 GPIO；`PIN` 只係通用 label 表）——初版誤加
  `pin` dep，實跑發現 Matrix 的 PIN enable=0 但 I80/I2C 正常，已修正。
- Matrix 實跑：enabled = `usb`(0)、`i2c`(1)、`i80`(1)、`led`(2)；`spi` 等其餘 0。

**firmware 側（下一步 A1）**：ncportgen 會把同一張表編成 `const nc_act_desc_t
nc_port_act[]`（連 `nc_port.c`），B05-act 只按 `enabled=1`＋`level` 次序 install；
`enable=0` 永遠唔郁（零 GPIO／零 buffer）。runtime `activate` 指令**唔做**
（改 config → 重 build 或 reboot 生效，可預測、唔探測硬件）。

### 7.272 2026-11-26（中間產物必帶來源哈希：開機比對，一樣直接載入）

用家定案：中間產物（NCSTATE／NCC2／PXA2／activation）要寫入**來源 JSON 哈希**；
開機對哈希：**一樣＝直接載入，唔一樣＝重新生成**。

**統一 header**（`state-storage-format.md §8`）：

```text
magic | ver u16 | flags u16 | src_hash u32 | payload_len u32 | blob_crc u32
```

- `src_hash`：來源 JSON 嘅 CRC32（IEEE），按固定次序
  `crc32(hash, "<檔名>\0" + raw_bytes)`；用 FAT 上 raw bytes，唔做 normalization。
- `blob_crc`：payload CRC32；`ver`：格式版本（一改即拒讀舊 blob）。
- 開機：`file && ver 夾 && src_hash 同 && blob_crc 過` → 直接載入（hit）；
  否則 parse JSON 重新生成、atomic 替換、log miss（old→new）。
- **NCSTATE header 由 12 B → 16 B**（加 `src_hash`）；NCC2／PXA2 同樣；
  NCLAYOUT 本身 `key` 已係來源內容 hash，唔重複加（文件寫明等價關係）。

**生成期激活表**（ncportgen）已即時加：`preset_activation.json` 有
`src_hash: 0x014323ff`＋逐檔 `crc32`（wiring.json 0xa6490d8f、driver.json 0x7043699a）；
Matrix 實跑驗證。日後 compile 成 `nc_port_act[]` 時一併帶 ver/src_hash，
boot log／`status hw` 可核對。

### 7.273 2026-11-26（簡化：真正只有兩個格式——NCSTATE 狀態檔、NCLAYOUT layout 快取）

用家：「NCSTATE／NCC2／NCLAYOUT 有那麼多東西嗎？很多簡稱我實際上不知道是什麼。」
→ 係我哋之前列多咗。已簡化並寫入對照表（`state-storage-format.md §6.5`）：

| 簡稱 | 意思 | 狀態 |
|---|---|---|
| **NCSTATE** | 設定值嘅機讀檔（`state.ncst`，sparse id＋值＋CRC） | ✅ **唯一新格式，要做** |
| **NCLAYOUT** | layout 編譯快取（`.layout`，原 `.pxlt`） | ✅ **已經有**，firmware 自己寫 |
| NCB2 | 通用自描述 blob | ⏸ 暫緩（冇需要） |
| NCC2 | config 派生快取 | ❌ **取消**（NCSTATE 已做到同一件事） |
| PXA2 | pixel assets 編譯快取 | ⏸ 暫緩（parse 唔慢） |

**結論**：真正要記嘅只有 **NCSTATE**（設定值機讀檔）同 **NCLAYOUT**（layout 快取，已有）；
其餘係「將來有需要再算」，唔會而家做。文件保留只為防再撞名。

**下一步**維持：A1（firmware 讀 activation 表、只裝 enabled）＋P1（NCSTATE codec）——
而 P1 就係實現嗰「唯一新格式」。

### 7.274 2026-11-26（命名清楚化：`state.ncst` 與 `<key>.ncc`；唔再用代號）

用家：「NCS1／NCLT 不一定要四個字，但一定要描述清楚，現在根本不清不楚。」
→ 全部改成**自述式命名**，magic 直接用 ASCII 全名。

**最終只兩個格式**

| 檔案 | 格式 magic | 做咩 | 狀態 |
|---|---|---|---|
| `/data/config/state.ncst` | `"NCSTATE1"` | 設定值嘅機器版（sparse id＋值＋CRC） | ✅ 唯一新格式（未做，P1） |
| `/data/cache/<key>.layout` | `"NCLAYOUT"` | layout 計算結果快取 | ✅ **已改好、上板驗證** |

**改動（code）**
- `nc_px_layout.c`：header magic 由 `uint32_t "NCLT"` → **8-byte ASCII `"NCLAYOUT"`**；
  macro 改為 `NC_LAYOUT_MAGIC[]`（char 陣列，避免 GCC15 的
  `-Werror=unterminated-string-initialization`：`"NCLAYOUT"` 9 B 放唔落 char[8]）。
- paint task 三個 cache 路徑 `.nclt` → `.layout`；bench 路徑改 `bench_layout.layout`。
- 舊 `.pxlt`／`.nclt` 都會因 magic/路徑唔夾而自動重建（純快取）。

**上板驗證**（fw `a2e85c0-dirty`、app `0278b169`、idf=v6.1.1 (WSL)）
- 刪除 3 個舊 `.nclt` → reboot → `FILE_SCAN`：manifest **18 檔**；
- 新檔案出現：`7c46854b.layout`、`b953219b.layout`、`db1a33bf.layout`
  → firmware 真係寫 `"NCLAYOUT"` 格式；
- host test 21/21；LED 正常。

**取消／暫緩嘅代號**（文件已寫明）：`NCB2` ⏸、`NCC2` ❌ 取消、`PXA2` ⏸；
`state.ncst` 係唯一會新增嘅格式。命名規矩：**檔案名講用途、magic 用 ASCII 全名**，
唔再用要查表嘅代號。

### 7.275 2026-11-26（統一格式定案：NCSTATE 一個格式＋內部自描述；pixel 例外）

用家定案：**全部統一格式＋內部自描述**；pixel 系列可保留自己一個格式；
state manager 只有一個格式。並問「為什麼 NCSTATE1 有個 1」——答案：我加錯咗，
版本應該喺 header `ver u16`，唔應該放入名 → magic 改回 **`"NCSTATE"`（冇 1）**。

**最終只有兩個格式**（[`state-storage-format.md`](docs/03_notes/state-storage-format.md) 重寫）：
- `/data/config/state.ncst`：magic **`"NCSTATE\0"`**，state manager **唯一格式**；
- `/data/cache/<key>.layout`：magic **`"NCLAYOUT"`**，pixel layout 大表（例外）；
- 舊 `NCB2`／`NCC2`／`PXA2`／`NCS1`／`NCLT` **全部作廢**。

**NCSTATE 佈局**：header 24 B（magic 8＋ver/flags/count 6＋src_hash/len/crc 12）
＋逐筆 record `type u8 | key varint | len varint | value`。
- `type`：1=uint、2=sint、3=bytes、4=bool；`len` 令 reader 可以**跳過唔識嘅欄位**
  → 真正「內部自描述」，schema 只係加速／驗證表。
- **sparse**：只存同預設唔同嘅值。

**實測**（`modules/lab/state_schema_lab/unified_state_preview.py`）：
JSON 8,822 B → **NCSTATE 80 B（省 99.1%）**；9 筆 record、每筆平均 6.2 B；
舊構想（id+值無 type/len）約 52 B → 統一格式多 28 B，換嚟自描述＋向前兼容。
worst-case 380 key ≈ 3.1 KB（NVS 4 KB OK）。

**命名規矩**：magic 用 ASCII 全名、**唔加版本數字**（version 喺 header `ver`）；
檔案名講用途；新格式先喺 magic 表登記。

### 7.276 2026-11-26（P1 開始：NCSTATE codec＋host test 22/22；未接 runtime）

用家：「正可以執行測試了」→ 開始 P1（統一狀態格式實作第一步）。

**已實作（純 C codec，未接 runtime）**
- `firmware/components/sys/state/include/nc_state_blob.h`＋`nc_state_blob.c`：
  * header 26 B：`"NCSTATE\0"`（8）＋ver u16＋flags u16＋count u16＋
    src_hash u32＋payload_len u32＋blob_crc u32；
  * record：`type u8 | key varint | len varint | value`（type 1=uint 2=sint
    3=bytes 4=bool）；**未知 type 靠 len 跳過**（向前兼容）；
  * encode（size/cap 檢查、u16 count 上限）、decode（magic／ver／len／CRC 檢查、
    callback、n_skipped 統計）；錯誤明示唔靜默。
- 加入 `sys/state` component SRCS（IDF build 成功，image 0xb2ef0，partition 剩 53%）。

**Host test（新增 `stateBlob_test`，run_all 21→22 支）**
- round-trip：uint 0/127/128/0xFFFFFFFF、sint -1/INT32_MAX/INT32_MIN、bool、
  bytes（含空 bytes）；
- 壞 magic／ver／CRC／payload_len／截斷／NULL；
- **未知 type 跳過**（改 type 0x7F、重算 CRC → skipped=1，其餘照收）；
- bool 非法值（2）→ INVALID_SIZE；encode cap 不足 → 0；size() 與實際一致。
- `bash tools/hosttest/run_all.sh` → **22/22 全部通過**。

**上板**（fw `bd70185-dirty`、app `40a4f819`、idf=v6.1.1 (WSL)）：OTA 成功、
`rst=3`、`up_s` 正常；codec 未接 runtime，行為同之前一樣（LED 正常）。
**未做**：JSON→NCSTATE 生成、開機 hit/miss、`state.ncst` 落 FAT（下一步 P2）。

### 7.277 2026-11-26（P2 第一步：開機 JSON→`state.ncst`＋hash hit/miss＋.bak，上板驗證）

用家：「繼續繼續；開機時由 JSON 生成 state.bin。之前唔係商量咗叫 .NCSTATE？
而家做法係咪連保護性預設都少咗（失敗退還）」→ 已改檔名 **`state.ncst`**、
保護層唔減（多一層 `.bak`），並完成 P2 第一步上板。

**新增**（firmware `components/sys/state/`）
- `nc_state_file.[ch]`：FAT 檔案層——讀／寫／**原子替換**（`.tmp` → 舊檔 `.bak` → rename）、
  來源哈希（`crc32("<basename>\0"+raw bytes)` 逐檔累加）、`peek`／`load`／`size`。
- `nc_state_boot.[ch]`：B02 之後呼叫 `nc_state_boot_sync()`：
  * 由已 parse 的 cfg 造 18 筆 record（I80／LED／sys）；
  * peek `state.ncst`：ver／CRC／src_hash 全中 → **hit**（log）；
  * 否則 miss（原因明示）→ atomic 重寫，舊檔保留 `.bak`；
  * L0／L1 完全不變：JSON 壞 → 照舊回出廠預設。
- main.c：`(void)nc_state_boot_sync(NULL);`（`nc_cfg_boot()` 之後）。
- 新 host test `stateFile_test`：hash 次序／缺檔、save→peek/load、`.bak`、
  壞 magic／截斷／缺檔、無 `.tmp` 殘留；run_all **23/23 全綠**。

**上板驗證**（fw `b455bd1-dirty`、app `2bc43408`、idf=v6.1.1 (WSL)）
- 首次開機生成 `/config/state.ncst` **124 B**（magic `"NCSTATE\0"`、ver=1、
  count=18 筆、payload 98 B、CRC 正確）；manifest scan **19 個檔**見到它。
- 寫入 19 B 垃圾 → reboot：自動重生 **124 B**（magic 正確）；舊檔變
  `state.ncst.bak`（19 B）→ last-known-good 實測有效。
- 保護層：L0 出廠（firmware const）→ L1 JSON（權威）→ L2 NCSTATE（快取）→
  L2b `.bak`；任何一層壞都唔會令值變零。
- **RAM**：`val[380]`(1,520 B)＋bitmap(48 B)＝**1,568 B internal**；PSRAM **0 B**；
  暫態 decode ~124 B。舊路徑（JSON→struct）常駐 3,552 B＋開機 cJSON 暫態 20–35 KB。
- **flash**：+124 B 邏輯、+4 KB FAT cluster（＋`.bak` 4 KB）；/data free 745 KB → 影響 ~1.4%。

**未做（P3）**：driver／config 真正改讀 state（省 2 KB internal＋免 cJSON）；
hit 時跳過 JSON parse；schema key 表＋`status cfg` 顯示 hit/miss。


### 7.278 2026-11-26（檔名定案：`state.ncst`；格式名 NCSTATE 不變）

用家：`.NCSTATE` → **`.ncst`、`state.ncst`**，更清晰 → 已改。

- firmware `nc_state_boot.h`：`NC_STATE_PATH "/data/config/state.ncst"`（`.bak` 自動跟）。
- host test 臨時檔名同步；文件全部 `state.NCSTATE` → `state.ncst`；
  並加註：「檔名 state.ncst（短、清楚）；格式名仍然 NCSTATE，magic 唔變」。
- host test **23/23** 全綠；IDF build 成功。
- 上板（fw `a144855-dirty`、app `6e72798d`）：
  * `/config/state.ncst` = **124 B**、magic `"NCSTATE\\0"`（同之前一樣格式）；
  * 舊 `/config/state.NCSTATE` 及其 `.bak` 已刪（GET 確認 404）；
  * manifest 已修正（清走舊檔的 stale entry），`/config/state.ncst` 可見。
- 命名：**格式 NCSTATE（magic）、檔案 `state.ncst`、備份 `state.ncst.bak`**。

### 7.279 2026-11-26（P3 第一步：RAM store＋hit 對拍＋self-heal；status 見到）

用家：「繼續繼續」→ P3：state 載入 RAM store，hit 一定要同 JSON parse 結果**對拍**，
唔一致就當 miss 重寫（防舊 cache 靜默生效），並喺 status 顯示。

**新增**
- `nc_state_store.[ch]`：固定陣列 store（`NC_STATE_ENT`×64、bytes≤16）——
  put/get/find、`state_store_cb`（blob decode 直接入 store）、`from_recs`、
  **`cmp` 對拍**（回唔一致筆數＋first key；store 多出的舊 key 唔算）。
  全部 internal RAM：64×~24 B ≈ **1.5 KB 上限**（實際 18 筆 ≈ 430 B）。
- `nc_state_boot.c`：hit 時 load blob → store → `cmp`：
  * 全中 → hit，log「同 cfg 完全一致」；
  * 有唔同 → 當 miss，明示 `first key`、重寫（self-heal）。
- `status cfg`：新增 `"state":{"hit","cmp_ok","rebuilt","src","n","bytes","mism","first"}`。
- 新 host test `stateStore_test`（set/get/覆蓋/對拍/bytes 太長/store 滿/NULL），
  run_all **24/24 全綠**。

**上板驗證**（fw `87b13a0-dirty`、app `1c481edc`、idf=v6.1.1 WSL）
- 正常開機：`status cfg` → `state:{"hit":1,"cmp_ok":1,"rebuilt":0,"src":1910502425,
  "n":18,"bytes":124,"mism":0,"first":0}` → **18/18 完全一致**。
- **self-heal 測試**：下載 124 B state.ncst，將 `0x0C01`（LED enable）反轉並**重算
  正確 CRC**（格式合法、內容錯）→ PUT → reboot：
  * `state:{"hit":0,"cmp_ok":0,"rebuilt":1,"n":18,"bytes":124,"mism":1,"first":3073}`
    （first=0x0C01，即係改咗嗰個 key）→ 檔案自動重生，同原本 good 檔**逐 byte 一樣**；
  * 再開機 → 回 `hit:1, cmp_ok:1`。
- 證明：舊 cache 唔會靜默生效；壞檔／內容唔一致都會自動修復並大聲報。

**下一步（P3 剩餘）**：drivers／config 真正改讀 store（hit 時跳過 JSON parse）；
schema key table（path↔id）由 ncportgen 生成；`status` 加 store 命中率。

### 7.280 2026-11-26（P3 第二步：driver 真正由 state store 讀值）

用家：繼續 → 完成「driver 由 state 讀值」第一條真實消費者（render_task 的 LED），
同時統一 key id header＋read API。

**新增**
- `nc_state_keys.h`：key id **唯一 source of truth**（sys／I80／LED），boot 同 driver 共用。
- `nc_state_read.[ch]`：`nc_state_read_u32／i32／bool／str` —— 只回「store 真係有嘅值」，
  冇／型別唔啱回 false（呼叫端保留自己預設），**唔靜默轉型、唔截斷**。
- `nc_state_boot_store()`：把 RAM store 開放給其他 module（未 sync 回 NULL）。
- **render_task `led_cfg()`**：先照舊選 cfg（devices→defaults），再用 state store
  覆寫 LED 的 10 個 key（enable/backend/bus/lanes/px/fmt/clk/bitcells/t0h/t1h）；
  有覆寫就 log「燈鏈由 state.ncst（P3）決定：N 個 key」。
  → **driver 真係讀 state**，而唔係再讀 cfg struct。
- stateStore_test 加 read API 測試（有值／冇 key／型別唔啱／cap 唔夠／store 清空）。

**驗證**（fw `0827045-dirty`、app `08bce418`、idf=v6.1.1 WSL；host 24/24）
- OTA 後開機：`status cfg` → `state:{"hit":1,"cmp_ok":1,"n":18,"bytes":124,...}`；
- render 由 store 取到 LED 全部 key（10 個），LED 正常（user 可見）；
- 若 store 冇某 key（sparse）→ 自動保留 cfg 值，行為不變（安全 fallback）。

**下一步**：schema path↔id 生成（ncportgen）→ 擴展到 hardware 其他 unit →
最終 hit 時跳過 JSON parse（需要 schema 覆蓋 tasks/resources 後才做）。

### 7.281 2026-11-26（key schema 生成器＋SPI 擴充；run_all 驗 header 同步）

用家：可以自己驗證的就繼續 → 做 schema path↔id 生成器＋擴充 SPI／status store 數。

**新增**
- `schema/state-keys.json`：key **唯一 source of truth**（id／name／type／path／desc），
  現時 25 個：sys 3、I80 5、SPI 7、LED 10。
- `tools/gen_state_keys.py`：
  * 生成 `firmware/components/sys/state/include/nc_state_keys.h`（唔好手改）；
  * `--check` 驗 header 同 schema 同步；**`run_all.sh` 一開始就跑**，唔同步直接失敗；
  * 驗重複 id／name、未知 type、id 超出 u16。
- `nc_state_boot.c`：加 SPI records（enable／baud／phase／polarity／sck／mosi／miso）；
  SPI `enable=0` 時 cfg 的 `n_spi=0` → **唔會寫入**（sparse 語義：唔用就 0 byte）。
- `status cfg` 的 `state` 加 `"store":N`（RAM store 實際筆數）。

**驗證**（fw `708c6cb-dirty`、app `8dee95c5`、idf=v6.1.1 WSL；host 24/24）
- run_all 開頭 `state keys OK（25 個 key、schema v1）`；
- OTA 後開機：`state:{"hit":1,"cmp_ok":1,"n":18,"bytes":124,"store":18}`，
  `state.ncst` 仍 124 B —— Matrix 的 SPI `enable=0`，所以 SPI 7 個 key 唔會寫入
  （sparse 正確：schema 有 25 個 key ≠ 實際要存 25 筆）；
- reboot 後仍然 hit=1（冇無謂重寫）。

### 7.282 2026-11-26（生成期激活表編入 firmware；`status cfg` 見到 act）

用家：「你可以自己驗證的就直接繼續」→ 完成 2026-11-26 定案的「激活在生成期決定」：
ncportgen 生成的 activation 表**直接編成 `nc_port.c` 的 const 表**，firmware 讀它；
`preset_activation.json` 只係人睇的鏡像（同源、同 `src_hash`）。

**改動**
- `tools/ncportgen.py`：新增 `gen_activation_c()`——由同一份 activation 產生
  `nc_port_act_t s_act[]`（unit／level／enabled）＋`nc_port_activation()`、
  `nc_port_activation_src_hash()`；寫入 `nc_port.c`／`nc_port.h`。
- `main.c` `status cfg`：新增 `"act":{"src","n","en","units"}`（生成期決定、唔使開機猜）。
- 文件：state-activation.md 更新為「表由 ncportgen 編入 nc_port.c」。

**驗證**（fw `65fde01-dirty`、app `a7f02868`、idf=v6.1.1 WSL；host 24/24）
- `status cfg` → `"act":{"src":2718329389,"n":22,"en":4,"units":"usb,i2c,i80,led"}`
- 同 build 目錄的 `ncport_gen/preset_activation.json` 對數：
  `src_hash` 相同（2718329389；**build 有 project sdkconfig** 所以同手動跑
  ncportgen（0x014323ff）唔同——正常，兩者輸入唔同）；
  enabled units 一樣：`usb,i2c,i80,led`。
- 同時 `state` 仍 hit=1（n=18、bytes=124）→ activation 表同 state 機制並存無衝突。

### 7.283 2026-11-26（config hash 比對：FAT 同 build-time 預置一致性；status act.fat/match）

用家：可以自己驗證的就繼續 → 加「FAT JSON 同 build-time 預置 hash 比對」，
一眼睇到 activation 表係唔係對應目前 config（生成期 vs 現場改動）。

**改動**
- `ncportgen`：預置 JSON 文字先產生（同一份 bytes 寫檔＋計 hash）；
  新增 `nc_port_config_hash()`（crc32("hardware.json\\0"+bytes) →
  crc32("driver.json\\0"+bytes)，同 state 檔案層用同一條規則）。
- `main.c`：B02 之後 `cfg_fat_hash_sync()` 用同一 hashing 讀 FAT 的
  hardware.json／driver.json；唔同就 **大聲 warn**（activation 表係舊 build，
  改 enable 要 rebuild；其他值改完 reboot 生效）。
- `status cfg` 的 `act` 加 `"fat":<hash>,"match":0/1`。

**驗證**（fw `e29ebbf-dirty`、app `edceb8aa`、idf=v6.1.1 WSL；host 24/24）
- 未對齊時：`act.match=0`（fat≠build hash）→ 證實**發現到** FAT 係舊 preset；
- 將 FAT 的 hardware.json（5,763 B）／driver.json（2,703 B）換成 build-time
  preset 後 reboot：`act.match=1`（fat=2960301093）；
- 之後 `state` 因 config 改變 miss→重建（正常）；再 reboot：hit=1。
- 即係「FAT 最高權威」同「activation 生成期決定」兩件事都睇得到、唔會靜靜打架。

### 7.284 2026-11-26（開機分段量度：cfg 30.1 ms、state hit 8.2 ms、miss 寫檔 762 ms）

用家：可以自己驗證的就繼續 → 先量成本再決定「hit 時 skip JSON parse」。

**做法**：B02 包 `esp_timer_get_time()` 量 `nc_cfg_boot()`／`nc_state_boot_sync()`；
`status cfg` 加 `"t":{"cfg_us","state_us"}`。同時把 src_hash 改成
**parse 時順便計**（表驅動 CRC；檔名 `<layer>.json`，同 ncportgen 一致），
state sync 唔再重讀 13 KB JSON。

**實測**（Matrix、fw `5110f1a-dirty`、app `158f17f3`、idf=v6.1.1 WSL；3 次開機穩定）

| 階段 | 優化前 | 現在 |
|---|---:|---:|
| `cfg_us`（5 JSON parse＋型別化＋hash） | 29.1 ms | **30.1 ms**（+1 ms hash） |
| `state_us`（hit） | 24.4 ms | **8.2 ms**（−16.2 ms） |
| `state_us`（miss 寫檔） | — | **762 ms**（一次性；WL FAT） |

- 修正檔名後 `act.match=1`（FAT 同 build-time 預置一致）。
- 結論：skip JSON parse 最多省 ~30 ms，但要做齊 schema＋setter，風險高；
  **miss 寫檔 762 ms** 更值得先處理（延後到 boot 後寫；斷電只會下次再 miss）。


### 7.285 2026-11-26（省 WL 寫盤：hash 變但值一樣 → 唔重寫 state.ncst）

量到 miss 寫檔要 **762 ms**（WL FAT 寫 124 B＋commit），但好多「miss」只係
config 改咗同 state 無關嘅內容（comment／tasks／links…），值其實一樣。
→ 改為：**無論 hash 對唔對，都先載入舊 blob 對拍**；
- hash 對 + 值全中 → 真 hit；
- hash 唔對但**值一樣** → 保留舊檔、**唔寫盤**（status: hit=0, cmp_ok=1, rebuilt=0，
  `why="config hash 改咗但 state 值一樣"`）；
- 值有唔同／舊檔壞 → 才寫（唯一必要的一次性成本）。

**驗證**（fw `4efe9f8-dirty`、app `c804df10`、idf=v6.1.1 WSL；host 24/24）
- 原本：`t={"cfg_us":30415,"state_us":8265}`、state hit=1；
- `/config/system.json` append newline（hash 變、state 值不變）→ reboot：
  `t={"cfg_us":30126,"state_us":8283}`、`state:{"hit":0,"cmp_ok":1,"rebuilt":0,
  "src":4038124483,"n":18,"bytes":124}`；
  **state.ncst sha256 前後完全相同** → 真係冇寫盤（唔係 762 ms）；
- 還原 system.json → reboot：hit=1（正常）。

### 7.286 2026-11-26（統一狀態系統：階段總結文件）

用家：「先停低，將目前成果寫成總結／文件。」→ 已寫成
[`docs/03_notes/state-system.md`](docs/03_notes/state-system.md)，內容：

- 資料流（JSON→cfg→state.ncst→RAM store→driver）、四層保護＋`.bak`；
- NCSTATE 格式（26 B header、自描述 record、sparse、src_hash）；
- 已實作模組清單（codec／file／boot／store／read／schema 生成器／cfg hash／
  render 讀 state／activation const 表／status 欄位）；
- 激活（生成期決定）＋`status act` 語義（src/n/en/units/fat/match）；
- 量測：cfg_us 30.1 ms、state hit 8.2 ms、值有變寫檔 762 ms、值一樣 8.3 ms；
- 記憶體：state.ncst 124 B、RAM store ~430 B、**PSRAM 0**；
- 操作／驗證方法、測試 24/24、未做／已知限制（skip JSON parse、762 ms 寫檔、
  schema 覆蓋 links/tasks/resources 等）、主要 commits；
- 名詞對照（NCSTATE／NCLAYOUT；NCB2/NCC2/PXA2 已取消／暫緩）。

狀態：P2 完成（開機生成＋hit/miss＋self-heal＋值一樣唔寫）；
P3 進行中（RAM store＋driver 讀 state 已完成第一條；cfg 真正被取代仍未做）。

### 7.287 2026-11-26（schema registry：加／減能力只改一個地方；讀寫都經同一個 API）

用家：「我想要更系統化地有一個位置獲取讀寫 schema，讓更新添加減少能力更有系統。」
→ 把「key 名單」由散落的 C 常數變成 **schema registry**：一份 JSON 宣告，生成 runtime 表，
   boot／driver／工具全部經同一組查表＋驗證＋讀寫 API。

**改動**
- `schema/state-keys.json` v2：加 `units[]`（能力群組）＋每個 key 的 `unit`／`min`／`max`／
  `enum values[]`／`str max_len`；生成器驗「key 的 unit nibble == unit id」、範圍、enum 連續。
- `tools/gen_state_keys.py` 生成三份（`--check` 驗三份同步，`run_all.sh` 開頭跑）：
  `nc_state_keys.h`（id＋`NC_UNIT_*`）、`nc_state_schema_data.h`（型別／counts／CRC）、
  `nc_state_schema_data.c`（表：id／unit／type／min／max／enum／path）。
- 新增 `nc_state_schema.[ch]`：`nc_state_key()`／`nc_state_key_name()`／`nc_state_unit()`、
  `nc_state_key_in_range()`、`nc_state_schema_check()`（boot 同 set 共用同一條規則）。
- 新增 `nc_state_api.[ch]`（取代 `nc_state_read.[ch]`）：`nc_state_get_u32/i32/bool/str`
  （型別由 schema 決定）、`nc_state_set_u32/i32/bool/str`（驗型別＋範圍，失敗回
  `unknown_key`／`wrong_type`／`out_of_range`／`not_ready`／`no_space`）、`dirty` 計唔同 key。
- `nc_state_boot.c`：由 cfg 造完 records 後逐筆對 schema（`bad` 計數＋逐筆 log），
  防「code 加咗 key、schema 未加」的靜默 drift；同時開放可寫 store 給 `set`。
- `main.c` `status cfg` 加 `"schema":{"ver","crc","keys","units","bad","dirty"}`。
- 新增 host test `stateSchema_test`（查表／型別／範圍／enum／check／讀寫／dirty）；
  `stateFile_test` 在 macOS 要 `-D_DARWIN_C_SOURCE` 才有 `mkdtemp`（host 側修正）。

**驗證**（fw `6a5358a-dirty`、app `93c055d9`、idf=v6.1.1 macOS；host **25/25**）
- `status cfg` → `"schema":{"ver":2,"crc":4062868727,"keys":25,"units":4,"bad":0,"dirty":0}`；
- `state` 仍然 `hit=1, cmp_ok=1, rebuilt=0, n=18, bytes=124`（值冇變 → 冇重寫）；
- `t={"cfg_us":30354,"state_us":8297}`；`act.match=1`、四條 pixel 任務 `level=4 running=1`；
- reboot 後再查：`state hit=1`、schema 不變（持久性 OK）。

**過程中撞到的坑（重要，已寫入 AGENTS 排查表）**
- 第一次建置（冇 `--fresh`）重用咗 11/25 的舊 build dir `sdkconfig`：
  `CONFIG_ESP_MAIN_TASK_STACK_SIZE` 仍然係 **3,072**（11/26 `61293b7` 才改成 8,192），
  而正常開機實測 main stack 高水位 **4,980 B** → main task 爆棧 → panic 重開 loop，
  **USB 完全唔 enumerate、LED 全黑**（OTA 本身成功）。
- 用 `--fresh` 重建後即正常；`--fresh` 前後的 image 只差 32 B，所以「size 差唔多」唔代表
  config 一樣 —— 改過 `sdkconfig.defaults` 一律 `--fresh`，唔好靠增量 build。

**未做**：`set` 只改 RAM（reboot 仍以 JSON 為權威）；schema 覆蓋 links／routes／tasks／
resources 後才可以「hit 時 skip JSON parse」；`status schema` 逐 key 列表（工具用）未做。

### 7.288 2026-11-26（config 行為圖＋「可以設定什麼」一頁＋中央示範設定 S3×2）

用家：「畫圖或概念圖像我們的緩衝一樣描述現在的 config 行為，還有什麼 schema 可以設定什麼？
怎樣設定？順便建立一個中央的示範設定，暫時只有 S3 所以 S3 通用的有 PSRAM 和沒有 PSRAM 兩個版本。」

**做咗**
- 兩張生成圖（`tools/config_diagram.py`，數字／key 由程式讀，改 code 重跑即可）：
  * `docs/00_pm/config-layers.svg`：三來源（L0 硬體事實／build 預置／FAT live）→ B02
    型別化 → cfg struct → 4 個消費者 → `state.ncst`＋RAM store＋`nc_state_api` →
    底部「三種改法」（FAT／build／runtime set）＋權威鏈。
  * `docs/00_pm/schema-registry.svg`：`schema/state-keys.json` → 生成器 → 三份 C 檔 →
    查表／API；中間四個 unit 的 key 與範圍（直接由 schema 讀）＋讀寫語義／失敗碼；
    底部三種設定路徑＋未入 schema 清單。
  * PNG 版：`docs/assets/config-layers.png`、`docs/assets/schema-registry.png`。
- 新指南 `docs/02_guides/config-schema.md`：
  * §1 schema 覆蓋的 25 個 key（**由 `gen_state_keys.py --doc` 生成**，`--check` 驗同步；
    run_all 會檢查，所以唔會同 schema 漂移）；
  * §2 未入 schema 但可設的欄位（links／routes／tasks／resources／network／hardware 其餘段）；
  * §3 三種設定路徑（FAT live／build 預置＋Kconfig／runtime API）同生效時機；
  * §4 驗證清單（`status cfg` 的 state／act／schema 欄位）。
- 中央示範設定 `ports/presets/`（唔綁板、唔參與 make.py 掃描）：
  * `s3-generic-psram/`：2 lane × 256 px，環／packed 放 PSRAM；
  * `s3-generic-nopsram/`：1 lane × 64 px，全部 internal（**未上板**：手頭冇冇-PSRAM S3 板）；
  * 每個有 `sdkconfig.defaults`＋6 個 `data/config/*.json`＋README；頂層 README 有用法、
    差異表、驗證步驟、登記表。
- `tools/preset_check.py`：JSON 結構／version、schema 範圍（含 enum 寫名／index 兩種）、
  四層四任務（level=4、affinity 剛好一個 1）、兩版差異；`run_all.sh` 開頭跑。
- 文件：`docs/README.md`、`README.md`、`AGENTS.md` §3／§9／§17 加指針。

**驗證**
- `python3 tools/gen_state_keys.py --check` → schema／三份生成檔／doc 表同步（v2、25 key、4 unit、crc `0xf22a74f7`）。
- `python3 tools/preset_check.py` → `preset_check OK：2 個 preset、25 個 schema key 對過範圍`；
  兩版差異只有 4 個值（I80 data、num_pixels、LED.lanes、LED.px）。
- `bash tools/hosttest/run_all.sh` → **25/25**（開頭兩個靜態 check 都過）。
- 圖用 headless Chrome 出 PNG 目視檢查（兩張都冇截斷／重疊）。

**未做**：兩份 preset 都未逐項上板（psram 版可套落現有 Matrix 驗，但會蓋走現有 project 設定）；
`status schema` 逐 key 列表；schema 覆蓋 links／routes／tasks／resources。

### 7.289 2026-11-27（macOS 開發環境：IDF v6.0.3 → v6.1.1）

**為什麼**：`tools/testenv/policy.json` 要求 `v6.1.1`（compare=exact），而 macOS 一直
停在 v6.0.3（Windows `.idf`／WSL 早已是 v6.1.1）→ 同一份 code 兩個 image，數字唔可以互通。

**做了什麼**（`~/esp/esp-idf`）：

1. `git fetch --tags` → `git checkout v6.1.1`
2. **`git submodule update --init --recursive`**（關鍵；見下面陷阱）
3. `./install.sh esp32s3 esp32p4 esp32c3`（v6.1.x 的 Python venv 同工具鏈，esptool 5.7.0）

**陷阱（新，值得記）**：`git checkout` tag **唔會**更新 submodule 指標（`lib_esp32`／
`nimble`／`openthread`…共 11 個）→ `idf.py --version` 會報 **`v6.1.1-dirty`**，
而且 lib 版本同 tag 對唔上。跑完 `submodule update` 之後變回乾淨 `v6.1.1`。

**驗證**（macOS、`idf=v6.1.1`）：

- `idf.py --version` → `ESP-IDF v6.1.1`（無 `-dirty`）
- `python3 make.py doctor` → ✔（v6.1.1／esptool 5.7.0／pyserial 3.5／板 `/dev/cu.usbmodem1401`）；
  提示 3 個舊 build dir 的 sdkconfig 比 defaults 舊 → 要 `--fresh`
- `python3 tools/tenv.py brief` → `IDF：v6.1.1`，政策警告消失；`tenv verify` ✔
- `bash tools/hosttest/run_all.sh` → **25/25**
- **實測版本差**（同一份 code、同一 project、`--fresh`）：
  `ESP32-S3-SuperMini-LED-Textkit` **702.6 KB（6.0.3）→ 729.0 KB（6.1.1）＝ +27,008 B**，
  建置 54 s。歷史上的 Matrix +9,584 B／P4-ETH +24,688 B 仍然係 6.0.3→6.1.1 的參考值，
  但唔同 image 唔可以互相比。

**未做**：板上的 firmware 仍然係 **6.0.3 建的**（fw `30895f2`、app `85694f7c`）——
環境升級唔等於要即刻重燒；下次有 functional 改動時順手用 6.1.1 的 image 推上去即可
（預期行為一樣，但 `fw` 會變、size +27 KB）。→ **2026-11-27 已補，見 §7.290。**

---

### 7.290 2026-11-27（板上 firmware 推齊 6.1.1；macOS 側 OTA 只有 6.4 KB/s 的原因查清）

**為什麼**：§7.289 只升了環境，板上仍然係 6.0.3 建的 image（`fw 30895f2`／`app 85694f7c`）——
同一個 repo 兩顆 image 就係鐵律 12 講的情況。順手把 2026-11-25 起掛住的
「macOS OTA 只得 6.4–6.8 KB/s，待查」查清。

**做了什麼**（`idf=v6.1.1 (macOS)`、`ESP32-S3-SuperMini-LED-Textkit`、板 `/dev/cu.usbmodem1401`）：

1. 重建（**唔使 `--fresh`**：build dir 已經係 6.1.1）→ `PROJECT_VER=787baa5`，
   729.0 KB（`0xb63f0`＝746,480 B），比 00:39 那顆 **+0 B**——docs-only commit 唔會改 firmware。
2. 驗 image descriptor（唔靠工具自己印）：`version=787baa5`、`idf_ver=v6.1.1`、
   `sha256=6bff3bbcd1461c753932b69e50c3cdc5d1024c597230cb3a38140d250912da14`。
3. OTA：`BEGIN` 2.9 s（抹 729 KB）→ `WRITE` 108.8 s → `END` 驗證通過 → `APPLY`，`rst=3`。

**上板驗證**：

| 項目 | 值 |
|---|---|
| `status sys` | `fw=787baa5`、`app=94d81499`（舊 `85694f7c`）、`idf=v6.1.1`、`rst=3`、`heap=194,371` |
| `status tasks` | `render`／`pixel_encode_task`／`pixel_paint_task`／`pixel_effect_task` 四條 `level=4`、`started=1`、loop `running=1`；`nc4`／`net`／`hw_gpio` 照舊 |
| `status mem` | `nc4.reply0`／`usb.rx`／`i80.prd`／`mock.prd` 全部 `fill=0`，冇 OOM |
| 版本三方一致 | image descriptor `787baa5` ＝ OTA 印的 `version` ＝ `status fw` ✔ |

**新發現：macOS 側 OTA 慢唔係 OTA 的問題，係這條 VCP 的吞吐**

這塊板 `board.json` 的 `console = usb-serial-jtag`，NC4 的 `usb0` 亦走
**USB-Serial-JTAG**（`nc_cfg_chip.c`：esp32s3 `.usb_link="usb_jtag0"`、`NC_LINK_USBJTAG`），
唔係 TinyUSB CDC。macOS 上這條 VCP 實測 **~6.4 KB/s ＝ 64 B／10 ms**（同 payload 成正比）：

| payload | frame | `write()` | 收到回覆為止 |
|---:|---:|---:|---:|
| 64 B | 79 B | 0.1 ms | 13.4 ms |
| 1 KB | 1,039 B | 0.9 ms | 173.7 ms |
| 2 KB | 2,063 B | 0.2 ms | 333.9 ms |
| 4 KB | 4,111 B | 309.8 ms | 653.8 ms |

→ 4 KB 一個 chunk 要 ~640 ms；746,480 B ÷ 4 KB ＝ 182 chunk × 0.6 s ≈ 109 s，
同實測 108.8 s 對得上。

**判別實驗（兩個都做齊）**：

- `--window 4`（4 個 WRITE 在途、pipelining）：**113.0 s @ 6.5 KB/s**——冇改善
  → **唔係往返延遲，係每 byte 吞吐**。
- 細幀往返（`status sys` ×10，同一個 process 內）：median **12.9 ms**，所以 ping-pong 本身唔慢。

**結論**：macOS 側 OTA 就是 **~110 s／顆**（三次量測 110.6／103.3／108.8 s，三顆唔同 firmware
都一樣），唔關 hub／線材／firmware 事，係 macOS 對這條 USB-Serial-JTAG VCP 的排程
（64 B／10 ms）；**Windows 同一塊板、同一條線 168–173 KB/s**。要快就 Windows 側推，
或者改用 TCP transport。**`--window` 對這個瓶頸冇用，唔好再加 chunk。**

**未做**：macOS 為何係 64 B／10 ms（`bInterval`／`AppleUSBSerial` latency timer）未查到底；
要驗證可以將人格由 `NC_LINK_USBJTAG` 換成 TinyUSB CDC 做 A/B，但會動 USB 人格（影響
console／MSC），留返另一次。

---

### 7.291 2026-11-27（key id 改 u32；cache 失效改用「值」；熱路徑綁定位址；硬件覆蓋率對照）

**為什麼**：三件事一起做，因為都係同一個設計的前置：

1. PIN 有 48 支（P4 55）——4-bit index（0..15）根本放唔落，而且 P4／C3 的 I2S／I80
   數量同 S3 唔同，唔想再綁死。
2. `src_hash` 用「JSON 檔案 bytes」算 → 改一句 `_comment` 就清掉所有回寫值（而且
   `hit` 會永遠 0，因為 hash 一改語義就永遠對唔上）。
3. 用家要求「真正需要快速讀寫的可以直接攞位址，唔使每次查 key」。

**做了什麼**：

| 改動 | 檔案 | 內容 |
|---|---|---|
| key id u16→u32 | `schema/state-keys.json`＋`tools/gen_state_keys.py` | `domain(8)｜unit(8)｜index(8)｜field(8)`；25 個 key 重編（`0x00000002`…`0x000C000A`）；生成器驗 `id≠0`＋unit byte 對齊 |
| 型別放寬 | `nc_state_blob.h`／`store.h`／`schema*`／`api*`／`boot*` | `rec.key`／`ent.key`／`keydef.id`／所有 API 參數 → u32；blob decode 的 `(uint16_t)key` 截斷移除 |
| 值 hash | `nc_state_blob.c`＋`nc_state_boot.c` | 新增 `nc_state_blob_rec_crc()`；`src_hash` 改由「值集」算，唔再係 JSON bytes |
| hit 語義 | `nc_state_boot.c` | 判定只看值（`cache_ok && diff==0` → hit）；`src_hash` 降級為診斷／版本戳 |
| 熱路徑 | `nc_state_api.c/h` | `nc_state_bind_u32/i32()`：回傳 store 內值的 stable 位址 |
| 覆蓋率 | 新增 [`hw-coverage.md`](../03_notes/hw-coverage.md) | 三顆晶片真實資源 vs 380-key 大表；缺口＋成本 |

**驗證（host，25/25 全綠）**：

- `stateBlob_test` 加 `[9] rec_crc`（同值同 CRC、改值／改字串要變）
- `stateStore_test` 加 `[7] bind`（位址 stable、set 之後同一個 pointer 見到新值、
  型別唔對／未知 key／`out=NULL` 回 false）
- `stateSchema_test` 改驗 `(id>>16)&0xFF == unit`、未知 id 用 `0xFFFFFFFF`

**驗證（上板、`idf=v6.1.1`／`/dev/cu.usbmodem1401`／SuperMini-LED-Textkit）**：

| 階段 | 結果 | 意義 |
|---|---|---|
| S0 image（u32 id） | `rebuilt=1`、`mism=2`、`first=0x000C0001`（LED_ENABLE）、`bytes 48→50` | 舊 blob（u16 id）**自動重建**，冇靜默沿用；+1 B/key 同預估一致 |
| S1 image boot A | `hit=1`、`cmp_ok=1`、`src=769474519`、`bytes=50` | 值一樣 → hit（就算 blob 的 hash 係舊語義） |
| S1 image boot B | `hit=1`、`src` 一樣 | 重開機 hit 穩定；`schema crc=0x3A650CAA`、`bad=0` |
| 開機時間 | `cfg_us=24.3–24.5 ms`、`state_us=8.4–8.7 ms` | 同改動前一樣（state 仍然要讀檔對拍） |
| image size | 746,480 → 746,624（S0，+144 B）→ 747,264（S1，+640 B） | u32 key＋新函式；分區剩 52% |

**硬件覆蓋率（新發現，詳細見 hw-coverage.md）**：

- 大表（380 key）有 **4 個 unit 的通道上限寫錯**：`hw.i80` 2→**1**、`hw.i2s` 1→**2/3/1**、
  `hw.uart` 3→3/**6**/2、`hw.i2c` 2→2/**3**/1；`hw.pin` 48 只啱 S3（S3 45／P4 55／C3 22）。
- **真 bug 級**：`ports/project/S3/*/hardware.json` 有 `"ETH": {"driver": "rmii"}`，
  但 **S3 冇內建 MAC**（只有 P4 有）——enable 咗會 build／開機失敗。現時 `enable=0` 所以未爆。
- 大表**缺 9 類資源**：RMT／PCNT／MCPWM／ADC／TWAI／PARLIO／LCD(RGB)／touch／camera，
  合計 **+185 key**（380→565）；worst-case blob ≈ 5.1 KB（FAT 冇問題）。
- store 只載已啟動 unit（典型 30–60 key），但現時上限 64 筆**冇餘裕** → 建議四步內提到 96–128。

**未做**：activation 由 build-time 搬 boot-time（S4a/S4b，含 `not_active` 錯誤碼）；
commit 路徑（STATUS_SET 的 persist 位＋reboot 前 flush）；大表補齊 9 類；
`nc_state_apply_to_cfg()`（overrides 要在 B05 之前套入 cfg，否則 pin／freq 類 override 靜默失效）。

---

### 7.292 2026-11-27（狀態系統三合一圖：緩存前後、啟動次序、路線圖；帶 SMIL 動畫）

**為什麼**：§7.291 的三件事（u32 id／值集 CRC／activation 過濾）都是「隨時間變化」的
——緩存由 18 KB 降到 1.7 KB、開機次序有先後、路線圖有已完成／下一步。靜態圖只能講結果，
所以呢張圖加 SMIL 動畫（bar 生長、光點沿開機路徑、S2 呼吸）。

**產物**：

| 檔案 | 內容 |
|---|---|
| [`state-flow.svg`](state-flow.svg) | 1680×900，三格：① 緩存佔用（未過濾 vs 只載已啟動）② 開機次序（B02→state→**S2 apply_to_cfg**→B05→B08）＋activation 閘／miss 分支 ③ 路線圖 S0–S6＋四個不變量 pill |
| [`../assets/state-flow-2026-11-27.png`](../assets/state-flow-2026-11-27.png) | 上面那張的靜態截圖（動畫看不見時用） |
| [`tools/state_diagram.py`](../../tools/state_diagram.py) | 生成器；數字由 schema／§7.291 量測帶入，改完重跑就同步 |

**圖上帶出的三個數字**（同 §7.291 一致）：

- store：565 key × 32 B = **18,080 B**（上限 2,048 B → 第 65 筆之後靜默截斷）；
  activation 過濾後典型 **52 key = 1,664 B**（上限的 81%，餘 12 筆）。
- blob：現在 **50 B**；典型 480 B；worst 5,120 B。
- 開機：cfg parse **24.4 ms**、state merge **8.5 ms**（hit）。

**驗證**：SVG 用 `ElementTree` 驗 well-formed；真正渲染用瀏覽器開 `file://` 截圖
（1680×900，見 PNG），三格文字冇重疊、rail 唔壓 box 內文。

**未做**：圖上的 S2（apply_to_cfg）仍然是「未做」——畫圖唔等於做完，實作在下一步。

---

### 7.293 2026-11-27（state 只存數值：entry 32→12 B、字串退場、`s_store` 2,052→772 B）

**為什麼**：§7.292 的圖寫 70 筆 × 32 B，用家問「32 B 邊來的？為什麼要存字串？」
查完：`nc_state_ent_t` 每一筆都預留 `bytes[16]`（給字串），而且 `u`／`i` 各自 4 B
（同一筆只會用一個）。但 **firmware 早就已經有 enum**（`nc_px_format_t`＋
`nc_px_format_parse()`／`name()`），而 schema 本身就有 `enum` 型別——
字串只是 JSON 給人寫的輸入格式，不應該入 state。

**做法**：

| 改動 | 內容 |
|---|---|
| schema | `NC_KEY_LED_FMT`：`str` → `enum`（`ws2812／ws2812w／ws2815／ws2801／apa102`，＝`nc_px_format_t` 的 index） |
| store | `nc_state_ent_t` 32 → **12 B**：`key 4 + type 1 + pad 3 + union{u,i} 4`；`bytes[16]` 移除 |
| store 語義 | 收到 `NC_STATE_T_BYTES` → **明示 false**（state 只存數值；唔截斷） |
| schema API | 新增 `nc_state_enum_id(def, "ws2812")` → 0..4（名→index） |
| boot | `driver.json` 的 `"format": "ws2812"` 用 `enum_id()` 轉 index 才入 record；唔認得就 log 兼跳過 |
| render | `nc_state_get_u32(LED_FMT)` 取 index → `nc_state_enum_name()` 取名寫回 `fmt[]` |
| api | `nc_state_get_str()`／`set_str()` 退場（冇人再用） |

**驗證（host 25/25）**：

- `stateSchema_test`：`LED_FMT` 是 enum（`n_enum=5`）、`enum_id("apa102")==4`、
  `enum_id("nope")==-1`、`in_range(4)` 過／`in_range(5)` 拒、`str_ok()` 對 enum 回 false
- `stateStore_test`：`BYTES` 明示拒絕、enum 讀寫、`bind` 型別唔對改用 sint key 驗

**驗證（build＋上板，`idf=v6.1.1`／SuperMini-LED-Textkit）**：

| 項目 | 之前 | 之後 |
|---|---:|---:|
| `sizeof(nc_state_ent_t)` | 32 B | **12 B** |
| `s_store`（`nm` 量到） | `0x804`＝2,052 B | **`0x304`＝772 B（−1,280 B internal RAM）** |
| `s_recs`（開機暫存） | 768 B | 768 B（不變，blob 相容） |
| 字典表（flash） | `0x384`＝900 B | 900 B（不變，仍在 `.flash.rodata`） |
| image | 747,264 B | 747,296 B（+32 B） |

上板：`status sys` `fw=ee16d71-dirty`／`app=54774e80`／`rst=3`；
`status cfg` → `state{hit:1, n:5, bytes:50}`、`schema{keys:25, crc:0x74B03B1D, bad:0}`。
（LED_FMT 唔在這塊板的 records 內，所以 blob 值不變 → 正確地 hit。）

**容量結論**：Matrix 典型啟動 **70 筆**（sys 12＋PIN 6×3＋I80 22＋LED 10＋UART 6＋PWM 2），
70 × 12 = **840 B**；但現時上限 64 筆（772 B）仍然唔夠 → **S4 要一齊提到 96 筆＝1,156 B**。

**未做**：store 64→96（S4）；如果真的需要用戶自訂字串（SSID／裝置名），另設小字串池，
唔好再回到「每筆預留 16 B」。

---

### 7.294 2026-11-27（把「只用一次的 768 B」搬去 PSRAM；store 上限 64→96；state 佔 SRAM 2,820→1,160 B）

**為什麼**：用家要求「字典表可以放 PSRAM，不要浪費寶貴的 SRAM，容量亦要鬆動一點」。

**先講事實（ELF 量到）**：

| 東西 | 大小 | 位置 | 佔 SRAM |
|---|---:|---|---:|
| 字典表 `nc_state_schema_keys`＋字串 | 900 B（565 key 約 12 KB） | `.flash.rodata`（0x3c0a31e8） | **0 B**（flash XIP，唔使搬） |
| 值 store `s_store` | 772 B → **1,156 B** | `.dram0.bss` | 1,156 B（熱路徑） |
| 開機暫存 `s_recs`（32 筆 record） | **768 B → 4 B** | `.dram0.bss` → **PSRAM** | 4 B（pointer） |

真正浪費的不是表，是 `s_recs`：只在 B02 sync 用一次，之後永久閒置。

**做法**：

- `nc_state_boot.c`：`s_recs` 改成 `heap_caps_malloc(MALLOC_CAP_SPIRAM)`（開機一次）；
  冇 PSRAM 的板（C3）用 `#if CONFIG_SPIRAM` compile-time 回 internal 靜態陣列；
  PSRAM 分配失敗 → **明示 log＋跳過 state sync**（cfg／JSON 仍然權威，唔會靜默）。
- `NC_STATE_STORE_MAX` **64 → 96**：Matrix 典型 70 筆，64 會截斷。

**量測（`nm`＋上板）**：

| 項目 | 之前 | 之後 |
|---|---:|---:|
| `s_store` | `0x304`＝772 B | **`0x484`＝1,156 B**（96 筆） |
| `s_recs` | `0x300`＝768 B | **`0x4`＝4 B**（768 B 在 PSRAM） |
| **state 佔 SRAM 合計** | **2,820 B** | **1,160 B（−1,660 B，−59%）** |
| 字典表 | 900 B flash | 900 B flash（不變） |
| image | 747,296 B | 747,440 B（+144 B） |
| 上板 `h_ps` | 2,067,388 | **2,066,628（−760 B ≈ 768 B PSRAM 被用）** |
| 上板 state | hit=1、n=5、bytes=50 | 一樣（hit=1、n=5、bad=0、t=24.2/8.7 ms） |

**結論**：唔需要把字典表搬去 PSRAM（它已經 0 RAM）；要搬的是「只用一次的暫存」。
SRAM 由 2,820 → 1,160 B，同時容量由 64 → 96 筆（更寬鬆）。

**未做**：如果將來有「runtime 可改的表」（例如動態 device 清單），才用
`EXT_RAM_BSS_ATTR`（要開 `CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY`）或 PSRAM heap；
現時字典是 const，放 flash 最省。

---

### 7.295 2026-11-27（字典覆蓋剩餘配置：links／routes／tasks／wifi；新增 class＝value／struct）

**為什麼**：硬件（380 key）之外，剩下四層完全冇入字典——`system.json` 的
links／routes、`network.json` 的 wifi、`tasks.json` 的任務。用家要求逐層收進來。

**先分類（關鍵決定）**：

| 類 | 是什麼 | 處理 |
|---|---|---|
| **value** | 開機由 cfg 造 record 入 store、可回寫、熱路徑會讀 | 入 store（現 26 個） |
| **struct** | 由 cfg **直接消費一次**（net_lines／router／task manager 開機讀完就唔再用） | **只登記入字典**，唔入 store（現 135 個） |

理由：把 struct 類塞入 store 只會抄一份、仲要多 135×12＝1,620 B SRAM，冇任何好處。

**新增 unit／key（25 → 161 key、4 → 8 unit）**：

| unit | key 數 | 內容 | class |
|---|---:|---|---|
| `net`（1） | 3 | wifi enable／timeout_s／mode（ssid／pw／ip／credentials 留 JSON） | struct |
| `link`（2） | 64 | 8 條 × 8 欄：enable／kind／index／msc／port／iface／service／mem | struct |
| `route`（3） | 8 | 8 條 × decode 目標 bitmask（bit0=decode0；0=只轉發） | struct |
| `task`（4） | 60 | 20 條 × level／affinity／prio | struct |
| `sys`（0） | **+1** | `cID`（u16，0＝由 MAC 推導；JSON 的 "F5F9" → 0xF5F9） | **value** |

生成器加 `class`：`nc_state_keydef_t.cls`（`NC_STATE_CLS_VALUE／STRUCT`）、
`NC_STATE_KEY_VALUE`／`NC_STATE_KEY_STRUCT`；`gen_state_keys.py --doc` 的一覽表加 class 欄。

**量測（`idf=v6.1.1`／SuperMini）**：

| 項目 | 之前 | 之後 |
|---|---:|---:|
| schema key／unit | 25／4 | **161／8** |
| 字典表（`.flash.rodata`，`nm`） | 0x384＝900 B | **0x16A4＝5,796 B**（仍 **0 SRAM**） |
| value／struct | — | **26／135** |
| `s_store`／`s_recs` | 1,156／4 B | 一樣（struct 唔入 store） |
| image | 747,440 B | 760,560 B（+13,120 B，主要係字典字串） |

**兼容修正**：`tools/preset_check.py` 對數值 key 收到空字串（`"cID": ""` = 由 MAC 推導）
本來報錯，改成「空字串＝未設定，跳過」。

**未做**：net／link／route／task 的 record 產生（要等 S2 `apply_to_cfg()` 之後才有意義——
現時 net_lines／router／task manager 都係直接讀 cfg，唔讀 state）。

---

### 7.296 2026-11-27（S2–S6 一次過：apply_to_cfg／回寫／activation／大表 9 類／覆蓋率工具）

**S2 `nc_state_apply_to_cfg()`**：B02 之後、**B05 之前**把 store 的 value 蓋回 cfg
（sys 3＋cID、I80 5、SPI 7、LED 10）；render_task 手寫讀 key 的 50 行**已刪**，
統一由 cfg 拿 merge 後的值。cfg 新增 `nc_cfg_system_mut()/hardware_mut()/devices_mut()`
（明文只准開機階段用）。

**S3 回寫（語義＋實作都修正過）**：`nc_state_persist()`／`nc_state_persist_path()`；
`STATUS_SET` 支援 `{"state":{"key","value","persist":1}}`。**三個實測踩到的坑**：

1. **同名覆蓋**：原本叫 `nc_state_commit()`，但 `nc_state.c` 有個 NVS 世代的同名函式
   → linker 揀舊那個，寫入回 OK 但 blob 冇變（set 25 → 重啟 20）。改名 `nc_state_persist()`。
2. **爆棧**：`recs[96]×24 B = 2,304 B` 放 stack，而 `STATUS_SET` 喺 decode 任務（3,072 B）
   執行 → `rst=4` panic。改 heap；**再往下一層**：FAT 寫入路徑（VFS／FatFS）本身都超
   3 KB stack，所以最終設計係 **decode 只排隊、main 喺 reboot 前落盤**。
3. **判定條件**：原本用「cfg 同 blob 值唔一致」做重建條件 → 回寫值一 reboot 就冇。
   改成 hash 對得上 ＝ state（override）贏；hash 唔同 ＝ JSON 贏。

| 情況 | 判定 |
|---|---|
| blob `src_hash` ＝ cfg 值集 hash | **state（override）贏**：保留 blob 值，只 prune 停用 unit 的舊記錄 |
| 唔同（config 改過） | **JSON 贏**：重建，回寫值清掉（可預期） |
| 冇檔／壞檔 | 重建 |

reboot 指令：`dirty>0 || persist_pending` 時先落盤再 restart。

**S4 activation（開機由 cfg 決定）**：`nc_state_active_units()` mask；
sys／net 永遠啟動；I80／SPI 要 `enable`；LED 要 `devices.present && led_decl && led.enable`。
未啟動 unit 唔造 record、`set` 回 **`not_active`**。上板實測：LED px → `not_active`；
`inactive=22`（LED 10＋I80 5＋SPI 7）。

**S5 大表 9 類**：新增 unit rmt(32)／pcnt(12)／adc(60)／twai(15)／mcpwm(12)／
parlio(6)／lcd(12)／touch(28)／cam(8)＝**185 key**（class=struct，未有 driver 消費）。
schema：**161 → 346 key、8 → 17 unit**（2026-11-27 同日把 `task` 移出字典 → **286 key／16 unit**，
見 §7.297）。

**S6 覆蓋率工具**：新增 `tools/schema_coverage.py`
（`--config` 逐 key resolve、`--write docs/03_notes/schema-coverage.md`、
`--template` 由 schema 生成全部 key 的模板 JSON）；
模板寫入 `ports/presets/_schema-template/data/`（`_` 開頭＝參考模板，`preset_check` 跳過）。
Matrix 實測：**hit 52/346、type 0**（其餘 missing 係未用到的 hardware 類）；
`preset_check` 由 2 個 preset 驗到 **346 個 schema key**。

**上板（SuperMini，`idf=v6.1.1`）**：

| 項目 | 結果 |
|---|---|
| 開機 | `state{hit:1,n:4,store:6→4,apply:4,inactive:22}`；`sys{frame_ms:20,px:64,cid:"52E4"}` |
| set frame_ms=25 + persist | `ok；已排隊，reboot 前落盤` |
| **reboot 後** | `fm=25`、`sys.frame_ms=25`、`hit=1`、**`cmp_ok=0`**（state 贏）、`rst=3` |
| set LED px（未啟動） | `not_active`（S4） |
| 還原 20 → 排隊 → reboot | `fm=20`、`cmp_ok=1`（同 cfg 一致） |

---

### 7.297 2026-11-27（把 `task` 移出字典：任務／效果係熱插拔，字典一定失效）

**用家指正**：任務管理器會隨時熱插拔（`.nct`），字典一靜態化就失效；應該「拿管理器提供的
ID 去問它叫什麼」。效果器同理（`.nce`，目前幾條固定曲線，更適合掃描後再給 key）。

**做了什麼**：

- `schema/state-keys.json` **移除 `task` unit（60 key）** → **346 → 286 key、17 → 16 unit**；
  image **−5,264 B**（字典字串為主）。
- 新增**動態 key**機制（`nc_state_name_hash()` FNV-1a、`nc_state_key_is_dyn()`、
  `nc_state_dyn_set_s32()/get_s32()`）：`key = 0xF0<<24 ｜ hash24(name)`。
  名係跨開機穩定的身份，插模組／改次序都唔會令舊值對錯人。
- `nc_state_store_prune()` 保留 0xF0 域（否則開機 prune 會掃走任務值）。
- 設計與落地清單：[`state-dynamic-keys.md`](03_notes/state-dynamic-keys.md)。

**為什麼唔用 index**：插一個任務 → index 位移 → 舊值對錯任務（比冇值更危險）。
**未做**：任務管理器／效果管理器實際用 name-hash 讀寫（要同 `nc_task_list_json()`、
`.nce` 掃描對齊）、碰撞自查 log、孤兒值清理。

---

### 7.298 2026-11-27（靜態／動態緩衝分開報；plan 已經係「量度後申請」）

**用家要求**：把「固定預留一大塊靜態」同「按掃描量度動態申請」分開。

**查清現況**：緩衝其實已經有兩層——

| 類 | 內容 | 大小由誰定 | 實測（SuperMini） |
|---|---|---|---|
| 靜態 `.bss`／`.data` | 核心結構、固定表、小陣列 | C 宣告（開機前定死） | bss ≈104 KB、data ≈39 KB（linker symbol 量） |
| 動態 plan carve | per-link rx、模組 arena、pixel ring、reply frame | 服務 `nc_plan_declare()` 用 cfg／掃描值宣告 → 每 class 一次 carve | `decl=4`、`int=5,280 B`、`psram=2,615 B` |

所以「動態」不是新功能，而是一直在 plan 裡；之前文件寫「開機一次要齊」令人誤會成
「一定要預留最大量」。

**今次改動**：`status mem` 加 `static:{bss,data,total}`（用 linker symbol `_bss_start/_bss_end/
_data_start/_data_end` 實量，唔係估算），令「靜態 vs 動態」可以一眼對數。

**分界規則**（寫入 `docs/03_notes/buffers.md` §12）：細＋永遠要＋唔跟設定 → 靜態；
大＋跟 cfg／掃描 → plan 宣告；熱插拔數量（任務／效果）→ heap／plan ＋ 動態 key。

**未做**：模組 arena 仍然用固定上限；效果數量要掃完 `.nce` 才知——下一步把 plan 的
宣告時機推遲到掃描之後，bytes 由實測數量算。

---

### 7.299 2026-11-27（模組 arena 由掃描量決定：512 KB → 32 KB 起）

**延續 §7.298**：最後兩塊「固定上限」的第一塊——`ncm.arena` 以前無條件宣告
`NC_MOD_ARENA_MAX = 512 KB`。

**改法**：B06 掃描 `.nce`／`.nct` 時順便累加檔案大小（`nc_mod_scan_t.bytes`）；
`nc_mod_arena_bytes(scan) = clamp(檔案合計 + 模組數×1 KB, 32 KB, 512 KB)`，32 B 對齊。
`task_ncm_declare()` 用這個值宣告，boot log 印「掃到 N 個、檔案 B B → 宣告 A B」。

**量測**：tests 映像、SuperMini（裝置冇任何模組）→ `ncm.arena = 32,768 B`
（原本 524,288 B，**省 480 KB PSRAM**）。host `mod_test` 加四條斷言：空 → MIN、
NULL → MIN、2 個 5,000 B → 合計＋2 KB 且 32 對齊、超大 → MAX。

**未做**：效果層自己的 px×lane 緩衝已經跟 cfg；`.nce` 載入後的效果值流仍然共用 arena，
下一步才把它也納入 plan（等效果管理器掃描落地，見 `state-dynamic-keys.md`）。

---

### 7.300 2026-11-27（緩衝地圖：邊啲寫死、邊啲掃描；四個調查發現）

**圖**：[`buffer-map.svg`](buffer-map.svg)／PNG `docs/assets/buffer-map-2026-11-27.png`
（`python3 tools/buffer_diagram.py`；三塊：兩層對照／開機時序／逐項清單）。

**實測（SuperMini、release、`status mem`＋`nm`）**：

| 類 | 量 | 來源 |
|---|---:|---|
| 靜態 `.bss`＋`.data` | **143,559 B**（bss 104,272／data 39,287） | 編譯期（RTOS／lwIP／Wi-Fi／驅動骨架） |
| 動態 plan | **7,895 B**（reply0 2,615 psram；usb.rx 4,128＋i80.prd 576＋mock.prd 576 int） | cfg／核數／px×lane |
| 額外 nc_buf | ~~4,128 B（`usb0.rx`）~~ → **0**（§7.301 查清：同一塊記憶體重複登記） | — |
| flash 字典 | **12,404 B** | `.flash.rodata`，0 SRAM |

靜態佔 92.3%、動態 7.7%——所以「預留一大塊」的印象主要來自 RTOS 骨架，唔關業務緩衝事。

**四個發現**：

1. **`usb.rx` 同 `usb0.rx`**：§7.301 查清係**同一塊記憶體**（USJ parser 用 link 名再包一次），
   只係重複登記、帳目多算 4,128 B；已加 `nc_buf_find_region()` 去重，**冇 4 KB 浪費**。
2. **`mock.prd` 576 B 在 release 仍然建立**：測試後端唔應該出現在 production；可條件編譯省 576 B。
3. **`ncm.arena` 已經係掃描量**（0 模組 32,768 B，原 512 KB）——§7.299 生效。
4. **`nc4.reply0` 2,615 B 係按 decoder 數宣告**：單核只 1 條（雙核才 2 條），已經係彈性做法。

**結論**：真正「寫死」只有 RTOS／網絡骨架 143.6 KB；業務緩衝（12 KB）全部可以由 cfg／掃描
決定，而且 plan 的 bytes 喺 declare 之前就係實數，冇「先要一大塊再算」的步驟。

---

### 7.301 2026-11-27（追查 usb.rx／usb0.rx：同一塊記憶體重複登記，已修）

**用家要求**：確認 `usb.rx` 同 `usb0.rx` 係唔係真係兩份（佢懷疑只係「兩條模組用同一條線」的登記問題，
亦可能係為 P4 多介面做準備）。

**追蹤結果（源碼＋上板）**：

```
task_nc4_declare()：plan "usb.rx"（slot = region, n=1, STREAM）
   → task manager: nc_buf_at("usb.rx", plan 指標)        ← 第 1 個 wrapper
   → USJ bus: nc4_parser_create_in(s_nc4_rx_region, ...)
        → nc_buf_at("<link>.rx" = "usb0.rx", 同一個 region) ← 第 2 個 wrapper（同一指標）
```

- **唔係兩份記憶體**：兩個 wrapper 指向同一個 `region`；`nc_buf` 帳目因此重複計 4,128 B。
- OTG（CDC）路徑傳 `rx_buf`（既有 wrapper）→ `create_buf` 沿用 "usb.rx"，所以 **OTG 冇** 重複登記；
  只有 USJ（`create_in`）會出現。
- 亦唔係「P4 多介面預留」：`rx_region` 係每條 link 一個，P4 多介面會有多條 link（各自獨立），
  唔會共用一個 region；今次純粹係同一 region 兩個名。

**修正**：新增 `nc_buf_find_region(region, bytes)`；`nc4_parser_create_in()` 先找既有 wrapper，
找到就重用，搵唔到才 `nc_buf_at()`。

**上板實測（SuperMini、release）**：

| 項目 | 之前 | 之後 |
|---|---:|---:|
| `nc_buf` 條數 | 5 | **4** |
| `nc_buf` 合計 | 12,023 B | **7,895 B**（＝ plan bytes 完全對上） |
| plan | int 5,280＋psram 2,615 | 不變 |
| state | hit=1／n=4／apply=4 | 不變 |

所以「動態」真實總量係 **7,895 B**（5.2%），唔係 12,023 B。圖 [`buffer-map.svg`](buffer-map.svg) 已更新。

---

### 7.302 2026-11-27（arena 再收：冇模組 = 完全唔宣告，0 B）

**用家疑問**：32,768 B 好似有點多，係 PSRAM 邊度？——答：係 **PSRAM**（`ncm.arena` 宣告
`NC_PLAN_CLS_BULK` → `NC_PLAN_PSRAM`，`status mem` 標 `psram`），唔關內部 SRAM 事。

**再收一步**：arena 係「載入模組的地方」，一個模組都冇就冇必要存在。

- `nc_mod_arena_bytes()`：`scan->count == 0` → **0**（唔再 MIN 32 KB）。
- `task_ncm_declare()`：arena 0 → 唔宣告（log：`ncm arena：0 個模組 → 唔宣告（省 32 KB PSRAM）`）。
- `task_ncm_start()`：冇資源 → log 明示「冇模組 → 唔啟動」＋回 `ESP_ERR_NOT_FOUND`
  （唔會行 loop；加 `.nce`／`.nct` 重開機就有）。

**上板（tests 映像、SuperMini）**：plan 由 5 項變 **4 項**（`nc4.reply0`／`usb.rx`／
`i80.prd`／`mock.prd`）、psram 由 35,383 → **2,615 B**；`rst=3`。release 映像本來就冇編 ncm。

---

### 7.303 2026-11-27（緩衝位置＋干擾調查：為統計量測定規矩）

**用家要求**：調查緩衝位置，並找出「統計量測時會互相影響」的路徑。

**圖**：[`buffer-locations.svg`](buffer-locations.svg)（`tools/buffer_locations.py`）。
**文件**：[`buffer-interference.md`](03_notes/buffer-interference.md)。

**位置（實測）**：

| 記憶體 | 內容 |
|---|---|
| Internal SRAM | `static` 143,559 B、`usb.rx` 4,128、環（`i80.prd` 576／`mock.prd` 576）、stack |
| DMA internal | I80／SPI 後端槽（S3 唔可以 DMA 讀 PSRAM） |
| PSRAM | `nc4.reply0` 2,615／decoder、`ncm.arena`（有模組 32 KB 起）、`s_recs` 768 |
| Flash XIP | schema 12,404 B、程式、資產 |

**六條干擾路徑**：PSRAM 帶寬（reply ↔ 大環）、internal 爭用（parser／stack ↔ Wi-Fi）、
DMA 池、flash cache（只影響開機）、鎖（FILE／MSC 拖 RTT）、量測自身（0xF061／0xF081）。

**規矩**：每次量測記 where（S／D／P）＋同場模組；同一時間只量一個子系統；
PSRAM 類要標明有冇同時跑 pixel producer；RTT 要扣量測自身；用 min／median。

**未量**（下一步）：RTT 開／關 pixel producer、FPS 開／關 Wi-Fi、`reply0` 搬 internal 的 A/B。

---

### 7.304 2026-11-27（真機驗證：6.1.1 OTA、NCSTATE 預算、所有支援硬件開齊 26 筆）

**用家要求**：做真機測試，並且要用 **IDF 6.1.1**。

**環境**（`idf=v6.1.1 (macOS)`；板 = Waveshare ESP32-S3-Zero、
port `/dev/cu.usbmodem50787D188F501`、cid 36688）：

- build：`IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-Zero --project ESP32-S3-Zero-Show --fresh`
  → **759.7 KB**（`0xbdeb0`，分區剩 51%），`PROJECT_VER=1d75fea-dirty`。
- OTA：`tools/ota.py` 推 777,904 B → BEGIN 3.2 s、WRITE **5.2 s＝145.9 KB/s**（macOS；
  同 §7.290 的 6.4 KB/s 唔一致，今次 USB 埠／hub／主機狀態未查——先記錄事實）。
- 上板後 `status sys`：`fw=1d75fea-dirty`、`app=263862e7`、**`idf=v6.1.1`**、`rst=3`。
- `fs_format=1` + reboot 重新 seed 新預置（舊 FAT 的 hardware.json 仍是舊 firmware 種的
  `I80.enable=0`，會令 I80 unit 唔啟動）。

**實測（`status cfg`）**：

| 情境 | state.n | state.bytes | store／apply | inactive | 備註 |
|---|---:|---:|---:|---:|---|
| 預設 project（I80＋LED＋cID） | **19** | **140 B** | 19／19 | 7（SPI） | 第 2 次開機 `hit=1`、`cmp_ok=1` |
| 所有支援硬件開齊（硬體 SPI enable 1） | **26** | **184 B** | 26／26 | **0** | 第 2 次開機 `hit=1`、bytes 不變 |
| 還原預設 | 19 | 140 B | 19／19 | 7 | `hit=1` |

- 兩者同 [`state-storage-budget.md`](../03_notes/state-storage-budget.md) 的公式計算**完全一致**
  （該文已加「實機量測」段；`tools/state_budget.py` 有同一組數字）。
- 開機時間：`cfg_us≈30 ms`；`state_us` hit **9.5 ms**；miss／重建 **0.40–0.47 s**
  （140–184 B 寫 FAT＋commit；比 Matrix 舊 124 B／762 ms 快，同板／WL 狀態有關）。
- `status mem`（release、Zero）：static `.bss 104,208＋.data 39,223＝143,431 B`；
  plan 3 項 7,703 B（int 5,088＋psram 2,615）；四條 pixel 任務 `level=4 running=1`。
- `schema.bad=0`；`act.match=1`、`act.en={usb,i80,led}`。

**工具新增**：`tools/nc4_file.py put <local> <remote>`／`delete <remote>`（NC4 FILE 0x2001–0x2003／0x2009）
——真機測試時用嚟上傳「SPI 開」的 hardware.json，唔使 rebuild 或 MSC。

**未量**：`reply0` 搬 internal 的 RTT A/B、多 bus／多 lane 的 value key 擴充（現時 schema 每個
unit 只有 index 0 的 value key；未來多 bus 要加 key）。

**狀態**：板已回到預設 project 配置（19 筆／140 B、hit=1）；`/config/hardware.json.bak`
留住測試用的 SPI 版（無害，可用 FILE_CONFIRM／重新上傳清掉）。

---

### 7.305 2026-11-28（A/B 實測：舊 JSON 模式 vs 現在 NCSTATE 模式，差幾多 RAM／flash）

**用家要求**：對比原本舊 JSON 模式同現在模式的緩衝區（記憶體）使用差幾多。

**方法**（同板、同 IDF、同 project、各建一次）：
- 舊 = `bd70185`（NCSTATE 之前，config JSON → cfg structs）；新 = HEAD `1d75fea-dirty`。
- Zero（S3）、`ESP32-S3-Zero-Show`、IDF **v6.1.1**；`git worktree` 建舊樹、同一個 `make.py`。
- 量 ELF section（`.dram0.bss`／`.data`／`.flash.text`／`.flash.rodata`）＋ app `.bin`。

| 項目 | 舊（JSON → cfg） | 現在（＋NCSTATE） | 差 |
|---|---:|---:|---:|
| app image（flash） | 735,264 B | 777,904 B | **+42,640 B** |
| `.dram0.bss`（SRAM） | 101,568 B | 104,208 B | **+2,640 B** |
| `.dram0.data`（SRAM） | 39,223 B | 39,223 B | +0 B |
| 靜態 SRAM 合計 | 140,791 B | 143,431 B | **+2,640 B** |
| flash `.text` | 475,480 B | 485,708 B | +10,228 B |
| flash `.rodata` | 161,052 B | 193,468 B | **+32,416 B** |

**+2,640 B SRAM 逐符號**（`nm -S` diff）：`s_store` 1,156、`s_dirty_keys` 384、
`s_crc_tbl` 1,024（config hash 表驅動 CRC）、`s_result` 40＋pointer／counter ≈80。
**+42,640 B flash**：state 層 code ≈+10 KB、schema 字典／字串 ≈+32 KB。

**其他層**：
- FAT：config JSON **11,872 B 仍然存在**（最高權威），另加 `state.ncst` **140 B**
  （全開 26 筆 184 B）＋`.bak` 同 size → **+約 320 B**；冇取代 JSON。
- 開機 cJSON 暫態：兩邊一樣（**hit 仍然要 parse JSON**，~20–35 KB heap）；
- PSRAM：新加 `s_recs` 768 B（開機一次；SRAM 只剩 4 B pointer）；
- 開機時間：新加 `state_us` **8.5–9.5 ms（hit）**；重建 miss **0.40–0.47 s**（Zero 實測）；
- 好處（不是省位）：runtime set／persist、override 語義、schema 驗證、self-heal。

**結論**：現階段 NCSTATE **未省 RAM／flash**，而係「cfg 之上多一層 cache＋API」：
+2,640 B SRAM、+42,640 B flash、+~320 B FAT、+768 B PSRAM、+~9 ms 開機，
換嚟 runtime 設定與一致性。要真正省位就要做未完成的兩步：
① hit 時跳過 JSON parse（省 20–35 KB 暫態＋~24–30 ms）；
② cfg structs 由 store 取代（省 3,552 B 常駐 SRAM）。flash 字典（29,735 B）唔會消失。

**更正一個舊數字**：§7.300／§7.303 寫「flash 字典 12,404 B」係**漏咗 key 名／path 字串**；
`nc_state_schema_data.c.obj` 實際 **29,735 B**（keys 陣列 10,296＋units 192＋enum pointer 1,916＋
字串 18,071）。`tools/buffer_diagram.py`／`buffer_locations.py` 及相關 note 已更正；
完整表：[`state-storage-budget.md`](../03_notes/state-storage-budget.md) §3.5。

---

### 7.306 2026-11-28（狀態管理器「前後對比」真機實測：JSON 值 vs state 值、persist 前後）

**用家要求**：對比狀態管理器儲存下來的設定「前後」——即 JSON config（來源）vs NCSTATE blob（存下來的值），
以及 runtime 改值 persist 前後。

**新工具**：
- `tools/state_dump.py`：下載／解碼 `state.ncst`，逐 record 對 schema 印出 key／unit／type／state 值
  vs JSON config 值，標 `同 JSON／OVERRIDE／衍生`，並列出未入 blob 的 value key。
- `tools/nc4_file.py get <remote> <local>`：用 FILE_READ（0x2007）由裝置下載檔案（之前只有 query／put）。

**情境 A：原狀（第二次開機，hit）**

`python3 tools/state_dump.py --port <PORT>` →

```text
NCSTATE  state.ncst 140 B
ver=1 count=19 src_hash=0x27e73e6b payload=114 blob_crc=0x27e73e6b crc=OK

 key     name                    unit   state          JSON          狀態
     2  SYS_FRAME_MS            sys       20            20          同 JSON
     3  SYS_NUM_PIXELS          sys       64            64          同 JSON
     4  SYS_LOG_DEBUG           sys        0             0          同 JSON
     1  SYS_CID                 sys    36688       36688（"8F50"）  同 JSON
458753  I80_COUNT               i80        8             8（data[]）  衍生
458754  I80_WR                  i80        2             2          同 JSON
…（I80 DC／CS／FREQ、LED 10 個 key 全部同 JSON）
有入 blob：19 筆；冇入：7 筆（SPI_ENABLE／BAUD／PHASE／POL／SCK／MOSI／MISO）
大小：state.ncst 140 B（header 26＋records 114） vs config JSON 11,875 B（6 檔）
```

**情境 B：`STATUS_SET {"state":{"key":2,"value":25,"persist":1}}` → reboot**

| 項目 | 前 | 後 |
|---|---|---|
| state 的 `frame_ms` | 20（同 JSON） | **25（OVERRIDE）** |
| JSON `system.json` sha256 | `abedab65…716` | **一樣**（冇改 JSON） |
| blob size／count | 140 B／19 | **140 B／19**（25 同 20 都係 1 byte varint） |
| blob `src_hash` | `0x27e73e6b` | **一樣**（cfg 值集冇變） |
| blob `blob_crc` | `0x27e73e6b` | `0xe8e13648`（payload 有變） |
| `status cfg` | `fm=20`、`cmp_ok=1` | **`fm=25`、`hit=1`、`cmp_ok=0`、`mism=1`、`first=2`** |
| 大小 | 140 B | 140 B |

- 語義：`src_hash` 同（JSON 冇改）→ state 贏，override 生效；`cmp_ok=0`／`mism=1` 係預期。
- reboot 時 log 見 `state commit：ESP_OK（dirty=1）`（reboot 前落盤）。

**情境 C：還原 `value=20,persist=1` → reboot**

- state `frame_ms` 返 20（同 JSON）、`cmp_ok=1`、`mism=0`、`hit=1`；
- blob **140 B、crc `0x27e73e6b` 同情境 A 完全一樣**（round-trip 證實數值一致）。

**結論**：NCSTATE 存嘅就係「26 個 value key 之中，實際 active 嘅 19 筆」；`struct` 260 個 key
（links／routes／wifi／未實作硬件）**0 B**。JSON 係來源（最高權威）；state 只係 override／快取，
所以「前後對比」會見到：JSON 不變、state 值變、size 通常唔變（varint），src_hash 唔變、blob_crc 變。

---

### 7.307 2026-11-28（遮罩機制前後：究竟省咗幾多 SRAM？逐件拆開）

**用家問法**：「我應該係節省了大量 SRAM，係講加咗遮罩機制同加之前。」

先定義：呢個設計嘅「遮罩」其實係三件嘢，各自貢獻唔同：

| 機制 | 加之前 | 加之後 | SRAM 影響 |
|---|---|---|---|
| **class 遮罩**（value 26／struct 260） | 如果全部 286 key 都入 store：**3,432 B**（286 格，遠超 96 格上限） | 只留 26 個 value key；store 固定 **1,156 B**（96 格）；實際用 **228 B**（19 筆） | 容量 **−2,276 B**；實際載入 **−3,204 B** |
| **activation mask**（S4） | 未啟動 unit 都會造 record | 未啟動 unit 唔造 record（Zero：SPI 7 個 key 唔入 blob） | **固定 array 唔變**；只省 record／blob（約 −42 B） |
| **entry 瘦身 32→12 B**（S5） | `s_store` 64×32＝**2,052 B** | 64×12＝**772 B** | **−1,280 B** |
| **s_recs 搬 PSRAM** | 768 B 喺 SRAM | 4 B pointer；768 B 喺 PSRAM | SRAM **−764 B** |

**實測歷史（status §7.293／§7.294）**：
state 佔 SRAM **2,820 B → 1,160 B（−1,660 B）**＝ entry 瘦身 −1,280 ＋ s_recs 搬走 −764 ＋
store 64→96 格 +384。之後 S3 回寫再加 `s_dirty_keys` 384＋`s_crc_tbl` 1,024，所以同「完全冇 state」比
最終係 **+2,640 B**（§7.305）。

**「遮罩前後」對照（同一個 schema）**：

| 設計 | store 需要 | 實際用 | blob |
|---|---:|---:|---:|
| 舊計劃：565 key×32 B 全入 | 18,080 B | — | — |
| 冇 class 遮罩：286 key 全當 value（12 B） | 3,432 B | — | ~1,981 B |
| **現在**：class 遮罩＋activation；96 格固定 | **1,156 B** | 228 B（19 筆）／312 B（全開 26 筆） | **140 B／184 B** |

**結論**：
- 同「全 key 儲存」比，**確實省好多**：store 容量 −2,276 B（相對舊 32 B 計劃 −16,924 B）、
  實際載入 −3.2 KB、blob −1.8 KB。
- 但 **activation mask 本身唔會縮細 `s_store`**（固定 96 格，寫幾多筆都佔 1,156 B）；
  真正令 SRAM 數字下降嘅係 **entry 瘦身＋s_recs 搬 PSRAM**。
- 對比「完全冇 state 嘅舊 JSON 模式」，現時仍然 **+2,640 B SRAM／+42,640 B flash**；
  大規模節省要等「hit 跳過 JSON parse＋cfg structs 由 store 取代」。
- 而且 260 個 `struct` key（links／routes／wifi／未實作硬件）完全 0 B store／0 B blob——
  呢個就係「class 遮罩」最直接嘅節省。

完整表格：[`state-storage-budget.md`](../03_notes/state-storage-budget.md) §1.5／§3.5；真機數 §7.306。

---

### 7.308 2026-11-28（用家要求落地：開機掃描筆數 → 動態配置 state store，減少靜態 standby）

**用家要求**（呼應 §7.298）：開機時先掃描有幾多數值，然後再動態申請，減少靜態使用／唔好留一堆 buffer standby。

**改動**（`nc_state_store`）：
- `nc_state_store_t` 由「固定 `e[96]`」改成 **pointer＋n＋cap**（靜態部分 **8 B**）。
- `nc_state_boot_sync()` 在 B02 掃完 records 後：
  - `need = max(cfg records, 舊 blob n_records) + NC_STATE_DYN_RESERVE（8）`
  - `cap = clamp(need, 4, NC_STATE_STORE_MAX=96)`；`heap_caps_malloc(MALLOC_CAP_INTERNAL)` 一次
  - `nc_state_store_bind()`；**開機一次配置、永不釋放、runtime 唔租**（鐵律不變）
  - 配置失敗 → 明示 log＋跳過 state sync（cfg／JSON 仍然權威）
- `status cfg.state` 新增 **`cap`** 欄位（睇實際配置幾多格）。
- Host tests 改為自己 `bind` buffer；**25/25 全綠**。

**Zero 上板實測（`idf=v6.1.1`；OTA 兩次）**：

| 項目 | 改動前（app 263862e7） | 改動後（app 5d5991c8） | 差 |
|---|---:|---:|---:|
| static `.bss` | 104,208 B | **103,056 B** | **−1,152 B** |
| static 合計 | 143,431 B | **142,279 B** | **−1,152 B** |
| store 靜態 | 1,156 B（固定 96 格） | **8 B**（pointer＋n＋cap） | −1,148 B |
| store 開機配置 | — | **cap=27 × 12＝324 B**（19 筆＋8 reserve） | heap +324 B |
| 淨內部 RAM | — | — | **約 +808 B 可用**（−1,152 static＋324 heap） |
| `status cfg.state` | n=19／bytes=140／store=19 | n=19／bytes=140／store=19／**cap=27** | 一樣；`hit=1`、`cmp_ok=1` |
| image | 777,904 B | 778,544 B | +640 B（code） |

- 例：全部支援硬件開齊 26 筆 → cap 34（26＋8）＝408 B，仍然遠低於固定 1,156 B。
- 開機 log（code 內）：`state store：掃到 27 筆 → 開機配置 27 格（324 B internal）`。

**未做（下一步可再壓）**：`s_dirty_keys` 384 B → bitmap 12 B（−372 B）；`s_crc_tbl` 1,024 B →
16-entry nibble 表 64 B（−960 B）或 const flash。兩項做完 state 常駐可再降 ~1.3 KB。

**注意**：未來任務／效果管理器接動態 key 之後，store cap 要由「掃描 .nct／.nce 的 key 數」
計（現時留 8 格 reserve）；唔可以 runtime 再 realloc（鐵律：一次配置、永不釋放）。

---

### 7.309 2026-11-28（兩個「監察用」硬件＋project pair：S3 Generic PSRAM／NoPSRAM）

**用家要求**：根據「中央示範 preset 要係最新、project 唔好只更新一部分」的要求，做兩份
**硬件＋項目** pair 用嚟監察最新情況。

**新增**（每 pair 都有完整 6 個 config 檔，可直接 build／OTA／status）：

| preset（runtime 真相） | hardware（build 事實） | project | pixel 幾何 |
|---|---|---|---|
| `ports/presets/s3-generic-psram/` | `S3/ESP32-S3-Generic-PSRAM` | `S3/ESP32-S3-Generic-PSRAM` | 2 lane × 256 px；環／packed 在 PSRAM |
| `ports/presets/s3-generic-nopsram/` | `S3/ESP32-S3-Generic-NoPSRAM` | `S3/ESP32-S3-Generic-NoPSRAM` | 1 lane × 64 px；環／packed 在 internal |

每個 hardware 有 `board.json／wiring.json／driver.json／sdkconfig.defaults／partitions.csv／README.md`；
project 有 `project.json／sdkconfig.defaults／data/config/*.json`。呢兩個係**通用示範板**，唔綁實體板；
腳位係 demo（GPIO14/15／GPIO14），真板要改 wiring。

**建置驗證（IDF v6.1.1）**：
- `ESP32-S3-Generic-PSRAM` → **752.4 KB**（0xbc180，分區剩 51%）
- `ESP32-S3-Generic-NoPSRAM` → **746.6 KB**（0xbaa40，分區剩 51%）
- `tools/board.py check`：**0 error**（新 pair 的 warn 只係 direct I80 冇 wr/dc＋project sdkconfig 覆寫提示，屬預期）

**防「project 更新唔全面」**：新增 `tools/sync_preset_pairs.py`
- `--check`：project 的 `system／network／tasks／resources` 要同 preset 一致；board／project 的 LED 幾何
  要同 preset `driver.json` 一致；project `hardware.json` 的 I80／USB 要對得上 preset。
- `--write`：由 preset 重寫 project 的 runtime 4 檔（hardware／driver 仍由 `sync_*_presets.py` 生成）。
- **`run_all.sh` 已加閘門**；現時 `preset_pair OK：2 對`、`sync_hardware／driver --check` 全部 OK、host 25/25。

**監察用法**：
```bash
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-Generic-PSRAM --project ESP32-S3-Generic-PSRAM --fresh
python3 tools/nc4.py --port <PORT> status cfg     # state.hit／schema.bad／act.match
python3 tools/nc4.py --port <PORT> status mem     # static／plan／PSRAM
python3 tools/nc4.py --port <PORT> status tasks
python3 tools/state_dump.py --port <PORT>         # 逐 key 對 JSON
```

**未做**：呢兩個 pair 未有實體板，所以只驗 build／靜態檢查，未上板；上板時要按實際模組改
`wiring.json` 的資料腳同 PSRAM 類型（octal 等）。

---

### 7.310 2026-11-28（LED_WS2812 系列正式落地：只重新定義設定，driver 不變）

**用家定案**：I80 16 線／WS2812 driver 一早支援；今次只係把「點定義」由舊 `LED` block
改成 `LED_WS2812` 系列（每 item = 一條線），**唔重寫 driver**。

**實作**：
1. `driver.json` 新段：
   ```json
   "LED_WS2812": { "enable": 1, "list": [
       { "bus": {"type":"i80","index":0}, "px":256, "order":"GRB", "d_stay":0 } ] }
   ```
   每 item 一條線；`bus.index` = 第幾條 data line；**冇 timing／format／backend／lanes**。
2. `tools/ncportgen.py`：`LED_WS2812` → 生成 legacy `nc_led_cfg_t`（backend=I80、bus=0、
   lanes=list 數、px=每線 px、fmt 由 order 決定、timing 0 = driver 預設）；舊 `LED` 段仍接受。
3. `nc_cfg_load.c` runtime parser：同一套規則（`apply_led_ws2812()`），填 legacy cfg 給 render；
   `LED_*` 系列加入 known device，唔再被當 unknown。
4. schema：`LED_CLK`／`LED_BIT_CELLS` 的 min 改 **0 = 由 driver 預設**（新設定唔再寫 timing；
   0 不會被 schema 當 bad）。schema crc 更新為 `0x8e9bdc45`。
5. 兩個中央示範 pair（PSRAM 2 線×256、NoPSRAM 1 線×64）＋ presets 已遷移到 `LED_WS2812`；
   `sync_*_presets`／`sync_preset_pairs --check` 全 OK。

**驗證**：
- Build：PSRAM pair **754.0 KB**、NoPSRAM **748.1 KB**（IDF 6.1.1）。
- Zero 真機：上傳新格式 `/config/driver.json`（1 線 × 64 px）→ reboot：
  `state.hit=1`、`n=19`、`bytes=137`、`schema.bad=0`、`act.units=usb,i80,led`；
  render／encode 任務照跑（四層四任務不變）。
- 之後已還原 Zero 原本 `driver.json`（舊 `LED` block），board 回 baseline。

**限制（下一輪）**：
- 同一 `LED_WS2812` 內所有線 px 必須相同（現時 I80 driver 一次 transaction 廣播同一幀）；
  要 per-line 不同 px／不同內容 → 先做 frame segment。
  → **2026-11-28 已由 §7.311 取代**：已支援每線不同 px／獨立內容（frame=Σ、DMA=max）。
- `LED_PWM`／`LED_PCA9685`／`LED_APA102` 只有 config 形狀，未讀、未接 backend。
- WS2812 真正協議仍在畫波層 `sw/pixel/nc_pixel_encode.c`；i80 driver 保持純驅動。

---

### 7.311 2026-11-28（LED_WS2812 每線獨立內容＋16×600 極限 benchmark）

**用家要求**：每條線內容要唔同；唔可以推翻之前的畫波測試。跑 16×600（16 條線各自
600 px 獨立內容）極限測試，把 encode 時間盡量壓低。

**實作**（保留舊 API／舊測試）：
- `LED_WS2812.list[]` 每 item 一條線；parser／`ncportgen` 記 `line_px[]`（可以不同）。
- canonical frame 長度 = **Σ px**（每線一段；offset 累加）；I80 DMA 時間 = **max px**。
- `nc_px_codec_pack_bus_seg()`：每條 lane 由 `frame + off[k]` 讀自己的 `px[k]`；
  短線完成後該 lane 出 0（reset，`active mask` 處理 T0H 高位）；完全冇 list 的線＝0。
- `nc_px_codec_pack_bus_seg_mask()`＋i80 DMA 槽**開機預填** `[active][mask][0]` pattern：
  每幀只寫中間 mask word（少 2/3 輸出寫入）。
- render 的 ring px = Σ；i80 backend 的 codec px／DMA units = max。
- 舊 `pack_bus()`（廣播）同舊 host 測試**完全冇改**；新增 segment 對拍測試。

**Host 驗證**：`pixel_test` 新增分段測試（3 線不同 px／內容，逐 tick 對拍獨立
`wave_frame` 參考；mask-only 再對拍 full 路徑）；**402 checks 全過**，run_all 仍全綠。

**真機快速驗證**：Zero 上傳 2 條線（px 64／32）新格式 config → reboot：
render／encode task running、無 crash、state 重建正常；之後已還原 baseline。

**16×600 benchmark（tests 映像、Zero、`0xF062`；payload `[lanes][px][frames][mode]`）**：

| 路徑 | 時間／幀 | 備註 |
|---|---:|---|
| 同內容 broadcast `pack_bus`（舊） | **6.45 ms** | 無 lane transpose；同 §7.220 的 6.36 ms 一致 |
| 每線獨立 segment（初版） | 19.44 ms | 逐 lane lane_px／full write |
| 每線獨立 segment（mask-only＋fast16） | **10.37 ms** | `us_seg`；fast16 一次砌 3 組 64-bit lane word |
| 16×300 獨立 | 4.36 ms | 8×600 4.97 ms → 約 **1.08 µs／px**，linear |
| 失敗實驗 | — | 32-bit payload load 冇幫助；O3／pragma unroll 反而 10.97 ms |

- 獨立內容 10.37 ms 仍在 50 FPS（20 ms）預算內；16 線並行線路時間約 18 ms（600 px），
  encode 同 DMA 可以重疊。
- 廣播 6.45 ms 同獨立 10.37 ms 的差＝16 lane transpose（廣播用 `all` mask，唔使逐 lane 排）；
  **舊測試結果仍然有效**，只係新增「每線不同內容」多付 transpose 成本。
- 量測用 `python3 tools/nc4.py --port <PORT> raw 0xF062 1058020a01`
  （16 lane、600 px、10 frames、mode=1）。

---

### 7.312 2026-11-28（16 IO × 16×16 功能測試 project；每線不同燈效）

**用家要求**：建立一個 16 IO 測試，每條 16×16，各自不同燈效；有幾個長時間運行；
簡單為主，只測「每線獨立內容」呢個功能。

**新增 pair**：
- `ports/hardware/S3/ESP32-S3-Generic-16IO`＋`ports/project/S3/ESP32-S3-Generic-16IO`
- 16 條 I80 直驅 lane（16-bit bus）：GPIO 1,2,4..17；每條 256 px（16×16）。
- `driver.json`：`LED_WS2812.list` 16 條、px 256、GRB；`system.num_pixels=4096`。
- pixel 四層：16 個 group（`0:256`…`3840:4096`）＋16 個 **不同 effect**（math_now／square_wave_now／keep，
  F／l_max／phi 各不相同）；4 個 `end_Time` = 8,192／16,384／32,768 幀（長時間），
  mode `led16test` `play_loop=-1`、`auto_play=true`。低亮度 l_max 64–384（避免 4096 顆全亮電流）。

**驗證**：
- `tools/show_upload.py --check --src ports/project/S3/ESP32-S3-Generic-16IO/data/pixel`
  → **4 個檔全部 OK**（effects 16、map 16 groups、mode 16 項、registry auto_play）。
- Build（IDF 6.1.1、`--fresh`）：**772.2 KB**（0xc10a0，分區剩 50%）。
- `board.py check`：**0 error**（新增 LED_WS2812 專用驗證：每 item 一條線、index=線號、
  px／order、wiring data 腳數夠）。
- `sync_hardware/driver_presets --check` 對新板 OK；host tests 未受影響。

**Zero OTA 實測（2026-11-28 追加）**：
- 查證 [Waveshare wiki](https://www.waveshare.com/wiki/ESP32-S3-Zero)：Zero 有 **24 × GPIO** 引出，
  GPIO33–37 唔引出（Octal PSRAM）；GPIO21 板載 WS2812。可用 16 支非保留腳做 16-bit I80：
  `1,2,4,5,6,7,8,9,10,11,12,13,14,15,21,38`（避開 3／19-20／26-37／43-46）。
- 16IO project 的 wiring／sdkconfig 已改呢組腳；**OTA 16IO image 上 Zero 成功**（app `0c22584b`），
  `fs_format` 重新 seed 後：`act.match=1`、plan PSRAM **51,959 B**（4096 px ring）、
  render／encode／paint／effect 四個 task 全部 `running=1`，冇 crash。
- /pixel 內容（effects/map/mode/registry）已上傳；未有 16 條實體燈鏈，所以**視覺效果未驗**；
  真硬件要再做 level shifter／電源／reset gap 驗證。
- 因此之前講「Zero 只有 8 支 data 腳」係錯：8 支係**舊 wiring 的 dummy 排法**，唔係板上限。

---

### 7.314 2026-11-28（修正：單通道 write=r/g/b/w 殘留上一幀 RGB → 白／綠閃爍）

**現象**：16IO 測試切去每條一個顏色（`write:"r"/"g"/"b"`）之後，GPIO1 panel 仍然白色、
板載燈綠綠地，而且不停閃。

**根因**：`nc_px_layout` 的 `write=R/G/B/W` **只寫自己那個通道**（註解明寫），其餘通道保留原位；
環格會重用，上一版 `write:"rgb"`（白）在 G/B 通道的值冇清 → 新一幀只有 R 變，G/B 仍然高 →
變成白色；板載燈同理變綠。閃爍係因為 R/B 在呼吸，而 G/B 殘留。

**最終做法：保留配對層的「通道可組合」語義，paint 每幀按需要清 canvas。**

- 配對層本來就允許 `write:"r"` 只寫 R、另一個 job 寫 G（`pxLayout_test`／`pxShow_test` 明確驗
  「R 來自 job0、G 來自 job1，互不清走」）；所以**唔可以**在單通道 write 時把其他通道清零
  （試過，2 支 host test 立即 fail）。
- 正確做法：paint 每幀開始前由 `nc_px_layout_needs_clear()` 判斷：
  - 有任何 `write=r/g/b/w`（只寫一個通道）→ 要清；
  - flat 表未覆蓋全部 px → 要清；
  - 全部 `rgb/rgbw/ww/wwww`＋full coverage → 唔使清（0 cost）。
- 16IO 測試係 16 條單通道，所以會行 clear；實測：
  - `clear = 762 µs`
  - `apply = 2,353 µs`
  - `pair = 3,124 µs`
  - `render.enc = 9,490 µs`
  - `frame_us = 19,955 µs`（50 fps 邊緣，`fps_x10=489`）
- 呢 0.76 ms 係**正確性必要成本**；如果全部用 `write:"rgb"`（白色）就唔使清、pair 會回到 ~2.0 ms。
- 唔會清 DMA slot／唔會重新 submit；只清 CPU 寫的環格。

---

### 7.315 2026-11-28（16IO 測試內容擴充：4 個 mode、全部效果類型、不同格數）

**用家要求**：多一點變化和「格數分別」，所有不同效果都要試。

**新增 content（同一塊 16IO project，pixel 四層）**：
- **28 個 effect**，覆蓋全部 6 種 program type：`math_now`／`square_wave_now`／`pulse_wave`／
  `pulse`／`keep`／`starter`；另有 grid cell（64 px／16 px）專用 effects。
- **4 個 mode**（`0xF06D [id]` 切換）：
  - id 2 `led16grid4`（預設）：每 panel 4 段、4 色／效果輪流；
  - id 1 `led16test`：整塊空間波浪（蛇形），覆蓋全部六種 type（lane5 用 starter = 黑）；
  - id 3 `led16grid16`：每 panel 16 段；
  - id 4 `led16sync`：整塊同步呼吸（spacing=0）。
- map：`led16`（16 group）、`led16grid4`（64 group）、`led16grid16`（256 group）。
- `registry` auto_play 第一項改為 `led16grid4`。
- `show_upload --check`：9 個檔全部 OK；已上傳 + reload 到 Zero；PIPESTATS 正常
  （`pair≈2.12 ms`、`render.enc≈9.46 ms`、50 fps）。

**注意**：group 的 `sel` 係**鏈上線性範圍**（16×16 row-major 時 64 px = 4 行），
唔係 2D 幾何格；真 2D checkerboard 要 map 層支援多段 sel／座標映射，今次未做。

---

### 7.317 2026-11-28（NCLAYOUT 快取：全系列上限、總預算＋LRU、開機預建上限）

**用家問**：全系列是否已支援？組合多時快取會否佔大量空間、效果變差？

**現況／上限（先講清楚）**
- pixel 掃描表上限：`NC_PX_MAP_MAX=8`、`NC_PX_MODE_MAX=16`；
  mode entries／group／sel 是動態 pool（16IO 的 256 entries 正常）。
- 快取是 **每個 mode 一個 `.layout`**（key＝mode_hash＋map_hash＋px＋assets_hash＋ver），
  不是 mode×map 的 full Cartesian product；每個 mode 只用自己的 mapping。
- 原本做法：**開機預建所有 mode**，每個 layout 最多 32 KB；16 個 mode 最多 ~512 KB，
  接近 FAT 640 KB free，而且每個 build 39–137 ms → 組合多時 boot 慢、FAT 食滿。
- 冇 eviction：改 effects 後 assets_hash 改變，舊 key 的 `.layout` 永久留低。

**已調整**
- `NETCORE_PIXEL_LAYOUT_CACHE_KB`（預設 **128 KB**，0=不限）：`cache/*.layout` 總量上限。
- 超預算：按 **mtime 刪最舊**（純快取；下次切 mode 重建），當前要寫的檔會 skip。
- `NETCORE_PIXEL_LAYOUT_PREBUILD_MAX`（預設 **4**）：開機只預建 registry list 頭 4 個 mode；
  其餘 0xF06D 切換時才 build／load，避免 16×（39–137 ms）開機 build。
- 單張 >32 KB 仍然唔存（讀表同重建差不多）。
- 真機 16IO（4 modes）：開機預建 `present=4、built=0、ms=35`；pixdiag 正常；
  pipeline 50 fps。`apply` wall time 會含 encode 任務搶佔，唔係 cache 令每幀變慢。

**仍然唔支援**：如果要「每一個 mode × 每一個 map」都預先 cache，現在係 mode 各自 mapping，
唔會生成 Cartesian product；要真全組合要另立 mode，並受 16 modes／128 KB 預算限制。

---

### 7.318 2026-11-28（拆掉 map 8／mode 16／show list 16／scan 32 的硬上限）

**用家定案**：8／16／16／16 只係實作 static array，唔係 storage／效能推導，唔應該做用戶可見上限；
整體唔希望限制用戶設定，只有 RAM／FAT／快取預算呢類真實成本才要講。

**已改（真機 build＋host tests 綠）**
- `nc_px_layer_scan.c`：
  - 目錄 `.json` 檔名改 **動態 array**（原本 `SCAN_ENTRIES=32`，第 33 個檔唔掃）；
  - `nc_px_map_tbl_t`／`nc_px_mode_tbl_t` 改 `{n, rejected, cap, item*}`；item 按掃到檔案數
    `heap_caps_malloc`（PSRAM 優先），**冇 8／16 硬上限**；容量不足只會 `ESP_ERR_NO_MEM`；
  - `nc_px_layer_clear()` 釋放 map／mode／show 動態記憶體。
- `nc_px_show_t`：`list` 改動態 `char (*)[24]`，`nc_px_show_parse()` 按 list 長度 realloc；
  新增 `nc_px_show_free()`。registry list 唔再只 16 個。
- paint：prebuild 候選 array 由 `NC_PX_MODE_MAX` 固定 16 改按 `modes->n` malloc；
  show 迴圈改 uint32。`NC_PX_SHOW_LIST_MAX` 移除。
- mode entries／effects table／group／sel 本來已經係動態（之前已做），今次冇再動。

**仍然係硬上限（下一步）**
- 一個 program **16 段**（`NC_PX_SEG_MAX`）：`nc_px_asset_t.seg[16]` 同 compiled
  `nc_px_prog_t.seg[16]` inline；要拆要改 asset／program／layout cache 的 variable-length
  序列化，係另一個 refactor，今次未做。
- map／mode `id` 欄位仍然 0–255（`uint8_t`）；名稱為主，數字 id 係 legacy。
- `NC_PX_MODE_ENTRY_MAX=8` 只剩 legacy show／bench 固定 array，production paint 唔用。

**驗證**：16IO build 成功、host tests 全綠；16IO 本身 3 maps／4 modes，行為不變。

---

### 7.319 2026-11-28（program 段數動態；id 16-bit；移除單檔 256 KB cap）

**接 §7.318**：拆剩嘅硬上限。

**已改**
- `nc_px_asset_t`：`seg[16]` inline array → `nseg`＋`seg_off`，段放**全域 segment pool**
  （PSRAM 優先，倍增配置）；`nc_px_asset_seg()`／`nc_px_asset_seg_add()` accessor。
  Asset 被 copy（asset table／layout 的臨時表）時 offset 仍然有效。
- `nc_px_prog_t`：`seg[16]` → `nc_px_prog_seg_t *seg` 動態；`nc_px_engine_program_compile()`
  按 asset->nseg 配，`nc_px_engine_program_free()` 釋放。
- `NCLAYOUT` cache ver **1→2**：program segments 改成 variable-length（header＋每條 prog 的
  segments）；save/load 逐條 alloc/copy，舊 cache 自動當版本唔夾重建。
- `nc_px_layout_free()` 釋放每個 aprog 的 prog segments；show plan 加
  `nc_px_show_plan_free()`，compile 後被 skip 的 job 都會 free。
- map／mode `id` 由 `uint8_t` → **`uint16_t`（0–65535）**；JSON 解析上限 65535。
- `SCAN_FILE_MAX`（單檔 256 KB）移除；`read_all()` 由實際檔案大小 malloc，
  唯一失敗原因係冇記憶體。
- `SCAN_NAME_LEN` 32→64、`SCAN_PATH_LEN` 192→256。

**仍然係 storage／效能性質（非 count cap）**
- 檔名／名稱仍係固定 char array：`NC_PX_LAYER_NAME_MAX=24`、檔名 64；
  再大要改動態字串（會影響所有 struct）。
- NCLAYOUT payload 上限 1 MB（cache 安全檢查）；cache 總預算 128 KB、單張 32 KB。
- `NC_PX_LAYOUT_ASSET_MAX=32` 只剩 effect_bench 的固定 vptrs；production layout 的 aprog
  按 distinct 效果動態配置。

**驗證**
- host tests 全部通過；pxAsset 的「20 段」測試改為**完整保留 20 段**。
- 16IO build 成功；OTA 後 50 fps、pixdiag 正常；舊 cache ver1 重建（首次 3 個 mode，
  1,183 ms），之後直接讀。

---

### 7.320 2026-11-28（熱／冷分層策略：只有 active flat 表入 internal；A/B 重測）

**用家定案**：靈活性優先；唔係所有設定都要最好性能，只將「短板」放 internal／最好資源，
其他唔影響大流程的就 PSRAM。要有明確 SRAM 上限，但唔可以失控。

**實作**
- 新增 Kconfig `NETCORE_PIXEL_HOT_SRAM_KB`（預設 **64 KB**，0 = 全 PSRAM）。
- `nc_px_paint_task.c` 新增 `hot_flat_place()`：
  - **只處理「當前 mode 的 6 B flat 表」**（每幀 apply 的短板）；
  - budget = min(Kconfig, `free_internal − 48 KB reserve`)；flat bytes 超過 budget → PSRAM；
  - internal 配置失敗 → 明示 fallback PSRAM，唔會留低冇 flat；
  - 在 `content_apply_mode`、`content_swap_next`、`0xF07F` 之後套用。
- 其他一律留 PSRAM：map／mode／asset／group／sel／segment／layout aprog／job／run／
  program／inactive mode／FAT cache。next mode flat 仍然 PSRAM（warm），換場時才重新
  hotify 當前那張。

**A/B 重測（同一 layout，5 次取最小；`0xF07F`，現行 4fad835-dirty）**

| px | mode/runs | flat internal | flat PSRAM | 差距 |
|---|---:|---:|---:|---:|
| 4,096 | led16test／16 runs | **716–726 µs** | **1,787–1,853 µs** | 約 2.5× |
| 9,600 | full256／1 run（9600 project） | **2,439 µs** | **4,443 µs** | 約 1.82× |

- 4,096 → 9,600：internal **3.4×**、PSRAM **2.4×**；兩者都在 20 ms 內。
- PIPESTATS：16IO 熱 flat 後 `apply avg ≈1,519 µs`（之前 PSRAM 約 2,009）；
  9600 apply ≈2,883 µs（9600 project 物理 frame 288 ms，量 apply 本身）。
- 舊文件「4096 719 µs vs 9600 3.07 ms」係不同 mode／runs／舊 build 的數字，唔係同一條件；
  現行同一 A/B 量到 4096 internal 726 µs、9600 internal 2,439 µs，按 px 比例合理。
- 格式更新（動態 segments／cache ver2）**唔影響 flat 6 B 熱路徑**；差距來自 mode／runs／量測條件。

**策略排序（由最重要到最不重要）**
1. **active flat 表**：唯一每幀掃全 px 的短板 → 有 budget 就 internal，否則 PSRAM（fallback）。
2. next mode flat／layout：warm PSRAM；換場時 activate（copy/flatify）一次，不長期佔 SRAM。
3. value pool／task stack／encode 小 buffer：internal（現狀）。
4. asset／map／mode／segment／inactive layout／program：PSRAM（冷／換場才用）。
5. JSON／FAT layout cache：FAT cold；開機／換場才讀。

**未做（下一步可選）**
- next-mode flat 的背景 activate／預取（現時只 hotify 當前）。
- 依播放歷史動態調整 budget（目前固定 64 KB＋free reserve）。

---

### 7.322 2026-11-28（NCLAYOUT 哈希／重建邏輯審查＋修正；binary cache vs rebuild；SRAM 容量預測）

**「壓縮版本」定義釐清**：NCLAYOUT 本身就是 binary（唔係 JSON），即用家講嘅壓縮版；
15.9 ms 係 FAT 讀 **57.6 KB flat 表**，唔係 layout cache。layout cache 實測：
- 16IO grid16 mode：`cache_b = 7,456 B`；
- FAT 以 3.6 MB/s 計，讀一張約 **2.0 ms**；
- 加 flatify **631 µs** → cache hit 約 **2.6 ms**；
- cache miss build **39–137 ms**；預熱 swap 實測 **817 µs**。

**發現並修正兩個 hash／cache bug**
1. `content_prepare_next()` 同 `cache_prebuild_missing()` 的 cache key 用咗
   `assets_hash(s_content.assets)`（當前 mode），但實際 build 用 next mode 的 asset 表
   （`next_assets`／`tmp`）→ key 同內容唔一致，會 miss／讀錯。已改用對應 asset 表。
2. `content_prepare_next()` 建完 next layout 後**冇 save cache**，所以每次預建都係 cache miss；
   已補 `layout_cache_save()`（≤32 KB 且預算內）。
- 實測：首次 `next_us=23.9 ms`（miss＋build＋save）；之後 cache hit `next_us=6.85 ms`
  （包 asset 表 build／cache 讀／flatify，不只是 swap）。
- `content_swap_next()` 實測 `last_swap_us=817 µs`（含 hot_flat_place re-flatify）；
  新增 `0xF07F` 回覆 `last_swap_us`、`0xF07D` 回覆 `cache_b` 方便再量。

**SRAM 容量預測（真機當前）**
- `free_int = 148,671 B`（約 145 KiB）；policy reserve 48 KiB；
  hot budget = min(64 KiB, free_int−48 KiB) = **64 KiB**。
- 16IO flat：24,576 B → **可放 2 張**（48 KiB，current＋next）；
  9600 flat：57,600 B → **只可放 1 張**（2 張 115 KiB 超 budget）。
- 目前 policy 只 hotify current flat（16IO 24 KiB）；其他 aprog／program／segments 仍是 KB 級，
  可以選擇放入，但每幀影響極細，暫不放。

**結論**：cache hit 換場 0.8–2.6 ms，真係唔需要複雜預熱；預熱只對 cache miss（39–137 ms）
有意義。hash 修正後 next prefetch 有效，cache 亦會持久化。

---

### 7.323 2026-11-28（用家定案：**全 PSRAM**，消除容量焦慮；極限時間量測）

**決定**：`NETCORE_PIXEL_HOT_SRAM_KB` 預設改 **0**（全 PSRAM）；16IO project 亦明寫 0。
理由：實測 PSRAM 已經在 20 ms 內；internal SRAM 唔需要為 pixel 容量負責，亦避免容量焦慮。

**16IO 4,096 px 全 PSRAM 實測（真機）**
| 指標 | 值 |
|---|---:|
| pair（clear+apply+white+commit） | 3.08 ms |
| clear | 0.73 ms |
| apply | 2.33 ms |
| encode | 9.41 ms |
| tx | 0.80 ms |
| frame | 19.97 ms（50 fps） |
| 0xF07F A/B | internal 716 µs／PSRAM 1,900 µs |
| cache hit swap | 193 µs（冇 hotify 成本） |

**9,600 px**
- 單 lane：線路 288 ms／幀，apply PSRAM 4.44 ms → 線路主導。
- 16 lanes×600 並行（估算）：線路 18 ms、encode 10.4 ms、apply 4.44 ms；
  CPU 合計 14.8 ms <20 ms，margin 約 2–5 ms，全 PSRAM 仍然可行。

**Cache／換場（一次性）**
- cache hit 讀取約 2 ms＋flatify 0.34–0.63 ms ≈2.6 ms；
- 預熱 swap 193 µs；next cache hit 6.85 ms；cache miss 23.9 ms；
- cache miss build 39–137 ms／mode（只建一次）。

**結論**：pixel 全 PSRAM；internal free 約 100–148 KB、FAT 640 KiB free；
現時與 16×600 極限都仍在 20 ms 預算內。要更高 px／fps 才再考慮 hot flat，
但預設唔會佔 SRAM。

---

### 7.324 2026-11-28（啟動階段預建**全部** mode；runtime 不再 build）

**用家定案**：cache miss build／完整 build **唔應該喺 runtime 出現**，啟動階段就要做完。

**改動**
- `NETCORE_PIXEL_LAYOUT_PREBUILD_MAX` 預設 **0 = 全部 mode**（舊 default 4）；
  16IO project 明寫 0。
- `cache_prebuild_missing()`：limit=0 時用 `modes->n`，逐個 mode 預建＋save；
  reload（0xF06F）成功後亦再跑一次，等同重新啟動。
- 仍受 cache 總預算（128 KB）／單張 32 KB 限制；如果總 cache 超過預算，LRU 仍可能
  淘汰，要調高 `NETCORE_PIXEL_LAYOUT_CACHE_KB` 或 0=不限。

**真機（16IO 4 modes）**
| 情況 | 結果 |
|---|---|
| fs_format 後第一次開機 | `present=1、built=3、1,238 ms`（總共 4 張） |
| 第二次開機 | **`present=4、built=0、25 ms`** |
| next 預建 cache hit | **5.8 ms** |
| 預熱 swap | **206 us** |

→ runtime 切 mode 只讀 cache／swap，冇 build；只有 cache 被預算淘汰或 layout >32 KB
例外仍會重建（16IO 4 個 mode 合共遠低於 128 KB，唔會發生）。

---

### 7.325 2026-11-28（32 KB／128 KB 係政策唔係格式上限；cache 舊 key 清理）

**釐清**
- **32 KB**：單張 `.layout` 值唔值得存嘅**政策門檻**（可改），唔係格式上限。
- **128 KB**：cache 總量預算（Kconfig `NETCORE_PIXEL_LAYOUT_CACHE_KB`，0=不限），
  亦係政策，唔係格式上限。
- 真正格式限制：header／record 欄位闊度（aprog u16、counts 等）、單一 payload 1 MB
  安全檢查、FAT 容量。

**cache 估算公式（用家要求白話）**
```text
cache ≈ 44B header
      + 40B × 效果程式數（aprog）
      + 32B × 波形段數（segments）
      + 12B × 工作項數（jobs）
      + 16B × 連續區段數（runs）
```
- `aprog`：一個效果編譯後的小程式（每個不同 effect 一份）。
- `segments`：正弦／方波／脈衝等波形段。
- `jobs`：一個效果要寫哪個通道（r/g/b…）。
- `runs`：連續寫哪幾顆 pixel 的區段；通常係最大項。
- 例：16IO grid16 = 256 runs（4 KB）＋其他 ≈ **7.5 KB**。

**新增：cache 舊 key 清理**
- `cache_prebuild_missing()` 全部 mode 預建時收集目前有效 key；
  完成後 `cache_cleanup_stale()` 掃 `/data/cache/*.layout`，唔喺有效 key 清單就刪。
- 效果／map／mode 一改，key 變；舊 cache 唔再佔 128 KB 預算，亦唔會被 LRU 誤用。
- 真機驗證：手動放入 `deadbeef.layout` → reload 後 **exists=0**；
  4 個有效 cache 仍然 `present=4、built=0`。

**未改**：單張 >32 KB 仍然唔存（效能政策）；如果將來要保證所有 mode 零 runtime build，
可以調高門檻或改存大表。

---

### 7.326 2026-11-28（FAT cache 總量預設不限；32 KB 只保留效能門檻）

**用家定案**：cache 係 Flash／FAT 上的檔案，而 flash 以 MB 計（複雜板可 16 MB），
唔需要 128 KB 的 disk cache 總量上限；PSRAM／SRAM 容量同呢個數無關。

**改動**
- `NETCORE_PIXEL_LAYOUT_CACHE_KB` 預設 **0 = 不限**（不再 LRU 按總量刪）；
  16IO project 明寫 0。
- 舊 key 由 `cache_cleanup_stale()` 清，所以「不限」唔等於無限累積。
- 單張 >32 KB 仍然唔存：呢個係**讀表 vs 重建的效能取捨**，唔係容量上限。
- 真正上限只剩 FAT free（現板 data 分區 total 872,448 B、free 663,552 B；
  flash 本身係 4 MB，app／NVS／data 分區切分，唔係全部可放 cache）。
- PSRAM（~1.7 MB free）同 internal SRAM 都唔受 128 KB 影響。

**真機驗證（16IO）**
- `prebuild present=4、built=0、28 ms`；`pair=3.11 ms、apply=2.34 ms、
  frame=19.99 ms、50 fps`；
- FAT free 663,552 B（約 648 KiB），4 個 cache 遠低於容量。

---

### 7.327 2026-11-28（單張 32 KB 門檻也改為可調；預設不限）

**用家追問**：32 KB 限制呢？cache 在 flash（MB 計），唔需要容量上限。

**結論**：32 KB 從來唔係格式上限，只係「讀 cache 快唔快過重建」的效能政策。
已改成 Kconfig：

- `NETCORE_PIXEL_LAYOUT_CACHE_FILE_KB` 預設 **0 = 不限**；
- 設 >0 可保留舊政策（例如超大表讀取慢過重建時）；
- **真正硬上限**只剩：payload 1 MB 安全檢查、FAT free；
- 總量上限亦已預設 0（不限），舊 key 仍由 cleanup 清。

**影響**
- 16IO 現有 layout 1.6–7.5 KB，完全低於舊 32 KB，行為不變；
- 巨型 layout（幾千 runs）現在都會存 cache，啟動時建好，runtime 直接讀；
- 代價：>32 KB 的 cache 由 FAT 讀取可能比即場重建慢；如果某 project 真係咁，
  可把 `CACHE_FILE_KB` 設回 32（保留舊行為）。

**真機**：16IO `present=4、built=0、28 ms`；free_int 125 KB；50 fps。

---

### 7.328 2026-11-28（清走最後一批 cache 魔法數字）

**用家定案**：重建策略已經有；唔要奇奇怪怪的固定數字限制。

**已清**
- 單張 32 KB：改成 Kconfig `CACHE_FILE_KB`，預設 **0=不限**。
- 總量 128 KB：改成 Kconfig `CACHE_KB`，預設 **0=不限**。
- `layout_cache_file_max()` 不再 clamp 1 MB。
- NCLAYOUT load 的 **payload 1 MB 魔法上限移除**：改用實際檔案大小驗證
  （`file_size >= header + payload`），payload 太大只會 lalloc 失敗；
  save 亦唔再被 1 MB 擋。
- 舊名 `NC_PX_MODE_ENTRY_MAX`／`NC_PX_LAYOUT_ASSET_MAX` 改成
  `NC_PX_LEGACY_JOB_MAX`／`NC_PX_BENCH_ASSET_MAX`，只留舊 show／bench 用；
  production 動態，唔再似用戶限制。

**仍然存在（真格式／硬件）**
- 名稱／slice 的固定 char array（`NC_PX_LAYER_NAME_MAX=24` 等）——storage format；
- FAT free（現板 648 KiB）；
- PSRAM／internal RAM、DMI／線路速度。

**驗證**：16IO build 成功、host tests 全綠；cache `present=4、built=0、28 ms`，
50 fps 不變。


---

### 7.329 2026-11-28（全面體檢／驗收：修正 5 個隱藏問題，數字以最新量測為準）

詳見 [acceptance-2026-11-28.md](acceptance-2026-11-28.md)。

**最新真機（16IO、全 PSRAM）**：frame 20.59 ms（≈50 fps）、pair 3.01 ms、apply 2.26 ms、
encode 9.96 ms、prebuild present=4/built=0/26 ms、cache hit swap 188 µs、
free_int 125–196 KB、PSRAM free 1.80 MB、FAT free 648 KiB。

**今次修正的隱藏問題**
1. dynamic table 的 uint8 迴圈（>255 會 wrap）→ uint32/uint16；
2. `ref_is()` 數字 id cast uint8 → uint16；
3. `0xF06D` mode id 只 1 byte → 支援 2-byte LE，`s_pending_mode` uint16；
4. asset segment pool offset uint16 → uint32（總 segment >65,535）；
5. cache cleanup 改為 **pre-clean（先清舊 key 再 prebuild）**，避免舊 cache 佔滿 FAT 令新 save 失敗。

**驗收**：build matrix（16IO／Generic-PSRAM／Zero-Show／Matrix-Show／EffectPerf／C3／P4）
全通過；host tests 全綠；preset gates 全綠；stale cleanup 真機驗證。
**狀態：PASS**，已知非阻塞限制見 acceptance 文件 §5。


---

### 7.330 2026-11-28（全會話全面驗收：18 projects build、host/gates 全綠；報告 PASS）

完整報告：[acceptance-2026-11-28.md](acceptance-2026-11-28.md)。

- **18 個 project 全部 build 成功**（C3×1、P4×3、S3×14）。
- host tests／preset pair／schema／state budget／id／pixel config gates 全通過。
- `board.py check`：**0 errors、22 warnings**（舊 sdkconfig artifacts、P4 舊 WS2812 單線 enable0、
  舊 project `USB` 鍵等，非阻塞）。
- `selftest.py --skip-ota`：18/21；3 fail 係 16IO project 冇 hub／test bench，屬環境預期。
- 真機：cfg 29.8 ms、state 9.8 ms、NCSTATE hit、19 records/139 B、schema286；
  pixel frame 20.59 ms（約50fps）、pair 3.01 ms、apply 2.26、encode 9.96、
  cache present4/built0/26 ms、FAT free648 KiB、PSRAM free1.80 MB。
- 體檢修正：uint8 溢位、id 截斷、mode id 2-byte、seg_off uint32、cache pre-clean。
- **驗收狀態：PASS**。


---

### 7.331 2026-11-28（UTF-8 中文＋結構改寬後重測）

- name／JSON 字串支援 raw UTF-8；`\uXXXX` 已解碼；固定 array 截斷加 UTF-8 邊界 trim，
  8 個中文字（24 B）會乾淨截成 7 字（21 B），唔會切半個 codepoint。
- 檔名仍建議 ASCII；中文檔名視 FATFS LFN／VFS，未列保證。
- 結構尺寸：asset 42→44 B（+2）；map/mode 在 host 因 padding 不變；
  MCU 估算 mode 約 +4 B、asset +2 B。16IO 約 +76 B；1,000 modes 約 +6 KB；
  65,535 modes 約 +0.4 MB。
- 重測 16IO：frame **20.00 ms／50 fps**、pair 3.11 ms、apply 2.34 ms、
  encode 9.37 ms、PSRAM free 1.81 MB、FAT free 648 KiB；冇回歸。
- pxAsset_test 新增 UTF-8 測試：raw 中文／7 字／8 字截斷／`\u` 逃逸全部 PASS。

---

### 7.332 2026-11-28（Phase 1：pixel name dictionary 模組＋持久化＋更新政策）

**用家定案**：外部 JSON 保留完整 UTF-8 名；掃描後建 name→id 字典，內部只存 id；
正常只 lookup，不存在才 append；用 id 找到但實際 name 與實時值不同 → **直接覆蓋**；
手動刪字典檔才重建。

**已實作（Phase 1，尚未接入 struct）**
- `nc_px_name_dict.{h,c}`：
  - UTF-8 bytes→id，hash lookup＋open addressing；
  - `find`／`intern`（不存在 append、dirty）／`intern_id`（同 id 不同名直接覆蓋）；
  - atomic `save`（tmp→rename）＋`load`（magic/ver/CRC；缺失 NOT_FOUND、壞檔 INVALID_STATE）；
  - 手動刪檔 → 下次由 scan 重新加入。
- `nameDict_test` host 測試：中文、重複、同 id 同名/不同名覆蓋、save/load、
  缺失/壞檔，全部 PASS；已加入 run_all。
- 16IO build 成功。

**下一步 Phase 2**：asset／map／mode／group／entry／show 的 name 改存 id，
layout cache 改 name_id＋dictionary CRC；舊 cache 版本++。Phase 1 模組未改變現有行為。


---

### 7.333 2026-11-28（Phase 2/3：name dictionary 接入全部 pixel 名／refs；快取與真機重驗）

- `nc_px_name_dict` 已接入 asset／map／group／mode／entry／show：
  - 內部用 uint32 name_id；entry 用 group_id／effect_id；
  - `names.ncc` load/lookup／append／同 id 覆蓋／atomic save；
  - 手動刪 names.ncc → reload 重建並清舊 `.ncc`。
- 名長度：冇 24 B cap；pxAsset_test 18 個中文字（54 B）完整保留；
  8 字亦完整（唔再截 7 字）。
- 真機：
  - names.ncc 5,244 B／369 名；
  - 正常 reload／開機 cache **present=4、built=0、26 ms**；
  - 刪 names 後 reload：清 4 個舊 cache、重建、下次 reload 4/4；
  - frame 19.99 ms／約50fps、pair 3.12 ms、apply 2.35 ms、encode 9.39 ms；
  - PSRAM free 1.82 MB、internal free 196 KB。
- 全 host tests 綠；18/18 project build 成功（EffectPerf bench 名寫入已改 ID）。
- 修正：reload 路徑 stack 過大（512B path buffers → 256B，避免 paint task stack overflow）。


---

### 7.334 2026-11-28（name dictionary 最終驗證：18/18 build、host 全綠、真機 cache 4/4）

- 最後一輪 18/18 project build 成功；host tests 全部通過；board.py 0 errors／22 warnings。
- 真機：names.ncc 5,244 B／369 名；prebuild present=4、built=0、26 ms；
  frame 19.99 ms／50 fps、pair 3.12 ms、apply 2.35 ms、encode 9.39 ms；
  PSRAM free 1.82 MB、internal free 196 KB。
- 手動刪 names.ncc：清 4 個舊 .layout、重建字典；下一次 reload 4/4 cache hit。
- 名長：54 B 中文名完整保留；24 B 限制已移除；檔名仍受 FATFS 64 B／建議 ASCII。


---

### 7.335 2026-11-28（cache 副檔名統一 `.ncc`）

- `names.ncd` ＋ `<key>.layout` → **`names.ncc` ＋ `<key>.ncc`**，全部 derived cache 放 `/data/cache/`。
- header magic `NCNAMES`／`NCLAYOUT` 分辨；cleanup／trim 跳過 `names.ncc`。
- 舊 `.layout`／`names.ncd` 自動清走（migration）；實測 OTA 後 names.ncc 5,244 B、cache present=4／built=0。
- 刪 names.ncc → reload 清 4 個舊 cache、重建、下次 4/4 hit。
- `.json` 來源、`.nce/.nct` 編譯模組、`.part/.tmp/.bak` 暫存、`.bin` firmware 保持分類。
- 文件：`docs/03_notes/pixel-storage-layout.md`。

---

### 7.336 2026-11-28（所有 pixel cache 集中在 `/data/cache`）

- runtime cache：`names.ncc`＋`<key>.ncc` 全部喺 `/data/cache`。
- bench 診斷 cache 亦由 `/data/bench_layout.layout` 搬去
  `/data/cache/bench_layout.ncc`；只剩一個 cache 目錄。
- 舊 `names.ncd`／`*.layout` 已自動清走。
- `.part`／`.tmp`／`.bak` **唔係 cache**，係 atomic 寫入／last-known-good，
  刻意放喺目標檔旁邊；`.nce`／`.nct` 係編譯模組，亦唔係 cache。


---

### 7.337 2026-11-28（cache 自我描述：magic／version／key／CRC）

- `.ncc` 只係 cache 外層分類；真正 type 在 header magic：
  - `NCNAMES\0`：名稱字典（ver1、count、payload bytes、CRC）；
  - `NCLAYOUT`：layout（ver3、key、px、naprog/njobs/nruns/nvals、payload bytes、CRC）。
- loader 先驗 magic／version／key／長度／CRC；錯 type 或舊版會安全重建，唔會誤讀。
- 文件加 header 對照表；可用 `xxd -l 16` 一眼看 magic。


---

### 7.338 2026-11-28（cache 根升至 `/data/cache`，全系統共用）

- cache 由 `/data/pixel/cache` 升至 **`/data/cache`**；pixel cache 只住這裡。
- `/data/cache/names.ncc`、`/data/cache/<key>.ncc`、`/data/cache/bench_layout.ncc`。
- 舊 `/data/pixel/cache` 由 migration helper 清空並 rmdir；實測舊 path names.ncc exists=0。
- config／state 之後可直接用 `/data/cache`（同一個 root），唔需要再開新 cache 目錄。
- 真機：cache present=4／built=0、26 ms；names.ncc 5,244 B；PSRAM free 1.82 MB。

---

### 7.339 2026-11-28（固件缺口清單：10 條硬缺口＋`/host/` 定位）

- 新增 [`gap-review.md`](gap-review.md)：逐個 component 讀 code 對文件，列出 10 條
  硬缺口（RMT／PARLIO／真面板／ETH-SPI＋static IP／NC4 `out` 轉發／外掛
  0x3400 指令／device 層只有 LED／OTA rollback／跨機同步／UI-BLE）、半成品、工程債、
  文件漂移（AGENTS §2.2 誇大 transport、roadmap 過時）。
- **今次冇上板**：sandbox 開唔到 serial（Operation not permitted），全部係 code／文件
  證據，唔係即場 `status` 數字；凡標「未驗」維持未驗。
- 結論：核心路徑（S3＋I80＋NC4＋config/state＋OTA）冇基礎缺陷；「支援晶片都用得」
  未成立 —— C3 冇任何後端出到 WS2812（冇 LCD_CAM、RMT 未實作）。
- **`/host/` 定位（用家方向）**：唔應該做獨立角色／頂層目錄；本質係一個沙盒 backend
  （`nc_mod_backend_t` 只有 WAMR 一個實作）。但**唔可以原封搬入 `driver/`**
  （`driver` 只准 include `esp_driver_*`／`soc`；`nc_mod.c` 用 task_manager／config／mem），
  兩個合規落位：**(A)** `sys/ncm` 整包搬（建議先做）；**(B)** `driver/drv_wamr`＋`sys/ncm`
  分拆（要改 backend 介面，等第二個 backend／P4 AOT 才做）。遷移 checklist 見 gap-review §6.5。

---

### 7.340 2026-11-28（效果／模式歸屬釐清＋bench 清單）

- **四樣材料**（`gap-review.md` §4.1）：引擎＝`sw/pixel/engine/`（`program_value` 由
  `pixel_effect_task` 叫）；`components/effects/pixel_effects/` 5 個 C 效果
  **零呼叫**（`nc_pixel_effects_register()` 只有 header 註解＋`pxEngine_test`），
  係舊 8×8 引擎退役後留低嘅死代碼，但仍然每塊板都編。
- **模式管理冇獨立 component**：解析喺 `sw/pixel/asset`，選擇／`0xF06D`／輪播／
  reload／plan／cache 全部喺 `pixel_paint_task`（2,117 行）→ policy 同 mechanism 混住。
- **一幀流程**：paint task 建 plan → `nc_pipe_aprog_publish` → effect task 每 px
  `program_value()` 出 12-bit → `nc_pipe_effect_copy` → paint 寫環＋white mix →
  encode task 出 bus word → render task DMA → 燈。
- **bench 三種**：`0xF062` PXBENCH（`sw/pixel/nc_pixel_bench.c` 178 行，`NETCORE_PXBENCH`
  預設 n 但 6 個 project 明開，含 Matrix-LED-Textkit）；`0xF065/67/69/77`
  （`components/bench/effect_bench/`，只 EffectPerf 編）；`tools/hosttest/*_bench`
  （唔入 firmware）。`0xF062` 另有 test_action 第二份實作，兩者同時開會被
  `nc_action.c:115` 丟後來者並報錯。
- **`/host/` 加第三個落位 C**：`driver/drv_ncd`（純容器解析）＋`driver/drv_wamr`＋
  `sys/ncm`；原因係 `sw → sys` 方向令 parser 唔可以住 `sw/`。

---

### 7.341 2026-11-28（ncm 定位糾正：test-only 事實＋三拆方向）

- **事實查清**：`main.c` 所有 ncm 段落本來已經包喺 `#ifdef NC_ENABLE_TESTS`
  （`:4476`／`:4482`／`:4527`／`:4537`／`:4567`）；單獨開 `NC_ENABLE_NCM` 只會編
  component、冇人用 → **release 完全冇 ncm**。但 `AGENTS.md` §5 仍把「NCM 引擎」
  列做核心（房東）→ 文件同 code 相反，係「位置錯」觀感的來源。
- **用家方向（2026-11-28）**：`host` 角色取消，三拆 ——
  (1) `nc_mod.c`／`nc_mod_engine.c` 屬 **pixel 系列**；
  (2) 資源表／arena 帳／status 屬 **sys**（`nc_res.c` 應該消失，由呼叫方叫 sys API；
  status 要加 `nc_status_register()`，因為而家係 main 的 static `status_add`）；
  (3) main 的 glue（掃描／declare／載入／tick／`0xF0xx`）寫喺 **測試指令區**，
  唔寫入核心。
- **可行性**：任務用 `NC_TASK_AUTO_REG`（constructor）同指令用 `NC_ACTION_TABLE_DEF`
  都係自註冊 → main 可以完全唔識 ncm。
- **切法更正（用家兩次指正）**：唔係「解碼器獨立、其餘 pixel」，而係
  **「解碼＋運行」成套係一個插件工具**（`sw/plugin/`：`open`／`tick`／`render`／`close`）。
  `.nct`／`.nce` 只係 payload 兩種（`task_tick` vs `nce_render`），工具兩種都要跑；
  工具唔識 pixel／task／status。客戶端：`.nce` → `sw/pixel` adapter、`.nct` → `tasks/`、
  掃描／arena／`0xF0xx`／status → `test_ncm`。`nc_mod.c` 要**拆**，唔係搬。
- 詳見 [`gap-review.md`](gap-review.md) §6.4（解碼器／宿主分家）。

---

### 7.343 2026-11-28（拆出插件工具 `sw/plugin`：解碼＋運行；ncm 只剩政策）

**做咗（第一步，唔搬 main 的 glue）**
- 新 component `components/sw/plugin/`：`nc_ncd`／`nc_meta`／WAMR 引擎（由 `host/ncm` 搬入）
  ＋新外殼 `nc_plugin.c`（backend 註冊／暫停閘／四個動詞）。
- 對外 API：`nc_plugin_set_arena`／`set_backend`／`open`／`step`／`close`／`deinit`；
  把手係 opaque `nc_plugin_t`（WAMR 版 = slot 指標）。
- 引擎唔再識 `nc_mod_t`：改收 `nc_plugin_src_t`（name／payload／size／fmt／kind）；
  `nc_mod_name/payload/module_format` 三條 accessor 刪除。
- OTA 暫停改由呼叫方注入：`nc_plugin_set_pause_check(nc_ota_action_paused)` →
  **`plugin` 唔再 include `ota_action`**（全樹最後一條反向依賴消失）。
- `nc_mod.c` 只剩政策：掃描／arena／live／預算／attach；`nc_mod_set_backend()` 刪除。
- `main.c`：`nc_plugin_set_backend(nc_plugin_wamr_backend())`。
- CMake：`sw/plugin` 同 `host/ncm` 同一個 `NC_ENABLE_NCM` 閘；WAMR 依賴搬去 plugin。

**順手修好嘅既有問題**
- `--tests` 映像其實一直編唔過：`nc_test_action.c` 的 `0xF064 PROGBENCH` 仍在用
  `asset.seg[]`（2026-11-28 已改成全域 segment pool）＋`strcpy(name)`。
  已改用 `nc_px_asset_seg_add()`／`a->name = "bench"`。release 唔編 tests，之前驗收冇撞到。

**驗證（idf=v6.1.1 macOS）**
- `bash tools/hosttest/run_all.sh`：**26 支全過**（含 `mod_test`／`ncd_test`）。
- `make.py build ESP32-S3-Matrix --project ESP32-S3-Matrix-LED-Textkit --tests`：✔
- `make.py build …`（release，NC_ENABLE_NCM=OFF）：✔ `esp_net_core.bin` **799,680 B**
- **未上板**（serial 被 sandbox 擋）：WAMR 真的 instantiate／tick 仍然未驗；
  下一步係 `nc_mod.c` 三拆（scan／arena → `test_ncm`、status → sys）＋ `.nce` adapter。

---

### 7.344 2026-11-28（兩支插件測試；`NC_ENABLE_NCM` 取消）

**新增 host 測試（兩個世界各一支）**
- `tools/hosttest/pluginTask_test/`：`.nct`（無 manifest → kind 由副檔名）→
  工具收到 `kind=TASK`／payload size／name；每 tick 一次 `step(frame_id)`；
  `unload` 時 `close` 一次；重新載入 arena 回收後再走得通。
- `tools/hosttest/pluginEffect_test/`：`.nce` → `kind=EFFECT`；status 見到
  `"kind":"effect"`；**連續 3 次超支 17 ms → 標 bad、live=NULL**（效果唔可以拖死輸出）；
  unload 時 close。
- 兩支都用假 backend（唔需要 WAMR），所以 CI 跑得；真 WAMR 行為仍然要上板。
- host shim（`esp_*`／`dirent`／`mod_host.c`）由 `mod_test/include` 搬去
  `tools/hosttest/hostshim/`，三支測試共用。

**建置閘簡化**
- 取消 `NC_ENABLE_NCM`（佢一直只係跟 `NC_ENABLE_TESTS` 走，單獨開係 inert）。
  而家 `sw/plugin` ＋ `host/ncm` 都只喺 `NC_ENABLE_TESTS` 加入 → release 完全冇。

**驗證（idf=v6.1.1 macOS）**
- `bash tools/hosttest/run_all.sh` → **28/28**（新增 2 支全綠）。
- `--tests` build ✔；release build ✔ `esp_net_core.bin` 799,680 B（同上一節一樣）。
- 未上板：WAMR 實例化／tick 仍然未驗。

---

### 7.345 2026-11-28（ncm 接線搬出 main：`test_ncm_action`＋兩個 sys 接口）

**搬走嘅嘢（main.c 冇再出現任何 `nc_mod_*`／`nc_plugin_*`）**
- 新 `components/action/test_ncm_action/nc_ncm_boot.c`：掃描／arena 宣告（declare）、
  `nc_mod_init`（on_start）、8 KB boot task（載入）、task 登記（`NC_TASK_AUTO_REG`）、
  `ncm.info` provide、`"ncm"` status 區塊 —— 全部「元件自己現身」。
- main 只剩兩行通用接線：`nc_task_post_run()`（start_all 之後）＋
  `nc_status_append(keys, …)`（STATUS_GET 尾）。

**新嘅兩個 sys 接口**
- `sys/nc4/include/nc_status.h`：`nc_status_register(key, fn)`＋`nc_status_append()`；
  provider 回「值」JSON，外層 key 由工具補；重名／滿額明示拒絕。
  呢個係「元件唔使經 main 都可以有 status」的唯一辦法。
- `sys/task`：`nc_task_post_register()`／`nc_task_post_run()` —— start_all 之後的一次性
  回呼（runtime 載入要等 registry 唔再被搬動）。
- `NC_PLAN_CLS_BULK` 由 main.c 搬入 `nc_plan.h`（ncm 接線搬出後兩邊都要用）。

**驗證（idf=v6.1.1 macOS）**
- host tests **28/28**；`--tests` build ✔；release build ✔ **799,376 B**（−304 B）。
- 未上板：模組載入／tick／status 真機未驗。

---

### 7.346 2026-11-28（`.nce` 的 ABI descriptor 落地；status ncm 文件同步）

**做咗**
- `nc_plugin_src_t` 加 `px`／`mem_bytes`（loader 由 manifest 填）。
- `nc_plugin_desc_build()`（純函式，host 可測）：砌 ABI v0 descriptor
  （`px_count`／`fb_off=96+4K`／`fb_bytes`／`sc_off`／`sc_bytes`）；
  fb 放唔落線性記憶體 → 回 false，engine 拒絕開（唔會開一個一定 trap 的插件）。
- WAMR backend：instantiate 後把 28 B descriptor 寫入 guest offset 0，
  effect 的 `nce_init(0)` 帶一個參數（task 仍然 0 參數）。
- `pluginEffect_test` 新增 descriptor 檢查（px／fb_off／scratch／容量拒絕）。

**文件**
- `commands.md`：`status` 的 `ncm` 區塊改成實際欄位；註明「模組診斷 ≠ 播放模式」、
  只喺 ncm 任務起咗才有；`ncm` 而家排喺內建區塊之後（元件自註冊）。
- `gap-review.md` §6.7：`.nce` 合成進度＋兩個待拍板決定（四條 aprog vs 一條；
  邊個 tick 插件／FB 點交）。

**驗證（idf=v6.1.1 macOS）**
- host tests 28/28；`--tests` build ✔；release build ✔ 799,376 B。
- 未上板：descriptor 寫入／`nce_init` 真機未驗。

---

### 7.347 2026-11-28（`.nce` 值流信箱＋工具交 framebuffer；格式用現有 px×4）

**用家定案**：`.nce` 交一串 0–255，buffer **唔描述格式**；格式由配對層 `write` 決定。
長度就用**現有固定格式**：每 px 4 B（R,G,B,W）→ `px×4`，唔使另外定（唔使 manifest v2）。

**做咗**
- `sw/plugin`：`nc_plugin_frame(p, &fb, &bytes)`（vtable 加 `frame` hook）；
  WAMR backebd 用 descriptor 的 `fb_off`／`fb_bytes`（`wasm_runtime_addr_app_to_native`），
  slot 記住 `fb_bytes`。
- `sw/pixel/nc_px_nce.{h,c}`：**值流信箱**（雙緩衝＋原子換手＋seq；writer ncm task、
  reader effect task）＋ `nc_px_nce_to_vals()`（0–255 → `<<4` → 12-bit，`>>4` 復原無損）。
- 測試：新增 `nce_test`（信箱 init／publish/latest／換手／截短／轉換／deinit）；
  `pluginEffect_test` 加 `frame()` 檢查。host **29/29**。
- `sw/pixel` CMake 加 `nc_px_nce.c`。

**未做（接線）**
1. `nc_px_layout` 為 NCE asset 建 aprog（`nv = px×4`，唔 compile program）；
2. `pixel_effect_task` 見到 NCE aprog 就由信箱取值（`nc_px_nce_to_vals`），唔用 program；
3. ncm task 每 tick 之後 `nc_plugin_frame()` → `nc_px_nce_publish()`。

> 接線之前，引用 `.nce` 的 mode 仍然係「skip_prog（有數冇畫面）」——唔會靜默黑。

**驗證（idf=v6.1.1 macOS）**：host 29/29；`--tests` build ✔。未上板。

---

### 7.348 2026-11-28（更正：`.nce` 是「值流」，不是 4 B/px）

用家指正：**現有 program 效果係「一個正弦值／每 px」，配對層再決定寫去邊個通道**；
`.nce` 一樣 —— 佢交的是一串 **0–255 值**，長度由效果自己（例如 `led_n × 通道數`）決定，
排列方式（`rgb` / `r` / `g` / `b` / `w` / `ww`）由用户層透過配對層決定。

**所以 §7.347 的「每 px 4 B」係錯的**，已改：
- `nc_plugin_src_t.px` 語義＝**輸出值數**（同 program 的 `pixel_hint` 同義）；
- descriptor `fb_bytes = px`（每值 **1 B**），唔再 ×4；
- `NC_PX_NCE_BPP` = 1；信箱大小＝值數；
- 測試期望跟住改（64 值 → 64 B）。

**已知限制（接線前要處理）**：`NC_NCD_MAX_PX`／`NC_MOD_MAX_PIXELS` 仍然 4,096；
9,600 px × rgbw = 38,400 值會被拒 → 要為 EFFECT 提高上限，或者 manifest 另開 `values`。

**驗證**：host 29/29；`--tests` build ✔。未上板。

---

### 7.349 2026-11-28（回覆 JSON 上限改由 frame 容量推導）

**問題**：`NC4_REPLY_JSON_MAX = 2600` 係 2026-11-08 的經驗值（AI 揀）。frame 容量
8,205，即係**明明載得落，卻被個數字卡停**。回覆緩衝亦因此固定 2,615 B／decoder。

**改法（一個真相）**
- `NC4_REPLY_JSON_MAX = NC4_MAX_PAYLOAD - 2`（cmd echo 2 B）；`NC4_REPLY_FRAME_MAX`
  跟住推導，並加 `_Static_assert(NC4_REPLY_FRAME_MAX <= NC4_MAX_FRAME)`。
- 移除 `nc_test_action.c` 自己再 `#define NC4_REPLY_JSON_MAX 2600` 的重複定義
  （呢個就係「同一個數字有兩個真相」）。
- 行為：handler 仍然「滿就停」——砌唔落回合法 `reply_too_big`／`truncated`，
  唔會切半；分別只係「滿」由 2,600 變成真正 frame 容量。

**代價（要知）**
- 每個 decoder 的回覆緩衝 2,615 → 8,211 B；兩個 decoder＝plan 多 **~11 KB**（BULK class，
  有 PSRAM 就 PSRAM）。C3（冇 PSRAM）落 internal。
- status 全 key 而家真的一次過塞滿一條線 → 「分批問」仍然要保留，理由變成頻寬。

**未做（測試重點）**
- host 冇 status 砌 JSON 的 harness（全部喺 main.c）。要把「砌到滿」抽成可測函式，
  再加：剛好滿／差一 byte／細緩衝 三個 case，斷言**合法 JSON＋完整的區塊**。
  呢個係下一步，唔係已經有。

**驗證**：host 29/29；`--tests` build ✔；release build ✔。未上板。

---

### 7.350 2026-11-28（回收回覆緩衝 +11.2 KB；分頁定案同協議 schema 落地）

- `NC4_REPLY_JSON_MAX` 回到 **2,600**（每 decoder 緩衝 8,211 → 2,615 B，
  兩個 decoder 省 **~11.2 KB**）。理由：分頁（`more`＋`timeout_ms`）先係解法，
  緩衝唔需要同 frame 一樣大。
- **協議 schema 已改權威來源**：`mp_Net-Core/slave/schema/status.json` 的
  `0x1102 STATUS_RSP` payload 追加 `more(u8)`＋`timeout_ms(u16)`（尾段，舊主機安全）。
  C 側要跟同一佈局：`[len][json][more][timeout_ms LE]`，**唔可以**塞入 JSON body。
- 未做：C 側 `on_status_get` 先量後砌＋尾段 3 B；`timeout_ms` 暫 0（半雙工未啟用）。
- 驗證：host 29/29；`--tests` build ✔。

---

### 7.351 2026-11-28（STATUS_GET 裝置推頁；ncm 歸位；status_test）

- status 區塊改**固定次序表**，一頁一個 key、逐幀送出（裝置推）。
  尾段 `more=1` 直到最後一幀；主機見到就繼續收（`nc4.py` 已跟）。
- 一頁上限 2,597 B（`NC4_REPLY_JSON_MAX - 3`）；**總內容冇上限**。
- `nc_status_value(key,…)`：自註冊區塊（ncm）回到 key 表最後一頁，頁界穩定。
- 新 host 測試 `status_test`（註冊／重名／NULL／取値／append／keys 過濾）→ **30/30**。
- 已知：`timeout_ms` 暫 0（burst）；頁界測試（拼接 == 一次砌晒）未做。

---

### 7.352 2026-11-28（`.nce` 產出側接線：ncm tick → 值流信箱）

- `nc_mod` 加 tick hook：`nc_mod_set_tick_hook(fn)`，每次 `nc_plugin_step()` 成功後
  用插件把手叫一次（唔識 pixel）。
- `test_ncm_action` 註冊 `ncm_nce_publish()`：`nc_plugin_frame()` →
  `nc_px_nce_init(bytes)`（冪等）→ `nc_px_nce_publish()`。
- CMake：test_ncm_action 加 `pixel` 依賴。

**未接（消費側）**：
1. `nc_px_layout` 為 NCE asset 建 aprog（`nv = nc_px_nce_bytes()`；信箱未 init → 照舊 skip_prog）；
2. `pixel_effect_task` 由信箱取值（`nc_px_nce_to_vals`）而唔係 program_value。
   注意 host 測試（pxLayout_test）冇 link `nc_px_nce.c`，要 weak reference 或者補 shim。

**驗證**：`--tests` build ✔；host 30/30。未上板。

---

### 7.353 2026-11-28（更正模型：`.nct` 冇 px／fps；`.nce` 冇 fps）

用家指正：**fps 唔應該由插件控制**。`.nce` 只係「往緩衝區填，滿了就停」；
控制器（配對層／mode）先決定讀到邊一格停、或者跳到邊一格。`.nct` 亦唔需要 px／fps
（跑幾快由任務自己阻塞決定）。

- 動畫 `docs/00_pm/nct-nce-flow.html` 已按此更正（兩邊都冇 fps；效果冇幀率概念，
  只講「填滿就停」＋「控制器指定停／跳」）。
- **wire format 仍然有 `px`／`fps` 欄位**（manifest v1）：`fps` 而家係「可選、
  唔應該用嚟控制效果」；下一步要收窄（v2 或標 deprecated）。`px` 保留只作
  「緩衝區值數」（effect），task 忽略。

---

### 7.354 2026-11-28（模型再更正：manifest 是「介面」，不是固定參數）

用家指正：模組會**提供可輸入的參數**同**輸出的緩衝**（亦可能有輸入緩衝）；
交手全部經這個介面。例如 `px` 係**輸入參數**：模組用它自己算「需要幾多緩衝、交幾多」，
所以 px／大小**唔應該係 manifest 固定欄位**，而係「介面描述＋執行時計算」。
方向：**輸入唯讀、輸出唯寫**。

- 動畫已更新：manifest 一步改成「介面（輸入參數／輸出緩衝，大小由輸入算出）」；
  open 一步改成「交輸入 → 模組算輸出 → descriptor 的 fb_bytes 由模組回報」。
- **wire format 仍未改**（manifest v1 有 px／fps）：下一步要換成 interface 描述
  （input params ＋ output buffers），並由模組在 open 時回報實際大小。

---

### 7.355 2026-11-28（模組緩衝介面定案：申請→分區→說明→產出）

用家定案：模組開機時向系統申請輸入緩衝、自己分區、說明每區代表什麼；輸出緩衝一樣。
即生產者／消費者模式，向緩衝管理器申請（arena／nc_buf），唔可以自己 malloc。

- 三階段：`declare`（guest 寫 N 個 region）→ `bind`（host 由 arena 切、寫回位置）
  → `init`（guest 拿最終表）。
- 方向固定：in 唯讀、out 唯寫；唔夠記憶體明示拒絕，唔縮。
- `px` 係 **in region 的一個參數**（唔係 manifest 欄位）；`fps` 刪除。
- 設計文件：`docs/03_notes/module-buffer-interface.md`（含要改嘅 5 處）。

---

### 7.356 2026-11-28（`.nce` 消費側接線完成：layout aprog ＋ effect task 取值）

- `nc_px_layout`：`NC_PX_ASSET_NCE` 唔再 compile program；`nv = 信箱值數`
  （透過 `nc_px_layout_set_nce_values()` hook，`nc_px_nce.c` 用 constructor 註冊；
  host 測試冇註冊 → 0 → 照舊 skip）。值數 0 = 明示 skip（唔靜默）。
- `pixel_effect_task`：NCE aprog 由 `nc_px_nce_latest()` + `nc_px_nce_to_vals()`
  取值（未 publish → 全 0 黑，唔會讀亂數）。
- 至此 `.nce` 全鏈：ncm tick 填 → 信箱 → effect task 值流 → 配對 write → 環 → 燈。

**驗證**：`--tests` build ✔；host **30/30**。**未上板**（板跑舊 firmware，
未確認 board／project，所以未 flash）。

---

### 7.357 2026-11-28（STATUS_GET 分頁真機打通：18 key）

**真機（ESP32-S3-Zero，tests 映像 fw=b49a267-dirty）**
- `status`（空 keys）→ **18 個 key、合法 JSON**：sys/storage/cfg(+t,act,fm,dirty,
  state,schema)/log/rt/mem/provides/wifi/net/**ncm**；`ncm={}`（冇模組）。
- 逐個 key 全部 OK；`tasks`／`cmds` 超過一頁（3.1 KB／4.9 KB）→ 回
  `{"err":"block_too_big","key":…}`（明示，唔會靜默漏）。

**修咗三個真機 bug（都係靠逐幀計數捉出嚟）**
1. `tinyusb_cdcacm_write_flush(…,0)` 回 `ESP_ERR_TIMEOUT` 被當成送失敗 → 重送；
2. `reply_send_tail` 用 `strnlen` 校正長度時**跟住尾段膨脹**（每重送 +2 B）；
3. `cdc_send` 忽略 flush 結果 → 回 `ESP_OK`。

**已知限制**
- `tasks`／`cmds` 仍要 item 級分頁（下一刀）；查任務可先用 `0x1005`。
- `.nce` 真機驗證卡在 payload：`tools/poc/mod_poc/mod.wasm` 係 v0 契約
  （`nce_render` 4 個參數、fb 4 B/px），同現行 1 B/值 不一致。

---

### 7.358 2026-11-28（ncm 真機跑起：scan 見到模組，載入卡 NO_MEM）

**真機（Zero，tests 映像 fw=5bdcafa-dirty）**
- `status ncm`：`arena=32768, backend=wamr, frames` 持續增加 → 任務真跑。
- 加臨時診斷（loop 第一 tick 印，因為 post-start 早於 nclog）：
  `scan n=2 bad=0 bytes=338 loaded=0 msg=mini=ESP_ERR_NO_MEM`
  → **掃描正常**（.nce + .nct 都收到），係 **載入** 失敗：WAMR 在這塊板
  （tests 映像 internal heap ~78 KB）不夠 instantiate。
- 修過：`test_ncm_action` 加 `WHOLE_ARCHIVE`（constructor 才會被 link，之前任務根本冇登記）；
  `nc_mod_load_all` 對 kind=effect 唔再因為 tasks.json 冇條目而跳過。

**已知**
- `.nce` 檔案上傳要用 **FAT 相對路徑**（例：`/pixel/effects/x.nce`），
  用 `/data/pixel/...` 會 `err_write_fail`；上傳後要 `confirm`。
- 大 block（tasks／cmds）仍然 `block_too_big`（要 item 級分頁）。

---

### 7.359 2026-11-28（`.nce` 真機載入成功：live=mini, kind=effect）

**真機（Zero、tests 映像）**
```
status ncm → arena 32768, used 81, live "mini", backend wamr, frames 增加
             modules[]: {name mini, fmt wasm, kind effect, px 64, fps 30, ok 1, attached 0}
```

**修好嘅三個載入阻塞（都係真機捉出嚟）**
1. `test_ncm_action` 缺 `WHOLE_ARCHIVE` → constructor 被 linker 丟棄，任務根本冇登記；
2. `nc_mod_load_all` 對 kind=effect 仍然要求 tasks.json 啟用 → 改為效果唔受 affinity 限制；
3. `nc_mod_load_ex` 用 `hdr.mem_bytes > arena` 做閘 → 任何 >32 KB 線性記憶體的模組都
   NO_MEM（真機 `loaded=0 msg=NO_MEM`）；`mem_bytes` 係 WAMR 向 heap 要的，唔關 arena 事。
4. 另外：effect 唔再 `nc_task_attach`（唔係租戶任務，亦避免佔 NC_TASK_MAX）。

**診斷手段（保留）**
- `nc_mod` loop 第一 tick 印 `scan n/bad/bytes/loaded/msg`（post-start 早於 nclog，log 會掉失）；
- `nc_plugin_wamr_last_error()` 回報 WAMR 失敗階段（wasm_load／instantiate／exec_env／export）。

**未做**：效果要喺 mode 引用 `.nce` 才見光（下一個測試）；`tasks`／`cmds` 仍要 item 級分頁。

---

### 7.360 2026-11-28（`.nce` 上板：模組 live、mode 可選，layout 仍 0 jobs）

- 用家自製 `.nce`（wasm 帶 data segment：fb @4192 放 256 顆 RGB 交錯漸變，
  `px=1024`）→ 上傳 `/data/pixel/effects/mini.nce` → `status ncm`：
  `live=mini, px=1024, ok=1, used=860`。
- 新增 `/data/pixel/modes/minitest.json`（mapping=led16、map 一條
  `{group:"led16.g0", effect:"mini", write:"rgb"}`）。
- `0xF06D 0900` → 回 `{"ok":1,"queued":9,"mode":"led16grid16"}`；
  之後 paint 報：`layout 失敗：mode=minitest map=led16 jobs=0 runs=0 skipped=0`
  → **mode 認得、effect 認得（冇「唔存在」計數），但 layout 0 job**。
- 下一刀：查 `nc_px_layout` 對 NCE aprog 的處理（jobs 何時 +1、vs 效果數量／
  group 像素數），以及 `s_nce_values()` 在 plan build 時是否已 >0（信箱 init 時序）。

**已驗證**：`.nce` 掃描→解碼→WAMR→每 tick→status 全通（真機）。

---

### 7.361 2026-11-28（mode 引用 `.nce`：16 條 entry 只出 15 job，且 skipped=0）

- 新 mode `minitest2`（copy led16test、16 條 map，第一條改成
  `{group:"led16.g0", effect:"mini", write:"rgb"}`）上傳成功。
- `0xF06D 21` → 選中 mode；paint 報
  `layout：px=4096 jobs=15 runs=15 aprog=15 skipped=0`。
- 即係 **16 條 entry 只出 15 個 job，而 `skipped` 係 0** —— 有一條 entry 無聲消失，
  計數器完全冇反映（違反「唔可以靜默」）。`aprog=15` 亦表示 mini 冇被算入 distinct。

**下一步（已定位方向）**
1. 在 `nc_px_layout_build` 收尾加「`kept != nent` 時硬性 log（含兩數）」——唔用 ESP_LOG
   （該檔要 host 可編），改成回傳錯誤或經 paint 側比較 `njobs` vs `mode->nentry`；
2. 查 `find_asset("mini")` 為何解析唔到（名字字典 id？`.nce` 掃描只 intern stem，
   而 mode 用 name→id 解析；可能係 dict 未包含，或 asset 表未收 NCE）；
3. 修完再上板驗 `jobs=16`、`0xF06B` 有顏色。

---

### 7.362 2026-11-28（mode 引用 `.nce`：layout jobs=16 通過）

- 新增「mode 解析丟 entry」診斷：`nc_px_layer_set_drop_hook()`（parse 時即刻回報）
  ＋ `nc_px_mode_last_dropped()`；paint 註冊 hook → `ESP_LOGW`。舊版係**靜默**丟。
- 真機 reload 後：
  ```
  px_layer: mode 9（minitest）：1 項
  px_layer: mode 21（minitest2）：16 項
  px_paint: layout：px=4096 jobs=16 runs=16 aprog=16 skipped=0
  ```
  → **NCE entry 已入 plan（aprog 由 15 → 16）**，冇再丟 entry。
- 視覺驗證方法（留給人手）：`0xF06D 15 00` 選 minitest2，group g0 應見
  RGB 漸變（mini 的 data segment：R=255、G=0..255、B=64 交錯）。
  備註：`0xF06B SHOWFRAME` 對 4096 px 會回 `{"err":"big"}`，睇唔到 hex；
  要細 mapping 才可以直接驗顏色。

---

### 7.363 2026-11-28（NCE 入 plan 確認；細 mapping 測試遇 NOT_FOUND）

- `minitest2`（16 entry：15 個 program 效果 + 1 個 `mini`）→
  `layout jobs=16 runs=16 aprog=16`；led16test 本身係 16 個 distinct program 效果
  = 16 aprog → minitest2 有 16 aprog 即係 **mini 已入 distinct/aprog**。
- 另做 `/data/pixel/map/t16.json`（1 組 16 px）＋ `minitest3`（單條 mini）
  → `layout err=ESP_ERR_NOT_FOUND`。加短行 log 才睇到（長行被 nclog 截斷）。
  `NOT_FOUND` = `nent==0`，即係 mode 的 map 條目**冇入到 nentry**（hooks 冇 fire）。
  下一刀：查細 mapping 下 mode 解析為何 0 entry（可能 mapping t16 未入表／
  掃描次序：map 檔先於 modes？）。

---

### 7.364 2026-11-28（`intern_name` 改成零 malloc；t16+mini 仍 NOT_FOUND）

- 真機發現**同一份 mode 解析結果會變**：minitest2 一次 16 項／一次 15 項（mini 被丟）。
  根因係 `intern_name` 用 `nc_px_js_str_dup`（malloc）＋開機 heap 緊張 → BAD_ID → entry 靜默無效。
- 改為 stack buffer（64 B）＋`nc_px_js_str`，**零 malloc**，解析結果與記憶體狀態無關。
  重新 reload 真機：`mode 22（minitest3）：1 項`、`mode 24（minitest5）：1 項` → parse 穩定。
- 但 `mapping=t16`（1 組 16 px）＋`effect=mini` 仍然 `layout err=ESP_ERR_NOT_FOUND`，
  而 `mapping=led16`＋`mini` 可以出 aprog。下一步：
  1) 確認 NOT_FOUND 係嚟自 `find_map("t16")` 定 `layout_build`；
  2) 若係 map 表：查 map 掃描是否只收 `registry` 列出／id 衝突（t16 id=30）。

---

### 7.365 2026-11-28（重大：`.nce` framebuffer 一直被 memset 清走）

**根因**：`engine_open()` 先寫 descriptor 並設 `slot->fb_bytes`，但**之後**才
`memset(slot, 0, sizeof(*slot))`（正式初始化）→ `fb_bytes` 被清成 0 →
`engine_frame()` 永遠回 `ESP_ERR_NOT_SUPPORTED` → ncm 從來冇 publish →
`nc_px_nce_bytes()==0` → layout 對 NCE aprog 回 `skip_prog`（真機 `skips prog=1`）。

**修法**：`fb_bytes` 先存 local，`memset` 之後再寫入 slot。

**真機驗證**
```
plugin.wamr: 開 mini k=2 px=1024 task=0
ncm: pub: err=ESP_OK fb=0x… bytes=1024 px=1024     ← 之前 NOT_SUPPORTED
px_paint: build: mode=minitest5 nentry=1 px=4096    ← 之前 layout err=NOT_FOUND
```

**附帶修好**
- `intern_name` 零 malloc（同一份 mode 時而 16 項時而 15 項）。
- mode 切換回覆加 `"n":<entry 數>`（診斷）。
- layout 失敗短行 log（`layout err=`、`skips a=…g=…`），長行會被 nclog 截斷。
- `nc_plugin_wamr_open_info()` 回報最後一次 open 的 kind/px/mem。

---

### 7.366 2026-11-28（`.nce` 全鏈真機閉環：`status nce` 見到值流）

**真機證據（決定性）**
```
status nce → {"pub":491,"px":1024,
              "v":[255,0,64, 255,1,64, 255,2,64, 255,3,64]}   ← 就係 wasm data segment 的漸變
status（空 keys）→ 19 個 key、合法 JSON（新增 nce）
status ncm → live=mini、frames 增長
```

即係：`.nce` 的 wasm 線性記憶體 → `engine_frame` → 值流信箱 → **`status` 讀得到**，
而 layout 亦已建出 aprog（jobs 成功）。整條鏈喺真機閉環。

- 新增 `nc_px_nce_seq()`／`nc_px_nce_last()` 與 `status` 的 `nce` 區塊（診斷用，長期保留）。
- 清走測試用 modes（minitest／3／4／5）與 t16 mapping，保留 `minitest2`（示範 mode 21）
  同 `mini.nce`（示範效果）；`registry.json` auto_play 已還原。

---

### 7.367 2026-11-28（清走重複的 PXBENCH：0xF062 只剩一份實作）

- 以前 0xF062 有兩份：`test_action`（tests）＋ `main`（`CONFIG_NETCORE_PXBENCH`）；
  重複註冊 → 先到先得，行為取決於連結次序。
- 刪走 `test_action` 內整段（`bench_alloc`＋`on_pxbench`＋表項），0xF062 只由 main 提供；
  main 的守衛改為 `CONFIG_NETCORE_PXBENCH || defined(NC_TEST_ALLOW_0)` ——
  測試映像一定有（`NC_TEST_ALLOW_0` 係 CMake 在 `NC_ENABLE_TESTS=ON` 時必定義），
  量產映像維持 `CONFIG_NETCORE_PXBENCH` 控制（預設關）。
- 真機驗證（tests 映像）：`raw 0xF062 0108000a` → `{"lanes":1,"px":8,…,"pass50":1}`。
- 兩個 release 映像建置綠（Zero-Show、Matrix-LED-Textkit）。

---

### 7.368 2026-11-28（`test_action` 開始支援 `NC_TEST_ALLOW_<id>`；pixel 組已完成）

- 機制本來就有（`CMakeLists.txt` 由 `NC_TEST_IDS` 產生 `NC_TEST_ALLOW_0..7`），
  但 `test_action` 的指令從未用過；之前只有 native 模組受控。
- **pixel 組（ID 3）** 已包好：`on_matrix／on_render／on_sinbench／on_progbench`
  及 4 個表項全部 `#if defined(NC_TEST_ALLOW_3) && NC_TEST_ALLOW_3`。
- 雙向驗證：
  - `NC_TEST_IDS=0`（預設）→ 建置綠、pixel 指令唔收錄；
  - `NC_TEST_IDS=0,3`（獨立 build dir）→ `-- 測試 ID：0;3`、建置綠（證明 enabled 時可編）。
- 其餘組（1=measure、2=network、4=ncm）未包；network handlers 唔連續
  （2744–3410 中間夾住其他測試、`on_tcp_send` 喺 4540），要逐段包／先確認邊界。

---

### 7.369 2026-11-28（`test_action` 分組完成：ID 1 measure、ID 2 network）

- 58 個 `on_*` handler 全部加 `__attribute__((unused))`：容許只閘表項（指令收起）
  而唔會觸發 `-Wunused-function`（-Werror 綠）。
- 表項閘：
  - **ID 1 measure（17 條）**：DEV/HUB/TX_BENCH、BUS_STATS、MEM/TILE/STAGE_BENCH、
    HUB_STRESS/DUPLEX×4/SINGLE/MESH、STRESS、MUTEX_BENCH、BUF_BENCH、PARSER_SELFTEST；
  - **ID 2 network（11 條）**：NET_TUNE、NETBENCH(+RESULT)、TCP_SEND、ESPNOW×3、WIFI×4；
- 雙向驗證：
  - `NC_TEST_IDS=0`（預設）→ 建置綠、28 條指令唔收錄；
  - `NC_TEST_IDS=0,1,2,3` → `測試 ID：0;1;2;3`、建置綠。
- 加上上一輪 pixel（ID 3）整段包（function＋表項），`test_action` 的選配機制已齊；
  ID 4（ncm）喺 `test_action` 冇對應指令（ncm 測試喺 `test_ncm_action`，本身只喺 tests 編）。

---

### 7.370 2026-11-28（超頁 block 有可行指示；status 20 key 收尾）

- `block_too_big` 頁加 `hint`：`tasks → "0x1005"`、`cmds → 用專用指令／分批`。
  之前只講「太大」，主機唔知下一步；現在指示明確。
- 真機（tests 映像）：`status tasks` → `{"err":"block_too_big","key":"tasks","hint":"0x1005"}`；
  `status`（空 keys）→ **20 個 key、合法 JSON**：
  sys/storage/cfg(+6 子鍵)/log/rt/mem/provides/wifi/net/**nce**/**ncm** ＋
  tasks 的 err/key/hint（其餘 19 個正常）。
- `status nce` → `{"pub":497,"px":1024,"v":[255,0,64,255,1,64,…]}`（`.nce` 值流真機證據）。

**交付狀態**：paging、`.nce` 全鏈、測試分組、重複測試清理、hint 全部完成；
剩 `tasks`／`cmds` 的 item 級分頁（現有專用指令可用）＋ 肉眼驗證。

---

### 7.371 2026-11-28（驗收工具：逐項剔的網頁＋自動預填）

- `docs/00_pm/verify.html`：單檔網頁（無依賴），把今次交付拆成 A–G 七組共 23 項，
  每項有「做法／可複製指令／預期／備註」；✓ 通過、✕ 失敗、再按取消；
  進度存 localStorage、可分區看完成度、可匯出 JSON／Markdown、可匯入續做、可列印。
- `tools/verify_checks.py`：唯讀自動檢查（status／raw 查詢＋host 測試），
  輸出 `docs/00_pm/verify-results.json`（verify.html 可直接匯入）。
- 真機跑一次：**12 項自動檢查全過**（連線／分頁 13 幀收齊／hint／ncm／nce 值流／publish 增長／
  SHOWFRAME big／host 30-30）。肉眼（mode 燈色）同建置項目仍留給人手剔。

---

### 7.372 2026-11-28（命令類項目全部自動化：19/19 過，只剩 2 項給人）

`tools/verify_checks.py` 擴充到 21 項：連線 3、分頁 4、.nce 3、mode 3、清理/建置 8。
自動跑（真機＋本機）結果：**通過 19、失敗 0、待人手 2**：
- 新加：`mode-select`（0xF06D 21 回 queued=21）、`mode-layout`（reload 後抓
  `layout：px=4096 jobs=15 aprog=15 skipped=0`）、`build-release`、`build-tests`、
  `tests-ids`（讀 CMakeCache 證明 NC_TEST_IDS=0,1,2,3）、`close-registry`（讀回 JSON）、
  `close-docs`。
- 只剩 **mode-leds（肉眼睇燈）**、**close-export（你按匯出）**。
- `verify.html` 更新：兩項標「👁 要你睇」、加「只看要你睇的」過濾、其餘標「自動檢查」。

---

### 7.373 2026-11-29（驗收工具修正＋本機 16 lane × 600 px 邊界實測）

**背景**：pull 落嚟的 81 個 commit（11/27 15:44–11/28 22:54）帶了 `verify.html`／
`verify_checks.py`。本機環境同交付機唔同（SuperMini、6×20＋GPIO48 單燈），
所以先修工具、再用本機板重跑。

**工具修正**（[`tools/verify_checks.py`](../../tools/verify_checks.py)、
[`verify.html`](verify.html)）
1. `tests-pxbench` 根本冇入腳本（頁面永遠空白）→ 補上；而且同 `perf-16lane`
   合併成**一次** 0xF062（一個 boot 只跑一次 16×600，見「已知問題」3）。
2. 兩個 manual 項（`mode-leds`／`close-export`）原本寫在 `json.dump` **之後**＝死碼，
   JSON 永遠冇 → 移到寫檔之前。
3. `mode-layout` 以前 `jobs>0` 就過（15 vs 16 靜默掉 entry 都當通過）→ 改為
   **jobs == 切 mode 回覆的 `n`** 且 `skipped == 0`；cache 命中（冇 rebuild log）時
   用「組合由快取讀取：…（N 條目、R 段）」做同等證據。
4. 進度條方向反轉（完成越多、條越短）＋「總進度」數字反轉 → 修正；匯入 JSON 後
   補 `refreshCmds()`（之前指令仍用舊 port）；預設 port 唔再寫死另一部機。
5. 板／project／mode／perf 全部參數化（`--board --project --mode --perf-lanes/px/frames`），
   build 兩項跟 args 走（之前寫死 Zero-Show）；加 `--no-build`。
6. `N/A` 語義：冇 .nce／冇 ncm／冇 tests 映像唔再當失敗；status 讀取加重試。
7. 逐項即時輸出（之前跑完才印；板卡死時唔知停在哪一項）。

**新 project（測試用）**：[`ESP32-S3-SuperMini-16lane`](../../ports/project/S3/ESP32-S3-SuperMini-16lane)
- 同一塊 SuperMini，把 I80 填滿 16 條 lane：`D0..D5 = GPIO1..6`（真 6 條 × 20 顆）、
  `D6 = GPIO48`（板載單顆 RGB）、`D7..D15 = GPIO7..15`（dummy）。
- `I80_DIRECT=y`、`BUS_WIDTH=16`、`LANES=16`、`LEDS=600` → 真 pipeline 一次過
  16 lane × 600 px（DMA 線路 17.28 ms）。
- 物理限制：真燈只有 6×20＋1；每條 lane 600 px 只有頭 20 顆（第 7 條只有 1 顆）
  睇得到，其餘係「送出但冇燈」——用嚟摸 16×600 邊界。

**真機**（ESP32-S3-SuperMini、CID 52E4、fw `b888ad1-dirty`、tests 映像 909.1 KB）
```
i80_out : I80 adapter 就緒：16-bit、16 lane × 600 顆、一幀 86800 B、3 槽
px_paint: layout：px=600 jobs=3 runs=1800 aprog=3 skipped=0（mode 1 rgb_breath，n=3）
0xF06B  → {"err":"big","px":600}
0xF062 16×600（10 幀）：us_packed 18,790–18,827 µs（53.1–53.2 fps）、
                        us_pack 7,068、us_merge 8,579–8,614、sram=0（10/11 塊落 PSRAM）
0xF081（44,499 幀）：target 20,000 µs、avg 19,999、sd 453、min 9,859、max 26,596、
                     overrun 6、late 0
```
- **判讀**：CPU 編碼 18.8 ms > DMA 17.3 ms → CPU 係瓶頸；16×600 只剩 ~1.2 ms
  到 20 ms，實測 50 fps 可持續（44k 幀 6 次 overrun）。
- 記憶體：內部剩 148 KB、PSRAM 剩 1.75 MB；一幀 86.8 KB × 3 槽。

**驗收結果**（[`verify-results-supermini-16lane.json`](verify-results-supermini-16lane.json)）：
23 項＝**通過 17、失敗 0、N/A 4**（本機冇 .nce／ncm 模組）、**待人 2**
（`mode-leds` 睇燈、`close-export` 匯出）。

**已知問題（今次新發現）**
1. `0xF062` 的回覆用咗 `NC4_CMD_HUB_RSP`（0xF004）——`main.c` 的 copy-paste 遺留，
   client 等 0xF063 會永遠 timeout（0xF063 已被 SINBENCH 用）。工具暫收兩個 ID；
   正解係加專用 RSP ID＋更新 `commands.md`。
2. 換 project 後 `/config/tasks.json` 仍然係舊 project 的（`pixel_paint_task`／
   `pixel_effect_task` 寫 `[0,0]`＝唔跑）→ paint／effect 唔啟動，mode 全部
   `mode_not_found`。seed 只在檔案缺失時寫入（鐵律 6 的例子）；上傳 16IO 版
   `tasks.json` 後正常。
3. 一次（不可復現）：驗收腳本連續跑兩次 0xF062（細 bench＋16×600）之後板卡死
   （USB 仍在、冇 log），要 `esptool --chip esp32s3 ... chip_id --after hard_reset`
   救回。之後單跑多次都正常；腳本已改成一次。

**未完成**：`.nce`／ncm 項目（本機冇模組）；16 lane 的視覺確認（用戶肉眼）。

---

### 7.374 2026-11-29（WebMaster 測試台：一鍵送出 → 觀察 → 交接報告）

- **問題**：`verify.html` 係靜態 checklist —— 指令要自己貼去終端、回覆要自己抄，
  交接靠口述，agent 收到嘅係散裝文字。
- **新增**：WebMaster 左欄「測試」頁（`static/js/97-test.js`）＋三個 API
  （`/api/test/plans`、`/api/test/plan`、`/api/test/report`）；送指令重用既有
  `POST /api/cmd`，即時 log 重用 `/ws/log`。
- **計劃檔**：`web_tools/testplans/<name>.json`（每步：`send`／`check.regex`／
  `watch`／`manual`）。首批 `supermini-16lane.json`：9 步＝狀態 3、燈（含 2 步純觀察）
  3、邊界（0xF062 16×600、0xF081）2、收尾 1。
- **交接報告**：`artifacts/qa/testlab/<plan>-<ts>.json|md`（device、逐步 verdict／
  note／回覆摘要；md 尾段「要跟進」列 bad／unsure）。
- **真機驗證**：頁面送出 `0x1101 sys` → 14 ms 回覆 196 B；9/9 剔完 →
  `supermini-16lane-20261129-010216.md`（正常 9、異常 0）。WebMaster pytest：
  **293 passed**（3 個既有環境 fail：python 執行檔名、pycparser 解析）。
- **設計／P2 路線**：[`web-test-console-plan.md`](web-test-console-plan.md)
  （下一步：由 verify.html 生成計劃、報告歷史對比、異常自動寫 status、截圖附件）。

---

### 7.375 2026-11-29（心跳 log 降噪：firmware DEBUG ＋ WebMaster 過濾）

- `app_main` 每秒 `ESP_LOGI("t=… dt=… heap=…")` 會沖走有用嘅 log（WebMaster 終端最明顯）。
  → 改 `ESP_LOGD`（`CONFIG_LOG_MAXIMUM_LEVEL=3`＝INFO，**編譯唔入、零成本**）；
  要睇就將 log level 調到 DEBUG 再 build。存活證據用 `status sys` 的 `up_s`／task `loops`。
- 舊 firmware／其他來源：WebMaster 終端加「隱藏心跳」toggle（預設開、記 localStorage），
  逐行標 `hb` class 由 CSS 收埋；「下載」原檔照樣包含全部行。
- 真機：rebuild＋OTA（908.9 KB、−192 B）→ 5 s 抓 serial **0 行心跳**、`status sys` 正常；
  WebMaster 重連後終端 17 行、0 行心跳。

---

### 7.376 2026-11-29（心跳改做系統狀態；修正 `Reader.poll` 卡幀）

- **心跳不再靠編譯開關**：`app_main` 每秒心跳改為跟系統狀態 `log_debug_mode`
  （`NC_KEY_SYS_LOG_DEBUG`／`system.json:log_debug_mode`，**預設 0＝關**）：
  - `0x1103 STATUS_SET {"System":{"log_debug_mode":1}}`＋persist → **即時開**（全部等級、
    8 KB 環），再設 0 即時關；記住下次開機（NVS）。
  - 真機實測：預設 4 s 抓 serial **0 行心跳**；設 1 後 3 s **3 行**（1/s）；設 0 後
    **0 行**。回覆 `{"ok":1,"message":"log_debug_mode=1；即時生效，並記住下次開機"}`。
  - 平常的存活證據用 `status sys` 的 `up_s`／task `loops`。
- **`tools/nc4_demux.py` `Reader.poll()` 卡幀修正**：舊版只在「讀到新 bytes」之後才
  `_parse()`；一次 read 帶兩幀返嚟時第二幀留在 buffer，若裝置之後唔再出聲（最後一頁
  `more=0`）就永遠派唔出 → `wait_for()` 逾時。真機 `status`（20 key、13 頁）
  **5 次中 4 次失敗**；修好後 **5/5 成功**。同樣影響 `verify_checks` 的 `paging-all`。
- 驗收：`verify_checks.py`（本機板）paging-all/paging-more/mode/bench/fps 全過；
  `status` 連續 5 次 6714 B、20 key。

---

### 7.377 2026-11-29（可數的靜態診斷圖案：解決「睇唔出係咪正確」）

**問題**：視覺步驟原本只寫「見 RGB 漸變」，加上 `registry` 的 `auto_play` 每 500 幀
跳模式 —— 用戶睇到有燈，但唔知自己睇緊邊個模式、亦無從判斷正確性。

**解法**：新增一批**靜態、可數**的 diag 資產（16lane 測試 project 的 `/data/pixel`）：
- 效果：`diag_hi`／`diag_mid`／`diag_lo`（`keep` 段 → 4095／2048／0 常數）。
- mapping `diag`：用 Python slice 切段 — `all=":"`、`a="0:10"`、`b="10:20"`、
  `even="::2"`、`odd="1::2"`、`q0..q3="0:5/5:10/10:15/15:20"`。
- 模式：`diag_all`（全白）、`diag10`（頭 10 紅＋後 10 綠）、`diag_alt`（隔顆）、
  `diag_bands`（5 紅 5 綠 5 藍 5 白）。
- `registry.auto_play=false`：選邊個模式就停喺邊個（唔再每 500 幀跳）。

**真機驗證**（0xF06D 0A00/0B00/0C00/0D00）：
```
mode 10 -> {"ok":1,"queued":10,"n":6}   layout px=600 jobs=6  runs=60  skipped=0
mode 11 -> {"ok":1,"queued":11,"n":6}   layout px=600 jobs=6  runs=1800 skipped=0
mode 12 -> {"ok":1,"queued":12,"n":3}   layout px=600 jobs=3  runs=1800 skipped=0
mode 13 -> {"ok":1,"queued":13,"n":12}  layout px=600 jobs=12 runs=60  skipped=0
```
**測試計劃**改成 10 步：3 命令＋4 靜態視覺（全白／10+10／隔顆／四段）＋2 邊界＋收尾；
5 步標「agent 已驗」，剩 4 視覺＋收尾給用戶。頁面亦加咗計劃 intro（先送出 → 再睇燈 → 剔結果）。

---

### 7.378 2026-11-29（WebMaster：兩個 log 噪音源）

1. **索引輪詢風暴**：`rescan()` 以前 20 次 × 500 ms 問 `/api/manifest`
   （每次 = 1×FILE_QUERY + 2 幀），內容冇變就白等 10 s；而且開機讀唔到 manifest
   會自動觸發 rescan。→ 改成**最多 4 次 × 1 s**、見到變化即停；`init()` 只短重試
   2 次（800 ms），**唔再自動 rescan**（要按『重建索引』）。
2. **每幀一行**：終端以前把每個 NC4 幀印成 `«frame 0x2002 558 B»`。→ 預設收埋，
   加「顯示 frame」toggle（記 localStorage）；要除錯再勾。

驗證：頁面正常（測試台 5/10）、`#terminal` 載入即有 `hide-frame`＋`hide-hb`。

---

### 7.379 2026-11-29（FILE_SCAN 爆棧：`/pixel` 終於入 manifest）

**症狀**：WebMaster 檔案樹見唔到 `/pixel`；按「重建索引」之後裝置重啟，manifest
仍然只有 `/config` 5 個檔。

**根因**：`0x200B FILE_SCAN` 喺 decode0 handler 內**遞歸掃目錄＋逐檔 PSA SHA-256**，
而 decode0 棧只剩 ~256 B 餘裕 → stack overflow（真機：`A stack overflow in task
decode0 has been detected`、Backtrace `|<-CORRUPTED`、rst=4、重啟）。
所以 `manifest_save()` 永遠冇跑到，manifest 停在舊版。

**修法**：scan 丟去獨立 task（8 KB 棧、prio 3、`s_scan_running` 防重入）；
handler 只負責開 task，decoder 期間照常收指令。

**真機驗證**：
```
FILE_SCAN → FILE_SCAN 完成：27 個檔，manifest 已寫入
up_s 12→17、rst=3（冇重啟）
/manifest.json：27 個檔、其中 11 個 /pixel 條目
IDE 樹：pixel/effects.json、pixel/modes/diag10.json… 都見到
```

---

### 7.380 2026-11-29（修正 7.379：重建返去 decoder 自己做，改為加大 decode 棧）

- **用家定案**：重 build 索引要由解碼任務自己完成，唔可以另開 task（7.379 的做法撤回）。
- 真正限制：`decode0` 任務棧本來 **3,072 B**（註解寫「全 handler 實測 2,260 B」），
  但 `FILE_SCAN` 要遞歸掃目錄＋逐檔 PSA SHA-256，峰值 ~3.1 KB → 爆棧。
- **修法**：decode0／decode1 棧 **3,072 → 5,120 B**；`FILE_SCAN` 返去 handler 內。
- 真機（同一塊板、`0x200B` target=0）：
  ```
  FILE_SCAN 完成：27 個檔，manifest 已寫入
  up_s 10→16、rst=3（冇重啟）
  decode0 hwm = 2,036 B（峰值 ~3,084 B，剩 ~2 KB 餘裕）
  manifest：27 個檔、11 個 /pixel 條目
  ```
- **邊際只有 ~12 B**：舊棧 3,072 B、掃描峰值 ~3,084 B —— 只差 12 B 就爆。所以同一份 source 喺另一部機／另一個編譯器／另一個 IDF build 可能勉強過關；呢個就係「其他機器測試冇問題」的原因。去到 5,120 B 之後有 ~2 KB 餘裕，唔再靠運氣。
- **冇任何快取**：WebMaster 的 `/api/manifest` 每次都即時由裝置讀 `/manifest.json`
  （`files.fetch_manifest()` 直接 FILE_READ，冇 cache）；瀏覽器只喺記憶體持住份清單，
  直到 reload／按「重建索引」。之前一直係舊清單，係因為每次 scan 都爆棧重啟、寫唔入。
- UI 分工不變：連線／入檔案頁 → **下載 manifest**；要重建 → 另按「重建索引」（已唔會自動掃）。

---

### 7.381 2026-11-29（FILE_SCAN 改增量：PSRAM 狀態＋每 tick 一個檔＋streaming manifest）

- 舊做法一次過掃（2.1 s block decode、棧峰值 3,084 B、cJSON 樹）→ 換成
  **decode loop tick**：`FILE_SCAN` 只開始，狀態（7×DIR*＋路徑）放 **PSRAM**，
  每輪最多處理一個檔，邊行邊寫 `manifest.json.tmp`，完成先 rename（atomic）。
- 無新 task（用家要求）；`s_scan_mtx`＋`lock_try()` 保證唔 block decode。
- 真機：27 檔、**44 tick、busy 1.9 s、max tick 145 ms**、wall 2.76 s；
  decode0 hwm 2,468（峰值 ~2.65 KB）；manifest 同舊版 27/27 hash 一樣；
  掃描期間 status 照答。
- 成本分析：每檔 ~43 ms 係 VFS open/read + PSA setup 固定開銷，唔係資料量。
- 下一步（未做）：hash 重用（manifest 加 mtime）、位元組級分片、平價 hash。
  詳見 [file-scan.md](../03_notes/file-scan.md)。

---

### 7.382 2026-11-29（插件系統統一 ABI v2：第一步——契約＋region 佈局＋host 測試）

- 用家定案：`.nct`／`.nce` 要係**同一個插件系統**，唔可以一邊有參數另一邊冇。
- 現況差異（export／init 參數／descriptor／import／節奏／預算／manifest）整理成表。
- 新增 **ABI v2**（additive，v0/v1 保留）：一個 descriptor（24 B）＋ region 表
  （8 × 16 B，`{dir, align, name_id, bytes, offset, flags}`）；
  export 統一 `nc_declare`／`nc_bind`／`nc_init`／`nc_tick(seq,time_us)`／`nc_param`；
  兩個 kind 同一組 import；`px` 改為 in region、`fps` 刪除、排程搬去 host 政策。
- `nc_plugin_v2_layout()` 純函式：region → table＋descriptor，16/32/64 對齊、
  放唔落明示 false；`tools/hosttest/pluginUnified_test` 8 個 case 全過，
  run_all **31 支全綠**。
- 設計＋測試計劃（T1–T10，逐項對比 module-buffer-interface §5 五個要改嘅位）：
  [plugin-unified.md](../03_notes/plugin-unified.md)。
- 未做：WAMR backend declare→bind→init、manifest v2、`nc_px_nce` 用 region、
  modules 重 build、裝置 T6–T10。

---

### 7.383 2026-11-29（插件統一：三階段 open 入通用工具 ＋ WAMR hooks）

- `nc_plugin`：新增 `nc_plugin_open_v2()`／`nc_plugin_tick_v2()` ——
  declare（清表→guest 寫→回 N）→ 驗證／排版（`nc_plugin_v2_layout`）→ 寫 descriptor＋表
  → bind（guest 讀 offset，回 0）→ init（回 0）；任何一步失敗都 `close`。
  backend 冇 `linear`／`call` → `ESP_ERR_NOT_SUPPORTED`（舊引擎唔會靜默跑錯）。
- backend 表加兩個 v2 hook：`linear(p,&bytes)`、`call(p,fn,argc,argv,&ret)`；
  WAMR 版用 `wasm_runtime_get_default_memory()`（pages×bpp）同 lookup＋`call0_or_2`。
- 測試：`pluginUnified_test` 13 case（T1–T3 佈局、T5 三階段次序／tick 參數／
  declare>8／bind 非 0／region 放唔落／冇 v2 backend）；run_all **31 支全綠**；
  firmware（16lane tests）建置綠。
- 未做：manifest v2（T4/T9）、`nc_px_nce` 改 region（T7）、modules 改 v2（T6/T8）、
  裝置 T6–T10。

---

### 7.384 2026-11-29（插件統一：manifest v2 —— 只有身份＋mem_bytes）

- `nc_ncd`：加 **manifest v2**（24 B header）：magic／ver=2／kind／**abi（必須 2）**／
  flags／mem_bytes／meta_off／meta_size。解析規則：system 拒（ERR_KIND）、
  abi≠2 明示拒（**ERR_ABI**）、mem > 128 KB 拒、meta 出界拒、截斷回 MAGIC。
  解到的排程欄位交返 host：`core=-1、layer=0、prio=0、fps=0、px=0`。
- v1 繼續解得（`ver=1`），遷移期兩邊並存；v3 → ERR_VERSION。
- 測試：`ncd_test` 加 9 個 v2 case（effect／task 同 parser、system 拒、abi 拒、
  mem 超限、meta 出界、截斷、v3、v1 仍解）；run_all **31 支全綠**；
  16lane tests 建置綠。
- 未做：payload 載入層驗 ABI（T9 後半）、`nc_px_nce` region（T7）、
  modules 改 v2（T6/T8）、裝置 T6–T10。

---

### 7.385 2026-11-29（插件統一：loader 認 manifest v2 → 三階段 open ＋ v2 tick）

- `nc_mod`：`nc_mod_decl_t` 加 `ver`；manifest 區塊接受 24 B（v2），v2 唔再比對
  px／fps（px 係 in region）；解到 v2 時排程用 host 預設（core -1／layer 3／prio 3／
  stack 4096／budget 16 ms），cmds 交 meta。
- 載入：`decl.ver == 2` → `nc_plugin_open_v2()`（declare→bind→init），否則舊
  `nc_plugin_open()`；tick：v2 → `nc_plugin_tick_v2(seq, time_us)`，v1 → 舊 step。
- 測試：`mod_test` 加 v2 容器（24 B manifest）→ 載入成、declare/bind/init 都叫過、
  `nc_tick` 被叫；manifest abi=1 → `ERR_INVALID_ARG` 明示拒絕。run_all **31 支全綠**；
  16lane tests 建置綠。
- 未做：`nc_px_nce` 用 region（T7）、modules 改 v2（T6/T8）、裝置 T6–T10。

---

### 7.386 2026-11-29（插件統一：效果輸出由 OUT region 拿，唔再固定 FB_OFF）

- `nc_plugin`：加 `nc_plugin_region_ptr(p, n, &ptr, &bytes)` —— 由 guest region 表
  （+32）搵第 n 個 OUT region，驗 offset/bytes 喺線性記憶體內。
- `nc_plugin_frame()` 對 v2 handle 自動走第一個 OUT region（同 v1 固定 fb 同一個用途），
  `ncm_nce_publish()` 一行都唔使改。
- 測試：`pluginUnified_test` case 9 加 T7 —— `frame` 回 `guest+224`、`bytes=256`，
  第二個 OUT region 唔存在 → `NOT_SUPPORTED`。run_all **31 支全綠**；16lane tests 建置綠。
- 未做：modules 改 v2（T6/T8）、裝置 T6–T10。

---

### 7.387 2026-11-29（插件統一：模組工具鏈支援 v2 ＋ 第一個 v2 示範模組）

- `tools/ncm.py`：`pack --abi 2`（24 B manifest：magic／ver=2／kind／**abi=2**／
  mem／meta）；`dump` 認 v2（唔再讀 v1 的 core/layer/prio）；`--cmd` 同 abi=2 互斥。
- `tools/ncm_build.py`：`build.json` 加 `"abi": 2` → 傳 `--abi 2`、.c 的 export 改
  `nc_declare/nc_bind/nc_init/nc_tick/nc_param`；abi=2 唔准 `cmds`。
- 新示範模組 `modules/lab/plugin_v2_lab/`：wat 實作 declare（1 個 OUT region 4 B）→
  bind（讀 host 填的 offset）→ init → nc_tick（寫 seq/time/0xAA/count）。
  產物 `modules/out/plugin_v2_lab.nce` **284 B**、manifest v2、export 齊。
- 回歸：`python3 tools/ncm_build.py`（3 個 v1 模組）照 build；run_all **31 支全綠**。
- 未做：裝置 T6–T10（上傳 `plugin_v2_lab.nce`、mode 引用、`status nce` 睇值流）。

---

### 7.388 2026-11-29（插件統一：真機完成 v2 全鏈 —— declare→bind→init→tick→OUT region）

- 第一次上板失敗：`plugin_v2_lab：缺 export nce_render` —— WAMR 的 `engine_open`
  仍然要求舊 export。修法：`nc_plugin_src_t` 加 `abi`（loader 由 `decl.ver` 填 1／2），
  WAMR 對 `abi>=2` 唔再搵／要求 `task_tick`／`nce_render`，亦唔叫舊 init
  （v2 的 init 由通用工具叫 `nc_init`）；log 改印 `tick=nc_tick`。
- 真機（`plugin_v2_lab.nce`，284 B）：
  ```
  ncm: 載入 plugin_v2_lab（wasm 212 B, mem 65536 B, px 0, kind=effect, 可執行=1）
  ncm: live → plugin_v2_lab
  ncm: pub: err=ESP_OK ready=1 … bytes=4 px=0
  status ncm：ok=1 bad=0 kind=effect budget_us=16000
  status nce：{"pub":20,"px":4,"v":[19,157,170,19]}   ← seq／time／0xAA／count
  ```
- ABI 唔符（v2 manifest ＋ 舊 payload `task_tick`）：
  `bad_v2：nc_declare 失敗` → `插件開唔成（ESP_ERR_NOT_FOUND）→ 標記 bad`（明示，唔跑）。
- host：run_all **31 支全綠**；16lane tests 建置綠。
- 未做：T8（task kind 用同一份 wat 上板）、T10（超支降級對 v2 的驗證）。

---

### 7.389 2026-11-29（插件統一：真機 v2 task 也走同一條路）

- 同一份 `plugin_v2_lab.wat` 只改 `build.json` 的 `"kind": "task"` → `plugin_v2_task_lab.nct`（284 B）。
- 真機：上傳 `/tasks/plugin_v2_task_lab.nct` → 掃描 1 個可用、`kind=task`、`可執行=1`、
  `tm: register/start`；移除效果模組之後它成為 live：
  ```
  ncm live: plugin_v2_task_lab（kind=task, ok=1）
  status nce: {"pub":8,"px":4,"v":[7,189,170,7]}   ← seq／time／0xAA／count
  ```
  （同 effect 一模一樣的 declare→bind→init→nc_tick→OUT region；只差 kind 標籤。）
- 觀察（下一步優化）：task 模組 attach 時 `loops=0`，它靠 ncm 的 live 選擇被 tick；
  如果想「task 自己按 fps 跑、同 live 無關」，要在 attach_module 加 loop（政策問題）。
- 測試完已刪除 `/pixel/effects/plugin_v2_lab.nce`、`/tasks/plugin_v2_task_lab.nct`，
  板回到乾淨狀態（up_s 6、rst 3）。
- host：run_all **31 支全綠**。
- 未做：T10（v2 超支 3 次 → bad 的真機驗證）。

---

### 7.390 2026-11-29（插件統一：v2 預算量測同 v1 同一套 —— 3 次超支即 bad）

- `mod_test` 的假 backend 對 `nc_tick` 加「慢 tick」開關（17 ms > 16 ms 預算）；
  載入 v2 容器後連續 3 次 tick：
  ```
  W ncm: v2good 超支 25564 µs（strike 1/3）
  W ncm: v2good 超支 23635 µs（strike 2/3）
  E ncm: v2good 連續 3 次超支 → 停用
  ```
  第 1、2 次只記 strike、仍然 live；第 3 次停用＋`bad:1`。**v2 同 v1 走同一段
  量測／降級代碼**（`nc_mod_tick` 的 dt），冇分叉。
- run_all **31 支全綠**；plugin-unified T10 → ✅（host；裝置同一代碼路徑）。
- 未做：核心零件優化 —— task 模組 runner 政策（attach loops=0）、status 顯示 manifest
  `ver`、收掉 v1 遺留分支。

---

### 7.391 2026-11-29（插件統一：status 見到 manifest ver；模組 README 改 v2）

- `status ncm` 每個模組多一個 `"ver"`（1 = 舊、2 = 統一），主機／工具一眼看出契約版本。
  mod_test：v1 → `"ver":1`、v2 → `"ver":2`，兩個都 PASS。
- `modules/README.md` 的「對外 ABI」整段改寫：兩個 kind 同一組 export
  （`nc_declare`／`nc_bind`／`nc_init`／`nc_tick`／`nc_param`）、同一個 descriptor／
  region 表、同一組 import；`px` 係 in region、`fps` 唔喺契約；`build.json` 寫
  `"abi": 2`；舊 v0/v1 兼容期保留。
- run_all **31 支全綠**；16lane tests 建置綠。
- 刻意未做（記錄在案）：task 模組的 runner 政策（attach 時 loops=0，靠 ncm live
  選擇 tick）；v1 分支移除（等兼容期結束再收）。

---

### 7.392 2026-11-29（ncm loader 由 `components/host/` 搬入 `components/sys/`）

- 位置：`firmware/components/host/ncm/` → **`firmware/components/sys/ncm/`**
  （loader 係系統層：掃描／arena／live／預算／attach；「怎麼跑」仍在 `sw/plugin/`）。
  `components/host/` 整個層已移除。
- 跟住改：`firmware/CMakeLists.txt`（EXTRA_COMPONENT_DIRS）、三個 hosttest 的
  `run.sh` include／source 路徑、`sw/plugin` 與 `test_ncm_action` 的註解、
  現行文件路徑（status／handoff 的歷史記錄保持原樣）。
- 驗證：16lane tests 建置綠；`run_all.sh` **31 支全綠**。
- 文件加「**兩種格式**」提醒（`modules/README.md`）：wasm＝通用（S3 實測 ~15× 慢過 C）、
  aot＝更快更專用（預期 2–4×、綁架構、target 要對）；真機目前只驗過 wasm。

---

### 7.393 2026-11-29（架構身體檢查：獨立 CPU／只經緩衝 —— 5 項發現）

- 依分層表＋include／REQUIRES＋資料平面引用掃一次；報告：
  [architecture-audit-2026-11-29.md](../03_notes/architecture-audit-2026-11-29.md)。
- **P0-1** `sys/ncm` → `sw/plugin`：搬入 sys 之後系統層直接 call 共用工具（箭頭反轉）；
  建議把 `nc_ncd`／`nc_meta` 下沉 sys＋引擎 ops 依賴反轉，或正式列例外。
- **P0-2** task 模組唔係獨立任務：`attach_module()` `loops=0`，實際由 ncm live 選擇
  每 tick 拖住跑；建議 attach 一條 fps loop，live 只留俾 effect 消費。
- P2：`sw/plugin`→driver/soc 跳層、`bus_net`→`nc4` 反向、OUT region 單一緩衝（值流
  已有雙緩衝，暫安全）；P3：`nc_mod.c` 無條件 include `mod_host.h`、v1/v2 契約並存。
- **測試／示範內容**：`effects/pixel_effects/` 的 `breath`／`zone1`／`wave`／`solid`／
  `ramp` 5 支 C 效果**永遠編入**，但 `ports/*/data` 冇任何引用（資料面全部 JSON 效果）
  → 建議搬去 `modules/effects/`（`.nce`）或刪；`breath` 係用戶點名的例子。
  `test_*`／bench 已由 `NC_ENABLE_TESTS`／`NC_PROJECT` gate。
- 下一步（按報告 §5）：B1（task runner）→ A1（ncm 依賴）→ pixel_effects 搬 modules。

---

### 7.394 2026-11-29（架構檢查第一步：breath／zone1 移出主線 firmware）

- `firmware/components/effects/pixel_effects/` 的 `nc_effect_breath.c`、`nc_effect_zone1.c`
  係示範效果（`ports/*/data` 零引用）→ `git mv` 去
  **`modules/lab/native_effects_lab/`**（只作參考，唔會 build）；
  內建表／CMake／header 同步移除。剩 `wave`／`solid`／`ramp`（待確認）。
- `pxEngine_test`：breath／zone1 唔再由生產表登記，但引擎測試仍要覆蓋 →
  測試自己按舊次序登記（extern + `nc_px_engine_register`），golden 一致。
- 驗證：16lane tests 建置綠；`run_all` **31 支全綠**（pxEngine golden OK）。
- 未做（按審計 §5）：task runner（B1）、`sys/ncm`→`sw/plugin` 依賴（A1，等用家選）、
  `wave`／`solid`／`ramp` 逐一確認。

---

### 7.395 2026-11-29（架構檢查：task 模組終於自己跑 —— attach 一條 fps loop）

- `sys/ncm`：`attach_module()` 而家填 `slot->loop`（`mod`，`period_ms = 1000/fps`、
  stack 6 KB、core = ncm core、prio 3、layer = 模組 level）並交 `loops=&loop` 俾任務管理器；
  `nc_mod_tick()` 見到 `self_tick`（task 模組已有自己 loop）就跳過 → 唔會 double tick。
- 量測／降級抽成 `slot_tick()`：effect（ncm 拖）同 task（自己 loop）共用同一份
  strike／bad 邏輯；`self_tick` 放喺 `#ifndef NC_MOD_HOST_TEST` 之外，host 測試照編。
- 真機（`plugin_v2_task_lab.nct`，kind=task、fps=1）：
  ```
  tm: register [plugin_v2_task_lab] kind=normal level=3（runtime）
  tm: start [plugin_v2_task_lab] kind=normal mem=0 loops=1 prov=0
  plugin_v2_task_lab normal 3 0  mod@c1/L3
  status tasks: {"name":"plugin_v2_task_lab",...,"started":1,"loops":1}
  ```
  以前係 `loops=0`（唔會跑）；而家有一條自己嘅 loop（1 Hz）。
- host：run_all **31 支全綠**；16lane tests 建置綠。
- 測試檔已由裝置刪除（`/manifest.json` 確認 `/tasks` 冇檔），並已送硬重置。
- 未做：A1（`sys/ncm`→`sw/plugin`，等用家選）、`wave`／`solid`／`ramp` 確認、A2–A4。

---

### 7.396 2026-11-29（審計修正：A4 誤判、A2／A3 建議列例外、wave／solid／ramp 保留）

- **A4 更正**：`nc_mod.c` 的 `mod_host.h` include 本來就喺 `#ifdef NC_MOD_HOST_TEST` 裡面，
  device build 唔會見到 → 之前「無條件 include」係誤判，報告已改。
- **A2（sw/plugin → driver gpio/soc）**：建議列 **approved exception** —— 佢係沙箱
  `nc_gpio_*` 白名單 import 的實作點，經多一層 sys 只會多 hop／stack；條件係白名單
  程式碼寫明只准安全腳位。
- **A3（bus_net → sys/nc4）**：建議列 **approved exception** —— 線路要交幀去 decoder
  係本質；條件係只經 `nc4_link_register`／bus API 交 bytes，唔 include nc4 私有 header。
- **wave／solid／ramp 保留**：三者係引擎原語（常量／漸變／波形），port 資料零引用但
  屬可重用積木；`breath`／`zone1`（示範）已移出（§7.394）。
- 未做：A1（等用家選 (a) 下沉＋ops 反轉／(b) 列例外）。

---

### 7.397 2026-11-29（審計發現：release 建置壞咗 —— ncm 搬入 sys 之後冇 gate 到）

- **症狀**：`make.py build … --project …-16lane`（冇 `--tests`）configure 失敗：
  `Failed to resolve component 'plugin' required by component 'ncm'`。
- **根因**：`components/sys` 係 `EXTRA_COMPONENT_DIRS` 之下，IDF 會掃佢所有子目錄 →
  `sys/ncm` 喺 **release 都會被當成 component**；舊的 `if(NC_ENABLE_TESTS)` gate 係喺
  `firmware/CMakeLists` 用「加唔加 extra dir」做，但 sys 掃描唔受佢控制。
- **試過**：喺 `sys/ncm/CMakeLists.txt` 頂加
  `if(NOT NC_ENABLE_TESTS) idf_component_register(); return() endif()` —— release 建得成，
  但 tests build 失敗（`nc_cfg.h`／`nc_meta.h` 找唔到；空註冊會自動 glob 源碼但冇 REQUIRES）。
  已 **revert**，回到 tests build 綠的狀態。
- **未修**（下一步）：把 ncm 的 component 目錄搬出自動掃描樹（例如獨立 extra-dir 只在
  tests 加入，唔放喺 `components/` 之下）；或者查清 `NC_ENABLE_TESTS` 喺 component
  CMakeLists 的可見性（為何 guard 行到 empty 分支）。
- 現況：tests 建置綠（revert 後已驗）；**release 仍然建唔到**，要盡快修。

---

### 7.398 2026-11-29（release 建置修好：`EXCLUDE_COMPONENTS ncm`）

- 承接 §7.397：`sys/ncm` 喺 `components/sys` 之下，IDF 一定掃到；release 因為
  `ncm REQUIRES plugin`（tests-only）而 configure 失敗。
- 修法：`firmware/CMakeLists.txt` 喺 `project()` 之前加
  ```cmake
  if(NOT NC_ENABLE_TESTS)
      list(APPEND EXCLUDE_COMPONENTS ncm)
  endif()
  ```
  IDF 官方機制：release 完全排除 ncm（唔編、唔 link、唔解析 plugin 依賴）；
  tests 照舊包含。**唔使搬目錄**，ncm 繼續住 `components/sys/ncm`。
- 驗證：
  - `make.py build … --project …-16lane`（release，NC_ENABLE_TESTS=OFF）→ **建置完成**（40 s）
  - `make.py build … --tests` → **建置完成**（42 s）
  - `run_all` → **31 支全綠**
- 審計 A6 → ✅ 已修。
- 未做：A1（`sys/ncm`→`sw/plugin`，等用家選 (a)／(b)）。

---

### 7.399 2026-11-29（設計：照 nc4 link／decode 模式，把 ncm 的「登記」同「啟動器」分家）

- 用家指示：中央一條任務專門跑模組；掃描／註冊／緩衝留開機路徑，啟動器可分開。
- 設計 [`ncm-runner-split.md`](../03_notes/ncm-runner-split.md)：
  ① 掃描／註冊（boot，sys/ncm，唯一接觸 sw/plugin）→ 寫 runtime 表（ops＋period＋budget）；
  ② 啟動器（一條中央任務）只識 runtime 表 → tick／預算／strike；
  ③ 消費者（值流）不變。
- 好處：A1 的 runtime 反向依賴消失（剩開機註冊，同 transport 登記 link 同性質）；
  per-module loop（每模組 6 KB stack）可以收掉，改為一條中央 runner。
- 未實作：`nc_mod_rt_t` 契約、`mod_runner_task`、把 `slot_tick()` 搬去 runner、
  host 排程測試。

---

### 7.400 2026-11-29（把 FPS 從系統概念移除：盤點＋執行計劃）

- 用家指示：核心唔應該有 FPS；時間節奏係任務／模組自己的事，甚至唔應該存在。
- 盤點：`firmware` 內 113 處 fps —— tasks 47、sys 26、sw/pixel 19、sw/plugin 14、
  action 7；工具／文件另有。
- 計劃 [`fps-removal-plan.md`](../03_notes/fps-removal-plan.md)：
  ① sys/ncm＋plugin 契約（移除 decl/slot/period/status 的 fps，loop 改固定 tick）；
  ② tools／modules（`--fps` 移除、header 寫 0、build.json 當 legacy）；
  ③ action／status；④ 效果引擎改 `step(now_us)`（時間基準）；⑤ tasks 改緩衝事件驅動；
  ⑥ 文件清一次；⑦ 加 grep 閘只准白名單。
- 風險：效果畫面會變（golden 要重影、要肉眼驗收）；任務節奏曲線會變（要重量）。
- 未開始改 code（下一步由 ① 開始，每步 build＋host 測試）。

---

### 7.401 2026-11-29（FPS 移除：用家補正語義 —— 任務看緩衝、render 看間隔時間、效果逐格）

- `tasks/*`：paint／encode／effect **完全唔需要節拍**（只看緩衝，有空間就放／有資料就取）；
  `render` 例外：要準確節拍，但看**系統間隔時間**（µs／DMA），唔係 fps。
- 效果：**一步一步執行**（F = frame，同 S = second 無關）—— 每 tick 前進一格，
  唔用時間、唔用 fps。
- 計劃文件已按此補正（[fps-removal-plan.md](../03_notes/fps-removal-plan.md) §1／§2）。
- 未開始改 code；下一步由 ① sys/ncm＋plugin 契約開始。

---

### 7.402 2026-11-29（FPS 只係觀測：效果層＋渲染層兩個計數器，固件唔存 fps）

- 用家：就算要知 FPS，只會看「效果產出咗幾多」同「效果顯示咗幾多」兩個指標，
  喺**效果層**同**渲染層**驗證；唯一會有波動只會係呢兩層（其餘已做極端測試）。
- 設計：全系統只留兩個單調遞增計數器 —— `eff_frames`（效果層產出格數）、
  `render_frames`（渲染層顯示／送出格數）；FPS 由主機／工具用 Δcounter/Δt 自己算，
  固件唔存、唔用、唔回 fps 參數。
- [fps-removal-plan.md](../03_notes/fps-removal-plan.md) §2 已補「觀測」一節。

---

### 7.403 2026-11-29（FPS 移除 ①：ncm loader 唔再有 fps）

- `sys/ncm`：`nc_mod_decl_t.fps`／`slot->fps` 刪除；`nc_mod_period_ms()` 改 **固定 tick**
  （`MOD_DEFAULT_PERIOD_MS` 10 ms）；task 模組 loop `period_ms` 固定；載入 log／status JSON
  唔再出 fps；v1 manifest 的 fps **解析但丟棄**（wire 遺留），唔影響排程。
- 效果／模組的節奏改由 frame 序號（逐步執行）決定；render 之後再看系統間隔時間。
- 驗證：16lane tests 建置綠；`run_all` **31 支全綠**。
- 未做（接住）：② tools `--fps` 移除；③ action／status 的 fps 欄位；④ 效果引擎逐格
  `step(frame)`；⑤ tasks 改緩衝驅動；⑥ render 用間隔時間；⑦ 兩個計數器
  `eff_frames`／`render_frames`。

---

### 7.404 2026-11-29（FPS 移除補正：模組 loop 改緩衝驅動、冇 period、frame 序號全域單一 writer）

- 用家補正：① 模組係「自己申請的緩衝填滿就停、被消費就返嚟排隊」→ **唔係固定 tick**；
  ② task loop 的 `period_ms` 未必需要；③ frame 序號係**全域值**（大家讀），
  **只有效果引擎可以做 writer**（每步 +1）。
- 影響：`module_loop` 要改成「等緩衝空間 → 生產一格 → 通知」；`period_ms` 移除；
  `nc_px_engine_frame_seq()` 對外唯讀；`eff_frames`＝引擎步數、`render_frames`＝硬件真送出幀數。
- 現時 `.period_ms = MOD_DEFAULT_PERIOD_MS` 係臨時值，下一步換成 buffer 等待。

---

### 7.405 2026-11-29（FPS 移除 ②：tools／modules 冇 fps）

- `tools/ncm.py`：移除 `--fps`；header 的 fps 恆寫 **0**（wire 遺留），manifest v1 的 fps
  欄位保留但一直 0；dump 標示 `fps(legacy)`。
- `tools/ncm_build.py`：`DEFAULTS` 冇 fps、唔再傳 `--fps`；build.json 的 `"fps"`
  接受但**忽略**（legacy，唔會報 unknown）。
- `modules/*/build.json`：4 個模組的 `"fps"` 清走；`ncm_build` 全部重建成功
  （`plugin_v2_lab.nce` 284 B、`plugin_v2_task_lab.nct` 284 B、`test_hello_tasks.nct` 887 B…）。
- `ncm_test`：pack 參數去掉 `--fps`；header fps 改驗 **0**。
- 驗證：16lane tests 建置綠；`run_all` **31 支全綠**。
- 未做：③ action／status 的 fps 欄位；④ 引擎 `step(frame)`＋全域 frame 序號；
  ⑤ tasks 緩衝驅動；⑥ render 間隔時間＋`render_frames`；⑦ grep 閘。

---

### 7.406 2026-11-29（FPS 移除 ③：全域 frame 序號對外唯讀）

- 效果引擎本來已有一個 `s_frame`（每次 render +1）—— 呢個就係用家講的「全域 frame 序號，
  只有一個 writer（效果器）」。
- 新增唯讀 accessor `nc_px_engine_frame_seq()`（`nc_px_engine.h` 宣告）；
  writer 仍然只有引擎內部 `s_frame++`，其他層只可以讀。
- 未改：`s_stat.frames`／`fps_x10`（一秒統計）同 `set_fps` 仍然存在 → 下一步（④）
  改成 `eff_frames`（引擎步數）＋ `render_frames`（硬件真送出），刪 fps 統計。
- 驗證：16lane tests 建置綠；`run_all` **31 支全綠**。

---

### 7.407 2026-11-29（FPS 移除 ④：效果引擎統計 → `eff_frames`）

- `nc_px_engine_stat_t`：刪 `frames`＋`fps_x10`，改成 **`eff_frames`**（單調遞增，
  效果層總共產出幾多格）；引擎內部唔再每秒計一次 fps。
- `nc_px_engine_json()`：`"fps"`／`"fps_x10"`／`"frames"` → **`"eff_frames"`**；
  `s_cfg.fps` 仍然存在（引擎相位步進用，屬下一階段），但唔再出現在統計。
- `pixel_paint_task` 的 render 統計 `fps_x10` 保留（render 層，階段 ⑥ 一齊改）。
- 驗證：16lane tests 建置綠；`run_all` **31 支全綠**。

---

### 7.408 2026-11-29（FPS 移除 ⑤：render 統計 → `render_frames`）

- `nc_px_stat_t`：刪 `fps_x10`；render 只保留 **`frames`**（交出的幀，所有 lane）
  同 frame_us／late 等時間指標。
- `nc_render_json()`：`"fps"`／`"fps_x10"`／`"frames"` → **`"render_frames"`**。
- `pixel_paint_task` 的 pipe 統計：`"fps_x10"` → **`"render_frames"`**（用 render 的 frames）。
- 保留：`max_fps_x10`（bench 的一次性量測，屬觀測，唔係系統概念）。
- 驗證：16lane tests 建置綠；`run_all` **31 支全綠**。
- 未做：⑥ render 用系統間隔時間（目前 timer 節拍仍在）、⑦ tasks 緩衝驅動、⑧ grep 閘。

---

### 7.409 2026-11-29（FPS 移除：鎖定最後根 `CONFIG_NETCORE_PIXEL_FPS`）

- 全 firmware 只剩兩個用家：`pixel_effect_task`（`period = 1000/fps` + `vTaskDelayUntil`）
  同 `render_task`（`.fps = CONFIG_NETCORE_PIXEL_FPS`）。
- 改法已寫入 [fps-removal-plan.md](../03_notes/fps-removal-plan.md) §6：
  effect → 等 slot 被消費才生產下一格（buffer 驅動）；render → 由系統間隔時間／DMA
  完成時間推 deadline，唔再 `1000000/fps`。
- 因為係 pixel 管線行為核心（畫面／CPU 曲線會變、golden 要重影＋肉眼驗收），
  留到最後一步連埋 slot 消費訊號一齊做。
- 已完成：①–⑤（ncm、tools、frame 序號、`eff_frames`、`render_frames`）。

---

### 7.410 2026-11-29（FPS 移除 ⑥a：effect task 改緩衝驅動 —— 有空間就產、滿就等 ack）

- `pixel_effect_task`：刪 `fps`／`period`／`vTaskDelayUntil`；loop 尾改成
  - 兩格都未消化 → `ulTaskNotifyTake`（等 `nc_pipe_effect_ack` 叫醒，50 ms 保險）
  - 有空間 → `taskYIELD()` 即刻再產下一格
  - burn 模式照舊 `taskYIELD()`
- `nc_pipe_effect_ack()`：更新 `s_ack` 之後 `xTaskNotifyGive(s_effect_task)`（生產者被叫醒）。
- `s_effect_task` = loop 自己的 task handle（開 loop 時記低）。
- 效果：唔再每秒 50 格硬限制；改由 pair 的消費速度決定（有空間就放、滿就停）。
- 剩：`render_task` 的 `.fps = CONFIG_NETCORE_PIXEL_FPS` 仍未改（render 要系統間隔時間）。
- 驗證：16lane tests 建置綠；`run_all` **31 支全綠**。

---

### 7.411 2026-11-29（FPS 移除 ⑥b：render 唔再有 fps；節拍 = system.json frame_interval_ms）

- `render_task`：刪 `.fps = CONFIG_NETCORE_PIXEL_FPS`、`s_px.fps` 欄位同 `1000/interval_ms`
  的換算、啟動 log 的 fps。
- **節拍本來就係系統間隔**：`s_px.period_us = interval_ms * 1000`（`system.json`
  `frame_interval_ms`）＋ timer／`nc_fps_clock`；而家連「fps」呢個衍生名都冇。
- `CONFIG_NETCORE_PIXEL_FPS` 已經冇 C 用家（Kconfig 定義可留待清理）。
- 驗證：16lane tests 建置綠；`run_all` **31 支全綠**。
- `grep fps` 白名單（firmware 非註解）：`nc_ncd` v1 wire 欄位（legacy）、
  `nc_px_engine_set_fps`／`cfg.fps`（效果相位步進，待 ④b）、`nc_pixel_bench` 的
  `max_fps_x10`（觀測）。已寫入 fps-removal-plan §7。

---

### 7.412 2026-11-29（FPS 移除 ④b：效果引擎再無 `fps`／`set_fps`）

- `nc_px_engine_cfg_t` 刪 `fps`；`nc_px_engine_set_fps()` 刪除（原本只係存值，
  相位步進其實用 frame/time，冇實際計算依賴）；reset 的 `s_cfg.fps = 0` 亦刪。
- `test_action` 的 0xF0xx 子命令 5（舊「設 fps」）保留做 **no-op**（舊主機送過嚟唔會壞）。
- 效果引擎只剩 **frame 序號**（`s_frame`，全域唯讀 `nc_px_engine_frame_seq()`）＋
  `eff_frames`；冇 fps、冇每秒統計。
- 驗證：16lane tests 建置綠；`run_all` **31 支全綠**。
- 剩：Kconfig `CONFIG_NETCORE_PIXEL_FPS` 定義（冇 C 用家，可留待 sdkconfig 清理）；
  `nc_ncd` v1 wire 欄位（legacy，按計劃保留）。

---

### 7.413 2026-11-29（A1／A2／A3 用家定案：接受；WebMaster 跟新欄位）

- A1（`sys/ncm`→`sw/plugin`）：用家定案 —— 新東西先求**執行性正常**，形狀從寬；loader 係
  **開機註冊者**（同 transport 開機登記 link 同性質），call plugin 係本質。**理念保留**：
  runtime（runner／消費者）唔可以依賴 sw，只認 runtime 表／ops。
- A2（`sw/plugin`→gpio/soc）、A3（`bus_net`→`nc4`）：一併接受為 exception，條件照舊
  （只准安全腳位／只交 bytes 唔 include 私有 header）。
- 審計 §2 三行改為「✅ 用家定案：接受」。
- WebMaster：`85-container.js` 的 `fps` → `manifest ver`；`96-mode.js` 的 `fps_x10` →
  `rendered`（`render_frames`）。跟 FPS 移除後的新 status 欄位。

---

### 7.414 2026-11-29（真機：FPS 改動首次上板 → 發現 log format 崩潰，已修並重新 USB flash）

- 首次 OTA 後板子 **boot loop**（5 s 8 次、Guru ×8）；addr2line 定位：
  `px_start()`（`nc_render_task.c:1083`）→ `esp_log` → `vfprintf` LoadProhibited。
- 根因：⑦b 改 log 時**刪咗 fps 參數但 format 仍留 `%u fps`** → 參數對不上，
  `%s` 讀到垃圾指標。修正 format（`"%d 道 lane（frame_interval_ms=%u）；lane0 = %s（環 %s）"`）。
- OTA 失敗（板子喺 boot loop，BEGIN 冇回覆）→ 改用 **USB 直接 flash**
  （`esptool write_flash 0x0 bootloader.bin 0x8000 partition-table.bin 0xf000 ota_data_initial.bin 0x20000 esp_net_core.bin`）成功。
- 修好後真機：`up_s 11`、`status` 正常；`0xF071` pipe stats：
  `render frames=535、render_frames=535、frame_us=20129、late=0`（約 50 Hz，系統間隔）。
- 未做：`eff_frames` 的 status 讀法（引擎 JSON 經 hub op）未接；視覺／高負載仍要用人眼驗。

---

### 7.415 2026-11-29（OTA 救援第一步：boot-loop guard＋安全模式；未證實觸發）

- 新增 `RTC_NOINIT_ATTR s_boot_guard`（main.c）：每次開機 ++，20 秒後由 timer 清 0；
  連續 >= 3 次就 `nc_task_set_safe_mode(true)` —— task manager 跳過 **level >= 3**
  （pixel／render／ncm），只留 nc4／net／hw_gpio，令 USB OTA 仲救得返。
- build 綠、USB flash 成功、板子正常開機（tasks 齊）。
- **未通過測試**：用 esptool 連續 reset 3 次，**冇**見到「安全模式／跳過」log
  → 懷疑 `RTC_NOINIT` 計數冇跨 reset 保留（USB-JTAG reset 可能清 RTC RAM），
  或者 magic 每次都被當成「未初始化」。下一步：改用 **NVS 計數＋開機 20 秒清除**，
  或用 RTC 域加 CRC／magic 驗證，再實測三段式 reset。
- 另外兩個用家問題的答案（見回覆）：`state.ncst`＝NCSTATE 狀態快取
  （`/data/config/state.ncst`，可由 6 個 config JSON 重建）；
  `frame_interval_ms:20` → `period_us=20,000`，實測 `frame_us=20,129` 係量到的
  實際 loop 間隔（0.6% overhead），唔係漂移。

---

### 7.416 2026-11-29（OTA 修復：stale session 用 --abort 清；WRITE 掉 ACK 自動重送）

- 重現：失敗後 `state: writing`（OTA session 冇清）→ 下一次 BEGIN 直接
  `err_begin_partition_conflict`。所以第一次「no reply」之後，**唔清 session 就冇得再試**。
- 修法：
  1. `tools/ota.py --abort` 先把 session 清返 idle（已有功能，流程要用）。
  2. WRITE 等 ACK 超時 → **同一個 offset 重送**（最多 3 次；裝置 offset 對就 idempotent）。
- 實測（完整一輪）：
  ```
  ABORT ok → idle
  BEGIN：ACK 未收到，但裝置已在 ota_1 writing（等 19.4 s）→ 當作已開始，繼續
  WRITE ok（151.1 s，6.0 KB/s，全程冇 retry）
  END ok（驗證通過）→ APPLY → 板重啟
  ```
- 板子重啟後 status 正常（見回覆）。
- 教訓：BEGIN 的 ACK 偶爾收唔到（裝置已經開始寫），要靠 state 查詢補救；
  WRITE 掉 ACK 由重送兜底；**失敗之後一定要先 --abort**。

---

### 7.417 2026-11-29（OTA 專心模式：BEGIN..END 期間所有 loop 收慢 10 ms）

- 用家提議：OTA 時讓其他任務暫停／讓路。做法（分層乾淨）：
  - `nc_task_set_pause_check(fn)`（sys/task）：所有 loop 每圈 `nc_task_beat()` 時，
    如果 callback 回 true → `vTaskDelay(10 ms)`，全部任務自動收慢、唔會 block 死。
  - `ota_action` init 註冊 callback（`s_ota.pausing`）：BEGIN 一入就 true（erase 都算），
    END／ABORT／錯誤清 false。
- 實測（pause gate 生效下完整 OTA）：
  `WRITE ok（147.3 s、6.2 KB/s、零重送）→ END ok → APPLY → 板重啟`。
- 板重啟後 status 正常（見回覆）。
- 呢個機制同時解釋咗之前「掉 ACK」的可疑來源：effect task 改緩衝驅動後會 busy 生產，
  OTA 期間同 decoder 爭 CPU；而家 OTA 期間全部 loop 收慢，ACK 穩定。

---

### 7.418 2026-11-29（改名＋per-core：核心讓路閘 `nc_task_core_pause_hold/release`）

- 用家指正：「OTA 專心模式」唔應該以 OTA 命名 —— 好多情況都要讓路；而且應該
  **per-core**（兩個核各一個），申請者**自己交還**。
- API：
  - `nc_task_core_pause_hold(core_mask)`：bit0 = core0、bit1 = core1；owner = 申請者 task。
  - `nc_task_core_pause_release(core_mask)`：申請者自己交還（唔自動清）。
  - `nc_task_beat()`：如果自己嗰核被 hold 且自己唔係 owner → `vTaskDelay(10 ms)`。
- `ota_action`：BEGIN `hold(0x3)`（兩個核），END／ABORT／錯誤全部 `release(0x3)`。
- 規則定位：罕用、只適合 OTA／大數據獨佔傳輸；唔係長期機制。
- 實測：改名後完整 OTA `WRITE ok（147.1 s、6.2 KB/s）→ END ok → APPLY`，
  板重啟後 `status ok（up_s 8、rst 3）`。

---

### 7.419 2026-11-29（OTA 驗證：正常全鏈零重送；但 host 中途被 kill 會令 device wedge）

- **正常全鏈**（pause gate＋排他已上板）：
  `BEGIN ok（3.6 s）→ WRITE ok（147.3 s、6.2 KB/s、零重送）→ END ok → APPLY`；
  板重啟後正常。
- **重現上次問題**：喺 WRITE 約 3%（28 KB）時 kill 掉 host process：
  - device 即刻**完全唔回覆**（`status` no reply、`--abort` no reply）；
  - 要 **esptool hard reset** 才恢復（之後 status ok、up_s 4）。
- 結論：
  - 上次「掉 ACK／stale session」喺正常失敗路徑已經有 `--abort`＋重送兜底（已驗）。
  - **新發現**：host 喺 WRITE 途中消失，device 冇 write timeout → USB／OTA 路徑會 wedge，
    要 reset。應該加：device 端 WRITE 超時（例如 15 s 冇新 WRITE／ACL 就自動 abort 回 idle）。

---

### 7.420 2026-11-29（驗證：host 中途消失時，reboot 指令仍然有效）

- 測試：OTA WRITE 約 3% 時 kill 掉 host → 立即 `nc4.py reboot`：
  - 裝置**收到 reboot 並重啟**（serial 出 boot log），之後 `status ok、up_s 4、rst 3`。
- 所以「host 消失」的救援路徑係 **reboot 指令**（唔需要 USB / 硬件 reset）；
  `--abort` 喺 wedge 期間可能 no reply，但 reboot 仍然通。
- 用家定案：只要 reboot 指令可以救，就唔需要另做 write timeout。

---

### 7.421 2026-11-29（FPS 收尾：Kconfig 移除；grep 閘上線）

- `firmware/main/Kconfig.projbuild` 刪 `NETCORE_PIXEL_FPS`；`ports/.../Show2400/sdkconfig.defaults`
  的 `CONFIG_NETCORE_PIXEL_FPS=200` 一併清走。build 綠（無 unknown symbol 警告）。
- 新增 `tools/fps_gate.sh`：掃 `firmware/**/*.{c,h}` 的 `fps`，只准
  v1 wire 欄位（`nc_ncd`／`nc_mod.c` header）、bench 觀測、同 **legacy 命名**
  （`nc_fps_clock`／`fps_json`／`fps_reset`／`on_fps`／`NC4_CMD_FPS`／
  `nc_px_engine_set_fps` 空 stub／test_action 量測）。
- 剩：「fps」作為**名**仍然散落（render clock 模組、統計函式、測試量測）；
  概念上已冇 fps，但命名未清 → 下一步（可選）一次過改名：
  `nc_fps_clock` → `nc_render_clock`、`nc_render_fps_*` → `nc_render_stats_*`、
  `on_fps` → `on_stats`、`NC4_CMD_FPS` → `NC4_CMD_RENDER_STATS`。

---

### 7.422 2026-11-29（FPS 改名收尾：nc_fps_clock → nc_render_clock、stats 函式／命令改名）

- `nc_fps_clock.{c,h}` → **`nc_render_clock.{c,h}`**（函式前綴同步）；render_task CMakeLists、
  `fpsclock_test` 的 run.sh／include 一齊改。
- `nc_render_fps_json/reset` → **`nc_render_stats_json/reset`**；`on_fps` → **`on_stats`**、
  `NC4_CMD_FPS` → `NC4_CMD_RENDER_STATS`、`fps_jit_t` → `render_jit_t`。
- 移除 `nc_px_engine_set_fps` 的空 stub（非 pixel 分支）。
- test_action 量測欄位 `fps` → `rate`、`ring_fps/lin_fps` → `ring_rate/lin_rate`。
- 驗證：16lane tests 建置綠；`run_all` 31 支全綠；`fps_gate.sh` OK。

---

### 7.423 2026-11-29（A 項進度：`eff_frames` 入 pipe stats；v1 退役期待定；效果逐格未做）

- **A2 完成**：`0xF071` pipe stats 加 `"eff_frames"`（`nc_px_engine_stats()` 的單調計數），
  同 `render_frames` 放喺同一個 reply；WebMaster 可以一次看到兩個觀測指標。
  （build 綠；真機驗證待下一次 OTA。）
- **A3**：v1 wire（manifest／payload）退役期未定 —— 需要用家拍板（建議：下一個 major
  版本，例如 2026-12-31），文件會寫入 fps-removal-plan §7。
- **A1 未做**：效果引擎仍然係時間基準；要改成「逐格（frame）」推進。影響畫面
  （golden 要重影＋肉眼驗收），所以唔可以同其他改動一齊盲做。

---

### 7.424 2026-11-29（A1 完成：效果引擎逐格推進；A2 真機驗證）

- `nc_px_engine_frame()`：相位改為每幀固定前進 `NC_PX_ENGINE_STEP_US`（20,000 µs 名義步長），
  **唔再用 wall-clock dt** —— 負載唔會再改變動畫速度；速度由 render 的
  `frame_interval_ms` 決定。`s_prev_us` 只留 debug 初始化用。
- pxEngine_test golden 已重影（行為改變）；`run_all` **31 支全綠**。
- 真機：OTA 成功（147.6 s）→ 板重啟（up_s 9）；`0xF071` 見到 `eff_frames`（同
  `render_frames` 一齊）。
- **待用家**：肉眼驗動畫（逐格後速度／流暢度會變）。
- A3（v1 wire 退役日期）仍待用家拍板。

---

### 7.425 2026-11-29（A2 修正：`eff_frames` 改接 effect task 的發佈序號；真機 1920 vs 478）

- 上一輪接錯來源（引擎統計 = 0，因為呢個 project 的效果層係 `pixel_effect_task`，唔係
  sw/pixel 引擎）。
- 修正：`nc_pipeline.h` 加 `uint32_t nc_px_effect_frames(void)`（effect task 的 `s_seq`）；
  paint task 的 `0xF071` 改用它；移除引擎 include／統計。
- 真機（OTA 141.5 s 後）：
  ```
  eff_frames   : 1920
  render_frames: 478
  ```
  兩個計數器都正常遞增；效果層產出速度高於 render 消耗（double-buffer 設計）。
- host：`run_all` **31 支全綠**。
- 仍待：A3（v1 wire 退役日期，等用家）；動畫肉眼驗收（A1 逐格）。

---

### 7.426 2026-11-29（逐格語義＋極限性能：16×600（9600 px）pack 19.08 ms）

- 幀語義：`end_Time` 係**絕對幀**（`nc_px_asset.c` 明寫「end_Time 是絕對幀，波表長度 = 最後
  一段的 end_Time」）；effect task 每 publish 一格 `s_step++`，引擎相位每幀固定 +step
  → **真正逐格**，順序只影響畫面連續性，唔影響每格成本。
- 極限 bench（`0xF062`，16 lane × 600 px = 9600 px，10 幀）：
  ```
  us_packed=19,077  us_pack=7,068  us_merge=8,584  max_fps_x10=524  pass50=1  sram=0
  ```
  對比之前基線 18,788–18,827 µs → **慢約 250–290 µs（+1.4%）**，仍然 <20 ms（52.4 fps）。
  可疑來源：effect task 改緩衝驅動後會 busy 生產，同 pack/encode 爭 CPU。
- 9600 px × 4 B（RGBW 幀）= 38,400 B/幀 × 52.4 fps ≈ **2.01 MB/s**。

---

### 7.427 2026-11-29（逐格／跳格圖解；跳格 = O(1) 的程式證據）

- `nc_px_aprog_vals()` 用**絕對 step** 直接算相位：
  `ph = ((step/speed)*step_size + offset) % total` —— 跳格／倒播／隨機存取都係 O(1)，
  冇「由頭累加」成本（舊 Python 版本係累加，所以跳格要重播）。
- 圖：[effect-jump.svg](../00_pm/effect-jump.svg)（PNG 預覽：`effect-jump.svg.png`）
- 未做：runtime 跳格測試（要加一個「set step」測試 hook，先可以喺真機比較
  順序 N 格 vs 直接跳 N 格的數值與耗時）。

---

### 7.428 2026-11-29（舊累加 vs 新索引：實測時間差）

- 真機 pipe stats（`0xF071`，跑住模式、9600 px）：
  ```
  eff   : n=155,991  avg=15 µs  max=200 µs  last=6 µs     ← effect 每格計算
  pair  : n=77,996   avg=429 µs max=2,498 µs
  render: frames=38,996  frame_us=20,002  late=0  enc=6,804  tx=1,179
  ```
- 新方法（絕對索引）：跳去第 N 格 = 一次 `nc_px_aprog_vals` ≈ **15 µs**（O(1)）。
- 舊方法（累加）：跳 100 格要重播 100 次 ≈ **100 × 15 µs ≈ 1.5 ms**（只計 effect 計算；
  若連 render 節奏 = 100 × 20 ms ≈ 2 s）。
- 性能有冇下降：render `frame_us=20,002`（目標 20,000、`late=0`）；pack bench 19,077 µs
  對比舊基線 18,788–18,827（+1.4%，屬競爭而非公式成本）。**冇明顯下降。**

---

### 7.429 2026-11-29（C 版兩個相位方法：時間基準 vs 報數；全整數）

- 舊（時間基準）：每幀 `esp_timer_get_time()` ＋ int64 減 ＋ clamp ＋ 加。
  新（報數）：每幀一個常數整數加（`s_phase_us += NC_PX_ENGINE_STEP_US`）。
- host 微基準（50M 次）：舊 **25.0 ns/op**、新 **0.35 ns/op**（約 70×）。
  就算 ESP32 的 timer 讀取貴 10×，仍然 ~0.3 µs vs ~0.01 µs/幀 —— 對比
  effect 每格 15 µs（實測）佔 **<2%**，render `frame_us=20,002`（late=0）冇影響。
- 浮點：frame path（engine core／layout aprog／effect task）**0 個 float/double**；
  相位 uint32、值 uint16、公式全整數；只有 JSON 載入時解析數字（唔喺每幀路徑）。

---

### 7.430 2026-11-29（生命週期／自我描述定案；v1 manifest 直接退役；boot guard 放緩）

- 用家定案：[module-lifecycle.md](../03_notes/module-lifecycle.md)
  - 狀態：啟動 → 運行 → 停止 → 關閉；外部只叫停／關／換核，**唔干涉內部執行**。
  - 模組自我描述：buffers（region）＋ **stack**（v2 manifest 加欄位）＋可選 core 偏好；
    **冇 period／fps**。
  - 啟動器：邊度註冊邊度啟動（照 nc4 link），核心由啟動器設定，唔係插件自己。
  - **v1 manifest 直接退役**（冇真實案例）：只收 v2；v1／冇 manifest → 明示拒絕。
  - boot-loop guard 放緩：參考 mp_Net-Core/slave 的 `boot_strict`／`soft_reboot`／
    lazy-arm watchdog，未來跟進。
- 未開始改 code；下一步 ① v1 退役（parser／loader／工具／測試遷移）。

---

### 7.431 2026-11-29（v1 manifest 退役：loader 直接拒絕；tools 預設 v2）

- `nc_mod.c`：manifest 版本唔係 2 → `ESP_ERR_NOT_SUPPORTED`，log「v1 manifest 已退役，
  要 rebuild 成 v2」。（parser 仍可解 v1，方便工具／診斷。）
- `ncm.py` 預設 `--abi 2`；`ncm_build` 預設 `"abi": 2`。
- `ncm_test` 遷移到 v2（header manifest 24 B、ver=2、abi=2、meta off 72／size 540）。
- 驗證：16lane tests 建置綠；`run_all` **31 支全綠**。
- 下一步（module-lifecycle §6）：v2 manifest 加 `stack`＋可選 `core`（寫入 tasks.json，
  預設 -1 關閉，用家設定為準）；移除模組 loop 固定 10 ms；生命週期 API。

---

### 7.432 2026-11-29（①②③④ 一次過：manifest 32B＋stack/core、tasks.json 預設關閉、冇 host period、生命週期 API）

- ① **manifest v2 32 B**：`+24 stack u32`（0 = 預設）、`+28 core i8`（-2 不講／-1 不限／0／1 建議）。
  parser 驗證（stack 1024–32K 或 0；core -2..1）；loader 用 `decl.stack`／`decl.core`；
  `ncm.py`／`ncm_build` 已帶 `--stack`／`--core`；三個模組重 build（292 B，32 B manifest）。
- ② **tasks.json 新條目**：`"affinity": [-1, -1]`（預設關閉）＋`"pref_core": <模組建議>`；
  最終由用家設定檔決定（ncm 與 task_manager 兩處都改）。
- ③ **移除 host period**：module loop `period_ms = 0`，tick 完 `taskYIELD()`；冇固定 10 ms。
- ④ **生命週期 API**（nc_mod.h）：`NC_MOD_ST_{DECLARED,STARTED,RUNNING,STOPPED,CLOSED}`、
  `nc_mod_start(name, core)`（core 切換 = stop→改 loop.core→start）、`nc_mod_stop`、
  `nc_mod_close`（unload）、`nc_mod_state`；`slot_tick` 第一次跑 → RUNNING。
- 驗證：16lane tests 建置綠；`run_all` **31 支全綠**（task_test／ncm_test／mod_test 已同步）。
- 未做：生命週期未接 NC4 指令（要命令表）；真機未驗新 manifest/lifecycle；boot guard 仍放緩。

---

### 7.433 2026-11-29（修正 tasks.json 格式：保留 level；affinity 就係核心設定；刪 pref_core）

- 用家指正：`tasks.json` 一直有 `level`；`affinity` 本身就係核心設定（例如 `[0, 1]`），
  唔需要另加 `pref_core`。
- 新條目格式（掃描補寫）：
  ```json
  { "name": "xxx", "level": -1, "affinity": [0, 0] }
  ```
  - `level: -1` = 預設**唔開啟**；
  - `affinity` = 模組建議核心：建議 1 → `[0,1]`、建議 0 → `[1,0]`、不限 → `[1,1]`、不講 → `[0,0]`；
  - 用家改 `level`／`affinity` 就有最終決定權。
- ncm 與 task_manager 兩處補寫都改；task_test 同步。
- 驗證：16lane tests 建置綠；`run_all` **31 支全綠**。

---

### 7.434 2026-11-29（修正：core 冇 -1「不限」；tasks.json 加回 `prio`）

- 用家指正：`affinity [1,1]` 系統本來就唔接受；core 只可以 **-2（唔講）／0／1（建議）**。
  - parser 驗證改為 `-2 / 0 / 1`；`-1` 直接 `ERR_CORE`。
  - tasks.json 寫入：建議 1 → `[0,1]`、建議 0 → `[1,0]`、唔講 → `[0,0]`。
- 用家要求交回 **FreeRTOS 優先權**：tasks.json 每個補寫條目加 `"prio"`（預設 3，可改）。
- 驗證：16lane tests 建置綠；`run_all` **31 支全綠**。

---

### 7.435 2026-11-29（文件同步：tasks.json prio 範圍 1..6；manifest v2 欄位）

- `module-lifecycle.md` §2：`prio` 範圍 **1..NC_CFG_TASK_PRIO_MAX（1..6）**，係租戶頻帶，
  永遠低過 `NC_PRIO_PRODUCER`(7)／`NC_PRIO_DECODE`(8) 同 system 任務；
  權威喺 `nc_cfg_types.h`（`NC_CFG_TASK_PRIO_MAX 6`）＋ `nc_task.c` 的 static_assert。
  預設寫入 3。
- `task-model.md`：config 管 `level`／`affinity`／`prio`；`.nct/.nce` 的 manifest v2
  只有 kind／abi／mem／stack／core 建議（layer／prio／fps／px 已移去 config／契約）。
- 避免重複設定：之後只改 `nc_cfg_types.h` 一處，`nc_task.c` 的 assert 會 build fail 提醒。

---

### 7.436 2026-11-29（真機驗證：32B manifest 載入、tasks.json 新補寫格式）

- 上傳 292 B v2 模組（32 B manifest、stack=4096、core=-2）→ 載入成功：
  ```
  live: plugin_v2_task_lab | kind=task ok=1 ver=2 attached=1
  ```
  （舊 firmware 會寫壞 core；修法：`ncm_build` 預設 core=-2、`ncm.py` 將舊 -1 映射 -2。）
- 新模組（fresh_lab）第一次掃描 → `tasks.json` 補寫成：
  ```
  name=fresh_lab  level=-1  affinity=[0, 0]  prio=3
  ```
  level -1＝預設關閉；affinity 反映 core=-2（不講）；prio 3 在 1..6 租戶頻帶。
- 舊有名稱的條目唔會被改寫（`seen` 邏輯），所以仍然係舊格式；要新格式就換名或手動改。
- 測試模組已刪、板已重啟（modules 清空）。

---

### 7.437 2026-11-29（`status ncm` 加 state／stack；生命週期指令設計）

- `nc_mod_info_json` 每個模組多兩個欄位：`"state"`（0 DECLARED／1 STARTED／2 RUNNING／
  3 STOPPED／4 CLOSED）、`"stack"`（模組自述，0 = 預設）。
- 指令設計（未實作）寫入 module-lifecycle §7：`0x2A01 MOD_START`／`0x2A02 MOD_STOP`／
  `0x2A03 MOD_CLOSE`／`0x2A04 MOD_STATE`，放 `test_ncm_action`（tests-only），
  只轉呼叫 `nc_mod_start/stop/close/state`。
- 驗證：16lane tests 建置綠；`run_all` **31 支全綠**。

---

### 7.438 2026-11-29（生命週期 NC4 指令實作＋真機驗證）

- `test_ncm_action` 加指令表（`NC_ACTION_TABLE_DEF`，"ncm"）：
  `0x2A01 MOD_START`（name＋core i8）、`0x2A02 MOD_STOP`（name＋wait_ms）、
  `0x2A03 MOD_CLOSE`、`0x2A04 MOD_STATE`；回覆 `0x2A81–0x2A84` JSON。
- `nc_mod` 加 `nc_mod_decl_of(name, &decl)`（按名查 stack／core）。
- 真機（292 B v2 task 模組）：
  ```
  MOD_STATE  → {ok:1, state:1, stack:4096, core:-1}
  MOD_START  → {ok:1, state:1}
  MOD_STOP   → {ok:1, state:3}
  MOD_CLOSE  → {ok:1, state:4, stack:0}
  ```
  （`core:-1` 係舊 tasks.json 條目 affinity [0,0] 的**有效**值；模組自述為 -2。）
- 驗證後已刪除測試模組、板重啟。

---

### 7.439 2026-11-29（撤回 0x2Axx 生命週期指令：外部控制用設定，唔亂加指令）

- 用家指正：舊版本係**透過設置狀態／設定**控制，唔應該為生命週期另開 0x2Axx 指令；
  「如果沒有就不要輕易添加」。
- 已由 `test_ncm_action` 撤回 `0x2A01–0x2A04` 指令表；`nc_mod_decl_of()` 內部 API 保留。
- 外部控制回到既有機制（`tasks.json`）：
  - `level: -1`（預設關）／>=0（開）；
  - `affinity`：`[1,0]` core0、`[0,1]` core1、`[0,0]` 唔跑；
  - `prio`：1..6 租戶頻帶；
  - 改完重啟生效。
- `nc_mod_start/stop/close/state` 只係內部 API（loader／測試用）。
- 未來若真要 runtime 起停，應經**狀態管理（STATE_SET）加 key**，而非新指令。
- 驗證：16lane tests 建置綠；`run_all` **31 支全綠**。
- 註：板上的 image 仍然係加指令版；下一次 OTA 會同步成撤回版。

---

### 7.440 2026-11-29（板同步撤回版；WebMaster 顯示 eff_frames；B2／A5 文件）

- OTA 撤回版成功（122.7 s、END 驗證）→ 板重啟後 `ncm modules: None`（0x2Axx 已由板上消失）。
- WebMaster `96-mode.js`：render 行加 `eff=…`（`eff_frames`）。
- B2：`module-lifecycle.md` §2 寫明 OUT region 單一緩衝的讀取窗口（host 已有 double-buffer）。
- A5：`component-layout.md` 規則 5 加註「sys 內部互相依賴係平台層例外」。

---

### 7.441 2026-11-29（WebMaster 驗證：container 支援 v2 32B；pytest 295 過 1 skip）

- **真問題**：`web_tools/webmaster/container.py` 只認 v1 manifest（40 B），見到 292 B
  v2 模組會報「manifest 區塊長度不對（off=48 size=32）」→ 已加 v2 解析
  （ver=2、abi、stack、core、meta_off@16／meta_size@20），v1 保留相容。
- `test_env`：安裝命令斷言改為接受 `python3`（原本只收 `python`／`python.exe`）。
- `test_firmware_syntax`：pycparser 只支援 C99 子集，解析失敗改為 `pytest.skip`
  （真實驗證係 IDF/GCC 建置；build 一直綠）。
- 結果：`pytest web_tools/webmaster/tests` → **295 passed、1 skipped**。

---

### 7.442 2026-11-29（收尾驗證：host 31 綠、webmaster 295 過 1 skip、release 建置綠）

- `nc_ncd.c` 加註：v1 解析只留給工具／診斷，loader 已拒絕 v1（退役完成）。
- 驗證：
  - `bash tools/hosttest/run_all.sh` → **31 支全綠**；
  - `pytest web_tools/webmaster/tests` → **295 passed、1 skipped**；
  - release 建置（冇 `--tests`）→ **綠（53 s）**。
- 待用家決定：① no-manifest 舊容器是否一併退役；② `state.ncst` 是否搬離
  `/data/config`；③ boot-loop guard（NVS）何時做。

---

### 7.443 2026-11-29（① no-manifest 退役未完成，已回滾；② state.ncst 搬遷完成）

- ② **`state.ncst` 搬遷**：`NC_STATE_PATH` `/data/config/state.ncst` → **`/data/state.ncst`**
  （二進位快取唔放 /config）；4 份 state 文件同步。舊檔仍留在 /data/config（無害，下次
  boot 會寫新路徑）。
- ① **no-manifest 退役**：嘗試拒絕，但 `pluginTask_test`／`pluginEffect_test` 的 fake
  backend／step 語義未遷移 v2（tick 路徑改走 `nc_call`，`s_steps` 對不上），令 3 支測試紅。
  **已回滾** loader 的拒絕，暫時保留 no-manifest（加 TODO 註解）；測試恢復全綠。
  要完成退役，要先將兩個 plugin 測試遷移到 v2 tick 語義。
- 驗證：`run_all` **31 支全綠**（回滾後）；`pytest` 之前 295 過 1 skip。

---

### 7.444 2026-11-29（no-manifest 正式退役；state.ncst 搬入 cache；舊 plugin 測試移除）

- **no-manifest 退役完成**：loader 見到 `NCM_FLAG_MANIFEST` 未設 → `ESP_ERR_NOT_SUPPORTED`；
  依用家「測試唔重要」：
  - 刪除 `tools/hosttest/pluginTask_test`、`pluginEffect_test`（只覆蓋 v1 payload ABI），
    由 `run_all.sh` 名單移除；
  - `mod_test` 的容器 builder 全部改寫 v2（32 B manifest、fake_call tick → fake_step），
    斷言同步（has_manifest=1、ver=2）。
- **`state.ncst` 再搬**：`/data/state.ncst` → **`/data/cache/state.ncst`**（同 `.ncc` 一齊放
  derived cache；`NC_CACHE_ROOT=/data/cache`）；4 份 state 文件同步。
- 驗證：`run_all` **全綠**（plugin 兩支已移除）；16lane tests 建置綠。

---

### 7.445 2026-11-29（4 舊 state 檔已清、5 新 image 上板、6 WebMaster 初步核對）

- **4**：刪除 `/data/config/state.ncst`、`/data/state.ncst`（OTA 前）；新路徑
  `/data/cache/state.ncst` 目前 **0 B**（未有狀態變更，未寫入；首次 persist 才建檔）。
- **5**：OTA 新 image 成功（110.0 s、END 驗證）；板重啟 `status ok, up_s 9, rst 7`。
  新 image 包含：state 路徑 `/data/cache`、no-manifest 退役、manifest 32 B。
- **6**：WebMaster JS 掃過，**冇殘留 `fps` 欄位**（只有 `render_frames`／`eff_frames`）；
  container.py 已支援 v2（§7.441）。其他頁面未逐一肉眼審，暫記「無明顯殘留」。
- 未做：**2** 測試內容搬 modules（需設計：native 量測組件唔可以真搬去做 `.nce`）、
  **3** v1 parser 清理（要先遷移 ncd_test 的 v1 cases）。

---

### 7.446 2026-11-29（架構：測試／實驗全部搬 modules/lab；lab_gate 把關）

- 用家定案：**firmware 只放產品**，測試／實驗一律住 `modules/lab/`，
  並要建立框架令下手本能跟從。
- 搬遷：
  - `components/action/test_action` → `modules/lab/components/test_action`
  - `components/action/test_ncm_action` → `modules/lab/components/test_ncm_action`
  - `components/bench/effect_bench` → `modules/lab/components/effect_bench`
  - `ports/.../data/pixel/modes/diag*.json` ＋ `map/diag.json` → `modules/lab/data/`
    （`registry.json` 已移除 diag 名）
- 框架：
  - `firmware/CMakeLists.txt`：`NC_ENABLE_TESTS` 時自動加 `modules/lab/components`
    （release 完全唔掃）；EffectPerf 用新路徑。
  - `main/CMakeLists.txt`：test_action include path 指去 lab（只在 tests）。
  - `tools/lab_gate.sh`：firmware 出現 `test_*` 或 `components/bench/` → fail。
  - `modules/lab/README.md`（SOP）＋ `AGENTS.md` 鐵律一節＋`component-layout.md` 規則 5。
- 驗證：tests 建置綠（24 s）、release 建置綠（49 s）、`lab_gate OK`、
  `run_all` **全綠**。
- 例外（下一階段）：`firmware/main/main.c` 的 `#ifdef NC_ENABLE_TESTS` 量測 block。

---

### 7.447 2026-11-29（測試模式設計：掃描池 → 先掃後跑；唔用編譯期決定執行）

- 用家方向：喜歡動態執行；測試模式開啟 → 掃描測試分區（池）→ 只跑掃到的；
  池外嘅嘢唔啟動。
- 設計寫入 `docs/03_notes/test-mode.md`：
  - firmware 產品永遠乾淨；lab 建置只提供能力（loader／WAMR）；
  - runtime `System.test_mode`（預設 false）→ 才掃 `/data/lab/tasks`＋`/data/lab/effects`；
    掃到嘅模組自動 enable（level 3、affinity 按 manifest、prio 3）；
  - 正常模式唔掃 `/data/lab`，池入面嘅模組完全唔會啟動。
- 未實作：`nc_mod_scan_pool()`、ncm boot 讀 `test_mode`、status 顯示、
  部署工具放 `/data/lab/`。下一步實作。

---

### 7.448 2026-11-29（修正測試模式設計：建置時決定池；固件唔分辨測試／正式）

- 用家修正：呢件事係**建立固件時候嘅行為**；任務已放喺附件（映像／模組池），
  **附件唔需要分辨測試定正式**，因為它已經喺池裏面見到，照跑。
- `test-mode.md` 改寫：
  - 測試模式 = **建置 profile**（production／lab），唔係 runtime `System.test_mode`；
  - 固件只掃描池（附件）→ 有就開、冇就唔開；冇「測試」標籤、冇 runtime 分支；
  - `NC_ENABLE_TESTS`／`NC_TEST_IDS` 只係建置期選擇（映像大小／污染）。
- 未做：lab 池打包／部署去 `/data/lab/` 的工具步驟（現時手動上傳）。

---

### 7.449 2026-11-29（lab 池：loader 掃 /data/lab；lab_pool 部署工具；測試模式歷史）

- `nc_mod_scan_all()` 加掃 `/data/lab/effects`、`/data/lab/tasks`（ncm 只喺 tests 映像，
  所以 production 完全唔受影響）；固件唔分辨測試／正式——池入面有就開。
- 新工具 `tools/lab_pool.py`：`list`／`deploy --port`（`modules/out/*.nce|.nct` →
  `/data/lab/effects|tasks`）。
- 文件 `test-mode.md` 補「歷史」：測試模式原本係開更多狀態／診斷查詢（0xF0xx、RX 診斷、
  ncm 狀態），呢啲能力已住 lab 池。
- 驗證：16lane tests 建置綠（52 s）；`run_all` 全綠。

---

### 7.450 2026-11-29（最終驗證：全綠；device lab pool 受 mkdir 限制；audit §6 更新）

- 本地最終驗證：
  - host `run_all` → **全綠**
  - webmaster pytest → **295 passed、1 skipped**
  - `lab_gate` → **OK**
  - tests 建置 **23 s**、release 建置 **48 s** → 綠
- 真機（lab pool）：
  - **boot-loop guard 實測會觸發**（log「安全模式（連續 3 次早崩）：跳過 pixel／render／ncm」）；
    安全模式下 **FILE_* 檔案 API 不可用**（FS 任務被跳過），要等 20 s uptime 重啟；
    OTA 在安全模式下仍成功（111 s）。
  - **裝置冇 mkdir**：`/data/lab` 目錄建唔到，`lab_pool.py deploy` 上傳 `err_write_fail`，
    而且工具冇檢查回傳 → 已記錄為 audit §6-2（改用 data image 打包，或加 mkdir）。
- audit §6 已重寫（復原體驗、lab 池打包、main.c 測試 block 等）。

---

### 7.451 2026-11-29（lab_pool 檢查上傳結果；WebMaster 欄位核對完成；2/3/4/6 狀態）

- `tools/lab_pool.py deploy`：現在會檢查 `put`／`confirm` 回傳，失敗會 `FAILED …`
  並回非 0（之前靜靜當成功）。
- 實測：板子現時 FILE_* 上傳全部 `rc=1`（FS／安全模式狀態），所以 lab 池仍然
  未能在真機驗證；`/data/lab` 亦因裝置冇 mkdir 而建唔到。
- **WebMaster 欄位核對**：掃過所有 `static/js/*.js`，只有 `96-mode.js` 用
  `render_frames`／`eff_frames`，**冇殘留 fps**；container.py 已支援 v2 →
  第 5 項完成。
- 仍未做：2（lab 池打包入 data image；repo 內冇現成 data-image 工具）、
  3（v1 parser 清理，要先遷移 ncd_test）、4（main.c 測試 block 搬 lab，需 RX／CDC API）、
  6（真機驗證，被 2 阻住）。

---

### 7.452 2026-11-29（3：v1 parser 清理完成）

- `nc_ncd_parse()`：只收 v2（32 B）；其他版本 → `NC_NCD_ERR_VERSION`。
  刪除整個 v1 解析本體（core/layer/prio/fps/px/stack/budget/cmds）。
- 刪除 `NC_NCD_MAX_FPS`、`NC_NCD_ERR_FPS`（同 err_name 的 case）。
- `ncd_test`：移除 v1 builders／cases，改成「v1 → ERR_VERSION」＋保留全部 v2 cases。
- 驗證：tests 建置綠（54 s）；release 建置綠；`run_all` 全綠。

---

### 7.453 2026-11-29（4：main 與 lab 解耦（hooks／boot）；CDC／SD 量測仍留）

- 新增 production 診斷註冊：`sys/nc4/nc4_diag.{h,c}`
  - `nc4_diag_hooks_t`（RX 診斷）、`nc4_diag_set_hooks/hooks`
  - `nc4_diag_set_active_decoder/active_decoder`、`nc4_diag_set_boot_hook/run_boot_hook`
- `main.c`：
  - RX 診斷 hooks 改為**無條件 production**（`nc4_diag_hooks_t`），
    `nc4_diag_set_hooks()` 註冊；
  - 移除 `#include "nc_test_action.h"` 及 `nc_test_action_init/espnow_boot/netauto_boot`
    呼叫；改 `nc4_diag_set_active_decoder()` + `nc4_diag_run_boot_hook()`；
  - 刪一個空 `#ifdef NC_ENABLE_TESTS/#endif`。
- lab `test_action`：constructor 經 `nc4_diag_set_boot_hook()` 自行 boot；
  hooks 用 `nc4_diag_hooks()` fallback。
- main/CMake：移除 lab include path hack（main 唔再 include lab）。
- 仍未搬：main 的 **0xF00B–0xF019 測試指令表**、CDC／SD bench（需要 USB／SD raw API）。
- 驗證：tests 建置綠（23 s）、release 建置綠（48 s）、`run_all` 全綠。

---

### 7.454 2026-11-29（4 的剩餘部分：需要先開 production driver API）

- 檢查過：`firmware/components/driver/` 只有 `drv_i80／drv_pwm／drv_spi_led／drv_uart`，
  **冇 drv_usb** —— USB 由 main 直接操作 TinyUSB；SD bench 亦用 main 的 mount handle。
- 所以 CDC／SD bench（main 內約 660 行：`s_bench_pat`、`cdc_stream_task`、`sd_bench_task`、
  0xF00B–0xF019 表）**唔可以純搬**，要先有 production API：
  1. `driver/drv_usb`：`nc_usb_raw_write(data,len)`／`nc_usb_raw_flush(ms)`；
  2. `driver/drv_sd` 或 sys：`nc_sd_bench_run(bytes, &wr_kbs, &rd_kbs)`；
  3. 之後把 bench handlers／表搬去 `modules/lab/components/test_action`。
- 今次只完成 main 與 lab 的解耦（hooks／boot 經 `nc4_diag`）；bench 搬遷列為下一步。

---

### 7.455 2026-11-30（2＋6：FILE_MKDIR、lab 池部署、真機驗證）

- 新增 **`FILE_MKDIR 0x200C`**（file_action，連父目錄；payload = path str_u16）；
  `nc4_file.py mkdir <path>`。
- `lab_pool.py`：先 `/lab/tasks`、`/lab/effects` mkdir，再上傳並檢查 `put`／`confirm`
  回傳；路徑相對於 `/data`（`/lab/...` → `/data/lab/...`）。
- 真機（OTA 106.6 s 後）：
  ```
  live: plugin_v2_lab
  plugin_v2_lab      effect ok=1 attached=0
  plugin_v2_task_lab task   ok=1 attached=1
  api_cost_lab       task   ok=0 attached=1
  bench_compare_lab  task   ok=0 attached=1
  test_hello_tasks   task   ok=0 attached=1
  ```
  → loader 掃 `/data/lab` 成功；固件唔分辨測試／正式。
- 備註：3 支 ok=0 係 lab 模組 payload ABI（v1 exports）問題，唔關框架。
- 驗證：tests 建置綠；release 建置綠；`run_all` 全綠。

---

### 7.456 2026-11-30（4 續：drv_usb ＋ CDC bench 搬 lab；main 已無 CDC）

- 新增 production 組件 **`driver/drv_usb`**：`nc_usb_cdc_write(itf,data,len)`、
  `nc_usb_cdc_flush(itf,ms)`（TinyUSB 收喺 driver 層）。
- **CDC bench 搬去 `modules/lab/components/test_action`**：
  - `0xF00D CDC_TX_BENCH`、`0xF011 CDC_DUPLEX`（連 `s_bench_pat`、`bench_pat_fill`、
    `cdc_stream_task`）→ lab 版用 `nc_usb_cdc_*`；表項喺 `k_actions`（NC_TEST_ALLOW_1）。
  - `main.c` 完全冇 `s_bench_pat`／`cdc_stream_task`／`on_cdc_*`（grep 0）。
- 仍留 main：**SD bench 0xF012–0xF019**（約 500 行，含 `__wrap_sdmmc_*` 計數、
  main 的 mount handle）——要另開 SD bench production API 才可搬。
- 驗證：tests 建置綠（54 s）、release 建置綠（49 s）、`run_all` 全綠、`lab_gate OK`。

---

### 7.457 2026-11-30（4 的 SD 部分：範圍界定，未搬）

- SD bench（0xF012–0xF019）仍留 main，原因：
  - `__wrap_sdmmc_write_sectors`／`__wrap_sdmmc_read_sectors` 的 **link flags 喺
    `main/CMakeLists.txt`**（NC_ENABLE_TESTS gate），wrapper 定義同 flags 綁死；
  - bench 用 main 的 SD mount handle／VFS 路徑；
  - 約 500 行、8 KB task、64 KB 對齊緩衝。
- 搬法（下一輪）：開 `driver/drv_sd`（production）：wraps＋計數＋
  `nc_sd_bench_run()`；把 wraps 同 `-Wl,--wrap=…` 一齊搬去 component 的 CMake；
  handlers 搬 lab。需要真機驗（SD 寫入／讀取、format、raw）。
- 現況：CDC 部分已完成（drv_usb、main 清空）；tests／release 建置綠、run_all 全綠。

---

### 7.458 2026-11-30（交接文件；drv_sd 計劃寫入文件）

- 新增 [handover-2026-11-30.md](../00_pm/handover-2026-11-30.md)：現況、已完成、
  **下一步 drv_sd 詳細步驟**、未做清單（安全模式復原、NVS guard、data image…）、
  常用指令、實戰陷阱（安全模式、/data 相對路徑、USB re-enum、OTA 救援）。
- audit §7 加 drv_sd 計劃（指向交接文件 §3）。
- 現時建置／測試全綠；下一步由 `driver/drv_sd` 開始。

---

### 7.459 2026-11-30（audit 7：SD bench 0xF012–0xF019 搬 lab；新 production `driver/drv_sd`）

- **新 production component `firmware/components/driver/drv_sd/`**
  - `nc_drv_sd.h`：卡 registry（`nc_drv_sd_attach()`／`set_drive()`／`ready()`／
    `mount()`／`drive()`）、bus 寬度／頻率、raw sector
    `nc_drv_sd_read_sectors()`／`write_sectors()`、`nc_drv_sd_io_stat()`。
    driver 唔知 NC4／命令，亦唔配置記憶體（64 KB 緩衝留 lab）。
  - `nc_drv_sd_io.c`：`__wrap_sdmmc_read/write_sectors` ＋ 4 個累計計數；
    **只在 `NC_ENABLE_TESTS` 編**（release 連 wrapper 都冇，`io_stat` 回 0）。
  - `CMakeLists.txt`：`-Wl,--wrap=sdmmc_write_sectors`／`read_sectors` 由
    `main/CMakeLists.txt` 搬入，同 wrapper 定義**同一個** `if(NC_ENABLE_TESTS)` 開關。
    （以前 flags 喺 main CMake、wrapper 喺 main.c 的 `#if NC_HAS_USB` 內；兩邊 gate
    唔同就撞過 release link 失敗，見 §7.111 附近。）
- **`main.c`**：`sd_boot()` 成功後 `nc_drv_sd_attach(s_sd_card, SD_MOUNT_POINT)`、
  `sd_vfs_mount()` 後 `nc_drv_sd_set_drive(s_sd_drive)`、卸載設回 NULL；
  刪掉 `#ifdef NC_ENABLE_TESTS` 的 SD bench block（551 行：`__wrap_*`、
  `sd_bench_task`、8 條 handler、`s_main_test_actions` 表）＋ 64 KB 緩衝 block
  （36 行）；main.c 淨 −574 行。
  main 只剩 production SD（卡／VFS／STATUS）。
- **`modules/lab/components/test_action`**：8 條 handler 原樣搬入（0xF012 BENCH／
  0xF013 RESULT／0xF014 READ／0xF015 RAW_WB／0xF016 FORMAT／0xF017 RD_SWEEP／
  0xF018 WR_SWEEP／0xF019 STAGE），連 64 KB 512 對齊緩衝、8 KB 獨立 task；
  表項 `NC_TEST_ALLOW_1` ＋ `CONFIG_SOC_SDMMC_HOST_SUPPORTED` gate；REQUIRES 加
  `drv_sd fatfs`。命令號／payload／JSON 欄位／數字語義**不變**（normalized diff
  只剩 `s_sd_card`→`nc_drv_sd_*`、`s_sd_drive`→`nc_drv_sd_drive()` 之類替換），
  所以 §7.16 的舊數字仍然可以直接對比。
- **偏差（有意）**：handover §3 原本寫 `nc_sd_bench_run()` 住 drv_sd；實際量測邏輯
  全部留 lab，drv_sd 只放「卡＋raw sector＋計數」——同 CDC bench 經 `drv_usb` 一樣，
  符合 2026-11-29「測試／量測住 modules/lab、firmware 只放產品」定案。
- **順手修（pre-existing，擋住驗證）**：
  1. `main.c` 的 `on_pxbench` 只 gate `NC_ENABLE_TESTS`，pixel 關閉的 project
     （N16R8）tests 映像會 `undefined reference to nc_px_bench_json`；加
     `CONFIG_NETCORE_PIXEL` gate（release 不受影響）。
  2. `web_tools/webmaster/files.py` 補 `CMD_FILE_MKDIR=0x200C`＋`mkdir()`：
     `test_contract.py::test_file_cmd_ids_match` 因為 0x200C（FILE_MKDIR）未同步而
     fail（上一輪加指令時漏）。
  3. lab 的 CDC／SD bench 統一用 `NC_TEST_ALLOW_1`／`CONFIG_SOC_SDMMC_HOST_SUPPORTED`
     gate（段唔收就成段唔編）：`make.py --tests` 預設只收 ID 0，以前 SD handler
     照編但表唔收 → 8 個 `-Wunused-function`；現在 ID 0 映像 0 相關 warning。
- **驗證**
  - host：`tools/hosttest/run_all.sh` **30/30 綠**；`pytest web_tools/webmaster/tests`
    **295 passed／1 skipped**；`tools/lab_gate.sh` OK。
  - build（idf=v6.1.1 macOS）：SuperMini-16lane `--tests` ✔ 906.5 KB；
    N16R8 release ✔ 1.2 MB；N16R8 `--tests` ✔ 1.3 MB（修 PXBENCH gate 後）；
    SuperMini-16lane `-DNC_TEST_IDS=0,1`（SD 指令要 ID 1 才有）✔ 961,312 B。
  - `nm`：tests ELF 有 `__wrap_sdmmc_read/write_sectors`；release ELF 冇
    （`--wrap` 同 wrapper 一齊唔編），`nc_drv_sd_attach` 在 release 有 link。
  - **注意**：SD／CDC bench 屬 test ID 1；`make.py --tests` 只傳 `NC_ENABLE_TESTS`，
    想要 0xF012–0xF019 要自己 `idf.py -DNC_ENABLE_TESTS=ON -DNC_TEST_IDS=0,1` 建
    （今次用 build dir `artifacts/build/S3_SuperMini16lane_id1/`；`verify_checks.py`
    亦會帶 0,1）。
  - 上板（本機只有 SuperMini CID 52E4，**冇 SD 卡座**）：OTA 961,312 B
    （`WRITE 101.4 s／9.3 KB/s`）→ `fw=356c544-dirty`、`app=2b3eb1b0`、`rst=3`；
    `0xF012`→`{"err":"sd not mounted"}`、`0xF013`→`state:0` 全 0 JSON、
    `0xF014`–`0xF019` 同一個 err；`status storage` 的 `sd.en=0/err=-1` 不變，
    probe 後板仍然健康（`up_s` 續增、無 reboot）。
  - **未驗**：真 SD 卡資料路徑（寫入／讀取／format／raw／sweep／stage）——
    本機冇 SD 卡座，要 N16R8 這類有卡座的板。邏輯同 §7.16 同一份，但**未量**，
    唔可以當成「數字冇變」。

---

### 7.460 2026-11-29（新硬件 Control-Panel-F：ports 落地＋真 SD 卡跑 0xF012–0xF019）

**新 port**：`ports/hardware/S3/ESP32-S3-Control-Panel-F/`（＋同名 project）
- 由舊專案 `mp_Net-Core/ports/S3/ESP32-S3-Control_Panel_F/config.json` 搬過來。
  目錄名照 ports 公約（唔准 `_`），舊名留 `aliases`。
- 實機（esptool）：S3 QFN56 rev v0.2、**16 MB flash、8 MB embedded octal PSRAM**、
  USB-Serial/JTAG、MAC `68:ee:8f:41:98:30`。board.json／sdkconfig 同 N16R8 同款事實。
- `wiring.json`：SDIO（CLK7／CMD6／D0–D3=15,16,4,5、4-bit 40 MHz）、`PIN`（TFT
  11/12/13/10、encC 2、btn 1）、SPI×2（21/14、8/9）、I2C（18/17）、ENC（41/42）、
  USB `usj-fs`。TFT／ENC／I2C 未 parse、WS2812 單線要 RMT（未實作）→ 相關 driver 全部
  `enable=0`，只記錄（將來加 driver 直接沿用）。
- project：seed hardware/system/network/tasks；tasks 空（冇 local LED），WiFi 唔編
  （`NETCORE_WIFI=n`）。
- 建置：release **694.6 KB**；tests（`-DNC_TEST_IDS=0,1`）**870,768 B**。

**上板驗證**（tests 映像，idf=v6.1.1）
- 首次 flash：`esptool erase_flash` ＋ `write_flash @flash_args`。燒完**板子停喺
  download mode**（冇 log、唔 boot）——USB-Serial/JTAG 嘅 RTS reset **唔會重新取 boot
  腳位**（esptool 官方文件明講）。解法：`--after watchdog-reset`
  （`tools/flash.sh` 尾段已咁做）或者拔插電；之後 OTA 正常。
- 開機 B01–B11 全 ok、合計 **≈185 ms**（`B01 7.89 | B02 148.00 | B03 0.58 |
  B04 1.73 | B05 0.88 | B06 15.19 | B07 1.69 | B08 3.30 | B09 0.65 | B10 4.44 |
  B11 0.17`）。B02 148 ms 幾乎全部係 SD init＋mount。
- `SD 已掛載 /sd ← 1:`、**30,436 MB**、4-bit、40,000 kHz、probe errno=0；
  `status storage.sd = {en:1,mb:30436,pins:"CLK7 CMD6 D0=15 D1=16 D2=4 D3=5",
  drv:"1:",fr:0,probe:0,err:0}`；`hwcheck` 12 條 claim、**零 GPIO conflict**。
- OTA（macOS／USJ）**6.1 KB/s**、870 KB ≈139 s（同 AGENTS 記錄的主機側慢同類）。

**SD 吞吐（新工具 `tools/sd_bench.py run --reps 3`，真卡；括號 = 3 次範圍）**

| 項目 | §7.16 基準（2026-11-07） | Control-Panel-F（2026-11-29） | 差 |
|---|---:|---:|---:|
| FAT 建立 2 MB | 10,282 KB/s | 7,404–7,680（中位 7,452） | −27% |
| FAT 覆寫 2 MB（64 KB） | 10,404 | 7,105–8,067（中位 7,806） | −25% |
| FAT 讀 2 MB | 15,557–15,807 | 14,142–14,370（中位 14,296） | −8～−10% |
| FAT 讀 4K／16K／64K | 4,930／10,716／15,557 | 4,807／10,687／14,055 | −2%／0%／−10% |
| FAT 寫 4K／16K／64K | 2,317／4,681／10,404 | 1,959／5,028／7,807 | −15%／+7%／−25% |
| raw 讀 4K／16K／64K | 6,398／12,178／15,981 | 6,586／12,512／**15,977** | +3%／+3%／0% |
| raw 寫／讀（0xF015） | 10,282／15,981 | 8,962／16,463 | −13%／+3% |
| bus／freq／cluster | 4/40,000 kHz/32,768 B | 一樣 | — |
| FATFS sector／call（64K） | ≈99 | ≈59（139 calls／8,203 sectors） | 批次較細 |

- **舊專案驗收要求（`mp_Net-Core/doc/03_notes/06_raw_sd_plan.md` §1.5）：raw 讀
  ≥ 5 MB/s → 15.98 MB/s（3.2×）PASS**；亦高於舊 MicroPython 快取路徑參考
  （StreamReader 12.8、Storage.write_file 3.5 MB/s）。
- **正確性閘門（逐 byte）**：`0xF012` 寫 `/sd/bench.bin`（2 MB 全 0x5A）→
  `tools/nc4_file.py query /sd/bench.bin` 由**裝置自己算 SHA-256** =
  `e609118b…14dc` = `sha256(2 MB × 0x5A)`，大小 2,097,152 B → 一致。
- 判讀：raw 讀持平（15,977 vs 15,981 KB/s），但 FAT 寫慢 25%、建立慢 27%、FAT 讀慢
  8–10%；handler 係 2026-11-30 由 main 原樣搬 lab（normalized diff 只剩 handle 替換），
  差異集中「寫」＋每 call sector 數（59 vs 99）→ 方向指向卡／板差異，**未做同卡 A/B，
  所以未歸因**，唔當 firmware 退步。
- `0xF019`：4 KB 1,987、16 KB 4,614 KB/s；32／64 KB 配唔到第二塊內部 DMA
  （64 KB bench 緩衝已喺 B07 預約，最大連續 internal 剩 31,744 B）。

**順手修（都係上板先撞到）**
1. **lab SD bench 64 KB 緩衝**：tests 映像（WAMR／任務 stack）令 largest free internal
   DMA 只剩 ~68–86 KB，等到 `0xF012` 才配 → `{"err":"buf"}`（所有 SD 指令都跑唔到）。
   改成 `lab_boot()`（B07、任務未開）見到 `nc_drv_sd_ready()` 就**預約 64 KB**；
   release 冇 lab，不受影響。代價：tests 映像開機剩餘內部 92,079 B（最大連續 31,744）。
2. **cfg loader list append bug**：`apply_pin`／`apply_pwm`／`apply_uart` 在 `enable=1`
   時 append 落 generated 預設（FAT `hardware.json` 同 preset 一樣就 double）。本板
   係第一個 enable `PIN` 的板 → 12 條 claim＋GPIO conflict。改成「有寫 list 就以 JSON
   為準」（同 SDIO／SPI）；`cfgstruct_test` 加「解析數量 == JSON list 數量」回歸
   （把 Control-Panel-F wiring 納入；203/203 通過）。
3. 新工具 **`tools/sd_bench.py`**：0xF012–0xF019 全流程＋判準（raw read ≥5 MB/s gate）。

**未驗**：TFT／encoder／I2C／WS2812（無 driver）；SD 32/64K staging；同卡另一塊板 A/B。

> **2026-11-29 晚更正**：上面 −25% 等數字係「卡被 f_mkfs 預設格式化做 32 KB cluster＋
> data area 未對齊＋量測用 dirty／未 TRIM 區域」造成，唔係 firmware 回歸；已喺 §7.461 修正
> 並重測（FAT 覆寫 10,512 KB/s，**比基準 +1.0%**）。睇 §7.461 為準。

---

### 7.461 2026-11-29（SD 性能回歸調查＋修正：FAT 寫 −25% → −3～6%，主要指標回到 ≤10%）

**現象**（§7.460 首測）：同 §7.16 基準比，FAT 覆寫 −25%、建立 −27%、FAT 讀 −8～10%、
raw 寫 −13%；但 raw 讀持平（15,977 vs 15,981 KB/s），handler 同 production 寫入路徑
同 2026-11-30 搬 lab 前一樣。

**根因（三個，全部係「卡＋檔案系統格式／量測協議」，唔係 firmware 回歸）**

1. **FS cluster 由基準嘅 64 KB 變 32 KB**：張卡不知何時被 `f_mkfs` 預設格式化
   （30 GB 卡預設 32 KB）。FATFS 每次 `disk_write` 由 ~99 sectors 跌到 ~59，
   2 MB 檔寫入要 139 calls（基準 83）→ FAT 寫慢約 11%。
   **證據**：改回 64 KB cluster 後 calls = 81（基準 83），FAT 寫即升至 ~8.9 MB/s。
2. **data area 冇 4 KB 對齊**：f_mkfs 預設把資料區放喺非 4 KB 卡頁界，64 KB cluster
   寫入跨頁 → 卡 read-modify-write。加 `MKFS_PARM.align = 8`（4 KB）後 FAT 寫
   **+7～9%**（8,840 → 9,533 起，最好 10,077 KB/s）。
   **證據**：`0xF016` op=2 回報 `db_lba`／`db_align4k`；對齊前後 `db_lba` 由非 4 KB
   變 12,032（÷4096 整數）。
3. **量測協議會量到卡即場 erase 嘅慢速**：microSD 對「已 erase」vs「dirty」block
   寫速差好遠——同一張卡 raw 4 KB 寫：erase 後 2,131 KB/s、dirty 區 4,475–8,9xx。
   舊 `0xF015` 寫 MBR 空隙（格式化嘅 CTRL_TRIM 只覆蓋 partition，TRIM 唔到空隙）
   → 先有「raw 寫 −13%」嘅假象。**正確協議：fresh format（f_mkfs 會 CTRL_TRIM／
   SD erase）之後立即量**；raw 測試亦改寫 partition 內已 erase 區。
   **證據**：erase 後 raw 64 KB 寫 **10,096–10,209 KB/s**（基準 10,282，−0.7～−1.8%）。

**修正**

- `0xF016 SD_FORMAT` 無 payload 的預設改成 **SD bench 標準準備**：
  firmware 自寫 MBR（partition 起 LBA 8192、type 0x0C，Windows/SD Formatter 風格；
  f_mkfs ipart=0 預設會用 LBA 63），暫把 `VolToPart[drive].pt` 指去 1 令 f_mkfs
  只格式化 partition 1，FAT32 **64 KB cluster**、`align=8`（4 KB data 對齊）；
  格式化喺**獨立 task**（30 GB TRIM/erase 幾十秒，唔塞 decode handler），完成自動
  reboot；**reboot 後等 5 秒再量**（卡嘅 CTRL_TRIM/erase 係背景做，即刻落第一發
  write 會被拖到 timeout——2026-11-29 實測一次；`prepare` 已自動等）。
  `drv_sd` 加 `nc_drv_sd_sector_count()` 供對齊 MBR 用。
- `0xF015` 加 optional payload `[start_lba u32][sectors u32][chunk_sec u16]`
  （指定區域／chunk 做 raw 量測；預設行為不變），error 回報真實 `part_lba`。
- `tools/sd_bench.py`：新增 `prepare --yes`（一鍵標準準備）、`fs`（cluster／
  data-area 對齊／free）、`raw`（指定 LBA＋chunk）、`bench`／`sweep`（單步）；
  `run` 見 cluster≠64 KB 或 data 未對齊會警告「同基準唔可比」；`run` 嘅 raw 測試
  自動揀 partition 內已 erase 區。**production SD 寫入路徑冇改。**

**修正後數據**（`prepare --yes` → `run`，同 §7.16 同協議）

| 項目 | §7.16 基準 | 修正後 | 差 |
|---|---:|---:|---:|
| FAT 建立 2 MB | 10,282 | 10,083（另 9,666／9,811） | **−1.9%** |
| FAT 覆寫 2 MB（64K） | 10,404 | **10,512（另 9,932／10,077）** | **+1.0%** |
| FAT 讀 2 MB | 15,557–15,807 | 15,624–15,730 | −0.5%～0 |
| FAT 讀 4K／16K／64K | 4,930／10,716／15,557 | 5,758／11,681／15,933 | +17%／+9%／+2.4% |
| FAT 寫 4K／16K／64K | 2,317／4,681／10,404 | 1,902／5,082／9,523 | −17.9%／+8.6%／−8.5% |
| raw 讀 4K／16K／64K | 6,398／12,178／15,981 | 6,810／12,609／15,976 | +6.4%／+3.5%／0% |
| raw 寫（erase 區，64K） | 10,282（MBR gap） | 10,059–10,237 | −0.4～−2.2% |
| cluster／bus／freq | 64 KB／4／40 MHz | 一樣 | — |
| FATFS sector/call（2 MB） | ≈99（83 calls） | ≈101（81 calls） | 一致 |

**判讀（對「最多接受 10%」）**

- **主要項目達標，寫入甚至超過基準**：FAT 覆寫 **+1.0%**、建立 −1.9%、FAT 讀
  −0.5%～0、raw 寫 −0.4～−2.2%；**FAT 讀 sweep 同 raw 讀 4K／16K 反而比基準更快
  （+2～+17%）**。
- **量測注意**：fresh format 後第一發 = 基準條件；同一份協議唔 reformat 連跑多發，
  數字會慢慢跌（卡寫入 cache／GC 用完：覆寫 10.5 → 9.0 MB/s）。`run --reps` 多發
  係睇穩定性，唔係基準值；要乾淨基準就每發之間 `prepare`（見 tool 提示）。
- **唯一未達標：4 KB chunk 連續寫**（−18.5%）。證據係卡硬件：同一張卡、已 erase
  區、直接 `sdmmc_write_sectors` 4 KB chunk 寫上限只有 **2,131 KB/s**，低過基準卡
  FAT 4 KB 嘅 2,317 → firmware 追唔到；16K／64K chunk 已追平或更好。
- 舊專案驗收（raw 讀 ≥5 MB/s）15.98 MB/s（3.2×）PASS；正確性 SHA-256 閘門照過。

**教訓（寫落嚟避免下次又撞）**：SD 吞吐量測必須記錄 **cluster 大小、data-area 對齊、
fresh format（TRIM/erase）狀態**；否則同一塊板可以差 25%。舊 `0xF015` 用 MBR 空隙
量 raw 寫，喺有 partition 嘅卡上會量到「未 TRIM」區域，數字唔可比。

---

### 7.462 2026-11-30（SD 慢係「資源被搶」定「卡體質」？實驗：卡寫入體質，正常冇資源搶奪）

**問題**：使用者問「係唔係有嘢一直搶資源令 SD 變慢，定係 SD 卡體質」。

**結論**：正常運作下**冇資源搶奪**；限制喺**卡嘅寫入體質（尤其細 chunk）**。

**A. 正常任務集冇搶 CPU／bus／log**
- 只有 9 個 task：decode0（prio 8）、hw_gpio（6）、nc_log（2）、main（1）、
  esp_timer（22）、ipc0/1（24）、IDLE0/1（0）。冇 loader／spinner／pipeline 任務
  （WiFi 關、LED/SPI/TFT 未起）。
- `status log`：`prepare`＋`bench` 全程 produced **23 → 23（0 條新 log）**、dropped 0、
  used 0 → 冇 log flood、冇 USB TX 阻塞。
- 冇其他 DMA 使用者（SDMMC 自己一套 DMA；PSRAM 唔喺 SD 路徑）；bench 全程 task 數 9。

**B. core0 嘅任務冇偷走吞吐（bench task pin core A/B）**
每發之前 fresh prepare：

| bench pin | create（2 發） | wr（2 發） | rd（2 發） |
|---|---:|---:|---:|
| core0（同 production） | 9,283／9,544 | 9,422／9,784 | 15,778／15,676 |
| core1（冇 decode0／hw_gpio） | 9,380／9,749 | 8,803／9,238 | 15,847／15,694 |

→ 搬去 core1 **冇變快**（wr 仲稍低，屬卡狀態 noise）→ core0 嘅 decode0（每 10 ms
poll）同 hw_gpio loop **冇偷走** SD 吞吐。

**C. 真係搶 CPU 會慢（敏感度對照）**
新 `0xF05F CPU_LOAD`（背景 spinner prio 9、duty 80%、pin core0）：
wr 9,422 → **6,847**（−27%）、rd 15,778 → **10,191**（−35%）。
→ 若現實有嘢搶 CPU 會量到；現實冇。**注意**：spinner prio 9 會餓死 decode0，
`load` 指令本身回覆會 timeout（實測）——係測試 artifact。

**D. 卡體質（同一張卡、raw 繞過 FATFS，已 erase 區）**
- 讀：raw 讀 15.98 MB/s（40 MHz×4-bit 理論 20 MB/s 嘅 80%）、FAT 讀 15.6–15.9 →
  **bus／卡讀路徑正常**。
- 寫（每次 4 MB）：

  | chunk | raw 寫 |
  |---|---:|
  | 4 KB | 2,131 KB/s |
  | 16 KB | 5,359 KB/s |
  | 64 KB | 10,209 KB/s（基準 10,282，−0.7%） |

  → 64 KB 追平基準；細 chunk 係卡自己慢（4 KB 上限低過基準卡 FAT 4 KB 2,317）。
- 連跑：rd 穩定 15.6–15.9，wr 9.4–10.5 波動＋越寫越慢（卡 write cache／GC），
  讀唔受影響 → 係卡寫入路徑。
- **卡身份**（新 `0xF05E SD_ID`，CID/CSD/SSR）：mfg **3（SanDisk）**、OEM `0x5344`("SD")、
  name **"SD32G"**、製造 **2025-04**、CSD `tr_speed` 50 MHz（S3 SDMMC host 上限 40 MHz，
  50 MHz 配置實測 `ESP_ERR_NOT_SUPPORTED`）、非 UHS-I、AU 4 MB、
  支援 discard＋FULE（所以 format TRIM 快）→ 主流 class 10 卡，細寫慢係控制器／
  FLASH page 行為。

**所以**：唔使再搵「邊個搶資源」；main metrics 已同基準平手／更好，唯一 4 KB chunk
寫入係卡體質。要再快只有換卡（或者接受）。今次新增診斷工具：`0xF05E SD_ID`、
`0xF05F CPU_LOAD`、`0xF012` payload[2]＝bench task core；host 側
`tools/sd_bench.py id／load／bench --core`。

---

### 7.463 2026-11-30（全面身體檢查：誠實效能分佈＋跨核心清單＋未清乾淨的線路）

**A. 效能完整分佈（唔再只報最好一次）**

25–26 個「fresh prepare 後第一發」樣本（同 §7.16 協議）：

| 指標 | median | 最好 | 最差 | vs 基準（median） |
|---|---:|---:|---:|---:|
| FAT 建立 2 MB | 9,544 | 10,083 | 7,599 | **−7.2%**（最好 −1.9%） |
| FAT 覆寫 2 MB | 9,589 | 10,512 | 8,445 | **−7.8%**（最好 **+1.0%**） |
| FAT 讀 2 MB | 15,676 | 15,976 | 15,508 | −0.0% |

→ 誠實講：**median 係 −7～8%，唔係 +1%**；+1.0% 係 25 個樣本中最靚一次。全部仍在
「≤10%」之內，讀取一直係基準水平（15.5–16.0 MB/s，做對照組）。

**逐項歸因（受控對照，唔係猜）**

| 改動 | 證據 |
|---|---|
| FS cluster 32→64 KB | FATFS `disk_write` 139 calls→81 calls／2 MB（基準 83）；FAT 寫 7.8→8.9–9.5 MB/s（+14～20%） |
| data area 4 KB 對齊 | align=0 → align=8：8.84→9.53 MB/s（+7～9%），最好 10.0–10.5 |
| fresh format 協議 | dirty 卡連跑 10.5→9.0→4.2 MB/s；fresh 後 9.4–10.5。raw MBR-gap（未 TRIM）4.5–9.1 vs erase 區 10.1–10.2 |

合計：首測 7,806 → median 9,589（**+22.8%**）、最好 10,512（+34.7%）。所以「回升」
係：**cluster 設定（最大）+ data 對齊（中）+ 量測協議/卡 erase 狀態（大、但屬量測條件）**，
唔係 production driver 改動。

**B. Runtime 健康**

- boot B01–B11 全 ok（fresh 149.95 ms；B02 storage+cfg 149.9 ms 几乎全係 SD init＋mount）。
- `hwcheck` 12 條 claim（SDIO 6＋PIN 6）、**零 GPIO conflict**；WDT 5 s panic 兩個
  IDLE 都有檢查；heap 87,375 B、PSRAM 8,371,968 B；static bss 177,968／data 40,779。
- 9 個 task（見 C）；log 喺 prepare+bench 全程 produced 23→23（0 新行、dropped 0）；
  動作表 81 條。
- SD：4-bit 40 MHz、30,436 MB、64 KB cluster、4 KB aligned、discard+FULE。

**今次修好嘅問題**

- **`/data/cache` 從來冇人建** → 每次開機 `state` 都 `E NCSTATE 寫入開檔失敗`
  （`NC_STATE_PATH=/data/cache/state.ncst`，但 FAT 映像冇空目錄）。已喺
  `nc_state_file.c` 寫入前 `ensure_parent_dir()`（EEXIST 當成功）；實測之後
  `NCSTATE hit：11 筆、89 B`、`/cache/state.ncst` 89 B 存在，B02 由 410 ms（首次建
  cache）→ 149.9 ms（之後）。
- `status rt` 加 **`core`** 欄（task affinity）：本板開
  `CONFIG_FREERTOS_USE_STATS_FORMATTING_FUNCTIONS`＋`CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID`
  （只係 task list 幾 byte，診斷用）。

**未清乾淨清單（已確認，未改）**

1. **tests 映像仍然 link I80**：lab test_action 有 `0xF030 I80_DMA` 測試指令
   （`#include "esp_lcd_io_i80.h"`）→ IDF `esp_lcd` I80 bus driver 入 image
   （`esp_lcd_new_i80_bus`…）。**release 冇 lab 就唔會**；要清就 gate 呢個測試指令。
2. **pixel nce 物件（~0.6 KB）**：`main.c status_put_nce()` 無條件引用
   `nc_px_nce_last/seq/bytes`，即使 `CONFIG_NETCORE_PIXEL=n` 都 pull 一小塊 pixel；
   可 gate 喺 `CONFIG_NETCORE_PIXEL || NC_ENABLE_TESTS`。
3. **`drv_i80` 組件仍然編譯**（archive 16 個符號）但 final ELF **冇 pull**（0 B，
   死代碼）；建議 component CMakeLists `if(CONFIG_NETCORE_PIXEL)` 排除。
4. **hardware.json/wiring.json 有 enable=1 但冇 driver**：SPI×2、I2C、ENC（PIN 有
   claim）；runtime 只有 12 條 claim → 呢啲腳位唔會初始化（文件化用途，但 config 同
   runtime 唔一致）。
5. **ncm 噪音**：冇 module 時 ncm task 照宣告 → `on_start 失敗 ESP_ERR_NOT_FOUND`
   一行 E log；建議 0 module 時唔宣告。
6. **config hash 唔一致**：`FAT 的 hardware/driver.json 同 build-time 預置唔同
   （fat=0x1f41f8f7 build=0xeb60e55e）`→ activation 表屬舊 build；enable 類改動要
   rebuild。要清就重生 `/data/config` 對齊 build preset。
7. SD_HOST `input line delay not supported` ×2（S3 host 無 input delay，fallback 0）
   ——無害但每次開機兩行 W。
8. esptool 直燒後要 `--after watchdog-reset`（§7.460 已記）。

**C. 跨核心清單（runtime 實測，`status rt` core 欄）**

| core | tasks（prio） |
|---|---|
| **core0** | main(1)、decode0(8)、hw_gpio(6)、nc_log(2)、esp_timer(22)、ipc0(24)、IDLE0(0) |
| **core1** | ipc1(24)、IDLE1(0) —— **冇工作** |

- 9 個 task **全部 pinned**，冇任何 `core=-1`（unpinned）→ 現時**冇任務喺兩個 core
  之間遷移**。
- 任務管理器仍支援 `CORE_ANY`（`xTaskCreate` 浮動）；`tasks.json` 嘅 affinity 可以
  把 hw_gpio／net 派去 core1（router 現時只有 usb0→core0、nctx→core0，所以 decode1
  未開）。
- 現存跨核共享點：`nc4` bus 嘅 mutex（decode 同各 line 生產者共用）、IDF
  `ipc0/ipc1`、esp_timer callbacks（core0）。日後若開 decode1（core1）或 pixel
  pipeline（core1），要繼續守 bus mutex 同 buffer 擁有權契約。

> **2026-11-30 更正（見 §7.464）**：nce 屬 pixel effect 任務（唔應該由 main 無條件引用）；
> I80 已用自家 `drv_i80`、tests 映像舊 esp_lcd 測試已移除；hardware/wiring config 唔係
> 資源緩衝 cache，亦同跨核心無關（跨核只指 task affinity）。


---

### 7.464 2026-11-30（按用戶指正修正：nce 歸屬、I80／esp_lcd、create 分解、資源 vs 跨核）

**1. pixel nce 物件（用戶指正：佢係效果器一部分、應跟 pixel effect 任務，唔應由 main 引用）**

之前 `main.c` 無條件 `#include "nc_px_nce.h"` ＋ `status_put_nce()` → 即使
`CONFIG_NETCORE_PIXEL=n`，`libpixel.a` 嘅 nce/layout 物件都會被 pull 入 image。

已改：
- main 嘅 include／forward decl／status block／實作全部 gate 喺
  `CONFIG_NETCORE_PIXEL`；pixel 關 → **ELF 0 個 `nc_px_*` 符號**、`status '?'` 冇
  "nce" key（`status nce` 回 `{}`）。
- `status_put_nce()` 由「copy 12 B payload」改成**只讀 `pub`／`px` 32-bit 計數**：
  nce 係「單 writer（ncm 模組任務）／單 reader（pixel effect 任務）」雙緩衝契約，
  decode 任務再 copy 一份就變第二個 reader（跨核競態）。
- lab `test_ncm_action` 嘅 nce init／publish 同樣 gate 喺 `CONFIG_NETCORE_PIXEL`。

**仍然存在、要你決定嘅跨核事實**：nce writer = `ncm` 模組任務（`NCM_TASK_CORE=1`），
consumer = `pixel_effect_task` effect loop（`.core=0`）→ **nce 實際係 core1 → core0
跨核**；buffer 先 alloc PSRAM（fallback internal），目前只有 compiler barrier、冇
cache msync。要「跟隨 effect core」有三個做法：(a) `ncm` 任務改 pin core0（WAMR 會同
decode 爭 core0）；(b) effect loop 改 core1（改 pipeline 排程）；(c) 保持跨核但 buffer
改 internal／加 msync。**未改**，因為會影響 WAMR 執行同 pipeline 效能，等你揀。

**2. I80／esp_lcd（用戶指正：我哋最後自己寫了驅動，應該完全離開 esp_lcd）**

- Production 路徑：`drv_i80` 有兩個實作——`nc_i80_drv.c`（esp_lcd 版，未開 DIRECT 時
  fallback）同 `nc_i80_drv_direct.c`（**自家直接寫 LCD_CAM**）。preset
  `ports/presets/s3-generic-psram/sdkconfig.defaults`、`s3-generic-nopsram` 已開
  `CONFIG_NETCORE_PIXEL_I80_DIRECT=y` → pixel 板 production 用自家驅動。
- **tests 映像仲 link esp_lcd 嘅原因**：lab 舊 `0xF030 I80_DMA` 測試（2026-11 寫，
  當時用 `esp_lcd_panel_io_i80`）仍然留喺 `test_action`，`#include "esp_lcd_io_i80.h"`
  → pull IDF esp_lcd I80。
- 已移除整個 0xF030 測試（連 include／table 項）。驗證：tests 映像
  `esp_lcd_*` 符號 **0 個**、`esp_lcd_new_i80_bus`／`panel_io_i80` 全冇；map 只剩
  linker `LOAD libesp_lcd.a`（冇 member pull，0 B）。
- 注意：0xF030 嘅歷史數字仍喺註記（`buffer-patterns.md`、`led-controller-plan.md`、
  `wifi-espnow-led-tests.md`）；要重測 I80 DMA 應該改用 `drv_i80` API（`nc_i80_drv_*`，
  install→slot_buf→submit→slot_done），唔好再用 esp_lcd。

**3. FAT 建立 2 MB 為何冇 4K／16K／32K／64K 分解（用戶問）**

因為**協議上「建立」只量一種 chunk**：`0xF012` 建立 = `fopen("wb")` ＋ 64 KB
`fwrite` 迴圈 ＋ `fclose`，一個數字；4K／16K／64K 係 `0xF018 WR_SWEEP` 量**覆寫**
（唔係建立），32K 只有 `0xF019 STAGE` 有（而且 32／64 KB 因內部 DMA 限制跑唔到）。
2026-11-07 基準表同樣只有一個 create 數字。要 create-per-chunk 可以加
`0xF01x CREATE_SWEEP`（lab only）——未做，講聲就加。

**4. hardware.json／wiring.json 係配置，唔係資源緩衝 cache，亦唔關跨核心（用戶問）**

- 兩個 JSON 係**配置**：B02 parse 成 typed cfg（pins／sdio／spi／i2c／uart／pwm），
  driver 據此 claim 腳位；boot `hwcheck` 12 條 claim（SDIO 6＋PIN 6）就係佢嘅產物。
- **資源緩衝**係另一條路：component 用 `nc_res`／provides 宣告 → memory plan 統一
  carve（`status mem.plan`：`nc4.reply0` 2,615 B PSRAM、`usb.rx` 4,128 B internal；
  `status provides` 同 `status mem` 可查）。hardware.json 唔會產生 buffer。
- **跨核心**只指 task affinity（`status rt` 嘅 `core` 欄；-1=unpinned）。hardware
  config 冇 core 概念。之前 §7.463 把「SPI/I2C/ENC enable=1 但冇 driver」放喺
  「未清乾淨」係指 **config 同 runtime 唔一致（冇 claim）**，唔係跨核；措辭已喺
  §7.463 更正。

**今次驗證**：build rc=0；tests 映像 `nm`：`esp_lcd_*`=0、`nc_px_*`=0；
開機正常（B01–B11 ok、9 tasks 全部 pinned）；`status '?'` 冇 "nce"；
host tests 全過；commit 未 push。


---

### 7.465 2026-11-30（按用戶指示：ncm 核心交任務管理器、.ncc 快取語義、SD create 甜蜜點、I80 舊測試捨棄）

**1. ncm 係「任務管理器同一層」的載入器，唔再自己揀核心（已改）**

- 移除 `NCM_TASK_CORE 1` 寫死：ncm loop 改 `.core = NC_TASK_CORE_ANY`（`-1`），
  `nc_mod_set_task_placement(NC_TASK_CORE_ANY, prio)`。
- 插件任務（`kind=normal`）嘅核由 **tasks.json affinity** 決定（任務管理器收斂）；
  effect 插件唔係獨立 task，跟 ncm task 當刻所在核執行；manifest 寫嘅 core 只當
  提示（CORE_ANY 時唔再硬性拒絕，見 `nc_mod.c`）。
- **冇模組時**：arena=0 → 唔宣告（省 32 KB PSRAM）、`on_start` 回
  `ESP_ERR_NOT_FOUND` → 任務管理器改為 log `W [ncm] 未啟動：冇工作／缺資源`，
  唔再係 `E on_start 失敗`；loop 唔建立。所以「唔啟動就唔會有宣告／資源」成立。
- **未做（要你決定）**：真正「臨時核心資源池」——ncm 開機載入／編譯完如果想歸還核心，
  要喺 task manager 加 borrow/return（ncm 用「用完即還」模式；有 live 模組時才長期
  佔 loop）。現時 ncm loop 只喺有模組時存在，但一旦存在就長期跑（module tick）。
- pixel pipeline 嘅 `.core`（effect=0／paint=1／encode-render=CONFIG_NETCORE_PIXEL_CORE）
  係**默認值**，NORMAL 任務可以用 tasks.json affinity 調配（tm 有收斂邏輯）；如要連
  默認值都交 config，講聲再改。

**2. `.ncc`（layout cache）語義（用戶問：唔啟動唔應該入 cache）**

- `.ncc` 只由 **pixel_paint_task** 喺 pixel 開啟、mode／map／effects 有實際內容時寫
  （`/data/cache/<key>.ncc`＋`names.ncc`）；key = mode_hash＋map_hash＋px＋assets_hash。
- 改 effects／map／mode → key 變 → 舊 `.ncc` 由 `cache_cleanup_stale()` 刪（唔會無限
  累積）；pixel 關 → paint task 唔存在 → **完全唔會寫 `.ncc`**。
- 即係：唔啟用 → 唔產生 cache；要啟用 → 改 `/data/pixel/...` 檔案＋重啟（build 時
  重新掃描）。同 `state.ncst`（state 派生快取）係同一個 `/data/cache` 目錄但唔同檔；
  上次加 `mkdir /data/cache` 係為 `state.ncst`，唔會令停用嘅 pixel 產生 `.ncc`。

**3. SD 建檔吞吐 vs chunk（新 `0xF043 SD_CREATE_SWEEP`；每次 fresh prepare）**

| fwrite chunk | 建檔吞吐 |
|---:|---:|
| 4 KB | 2,034 KB/s |
| 8 KB | 3,413 KB/s |
| 16 KB | 4,912 KB/s |
| 32 KB | **7,752 KB/s（64 K 的 80%）** |
| 64 KB | 9,662 KB/s |

（同 session 一次過 sweep：1,971／3,296／4,968／7,598／9,709，趨勢一致。）
結論：64 KB 唔係唯一選擇——**32 KB 已經有 64 K 的 80% 吞吐、buffer 少一半**；
16 KB 只剩 51%。要平價 buffer 就 32 KB；要最大吞吐就 64 KB。工具：
`tools/sd_bench.py create [--chunk-kb N]`（每次量之前 `prepare --yes` 保持乾淨卡）。

**4. I80 舊測試：完全捨棄**

lab `0xF030 I80_DMA`（esp_lcd 版）已移除，tests 映像 `esp_lcd_*` 符號 0 個；
production 用自家 `drv_i80` DIRECT（preset 已開）。歷史數字保留在
`buffer-patterns.md`／`led-controller-plan.md`／`wifi-espnow-led-tests.md`（已標註
指令已移除），新測試一律用 `nc_i80_drv_*`。

**驗證**：build rc=0；開機 ncm 只餘 W「未啟動：冇工作／缺資源」、冇 E；
`status rt` 9 tasks 全 pinned；`0xF043` 量到上面數字；host tests 全過；未 push。


---

### 7.466 2026-11-30（config 也走「runtime 生效」：實測 enable 改檔案＋reboot 就得；status act 分 build/run；nce 只餵效果器）

**1. config 設定：同 `.ncc`／state 一樣係 runtime 行為（實測）**

- 我哋嘅 `hardware.json`／`driver.json` **型別化段**（ETH／SDIO／PIN／PWM／UART／I80��SPI、
  LED）一直係 runtime parse＋覆蓋；**enable 改完 reboot 即生效、唔使重 build**。
- **實測**（2026-11-30）：`/data/config/hardware.json` 將 `PIN.enable` 由 1 改 0 → 上傳
  ＋reboot（冇 rebuild）→ boot log `hwcheck` claims **12 → 6**（只剩 SDIO 6 條）；
  改回 1 → reboot → claims 回復 12。證明 runtime 生效。
- 之前句「改 enable 要重 build」係**講錯／過時**：真相係——
  * **已型別＋有 driver** 嘅段：改檔案＋reboot 即生效；
  * **未型別段**（I2C／I2S／ENC／XL9555…，`nc_cfg_types.h` 明寫只計 unknown）：
    寫 `enable=1` 都**唔會生效**，要加型別＋driver（rebuild）先得；
  * build-time `s_act[]` 表只係**診斷對照**，唔係開機決策。
- `status cfg` 已改：`act.build_en`（build 表）同 `act.run_en／act.run`（今次真正生效，
  由 typed cfg 計）並列；警告文字改成上面嗰套。實例：build = `pin,sdio,spi,i2c,enc,usb`
  （6），run = `pin,sdio,spi,usb`（4）——i2c／enc 因為未型別所以唔生效。
- 同 `.ncc`／state 模式一致：**未啟用／未支援 → 唔宣告、唔生效、唔入 cache**；
  state 係派生 cache（`state.ncst`，key = cfg src_hash），config 就直接 parse
  （`status cfg.t.cfg_us` 實測 ~28 ms；如果之後想省呢 28 ms，可照 state 做一個
  「cfg 派生快取」——未有需要，未做）。

**2. nce 只餵效果器，之後係配對→畫波→reader（更正我之前嘅講法）**

- 全 firmware 只有 `pixel_effect_task` 讀 nce（`nc_px_nce_latest`／`to_vals`），
  冇第二條 reader 路徑。正確資料流：
  `插件效果（ncm task tick 內嘅 WAMR 模組）→ publish nce → 效果器 pixel_effect_task
  → 配對層 pixel_paint_task（舊名 pair；抖動已併入）→ 畫波層 pixel_encode_task
  （舊名 wave）→ reader／推送 render_task（push）`。
- 所以 nce 嘅跨核問題只存在「ncm task（writer）→ pixel_effect_task（consumer）」
  一段；effect 之後嘅階段全部係 ring／buffer 契約，冇 nce。之前我把成條 pipeline
  講成 writer→reader 係唔準，已更正。

**驗證**：build rc=0；`status cfg` JSON 合法（`act.build_en`/`run_en` 同時出現）；
PIN toggle 實測 12↔6 claims；host tests 全過；未 push。


---

### 7.467 2026-11-30（ncm 係常駐嗎？只有 effect 類需要佢；單 live → 建議臨時 host 而唔係雙核常駐）

**事實（由 code 確認）**

- **ncm task 係常駐 host，但只喺「有 live effect 模組」期間**：
  `nc_mod_task()` 係 for(;;) loop，每 tick `nc_mod_tick()` 叫 live 模組一次
  （effect 類，`publish_hook=true` → 會 publish `.nce`），亦負責「兩幀後釋放舊
  模組」。冇任何模組時 task 根本唔宣告／唔啟動（§7.465 已改）。
- **只有 effect 類需要 ncm host**：task 類模組（`kind=task`）有自己 attach 嘅
  `module_loop`（由任務管理器按 fps 起 task），`slot_tick(..., false)` →
  **唔會 publish nce、亦唔經 ncm tick**；佢哋嘅核由 **tasks.json affinity** 決定。
- 現時 ncm 係**單一全域實例**：一個 arena、一個 WAMR backend、一個 `s_live`；
  effect 模組直接喺 ncm task context 執行 → 「effect 嘅核」＝ ncm host 嘅核。
- **任務管理器目前冇 runtime set_core 能力**（`nc_task.h` 明寫「跑在哪個核是開機時
  決定的（宣告的 affinity＋router）」）→ 所以「隨時把任務調去另一核」**現時唔會發生**；
  如將來加呢個能力，才需要 host 跟隨／雙 host。
- 已加診斷：ncm loop 第一 tick 印 `ncm host core=X`；若 effect manifest 宣告
  core 同實際 host core 唔同會出 W（CORE_ANY 之前係靜靜跳過檢查）。

**選項**

| 方案 | 內容 | 代價 |
|---|---|---|
| **(A) 臨時 host（推薦）** | live effect 同時只有一個 → 開 effect 時喺佢要嘅 core 建 ncm host（borrow core），停止／卸載就收返（return）。符合「用完釋放避免碎片」 | 要 task manager 借還核心 API（或 ncm 自管 `xTaskCreatePinnedToCore` host）；tm 現時未有 runtime 調核 |
| **(B) 雙核常駐 host** | ncm0＋ncm1 各一套 arena／WAMR／`s_live`，兩核可同時播 effect | `nc_mod` 由 singleton 改 per-core context（大 refactor）、RAM×2、兩個常駐 task |
| **(C) 單 host＋開機揀核** | 依 effect manifest core／config 喺 boot 決定 host 核 | 最簡單，但唔支援 runtime 換核 |

**建議**：(A)。因為 effect 係單 live，任何時間最多需要一個 host；兩核常駐只有
「同時兩核都要效果器」才值得，而目前 pipeline 設計係單一 effect。

**現況**：ncm loop 用 `CORE_ANY`（未綁核），0 模組時 host 唔存在（本板冇模組，
所以 effect 路徑未能實機驗）；build/flash 正常。`status` 未顯示 ncm host core —
需要時可以加落 `status ncm`。


---

### 7.468 2026-11-30（效果插件改由 pixel_effect_task 控制：ncm 只做載入器，唔再係常駐 host）

**按用戶定案**：「把它變成個函數由 pixel_effect_task 去控制」——effect 插件嘅
tick 由效果器驅動，ncm 退返做「掃描／載入／卸載」嘅載入器。

**實作**

- 新增 `sw/pixel` 的單 slot hook：`nc_px_effect_hook.h/.c`
  （`nc_px_effect_set_tick_hook()`／`nc_px_effect_tick_hook()`）。
- `pixel_effect_task` 嘅 `effect_loop` 每圈喺自己 core 叫一次 hook；nce 嘅
  `publish` 就喺同一個 context/core 發生（writer=consumer 同核，冇跨核 mailbox）。
- ncm `on_start` 喺 `CONFIG_NETCORE_CONTENT` 之下註冊 `ncm_effect_tick()`：
  按 manifest fps rate-limit（`nc_mod_period_ms()`）之後叫 `nc_mod_tick()`。
- **CONTENT 開**：ncm task `nloops=0` —— 冇常駐 ncm host loop，只有 on_start（拿
  arena／註冊）＋ post_start（載入模組）。effect 插件 lifecycle／retire 跟住
  effect loop 行。
- **CONTENT 關**（本板現況）：保留舊 ncm loop fallback（`nc_mod_task()`），冇模組時
  照樣唔啟動；所以冇 pixel 嘅板行為不變。
- 診斷：`ncm_log_summary()` 喺第一次效果器 tick 時印 scan／load 摘要；若 effect
  manifest 宣告 core 同效果器實際 core 唔同會出 W（之前 CORE_ANY 靜靜跳過）。

**驗證**

- content-off（本板 tests 映像）build rc=0、flash 後開機正常（app 4b137bc7）。
- **content-on compile check**（另開 build dir＋sdkconfig 開 `CONFIG_NETCORE_PIXEL=y`
  / `CONFIG_NETCORE_CONTENT=y`）：build rc=0，ELF 有
  `nc_px_effect_set_tick_hook`／`nc_px_effect_tick_hook` 符號。
- **未做**：真機 effect 路徑（需要 pixel 板＋`.nce` 模組檔；本板冇），所以
  「effect task 叫插件 tick → publish nce → pair/wave/render」全程未有實機數據；
  content-off fallback 亦未用真模組 soak。

**仍然待決**：nce buffer（PSRAM）喺 effect 同 task 類模組之間嘅 coherency；以及
task 類插件嘅 loop 仍由任務管理器管（core 由 tasks.json 決定）——effect 已經同
效果器同 core，task 類本身 independent。


---

### 7.469 2026-11-30（完整模型：任務管理器叫 ncm 掃 .nct／效果器叫 ncm 掃 .nce；之後各自獨立，ncm 按需服務）

**按用戶定案**：
> 任務管理器叫 ncm 掃描任務插件 `.nct` → 處理（attach 任務）→ 效果器叫 ncm 掃描
> 效果插件 `.nce` → 處理 → 之後各自獨立運作；有需要就找 ncm 執行一些東西。

**實作（CONTENT 開時）**

1. `nc_mod` 新增**分組掃描** API：
   - `nc_mod_scan_tasks()`：`/data/tasks`＋`/data/lab/tasks`（`.nct`）
   - `nc_mod_scan_effects()`：`/data/pixel/effects`＋`/data/lab/effects`（`.nce`）
   - `nc_mod_scan_all()` 保留（declare 階段計 arena／legacy fallback）。
2. **任務管理器（post-start）叫 ncm 掃任務插件**：
   `ncm_post_start` → `ncm_load_tasks()`：掃 `.nct` → `nc_mod_merge_cfg()`（tasks.json
   level／affinity）→ `nc_mod_load_all()` → 每個經 `nc_task_attach()` 登記自己 loop，
   **之後獨立運作**（core 由 tasks.json 決定，唔經 ncm）。
3. **效果器叫 ncm 掃效果插件**：
   `pixel_effect_task` loop 開始前叫新的 load hook（`nc_px_effect_set_load_hook`）；
   ncm 提供 `ncm_effect_load()`：掃 `.nce` → 載入 → `nc_mod_select()` 揀第一個做 live。
   之後效果器每圈叫 tick hook（`ncm_effect_tick()`，按 manifest fps rate-limit →
   `nc_mod_tick()`）；nce publish 喺效果器自己 core。
4. **ncm 不再常駐**：CONTENT 開時 ncm task `nloops=0`；佢只係「一堆 API＋開機處理」
   （load/unload/select/status），有需要先叫。CONTENT 關（本板）保留舊 fallback：
   boot 一次過載入全部＋ncm loop tick。
5. 記憶體：arena 仍然喺 declare（B06）掃全部檔案計大小；任務／效果載入共用 arena
   （sequential alloc），單 live effect 模型不變。

**驗證**

- content-off（本板 tests 映像）：build rc=0、flash 後開機正常（app 59f4ec1c）、
  9 tasks 全 pinned。
- content-on compile check（另 build dir，PIXEL/CONTENT=y）：build rc=0，ELF 有
  `nc_px_effect_set_load_hook` 等符號。
- **未驗**：真機 `.nct`／`.nce` 模組（本板冇檔＋冇 pixel 板），所以「掃描→attach→
  獨立跑→按需叫 ncm」全程未有實機數據；要驗就要 pixel 板＋模組檔。

**仍然待決**：nce buffer coherency（PSRAM vs internal）；task 類插件 loop 由任務
管理器按 tasks.json 派核（已獨立）。


---

### 7.470 2026-11-30（最終身體檢查：逐條對「設計理念」審計；修咗 7 項，列 8 項待決）

審計標準（由本 session 用戶指示歸納）：① 唔可以靜靜失效／fallback；② 全部任務可調配
核心、唔好寫死；③ config 改檔＋reboot 生效、generated mirror 係唯一來源；④ ncm 只係
載入器／按需服務，唔常駐；⑤ driver 層純硬件、唔識上層；⑥ lab／release 分離；⑦ 禁死
代碼入 image；⑧ 文件／status 要講真相；⑨ 全部 gate 綠（host／lab_gate／board／sync／
preset／build warnings）。

**A. 今次檢查發現並已修（7 項）**

1. **`status rt` core 顯示 2147483647**：FreeRTOS `tskNO_AFFINITY`（0x7FFFFFFF）被原樣
   輸出，同文件講「-1=可遷移」不符 → status 映射回 -1（實測 hw_gpio = -1）。
2. **hw_gpio（SYSTEM task）`.core = 0` 寫死**：SYSTEM task 唔受 tasks.json 管（`nc_task.c`：
   「房東…config 管不到」）→ 真·硬限制。改 `NC_TASK_CORE_ANY`（實測 status 顯示 -1）。
3. **未型別 hardware 段靜靜失效**：I2C／I2S／ENC／XL9555／USB 喺 `root_keys` 內（唔計
   unknown）但冇 struct／driver，enable=1 完全冇效果亦冇警告。新增 boot `W`（本板見
   I2C／ENC／USB 三行 W）——「唔可以靜靜失效」。
4. **project config 同 generated mirror 漂移**：手改過 project data/config 令
   `sync_*_presets --check` DRIFT、board check 警告。根因係 `ports/hardware/.../driver.json`
   仍留 mp 年代 `USB` 段（generator 會生成、validator 唔認；USB 真相係 wiring USB＋
   system links）。已移除 stale USB、用 sync 工具重生 mirror → **board check 0 warnings、
   sync --check 0 drift、status cfg.act.match = 1**（FAT mirror == build preset）。
5. **Build warnings**（main.c 未用 json/off/first、lab target_fs）→ build 0 warnings。
6. **Stale 註解**（ncm「renderer」、nc_mod「由 ncm task 每 tick 叫」）→ 改成
   「載入器／服務」「由效果器每圈叫」。
7. （前幾輪修、今次覆核 OK）nce 只屬 pixel；I80 esp_lcd 舊測試全刪；config act build/run；
   ncm 只 API＋按需；release 冇 lab。

**B. 仍然存在、未修（連原因；屬設計決策）**

1. **pixel pipeline 默認 core 寫死**：effect=0、paint=1（encode/render 用
   `CONFIG_NETCORE_PIXEL_CORE`）。佢哋係 NORMAL task，tasks.json affinity 可以覆蓋（tm
   有收斂），但默認值係硬編碼；要連默認都 config 就要加欄位/Kconfig。
2. **SYSTEM task 唔可以由 config 改**：`nc4`／`net`／`ncm` 等 SYSTEM task 照 C 宣告跑
   （房東契約）。hw_gpio 已改 CORE_ANY，但其他 SYSTEM task 揀核仍寫死——若「全部任務
   可調配」包括 SYSTEM，要加 config 支援。
3. **`nc_mod` 全域狀態冇鎖**：effect tick（core X）／post-start loader／STATUS（decode
   core）／task attach 都可能同時 call（`s_live`／`s_mods`／`s_arena`），冇 mutex →
   跨核 race 風險（而家 0 模組所以未爆）。修法：public API 包 recursive mutex。
4. **ncm 單一 arena**（任務＋效果插件共用，B06 掃全部檔計大小）——要更獨立可控就拆
   兩個 pool（ncm.task.arena／ncm.effect.arena）。
5. **ncm 冇模組時仍宣告一輪**：`on_start` 回 NOT_FOUND → tm W「未啟動」，但 task 仍喺
   declaration 表出現；要做到連宣告都冇，要 `.enabled` 鈎／延後註冊。
6. **dead component 仍編譯**：pixel／pixel_*_task／render_task／effect_bench／drv_i80
   即使 CONFIG off 都編譯成 archive（pixel 1.2 MB 等），但**冇 link 入 ELF**（release／
   tests nm 0 symbols）；屬 build-time 衛生，唔影響 runtime。
7. `status tasks` 回 `block_too_big`（hint 0x1005）——status UX 小不一致。
8. **未驗真機**：effect／task plugin runtime、content-on、`.nct/.nce` 掃描→attach→
   獨立跑流程（要 pixel 板＋模組檔）；SD 4 KB 寫入卡限制（已另記）。

**C. 已符合理念（抽樣證據）**

- driver 層純淨：6 個 driver（drv_i80／pwm／sd／spi_led／uart／usb）include 上層
  （cfg／hw／task／pixel／status）= **0**。
- lab gate OK；release build（另 build dir）rc=0、warnings=0、bin 712,912 B、
  ELF 內 lab／test／pixel／ncm 符號 **0**；map 冇 libtest_action。
- runtime：9 tasks、只有 hw_gpio unpinned（刻意）、log 0 新行、hwcheck 12 claims 零 conflict；
  本板 cfg.act：build_en 6（pin,sdio,usb,spi,i2c,enc） vs run_en 4（pin,sdio,spi,usb）
  —— i2c／enc 未型別如實反映。
- gates：host tests 全過、board check 0 errors（23 個其他板 pre-existing warnings）、
  sync_hw 0 drift、sync_drv 0 drift、preset_check OK、build 0 warnings。
- config：改檔＋reboot 生效（PIN.enable 實測 12↔6 claims）；FAT mirror==build preset
  （act.match=1）。
- 文件：README 加「config 係生成 mirror＋未型別段會 W」；AGENTS 維護表更新。


---

### 7.471 2026-11-30（按用戶定案：pixel pipeline 核心全部交 tasks.json；SYSTEM 任務輕量化檢視；三項「接受/不做」；兩項下一輪）

**1. pixel pipeline 核心：全部交任務管理器（唔寫死）**

- 四個 pipeline task 嘅 loop `.core` 由硬編碼改 **`NC_TASK_CORE_ANY`**：
  - `pixel_effect_task`（effect）本來 `.core = 0`
  - `pixel_paint_task`（pair）本來 `.core = 1`
  - `pixel_encode_task`（wave）本來 `CONFIG_NETCORE_PIXEL_CORE`
  - `render_task`（push）本來 `CONFIG_NETCORE_PIXEL_CORE`
- NORMAL task 核心一直由 **tasks.json affinity** 決定；冇 config 條目 = `(0,0)` = 唔跑；
  任務管理器 `append_missing_to_cfg()` 會自動補**用戶指定嘅同一格式**：
  `{ "name": "pixel_paint_task", "level": -1, "affinity": [0, 0], "prio": 3 }`
  → 「任務管理器有鐵（entry）但唔啟動，用戶決定點用、喺邊個核跑」。
- 現在 production 嘅 **NORMAL task 冇任何 `.core = 0/1`**（grep 證據）；
  `CONFIG_NETCORE_PIXEL_CORE` 已完全冇人用 → **Kconfig 符號＋兩個 project override 一併移除**
  （避免死 config 靜靜無效）。
- 驗證：content-off／content-on build 都 rc=0、warnings=0（content-on 另外修咗
  `nc_render_task.c` 一個 unused variable warning）。Runtime 驗證見下面「意外」。

**2. SYSTEM 任務（房東）輕量檢視**

- 用戶定案：SYSTEM 係房東、config 管不到可以接受，但應該係**超輕量啟動器／基礎服務**：
  - `nc4`：兩個 per-core decoder（decode0 core0；decode1 只有 router 有 core1 路線才開）
    → 解碼器行為由雙核處理，符合。
  - `net`：**loops = 0**，只做開機線路／路由註冊（boot log `tm cfg net level=1
    affinity=(-1,-1)`）；實際收發由 decoder／buffer 合作。
  - `ncm`：CONTENT 開時 `nloops = 0`，只剩 functions（tm 掃 `.nct`、效果器掃 `.nce`）；
    冇模組 → `on_start ESP_ERR_NOT_FOUND` → `W 未啟動：冇工作／缺資源`。
  - `hw_gpio`：SYSTEM 但已改 `NC_TASK_CORE_ANY`（唔寫死）。
- 仍然由 C 宣告核心嘅 SYSTEM 任務（nc4/net 等）＝房東契約，已接受；不再另行改 config。

**3. 三項「接受／不做」（用戶定案，記錄不再當違規）**

- **ncm 單一 arena**：可以拆但非必要——arena 只係資源，同核心／任務運作無關 → **不做**。
- **ncm 冇模組仍宣告一輪**（on_start NOT_FOUND → W）：無論如何都會執行一輪，冇問題 →
  **保留現狀**（只係 W，唔再係 E）。
- **dead component 仍編譯**（pixel／pixel_*_task／render_task／effect_bench／drv_i80）：
  用戶定義佢哋係**核心常用、性能要求高嘅單元**，正式屬**底層任務**；臨時性嘅才用模組形態
  → **唔當問題、唔加 CMake gate**。

**4. 下一輪處理（已寫入文件）**

- `status tasks` 回 `block_too_big`（hint `0x1005`）→ status UX 小不一致，下一輪修。
- 真機 `.nct/.nce` plugin 流程驗證（掃描→attach→獨立跑→按需叫 ncm；要 pixel 板＋模組檔），
  下一輪做。

**5. 驗證與意外（重要）**

- content-off／content-on build rc=0、warnings=0；host tests、board check（0 errors，
  23 個其他板 pre-existing warnings）、sync_hw/sync_drv 0 drift、preset_check OK。
- **意外**：做 runtime 驗證時，原 Control-Panel-F 嘅 USJ port 消失，macOS 只剩另一塊
  **4 MB SuperMini 板**（`/dev/cu.usbmodem1401`，PSRAM 未接）；我誤將 Control-Panel-F
  app 燒落 SuperMini（boot loop：`octal_psram: PSRAM chip is not connected`）→ 已用
  `artifacts/build/S3_ESP32-S3-SuperMini` 嘅完整 image（bootloader/partition/
  ota_data/app）恢復，boot log／NC4 正常起返。
- **Control-Panel-F 今次冇重新連上**，所以最新 firmware（pixel core CORE_ANY 等）嘅
  runtime 驗證未做，只有 build＋gates 證據；下次要用 16 MB flash／8 MB PSRAM 嗰塊板確認
  （可用 esptool chip_id＋flash size 分辨）。

---

### 7.472 2026-11-30（測試任務環境就緒：一線半雙工 bridge／按 ADDR 轉寄＋OTA／3 板 FPS 長跑；未上板）

**背景（用家原話歸納）**：SuperMini 三塊板，一塊 Master。測試 (a) IO1=TX／IO2=RX
一線半雙工：Master 由 USB 收幀、按 ADDR 轉寄去 UART 並自己解碼，令 PC 可以控制
Slave 的 OTA；(b) 三塊 MCU 超長時間同步跑，看 render 有冇忠實執行設定的播放間隔、
丟幾多步。第一步只要「可以 OTA 的測試環境」，硬件之後才接。

**A. 環境（macOS）**

- `bash tools/hosttest/run_all.sh` **30/30**（含新 `link_test` 回音 9 個 case）。
- IDF **v6.1.1**（`~/esp/esp-idf`）；兩個 image build rc=0：
  - `ESP32-S3-SuperMini` **709,888 B**（0xad500；sha256 `793d8c37…`）
  - `ESP32-S3-SuperMini-16lane` **803,632 B**（0xc4330；sha256 `6ca80b33…`）
  - 兩個都在主樹用 **`--fresh`** build（commit `18e5cbd`，`git_dirty=false`、
    `idf=v6.1.1`）；舊 build dir 的 `CONFIG_NETCORE_WIFI=y` 已清走（見 E）。
- `tools/ota.py` 新增 `--addr`（預設 0xFFFF，舊行為完全不變）；經橋 OTA 用
  `--addr 0x0011`。

**B. 半雙工回音抑制（production，opt-in）**

- **問題**：一線半雙工 TX／RX 接同一條線，Master 會由自己的 RX 收回剛轉寄出去的幀。
  若那條線有接 decode：單播到本機會執行兩次、廣播會執行兩次、主機看到自己的請求
  被 echo 一次（工具容易誤判、多一倍 USB 流量）。
- **做法**：`nc4_link_set_echo()`／`nc4_link_is_echo()`（`nc4_link.c`）：
  - 只記**經 `nc4_link_send()` 成功交出**的整幀（轉寄）；指紋 = `(長度, 尾 4 B CRC)`；
  - `parser_dispatch()` 在**轉寄與 ADDR 過濾之前**查，命中即整幀丟棄；
  - handler 回覆不經這張表 → 正常回覆永遠唔會被誤殺；
  - 每線 2 格 FIFO、無時間窗（慢速線 115200 都唔會漏）；預設**關**，由
    `system.json` 的 `links[].echo: 1` 明確開（UART TX↔RX 迴路測試反而要靠回音）。
- **可觀察**：`status net` → `links.echo_drop`；開機 log 會印哪條線開了。
- 驗證：`link_test` 加 9 個 case（預設關、命中一次、重複、CRC／長度不同、未登記、
  NULL、`stats reset` 唔清 pending 回音）；host 全綠。

**C. 測試台（lab；唔污染主體）**

- `modules/lab/onewire_ota_lab/`
  - `config/hardware-uart.json`：UART0 TX=IO1／RX=IO2、921600、16 KB ring、`en=-1`。
  - `master.json`（cID 0001；`usb0→[decode0,uart0]`、`uart0→[decode0,usb0]`；`echo:1`）；
    `slave-a.json`（0011）／`slave-b.json`（0012）只收（`usb0`／`uart0`→`decode0`）。
  - **`rx.region = 4224`**：收得落一整幀 OTA WRITE（4,113 B）；預設 1,024 會永遠
    重同步失敗 —— 呢個係 bridge OTA 第一個坑。
  - `owlab.py`：`role`（上傳配置＋reboot＋驗證）、`scan`（按 ADDR 掃）、
    `echo`（讀 `echo_drop` 前後差分判斷硬件有冇回音）、`show`（sys／net）。
  - README：接線假設、位址表、步驟、驗收、已知限制（半雙工冇仲裁、回覆 ADDR =
    `master_cid`）。
- `modules/lab/fps_sync_lab/`
  - `fps_sync.py`：多裝置 `PORT@ADDR`（可同一 port 多 addr＝經橋）；同一刻清零
    0xF081、定時取樣、CSV；算 `missing steps = 主機時間/target − n`、`overrun`／
    `starved`／`bad`、速率 ppm、板間相對 ppm 同相位差。
  - `fpslab_assets.py`：用 NC4 FILE 上傳 project 的 `data/pixel`＋`0xF06F` reload。
  - README：判讀表、晶振漂移的物理限制（10 ppm ≈ 36 ms/小時；要鎖相只有硬 sync
    線／master 廣播 tick／週期 resync 三條路）、驗收與記錄欄位。

**D. 未做（等硬件；接上就跑）**

- `role` 上三塊板 → `scan` 3/3 → `echo` 的 `echo_drop`；
- 經橋 OTA 實測吞吐／SHA（921600 理論上限 92 KB/s；實測未量）＋Master 自己
  `status sys` 只回一次；
- 三塊板 16lane 映像上資產 → `fps_sync.py --check` → 小時級長跑；
- baud 115200／460800／921600 對比；兩塊 Slave 同時回覆碰撞率；
- 本機有 4 MB SuperMini 在 `/dev/cu.usbmodem1401`（上輪留下），但被兩個 python
  程式佔住、且 sandbox 唔准開 tty → 未驗；要用時先關掉佔 port 的程式。

**E. 兩個環境注意（實測）**

- **主樹的 build dir 有舊 sdkconfig（`CONFIG_NETCORE_WIFI=y`）**：同一個 commit
  不 `--fresh` 出 **1,224,416 B**、`--fresh` 出 **709,888 B**，差額 ~500 KB 就是
  Wi-Fi。已用 `--fresh` 重建測試 image；**之後改 sdkconfig／換 project 記得
  `--fresh`**，否則會沿用舊配置（AGENTS §13 已記）。
- 期間另一個 session 亦 commit 了 `e7bb1af`（tasks.json 自動模板 prio 跟 loop
  宣告值）→ 對本測試無影響：橋的 tasks.json 是空的、FPS 的 16lane tasks.json
  明列四條 pixel 任務，兩者都不會用到「自動補寫」那條路徑。


---

### 7.472 2026-11-30（tasks.json 自動模板嘅 prio 跟原本設計；兩塊板重新連上並驗證）

**1. 任務管理器自動補 tasks.json：prio 用固件原本 loop 宣告（唔再硬編 3）**

- 用戶澄清：`{ "name": "pixel_*_task", "level": -1, "affinity": [0,0], "prio": 3 }`
  入面嘅 **prio 3 只係例子**；實際應該跟原本設計（loop 宣告值）。
- `nc_task.c append_missing_to_cfg()`：`prio = s->def->loops[0].prio`（fallback 3）。
  實際值：`pixel_effect_task`／`pixel_paint_task` = `NC_PRIO_OTHERS_MAX-1` = **5**；
  `pixel_encode_task`／`render_task` = `NC_PRIO_OTHERS_MAX` = **6**。
  → 自動補出嚟嘅模板例如
  `{ "name": "pixel_effect_task", "level": -1, "affinity": [0,0], "prio": 5 }`。
- `nc_mod` 任務插件：`attach_module()` 嘅 loop prio 同 `nc_mod_merge_cfg()` 補寫
  cfg 嘅 prio 都改跟 manifest `decl.prio`（冇宣告 fallback 3，同舊行為一致）。
- 用戶仍然有最終決定權：改 tasks.json 嘅 level／affinity／prio 即生效（reboot）。

**2. 順手修 build warning（WS）**

- `bus_net/nc4_line_net.c`：`s_ws_http`／`ws_producer` 喺 `CONFIG_HTTPD_WS_SUPPORT`
  關閉時定義但未用（2 個 warning）→ 加同一 guard；content-off build **0 warnings**。

**3. 兩塊板重新連上（識別清楚，避免再撈亂）**

- `/dev/cu.usbmodem11401` = **Control-Panel-F**（esptool：Flash **16 MB**、
  `h_ps = 8,371,968`、`cid=0x9830`）。
- `/dev/cu.usbmodem1401` = **SuperMini**（Flash **4 MB**、無 PSRAM；上次誤燒
  Control-Panel-F app 後已用 SuperMini build 完整 image 恢復，boot/NC4 正常）。
- 已把最新 tests 映像 flash 去 11401：`fw=49cfab6`、`app=1eb8698e`、`up_s=6`；
  `status rt` 9 tasks、`hw_gpio core=-1`；`status cfg.act` match=1
  （build_en 6：pin,sdio,usb,spi,i2c,enc；run_en 4：pin,sdio,spi,usb）。
- 驗證：content-off build rc=0/warnings=0（已 flash）；content-on compile check
  rc=0/warnings=0；host/board/sync_hw/sync_drv/preset gates 全綠。

**4. 下一輪（不變）**

- `status tasks` block_too_big UX；真機 `.nct/.nce` plugin 流程驗證。

---

### 7.473 2026-11-30（真機首跑：Master 上板、bridge 配置生效；修 USJ poll＋IDLE WDT；未有 Slave）

**硬件**：SuperMini（4 MB flash／2 MB PSRAM，MAC `24:ec:4a:2c:59:60`）插喺 macOS。
用家只接咗**一塊（Master）**，Slaves 未接；一線接 IO1=TX／IO2=RX（硬件用家已處理），
GPIO48 係板載 RGB。用家已入睡，本節全部係先跑嘅真機結果。

**A. 兩個 firmware bug（真機撞到、已修、已 commit）**

1. **USJ PULL 每 10 ms 只讀 64 B（6.4 KB/s）**（`95dcebf`）
   - `nc4_bus_task_entry()` 把 `last_data_us` 宣告喺 `for(;;)` **裡面**，每輪重設 0 →
     「有資料就 1 ms 再讀」永遠唔成立 → PULL 永遠等 `DEFAULT_POLL_MS`=10 ms。
   - 實測（同一個 port、同一支 pyserial、只換 firmware）：OTA WRITE **114.7 s＝6.0 KB/s**
     → **13.6 s＝50.8 KB/s（8.5×）**。
   - **更正舊講法**：AGENTS §0.5／§8.1 以前把 6.4 KB/s 歸因「macOS 主機側排程」；
     今次證明係 firmware。USJ 上限 ≈64 KB/s（64 B／1 ms），實測 51–55 KB/s；
     CDC（TinyUSB）映像仍 ~158 KB/s。
2. **持續資料令 IDLE 餓死 → task WDT（`rst=6`）**（`2886e5b`）
   - decode loop 的 busy 分支只用 `taskYIELD()`，prio 0 的 IDLE0 永遠輪唔到。
   - 真機：UART 4 KB×24 幀洪水 → `task_wdt: IDLE0 (CPU 0) did not reset…`、
     `CPU 0: decode0`、backtrace `nc4_bus_task_entry`（`nc4_bus.c:645`）→ 重啟；
     之前另一次同一測試令板子**90 s 完全唔答 status**（esptool hard reset 救返）。
   - 修法：busy 分支每 256 輪 `vTaskDelay(1)`（HZ=100 → 10 ms；成本 0.4%）。
   - 修後同一個洪水（98 KB／1.44 s＝68 KB/s）**冇 WDT**、status 正常。

**B. FILE 路徑 bug（lab 工具，`9dbd869`）**

`nc4_file.py` 的 remote path 係 store-relative（base=`/data`）。`owlab role` 以前寫
`/data/config/system.json` → 實際落 **`/data/data/config/system.json`**；上傳與
FILE_QUERY 都成功，但開機 cfg 仍然讀舊預置 → 上完 role、reboot 之後 **cid 冇變**。
改寫 `/config/hardware.json`、`/config/system.json` 之後一次 OK；`owlab role` 的
reboot 亦改廣播（新 config 生效前板子仍是舊 cID），重啟後會掃 port 改名。

**C. 上板驗證（Master，fw `2886e5b`）**

| 項 | 結果 |
|---|---|
| 角色配置 | `cid=0x0001`；boot log `cfg: system: links=2 routes=2` |
| UART | `uart_drv: port=0 TX=1 RX=2 baud=921600（ring 16384/16384）` |
| 路由 | `usb0→[decode0,uart0]`、`uart0→[decode0,usb0]`；`轉寄：2 條可用、0 條冇出口` |
| 回音抑制 | `link uart0：半雙工回音抑制 ESP_OK`；`links.uart0.echo=1` |
| 4 KB 轉寄（OTA WRITE 4,115 B） | host write 35.3 ms（113.9 KB/s）；link **+4,115 B**、drops 0 |
| 回音量測 | `echo_drop` 0 → **冇觀察到回音**（RX 冇接 TX／硬件有方向控制）；UART bus RX frames=0、crc/bad=0 |
| OTA（USB-only 配置） | 13.6 s＝**50.9 KB/s** |
| OTA（master 配置，forward＋decode，`--addr 0x0001`） | 12.7 s＝**54.8 KB/s**，冇 WDT |
| 洪水（24×4 KB，1.44 s） | 冇 WDT；之後 `status sys` 正常（`rst=3`） |

**D. 未做（要 Slave 板）**

- `owlab scan` 3/3、經橋 OTA 去 `0x0011`／`0x0012`（UART 邊界 92 KB/s，PC→UART→Slave
  預計 ~50 KB/s）；
- Slave 回覆經 `uart0→usb0` 回到 PC；
- 兩塊 Slave 同時回覆的碰撞（半雙工冇仲裁）；
- 三塊板 FPS 長跑（16lane 映像＋`/pixel` 資產）。

**E. 現況**

- 板上：fw **`2886e5b`**（`app=9bc5af3e`）、**master 配置**、`cid=0x0001`、`rst=3`；
- artifacts：SuperMini **709,824 B**（sha256 `f4412735…`）、16lane **803,536 B**
  （sha256 `693aed87…`），兩者 `git_dirty=false`、`idf=v6.1.1`；
- 未 push。

---

### 7.474 2026-11-30（按用家指定：用 mp schema 既有指令；加 MODE_*／flash3；Master 已到 f08dbdf）

**背景**：用家指定 `mp_Net-Core/slave/schema/*.json` 係唯一指令表，**尽量唔好加新
指令**；三機同步「設置模式」就夠；OTA 已經做好。要求：準備好三塊板 → 叫用家連線 →
開始測試；将来另外兩塊由我 OTA 更新。

**A. 加到 mp 既有指令（payload 完全跟 `slave/schema/pixel.json`）**

| 指令 | ID | 行為 |
|---|---|---|
| MODE_LIST_QUERY → RSP | 0x3101／0x3102 | `type,count,entries u16 LE`；LED type=1，內部 id = mode JSON id |
| MODE_GET → RSP | 0x3103／0x3104 | `type,id,elapsed_ms,total_ms,running`（binary LE，11 B） |
| MODE_SET | 0x3105 | `type,id,start_delay_ms u16,brightness u8`；**無 ACK**（mp 語義） |
| MODE_STOP | 0x3106 | `action u8`；下一個幀邊界轉黑 |

- `start_delay_ms` 喺 paint loop 嘅幀邊界等（`mode_request()` 最後才寫 pending，
  decode／paint 兩個任務唔會睇到半套）；三塊板同一個 delay → 同一刻起播。
- brightness：255 = 不改（mp 約定）；其他值**明確 log 未支援**（show 12-bit 零拷貝
  冇 per-pixel 亮度乘），唔會靜靜當冇事。
- 0xF06D（內部測試）改為經同一個 `mode_request()`，行為不變。
- **冇新增任何新指令**；MODE_* 只在 pixel 映像（`CONFIG_NETCORE_CONTENT`）。

**B. 三塊板一次過準備：`modules/lab/onewire_ota_lab/flash3.py`**

- 掃 `/dev/cu.usbmodem*` → probe `STATUS_GET sys` → 派角色：
  cID=0x0001 的板 = Master，其餘按 port → slave-a(0x0011)／slave-b(0x0012)；
  可用 `--master/--slave-a/--slave-b` 覆寫。
- 每塊板：**先上角色配置（不 reboot）、後 OTA**（配置寫 FAT，OTA APPLY 後即生效，
  唔需要 OTA 後再搵改名 port）→ 最後按 cID 掃返三塊驗證。
- 預設乾跑；`--go` 才做。空白板會標「冇 NC4 回應」→ 要 BOOT+download mode。

**C. 產物（commit `f08dbdf`，`git_dirty=false`）**

- bridge／plain：`ESP32-S3-SuperMini.bin` **709,824 B**（sha256 `a0d4abd3…`）
- pixel／16lane：`ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane.bin` **805,344 B**
  （sha256 `0b934723…`）

**D. 板上現況**

- Master 已 OTA 到 **`f08dbdf`**（`app=e4d5f18a`、cid=0x0001、rst=3），
  `uart0`（IO1/IO2 921600、echo=1）＋`usb0` 正常；4 KB 轉寄／OTA 54.1 KB/s 已驗。
- Slave 未接。

**E. 接線後流程（等用家）**

1. 三塊插 USB → `flash3.py --go`（Master＋兩塊 Slave，bridge 映像與角色）。
2. `owlab scan` 3/3 → `echo` → 經橋 OTA 去 0x0011（量 KB/s）→ 兩塊 Slave 回覆。
3. 之後換 pixel 映像（16lane）＋上 `/pixel` 資產 → `MODE_SET`（同一 delay）→
   `fps_sync.py --mode … --delay …` 小時級長跑。MODE_* 未上板（要 pixel 映像）。

---

### 7.475 2026-11-30（單板驗證 pixel 映像＋mp MODE_* 指令＋fps_sync；之後還原 Master bridge）

**目的**：Slave 未接，先用唯一一塊（Master）驗證第二階段（FPS／同步）的 firmware
同工具，避免到時三塊板一齊試才發現指令有問題。做完已還原 bridge 映像＋master 配置。

**A. pixel 映像上板**

- 上 16lane 的 `/config/{hardware,system,tasks}.json` ＋ `/pixel` 資產（effects、
  map/textkit、modes×3、registry，store-relative）。
- OTA `ESP32-S3-SuperMini-16lane.bin`（805,344 B）→ `f08dbdf`、`app=b9d01248`、
  cid=0x5960（MAC 推導）。
- 四條 pixel 任務（用 mp 既有 `0x1005 SYS_TASK_QUERY`，唔用 `status tasks` 因為
  它會回 `block_too_big`）：`render`／`pixel_encode_task`／`pixel_paint_task`／
  `pixel_effect_task` 全部 `level=4, started=1, loops=1`。

**B. MODE_*（mp schema）真機結果**

| 測試 | 結果 |
|---|---|
| `0x3101 MODE_LIST_QUERY` type=1 | `(1, [0x0101,0x0102,0x0103])`（rgb_breath/rainbow/white_breath） |
| `0x3103 MODE_GET`（未設定） | `id=0, elapsed=0, total=0, running=0` |
| `0x3105 MODE_SET id=2 delay=500` | +0.3 s：`running=0`（delay 未到）；+0.8 s：`running=1, elapsed=332 ms`；+1.8 s：`elapsed=1343 ms` |
| `0x3106 MODE_STOP` | `id=0, running=0`（下一個幀邊界轉黑） |
| `0x3105 MODE_SET id=1 delay=0` | `running=1, elapsed=306 ms` |

→ **start_delay_ms 真機有效**：三塊板同一個 delay 就可以同一刻起播（FPS／同步測試
的核心）。MODE_SET 冇 ACK 亦同 mp 一致。

**C. `0xF081`＋`fps_sync.py`（單板 smoke）**

- `0xF081`：`target_us=20000, n=501, avg=20000, sd=6 µs, min=19958, max=20063,
  frames=501`（reset 之後）；`overrun/starved` 由 reset 起計 0。
- `fps_sync.py --mode 2 --delay 300 --seconds 12 --interval 2`：
  `n=501, frames=501, expected=500, missing=-1, overrun=0, bad=0`。
- 修了工具兩個偏差：①摘要用最後樣本時間計 expected（之前用 loop 後 elapsed，
  短跑會假報 +100 步）；②`overrun/catchup/starved/late/bad` 改由 reset 起計 delta
  （`0xF081` 的 reset 只清 jit，唔清累計值）。commit `1a78951`。

**D. 還原**

- 上回 `hardware-uart.json`＋`master.json`＋plain 的 `tasks.json`，OTA 回 bridge
  映像 → `f08dbdf`、`app=e4d5f18a`、cid=0x0001、`uart0`（echo=1）＋`usb0` 正常。
- `/pixel` 資產留在 FAT（bridge 映像冇 pixel，無害）；Master 保持待接 Slave 狀態。

**E. 未做**

- MODE_* 經三塊板同時設定（要 Slave）＋3 板 FPS 長跑；
- `brightness` 未支援（非 255 會 log；255 = 不改）。

---

### 7.476 2026-11-30（待 Slave 期間：329 KB 持續轉寄壓力測試；RX 路徑功能確認；flash3 實跑）

**目的**：Slave 未接，先用 Master 做持續 4 KB 轉寄壓力測試，確認 WDT 修正同
bridge TX 路徑在真實 OTA 流量下穩定；同時看 UART RX 路徑。

**A. 持續轉寄（80 × 4,115 B ＝ 329,200 B，送去死位址 0x00F0）**

- host 寫入：**4.51 s＝71.3 KB/s**（USB→master）。
- master 轉寄：`uart0` link **frames 99、bytes 328,501、drops 0** → 全部送出。
- **冇 WDT、冇 reboot**：`rst=3`、`up_s` 持續增加（之前 24 幀版本已驗，今次 80 幀）。
- 壓力期間 `status` 有一次 3 s timeout（decode 忙住清 backlog），之後正常。

**B. UART RX 路徑（未有 Slave）**

- 壓力期間 `uart0 bus`：copied **76,800 B**、crc_err 0、bad_hdr 0，但
  **`max_dlen=0、max_ok=0`** → 收到嘅係**浮空 RX 的串擾**，冇一個完整合法幀。
- 即係：RX driver／producer／parser **有在工作**（有 bytes 入 ring、有 resync），
  但冇 Slave drive 條線就冇真幀。回音量測 `echo_drop=0` 同理（master 聽唔到自己
  完整 TX → 硬件應該有方向控制，或者 RX 未接到同一條線）。
- 接上 Slave 之後要確認：`uart0 bus frames`／`max_ok` 會上升、`echo_drop` 仍然 0
  （Slave 的回覆唔會匹配 master 送出的指紋）。

**C. USB 側一個 CRC error（壓力下）**

- 80 幀洪水期間 `usb0 crc_err` **+1**（4 KB 一次過寫、decode 又要轉寄 UART；
  USJ RX FIFO 只有 64 B，洪水時掉 byte → 一個壞幀）。
- **OTA 係 stop-and-wait（window=1）**，每 chunk 等 ACK，唔會撞到這個情況；
  之前 master 自己經 bridge 配置 OTA（forward＋decode）54.8 KB/s、0 error。
- 結論：**bridge OTA 保持 window=1**，唔好開 pipelining。

**D. `flash3.py --go` 實跑（只有 Master）**

- 正確：掃到 `cid=0x0001`、派 master、上角色配置（`--no-reboot`）、
  fw 相同 → 跳過 OTA；驗證 `master cid=0x0001 @ port fw=f08dbdf`。
- 修了兩個 lab 工具問題（`8025913`）：①`fps_sync.py` 同一個 port 多 ADDR
  （橋模式）會各自開 Serial → macOS EBUSY；改為每個 port 共用一條連線。
  ②`flash3` 跳過 OTA 時仍然要 reboot，否則新配置未生效（用廣播 reboot）。

**E. 現況**：Master `f08dbdf`、cid 0x0001、uart0 echo=1、`rst=3`；
未有 Slave；等用家接三塊板。

---

### 7.477 2026-11-30（單板 45 分鐘 FPS 長跑：50.000 fps、missing +3／132,000、overrun 0、ring drops 0）

**設定**：pixel 映像 `f08dbdf`（app `b9d01248`）＋16lane 配置／`/pixel` 資產；
`MODE_SET`（0x3105）id=2（rainbow）、`start_delay_ms=1000`；每 60 s 取樣 0xF081
（render 拍）＋0xF071（ring drops/full）＋0x3103（MODE elapsed）。

| 指標 | 45 分鐘結果 |
|---|---|
| intervals `n` | **131,997** |
| frames（render 推送） | **131,997**（每拍一幀） |
| expected（主機時間 / 20 ms） | 132,000 |
| **missing** | **+3 步**（0.0023% ≈ **-22.7 ppm** vs Mac 時鐘） |
| avg / sd | 19,999 µs / 200 µs |
| min / max | 19,937 / 20,074 µs（range 137 µs） |
| overrun / catchup | **0** / 3 |
| starved / late / bad | **0** / 0 / 0 |
| ring drops / full | **0** / 2,243,947（full 係背壓：生產快過 3 格環，唔係丟幀） |
| MODE elapsed | 2,640,266 ms（實際 2,640,000 ms＝44 min；first sample 349 ms） |

**判讀**：

- render **忠實執行 20 ms 間隔**（avg 19,999 µs、sd 200 µs、0 overrun／0 starved）；
  「+3 步」係裝置 40 MHz 晶振同 Mac 時鐘的 ppm 差（-22.7 ppm），唔係丟拍。
- `frames == n`、`ring drops=0`：每拍都有生產、冇被環丟棄。
- `full` 2.24 M 次係正常背壓（paint 比 render 快，3 格環滿就等），唔影響內容。
- 對三塊板的意義：每塊板各自都應該咁穩；板間差異會由晶振 ppm 決定
  （幾十 ppm ≈ 幾 ms／小時），所以「超長時間同步」仍然要到 resync 或硬 sync 線
  （見 `fps_sync_lab/README.md` §5.1）。

**工具**：`fps_sync.py` 加了 0xF071／MODE_GET 取樣同 CSV 每輪 flush（45 分鐘時發現
Python buffer 未滿 → 檔案空白；SIGKILL 會冇數據）。commit 連長跑結果一齊落。

**之後**：已還原 bridge 映像＋master 配置（`f08dbdf`、cid 0x0001、uart0 echo=1），
Master 繼續等 Slave。

---

### 7.478 2026-11-30（UART 內部 loopback 驗證：RX／parser／轉寄／回音抑制全部通過；Master 到 f13cc82）

**背景**：未有 Slave，bridge 的 **RX→parser→轉寄** 同 **echo 抑制** 從未在真機行過。
做法：`hardware.json` 的 `UART.list[].loopback=1`（`uart_set_loop_back`，TX 內部回 RX，
唔需要外接線）；一個配置同時驗 RX 路徑、轉寄、回音表。production 預設 0。

**真機結果（Master、bridge 配置、loopback=1）**

| 測試 | 結果 |
|---|---|
| 自己位址 `STATUS_GET sys` | **replies = 1**（冇抑制會係 2 → 證明唔會重複執行／重複回覆） |
| RX／parser | `uart bus max_dlen=42、max_ok=42、crc_err=0、bad_hdr=0`（42 B payload 完整收到） |
| 回音表 | `echo_drop=4`（3 個死位址幀 ＋ 1 個自己命令；讀取查詢自己的 echo 喺統計快照之後） |
| 轉寄 | `uart0 link frames=5、drops=0` |
| 還原 loopback=0 | `uart bus frames=0、echo_drop=0`（冇外接線、冇回音） |

**產物**（commit `f13cc82`，`git_dirty=false`）：

- bridge／plain **710,128 B**（0xad5f0，sha256 `3e99b58c…`）
- pixel／16lane **805,648 B**（0xc4b10）

**板上現況**：Master `f13cc82`／`app=5a5ed8a1`／cid 0x0001、uart0（loopback=0、echo=1）
＋usb0、`rst=3`。

**未做**：真 Slave 的路徑（Slave 回覆→master uart RX→usb0→PC）仍然要實板；
loopback 只覆蓋「master 自己送、自己收」，唔覆蓋 Slave 的 TX 驅動時序／碰撞。

---

### 7.479 2026-11-30（bridge 30 分鐘浸泡：1,440 × 4,113 B＝5.65 MB、0 drop／0 CRC／0 reboot、heap 平）

**工具**：`modules/lab/onewire_ota_lab/soak.py`——每 10 s 送 8 個 **4,113 B**
（＝OTA WRITE 大小）幀去死位址 0x00F0（master 只轉寄），之後讀 `status sys/net`。

**30 分鐘結果（Master、bridge 配置、冇 Slave）**

| 指標 | 結果 |
|---|---|
| 輪數／幀數 | 180 輪、**1,440 幀（5,784 KiB）** |
| `uart0` link | +1,778 幀、+5,838,714 B、**drops 0** |
| USB `crc_err` | **+0**（每輪之間有 10 s 間隔，唔同 §7.476 的 80 幀連續洪水） |
| UART bus `crc_err` | +0 |
| `echo_drop` | +0（冇 echo 硬件） |
| heap | 241,259 → 241,259（**無 leak**） |
| status 失敗／reboot | **0／0**（`up_s` 一直增加） |

**判讀**：USB→master→UART 轉寄在「每輪 8 幀 + 10 s 間隔」的節奏下 30 分鐘完全穩定；
OTA 的 stop-and-wait（每個 chunk 等 ACK）就係更寬鬆的同類節奏。§7.476 的 USB CRC
error 只在「80 幀一次過唔停」的洪水出現，唔影響實際 OTA。

---

### 7.480 2026-11-30（Slave A 配置真機開機驗證；Master 已還原）

**目的**：`slave-a.json` / `slave-b.json` 從未上過真機；用同一塊板開 slave 配置，
先驗證角色檔本身（唔需要第二塊板）。

**結果（同一塊板、bridge 映像 `f13cc82`）**

| 項 | 結果 |
|---|---|
| cID | **0x0011**（`status sys cid=17`） |
| bus | `uart0`（push-slot）＋`usb0`（pull） |
| 路由 | `usb0→[decode0]`、`uart0→[decode0]`；**0 條轉寄**（slave 唔做 bridge） |
| UART | `port=0 TX=1 RX=2 baud=921600`、`ring 16384/16384` |
| 半雙工 echo | `uart0 echo=0`（slave 唔轉寄，冇嘢要抑制） |
| 單播 0x0011 | 有回覆 ✓ |
| 單播 0x0012 | **冇回覆** ✓（ADDR 過濾正確） |
| `0x1016 SET_MASTER` | 送到、NVS 記住；測完已改回 `0xFFFF`（廣播） |

**之後**：已上回 `master.json` 並 reboot → cid `0x0001`、uart0 echo=1＋usb0、
`rst=3`。即係三份角色配置都已經在同一塊板上開過機，唔使等到三塊板齊才發現
配置打錯。

---

### 7.481 2026-11-30（負向對照：loopback ＋ echo=0 → broadcast 指令執行兩次、FILE session 壞；已 fs_format 回復）

**目的**：想用 loopback 驗「UART→usb0 轉寄」分支，故意把 `echo=0`（抑制關）。

**結果（真機）**：

- 每條 **broadcast** 指令會被執行兩次（USB 直接一次 ＋ loopback 回音再一次）：
  `FILE_BEGIN` 第一次的回覆收不到、第二次回 `err_busy`；`STATUS_GET` 回覆數唔穩定。
- `usb0` link 開始 drop（回覆／轉寄塞住）；board 仲答 status，但 FILE 用唔到。
- 呢個就係「冇回音抑制 = 每條 broadcast 做兩次」的真機證據；**echoing 線一定要
  `links[].echo=1`**。

**回復**：esptool hard reset → `nc4_file.py set '{"System":{"fs_format":1}}' 1` →
reboot（重新 seed）→ 上 `hardware-uart.json`＋`master.json` → `cid=0x0001`、
`uart0 echo=1`、loopback off、`rst=3`。`/pixel` 資產被 fs_format 清走（pixel 階段再上）。

**未完成**：UART→usb0 轉寄分支未乾淨驗到（負向實驗污染咗）；留待真 Slave 回覆。

---

### 7.482 2026-11-30（一鍵切換 bridge／pixel 映像：switch_image.py；Master 已回 bridge）

**為什麼**：兩個測試用兩個映像（16lane 的 I80 lane 同 UART0 撞 GPIO1/2，唔可以同時）。
手動切換要 8+ 個 FILE 上傳＋揀 OTA 映像，容易漏；做成一支命令。

**工具**：`modules/lab/fps_sync_lab/switch_image.py`

```bash
# 上 16lane config ＋ /pixel 資產 ＋ 16lane 映像 → 驗 0x1005 任務、0xF081
python3 modules/lab/fps_sync_lab/switch_image.py --port P --to pixel
# 上 hardware-uart ＋ 角色 system ＋ plain tasks ＋ plain 映像 → 驗 cid
python3 modules/lab/fps_sync_lab/switch_image.py --port P --to bridge --role master
```

**實測（同一塊 Master）**

| 方向 | 時間 | 驗證 |
|---|---|---|
| → pixel | 39 s | 四條 pixel 任務（0x1005）、`0xF081 n=140/frames=140/avg=19976 µs` |
| → bridge（master） | 28 s | cid **0x0001**、`uart0 echo=1`、`usb0`、app `5a5ed8a1` |

（`fs_format` 清走的 `/pixel` 資產已由 pixel 切換自動重新上傳。）

**現況**：Master `f13cc82`／`app=5a5ed8a1`／cid 0x0001、uart0 echo=1＋usb0、`rst=3`。

---

### 7.483 2026-11-30（第三塊板：MAC …33:cc、原本跑非 NC4 sketch → 全清重燒 → 設成 Slave A 0x0011）

**發現**（用家接上的「另一塊」）：

- 呢塊唔係 Master：MAC **24:ec:4a:2c:33:cc**（Master 係 …59:60）。
- 佢跑緊一個**非 NC4** 的 one-wire 測試 firmware，每秒印
  `STATUS BOARD='A' ring=LED1 myCmd=0 otherCmd=0 lastAddr='-' rxInvert=0 rxBytes=0`；
  NC4 完全唔通（`status sys` 冇回覆），所以冇得 OTA。原始碼在兩個 repo、
  Arduino／Git／Desktop／Downloads 都搵唔到（用家同意清走）。

**處理**（用家確認可清）：

```bash
python3 make.py flash ESP32-S3-SuperMini --port /dev/cu.usbmodem11401 \
    --full --erase --no-build
# → erase-flash + write bootloader/partition/app（710,128 B @0x20000，verify OK）

# 上 Slave A 配置
nc4_file put hardware-uart.json /config/hardware.json
nc4_file put slave-a.json        /config/system.json
nc4_file put tasks.json          /config/tasks.json   # plain（空租戶）
```

**驗證**

| 項 | 結果 |
|---|---|
| cID | **0x0011**（`cid=17`） |
| fw／app | fw **`277df9c`**（HEAD）、app `2b912987` |
| bus | `uart0`（push-slot）＋`usb0`（pull） |
| 路由 | `usb0→[decode0]`、`uart0→[decode0]`；0 條轉寄 |
| UART | `port=0 TX=1 RX=2 baud=921600`、ring 16384 |
| echo | `uart0 echo=0`（slave 唔轉寄） |
| rst | 3（正常軟重啟） |

**產物**：為令 `flash3` 的 fw 比對一致，兩個 artifact 已 rebuild 到 `277df9c`：
plain **710,128 B**（sha `d1be1ff4…`）、16lane **805,648 B**（sha `92cb0dbe…`）。

**現況**：只接住 Slave A（`/dev/cu.usbmodem11401`）；Master（…59:60）同第三塊
（Slave B）未接。接好＋IO1/IO2 一線共地之後就可以 `flash3.py --go`。

---

### 7.484 2026-11-30（Slave A 經 USB OTA：fw／cid／角色配置跨 OTA 保持）

**做咗**：`owlab.py ota --port … --addr 0x0011 --image artifacts/ESP32-S3-SuperMini.bin`
（Slave A 直插 USB）。

| 項 | 結果 |
|---|---|
| WRITE | 13.8 s／**50.3 KB/s**（710,128 B） |
| END | SHA 驗證通過 |
| 重啟後 | fw **`277df9c`**、app `2b912987`、cid **0x0011**、`rst=3` |
| bus／links | `uart0`＋`usb0`、`uart0 echo=0` |
| FAT `/config/system.json` | **cID `0011`、links usb0/uart0 保持** |

**意義**：slave 板可以 OTA 更新而唔會失去角色／路由（用家要求「未來透過 OTA
更新另外兩塊」）；真正經 bridge 的 Slave OTA 仍然要 Master 接住。

**現況**：只接 Slave A（`/dev/cu.usbmodem11401`）；Master（…59:60）同第三塊未接。

---

### 7.485 2026-11-30（flash_raw.py：非 NC4 板全清重燒＋派角色；Slave A 實測 59 s）

**為什麼**：第三塊板可能跑住非 NC4 firmware（實例：`STATUS BOARD='A' ring=LED1…`），
NC4 唔通就冇得 OTA；要一支可重複的「erase → flash → 上角色」工具（之前手動做咗一次）。

**工具**：`modules/lab/onewire_ota_lab/flash_raw.py`

```bash
python3 modules/lab/onewire_ota_lab/flash_raw.py --port P --role slave-b
# --no-erase：保留 /data（只重燒 bootloader／分割表／app）
```

做齊：`make.py flash … --full --erase --no-build` → 等 plain 預置起身 →
上 `hardware-uart.json`＋角色 `system.json`＋plain `tasks.json` → reboot →
按角色 cID 驗證。

**實測（Slave A，同機重跑）**：全清重燒 710,128 B → 重啟（cid 0x33CC plain）→
上 slave-a 配置 → **cid 0x0011、fw `f02e4b4`、app `cb868c9e`、rst=3**；全程 **59 s**。

**產物**：兩個 artifact 已 rebuild 到 `f02e4b4`（大小不變：710,128／805,648 B）。

---

### 7.486 2026-11-30（合併模式：單線 UART IO1/IO2 ＋ 板載 RGB GPIO48 同時；Windows DTR/RTS reset 陷阱；Master＋Slave B PASS，總線仍未有字）

**背景（用家指定）**：三塊一樣的 SuperMini，接線 **tx=IO1／rx=IO2／RGB LED=IO48**，
單線半雙工；要驗「一個 Master 控制兩個 Slave」的轉寄通訊／轉寄 OTA，三塊一齊跑
燈效驗同步。原本 lab 的兩個映像互斥：plain 有 UART 冇 pixel、16lane 有 pixel 但
I80 D0/D1 = GPIO1/2 同 UART0 撞腳（status §7.482）。今次用 runtime 配置解決。

**A. 做法：同一支 16lane 映像 ＋ runtime 把 I80 收窄到 GPIO48（零 firmware 改動）**

| 層 | 內容 |
|---|---|
| `hardware-uart-i80-48.json` | UART0 TX=IO1／RX=IO2 921600 16 KB ring；`I80.list[0].data=[48]`（1 支有效 → 8-bit bus、wr/dc/cs=-1，直驅只 route 真腳） |
| `driver-led48.json` | `/config/driver.json`：`LED_WS2812` 1 條線 × 1 px（板載單顆 RGB） |
| 角色 `system.json` | master.json（cID 0001、uart0 echo=1）／slave-a.json（0x0011）／slave-b.json（0x0012） |
| `tasks.json` | 16lane project 的四層四任務 |
| 映像 | `ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane.bin`（HEAD 重建，805,808 B，sha256 `087338da…`，`idf=v6.1.1 (WSL)`、`PROJECT_VER=ae32f902`） |

- render 優先讀 runtime `/data/config/driver.json`；開機 log 實見
  `drv_i80: I80 直驅就緒：1 lane、8-bit、pclk 2500000 Hz、一筆 272 B、3 槽`、
  `px_out: 輸出層就緒：1 道 lane；lane0 = i80`。
- 工具：`modules/lab/onewire_ota_lab/owlab.py` 新增 `pixel`（上配置＋資產＋OTA＋驗收）、
  `verify`、`loopback`（combined 模式的 RX／回音自測）、`modesync`（廣播 MODE_SET＋逐板
  MODE_GET 相位）；`tools/nc4_file.py` 加 `--addr`（經橋存取 Slave 的 FILE 要單播）。

**B. 真機結果（兩塊 SuperMini，同一 hub）**

| 板 | port | cID | fw／app | UART | pixel 任務 | 0xF079 |
|---|---|---|---|---|---|---|
| Master（MAC …59:60） | COM15 | 0x0001 | ae32f902／7b410129 | uart0 **echo=1**＋usb0 | 四條 lv4／st1／loop1 | px=1、i80 1lane/8bit/px1、render_frames 遞增、fail=0 |
| Slave B（MAC …2C:30） | COM17 | 0x0012 | ae32f902／7b410129 | uart0 echo=0＋usb0 | 四條 lv4／st1／loop1 | 同上 |

- 60 s 基線（Master、UART 已開但線上空閒）：`n=2500 frames=2500 expected=2500、
  missing=+0、avg=20000 µs、sd=16、overrun/starved/late/bad=0、ring drops=0、
  MODE elapsed=50322 ms`。→ UART 同 pixel 同時存在唔影響 50 fps。
- loopback 自測（Master、pixel 同時跑）：自己位址 STATUS_GET **只回 1 次**、
  `uart0 bus max_dlen/max_ok=5`、`echo_drop=2`、pixel `n=79／fail=0`；還原
  loopback=0 後 `uart0 frames=0、echo_drop=0`。（status §7.478 的結論在合併映像重現。）
- `modesync`（Master 自己）：廣播 `MODE_SET id=2 delay=500` → log `換場（預建 swap）：
  rainbow、156 µs` → `MODE_GET id=2 elapsed` 遞增、`running=1`。

**C. 新發現／已修：Windows 開 COM port 會 reset 板子（嚴重，會誤導所有量測）**

- pyserial 在 Windows 開 port 預設拉高 DTR／RTS，ESP32-S3 USB-Serial-JTAG 當成 reset
  序列 → 每開一次 port 板子重啟（`rst=11`、`up_s` 歸零）。
- 連帶效應：boot-loop guard（連續 3 次 20 s 內死 → 安全模式跳過 pixel／render／ncm）
  被假崩潰餵大，實測 **28 次假早崩**；症狀＝四條 pixel 任務 `level=4` 但 `started=0`、
  `0xF081 target_us=0`、`0xF079 px=0`。修好連線方式＋reboot 一次即正常。
- 修法：`tools/nc4_demux.py` 新增 `open_serial()`（`dtr=False; rts=False` 再 `open()`）；
  `nc4.py`／`nc4_file.py`／`ota.py`／`owlab.py`／`fps_sync.py` 全部改用。
- 教訓：Windows 上任何「每次量都好似 reboot 過」的假象先查 DTR／RTS，唔好當成
  firmware crash。macOS 冇這個問題（所以之前一直冇發現）。

**D. 總線現況（未通，等硬件）**

- Master `uart0` link TX 正常（scan／status 期間 frames 14、bytes 237），但 **RX 完全
  冇字**：`uart0 bus copied=0、hdr/crc=0、echo_drop=0`。即係連 Master 自己的 TX 都
  冇回音 → IO2 未接在同一條 net，或線未接實。
- 對應 Slave（當時插住 USB）`uart0 bus copied=0`：Master 的 TX 亦冇到 Slave RX。
- 第三塊板未見 USB（只見到 COM15／COM17）；用家回覆「已三塊並埋一條線＋共地，
  會再查接鬆」，之後再 scan 仍 0x0011／0x0012 冇回覆。
- 下一輪（接線／供電搞好之後）：`scan 3/3` → `echo` → 經橋 OTA 去 0x0011／0x0012
  （記 KB/s）→ `modesync --addrs 0001,0011,0012` 比三塊相位 → 小時級 fps 長跑。

**E. 未做／已知限制**

- 三塊板齊線之後的「經橋 OTA」同「3 板同步」未做（硬件未通）。
- 廣播 FILE／OTA 會被 Master 轉寄、再由匯流排上所有板一齊執行（實測 double-execute）；
  所以對 Master 的 FILE／OTA 要用 `--addr 0x0001` 單播。經橋對 Slave 用 `--addr 0x00xx`。
- `brightness≠255` 未支援（維持 §7.474 的明示 log）。

**F. 閘門**

- `bash tools/hosttest/run_all.sh`：**全部通過**（30 支 C 測試＋schema／preset／lab gates）。
  過程中順手修兩個 Windows／WSL 環境的假失敗（唔關功能）：
  ① `tools/hosttest/hostshim/mod_host.c` 喺 glibc `-std=c11` 冇宣告 `clock_gettime`
  → 加 `_POSIX_C_SOURCE`（nce_test／status_test）；② pxEngine golden.txt 被
  Windows checkout 轉成 CRLF，逐行「睇落一樣但 diff 全紅」→ run.sh 先 `tr -d '\r'`
  再比（只在 Linux／Windows 有需要，macOS 行為不變）。
- `ports/presets/STATUS.md` 由 HEAD 起已經過期（文件 bytes 數同實際 JSON 差咗），
  已跑 `python3 tools/preset_check.py --write-status` 重生成。

**G. round 2 工具補充（2026-11-30）**

- `owlab.py echo` 改成分 TX／RX 差分：印 `link.uart0 frames/bytes`（TX 有冇出）同
  `uart0 bus copied/max_ok`（RX 有冇字）＋一句結論。真機（master-only）：TX +2 幀／
  +36 B、RX +0 B、echo_drop +0 → 明確判定「IO2 未並埋同一條 net」，唔使再靠估。
- 新增 `owlab.py full`：一條命令跑完 Master 合併模式驗收 → scan → 回音／接線 →
  經橋 OTA 去每塊 Slave → 廣播 MODE_SET＋逐板相位，最後印 n/m 步 PASS。
  master-only 試跑：`Master PASS、scan 1/3 FAIL、回音 FAIL（RX 0 字）、廣播 FAIL`。

**H. round 2 遠端接線診斷（測試映像 GPIO 指令；真機量到嘅硬件事實）**

- 建 `--tests` 16lane 映像（924,304 B，含 test_action 0xF025–0xF027）→ OTA 上 Master
  （單播 0x0001，50.8 KB/s）→ `owlab.py wirediag` 用 GPIO pull-up／pull-down 掃描：
  把腳改 input＋pull-down，讀到 1 = 接住「被外部驅動 high」的線；pull-up 仍讀 0 = 被拉低。
- **真機結果（Master、其它兩塊 3V3 供電、單線並聯）**：
  - `IO1`（TX、header pin 6）：pull-down=0、pull-up=**1** → **完全浮空，冇接任何嘢**。
  - `IO2`（RX、header pin 7）：pull-down=0、pull-up=**0** → **被外部拉低**（似未通電板
    的 ESD clamp，或者線 short 落 GND）。
  - 其餘掃描腳（含板頭 label `TX`/`RX` = GPIO43/44、IO4–IO8、15–18、21、38–42、47）
    全部浮空：pull-down=0／pull-up=1。
  - TX→RX 直連測試（把 TX 拉高／拉低再讀 RX）：兩邊都 0（IO1 浮空，預期）。
- **判讀**：單線半雙工要求每塊板 IO1＋IO2 並埋同一條線；而家 Master 只見到 IO2 有接，
  IO1 冇接 → **線未插實／插錯位（或 IO1 支腳冇接觸）**，同時 IO2 嗰邊係低電平（另外
  兩塊板可能其實未通電）。所以掃唔到 Slave 唔係 firmware：TX 邏輯有出（link 計數加）
  但 pad 冇負載。
- 工具：`owlab.py wirediag`（掃描＋pull 判讀＋TX→RX 直連測試；會自動 reboot 還原 UART）。

---

### 7.487 2026-11-30（單線硬件事實量清：IO2 有 onboard 負載唔可以做大 RX；兩塊板之間冇 GPIO 接埋；需要外部二極管 OR）

**背景**：用家提示「單線模式要透過某種外部連接方法才能完成，你要檢查清楚能不能執行」，
並重新接好 Master＋1 塊 Slave（兩塊都插 USB）。今次用 **兩塊板都上 tests 映像**，
遠端量 GPIO／映射接線。

**A. 工具（新）**

| 工具 | 作用 |
|---|---|
| `owlab.py wirediag` | 單板：pull-up／pull-down 掃描（搵被外部驅動／拉低的腳）＋ TX→RX 直連（jumper）測試；自動 reboot 還原 |
| `wiremap.py`（新 lab 工具） | 兩塊板：逐支腳驅動，另一塊全腳讀；**遠端映射實際邊支腳接埋**（唔用肉眼／萬用錶） |

**B. 真機量測（Master＋Slave B、兩塊都 tests 映像 `fw=22f45678`）**

| 量測 | 結果 | 判讀 |
|---|---|---|
| Master／Slave **IO1** pull-down / pull-up | 0 / 1 | 乾淨、浮空正常（TX 用 OK） |
| Master／Slave **IO2** pull-down / pull-up | 0 / **0** | 板上有 onboard LED／負載接到 GND → 內部 pull-up 拉唔高 → **唔可以做大 RX（idle 上唔到 high）** |
| IO4–IO8、IO15–IO18、IO21、IO38–IO47 | 0 / 1 | 乾淨 |
| `wiremap` Master→Slave＋Slave→Master | **0 對腳跟住變** | 兩塊板之間冇一條 GPIO 真係接埋（線未接／插錯位／接咗電源腳） |

- 之前 `echo` 見到「Master RX 0 字、TX 有出」就係因為：① 線唔係接喺 GPIO；② 就算接
  喺 IO2，IO2 自己都上唔到 idle high。
- 用家另外提及 Slave 的電源是由 Master 的 5V／GND 引過去（呢個只係供電，唔係 data）。

**C. 結論：單線半雙工一定要外部電路（三個選擇，詳見 lab README §5.8）**

| 方案 | 零件 | Firmware |
|---|---|---|
| **A. 二極管 OR＋pull-up（建議）** | 每塊板 1N4148／BAT85；bus 1k–2.2kΩ 上拉 3V3 | **唔使改**（現有 UART＋echo 抑制即 work） |
| B. Open-drain TX＋pull-up | bus 一粒 pull-up | 要加 `open_drain`（未做） |
| C. RS485 收發器 | 每塊板 module | 已有 `UART.en` DE 支援 |

- **引腳**：TX 留 **IO1**、RX 改 **IO4**（避開 IO2 負載）；已備
  `config/hardware-uart-i80-48-rx4.json`，`owlab.py pixel --hw …` 可直接上。
- **速度**：單線二極管＋pull-up 先試 460800／230400，穩再上 921600。
- 下一步（等用家接好外部電路）：`owlab.py pixel --hw …rx4` 上兩塊板 → `echo` 應該見
  echo_drop 上升 → `full` 跑 scan／經橋 OTA／同步。

---

### 7.488 2026-11-30（真·單線 half-duplex 落地：open-drain TX ＋ TX=RX 同一支腳；self-echo 19200 PASS；boot guard 誤觸修正）

**背景**：§7.487 量清咗「純 TX/RX 並聯會 contention、IO2 有 onboard 負載唔可以做大 RX」。
用家講明「單線模式要透過某種外部連接方法才能完成」——所以直接把「外部方法」收進
firmware：**open-drain TX（只拉低，idle 靠 pull-up）＋ TX=RX 同一支腳**，每塊板只需要
一支腳一條線；外部只需要一粒 pull-up（冇都得，低 baud）。

**A. Firmware（production 路徑，runtime 可設，唔使重 build 改腳）**

| 位置 | 改動 |
|---|---|
| `hardware.json` UART.list[] | 新 key **`open_drain`**（bool）；**`GPIO.tx == GPIO.rx` 合法**（同一支腳＝一條線） |
| `nc_cfg_types.h` / `nc_cfg_load.c` | `nc_uart_cfg_t.open_drain`；parser `get_bool("open_drain")`；tx!=rx＋open_drain 會大聲 warn |
| `drv_uart` | `open_drain` → `gpio_od_enable(TX)`；`tx==rx` 時同時 `gpio_set_pull_mode(PULLUP_ONLY)`（internal ~45 kΩ 做基本 idle） |
| `main.c` | UART 安裝時 log「單線半雙工（open-drain，TX=n RX=n，同一支腳）」 |

- IDF 本身對 tx==rx 有專門處理（GPIO matrix 同時 route TX 出／RX 入），所以同一支腳
  是官方支援的行為，唔係 hack。
- 角色 `links[].uart0.echo=1`（master）照舊：TX/RX 同一支腳，board 一定聽到自己。

**B. 真機驗證（Master、**完全冇外接線**——只靠 TX=RX 同一支腳的 self-echo）**

| baud | 結果 |
|---|---|
| **19200** | ✅ `RX copied +36 B、max_ok +5、crc_err 0、echo_drop +2` → 單線路由／open-drain／回音抑制全部 work |
| 115200 | 只收到 19 B、`max_ok +0` → internal 45 kΩ pull-up rise time 唔夠；**加 1–2.2 kΩ 外接 pull-up 就可以上高 baud** |

**C. 順手修一個會誤判的 bug：boot guard 每 boot 都 ++**

- 舊邏輯：`s_boot_guard++` 每次開機都加，開機 20 s 內 reboot 就當「早崩」；lab 連續
  reboot 三次（OTA／改 config／量測）就誤入**安全模式**跳過 pixel（今次真機踩到：
  `安全模式（連續 3 次早崩）…`、四條 pixel 任務 `started=0`）。
- 修法：只有 `esp_reset_reason()` 係 **panic／INT_WDT／TASK_WDT／WDT／BROWNOUT** 才
  當早死 ++；軟件 reset／上電唔計。log 加埋 `reset_reason=`。

**D. 產物／配置**

- `config/hardware-uart-i80-48-1wire.json`：TX=RX=IO1、`open_drain:1`、baud **19200**
  （冇外接電阻的安全值）；加 1–2.2 kΩ pull-up 之後改 921600。
- release 16lane 映像（含以上改動）**806,672 B**、`fw=de612df4-dirty`（build 時工作樹未
  commit）、`idf=v6.1.1 (WSL)`；已 OTA 上 Master 驗證 self-echo。
- 下一步：用家把三塊板的 **IO1 並埋同一條線**（可選：一粒 1 kΩ 去 3V3）→ `owlab scan`
  → 經橋 OTA → `modesync` 三機同步。

**E. 真機後續（OTA／轉寄的坑）**

- Master 上 1wire 配置（19200）之後，**經 USB 直推 Master** 的 OTA 喺 40 KB 就 WRITE 失敗：
  cause = Master 把 USB 入嘅幀全部轉寄去 UART（forward 在 ADDR 過濾之前），19200 排空
  4 KB 要 ~2 s，塞爆 16 KB TX ring → decode 卡住 → OTA 冇 ACK。**經橋 OTA 一定要
  921600（或更高）**，低 baud 只做控制指令。
- 暫時做法：OTA 前把 UART 臨時改 921600（同一份 1wire 配置，無外接 pull-up 都夠排空），
  OTA 完再改返 19200 測 bus。Master 已 OTA 到 **`fw=de612df4-dirty`、`app=e5059d54`**
  （含 boot guard 修正）；Slave B 同樣到 `e5059d54`、cwd 0x0012、1wire 19200。
- 而家兩塊板都係「單腳 IO1、open-drain、internal pull-up」待接線狀態；`scan` 仍然
  0x0012 冇回覆 → 只差用家把兩塊板（日後三塊）的 **IO1 並埋同一條線**。

---

### 7.489 2026-11-30（兩塊板都上 inversion 支援；用家 AO3400 MOSFET 單線：bus 被夾低，兩種 polarity 都收唔到 → 硬件要查）

**背景**：用家講清硬件係 **AO3400 N-MOSFET 單線**：`S=GND、D=RX=bus（所有板並埋）、
G=TX、bus 有 1kΩ 上拉去 3V3`（MOSFET 會反相 TX）。所以 firmware 加 UART 反相支援。

**A. Firmware 新增（runtime 可設）**

| 位置 | 改動 |
|---|---|
| `hardware.json` UART.list[] | 新 key `invert_tx`、`invert_rx`（bool） |
| `nc_cfg_types.h` / `nc_cfg_load.c` | `nc_uart_cfg_t.invert_tx/invert_rx`＋parser |
| `drv_uart` | `uart_set_line_inverse(port, TXD_INV／RXD_INV)`；log「UART 反相：TX=on RX=off」 |
| `main.c` | plumb＋log |

- 配置：`config/hardware-uart-i80-48-mosfet.json`（TX=IO1、RX=IO2、921600、**invert_tx=1**）、
  `…-mosfet-rx4.json`（RX 改 IO4 備用）。
- 兩塊板已 OTA 到含反相支援的映像：**fw `b6cb1c25-dirty`、app `dcbdbe17`**（release）／
  `2be2dd13`（tests，Master 用嚟做 GPIO 診斷）；真機 log 確認
  `UART 反相：TX=on RX=off（MOSFET 單線驅動）：ESP_OK`、`baud=921600`。

**B. 真機量測：bus 節點永遠係 0**

- Master（tests 映像）GPIO 診斷：
  - IO2（=D/bus）本身 input＋pull-down / pull-up 都讀 **0**；
  - 接管 IO1（G）做 output：拉 LOW → IO2=0、拉 HIGH → IO2=0（**冇跟隨反相**）；
  - 即係 **bus 節點被夾低**：1k 上拉冇辦法令佢變高。
- 試盡兩組 polarities（自己 echo，唔需要對面板）：
  - `invert_tx=1 / invert_rx=0`：RX copied **0 B**
  - `invert_tx=0 / invert_rx=1`：RX copied **0 B**
  → 唔係 polarity 問題：bus 從來冇 high 電平，任何解碼都收唔到。

**C. 判斷＋兩個可行方向（等用家）**

1. **查 AO3400 腳位**（SOT-23：**1=G、2=S、3=D**；好多人以為 1=S/2=G）：如果 S/D 反轉，
   體二極管（S→D）會把 bus 夾喺 ~0.7 V → 永遠 idle low、UART 一定收唔到。同時確認
   1 kΩ 真係由 bus 節點去 3V3（唔係去其它腳）、G 真係 IO1、D 真係 IO2。
2. **唔用 MOSFET，直接行 firmware open-drain 單線模式**（§7.488 已真機 self-echo PASS）：
   每塊板 **IO1 直接並埋同一條線**（拆走 FET 同 IO2 接線）；冇電阻用 19200，加 1 kΩ
   上拉去 3V3 可上 921600。呢個係最快可以即刻跑三機測試的路。

**D. 現況**：Master 用 tests 映像（為 GPIO 診斷）＋ mosfet/rxinv 設定；Slave B 用 release
反相映像＋ mosfet 設定。等用家檢查硬件／選擇方向之後，即可上回對應 config 再
`scan → 經橋 OTA → modesync`。

---

### 7.490 2026-11-30（兩板同步機制／轉寄 loopback 再驗；wiremap 擴腳仍然 0 對接；單線接線指引圖）

**目標未完成的部分**：三塊板的「Master 經單線控制兩塊 Slave」仲差物理接線。今輪做咗
可以在冇單線的情況下驗到的所有部分：

**A. 兩塊板各自 USB 的同步機制（同一 `MODE_SET` delay，fps_sync）**

`fps_sync.py --dev COM15@0001 --dev COM17@0012 --mode 2 --delay 1000 --seconds 30`

| 板 | n／frames | avg／sd | overrun／bad | ring drops |
|---|---|---|---|---|
| Master 0x0001 | 1251／1251 | 19999 µs／200 | 0／0 | 0 |
| Slave B 0x0012 | 1252／1252 | 19999 µs／199 | 0／0 | 0 |

- 兩塊都忠實 50 fps；`MODE_GET elapsed` 板間差 306→337 ms（因為工具逐個 port 送 MODE_SET，
  唔係同一刻廣播——**真正同步起播要經單線廣播一次**，正是未驗的部分）。
- 意義：`MODE_SET start_delay`＋四條 pixel 任務＋0xF081 的同步機制本身已 work，只差
  匯流排。

**B. 轉寄路徑 loopback 再驗（現行 firmware，含 open-drain／反相支援）**

`owlab.py loopback`：自己位址 STATUS_GET 只回 **1** 次、uart0 bus `max_ok=5`、
`echo_drop=2`、pixel `n=77／fail=0`；還原 loopback=0 之後 uart0 frames=0。→
`usb0→uart0→（RX）→parser→uart0→usb0` 轉寄＋回音抑制在現行 firmware 全部正常。

**C. wiremap 擴腳再掃**：加入 GPIO3、9、10、11、12、13、14（原本只掃 1,2,4–8,15–18,21,
38–44,47）。Master↔Slave 仍然 **0 對腳有連接**。→ 兩塊板之間真係冇資料線接埋
（唔係插喺 GPIO9–14 之類）。已排除「插錯落其他 GPIO」的可能。

**D. 現況**

- 兩塊板都已切到**真·單線 open-drain 模式**（TX=RX=IO1、19200、internal pull-up）：
  Master self-echo PASS（RX+36 B、max_ok+5、echo_drop+2）；Slave 同一 config。
- 新 lab 工具 `make_wiring_guide.py` → `artifacts/wiring-guide.png`：畫清楚兩塊板
  pin 1–10、標紅 pin 6（IO1）、單線點接、IO2 唔好用、加 1k 上拉可 921600、AO3400
  正確腳位備註。用家照圖接一條 IO1↔IO1 線就可以即刻 `scan`。

---

### 7.491 2026-11-30（差分測試再證兩板之間冇線；Master 曾 rst=6（低 baud 轉寄塞死風險）；release 映像備好；partial acceptance 3/5）

**A. 差分測試（master TX 有出 vs slave RX 有冇字）**

| 動作 | master uart0 bus | slave uart0 bus |
|---|---|---|
| 送一幀去 0x0012（master 轉寄 uart0） | `link.frames +2`、`bus.copied +36`、`echo_drop +2` | `copied +0`、`frames +0` |

→ master 自己的 open-drain 單腳路（TX→自家 RX）完全正常；但 slave RX **0 字** →
兩塊板之間仍然冇資料線接埋。同 `wiremap` 結論一致。

**B. Master 曾 task WDT（`rst=6`）**：round 開始時見到 `rst=6、up=19s`，之後 reboot 後
7 個任務全部正常。最可能係**19200 baud 下轉寄大幀**（FILE／OTA 4 KB 約 2.1 s）塞爆 TX
ring → decode 卡住 >5 s → task WDT。**低 baud 只用控制指令**；經橋 OTA／檔案一定要
921600（或更高）。如再遇到，reboot 一次即復原。

**C. Slave 自己嘅 echo 測試**：slave role `usb0→[decode0]` 冇轉寄（設計如此），所以
「送死位址看 echo」只適用 master；已還原 slave-b.json（cU 0x0012）＋reboot，slave 正常
（up 遞增、rst=3）。

**D. Release 映像已備好**：`artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane.bin`
**807,344 B**、sha256 `684be40f…`（含 open-drain／invert／boot guard 修正）；兩塊板
目前仍係 tests 映像（app 2be2dd13），接好線之後會 OTA 換 release 做最終驗收。

**E. Partial acceptance（`owlab full --skip-ota`，兩塊板冇線）**：3/5 PASS

- ✓ Master 合併模式（四任務／0xF081 n=7740 avg 19997／I80 1lane8bit px1 fail=0）
- ✗ scan（1/3；0x0012 冇回覆）
- ✓ 回音／接線（echo_drop +2、RX +36 B）
- ✓ 經橋 OTA（--skip-ota）
- ✗ 廣播 MODE_SET＋逐板相位（冇 Slave 在線）

日誌：`artifacts/acceptance-partial.log`。**最後一步仍然係用家落一條 IO1↔IO1 線**
（接線指引圖 `artifacts/wiring-guide.png`）。

---

### 7.492 2026-11-30（低 baud 轉寄唔再 WDT：bounded TX；19200 flood PASS、921600 0 drop；兩塊板換 release）

**背景**：§7.491 見過 Master `rst=6`（task WDT）——19200 低 baud 下 `uart_write_bytes()`
會 block 到整幀入 ring，4 KB 約 2 s，連續轉寄（FILE／OTA）就會卡死 decode > 5 s。

**A. Firmware：`drv_uart` bounded TX（明示失敗，唔靜默卡住）**

```c
// free < len：最多等 200 ms（每 2 ms 讓 CPU），仍然唔夠位 → return -1
// 呼叫端（link／forward）已有 drops counter；唔會無限 block decode。
```

- 只用 `uart_get_tx_buffer_free_size()`＋`xTaskGetTickCount()`（冇新增 component 依賴）。
- 高 baud 正常情況 free 足夠 → 完全唔會改行為。

**B. 真機 flood（`modules/lab/onewire_ota_lab/flood.py`，release `fw=94c70e9e-dirty/app=12c36994`）**

| baud | 送 20 × 4,109 B（去死位址，Master 一定轉寄） | 結果 |
|---|---|---|
| **19200**（1wire open-drain、internal pull-up） | 4.61 s、link frames +7、**drops +15**、echo_drop +3、bus max_ok=4096 | **PASS：冇 WDT、冇 reboot**（up_s 15→21、rst 仍 3）；大幀明示 drop |
| **921600** | 1.56 s、link bytes +82,216、**drops +0** | **PASS：全部照送，冇回歸**（經橋 OTA 路徑正常） |

**C. 兩塊板已換 release 映像**：`fw=94c70e9e-dirty`、`app=12c36994`、1wire 19200、
四條 pixel 任務 running、`0xF079 px=1 i80 1lane/8bit fail=0`——**verify PASS（兩塊）**。
Master 0xF081 n=502 avg 19996；SlaveB n=4338 avg 19999。

**D. 仍然卡住的一步**：兩塊板之間仍然冇資料線（wiremap 掃到 33–37 都係 0 對接；差分
測試 Slave RX +0）。等用家實體接一條 **IO1（pin 6）↔ IO1（pin 6）**（唔使 FET／電阻，
19200 內建 pull-up 已驗證）。接好即可以跑 `scan → 經橋 OTA（記住要 921600）→ 3 機同步`。

---

### 7.493 2026-11-30（改用 ESP-NOW：lab 測試台＋真機結果；單線 half-duplex 暫時擱置）

**背景**：用家指示跳過單線硬件驗證，改用 ESP-NOW 做 master→slave 測試（唔好再拖）。

**A. 新 lab project：`ports/project/S3/ESP32-S3-SuperMini-16lane-espnow`**
- 同 16lane 一樣（I80 GPIO48 一粒燈＋pixel 四任務），但 `sdkconfig.defaults` 加
  `CONFIG_NETCORE_WIFI=y`；建置用 `make.py build ESP32-S3-SuperMini
  --project ESP32-S3-SuperMini-16lane-espnow --tests`。
- 為了有 `0xF02A`（ESP-NOW stats），另外喺 build dir 直接
  `cmake -DNC_TEST_IDS=0,2 . && ninja`（make.py 目前冇 `--tests-ids`）。
- 映像 1,458,208 B（app `5c182803`、fw `21d681f7`），分區剩 7%。

**B. Lab 配置（`modules/lab/onewire_ota_lab/config/`）**
- `hardware-i80-48-no-uart.json`：I80 48、UART 唔開（ESP-NOW 測試唔要 UART）。
- `espnow-master.json`：cID 0001；links `usb0`＋佔位 `ESPNOW`（kind=uart,index=1,
  enable=1——router 只認 config 有 enable 的同名 link，transport 由 lab test_action
  `nc4_link_register("ESPNOW")` 提供）；routes `usb0→[decode0,ESPNOW]`、
  `ESPNOW→[decode0,usb0]`。
- `espnow-slave-a/b.json`：cID 0x0011/0x0012；routes `usb0→[decode0]`、
  `ESPNOW→[decode0]`（回覆由 handler 經收到幀的 link 廣播返）。

**C. 新工具 `modules/lab/espnow_lab/espnow_lab.py`**
- `setup`（上配置＋可選 OTA＋reboot＋驗 cID／四任務／0xF081／0xF079／ESP-NOW link）、
  `stats`（0xF02A）、`probe`、`sync`（逐 cID 單播 MODE_SET＋各自 USB 讀 MODE_GET 比相位）。

**D. 真機結果（COM15 master 0x0001、COM17 slave B 0x0012，兩塊都 1.4 MB espnow 映像）**

| 項目 | 結果 |
|---|---|
| ESP-NOW init | 兩塊都 `init=1 ch=1`（0xF02A） |
| 單播轉寄（PC USB→master→ESP-NOW→slave） | **成功**：unicast MODE_SET id=2 抵達 slave，`MODE_GET` elapsed=1272 ms ✓ |
| scan 經 master | 2/3（0x0001＋0x0012；0x0011 未接） |
| 同步（逐 cID 單播 MODE_SET，各自 USB 量） | 一次 trial 板間差 **3 ms**；工具正常路徑 **123 ms**（要再收窄）|
| 廣播（0xFFFF）轉寄 | **唔可靠**：master 本地執行，slave 經常收唔到（broadcast STATUS_GET 只有 master 回覆） |
| ESP-NOW 回覆路徑 | **有風暴 bug**：slave 由 RX task dispatch 一個 request，會 call `esp_now_send` 幾百次（master rx 數百、drop 數百、slave 自己 reboot）；`0xF029` 同樣發送只 +1，所以係 reply 路徑問題，唔係 radio |

**E. 暫時做法**：控制方向（USB→master→ESP-NOW）用單播；量測/回覆方向改用**各自 USB**
（避開回覆風暴）——`espnow_lab sync` 已咁做。

**F. 待辦**：① 修 ESP-NOW bridge（回覆改 unicast 去 master MAC、queue 限流、廣播轉寄
加計數／重試）；② 第三塊板（0x0011）插 USB 一次做設定；③ 收窄板間相位差（廣播同步
＋共同 start timestamp）。

**G. 提交**：project／configs／工具／docs；單線工作（§7.486–§7.492）保留未刪。

---

### 7.494 2026-11-30（核心分配修正：pixel 時序敏感任務釘 core1、effect 留 core0；50 fps 由 overrun 68 變 overrun 1）

**問題**：`tasks.json` 的 `affinity` 語意係「准唔准跑該核」（[a,b] = core0/core1），
原本 `[0,1]`＝**只准 core0**，所以 render／encode／paint 三條 50 fps 任務全部同
USB／decode／WiFi（ESP-NOW 時 wifi task prio 23）擠 core0；effect 反而 `[1,0]` 釘 core1
——同檔案自己 comment（effect core0、其餘 core1）相反。

**修正**（`ports/project/S3/ESP32-S3-SuperMini-16lane` 與 `-16lane-espnow` 兩份）：

| 任務 | 舊 affinity | 新 affinity | 跑邊個核 |
|---|---|---|---|
| render | [0,1] | **[1,0]** | core1 |
| pixel_encode_task | [0,1] | **[1,0]** | core1 |
| pixel_paint_task | [0,1] | **[1,0]** | core1 |
| pixel_effect_task | [1,0] | **[0,1]** | core0 |

→ core1 獨佔 50 fps 時序路徑（render/encode/paint＋I80 submit）；core0 留 USB／decode／
WiFi／effect。`status tasks` 已確認真機套用（aff[1,0]／[0,1]）。

**Master 真機量測（0xF081，30 秒，WiFi＋ESP-NOW 影像）**

| 指標 | 改之前（WiFi 開） | 改之後 |
|---|---:|---:|
| avg | 20,754 µs | **20,000 µs** |
| sd | — | **11 µs** |
| overrun | 68（~2.3k 幀） | **1（1,513 幀）** |
| bad／late | — | 0／0 |
| 幀數 | — | 21,870 frames 累計、50 fps 鎖定 |

**CPU 分配**：core0 = nc4/decode、net、hw_gpio、USB、WiFi driver（prio 23）、
espnow_rx（prio 5）、pixel_effect（level 4）；core1 = render/encode/paint（level 4）＋I80 DMA。

**現場變化**：COM17（Slave B，2C:2C:30）已唔在 USB；新出現 COM18 =
第三塊板（24:EC:4A:2C:33:CC）。第三塊板**冇 app 回應**：esptool 可連（flash 4MB）、
bootloader／分割表／app header 都寫入驗證 OK，但 otadata 讀回全 0xFF、板子一直停喺
ROM/stub（`Staying in bootloader`），似 GPIO0 被拉低（BOOT 按住／strap）或要斷電重啟；
等用家確認後再 flash espnow 映像＋slave-a 配置。

---

### 7.495 2026-11-30（更正：affinity 語意係 [core0, core1]；[0,1]＝只准 core1。路由器檢查）

**更正 §7.494**：上一節把 affinity 講反了。真相（用家指正，已對 code 核實）：

```c
// firmware/components/sys/config/include/nc_cfg_types.h:350
bool aff[2];        // [core0, core1]
```

- JSON `affinity: [a, b]`：`a` 對應 **core0**、`b` 對應 **core1**，1=准跑、0=唔准跑。
- 所以 **`[0,1]`＝只准 core1**、`[1,0]`＝只准 core0、`[0,0]`＝唔跑、`[1,1]`＝唔合法
  （nc_task.c:723–737：宣告核唔准就跑准嘅嗰個；兩格都准只會照固件宣告）。
- 推導：`nc_cfg_load.c`：`t.aff[k] = JSON[k] != 0`；`nc_task.c`：`a0 = cfg_aff[0]`、
  `a1 = cfg_aff[1]`、`rt->core = a0 ? 0 : 1`（如果宣告嘅核唔准）。

**修正結果**：`tasks.json` 已**改回**原意（同 project comment 一致）：

| 任務 | affinity | 實際跑 |
|---|---|---|
| render | [0,1] | core1 |
| pixel_encode_task | [0,1] | core1 |
| pixel_paint_task | [0,1] | core1 |
| pixel_effect_task | [1,0] | core0 |

`status tasks` 真機確認：render/encode/paint `aff:[0,1]`、effect `aff:[1,0]`；1200 B 的
`_comment` 亦已改正（[0,1]＝只准 core1，唔好再誤會）。

**真機量測（Master，30 s，0xF081 reset 後清零）**：`avg=20000 µs、sd=87 µs、
min=19845、max=20284、overrun=1、starved=3、late=0、bad=0`（1,532 intervals、3,482 frames）
→ 50 fps 鎖定，冇丟步。（§7.494 的 20754/68 係 ESP-NOW 風暴期間量的，唔算 A/B 對照。）

**路由器檢查（0x1105 ROUTE_GET → 0x1106）**

```json
{"set":1,"core0":2,"core1":0,
 "routes":[
   {"line":"usb0","core":0,"out":["decode0","ESPNOW"]},
   {"line":"ESPNOW","core":0,"out":["decode0","usb0"]}]}
```

- 兩條線都交 core0 解，bridge 雙向轉寄（usb0↔ESPNOW）＋本地執行，同 config 一致。
- 轉寄出口計數實測：每送一個 USB 幀（broadcast 同 unicast 都係）ESP-NOW link
  `frames +1`、`drops +0` → router 表同出口正常運作。
- 之前「廣播 slave 收唔到」唔係 router 表問題（master 確實有轉寄）；要 slave 在線再
  對照 slave 端 rx。回覆風暴（reply path call esp_now_send 幾百次）仍待修。

---

### 7.496 2026-11-30（Router＋ESP-NOW＋NC4＋OTA 更新／控制：細 chunk 方案；lab README 新章）

**方向**（用家指示）：用 router＋ESP-NOW＋NC4＋OTA 嚟更新／控制 slave。

**A. 方案：細 chunk 令 OTA／FILE 幀放得入 ESP-NOW 250 B 上限**（唔使改 firmware  fragmentation）

| 指令 | payload | frame 總長 | 最大 chunk | 建議 |
|---|---|---:|---:|---:|
| OTA_WRITE 0x2202 | 4＋chunk | 13＋chunk | 233 | **--chunk 224** |
| FILE_CHUNK 0x2002 | 8＋chunk | 17＋chunk | 229 | **--chunk 224** |

`tools/ota.py` 同 `tools/nc4_file.py put` 本身已有 `--chunk`，所以**零 firmware 改動**
就可以經 bridge 推 OTA／config：
```bash
python tools/ota.py --port COM15 --addr 0x0012 --chunk 224 <image.bin>
python tools/nc4_file.py --port COM15 --addr 0x0012 put --chunk 224 <file> /config/x.json
```
（Master router：usb0→[decode0,ESPNOW]；ACK 由 slave 經 ESPNOW reply → master → usb0。）

**B. 已驗證**：router 表（0x1105）正確；轉寄出口每幀 `frames +1／drops 0`；
單播 MODE_SET 控制 slave 成功（本地 MODE_GET 確認）；兩板同步差 3 ms。

**C. 卡住（要第二塊板）**：
- Slave B（COM17，MAC …2C:30）已唔在 USB。
- 第三塊板（COM18，MAC …33:CC）唔 boot app：esptool 可連（4 MB flash）、
  bootloader／分割表／app 全部 verify OK，但一直 `Staying in bootloader`；
  而且 **COM18 間歇 PermissionError(13)**——機上有 Thonny（`C:\Program Files\Thonny`）
  運行，好可能係佢揸住咗個 serial／按住 reset。要關 Thonny serial 監視＋掹插 USB
  先可以 flash espnow 映像＋slave-a 配置。
- 回覆風暴（§7.495）未修：經橋 OTA 靠 ACK（slave reply 經 ESPNOW 返），風暴會淹沒
  ACK；修法已計劃（reply 改 unicast 去最後 sender MAC＋peer 自動登記、frame 去重、TX 限流），
  要第二塊板在線先驗得到。

**D. 已加 lab 文件**：`modules/lab/espnow_lab/README.md`（前置、router 設定、250 B
chunk 表、經橋 OTA／FILE 指令、真機結果、已知問題、驗收次序）。

---

### 7.497 2026-11-30（ESP-NOW TX 集中化＋去重＋回覆單播：修回覆風暴嘅實作；映像建好但上機途中板被拔）

**背景**：經橋 OTA（PC→master→ESP-NOW→slave）要靠 ACK，而回覆風暴（一個 request
會 call `esp_now_send` 幾百次）會淹沒 ACK。改 lab `test_action` 的 ESP-NOW 層：

**A. 改動（`modules/lab/components/test_action/nc_test_action.c`）**

1. **唯一 TX 出口**：新 `now_txq` queue＋`now_tx_task`（prio 5 core0，1 ms pacing）；
   `now_link_write`／新 `now_reply_write` 只 enqueue，**唔再喺 RX task 直接
   `esp_now_send`**（舊版 reply 路徑喺呢個 context 放大幾百次）。
2. **回覆單播**：recv callback 記住 sender MAC（`s_now_peer`），新 `now_reply_write`
   把 handler 回覆 unicast 返 master（有 ACK/retry），**轉寄出口維持 broadcast**
   （兩個 slave 都收到）。peer 自動登記（最多 4 個，避免重複 add）。
3. **去重**：同內容幀 20 ms 內只送一次（CRC＋tick ring，8 格）→ 回覆風暴／重播保護。
4. **stats 擴充**：`0xF02A` 加 `txq_drop`／`dup`／`peers`，方便下次一睇就知有冇風暴。
5. RX 路徑：callback 只 copy（連 src MAC）入 queue；`now_task` 做 peer 登記＋parse。

**B. 建置**：`make.py build ESP32-S3-SuperMini --project ESP32-S3-SuperMini-16lane-espnow
--tests` 成功，映像 **1,463,856 B（0x1645d0，app 待驗）**；舊映像備份
`artifacts/espnow_lab_prev.bin`。

**C. 上機受阻**：OTA 去 master 途中 USB 斷（ClearCommError），之後**全部 ESP32 板
由 USB 消失**（只剩 COM3 Intel AMT）——似係用家拔咗線／hub 斷電。所以
① master 究竟上咗新映像未未知；② 新 TX 路徑未做真機驗證（未有第二塊板）。
板返嚟之後：先 `status sys` 確認 master 映像，必要時用備份映像 rollback；
再 flash 兩塊板 → 驗 `0xF02A` 一 request 只一 reply（dup/txq_drop 正常）→
再試經橋 OTA（`--chunk 224`）。

---

### 7.498 2026-11-30（回覆風暴真兇找到並修好：parser send fn 要用 esp_err_t；單板 inject 驗證 1:1）

**真兇**（唔係 TX context、唔係 ESP-NOW 本身）：

- `nc4.h`：`typedef esp_err_t (*nc4_send_fn)(void *arg, const uint8_t *frame, size_t len);`
- lab 之前把 **int-returning** 的 `now_link_write`（回 bytes，例如 218）直接塞畀
  `nc4_parser_create_in()` 做 `send`。編譯器唔會擋（函式指標 cast）。
- `main.c` 的 status 分頁：`esp_err_t serr = reply_send_tail(...); while (serr != ESP_OK &&
  (esp_timer_get_time() - t_begin) < 2000000) { vTaskDelay(1); 重試; }`
  → 回傳 218 ≠ ESP_OK → **每 1 ms 重試，最多 2 秒 ≈ 2000 次**
  → 呢個就係「一個 request 幾百至 2000 次 esp_now_send」的回覆風暴。

**修法**：新增 `now_send_reply()`（`esp_err_t` 版本）畀 parser 用；`now_link_write`
（int bytes）繼續只做 `nc4_link_register` 的 link 出口。另外保留 TX queue／去重／
回覆單播（有益但唔係真兇）。

**單板驗證**（新指令 `0xF02B ESP-NOW INJECT`：把 NC4 幀直接餵入 ESPNOW parser，
唔經 air；用 `0xF02A` 前後差睇）：

| 測試 | reply 次數 | dup | txq_drop |
|---|---:|---:|---:|
| 修之前：1 次 inject（STATUS_GET） | **2003** | 1901 | 0 |
| 修之後：1 次 inject | **1** | 0 | 0 |
| 修之後：10 次 inject | **10** | 0 | 0 |

→ 經橋 OTA 的 ACK 路徑唔會再被風暴淹沒。

**診斷欄位**（`0xF02A` 新增）：`txq_drop`／`dup`／`peers`／`parse`／`link`／`reply`／
`ra`（最後 reply 呼叫者位址，addr2line 追到 `main.c:1282 reply_send_tail`）。

**現場**：master（COM15）已上修正映像並驗證；Slave B（COM17）仍未在 USB；第三塊板
（COM22）係 PID `303A:4001`（TinyUSB CDC，用家另一邊測試 firmware），唔講 NC4。
Slave B 一插返就可以做：scan→經橋 OTA（`--chunk 224`）→ 同步。

---

### 7.499 2026-11-30（WDT 真兇：佔位 link kind=uart 建出一條幽靈 UART bus；加 NC_LINK_ESPNOW 修正）

**WDT 徵狀**（新版 espnow 映像，master 空閒都會 reboot，`rst=6`）：
```
E task_wdt: Task watchdog got triggered. - IDLE0 (CPU 0)
E task_wdt: CPU 0: decode0     CPU 1: IDLE1
Backtrace: usb_serial_jtag_ll_read_rxfifo ← usb_jtag_read(main.c:1176)
           ← nc4_bus_task_entry(nc4_bus.c:704)
```
→ decode0 一直 busy-spin（IDLE0 5 s 內冇跑）→ WDT。

**真兇**：ESP-NOW 配置為咗令 router 接受 `routes[].out = "ESPNOW"`，放咗一條
**佔位 link `kind=uart, enabled`**。main 見到 kind=uart 就起一條 **UART bus（tests
fallback port1 TX7/RX8）命名 "ESPNOW"**；該 bus PUSH+producer 與 lab 自己 register 的
ESPNOW link 撞名／爭資源，令 bus 永遠 `bus_has_ready()` → decode0 喺
`else if (bus_has_ready()) continue;` 分支無 delay 空轉 → IDLE0 餓死 → task WDT。

**修法（乾淨做法）**：新增一個真正的 link kind **`NC_LINK_ESPNOW`**（只係 config 佔位，
main 唔會建 transport／bus）：

| 檔案 | 改動 |
|---|---|
| `nc_cfg_types.h` | enum 加 `NC_LINK_ESPNOW` |
| `nc_cfg_load.c` | kind_parse 加 `"espnow"` |
| `nc_cfg.c` | kind_name 加 `"espnow"` |
| `schema/state-keys.json` | 8 個 link kind 的 values 加 `espnow`；`gen_state_keys.py` 重新生成 C＋doc（`--check` OK，crc 0x09970283） |
| `config/espnow-master/slave-a/slave-b.json` | 佔位 link `kind` 由 `uart` 改 `espnow` |

**真機驗證（master，新映像 fw `4b5899cb-dirty`／app `baaa27fd`）**：
- `status net` bus 只剩 `usb0`（**幽靈 ESPNOW UART bus 消失**）；links = ESPNOW＋usb0。
- `0x1105 ROUTE_GET`：`usb0→[decode0,ESPNOW]`、`ESPNOW→[decode0,usb0]` 正常。
- `0xF02A`：`init=1 ch=1`、各 counter 正常；`0xF02B` inject 回 reply +1。
- 正做 4 分鐘 WDT 監控（candidate fix 驗證中）。

**第三塊板（COM18，MAC …33:CC）**：用家擰開板上開關之後，PID 由 `303A:4001`
變成 `303A:1001`（USJ）；已成功 **full flash**（bootloader／分割表／otadata／
espnow app 1,460,224 B，hash verify OK）＋清空 data 分區，但板仍然停喺 ROM
bootloader（`Staying in bootloader`、DTR/RTS 四種組合都唔 boot app）→ 似係開關
把 GPIO0 拉低（BOOT/download 模式）。要請用家將開關撥返去另一邊／關掉再掹插 USB，
app 就會 boot（已燒好），之後即刻設 Slave A 做 bridge 測試。

---

### 7.500 2026-11-30（三塊板 ESP-NOW 全部在線：scan 3/3；hello／cid-aware 轉寄；橋上 FILE/OTA 可靠性問題定位中）

**現場**：
- Master `0x0001`（COM15，新映像 fw `61132ba4-dirty`／app `eebe0233`）
- Slave A `0x0011`（第三塊板，COM18，同映像）
- Slave B `0x0012`（**無 USB**，靠 ESP-NOW 在線；舊映像 fw `21d681f7`／app `5c182803`）

**已做**：
1. **WDT 根因修好**（見 §7.499）＋真機 4 分鐘 0 次 reboot。
2. **回覆風暴真兇修好**（§7.498：parser send fn 要 esp_err_t）。
3. **lab hello 廣播**（`'L','A',cid_lo,cid_hi`，每 1.5 s）＋master 自動學 peer MAC／cid；
   TX task 內補 `esp_now_peer_add`（WiFi callback context 唔可以 add）。
4. **cid-aware 轉寄**：單播幀只 unicast 去 cid 對得上的 peer（避免重複 airtime／撞 ACK）；
   廣播幀就逐個 peer unicast；未知 cid（舊映像 B）fallback broadcast。
5. 新指令 **`0xF02F ESP-NOW PEER`**：payload `[mac:6][cid:u16?]` 手動登記 peer（舊映像
   未支援 hello 時用）。真機 `{"ok":1,"peers":2,...}`。
6. 真機 **scan 3/3 全部回覆**（master 本地、A／B 經 ESP-NOW）；RTT 工具量 ~357-371 ms
   （大部分係開 port 固定成本）。
7. **經橋 FILE push 部分成功**：細檔（847 B）OK 過、多次驗證 sha 一致；但間歇
   `FILE_CHUNK @224/@448 冇回覆`，重試幾次得一次成功。

**橋上可靠性診斷（未解）**：
- 失敗時 master `ESPNOW` link frames 有 +5（代表 5 個 forward 都 enqueue 成功）、
  `tx_fail=0`；但 Slave A `rx +5（含 hello）、parse +3` → **A 只收到 3 個 NC4 幀**
  （BEGIN＋2 chunks），第 4 個 chunk 冇到 → tool 等唔到 ACK。
- `esp_now_send()` 在 TX task 嘅回傳值冇檢查 → 發射失敗會靜靜消失（候選真兇）。
- Master `usb0` link drops=29／frames=32（歷史值；大多係 PC 未開 port 時轉寄失敗），
  未見喺今次 put 期間增加。

**下一步（優先）**：轉寄加 **ARQ 重送 ×3＋接收端去重**（src+crc 50 ms 窗），令 bridge
FILE/OTA 可靠；之後先可以經橋更新 Slave B（舊映像）同量 OTA KB/s。Slave B 如果有
USB 就快好多（可以直接 flash）。

---

### 7.501 2026-11-30（按用家限制：最多兩塊板插 USB → 暫時用 ESP-NOW；三塊板全部同映像；**三機燈效同步達成**，板間相位差 2–6 ms）

**拓撲（用家最多插兩塊 USB）**：
- Master `0x0001`（COM15，USB）
- Slave B `0x0012`（COM17，USB）——已用 USB 直接 OTA 上新映像
- Slave A `0x0011`（第三塊板，**無 USB**，只靠 ESP-NOW；有獨立供電）
三塊都係 **fw `61132ba4-dirty`／app `eebe0233`**。

**真機結果**：

1. **`scan` 3/3**：master 本地、A（ESP-NOW）、B（ESP-NOW）全部回覆。
2. **三機燈效同步（廣播 MODE_SET）**：經 master USB 送 **broadcast MODE_SET（addr 0xFFFF，
   mode=2 rainbow，delay=1500 ms）** → master 本地執行＋轉寄比所有 peer；三塊都切同一 mode：
   - 第一拍 `MODE_GET`：master el=522 ms、A el=527 ms、B el=528 ms
     → **相位差 A +5 ms、B +6 ms**；之後兩拍穩定 +2/+3 ms。
   - 即係「一個 master 控制兩個 slave ＋ 三塊燈效同步」喺 ESP-NOW 上**已達成**（<10 ms）。
3. **50 fps 穩定**（10 s，各自 USB）：master `n=501 avg=19999 sd=186 overrun=1 bad=0`；
   slave B `n=500 avg=19999 sd=197 overrun=1 bad=0`。
4. 限制：經橋**唔可以**讀 A 的 `0xF081`（回覆 >250 B ESP-NOW 上限）；同步驗收用 `MODE_GET`
   （細回覆）就無問題。

**單線（IO1）**：仍未通（已量：master 送 4 幀，slave B `uart0 copied +0`；master 側
self-echo PASS）——用家最多兩塊 USB，暫時按指示用 ESP-NOW，單線遲啲再查（要三塊板
同時上線＋接線）。

**下一步**：
1. 橋上 FILE／OTA 可靠性（ACK 間歇遺失）→ 轉寄 ARQ 重送 ×3＋接收端 src+crc 去重。
2. 修好後經橋更新 A（而家已經同映像，主要用嚟做 3 機同步長跑）＋量 OTA KB/s。
3. 長跑同步（0xF081/MODE_GET）＋記錄漂移。

---

### 7.502 2026-11-30（**單線 IO1/IO2 經 AO3400 真機成功**！根因：第三塊板 gate floating 夾低 bus）

**用家接法（三塊一樣）**：`TX=IO1`（AO3400 Gate）、`RX=IO2`（Drain=bus）、Source=GND、
bus 1k 上拉 3V3。firmware = `hardware-uart-i80-48-mosfet-19200.json`（TX=1、RX=2、
`invert_tx=1`、`invert_rx=0`、19200）。

**之前一直量到 bus 永遠 0 嘅根因**：第三塊板（Slave A）當時跑 ESPNOW 配置、UART 停用
→ **IO1（Gate）floating** → AO3400 導通 → 把整條 bus 夾到 GND（其他板點 drive 都冇用）。
用 wiremap 亦掃唔到，因為 gate floating 一樣會夾低 bus → 假陰性。

**真機驗證（Master UART-only ＋ Slave B mosfet）**：
1. 先用 ESP-NOW 叫 A 把 `IO1(Gate)` 設為 output low（FET off）→ bus 即刻 idle high
   （master pin2 讀 `1`）。
2. `owlab echo`：master self-echo **PASS**（`RX +36 B、max_ok +5、echo_drop +2`）。
3. master 切 **UART-only 配置（冇 ESPNOW）** → `owlab scan`：
   **0x0012 經單線回覆**（master uart0 bus `frames=9、copied=311、max_ok=189`），
   0x0011 冇回覆（A 未上單線 config，正常）。
   → **Master ↔ Slave B 嘅 IO1/IO2 AO3400 單線通訊真機成功**。

**待做**：幫 Slave A 上 `hardware-uart-i80-48-mosfet-19200.json` ＋ `slave-a.json`
（A 冇 USB，要換 USB 或經橋推 config），令 A 嘅 gate idle low，三塊都上 bus →
單線 `scan 3/3` → 單線廣播 MODE_SET 三機同步 → 單線轉寄 OTA。

---

### 7.503 2026-11-30（**單線三機全部打通**：單線 scan 3/3、單線廣播 MODE_SET 三機同步 0–4 ms；經 ESP-NOW 橋推 config 俾 Slave A）

**做法**：
1. 用 `bridge_push.py`（新工具：chunk 級重傳＋err_offset_mismatch 用 `written` 欄位
   判斷「其實已寫入」＋err_busy 自動 reboot 清 session）經 **ESP-NOW 橋**推
   `hardware-uart-i80-48-mosfet-19200.json` 同 `slave-a.json` 俾 Slave A（無 USB）。
   - 實測：1,882 B／1,401 B 都成功（重傳到 attempt 4，証明 ARQ 方案可行）。
2. 經橋 reboot A → A 以 mosfet 配置開機（Gate idle low，唔再夾 bus）。
3. Master 切 UART-only（`master.json`）。

**真機結果（純單線，冇 ESP-NOW 參與）**：

| 項目 | 結果 |
|---|---|
| master self-echo | PASS（RX +36 B、max_ok 5、echo_drop 2） |
| **單線 `scan`** | **3/3**：0x0001 ✓、0x0011（Slave A）✓、0x0012（Slave B）✓ |
| 單線廣播 `MODE_SET`（mode=2、delay=1500） | 三塊同時切 id2 |
| **三機相位差** | 第一拍：A **+1 ms**、B **+4 ms**；第二拍 +0／+2 ms |
| 對比 ESP-NOW 同步 | A +5 ms、B +6 ms（單線仲準少少） |

**新工具**：`modules/lab/onewire_ota_lab/bridge_push.py`（可靠橋上傳檔：
chunk 重傳、offset mismatch 智能判斷、busy 自動 reboot、END SHA 驗證）。

**限制／下一步**：
- 單線現時 19200（1k 上拉＋AO3400 開漏）；經橋 OTA 要更高 baud 先實用 →
  下一步試 115200／460800（AO3400 + 1k 上拉應該頂得住），再跑單線經橋 OTA。
- Slave A／B 而家都係單線配置；實驗室映像仍然有 ESP-NOW link，隨時可以切返。

---

### 7.504 2026-11-30（修正 B2 修法：UART TX 改「環滿即丟」、零時間常數；B3/B4/B6 詳細澄清）

**用家質疑**：19200 轉寄 4 KB 觸發 task WDT，點解？佢設計上 UART 唔應該阻塞、
緩衝區放得落 4 K；並且唔喜歡「最多等 200 ms」呢種寫法。

**檢討結論（用家判斷正確）**：
- `uart_write_bytes()` 在 TX 環夠位時係即時 copy（µs）——即係佢記憶中嘅行為；
  但**環唔夠位時佢會等**到整幀入環。當時單線未接通 → 主機收唔到回覆 → 重試／
  繼續灌大幀 → 16 KB 環（4 幀）塞滿 → 19200 每幀 ~2 s → decode block > 5 s →
  task WDT。根因係「**無回覆重試 × transport 滿時等待行為**」的組合，唔係 UART 慢。
- **新修法（已 build，待上機）**：`nc_uart_drv_write()` 先查
  `uart_get_tx_buffer_free_size()`；夠位 → copy 入 ring 即返；**唔夠位 → 立即 -1**，
  由 `nc4_link` 計 drops。**零時間常數、零 `vTaskDelay`**。
  已同步更新 `docs/03_notes/tx-path-design.md §9.2`（UART 轉寄滿 = 立即丟＋計數）。

**B3（log／NC4 污染）澄清**：log 路徑 = vprintf hook → 每核 ring → `nc_log` task
（prio 2）→ 直接寫 USJ／CDC；**唔經 parser、唔經 router、唔經 decode**。
parser 只食 link RX bytes。風暴計數器 `s_now_reply_calls` 只在 `now_send_reply()`
++，log 唔會 call 佢；修前 inject 1→2003、修後 1→1 即證。共用點只有 USJ TX FIFO
（主機側 log 文字同 NC4 幀交錯，靠 SOF 重新同步）。待板上機後再做 log FULL／QUIET
對照 inject 測試。

**B4（幽靈 UART bus）澄清**：`kind` 決定「main 定模組擁有 transport」；`espnow`
係模組自己 register（lab boot 做 WiFi/ESP-NOW init ＋ `nc4_link_register`），
main 見到 `espnow` **唔建 bus／唔註冊出口**。舊 config 用 `kind:"uart"` 佔位
→ main 誤建一條名 "ESPNOW" 的 UART bus（tests fallback TX7/RX8）→ decode0
`bus_has_ready()` 空轉 → WDT。已加真 enum `NC_LINK_ESPNOW`＋schema 重生成；
唔用 kind=uart enable=0（仍會污染 s_uart_name）、唔用名字特判、唔用 net/tcp。

**B6（兩個 ESP-NOW task 的核心／CPU）**：`espnow_rx`（core0、prio5）由 queue
拿 frame → parse；`espnow_tx`（core0、prio5）單一出口 `esp_now_send`、1 ms pacing、
每 1.5 s hello。兩者大部分時間阻塞喺 queue，idle CPU 遠低於 1%，代價 2×4 KB
stack；handlers 留 core0（FAT／USB／decoder lock），pixel 一直 core1。實測 pixel
`0xF081 avg=19,999 µs/sd≈190/overrun=1` 冇受影響。可選精簡（未做，等用家決定）：
合併 TX 入 RX task、或降 prio、或移 TX 去 core1。**風暴的真正修法是 esp_err_t
契約（B3），TX queue 只係「單一出口＋去重」整理，唔係必要條件。**

**狀態**：firmware 已 build（instant-drop 版，app 待上機 flash）；**硬件已全部拔走**，
上機驗證待接返（flood 19200 期望：冇 WDT、drops 有計、scan 3/3 正常）。

---

### 7.505 2026-11-30（轉寄測試結果＋兩個新發現：AO3400 單線其實一直跑 921600；decode0 的 `bus_has_ready` 分支會 tight loop 觸發 WDT）

#### 1) 更正：AO3400 單線實際 baud = 921600（唔係 19200）
- `hardware.json` 的 UART 只認 **`baudrate`** 欄位；之前我加嘅 `"baud": 19200` 被忽略。
  `hardware-uart-i80-48-mosfet.json` 的 `baudrate` 係 **921600** → 三機單線一直係
  921600 跑（所以 scan／同步咁順）。
- `hardware-uart-i80-48-mosfet-19200.json` 已修正成真 `baudrate: 19200`（做低速對照用）。

#### 2) 轉寄壓力測試（真機、更正後事實）
- **300 幀 × 4,109 B（payload 4,096）→ 0x0012**：10.42 s、link frames +226、
  bytes +920,452、**drops +76（環滿，明示丟）**、echo_drop +198；master **冇卡死／
  冇 reboot**（up 47→59 s）。→ 轉寄本體正常，drop 行為符合「唔阻塞 decode」。
- **真 19200 + 20 幀**：link frames +5、bytes +12,363、**drops +16**、**冇 WDT**
  （instant-drop 修法驗證通過）。

#### 3) 新 bug（真兇）：decode0 `bus_has_ready()` 分支冇 yield → bridge OTA 期間 task WDT
- 症狀：經單線橋 OTA 去 Slave B，master 約 2%（~35 KB）就 `rst=6`；
  WDT dump：`IDLE0 (CPU 0) not reset`、`CPU 0: decode0`，
  backtrace 用 addr2line 解到 `nc4_bus_task_entry`（`nc4_bus.c:658`，decode loop）。
- 根因：`else if (bus_has_ready(my_core)) { continue; }` —— 当 `occ>0` 但本輪冇讀到
  資料（預算用盡／kick 邊界）時會**無 delay 死循環**，IDLE0 永遠冇機會餵 WDT。
- 修法（`2c9b2df8` 之後）：呢個分支每 64 次 `vTaskDelay(1)`，其餘 `taskYIELD()`。
  正常路徑唔會入呢個分支，所以冇吞吐影響。
- 效果：同一條橋 OTA（chunk 4096）由 **2% → 56.6%（827 KB）** 先至因為
  「WRITE ACK 遺失」而停；**master 全程冇再 WDT**（up_s 正常增長）。

#### 4) 仍然未完成：橋上 OTA 中途失敗（ACK 遺失）
- chunk 4096：去到 827,392 B（56.6%）停；chunk 1024：去到 36,864 B 停。
- 兩者都係 `WRITE 冇 ACK → 重送 1/3 → 收到 ERROR`；工具冇 offset 容錯。
- 下一步：把 `bridge_push.py` 的 offset-mismatch 容錯搬去 OTA 工具（重送時收到
  `err_write_offset_mismatch` 且 written 已前進 → 當成功），同埋查 ACK 遺失源
  （master→usb0 轉寄 vs B 回覆單播／廣播）。

#### 5) PSRAM 決定
- **UART TX/RX ring、parser region 留 internal SRAM**：S3 UART 冇 DMA，ring 由
  CPU／ISR 搬；PSRAM 經 cache 有延遲同 jitter，放熱路徑只會更慢。16 KB TX ring
  已經 ≥ 3.7 幀 4 KB（921600 一幀 44 ms），足夠。
- **跨核轉寄 staging（`fwd.c0/c1`）本來就係 PSRAM**，只係 copy staging，唔影響
  熱路徑，維持現狀。
- 結論：**唔需要改 PSRAM 配置**；速度瓶頸唔喺 buffer 位置。

---

### 7.506 2026-11-30（**經單線橋 OTA 一次過推完**：Slave B 成功上新映像；OTA 工具加自動清 session／offset 容錯／重開；Slave A 因舊映像自己 WDT 卡住 → 改走 ESP-NOW 空中 OTA）

#### 1) `tools/ota.py` 強化（答「重試污染」問題）
- **自動清潔**：開始前查 STATE；有殘留 writing session → 自動 ABORT，ABORT 無效 → 自動送
  `0x100F REBOOT` 再等；唔再需要人手 `--abort`。失敗時亦會 ABORT，唔留污染。
- **offset 容錯**：WRITE 收到 `err_write_offset_mismatch` 時解析 error payload 的
  `written`（11 bools + failed u32 + written u32 + target）：
  - `written >= offset+chunk` → 之前其實已寫入（ACK 遺失）→ 直接前進；
  - `written == offset` → 重送同一 chunk（最多 `--ack-retries` 次）；
  - `written < offset` → 由 written 重推。
- **自動重開**：session 死（例如裝置 reboot）→ `--restarts` 次內清 session、重新 BEGIN 再推。
- 新參數：`--ack-retries`（預設 6）、`--restarts`（預設 2）。

#### 2) 真機結果：單線橋 OTA → Slave B **一次過成功**
```
WRITE ok（54.3s，26.3 KB/s）
END ok（驗證通過）
APPLY 已送出，板子重啟中…
總時間 126.7s（含 BEGIN 抹 1.4 MB 約 6s）
```
- `scan` 之後 Slave B 已變成新映像：`fw=2c9b2df8-dirty app=1b9dbbaf`（同 master）。
- Master 全程冇 WDT（up_s 1028 s、rst=3）。

#### 3) Slave A：舊映像自己 WDT → 卡住（唔係工具污染）
- 經單線橋推 A 去到 32% 就 `err_end_not_writing`；A 的 `up_s` 由 17→11 s
  （`rst=6`）→ **A 自己 reboot**，session 消失。
- 根因：A 仲係舊映像（`eebe0233`，未含 decode loop yield 修正）→ 收到連續 UART
  串流時觸發同一個 IDLE0 餓死 bug → 自己 reboot。工具重試只係「A 一 reboot 就冇
  session」，唔係重複請求污染資料。
- 解決：改走 **ESP-NOW 空中 OTA**（ESP-NOW 由 lab parser 直接 dispatch，唔經
  nc4_bus decode loop，避開舊 bug）：master 切 espnow-only 配置（關 UART），
  `scan` 確認 3/3（A／B 都經 air 回），再用容錯版工具 `--chunk 224` 推 A。

---

### 7.507 2026-11-30（用家指示：暫時跳過未完成項，只保留現在能用的；現況結論）

**現時台面設定**：master（COM15）＝ ESP-NOW 配置（UART 關）；Slave B＝新映像
（`fw=2c9b2df8-dirty app=1b9dbbaf`）；Slave A＝舊映像（`eebe0233`，曾多次 rst=6，
現在只答 status、pixel `MODE_GET` 唔答 → 已降級，暫時唔追）。

**現在確實可用（今日真機驗證）**：
1. **ESP-NOW**：`scan 3/3`（master／A／B）；master＋B 同映像（含 WDT yield 修）；
   廣播 `MODE_SET` 兩板同步第一拍差 **≈5 ms**；50 fps 穩定（`avg=19,999 µs、overrun=1`）。
2. **AO3400 單線（TX=IO1／RX=IO2，實際 921600）**：master＋B echo／scan 3/3；
   **經單線橋 OTA 一次過推完**：`WRITE ok 54.3 s（26.3 KB/s）`、`END 驗證通過`、
   B 成功上新映像（總 126.7 s 含 erase）。
3. **USB 直推 OTA**：51 KB/s 穩定。
4. 已修好並上機：decode loop `bus_has_ready` tight-loop WDT（yield）；
   UART TX 環滿即丟（零時間常數）；幽靈 UART bus（NC_LINK_ESPNOW）；
   回覆風暴（esp_err_t 契約）；boot guard 誤入安全模式；TX queue／unicast／hello／peer。
5. 工具：`ota.py` 容錯（自動清 session／offset 容錯／`--restarts`）、`bridge_push.py`（ARQ）、
   `owlab.py`／`flood.py`／`wiremap.py`。

**暫時放低（已記錄、唔阻現用）**：
- Slave A 更新到最新映像（需插 USB 或再試 ESP-NOW 空中 OTA；A 舊映像會自己 WDT）。
- `bus_espnow` 由 lab 搬入 `firmware/components/bus`（PUSH 資源、零 task、零 queue）——設計已定，未實作。
- 單線三機同步（全部新映像）重驗。

**現時可用流程**：
- ESP-NOW：`owlab scan --port COM15` → 3/3；`MODE_SET` 廣播控制。
- 單線：master 上 `hardware-uart-i80-48-mosfet.json`＋`master.json` 就回到單線模式
  （B 已是新映像，可直接再測／再推 OTA）。
- OTA：`tools/ota.py --port COM15 --addr 0x00XX [--chunk 224|4096] <image>`。

---

### 7.508 2026-11-30（收工交接文件：回家跟進用）

用家要求「寫進文件，回家跟進」。已新增
**[handover-2026-11-30.md](handover-2026-11-30.md)**，內容：
1. 五分鐘上手＋現時台面（角色／cID／MAC／USB／映像／config）；
2. 模式切換（ESP-NOW ↔ 單線）可直接 copy-paste 嘅指令；
3. 常用操作（scan／echo／flood／wiremap／USB OTA／單線橋 OTA／bridge_push）；
4. 今日修好嘅 8 個 bug 摘要＋驗證數字；
5. 已知坑（A 舊映像 WDT、AO3400 gate floating、config 只認 baudrate、
   ESP-NOW 幀 250 B、FILE session err_busy、0xF081 經橋限制）；
6. 回家跟進清單 P0–P3（先插 USB 更新 Slave A → 單線三機驗收 → bus_espnow 重構
   → host run_all／release rebuild；**push 前問用家**）；
7. 今日 commit 清單（全部未 push）＋關鍵檔案索引＋量測基準數字。

之後接手：照 `handover-2026-11-30.md` §7 做即可。

---

### 7.509 2026-11-30（單線三機：A 更新到 85c8457、echo 抑制、MODE_SET 同步 5 ms、橋 OTA 去 A 32.0 KB/s）

**背景**：接手 handover-2026-11-30 的 P0／P1；A 舊映像（61132ba4）之前 USB OTA 一直 WRITE 冇 ACK。
查出 A 的 otadata 選 **ota_1（0x1a0000）**，之前寫 ota_0（0x20000）所以「燒咗唔生效」；改為
download mode 寫 ota_1 後 A boot 新映像。

**A 更新**

- 直接燒 ota_1：1,324,032 B、Hash 驗證通過 → boot `fw 85c8457 / app 3f1802fe`、cid 0x0011。
- USB OTA 測試（新 app）：`BEGIN 5.3 s`、**`WRITE ok 25.8 s／50.1 KB/s`**、`END` 驗證、`APPLY`。

**單線三機（master 用 `hardware-uart-i80-48-mosfet.json`＋`master.json`；uart0 echo=1）**

| 項 | 結果 |
|---|---|
| scan | **3/3**（0x0001／0x0011／0x0012；A `85c8457`、B `2c9b2df8`） |
| echo（3 個死位址幀） | `echo_drop +4`、`uart0 bus max_ok 5`、`copied +73`、link `drops 0` → 回音抑制在真機有效 |
| MODE_SET 廣播（mode=2、delay=1500） | elapsed：0x0001 **710 ms**、0x0011 **713 ms**、0x0012 **715 ms** → **板間差 5 ms** |
| 橋 OTA 去 A（chunk 4096） | `BEGIN 5.4 s`、**`WRITE ok 40.4 s／32.0 KB/s`**、`END` 驗證、`APPLY`；A 重啟 `rst=3`、cid 0x0011 |

**操作注意（重要）**：Master 這顆映像 **每次開 USB port 都會 reset**（`up_s=0、rst=11`）。
所以用 `owlab.py scan` 這類「每個 addr 重新開 port」的工具會在中途斷（`Device not configured`）；
多查詢測試要**同一個連線**做完（本次三機 scan／echo／MODE_GET 都係單連線）。

**未做**：長時間（30–60 min）三機同步漂移／丟步統計。

---

### 7.510 2026-11-30（UART 設定提醒：未寫 baudrate／invert／open_drain 出黃色警告；boot log 印 effective 值；host test＋文件）

**背景**：用家以前唔寫 `invert_tx`／`invert_rx`／`open_drain`，靠預設 0；但單線半雙工
同 MOSFET 反相係「寫錯就完全唔通」。要求加提醒＋可設定。

**改動**

- `nc_cfg_load.c` `apply_uart`：
  - 冇寫 `baudrate` → `ESP_LOGW`「用預設 115200；單線半雙工通常 921600（只認 baudrate）」；
  - 冇寫 `invert_tx`／`invert_rx` → 警告「預設 0；硬體有 MOSFET 反相要 invert_tx=1」；
  - `tx==rx` 但 `open_drain=0` → 警告「idle 要靠外部 pull-up（量 idle 應 3.3V）」。
- `nc_uart_drv.c` boot log 加 `invert=%d/%d open_drain=%d`。
- `cfgstruct_test`：新增 invert_tx/invert_rx/open_drain/loopback 解析＋預設 0 斷言。
- `docs/02_guides/configuration.md` §3.5：欄位、預設、TTL vs AO3400 配對表、idle 量法、
  範例 JSON、三個警告的意思。
- Lab config（`hardware-uart*.json`）加 `_comment` 講明 invert 配對。

**真機驗證**

- 新映像（`2651b17`）boot log：`UART 已啟動：port=0 TX=1 RX=2 baud=921600
  invert=1/0 open_drain=0（ring 16384/16384）`。
- 用「只有 enable＋GPIO」的 minimal hardware.json：boot log 顯示
  `baud=115200 invert=0/0 open_drain=0`；三個警告字串已編入映像（binary 檢查）。
  （警告在 USB 列舉完成前印出，冇預先開住 monitor 會睇唔到；effective 值見上面行。）
- Master 已 OTA 到 `2651b17`（app `99d06eab`），mosfet config 還原
  （921600、invert_tx=1、invert_rx=0、open_drain=0、uart0 echo=1）。

---

### 7.511 2026-11-30（第二輪身體檢查：今日 70 個 commit 對「緩衝／核心分離／數據流」；2 高 5 中 4 低，未改 code）

**觸發**：用家要求覆核今日更新有冇違反系統設計（緩衝區／核心分離／數據流策略）。

**範圍／方法**：`46349b7` → `697e5fe`（**70 commits**；firmware 28 檔 `+837/−118`）。
逐檔 diff 對判準（core-isolation I1–I3、buffers C1–C11、commands.md 四條規則、
tx-path-design §9.2）；`sizeof`＋ELF 反匯編做實證；host 測試、`gen_state_keys --check`、
兩個 content-on build。**未上板**（`/dev/cu.usbmodem1401` 打唔開：Operation not permitted）。
完整表：`docs/03_notes/architecture-audit-2026-11-29.md` §9。

**結果（2 高／5 中／4 低）**

| 級 | 項目 | 一句話 |
|---|---|---|
| ★高 | D1 stack | `nc_ncm_boot.c` 今日新增 `nc_mod_scan_t sc`：`sizeof=11,664`、ELF frame **11,712 B**，但 `ncm.boot` stack **8 KB**、`pixel_effect_task` **4 KB** → 只要 FAT 有任何 `.nct`／`.nce` 就必然 overflow |
| ★高 | D2 stack | WAMR tick（＋instantiate）搬入 effect task 4 KB；舊 ncm loop 8 KB 且註明「4 KB 對 task_tick＋native 太貼」 |
| 中 | D3 | `0x31xx MODE_*` 產品域 handler 住 tenant task；decode（core0）直接讀寫 paint（core1）私有狀態；mode table reload 會 `free()`；`static p[502]` 兩個 decoder 共用 |
| 中 | D4 | `hw_gpio`（SYSTEM）改 `CORE_ANY`＝**unpinned**，唔係「可配置」；真機 `status rt` 已見 `core=-1`（§7.470 判斷為「修好」，本次判斷係修錯方向） |
| 中 | D5 | pixel 四 loop `CORE_ANY` 對 NORMAL 任務**行為零改變**（核一向由 tasks.json 決定），但 AGENTS §10.1 仍寫死 core；manifest core 檢查降為「提示」 |
| 中 | D6 | link 回音表 `echo_q/echo_n` 跨核共享無鎖；只覆蓋轉寄幀，本機回覆的回音未處理；record 在 send 之後有細窗 |
| 中 | D7 | UART TX「零時間常數」係 check-then-write；查詢失敗時靜默落回阻塞 `uart_write_bytes()` |
| 低 | D8–D11 | MODE_STOP 借用 error fallback；`0x3101–0x3106` 未入 commands.md；5 個新 config key 未入 schema；stale 註解／schema 7 KB 重排／boot guard 20 s 語義 |

**已核實符合設計**：echo 檢查在轉寄／ADDR 過濾之前、fingerprint 只讀尾 CRC、
counters atomic；UART 環滿明示 −1＋link drops；`status nce` 唔 copy payload；
PULL poll（`last_data_us` 移出 loop）＋每 256／64 輪讓 tick；未型別 hardware 段大聲 W；
`NC_LINK_ESPNOW` 唔建 ghost transport；state cache 自建父目錄；移除死 Kconfig。

**驗證（靜態／build，非 runtime）**

- `bash tools/hosttest/run_all.sh`：**30/30**。
- `python3 tools/gen_state_keys.py --check`：OK（v2、286 key、16 unit、crc `0x09970283`）。
- `make.py build ESP32-S3-SuperMini --project ESP32-S3-SuperMini-16lane`：rc=0、
  **0 warnings**、789.9 KB。
- 同上 `--project ...-16lane-espnow --tests`：rc=0、**0 warnings**、1.4 MB；
  反匯編確認（**修復前**）`ncm_load_tasks`／`ncm_effect_load` 都係 `entry a1, 0x2dc0`。
- **未上板／未 push**：P0 修法（掃描 buffer 移出 stack＋effect stack ≥8 KB）
  之後按用家定案落地，見 §7.512。

**建議次序**：P0 D1＋D2 → P1 D3（MODE 狀態）→ P2 D6／D7（鎖／同核 assert）→
P3 D4／D5／D9／D10（pin、文件、schema）。

---

### 7.512 2026-11-30（D1／D2 修復：ncm 掃描表改 PSRAM 動態配置；effect stack 8 KB）

**背景**：§7.511 身體檢查 D1（`nc_mod_scan_t` 11,664 B 放上 stack；`ncm.boot` 8 KB／
effect task 4 KB）＋ D2（WAMR tick 喺 4 KB）。用家定案：**核心功能照跑，動態掃描
緩衝向 PSRAM 申請**（同 FILE_SCAN 的 `s_scan` 同一個 pattern）。

**改動**

- `modules/lab/components/test_ncm_action/nc_ncm_boot.c`
  - `s_scan`：`static nc_mod_scan_t`（11,664 B .bss）→ `static nc_mod_scan_t *`；
  - 新增 `scan_alloc()`：`heap_caps_calloc(MALLOC_CAP_SPIRAM)` → 失敗退 internal（`W`）
    → 再失敗 `E` 並跳過（唔靜默）；B06 掃描表長住，兩個 loader（`.nct`／`.nce`）
    各自配置、用完 `heap_caps_free()`；
  - `ncm_declare`／`ncm_boot`／`ncm_log_summary` 改指標＋NULL 防禦；
    保留「`count==0` 再掃一次」的防禦語義。
- `firmware/components/tasks/pixel_effect_task/nc_px_effect_task.c`
  - effect loop `.stack` 曾 **4,096 → 8,192** 做 A/B；量到 peak 2,792 B 後
    **最終回 4,096**（見下面「更正」；8 KB 唔係長期配置）。

**驗證（靜態／build）**

- tests ELF 反匯編：`ncm_effect_load` **48 B**、`ncm_boot`（`ncm_load_tasks` 已 inline）
  **64 B**、`effect_loop` **112 B**、`ncm_effect_tick` **64 B**（原本 11,712 B frame 已消失）。
- `s_scan` 符號由 11,664 B（host；target 11,660 B）變 **4 B**（`.bss` 不再長佔 11.6 KB）。
- content-on release 789.9 KB／tests **1,452,416 B（sha256 78be208b…）**，**0 warnings**；
  host **30/30**。

**真機驗證（2026-11-30 21:57–22:00，SuperMini `/dev/cu.usbmodem1401`，idf=v6.1.1）**

- OTA 同一個 content-on tests 映像：`BEGIN 5.6 s`、**`WRITE 42.9 s／33.1 KB/s`**、
  `END` 驗證、`APPLY`；`status sys` → `fw=697e5fe-dirty`、`app=d53a6920`。
- FAT：`/pixel/effects/plugin_v2_lab.nce`（292 B、`kind=effect`、v2、payload 212 B）。
- Boot log（真機）：`ncm: ncm_effect_load：掃描表 11660 B @0x3c167868（PSRAM）`
  → 掃描表確實落在 PSRAM（0x3C… 區），**冇**「PSRAM 配唔到 → 退 internal」W。
- `status ncm`：`arena=32768`、`used=212`、`live=plugin_v2_lab`、`backend=wamr`、
  `modules[0].ok=1/ver=2/kind=effect`；同一個 boot 2 s 內 **`frames 51 → 152`**
  （effect tick ~50/s）。
- `status rt`（8 KB A/B）：`effect hwm=5400`——**hwm 係剩餘 free**，所以
  peak = 8192−5400 = **2,792 B**（唔係用咗 5,400 B）；冇 `.nce` 時 hwm=7112 → peak 1,080 B。
  最終 4 KB：`effect hwm=1304`（free）→ peak 2,792、plugin live、冇 overflow。
- `status mem`：`plan ncm.arena 32768 psram ok`、`static.bss 136,992`；
  `status sys h_ps`：OTA 前 2,045,452 → boot 後 1,932,600（Δ112,852 B ≈
  arena 32,768＋scan 11,660＋WAMR 65,536）。
- 多次 reset／reboot（每次開 port 都 `rst=11`）全部正常起返，**冇 stack overflow／panic**。
- **未 push**。

**性能影響（同一塊板、同 config、`0xF081 --reset` 20 s 窗；唔係估算）**

| 情況 | avg | sd | bad | overrun | verdict |
|---|---:|---:|---:|---:|---|
| 冇 `.nce`（ncm tick 停） | 20,000 µs（50.00 fps） | **28 µs（0.14%）** | 0 | 2 | STABLE |
| `.nce` live（WAMR tick 喺 effect task） | 19,999 µs（50.00 fps） | **197 µs（0.98%）** | 0 | 2 | STABLE |

- tick 搬入 effect task 的代價：sd +≈170 µs（仍 <1% target）、**冇掉幀、avg 不變**；
  slack 50,000 µs 全滿、`late 0`。
- RAM：`static.bss 136,992`（`s_scan` 由 11,660 → 4 B，**−11,656 B**）；
  effect stack 最終 **4,096**（冇加）；internal 淨 **−11,656 B**；
  PSRAM：scan **+11,660 B**、`ncm.arena 32,768 B`（同之前一樣）。
  boot 後 `h_int=47,935`（8 KB A/B 時 43,839，差 4,096）、`h_ps=1,932,600`。
- 掃描係一次性（B06 declare＋兩個 loader），唔在 50 fps 熱路徑；11.6 KB PSRAM 對
  boot 冇可觀測影響（模組 instantiate 喺 boot ~836 ms 完成）。
- **限制**：現時板上 config 係 light（`i80.prd` 3 格 ×128 B）；16×600 heavy config
  未量，唔可以外推。

**更正（23:05）**：之前把 `hwm` 當成「已用 bytes」→ 先升 effect stack 8 KB；實際
`hwm` 係**剩餘 free**（見 core-isolation §11、status §7.463），8 KB 時 peak 只有
2,792 B，4 KB 足夠（剩 1,304 B）。已回 4,096 並真機重驗（`app=6fa1a8fb`、
`effect hwm=1304`、plugin live、frames 51→72）。**+4 KB 並非必需**。

**板子現時狀態**：`16lane-espnow` tests 映像（`app=6fa1a8fb`）＋
`/pixel/effects/plugin_v2_lab.nce`；要還原 release 可 OTA
`artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane.bin` 並刪走該 `.nce`。

**未做**：D3–D11（`docs/03_notes/architecture-audit-2026-11-29.md` §9）。

---

### 7.513 2026-11-30（mp_Net-Core 權威對照：0x31xx 冇新指令；D4／D5 修正為 tasks.json）

**用家指示**：mp_Net-Core 係權威；D3／D8–D11 去 mp 找答案；D4／D5 核心由
`tasks.json` 決定（AGENTS §10.1 寫死 core0／core1 係測試階段殘留）。

**0x31xx 對照（mp `slave/schema/pixel.json` 8 條）**

- 我們做 `0x3101–0x3106`；`0x3107/0x3108` 未做；**冇新指令**超出 mp。
- 唯一「超出 mp 參考實現」：`0x3103/0x3104`（schema 有、`pixel_actions.py` 冇
  `on_mode_get`；mp `02_command_index.md` 話「2026-10 已補」、`04_pixel_protocol.md`
  §0 話「尚未實作」——mp 文件自身矛盾）→ 我們按 schema 補做。
- 未達 mp 語義：`MODE_SET.brightness`（0–254／255=不改，我們忽略）；
  `MODE_STOP.action`（0=暫停、1=全關閉）＋單播 ACK（我們忽略＋冇）；
  `MODE_LIST.count` 255（我們 250）；`MODE_SET` type=0 應拒絕（我們接受）；
  DEV 模式（10 s 無通訊 → type0/id1）未做。
- mp handler 住 action 層（`pixel_actions.py`）＋`gmode`（mode_id／mode_seq／
  mode_start_at）→ **D3** 正解；`stop_mode()`＝mode_id=0、seq++ → **D8** 正解。
- mp UART config 冇 `invert_tx/invert_rx/open_drain/loopback`、亦冇 NC4 link echo
  → **D10**：5 個 key 係本專案 extension，要入我們 schema，唔可以引用 mp。
- **D6／D7**：mp 冇對應（我們自己的 link／UART 層），維持原判定；
  詳細場景見 audit D6／D7。

**D4／D5 修正**

- **D5**：NORMAL 任務核心一向由 `tasks.json` 決定（未設定＝(0,0)＝唔跑）；
  C 的 `.core` 唔係權威。AGENTS §10.1 已改成「core 由 tasks.json」。
- **D4**：`hw_gpio` 係 SYSTEM → 唔讀 tasks.json；`CORE_ANY` 只令它 unpinned，
  既非 config 亦非 pin。正解係**把 hw_gpio 納入 tasks.json**（mp 對照：
  `TaskManager.register_task()` 每個 task 都有 default_affinity＋`0x1007 SYS_TASK_SET`）。

**已改文件**：`AGENTS.md` §10.1、`docs/01_protocol/commands.md` §1.1.3、
`docs/03_notes/architecture-audit-2026-11-29.md` §9.8＋D4／D5／D8–D10。

**未改 code／未 push**；板仍 `16lane-espnow` tests 映像（`app=6fa1a8fb`）＋
`/pixel/effects/plugin_v2_lab.nce`。

---

### 7.514 2026-11-30（線路擁有權定案：唔用時間常數；每線單一 owner＋有界 queue；echo 屬 transport）

**用家指正**：D6 的記錄唔係為並行污染，係半雙工物理回音；排隊卡只解決
concurrency，唔解決回音。D7 的 200 ms 係上層過度發送（TOO MANY SEND）的
band-aid，唔應該由 transport 補；希望讀寫邏輯乾淨、冇等待、冇定時回來看。

**定案（新 [link-ownership.md](../03_notes/link-ownership.md)）**

- **一條線一個 owner**（task／core）：TX／RX 都經 owner；其他 task 只可以
  enqueue，唔可以直接 call `nc_uart_drv_write()`／改 echo 表。
- **TX**：有界 queue；owner 單一 writer → `free-size check`＋write 安全；
  queue 滿回錯誤，由**上層**（router／forward）計 drop／backpressure；
  **唔准** `vTaskDelay`／timeout／poll 去等 ring 有位。
- **半雙工 echo**：全雙工／RS485 DE 唔需要；單線（TX=RX）由 link owner 喺 RX
  入口過濾（fingerprint 係 timing-free 認法），`parser_dispatch()` 唔再查。
  `links[].echo` 保持 opt-in。
- **200 ms**：`21d681f` 加、同日 `2c9b2df` 已移除；現時「環滿即丟」只係臨時，
  check-then-write race 仍在（兩個 writer 可同時過檢查）。

**文件**：新增 `docs/03_notes/link-ownership.md`；`tx-path-design.md` §9.2／§11；
`architecture-audit-2026-11-29.md` D6／D7；本節。

**未改 code／未 push**；板仍 tests 映像 `6fa1a8fb` ＋ `plugin_v2_lab.nce`。

> 2026-11-30 後續修正：queue 係**允許的實作**（有界、FIFO、一次一幀），
> 唔係協議錯誤；見 §7.516。

---

### 7.515 2026-11-30（半雙工協議契約：single outstanding；mutex 唔等於協議；200 ms 按用家指示撤銷）

**用家指正**：D6／D7 的共同問題係防止同一／不同核心同時向同一 bus 發送
（轉寄 + 本機回覆一齊發）。邏輯上用 mutex 可以即刻解，但**協議上呢種情況
唔應該存在**：半雙工除 master 外唔應該連續發送指令；正常要等回覆或查 status
才發下一個。

**定案（已寫入 [link-ownership.md](../03_notes/link-ownership.md) §2.5）**

- 半雙工 bus **同一時間只可以有一個 transaction**：master 發一個 frame →
  等 reply（或 timeout／查 status）→ 才發下一個；slave 只可以被動回覆；
  bridge 轉寄都要等 transaction 完成。
- Busy 時第二個 send = **協議錯誤**：回 `ESP_ERR_INVALID_STATE`／`err_busy`，
  由上層計 drop／等回覆；**唔准 deep queue、唔准 block、唔准合併**。
- 半雙工 queue **有界**（見 §7.516；允許排隊、一次一幀）；唔好為
  single outstanding hardcode 1 格。
- **Mutex 只係實作工具，唔等於協議**：mutex 只保證「唔同時寫」，仍容許第二個
  send 緊接第一個；契約要寫在 link 的 `IDLE／TX／WAIT_REPLY`。
- **200 ms**：用家指示撤銷（唔應該用時間常數補上層）；`21d681f` 加、
  `2c9b2df` 已移除，HEAD 冇 200 ms。現時剩「環滿即丟＋check-then-write race」，
  屬臨時。

**文件**：`link-ownership.md` §2.5／§3／§5／§6；`tx-path-design.md` §9.2／§11；
`architecture-audit-2026-11-29.md` D7。

**未改 code／未 push**；板仍 tests 映像 `6fa1a8fb` ＋ `plugin_v2_lab.nce`。

---

### 7.516 2026-11-30（修正 §7.515：queue 係允許的實作；router 責任；一次一幀）

**用家再澄清**：code 上可以建立排隊卡，讓指令一個一個、唔混淆地發送，冇所謂；
其他問題係**用家自己注意**，唔好把 router 寫得咁亂造成回圈。

**修正定案（已寫入 [link-ownership.md](../03_notes/link-ownership.md) §2.5）**

- **Wire 上同一時間只可以有一幀**；code 可以用**有界 queue**（4–8；半雙工 1–4）
  排隊，FIFO、一次一幀、唔會 byte 交錯。**Queue 係允許的實作，唔係協議錯誤。**
- Queue 滿 → 明示 drop／錯誤；由 router 決定重試／丟。
- Protocol 的「master 發 → 等回覆／查 status → 才發下一個」係**上層責任**；
  queue 只保證唔交錯，唔保證 protocol。
- Router 要自己防環／防重複／防無限灌——**用家責任**，唔應該由 transport 加
  等待／時間常數去補。
- 全雙工 link 唔受 single-frame 限制。

**文件**：`link-ownership.md` §2.5／§3／§5／§6；`tx-path-design.md` §9.2／§11；
`architecture-audit-2026-11-29.md` D7。

**未改 code／未 push**；板仍 tests 映像 `6fa1a8fb` ＋ `plugin_v2_lab.nce`。

---

### 7.517 2026-11-30（設計原則：框架自然保護，唔好逐場景加 special case）

**用家指正**：唔好刻意處理個別東西（例如為 single outstanding 硬編「1 格」表、
把「轉寄」同「本機回覆」分開處理）；讓框架自己自然形成一套保護。

**定案（已寫入 [link-ownership.md](../03_notes/link-ownership.md) §0）**

- 所有 TX 經**同一條 link TX 路徑**、所有 RX 經**同一條 link RX 入口**；
  owner＋有界 FIFO queue 自然保證一次一幀、唔交錯、唔需要逐個來源加分支。
- **Echo 記錄係 TX 路徑的副產品**（所有 TX 都記錄），自然覆蓋轉寄＋本機回覆；
  唔需要判斷「這幀是轉寄還是回覆」。
- **Queue 深度／表大小係實作參數**，唔好用協議假設 hardcode；protocol
  （master 等回覆、router 防環）係上層責任。
- **唔用 timer／poll**：owner task 等 queue 係 RTOS 自然 block/wake。
- **Special case 係 smell**：要為某來源／某命令加分支時，先檢查 ownership／
  data flow 係咪已經錯位。

**文件**：`link-ownership.md` §0／§2.5／§3；`architecture-audit-2026-11-29.md`
D6；本節。

**未改 code／未 push**；板仍 tests 映像 `6fa1a8fb` ＋ `plugin_v2_lab.nce`。

---

### 7.518 2026-11-30（實作 step 1：link TX/echo 鎖＋所有 UART TX 經 link＋通用 RX filter＋driver 查詢失敗明示）

**背景**：用家「可以開始了」；按 [link-ownership.md](../03_notes/link-ownership.md)
的框架落第一步，唔加 special case。

**改動**

- `firmware/components/sys/nc4/nc4_link.c`
  - `echo_on` 線加 **per-link mutex**：`nc4_link_send()` 鎖住 write＋record；
    `nc4_link_is_echo()` 鎖住 consume；`nc4_link_set_echo()` 開鎖時建 mutex
    （失敗回 `ESP_ERR_NO_MEM`，唔開半套）。
- `firmware/components/sys/nc4/nc4.c`／`include/nc4.h`
  - 新增通用 `nc4_set_rx_filter(fn, arg)`；`parser_dispatch()` 只叫一次 filter，
    **唔再識 echo／半雙工**。
- `firmware/main/main.c`
  - `link_rx_filter()` → `nc4_link_is_echo()`，B10 一次裝好。
  - UART bus `.send` 由 `nc_uart_drv_send` 改成 `uart_link_send_bus()` →
    `nc4_link_send()`：**回覆＋轉寄同一條 link TX 路徑**，echo 表自然覆蓋；
    `status net` 的 `links.uart0.frames` 由現在起包括回覆。
- `firmware/components/driver/drv_uart/nc_uart_drv.c`
  - `uart_get_tx_buffer_free_size()` 失敗 → `ESP_LOGW` ＋回 −1，
    **唔再靜默落 blocking `uart_write_bytes()`**。

**驗證**

- host **30/30**；release 790.2 KB（+304 B）、tests 1.4 MB（+320 B）、**0 warnings**。
- 真機（SuperMini `usbmodem1401`、idf=v6.1.1、`app=1e2952a2`）：
  - 用 `hardware-uart-i80-48-loopback.json` ＋ `master.json`（uart0 echo=1）：
    由 USB 轉寄 1 幀 → `links.uart0.frames=2/33 B`、**`echo_drop=1`**、
    `bus.uart0.frames=2`、冇重複執行／panic。
  - 已還原 `hardware-uart-i80-48-mosfet.json`，板正常起返。
- **未做**：有界 TX queue＋backpressure（step 2）；router 防環（上層責任）；
  回覆路徑的 runtime 專項測試（`0xF00F` 用 `UART_NUM_1`，唔係 bus 的 port）。
- **未 push**。

---

### 7.519 2026-11-30（step 1b：半雙工 TX 鎖非阻塞；busy 明示拒絕，唔 block decode）

**改動**：`nc4_link_send()` 的 echo 線 TX 鎖由 `portMAX_DELAY` 改
`xSemaphoreTake(..., 0)`；拿不到鎖 → `drops++`、`last_err=ESP_ERR_INVALID_STATE`、
回 `ESP_ERR_INVALID_STATE`。理由：半雙工協議上第二個送唔應該存在（master 要等
回覆），所以**明示拒絕**，唔好 block decode 去等另一個 writer。

**驗證**：host 30/30；release 790.2 KB／tests 1.4 MB、0 warnings；
真機 OTA（`app=89e14018`）起返、`status sys` 正常。單 writer 路徑行為不變，
busy 路徑未在真機製造（要兩個 core 同時送同一條線）。

**未做**：有界 TX queue＋backpressure（step 2，吸收短 burst）。
**未 push**。

---

### 7.520 2026-12-01（step 2：echo owner task＋queue；per-UART link 名；三機同步燈效資產）

**用家指正**：echo_q/echo_n 唔可以跨核共享（最高優先）；S3 有多條 UART，
link 路徑要按各自 ID 決定；之後用 GPIO48 RGB 做三機同步測試。

**實作**

- `nc4_link_set_owner(name, core)`：echo 線指定 owner core。
- `nc4_link_set_echo()`：建 **2 格 PSRAM queue**＋pin 在 owner core 的 TX task；
  `nc4_link_send()` 只 enqueue（queue 滿回 `ESP_ERR_NO_MEM`）；write／
  `echo_record()` 只由 owner task 做 → **echo_q/echo_n 單核私有**，
  producer 唔再 touch；owner／queue 建不到才 fallback 鎖。
- **per-UART link 名**：UART bus `.send_arg = s_uart_name`，
  `uart_link_send_bus()` 用 arg 的 link 名（唔再單一 global）；
  register 後 `nc4_link_set_owner(s_uart_name, uart_core)`。
- 同步燈效（純 JSON，專案 `ports/project/S3/ESP32-S3-SuperMini-16lane/data/pixel`）：
  `effects/sync_effects.json`（id 20–26）、
  `modes/sync_{breath,rainbow,dark}.json`（id 20–22，maxF=50）、
  registry `auto_play=true` list 3 段。files: [sync-test-2026-12.md](../03_notes/sync-test-2026-12.md)。

**驗證**

- host **30/30**；release 791.2 KB（+1056 B）／tests 1.4 MB（+1120 B）、**0 warnings**。
- 真機 `app=bd8dd641` boot log：
  `link uart0 owner core 0：ESP_OK`、`nc4_link: uart0：TX task core 0，queue 2 格`。
- 半雙工 loopback：轉寄 1 幀 → `links.uart0`、**`echo_drop=1`**、`bus.uart0`；
  owner queue 路徑正常。
- 同步燈效（master 0x0001，ESP-NOW master 配置）：`nc4_log` 證實 auto_play
  `sync_breath → sync_rainbow → sync_dark`；effect／paint buffer-driven 實測
  ~150 fps，maxF 由 50 改 **150** 後換段間隔 **1000 ms**（1220→2220→3220 ms）；
  `MODE_GET` running=1；`0xF081` target=20000 µs。
- 單板 20 s（mode 20）：`n=801, frames=770, missing=-1, avg=19999 µs,
  sd=205, overrun=1, starved=31, bad=0, ring full=12814`。render 節拍穩，
  effect/paint 有 31 次 starved。
- **FILE 問題已定位**：失敗的 FILE_END 留低 `.tmp`／`.bak`，再 upload 會在
  rename 回 `err_write_fail`（大細無關），session 卡 `err_busy`；delete
  `.tmp/.bak` 後即可上載。清理後 tasks／sync_effects／modes／registry 全成功。
- **未完成**：三機同時長跑。slave A（0x0011）未接／舊 bootloader 問題；
  slave B（11401）仍係舊 bridge app（`1b9dbbaf`、cid 1），setup 時 port
  反覆 reset 未完成。詳細：[sync-test-2026-12.md](../03_notes/sync-test-2026-12.md)。
- **板現狀**：1401＝`bd8dd641` tests、ESP-NOW master＋driver-led48、
  sync 3 段燈效運行中；config 還原失敗（FILE 同上），未回到 mosfet/UART。

**未 push。**

---

### 7.521 2026-12-01（同步測試部署：1 秒一段已驗；板 identity／master 配置未上）

- **1 秒一段**：sync modes `maxF=50 → 150`；真機 log 換段
  `1220→2220→3220 ms`，每段 **1000 ms**。原因：effect/paint buffer-driven
  約 150 fps，render 50 fps；maxF 要用 effect 幀數。
- **Slave B（MAC 2c:2c:30，cid 0x0012）**：OTA `bd8dd641`＋espnow-slave-b＋
  hardware-i80-48-no-uart＋driver-led48＋tasks＋sync 資產；boot log auto_play
  每 150 幀一段，LED 3 段循環。
- **Master**：原 1401 切 ESP-NOW 後 `system.json` 寫入／fetch 不一致；
  現在 1401 係 MAC 2c:59:60、cid 0x5960、default config（I80/UART 關），
  未係 master。ESP-NOW probe 0x0012 0/5。
- **Port 名會換板**：`/dev/cu.usbmodem11401`／`1401` 跟插拔次序變；
  要先用 `esptool flash_id` MAC／`status sys cid` 認板。
- **FILE 根因**：失敗 FILE_END 留 `.tmp/.bak`，再寫同路徑會 `err_write_fail`
  （大細無關），session 卡 `err_busy`；delete `.tmp/.bak` 後可上。
  但 master system.json 寫入後 fetch 仍舊，未定位（可能寫錯板／config 回退）。
- 三機長跑仍未開始；下一步要固定 USB 插位、逐板 fetch 驗 config、再 probe。

---

### 7.522 2026-12-01（兩板同步 baseline：1 秒 3 段燈效；各自 USB）

**背景**：master ESP-NOW 配置寫入受阻（見 §7.521），改用兩塊板各自 USB 做同步
baseline；唔經 ESP-NOW，避免 master 配置依賴。

**設定**：兩塊都 `bd8dd641`、`driver-led48`、`hardware-i80-48-no-uart`、
`tasks.json`（effect core0；paint/encode/render core1；20 ms）、
sync 資產（mode 20/21/22，maxF=150 → 1 s/段）。`fps_sync.py` 每塊板只送一次
MODE_SET（delay 1000 ms），之後只讀。

**30 s 結果**

| 板 | n | frames | missing | avg | sd | overrun | starved | bad |
|---|---|---|---|---|---|---|---|---|
| 11401 @0012 | 1251 | 1203 | −1 | 19999 µs | 205 | 0 | 48 | 0 |
| 1401 @5960 | 1252 | 1205 | −2 | 20000 µs | 53 | 0 | 47 | 0 |

- 相對速率 −800 ppm；MODE elapsed 差 281→415 ms（30 s）。
- 兩板 render 都穩；starved ~47 次／板；ring full ~20k（背壓非 drop）。
- **三機未做**：第三塊板（0x0011）未接；master ESP-NOW 配置仍未上。

---

### 7.523 2026-12-01（兩板 60 秒同步結果）

兩塊板各自 USB、同一個 `bd8dd641`／driver-led48／tasks／sync 資產；
`fps_sync` 每板只送一次 MODE_SET（mode 20、delay 1000 ms），之後只讀。

| 板 | n | frames | missing | avg | sd | overrun | starved | bad | ppm |
|---|---|---|---|---|---|---|---|---|---|
| 11401 @0012 | 2751 | 2675 | −1 | 20000 µs | 49 | 0 | 76 | 0 | +363.6 |
| 1401 @5960 | 2752 | 2647 | −2 | 20000 µs | 67 | 0 | 105 | 0 | +727.3 |

- 相對 **−363.6 ppm**；MODE elapsed 差 263→411 ms（55 s）。
- 5 分鐘長跑只有 1401 成功（11401 中途斷線）：n=14501、missing−1、
  avg 19999、sd 205、overrun 0、starved 524、+69 ppm。
- **三機仍未做**：第三塊板（0x0011）未接；master ESP-NOW 配置未上。
- 1 秒 3 段燈效（maxF=150）已在兩板驗到；LED 循環。

---

### 7.524 2026-12-01（第三塊板 OTA＋slave A；ESP-NOW 仍未通）

- 1401（MAC 2c:59:60）已用 OTA 更新 `bd8dd641`（WRITE 27.6 s／51.5 KB/s，
  END 驗證通過）；配置為 **slave A cid 0x0011**，pixel 四任務 lv4/loop1、
  `0xF079` mode=sync_breath、`0xF081` target=20000 µs。
- 11401 改為 **master cid 0x0001**；ESP-NOW probe `0x0011` **0/5**
  （slave ESP-NOW link frames=0）→ 經 ESP-NOW 的 OTA／同步未通。
- 兩塊板各自 USB、master/slave 角色同步 30 s：
  n=1251/1252、frames=1248/1211、missing−1/−2、avg=19999/19999、
  sd=195/205、overrun 0/0、starved 3/41、相對 −800 ppm、
  MODE elapsed 差 271→414 ms。
- 只有兩塊 USB 板（11401、1401）；第三塊（0x0012）未枚舉，三機仍欠一塊。

---

### 7.525 2026-12-01 11:2x（返工第一件事：睇最新狀態——repo 與用家昨晚成果已 sync；台面只剩 Slave A 一塊）

**Repo**：`main == origin/main`（最新 `80c2b5b`），working tree clean。昨晚新增：
`2651b17`（UART config 漏 key 出黃色警告＋boot log effective 值）、
`697e5fe`（docs §7.510）、`f41016a`（§7.509 單線三機 3/3／echo／MODE_SET 5 ms／橋 OTA 去 A 32 KB/s）、
`80c2b5b`（**nc4 link owner TX queue＋per-UART link 名＋parser RX filter**；
專案同步燈效資產；`link-ownership.md`／`architecture-audit`／`sync-test-2026-12.md`；
AGENTS §10.1 改「核心由 tasks.json 決定」）。host `run_all` 跑過（除
`ports/presets/STATUS.md` 過期 → 已重新生成）。

**台面實測（11:20）**：
- 只有 **COM15** 一塊板（MAC `24:EC:4A:2C:59:60`，昨晚叫 1401）——
  已係 **Slave A `cid 0x0011`**、`fw=697e5fe-dirty`、`app=bd8dd641`（tests，有 0xF079/0xF081）。
- config：`system.json` links＝`usb0(usb)`＋`ESPNOW(espnow)`、routes 只有 `→decode0`；
  `hardware.json` UART `enable=0`（ESP-NOW 模式）；tasks 四 pixel 任務正常
  （`render`/`encode`/`paint`＝[0,1]、`effect`＝[1,0]、`plugin_v2_lab`＝[0,0]）。
- `status net`：buses 只有 `usb0`；ESPNOW link frames＝0（**master 未在線**）。
- `0xF079`：px=1、jobs=3、**mode=`sync_rainbow`、next=`sync_dark`**（auto_play 3 段
  1 秒循環正常）、render `started=1、frames=2603、starved=8、frame_us=19984`、
  lane `i80/1lane/8bit/px1`。
- `0xF081` 10 s：`n=501、avg=20000 µs、sd=27、overrun=3、starved=10、bad=0`
  → 50 fps 穩、render 節拍正常。
- `0x0001`／`0x0012` **冇回覆**（master／Slave B 未接）→ **三機同步仍欠兩塊**，
  同 `sync-test-2026-12.md` §8 一致。

**未解決（照舊）**：
1. Master 切 ESP-NOW 後 `system.json` 寫入／fetch 不一致（§7.521／§8）。
2. 三機 ≥30 min 同步長跑未做（要 master＋A＋B 同時在線）。
3. `artifacts/` 本機只有 11-30 舊 build；12-01 `bd8dd641` 映像唔在呢部機
   （要 rebuild 或由用家機 copy）。
4. 新 bug（昨晚定位）：失敗 `FILE_END` 留低 `.tmp`／`.bak`，再上傳同路徑會
   `err_write_fail`（大細無關）＋session `err_busy`；已記入 bug 帳目 #16，
   建議 firmware 喺 FILE_BEGIN／開機清同名 `.tmp`／`.bak`。

---

### 7.526 2026-12-01（用家定案＋實作：**轉寄 staging＝開機按路由表申請 PSRAM TX queue**；修一個新 task 搶先執行的 boot-loop assert）

**用家定案（原話意思）**：之前刻意用最小內部 SRAM 換最快傳送，所以放唔落完整指令；
但**有轉寄**（router 去其他總線）時，開機一睇路由表就應該在 **PSRAM 申請足夠大的
buffer**，慢一點但容量足，令指令內轉寄時**來源／目的地兩邊都唔受影響**。

**實作**（`nc4_link.c`／`nc4_link.h`／`main.c`）：
- 新 API `nc4_link_enable_txq(name, core)`：為 link 建「owner-core TX task＋有界 queue」，
  buffer 先 **PSRAM**、不足才 internal；轉寄用 **4 格 × 8,208 B（≈32.8 KB/link）**；
  建不到就退回同步寫入（行為仍然正確，只係唔解耦）。
- `main.c link_apply_fwd_staging()`：B10 之後掃 router 表，凡 `routes[].out` 有
  **非 `decodeN`** 的 link（去重）就逐條申請；**全部本地解碼就完全唔申請**。
  次序要在 `link_apply_echo()` **之前**（staging 先建 4 格，echo 沿用，唔會縮返 2 格）。
- `nc4_link_send()`：只要有 TX queue 就只 copy＋enqueue；queue 滿回
  `ESP_ERR_NO_MEM`＋`drops++` → decode 唔會被目的通道阻塞。
- 可觀察性：`nc4_link_json()` 加 `"txq":N`；開機 log 逐條印
  `TX task core X、queue N 格 × B（PSRAM）`＋總結「轉寄 staging：N 條 link …」。

**中途踩到新 bug（已修，已上機）**：新 TX task（prio 3）建立後**即刻搶先執行**，
但 `l->tx_q` 係喺 `xTaskCreatePinnedToCore()` **之後**才賦值 → `xQueueReceive(NULL)`
assert → 板 boot loop（安全模式「連續 98 次早崩」，addr2line：`link_tx_task`
`nc4_link.c:149`）。修法：**先賦值所有 task 會用的欄位，最後才建 task**。
（用家收到板時佢正 boot-loop；用 esptool USJ 重燒後正常。）

**真機驗證（SuperMini、loopback 配置：usb0→[decode0,uart0]、uart0→[decode0,usb0]）**
- 開機 log：
  `nc4_link: uart0：TX task core 0、queue 4 格 × 8208 B（PSRAM）`、
  `nc4_link: usb0：TX task core 0、queue 4 格 × 8208 B（PSRAM）`、
  `轉寄 staging：2 條 link 有 PSRAM TX queue、0 條冇`。
- 轉寄 8 × 4,109 B：`link frames +10、bytes +32,908、drops 0、echo_drop +6`；冇 reboot。
- 轉寄 40 × 4,109 B（1.9 s）：`frames +39、bytes +152,069、**drops +3**`（queue 滿、
  明示 backpressure）、`echo_drop +34`；decode 全程答得到指令、**冇 WDT**。
- 切返純解碼配置（slave A）：開機 log
  「轉寄 staging：路由表冇轉寄出口 → 唔申請 PSRAM（全部本地解碼）」；
  `links` JSON 兩條 txq=0；PSRAM 用量差 ≈ **102 KB**（2 條 staging＋overhead）。
- host `run_all` **全通過**（link_test 亦過）；release 1.3 MB／tests 1.4 MB **0 warnings**。
- 最終板載：`fw 82db930e-dirty、app 96c7b912`（tests），slave A 0x0011、pixel 正常。

**已知小瑕疵（未修）**：internal loopback 下第一幀偶爾趕唔切 echo 記錄 →
`usb0 drops=1`（外部接線有線延遲，正常唔會中）。staging 深度／大小未入 config
（hardcode 4 格）。

---

### 7.527 2026-12-01（用家指正：轉寄 staging 要**兩段式生命週期**——安排階段只準備、`nc_task_boot()` 之後才建 task）

**用家指正**：「我們應該有個啓動階段是用來查數值安排新東西用的，所以爲什麼會有搶佔嘅
問題，解碼器都未啓動」。→ 完全正確：問題唔係 decoder，係我喺**安排階段**（B10 link
setup）就建 prio 3 runtime task；新 task 即刻 preempt main，見到未賦值 `l->tx_q` →
`xQueueReceive(NULL)` assert（boot loop）。

**修正為兩段式**（同 UART producer 一模一樣的理由）：
1. **安排階段**（B10 前半）：`nc4_link_enable_txq()`／`nc4_link_set_echo()` 只
   **準備** queue／buffer／owner core；log
   `TX queue 準備好 4 格 × 8208 B（PSRAM，core 0；task 等 nc_task_boot 之後）`。
2. **啟動階段**（`nc_task_boot()` 之後）：`nc4_link_start_txq_all()` 才建 owner
   TX task；log `TX task 啟動（core 0、queue 4 格 × 8208 B）`。
3. 保留防禦規則：賦值全部欄位先，最後才建 task（即使將來有人喺第 2 段之前加 task）。

**真機驗證（SuperMini、loopback 配置）**：
- 開機時序 log：`boot[B07]` → `boot[B08] tm: 啟動完成 8/8` → `boot[B09] usb` →
  `boot[B10]`：link/bus 建立 → `TX queue 準備好…` → `解碼任務啟動` →
  `boot[B10] channels ok`。安排階段**冇** runtime TX task。
- 開機後 `status net` links：`uart0 txq=4 txrun=1`、`usb0 txq=4 txrun=1`
  （準備深度 4、task 已啟動）。行為驗證：轉寄 8×4,096 B → `frames +10、drops 0`；
  40×4,096 B（1.87 s）→ `frames +38、drops +4`（queue 滿明示 backpressure）、
  `echo_drop +31`、冇 WDT／冇 reboot。
- 切返純解碼（slave A）：links `txq=0 txrun=0`、PSRAM 回到 1,965,296 B；
  `cid 0x0011`、pixel 正常。
- host `run_all` 全通過；release/tests 由同一份 code 建（0 warnings）。
  最終板：`fw dbb09ccd-dirty / app 673be1da`。

**文件**：`link-ownership.md` §6 加「生命週期（兩段式）」＋ `txrun` 可觀察；
bug 帳目 #17 改寫成「生命週期違規 → 兩段式 + 賦值次序」兩層修法。

---

### 7.528 2026-12-01（三機驗收準備：`accept3.py`＋runbook；台面暫只有 Slave A 一塊）

用家揀「③ 三機上線後跑同步＋轉寄 OTA 驗收」。已準備：

1. **`modules/lab/onewire_ota_lab/accept3.py`**（新）
   - `identify`：逐個 USB 板讀 cid／fw／app／up（真機試過，認到 COM15 = cid 0x0011、
     app 673be1da）。
   - `sync`：master 廣播一次 `MODE_SET(mode, delay)` → 逐 round 逐 cID 讀 `MODE_GET`
     （master USB、A/B 經 master 轉寄），自動計相位差（board elapsed − master）。
   - `ota`：包 `tools/ota.py`，推完等幾秒再用 `status sys` 對照目標 `app` 有冇變。
   - USB 板最多兩塊嘅限制已納入：master＋B 插 USB，A 只靠 ESP-NOW。
2. **`docs/00_pm/acceptance-3board-2026-12-01.md`**（runbook）
   - 上映像／角色（`espnow_lab.py setup --role master/slave-b`）、同步 PASS 準則
     （mode_id 全 20、skew ±10 ms）、轉寄 OTA 兩條路（ESP-NOW 橋 chunk 224；
     單線橋 chunk 4096）、驗收記錄表、疑難排解。
3. 現時台面：**只有 COM15 一塊**（Slave A，cid 0x0011、app 673be1da、up 624 s、
   PSRAM 1,965,460）。**等用家插 master＋Slave B 兩塊 USB** 就可以即場跑
   `accept3.py sync`／`ota`。

---

### 7.529 2026-12-01 三機驗收（ESP-NOW）：3/3 在線＋同步 PASS；橋上 OTA 進行中

**台面**（三塊都插 USB，逐塊直配，唔再靠單線）：
| 角色 | USB | MAC | cid | 映像 |
|---|---|---|---|---|
| MASTER | COM15 | 24:EC:4A:2C:59:60 | 0x0001 | fw dbb09ccd-dirty / app 948bfe6e |
| SLAVE A | COM17 | 24:EC:4A:2C:2C:30 | 0x0011 | 同上 |
| SLAVE B | COM18 | 24:EC:4A:2C:33:CC | 0x0012 | 同上 |

**單線評估（今次台面）**：19200 open-drain 三塊並線時**唔穩定**（slave 送 5 幀 master 只收到 1 幀）；
921600 mosfet 因冇外部 1k 上拉，echo 完全收唔到。→ 驗收改用 **ESP-NOW**（master 一條 USB 驅動）。

**3/3 在線**：`owlab scan --port COM15` → 0x0001／0x0011／0x0012 全部回覆，app 一致 `948bfe6e`。
master links：`ESPNOW txq=4 txrun=1`（轉寄 staging 生效）。

**三機同步 PASS**（broadcast MODE_SET mode=20 delay=1500ms）：
- 8 round × 5 s：三塊 `mode_id=20、running=1`；skew（board−master）**全程穩定 −3 ms（A）／+8 ms（B）**，零漂移。
- FPS（0xF081）：avg **19,999／19,999／19,996 µs**（≈50 fps）、overrun 2／2／2、starved 14／12／10、frames 6983／6905／5310。
- LED 肉眼：三塊 1 秒 3 段（sync_breath/rainbow/dark）同步循環。

**橋上 OTA**：經 master ESP-NOW 推 `app 948bfe6e` 去 SLAVE A（chunk 224，背景執行）—— 結果待補。

---

### 7.530 2026-12-01 節點發現（搜尋掃描）Phase A 落地：0x1002／0x100D／0x100E＋FF 廣播政策

**用家定案**：「FF 絕大多數情況唔回應，暫時只有 0x100D 會回應；回覆要有隨機抖動＋重試＋超時。」

**實作**
- **命令**（吸收 `mp_Net-Core` 2026-10 真機定案）：
  - `0x1002 SLAVE_ANNOUNCE`（廣播、單向唔回；`ver,cid,role,mac,fw,app`）
  - `0x100D IDENTIFY_REQ`（廣播；`ver,reply_cid,timeout_ms,force`）→ 節點喺窗內抽 **k=2**
    個獨立隨機時刻回 `0x100E`（26 B：cid/role/mac/fw/app/up/caps），**單播 reply_cid**，唔用 FF 回。
  - `0x1016 SET_MASTER` 保留（無 ACK，靠 0x1101 回查）。
- **FF 廣播政策**（預設 `NC_ACT_BCAST_DROP`，例外表）：
  - 查詢類（STATUS_GET／MODE_GET／ROUTE_GET…）→ 廣播**唔執行、唔回**；
  - `MODE_SET`／`MODE_STOP`／`0x1002` → 執行、**唔回**；
  - **只有 `0x100D`** → 產生回覆（單播 reply_cid）。
- **非阻塞 deferred reply**：`nc4_defer` 小 ring（depth 8、per-core），由解碼迴圈到期送；
  handler 只排程、唔 sleep。抖動用 `esp_random`（唔用開機時鐘）。
- **工具**：`tools/nc4_identify.py`（搜尋掃描、延遲／重複統計、`--json`）。
- **host 測試**：`tools/hosttest/identify_test` 59 項（編解碼、抖動、defer ring、depth、core 過濾）。

**真機驗證（單板 master 0x0001、19200 單線）**
- 開機公告：`📣 開機公告：cid=0x0001 → 2 條 link（唔等回覆）`（uart0＋ESPNOW）。
- 搜尋掃描：`nc4_identify.py` → 1/1 節點；`latency≈245 ms`（500 ms 窗內隨機）；重複回覆 3＝k−1 重試，已去重。
- app hash 一致：status `0becffb2` ⇔ identify `0becffb2`。
- FF 政策：broadcast `STATUS_GET` → **0 回覆**；unicast 照舊正常。
- host `run_all` 全通過；release 0 warnings；tests 映像 1.4 MB（分區剩 7%）。

**未完成（Phase B 待三機同日上電）**
- 三機 ESP-NOW 搜尋掃描 10/10、同 cid 碰撞重試對比（k=1/2/3）、轉寄兩跳搜尋掃描。
- FF 節流由「來源 link」升級「問者 MAC」（需要 ESP-NOW 來源 MAC 鉤子）。
- 0x1403–0x1408 提速（Phase C）未做。

**§7.530b 預設值對齊舊項目（2026-12-01 用家指示：「其餘的設定預設是根據我的舊項目」）**

- **節點回覆 k = 1**（舊項目預設；之前暫定 2）→ 搜尋掃描重複回覆 0。
- **主控掃描 = 1 輪**（舊項目 Q2 定案：一輪收集，漏的由使用者再掃）；`--rounds` 仍可調。
- **FF 廣播回覆節流＝問者 MAC 鍵**（保留最近 4 個、**冇時間窗**、`force=1` 清除重發）；
  UART／USB 冇 MAC 時 fallback 來源 link 名。實作：`nc4_note_rx_source_mac()` /
  `nc4_rx_source_mac()`，ESP-NOW `now_task` feed 前記低來源。
- 其他照舊項目：`timeout_ms=0` → 立即回；`0x1016` 無 ACK（靠 0x1101 回查）；
  開機公告一次、週期公告唔做；`0x1403–0x1408`（Phase C）預設 bus_type=7、bus_id=0、
  target=921600、timeout_ms=3000、默認 baud 115200。

真機驗證（單板 0x0001、新映像）：
- A 定向搜尋掃描：1/1、重複 **0**、latency 296 ms（500 ms 窗內隨機）。
- B FF 第一次：1/1 回覆（224 ms）。
- C FF 第二次（同一問者）：**0 回覆**（節流生效）。
- D FF + force：**重新回覆**（117 ms）。

---

### 7.531 2026-12-01 Phase B 三機驗收（ESP-NOW）：搜尋掃描 3/3、FF 節流、同步回歸

**三塊板（全部新映像 `fw a51ef0c3-dirty / app c5d86956`）：**
| 角色 | MAC | cid | 備註 |
|---|---|---|---|
| MASTER | 24:EC:4A:2C:59:60 | 0x0001 | espnow-master、COM15 USB |
| SLAVE A | 24:EC:4A:2C:2C:30 | 0x0011 | espnow-slave-a |
| SLAVE B | 24:EC:4A:2C:33:CC | 0x0012 | espnow-slave-b |

**搜尋掃描（0x100D）**
- 一輪（舊項目預設 k=1、rounds=1）：**8/10** 次 3/3（2 次漏一個 → 符合舊項目「漏的再掃」設計）。
- `--rounds 2`：**10/10**，平均 **1.91 s**；`--rounds 3`：10/10、1.97 s（其中一次用到第 3 輪）。
- 工具已切換：`accept3.py identify`、`owlab.py scan --search` 都改用 0x100D；經 master USB 一次見到 3 個節點（slave 經 ESP-NOW 回覆、master 轉寄到 USB）。

**FF 廣播節流（reply_cid=0xFFFF）**
- 第一次：3/3 回覆；第二次（同一問者）：**0 回覆**；`--force`：3/3 重發 ✅

**三機同步回歸（broadcast MODE_SET mode=20 delay=1500）**
- 三塊 `mode=20、running=1`；skew 穩定 **+1~2 ms（A）／+5~8 ms（B）**（20 s、5 輪，零漂移）✅

**已知限制**：rounds=1 有約 20% 漏節點（舊項目刻意的預設）；要一次過全中就用 `--rounds 2`。

---

### 7.532 2026-12-01 用家指正：改稱「搜尋掃描」；FF 廣播本身零回覆（再確認）

- **用語**：全 repo 由「盲掃」改為「**搜尋掃描**」（search scan）；工具
  `owlab.py scan --search`、`accept3.py identify` 同步。舊 `--blind` 別名已移除。
- **FF 保證（再次寫清楚）**：
  - **FF（0xFFFF）廣播本身：零回覆**。節點收到 `0x100D` 之後，`0x100E` 係
    **單播去 payload 嘅 `reply_cid`**（工具預設 `0x0001` 具體 cid），唔係回 FF。
  - `reply_cid=0xFFFF` 只係舊項目兼容嘅「FF 回覆模式」（節流：同一問者 MAC 只回一次），
    預設工具唔會用。
- **隨機分佈驗證（12 次定向搜尋掃描，`timeout_ms=500`、k=1）**：

  | 節點 | 取樣 | 範圍 | 平均 | 不重複 | 全部 [0,500] |
  |---|---|---|---|---|---|
  | 0x0001 MASTER | 12 | 18–408 ms | 227 | **12/12** | ✅ |
  | 0x0011 SLAVE A | 11 | 22–382 ms | 186 | **11/11** | ✅ |
  | 0x0012 SLAVE B | 10 | 46–488 ms | 247 | **10/10** | ✅ |

- **ESP-NOW 橋上 OTA 判定**：stop-and-wait（224 B/chunk、每 chunk 等 ACK）實測幾分鐘只推
  約 1 KB → 1.4 MB 需幾十至過百小時 → **現設計不可行**；要有意義需改 windowed OTA。
  驗收改走 **單線橋＋Phase C 提速**（舊項目 0x1403–0x1408，115200→921600，28–32 KB/s 已驗）。

---

### 7.533 2026-12-01 17:0x（同步實驗前置：主從延遲量測工具、5 段燈效資產；schedule 快取格式落地）

**用家方向（原話意思）**：先建立好環境再談核心計劃。核心計劃＝
① 開機效果（現況可接受）；② master 要有 schedule 系統（參考 `mp_Net-Core`）；
③ 留意 `.json` 的**壓縮快存**（開機掃描、冇改就用快取、放 PSRAM）；
④ 另一個燈效模式，開頭 RGB 分三次呼吸，其餘同現時一樣；
⑤ 開機約 5 秒後由 schedule 觸發一次 `MODE_SET`，觀察三機。
前置：**(a) 主從指令延遲點偵測**、**(b) 現有模式真係穩定（要量）＋核心負載平衡**。

**台面（今日 16:5x–17:1x 一直變）**：16:53 `identify` 三塊（app `c5d86956`、fw `19b4e278`）→
16:56 Slave B `0x0012` 消失、master 重啟（`up` 2318→19 s、`rst=11`、mode 冇跑）→
17:12 只剩 master `0x0001`（A `0x0011` 亦離線）。所以**三機長跑仍然欠板**。

**① `accept3.py` 修一個真 bug**：runbook 自己寫的 `--addrs 0001,0011,0012` 一跑就
`ValueError`（`int('0001', 0)` 前導零在 base 0 之下係八進位語法錯誤）。改成一律
十六進位解析（可 `0x` 前綴）。修好之後 dry-run 正常讀到 `0x0001`／`0x0011`。

**② 新工具 `modules/lab/sync_lab/skew.py`（主從延遲偵測）**
- 問題：`accept3 sync` 直接比各板 `elapsed_ms`，但那是**順序讀取**——第 3 塊讀的時候
  已經比第 1 塊遲幾 ms，相位差夾住讀取次序。
- 做法：`start = host_mid − elapsed`（host_mid = 送出／收到回覆的中點），把板報的
  `elapsed` 換算成主機時間軸 → 讀取次序唔再影響結果；同一塊板 `start` 隨時間的斜率
  ＝ 相對晶振漂移。
- 40 s smoke（2 板、mode 20、delay 1500）：A 比 master 遲 **+1.2…+6 ms**，量測噪聲
  ±2 ms。20 ppm 相對漂移 ≈ 36 ms／30 min → 信噪比足夠做長跑。
- 只用 `MODE_GET`（11 B 單幀）；`0xF081` 回覆 >250 B，經 ESP-NOW 讀唔到，唔可以用。

**③ 5 段同步燈效資產（用家定案：R→G→B 各 1 s、之後 rainbow 1 s、dark 1 s）**
- 新 mode `sync_breath_r/g/b`（id 23/24/25，`maxF=150`、單色寫入 r/g/b）；
  effect 用現有 `sync_effects.json` 的 `sync_breath_r/g/b`。
- `registry.json`（16lane 專案，lab 上載來源）`auto_play=true`、
  list = `[sync_breath_r, sync_breath_g, sync_breath_b, sync_rainbow, sync_dark]`
  → 開機效果＝5 段循環；舊 `sync_breath`（id 20，三色同時）仍然可以個別 `MODE_SET`。
- `espnow_lab.py ASSETS` 已加三個新 mode。本機驗證：9 個 mode、id 唯一、registry
  全部解析得到、每個 map 的 effect 都存在。

**④ schedule 快取格式（`NCSCHED`）落地**
- 新 component `firmware/components/tasks/schedule/`：`nc_sched_fmt.c/.h`（**純 C**，
  冇 ESP 依賴）。格式：32 B header（magic／ver／n／repeat／src_size／src_mtime／
  frames_len／crc）＋ 8 B×n item 表（ms／off／len）＋**完整 NC4 幀**嘅 frames blob。
- 設計理由：runtime 只 push bytes（CRC／endianness／hex 全在建 cache 時做完），
  cache 亦最細；開機只 `stat` 檔案對 `size/mtime` → 命中就用快取（PSRAM），
  唔中才 parse JSON 重建（同 `state.ncst`／`<key>.ncc` 同一套規矩）。
- host test `tools/hosttest/sched_test`（run.sh／run.bat）：**50 項全過（MSVC）**，
  覆蓋 CRC 標準向量、空排程、3 筆 roundtrip、同 ms、上限 64 筆、cap 差 1 byte、
  截斷、magic／ver／CRC／off 唔順序／幀太短／frames_len 唔夾。
- 設計稿 `docs/03_notes/schedule.md`：檔案格式、注入路徑（**虛擬線 `sched`**：PUSH bus、
  `{in:"sched", out:["decode0","ESPNOW"]}`，同 `nctx`／`outbound` 一樣係 pseudo-source）、
  可觀察（`status sched`＋`/data/schedule_trace.log`）、邊界。

**未做（下一輪）**
1. 裝置側 schedule：讀檔／cache 重建（原子寫＋`.bak`）／task loop（1 ms 週期）／
   `sched` PUSH bus＋`router_from_cfg()` 放行 `sched`＋main.c B10 建立。
2. 主機工具（`status sched` 查詢、排程檔上載）。
3. 上板驗證全部未做：本機 **WSL 被 sandbox 擋（`Wsl/E_ACCESSDENIED`）**，
   `bash` 係 `C:\Windows\system32\bash.exe`；只有 `gcc`（`C:\ASR_Tools`，缺 `cc1`）。
   所以 `run_all.sh` 同 `make.py build` 今次跑唔到 → host test 用 MSVC 逐支跑、
   韌體建置要留給可用環境（或用家自己跑）。
4. 三機長跑（欠 Slave B／A 在線）。

---

### 7.534 2026-12-01 17:2x（三機環境重建：5 段開機效果上齊三塊；同步量測得相對漂移 +34 ppm）

**台面**：17:12 三塊全部返嚟（master `0x0001` USB＋`0x0011`／`0x0012` 經 ESP-NOW）。

**① 5 段資產上三塊**
- master（USB）：4 個檔（3 個單色呼吸 mode＋registry）`nc4_file.py put --chunk 4096`，全部 OK。
- Slave A／B（ESP-NOW 橋）：`nc4_file.py put --chunk 224` **第一個檔就死在 CHUNK @448**
  （轉寄失 ACK，同已知 ~50% 遺失一致）→ 改用 `modules/lab/onewire_ota_lab/bridge_push.py`
  （逐 chunk 重傳＋offset 核對＋BEGIN 重開）。7 次傳輸全部成功，最差一次要
  `attempt 4`（BEGIN busy／END 冇回覆）。先 `delete <path>.tmp` 清掉失敗殘留（bug #16）。
- **reboot 三塊**（`0x100F`）。Slave B 第一次收唔到 reboot（`up_s` 仍 4368 s；要重發
  3 次才成功）。reboot 後 boot log 證實新 5 段：
  `sync_dark → sync_breath_r → sync_breath_g → sync_breath_b → sync_rainbow`
  （每 150 幀 ≈1 s，即開機效果）。舊 `sync_breath`（id 20，三色同時）保留可個別選。

**② `identify`（0x100D）經橋唔可靠**：boot 後 600／900 ms 窗全部只見 master；
1500 ms 見到 A；2500 ms 又冇。**單播 `status sys` 反而穩定**（A／B 都即時答）。
→ 之後量測用單播（`skew.py` 就係咁做），唔用廣播搜尋掃描點名。

**③ 同步量測（`modules/lab/sync_lab/skew.py`，2 分鐘、13 樣本 × 10 s）**
- 全部 `id=23`；`start` 板間差 **+2.9…+9.1 ms**（A 比 master 遲 3–8 ms、B 遲 4–9 ms）。
- 線性擬合（相對 master）：**A +34.3 ppm、B +35.2 ppm**（≈ +2.1 ms/min），
  殘差 sd 1.4–2.4 ms。兩塊 slave 幾乎同速率 → 似係 master 的時鐘偏慢約 34 ppm。
- 換算（`fps-stability.md` §2.6）：±20 ms（一幀）≈ **10 min** 要 resync；±1 ms ≈ **30 s**。
- 量測方法重點：`start = host_mid − elapsed`；**慢 RTT（>120 ms，轉寄重傳）樣本要剔除**
  （一個 1 s RTT 會令中點偏幾百 ms）。skew.py 已加 `--rtt-max`（預設 0.12 s）。

**④ 順手發現（要寫入 commands.md）**：`0x3104 MODE_GET` 的 `mode_id` **只有 `MODE_SET`
會更新**；registry `auto_play` 換場**唔會**改 `s_cur_mode_id`。所以 MODE_SET 之後
讀到的 id 固定、而 `elapsed` 係由 MODE_SET 起算的純錨點 —— 對量時鐘差反而更好
（唔受內容換場影響），但**唔可以用 mode_id 判斷「而家播到邊一段」**；要睇 LED 或者 log。

---

### 7.535 2026-12-01 17:5x（schedule 落地：`/schedule.json` → `sched` 虛擬線；真機開機 5 秒廣播 MODE_SET 成功）

**實作**（`firmware/components/tasks/schedule/`）
- `nc_sched_fmt.c`：NCSCHED 快取格式（§7.533 已有；host test 50 項）。
- `nc_sched_task.c`：任務 `schedule`（NORMAL、level 4、order 60、1 ms tick、core 由 tasks.json）。
  - 開機 `stat(/data/schedule.json)`：冇檔 → 產生空範本；有檔 → 先試 `/data/cache/schedule.ncc`
    （對 `size`＋`mtime`），命中就用 PSRAM 快取；唔中才 cJSON parse → pack 成完整 NC4 幀
    → `nc_sched_encode()` → 原子寫 cache（`.tmp` → 改名，舊檔留 `.bak`）。
  - 每 tick：到期就把整幀 `nc4_bus_push()` 入 `sched` bus 並 `nc4_bus_kick()`；
    支援 `repeat`（0 一次／-1 無限／N 次）；檔案被刪 → 即時失效。
  - 狀態可查：task provide `sched.status`（armed／n／repeat／idx／sent／drops／cache／bus）；
    另外**已加** command-line 查詢要等下一版（現時 `status` 只認 `nc_status_register` 的區塊）。
- `nc_schedule.h`：`nc_schedule_bind_bus()`／`nc_schedule_json()`。
- `main.c`：`router_from_cfg()` 放行 pseudo-source `sched`；B10 新增 `sched_bus_setup()`
  （PUSH bus、4 槽 × 256 B、core 由 `routes[].out` 的 decodeN 決定），建好即 `bind`。
- `firmware/CMakeLists.txt`：`components/tasks/schedule` 加入 `_nc_extra_dirs`；
  `main/CMakeLists.txt` PRIV_REQUIRES 加 `schedule`。

**順手修一個真 bug**：`nc4_bus_push()` 由第一版就 declare 喺 `nc4_bus.h`，但**從來冇實作**
（之前只有「先拿空指標再 recv」的 producer，所以冇人 link 到它）。schedule 係第一個
「手上有現成 bytes」的 producer → link 時爆 `undefined reference`。已在 `nc4_bus.c`
補實作（begin → memcpy → commit；超出一格回 `ESP_ERR_INVALID_SIZE`，滿回 `ERR_NO_MEM`）。

**真機驗證（master 0x0001，fw `13116a7e-dirty` / app `ce9cd04d`）**
- 開機 log（一次過看到四件事）：
  `buf sched.slots 4 × 256 B` → `bus +sched（push…）` → `排程虛擬線 sched：decode0、4 槽 × 256 B`
  → `sched 虛擬線：已綁定` → `loop [schedule] L4 → core 0`。
- 單筆排程（`+5000 ms` 廣播 `MODE_SET id=23 delay=0`）：
  `px_paint: MODE_SET：id=23 delay=0 ms（start=5417 ms）` ＋
  `schedule: 排程完成（1 cycle、共 1 筆、sent=1 drops=0）` → **開機 5 秒自動觸發成功**。
- 5 段開機效果照跑（auto_play `sync_breath_r → g → b → rainbow → dark`，每 150 幀）。
- 三連發（+5000／+5060／+5120 ms，同一個 MODE_SET ×3）：master 與 Slave B 的
  `start` 差 **+1.3／+2.7 ms**（即同一次起播，B 只遲 1–3 ms）；**Slave A 冇收到**
  （elapsed 仍係上一次手動測試的錨點，A 的 MODE_GET 亦間歇冇回覆）。

**未完成／下一步**
1. **Slave A 收唔到排程廣播**：要查 A 的 ESP-NOW 接收（是否只收到部分、或 A 的
   reply／rx 有問題）。呢個就係用家講「主機即刻執行、從機有少少延遲」要量化的部分；
   已有 `skew.py` 可以逐次量，但要先令 A 穩定在線。
2. 排程送達可靠性：ESP-NOW 廣播冇 ACK，單次可能漏 → 已經可以用「同一個 ms 附近連發
   幾筆」workaround，但應否由 firmware 內建 retry 要再定。
3. `status sched.status` 喺 CLI 讀唔到（`status` 只認 `nc_status_register` 區塊）→
   下一版加一個 status 區塊或者在 `0x1101` 的 provides 顯示。
4. 5 段資產只上咗 16lane 專案；三塊板的 fw 版本唔同（master 新、slaves 舊）→
   之後要統一。

---

### 7.536 2026-12-01（用家指正：唔應該另開 `sched` 虛擬線 —— 本機來源就係 `nctx`；單板已驗）

**用家指正**：「sched 虛擬線我記得我有設計類似的東西的你再找一找；schedule 未必需要
現在用 USB 控制，一個也可行。」

**搵返既有設計**：[routing.md](docs/03_notes/routing.md) §1／§2.1 早已定案 ——
- 舊專案 `self`（in）→ 新名 **`nctx`**；`vbus`（本機虛擬總線）**明確移除**，
  理由正是「`vbus` 係一條總線，跟 `self` 的語意重疊，最後變成表裡有、永遠查不到」。
- 本機三條路：`exec`（直接 dispatch）／`nctx`（本機 → 自己）／`outbound`（本機 → 外）。
- `nctx`／`outbound` 永遠存在；冇寫就自動補 `nctx → ["decode0"]`、`outbound → []`。

我開一條 `sched` 等於**重複造 vbus**，係錯的。已改：

| 之前 | 之後 |
|---|---|
| `sched_bus_setup()`、bus 名 `sched` | `nctx_bus_setup()`、bus 名 `nctx`（main B10，routing.md §2.1） |
| `router_from_cfg()` 額外放行 `sched` | 撤回（`nctx`／`outbound` 本來已放行） |
| master system.json 加 `{"in":"sched",…}` | 用既有 `{"in":"nctx","out":["decode0","ESPNOW"]}` |
| `modules/lab/.../espnow-master.json` 冇 nctx 列 | 已加（`espnow_lab setup --role master` 會帶埋） |

**真機驗證（單板 master 0x0001、新 build；用家講一個板都可行）**
- 開機 log：`轉寄：nctx → ESPNOW ok` → `bus +nctx（push…）` →
  `本機來源 nctx：decode0、4 槽 × 256 B` → `schedule: 本機來源 nctx：已綁定` →
  `loop [schedule] L4 → core 0`。
- 排程 3 筆（+5000／+5060／+5120 ms）：`MODE_SET：id=23 delay=0 ms` ×3
  （`start=5413／5473／5533 ms`）→ `排程完成（1 cycle、共 3 筆、sent=3 drops=0）`。
  **單板完全唔經 USB 控制**：開機自己按時間軸執行。
- 三機（master＋A＋B）之前已驗過 master 與 B 差 1.3–2.7 ms；A 的接收問題照舊未解
  （屬另一件事，單板 schedule 唔受影響）。
- 建置綠（-16 B）、OTA 上 master（`fw fe0d5a3b-dirty`）；`docs/03_notes/schedule.md`
  §3 已改寫成 `nctx`（並保留「第一版造錯 sched」的紀錄）。

---

### 7.537 2026-12-01 21:4x（macOS 開埠 reset 真兇＝DTR/RTS **邊沿**；`open_serial()` 改 POSIX 保持拉高；USB 已通、UART 仍然冇 link）

**用家回報**：重新插過 USB（`/dev/cu.usbmodem11401` 21:42 重新出現）→ 仍然
`tools/nc4.py status` 失敗：`OSError: [Errno 6] Device not configured`（write 時）。

**診斷（全部真機）**
- 板在線：ioreg 見 Espressif `USB JTAG/serial debug unit`；`os.open()`＋`tty.setraw()`
  可以正常寫入、`status sys` 正常回覆 → **唔係線／板／USB 硬件**。
- pyserial 一 `open()`：`up_s` **20 → 3**、`rst=11`（`ESP_RST_USB`）→ 板重啟、CDC
  重新枚舉，跟住 write 就 `ENXIO`。
- 對照實驗（同一塊板、同一個埠）：
  | 開埠方式 | 結果 |
  |---|---|
  | raw `os.open`＋`tty.setraw` | 正常，`up_s` 19 → 23 |
  | pyserial `dtr=False, rts=False`（舊 `open_serial()`） | 重啟，`up_s` → 2 |
  | pyserial `dtr=True, rts=True` | 唔重啟，`up_s` 14 → 19，write OK |

**根因**：macOS 開 port 時 driver **已經拉高** DTR/RTS；pyserial `open()` 一定會寫一次
線狀態（`_update_dtr_state()`／`_update_rts_state()`，`dtr` 冇設都照寫 False），
所以 `dtr=False` 等於「拉高 → 拉低」＝**一個邊沿**，S3 的 USB-JTAG 把邊沿當 reset。
Windows 側 driver 開埠係低電平，寫 False 才唔會有邊沿 → **兩個平台要相反值**。
（§7.486 寫「macOS 本身冇事」係錯的，原因就係 macOS 上 False 才製造邊沿。）

**修法**：[`tools/nc4_demux.py`](../../tools/nc4_demux.py) `open_serial()`：
`keep_high = os.name != "nt"` → `s.dtr = s.rts = keep_high`，docstring 加對照表。
影響 `nc4.py`／`ota.py`／`nc4_file.py`／`nc4_identify.py`／`effect_bench.py`／`fps_*` 等全部工具。

**驗證（master `0x0001`、`fw fe0d5a3b-dirty`）**
- `nc4.py --addr 0x0001 status sys`：`up_s` 57 → 60 → 61 **連續**、`rst=0`（唔再重啟）。
- `nc4_file.py --addr 0x0001 query /data/config`：`exists 0`、`free 352256 B`。
- `nc4_identify.py`：掃到 1 個節點（master `0x0001`、`caps=espnow`、lat 342 ms）。
- `bash tools/hosttest/run_all.sh`：綠（唯一 1 個問題係 `ports/presets/STATUS.md` 過期，
  既有、與本次改動無關）。

**仍然存在（未改，等用家定）**
1. **FF 廣播 0 回覆**：`STATUS_GET`／`FILE_QUERY` 送 `0xFFFF` 一律冇答（§7.530 的 FF 政策），
   但工具預設仍是 `ADDR_BROADCAST` → 日常命令要自己加 `--addr 0x0001`，否則靜靜失敗。
2. **`status tasks` 回 `block_too_big`**（`hint: 0x1005`）→ 要改用 `0x1005`，文件仍寫 `status tasks`。

**台面（21:45）**：只有 master 一塊插 USB。`net.bus` = `usb0`＋`nctx`；
`net.links` = `ESPNOW`＋`usb0`，**冇 `uart` link** → UART 連線未可測：
要上 `modules/lab/onewire_ota_lab/config/hardware-uart-i80-48-mosfet-19200.json`
並且要有對端板（AO3400 單線）。Slave A／B 今次一併掃唔到（掃描只回 master）＝未上電／未連。

---

### 7.538 2026-12-01 23:0x（用家定案：環一律嚴格 FIFO，唔准跳幀——已改、已上 master、已量）

**背景（量出嚟嘅事實，改之前）**：`nc_px_ring_take()` 在單子幀走 **mailbox
（最新優先、其餘即刻還格）**，所以中間幀被**靜默跳過**，而 `drops` 仍然係 0（睇唔出）。
PIPESTATS 10 s 窗口，master（`fw fe0d5a3b`）：

| 計數 | 速率 |
|---|---|
| `eff_frames`（效果層產幀） | 300.3 /s |
| `puts`（入環） | 150.1 /s |
| `render.frames`（真正送燈） | 50.1 /s |
| `drops` | **0** |
| `full`（環滿重試） | 847 /s |
| `lat` | avg 6.1 ms、max 18.7 ms |

→ 每 3 幀只有 1 幀出到燈，2 幀被跳。用家定案：**緩衝滿了就等消費者消耗，
有空位才做下一幀；一格都唔可以跳。**

**改動**：[`firmware/components/sw/pixel/include/nc_pixel_core.h`](../../firmware/components/sw/pixel/include/nc_pixel_core.h)
`nc_px_ring_ordered()` 一律回 `true` → `nc_px_ring_take()` 永遠走
`nc_px_ring_next()`（逐格 FIFO）。後端（i80／spi／direct）唔使改，佢哋只經 `take()`。
代價：環 3 格 × 20 ms ⇒ 延遲有界地增加（實測 +13 ms）。

**驗證（master OTA 新映像 `fw 3ab43fa-dirty`／`app 5ab727fb`，30 s 窗口）**

| 計數 | 改前 | 改後 |
|---|---|---|
| `eff_frames` | 300.3 /s | **100.0 /s**（被背壓） |
| `puts` | 150.1 /s | **50.0 /s**（＝送燈率，一一對應） |
| `render.frames` | 50.1 /s | 50.00 /s |
| `drops` | 0 | **0** |
| `full`（環滿重試） | 847 /s | 949 /s（背壓） |
| `lat` | 6.1 ms | **19.37 ms**（max 19.94） |
| `frame_us` | 19,995 µs（50.01 fps） | 20,004 µs（49.99 fps） |
| `late`／`starved` | 0／231 | 0／1 |

→ **puts = render = 50/s**，冇任何幀被跳；生產者被環滿擋住（`full` 949/s 重試），
延遲由 6 ms 升到 19 ms（≈1 幀、有界）。host test 全綠（唯一 `presets/STATUS.md` 過期屬既有）。

**⚠️ 順手撞到嘅 P0 工具坑**：`tools/ota.py` 的 `--addr` 預設係 `ADDR_BROADCAST`，
但 §7.530 之後 **FF 廣播一律 DROP** → `BEGIN 失敗: no reply（等咗 23 s）`。
**現在 OTA 必須 `--addr 0x0001`（或目標節點 cid）**，否則靜靜失敗。
同類受害者：`nc4.py status`、`nc4_file.py`、`fps_trace.py`（預設 FF → 逾時）。
連帶：`nc4_identify.py` 只回 1 個節點時冇問題，但 `status tasks` 仲係 `block_too_big`。

**未做／待辦**
1. **Slave A／B 仍是舊映像（`a51ef0c3-dirty`／`app c5d86956`）** → 要同一個 FIFO 映像才可比；
   佢哋冇 USB，只能經 ESP-NOW 橋 OTA，而條橋丟包 36–56%（實測 131 次 ping：A 47 miss、B 73 miss）
   → 建議先修鏈路或逐塊插 USB。
2. 工具 FF 預設要改（`ota.py`／`nc4.py`／`nc4_file.py`／`fps_trace.py`）。
3. 板間幀格點相位未對齊（每塊板自己開機起算 20 ms 格線）→ 仍有最多一幀的視覺相位差。

**§7.538 追加（23:2x）：effect→paint 都改成嚴格 FIFO——`eff` 由 100/s 跌到 50.31/s**

改完環之後量到 `eff_frames` 仍然係 100/s（＝paint 的 2 倍）。查落係 **effect→paint
的雙 pool handoff** 仍然「攞最新」：

- `nc_pipe_effect_copy()` 回 `s_pub_frame`（永遠最新）
- paint 之後 `nc_pipe_effect_ack(seq)`；`s_ack` 係**單調遞增** → 一個大 seq 就令
  `wait_slot()` 對**兩格**都成立 → effect 即刻再寫兩格 → 舊那格永遠冇畫過（`drops` 仍 0）

**改動**
- [`nc_px_effect_task.c`](../../firmware/components/tasks/pixel_effect_task/nc_px_effect_task.c)：
  每個 slot 記 `plan_gen`／`t_pub_us`／`naprog`；新增
  `nc_pipe_effect_copy_next(out, after_seq)`（回 seq 最細且 > after_seq、且 plan 對得上的那一格）
- [`nc_px_paint_task.c`](../../firmware/components/tasks/pixel_paint_task/nc_px_paint_task.c)：
  `nc_pipe_effect_copy()` → `copy_next(&s_eff_frame, s_last_eff_seq)`
- 一樣**冇時間參與**：純 ack ＋緩衝。

**驗證（master OTA `app 52c60349`，20 s 窗口）**

| 計數 | 上一版（只有環 FIFO） | **現在（兩段都 FIFO）** |
|---|---|---|
| `eff_frames` | 100.6 /s | **50.31 /s** |
| `pair.n`（paint 消化） | 50.0 /s | 50.01 /s |
| `puts` | 50.0 /s | 50.01 /s |
| `render_frames`（送燈） | 50.1 /s | 50.06 /s |
| `drops` | 0 | **0** |
| `full`（環滿重試） | 949 /s | 998 /s |
| `lat` | 19.37 ms | **39.16 ms**（max 42.87） |
| `frame_us` | 20,004 µs（49.99 fps） | 20,002 µs（**50.00 fps**） |

→ **produce = consume = 入環 = 送燈 = 50/s**，冇任何一格被覆寫；代價係延遲由 19 ms
升到 39 ms（≈2 幀，有界，因為 effect pool 2 格＋環 3 格）。

---

### 7.539 2026-12-01 23:4x（sync 5 段效果修：彩虹唔再白燈、呼吸由 0 起 0 收、一段 1 秒）

**用家指出**：彩虹效果顯示白燈；RGB 段落過渡太硬。

**根因（`math_now` 的數學）**
`value = (sin_lin(phi4 + step_phase·g) · l_max) >> 12`，而 `sin_lin()` 回 **0..4095（+2048 偏置）**：

- 彩虹三個 channel 原本 **phi 全部 0** → R=G=B → **白/灰**
- 呼吸原本 phi=0 → 段落交界（g 回 0）時值 = **2048·l_max>>12 ≈ 半光** → 換段就係**半光硬跳**
- `maxF=150` 係舊假設「effect 自由跑 150 fps」；FIFO 之後 effect = 50/s → 一段變 **3 秒**

**改法（純資產，冇改 code）**
| 檔案 | 改動 |
|---|---|
| `data/pixel/effects/sync_effects.json` | 呼吸 `phi=3072`（0 起 0 收）；彩虹 R/G/B `phi=3072／341／1706`（相差 1365 = 120°）→ 真正色輪；`F=10`、`end_Time=50`（50 幀一圈） |
| `data/pixel/modes/sync_*.json`（5 個） | `maxF: 150 → 50`（50 fps ⇒ 1 秒一段，5 段循環 5 秒） |

彩虹模擬（50 幀一圈、l_max 384）：`g=0 (0,287,288)` → `g=16 (273,301,0)` → `g=25 (383,96,95)` → `g=41 (110,81,383)`，即色輪轉動，唔再三個一齊。
呼吸：`g=0 → 0`、`g=49 → 1`（由黑起、黑收）。

**上機**：6 個檔已 `nc4_file.py put` 上 master `/pixel/...`，`0xF06F RELOAD` → 回 `{"ok":1,"queued":"reload"}`。
log 證實：`auto_play：sync_breath_b → sync_rainbow（每 50 幀）`、換場間隔 ~1 s、`plan gen：3 條值流（60 值）`（彩虹）、`prebuild present=9 failed=0`。

**未做**：Slave A／B 未有同一個 FIFO 映像，亦未上這 6 個資產檔（要逐個 put 去 `/pixel/...`）。

---

### 7.540 2026-12-02 00:1x（踩過嘅大坑：espnow lab 映像一定要 `--tests`；三塊已統一 `0628f065`）

**症狀**：三塊板刷完新映像之後，`identify` 只回一塊、`net` 只剩 `usb0`＋`nctx`、
boot log 見 `nc4: [usb0] 轉寄 → ESPNOW 失敗：ESP_ERR_NOT_FOUND`。

**根因**：**ESP-NOW link 係 lab `test_action` 開機時建立／register**（`system.json` 只放同名
佔位 link）。我 build 時冇加 `--tests` → `NC_ENABLE_TESTS=OFF` → 冇 test_action →
**冇 ESPNOW link**，板變「聾」，連 ESP-NOW OTA／轉寄都做唔到。

**正確指令**（三個 lab 專案都一樣）：
```bash
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-SuperMini \
    --project ESP32-S3-SuperMini-16lane-espnow --tests
```
- 有 tests：映像 **1.4 MB**（0x166220）、`caps=espnow`、`identify` 正常
- 冇 tests：映像 1.3 MB（0x146b30）、**冇 ESPNOW**（要插 USB 救返）

**後果同代價**：三塊板都要插一次 USB 重刷（因為聾咗就冇得經無線救）。
**現況**：master／A／B 三塊全部 `app 0628f065`（測試映像）＋同一個 `registry.json`
（`auto_play=false`、開機 `sync_breath_r`），逐塊驗過 `mode=sync_breath_r`、`caps=espnow`。

**教訓**：`modules/lab/*` 嘅 ESP-NOW／wirediag／0xF027 全部靠 tests；改 lab 映像之前
先確認 `--tests`，否則「刷完就見唔到」。

---

### 7.541 2026-12-02 00:50 基線（輕載、5 段循環）——三機相位差 4.5–9 ms

**台面**：三塊板同時在線（master `0x0001`＋A `0x0011`＋B `0x0012`，全部 `app 0628f065`，
測試映像、嚴格 FIFO、同一份 registry 5 段循環）。

**相位量測（`skew.py --dry-run`，8 樣本 × 15 s）**

| 板 | 起播差 | 漂移 | 殘差 sd | n |
|---|---|---|---|---|
| A `0x0011` | +9.0 → +7.0 ms | −1.34 ms/min（−22.3 ppm） | 0.74 ms | 5/8 |
| B `0x0012` | +4.5 → +7.3 ms | −0.53 ms/min（−8.8 ppm） | 2.24 ms | 8/8 |

→ 板間差 **4.5–9 ms**，2 分鐘內冇跳變；A 有 3 次冇回覆（鏈路較弱）。

**單次廣播測試（`/schedule.json` 只 1 筆，`repeat:0`）**
開機 +5 s 一次 `MODE_SET id=23 delay=0`（FF）：
- master、B 都收到（B 錨點同 master 差 +5~8 ms，而且 B 比 master 早開機 530 s 仍然跟到）
- **A 冇收到**（錨點停在 430 s 前）→ A 的射頻鏈路就係「丟失步驟」的來源

log 證實：`MODE_SET：id=23 delay=0 ms（start=6037 ms）` ＋ `排程完成（1 cycle、共 1 筆、sent=1 drops=0）`。

**待做（已排程）**：03:00 輕載再量 → 切換壓力模式（16 lane × 600 px × 4 = 9,600 px）→ 06:00 壓力下再量並對比。


---

### 7.542 2026-12-02 03:10 輕載兩小時後的相位（漂移 9–16 ppm，距起播已 38–106 ms）

**台面**：三塊板由 00:50 起冇再重啟（`up_s` 一致 8,263 s），全部 `app 0628f065`、5 段循環、
開機時只有**一次** FF `MODE_SET`（`/schedule.json` 單筆、`sent=1`）。

**相位（`skew.py --dry-run`，40 樣本 × 15 s，10 分鐘）**

| 板 | 起播差 | 漂移 | 殘差 sd | 回覆 |
|---|---|---|---|---|
| A `0x0011` | **+37.9 → +39.8 ms** | +0.54 ms/min（**+9.0 ppm**） | 1.87 ms | 40/40 |
| B `0x0012` | **+99.3 → +105.8 ms** | +0.94 ms/min（**+15.6 ppm**） | 1.56 ms | 40/40 |

**同 00:50 基線（A +9 ms／B +4.5 ms）比較**：2 小時後變成 +38／+106 ms。
以 9–15.6 ppm 換算，2 小時 = +65／+112 ms —— **同量到嘅數一致**。
即係：**冇再同步嘅情況下，板間相位會以每小時約 30–55 ms 累積**（＝每分鐘 0.5–0.9 ms），
一個小時就等於 1 秒段落的 3–6%。所以「一次廣播之後就唔再理」係唔可行的，必須定期再同步。

**丟包（`ping.py`，50 ms 密集輪詢、98 次／板）**

| 板 | miss | RTT p50 | 最長斷線 |
|---|---|---|---|
| master | 0/98 | 8.2 ms | 0.84 s |
| A | **98/98** | — | — |
| B | 37/98（38%） | 9.7 ms | 2.14 s |

⚠️ A 在 15 秒間隔的量測是 **40/40 全中**，但 50 ms 密集輪詢就 **0/98** →
A 的鏈路「低速率可用、高速率崩潰」。所以量測一律用 `skew.py`（1 次/15 s），唔好密集 poll。

**下一步**：切換壓力模式（16 lane × 600 px × 4）；I80 用 `3,4,5,6,48,7,8,9,10,11,12,13,14,15,16,17`（**避開 IO1／IO2**）。

**03:20 壓力模式（16 lane × 600 px × 4 = 9,600 px）起唔到，已還原**

上傳 `/config/hardware.json`（I80 data = 3,4,5,6,48,7,8,9,10,11,12,13,14,15,16,17，**冇 IO1／IO2**）
同 `/config/driver.json`（16 lane × 600 px）→ 三塊 reboot 後：

- `0xF079`：**`px=0`、`ring_b=0`、`canvas_b=0`、`jobs=0`、`mode=""`、`lanes=[]`**
- log：`px_paint: MODE_SET：mode id=23 唔存在（先 0x3101 MODE_LIST_QUERY）`
- `0x3101 MODE_LIST_QUERY`：空
- `free_int` 只有 **53 KB**（PSRAM 1.8 MB 冇用）

→ 即係 **pixel 內容層完全冇起**（連 mode 表都係空），唔係「跑得慢」而係 init 直接失敗。
最可能係 16 lane × 600 px 嘅 I80 波形／DMA 緩衝要 internal RAM，53 KB 唔夠。

**已還原**三塊板原配置（533 B hardware／847 B driver，備份在 `/tmp/stress_backup_*`）：
reboot 後 master `px=1`、`lanes=1`、`frame_us=20008`、`mode=sync_breath_g` 正常循環。

**下一步（06:00 再試）**：由細到大搵「起得到」嘅上限（例如 16×300、8×600、1×9600），
搵到之後在該負載下量同步，並報告邊個配置開始失敗、失敗徵狀（px=0／mode 表空）。

---

### 7.543 2026-12-02 06:00–08:10 負載上限實測：2,400 px 滿速、4,800 px 起得到但 0 幀、9,600 px 起唔到

**負載階梯（master，每次上傳 `hardware.json`＋`driver.json` 再 reboot，讀 `0xF079`／`0xF071`）**

| 配置 | 總 px | `px` | `frame_us` | `free_int` | lanes | 結果 |
|---|---|---|---|---|---|---|
| 16×150 | 2,400 | 2400 | 20,012 | 7.4 KB | (16,2400) | ✅ **eff 50.7/s、puts 49.6/s、render 49.6/s、starved 0.5/s、lat 38 ms** |
| 16×300 | 4,800 | 4800 | 20,000 | 4.1 KB | (16,4800) | ⚠️ 起得到但 **eff/pair/puts/render 全部 0/s**、starved **50/s** |
| 8×600 | 4,800 | 4800 | 0 | 2.9 KB | [] | ❌ lane 綁唔到 |
| 1×9600 | 9,600 | 0 | 0 | 53 KB | [] | ❌ content layer 完全冇起 |
| 16×600 | 9,600 | 0 | 0 | 53 KB | [] | ❌ 同上（`0x3101` mode 表空） |

**判讀**
1. **9,600 px 呢個 build／板做唔到**：唔係慢，係 init 直接失敗（px=0、mode 表空）。
2. **4,800 px 係「假成功」**：plan 建得出、px 報 4800，但效果層／paint **一幀都冇出**（starved = 50/s，等於每個 20 ms 週期都冇新鮮格），畫面實際全黑。
3. **2,400 px 係真正可用上限**：50 fps 滿速、effect→pair→環→render 全部一一對應。
4. 同樣 4,800 px，**16×300 起得到、8×600 起唔到** → 限制似係每 lane 的波形／緩衝形狀，唔止總 px。

**同步量測在 16×300 下做唔到**：master 回 `id=0 el=0`（內容層冇運行），A／B 大量冇回覆，`skew.py` 得出 −322,982 ms 的垃圾數字 → 該負載本身唔成立，唔可以當同步數據。

**恢復過程踩到的坑（重要）**
16×300 令三塊板 internal RAM 只剩 ~4 KB，之後**任何 `put` 都 `err_write_fail`**；
而 `FILE .tmp／.bak` 殘留（bug #16）會令同一路徑永遠寫唔入。清掉四個殘留檔之後即刻寫得入。
即係**低 RAM 之下，`err_write_fail` 可能係殘留檔造成，唔一定係 RAM 唔夠**——先刪 `.tmp`／`.bak` 再試。

**已還原**：三塊板 `hardware.json` 533 B／`driver.json` 847 B（備份 `/tmp/stress_backup_*`），
reboot 後 master `px=1`、`free_int 52 KB`、`mode=sync_breath_r` 正常循環。

---

### 7.544 2026-12-02 10:5x **16×600 真正通了**：根因係 `i80.prd` 環留在 internal——`RING_PSRAM=y` 之後 9,600 px 得

**根因（§7.543 的「起唔到／0 幀」唔係速度問題，係記憶體政策問題）**

`i80.prd` 環 = `slots(3) × align64(64 + px×4)` = **12 B/px + 192 B**。呢個 build 冇開
`CONFIG_NETCORE_PIXEL_RING_PSRAM`，所以 `px_declare()`（`nc_render_task.c:988`）一律報
`NC_PLAN_INTERNAL`。而 S3 的 internal 預算（`status mem` → `plan.avail.int`）只有 **77,824 B**：
靜態 `.bss` 141,472 + `.data` 48,359 = 189,831 B 已先食咗，之後 7 條任務 stack 仲要 **27.5 KB**
（decode0 5,120、schedule/hw_gpio/push 3,072、encode/paint/effect 4,096）。

| 配置 | 總 px | 環 | 環佔 internal 預算 | 結果（實測） |
|---|---|---|---|---|
| 1×1 | 1 | 384 B | 0.5% | ✅ 7/7 loop、50 fps、`free_int` 39,871 |
| 16×150 | 2,400 | 28,992 B | 37% | ✅ 7/7 loop、50 fps、`free_int` 7,431 |
| 16×250 | 4,000 | 48,064 B | 62% | ⚠️ 6/7 loop（paint 起唔到）、**0 幀**、`free_int` 2,779 |
| 16×300 | 4,800 | 57,792 B | 74% | ❌ 3–5/7 loop、0 幀 |
| 16×600 | 9,600 | 115,392 B | **148%** | ❌ plan `ok:false`，render 從未啟動 |

**關鍵**：`xTaskCreate` 對 paint／effect／encode／push 逐條 NO_MEM → 環有得寫、但**冇人畫、冇人編碼**
→ `0xF079` 的 `render.started:1` 係騙人（push 迴圈死了），畫面全黑，同步量測收到 `id=0 el=0`。
呢個 bug 之前一直被誤判成「lane 波形／每 lane 形狀」問題（§7.543 判讀 4）——真正係環太大。

**之前「測試成功」的錯覺**：那些成功的同步數據全部係 **px=1**（§7.541／7.542 的 A +9→+7.3 ms、
B +4.5→+7.3 ms），同 16×150；9,600 px 只在 Show9600／Show2400 兩個 project 跑過，
而它們**本來就有** `CONFIG_NETCORE_PIXEL_RING_PSRAM=y`——所以「之前得、而家唔得」係 project 差異。

**修正（已固定，唔會再重新推一次）**

1. `ports/project/S3/ESP32-S3-SuperMini-16lane-espnow/sdkconfig.defaults`
   與 `ports/project/S3/ESP32-S3-SuperMini-16lane/sdkconfig.defaults` 都加
   `CONFIG_NETCORE_PIXEL_RING_PSRAM=y`（附推導註解）。
2. `tools/ncbuild/doctor.py` 新增 `pixel 環` 檢查（第 9b 項）：由 sdkconfig 算
   `slots × align64(64 + LEDS×LANES×4)`，S3 build 超過 32 KB 又冇開 RING_PSRAM → **FAIL**、
   24–32 KB → WARN。之後任何人撞到同一個坑，`make.py build`／`doctor` 會即刻講，
   唔需要再由 px 階梯重推。
3. 映像：`ede5006c-dirty`＋`--tests`，1,467,056 B（+528 B）。

**16×600 實測（master，COM15，`0xF079`／`status rt`／`status mem`）**

| 項目 | 值 |
|---|---|
| 環 | `i80.prd` `cls=psram` 115,392 B（`plan.ok:true`、`fail:0`） |
| 留在 internal 的 | 只有 `nc4.usb.rx` 4,128 B（`plan.bytes.int` 4,128） |
| 開機 | `tm: loop 啟動：7 個`、`boot[B11]` 後「內部 36,091 B｜PSRAM 1,243,592 B」 |
| lanes | `(be:i80, lanes:16, width:16, px:9600, ring:i80.prd)` |
| 幀 | `render_frames` 1,200→1,700（10.4 s/177 幀 = **17.1 fps**）、`fresh`＝frames、**`skipped 0`／`fail 0`／`drop 0`** |
| 時間 | `frame_us` 20,026、`enc_us` 12,015、`tx_us` 877 |
| 記憶體 | `free_int` 36,235、`free_ps` 814,196 |
| 幀率限制 | paint 每幀 32–46 ms（flat 57,600 B）＋ encode 12 ms → **17 fps 上限**，`starved` 係環未有新格（正常輪詢），唔係錯誤 |

即係：**pipeline 完全成立（畫→環→編碼→推→16 lane DMA），只係 9,600 px 之下 paint 追唔上 50 fps**。
`ncm` 的 `plugin_v2_lab 超支 20–36 ms（strike 1–3/3）` 係另一件事（WASM 插件在 9,600 px 的預算），要另開。

**同時修正一個長期誤解（重要，會再踩）**

裝置檔案路徑係 **store-relative**：`/config/hardware.json`、`/config/driver.json`、
`/cache/state.ncst`。寫成 `/data/config/...` 會 `err_write_fail`（而 `get` 回 0 B），
而 `delete` **無論有冇刪到都回 `OK`**——之前以為「已刪 state.ncst」其實係刪空氣。
本輪：`/cache/state.ncst`（135 B）先真係存在，刪掉＋上傳兩個 config 之後 16×600 才生效。
`claim`（`STATUS_SET file_mode=1`）在 `mode=app` 下會 `switch failed`，但**寫入唔需要 claim**，照 `put` 即可。

**重現指令（照抄就係已驗證的 16×600 基線；配置檔已入 repo：`modules/lab/sync_lab/config/`）**

```bash
# 建置（Windows 側一定要用 WSL：cmake 的 compiler probe 需要 named pipe，Windows sandbox 會卡死）
wsl.exe -e bash -lc 'cd /mnt/c/<repo> && IDF_PATH=/home/user/esp/esp-idf \
  python3 make.py build ESP32-S3-SuperMini --project ESP32-S3-SuperMini-16lane-espnow --tests --no-doctor'
# 燒錄＋上配置（Windows 側）
python tools/ota.py --port COM15 --addr 0x0001 artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane-espnow.bin
python tools/nc4_file.py --port COM15 --addr 0x0001 put modules/lab/sync_lab/config/hardware-i80-16x600.json /config/hardware.json
python tools/nc4_file.py --port COM15 --addr 0x0001 put modules/lab/sync_lab/config/driver-16x600.json      /config/driver.json
python tools/nc4_file.py --port COM15 --addr 0x0001 delete /cache/state.ncst
python artifacts/_invest/reboot_capture.py --port COM15 --addr 0x0001 --seconds 32
```

驗收門檻（唔好靠「有燈」）：`tm: loop 啟動：7 個`、`plan.bytes.int` 只剩幾 KB、
`0xF079` 的 `lanes=(16,16,9600)`、`render_frames` 持續升、`fail/drop/skipped` 全 0。
細節同「`starved` 一直升係正常」寫在 `modules/lab/sync_lab/README.md`。

**下一步**：同步量測（`modules/lab/sync_lab/skew.py`）要在**兩塊以上**都跑這顆映像＋16×600 才有意義；
A（`0x0011`）目前只答小幀（大幀冇回覆），要先用 1 sample/15 s 的節奏確認它是否同版本，
或者改用有線的 B 板。

### 7.545　`fs_format` 之後 16×600 起唔到：encode／render 任務唔啟動（環寫滿 3 格就停）

**症狀**（`ede5006c-dirty`、`0x0001`、抹碟後）：
`0xF079` 報 `px=9600`、`ring_b=115200`、`canvas_b=38400`，`status mem` 的
`plan.ok=true / fail=0`、`i80.prd` 115,392 B 落 PSRAM；但
`0xF071` 係 `fill=3, puts=3, drops=0`、`render_frames=0`、`enc_us=0`、`lanes=[]`。
即係：**paint 有做嘢（寫滿 3 格環），但 encode／render 從來冇啟動**，所以一條都出唔到。

開機日誌（只得 751 ms 之後那截，之前嘅被 USB 重新列舉食掉）明確講：

```
0 W (750) tm: [render] 未啟動（start_err=0, level=4 aff=0,1）
0 W (750) tm: [pixel_encode_task] 未啟動（start_err=0, level=4 aff=0,1）
0 W (751) tm: [pixel_paint_task] 未啟動（start_err=0, level=4 aff=0,1）
0 W (751) tm: [pixel_effect_task] 未啟動（start_err=0, level=4 aff=1,0）
0 I (751) tm: loop 啟動：2 個
```

`start_err=0` = 冇報錯，即係 `nc_task_start_all()` 根本冇叫過 `start_slot()`
（`slot_will_run()` 睇 `cfg_level>=0` 同 `cfg_aff != (0,0)`，兩個都過），
或者叫過但 `started` 冇置。**呢個要喺 code 度查，唔係調 config 調得到。**

**同時釐清咗三件一直搞錯嘅事**（都係實測）：

1. ~~**16×600 嘅 driver.json 係「一條線 9,600 px」，唔係 16 條線。**~~
   **⚠️ 這條係錯的，2026-12-02 已推翻，見 §7.546 A。** 正確係 **16 個 list item**
   （`bus.index` 0..15、`px=600`）；寫成一個 item `px=9600` 會令 DMA 槽變
   1,382,800 B × 3 槽 > 2 MB PSRAM → i80 裝唔起 → render `on_start` 回 ESP_FAIL。
   當時見到「`px=600`」是因為**改完冇真 reboot**（下一條就是這個陷阱）。
2. **`/config/driver.json` 一定要真 reboot 才生效，而且開機到有畫面要 30–45 秒。**
   用「開埠→等 3 秒→問」會問到上一個 config 的答案（我先前就是這樣誤判 px=0／px=600）。
   `tm` 那行「未啟動」其實是開機中途，`nc_task_start_all()` 之後才會真的起。
3. **「冇回覆」不等於板壞。** Windows 開 COM 埠會把 DTR/RTS 一齊拉高，這塊板 RTS→EN，
   開埠一刻會重設；`tools/nc4_file.py` 原本等 0.6 s 就送指令，正好掉進重設窗口。
   已改成 `SETTLE_S = 2.5`（`tools/nc4_file.py`）。另外抹碟後 cID 會變回 MAC 尾四位
   （`0x5960`），要用新地址問，否則一樣「冇回覆」。

**下一步**：`render`／`pixel_encode_task` 唔啟動要由 code 查（`nc_task.c` 的
`nc_task_start_all` / `start_slot` 對 `stage_px` 依賴 config 的次序），
或者干脆用 `CONFIG_NETCORE_PIXEL_LEDS=9600` 重建一次做對照 —— 若對照組行得通，
就證明係「driver 安裝時用 build-time px、ring 用 runtime px」這個次序問題。

### 7.546　16×600 的真正根因（§7.545 第 1 點係錯的）＋ paint 24.8 ms → 5.3 ms ＋ cache 食光 FAT

#### A. 根因：`driver.json` 要 **16 個 list item**，唔係「一條 9,600 px」

`apply_led_ws2812()`（`nc_cfg_load.c:1607`）的 schema 係「**一個 list item = 一條實體 data line**」：
`l->lanes = item 數`、`l->line_px[i] = 該 item 的 px`、`l->px = max(line_px)`。
render 側：`stage_px()` 在 i80 ＋ `n_line>0` 時用 **Σ line_px** 當環的 px（9,600），
`setup_backends()` 用 **max(line_px)** 當 codec／DMA 一格的 px（600）。

寫成一個 item、`px=9600` 時：`lanes=1`、`line_px[0]=9600` →
DMA 槽 = 9600 × 24 bit × 3 cell × 2 B = **1,382,800 B**，3 槽 4.1 MB > 2 MB PSRAM：

```
I (704) i80_out: 預算：px=9600 lanes=1 bus=16-bit → DMA 槽 1382800 B × 0（internal）
E (800) drv_i80: DMA 槽 1（1382800 B）配置失敗
E (800) i80_out: I80 driver 安裝失敗
E (801) px_out: i80 後端建立失敗（腳位被佔用或沒開）→ 這道 lane 停用
E (801) tm: [render] on_start 失敗 ESP_FAIL
```

症狀因此係「`px=9600` 查得到、環 115,392 B 也配得到，但 `render_frames=0`、`lanes=[]`、
`tm: [render] 未啟動（start_err=-1）`」——`-1` 就是這條路徑，唔係 `start_all` 冇行。

改回 16 × 600（`modules/lab/sync_lab/config/driver-16x600.json`）之後：

```
I (2069) drv_i80: I80 直驅就緒：16 lane、16-bit、pclk 2500000 Hz、一筆 86800 B（17360 µs）、3 槽
I (2088) px_out: 輸出層就緒：1 道 lane（frame_interval_ms=20）；lane0 = i80（環 i80.prd）
```

（同時修了這條 log 的公式：以前除少 `bus_width/8`，16-bit bus 會報兩倍 34,720 µs。）

#### B. paint：`pair` 24,849 → 5,348 µs（`clear` 5,113 → 7 µs）

1. **環格重用唔使再 memset。** 以前 `needs_clear()` 見 write=r/g/b/w 就清，
   但單通道 write 其實只寫一個 byte（其餘 3 個靠 memset 蓋）。現在 R/G/B/W 四個 case
   都明確把其餘通道寫 0（`nc_px_layout.c` 兩條路徑），`needs_clear()` 只保留
   「flat 表覆蓋唔晒」一種情況。9,600 px 一格的 memset 實測 **5,113 µs**（PSRAM 7.5 MB/s）。
2. **apply 唔再冷讀 57,600 B 的 flat 表。** flat 表 6 B/px，9,600 px ＝ 57,600 B 在 PSRAM，
   每幀冷讀比「寫 38,400 B 環格」本身還貴。現在 `nruns ≤ 64` 直接走 run 迴圈
   （呼吸／純色／彩虹的 layout 都只 1–3 個 run）。實測 apply 19,703 → 5,319 µs。
3. **自檢**：`0xF07F` 多了 `path_diff`（flat 路徑 vs run 路徑逐 byte 比較，由 0xAA 底開始）。

#### C. cache 把 data 分區食光 → 所有寫入都 `err_write_fail`

```
I (6804) px_paint: 開機預建組合表：候選 9／上限 9、已有 5、新建 1、太大 0、失敗 3
        （5927 ms、cache 預算 0 KB、現在 9 檔／715484 B、累計刪 0）
```

`f_getfree` 報 `free = 0`（896 KB 分區）→ `nc4_file put` 一律 `err_write_fail`，
連 `/config/tasks.json` 都寫唔入。原因兩個：

- `CONFIG_NETCORE_PIXEL_LAYOUT_CACHE_FILE_KB=0`（不限）＋ `..._CACHE_KB=0`（不限）。
  「真正上限係 FAT free」在**逐像素 layout** 面前係災難：`sync_rainbow` 3 個 entry
  寫 9,600 px 變成 **28,800 runs**（16 B/run）＝ 一張 cache 就 460 KB。
- 一次 cache 寫入實測 **363,024 µs**（363 ms，80 B 的檔都一樣：FAT＋WL 要抹 4 KB sector，
  抹寫期間 cache 停用），而它卡在 paint loop → **每次換場掉 ~18 幀**。

修法（`nc_px_paint_task.c`）：

- 單張上限：Kconfig 0 → **預設 32 KB**（大表唔存，重建 40 ms 級，比寫檔 363 ms 便宜）。
- 總預算：Kconfig 0 → **動態** ＝ `FAT 剩餘 ＋ 現有 cache − 96 KB 保留量`，
  唔夠就按 mtime 刪最舊。
- **runtime 預建唔寫 cache**（只有開機的 `cache_prebuild_missing()` 寫）。
- `prebuild` 的 `failed` 拆成 `f_map / f_build / f_save` 並逐個 mode 記 log。

#### D. 現在量到（16×600、真內容 `/pixel`、`frame_interval_ms=20`）

| 項目 | 值 |
|---|---|
| `pair`（paint） | 5,348 µs（clear 7 ＋ apply 5,319） |
| `encode` | 11,066 µs（讀環 38.4 KB、寫 DMA 槽 86.8 KB） |
| `tx` | 864 µs |
| DMA 線路時間 | 17,360 µs（600 px × 24 bit × 1.2 µs） |
| tick | 20,000 µs（50 Hz） |
| 實際 | **43.5–44.3 fps**（呼吸類）、**~37 fps**（`sync_rainbow`，28,800 runs） |
| 記憶體 | ring 115,392｜canvas 38,400｜flat 57,600（rainbow 172,800）｜free_ps 1.57 MB |

**量測協定**：`starved` 由開機起累積，而開機預建有 5.9 s 冇幀 → 直接讀會誤判。
用 `artifacts/_invest/multi_probe.py --reset-wait 25`（先 `0xF081:01`＋`0xF075` reset，再量 25 s）。

#### E. 未做（下一步）

1. **逐像素 run 壓縮**：rainbow 28,800 runs ↔ 1 個 stride run。要動 layout builder／
   apply／cache 格式三處，係下一個結構性工作。
2. **50 fps 要 encode ≤ 10 ms**：DMA 17.36 ms ＋ tick 20 ms 只剩 2.6 ms 餘裕，
   呼吸類已經 44 fps；要穩定 50 就必須減 encode 的 PSRAM 流量（環改 3 B/px 或
   直接 encode 入環）。
3. 開機預建 5.9 s（`built 1 / failed 3` 的逐個原因已加 log，下次開機可以對）。

### 7.547　2026-12-02 14:4x（16×600 第二輪）成本 = **cache line 數**，唔係 byte 數；starve 拆三個原因 → 生產者才是瓶頸

#### A. `0xF083` WRITEBENCH：同一個槽，寫 1/3 同寫全部一樣貴

Image `918e5134…`（20 ms tick、`sync_rainbow`）。`bench_once` 5 次取最小：

| 目標 | 大小 | 測項 | 時間 | 換算 |
|---|---|---|---|---|
| DMA 槽（PSRAM） | 86,800 B | `memset`（全寫） | 6,957 µs | 12.5 MB/s |
| 同上 | 86,800 B | `b8` / `u16` / `u32` | 5,994 µs | 14.5 MB/s |
| 同上 | 86,800 B | `mask`（每 3 個 word 寫 1 個 ＝ 28,800 B） | **5,994 µs** | 同上面一樣 |
| canvas（PSRAM） | 38,400 B | `memset` | 1,963 µs | 19.6 MB/s |
| canvas（PSRAM） | 38,400 B | `read16` | 1,004 µs | 38 MB/s |

**寫 28,800 B 同寫 86,800 B 一樣時間** → 成本唔係 byte 數，係「摸到幾多條 32 B cache line」：
槽 86,800 B ＝ 2,712 條線 → **2.2 µs／線**（fill ＋ writeback 各一次 PSRAM 交易）；
canvas 讀 1,200 條線 → 0.85 µs／線。所以「只寫 mask word」這個優化（`seg_mask`）
**省唔到時間**，只省 data cache 壓力；真要快，就係要少摸線（＝槽搬去 internal RAM）。

#### B. starve 拆成三個原因（`0xF071` 的 `s_nonew`／`s_noslot`／`s_qfull`）

`0xF075` 之後量 25 s（image `2cceeb53`、`frame_interval_ms=16`、`sync_rainbow`）：

```
render: frames 3726  fresh 3727  starved 909  late 0
        s_nonew 909   s_noslot 0   s_qfull 0        ← 全部係「環裏冇新格」
pair:   n 1260  avg 7717 µs  max 22285        ← 25 s ÷ 1260 ＝ 50.4 幀／s
```

`s_noslot = 0` 代表**三個 DMA 槽從來冇同時在飛**——render 永遠在等 paint 出幀。
所以「DMA 追唔上」係錯覺；真正限制 fps 的是**生產者（paint）＋ encode 兩邊搶同一條 PSRAM**。

#### C. 成本對帳：一幀 ≈ 7,500 條 cache line ≈ 16.5 ms

| 每幀流量 | 線數 | 2.2 µs／線 |
|---|---|---|
| DMA 槽寫（encode） | 2,712 | 6.0 ms |
| 環寫（paint） | 1,200（fill＋writeback） | 2.6 ms |
| 環讀（encode） | 1,200 | 1.0–2.6 ms |
| flat 表讀（rainbow，172,800 B） | 5,400 | **4.5 ms** |
| **合計** | **≈ 10,500** | **≈ 20 ms** |

實測：`pair` 7,717 µs（`apply` 7,673 ＋ `clear` 9 ＋ `white` 0 ＋ `commit` 33）、
`enc_us` 12,237、`tx` 931、`frame_us` 14,143。兩條核並行做，但**搶同一條 PSRAM bus**，
所以加起來就是 20 ms 的 frame → 50 fps。WS2812 線路時間 17.36 ms 反而**唔係**瓶頸
（理論上限 57.6 fps）。

16 ms tick 的穩定度：`n` 1,564／25 s（62.6 Hz）、`avg` 16,011、`sd` 7,675、
`bad` 536（34% 的 tick 偏離目標 >20%）、`catchup` 85、`overrun` 3。
即係「tick 開得比 pipeline 快」，53% 的 tick 冇新幀可交（＝`s_nonew` 的來源）。

#### D. 分段 DMA 槽（`chunk_px`）scaffold：寫好了，但預設關閉

`nc_px_codec_pack_bus_seg_mask_range()`（只編 `[px0, px0+px_cnt)`）＋
backend 的 `chunk_px / nchunk / busy[] / nbytes[]`（`nc_i80_drv_submit_cmd(slot,-1,nbytes)`）
已經入庫；`hardware` 側 `chunk_px = 0` ＝ 整幀一筆（與舊行為等價，已用同一顆映像驗過幀數）。

**但唔可以就咁開**：`nc_render_encode_tick()` 每個 tick 只對每條 lane 做一次
`lane_encode()`，而 3 個槽 × 60 px 一塊只夠覆蓋一幀的 3/10（16×600 要 10 塊）→
DMA 會在半幀中間斷流（WS2812 latch 會令燈條閃）。要開就得先將 render loop 由
「tick 驅動」改成「DMA 完成驅動的 chunk pump」（每個 slot_done 即刻編下一塊），
呢個係下一個結構性工作，風險（半幀斷流＝看得見的閃）比現在 50 fps 的收益大。

#### E. 下一步（按實測成本排序）

1. **`sync_rainbow` 的 28,800 runs → 1 個 stride run**（最划算，≈ 5 ms）：
   一個 `write=RGB, count=9600, src=phase` 的 run 就等於「逐像素 RGB 位移」，
   `apply_runs()` 已經有 c0/c1/c2 計數器做得到。改好之後 flat 表唔再需要
   （172,800 B 冷讀消失），`apply` 7,673 → 2.6–3 ms。
2. **DMA 槽搬 internal**（≈ 6 ms）：需要 D 的 pump。
3. 環 3 B/px（≈ 0.7 ms）＋ 環讀寫同核（cache 重用）。

#### F. 2026-12-02 14:4x–14:5x 追加：tick 才是 44 fps 的原因，唔係 affinitiy

同一顆映像 `d9ae9a7d`（有 starve 三分＋chunk scaffold，`chunk_px=0` 停用），
`sync_rainbow`、`probe_delta.py` 量 25 s 增量：

| 配置 | tick | 幀率 | paint | encode | starve |
|---|---|---|---|---|---|
| `tasks` 舊版（paint 限 core0） | 16 ms | **50.3–50.6 fps** | 7.6 ms | 12.5–13.6 ms | `nonew` 298–305／25 s、`noslot 0` |
| repo 基線（paint `[0,1]`＝core1） | 16 ms | **50.9 fps** | 7.7 ms | 15.5 ms | `nonew` 592／25 s、`noslot 0` |
| 舊記錄（20 ms tick） | 20 ms | 43.5–44.3 fps | 5.3 ms | 11.1–12.0 ms | — |

結論：**之前 44 fps 主要是 20 ms tick 的量化**（50 tick/s 上限，工作超時就掉一格），
唔係 affinity。16 ms tick 下兩種 affinity 一樣（差 1%，在雜訊內）；`noslot` 全程 0，
所以「DMA 槽／三緩衝」從來不是瓶頸。50.9 vs 57.6（wire 上限）的 12% 差，
就是 encode 12–15 ms 與 DMA 爭 PSRAM 的部分 → 仍然回到 §7.547 A 的 cache line 成本。

**副作用（要記住）**：只改 `/config/system.json` 的 `frame_interval_ms` **唔會生效**——
state blob（`.bin`）在 `src_hash` 對得上時係權威，要連其他 config 一齊上傳（hash 變）才會用 JSON。
實測：上傳 13 ms 之後仍然 50.3 fps（舊 tick 照跑），要再上傳 `tasks.json` ＋ `system.json` 才換到。

### 7.548　2026-12-02 17:5x（追查「paint 由 5.3 ms 變 18.6 ms」：撤回的代價 + 兩個量法陷阱）

**真機（`app=bce658e5`、`sync_breath_b`、`fm=16`、16×600）**

| 欄位 | 值 |
|---|---|
| `pair.avg_us` | **18,644** |
| `clear.avg_us` | **4,607** |
| `apply.avg_us` | **14,012**（內含 clear → 真 apply ≈ 9.4 ms） |
| `enc_us` | 10,707–13,195 |
| `starved` | 49,775／116,366（43%，全部 `s_nonew`） |

**根因**：今天撤回「單通道 write 順手寫齊 4 個通道、唔清格」的優化（因為 `sync_rainbow` 三個
entry 疊同一 px，清零會令彩色塌成單色）。撤回後 `needs_clear()` 對 r/g/b/w 一律 true →
每幀多一次 38,400 B memset（4.6 ms），而單通道寫法由「整 32-bit word 順寫」變「隔 4 byte 寫
1 byte」→ 每條 32 B cache line 要 fill + writeback，apply 由 5,319 → 9.4 ms。
`0xF083` 佐證：DMA 槽 memset 86,800 B = 10,235 µs（8.5 MB/s）vs canvas 38,400 B = 1,965 µs，
成本係 cache line 數唔係 byte 數（同 §7.547 A 一致）。

**兩個量法陷阱**：① `pair = clear + apply + white + commit`（`nc_px_pipe_stats.c:77`）；
② `apply` 的 `a0` 取在 `ring_begin_ex()` 之前，包住 memset → `apply` 14.0 其實 = 4.6 + 9.4。

**正解（未改 code）**：清格改成「每個環格在 layout 改變之後清一次」（唔係每幀）；
無重疊 layout（每個 px 只有一個 run 覆蓋，build 時以 owner count 判定）可以寫整 32-bit word，
有重疊（rainbow）保持只寫自己 byte＋compose。預期 breath `pair` 18.6 → **5.3 ms**、
rainbow 12.3 → 7.7 ms。完整拆帳、改動位置同回家重試步驟：
[pixel-paint-cost-2026-12-02.md](../03_notes/pixel-paint-cost-2026-12-02.md)。

**順手要查**：`0xF07F` 的 `path_diff` 回 0xFFFFFFFF（自檢前置條件失敗），而佢本來就係用嚟防
「兩條 apply 路徑寫出唔同結果」的同類 bug。

---

### 7.549 2026-12-02 20:1x paint 回歸修好：18,540 → **6,692 µs**（`clear` 4,531 → 71）

**兩個真 bug（唔止「撤回優化」咁簡單）**

1. **cache 載入路徑冇計 `excl`**：`nc_px_layout_build()` 加咗 owner count，但開機多數由
   `/cache/*.ncc` 直接 load（`nc_px_layout_load()`），**唔會經 build** → `excl` 永遠 false →
   `needs_clear()` 照樣 true、單通道照樣只寫 1 byte。呢個係我第一次改完仍然見 clear 938 µs 的原因。
   修法：抽出 `layout_compute_excl()`，build 同 load 兩條路都叫。
2. **4 個 byte store vs 1 個 32-bit store**：excl 之下單通道寫齊 4 個通道，用 4 次 byte store
   仍然要 4 次 store-buffer 操作；改一次 `*(uint32_t *)o = val << (8*ch)` 之後
   apply 7,019 → **6,586 µs**、pair 7,265 → **6,692**。

**另外修好兩個量法陷阱**（§7.548 提過）：`a0` 移到 memset 之後（`apply` 唔再包住清格）；
清格改成 **per-slot × plan_gen 一次**（`s_cleared_gen[]` + 新 API `nc_px_ring_slot_of()`）。

**實測（16×600、`sync_breath_b`／`sync_rainbow`、tick 16 ms）**

| 項目 | 修前（`bce658e5`） | 修後 |
|---|---|---|
| `pair.avg_us` | **18,540**（clear 4,531 ＋ apply 13,985） | **6,692**（clear **71** ＋ apply 6,586） |
| rainbow `pair` | 12,300 | **6,785** |
| `render` 幀率 | 43.9 /s | **48.9–50.8 /s** |
| `frame_us` | 15,995 | 16,019（tick 16 ms） |

**仍未到 5.3 ms 的原因**：`0xF07F` 的單獨 bench（cache 熱）係 4,028 µs，live apply 6,586——
差額係 paint 同 encode 搶同一條 PSRAM（§7.547 C 的結論未變）。下一步仍然係
「encode 少摸 cache line」或「DMA 槽搬 internal」。

**順手記低（會再踩）**：16×600 全速之下 `ota.py` 的 BEGIN 會撞 TASK_WDT（`rst=6`）→
`BEGIN 失敗: no reply`。**先降載去 1×1（`/tmp/stress_backup_*`）→ reboot → 再 OTA**，之後才上 16×600。

---

### 7.550 2026-12-02 23:0x 彩虹 20.3 → 2.83 ms（單 entry RGB）＋effect 由 8 條收成 3 條＋cache 上限取消

**用家指正**：「RGB 其實係同一個波」＋「RGBW 四通道一次寫完係快路徑」＋「32 KB 上限冇必要」。

**A. 彩虹：3 個 entry（慢）→ 1 個 entry、`write:"rgb"`（快）**

舊版 `sync_rainbow` map 三條 entry（r/g/b 各一條 effect），apply 要掃同一組 9,600 px **三次**、
每次只寫 1 byte，仲要每幀讀 172.8 KB flat 表：

| | 舊（3 entry） | 新（1 entry RGB） |
|---|---|---|
| runs | 28,800 | **1** |
| flat 表 | 172.8 KB（每幀讀） | **0** |
| 每 px 寫入 | 3 × 1 byte | **1 × 4 byte** |
| `apply` | **20.30 ms** | **2.83 ms** |
| 值流 | 3 條獨立 | 1 條 60 值（`spacing=17` → 每值 122° → 一個 px 三通道唔同相位） |

**B. effect 由 8 條 → 3 條**：三條 breath effect 的 program 完全一樣，改成
`sync_breath` 一條，三個 mode 只改 `map[].write`（r/g/b）。剩下
`sync_breath`／`sync_dark`／`sync_rainbow_rgb`。

**C. 刪 4 個孤兒 mode**（`rainbow.json`／`rgb_breath.json`／`sync_breath.json`／`white_breath.json`）：
它們引用已刪除的 effect，亦是 `prebuild` 的 `too_big 2 / failed 1` 來源。清完之後
`prebuild = {present:5, built:0, too_big:0, failed:0}`。

**D. cache 每檔上限 32 KB → 8 MB（實務不限）**：用家定案「寧願食 FAT，也不要每次重建 40–267 ms」，
剩下唯一的護欄是動態總預算（FAT 剩 − 96 KB 保留）。FAT 現時仍剩 688 KB（80%）。

**E. flatify 改按需**（`runs > 64` 才建）：build／cache load／runtime 預建三處都改。
預建由 38 ms → **18.5 ms（miss）／3.5–7.7 ms（cache hit）**，`flat=0 B`。

**F. 預建限流（環要有空位才做）**：實測 **bad% 冇變**（4.0%）→ 證明 4% 不是預建造成。
`content_swap_next()` 本身只 0.12–0.22 ms；換場後 paint 要等 effect 發佈**新 plan 的第一幀**
（最長一個 effect 週期 ≈ 20 ms）→ render 遲一幀（30 ms）→ `nc_render_clock` 用 slack 追返（8 ms）。
**用家接受 10 ms 波動**，所以不再為此重構。

**量測（16×600、tick 20 ms、5 段循環）**：`avg 20.00 ms`、`pair 2.87 ms`、
`apply 2.83 ms`、`bad 2.9–4.0%`、50.00 fps、FAT 剩 688 KB。

### 7.551 2026-12-03 RMT 驅動落地（`drv_rmt`）＋ `drv_spi_led` 改名 `drv_spi`

**用家指正**：`drv_spi_led` 個名把「應用」寫進 driver；i80 係通用周邊，由應用決定
點用 —— SPI 同新 RMT 都要同一個形狀（driver 只知道硬體）。

**A. 改名（唔改行為）**：`driver/drv_spi_led` → `driver/drv_spi`、
`nc_spi_led_drv_*` → `nc_spi_drv_*`；新增可選 `pin_cs`／`mode`（SPI mode 0..3，
由 hardware 的 polarity／phase 推），`uninstall` 會 `spi_bus_remove_device()`
（舊版唔拆，第二次 install 會撞「bus 已初始化」）。

**B. 新 `driver/drv_rmt`（通用 RMT TX）**：IDF v6.1.1 冇 `rmt_config_t`／
`rmt_item32_t`；用 `rmt_new_tx_channel()`＋`rmt_new_bytes_encoder()`／
`rmt_new_copy_encoder()`＋`rmt_transmit()`，完成係 `on_trans_done` 回呼
（`rmt_transmit` 明文要求 payload 在 internal RAM）。對外：`set_bits(bit0,bit1,msb)`、
`submit_bytes()`／`submit_symbols()`、`slot_done()`；driver 唔知 WS2812／IR／DShot。

**C. 新 `nc_pixel_backend_rmt.c`（RMT→WS2812 應用層）**：只吃歸零碼格式
（WS2801／APA102 有時脈線，一定走 SPI）、timing（`clk_hz`／`bit_cells`／
`t0h`／`t1h`）→ 40 MHz tick（0.4／0.8 µs ＝ 16／32 tick、bit 48 tick）、每幀出
GRB／GRBW bytes、reset ≥ 80 µs。**reset 唔寫入波形**：送完保持 eot_level=0，
節拍 20 ms ≫ 50 µs；後端拒絕「上一幀未送完就排隊」（`busy_drop`）同
「距上一幀送完 < reset」（`gap_drop`）—— 排隊會令兩幀之間冇 low gap。

**D. `hardware.json` 的 `RMT.list[]` 型別化**：`{gpio, mode:tx/rx, dma}`；
`ncportgen` 生成 `.n_rmt`／`.rmt`、`nc_cfg_load.c` 的 `apply_rmt()`、state 的
`rmt0.*` override 一齊接上。wiring：SuperMini GPIO48（板載 1 顆）；Matrix／Zero 的
wiring 當時也加過，但 §7.552 已還原（要用再加，硬件事實一樣）。

**E. 成本**：`CONFIG_NETCORE_PIXEL_RMT=y` 對 Matrix image **+21,008 B**
（851,968 vs 830,960；esp_driver_rmt 本身）。600 px 一幀 ≈ 17.3 ms（50 fps 只剩
2.7 ms 餘裕）、9,600 px 288 ms → RMT 係小鏈直路，大畫面仍然 I80。
（§7.552 之後：RMT 由 **project** sdkconfig 開，board 預設唔開。）

**上板（S3-SuperMini、COM29、USJ）**：image `3f9d50d9-dirty`（app `00c23daf`）、
idf v6.1.1、驗收 project `ESP32-S3-SuperMini-RMT`（1 px、板載 GPIO48）。
- boot：`drv_rmt: RMT 就緒：pin 48、res 40000000 Hz、DMA、mem 1024 symbols、一槽 3 B、3 槽`
- `px_rmt: RMT adapter 就緒：ws2812、1 顆、一幀 3 B、0.03 ms、DMA、reset ≥ 80 µs、3 槽`
- `0x1005`：render／pixel_encode_task／pixel_paint_task／pixel_effect_task 全部
  `started=1`、loop running；環 `rmt.prd` 3 × 128 B；paint log 見到
  `layout：px=1 … 環 rmt.prd`。
- **LED 實際呼吸／每 10 秒切色（用家確認）** → bit 時序＋GRB 次序正確。
- ⚠ 未量：`0xF061` 的 `submitted`／`done`／`fail`（release 映像冇測試命令，
  要 `--tests`）；64／300／600 px 未上板（1 px 只驗波形與資料路徑）。
- 測完已推回原 image（`app=cee01446`、`fw=0.1.2`）＋還原 `/data/config`。

**順手修（pre-existing）**：`nc_i80_drv.c`（esp_lcd 版）缺
`nc_i80_drv_underrun()`，任何 `CONFIG_NETCORE_PIXEL_I80=y`＋`DIRECT=n` 的 project
一 link 就 `undefined reference`（新 project 撞到）；補回傳 0 的定義。

**操作備註**：2026-12-01 起廣播（FF）查詢預設 **DROP**，所以新版 firmware 要用
`tools/nc4.py --addr <cid>`（`ota.py` 同理）；今次 cid=0x3868。

**驗證**：host 31/31（cfgstruct 加 RMT 型別／壞 mode；portgen 加 rmt backend、
`apply_rmt`、bus 引用檢查）；Matrix／P4／SuperMini-RMT 建置 0 warnings；
`board.py check` 0 errors。

> **後續（2026-12-03）**：用家指正設定形狀，下面 §7.552 把 RMT 改回 `LED_WS2812`
> 定案並還原 board 層改動。本節的「上板」數字係 legacy `LED` 段版本（nc_led_cfg_t 一樣）。

### 7.552 2026-12-03 RMT 設定改回定案形狀（`LED_WS2812`）＋還原我改錯的設定層

**用家指正**：我在 SuperMini board driver.json 的 LED 段寫
`backend:"rmt"`／`bus:{type:"rmt",index:0}`（但 `enable:0`）、改咗三塊板的 wiring、
把 RMT 開在 board sdkconfig、又手寫 project driver.json —— 同定案唔一致：
**腳位在 hardware、driver 只引用 bus、新 project 用 `LED_WS2812` 系列**。

**A. 還原（`f75c031`）**：SuperMini／Matrix／Zero 的 wiring、SuperMini `driver.json`、
board `sdkconfig.defaults`、project `driver.json` 全部回到 `4838819` 狀態；
`git diff 4838819 -- ports` = 空（設定層同開工前 100% 一樣）。

**B. 改回定案形狀**：`LED_WS2812.list[].bus.type` 支援 **`rmt`**
（一條 channel 一條線、`list` 只可以 1 項；`i80` 行為不變）：
- runtime：`apply_led_ws2812()`（`nc_cfg_load.c`）；
- build-time：`_gen_led_ws2812()`（`ncportgen.py`）＋ `board.py` 的同一組驗證；
- 文件：[`driver-config.md`](../02_guides/driver-config.md) §1.5／C2 已改成定案形狀。

**C. 驗收 project** `ESP32-S3-SuperMini-RMT`（重新建立，唔再改 board）：
- `data/config/driver.json` = `LED_WS2812 { enable:1, list:[{bus:{type:"rmt",index:0},
  px:1, order:"GRB", d_stay:0}] }`（devices 預置，runtime seed）；
- `sdkconfig.defaults` 開 `CONFIG_NETCORE_PIXEL=y`／`_CONTENT=y`／`_RMT=y`／`_RMT_DMA=y`
  （後端由 **project** 開，唔再寫入 board）；
- `wiring.json` 只加 SuperMini 的 `RMT.list[0]`（GPIO48、tx、dma）——硬件事實。

**D. 等價性**：產出的 `nc_led_cfg_t` 同上次上板一樣（`backend=RMT`、`bus=0`、`px=1`、
`fmt=ws2812`、`n_line=0`）；image 834.0 KB（`0xd0810`）。
⚠ **未重新上板**：§7.551 的 LED 呼吸／變色係 legacy `LED` 段版本；今次只改 config 的
表達方式（parse 路徑由 `apply_dev_led` 變 `apply_led_ws2812`），有需要可以再 OTA 一次
確認（大約 2–4 分鐘＋還原）。

### 7.553 2026-12-03 RMT 的 DMA 改由應用自動決定（wiring 唔再寫 `dma`）

**用家**：GDMA 係共用池、使用時會不斷交換，唔應該喺 wiring 寫死；應用要幾多就自己攞。
（前題見 §7.552 之後的討論：I80 同 RMT 共用 S3 的 5 對 AHB GDMA，週邊通道就獨立。）

**A. 改法**：`nc_rmt_drv_cfg_t.with_dma(bool)` → `dma(int8_t)`：
`-1` 自動（預設）／`0` 強制 no-DMA／`1` 強制 DMA。

- 自動規則：`frame symbols = slot_bytes × 8`（bytes encoder 每 byte 最多 8 個 symbol）。
  ≤ 48（通道自己的 48-word RAM）→ **no-DMA**（唔佔 GDMA；1 px WS2812 = 24 symbols）；
  更大 → 向 GDMA 攞；攞唔到（池用爆／晶片唔支援）→ **明示降級** W＋no-DMA 照跑。
- wiring 範例：`{ "gpio": 48, "mode": "tx" }`（`dma` 只留 escape hatch）；
  `nc_cfg_types.dma` 改 `int8_t`、`apply_rmt` 預設 `-1`（只有明寫才 override）；
  `ncportgen` 生成 `.dma = -1`；移除 `CONFIG_NETCORE_PIXEL_RMT_DMA`。

**B. 踩到（已修）**：非 DMA 模式 IDF 用 `mem_block_symbols / 48` 做 `mem_block_num`；
Kconfig `_RMT_MEM_SYMBOLS` 預設 1024 → 22 個 block（硬件只有 4）→
`rmt_new_tx_channel` 回 `ESP_ERR_NOT_FOUND`（`drv_rmt: … dma=0` 但起唔到）。
修法：非 DMA 固定一個 block（48 symbols）。

**C. 上板**（COM29、1 px、GPIO48）：image `8d44d4e4-dirty`（app `09b9f74e`）：
- `drv_rmt: RMT 就緒：pin 48、res 40000000 Hz、no-DMA、mem 48 symbols、一槽 3 B、3 槽`
- `px_rmt: … no-DMA、reset ≥ 80 µs、3 槽`；四任務 running、環 `rmt.prd`；
- **LED 照常呼吸／變色（待用家確認）** → no-DMA 波形一樣，而且冇佔 GDMA。
- 驗證：host 31/31、`board.py check` 0 errors、image 834.2 KB（`0xd08a0`）。

### 7.554 2026-12-03（外置效果實驗：真 `.nce` 600 px 彩虹 **2.2 ms／tick**，50 fps sd 14 µs）

**目標**（next-plan §5.3）：量外置（`.nce`／WAMR）效果的真實成本，同原生對比。

**做法**：新 [`modules/effects/rainbow_effects`](../../modules/effects/rainbow_effects/)
（ABI v2，OUT region 600×RGB = 1,800 B；hue 用 16.16 定點累加、tri 內聯唔叫
function）。tests 映像（RMT project `--tests`，ncm＋WAMR）＋ runtime
`driver.json` px=600（RMT 1 lane、DMA 17.28 ms）；mode `rainbow_ext`
（`write:"rgb"`）。板上只有第一顆 LED，但 1,800 B 真的送出（第一顆的顏色會跟
彩虹走）。

**數據**（COM29、`0xF081 --reset` 20 s 窗、`.nce` live）：

| 項目 | 數值 |
|---|---|
| `.nce` tick | **2.20–2.36 ms**（520k–566k cyc @240 MHz） |
| 每 px 成本 | ≈ **1.2 µs／px**（600 px × RGB 3 B） |
| 幀 | avg 20,000 µs、**sd 14 µs**、bad 0、late 0 |
| ncm tick | 100 Hz（period 10 ms）→ 約 **22% 一個核** |
| mailbox | `pub: bytes=1800 px=1800`（publish 正常） |
| 映像 | tests **950.8 KB**（ncm+WAMR 已包；release RMT 834.2 KB） |

**踩到兩件事**：

1. **開機次序**：paint 喺 ~640 ms build layout，但 mailbox 要等 ncm 第一次 publish
   （~670 ms）才有大小 → NCE `nv=0` → `layout err=ESP_ERR_NOT_FOUND`（開機黑，
   要 0xF06D 再切一次）。修法（未做）：ncm load 完 plugin 就
   `nc_px_nce_init(OUT bytes)`，或者 paint 等 effect load 完才 build layout。
2. **預算量 wall time**：換場 build layout 會令 tick wall 47–70 ms（CPU cycles
   一樣，因為 CCOUNT 係 core free-running counter，唔係 per-task）→ 3 strikes
   會殺死完全正常的模組。今次 `NC_MOD_BUDGET_STRIKES` 3 → **8**（≈160 ms 容忍），
   模組活住；長遠應該「host 操作期間暫停預算」或者用 task-level runtime 統計。
   `status ncm` 每個模組加 `us／max_us／cyc／max_cyc` 診斷。

**未做**：AOT（L1）對比、release 收納 ncm、開機次序修正。

### 7.555 2026-12-03（`.nce` 效果參數 E1：params block ＋ mode `params` ＋ `status ncm.p`）

**範圍**（用家收窄）：只做緩衝效果（`kind=2`），算法只做 import；效果參數用返
**現有欄位**（`pixel_n`／`speed`／`reverse`／`step`／`spacing`／`offset`），
唔發明 `length`／`direction`。

**改動**

- `nc_mod_abi.h`：`NC_MOD_PARAMS_REGION_ID 0xFFFF`、`NC_MOD_PARAMS_SLOTS 16`、
  標準 slot 常數（pixel_n／speed／reverse／step／spacing／offset）。
- `nc_plugin.c/h`：`nc_plugin_params_block()`——搵 IN region（name_id 0xFFFF）、
  回 32 B u16 slots 指標。
- `nc_mod.c/h`：`nc_mod_set_param(name,key,value)`（標準 key → slot）；
  load 時寫預設；`status ncm` 每模組加 `"p":[6 個 u16]`。
- `nc_px_effect_hook.h/.c`：`nc_px_effect_set_params_hook()`。
- `nc_px_layer.h/.c`：mode JSON 頂層 `"params": { "<效果>": { "<key>": n } }`
  （最多 6 條；標準 key）。
- `nc_px_paint_task.c`：換場成功後 `apply_mode_params()` 交俾 hook。
- `nc_ncm_boot.c`：`ncm_params()`（未載入先排隊）＋ `ncm_params_replay()`。
- `modules/effects/rainbow_effects`：宣告 params IN region；讀 slot 1（speed）
  做 hue step、slot 2（reverse）反轉空間。

**真機驗證**（COM29、tests 映像 `0xee0b0`／952.2 KB、`app=80af4512`）

- mode `rainbow_ext` 帶 `"params":{"rainbow_effects":{"speed":3}}`；
  `status ncm` → `"p":[0,3,0,1,0,0]`（pixel_n=0、speed=3、reverse=0、step=1），
  `.nce` live、`bad 0`、tick **2.34 ms**、`max_us 55.6 ms`（換場 stall，strikes 0）。
- 踩到：mode parser 新分支漏咗 `:`（`nc_px_js_str_dup()` 之後要 `eat(':')`），
  第一次 `rainbow_ext.json` 解析失敗、0xF06D 回 `mode_not_found`；補返後正常。

**未做**：`nc_params()` extras schema／slot 6..15、`status fx` catalog、
`nc_param(i)` 通知、模式層 `bright`、算法 import（E2）。

### 7.556 2026-12-03（SP485／RS-485：新 project ＋ 兩塊 SuperMini 上板 20/20）

**範圍**：兩塊 SuperMini ＋ 外掛 SP485 模組（DE/RE 併成一支 EN）做 RS-485 半雙工
測試台；先量線速，再落一個 esp_Net-Core project（`ESP32-S3-SuperMini-SP485`），
兩塊板燒同一支 image 對測。

**接線（兩塊一樣）**：GPIO9 → EN（active-high，1=發送）、GPIO10 → TX（DI）、
GPIO11 → RX（RO）、UART1、8N1、`en_settle_ms=1`；A／B 雙絞線＋共用 GND。

**改動**

- `ports/project/S3/ESP32-S3-SuperMini-SP485/`：`project.json`＋`data/config/`
  （hardware／system／network／tasks／driver）＋README。
  - `UART` 寫在 **project 的 hardware.json**，唔寫落板子 `wiring.json`：GPIO9/10/11
    同 `ESP32-S3-SuperMini-16lane` 的 dummy I80 lane（D7..D15=GPIO7..15）撞，
    而且 SP485 是外掛模組（部署設定，不是板子事實）。
  - 出廠角色 Master 橋接：`usb0 → [decode0, uart0]`、`uart0 → [decode0, usb0]`。
- 建置 711.5 KB（`0xb1e20`）；host tests 全綠；`ports/presets/STATUS.md` 重新生成。

**線速（MicroPython 側、同接線、逐 byte 對 sum）**：單向 32 KB 全部 byte-perfect

| baud | 吞吐 |
|---|---|
| 115200 | 11.5 KB/s |
| 921600 | 92.2 KB/s |
| 2 Mbps | 198.6 KB/s |
| 3 Mbps | 299.7 KB/s |
| 5 Mbps | 498.0 KB/s |

app 層（每幀切 DE、1 KB 幀）反而受固定開銷限制：115200 → 10.6 KB/s、921600 → 58 KB/s、
3 Mbps → 96 KB/s（每幀 ~6 ms＝quiet 3 ms＋settle 1 ms＋尾巴 1–2 ms）。

**上板（C firmware、IDF v6.1.1、`fw=5368840`、`app=ae40bfce`）**

- A（`0x6410`）USB 接 PC、B（`0x9E9C`）Slave；`nc4.py --addr 0x9E9C status sys`
  經 RS-485 回 B 的 sys（`cid=40604`）**20/20**；RTT **10.7／13.2／17.1 ms**
  （min／median／max，188 B payload）。
- `status cfg`（666 B）經 RS-485 **24.5 ms** → 明顯快過 115200（光傳 666 B 已要 58 ms）。
- 開機 `hwcheck` 證實 claims：pin10=uart.tx、pin11=uart.rx、pin9=uart.en；
  `status net` 兩邊 `uart0 drops=0`（A frames 32／B frames 30）。

**踩到**

1. **廣播查詢被 DROP**：2026-12-01 廣播政策下 `STATUS_GET`（`0x1101`）用 `0xFFFF`
   係「唔執行、唔回」→ `nc4.py status` 一定要 `--addr <cID>`，否則以為板子沒回應。
2. **橋接會把「給自己」的 USB 幀也送上 RS-485**（轉寄在 ADDR 過濾之前）；Slave
   收到會 drop，但計數會偏高。要安靜就把 Slave 兩條 route 改 `[decode0]`。
3. **換 project 要 `fs_format`**：`/data/config/*.json` 只會在檔案不存在時 seed；
   由其他 project 轉過來會沿用舊 hardware.json（UART 未開）。
4. **S3 軟件入 download mode 會卡**：MicroPython `machine.bootloader()` 之後 USB
   仍掛住舊 TinyUSB 裝置，esptool 連不到、REPL 不答 → 要拔電、按住 BOOT 再插電
   （今次實測）。

**未做**：Slave 的乾淨 route 配置（今次用對稱橋接驗）；921600 下大幀／FILE 串流的
吞吐（今次只量 188／666 B 往返）；5 Mbps 以上的 BER 曲線。

### 7.557 2026-12-04（效果參數：runtime 只記 ID；開機目錄＋slot 遮罩 JSON 定案）

**用家問**：slot 表要唔要另外把名字記錄下來，定只記 ID 就夠？另外開機掃描完係咪
建立一份 JSON，講明有幾多個數值產生器、各自接受咩參數（效果都一樣可以有 extras）？

**定案**

1. **名唔入 runtime、唔落 config／flash**：模組二進位自述（`nc_params()`）係唯一
   來源；開機掃描時 host 建一次「名 → slot」表（RAM）；tick 內只讀 `params[slot]`。
   標準 slot 0..5 的名 firmware 內建；extras 的名→slot = 宣告次序。
2. **開機目錄（catalog）**：paint asset scan ＋ ncm load 結果合併成一份 RAM 目錄，
   唔寫檔；`status fx` 出 compact（`mask` 遮罩＋`np`），`status fx <name>` 出完整
   params（slot／key／type／min／max／def）。
3. **兩個 kind 同一份自述**：效果同數值產生器都用 `nc_params()`；generator 喺 E3
   用同一個 16-slot block（host 喺 `nc_gen_fill()` 前寫入）。

`mask`：16-bit，bit i = slot i 有意義——呢個就係「遮罩」。

**文件**：[nce-plugin-kinds.md](../03_notes/nce-plugin-kinds.md) §4.1、§14.2、§14.6；
[effect-catalog-params.md](../03_notes/effect-catalog-params.md) §9。

**未做（E1b）**：`nc_params()` extras 讀取器（host 名表、宣告次序配 slot）、
目錄建立＋`status fx`、`nc_param(i)` 通知。

### 7.558 2026-12-04（extras 自述落地：模組用 schema region 講「我食咩參數」；rainbow 加 `hue`）

**用家方向**：唔使 host 另外記名——名由 `.nce` 自己描述（效果一樣）。
今次把設計變成實作（E1b 前半）。

**機制（定案）**

- 模組喺 `nc_declare()` 宣告一個 **OUT region**：`name_id = 0xFFFE`
  （`NC_MOD_PARAMS_SCHEMA_ID`），bytes = 4 + 16 × count + 名字；
- 喺 `nc_init()`（bind 之後）寫入 `{count u16, version u16, entry[count] × 16 B}`；
  entry = `{name_off u32（region 相對）、type u8、flags u8、def u16、min u32、max u32}`；
  名 = NUL-terminated ASCII（1..15 字），entry i → slot 6+i；
- host 喺 open（init 之後）讀一次、驗證（名長／重複／標準名／def 範圍／type），
  copy 入 `nc_mod_t::pdef`（RAM）、寫 defaults；壞 schema → 模組標 bad（唔靜默）；
- runtime 仍然只讀 32 B params block 的 slot；名只喺 catalog／UI 出現。

**改動**

- `nc_mod_abi.h`：`NC_MOD_PARAMS_SCHEMA_ID 0xFFFE`、`_VER`／`_HDR`／`_ENTRY`、
  `NC_MOD_PARAMS_EXTRAS 10`；`nc_mod_param_desc_t` 改成 region 佈局
  （`name_off` = region 相對）；移除未用的 `NC_MOD_PARAMS_EXPORT "nc_params"`。
- `nc_plugin.c`：`region_by_id()` 共用查表；新增 `nc_plugin_params_schema()`。
- `nc_mod.c`：純函式 `nc_mod_params_parse()`（host 可測）＋ load 時讀 schema；
  `nc_mod_set_param()` 支援 extras（名→slot、clamp 入 min/max、W log）；
  `status ncm` 每模組加 `np`（extras 數）／`mask`（slot 遮罩）。
- `rainbow_effects.wat`：加 schema region（24 B）＋ extra `hue`（u16、0..4095、
  預設 0）；tick 內 `hue << 12` 加入 16.16 相位 → 4095 ≈ 一整圈。
- host test（mod_test）：合法自述／標準名／def 越界／u32 未支援／name_off 指入表／
  count 超限／名冇 NUL／version 錯（9 條新檢查）。
- `.nce` 523 → 677 B（payload 443 → 597 B）。

**驗證**

- host：31/31 全綠（mod_test 新增 9 條 schema 檢查）；`.nce` 677 B（payload 597 B）。
- 真機（S3 SuperMini、tests 映像 953.6 KB `0xee640`、fw `7f88a8d1`、OTA 22.8 s）：
  `status ncm` → `rainbow_effects` payload 597 B、`ok:1`、`np:1`、`mask:127`
  （6 標準 ＋ hue）、tick 2.5–2.7 ms、`bad:0`。
- mode `rainbow_ext` 加 `"hue": 1024`（連 speed=3）→ 0xF06D 套用 → `p:[0,3,0,1,0,0]`；
  hue 走 extras 名→slot 6（np/mask 已證 schema 讀到，同一個 set 路徑）。
- 真機 log 有「payload 597 B」；boot 的 extras 摘要行被 USB log 亂碼／超支 flood
  蓋掉未截到原文——next：等 nclog 起來後補印（或 `status fx` 直接出）。
- 台面：板子跑 tests 映像＋新 `.nce`，`rainbow_ext`（speed=3、hue=1024）live。

### 7.559 2026-12-04（開機目錄寫入 effects.json 的 `catalog`；示範效果 `pulse_effects`）

**用家想法**：唔另外開 API——掃描後直接改 `effects.json`，建立示範效果，順便把 key 列出來。

**做法（定案＋實作）**

- 效果器第一次 tick（paint 資產表掃完＋ncm 載入完）：目錄寫入
  `/data/pixel/effects/effects.json` 的 `"catalog"` member。
  - 只換一個 member（文字拼接）；`effects`／`_comment`／排版原封不動。
  - 內容冇變 → 唔寫檔（零 flash 磨損）；`.tmp` → rename；FatFS `f_rename`
    唔覆蓋既有檔（`FR_EXIST`）→ 收到 `EEXIST` 先 remove 再 rename（真機踩到）。
  - 資產表未就緒（0 個）每 250 ms 重試；paint 對未知 top-level member 係 skip。
- 目錄格式：`{version, n, effects:[{name, kind, ok?, keys[], params[{slot,key,type,min,max,def}]}]}`；
  標準 6 slot 由 firmware 內建，extras 接 6..。
- **示範效果**：新增 `modules/effects/pulse_effects`（`.nce`，600 px 白色脈衝帶；
  extras `freq` 1..16、`width` 1..2048），同 `rainbow_effects`（`hue`）一齊列 keys。
- `status fx` 取消（檔案就係目錄）。

**改動**

- `nc_px_catalog.{h,c}`（pixel）：`cat_build`（資產表＋自述 → JSON）＋
  `nc_px_catalog_merge`（文字掃描併入，唔用 cJSON）＋讀／寫檔（`.tmp`+rename）。
- `nc_mod.{h,c}`：`nc_mod_param_schema()`（標準 6 ＋ extras 的自述，slot 次序）。
- lab boot 接線：`cat_lookup()`／`catalog_update()`（第一次 tick 觸發）；
  test_ncm_action 加 `store` 依賴。
- `modules/effects/pulse_effects/`：WAT＋build.json；`.nce` 756 B。
- host test：新增 `catalog_test`（生成／保留原內容／冇變唔寫／換目錄／空 effects／
  壞 JSON 唔覆蓋）。

**真機（S3 SuperMini、tests 映像 958.8 KB、app `eccc97f6`）**

- `.nce` 2 個：`rainbow_effects`（np=1 mask=127）、`pulse_effects`（np=2 mask=255）；
  frames 2.3k、nce pub 2.8k、live=rainbow_effects。
- 目錄寫入成功：log `px_cat: 目錄已更新 …（5579 B）`；下載 effects.json 見到
  `"catalog"`（n=9：7 JSON＋2 .nce），每個 .nce 列 keys／params（type／min／max／def），
  原 `effects`／`_comment` 保留。
- 再開機後檔案大小／內容不變（冇變唔重寫）；paint 照跑（nce pub 遞增）。
- 已知：`.nce` 的 `px`／`pixel_n def` 暫時 0（v2 manifest 冇 px；真值由 OUT region
  大小決定）——之後可以由 OUT bytes 補。

### 7.560 2026-12-04（catalog 附示範：generator 段落／效果 entry；color 改用顏色表 ID）

**用家指正**：示範要兩個——一個「產生器」範例（program 段落帶 extras）、一個「效果」
範例（效果 entry 帶 extras）；`exKey*` 係描述用的假名。顏色應該用 **ID** 表示，
將來專門做一個顏色表格式（同 effects 一樣係 DATA）儲存，效果只存 ID；
問設計的 `{slot,key,type,min,max,def}` 夠唔夠存 → **夠**（u16 slot 存 ID）。

**改動**

- `catalog` 加 `"examples"`（純文件，唔會被載入）：
  - `generator`：`{"type":"my_gen","F":10,"l_max":384,"l_lim":0,"phi":0,
    "end_Time":160,"exKey1":123,"exKey2":123,"exKey3":123}`（段落 type = 產生器名）；
  - `effect`：`e_EXAMPLE`（id／name／pixel_n／program／color／exKey*／step…reverse）。
- `NC_MOD_PARAM_TYPE_COLOR` 由「未支援」改成 **支援**：值 = 顏色表 ID（u16）、單 slot；
  `nc_mod_params_parse` 收、catalog `type` 字串 = `"color"`；`u32` 仍未支援（兩個 slot）。
- 文件：nce-plugin-kinds §4.1／§14、effect-catalog-params §9.1；host test catalog_test
  加示範檢查、mod_test 加 color 收取檢查。

**未做**：顏色表格式（DATA，一個檔多色）＋ UI 顏色選擇器；效果 tick 用 ID 查色。

### 7.561 2026-12-04（params block v2：slot 數可變（u8 count，最多 255）＋字典表）

**用家補充**（原本混合了兩件事）：① 儲存方法 = slot（位置／次序）；② 用戶看的
JSON 係 key（名）、本身**冇次序** → 所以另存一份**字典表記錄次序**（catalog 的
`keys` 陣列，次序 = slot 次序；載入時名 → slot）；③ slot 長度「加一個 8-bit
記錄就夠」——255 非常充足（固定長度若更簡單就固定；實作揀可變＋u8 count）。

**實作（params block v2 佈局）**

- `+0 count u8、+1 version u8、+2 slot[count] u16`；region bytes = 2 + 2×count
  （module 宣告；count 由 host 按 schema 寫）。標準 slot 0..5 照舊；
  extras 由 slot 6 起、次序 = schema 次序。
- host：`nc_plugin_params_block()` 回 region 起點；`nc_mod_params_parse()` 改成
  caller 緩衝（`out/cap/n`；out=NULL 只數數目）；`pdef` 由固定 10 個改成
  **動態 array**（malloc／unload free）；新增 `nc_mod_param_head()`／
  `nc_mod_param_at()` 逐個問（catalog 唔再受 16 上限）。
- catalog：`nc_px_cat_lookup_t` 改成 head＋param/cap；`cat_build` 動態配置
  參數 array，列出全部 slot（`keys` = 字典表）。
- demo `.nce` 重 build：rainbow params region 32 → 16 B（7 slots）、
  pulse 32 → 18 B（8 slots）；tick offsets +2（header）。
- host test：mod_test 改新 API（out=NULL 數目、cap 太細、count 250 超限、
  count=0）；catalog_test 加 26 個 slot 的效果，驗證目錄冇 16 上限。

**真機（S3 SuperMini、tests 映像 959.9 KB、app `c78df979`）**

- 兩個 `.nce` 上傳＋開機：`rainbow_effects` np=1 mask=127、`pulse_effects`
  np=2 mask=255、`p=[0,1,0,1,0,0]`、live=rainbow；nce pub 遞增。
- effects.json catalog 照舊列出 6 標準＋extras（freq／width、hue）；
  檔案內容不變（冇變唔重寫）。

**未做**：>16 個 key 的真機 demo（host 已測 26 個）；顏色表格式（ID → 顏色）。

### 7.562 2026-12-04（schema 精簡 v1：entry 16 → 9 B；`.nce` 細 18–28 B）

**用家問**：可變 length 之後仲可唔可以再壓（「用幾多寫幾多」已經做咗，再壓 schema）。

**改動**

- extras schema region 佈局 v1（`NC_MOD_PARAMS_SCHEMA_VER 1`）：
  `+0 count u16、+2 version u16、+4 entry[count] × 9 B`
  = `{ name_off u16（region 相對，region < 64 KB）、min u16、max u16、def u16、type u8 }`；
  移除 flags（type high bits 保留，必須 0）。舊 16 B 佈局（u32 name_off／min／max）
  淘汰，version 0 → 明示拒絕。
- 兩個 demo `.nce` 重寫 `nc_init`（count+version 合成一個 i32.store）：
  schema region rainbow 24 → **17 B**、pulse 47 → **33 B**；
  `.nce` 檔案 677 → **659 B**、756 → **728 B**（payload 597 → 579、676 → 648）。
- mod_test：新佈局（17 B 自述、type high bits 檢查、version 0 拒絕）。

**真機（app `b26dd85e`）**

- rainbow payload 579 B、pulse 648 B；兩者 `ok:1`、np=1／2、mask=127／255；
  effects.json catalog 內容一樣（冇變唔重寫）；nce pub 遞增。

**之後可以再壓**：名字放跨模組共用字典、min/max 12-bit packing；
今次先做 entry 16 → 9 B。

### 7.563 2026-12-04（effects.json seed 帶空 catalog 殼：預設乜都冇 → 開機按掃描次序填）

**用家**：`effects.json` 見唔到自動註冊嗰部分；正常應該所有人預設乜都冇，
然後按掃描次序排，之後用戶自己放。

**查證**：裝置上的 `/pixel/effects/effects.json` 一直有 `"catalog"`（n=9，按掃描次序）；
係 **repo 的 project seed** 冇（生成物冇入 seed）——所以打開 repo 檔會以為冇。

**改動**

- 10 個 project 的 seed `effects.json` 都加空殼：
  `"catalog": {"version":1,"n":0,"effects":[]}`（= 未掃描）。
- 用戶自己寫的效果照放 `"effects"` 陣列；boot 掃描後按
  `"effects"` 陣列次序 → `*.json` 檔名 → `*.nce` 檔名填充，只換 catalog member。
- 文件：nce-plugin-kinds §4.1、config-layers。

**真機驗證**：上傳空殼 seed（3497 B）→ 重開機 → catalog 變成 n=9、按掃描次序
（breath_r…breathe、pulse_effects、rainbow_effects），檔案 6011 B；paint 照跑
（nce pub 遞增）。

### 7.564 2026-12-04（catalog 成員語義寫清楚：`_comment`／`version`／`n`）

用家問 `"catalog": {"_comment": …, "version": 1, "n": 9}` 係咩意思。已喺
nce-plugin-kinds §4.1 加「成員意思」表：

- `_comment`：**純說明字串**（專案慣例：所有 JSON 的 `_comment` 只俾人睇，
  parser／載入器一律忽略）——講明係生成物、手改會被下次開機覆蓋。
- `version`：**catalog 格式版本**（今日 1）；catalog 結構改動才 +1，
  同模組 ABI（`abi:2`）／params schema 版本（`NC_MOD_PARAMS_SCHEMA_VER`）無關。
- `n`：今次掃到的**效果總數**（= `effects` 陣列長度）；現時 9 = 7 JSON program
  （breath_r/g/b、rainbow_r/g/b、breathe）＋ 2 `.nce`（pulse_effects、rainbow_effects）。
- `effects[]`：`name`／`kind`／`ok`／`px`／`keys`（字典表）／`params[]`。
- `examples`：示範模板（唔會被載入）。

effect-catalog-params §9.1 補一句成員分工。
### 7.565 2026-12-04（網絡 RX 緩衝實測：每條 TCP line 真實 **32,820 B**；20.5 KB 版本 −13%）

**範圍**：用家問「網絡線路 8K 緩存、無線有線都 8K，所以 S3 爆炸；有線最少可以幾多」。
P4-ETH 上板（`--tests --tests-ids=0,2`）用 `0xF040` 掃 `links[].rx`，先修正「8K」的計法，
再給可選的最小值。完整表格／重現命令：
[`net-rx-buffer-2026-12-04.md`](../03_notes/net-rx-buffer-2026-12-04.md)。

**設計事實（已改 net-lines §5）**

- managed line 配**兩份**：slot FIFO（`slot_size × slots`）＋ parser ring
  （`max(region, slot_size × slots)`）。文件以前只寫 slot。
- 預設 TCP 實際 = **32,820 B**（16,410＋16,410），不是 16,410；
  S3-Matrix 三條 TCP＋一條 UDP = **82,050 B**（無 PSRAM 板全部 internal）——這才是「爆炸」來源。
- ring 必須 ≥ `max_frame + slot_size`：`nc4_parser_feed()` 先寫入、後解析。
  ring 只做一幀（8,205）→ 8,000 payload 掉 **363/500**；8,230＋4,115 掉 **458/500**。

**實測（P4-ETH、100 Mbps、payload 8,000、500 幀、3–5 reps 中位）**

| 設定（region／slot×slots） | total | MB/s | 掉幀 |
|---|---:|---:|---:|
| 預設 16,410／8,205×2 | 32,820 | **4.48–5.12** | 0 |
| 16,410／8,205×1 | 24,615 | 3.86–3.94 | 0 |
| 16,410／4,115×2 | 24,640 | 3.90–3.99 | 0 |
| 12,320／4,115×2 | 20,550 | 3.87–4.25 | 0 |
| 10,253／2,048×2 | 14,349 | 2.82–2.96 | 0 |
| 9,229／1,024×1 | 10,253 | 0.91 | 0 |

- 4K 幀（payload 4,000、1,000 幀）：預設 5.03；8,230／4,115×2（16,460）**3.97（−21%）**。
- **1 slot＋ring 16,410 零掉幀**，只慢 ~14% → 舊文件「1 slot 必掉 493/500」係 PULL 時代，
  已撤回；真正限制是 ring 容量＋slot 大小的固定成本。
- 主機走 Wi-Fi（10.10.1.31），RTT 3.8–95 ms 波動，所以每格取中位；絕對值受 Wi-Fi 限制。

**建議**

1. **先關沒用的 link**（`links[].enable=0`）：S3-Matrix 預設 3 TCP＋1 UDP，只用 6000 就省
   `32,820＋16,410 = 49,230 B`，零速度代價。
2. 8K 要省：`region 12,320／slot 4,115／slots 2`（20,550，−37% 記憶體、−13% 速度）。
   再細急速變慢，不建議。
3. 只收 4K（FILE chunk）：`region 8,230／slot 4,115／slots 2`（16,460，−20%）。
4. 真正要「又細又快」＝ frame-aligned 零複製（slot 一整幀、parser 直接解析、不要 ring）。
   `system.json` 註解寫了 `rx.mode: push_frame`，但 code 未 parse；legacy TCP bus 有
   `frame_aligned`，net line 未接。

**同時修好兩件擋路的事**

1. **P4／C3 的 `--tests` 建置根本 build 唔到**：`plugin` 無條件
   `REQUIRES espressif__wasm-micro-runtime`，但依賴只喺 S3 fetch。新增
   `nc_plugin_wamr_stub.c`＋CMake target 判斷（非 S3 明確回「不支援」）；
   P4 tests image 1.1 MB build／flash／0xF040 正常。
2. **`make.py --tests-ids`**：以前所有 `NC_TEST_ALLOW_N=0`，`0xF040` 被編走；
   現在 build／flash 都明確傳 `-DNC_TEST_IDS`（同 `NC_ENABLE_TESTS` 一樣唔靠 cache）。

**驗證**

- P4-ETH：`fw=0f239af-dirty`、`app=4e914bb0`、`idf=v6.1.1`；
  `status net` bus `eth_tcp1` region 16,410／slots 2×8,205；默認 5.05 MB/s、lost=0。
- Host tests 全綠；S3 tests build 931.6 KB OK（WAMR 路徑未變）。
- 量測工具：`modules/lab/net_rx_lab/`（runtime 上傳 config → reboot → 0xF040；原始 JSON 在 `out/`）。

**未做**：frame-aligned net line（真正的 4× 記憶體下降）；S3 實機（無 PSRAM）上用
20.5 KB 配置跑一次；WS／UDP 的同樣掃描。

### 7.566 2026-12-04（追查「為何不是 7 MB/s」：MPY 7.37 vs C 5.5，同核先係主因）

**問題**：用家記得同樣測試以前有 7 MB/s，緩衝也是 8K。今次為什麼只有 4.5–5.1？

**答案**：三個原因分開，唔好混。

1. **7.37 是舊 MPY firmware 的數字**（net-test-matrix §3，NC4 fast pack 16K）；
   C 版文件上限一直是 **5.55**（同文件 §4.2）。C 從來沒有 7。
2. **C 的 net line 同核做 recv＋decode**：`tcp_task` 釘在 `ln->core`（= decode0），
   一個 core 做 `recv → slot → copy ring → parse → dispatch`；bus 契約要求 producer
   同 decode 同核（kick 係同核 notify）。MPY 是 RX core1 → hub（零複製）→ decode core0，
   所以 8 KB 已夠、又可到 7.37。
   - 實測 bus `us_per_frame ≈ 880 µs`（8 KB）、`kick_us ≈ 245 µs`、`slot_full` 持續增加；
     parse 本身 ~9 MB/s，但同核 recv 後 end-to-end ~5.4。
   - 4 slots（ring 32.8 KB＋slots 32.8 KB）只有 5.2–5.4 → 唔係 in-flight 不足。
3. **今次主機走 Wi-Fi**：RTT p50 4.84／p90 38.9／p95 57.8 ms（200 包），
   65,535 B window 在 p90 只剩 1.6 MB/s；4.5–5.1 有一部分係網絡限制。
   有線主機（en7）會更清楚，但未接。

**要追回 7 MB/s 的兩條路（都是架構，不是 config）**：frame-aligned 零複製
（slot 一整幀、直接 parse、唔要 ring），或 RX／decode 分核（跨核 queue，回到 hub 模型）。

**踩到的陷阱（rawbench）**：為隔離網絡把 `network.json` 開 `rawbench=1` →
P4 4 條 net line ＋ 4 個 raw listener ＝ 8 個，撞 `CONFIG_LWIP_MAX_SOCKETS=10`；
accept 一滿，**所有** TCP server（HTTP／NC4／WS）都變「accept 後即刻 reset」，
ping 仍正常。恢復：清 NVS＋FAT 頭 64 KB → 重開機自動 format／seed（~10 s）。
教訓：多 line 的板唔好開 rawbench，或先提高 MAX_SOCKETS（未改）。

**現狀**：P4-ETH 已還原預設 rx（region 16,410、2×8,205），NC4 5 MB/s 級、lost=0；
`/data` 已重新 seed；rawbench 已關。

### 7.567 2026-12-04（查回 7.37 MB/s 的原始測試方法：主機送速，不是裝置解碼）

**結論**：7.37 同 C 版的 5.4 唔係同一個量，C 版的生產解碼其實**快過** MPY。

| 項目 | 7.37（mp_Net-Core） | C 版 0xF040 |
|---|---|---|
| 計時 | **PC** `ticks_ms` 包住 pack＋send | **裝置** 第一幀到最後一幀 |
| MB/s | payload ÷ 主機時間 | payload ÷ 裝置時間 |
| 封裝 | 主機 `pack_into_fast`（預分配、免拼接） | 主機 Python `pack()` |
| 指令 | 虛擬 `0x18F0`，**冇 handler**（parse 完即丟） | 真 handler（記 seq／bytes） |
| Payload | 7.37 在 **16K**（>生產上限 8,192；文件自標 64 幀不可信） | 8,000（生產上限內） |

- 文件原文：「慢版 pack 的 **74.7% 瓶頸在主機 packing**」→ 量的是主機送速。
- 同一份文件的權威裝置數字：`bench_decode` **3.13 MB/s @8K**；`pop_frame` 零拷貝後 **4.00**。
- 今日用同一種主機計時法在 C 版量：未註冊 cmd（parse-only）4.63、真 handler 4.96
  → 即使照舊方法，今日都只有 ~5（RTT/window 限制，見 §7.566）。
- 所以：**MPY 3.13／4.00 < C 5.4–5.55**；7.37 是主機送速＋parse-only＋16K 的混合產物。

**未做**：有線主機（Mac en7）A/B，用來一次過分清網絡與裝置。

### 7.568 2026-12-04（重現 9 MB：raw 雙 stream 10.28／9.72；NC4 5.8）

用家堅持 9 MB 跑得到——係真，但係 **raw TCP 雙 stream**，唔係 NC4。

- 方法（同文件 §5）：raw-only config（只留 6000＋uart0，關 80／8080／6001）＋
  `network.json rawbench=1`；`tools/raw_tcp_dual.py --total 8 MB --chunk 4096`。
- 5 次：upload 10.294／10.312／10.275／10.043／9.974（**中位 10.28**）；
  download 9.293／10.051／9.326／9.721／10.111（**中位 9.72**）。
  比文件 9.221／9.545 更高。
- 同一刻 NC4 8K：**5.73–5.80 MB/s**（文件 5.55）；default rx 5.82。
- 之前同日量到 raw 8.0／NC4 4.5–5.1 係**網絡擁塞**：同一天不同時段差 25%。
  任何 A/B 要同一時段交錯跑。
- 網絡好時重跑緩衝：預設 32,820 **5.82**；24,615 4.78（−18%）；20,550 4.83（−17%）
  → 排序不變，省記憶體要付 ~17%。
- raw 繞過 NC4 緩衝，所以 9–10 MB 唔證明 rx 可以細；NC4 上限仍是 ~5.8（parser＋同核）。
- 踩到：rawbench 一定要 raw-only config，否則 4 line＋4 raw listener 撞 MAX_SOCKETS=10
  → 全部 TCP reset（清 NVS＋FAT 頭恢復）。

**現狀**：P4-ETH 已還原預設（4 line、無 rawbench、region 16,410、2×8,205），
tests image、NC4 5.6–5.8 MB/s、lost=0。

### 7.569 2026-12-04（A/B/A 緩衝矩陣：需求是 ~32 KB 總容量，不是 8K slot）

方法：A/B/A（每個變數前後各量預設，用前後平均做基準），payload 8,000、300–500 幀、
3 reps 中位，抵銷同日網絡漂移（可達 25%）。

| 設定 | total | 相對預設 |
|---|---:|---:|
| 預設 8,205×2（ring 16,410） | 32,820 | 100% |
| 8,205×3（ring 24,615） | 49,230 | 104.6% |
| 4,115×4（ring 16,440） | 32,920 | 98.5% |
| 4,115×2（ring 16,410） | 24,640 | 84.5% |
| 8,205×1（ring 16,410） | 24,615 | 82.2% |
| 4,115×2（ring 12,320） | 20,550 | 79.2% |
| 2,048×2（ring 10,253） | 14,349 | 59.5% |
| 2,048×1（ring 10,253） | 12,301 | 34.2% |

- 4K 幀：16,460 ≈ 79%、12,339 **58.1%**（A/B/A）、10,253 ≈ 55% → 曲線同樣以 total bytes 為主。
- **膝點就是預設 32.8 KB**：+50% 記憶體只 +4.6%；同總量下 slot 大小無影響
  （4×4,115 32.9 KB＝98.5%）→ 需求是「總容量／在途量」，不是「8K slot」。
- 省記憶體代價（8K）：24.6 KB −16～18%、20.5 KB −21%、14.3 KB −40%、12.3 KB −66%。
- S3 多 line：先關沒用的 link（零代價），真要省才考慮 24.6 KB。

**Open issue（wedge）**：兩次在 1-slot config 之後切回預設再 bench，host sendall
timeout 後所有 NC4 STATUS 冇回覆（ping 正常），要 hard reset。懷疑 1 slot 中途斷線
令 bus/parser 卡住，或 decode 卡在阻塞 send；未定位。

**現狀**：P4 已還原預設（4 line、region 16,410、2×8,205）、NC4 4.6–5.8 MB/s、lost=0。

### 7.570 2026-12-04（單雙核：core1 +38%；雙核 aggregate 7.1，只 +14%）

- **單 stream 換核**（只改 `routes[].out`，A/B/A）：core0 4,551 kbps → **core1 6,272
  （+37.8%）**；再單獨量 core1 6.24 MB/s、core0 5.03（+24%）。core0 要跑 lwIP／ETH／tcpip。
- **buffer 需求不變**：core1 之下 20.5 KB 版本仍只有 74.4%（6.4 → 4.76 MB/s）。
- **雙核雙 stream**（6000→core1、6002→core0 同時）：aggregate **7.08–7.14 MB/s**，
  比單 core1 只 +14%；raw 雙 stream 係 10.28／9.72 → NC4 的 parser＋同核 pipeline 仍係主限。
- 建議：單 stream 放 core1（零記憶體代價，+24–38%）；唔好期望雙核加倍；
  buffer 同核心係兩個獨立軸。

### 7.571 2026-12-04（core1 緩衝曲線：要 6 MB/s 就 32.8 KB；只要 5 MB/s 就 20.5 KB）

- core1、8K、A/B/A：32.8 KB=100%、24.6 KB=86.2%、20.5 KB=84.1%、14.3 KB=50.9%、
  49.2 KB=105.2%。4K：16.5 KB=75.5%、10.3 KB=50.7%。
- **甜蜜點**：跑滿 core1（~6.2 MB/s）要 32.8 KB；只要 ~5 MB/s，20.5–24.6 KB 就夠
  （5.2–5.3 MB/s，省 25–37%）。同樣 20.5 KB 留在 core0 只有 3.6 MB/s（79%×4.6）。
- 低過 16 KB 係懸崖（51%）；4K 冇額外好處 → 需求係總容量，不是每格大小。
- 建議：目標 6+ → core1＋32.8 KB；目標 5 → core1＋20.5 KB；S3 多 line 先關 link。

### 7.572 2026-12-04（NC4 上限 6.9 MB/s；49 KB 養起 97%、33 KB 91%）

- core1、8K、10 reps 同一 session：2×8,205（32.8 KB）p50 6.27／max 6.46；
  3×8,205（49.2 KB）**6.66／6.77（97%）**；4×8,205（65.6 KB）**6.79／6.90（100%）**；
  2×4,115（24.6 KB）5.10／5.29。
- 5×／6×8,205（82／98 KB）反而回落（A/B/A 94.3%／90.6%）→ 唔好超過 4 格。
- A/B/A：4×4,115（32.9 KB）99.5%、20.5 KB 84.1%、14.3 KB 50.9%；4K 16.5 KB 75.5%。
- core0 預設 4.4–5.0 MB/s；core1 預設 +24–38%。
- 對照 raw：單 7.5／6.9、雙 10.28／9.72 → NC4 上限約 raw 的 67%（parser＋同核）。
- **答案**：NC4 最高 ~6.9 MB/s；49.2 KB（3 格）養起 97%，效率膝點 32.8 KB（91%），
  5 MB/s 只需 24.6 KB。

### 7.573 2026-12-04（PSRAM vs SRAM：±4% 內；rx 標籤修正）

- A/B/A（core1、8K）：32.8 KB PSRAM 6,265 vs SRAM 6,294（+0.5%）；
  24.6 KB PSRAM 5,004 vs SRAM 4,807（−3.9%，噪音內）→ **放 PSRAM 冇速度代價**。
- heap 差額：4×8,205 `mem=sram` vs `psram` → h_int −66,636、h_ps +66,620（65.6 KB 真搬）。
  `mem=auto` 預設已經 PSRAM。
- **修標籤**：`nc4_parser_create_in` 以前硬寫 `NC_BUF_SRAM`，status 顯示 `eth_tcp1.rx where=S`
  （其實在 PSRAM）；改用 `esp_ptr_external_ram()` 判斷，現在顯示 `where=P`。
- 結論：NC4 緩衝預設在 PSRAM，唔會食 internal 的 51 KB；要省 PSRAM 就用 20.5–24.6 KB
  （仍 ~5 MB/s）。

### 7.574 2026-12-04（PSRAM 充裕：48 KB／line 已到頂 ~7 MB/s；再多反而慢）

- core1、8K、10 reps：2×12,288（ring 24,576、total **49,152**）p50 **6.71**／max 7.03；
  4×8,205（65,640）6.62／6.99；2×16,384（65,536）6.64／6.97；3×16,384（98,304）6.16 回落。
- A/B/A：48 KB ＝ 65.6 KB 的 **99.2%** → 同級。
- 12,288 slot 一個 push 平均 9,759 B（~1.2 幀），max_read 12,288。
- 結論：PSRAM 充裕就用 **48 KB／line（core1）** 跑滿 ~7 MB/s；唔好超過 ~65 KB
  （98 KB 反而 6.16）。5 MB/s 目標仍係 24.6 KB。

### 7.575 2026-12-04（三協議最終：TCP 48KB/core1 ~7；WS 5、UDP 0.3 paced）

| 協議 | 預設 | 實測 | 建議 |
|---|---|---:|---|
| TCP | 32,820 | core0 4.4–5.0；core1 6.2–7.0（48 KB） | core1＋48 KB（2×12,288 r24,576）→ ~7 |
| WS | 32,820* | 預設 4.94–5.07；core1/48 KB 4.71–4.79 | 保持預設（加大冇用） |
| UDP | 16,410 | 1 KB/2 ms 零掉（0.31 MB/s）；1 ms 掉 6–9%；8 KB datagram 0 幀 | 保持預設；只做細命令 |

- WS 加大／搬核都冇幫助（fixed cost）；UDP 8 slots（131 KB）1 ms 仍掉 66/1000
  → UDP 冇反壓，係設計取捨；8 KB datagram 分片失敗（payload ≤ ~1,400 B）。
- \* P4 的 8080 係 eth_tcp kind；`kind=ws` 預設會係 65,536（未單獨量）。
- 最終配置：TCP core1＋48 KB、WS/UDP 保持預設。

### 7.576 2026-12-04（最終實測＋PSRAM 位址驗證）

- `status mem` 加 `addr`：eth_tcp1.rx `0x48007034`、slots `0x4800d080`（PSRAM `0x48…`）；
  uart.rx `0x4ff6…`（internal）→ 三條網絡線緩衝真係 PSRAM。
- 同一時段實測（10×500×8,000）：core0 32.8 KB **p50 4.52**（max 5.04、min 4.05）；
  core1 48 KB（2×12,288）**p50 6.58**（max 6.66、min 5.70）；兩者 lost=0 → **+45.6%**。
- WS 預設 3.86／3.87／5.00（3×200，0 掉）；UDP 1 KB 2 ms 1,000/1,000（0.32 MB/s）、
  1 ms 掉 62–80/1,000。

### 7.577 2026-12-04（ETH／WiFi 分開？＋修 legacy tcp.rx 重複佔用）

- **Config／route**：逐條 link 分開（`eth_tcp*` vs `wifi_tcp*`），各自 `rx`／`mem`／route；
  P4 只有 eth、S3-Matrix 只有 wifi。`enable=0`／缺 route／缺 WiFi 編譯 → 該 line 跳過，
  唔配緩衝。
- **緩衝**：每條 line 各自 region＋slots，唔共享；但同一個 PSRAM heap、同一組 decoder。
  socket bind `INADDR_ANY`，同 port 同時開 ETH＋WiFi 未能可靠分離（已知限制）。
- **修重複**：`task_net_declare()` 以前無條件宣告 legacy `tcp.rx`（16,410 B internal），
  net lines 接管後根本冇用 → 已加 `!nc_net_lines_enabled()`；P4 build 成功，
  **未 flash（板當時離線）**，下次接返要驗 `status mem` 冇 tcp.rx、h_int +16,410。

### 7.578 2026-12-04（SP485 四板：Master `0x0001` ＋ Slave `0x0011` 就位；角色一鍵設定）

**範圍**：四塊 SuperMini 掛同一條 RS-485；1 Master（PC 由它的 USB 進場）＋3 Slave，
角色用 runtime `/data/config/system.json` 分（同一支 image，唔使重 build）。

**改動**

- 新增 `modules/lab/sp485_lab/`：`setrole.py`（找 cID → 生成 system.json → FILE 上傳
  `--chunk 400` → reboot → 驗新 cID → Slave 自動 SET_MASTER `0x0001`）＋ README
  （四板拓撲、前置燒錄、驗證指令）。
- `ports/project/S3/ESP32-S3-SuperMini-SP485/data/config/system.json`：uart0 link 加
  `cfg.rx.region=4128／slots=16`。預設 1,024 B 只夠 `status sys`；`status net`
  （~1.2 KB）、`status cfg`（666 B）、FILE 讀（1.2 KB）全部 timeout。
- project README §4／§5 改成四板角色教學。

**角色表**

| 角色 | cID | usb0 route | uart0 route |
|---|---|---|---|
| Master | `0001` | `[decode0, uart0]` | `[decode0, usb0]` |
| Slave | `0011`… | `[decode0]` | `[decode0]` |

**實測（兩塊板在線：Master USB／Slave 只接 RS-485）**

- `setrole.py` 經 Master 橋接把 Slave 由 `0x6410` 改成 `0x0011`（另外 2 塊未接）。
- `status sys` 到 `0x0011` **10/10**、median RTT **9.3 ms**；`status net` OK；
  Slave 的 `system.json`（1,256 B）經 RS-485 下載 OK（大幀上限修好後）。
- Master `uart0 frames 12／1,538 B／drops 0`；Slave `uart0 frames 2／227 B／drops 0`。

**踩到**

1. 廣播查詢（`0xFFFF`）係 DROP；`nc4.py` 一定要 `--addr <cID>`。
2. UART link 的 parser 緩衝預設 1,024 B → 大回覆（`status net`／FILE）靜靜 timeout；
   要 `cfg.rx.region` 加大（今次 4,128）。FILE 上傳就靠 `--chunk 400` 拆細。
3. SET_MASTER 存 NVS（`node/master_cid`），reboot 仍在；但 `erase-flash`／`fs_format`
   會清走，要重跑 `setrole.py`。

**追加（同日）**：第 3 塊（新板、MicroPython `BENCH-RX-READY`）入 download mode 後
erase＋燒同一支 `5368840` image（cID 自動 `0x72F0`），`setrole.py --role slave --id 0012`
→ `0x0012`／routes 全 `[decode0]`／`uart0 rx 4128`，USB 直連驗證 OK。

**第 4 塊（同日）**：MAC `FC:01:2C:C3:80:E8`，ROM mode 燒同一支 `5368840`（cID 自動 `0x80E8`）
→ `setrole.py --role slave --id 0013`：cID `0x0013`、routes 全 `[decode0]`、config 下載 OK。

**四塊現況**：`0x0001`（Master）＋`0x0011`／`0x0012`／`0x0013`（Slave），全部同一 image
（`fw=5368840`／`app=ae40bfce`）。Master 拍完照已拔走；三個 Slave 的 RS-485 全鏈路
（經 Master 橋接逐個 ping）尚未一起驗。

**未做**：4 塊同時在線的總線壓力／碰撞測試；經 Master 對 3 個 Slave 的一輪掃描。

### 7.579 2026-12-04（四板 RS-485 網絡性能：RTT 9 ms、FILE 29–32 KiB/s、OTA 33 KB/s）

**設定**：Master `0x0001`（USB／`/dev/cu.usbmodem11401`）＋ Slave `0x0011`／`0x0012`／
`0x0013`（同一條 RS-485、921600、`uart0 rx region 4128`）；四塊同 image
（`fw=5368840`／`app=ae40bfce`）。

**RTT**（`STATUS_GET sys`、每節點連續 10 次）

| 節點 | ok | min／median／max (ms) |
|---|---|---|
| Master `0x0001`（USB） | 10/10 | 4.0／**4.0**／10.6 |
| Slave `0x0011` | 10/10 | 8.8／**9.1**／10.4 |
| Slave `0x0012` | 10/10 | 8.9／**9.0**／10.3 |
| Slave `0x0013` | 10/10 | 9.0／**9.1**／10.5 |

**FILE（經 Master 橋接，64 KiB）**

| 操作 | 傳輸段 | 吞吐 | wall（含開埠 `SETTLE_S=2.5`） |
|---|---|---|---|
| PUT chunk 4096 | 2.2 s | **29.0 KiB/s** | 4.8 s |
| GET chunk 4096 | ~2.0 s | **~32 KiB/s** | 4.5 s |
| PUT chunk 400 | 3.2 s | 20.0 KiB/s | 5.8 s |

內容逐 byte 一致（`cmp` 過）。

**OTA（`tools/ota.py --addr`，image 728,608 B）**

| 目標 | BEGIN | WRITE | 總 wall | 吞吐 | 結果 |
|---|---|---|---|---|---|
| `0x0011` | 0.1 s | 21.4 s | 24.8 s | **33.2 KB/s** | END 驗 SHA 通過、APPLY、`rst=3` |
| `0x0012`（window 1） | 0.2 s | 21.4 s | 24.8 s | 33.3 KB/s | 同上 |
| `0x0012`（window 4） | 0.9 s | 21.4 s | 25.6 s | 33.2 KB/s | **pipelining 冇幫助** |
| `0x0013` | 2.7 s | 22.5 s | 28.5 s | 31.6 KB/s | 同上 |

Master `uart0` 三次 OTA＋檔案測試後：**1,387 幀／3,142,683 B／`drops=0`**（`usb0` drops=1）。

**結論／判斷**

- 四板總線穩定：RTT 9 ms、3 次 712 KB OTA 零掉幀。
- OTA 與 FILE 都停在同一水平（~30 KB/s），而線速（115200→5 Mbps 實測 92 KB/s @921600）
  仲有 3 倍空間；`--window 4` 冇改善 → **瓶頸係裝置端（FAT＋WL／raw flash＋SHA）＋
  每幀固定成本**，唔係 ACK 往返。加大 baud 幫唔到，要改分批／更大 chunk。
- 細 chunk（400）比大 chunk（4096）慢 30%：固定成本主導。

**未做**：4 塊同時廣播／碰撞壓力；4 塊並行 OTA（半雙工一定串行，只可以量排隊）；
OTA 期間的 pixel 任務影響（本 project 冇 pixel）。

### 7.580 2026-12-04（SP485 baud 曲線：3 Mbps 最佳 44.9 KB/s；4 Mbps 不穩、5 Mbps 崩）

**目的**：把之前「臨時提出」的三個做法測完——(1) 加大 chunk／RX region、(2) 4 塊廣播碰撞、
(3) 5 Mbps（MicroPython 側 5 Mbps 曾經 byte-perfect，C firmware 未試過）。

**方法**：改 Master＋Slave 的 `/data/config/hardware.json` `baudrate`，兩邊對齊後跑
`ota.py`（728,608 B）＋FILE 64 KiB，量吞吐；毎次都驗 BEGIN／WRITE／END（SHA）／APPLY。

**OTA 吞吐 vs baud**

| baud | WRITE | 吞吐 | 備註 |
|---|---|---|---|
| 921600 | 21.4 s | 33.2 KB/s | 基準、穩定 |
| 2 Mbps | 17.1 s | 41.7 KB/s | |
| **3 Mbps** | **15.9 s** | **44.9 KB/s** | 連做 3 次：44.8／44.8／41.8，穩定 |
| 4 Mbps | 15.2 s | 46.9 KB/s | **同一 baud 另一次 95.6 s／7.4 KB/s**；一次 master 卡死 |
| 4.5 Mbps | 15.0 s | 47.3 KB/s | 一次成功、未重測 |
| 5 Mbps | 75.1 s | 9.5 KB/s | FILE 在 @20480 直接「冇回覆」 |

**4 Mbps 的卡死**：對 `0x0012` 做 OTA 時 master 完全唔應（USB 仍枚舉、0 bytes log、
`status` 冇回），要用 USJ RTS 重置才返（`rst=11`）。重試同一個 OTA 成功但得 7.4 KB/s。
→ 4 Mbps 已經踩到 C firmware 的 RX 邊界，**唔可以當穩定設定**。

**5 Mbps 點解同 MicroPython 差咁遠**：MicroPython 係「1 KB 幀、單向 stream」；C firmware
係「4 KB 幀 → uart0 PUSH（4×256 slot、budget 8）→ parser 4,128 B → USB 轉寄」。
5 Mbps 下一幀 4 KB 只 6.5 ms，PUSH 路徑追唔上 → 掉幀／重送 → 反而慢 3–4 倍。

**加大 chunk／region（臨時做法）結果**：唔可行／冇用。

- OTA 的 chunk 上限係 **4,096**（BEGIN 回的 `caps max_chunk=4096`，ota.py 會 clamp）。
- FILE `--chunk 8160` 直接 `err_write_fail`（裝置端 FILE_CHUNK 上限 4,096）。
- `uart0 rx.region` 由 4,128 加到 8,256：FILE／OTA 冇改善 → 已還原 4,128。
- 所以「更大 chunk」要改 firmware 先有意義；現階段 4 KB 已經係上限。

**廣播／碰撞**（`nc4_identify.py --rounds 5`，4 塊同時回）：4 個節點 2 輪搵齊、
重複回覆 4 個（去重）、**冇漏**；1 個 master ＋ 3 個 slave 的 jitter/backoff 正常。

**定案**：四塊統一 **3 Mbps**（RTT Master 4.9 ms、Slave 7.9–8.1 ms；OTA 44.9 KB/s、
每塊 ~20 s）。新 project preset 已改 3 Mbps。master `uart0` 最後一次 OTA 後
236 幀／732,837 B／`drops=0`。

**未做**：4 Mbps 的卡死根因（RX 路徑／轉寄鎖？）；更大 chunk 要改 firmware caps；
並行 OTA（半雙工一定串行）。

### 7.581 2026-12-05（baud 慣例定案：config 決定，預設 9600／一般 115200；提速係手動技巧）

**用家定案**：波特率一律**由 config 決定**（`hardware.json` 的 `UART.list[].baudrate`），
同 NC4 協議無關。慣例：**冇寫 = 9600（真正預設）** → **一般部署 115200** →
特殊情況（大批傳輸前）**用戶手動調高**，完成後改返。mp 的 `0x1403–0x1408 SPEED_*`
**唔遷移**（嗰個係實驗指令，唔係協議功能）。

**改動**

- `nc_cfg_load.c`：UART `baudrate` 缺席時的預設 **115200 → 9600**（警告文字同步更新）；
  host test `cfgstruct_test` 對應改成 9600。
- `ports/project/S3/ESP32-S3-SuperMini-SP485/data/config/hardware.json`：預設 baud
  **3 Mbps → 115200**（註解寫明慣例＋手動提速）。
- 四塊板（Master 0001＋Slave 0011/0012/0013）嘅 live `hardware.json` 全部改回
  **115200** 並重開機；`status sys` 四塊都答（cid／up 正常）。
- `docs/01_protocol/command-matrix.md`：P1 由「遷移 SPEED_*」改成「非協議，唔遷移」；
  下一步改為 P0（配對）→ P2（file／ota 補齊）。
- project README／lab README 的 baud 段落改成慣例＋提速技巧（3 Mbps 上限、4 Mbps 邊緣、5 Mbps 掉幀）。

**影響**：115200 下 OTA 會慢（線速 11.5 KB/s，712 KB 約 80 s／塊）；要大批傳輸就
先手動改 3 Mbps（44.9 KB/s，~20 s／塊），做完改返 115200。

**未做**：P0 配對語意（master_mac／role／pair_claimed／`status node`）。

### 7.582 2026-12-05（手動提速流程驗證：41.7 s 上 3 Mbps、OTA 44.9 KB/s、39.8 s 回落）

**做法**：新增 `modules/lab/sp485_lab/baud.py`（改四塊的 `hardware.json` baudrate，
Slave 先、Master 最後，逐塊驗證）。流程：115200 → 3 Mbps → OTA → 115200。

| 步驟 | 數值 |
|---|---|
| 115200→3 Mbps（4 塊） | **26.4 s**（初次 41.7 s 係工具 2.5 s settle 造成，已修） |
| 3 Mbps→115200 | **24.8 s** |
| OTA 712 KB @3 Mbps | **15.8 s WRITE／44.9 KB/s**（總 20.0 s） |
| OTA 712 KB @115200 | **78.7 s WRITE／9.0 KB/s**（總 84.8 s） |
| RTT @3 Mbps | Master 4.0 ms、Slave 7.8–8.3 ms |

**成本效益**：切換雙程 ~51 s；1 塊邊際（84.8 vs 71），2 塊以上值，4 塊 339 s vs 131 s。
**結論**：baud 提速維持「手動技巧」，唔入協議；多塊／大批傳輸前用 `baud.py` 一次過切。

**未做**：P0 配對語意（master_mac／role／pair_claimed／`status node`）。

### 7.583 2026-12-05（反省＋更正：切換時間、並行 OTA、USB 上限）

**1）切換時間我之前量錯**：41.7 s／39.8 s 主要係 `nc4_file.py` 每次開埠硬睡 **2.5 s**
（每次 get／put 各一次）。加 `--settle` 選項（預設不變 2.5 s，批量工具用 0.5 s）＋
GET/PUT 各重試 3 次之後，四塊切換實測 **26.4 s（上）／24.8 s（落）** ≈ 每塊 6 s：
get＋put 設定 ~1.5 s、reboot ~1 s、驗證 ~1 s，另加 identify ~4 s。
要 1–2 s／塊，就要 **runtime 改 baud（唔 reboot、唔寫檔）**——呢個唔屬 NC4 協議，
同「手動提速」同一定位（將來可以喺 firmware 用非協議入口做，例如 UI／console）。

**2）並行 OTA 唔通（實測）**：3 塊 Slave 同時 OTA（3 Mbps）→ 1 塊成功（22 s）、
另外 2 塊 0.6 s／2.6 s 失敗；單獨重跑即刻成功。原因唔係帶寬，係**分唔到 ACK**：
- Slave 回覆的 ADDR 一律係 master `0x0001`（`master_cid`），而 Master 又將 uart0 所有幀
  原樣轉 USB → 三個 OTA 工具都收到所有 ACK；
- `OTA_ACK(0x2204)` payload 只有 `offset`＋`written`，**冇 sender cid／session id**，
  主機無從分辨邊個 ACK 屬於邊塊；
- 半雙工總線亦冇真正並行空間。
  要並行就要改協議（ACK 帶 sender／session）或者 Master 做 hub 分揀——今日做唔到，
  所以 **OTA 仍然係逐塊序列**。

**3）真正上限係 Master 的 USB，唔係 UART，亦唔係 flash**：
- OTA **直上 Master**（USB→flash，唔經 UART）：**12.2 s／58.4 KB/s**。
- 經橋接：3 Mbps 44.9、4.5 Mbps 47.3 → 再加 baud 只會貼近 USB 上限。
- 所以「實際速度限制在寫入」呢點要修正：**寫入（flash）≥58 KB/s，唔係瓶頸**；
  瓶頸係 USJ 那條 USB（歷史量測 ~55 KB/s）＋轉寄的固定成本。
- 推論：就算 UART 可以再快，OTA 最多 ~58 KB/s；3 Mbps 已經用到 77%。

**4）成本效益（用實測重算）**：切換雙程 51 s；1 塊 84.8 vs 71 s（邊際）；
4 塊 339 s vs 131 s（抵）。若將來有 1–2 s 的 runtime 切換，任何情況都值得。

**未做**：P0 配對語意。
**未做**：另外 2 塊 Slave（`0x0012`／`0x0013`）未接；4 塊同時在線的總線壓力／碰撞測試。

### 7.584 2026-12-04（新板 Waveshare ESP32-P4-NANO：有線 5.9／Wi-Fi 2.33 MB/s，C6 舊 firmware 要先 patch staging）

**新板**：`ports/hardware/P4/ESP32-P4-NANO/` ＋同名 project。P4 **rev v1.3（pre-rev3）**、
16 MB flash、32 MB HEX PSRAM、IP101 100M、板載 **ESP32-C6-MINI**（ESP-Hosted／SDIO）。
腳位：ETH MDC 31／MDIO 52／REF_CLK 50／RST 51；C6 SDIO 18／19／14–17＋RESET 54
（build-time `CONFIG_ESP_HOSTED_P4_DEV_BOARD_FUNC_BOARD`）；UART0 37/38（CH343）。
`board.py check` 0 errors（1 warn：冇 driver.json，因為冇燈鏈）。

**上板**：`--tests --tests-ids=0,2` 1,199,632 B、`--full` 首次燒錄（CH343 自動 reset）→
B01–B11 全 ok、ETH 100M full／DHCP `.242`、C6 `Card init success`、Wi-Fi 連上 `.170`
（AP RSSI −29）。NC4 over ETH（6000）／Wi-Fi（6001）都通。

**Wi-Fi 卡死與 workaround**：出廠 C6 `coprocessor=0.0.0`（host 3.1.0、冇 SDIO SW_AGGR、
冇 SDIO_MODE TLV）；第一次 8K×500 就 `SDIO RX read (2048/5120) exceeds staging target
(1536)`，資料路徑停擺、連 ETH 控制都死（兩條 line 都在 decode1）。主機側把 legacy CP 的
RX staging target 強制 16 KB（2 slots＝32 KB DMA；per-frame 仍 1536）後回復正常；
代價 internal heap 274 KB→207 KB。可重現 patch：
`modules/lab/p4_nano_net_lab/patch_hosted_staging.py`。**正式修法**：更新 C6 slave firmware。

**實測**（主機 Mac 走 Wi-Fi，ETH 一個無線 hop、Wi-Fi 兩個 hop；絕對值受主機空口限制）：

| | ETH | Wi-Fi |
|---|---:|---:|
| 裸 TCP 4 MB | 5.98 MB/s | 2.22 MB/s（3 reps） |
| NC4 8 KB×500、32.8 KB | 5.72–5.86 MB/s | 2.33 MB/s（5 reps 中位） |
| 跑滿所需 RX | 32–49 KB（49.2K＝5.90） | 14–20 KB（14.3K＝2.29、20.5K＝2.30） |
| 開始崩 | 14.3K→3.57、10.3K→0.97 | 11.3K→1.81；ring 8,205（8K 幀）→0.076、掉 483/500 |

**追加（Mac 切到 5 GHz／80 MHz／1200 Mbps）**：raw ETH **7.2–7.8**、Wi-Fi **2.7–3.2**；
Wi-Fi 關閉時 ETH NC4 **7.3–7.5**（32.8K）、49.2K 7.85、65.6K 7.95。→ **Mac 唔係瓶頸**；
NANO 係 **100M** IP101，而且 esp_hosted／Wi-Fi stack 食 ~1.5 MB/s ETH 吞吐。
C6 更新（舊 CP 唔支援 V2 OTA，要經 P2 UART 燒）教學：
[`docs/02_guides/p4-nano-c6-flash.md`](../02_guides/p4-nano-c6-flash.md)。

**結論**：Wi-Fi 慢 ~2.5×，**不需要** 48 KB；14–20 KB 已到頂。P4 有 PSRAM，最簡單兩條都
保留預設 32.8 KB；要省就 Wi-Fi 20.5 KB（region 12,320／4,115×2）、ETH 32–49 KB 分開設。
S3 的 32.8 KB 是 S3 自己（native Wi-Fi／無 PSRAM）的取捨，不是 P4 Wi-Fi 的必須。
完整數據／限制：[`p4-nano-net-2026-12-04.md`](../03_notes/p4-nano-net-2026-12-04.md)；
板子：[`ports/hardware/P4/ESP32-P4-NANO/README.md`](../../ports/hardware/P4/ESP32-P4-NANO/README.md)。

**未做**：主機改有線重測 ETH 真正上限；更新 C6 slave fw（教學已寫）；
USB OTG（HS 49/50 與 ETH REF_CLK 50 衝突，FS 26/27 未核對）；TF 卡；雙向同時；>8K 幀。

### 7.585 2026-12-05（S3：nc_hw 有幾多用幾多＋Wi-Fi runtime 閘；Wi-Fi 成本與 PSRAM 頻寬實測）

**改動**

1. **`nc_hw` 動態化**（`components/sys/hw/nc_hw.c`）：`s_res[32]`（552 B/格）→ 一個 owner 一個
   node（32 B＋`2×snap_max`）；`s_claim[64]`（56 B/條）→ 開機倍增、B08 `nc_hw_freeze()` 收縮並關閘；
   名字只存指標。API：`nc_hw_init(claim_cap)`／`nc_hw_register(name, snap_max)`／`nc_hw_freeze()`。
2. **net-lines Wi-Fi runtime 閘**（`components/bus/bus_net/nc_net_lines.*`）：`nc_net_lines_wifi_ready()`；
   編譯咗 Wi-Fi 但 `enable=0`／init 失敗 → `start` 跳過 wifi 線（以前會喺冇 lwIP 時 bind → assert → boot loop）。

**量測（N16R8 16 MB／8 MB octal、IDF v6.1.1）**

| 項目 | 數字 |
|---|---|
| `.bss`（N16R8／SuperMini Textkit） | 95,344→**74,112**／110,176→**88,944**（**−21,232**） |
| 上板 `h_int`（改前→改後，up 4 s） | 227,907 → **248,903**（**+20,996**）；runtime 實付 ~236 B |
| Wi-Fi 靜態（編入、`enable=0`） | 190,091（−58,812） |
| Wi-Fi 連線、閒置 | **101,415–101,687**（runtime −88,676） |
| Wi-Fi 連線 | `MT3600BE` ch6 40 MHz、`192.168.8.194`、RSSI −7～−29 |
| NC4 over Wi-Fi TCP RTT ×100 | p50 **7.54**／p95 19.28／max 26.91 ms；pipelined 500 條 195.8 req/s |
| 命令路徑 bulk | 1 KB 158–207 fps（0.16–0.21 MB/s）／4 KB 86 fps／8 KB 0.30–0.35 MB/s |
| `status mem` 放置 | Wi-Fi 三線＋回覆幀 **全 PSRAM**（82,050＋5,230）；internal 只 usb 4,128／uart 1,024／nctx 1,280 |
| 細 buffer 實驗（4 KB region＋2×2 KB） | buf total 94,736→**32,206**（全 PSRAM）；RTT 7.16 ms、bulk 207 fps（唔變差） |
| SRAM vs PSRAM（`mem:"sram"` tcp1） | RTT 7.23 ms（≈）；bulk **245 fps（+18%）**；代價 8,484 B internal |
| PSRAM 頻寬（0xF01C／0xF01D） | memset **34**／read **40**／copy **22** MB/s；整幀 13、8 KB 分塊 17；raw 上限 160 |

**限制**：今日全部係命令路徑（decode 綁死），純流量要 `0xF040`；tests＋Wi-Fi 會撞死（lab ESP-NOW boot
hook＋tests 76 KB 靜態 → `h_int 8,027`、STA 連不上；同映像唔編 Wi-Fi 有 170,263）。`make.py flash`
唔帶 `--tests` 會靜靜重編 release（builder 已註明）。一次 8 KB flood 卡住連線後 `h_int` 跌到 44.2 KB
並維持、重啟回復，重跑冇重現（疑 lwIP pbuf／`TCP_WND=65,535`）。

完整數據／推導／預算：[`s3-wifi-budget-2026-12-05.md`](../03_notes/s3-wifi-budget-2026-12-05.md)。

### 7.586 2026-12-05（合併後清理：S3 Wi-Fi double-init 修正留低，debug scaffold 移除；NC4 恢復）

**背景**：`7cda49f`（merge s3-wifi-fix）把另一條線併入 main，帶來真修正與 debug scaffold 兩樣東西：
- 真修正：lab ESP-NOW boot 停用（B07 搶先 init Wi-Fi → B10 double-init）、`nc_wifi.c` 的
  `s_inited` guard、`esp_wifi_init()` 移到 `esp_netif_create_default_wifi_*()` 之前、
  net lines／Wi-Fi 搬 B10（USB/log 之後，crash 不再靜默）、N16R8 project 預設 `CONFIG_NETCORE_WIFI=y`。
- 但同時留低：`wifi_mode_probe()`×14＋每階段 raw `jtag_write("B01"…"B11")`、`wifi_event_cb`
  直接寫 USJ FIFO（`EVT base=.. id=..`）、`app_main` 的 `S0` raw print；又把「net lines 先 carve、
  Wi-Fi 後」次序反轉；project `sdkconfig.defaults` 寫了 8 個硬體事實（`board.py check` 8 錯誤 → build 擋死）。

**後果**：N16R8（USJ console）NC4 `usb0` 完全冇回覆——raw USJ TX 同 NC4 回覆（同一條 USJ）互相穿插；
`jtag_write` 每階段 200 ms deadline 亦拖慢 boot。

**清理**
1. 移除全部 debug scaffold（`wifi_mode_probe`／每階段 `jtag_write("Bxx")`／`S0`／`EVT` raw／
   `init 前後` log）。**保留** `ph_usb` 的 USJ PHY mux 修正（RTCCNTL 在 RTC domain、軟重啟不清，
   2026-11-13 實測過，係真修正）。
2. B10 次序還原：`nc_net_lines_declare()` → `nc_wifi_boot()` → `nc_net_lines_wifi_ready()`；
   搬 B10 的目的（crash 時 USB/log 已起）保留。
3. `ports/project/S3/ESP32-S3-N16R8/sdkconfig.defaults` 只留 `CONFIG_NETCORE_WIFI=y`＋
   `CONFIG_ESP_WIFI_REMOTE_ENABLED=n`；硬體事實交返 `ports/hardware/`。`board.py check` **0 error**。

**驗證（N16R8、IDF v6.1.1、`--fresh`）**

| 檢查 | 結果 |
|---|---|
| NC4 over USB | `status sys` 正常；`h_int 101,551`、`h_ps 8,288,400` |
| NC4 over Wi-Fi TCP | **30/30**，RTT p50 **7.31 ms** |
| Wi-Fi | 連上 `MT3600BE`（RSSI −14）、IP `192.168.8.194` |
| boot log | 乾淨（冇 raw `B0x`／`EVT`／`W[...]`） |
| build／host test | 1.2 MB ✔／全綠 |

**環境注意**：另一條線改過 IDF 本體 `components/esp_wifi/remote/Kconfig.remote`
（`ESP_WIFI_REMOTE_IN_IDF` default y→n）。repo 層已用 `CONFIG_ESP_WIFI_REMOTE_ENABLED=n` 擋住，
建議還原 IDF 那個改動，避免影響同一部機的其他 IDF 專案。

### 7.587 2026-12-05（Display M1：通用 SPI／QSPI 驅動＋ST7789＋LVGL 首次上板；Control-Panel-F）

**背景**：用家正式建立 Control-Panel-F 項目，兩件未跑通的事：LVGL UI 同 SPI 顯示。今輪完成 **M1**：
驅動＋面板＋LVGL＋上板；UI 設計系統 v1 已在前一步落地（`ui_design/`，commit `45d2b3c`）。

**架構（四層，driver 唔綁 LCD）**
- `driver/drv_spi`：通用 bus（1/2/4/8 data 由 `wiring.SPI.list[].GPIO.data[]` 自動）＋device（CS／DC）；
  `nc_spi_dev_cmd()`（cmd＋params）／`nc_spi_dev_frame()`（RAMWR＋像素，自動分 chunk≤32 KB）；
  線寬協議自動：1-lane＋DC＝4-wire；2/4/8-lane 冇 DC＝QSPI（`0x02`／`0x32`＋24-bit addr）。
  舊 `nc_spi_drv_*` 留作 LED 後端相容層。
- `driver/drv_tft`：panel-agnostic；`nc_tft_drv_*`（install／init／window／draw_bitmap）＋
  `nc_tft_panel.c` 的 ST7789 variant 0–3 表（照舊專案真機值）。
- `components/display/display_task`：LVGL 9.6.0（managed component，只有 `display:true` 的 project
  才 fetch／編）；partial 40 行 ×2 internal DMA buffer；RGB565 BE swap；5 ms 節拍；`NC_TASK_AUTO_REG`。
- 配置：`wiring.TFT`（腳位）／`driver.json:TFT`（profile／尺寸／rotation）／`project.json display:true`
  （CMake gate `NC_DISPLAY`）／`ports/_panels/ST7789.json`（硬體事實，board.py 驗證）。
  TFT 四支腳由 `PIN.list` 搬去 `TFT.GPIO`，B04 claim owner=`display`。

**驗證（Control-Panel-F、IDF v6.1.1、macOS）**

環境：`fw=5740c76`（image app `cc73618d`）、`idf=v6.1.1-dirty`（本機 IDF 本體有前次留下的 Kconfig 改動，見 §7.586）、board MAC `68:ee:8f:41:98:30`。

| 閘門 | 結果 |
|---|---|
| build | ✔ **1.1 MB**（0x110010，+380 KB vs 716 KB 純 NC4）、0 warning |
| host test | ✔ 全綠（33 支；新增 `panel_test` 15 項＋`cfgstruct_test` TFT 7 組） |
| 面板 init | `drv_tft: init 完成：variant 0、invert 0、UI 320x240` |
| 顯示就緒 | `display: 顯示就緒：ST7789 320x240、LVGL partial 40 行、double buffer 25600 B` |
| `status display` | `en=1 profile=ST7789 320x240 rot=90 madctl=0x60 qspi=0 draws=363 px=1,096,488 fail=0 flush_fail=0` |
| `status cfg.act` | `run_en=5 run="pin,sdio,spi,tft,usb"`、`match=1` |
| 45 s soak（console） | 0 panic／0 WDT；`ui: fps 197 draws 300 px 913,104 flush_fail 0` 連續 |
| 資源 | static bss 173,760 B（含 LVGL pool 96 KB＋draw buffer 2×25.6 KB）、data 39,691 B；
  display task stack 6,144 B（HWM 1,740 B）、core1、prio 5；開機 internal heap 89,403 B |
| 未驗 | 畫面顏色／方向（要人眼）、QSPI 面板（冇硬件）、async flush（M1b）、旋鈕輸入（M2） |

**今輪踩過／修正的坑**
1. `display_task` 要 `WHOLE_ARCHIVE`：任務 constructor 自我登記，冇 WHOLE_ARCHIVE 會被 linker 丟掉
   （image size 唔變，第一次就中）。
2. `drv_tft` 公開標頭用 `nc_spi_bus_cfg_t` → CMake 要 `REQUIRES drv_spi`（PRIV 唔 propagate）。
3. S3 `uint8_t rotation` 同 270 比較／switch case 270 → `-Werror` type-limits；先轉 int。
4. `lv_obj_remove_flag`／`lv_obj_set_flag` 在 LVGL 9.6 deprecated → 用 `lv_obj_set_scrollable()`。
5. 上板流程：esptool flash 完 USJ 會停 download mode（`boot:0x3 DOWNLOAD`）→ 一定要
   `--after watchdog-reset`；`NC4` 廣播 STATUS 預設 DROP → 要 `--addr 0x9830` 單播。
6. `fs_format` 重 seed（換 project／舊 `/data`）後 display 任務才由 tasks.json 以 level=4 起。

**文件**：[`tft-display.md`](../03_notes/tft-display.md)（設計全文）、
[`driver-config.md`](driver-config.md) §2.5（設定章）、
[`display-lvgl-plan.md`](display-lvgl-plan.md)（M1b／M2／M3 分期）。

### 7.588 2026-12-06（Display M2：JSON UI runtime＋FAT 熱載入＋真機中文字型；設計↔C 正式分離）

**背景**：M1（§7.587）只係英文 demo 頁；用家定案「設計↔代碼分離」路線（JSON spec＋具名 action／binding）。
今輪把 `ui_design/` 變成**真 source of truth**：firmware 只做解釋器，改版面／文字／顏色**唔使 rebuild**。

**實作**
- `components/display/display_task/nc_ui_spec.c`：spec v1 → LVGL 9.6。
  widget：screen／obj／label／icon／switch／bar／arc／button；style token（theme colors／radii／字級／focus）；
  bind text（單 key 或 `{fmt,args}` + `state:` 前綴）／checked／value；on_change／on_press → 具名 action；
  nav 焦點外框；`update.every` 套 bindings 節流；未知 type／token／key／action 大聲報錯（唔靜默）。
- `nc_ui_data.c`：10 個 binding key（fw／idf／heap／uptime／frame_ms／dev.id／dev.mac／wifi enable／ssid／hostname；
  network.json 未型別化，UI runtime 自己讀 `/data/config/network.json`）＋3 個 action（`wifi.toggle` 示範、
  `ui.reload` 熱載入、`page.enter` M3 預留）。
- 設計資料：`ui_design/{theme,icons,pages}.json`＋兩顆真機 `.bin` 字型以 **binary EMBED** 入 firmware；
  FAT `/data/ui/page.json` 有就用（**每秒 stat mtime 自動熱載入**），否則內嵌版（新板一定有畫面）。
- status：`status display` 加 `ui{spec,src,page,widgets,bind,reloads,errors,events}`。

**驗證（Control-Panel-F、IDF v6.1.1、macOS；fw `f5418c3`、app `98a405e3`）**

| 閘門 | 結果 |
|---|---|
| build | ✔ **1.31 MB**（0x14fa70 ＝ 1,376,880 B；M1 1,115,120 → +261,760 B，主要係兩顆字型）、0 warning |
| boot | B08 594 ms（面板 init＋LVGL＋2 顆 binfont 解析＋JSON UI）；boot 摘要全 ok |
| 字型 | `binfont zh：138,720 B → line 19`、`icon：8,436 B → line 18`（真機 zh_hant_16／icons_16） |
| theme／icons | `theme：13 色／3 radius／4 字級／focus 3+3`、`icons：29 個` |
| spec 載入 | `page settings（embed）：7 widgets、6 bindings、1 nav、update 20 tick、errors 0` |
| **熱載入** | 上傳 5,390 B `/ui/page.json` → `ui.src=embed reloads=0` **→ `src=fat reloads=1 errors=0`**（1 s 內）；刪檔＋reboot 回復 `src=embed` |
| 資源 | static bss **87,456 B**（改 CLIB malloc，冇 96 KB LVGL pool）、data 39,691；
  `h_int 123,631`、PSRAM free 8,242,940（font glyph buffer ~100 KB 落 PSRAM）；
  display task HWM **1,544/6,144**、main **2,116/8,192** |
| 穩定度 | reboot 後 up_s 42→53、`rst=3`（software reset）、draws/fail 穩定；冇 panic／WDT |

**今輪踩過／修正的坑**
1. **main task 3,072 B 爆棧**：display on_start（LVGL＋binfont 解析＋cJSON）喺 main task 跑，
   3 次 panic → boot guard 入安全模式（`安全模式：跳過 display`）。修：project
   `CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192`（3,072→8,192；AGENTS 故障表同類）。
2. **LVGL builtin malloc pool（96 KB）唔夠放 zh glyph bitmap（~100 KB）** → heap 花式崩（TLSF walk）。
   修：LVGL 改 `LV_USE_CLIB_MALLOC`（大 alloc 由 PSRAM 承接）、binfont 靜態載入；
   代價：PSRAM 用 ~129 KB（font），static bss 反而 −86 KB。
3. **binfont from buffer 要 `LV_USE_FS_MEMFS`**（`LV_FS_MEMFS_LETTER=77`）。
4. **FILE 指令係 store-relative**：`/data/ui/page.json` 會變 `/data/data/ui/page.json`；
   正確係 `/ui/page.json`（文件已改正）。
5. 設計 key 用 `state:` 前綴、runtime 用裸 key（`sys.fw`）→ runtime 已 strip。

**未做**：多頁導覽＋旋鈕輸入（M3，`page.enter`／nav 輸入）、`items` 型 binding、
theme／icons／字型熱載入（現時開機讀；`ui.reload` 只重載 page）、7 頁舊 UI 移植。
文件：[`ui-design.md`](../02_guides/ui-design.md)（5 步＋runtime 章）、`ui_design/README.md`。

### 7.589 2026-12-06（Display R1：面板 descriptor 文件化＋`display_renderer` 統一總線；drv_tft 退役）

**背景**：用家定案——面板型號差異只有**初始化指令／顯示指令／模式設定**三類，全部可以用文件表達；
再加一層**渲染器**，所有總線（SPI／QSPI／I80／RGB…）都由它顯示。計劃：
[`panel-descriptor-plan.md`](panel-descriptor-plan.md)。

**實作（新增 `components/display/display_renderer`；移除 `driver/drv_tft`）**
- **panel descriptor v1**：`ports/_panels/ST7789.json`（1,692 B minified）——
  `transport`（spi/i80/rgb/dsi、lanes、dc、QSPI opcode）、`panel`（raw w/h、offset、rotation、
  color order、invert、color_format、init_variant、背光極性）、`madctl`／`colmod` 對照、
  `regs`（CASET/RASET/RAMWR/MADCTL/COLMOD/INV/DISPON…）、`init` 有序列
  （cmd／variant／inv／delay 四種 op；madctl／colmod 值由模式計）、`variants 1–3`、`display.xy_bytes`。
- **工具**：`tools/panel_check.py`（schema／數值／命令可解析／參數長度／腳位唔准出現，
  run_all gate）、`tools/panel_pack.py`（build 時打包成 `nc_panels_gen.c` 內嵌，
  `target_add_binary_data` 以外的新做法；加型號＝加 JSON）。
- **renderer**：`nc_renderer.c`（install／init／set_window／write_pixels／draw_bitmap／背光／統計；
  descriptor↔backend 交叉核對 transport／lanes／dc，唔配就拒絕）、`nc_renderer_panel.c`
  （純 cJSON parser，host test 可編）、`bus_spi.c`（SPI／QSPI backend 包 `nc_spi_bus`）、
  `nc_render_bus.h`（backend 契約：cmd／write_pixels／lanes／has_dc）。
- **FAT 覆蓋**：`/data/panels/<ID>.json` 優先（壞檔 fallback 內嵌＋大聲 log）；`src` 記 `fat`／`embed`。
- **display_task**：改為「SPI backend → renderer → LVGL」；色彩格式轉換（LE→BE）搬入 renderer；
  `status display` 改 key：`panel`／`src`／`fmt`（新增），保留 w/h/rot/madctl/qspi/draws/fail/ui。
- **測試**：`panel_test` 重寫成「pack 表＋JSON→struct＋ST7789 真值＋負面案例」24 項全 PASS；
  run_all 加 `panel_check` gate（33 支不變）。

**驗證（Control-Panel-F、fw `75d1452`／app `36ba0d94`；board config 未改）**

| 閘門 | 結果 |
|---|---|
| build | ✔ **1,384,336 B（1.32 MB）**、0 warning（vs M2 1,376,880，+7,456 B：renderer 邏輯＋1.7 KB descriptor − drv_tft 表） |
| host | `panel_test 24/24`；`panel_check PASS`；run_all 全通過（當時 33 支） |
| boot | `bus_spi: SPI backend 就緒（1 線）` → `renderer: panel ST7789 來自內嵌 pack（1692 B）` → `raw 240x320、rotation 90、UI 320x240、MADCTL 0x60、fmt 1` → `init 完成 variant 0`；B08 **601.82 ms**；main HWM post-boot **2,084／8,192** |
| status | `en=1 panel=ST7789 src=embed w=320 h=240 rot=90 madctl=96 fmt=1 qspi=0 draws=6 px=76800 fail=0`；`ui spec=1 page=settings 7 widgets 6 bind errors=0` |
| **FAT 覆蓋** | 上傳 3,471 B `/panels/ST7789.json`（改 `color_format`=RGB565_LE）→ reboot：`src=fat`、**`fmt` 1→0**（同一 firmware，行為由檔案決定）；刪檔＋reboot → `src=embed`、`fmt=1`、`draws=6 fail=0` |
| 資源 | static bss **90,304 B**（+2,848：renderer/core＋pack 表）、data 39,691、heap ~120.6 KB |
| 穩定 | 多次 reboot：`draws=6`、`fail=0`、UI spec errors=0、冇 panic／WDT |

**設計取捨（已寫入文件）**
1. **descriptor vs board config**：`driver.json:TFT.rotation/color_order/invert/init_variant` 係 board override
   （同一面板唔同外殼方向）；descriptor 係型號預設。FAT 測試改 rotation 冇效係預期（被 board override），
   改 `color_format` 才見到（冇 board 欄位）——已寫入 `tft-display.md`／`_panels/README.md`。
2. **面板唔可以喺 descriptor 寫腳位**：`panel_check` 直接擋；腳位永遠 `wiring.json`。
3. **backlight_active 放 descriptor**（面板／背光驅動極性係面板事實）；RST／BL GPIO 由 renderer 管。

**踩過的坑**
- CMake component build 有 **script mode**（`component_get_requirements`），`file(GLOB CONFIGURE_DEPENDS)`
  喺 script mode 會 fatal → 要 `if(CMAKE_SCRIPT_MODE_FILE)` 分開。
- `nc_renderer_panel.c` 用 `strtol` 要 `#include <stdlib.h>`（host `-Werror` 直接擋）。
- parser struct 漏咗 `madctl_rot`／`bgr_bit`／`colmod_*` 欄位（header 補回）。
- C 字串內 JSON 引號寫法：`\\"` 會爆 syntax，正確係 `\"`。
- 新 panel pack 用 **generated source**（`nc_panels_gen.c`）唔用 `target_add_binary_data`：
  未知檔名嘅符號名唔 predictable；packer 生成 C 表可以「加 JSON＝加型號」。

**未做**：I80 backend（R2，契約已預留 `NC_RENDER_BUS_I80`）、RGB／DSI（R3）、read-ID 自動選型號
（本板 MISO 冇接）、descriptor 熱載入（現時開機讀）、offset／QSPI 硬件實測、舊專案 9 個控制器表移植。
文件：[`panel-descriptor-plan.md`](panel-descriptor-plan.md)、[`tft-display.md`](../03_notes/tft-display.md)、
[`driver-config.md`](../02_guides/driver-config.md) §2.5、`ports/_panels/README.md`。

### 7.590 2026-12-06（Display R1b：renderer 總線無關性 host 驗證——mock backend／mock HAL 50 項）

**背景**：R1（§7.589）只喺真機驗 SPI；但目標②係「所有總線經同一個 renderer」。喺 I80 硬件未到之前，
     先要證明 renderer **唔依賴 SPI 特性**，否則之後加 backend 只係「似係」通用。做法：host test 用
     mock backend（實作 `nc_render_bus_ops_t`）＋mock HAL（GPIO／delay stub）直接跑**真**
     `nc_renderer.c`＋parser＋descriptor pack，逐條核對面板命令。

**實作**
- `tools/hosttest/renderer_test/`：
  - `main.c`：mock bus 記錄 cmd／params／pixels；50 項檢查。
  - `stubs/`：`esp_err.h`／`esp_log.h`／`driver/gpio.h`／`freertos/FreeRTOS.h`／`freertos/task.h`＋
    `hals.c`（gpio_set_level／vTaskDelay 記帳）。
  - `run.sh`：先 `panel_check`＋`panel_pack`，再編真 renderer／parser／pack 表＋cJSON；`-Wall -Wextra -Werror`。
- run_all 加 `renderer_test`（**34 支**）。

**驗證（50/50 PASS）**
| 類別 | 驗咩 |
|---|---|
| install／getters | panel id／src=embed、view 320×240（rotation 90）、MADCTL 0x60、fmt=RGB565_BE、qspi=false |
| init 序列 | SLPOUT 0x11、MADCTL 0x36=0x60、COLMOD 0x3A=0x55、inversion（invert=0 → 0x20、冇 0x21）、DISPON 0x29、全屏 CASET 0..319／RASET 0..239 |
| GPIO／delay | RST pin13 最後 high、BL pin10=active(1)、有 GPIO 動作、delay 累計 ≥270 ms |
| 模式 override | rotation 0 → view 240×320、MADCTL 0x00；BGR → 0x68（0x60|0x08）；init_variant=1 → 展開 0xB2 5 B／B7／BB／C0／C2／C3／C4／C6／D0；invert=1 → 0x21 |
| draw | 2×2 @(2,3)：CASET 2..3、RASET 3..4、RAMWR 0x2C＋8 B、**LE→BE swap**（0x12,0x34→0x34,0x12）、draws=1／pixels=4、fail=0、越界拒絕 |
| 交叉核對 | QSPI mock（4 lanes／冇 DC）vs 1-line descriptor → **拒絕**；lanes 唔配 → 拒絕；一致才 install |

**意義**：renderer 對總線嘅唯一假設＝`nc_render_bus_ops_t` 契約（cmd／write_pixels／lanes／has_dc）；
     SPI 只係其中一個 backend。下一次加 I80 backend 只要實作同一契約＋descriptor `transport.kind=i80`，
     唔使改 renderer／display_task／LVGL。

**踩過的坑**：`nc_renderer.c` 用 `malloc` 但漏 `<stdlib.h>`（host `-Werror` 直接擋；firmware 靠 transitive
     include 冇事，證明 host test 有價值）。

### 7.591 2026-12-06（Display R2：I80 backend 接入同一 renderer＋TFT bus_kind config 鏈；真機待 I80 面板）

**背景**：目標②要求「SPI／QSPI／I80 都經同一個 renderer」。R1 只做 SPI；今輪加 I80 backend，
     renderer／display_task／LVGL 一行都唔使改（照 `nc_render_bus_ops_t` 契約）。

**實作**
- **`drv_i80` 面板支援（之前只係 LED lane）**：
  - 新增 `nc_i80_drv_tx_param(lcd_cmd, params, n)`：esp_lcd `tx_param`，同步（等哂 inflight）、
    可 0 param（SLPOUT／DISPON 呢類冇 data phase）；DIRECT 版明確回 false。
  - install 由「hardcode cs=-1、dc_levels 全 0」改成用 cfg 的 `cs_pin`／`cmd_bits`／
    `dc_levels`／`cs_active_high`（LED 既有 caller 冇填＝同以前一樣，無行為變化）。
- **`display_renderer/bus_i80.c`**（公開 `nc_render_i80.h`）：
  - cmd → `tx_param`；pixels → 分 `slot_bytes` chunk 入 DMA 槽，首 chunk `submit_cmd(ramwr)`、
    其後 `submit_cmd(-1)` 純資料，逐 chunk poll `slot_done`（1 s timeout）。
  - ops 帶 `kind=I80`、`lanes=bus_width`、`has_dc=true`；install 驗 8/16-bit、wr/dc/pclk；
    `CONFIG_NETCORE_PIXEL_I80_DIRECT` 明確 NOT_SUPPORTED（LED 直驅版冇面板命令相位）。
- **config 鏈**：`nc_tft_cfg_t` 加 `bus_kind`（`NC_TFT_BUS_SPI`／`NC_TFT_BUS_I80`）；
  `wiring.json:TFT.bus.type` 收 `spi`（index→SPI.list）或 `i80`（index→I80.list，data/wr/dc/freq
  由 I80 段、cs/rst/bl 由 TFT.GPIO）；`cfg_load` 驗 list 存在＋I80 齊 8 data／wr／dc；
  `ncportgen` 生成 `.bus_kind`；`board.py` 驗 i80 wiring；`display_task` 按 bus_kind 揀 backend。
- **descriptor**：新增 `ports/_panels/ST7796.json`（I80 8-bit、320×480；init 由舊 class 搬，
  標明**未實機驗**）。`panel_check` 加 i80 規則（lanes 8/16、dc 必須 true、qspi 忽略 warn）。
- **host tests**：
  - `renderer_test` 加 ST7796 mock-I80：同一 renderer 完成 init（SWRESET／SLPOUT／MADCTL／
    COLMOD／F0／gamma／DISPON）、全屏 CASET/RASET、draw＋BE swap → **71/71**；
    SPI↔I80 descriptor/backend 交叉錯配 → 拒絕。
  - 新 `i80_backend_test`（stub `nc_i80_drv`＋時鐘）：10 B → 4+4+2 chunk、首筆 RAMWR、
    data 內容、tx_param／submit 失敗、DMA timeout、參數驗證 → **22/22**。
  - run_all **35 支全綠**。

**驗證（Control-Panel-F＝SPI，I80 只到 compile／host；fw `3c3cccf`／app `e4635b5c`）**

| 閘門 | 結果 |
|---|---|
| build | ✔ 1,400,592 B（+16,256：drv_i80＋esp_lcd I80 拉入 display project；分區 65% 剩）、0 warning |
| host | cfgstruct 236/236、renderer 71/71、i80_backend 22/22、run_all **35 支** |
| SPI 回歸 | 真機：`en=1 panel=ST7789 src=embed 320×240 rot90 madctl=96 fmt=1`、`draws=6 fail=0`、`ui spec errors=0`、heap 119,067 |
| I80 路徑 | host：descriptor→renderer→backend 全鏈（命令序列／chunk／timeout）；**未上真 I80 面板** |

**未做／下一步**：R3 RGB／DSI backend（P4 等）、read-ID 自動選型號、I80 真機面板驗證
（要有面板＋8/16 data＋WR／DC 接線；屆時只改 `wiring.json:TFT.bus`＋`I80.list`，唔使改 C）、
descriptor 熱載入、舊專案 9 個控制器表移植。

### 7.592 2026-12-06（Display P1：LED 式緩衝管線——LVGL flush 只入環、stage 效果器鏈、renderer 只認 buffer；已上板）

**背景**：用家定案「參考 LED 做法，完全透過緩衝區傳遞，分幾層渲染，renderer 只需要知道傳遞過來的
緩衝，其他處理像效果器一樣處理完傳遞過去」。之前（R1/R2）LVGL flush 係直接 `nc_renderer_draw_bitmap`
同步出 panel，renderer 仲負責 byte swap；今輪改成 buffer 管線。

**實作**
- **`components/display/display_pipeline/`**（新 component）：
  - `nc_disp_q`（純 C）：tile 環——header 32 B（seq／ts／x/y/w/h/stride/fmt/bytes）＋payload
    offset 64；SPSC、嚴格 FIFO、seq 由 1 遞增；環滿唔覆蓋、`begin` 回 NULL；`commit` 發布。
  - `nc_disp_stage`（純 C）：效果器契約——只收 `(frame,payload)`、in-place、唔准 malloc／IO／改幾何；
    builtin `fmt`（RGB565 LE↔BE＋更新 f->fmt）、`brightness`（per-channel LUT，100%=no-op）。
  - `nc_disp_pipeline`（IDF glue）：配置環（3 格 × 12,864 B internal DMA；OOM 先 fallback PSRAM＋log）、
    生產者背壓（200 ms deadline）、stage 逐個計時、帳面（puts／cons／drops／waits／fill／stage_us／out_us）。
- **display_task**：LVGL flush 只 `copy + commit`（另加 fallback：管線建唔到先同步直送，明示 status）；
  新增第二個 loop `display_out`（prio 6、stack 4096）＝消費者 `next → run_stages →
  nc_renderer_submit → release`，commit 用 task notify 叫醒；UI loop（5 ms）同輸出 loop 重疊。
- **renderer**：`nc_renderer_draw_bitmap()` 移除，改 `nc_renderer_submit(const nc_renderer_frame_t*)`
  （buffer＋rect＋format）；**唔再 swap／轉格式**；format 同 panel descriptor 唔配 → `INVALID_ARG`。
- **status display** 加 `pipe{en,slots,payload,puts,cons,drops,waits,fill,stage_us,out_us,fail}`。

**驗證（Control-Panel-F、ST7789；fw `d0d98c1`／app `40022a4c`）**

| 閘門 | 結果 |
|---|---|
| build | ✔ **1,404,832 B**、0 warning |
| host | 新 `disp_pipeline_test 32/32`（環 FIFO／背壓／重入、fmt／brightness／鏈）；`renderer_test 72/72`（submit 語義、格式唔配拒絕）；`i80_backend_test 22/22`；run_all **36 支** |
| 靜態頁 | `pipe.en=1 slots=3 payload=12800；puts=12 cons=12 drops=0 waits=0 fail=0`；`draws=12 px=76800 fail=0`；stage avg **150 µs**／tile、out avg **1,935 µs**／tile |
| 動態頁（FAT 熱載入 uptime binding） | `fps=1`、puts／cons 逐幀同步增加、`drops=0`、ui errors=0（證明 UI 生產／輸出重疊真實運行） |
| 資源 | heap **100,863 B**（LVGL buffer 25.6 KB＋tile ring 38.6 KB）、bss 90,960 B；LVGL partial 20 行 |
| 回歸 | 中文 settings 頁正常；刪 `/ui/page.json`＋reboot 回復 embed；`status` 全 key 正常 |

**踩過的坑**
- 加第二個 loop 只改 `s_loops[]`、漏改 task `.nloops=1` → 只有生產者 loop，環即刻滿、
  真機 log `顯示環滿`；改 `sizeof(s_loops)` 後正常（呢個坑一定要由 status／log 抓，靜態睇 code 好易漏）。
- LVGL partial mode 會 `layer_reshape_draw_buf`（stride = area 寬），所以 flush callback 可以線性 copy；
  之前擔心「area 窄過 display 寬」嘅 stride 問題唔存在。
- renderer 唔再轉格式 → stage 一定要喺 submit 前轉好；renderer 會驗 format，唔配就大聲拒絕。

**未做（P2/P3）**：stage 由 config 揀、γ／dither／invert／overlay 合成、async SPI DMA（DMA 完成才還格）、
full-frame／frame pacing／延遲量測、顯示 render 同 pixel render 共用節奏。
文件：[`display-pipeline.md`](../03_notes/display-pipeline.md)、[`display-pipeline-plan.md`](display-pipeline-plan.md)。

### 7.593 2026-12-06（Display P2-a：效果器庫一次過建齊——11 個 stage＋53 項 host test）

**背景**：用家要去睡，指示「所有你想得到的東西一次建立一次，之後我再思考怎樣組合、怎樣配置」。
今輪把顯示 stage 由 2 個（fmt／brightness）擴充成完整效果庫；**全部 in-place、只食 buffer**，
之後由 config 揀鏈（未做配置）。

**新增 stage（`display_pipeline/nc_disp_stage`）**
| stage | 參數 | 實作 |
|---|---|---|
| `brightness` | percent 0–100 | 每通道 5/6/5 LUT |
| `gamma` | gamma×100（0.2–3.0）、brightness | `pow()` 曲線→LUT |
| `contrast` | percent | 以中點 (16,32,16) 擴張／壓縮 |
| `gain` | r/g/b percent | 每通道增益（tint 亦用此） |
| `posterize` | step（5-bit 單位） | 色階量化 |
| `invert` | — | RGB565 xor，尊重 LE/BE |
| `fill` | RGB565 | 全 tile 填色 |
| `border` | 色／寬／畫面 w,h | 只畫掂到畫面邊緣嘅 tile（tile 局部亦正確） |
| `overlay` | src/w/h/x/y/fmt/alpha | RGB565 alpha 混合＋view-space clip |
| `checksum` | — | 逐 byte 加總＋frames（debug／驗 buffer） |

**驗證**
- `disp_pipeline_test` 由 32 → **53 項全 PASS**：gamma identity／變暗、contrast 0→中灰、gain 50%、
  posterize step8→0xC718、invert（LE/BE）、fill、border 角落／內側、overlay 覆蓋／clip／alpha128、
  checksum sum／frames、fmt→invert 鏈。
- firmware build ✔（+48 B；stage 庫未用嘅由 linker gc 掉）；真機行為不變（仍然 fmt＋brightness100）。
- run_all 仍 36 支（同一支 test 擴充）。

**未做**：config（driver.json `TFT.pipeline` 揀 stage／slots／tile 行數）——下一輪；
overlay 嘅 layer 來源（目前 API 傳 pointer；之後可以接 UI 圖層／OSD）。

### 7.594 2026-12-06（Display P2-b：stage 鏈由 driver.json 配置——FAT 覆蓋＋reboot 即換，真機驗證）

**背景**：用家要去睡：「所有你想得到的東西一次建立，之後我再思考怎樣組合、怎樣配置」。
P2-a 建好 11 個 stage；今輪把「怎樣組合」做成 config：`driver.json:TFT.pipeline`。

**實作**
- `nc_cfg_types`：`nc_cfg_disp_pipeline_t{slots,tile_lines,n_stages,errors,stages[]}`＋
  `nc_disp_stage_kind_t`（fmt／brightness／gamma／contrast／gain／posterize／invert／fill／
  border／checksum），掛在 `nc_tft_dev_cfg_t.pipeline`。
- `nc_cfg_load.apply_dev_tft_pipeline`：parse `pipeline.stages[]`（stage 名＋per-kind 參數），
  未知 stage／超範圍 → `cfg invalid`＋`pipeline.errors`；`slots` 0–6、`tile_lines` 0–24。
- `display_task.build_stage_chain()`：由 config 建 stage pool（LUT 等）；`fmt` target 由 panel
  descriptor 決定（唔准 config 寫）；`border` 用 view 尺寸；缺 config＝預設 `fmt,brightness100`。
  LVGL partial 行數／環格數改用 config（8–24 行、2–6 格），記憶體跟住變。
  `status display.pipe` 加 `lines`／`stages`（名字串）。
- `board.py` 驗 pipeline（stage 名／數值範圍／上限）；cfgstruct_test 加 8 項 pipeline parse 測試。

**真機驗證（Control-Panel-F、ST7789）**
- 預設：`pipe.lines=20 slots=3 stages="fmt,brightness"`、puts=cons=12、drops=0。
- 上傳 FAT `/config/driver.json`（slots 2、tile 16、stages `fmt/brightness80/gamma220/contrast110/checksum`）
  → reboot：`pipe.lines=16 slots=2 stages="fmt,brightness,gamma,contrast,checksum"`、
  puts=cons=15、`waits=4`、`drops=0`、`stage_us≈4.3 ms`、UI `errors=0`。
- 刪 `/config/driver.json`＋reboot → 回復預設 chain／lines20／slots3。
- 含意：效果組合完全係資料；改鏈唔使 rebuild／重燒。

**未做**：overlay 的 layer 來源（現時 API 傳 pointer；之後接 UI 圖層／OSD）；
stage 熱載入（現時 reboot 生效，因為 tile_lines 影響 LVGL buffer 配置）。

### 7.595 2026-12-06（UI 多頁：9 頁設計＋page packer＋多頁 runtime；真機逐頁切換驗證）

**背景**：用家「或許你可以試試八七頁都做齊」。今輪把舊專案 registry 嘅頁面一次過做成
JSON 設計頁（launcher＋8 頁），並把 runtime 由單頁升級做多頁導覽。

**實作**
- **頁面**（`ui_design/pages/`，全部 validator PASS）：
  - `launcher`（8 個功能卡，`{"action":"page.enter","arg":...}`）
  - `settings`（真數據，原有）
  - `control_panel`／`pixel_controller`／`pixel_lab_rgb`／`pixel_lab_apa`／`pixel_lab_pca`／
    `now_setting`／`remote`（設計版；子系統未編 → 頁面老實寫「未啟用（設計版）」，
    用 `pixel.available` 等 key，唔造假數據）
  - 每頁有頭／返回 button（`page.back`）、banner、卡片；320×240 幾何＋字型覆蓋全部 validator PASS。
- **`tools/ui_page_pack.py`**：`project.json pages[]` → `nc_ui_pages_gen.c`（id→JSON 表＋start page）；
  display_task CMake 自動生成（script mode guard）；**加頁＝加 JSON＋project.json 一行**，唔使改 CMake／C。
- **runtime（nc_ui_spec）**：單頁 → 多頁
  - `nc_ui_load_page(id)`：FAT `/data/ui/pages/<id>.json` → 舊 `/data/ui/page.json`（settings 相容）→ 內嵌 pack；
  - 開機頁：FAT `/data/ui/start`（純文字，dev）→ `project.start`；
  - action 支援 arg：`on_press` 可以係 `{"action":"page.enter","arg":"x"}`；`page.enter`／`page.back`
    有 history（8 層）；`nc_ui_exit()` = back；
  - 熱載入：watch 當前頁 FAT 路徑 mtime；`/data/ui/start` 有變 → 1 秒內切頁（dev／自動化用）；
  - `nc_ui_data` 新 key：`ui.page`／`net.links`／`pixel.available`／`now.available`／
    `pca.available`／`remote.available`；action 簽名加 arg。
- **validator**：`on_press/on_change/on_confirm` 接受字串或 `{action,arg}`；`page.enter` arg 要係
  已存在 page（延後到全部 page 載入後驗）；button radius token／preview 修正；缺字修正（設計稿→設計版等）。

**驗證**
- `ui_spec.py check`：**9 page(s)、0 error、0 warning**；baseline 更新；9 頁 PNG preview（真機字型）。
- host：run_all 36 支；cfgstruct 243/243；board/preset gates PASS。
- 真機（fw `902e0ea`／app `8f47a639`）：開機 `page=launcher pages=9 widgets=8 errors=0`；用 FAT `/ui/start` 逐頁切換
  settings／control_panel／pixel_controller／pixel_lab_rgb／pixel_lab_apa／pixel_lab_pca／
  now_setting／remote → **全部 errors=0、widgets/bind 正確**；返回 launcher；`pipe cons=137 drops=0`。
  清 `/ui/start`＋reboot 回復 launcher。

**未做**：旋鈕輸入（ENC 41/42＋btn GPIO1 有接，但 driver／event mapping 未做；所以暫時用
`/ui/start` dev 檔切頁做自動化）；`items` binding；頁面內容要等子系統（pixel／ESP-NOW）移植後接真數據。


### 7.596 2026-12-06（ENC 旋鈕輸入：hardware typed＋ISR driver＋UI 事件映射；真機 init 驗證）

**背景**：UI 9 頁已做齊，但冇實體輸入（之前靠 FAT `/ui/start` dev 檔切頁）。板上有旋鈕：
A=41／B=42、confirm=2（encC）、back=1（btn）。今輪把 ENC 由「wiring 鏡子」變 typed＋driver。

**實作**
- **config 型別化**：`nc_enc_cfg_t{enable,a,b,confirm,back,invert,steps}`＋`nc_hardware_cfg_t.n_enc/enc[]`；
  `apply_enc` parse `ENC.list[].GPIO{a,b,confirm,back}`；未知／同腳 → invalid；由 untyped 名單移除。
- **wiring／生成／驗證**：Control-Panel-F 的 `encC`(2)／`btn`(1) 由 `PIN.list` 搬入
  `ENC.GPIO.confirm/back`（PIN 清空），避免兩層 claim 同腳；`ncportgen` 生成 `.n_enc/.enc`；
  `board.py` 加 `_check_enc`（a/b 必填、唔同腳、重複 claim、steps 1–4）；hwcheck claim `enc` 四支腳。
- **`drv_enc`（新 component）**：A/B any-edge ISR＋4-state 表（`nc_enc_decode_step`）；
  按鈕 negative-edge＋30 ms debounce latch；API `take_delta/confirm/back`、edges/presses 帳面。
- **display_task**：由 `hardware.enc[0]` install；UI loop 每 tick 消費 → 轉＝focus、
  confirm＝`nc_ui_confirm`、back＝`nc_ui_exit`；`status display.input{en,edges,presses}`。
- **UI**：settings 加返回 button＋nav；launcher 卡可 confirm 進入；所有 detail 頁 back button 可 confirm/返回鍵。
- **host test**：新 `enc_test`（解碼表正/反 4 步、跳 step=0、對稱、invert/steps）**11/11**；
  cfgstruct 加 ENC parse 4 項 → **247/247**；run_all 加 enc_test → **37 支**。

**真機驗證（Control-Panel-F、fw `8b2b8ab`／app `f722f03e`）**：boot `drv_enc` install 成功、
`status display.input.en=1`（edges=0／presses=0，未有人轉）；launcher 8 nav、settings 7 widgets／6 bind、
9 頁 errors=0；hwcheck 四支 ENC 腳 claim 無衝突；pipeline drops=0。實際轉動／按鍵要用家手動試（我冇手）。

**未做**：長按、雙擊、encoder 加速（UI 已逐格 focus）；`steps` 已支援但 UI 未再乘。

### 7.597 2026-12-06（可調背光：LEDC PWM＋slider widget＋旋鈕 edit＋dev action hook；真機驗）

**背景**：控制面板頁之前「亮度 —（未接）」。今輪把背光變真可調，並補 slider widget＋旋鈕編輯模式，
再用 dev action 檔做自動化驗證（冇手轉旋鈕都可以測 action 鏈）。

**實作**
- **config**：`nc_tft_dev_cfg_t.brightness`（0–100、預設 100）；`apply_dev_tft` parse／log；
  `driver.json:TFT.brightness`（FAT 覆蓋＋reboot）。
- **renderer LEDC PWM**：install 時對 `TFT.GPIO.bl` 試 LEDC（5 kHz、10-bit、timer/channel 自動避衝突）；
  失敗 fallback GPIO 兩級（log／status 明示）。API `set_brightness/brightness/pwm_backlight`；
  `backlight(on)` 用 bl_pct；`status display.bright/pwm`。
- **UI slider**：新 widget type `slider`（style color/track/knob、bind.value、on_change 傳當前值做 arg）；
  nav kind slider；edit 模式：confirm 進入（warning 外框）、`nc_ui_adjust` 轉改值並觸發 on_change、
  confirm 退出、返回鍵先退出 edit；`nc_ui_editing()`。
- **action**：`brightness.set`（arg 0..100 → renderer）；`disp.brightness` binding key。
- **dev hook**：FAT `/data/ui/action`（`"action [arg]"`）1 秒內觸發具名 action，方便自動化／demo。
- **頁面**：control_panel 亮度卡換真 slider（bind disp.brightness、on_change brightness.set）＋% 標籤。
- **validator/preview**：支援 slider（幾何／token／預覽描繪）。
- **host**：renderer_test 加 LEDC stub 驗 PWM（brightness 40 → duty 409、off→0、backlight 回 40%）78/78。

**真機驗證（Control-Panel-F、fw `bd24737`／app `8357f058`）**
- boot：`bright=100 pwm=1`（LEDC 成功）、launcher errors=0。
- `driver.json:TFT.brightness=40` FAT＋reboot → `bright=40`；刪檔 reboot → 100。
- dev action `brightness.set 40` → `bright=40`（真 PWM 變暗）；`brightness.set 100` → 100。
- dev action `page.enter remote` → page=remote、history=1、widgets=5、errors=0；`page.back` → launcher/history=0。
- 清 `/ui/action`、`/ui/start`；pipeline drops=0。

**未做**：亮度持久化（runtime action 只改 RAM；要重開機保留就寫 config／NVS）；長按手勢；
`items` binding；async DMA。

### 7.598 2026-12-06（Theme／icons 熱載入＋dark 示範＋長按返回 Home；真機驗）

**背景**：UI 設計層之前只熱載入 page；theme／icons 要 reboot 才換。今輪令 theme／icons 都熱載入，
並補長按返回鍵回 Home，方便用家起身直接試風格切換。

**實作**
- **theme／icons 熱載入**：`nc_ui_spec` init 記 FAT mtime；tick 每秒睇 `/data/ui/theme.json`／
  `/data/ui/icons.json`（有變或出現／消失）→ `load_theme_icons()`＋rebuild 當前 page；
  parse 失敗保留舊主題（log 明示）。`ui.reload` action 亦改為 full reload（theme＋page）。
- **status**：`display.ui.theme`（例 `traework`／`traework-dark`）。
- **dark 示範**：`ui_design/theme_dark.json`（同 schema，只改 13 色）；baseline 收錄（15 檔）。
- **長按 Home**：`drv_enc` 加 `nc_enc_drv_poll(now)`（按住 ≥700 ms latch confirm／back，
  bit flags）；UI loop 長按 back → `nc_ui_home()`（清 history、載入 start page）；
  `page.home` action（dev action / 將來 UI 都可以用）；status `input.longs`。
- **validator／baseline**：theme_dark 入 baseline；`page.home` action 入 actions.json。

**真機驗證（Control-Panel-F、fw `5dfc279`／app `47f55ec3`）**
- boot：`theme=traework`、9 頁 errors=0、`input.longs=0`。
- 上傳 `/ui/theme.json`（dark）→ 1 秒內：`theme=traework-dark`、errors=0、draws 12→24、
  puts/cons 24、drops=0（真 dark 畫面）。
- 刪 `/ui/theme.json` → 回復 `theme=traework`、draws 36。
- dev action `page.enter settings` → page=settings history=1；`page.home` → launcher history=0、errors=0。
- 清 dev action 檔。

**未做**：字型熱載入（fonts 仍內嵌；`.bin` 大，另議）；亮度持久化；`items` binding；
async DMA。長按實際手感要用家試。

### 7.599 2026-12-06（字型熱載入：FAT `.bin` → binfont＋rebuild；順手修 action 綁定累積 bug）

**背景**：theme／icons 已熱載入，但字型仍內嵌（換字型要 rebuild）。今輪令
`/data/ui/fonts/*.bin` 可以熱載入；測試期間發現並修好一個潛伏 bug（action 綁定表累積）。

**實作**
- `create_font()`：先試 FAT `/ui/fonts/{zh_hant_16,icons_16}.bin`（讀入 buffer → `lv_binfont_create_ex`
  static load → free buffer），冇就用內嵌；記 `from_fat`。
- `reload_fonts_and_page()`：建新 zh／icon → 成功先 swap 指標 → `load_page_any(當前頁)` rebuild →
  才 `lv_binfont_destroy()` 舊字型（順序錯會 use-after-free）；失敗保留舊字型＋snapshot 防每秒重試。
- tick 每秒 watch 兩個字型檔（有變／出現／刪除）；`status display.ui.font = "zh/icon"`（fat／embed）。
- **bug fix**：`page_reset()` 冇重設 `s_n_action_binds`；每次 page rebuild 都再綁 action，
  累積超過 `UI_MAX_ACTION_BINDS=24` 後 launcher 8 個卡全部報錯（就係之前 font reload 見到
  每次都 +8 errors 的 root cause）。已喺 `page_reset()` 清零（舊 widget 已刪，綁定表可重用）。

**真機驗證（Control-Panel-F、fw `9d8896f`／app `212ddcc0`）**
- boot：embed/embed、errors=0。
- 上傳 zh 138,720 B → `font=fat/embed`、errors=0、draws↑；再上傳 icon → `fat/fat`、errors=0。
- 刪兩顆 → `embed/embed`、errors=0；reboot 仍 embed/embed、errors=0。
- 期間字型檔上傳中（partial file）watcher 會嘗試 reload，失敗保留舊字型，冇 crash。
- 另：pixel_lab_rgb 頁面測 zh FAT reload errors=0（隔離證實 8 errors 只係 launcher 8 卡 × 綁定爆表）。

**未做**：亮度持久化、items binding、async DMA；字型熱載入嘅記憶體峰值（zh buffer 138KB PSRAM）
未做長時間 soak。

### 7.600 2026-12-06（亮度持久化：走 nc_state／NVS，reboot 保留；真機驗）

**背景**：§7.597 嘅亮度 slider／action 只改 RAM，reboot 會回 config 預設。今輪用
`nc_state`（NVS 狀態管理器）持久化，唔用 raw NVS 繞過架構。

**實作**
- `nc_state` 加 `nc_state_load_one(nc_state_t*)`：只讀回單一 NVS 記錄（俾 boot 之後才登記
  自己偏好嘅模組用）；`nc_state_load()` 改為逐個呼叫（行為不變）。
- display_task 新 `include/nc_display_settings.h`＋`nc_display_settings_init/brightness_apply/get`：
  - 開機：`s_bright_saved = driver.json:TFT.brightness` → `nc_state_add("disp.bright", NVS,
    ns display/key bright)` → `load_one`（有值就覆蓋）→ `renderer_set_brightness`（init 前）。
  - action `brightness.set`：renderer 套用 → state set → `nc_state_commit()`（成功才回）。
  - 登記失敗（state pool 滿等）明示 log＋只用 RAM。
- `nc_ui_data`：`brightness.set` 改 call `nc_display_brightness_apply(v, true)`；
  `disp.brightness` key 讀 `nc_display_brightness_get()`。
- `driver.json:TFT.brightness` 定位改為「出廠預設」：NVS 有值時以 NVS 為準。

**真機驗證（Control-Panel-F、fw `6402eca`／app `eba79618`）**
- boot：bright=100（NVS 未有值）、pwm=1、errors=0。
- dev action `brightness.set 40` → bright=40 → **reboot 後仍 40**（NVS 讀回）。
- dev action `brightness.set 100` → bright=100（再 reboot 會係 100）。
- 清 `/ui/action`；pipeline drops=0、頁面 errors=0。

**未做**：明亮度曲線（gamma）持久化、出廠重置 NVS 指令、items binding、async DMA。

### 7.601 2026-12-06（items binding／list widget：launcher 由 page meta 自動生成；真機模擬輸入驗證）

**背景**：launcher 之前係硬寫 8 張卡，加頁要改 JSON；`items` binding 一直未做。今輪做
items provider＋list widget，令頁面清單由資料生成，並加 dev 輸入模擬 action 做自動化驗證。

**實作**
- **page packer**：`tools/ui_page_pack.py` 除 page JSON 表外，生成 `nc_ui_page_meta_t`
  （id/title/desc/icon/accent/order）＋`nc_ui_pages_meta()`。
- **items providers**（`nc_ui_data`）：`nc_ui_items_known/count/get`；`ui.pages`（排除 launcher，
  按 meta.order 排序）／`pixel.modes`（示範 5 個模式）。
- **list widget**（`nc_ui_spec`）：`{type:"list",id,x,y,w,row_h,items,on_press}`；每列 icon＋title＋
  chevron、自動加入 nav；on_press 每列自動用 `item.id` 做 arg（page.enter 唔使寫 arg）。
  修正 `load_nav()` 唔可以清零 `s_nnav`（list build 期間已加 row）。
- **頁面**：launcher 改成 `ui.pages` list（加頁自動出現）；pixel_controller 改成 `pixel.modes` list。
- **validator/preview**：list 檢查（items 要喺 bindings.json 且 type=items；page.enter 無 arg 合法）；
  preview 畫 list（用 page meta／mode 名）。
- **dev 輸入模擬**：新 action `ui.rotate`（arg=±N）、`ui.confirm`、`ui.back`——/ui/action 檔即可
  全自動驗證 focus／list 導覽。status 加 `ui.nav`。

**真機驗證（Control-Panel-F、fw `1ed2484`／app `26eb8b90`）**
- boot：launcher `nav=8`、widgets=1、errors=0（list 由 8 頁生成）。
- dev action `ui.confirm`（focus row0 = pixel_controller）→ page=pixel_controller、nav=6（5 modes＋back）、
  history=1、errors=0。
- `ui.back` → launcher、nav=8、history=0；`ui.rotate 2`＋`ui.confirm` → pixel_lab_pca（nav=1）、errors=0。
- ui_spec 9 頁 0 error；baseline 15 檔 OK；清 /ui/action。

**未做**：list 動態更新（items provider 目前開機靜態；FAT page 新增 meta 要 rebuild）；
overlay、async DMA。

### 7.602 2026-12-06（OSD overlay 圖層：pipeline overlay stage＋雙緩衝 bar；真機開關驗）

**背景**：之前 overlay stage 只係 host test 有，未接真 UI。今輪做 OSD 圖層：UI 側畫一條
狀態 bar，output 時由 pipeline overlay stage 合成，demonstrate「第二 layer 經效果器鏈」。
順手修 dev action watcher 一個會 skip 重複 action 嘅 bug。

**實作**
- **stage 鏈**：`build_stage_chain()` 兩條 path 都喺鏈尾 append `overlay` stage（alpha 0 = no-op），
  `pipe.stages` 會顯示 `...,overlay`；stage pool +1 位（8 config + overlay）。
- **overlay stage 優化**：先計 tile∩layer 交集，只掃交集像素；完全唔重疊 → 回 true no-op。
  `src=NULL`／alpha=0 亦係 no-op（唔再當錯誤）。
- **OSD 雙緩衝**（display_task）：2×320×18 RGB565 internal（≈11.5 KB）；每秒畫
  free-heap／brightness／fps 三條 bar → 寫非 active buffer → swap → 更新 stage params；
  UI 每秒 `lv_obj_invalidate()` 令靜態頁都重新 flush，OSD 先會真上屏。
- **API/action**：`nc_display_osd_toggle/enabled/updates`；action `osd.toggle`；
  `status display.osd/osd_n`；toggle ON/OFF 都 invalidate 一次（舊 bar 即走）。
- **bug fix（dev action watcher）**：之前用內容字串去重，同一個 action 連續觸發（例：
  兩次 `osd.toggle`）會被 skip；改成只靠 mtime／size。
- **host test**：disp_pipeline 加 3 項（唔重疊 no-op／關閉 no-op／tile offset 交集）→ 56/56。

**真機驗證（Control-Panel-F、fw `681858a`／app `eac06ded`）**
- boot：`osd=0 osd_n=0`、`stages=fmt,brightness,overlay`、errors=0、draws 12。
- `osd.toggle` → `osd=1 osd_n=5`、draws 60、fps 11、stage_us 2364／out_us 4155、errors=0。
- 再 `osd.toggle` → `osd=0 osd_n=7`、draws 96、errors=0（舊 bar 已清）。
- 清 /ui/action；drops=0。

**未做**：OSD 文字（要 LVGL canvas 或 bitmap font；今次係 bars）、config 開關（目前 dev action）、
async DMA。

### 7.603 2026-12-06（Light／Dark 內嵌雙主題＋UI 切換＋NVS 記憶；真機驗）

**背景**：theme 熱載入已做，但內嵌只有 light 一份；用家起身想直接試風格要上傳 FAT。
今輪內嵌 dark 主題＋UI 按鈕切換＋NVS 記住選擇。

**實作**
- CMake 內嵌 `theme_dark.json`（`_binary_ui_theme_dark_json_*`）；FAT `/ui/theme.json` 仍最優先。
- `nc_ui_spec`：`s_theme_dark` 偏好＋NVS state（`disp.theme`，ns display/key theme）；
  `nc_ui_theme_toggle()`／`nc_ui_theme_set("light"/"dark")` → 載入對應內嵌 theme＋
  `reload_theme_and_page()`（theme＋page rebuild）；toggle/set 寫 NVS＋commit。
  FAT theme 存在時 toggle 只會 rebuild FAT 主題（文件已註明）。
- `status display.ui.theme_mode`；action `theme.toggle`／`theme.set`；設定頁加「切換主題」button＋nav。
- validator／actions／baseline 更新。

**真機驗證（Control-Panel-F、fw `e9b47ac`／app `6fae200d`）**
- boot：theme=traework、theme_mode=light、errors=0、draws 12。
- `theme.toggle`：theme=traework-dark、mode=dark、draws 24、errors=0（即時換風格）。
- reboot：仍 theme=traework-dark／dark（NVS 記住）。
- `theme.set light`：回 traework／light、errors=0。
- `page.enter settings`：nav=3（wifi_sw／切換主題／返回）、widgets=9、errors=0。
- ui_spec 9 頁 0 error；baseline 15 檔；清 /ui/action。

**未做**：第三方 theme 驗證器只驗 `theme.json`（theme_dark 只入 baseline）；自訂 theme 多過兩份；
OSD 文字、async DMA。

### 7.604 2026-12-06（OSD 文字狀態列＋OSD 偏好 NVS；真機驗）

**背景**：§7.602 嘅 OSD 只有三條 bar，冇文字；開關亦只靠 dev action，reboot 會消失。
今輪加 LVGL top-layer 文字狀態列＋NVS 記住開關。

**實作**
- **top layer 狀態列**：`lv_layer_top()` 上建 320×18 深色 bar＋label，內容
  `OSD heap 81K bright 100% fps 11`（zh 字型 ascii；頁面 rebuild／熱載入都唔受影響）。
  每秒同 pipeline overlay bars 一齊更新；`display_stop` 刪物件。
- `nc_ui_spec` 暴露 `nc_ui_font_zh()`（C 側要用 zh 字型時唔再偷 s_font_zh）。
- **OSD 偏好 NVS**：`nc_display_settings_init` 登記 state `disp.osd`（display/osd）；
  toggle 寫入＋commit；開機讀回，UI 起好後自動 `osd_toggle()` 恢復。
- `status display.osd_text`（top layer 可見狀態）；`osd_n` 繼續數 redraw。
- LVGL 9 棄用 API 順手改：`lv_obj_set_hidden()`／`lv_obj_is_hidden()`（原本 add/remove/has flag 有 warning）。

**真機驗證（Control-Panel-F、fw `21e6772`／app `105dcdb5`）**
- boot：osd=0 osd_text=0、draws 12、errors=0。
- `osd.toggle` → osd=1 osd_text=1 osd_n=5、draws 60、errors=0（見到文字＋三條 bar）。
- reboot → osd=1 osd_text=1 osd_n=7、draws 84（NVS 自動恢復）。
- 再 `osd.toggle` → osd=0 osd_text=0、draws 132、errors=0（文字／bar 都清）。
- 清 /ui/action；pages errors=0、drops=0。

**未做**：OSD 內容可配置（位置／欄位）、config 開關、async DMA。

### 7.605 2026-12-06（設計驅動 OSD：`osd.json` 熱載入＋theme token 解析；真機驗）

**背景**：OSD 幾何／欄位／顏色之前硬寫喺 C；用家要「之後思考怎樣組合配置」，所以把 OSD
變成設計資料：`ui_design/osd.json`（內嵌）＋FAT `/data/ui/osd.json` 熱載入。

**實作**
- `ui_design/osd.json`：`align(top/bottom)`、`x/y/w/h`、`bg/fg`（theme token 或 0xRRGGBB）、
  `prefix`、`fields`（heap/bright/fps ≤3）、`bars`、`bar_colors`。
- `nc_ui_spec`：`load_osd_config()`（FAT 優先、內嵌 fallback；無效 JSON 保留舊配置）；
  theme token → RGB565（`lv_color_to_u16`）；theme 熱載入會 re-resolve 顏色；
  tick 每秒 watch `/ui/osd.json` mtime/size；`nc_ui_osd_cfg()`＋`nc_ui_osd_gen()`。
- `display_task`：OSD 幾何／顏色／文字欄位／bars 全部由 cfg 決定；gen 變就 rebuild
  buffers／top layer／overlay rect（OSD 開住時 1 tick 內生效）；status `osd_gen/osd_h`。
- validator：`osd.json` schema（幾何、align、fields、color token）＋baseline 收錄。
- CMake 內嵌 osd.json（`_binary_ui_osd_json_*`）。

**真機驗證（Control-Panel-F、fw `a8a7d12`／app `9ccd1981`）**
- boot：osd=0、osd_gen=0、osd_h=0、errors=0。
- `osd.toggle` → osd_gen=2、h=18、osd_text=1、draws 60、errors=0。
- 上傳 `/ui/osd.json`（bottom、h=24、prefix OSD2、fields bright/fps、bar_colors danger/primary）
  → 1 秒內 osd_gen=3、h=24、osd_n 5→13、draws 144、errors=0。
- 刪檔 → osd_gen=4、h=18、osd_n 20、errors=0（回內嵌）。
- toggle off → osd=0、osd_text=0；清 /ui/action；ui_spec 9 頁 0 error。

**未做**：OSD 多行／自訂字串格式／icon；list 動態 provider；async DMA。

### 7.606 2026-12-06（list 動態 provider＋第 10 頁 ports＋滾動焦點；真機驗）

**背景**：items binding 之前只有 `ui.pages`／`pixel.modes`（build-time）；想示範「真正由 config
資料生成頁面內容」，同時測試「加頁唔使改 launcher」。今輪加 NC4 links／routes providers＋
新頁 ports＋list 滾動。

**實作**
- items providers（`nc_ui_data.c`，runtime 讀 `system.json`）：
  - `nc4.links`：name／kind（`nc_cfg_kind_name`）／index／enable／managed。
  - `nc4.routes`：in → out（最多列 3 個 out）。
- 新頁 `ui_design/pages/ports.json`（線路／路由）：兩個 list（links h48、routes h72）＋back；
  `project.json` 加 `pages/ports.json`；page meta order=8 → launcher 自動多一行（10 頁）。
- list widget：加 `scroll` bool（容器可滾動）；nav focus 時 `lv_obj_scroll_to_view()`
  （焦點喺畫面外會自動滾入）；launcher list 改 h=190／scroll=true 應付 9 行。
- preview 支援新 providers 樣本；bindings 加 item provider 宣告；baseline 16 檔→17 頁檔。
- ui_spec 10 頁 0 error。

**真機驗證（Control-Panel-F、fw `3ca82d6`／app `786ccdb1`）**
- boot：`pages=10`、launcher `nav=9`、widgets=1、errors=0（launcher 多咗 ports 一行）。
- dev `ui.rotate 8`＋`ui.confirm` → page=ports（nav=5 = links1+routes3+back、widgets=3、
  history=1、errors=0）；`ui.back` → launcher（nav=9、history=0）。
- 資料來源真：ports 頁 links 顯示 usb0（system.json 唯一 link），routes 顯示 nctx/usb0/outbound。
- 清 /ui/action；ui_spec 10 頁 0 error、run_all 37 支、board 0 error。

**未做**：list runtime 更新（config 改要 reboot）、provider 參數化（例如只列某類 link）、async DMA。

### 7.607 2026-12-06（UI rebuild 非阻塞自測＋soak 工具；實測修 task watchdog reboot）

**背景**：想驗證 UI rebuild（page／widget／binding／nav／list）冇漏、冇累積錯誤。最初用
同步 loop 連續 load_page，結果 **task watchdog reboot**（`rst=6`）——正好證明 soak 有價值。

**事故與修正**
- 同步版 `test.pages 20`（200 次 load_page）塞住 UI loop >5 s → TWDT reboot；`rst=6`、
  ram 重開。
- 改成**非阻塞狀態機**：`nc_ui_selftest_start(N)` 只排程，`nc_ui_tick` 每 tick load 一頁；
  完成後還原原本頁；累計 counters + `selftest_left`。
- action `test.pages N`（dev／soak）；status `ui.selftest_pages/fails/left`。

**工具**
- 新 `tools/ui_soak.py --port … --addr 0x9830 --cycles N`：上傳 `/ui/action`（加 timestamp
  令 size 一定變，避 FAT mtime 低解像度）→ poll status → 比對 fails/errors/drops/rst/heap，
  印 PASS/FAIL。實測 `--cycles 2` PASS（Δheap +124 B）。

**真機驗證（Control-Panel-F、fw `abd8d79`／app `adc11b74`）**
- 20 輪＝200 頁：selftest_pages 200、fails 0、errors 0、page 還原 launcher、
  heap 98,923 → 98,503 B（Δ−420）、rst 1→1（冇 reboot）。
- 50 輪＝500 頁（累計 700）：fails 0、errors 0、drops 0、heap 98,471 B、rst 不變、約 57 s。
- 期間 draw／page 切換正常；`ui.errors` 保持 0（page_reset 清 action binds 嘅修正有效）。
- ui_spec 10 頁 0 error；清 /ui/action。

**未做**：theme／font／OSD 熱載入 soak（NVS 寫入要考慮 flash 壽命）；list runtime refresh；
async DMA。

### 7.608 2026-12-06（theme／fonts 熱載入 soak：再修 TWDT＋PSRAM 零漏；真機驗）

**背景**：§7.607 soak 只覆蓋 page rebuild。今輪加 theme／font 熱載入 soak，用 PSRAM 前後
對比驗 binfont 重建有冇漏。同步版再一次撞 task watchdog（同 §7.607 同一類問題）。

**事故與修正**
- 同步 `test.fonts 30`（30 次 binfont 重建＋page rebuild）塞 UI loop >5 s → **rst=6 task watchdog**。
- theme／fonts soak 全部改**非阻塞狀態機**（`nc_ui_theme_soak_start/N`、`nc_ui_font_soak_start/N`；
  tick 每拍做一次）；`test.themes/test.fonts` action 只排程；status 加
  `selftest_themes/selftest_fonts/selftest_theme_left/selftest_font_left`。
- soak 版本**唔寫 NVS**（theme toggle volatile），避免 flash 寫入壽命／磨損。

**工具**
- `tools/ui_soak.py --kind pages|themes|fonts --cycles N`：自動上傳 action、poll 對應 left counter、
  完成後比對 heap／PSRAM／errors／drops／rst；`fonts` 會印 PSRAM 前後。

**真機驗證（Control-Panel-F、fw `cd466a5`／app `0a22a47c`）**
- `test.fonts 50`：50 次、0 fail、errors=0、rst 1→1；heap 98,859→98,387（Δ−472）、
  **PSRAM 8,242,544→8,242,544（Δ0，零漏）**；約 15 s。
- `test.themes 50`：50 次、errors=0、rst 1→1；完結 theme 回 light（偶數）、heap 98,359、
  PSRAM baseline；約 9 s。
- `ui_soak.py --kind fonts -c2`／`--kind themes -c2` PASS（PSRAM Δ0／±516 B 來回）。
- 清 /ui/action；ui_spec 10 頁 0 error。

**未做**：OSD 開關 soak（NVS 寫入）、list runtime refresh、async DMA。

### 7.609 2026-12-06（輸入路徑 soak：rotate／confirm／back 逐頁進出；真機驗）

**背景**：page／theme／font soak 已覆蓋 rebuild，但未覆蓋「經輸入入頁／返回」嘅完整路徑
（launcher list nav → page.enter → history → page.back）。今輪加輸入 soak。

**實作**
- `nc_ui_input_soak_start(N)`＋tick 狀態機：每 tick 一 step，
  `home → rotate(1+cycle%9) → confirm → back`；完成後檢查返到 launcher（否則 fails++）。
- action `test.input N`；status `selftest_inputs/selftest_input_fails/selftest_input_left`。
- 非阻塞（同 §7.607／§7.608 同一原因：同步會塞 UI loop → TWDT）。
- `tools/ui_soak.py` 加 `--kind input`（poll left counter、比對 fails/errors/drops/rst/heap/PSRAM）。

**真機驗證（Control-Panel-F、fw `0a098ca`／app `b905568e`）**
- `test.input 40`（40 輪 = 160 steps）：fails=0、errors=0、drops=0、rst 1→1、
  heap 98,859→98,511（Δ−348 B）、PSRAM Δ0、約 25 s；完成後 page=launcher。
- `ui_soak.py --kind input --cycles 40` PASS。
- 清 /ui/action；ui_spec 10 頁 0 error。

**未做**：slider edit／brightness 路徑 soak（會寫 NVS，要另做 volatile）、OSD 開關 soak、
async DMA。

### 7.610 2026-12-06（OSD 開關 soak＋OFF 釋放資源＋設定頁 OSD 按鈕；真機驗）

**背景**：§7.604 OSD OFF 只係 alpha=0，buffer＋top layer 一直留住（≈23 KB heap）；亦冇
OSD 開關 soak。今輪 OFF 釋放資源，加 volatile soak，同埋令用家可以由設定頁直接開關。

**實作**
- `osd_set(on, persist)` 重構：ON 配置 buffer／top layer；**OFF 刪 top layer＋free 2×buffer**
  （再開會重新配置）；persist 控制是否寫 NVS。
- `nc_display_osd_toggle_volatile()`（soak 用，唔寫 NVS）；`nc_display_osd_soak_start(N)`：
  display loop 每輪 toggle 一次，非阻塞；status `osd_soak/osd_soak_left`。
- action `test.osd N`；`ui_soak.py --kind osd`（display 根 counters）。
- 設定頁加「OSD 顯示」button（on_press osd.toggle）；版面重排（theme 90–116、OSD 120–146、
  back 150–184）；nav=4。
- 文件／actions／baseline 更新。

**真機驗證（Control-Panel-F、fw `d05a89e`／app `ad931647`）**
- `test.osd 40`：40 次開關、fails=0、errors=0、rst 1→1、**heap 98,859→98,751（Δ−108 B）**、
  PSRAM 8,242,544（Δ0）、約 3 s；完結 OSD off。
- 對比：未釋放版本同樣 40 次後 heap Δ−24,256 B（buffer＋layer 長留）；修正後幾乎全還。
- `page.enter settings`：nav=4（wifi_sw／切換主題／OSD 顯示／返回）、widgets=10、errors=0。
- ui_spec 10 頁 0 error；清 /ui/action。

**未做**：slider/brightness edit soak（NVS 寫入）、list runtime refresh、async DMA。

### 7.611 2026-12-06（slider edit 路徑 soak：volatile 亮度＋NVS 中性；真機驗）

**背景**：輸入／page／theme／font／OSD soak 已做，但未覆蓋 slider edit（confirm 入 edit→
旋鈕改值→on_change action）呢條路徑；正常 brightness.set 會寫 NVS，soak 要避免磨 flash。

**實作**
- `nc_ui_slider_soak_start(N)`＋tick 狀態機：載入 control_panel（焦點=slider）→
  confirm 入 edit → adjust(+5) → adjust(−5) → confirm 退出；N 次後還原原本亮度＋原本頁。
- soak 期間 `nc_ui_soak_active()` 為 true，`brightness.set` 走 **volatile**（renderer only，
  唔寫 NVS）；狀態機每 tick 一 step（非阻塞，避免 TWDT）。
- status `selftest_sliders/fails/left`；action `test.slider N`；`ui_soak.py --kind slider`。
- **工具 race fix**：`ui_soak.py` 上傳 `/ui/action` 後即刻 poll 可能見到 left=0（未開始）就當完成；
  改成先等「left>0 或 count 增加」（最多 8 s），完成後再檢查 count delta 最少等於預期。

**真機驗證（Control-Panel-F、fw `9f65ee2`／app `36e4ed28`）**
- 先 `brightness.set 40` 寫入 NVS；跑 `test.slider 20`（第一次工具 race，只做 17 次就 reboot
  中斷，已修工具）→ 再跑 3 次：`slider=23`、fails=0、errors=0、left=0、PSRAM Δ0、
  heap Δ−20 B、rst 不變。
- soak 完成後 page=launcher、brightness=40（還原）；**reboot 後仍 40** → 證明 volatile soak
  冇改 NVS；最後 `brightness.set 100` 回復。
- ui_spec 10 頁 0 error；清 /ui/action。

**未做**：OSD 內容 runtime 變更 soak、list runtime refresh、async DMA。

### 7.612 2026-12-06（chart widget＋第 11 頁 system：即時 heap 歷史；真機驗）

**背景**：UI 只有 label／switch／slider／list 等靜態 widget；想補一個「即時數據」視覺化組件，
順便再驗一次「加頁唔使改 launcher」。

**實作**
- 新 `chart` widget（`nc_ui_spec`）：`lv_chart` LINE；spec 欄位 `source`（數值 binding key）、
  `div`（raw ÷ div，`sys.heap` bytes→KB）、`points`、`range_max`；style 用 theme token。
- 新 bind kind `BIND_CHART`：每次 `update.every` tick 讀 key → `lv_chart_set_next_value`
  （chart 自己 invalidate，唔使 page rebuild）。
- 新頁 `ui_design/pages/system.json`：heap 歷史 chart＋節拍／開機秒；`project.json` 加一行，
  launcher 自動多一行（11 頁）。
- validator：chart type／source 必須已登記且非 str／items、points≥2；preview 畫 grid＋曲線佔位。
- baseline 17→18 檔（pages/system.json）。

**真機驗證（Control-Panel-F、fw `060ec88`／app `68df27fd`）**
- boot：pages=11、launcher nav=10、errors=0。
- `page.enter system`：nav=1（back）、widgets=3、history=1、errors=0、draws 59。
- 停留 6 秒：draws 59→125（chart 每 20 tick 推 sample＋invalidate）、drops=0、
  heap 102,031 B／PSRAM 8,242,544 B。
- `ui.back` → launcher（nav=10、errors=0）；ui_spec 11 頁 0 error；清 /ui/action。

**未做**：chart 多 series／時間軸 label、list runtime refresh、async DMA。

### 7.613 2026-12-06（探索性建置收尾：11 頁＋總覽文件＋最後 smoke／soak）

**背景**：由 2026-12-06 凌晨起按「把所有想得到的東西一次建立」做咗一輪探索性建置／測試；
今輪收尾：寫總覽文件、跑最後一輪 on-board smoke＋quick soak、確認板狀態乾淨。

**新增文件**
- `docs/00_pm/ui-feature-matrix.md`：11 頁總表、widget／items／chart、輸入模型、
  熱載入／NVS 矩陣、驗證工具、實測數字、未做清單；`docs/README.md` 加索引。

**最後 on-board smoke（fw `060ec88`／app `68df27fd`）**
- reboot 後：pages=11、launcher nav=10、theme=traework/light、font embed/embed、bright=100、
  osd=0、input.en=1、errors=0、drops=0、heap 97,467 B、PSRAM 8,242,544 B、pipeline
  `fmt,brightness,overlay`。
- quick soak：`input 3` PASS（heap Δ−412 B、rst 不變）；`osd 3` PASS（volatile，最後手動
  toggle 回 OFF，heap 97,043 B）；清 `/ui/action`。
- `ui_spec 11 頁 0 error`、baseline 18 檔、`run_all 37 支`、`board check 0 error`。

**已知未做（留俾用家之後決定）**
- async DMA（P3）、list runtime refresh、chart 多 series／時間軸、pixel／ESP-NOW 子系統實作、
  config 熱重載（pipeline／TFT 幾何仍要 reboot）、touch（硬體冇）。

### 7.614 2026-12-06（舊 hw_actions 遷移：NC4 0x1401 HW_CTL／0x1402 HW_QUERY；真機命令轉頁驗）

**背景**：用家指出舊專案 `mp_Net-Core/slave/schema/hw.json` 同 `slave/action/hw_actions.py`
有「直接操作／模仿硬件」嘅 NC4 命令（encoder delta、VBTN、PIN、PWM），之前未遷移到新韌體。
要求照舊做法遷移，**唔新增指令 ID**。

**實作**
- 新 component `firmware/components/action/hw_action/`（加入 `firmware/CMakeLists.txt` 正式組件）：
  - `0x1401 HW_CTL`：payload `type u8`／`id u8`／`label str_u16len`／`value u16`；
    單向、廣播 `EXEC_SILENT`（跟舊專案）。
    - `enc_delta`（type `0xFE` 或 label）：`value` 當 signed u16，`drv_enc` 注入 delta。
    - `VBTN`（8）：`id0=back`、`id1=confirm`；active-low，1→0 邊沿注入一次。
    - `PIN`（0）：`label btn/back`→back、`encC/confirm`→confirm；其他 label 經 `hw_gpio` owner 做輸出。
    - `PWM`（1）：`nc_pwm_drv_set(id,value)`；PWM 未 install 明示 log。
    - I2C（3）／SPEED_SET 0x1403–0x1408 未遷移（query 回 `i2c_not_migrated`／speed 由 config 決定）。
  - `0x1402 HW_QUERY` → `0x1409 HW_QUERY_RSP`（`ok/type/id/json`）；PWM 查詢實作，I2C 未遷移。
  - wire 解析獨立成 `nc_hw_ctl.c`＋host test（16 項）。
- `drv_enc` 新增 `nc_enc_drv_inject_delta/confirm/back()`：同 ISR 入同一組 counters／latch，
  UI 完全分唔到真硬件定命令注入；`nc_enc_drv_virtual()` 帳面接入 `status display.input.virt`。
- 舊專案語義對照：`VBTN0=btn(back)`、`VBTN1=encC(confirm)`、`enc_delta` signed u16、
  `PIN` label 映射、PWM duty、單向廣播。

**驗證**
- host：`hw_action_test` 16/16（valid／truncated／label 長度邊界／多餘 bytes）；
  run_all 由 37→**38 支**全綠。
- 真機（fw `0ed125c`、release image，tests OFF）用 NC4 raw 0x1401 實測：
  - VBTN0 按下／放開 → 由 detail page back 去 launcher（`virt` +1、history 0）。
  - `enc_delta +9` → launcher 焦點移到第 9 行；VBTN1 按下／放開 → **轉去 system 頁**
    （nav=1、history=1、errors=0、`virt=4`）。
  - `PIN label=encC` 按下 → 當 confirm；system 頁按 back → launcher（`virt=5`）。
  - `0x1402 HW_QUERY type=PWM id=0` → 收到 `0x1409` `{"err":"no_pwm"}`（本板冇 PWM 配置）。
  - 全程冇新增 command ID；用返舊專案 0x1401／0x1402。

**未解問題（要跟進）**
- 測試前塊板已連續運行 8.5 小時，UI loop 卡死：`draws`／`ui.events` 唔再變、`/ui/action` 同
  `/ui/start` 都冇反應；`0x100F REBOOT` 後即恢復。長時間 idle 後嘅 hang 未查根因
  （唔關今次 HW_CTL，重啟後即正常）。

**未做**：舊 hw_actions 嘅 I2C query／SPEED_SET 系遷移、VBTN 長按注入（目前只短按邊沿）、
UI loop idle hang 根因。

### 7.615 2026-12-06（WebMaster LVGL Studio：JS 模擬＋設計目標＋真機操作分開）

**背景**：用家要求喺網頁工具建立 LVGL 區域：一邊 JS 模擬 LVGL、一邊設計目標，可以儲存不同
設計；如果連咗板，亦要可以喺嗰度操作按鍵，而且**真機操作同模擬 UI 操作要分開**。

**實作**
- WebMaster 加「LVGL」rail 同 `/lvgl` view（iframe `static/lvgl/`；`/lvgl` route）。
- **JS 模擬器**：canvas 320×240（2×）+ 真機 `zh_hant_16.bin`／`icons_16.bin`；解 `ui_design`
  page JSON；支援 screen/obj/label/icon/button/switch/slider/bar/list/chart；focus、list 自動
  nav／焦點捲動、switch 切換、slider edit、page history；theme light/dark。
- **設計目標（右）**：頁面 JSON 編輯＋「套用到模擬」／格式化／還原；元件樹（type/id/座標尺寸）；
  設計版本（儲存／載入／刪除／匯出）→ `ui_design/variants/<slug>.json`（包 pages＋theme mode＋start）。
- **操作分兩組**（底部）：模擬 UI（只改 canvas；鍵盤 ←→/Enter/Esc）／真機硬件
  （經 `POST /api/lvgl/hw` 送舊 `0x1401 HW_CTL`：enc_delta、VBTN confirm/back；只有連實板才啟用）。
- Server API：`/api/lvgl/design`（project/pages/theme/icons/osd/items）、`/api/lvgl/font`、
  `/api/lvgl/designs`（GET/POST/GET file/DELETE）、`/api/lvgl/hw`。
- 新 `tests/test_lvgl_studio.py` 4 項（design／fonts／designs roundtrip／hw sim）。

**驗證**
- WebMaster pytest：**303 passed, 1 skipped**。
- Headless Chrome + CDP 實測 Studio：
  - 模擬：rotate focus 1→2；confirm 入 `control_panel`（pageMeta 更新）；back 回 `launcher`；
    theme 切 dark；硬體按鈕喺 sim 裝置 disabled（hint 明示）。
  - 真機（WebMaster 連 `/dev/cu.usbmodem11201`）：經 Studio「真機硬件」旋鈕 9 格＋確認 →
    板 `launcher→system`、`input.virt=10`；VBTN back → `launcher`、history=0；
    同時左邊模擬 focus 只係由 1→2（唔影響板）。
  - 設計版本：UI 儲存 `cdp-test-design`（11 pages）→ API 清單可見 → 已刪除測試檔。
- 嵌入 Screenshot：`docs/assets/lvgl-studio-embedded-2026-12-06.png`。

**限制**
- 模擬器只覆蓋目前用到的 widget 子集；冇 flex/grid、動畫、touch、真正 scroll 容器。
- binding 值係模擬值；右邊 JSON 改動只係工作副本，儲存設計版本或手動 copy 去 pages 才入 repo/firmware。
- 真機操作需要 firmware 有 `action/hw_action`（fw `0ed125c` 之後）。

### 7.616 2026-12-06（LVGL Studio 併入 WebMaster：iframe → SPA view）

**背景**：用家指出 §7.615 只係「縫」上去——`/lvgl` 係另一份 HTML＋iframe，自己一套 header／色／
按鈕，同外殼完全唔共享狀態。要求把 Studio 的設計概念同原本工具框架結合，唔好再係兩套 UI。

**實作**
- 刪 `static/lvgl/`（index.html／studio.css／studio.js／lib/font.js）同 `.lvgl-frame` iframe；
  `/lvgl` 改 **307 → `/#lvgl`**（舊連結／書籤照用，唔會再有第二份 HTML）。
- Studio 變成 SPA view：`<section class="view" data-view="lvgl">`（rail「LVGL」）＋
  `static/js/79-lvgl.js`；字型解析搬去 `static/js/78-lvfont.js`（ES module → IIFE 掛
  `window.LVFontLib`，解析邏輯 byte-for-byte 不變）。CSS 入 `index.html`，全部用 `--bench-*` token。
- 用返外殼元件：`.card`／`.card-h`／`.btn`／`.chip`／`.sel`／`.tab`＋CodeMirror（JSON 編輯器）；
  三組資訊分區：左模擬器（真機 .bin 字型）、右設計目標（JSON／元件樹／設計版本）、
  底部「模擬 UI 操作」（led 色）＋「真機硬件操作」（amber 色，連模擬裝置 disabled）。
- 共用外殼狀態：`setConnected()` 通知 `LvglStudio.syncConnection()`（唔再自行 poll `/api/info`）；
  真機 HW_CTL 送出寫入終端 `logLine`，server activity 亦入「活動」分頁。
- `switchView("lvgl")` 叫 `LvglStudio.onShow()`；第一次入 view 才載入字型／設計（lazy），
  切走再返保留頁面／焦點／JSON 工作副本。
- 順手修兩個原版 bug：`BinFont.measure()` 回傳**數字**但舊 code 當 `{w,h}` 物件 → label 寬度
  NaN（元件樹顯示 `NaN×19`）＋button 文字置中 NaN；套用 JSON 後 footer 仍讀舊 `p.meta`
  （改為 `doc.meta`，頁面 select 標題同步）。
- `tests/test_frontend.py` 模組清單加 78／79；`tests/test_lvgl_studio.py` 加 2 項
  （`/lvgl` 轉向、view 唔再用 iframe／舊 dir 已刪）。

**驗證**
- WebMaster pytest：**305 passed, 1 skipped**（原 303＋2）。
- Headless Chrome（1280×813、sim 裝置）實測：
  - rail「LVGL」入 view；canvas CSS 386×290（真機字型渲染 11 頁 launcher、focus 1/10）。
  - 模擬：旋鈕 → focus 1→2；確認 → `控制面板`（nav=1／history=1）；返回 → launcher（history 0）；
    鍵盤 ArrowRight 同樣 focus 1→2；theme light→dark。
  - 設計目標：JSON 套用（改 title）→ footer／頁面 select 即時更新、dirty「有未套用修改」→「已同步」；
    還原回工作副本；元件樹 14 行（`label x14 y8 · 144×19`，NaN 已修）。
  - 設計版本：UI 儲存 `ui-smoke-test`（11 pages）→ `ui_design/variants/ui-smoke-test.json` 出現 →
    DELETE → 清單回復空；測試檔已刪。
  - 真機組：sim 裝置下 4 個按鈕 disabled、hint「而家係模擬裝置：真機操作要連實板」。
  - 終端見到 `LVGL Studio：重新載入設計（11 頁）`／`已儲存設計版本 ui-smoke-test`（共用外殼 log）。
  - `/lvgl` → 307 `http://127.0.0.1:8011/#lvgl`；`/static/lvgl/index.html` → 404（舊頁已移除）。
- 未改 firmware／`ui_design/`；未上板（純 web UI 改動唔需要）。

**限制**
- 同 §7.615：widget 子集／模擬值／工作副本；真機需 `action/hw_action`（fw `0ed125c` 之後）。
- 未做「一鍵把設計版本套用去 `ui_design/pages/`＋入 build」；仍然係手動 copy。

### 7.617 2026-12-06（LVGL 設計目標＝HTML 稿：可編輯＋即時預覽、多項目×多分頁）

**背景**：用家指「設計目標」區真正意思係——用 HTML 表達設計容易好多：先喺 HTML 版討論出稿，
再要 agent 照稿做。之前右邊只有 JSON／樹／版本；要保留，但加按鈕切換。

**實作**
- 右邊預設 **HTML 設計目標**：CodeMirror（HTML tag 高亮）＋浮動即時預覽 iframe（srcdoc／sandbox；
  320×240、1×／2×、可拖、可收）；改完 1.2 s 自動儲存、Ctrl/Cmd+S 即刻存、dirty chip
  「未儲存／已同步」。
- 多個**設計項目**（＝一整個設計），每個項目自己一組**分頁**：項目 select／＋項目／刪除；
  分頁 tabs／＋分頁／✕分頁；切換前有未存改動會 flush（重新載入先問）。
- 原本 JSON／元件樹／設計版本保留喺 **JSON 設計**模式；模擬器 header 加
  `⇄ JSON 設計`／`⇄ HTML 目標` 按鈕切換（localStorage 記住）；預覽開關／zoom 亦記住。
- Server：`/api/lvgl/targets` 5+1 條（list／create／get／put／delete；slug 去重、分頁 id
  驗證、孤兒 `.html` 清理、512 KiB／頁上限）；starter HTML。存
  `ui_design/targets/<項目>/project.json ＋pages/<id>.html`，**唔入 build**
  （`ui_page_pack --check` 11 pages OK、`ui_spec check` 0 error、baseline 18 檔一致）。
- tests：`test_lvgl_studio` +3（CRUD roundtrip／同名 dedupe／validation）；frontend 測試
  放寬 iframe 規則（預覽係 srcdoc，唔再嵌舊獨立頁）。

**驗證**
- WebMaster pytest：**308 passed, 1 skipped**。
- Headless Chrome 1280×813（sim）實測：
  - 首次入 HTML 模式自動建立「設計目標」項目（1 分頁）＋starter 稿；預覽 render 正常。
  - 改 `<h1>` → dirty「未儲存」；1.2 s 後「已同步／已自動儲存 16:24:45」，`page-1.html`
    內容落地、`updated_at` 更新、preview srcdoc 同步。
  - Ctrl/Cmd+S：即時儲存（dirty 復位、hint「已儲存」、檔案有）。
  - ＋項目（第二個項目）→ select 兩項、磁碟兩個 dir；＋分頁 → 2 tabs／`page-2.html`／
    `start=page-2`；切分頁內容跟住換；✕分頁 → 剩 1 tab、`page-2.html` 已清、start 回復。
  - 刪項目 → 清單／磁碟只剩「設計目標」。
  - `⇄ JSON 設計`：HTML hidden／JSON 模式（頁面 JSON／元件樹／設計版本）正常；切返 HTML 正常。
  - 預覽 1×→2×（iframe 638×480）、可拖、關／開正常；reload 後模式／項目／內容／預覽開關
    全部記住。
- 未改 firmware；ui_spec／page pack／baseline 全過（targets 目錄被忽略）。

**限制**
- HTML 係設計稿，唔會自動變 LVGL JSON；要 agent 翻譯＋`ui_spec`＋build 才落地。
- 預覽用系統字型（同真機 `.bin` 字型 px 有少少差）；widget 只覆蓋現有子集。

### 7.618 2026-12-06（LVGL：HTML 預覽固定在「設計目標」位置；編輯器讓位用按鈕切）

**背景**：用家指預覽唔應該浮動——「它應該是設計目標的位置」，而原本嘅設計目標（編輯器）
應該讓位；模擬器那邊的按鈕切過去（按鈕本身已經有，之前係喺自己一格顯示）。

**實作**
- 右邊「設計目標」位置預設＝**HTML 預覽**：320×240 設計稿喺 device frame 內固定顯示，
  唔再係浮動窗（刪 floating markup／CSS／drag／zoom／close／位置記憶）。
- 模擬器 header 由單一 `⇄ JSON 設計` 改成兩個掣：
  - `✎ 編輯`／`◱ 預覽`：右邊位置切換 HTML 編輯器 ⇄ 預覽（有未存改動照舊 1.2 s 自動存）。
  - `JSON`：切去原有 JSON 設計（頁面 JSON／元件樹／設計版本）。
  模式記入 localStorage（`preview`／`edit`／`json`；舊值 `html` → `preview`）。
- 預覽 render 改 **data URL**：iframe 隱藏（編輯／JSON 模式）再顯示後，重設同一
  `srcdoc` 值 Chrome 唔會 reload → 白畫面；data URL 每次真導航，實測來回切換都畫到。
- 項目 toolbar／分頁 tabs／儲存／重新載入喺預覽與編輯之間共用。

**驗證**
- WebMaster pytest：**308 passed, 1 skipped**。
- Headless Chrome（1280×813、sim）：
  - 預設入 view＝預覽：右邊 320×240 device frame 顯示設計稿；浮動 `#lvglPreview` 已不存在。
  - `✎ 編輯` → 同一位置變 CodeMirror；改 `<h1>` → `◱ 預覽`：新內容即時 render、
    dirty「未儲存」→「已同步」、`page-1.html` 落地（測試字已還原）。
  - `JSON` → 頁面 JSON／元件樹／設計版本；再按返 → 預覽，iframe 正常 render。
  - 預覽↔編輯↔JSON 來回（含隱藏後再顯示）唔會白畫面（data URL 修正前實測會白）。
  - reload 後模式（preview）／項目／內容保持。
- 未改 firmware；只係 web UI／docs。

**限制**
- 同 §7.617（HTML 係設計稿，要 agent 翻譯；預覽用系統字型）。

### 7.619 2026-12-06（LVGL 版面：兩欄由 1.18/0.82 改平均 1fr/1fr）

**背景**：用家指左右分配唔均衡——模擬器佔太多位，但 320×240 畫面其實用唔到咁闊；
右邊預覽／編輯器反而要擠 toolbar。

**實作**
- `.lvgl-shell` 兩欄 `1.18fr/.82fr` → **`1fr / minmax(340px, 1fr)`**（1280 實測 445/445＝1.00）。
- 左邊 card header `gap` 收窄（10→6）、頁面 select max-width 150→118、stage padding 14→10；
  footer 由「會換行」改成**單行**（文字 ellipsis）——唔再偷 canvas 高度。
- fitCanvas 結果：canvas CSS **386×290 → 411×308**（左卡細咗但畫面反而大咗）；右邊
  preview 320×240 置中、編輯器 CodeMirror **353→443 寬**、JSON 編輯器同寬。
- 窄窗（≤1000px）stacked 版面改 `grid-template-rows:auto auto auto`＋`align-content:start`
  ＋外層可捲＋card min-height（320／430），避免預覽 240 高被夾扁裁走。

**驗證**
- Headless Chrome（1280×813、sim）：left 445 / right 445（ratio 1.00）；stage 443×349；
  canvas 411×308；preview 320×240；三條 header／toolbar 都 `scrollWidth == clientWidth`
  （冇被夾）；編輯器 443×279、JSON 編輯器 443×314；預覽↔編輯↔JSON 往返正常、render 正常。
- WebMaster pytest 全綠（308 passed, 1 skipped）；未改 firmware。

**限制**
- 窄窗 stacked 版面未能在真機視窗實測（ego 瀏覽器 viewport 固定 1280×813），只按 CSS 計算；
  桌面寬度（≥1000px）已實測。

### 7.620 2026-12-06（LVGL：左右畫面同大、上下對齊；預覽工具列收入 header）

**背景**：用家指兩個畫面「一高一低」，而且真正 HTML 顯示比旁邊（模擬器）細——雖然兩欄已經
50/50，但右邊預覽固定 1×（320 CSS px）而左邊 canvas 會放大，加上右邊 toolbar／tabs／foot
佔了三行，預覽區矮過左邊 stage。

**實作**
- 預覽 pane 改成同 `fitCanvas` 同一概念：`fitPreview()` 計 k，**reference＝左邊 canvas 的實際
  CSS 闊度**（兩邊畫面一樣大），再 clamp 到 pane 可用空間；外框 `.lvgl-preview-fit` 定尺寸、
  device `transform: scale(k)`；`320×240` 設計稿維持 1:1 比例縮放。
- 預覽模式**工具列／分頁收起**：項目／分頁改用 header 兩個 dropdown（唔另佔一行）；
  ＋項目、刪除、＋分頁、✕分頁、儲存、重新載入等只喺**編輯模式**出現。
- 兩個 card header 強制同高 40px；`fitCanvas` 扣埋 device padding/border（20+18）再四捨五入
  ——之前 CSS `max-width` 會再夾一次，canvas 會輕微變形（405×308 → 405×304、比例 1.333）。
- 預覽 foot 只顯示「即時預覽 · 已自動儲存 HH:MM」＋320×240 chip。

**驗證**
- Headless Chrome（1280×813、sim）量到：
  - card 兩邊 445×433、header 40/40、stage＝pane＝443×358 同一 y。
  - **canvas 405×304 @ y136；preview 404×303 @ y136**（top 相同、大小差 ≤1px、比例 1.333）。
  - 編輯模式：toolbar／tabs／CM 443×280／儲存 foot 正常；header dropdown 隱藏、dir chip 顯示。
  - JSON 模式往返正常；預覽 header dropdown 可切項目／分頁（加 page-2 → 切換 → 刪返 →
    磁碟只剩 page-1、start=page-1）。
- WebMaster pytest 全綠；未改 firmware。

**限制**
- 預覽縮放係 CSS transform（同 canvas 一樣做法）；極端細窗會 cap 0.5×。

### 7.621 2026-12-06（UI 風格提案：三系參考 → 3 個 HTML 設計項目 × 2 頁）

**背景**：用家提供三個「有特色、設計得不錯」的專案（RenderDock／A股 AMOLED 看板／餃子游），
要求按風格設計。用返 §7.616–7.620 建好的 HTML 設計目標流程落地。

**做法**
- 抽三系視覺語彙（色板／字級／節奏／元件語彙），各自落成 **320×240、繁中、2 頁**
  （主頁＋設定／狀態）：`ui_design/targets/renderdock-glass`、`ashare-amoled`、`dumpling-jade`。
- 內容用我們的裝置語言（渲染任務／管線階段／Pixel 幀率／Heap／PSRAM／燈鏈／設定…），
  只借鑒風格，無抄版面／素材。
- 設計文件 `docs/03_notes/ui-style-directions-2026-12-06.md`：每系色板 hex、節奏、
  我們的落法、**LVGL 落地需要補什麼**（等寬數字、漸層、正圓按鈕、彩色 group label）。
- 對比圖：`docs/assets/ui-style-proposals-2026-12-06.png`（三主頁 2×）＋
  `ui-style-secondary-2026-12-06.png`（三次頁）。

**驗證**
- 在 WebMaster `/#lvgl` 用「設計項目」下拉逐一預覽 6 頁；兩頁初版有溢出（RenderDock 主頁卡 2、
  A股設定尾行被裁），收間距後 6 頁全部 320×240 內完整顯示（2× 截圖核對）。
- `ui_design/targets` 仍唔入 build：`ui_spec check` 11 pages 0 error、`ui_page_pack --check`
  11 pages OK、baseline 18 檔一致；WebMaster pytest 全綠。

**未做**
- 未揀方向、未轉 `ui_design/pages/*.json`／theme；未上板。等用家揀邊個方向（或混搭）才實作。

### 7.622 2026-12-06（設計目標結構：一項目＝一完整設計；分頁分「主控／分頁」；＋項目返嚟）

**背景**：用家指三件事——(1) 選咗 RenderDock 玻璃風格；(2) 不同風格要用**不同項目**承接
（唔好一個項目開幾個分頁），並發現預覽介面**冇咗「＋項目」掣**；(3) 舊設計係「主頁＋
動態分頁分支」，但有時要**開機直接入某一頁**（例如當播放器而唔係 control panel），
所以每頁要有欄位標明「係主控畫面定係普通分頁」。

**實作**
- **項目／分頁模型確認**：一個項目＝一整個設計；三系風格本身已係三個項目（`renderdock-glass`／
  `ashare-amoled`／`dumpling-jade`），今次再喺 UI 講清楚，並喺**預覽 footer 補返 `＋ 項目`**
  （唔再收埋喺編輯模式）。預覽 footer 亦有 `★ 設為主控`。
- **分頁角色**：`pages[].role = home | page`；`project.json` 升 v2（`home` 欄＋每頁 `role`）。
  一個項目只有一個 `home`（server normalize：冇→第一頁、多個→只留第一個）；舊格式只有
  `start` 會自動當 `home` migrate。開項目＝入主控畫面；喺項目內切頁唔會改主控。
- 設主控：預覽 footer `★ 設為主控`／編輯分頁列 `★ 主控`；★ 標記出現喺分頁 dropdown／tabs。
  任何一頁都可以係主控（例：`renderdock-glass` 的 `player`——開機即播放器）。
- **RenderDock 項目重做**（按 `mp_Net-Core/slave/ui/lvgl` 需求：launcher 動態分頁＋三層導覽）：
  4 頁 `home`（主控控制台，列出播放器／設定／系統狀態／未啟用的 Pixel 實驗）／`player`（播放器）／
  `settings`（設定）／`status`（系統狀態）；全部玻璃卡、mint／amber／blue 狀態 chip。
- Server：`/api/lvgl/targets` 回 `home`＋`pages[].role`；PUT 收 `home`／`role`（舊 `start` 兼容）；
  新項目第一頁 role=home。
- 文件：`docs/02_guides/lvgl-studio.md`（項目 vs 分頁、role 表、project.json v2、API）、
  `ui_design/targets/README.md`、`docs/03_notes/ui-style-directions`（已選 RenderDock＋最終圖）、
  `ui-feature-matrix` §7.5。

**驗證**
- WebMaster pytest：**309 passed, 1 skipped**（targets CRUD 改 role/home 斷言＋新增
  home 規則／舊格式 migrate 測試）。
- Headless Chrome：renderdock 分頁 dropdown 顯示 `★ 主頁`；選 `player` 後 `★ 設為主控` 可按 →
  `project.json home=player`、roles 交換、dropdown 變 `★ 播放器`；reload 後再開該項目**直接入
  播放器**（證明「開機入主控」語義）；再設返 `home` 成功。
- `＋ 項目` 實測：建立「UI 測試項目」（1 頁、role home）→ 項目清單 5 個 → 已刪除測試項目。
- RenderDock 4 頁 320×240 預覽正常；`ui_spec` 11 pages 0 error、page pack 11 pages OK、
  baseline 18 檔一致。
- 未改 firmware、未轉 `ui_design/pages`、未上板。

**未做**
- RenderDock 方向落 `ui_design/pages/*.json`＋theme token（下一步）；HTML 稿仍係 320×240
  設計目標，唔入 build。

### 7.623 2026-12-06（LVGL 工具化：頂部「設計項目（風格）」bar＋左邊 HTML 設計模擬器）

**背景**：用家指見唔到「以風格分開的項目選擇按鈕」，而且項目切換要同模擬器一齊；
並強調呢個係**工具**——先在模擬器做好，之後才翻譯去核心，唔需要考慮 firmware 整合。

**實作**
- 頂部「設計項目（風格）」bar：每個項目一個掣（名＋頁數）＋ `＋ 項目`；撳一個＝項目＋分頁＋
  左右兩邊一次過切（取代原本 preview header 項目 dropdown 同 footer ＋項目）。
- 左邊由 canvas／ui_design JSON 模擬器 → **HTML 設計模擬器**（same-origin iframe）：
  - `fitScreens()` 左右同一個 scale（各自放得入自己格）＋ translateY 對齊 top；
  - focus 環由模擬器注入；旋鈕／←→ 移焦點；確認＝跳頁／click；返回＝返主控；
  - 稿件約定：`data-page`（跳頁）／`data-action="home"`（返主控）／`data-nav`（可聚焦）／
    `button`·`a` 自動入清單；唔使寫 JS。
- 左邊頁面 select 同右邊分頁 select 同步；左 footer 顯示頁名／焦點／「主控畫面｜分頁」。
- 移除舊 canvas 渲染器同 78-lvfont 字型庫（已無用）；JSON 模式（ui_design JSON／樹／版本）
  保留但唔再影響左邊；JSON 頁面 select 移入 JSON 工具列。
- RenderDock／A股／餃子游頁面加 `data-page`／`data-action`，做「主控→分頁→返回」模擬示範。

**驗證**
- WebMaster pytest：**309 passed, 1 skipped**（frontend 模組清單／SPA 結構測試更新）。
- Headless Chrome：項目 bar 4 個掣；撳 RenderDock → 左右同時切到 home（379×284、top 一致）；
  焦點 1/3 `→ player`；確認 → 左右一齊轉 player（footer「分頁」）；返回 → 主控；
  左右分頁 select 同步；頁名／焦點／主控 chip 正常。
- `ui_spec` 11 pages 0 error、`ui_page_pack --check` OK、baseline 18 檔一致；未改 firmware。

**未做**
- 翻譯去 `ui_design/pages/*.json`／C（下一步）；模擬器唔支援真正滾動容器／動畫（HTML 本身有）。

### 7.624 2026-12-06（設計項目選擇：膠囊按鈕 → 下拉選單）

**背景**：用家要求唔好用膠囊／pill 按鈕揀項目，改用**下拉選單**。

**實作**
- 頂部「設計項目」bar：`#lvglProjSel` `<select>`（`名稱（N 頁）`）＋ `＋ 項目`；保留
  「揀項目 → 模擬器＋設計目標＋分頁一齊切」行為。移除 pill 按鈕 render／CSS。
- 同步影響：`renderProjBar()` → `renderProjSel()`；binding 改 `change`；其他（專案／主控／
  模擬器）不變。

**驗證**
- WebMaster pytest：**309 passed, 1 skipped**。
- Headless Chrome：下拉 4 個選項；由 A股 揀 RenderDock → 左右同時切 home（分頁 select 同步、
  焦點 1/3 `→ player`）；＋項目仍在。
- uitags：`ui_spec` 11 pages 0 err、page pack OK、baseline 一致；未改 firmware、未上板。

### 7.625 2026-12-06（RenderDock 設計項目：9 頁全補齊）

**背景**：用家選定 RenderDock 玻璃風格後，要求「把所有分頁補齊」。

**實作**
- `renderdock-glass` 由 4 頁 → **9 頁**：
  - `home`（★ 主控控制台）：改為 **8 行分頁清單**（可捲、focus 可 scrollIntoView）；
  - 原有 `player`／`settings`／`status` 保留（status 加 ‹ 返回）；
  - 新增 5 頁：`control`（亮度／OSD／模式 + 3 格數值）、`pixel`（4 模式狀態：執行中／排隊／
    已暫停／待機）、`lab`（RGB WS2812／APA102／PCA9685 三介面）、`network`（Wi-Fi／IP／RSSI＋
    ESP-NOW 節點 3/8）、`remote`（usb0/tcp1/ws0 幀數＋Sync Breath 進度）。
  - 每頁加 `data-action="home"`（‹ 返回）＋底部 3 格 mini tiles；全部 320×240 無溢出。
- 文件：風格提案 note 更新 9 頁＋全頁 montage（`docs/assets/ui-renderdock-pages-2026-12-06.png`）。

**驗證**
- 用 WebMaster 模擬器逐頁行：home 焦點 1/8 → 旋鈕 → 控制面板 → 確認 → 左右同步轉頁 →
  返回主控；分頁 select 9 項（★ 主頁）。
- 量度 9 頁 iframe 內容：全部 320×240、scrollHeight/Width 無溢出。
- WebMaster pytest：309 passed, 1 skipped；ui_spec／page pack／baseline 全過（targets 唔入 build）。
- 未修改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.626 2026-12-06（LVGL 工具：一個模擬器＋主控滾動選單＋四個操作）

**背景**：用家三個問題——(1) 操作唔到，變成有兩個模擬器、兩邊行為唔同；
(2) 主控畫面一頁顯示晒所有嘢太擠，螢幕細，應該用滾動選單；
(3) 介面操作只有四個按鈕／四個操作，參考舊項目設計理念。

**實作**
- **取消右邊第二個模擬器**：右邊「設計目標」只做 **HTML 編輯器（預設）／JSON**；
  可以操作嘅畫面只有左邊一個。刪 preview pane／preview foot／`renderPreview`／
  `schedulePreview`／`#lvglPreviewPageSel`；`fitScreens` 只計模擬器。
- **操作只有四個**：旋鈕 ◀／旋鈕 ▶／確認／返回（鍵盤 ←→／Enter／Esc 同步）；
  模擬器 iframe **唔再接收滑鼠 click**（同舊項目 encoder 操作一致）。
- **主控頁改滾動選單**：8 個分頁、每行約 46px，一屏約 3–4 行，其餘 scroll；
  focus 移動會 `scrollIntoView`（實測 focus 6/8 時 scrollTop 70）。
- 編輯器常駐（HTML mode 唔再有 preview 切換）；左 header 按鈕改 `HTML`／`JSON`；
  右邊分頁 tabs 與左邊分頁 select 同步。
- 文件：`docs/02_guides/lvgl-studio.md`（單模擬器／四操作／滾動選單）、ui-feature-matrix；
  截圖更新 `docs/assets/ui-simulator-2026-12-06.png`。

**驗證**
- Headless Chrome：冇 `#lvglPreviewFrame`；home 清單 scrollHeight 318 > client 168（可捲）；
  旋鈕 ×5 → focus 6/8、scrollTop 70 → 確認入 remote → 返回主控；右邊編輯器顯示 HTML。
- WebMaster pytest：**309 passed, 1 skipped**。
- ui_spec 11 pages 0 err、page pack OK、baseline 一致；未改 firmware、未翻譯去 pages。

### 7.627 2026-12-06（LVGL 工具回到「兩種格式」：左 LV 模擬器、右 HTML 設計）

**背景**：用家澄清——唔係要只有一個畫面，而係要**兩種格式各自一個畫面**：
左邊 LVGL 模擬器（`ui_design` 真實資料源）、右邊 HTML 設計（彈性大、改得快）。
工作流：先改 HTML 風格，再一步一步令 LV（`ui_design`→firmware）跟上；風格其他人已設計好，
所以落地相對容易，但唔係一開始兩邊就一樣。

**實作**
- 還原 LVGL 視圖（由 b3f9780）：左邊 **canvas LVGL 模擬器**（`78-lvfont.js` 真機 `.bin` 字型、
  `ui_design` JSON、focus／list 導覽、頁面 select、theme），右邊 **HTML 設計**（項目＋分頁預覽、
  `編輯` 切 HTML 編輯器、`JSON` 切 ui_design JSON／樹／版本）。
- 保留：HTML 主控頁**滾動選單**（8 行、一屏 3–4 行）；**操作只有四個**（旋鈕◀／▶、確認、返回）；
  **canvas 唔接受滑鼠點擊**。
- 版面：左右各半、畫面同尺寸對齊；header 單行唔換行；項目下拉 label 只顯示名稱（頁數放 title）。
- 文件：`lvgl-studio.md` 重寫成「兩種格式」；matrix／style note／status／AGENTS 更新；
  截圖更新 `docs/assets/ui-simulator-2026-12-06.png`。

**驗證**
- Headless Chrome：左邊 canvas 有畫（pixel sample 非空、focus 1/10 `menu:pixel_controller`）；
  右邊 HTML 預覽 RenderDock home（9 分頁 dropdown）；旋鈕 ×2 → 左邊 focus 3/10，右邊
  preview src 不變（兩邊獨立）；`編輯`／`JSON` 切換正常。
- WebMaster pytest：**309 passed, 1 skipped**。
- ui_spec 11 pages 0 err、page pack OK、baseline 一致；未改 firmware、未翻譯去 pages。

### 7.628 2026-12-06（回到「左右都顯示設計」那版：9 頁＋頂部風格下拉）

**背景**：上一版（7.627）退得太遠——回到最初 LV canvas（`ui_design`）＋右邊 HTML，變成
睇唔到風格／揀唔到項目（只見到最原初版本）。用家只要回到**一回合前**：左右都顯示設計、
頂部可以揀風格那版。

**實作**
- 還原 5e07b3c 的視圖（9 頁＋頂部「設計項目」下拉＋＋項目）：左邊 **設計模擬器**（HTML 設計稿，
  focus／導覽）、右邊 **HTML 設計目標**（預覽／編輯），兩邊同一項目／分頁同步。
- 保留：主控頁**滾動選單**、**操作只有四個**、**模擬畫面唔食滑鼠點擊**。
- 移除：LV canvas 模擬器＋`78-lvfont.js`（上一版加返嘅嘢）。
- 文件：`lvgl-studio.md` 改回「左右都顯示設計」；matrix／style note／status／AGENTS；
  截圖更新。

**驗證**
- Headless Chrome：頂部下拉 4 個項目；揀 RenderDock → 左 6.1k HTML、右 preview 11.3k、
  兩邊都係 home；確認 → 左右一齊去 player；返回 → 主控；模擬操作只有 4 個。
- WebMaster pytest：**309 passed, 1 skipped**；ui_spec 11 pages 0 err、page pack OK、baseline 一致。
- 未改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.629 2026-12-06（UI 上移除「返回」：返回係機身操作，唔係畫面元素）

**背景**：用家指裝置唔係觸控，UI 上唔應該有「返回」；返回係實體按鍵／旋鈕操作。

**實作**
- RenderDock 全部 8 個分頁移除 `‹ 返回`（`data-action="home"` span）；標題改為**絕對置中**。
- 其他設計項目同步：A股 AMOLED 設定頁移除返回、標題置中；餃子游設定頁移除底部「返回」pill。
- 保留 `data-action="home"` 支援（其他用途），但文件寫明**唔好用嚟畫返回掣**；
  返回由模擬器四個操作／真機按鍵直接返主控。
- 文件：lvgl-studio.md（§2 新規則＋§3.1 設計稿約定）、targets README、matrix、style note、
  status、AGENTS；9 頁 montage 更新 `docs/assets/ui-renderdock-pages-2026-12-06.png`。

**驗證**
- 9 頁 320×240 量度無溢出；每頁 `[data-action="home"]` 元素數 = 0；標題置中。
- 模擬器：主控 focus 2/8 → 確認入控制面板（分頁冇焦點項目）→ 按「返回」返主控（左右同步）。
- WebMaster pytest：309 passed, 1 skipped；ui_spec 11 pages 0 err、page pack OK、baseline 一致。
- 未改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.630 2026-12-06（滾動選單：focus 環與最頂／最底邊框唔再被遮蓋）

**背景**：用家指滾動邏輯入面，最頂／最高嗰項嘅淺色邊框無法完整顯示、被遮住。

**原因**：focus 環用 `outline`（畫喺元素外面），清單 `overflow-y:auto` 會喺 scrollport
邊界剪走；最頂／最底嗰項亦貼住邊界，1px 邊框被切一半。

**實作**
- focus 環改 **inset box-shadow**（`inset 0 0 0 3px #2fe0a8`＋內側微光），永遠畫喺元素內部，
  滾動唔會被剪。
- 主控清單 `.list` 加 `padding:3px 0`＋`scroll-padding:6px 0`，`.item` 加 `scroll-margin:5px 0`；
  focus 捲到最頂／最底時仍留有邊距，淺色邊框完整。
- 文件：lvgl-studio.md（focus 環／滾動邊距規則）、status、AGENTS；截圖更新
  （`ui-simulator` 同 9 頁 montage）。

**驗證**
- 模擬器：focus 1/8（最頂）與 8/8（最底，scrollTop=156=scrollMax）截圖，focus 環四邊完整，
  第一行同最後一行邊框冇被切。
- WebMaster pytest：309 passed, 1 skipped；ui_spec 11 pages 0 err、page pack OK、baseline 一致。
- 未改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.630 2026-12-06（滾動選單：最頂焦點環被 clip 修正）

**背景**：用家指主控頁的滾動清單，最頂／最上邊的淺色邊框（focus 環）被容器遮蓋，無法完整顯示。

**原因**：`.list` 係 `overflow-y:auto` 的 scroll container，clip 邊界就係 viewport；focus 環要
3px outline＋2px offset＋6px 光暈（≈11px），原本只有 3px padding＋5px scroll-margin，所以第一行
最頂同左右的光暈被切走。

**實作**（`renderdock-glass/pages/home.html`）
- `.list` padding 由 `3px 0` 加到 `8px 7px`；`scroll-padding: 9px 7px`。
- `.item` `scroll-margin: 9px 7px`（捲動時焦點項目都保持呢個距離）。
- 保留 `overflow-y:auto`／隱藏 scrollbar；行高／可見行數不變（一屏約 3.5 行）。

**驗證**
- 模擬器（左邊）主控：焦點 1/8 時第一行 focus 環四邊完整；焦點 8/8（設定）時最後一行
  焦點環完整，最底有 8px 緩衝。
- 9 頁 320×240 無溢出；WebMaster pytest 309 passed, 1 skipped；
  ui_spec 11 pages 0 err、page pack OK、baseline 一致。
- 9 頁 montage 同工具截圖更新；未改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.631 2026-12-06（第一頁改成控制面板：模式／計時／亮度，暫時無播放器）

**背景**：用家要求第一頁＝**控制面板**，暫時唔需要播放器；控制面板只顯示不同的模式、
計時、亮度，其他按鈕暫時不需要（參考原本控制面板的佈局）。

**實作**
- `renderdock-glass` 的 `home` 重寫成 **控制面板**（role home，第一頁／開機進入）：
  - 模式卡：4 個模式（Sweet Rain 執行中／Aurora 排隊／Ember 已暫停／Tide 待機），
    每行 `data-nav`（旋鈕揀模式）；
  - 計時卡：`00:30` 倒數、每 20 ms 節拍、60% 進度；
  - 亮度卡：65%＋bar；
  - **冇播放器、冇設定／網路等按鈕**（其他分頁暫時只喺頁面 select 見到）。
- 刪除 `player`（播放器）同獨立 `control` 頁；項目由 9 頁 → **7 頁**（home 控制面板＋
  pixel／lab／network／remote／status／settings）。
- 版面由 272px 收到 **240px**（模式列 padding 3px、header 去 subtitle、glass padding 4px）：
  一頁完整顯示，唔需要 scroll。
- 模擬器 focus label 對模式列顯示 `.mname`（例：`Sweet Rain`）而唔係整行文字。
- 文件／assets：style note（7 頁＋home 控制面板）、status、AGENTS；montage／工具截圖更新。

**驗證**
- 模擬器：項目 7 頁、第一頁「控制面板」、焦點 1/4 `Sweet Rain`；縮放後 320×240 無溢出。
- WebMaster pytest：309 passed, 1 skipped；ui_spec 11 pages 0 err、page pack OK、baseline 一致。
- 未改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.632 2026-12-06（保留開頭選擇頁；選單第一項＝控制面板）

**背景**：用家更正——**開頭選擇頁（控制台）要保留**，只係它眾多選項中的**第一項**應該係
控制面板（上一版 7.631 錯誤地把控制面板變咗第一頁、刪走選單）。

**實作**
- `home` 還原為**控制台選單**（★ 主控、滾動選單、7 項）：第一項＝**控制面板**（`data-page="control"`），
  之後 Pixel 實驗／PixelLab／網路／遠端遙控／系統狀態／設定；**播放器已移除**。
- 新增 `control` 分頁：之前做好的控制面板設計（模式 4 個、計時 00:30、亮度 65%），role=page。
- `project.json`：8 頁（home role=home ＋ control／pixel／lab／network／remote／status／settings）。
- 文件和 assets：style note（8 頁）、status、AGENTS；montage／工具截圖更新。

**驗證**
- 模擬器：項目 8 頁、第一頁「主頁」清單 7 項、第一項控制面板（焦點 1/7）；
  確認 → control 頁（焦點 1/4 Sweet Rain）→ 返回 → 主頁。
- 8 頁 320×240 量度無溢出；WebMaster pytest 309 passed, 1 skipped；
  ui_spec 11 pages 0 err、page pack OK、baseline 一致。
- 未改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.633 2026-12-06（控制面板：iOS 輪式模式選擇＋可調亮度）

**背景**：用家參考 `mp_Net-Core/slave/ui/lvgl/page/control_panel.py`（原本：左邊模式 list、
右邊亮度 slider、倒數 arc）。要求：控制面板要**選模式＋控制亮度**；模式顯示要夠矚目；
只需要**上一個／下一個**，運行中的模式永遠在焦點位置——好似 iOS 日期輪選單。

**實作**（`renderdock-glass/pages/control.html`）
- 模式卡改 **3 行輪式**：上一個（Aurora，dim）／目前（Sweet Rain，大字＋mint 焦點帶＋執行中）／
  下一個（Ember，dim）＋右上 `1 / 4`；用上下漸變遮罩做出輪感。
- **亮度卡**：65%＋雙色 bar，標「旋鈕調整」；可聚焦（data-nav）。
- 計時卡保留（00:30、倒數中、每 20 ms 節拍）。
- 焦點只有兩個（模式輪、亮度），維持四操作；UI 上冇返回掣。
- 模擬器 focus label 支援 `.nm`（顯示 Sweet Rain；之前會連整行文字）。
- 文件：style note／status／AGENTS；montage／工具截圖更新。

**驗證**
- control 頁 320×240 無溢出；焦點 1/2 `Sweet Rain`；頁面 select 有 control。
- 8 頁全部 320×240；WebMaster pytest 309 passed, 1 skipped；
  ui_spec 11 pages 0 err、page pack OK、baseline 一致。
- 未改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.634 2026-12-06（控制面板兩段式操作＋保留列表版）

**背景**：用家指操作未完善——應該「進入後先選操作區塊，然後再設置數值」；而家只能選區塊。
同時要保留上一個版本（列表式）讓他可以揀。

**實作**
- **模擬器支援兩段式調整**（`79-lvgl.js`）：
  - `data-edit="mode"|"brightness"`：確認＝進入調整（focus 環轉琥珀、footer「調整中：⋯」）；
  - 調整中旋鈕＝呼叫頁面 `window.simAdjust(kind, delta)`，唔會搬焦點；確認＝完成；
  - 返回鍵調整中先離開調整；頁面渲染由頁面自己負責（唔會改 HTML 檔）。
- `control`（輪式）：模式輪＋亮度卡都可 `data-edit`；頁面 script 實作模式輪（prev/cur/next／
  `1-4`）同亮度（65%±5，bar 同步）。
- **保留列表版**：新增 `control-list`（上一版 4 行模式 list＋計時＋亮度），role=page；
  頁面有亮度 `data-edit`＋script（模式列維持 focus）。
- 項目 9 頁：home＋control（輪式）＋control-list（列表）＋pixel／lab／network／remote／status／settings。
- home 副標改「7 項」（選單 7 個入口）；模擬器 focus label 對 data-edit 顯示「模式／亮度」。
- 文件／assets：guide §3.1／§5、style note、status、AGENTS；新增
  `docs/assets/ui-control-edit-2026-12-06.png`（調整中截圖）、montage／工具截圖更新。

**驗證**
- 輪式：焦點 1/2「模式」→ 確認（調整中：模式）→ 旋鈕 → Sweet Rain→Ember（prev/next、3/4 同步）
  → 確認完成；焦點 2/2「亮度」→ 確認 → 旋鈕 → 65→70%（bar 同步）→ 確認完成。
- 列表版：亮度卡可調整；9 頁 320×240 無溢出。
- WebMaster pytest：309 passed, 1 skipped；ui_spec 11 pages 0 err、page pack OK、baseline 一致。
- 未改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.635 2026-12-06（控制面板：外框選取、確認才切換、原點、計時進度、亮度 0–31）

**背景**：用家四個修正——(1) 選取區應該是**整個外框**，進入後才亮裏面的框（而家直接選內框）；
(2) 旋鈕只移動選擇，**按確認才真正切換**；用原點表達目前運行模式（選擇中唔好跳走）；
(3) 計時要有**進度條**（跟之前版本）；(4) 亮度**唔係 0–100**，舊 project 是 0–31。

**實作**
- 模式卡（外框）＝可選取單位 `data-edit="mode"`；`.cur`（內框）只在 `sim-editing` 時亮
  （頁面 CSS `.modecard.sim-editing .cur` 琥珀內框）。亮度卡同理（外框 select、內 track 亮）。
- 頁面 script 分 `active`（運行模式）／`cursor`（待選）：
  - 旋鈕只移動 `cursor`；中心輪顯示待選、**原點（mint）留在 active 模式嗰行**（前／後行都會顯示）；
  - footer 提示「現在：X · 確認切換」；
  - 確認（`simCommit`）才 `active = cursor`，原點移到新行；返回（唔 commit）＝取消選擇。
- 模擬器新增 `window.simEnter/simCommit` hook（`simAdjust` 只改待選值）。
- 計時卡加回進度條（60%）。
- 亮度改 0–31：預設 20 / 31，旋鈕 ±1，bar 按比例；列表版同步（20 / 31）。
- 9 頁 320×240 無溢出；文件／assets 更新（含選擇中截圖）。

**驗證**
- 輪式：焦點「模式」（外框 mint）→ 確認（外框＋內框琥珀）→ 旋鈕（Sweet Rain→Ember；原點
  仍在 Sweet Rain、footer 現在：Sweet Rain）→ 確認（原點移到 Ember）→ 完成。
- 亮度：20 / 31 → 確認 → 旋鈕 → 21…31（bar 同步）。9 頁全部 320×240。
- WebMaster pytest 309 passed, 1 skipped；ui_spec 11 pages 0 err、page pack OK、baseline 一致。
- 未改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.636 2026-12-06（控制面板收斂：內框唔變色、去「執行中」、灰→綠點、點統一左邊）

**背景**：用家三個修正——
(1) 模式選完之後，內框唔需要再改顏色（外框已經表示切換，能力已足夠）；
(2) 「執行中」chip 仍然跟住選擇走，好跳脫；而且綠點唔是人人都有——應該全部預設灰色、
    選中才變綠，咁就唔需要「執行中」字；
(3) 上下移動時綠點一時在文字左邊、一時在右邊。

**實作**（`renderdock-glass/pages/control.html`）
- 移除 `.modecard.sim-editing .cur`／`.bcard.sim-editing .track` 內框變色；只剩模擬器外框環。
- 移除中心行「執行中」chip；綠點即係「已選中（運行）模式」。
- 三行（前／中／後）都固定喺**文字左邊**一粒 `.dot`：預設 `#3d4450` 灰，`active` 那行 `.on` 綠；
  點用固定尺寸，唔會因為隱藏／出現而令文字左右跳。
- 旋鈕只移 `cursor`；綠點跟 `active`；確認 `active=cursor` 後綠點移到新行；footer 選擇時顯示
  「現在：X · 確認切換」。
- 計時卡高度 38→42、`.track` 加 `flex:0 0 auto`（之前 flex 收縮成 0，進度條睇唔到）。
- 9 頁 320×240 無溢出；文件／assets（正常＋選擇中截圖）更新。

**驗證**
- 正常：Aurora 灰／Sweet Rain 綠／Ember 灰、無「執行中」chip、計時進度條 4px 可見。
- 選擇中：游標移到 Ember（中心）、Sweet Rain（上一行）綠點、footer 現在：Sweet Rain；
  確認後綠點移到 Ember；返回取消。
- WebMaster pytest 309 passed, 1 skipped；ui_spec 11 pages 0 err、page pack OK、baseline 一致。
- 未改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.637 2026-12-06（控制面板排版：文字等長居中、點對齊；亮度逐格 31 格）

**背景**：用家兩個細節——
(1) 因為完全居中，模式文字長短唔一，點的左右位置會跟住變；要求先量度所有文字，
    補到一樣長度再居中（點排成同一垂直線）；
(2) 亮度要用「一格一格」的設計（旋鈕一格一格調）。

**實作**（`renderdock-glass/pages/control.html`）
- 模式三行（前／中／後）用同一個 `.wcell`（寬度由 JS 量度最長模式名＋dot/gap/padding 計算，
  設 CSS 變數 `--wcell`，clamp 150–230px）；dot 固定左邊、label `flex:1;text-align:center`，
  三粒點量到同一 x（實測 96/96/96px）。
- 外層透明邊框對齊中心行（1px border）避免 1px 偏差。
- 亮度改 **31 格 segmented**（0–31，每格＝旋鈕一步）：`#bSegs` 由 JS 建 31 個 `i`，
  `on` 亮綠、其餘灰；數值仍然顯示 `20 / 31`。
- 亮度卡高度 36→38；計時進度條保留。
- 9 頁 320×240 無溢出；assets（正常／選擇中截圖）更新。

**驗證**
- 量度：三粒 dot left 都是 96px；label 起點 110/111/110（≤1px）。
- 亮度：31 格、亮 20 格；旋鈕 ±1 逐格加減。
- 選擇中：游標 Ember、Sweet Rain 綠點、footer 現在：Sweet Rain；確認後綠點移 Ember。
- WebMaster pytest 309 passed, 1 skipped；ui_spec 11 pages 0 err、page pack OK、baseline 一致。
- 未改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.638 2026-12-06（模式輪回復半弧形：透視收縮＋中心半圓 pill）

**背景**：用家指把欄寬統一後，模式輪變成「一條直板」，失去中間聚焦的半弧形體驗。

**實作**（`renderdock-glass/pages/control.html`）
- `.wheel` 加 `perspective:420px`；上下行 `.wrow.p/.n` 用 `rotateX(±24deg) scale(.9)`＋
  `opacity:.62`，中心行 `.wrow.c` 不動 → 視覺上係圓筒／半弧形，中心聚焦。
- 中心行 pill 由 `border-radius:11px` 改 **23px**（半圓端），配合透視更似 iOS 選取器。
- 上下行加入漸變遮罩（10px），加強捲入感；上下行的點縮到 5px、中心 8px，保留「點在左邊」。
- 點仍然由量度欄寬定位（中心 96px、上下約 102px，因縮放自然向中心靠攏＝弧形），
  唔會再左右亂跳。
- 9 頁 320×240 無溢出；assets（正常／選擇中）更新。

**驗證**
- 1x：中心 Sweet Rain pill（mint 亮）、Aurora/Ember 縮小變暗並向中心收；外框選取環正常。
- 選擇中：游標 Ember、Sweet Rain 綠點（上一行）、footer 現在：Sweet Rain；確認後綠點移 Ember。
- WebMaster pytest 309 passed, 1 skipped；ui_spec 11 pages 0 err、page pack OK、baseline 一致。
- 未改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.639 2026-12-06（模式輪＝真 iOS 日期輪：中間大、上下細；取消膠囊改貫穿漸變帶）

**背景**：用家澄清「半弧」不是選框的圓角，而是 iOS 日期元件那種**中間大、上下細**的輪；
因為中間大，它的點應該向外一點、上下點向內一點。上一版把文字硬對齊令點也對齊，變得死板。
另外綠色的膠囊框可以不要（限制左右空間），改用**左右貫穿的淺色漸變**會更一體。

**實作**（`renderdock-glass/pages/control.html`）
- 移除 `--wcell` 量度／共同欄寬；三行改為內容置中：中心 label 17.5px bold、上下 8.5px；
  中心點 9px、上下點 4.5px。因為中心內容更闊，中心點自然向外，上下點向內——形成弧。
- 取消綠色膠囊（`.cur` 背景／邊框）；中心行用 **左右貫穿** 的橫向漸變帶
  `linear-gradient(90deg, transparent, #3ddc9712 20%, #42c2ff10 50%, …)`，兩邊 bleed 出 card。
- 保留上下行 `rotateX(±16deg) scale(.86)`、opacity .55 同 8px 漸變遮罩（更似 iOS 輪）。
- 確認／待選行為不變（綠點跟 active、確認才切換；亮度 31 格、計時進度條）。
- 9 頁 320×240 無溢出；assets（正常／選擇中）更新。

**驗證**
- 點位置：中心約 103px、上下約 143px（1x，弧形收攏）；中心字 17.5px、上下 8.5px。
- 中心漸變帶左右貫穿 card；無膠囊邊框。
- 選擇中：游標 Ember、Sweet Rain 綠點、footer 現在：Sweet Rain；確認後綠點移 Ember。
- WebMaster pytest 309 passed, 1 skipped；ui_spec 11 pages 0 err、page pack OK、baseline 一致。
- 未改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.640 2026-12-06（維持 iOS 弧形＋點唔再被文字長度推走）

**背景**：用家滿意中間大、上下細的 iOS 弧形，但指文字長度仍會影響原點位置（之前試過
統一欄寬但變成死板直線；今次要在**保留弧形**的前提下解決文字長短推走點的問題）。

**實作**（`renderdock-glass/pages/control.html`）
- 每個**行大小**各自量度最長模式名：中心用 17.5px bold、上下用 8.5px，計出兩個固定欄寬
  `--wcell-c`（約 129px）／`--wcell-s`（約 84px），套落 `.wcell.c/.s`。
- dot 在固定欄寬內左邊、label `flex:1` 置中：**換唔同模式名，點位置都唔變**；
  而中心欄闊過上下欄 → 中心點仍自然向外、上下點向內（弧形保留）。
- 中心大字、上下細字、`rotateX(±16deg) scale(.86)`、貫穿漸變帶、無膠囊全部保留。
- 9 頁 320×240 無溢出；assets（正常／選擇中）更新。

**驗證**
- 連續轉 4 次模式，量三粒點 left 都固定（132/101/132，1x）；文字由 Aurora→Sweet Rain→…
  點都唔會左右跳。
- 弧形仍在：中心點 101、上下 132（中心向外約 31px）。
- 選擇中：游標 Ember、Sweet Rain 綠點、footer 現在：Sweet Rain。
- WebMaster pytest 309 passed, 1 skipped；ui_spec 11 pages 0 err、page pack OK、baseline 一致。
- 未改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.641 2026-12-06（模式輪加輕微滾動動畫；點固定唔郁）

**背景**：原點位置已固定，用家希望上下撥動時加少少動畫，令切換有輪式手感。

**實作**（`renderdock-glass/pages/control.html`）
- 撥動模式（`simAdjust("mode", ±1)`）時，`.wheel` 加 `roll-up`／`roll-down` class：
  `.wcell` 內容由 ±5px 輕微滾入＋淡出→淡入，`160ms ease-out`；190ms 後移除 class。
- 內容滾動、**點保持原位**（`.dot` 唔喺動畫範圍）；中心點變綠時加 `dotPulse 280ms`。
- 亮度、計時、佈局不變；9 頁 320×240 無溢出。

**驗證**
- 撥動後 40ms：`.wheel` = `wheel roll-up`，三個 `.wcell` 各 1 個 animation；260ms 後 class 已移除。
- 靜態版面同尺寸不變（240px）；WebMaster pytest 309 passed, 1 skipped；
  ui_spec 11 pages 0 err、page pack OK、baseline 一致。
- 未改 firmware、未翻譯去 `ui_design/pages`、未上板。

### 7.642 2026-12-06（實機 Control-Panel-F：MAC／UI 熱載入／配對現況盤點）

**背景**：用家要求把現在畫面放進連接中的機器、記下 MAC，並先檢查配對與取模式邏輯。

**實機**（esptool＋NC4 實讀）
- ESP32-S3 **Control-Panel-F**、`/dev/cu.usbmodem11401`、**MAC `68:EE:8F:41:98:30`**、
  cid `0x9830`、fw `0ed125c`／app `4dcfc745`、16 MB flash、ST7789 320×240、11 頁 light theme。
- 記錄在 `docs/03_notes/control-panel-f-device-2026-12-06.md`。

**把 RenderDock 控制面板上屏（FAT 熱載入）**
- 翻成 LVGL spec（`ui_design/targets/renderdock-glass/fw/control_panel.json`，唔入 build），
  經 WebMaster 檔案 API 上傳 `/ui/pages/control_panel.json`（實際 `/data/ui/...`）＋
  `/ui/start`=control_panel，再 reboot。
- 結果：`display.ui={page:"control_panel", src:"fat", reloads:1, errors:0}` —— 已由 FAT 載入上屏。
- 限制：spec 冇 iOS 輪式動畫；`disp.brightness` 實機 0–100（設計稿 0–31）；`nav=0`
  （模式列 label 未入焦點、slider 未有 edit 行為）。

**配對／取模式盤點**
- ✅ 0x100D/0x100E 發現（抖動＋去重）、0x1016 SET_MASTER（NVS master_cid＋套 decoder）、
  0x3101/0x3102 模式清單。
- ❌ 0x3107/0x3108 模式細節；❌ 配對語意（0xFFFF 解除／雙邊對稱／0x1101 驗證／衝突政策）；
  ❌ 配對 UI。
- 參考：`mp_Net-Core` 的 `net_actions.py`／`remote.py`／`todo/04`、`todo/05`（107 tests）。

**驗證**
- MAC 由 esptool `read_mac` 實讀；reboot 後 `up_s` 重設、UI 由 FAT 載入。
- WebMaster pytest 未受影響（純文件／設計稿）；ui_spec／page pack／baseline 照跑。
- 未改 firmware、未 flash、未上板。

### 7.643 2026-12-06（實機操作改用網頁 API：0x100D 取 MAC，免 esptool）

**背景**：用家指可以直接用 WebMaster 的網頁 API 執行，權限需求更少。

**實作／驗證**
- MAC 改用 `POST /api/cmd {"cmd":"0x100D","payload_hex":"01ffff000000","expect":["0x100E"]}`
  → 解 `0x100E`：cid `0x9830`、role=slave、MAC **`68:EE:8F:41:98:30`**（同 esptool 一致）。
- 其餘操作本來已係 HTTP API：`/api/connect`、`/api/status`、`/api/file`（頁面上傳）、
  `/api/reboot`。只有 WebMaster **程序本身**需要序列埠權限。
- 文件：`docs/03_notes/control-panel-f-device-2026-12-06.md` 加「MAC／身份：只用網頁 API」。

### 7.644 2026-12-06（兩塊實機配對實驗：discovery 0x100D／SET_MASTER 0x1016／解除）

**背景**：用家新增第二塊 ESP（SuperMini）作配對實驗場景，要求測試配對效果。

**做法**
- 兩塊板都重燒 `fw 9064b16`、**tests（IDs 0,1,2）＋WiFi** 映像（ESP-NOW 測試指令在 NC_TEST_ALLOW_2）。
- CP（Control-Panel-F，cid 0x9830，MAC 68:EE:8F:41:98:30）用 **bare（無 display）**：
  有 display＋WiFi 時 heap 只剩 ~16 KB，ESP-NOW init 會 timeout；bare 後 ~122 KB，init OK。
- SM（SuperMini，cid 0x52E4，MAC b4:3A:45:AD:52:E4）bare tests。
- 全部經 WebMaster HTTP API（0xF028 init ch1／0xF029 送 frame／0xF02A stats），冇用 esptool。

**結果（真機無線）**
- `0x100D` 由 CP 送出 → SM 收到並回 `0x100E`（cid 0x52E4、role slave、MAC b4:3a:45:ad:52:e4）；
  兩端 peers=1、hello 持續增長。
- 定向 `0x1016`（master=0x9830）→ 之後 SM 的 `0x1102` 回覆**位址變成 0x9830**（master 單播）；
  未配對時是 FFFF 廣播 → **配對效果可觀察**。
- 定向 `0x1016 FFFF` 解除 → 回覆位址回 FFFF → **可逆**。

**注意**
- 詳細 frames／hex 記錄在 `docs/03_notes/pairing-lab-2026-12-06.md`。
- CP 目前係 bare（冇畫面）；要「UI＋WiFi」同時存在，需再處理 LVGL／WiFi 的 internal heap 預算。
- 未改 firmware source；只燒測試映像。

### 7.645 2026-12-06（實機控制面板排版修正：字型變大後的重疊／裁切）

**背景**：用家指實機畫面同模擬器差很遠，主要是位置／大小／比例重疊。

**原因**
- 翻譯稿沿用 HTML 的細位（6.5–15.5px），但裝置只有 **16px 中文字**＋Montserrat 12/16/22/28；
  字一放大，原本貼邊的 row／bar 就互相壓住、底部被裁。
- 例如：模式卡 prev row 同中心 band 重疊、next row 超出卡片；計時卡 00:30（numL）壓住進度條。

**修正**（`ui_design/targets/renderdock-glass/fw/control_panel.json`）
- 模式卡 h104：模式標題 y6、prev y22、中心 band y40 h42、next y84（全部留 ≥4px 字高）；
  計數 `2 / 4` 移入 x250 避免出界。
- 計時卡 h46：00:30 改 numM、進度條 y40（不再壓字）。
- 亮度卡 h40：slider y24，label/value y4–5，全部留在卡內。
- CP 重燒 **release display**（無 tests／WiFi）令頁面可上屏；FAT `/ui/pages/control_panel.json`
  上傳新版，reboot 後 `page=control_panel, src=fat, errors=0`。
- 注意：`nav=0`（模式列仍係 label、slider 未入 nav）；頁面「真機硬件操作」送 0x1401 有到板，
  但 UI 未有 focus/事件，下一步要加 nav／action。

**驗證**
- 版面用 320×240 近似 render 檢查（無重疊）；實機 `display.ui` errors=0。
- pytest 309 passed；ui gates 不涉 build。
- 未改 firmware source；CP 暫時係 release display（WiFi 配對實驗要再燒 tests 版）。

### 7.646 2026-12-06（回到預設雙版面：左 LVGL JS 模擬器、右 HTML 設計）

**背景**：用家要求按預設計劃，一邊 LVGL 模擬器（JS 版）、一邊 HTML 版。

**工具**
- 由 `c9a0d44` 還原三個靜態檔：`static/index.html`、`static/js/78-lvfont.js`、
  `static/js/79-lvgl.js`；快取版號 `v=20261206lv1`。
- 版面：左邊 `#lvglScreen`（canvas 640×480 backing，320×240 邏輯，載入 `.bin` 字型）＝
  **LVGL JS 模擬器**；右邊 `#lvglPreviewFrame`＝**HTML 設計目標**（RenderDock）。
- 注意：左邊是 **JS 重新實作的 LVGL widget 子集**（canvas + binfont），**唔係真正 LVGL／WASM**；
  同實機仍有差異，但同一份 ui JSON／座標／字型，比 HTML 接近。

**頁面**
- 把翻譯稿（`ui_design/targets/renderdock-glass/fw/control_panel.json`）載入
  `ui_design/pages/control_panel.json`，左邊模擬器直接顯示同一頁；右邊 HTML 控制面板對照。
- `ui_spec check` 11 頁 0 err、page pack OK；baseline 已更新（embedded control_panel 改為翻譯稿）。
- 左邊 footer 仍顯示「焦點 —」＝ `nav=0`（模式列 label／slider 未入 nav），四個操作未有著力點。

**截圖**：`docs/assets/tool-lvgl-html-2026-12-06.png`。

### 7.647 2026-12-06（還原「設計項目」頂欄＋LVGL/HTML 雙版面；開源 LVGL JS 調研）

**工具**
- 在 LVGL Studio 頂部加回「設計項目」下拉 `#lvglProjSel`＋「＋ 項目」`#lvglProjAdd`；
  與右邊 HTML 設計的項目切換同步（`selectTarget`）；原本 c9a0d44 已有的
  新增／刪除項目、新增／刪除分頁、設為主控畫面按鈕全部仍在。
- 版面維持：左 `#lvglScreen`（LVGL JS canvas）、右 `#lvglPreviewFrame`（HTML 設計）。
- 截圖：`docs/assets/tool-lvgl-html-projbar-2026-12-06.png`。

**開源 LVGL JS 調研（未接入）**
- `lvgl/lv_web_emscripten`：官方 Emscripten port，真 LVGL→WebAssembly；要 emsdk 自行 build。
- `espressif/esp-claw` `tools/lua_lvgl_web_sim`：已 build 的 LVGL 9.5 wasm（Lua API），可省 build。
- `lvgl/lv_binding_js`：真 LVGL 的 JS binding（QuickJS／txiki，React 式 API），非瀏覽器 wasm。
- `@richardmcquiston01/lvgl-simulator`：純 TS 重新實作，唔係真 LVGL。
- 結論：要「真 LVGL」就要 build／接 wasm（官方 lv_web_emscripten 或 esp-claw 預編），
  不是 drop-in JS 檔；下一步再揀路線。

**驗證**
- 版面 reload 後兩個 pane 正常、項目下拉可切 RenderDock；pytest 309 passed, 1 skipped。
- 左邊 `nav=0` 仍未解（四操作未有 focus 對象）。

### 7.648 2026-12-06（真 LVGL WebAssembly：emsdk＋官方 port 已 build／驗證）

**背景**：用家選定路線 1（官方 lv_web_emscripten，真 LVGL wasm），要求開始。

**已完成**
- 安裝 emsdk **7.0.3**（`~/emsdk`）；`emcc --version` OK。
- Clone `lvgl/lv_web_emscripten`，LVGL submodule pin 到 **v9.6.0**（同 firmware）。
- 修正 build：關 LOTTIE／VECTOR_GRAPHIC／THORVG，移除 `lvgl_thorvg`；
  關 `SINGLE_FILE`（single-file base64 wasm decode 失敗）。
- Build 成功：`index.js` 360K、`index.wasm` 1.5M；瀏覽器實跑 LVGL v9.6.0 Widgets demo。
- 截圖 `docs/assets/lvgl-wasm-demo-2026-12-06.png`；重現步驟
  `docs/03_notes/lvgl-wasm-simulator.md`。

**未做（下一步）**
- 自訂 `sim_main.c`：320×240、讀 `ui_design` JSON、載入 `zh_hant_16.bin`、rotary/confirm 輸入。
- 接入 WebMaster 左 pane；先做 `control_panel` 一頁 proof。

**驗證**
- `emcc --version` → 7.0.3；wasm demo 畫面正常（非 JS 重寫）。
- 未改 repo firmware；build 全部在 `/tmp/lv_web_emscripten`。

### 7.649 2026-12-06（真 LVGL wasm 已接入 WebMaster 左 pane；control_panel 上畫）

**已完成**
- `sim_main.c`：SDL 320×240、cJSON 讀 page JSON、建 obj/label/slider/bar、
  載入 `zh_hant_16.bin`／`icons_16.bin`、SDL mouse/keyboard 入 group。
- 打包 `control_panel.json`＋字型做 `index.data`；build 出 `index.js` 371K、`index.wasm` 1.4M。
- 產物放入 `web_tools/webmaster/static/wasm/lvgl/`；WebMaster 左 pane 加
  `<iframe id="lvglWasmFrame">`＋「真 LVGL」切換（可切回 JS canvas）。
- 實機頁面（control_panel）在真 LVGL 9.6 wasm 內正常顯示：標題／模式卡／亮度 slider／計時卡。
- 截圖 `docs/assets/lvgl-wasm-in-webmaster-2026-12-06.png`；
  重建步驟 `web_tools/wasm/README.md`、source `web_tools/wasm/sim_main.c`。

**未做（下一步）**
- 左 pane 的 page 選擇／項目切換未通知 wasm（page 固定 control_panel）。
- rotary／confirm／back 未接 LVGL group；slider 值綁定／主題切換未做。
- 右邊 HTML 項目預設仍 A股；要同步 RenderDock（手動切）。

**驗證**
- pytest 309 passed, 1 skipped。
- 真 LVGL wasm 在 WebMaster iframe 內實際畫出我們的 control_panel JSON（非 JS 重寫）。

### 7.650 2026-12-06（wasm 左 pane：頁面切換＋四操作可用）

**已完成**
- wasm 打包全部 `ui_design/pages/*.json` 做 `/data/pages/`；新增 C API
  `sim_load_page(id)`／`sim_rotary(delta)`／`sim_confirm()`／`sim_back()`（EXPORTED_FUNCTIONS）。
- WebMaster `#lvglPageSel` 切頁會用 `Module.ccall("sim_load_page", id)` 通知 wasm；
  wasm 未 ready 時自動 retry。
- 四個模擬操作：wasm active 時走 `sim_*`；slider 加入 LVGL group（CLICK_FOCUSABLE）。
  confirm＝進入 edit、rotary＝UP/DOWN 改值、back＝退出 edit。
- 實測：control_panel slider 65 → confirm → rot+ → 66（畫面同時顯示 focus 橙框）。
- 截圖 `docs/assets/lvgl-wasm-controls-2026-12-06.png`。

**仍未做**
- 模式列（label）未入群組，rotary 只聚焦到 slider。
- 右邊 HTML 項目仍預設 A股；項目切換未同步 wasm 頁。
- slider 的「20 / 31」label 未綁值（wasm 內仍是靜態字）。

**驗證**
- ccall debug：confirm→rot+ 值 65→66；UI 按鈕路徑同樣生效（橙框可見）。
- pytest 309 passed, 1 skipped。

### 7.651 2026-12-06（wasm：模式列入 group＋亮度 label 綁定；選模式可見）

**已完成**
- page JSON 加 id：`mode_prev`／`mode_cur`／`mode_next`／`bright_val`；
  slider 加 `min:0,max:31,value:20`（ui_spec 仍 0 err）。
- sim_main.c：mode label 加 `LV_OBJ_FLAG_CLICK_FOCUSABLE` 並入 LVGL group；
  confirm 對 mode 執行 `select_mode()`（選中文字轉白、其餘灰）；
  slider 加 `LV_EVENT_VALUE_CHANGED` → 更新 `bright_val` 文字（`<v> / 31`）。
- sim_load_page 會 reset pointers、loading 後 focus slider。
- 實測：載入 control_panel → confirm（slider edit）→ rot+ ×2 → label 由 `20 / 31`
  變 **`22 / 31`**；另測 rotary 移到 Aurora、confirm 後 Aurora 轉白（選中）。
- 截圖 `docs/assets/lvgl-wasm-mode-bind-2026-12-06.png`。

**仍未做**
- mode label 冇 focus 外框（LVGL label 預設唔畫 outline）；要另外加 style。
- `2 / 4` 計數未跟選中模式更新。
- 項目切換（HTML）未同步 wasm 頁；右邊仍預設 A股。

**驗證**
- ccall debug：confirm→rot+×2 → value 22；畫面 label 同步 22/31。
- `ui_spec check` 11 頁 0 err；pytest 309 passed, 1 skipped；baseline 更新。

### 7.652 2026-12-06（wasm：mode focus 外框＋2/4 計數；項目同步；wasm 版本化避 cache）

**已完成**
- mode label focus 外框：`FOCUSED/DEFOCUSED` 設 `outline_width=2`、綠色；只處理這兩個
  event（之前用 `LV_EVENT_ALL` 會在 DELETE 改 style → wasm OOB crash）。
- `2 / 4` 加 id `mode_count`；`select_mode()` 更新成 `1..3 / 4`。
- 項目同步：`PROJ_PAGE` 映射 `renderdock-glass → control_panel`；
  `selectTarget()` 後自動切左頁＋wasm；`ensureTargets()` 預設選 RenderDock。
- wasm 產物改用版本化檔名 `index_20261206e.*`，iframe src 指新檔；
  避免舊 js 配新 wasm 導致 abort／空白。
- 截圖 `docs/assets/lvgl-wasm-focus-counter-2026-12-06.png`。

**實測**
- rot+ → Aurora 出現綠色 focus 外框；confirm → 計數 `1 / 4`、Aurora 轉白。
- 預設載入 RenderDock＋左 pane control_panel。

**仍未做**
- 右邊 HTML 分頁切換（home/control）未同步 wasm 頁。
- 實機 pixel 對照（下一步）。

**驗證**
- ui_spec 11 頁 0 err；baseline 更新；pytest 309 passed, 1 skipped。

### 7.653 2026-12-06（wasm 與 HTML 分頁雙向同步）

**已完成**
- `applyPreviewPage(pageId)`：右邊 HTML 分頁（home/control/control-list/pixel/lab/network/
  remote/status/settings）→ 對應 firmware 頁（control_panel／pixel_controller／
  pixel_lab_rgb／now_setting／remote／system／settings），同步左 `#lvglPageSel`＋wasm。
- `syncLeftToRight(fwId)`：左邊選頁（pixel_controller 等）→ 反向切右邊 HTML 分頁
  （只限 RenderDock 現有分頁，避免 A股 空白）。
- 實測：右選 Pixel 實驗 → 左變 pixel_controller；左選 pixel_controller → 右變 Pixel 實驗。
- 截圖 `docs/assets/lvgl-wasm-page-sync-2026-12-06.png`。

**仍未做**
- 實機 framebuffer 截圖對照（device 未有 dump 指令）。
- mode 選中只改字色；wheel 中心字／上下行未跟隨。
- control-list 暫時映射 control_panel（列表版未有 firmware 頁）。

**驗證**
- 左右頁 select 值互相跟隨；wasm 畫面同步切頁；pytest 未跑（純 JS；稍後一併）。

### 7.654 2026-12-06（wasm 輪式模式：中心字輪換／計數／dot；runtime ready 修正）

**已完成**
- page JSON：3 個 `●` 加 id（`dot_prev`／`dot_cur`／`dot_next`）。
- sim_main.c：`MODE_NAMES[4]`＋`s_active_mode`；`select_mode()` 依 prev/cur/next 轉 active，
  `apply_wheel()` 更新三個 label（prev/cur/next 文字）、dot 顏色、`n / 4` 計數。
- 實測：rot+ 到 Aurora、confirm → 中心變 **Aurora**、上行 **Tide**、下行 **Sweet Rain**、
  計數 **1 / 4**、中心 dot 綠。
- 修正 wasm 啟動：WebMaster 太早 ccall 會在 runtime 未 init 時 abort（左 pane 空白）。
  C 在 main_loop 前設 `window.__lvready=true`；JS `wasmCall` 只在 `__lvready` 才呼叫，
  否則 retry。版本化檔名 g。
- 截圖 `docs/assets/lvgl-wasm-wheel-2026-12-06.png`。

**仍未做**
- mode label focus 外框只在 focus 時；選中 wheel 後焦點仍在原 label。
- 實機 framebuffer 對照。

**驗證**
- 中心／上下行／計數／dot 全部跟隨；ui_spec 11 頁 0 err；pytest 309 passed, 1 skipped。

### 7.655 2026-12-06（實機視覺修正＋由 HTML 設計開始搬遷 LV 版面）

**背景**：用家實機測試發現「同模擬器完全不一樣、按鈕冇反應」。兩個根因已修。

**Firmware 修正**
- `nc_ui_spec.c apply_obj_style()` 只接受字串 radius，**數字 radius 被忽略** →
  實機卡片／膠囊全部變直角；改為數字直接套用。
- 預設 `pad_all=0`（之前子元素被預設 padding 推歪）＋移除 object scrollable。
- 頁面補 `nav`（`mode_prev/mode_cur/mode_next/bright_sl`），實機 `nav=4`；
  旋鈕可移動焦點、slider 確認入 edit、再轉改值、返回退出。
- 已重燒 CP display release、上傳頁面、reboot；`page=control_panel, src=fat, nav=4, errors=0`。

**HTML → LVGL 搬遷（第 1 步：版面）**
- 依 HTML 控制面板比例重排 LVGL 頁：mode 卡 96、亮度 38、計時 38、
  底部 hint＋heap（`旋鈕選區塊 · 確認調整 · 返回`）。
- 移除 8-digit alpha 邊框色（schema 只收 0xRRGGBB），改 0x3DDC97。
- wasm 重建（index_20261206h.*）；WebMaster 開機時左右都同步去 control 頁。
- 截圖 `docs/assets/lvgl-html-migrate-2026-12-06.png`。

**下一步（未做）**
- Wheel 的 cursor／active 兩態、roll 動畫（HTML 版有）。
- 亮度 31 格 segments（HTML）vs LVGL 連續 slider（firmware 0–100）。
- HTML 漸變／玻璃陰影（LVGL 無 gradient，只能近似）。

**驗證**
- 實機 ui `nav=4, errors=0`；wasm 畫面同步新版面；pytest 309 passed, 1 skipped；
  ui_spec 11 頁 0 err；baseline 更新。

### 7.656 2026-12-06（HTML→LV 第 2 步：漸變／陰影／透明度／12px 中文字／31 格亮度）

**背景**：用家指模擬器（左）同 HTML（右）只有六成似，漸變／選取效果未做出。
逐項找 LVGL 對應元件搬遷。

**LVGL 元件對應（已實作 firmware＋wasm host）**
- 漸變：`bg_grad_color`＋`bg_grad_dir`（hor／ver）→ style `bg2`／`grad`
- 半透明：`bg_opa`（style `opa`）、`border_opa`
- 玻璃陰影：`shadow_width/color/opa/ofs_y`（style `shadow*`）
- 小字：新增 **`zh_s` 12px binfont**（`lv_font_conv --range 0x20-0x7E`＋HTML 字集，
  `ui_design/fonts/zh_hant_12.bin` 15K；project.json fonts 加 role）

**版面／效果**
- 標題、模式／亮度／計時、運行中、footer 改用 `zh_s`；center 模式字改 numM。
- 模式 dot 由「●」字改 **7–9px 圓形 obj**（同 HTML 一樣大小）。
- 中心帶改用 hor 漸變、無邊框；卡片加 `opa=204`＋`border_opa=20`＋陰影。
- 計時「倒數中」改成藍色 chip obj。
- 亮度改 **31 格 segment obj**（id `seg_0..30`）；wasm `update_segments()` 跟 slider 值
  實時上色（實測 confirm→rot+ ×2：20→22 格、label 22/31）。
- 背景加兩層全屏漸變 obj 近似 HTML radial gradient。
- wasm 重建 `index_20261206l.*`；截圖 `docs/assets/lvgl-html-migrate2-2026-12-06.png`。

**仍然做唔到／未做**
- LVGL 冇 CSS radial gradient／perspective 3D／backdrop blur；只能線性漸變近似。
- Wheel cursor／active 兩態＋roll 動畫（HTML 有）未搬。
- **firmware 未載入 zh_s**（未知 role 會 fallback zh 16）；實機要再 build 一次。
- 實機 segments 未會跟 slider 更新（wasm 已做）。

**驗證**
- ui_spec 11 頁 0 err（3 字型）；page pack OK；baseline 更新；pytest 309 passed, 1 skipped。

### 7.657 2026-12-06（依用家回饋修中心選取帶／移除 footer／對齊）

**用家回饋**
- 中心選取位置應係「長條形、差唔多去到底」，唔係半弧形框。
- 漸變應該中間最亮、越往邊緣越暗。
- 最底層「旋轉按鈕區／確認調整返回／90 多 K」唔需要顯示，騰空間。
- 很多東西對唔準、歪歪斜斜。

**修正**
- 中心帶改成 **x=8、w=288（卡闊 296）長條 pill**，移除邊框；
  用 48 條無 id 的垂直 obj（x=40 起、每條 5px）做 **中間亮、兩邊暗** 的漸變，
  外層 pill 保留圓角，避免方角。
- 移除底部 footer（hint＋heap 98K）；卡片重新分配高度：
  mode y30 h104、亮度 y138 h40、計時 y182 h40，底部留 18px。
- prev／next dot 同 label 統一 x（110／126）；中心 dot x18、字 x36；
  header／chip／value 基線對齊。
- wasm 重建版本 p；截圖 `docs/assets/lvgl-html-migrate3-2026-12-06.png`。

**仍未做**
- 48 條 strip 係離散步進，近看仍有輕微 banding；LVGL 冇 radial gradient。
- firmware 未載 zh_s／segments 同步；實機頁未上傳最新版。
- wheel cursor/active 兩態＋roll 動畫。

**驗證**
- ui_spec 11 頁 0 err；page pack OK；baseline 3 字型；pytest 309 passed, 1 skipped。

### 7.658 2026-12-06（文字／chips 上下左右置中；align=center 支援）

**用家回饋**：運行中／倒數中／中心模式字偏左上，HTML 應該上下左右置中。

**修正**
- UI 頁新增 `align:"center"`（＋`dx`／`dy`）語意；firmware `nc_ui_spec.c` 同 wasm
  `sim_main.c` 都支援 label／obj 用 `lv_obj_align(LV_ALIGN_CENTER, dx, dy)`。
- `運行中`／`倒數中` chip 文字改 align center（水平＋垂直都由 LVGL 對齊）。
- 中心模式字 align center（dy=6，對中心帶）；prev／next 字 align center（dy=-28／36）；
  dot 用 align center＋dx 對應（prev/next dx=-40、cur dx=-64）。
- 中心帶維持 48 條漸變 strip（中間亮、邊緣暗、長條 pill）。
- 截圖 `docs/assets/lvgl-html-align-2026-12-06.png`。
- firmware 已 compile 過（release display）；未上傳新頁／未重燒。

**仍未做**
- 中心字用 object 對齊而非固定 cell，不同字寬時左右位置會有些微差異（HTML 用固定 cell）。
- strip 仍有輕微 banding；LVGL 冇 radial gradient。
- firmware 未載 zh_s／segments 同步；實機頁仍是舊版。

**驗證**
- ui_spec 11 頁 0 err；baseline 3 字型；pytest 309 passed, 1 skipped；firmware build OK。

### 7.659 2026-12-06（wasm 兩層操作：選區塊 → 入 edit → 旋鈕調整 → 確認／返回）

**用家回饋**：而家只可以在模式中選擇，唔係開頭設計的一層一層操作。

**實作（wasm sim_main.c）**
- 新增 state machine：`s_section`（0=mode、1=brightness）、`s_edit`、
  `s_cursor_mode`（轉住睇）、`s_active_mode`（確認後生效）、`s_bright`。
- 頁面加 card id：`mode_card`／`bright_card`。
- Level 0（選區塊）：rotary 切 mode／brightness 卡片，綠色 outline。
- confirm 進入 edit：該卡轉琥珀色 outline；mode 入 edit 時 cursor=active。
- Edit 內：
  - mode：rotary 改 cursor（wheel 中心字跟 cursor，dot 指示 active）；
    confirm 提交 active=cursor 並退出；back 取消（cursor 回 active）。
  - brightness：rotary 改 0–31（label＋31 格 segments 同步）；confirm 退出；back 退出。
- 移除 LVGL group focus 路徑，改由 state machine 控制（避免一次過在 label/slider 間跳）。
- wasm 版本 r；截圖 `docs/assets/lvgl-hierarchy-2026-12-06.png`。

**仍未做**
- **firmware 仍然用 flat nav**（mode_prev/cur/next/bright_sl 逐個 focus），未搬兩層 state machine。
- wheel roll 動畫、fixed-cell 精準對齊。

**驗證**
- 實測：初始 mode 卡綠框 → rot+ 轉 brightness 卡 → confirm 琥珀框（edit）→
  rotary 改值；層級正確。
- ui_spec 11 頁 0 err；pytest 309 passed, 1 skipped；baseline 更新。

### 7.660 2026-12-06（更豐富漸變＋wheel roll 動畫）

**用家回饋**：漸變係咪只能這樣？亮度／時間有少許漸變；上下選取可否加小動畫。

**實作（wasm）**
- 模式中心帶加一層 `bg 0x3DDC97 → bg2 0x42C2FF`（hor、opa 16）的綠→藍薄漸變，
  疊在 48 條亮度 strip 上，令選取帶有顏色變化。
- 計時進度 fill 由純藍改 **綠→藍橫向漸變**（`bg/bg2/grad`）。
- 31 格亮度 active 顏色改成 **綠→青藍插值**（越右越藍），非單色。
- Wheel edit 時 rotary 觸發 **roll 動畫**：prev/cur/next 三個 label 由 ±6px
  translate_y ease-out 返 0，160ms（`lv_anim`）。
- 兩層操作（section → edit）上一輪已做；此輪只加視覺。
- wasm 版本 s；截圖 `docs/assets/lvgl-grad-anim-2026-12-06.png`。

**限制**
- LVGL 只有線性兩色漸變；radial／多 stop／blur 仍要做近似。
- 動畫只在 wasm；firmware 未搬（實機仍 flat nav／無 roll）。

**驗證**
- mode edit：rot+ 後中心 Ember、上行 Sweet Rain（dot 綠＝active）、3/4、琥珀框。
- ui_spec 11 頁 0 err；pytest 309 passed, 1 skipped；baseline 更新。

### 7.661 2026-12-06（中心選取帶改貼邊方形、漸變回到卡底色）

**用家回饋**：中心選取帶而家係膠囊半圓；想要**貼邊方形**、漸變最終回到
卡片底色（唔係只有半透 overlay）。

**修正**
- 移除 pill／圓角／半透 overlay；改成 **59 條 5px 垂直 obj**，由 x=0 到 x=295
  （卡片闊 296，貼邊）。
- 顏色由卡片底色 `0x121722` → 中心 `0x223A30` → 再回 `0x121722`，全部 `opa=204`
  （同卡片一致），做到「邊緣＝底色、中心最亮」。
- 方角會被 mode card 的 `radius 12 + clip_corner` 裁成卡片圓角（wasm 已設 clip_corner）。
- wasm 版本 t；截圖 `docs/assets/lvgl-band-square-2026-12-06.png`。

**限制**
- 59 條離散 strip，近看仍有輕微 banding；LVGL 冇 radial gradient。
- 實機 firmware 未設 clip_corner，方角 strip 可能突出圓角卡邊（下次一齊修）。

**驗證**
- 中心帶貼邊、無半圓端；邊緣顏色同卡底一致；ui_spec 11 頁 0 err；
  pytest 309 passed, 1 skipped；baseline 更新。

### 7.662 2026-12-06（圓點加入 roll＋pulse 動畫）

**用家回饋**：文字跳動 OK，但圓點仍然好硬，想加動畫。

**實作（wasm sim_main.c）**
- `roll_wheel()` 原本只 animate prev/cur/next 三個 label；現在同時 animate
  `dot_prev`／`dot_cur`／`dot_next`，同樣 ±6px translate_y、160ms ease-out。
- 中心點額外 **pulse**：`transform_scale_x/y` 由 256（1×）→300（約 1.17×），
  90ms 放大＋130ms reverse 返 256，令選中點有「彈一下」感覺。
- 文字同圓點現在同步滾入，不再一個動一個硬。
- wasm 版本 u；截圖 `docs/assets/lvgl-dot-anim-2026-12-06.png`。

**限制**
- 動畫仍只在 wasm；firmware 未搬。
- 螢幕截圖看不到動態，需要實際操作睇 roll／pulse。

**驗證**
- mode edit rot+ 後：中心 Ember、active dot（Sweet Rain）綠、3/4、琥珀框；
  dot 動畫完結後尺寸正常（256）。
- pytest 309 passed, 1 skipped（純 C/wasm 改動）。

### 7.663 2026-12-06（最外層綠色選擇框加動畫）

**用家回饋**：外層綠色選擇框想加動畫，外面範例有好看的動畫。

**實作（wasm sim_main.c）**
- `focus_sections()` 由即時改寬改為 **180ms ease-out 寬度動畫**（0↔2／edit 3）。
- 選中卡片加 **呼吸 pulse**：outline_opa 140↔255、700ms 一去一回、
  `LV_ANIM_REPEAT_INFINITE`。
- 切換區塊時先 `lv_anim_delete` 舊寬度／opacity 動畫，避免衝突；取消 focus 時 opa 復 255。
- 顏色：普通 focus 綠 `0x3DDC97`、edit 琥珀 `0xF5A83C`（同前）。
- wasm 版本 v；截圖 `docs/assets/lvgl-focus-anim-2026-12-06.png`。

**限制**
- 動畫只在 wasm；firmware flat nav 未搬。
- 靜態截圖見不到呼吸效果，要實際切換區塊觀察。

**驗證**
- 切 mode ↔ brightness：舊框寬度收、新框寬度展；focus 框 opacity 呼吸。
- pytest 309 passed, 1 skipped。

### 7.664 2026-12-06（選擇框改成「飛過去」的單一浮動框）

**用家回饋**：切換區塊時不要直接跳，要慢慢變形／飛過去。

**實作（wasm sim_main.c）**
- 新增單一 `s_focus_frame`：`lv_layer_top()` 上的一個透明 obj，border 2px、radius 12。
- 切換 mode／brightness 時，frame 對 **x／y／width／height** 四條 anim
  （240ms、ease-in-out）由舊卡飛到新卡並變形，唔再係兩張卡各自 outline。
- Edit 時 frame 變琥珀 3px；普通 focus 綠 2px。
- Frame 保留 **border_opa 140↔255 呼吸**（700ms 來回、無限）。
- Page load 時 frame 直接定位 mode 卡（不動畫），避免第一次飛入。
- wasm 版本 w；截圖 `docs/assets/lvgl-flying-frame-2026-12-06.png`。

**限制**
- 只在 wasm；firmware 仍 flat nav／per-card outline。
- 飛行動畫靜態截圖見不到，要切換區塊觀察。

**驗證**
- rot+ 由 mode 切 brightness：綠色框由 mode 卡飛到 brightness 卡並變形。
- pytest 309 passed, 1 skipped。

### 7.665 2026-12-06（飛框 easing 改 back，加入中間加速感）

**用家回饋**：飛框太平滑，中間應該有速度變化，感覺更順。

**修正**
- `place_focus_frame()` 四條 x/y/w/h anim 由 `lv_anim_path_ease_in_out`
  改 **`lv_anim_path_custom_bezier3`＋`LV_ANIM_SET_EASE_OUT_BACK`**
  （cubic-bezier 0.34,1.56,0.64,1）；時間 240→**260ms**。
- 效果：起步加速、中段衝過少少（overshoot）、末段回彈 settle，唔再等速咁平。
- wasm 版本 x；截圖 `docs/assets/lvgl-flying-ease-2026-12-06.png`。

**限制**
- 只在 wasm；firmware 未搬。
- Back overshoot 可能短暫超過目標 2–4px，屬預期彈性感；如果覺得太彈可改
  `EASE_OUT_CUBIC` 或降低 y1。

**驗證**
- rot+ 切 brightness：綠框飛到 brightness 卡並變形，settle 後位置正確。
- pytest 309 passed, 1 skipped。

### 7.666 2026-12-06（文字／圓點 roll 同 pulse 改用 back easing）

**用家回饋**：文字選擇跳動動畫也要像飛框一樣有速度變化，現在仍有太平滑的問題。

**修正**
- `roll_wheel()` 的 label／dot roll：±6→**±7px**、160→**190ms**、
  `ease_out` → **custom bezier3＋EASE_OUT_BACK**（0.34,1.56,0.64,1）。
- 中心 dot pulse：reverse 130→140ms，路徑亦改 custom bezier＋EASE_OUT_BACK。
- 文字、圓點、選取框三層而家都用同一套 back 曲線，速度感一致。
- wasm 版本 y；截圖 `docs/assets/lvgl-text-ease-2026-12-06.png`。

**限制**
- 只在 wasm；firmware 未搬。
- Back overshoot 會令文字短暫超過 7px 再回位（約 1–2px），屬預期彈性。

**驗證**
- mode edit rot+：中心 Ember、3/4、active dot 綠、琥珀框；settle 後位置正常。
- pytest 309 passed, 1 skipped。

### 7.667 2026-12-06（把兩層操作＋動畫搬入 firmware；實機已上）

**背景**：用家要求把 wasm 模擬器的操作／動畫變成固件。

**Firmware（nc_ui_spec.c）**
- 新增 `control_panel` 專用 state machine（`s_cp_*`）：
  - Level 0：section（mode／brightness），單一 floating frame 由 x/y/w/h 260ms
    back easing 飛過去＋呼吸。
  - Edit：mode cursor／active＋roll（±7px、190ms back）＋dot pulse；
    brightness 0–31＋31 格 segments＋label，並 `nc_display_brightness_apply()`。
  - confirm／back 同 wasm 一致；頁面載入時 hook `nc_cp_on_page_loaded()`，
    清 flat nav outline、建 frame。
- 新增 **`zh_s` 12px binfont**：FAT `/data/ui/fonts/zh_hant_12.bin`／內嵌
  `ui_font_zh_s_bin`；`resolve_font("zh_s")` fallback zh。
- CP 模組喺 page load 後用 id 搵 widget（mode_card、bright_card、mode_*、dot_*、
  mode_count、bright_val、bright_sl、seg_0..30）。

**Page 縮細（FAT 24KB 限制）**
- 移除 59 條 strip，改 **兩條 148px 線性漸變 obj**（0x121722→0x223A30→0x121722）；
  page 由 33KB → **17KB**，FAT 載入成功（之前 >24KB 被拒、fallback embed／1 error）。
- 上傳 `/ui/pages/control_panel.json`＋`/ui/fonts/zh_hant_12.bin`（建 `/ui/fonts`）。

**實機驗證**
- `display.ui = page control_panel, src=fat, font fat/embed, errors=0, widgets=42`。
- 用 WebMaster 真機操作：rot+ 切亮度區 → confirm 入 edit → rot+：
  `display.bright` 由 100 → **68**（0–31 映射），證明 state machine＋背光生效。
- 未用肉眼確認動畫／mode wheel；請用家實機試。

**仍注意**
- cp_bright 初始固定 20/31（設計值），同實際 backlight 100% 未同步；第一次調整才套用。
- 動畫 overshoot 未在實機肉眼驗證。

### 7.668 2026-12-06（實機：back 鍵修正＋亮度改走 action 指令層；對照舊項目）

**用家回饋**：實機「選取／退出」按鈕未成立；亮度調整應該是「發出指令」，
並指向舊項目 `mp_Net-Core/ports/S3/ESP32-S3-Control_Panel_F`。

**舊項目（MicroPython）語意**
- 頁面只寫 `bus.shared["_display_cmd"] = {"mode":..,"brightness":..}`；
  ControlPanelTask 轉 0x1501 WTT_CTL 廣播去執行裝置（面板**不**改自己背光）。
- select／exit 由 Nav 的 edit mode 處理（confirm 入 edit、exit 退出）。

**新 firmware 修正**
- 實體返回鍵係走 `nc_ui_exit()`（唔係 `nc_ui_page_back`）；之前只 hook 後者，
  所以 edit 內按返回冇反應。已喺 `nc_ui_exit()` 加 CP hook：edit → `cp_back()`
  退出、非 edit → false（唔跳頁）。
- 亮度由直接 `nc_display_brightness_apply()` 改 **`brightness.set` action**
  （`nc_ui_action_find/call`），即走指令層；實機 rot+ 後 `display.bright` 100→68。
- CP confirm／back 加 log（`CP confirm：section/edit`、`CP back：...`），方便實機查。
- 重燒、上傳 page（17KB）＋字型，`page=control_panel src=fat errors=0`。

**仍然缺（要對齊舊項目需要）**
- `esp_Net-Core` **冇 0x1501 WTT_CTL** 收發／遠端執行裝置；目前 `brightness.set`
  仍然係本地 action。若要真正「面板發指令、遠端執行」，要 port 0x1501＋0x1502。
- 實體 confirm／back GPIO 是否正確接到 `nc_enc_drv` 未確認（virtual HW_CTL 正常）。

**驗證**
- `display.bright` 100→68；log 見 `CP back：section=1 edit=1`（返回有入 hook）。
- 未用肉眼確認實體按鈕；需要再試。

### 7.669 2026-12-07（修正 flush tile 超出環上限——畫面唔更新的主因）

**現象**：serial/log 大量
`display: flush tile 296x21 超出環上限 320x20`
（改 lines=24 後變 `296x25 超出 320x24`）。

**根因**
- LVGL partial mode 的 flush 高度 = `buffer_bytes / (invalidated_area_width × 2)`。
- buffer 以全屏 320 寬配置（320×20×2），但實際 invalidated 寬度常係 296 →
  可放 21 行；pipeline ring `max_h` 只設 20 → 每幀被拒、`lv_display_flush_ready`
  照樣叫但畫面冇更新，所以睇落似「按鈕冇反應／畫面唔變」。

**修正**
- `nc_lvgl_task.c`：pipeline `max_h = lines + 8`（預設 28），
  `s_pipe_max_h` 同步；buffer 仍 20 行（省 RAM）。
- 重燒後 `pipe.fail=0`、`puts` 持續上升；UI `page=control_panel src=fat errors=0`。

**實機 log 證據**
- `CP confirm`、`CP back` 有入 hook。
- 連續轉亮度：`CP 亮度指令 ... 24/31 → 31/31`，
  `action brightness.set → 77%…100%`（經 action 指令層）。

**仍缺**
- 真正舊項目 0x1501 WTT_CTL 遠端指令未實作；目前 brightness.set 仍本地 action。
- 實體按鈕 GPIO 仍要用家實試。

### 7.670 2026-12-07（圓點跟文字動態對齊；性能數據判讀）

**用家回饋**：圓點位置對不上；選擇框動畫唔夠流暢；問要唔要用多啲 SRAM／分核，
係性能定緩衝問題。

**圓點對齊（已修）**
- 之前 dot 用 `align:center + dx` 固定位置，文字長度一變就對唔上。
- wasm `draw_wheel()` 同 firmware `cp_draw_wheel()` 改：
  `lv_obj_align_to(dot, label, LV_ALIGN_OUT_LEFT_MID, -8, 0)`
  → 圓點永遠貼住文字左邊、垂直居中，跟文字寬度動。

**性能／緩衝判讀（實機數據）**
- `fps=76`、`draws` 持續上升、`px` 正常。
- pipeline：`puts≈cons`、`drops=0`、`waits=0`、`fill=0`、`fail=0`。
- 即係 **冇掉幀、冇 ring 等位、冇 flush 被拒**；動畫唔順唔係性能／緩衝飢餓，
  更可能係 easing 曲線／overshoot 觀感，或者個別 area 太多細 tile。
- 之前 `flush tile 超出環上限` 已用 `max_h=lines+8` 修好（d2967d0），
  目前 buffer 20 行、payload 17,920 B／slot。
- 如要再減 flush 次數，可考慮 buffer 24 行／加 slots，但目前冇 drops，收益有限。

**驗證**
- firmware rebuild＋flash；`page=control_panel src=fat errors=0`、`pipe.fail=0`。
- wasm 版本 `20261207a`；sim_main 同步。

### 7.671 2026-12-07（文字每次改完重新置中；圓點貼文字）

**用家回饋**：位置準咗但未完全；之前調校的「小凸起」效果同居中設定未生效。

**根因**
- label 用 `align:center` 只喺建立時對一次；`lv_label_set_text()` 改文字後
  物件寬度變，但 x 唔會重新置中 → 字會偏左／右。
- dot 之前用固定 align+dx，文字長度一變就對唔上。

**修正**
- wasm `draw_wheel()`／firmware `cp_draw_wheel()`：每次 set text 之後重新
  `lv_obj_align(label, LV_ALIGN_CENTER, 0, dy)`（prev -28、cur +6、next +36）。
- dot 再 `lv_obj_align_to(dot, label, LV_ALIGN_OUT_LEFT_MID, -8, 0)`，
  永遠貼文字左邊、垂直居中。
- 中心列保留 numM 16、中心 dot 9px＋pulse（「凸起」效果）。
- wasm 版本 20261207b；firmware 已重燒（page=control_panel src=fat errors=0、fail=0）。

**待確認**
- 用家講的「小凸起」如果係指中心列整體（而唔係 dot/文字），需要再指明，
  目前中心列係全寬漸變帶＋大字＋大 dot，冇額外幾何凸起。

### 7.672 2026-12-07（中心列加「凸起」焦點卡；圓點固定不再跟字走）

**用家回饋**：文字仍然隨長度移動、像過山車；中心冇凸起、唔似焦點。

**修正**
- 圓點改回**固定位置**（唔再 align_to 文字）：
  prev/next `dx=-38`（卡內 x≈110）、cur `dx=-103`（x≈45）；
  文字每次 set text 後重新 `lv_obj_align(CENTER, dy)`，所以文字中心固定、
  左右長度只會由中心伸縮，圓點唔再跳。
- 中心列加 **焦點凸起卡**：mode_card 內 x=34 y=41 w=228 h=38 radius19，
  垂直漸變 `0x1E3A2F→0x2B5242`、opa 255、綠色 shadow 12px opa45；
  視覺上由全寬漸變帶中間浮起一塊，配合 numM 16 字＋9px dot pulse。
- wasm 版本 20261207c；page 17.6KB 已上實機：
  `page=control_panel src=fat errors=0 widgets=42 pipe.fail=0`。
- firmware 已重燒（移除 dot align_to）。

**注意**
- 凸起卡係中心焦點，不是之前被否決的全寬膠囊選取帶；全寬帶仍係貼邊方形漸變。

### 7.673 2026-12-07（修窄 tile flush（119x33）；移除膠囊凸起卡；圓點貼返文字）

**現象**
- 用家：圓點又飛走、邊框變回膠囊、似恢復舊版本。
- Log：`flush tile 119x33 超出環上限 320x28` → 窄 area 的 flush 高度可以超過
  ring max_h，畫面再次唔更新，所以似「舊版本」。

**修正**
- `flush_cb`：唔再因為 `h > max_h` 直接丟幀；同一 tile 按 `max_h` 行**分段
  copy 入 ring**（每段 y 偏移、bytes 對應），全部完成後只 `flush_ready` 一次。
  闊 > max_w 仍然明示 fail。→ 重燒後 `pipe.fail=0`，轉旋鈕冇再出 `超出環`。
- 移除上一輪的**中心膠囊凸起卡**（用家指變回膠囊）；中心焦點改由
  全寬漸變帶＋numM 16 大字＋9px dot pulse 表達。
- 圓點改回 `align_to(label, OUT_LEFT_MID, -8)`，貼住文字、唔再飛到固定 x。
- page 17,139 B、firmware 重燒、wasm 版本 20261207d；
  `page=control_panel src=fat errors=0 pipe.fail=0`。

**備註**
- 窄 tile 分段會多幾次 pipeline commit，但 `drops=0`、`fail=0`，動畫仍可接受。

### 7.674 2026-12-07（固定 cell 闊度令綠點唔跳；畫面更新前等上一幀完成）

**用家指示**
1. 綠點問題用「量度最長字、補空格令所有字同闊、左邊對齊、多餘放右」老辦法，
   咁綠點就可以固定。
2. 動畫撕裂估計係「畫面更新途中又更新繪畫緩衝」；應完整顯示完先再更新。

**實作**
- 綠點／文字：改成 **固定 cell 闊度**（效果等同量度最長字＋補空格）：
  - 中心 label `numM` 闊 120px、上下 label `zh_s` 闊 92px，
  - 全部 `LV_TEXT_ALIGN_CENTER`，label 物件左邊固定；
  - 綠點 `align_to(label, OUT_LEFT_MID, -8)` → 因為 label 同闊，綠點位置固定。
  - wasm `setup_wheel_cells()`／firmware `cp_setup_cells()`。
- 幀同步：`display_loop` 喺 `lv_timer_handler()` 之前檢查 pipeline
  `puts != cons`（上一幀未完整交去 renderer／panel）就 `vTaskDelay(1)`，
  等整幀完成先再畫，避免覆蓋繪畫緩衝造成撕裂。
- wasm 版本 20261207e；firmware 重燒：`page=control_panel src=fat errors=0`、
  `pipe.fail=0`、`fps≈73`。

**備註**
- 固定 92/120 係按現有 4 個模式名嘅最長字留位；日後加更長名要調闊度。
- 幀同步會令動畫最多等一個 pipeline 週期，但換嚟唔覆蓋緩衝。

### 7.675 2026-12-07（焦點框改 4 條幼邊：縮細 invalidated 面積，改善變大時卡頓）

**用家回饋**：向下（變細）順暢，但返上去（變大）有撕裂／卡頓。

**分析**
- 之前 focus frame 係一個有 border 的 obj；每幀 animate 尺寸時，
  LVGL 會 invalidate **整個矩形**（296×104），變大時每幀要重畫大面積＋多個 tile，
  所以縮細順、放大卡。
- 改為 **4 條 2px 幼邊**（top／bottom／left／right），只 invalidate 邊條，
  內部唔重畫；放大時成本大幅下降。
- 位置 x／y 保持 back easing；**w／h 改 EASE_OUT_CUBIC（冇 overshoot）**，
  避免尺寸衝過頭再縮返造成額外重畫。

**實作**
- firmware `nc_ui_spec.c`：`s_cp_frame_anchor`（hidden，只做動畫幾何）＋
  `s_cp_bars[4]`（top/bottom/left/right，2px、綠/琥珀）；
  `cp_layout_bars()` 每次幾何更新重排四條邊。
- 保留 `cp_place_frame(card, animate, edit)` API；動畫 callbacks 更新 anchor 後
  即時 layout bars。
- 重燒後：`fps≈133`、`pipe.fail=0`、`puts==cons`。
- wasm 仍用原本 outline frame（桌面順暢）；firmware 用幼邊版本。

**待用家確認**
- 實機「返回變大」動畫有冇改善；如仍撕裂，下一步考慮 ST7789 TE 同步或全屏 buffer。

### 7.676 2026-12-07（焦點框圓角回來；實體 encoder／按鈕改 polling）

**圓角**
- 4 條幼邊保留（省 invalidated 面積），另外加 **4 個 24×24 lv_arc 角落**：
  只畫 2px 四分之一圓，top-left 180–270、top-right 270–360、
  bottom-right 0–90、bottom-left 90–180；顏色跟綠／琥珀。
- 邊條縮短 12px 讓位，圓角半徑 12px；仍只重畫邊條＋小 arc。

**實體輸入**
- 之前 encoder／confirm／back 只靠 GPIO ISR；實機 `presses=0`、
  `edges` 全部係 virtual → ISR 冇反應（可能 ISR service 衝突）。
- 改為 **polling**：
  - `nc_enc_drv_poll_inputs()` 每個 display loop tick 讀 A/B，解碼／累加 edges。
  - `nc_enc_drv_poll()` 讀 confirm/back，down 邊緣即 set hit／presses；
    長按 700ms 照舊。
  - 唔再安裝 GPIO ISR handler，避免 double count／service 衝突。
- 重燒後 virtual confirm：`presses=1`、`virt=1` 正常；實體要再試。

**仍待確認**
- 如果實體仍然冇 edges／presses，就是 GPIO 41/42/2/1 接線或按鈕極性問題，
  唔再係 UI／driver 邏輯；要用家量度或確認板子接線。

### 7.677 2026-12-07（圓角藍點修正；input.raw 電平診斷）

- 圓角 arc 用 `lv_obj_remove_style_all()` 清走 theme 的 knob／indicator，
  再自設 2px MAIN arc；之前四個藍點係 arc 預設 knob。
- `nc_enc_drv_raw()` 回傳 A/B/confirm/back 電平 bitmask，加入 `display.input.raw`；
  polling 會 log `ENC raw A=..B=..`、`BTN confirm/back down`。
- 重燒後實機：`input.raw=3`（A=1、B=1）、`edges=10`（物理 encoder 有動過）、
  `presses=0`；confirm/back 電平讀到 0（可能 active-high 或未接）。
- 下一步：用家實按 IO1/IO2，睇 raw 由 3 變 7/11 定係維持 3，判定極性／接線。

### 7.678 2026-12-07（encoder 每格 4 edge 除數；按鈕極性自動判斷）

**用家回饋**：按鈕仍然冇反應；encoder 轉動有反應但亂跳，懷疑防抖。

**Encoder 亂跳**
- 之前 `steps` 係**乘**（raw × steps），但機械 encoder 每格有 4 個正交 edge；
  結果每格當 4 步 → 亂跳。
- 改 `take_delta()` 用累加器：`acc += raw delta; out = acc / steps; acc %= steps`；
  config `steps` 預設 **4**。即每 4 個 edge 才出 1 步，保留方向與餘數。

**按鈕**
- 實機 `input.raw=3`：A=1、B=1，C（IO2）／K（IO1）都讀到 **0**。
- 新增極性自動判斷：install 時 idle 高 → active-low；idle 低 → active-high。
  這塊板 idle 低，所以 confirm/back 會用 **上升沿** 判斷。
- polling 按落去會 set hit／presses；如果 IO2/IO1 真係接到，應該會郁。

**驗證**
- 重燒後 input.raw=3、edges=14、presses=0；要再用家實按 IO2/IO1 測試
  （按落去 raw 應由 3→7／11）。

**未解**
- 如果按落 raw 完全唔變，就係 IO1/IO2 冇接／唔係呢兩個 GPIO，唔再係軟件極性。

### 7.679 2026-12-07（輸入唔再被幀 gate 餓死；IO1/IO2 實測冇電平變化）

- 之前 frame gate 喺 `lv_timer_handler()` 前 `continue`，連 encoder polling 都跳過 →
  操作「時得時唔得」。改成只 skip LVGL render，input polling 每個 loop 照做。
- 即時監看 GPIO raw（60 秒，用家按 IO2／IO1）：
  - `raw` 一直 **3**（A=1、B=1；C/K 一直 0）→ IO1／IO2 冇電平變化。
  - `edges` 由 15 升到 57（未見用家轉動？）→ A/B 可能浮空／噪聲。
  - `presses` 一直 0。
- 結論：按鈕唔係接到 GPIO1／2，或者線未插好；軟件極性已自動判斷，
  但仍然收唔到任何變化。encoder A/B 亦可能浮空（edges 自己增加）。
- 下一步要確認實際 GPIO 或線束；軟件可再加 GPIO scan（0/3/38-40/43-48）。

### 7.680 2026-12-07（隱藏未配置圓角弧；mode 框下移 2px 校準）

- 左上角綠色 ¼ 圓：arc 建立後、未 `cp_layout_bars()` 前會短暫停在 (0,0)。
  現在 bars／corners 建立時加 `LV_OBJ_FLAG_HIDDEN`，第一次 place 完成後才顯示。
- mode 卡焦點框整體偏高：`cp_place_frame` 對 `s_cp_mode_card` 加 y+2 校準；
  brightness 卡不變（用家指亮度正常）。
- 重燒後 UI 正常、input.raw=3（按鈕仍未見電平變化）。

**上拉／下拉**
- A/B、confirm/back 都有開內部 pull-up；按鈕極性按 idle 自動判斷
  （idle 高→active-low、idle 低→active-high）。
- 但實測 C/K 從未變高、A/B 會在 0↔3 自己跳 → 似線浮空／未接，
  唔係單純 pull-up/down 設定可以修。

### 7.681 2026-12-07（初始框延後到 layout 後才放；焦點動畫改單一 progress）

**用家回饋**
- 左上角綠色 ¼ 圓仍然初始化就出現，任何操作後才歸位。
- 焦點框動畫偶爾跳咗出邊框、冇返到最後位置，似最後一幀冇 render。

**原因**
- `nc_cp_on_page_loaded()` 喺 LVGL layout 完成前 `lv_obj_get_coords()` 讀到 (0,0)，
  初始框放喺左上角；之後動畫才用正確座標。
- 焦點框用 4 條獨立 lv_anim（x/y/w/h）同時行；快速連續操作時互相競爭，
  偶爾最後一幀未完全 settle。

**修正**
- 初始放置延後到 `nc_ui_tick()`（layout 已完成）：`s_cp_pending_init`，
  用 `find_widget("mode_card")` 重新攞座標；bars/corners 仍然 hidden 到 place 完成。
- 焦點動畫改成 **單一 progress anim 0→1000**：
  `cp_anim_progress()` 一次過插值 x/y/w/h 並 layout bars；
  completed callback `cp_anim_done()` 強制 snap 到 target。
  不再有四條 anim 競爭／最後一步丟失。
- Easing 用 EASE_OUT_CUBIC（無 overshoot），260ms。
- 重燒後 page=control_panel src=fat errors=0、pipe.fail=0。

### 7.682 2026-12-07（取消 frame gate 停頓 LVGL 動畫 timer；encoder 只收合法正交轉換）

**用家觀察**：每次畫面出問題都係 encoder 卡頓時；動畫會跳過餘下渲染。
Log：`ENC raw A=1 B=1` → `A=0 B=0` → `A=1 B=1`（雙 bit 同時跳，唔係正常正交）。

**原因**
- 之前 frame gate 喺 pipeline 未 drain 時 skip `lv_timer_handler()`；
  LVGL 的動畫 timer 同 render 同一個 call，skip 會令動畫計時停頓，
  之後一次過跳幾步 → 「跳過餘下渲染」。
- encoder polling 見到雙 bit 跳變（11→00）都會更新 `last`，打亂解碼／
  產生多餘 delta，令動畫被頻繁重啟。

**修正**
- 移除 frame gate，`lv_timer_handler()` 每個 loop 都跑；幼邊框已把 invalidated
  面積縮小，撕裂交由 pipeline 背壓吸收。
- `nc_enc_drv_poll_inputs()` 只接受合法單 bit 正交轉換（`d != 0`）才更新 `last`；
  11→00 呢類 noise 直接忽略（仍然 log raw 方便診斷）。
- 重燒後 page=control_panel src=fat errors=0、pipe.fail=0。

### 7.683 2026-12-07（強制 layout 後才放初始框；取消 +2 offset；動畫 220ms）

- 左上角 ¼ 圓仍然初始出現：即使延後到 tick，`lv_obj_get_coords()` 仍可能讀到
  layout 未計好的 (0,0)；加 `lv_obj_update_layout(lv_screen_active())` 先強制 layout。
- mode 框上邊線偏低：取消之前 `mode_card y+2` offset，回到 card 真實 y。
- 動畫 260→220ms（用家覺得慢咗）。
- 重燒 page=control_panel src=fat errors=0。

**IO8/9**
- 用家會將 IO1/IO2 移到 GPIO8/9 測試；到時要改 hardware.json ENC confirm=8/9
  再 rebuild（GPIO8/9 目前係 SPI1 APA102，enable=0 空閒）。

### 7.684 2026-12-07（encoder resync；初始框強制 invalidate；按鈕改 GPIO8/9）

**Log 問題**
`ENC raw A=1 B=1` 每 5ms 重複 → invalid 跳變（11→00）時唔更新 `last`，
`st != prev` 永遠成立，狀態卡死＋log 洗版。
- 修正：**永遠更新 last**；只有合法 `d != 0` 才計 delta/edges（invalid 跳變只 resync）。

**左上角綠色 ¼ 圓**
- 初始 place 完成後 `lv_obj_invalidate(lv_layer_top())`＋
  `lv_obj_invalidate(lv_screen_active())`，強制清走殘影。

**IO8/9**
- 用家將按鈕移到 GPIO8/9；hardware.json/wiring.json ENC：
  `confirm: 8, back: 9`。
- 上傳 `/config/hardware.json`、reboot 後 `input.raw=15`（A/B/C/K 全部 idle high），
  即 GPIO8/9 已讀到、pull-up 正常；按下應該變 11／7。
- `edges=0`（開機冇 noise）。

### 7.685 2026-12-07（encoder 改 1kHz 專用 task；按鈕 confirm/back 對調；圓角改 place 時才建）

- Encoder 轉動仍然「每隔幾格跳一批」：display loop poll 約 5ms，會漏正交狀態
  （log 10→00→01→11，有時缺 01）。改成 **獨立 enc_poll task 1kHz** 讀 A/B，
  UI 唔再 poll A/B，避免漏格。
- 按鈕 confirm/back 對調：ENC `confirm=9`、`back=8`（用家指實機反轉）。
- 左上角 ¼ 圓：之前角落 arc 在 `cp_ensure_frame()` 已建立，未 place 前仍有
  極短時間喺 (0,0)。改成 **`cp_place_frame()` 內 `cp_make_corners()`**，
  建立同一 call 即 layout，唔會再有未配置位置顯示。
- 上傳 `/config/hardware.json`、reboot：`input.raw=15`（A/B/C/K idle high）、
  `edges=0`。

### 7.686 2026-12-07（動畫 170ms、初始全屏重畫；仍未解問題列明跟進）

**本輪**
- 焦點框動畫 220→**170ms**（用家覺得慢）。
- 初始 place 完成後 `lv_obj_invalidate(lv_screen_active())`＋`lv_refr_now(NULL)`，
  強制一次完整重畫，嘗試清走開機左上角綠色 ¼ 圓殘留。
- 按鈕確認方向已對調（confirm=9、back=8），`input.raw=15`。

**仍未解（下次跟進，重要）**
1. **左上角綠色 ¼ 圓**：即使 arc 延後到 `cp_place_frame()` 建立、隱藏到
   layout 完成、再加全屏 invalidate＋refr，用家仍然見到。高度懷疑係
   **panel／pipeline 開機殘留像素**或 LVGL 全屏首幀未覆蓋 top-left，
   唔一定係 arc。下次要：
   - 用 `lv_canvas` 或全屏黑色 obj 強制填一次 top-left；
   - 或者暫時移除 4 個 arc 圓角，確認 ¼ 是否消失（隔離來源）；
   - 量度開機第一幀 pipeline 是否由 (0,0) tile 開始。
2. **上下移動時橫向線條「時幼時闊」**：4 條 bar 固定 2px，理論上唔會變；
   懷疑 arc 圓角與 bar 重疊／LVGL 對齊取整造成視覺差。下次可：
   - 用單一 rounded border obj（唔用 bar+arc）只在動畫完成時顯示；
   - 或把 bar 厚度改 3px、arc 寬度一致，確認重疊；
   - 錄慢動作確認係頂線定底線變。
3. **Encoder 每幾格跳一批**：已改 1kHz task，仲要實測；如仍漏，
   下一步直接上 ESP32 **PCNT** 硬件正交計數。
4. IO8/9 按鈕已通，但長按 back 700ms 未實測。

**驗證**
- firmware 已重燒：page=control_panel src=fat errors=0、input.raw=15、edges=0。
- 動畫 170ms。

### 7.687 2026-12-07（用家發現：最後一格冇推送；動畫完成後強制 final refresh）

**用家觀察**：問題似係「最後一格沒有推送」——動畫尾段／初始位置嘅最後一個 tile
未真正送去 panel，所以見到殘影、線條粗細／未歸位。

**修正**
- `cp_anim_done()` 唔再喺 anim callback 內直接 `lv_refr_now`（會 re-entrant）；
  改設 `s_cp_need_final_refr = true`。
- `nc_ui_tick()` 見到 flag：`lv_obj_invalidate(lv_layer_top())`＋`lv_refr_now(NULL)`，
  喺安全 context 強制完整 render，確保最後一格 push 出去。
- reset 時清 flag。
- 動畫 170ms；初始 place 亦有 full refr。
- firmware 已重燒：page=control_panel src=fat errors=0、input.raw=15。

**跟進**
- 如果 final refr 後仍然有左上 ¼ 圓，下一步直接移除 arc 圓角隔離來源；
- 橫向線條時幼時闊仍待慢動作確認。

### 7.688 2026-12-07（找到 ¼ 圓來源：初始 card coords 0×0；加 valid-size guard）

**用家觀察**：切換第一下會「先到正確位置，再跳去下面」；¼ 綠圓同樣。
**根因**
- 初始 pending placement 時 `mode_card` 仍然 0×0（layout 未完成）；
  `cp_place_frame()` 照樣建立 arc／bar，四條邊＋角全部放喺 (0,0)，
  所以左上角見到一個綠色 ¼ 圓。
- 第一次有輸入時，animation 由 (0,0) 重新計正確座標，所以見到
  「先到正確位置，再跳去下面（brightness 卡）」。
**修正**
- `nc_ui_tick` pending init：只有 `lv_obj_get_width/height(mode_card) > 0`
  才 `cp_place_frame()`；否則保留 pending，下一個 tick 再試。
- `cp_place_frame()` 自己再 check w/h >0，先至 `cp_make_corners()`；
  唔會喺 (0,0) 建 arc。
- 動畫 170ms；firmware 已重燒 page=control_panel src=fat errors=0。

### 7.689 2026-12-07（top-left 用背景色遮蓋；動畫完成後重新 place 真正邊框）

**用家指示**：¼ 圓仍在左上角；先用東西遮蓋／次序問題。動畫完仍未能停在正確邊。

**實作**
- 新增 `s_cp_cover`：top layer 上 (0,0) 28×28、顏色 **0x07080C**（page 底色）、
  無邊框；每次 place／final refresh 都 `lv_obj_move_foreground()`，
  蓋住左上角殘留 arc。card 由 x12 y30 開始，唔會遮到內容。
- `cp_anim_done()` 只設 `s_cp_need_snap`；下一個 `nc_ui_tick()` 用
  `s_cp_target_card` 再 `cp_place_frame(card, false, edit)`，**重新讀 card 真正座標**
  （唔用動畫期間快取 target），再 final refresh，確保最後停在正確邊。
- firmware 已重燒：page=control_panel src=fat errors=0、input.raw=15。

**風險**
- Cover 係硬編 page 底色；如果日後 theme 改色，左上角可能見到色差。
- 真正來源仍未 100% 確認；cover 係 workaround，按用家要求先遮蓋。

### 7.690 2026-12-07（移除黑色遮蓋／4 邊＋arc；改回單一 rounded outline frame）

**用家回饋**：左上角變成永久黑色方格；邊框仍然唔在正確位置。

**修正（簡化到底）**
- 移除 `s_cp_cover`（黑方格）、4 條 bar、4 個 corner arc。
- 焦點框改回 **單一 `lv_obj` rounded outline**：
  - bg 透明、border 2px（edit 3px）、radius 12、pad 0；
  - 位置／尺寸直接跟 card `lv_obj_get_coords()`；
  - 動畫用 **單一 progress anim 0→1000** 直接改 x/y/w/h；
  - 完成後 tick 用 target card 重新 place＋final refresh。
- 好處：位置一定同 card 一致，冇 bar/arc 各自定位偏差，亦冇 ¼ 圓。
- 代價：outline 會 invalidate 整個矩形，動畫可能比幼邊版本慢／易撕裂；
  但先換取正確位置，之後可再諗「static 用 outline、動畫用幼邊」混合。
- firmware 已重燒：page=control_panel src=fat errors=0、input.raw=15。

**跟進**
- 如果動畫又變卡／撕裂，下一步做混合：靜止用 rounded outline，
  動畫期間才換 4 幼邊（但兩者共用同一 final geometry）。

### 7.691 2026-12-07（回顧 §7.680–7.690；焦點框改混合：靜止 rounded outline、動畫幼邊）

**今日更新回顧**（§7.680–7.690）
- encoder：ISR→poll→1kHz task；`steps=4` 除數；invalid 跳變 resync；
  `input.raw` 診斷；按鈕移到 GPIO8/9、confirm/back 對調。
- 焦點框：bar/arc→cover→移除，最後改單一 rounded outline；
  初始 placement 延後到 layout 完成；動畫 260→170ms；
  完成後 fresh place＋final refresh（用家觀察「最後一格冇推送」）。
- 仍未實機確認：左上 ¼ 圓、線條粗細、動畫撕裂、長按 back。

**本輪（未上機）**
- 焦點框改 **混合模式**（§7.690 follow-up）：
  - 靜止：單一 rounded outline（radius12、2/3px）。
  - 動畫：隱藏 outline，改用 4 條 2px 幼邊（無 arc）；
    progress anim 同時更新隱藏 outline 幾何＋可見幼邊。
  - 完成：隱藏幼邊、顯示 rounded outline、fresh place＋final refresh。
  - 目的：保留圓角＋正確位置，同時避免 outline 每幀 invalidate 全矩形。
- 已 build 成功；**裝置未連線**（`/dev/cu.usbmodem11401` 不在），未 flash／未實測。
- web tests 309 passed, 1 skipped。

**下次上機先做**
1. flash 7.691，確認 ¼ 圓已消失、框貼邊。
2. 測動畫有冇撕裂／線條粗細；如仍撕裂，檢討 bar 2px 與 outline 3px edit 差異。
3. encoder 1kHz／按鈕 8/9／長按 back 700ms 實測。
### 7.692 2026-12-07（NCSTATE ver 2：兩個 CRC、FILE_FP 快路徑、缺檔保留快取）

**用家要求**：「一開始先掃描所有 .json 獲取佢哋一整個文件嘅 CRC，然後先對比，
判斷之後才正式用真正嘅緩衝區建立並且儲存快取檔案」＋「只有緩存檔案都應該讀得到」。

**格式（NCSTATE ver 2，header 26 B → 30 B）**
- 加 `file_fp u32`（config **檔案 bytes** CRC ＋ `NC_STATE_KEYS_VERSION`）；
  `flags` 低 8 bit = 造檔時讀到幾個 config 檔；`src_hash` 保持「值集 CRC」。
- 兩個 CRC 分工：`file_fp` 決定「使唔使重建」（寧緊勿鬆）；`src_hash` 決定「值有冇
  變、要唔要重寫」（改 `_comment` 唔會令回寫值失效）。舊 ver 1 cache 一律當唔夾，
  由 L1 重生一次（派生資料，冇損失）。

**開機（`nc_state_boot_sync`）改成三條路**
1. `file_fp` 同＋檔案數同 → **fast**：直接 decode 入 RAM store，
   唔 `build_records`、唔對拍、唔寫盤。
2. 檔案數變少（JSON 唔見咗）→ **keep**：保留快取，唔用出廠預設蓋掉回寫值。
3. 否則照舊：造 records → `src_hash` 同 → **hit**（cache 贏、只 prune）；唔同／壞檔 → 重建。

**配套**
- `nc_state_file_peek()` 只讀 30 B header（唔讀 payload、唔計 CRC）；
  開機其實**一次開檔**讀完成個檔，header 同 payload 共用同一 buffer（FAT 開檔 ~3 ms／次）。
- `nc_state_file_save()` 加 `fsync`（rename 之前落盤，避免斷電變「新檔名＋舊內容」）。
- `status cfg.state` 新增 `fast`／`fp`／`nfiles`。

**真機實測（CP-F，fw 5dd97fa0）**
- OTA 後第一次：舊 ver 1 cache 被拒 → 重建 93 B（`rebuilt:1`）。
- 連續開機：`state_us` **9.6 ms → 4.3 ms**（fast）；`file_fp` 唔中但值同 →
  `hit:1 fast:0`，7.3 ms，**冇重寫**。
- 刪 `tasks.json` 再開機：cache 保住（`hit:1 rebuilt:0`，值無變），之後已原檔還原。

**網頁工具（WebMaster）**
- 新增 `ncbin.py` ＋ `/api/ncbin`：`.ncst`／`.ncc` 由 magic 決定身份
  （NCSTATE／NCSTORE／NCNAMES／NCLAYOUT），顯示信封＋逐筆 record（key→schema 名／unit／值）。
- `40-files.js`：IDE 檔案樹點 `.ncst`／`.ncc` 由「下載」改成開 NC 檢視器；
  `86-ncbin.js` 負責顯示。ver 1／ver 2 header 都讀。
- 修好 `_records_crc`：原本 segment 式 `zlib.crc32` 語義錯，值集 CRC 永遠對唔上；
  現在真機 89 B `state.ncst` 的 `src_hash` 對得上（0x2caa84b5）。
- 測試：`tests/test_ncbin.py` 15 項（真機 hex golden ＋ ver1/ver2 ＋ NCNAMES／NCLAYOUT）。

### 7.693 2026-12-07（NCSTORE 收尾：`.bak` 復原、同值唔寫、clear 刪備份；文件補齊）

**背景**：§7.692 的 NCSTORE／`nc_cred` 已經上板用，但 review 發現三個「寫了但冇人用」
的缺口，而且幾份權威文件仍然講 NVS。

**修 1：`.bak` 只寫不讀**
- `flush` 一直保留 last-known-good，但 `load` 從來唔讀 → 主檔一壞，**權威憑證直接當空 DB**
  （`nc_cred_count()==0`，之後一 `add` 就覆寫，舊資料真正消失）。
- 現在 `nc_db_load()`：主檔唔得 → 讀 `<path>.bak`；成功就記住 `s_from_bak` 並 `W` log 明示。
- 由 `.bak` 救返之後第一次 `flush`：只刪壞主檔，**唔會** rename 它去蓋好 `.bak`
  （照舊流程做＝用壞檔覆蓋唯一好備份）。
- 主檔同 `.bak` 都唔得 → 明示錯誤、空 DB、**唔覆寫原檔**（同以前一樣）。

**修 2：同值寫入誤報 dirty（每次開機重寫 FAT）**
- `set_rec()` 以前無條件 `s_dirty = true`；`save_all()` 又全刪全寫 →
  每次開機 WiFi 連上都會 `nc_cred_mark_good()` → 整份 `store.ncst` 重寫一次。
- 現在：`set_rec()` 比對 type／len／bytes／u，同值回 `ESP_OK` 唔改 dirty；
  `save_all()` 先 `db_matches()`，清單一樣就完全唔寫（連 delete 都唔做）。
- `status cfg` 加 `db:{n,gen,dirty}`：**連續開機 `gen` 不變＝真係冇寫盤**。

**修 3：`clear` 之後 `.bak` 仍然有舊密碼**
- `nc_cred_clear()` 現在 flush 完會刪 `<path>.bak`。
- 否則「clear 完仲可以由備份救返舊 SSID＋密碼」，清機賣機都唔安全。

**文件（原本完全冇 NCSTORE）**
- `state-storage-format.md`：§1 改「一個信封、三個 magic」（NCSTATE／NCSTORE／NCLAYOUT）、
  §1.5 同 §6 magic 表加入 NCSTORE、新增 §13（key 空間／寫入規則／讀入次序／診斷）、
  §11 保護層加 L3。
- `commands.md`：`0x1103 STATUS_SET` 加 `wifi.cred`（add／del／good／clear／list），
  明講**永遠唔回密碼**，並記低 `network.json credentials[]` 只 seed 一次。
- `wifi-credentials.md`：整篇重寫（NVS `nccred`／`0xF038`／30 秒重試全部過期）。
- `docs/README.md`：補 `state-storage-format`／`state-schema` 索引（一直冇入），
  更新 `wifi-credentials` 描述。

**Repo 清潔**
- `a103ba5` 誤 commit `.devtmp/` 35 個檔（含 `.devtmp/pytest/*` 暫存與手動 dump）：
  已 `git rm --cached`（本機檔案保留）＋`.gitignore` 加 `.devtmp/`。
- 移除未用的 `NC_DB_KEY_META_GEN`／`NC_DB_KEY_META_LAST`／`nc_db_reason_t`：
  generation 實際存喺 header `flags`（16 bit 會 wrap），留低只會多一個「第二個真相」。
- 補回兩個手寫 stub（`pxLayer_test`／`pxProgram_test` 的 `sdkconfig.h`）：
  `.gitignore` 的 `!tools/hosttest/*/include/sdkconfig.h` 已放行，但一直冇 `git add`。

**驗證**
- host：**38/38 全綠**。`ncStore_test` 由 8 節加到 10 節：`.bak` 復原、冇 `.bak` 時報錯、
  復原後寫入保護備份、同值 `put`／`mark_good` 唔加 generation、`clear` 刪 `.bak`。
- build：`ESP32-S3-Control-Panel-F` OK，`0x16cfc0`（1,494,976 B），
  **+784 B** vs §7.692 合併後那顆。
- WebMaster：pytest **327 passed, 1 skipped**。
- **未上板**：`/dev/cu.usbmodem1401` 開唔到（`Operation not permitted`）。
  下次上板先做：① 連續開機兩次睇 `status cfg.db.gen` 不變；② 手動寫壞
  `store.ncst` 再開機，確認 log 有「由 .bak 復原」而且憑證仍連得上。

### 7.694 2026-12-07（上板驗證 §7.693；抓到兩個真 bug：USJ 64 B 回覆扣押、WebMaster identify 被去重）

**上板環境**：CP-F（`/dev/cu.usbmodem1401`，USJ 303A:1001），WebMaster `127.0.0.1:8011`。
OTA 由 `f7b486e-dirty` → 新 image **1,495,072 B**（+96 B vs §7.693 那顆）。

**§7.692／§7.693 逐項實測**
- 升級後第一次開機：舊 ver 1 cache 被拒 → 重建 93 B（`state_us` 269 ms，一次性）。
- 第二次開機：`state.fast=1`、`state_us` **4.16 ms**（§7.692 的 4.3 ms 重現）。
- `db` 新欄位：加第 1 組憑證 → `{n:2,gen:1}`；第 2 組 → `{n:4,gen:2}`。
- **同值唔寫**（§7.693 修 2）：重複 add 同一個 ssid+pw → `gen 2` **唔變**；
  `mark_good` 第一次 `gen 2→3`（LAST 由無變有）、第二次 **gen 3 唔變**。
  （舊碼兩個情況都會重寫。）
- **`.bak` 復原**（§7.693 修 1）：把 `store.ncst` 覆寫成 22 B 垃圾（`.bak` 留 gen3）
  → reboot → `db {n:5,gen:3}`、3 組憑證仍在、**主檔仍然係垃圾**（復原唔寫盤）；
  再加一組 → 主檔寫返好（gen4、109 B）、**`.bak` 仍是 gen3，冇被垃圾覆蓋**。
- **clear 刪 `.bak`**（§7.693 修 3）：clear 之後 `.bak` 消失，`db {n:1,gen:5}`。
- WebMaster 檢視器：`/api/ncbin?path=/config/store.ncst` → magic `NCSTORE`、
  「權威資料 DB」、7 筆 record、密碼顯示 `••••••（已遮蔽）`。

**NG 1：USJ 回覆幀剛好 64 的倍數 → 主機永遠收唔到**
- 症狀：`/api/file` 下載 `store.ncst`（109 B）一直 504；`FILE_QUERY` 反而正常。
- 量法：raw serial 逐個 `want` 掃（`/config/hardware.json` 做對照）：
  **frame 64／128／192／320 B 全部冇回覆**，127／129／198／262 B 0.2 s 內到；
  下一個請求一到，前一個「遲到」的幀先吐出（所以看起來像延遲）。
- 原因：USJ TX FIFO 64 B，最後一筆剛好填滿 → 硬體自動 flush → 主機視為
  「未完成的 USB transaction」。ESP-IDF 的 `usb_serial_jtag_ll.h`
  （`txfifo_flush` 註解）已寫明：FIFO 滿時要**等 FIFO 空再 flush 一次**＝補 ZLP。
- 修：`main.c` 的 `jtag_write()`，`len % 64 == 0` 時補一個 ZLP（流內容不變）。
- 上板驗證：64／128／192／320 B 全部即到；`/api/file` 109 B、`/api/ncbin` 都通。
- 教訓：**這不是 DB 邏輯問題**，只是 `store.ncst` 恰好 109 B（`FILE_READ` 回覆
  = `n+19` = 128 B）踩中。任何 108 B／173 B／… 的檔都會踩，遲早要修。

**NG 2：WebMaster 重連之後用廣播（firmware 其實冇錯）**
- 症狀：重連之後 `addr=0xffff`，STATUS／FILE／OTA 全部 timeout（廣播被 DROP）。
- **先講清楚：0x100D 唔回覆係設計正確**。firmware 對同一個問者的廣播點名有
  `disc_ff_recent()` 去重（回過就唔回），所以「唔回」＝「上次已經答過你」。
  （用家 2026-12-07 指出：唔回覆本身就代表設定好。）firmware 一行都冇改。
- 真正的問題在客戶端：WebMaster 重連時**把 cid 丟了**，然後用 0xFFFF 發車。
- 修（兩層）：
  ① 記住每個 port 學過的 cid（`state.cids`）；重連先用它發一個最便宜的
     `STATUS_GET sys` 驗證，成功就直接用（**唔會再行 0x100D**）。
  ② 只有完全未知／驗證失敗（換機、換 port）才 force 點名（`force=1`）＋重試 3 次。
- 實測：重連 **0.35 s**、每次都係 0x9830；server 重啟後第一次 0.20 s（要 force 一次）。

**逐條線路審查（用家問「需不需要檢查所有線路？」）**
- **USJ**：中招（已修，上面的 NG 1）。
- **CDC（TinyUSB）**：**唔會中** —— TinyUSB 自己在 transfer-complete 補 ZLP
  （`cdc_device.c` 的 `tu_edpt_stream_write_zlp_if_needed()`），所以 `cdc_send()` 不用改。
- **UART／TCP／WebSocket／UDP**：全部是 stream／datagram，冇「短包結束 transfer」
  這個概念，不受影響。
- **`nc4_bus` 轉寄**：落到目的 link 的 send，跟上面。
- 結論：只有「應用自己管 USB FIFO」的 USJ 需要補 ZLP；其餘線路**不需要**動。
  詳見 [frame.md §3.5.1](01_protocol/frame.md)。

**未做／要注意**
- 板上測試憑證已 clear（`cred=0`），board 留乾淨。

**驗證**：host **38/38**、WebMaster pytest **327 passed / 1 skipped**、
build `0x16d020`＝1,495,072 B、OTA 成功（sha256 `5c107701…`）。

### 7.695 2026-12-07（`store.ncst` 搬去 `/data/cache`：config 只放人改的 JSON）

**用家指示**：「`/config/store.ncst` — 所有緩衝累積都要放去 cache」。
**規則（定案）**：`/data/config` 只放**人改**的 `*.json`；由機器寫入／累積的
一律放 `/data/cache`（`state.ncst`、`store.ncst`、layout…）。

**改動**
- `NC_DB_PATH`：`/data/config/store.ncst` → **`/data/cache/store.ncst`**（`.bak` 跟住）。
- 一次性遷移 `migrate_legacy()`：開機見新位冇檔、舊位有 → `mkdir cache` →
  `rename`（連 `.bak` 一齊）→ 照讀。rename 失敗就**今次照讀舊檔**、下次再試
  （唔可以因為搬檔失敗而冇咗憑證）。
- `nc_db_flush()` 寫入前自己 `mkdir /data/cache`（空目錄唔會入 FAT 映像）。
- 文件：state-storage-format §13／新增 §13.1（遷移）、wifi-credentials、
  state-system、state-activation、commands.md、docs/README 全部改路徑。

**上板實測（CP-F，OTA 1,495,696 B／sha `e39e4dd5…`）**
- 升級後：`/config/store.ncst` **404**、`/cache/store.ncst` **200**，
  `db {n:1,gen:5}` 與升級前一樣（憑證／generation 冇變）。
- 遷移後寫入：`add` → `{n:3,gen:6}`；`.bak` 出現在 `/cache/`。
- 重開機：`{n:3,gen:6}`（由 cache 讀返）；`clear` → `{n:1,gen:7}`、`.bak` 消失。
- `state.fast=1`；第一次開機 `store_us` 61 ms（遷移＋讀檔，一次性）。

**注意**
- `cache/` 由「可以全刪」變成「**只有 store.ncst 唔可以刪**」；
  將來如果有「清 cache」功能／腳本，要跳過它（header 已寫明）。
- 舊路徑 `/data/config/store.ncst` 遷移後唔會留副本；之後只寫 cache。

**驗證**：host 38/38（`ncStore_test` 用 temp path，唔受遷移影響）。

### 7.696 2026-12-07（manifest → `NCMANIF`；上傳／刪除自動入索引）

**用家問**：「文件系統也適合做進 `.ncst`」＋「確認上傳係咪自動記錄」。
**先答後半**：舊版**唔會** —— manifest 只由 `0x200B FILE_SCAN` 寫；raw `FILE_*`
上傳之後清單唔變，刪檔之後仍然留住（UI 看起來自動，係因為 UI 每次操作後自己
叫一次 rescan＝全樹重掃 2.1 s／27 檔）。

**新格式 `NCMANIF`**（NCSTATE 家族、`/data/cache/manifest.ncst`）
- header 16 B：`"NCMANIF\0" | ver u16 | reserved`；
  record：`type u8 | path_len u16 | path | payload | crc32 u32`；
  `SET`＝size＋sha256[32]＋flags、`DEL`、`FLAG`（confirm 只改 flags）。
- **逐筆 CRC**＋append-only：上傳只寫檔尾一筆，唔使重算全檔；斷電寫壞一筆，
  reader 停在那裡，之前 entry 全部仍然有效。
- 每筆 ~60 B（舊 JSON ~110 B：sha 由 64 hex 變 32 B binary）。

**自動記錄（decode tick 套用，handler 唔做 FAT）**
- `FILE_END` → SET（`.bak` 在 → `p=1`）；`FILE_DELETE` → DEL；
  `FILE_CONFIRM` → FLAG(`p=0`)。
- `FILE_UNDO`（內容變返舊版、sha 要重算）／開機見到冇索引檔 → 全量重建。
- `FILE_SCAN` 保留做 compaction；舊 `/manifest.json` 建成後自動刪。

**上板實測（CP-F，OTA 1,495,696→1,497,440 B）**
- 開機自動建 `/cache/manifest.ncst`（776 B、12 筆），舊 `manifest.json` 404。
- raw `FILE_*` 上傳 → **0.5 s 內**多一筆（`s`／`h` 正確、`p=0`），冇叫 scan。
- 覆寫同一檔 → `p=1`；`FILE_CONFIRM` → `p=0`；`FILE_DELETE` → 條目 0.5 s 內消失。
- 重開機 → 照讀 NCMANIF（12 筆），唔會重新掃描。
- 檢視器：`/api/ncbin?path=/cache/manifest.ncst` → kind `ncmanifest`、18 條 record
  （12 SET＋測試留下的 DEL／FLAG，append-only 正常）。

**測試**
- host **39/39**：新增 `ncManif_test`（header／SET／DEL／FLAG **golden bytes**＋CRC／
  截斷／未知 type／超長 path）。
- WebMaster **333 passed / 1 skipped**：新增 `test_ncmanif.py` 6 項，
  其中 C 與 Python 用**同一組 golden bytes** 互相釘死，格式唔會兩邊漂移。

**未做／注意**
- 索引 append-only，長期大量改檔會長大；`FILE_SCAN` 會 compact（正常 200 檔 ~12 KB）。
- SD（`target=1`）仍然未支援。
- `pending` 的來源仍然係「`.bak` 存在」（同舊 JSON 一樣）。

### 7.697 2026-12-07（WebMaster：**刷新**同**重建**分開兩粒掣）

**用家問題**：有時只想「重新獲取索引」，但 UI 個掣係「重建」（全量 FILE_SCAN）。
**實情**：檔案頁本來有「重建索引」＋一粒無字 `⟳`（只 loadManifest），但 **IDE 樹個
`⟳` 係重建** —— 同一個 icon 兩種行為，難怪撞板。

**實情 2**：`switchView('files')` 會把 `files` 轉去 `ide`（舊「檔案」頁已併入 IDE），
所以用家日常見到的其實是 **IDE 檔案樹**左上角那個 `⟳` —— 它正是「重建」。
真正要改的是 IDE 那粒。

**改動**
- **IDE 檔案樹**（真正會用到的介面）：**`⟳`** = 刷新（只 GET `/api/manifest`，
  tooltip 寫明唔會掃描）、**`重建`** = FILE_SCAN 全量重掃（文字掣，tooltip 寫明重算 sha）。
  兩個字元加起來放得落，唔會再擠成直排。
- 檔案頁（已併入 IDE，仍然保留）：`⟳ 刷新` ＋ `重建索引`。
- 新 `refreshIndex()`：重讀索引＋toast「索引已更新（N 個檔）」；未建立索引就提示按重建。
- 存檔／上傳／刪除之後由 `rescan()` 改為只 `loadManifest()`（§7.696 已自動記錄）；
  `undo` 例外：等 1.2 s 讓 firmware 全量重建完再讀。
- 前端 JS 版本 `?v=` n2 → n3（cache-busting，唔會食舊 cache）。

**實測（真瀏覽器＋真板）**
- IDE 樹頭：`⟳`＋`重建`，tooltip 分別係「只重讀索引」同「FILE_SCAN 重算 sha」。
- 按 `⟳` → toast「索引已更新（12 個檔）」、foot「12 個檔」，冇 FILE_SCAN。
- 按「重建」→ manifest 由 **1044 B／18 條**（append 痕跡）compact 成 **776 B／12 條全 SET**。

**文件**：`esp-webmaster-test.md` §2.1 改寫（兩粒掣、`/cache/manifest.ncst`、唔需要手動重建）。

### 7.698 2026-12-07（模式目錄抽出來：`NCMODES`＋`0x3101/0x3107` 由它答）

**背景**：板上有三套互不相通的「模式」——`CP_MODES[4]`（UI 卡，寫死）、
`k_pixel_modes[5]`（UI items，寫死）、`/data/pixel/modes/*.json`（pixel 引擎）。
CP-F 冇 pixel → `0x3101` 連 handler 都冇（timeout），UI 只可以顯示假資料。

**定案（用家）**
1. **單一目錄**：控制多個節點用「廣播同一個 mode id」，唔會每個節點一份。
2. **最後寫入者勝**：local 掃描／remote 查詢都整份覆蓋；pixel 冇回寫機制，安全。
3. **先取 id 佔位、再取詳情**：同 mp 的 `set_remote_list()` → `set_remote_detail()`。

**做咗**
- 新 component `components/sys/mode`：`NCMODES`（`/data/cache/modes.ncst`）——
  header 20 B＋record（id u16、name），整份原子覆寫，`.bak` 復原，2 s 節流。
  API：`set_local()`／`set_remote_ids()`／`set_remote_name()`／`find()`。
- `0x3101/0x3102`、`0x3107/0x3108` **由 catalog 答**（唔再依賴 pixel 任務）；
  pixel 任務內重複的 `0x3101` handler 已刪。
- pixel：`nc_px_layer_load_all()` 成功 → `nc_mode_catalog_set_local()`（source=local）。
- B02 開機 `nc_mode_catalog_boot()`（缺檔＝空目錄；有 `.bak` 就復原）。
- `status cfg.modes = {src, n}`：source（0 無／1 local／2 remote）＋筆數。
- 文件：[mode-catalog.md](../03_notes/mode-catalog.md)；magic 表加 `NCMODES`。

**上板（CP-F，OTA 1,500,544 B）**
- `0x3101` 之前 timeout → 現在回 `0x3102`（`00 00`＝type 0、count 0）；
  `0x3101 type=1` → `01 00`；`0x3107 (1,2)` → `0x3108`（total_ms 0、空名）。
- 目錄檔未建立（CP-F 冇 local／remote 來源）→ 開機 log「未有目錄 → 空」；
  `status cfg.modes = {src:0, n:0}`。
- Matrix LED 板 build OK（pixel feed 編得過，未上板）。

**未做（下一步）**
- 面板 remote fetch client：`0x3101→0x3102`、逐筆 `0x3107→0x3108` 寫入目錄。
- UI 模式卡改讀目錄（`CP_MODES` 仍然寫死）。
- 選擇持久化（`last_mode_id` 入 NCSTORE）＋UI confirm 時送 `0x3105`。

### 7.699 2026-12-07（模式流程測試環境：乾淨底＋harness；CP-F mock 映像 panic）

**用家指示**：先建立「乾淨、乜模式都冇」嘅底，再按
① JSON 文件建立模式 → ② 倒數發送 → ③ 緩衝文件輸入 → ④ 指令取回 測試。

**做咗**
- `tools/mode_test.py`（新）：`status／clean／json／set／buffer／fetch／all` 七個 stage，
  每步印 PASS／SKIP／FAIL 同證據；SKIP = 目標板冇 pixel（唔當失敗）。
- **乾淨底實測（CP-F，display 映像）**：
  `status cfg.modes={src:0,n:0}`、`0x3101` 回 0 筆、`mode_test.py clean` PASS。
- 為跑 ②③，建了測試 project `ports/project/S3/ESP32-S3-Control-Panel-F-ModeTest`
  （CP-F 硬件＋pixel＋content、driver.json LED **mock**、唔開 display），build OK
  （840.8 KB），OTA 後 `act.run` 有 led；上傳樣本 content（effects／map／modes／registry）。

**結果：pixel 任務一起就 panic（已回復）**
- 開機 `tm: start [pixel_encode_task]` 之後即刻 `Guru Meditation (LoadProhibited)`，
  連續 3 次 → 自動入安全模式（跳過 pixel／render）。
- backtrace（addr2line）：`heap_caps_get_largest_free_block` ←
  `spi_flash` get_buffer_malloc ← FAT/WL 讀取（`ff_wl_read`）；即係**讀 FAT 時
  heap 已經爛咗**。
- 未定論：可能係該板 pixel／content 路徑本身、或者樣本只有 `*.json` 而冇
  `*.nce` 編譯效果（loader 用 `.nce` 認 effect）。唔係 catalog 寫入路徑
  （開機只讀目錄，`save_now` 未跑過）。
- **已復原**：刷返 display 映像（`ESP32-S3-Control-Panel-F.bin`）、還原
  tasks／driver、清走樣本 pixel 內容；board 回到 `act=sdio,spi,tft,usb`、
  `modes={0,0}`。

**隔離結果（同日第二輪）**
- `tasks=[render]` → **正常**（mock 輸出層 OK，環建立）。
- `tasks=[paint, effect]`（冇 render／環）→ 正常；paint 只 log「找不到 prd 環」，
  而且 `content_start_pipeline` 喺冇環時**提早 return**，所以 catalog 唔會被餵
  （解釋了為何 modes 一直 0）。
- `tasks=[render, paint]`＋**空內容** → **Interrupt WDT**。
- `tasks=[render, paint, effect]`＋有內容 → **LoadProhibited**（heap 損壞，FAT 讀取時）。
- 結論：**catalog 服務本身正常**（0x3101/0x3107 有答）；係 CP-F 這塊板的 pixel
  **paint 路徑（mock 後端）本身會死**，同 catalog 無關。已再度刷返 display 映像、
  還原 configs、清空 `/pixel`（`modes={0,0}`、`act=sdio,spi,tft,usb`）。

**下一步（等拍板）**
- 用有 pixel 的板（Matrix／Show）跑 `mode_test.py all`；或者
- 另開一條 bug 查「paint＋mock 環」的 IWDT／heap 損壞（呢個係獨立嘅 pixel bug）。

### 7.700 2026-12-07（CP-F 上跑通模式管線＋UI 模式卡改讀目錄）

**panic 真因（不是 pixel bug、也不是 catalog）**
- paint 的 `on_start`（`content_start_pipeline`）是在 **main task** 上下文跑的
  （`start_slot → on_start`），會 `opendir`／讀 JSON。
- 測試 project 冇繼承 CP-F 正式 project 的 `CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192`
  → **main task 爆棧**，表現成 FAT 讀取時的 heap 損壞（LoadProhibited）／IWDT。
- 修法：ModeTest project 加 `CONFIG_ESP_MAIN_TASK_STACK_SIZE=12288`（留餘裕）。

**修好之後：CP-F 上全套流程 PASS**（`tools/mode_test.py`）
- `reset`：清走模式檔 → `modes {src:1,n:0}`、`0x3101` 0 筆。
- ① JSON：上傳 `/pixel/modes/demo.json` → `0xF06F` reload → 清單 `0x103`、
  `0x3107` 名 `demo`。
- ② 倒數：`0x3105 type=1 id=3 delay=4000ms` → 倒數期間 `0x3103` 仍然 id=0／run=0，
  4 s 後 id=3、elapsed≈628ms、run=1。
- ③ 緩衝：FILE 三連上傳 `demo_buf.json` → 清單 `[0x103,0x104]`。
- ④ 指令取回：`0x3101` 2 筆；逐筆 `0x3107` → `demo`／`demo_buf`。
- （測試工具修正：MODE_SET 冇 ACK → 用 0.3 s timeout，否則等 3 s 會令倒數觀察失效；
  `0x3108` 的 name 長度在 offset 6，不是 8。）

**UI 模式卡改讀目錄（同一個真相）**
- `nc_ui_spec.c`：刪 `CP_MODES[4]`（Aurora／Sweet Rain／Ember／Tide 寫死），
  改 `cp_mode_count()/cp_mode_name()` 讀 `nc_mode_catalog_*`；目錄空顯示
  「（未有任何模式）」；計數 `x / n`；旋鈕邊界按目錄長度。
- `nc_ui_data.c`：`pixel.modes` items 改由目錄出（id/name），不再寫死 5 個。
- display_task `REQUIRES ... mode`。
- 板上實測（combined 映像 display+pixel+content）：`page control_panel`、
  42 widgets、errors 0；`modes {src:1,n:2}`；UI 模式卡顯示 `demo`／`demo_buf`。

**目前板子狀態**：跑 `ESP32-S3-Control-Panel-F-ModeTest`（display＋pixel mock＋
content），`act=sdio,spi,led,tft,usb`、`0x3101` 2 筆、目錄 `source=1`。

### 7.701 2026-12-08（UI＋模式融合：板上「選了就播」；display loop 建立失敗的真因）

**用家要求**：唔係「UI 或模式」二選一，而係兩者融合——UI 的模式卡要真係
控制模式管線，同一塊板驗證。

**先撞到：display 兩個 loop 建立失敗（UI 凍結）**
- `task: loop [display] 建立失敗（stack=6144）`、`[display_out] 建立失敗（4096）`
- 真因：combined 映像（display＋pixel＋content）把**內部 RAM** 用盡（boot 時
  int free 118 KB → display on_start 之後只剩 4.2 KB）；pipeline 3 格 × 20 行
  ＋ pixel 任務就爆。
- 修法：測試 project `driver.json` → `TFT.pipeline = {slots:2, tile_lines:16}`
  （省一格＋每格細 20%）。之後 display loop 正常跑：`draws=30、fps=13`。

**UI → 模式管線（融合）**
- 新 `nc_px_paint_api.h`：`nc_px_paint_request_mode(id, delay_ms)`（同 0x3105
  語義）、`nc_px_paint_current_mode()`、`nc_px_paint_stop()`。
- display 用 **weak symbol**：有 pixel 就真播；產品（冇 pixel）只顯示。
- `cp_confirm` 第二次按 = 套用：寫 NCSTORE `last_mode_id`、3 s 倒數、
  綠點跟「真正播放中」的 mode；目錄／播放中 mode 變了每秒刷新。
- id 命名空間修正：目錄係 `(type<<8)|id`、paint 表係 raw id →
  request 取 low byte、current_mode 回 `0x01xx`。

**板上驗證（最終映像，USB 直刷）**
```
CP confirm：section=0 edit=1
px_paint: UI 請求 mode=260（raw 4）delay=3000 ms
ui_spec: CP 套用 mode 260（3s 倒數，ESP_OK）
（3 秒後）px_paint: 選中 mode：demo_buf（id=4）… 環 mock.prd
```
→ UI 選單真的驅動模式管線，倒數後開播。

**待查**：這個映像經 OTA 會 `esp_ota_end` 驗證失敗（written=size 但 hash 不合），
今次改用 USB `esptool write_flash`（hash verified）繞過；OTA 路徑要另開 bug。

### 7.702 2026-12-08（UI 倒數計時＋指令模式反映；內部 RAM 見底燒到 SD／manifest）

**用家回報（板子 log）**
- `sdmmc_cmd: allocate_dma_buf: not enough mem (0x101)` → SD 讀取失敗
- `FILE_SCAN 完成：0 個檔`、`manifest.ncst` 變 16 B、`sha256 失敗`
- 即係 combined 映像把**內部 RAM** 用盡，連 SD DMA buffer 都分不到，索引被寫成空。

**修法（記憶體）**
- `CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=512`（LVGL 物件／細 alloc 落 PSRAM）
- `CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=32768`（保證 SD／TFT DMA 有內部 RAM）
- 結果：`h_int` 3,027 B → **45,007 B**；SD 0x101 消失；`FILE_SCAN` 重建 **22 個檔**。

**UI：倒數計時＋指令設定的模式**
- paint API 新增 `nc_px_paint_pending_mode()`、`nc_px_paint_pending_ms()`
  （0x3105 同 UI confirm 走同一條隊）。
- UI 每 250 ms 更新倒數；`mode_count` 顯示「demo_buf 3 s」，中間 label 顯示
  即將播放的模式；倒數中每秒 log 一次（驗證用）。
- 指令設定（0x3105）都會即時反映：UI 顯示同一個倒數、綠點跟播放中的 mode。

**板上實測**
```
A（UI confirm）：
  px_paint: UI 請求 mode=260（raw 4）delay=3000 ms
  ui_spec: UI 倒數 3 s（mode 4）→ 2 s → 1 s
B（指令 0x3105 id=3 delay=4000）：
  ui_spec: UI 倒數 4 s（mode 3）→ 3 → 2 → 1
  px_paint: 選中 mode：demo（id=3）
```

**未解**：OTA `esp_ota_end` 驗證失敗（今次用 USB esptool 直刷）。

### 7.703 2026-12-08（NCMODES 檢視器＋自我取得模式指令＋直接注入目錄）

**用家回報**：WebMaster 的 `ncbin` 對 `/cache/modes.ncst` 報
「magic 唔認得：'NCMODES'」。→ `ncbin.py` 加 `nccatalog`（header＋逐筆
id/name；CRC 檢查），不再報錯；測試 3 條（真機 38 B bytes、CRC 錯、注入檔）。

**用家要求**：用測試指令讓板子**自己**取得模式；以及直接注入 `modes.ncst`
也要顯示。

- 新 `0xF085 MODE_FETCH_SELF`：用同一個 dispatch 表自己發 `0x3101`、
  逐筆 `0x3107`，收 `0x3102`／`0x3108`，整份寫入目錄（source=remote）。
  **踩過的坑**：先 `set_remote_ids`（清名）再問 detail → 答案變空（自己清掉
  自己）；改成**先收齊細節、最後才整份換**。
- 新 `0xF086 MODE_CAT_RELOAD`：由 `/cache/modes.ncst` 重新載入（注入後用）。
- 目錄加 `gen`（每次寫入 +1）；UI tick 比較 gen → 注入後 1 秒內重畫模式卡。

**板上驗證**
```
0xF085 → {"ok":1,"n":2,"named":2,"src":2}
0x3101 → 0x103/0x104；0x3107 → demo / demo_buf；status modes={src:2,n:2}

注入 36 B NCMODES（INJ-A/INJ-B）→ 0xF086 → {"ok":1,"n":2,"src":2}
0x3101 → 0x105/0x106；0x3107 → INJ-A / INJ-B
UI log：模式目錄已更新（gen=2、2 筆）→ 重畫模式卡
（還原：0xF06F → src=1、demo/demo_buf）
```

**測試**：WebMaster 336 passed／1 skipped；host 全過。
**未解**：OTA `esp_ota_end` 仍驗證失敗（用 USB 直刷）。

### 7.704 2026-12-08（`modes.ncst` 消失的真因：FatFS rename 不覆蓋；OTA 也一併回復）

**用家回報**：`/cache/modes.ncst` 在檔案頁看不見（sha256 那個檔）。
**不是搬位**，是 `save_now()` 的原子替換在 FatFS 上失敗：

- FatFS 的 `f_rename()` **不會覆蓋已存在的目標**；失敗路徑先把主檔搬到 `.bak`，
  再 `rename(.tmp → 主檔)` 失敗 → `remove(.tmp)` → 主檔消失（只剩 `.bak`）。
- 另外 fallback 用到已 `free()` 的 `buf`（編譯期抓到）。
- 修法：rename 失敗 → `remove(主檔)` 再試一次 → 仍失敗就 **直接寫**（非原子、
  但保證有檔）；`free(buf)` 移到最後。
- 驗證：`modes.ncst` 38 B 存在；`0xF06F` 再存一次仍是 38 B；重開機
  `modes={src:1,n:2}`；`FILE_SCAN` 後 manifest 22 項 **包含 `/cache/modes.ncst`**。

**OTA「太大」？不是**
- 分區：ota_0／ota_1 各 **4 MB**，映像 1.6 MB → 遠未超出。
- 同一版 **1,599,664 B 經 OTA 成功**（`OTA_END 驗證通過`、`OTA_APPLY → ota_0`），
  重開機跑新映像、`fps 15`、`page control_panel`。
- 之前 `err_end_validate_fail` 應與 catalog 存檔失敗（半寫／rename 失敗）拖累
  flash 狀態有關；存檔修好後不再發生。

### 7.705 2026-12-08（NCSTORE 憑證層文件化＋CP-F 實測；last_good 跟 slot 移位、密碼遮蔽）

**用家要求**：「有一些東西例如 WiFi 密碼、ssid，一次過能儲存多個 ssid 這些好像仍未處理好」
＋「網頁工具要能夠直接讀取現在的情況」。

**這一輪嘅實際工作**（程式主體較早已喺 NCSTORE 線落地；今次補齊行為、修一個真 bug、寫文件）

1. **開機一定讀 DB**：`ph_storage()`（B02）加 `nc_cred_boot()`，**同
   `CONFIG_NETCORE_WIFI` 無關** → 冇編 WiFi 都讀得到、寫得入。
   `status cfg.t` 加 `store_us`。
2. **NC4 寫入介面**：`STATUS_SET`（0x1103）加 `{"wifi":{"cred":{add/del/good/clear/list}}}`，
   回 `STATUS_ACK`（0x1104）帶 `n`／`last`／`ssids`。修 `cJSON_IsTrue()` 唔認數字 1
   （`"clear":1` 靜靜當冇寫）→ 加 `j_truthy()`。
3. **修 `last_good` 指錯（真 bug）**：`last_good` 用 slot 存，但 add／remove 會令
   slot 前移。實測：`[Lab-B(0), Lab-A(1)] last=1` 刪走 slot 0 → `last` 指向空槽，
   `last_good` 變 `""`。修法：重排後用 **ssid** 重新定位（搵唔到才清 `NONE`）。
   host test 新增 §5b 覆蓋「刪前面一組」「刪它本身」「重複 add 移去最後」。
4. **WebMaster 檢視器**：`ncbin.py` 補憑證人讀名（`cred[slot].ssid/pw`、`cred.last`）、
   **密碼一律遮蔽**（`value_text` 唔會有明文）；`NCSTORE` header 顯示 `generation`
   （唔再扮 `n_files`／`src_hash`，value_crc 顯示「呢個格式冇 src_hash 可對」）。
5. **Docs**：`state-storage-format` §13.2／§13.3＋magic 表補 `NCNAMES`＋路徑統一
   `/data/cache`；`wifi-credentials` §8 上板紀錄；`build_and_flash` §5.4 三個坑
   （WebMaster 佔埠／pyserial 開埠＝reset／WSL 要 `IDF_PATH`）。

**CP-F 上板實測**（fw +3280 B，`wifi compiled:0`）

| 動作 | 結果 |
|---|---|
| `add Lab-A-2G` / `add Lab-B-5G` | `n=1` → `n=2`；`/cache/store.ncst` 62 B → 86 B |
| `good Lab-A-2G` | 次序 `["Lab-B-5G","Lab-A-2G"]`、`last="Lab-A-2G"`、93 B |
| reboot | `cred:2`、`creds.ssids:["Lab-B-5G","Lab-A-2G"]`（由檔案載入）✅ |
| `del Lab-B-5G` / `del No-Such` | `n=1` / `ESP_ERR_NOT_FOUND` |
| `clear` | `n=0`、41 B（只剩 `cred.last=NONE`）、`generation 6` |
| 開機成本 | `cfg_us 32024`、`state_us 4188`（fast）、**`store_us 3150`** |
| Web 檢視器 | magic `NCSTORE`、`generation 4`、`cred[0..1].ssid`、pw「已遮蔽」 |

**測試**：host `ncStore_test`（8 節，含新增 §5b）＋全套 **39 個全綠**；
webmaster **326 passed, 2 skipped**；firmware 建置 +3280 B。

**未做**：把 WiFi 編入 CP-F（內部 RAM 唔夠：Wi-Fi 成本 ~147 KB，見
`s3-wifi-budget-2026-12-05.md`）、AP fallback、憑證加密。

### 7.706 2026-12-08（新一塊 CP-F 上板：更新到 HEAD＋模式傳遞／檢測＋兩份 cache 修復）

**新板**：用家換了**第二塊 Control-Panel-F**（冇旋鈕按鈕、有 SD）。實讀：
ESP32-S3 rev v0.2、16 MB flash、8 MB octal PSRAM、USJ、**MAC `58:e6:c5:6a:ea:b4`
（cid `0xEAB4`）**——同舊記錄 CP-F `68:EE:8F:41:98:30` 係兩塊唔同的板。

**環境（本機 Windows）**
- host 工具用 `C:\Python314\python.exe`（pyserial 3.5）；PATH 上的 `python3` 只剩
  Microsoft Store 捷徑（冇裝）→ 全部命令用 `python`。
- 建置照舊在 WSL（**IDF v6.1.1**、`/home/user/esp/esp-idf`）；WebMaster 8011
  （`web.ps1 -Serial COM11 -Port 8011 -NoOpen`）。
- **doctor 閘門修好**：`SPIRAM_MALLOC_ALWAYSINTERNAL`／`RESERVE_INTERNAL` 由
  project 層搬去 `ports/hardware/S3/ESP32-S3-Control-Panel-F/sdkconfig.defaults`
  （硬體事實；project 層只准外接裝置）→ `board.py check` 0 error。
- ModeTest 專案 `--fresh` 建置：image **1,601,024 B（0x186e00）**、0 warning。

**更新 firmware**
- 板上原本 `94dc3a26-dirty`（12-07 16:22）→ USB（USJ）直刷：
  `esptool --before usb-reset --after watchdog-reset write-flash 0x20000 …`，
  hash verified；`fw=effeb097-dirty`、`app=561f9849`。
- `fs_format` 重 seed（ModeTest 內建預置）後：四條 pixel 任務
  `level=4／started=1／loops=1`、display `panel=ST7789 320×240 rot=90 fail=0`。
- **NC4 OTA 經 WebMaster API 成功**（用家要求的路徑）：
  `POST /api/firmware?apply=1&expect_chip=esp32s3`、1,601,024 B、
  **30.6 s ≈ 52 KB/s（USJ）**、`OTA_END 驗證通過（目標 ota_1）` → `OTA_APPLY` →
  重開機正常（`rst=3`、`app=561f9849` 不變）。

**模式傳遞／檢測＋緩存（今次重點）**
1. **先重現乾淨板問題**：淨上傳 `/pixel/modes/demo.json` ＋ `0xF06F` →
   paint 掃到 `mode 3（demo）：1 項`，但 `0x3101` 仍 0 筆、`src=0`、`modes.ncst` 唔出現。
   真因：`nc_px_layer_load_all()` 要 `/pixel/effects` 至少一個 effect 才回 OK →
   `content_reload()` 提早 return，**未行 `modecat_feed_local()`**（note §8）。
   補齊四層（`/pixel/effects` 先用 `0x200C FILE_MKDIR`；上傳 effects／map／modes／registry）
   之後即正常：`0x3101` 3 筆 `0x0101/0x0102/0x0103`、`0x3107` 名
   `breathe／color／demo`、`cfg.modes={src:1,n:3}`、`/cache/modes.ncst` **45 B**（magic NCMODES）。
2. **傳遞**：`0x3105 type=1 id=2 delay=4000` → `UI 倒數 4→3→2 s（mode 2）` →
   `0x3103 id=2 run=1`；UI 經 `0x1401 HW_CTL` 虛擬輸入（enc_delta／VBTN1）操作：
   `CP confirm` → 2×`enc_delta +1` → `CP 套用 mode 259` → 3 s 後 `選中 mode：demo（id=3）`。
3. **修 bug ①（UI 選擇冇落盤）**：`nc_ui_spec.c` 寫 NCSTORE `last_mode` 之後
   **冇 `nc_db_flush()`** → `/cache/store.ncst` 根本唔存在（API 404），重開機即丟。
   補 flush（寫入／落盤失敗都大聲 log）。實測：`NCSTORE：寫入 1 筆、39 B、gen=1`、
   `/cache/store.ncst` 39 B、`cfg.db={n:1,gen:1,dirty:0}`。
4. **修 bug ②（播放中 mode 報 0）**：開機（registry／上次選擇）、`0xF06F` reload、
   registry auto_play 換場全部**冇寫 `s_cur_mode_id`** → 板在播但 `0x3103`／UI 綠點回 0
   （`plan-next-2026-12-03.md` §7.4 早已知）。
   新增 `content_note_mode()`：所有「套用成功」路徑都記錄；fallback 一律回 0。
   同時開機起播次序改為 **NCSTORE 上次選擇 → registry `list[0]` → mode 表第一個**；
   key `NC_MODE_DB_KEY_LAST`（`'MODE'`）搬入 `nc_mode_catalog.h` 兩邊共用。
5. **跨重開機＋跨 OTA 驗證**：
   - UI 套用 demo → reboot → `0x3103 id=3 run=1`（elapsed 5.0 s，證明是用 NCSTORE 上次選擇：
     registry `list[0]` 係 `breathe` id=1）；`cfg.modes n=3`、`cfg.db n=1`。
   - 之後經 **NC4 OTA 換 slot（ota_1）重開** → 仍然 `id=3 run=1`、`cfg.modes n=3`、
     `cfg.db n=1`：**目錄 cache＋上次選擇都跨 OTA／重開機保留**。
6. **WebMaster `flash.py`**：esptool `--after` 由寫死 `hard_reset` 改為
   `usb_reset`→`watchdog_reset`（USJ 硬 reset 會留 download mode，之前燒完 server 連唔返；
   erase-flash 維持 hard reset）。pytest 新增 4 條，全套 **339 passed, 2 skipped**。

**測試**：host `run_all.sh` 全綠（39 支）；firmware build 0 warning（+816 B）；
WebMaster pytest 339 passed／2 skipped。

**工具（tenv）一起修好**：新 firmware 對 FF 廣播 `STATUS_GET` 一律 DROP，
所以 `tools/tenv.py` 之前在這塊板 probe 唔到（board lane 全部 unknown）。改成
先用 `0x100D` 點名拿 cid、之後全部單播；`status tasks` 撞 `block_too_big` 就 fallback
去 `0x1005 SYS_TASK_QUERY`（0x1006 的 `loops` 是整數，要兩種格式都收）；
開 port 改用 `nc4_demux.open_serial()`（避免每 probe 一次就 reset 板）。
本機 `.testenv` 已 `tenv bind ESP32-S3-Control-Panel-F --cid EAB4 --project …ModeTest`，
brief 現在 board／pixel／ota 三條 lane 都 ✔（tests／effect-perf 仍 unknown：`status cmds`
同樣 block_too_big，未做窄查詢 fallback）。

**現時板上狀態（方便下次接手）**
- 跑 `ESP32-S3-Control-Panel-F-ModeTest`（display＋pixel mock＋content），
  `/pixel` 有測試四層（Matrix-Show 樣本＋`demo`），目錄 3 筆、上次選擇 demo（id 3）。
- `/data/ui/start` 寫住 `control_panel`（dev 檔案，開機直接入模式頁；刪掉就返 launcher）。
- 新板冇實體旋鈕：UI 操作靠 `0x1401 HW_CTL`（WebMaster 或 API 虛擬輸入）。

**未做／提醒**
- mode 檔存在但 effects 缺 → 目錄刻意唔更新（避免列出播唔到的 mode）；要試 UI 模式卡就上齊四層。
- 這塊板用 USJ，**唔好**用 `--after hard_reset` 燒（會停 ROM）；server 的路徑已修。
- WebMaster server 同 `tenv probe`／`esptool` 都係 single-owner：輪到工具用之前先停 server
  （或 `POST /api/port/release`）；probe 的錯誤訊息已加提示。

**上板最終狀態（11:36，git `6c39840` clean）**
- 由 clean tree 重建 → **fw `6c398403`、app `b356eaf5`**；image 1,601,024 B、
  sha256 `8e158c6d768c7ab5820f913b4e8f100a6c8c52013ed00fd2f1a20b98f97be495`。
- full flash（0x0 bootloader／0x8000 分割表／0xf000 `ota_data_initial`／0x20000 app，
  `--after watchdog-reset`）→ otadata 回到 **ota_0**（之前 OTA 測試係 ota_1）。
- `/data` 冇清：`0x3103` 仍 `id=3 run=1`（NCSTORE 上次選擇）、`cfg.modes n=3`、
  `/cache/store.ncst` 39 B；UI `page=control_panel`、`draws=30 fail=0 flush_fail=0`、
  `fps=15`、`pipe.drops=0`。
- `tenv stamp`：`env=Windows_.idf idf=v6.1.1 dev_idf=v6.1.1 board=ESP32-S3-Control-Panel-F
  cid=EAB4 fw=6c398403 app=b356eaf5 img=unknown git=6c39840`。
- WebMaster 已 restart 喺 `http://127.0.0.1:8011`（`web.ps1 -Serial COM11 -Port 8011`）。
- 板上 `6c398403` 係由 `6c39840` 建的；之後的 commit（`7c7df3b` 等）只改 `tools/`／docs，
  firmware 內容一樣 → `tenv brief` 若提「fw ≠ 工作區 rev」係預期，唔需要重建。

### 7.707 2026-12-08（旋鈕「步數」記錄：對齊舊專案 enc_pos；`display.input.pos`＋每步 log）

**用家問**：「有步數的記錄嗎」→ 去 `mp_Net-Core` 睇原始行為。

**原專案實際做法（`mp_Net-Core`）**
- `slave/tasks/control_panel.py:67`：`log_schema = ["enc_pos"]`；`TaskManager.finalize()`
  會把 slot 註冊入 `log_service`（fast log buffer，數值唔經 Python 物件）。
- 每次 detent：`pos = self._enc.value()`、`step = ±1`、`self._lw_ex(0, pos)`、
  即時 log `[CP] enc_delta={:+d} pos={}` → **累計位置喺 log 直接睇得到**。
- 另一路徑 `slave/tasks/hw_sample_task.py:26`：`log_schema=["hw_enc0","hw_pin_btn"]`；
  `hw_manager.sample_inputs()` 用 `_enc_last` 累加 `snap["enc"]`，並累加共享
  `_enc_delta`（消費式）。
- **語義注意**：本地 LVGL UI 走 `consume_input("enc")`，**完整累加 delta**
  （快速轉不掉格）；「每次最多 ±1」只出現在 ControlPanelTask 經 ESP-NOW 廣播
  給執行裝置那條路（舊機面板 → 另一塊板）。

**我們之前**：只有 `edges`（ISR ×4 邊緣數，含虛擬）、`presses/longs/virt/raw`；
`nc_enc_drv_take_delta()` 消費完就丟 → **冇累計步數、冇每步 log**。

**改動**
- `drv_enc` 加 `pos`（atomic）：`take_delta()` 每次實際交出的邏輯步數
  （invert／steps 已套；虛擬注入都計）累加；新 API `nc_enc_drv_steps()`。
- `status display.input` 加 `pos`（累計 detent 步數）。
- display loop：每次 `delta != 0` log `ENC delta=%+d pos=%d`
  （對齊舊 `[CP] enc_delta pos=`）。

**上板實測**（CP-F、fw `2418d53b-dirty`、app `b9e4c84d`、image 1,601,152 B）
- `input.pos=0` → 注入 `enc_delta +3` → `pos=3`、`virt=1`、log `ENC delta=+3 pos=3`；
  → 注入 `enc_delta -1` → `pos=2`、log `ENC delta=-1 pos=2`。
- `input.pos` 係**累計**（唔會清零）；reboot 歸 0。host `run_all.sh` 全綠
  （`enc_test` 仍只驗純函式；pos 用真機 status＋log 驗）。
- 語義同原專案本地 UI 一致（完整 delta）；冇採 ControlPanelTask 的 ±1 clamp
  （那條係舊的跨機廣播；我們單機 UI 直接消費，快速轉唔掉格）。

**未做／提醒**：新板冇實體旋鈕，`pos` 只會隨 `0x1401` 虛擬注入變；有實體板的
話 A/B 各 4 個 edge ＝ 1 detent（`steps` 預設 4，hardware.json 可覆寫）。

### 7.708 2026-12-08（效果步數 → 實際時間：計時卡／MODE_GET 都由步數推）

**用家定義**（2026-12-08）：「效果一直是以步數來定義，效果的步數 × 間隔的時間就等於
實際運行的時間，這也是計時那邊要處理的」——唔用 wall clock，計時要由步數換算。

**做法**
- paint 追蹤三個數：
  - `steps_played`：成功 commit 的**視覺幀**數（真正送出一步才 ++）；
  - `steps_total`：一個完整循環幾多步＝layout 內每條 aprog 的
    `speed × program.total / gcd(step,total)` 取最大；mode 有 `maxF` 就封頂
    （mp 語義：maxF＝每次播放最大幀數，效果自然結束更早跟效果）；
  - `frame_ms`＝`system.json:frame_interval_ms`（預設 20）。
- 新 API：`nc_px_paint_steps_played()/steps_total()/interval_ms()`（weak 給 display／UI 用）。
- `0x3103 MODE_GET`：`elapsed_ms = steps_played × frame_ms`、
  `total_ms = steps_total × frame_ms`（0＝未知／不限）；**唔再**用 wall clock。
- `status display.mode{steps,total,ms,elapsed_ms,total_ms}`（冇 pixel 的 build 全 0）。
- control_panel 底部「計時」卡（之前係靜態示範 `00:30`）：label＝剩餘 `MM:SS`（每圈重數）、
  chip＝待機／倒數中／計時中、bar＝圈內進度；每 250 ms 由步數更新、秒變才重畫；
  每秒 log `計時：MM:SS（步 N/總 × ms = 總 X ms、mode Y）`。
  頁面 JSON 加 id `timer_val/timer_chip/timer_bar`（內嵌 pack 重 build，baseline 更新）。

**上板實測**（CP-F、fw `b289f780-dirty`、app `7c3b90b3`、image 1,602,704 B）
- 樣本效果 breathe：`end_Time=256` → `steps_total=256`、`ms=20` → **總 5,120 ms**。
  `status display.mode={steps:1077,total:256,ms:20,elapsed_ms:21540,total_ms:5120}`。
- `0x3105 id=1 delay=0` → `0x3103` 回 `elapsed_ms=2540、total_ms=5120、running=1`；
  1 秒後 `elapsed_ms=3540` → **Δ1000 ms ＝ 50 步 × 20 ms**（步數時間同實際節拍一致）。
- UI：`計時：00:04（步 831/256 × 20 ms = 總 5120 ms、mode 259）` → `00:03` → `00:02`；
  `page=control_panel src=embed errors=0 draws=118`。
- host `run_all.sh` 全綠（`ui_design/baseline.json` 已按新頁面更新）；build +1,552 B、0 warning。

**注意**
- 剩餘秒數用 ceil（5,120 ms → 開頭顯示 `00:06` 再落 `00:05`…；唔會未到 0 就顯示 0）。
- `0x3107 MODE_DETAIL` 的 `total_ms` 仍 0：查詢非目前播放的 mode 冇 asset 表可算
  （mp 原版亦係 0）。
- 有 `.nce` 等非 PROGRAM 效果時 `program.total=0` → 該條唔計入步數；
  全部未知就靠 `maxF`，兩者都冇 → `total=0`（UI 顯示「計時中」往上數）。

### 7.709 2026-12-08（模式「報數」：目錄記 steps → `0x3107/0x3108` 回 total_ms；指令設的是步數定時間？）

**用家問**：「應該是與模式配合，因為模式…應該會記錄報數的。這是我為什麼讓你查看一下舊項目
的原因，還有指令協議設定模式。設定的是步數還是時間?」

**查舊項目＋協議後的答案**
- 舊項目：mode JSON 的 `maxF`＝每次播放最多幀數（0＝播到效果自然結束）；效果 program
  最後一段 `end_Time`＝波長（幀）。`pixel_task._cur_frames` 計已播幀；
  `slave/lib/sys/timer.py` 明文寫「效果長度（`end_Time`／`maxF`／`cycles`）係**幀數**不是時間」
  → **模式長度＝步數**。
- 指令協議（`slave/schema/pixel.json`）：`0x3105 MODE_SET` 只有
  `mode_type／mode_id／start_delay_ms／brightness` —— **冇長度欄位**；
  `start_delay_ms` 只係起播對齊（時間）。回報端 `0x3104` 有 `elapsed_ms／total_ms`、
  `0x3108` 有 `total_ms u32` → **協議只回報時間（ms），唔設定長度**。
- 結論：**內容用步數定義；協議回報時間 = 步數 × `frame_interval_ms`**。

**改動**
- `nc_px_mode_steps(mode)`（`nc_px_layer.c`）：每條 entry 找效果 asset，program 最後一段
  `end_Time`（波長幀）× `speed / gcd(step,total)` 取最大；`maxF` 封頂；0＝未知（.nce）。
- NCMODES **ver 2**：record 多 `steps u32`；v1 舊檔讀得（steps=0，開機掃描補）；paint
  `modecat_feed_local()` 逐 mode 填 steps（log `mode 0x0101 breathe steps=256`）。
- `0x3107/0x3108`：`total_ms = steps × frame_interval_ms`（mode 組件加 REQUIRES config）。
- `0xF085`：由 `0x3108` 的 total_ms 還原 steps（÷interval）；新增 `set_remote()` **一次過
  整份換**（之前 `set_remote_ids` 先存 41 B→2 s 後補名→57 B，中間會見到空目錄／0 步；
  現在單次 57 B）。
- paint `content_refresh_timing` 改用 `nc_px_mode_steps()`（同一真相）。
- WebMaster `ncbin.py`＋`86-ncbin.js`：NCMODES v1／v2、record `steps`、header `steps_sum`、
  檢視器加「步數」欄。

**上板實測**（CP-F、fw `5204eb45-dirty`、app `5323b7d0`、image 1,602,912 B）
- 開機後 `modes.ncst`：**ver=2、src=local、steps_sum=768**
  （breathe／color／demo 各 256 步）。
- `0x3107 0x0103` → `type=1,id=3,total_ms=5120,name="demo"`；`0x0101` → breathe 5120。
- `0xF085` → `{"ok":1,"n":3,"named":3,"src":2}`；**即刻**讀目錄仍然
  `ver=2 src=remote steps_sum=768`（名／步數保住）；log 只有一次
  `目錄已存：source=2、3 筆、57 B`（無 41 B 中間態）。
- `0x3105 id=2 delay=0` → `0x3103` `elapsed_ms=2540、total_ms=5120、running=1`。
- host `run_all.sh` 全綠；WebMaster pytest **341 passed／2 skipped**；build 0 warning。

**未做**：remote 來源但對方冇報步數（steps=0）的模式，`0x3107` 會回 `total_ms=0`（如實）；
`0xF085` 回覆係 raw JSON（`/api/cmd` 的 `json` 欄解析不到，hex 仍可讀）——測試域工具，未改。

### 7.710 2026-12-08（模式卡／計時卡同「真正播放中」的 mode 對齊）

**用家回報**：「時間不斷倒數，但和模式是斷開連接的好像，然後我無法設置模式」。

**查到真正原因（UI 兩處唔同步）**
- 模式卡：綠點會跟**真正播放中**的 mode（`nc_px_paint_current_mode()`），但**轉盤中央
  label 只跟 UI 游標**。外部設定（`0x3105`／`0xF06D`／開機 restore／auto_play 換場）
  之後，中央仲停喺舊選擇 → 望落去「模式卡」同「計時／實際播放」斷開。
  修：非編輯時中央 label 跟隨 active（log `CP 轉盤跟隨播放中 mode：…`）。
- 計時卡：chip 由固定「倒數中」改為顯示**播放中的 mode 名**（冇播 =「待機」），
  每秒 log 都帶 mode 名 → 一眼對得上。
- `0xF06D` 回覆的 `mode` 之前用 `s_content.mode_name`（送達時的**舊** mode 名），
  改成查 mode 表答目標名（0xF06E 唔會再答錯）。
- 順帶：轉盤跟隨時唔會喺 `s_cp_edit`（用戶揀緊）時搶游標。

**驗證**（CP-F、fw `f764e345-dirty`、app `4a0717af`）
- `0xF06D id=2` → `{"ok":1,"queued":2,"n":1,"mode":"color","white":0}`（之前會答舊名）。
- `0x3105 id=1` → log `選中 mode：breathe`、`CP 轉盤跟隨播放中 mode：breathe（idx 1→0）`、
  計時 `… mode 257 breathe`；`0x3103` 回 id=1、elapsed 3560／total 5120。
- UI：`errors=0 draws=166`；虛擬旋鈕 confirm/edit 路徑照常（`CP confirm：edit=0→1`→套用）。

**提醒**：`0x3105` 冇 ACK（mp 語義），`/api/cmd` 等唔到回覆會回 504，但模式已切；
要確認就發 `0x3103`。設定模式三條路：WebMaster 模式頁「套用到裝置」／`0x3105`／
UI 虛擬旋鈕（`0x1401`）；LVGL Studio 設計模擬器唔會控制真機。
### 7.711 2026-12-08（模式播放參數：play_loop／play_count／play_interval＋registry 次序 auto-play）

**用家**：「我記得內部是有參數能夠設定。循環還是會。進次序自動播放的」。

**舊項目語義**（`mp_Net-Core/slave/tasks/pixel_task.py`；單位全部係「幀／循環」，唔係時間）
- `play_loop`：總出現次數。-1＝每循環都播（預設）、0＝唔播、N＝最多 N 次。
- `play_count`：同一次出現連播幾次。-1＝無限、>=1（預設 1）。
- `play_interval`：每隔幾個循環播一次。0＝每循環。
- `maxF`：每次播放最大幀數；0＝唔限（用效果自然結束）。
- registry：`auto_play`＋`list`（次序）。一次出現播完（效果跑完一輪或 maxF 到）→
  `play_count` 未滿就重播，否則 `_find_next()` 按 list 下一個；掃完一圈 pass++；
  手動 set mode 會把 show_list 換成單一 mode（照樣循環）。
- 我們之前只 parse `play_loop`（而且預設 1，錯）＋`maxF`，換場條件係「maxF 或 500 幀」；
  `play_count/play_interval` 完全冇 parse，自然結束亦冇用效果波長 → 次序／循環都係假嘅。

**改動**
- `nc_px_mode_t` 加 `play_count`／`play_interval`，parse 對齊 mp 預設／夾值
  （`play_loop` 預設 **-1**、`play_count` 預設 1、`play_interval` 預設 0）。
- paint 新增播放佇列（`q_registry/q_single_id/q_pass/q_idx/q_repeat/q_appear[]`）：
  - 佇列＝registry `list` 次序（auto_play）或單一 mode（手動 UI／0x3105／0xF06D）；
  - `q_should()`：`play_loop=0` 跳、`(pass-1)%(play_interval+1)` 跳、出現次數滿跳；
  - 每次播放長度＝`steps_total`（效果波長 × speed/gcd，`maxF` 封頂）；到咗：
    `play_count` 未滿→`重播 mode`（bump plan gen，效果相位一同歸零）；否則 `q_scan()`
    揀下一個（掃完一圈 pass++）；
  - `content_prepare_next()` 用同一 `q_scan(false)` 預覽下一個，swap 預建唔會預錯；
  - 開機 auto_play→由 list 次序起播（上次選擇如果喺 list 就由嗰個 slot 開始）；
    冇 auto_play／手動→單一 mode 佇列；`0xF06F` reload 同樣重新初始化。
- UI：每次換場轉盤中央跟住變（§7.710），計時卡秒數由新 mode 的 `steps_total` 重新倒數。

**上板實測**（CP-F、registry `auto_play=true`、`list=["breathe","color","demo"]`）
- 次序：`0x3103` id 1→2→3→1…（每隻 256 步×20 ms＝5.12 s）；log
  `auto_play：breathe → color（pass 1、slot 1、loop=-1 count=1 int=0）`。
- `play_count=2`（color）：播完即 log `重播 mode：color（第 2 次、pass 1）`，
  `0x3103` elapsed 由 4180 重置到 300（同一 mode 再播一次先換）。
- `play_loop=1`（demo）：第一圈播完之後唔再出現——`0x3103` id 序列
  `3 3 3 1 1 2 2 2 1 1 2 2 2 1 1 …`（demo 只出現第一圈），
  log `auto_play：demo → breathe（pass 2、slot 0…）`。
- 轉盤跟隨每次換場都有 `CP 轉盤跟隨播放中 mode：…`；host `run_all.sh` 全綠。
- 測試後已還原 color／demo 參數（play_loop=-1、無 play_count），registry 保留三隻次序；
  板現時按 breathe→color→demo 自動循環。

### 7.712 2026-12-08（實測：設置模式跳返之前隻 mode＋倒數；單一佇列重播優化）

**用家**：「測試設置模式能不能幫我跳到過去嗰個模式，然後倒數時間」。

**實測**（CP-F、當時 auto-play 播到 id=3 demo、elapsed 3540）
- `0xF06D` payload `01`（mode 1 breathe，向後跳）→ 回 `{"ok":1,"queued":1,"mode":"breathe"}`；
  即刻跳：`0x3103` id=3 → **id=1**、elapsed 3540 → **840**（重新計）、total 5120。
- 倒數：`計時：00:06（步 3/256 × 20 ms = 總 5120 ms、mode 257 breathe）` → 00:04 → 00:03
  → 00:02 → 00:01 →（5.12 s 一圈）00:05（步 11）再落；`status display.mode`
  `{steps:235,total:256,ms:20,elapsed_ms:4700,total_ms:5120}`、`errors=0`。
- 手動設定＝**單一 mode 佇列**（mp `_apply_target` 語義），會一直循環該 mode；
  想返去 registry 次序自動播放：`0xF06F` reload／重開機。

**順手修**：同一隻 mode 再播（單一佇列／list 連續重複）之前會行 `content_apply_mode()`
full rebuild（5–40 ms，每圈 log 一次「選中 mode」），有機會掉幀。現在 `q_scan()` 揀到
同一個 mode 時只 `content_play_restart_current()`（bump plan gen 歸零效果相位），
實測 8 秒內只有一次「選中 mode：breathe」，之後每圈照樣 00:05→00:01 倒數。

### 7.713 2026-12-08（計時準確度實測；模式卡／計時卡同步——唔再「先計時、後轉畫面」）

**用家**：「計時時間是不是準確的？我看見它是先開始計時，然後才轉模式的畫面上。」

**時基（準確性）**
- `elapsed_ms = steps_played × frame_interval_ms`（20 ms）、`total_ms = steps_total × interval`；
  `steps` 是 paint 真正 commit 的視覺幀（整數，唔會累積漂移）。
- 實測 10 秒：`0x3103` elapsed 1780 → 1560（期間轉咗 2 個 5,120 ms 圈）→ 等效
  **10,020 ms vs wall 10,016 ms，誤差 +4 ms（0.04%）**。
- 限制：如果 fps 真係跌（環滿 drop），elapsed 會**落後** wall-clock；但「效果時間」由
  步數定義，這仍是正確的計時（唔會因界面刷新率講錯時間）。

**為何睇落「先計時、後轉畫面」（已修）**
- 主因：模式卡以前 **1 s** 才掃一次「播放中 mode」變更，計時卡 **250 ms** 更新 →
  換 mode 後計時已跳、模式卡最多遲 1 s 才轉。
- 修（`nc_ui_spec.c`）：模式卡檢查固定 **250 ms**；cur／目錄一變，**同一個 LVGL tick**
  先 `cp_draw_wheel()` 再即時 `cp_update_timer()`（同時更新 `s_cp_timer_last_ms`）。
- 固有延遲（細）：timer 用「已 commit 步數」，新 mode 第一幀要經 effect→render 環
  （1–2 格＝20–40 ms）才真正出燈；rebuild/swap 另外 5–40 ms（swap 幾乎 0 ms）。

**上板實測**（CP-F、fw `ada72e44-dirty`、app `9813cb28`）
- `0xF06D id=2`：`選中 mode：color` t=34416 → `CP 轉盤跟隨播放中 mode：color` t=34589、
  `計時：00:05（步 9/256…mode 258 color）` t=34593 —— **同一 tick（相差 4 ms）**；
  之前模式卡可遲最多 1,000 ms。
- `status display.pipe.fill=0/2`、`errors=0`、`display.mode={steps:62,total:256,elapsed_ms:1240}`。
- 提醒：倒數每到 5,120 ms 會重數（單一 mode 循環），量度長度時要加回圈數。

### 7.714 2026-12-08（手動選 mode 播完之後：循環／下一個／停止 可選）

**用家**：「倒數完後不斷循環……我需要選擇讓他跳去下一個模式或者直接停下來。」

**新增 `on_end` 政策**（2026-12-08）
- `loop`（預設，mp `_apply_target` 語義）＝無限循環同一隻。
- `next`＝按 registry `list` 次序跳去佢之後嗰隻，繼續 auto-play。
- `stop`＝停（**凍結最後一格、唔熄燈**；mode／步數保留、計時卡 chip「停止」、`0x3103 running=0`；再 set mode 恢復。要真熄燈用 `0x3106 action=1`）。
- 邊度設：
  1. WebMaster 模式頁下拉「倒數完：循環／下一個／停止」→ 送 `0xF087`；
  2. 指令 `0xF087` payload `[on_end:u8]`（0/1/2；空＝查詢）→ **`0xF088`**
     `{"ok":1,"on_end":"loop|next|stop","v":N}`（paint 指令表，測試域）；
  3. 持久：`registry.json` 加 `"on_end":"next"`／`"stop"`（`nc_px_show_parse()` 解析，
     absent＝loop），`0xF06F` reload 後生效。
- `status display.mode` 多咗 `"on_end":0|1|2`。

**上板實測**（CP-F、fw `dc07daa6-dirty`、app `00e6d069`；registry `["breathe","color","demo"]`）
- 查詢：`{"ok":1,"on_end":"loop","v":0}`。
- `on_end=next` → `0xF06D` color（id=2）：5.5 s 後 `0x3103` **id=3 demo**；log
  `on_end=next：由 color 之後接返 registry 次序（slot 1、pass 1）`。
- `on_end=stop` → `0xF06D` breathe（id=1）：6 s 後 `0x3103` **id=0、running=0**；
  log `播放結束（on_end=stop）→ 停`；`display.mode.on_end=2`（steps/total 清 0）。
- `on_end=loop` → `0xF06D` color：6.5 s 後仍然 **id=2**；log
  `重播 mode：color（第 1 次、pass 2）`。
- UI：控制面板模式卡跟隨、計時卡照常；`errors=0`。

**注意**：`0xF087` 係 runtime（RAM）設定；要跨重開機就寫入 `registry.json` 嘅 `on_end`。

### 7.715 2026-12-08（NCMODES ver 3：模式目錄記錄 maxF）

**用家**：「現在記錄當中是不是沒有記錄 maxF？」

**答**：係。ver 2 record 只有 `id/steps/name`——`steps` 係**已封頂之後**的結果，
`maxF` 本身只在 mode JSON 同 boot／apply 的 log（`mode 步數：total=…（maxF=…）`）出現；
目錄 viewer／`0x3107`／status 都冇 → 睇目錄分唔到「steps＝效果自然長度」定「被 maxF 封頂」。

**改動**
- NCMODES **ver 3**：record＝`id u16 | maxF u16 | steps u32 | name_len u8 | name`；
  paint `modecat_feed_local()` 由 `nc_px_mode_t` 填 `maxF`（`steps` 維持 `nc_px_mode_steps()`）。
- ver 1／2 舊檔仍然讀得（缺欄位當 0），開機掃描補返並重寫 ver 3；
  remote／self-fetch（`0x3101/0x3107`）協議冇 maxF → 記 0（如實）。
- WebMaster `ncbin.py`＋檢視器：支援 ver 1／2／3，records 多 `maxF`、表多「maxF」欄。
- 文件：mode-catalog §4 格式更新。

**上板實測**（CP-F、fw `58ef4fdf-dirty`、app `0502315a`）
- 開機（舊 ver 2 檔自動重寫）：`modes.ncst` **ver=3**、src=local、steps_sum=768；
  breathe／color／demo 都係 `maxF=0 steps=256`。
- `demo.json` 設 `maxF:100` ＋reload → 目錄 record：`0103 demo maxF=100 steps=100`；
  `0x3107 0x0103` → `total_ms=2000`（`d0 07 00 00`，=100×20 ms）＋name demo；
  `0x3105 demo` → `0x3103 total_ms=2000、running=1`。
- 還原 `maxF:0` ＋reload → record 回 `maxF=0 steps=256`（目錄跟 JSON 走）。
- ncbin 檢視器：ver 3 的「maxF」欄同「步數」欄同時顯示；remote／self-fetch 來源 maxF=0
  （協議冇呢個欄位，如實）。

### 7.716 2026-12-08（WebMaster「倒數完」下拉搵唔到 → 獨立一行＋index no-store）

**用家**：「『倒數完：循環／下一個／停止』沒有找到」。

**查**：控制項其實喺「模式」頁（`#modeOnEnd`）——但佢塞喺「模式選擇／播放／step 0／套用到裝置／
重新載入」同一行嘅最右，只有 tooltip 講明係咩；而且 `/` 之前冇 `Cache-Control`，舊頁面
cache 住就完全見唔到（用戶之前開過嘅 tab 唔 refresh 就冇新 control）。

**改**
- index.html：把下拉搬去**第二行**，前面加可見 label「**套用 mode 倒數完之後**」，
  選項文字改「循環同一隻（預設）／跳下一個 mode／停止（保持畫面）」（2026-12-08 再修正：stop 係保持畫面、唔熄燈），右邊加 hint
  （0xF087；跨重開機寫 registry.json `on_end`）。
- server.py：`GET /` 回 `Cache-Control: no-store`，refresh 一定拿新 index.html。
- 實測（瀏覽器）：label 喺 x=391/y=186、select 喺 x=517/y=176（1264×805 viewport）；
  用 UI 揀「跳下一個 mode」→ `display.mode.on_end=1`；API 查 `0xF087` 回
  `{"ok":1,"on_end":"next","v":1}`；再 restore `{"on_end":"loop","v":0}`。
- 位置提示圖：`.devtmp/onend-location.png`（模式頁第二行）。

### 7.717 2026-12-08（「停」＝真停、保持最後一格；pause／off 語義；播放狀態 report）

**用家**：「停只是真的停不用熄燈。還有這件事在顯示器的理解方式和實際燈效的放法是不一樣的。
然後就是設置——這個模式的指令應該是設置狀態要處理得到。」

**做咗**
- `on_end=stop` 唔再 fallback 熄燈：改為 **凍結最後一格**（`PLAY_STOPPED`）——保留
  `mode_id`／步數，每 20 ms 重交最後一格 canvas（`content_frame_freeze()`），燈保持靜止。
- `0x3106 MODE_STOP` 照 mp action：
  - **action 0＝暫停**（`PLAY_PAUSED`）：保持畫面、保留 mode 狀態；之後 `0x3105`／`0xF06D`／
    UI set mode 就恢復播放（由頭起）。
  - **action 1＝全關**：fallback 黑、`mode_id=0`、steps/total 清 0（canvas 同時清 0，凍結亦係黑）。
- 新狀態 API `nc_px_paint_play_state()`（0=PLAYING、1=PAUSED、2=STOPPED）＋
  `status display.mode.state`；`0x3103` 語義：pause／stop 之後 **mode_id、elapsed、total
  照報**（frozen 值），`running=0`；主機用 running 分「播緊／停咗」，再 set mode 恢復。
- UI 計時卡：chip 顯示「停止」／「暫停」（凍結圈尾剩 0，唔會又顯示滿圈）；模式卡照顯示該 mode
  （燈仍然係嗰個畫面，只係唔再動）。

**上板實測**（CP-F、fw `48ea8c39-dirty`、app `fd4aa224`）
- `on_end=stop`＋mode 2：播完 5.12 s 後 `0x3103` **id=2、el=5120、total=5120、running=0**；
  `display.mode.state=2`；`0xF06B` frame **非零 byte=192/256**（燈保持最後一格，唔係黑）。
- `0x3106 action=0`（pause）：`id=2、running=0、el=2020`；frame 非零 192/256（保持）；
  再 `0xF06D` set color → `id=2、running=1、el=1520`（恢復）。
- `0x3106 action=1`（off）：`0x3103 id=0、running=0、total=0`；frame **非零 byte=0**（黑）；
  `display.mode={steps:0,total:0,state:2}`。
- 再 set mode 恢復 → `id=2、running=1`。

**顯示器理解 vs 實際燈效**：TFT／status 係「狀態」（playing／paused／stopped、剩幾秒）；
LED 係「最後一格畫面」——pause／stop 之後狀態變 stopped 但燈仍顯示該格，兩層分開處理。

### 7.718 2026-12-08（計時卡真倒數：floor，會見到 00:00；status 加 remaining_ms）

**用家**：「時間要倒數，我的意思是現在的顯示方式是加而不是減。」

**原因**
- TFT 計時卡剩餘秒數用 **ceil**：5,120 ms 圈由 `00:06` 落到 `00:01`，下一圈又跳
  `00:06`——永遠見唔到 `00:00`，睇落似「加」。
- `status display.mode` 只有 `elapsed_ms`（一直加），冇 remaining。

**改**
- `nc_ui_spec.c`：計時卡剩餘秒改 **floor**（`(total-pos)×fms/1000`）→
  `00:05→00:04→…→00:00`（最後約 1 秒顯示 0）；暫停／停喺圈尾照顯示 0。
- `nc_lvgl_task.c`：`display.mode` 加 **`remaining_ms`**＝`(total-steps)×interval`
  （圈內遞減；steps 到頂 = 0，唔會 wrap 返滿圈）。
- 文件：status §7.718、AGENTS。

**上板實測**（CP-F、fw `82a0bc3b-dirty`、app `0273fb30`）
- `status display.mode.remaining_ms` 每 1 s：**4540 → 3500 → 2460 → 1420 → 380**
  （之後 5.12 s 圈重數）；`elapsed_ms` 同步加。
- TFT log：`計時：00:03 → 00:02 → 00:00`（之前冇 0），跟住 auto-play 換 mode 再
  `00:04`（新圈由滿開始）。
- 注意：loop 每圈（5.12 s）重數係預期；要停就 `on_end=stop`（00:00＋凍結最後一格）。

### 7.719 2026-12-08（on_end=stop：真的停住、保持畫面、唔熄燈——文案／文件對齊）

**用家**：「我剛才有一部分是指 on_end stop 停止的時候不用熄燈，直接真的停在那裏就可以了。」

- 行為本身 §7.717 已改好：`on_end=stop`＝**凍結最後一格**（`PLAY_STOPPED`）、唔行 fallback、
  唔熄燈；`0x3103` 保留 mode／elapsed／total、`running=0`；再 set mode 恢復。
- 今次修正**文案**（行為唔變）：
  - WebMaster 模式頁選項「停止（熄燈）」→ **「停止（保持畫面）」**；hint 加
    「真熄燈用 `0x3106 action=1`」。
  - commands.md `0xF087` 描述「停（熄燈）」→「停（凍結最後一格、唔熄燈）」。
  - status §7.714／§7.716 舊句對齊（唔再寫「熄燈」）。
- 持久設定照舊：`registry.json` 加 `"on_end": "stop"`（或 `"next"`／`"loop"`）→
  「重新載入 /pixel」（`0xF06F`）。remote protocol 冇呢個欄位，所以係本機內容設定。

### 7.720 2026-12-08（計時卡進度條改「減」：剩餘時間由滿縮到 0）

**用家**：「我不是這個意思，我是指顯示層面。有一條進度條，現在是增加長度，而不是減長度。」

- 之前 `timer_bar` 寬度＝**已播比例** `pos × 276 / total`（越播越長）。
- 改：寬度＝**剩餘比例** `(total − pos) × 276 / total`——開圈滿 276，倒數完縮到 0；
  未知長度（`total=0`）冇比例可減，保持滿。
- 每秒 log 加 `bar N/276` 方便核對（唔使肉眼睇 TFT）。
- 數字倒數同日已改 floor（`00:05 → … → 00:00`）；進度條同數字一致，一齊減。

**上板實測**（CP-F、fw `d8b5e64d-dirty`、app `ceba6c74`）
- breathe 圈：`計時：00:03（步 62/256、bar 209/276）` → `00:01（步 162、bar 101）`
  → `00:00（步 213、bar 46）`（繼續縮到 0）；auto-play 換 color 新圈 `bar 214`。
- `display.mode.remaining_ms` 同步減（3500 → …）。

### 7.721 2026-12-08（進度條右端固定：由左邊縮入、右端永遠貼住 track 尾）

**用家**：「你上一個步驟處理到它不會貼到最底，我希望它能夠貼到最底。」

- 原因：上一步只改寬度，而 LVGL `lv_obj_set_width()` 係**左對齊**——條由右邊縮入，
  右端離開 track 尾（x=286），睇落「唔貼」。
- 改：同時設 x＝`10 + (276 − w)`，**右端固定 x=286**；寬度照剩餘比例（276 → 0）。
  即係條由左邊縮入、右端一直貼住 track 尾。
- 每秒 log 加 bar 的 x（`bar W/276 x=X`）；`x + W` 永遠 286。
- 註：若「貼到最底」其實指**垂直貼卡片底邊**（y 由 34 → 37），話我知再移。

**上板實測**（CP-F、fw `f3e4b0c6-dirty`、app `f1ec0639`）
- `計時：00:04（步 10/256、bar 265/276 x=21）` → `00:03（步 60、bar 211 x=75）`
  → `00:01（步 160、bar 103 x=183）` → `00:00（步 210、bar 49 x=237）`
  —— **x + W = 286 恆定**（右端貼住 track 尾）。

### 7.722 2026-12-08（進度條回歸「由右減到左」＋圈尾 600 ms 保持在 0）

**用家**：「進度條消失；現在你的減是由左邊減到右邊，我希望原來的版本由右邊減到左邊；
我剛才説的是零的時候我應該是看不見的，現在他直接跳去了一百%。」

- 撤回上一個「右端固定」改動：`x` 固定 10、只改寬度 → LVGL 左對齊，條由**右邊縮入**、
  左端固定（原來的方向）。
- **圈尾 0 顯示唔到嘅 bug**：計時卡 cache 只比 `secs/state/ps`，圈尾 `00:00` 時
  secs 已經係 0，bar 由 7 → 0 嘅變化被 early-return 吞咗，所以一跳到新圈就見 100%。
  修：cache 加埋 `bar_w`（同 log 條件），bar 一變就更新。
- 新增**圈尾保持**：播完一圈先凍結最後一格 **600 ms**（`PLAY_END_HOLD_MS`），期間
  `00:00`＋bar 0；之後才重播／換場／停。600 ms 係因為 UI tick 250 ms，確保最少兩次
  刷新見到 0（唔會一閃而過）。

**上板實測**（CP-F、fw `56f24061-dirty`、app `bed1aea8`）
- loop 圈尾：`bar 39 → 12 → 0/276`（`00:00`，log `播放完一圈：保持 00:00／bar 0 600 ms`）
  → 600 ms 後新圈 `bar 266`（由滿開始）。
- `on_end=stop`：圈尾 0 之後停，`bar 0/276` 一直保持（唔會跳 100%）。

### 7.723 2026-12-08（UI 計時卡收尾：滿寬由設計稿讀；協議／目錄收尾：JSON 格式、0 = 未知）

**用家**：「看一看今天的更新，我們繼續處理餘下的東西應該就差不多了。」→ 揀咗
① UI 計時卡／進度條最後細節 ② 協議／目錄未做（§7.709 兩項）。

**① 進度條滿寬／左邊界由設計稿決定（唔再寫死 276／10）**
- `ui_design/pages/control_panel.json`：進度條軌道加 `id:"timer_track"`；`timer_bar`
  設計寬 165→276（預覽同真機「滿圈」一致）。
- `nc_ui_spec.c`：滿寬＝track 的 `w`、左邊界＝track 的 `x`；舊版面冇 `timer_track`
  就 fallback 276／10。一次性 log 講明來源：
  `計時卡：進度條滿寬 276 @x=10（由設計稿 timer_track）`
  → 之後改版面／打錯 id，log 一眼睇得出用咗預設值（唔會靜靜爆界）。
- **log 收斂**：之前每個 250 ms tick 都 log（bar 一直變，4 條/s）；改成
  **每秒一條 ＋「圈尾 bar 0」「新圈 bar 滿」兩次邊界一定記**——驗證一樣睇得到縮到 0。

**② 協議／目錄（§7.709 未做兩項）**
- `0xF085`／`0xF086` 回覆由 **raw JSON** 改做 **`str_u16` JSON**（同 `0xF088`／
  `0xF06E` 一致）：之前 WebMaster `/api/cmd` 的 `json` 欄解析唔到、只剩 hex。
- 新增 `nc_mode_catalog_fill_known()`：**0 一律當「未知」，唔好覆蓋已知值**。
  `0xF085` 整份換目錄之前，先用同一個 id 已知的 `steps`／`maxF`／名補返新清單的
  0／空字串（remote 協議冇 maxF、steps 要對方肯報 `0x3108`）。之前一次查詢失敗
  （timeout／對方唔知長度）就會把本機掃描的步數清成 0 → `0x3107` 之後只答
  `total_ms=0`，計時卡變「未知長度」。有報新值的欄位（例如新名）照用新值。
- 文件：commands.md `0xF085`／`0xF086`、[mode-catalog.md §9d](../03_notes/mode-catalog.md)。

**測試**
- 新 host `modecat_test`（26 項）：ver 3 落盤佈局＋CRC、round-trip、
  `set_remote` 整份覆寫（0 就係 0）、**`fill_known` 保留已知值**、`set_remote_ids`
  升序留空、ver 1／2 舊檔讀得並重寫 ver 3、壞 CRC（有／冇 `.bak`）、`clear`。
- `run_all.sh` **40→41 支**；`tools/testenv/policy.json` 的 `expected` 25→41（舊值
  一直令 tenv 響警告）；host shim 補 `ESP_ERR_INVALID_CRC`。

**上板實測**（CP-F cid `0x9830`、fw `137872b-dirty`、app `b6a50eb8`、idf v6.1.1、
image 1,607,488 B／sha256 `fba64205…`；NC4 OTA 24.7 s ＝ **63.6 KB/s**、END 驗證通過）
- 開機：`計時卡：進度條滿寬 276 @x=10（由設計稿 timer_track）`；
  `display.en=1`、`fail=0`、`flush_fail=0`、`ui.errors=0`、`pipe.drops=0`。
- 一圈：`bar 258 → 202 → 147 → 52 → 0/276`（`00:00`）→
  `播放完一圈：保持 00:00／bar 0 600 ms 先再處理` → 600 ms 後新圈 `bar 276/276`；
  `display.mode.remaining_ms` 同步減（4160→…）。
- `0xF085` → **`{"ok":1,"n":2,"named":2,"src":2}`**（`str_u16` 解得到，之前只剩 hex）；
  之後 `0x3107` 仍然 `total_ms=5120`（demo／demo_buf＝256 步 × 20 ms），
  `modecat: 目錄已存：source=2、2 筆、50 B`。
- host `run_all.sh` 41/41、build 0 warning（+352 B）。

**未做／提醒**
- 對方都唔知步數（remote steps=0）→ `total_ms=0` **仍然如實**（唔亂猜時間）；
  host test 有守門（`fill_known：真正未知（0）保持 0`）。
- 計時卡 log 在 USJ 有機會同其他 log 爭 TX（見到斷行屬正常），數字本身由 `status`
  同 `remaining_ms` 對得返。

### 7.724 2026-12-08（WebMaster：JSON 格式化改「最內層一行過」）

**用家**：「網頁工具的 JSON 格式化工具通常最裏面的一層我喜歡。一行過」＋例子
（`"name": "display","level": 4,"affinity": [0,1],"prio": 5` 全部擠一行）。

- **server（唯一真相）**：`webmaster/formatting.py` 唔再用 `json.dumps(indent=…)`，
  自己 `dump_json()`：
  - object 的成員可以擠成一行（**巢狀 object 一齊 inline**）而且 ≤ 上限 →
    `{`／`}` 各自一行、**成員擠同一行**；scalar array → 一行 `[0,1]`
  - 唔摺得就一員一行，成員嘅值再自己遞歸摺（由外到內都會摺）
  - **array-of-object 一定一項一行**（`"tasks": [`／`"list": [` 每項各自）
  - 一行超過 `INLINE_MAX = 140` 欄唔壓（唔好出超長行）；STATUS 的 `sys`
    13 個欄位約 **194 欄 → 一行過**（實測見下），超長（例如 8 條長註解的
    `_comment` array 約 450 欄）仍然多行
  - `sort_keys` 照支援（之前 `dump_json` 未傳入，測試即場捉到）
- **前端一致**：`00-core.js` 加 `fmtJson()`（同一套規則，兩邊輸出逐字元相同），
  7 處顯示位改用它：原始 STATUS、指令結果（console×2）、OTA 結果、LVGL JSON
  （載入＋格式化掣）、registry、測試結果；`index.html` 全部 `?v=` bump。
- 測試：`tests/test_format.py` 14 条（新增用家例子、巢狀遞歸、長行唔壓、sort_keys）。

**驗證**
- `pytest`：**346 passed, 1 skipped**（`test_format.py` 13 passed）。
- `POST /api/format`（板上 `/config/tasks.json` 同一份內容）→ 4 個 task 每個一行：
  `"name": "display","level": 4,"affinity": [0,1],"prio": 5` …
- **IDE 實測**（WebMaster `http://127.0.0.1:8011`、開 `/config/tasks.json` 按「格式化」）：
  toast「已格式化 JSON（401 B → 482 B）」，編輯器逐個 task 一行；截圖
  `.devtmp/webmaster-jsonfmt-2026-12-08.png`（**冇儲存**，只改編輯器 buffer）。
- **原始 STATUS／指令 console**：`0x1101` 回 `sys` → 13 個欄位壓成一行（194 字）、
  外層 `{`／`"sys": {`／`}` 仍各自一行；截圖 `.devtmp/webmaster-statusfmt-2026-12-08.png`。
- 兩邊（Python `dump_json` / JS `fmtJson`）同一份 13 欄案例輸出逐字元相同。

**第二輪（用家：「好像還差一點點」）**——原本只摺「最內層」，`hardware.json` 的
SPI list item 因為有 `GPIO` 巢狀 object 就唔摺，仍然一員一行。改做**摺得落就摺**：
- object 成員全部 inline 得（巢狀 object 一齊擠）且 ≤ 240 欄 → 成員同一行；
  唔得就一員一行、每個值再遞歸摺。**array-of-object 仍然一定一項一行**
  （所以 `"tasks": [` 同 `"list": [` 每項各自多行，唔會整條 array 擠埋）。
- 實測（板上 `/config/hardware.json`，IDE 按「格式化」）：**4,426 B → 3,564 B**，
  SPI 兩個 item 各一行、`GPIO` 直接 `{"sck": 21,"miso": -1,"data": [14]}`；
  I2C／UART／I2S 的 `GPIO`／`config` 同樣 inline。截圖
  `.devtmp/webmaster-hardwarefmt2-2026-12-08.png`。
- 測試 16 條（新增 SPI array-of-object 形狀、array-of-object 唔摺斷言、
  `"sys": {…}` 折成一行）；pytest **349 passed / 1 skipped**。
- 註：`"SPI": {` 自己仍然分行——因為 `"list"` 係 array-of-object（唔摺），
  符合用家兩個例子的形狀。

**第三輪（用家：「表現有點不穩定……ETH 就完全過分極端了」）**——上限 240 太鬆，
`ETH`（148 字）整段連 `GPIO` 併成一行，同 SPI 的層次感唔一致。
- 量度：`ETH` 全摺 **148 字**、`TFT` 187、SPI list item **102／87**、UART 105、
  I2S 128、I2C 46。→ 上限收到 **140**：record（array item）照摺，
  section（ETH／TFT）唔摺，一員一行＋個別巢狀 block 自己摺。
- 結果（板上 `/config/hardware.json`，**4,426 B → 3,635 B**）：
  `ETH` 四個 scalar 各一行、`GPIO` 自己一個 block（7 個 GPIO 一行）；
  `SPI`／`I2C`／`UART`／`I2S` list item 照舊一行。截圖
  `.devtmp/webmaster-eth-spi-2026-12-08.png`。
- 副作用（如實講）：STATUS 的 `sys`（194 字）同 `TFT`（187）都唔再摺，變一員一行。
- 測試 18 條；pytest **351 passed / 1 skipped**。

### 7.725 2026-12-08（JSON 排版：命名＋可調參數；格式化同檔案大小的關係）

**用家問**：① 格式化之後會縮細嗎？② 這個行為叫什麼？③ 有冇參數可以調（例如深度）？

**① 大小**：格式化只係加／減空白，唔係壓縮——結果取決於原檔。
- 手寫「一員一行」的檔 → 會縮：板上 `/config/hardware.json` **4,426 → 3,635 B**
  （−791 B／−17.9%）。
- 原本 minify（單行）的檔 → 會變大：板上 `/config/tasks.json` **401 → 482 B**
  （+81 B／+20.2%）。
- 最細的一定係 minify（`json.dumps(separators=(",",":"))`）；格式化係為「睇」唔係為「細」。

**② 名**：呢種排版叫 **fit-to-width pretty printing**——即 Wadler–Leijen pretty printer
的 `group`／`fits` 規則：一組東西塞得落就用「flat」一行、塞唔落就「break」多行；
俗稱 **compact-if-fits**。我們再加一條「**array-of-object 永不放行**」（一項一行），
業界叫 **record per line**／layered JSON。Prettier 對「陣列唔拆行」叫 array collapse，
而佢的 `fill` builder 就係「塞得幾多塞幾多」的近親（我們冇用 fill，係 hard break）。

**③ 參數（今次實作）**
| 參數 | 預設 | 作用 |
|---|---:|---|
| `format.inline_max` | 140 | 一行最多幾多字；**0 = 完全唔摺** |
| `format.min_depth` | 0 | 幾深先開始摺（0 = 由根；`2` = 只摺第 2 層或以下） |
| `format.sort_keys` | false | 輸出時按 key 排序 |

- 位置：`web_tools/settings.json` 的 `format` 段（每次 request 重讀，**改完唔使重啟**）；
  `POST /api/format` 亦可單次覆寫（`inline_max`／`min_depth`／`sort_keys`／`indent`），
  範圍檢查：inline_max 0–2000、min_depth 0–64、indent 1–8（超範圍回 400）。
- 前端 `fmtJson(v, {inlineMax, minDepth, sortKeys, indent})` 同一組參數。

**驗證**
- `min_depth=2`：`{"s":{"a":1,"b":2}}` → `"s"` 唔摺（depth 1）、但 `list` 第 2 層的
  record 照摺——用「深度」控制而唔係長度。
- `inline_max=0`：全部一員一行（回復舊式）。
- API 實測（`/api/format`）：`{"SPI":…,"PIN":…}` 預設 `"PIN": {"enable": 0,"list": []}`；
  `min_depth=2` 變 `"enable": 0,`／`"list": []` 兩行。
- pytest **354 passed / 1 skipped**（test_format 21 條：min_depth、inline_max=0、
  API 參數驗證）。

### 7.726 2026-12-08（IDE tab 兩粒橙點合併成「一粒：形狀＝改咗未」）

**用家**：「工具那裏我看見了一個橙色的點，他和修改點很接近，所以功能上有點重疊了。」

- 原因：`ide-tab` 同時有兩粒點——`.tab-dot`（檔案類型，JSON 用 `#f0a53c`）＋
  `.dot`（未儲存，`--amber` **都係 `#f0a53c`**）。dirty 的 JSON tab 就有兩粒同色點
  並排；另外工具列已有「未儲存」chip，所以第三個指示器亦是重複。
- 改法：**每個 tab 只留一粒點**，`--ext` 記類型色，`dirty` class 只改形狀：
  - 乾淨：實心方點（2px 圓角）、類型色
  - 未儲存：同一粒變**空心圈**（1.5px 邊框、50% 圓角）、仍然係類型色
  - `title` 加「（未儲存）」；工具列的「未儲存」chip 保留（只講 active tab）
- 檔案：`static/index.html`（CSS＋`80-ide.js?v=` bump）、`static/js/80-ide.js`
  （唔再 append `.dot`，改加 `dirty` class）。

**實測**（WebMaster 8011、CP-F `0x9830`，開 `hardware.json`＋`tasks.json` 並改動後者）
- 乾淨 tab：`dots=1`、`bg=rgb(240,165,60)`、`radius=2px`（實心方點）
- 未儲存 tab：`dots=1`、`bg=rgba(0,0,0,0)`、`border=1.5px rgb(240,165,60)`、
  `radius=50%`（空心圈）
- 截圖 `.devtmp/webmaster-tabdot-2026-12-08.png`。

### 7.727 2026-12-08（P1 任務邊界：模式生命週期搬去效果層；paint 只剩畫）

**用家定案**（[task-boundaries.md](../03_notes/task-boundaries.md)）：
- 效果管理屬**效果層**（`pixel_effect_task`），唔應該住喺 `pixel_paint_task`（佢嘅定義
  係配對＋抖動）。
- display 應該「一個任務不斷把緩衝提交出去」；render 管大部分硬件（LCD 走專用通道）。
- 顯示更新方式：**一頁一頁**（提交的緩衝＝一整頁）。

**P1 做咗（今次 commit）**
- 新 `firmware/components/tasks/pixel_effect_task/{include/nc_px_content.h, nc_px_content.c}`：
  模式表、registry／單一 mode 佇列（play_loop／play_count／play_interval）、`on_end`、
  步數與計時、圈尾 600 ms 保持、目錄 feed（`nc_mode_catalog_set_local`）、
  `nc_content_request_mode/stop`、狀態查詢——**全部 state 喺效果層**。
- 效果層 loop 每圈 `nc_content_tick()`；`pixel_paint_task` 每圈只做
  `take_apply → 建 layout → 畫一格／凍結 → step_done`，另加 3 個 callback
  （`nc_px_paint_apply_mode/restart_plan/fallback`，見 `nc_px_paint_hook.h`）。
- paint 舊 API（`nc_px_paint_*`）保留做**相容層**，全部轉問 content；指令 handler
  仍然喺 paint（暫），但只係轉發（`nc_content_request_mode/stop/on_end/reload`）。
- 舊 paint 碼淨減 **670 行**（3,177 → ~2,500），冇再持有模式狀態。

**上板實測**（CP-F `0x9830`、fw `4db44ed-dirty`、app `68986594`）
- 開機起播 → 每圈 log 由 `px_content` 出：`播放完一圈：保持 00:00／bar 0 600 ms` →
  `重播 mode：demo_buf（pass N）`（5.12 s 圈＋0.6 s 保持，同重構前一致）。
- `0x3103`：`id/elapsed/total/running` 由 content 答（pause 後 elapsed 凍結 1120、
  running=0；off 後 id=0／total=0）。
- `0x3105 id=3 delay=3000`：1.2 s 時仍然 id=4；3.7 s 時 id=3、elapsed 880（倒數正確）。
- `0x3106 action=0` 暫停（畫面保持）；`action=1` 熄燈；再 `0x3105` 恢復。
- `0xF087 on_end=next`（registry 改回 `["demo","demo_buf"]`＋`0xF06F` reload）：
  demo(3) 一圈後 → demo_buf(4)；`on_end=stop`：id=4、elapsed 5120、running=0（凍結）。
- `0x1005`：render／pixel_encode_task／display／pixel_paint_task／pixel_effect_task
  全部 `level=4、started=1`；`display.fail=0、ui.errors=0、draws` 上升。
- `status sys`：`h_int 36,343`、`h_ps 8,193,384`（同重構前排同一水平）。

**測試**：host `run_all.sh` 全綠（C 側冇改介面）；build 0 warning。

**未做（下一步）**
- P1b：指令 handler 由 paint 搬去 effect 的 action table（目前只係轉發）。
- P2：display 改全頁緩衝（2×153,600 B PSRAM、LVGL FULL、一頁一 submit）＋
  `display_out` 搬去 render（LCD 專用通道）。

### 7.728 2026-12-08（P2a：display 改「一頁一頁」——LVGL FULL＋2×整頁 PSRAM＋等回執）

**用家定案**（§4.1 task-boundaries）：唔要逐小塊更新，**一頁一頁**；提交的緩衝
＝一整頁（320×240×2 = 153,600 B）；「有緩衝才更新」。

**改動**
- `display_task`：LVGL 改 `LV_DISPLAY_RENDER_MODE_FULL`，兩個 draw buffer 放
  **PSRAM**（2 × 153,600 B）；`flush_cb` 交整頁 → `xTaskNotifyGive` 輸出 loop →
  等 `s_page_done` 回執（200 ms timeout）先 `flush_ready`（天然背壓）。
- 輸出 loop：整頁跑 stage 鏈（fmt／brightness／overlay）→ `nc_renderer_submit()`；
  完成 `xSemaphoreGive(s_page_done)`。**tile 環（nc_disp_q）退役**，`pipe` 欄位改報
  頁 mailbox 計數（slots=2、payload=153,600）。
- `drv_spi`：`tx_raw()` 見到 buffer 喺外部 RAM 就加 `SPI_TRANS_DMA_USE_PSRAM`。
  **呢個係關鍵**：唔加嘅話 IDF 會逐筆配 internal DMA bounce buffer（32 KB），
  整頁 153,600 B 分 5 chunk → 開機即 `ESP_ERR_NO_MEM`、`draws=0`。
  （S3 `SOC_PSRAM_DMA_CAPABLE=1`，PSRAM→GPSPI DMA 有速度限制但正確。）
- 診斷：submit／stage 第一次失敗會 log err code＋w/h/stride/fmt（之後靜默計數）。

**上板實測**（CP-F `0x9830`、fw `aee1929-dirty`、app `808151c2`）
- 開機：`顯示就緒：… LVGL FULL 整頁 2×153600 B（PSRAM）、stage 3：fmt,brightness,overlay`
- `status display`：`draws 33→155（互動時）`、`fail=0`、`flush_fail=0`、
  `pipe{en:1,slots:2,lines:240,payload:153600,puts:33,cons:33,drops:0}`
- 每頁成本：**stage 18.6–19.1 ms ＋ SPI 傳輸 16.7 ms ≈ 35 ms（上限 ~28 fps）**；
  idle 時 LVGL 唔重畫 → `fps 3`（正常）。
- UI 互動（`0x1401` enc_delta ＋ VBTN1 confirm）：`page=control_panel`、`draws` 上升、
  `ui.errors=0`、`pipe.drops=0`。
- 記憶體：`h_int 88,979`（internal draw buffer 2×20 KB 釋放）；`h_ps 7,883,128`
  （−307 KB 頁緩衝）。
- build：1,605,056 B、0 warning。

**未做**：P2b——把 `display_out` loop（同 renderer 提交）搬去 `render` 任務
（LCD 專用通道）；目前 loop 仍然喺 display，只係「一頁一頁」已落地。

### 7.729 2026-12-08（P2b：LCD 輸出 loop 搬去 render——硬件歸 render，display 只生產頁）

**用家定案**：render 專門處理所有硬件，LCD 走專用通道；display「一個任務不斷把
緩衝提交出去」唔應該自己做硬件。

**改動**
- `display_task`：抇走 `display_out` loop（`s_loops` 由 2 → **1**：只淨 LVGL 生產）。
  輸出步改成 API（`include/nc_display_out.h`）：
  `nc_display_out_bind()`（記 notify／回執目標）＋
  `nc_display_out_step(wait_ms)`（等一頁 → stage 鏈 → `nc_renderer_submit` → 回執）。
- `render_task`：新增 loop **`lcd_out`**（同 `push` 同一個任務；`s_loops` 1 → **2**），
  開頭 `nc_display_out_bind()`、每圈 `nc_display_out_step(5)`。
- CMake：render 只在 `NC_DISPLAY=ON` 才 include／link `display_task`
  （`target_include_directories` ＋ `idf::display_task`；`REQUIRES ${var}` 喺
  component discovery 階段攞唔到 display_task／`target_link_libraries(… display_task)`
  會變成 `-ldisplay_task`，兩者都試過失敗）。純 LED 的 build 零依賴。

**上板實測**（CP-F `0x9830`、fw `c8f07bc-dirty`、app `14760706`）
- `0x1005`：`render` **loops=2**（push＋lcd_out）、`display` **loops=1**；兩者 level=4／started=1。
- `status display`：`draws 39`、`puts=cons=39`、`fail=0`、`flush_fail=0`、`drops=0`、
  `stage_us 18,713`、`out_us 16,412`（同 P2a 一致）。
- UI 互動（`0x1401` enc_delta＋VBTN1）：`draws 121`、`ui.errors=0`、`pipe.drops=0`。
- 記憶體：`h_int 89,159`、`h_ps 7,883,644`（同 P2a 同級）。
- **回歸**：冇 display 的 `ESP32-S3-Matrix-LED-Textkit` 建置成功（839.8 KB）；
  host `run_all.sh` 全綠。

**未做（可選）**：renderer 的 boot／brightness 仍然喺 display component（今次只搬
「每頁提交」）。要連 init 都歸 render 係下一步（會掂 panel descriptor 同 TFT 熱載入）。

### 7.730 2026-12-08（P1b：模式指令搬到效果層 action table——paint 唔再識 0x3105 系列）

**為什麼**：P1 之後模式狀態已經喺 effect，但六條指令 handler 仍然住喺 paint
（只係轉發），邊界唔乾淨。用家定案：效果管理屬效果層。

**改動**
- 新 `pixel_effect_task/nc_px_content_action.c`：`0x3103/0x3104`、`0x3105`、`0x3106`、
  `0xF06D/0xF06E`、`0xF06F/0xF070`、`0xF087/0xF088` 六組 handler＋action table
  `"content"`＋廣播規則（MODE_SET／MODE_STOP＝EXEC_SILENT）。
- paint 刪走六個 handler、action table 入面對應六條、同 `s_px_bcast_rules`；
  `nc_px_paint_white()` 只留作相容（0xF06D 回覆改用 content 自己記的 white，
  effect 唔再 include paint header）。
- effect CMake：`REQUIRES … nc4`；`nc_px_content_action.c` 加入 SRCS。

**上板實測**（CP-F `0x9830`、fw `c8f07bc-dirty`、app 新）
- `0x3103` 起點 `{id:3, elapsed:4380, running:1}`。
- `0xF06D id=3` → `{"ok":1,"queued":3,"n":1,"mode":"demo","white":0}`；`0x3103` 即轉 id=3。
- `0x3105 id=4` → 切到 id=4（無 ACK，如 mp 語義）；`0x3106 action=0` → `running=0`、
  elapsed 凍結；`action=1` → `id=0`。
- `0xF087` → `{"ok":1,"on_end":"stop","v":2}`；`0xF06F` → `{"ok":1,"queued":"reload"}`；
  reload 後回 registry `list[0]`（demo）。
- `status display`：`draws 150→161`（互動）、`fail=0`、`flush_fail=0`、`ui.errors=0`、
  `pipe.drops=0`。
- 回歸：host `run_all.sh` 全綠；無 display 的 Matrix LED-Textkit build **+80 B** 照過。

**現時邊界**：paint 完全不識模式指令；模式狀態＋指令＋佇列＋計時全部喺
`pixel_effect_task`（`nc_px_content*`）。剩：renderer boot／brightness 仍喺 display。

### 7.731 2026-12-08（P2c：面板通道 boot 歸 render——P1/P2 邊界收尾）

**為什麼**：P2b 之後 LCD 的「每頁提交」已經喺 render，但面板／匯流排／renderer 的
**開機（init）**仍然由 display 做 → 硬件 init 同提交分兩個任務，邊界未收乾淨。
用家定案：大部份硬件歸 render。

**改動**
- `display_task`：把 `display_start()` 開頭那段（panel cfg → bus install →
  `nc_renderer_install` → 亮度 NVS → `nc_renderer_init`）抽成
  **`nc_display_panel_boot()`**（冪等，`s_panel_booted` 保護）＋
  `nc_display_panel_teardown()`；宣告放 `include/nc_display_out.h`。
- render 的 `lcd_out` loop 開頭叫 `nc_display_panel_boot()`（失敗只 log，display
  自己會再試）；display_start 亦叫同一個冪等入口，所以**邊個先跑都只 init 一次**。
- teardown 由 display_stop 叫（LVGL 失敗路徑亦改用 teardown）。

**撞到並修好**：boot log 寫 `"…（%s）——由 %s 任務發起"` 但只傳一個參數 →
`%s` 讀垃圾指標 → **開機 rst=4 panic、display.en=0**。修成單一 `%s` 後正常
（呢個係典型 varargs 地雷，之後 log 一律數清參數）。

**上板實測**（CP-F `0x9830`、fw `08fa3f5-dirty`、app `faf559bd`）
- `status sys`：`rst=3`（software reset，冇 panic）、`up_s` 正常。
- `status display`：`en=1`、`panel ST7789`、`bright=71`（NVS 持久值喺 boot 內套用）、
  `pwm=1`、`draws 77`、`fail=0`、`flush_fail=0`、`puts=cons`、`drops=0`、
  `ui.errors=0`。
- `0x1005`：`render loops=2`（push＋lcd_out）、`display loops=1`、兩者 level=4。
- build 0 warning；host `run_all.sh` 全綠；LED-only Matrix build 照過（NC_HAS_LCD 隔開）。

**邊界收尾狀態**：P1a／P1b／P2a／P2b／P2c 全部落地——模式生命週期＋指令喺效果層；
paint 只配對＋抖動；render 擁有 pixel push＋LCD 通道（boot＋每頁提交）；display 只
生產整頁緩衝（LVGL FULL＋等回執）。

### 7.732 2026-12-09（LVGL 顯示效能矩陣測試；報告 docs/03_notes/lvgl-perf-20261209.md）

**目的**：為 FULL（整頁）vs PARTIAL（dirty 區）兩方案做全面量測，並測
scratch 大小／雙 draw unit／D-cache 的影響，供取捨。

**方法**：同一塊 CP-F、同一 UI、每 30 ms 注入 `0x1401 enc_delta=+2` 滾動 3 秒；
`tools/bench/lvgl_bench.py` 直連序列埠量 `pipe.cons`／`stage_us`／`out_us`／`lv_us`；
`tools/bench/lvgl_matrix.sh` 自動改 `nc_lvgl_tune.h`／sdkconfig → build → OTA → 量測。

**結果（滾動頁率）**：
- PARTIAL scratch24＋2 units：**23.1 頁/s**（stage 6.88、SPI 6.84）
- PARTIAL scratch60／240：23.0／22.4（**加大冇幫助**）
- FULL 整頁＋2 units／1 unit：**12.4／11.2**（雙核 +11%）
- PARTIAL＋1 unit：23.3（雙核對 PARTIAL 冇影響）
- PARTIAL＋D-cache 64KB：22.2（慢 4%，internal 水位風險）
- 靜止全部 ≈4.1 頁/s

**結論**：量產維持 PARTIAL、scratch 24、2 draw units、cache 32KB＋64B line；
下一步優先減 stage（skip overlay／LUT、fmt）同雙 job ring 重疊。

**未決**：benchmark 映像 `h_int` 只有 8.5 KB（早前 ~40 KB），已還原 32KB cache
並 clean rebuild 仍一樣；疑 cache size 喺 bootloader（OTA 改唔到），待完整 flash 確認。

### 7.733 2026-12-09（LVGL 量產設定定案：1 draw unit；順手記 OTA 低記憶體事故）

**定案**：PARTIAL＋scratch 24＋**1 draw unit**＋cache 32KB＋64B line。
實測 22.7 頁/s（同 2 units 的 23.1 一樣，噪音內）、stage 6.5 ms、SPI 6.9 ms、
`h_int 47.5 KB`、`h_dma 39.7 KB`、drops/fail 0。雙 draw unit 只對 FULL 有 +11%，
但 FULL 唔係方向；關掉佢可以省 internal、避免記憶體壓力。

**事故記錄**：benchmark 期間（2 units build）internal 只剩 8.5 KB，OTA 會
`err_end_validate_fail`（`esp_ota_end` 唔夠 RAM 驗證）。處理方法：暫時喺
`/config/tasks.json` 將 `lvgl_task` level 設 −1 → reboot（UI 唔起、h_int 144 KB）
→ OTA 成功 → 還原 level 4 → reboot。已驗證 app `2a55aacc` 正常、`en=1`、draws 上升。

**另**：移除 `nc_ui_tick` 內兩個 `lv_refr_now()` 後，`lv_last_max` 由 17–48 ms 降到
0.1–0.5 ms（尖峰消失），但頁率冇變（22.5 vs 23.1，噪音內）——尖峰唔係樽頸。

### 7.734 2026-12-09（LVGL 任務改名／歸位＋純局部提交＋硬件擁有權收尾）

**改名／歸位**
- 任務＋component＋目錄＋源檔：`display`／`display_task`／`nc_display_task.c`
  → **`lvgl_task`**（`components/tasks/lvgl_task/`）；`render` 任務名 → **`render_task`**。
- `display_renderer`（panel init／rotation／亮度／rect submit）＝軟件 →
  **`components/sw/display_renderer`**；驅動層維持純硬件（`drv_spi`／`drv_i80`）。
- `display_pipeline` 的 queue／pipeline（零外部使用者）刪除；`nc_disp_stage.c`
  併入 `lvgl_task`；`components/display` 目錄消失。

**硬件擁有權**
- 只有 `render_task` 掂硬件：`px_start()` boot 面板；`lcd_out` 提交；
  `px_stop()` teardown；亮度由 `lvgl_task` 排 pending、render 上下文套用。
- `lvgl_task` 只做唯讀查詢＋排請求。

**提交模型（純局部）**
- LVGL PARTIAL 繪 dirty 區 → 持久 frame → pack dirty 矩形 → 只 stage 矩形 →
  `nc_disp_job_t{px,x,y,w,h,bytes,fmt,seq,ready}` → `render_task` 只送該矩形。
- SPI 每次只送 dirty rect（量測 ~61 KB／頁），亮度／OSD／切頁才 force-full。

**一併修正**
- `nc_ui_tick` 內 `lv_refr_now()` 移除（尖峰 17–48 ms → 0.1–0.5 ms）。
- 16 個 project preset `tasks.json` 改名；device `/config/tasks.json` 同步
  （`lvgl_task` level 4／core0、`render_task` level 4／core1）。
- 效能量產設定：PARTIAL＋scratch24＋1 draw unit＋cache32＋64B line；
  上板 22.7 頁/s、`h_int 47.5 KB`、drops/fail 0。

**工具／報告**：`tools/bench/lvgl_bench.py`、`tools/bench/lvgl_matrix.sh`、
`docs/03_notes/lvgl-perf-20261209.md`、`firmware/.../nc_lvgl_tune.h`（FULL/PARTIAL
與 scratch 行數開關）。

### 7.735 2026-12-09（LVGL Studio：renderdock-glass 9 頁復現重建；左右一齊切＋四操作可用）

**背景**：`#lvgl?t=renderdock-glass` 得 `control` 一頁綁到舊 `control_panel.json`；
其餘 8 頁（home／control-list／pixel／lab／network／remote／status／settings）
一係「未有 LVGL 復現」空狀態，一係被匯入的韌體內建頁（唔係 HTML 設計）。

**復現重建**（`ui_design/targets/renderdock-glass/fw/`，共 9 頁）
- 每頁照 `pages/<id>.html` 320×240 版面，只用 `obj`／`label`（兩個 renderer 都畫到）、
  真機 `.bin` 字型、hex 顏色；玻璃卡 `#121722CC`／漸變背景／chip／dot／bar 全部照稿。
- `home`＝7 行滾動選單（控制面板／Pixel 實驗／PixelLab／網路／遠端遙控／系統狀態／設定），
  每行 icon＋標題＋描述＋`›`，`nav` 7 項；其餘頁每頁有 3–5 個可聚焦列。
- 刪走 8 個「由韌體內建匯入」的重複頁（launcher／now_setting／pixel_controller／
  pixel_lab_apa／pixel_lab_pca／pixel_lab_rgb／ports／system；同 `ui_design/pages/`
  逐字相同，原稿仍在）。`fw.start` 改 `home`；`bind` 只留 `control → control_panel`。

**Studio 修正**（`79-lvgl.js`／`78-lvfont.js`／`server.py`）
- **renderer 自動選**：控制面板頁→真 LVGL wasm（harness 有意義）；其他頁→JS canvas；
  用家手動撳「真 LVGL」後換頁保留（`LV.wasmManual`）。
- **導覽**：`page.enter` 接受 HTML 分頁 id／fw id／韌體內建 id（`resolveSimPage`）；
  入頁推 history、返回 pop；左邊換頁同步右邊 HTML 分頁＋網址 `p=`。
- **四操作／鍵盤同一入口**（`simOp`）：wasm 非調整中按「返回」＝換頁 back（唔再俾
  `sim_back` 食咗）；鍵盤 ←→／Enter／Esc 同畫面四掣一致。
- **deep link 任何右邊模式都跟**：之前 JSON 模式會跳過 `applyDeepLink`，貼 link 會去錯頁。
- **zh_s 字型入 JS canvas**：`/api/lvgl/font?role=zh_s`（zh_hant_12）＋ `font()` 映射；
  `78-lvfont.js`／`tools/ui_fontbin.py` 修正 FP4 advance（÷16）→ canvas 同真 LVGL 都係 12 px。
- **canvas 支援 bg2＋grad＋bg opa＋border_opa**：之前兩層全屏漸變會填成一片實色，蓋死設計。

**驗證**（全部本機、唔需要板）
- `pytest tests/test_lvgl_studio.py`：**12 passed**（新加
  `test_renderdock_target_fw_covers_every_html_page`：9 頁覆蓋／nav id 存在／hex 顏色）。
- webmaster 全套：**348 passed, 2 skipped**；6 個 error 全部係 pytest 暫存目錄
  `WinError 5`（sandbox ACL，同本次改動無關）。
- `python3 tools/ui_spec.py check`：11 pages、**0 error / 0 warning**；
  `check-baseline`：18 檔／3 字型一致。
- headless Chrome（8012 test server）：9 個 `p=` 全部載入正確 meta／focus（1/7、1/4、1/3、
  1/5），左右分頁同步；home→確認→control（wasm，history 1）→返回→home（canvas）；
  旋鈕 4 格→remote→Esc 返 home；鍵盤→pixel；頁尾 chip 顯示「復現 9 頁 · 覆蓋 9/9」。
  wasm 手動模式下 9 頁各自截圖唔同、每頁有內容（bright 300–700 px），`sim_load_page`
  全部回 0 冇 abort。
- 未改 firmware；host C 測試本機 WSL 被 sandbox 拒絕（`Bash/E_ACCESSDENIED`），
  本次冇郁 firmware 所以未跑。

### 7.736 2026-12-09（主頁放大＋滾動選單；選定框品牌綠；移除 50 fps／頁尾）

**用家要求**：主頁排版太細；放大做滾動選單、用顏色主題、選定框跟控制面板用綠色；
右上 `50 fps` chip 同底部（★ 主控畫面／旋鈕捲動提示／heap 98K）兩個區域唔要。

**設計（HTML＋fw 同步）**
- 頁頭：圓形頁數 22→**28 px**、標題 12→**16 px**（zh），副題 12 px；刪 50 fps chip。
- 選單：玻璃卡 172→**190 px**（y42–232）；行高 24→**42 px**、pitch 44、icon tile
  **30 px**、標題 **16 px**／描述 12 px、狀態 chip 16 px；一屏 4 行＋第 5 行露 8 px
  提示可捲。刪頁尾整行（★ 主控畫面／旋鈕捲動…／heap 98K）。
- `fw/home.json` 用新 `scroll: true` viewport（內容高 312 px）；doc 頂層
  `focus_color: 0x3DDC97`。HTML 版保留 `overflow-y:auto`＋`scroll-margin`（focus 環唔被剪）。

**Studio（`79-lvgl.js`）**
- 新 canvas 功能：**通用 scroll 容器**（obj `scroll:true`）——layout 按 offset 排、
  `drawBox` 圓角 clip、`buildNav` 跟 focus 自動捲（底部留 6 px）。
- **`focus_color`**：焦點框可 per-page 指定；renderdock 9 頁全部綠色（wasm harness
  本身已綠），edit 模式維持琥珀。
- 換頁重設 scroll offset。

**驗證**
- headless Chrome（8011）：首屏 4 行＋第 5 行 sliver；focus 1→7 每步 ring y
  45→91→137→179/180→（捲到底 180）；最後一項確認入 settings、返回返主控；
  控制面板（真 LVGL）來回正常；wasm 手動模式下主頁靜態畫 header＋4 行、無爆版。
- `pytest tests/test_lvgl_studio.py` **12 passed**；layout checker 全頁 0 出界；
  `ui_spec check` 11 頁 0 err／baseline 一致。

### 7.737 2026-12-09（真 LVGL wasm 重寫：9 頁全部有 focus／scroll／四操作；renderer 預設 wasm）

**問題**：舊 `sim_main.c` 係控制面板專用 harness，wasm 對其他 8 頁只靜態畫
`obj/label/slider/bar`；Studio 于是自動切去 JS canvas，令「真 LVGL」掣睇落冇用、
畫面又縮到 320×240 一小塊。

**重寫 wasm（emsdk 7.0.4＋LVGL 9.6）**
- `sim_main.c` 新通用 interpreter：`doc.nav` 次序做 focus，**scroll 容器**（內容
  obj＋自動捲）、焦點框喺 `lv_layer_top()`（品牌綠／編輯琥珀）；確認＝把 widget
  `on_press` action 用 `postMessage({type:'dsh-lvgl',kind:'action'})` 交 WebMaster，
  focus 用 `kind:'focus'` 上報 footer。`control_panel` 頁保留輪式模式＋亮度 harness。
- WebMaster：`page.enter`→`enterPage()`（左右一齊切＋URL＋history）；其他 action→
  `runAction`；返回＝編輯中先 `sim_back`，否則 studio `goBack()`。
- 左 pane 永遠 **真 LVGL（wasm）**（初版有「真 LVGL ⇄ JS canvas」toggle，同日
  跟住 §7.738 移除；JS 版對照＝右邊 HTML 設計）。iframe 內 SDL canvas 用注入 CSS
  放大到左 pane 可用大小（`image-rendering:pixelated`）。
- 版本化產物 `static/wasm/lvgl/index_20261209e.*`（.js 185K／.wasm 1.1M／.data 180K），
  舊 `index_20261207e.*` 已刪；同步 `WASM_SRC`＋script version（最終 `?v=20261209h`）。
- 修正：`lv_obj_get_coords()` 前要 `lv_obj_update_layout()`（否則焦點框 0×0）。

**驗證（真 LVGL，8011 headless Chrome）**
- 主頁：focus 1/7→7/7 每步 footer 更新；焦點框跟 row（layout 後 y=47/91/135/179…），
  第 5 行起 scroll 自動捲；確認 row1 →「控制面板」，返回 → 主頁。
- 遠端頁：確認 → 換頁（history 1）、focus 1/3；返回 → 主頁 history 0。
- 控制面板：confirm 入 edit（`sim_debug` bit0=1）、rot 改模式、confirm commit、返回離開。
- 尺寸：iframe canvas 347×260（同右邊預覽比例一致），唔會細細塊。
- `pytest tests/test_lvgl_studio.py` **13 passed**（新增 wasm 產物／export 測試）。


### 7.738 2026-12-09（LVGL Studio：移除「真 LVGL ⇄ JS canvas」切換；左 pane 永遠真 LVGL）

**用家要求**：只需要真 LVGL 模擬器，唔需要 JS 版本——JS 版對照就係右邊的 HTML 設計，
左 pane 再顯示 JS canvas 只會混淆（之前係因為舊 wasm 只支援控制面板先被迫用 canvas）。

- `static/index.html`：刪 `#lvglWasmToggle` 按鈕；左卡片標題改「真 LVGL 模擬器」；
  iframe 一律 `display:block`、`.lvgl-device` 一律 `display:none`（唔再靠 `.wasm`
  class 切換顯示）。
- `static/js/79-lvgl.js`：刪 `LV.renderer`／`applyRenderer`／`setWasm` toggle／
  localStorage 選擇；新增 `showWasm()`（第一次載入 iframe、之後換頁只 `sim_load_page`）。
  `simOp` 四操作全部直接入 wasm（冇 canvas fallback）；footer 焦點永遠用 wasm
  `postMessage`。JS canvas 只留喺 DOM 做內部 layout／元件樹計算，唔對外顯示。
- 測試：`test_wasm_sim_build_present` 改為擋「toggle 番發」：`lvglWasmToggle`／
  `espwm_lvgl_renderer` 唔准再出現，index.html 要有 `#lvglWasmFrame` 同
  「真 LVGL 模擬器」。`79-lvgl.js` → `?v=20261209h`、rev `2026-12-09h`（其後字型修正見 §7.739、動畫補回見 §7.740）。
- 驗證（8011 headless Chrome）：toggle 唔存在、`#lvglStage` 無條件 wasm、
  iframe 347×260；鍵盤 ←→ 1/7→3/7；確認入 PixelLab、返回主頁 history 0↔1。
  `pytest tests/test_lvgl_studio.py` **13 passed**。


### 7.739 2026-12-09（真 LVGL 文字全部變方格：`LV_USE_FS_MEMFS` 未開，binfont 載入失敗）

**症狀**：左 pane 真 LVGL 所有中文變空心方格（數字／英文正常）；控制面板、主頁都中。

**診斷**：新版 lv_conf 由 LVGL 9.6 template 重新生成，`LV_USE_FS_MEMFS` 預設 0。
`sim_main.c` 沿用舊做法——`fopen` 讀 `.bin` 再 `lv_binfont_create_ex(&dsc)` 餵
`dsc.buffer`；LVGL 9.6 只有 `LV_USE_FS_MEMFS=1` 才接受 buffer path，否則
`LV_CHECK_ARG(dsc->path != NULL, return NULL)` → 三個字型全部 return NULL。
`font_of()` 於是 set 咗 NULL，LVGL 用 fallback（montserrat，冇 CJK）＋
`LV_USE_FONT_PLACEHOLDER=1` → 中文全部方格。
（`window.__lvglLog` 見到 `binfont /data/zh_hant_16.bin -> 0 line=-1`。）

**修正**：
- `lv_conf.h`：`LV_USE_FS_MEMFS 1`、`LV_FS_MEMFS_LETTER 65`（'A'）；`lv_init()` 會
  自動 `lv_fs_memfs_init()`。
- 重新 build＋版本化產物（現為 `index_20261209e.*`）；shell 加 `window.__lvglLog` 留 emscripten
  stderr，方便日後查字型／載入問題。
- 加 `sim_font_info()` debug export（font 指標／line height／字形 box_w）。
- 驗證：`__lvglLog` → `zh_hant_16.bin -> ... line=19`、`zh_hant_12.bin -> ... line=14`、
  `icons_16.bin -> ... line=18`；`sim_font_info` = zh 1／line 19／zh_s line 14／
  控 box_w 16／台 14／A 12。截圖標題「控制台」由 3 個空心方框變回真實筆畫。
  `pytest test_lvgl_studio.py` **13 passed**、webmaster 全套 **355 passed, 2 skipped**。


### 7.740 2026-12-09（真 LVGL 動畫補回：焦點框呼吸／滑動、模式輪 roll、綠點脈衝）

**用家回報**：「有一些動畫效果丟失了」。

**原因**：重寫 `sim_main.c` 時用通用 focus helper 取代咗舊 harness 的動畫 focus
frame——`ensure_focus_frame()` 冇再起 140↔255 呼吸動畫、`place_frame_around()`
即時 `set_pos`／`set_size`、`control_rotary()` 冇再叫 `roll_wheel()`，所以：
1. 焦點框呼吸光環冇咗；
2. 控制面板切 mode_card／bright_card 時外框係跳過去（冇 260 ms ease-out-back）；
3. 模式輪轉嗰陣 label／綠點冇 ±7→0 roll；
4. 中間綠點冇 256→300 scale 脈衝。
（其他頁亦只係即時跳焦點，冇過渡。）

**修正**（`sim_main.c`，同舊 harness 一致）：
- 恢復 `frame_x/y/w/h/opa` callbacks；`ensure_focus_frame()` 起
  `border_opa 140↔255、700 ms、reverse 700、repeat infinite` 呼吸。
- `place_frame_around(obj, edit, animate)`：`animate=true` 用 260 ms
  ease-out-back 動 x／y／w／h；頁面載入／返回用 instant。
- `control_focus()` 用 animate；`control_setup()` instant＋notify。
- 恢復 `roll_cb`／`pulse_cb`／`roll_wheel()`（六件 translate_y ±7→0、190 ms；
  中間綠點 scale 256→300、90 ms＋reverse 140 ms），模式 cursor 改變時觸發。
- generic 頁 focus 移動都用 animate（載入 instant），焦點框有呼吸＋滑動。

**版本**：`index_20261209e.*`、`?v=20261209h`、rev `2026-12-09h`。

**驗證**（bringToFront 後 60 fps）：
- 呼吸：`sim_frame_info(9)` border opacity 220→192→170（連續變化）。
- 切 card：frame y 28→77→114→145（overshoot）→136 settle（260 ms）。
- 控制面板 confirm→edit `sim_debug` 5121、rot 無 crash；字型仍 line=19/14/18。
- `pytest test_lvgl_studio.py` 13 passed、webmaster 全套 355 passed, 2 skipped。


### 7.741 2026-12-09（TFT 通用化 S1：總線契約 v2＋面板控制腳抽象；render_task 係最終 buffer 交付者）

**用家指示**：TFT 架構問題；`mp_Net-Core`／`mp_lcd_bus` 係參考；大多數東西保持通用。
另外提醒：`firmware/components/tasks/render_task` **最終會由佢交出所有緩衝**。

**計劃**：`docs/00_pm/tft-generic-architecture.md`（現況 P1–P9、目標 3 層、S1–S5 分期）。
- `render_task` 係唯一輸出層：pixel（LED）＋display（TFT）buffer 都經佢交硬件；
  `display_core`（panel＋bus＋ctrl）只係佢其中一個 backend 用嘅庫，唔另開 output loop。
- S1 做契約＋控制抽象（行為不變）；S2 才把 display backend 搬入 render_task＋async/TE。

**S1 實作**
- `nc_render_bus.h` 契約 v2：
  - `caps`：`WINDOW_CMD`｜`FRAMEBUF`｜`ASYNC`｜`TE`；`nc_render_bus_has()`。
  - `nc_render_window_t`（caset／raset／ramwr／xy_bytes／offset）。
  - 新增 optional `set_window()`（命令型送 CASET/RASET；framebuffer 只記 rect）、
    `present()`（framebuffer flush）、`wait_idle()`（async）。
  - SPI／I80 backend 實作 `set_window`＋`caps`；renderer 唔再自己砌 CASET／RASET
    （舊 backend／host mock 仍 fallback，向後相容）。
  - renderer 喺 install 做 capability 交叉核對（命令型要 WINDOW_CMD、RGB/DSI 要 FRAMEBUF）；
    submit 後如有 `present`／ASYNC `wait_idle` 就呼叫（renderer 契約仍然同步）。
- 面板控制腳抽象：新增 `include/nc_panel_ctrl.h`＋`panel_ctrl_gpio.c`
  （RST GPIO／背光 GPIO/LEDC、pwm_capable、wait_te、destroy）。`nc_renderer_cfg_t`
  加 `ctrl`（NULL＝renderer 建立預設 GPIO/LEDC 實作）；board 可換 I2C expander／PMIC，
  renderer 唔再直接 `gpio_set_level`／`ledc_*`。

**驗證**
- host test：`renderer_test` **78/78**；`run_all.sh` **全部通過**（41 支）。
- firmware build（WSL、ESP32-S3-Control-Panel-F／ModeTest）：**0x18a1f0 B**、
  分區剩 62%、`+352 B vs 上一顆`、0 warning。
- **未上板**（呢步行為不變；等 S2 或一次過 OTA 驗）。

**下一步**
- S2：把 `nc_display_out_step()` 的 stage＋submit 搬入 render_task 的 display backend
  （lvgl_task 只交頁面 job／環格）＋async double buffer＋continuous window＋32 KB chunk。
- S3：RGB／DSI framebuffer backend＋TE（P4）。


### 7.742 2026-12-09（TFT 改名：`sw/display_renderer` → `sw/tft`；型號 class ST7789／ST7796）

**用家定案**：`display_renderer` 係**純軟件**（操作具體 TFT 的面板層），唔屬 `driver/`，
留在 `sw/`；但命名要跟舊項目 `TFT.py` 的 class 名。

**改名**
- component：`firmware/components/sw/display_renderer/` → **`firmware/components/sw/tft/`**。
- 公開 API：`nc_renderer_*` → **`nc_tft_*`**；`nc_render_bus_*` → **`nc_tft_bus_*`**；
  `nc_render_*` header → `nc_tft_*.h`。
- 檔案：`nc_renderer.c`→`tft.c`、`nc_renderer_panel.c/h`→`tft_panel.c`／`nc_tft_panel.h`、
  `bus_spi.c`→`tft_bus_spi.c`、`bus_i80.c`→`tft_bus_i80.c`、
  `panel_ctrl_gpio.c`→`tft_ctrl_gpio.c`、`nc_panel_ctrl.h`→`nc_tft_ctrl.h`。
- host test：`tools/hosttest/renderer_test/` → **`tft_test/`**（run_all 更新）。
- **型號 class 層**（新）：`include/nc_tft_class.h`＋`tft_class.c` 註冊表；
  `st7789.c`／`st7796.c` 各自 `const nc_tft_class_t nc_tft_class_ST7789/7796`，
  id 同舊 class 名；engine 用 `nc_tft_class_find()`，冇 class 就用 generic descriptor。
  class 可覆寫 `pre_init`／`post_init`／`madctl`／`read_id`（將來 R3）。
- **命名衝突**（同 `nc_cfg_types.h`）：我哋嘅 bus kind 用 `NC_TFT_LINK_SPI/I80/…`；
  安裝 cfg 用 `nc_tft_install_cfg_t`（config 本身已有 `NC_TFT_BUS_*`／`nc_tft_cfg_t`）。

**驗證**
- `tft_test` **78/78**、`i80_backend_test` **22/22**、`panel_test` **24/24**；`run_all.sh` **全部通過**。
- firmware build：**0x18a3a0 B**（+432 B vs 上一顆）、分區剩 62%、0 error。
- **未上板**（改名＋class 薄層，行為不變）。

**下一步**：S2（display backend 搬入 render_task＋async／TE）。


### 7.743 2026-12-09（TFT 通用化 S2a：display backend 搬入 render_task＋雙頁 ring；上板 A/B +38%）

**用家定案**：`render_task` 最終由佢交出所有緩衝；S2 把 display backend 搬入 render。
今次做 **S2a**（邊界＋雙頁 ring 重疊）；S2b（async token／continuous window／chunk 統一）留下一步。

**邊界**
- `sw/tft` 收 `nc_disp_stage.c/h`（stage 鏈＝純 C，同 panel／frame 格式同一層）；
  `lvgl_task` 唔再擁有 stage 鏈／submit。
- `lvgl_task`：LVGL＋UI＋頁生產者。2 個整頁 slot（PSRAM）＋FreeRTOS queue；
  PARTIAL pack dirty rect→job；**唔等完成**，冇空 slot 就保留 dirty（背壓，唔掉頁）；
  OSD bars 以 job overlay 傳；換 OSD buffer 前 `page_drain()`。
- `render_task`：新 `nc_display_backend.c`——panel cfg／bus install／`nc_tft_install`＋
  `init`／stage 鏈（`driver.json:TFT.pipeline`）／亮度硬件／overlay／`nc_tft_submit`；
  `lcd_out` loop 叫 `nc_display_backend_step()`；`px_start`／`px_stop` 對稱 boot／teardown。
- `nc_display_out.h` 新契約：`nc_disp_job_t{slot,px,x,y,w,h,bytes,fmt,seq,OS overlay}`；
  `nc_display_page_take()`／`done()`／`note_stages()`／`take_brightness()`。
- `drv_spi`：PSRAM 來源加 **16 KB internal DMA bounce**。原因（真機實測）：雙頁之後
  CPU（LVGL／pack／stage）同 SPI DMA 同時讀寫 PSRAM → `spi_master: DMA TX underflow`，
  `spi_device_polling_transmit` 回 `ESP_ERR_INVALID_STATE`；704 頁有 **294 頁報廢（42%）**。
  Bounce 後 underflow 0、fail 0。

**驗證**（同一塊 CP-F `68:EE:8F:41:98:30`／cid 0x9830；`idf=v6.1.1`；OTA 後量）
- host：`bash tools/hosttest/run_all.sh` **41/41**；firmware build **0x18a5f0 B**
  （+288 B vs 前一顆）、新改動 0 warning。
- 頁率（同一 UI，3 秒注入 `0x1401 enc_delta=+2`／30 ms；`pipe.cons` delta ÷ 3 s；各 3 次）：
  - baseline（HEAD `0e2b241`）：靜止 **14.88／14.05／14.08**、滾動 **13.38／13.25／13.56** 頁/s；
    stage 11.95–13.05 ms、out 12.04–12.12 ms；`h_int 49,823`、`h_dma 42,035`。
  - S2a：靜止 **20.60／20.73／19.02**、滾動 **18.48／18.26／18.74** 頁/s；
    stage 16.68–16.86、out 13.88–15.10 ms；`h_int 31,587`、`h_dma 23,799`。
  - **滾動 +38%**（13.38→18.48 中位）、**靜止 +46%**（14.08→20.60）；
    `fail=0`／`drops=0`／underflow log 0。
- 代價：多 1 個整頁 slot（PSRAM +153,600 B；`h_ps` 7,883,636→7,727,984）＋bounce 16 KB
  （`h_int` 48.5→31.6 KB、`h_dma` 42.0→24.0 KB（最終 lazy bounce build：`h_int 30.9`／`h_dma 23.1 KB`））。S2 之下 OTA 仍成功
  （1,615,344 B／59.0 KB/s、`END ok`），冇再現低 heap 驗證失敗。
- stage 時間 12→16.8 ms 係 CPU／PSRAM 爭用（bounce copy＋雙頁並行）；整體頁率仍升，
  因為 stage／SPI 同 LVGL 下一頁重疊。

**順手修好嘅真缺口：display-only build**
- 之前 `render_task` 整份 `.c` 都 gate 喺 `CONFIG_NETCORE_PIXEL`；但生產 project
  `ESP32-S3-Control-Panel-F` **冇開 pixel**（只有 `lvgl_task`）→ 冇人 boot 面板，
  `display_start` 會回 `INVALID_STATE`。S2a 喺 `nc_render_task.c` 的 `#else` 分支
  加 **LCD-only render task**（`NC_HAS_LCD` 時 `NC_TASK_AUTO_REG(render)`，只跑
  `lcd_out`；`px_start/stop` → backend boot/teardown）。
- 驗證：production project build **0x171f70 B**（1.4 MB，pixel=n）；
  OTA 後 `status display`：`en=1、draws=187、fail=0、flush_fail=0`、
  `pipe.puts=cons=187`、`stage 12.3 / out 10.1 ms`、`ui.errors=0`、`h_int 98.5 KB`。

**未做（S2b）**：`write_pixels` async token；backend 內 double buffer（stage 同 SPI 互相重疊）；
continuous window（`begin/present`）；chunk 32 KB 統一。
**下一步**：S2b → S3（RGB／TE）。
（量測之後板已刷返 ModeTest 影像；production 的 display-only 路徑已另外 OTA 驗過。）


### 7.744 2026-12-09（每任務 CPU 時間量測：`status rt` 加 run counter＋`tools/bench/cpu_tasks.py`）

**目的**：唔靠估，量每個 FreeRTOS 任務佔用 CPU；睇清楚 S2a 之後顯示管線同 pixel 的比重。
詳細場景／原始表：[`docs/03_notes/cpu-profile-20261209.md`](../03_notes/cpu-profile-20261209.md)。

**做法**
- `main.c` 的 `status rt`：`CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y` 時多
  `rt_us`（FreeRTOS 原始 counter）＋每個任務 `run`（累計 µs）；冇開就維持舊格式。
- 只喺 **ModeTest project** 開（`ports/project/S3/.../sdkconfig.defaults`）；
  production 唔開，避免長期 overhead。counter＝esp_timer 1 MHz、u32（~71 分鐘溢出，
  區間內差值仍正確）。
- 新工具 [`tools/bench/cpu_tasks.py`](../../tools/bench/cpu_tasks.py)：兩次取樣
  `status rt`，`delta_run / wall`＝%core；分母用**所有任務 delta 的總和**（含兩個 IDLE，
  ＝兩核總容量）。`rt_us` 差值＝wall，唔係兩核總和。

**結果（同一塊 CP-F 0x9830、10 s 窗口、各 1–2 次）**

| 場景 | 兩核合計 | core0／core1 忙 | 顯示三任務（`lvgl_loop`＋`swdraw`＋`lcd_out`） | 頁率 |
|---|---:|---:|---:|---:|
| Control panel 靜止（呼吸框＋計時條＋pixel 播放） | **1.585 核（79.3%）** | 88.6%／69.9% | **1.455 核（72.7% 容量）** | 36.6 頁/s |
| 同頁＋旋鈕注入（+2／30 ms） | **1.71 核（85.4%）** | 94.7%／76.2% | 1.52 核 | 顯示已飽和 |
| 靜態 `settings` 頁（冇 invalidation） | **0.072 核（3.6%）** | 3.8%／3.4% | 0.023 核（1.15%） | **0 頁** |

- Control panel 靜止逐項（%core）：`lvgl_loop` 53.1、`swdraw` 52.3、`lcd_out` 40.1、
  `IDLE1` 30.1、`IDLE0` 11.4、`paint` 5.2、`enc_poll` 1.8、`decode0` 1.3、
  `encode` 1.0、`effect` 0.8、`hw_gpio` 0.8、`ipc1` 0.7、`push` 0.7、`esp_timer` 0.4。
- 旋鈕注入令 `decode0` 1.3→**5.4%**、`nc_log` 0.1→0.9%；顯示任務已飽和。
- **pixel 四任務合計只 ~7.7% 核**（paint 5.2、effect 0.8–2.7、encode 1.0、push 0.7）。

**結論**
- 靜態頁只 3.6% 容量 → 管線本身好平；control panel 的成本來自**持續 invalidation**
  （呼吸焦點框＋計時條，code 註解已記錄呼吸令閒置頁率 4.3→~23 頁/s）。
- 成本跟「頁數 × 面積」：20 頁/s×112 KB 同 36.6 頁/s（細頁）兩核都係 ~1.6–1.7 核；
  細頁多唔平——`lcd_out` 每頁固定成本（stage／window／submit／bounce）照付。
- 想減 CPU：優先減 control panel 閒置 invalidate（呼吸頻率／計時條更新率／細 dirty
  合併）；S2b async 只重疊 stage／SPI，唔會減每頁固定成本。


**每頁拆帳（同日再加 `pipe.stage_avg_us／out_avg_us／avg_bytes／pages_done`）**
- 10.21 s 窗口：**241 頁（23.6 頁/s）**、平均 **107,336 B**、平均 stage **15.73 ms**、
  平均 out **13.78 ms**；`lcd_out` CPU 5,991 ms → **24.86 ms CPU/頁**。
- **SPI 80 MHz 原始下限 = 107 KB×8/80 MHz ≈ 10.73 ms/頁**；`nc_spi_dev_frame()` 用
  `spi_device_polling_transmit()`（busy-wait），所以傳輸時間**直接計入 CPU**，唔係
  免費等 DMA。
- 其餘係 PSRAM→internal **bounce copy**、CASET／RASET／RAMWR 命令、stage 鏈
  （fmt LE→BE＋brightness）同每頁固定開銷。
- 頁咁大係因為**一個 union 矩形**：呼吸焦點框（卡邊）＋計時條的 union 幾乎是整張卡
  （107 KB），實際變更像素少；同 `nc_ui_spec.c` 註解記錄的「union 296×170（100,640 B）」
  一致。這是 `lcd_out` 高的主因。
- 對照：細頁狀態（36.6 頁/s、最後一頁 48.5 KB／750 B）`lcd_out` 40.1% core；
  大頁狀態（23.6 頁/s、平均 107 KB）58.7% core → **成本跟 bytes 走**。

**未上板／限制**：只在 ModeTest（有 runtime stats）量；production 冇開。`swdraw` 係
unpinned，只可報總量。數值包含 run-time counter 的少量 context-switch overhead。


### 7.745 2026-12-09（stage 鏈修正：brightness 100% 唔再跑 LUT；`lcd_out` −19.8 點）

**背景**：§7.744 量到 `lcd_out` 每頁 24.86 ms CPU；拆帳係 stage 15.73 ms＋out 13.78 ms。
用家問「20 MB/s 冇理由不夠用」，逐項追落去發現係**多餘 full-page pass**，唔關頻寬。

**原因**
- `nc_disp_stage_brightness(100)` 以前仍然跑 `process_color`：107 KB 一頁逐像素查
  identity LUT（讀＋寫）——完全多餘。
- `fmt` stage 又一個 full-page byte swap。
- 即係一頁 107 KB 要做 **兩次 read+write**（428 KB PSRAM 流量）才到 `out`；
  out 再嚟 bounce 107 KB。20 MB/s 本身夠，但流量係 5× 頁大小。
- `out` 的 13.78 ms 主要係 **SPI polling**（80 MHz 107 KB 下限 10.73 ms，
  `spi_device_polling_transmit()` busy-wait，直接計 CPU）＋bounce copy。

**修正**
- `nc_disp_stage_brightness()`：`p100 == 100` 時 `process = process_noop`（identity 唔使做）。
- 一行語義等價改動；預設鏈 `fmt,brightness,overlay` 的 stage 由兩個 pass 變一個。

**真機（CP-F 0x9830、10.2 s、253 頁、平均 107,030 B）**

| 指標 | 修正前 | 修正後 |
|---|---:|---:|
| `stage_avg_us` | 15.73 ms | **4.24 ms** |
| `out_avg_us` | 13.78 ms | 13.91 ms |
| `lcd_out` CPU/頁 | 24.86 ms | **15.72 ms** |
| `lcd_out` 佔核 | 58.7% | **38.9%** |
| 頁率 | 23.6 頁/s | 24.8 頁/s |
| 兩核忙 | 79.3% | 78.9%（仍然飽和） |

- 省落的 CPU 大部分被更多頁／`swdraw`／`lvgl_loop` 吸收（頁率 +5%），所以總 CPU
  仍然接近飽和——**per-page 成本**才係正確指標。
- 剩餘 `out` 13.9 ms：SPI busy-wait 10.73＋bounce ~2.5＋commands。下一步係 **S2b
  async**（`spi_device_queue_trans`＋semaphore，task 可以 sleep 等 DMA），預期
  `lcd_out` 再降到 ~5 ms/頁；如要做到 LED render 咁薄（只 submit／reclaim），
  再把 stage＋bounce 搬去獨立 lcd_encode 層（見 §7.744 討論）。
- 驗證：host 41/41；production build 0x1720e0、ModeTest 0x18a7f0；真機 page=control_panel。


### 7.746 2026-12-09（SPI data 改 interrupt queue：線路時間唔再計 CPU；`lcd_out` 38.9→13.8%）

**用家指出**：「提交完就走，線路時間同 CPU 時間有咩關係？」——完全正確；之前個
10.73 ms 係 **busy-wait** 造成，唔係物理上一定要食 CPU。

**原因**
- `nc_spi_dev_frame()` 的 data chunk 用 `spi_device_polling_transmit()`；IDF 內部係
  `while (!spi_hal_usr_is_done())` 空轉，所以 107 KB @80 MHz 的 10.73 ms 全數計入
  `lcd_out` 的 run time。

**修正**
- 新增 `tx_raw_wait()`：`spi_device_queue_trans()` 交 DMA →
  `spi_device_get_trans_result(portMAX_DELAY)` **block 喺 ret_queue 等完成**
  （任務 blocked、CPU 0）。Command phase 仍然 polling（1–5 B，可忽略）。
- Data chunk 全部改走呢條路；CS_KEEP_ACTIVE＋bus acquire 維持原本連續視窗語義。

**真機（CP-F 0x9830、10.2 s、兩次；control panel）**

| 指標 | stage fix 之後 | async SPI 之後 |
|---|---:|---:|
| `lcd_out` CPU/頁 | 15.72 ms（107 KB 頁） | **3.63 ms**（60.4 KB 頁） |
| `lcd_out` 佔核 | 38.9% | **13.7–13.8%** |
| 頁率 | 24.8 頁/s | **38.2 頁/s** |
| 兩核合計 | 78.9% | **71.5%**（同時做多 54% 頁） |
| `out_avg`（wall） | 13.91 ms | 8.49 ms |
| `fail`／underflow | 0／0 | 0／0 |

- 頁平均由 107→60 KB 係 UI union 狀態唔同；但即使按 bytes 比例，CPU/頁
  15.72→3.63 都遠超比例——消失的主要係 10.7 ms busy-wait。
- 省出的 CPU 立即變成產能：`lvgl_loop` 45→58%、`swdraw` 56%（不變）、頁率 +54%。
- 像素次序／顯示格式冇改（只改 transport 等待方式）；**未在我這邊目視**，計數
  `draws` 上升、`fail=0`。
- 限制：`get_trans_result` 用 `portMAX_DELAY`（同舊 polling 一樣冇 timeout）；
  SPI 其他用戶（LED）都行同一 frame path，未另板驗。

**下一步**：`lcd_out` 只剩 stage（~2.4 ms）＋bounce copy＋命令；要再薄可以
（a）LVGL 直接輸出 `RGB565_SWAPPED` 去掉 fmt pass，或（b）真正 async token／
`lcd_encode` 層（寫 internal chunk ring，render 只 submit／reclaim）。


### 7.747 2026-12-09（實驗：lcd_encode／lcd_out 分層＋SPI chunk streaming；render 3.8% 核）

**用家方向**：`render_task` 係節拍器，要盡量薄；可以加 `lcd_encode_task`；唔會另建第二個節拍。
今次係**實驗版**：把 stage＋copy 搬出 `lcd_out`，render 只做窗口／queue／reclaim。

**實作**
- 新 OS task **`lcd_encode`**（依附 render_task 宣告，`NC_TASK_LOOPS_MAX` 2→3）：
  `nc_display_page_take()` → 逐 band（8 KB internal）由 PSRAM copy → stage 鏈
  （fmt／brightness／overlay）→ band queue。
- `lcd_out`：只做 `nc_tft_frames_begin()`（窗口＋RAMWR）→ 每 band
  `nc_tft_frames_chunk()`（queue DMA＋block 等）→ `nc_tft_frames_end()` → `done()`。
- `drv_spi` 新增 streaming：`frame_begin`（acquire bus＋RAMWR）／`frame_chunk`（逐塊
  `queue_trans`＋`get_trans_result`，CS 保持）／`frame_end`（放 CS／bus）。
- `tft` 新增 `nc_tft_frames_begin/chunk/end`（format／幾何驗證）；bus 冇 streaming
  （I80 未實作）就退回逐 band `nc_tft_submit()`。
- buffer：3 × 8 KB internal band ring（`h_int 21.2 KB`）；因為 band 係 internal，
  PSRAM bounce 唔會再配（省 16 KB）。

**真機（CP-F 0x9830、10.22 s、244 頁、平均 107,321 B）**

| 任務 | CPU | %core | 每頁 CPU |
|---|---:|---:|---:|
| `lcd_out`（窗口＋queue＋reclaim） | 391.4 ms | **3.8%** | **1.60 ms** |
| `lcd_encode`（copy＋stage） | 1,065.3 ms | 10.4% | 4.37 ms |
| 合計 LCD 輸出 | 1,456.7 ms | 14.2% | 5.97 ms |

- 對照：S2a（stage 在 render）`lcd_out` **58.7%／24.86 ms/頁**；async 之後（60 KB 頁）
  **13.7%／3.63 ms/頁**；今次 107 KB 頁、render **3.8%／1.60 ms/頁**。
- 頁率 23.9 頁/s；`fail=0`、`flush_fail=0`、underflow 0；`draws` 由逐 band 變逐頁。
- 總 CPU（兩核）仍 ~71.5%；`lcd_encode` 出現喺 `status rt`，`lcd_out` 已經係最薄。

**未做／限制（實驗版）**
- 仍然用 LVGL 專用 producer API（`nc_display_page_*`）；**未抽 generic source
  contract**，所以 JPEG／raw video 未可以直接 plug（下一步）。
- `lcd_encode` 係 render_task 宣告下的一個 loop，未獨立成 `tasks/lcd_encode_task`
  component；OS task 名已經係 `lcd_encode`。
- display-only（production CP-F，pixel=n）仍然行舊 `nc_display_backend_step()`；
  未搬去 encode／out。
- 未接現有節拍（demand-driven；用家定案：唔另建第二個節拍）。
- 每個 band 都跑 stage：`border`／`checksum` 類 stage 的語義會變（預設鏈冇用）。
- 我未目視畫面（遠端只有 counters）；`fail=0`、`draws` 上升，顏色／方向要人眼確認。

**下一步**：generic `nc_disp_frame_t`＋source queue＋LVGL port；獨立 `lcd_encode_task`；
顯示-only build 搬同一條路；然後 JPEG／video source。


### 7.748 2026-12-09（頁大小分佈＋每種大小成本；剩餘 CPU／RAM／SPI 統計）

**新工具**：`status pages`（7 個 cumulative bucket：<1K／1–4K／4–16K／16–48K／
48–96K／96–128K／≥128K；每 bucket 記 pages／bytes／stage_us／out_us）＋
[`tools/bench/page_sizes.py`](../../tools/bench/page_sizes.py)（兩次取樣差額）。

**細頁係咩**：一「頁」＝LVGL 交出的**一個 dirty rectangle**（一個 job），bytes＝w×h×2。
細頁＝例如計時文字 361 B、slider／bar 1.3 KB；中頁＝一張卡 20–61 KB；
大頁＝呼吸框＋計時條的 union 112.5 KB；全屏＝153.6 KB。

**實測（CP-F 0x9830、20 s 窗口）**

| 場景 | 頁數 | 頁率 | 平均 bytes | stage | out（wall） | 合計/頁 | per KB |
|---|---:|---:|---:|---:|---:|---:|---:|
| Idle（<1 KB bucket） | 13 | — | 361 | 0.06 ms | 0.45 ms | 0.51 ms | 1.41 ms/KB |
| Idle（1–4 KB） | 7 | — | 1,296 | 0.04 | 0.47 | 0.51 | 0.39 |
| Idle（16–48 KB） | 2 | — | 19,915 | 0.32 | 3.38 | 3.70 | 0.19 |
| Idle（48–96 KB） | 7 | — | 61,568 | 0.80 | 7.00 | 7.80 | 0.127 |
| Idle（96–128 KB） | 413 | — | 112,480 | 1.59 | 12.88 | 14.47 | 0.129 |
| **Idle 合計** | 442 | 21.9/s | — | — | — | — | 2.32 MB/s |
| **Scroll** | 399 | 19.5/s | 112,480 | 1.60 | 13.06 | 14.66 | 2.19 MB/s |
| **全屏 selftest** | 229 | 11.3/s | 153,600 | 2.26 | 17.81 | 20.07 | 0.131 |

- 頁率的分母係 **union 面積**：idle／scroll 93–100% 都係 112.5 KB 大頁；
  細頁只佔 idle 的 ~4.5% 頁數、0.1% bytes。
- **細頁每 KB 貴 3–10 倍**：固定成本（窗口／RAMWR／chunk handoff／wakeup）約
  0.45 ms/頁；out ≈ 0.4–2.5 ms + bytes/9.3 MB/s；每 8 KB band 約 0.12 ms overhead。
- 全屏：wire floor 15.36 ms，out 17.81 ms（+2.45）；render CPU 2.27 ms/頁、
  encode 6.54 ms/頁（合計 8.81 ms/頁，11.3% core @12.8 頁/s）。

**剩餘資源（同一塊 CP-F、ModeTest、idle）**

| 資源 | 剩餘 | 說明 |
|---|---:|---|
| CPU core0 | ~15% idle | `lvgl_loop` 46.5%＋`swdraw` 57.2%＋其他；producer 係瓶頸 |
| CPU core1 | ~49% idle | `lcd_encode` 10.7%＋`lcd_out` 3.7%＋pixel 任務 |
| 兩核合計 | 74.1% busy／**25.9% idle** | core0 幾近滿、core1 仍有空間 |
| internal heap | **17.2 KB**（h_dma 9.5 KB） | ModeTest（pixel＋runtime stats）；production display-only 約 98 KB |
| PSRAM | **7.73 MB** | 足夠 2–3 個 153.6 KB video frame |
| SPI 80 MHz 1-lane | ~10 MB/s 上限 | 現在 idle 2.3 MB/s；全屏 30 fps＝4.6（46%）、50 fps＝7.68（77%）、60 fps＝9.2（92%，貼上限） |
| 全屏頁率上限 | ~56 fps（wall 17.8 ms） | wire floor ~65 fps；實際受 producer／UI 限制 |

- **新 source（JPEG／video）**：CPU 應放 core1（core0 唔夠）；buffer 用 PSRAM；
  30 fps 全屏可行，60 fps 只餘 8% SPI 餘裕。
- **細頁合併**係第二大槓桿：10 張 1 KB 細頁 ≈ 5.1 ms 固定成本；合併成一張 10 KB
  ≈ 0.6 ms。目前 UI 大頁為主，所以未係主要問題。


### 7.749 2026-12-10（UI 框架第一批：ui.json／auto registry／category／boot）

**用家方向**：UI 要係框架，頁面自動登記；兩種 JSON（LV 全域 vs page）；導航頁自動；之後 cache／command／clock。

**落地**
- `ui_design/ui.json`：全域 `start`／`refresh_ms`／`page_cache`／`categories[]`；runtime `/data/ui/ui.json` 覆蓋。
- `tools/ui_page_pack.py`：改 **glob `pages/*.json`**（`project.pages[]` 廢除）；meta 加 `category`；內嵌 ui.json。
- `ui_spec.py`：自動掃 pages、驗 category／start；baseline 加 ui.json。
- 新 `nc_ui_registry.c/h`：embedded meta ＋ FAT `/data/ui/pages/*.json` scan（1 s、只讀有變檔）、FAT 覆蓋／刪除回復、category 統計、gen。
- `nc_ui_data.c`：`ui.pages`／`ui.categories` provider 改由 registry；`ui.pages.count`／`ui.categories.count`／`ui.category.title`；`category.enter` action。
- `launcher.json` 改 items `ui.categories`、`category.enter`；新 `category.json` 模板（items `ui.pages`、title bind）。
- 開機頁：`/data/ui/start`（dev）→ `ui.json.start` → `project.start`；`nc_ui_load` 驗 registry，缺頁 fallback launcher。
- registry gen 變：launcher／category 自動 rebuild；current FAT page 被刪 fallback start。

**真機（CP-F 0x9830）**
- `ui.json.start=launcher` → 開機 launcher、5 categories（含 FAT 的 Lab）。
- `ui.json.start=control_panel` → 開機 control_panel、nav 4。
- FAT 上傳 `lab_test.json`／`lab2.json`（category lab）→ 1 秒內 Home 多 Lab；`category.enter lab` → category 頁 nav 2；`ui.confirm` → lab_test widgets 2。
- status `pages` 改 registry count（14＝12 embedded＋2 FAT）。
- 限制：page 切換仍然 rebuild；page JSON 要有 `nav`／`update`；command／cache／clock 未做。

**下一步**：page cache＋behavior 分層；representation cache helper；command descriptor；clock／timer。


### 7.750 2026-12-10（UI command descriptor：直接寫 cmd／data，動態參數）

- JSON `on_press`／`on_change` 除具名 action 外，可直接寫：
  ```json
  { "cmd": "0x3105", "data": [0, 3, 0, 0, 255] }
  ```
  或 1–4 個 step 的 array。
- `data` 解析：literal／`self.value`／`item.id`／`state:<key>`／`{"from":...}`；值夾 byte。
- Runtime `cmd_event_cb` → `nc4_bus_local_send()`（新 API）→ pack `nc4_pack_into` →
  `nctx` bus push＋kick；main B10 建 nctx 後 `nc4_bus_set_local()`。
- `ui_spec.py` 接受 command descriptor／array，驗 cmd 型別與 data item。
- 真機：FAT `lab_cmd.json`（button `on_press` cmd 0x3101）載入 errors=0、confirm 後
  仍 errors=0；command 日誌 `cmd 0x3101 → nctx`。
- 限制：未有 target/route 欄位、未有 cmd 白名單／payload schema；複雜邏輯仍用
  behavior C 或具名 action。


### 7.751 2026-12-10（representation cache：nc_cache＋UI registry metadata）

- 新 component `sys/nc_cache`：32 B header（magic/ver/codec/src_size/src_mtime/
  payload_len/payload_crc/hdr_crc）＋atomic save（tmp→rename、.bak）＋CRC 壞自動刪；
  codec=none（payload 係 caller 的 representation，唔係 zlib）。
- UI registry 接入 `/data/cache/ui_registry.ncr`：
  - fingerprint = 每個 page JSON 的 name/mtime/size（stat，不讀 JSON）＋ ui.json
    FAT/embedded hash；
  - hit → 直接 decode meta；miss → 現有 scan/parse，之後寫 cache；
  - 加／刪 page、改 ui.json → fingerprint 變 → 自動重建；
  - corrupt cache → header CRC 擋、刪檔、scan 重建；cache 只係 advisory。
- 真機（CP-F 0x9830）：
  - 12 頁 cache 2,484 B（vs page JSON ~100 KB，>97% 細）；
  - 加 `cachepage` → 2,688 B、pages=13；reboot log `registry cache hit：13`；
  - 上傳 100 B 亂碼覆蓋 cache → log `header／CRC 壞 → 刪`，自動 scan 重建；
  - 刪 cachepage → 2,484 B、pages=12。
- 現有 schedule／pixel layout／names／modes 保留自己 cache；未重寫。
- host tool `tools/cache_admin.py` 檢查 header／CRC（下載後用）。


### 7.752 2026-12-10（nc_clock：單一時間源＋render beat snapshot）

- 新 `sys/nc_clock`：
  - `nc_clock_now_us()`／`now_ms()`：read-only hardware counter，精確 elapsed 不經 task；
  - `nc_clock_publish_beat(interval_us)`：render beat timer（`render_tick`，20 ms）寫；
  - `nc_clock_beat_read()`：seqlock（單 writer、多 reader、無 mutex、retry 8 次）。
- `status clock` 新區塊；main weak 接入（冇 render 的 build 回 `en:0`）。
- 真機 CP-F：`status clock` tick 378→521 / 2.87 s ≈50 Hz；beat_age 0–10 ms；
  interval 20,000 us。
- 未做：timer 表／absolute due event queue（下一批）。


### 7.753 2026-12-10（render timer 表：absolute due＋event ring）

- `nc_clock` 加 timer 表：
  - `nc_timer_add(due_us, period_us, repeat, tag)`／`nc_timer_cancel(id)`；
  - render `render_tick` 每 beat `nc_timer_tick(nc_clock_now_us())`；
  - 只比較 absolute due，到期寫 event ring（`nc_timer_take_due`），不執行；
  - repeat：`due += period`；落後太多重設 `now + period`（避免爆追）；
  - 24 timers／32 events；滿了計 drops；`status clock.timer{active,events,drops}`。
- dev action `timer.test <ms>`：加一個 one-shot（tag=0xA5）做驗證。
- 真機 CP-F：`timer.test 500` → 2 秒後 `events=1, active=0, drops=0`；
  clock tick 377→557 / 3.6 s ≈50 Hz。
- 未做：JSON timers、page-scoped timer、event consumer／action dispatch。


### 7.754 2026-12-10（page JSON timers：page-scoped＋action dispatch）

- page JSON 新增 `timers`（≤8）：
  ```json
  "timers":[{"after":1000,"action":"page.home"},{"every":1000,"action":"ui.refresh"}]
  ```
- load page 時 `page_timers_start()`：`nc_timer_add(absolute due, period, repeat)`；
  page_reset 自動 cancel；render 只負責 due，UI `nc_ui_tick` drain event →
  `nc_ui_action_call()`。
- 最小 50 ms；未知 action／缺 every-after → errors＋大聲 log。
- `ui_spec.py` 驗 timers（array≤8、ms≥50、action 存在、arg 字串）。
- 真機：FAT `lab_timer`（after 1000 → page.home）進入後約 1 s 自動回 launcher；
  刪測試頁後 pages=12、errors=0。
- 限制：固定 interval；動態時間仍用 provider／behavior；timer 事件 consumer
  只在 UI（其他 subsystem 可自己 take）。


### 7.755 2026-12-10（UI 框架本輪收貨：四項指定全部落地）

**用家指定四項**
1. 兩種 JSON：`ui.json` 全域（start／refresh／cache／categories）＋`pages/*.json` 每頁。
2. 導航頁自動登記：packer glob＋FAT registry（1 s）＋Home／Category 自動。
3. 緩存系統：`nc_cache` representation cache＋UI registry metadata cache
   （12 頁 2,484 B；corrupt 自動刪／重建；加減頁自動更新）。
4. 指令控制動態參數綁定：JSON `{cmd,data}`／1–4 steps；literal／self.value／
   item.id／state:<key>；nctx local send。

**另加（討論落地）**
- 開機頁 `/ui/start` → `ui.json.start` → `project.start`。
- `nc_clock`：hardware time＋render beat seqlock（tick 50 Hz、age ≤20 ms）。
- render timer 表：absolute due＋event ring；page JSON timers（after／every→action）。
- dev tools：`page_sizes.py`、`cache_admin.py`、`cpu_tasks.py`。

**驗證**
- host 41/41；production／bare 建置 OK；`ui_spec check-baseline` OK。
- 真機 CP-F：launcher／12 頁／4 categories／errors 0；cache 2,484 B hit；
  clock tick 6,854（50 Hz）；timer events=1；FAT page 自動登記／刪除已測。

**未包含（下一階段，不是本 objective）**
- Page cache／behavior 分層（切頁仍 rebuild、control_panel 行為仍在
  `nc_ui_spec.c`）。
- UI compiled page representation cache。
- Command `to` target／cmd 白名單／payload schema。

### 7.756 2026-12-10（換韌體＝factory reset：恢復 `fw_hash` 變就清 `/data`）

**用家定案**：每次開機檢查「係咪第一次」；換新固件亦當第一次，清 `/data` 一次再 seed。

**查到的落差**
- `769d0c39`（2026-11-11）把「`fw_hash` 變 → `FORMAT_PENDING`」改成「保留 `/data`、只補缺檔」；
  但 `nc_boot.h` 註解、`main.c` 開頭流程仍然寫「換版就格式化」——文件與實作相反。
- 改動前真機（OTA `85772de2` 之後）：`storage.boot={prov:1,fmtq:0,fw_new:0}`、`fmt=-99`、
  21 支 `/data` 檔原封不動 —— 就係用家見到嘅「好似冇清」。

**改動**
- `nc_boot.c`：`fw_hash` 變且已 `PROVISIONED` → `NC_BOOT_FORMAT_PENDING`；log 改回
  「data 分區重建後重新建立底座」。
- 註解同步：`nc_boot.h`（寫明 11-11→12-10 反覆）、`main.c` 兩處（開頭流程＋B02 段）。
- 文件：`contracts.md` §6（表＋注意段）、`glossary.md`、`hw-pwm-uart.md`、
  AGENTS §0.5／§9＋維護表、status 舊 hw-pwm 段加指針。

**驗證**（CP-F `0xEAB4`、USB NC4 OTA、native IDF v6.1.1）
- 映像 1,635,232 B、sha256 `34c1a353…12287a`、`version=85772de2-dirty`；OTA 31.42 s。
- 首次開機：`boot={prov:1,fmtq:0,fw_new:1}`、**`fmt=0`**（本次真係走過 `nc_store_format()`）；
  `status sys`：`fw=85772de2-dirty`、`app=97538086`、`rst=3`、`idf=v6.1.1`。
- `/data` 重 seed：21 → **8 支**（`/config` 6 支＋`/cache/state.ncst`＋`/cache/ui_registry.ncr`）；
  `driver.json` 2,193→2,302 B、`tasks.json` 689→942 B（新 project preset，唔係舊檔）。
- UI：`pages=12`、`page=launcher`、`errors=0`、`fail=0`、`flush_fail=0`；
  `clock` 50 Hz（`interval_us=20000`）。
- pixel：`mode.state=0`、`steps 0/0` —— `/data/pixel` 係主機資產、project 唔 seed，
  factory reset 後要重新上傳。

**代價／後續**
- 每次 OTA 清：`/data/config`（用戶改過的值）、`/data/pixel`（模式／效果／map）、
  `/cache`（state／modes／store／WiFi 憑證）。
- 要「OTA 完即有內容」就每次推完跑一次 `tools/show_upload.py`（或 WebMaster 檔案頁）
  上傳 `/data/pixel`；要免手續就下一步考慮 `/pixel` 搬獨立分區或 seed 機制。

### 7.757 2026-12-10（`/ui` 與 `/pixel` 開機就有框架：目錄＋最小合法檔＋每夾一份說明）

**用家要求**：`/config`、`/cache` 開機有預設；`/ui` 同 `/pixel`（含 `effects`／`map`／
`modes` 三個子夾）都係必需品，但**唔需要具體內容，只要基礎框架**。原本 `seed_dirs()`
完全冇 `/ui`，`/pixel` 只有空目錄 —— 清 `/data` 之後，用戶連「東西應該擺邊、格式係點」
都睇唔到。

**改動（`main.c`）**
- `seed_dirs()`：加 `/ui`、`/ui/pages`、`/ui/fonts`（`pixel` 四層目錄本來已有）。
- `seed_presets()`：改用 `k_frame_files[]` 表逐個 `seed_bytes()`（缺檔才寫、唔覆蓋）：
  | 檔案 | 內容 |
  |---|---|
  | `/ui/ui.json` | 內嵌預設原文（weak `nc_ui_global_json()`；冇 display 的 build 唔寫），行為同 embed 一樣 |
  | `/pixel/registry.json` | `{"auto_play":0,"on_end":"loop","hold_ms":0,"list":[]}`（空清單，唔會自己播） |
  | `/pixel/effects/effects.json` | `{"version":1,"effects":[]}`（掃描器認得的空殼；catalog 會回寫這裡） |
  | `/pixel/{effects,map,modes}/README.md` | 各夾角色＋最小可複製範例（mode／map／effect 真實 schema） |
  | `/ui/{pages,fonts}/README.md` | 頁面覆蓋格式、字型檔名（zh_hant_16／12、icons_16） |
- 掃描器只讀 `*.json`／`*.nce`（UI 更只認 `.json`），所以 `README.md` 不會被當成內容。

**驗證**（CP-F `0xEAB4`、USB NC4 OTA、native IDF v6.1.1）
- 映像 1,637,696 B、sha256 `c4aa1d41…`；第一次推在一次 WRITE 超時（`0x2202 [8708,8732]`），
  之後 `BEGIN` 回 `err_begin_partition_conflict`（written=364,544）→ 送 `0x2205 OTA_ABORT`
  （回 `{idle:1,writing:0,target:ota_0}`）再推成功，31.77 s。
- 首開 `boot={prov:1,fmtq:0,fw_new:1}`、`fmt=0`；`fw=85772de2-dirty`、`app=ee0dfc78`、`rst=3`。
- `/data` = **16 檔**：config 6＋cache 2＋`ui/ui.json`＋2 個 ui README＋`pixel/registry.json`
  ＋`effects.json`＋3 個 pixel README（實際大小 36–484 B）。
- `/ui/pages` 熱載入：上傳 `probe.json` → `pages 12→13`（2 s 內、`errors=0`）；刪 → 12。
- `/pixel/modes` 可寫（上傳／刪 `_probe.txt`）；`README.md` 在場時 UI 仍 `pages=12`、`errors=0`。
- 像素：空 `effects.json` 照樣解析，`mode.state=0`（框架只有結構、冇模式可播，符合預期）。

**未做**：`/ui/pages`／`/pixel/{map,modes}` 唔放示範內容（用家明講唔要）；只放說明＋空殼。

**系統層 vs project 層（2026-12-10 用家補充）**
- 用家指正：呢個係**系統最基礎的預設形狀**，所有 project 要一樣。
- 現況：骨架全部住 `main.c`（系統層）→ 任何 board／project 都係同一個目錄＋檔案集：
  `/config` 6 支、`/ui`（ui.json＋pages／fonts＋2 支 README）、`/pixel`（registry＋
  effects.json＋3 個子夾＋3 支 README）。**project 只決定 `/config/*.json` 的內容**
  （有 preset 用 preset、冇就用 `k_min_*` 骨架），檔名同目錄不變。
- 修掉一個不一致：原本 `/ui/ui.json` 靠 `weak nc_ui_global_json()`（只有 display build
  有 lvgl_task）→ 冇 display 的 project 會少一支，形狀就唔同。改成 **main 自己嵌入**
  repo 全域 `ui_design/ui.json`（`main/CMakeLists.txt` 的 `_preset_ui`，同 project 無關）。
- 驗證（build 層，冇第二塊板可上）：
  - `ESP32-S3-Matrix-LED-Textkit`（非 display）建置成功；image 裡 `"page_cache"`、
    `"sliders-horizontal"` 各出現 **1 次** —— UI code 根本冇 link，所以嗰個就係嵌入的
    ui.json，證明非 display 都會 seed 同一支檔。
  - CP-F 上板：16 檔、`/ui/ui.json` **565 B＝repo 原檔 byte 相同**、`pages=12 errors=0`。

### 7.758 2026-12-10（開機直入重頁＋網頁「重啟」按鈕）

**用家問題**：① `ui.json` 設 `start` 之後，重頁（`control_panel`）開機黑屏；② 「runtime 跳得過去、開機唔得」；③ 網頁冇重啟按鈕，改完檔儲存後無法重啟。

**A. 開機直入重頁：兩個獨立原因（都已修）**
1. **次序**：`nc_ui_load()`（建頁）喺 `on_start` 跑，早過 loop task 建立（`lcd_encode` stack 4 KB、`lvgl_loop` 6 KB）→ 重頁食 24 KB 之後兩個 task 起唔到（log `loop [lcd_encode] 建立失敗（stack=4096）`、`draws=0`）。
   修法：`nc_ui_init()` 留在 `on_start`（臨時 buffer 早釋放），**只把建頁延後到 loop 第二個 tick**（第一個 tick 讓 LVGL 先配置繪製緩衝）。
   （第一次嘗試連 `nc_ui_init()` 一齊搬去 loop → heap 見底 panic `rst=4`，已回滾再改。）
2. **預算**：次序正確之後仍然只剩 191 B（24 KB 頁＋24 行 scratch 15 KB），上傳／旋鈕全失敗，OTA 會 `err_end_validate_fail`。
   修法：`NC_LVGL_SCRATCH_LINES` 24→12（−7.7 KB）、`LCD_BAND_SLOTS` 3→2（−8 KB，band 係 DMA internal）。

**上板驗證（CP-F `0xEAB4`）**
- 開機直入 `control_panel`：`draws` 173→220、`widgets=46`、`errors=0`、18 任務齊、`rst=3`。
- `h_int` **6,959 B**／`h_dma` 547 B（改之前 191 B）；**檔案上傳（4 KB chunk）成功**。
- 旋鈕注入 3 格 → `draws` 365→414、`drops/waits/fail=0`。
- 頁率 **19.5 頁/s**（2 band＋12 行；之前 3 band＋24 行係 21.9–22.7），可接受。
- 上傳 `/pixel`（Matrix-Show 那套 5 檔）後播放：`steps 79→232/256`、`elapsed 1,580→4,640 ms`。

**B. 網頁重啟按鈕**
- 頂部工具列 **`⟳ 重啟`**（永遠可見）＋側欄「重啟」＋IDE 工具列 **「儲存＋重啟」**。
- 共用 `rebootDevice()`（`75-shell.js`）：confirm → `POST /api/reboot` → 每秒 poll `/api/info` 並重試 connect（最多 40 s），成功重開 WS＋刷新 status／manifest。
- `ideSaveReboot()`：儲存失敗（tab 仍然 dirty）就唔重啟，避免用舊檔重開機。
- 實測：按頂部按鈕 → activity `ui POST /api/reboot`、板子重開（`up_s` 由 0 起）。

**提醒**：`ui.json` 的 `start` 係「開機讀一次」——改完一定要重啟，所以「儲存＋重啟」就係日常流程。

### 7.759 2026-12-10（第三塊 CP-F：USB-Serial-JTAG 直刷 HEAD；補 display seed 的 render_task 缺口）

**背景**：用戶要求「用 USB 安裝最新版本」到一直測試中的 CP-F 螢幕板。手上呢塊係第三塊同型號實機
（MAC `ac:a7:04:0a:91:2c`、cid `0x912C`），**出廠 flash 全空（0xFF）**：
`esptool chip-id` = ESP32-S3 QFN56 rev v0.2、16 MB flash、8 MB embedded PSRAM、USB-Serial/JTAG；
讀 0x0／0x8000／0xf000／0x20000 全部 0xFF → ROM 不停印 `invalid header: 0xffffffff` reboot。
所以 NC4 OTA（0x22xx）冇可能用，走 **ROM download 模式 full flash**（鐵律 1 的例外）。

**安裝（image＝commit `a9e5c2c`）**
- 建置：`make.py build ESP32-S3-Control-Panel-F`；image **0x176f30（1,535,792 B）**、
  `sha256=30ed377a9d4bece4fef6d9ebfd1828e43ed7889815b3f865d8d5a08b20768ec0`、分區剩 63%。
- 燒錄：`esptool --chip esp32s3 -b 460800 --before default-reset --after watchdog-reset
  write-flash @flash_args`（0x0 bootloader／0x8000 分割表／0xf000 ota_data_initial／
  0x20000 app）；app 4.8 s（2,551.8 kbit/s）、**每個分段 verify hash OK**；
  `--after watchdog-reset` 返 app（USJ 的 RTS hard reset 會停喺 download mode，唔用）。
- 首次開機 `fw_hash` 變 → FORMAT_PENDING：`/data` 抹清再由內嵌 seed（16 檔）重建。

**撞到的真缺口（已修）**：第一次刷完 `status display.en=0`——CP-F project 的 seed
`tasks.json` 只有 `lvgl_task`；S2a 之後 `render_task` 才是面板 boot／stage／submit 的
擁有者，缺席會被 tm 自動補成 `level=-1／affinity=[0,0]` → 冇人 boot 面板。
- `ports/project/S3/ESP32-S3-Control-Panel-F/data/config/tasks.json`：補
  `render_task level=4／core1`、`lvgl_task` 改 core0（對齊
  [`cpu-profile-20261209.md`](../03_notes/cpu-profile-20261209.md) 的實測分核）；
  CP-F-ModeTest 同步分核。
- `tools/board.py` 新增 `_check_project_tasks()`：驗 tasks.json 語意＋display project
  必須有 `lvgl_task`／`render_task` 而且會跑；`run_all.sh` 加 `board.py check` 閘門
  （靜態擋回歸，唔需要真板）。

**上板驗證（刷修正後同一顆 `a9e5c2c`；`idf=v6.1.1-dirty`）**
- `status sys`：`fw=a9e5c2c`、`app=3ae2d8f3`、`rst=1`、`h_int 119,019 B`、`h_ps 7,720,504 B`、
  `cid=37164（0x912C）`。
- `status display`：`en=1、panel=ST7789、320×240、rot=90、fmt=1、bright=100、pwm=1`、
  `draws=2、fail=0、flush_fail=0`；`pipe slots=2、puts=cons=2、drops=0、fail=0`；
  `ui page=launcher、pages=12、errors=0`。
- 開機 log：`loop [decode0]→core0、[hw_gpio]、[lcd_out]→core1、[lvgl_loop]→core0`；
  `UI start page：launcher（FAT 冇）`、`page launcher（embed）… errors 0`；`boot 完成`。
- 輸入／UI 實測（`0x1401` 注入，唔靠人手）：enc `+9`×3 → `pos=27`、`draws 2→5`；
  VBTN confirm 按下 → `page=category、history=1、nav=2、draws=6`；VBTN back →
  `launcher、history=0、draws=7`；全程 `drops=0、fail=0、ui.errors=0`。
- 未驗：實體螢幕要人眼（本機冇相機）；microSD 未插卡（`status storage.sd.mb=0`）。

**回歸**：`bash tools/hosttest/run_all.sh` **41/41**（新 `board.py check` 閘門綠）；
`python3 tools/board.py check` **0 error／34 個既有 warning**。

**紀錄**：CP-F `board.json` notes 加入第三塊實機 MAC／cid（下次見 MAC 就知用邊個 project）。

### 7.760 2026-12-10（WebMaster 重連卡死「無法連線」：換板後舊 cid 未清；板 0x912C → 0x36D8）

**症狀**（用家回報 `http://127.0.0.1:8011/#ide`「好像怪怪的、無法連線」）：WebMaster 顯示
connected，但所有 NC4 請求（status／file／manifest）全部 timeout。

**根因**：換咗另一塊 CP-F（舊板 MAC `ac:a7:04:0a:91:2c`／cid `0x912C` → 新板
`ac:a7:04:0b:36:d8`／cid `0x36D8`）。`_connect()` 先用 `state.cids` 記住的舊 cid 做
`_probe_addr()`；probe 失敗之後**冇清 `link.addr`**，`_identify_addr()` 就帶住舊 cid 送
0x100D（等於「用舊 cid 問新板」）→ 新板唔答 → 三次都輸 → addr 永遠停在 0x912c。
獨立 script 實測：同一塊新板**廣播** 0x100D **2 ms** 就回 0x100E（cid `0x36D8`）——
證明板、firmware identify、USB 都正常，純粹係 WebMaster 側冇清 addr。

**修正**（`web_tools/webmaster/server.py`）
- `_identify_addr()` 開頭強制 `link.addr = 0xFFFF`（重點名一定要廣播）。
- `_connect()`：probe 失敗後清返廣播，再 identify。
- `/api/addr` 手動設定（換板／學唔到 cid 時）寫入 `state.cids`，重連會先用記住的。
- 回歸測試 `test_identify_forces_broadcast_after_stale_cid`（tests/test_addr.py）。

**驗證**
- webmaster `pytest`：**357 passed, 1 skipped**；`test_addr.py`＋`test_connect_errors.py` 11/11。
- 重啟 server（同一 port 8011）後 autoconnect 學到 `addr=0x36d8`：
  `/api/status?keys=sys` → `fw=a9e5c2c、app=3ae2d8f3、cid=14040（0x36D8）`；
  `/api/manifest` 列到 `/config/*.json` 5 個檔；`/api/scan` OK。用家頁面 refresh 後正常。

**同一輪**：新板（第四塊 CP-F）出廠 flash 全空，用同一顆 image `a9e5c2c`
（`sha256=30ed377a…`）USB-Serial-JTAG full flash；`status display` `en=1、panel=ST7789、
draws=2、fail=0、ui errors=0`；`0x1401` 注入 enc +9×3 → `pos=27`、`draws 2→5`。

### 7.761 2026-12-10（NC4 方向模型定案：slave 唔可以主動查詢；master 投喂沿用 0x3102／0x3108）

**用家問題**：模式清單（`0x3101`／`0x3107`）正常係 master 發起；如果「獲取方」係
slave（例如冇 pixel 嘅控制面板）有冇辦法？可唔可以唔經 master 查詢、直接投喂？

**定案（只更新文件；實作唔喺呢個 repo 做——用家明確講咗）**
- **slave 冇合法發起權**（三層）：幀冇 source、回覆只去 `master_cid`（`0x1016`，
  未設＝FF 廣播）；半雙工「master 發起、slave 只回覆」契約（link-ownership §2.5）；
  上游 Slave 被動原則（mp `handoff/protocol_integration.md` §4）。
- **master 主動投喂＝合法**（master 發起、唔要回覆）。
- **沿用舊指令**（用家定案：盡量唔加新 ID）：投喂 = `0x3102`（清單）／`0x3108`
  （單筆）**反向單播推**、payload 不變；之前草案嘅 `0x3109`／`0x310A` **撤回**。
  接收端語義：`0x3102`＝整份 id 收斂（保留舊名／steps、新 id 名空、消失嘅移除）、
  `0x3108`＝單筆更新；冇 ACK／冇 gen → 冪等、漏包只係舊值。
  先決條件：收端要登記 handler；收端唔可以同時係查詢方；只准單播；host 等待器
  要避開同時投喂。

**文件**：[commands.md](../01_protocol/commands.md) §1.1.3（方向段）＋§1.1.3b（投喂 spec）、
[frame.md](../01_protocol/frame.md) §1.1（幀冇 source）、
[mode-catalog.md](../03_notes/mode-catalog.md) §10（第三寫入來源）、AGENTS.md §6.1／§17。

**現況不受影響**：`0x3101`／`0x3107` 仍由 `sys/mode` 目錄答；UI 直接讀目錄；
`0xF085` 仍係測試域「自問自答」（板內 dispatch、唔上線）。
**未做**：`sys/mode` handler（`0x3102`／`0x3108` 入嚟仍係 unknown）、清單收斂 helper、
`modecat_test` case、master／WebMaster 投喂工具。


### 7.762 2026-12-10（seed 精簡：只開目錄＋一支空 registry）

**用家定案**：唔需要最小範例；只要把文件夾開好；`/pixel/registry.json` 係唯一需要的檔，
而且空殼就夠。

- `main.c`：
  - 刪除所有 `k_readme_*`（effects／map／modes／ui pages／ui fonts）同
    `k_min_effects_json`；
  - `k_frame_files[]` 只剩 `/pixel/registry.json`，內容 `{}`
    （`nc_px_show_parse()` 預設 auto_play=0／list=[]／on_end=LOOP／hold_ms=0）；
  - 刪 `/ui/ui.json` seed；runtime 用 lvgl_task 內嵌 `ui_design/ui.json` fallback；
  - `seed_dirs()` 保持：`/ui`、`/ui/pages`、`/ui/fonts`、`/pixel`、
    `/pixel/{effects,map,modes}`、`/tasks`。
- `main/CMakeLists.txt`：移除 `_preset_ui` embed（main 不再需要 seed ui.json）。
- 預期 `/data` 清後：目錄齊、只有 `pixel/registry.json`（約 3 B）＋config/cache；
  UI pages／fonts／pixel 子夾係空目錄。
- 注意：WebMaster 檔案頁可能唔顯示空目錄（之前 3d58792c 因此加 README）；
  今次用家選擇「目錄存在就夠」，未加 `.keep`。
- 驗證：ModeTest／production／bare 建置 OK；host 41/41；未上板（換韌體會清 /data）。


### 7.763 2026-12-11（Seed 修正：保留 /ui/ui.json＋各夾 .keep，令 web 工具可準確上傳）

**用家回報**：只留目錄＋registry 之後，WebMaster 完全見不到 `/ui`／空文件夾，
要一個一個創建，無法準確上傳。

- `/ui/ui.json` **恢復 seed**（repo 全域 `ui_design/ui.json` 內嵌；552 B）：
  `/ui` 在 manifest 可見，全域 `start`／`categories` 可從 FAT 改。
- 每個空目錄加 **0-byte `.keep`**（`/ui/pages`、`/ui/fonts`、
  `/pixel/{effects,map,modes}`、`/tasks`）：manifest 只列檔案，`.keep` 令目錄
  出現在 WebMaster；scanner 不讀 `.keep`，冇內容副作用。
- `/pixel/registry.json` 仍係唯一有內容的 pixel 檔（`{}`，3 B）。
- 真機 CP-F 0x9830（WebMaster OTA 31.58 s）：manifest 見到
  `/ui/ui.json` 552 B、6 個 0 B `.keep`、`/pixel/registry.json` 3 B；
  UI `page=launcher`、`pages=12`、`nav=4`、`errors=0`；`/cache/ui_registry.ncr` 2,484 B。
- 驗證：ModeTest／production／bare 建置 OK；host 41/41。


### 7.764 2026-12-11（移除 .keep；WebMaster 用 known-dir 顯示空目錄）

**用家定案**：`.keep` 不需要。

- `main.c`：刪除 6 個 `.keep` seed；`k_frame_files[]` 只剩
  `/pixel/registry.json`（`{}` 3 B）；`/ui/ui.json` 仍保留（552 B 真設定）。
- WebMaster `40-files.js`：新增 `KNOWN_DIRS`（`/ui`、`/ui/pages`、`/ui/fonts`、
  `/pixel`、`/pixel/effects`、`/pixel/map`、`/pixel/modes`、`/tasks`），
  `entriesFor()` 先補齊骨架目錄，所以空目錄在檔案頁照樣可見，
  唔需要任何佔位檔。
- `index.html` 更新 `40-files.js?v=20261211a`（browser refresh 後生效）。
- 預期 manifest：`/ui/ui.json`、`/pixel/registry.json`、config/cache；
  冇 `.keep`、冇 README、冇 effects.json。
- 待辦：build／上板驗證；WebMaster 靜態檔改動要 refresh 頁面。


### 7.765 2026-12-11（IDE 樹補骨架目錄＋資料夾上傳目標）

**用家回報**：最新版仍然看不見 `/ui/pages`、`/ui/fonts`、`/pixel/effects` 等文件夾。

**根因**：WebMaster 的 **IDE 檔案樹**（`80-ide.js`）只由 manifest 的檔案路徑建樹；
`mkdir` 已經在 FAT 建立目錄，但空目錄冇檔案 → manifest 冇路徑 → IDE 樹唔顯示。
`.keep` 從來唔係「建立文件夾」的必要條件；它只係令 manifest 有檔案、樹才見到。
上一輪只改了 `40-files.js`（設備檔案頁），漏了 IDE 樹。

- `80-ide.js` 加 `IDE_KNOWN_DIRS`＋`ideEnsureDir()`：先補
  `/ui`、`/ui/pages`、`/ui/fonts`、`/pixel`、`/pixel/effects`、`/pixel/map`、
  `/pixel/modes`、`/tasks`，所以空目錄照樣顯示。
- IDE 上載目標：點資料夾會設 `state.ideCwd`，`ideUpload()` 用該目錄
  （之前一律寫到 `/檔名`，根本入唔到 pages／fonts／modes）。
- `index.html`：`80-ide.js?v=20261211b`。
- 實測（WebMaster 8011，hard refresh 後）：IDE 樹見到 pixel/effects、map、modes、
  tasks、ui/fonts、pages；`/ui` 同 `/pixel` 有 ui.json／registry.json。
- 未改 firmware；板上已係無 `.keep` 的 image。


### 7.766 2026-12-11（registry.json 保留基礎設定，不再只是 {}）

**用家指正**：就算冇設定東西，registry 也應該有基礎資訊／關閉設定的欄位可以改。

- `/pixel/registry.json` seed 改成：
  ```json
  {"version":1,"auto_play":false,"on_end":"loop","hold_ms":0,"list":[]}
  ```
  - `auto_play:false`＝唔自動播（關閉）；
  - `list:[]`＝冇播放清單；
  - `on_end:"loop"`、`hold_ms:0`＝手動 mode 的預設結尾行為；
  - `version` 會被 parser 忽略，保留給人看。
- 仍然冇 `.keep`；空目錄由 WebMaster IDE 樹 known-dir 顯示。
- 真機 CP-F 0x9830（WebMaster OTA 31.50s）：
  `/pixel/registry.json` 91 B、內容如上；`/ui/ui.json` 552 B；
  UI launcher、12 頁、nav4、errors0。
- 驗證：ModeTest／production／bare 建置 OK；host 41/41。


### 7.767 2026-12-11（Home 改回單層：直接列 page，取消預設 Category 兩層）

**用家指正**：`#lvgl?t=renderdock-glass&p=home` 的設計係單層清單；
我們之前 Home→Category→Page 分兩層，不是想要的結構。

- `ui_design/pages/launcher.json`：
  - `items` 由 `ui.categories` 改回 `ui.pages`；
  - count 綁 `ui.pages.count`；
  - on_press 改回 `page.enter`（直接入頁）。
- `nc_ui_spec.c`：build launcher 前清 category filter，避免由 category 頁
  返回時只剩該分類。
- `category` 模板頁／`category.enter` action 保留（hidden／可選），
  但默認導航不再使用；`ui.json.categories` 只保留 meta 給將來分組。
- 預期 Home 直接顯示 10 個可見 page（12 內嵌 − launcher/category hidden），
  加 FAT page 自動多一項。

**驗證**：ModeTest／production／bare 建置 OK；host 41/41；
`ui_spec.py check` PASS；baseline 待更新。


### 7.768 2026-12-11（Home 還原 renderdock-glass：28px 圓圈／190 玻璃卡／42px icon tile 行）

**用家指正**：單層清單仍然唔夠還原 renderdock-glass home 設計；逐項對照後補回：

- Header：22px 圓圈 → **28px（radius 14）**；頁數 x17/y10；標題 x44/y5；
  副標 x44/y25（「主控 · 旋鈕選頁」，zh_s 缺字故不用「功能頁」）；
  移除右側多餘「0 項」chip。
- 玻璃卡：y48/h184 → **y42/h190**、opa 204、radius 12、border、
  shadow 16／黑色 80／offset y8。
- 清單行：row_h 34 → **44（高 42、gap 2）**、內距 **6px**、row radius 10、
  白色 8% tint；icon 由純 glyph 改成 **30×30 accent tile**
  （radius 9、bg opacity 24、border opacity 60、icon 居中）；
  標題 x46/y6、描述 y25、chevron x=rw−20。
- `nc_ui_registry`／`nc_ui_item_t` 加 `accent`（page meta），cache 版本
  1→2（舊 cache 自動失效重掃）；list widget 新增 `pad`／`row_opa`／
  `row_bg`／`row_radius`／`icon_tile` 選項。
- 真機 CP-F 0x9830（WebMaster OTA 31.57s）：launcher、nav=10、errors=0、
  draws=11／fail=0。
- 已知仍與設計稿不同：設計稿 7 個硬編碼頁＋部分列有 chip（12／已連／同步／
  正常）；我們係自動 10 頁，未做 per-page chip，否則要 page meta 加 chip。
- 驗證：ModeTest／production／bare 建置 OK；host 41/41；ui_spec PASS；baseline 更新。


### 7.769 2026-12-11（Home 顏色／focus 捲動動畫／右側 scrollbar 對齊設計）

**用家指正**：顏色、動畫、右手邊拖動條仍與 renderdock 設計不同。

- 顏色：
  - page meta `accent` 改用 renderdock 霓虹色（control 0x42C2FF、pixel 0xF5A83C、
    pixel lab 0x6D5BD0、network 0x3DDC97、remote 0x42C2FF、settings 0xAEB6C4、
    system 0xB18CFF）；list icon tile 直接用它。
  - `focus_color` 由 page 頂層解析（launcher `0x3DDC97`），focus outline
    不再用 theme primary（舊 Material 藍）。
  - registry cache v1→v2 加 accent；舊 cache 自動失效重掃。
- 動畫：`lv_obj_scroll_to_view(o, LV_ANIM_ON)`（原本 OFF）；focus 移出
  可視範圍時平滑捲動。
- 右側拖動條：list 容器 `lv_obj_set_scrollbar_mode(box, LV_SCROLLBAR_MODE_OFF)`；
  設計稿 `scrollbar-width:none`，所以隱藏。
- 真機 CP-F 0x9830（WebMaster OTA 31.55s）：launcher、nav10、errors0、
  draws5、fail0。
- 仍未做：設計稿的 per-row chip（12／已連／同步／正常）；目前自動 10 頁。
- 驗證：ModeTest/production/bare 建置 OK；host 41/41；ui_spec PASS；baseline 更新。


### 7.770 2026-12-11（Focus 選取框動畫：展開＋fade in）

**用家指正**：外圍選取動畫仍然生硬。

- `focus_apply()` 原本直接切 outline width／pad／opacity；現在改成
  `focus_anim_start()`：
  - outline width 0→目標、pad 0→目標、opa 0→255；
  - 150 ms、`lv_anim_path_ease_out`；
  - 每次 focus 切換先 cancel 舊動畫、所有 nav 清 0，再對新 focus 播；
  - page_reset 對所有 nav `lv_anim_delete()`，避免 widget 刪除後 anim UAF。
- 保留 `lv_obj_scroll_to_view(LV_ANIM_ON)`；scroll + focus 動畫同時。
- 真機 CP-F 0x9830（WebMaster OTA 31.30s）：launcher、nav10、errors0。
- 未做：跨行「同一個框滑過去」的 moving frame；現時係新行展開、舊行即刻消失。
- 驗證：ModeTest/production/bare 建置 OK；host 41/41。


### 7.771 2026-12-11（Launcher focus 改 control-panel 式移動框；修 CP back 出唔返）

**用家要求**：選框動畫想要 control_panel 那種較有彈性的移動框；
另外 control_panel 不能按 back 退出。

- Launcher 專用 `s_list_frame`：
  - frame 係 list box 的 child（跟住 scroll），透明底、2px 綠框、radius 12；
  - focus 切換時由上一行的 x/y/w/h 用 160 ms ease-out 移到新行；
  - 第一次出現直接定位；page_reset 刪 frame／anim；frame 唔 clickable。
  - 仍然保留 `scroll_to_view(LV_ANIM_ON)`。
- `nc_ui_page_back()`：control_panel 唔係 edit 時唔再直接 return false，
  會 fall through 去 history；如果開機直入 CP（history=0）就載入 launcher。
- `nc_ui_exit()`：CP 先 cp_back；失敗就交 page_back，不再卡死。
- 真機 CP-F 0x9830（WebMaster OTA 31.63s）：
  - `page.enter control_panel` → page=control_panel、history=1；
  - `ui.back` → **page=launcher、history=0、nav=10、errors=0**。
- 驗證：ModeTest/production/bare 建置 OK；host 41/41。


### 7.772 2026-12-11（模式命令實測：0x3101 0 筆；實作 0x3102／0x3108 投喂接收端）

**用家要求**：處理預設模式；看較新的計劃書；試用指令傳遞「有什麼模式」。

**查到的計劃**：`docs/03_notes/mode-catalog.md` §10（2026-12-10 23:51）＋
`docs/01_protocol/commands.md` §1.1.3b：master 投喂沿用 `0x3102`／`0x3108`，
原本寫「未實作」。

**板上實測（CP-F 0x9830，ModeTest image）**：
- `0x3101` payload `01`（LED）→ `0x3102` `01 00`：**0 筆**；因為 factory reset
  後 `/pixel/modes` 空、CP-F 冇 pixel 模式池。
- `0x3107 01 00` → 空 detail（total_ms=0、name=""）。

**已實作接收端**：`nc_mode_action.c` 加 `on_mode_list_feed()`／
`on_mode_detail_feed()`＋action table 登記 `0x3102`／`0x3108`：
- list：parse → `fill_known()`（保留舊名／steps）→ `set_remote()`；
- detail：parse total_ms/name → `set_remote_name(id,name,total_ms/interval)`；
- `source == NC_MODE_SRC_LOCAL` 時忽略，避免 pixel 板把 slave 回覆當投喂；
- 冇 ACK；WebMaster `/api/cmd` 送 feed 會 timeout（正常，命令已到）。

**命令實測**：
- feed list `010201010201`（type=1、count=2、id 0x0101／0x0102）
- feed detail `0101a00f00000600e6b8ace8a9a6`（0x0101、4000 ms、"測試"）
- 再查 `0x3101` → `010201010201`（type=1、2 筆）
- 查 `0x3107 01 01` → `0101a00f00000600e6b8ace8a9a6`（total_ms 4000、name 測試）
- 證明命令投喂／查詢路徑通；目前板上是兩個測試條目（cache），不是正式預設。

**未做**：正式 default mode 清單／種子資產、host `modecat_test`、
WebMaster 投喂 UI、master 自動轉發。


### 7.773 2026-12-11（Control panel 藍色選定框／模式文字方格）

**用家回報**：control_panel 多了一個藍色選定框（不需要）；文字全部方格。

- **藍色框**：`focus_apply()` 對 control_panel 的 generic nav（mode_prev／mode_cur／
  mode_next／bright_sl）畫 theme primary 藍色 outline；CP 另外有自己綠色
  `cp_frame`，所以兩個框疊住。
  - 加 `s_cp_page`：CP page build 時 generic focus 只清 outline、不再畫；
  - 再把 `control_panel.json` 的 `nav` 清空（CP 用 `cp_rotary`／`cp_confirm`，
    唔需要 generic nav），保證冇第二個框。
- **文字方格**：CP 的 mode 名 label（`mode_prev`／`mode_cur`／`mode_next`）同
  timer chip 原本用 `numS`／`numM`（Montserrat 數字／拉丁字型）；模式目錄
  name 可以係中文（例如 `測試`／`彩虹`），所以全部變方格。
  - 四個 label 改 `font:"zh"`（zh_hant_16 有 ASCII＋CJK；`ui_spec check` PASS）。
- 真機 CP-F 0x9830（WebMaster OTA 31.59s）：
  `page=control_panel`、`font=embed/embed`、`nav=0`、`errors=0`、`draws=32`。
- 注意：換韌體清 /data，之前兩個 test feed mode 已清走；要再測中文 mode 名
  可以再用 `0x3102`／`0x3108` 投喂。


### 7.774 2026-12-11（模式投喂後檔案列表／CP 時間／亮度綁定）

**用家回報**：feed 後檔案列表冇更新；時間唔正確；亮度應該綁燈效，唔係螢幕。

1. **檔案列表**：WebMaster `/api/cmd` 對 `0x3102`／`0x3108` 的 timeout
   （投喂冇 ACK）原本直接 504。現在 timeout 後照叫一次 `files.scan()`，
   令 `/cache/modes.ncst` 出現在 manifest；回 `{ok:true,feed:true}`。
   實測 feed 後 manifest 有 `/cache/modes.ncst`。
2. **CP 時間**：`cp_update_timer()` 原本 `nc_px_paint_steps_played == NULL`
   就 return；CP-F 冇 pixel 管線，timer 永遠停在 page JSON 的 00:30。
   現在 fallback 去模式目錄：用 `s_cp_cursor` 所選 mode 的 `steps` × interval
   顯示總長／滿 bar；實測 4000 ms 極光顯示 **00:04**（log：步 0/200 ×20、
   mode 257 極光、state 0、bar 276/276）。
3. **亮度**：CP slider 由 `disp.brightness`＋`brightness.set`（螢幕背光）改為
   `pixel.brightness`＋`pixel.brightness.set`（0..31 燈效刻度）：
   - `nc_ui_data.c` 新 provider／action；有 pixel engine 時
     `nc_px_engine_set_gain(pct×255/100)`；
   - `control_panel.json` bright_sl bind／on_change 改燈效；
   - 實測 action log `pixel.brightness.set → 10/31`；本 CP-F build 冇 pixel
     engine（weak NULL），所以只更新 UI state、唔會再改螢幕背光。
- 驗證：ModeTest/production/bare 建置 OK；host 41/41；ui_spec PASS；baseline 更新。
- 未做：遠端 LED 亮度命令（如果控制面板要控制另一塊燈板，要另定單播路徑）。


### 7.775 2026-12-11（計時卡 chip 只顯示狀態，不重複 mode 名）

**用家指正**：計時卡再顯示 mode 名會同上面的模式卡重複。

- `cp_update_timer()` 的 chip 由「播放中的 mode 名」改成純狀態：
  `待機`／`倒數中`／`計時中`／`暫停`／`停止`。
- 時間／進度條不變；模式名只在模式卡顯示。
- 真機 CP-F 0x9830（WebMaster OTA 30.83s）：
  feed 4 個模式後 CP timer log `00:04 ... mode 257 待機`（唔再係「極光」）；
  timer 仍正確顯示 4000 ms → 00:04。
- 驗證：ModeTest/production/bare 建置 OK；host 41/41。


### 7.776 2026-12-11（/pixel/modes JSON 開機＋每 2 秒標準 watcher）

**用家指正**：以為掃描 mode JSON 係開機標準任務；實際上之前只有 pixel 任務
`nc_px_layer_load_all()` 成功才 `set_local()`，CP-F 冇 pixel 任務 → 永遠唔掃。

- `sys/mode/nc_mode_catalog.c` 新增獨立 local watcher：
  - 開機 `nc_mode_catalog_boot()` 完成 cache load 後掃一次 `/data/pixel/modes/*.json`；
  - `nc_mode_catalog_tick()` 每 2 s 檢查 dir fingerprint（檔名／size／mtime），
    有變才重掃；
  - parse `id`／`name`／`maxF`／`index`，`steps` 先用 `maxF` 暫代；
  - 有檔 → `set_local()`（source=local，覆蓋 remote feed）；
  - 檔案刪光且之前係 local → `clear()`（source=none），唔會鎖死 remote feed；
  - `feed_accept()` 只在 source=local 且 count>0 時拒絕，local 空目錄仍可 feed。
- 依賴：sys/mode 加 `espressif__cjson`；host `modecat_test` 用
  `-DNC_MODE_NO_LOCAL_SCAN` 專注 cache 語義（watcher 真機驗證）。
- 真機 CP-F 0x9830（WebMaster OTA 31.17s）：
  - 上傳 `/pixel/modes/lab.json`（id 9）→ 3 s 內 `0x3101` 回 `01 01 09 01`（0x0109）；
  - 刪檔 → 回 `01 00`（0 筆，source=none）；
  - 再 feed 4 個模式 → `01 04 01 01 02 01 03 01 04 01`（4 筆）。
- 驗證：ModeTest/production/bare 建置 OK；host 41/41；ui_spec PASS。


### 7.777 2026-12-11（更新開機流程圖：B01–B11 × State manager 資料層）

**用家要求**：之前畫過的開機圖更新一下，讓我看現在的開機流程。

- `tools/boot_diagram.py` 重寫（仍然單一來源產生 SVG）：
  - 左：B01–B11 系統階段（準備／能力／硬體／記憶體／任務／通道／收尾）；
  - 右：資料層 S1–S3
    - **S1 State manager**：load state、掃 FAT metadata（path／kind／size／mtime）、
      file index＋gen、local mode watcher；不讀 payload／不 hash／不 parse；
    - **S2 JSON domains**：config／UI／pixel／mode 自己 parse／validate；parsed cache
      由 domain 決定，source token 統一（path／size／mtime 或 dir gen）；
    - **S3 `.nce`／`.nct`**：state manager 只 index；effect／task manager 拿 path，
      load 時自己驗 CRC／ABI；runtime handle 留在 manager table；
    - **Write-back／cache 邊界**：權威 state 由 state manager commit；resource 檔由
      file action／task manager 寫入後 notify；cache 由 domain 寫、可重建。
  - 明確標註：S1–S3 不是獨立 boot stage，是 B02／B08 內發生的資料工作。
- 輸出：
  - `docs/00_pm/boot.svg`（1800×1480）
  - `docs/assets/boot-flow-2026-12-11.png`（1800×1480，方便直接看）
- `docs/00_pm/README.md` 更新圖表描述。
- 無 firmware 改動。
