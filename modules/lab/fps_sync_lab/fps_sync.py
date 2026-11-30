#!/usr/bin/env python3
"""fps_sync.py — 多塊 MCU 的長時間 FPS／同步長跑（0xF081／0xF082）。

量的是「render 有冇忠實執行設定的播放間隔」同「有冇丟步」：
  · n（已記錄的幀間隔）對比「主機經過時間 / target_us」→ 丟了幾步（missing）
  · frames（render 實際推送的幀）→ 生產／消費節奏
  · overrun（時間緩衝都吸收唔到）、starved（環冇新格）、bad（間隔偏差 >20%）
  · 每塊板嘅實際速率（ppm）同**板與板之間**嘅相對漂移

「同步」的限制要講清楚：三塊板各自用自己嘅晶振（典型 ±10 ppm）。本工具只做
**同一刻清零、同一個時間窗**的比較，冇共同時鐘／VSYNC，所以板間相位會隨時間漂；
漂多少由 ppm 決定（10 ppm ≈ 36 ms/小時）。要真正鎖相，要靠一條硬同步線或由
master 廣播 frame tick —— 呢個係另一個測試，唔在本工具假裝做到。

用法：
    # 直接 USB（每塊板一個 port）
    fps_sync.py --dev /dev/cu.usbmodemA@0001 \\
                --dev /dev/cu.usbmodemB@0011 --hours 8 --interval 60

    # 經 1-wire 橋（一個 port、多個 ADDR；要 pixel 映像＋bridge 配置）
    fps_sync.py --dev /dev/cu.usbmodemM@0001 \\
                --dev /dev/cu.usbmodemM@0011 --dev /dev/cu.usbmodemM@0012

    # 先快速確認有冇 tick（5 秒）
    fps_sync.py --dev ... --seconds 5
"""
from __future__ import annotations

import argparse
import csv
import json
import statistics
import struct
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
from nc4_demux import ADDR_BROADCAST, Reader, open_serial, pack  # noqa: E402

CMD_FPS = 0xF081
RSP_FPS = 0xF082
# mp 既有指令（slave/schema/pixel.json）：**唔另開新指令**
CMD_MODE_SET = 0x3105      # mode_type u8, mode_id u8, start_delay_ms u16, brightness u8；冇 ACK
CMD_MODE_GET = 0x3103
RSP_MODE_GET = 0x3104      # mode_type u8, mode_id u8, elapsed_ms u32, total_ms u32, running u8
# 管線統計（pixel_paint_task 的 0xF071／0xF072 JSON；含 ring drops/full）
CMD_PIPE = 0xF071
RSP_PIPE = 0xF072


# 同一個 port 可能有多個 ADDR（經 1-wire 橋）。macOS 唔准同一個 tty 開兩次，
# 所以每個 port 只開一條 Serial＋一個 Reader，所有 Dev 共用（查詢是順序的）。
_PORTS: dict[str, tuple] = {}


def _port_open(port: str):
    ent = _PORTS.get(port)
    if ent is not None:
        return ent
    # open_serial：Windows 開 port 唔好拉 DTR／RTS（否則每次連線都 reset 板子）。
    s = open_serial(port, 115200, timeout=0.05)
    time.sleep(0.35)
    ent = (s, Reader(s))
    _PORTS[port] = ent
    return ent


def _ports_close_all() -> None:
    for s, _ in list(_PORTS.values()):
        try:
            s.close()
        except Exception:                                   # noqa: BLE001
            pass
    _PORTS.clear()


class Dev:
    """一塊板 = (port, addr)。同一個 port 可以有多個 addr（經橋）。"""

    def __init__(self, port: str, addr: int, label: str):
        self.port = port
        self.addr = addr
        self.label = label
        self.ser = None
        self.rd = None
        self.t0 = 0.0
        self.n0 = 0
        self.frames0 = 0
        self.last = None
        self.base = None          # reset 之後第一次讀數：overrun 等係累計值，要減
        self.pipe0 = None         # 0xF071 baseline（ring puts/drops/full）
        self.fail = 0
        self.first_phase_us = None

    def open(self) -> bool:
        if self.ser is not None:
            return True
        try:
            self.ser, self.rd = _port_open(self.port)
            return True
        except Exception as e:                              # noqa: BLE001
            print(f"{self.label}: 開 port 失敗 {e}", flush=True)
            self.ser = None
            return False

    def close(self) -> None:
        # port 由 _PORTS 共用；真正 close 喺程式結束時做（_ports_close_all）。
        self.ser = None

    def query(self, reset: bool = False, timeout: float = 3.0):
        if not self.open():
            self.fail += 1
            return None
        try:
            self.ser.reset_input_buffer()
            self.ser.write(pack(CMD_FPS, b"\x01" if reset else b"", self.addr))
            f = self.rd.wait_for({RSP_FPS}, timeout)
        except Exception:                                   # noqa: BLE001
            self.close()
            self.fail += 1
            return None
        if f is None:
            return None
        p = f[1]
        if len(p) < 2:
            return None
        n = struct.unpack_from("<H", p)[0]
        try:
            obj = json.loads(p[2:2 + n].decode("utf-8", "replace"))
        except json.JSONDecodeError:
            return None
        return obj if isinstance(obj, dict) else None


    def mode_set(self, mode: int, delay_ms: int = 0, brightness: int = 255) -> bool:
        """0x3105 MODE_SET（無 ACK；要確認就再 mode_get）。"""
        if not self.open():
            return False
        try:
            payload = bytes([1, mode & 0xFF]) + struct.pack("<H", delay_ms & 0xFFFF) + \
                      bytes([brightness & 0xFF])
            self.ser.write(pack(CMD_MODE_SET, payload, self.addr))
            return True
        except Exception:                                   # noqa: BLE001
            self.close()
            return False

    def mode_get(self, timeout: float = 2.0):
        """0x3103 MODE_GET → dict 或 None。"""
        if not self.open():
            return None
        try:
            self.ser.reset_input_buffer()
            self.ser.write(pack(CMD_MODE_GET, b"", self.addr))
            f = self.rd.wait_for({RSP_MODE_GET}, timeout)
        except Exception:                                   # noqa: BLE001
            self.close()
            return None
        if f is None or len(f[1]) < 11:
            return None
        p = f[1]
        return {
            "mode_type": p[0],
            "mode_id": p[1],
            "elapsed_ms": struct.unpack_from("<I", p, 2)[0],
            "total_ms": struct.unpack_from("<I", p, 6)[0],
            "running": p[10] != 0,
        }


    def pipe(self, timeout: float = 2.0):
        """0xF071 管線統計（0xF072 JSON）；唔支援（bridge 映像）回 None。"""
        if not self.open():
            return None
        try:
            self.ser.reset_input_buffer()
            self.ser.write(pack(CMD_PIPE, b"", self.addr))
            f = self.rd.wait_for({RSP_PIPE}, timeout)
        except Exception:                                   # noqa: BLE001
            self.close()
            return None
        if f is None:
            return None
        p = f[1]
        if len(p) < 2:
            return None
        n = struct.unpack_from("<H", p)[0]
        try:
            obj = json.loads(p[2:2 + n].decode("utf-8", "replace"))
        except json.JSONDecodeError:
            return None
        return obj if isinstance(obj, dict) else None


def parse_dev(spec: str, idx: int) -> Dev:
    """`PORT[@ADDR]` → Dev。addr 省略 = 廣播。"""
    if "@" in spec:
        port, a = spec.rsplit("@", 1)
        addr = int(a, 16)
        label = f"{Path(port).name}@0x{addr:04X}"
    else:
        port = spec
        addr = ADDR_BROADCAST
        label = f"{Path(port).name}@{idx}"
    return Dev(port, addr, label)


def summary(rows, devs, elapsed, target_us):
    print("\n—— 長跑摘要 ——", flush=True)
    print(f"主機經過 {elapsed/3600:.2f} h，樣本 {len({r['t_s'] for r in rows})}，"
          f"target {target_us} µs（{1e6/target_us:.2f} fps）")
    rates = []
    for d in devs:
        rr = [r for r in rows if r["dev"] == d.label]
        if not rr:
            print(f"{d.label}: 冇樣本")
            continue
        last = rr[-1]
        n = last["n"]
        frames = last["frames"]
        # 用**最後一個樣本的時間**做 expected，唔好用 loop 完之後的 elapsed：
        # 最後一次取樣之後 loop 會等（或者 break），兩者相差最多一個 interval，
        # 會令 missing／ppm 出現假偏差（2026-11-30 單板 smoke 撞到 +100 步）。
        t_ref = float(last["t_s"])
        expected = t_ref * 1e6 / target_us if target_us else 0
        missing = expected - n
        rate_ppm = ((n * target_us - t_ref * 1e6) / (t_ref * 1e6) * 1e6) if t_ref else 0
        phase_ms = n * target_us / 1000.0
        rates.append((d.label, rate_ppm, phase_ms))
        print(f"\n{d.label}")
        print(f"  intervals n={n}  frames={frames}  expected={expected:.0f}  "
              f"missing={missing:+.0f} 步")
        print(f"  avg={last['avg_us']} µs  sd={last['sd_us']}  "
              f"min={last['min_us']}  max={last['max_us']}")
        base = d.base or {}
        def delta(k):
            return int(last.get(k, 0)) - int(base.get(k, 0))
        print(f"  overrun={delta('overrun')}  catchup={delta('catchup')}  "
              f"starved={delta('starved')}  late={delta('late')}  bad={delta('bad')}"
              f"（由 reset 起計；0xF081 的 reset 只清 jit，唔清這些累計值）")
        print(f"  速率 {rate_ppm:+.1f} ppm（對主機時鐘）；相位 {phase_ms/1000:.3f} s")
        if last.get("mode_elapsed_ms") is not None:
            first = rr[0]
            print(f"  MODE elapsed={last['mode_elapsed_ms']} ms"
                  f"（第一個樣本 {first.get('mode_elapsed_ms')} ms）")
        if last.get("ring_drops") is not None:
            print(f"  ring drops={last['ring_drops']}  full={last['ring_full']}"
                  f"（0xF071，由 reset 起計）")
        if d.fail:
            print(f"  ⚠ 查詢失敗 {d.fail} 次（重連／掉線）")

    # MODE elapsed 的板間差 = 起播對齊 + 之後的晶振漂移（同一刻取樣）
    per_dev_last = {}
    per_dev_first = {}
    for r in rows:
        if r.get("mode_elapsed_ms") is None:
            continue
        per_dev_last[r["dev"]] = r["mode_elapsed_ms"]
        per_dev_first.setdefault(r["dev"], r["mode_elapsed_ms"])
    if len(per_dev_last) >= 2:
        spread0 = max(per_dev_first.values()) - min(per_dev_first.values())
        spread1 = max(per_dev_last.values()) - min(per_dev_last.values())
        print(f"\nMODE elapsed 板間差：第一個樣本 {spread0} ms → 最後 {spread1} ms"
              f"（start_delay 對齊＋晶振漂移）")
        for k, v in sorted(per_dev_last.items()):
            print(f"  {k}: {v} ms")

    if len(rates) >= 2:
        print("\n板間相對速率（ppm，正 = 這塊比對方快）:")
        for i in range(len(rates)):
            for j in range(i + 1, len(rates)):
                li, ri, _ = rates[i]
                lj, rj, _ = rates[j]
                print(f"  {li} − {lj} = {ri - rj:+.1f} ppm")
        phases = [p for _, _, p in rates]
        print(f"相位差（同一刻清零起計）最大 {max(phases) - min(phases):.1f} ms；"
              f"10 ppm ≈ 36 ms/小時 → 超過容差就要 resync。")


def main() -> int:
    ap = argparse.ArgumentParser(description="多板 FPS／同步長跑（0xF081）")
    ap.add_argument("--dev", action="append", default=[], metavar="PORT[@ADDR]",
                    help="可重複；省略 @ADDR = 廣播（直接 USB）")
    ap.add_argument("--hours", type=float, default=0.0)
    ap.add_argument("--seconds", type=float, default=0.0, help="短測（覆寫 --hours）")
    ap.add_argument("--interval", type=float, default=60.0, help="取樣秒數")
    ap.add_argument("--csv", default="/tmp/fps_sync.csv")
    ap.add_argument("--no-reset", action="store_true", help="唔先清零 0xF081")
    ap.add_argument("--check", action="store_true", help="只確認有冇 tick（5 秒）")
    ap.add_argument("--mode", type=int, default=-1,
                    help="開始前用 0x3105 MODE_SET 設定 mode id（3 板同一個）")
    ap.add_argument("--delay", type=int, default=0,
                    help="MODE_SET 的 start_delay_ms（同一刻送 → 同一個時間起播）")
    ap.add_argument("--brightness", type=int, default=255,
                    help="MODE_SET brightness 0-255；255=不改（本管線未支援，非 255 會 log）")
    ap.add_argument("--no-pipe", action="store_true",
                    help="唔讀 0xF071 管線統計（ring drops/full）")
    args = ap.parse_args()

    if not args.dev:
        ap.error("至少要一個 --dev")

    devs = [parse_dev(s, i + 1) for i, s in enumerate(args.dev)]
    duration = args.seconds if args.seconds > 0 else args.hours * 3600
    if args.check:
        duration = 5.0
    if duration <= 0:
        ap.error("需要 --hours 或 --seconds（--check 固定 5 s）")

    if args.mode >= 0:
        print(f"MODE_SET：mode={args.mode} delay={args.delay}ms brightness={args.brightness}")
        for d in devs:
            ok = d.mode_set(args.mode, args.delay, args.brightness)
            print(f"  {d.label}: {'已送' if ok else '送出失敗'}")
        # 等起播（delay + 一個 frame），再清零 counters
        time.sleep(args.delay / 1000.0 + 0.3)
        for d in devs:
            st = d.mode_get()
            print(f"  {d.label}: MODE_GET = {st}")

    print("清／讀 0xF081：", flush=True)
    target_us = 0
    for d in devs:
        st = d.query(reset=not args.no_reset)
        if st is None:
            print(f"  {d.label}: **沒有回覆**（pixel 任務未開？0xF081 只在 CONFIG_NETCORE_PIXEL）")
        else:
            target_us = target_us or int(st.get("target_us", 0))
            print(f"  {d.label}: target_us={st.get('target_us')} n={st.get('n')} "
                  f"frames={st.get('frames')} overrun={st.get('overrun')} "
                  f"starved={st.get('starved')}")
            d.last = st
    alive = [d for d in devs if d.last is not None]
    if not alive:
        return 1
    if args.check:
        time.sleep(duration)
        for d in alive:
            st = d.query()
            if st is None:
                print(f"  {d.label}: 5 秒後沒有回覆")
                continue
            dn = int(st.get("n", 0)) - int(d.last.get("n", 0))
            print(f"  {d.label}: +{dn} 個間隔 / {duration:.0f} s "
                  f"（{dn / duration:.1f} fps；avg {st.get('avg_us')} µs）")
        # check 模式照樣寫 CSV，方便對照
    if not target_us:
        print("target_us=0：render 未跑（節拍未起）→ 唔做長跑")
        return 1

    t0 = time.time()
    for d in alive:
        d.t0 = t0
        d.base = d.last
        d.pipe0 = None if args.no_pipe else d.pipe()
        d.n0 = int(d.last.get("n", 0))
        d.frames0 = int(d.last.get("frames", 0))
    t_end = t0 + duration

    rows = []
    next_sample = t0
    print(f"\n開始 {duration/3600:.2f} h 長跑（每 {args.interval:g} s 取樣，"
          f"CSV {args.csv}）", flush=True)
    with open(args.csv, "w", newline="") as fh:
        w = csv.writer(fh)
        w.writerow(["t_s", "dev", "addr", "n", "frames", "avg_us", "sd_us", "min_us",
                    "max_us", "bad", "overrun", "catchup", "starved", "late",
                    "phase_ms", "missing_steps", "ring_drops", "ring_full",
                    "mode_elapsed_ms", "mode_running"])
        while True:
            now = time.time()
            if now >= t_end:
                break
            if now < next_sample:
                time.sleep(min(1.0, next_sample - now))
                continue
            next_sample += args.interval
            t_rel = now - t0
            for d in alive:
                st = d.query()
                if st is None:
                    d.fail += 1
                    continue
                n = int(st.get("n", 0)) - d.n0
                frames = int(st.get("frames", 0)) - d.frames0
                expected = t_rel * 1e6 / target_us
                phase_ms = n * target_us / 1000.0
                pp = None if args.no_pipe else d.pipe()
                mg = d.mode_get()
                base_pipe = d.pipe0 or {}
                row = {
                    "t_s": round(t_rel, 1),
                    "dev": d.label,
                    "addr": f"0x{d.addr:04X}",
                    "n": n,
                    "frames": frames,
                    "avg_us": st.get("avg_us"),
                    "sd_us": st.get("sd_us"),
                    "min_us": st.get("min_us"),
                    "max_us": st.get("max_us"),
                    "bad": st.get("bad"),
                    "overrun": st.get("overrun"),
                    "catchup": st.get("catchup"),
                    "starved": st.get("starved"),
                    "late": st.get("late"),
                    "phase_ms": round(phase_ms, 2),
                    "missing_steps": round(expected - n, 1),
                    "ring_drops": (pp.get("drops", 0) - base_pipe.get("drops", 0))
                                  if pp else None,
                    "ring_full": (pp.get("full", 0) - base_pipe.get("full", 0))
                                 if pp else None,
                    "mode_elapsed_ms": mg.get("elapsed_ms") if mg else None,
                    "mode_running": (1 if (mg and mg.get("running")) else 0) if mg else None,
                }
                w.writerow([row[k] for k in ("t_s", "dev", "addr", "n", "frames",
                                             "avg_us", "sd_us", "min_us", "max_us",
                                             "bad", "overrun", "catchup", "starved",
                                             "late", "phase_ms", "missing_steps",
                                             "ring_drops", "ring_full",
                                             "mode_elapsed_ms", "mode_running")])
                rows.append(row)
            # 長跑時程式可能被 SIGKILL／拔線；每輪 flush，CSV 唔會只留在 Python 緩衝
            fh.flush()
            if rows:
                tail = "  ".join(f"{r['dev']}: n={r['n']} miss={r['missing_steps']:+.0f}"
                                 for r in rows[-len(alive):])
                print(f"[{t_rel/60:7.1f} min] {tail}", flush=True)

    elapsed = time.time() - t0
    if rows:
        summary(rows, alive, elapsed, target_us)
    _ports_close_all()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
