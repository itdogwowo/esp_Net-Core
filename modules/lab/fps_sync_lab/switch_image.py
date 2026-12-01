#!/usr/bin/env python3
"""switch_image.py — 一塊板在「bridge 映像」同「pixel 映像」之間切換（lab）。

兩個測試用兩個映像（I80 lane 同 UART0 撞 GPIO1/2，唔可以同一時間）：
  · bridge：plain `ESP32-S3-SuperMini`（UART0 IO1/2＋USB，冇 pixel）
  · pixel ：`ESP32-S3-SuperMini-16lane`（四條 pixel 任務、MODE_*/0xF081，冇 UART）

一支命令做齊：上 FAT 配置（＋pixel 資產）→ OTA 對應映像 → 等起身 → 驗。

用法：
    # 切去 pixel（上 16lane 配置＋/pixel 資產＋16lane 映像；驗任務同 0xF081）
    python3 modules/lab/fps_sync_lab/switch_image.py --port P --to pixel

    # 切返 bridge 做 Master（上 hardware-uart＋master.json；驗 cid 0x0001／uart0）
    python3 modules/lab/fps_sync_lab/switch_image.py --port P --to bridge --role master

    --no-ota    只上配置，唔 OTA（下次 reboot 生效）
    --no-reboot 唔 reboot（配 --no-ota 用）
"""
from __future__ import annotations

import argparse
import glob
import json
import struct
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
TOOLS = ROOT / "tools"
LAB_1W = ROOT / "modules" / "lab" / "onewire_ota_lab"
PIX = ROOT / "ports" / "project" / "S3" / "ESP32-S3-SuperMini-16lane" / "data"
PLAIN = ROOT / "ports" / "project" / "S3" / "ESP32-S3-SuperMini" / "data"
IMG_PIXEL = ROOT / "artifacts" / "ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane.bin"
IMG_BRIDGE = ROOT / "artifacts" / "ESP32-S3-SuperMini.bin"
ROLE_FILE = {"master": "master.json", "slave-a": "slave-a.json", "slave-b": "slave-b.json"}
ROLE_CID = {"master": 0x0001, "slave-a": 0x0011, "slave-b": 0x0012}

sys.path.insert(0, str(TOOLS))
from nc4_demux import Reader, pack  # noqa: E402

ASSETS = ("effects/effects.json", "effects/sync_effects.json",
          "map/textkit.json", "modes/rainbow.json", "modes/rgb_breath.json",
          "modes/white_breath.json", "modes/sync_breath.json",
          "modes/sync_rainbow.json", "modes/sync_dark.json", "registry.json")


def say(msg: str) -> None:
    print(msg, flush=True)


def put(port: str, local: Path, remote: str) -> bool:
    r = subprocess.run([sys.executable, str(TOOLS / "nc4_file.py"), "--port", port,
                        "put", str(local), remote], capture_output=True, text=True)
    if r.returncode != 0:
        say(f"  ✗ {local.name} → {remote}\n    {(r.stdout or r.stderr).strip()}")
        return False
    return True


def mkdir(port: str, path: str) -> None:
    subprocess.run([sys.executable, str(TOOLS / "nc4_file.py"), "--port", port,
                    "mkdir", path], capture_output=True, text=True)


def ports() -> list[str]:
    return sorted(glob.glob("/dev/cu.usbmodem*"))


def find_board(timeout: float = 25.0):
    """OVA 之後 port 可能改名；回 (port, sys_dict) 或 (None, None)。"""
    t_end = time.time() + timeout
    while time.time() < t_end:
        for p in ports():
            try:
                import serial
                s = serial.Serial(p, 115200, timeout=0.15)
                time.sleep(0.25)
                s.reset_input_buffer()
                rd = Reader(s)
                s.write(pack(0x1101, struct.pack("<H", 3) + b"sys", 0xFFFF))
                f = rd.wait_for({0x1102}, 1.0)
                s.close()
                if f is not None:
                    n = struct.unpack_from("<H", f[1])[0]
                    return p, json.loads(f[1][2:2 + n].decode())
            except Exception:                               # noqa: BLE001
                continue
        time.sleep(1.0)
    return None, None


def query_json(port: str, cmd: int, rsp: int, addr: int = 0xFFFF, timeout: float = 3.0):
    import serial
    s = serial.Serial(port, 115200, timeout=0.2)
    time.sleep(0.3)
    s.reset_input_buffer()
    rd = Reader(s)
    s.write(pack(cmd, b"", addr))
    f = rd.wait_for({rsp}, timeout)
    s.close()
    if f is None or len(f[1]) < 2:
        return None
    n = struct.unpack_from("<H", f[1])[0]
    try:
        return json.loads(f[1][2:2 + n].decode("utf-8", "replace"))
    except json.JSONDecodeError:
        return None


def ota(port: str, img: Path) -> bool:
    if not img.is_file():
        say(f"  ✗ image 唔存在：{img}")
        return False
    r = subprocess.run([sys.executable, str(TOOLS / "ota.py"), "--port", port,
                        str(img)], capture_output=True, text=True)
    out = (r.stdout or "") + (r.stderr or "")
    tail = [ln for ln in out.replace(chr(13), chr(10)).splitlines()
            if ln.strip() and ("ok" in ln or "失敗" in ln or "version" in ln)]
    for ln in tail[-3:]:
        say("    " + ln.strip())
    return r.returncode == 0


def to_pixel(port: str, args) -> int:
    say("== → pixel 映像（16lane）==")
    cfg = PIX / "config"
    for f in ("hardware", "system", "tasks"):
        if not put(port, cfg / f"{f}.json", f"/config/{f}.json"):
            return 1
    if not args.skip_assets:
        for d in ("/pixel/effects", "/pixel/map", "/pixel/modes"):
            mkdir(port, d)
        for rel in ASSETS:
            if not put(port, PIX / "pixel" / rel, f"/pixel/{rel}"):
                return 1
    if args.no_ota:
        say("  --no-ota：配置已上，reboot 後生效")
        return 0
    if not ota(port, IMG_PIXEL):
        return 1
    time.sleep(3)
    p, st = find_board()
    if p is None:
        say("  ✗ OTA 後搵唔到板")
        return 1
    s = st.get("sys", st)
    tasks = query_json(p, 0x1005, 0x1006)
    fps = query_json(p, 0xF081, 0xF082)
    say(f"  已起：port={p} fw={s.get('fw')} app={s.get('app')} cid=0x{int(s.get('cid', 0)):04X}")
    if tasks is not None:
        names = [t.get("name") for t in tasks] if isinstance(tasks, list) else tasks
        say(f"  tasks: {names}")
    say(f"  0xF081: {fps}")
    return 0 if tasks is not None and fps is not None else 1


def to_bridge(port: str, args) -> int:
    role = args.role
    if role not in ROLE_FILE:
        say(f"  ✗ 未知 role {role}")
        return 2
    say(f"== → bridge 映像（role={role}）==")
    if not put(port, LAB_1W / "config" / "hardware-uart.json", "/config/hardware.json"):
        return 1
    if not put(port, LAB_1W / "config" / ROLE_FILE[role], "/config/system.json"):
        return 1
    if not put(port, PLAIN / "config" / "tasks.json", "/config/tasks.json"):
        return 1
    if args.no_ota:
        say("  --no-ota：配置已上，reboot 後生效")
        return 0
    if not ota(port, IMG_BRIDGE):
        return 1
    time.sleep(3)
    p, st = find_board()
    if p is None:
        say("  ✗ OTA 後搵唔到板")
        return 1
    s = st.get("sys", st)
    cid = int(s.get("cid", 0))
    say(f"  已起：port={p} fw={s.get('fw')} app={s.get('app')} cid=0x{cid:04X}")
    ok = cid == ROLE_CID[role]
    if not ok:
        say(f"  ✗ cid 唔係 0x{ROLE_CID[role]:04X}")
    return 0 if ok else 1


def main() -> int:
    ap = argparse.ArgumentParser(description="bridge／pixel 映像切換（lab）")
    ap.add_argument("--port", required=True)
    ap.add_argument("--to", required=True, choices=("pixel", "bridge"))
    ap.add_argument("--role", default="master", choices=sorted(ROLE_FILE))
    ap.add_argument("--skip-assets", action="store_true")
    ap.add_argument("--no-ota", action="store_true")
    args = ap.parse_args()
    return to_pixel(args.port, args) if args.to == "pixel" else to_bridge(args.port, args)


if __name__ == "__main__":
    raise SystemExit(main())
