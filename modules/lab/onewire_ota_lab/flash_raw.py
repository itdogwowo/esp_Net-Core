#!/usr/bin/env python3
"""flash_raw.py — 對「唔係 NC4」的板做全清重燒＋派角色（lab）。

第三塊板可能仲跑住其他 firmware（Arduino／舊測試 sketch），NC4 唔通就冇得 OTA；
呢支用 esptool 經 USB 全清重燒 bridge 映像，再上角色配置（master／slave-a／slave-b）。

用法：
    # 全清重燒＋設成 Slave B（cid 0x0012）
    python3 modules/lab/onewire_ota_lab/flash_raw.py --port /dev/cu.usbmodemX --role slave-b
    # 保留 data 分區（只重燒 app／bootloader／分割表）
    python3 modules/lab/onewire_ota_lab/flash_raw.py --port … --role master --no-erase
"""
from __future__ import annotations

import argparse
import os
import subprocess
import sys
import time
from pathlib import Path

LAB = Path(__file__).resolve().parent
ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(LAB))

from owlab import ROLES, _put, _say, reboot, status, wait_board  # noqa: E402

CFG = LAB / "config"
PLAIN = ROOT / "ports" / "project" / "S3" / "ESP32-S3-SuperMini" / "data"
ROLE_CID = {"master": 0x0001, "slave-a": 0x0011, "slave-b": 0x0012}


def main() -> int:
    ap = argparse.ArgumentParser(description="非 NC4 板：全清重燒＋派角色（lab）")
    ap.add_argument("--port", required=True)
    ap.add_argument("--role", required=True, choices=sorted(ROLE_CID))
    ap.add_argument("--board", default="ESP32-S3-SuperMini")
    ap.add_argument("--no-erase", action="store_true",
                    help="唔 erase-flash（保留 /data；只重燒 bootloader／分割表／app）")
    ap.add_argument("--no-build", action="store_true", default=True,
                    help="用現有 artifacts（預設 true；保留參數俾將來）")
    args = ap.parse_args()

    env = dict(os.environ)
    env.setdefault("IDF_PATH", str(Path.home() / "esp" / "esp-idf"))
    cmd = [sys.executable, str(ROOT / "make.py"), "flash", args.board,
           "--port", args.port, "--full", "--no-build"]
    if not args.no_erase:
        cmd.append("--erase")
    _say("燒錄：" + " ".join(cmd[2:]))
    r = subprocess.run(cmd, capture_output=True, text=True, env=env)
    tail = [ln for ln in ((r.stdout or "") + (r.stderr or "")).splitlines()
            if ln.strip() and ("Wrote" in ln or "Hash" in ln or "失敗" in ln
                               or "Error" in ln or "error" in ln)]
    for ln in tail[-4:]:
        _say("  " + ln.strip())
    if r.returncode != 0:
        _say(f"燒錄失敗 rc={r.returncode}")
        return 1

    _say("等 app 起身…")
    st = None
    for _ in range(20):
        st = status(args.port, "sys", 0xFFFF, timeout=2.0, verbose=False)
        if st is not None:
            break
        time.sleep(1.0)
    if st is None:
        _say("重燒後 20 s 內冇 NC4 回覆（映像／硬件？）")
        return 1
    s = st.get("sys", st)
    _say(f"重燒後：fw={s.get('fw')} cid=0x{int(s.get('cid', 0)):04X} rst={s.get('rst')}")

    _say("上角色配置…")
    if not _put(args.port, CFG / "hardware-uart.json", "/config/hardware.json"):
        return 1
    if not _put(args.port, CFG / ROLES[args.role], "/config/system.json"):
        return 1
    if not _put(args.port, PLAIN / "config" / "tasks.json", "/config/tasks.json"):
        return 1

    reboot(args.port, 0xFFFF)
    time.sleep(1.0)
    st, port2 = wait_board(args.port, ROLE_CID[args.role], timeout=25.0)
    if st is None:
        _say(f"reboot 後 25 s 內見唔到 cid 0x{ROLE_CID[args.role]:04X}")
        return 1
    s = st.get("sys", st)
    _say(f"完成：port={port2} role={args.role} cid=0x{int(s.get('cid', 0)):04X} "
         f"fw={s.get('fw')} app={s.get('app')} rst={s.get('rst')}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
