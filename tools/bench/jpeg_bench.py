#!/usr/bin/env python3
"""0xF090 JPEGBENCH：板上 esp_new_jpeg 解碼速度（--tests 映像、CP-F）。

先將 modules/lab/data/jpeg_bench/*.jpg 上載去 /data/jpeg_bench（NC4 FILE 用
`/jpeg_bench/...`）。每張圖 *reps* 次全新 decoder handle，只計 jpeg_dec_process，
輸出 RGB565_LE，並用 FNV-1a 檢查每次 output 一樣。

用法：
  python3 tools/bench/jpeg_bench.py --port /dev/cu.usbmodem10X --addr 0x9830 --reps 10
  python3 tools/bench/jpeg_bench.py ... --decoder esp_jpeg   # 對照 decoder
  python3 tools/bench/jpeg_bench.py ... --raw     # 直接印裝置 JSON

--decoder：new（esp_new_jpeg 1.0.2，預設）／esp_jpeg（TJpgDec 1.3.2）／
libjpeg（libjpeg-turbo 3.2.0~1）。全部輸出 RGB565_LE；med 是完整 decode call，
cmed 是 decode 核心（定義見頂層 timing）。
"""
import argparse
import json
import struct
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from nc4_demux import Reader, open_serial, pack  # noqa: E402

CMD_REQ = 0xF090
CMD_RSP = 0xF091


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--addr", type=lambda v: int(v, 0), required=True)
    ap.add_argument("--reps", type=int, default=5)
    ap.add_argument("--decoder", choices=["new", "esp_jpeg", "libjpeg"], default="new")
    ap.add_argument("--timeout", type=float, default=30.0)
    ap.add_argument("--raw", action="store_true")
    a = ap.parse_args()

    reps = max(1, min(64, a.reps))
    with open_serial(a.port, 115200) as s:
        time.sleep(0.5)
        dec = {"new": 0, "esp_jpeg": 1, "libjpeg": 2}[a.decoder]
        s.write(pack(CMD_REQ, struct.pack("<HB", reps, dec), a.addr))
        f = Reader(s).wait_for({CMD_RSP}, a.timeout)
    if f is None:
        print("冇收到 0xF091 回覆（板 idle？映像係 --tests？有冇 /data/jpeg_bench/*.jpg？）",
              file=sys.stderr)
        return 1
    try:
        obj = json.loads(f[1].decode("utf-8", "replace"))
    except Exception:
        print(f[1].decode("utf-8", "replace"))
        return 0
    if a.raw:
        print(json.dumps(obj, ensure_ascii=False, indent=2))
        return 0
    if "err" in obj:
        print(json.dumps(obj, ensure_ascii=False))
        return 1
    print(f"dec {obj.get('dec')} {obj.get('ver')}  reps={obj.get('reps')}")
    print(f"timing: {obj.get('timing')}")
    print(f"{'file':<30} {'w':>4} {'h':>4} {'in B':>8} {'med us':>8} {'core us':>8} {'fps':>6}  chk")
    for it in obj.get("items", []):
        if "err" in it:
            print(f"{it.get('f', '?'):<30} ERR {it['err']}")
            continue
        print(f"{it['f']:<30} {it['w']:>4} {it['h']:>4} {it['in']:>8} "
              f"{it['med']:>8} {it.get('cmed', 0):>8} {it['fps']:>6.1f}  "
              f"{it['chk']} stable={it.get('stable')}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
