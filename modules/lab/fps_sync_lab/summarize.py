#!/usr/bin/env python3
"""summarize.py — 讀 `fps_sync.py` 的 CSV，出 Markdown 摘要（單板或三板）。

為什麼要有這支：長跑（小時級）的 CSV 有幾百行；要貼 status／比較三塊板時，
需要一個固定的摘要：每塊板的 missing／ppm／overrun／ring drops／MODE 相位，
同板與板之間的相對速率。全部由既有欄位算，唔連板、唔開 port。

用法：
    python3 modules/lab/fps_sync_lab/summarize.py --csv /tmp/fps_sync_8h.csv
    python3 modules/lab/fps_sync_lab/summarize.py --csv … --target-us 20000 --title "3 板 8 h"
"""
from __future__ import annotations

import argparse
import csv
import statistics
import sys
from pathlib import Path

KNOWN = {"t_s", "dev", "addr", "n", "frames", "avg_us", "sd_us", "min_us", "max_us",
         "bad", "overrun", "catchup", "starved", "late", "phase_ms", "missing_steps",
         "ring_drops", "ring_full", "mode_elapsed_ms", "mode_running"}


def num(row, k, default=None):
    v = row.get(k)
    if v in (None, "", "None"):
        return default
    try:
        return float(v)
    except ValueError:
        return default


def main() -> int:
    ap = argparse.ArgumentParser(description="fps_sync CSV → Markdown 摘要")
    ap.add_argument("--csv", required=True)
    ap.add_argument("--target-us", type=int, default=0,
                    help="指定節拍（µs）；省略 = 由 CSV 推（last phase / n）")
    ap.add_argument("--title", default="")
    args = ap.parse_args()

    path = Path(args.csv)
    if not path.is_file():
        print(f"冇這個檔：{path}", file=sys.stderr)
        return 2
    rows = []
    with open(path, newline="") as fh:
        rd = csv.DictReader(fh)
        for r in rd:
            if r.get("dev"):
                rows.append(r)
    if not rows:
        print("CSV 冇資料列")
        return 2

    devs = []
    for r in rows:
        if r["dev"] not in devs:
            devs.append(r["dev"])

    target = args.target_us
    if target <= 0:
        r = rows[-1]
        n = num(r, "n", 0) or 0
        t = num(r, "t_s", 0) or 0
        target = int(round(t * 1e6 / n)) if n > 0 else 0
    print(f"## {args.title or path.name}")
    print()
    print(f"- 樣本：{len(rows)} 列、{len(devs)} 塊板；時長 "
          f"{num(rows[-1], 't_s', 0) / 3600:.2f} h；target={target} µs"
          f"（{1e6 / target:.2f} fps）")

    per = {}
    print()
    print("| dev | intervals n | frames | expected | missing | ppm | avg/sd µs | "
          "min/max µs | overrun | starved | ring drops | MODE elapsed ms |")
    print("|---|---:|---:|---:|---:|---:|---|---|---|---:|---:|---:|")
    for d in devs:
        rr = [r for r in rows if r["dev"] == d and num(r, "t_s") is not None]
        if not rr:
            continue
        a, b = rr[0], rr[-1]
        n = num(b, "n", 0) or 0
        frames = num(b, "frames", 0) or 0
        t = num(b, "t_s", 0) or 0
        expected = t * 1e6 / target if target else 0
        missing = expected - n
        ppm = ((n * target - t * 1e6) / (t * 1e6) * 1e6) if t else 0
        def delta(k):
            return int((num(b, k, 0) or 0) - (num(a, k, 0) or 0))
        ring = None
        if b.get("ring_drops") not in (None, "", "None") and a.get("ring_drops") not in (None, "", "None"):
            ring = int(float(b["ring_drops"]) - float(a["ring_drops"]))
        mode = num(b, "mode_elapsed_ms")
        per[d] = dict(n=n, frames=frames, t=t, ppm=ppm, mode=mode,
                      mode0=num(a, "mode_elapsed_ms"),
                      overrun=delta("overrun"), starved=delta("starved"))
        print(f"| {d} | {int(n)} | {int(frames)} | {expected:.0f} | {missing:+.0f} | "
              f"{ppm:+.1f} | {int(num(b, 'avg_us', 0) or 0)}/{int(num(b, 'sd_us', 0) or 0)} | "
              f"{int(num(b, 'min_us', 0) or 0)}/{int(num(b, 'max_us', 0) or 0)} | "
              f"{delta('overrun')} | {delta('starved')} | "
              f"{'-' if ring is None else ring} | "
              f"{'-' if mode is None else int(mode)} |")

    if len(per) >= 2:
        print()
        print("### 板間")
        print()
        items = sorted(per.items())
        for i in range(len(items)):
            for j in range(i + 1, len(items)):
                (li, ai), (lj, aj) = items[i], items[j]
                print(f"- {li} − {lj}：速率 {ai['ppm'] - aj['ppm']:+.1f} ppm")
        modes = [(k, v["mode"]) for k, v in items if v["mode"] is not None]
        if len(modes) >= 2:
            vals = [m for _, m in modes]
            print(f"- MODE elapsed 板間差：{max(vals) - min(vals):.0f} ms "
                  f"（同一刻取樣；含起播對齊＋晶振漂移）")
        phase = [(k, v["n"] * target / 1e6) for k, v in items]
        print("- 各板相位（intervals × target）：" +
              "、".join(f"{k}={v / 3600:.4f} h" for k, v in phase))
    print()
    print("> CSV 的 overrun/starved 等係絕對值；上表已減第一個樣本（由 reset 起計）。")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
