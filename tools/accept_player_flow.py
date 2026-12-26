#!/usr/bin/env python3
"""accept_player_flow.py — CP-F LVGL→player_mix→render fullscreen flow 驗收。

前置（一次）：
  · 板子已 OTA 最新 tests build；已 `nc4_file.py claim`。
  · 板子停喺 UI `media` page（可用 /data/ui/action = `page.enter media`）。
  · /data/media/playtest.raw：320×240、2 frames、fps1（+ .json）；SD 有
    sdclip320.avi / sdseq320 / snow320.raw（0xF098 MEDIASCAN 見到）。
執行：
  python3 tools/accept_player_flow.py --port /dev/cu.usbmodem... --addr 0x9830
會檢查：SD 3 格式、播放中 LVGL pause（lv_n 凍結）、back 即停返 media page、
replay、無 lcd_dispatch（render_task 只有 lcd_out）、prestaged==pages_done、errors==0。
"""
import argparse
import json
import struct
import sys
import time

import serial

from nc4_demux import open_serial, pack, Reader

CID_DEFAULT = 0x9830
PPLAY, PSTOP, PSTATUS, MEDIASCAN = 0xF099, 0xF09A, 0xF09B, 0xF098
CMD_STATUS_GET, CMD_STATUS_RSP = 0x1101, 0x1102
HW_CTL = 0x1401


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--addr", type=lambda v: int(v, 0), default=CID_DEFAULT)
    args = ap.parse_args()
    cid = args.addr
    s = open_serial(args.port, 115200)
    time.sleep(0.2)
    rd = Reader(s)

    def status(keys):
        kb = keys.encode()
        s.write(pack(CMD_STATUS_GET, struct.pack("<H", len(kb)) + kb, cid))
        merged = {}
        for _ in range(32):
            f = rd.wait_for({CMD_STATUS_RSP}, 4)
            if f is None:
                return merged
            p = f[1]
            n = struct.unpack_from("<H", p)[0]
            merged.update(json.loads(p[2:2 + n].decode()))
            if len(p) < 2 + n + 1 or p[2 + n] == 0:
                break
        return merged

    def pstat():
        s.write(pack(PSTATUS, b"", cid))
        f = rd.wait_for({0xF091}, 4)
        return json.loads(f[1]) if f else None

    def play(uri, wait_s=8.0):
        s.write(pack(PPLAY, uri.encode(), cid))
        f = rd.wait_for({0xF091}, 4)
        assert f and json.loads(f[1]).get("queued") == 1, (uri, f)
        t0 = time.time()
        d = None
        while time.time() - t0 < wait_s:
            time.sleep(0.15)
            d = pstat()
            if d and d["busy"] == 0:
                return d, time.time() - t0
        return d, time.time() - t0

    def show(label, d):
        print(f"  {label}: busy={d['busy']} err={d['err']} done={d['done']}/{d['total']} {d['w']}x{d['h']}")

    fails = []

    def ok(cond, msg):
        print(("  PASS " if cond else "  FAIL ") + msg)
        if not cond:
            fails.append(msg)

    print("== boot/status ==")
    d = status("display").get("display")
    if not d:
        print("FAIL: 冇 display status"); return 1
    page0 = d["ui"]["page"]
    print(f"  page={page0} errors={d['ui']['errors']} lv_n={d['ui']['lv_n']} "
          f"prestaged={d['pipe'].get('prestaged')} pages={d['pipe']['pages_done']}")
    ok(page0 == "media", "board on UI media page")
    ok(d["ui"]["errors"] == 0, "ui.errors==0")
    ok(d["pipe"].get("prestaged") == d["pipe"]["pages_done"],
       "producer stage: prestaged==pages_done")

    print("== SD AVI / JPEG seq / raw ==")
    for uri in ("media://sd/sdclip320.avi", "media://sd/sdseq320",
                "media://sd/snow320.raw"):
        d, dt = play(uri)
        show(uri, d)
        ok(d and d["err"] == 0 and d["done"] == d["total"], f"{uri} complete")
        time.sleep(0.3)
        st = status("display").get("display", {})
        ok(st.get("ui", {}).get("page") == page0 and st.get("ui", {}).get("errors") == 0,
           f"{uri} returns to {page0} errors0")

    print("== slow /data raw: LVGL pause -> back stop ==")
    slow = None
    s.write(pack(MEDIASCAN, b"", cid))
    f = rd.wait_for({0xF091}, 10)
    if f:
        for e in json.loads(f[1]).get("items", []):
            if e.get("u", "").startswith("media://flash/") and int(e.get("fps", 9)) <= 2:
                slow = e["u"]
                break
    if slow is None:
        print("  FAIL: 找唔到 /data fps<=2 嘅 fixture（要上載 /data/media/playtest.raw, fps1/2frames）")
        fails.append("no slow fixture")
    else:
        s.write(pack(PPLAY, slow.encode(), cid))
        f = rd.wait_for({0xF091}, 4)
        ok(f is not None and json.loads(f[1]).get("queued") == 1, "PPLAY slow queued")
        t0 = time.time()
        samples = []
        for target in (0.3, 0.7, 1.1):
            while time.time() - t0 < target:
                time.sleep(0.02)
            st = status("display").get("display", {})
            p = pstat()
            samples.append((round(time.time() - t0, 2), p["busy"], p["done"],
                            st.get("ui", {}).get("lv_n"), st.get("ui", {}).get("page")))
        print("  samples:", samples)
        froze = all(x[1] == 1 for x in samples) and samples[0][3] == samples[-1][3]
        ok(froze, "LVGL paused during playback (lv_n frozen, busy=1)")
        # VBTN id0 back active-low: press 0 -> release 1
        s.write(pack(HW_CTL, bytes([8, 0, 0, 0, 0, 0]), cid)); time.sleep(0.05)
        s.write(pack(HW_CTL, bytes([8, 0, 0, 0, 1, 0]), cid))
        p = None
        for _ in range(12):
            time.sleep(0.15); p = pstat()
            if p and p["busy"] == 0:
                break
        show("after back", p)
        ok(p and p["busy"] == 0 and p["err"] == 0 and p["done"] < p["total"],
           "back stopped playback early (busy0 err0 done<total)")
        time.sleep(0.3)
        st = status("display").get("display", {})
        ok(st.get("ui", {}).get("page") == page0 and st.get("ui", {}).get("errors") == 0,
           "after back UI restored to media page errors0")

        print("== replay another ==")
        d, dt = play("media://sd/sdseq320")
        show("replay seq", d)
        ok(d and d["err"] == 0 and d["done"] == d["total"], "replay after back works")

    print("== render loop / counters ==")
    rt = status("rt").get("rt", [])
    names = [x["n"] for x in rt]
    ok("lcd_out" in names and "lcd_dispatch" not in names,
       "render display-only has only lcd_out (no lcd_dispatch)")
    for n in ("lcd_out", "lvgl_loop", "player_loop", "player_mix_loop", "read_loop", "decode_loop"):
        ok(n in names, f"runtime task {n}")
    st = status("display").get("display", {})
    ok(st.get("ui", {}).get("errors") == 0, "ui.errors==0 at end")
    ok(st.get("pipe", {}).get("prestaged") == st.get("pipe", {}).get("pages_done"),
       "prestaged==pages_done at end")
    print("  hwm:", [(x["n"], x["hwm"]) for x in rt
                     if x["n"] in ("lvgl_loop", "lcd_out", "player_loop",
                                   "player_mix_loop", "read_loop", "decode_loop")])

    s.close()
    print("\nACCEPT " + ("PASS" if not fails else f"FAIL ({len(fails)})"))
    return 0 if not fails else 1


if __name__ == "__main__":
    raise SystemExit(main())
