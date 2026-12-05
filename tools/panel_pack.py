#!/usr/bin/env python3
"""面板 descriptor 打包器：`ports/_panels/*.json` → `nc_panels_gen.c/.h`。

為什麼要打包：
    renderer 要「按 id 找 descriptor」，但加型號時唔想改 C。build 時把全部 descriptor
    掃一次、編成 C 字串表，runtime 用 id 查表；FAT `/data/panels/<id>.json` 有就用 FAT
    （壞檔 fallback 內嵌＋大聲 log）。

用法（CMake 會自動叫）：
    python3 tools/panel_pack.py --dir ports/_panels --out <build>/panel_gen
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_DIR = ROOT / "ports" / "_panels"


def c_ident(s: str) -> str:
    return re.sub(r"[^0-9A-Za-z_]", "_", s)


def c_string(s: str) -> str:
    # JSON 文本原樣放入 C 字串；只 escape 必需字元。
    out = ['"']
    for ch in s:
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("")
        elif ch == "\t":
            out.append("\\t")
        elif ord(ch) < 0x20:
            out.append(f"\\x{ord(ch):02x}")
        else:
            out.append(ch)
    out.append('"')
    return "".join(out)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dir", default=str(DEFAULT_DIR))
    ap.add_argument("--out", required=True)
    ap.add_argument("--check", action="store_true", help="只驗證，不寫檔")
    args = ap.parse_args(argv)

    d = Path(args.dir)
    if not d.is_dir():
        print(f"panel_pack: 目錄不存在 {d}", file=sys.stderr)
        return 2
    files = sorted(d.glob("*.json"))
    if not files:
        print(f"panel_pack: {d} 冇 *.json", file=sys.stderr)
        return 2

    panels = []
    seen = set()
    for p in files:
        try:
            doc = json.loads(p.read_text(encoding="utf-8"))
        except json.JSONDecodeError as e:
            print(f"panel_pack: {p.name} 不是合法 JSON：{e}", file=sys.stderr)
            return 1
        pid = doc.get("id")
        if not isinstance(pid, str) or not pid:
            print(f"panel_pack: {p.name} 缺 id", file=sys.stderr)
            return 1
        if pid.lower() in seen:
            print(f"panel_pack: id 重複 {pid}", file=sys.stderr)
            return 1
        seen.add(pid.lower())
        # 用 minified JSON（保留全部欄位；後續 parse 由 C 做）
        text = json.dumps(doc, ensure_ascii=False, separators=(",", ":"))
        panels.append((pid, text))

    if args.check:
        print(f"panel_pack: {len(panels)} panel(s) OK（--check 唔寫檔）")
        return 0

    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    h = out / "nc_panels_gen.h"
    c = out / "nc_panels_gen.c"

    h.write_text(
        "// 生成物（tools/panel_pack.py）：唔好手改。\n"
        "#pragma once\n#include <stddef.h>\n\n"
        "typedef struct {\n    const char *id;\n    const char *json;\n    unsigned len;\n"
        "} nc_panel_src_t;\n\n"
        "// 回內嵌 descriptor 表；n 非 NULL 時回數量。\n"
        "const nc_panel_src_t *nc_panels_all(size_t *n);\n",
        encoding="utf-8")

    lines = ["// 生成物（tools/panel_pack.py）：唔好手改。",
             '#include "nc_panels_gen.h"', ""]
    for i, (pid, text) in enumerate(panels):
        var = f"s_panel_{c_ident(pid)}"
        lines.append(f"static const char {var}[] = {c_string(text)};")
        lines.append(f"static const unsigned {var}_len = {len(text.encode('utf-8'))}u;")
        lines.append("")
    lines.append("static const nc_panel_src_t s_panels[] = {")
    for pid, _ in panels:
        var = f"s_panel_{c_ident(pid)}"
        lines.append(f'    {{ "{pid}", {var}, {var}_len }},')
    lines.append("};")
    lines.append("")
    lines.append("const nc_panel_src_t *nc_panels_all(size_t *n)")
    lines.append("{")
    lines.append("    if (n != NULL) {")
    lines.append("        *n = sizeof(s_panels) / sizeof(s_panels[0]);")
    lines.append("    }")
    lines.append("    return s_panels;")
    lines.append("}")
    c.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"panel_pack: {len(panels)} panel(s) → {c}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
