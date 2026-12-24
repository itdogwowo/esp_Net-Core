# ESP32-P4-NANO

> 品牌：Waveshare｜型號：ESP32-P4-NANO｜板本：P4 chip rev **v1.3**（pre-rev3／ECO2）

| 項目 | 值 |
|---|---|
| 晶片 | `esp32p4`（2 核 + LP core，360 MHz） |
| Flash | 16 MB @ 40 MHz DIO（`gd`） |
| PSRAM | 32 MB HEX @ 200 MHz |
| CPU | 360 MHz（pre-rev3 上限；400 會開機迴圈） |
| Console | `uart0`（板載 CH343 USB-UART，115200） |
| 硬體能力 | `eth-rmii`、`wifi-hosted-c6`、`p4-pre-rev3`、`nc4-ws`、`nc4-udp` |
| MAC | `80:f1:b2:d0:83:74`（2026-12-04 這塊樣品） |

## 這塊板子是什麼

Waveshare 的 ESP32-P4-NANO：P4 + 板載 **ESP32-C6-MINI**（Wi-Fi 6／BLE，經 ESP-Hosted／SDIO）
+ **100M 乙太網（IP101 PHY）** + 16 MB flash + 32 MB PSRAM。P4 本身冇 radio，
Wi-Fi 一定要經 C6；C6 的 SDIO 腳位由 `CONFIG_ESP_HOSTED_P4_DEV_BOARD_FUNC_BOARD`
（P4 + C6 的官方 Function-EV-Board 接法）在 build-time 決定，**不在 wiring.json**。

## 預設腳位（`wiring.json`）

| 功能 | GPIO | 說明 |
|---|---|---|
| ETH MDC | 31 | RMII SMI |
| ETH MDIO | 52 | RMII SMI |
| ETH REF_CLK | 50 | 外部 50 MHz RMII clock（`clk_ext`） |
| ETH PHY_RST | 51 | IP101 reset（active low） |
| ETH PHY | — | IP101，`phy_addr=1`，100 Mbps full |
| C6 SDIO CLK | 18 | esp_hosted，build-time（`CONFIG_ESP_HOSTED_*`） |
| C6 SDIO CMD | 19 | 同上 |
| C6 SDIO D0..D3 | 14 / 15 / 16 / 17 | 4-bit，40 MHz |
| C6 RESET | 54 | esp_hosted reset |
| UART0 TX | 37 | console／NC4 uart0 link（CH343） |
| UART0 RX | 38 | 同上 |
| TF card CLK | 43 | SDMMC slot 0（IOMUX 固定）；`SDIO.enable=0`，未上卡驗證 |
| TF card CMD | 44 | 同上 |
| TF card D0..D3 | 39 / 40 / 41 / 42 | 同上 |
| USB OTG | — | 板上有 USB-C OTG；P4 OTG-HS 用 49/50，**50 同時係 ETH REF_CLK** → 與 ETH 二選一；FS 係 26/27。未核對 schematic，今次 `USB.enable=0` |

> `_gpio_convention`：`-1` = 未設定／不啟用；`null` = 沒接。兩者不能混用。

## 驗證過什麼（2026-12-04，idf=v6.1.1 macOS）

- [x] `make.py build ESP32-P4-NANO --project ESP32-P4-NANO --tests --tests-ids=0,2`
      → 1,199,632 B，分區剩 71%。
- [x] 首次 `make.py flash ... --full`（CH343 UART，esptool 自動 reset）→ B01–B11 全 `ok`；
      `Chip rev v1.3`、`Min v0.0 / Max v1.99`、32 MB PSRAM @200 MHz、CPU 360 MHz。
- [x] ETH：`ETH link: 100 Mbps, full duplex`、DHCP `192.168.8.242`。
- [x] Wi-Fi：C6 SDIO `Card init success`、`slave chip id 0x0d (esp32c6)`、掃到 10+ AP、
      連上 AP、RSSI -29、DHCP `192.168.8.170`。
- [x] NC4 over ETH（port 6000）與 WiFi（port 6001）都通；`0xF040 NETBENCH` 0 掉幀。
- [ ] USB OTG（未接／未核對 PHY）
- [ ] TF 卡（未上卡）
- [ ] C6 slave firmware 更新（見下）

### 網絡實測（2026-12-04，NC4 8 KB×500，主機 Mac 走 Wi-Fi）

| | ETH（IP101 100M） | Wi-Fi（C6／SDIO） |
|---|---:|---:|
| 裸 TCP | 5.98 MB/s | 2.22 MB/s |
| NC4 8 KB（32.8 KB RX） | 5.72–5.86 MB/s | 2.33 MB/s |
| 跑滿所需 RX | 32–49 KB（49.2K＝5.90） | 14–20 KB（14.3K＝2.29） |
| 開始崩 | 14.3K→3.57、10.3K→0.97 | 11.3K→1.81；ring 8,205→0.076／掉 483 |

> 上表係 **Mac 2.4 GHz** 主機的數字；之後切到 **5 GHz（1200 Mbps）** 重測：
> raw ETH **7.2–7.8**、raw Wi-Fi **2.7–3.2**；Wi-Fi 關閉時 ETH NC4 **7.3–7.5**
>（32.8K）、49.2K 7.85、65.6K 7.95。Mac 唔係瓶頸；NANO 係 **100M** Ethernet，
> 而且 esp_hosted／Wi-Fi stack 會食 ~1.5 MB/s ETH 吞吐。詳見 note §7。


- 主機自己走 Wi-Fi：ETH 一個無線 hop、Wi-Fi 兩個 hop，絕對值受主機空口限制。
- Wi-Fi 慢 ~2.5×，**不需要** 48 KB；14–20 KB 已到頂。P4 有 32 MB PSRAM，
  最簡單兩條都保留預設 32.8 KB；要省就 Wi-Fi 20.5 KB、ETH 32–49 KB 分開設。
- 完整數據、曲線、限制：[`docs/03_notes/p4-nano-net-2026-12-04.md`](../../../docs/03_notes/p4-nano-net-2026-12-04.md)。


## 已知問題：C6 slave firmware 太舊

出廠 C6 回報 `esp-hosted fw versions: host=3.1.0 coprocessor=0.0.0`、
`major version mismatch — OTA coprocessor from host`、`Missing SDIO_MODE TLV`。
掃描／連線／細指令正常，但 **Wi-Fi 大流量**（raw TCP 1 MB、NC4 8 KB burst）會令 host
收到 2048／5120 B 的 SDIO aggregate，超過 esp_hosted 預設 staging target 1536 →
`SDIO RX read (N bytes) exceeds staging target (1536 bytes)`，資料路徑卡死（ETH 控制也一起死，
因為兩條 net line 都在 decode1）。

**臨時主機側 workaround（已上板驗證）**：把 esp_hosted 的 RX staging target 強制 16 KB
（`eh_host_mcu_transport_init_event.c`，冇 SDIO SW_AGGR 時），per-frame buffer 仍 1536；
Wi-Fi raw 由「一送就卡」變 2.2 MB/s、NC4 2.3–2.4 MB/s、0 掉幀。代價：2 個 staging slot
= 32 KB DMA，internal heap 由 274 KB 降到 ~207 KB。
**正式做法**：更新 C6 slave firmware 到跟 host 3.1.0 匹配的版本（esp_hosted 的
`host_performs_slave_ota` 或 C6 UART／BOOT），詳見
[`docs/03_notes/p4-nano-net-2026-12-04.md`](../../../docs/03_notes/p4-nano-net-2026-12-04.md)。

## 建置／燒錄

```bash
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-P4-NANO \
    --project ESP32-P4-NANO --tests --tests-ids=0,2
IDF_PATH=$HOME/esp/esp-idf python3 make.py flash ESP32-P4-NANO \
    --project ESP32-P4-NANO --port /dev/cu.usbmodemXXXX --tests --tests-ids=0,2 --full
```

- `--full` 第一次（或換分割表）一定要；之後可用 OTA 或 `make.py flash`（app-only）。
- console 是 UART0；`make.py ports` 找 CH343 的 `/dev/cu.usbmodem*`。
- 改 `wiring.json`／`sdkconfig.defaults` 後要 `tools/board.py sync`＋rebuild。
