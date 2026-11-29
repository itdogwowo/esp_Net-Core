#!/usr/bin/env python3
"""lab_pool.py —— 把 lab 模組部署去 /data/lab 池。

用法：
  python3 tools/lab_pool.py list
  python3 tools/lab_pool.py deploy --port /dev/cu.usbmodem1401

來源：modules/out/*.nce → /data/pixel/effects/
       modules/out/*.nct → /data/tasks/
（裝置冇 mkdir 指令；用返已有目錄。固件唔分辨測試／正式：loader 掃到就開。）
"""
import argparse
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "modules" / "out"
NC4_FILE = ROOT / "tools" / "nc4_file.py"


def artifacts():
    if not OUT.is_dir():
        return []
    return sorted([p for p in OUT.iterdir() if p.suffix in (".nce", ".nct")])


def cmd_list(_args):
    for p in artifacts():
        dst = "/data/%s/%s" % ("pixel/effects" if p.suffix == ".nce" else "tasks", p.name)
        print(f"{p.name}  →  {dst}")
    return 0


def cmd_deploy(args):
    rc = 0
    for p in artifacts():
        dst = "/data/%s/%s" % ("pixel/effects" if p.suffix == ".nce" else "tasks", p.name)
        r = subprocess.run([sys.executable, str(NC4_FILE), "--port", args.port,
                            "put", str(p), dst])
        if r.returncode != 0:
            print(f"FAILED {p.name}: 上傳失敗（rc={r.returncode}）")
            rc = r.returncode
            continue
        c = subprocess.run([sys.executable, str(NC4_FILE), "--port", args.port,
                            "confirm", dst])
        if c.returncode != 0:
            print(f"FAILED {p.name}: CONFIRM 失敗（rc={c.returncode}）")
            rc = c.returncode
            continue
        print(f"deployed {p.name} → {dst}")
    return rc


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    s1 = sub.add_parser("list")
    s1.set_defaults(fn=cmd_list)
    s2 = sub.add_parser("deploy")
    s2.add_argument("--port", required=True)
    s2.set_defaults(fn=cmd_deploy)
    args = ap.parse_args()
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
