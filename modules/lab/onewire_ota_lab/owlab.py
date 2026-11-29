#!/usr/bin/env python3
"""owlab.py — 1-wire 半雙工匯流排測試台（Master 橋接＋按 ADDR 轉寄／OTA）。

這是一支 **lab** 工具（modules/lab/onewire_ota_lab），唔係 production 工具：
它只負責把測試配置放上板、掃位址、量回音，然後你就可以用正式工具
`tools/ota.py --addr …` 經橋推 firmware。

用法：
    # 1) 放角色配置（master／slave-a／slave-b）＋reboot＋驗證
    python3 modules/lab/onewire_ota_lab/owlab.py role --port /dev/cu.usbmodemXXXX --role master
    python3 modules/lab/onewire_ota_lab/owlab.py role --port /dev/cu.usbmodemYYYY --role slave-a

    # 2) 經 master 掃匯流排（addr 清單；預設 0001,0011,0012）
    python3 modules/lab/onewire_ota_lab/owlab.py scan --port /dev/cu.usbmodemXXXX

    # 3) 量「master 會唔會聽到自己」（半雙工回音）——讀 net.links.echo_drop 前後差
    python3 modules/lab/onewire_ota_lab/owlab.py echo --port /dev/cu.usbmodemXXXX

    # 4) 經橋 OTA（正式工具）
    python3 tools/ota.py --port /dev/cu.usbmodemXXXX --addr 0x0011 \
        artifacts/ESP32-S3-SuperMini.bin

角色配置在 config/：
    hardware-uart.json  IO1=TX／IO2=RX、921600、16 KB ring
    master.json         cID 0001；usb0→[decode0,uart0]、uart0→[decode0,usb0]；echo=1
    slave-a.json        cID 0011；usb0→decode0、uart0→decode0
    slave-b.json        cID 0012；同上
"""
from __future__ import annotations

import argparse
import json
import os
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
TOOLS = ROOT / "tools"
CONFIG = Path(__file__).resolve().parent / "config"
sys.path.insert(0, str(TOOLS))

from nc4_demux import ADDR_BROADCAST, Reader, pack  # noqa: E402

CMD_REBOOT = 0x100F
CMD_STATUS_GET = 0x1101
CMD_STATUS_RSP = 0x1102

ROLES = {
    "master": "master.json",
    "slave-a": "slave-a.json",
    "slave-b": "slave-b.json",
}
DEFAULT_ADDRS = "0001,0011,0012"


def _say(msg: str) -> None:
    print(msg, flush=True)


# ── NC4 小工具（只做這支 lab 要的兩件事）────────────────────────────


def _open(port: str, wait: float = 0.4):
    import serial
    s = serial.Serial(port, 115200, timeout=0.2)
    time.sleep(wait)
    return s


def status(port: str, key: str, addr: int, timeout: float = 3.0, verbose: bool = True):
    """STATUS_GET（會分頁）；回 merged dict，失敗回 None。"""
    kb = key.encode()
    payload = struct.pack("<H", len(kb)) + kb
    try:
        with _open(port) as s:
            s.reset_input_buffer()
            s.write(pack(CMD_STATUS_GET, payload, addr))
            rd = Reader(s)
            merged: dict = {}
            for _ in range(64):
                f = rd.wait_for({CMD_STATUS_RSP}, timeout)
                if f is None:
                    return None
                p = f[1]
                if len(p) < 2:
                    return None
                n = struct.unpack_from("<H", p)[0]
                text = p[2:2 + n].decode("utf-8", "replace")
                more = p[2 + n] if len(p) >= 2 + n + 1 else 0
                try:
                    obj = json.loads(text)
                except json.JSONDecodeError:
                    return None
                if isinstance(obj, dict):
                    merged.update(obj)
                if not more:
                    break
            return merged
    except Exception as e:                                  # noqa: BLE001
        if verbose:
            _say(f"  status({key}) @ 0x{addr:04X} 失敗：{e}")
        return None


def reboot(port: str, addr: int) -> None:
    with _open(port) as s:
        s.write(pack(CMD_REBOOT, struct.pack("<I", 0), addr))
        time.sleep(0.3)


def wait_board(port: str, addr: int, timeout: float = 20.0):
    """等板子重啟完、新 cID 起到為止。回 status dict 或 None。"""
    t_end = time.time() + timeout
    while time.time() < t_end:
        st = status(port, "sys", addr, timeout=1.0, verbose=False)
        if st is not None:
            return st
        time.sleep(1.0)
    return None


def _put(port: str, local: Path, remote: str) -> bool:
    r = subprocess.run([sys.executable, str(TOOLS / "nc4_file.py"),
                        "--port", port, "put", str(local), remote],
                       capture_output=True, text=True)
    if r.returncode != 0:
        _say(f"  上傳失敗 {local.name} → {remote}\n{r.stdout}{r.stderr}")
        return False
    _say("  " + (r.stdout.strip() or f"OK {local.name} → {remote}"))
    return True


# ── 子命令 ──────────────────────────────────────────────────────────


def cmd_role(args) -> int:
    role_file = ROLES.get(args.role)
    if role_file is None:
        _say(f"未知角色 {args.role}（可用：{', '.join(ROLES)}）")
        return 2
    hw = json.loads((CONFIG / "hardware-uart.json").read_text(encoding="utf-8"))
    sysdoc = json.loads((CONFIG / role_file).read_text(encoding="utf-8"))
    if args.baud:
        hw["UART"]["list"][0]["baudrate"] = args.baud
        _say(f"baud → {args.baud}")
    addr = int(str(sysdoc["cID"]), 16)

    _say(f"角色 {args.role}：cID=0x{addr:04X}｜baud={hw['UART']['list'][0]['baudrate']}"
         f"｜TX=GPIO{hw['UART']['list'][0]['GPIO']['tx']}"
         f" RX=GPIO{hw['UART']['list'][0]['GPIO']['rx']}")

    with tempfile.TemporaryDirectory() as td:
        hw_path = Path(td) / "hardware.json"
        sys_path = Path(td) / "system.json"
        hw_path.write_text(json.dumps(hw, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        sys_path.write_text(json.dumps(sysdoc, ensure_ascii=False, indent=2) + "\n",
                            encoding="utf-8")
        if args.dry_run:
            _say(f"[dry-run] 會上傳 {hw_path} → /data/config/hardware.json")
            _say(f"[dry-run] 會上傳 {sys_path} → /data/config/system.json")
            _say("[dry-run] 唔會 reboot")
            return 0
        else:
            # 次序：hardware 先（UART 起唔到頂多冇 uart0，USB 仍然在），system 後。
            if not _put(args.port, hw_path, "/data/config/hardware.json"):
                return 1
            if not _put(args.port, sys_path, "/data/config/system.json"):
                return 1

    if args.no_reboot:
        _say("--no-reboot：唔重啟（下次 reboot 才生效）")
        return 0
    _say("reboot…")
    try:
        reboot(args.port, addr)
    except Exception as e:                                   # noqa: BLE001
        _say(f"  reboot 送出失敗（可能已經 reset）：{e}")
    st = wait_board(args.port, addr)
    if st is None:
        _say("重啟後 20 s 內冇回覆（檢查 USB port／addr／config）")
        return 1
    s = st.get("sys", st)
    _say(f"OK 已起：cid=0x{int(s.get('cid', 0)):04X} fw={s.get('fw', '?')} "
         f"app={s.get('app', '?')} rst={s.get('rst', '?')}")
    return 0


def cmd_scan(args) -> int:
    addrs = []
    for a in args.addrs.split(","):
        a = a.strip()
        if a:
            addrs.append(int(a, 16))
    _say(f"經 {args.port} 掃 {len(addrs)} 個位址…")
    ok = 0
    for a in addrs:
        t0 = time.time()
        st = status(args.port, "sys", a, timeout=args.timeout)
        dt = (time.time() - t0) * 1000
        if st is None:
            _say(f"  0x{a:04X}  … 沒有回覆")
            continue
        ok += 1
        s = st.get("sys", st)
        _say(f"  0x{a:04X}  … cid=0x{int(s.get('cid', 0)):04X} "
             f"fw={s.get('fw', '?')} app={s.get('app', '?')} "
             f"rst={s.get('rst', '?')} up={s.get('up_s', '?')}s  ({dt:.0f} ms)")
    _say(f"{ok}/{len(addrs)} 有回覆")
    return 0 if ok == len(addrs) else 1


def _echo_drop(port: str, addr: int):
    st = status(port, "net", addr, timeout=2.0)
    if st is None:
        return None
    net = st.get("net", st)
    links = net.get("links") or {}
    v = links.get("echo_drop")
    return v if isinstance(v, int) else None


def cmd_echo(args) -> int:
    master = int(args.master, 16)
    dead = int(args.addr, 16)
    _say(f"回音量測：master=0x{master:04X}、死位址=0x{dead:04X}")
    before = _echo_drop(args.port, master)
    if before is None:
        _say("讀唔到 master 的 net.links.echo_drop（master 冇開 echo 或者是舊 firmware）")
        return 1
    _say(f"  echo_drop 之前 = {before}")
    # 一個正常的 STATUS_GET sys，送去不存在的節點：master 一定會轉去 uart0，
    # 而線上半雙工會把它原樣送回 master 的 RX。
    try:
        with _open(args.port) as s:
            s.write(pack(CMD_STATUS_GET, struct.pack("<H", 3) + b"sys", dead))
            time.sleep(args.wait)
    except Exception as e:                                   # noqa: BLE001
        _say(f"  送出失敗：{e}")
        return 1
    after = _echo_drop(args.port, master)
    if after is None:
        return 1
    delta = after - before
    _say(f"  echo_drop 之後 = {after}（+{delta}）")
    if delta > 0:
        _say("結論：這條線 **會 echo**（半雙工，master 聽到自己）→ links[].echo=1 生效，"
             "回音已被丟棄（唔會重複執行、唔會 echo 返主機）。")
    else:
        _say("結論：冇觀察到回音。可能 (a) 硬件有方向控制／收發器，RX 在 TX 時靜音；"
             "或 (b) echo 開關冇開。兩種都唔影響轉寄，只係多一層保護。")
    return 0


def cmd_show(args) -> int:
    addr = int(args.addr, 16)
    for key in ("sys", "net"):
        st = status(args.port, key, addr, timeout=args.timeout)
        if st is None:
            _say(f"{key}: 沒有回覆")
            continue
        _say(f"── {key} @ 0x{addr:04X} ──")
        _say(json.dumps(st, ensure_ascii=False, indent=2)[:4000])
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="1-wire 半雙工匯流排測試台（lab）")
    sub = ap.add_subparsers(dest="cmd", required=True)

    r = sub.add_parser("role", help="上傳角色配置＋reboot")
    r.add_argument("--port", required=True)
    r.add_argument("--role", required=True, choices=sorted(ROLES))
    r.add_argument("--baud", type=int, default=0, help="覆寫 baudrate（預設跟 config）")
    r.add_argument("--no-reboot", action="store_true")
    r.add_argument("--dry-run", action="store_true")
    r.set_defaults(fn=cmd_role)

    s = sub.add_parser("scan", help="按 ADDR 掃匯流排")
    s.add_argument("--port", required=True)
    s.add_argument("--addrs", default=DEFAULT_ADDRS)
    s.add_argument("--timeout", type=float, default=2.0)
    s.set_defaults(fn=cmd_scan)

    e = sub.add_parser("echo", help="量 master 的半雙工回音")
    e.add_argument("--port", required=True)
    e.add_argument("--master", default="0001")
    e.add_argument("--addr", default="00F0", help="送去一個不存在的位址")
    e.add_argument("--wait", type=float, default=0.5)
    e.set_defaults(fn=cmd_echo)

    w = sub.add_parser("show", help="看 sys／net（links 統計）")
    w.add_argument("--port", required=True)
    w.add_argument("--addr", default="0001")
    w.add_argument("--timeout", type=float, default=3.0)
    w.set_defaults(fn=cmd_show)

    args = ap.parse_args()
    return args.fn(args)


if __name__ == "__main__":
    raise SystemExit(main())
