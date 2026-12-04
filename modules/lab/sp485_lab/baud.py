#!/usr/bin/env python3
"""SP485 測試台：手動「臨時提速」／還原（唔關 NC4 協議事）。

用法：
  # 睇目前每塊板的 baud（讀 /data/config/hardware.json）
  python3 modules/lab/sp485_lab/baud.py --port /dev/cu.usbmodemXXXX --show

  # 四塊一齊提速到 3 Mbps（大批傳輸前手動做）
  python3 modules/lab/sp485_lab/baud.py --port /dev/cu.usbmodemXXXX --baud 3000000

  # 做完改返 115200
  python3 modules/lab/sp485_lab/baud.py --port /dev/cu.usbmodemXXXX --baud 115200

為什麼係工具而唔係協議指令：
  baud 一律由 config（hardware.json 的 UART.list[].baudrate）決定；提速只係
  「改 config ＋ 重啟」的手動技巧。慣例：預設 9600 → 一般 115200 → 大批傳輸前手動調高。

次序（安全）：
  1. 用 identify 搵齊節點（現時 baud 一定通）
  2. 逐個 Slave：下載→改→上傳（驗 sha）→reboot（佢即刻轉新 baud，暫時失聯）
  3. 最後才改 Master（佢一轉，全條線就用新 baud）
  4. 逐個節點 status 驗證；有節點唔應 = 佢冇轉到，改返舊 baud 就救得返
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
TOOLS = ROOT / "tools"


def run(args, timeout=60):
    return subprocess.run([sys.executable, *args], capture_output=True, text=True, timeout=timeout)


def identify(port):
    # 廣播掃描有碰撞風險：1 輪可能漏節點（實測試過只見 master）。用 3 輪加固。
    r = run([str(TOOLS / "nc4_identify.py"), "--port", port, "--rounds", "3", "--json"], timeout=120)
    if r.returncode != 0:
        print("identify 失敗：", r.stderr.strip()[:200])
        return []
    try:
        return json.loads(r.stdout).get("nodes", [])
    except json.JSONDecodeError:
        return []


def _file_get(port, addr, dest, settle="0.5", tries=3):
    """FILE GET 帶重試（第一次開埠有時會漏一幀）。"""
    for i in range(tries):
        r = run([str(TOOLS / "nc4_file.py"), "--port", port, "--settle", settle,
                 "--addr", "0x" + addr, "get", "/config/hardware.json", str(dest)])
        if r.returncode == 0:
            return True
        time.sleep(0.8)
    return False


def read_baud(port, addr):
    with tempfile.TemporaryDirectory() as td:
        p = Path(td) / "hw.json"
        if not _file_get(port, addr, p):
            return None
        try:
            d = json.loads(p.read_text())
            return d["UART"]["list"][0].get("baudrate")
        except Exception:
            return None


def set_baud(port, addr, baud):
    """改一塊板的 hardware.json baudrate（上傳驗 sha）→ reboot。回 True/False。"""
    with tempfile.TemporaryDirectory() as td:
        p = Path(td) / "hw.json"
        if not _file_get(port, addr, p):
            print("  0x%s GET 失敗（重試 3 次都唔得）" % addr); return False
        d = json.loads(p.read_text())
        d["UART"]["list"][0]["baudrate"] = int(baud)
        p.write_text(json.dumps(d, ensure_ascii=False, indent=2))
        r = None
        for _ in range(3):
            r = run([str(TOOLS / "nc4_file.py"), "--port", port, "--settle", "0.5",
                     "--addr", "0x" + addr, "put", "--chunk", "400", str(p), "/config/hardware.json"])
            if r.returncode == 0:
                break
            time.sleep(0.8)
        if r.returncode != 0:
            print("  0x%s PUT 失敗（重試 3 次）：%s" % (addr, (r.stdout + r.stderr).strip()[:120])); return False
        if "sha256" not in r.stdout:
            print("  0x%s PUT 冇回 sha（唔敢 reboot）" % addr); return False
    r = run([str(TOOLS / "nc4.py"), "--port", port, "--addr", "0x" + addr, "reboot"])
    if r.returncode != 0:
        print("  0x%s REBOOT 失敗" % addr); return False
    return True


def status_ok(port, addr, baud_hint, tries=6):
    for _ in range(tries):
        r = run([str(TOOLS / "nc4.py"), "--port", port, "--addr", "0x" + addr, "status", "sys"])
        if r.returncode == 0 and r.stdout.strip():
            try:
                json.loads(r.stdout)
                return True
            except json.JSONDecodeError:
                pass
        time.sleep(1.0)
    return False


def main() -> int:
    ap = argparse.ArgumentParser(description="SP485 手動提速／還原（改 config，唔係協議）")
    ap.add_argument("--port", required=True, help="Master 的 USB 序列埠")
    ap.add_argument("--baud", type=int, help="目標 baud（例如 3000000／115200）")
    ap.add_argument("--master-cid", default="0001")
    ap.add_argument("--show", action="store_true", help="只顯示目前每塊板的 baud")
    args = ap.parse_args()

    nodes = identify(args.port)
    if not nodes:
        print("✘ 搵唔到節點")
        return 1
    addrs = sorted(str(n["cid"]).lower().replace("0x", "") for n in nodes)
    print("節點：", ", ".join("0x" + a for a in addrs))

    if args.show or not args.baud:
        for a in addrs:
            print("  0x%s baud=%s" % (a, read_baud(args.port, a)))
        return 0

    master = args.master_cid.lower().replace("0x", "")
    if master not in addrs:
        print("✘ master 0x%s 唔在線" % master)
        return 1
    slaves = [a for a in addrs if a != master]
    if not slaves:
        print("✘ 淨係見到 master 0x%s，冇 Slave（可能未起身／bus 有事）。"
              "為免令總線斷開，唔會改任何 baud。" % master)
        return 1

    print("→ 目標 baud = %d：先改 Slave（%s）" % (args.baud, ", ".join("0x" + s for s in slaves)))
    for a in slaves:
        if not set_baud(args.port, a, args.baud):
            print("✘ 0x%s 改唔到，已中止（Master 未動，仍然安全）" % a)
            return 1
        time.sleep(1.0)
    print("→ 最後改 Master 0x%s" % master)
    if not set_baud(args.port, master, args.baud):
        print("✘ Master 改唔到")
        return 1
    time.sleep(3.0)

    print("→ 驗證（新 baud）")
    bad = []
    for a in addrs:
        ok = status_ok(args.port, a, args.baud)
        print("  0x%s %s" % (a, "OK" if ok else "冇回應"))
        if not ok:
            bad.append(a)
    if bad:
        print("⚠ %d 塊冇回應；如果係冇轉到 baud，用 --baud <舊值> 再跑一次救返。" % len(bad))
        return 1
    print("✔ 全部節點已經喺 %d baud" % args.baud)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
