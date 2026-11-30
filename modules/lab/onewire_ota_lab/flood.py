#!/usr/bin/env python3
"""flood.py — 由 PC 經 Master 灌大幀，驗低 baud 轉寄唔會卡死 decode／task WDT。

用法：
    python3 modules/lab/onewire_ota_lab/flood.py --port COM15 --addr 0001 \
        --dead 00F0 --frames 20 --size 4096

做什麼：送 N 個 `size` bytes payload 嘅 NC4 幀去死位址（Master 一定會轉寄去
UART）；前後讀 `status sys`／`status net`，報告：耗時、link drops、echo_drop、
uart0 bus 數字、rst／up_s（有冇 reboot）。

期望（2026-11-30 之後的 firmware，bounded TX）：
- 19200 baud：唔會 WDT／reboot；大部分大幀會喺 link 計 drop（明示塞車）。
- 921600 baud：正常全部送出、drops=0（唔會影響經橋 OTA）。
"""
from __future__ import annotations

import argparse
import json
import struct
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
from nc4_demux import Reader, open_serial, pack  # noqa: E402

CMD_STATUS = 0x1101
RSP_STATUS = 0x1102
CMD_SYS = 0x1005


def status(port: str, addr: int, key: str, timeout: float = 3.0):
    kb = key.encode()
    payload = struct.pack("<H", len(kb)) + kb
    with open_serial(port) as s:
        time.sleep(0.25)
        s.reset_input_buffer()
        s.write(pack(CMD_STATUS, payload, addr))
        rd = Reader(s)
        merged: dict = {}
        for _ in range(64):
            f = rd.wait_for({RSP_STATUS}, timeout)
            if f is None:
                return None
            p = f[1]
            n = struct.unpack_from("<H", p)[0]
            try:
                obj = json.loads(p[2:2 + n].decode("utf-8", "replace"))
            except json.JSONDecodeError:
                return None
            if isinstance(obj, dict):
                merged.update(obj)
            if len(p) < 2 + n + 1 or not p[2 + n]:
                break
        return merged


def summary(st: dict | None):
    if st is None:
        return None
    sysd = st.get("sys", st)
    net = st.get("net")
    out = {"rst": sysd.get("rst"), "up_s": sysd.get("up_s")}
    if isinstance(net, dict):
        links = net.get("links") or {}
        uart = next((b for b in net.get("bus") or []
                     if isinstance(b, dict) and b.get("name") == "uart0"), {})
        ln = next((e for e in links.get("links") or []
                   if isinstance(e, dict) and e.get("name") == "uart0"), {})
        out.update({"link_drops": ln.get("drops"), "link_frames": ln.get("frames"),
                    "link_bytes": ln.get("bytes"), "echo_drop": links.get("echo_drop"),
                    "bus_frames": uart.get("frames"), "bus_copied": uart.get("copied"),
                    "bus_max_ok": uart.get("max_ok")})
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description="Master 大幀轉寄壓力測試（lab）")
    ap.add_argument("--port", required=True)
    ap.add_argument("--addr", default="0001")
    ap.add_argument("--dead", default="00F0")
    ap.add_argument("--frames", type=int, default=20)
    ap.add_argument("--size", type=int, default=4096)
    ap.add_argument("--gap-ms", type=int, default=0)
    args = ap.parse_args()
    addr = int(args.addr, 16)
    dead = int(args.dead, 16)

    before = summary(status(args.port, addr, "sys"))
    bnet = summary(status(args.port, addr, "net"))
    print(f"before sys : {before}")
    print(f"before net : {bnet}")

    payload = b"\xA5" * args.size
    frame = pack(0xF0FE, payload, dead)      # 0xF0FE 冇 handler；Master 只會轉寄
    print(f"送 {args.frames} 幀 × {len(frame)} B（payload {args.size}）去死位址 0x{dead:04X}…")
    t0 = time.time()
    try:
        with open_serial(args.port) as s:
            time.sleep(0.3)
            s.reset_input_buffer()
            for i in range(args.frames):
                s.write(frame)
                s.flush()
                if args.gap_ms:
                    time.sleep(args.gap_ms / 1000.0)
    except Exception as e:                                   # noqa: BLE001
        print(f"  送出失敗（板可能 reboot）：{e}")
    dt = time.time() - t0
    print(f"送出完成：{dt:.2f} s（{args.frames / dt:.1f} 幀/s）")
    time.sleep(1.0)

    after = summary(status(args.port, addr, "sys"))
    anet = summary(status(args.port, addr, "net"))
    print(f"after  sys : {after}")
    print(f"after  net : {anet}")

    ok = True
    if after is None:
        print("✘ 送完之後 status 冇回覆（可能卡死／reboot）")
        ok = False
    else:
        if before and after.get("rst") == before.get("rst") == 3:
            pass
        if before and after.get("up_s") is not None and before.get("up_s") is not None:
            if after["up_s"] < before["up_s"]:
                print("✘ up_s 倒退 → 板 reboot 過")
                ok = False
        print(f"up_s：{before.get('up_s') if before else '?'} → {after.get('up_s')}"
              f"（rst={after.get('rst')}）")
    if bnet and anet:
        dd = lambda k: (anet.get(k) or 0) - (bnet.get(k) or 0)
        print(f"link：frames +{dd('link_frames')}、bytes +{dd('link_bytes')}、"
              f"drops +{dd('link_drops')}；echo_drop +{dd('echo_drop')}；"
              f"bus copied +{dd('bus_copied')}")
    print("結果：" + ("PASS（冇卡死／冇 reboot）" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
