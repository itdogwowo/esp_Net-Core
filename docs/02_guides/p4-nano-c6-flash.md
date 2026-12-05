# P4-NANO：更新板載 ESP32-C6（ESP-Hosted slave）firmware

> **2026-12-05 更新：C6 已用 host-performs-slave-OTA 經 SDIO 更新到 3.1.0，唔需要 UART／pin 30。**
>
> 官方 `esp_hosted` **2.9.1** 的 `host_performs_slave_ota` example 跑在 P4 上，經現有 SDIO
> 把 CP image 寫入 C6 的 OTA partition，完成後 C6 boot 新 firmware。實測：
> Host 2.9.0 → 舊 CP 0.0.0，OTA 完成（送 1,163,041 B）；`activate` RPC（0x10a）timeout，
> 但 OTA end 已經 set 咗 boot partition，復位 C6 後 boot 3.1.0。Net-Core host 3.1.0 開機見到
> `coprocessor=3.1.0 (match)`、`RPC version negotiated: V2`、`SDIO SW_AGGR (15872B)`。
>
> 工具／步驟：`modules/lab/p4_nano_cp_ota/README.md`。
> 下面嘅 UART 方法保留作 **recovery**；一般更新唔需要再拆線／焊 module pin 30。

> 歷史：舊 host 3.1.0 的 V2 host-performs-slave-OTA（msg_id=350）對舊 CP 0.0.0 會失敗，
> 所以曾經以為一定要經 C6 UART；改用 esp_hosted 2.9.1 的 V1 OTA 就成功。

> 為什麼要手動燒：Waveshare P4-NANO 出廠 C6 firmware 回報
> `esp-hosted fw versions: host=3.1.0 coprocessor=0.0.0`、冇 SDIO SW_AGGR、冇 SDIO_MODE TLV。
> Host 3.1.0 的 `host-performs-slave-OTA` 用 RPC V2（`msg_id=350`），舊 CP 唔識 →
> `OTA failed with error: ERROR`。所以一定要經 **P2 header 的 C6 UART** 用 esptool 燒。

![C6 燒錄接線](../assets/p4-nano-c6-wiring.png)

> **P2 pin 18 唔通點算**：量 P2 pin 18 ↔ C6-MINI-1 pin 30（RXD0）連續性；如果開路，
> 直接焊 module pin 30（TXD0 pin 31 下面那隻）去 adapter TX。見
> ![C6-MINI-1 RXD0](../assets/p4-nano-c6-rx-pin.png)

## 1. 接線（P2 2×13 header）

| P2 pin | 訊號 | 接到 USB-UART（3.3V） |
|---:|---|---|
| 18 | `C6_U0RXD`（C6 的 RX） | Adapter **TX** |
| 20 | `C6_U0TXD`（C6 的 TX） | Adapter **RX** |
| 22 | `C6_IO9`（C6 BOOT strap） | **GND**（下載模式；燒完拆走） |
| 26 | GND | Adapter **GND** |

- Adapter 一定要 **3.3V 邏輯**；**不要接 3V3／5V**（板子由 USB-C 供電，避免兩邊供電打架）。
- TX/RX 不要接反：Adapter TX → C6 RX（pin 18）；Adapter RX ← C6 TX（pin 20）。
- 如果 adapter 的 DTR/RTS 有接出來，**不要**接到板子；用 P4 RESET 復位 C6 就可以。
- 接線前先拔 USB-C；接好再插回。

## 2. 進入 C6 ROM download mode

1. P2 pin 22（`C6_IO9`）用杜邦線接 GND。
2. 插回 USB-C（或按 P4 的 **RESET** 鍵）。P4 開機時會經 GPIO54 復位 C6；
   `C6_IO9` 保持低 → C6 進入 ROM download。
3. 在 Mac 找 adapter 的 port：

```bash
ls /dev/cu.*        # 應該見到新的一個 /dev/cu.usbserial-* 或 /dev/cu.usbmodem*
```

4. 先確認連得上（115200；Adapter 不支援 460800 就用 115200）：

```bash
python3 -m esptool --chip esp32c6 -p /dev/cu.usbserial-XXXX -b 115200 chip-id
# 應該見到 Chip type: ESP32-C6 ...
```

> 如果 `chip-id` 連不上：檢查 TX/RX 有沒有接反、IO9 是否真的在 GND、C6 是否復位過
> （拔插 USB-C 一次）。Adapter 的 3V3 不要接。

## 3. 燒 full CP image（bootloader ＋ 分割表 ＋ app）

先在 repo 根目錄 build 好 CP image（見 §6）。燒錄指令（**full image**，不要只燒 app）：

```bash
python3 -m esptool --chip esp32c6 -p /dev/cu.usbserial-XXXX -b 460800 \
  --before no-reset --after no-reset \
  write-flash --flash-mode dio --flash-freq 80m --flash-size 4MB \
  0x0     artifacts/c6_cp/bootloader/bootloader.bin \
  0x8000  artifacts/c6_cp/partition_table/partition-table.bin \
  0xd000  artifacts/c6_cp/ota_data_initial.bin \
  0x10000 artifacts/c6_cp/eh_cp_ota_coprocessor_ota.bin
```

- CP image 係 esp_hosted 3.1.0 的 `examples/ota/coprocessor_ota/cp`，target `esp32c6`、
  SDIO 4-bit；app 約 1.16 MB，C6 flash 4 MB。
- `--before no-reset --after no-reset`：DTR/RTS 冇接到 C6，唔好靠它 reset；
  C6 已經由 IO9＋P4 reset 進入 download。
- 燒完 esptool 會 verify hash；見到 `Hash of data verified.` 才算成功。

## 4. 燒完之後

1. **拆走 P2 pin 22 的 GND**。
2. 按 P4 RESET（或拔插 USB-C）→ C6 離開 download，boot 新 firmware。
3. 用 UART0 console 看 P4 開機 log，應該見到：

```text
esp-hosted fw versions: host=3.1.0 coprocessor=3.1.0
SDIO SW_AGGR negotiated ...
Card init success ...
```

4. 再跑 `status wifi`／NC4 Wi-Fi 測試。新 CP 有 SW_AGGR，應該唔再需要
   `patch_hosted_staging.py` 的 16 KB staging workaround（可以保留 patch，唔影響）。
5. 如果 C6 起唔到（log 冇 `slave chip id`）：檢查 IO9 是否已拆走、C6 是否復位；
   必要時重做 §2–§3。

## 5. 失敗回復

- `chip-id` 連不上：TX/RX 反接、IO9 未拉低、C6 未復位、adapter 不是 3.3V。
- 燒到一半失敗：IO9 保持 GND，重跑 §3；bootloader／分割表會重寫，不會半截。
- 新 firmware 起唔到：IO9 拉低再燒一次；CP image 有 ota_0/ota_1，舊 firmware 仍在
  ota_1（如果 factory 分割表相容）。

## 6. 重新 build CP image（可選）

```bash
CIDIR="$PWD/firmware/managed_components/espressif__esp_hosted/examples/ota/coprocessor_ota/cp"
BD="$PWD/artifacts/c6_cp"
. $HOME/esp/esp-idf/export.sh
mkdir -p "$BD"
cd "$CIDIR"
idf.py -B "$BD" -DIDF_TARGET=esp32c6 -DSDKCONFIG="$BD/sdkconfig" build
```

- 依賴 `espressif/esp_hosted`（component manager 會 fetch 3.1.0）。
- 產物：`artifacts/c6_cp/eh_cp_ota_coprocessor_ota.bin` 等。
- 這個 CP image 有 OTA 分割表，將來可以用 host-performs-slave-OTA 更新，唔再需要 UART。

## 7. 參考

- 接線來源：Waveshare P4-NANO schematic（P2 2×13 header；pin 18/20/22/26）。
- Host OTA 嘗試紀錄：`docs/03_notes/p4-nano-net-2026-12-04.md` §2。
- 目前 workaround：`modules/lab/p4_nano_net_lab/patch_hosted_staging.py`。
