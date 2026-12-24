#!/usr/bin/env python3
"""0xF094 RAWSDBENCH：SD 卡 raw RGB565_BE frame 直上 ST7789（跳過 JPEG decode）；回覆 0xF091。

需要 --tests 映像（jpeg_bench lab）。先將 raw 檔上載去 /data：
  python3 tools/nc4_file.py --port <P> --addr 0x9830 claim
  python3 tools/nc4_file.py --port <P> --addr 0x9830 put \
      modules/lab/data/jpeg_bench/raw_snow_320x240_rgb565be.bin \
      /raw_snow_320x240_rgb565be.bin
裝置第一次會由 /data 同名檔 copy 去 /sd（/sd 只讀，NC4 FILE 唔寫得）。
量測流程：read-only fread → 停 lvgl_task＋render_task（唯一 panel writer）→
fread → nc_tft_submit(RGB565_BE) → 重開 → 回覆。完後畫面留最後一張 raw；
叫一次 reboot 返 UI。

用法：
  python3 tools/bench/rawsd_bench.py --port /dev/cu.usbmodem10X --addr 0x9830 --frames 20
  python3 tools/bench/rawsd_bench.py ... --pipe --nbuf 4   # PSRAM 多 buffer 重疊版 0xF096
  python3 tools/bench/rawsd_bench.py ... --raw
"""
import argparse
import json
import struct
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from nc4_demux import Reader, open_serial, pack  # noqa: E402

CMD_REQ = 0xF094
CMD_RSP = 0xF091  # 同 JPEGBENCH 共用 reply cmd


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--addr", type=lambda v: int(v, 0), required=True)
    ap.add_argument("--frames", type=int, default=20)
    ap.add_argument("--pipe", action="store_true", help="0xF096：PSRAM 多 buffer 重疊版")
    ap.add_argument("--nbuf", type=int, default=4)
    ap.add_argument("--timeout", type=float, default=120.0)
    ap.add_argument("--raw", action="store_true")
    a = ap.parse_args()

    frames = max(1, min(64, a.frames))
    payload = struct.pack("<H", frames)
    if a.pipe:
        cmd = 0xF096
        payload += bytes([max(2, min(8, a.nbuf))])
    else:
        cmd = CMD_REQ
    with open_serial(a.port, 115200) as s:
        time.sleep(0.5)
        s.write(pack(cmd, payload, a.addr))
        f = Reader(s).wait_for({CMD_RSP}, a.timeout)
    if f is None:
        print("冇收到 0xF091 回覆", file=sys.stderr)
        return 1
    txt = f[1].decode("utf-8", "replace")
    obj = json.loads(txt)
    if a.raw:
        print(json.dumps(obj, ensure_ascii=False, indent=2))
        return 0 if obj.get("ok") else 1
    if not obj.get("ok"):
        print(json.dumps(obj, ensure_ascii=False))
        return 1
    if a.pipe:
        print(f"PIPE nbuf={obj['nbuf']} frames={obj['frames']} got={obj['got']} "
              f"{obj['w']}x{obj['h']} {obj['bytes']} B/frame")
        print(f"read: med {obj['read_med']} us avg {obj['read_avg']}")
        print(f"sub : med {obj['sub_med']} us avg {obj['sub_avg']}")
        print(f"total {obj['total_us']} us → {obj['fps']:.1f} fps (read_err={obj['read_err']})")
        return 0
    print(f"raw {obj['w']}x{obj['h']} {obj['bytes']} B/frame, {obj['frames']} frames "
          f"(src {obj['src_frames']} frames)")
    print(f"read-only: med {obj['read_med']} us  {obj['read_fps']:.1f} fps   "
          f"(min {obj['read_min']} / avg {obj['read_avg']})")
    print(f"submit   : med {obj['sub_med']} us   (min {obj['sub_min']} / avg {obj['sub_avg']})")
    print(f"read+sub : med {obj['all_med']} us  {obj['fps']:.1f} fps   "
          f"(min {obj['all_min']} / avg {obj['all_avg']})")
    print(f"draws {obj['draws'][0]}→{obj['draws'][1]}; fail {obj['fail'][0]}→{obj['fail'][1]}; "
          f"restored={obj['restored']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
