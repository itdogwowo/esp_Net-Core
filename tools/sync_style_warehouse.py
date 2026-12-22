#!/usr/bin/env python3
"""Mirror the LVGL style-warehouse docs page into WebMaster's static dir.

WebMaster serves its UI under /static (no docs route, no server restart needed).
The "風格倉庫 ↗" link in the LVGL project bar opens:

    /static/style-warehouse/00_pm/ui-style-warehouse.html

This copies just the files that page needs, preserving relative paths.  Run after
editing the docs page/assets/target HTML:  python3 tools/sync_style_warehouse.py
"""
from __future__ import annotations

import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DST = ROOT / "web_tools" / "webmaster" / "static" / "style-warehouse"


def _sources():
    yield "docs/00_pm/ui-style-warehouse.html", "00_pm/ui-style-warehouse.html"
    yield "docs/03_notes/ui-style-warehouse-2026-12-22.md", "03_notes/ui-style-warehouse-2026-12-22.md"
    yield "docs/03_notes/ui-style-warehouse-deepdive-2026-12-22.md", "03_notes/ui-style-warehouse-deepdive-2026-12-22.md"
    yield "docs/assets/ui-style-warehouse-2026-12-22.jpg", "assets/ui-style-warehouse-2026-12-22.jpg"
    yield "docs/assets/ui-style-warehouse-lvgl-contact-2026-12-22.png", "assets/ui-style-warehouse-lvgl-contact-2026-12-22.png"
    yield "web_tools/ui_design/targets/README.md", "web_tools/ui_design/targets/README.md"
    for p in sorted((ROOT / "docs/assets/ui-style-warehouse-lvgl").glob("*.png")):
        yield str(p.relative_to(ROOT)), f"assets/ui-style-warehouse-lvgl/{p.name}"
    for p in sorted((ROOT / "web_tools/ui_design/targets").glob("s[0-9][0-9]-*/pages/home.html")):
        yield str(p.relative_to(ROOT)), str(p.relative_to(ROOT))
    # 已收納 4 個原本 target 的起始 HTML 源稿
    for rel in (
        "web_tools/ui_design/targets/renderdock-glass/pages/home.html",
        "web_tools/ui_design/targets/ashare-amoled/pages/home.html",
        "web_tools/ui_design/targets/dumpling-jade/pages/home.html",
        "web_tools/ui_design/targets/設計目標/pages/page-1.html",
    ):
        yield rel, rel


def main():
    assert DST.resolve().is_relative_to(ROOT / "web_tools" / "webmaster" / "static")
    n = 0
    for rel, dest in _sources():
        s = ROOT / rel
        if not s.is_file():
            raise SystemExit(f"missing source: {rel}")
        d = DST / dest
        d.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(s, d)
        n += 1
    print(f"synced {n} files → {DST.relative_to(ROOT)}")


if __name__ == "__main__":
    main()
