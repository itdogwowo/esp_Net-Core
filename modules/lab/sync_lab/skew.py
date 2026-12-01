#!/usr/bin/env python3
"""skew.py — 多板起播相位／漂移量測（主從延遲偵測＋長跑漂移）

問題：`MODE_SET` 廣播一次之後，「master 即刻執行、slave 遲少少」到底遲幾多？
      accept3 sync 直接比較各板的 `elapsed_ms`，但那是**順序讀取**——第 3 塊板
      讀的時候已經比第 1 塊遲了幾 ms，量到嘅相位夾住讀取次序的偏差。

做法：把「板自己報的 elapsed」換算成主機時間軸，讀取次序就不再影響結果：

    start_i = host_mid_i − elapsed_ms_i        （ms，主機 monotonic 時鐘）

  host_mid 取「送出查詢」同「收到回覆」的中點：一來一回對稱時，中點 ≈ 板
  處理指令的那一刻。板間 `start` 之差 = 送達延遲差（ESP-NOW／UART 轉寄）＋
  各板 timer 由起播起的漂移；逐輪比較同一塊板的 start 漂移就係晶振漂移。

輸出一行一輪：
    t(s)  0x0001 el=…  start=…   0x0011 el=…  start=…   skew=+x ms

摘要：每塊板 `start` 的斜率（ms/min）＋板間相對速率（ppm）＋是否超出容差。

用法：
    # 廣播一次 MODE_SET（mode 20、delay 1500 ms）→ 每 30 s 取樣、跑 30 分鐘
    python modules/lab/sync_lab/skew.py --port COM15 --addrs 0001,0011,0012 \
        --mode 20 --delay 1500 --samples 60 --interval 30 --csv skew.csv

    # 只讀（板上已經有 mode 在跑）
    python modules/lab/sync_lab/skew.py --port COM15 --addrs 0001,0011 --dry-run

⚠ 前提：MODE_GET 回覆只有 11 B（單幀），所以可以經 master 轉寄讀 slave；
   `0xF081`（render 統計）回覆 >250 B，經 ESP-NOW 讀唔到，唔可以用來做呢個量測。
"""
from __future__ import annotations

import argparse
import csv
import statistics
import struct
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
from nc4_demux import ADDR_BROADCAST, Reader, open_serial, pack  # noqa: E402

CMD_MODE_SET = 0x3105
CMD_MODE_GET = 0x3103
RSP_MODE_GET = 0x3104


def parse_addrs(text: str) -> list[int]:
    out = []
    for tok in text.split(","):
        tok = tok.strip()
        if not tok:
            continue
        out.append(int(tok, 16))
    return out


def mode_get(ser, rd, addr: int, timeout: float = 0.6):
    """→ (elapsed_ms, host_mid_s, mode_id, running, rtt_s)；冇回覆回 None。

    host_mid 取「送出」同「收到回覆」的中點：一來一回對稱時，中點 ≈ 板處理
    呢個查詢的那一刻。**rtt 一定要回報**：經 ESP-NOW 轉寄偶爾會重傳，一次
    1 秒的 RTT 會令中點偏幾百 ms —— 那些樣本只可以用來看 elapsed 趨勢，
    唔可以入 start（起播時間）統計。
    """
    t0 = time.perf_counter()
    ser.write(pack(CMD_MODE_GET, b"", addr))
    f = rd.wait_for({RSP_MODE_GET}, timeout)
    t1 = time.perf_counter()
    if f is None or len(f[1]) < 11:
        return None
    p = f[1]
    return (struct.unpack_from("<I", p, 2)[0], (t0 + t1) / 2.0, p[1], p[10] != 0, t1 - t0)


def mode_set_broadcast(ser, mode: int, delay_ms: int, brightness: int = 255) -> None:
    ser.write(pack(CMD_MODE_SET,
                   struct.pack("<BBHB", 1, mode & 0xFF, delay_ms & 0xFFFF, brightness),
                   ADDR_BROADCAST))
    ser.flush()


def main() -> int:
    ap = argparse.ArgumentParser(description="多板起播相位／漂移量測（start_i 法）")
    ap.add_argument("--port", required=True, help="master 的 USB port")
    ap.add_argument("--addrs", default="0001,0011,0012", help="cID（hex，逗號分隔）")
    ap.add_argument("--mode", type=int, default=-1, help=">=0 = 廣播 MODE_SET 這個 mode")
    ap.add_argument("--delay", type=int, default=1500, help="start_delay_ms")
    ap.add_argument("--samples", type=int, default=12)
    ap.add_argument("--interval", type=float, default=5.0, help="取樣間隔（s）")
    ap.add_argument("--timeout", type=float, default=0.6, help="單次 MODE_GET 超時（s）")
    ap.add_argument("--rtt-max", type=float, default=0.12,
                    help="RTT 超過這個秒數就當慢樣本（轉寄重傳），唔入 start 統計")
    ap.add_argument("--dry-run", action="store_true", help="唔送 MODE_SET（只讀）")
    ap.add_argument("--csv", default="", help="寫 CSV（可空）")
    args = ap.parse_args()

    addrs = parse_addrs(args.addrs)
    if len(addrs) < 2:
        print("至少要兩塊板的 cID 才量得到相位差", file=sys.stderr)
        return 2

    ser = open_serial(args.port, 115200, timeout=0.05)
    rd = Reader(ser)
    time.sleep(0.35)
    ser.reset_input_buffer()
    print(f"master port={args.port}；addrs={[f'0x{a:04X}' for a in addrs]}", flush=True)

    if args.mode >= 0 and not args.dry_run:
        print(f"廣播 MODE_SET：mode={args.mode} delay={args.delay} ms → 等起播", flush=True)
        mode_set_broadcast(ser, args.mode, args.delay)
        time.sleep(args.delay / 1000.0 + 0.4)
    elif args.mode >= 0:
        print("dry-run：唔送 MODE_SET（板上要有 mode 在跑才量得到）", flush=True)

    rows = []
    alive = list(addrs)
    t_start = time.perf_counter()
    print(f"\n{'t(s)':>8} " + " ".join(f"{'0x%04X' % a:>26}" for a in addrs) +
          "   skew(ms)", flush=True)
    for i in range(args.samples):
        if i > 0:
            # 目標時刻 = i × interval（第 0 輪即刻取樣）
            time.sleep(max(0.0, i * args.interval - (time.perf_counter() - t_start)))
        now_s = time.perf_counter() - t_start
        got = {}
        for a in alive:
            g = mode_get(ser, rd, a, args.timeout)
            if g is None:                       # 一次重試（轉寄偶發失幀）
                g = mode_get(ser, rd, a, args.timeout)
            got[a] = g
        cells, starts = [], {}
        for a in addrs:
            g = got.get(a)
            if g is None:
                cells.append(f"{'冇回覆':>26}")
                continue
            elapsed, host_mid, mid, running, rtt = g
            start_ms = host_mid * 1000.0 - elapsed
            # 慢樣本（轉寄重傳）的中點偏幾百 ms → 只顯示，唔入統計
            if rtt <= args.rtt_max:
                starts[a] = start_ms
                cells.append(f"id={mid:>3} el={elapsed / 1000:9.3f}s st={start_ms:10.1f}")
            else:
                cells.append(f"id={mid:>3} el={elapsed / 1000:9.3f}s 慢rtt={rtt * 1000:.0f}ms")
        skews = ""
        if len(starts) >= 2:
            base = starts.get(addrs[0])
            if base is not None:
                skews = " ".join(f"{starts[a] - base:+.1f}" for a in addrs[1:] if a in starts)
        print(f"{now_s:>8.1f} " + " ".join(cells) + f"   {skews}", flush=True)
        rows.append({"t_s": round(now_s, 2),
                     **{f"start_{a:04X}": round(starts[a], 2) for a in starts}})

    # ── 摘要：每塊板 start 的斜率 ＝ 相對 master 時鐘的漂移 ──
    print("\n—— 摘要 ——", flush=True)
    series = {}
    for a in addrs:
        pts = [(r["t_s"], r[f"start_{a:04X}"]) for r in rows if f"start_{a:04X}" in r]
        if len(pts) >= 2:
            series[a] = pts
    if len(series) < 2:
        print("樣本不足（有板冇回覆）", flush=True)
        return 1
    t_first, t_last = rows[0]["t_s"], rows[-1]["t_s"]
    base = addrs[0]
    base_map = dict(series.get(base, []))
    for a in addrs:
        pts = series.get(a)
        if not pts:
            continue
        # 用**線性擬合**而唔係首尾兩點：單次樣本有 ±2–3 ms 轉寄抖動，
        # 首尾差值會把噪聲當成漂移（2 分鐘時曾誤報 +34 ppm）。
        diff = [(t, v - base_map[t]) for t, v in pts if t in base_map]
        if len(diff) < 3:
            continue
        mt = sum(t for t, _ in diff) / len(diff)
        mv = sum(v for _, v in diff) / len(diff)
        den = sum((t - mt) ** 2 for t, _ in diff)
        num = sum((t - mt) * (v - mv) for t, v in diff)
        slope = (num / den) if den else 0.0            # ms/s
        resid = [v - (mv + slope * (t - mt)) for t, v in diff]
        sd = (sum(r * r for r in resid) / len(resid)) ** 0.5
        first, last = diff[0][1], diff[-1][1]
        print(f"0x{a:04X}: 相對 0x{base:04X} 起播差 {first:+.1f} → {last:+.1f} ms"
              f"（擬合 {slope * 60:+.2f} ms/min ⇒ {slope * 1000:+.1f} ppm、"
              f"殘差 sd {sd:.2f} ms、n={len(diff)}）", flush=True)
    if args.csv:
        # 欄位固定：每一輪可能有一塊板冇回覆（該 key 缺），唔可以拿第一行做 fieldnames。
        fields = ["t_s"] + [f"start_{a:04X}" for a in addrs]
        with open(args.csv, "w", newline="", encoding="utf-8") as fh:
            w = csv.DictWriter(fh, fieldnames=fields, restval="")
            w.writeheader()
            w.writerows(rows)
        print(f"\nCSV → {args.csv}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
