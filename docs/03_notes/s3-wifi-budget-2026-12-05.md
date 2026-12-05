# S3 緩衝節省 → Wi-Fi 可行性 → 性能實測（2026-12-05）

> 目的：把「S3 開 Wi-Fi 唔夠 RAM」這件事一次講清楚，並記錄本輪做的兩個改動
> （`nc_hw` 動態化、net-lines Wi-Fi runtime 閘）與之後量到的 Wi-Fi／PSRAM 數字。
> 所有數字除另外註明，都係**同一塊板**：ESP32-S3-N16R8（16 MB flash／8 MB **octal**
> PSRAM、MAC `d8:85:ac:d4:2b:4c`）、IDF **v6.1.1**、release 映像（`--tests` 另有註明）。

---

## 0. 一句話

- `nc_hw` 資源表由固定 32 格 ×552 B 改成「一個 owner 一個 node」＋ claim 表開機倍增／B08 收縮：
  **`.bss` −21,232 B**、上板 `h_int` **+20,996 B**。
- Wi-Fi 在 S3 上**可以**跑：連線後內部 heap 仍有 **~101 KB**；NC4 over Wi-Fi TCP RTT p50 **7.5 ms**。
- 但 Wi-Fi 總成本 **~147 KB**（靜態 58.8＋runtime 88.7），21 KB 只抵 14%；pixel build 仍然要再砍 buffer。

---

## 1. 改動一：`nc_hw` 有幾多用幾多

舊版：`hw_res_t s_res[32]`（552 B/格 = 1+3+24+4+4+4+**512 snapshot**）、`hw_claim_t s_claim[64]`
（56 B = 4+24+24+4）→ 21,248 B 靜態，但全機只有 **1 個** resource（`gpio`）註冊、
snapshot 只有 57 B。

新版（`firmware/components/sys/hw/nc_hw.c`）：

| 東西 | 形狀 |
|---|---|
| resource | 一個 owner 一個 node（`heap_caps_calloc`，32 B）＋ `2 × snap_max`（register 時宣告） |
| claim | 開機 claim 期間按需倍增（8→16→…），`nc_hw_freeze()`（B08 之後）收縮到實際條數並關閘 |
| 名字 | 只存 `const char *`（字面量／config 擁有的字串）；API 註解寫死契約 |
| 遲來的 register／claim | `freeze` 之後大聲拒絕（`ESP_ERR_INVALID_STATE`），因為「加減＝改 config ＋重啟」 |

API：`nc_hw_init(size_t claim_cap)`、`nc_hw_register(name, snap_max)`、`nc_hw_freeze()`。

### 量測（N16R8 release，同一 uptime 4 s）

| | 改前 | 改後 | 差 |
|---|---:|---:|---:|
| `.bss`（N16R8 build） | 95,344 | **74,112** | **−21,232** |
| `.bss`（SuperMini Textkit build） | 110,176 | **88,944** | **−21,232** |
| app bin | 738,528 | 739,808 | +1,280 |
| 上板 `h_int` | 227,907 | **248,903** | **+20,996** |

Runtime 實付 ≈ 236 B（gpio node 32 B ＋ snapshot 2×57 B ＋ allocator overhead；此板 claims=0，
freeze 時整條表 free 走）。`tools/hosttest/run_all.sh` 全綠。

---

## 2. 改動二：net-lines 的 Wi-Fi **runtime** 閘

舊版只擋「`CONFIG_NETCORE_WIFI=n`」；如果 Wi-Fi 編進映像但 `network.json wifi.enable=0`
（或 init 失敗），`nc_net_lines_start()` 照樣 `bind`／`httpd_start`，但 `esp_netif`／lwIP
從未初始化 → `tcpip_send_msg_wait_sem: Invalid mbox` assert → boot loop。

新增 `nc_net_lines_wifi_ready(bool)`（main 在 `nc_wifi_boot()` 之後用 `nc_wifi_used()` 設定）；
`start` 時 `iface=wifi` 但未 ready → 跳過並 log。上板：`enable=0` → `wifi.state=off_config`、
`h_int 190,091`、`rst=3`、**冇 boot loop**。

---

## 3. Wi-Fi 在 S3 的成本（N16R8 release，`--wifi`）

| 狀態 | `h_int` | 差 |
|---|---:|---:|
| 無 Wi-Fi 映像 | 248,903 | — |
| Wi-Fi 編入、`enable=0` | **190,091** | −58,812（靜態） |
| Wi-Fi 連線、閒置 | **101,415–101,687** | −88,676（runtime） |

- 連線：`MT3600BE`、ch6、40 MHz、WPA2、IP `192.168.8.194`、RSSI −7～−29 dBm。
- 映像 1,255,040 B（+515,232）、分區剩 70%；`.bss 93,088`、`.data 47,047`、`.iram0.text 87,035`。
- runtime 88.7 KB 主要是：static RX DMA 10×1,600＝16,000（internal 必須）、dynamic RX/TX pool、
  `wifi`／`tcpip`／`sys_evt`／`wifi_mgr` 任務、lwIP／WPA。
- `status rt`：`wifi_mgr` HWM 4,308、`tcpip` 1,956、`sys_evt` 1,600（皆 running）。

---

## 4. 緩衝放哪裡（`status mem`，release+wifi）

| buffer | where | bytes |
|---|---|---:|
| `wifi_tcp1.slots`＋`.rx` | **P**（`0x3C12…`） | 16,410 ＋ 16,410 |
| `wifi_tcp2.slots`＋`.rx` | **P** | 16,410 ＋ 16,410 |
| `wifi_udp0.slots`＋`.rx` | **P** | 8,205 ＋ 8,205 |
| `nc4.reply0/1` | **P** | 2,615 ×2 |
| `usb.rx` | S | 4,128 |
| `uart.rx`／`uart0.slots`／`nctx` | S | 1,024／1,024／1,280 |

即：**Wi-Fi 三條線的 82,050 B 全部已在 PSRAM**；internal 只剩 7,456 B（USB／UART／nctx）。

---

## 5. 緩衝縮細實驗（同一批 config，只改 rx）

`wifi_tcp1/2`：`region 4,128／slot_size 2,048／slots 2`；`wifi_udp0`：`2,048／1,024／1`。

| | 原本 32.8 KB/線 | 縮細 |
|---|---:|---:|
| `status mem` buf total | 94,736 B | **32,206 B**（−62,530，全 PSRAM） |
| TCP RTT ×100 p50 | 7.54 ms | **7.16 ms**（p95 17.33／max 21.22） |
| 1 KB 幀 bulk | 158 fps | **207 fps** |
| `slot_full` | — | 196 |
| `h_int` | 101,575 | 101,575（不變，因為係 PSRAM） |

結論：預設 32.8 KB/線對 NC4 命令流量嚴重過大；4 KB region＋2×2 KB slot 已夠。
（8 KB 幀要 ≥8 KB slot；ring 必須 ≥ 一幀＋slot。）

---

## 6. SRAM vs PSRAM（只把 `wifi_tcp1` 設 `mem:"sram"`）

| | PSRAM | internal SRAM |
|---|---:|---:|
| TCP RTT ×100 p50 | 7.16 ms | **7.23 ms**（p95 17.92／max 20.35） |
| 1 KB 幀 bulk | 207 fps | **245 fps（+18%）** |
| 成本 | 0 | `h_int` 101,575 → **93,091**（−8,484） |

延遲主要由 Wi-Fi 空中時間／排程／decode 主導；SRAM 只對 bulk 有 ~18% 幫助，代價係 8.2 KB internal。
**預設 PSRAM 合理**，只有極熱的單一條線才值得指定 `sram`。

---

## 7. PSRAM 頻寬實測（`0xF01C MEM_BENCH`／`0xF01D TILE_BENCH`）

> 量測方法：`--tests --tests-ids=0,1 --no-wifi`（冇 Wi-Fi 才有 170 KB 內部 RAM 做 64 KB scratch）。
> 32 KB internal scratch；PSRAM 256 KB／1 MB／2 MB 三組結果一致。

| 測試 | internal | **PSRAM** |
|---|---:|---:|
| memset | 755–762 MB/s | **34 MB/s** |
| sequential read | 79 MB/s | **40 MB/s** |
| memcpy | 375–378 MB/s | **22 MB/s** |
| 整幀 streaming（40 KB） | — | **13 MB/s**（2,993 µs） |
| 8 KB 分塊 | — | **17 MB/s**（2,326 µs） |
| msync（C2M） | — | 0.48–0.49 ms／次（數字偏快，疑只 flush 部分髒線；pixel 預算請用 86.8 KB→1.16 ms≈75 MB/s 的舊實測） |

硬件上限：octal 80 MHz DDR ＝ 8 bit×80 MHz×2 ＝ **160 MB/s raw**；實測可持續 22–40 MB/s（raw 的 14–25%）。
PSRAM 同 flash 共用 MSPI，code I-cache miss 亦會爭同一條 bus。

### PSRAM 預算（用 22 MB/s copy）

| 場景 | 每幀 PSRAM | fps | MB/s | 佔比 |
|---|---:|---:|---:|---:|
| Wi-Fi NC4（245 fps×1 KB） | ~2 KB | 245 | 0.5 | 2% |
| 2,400 px 燈（16×150） | ~84 KB | 50 | 4.2 | 19% |
| 9,600 px 燈（16×600） | ~337 KB | 33 | 11.1 | 50% |
| 9,600 px 燈 | ~337 KB | 50 | 16.9 | 77% |
| 480×480 RGB565 framebuffer UI | ~920 KB | 30 | 27.6 | **超** |

（燈效每幀：環寫 38.4＋encode 讀 38.4＋packed 寫 86.8＋msync 86.8＋DMA 讀 86.8 ≈ 337 KB。）

---

## 8. 命令路徑 vs 純流量（重要限制）

今日所有 NC4 數字都係**命令路徑**（每幀入 decode），唔係 transport 上限：

| 測試 | 結果 | 性質 |
|---|---|---|
| TCP RTT ×100（STATUS_GET） | p50 **7.54 ms**（6.23／19.28／26.91） | 命令 |
| TCP pipelined ×500 | 500/500、2.554 s → **195.8 req/s** | 命令 |
| 1 KB 幀 bulk | 158→207 fps（**0.16–0.21 MB/s**） | 命令 |
| 4 KB 幀 | 86 fps（**0.34 MB/s**） | 命令 |
| 8 KB 幀 | **0.30–0.35 MB/s** | 命令 |
| 純垃圾流（4 MB 非 NC4 bytes） | **0.11 MB/s**，3.28 MB 後斷線 | parser 掃描 |
| 歷史（repo 11 月，`0xF040`＋TCP batching） | **2.17 MB/s**；WS 7.26；UDP 147–159 KB/s paced | 純流量 |

要量今日這塊板的純流量 → 要 `--tests --tests-ids=0,2`＋`0xF040`，但 tests 映像＋Wi-Fi 會撞死：
lab 的 ESP-NOW boot hook（`lab_boot` → `nc_test_action_espnow_boot`）會再 init Wi-Fi／ESP-NOW，
配 tests 映像 76 KB 靜態 → `h_int` 只剩 **8,027 B**、STA `connected=0`。
（同一個 tests 映像**唔編 Wi-Fi**：`h_int 170,263` → 即係 Wi-Fi＋ESP-NOW 在 tests 映像食 ~162 KB。）
**下一步**：把 espnow boot hook 加閘（例如 `network.json espnow.enable=1` 才 init）再量。

其他坑（已記）：
- `make.py flash` **唔帶 `--tests`** 會靜靜重編成 release 再燒（builder 已有註解警告）；
  `flash` 亦唔接受 `--wifi`／`--no-wifi` → 要 `build --wifi` 之後再 `flash`（sdkconfig 會保留）。
- Wi-Fi 自動重連在重燒後偶爾要再 reboot 一次才連上（`connected=0`，reboot 後 4.5 s 連上）。
- 一次異常：8 KB flood 卡住的連線令 `h_int` 由 101.6 KB 跌到 **44.2 KB 並維持**，重啟才回復；
  之後重跑同一個 flood 冇重現。懷疑 lwIP 為卡住連線持有 pbuf（全域 `TCP_WND=65,535`），待查。

---

## 9. 未解／下一步

1. 純流量：espnow boot hook 加閘 → tests+wifi → `0xF040` 量 TCP／UDP／WS 真吞吐＋掉幀。
2. pixel＋Wi-Fi：要一塊有燈鏈的板（SuperMini）做 A/B（`render_frames`／`fail`／`enc_us`）。
3. Wi-Fi 內部 RAM 五刀：`WIFI_IRAM_OPT/RX_IRAM_OPT` 關（−27 KB 靜態）、static RX 10→6（−6.4 KB）、
   dynamic RX/TX 32→6（峰值 −83 KB）、`TCP_WND/SND_BUF 65,535→8 K`、`SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y`。
4. 44 KB pbuf 異常＋`TCP_WND` 對 S3 是否過大。
5. `docs/03_notes/memory-budget.md` §4.5 的「＋75 KB 一定入映像」已於本輪更正（見該節註）。
