#!/usr/bin/env python3
"""頁大小分佈＋每種大小的 stage／out 時間（需要 status pages block）。

`status pages` 回報 cumulative 直方圖（6 個 bucket）：
  [pages, bytes, stage_us_sum, out_us_sum]
取兩次樣本差額 → 該窗口每種頁大小的頁數、平均 bytes、平均 stage/out（wall）。

用法：
  python3 tools/bench/page_sizes.py --port /dev/cu.usbmodem1401 --addr 0x9830 --seconds 20
  python3 tools/bench/page_sizes.py ... --enc-delta 2 --enc-every-ms 30   # 同時 scroll
"""
import argparse
import json
import struct
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from nc4_demux import Demux, open_serial, pack  # noqa: E402

STATUS_GET = 0x1101
STATUS_RSP = 0x1102
HW_CTL = 0x1401


def status_pages(ser, dm, cid, timeout=3.0):
    ser.write(pack(STATUS_GET, struct.pack("<H", 5) + b"pages", cid))
    end = time.time() + timeout
    while time.time() < end:
        data = ser.read(8192)
        if not data:
            continue
        for kind, val in dm.feed(data):
            if kind == "frame" and val[0] == STATUS_RSP:
                n = struct.unpack_from("<H", val[1], 0)[0]
                return json.loads(val[1][2:2 + n].decode("utf-8", "replace")).get("pages", {})
    return None


def enc(ser, cid, delta):
    lb = b"enc_delta"
    pl = bytes([1, 0]) + struct.pack("<H", len(lb)) + lb + struct.pack("<H", delta & 0xFFFF)
    ser.write(pack(HW_CTL, pl, cid))


def measure(port, cid, seconds, enc_delta=0, enc_every_ms=30):
    ser = open_serial(port, 115200)
    dm = Demux()
    try:
        time.sleep(0.3)
        a = status_pages(ser, dm, cid)
        if a is None:
            raise SystemExit("status pages 冇回覆（映像有冇 status pages block？）")
        t0 = time.monotonic()
        if enc_delta:
            end = t0 + seconds
            nxt = t0
            while time.monotonic() < end:
                enc(ser, cid, enc_delta)
                nxt += enc_every_ms / 1000.0
                d = nxt - time.monotonic()
                if d > 0:
                    time.sleep(d)
            time.sleep(0.2)
        else:
            time.sleep(seconds)
        b = status_pages(ser, dm, cid)
    finally:
        ser.close()
    wall = time.monotonic() - t0
    if b is None:
        raise SystemExit("第二次 status pages 冇回覆")
    buckets = ["<1KB", "1-4KB", "4-16KB", "16-48KB", "48-96KB", "96-128KB", ">=128KB"]
    keys = ["lt1k", "lt4k", "lt16k", "lt48k", "lt96k", "lt128k", "ge128k"]
    rows = []
    total_pages = total_bytes = 0
    for name, key in zip(buckets, keys):
        av = a.get(key, [0, 0, 0, 0])
        bv = b.get(key, [0, 0, 0, 0])
        n = bv[0] - av[0]
        by = bv[1] - av[1]
        st = bv[2] - av[2]
        ou = bv[3] - av[3]
        total_pages += n
        total_bytes += by
        rows.append({
            "bucket": name,
            "pages": n,
            "bytes": by,
            "avg_bytes": (by / n) if n else 0,
            "avg_stage_ms": (st / n / 1000.0) if n else 0,
            "avg_out_ms": (ou / n / 1000.0) if n else 0,
        })
    return {"wall_s": round(wall, 2), "total_pages": total_pages,
            "total_bytes": total_bytes, "rows": rows}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/cu.usbmodem1401")
    ap.add_argument("--addr", default="0x9830")
    ap.add_argument("--seconds", type=float, default=20.0)
    ap.add_argument("--enc-delta", type=int, default=0)
    ap.add_argument("--enc-every-ms", type=int, default=30)
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()
    res = measure(args.port, int(args.addr, 0), args.seconds,
                  args.enc_delta, args.enc_every_ms)
    if args.json:
        print(json.dumps(res, ensure_ascii=False))
        return
    tp = res["total_pages"] or 1
    print(f"窗口 {res['wall_s']:.2f}s｜{res['total_pages']} 頁｜"
          f"{res['total_bytes']/1e6:.2f} MB｜"
          f"{res['total_pages']/res['wall_s']:.1f} 頁/s"
          f"｜{res['total_bytes']/res['wall_s']/1e6:.2f} MB/s")
    print(f"{'bucket':<10}{'pages':>8}{'%pages':>8}{'avg B':>10}"
          f"{'stage ms':>10}{'out ms':>9}{'bytes %':>9}")
    for r in res["rows"]:
        print(f"{r['bucket']:<10}{r['pages']:>8}"
              f"{100.0*r['pages']/tp:>7.1f}%{r['avg_bytes']:>10.0f}"
              f"{r['avg_stage_ms']:>10.2f}{r['avg_out_ms']:>9.2f}"
              f"{100.0*r['bytes']/(res['total_bytes'] or 1):>8.1f}%")


if __name__ == "__main__":
    main()
