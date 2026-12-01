# 線路擁有權（TX／RX／半雙工 echo）—— 2026-11-30 定案

> **為什麼有這份**：2026-11-30 一日之內，UART TX 先加 200 ms bounded wait、再改
> 「環滿即丟」，跟住又發現 check-then-write race；同一條線的 echo 表亦被發現在
> `parser_dispatch()` 跨核共享。兩次都係「頭痛醫頭」。呢份把**原則**寫死，
> 避免下次再喺 transport 加時間常數、或者喺 protocol 層補 transport 的洞。
>
> **狀態**：設計定案；**已實作 owner-core TX task＋queue**（2026-11-30 §7.520）；
> **轉寄 staging 已實作**（2026-12-01，見 §6：開機按路由表決定，PSRAM 4 格）。
> 實作按 §5 遷移，唔好再改方向。

## 0. 原則：框架自然保護，唔好逐個場景補

- **唔好為「轉寄」「本機回覆」「某個 task」加 special case**：所有 TX 經同一條
  link TX 路徑、所有 RX 經同一條 link RX 入口；owner 同 queue 自然保證
  一次一幀、FIFO、唔交錯。
- **Echo 偵測係 TX 路徑的副產品**（所有 TX 都記錄），唔需要判斷「這幀是轉寄
  還是回覆」。有 single outstanding 都唔需要硬編「1 格」——表大小係實作參數。
- **Queue 深度、表大小係參數**，唔好用協議假設去 hardcode；協議（等回覆／
  router 防環）係上層責任。
- **唔用 timer／poll 補**：owner task 等 queue 係 RTOS 自然 block/wake，
  唔係定時回來看。
- **Special case 係 smell**：如果發現要為某來源／某命令加分支，先返去檢查
  ownership／data flow 係咪已經錯位。

## 1. 一句話

**一條線 = 一個 owner（task／core）；TX 同 RX 都經它；其他 task 只可以 enqueue。**
Transport 唔准用「等／時間常數」補上層過度發送；overload 要喺邊界**明示**。

## 2. 為什麼要 echo 記錄（D6 的正解）

**唔係**因為兩個 task 同時發送（呢個用 single owner／queue 解決）。
**係因為半雙工線的物理事實**：TX 同 RX 接同一條線（或同一支腳 open-drain）時，
我們送出的每一個 byte 都會由自己的 RX 收回來。

- 全雙工（TX／RX 分開）或 RS485 有 DE 方向控制 → **唔需要 echo 表**（`links[].echo=0`）。
- 單線 open-drain（本 lab AO3400）：TX 一出，RX 就見到同一幀。如果照樣交去
  parser，會出現：
  1. 自己轉寄出去的廣播被自己再執行一次；
  2. 主機看到自己的 request 被 echo 回來；
  3. 本機回覆的回音被當成新幀（現時表只記轉寄幀，回覆唔記）。
  正解唔係「為回覆加一條路徑」，而係**所有 TX 都經同一條 link TX 路徑**，
  表自然覆蓋；唔需要區分轉寄／回覆。
- 記錄 fingerprint（長度＋尾 CRC）係**冇時間常數**的認法：唔使等、唔使 poll，
  呢點符合「唔好一大堆等待」的要求；但佢**必須由線的 owner 私有**，
  唔可以擺喺 `parser_dispatch()` 俾兩個核同時摸。

**正確位置**：link 的 RX 入口（owner 內部）過濾，parser 只收「真係外來」的幀。
`parser_dispatch()` 查 echo 表係**臨時層級錯置**（protocol 唔應該知 transport 的
半雙工細節）。

## 2.5 半雙工協議契約（wire 一次一幀；queue 係實作；router 自己守規矩）

用家定案（2026-11-30，第二次修正）：

- **Wire 上同一時間只可以有一幀**（一個 TX 進行中）。Code 可以用**有界 queue**
  排隊，令指令一幀一幀、FIFO、唔會 byte 交錯／混淆。**Queue 係允許的實作，
  唔係協議錯誤**。
- Protocol 理想：master 發一幀 → 等 reply／查 status → 才發下一個；slave 只回覆；
  bridge 等 forwarded transaction 完成。呢個係**上層（master／router）責任**；
  transport 唔應該用 deep queue 或時間常數去 enforce。
- Queue 滿 → **明示** drop／錯誤（唔准靜默、唔准 block）；由 router 決定
  重試／丟。Queue 有界（例如 4–8 幀；半雙工可以細啲，1–4）。
- **Mutex／owner 只保證「唔同時寫」，queue 保證「一幀一幀」**；但 queue 唔等於
  「可以無視協議」：router 自己唔好寫到成環／重複轉寄／無限灌。呢啲係**上層
  bug／用家責任**，唔應該由 transport 加等待／時間常數去補。
- 全雙工 link 唔受 single-frame 限制。

## 3. 為什麼唔用時間常數（D7 的正解）

`uart_write_bytes()` 的語義：ring 夠位就 copy 即返回；唔夠位就**等**到整幀入 ring
（19200／4 KB ≈ 2 s）。如果上層（router／forward）生產快過線路，會出現：

- 加 200 ms bounded wait：只係把 overload 變成「等 200 ms 再 drop」，
  decode 仍然被拖住；200 ms 亦只係估。
- 改「環滿即丟」：方向正確，但 `uart_get_tx_buffer_free_size()` 同
  `uart_write_bytes()` 之間仍然係 check-then-write；兩個 writer 可以同時過check，
  第二個照樣 block。**根因係多個 writer＋上層冇 backpressure，唔係缺一個 timeout。**
- 正解：**每線一個 owner＋有界 queue（4–8；半雙工可 1–4）＋一次一幀**。
  Producer 只 enqueue（非阻塞）；owner 逐幀落 driver，因為只有一個 writer，
  free-size check＋write 係安全的；queue 滿 → 回 `ESP_ERR_NO_MEM`，
  由**上層**決定 drop／重試／等回覆，並且計數。全程冇 wait、冇 poll、冇時間常數。
  Queue 只保證一幀一幀，唔保證 protocol 的「等回覆」——後者係 router／master 責任。
- **上層責任**：router／forward 見到 send 失敗要計 drop、必要時對來源施加
  backpressure（例如減慢轉寄、丟舊幀），唔可以「照灌」等 transport 自己死。
  Router 自己要防環／防重複轉寄／防無限灌——呢啲係上層設計責任，唔係 transport 用
  等待補。

## 4. 現況 vs 目標

| 項目 | 現況（2026-11-30） | 目標 |
|---|---|---|
| UART TX | 回覆＋轉寄已統一經 link（`uart_link_send_bus`）；echo 線有 link mutex（check+write 序列化）；查詢失敗明示 −1。**未做 queue/backpressure** | 每線 owner；有界 queue；一次一幀；driver 只由 owner call |
| Echo 表 | `nc4_link` 私有＋mutex；`parser_dispatch()` 只 call 通用 `nc4_set_rx_filter()` hook；main 裝 `link_rx_filter` | 表由 link owner 私有；RX 入口過濾；parser 唔查（已達成） |
| 多核 forward | 來源核直接 call `nc4_link_send()`（echo 線有 mutex；未 enqueue） | enqueue 去 owner；唔直接寫（step 2） |
| CDC／TCP | 各自 TX 緩衝；decode core 直接 send | 同一原則（owner queue）；可後做 |
| 失敗語義 | 環滿 drop（計數）；查詢失敗靜默落 blocking | enqueue 失敗回錯誤；查詢失敗回 -1＋log；唔准靜默 |

## 5. 遷移次序（實作時照做）

1. `nc4_link_register()` 加 owner（core 或 task handle）；`nc4_link_send()` 改
   「判斷 owner → enqueue；同一 owner → 直接 write」。Queue 有界（建議 4–8；
   半雙工 1–4），FIFO、一次一幀；滿了回 `ESP_ERR_NO_MEM`。
   Protocol 的「等回覆」由 router／master 守，唔係 queue 的職責。
2. UART link 的 owner task 由 queue 取幀 → `uart_get_tx_buffer_free_size()` →
   夠位才 `uart_write_bytes()`（owner 單一 writer，check 安全）；唔夠位留在 queue
   或明示 drop（policy 寫死）。
3. Echo 表搬入 link owner 的 RX 路徑（`parser_feed` 之前）；`parser_dispatch()`
   移除 `nc4_link_is_echo()`。
4. Router 對 `nc4_link_send()` 失敗計 drop；需要時對來源 backpressure。
5. 測試：兩核同時 forward 同一 UART（0 race、drop 明示）；單線 echo（forwarded
   幀只執行一次）；19200／4 KB flood（冇 WDT、冇 wait）；OTA 經橋。

## 6. 唔准做的事（review checklist）

- 唔准喺 UART／link send path 加 `vTaskDelay`／timeout／poll 去等 ring 有位。
- 唔准用「加大 ring」當 flow control（只會延後爆）。
- 唔准由非 owner 直接 call `nc_uart_drv_write()`／改 echo 表。
- 唔准兩個 writer 同時寫／byte 交錯；queue 要有界＋FIFO，滿了明示。
- 唔准把 queue 當「可以無視協議」：master 要等回覆／查 status；router 要自己
  防環、防重複轉寄、防無限灌（上層責任）。
- 唔准喺 `parser_dispatch()` 或其他 protocol 層處理半雙工 echo。
- 唔准靜默 fallback（查詢 free size 失敗／enqueue 失敗要 log＋計數）。

## 7. 與現有文件的關係

- [tx-path-design.md](tx-path-design.md) §9.2：UART「環滿即丟」係**臨時**；
  最終按本文 owner queue。
- [architecture-audit-2026-11-29.md](architecture-audit-2026-11-29.md) D6／D7：
  判定同 target 以本文為準。
- [core-isolation.md](core-isolation.md) I2：跨核只傳資料；echo 表係 link 私有狀態，
  唔應該跨核共享。

## 8. 實作進度（2026-11-30 晚，step 1）

- ✅ echo 線 per-link mutex：`nc4_link_send()`／`nc4_link_is_echo()` 同一把鎖；
  TX 一次一幀、`echo_q/echo_n` 唔再無鎖跨核。
- ✅ 通用 RX filter hook：`nc4_set_rx_filter()`；parser 唔識 echo；main 裝
  `link_rx_filter`。
- ✅ 所有 UART TX 經 link：bus `.send` → `uart_link_send_bus()` → `nc4_link_send()`；
  回覆同轉寄同一路徑，echo 表自然覆蓋。
- ✅ UART free-size 查詢失敗：`ESP_LOGW`＋−1（唔靜默落 blocking）。
- ✅ 半雙工 TX 鎖改 **非阻塞**：`xSemaphoreTake(..., 0)`；busy 回
  `ESP_ERR_INVALID_STATE`＋`drops++`（協議上第二個送唔應存在），唔 block decode。
- ✅ **step 2：owner TX task＋有界 queue**（2026-12-01）：echo 線
  `nc4_link_set_owner()` 指定 owner core；`nc4_link_set_echo()` 建
  2 格 PSRAM queue＋pin 在 owner 的 task；`nc4_link_send()` 只 enqueue，
  write／echo_record 只由 owner task 做 → **echo_q 唔再跨核**；queue 滿回
  `ESP_ERR_NO_MEM`（明示 backpressure）。owner／queue 建不到才 fallback 鎖。
- ✅ 每條 UART bus 用**自己的 link 名**（`send_arg`）做 reply 路徑，唔再用單一
  global `s_uart_name`；owner 亦按 UART 的 core 設定。
- ⏳ 未做：多 UART **bus 建立迴圈**（現時 ph_channels 仍只建第一條 enabled UART；
  per-ID link 名已通，但未逐條 UART 建 bus）；router 對 queue 滿的 drop／減速；
  queue 深度／echo 表大小參數化。

## 6. 轉寄 staging：開機按路由表申請 PSRAM（2026-12-01 用家定案，已實作）

**問題**：之前刻意用**最小內部 SRAM** 換最快傳送，所以單條線的 buffer 放唔落
完整指令（最大幀 8,205 B）。有轉寄時（`routes[].out` 有非 `decodeN` 的 link），
decode 一旦直接 `nc4_link_send()` 去目的通道，就要等對方 TX 緩衝／被 drop；
來源 parser 環又唔可以即刻放返。

**定案**：**開機時檢查路由表**——只要有轉寄出口，就為每個「轉寄目的 link」在
**PSRAM** 申請一條「放得落完整指令」的 TX queue；接受慢一點、容量充足，
令**來源（decode）同目的地（owner TX task）兩邊唔會互相阻塞**。
如果全部 `out` 都係 `decodeN`（純本地解碼），**完全唔申請**。

**生命週期（2026-12-01 用家指正）**：呢個 staging **一定要分兩段**——
- **安排階段（B01–B10 前半）**：只**準備** queue／buffer／owner core
  （`nc4_link_enable_txq`／`set_echo` 只 allocate，唔建 task）。
- **啟動階段（`nc_task_boot()` 之後）**：`nc4_link_start_txq_all()` 才建 owner
  TX task——同 UART producer 完全一樣嘅理由：安排階段唔應該有 runtime task
  搶 CPU；decode／planner 都未起，任務唔應該見到「未安排完」的狀態。
- 之前就係喺安排階段建 task（prio 3），新 task 即刻 preempt，見到未賦值
  `l->tx_q` → `xQueueReceive(NULL)` assert（真機 boot loop，見 bug 帳目 #17）。
- 可觀察：link JSON 有 `"txq":N`（準備深度）＋`"txrun":0/1`（task 已啟動）。
  真機：安排階段 log「TX queue 準備好…task 等 nc_task_boot 之後」，
  開機完成後 `uart0/usb0` 都係 `txq=4、txrun=1`；純解碼配置兩者都 0。

**實作**（`nc4_link.c`／`main.c`）：
- `nc4_link_enable_txq(name, core)`：為 link 建 owner-core TX task＋有界 queue；
  buffer 先 **PSRAM**、唔夠才 internal；4 格 × `NC4_LINK_FRAME_MAX`（8,208 B）＝
  每條 link 約 **32.8 KB PSRAM**；建不到（記憶體不足）就退回同步寫入（仍然正確）。
- `main.c link_apply_fwd_staging()`：B10 之後掃 `nc4_router_count()/line()/links()`，
  收集所有非 `decodeN` 的 out link（去重），逐條 `nc4_link_enable_txq()`。
  **要在 `link_apply_echo()` 之前**：staging 先建 4 格，echo 只沿用（唔會縮返 2 格）。
- `nc4_link_send()`：只要有 TX queue 就**只 copy＋enqueue**；queue 滿回
  `ESP_ERR_NO_MEM`＋`drops++`（明示 backpressure，decode 唔等）。
- `nc4_link_json()` 加 `"txq":N`（0 = 冇 staging），開機 log 印每條 link 的
  `TX task core X、queue N 格 × B（PSRAM）` 同總結
  「轉寄 staging：N 條 link 有 PSRAM TX queue」。

**真機驗證（2026-12-01，SuperMini、loopback 配置 usb0→[decode0,uart0]、
uart0→[decode0,usb0]）**：
- 開機 log：`uart0`／`usb0` 各 `TX task core 0、queue 4 格 × 8208 B（PSRAM）`；
  「轉寄 staging：2 條 link 有 PSRAM TX queue、0 條冇」。
- 轉寄 8 × 4,109 B：`frames +10、drops 0、echo_drop +6`，冇 reboot。
- 轉寄 40 × 4,109 B（1.9 s）：`frames +39、bytes +152,069、**drops +3**`（queue 滿
  明示 backpressure）、`echo_drop +34`；decode 全程可答指令、冇 WDT。
- 切返純解碼配置：開機 log「路由表冇轉寄出口 → **唔申請 PSRAM**（全部本地解碼）」；
  PSRAM 用量差 ≈ **102 KB**（2 條 link staging＋overhead）。
- 已知小瑕疵：internal loopback 之下第一幀偶爾趕唔切 echo 記錄（`usb0 drops=1`）；
  外部接線有線延遲，正常唔會中。

**未做**：staging 深度／大小的 config 欄（目前 hardcode 4 格；跟 `NC4_LINK_FRAME_MAX`）；
跨核轉寄（`fwd.c0/c1`）同 link staging 兩層的合併（今日並存，功能正確）。

