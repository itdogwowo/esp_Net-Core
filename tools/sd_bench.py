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
CMD_SD_FORMAT    = 0xF016
CMD_SD_CREATE_SWEEP = 0xF043
CMD_SD_ID         = 0xF05E
CMD_CPU_LOAD      = 0xF05F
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


def _sd_bench(s, rd: Reader, fresh: bool, psram: bool, verbose: bool,
              core: int = 0) -> dict:
    payload = bytes([1 if fresh else 0, 1 if psram else 0, 1 if core else 0])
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
    payload = b""
    op = 3 if getattr(args, "aligned", False) else 1
    if args.cluster_kb or getattr(args, "aligned", False):
        payload = bytes([op]) + struct.pack("<HH", args.cluster_kb,
                                            getattr(args, "align_sectors", 0) or 0)
    with _open(args.port, args.baud) as s:
        rd = Reader(s)
        r = _rsp_json(_request(s, rd, CMD_SD_FORMAT, payload, timeout=30.0))
    print(json.dumps(r, indent=2, ensure_ascii=False))
    if "started" not in r:
        return 1
    # 固件喺獨立 task 做 f_mkfs（會 CTRL_TRIM/erase 成張卡），做完自動 reboot。
    want = (args.cluster_kb * 1024) if args.cluster_kb else None
    print(f"→ 格式化進行中（可能要幾十秒）…等板子重開機（最多 {args.timeout:g}s）")
    deadline = time.time() + args.timeout
    while time.time() < deadline:
        time.sleep(3.0)
        try:
            with _open(args.port, args.baud) as s:
                rd = Reader(s)
                fs = _rsp_json(_request(s, rd, CMD_SD_FORMAT, bytes([2]), timeout=5.0))
        except Exception:
            continue        # 重開機中，port 暫時唔見
        clus = fs.get("clus_b")
        if clus:
            print(json.dumps(fs, indent=2, ensure_ascii=False))
            if want and clus != want:
                print(f"✘ 格式化後 cluster={clus} B，期望 {want} B")
                return 1
            print(f"✔ 格式化完成（cluster {clus} B）；等 5 秒讓卡完成背景 erase…")
            time.sleep(5.0)
            return 0
    print("✘ 等唔到板子重開機／FS 回報", file=sys.stderr)
    return 1


def cmd_bench(args) -> int:
    """單次 0xF012（唔跑 sweeps／stage），用嚟做「乾淨卡第一發」量測。"""
    with _open(args.port, args.baud) as s:
        rd = Reader(s)
        r = _sd_bench(s, rd, fresh=args.fresh, psram=args.psram,
                      verbose=args.verbose, core=args.core)
    print(json.dumps(r, indent=2, ensure_ascii=False))
    return 0 if r.get("state") == 2 else 1


def cmd_load(args) -> int:
    """0xF05F：喺指定 core 開背景 CPU spinner（搶資源測試；到期自動收）。"""
    payload = bytes([1 if args.core else 0, max(1, min(60, args.secs)),
                     max(1, min(100, args.duty))])
    with _open(args.port, args.baud) as s:
        rd = Reader(s)
        r = _rsp_json(_request(s, rd, CMD_CPU_LOAD, payload, timeout=10.0))
    print(json.dumps(r, indent=2, ensure_ascii=False))
    return 0 if r.get("started") else 1


def cmd_sweep(args) -> int:
    """單獨跑 0xF017（讀）或 0xF018（寫）chunk sweep。"""
    with _open(args.port, args.baud) as s:
        rd = Reader(s)
        r = _rsp_json(_request(s, rd, CMD_SD_WR_SWEEP if args.write else CMD_SD_RD_SWEEP,
                               timeout=60.0))
    print(json.dumps(r, indent=2, ensure_ascii=False))
    return 0 if ("w" in r or "r" in r) else 1


def cmd_raw(args) -> int:
    """0xF015 指定範圍 raw 寫＋讀（只可以喺已知冇資料的區用；格式化後全卡空）。"""
    chunk_sec = max(1, min(128, (args.chunk_kb * 1024) // 512))
    payload = struct.pack("<IIH", args.lba, args.sectors, chunk_sec)
    with _open(args.port, args.baud) as s:
        rd = Reader(s)
        r = _rsp_json(_request(s, rd, CMD_SD_RAW_WB, payload, timeout=60.0))
    print(json.dumps(r, indent=2, ensure_ascii=False))
    return 0 if "raw_wr_kbs" in r else 1


def cmd_prepare(args) -> int:
    """SD bench 標準準備：對齊 partition 8192 + 64 KB cluster + 4 KB data 對齊（會清卡）。"""
    if not args.yes:
        print("✘ prepare 會格式化 SD 卡（清空全部資料）；確定要跑就加 --yes", file=sys.stderr)
        return 2
    payload = bytes([3]) + struct.pack("<HH", 64, 8)
    with _open(args.port, args.baud) as s:
        rd = Reader(s)
        r = _rsp_json(_request(s, rd, CMD_SD_FORMAT, payload, timeout=30.0))
    print(json.dumps(r, indent=2, ensure_ascii=False))
    if "started" not in r:
        return 1
    print("→ 格式化進行中…等板子重開機")
    deadline = time.time() + args.timeout
    while time.time() < deadline:
        time.sleep(3.0)
        try:
            with _open(args.port, args.baud) as s:
                rd = Reader(s)
                fs = _rsp_json(_request(s, rd, CMD_SD_FORMAT, bytes([2]), timeout=5.0))
        except Exception:
            continue
        if fs.get("clus_b"):
            print(f"✔ 準備完成：cluster={fs['clus_b']} B db_lba={fs.get('db_lba')} "
                  f"align4k={fs.get('db_align4k')} free={fs.get('free_mb')} MB")
            # 30 GB 卡嘅 CTRL_TRIM/erase 係背景做：即刻落第一發 write 有機會被卡
            # 內部 erase 拖到 timeout（2026-11-29 實測一次）。等幾秒先量。
            print("→ 等 5 秒讓卡完成背景 erase…")
            time.sleep(5.0)
            return 0
    return 1


def cmd_create(args) -> int:
    """0xF043：量建立檔案吞吐（指定 chunk；或全部 sweep）。"""
    payload = b""
    if args.chunk_kb:
        payload = struct.pack("<H", args.chunk_kb)
    with _open(args.port, args.baud) as s:
        rd = Reader(s)
        r = _rsp_json(_request(s, rd, CMD_SD_CREATE_SWEEP, payload, timeout=120.0))
    if "c" in r:
        for e in r["c"]:
            kb = (e.get("chunk") or 0) / 1024
            print(f"  create chunk {kb:5.0f} KB → {e.get('kbs')} KB/s"
                  + (f"  err={e['err']}" if e.get("err") else ""))
    else:
        print(json.dumps(r, indent=2, ensure_ascii=False))
    return 0 if "c" in r else 1


def cmd_id(args) -> int:
    """0xF05E：SD 卡身份／能力（CID/CSD/SSR；診斷卡體質）。"""
    with _open(args.port, args.baud) as s:
        rd = Reader(s)
        r = _rsp_json(_request(s, rd, CMD_SD_ID, timeout=15.0))
    print(json.dumps(r, indent=2, ensure_ascii=False))
    return 0 if "mfg" in r else 1


def cmd_fs(args) -> int:
    """只回報 SD 卡 FAT 資訊（容量／free／cluster），**唔格式化**。"""
    with _open(args.port, args.baud) as s:
        rd = Reader(s)
        r = _rsp_json(_request(s, rd, CMD_SD_FORMAT, bytes([2]), timeout=30.0))
    print(json.dumps(r, indent=2, ensure_ascii=False))
    return 0


def cmd_run(args) -> int:
    reps = max(1, args.reps)
    results: dict[str, list] = {}

    with _open(args.port, args.baud) as s:
        rd = Reader(s)

        # 先讀 FS 佈局：raw 寫要揀「已 erase（TRIM）過的 partition 內」區域，
        # 唔可以再用 MBR 空隙（格式化後 MBR gap 只有 8,191 sectors 而且 un-trimmed，
        # 數字係卡要即場 erase 的速度，唔代表卡嘅順序寫入能力）。
        fs = _rsp_json(_request(s, rd, CMD_SD_FORMAT, bytes([2]), timeout=30.0))
        db_lba = int(fs.get("db_lba") or 0)
        clus_b = int(fs.get("clus_b") or 0)
        print(f"FS：mb={fs.get('mb')} free_mb={fs.get('free_mb')} clus={clus_b} B "
              f"db_lba={db_lba} aligned4k={fs.get('db_align4k')}")
        if clus_b != 65536 or not fs.get("db_align4k"):
            print("⚠ 同 2026-11-07 基準唔可比（基準＝FAT32 64 KB cluster）；"
                  "建議先跑 tools/sd_bench.py prepare --yes")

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
            # 0xF015：raw 寫／讀。有 FS 佈局 → 寫 partition 內「已 erase」區域
            # （free space，唔會踩到 FAT／目錄；載入後啲 cluster 仍係 free）。
            if db_lba > 0:
                start = db_lba + 2048          # data area 起點 + 1 MB
                nsec = 8064                    # 63 × 128 sectors = 4 MB
                payload = struct.pack("<II", start, nsec)
                print(f"=== 0xF015 SD_RAW_WB（partition 內已 erase 區 LBA {start}，"
                      f"{nsec} sectors）===")
                j = _bench_once(s, rd, CMD_SD_RAW_WB, payload)
            else:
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

    p = sub.add_parser("bench", help="單次 0xF012（乾淨卡第一發量測）")
    p.add_argument("--fresh", action="store_true", help="先刪檔再建立（fresh=1）")
    p.add_argument("--psram", action="store_true", help="緩衝放 PSRAM（對照）")
    p.add_argument("--verbose", action="store_true")
    p.add_argument("--core", type=int, choices=(0, 1), default=0,
                   help="bench task pin 去邊個 core（預設 0，同 production 一致）")
    p.set_defaults(fn=cmd_bench)

    p = sub.add_parser("load", help="0xF05F 背景 CPU spinner（搶資源對照）")
    p.add_argument("--core", type=int, choices=(0, 1), default=1)
    p.add_argument("--secs", type=int, default=6)
    p.add_argument("--duty", type=int, default=80, help="1-100%% 忙碌比例")
    p.set_defaults(fn=cmd_load)

    p = sub.add_parser("sweep", help="單獨跑 0xF017 讀／0xF018 寫 chunk sweep")
    p.add_argument("--write", action="store_true", help="跑 0xF018（寫）；預設 0xF017（讀）")
    p.set_defaults(fn=cmd_sweep)

    p = sub.add_parser("raw", help="0xF015 raw 寫＋讀指定範圍（格式化後用；會寫卡）")
    p.add_argument("--lba", type=int, required=True, help="起始 LBA")
    p.add_argument("--sectors", type=int, required=True, help="寫幾個 sector（≥chunk+1）")
    p.add_argument("--chunk-kb", type=int, default=64, help="每次 sdmmc_write_sectors 大小 KB（≤64）")
    p.set_defaults(fn=cmd_raw)

    p = sub.add_parser("prepare", help="SD bench 標準準備（對齊＋64KB cluster；會清卡，要 --yes）")
    p.add_argument("--yes", action="store_true")
    p.add_argument("--timeout", type=float, default=300.0)
    p.set_defaults(fn=cmd_prepare)

    p = sub.add_parser("create", help="0xF043 建檔吞吐（--chunk-kb 指定；唔指定 = 4/8/16/32/64K sweep）")
    p.add_argument("--chunk-kb", type=int, default=0, help="只量這個 chunk（KB）")
    p.set_defaults(fn=cmd_create)

    p = sub.add_parser("id", help="0xF05E SD 卡身份／能力（CID/CSD/SSR；安全）")
    p.set_defaults(fn=cmd_id)

    p = sub.add_parser("fs", help="看 SD 卡 FAT 資訊（容量／free／cluster；安全）")
    p.set_defaults(fn=cmd_fs)

    p = sub.add_parser("format", help="0xF016 格式化 SD（會清卡；要 --yes）")
    p.add_argument("--yes", action="store_true")
    p.add_argument("--cluster-kb", type=int, default=0,
                   help="指定 cluster 大小 KB（例如 64 對照 2026-11-07 基準；0 = f_mkfs 自動）")
    p.add_argument("--aligned", action="store_true",
                   help="對齊格式化：partition 起 LBA 8192（Windows/SD Formatter 風格）")
    p.add_argument("--align-sectors", type=int, default=0,
                   help="data area 對齊（sector；0=固件預設 8=4KB；128=64KB）")
    p.add_argument("--timeout", type=float, default=600.0,
                   help="等格式化＋重開機的秒數上限（預設 600）")
    p.set_defaults(fn=cmd_format)

    args = ap.parse_args()
    return args.fn(args)


if __name__ == "__main__":
    raise SystemExit(main())
