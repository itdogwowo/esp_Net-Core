#!/usr/bin/env python3
"""soak.py — bridge 轉寄路徑的長時間浸泡測試（Master 單板；唔需要 Slave）。

每 `--period` 秒送 `--burst` 個 4,115 B（＝OTA WRITE 大小）幀去死位址，
之後讀 `status sys/net`，記錄：
  · up_s（有冇 reboot）、rst
  · uart0 link frames/bytes/drops
  · uart0 bus max_dlen/max_ok/crc_err（有 Slave 時應該上升；冇 Slave 時通常 0）
  · usb0 crc_err（洪水時有機會 +，stop-and-wait OTA 唔會）
  · heap / echo_drop

用途：出 Slave 之前，用真機長時間壓住「USB→master→UART」同 USJ 路徑，
睇有冇累積 drop／CRC error／reboot／leak。

用法：
    python3 modules/lab/onewire_ota_lab/soak.py --port /dev/cu.usbmodemX --minutes 30
    python3 modules/lab/onewire_ota_lab/soak.py --port … --minutes 2 --period 5   # 快測
"""
from __future__ import annotations

import argparse
import struct
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parent))

from nc4_demux import Reader, pack  # noqa: E402
from owlab import status  # noqa: E402

FRAME_PAYLOAD = 4096          # OTA_WRITE 的 data 長度；總幀 = 9+4+4096+4 = 4,113 B


def make_frame(addr: int) -> bytes:
    payload = struct.pack("<I", 0) + bytes(FRAME_PAYLOAD)   # offset(u32) + data
    return pack(0x2002, payload, addr)


def burst(port: str, frame: bytes, n: int) -> tuple[int, float]:
    """送 n 幀；回 (實際送出, 秒)。同時開一個 thread 讀走 IN，避免 IN FIFO 影響。"""
    import serial
    s = serial.Serial(port, 115200, timeout=0.05, write_timeout=15)
    time.sleep(0.3)
    stop = threading.Event()

    def drain() -> None:
        while not stop.is_set():
            s.read(4096)

    th = threading.Thread(target=drain, daemon=True)
    th.start()
    sent = 0
    t0 = time.time()
    try:
        for _ in range(n):
            s.write(frame)
            sent += 1
    except Exception as e:                                   # noqa: BLE001
        print(f"  burst 中斷：{e}", flush=True)
    dt = time.time() - t0
    stop.set()
    time.sleep(0.1)
    s.close()
    return sent, dt


def read_status(port: str, addr: int = 0x0001):
    sysd = status(port, "sys", addr, timeout=2.0, verbose=False)
    netd = status(port, "net", addr, timeout=2.0, verbose=False)
    if sysd is None or netd is None:
        return None
    s = sysd.get("sys", sysd)
    n = netd.get("net", netd)
    u = next((b for b in n.get("bus", []) if b.get("name") == "uart0"), None)
    ub = next((b for b in n.get("bus", []) if b.get("name") == "usb0"), None)
    l = next((x for x in n.get("links", {}).get("links", []) if x.get("name") == "uart0"), None)
    return {
        "up_s": s.get("up_s"), "rst": s.get("rst"), "heap": s.get("heap"),
        "uart_frames": l.get("frames") if l else None,
        "uart_bytes": l.get("bytes") if l else None,
        "uart_drops": l.get("drops") if l else None,
        "bus_max_dlen": u.get("max_dlen") if u else None,
        "bus_max_ok": u.get("max_ok") if u else None,
        "bus_crc": u.get("crc_err") if u else None,
        "usb_crc": ub.get("crc_err") if ub else None,
        "echo_drop": n.get("links", {}).get("echo_drop"),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="bridge 轉寄路徑浸泡測試（lab）")
    ap.add_argument("--port", required=True)
    ap.add_argument("--addr", default="00F0", help="死位址（只轉寄、唔會有人回）")
    ap.add_argument("--minutes", type=float, default=30.0)
    ap.add_argument("--period", type=float, default=10.0, help="每幾秒一輪")
    ap.add_argument("--burst", type=int, default=8, help="每輪送幾多個 4 KB 幀")
    args = ap.parse_args()

    addr = int(args.addr, 16)
    frame = make_frame(addr)
    print(f"soak：{args.minutes:g} min、每 {args.period:g}s 送 {args.burst} 幀"
          f"（{len(frame)} B／幀，addr 0x{addr:04X}）", flush=True)
    base = read_status(args.port)
    if base is None:
        print("開頭讀唔到 status → 停")
        return 2
    print("baseline:", base, flush=True)

    t_end = time.time() + args.minutes * 60
    cycles = sent_total = fails = reboots = 0
    last = base
    t_start = time.time()
    while time.time() < t_end:
        t0 = time.time()
        sent, dt = burst(args.port, frame, args.burst)
        sent_total += sent
        st = read_status(args.port)
        cycles += 1
        if st is None:
            fails += 1
            print(f"[{time.time() - t_start:7.1f}s] burst {sent} 幀（{dt:.2f}s）"
                  f" → status 冇回覆（累計 fail {fails}）", flush=True)
        else:
            if last and st["up_s"] is not None and last["up_s"] is not None and \
                    st["up_s"] < last["up_s"]:
                reboots += 1
                print(f"[{time.time() - t_start:7.1f}s] **reboot 偵測**"
                      f" up_s {last['up_s']}→{st['up_s']} rst={st['rst']}", flush=True)
            print(f"[{time.time() - t_start:7.1f}s] burst {sent}/{args.burst}"
                  f"（{dt:.2f}s）up={st['up_s']}s heap={st['heap']} "
                  f"uart_frames={st['uart_frames']} bytes={st['uart_bytes']} "
                  f"drops={st['uart_drops']} usb_crc={st['usb_crc']} "
                  f"echo_drop={st['echo_drop']} bus(ok={st['bus_max_ok']},"
                  f"dlen={st['bus_max_dlen']},crc={st['bus_crc']})", flush=True)
            last = st
        sleep = args.period - (time.time() - t0)
        if sleep > 0:
            time.sleep(sleep)

    print(f"\n—— soak 摘要（{args.minutes:g} min）——")
    print(f"cycles={cycles} sent_frames={sent_total} "
          f"({sent_total * len(frame) / 1024:.0f} KiB) status_fail={fails} reboots={reboots}")
    if last and base:
        def d(k):
            return (last.get(k) or 0) - (base.get(k) or 0)
        print(f"uart link：frames +{d('uart_frames')} bytes +{d('uart_bytes')} "
              f"drops +{d('uart_drops')}")
        print(f"usb crc_err：+{d('usb_crc')}；uart bus crc：+{d('bus_crc')}；"
              f"echo_drop：+{d('echo_drop')}")
        print(f"heap：{base.get('heap')} → {last.get('heap')}")
    print("PASS" if (fails == 0 and reboots == 0) else "CHECK（有 fail／reboot，睇上面）")
    return 0 if (fails == 0 and reboots == 0) else 1


if __name__ == "__main__":
    raise SystemExit(main())
