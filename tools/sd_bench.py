#!/usr/bin/env python3
"""SD 卡讀寫基準（0xF012–0xF019）—— 對 C 版固件，要 tests 映像（NC_TEST_IDS=0,1）。

背景：指令本身住 modules/lab/components/test_action（2026-11-30 由 main 搬入），
生產 drive/drv_sd 提供卡 handle／raw sector／sector 計數。這支工具只做
「送指令 → 收 JSON → 排成表」，協議實作沿用 tools/nc4_demux.py。

用法：
    tools/sd_bench.py --port /dev/cu.usbmodem* info          # 只看 0xF013 結果＋SD 狀態
    tools/sd_bench.py --port /dev/cu.usbmodem* run           # 全套（預設 2 reps）
    tools/sd_bench.py --port /dev/cu.usbmodem* run --reps 3
    tools/sd_bench.py --port /dev/cu.usbmodem* run --skip stage   # 跳過 0xF019（較慢）
    tools/sd_bench.py --port /dev/cu.usbmodem* format        # 0xF016（會清卡！）——不建議

判準（2026-11-29，舊專案 SD 計劃 doc/03_notes/06_raw_sd_plan.md §1.5）：
    raw read ≥ 5 MB/s（舊 MicroPython 驗收要求；C 版期望更高，見 status §7.16）。
這支工具預設 raw read 64 KB chunk < 5 MB/s 就回非 0（除非 --no-gate）。
"""
from __future__ import annotations

import argparse
import json
import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from nc4_demux import ADDR_BROADCAST, pack, Reader  # noqa: E402

CMD_SD_BENCH = 0xF012
CMD_SD_RESULT = 0xF013
CMD_SD_READ = 0xF014
CMD_SD_RAW_WB = 0xF015
CMD_SD_FORMAT = 0xF016
CMD_SD_RD_SWEEP = 0xF017
CMD_SD_WR_SWEEP = 0xF018
CMD_SD_STAGE = 0xF019
CMD_DEV_RSP = 0xF002


def _open(port: str, baud: int):
    import serial  # pyserial
    s = serial.Serial(port, baud, timeout=0.2)
    time.sleep(0.6)
    return s


def _request(s, rd: Reader, cmd: int, payload: bytes = b"",
             expect=CMD_DEV_RSP, timeout: float = 10.0):
    """送一條指令，回 (cmd, payload)；超時回 None。"""
    s.write(pack(cmd, payload))
    f = rd.wait_for({expect}, timeout)
    if f is None:
        return None
    return f  # (cmd, payload)


def _rsp_json(resp) -> dict:
    """0xF002 的 payload = str_u16len JSON。"""
    if resp is None:
        return {"err": "timeout"}
    _cmd, data = resp
    if len(data) < 2:
        return {"err": "short"}
    n = struct.unpack_from("<H", data)[0]
    text = data[2:2 + n].decode("utf-8", "replace")
    try:
        return json.loads(text)
    except json.JSONDecodeError:
        return {"err": "bad_json", "raw": text[:120]}


def _sd_bench(s, rd: Reader, fresh: bool, psram: bool, verbose: bool) -> dict:
    payload = bytes([1 if fresh else 0, 1 if psram else 0])
    r = _request(s, rd, CMD_SD_BENCH, payload)
    j = _rsp_json(r)
    if "started" not in j:
        return j
    # 完成才回結果：0xF013 的 state 1=running／2=done／3=error
    deadline = time.time() + 40.0
    last = {}
    while time.time() < deadline:
        r = _request(s, rd, CMD_SD_RESULT)
        last = _rsp_json(r)
        if last.get("state") in (2, 3, None):
            break
        time.sleep(0.2)
    if verbose:
        print(f"  0xF013 → {last}")
    return last


def _bench_once(s, rd: Reader, cmd: int, payload: bytes = b"", timeout: float = 20.0) -> dict:
    return _rsp_json(_request(s, rd, cmd, payload, timeout=timeout))


def _fmt(v) -> str:
    return "—" if v is None else f"{v:g}"


def cmd_info(args) -> int:
    with _open(args.port, args.baud) as s:
        rd = Reader(s)
        r = _rsp_json(_request(s, rd, CMD_SD_RESULT))
    print(json.dumps(r, indent=2, ensure_ascii=False))
    return 0


def cmd_format(args) -> int:
    if not args.yes:
        print("✘ 0xF016 會格式化 SD 卡（清空全部資料）；確定要跑就加 --yes", file=sys.stderr)
        return 2
    with _open(args.port, args.baud) as s:
        rd = Reader(s)
        r = _rsp_json(_request(s, rd, CMD_SD_FORMAT, timeout=60.0))
    print(json.dumps(r, indent=2, ensure_ascii=False))
    return 0


def cmd_run(args) -> int:
    reps = max(1, args.reps)
    results: dict[str, list] = {}

    with _open(args.port, args.baud) as s:
        rd = Reader(s)

        # 0xF012：FAT 建檔＋覆寫＋讀（每 rep 一次；第一個 rep 用 fresh=1）
        print(f"=== 0xF012 SD_BENCH（FAT 2 MB，{reps} reps）===")
        for i in range(reps):
            j = _sd_bench(s, rd, fresh=(i == 0 and args.fresh), psram=False, verbose=args.verbose)
            print(f"  rep{i + 1}: state={j.get('state')} wr={_fmt(j.get('wr_kbs'))} KB/s "
                  f"rd={_fmt(j.get('rd_kbs'))} KB/s create={_fmt(j.get('create_kbs'))} KB/s "
                  f"bus={j.get('bus')} freq={j.get('freq_khz')} kHz clus={j.get('clus_b')} B "
                  f"calls={j.get('calls')} sectors={j.get('sectors')} "
                  f"rd_calls={j.get('rd_calls')} rd_sectors={j.get('rd_sectors')} "
                  f"raw_rd={j.get('raw_rd')} raw_wr={j.get('raw_wr')} f_open_fr={j.get('f_open_fr')}")
            results.setdefault("fat", []).append(j)

        # 0xF014：raw 讀（4K/16K/64K chunk）
        print("=== 0xF014 SD_READ_BENCH（raw 8 MB，安全：只讀）===")
        j = _bench_once(s, rd, CMD_SD_READ)
        print(f"  bus={j.get('bus')} freq={j.get('freq_khz')} kHz")
        for e in j.get("r", []):
            print(f"  chunk {e.get('chunk'):>6} B → {_fmt(e.get('kbs'))} KB/s")
        results["raw_read"] = [j]

        if not args.skip_raw:
            # 0xF015：raw 寫／讀（MBR 與第一個分割區之間的空隙；唔踩 FAT）
            print("=== 0xF015 SD_RAW_WB（MBR 空隙 raw 寫＋讀）===")
            j = _bench_once(s, rd, CMD_SD_RAW_WB)
            print(f"  part_lba={j.get('part_lba')} sectors={j.get('sectors')} "
                  f"raw_wr={_fmt(j.get('raw_wr_kbs'))} KB/s raw_rd={_fmt(j.get('raw_rd_kbs'))} KB/s")
            results["raw_wb"] = [j]

        # 0xF017／0xF018：FAT chunk sweep（用 0xF012 留下的 bench.bin）
        print("=== 0xF017 SD_RD_SWEEP（FAT，4K/16K/64K）===")
        j = _bench_once(s, rd, CMD_SD_RD_SWEEP)
        for e in j.get("r", []):
            print(f"  chunk {e.get('chunk'):>6} B → {_fmt(e.get('kbs'))} KB/s")
        results["fat_rd_sweep"] = [j]
        if j.get("err"):
            print(f"  ({j})")

        print("=== 0xF018 SD_WR_SWEEP（FAT，4K/16K/64K）===")
        j = _bench_once(s, rd, CMD_SD_WR_SWEEP)
        for e in j.get("w", []):
            print(f"  chunk {e.get('chunk'):>6} B → {_fmt(e.get('kbs'))} KB/s")
        results["fat_wr_sweep"] = [j]
        if j.get("err"):
            print(f"  ({j})")

        if not args.skip_stage:
            print("=== 0xF019 SD_STAGE（128 KB PSRAM 源 → 內部 staging → FAT）===")
            for kb in (4, 16, 32, 64):
                j = _bench_once(s, rd, CMD_SD_STAGE, struct.pack("<H", kb))
                print(f"  stage {kb:>2} KB → wr={_fmt(j.get('wr_kbs'))} KB/s "
                      f"copy={_fmt(j.get('copy_ms'))} ms total={_fmt(j.get('total_ms'))} ms")
                results.setdefault("stage", []).append(j)

    # ── 判準 ──
    print("\n=== 判準 ===")
    ok = True
    fat = [x for x in results.get("fat", []) if x.get("state") == 2]
    if not fat:
        print("✘ 0xF012 冇成功結果（state != 2）")
        ok = False
    else:
        j = fat[-1]
        for k, label in (("bus", "4-bit"), ("freq_khz", "40 MHz")):
            if k == "bus" and j.get(k) != 4:
                print(f"✘ bus={j.get(k)}（期望 4-bit）")
                ok = False
            if k == "freq_khz" and (j.get(k) or 0) < 40000:
                print(f"✘ freq={j.get(k)} kHz（期望 ≥ 40000）")
                ok = False
        if not (j.get("calls") and j.get("sectors")):
            print("✘ sector 計數冇數（wrapper 冇生效？）")
            ok = False
        if j.get("raw_rd") != 0 or j.get("raw_wr") != 0:
            print(f"✘ raw sector 測試失敗 raw_rd={j.get('raw_rd')} raw_wr={j.get('raw_wr')}")
            ok = False
        if j.get("f_open_fr") != 0:
            print(f"✘ 直接 f_open 失敗 FRESULT={j.get('f_open_fr')}")
            ok = False

    raw = results.get("raw_read", [{}])[0].get("r", [])
    best = max((e.get("kbs") or 0 for e in raw), default=0)
    if not args.no_gate:
        if best >= args.min_raw_mbps * 1000:
            print(f"✔ raw read 最佳 {best / 1000:.1f} MB/s ≥ {args.min_raw_mbps:g} MB/s"
                  "（舊專案 SD 計劃驗收門檻）")
        else:
            print(f"✘ raw read 最佳 {best / 1000:.1f} MB/s < {args.min_raw_mbps:g} MB/s"
                  "（舊專案 SD 計劃驗收門檻）")
            ok = False

    print(json.dumps({k: v for k, v in results.items()}, ensure_ascii=False, indent=2)
          if args.verbose else "")
    print("\n" + ("✔ SD benchmark PASS" if ok else "✘ SD benchmark FAIL"))
    return 0 if ok else 1


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", required=True)
    ap.add_argument("--baud", type=int, default=115200)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("info", help="看 0xF013 最新結果")
    p.set_defaults(fn=cmd_info)

    p = sub.add_parser("run", help="跑全套 SD benchmark")
    p.add_argument("--reps", type=int, default=2)
    p.add_argument("--fresh", action="store_true", help="第一個 rep 強制重新建檔（fresh=1）")
    p.add_argument("--skip-raw", action="store_true", help="跳過 0xF015 raw 寫（會寫 MBR 空隙）")
    p.add_argument("--skip-stage", action="store_true", help="跳過 0xF019 stage")
    p.add_argument("--min-raw-mbps", type=float, default=5.0,
                   help="raw read 門檻 MB/s（預設 5，舊專案驗收）")
    p.add_argument("--no-gate", action="store_true", help="唔用門檻判 pass／fail")
    p.add_argument("--verbose", action="store_true")
    p.set_defaults(fn=cmd_run)

    p = sub.add_parser("format", help="0xF016 格式化 SD（會清卡；要 --yes）")
    p.add_argument("--yes", action="store_true")
    p.set_defaults(fn=cmd_format)

    args = ap.parse_args()
    return args.fn(args)


if __name__ == "__main__":
    raise SystemExit(main())
