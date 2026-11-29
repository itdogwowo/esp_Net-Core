#!/usr/bin/env python3
"""owlab.py — 1-wire 半雙工匯流排測試台（Master 橋接＋按 ADDR 轉寄／OTA）。

這是一支 **lab** 工具（modules/lab/onewire_ota_lab），唔係 production 工具：
它只負責把測試配置放上板、掃位址、量回音，然後你就可以用正式工具
`tools/ota.py --addr …` 經橋推 firmware。

用法：
    # 1) 放角色配置（master／slave-a／slave-b）＋reboot＋驗證
    python3 modules/lab/onewire_ota_lab/owlab.py role --port /dev/cu.usbmodemXXXX --role master
    python3 modules/lab/onewire_ota_lab/owlab.py role --port /dev/cu.usbmodemYYYY --role slave-a

    # 2) 經 master 掃匯流排（addr 清單；預設 0001,0011,0012）
    python3 modules/lab/onewire_ota_lab/owlab.py scan --port /dev/cu.usbmodemXXXX

    # 3) 量「master 會唔會聽到自己」（半雙工回音）——讀 net.links.echo_drop 前後差
    python3 modules/lab/onewire_ota_lab/owlab.py echo --port /dev/cu.usbmodemXXXX

    # 4) 經橋 OTA（正式工具）
    python3 tools/ota.py --port /dev/cu.usbmodemXXXX --addr 0x0011 \
        artifacts/ESP32-S3-SuperMini.bin

角色配置在 config/：
    hardware-uart.json  IO1=TX／IO2=RX、921600、16 KB ring
    master.json         cID 0001；usb0→[decode0,uart0]、uart0→[decode0,usb0]；echo=1
    slave-a.json        cID 0011；usb0→decode0、uart0→decode0
    slave-b.json        cID 0012；同上
"""
from __future__ import annotations

import argparse
import glob
import json
import os
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
TOOLS = ROOT / "tools"
CONFIG = Path(__file__).resolve().parent / "config"
sys.path.insert(0, str(TOOLS))

from nc4_demux import ADDR_BROADCAST, Reader, pack  # noqa: E402

CMD_REBOOT = 0x100F
CMD_STATUS_GET = 0x1101
CMD_STATUS_RSP = 0x1102

ROLES = {
    "master": "master.json",
    "slave-a": "slave-a.json",
    "slave-b": "slave-b.json",
}
DEFAULT_ADDRS = "0001,0011,0012"


def _say(msg: str) -> None:
    print(msg, flush=True)


# ── NC4 小工具（只做這支 lab 要的兩件事）────────────────────────────


def _open(port: str, wait: float = 0.4):
    import serial
    s = serial.Serial(port, 115200, timeout=0.2)
    time.sleep(wait)
    return s


def status(port: str, key: str, addr: int, timeout: float = 3.0, verbose: bool = True):
    """STATUS_GET（會分頁）；回 merged dict，失敗回 None。"""
    kb = key.encode()
    payload = struct.pack("<H", len(kb)) + kb
    try:
        with _open(port) as s:
            s.reset_input_buffer()
            s.write(pack(CMD_STATUS_GET, payload, addr))
            rd = Reader(s)
            merged: dict = {}
            for _ in range(64):
                f = rd.wait_for({CMD_STATUS_RSP}, timeout)
                if f is None:
                    return None
                p = f[1]
                if len(p) < 2:
                    return None
                n = struct.unpack_from("<H", p)[0]
                text = p[2:2 + n].decode("utf-8", "replace")
                more = p[2 + n] if len(p) >= 2 + n + 1 else 0
                try:
                    obj = json.loads(text)
                except json.JSONDecodeError:
                    return None
                if isinstance(obj, dict):
                    merged.update(obj)
                if not more:
                    break
            return merged
    except Exception as e:                                  # noqa: BLE001
        if verbose:
            _say(f"  status({key}) @ 0x{addr:04X} 失敗：{e}")
        return None


def reboot(port: str, addr: int) -> None:
    with _open(port) as s:
        s.write(pack(CMD_REBOOT, struct.pack("<I", 0), addr))
        time.sleep(0.3)


def wait_board(port: str, addr: int, timeout: float = 25.0):
    """等板子重啟完、新 cID 起到為止。回 (status, 實際 port) 或 (None, None)。

    重啟之後 macOS 的 usbmodem 號可能變（USJ 重新枚舉），所以原 port 開唔到時
    會掃 /dev/cu.usbmodem* 逐個試（lab 用：一次只插一塊板做角色設定）。
    """
    t_end = time.time() + timeout
    while time.time() < t_end:
        cands = [port] + [p for p in sorted(glob.glob("/dev/cu.usbmodem*")) if p != port]
        for p in cands:
            st = status(p, "sys", addr, timeout=0.8, verbose=False)
            if st is not None:
                return st, p
        time.sleep(1.0)
    return None, None


# ⚠ FILE API 的 remote path 是 **store-relative**（nc4_file.py 的慣例）：
#   "/config/system.json" → 裝置 /data/config/system.json
#   寫 "/data/config/system.json" 會變成 /data/data/config/system.json（實測踩過：
#   上傳成功、FILE_QUERY 讀得返，但開機 cfg 仍然讀舊檔）。
def _put(port: str, local: Path, remote: str) -> bool:
    r = subprocess.run([sys.executable, str(TOOLS / "nc4_file.py"),
                        "--port", port, "put", str(local), remote],
                       capture_output=True, text=True)
    if r.returncode != 0:
        _say(f"  上傳失敗 {local.name} → {remote}\n{r.stdout}{r.stderr}")
        return False
    _say("  " + (r.stdout.strip() or f"OK {local.name} → {remote}"))
    return True


# ── 子命令 ──────────────────────────────────────────────────────────


def cmd_role(args) -> int:
    role_file = ROLES.get(args.role)
    if role_file is None:
        _say(f"未知角色 {args.role}（可用：{', '.join(ROLES)}）")
        return 2
    hw = json.loads((CONFIG / "hardware-uart.json").read_text(encoding="utf-8"))
    sysdoc = json.loads((CONFIG / role_file).read_text(encoding="utf-8"))
    if args.baud:
        hw["UART"]["list"][0]["baudrate"] = args.baud
        _say(f"baud → {args.baud}")
    addr = int(str(sysdoc["cID"]), 16)

    _say(f"角色 {args.role}：cID=0x{addr:04X}｜baud={hw['UART']['list'][0]['baudrate']}"
         f"｜TX=GPIO{hw['UART']['list'][0]['GPIO']['tx']}"
         f" RX=GPIO{hw['UART']['list'][0]['GPIO']['rx']}")

    with tempfile.TemporaryDirectory() as td:
        hw_path = Path(td) / "hardware.json"
        sys_path = Path(td) / "system.json"
        hw_path.write_text(json.dumps(hw, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        sys_path.write_text(json.dumps(sysdoc, ensure_ascii=False, indent=2) + "\n",
                            encoding="utf-8")
        if args.dry_run:
            _say(f"[dry-run] 會上傳 {hw_path} → /config/hardware.json")
            _say(f"[dry-run] 會上傳 {sys_path} → /config/system.json")
            _say("[dry-run] 唔會 reboot")
            return 0
        else:
            # 次序：hardware 先（UART 起唔到頂多冇 uart0，USB 仍然在），system 後。
            if not _put(args.port, hw_path, "/config/hardware.json"):
                return 1
            if not _put(args.port, sys_path, "/config/system.json"):
                return 1

    if args.no_reboot:
        _say("--no-reboot：唔重啟（下次 reboot 才生效）")
        return 0
    _say("reboot…")
    try:
        # ⚠ 一定要廣播：reboot 喺新 config 生效**之前**送，板子仍然是舊 cID；
        # 單播去新 cid 會被 ADDR 過濾掉（呢個坑實際撞過）。
        reboot(args.port, ADDR_BROADCAST)
    except Exception as e:                                   # noqa: BLE001
        _say(f"  reboot 送出失敗（可能已經 reset）：{e}")
    st, port_new = wait_board(args.port, addr)
    if st is None:
        _say("重啟後 25 s 內冇回覆（檢查 USB port／addr／config）")
        return 1
    s = st.get("sys", st)
    _say(f"OK 已起：cid=0x{int(s.get('cid', 0)):04X} fw={s.get('fw', '?')} "
         f"app={s.get('app', '?')} rst={s.get('rst', '?')}")
    if port_new != args.port:
        _say(f"port 已變成 {port_new}（之後的命令用這個）")
    return 0


def cmd_scan(args) -> int:
    addrs = []
    for a in args.addrs.split(","):
        a = a.strip()
        if a:
            addrs.append(int(a, 16))
    _say(f"經 {args.port} 掃 {len(addrs)} 個位址…")
    ok = 0
    for a in addrs:
        t0 = time.time()
        st = status(args.port, "sys", a, timeout=args.timeout)
        dt = (time.time() - t0) * 1000
        if st is None:
            _say(f"  0x{a:04X}  … 沒有回覆")
            continue
        ok += 1
        s = st.get("sys", st)
        _say(f"  0x{a:04X}  … cid=0x{int(s.get('cid', 0)):04X} "
             f"fw={s.get('fw', '?')} app={s.get('app', '?')} "
             f"rst={s.get('rst', '?')} up={s.get('up_s', '?')}s  ({dt:.0f} ms)")
    _say(f"{ok}/{len(addrs)} 有回覆")
    return 0 if ok == len(addrs) else 1


def _link_stats(port: str, addr: int):
    """回 (echo_drop, {link: echo_on})；讀唔到回 None。"""
    st = status(port, "net", addr, timeout=2.0)
    if st is None:
        return None
    net = st.get("net", st)
    links = net.get("links") or {}
    drop = links.get("echo_drop")
    flags = {}
    for e in links.get("links") or []:
        if isinstance(e, dict) and "name" in e:
            flags[str(e["name"])] = int(e.get("echo", 0)) != 0
    if not isinstance(drop, int):
        return None
    return drop, flags


def cmd_echo(args) -> int:
    master = int(args.master, 16)
    dead = int(args.addr, 16)
    _say(f"回音量測：master=0x{master:04X}、死位址=0x{dead:04X}")

    # 每次讀 net 都會令 master 轉寄一個 status 請求去 uart0，它自己的回音也會
    # 計入 echo_drop。所以校準：b 讀完等回音落地 → 送死位址幀 → c 再讀，
    # c−b 會包含「b 自己的回音」(1) ＋「死位址幀的回音」(有就 1)。
    st = _link_stats(args.port, master)
    if st is None:
        _say("讀唔到 master 的 net.links（master 冇回覆／舊 firmware）")
        return 1
    flags = st[1]
    uart_echo = flags.get("uart0")
    if uart_echo is None:
        _say(f"  links: {flags}（搵唔到 uart0）")
    elif not uart_echo:
        _say("  uart0 的 links[].echo = 0 → 回音抑制冇開，echo_drop 永遠唔會動。"
             "\n  要量硬件有冇回音：先把 master.json 的 uart0 echo 改成 1 再上配置。")
        return 1
    else:
        _say("  uart0 的 links[].echo = 1（抑制已開）")

    time.sleep(args.wait)
    b = _link_stats(args.port, master)
    if b is None:
        return 1
    # 送去不存在的節點：master 一定會轉去 uart0，線上半雙工會把它原樣送回 RX。
    try:
        with _open(args.port) as s:
            s.write(pack(CMD_STATUS_GET, struct.pack("<H", 3) + b"sys", dead))
            time.sleep(args.wait)
    except Exception as e:                                   # noqa: BLE001
        _say(f"  送出失敗：{e}")
        return 1
    c = _link_stats(args.port, master)
    if c is None:
        return 1
    drop_b, drop_c = b[0], c[0]
    # c−b：b 自己那次 status 的回音（1）＋ 死位址幀的回音（有則 1）
    extra = drop_c - drop_b
    echo = extra >= 2
    _say(f"  echo_drop：b={drop_b} → c={drop_c}（+{extra}；其中 1 是 b 自己的回音）")
    if echo:
        _say("結論：這條線 **會 echo**（半雙工，master 聽到自己）→ links[].echo=1 生效，"
             "回音已被丟棄（唔會重複執行、唔會 echo 返主機）。")
    else:
        _say("結論：冇觀察到死位址幀的回音。可能 (a) 硬件有方向控制／收發器，RX 在 TX 時靜音；"
             "或 (b) RX 未接上同一條線。轉寄照常，只係少一層保護。")
    return 0


def cmd_show(args) -> int:
    addr = int(args.addr, 16)
    for key in ("sys", "net"):
        st = status(args.port, key, addr, timeout=args.timeout)
        if st is None:
            _say(f"{key}: 沒有回覆")
            continue
        _say(f"── {key} @ 0x{addr:04X} ──")
        _say(json.dumps(st, ensure_ascii=False, indent=2)[:4000])
    return 0


def cmd_ota(args) -> int:
    """經 Master（或直插）對某個 ADDR 做 OTA，完結後用 status 驗 fw/app。

    其實就係 tools/ota.py --addr 的薄包裝：加咗「失敗自動 --abort」「重啟後掃返
    新 app hash」兩步，避免每次手動查。
    """
    addr = int(args.addr, 16)
    img = Path(args.image)
    if not img.is_file():
        _say(f"image 唔存在：{img}")
        return 2
    before = status(args.port, "sys", addr, timeout=2.0)
    if before is not None:
        b = before.get("sys", before)
        _say(f"OTA 前：0x{addr:04X} fw={b.get('fw')} app={b.get('app')} up={b.get('up_s')}s")
    else:
        _say(f"OTA 前：0x{addr:04X} 冇回應（照推，可能係剛起身／未接）")

    cmd = [sys.executable, str(TOOLS / "ota.py"), "--port", args.port,
           "--addr", hex(addr), str(img)]
    if args.chunk:
        cmd += ["--chunk", str(args.chunk)]
    if not args.apply:
        cmd += ["--no-apply"]
    _say("OTA：" + " ".join(cmd[2:]))
    r = subprocess.run(cmd, capture_output=True, text=True)
    out = (r.stdout or "") + (r.stderr or "")
    # 進度行用 CR 覆寫同一行；拆成多行只留最後 14 行
    lines = [ln.strip() for ln in out.replace(chr(13), chr(10)).splitlines() if ln.strip()]
    for ln in lines[-14:]:
        _say("  " + ln)
    if r.returncode != 0:
        _say("OTA 失敗 → 試 --abort 清 session")
        subprocess.run([sys.executable, str(TOOLS / "ota.py"),
                        "--port", args.port, "--addr", hex(addr), "--abort"],
                       capture_output=True, text=True)
        return r.returncode
    if not args.apply:
        _say("--no-apply：已驗證但未切換")
        return 0
    _say("等重啟…")
    st, port_new = wait_board(args.port, addr, timeout=args.timeout)
    if st is None:
        _say(f"OTA 後 {args.timeout:g} s 內冇回覆（addr 0x{addr:04X}）")
        return 1
    b = st.get("sys", st)
    _say(f"OTA 後：0x{addr:04X} fw={b.get('fw')} app={b.get('app')} rst={b.get('rst')}"
         + (f"（port {port_new}）" if port_new != args.port else ""))
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="1-wire 半雙工匯流排測試台（lab）")
    sub = ap.add_subparsers(dest="cmd", required=True)

    r = sub.add_parser("role", help="上傳角色配置＋reboot")
    r.add_argument("--port", required=True)
    r.add_argument("--role", required=True, choices=sorted(ROLES))
    r.add_argument("--baud", type=int, default=0, help="覆寫 baudrate（預設跟 config）")
    r.add_argument("--no-reboot", action="store_true")
    r.add_argument("--dry-run", action="store_true")
    r.set_defaults(fn=cmd_role)

    s = sub.add_parser("scan", help="按 ADDR 掃匯流排")
    s.add_argument("--port", required=True)
    s.add_argument("--addrs", default=DEFAULT_ADDRS)
    s.add_argument("--timeout", type=float, default=2.0)
    s.set_defaults(fn=cmd_scan)

    e = sub.add_parser("echo", help="量 master 的半雙工回音")
    e.add_argument("--port", required=True)
    e.add_argument("--master", default="0001")
    e.add_argument("--addr", default="00F0", help="送去一個不存在的位址")
    e.add_argument("--wait", type=float, default=0.5)
    e.set_defaults(fn=cmd_echo)

    o = sub.add_parser("ota", help="經指定 ADDR 做 OTA＋驗證（薄包裝 tools/ota.py）")
    o.add_argument("--port", required=True)
    o.add_argument("--addr", required=True)
    o.add_argument("--image", required=True)
    o.add_argument("--chunk", type=int, default=0)
    o.add_argument("--apply", action="store_true", default=True)
    o.add_argument("--no-apply", dest="apply", action="store_false")
    o.add_argument("--timeout", type=float, default=25.0)
    o.set_defaults(fn=cmd_ota)

    w = sub.add_parser("show", help="看 sys／net（links 統計）")
    w.add_argument("--port", required=True)
    w.add_argument("--addr", default="0001")
    w.add_argument("--timeout", type=float, default=3.0)
    w.set_defaults(fn=cmd_show)

    args = ap.parse_args()
    return args.fn(args)


if __name__ == "__main__":
    raise SystemExit(main())
