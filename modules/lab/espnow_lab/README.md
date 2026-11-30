# ESP-NOW lab 測試台（router + ESP-NOW + NC4 + OTA）

> 用途：用家指示改用 ESP-NOW 代替未接通嘅單線 UART，做「Master 控制 Slave ＋ 經橋
> 更新」驗證。單線 half-duplex 驗證暫時擱置（見 `onewire_ota_lab/`）。

## 1. 前置

| 項目 | 值 |
|---|---|
| 映像 | `ESP32-S3-SuperMini-16lane-espnow` project，`--tests`＋`CONFIG_NETCORE_WIFI=y`（約 1.4 MB，app `5c182803`） |
| 網絡測試指令 | build dir 額外 `cmake -DNC_TEST_IDS=0,2 . && ninja`（make.py 未有 `--tests-ids`）才會有 `0xF02A` ESP-NOW stats |
| 配置 | `onewire_ota_lab/config/espnow-master.json`（0x0001）／`espnow-slave-a/b.json`（0x0011／0x0012）；`hardware-i80-48-no-uart.json`（UART 唔開） |
| link | lab `test_action` 開機 `esp_wifi_init(STA)`＋`esp_now_init()`＋register `ESPNOW` link；config 放佔位 link（kind=uart,index=1,enable=1）令 router 接受 routes |

## 2. Router 設定（真機 0x1105 ROUTE_GET 已驗）

```json
{"set":1,"core0":2,"core1":0,
 "routes":[
   {"line":"usb0",  "core":0, "out":["decode0","ESPNOW"]},
   {"line":"ESPNOW","core":0, "out":["decode0","usb0"]}]}
```

Master 會把 USB 每個幀同時本地執行＋轉去 ESPNOW；ESPNOW 收回嚟嘅幀亦會轉返 usb0
（PC 睇得到 Slave 回覆）。轉寄出口計數實測 `frames +1 / drops 0`。

## 3. ESP-NOW 250 B payload 上限 → OTA／FILE 一定要細 chunk

ESP-NOW 單幀 payload 上限 **250 B**（lab `now_link_write()` 大過 250 直接回 -1）。
NC4 幀 = 9 B header + payload + 4 B CRC，所以：

| 指令 | payload 公式 | 最大 chunk | 建議 |
|---|---|---|---|
| OTA_WRITE（0x2202） | 4（offset）＋chunk | ≤ 233 | **`--chunk 224`** |
| FILE_CHUNK（0x2002） | 4（fid）＋4（offset）＋chunk | ≤ 229 | **`--chunk 224`** |
| STATUS/MODE 等細指令 | — | 天然細過 250 | 不用改 |

> 呢個係「唔使改 firmware  fragmentation」嘅做法：**用細 chunk 令每幀都放得入
> ESP-NOW**。代價係吞吐量低（每幀要一個 RTT），但經橋 OTA 可行。

## 4. 經橋 OTA／更新（PC → Master USB → ESP-NOW → Slave）

```bash
# OTA：推 espnow 映像去 slave（--addr 指定 slave cID，master 會轉寄）
python tools/ota.py --port <MASTER_PORT> --addr 0x0012 --chunk 224 <IMAGE.bin>

# 更新 config／資產：細 chunk FILE，同一個 --addr
python tools/nc4_file.py --port <MASTER_PORT> --addr 0x0012 put --chunk 224 \
  modules/lab/onewire_ota_lab/config/hardware-i80-48-no-uart.json /config/hardware.json
```

## 5. 控制（單播 command，已真機驗過）

```bash
# 逐個 cID 單播 MODE_SET（廣播 0xFFFF 轉寄唔可靠，見 §7）
python modules/lab/espnow_lab/espnow_lab.py sync \
  --port COM15 --slave-port COM17 --addrs 0001,0012 --mode 2 --delay 1500
```

## 6. 真機結果（2026-11-30，master COM15／slave B COM17）

| 項目 | 結果 |
|---|---|
| ESP-NOW init | 兩塊都 `init=1 ch=1`，RSSI 約 -49 dBm |
| 單播轉寄 | ✅ unicast `MODE_SET` id=2 抵達 slave（本地 `MODE_GET elapsed=1272 ms`） |
| scan 經 master | 2/3（0x0011 未接） |
| 同步（逐 cID 單播） | 兩板 elapsed 差 **3 ms**（工具量到 123 ms 係量測次序問題，已改成同一連線背靠背） |
| router | ✅ 0x1105 表正確，轉寄 frames +1／drops 0 |

## 7. 已知問題（未修，下一步）

1. **回覆風暴**：Slave 由 ESP-NOW 收到一個 request 之後，reply path 會 call
   `esp_now_send()` 幾百次（實測 `0xF02A` tx_ok +800，master rx 幾百、queue drop），
   嚴重時 slave reboot。`0xF029` 由 USB context 單發只 +1，所以問題集中喺
   **RX task context → handler reply** 呢條路。
   - 影響：經橋 OTA 嘅 ACK 會被風暴淹沒 → 未修好之前 OTA 唔可靠。
   - 下一步：reply 改 unicast 去「最後 sender MAC」＋ peer 自動登記、同 frame 去重
     （CRC＋時間窗）、TX 限流；再量 `0xF02A` 確認一 request 只一 reply。
2. **廣播（0xFFFF）轉寄唔可靠**：master 本地執行無問題，slave 經常收唔到
   （master 出口計數有 +1，所以唔係 router 表錯）。單播穩定。
3. **第三塊板（Slave A，MAC …33:CC）** 目前唔 boot app（esptool 可連、flash 4 MB、
   bootloader／分割表／app verify OK，但一直 `Staying in bootloader`）——要斷電
   重啟／檢查係咪同款（2 MB PSRAM）先加得入測試。

## 8. 目標驗收次序

1. Slave B／第三塊板返 USB → 上同一個 espnow 映像＋slave 配置。
2. 修好回覆風暴（§7.1）→ 經橋 OTA 實測（`--chunk 224`，記 KB/s）。
3. 逐 cID 單播 MODE_SET → 三機 `MODE_GET` 比相位（目標 <50 ms）→ 長跑。
