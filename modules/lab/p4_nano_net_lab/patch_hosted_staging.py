#!/usr/bin/env python3
"""p4_nano_net_lab — esp_hosted 舊 CP 的 SDIO RX staging 補丁（一次性、可重現）。

為什麼要這個補丁：
  Waveshare ESP32-P4-NANO 出廠的 ESP32-C6 slave firmware 回報
  `esp-hosted fw versions: host=3.1.0 coprocessor=0.0.0`、冇 SDIO SW_AGGR，
  但實際會送 2048／5120 B 的 SDIO aggregate；host 3.1.0 預設 staging target
  只有 MAX_SDIO_BUFFER_SIZE=1536，讀到更大 aggregate 就報
  `SDIO RX read (N bytes) exceeds staging target (1536 bytes)`，
  Wi-Fi 大流量一送就卡死（連 ETH 控制都一齊死）。

  補丁把「冇 SDIO SW_AGGR」時的 RX staging target 強制 16 KB（2 slots = 32 KB DMA）；
  per-frame buffer 仍係 1536，de-aggregation 逐幀拆。實測 Wi-Fi raw 2.2 MB/s、
  NC4 2.3–2.4 MB/s、0 掉幀，代價 internal heap 274 KB → 207 KB。

用法：
  python3 modules/lab/p4_nano_net_lab/patch_hosted_staging.py          # 套用
  python3 modules/lab/p4_nano_net_lab/patch_hosted_staging.py --check  # 只檢查

前提：先跑過一次 build，令 firmware/managed_components/espressif__esp_hosted 存在。
managed_components 係 gitignore；重新 fetch 之後再跑一次這個 script 即可。

正式修法：更新 C6 slave firmware 到跟 host 3.1.0 匹配的版本（esp_hosted 的
examples/ota/coprocessor_ota host-performs-slave-OTA，或經 C6 UART／BOOT），
更新後會協商 SW_AGGR／queue size，不再需要這個 workaround。
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
TARGET = (ROOT / "firmware" / "managed_components" / "espressif__esp_hosted" /
          "host" / "mcu" / "eh_host_mcu_transport" / "src" /
          "eh_host_mcu_transport_init_event.c")

MARKER = "p4_nano_net_lab：legacy CP 的 RX staging 補丁"
CALL = "        eh_host_bus_sdio_set_rx_staging_target(target_size);"
BLOCK = f"""        /* ★ {MARKER}（見 modules/lab/p4_nano_net_lab/README.md） */
        if (!eh_host_mcu_transport_sdio_sw_aggr_negotiated()) {{
            target_size = 16384;
            ESP_LOGW(TAG, "legacy CP（無 SDIO SW_AGGR）：RX staging target 強制 %lu B",
                     (unsigned long)target_size);
        }}
"""


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--check", action="store_true", help="只檢查，不寫檔")
    a = ap.parse_args()

    if not TARGET.is_file():
        print(f"找不到 {TARGET}\n  先 build 一次（managed_components 由 component manager 下載）",
              file=sys.stderr)
        return 2
    src = TARGET.read_text(encoding="utf-8")
    if MARKER in src:
        print(f"OK 已套用：{TARGET.relative_to(ROOT)}")
        return 0
    if src.count(CALL) != 1:
        print(f"找不到唯一的 staging 呼叫（count={src.count(CALL)}）：{TARGET}",
              file=sys.stderr)
        return 2
    if a.check:
        print(f"DRIFT 未套用：{TARGET.relative_to(ROOT)}")
        return 1
    src = src.replace(CALL, BLOCK + CALL)
    TARGET.write_text(src, encoding="utf-8")
    print(f"WROTE {TARGET.relative_to(ROOT)}")
    print("下一步：重新 build（esp_hosted 會重編）；boot log 應見 "
          "'legacy CP（無 SDIO SW_AGGR）：RX staging target 強制 16384 B'")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
