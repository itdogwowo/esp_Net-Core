#!/usr/bin/env python3
"""accept3.py — 三機驗收（同步＋轉寄 OTA）的一站式工具。

現時台面通常只有 master＋一塊 slave 插 USB（用家最多兩條 USB），第三塊
（Slave A）只靠 ESP-NOW／單線在線。呢支工具統一由 master 的 USB port 出發：

    python3 modules/lab/onewire_ota_lab/accept3.py identify
    python3 modules/lab/onewire_ota_lab/accept3.py sync --port COM15 \
        --addrs 0001,0011,0012 --mode 20 --delay 1500 --samples 6 --interval 5
    python3 modules/lab/onewire_ota_lab/accept3.py ota --port COM15 --addr 0x0012 \
        --image artifacts/ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane-espnow.bin \
        --chunk 4096

檢查項目
--------
* identify：逐個 USB port 讀 `status sys`（broadcast），列出 cID／fw／app／up。
* sync：master 廣播一次 `MODE_SET(mode, delay)` → 跟住每 round 逐個 cID 讀
  `MODE_GET`（elapsed 是裝置本地時鐘；slave 經 master 轉寄都讀得到）。
  自動計：同一 round 內「各板 elapsed − master elapsed」＝相位差（ms）。
* ota：包 `tools/ota.py` 推 image，推完再 broadcast `status sys` 驗證目標
  cID 的 `app` 有冇變（前後對照）。

⚠ 前提
------
1. master 的 config 要 route 去目標（ESP-NOW master 或單線 master 均可）；
   呢支工具只經 master USB 發幀，橋上行為由 config 決定。
2. 三塊板要**同一個 mode 資產**（sync modes 20/21/22）；唔同資產時 `MODE_GET`
   仍然讀得到，但 LED 內容可能唔同。
3. `MODE_SET` 冇 ACK；`sync` 會喺第一個 round 順便驗證 mode_id 有冇轉。
"""
from __future__ import annotations

import argparse
import json
import struct
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
from nc4_demux import ADDR_BROADCAST, Reader, open_serial, pack  # noqa: E402

STATUS_GET = 0x1101
STATUS_RSP = 0x1102
CMD_IDENTIFY_REQ = 0x100D
CMD_IDENTIFY_RSP = 0x100E
DISC_VER = 1
CMD_MODE_SET = 0x3105
CMD_MODE_GET = 0x3103
RSP_MODE_GET = 0x3104

MASTER = 0x0001
SLAVE_A = 0x0011
SLAVE_B = 0x0012
DEFAULT_ADDRS = f"{MASTER:04X},{SLAVE_A:04X},{SLAVE_B:04X}"


def say(msg: str = "") -> None:
    print(msg, flush=True)


def parse_addrs(text: str) -> list[int]:
    """`0001,0011,0012`／`0x0001,...` → cID 清單。

    ⚠ `int(tok, 0)` 唔可以處理 `0001`（前導 0 在 base 0 之下係「八進位」語法錯誤），
    而 runbook 寫嘅正正係四位十六進位 → 一律當 **十六進位** 解析（cID 就係 hex）。
    """
    out = []
    for tok in text.split(","):
        tok = tok.strip()
        if not tok:
            continue
        if tok.lower().startswith("0x"):
            tok = tok[2:]
        out.append(int(tok, 16))
    return out


def status_sys(ser, rd, addr: int, timeout: float = 2.0):
    payload = struct.pack("<H", 3) + b"sys"
    ser.write(pack(STATUS_GET, payload, addr))
    f = rd.wait_for({STATUS_RSP}, timeout)
    if f is None:
        return None
    p = f[1]
    n = struct.unpack_from("<H", p)[0]
    try:
        return json.loads(p[2:2 + n].decode("utf-8", "replace")).get("sys")
    except json.JSONDecodeError:
        return None


def mode_get(ser, rd, addr: int, timeout: float = 0.6):
    ser.write(pack(CMD_MODE_GET, b"", addr))
    f = rd.wait_for({RSP_MODE_GET}, timeout)
    if f is None:
        return None
    p = f[1]
    if len(p) < 2 + 4 + 4 + 1:
        return None
    return {
        "mode_type": p[0],
        "mode_id": p[1],
        "elapsed_ms": struct.unpack_from("<I", p, 2)[0],
        "total_ms": struct.unpack_from("<I", p, 6)[0],
        "running": p[10],
    }


def open_com(port: str):
    ser = open_serial(port, 115200, timeout=0.05)
    time.sleep(0.45)
    ser.reset_input_buffer()
    return ser, Reader(ser)


def search_identify(ser, rd, reply_cid: int = 0x0001,
                   timeout_ms: int = 300, force: int = 1) -> list[dict]:
    """0x100D 搜尋掃描：廣播點名 → 收 0x100E（唔使事先知 cid）。

    FF 政策（2026-12-01）：廣播 STATUS_GET 已經 DROP；只有 0x100D 會令節點回覆，
    而且回覆係抖動後單播 reply_cid。force=1 強制繞過 FF 節流。
    """
    payload = struct.pack("<BHHB", DISC_VER, reply_cid & 0xFFFF,
                          timeout_ms & 0xFFFF, 1 if force else 0)
    ser.reset_input_buffer()
    ser.write(pack(CMD_IDENTIFY_REQ, payload, ADDR_BROADCAST))
    ser.flush()
    end = time.time() + timeout_ms / 1000.0 + 0.12
    nodes: list[dict] = []
    while time.time() < end:
        fr = rd.poll(min(0.02, end - time.time()))
        if not fr:
            continue
        cmd, data = fr
        if cmd != CMD_IDENTIFY_RSP or len(data) < 26 or data[0] != DISC_VER:
            continue
        nid = struct.unpack_from("<H", data, 1)[0]
        if any(n["cid"] == nid for n in nodes):
            continue
        nodes.append({
            "cid": nid,
            "role": data[3],
            "mac": ":".join(f"{b:02X}" for b in data[4:10]),
            "fw": struct.unpack_from("<I", data, 10)[0],
            "app": struct.unpack_from("<I", data, 14)[0],
            "up_s": struct.unpack_from("<I", data, 18)[0],
            "caps": struct.unpack_from("<I", data, 22)[0],
        })
    return nodes


def cmd_identify(args) -> int:
    import serial.tools.list_ports as lp
    ports = [p for p in lp.comports() if "303A" in (p.hwid or "")]
    if not ports:
        say("冇 ESP32 USB port（303A:xxxx）")
        return 1
    say(f"USB 板：{len(ports)} 塊")
    ok = 0
    for p in ports:
        try:
            ser, rd = open_com(p.device)
        except Exception as e:                    # noqa: BLE001
            say(f"  {p.device}: 開唔到（{type(e).__name__}）")
            continue
        try:
            nodes = search_identify(ser, rd, timeout_ms=args.timeout_ms)
            if not nodes:
                # 舊 firmware 未支援 0x100D：fallback 舊廣播 status
                st = status_sys(ser, rd, ADDR_BROADCAST, 1.5)
                if st is None:
                    say(f"  {p.device}: 冇回覆（bootloader／未起？舊 firmware 亦冇 status）")
                    continue
                say(f"  {p.device}: cid=0x{st.get('cid', 0):04X} fw={st.get('fw')} "
                    f"app={st.get('app')} up={st.get('up_s')}s rst={st.get('rst')} "
                    f"heap={st.get('heap')} h_ps={st.get('h_ps')}（舊 firmware）")
                ok += 1
                continue
            for n in nodes:
                say(f"  {p.device}: cid=0x{n['cid']:04X} role={n['role']} mac={n['mac']} "
                    f"fw={n['fw']:08x} app={n['app']:08x} up={n['up_s']}s caps=0x{n['caps']:x}")
            ok += 1
        finally:
            try:
                ser.close()
            except Exception:
                pass
    say(f"可用：{ok}/{len(ports)}")
    return 0 if ok == len(ports) else 1


def cmd_sync(args) -> int:
    addrs = parse_addrs(args.addrs)
    ser, rd = open_com(args.port)
    try:
        say(f"master port={args.port}；addrs={[f'0x{a:04X}' for a in addrs]}")
        # 0) 先確認每塊板線上
        reach = {}
        for a in addrs:
            st = status_sys(ser, rd, a, args.query_timeout)
            reach[a] = st
            if st is None:
                say(f"  0x{a:04X}: 冇回覆（跳過）")
            else:
                say(f"  0x{a:04X}: cid=0x{st.get('cid', 0):04X} app={st.get('app')} "
                    f"up={st.get('up_s')}s")
        live = [a for a in addrs if reach[a] is not None]
        if len(live) < 2:
            say("在線板不足 2 塊，唔跑同步")
            return 1

        # 1) 廣播一次 MODE_SET（同一個 start delay）
        say(f"\n廣播 MODE_SET：mode={args.mode} delay={args.delay} ms"
            f"（{'實際送出' if not args.dry_run else 'dry-run 唔送'}）")
        if not args.dry_run:
            ser.write(pack(CMD_MODE_SET,
                           struct.pack("<BBHB", 1, args.mode, args.delay & 0xFFFF, 255),
                           ADDR_BROADCAST))
            ser.flush()

        # 2) 逐 round 讀 MODE_GET，比較相位
        base = live[0]
        say(f"\n{'round':>5} {'time':>7} " +
            " ".join(f"{'0x%04X' % a:>18}" for a in live) + "   skew(ms)")
        t0 = time.time()
        first = None
        last = {}
        for i in range(args.samples):
            if i > 0:
                time.sleep(args.interval)
            got = {}
            for a in live:
                got[a] = mode_get(ser, rd, a, args.query_timeout)
            now = time.time() - t0
            if first is None:
                first = {a: (g or {}) for a, g in got.items()}
            cells = []
            for a in live:
                g = got[a]
                cells.append("missing" if g is None
                             else f"id={g['mode_id']} el={g['elapsed_ms']}")
                if g is not None:
                    last[a] = g["elapsed_ms"]
            skews = []
            b = got[base]
            if b is not None:
                for a in live:
                    if a != base and got[a] is not None:
                        skews.append(got[a]["elapsed_ms"] - b["elapsed_ms"])
            say(f"{i:>5} {now:>6.1f}s " +
                " ".join(f"{c:>18}" for c in cells) +
                ("   " + " ".join(f"{d:+d}" for d in skews) if skews else ""))
        # 3) 簡短判定
        mode_ids = {a: (first[a].get("mode_id") if first.get(a) else None) for a in live}
        say(f"\nmode_id（第一 round）：{ {f'0x{a:04X}': m for a, m in mode_ids.items()} }")
        if args.dry_run:
            say("dry-run：只讀狀態，冇送 MODE_SET")
            return 0
        ok_mode = all(m == args.mode for m in mode_ids.values() if m is not None)
        say(f"mode 有轉到 {args.mode}：{'是' if ok_mode else '否（檢查資產/板）'}")
        return 0 if ok_mode else 1
    finally:
        try:
            ser.close()
        except Exception:
            pass


def cmd_ota(args) -> int:
    # 先記錄 target 現時 app
    ser, rd = open_com(args.port)
    try:
        before = status_sys(ser, rd, args.addr, args.query_timeout)
    finally:
        try:
            ser.close()
        except Exception:
            pass
    say(f"OTA 前 0x{args.addr:04X}: "
        f"{'冇回覆' if before is None else ('app=' + str(before.get('app')) + ' fw=' + str(before.get('fw')))}")

    cmd = [sys.executable, str(ROOT / "tools" / "ota.py"),
           "--port", args.port, "--addr", f"0x{args.addr:04X}",
           "--chunk", str(args.chunk), args.image]
    if args.no_apply:
        cmd.append("--no-apply")
    say("run: " + " ".join(cmd))
    rc = subprocess.run(cmd).returncode
    if rc != 0:
        say(f"OTA 失敗（rc={rc}）")
        return rc

    time.sleep(args.wait_s)
    ser, rd = open_com(args.port)
    try:
        after = status_sys(ser, rd, args.addr, args.query_timeout)
    finally:
        try:
            ser.close()
        except Exception:
            pass
    say(f"OTA 後 0x{args.addr:04X}: "
        f"{'冇回覆' if after is None else ('app=' + str(after.get('app')) + ' fw=' + str(after.get('fw')))}")
    if after is None:
        say("OTA 後冇 status：板可能仲重啟緊，遲些再 identify")
        return 1
    if before is not None and after.get("app") == before.get("app"):
        say("⚠ app hash 冇變：可能目標已經係同一映像（或 OTA 冇 APPLY）")
        return 0
    say("✅ app hash 已更新")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="三機驗收（同步＋轉寄 OTA）")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_id = sub.add_parser("identify", help="列出 USB 板（0x100D 搜尋掃描／cID／MAC／fw／app）")
    p_id.add_argument("--timeout-ms", type=int, default=300, help="抖動視窗（預設 300 ms）")
    p_id.set_defaults(fn=cmd_identify)

    p_s = sub.add_parser("sync", help="廣播 MODE_SET＋逐板 MODE_GET 量相位")
    p_s.add_argument("--port", required=True, help="master 的 USB port")
    p_s.add_argument("--addrs", default=DEFAULT_ADDRS, help="cID 清單（逗號分隔）")
    p_s.add_argument("--mode", type=int, default=20, help="mode_id（sync_breath=20）")
    p_s.add_argument("--delay", type=int, default=1500, help="start_delay_ms")
    p_s.add_argument("--samples", type=int, default=6)
    p_s.add_argument("--interval", type=float, default=5.0)
    p_s.add_argument("--dry-run", action="store_true", help="只讀狀態，唔送 MODE_SET")
    p_s.add_argument("--query-timeout", type=float, default=0.8)
    p_s.set_defaults(fn=cmd_sync)

    p_o = sub.add_parser("ota", help="經 master 橋推 OTA 並驗證 app hash")
    p_o.add_argument("--port", required=True, help="master 的 USB port")
    p_o.add_argument("--addr", type=lambda v: int(v, 0), required=True, help="目標 cID")
    p_o.add_argument("--image", required=True)
    p_o.add_argument("--chunk", type=int, default=4096,
                     help="單線橋 4096；ESP-NOW 橋 224（250 B 幀上限）")
    p_o.add_argument("--no-apply", action="store_true")
    p_o.add_argument("--wait-s", type=float, default=8.0, help="APPLY 後等幾秒再驗證")
    p_o.add_argument("--query-timeout", type=float, default=2.0)
    p_o.set_defaults(fn=cmd_ota)

    a = ap.parse_args()
    return a.fn(a)


if __name__ == "__main__":
    raise SystemExit(main())
