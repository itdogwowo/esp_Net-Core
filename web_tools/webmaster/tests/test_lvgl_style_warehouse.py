"""風格倉庫 s01–s16：真 LVGL wasm 復現頁（HTML target ＋ fw JSON）的護欄。

呢批 targets 係畀 WebMaster 嘅真 LVGL wasm 模擬器用，唔係 firmware snapshot。
每個 target 一頁 home.html ＋ 一頁同 id 嘅 fw/home.json；wasm interpreter 只支援
obj/label/slider/bar（唔支援 icon／switch／arc／chart），所以復現稿亦只准用呢四類。
"""

import json
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
TARGETS = REPO / "web_tools" / "ui_design" / "targets"
SLUGS = [
    "s01-signal-mono", "s02-rack-panel", "s03-avionics-cluster", "s04-cyber-hud",
    "s05-tty-phosphor", "s06-pixel-handheld", "s07-metro-tiles", "s08-bento-grid",
    "s09-editorial-almanac", "s10-swiss-grid", "s11-eink-broadsheet", "s12-neo-brutalist",
    "s13-dot-matrix", "s14-blueprint", "s15-node-map", "s16-bauhaus-blocks",
]
ALLOWED_TYPES = {"screen", "obj", "label", "slider", "bar"}
HELD_SLUGS = ["renderdock-glass", "ashare-amoled", "dumpling-jade", "設計目標"]
HELD_START = {"renderdock-glass": "home", "ashare-amoled": "home",
              "dumpling-jade": "home", "設計目標": "page-1"}


def _walk(node):
    if not isinstance(node, dict):
        return
    yield node
    for child in node.get("children") or []:
        yield from _walk(child)


def test_style_warehouse_targets_exist_and_cover_html():
    found = sorted(p.name for p in TARGETS.iterdir()
                   if p.is_dir() and re.fullmatch(r"s\d\d-.+", p.name))
    assert found == SLUGS

    for slug in SLUGS:
        d = TARGETS / slug
        proj = json.loads((d / "project.json").read_text(encoding="utf-8"))
        assert proj["id"] == slug
        assert proj["home"] == "home"
        assert [p["id"] for p in proj["pages"]] == ["home"]
        assert (d / "pages" / "home.html").is_file()
        assert (d / "fw" / "home.json").is_file()
        assert (proj.get("fw") or {}).get("start") == "home"

        html = (d / "pages" / "home.html").read_text(encoding="utf-8")
        assert "width:320px;height:240px" in html
        assert 'class="scr ' in html

        doc = json.loads((d / "fw" / "home.json").read_text(encoding="utf-8"))
        assert doc["root"]["type"] == "screen"
        ids = set()
        for n in _walk(doc["root"]):
            assert n["type"] in ALLOWED_TYPES, (slug, n.get("type"))
            if n.get("id"):
                assert n["id"] not in ids, (slug, n["id"])
                ids.add(n["id"])
            if n["type"] in {"obj", "screen"}:
                st = n.get("style") or {}
                for key in ("bg", "bg2", "border_color", "shadow_color"):
                    v = st.get(key)
                    if v is not None:
                        assert isinstance(v, str) and v.startswith("0x"), (slug, key, v)
            if n["type"] == "label":
                assert n.get("color", "").startswith("0x"), (slug, n.get("text"))
        for nav in doc.get("nav") or []:
            assert nav.get("id") in ids, (slug, nav.get("id"))


def test_style_warehouse_wasm_docs_have_all_glyphs():
    """wasm 用嘅字型係子集字庫，冇 fallback：缺字會變豆腐。"""
    tools = str(REPO / "tools")
    if tools not in sys.path:
        sys.path.insert(0, tools)
    from ui_fontbin import BinFont

    fonts = {
        "zh": BinFont(REPO / "web_tools" / "ui_design" / "fonts" / "zh_hant_16.bin"),
        "zh_s": BinFont(REPO / "web_tools" / "ui_design" / "fonts" / "zh_hant_12.bin"),
    }
    missing = {}
    docs = [TARGETS / slug / "fw" / "home.json" for slug in SLUGS]
    docs += [TARGETS / "dumpling-jade" / "fw" / "home.json",
             TARGETS / "設計目標" / "fw" / "page-1.json"]
    for doc_path in docs:
        doc = json.loads(doc_path.read_text(encoding="utf-8"))
        for n in _walk(doc["root"]):
            if n.get("type") != "label":
                continue
            font = n.get("font") or "zh"
            if font not in fonts:          # numL / numXL / icon → Montserrat / icon font
                continue
            bf = fonts[font]
            for ch in n.get("text") or "":
                if ch in "\n\r\t":
                    continue
                if not bf.has_char(ch):
                    missing.setdefault(font, set()).add(ch)
    assert not missing, {k: "".join(sorted(v)) for k, v in missing.items()}


def test_webmaster_lvgl_nav_link_and_static_mirror():
    """WebMaster 嘅 LVGL 頁要有「風格倉庫 ↗」link，而 static mirror 要齊 docs 頁所需檔案。"""
    index = (REPO / "web_tools" / "webmaster" / "static" / "index.html").read_text(encoding="utf-8")
    assert 'id="lvglWarehouseLink"' in index
    assert 'href="/static/style-warehouse/00_pm/ui-style-warehouse.html"' in index
    assert "風格倉庫" in index

    mirror = REPO / "web_tools" / "webmaster" / "static" / "style-warehouse"
    assert (mirror / "00_pm" / "ui-style-warehouse.html").read_bytes() == (
        REPO / "docs" / "00_pm" / "ui-style-warehouse.html").read_bytes()
    assert (mirror / "03_notes" / "ui-style-warehouse-2026-12-22.md").is_file()
    assert (mirror / "03_notes" / "ui-style-warehouse-deepdive-2026-12-22.md").is_file()
    assert (mirror / "assets" / "ui-style-warehouse-lvgl-contact-2026-12-22.png").is_file()
    for slug in SLUGS:
        assert (mirror / "assets" / "ui-style-warehouse-lvgl" / f"{slug}.png").is_file()
        assert (mirror / "assets" / "ui-style-warehouse-lvgl" / f"{slug}.png").read_bytes() == (
            REPO / "docs" / "assets" / "ui-style-warehouse-lvgl" / f"{slug}.png").read_bytes()
        assert (mirror / "web_tools" / "ui_design" / "targets" / slug / "pages" / "home.html").is_file()


def test_held_four_originals_have_lvgl_fw_and_are_in_showcase():
    """原本 4 個 target 要收納入 catalog，而且每個有起始 fw 頁做真 wasm 模擬。"""
    demo = (REPO / "docs" / "00_pm" / "ui-style-warehouse.html").read_text(encoding="utf-8")
    assert "全部 20" in demo and "已收納 4" in demo
    for sid in ("H01", "H02", "H03", "H04"):
        assert f'"id": "{sid}"' in demo
    missing = []
    for slug in HELD_SLUGS:
        d = TARGETS / slug
        page = HELD_START[slug]
        if not (d / "fw" / f"{page}.json").is_file():
            missing.append(slug)
        assert slug in demo, slug
    assert not missing, missing

    for slug in ("dumpling-jade", "設計目標"):
        d = TARGETS / slug
        doc = json.loads((d / "fw" / f"{HELD_START[slug]}.json").read_text(encoding="utf-8"))
        assert doc["root"]["type"] == "screen"
        for n in _walk(doc["root"]):
            assert n["type"] in ALLOWED_TYPES, (slug, n.get("type"))
