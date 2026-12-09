#!/usr/bin/env python3
"""每任務 CPU 時間量測（需要 CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y）。

原理：`status rt` 每個任務有累計執行 µs（`run`），全部任務（含 IDLE0／IDLE1）
加起來 = 兩核的總容量；兩次取樣差額 ÷ 實際時間 = 每任務佔用比率：
  %core  = delta_run / wall   （100% = 一個核完全忙）
  %total = delta_run / 全部任務差額（兩核合計的分擔；IDLE 都計入分母）
`rt_us` 係 FreeRTOS 的原始 counter 讀數（esp_timer µs），差值≈wall，唔係兩核總和；
只用嚟 sanity check，唔好做分母。

用法：
  python3 tools/bench/cpu_tasks.py --port /dev/cu.usbmodem1401 --addr 0x9830 --seconds 10
  python3 tools/bench/cpu_tasks.py ... --enc-delta 2 --enc-every-ms 30   # 同時滾動 UI
  python3 tools/bench/cpu_tasks.py ... --json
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


def _status_rt(ser, dm, cid, timeout=3.0):
    payload = struct.pack("<H", 2) + b"rt"
    ser.write(pack(STATUS_GET, payload, cid))
    end = time.time() + timeout
    while time.time() < end:
        data = ser.read(8192)
        if not data:
            continue
        for kind, val in dm.feed(data):
            if kind == "frame" and val[0] == STATUS_RSP:
                n = struct.unpack_from("<H", val[1], 0)[0]
                obj = json.loads(val[1][2:2 + n].decode("utf-8", "replace"))
                return {
                    "t": time.monotonic(),
                    "rt_us": obj.get("rt_us"),
                    "tasks": {t["n"]: t for t in obj.get("rt", [])},
                }
    return None


def _enc(ser, cid, delta):
    label = b"enc_delta"
    pl = bytes([1, 0]) + struct.pack("<H", len(label)) + label + struct.pack("<H", delta & 0xFFFF)
    ser.write(pack(HW_CTL, pl, cid))


def measure(port, cid, seconds, enc_delta=0, enc_every_ms=30):
    ser = open_serial(port, 115200)
    dm = Demux()
    try:
        time.sleep(0.3)
        a = _status_rt(ser, dm, cid)
        if a is None or a.get("rt_us") is None:
            raise SystemExit("status rt 冇 rt_us（呢個映像冇開 CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS）")
        t0 = time.monotonic()
        if enc_delta:
            end = t0 + seconds
            next_at = t0
            while time.monotonic() < end:
                _enc(ser, cid, enc_delta)
                next_at += enc_every_ms / 1000.0
                delay = next_at - time.monotonic()
                if delay > 0:
                    time.sleep(delay)
            # 等最後幾幀交出
            time.sleep(0.3)
        else:
            time.sleep(seconds)
        b = _status_rt(ser, dm, cid)
    finally:
        ser.close()
    if b is None:
        raise SystemExit("第二次 status rt 冇回覆")
    wall_us = (b["t"] - a["t"]) * 1e6
    rt_us = (b["rt_us"] - a["rt_us"]) & 0xFFFFFFFF
    rows = []
    sum_run = 0
    for name, tb in b["tasks"].items():
        ta = a["tasks"].get(name)
        if ta is None:
            continue
        run = (tb.get("run", 0) - ta.get("run", 0)) & 0xFFFFFFFF
        sum_run += run
        rows.append({
            "task": name,
            "core": tb.get("core"),
            "prio": tb.get("prio"),
            "run_us": run,
            "pct_core": 100.0 * run / wall_us if wall_us else 0.0,
            "pct_total": 0.0,     # 等所有任務加總後才填（唔可以邊加邊除）
        })
    # 分母 = 所有任務（含兩個 IDLE）的差額 = 兩核總容量。
    for r in rows:
        r["pct_total"] = 100.0 * r["run_us"] / sum_run if sum_run else 0.0
    rows.sort(key=lambda r: r["run_us"], reverse=True)
    return {
        "wall_s": round(wall_us / 1e6, 3),
        "rt_us": rt_us,
        "sum_run_us": sum_run,
        "cpu_cores_used": round(sum_run / wall_us, 3) if wall_us else 0.0,
        "enc_delta": enc_delta,
        "enc_every_ms": enc_every_ms,
        "tasks": rows,
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="/dev/cu.usbmodem1401")
    ap.add_argument("--addr", default="0x9830")
    ap.add_argument("--seconds", type=float, default=10.0)
    ap.add_argument("--enc-delta", type=int, default=0)
    ap.add_argument("--enc-every-ms", type=int, default=30)
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args()
    res = measure(args.port, int(args.addr, 0), args.seconds,
                  args.enc_delta, args.enc_every_ms)
    if args.json:
        print(json.dumps(res, ensure_ascii=False))
        return
    print(f"窗口 {res['wall_s']:.2f}s｜任務累計 {res['sum_run_us']/1e6:.2f}s"
          f"（{res['cpu_cores_used']:.2f}/2 核）"
          f"｜counter Δ {res['rt_us']/1e6:.2f}s"
          f"｜負載 {'enc +%d/%dms' % (res['enc_delta'], res['enc_every_ms']) if res['enc_delta'] else '靜止'}")
    print(f"{'task':<14}{'core':>5}{'prio':>5}{'run(ms)':>10}{'%core':>8}{'%total':>8}")
    for r in res["tasks"]:
        print(f"{r['task']:<14}{str(r['core']):>5}{r['prio']:>5}"
              f"{r['run_us']/1000:>10.1f}{r['pct_core']:>8.1f}{r['pct_total']:>8.1f}")


if __name__ == "__main__":
    main()
