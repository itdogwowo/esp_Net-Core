#!/usr/bin/env python3
"""fpslab_assets.py — 把一個 project 的 data/pixel 資產用 NC4 FILE 推上板（USB，唔經 WebMaster）。

FPS 長跑本身唔一定要資產（render 節拍照跑，`n` 照樣增長，只係 `frames`=0、
`starved` 一直加）。要量「每一格真的有生產」，就把 mode 資產上傳，再 reload。

用法：
    python3 modules/lab/fps_sync_lab/fpslab_assets.py \
        --port /dev/cu.usbmodemXXXX \
        --src ports/project/S3/ESP32-S3-SuperMini-16lane/data/pixel [--no-reload]

做完 `0xF06F` reload（唔 reload 就 reboot 一次）。
"""
from __future__ import annotations

import argparse
import struct
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
TOOLS = ROOT / "tools"
sys.path.insert(0, str(TOOLS))
from nc4_demux import Reader, pack  # noqa: E402

CMD_RELOAD = 0xF06F
CMD_RELOAD_RSP = 0xF070


def main() -> int:
    ap = argparse.ArgumentParser(description="用 NC4 FILE 上傳 pixel 資產（lab）")
    ap.add_argument("--port", required=True)
    ap.add_argument("--src", required=True, help="project 的 data/pixel 目錄")
    # ⚠ store-relative（nc4_file.py 慣例）："/pixel" → 裝置 /data/pixel
    ap.add_argument("--base", default="/pixel", help="裝置上的目的地（store-relative；預設 /pixel）")
    ap.add_argument("--no-reload", action="store_true")
    args = ap.parse_args()

    src = Path(args.src).resolve()
    if not src.is_dir():
        print(f"冇這個目錄：{src}")
        return 2
    files = sorted(p for p in src.rglob("*") if p.is_file())
    if not files:
        print("目錄內冇檔案")
        return 2

    # 先建目錄（FILE_MKDIR 連父目錄）
    dirs = sorted({str((Path(args.base) / p.relative_to(src)).parent) for p in files})
    for d in dirs:
        r = subprocess.run([sys.executable, str(TOOLS / "nc4_file.py"),
                            "--port", args.port, "mkdir", d],
                           capture_output=True, text=True)
        if r.returncode != 0:
            print(f"mkdir {d} 失敗：{r.stdout}{r.stderr}")
            return 1

    for p in files:
        remote = str(Path(args.base) / p.relative_to(src))
        r = subprocess.run([sys.executable, str(TOOLS / "nc4_file.py"),
                            "--port", args.port, "put", str(p), remote],
                           capture_output=True, text=True)
        print((r.stdout or r.stderr).strip())
        if r.returncode != 0:
            return 1

    if args.no_reload:
        print("--no-reload：記得 reboot 或送 0xF06F")
        return 0

    import serial
    with serial.Serial(args.port, 115200, timeout=0.2) as s:
        time.sleep(0.4)
        s.reset_input_buffer()
        s.write(pack(CMD_RELOAD))
        f = Reader(s).wait_for({CMD_RELOAD_RSP}, 5.0)
        print("reload：", "OK" if f is not None else "冇回覆（reboot 一次亦可）")
    return 0 if f is not None else 1


if __name__ == "__main__":
    raise SystemExit(main())
