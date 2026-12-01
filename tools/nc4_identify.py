#!/usr/bin/env python3
"""nc4_identify.py — 搜尋掃描節點（0x100D/0x100E）。

用法：
    python tools/nc4_identify.py --port COM15
    python tools/nc4_identify.py --port COM15 --reply-cid 0001 --timeout-ms 500 --rounds 3
    python tools/nc4_identify.py --port COM15 --json

原理（照 mp_Net-Core 2026-10 真機定案，用家 2026-12-01 確認）：
  · 主控廣播 0x100D{reply_cid=自己 cid, timeout_ms=抖動視窗, force}
  · 節點各自喺窗內抽 k 次隨機時刻，單播回 0x100E（唔用 FF 回，避免撞線）
  · 主控收到 0x100E 後按 cid 去重；一輪冇新增就停（最多 --rounds 輪）
  · 廣播（FF）絕大多數指令唔回應；只有 0x100D 會產生回覆

輸出：cid／MAC／role／fw／app／up／caps＋每輪新增數、重複（重試）數、延遲。
"""
from __future__ import annotations

import argparse
import json
import random
import struct
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from nc4_demux import Reader, open_serial, pack  # noqa: E402

CMD_IDENTIFY_REQ = 0x100D
CMD_IDENTIFY_RSP = 0x100E
CMD_SLAVE_ANNOUNCE = 0x1002
HDR_LEN = 9
CRC_LEN = 4
DISC_VER = 1

ROLE = {0: "?", 1: "master", 2: "slave"}
CAPS = ((0, "uart"), (1, "espnow"), (2, "pixel"), (3, "file"), (4, "ota"))


def u16(b, off):
    return struct.unpack_from("<H", b, off)[0]


def u32(b, off):
    return struct.unpack_from("<I", b, off)[0]


def parse_rsp(p: bytes):
    if len(p) < 26 or p[0] != DISC_VER:
        return None
    return {
        "cid": u16(p, 1),
        "role": p[3],
        "mac": ":".join(f"{b:02X}" for b in p[4:10]),
        "fw": f"{u32(p, 10):08x}",
        "app": f"{u32(p, 14):08x}",
        "up_s": u32(p, 18),
        "caps": u32(p, 22),
    }


def parse_announce(p: bytes):
    if len(p) < 18 or p[0] != DISC_VER:
        return None
    return {
        "cid": u16(p, 1),
        "role": p[3],
        "mac": ":".join(f"{b:02X}" for b in p[4:10]),
        "fw": f"{u32(p, 10):08x}",
        "app": f"{u32(p, 14):08x}",
    }


def caps_text(caps: int) -> str:
    names = [name for bit, name in CAPS if caps & (1 << bit)]
    return "+".join(names) if names else "-"


def main() -> int:
    ap = argparse.ArgumentParser(description="NC4 搜尋掃描節點（0x100D/0x100E）")
    ap.add_argument("--port", required=True, help="主控的 USB port")
    ap.add_argument("--reply-cid", type=lambda v: int(v, 0), default=0x0001,
                    help="回覆位址＝主控自己的 cid（預設 0x0001）")
    ap.add_argument("--timeout-ms", type=int, default=500, help="抖動視窗（預設 500）")
    ap.add_argument("--rounds", type=int, default=1,
                    help="最多掃幾輪（預設 1，照舊項目；漏的節點再跑一次）")
    ap.add_argument("--margin-ms", type=int, default=120, help="每輪收尾寬限（預設 120）")
    ap.add_argument("--backoff-ms", default="50,150",
                    help="輪與輪之間的隨機退避範圍 a,b（預設 50,150）")
    ap.add_argument("--force", action="store_true", help="FF 模式強制重新自我介紹")
    ap.add_argument("--json", action="store_true", help="輸出 JSON")
    args = ap.parse_args()

    if args.timeout_ms < 0 or args.timeout_ms > 2000:
        print("timeout-ms 必須 0–2000")
        return 2
    lo, _, hi = args.backoff_ms.partition(",")
    backoff_lo, backoff_hi = int(lo), int(hi or lo)

    ser = open_serial(args.port, 115200, timeout=0.05)
    time.sleep(0.45)
    ser.reset_input_buffer()
    rd = Reader(ser)

    nodes: dict[int, dict] = {}
    announces: dict[int, dict] = {}
    dup = 0
    rounds_used = 0
    window = args.timeout_ms / 1000.0 + args.margin_ms / 1000.0

    try:
        for r in range(max(1, args.rounds)):
            rounds_used += 1
            payload = struct.pack("<BHHB", DISC_VER, args.reply_cid & 0xFFFF,
                                  args.timeout_ms & 0xFFFF, 1 if args.force else 0)
            t0 = time.perf_counter()
            ser.write(pack(CMD_IDENTIFY_REQ, payload, 0xFFFF))
            ser.flush()

            new = 0
            deadline = t0 + window
            while True:
                now = time.perf_counter()
                if now >= deadline:
                    break
                fr = rd.poll(min(0.01, deadline - now))
                if not fr:
                    continue
                cmd, p = fr
                if cmd == CMD_IDENTIFY_RSP:
                    n = parse_rsp(p)
                    if n is None:
                        continue
                    if n["cid"] in nodes:
                        dup += 1
                        continue
                    n["latency_ms"] = round((time.perf_counter() - t0) * 1000, 1)
                    nodes[n["cid"]] = n
                    new += 1
                elif cmd == CMD_SLAVE_ANNOUNCE:
                    n = parse_announce(p)
                    if n is not None:
                        announces.setdefault(n["cid"], n)
            if not args.json:
                print(f"round {r + 1}/{args.rounds}：新增 {new}、累計 {len(nodes)}"
                      f"（重複 {dup}）")
            if new == 0 and r > 0:
                break
            if r + 1 < args.rounds:
                time.sleep(random.uniform(backoff_lo, backoff_hi) / 1000.0)
    finally:
        try:
            ser.close()
        except Exception:
            pass

    if args.json:
        out = {
            "port": args.port,
            "rounds": rounds_used,
            "timeout_ms": args.timeout_ms,
            "reply_cid": args.reply_cid,
            "duplicate_replies": dup,
            "announces": list(announces.values()),
            "nodes": [
                {
                    "cid": f"0x{n['cid']:04X}",
                    "cid_num": n["cid"],
                    "mac": n["mac"],
                    "role": ROLE.get(n["role"], str(n["role"])),
                    "fw": n["fw"],
                    "app": n["app"],
                    "up_s": n["up_s"],
                    "caps": caps_text(n["caps"]),
                    "latency_ms": n["latency_ms"],
                }
                for n in sorted(nodes.values(), key=lambda x: x["cid"])
            ],
        }
        print(json.dumps(out, ensure_ascii=False, indent=2))
        return 0 if nodes else 1

    print()
    if not nodes:
        print("❌ 冇任何節點回覆（檢查：主控 link、reply-cid、板有冇電）")
        return 1
    print(f"{'cid':>6}  {'role':<7} {'mac':<18} {'fw':<9} {'app':<9} {'up(s)':>6} "
          f"{'lat(ms)':>8}  caps")
    for n in sorted(nodes.values(), key=lambda x: x["cid"]):
        print(f"0x{n['cid']:04X}  {ROLE.get(n['role'], '?'):<7} {n['mac']:<18} "
              f"{n['fw']:<9} {n['app']:<9} {n['up_s']:>6} "
              f"{n['latency_ms']:>8.1f}  {caps_text(n['caps'])}")
    if announces:
        print(f"\n（另有 {len(announces)} 個開機公告："
              + ", ".join(f"0x{cid:04X}" for cid in sorted(announces)) + "）")
    print(f"\n總計：{len(nodes)} 個節點、{rounds_used} 輪、重複回覆 {dup} 個（重試去重）")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
