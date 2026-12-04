# p4_nano_net_lab — P4-NANO 有線 vs 板載 C6 Wi-Fi（一次性）

## 目的

用同一塊 Waveshare **ESP32-P4-NANO**，量 NC4 8 KB 幀在
① 有線（IP101 100M）同 ② 板載 ESP32-C6（ESP-Hosted／SDIO）Wi-Fi 的速度，
以及兩者跑滿所需的 RX 緩衝。回答「有線／無線體質係咪差不多、要唔要同一套
48 KB 緩衝、要唔要照抄 S3」。

## 結果（2026-12-04）

| | ETH | Wi-Fi |
|---|---:|---:|
| 裸 TCP | 5.98 MB/s | 2.22 MB/s |
| NC4 8 KB | 5.72–5.90 MB/s | 2.33 MB/s |
| 跑滿所需 RX | 32–49 KB | 14–20 KB |
| 開始崩的 RX | ~14 KB（3.57） | ~11 KB（1.81） |

完整數據、腳位、限制：
[`docs/03_notes/p4-nano-net-2026-12-04.md`](../../../docs/03_notes/p4-nano-net-2026-12-04.md)。

**一句話**：Wi-Fi 慢 ~2.5×，**不需要** 48 KB；14–20 KB 已到頂。P4 有 32 MB PSRAM，
兩條都保留預設 32.8 KB 最簡單；要省就 Wi-Fi 20.5 KB、ETH 32–49 KB 分開設。

## 為什麼要 patch_hosted_staging.py

出廠 C6 slave firmware 係 `fw=0.0.0`（host 3.1.0），冇 SDIO SW_AGGR，
但會送 2048／5120 B aggregate；host 預設 staging 1536 會拒收，Wi-Fi 大流量卡死。
補丁把 legacy CP 的 staging target 強制 16 KB（2 slots = 32 KB DMA），
per-frame buffer 仍 1536。詳情見 note §2。

```bash
# 先 build 一次，令 managed_components 存在
python3 modules/lab/p4_nano_net_lab/patch_hosted_staging.py --check
python3 modules/lab/p4_nano_net_lab/patch_hosted_staging.py
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-P4-NANO \
    --project ESP32-P4-NANO --tests --tests-ids=0,2
```

- boot log 應見 `legacy CP（無 SDIO SW_AGGR）：RX staging target 強制 16384 B`
  同 `preallocated 2 SDIO RX staging slot(s), 16384 bytes each`。
- `managed_components/` 係 gitignore；重新 fetch component 後再跑一次。
- **正式修法**：更新 C6 slave firmware 到跟 host 3.1.0 匹配的版本
  （esp_hosted `examples/ota/coprocessor_ota` 的 host-performs-slave-OTA，
  或經 C6 UART／BOOT）。更新後應該會協商 SW_AGGR／queue size，不再需要補丁。

## 量測工具

- `modules/lab/net_rx_lab/net_rx_lab.py`（加了 `--system-json`，可以指去 NANO 的 project）
- `tools/bench/net_bench.py`（rawbench :5000）
- 本機 Wi-Fi 專用 sweep／A/B 腳本留在 `.testenv/`（有 IP、憑證、這台機的路徑，唔入 git）；
  方法見 note §5。

## 陷阱

- 量測時唔好同時開 rawbench（4 listeners）＋多條 net line → 撞
  `CONFIG_LWIP_MAX_SOCKETS`，全部 TCP reset。
- Wi-Fi reboot 後偶爾 `auth fail 202`（舊 C6 fw／AP 空口）；再 reboot 一次通常就得。
- 兩條 net line 都 route 去 decode1：Wi-Fi 卡死會連 ETH 控制一齊死；要隔離就把
  其中一條改去 decode0。
