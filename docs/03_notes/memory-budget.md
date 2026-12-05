# 記憶體預算（ESP32-S3）

> **用途**：回答「這個系統一定要用幾多 SRAM、開機之後還剩幾多、同 MicroPython 比係多定少、
> 開 WiFi 會再食幾多」。
> **數字來源**：`firmware/build/esp_net_core.map`（**2026-11-03 重新 build**，ESP-IDF v6.1.0，
> target esp32s3）+ Espressif 官方 Wi-Fi 文件 + 對 Wi-Fi 靜態庫的 `size -A` 實測。
> **不是**在板子上即時量到的 —— 板子目前沒有可用的 console（見 §8）。
> 相關：[decode-routes.md](decode-routes.md) §3（各緩衝在哪）、[task-lifecycle.md](task-lifecycle.md) §3

---

## 1. 先分清三個「RAM」

| 講法 | 是什麼 | S3（N16R8） | 特性 |
|---|---|---|---|
| **內部 SRAM**（= 我講的「內部 RAM」） | die 裡面那塊 | **512 KB**（本 build 可用 334 KB DRAM + 350 KB IRAM） | 快、可 DMA、ISR 一定要用 |
| **PSRAM** | 板外那顆，經 SPI/cache | **8 MB** | 慢、**不可 DMA**、當 heap 用 |
| Flash | 程式與常數 | 16 MB | 唯讀（除非 OTA） |

> 注意：512 KB 是**總量**，不是全部給應用。IDF 會先拿走 cache、ROM 保留、bootloader 等，
> 本 build 實際可用的 DRAM 段只有 **334 KB**。

---

## 2. S3 實測（map 檔）

| 段 | 大小 | 說明 |
|---|---|---|
| `dram0_0_seg`（可用 DRAM） | **341,760 B**（333.8 KB，`0x53700`） | 靜態 + heap |
| ├ `.dram0.dummy` | 42,496 B | IDF 保留（不是我們的） |
| ├ `.dram0.data` | 23,543 B | 有初始值的全域 |
| └ `.dram0.bss` | 42,424 B | 零初始化全域（我們的緩衝多數在這） |
| **靜態合計** | **108,463 B（105.9 KB）** | 佔 DRAM 段 31.7% |
| **開機可用 heap** | **233,296 B（227.8 KB）** | 68.3% |
| `iram0_0_seg` | 358,144 B（349.8 KB，`0x57700`） | 指令用，不是 heap |
| └ 已用（vectors 1,028 + text 57,703） | 58,731 B（57.4 KB） | 16.4% |
| Flash `.text` + `.rodata` | 324,440 B（316.8 KB） | 程式碼與常數 |
| 燒錄 bin | 408,256 B（398.7 KB） | 含內嵌預置 JSON 與對齊填充 |

**一句話：S3 build 開機時靜態用 105.9 KB，剩 227.8 KB heap。**

> **2026-11-03 一天之內省了 19,120 B（18.7 KB）**，全部來自清掉 handler 的 static 緩衝：
> `reply_json` 的 2,102 B ＋ status/bus 那 8,864 B ＋ file_action 的 `s_tx[8,205]` 與 `buf[2,048]`。
> 做法一律是「砌入回覆幀（棧）或用 heap」，所以**兩個 decoder 同時回覆不會再撞**。
> 詳見 [status.md](../00_pm/status.md) §7.1 的 A 與 Q–S。

---

## 3. 靜態佔用的主要項目（`nm -S --size-sort` 實測）

| 符號 | 大小 | 屬於 | 可以減嗎 |
|---|---|---|---|
| `_cdcd_itf` | 12,532 | **tinyusb** CDC 介面結構 | ⚠️ 要 USB 就要 |
| `payload$3` | 8,192 | tx_bench 測試填充塊 | ✅ 只有跑 `0xF007` 才用 |
| `s_slots` | 7,680 | task manager 20 個 slot | ⚠️ 20 × 384 B，可以減 slot 數 |
| `s_entries` | 2,304 | 檔案表（`/data` 快取） | ⚠️ |
| `s_mods` | 2,016 | NCM 模組實例表 | ⚠️ |
| `s_buses` | 1,984 | nc4 8 條 bus | ⚠️ |
| `s_provs` | 960 | provides 註冊表 | ⚠️ |
| `ledger$10` / `pj$11` | 900 / 700 | **只在 `app_main` 印一次 log** | ✅ 開機用完即棄 |
| `pxReadyTasksLists` / `_mscd_epbuf` / `port_IntStack` … | IDF / FreeRTOS | 不是我們的 |

> **最大的一塊不是我們的**：tinyusb（CDC + MSC）合計 21.2 KB（`_cdcd_itf` 12,532 ＋
> `_mscd_epbuf` 8,192 ＋ `_cdcd_epbuf` 1,024），比整個 nc4 元件（2,187 B）多十倍。
> 如果哪天要省 SRAM，先問「USB 一定要開嗎」比問「decoder 棧可不可以細」有效得多。
>
> ✅ **handler 的 static 已經清完（2026-11-03）**：`json` / `part` / `plan` / `hubs` / `prov` /
> `buses` / `ws` / `udp` / `tasks` / `st` / `s_tx` / `buf` 全部消失（合計 −19,120 B）。
> 現在回覆一律「砌入呼叫者棧上的回覆幀」或「送出時才 malloc」，所以**兩個 decoder 同時回覆不會互踩**。
> 剩下 `payload`（bench）與 `pj`/`ledger`（開機 log）與併發無關。
>
> ⚠️ **WS / UDP 的 41 KB 不在這張表**：它們在 `components/sys/transport/`，只在 P4 被引用，
> S3 build 的連結器不會把它們拉進來。P4 build 要另外加 ~41 KB BSS。

---

## 4. 執行期佔用（開機後從 heap 拿）

> **2026-11-08 重量**（貼身化之後；逐項依據見 [buffer-tightening.md](buffer-tightening.md)）。
> 舊表把已刪除的 `slow_worker`／`jobs` 與尚未收斂的 6,144 棧都算進去了，已改成實測值。
> 測試任務（`ncm`／`hello`／`probe`）只在 `NC_ENABLE_TESTS=ON` 存在，release 不含。

| 項目 | 大小 | 來源 |
|---|---|---|
| `decode0` + `decode1` 棧 | 2 × 3,072 = 6,144 | `s_nc4_loops`（全 handler 走遍實測 2,232 B/核） |
| `cdc.rx` 棧 | 1,280 | `CDC_RX_TASK_STACK`（實測 936） |
| `uart.rx` 棧 | 1,536 | `nc4_bus_start_producer`（實測 888） |
| `nc_log` 棧 | 2,560 | `nc_log_start`（實測 1,804） |
| main task 棧 | 3,072 | `CONFIG_ESP_MAIN_TASK_STACK_SIZE`（實測 2,120） |
| `usb.rx`（CDC parser） | 4,192 | plan（INTERNAL）—— OTA 的 4 KB chunk |
| `uart.rx`（parser） | 1,024 | plan（INTERNAL） |
| CDC 插槽 | 4 × 256 = 1,024 | heap（零複製收斂） |
| UART 插槽 | 4 × 256 = 1,024 | heap |
| UART driver 環 | RX 1,024 + TX 1,024 | IDF `uart_driver_install` |
| `ncm` / `hello` 棧（測試） | 4,096 / 2,048 | `s_ncm_loops` / `nc_hello` |
| `probe.hub`（測試） | 512 | plan（INTERNAL） |
| idle／timer／ipc | ~6.5 KB | FreeRTOS |
| **合計（release）** | **~24 KB** | |

`ncm.arena` 512 KB 在 **PSRAM**，不佔內部 SRAM；`nc4.reply0/1`（2×2,615 B）也一樣
（`NC_PLAN_CLS_BULK`）。

> **2026-11-17 修正**：上面兩句之前其實**唔成立** —— `main.c` 的 `#if CONFIG_SPIRAM`
> 寫在第一個 `#include` 之前，而 ESP-IDF 6 唔再隱含 `-include sdkconfig.h`，
> `CONFIG_SPIRAM` 被當成 0 → `NC_PLAN_CLS_BULK` 一直等於 `INTERNAL`。回覆幀因此落在
> 內部 RAM；test 映像的 512 KB arena 向內部 RAM 要 → plan fail、ncm 任務唔啟動。
> 修正後（`main.c` 最前面 `#include "sdkconfig.h"`）S3 release 實測：內部 heap
> **174,015 B**（舊映像 169,035），PSRAM 用 5,230 B 放回覆幀。見 status §7.81。

**開機穩定後剩餘（實測 2026-11-08，S3、tests ON）：內部 286 KB、最大連續 208 KB；PSRAM 7.85 MB。**

### WAMR 執行引擎（tests 建置，2026-11-17 實測）

| 項 | 數 |
|---|---|
| flash | 1,224,432 → **~1,315,000 B**（interp＋backend＋模組容器，+92 KB） |
| 內部 heap（boot 後） | **~15 KB**（WAMR runtime 結構／module slot；linear memory 唔喺度） |
| PSRAM | 512 KB arena＋每模組 64 KB linear memory＋WAMR 大 allocation（§7.82：boot 後 PSRAM 7.78 MB 可用） |
| 每個 task 模組 | payload 由 arena 切（test_hello_tasks 259 B）；WAMR instance ≈ 64 KB linear memory（PSRAM） |
| tick 成本 | task_tick＋5 個 native（gpio/print）遠低於 20 ms budget，無 strike |

注意：呢個係 **tests 映像**；release 建置唔會 reference WAMR（`nc_mod_engine.c`
喺 test-only component），所以 release 映像唔會 link 佢（component 仍會 build，但
linker 唔拉）。呢個同 §4.5 WiFi blobs 的「build 咗但唔 link」係同一類行為。
（上列是 11-08 的舊環境。2026-11-17 的 test 映像：內部 ~24 KB、PSRAM 7.85 MB —— test 建置
把測試任務的棧／緩衝都算進內部 RAM，兩者不可直接比。）

---

## 4.5 Wi-Fi 的 blobs：IDF 6 無法從 config 關掉（2026-11-08 實測）

| 事實 | 數字 |
|---|---|
| 乾淨 sdkconfig 的 S3 映像 vs 舊 sdkconfig（WiFi off） | flash **+75 KB**（489 → 567 KB）、內部 RAM **−18 KB**（heap 290,479 → 271,911） |
| 原因 | IDF 6 的 `CONFIG_ESP_WIFI_ENABLED` 是**沒有 prompt** 的符號（S3 `default y`），`esp_wifi` 用 linker fragment 把 `libesp_wifi.a`／`libnet80211.a` **whole-archive** 拉入 |
| 試過但無效 | ① 寫進 `sdkconfig.defaults` → Kconfig 蓋回 y；② 給 `NETCORE_WIFI` 加 `depends` → 只擋 Kconfig、擋不住 IDF 的符號；③ 在 `project()` 前用 CMake normal variable 覆蓋 → 一樣被蓋回 |
| 有效的部分 | `CONFIG_NETCORE_WIFI=n` 仍然保證**不呼叫 `esp_wifi_init`**（runtime heap 0），只是靜態 blobs 在映像裡 |

> 也就是說：**「Wi-Fi 0 B」只對 flash 之外的行為成立，不對 flash／靜態 RAM 成立**。
> 要真的 0 B，只能在 IDF 那一層處理（自訂 component 清單或 patch IDF），不是本專案的 config 能決定。

> **2026-12-05 更正**：上面「無引用都照樣 link 入」在 IDF **v6.1.1**、現行 sdkconfig 下**量不到**——
> `NETCORE_WIFI=n` 的映像 map 裡 `libesp_wifi.a(`／`libnet80211.a(` 成員數＝**0**（`nm` 只剩 ROM
> 絕對符號），即 WiFi code 冇入映像。`CONFIG_ESP_WIFI_ENABLED=y` 仍然存在，但已不再等於「一定 link」。
> 真正要付的成本係 **`CONFIG_NETCORE_WIFI=y` 之後的 +54 KB 靜態**（`.iram0.text +27,228`、
> `.bss +18,976`、`.data +7,792`）。完整實測見
> [`s3-wifi-budget-2026-12-05.md`](s3-wifi-budget-2026-12-05.md) §3。

## 5. 「不可避免」的是幾多

| 分類 | 大小 | 可不可以減 |
|---|---|---|
| IDF 保留（`.dram0.dummy`） | 42.5 KB | ❌ 不可 |
| 我們的全域緩衝（含 tinyusb 21.2 KB） | 42.4 KB | ✅ 部分可以搬去 PSRAM 或改成 plan |
| 任務棧 | 23.5 KB | ✅ 可以減（但要先量 high-water） |
| plan 區（parser / jobs） | ~10 KB | ⚠️ 要收資料就一定要 |
| **合計** | **~118.4 KB** | |

所以「這個系統跑起來」的地板大約 **130–140 KB 內部 SRAM**，其餘 ~170 KB 是餘裕。

---

## 6. 同 MicroPython 比

### 6.1 靜態佔用（同一塊 S3，`idf.py size` 的數字）

| | 我們的固件（本 build） | MicroPython（S3，issue #10049 的 build） |
|---|---|---|
| 靜態 IRAM | **58,731 B**（57.4 KB） | **139,730 B**（136.5 KB） |
| 靜態 DRAM（`.data` + `.bss`，含 IDF 保留） | **108,463 B**（105.9 KB） | **67,137 B**（65.6 KB） |
| 靜態合計 | **167,194 B（163 KB）** | **206,867 B（202 KB）** |
| Flash 映像 | **408,256 B（398.7 KB）** | **1,964,037 B（1.87 MB）** |
| 執行期 | 任務棧 + plan ≈ 40 KB | GC heap 一整個（有 PSRAM 就整個搬去 PSRAM） |

**結論（靜態）**：MicroPython 的靜態佔用比我們多 **~40 KB**，而 flash 是我們的 **4.8 倍**
（1.87 MB vs 398 KB）—— 因為它要帶解譯器 + 一整套 frozen 模組。

> 注意：兩邊 IDF 版本、分區表、有沒有開 PSRAM 都不同，所以「remain」那一欄不可直接比；
> 這裡只比「used」。數字來自使用者的 build 輸出，**不是本地量測**。
>
> 另外 §5 的「地板 ~137.5 KB」是**我們自己用掉的**（不含 IDF 保留的 42.5 KB 與任務棧的算法差異），
> 跟這裡的 163 KB 是兩個不同的切法，不要相加。

### 6.2 為什麼「剩幾多」仍然不能直接比

| | 我們的固件 | MicroPython（S3） |
|---|---|---|
| 執行模型 | 原生 C，編譯期決定 | 位元組碼 + 解譯器 |
| 內部 SRAM 主要用途 | 固定緩衝 + 任務棧（每塊有名字） | 解譯器 + GC heap + WiFi/LWIP |
| heap 形態 | 用完即還，可預測 | 一個大 GC pool，碎片化 |
| PSRAM | 只放 NCM arena（512 KB） | 有 PSRAM 時 **GC heap 整個搬去 PSRAM** |
| 8 MB 板上的 `gc.mem_free()` | — | 約 **7.9 MB**（在 PSRAM，不代表內部 SRAM 餘裕） |

MicroPython 一開機就會向 ESP-IDF 要一大塊 heap 做 GC pool（PSRAM 有的話就從 PSRAM 要），
所以「`gc.mem_free()` 還有 7.9 MB」講的是 PSRAM，不是我們在意的內部 SRAM。

**總結**：靜態我們贏（少 ~20 KB、flash 少 4.8 倍），內部 SRAM 的**可預測性**我們也贏
（每一塊都有名字、可以逐項列出來）；MicroPython 贏的是「寫應用的門檻」與「heap 可以無腦大」。

> 引用：[micropython#10049](https://github.com/micropython/micropython/issues/10049)（S3 的 build 統計）。

---

## 7. 開 WiFi 會多幾多

### 7.1 先講一個容易搞錯的事實：**現在的 image 完全沒有 Wi-Fi**

`sdkconfig` 有 `CONFIG_ESP_WIFI_ENABLED=y`，但**沒有任何元件 `REQUIRES esp_wifi`**，
所以 `libnet80211.a` / `libpp.a` / `libesp_wifi.a` 只是被放在連結命令列上（map 裡只有 `LOAD` 行），
**一個成員都沒有被拉進來**（實測：map 中來自這幾個 archive 的 section 貢獻 = **0**）。

即係 §2 的 124.6 KB 靜態、209.2 KB heap 是**「Wi-Fi 未開」**的數字。
要開 Wi-Fi 是「加」不是「已經包在裡面」。

### 7.2 靜態部分（實測，`size -A` 對 Wi-Fi 靜態庫）

| archive | `.bss` | `.data` |
|---|---|---|
| `libnet80211.a` | 8,111 | 1,042 |
| `libpp.a` | 1,843 | 2,179 |
| `libsmartconfig.a` | 641 | 56 |
| `libesp_wifi.a` | 81 | 480 |
| `libespnow.a` / `libcore.a` / `libwapi.a` / `libesp_coex.a` | 182 | 99 |
| **合計（上限）** | **10,777** | **3,856** |

**靜態上限 14.3 KB**（全部成員加總；實際只會更少，因為連結器只拉用到的成員）。
所以「Wi-Fi 的程式碼與全域變數」本身很便宜 —— 貴的從來不是這個。

### 7.3 執行期部分（官方緩衝等級表）

Espressif 官方 `wifi.rst` 對 **ESP32-S3** 給的緩衝等級表（可用記憶體 = Wi-Fi 初始化後剩幾多）：

| 等級 | 可用記憶體 | 相對最小等級 |
|---|---|---|
| Iperf（極限效能） | 133.9 KB | −139.7 KB |
| **預設** | **183.9 KB** | −89.7 KB |
| 最小 | 273.6 KB | 0 |

即係：**Wi-Fi 協定棧的執行期緩衝（驅動 RX/TX + LWIP 視窗）在預設等級大約食 90–120 KB**，
調到「最小」等級可以壓到 ~50–60 KB，代價是吞吐量大降（TCP 64 → 23 Mbit/s）。

### 7.4 合起來的帳

| | 靜態 | 執行期 | 合計 |
|---|---|---|---|
| 預設等級 | ~14 KB | ~90–120 KB | **~105–135 KB** |
| 最小等級 | ~14 KB | ~50–60 KB | **~65–75 KB** |

對我們的意義：

- 現在剩 ~188 KB → 開 Wi-Fi 預設等級之後大約剩 **53–83 KB**，仍然跑得動，但沒有餘裕再做別的事。
- 開到「最小」等級則剩 **~113–123 KB**，比較像樣。
- 如果同時要 ETH + Wi-Fi，就要把 `TCP_SND_BUF` / `TCP_WND` 調小，並把 WS/UDP 的 41 KB BSS 搬去 PSRAM。
- **要開 Wi-Fi 之前先做兩件事**：把 tinyusb 的 21.2 KB 與 `payload`（bench 的 8 KB）
  搬去 PSRAM 或改成「要用才 allocate」，否則 53 KB 餘裕會被一次大 JSON ＋ 一次 OTA 吃掉。

> 引用：Espressif ESP-IDF `api-guides/wifi.rst`（ESP32-S3 緩衝等級表）；
> 靜態數字為本地對 `components/esp_wifi/lib/esp32s3/*.a` 跑 `size -A` 的實測。

---

## 8. 之後怎麼量到真實數字

板子目前沒有可用 console（COM11 讀不到東西），所以以上是 map 檔 + 官方文件 + 靜態庫實測。要拿到實測：

1. 燒一個有 console 的 build（UART0 GPIO43/44，115200）。
2. 開機 log 應該有 `heap_caps_get_free_size(MALLOC_CAP_INTERNAL)`；
   沒有的話在 `app_main` 尾加一行：
   ```c
   ESP_LOGI(TAG, "heap internal=%u psram=%u",
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
   ```
3. 開 WiFi 前後各印一次，差值就是 §7.3 的實測版。
4. 把數字填回 §2 / §4 的表，並把「估算」字樣刪掉。

### 8.1 這份文件的數字是怎麼產生的（可重現）

```bash
# 在 WSL 內，用 ESP-IDF v6.1.0
. <idf>/export.sh
cd <repo>/firmware
idf.py build
# 段大小
sed -n '/^Memory Configuration/,/^Linker script/p' build/esp_net_core.map
# 符號大小
nm -S --size-sort build/esp_net_core.elf | sort -k2 -r | head -30
# Wi-Fi 靜態庫
xtensa-esp32s3-elf-size -A <idf>/components/esp_wifi/lib/esp32s3/libnet80211.a
```

> 注意：`firmware/build/` 是**跨平台共用**的。Windows 上沒有 IDF，所以 build 一定要在 WSL 做；
> 在 Windows 直接開 `build/` 只會看到上次 WSL build 的殘留。

---

## 9. 2026-11-04 實測更新（S3 ＋ P4）

> 這節取代 §2／§4 的舊數字。量測方式：獨立 build 目錄、`idf.py size`，
> IDF v6.0.3；WSL 的 6.1 可能差 1–2 KB。
> 完整交接見 [../00_pm/handoff-2026-11-04.md](../00_pm/handoff-2026-11-04.md)。

### 9.1 S3（同一個 build 前後對比）

| 指標 | 改前 | 改後 |
|---|---:|---:|
| DIRAM 已用 | 107,721 | **97,929**（Phase 1 後：98,761） |
| DIRAM 剩餘 | 234,039 | **243,831**（Phase 1 後：242,999） |
| `.bss` | 42,288 | 32,496 |
| `.data` | 23,246 | 23,246 |

原因：`payload` 8,192（bench）、`pj` 700、`ledger` 900 移出 `.bss`。

### 9.2 P4

| 指標 | 改後 |
|---|---:|
| DIRAM 已用 | **129,023** |
| DIRAM 剩餘 | **443,345** |
| `.bss` / `.data` | 39,040 / 21,837 |

移出 SRAM：WS `s_rx` 24,576、UDP `s_rx` 16,384、`txbuf` 4,096、`payload` 8,192、
`pj` 700、`ledger` 900 → **54,848 B**（新增 3 個指標 12 B）。

### 9.3 Wi-Fi 兩道閘

| 狀態 | DIRAM 已用 | 剩餘 | flash |
|---|---:|---:|---:|
| 未編入（`CONFIG_NETCORE_WIFI=n`，預設） | 97,929 | **243,831** | 403,232 |
| 編入、`wifi.enable=0` | 146,921 | 194,839 | 952,000 |
| 編入、`wifi.enable=1` | 同上 | 再扣 90–120 KB heap | 同上 |

- 編入但不用：**+48,992 B 靜態 ＋ 548,768 B flash**。
- 因此「只用執行期 `enable`」不足以免費 —— 靜態成本在編譯期就已經付了。

### 9.4 怎麼讀「剩幾多」

同一池記憶體、三個時間點，不是三種 RAM：

```text
DIRAM 總量（P4 572,368 / S3 341,760）
 ├─ 靜態（code in DRAM + .data + .bss）   P4 129,023 / S3 97,929   ← 拿不回來
 └─ heap 上限                              P4 443,345 / S3 243,831
     └─ 開機配置（plan／stack／task／lwIP／httpd）
          └─ 實際剩餘                      P4 ≈ 333 KB / S3 ≈ 185–195 KB
```

- 「還能不能加功能」看 **heap 上限**。
- 「現在真的還剩多少」看**開機帳 log**（`app_main` 尾新增那一行）。
- 「配不配得到一塊大緩衝」看**最大連續塊**（同一行第二個數字）。

### 9.5 仍然在 SRAM 的可回收項

| 項目 | 大小 | 類型 | 備註 |
|---|---:|---|---|
| P4 測試 task（sink×2／src×2） | 24,576 B | runtime | ✅ 已由 `CONFIG_NETCORE_TEST_TASKS` 關閉（預設 n） |
| monitor（每核停滯監控） | 3,072 B | runtime | 新增；`no_epoch`，不影響大循環量測 |
| P4 tinyusb（`_cdcd_itf` ＋ epbuf） | 21,748 B | 靜態 | 由 `nc_store.c` 的 MSC 拉住 |
| `s_slots`（任務表 20 格） | 7,680 B | 靜態 | ❌ 不可縮：10 固定 ＋ 8 `.nct` = 18 |

### 9.6 建置方式（不污染共用 build）

```bash
. ~/esp/esp-idf/export.sh
cd <repo>/firmware
idf.py -B /tmp/nc_build_s3 -DPORT=S3/ESP32-S3-N16R8 -DIDF_TARGET=esp32s3 \
       -DSDKCONFIG=/tmp/nc_sdkconfig_s3 build
idf.py -B /tmp/nc_build_s3 size
```

切換 `CONFIG_NETCORE_WIFI` 之後要 `reconfigure` 一次，否則 include path 可能仍舊。
