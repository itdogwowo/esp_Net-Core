#!/usr/bin/env python3
"""UI page packer：`firmware/components/ui/lvgl/project.json` 列出的 pages → `nc_ui_pages_gen.c/.h`。

為什麼要 pack：
    runtime 要「按 page id 找 JSON」，但頁面會不斷加（7–8 頁），唔想每加一頁改 CMake／C。
    build 時把 project.json 指定的頁面全部掃一次、編成 C 字串表；FAT
    `/data/ui/pages/<id>.json` 有就用 FAT（熱載入），否則用內嵌 pack。

用法（CMake 自動叫）：
    python3 tools/ui_page_pack.py --ui firmware/components/ui/lvgl --out <build>/ui_page_gen
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_UI = ROOT / "firmware" / "components" / "ui" / "lvgl"


def c_ident(s: str) -> str:
    return re.sub(r"[^0-9A-Za-z_]", "_", s)


def c_string(s: str) -> str:
    out = ['"']
    for ch in s:
        if ch == "\\":
            out.append("\\\\")
        elif ch == '"':
            out.append('\\"')
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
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
    ap.add_argument("--ui", default=str(DEFAULT_UI))
    ap.add_argument("--out", required=True)
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args(argv)

    ui = Path(args.ui)
    proj_path = ui / "project.json"
    if not proj_path.is_file():
        print(f"ui_page_pack: 冇 {proj_path}", file=sys.stderr)
        return 2
    proj = json.loads(proj_path.read_text(encoding="utf-8"))
    # pages 自動發現：pages/*.json 就係註冊；project.pages[] 只作 legacy fallback。
    page_paths = sorted((ui / "pages").glob("*.json"))
    if not page_paths:
        print("ui_page_pack: pages/*.json 冇檔案", file=sys.stderr)
        return 2
    ui_path = ui / "ui.json"
    if not ui_path.is_file():
        print(f"ui_page_pack: 冇 {ui_path}", file=sys.stderr)
        return 2
    ui_doc = json.loads(ui_path.read_text(encoding="utf-8"))
    ui_text = json.dumps(ui_doc, ensure_ascii=False, separators=(",", ":"))

    pages: list[tuple[str, str, dict]] = []
    seen: set[str] = set()
    for p in page_paths:
        rel = str(p.relative_to(ui))
        try:
            # 原文寫入 pack：FAT seed 會原樣搬去 /ui/pages，保留縮排方便外部編輯；
            # 用 raw bytes decode（唔用 read_text）避免 Windows 換行被轉成 LF。
            raw = p.read_bytes()
            text = raw.decode("utf-8-sig")
            doc = json.loads(raw.decode("utf-8-sig"))
        except json.JSONDecodeError as e:
            print(f"ui_page_pack: {rel} 不是合法 JSON：{e}", file=sys.stderr)
            return 1
        except UnicodeDecodeError as e:
            print(f"ui_page_pack: {rel} 不是 UTF-8：{e}", file=sys.stderr)
            return 1
        meta = doc.get("meta") or {}
        pid = meta.get("id") or p.stem
        if not isinstance(pid, str) or not pid:
            print(f"ui_page_pack: {rel} 冇 meta.id", file=sys.stderr)
            return 1
        if pid in seen:
            print(f"ui_page_pack: page id 重複 {pid}", file=sys.stderr)
            return 1
        seen.add(pid)
        pages.append((pid, text, meta))

    start = ui_doc.get("start") or proj.get("start")
    if isinstance(start, str) and start:
        start_id = Path(start).stem
        if start_id not in seen:
            print(f"ui_page_pack: ui.json.start={start!r} 唔喺 pages/*.json", file=sys.stderr)
            return 1
    else:
        start_id = pages[0][0]

    if args.check:
        print(f"ui_page_pack: {len(pages)} page(s) OK（--check 唔寫檔）")
        return 0

    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    (out / "nc_ui_pages_gen.h").write_text(
        "// 生成物（tools/ui_page_pack.py）：唔好手改。\n"
        "#pragma once\n#include <stddef.h>\n\n"
        "typedef struct {\n"
        "    const char *id;\n"
        "    const char *json;\n"
        "    unsigned len;\n"
        "} nc_ui_page_src_t;\n\n"
        "// 內嵌 page 表；n 非 NULL 回數量。\n"
        "const nc_ui_page_src_t *nc_ui_pages_all(size_t *n);\n"
        "// project.json 指定的開機頁 id（缺省 = pages[0]）。\n"
        "const char *nc_ui_start_page(void);\n"
        "// 內嵌 ui.json（全域 LV 設定；FAT /data/ui/ui.json 可覆蓋）。\n"
        "const char *nc_ui_global_json(void);\n\n"
        "typedef struct {\n"
        "    const char *id;\n"
        "    const char *title;\n"
        "    const char *desc;\n"
        "    const char *icon;\n"
        "    const char *accent;\n"
        "    const char *category;\n"
        "    unsigned    order;\n"
        "} nc_ui_page_meta_t;\n\n"
        "// 所有頁面 meta（items provider `ui.pages` 用）。\n"
        "const nc_ui_page_meta_t *nc_ui_pages_meta(size_t *n);\n",
        encoding="utf-8")

    lines = ["// 生成物（tools/ui_page_pack.py）：唔好手改。",
             '#include "nc_ui_pages_gen.h"', ""]
    for pid, text, _meta in pages:
        var = f"s_page_{c_ident(pid)}"
        lines.append(f"static const char {var}[] = {c_string(text)};")
        lines.append(f"static const unsigned {var}_len = {len(text.encode('utf-8'))}u;")
        lines.append("")
    lines.append("static const nc_ui_page_src_t s_pages[] = {")
    for pid, _text, _meta in pages:
        var = f"s_page_{c_ident(pid)}"
        lines.append(f'    {{ "{pid}", {var}, {var}_len }},')
    lines.append("};")
    lines.append("")
    lines.append("const nc_ui_page_src_t *nc_ui_pages_all(size_t *n)")
    lines.append("{")
    lines.append("    if (n != NULL) {")
    lines.append("        *n = sizeof(s_pages) / sizeof(s_pages[0]);")
    lines.append("    }")
    lines.append("    return s_pages;")
    lines.append("}")
    lines.append("")
    lines.append("const char *nc_ui_start_page(void)")
    lines.append("{")
    lines.append(f'    return "{start_id}";')
    lines.append("}")
    lines.append("")
    lines.append(f"static const char s_ui_json[] = {c_string(ui_text)};")
    lines.append("const char *nc_ui_global_json(void)")
    lines.append("{")
    lines.append("    return s_ui_json;")
    lines.append("}")
    lines.append("static const nc_ui_page_meta_t s_meta[] = {")
    for pid, _text, meta in pages:
        title = str(meta.get("title") or pid)
        desc = str(meta.get("desc") or "")
        icon = str(meta.get("icon") or "")
        accent = str(meta.get("accent") or "")
        order = int(meta.get("order") or 0)
        category = str(meta.get("category") or "system")
        lines.append(f'    {{ "{pid}", {c_string(title)}, {c_string(desc)}, '
                     f'{c_string(icon)}, {c_string(accent)}, {c_string(category)}, {order}u }},')
    lines.append("};")
    lines.append("")
    lines.append("const nc_ui_page_meta_t *nc_ui_pages_meta(size_t *n)")
    lines.append("{")
    lines.append("    if (n != NULL) {")
    lines.append("        *n = sizeof(s_meta) / sizeof(s_meta[0]);")
    lines.append("    }")
    lines.append("    return s_meta;")
    lines.append("}")
    (out / "nc_ui_pages_gen.c").write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"ui_page_pack: {len(pages)} page(s)（start={start_id}）→ {out}/nc_ui_pages_gen.c")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
