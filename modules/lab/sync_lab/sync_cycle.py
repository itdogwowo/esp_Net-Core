#!/usr/bin/env python3
"""多板同步輪播：由主機每段廣播 MODE_SET，令所有板在同一刻切段。

為什麼要主機驅動：`auto_play` 是每塊板自己的 1 秒計時器，開機時刻不同就會各走各；
由主機廣播就係「同一個時間點、同一個 mode id」，所有板一齊切。

用法：
    python3 modules/lab/sync_lab/sync_cycle.py --port /dev/cu.usbmodem11401 \\
        --modes 23,24,25,21 --segment-ms 1000 --cycles 3
    # 加 --measure 就逐段印出每塊板的 mode／elapsed（0x3103）

注意（2026-12-03 實測）：
  · `MODE_GET`(0x3103) 在「由 registry 起播」路徑會回 mode 0；
    所以本工具以 0xF079 的 `mode` 為準，0x3103 只用來看 elapsed。
  · 只有插 USB 那塊板有電（本實驗環境）→ 三機測試前要三塊都接電源。
  · B 板的 elapsed 計數器偏快約 1.3×，elapsed 只可以同板自己比較，唔可以跨板。
"""
import argparse
import struct
import sys
import time

sys.path.insert(0, "tools")
from nc4_demux import pack, Reader, open_serial  # noqa: E402

CMD_MODE_SET = 0x3105
CMD_MODE_GET = 0x3103
RSP_MODE_GET = 0x3104


def mode_get(ser, rd, addr, timeout=1.5):
    ser.write(pack(CMD_MODE_GET, b"", addr))
    f = rd.wait_for({RSP_MODE_GET}, timeout)
    if f is None or len(f[1]) < 6:
        return None
    return (f[1][1], struct.unpack_from("<I", f[1], 2)[0] / 1000.0)


def main() -> int:
    ap = argparse.ArgumentParser(description="多板同步輪播（主機廣播 MODE_SET）")
    ap.add_argument("--port", required=True)
    ap.add_argument("--modes", default="23,24,25,21", help="逗號分隔的 mode id（預設 R,G,B,rainbow）")
    ap.add_argument("--segment-ms", type=int, default=1000, help="每段毫秒（預設 1000）")
    ap.add_argument("--cycles", type=int, default=1, help="跑幾個循環（0=無限）")
    ap.add_argument("--addrs", default="0x0001,0x0011,0x0012", help="量測用的 cID")
    ap.add_argument("--brightness", type=int, default=255)
    ap.add_argument("--measure", action="store_true", help="逐段印出每塊板的 mode／elapsed")
    args = ap.parse_args()

    modes = [int(x, 0) for x in args.modes.split(",") if x.strip()]
    addrs = [int(x, 16) for x in args.addrs.split(",") if x.strip()]
    period = max(50, args.segment_ms) / 1000.0

    with open_serial(args.port, 115200) as ser:
        time.sleep(0.3)
        ser.reset_input_buffer()
        rd = Reader(ser)
        n = 0
        while args.cycles == 0 or n < args.cycles:
            for mid in modes:
                t0 = time.perf_counter()
                ser.write(pack(CMD_MODE_SET, struct.pack("<BBHB", 1, mid, 0, args.brightness), 0xFFFF))
                if args.measure:
                    time.sleep(min(0.6, period * 0.6))
                    rows = []
                    for a in addrs:
                        r = mode_get(ser, rd, a)
                        rows.append("—" if r is None else "m%d %.2fs" % r)
                    print("mode %-3d  %s" % (mid, "  ".join(rows)), flush=True)
                else:
                    print("mode %d" % mid, flush=True)
                rest = period - (time.perf_counter() - t0)
                if rest > 0:
                    time.sleep(rest)
            n += 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
