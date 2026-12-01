# 定時排程（schedule）：`/schedule.json` − 虛擬線 `sched`

> **狀態（2026-12-01 晚）**：**已落地並真機驗證**——`nc_sched_fmt.c`（格式層，host test
> 50 項）、`nc_sched_task.c`（讀檔／快取／1 ms task）、`sched` 虛擬線（main B10 建立）、
> `nc_schedule_bind_bus()`。master 開機 `+5000 ms` 自動廣播 `MODE_SET` 成功，
> 與 Slave B 的起播差 1.3–2.7 ms。未做：主機端查詢指令、firmware 內建重發、
> `/data/schedule_trace.log`。

## 1. 為什麼要有它

用家的核心計劃：**master 開機約 5 秒後廣播一次 `MODE_SET`**，之後唔再寫，只觀察。
現時所有動作都係「主機經 USB／NC4 送入嚟」── 一拔線就冇人按掣。排程係「裝置自己
按時間軸發指令」，即係把主機的一個動作搬到裝置開機流程裡面。

參考實作：`mp_Net-Core` 的 `slave/tasks/schedule.py`（用家指定）。我們抄它的三個決定：

1. **檔案就是註冊表**：冇 config 開關；`/schedule.json` 存在就開始，唔存在就
   （第一次）自動產生空範本。
2. **只注入自己的解碼鏈**：排程唔直接寫 transport，出口一律由路由表決定。
3. **發送記錄要留檔**：USB log 串流唔可靠，`/data/schedule_trace.log` 係證據。

## 2. 檔案格式（`/data/schedule.json`）

```json
{
  "repeat": 0,
  "schedule": [
    { "ms": 5000, "addr": "0xFFFF",
      "cmds": { "cmd": "0x3105", "payload": "01 14 00 00 FF" } }
  ]
}
```

| 欄位 | 意思 |
|---|---|
| `repeat` | `0` = 播完一次（預設）；`-1` = 無限循環；`N` = 循環 N 次 |
| `ms` | 由**排程任務啟動**起算的毫秒（唔係開機後的第幾 ms；兩者差 boot 時間） |
| `addr` | 目標 cID；`0xFFFF` = 廣播（預設） |
| `cmds` | 一筆 `{cmd, payload}`、多筆陣列、或 raw hex 整幀字串 |

`payload` 的欄位定義跟 `slave/schema/*.json`，例：`0x3105 MODE_SET` =
`type(u8) id(u8) delay(u16 LE) brightness(u8)`。

**為什麼只支援相對 ms、唔支援 cron**：排程的用途是「開機後某刻做一次」的
開機序列；重複的週期任務應該寫成 loop 或者由主機做，唔應該喺檔案裡做日曆。

## 3. 注入路徑：虛擬線 `sched`

mp 版有一條 `vBus`（`CircuitBus(None)`，註冊入 `bus_sources`），排程寫入它的
`rx_hub`，由 `BusDecodeTask` 當普通來源消費，再交 Router 決定出口。我們冇 vBus，
對應做法係同一形狀：

```
schedule task ──push 整幀──► nc4_bus("sched") ──► decodeN（本地執行）
                                        └──► routes[].out 的 link（轉寄）
```

- `sched` 係 **PUSH bus、冇 transport**（producer = schedule task，consumer =
  服務它的 decode 任務）。佢同 USB／UART／ESPNOW 一樣係 `nc4_bus_add()` 登記。
- 路由表加一列：`{ "in": "sched", "out": ["decode0", "ESPNOW"] }`。
  `router_from_cfg()` 要放行 `sched`（同 `nctx`／`outbound` 一樣屬 pseudo-source），
  否則開機時會被當成「不存在或未啟用」跳過。
- 好處：廣播政策、ADDR 過濾、echo 抑制、轉寄統計**全部沿用**現有路徑，
  排程唔會變成第二套規則。

## 4. 快取：`NCSCHED`（`/data/cache/schedule.ncc`）

用家指定（2026-12-01）：「json 的壓縮快存方法，用最小的體積來儲存；開機先掃描，
文件冇更新就直接用快存，放進 PSRAM 需要時讀取。」

做法同 `state.ncst`／`<key>.ncc` 完全一致：

1. 開機 `stat("/data/schedule.json")` → `(size, mtime)`。
2. 同 cache header 的 `(src_size, src_mtime)` 對得上 → **直接用 cache**（放 PSRAM）。
3. 對唔上（改過／冇 cache／壞／版本唔夾）→ parse JSON → 重新 encode → 原子寫
   （tmp → rename；舊檔留 `.bak`）。壞 cache **唔會靜默生效**：CRC 或結構唔對就重建。

格式（詳見 `firmware/components/tasks/schedule/include/nc_sched_fmt.h`）：

| 區 | 大細 | 內容 |
|---|---|---|
| header | 32 B | `magic[8]="NCSCHED\0"`、`ver u16`、`n u16`、`repeat i16`、`rsv u16`、`src_size u32`、`src_mtime u32`、`frames_len u32`、`crc u32` |
| item 表 | 8 B × n | `ms u32`、`off u16`、`len u16`（off 順序遞增，相對 frames 起點） |
| frames | `frames_len` | 每一筆**已 pack 好的完整 NC4 幀**（SOF…CRC） |

**為什麼存完整幀而唔係 cmd／payload**：runtime 只係 push 一串 bytes，CRC、
endianness、hex 解析全部喺建 cache 時做完；cache 亦係最小體積（索引 8 B ＋ 幀）。

## 5. 可觀察

- 開機 log：`schedule：cache hit/miss（n 筆、repeat、第一筆 ms）`；
  miss 時印重建原因（檔案改過／冇 cache／CRC 錯／ver 唔夾）。
- `status sched`（`NC_PROVIDE_JSON`）：armed 筆數、repeat、已送幾筆、跳過幾筆、
  cache 狀態、bus push 失敗次數。
- `/data/schedule_trace.log`：每次發送一行（`+5000ms → 0xFFFF cmd=0x3105 5B`）。

## 6. 邊界與未決

- v1 **一筆只送一幀**；同一個 `ms` 寫兩筆就可以背靠背送兩幀。
- **廣播冇 ACK**：ESP-NOW 的 FF 幀冇重傳，實測會漏（master 執行、Slave A 冇收到）。
  Workaround：同一個 `MODE_SET` 喺 `+5000／+5060／+5120 ms` 連發三次（實測 master 與
  Slave B 起播差 1.3–2.7 ms）。係唔係由 firmware 內建 retry 仍未定。
- 排程觸發精度：loop 1 ms tick，實測 `+5000 ms` 的項目喺 task 起動後 **5417 ms** 才
  `MODE_SET`（`mode_request` 的 `start` 時間戳）—— 包含 cache 載入同 task 排班，
  **ms 係由 task start 起算，唔係由開機起算**。
- 未做：主機工具讀寫排程（`tools/nc4.py sched`）、`status sched.status` 的 CLI 查詢、
  `/data/schedule_trace.log`、`ms` 支援絕對（開機後 N ms）。
- 唔做：cron／日曆、跨裝置同步排程（要用共同時鐘，屬 Phase 3）。
