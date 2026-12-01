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

合併測試（UART 一線半雙工＋板載 RGB LED GPIO48 同一時間）：
    # 上合併配置（hardware-uart-i80-48＋driver-led48＋角色＋pixel tasks／資產）
    # ＋OTA 16lane 映像；起返之後驗四條 pixel 任務／0xF081／I80 lane
    python3 modules/lab/onewire_ota_lab/owlab.py pixel --port COM15 --role master
    python3 modules/lab/onewire_ota_lab/owlab.py pixel --port COM17 --role slave-b

    # 三機同步起播（廣播 MODE_SET＋逐板 MODE_GET 對相位）
    python3 modules/lab/onewire_ota_lab/owlab.py modesync --port COM15 --mode 2 \
        --delay 1000 --samples 3 --interval 2

角色配置在 config/：
    hardware-uart.json        IO1=TX／IO2=RX、921600、16 KB ring
    hardware-uart-i80-48.json 以上＋I80 直驅 1 條 data=GPIO48（板載 RGB LED）
    driver-led48.json         /config/driver.json：LED_WS2812 1 線 × 1 px
    master.json               cID 0001；usb0→[decode0,uart0]、uart0→[decode0,usb0]；echo=1
    slave-a.json              cID 0011；usb0→decode0、uart0→decode0
    slave-b.json              cID 0012；同上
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

from nc4_demux import ADDR_BROADCAST, Reader, open_serial, pack  # noqa: E402

CMD_REBOOT = 0x100F
CMD_STATUS_GET = 0x1101
CMD_STATUS_RSP = 0x1102

ROLES = {
    "master": "master.json",
    "slave-a": "slave-a.json",
    "slave-b": "slave-b.json",
}
DEFAULT_ADDRS = "0001,0011,0012"

# ── 合併測試（bridge ＋ 板載 RGB LED）────────────────────────────────
# 同一個映像（16lane：NC4＋pixel＋MODE_*／0xF081）＋ runtime 配置：
#   hardware-uart-i80-48.json → UART0 IO1/IO2 半雙工、I80 直驅 1 lane = GPIO48
#   driver-led48.json         → LED_WS2812 1 條線 × 1 px（板載單顆 RGB）
#   tasks.json（16lane）      → render／pixel_encode／pixel_paint／pixel_effect
PIX_PROJECT = ROOT / "ports" / "project" / "S3" / "ESP32-S3-SuperMini-16lane"
PIX_IMAGE = ROOT / "artifacts" / "ESP32-S3-SuperMini__ESP32-S3-SuperMini-16lane.bin"
PIX_ASSETS = (
    "effects/effects.json",
    "map/textkit.json",
    "modes/rainbow.json",
    "modes/rgb_breath.json",
    "modes/white_breath.json",
    "registry.json",
)

CMD_SYS_TASK_QUERY = 0x1005
CMD_SYS_TASK_RSP = 0x1006
CMD_PIPESTATS = 0xF071
CMD_PIPESTATS_RSP = 0xF072
CMD_PIXDIAG = 0xF079
CMD_PIXDIAG_RSP = 0xF07A
CMD_FPS = 0xF081
CMD_FPS_RSP = 0xF082
CMD_MODE_LIST = 0x3101
CMD_MODE_LIST_RSP = 0x3102
CMD_MODE_GET = 0x3103
CMD_MODE_GET_RSP = 0x3104
CMD_MODE_SET = 0x3105
CMD_MODE_STOP = 0x3106

PIX_TASK_NAMES = ("render", "pixel_encode_task", "pixel_paint_task", "pixel_effect_task")


def _say(msg: str) -> None:
    print(msg, flush=True)


# ── NC4 小工具（只做這支 lab 要的兩件事）────────────────────────────


def _open(port: str, wait: float = 0.4):
    # open_serial：Windows 開 port 唔好拉 DTR／RTS，否則每開一次就 reset 板子。
    s = open_serial(port)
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


def _ports() -> list[str]:
    """現時插住的 NC4 USB port 清單（Windows COM／macOS usbmodem）。

    Windows 的 COM 號重啟後可能改變，所以 wait_board 要掃返全部。
    """
    if sys.platform.startswith("win"):
        try:
            from serial.tools import list_ports
        except Exception:                                   # noqa: BLE001
            return []
        out = []
        for p in list_ports.comports():
            hwid = (p.hwid or "").upper()
            desc = (p.description or "").upper()
            if "VID:PID=303A" in hwid or "USB SERIAL DEVICE" in desc:
                out.append(p.device)
        return sorted(out)
    return sorted(glob.glob("/dev/cu.usbmodem*"))


def wait_board(port: str, addr: int, timeout: float = 25.0):
    """等板子重啟完、新 cID 起到為止。回 (status, 實際 port) 或 (None, None)。

    重啟之後 port 名可能變（USJ 重新枚舉；Windows 的 COM 號亦會變），所以原
    port 開唔到時會掃一次全部 NC4 port 逐個試（lab 用：一次只插一塊板做設定）。
    """
    t_end = time.time() + timeout
    while time.time() < t_end:
        cands = [port] + [p for p in _ports() if p != port]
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
def _put(port: str, local: Path, remote: str, addr: int | None = None) -> bool:
    cmd = [sys.executable, str(TOOLS / "nc4_file.py"), "--port", port]
    if addr is not None:
        cmd += ["--addr", hex(addr)]
    cmd += ["put", str(local), remote]
    r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if r.returncode != 0:
        _say(f"  上傳失敗 {local.name} → {remote}\n{r.stdout}{r.stderr}")
        return False
    _say("  " + (r.stdout.strip() or f"OK {local.name} → {remote}"))
    return True


def _mkdir(port: str, path: str, addr: int | None = None) -> None:
    """FILE_MKDIR（store-relative；會連父目錄）。已存在都當成功。"""
    cmd = [sys.executable, str(TOOLS / "nc4_file.py"), "--port", port]
    if addr is not None:
        cmd += ["--addr", hex(addr)]
    cmd += ["mkdir", path]
    subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")


def _bin_query(port: str, cmd: int, rsp: int, payload: bytes = b"",
               addr: int = ADDR_BROADCAST, timeout: float = 3.0):
    """送一個指令、等指定回覆；回 payload bytes 或 None。"""
    try:
        with _open(port, wait=0.35) as s:
            s.reset_input_buffer()
            s.write(pack(cmd, payload, addr))
            rd = Reader(s)
            f = rd.wait_for({rsp}, timeout)
    except Exception as e:                                  # noqa: BLE001
        _say(f"  cmd 0x{cmd:04X} @ 0x{addr:04X} 失敗：{e}")
        return None
    return None if f is None else f[1]


def _json_query(port: str, cmd: int, rsp: int, payload: bytes = b"",
                addr: int = ADDR_BROADCAST, timeout: float = 3.0):
    """送指令＋解析 [len u16][JSON] 回覆（reply_json 的格式）。"""
    p = _bin_query(port, cmd, rsp, payload, addr, timeout)
    if p is None or len(p) < 2:
        return None
    n = struct.unpack_from("<H", p)[0]
    try:
        return json.loads(p[2:2 + n].decode("utf-8", "replace"))
    except json.JSONDecodeError:
        return None


def _mode_get(port: str, addr: int):
    """0x3103 MODE_GET → (mode_type, mode_id, elapsed_ms, total_ms, running) 或 None。"""
    p = _bin_query(port, CMD_MODE_GET, CMD_MODE_GET_RSP, addr=addr, timeout=2.0)
    if p is None or len(p) < 11:
        return None
    typ, mid = p[0], p[1]
    elapsed = struct.unpack_from("<I", p, 2)[0]
    total = struct.unpack_from("<I", p, 6)[0]
    return typ, mid, elapsed, total, p[10] != 0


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
            if not _put(args.port, hw_path, "/config/hardware.json", args.addr):
                return 1
            if not _put(args.port, sys_path, "/config/system.json", args.addr):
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


def _search_scan(port: str, timeout: float = 1.0, rounds: int = 2) -> list:
    """0x100D 搜尋掃描（回 nodes 列表）；舊 firmware 冇回覆 → 回空。"""
    nodes = {}
    for _ in range(max(1, rounds)):
        ser = open_serial(port, 115200, timeout=0.05)
        rd = Reader(ser)
        try:
            payload = struct.pack("<BHHB", 1, 0x0001, 300, 0)
            ser.reset_input_buffer()
            ser.write(pack(0x100D, payload, 0xFFFF))
            ser.flush()
            end = time.time() + 0.42
            while time.time() < end:
                fr = rd.poll(min(0.02, end - time.time()))
                if not fr:
                    continue
                cmd, data = fr
                if cmd != 0x100E or len(data) < 26 or data[0] != 1:
                    continue
                cid = struct.unpack_from("<H", data, 1)[0]
                if cid in nodes:
                    continue
                nodes[cid] = {
                    "cid": cid,
                    "role": data[3],
                    "mac": ":".join(f"{b:02X}" for b in data[4:10]),
                    "app": struct.unpack_from("<I", data, 14)[0],
                    "up_s": struct.unpack_from("<I", data, 18)[0],
                    "caps": struct.unpack_from("<I", data, 22)[0],
                }
        except Exception:
            pass
        finally:
            try:
                ser.close()
            except Exception:
                pass
    return [nodes[k] for k in sorted(nodes)]


def cmd_scan(args) -> int:
    addrs = []
    for a in args.addrs.split(","):
        a = a.strip()
        if a:
            addrs.append(int(a, 16))
    if getattr(args, "search", False):
        # 0x100D 搜尋掃描：唔使事先知 cid（FF STATUS_GET 已經 DROP）
        nodes = _search_scan(args.port, args.timeout)
        _say(f"經 {args.port} 搜尋掃描（0x100D）…")
        for n in nodes:
            _say(f"  0x{n['cid']:04X}  … role={n['role']} mac={n['mac']} "
                 f"app={n['app']:08x} up={n['up_s']}s caps=0x{n['caps']:x}")
        _say(f"{len(nodes)} 個節點")
        return 0 if nodes else 1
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


def _net_snapshot(port: str, addr: int):
    """回一個快照：echo_drop／每條 link 的 echo·frames·bytes／uart0 bus 的 RX·TX 計數。

    用嚟做「送一幀之前／之後」的差分 —— 分得出「TX 有出」同「RX 有冇收到」。
    """
    st = status(port, "net", addr, timeout=2.0)
    if st is None:
        return None
    net = st.get("net", st)
    links = net.get("links") or {}
    out = {"echo_drop": links.get("echo_drop"), "link": {}, "uart": None}
    for e in links.get("links") or []:
        if isinstance(e, dict) and "name" in e:
            out["link"][str(e["name"])] = {
                "echo": int(e.get("echo", 0)),
                "frames": int(e.get("frames") or 0),
                "bytes": int(e.get("bytes") or 0),
            }
    for b in net.get("bus") or []:
        if isinstance(b, dict) and b.get("name") == "uart0":
            out["uart"] = {k: int(b.get(k) or 0) for k in
                           ("frames", "copied", "crc_err", "bad_hdr", "max_dlen",
                            "max_ok", "hwm")}
    return out


def _measure_echo(port: str, master: int, dead: int, wait: float):
    """量 master 的半雙工回音＋RX 有沒有字。

    回 dict：before／after／drops／tx_frames／rx_bytes／max_ok_delta／verdict 或 None。
    """
    before = _net_snapshot(port, master)
    if before is None:
        return None
    if before["link"].get("uart0", {}).get("echo") != 1:
        return {"verdict": "echo=0", "before": before}
    time.sleep(wait)
    try:
        with _open(port) as s:
            s.write(pack(CMD_STATUS_GET, struct.pack("<H", 3) + b"sys", dead))
            s.flush()
            time.sleep(wait)
    except Exception:                                        # noqa: BLE001
        return None
    after = _net_snapshot(port, master)
    if after is None:
        return None
    d_link_frames = after["link"].get("uart0", {}).get("frames", 0) - \
        before["link"].get("uart0", {}).get("frames", 0)
    d_link_bytes = after["link"].get("uart0", {}).get("bytes", 0) - \
        before["link"].get("uart0", {}).get("bytes", 0)
    d_rx = after["uart"]["copied"] - before["uart"]["copied"] if after["uart"] else 0
    d_max_ok = after["uart"]["max_ok"] - before["uart"]["max_ok"] if after["uart"] else 0
    d_crc = after["uart"]["crc_err"] - before["uart"]["crc_err"] if after["uart"] else 0
    d_drop = (after["echo_drop"] or 0) - (before["echo_drop"] or 0)
    if d_rx == 0 and d_max_ok == 0:
        verdict = "no-rx"
    elif d_drop >= 2:
        verdict = "echo"
    else:
        verdict = "rx-no-echo"
    return {"before": before, "after": after, "link_frames": d_link_frames,
            "link_bytes": d_link_bytes, "rx_bytes": d_rx, "max_ok": d_max_ok,
            "crc_err": d_crc, "drop": d_drop, "verdict": verdict}


def cmd_echo(args) -> int:
    master = int(args.master, 16)
    dead = int(args.addr, 16)
    _say(f"回音量測：master=0x{master:04X}、死位址=0x{dead:04X}")
    m = _measure_echo(args.port, master, dead, args.wait)
    if m is None:
        _say("讀唔到 master 的 net（master 冇回覆／舊 firmware）")
        return 1
    if m.get("verdict") == "echo=0":
        _say("  uart0 的 links[].echo = 0 → 回音抑制冇開，echo_drop 永遠唔會動。"
             "\n  要量硬件有冇回音：先把 master 的角色配置 uart0 echo 改成 1 再上配置。")
        return 1
    _say(f"  TX：link.uart0 frames +{m['link_frames']}、bytes +{m['link_bytes']}")
    _say(f"  RX：uart0 bus copied +{m['rx_bytes']} B、max_ok +{m['max_ok']}、"
         f"crc_err +{m['crc_err']}；echo_drop +{m['drop']}")
    v = m["verdict"]
    if v == "no-rx":
        _say("結論：**RX 完全冇字**（連 master 自己的 TX 都收唔到）→ IO2 冇並埋同一條 net／"
             "線未接實／對面冇電。唔係 firmware：TX 已確認有出（link.uart0 有加）。\n"
             "  單線半雙工正確接法＝每塊板 IO1(TX)＋IO2(RX) 並埋同一條線，三塊再並埋＋共地；"
             "接好之後這裡一定會見到 echo_drop 上升。")
    elif v == "echo":
        _say("結論：這條線 **會 echo**（半雙工，master 聽到自己）→ links[].echo=1 生效，"
             "回音已被丟棄（唔會重複執行、唔會 echo 返主機）。")
    else:
        _say("結論：RX 有字但唔係自己的回音（可能 (a) 硬件有方向控制／收發器，TX 時 RX 靜音；"
             "或 (b) 匯流排上其實有其它板在講嘢）。轉寄照常。")
    ok = v in ("echo", "rx-no-echo")
    return 0 if ok else 1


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
    r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    out = (r.stdout or "") + (r.stderr or "")
    # 進度行用 CR 覆寫同一行；拆成多行只留最後 14 行
    lines = [ln.strip() for ln in out.replace(chr(13), chr(10)).splitlines() if ln.strip()]
    for ln in lines[-14:]:
        _say("  " + ln)
    if r.returncode != 0:
        _say("OTA 失敗 → 試 --abort 清 session")
        subprocess.run([sys.executable, str(TOOLS / "ota.py"),
                        "--port", args.port, "--addr", hex(addr), "--abort"],
                       capture_output=True, text=True, encoding="utf-8", errors="replace")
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


def _load_json(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


def _tasks_of(tasks) -> dict:
    """0x1006 compact list → {name: (level, loops, started)}。"""
    out: dict = {}
    if not isinstance(tasks, list):
        return out
    for t in tasks:
        if isinstance(t, dict) and "name" in t:
            out[str(t["name"])] = (int(t.get("level", -9)), int(t.get("loops", 0)),
                                   int(t.get("started", 0)))
    return out


def _verify_pixel(port: str, addr: int, image: Path | None = None) -> int:
    """合併模式的收貨閘門：cID／UART link／四條 pixel 任務／0xF081／I80 1×8bit×px1。"""
    ok = True
    st = status(port, "sys", addr)
    if st is None:
        _say("  ✗ status sys 冇回覆")
        return 1
    s = st.get("sys", st)
    cid = int(s.get("cid", 0))
    _say(f"  status：cid=0x{cid:04X} fw={s.get('fw')} app={s.get('app')} "
         f"rst={s.get('rst')} up={s.get('up_s')}s")
    if cid != addr:
        ok = False
        _say(f"  ✗ cID 0x{cid:04X} ≠ 期望 0x{addr:04X}（role 配置冇生效？）")

    net = status(port, "net", addr)
    if net is None:
        ok = False
        _say("  ✗ status net 冇回覆")
    else:
        n = net.get("net", net)
        links = n.get("links") or {}
        ln = links.get("links") or []
        names = [e.get("name") for e in ln if isinstance(e, dict)]
        ech = {e.get("name"): e.get("echo") for e in ln if isinstance(e, dict)}
        buses = [b.get("name") for b in (n.get("bus") or []) if isinstance(b, dict)]
        _say(f"  bus={buses} links={names} echo={ech} echo_drop={links.get('echo_drop')}")
        if "uart0" not in names:
            ok = False
            _say("  ✗ 冇 uart0 link（UART 冇起？）")
        if "usb0" not in names:
            ok = False
            _say("  ✗ 冇 usb0 link（USB route 冇了？）")

    tl = _tasks_of(_json_query(port, CMD_SYS_TASK_QUERY, CMD_SYS_TASK_RSP, addr=addr))
    if not tl:
        ok = False
        _say("  ✗ 0x1005 任務清單讀唔到")
    else:
        desc = ", ".join(f"{n}=lv{tl[n][0]}/loop{tl[n][1]}/st{tl[n][2]}"
                         for n in PIX_TASK_NAMES if n in tl)
        _say(f"  pixel 任務：{desc or '（一個都冇）'}")
        for n in PIX_TASK_NAMES:
            if n not in tl:
                ok = False
                _say(f"  ✗ 缺任務 {n}（pixel 映像？tasks.json？）")
            elif tl[n][0] != 4 or tl[n][2] != 1 or tl[n][1] < 1:
                ok = False
                _say(f"  ✗ 任務 {n} 未起：level={tl[n][0]} started={tl[n][2]} loops={tl[n][1]}")

    fps = _json_query(port, CMD_FPS, CMD_FPS_RSP, addr=addr)
    if not isinstance(fps, dict) or not fps.get("target_us"):
        ok = False
        _say(f"  ✗ 0xF081 冇節拍：{fps}")
    else:
        _say(f"  0xF081：target={fps.get('target_us')}us n={fps.get('n')} "
             f"frames={fps.get('frames')} avg={fps.get('avg_us')} "
             f"overrun={fps.get('overrun')} starved={fps.get('starved')}")

    dg = _json_query(port, CMD_PIXDIAG, CMD_PIXDIAG_RSP, addr=addr)
    if not isinstance(dg, dict):
        ok = False
        _say("  ✗ 0xF079 冇回覆")
    else:
        rj = dg.get("render") or {}
        lanes = rj.get("lanes") or []
        l0 = lanes[0] if lanes and isinstance(lanes[0], dict) else {}
        _say(f"  0xF079：px={dg.get('px')} jobs={dg.get('jobs')} runs={dg.get('runs')} "
             f"mode={dg.get('mode')} render_frames={rj.get('render_frames')} "
             f"fail={rj.get('fail')} lane0={l0.get('be')}/{l0.get('lanes')}lane/"
             f"{l0.get('width')}bit/px{l0.get('px')}")
        if dg.get("jobs", 0) < 1:
            ok = False
            _say("  ✗ layout 冇 job（mode／group／effect 名對唔上？）")
        if l0.get("be") != "i80" or l0.get("lanes") != 1 or l0.get("width") != 8:
            ok = False
            _say("  ✗ I80 lane 唔係 1 lane／8-bit（driver.json／hardware.json 冇生效？）")
        if l0.get("px") != 1:
            ok = False
            _say("  ✗ I80 px 唔係 1")
        if not rj.get("render_frames", 0):
            ok = False
            _say("  ✗ render 冇推過幀")
        if rj.get("fail", 0):
            ok = False
            _say(f"  ✗ render fail={rj.get('fail')}")

    _say("合併模式驗證：" + ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


def cmd_pixel(args) -> int:
    """上合併配置（UART 半雙工＋板載 RGB GPIO48）＋pixel 資產＋OTA 16lane 映像。"""
    role_file = ROLES.get(args.role)
    if role_file is None:
        _say(f"未知角色 {args.role}（可用：{', '.join(ROLES)}）")
        return 2
    hw_file = Path(args.hw) if getattr(args, "hw", None) else CONFIG / "hardware-uart-i80-48.json"
    hw = _load_json(hw_file)
    drv = _load_json(CONFIG / "driver-led48.json")
    sysdoc = _load_json(CONFIG / role_file)
    if args.baud:
        hw["UART"]["list"][0]["baudrate"] = args.baud
    addr = int(str(sysdoc["cID"]), 16)
    u = hw["UART"]["list"][0]
    led = drv["LED_WS2812"]["list"][0]
    _say(f"合併模式 {args.role}：cID=0x{addr:04X}｜UART TX=IO{u['GPIO']['tx']}"
         f" RX=IO{u['GPIO']['rx']}@{u['baudrate']}｜I80 data={hw['I80']['list'][0]['data']}"
         f"｜LED {led['px']} px（{led['order']}）")

    with tempfile.TemporaryDirectory() as td:
        tmp = Path(td)
        hw_path, drv_path, sys_path = (tmp / "hardware.json", tmp / "driver.json",
                                       tmp / "system.json")
        hw_path.write_text(json.dumps(hw, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        drv_path.write_text(json.dumps(drv, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        sys_path.write_text(json.dumps(sysdoc, ensure_ascii=False, indent=2) + "\n",
                            encoding="utf-8")
        if args.dry_run:
            _say(f"[dry-run] hardware {hw_path} → /config/hardware.json")
            _say(f"[dry-run] driver   {drv_path} → /config/driver.json")
            _say(f"[dry-run] system   {sys_path} → /config/system.json")
            _say(f"[dry-run] tasks    {PIX_PROJECT / 'data/config/tasks.json'} → /config/tasks.json")
            _say(f"[dry-run] assets   {len(PIX_ASSETS)} 個 → /pixel/…")
            _say(f"[dry-run] OTA      {args.image}")
            return 0
        # 次序：hardware → driver → system → tasks → pixel 資產；之後 OTA。
        if not _put(args.port, hw_path, "/config/hardware.json", args.addr):
            return 1
        if not _put(args.port, drv_path, "/config/driver.json", args.addr):
            return 1
        if not _put(args.port, sys_path, "/config/system.json", args.addr):
            return 1
        if not _put(args.port, PIX_PROJECT / "data" / "config" / "tasks.json",
                    "/config/tasks.json", args.addr):
            return 1
        if not args.skip_assets:
            for d in ("/pixel/effects", "/pixel/map", "/pixel/modes"):
                _mkdir(args.port, d, args.addr)
            for rel in PIX_ASSETS:
                if not _put(args.port, PIX_PROJECT / "data" / "pixel" / rel,
                            f"/pixel/{rel}", args.addr):
                    return 1

    if args.no_ota:
        _say("--no-ota：配置已上（唔 OTA）")
    else:
        img = Path(args.image)
        if not img.is_file():
            _say(f"image 唔存在：{img}")
            return 1
        _say(f"OTA {img.name}（{img.stat().st_size} B）…")
        cmd = [sys.executable, str(TOOLS / "ota.py"), "--port", args.port]
        if args.addr is not None:
            # 經 master：單播（廣播會被轉寄、再由匯流排上所有板一齊執行 OTA）
            cmd += ["--addr", hex(args.addr)]
        cmd += [str(img)]
        r = subprocess.run(cmd, capture_output=True, text=True,
                           encoding="utf-8", errors="replace")
        out = (r.stdout or "") + (r.stderr or "")
        lines = [ln.strip() for ln in out.replace(chr(13), chr(10)).splitlines() if ln.strip()]
        for ln in lines[-10:]:
            _say("  " + ln)
        if r.returncode != 0:
            _say("OTA 失敗 → 試 --abort 清 session")
            subprocess.run([sys.executable, str(TOOLS / "ota.py"), "--port", args.port,
                            "--abort"], capture_output=True, text=True, encoding="utf-8", errors="replace")
            return r.returncode

    if args.no_reboot:
        _say("--no-reboot：唔重啟（下次 reboot 才生效）")
        return 0
    _say("reboot…")
    try:
        reboot(args.port, ADDR_BROADCAST)
    except Exception as e:                                   # noqa: BLE001
        _say(f"  reboot 送出失敗（可能已經 reset）：{e}")
    st, port_new = wait_board(args.port, addr, timeout=args.timeout)
    if st is None:
        _say(f"重啟後 {args.timeout:g} s 內冇回覆（addr 0x{addr:04X}／USB port？）")
        return 1
    if port_new != args.port:
        _say(f"port 變成 {port_new}（之後用這個）")
    return _verify_pixel(port_new, addr)


def cmd_modesync(args) -> int:
    """廣播 MODE_SET（同一個 start_delay）→ 逐板 MODE_GET 量起播相位。"""
    addrs = [int(a, 16) for a in args.addrs.split(",") if a.strip()]
    _say(f"廣播 MODE_SET：mode_type=1 mode_id={args.mode} delay={args.delay} ms"
         f"（無 ACK；經 master 轉寄）")
    ok, _diffs = _do_modesync(args.port, addrs, args.mode, args.delay,
                              args.samples, args.interval, args.first_wait)
    return 0 if ok else 1


def _count_replies(port: str, cmd: int, rsp: int, payload: bytes, addr: int,
                   timeout: float = 2.0) -> int:
    """送一幀，數指定回覆幀的數量（用嚟驗「自己位址只回一個」）。"""
    n = 0
    try:
        with _open(port, wait=0.3) as s:
            s.reset_input_buffer()
            s.write(pack(cmd, payload, addr))
            rd = Reader(s)
            while rd.wait_for({rsp}, timeout) is not None:
                n += 1
                timeout = 0.4          # 第一幀之後只等短時間收重複
    except Exception as e:                                   # noqa: BLE001
        _say(f"  數回覆失敗：{e}")
    return n


def cmd_loopback(args) -> int:
    """冇 Slave 時用 UART 內部 loopback 驗 RX／parser／轉寄／回音抑制（combined 模式）。"""
    addr = int(args.addr, 16)
    st = status(args.port, "sys", addr)
    if st is None:
        _say("板子冇回覆（port／addr？）")
        return 1
    _say(f"開始：0x{addr:04X}（{args.port}）")

    if not args.no_upload:
        if not _put(args.port, CONFIG / "hardware-uart-i80-48-loopback.json",
                    "/config/hardware.json", addr):
            return 1
        _say("reboot（loopback=1）…")
        reboot(args.port, ADDR_BROADCAST)
        st, port = wait_board(args.port, addr, timeout=args.timeout)
        if st is None:
            _say(f"重啟後 {args.timeout:g} s 內冇回覆")
            return 1
        args.port = port

    ok = True
    # ① 自己位址 STATUS_GET：冇回音抑制會回 2 次（USB 一次＋loopback 一次）
    kb = b"sys"
    payload = struct.pack("<H", len(kb)) + kb
    n = _count_replies(args.port, CMD_STATUS_GET, CMD_STATUS_RSP, payload, addr)
    _say(f"① 自己位址 STATUS_GET 回覆數 = {n}（正常 1；echo 抑制失效會係 2）")
    if n != 1:
        ok = False

    # ② RX／parser／回音表
    net = status(args.port, "net", addr)
    if net is None:
        _say("② status net 冇回覆")
        ok = False
    else:
        nw = net.get("net", net)
        uart = next((b for b in (nw.get("bus") or [])
                     if isinstance(b, dict) and b.get("name") == "uart0"), None)
        links = nw.get("links") or {}
        drop = links.get("echo_drop")
        _say(f"② uart0 bus：frames={uart.get('frames')} copied={uart.get('copied')} "
             f"max_dlen={uart.get('max_dlen')} max_ok={uart.get('max_ok')} "
             f"crc_err={uart.get('crc_err')} bad_hdr={uart.get('bad_hdr')}；"
             f"echo_drop={drop}")
        if not uart or not uart.get("max_ok"):
            _say("   ✗ RX／parser 冇收到完整幀")
            ok = False
        if not drop:
            _say("   ✗ echo_drop = 0（回音抑制冇動過？）")
            ok = False

    # ③ pixel 管線同時要正常（combined 模式的意義）
    fps = _json_query(args.port, CMD_FPS, CMD_FPS_RSP, addr=addr)
    dg = _json_query(args.port, CMD_PIXDIAG, CMD_PIXDIAG_RSP, addr=addr)
    if not isinstance(fps, dict) or not fps.get("target_us"):
        _say(f"③ px／0xF081 唔正常：{fps}")
        ok = False
    else:
        rj = (dg or {}).get("render") or {}
        l0 = (rj.get("lanes") or [{}])[0]
        _say(f"③ 0xF081：n={fps.get('n')} frames={fps.get('frames')} "
             f"avg={fps.get('avg_us')} overrun={fps.get('overrun')}；"
             f"px={(dg or {}).get('px')} lane0={l0.get('be')}/{l0.get('lanes')}lane/"
             f"{l0.get('width')}bit/px{l0.get('px')} fail={rj.get('fail')}")
        if not rj.get("render_frames", 0) or rj.get("fail", 0):
            ok = False

    if not args.no_restore and not args.no_upload:
        _say("還原：上回 hardware-uart-i80-48.json（loopback=0）＋reboot…")
        if not _put(args.port, CONFIG / "hardware-uart-i80-48.json",
                    "/config/hardware.json", addr):
            return 1
        reboot(args.port, ADDR_BROADCAST)
        st, port = wait_board(args.port, addr, timeout=args.timeout)
        if st is None:
            _say(f"還原後 {args.timeout:g} s 內冇回覆")
            return 1
        net = status(port, "net", addr)
        nw = (net or {}).get("net", net or {})
        uart = next((b for b in (nw.get("bus") or [])
                     if isinstance(b, dict) and b.get("name") == "uart0"), None)
        _say(f"還原後 uart0 bus frames={(uart or {}).get('frames')} "
             f"echo_drop={(nw.get('links') or {}).get('echo_drop')}")
    _say("loopback 自測：" + ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


def _ota_slave(port: str, addr: int, image: Path, chunk: int = 0):
    """經橋／直插 OTA 一個 addr；回 (ok, WRITE 行, 原始輸出)。"""
    cmd = [sys.executable, str(TOOLS / "ota.py"), "--port", port, "--addr", hex(addr),
           str(image)]
    if chunk:
        cmd += ["--chunk", str(chunk)]
    r = subprocess.run(cmd, capture_output=True, text=True,
                       encoding="utf-8", errors="replace")
    out = (r.stdout or "") + (r.stderr or "")
    write_line = ""
    for ln in out.replace("\r", "\n").splitlines():
        if "WRITE ok" in ln:
            write_line = ln.strip()
    return r.returncode == 0, write_line, out


def _do_modesync(port: str, addrs: list[int], mode: int, delay: int,
                 samples: int, interval: float, first_wait: float = 0.3):
    """廣播 MODE_SET（同一個 start_delay）→ 逐板 MODE_GET；回 (ok, 第一輪相位差字串)。"""
    payload = struct.pack("<BBHB", 1, mode, delay & 0xFFFF, 255)
    with _open(port, wait=0.3) as s:
        s.reset_input_buffer()
        s.write(pack(CMD_MODE_SET, payload, ADDR_BROADCAST))
        s.flush()
        time.sleep(0.25)
    t0 = time.time()
    time.sleep(max(0.2, delay / 1000.0 + first_wait))
    first: dict[int, int] = {}
    ok = True
    for k in range(samples):
        now = time.time() - t0
        parts = []
        for a in addrs:
            mg = _mode_get(port, a)
            if mg is None:
                ok = False
                parts.append(f"0x{a:04X}=冇回覆")
                continue
            typ, mid, el, total, run = mg
            if k == 0:
                first[a] = el
            parts.append(f"0x{a:04X}=id{mid}/elapsed={el}ms/run={int(run)}")
        _say(f"  [{now:6.2f}s] " + "  ".join(parts))
        if k + 1 < samples:
            time.sleep(interval)
    diffs = ""
    if first:
        base = first.get(addrs[0])
        if base is not None:
            diffs = "  ".join(f"0x{a:04X}={first[a] - base:+d}ms"
                              for a in addrs if a in first)
            _say(f"  第一輪相位差（對 0x{addrs[0]:04X}）：{diffs}")
    return ok, diffs


def cmd_full(args) -> int:
    """一條命令跑完成套驗收：Master 合併模式 → scan → 回音／接線 → 經橋 OTA → 3 機同步。"""
    addrs = [int(a, 16) for a in args.addrs.split(",") if a.strip()]
    if not addrs:
        _say("--addrs 係空")
        return 2
    master = addrs[0]
    img = Path(args.image)
    steps: list[tuple[str, bool, str]] = []

    def step(name: str, ok: bool, detail: str = "") -> bool:
        steps.append((name, ok, detail))
        _say(f"[{'PASS' if ok else 'FAIL'}] {name}" + (f"：{detail}" if detail else ""))
        return ok

    _say(f"== 全鏈路驗收：master=0x{master:04X}（{args.port}）、"
         f"addrs={[hex(a) for a in addrs]} ==")

    # ① Master 本身（合併模式的收貨閘門）
    step("Master 合併模式（四任務／0xF081／I80／UART）",
         _verify_pixel(args.port, master) == 0)

    # ② 掃匯流排
    alive = []
    for a in addrs:
        if status(args.port, "sys", a, timeout=args.timeout) is not None:
            alive.append(a)
    step("scan", len(alive) == len(addrs), f"{len(alive)}/{len(addrs)} 有回覆")

    # ③ 半雙工接線（TX 有出 vs RX 有冇字）
    m = _measure_echo(args.port, master, 0x00F0, 0.5)
    if m is None:
        step("回音／接線", False, "讀唔到 net")
    elif m.get("verdict") == "no-rx":
        step("回音／接線", False,
             f"RX 0 字（TX {m['link_frames']} 幀有出）→ IO2 未接同一條 net")
    elif m.get("verdict") == "echo":
        step("回音／接線", True,
             f"echo_drop +{m['drop']}、RX +{m['rx_bytes']} B（半雙工正常）")
    else:
        step("回音／接線", True,
             f"RX +{m['rx_bytes']} B、無 self-echo（硬件有方向控制？）")

    # ④ 經橋 OTA 去每個 Slave（真 Master 轉寄＋Slave 回覆路徑）
    slaves = [a for a in alive if a != master]
    if args.skip_ota:
        step("經橋 OTA", True, "--skip-ota")
    elif not slaves:
        step("經橋 OTA", False, "冇 Slave 在線")
    else:
        if not img.is_file():
            step("經橋 OTA", False, f"image 唔存在：{img}")
        else:
            for a in slaves:
                ok, line, _ = _ota_slave(args.port, a, img, args.chunk)
                step(f"經橋 OTA → 0x{a:04X}", ok, line)
                if ok:
                    st, _p = wait_board(args.port, a, timeout=args.timeout)
                    if st is None:
                        step(f"0x{a:04X} OTA 後重啟", False, "冇回覆")
                    else:
                        s = st.get("sys", st)
                        step(f"0x{a:04X} OTA 後重啟", True,
                             f"fw={s.get('fw')} app={s.get('app')} cid=0x{int(s.get('cid', 0)):04X}")

    # ⑤ 三機同步起播＋相位
    if not slaves:
        step("廣播 MODE_SET＋逐板相位", False, "冇 Slave 在線")
    else:
        ok, diffs = _do_modesync(args.port, [master] + slaves, args.mode,
                                 args.delay, 3, 2.0)
        step("廣播 MODE_SET＋逐板相位", ok, diffs)

    _say("\n== 摘要 ==")
    for name, ok, detail in steps:
        _say(f"  {'✓' if ok else '✗'} {name}" + (f"（{detail}）" if detail else ""))
    nok = sum(1 for _, ok, _ in steps if ok)
    _say(f"{nok}/{len(steps)} 步 PASS")
    return 0 if nok == len(steps) else 1


# ── 接線診斷（要 tests 映像：test_action 的 0xF025–0xF027，回 0xF004 JSON）──
CMD_GPIO_CFG = 0xF025
CMD_GPIO_SET = 0xF026
CMD_GPIO_GET = 0xF027
CMD_TEST_RSP = 0xF004

# 只掃安全腳：避開 26–37（flash／PSRAM）、19/20（USB）、43/44（console —— 一改就冇 USB）、
# 0/3/45/46（strapping）、48（板載 LED 由 I80 驅動）。錯腳位可以整死板或者 crash。
WIRE_SCAN_PINS = [1, 2, 4, 5, 6, 7, 8, 15, 16, 17, 18, 21, 38, 39, 40, 41, 42, 43, 44, 47]
# 43/44 = 板頭 label "TX"/"RX"（GPIO43/44）；呢塊板 console 走 USB-Serial-JTAG，
# 所以 43/44 係自由腳（唔會整死 USB）；用家好可能就係插咗呢兩支。


def _gpio_cfg(port: str, addr: int, pin: int, mode: int, pull: int, level: int = 0):
    return _json_query(port, CMD_GPIO_CFG, CMD_TEST_RSP,
                       bytes([pin, mode, pull, level]), addr)


def _gpio_get(port: str, addr: int, pins: list[int]):
    """0xF027 一次最多 16 支腳（超過回 {"err":"args"}）→ 自動分 chunk 合併。"""
    pins = list(pins)
    out: dict = {"n": 0, "levels": []}
    for i in range(0, len(pins), 8):
        chunk = pins[i:i + 8]
        r = _json_query(port, CMD_GPIO_GET, CMD_TEST_RSP,
                        bytes([len(chunk)] + chunk), addr)
        if not isinstance(r, dict) or not isinstance(r.get("levels"), list):
            return None
        out["levels"].extend(r["levels"])
        out["n"] += len(r["levels"])
    return out


def cmd_wirediag(args) -> int:
    """用 tests 映像的 GPIO 指令遠端量接線：pull-down 時邊支腳被外部拉高＝匯流排。

    原理：另外兩塊板通電之後 UART TX idle = high（push-pull），會把匯流排拉高。
    將 master 自己一支腳改做 input＋pull-down，如果讀到 1，就代表嗰支腳真係
    接住條被外部驅動嘅線。逐支腳掃描就可以證實 TX／RX 有冇接到匯流排、甚至
    搵出「其實插咗喺邊支腳」。
    """
    addr = int(args.addr, 16)
    tx, rx = args.tx_pin, args.rx_pin
    pins = list(WIRE_SCAN_PINS)
    _say(f"== 接線診斷（{args.port} @ 0x{addr:04X}；IO{tx}=TX、IO{rx}=RX）==")
    base = _gpio_get(args.port, addr, [tx, rx])
    _say(f"  ① 現狀（UART 未拆）：{base}")
    if base is None:
        _say("  0xF027 冇回覆 → 呢個唔係 tests 映像？")
        return 1

    # ② 全部掃描腳改 input＋pull-down；被外部拉高的腳 = 匯流排
    bad_cfg = []
    for p in pins:
        r = _gpio_cfg(args.port, addr, p, 1, 2)
        if not isinstance(r, dict) or r.get("err") not in (None, "ESP_OK"):
            bad_cfg.append(p)
    if bad_cfg:
        _say(f"  ⚠ 以下腳 GPIO_CFG 失敗：{bad_cfg}")
    down = _gpio_get(args.port, addr, pins)
    hits: list[int] = []
    if isinstance(down, dict) and isinstance(down.get("levels"), list):
        hits = [pins[i] for i, lv in enumerate(down["levels"]) if lv == 1]
    _say(f"  ② pull-down 掃描（腳 {pins}）：")
    _say(f"     讀到高電平 = {hits if hits else '（冇）'}"
         + ("  ← 呢啲腳接住被外部驅動的匯流排" if hits else ""))

    # ③ pull-up：仍然讀 0 → 被拉低／short GND
    for p in pins:
        _gpio_cfg(args.port, addr, p, 1, 1)
    up = _gpio_get(args.port, addr, pins)
    lows: list[int] = []
    if isinstance(up, dict) and isinstance(up.get("levels"), list):
        lows = [pins[i] for i, lv in enumerate(up["levels"]) if lv == 0]
    _say(f"  ③ pull-up 掃描：讀到低電平 = {lows if lows else '（冇）'}"
         + ("  ← 呢啲腳被拉低／short GND" if lows else ""))

    # ④ 判讀
    ok = False
    if tx in hits and rx in hits:
        _say("  → 結論：TX／RX **都接在同一條被外部驅動（idle-high）的線** → 接線正確。"
             "（如果 UART 仍然收唔到，就唔係接線，係 UART TX pad 冇出／對面冇電）")
        ok = True
    elif tx in hits or rx in hits:
        which = f"IO{tx}" if tx in hits else f"IO{rx}"
        _say(f"  → 結論：只有 {which} 接在匯流排，另一支浮空 → 檢查另一支腳／線。")
    elif hits:
        _say(f"  → 結論：TX／RX **都唔在匯流排**；匯流排似乎接在其它腳 {hits}。"
             f"請確認實際插喺邊幾支腳（預期 IO{tx}／IO{rx}）。")
    else:
        _say("  → 結論：所有掃描腳都冇被外部驅動。可能 (a) 線未接／斷，(b) 其它板未通電或"
             "UART 未起（idle 唔 drive high），(c) 線被拉低——睇 ③。")
    if tx in lows or rx in lows:
        bad = [f"IO{p}" for p in (tx, rx) if p in lows]
        _say(f"  ⚠ {'／'.join(bad)} pull-up 都讀 0 → 嗰條線可能 short 去 GND。")

    # ⑤ TX→RX 直連測試：把 TX 腳做 output 拉高／拉低，讀 RX 腳。
    #    最適合用「同一塊板 IO1↔IO2 插一條 jumper」驗 pin：高→1、低→0 就係直連。
    if not args.no_loop:
        _gpio_cfg(args.port, addr, tx, 0, 0, 1)
        hi = _gpio_get(args.port, addr, [rx])
        _gpio_cfg(args.port, addr, tx, 0, 0, 0)
        lo = _gpio_get(args.port, addr, [rx])
        hiv = (hi or {}).get("levels", [None])[0]
        lov = (lo or {}).get("levels", [None])[0]
        _say(f"  ④ TX 拉高→RX={hiv}、TX 拉低→RX={lov}")
        if hiv == 1 and lov == 0:
            _say(f"     → IO{tx} ↔ IO{rx} **直連**（pin／驅動正常；jumper 測試 PASS）")
        elif hiv == 1 and lov == 1:
            _say("     → TX 拉低時 RX 仍然 1：線上有其它板用力 drive high（並聯 contention），"
                 "或者 jumper 冇插；建議甩開其它板再試。")
        elif hiv == 0 and lov == 0:
            _say("     → 兩邊都讀 0：TX 冇驅動到 RX（jumper 未插／唔係呢兩支腳／腳壞）。")
        else:
            _say("     → 讀數異常，睇返上面 ①。")

    if not args.no_reboot:
        _say("  還原：reboot（UART 腳會重新 route）…")
        try:
            reboot(args.port, ADDR_BROADCAST)
        except Exception as e:                               # noqa: BLE001
            _say(f"  reboot 送出失敗：{e}")
        st, port_new = wait_board(args.port, addr, timeout=args.timeout)
        if st is None:
            _say("  還原後冇回覆（檢查 USB）")
            return 1
        if port_new != args.port:
            _say(f"  port 變成 {port_new}")
        net = status(port_new, "net", addr)
        nw = (net or {}).get("net", net or {})
        _say(f"  已還原（up={((st.get('sys') or st).get('up_s'))}s）；"
             f"echo_drop={(nw.get('links') or {}).get('echo_drop')}")
    _say("接線診斷：" + ("PASS（TX／RX 都在匯流排上）" if ok else "FAIL／要查線"))
    return 0 if ok else 1


def cmd_verify(args) -> int:
    addr = int(args.addr, 16)
    return _verify_pixel(args.port, addr)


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

    s = sub.add_parser("scan", help="按 ADDR 掃匯流排（或 --search 用 0x100D 搜尋掃描）")
    s.add_argument("--port", required=True)
    s.add_argument("--addrs", default=DEFAULT_ADDRS)
    s.add_argument("--timeout", type=float, default=2.0)
    s.add_argument("--search", dest="search", action="store_true",
                   help="搜尋掃描：用 0x100D 廣播點名（FF 廣播本身零回覆；0x100E 係單播 reply_cid）")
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

    p = sub.add_parser("pixel", help="合併模式：UART 半雙工＋板載 RGB LED（上配置／OTA／驗證）")
    p.add_argument("--port", required=True)
    p.add_argument("--role", required=True, choices=sorted(ROLES))
    p.add_argument("--image", default=str(PIX_IMAGE))
    p.add_argument("--hw", default=None,
                   help="hardware 設定檔（預設 config/hardware-uart-i80-48.json；"
                        "例：config/hardware-uart-i80-48-rx4.json）")
    p.add_argument("--addr", type=lambda v: int(v, 0), default=None,
                   help="FILE／OTA 的目標 ADDR（經橋做 Master 時要單播 0x0001；默認廣播）")
    p.add_argument("--baud", type=int, default=0, help="覆寫 baudrate（預設跟 config）")
    p.add_argument("--skip-assets", action="store_true")
    p.add_argument("--no-ota", action="store_true")
    p.add_argument("--no-reboot", action="store_true")
    p.add_argument("--dry-run", action="store_true")
    p.add_argument("--timeout", type=float, default=40.0)
    p.set_defaults(fn=cmd_pixel)

    wd = sub.add_parser("wirediag", help="遠端接線診斷（GPIO pull-down 掃描；要 tests 映像）")
    wd.add_argument("--port", required=True)
    wd.add_argument("--addr", default="0001")
    wd.add_argument("--tx-pin", type=int, default=1)
    wd.add_argument("--rx-pin", type=int, default=2)
    wd.add_argument("--no-loop", action="store_true", help="唔做 TX→RX 直連（jumper）測試")
    wd.add_argument("--no-reboot", action="store_true", help="唔 reboot 還原（UART 會斷，唔建議）")
    wd.add_argument("--timeout", type=float, default=40.0)
    wd.set_defaults(fn=cmd_wirediag)

    v = sub.add_parser("verify", help="驗合併模式（任務／0xF081／I80 lane／UART link）")
    v.add_argument("--port", required=True)
    v.add_argument("--addr", default="0001")
    v.set_defaults(fn=cmd_verify)

    lb = sub.add_parser("loopback", help="冇 Slave 時用 UART 內部 loopback 自測 RX／回音（combined）")
    lb.add_argument("--port", required=True)
    lb.add_argument("--addr", default="0001")
    lb.add_argument("--timeout", type=float, default=40.0)
    lb.add_argument("--no-upload", action="store_true", help="假設 loopback 已經係開住")
    lb.add_argument("--no-restore", action="store_true", help="測完唔還原 loopback=0")
    lb.set_defaults(fn=cmd_loopback)

    f = sub.add_parser("full", help="全鏈路驗收：驗 Master→scan→回音→經橋 OTA→3 機同步")
    f.add_argument("--port", required=True)
    f.add_argument("--addrs", default=DEFAULT_ADDRS)
    f.add_argument("--image", default=str(PIX_IMAGE))
    f.add_argument("--mode", type=int, default=2)
    f.add_argument("--delay", type=int, default=1000)
    f.add_argument("--chunk", type=int, default=0)
    f.add_argument("--skip-ota", action="store_true")
    f.add_argument("--timeout", type=float, default=40.0)
    f.set_defaults(fn=cmd_full)

    m = sub.add_parser("modesync", help="廣播 MODE_SET＋逐板 MODE_GET 量同步相位")
    m.add_argument("--port", required=True)
    m.add_argument("--mode", type=int, default=2, help="mode id（default 2 = rainbow）")
    m.add_argument("--delay", type=int, default=1000, help="start_delay_ms")
    m.add_argument("--addrs", default=DEFAULT_ADDRS)
    m.add_argument("--samples", type=int, default=3)
    m.add_argument("--interval", type=float, default=2.0)
    m.add_argument("--first-wait", type=float, default=0.3,
                   help="delay 到之後再等幾秒才第一輪取樣")
    m.set_defaults(fn=cmd_modesync)

    args = ap.parse_args()
    return args.fn(args)


if __name__ == "__main__":
    raise SystemExit(main())
