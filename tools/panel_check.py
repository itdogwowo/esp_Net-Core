#!/usr/bin/env python3
"""面板 descriptor（`ports/_panels/*.json`）驗證器。

為什麼要有呢支工具：
    面板型號差異全部用文件表達（初始化指令／顯示指令／模式設定）。文件錯 = 開機黑屏，
    所以喺 build 之前就要擋：schema、數值範圍、命令可解析、參數長度、型號 id 唯一、
    以及「腳位唔准出現喺 descriptor」（腳位永遠在 wiring.json）。

用法：
    python3 tools/panel_check.py                 # 全部（預設 ports/_panels/）
    python3 tools/panel_check.py --json          # 機器可讀
    python3 tools/panel_check.py --dir <path>

退出碼：0 = PASS（warning 唔算失敗）；1 = 有 error；2 = 工具／路徑問題。
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_DIR = ROOT / "ports" / "_panels"

KINDS = {"spi", "i80", "rgb", "dsi"}
COLOR_FORMATS = {"RGB565_BE", "RGB565_LE", "RGB888", "BGR565_BE"}
REGS_REQUIRED = ("slpout", "madctl", "colmod", "caset", "raset", "ramwr",
                 "inv_on", "inv_off", "dispon")
PARAM_MAX = 16
INIT_MAX = 40
VARIANT_MAX = 24
HEX_RE = re.compile(r"^0[xX][0-9A-Fa-f]+$")


class Issues:
    def __init__(self):
        self.errors: list[str] = []
        self.warnings: list[str] = []

    def err(self, where: str, msg: str):
        self.errors.append(f"{where}: {msg}")

    def warn(self, where: str, msg: str):
        self.warnings.append(f"{where}: {msg}")


def num(v, where: str, r: Issues, lo: int = 0, hi: int = 0xFFFF):
    """JSON 數值：接受 int 或 "0x.." 字串。"""
    if isinstance(v, bool):
        r.err(where, f"{v!r} 唔係數字")
        return None
    if isinstance(v, int):
        n = v
    elif isinstance(v, str) and HEX_RE.match(v):
        n = int(v, 16)
    else:
        r.err(where, f"{v!r} 要係 int 或 '0x..' 字串")
        return None
    if not (lo <= n <= hi):
        r.err(where, f"{n} 超出範圍 {lo}..{hi}")
        return None
    return n


def is_int(v) -> bool:
    return isinstance(v, int) and not isinstance(v, bool)


def check_cmd_list(seq, where: str, r: Issues, regs: dict) -> None:
    if not isinstance(seq, list):
        r.err(where, "要係 array")
        return
    if len(seq) > VARIANT_MAX:
        r.err(where, f"命令數 {len(seq)} > {VARIANT_MAX}")
    for i, it in enumerate(seq):
        w = f"{where}[{i}]"
        if not isinstance(it, dict):
            r.err(w, "要係物件")
            continue
        cmd = it.get("cmd")
        if cmd is None:
            r.err(w, "缺 cmd")
        elif isinstance(cmd, str):
            if HEX_RE.match(cmd):
                num(cmd, w + ".cmd", r, 0, 0xFF)
            elif cmd not in regs:
                r.err(w, f"cmd={cmd!r} 唔在 regs（或寫 '0x..'）")
        else:
            num(cmd, w + ".cmd", r, 0, 0xFF)
        data = it.get("data", [])
        if not isinstance(data, list):
            r.err(w, "data 要係 array")
        else:
            if len(data) > PARAM_MAX:
                r.err(w, f"data 長度 {len(data)} > {PARAM_MAX}")
            for j, b in enumerate(data):
                num(b, f"{w}.data[{j}]", r, 0, 0xFF)
        if "delay_ms" in it:
            num(it["delay_ms"], w + ".delay_ms", r, 0, 5000)


def check_file(path: Path, r: Issues) -> dict | None:
    where = str(path.relative_to(ROOT)) if path.is_relative_to(ROOT) else str(path)
    try:
        d = json.loads(path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as e:
        r.err(where, f"不是合法 JSON：{e}")
        return None
    if not isinstance(d, dict):
        r.err(where, "頂層要係物件")
        return None

    pid = d.get("id")
    if not isinstance(pid, str) or not re.fullmatch(r"[A-Za-z0-9_\-]+", pid or ""):
        r.err(where, "id 要係英數／底線／減號")
        pid = None
    elif path.stem.lower() != pid.lower():
        r.err(where, f"檔名 {path.stem!r} 要同 id {pid!r} 一致")

    # 腳位一定唔可以出現喺 descriptor
    def scan_pins(o, p=""):
        if isinstance(o, dict):
            for k, v in o.items():
                if k in ("pins", "GPIO", "gpio"):
                    r.err(where, f"{p}.{k}：腳位唔准喺 descriptor（要放 wiring.json）")
                scan_pins(v, f"{p}.{k}")
        elif isinstance(o, list):
            for i, v in enumerate(o):
                scan_pins(v, f"{p}[{i}]")
    scan_pins(d)

    transport = d.get("transport")
    if not isinstance(transport, dict):
        r.err(where, "缺 transport")
        transport = {}
    kind = transport.get("kind")
    if kind not in KINDS:
        r.err(where, f"transport.kind={kind!r} 唔支援（{sorted(KINDS)}）")
    lanes = transport.get("lanes")
    if not is_int(lanes) or lanes not in (1, 2, 4, 8, 16):
        r.err(where, f"transport.lanes={lanes!r}（1/2/4/8/16）")
    if "dc" in transport and not isinstance(transport["dc"], bool):
        r.err(where, "transport.dc 要係 bool")
    if kind == "i80":
        if lanes not in (8, 16):
            r.err(where, f"I80 lane 要 8 或 16（現在 {lanes!r}）")
        if transport.get("dc") is False:
            r.err(where, "I80 一定有 DC 相位（transport.dc 唔可以 false）")
        if isinstance(transport.get("qspi"), dict):
            r.warn(where, "I80 descriptor 唔需要 transport.qspi（會忽略）")
    qspi = transport.get("qspi")
    if isinstance(qspi, dict):
        for k in ("cmd_opcode", "write_opcode"):
            if k in qspi:
                num(qspi[k], f"{where}.transport.qspi.{k}", r, 0, 0xFF)
    elif lanes and lanes > 1 and kind == "spi" and not transport.get("dc"):
        r.warn(where, "lanes>1 且 dc=false（QSPI）但冇 transport.qspi opcode，用預設 0x02/0x32")

    panel = d.get("panel")
    if not isinstance(panel, dict):
        r.err(where, "缺 panel")
        panel = {}
    w = num(panel.get("width"), where + ".panel.width", r, 1, 4096)
    h = num(panel.get("height"), where + ".panel.height", r, 1, 4096)
    for k in ("x_offset", "y_offset"):
        if k in panel:
            num(panel[k], f"{where}.panel.{k}", r, 0, 1024)
    rot = panel.get("rotation", 0)
    if rot not in (0, 90, 180, 270):
        r.err(where, f"panel.rotation={rot!r}（0/90/180/270）")
    co = panel.get("color_order", "RGB")
    if co not in ("RGB", "BGR"):
        r.err(where, f"panel.color_order={co!r}（RGB/BGR）")
    cf = panel.get("color_format", "RGB565_BE")
    if cf not in COLOR_FORMATS:
        r.err(where, f"panel.color_format={cf!r}（{sorted(COLOR_FORMATS)}）")
    if "invert" in panel and not isinstance(panel["invert"], bool):
        r.err(where, "panel.invert 要係 bool")
    iv = panel.get("init_variant", 0)
    if not is_int(iv) or iv not in (0, 1, 2, 3):
        r.err(where, f"panel.init_variant={iv!r}（0..3）")
    if "backlight_active" in panel and panel["backlight_active"] not in (0, 1):
        r.err(where, "panel.backlight_active 要係 0/1")

    madctl = d.get("madctl")
    if not isinstance(madctl, dict):
        r.err(where, "缺 madctl")
        madctl = {}
    rots = madctl.get("rot")
    if not isinstance(rots, list) or len(rots) != 4:
        r.err(where, "madctl.rot 要係 4 個值")
    else:
        for i, v in enumerate(rots):
            num(v, f"{where}.madctl.rot[{i}]", r, 0, 0xFF)
    num(madctl.get("bgr_bit"), where + ".madctl.bgr_bit", r, 0, 0xFF)

    colmod = d.get("colmod")
    if not isinstance(colmod, dict):
        r.err(where, "缺 colmod")
        colmod = {}
    for k in ("RGB565", "RGB888"):
        num(colmod.get(k), f"{where}.colmod.{k}", r, 0, 0xFF)

    regs: dict[str, int] = {}
    regs_obj = d.get("regs")
    if not isinstance(regs_obj, dict):
        r.err(where, "缺 regs")
        regs_obj = {}
    for k, v in regs_obj.items():
        n = num(v, f"{where}.regs.{k}", r, 0, 0xFF)
        if n is not None:
            regs[k] = n
    for k in REGS_REQUIRED:
        if k not in regs:
            r.err(where, f"regs 缺必要項 {k!r}")

    init = d.get("init")
    if not isinstance(init, list) or not init:
        r.err(where, "init 要係非空 array")
    else:
        if len(init) > INIT_MAX:
            r.err(where, f"init 命令數 {len(init)} > {INIT_MAX}")
        for i, it in enumerate(init):
            w2 = f"{where}.init[{i}]"
            if not isinstance(it, dict):
                r.err(w2, "要係物件")
                continue
            op = it.get("op", "cmd")
            if op not in ("cmd", "variant", "inv", "delay"):
                r.err(w2, f"op={op!r}（cmd/variant/inv/delay）")
                continue
            if op == "cmd":
                check_cmd_list([it], w2, r, regs)
                mode = it.get("mode")
                if mode is not None and mode not in ("madctl", "colmod"):
                    r.err(w2, f"mode={mode!r}（madctl/colmod）")
            elif op == "variant":
                pass
            elif op == "inv":
                pass
            elif op == "delay":
                num(it.get("delay_ms", 0), w2 + ".delay_ms", r, 0, 5000)

    variants = d.get("variants", {})
    if not isinstance(variants, dict):
        r.err(where, "variants 要係物件")
        variants = {}
    for k, seq in variants.items():
        if k not in ("1", "2", "3"):
            r.err(where, f"variants 未知 key {k!r}（1/2/3）")
            continue
        check_cmd_list(seq, f"{where}.variants[{k}]", r, regs)

    disp = d.get("display", {})
    if not isinstance(disp, dict):
        r.err(where, "display 要係物件")
    elif "xy_bytes" in disp and disp["xy_bytes"] not in (1, 2):
        r.err(where, "display.xy_bytes 要係 1 或 2")

    return {"id": pid, "width": w, "height": h}


def run(dirpath: Path, as_json: bool) -> int:
    r = Issues()
    if not dirpath.is_dir():
        print(f"ERROR 目錄不存在：{dirpath}", file=sys.stderr)
        return 2
    files = sorted(dirpath.glob("*.json"))
    if not files:
        print(f"ERROR {dirpath} 冇 *.json", file=sys.stderr)
        return 2
    seen: dict[str, str] = {}
    panels = []
    for p in files:
        info = check_file(p, r)
        if info is None:
            continue
        panels.append(info)
        pid = info["id"]
        if pid:
            key = pid.lower()
            if key in seen:
                r.err(str(p), f"id 重複：{pid}（另一份 {seen[key]}）")
            else:
                seen[key] = str(p)

    if as_json:
        print(json.dumps({
            "outcome": "pass" if not r.errors else "fail",
            "panels": panels,
            "errors": r.errors,
            "warnings": r.warnings,
        }, ensure_ascii=False, indent=2))
    else:
        for e in r.errors:
            print(f"ERROR {e}")
        for w in r.warnings:
            print(f"WARN  {w}")
        print(f"{'PASS' if not r.errors else 'FAIL'} — {len(panels)} panel(s)、"
              f"{len(r.errors)} error(s)、{len(r.warnings)} warning(s)")
    return 0 if not r.errors else 1


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dir", default=str(DEFAULT_DIR))
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--check", action="store_true", help="同預設行為（run_all gate 用）")
    args = ap.parse_args(argv)
    return run(Path(args.dir), args.json)


if __name__ == "__main__":
    raise SystemExit(main())
