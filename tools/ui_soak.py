#!/usr/bin/env python3
"""UI soak：用 dev /ui/action 叫裝置非阻塞自測（test.pages N），再 poll status 到完成。

用法：
    python3 tools/ui_soak.py --port /dev/cu.usbmodem11201 --addr 0x9830 --cycles 20

為何要非阻塞：同步 200 次 page rebuild 會塞住 UI loop >5 s → task watchdog reboot
（2026-12-06 實測 rst=6）；固件改成每 tick 1 頁，呢支工具只係排程＋等結果。
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def run(cmd: list[str]) -> str:
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode != 0:
        raise SystemExit(f"command failed: {' '.join(cmd)}\n{p.stdout}\n{p.stderr}")
    return p.stdout


def status_json(port: str, addr: str, what: str) -> dict:
    out = run([sys.executable, str(ROOT / "tools" / "nc4.py"), "--port", port,
               "--addr", addr, "status", what])
    return json.loads(out)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", default="/dev/cu.usbmodem11201")
    ap.add_argument("--addr", default="0x9830")
    ap.add_argument("--kind", choices=["pages", "themes", "fonts", "input", "osd", "slider"], default="pages",
                    help="pages=rebuild 全部頁；themes=換 theme；fonts=重建字型（全部非阻塞）")
    ap.add_argument("--cycles", type=int, default=20)
    ap.add_argument("--timeout", type=float, default=0, help="秒；0 = cycles×10s")
    args = ap.parse_args()

    # OSD soak counters 喺 display 根，其餘喺 ui
    osd_kind = (args.kind == "osd")
    node = None
    left_key = {"pages": "selftest_left", "themes": "selftest_theme_left",
                "fonts": "selftest_font_left", "input": "selftest_input_left",
                "osd": "osd_soak_left", "slider": "selftest_slider_left"}[args.kind]
    count_key = {"pages": "selftest_pages", "themes": "selftest_themes",
                 "fonts": "selftest_fonts", "input": "selftest_inputs",
                 "osd": "osd_soak", "slider": "selftest_sliders"}[args.kind]
    fail_key = {"pages": "selftest_fails", "themes": "selftest_fails",
                "fonts": "selftest_fails", "input": "selftest_input_fails",
                "osd": None, "slider": "selftest_slider_fails"}[args.kind]

    disp0 = status_json(args.port, args.addr, "display")["display"]
    sys0 = status_json(args.port, args.addr, "sys")["sys"]
    if (disp0["ui"]["selftest_left"] != 0 or disp0["ui"]["selftest_theme_left"] != 0 or
            disp0["ui"]["selftest_font_left"] != 0 or disp0["ui"]["selftest_input_left"] != 0 or
            disp0["osd_soak_left"] != 0):
        print("裝置已有自測／soak 進行中；等佢完成先再跑")
        return 1
    print(f"baseline：heap={sys0['heap']} psram={sys0['h_ps']} "
          f"{args.kind}={(disp0 if osd_kind else disp0["ui"])[count_key]} errors={disp0['ui']['errors']} rst={sys0['rst']}")

    # 每次加 timestamp 令 action 檔 size 一定變（FAT mtime 解像度低，唔可以靠 mtime）
    with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False) as f:
        f.write(f"test.{args.kind} {args.cycles}\n# {time.time_ns()}\n")
        path = f.name
    run([sys.executable, str(ROOT / "tools" / "nc4_file.py"), "--port", args.port,
         "--addr", args.addr, "put", path, "/ui/action"])
    Path(path).unlink(missing_ok=True)

    timeout = args.timeout or max(30.0, args.cycles * 10.0)
    t0 = time.time()
    base_count = (disp0 if osd_kind else disp0["ui"])[count_key]
    # 先等裝置真正開始（file watcher 1 s；快嘅 soak 可能喺第一次 poll 前已完成）
    started = False
    while time.time() - t0 < 8.0:
        disp = status_json(args.port, args.addr, "display")["display"]
        node_d = disp if osd_kind else disp["ui"]
        if node_d[left_key] > 0 or node_d[count_key] > base_count:
            started = True
            break
        time.sleep(0.5)
    if not started:
        print("8s 內未觀察到 soak 開始（/ui/action 有冇上傳成功？）")
        return 1
    while True:
        disp = status_json(args.port, args.addr, "display")["display"]
        node_d = disp if osd_kind else disp["ui"]
        left = node_d[left_key]
        if left == 0:
            break
        if time.time() - t0 > timeout:
            print(f"timeout（>{timeout:.0f}s）；left={left}")
            return 1
        print(f"  {time.time() - t0:5.1f}s  {args.kind}={node_d[count_key]} left={left}")
        time.sleep(2)

    sys1 = status_json(args.port, args.addr, "sys")["sys"]
    node_f = disp if osd_kind else disp["ui"]
    fails = disp["ui"][fail_key] if fail_key is not None else 0
    delta = node_f[count_key] - base_count
    expect = args.cycles * (10 if args.kind == "pages" else 1)
    print(f"進度：+{delta}（預期 {expect}）")
    print(f"完成：{args.kind}={node_f[count_key]} fails={fails} "
          f"left={left} errors={disp['ui']['errors']} drops={disp['pipe']['drops']}")
    print(f"heap：{sys0['heap']} → {sys1['heap']}（Δ{sys1['heap'] - sys0['heap']} B）、"
          f"psram：{sys0['h_ps']} → {sys1['h_ps']}（Δ{sys1['h_ps'] - sys0['h_ps']} B）、"
          f"rst {sys0['rst']} → {sys1['rst']}")
    ok = (delta >= expect and fails == 0 and disp["ui"]["errors"] == 0 and
          disp["pipe"]["drops"] == 0 and sys0["rst"] == sys1["rst"])
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
