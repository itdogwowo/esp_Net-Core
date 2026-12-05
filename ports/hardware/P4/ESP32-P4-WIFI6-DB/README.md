# ESP32-P4-WIFI6-DB

> 品牌：Waveshare｜型號：ESP32-P4-WIFI6-DB｜板本：—

| 項目 | 值 |
|---|---|
| 晶片 | `esp32p4` |
| Flash | 32 MB @ 40 MHz DIO |
| PSRAM | 32 MB hex @ 200 MHz |
| CPU | 360 MHz |
| Console | uart0 |
| 硬體能力 | wifi-hosted-c5 |

## 這塊板子是什麼

P4 rev3.2／ECO7 ＋ 板載 **ESP32-C5**（dual-band Wi-Fi 6 via SDIO）；32 MB flash／32 MB PSRAM；
冇 Ethernet PHY。C5 SDIO 用 P4X C5 腳位（**唔係** NANO C6 的 18/19/14–17+54）。
外置 FPC 天線版本；5 GHz 用 `MT3600BE-5G` ch36 實測。

## 驗證過什麼

- [x] build（Net-Core `--tests` image，P4 rev3.2）
- [x] 開機 log（P4 correct rev；C5 `slave chip id 0x17`、fw 2.12.9、host 3.1.0 mismatch）
- [x] 5G Wi-Fi（C5 2.12.9，`MT3600BE-5G` c36 RSSI −49，NC4 8K **3.83–3.93 MB/s**，0 lost）
- [x] uart0 NC4 控制／wifi_tcp1 量測 link（project `system.json`）
- [ ] C5 firmware 3.1.0（SW_AGGR/V2）— 下一步
- [ ] 5G buffer 曲線、S3 對照
