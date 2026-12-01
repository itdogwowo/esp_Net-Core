#!/usr/bin/env python3
"""espnow_lab.py — ESP-NOW 取代單線的 lab 測試台（Master 經 USB→ESP-NOW 控制 Slave）。

前提：板要 flash **tests 映像**（`--tests`）＋ `CONFIG_NETCORE_WIFI=y`，即係
`ESP32-S3-SuperMini-16lane-espnow` project；lab 的 `test_action` 開機會
`esp_wifi_init(STA)`＋`esp_now_init()`＋register `ESPNOW` link（broadcast peer）。

用法：
    # 上配置（+ OTA tests 映像）+ reboot + 驗（cID／四任務／0xF081／ESP-NOW init）
    python3 modules/lab/espnow_lab/espnow_lab.py setup --port COM15 --role master
    python3 modules/lab/espnow_lab/espnow_lab.py setup --port COM17 --role slave-b

    # 經 master 查每塊板的 ESP-NOW stats（0xF02A，要 tests 映像）
    python3 modules/lab/espnow_lab/espnow_lab.py stats --port COM15 --addrs 0001,0012

    # 經 master 對每個 addr 做 N 次 STATUS_GET，量 RTT（= 轉寄通訊鏈路）
    python3 modules/lab/espnow_lab/espnow_lab.py probe --port COM15 --addrs 0001,0012

    # 廣播 MODE_SET（同一個 start_delay）→ 逐板 MODE_GET 比相位
    python3 modules/lab/espnow_lab/espnow_lab.py sync --port COM15 --mode 2 --delay 1000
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
TOOLS = ROOT / "tools"
CONFIG = ROOT / "modules" / "lab" / "onewire_ota_lab" / "config"
PIX_PROJECT = ROOT / "ports" / "project" / "S3" / "ESP32-S3-SuperMini-16lane"
PIX_IMAGE = ROOT / "artifacts" / "ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane-espnow.bin"
ASSETS = ("effects/effects.json", "effects/sync_effects.json",
          "map/textkit.json", "modes/rainbow.json", "modes/rgb_breath.json",
          "modes/white_breath.json", "modes/sync_breath.json",
          "modes/sync_breath_r.json", "modes/sync_breath_g.json",
          "modes/sync_breath_b.json",
          "modes/sync_rainbow.json", "modes/sync_dark.json", "registry.json")
ROLE_FILE = {"master": "espnow-master.json", "slave-a": "espnow-slave-a.json",
             "slave-b": "espnow-slave-b.json"}
ROLE_CID = {"master": 0x0001, "slave-a": 0x0011, "slave-b": 0x0012}

sys.path.insert(0, str(TOOLS))
from nc4_demux import ADDR_BROADCAST, Reader, open_serial, pack  # noqa: E402

CMD_STATUS = 0x1101
RSP_STATUS = 0x1102
CMD_TASK_Q = 0x1005
RSP_TASK_Q = 0x1006
CMD_HUB_RSP = 0xF004          # reply_json 的共通回覆（test_action）
CMD_ESPNOW_STATS = 0xF02A
CMD_FPS = 0xF081
RSP_FPS = 0xF082
CMD_PIXDIAG = 0xF079
RSP_PIXDIAG = 0xF07A
CMD_MODE_SET = 0x3105
CMD_MODE_GET = 0x3103
RSP_MODE_GET = 0x3104
CMD_REBOOT = 0x100F
PIX_TASKS = ("render", "pixel_encode_task", "pixel_paint_task", "pixel_effect_task")


def say(msg: str) -> None:
    print(msg, flush=True)


def _run(cmd: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, capture_output=True, text=True,
                          encoding="utf-8", errors="replace")


def put(port: str, local: Path, remote: str, addr: int | None = None) -> bool:
    cmd = [sys.executable, str(TOOLS / "nc4_file.py"), "--port", port]
    if addr is not None:
        cmd += ["--addr", hex(addr)]
    cmd += ["put", str(local), remote]
    r = _run(cmd)
    if r.returncode != 0:
        say(f"  上傳失敗 {local.name} → {remote}\n{r.stdout}{r.stderr}")
        return False
    say("  " + (r.stdout.strip() or f"OK {local.name}"))
    return True


def mkdir(port: str, path: str, addr: int | None = None) -> None:
    cmd = [sys.executable, str(TOOLS / "nc4_file.py"), "--port", port]
    if addr is not None:
        cmd += ["--addr", hex(addr)]
    cmd += ["mkdir", path]
    _run(cmd)


def _open(port: str, wait: float = 0.35):
    s = open_serial(port, 115200, timeout=0.2)
    time.sleep(wait)
    return s


def bin_query(port: str, cmd: int, rsp: int, payload: bytes = b"",
              addr: int = ADDR_BROADCAST, timeout: float = 2.0):
    try:
        with _open(port) as s:
            s.reset_input_buffer()
            s.write(pack(cmd, payload, addr))
            rd = Reader(s)
            f = rd.wait_for({rsp}, timeout)
    except Exception as e:                                   # noqa: BLE001
        say(f"  cmd 0x{cmd:04X} @ 0x{addr:04X} 失敗：{e}")
        return None
    return None if f is None else f[1]


def json_query(port: str, cmd: int, rsp: int, payload: bytes = b"",
               addr: int = ADDR_BROADCAST, timeout: float = 2.0):
    p = bin_query(port, cmd, rsp, payload, addr, timeout)
    if p is None or len(p) < 2:
        return None
    n = struct.unpack_from("<H", p)[0]
    try:
        return json.loads(p[2:2 + n].decode("utf-8", "replace"))
    except json.JSONDecodeError:
        return None


def status(port: str, addr: int, key: str = "sys", timeout: float = 3.0):
    kb = key.encode()
    payload = struct.pack("<H", len(kb)) + kb
    try:
        with _open(port) as s:
            s.reset_input_buffer()
            s.write(pack(CMD_STATUS, payload, addr))
            rd = Reader(s)
            merged: dict = {}
            for _ in range(64):
                f = rd.wait_for({RSP_STATUS}, timeout)
                if f is None:
                    return None
                p = f[1]
                n = struct.unpack_from("<H", p)[0]
                obj = json.loads(p[2:2 + n].decode("utf-8", "replace"))
                if isinstance(obj, dict):
                    merged.update(obj)
                if len(p) < 2 + n + 1 or not p[2 + n]:
                    break
            return merged
    except Exception:                                        # noqa: BLE001
        return None


def mode_get(port: str, addr: int):
    p = bin_query(port, CMD_MODE_GET, RSP_MODE_GET, addr=addr, timeout=2.0)
    if p is None or len(p) < 11:
        return None
    return (p[0], p[1], struct.unpack_from("<I", p, 2)[0], struct.unpack_from("<I", p, 6)[0],
            p[10] != 0)


def ports() -> list[str]:
    if sys.platform.startswith("win"):
        try:
            from serial.tools import list_ports
        except Exception:                                    # noqa: BLE001
            return []
        return sorted(p.device for p in list_ports.comports()
                      if "VID:PID=303A" in (p.hwid or "").upper())
    import glob
    return sorted(glob.glob("/dev/cu.usbmodem*"))


def wait_board(port: str, addr: int, timeout: float = 40.0):
    t_end = time.time() + timeout
    while time.time() < t_end:
        for p in [port] + [x for x in ports() if x != port]:
            st = status(p, addr)
            if st is not None:
                return st, p
        time.sleep(1.0)
    return None, None


def verify(port: str, addr: int) -> bool:
    ok = True
    st = status(port, addr, "sys")
    if st is None:
        say("  ✗ status sys 冇回覆")
        return False
    s = st.get("sys", st)
    cid = int(s.get("cid", 0))
    say(f"  sys：cid=0x{cid:04X} fw={s.get('fw')} app={s.get('app')} rst={s.get('rst')} "
        f"up={s.get('up_s')}s")
    if cid != addr:
        say(f"  ✗ cID 0x{cid:04X} ≠ 0x{addr:04X}")
        ok = False

    tl = json_query(port, CMD_TASK_Q, RSP_TASK_Q, addr=addr)
    names = {t.get("name"): (t.get("level"), t.get("loops"), t.get("started"))
             for t in tl if isinstance(t, dict)} if isinstance(tl, list) else {}
    for n in PIX_TASKS:
        if n not in names:
            say(f"  ✗ 缺任務 {n}")
            ok = False
        elif names[n][0] != 4 or names[n][2] != 1 or names[n][1] < 1:
            say(f"  ✗ 任務 {n} 未起 lv={names[n][0]} st={names[n][2]} loops={names[n][1]}")
            ok = False
    if names:
        say("  pixel 任務：" + ", ".join(f"{n}=lv{names[n][0]}/loop{names[n][1]}/st{names[n][2]}"
                                         for n in PIX_TASKS if n in names))

    fps = json_query(port, CMD_FPS, RSP_FPS, addr=addr)
    if isinstance(fps, dict) and fps.get("target_us"):
        say(f"  0xF081：target={fps.get('target_us')}us n={fps.get('n')} "
            f"avg={fps.get('avg_us')} overrun={fps.get('overrun')}")
    else:
        say(f"  ✗ 0xF081 冇節拍：{fps}")
        ok = False

    dg = json_query(port, CMD_PIXDIAG, RSP_PIXDIAG, addr=addr)
    if isinstance(dg, dict):
        l0 = ((dg.get("render") or {}).get("lanes") or [{}])[0]
        say(f"  0xF079：px={dg.get('px')} jobs={dg.get('jobs')} mode={dg.get('mode')} "
            f"lane0={l0.get('be')}/{l0.get('lanes')}lane/{l0.get('width')}bit/px{l0.get('px')}")
        if l0.get("lanes") != 1 or l0.get("width") != 8:
            say("  ✗ I80 lane 形狀唔對")
            ok = False
    else:
        say("  ✗ 0xF079 冇回覆")
        ok = False

    # ESP-NOW link 有冇起：status net 的 links[] 會列出 lab register 的 "ESPNOW"。
    net = status(port, addr, "net")
    nw = (net or {}).get("net", net or {})
    links = {e.get("name"): e for e in ((nw.get("links") or {}).get("links") or [])
             if isinstance(e, dict)}
    if "ESPNOW" in links:
        e = links["ESPNOW"]
        say(f"  ESP-NOW link：frames={e.get('frames')} bytes={e.get('bytes')} "
            f"drops={e.get('drops')}")
    else:
        say("  ✗ status net 冇 ESPNOW link（lab espnow 未 register？）")
        ok = False

    # 0xF02A stats 係 test_action 的 NC_TEST_ALLOW_2 指令；冇開 allow2 的 build 會冇 handler
    # → 有回覆就印，冇回覆只當診斷缺失（唔算 FAIL，link 的存在已由上面確認）。
    ev = json_query(port, CMD_ESPNOW_STATS, CMD_HUB_RSP, addr=addr)
    if isinstance(ev, dict):
        say(f"  ESP-NOW stats：init={ev.get('init')} ch={ev.get('ch')} rx={ev.get('rx')} "
            f"tx_ok={ev.get('tx_ok')} tx_fail={ev.get('tx_fail')} "
            f"last_rssi={ev.get('last_rssi')} last_mac={ev.get('last_mac')}")
        if ev.get("init") != 1:
            say("  ✗ ESP-NOW 未 init")
            ok = False
    else:
        say("  （0xF02A stats 冇回覆：NC_TEST_ALLOW_2 未開；用上面 link 計數代替）")
    say("驗證：" + ("PASS" if ok else "FAIL"))
    return ok


def cmd_setup(args) -> int:
    role = args.role
    addr = ROLE_CID[role]
    say(f"== ESP-NOW setup {role}（0x{addr:04X}，{args.port}）==")
    if not put(args.port, CONFIG / "hardware-i80-48-no-uart.json", "/config/hardware.json",
               args.file_addr):
        return 1
    if not put(args.port, CONFIG / "driver-led48.json", "/config/driver.json", args.file_addr):
        return 1
    if not put(args.port, CONFIG / ROLE_FILE[role], "/config/system.json", args.file_addr):
        return 1
    if not put(args.port, PIX_PROJECT / "data" / "config" / "tasks.json", "/config/tasks.json",
               args.file_addr):
        return 1
    if not args.skip_assets:
        for d in ("/pixel/effects", "/pixel/map", "/pixel/modes"):
            mkdir(args.port, d, args.file_addr)
        for rel in ASSETS:
            if not put(args.port, PIX_PROJECT / "data" / "pixel" / rel, f"/pixel/{rel}",
                       args.file_addr):
                return 1
    if not args.no_ota:
        img = Path(args.image)
        if not img.is_file():
            say(f"  ✗ image 唔存在：{img}")
            return 1
        meta = json.loads((img.with_name(img.name + ".json")).read_text(encoding="utf-8")) \
            if (img.with_name(img.name + ".json")).is_file() else {}
        say(f"  OTA {img.name}（{img.stat().st_size} B）…")
        r = _run([sys.executable, str(TOOLS / "ota.py"), "--port", args.port,
                  "--addr", hex(args.file_addr or addr), str(img)])
        for ln in (r.stdout + r.stderr).replace("\r", "\n").splitlines()[-4:]:
            if ln.strip():
                say("   " + ln.strip())
        if r.returncode != 0:
            say("  ✗ OTA 失敗")
            _run([sys.executable, str(TOOLS / "ota.py"), "--port", args.port, "--abort"])
            return 1
        _ = meta
    if not args.no_reboot:
        try:
            with _open(args.port) as s:
                s.write(pack(CMD_REBOOT, struct.pack("<I", 0), ADDR_BROADCAST))
                time.sleep(0.3)
        except Exception:                                    # noqa: BLE001
            pass
        st, port = wait_board(args.port, addr, timeout=args.timeout)
        if st is None:
            say("  ✗ reboot 後冇回覆")
            return 1
        args.port = port
        say(f"  reboot 後 port={port}")
    return 0 if verify(args.port, addr) else 1


def cmd_stats(args) -> int:
    addrs = [int(a, 16) for a in args.addrs.split(",") if a.strip()]
    ok = True
    for a in addrs:
        ev = json_query(args.port, CMD_ESPNOW_STATS, CMD_HUB_RSP, addr=a)
        if isinstance(ev, dict):
            say(f"0x{a:04X}: {json.dumps(ev, ensure_ascii=False)}")
        else:
            say(f"0x{a:04X}: 冇回覆（0xF02A；經 master 轉寄）")
            ok = False
    return 0 if ok else 1


def cmd_probe(args) -> int:
    addrs = [int(a, 16) for a in args.addrs.split(",") if a.strip()]
    ok = True
    for a in addrs:
        rtts: list[float] = []
        fails = 0
        for _ in range(args.n):
            t0 = time.time()
            st = status(args.port, a, "sys", timeout=args.timeout)
            dt = (time.time() - t0) * 1000
            if st is None:
                fails += 1
            else:
                s = st.get("sys", st)
                if s.get("cid") is None:
                    fails += 1
                else:
                    rtts.append(dt)
        if rtts:
            rtts.sort()
            say(f"0x{a:04X}: {len(rtts)}/{args.n} ok，RTT min={rtts[0]:.0f} "
                f"med={rtts[len(rtts)//2]:.0f} max={rtts[-1]:.0f} ms")
        else:
            say(f"0x{a:04X}: 0/{args.n} 有回覆")
            ok = False
        if fails:
            say(f"        fail={fails}")
            ok = False
    return 0 if ok else 1


def _mode_get_on(ser, rd, addr, tmo=1.0):
    ser.write(pack(CMD_MODE_GET, b"", addr))
    f = rd.wait_for({RSP_MODE_GET}, tmo)
    if f is None:
        return None
    q = f[1]
    return (q[1], struct.unpack_from("<I", q, 2)[0], struct.unpack_from("<I", q, 6)[0], q[10])


def cmd_sync(args) -> int:
    """經 ESP-NOW 逐個 cID 單播 MODE_SET，再用**各自 USB** 讀 MODE_GET 比相位。

    點解要用各自 USB 讀：ESP-NOW 的回覆路徑喺 lab 映像有「回覆風暴」bug
    （一個 rx 會 call esp_now_send 幾百次），查詢經 ESPNOW 會淹沒 USB；
    但**控制方向**（USB→master→ESPNOW）正常。所以控制經 ESPNOW、量測經 USB。
    """
    ports = [args.port] + list(args.slave_port or [])
    addrs = [int(a, 16) for a in args.addrs.split(",") if a.strip()]
    if len(ports) != len(addrs):
        say("✗ --addrs 數量要等於 port 數量（--port + 每個 --slave-port）")
        return 1
    say(f"經 {args.port} 逐個 cID 送 MODE_SET（背靠背）mode={args.mode} delay={args.delay} ms")
    ser = open_serial(args.port, 115200, timeout=0.05)
    rd = Reader(ser)
    time.sleep(0.35)
    ser.reset_input_buffer()
    # 廣播（0xFFFF）喺 ESP-NOW 轉寄路徑唔可靠（實測 slave 收唔到），
    # 所以逐個 cID 單播；send 之間只差幾 ms，足夠做同步驗收。
    for a in addrs:
        ser.write(pack(CMD_MODE_SET, struct.pack("<BBHB", 1, args.mode, args.delay & 0xFFFF, 255), a))
        ser.flush()
    t0 = time.time()
    ok = True
    first = {}
    for k in range(args.samples):
        target = args.delay / 1000.0 + 1.0 + k * args.interval
        wait = target - (time.time() - t0)
        if wait > 0:
            time.sleep(wait)
        now = time.time() - t0
        vals = []
        for port, a in zip(ports, addrs):
            if port == args.port:
                mg = _mode_get_on(ser, rd, a)
            else:
                with open_serial(port, 115200, timeout=0.05) as s2:
                    time.sleep(0.12)
                    s2.reset_input_buffer()
                    r2 = Reader(s2)
                    mg = _mode_get_on(s2, r2, a)
            if mg is None:
                vals.append((a, None))
                ok = False
            else:
                vals.append((a, mg))
        parts = []
        for a, mg in vals:
            if mg is None:
                parts.append(f"0x{a:04X}=冇回覆")
            else:
                parts.append(f"0x{a:04X}=id{mg[0]}/elapsed={mg[1]}ms/run={mg[3]}")
                if k == 0:
                    first[a] = mg[1]
        say(f"  [{now:6.2f}s] " + "  ".join(parts))
    if len(first) >= 2:
        base = first[addrs[0]]
        diffs = "  ".join(f"0x{a:04X}={first[a]-base:+d}ms" for a in addrs if a in first)
        say(f"  相位差（對 0x{addrs[0]:04X}）：{diffs}")
        worst = max(abs(first[a] - base) for a in first)
        say(f"  最差板間相位差：{worst} ms")
        if worst > args.tol_ms:
            say(f"  ✗ 超過容差 {args.tol_ms} ms")
            ok = False
    ser.close()
    return 0 if ok else 1



    addrs = [int(a, 16) for a in args.addrs.split(",") if a.strip()]
    payload = struct.pack("<BBHB", 1, args.mode, args.delay & 0xFFFF, 255)
    say(f"廣播 MODE_SET mode={args.mode} delay={args.delay} ms（USB→master→ESP-NOW）")
    ok = True
    with _open(args.port, wait=0.4) as s:
        rd = Reader(s)
        s.reset_input_buffer()
        s.write(pack(CMD_MODE_SET, payload, ADDR_BROADCAST))
        s.flush()
        t0 = time.time()
        first: dict[int, int] = {}
        for k in range(args.samples):
            target = args.delay / 1000.0 + 0.6 + k * args.interval
            wait = target - (time.time() - t0)
            if wait > 0:
                time.sleep(wait)
            now = time.time() - t0
            parts = []
            for a in addrs:
                s.write(pack(CMD_MODE_GET, b"", a))
                f = rd.wait_for({RSP_MODE_GET}, 1.5)
                if f is None:
                    parts.append(f"0x{a:04X}=冇回覆")
                    ok = False
                    continue
                q = f[1]
                el = struct.unpack_from("<I", q, 2)[0]
                total = struct.unpack_from("<I", q, 6)[0]
                if k == 0:
                    first[a] = el
                parts.append(f"0x{a:04X}=id{q[1]}/elapsed={el}ms/total={total}/run={q[10]}")
            say(f"  [{now:6.2f}s] " + "  ".join(parts))
        if len(first) >= 2:
            base_a = addrs[0]
            base = first.get(base_a)
            diffs = "  ".join(f"0x{a:04X}={first[a]-base:+d}ms" for a in addrs
                              if a in first and base is not None)
            say(f"  同一輪相位差（對 0x{base_a:04X}）：{diffs}")
            worst = max(abs(first[a] - base) for a in first if base is not None)
            say(f"  最差板間相位差：{worst} ms")
            if worst > args.tol_ms:
                say(f"  ✗ 超過容差 {args.tol_ms} ms")
                ok = False
    return 0 if ok else 1


def cmd_ota(args) -> int:
    """經 Master 橋 OTA 去 slave：tools/ota.py --addr <cid> --chunk 224。

    ESP-NOW payload 上限 250 B → OTA_WRITE frame = 17+chunk ≤ 250 → chunk ≤ 233。
    批量更新可以逐個 cID 跑（master router 會逐幀單播轉寄）。
    """
    img = args.image or str(PIX_IMAGE)
    if not Path(img).is_file():
        say(f"✗ image 唔存在：{img}")
        return 1
    cmd = [sys.executable, str(TOOLS / "ota.py"), "--port", args.port,
           "--addr", hex(args.addr), "--chunk", str(args.chunk)]
    if args.abort:
        cmd.append("--abort")
    else:
        cmd.append(img)
    say("run: " + " ".join(cmd[1:]))
    r = subprocess.run(cmd)
    return r.returncode


def cmd_push(args) -> int:
    """經 Master 橋更新 config／資產：nc4_file.py put --chunk 224。"""
    cmd = [sys.executable, str(TOOLS / "nc4_file.py"), "--port", args.port,
           "--addr", hex(args.addr), "put", "--chunk", str(args.chunk),
           args.local, args.remote]
    say("run: " + " ".join(cmd[1:]))
    r = subprocess.run(cmd)
    return r.returncode


def main() -> int:
    ap = argparse.ArgumentParser(description="ESP-NOW lab 測試台")
    sub = ap.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("setup", help="上 ESP-NOW 配置（+ OTA tests 映像）+ reboot + 驗")
    s.add_argument("--port", required=True)
    s.add_argument("--role", required=True, choices=sorted(ROLE_FILE))
    s.add_argument("--image", default=str(PIX_IMAGE))
    s.add_argument("--file-addr", type=lambda v: int(v, 0), default=None,
                   help="FILE 目標 cID（經橋時用）")
    s.add_argument("--skip-assets", action="store_true")
    s.add_argument("--no-ota", action="store_true")
    s.add_argument("--no-reboot", action="store_true")
    s.add_argument("--timeout", type=float, default=45.0)
    s.set_defaults(fn=cmd_setup)

    st = sub.add_parser("stats", help="查 0xF02A ESP-NOW stats")
    st.add_argument("--port", required=True)
    st.add_argument("--addrs", default="0001,0011,0012")
    st.set_defaults(fn=cmd_stats)

    pr = sub.add_parser("probe", help="經 master 對每個 addr 量 STATUS_GET RTT")
    pr.add_argument("--port", required=True)
    pr.add_argument("--addrs", default="0001,0011,0012")
    pr.add_argument("--n", type=int, default=5)
    pr.add_argument("--timeout", type=float, default=3.0)
    pr.set_defaults(fn=cmd_probe)

    sy = sub.add_parser("sync", help="廣播 MODE_SET（經 ESP-NOW）+逐板 MODE_GET")
    sy.add_argument("--port", required=True)
    sy.add_argument("--slave-port", action="append", default=[],
                    help="Slave 自己嘅 USB port（量 MODE_GET 用；可重複）")
    sy.add_argument("--addrs", default="0001,0011,0012")
    sy.add_argument("--mode", type=int, default=2)
    sy.add_argument("--delay", type=int, default=1000)
    sy.add_argument("--samples", type=int, default=3)
    sy.add_argument("--interval", type=float, default=2.0)
    sy.add_argument("--tol-ms", type=int, default=50)
    sy.set_defaults(fn=cmd_sync)

    ot = sub.add_parser("ota", help="經 master 橋 OTA 去 slave（細 chunk 224，放得入 ESP-NOW）")
    ot.add_argument("--port", required=True, help="Master 嘅 USB port")
    ot.add_argument("--addr", type=lambda v: int(v, 0), required=True, help="Slave cID（例如 0x0012）")
    ot.add_argument("--image", default=None)
    ot.add_argument("--chunk", type=int, default=224)
    ot.add_argument("--abort", action="store_true")
    ot.set_defaults(fn=cmd_ota)

    pu = sub.add_parser("push", help="經 master 橋上傳 config／資產（細 chunk 224）")
    pu.add_argument("--port", required=True)
    pu.add_argument("--addr", type=lambda v: int(v, 0), required=True)
    pu.add_argument("--chunk", type=int, default=224)
    pu.add_argument("local")
    pu.add_argument("remote")
    pu.set_defaults(fn=cmd_push)

    args = ap.parse_args()
    return args.fn(args)


if __name__ == "__main__":
    raise SystemExit(main())
