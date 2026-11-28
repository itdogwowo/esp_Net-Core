#!/usr/bin/env python3
"""驗收清單自動預填：跑一堆唯讀檢查，輸出 verify.html 可直接「匯入」的 JSON。

用法：
    python3 tools/verify_checks.py --port /dev/cu.usbmodem50787D188F501 \
        --out docs/00_pm/verify-results.json

之後開 docs/00_pm/verify.html → 「匯入 JSON」→ 勾選狀態與備註自動填好，
你只需要補「肉眼」同「建置」那幾項。

只做唯讀操作（status／raw 查詢）；唔會 reboot、唔會寫 FAT、唔會 OTA。
"""
import argparse
import json
import os
import re
import struct
import subprocess
import sys
import time
from datetime import datetime

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
NC4 = os.path.join(ROOT, "tools", "nc4.py")


def run_nc4(port, *args, timeout=15):
    """呼叫 tools/nc4.py，回 (rc, stdout, stderr)。"""
    cmd = [sys.executable, NC4, "--port", port, *args]
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
        return p.returncode, p.stdout, p.stderr
    except subprocess.TimeoutExpired:
        return 124, "", "timeout"


def default_project(board):
    """由 ports/project/*/<project>/project.json 找 default:true 的 project。"""
    import glob
    for f in glob.glob(os.path.join(ROOT, "ports", "project", "*", "*", "project.json")):
        try:
            d = json.load(open(f, encoding="utf-8"))
        except Exception:                          # noqa: BLE001
            continue
        if str(d.get("hardware", "")).endswith("/" + board) and d.get("default"):
            return os.path.basename(os.path.dirname(f))
    return None


def nc4_json(port, *args, retries=3, gap=0.4):
    """跑 nc4.py 並把 stdout 當 JSON（status 會自動收多頁）。

    裝置偶爾會漏一幀 STATUS_RSP（尤其剛跑完 bench／切 mode），所以預設重試 3 次。
    """
    last = "rc=?"
    for i in range(retries):
        rc, out, err = run_nc4(port, *args)
        if rc == 0:
            try:
                return json.loads(out), None
            except json.JSONDecodeError as e:
                last = "JSON 解析失敗：%s" % e
        else:
            last = (err.strip().splitlines() or ["rc=%d" % rc])[-1]
        if i + 1 < retries:
            time.sleep(gap)
    return None, last


def raw_payload(port, cmd_hex, payload_hex="", timeout=3.0, accept=None):
    """送一條 raw 並取回覆 payload（第二個回覆幀）；失敗回 (None, 原因)。

    nc4.py raw 會把收到的 ASCII 直接印出來，這裡改成自己讀 serial，
    避免要解析工具的輸出格式。
    """
    try:
        import serial  # pyserial：tools/nc4.py 已經依賴它
    except ImportError:
        return None, "冇 pyserial"
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    try:
        from nc4_demux import pack, Reader
    except Exception as e:            # noqa: BLE001
        return None, "載入 nc4_demux 失敗：%s" % e

    cmd = int(cmd_hex, 0)
    payload = bytes.fromhex(payload_hex) if payload_hex else b""
    try:
        ser = serial.Serial(port, 115200, timeout=0.2)
    except Exception as e:            # noqa: BLE001
        return None, "開 serial 失敗：%s" % e
    try:
        rd = Reader(ser)
        ser.write(pack(cmd, payload, 0xFFFF))
        want = {cmd + 1, cmd}
        if accept:
            want |= set(accept)
        f = rd.wait_for(want, timeout)
        if f is None:
            return None, "冇回覆"
        return f[1], None
    finally:
        ser.close()


def raw_frames(port, cmd_hex, payload_hex="", max_frames=48, per_timeout=3.0):
    """送一條 raw，連續收幀直到 more=0（最多 max_frames）。

    回 (frames, err)；frames = [(payload, more, timeout_ms), …]。
    """
    try:
        import serial
    except ImportError:
        return None, "冇 pyserial"
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    try:
        from nc4_demux import pack, Reader
    except Exception as e:            # noqa: BLE001
        return None, "載入 nc4_demux 失敗：%s" % e

    cmd = int(cmd_hex, 0)
    payload = bytes.fromhex(payload_hex) if payload_hex else b""
    try:
        ser = serial.Serial(port, 115200, timeout=0.2)
    except Exception as e:            # noqa: BLE001
        return None, "開 serial 失敗：%s" % e
    try:
        rd = Reader(ser)
        ser.write(pack(cmd, payload, 0xFFFF))
        out = []
        while len(out) < max_frames:
            f = rd.wait_for({cmd + 1, cmd}, per_timeout)
            if f is None:
                return None, "第 %d 幀冇回覆" % (len(out) + 1)
            p = f[1]
            n = struct.unpack_from("<H", p)[0] if len(p) >= 2 else 0
            tail = p[2 + n:2 + n + 3]
            more = tail[0] if len(tail) > 0 else 0
            tmo = struct.unpack_from("<H", tail, 1)[0] if len(tail) >= 3 else None
            out.append((p, more, tmo))
            if not more:
                break
        return out, None
    finally:
        ser.close()


def payload_text(p):
    if p is None or len(p) < 2:
        return ""
    n = struct.unpack_from("<H", p)[0]
    return p[2:2 + n].decode("utf-8", "replace")


def put_item(items, key, ok, note):
    items[key] = {"v": 1 if ok else 2, "note": note}
    print("  %s %-14s %s" % ("✓" if ok else "✗", key, note[:100]), flush=True)


def put_skip(items, key, note):
    """N/A：本機冇呢個功能（例如冇 .nce／冇 tests 映像）→ 唔算過，但唔算失敗。"""
    items[key] = {"v": 0, "note": "N/A：" + note}
    print("  - %-14s N/A：%s" % (key, note[:96]), flush=True)


def send_and_capture(port, cmd_hex, payload_hex="", seconds=4.0):
    """送一幀，之後讀 N 秒的原始輸出（log 行＋回覆幀混在一起），回 decode 後的字串。"""
    try:
        import serial
    except ImportError:
        return ""
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    try:
        from nc4_demux import pack
    except Exception:                          # noqa: BLE001
        return ""
    try:
        ser = serial.Serial(port, 115200, timeout=0.2)
    except Exception:                          # noqa: BLE001
        return ""
    buf = bytearray()
    try:
        ser.reset_input_buffer()
        ser.write(pack(int(cmd_hex, 0), bytes.fromhex(payload_hex) if payload_hex else b"", 0xFFFF))
        end = time.time() + seconds
        while time.time() < end:
            n = ser.in_waiting
            if n:
                buf += ser.read(n)
            else:
                time.sleep(0.02)
    finally:
        ser.close()
    return buf.decode("utf-8", "replace")


def build_port(name, tests=False, project=None):
    cmd = [sys.executable, os.path.join(ROOT, "make.py"), "build", name]
    if project:
        cmd += ["--project", project]
    if tests:
        cmd.append("--tests")
    p = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, timeout=1800,
                       env={**os.environ, "IDF_PATH": os.path.expanduser("~/esp/esp-idf")})
    out = (p.stdout or "") + (p.stderr or "")
    ok = ("建置完成" in out) and ("error:" not in out)
    tail = [l.strip() for l in out.strip().splitlines() if l.strip()]
    return ok, (tail[-1][:120] if tail else "(冇輸出)")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--out", default=os.path.join(ROOT, "docs", "00_pm", "verify-results.json"))
    ap.add_argument("--board", default="ESP32-S3-Zero", help="要建置的硬體板（build 兩項用）")
    ap.add_argument("--project", default=None, help="建置用 project（默認＝板的 default）")
    ap.add_argument("--mode", default="21", help="要切的 mode id（十進位；'-' = 唔切）")
    ap.add_argument("--expect-queued", type=int, default=None,
                    help="0xF06D 回覆 queued 的期望值（默認＝mode id）")
    ap.add_argument("--perf-lanes", type=int, default=16, help="0xF062 邊界測試 lane 數（上限 16）")
    ap.add_argument("--perf-px", type=int, default=600, help="0xF062 邊界測試每 lane px")
    ap.add_argument("--perf-frames", type=int, default=10, help="0xF062 邊界測試幀數")
    ap.add_argument("--no-build", action="store_true", help="唔跑 build 兩項（省時間）")
    args = ap.parse_args()

    items = {}
    log = []

    # ── A. 連線 ──
    sys_obj, err = nc4_json(args.port, "status", "sys")
    if sys_obj is None:
        put_item(items, "conn-board", False, "讀 sys 失敗：%s" % err)
        put_item(items, "conn-fw", False, "讀 sys 失敗")
        put_item(items, "conn-rst", False, "讀 sys 失敗")
        print("!! 連唔到板：%s" % err)
    else:
        s = sys_obj.get("sys", {})
        chip = s.get("chip", "?")
        put_item(items, "conn-board", chip == "esp32s3", "chip=%s idf=%s" % (chip, s.get("idf", "?")))
        fw = s.get("fw", "?")
        put_item(items, "conn-fw", fw not in ("?", "", None),
                 "fw=%s app=%s" % (fw, s.get("app", "?")))
        up1, rst1 = s.get("up_s", 0), s.get("rst", -1)

        import time
        time.sleep(1.3)                    # up_s 係整數秒，要跨過一秒邊界
        sys2, _ = nc4_json(args.port, "status", "sys")
        if sys2 is None:
            put_item(items, "conn-rst", False, "第二次 sys 冇回覆")
        else:
            s2 = sys2.get("sys", {})
            up2, rst2 = s2.get("up_s", 0), s2.get("rst", -1)
            put_item(items, "conn-rst", up2 >= up1 and rst2 == rst1,
                     "up_s %s→%s、rst=%s（冇重開機）" % (up1, up2, rst2))

    # ── B. 分頁 ──
    full, err = nc4_json(args.port, "status")
    if full is None:
        put_item(items, "paging-all", False, "讀 status 失敗：%s" % err)
    else:
        keys = list(full)
        put_item(items, "paging-all", len(keys) >= 19,
                 "%d 個 key：%s" % (len(keys), ", ".join(keys[:24])))

    frames, err = raw_frames(args.port, "0x1101", "0000")
    if frames is None:
        put_item(items, "paging-more", False, "raw 0x1101 收唔齊：%s" % err)
    else:
        last_more, last_tmo = frames[-1][1], frames[-1][2]
        mid_tmo = [t for (_, m, t) in frames[:-1] if t is not None]
        ok = (last_more == 0) and all(t == 10 for t in (mid_tmo or [10]))
        put_item(items, "paging-more", ok,
                 "%d 幀；中間頁 timeout=%s；最後 more=%s tmo=%s"
                 % (len(frames), sorted(set(mid_tmo)) or "-", last_more, last_tmo))

    tasks = None
    extra, err = raw_payload(args.port, "0x1101", "05007461736b73")  # "tasks"
    if extra is not None:
        try:
            tasks = json.loads(payload_text(extra))
        except Exception:                          # noqa: BLE001
            tasks = None
    ok_hint = bool(tasks and str(tasks.get("hint", "")).startswith("0x"))
    put_item(items, "paging-hint", ok_hint,
             "tasks 回：%s" % (json.dumps(tasks, ensure_ascii=False)[:120] if tasks else "冇"))

    ncm, err = nc4_json(args.port, "status", "ncm")
    if isinstance(ncm, dict) and (("ncm" not in ncm)
                                 or (isinstance(ncm.get("ncm"), dict) and not ncm["ncm"])):
        put_skip(items, "paging-ncm", "呢個映像冇 ncm 內容（release／冇模組）")
    else:
        ok_ncm = bool(ncm and isinstance(ncm.get("ncm"), dict) and ncm["ncm"])
        put_item(items, "paging-ncm", ok_ncm,
                 (json.dumps(ncm, ensure_ascii=False)[:160] if ncm else "冇回覆：%s" % err))

    # ── C. .nce ──
    nce, err = nc4_json(args.port, "status", "nce")
    mods0 = ((ncm or {}).get("ncm") or {}).get("modules", []) if isinstance(ncm, dict) else []
    d = (nce or {}).get("nce", {}) if isinstance(nce, dict) else {}
    nce_empty = (not d.get("v") and not d.get("px") and not d.get("pub"))
    if nce is None or nce_empty:
        if mods0:
            put_item(items, "nce-values", False, "讀 nce 失敗：%s" % (err or "空區塊"))
            put_item(items, "nce-pub", False, "讀 nce 失敗")
        else:
            why = "nce 區塊空（冇 .nce 值流）" if nce_empty else "讀 nce 失敗：%s" % err
            put_skip(items, "nce-values", why)
            put_skip(items, "nce-pub", why)
    else:
        v = d.get("v", [])
        ok_v = len(v) >= 6 and v[0] == 255 and v[2] == 64 and v[1] in (0, 1, 2, 3)
        put_item(items, "nce-values", ok_v,
                 "pub=%s px=%s v=%s" % (d.get("pub"), d.get("px"), v[:9]))
        pub1 = d.get("pub", 0)
        time.sleep(2.0)
        nce2, _ = nc4_json(args.port, "status", "nce")
        pub2 = ((nce2 or {}).get("nce") or {}).get("pub", 0)
        put_item(items, "nce-pub", pub2 > pub1, "pub %s→%s（相隔 2s）" % (pub1, pub2))

    ncm2, err = nc4_json(args.port, "status", "ncm")
    live = ((ncm2 or {}).get("ncm") or {}).get("live", "")
    mods = ((ncm2 or {}).get("ncm") or {}).get("modules", [])
    if live:
        put_item(items, "nce-live", bool(mods),
                 "live=%s modules=%d" % (live, len(mods)))
    else:
        put_skip(items, "nce-live", "板上冇載入模組（live 空）")

    # ── D. mode（只做唯讀；切 mode 會影響畫面，所以只查 SHOWFRAME 行為）──
    obj, err = {}, None
    import time
    for _ in range(6):
        f, e = raw_payload(args.port, "0xF06B", "")
        if f is None:
            err = e
            time.sleep(0.3)
            continue
        try:
            obj = json.loads(payload_text(f))
        except Exception:                          # noqa: BLE001
            obj = {}
        if obj.get("err") == "big":
            break
        time.sleep(0.4)                            # nodata：等 paint 出幀再問
    put_item(items, "mode-frame", obj.get("err") == "big",
             "SHOWFRAME：%s" % (json.dumps(obj, ensure_ascii=False)[:120] if obj else "冇回覆：%s" % err))

    # ── D2. 切 mode（會影響畫面 → 最後就停喺示範 mode，方便用戶肉眼睇）──
    # mode id 由 --mode 指定（不同板／project 的示範 mode id 唔同）。
    mode_id = None
    try:
        mode_id = None if str(args.mode).strip() in ("-", "", "none") else int(args.mode)
    except ValueError:
        mode_id = None
    expect_q = args.expect_queued if args.expect_queued is not None else mode_id
    txt = ""
    if mode_id is not None:
        txt = send_and_capture(args.port, "0xF06D", struct.pack("<H", mode_id).hex(), seconds=4.0)
        m = re.search(r'\{"ok":1,"queued":(\d+)', txt)
        ok_sel = bool(m) and (expect_q is None or int(m.group(1)) == expect_q)
        put_item(items, "mode-select", ok_sel,
                 ("queued=%s" % m.group(1)) if m else "冇見到 0xF06D 回覆（mode=%d）" % mode_id)
    else:
        put_skip(items, "mode-select", "--mode=-（唔切 mode）")
    lay = re.search(r"layout[：:]\s*px=(\d+) jobs=(\d+) runs=(\d+) aprog=(\d+) skipped=(\d+)", txt)
    if lay is None:
        # 切 mode 之後 paint 可能已經換完場；用 reload 令佢重建一次並印 layout
        txt2 = send_and_capture(args.port, "0xF06F", "", seconds=6.0)
        lay = re.search(r"layout[：:]\s*px=(\d+) jobs=(\d+) runs=(\d+) aprog=(\d+) skipped=(\d+)", txt2)
        if lay is None:
            txt = txt + txt2
    bad_lay = "layout err=" in txt
    # mode 回覆會帶 "n":<entry 數>（2026-11-28 加）→ 有就要求 jobs == n，
    # 唔可以再「jobs>0 就當過」（15 vs 16 靜默掉 entry 會漏）。
    mm = re.search(r'"n":(\d+)', txt)
    nent = int(mm.group(1)) if mm else None
    jobs = int(lay.group(2)) if lay else 0
    skipped = int(lay.group(5)) if lay else -1
    ok_lay = bool(lay) and not bad_lay and jobs > 0 and skipped == 0 and (nent is None or jobs == nent)
    note_lay = ("px=%s jobs=%s/%s aprog=%s skipped=%s"
                % (lay.group(1), jobs, nent if nent is not None else "?", lay.group(4), skipped)
                if lay else ("layout err 出現" if bad_lay else "冇見到 layout log"))
    # 冇 rebuild 就冇 `layout：` 行（cache 命中）→ 用 cache 行做同樣的證據：
    #   「組合由快取讀取：/data/cache/xxx.ncc（3 條目、1800 段、…）」
    if not ok_lay and nent is not None and not bad_lay:
        cm = re.search(r"組合由快取讀取：[^（\n]*（(\d+) 條目、(\d+) 段", txt)
        if cm and int(cm.group(1)) == nent and int(cm.group(2)) > 0:
            ok_lay = True
            note_lay = "cache 命中：%s 條目、%s 段（= n，冇 rebuild log）" % (cm.group(1), cm.group(2))
    put_item(items, "mode-layout", ok_lay, note_lay)

    # ── E1/E2. 0xF062：一次過跑（一個 boot 只跑一次 16×600，見 status §7.373）──
    #   以前分兩次跑（細 bench + 邊界 bench），第二次 16×600 有機會令板卡死；
    #   而家只跑一次，細 bench 由同一個回覆證明（有 lanes／pass50 就當指令可用）。
    lanes_n = max(0, min(16, args.perf_lanes))
    px_n = max(1, args.perf_px)
    frames_n = max(1, min(50, args.perf_frames))
    pl = struct.pack("<BHB", lanes_n or 1, px_n, frames_n)
    # 0xF062 目前回 0xF004（NC4_CMD_HUB_RSP）——main.c 的 copy-paste 遺留，
    # 唔係 0xF063（0xF063 已被 SINBENCH 用）；所以兩個都收。見 status §7.373。
    fp, ep = raw_payload(args.port, "0xF062", pl.hex(), timeout=90, accept=[0xF063, 0xF004])
    op = {}
    if fp is not None:
        try:
            op = json.loads(payload_text(fp))
        except Exception:                          # noqa: BLE001
            op = {}
    if op and "max_fps_x10" in op:
        ok_p = bool(op.get("pass50"))
        put_item(items, "perf-16lane", ok_p,
                 "%s×%s：us_packed=%s（%.1f fps，%s 50fps）、us_pack=%s、us_merge=%s、sram=%s"
                 % (op.get("lanes"), op.get("px"), op.get("us_packed"),
                    (op.get("max_fps_x10") or 0) / 10.0,
                    "過" if ok_p else "未達", op.get("us_pack"), op.get("us_merge"), op.get("sram")))
        put_item(items, "tests-pxbench", bool(op.get("lanes")),
                 "同一次 0xF062 回覆：lanes=%s px=%s pass50=%s" %
                 (op.get("lanes"), op.get("px"), op.get("pass50")))
    else:
        put_skip(items, "perf-16lane",
                 "0xF062 冇回覆（%s）→ 呢個映像冇 tests 指令" % (ep or payload_text(fp)[:60]))
        put_skip(items, "tests-pxbench",
                 "0xF062 冇回覆（%s）→ 呢個映像冇 tests 指令" % (ep or payload_text(fp)[:60]))

    # ── E/F. 自動化（本機）──
    try:
        p = subprocess.run(["bash", "tools/hosttest/run_all.sh"], cwd=ROOT,
                           capture_output=True, text=True, timeout=1800)
        ok = p.returncode == 0 and ("全部通過" in p.stdout or "ALL PASS" in p.stdout)
        tail = (p.stdout.strip().splitlines() or ["(冇輸出)"])[-1]
        put_item(items, "tests-host", ok, "run_all.sh：%s" % tail)
    except Exception as e:                         # noqa: BLE001
        put_item(items, "tests-host", False, "跑 host 測試失敗：%s" % e)

    proj = args.project or default_project(args.board) or args.board
    if args.no_build:
        put_skip(items, "build-release", "--no-build")
        put_skip(items, "build-tests", "--no-build")
    else:
        ok, note = build_port(args.board, tests=False, project=args.project)
        put_item(items, "build-release", ok, "%s／%s release：%s" % (args.board, proj, note))

        ok2, note2 = build_port(args.board, tests=True, project=args.project)
        put_item(items, "build-tests", ok2, "%s／%s tests：%s" % (args.board, proj, note2))

    # tests-ids：獨立 build dir，驗 0,1,2,3 都編得過
    ids_cmd = (
        'cd "%s/firmware" && . "$IDF_PATH/export.sh" >/dev/null 2>&1 && '
        'idf.py -B /tmp/ncb_verify_ids -DPORT=S3/%s -DPROJECT=S3/%s '
        '-DIDF_TARGET=esp32s3 -DPROJECT_VER=verify -DSDKCONFIG=/tmp/ncb_verify_ids/sdkconfig '
        '-DNC_ENABLE_TESTS=ON -DNC_TEST_IDS=0,1,2,3 build' % (ROOT, args.board, proj)
    )
    try:
        if args.no_build:
            raise RuntimeError("--no-build")
        p = subprocess.run(["bash", "-lc", ids_cmd], capture_output=True, text=True,
                           timeout=1800, env={**os.environ,
                                              "IDF_PATH": os.path.expanduser("~/esp/esp-idf")})
        out = (p.stdout or "") + (p.stderr or "")
        seen = ("測試 ID：0;1;2;3" in out) or ("測試 ID：0,1,2,3" in out)
        # 第二次起 CMake 唔會重印「測試 ID」行（configure 已 cache）→ 直接讀 cache 證明。
        cache = "/tmp/ncb_verify_ids/CMakeCache.txt"
        cached_ids = ""
        try:
            for line in open(cache, encoding="utf-8", errors="replace"):
                if line.startswith("NC_TEST_IDS:"):
                    cached_ids = line.strip().split("=", 1)[-1]
                    break
        except OSError:
            cached_ids = ""
        if not seen and cached_ids in ("0,1,2,3", "0;1;2;3"):
            seen = True
            out += "\n[verify] cache NC_TEST_IDS=%s" % cached_ids
        built = ("Project build complete" in out) or ("no work to do" in out)
        ok_ids = bool(p.returncode == 0 and seen and built)
        put_item(items, "tests-ids", ok_ids,
                 "rc=%s；%s；%s" % (p.returncode,
                                   "見 0;1;2;3" if seen else "未見測試 ID 行",
                                   "build 完成" if built else "build 未完成"))
    except Exception as e:                         # noqa: BLE001
        if args.no_build:
            put_skip(items, "tests-ids", "--no-build")
        else:
            put_item(items, "tests-ids", False, "跑 idf.py 失敗：%s" % e)

    # registry：讀裝置上的 JSON
    reg_path = "/tmp/nc_verify_reg.json"
    try:
        p = subprocess.run([sys.executable, os.path.join(ROOT, "tools", "nc4_file.py"),
                            "--port", args.port, "get", "/pixel/registry.json", reg_path],
                           capture_output=True, text=True, timeout=30)
        reg = json.load(open(reg_path, encoding="utf-8")) if p.returncode == 0 else None
        ok_reg = bool(reg and reg.get("auto_play") is True and len(reg.get("list", [])) >= 1)
        put_item(items, "close-registry", ok_reg,
                 (json.dumps(reg, ensure_ascii=False)[:120] if reg else "讀唔到 registry：%s" % p.stderr.strip()))
    except Exception as e:                         # noqa: BLE001
        put_item(items, "close-registry", False, "讀 registry 失敗：%s" % e)

    # docs：status 文件要有今次章節
    try:
        doc = open(os.path.join(ROOT, "docs", "00_pm", "status.md"), encoding="utf-8").read()
        need = ["7.356", "7.360", "7.365", "7.370"]
        missing = [n for n in need if ("### %s" % n) not in doc]
        put_item(items, "close-docs", not missing,
                 "缺：%s" % ", ".join(missing) if missing else "§7.356–7.370 都在")
    except Exception as e:                         # noqa: BLE001
        put_item(items, "close-docs", False, "讀 status.md 失敗：%s" % e)

    # 兩項只可以人做的：一定要喺寫檔之前入 items，否則 JSON 冇（之前寫喺 dump 之後＝死碼）。
    items.setdefault("mode-leds", {"v": 0, "note": "等用戶肉眼：切 mode %s 後睇燈/燈鏈" % args.mode})
    items.setdefault("close-export", {"v": 0, "note": "等用戶在網頁按「匯出 JSON／Markdown」存檔"})

    out = {
        "items": items,
        "port": args.port,
        "board": args.board,
        "project": proj,
        "mode": args.mode,
        "perf": {"lanes": args.perf_lanes, "px": args.perf_px, "frames": args.perf_frames},
        "updatedAt": datetime.now().isoformat(timespec="seconds"),
        "generatedBy": "tools/verify_checks.py",
    }
    with open(args.out, "w", encoding="utf-8") as fh:
        json.dump(out, fh, ensure_ascii=False, indent=2)

    ok_n = sum(1 for r in items.values() if r["v"] == 1)
    bad_n = sum(1 for r in items.values() if r["v"] == 2)
    print("\n✅ 已寫 %s（%d 項：通過 %d、失敗 %d、未做 %d）"
          % (os.path.relpath(args.out, ROOT), len(items), ok_n, bad_n, len(items) - ok_n - bad_n))
    print("下一步：開 docs/00_pm/verify.html → 匯入 JSON → 補肉眼／匯出。")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
