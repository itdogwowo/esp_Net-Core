#!/usr/bin/env python3
"""net_rx_lab — P4 有線 NC4 接收緩衝掃描（一次過：上 config → reboot → 量 0xF040）。

為什麼有這支（lab 規則：一次性量測住 modules/lab/）：
  `tools/netbench_one.py` 只會量「一個已經配置好的」裝置，但這次要掃十幾個
  `links[].rx` 組合。每次改 config 都要 reboot，而 `/data/config/system.json`
  可以**執行期上傳**（FILE 0x2001–0x2003），所以唔需要每次重建 image。

量的是（跟 docs/03_notes/net-test-matrix-2026-11-15.md §2.2 同一條路）：
  · 0xF040 op=0  → 開始（清帳）
  · 0xF040 op=3  → 每幀 seq + payload（**不回覆**，純記帳）
  · 0xF040 op=2  → 取結果 {frames,bytes,lost,missing,ooo,us,rate,kbps}

前提：P4 跑 `--tests` image（0xF040 在 modules/lab/components/test_action）。
      有線連到同一個 LAN，NC4 over TCP 在 port 6000（eth_tcp1）。

用法：
    python3 modules/lab/net_rx_lab/net_rx_lab.py --host 10.10.1.33 status net
    python3 modules/lab/net_rx_lab/net_rx_lab.py --host 10.10.1.33 bench --payload 8000 --count 500
    python3 modules/lab/net_rx_lab/net_rx_lab.py --host 10.10.1.33 set-rx \
        --region 8205 --slot 8205 --slots 2 --chunk 8205
    python3 modules/lab/net_rx_lab/net_rx_lab.py --host 10.10.1.33 reboot
    python3 modules/lab/net_rx_lab/net_rx_lab.py --host 10.10.1.33 sweep --payload 8000 --count 500
"""
from __future__ import annotations

import argparse
import binascii
import hashlib
import json
import os
import random
import socket
import struct
import sys
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
SYSTEM_JSON = os.path.join(ROOT, "ports", "project", "P4", "ESP32-P4-ETH",
                           "data", "config", "system.json")

SOF = b"NC"
VER = 4
ADDR = 0xB8BD   # 本板 cid（config 由 MAC 推導）；廣播查詢會被 bcast 政策 DROP

STATUS_GET = 0x1101
STATUS_RSP = 0x1102
REBOOT = 0x100F
FILE_BEGIN = 0x2001
FILE_CHUNK = 0x2002
FILE_END = 0x2003
FILE_ACK = 0x2004
FILE_QUERY_RSP = 0x2006
FILE_READ = 0x2007
FILE_CHUNK_RSP = 0x2002
FILE_ERROR_RSP = 0x2010
NETBENCH = 0xF040
NETBENCH_RSP = 0xF004   # on_netbench 用 HUB_RSP 回（0xF041 只係指令表 alias）


def pack(cmd: int, payload: bytes = b"", addr: int | None = None) -> bytes:
    addr = ADDR if addr is None else addr
    body = struct.pack("<BHHH", VER, addr, cmd, len(payload)) + payload
    return SOF + body + struct.pack("<I", binascii.crc32(body) & 0xFFFFFFFF)


class Reader:
    """TCP 上的 NC4 幀解析；CRC 不對就只前進 1 byte（同 tools/nc4_demux.py 同一規矩）。"""

    def __init__(self, sock: socket.socket):
        self.s = sock
        self.buf = b""

    def wait_for(self, cmds: set[int], timeout: float = 5.0) -> tuple[int, bytes] | None:
        t0 = time.time()
        while True:
            while len(self.buf) >= 13:
                i = self.buf.find(SOF)
                if i < 0:
                    self.buf = b""
                    break
                self.buf = self.buf[i:]
                if len(self.buf) < 13:
                    break
                cmd = struct.unpack_from("<H", self.buf, 5)[0]
                ln = struct.unpack_from("<H", self.buf, 7)[0]
                if len(self.buf) < 9 + ln + 4:
                    break
                body = self.buf[2:9 + ln]
                crc = struct.unpack_from("<I", self.buf, 9 + ln)[0]
                frame = self.buf[:9 + ln + 4]
                self.buf = self.buf[9 + ln + 4:]
                if (binascii.crc32(body) & 0xFFFFFFFF) == crc and cmd in cmds:
                    return cmd, frame[9:9 + ln]
            left = timeout - (time.time() - t0)
            if left <= 0:
                return None
            self.s.settimeout(min(left, 1.0))
            try:
                d = self.s.recv(65536)
            except socket.timeout:
                continue
            if not d:
                return None
            self.buf += d


def connect(host: str, port: int, timeout: float = 3.0) -> tuple[socket.socket, Reader]:
    s = socket.create_connection((host, port), timeout=timeout)
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    return s, Reader(s)


def status(s: socket.socket, rd: Reader, keys: str = "net", timeout: float = 5.0) -> dict:
    kb = keys.encode()
    s.sendall(pack(STATUS_GET, struct.pack("<H", len(kb)) + kb))
    merged: dict = {}
    for _ in range(64):
        f = rd.wait_for({STATUS_RSP}, timeout)
        if f is None:
            raise RuntimeError("STATUS_RSP 冇回覆")
        p = f[1]
        n = struct.unpack_from("<H", p)[0]
        merged.update(json.loads(p[2:2 + n].decode("utf-8", "replace")))
        more = p[2 + n] if len(p) >= 2 + n + 1 else 0
        if not more:
            break
    return merged


def file_put(s: socket.socket, rd: Reader, remote: str, data: bytes, chunk: int = 2048) -> None:
    fid = random.randint(1, 0xFFFF)
    sha = hashlib.sha256(data).digest()
    rb = remote.encode()
    begin = struct.pack("<HIH", fid, len(data), chunk) + sha + struct.pack("<H", len(rb)) + rb
    s.sendall(pack(FILE_BEGIN, begin))
    f = rd.wait_for({FILE_ACK, FILE_ERROR_RSP}, 8.0)
    if f is None or f[0] == FILE_ERROR_RSP:
        raise RuntimeError(f"FILE_BEGIN 失敗（{remote}）")
    off = 0
    while off < len(data):
        part = data[off:off + chunk]
        s.sendall(pack(FILE_CHUNK, struct.pack("<HI", fid, off) + part))
        f = rd.wait_for({FILE_ACK, FILE_ERROR_RSP}, 8.0)
        if f is None or f[0] == FILE_ERROR_RSP:
            raise RuntimeError(f"FILE_CHUNK @{off} 失敗（{remote}）")
        ack = struct.unpack_from("<I", f[1], 2)[0]
        if ack != off:
            raise RuntimeError(f"FILE_CHUNK ACK offset {ack} != {off}")
        off += len(part)
    s.sendall(pack(FILE_END, struct.pack("<H", fid)))
    f = rd.wait_for({FILE_QUERY_RSP, FILE_ERROR_RSP}, 8.0)
    if f is None or f[0] == FILE_ERROR_RSP:
        raise RuntimeError(f"FILE_END 失敗（{remote}）")


def file_get(s: socket.socket, rd: Reader, remote: str, chunk: int = 4096) -> bytes:
    """FILE_READ（0x2007）→ 0x2002（off u32 + data），讀到 short read 為止。"""
    rb = remote.encode()
    base = struct.pack("<H", len(rb)) + rb
    out = bytearray()
    off = 0
    while True:
        s.sendall(pack(FILE_READ, base + struct.pack("<IH", off, chunk)))
        f = rd.wait_for({FILE_CHUNK_RSP, FILE_ERROR_RSP}, 8.0)
        if f is None:
            raise RuntimeError(f"FILE_READ @{off} 冇回覆（{remote}）")
        if f[0] == FILE_ERROR_RSP:
            raise RuntimeError(f"FILE_READ 失敗（{remote}）")
        roff = struct.unpack_from("<I", f[1], 2)[0]
        part = f[1][6:]
        if roff != off:
            raise RuntimeError(f"FILE_READ offset {roff} != {off}")
        if not part:
            break
        out += part
        off += len(part)
        if len(part) < chunk:
            break
    return bytes(out)


def reboot(s: socket.socket) -> None:
    try:
        s.sendall(pack(REBOOT, struct.pack("<I", 0)))
        time.sleep(0.2)
    except OSError:
        pass


def wait_up(host: str, port: int, timeout: float = 40.0) -> tuple[socket.socket, Reader]:
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            s, rd = connect(host, port, timeout=2.0)
            # 連得上唔等於 app 起好：要 STATUS 有回覆
            try:
                status(s, rd, "sys", timeout=2.0)
                return s, rd
            except Exception:
                s.close()
        except OSError:
            pass
        time.sleep(0.5)
    raise RuntimeError(f"{host}:{port} 等唔到裝置起來（{timeout:.0f}s）")


def netbench(s: socket.socket, rd: Reader, payload: int, count: int,
             batch: int = 1, verbose: bool = True) -> dict:
    """單向 0xF040：回傳 device 自己計的 {frames,bytes,lost,missing,ooo,us,rate,kbps} + host wall。"""
    s.settimeout(10)
    s.sendall(pack(NETBENCH, b"\x00"))
    if rd.wait_for({NETBENCH_RSP}, 3.0) is None:
        raise RuntimeError("0xF040 start 冇回覆（呢個 image 有冇 --tests？）")

    body = bytes(payload)
    frames = [pack(NETBENCH, b"\x03" + struct.pack("<I", i) + body) for i in range(count)]
    t0 = time.time()
    s.settimeout(60)
    if batch <= 1:
        for fr in frames:
            s.sendall(fr)
    else:
        for i in range(0, count, batch):
            s.sendall(b"".join(frames[i:i + batch]))
    send_s = time.time() - t0

    s.settimeout(20)
    s.sendall(pack(NETBENCH, b"\x02"))
    f = rd.wait_for({NETBENCH_RSP}, 20.0)
    wall = time.time() - t0
    if f is None:
        raise RuntimeError("0xF040 result 冇回覆")
    # 0xF004 回覆 = str_u16len(json)（同 STATUS_RSP 一樣有 2 B 前綴）
    rp = f[1]
    jn = struct.unpack_from("<H", rp)[0]
    res = json.loads(rp[2:2 + jn].decode("utf-8", "replace"))
    res["send_s"] = round(send_s, 3)
    res["wall_s"] = round(wall, 3)
    res["wall_mbps"] = round(res.get("bytes", 0) / wall / 1048576, 3) if wall else 0
    if verbose:
        print(json.dumps(res, ensure_ascii=False))
    return res


def load_system_json() -> dict:
    with open(SYSTEM_JSON, encoding="utf-8") as fp:
        return json.load(fp)


def make_rx_variant(port: int, region: int | None, slot: int | None,
                    slots: int | None, chunk: int | None,
                    core: str | None = None, mem: str | None = None) -> bytes:
    doc = load_system_json()
    links = doc.setdefault("nc4", {}).setdefault("links", [])
    hit = None
    for l in links:
        if int(l.get("port", -1)) == port:
            hit = l
            break
    if hit is None:
        raise RuntimeError(f"system.json 找不到 port {port} 的 link")
    rx = {}
    if region is not None:
        rx["region"] = region
    if chunk is not None:
        rx["chunk"] = chunk
    if slots is not None:
        rx["slots"] = slots
    if slot is not None:
        rx["slot_size"] = slot
    if rx:
        hit["rx"] = rx
    else:
        hit.pop("rx", None)
    if mem:
        hit["mem"] = mem
    elif mem is None and (region is not None or slot is not None):
        hit.pop("mem", None)
    if core:
        # 同一個 A/B/A 基準都要同一個核，否則 baseline 同變數唔可比
        for r in doc.get("nc4", {}).get("routes", []):
            if r.get("in") == hit.get("name"):
                r["out"] = [core]
    return (json.dumps(doc, ensure_ascii=False, indent=2) + "\n").encode()


def _bench_med(s, rd, payload, count, reps):
    vals = []
    for _ in range(max(1, reps)):
        vals.append(netbench(s, rd, payload, count, verbose=False))
    vals.sort(key=lambda r: r.get("kbps", 0))
    return vals[len(vals) // 2], [round(v.get("kbps", 0), 1) for v in vals]


def _apply_and_reboot(host, port, data):
    s, rd = wait_up(host, port)
    file_put(s, rd, "/config/system.json", data)
    reboot(s)
    s.close()
    s, rd = wait_up(host, port, timeout=60)
    return s, rd


def cmd_matrix(args) -> int:
    """A/B/A 交錯：預設 → 變數 → 預設 → 變數…，用前後兩次預設平均做基準。

    為什麼：同一天 raw 可以由 8.0 跳到 10.3（網絡擁塞），單獨一個 config 量一次
    好容易把網絡漂移當成緩衝效應。A/B/A 只比較相鄰的兩次預設，漂移被夾在中間。
    """
    if args.set == "4k":
        variants = [
            # 4K 幀（payload 4,000、frame 4,013）：ring >= 4,109 + slot
            ("1x4115 r8224", 8224, 4115, 1),
            ("2x4115 r8224", 8224, 4115, 2),
            ("4x4115 r8224", 8224, 4115, 4),
            ("2x2048 r6157", 6157, 2048, 2),
            ("1x2048 r6157", 6157, 2048, 1),
            ("2x1024 r5133", 5133, 1024, 2),
        ]
        return _run_matrix(args, variants)
    variants = [
        # (name, region, slot, slots)
        ("1x8205 r16410", 16410, 8205, 1),
        ("2x4115 r12320", 12320, 4115, 2),
        ("2x4115 r16410", 16410, 4115, 2),
        ("4x4115 r16440", 16440, 4115, 4),
        ("2x2048 r10253", 10253, 2048, 2),
        ("1x2048 r10253", 10253, 2048, 1),
        ("2x1024 r9229", 9229, 1024, 2),
        ("3x8205 r24615", 24615, 8205, 3),
        ("4x8205 r32820", 32820, 8205, 4),
        ("5x8205 r41025", 41025, 8205, 5),
        ("6x8205 r49230", 49230, 8205, 6),
    ]
    return _run_matrix(args, variants)


def _run_matrix(args, variants) -> int:
    if args.only:
        want = set(args.only.split(","))
        variants = [v for v in variants if v[0] in want]

    out = []
    s, rd = wait_up(args.host, args.port)
    if getattr(args, "core", ""):
        s.close()
        s, rd = _apply_and_reboot(args.host, args.port,
                                  make_rx_variant(args.port, None, None, None, None, args.core,
                                                  getattr(args, "mem", "") or None))
    a_prev, a_prev_reps = _bench_med(s, rd, args.payload, args.count, args.reps)
    s.close()
    print(f"[base] {a_prev['kbps']:.0f} kbps", flush=True)

    for name, region, slot, slots in variants:
        ring = max(region, slot * slots)
        total = ring + slot * slots
        s, rd = _apply_and_reboot(args.host, args.port,
                                  make_rx_variant(args.port, region, slot, slots, slot,
                                                  getattr(args, "core", "") or None,
                                                  getattr(args, "mem", "") or None))
        b, b_reps = _bench_med(s, rd, args.payload, args.count, args.reps)
        s.close()
        s, rd = _apply_and_reboot(args.host, args.port,
                                  make_rx_variant(args.port, None, None, None, None,
                                                  getattr(args, "core", "") or None,
                                                  getattr(args, "mem", "") or None))
        a_next, a_next_reps = _bench_med(s, rd, args.payload, args.count, args.reps)
        s.close()
        base = (a_prev["kbps"] + a_next["kbps"]) / 2.0
        ratio = b["kbps"] / base if base else 0
        row = {"variant": name, "region": region, "slot": slot, "slots": slots,
               "ring": ring, "total_bytes": total,
               "kbps": b["kbps"], "base_kbps": base, "ratio": ratio,
               "lost": b.get("lost"), "missing": b.get("missing"),
               "reps": b_reps, "base_reps": a_prev_reps + a_next_reps,
               "base_prev": a_prev["kbps"], "base_next": a_next["kbps"]}
        out.append(row)
        print(f"[{name}] total={total} kbps={b['kbps']:.0f} base={base:.0f} "
              f"ratio={ratio*100:.1f}% lost={b.get('lost')}", flush=True)
        a_prev = a_next
        a_prev_reps = a_next_reps

    os.makedirs(os.path.join(os.path.dirname(__file__), "out"), exist_ok=True)
    path = os.path.join(os.path.dirname(__file__), "out",
                        f"matrix-{time.strftime('%Y%m%d-%H%M%S')}.json")
    with open(path, "w", encoding="utf-8") as fp:
        json.dump({"payload": args.payload, "count": args.count, "rows": out},
                  fp, ensure_ascii=False, indent=1)
    print("saved", path)
    return 0


def cmd_sweep(args) -> int:
    """一次過掃預先講好的組合；每格：上 config → reboot → 等 → 量 → 讀 net 統計。"""
    variants = [
        ("default 2x8205 r16410", dict(region=16410, slot=8205, slots=2, chunk=8205)),
        ("tight-region 2x8205 r8205", dict(region=8205, slot=8205, slots=2, chunk=8205)),
        ("1x8205 r8205", dict(region=8205, slot=8205, slots=1, chunk=8205)),
        ("2x4115 r8205", dict(region=8205, slot=4115, slots=2, chunk=4115)),
        ("1x4115 r8205", dict(region=8205, slot=4115, slots=1, chunk=4115)),
        ("2x2048 r8205", dict(region=8205, slot=2048, slots=2, chunk=2048)),
        ("1x2048 r8205", dict(region=8205, slot=2048, slots=1, chunk=2048)),
        ("1x1024 r8205", dict(region=8205, slot=1024, slots=1, chunk=1024)),
        ("1x512 r8205", dict(region=8205, slot=512, slots=1, chunk=512)),
        ("1x256 r8205", dict(region=8205, slot=256, slots=1, chunk=256)),
        # 安全線：ring >= max_frame + slot（見 nc4_parser_feed 的空間檢查）
        ("1x1024 safe r9229", dict(region=9229, slot=1024, slots=1, chunk=1024)),
        ("1x512 safe r8717", dict(region=8717, slot=512, slots=1, chunk=512)),
        ("1x2048 safe r10253", dict(region=10253, slot=2048, slots=1, chunk=2048)),
        ("2x2048 safe r10253", dict(region=10253, slot=2048, slots=2, chunk=2048)),
        # 中間點：ring 夠大（近預設）但 slots 收細
        ("1x8205 r16410", dict(region=16410, slot=8205, slots=1, chunk=8205)),
        ("2x4115 r16410", dict(region=16410, slot=4115, slots=2, chunk=4115)),
        ("2x4115 r12320", dict(region=12320, slot=4115, slots=2, chunk=4115)),
        ("1x4115 r12320", dict(region=12320, slot=4115, slots=1, chunk=4115)),
        ("4x2048 r10253", dict(region=10253, slot=2048, slots=4, chunk=2048)),
        ("2x2048 r14349", dict(region=14349, slot=2048, slots=2, chunk=2048)),
        # 4K 幀（FILE_CHUNK 4,096）用：ring >= 4,013 + slot
        ("2x4115 r8224", dict(region=8224, slot=4115, slots=2, chunk=4115)),
        ("1x4115 r8224", dict(region=8224, slot=4115, slots=1, chunk=4115)),
        ("2x2048 r6157", dict(region=6157, slot=2048, slots=2, chunk=2048)),
    ]
    if args.only:
        want = set(args.only.split(","))
        variants = [v for v in variants if v[0] in want]
    out = []
    for name, kw in variants:
        data = make_rx_variant(args.port, **kw)
        s, rd = wait_up(args.host, args.port)
        file_put(s, rd, "/config/system.json", data)
        s.close()
        s, rd = wait_up(args.host, args.port)
        reboot(s)
        s.close()
        s, rd = wait_up(args.host, args.port, timeout=60)
        before = status(s, rd, "net")
        reps = []
        for _ in range(max(1, args.reps)):
            reps.append(netbench(s, rd, args.payload, args.count, verbose=False))
        after = status(s, rd, "net")
        s.close()
        res = sorted(reps, key=lambda r: r.get("kbps", 0))[len(reps) // 2]  # 中位
        res["reps"] = [round(r.get("kbps", 0), 1) for r in reps]
        ring = max(kw.get("region") or 0, kw["slot"] * kw["slots"])
        total = ring + kw["slot"] * kw["slots"]
        row = {"variant": name, **kw, "ring": ring, "total_bytes": total,
               "result": res, "net_before": before, "net_after": after}
        out.append(row)
        print(f"[{name}] ring={ring} total={total} lost={res.get('lost')} "
              f"missing={res.get('missing')} kbps={res.get('kbps')} "
              f"wall={res.get('wall_mbps')} MB/s", flush=True)
    os.makedirs(os.path.join(os.path.dirname(__file__), "out"), exist_ok=True)
    stamp = time.strftime("%Y%m%d-%H%M%S")
    path = os.path.join(os.path.dirname(__file__), "out", f"sweep-{stamp}.json")
    with open(path, "w", encoding="utf-8") as fp:
        json.dump({"payload": args.payload, "count": args.count, "runs": out},
                  fp, ensure_ascii=False, indent=1)
    print("saved", path)
    return 0


def main() -> int:
    global ADDR, SYSTEM_JSON
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="10.10.1.33")
    ap.add_argument("--port", type=int, default=6000)
    ap.add_argument("--addr", type=lambda v: int(v, 0), default=ADDR)
    ap.add_argument("--system-json", default=SYSTEM_JSON,
                    help="改 rx 時以哪份 system.json 為底（預設 P4-ETH；P4-NANO 要指去自己的 project）")
    sub = ap.add_subparsers(dest="cmd", required=True)

    st = sub.add_parser("status")
    st.add_argument("keys", nargs="?", default="net")

    b = sub.add_parser("bench")
    b.add_argument("--payload", type=int, default=8000)
    b.add_argument("--count", type=int, default=500)
    b.add_argument("--batch", type=int, default=1)

    sr = sub.add_parser("set-rx")
    sr.add_argument("--region", type=int)
    sr.add_argument("--slot", type=int)
    sr.add_argument("--slots", type=int)
    sr.add_argument("--chunk", type=int)

    gt = sub.add_parser("get")
    gt.add_argument("remote")
    gt.add_argument("local")

    sub.add_parser("reboot")
    sw = sub.add_parser("sweep")
    sw.add_argument("--payload", type=int, default=8000)
    sw.add_argument("--count", type=int, default=500)
    sw.add_argument("--only", default="")
    sw.add_argument("--reps", type=int, default=1)

    mx = sub.add_parser("matrix")
    mx.add_argument("--payload", type=int, default=8000)
    mx.add_argument("--count", type=int, default=500)
    mx.add_argument("--reps", type=int, default=3)
    mx.add_argument("--only", default="")
    mx.add_argument("--set", choices=["8k", "4k"], default="8k")
    mx.add_argument("--core", default="", help="例 decode1；空白 = 跟 project 預設")
    mx.add_argument("--mem", default="", choices=["", "auto", "sram", "psram"],
                    help="rx 緩衝放邊：空白 = 跟 project；sram / psram 強制")

    a = ap.parse_args()
    ADDR = a.addr
    SYSTEM_JSON = a.system_json
    s, rd = connect(a.host, a.port)

    if a.cmd == "status":
        print(json.dumps(status(s, rd, a.keys), ensure_ascii=False, indent=2))
    elif a.cmd == "bench":
        netbench(s, rd, a.payload, a.count, a.batch)
    elif a.cmd == "set-rx":
        data = make_rx_variant(a.port, a.region, a.slot, a.slots, a.chunk)
        file_put(s, rd, "/config/system.json", data)
        print(f"OK 已寫 /config/system.json（{len(data)} B）；記得 reboot")
    elif a.cmd == "get":
        data = file_get(s, rd, a.remote)
        open(a.local, "wb").write(data)
        print(f"OK 下載 {a.remote} → {a.local}（{len(data)} B）")
    elif a.cmd == "reboot":
        reboot(s)
        print("→ REBOOT 已送出")
    elif a.cmd == "sweep":
        s.close()
        return cmd_sweep(a)
    elif a.cmd == "matrix":
        s.close()
        return cmd_matrix(a)
    s.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
