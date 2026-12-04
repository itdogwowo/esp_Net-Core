#!/usr/bin/env python3
"""SP485 四板測試台：把一塊板標成 Master／Slave（runtime /data/config，唔使重 build）。

為什麼係 runtime 而唔是兩個 project：
  · 四塊板燒**同一支 image**（ESP32-S3-SuperMini-SP485），角色只係 cID＋routes；
  · 換角色唔使重 build、唔使重燒，經 USB 或 RS-485 都可以改；
  · 同 mp 舊專案 onewire lab 的方法一致（Master 0x0001、Slave 0x0011/0x0012/…）。

角色：
  Master  cID 0x0001   usb0 → [decode0, uart0]   uart0 → [decode0, usb0]
          （PC 由 USB 入的幀轉寄去 RS-485；Slave 的回覆原樣轉返 USB）
  Slave   cID 0x0011…  usb0 → [decode0]         uart0 → [decode0]
          （只本地執行，唔轉寄；回覆由收到幀那條線（uart0）出去）

用法：
  # 板子插住 USB（最簡單）
  python3 modules/lab/sp485_lab/setrole.py --port /dev/cu.usbmodemXXXX --role master
  python3 modules/lab/sp485_lab/setrole.py --port /dev/cu.usbmodemXXXX --role slave --id 0012

  # 板子只接 RS-485（冇 USB）：經 Master 的橋接改
  python3 modules/lab/sp485_lab/setrole.py --port <MASTER_PORT> --addr 0x0011 \
      --role slave --id 0012

  # 只看會寫什麼（唔上傳）
  python3 modules/lab/sp485_lab/setrole.py --port ... --role slave --id 0012 --dry-run

流程：找 cID → 生成 system.json → FILE put（小 chunk，過 UART link 1 KB 上限）
      → reboot → 等 → 驗新 cID →（Slave）SET_MASTER 0x0001（存 NVS，重開機仍在）。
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
PRESET = ROOT / "ports" / "project" / "S3" / "ESP32-S3-SuperMini-SP485" / "data" / "config" / "system.json"
MASTER_CID = "0001"


def run(cmd: list[str], timeout: float = 30) -> subprocess.CompletedProcess:
    return subprocess.run([sys.executable, *cmd], capture_output=True, text=True,
                          timeout=timeout)


def find_cid(port: str, addr: str | None) -> str | None:
    """目前 cID：--addr 優先；否則用 identify（bus 上只有一個節點才敢用）。"""
    if addr:
        return addr.lower().replace("0x", "")
    r = run([str(TOOLS / "nc4_identify.py"), "--port", port, "--json"], timeout=60)
    if r.returncode != 0:
        return None
    try:
        nodes = json.loads(r.stdout).get("nodes", [])
    except json.JSONDecodeError:
        return None
    if len(nodes) == 1:
        return str(nodes[0]["cid"]).lower().replace("0x", "")
    if len(nodes) > 1:
        print("bus 上有 %d 個節點，唔知你想改邊塊：" % len(nodes))
        for n in sorted(nodes, key=lambda x: x.get("up_s", 1 << 30)):
            print("  cid 0x%-4s mac %-17s up %ss" % (
                str(n["cid"]).replace("0x", ""), n.get("mac"), n.get("up_s")))
        print("→ 加 --addr 0x<目前 cid> 再跑（新插那塊通常 up_s 最小）。")
    return None


def build_system(role: str, cid: str) -> str:
    """由 project 預設生成角色版 system.json（保留註解、links，只改 cID／routes）。"""
    cfg = json.loads(PRESET.read_text(encoding="utf-8"))
    cfg["cID"] = cid.upper()
    if role == "master":
        cfg["_comment"] = [
            "Master（cID %s）：SP485 四板測試台的主控／橋接。" % cid.upper(),
            "usb0 → [decode0, uart0]：PC 入的幀先轉寄 RS-485，再本地執行（ADDR 決定邊塊做）。",
            "uart0 → [decode0, usb0]：Slave 的回覆原樣轉 USB 給 PC。",
            "由 modules/lab/sp485_lab/setrole.py 生成；改角色跑同一支工具就得。",
            "半雙工：EN=GPIO9（active-high）、TX=GPIO10、RX=GPIO11、UART1 921600。",
        ]
        routes = [["decode0", "uart0"], ["decode0", "usb0"]]   # usb0 / uart0
    else:
        cfg["_comment"] = [
            "Slave（cID %s）：SP485 四板測試台。" % cid.upper(),
            "usb0 → [decode0]、uart0 → [decode0]：只本地執行，唔轉寄。",
            "回覆由『收到幀那條線』出去 = uart0 TX；Master 收到再轉 USB。",
            "master_cid 由 SET_MASTER（0x1016）寫入 NVS；由 setrole.py 處理。",
            "半雙工：EN=GPIO9（active-high）、TX=GPIO10、RX=GPIO11、UART1 921600。",
        ]
        routes = [["decode0"], ["decode0"]]
    # 只改 usb0／uart0 兩行，nctx／outbound 保留
    for row in cfg["nc4"]["routes"]:
        if row["in"] == "usb0":
            row["out"] = routes[0]
        elif row["in"] == "uart0":
            row["out"] = routes[1]
    return json.dumps(cfg, ensure_ascii=False, indent=2) + "\n"


def status_cid(port: str, cid: str) -> str | None:
    r = run([str(TOOLS / "nc4.py"), "--port", port, "--addr", "0x" + cid, "status", "sys"])
    if r.returncode != 0 or not r.stdout.strip():
        return None
    try:
        return "%04X" % json.loads(r.stdout)["sys"]["cid"]
    except (json.JSONDecodeError, KeyError):
        return None


def main() -> int:
    ap = argparse.ArgumentParser(description="SP485 角色設定（Master／Slave）")
    ap.add_argument("--port", required=True, help="USB 序列埠（經橋接時係 Master 的埠）")
    ap.add_argument("--role", choices=("master", "slave"), required=True)
    ap.add_argument("--id", help="新 cID（4 位 hex；master 預設 0001，slave 預設 0011）")
    ap.add_argument("--addr", help="目前 cID（冇寫就 identify；bus 有多節點時一定要寫）")
    ap.add_argument("--master-cid", default=MASTER_CID, help="Slave 要回覆的 master cID")
    ap.add_argument("--chunk", type=int, default=400, help="FILE 上傳 chunk（過 UART 1 KB 上限）")
    ap.add_argument("--no-set-master", action="store_true", help="Slave 唔自動 SET_MASTER")
    ap.add_argument("--dry-run", action="store_true", help="只印會寫的 system.json")
    args = ap.parse_args()

    new_cid = (args.id or (MASTER_CID if args.role == "master" else "0011")).lower()
    new_cid = new_cid.replace("0x", "")
    if len(new_cid) != 4:
        print("✘ --id 要 4 位 hex（例 0012）")
        return 1

    cur = find_cid(args.port, args.addr)
    text = build_system(args.role, new_cid)
    if args.dry_run:
        print(text)
        return 0
    if cur is None:
        return 1
    print("→ 目前 cID 0x%s；目標：%s 0x%s" % (cur.upper(), args.role, new_cid.upper()))

    with tempfile.TemporaryDirectory() as td:
        p = Path(td) / "system.json"
        p.write_text(text, encoding="utf-8")
        r = run([str(TOOLS / "nc4_file.py"), "--port", args.port, "--addr", "0x" + cur,
                 "put", "--chunk", str(args.chunk), str(p), "/config/system.json"], timeout=120)
        print(r.stdout.strip() or r.stderr.strip())
        if r.returncode != 0:
            return 1

    r = run([str(TOOLS / "nc4.py"), "--port", args.port, "--addr", "0x" + cur, "reboot"])
    if r.returncode != 0:
        print(r.stdout.strip(), r.stderr.strip())
        return 1
    time.sleep(3.0)

    got = None
    for _ in range(6):
        got = status_cid(args.port, new_cid)
        if got:
            break
        time.sleep(1.0)
    if not got:
        print("✘ 重開機後用 0x%s 問唔到（角色可能寫入了，但驗證失敗）" % new_cid.upper())
        return 1
    print("✔ 新 cID = 0x%s（%s）" % (got, args.role))

    if args.role == "slave" and not args.no_set_master:
        payload = "%02X%02X" % (int(args.master_cid, 16) & 0xFF,
                                (int(args.master_cid, 16) >> 8) & 0xFF)
        r = run([str(TOOLS / "nc4.py"), "--port", args.port, "--addr", "0x" + new_cid,
                 "raw", "0x1016", payload])
        if r.returncode != 0:
            print("✘ SET_MASTER 失敗：%s" % (r.stdout.strip() or r.stderr.strip()))
            return 1
        print("✔ SET_MASTER → 0x%s（NVS，重開機仍在）" % args.master_cid.upper())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
