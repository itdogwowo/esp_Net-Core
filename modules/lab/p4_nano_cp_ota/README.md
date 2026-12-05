# P4-NANO：C6（ESP-Hosted slave）OTA 更新工具

用 esp_hosted **2.9.1** 的 `host_performs_slave_ota` example，經 **SDIO** 更新板載
ESP32-C6 的 firmware，**唔需要 UART、唔需要焊 C6 module pin 30**。

## 為什麼用 2.9.1

P4 的 Net-Core host 用 esp_hosted 3.1.0；3.1.0 的 `esp_hosted_slave_ota_*` 用 RPC V2
（`msg_id=350`），出廠 C6（CP 0.0.0）唔識，會 `OTA failed with error: ERROR`。
2.9.1 的 OTA 用舊 V1 RPC，舊 CP 識，所以可以經 SDIO 寫入新 CP image。

## 已做的相容性修改

1. `main/idf_component.yml`：
   - pin `espressif/esp_hosted: "2.9.1"`；
   - 移除 `esp_wifi_remote`（partition OTA 唔需要 Wi-Fi；2.9.1 的舊 wifi remote
     同 IDF 6.1.1 的 NAN API 唔兼容）。
2. `sdkconfig.defaults`：
   - `CONFIG_ESPTOOLPY_FLASHSIZE_16MB`；
   - `CONFIG_OTA_METHOD_PARTITION`、`CONFIG_OTA_PARTITION_LABEL="slave_fw"`；
   - `CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y`、`CONFIG_ESP32P4_REV_MIN_0=y`
     （NANO 係 P4 rev1.3）；
   - `# CONFIG_OTA_VERSION_CHECK_HOST_SLAVE is not set`（舊 CP 冇 get-version RPC）。
3. `main/main.c`：移除「version 讀唔到就跳過 OTA」的 early-return；舊 CP 的
   `get-cp-version`（0x15e）一定 timeout，但唔應該因此唔做 OTA。
4. `main/main.c` 保留 `esp_hosted_slave_ota_activate()`；舊 CP 的 activate RPC
   （0x10a）會 timeout，但 `ota_end` 已經 set 新 boot partition，reset C6 後會 boot 新 firmware。

## 用法

```bash
# 1) build CP image（esp_hosted 3.1.0 examples/ota/coprocessor_ota/cp，target esp32c6）
#    已 build 好：artifacts/c6_cp/eh_cp_ota_coprocessor_ota.bin

cd modules/lab/p4_nano_cp_ota/host_performs_slave_ota
cp ../../../../artifacts/c6_cp/eh_cp_ota_coprocessor_ota.bin components/ota_partition/slave_fw_bin/

. $HOME/esp/esp-idf/export.sh
idf.py set-target esp32p4
idf.py build

# 2) 手動 flash（P4 app + CP image；唔好用 idf.py flash 的 flash_slave_fw，
#    它會用 4MB flash size 而 fail）
esptool.py --chip esp32p4 -p /dev/cu.usbmodemXXXX -b 460800 \
  --before default-reset --after hard-reset \
  write-flash --flash-mode dio --flash-freq 40m --flash-size 16MB \
  0x2000 build/bootloader/bootloader.bin \
  0x8000 build/partition_table/partition-table.bin \
  0xd000 build/ota_data_initial.bin \
  0x10000 build/host_performs_slave_ota.bin \
  0x5F0000 components/ota_partition/slave_fw_bin/eh_cp_ota_coprocessor_ota.bin

# 3) reset P4，睇 UART0 log；見到
#    "Partition OTA completed successfully - Sent 1163041 bytes"
#    就代表 C6 OTA 寫入完成。activate RPC timeout 係預期。
# 4) 斷電／復位 C6，再 full flash Net-Core（host 3.1.0），
#    開機應該見到 coprocessor=3.1.0 (match) + SDIO SW_AGGR。
```

## 已知限制

- 這是 **一次性 bootstrap**：C6 舊 firmware 冇 V2 OTA、冇 get-version RPC，所以要用
  2.9.1 的 V1 OTA。更新到 3.1.0 之後，正式 host 3.1.0 的 `host-performs-slave-OTA`
  （V2）就應該可以直接用。
- CP image 不能 commit（1.16 MB build artifact）；用 `artifacts/c6_cp/` 重新 build。
- 如果 OTA 寫入後 C6 仍然 boot 舊 firmware，重做一次並在 OTA 完成後**完全斷電**
  （P4+C6 一起）再上電，確保 C6 的 bootloader 重新讀 otadata。
