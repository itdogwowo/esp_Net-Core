"""LVGL Studio API：讀設計、字型、設計版本儲存、真機 HW_CTL 直送。"""
import json
import re
import sys
from pathlib import Path

import pytest
from fastapi.testclient import TestClient

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import server  # noqa: E402


@pytest.fixture()
def lvgl_client(workdir, monkeypatch):
    """用臨時 variants dir，避免測試寫入 repo 的 web_tools/ui_design/。"""
    monkeypatch.setattr(server, "LVGL_VARIANTS_DIR", workdir / "variants")
    app = server.create_app(sim_root=workdir / "fs")
    with TestClient(app) as c:
        r = c.post("/api/connect", json={"sim": True})
        assert r.status_code == 200, r.text
        yield c


def test_lvgl_design(lvgl_client):
    r = lvgl_client.get("/api/lvgl/design")
    assert r.status_code == 200, r.text
    j = r.json()
    assert j["ok"] is True
    assert len(j["pages"]) >= 9
    assert j["start"] in {p["id"] for p in j["pages"]}
    assert "ui.pages" in j["items"]
    assert {"light", "dark"} <= set(j["themes"])
    assert j["icons"]


def test_lvgl_fonts(lvgl_client):
    zh = lvgl_client.get("/api/lvgl/font?role=zh")
    icon = lvgl_client.get("/api/lvgl/font?role=icon")
    zh_s = lvgl_client.get("/api/lvgl/font?role=zh_s")
    assert zh.status_code == 200 and len(zh.content) > 1000
    assert icon.status_code == 200 and len(icon.content) > 1000
    # zh_s＝12 px 細字（zh_hant_12，224 字）：JS canvas 同真 LVGL 都要用同一份
    assert zh_s.status_code == 200 and len(zh_s.content) > 1000
    assert len(zh_s.content) < len(zh.content)      # 細字集，唔可以覆蓋成 16 px 版
    assert lvgl_client.get("/api/lvgl/font?role=bad").status_code == 400


def test_lvgl_designs_roundtrip(lvgl_client):
    payload = {"name": "unit-test-design", "design": {
        "themeMode": "dark", "start": "launcher",
        "pages": [{"path": "pages/launcher.json", "doc": {"meta": {"id": "launcher"}}}]}}
    r = lvgl_client.post("/api/lvgl/designs", json=payload)
    assert r.status_code == 200, r.text
    f = r.json()["file"]
    listed = lvgl_client.get("/api/lvgl/designs").json()["designs"]
    assert any(d["file"] == f and d["name"] == "unit-test-design" for d in listed)
    got = lvgl_client.get(f"/api/lvgl/designs/{f}").json()
    assert got["design"]["design"]["themeMode"] == "dark"
    assert lvgl_client.delete(f"/api/lvgl/designs/{f}").status_code == 200
    assert not any(d["file"] == f for d in lvgl_client.get("/api/lvgl/designs").json()["designs"])


def test_lvgl_hw_sim(lvgl_client):
    # SimLink 收到 0x1401 不會有任何 UI 效果，但 endpoint 應該接受並記錄
    r = lvgl_client.post("/api/lvgl/hw", json={
        "type": 0xFE, "id": 0, "label": "enc_delta", "value": 1})
    assert r.status_code == 200, r.text
    assert r.json()["sent"].startswith("fe000900")


def test_lvgl_route_redirects_to_spa(lvgl_client):
    """舊 /lvgl 獨立頁已併入 SPA：路由只做轉向，唔可以再出第二份 HTML。"""
    r = lvgl_client.get("/lvgl", follow_redirects=False)
    assert r.status_code in (302, 307)
    assert r.headers["location"].endswith("/#lvgl")


def test_lvgl_view_lives_in_spa_shell():
    """LVGL 係 SPA 內的一個 view：左邊 LVGL JS 模擬器、右邊 HTML 設計。"""
    static = Path(__file__).resolve().parents[1] / "static"
    index = (static / "index.html").read_text(encoding="utf-8")
    assert 'data-view="lvgl"' in index
    assert 'id="lvglScreen"' in index              # 左邊 LVGL JS canvas 模擬器
    assert 'id="lvglPageSel"' in index            # 模擬頁面（ui_design）
    assert 'id="lvglSimFrame"' not in index       # 唔再係 HTML iframe 模擬器
    assert 'id="lvglPreviewFrame"' in index       # 右邊 HTML 設計目標
    assert 'id="lvglPreviewPane"' in index
    assert 'id="lvglTargetSel"' in index          # 設計項目（HTML 設計）
    assert 'id="lvglEditToggle"' in index         # 切去 HTML 編輯
    assert 'id="lvglJsonToggle"' in index         # 切去 JSON 設計
    assert "/static/js/78-lvfont.js" in index     # LVGL 模擬器用 .bin 字型
    assert "/static/js/79-lvgl.js" in index
    assert "/static/lvgl/" not in index           # 唔再嵌舊獨立頁
    assert not (static / "lvgl").exists()

@pytest.fixture()
def targets_client(workdir, monkeypatch):
    """設計目標（HTML 設計稿）API：用臨時 targets dir，避免寫 repo 的 web_tools/ui_design/。"""
    monkeypatch.setattr(server, "LVGL_TARGETS_DIR", workdir / "targets")
    app = server.create_app(sim_root=workdir / "fs")
    with TestClient(app) as c:
        r = c.post("/api/connect", json={"sim": True})
        assert r.status_code == 200, r.text
        yield c


def test_lvgl_targets_crud(targets_client):
    """一個項目＝一整個設計（多分頁）；建立→列表→讀→改→刪。"""
    c = targets_client
    r = c.post("/api/lvgl/targets", json={"name": "unit-target"})
    assert r.status_code == 200, r.text
    t = r.json()["target"]
    slug = t["slug"]
    assert t["name"] == "unit-target"
    assert [p["id"] for p in t["pages"]] == ["page-1"]
    assert t["pages"][0]["role"] == "home"            # 新項目第一頁＝主控畫面
    assert t["home"] == "page-1" and t["start"] == "page-1"
    assert "設計目標" in t["pages"][0]["html"]        # 有 starter 稿
    listed = c.get("/api/lvgl/targets").json()["targets"]
    assert any(x["slug"] == slug and x["pages"] == 1 and x["home"] == "page-1" for x in listed)

    pages = [
        {"id": "page-1", "title": "首頁", "role": "home", "html": "<h1>a</h1>"},
        {"id": "page-2", "title": "設定", "role": "page", "html": "<h1>b</h1>"},
    ]
    put = c.put(f"/api/lvgl/targets/{slug}",
                json={"name": "unit-target-v2", "home": "page-2", "pages": pages})
    assert put.status_code == 200, put.text
    t2 = put.json()["target"]
    assert t2["name"] == "unit-target-v2"
    assert [p["id"] for p in t2["pages"]] == ["page-1", "page-2"]
    assert t2["home"] == "page-2"                     # 主控畫面可以係任何一頁
    assert [p["role"] for p in t2["pages"]] == ["page", "home"]
    assert t2["pages"][1]["html"] == "<h1>b</h1>"

    # 縮回一頁：page-2.html 唔可以留低（孤兒檔）；剩低嘅頁自動成主控
    put2 = c.put(f"/api/lvgl/targets/{slug}",
                 json={"pages": [{"id": "page-1", "title": "only", "html": "<p>x</p>"}]})
    t3 = put2.json()["target"]
    assert [p["id"] for p in t3["pages"]] == ["page-1"]
    assert t3["home"] == "page-1" and t3["pages"][0]["role"] == "home"

    assert c.delete(f"/api/lvgl/targets/{slug}").status_code == 200
    assert not any(x["slug"] == slug for x in c.get("/api/lvgl/targets").json()["targets"])
    assert c.get(f"/api/lvgl/targets/{slug}").status_code == 404


def test_lvgl_targets_home_roles(targets_client, workdir):
    """主控畫面規則：多個 home 只留第一個；冇 home 用第一頁；舊 start 格式要 migrate。"""
    c = targets_client
    slug = c.post("/api/lvgl/targets", json={"name": "roles"}).json()["target"]["slug"]
    two_home = {"pages": [
        {"id": "a", "title": "A", "role": "home", "html": ""},
        {"id": "b", "title": "B", "role": "home", "html": ""},
    ]}
    t = c.put(f"/api/lvgl/targets/{slug}", json=two_home).json()["target"]
    assert t["home"] == "a" and [p["role"] for p in t["pages"]] == ["home", "page"]

    none_home = {"pages": [
        {"id": "a", "title": "A", "html": ""},
        {"id": "b", "title": "B", "role": "page", "html": ""},
    ]}
    t = c.put(f"/api/lvgl/targets/{slug}", json=none_home).json()["target"]
    assert t["home"] == "a" and t["pages"][0]["role"] == "home"

    # 舊 client 用 start 指定主控 → 照樣接受
    legacy_body = {"start": "b", "pages": [
        {"id": "a", "title": "A", "html": ""},
        {"id": "b", "title": "B", "html": ""},
    ]}
    t = c.put(f"/api/lvgl/targets/{slug}", json=legacy_body).json()["target"]
    assert t["home"] == "b" and [p["role"] for p in t["pages"]] == ["page", "home"]

    # 舊 project.json（只有 start、冇 role）→ GET 要讀成主控畫面
    import json as _json
    legacy_dir = server.LVGL_TARGETS_DIR / "legacy-start"
    (legacy_dir / "pages").mkdir(parents=True)
    (legacy_dir / "pages" / "one.html").write_text("<p>1</p>", encoding="utf-8")
    (legacy_dir / "pages" / "two.html").write_text("<p>2</p>", encoding="utf-8")
    (legacy_dir / "project.json").write_text(_json.dumps({
        "version": 1, "id": "legacy-start", "name": "舊格式", "start": "two",
        "pages": [{"id": "one", "title": "1", "file": "pages/one.html"},
                  {"id": "two", "title": "2", "file": "pages/two.html"}]}), encoding="utf-8")
    got = c.get("/api/lvgl/targets/legacy-start").json()["target"]
    assert got["home"] == "two"
    assert [p["role"] for p in got["pages"]] == ["page", "home"]


def test_lvgl_targets_create_dedupes_slug(targets_client):
    """同名項目唔可以互相覆蓋：第二個會用 -2。"""
    c = targets_client
    a = c.post("/api/lvgl/targets", json={"name": "same name"}).json()["target"]["slug"]
    b = c.post("/api/lvgl/targets", json={"name": "same name"}).json()["target"]["slug"]
    assert a != b and b.endswith("-2")


def test_lvgl_targets_validation(targets_client):
    c = targets_client
    slug = c.post("/api/lvgl/targets", json={"name": "v"}).json()["target"]["slug"]
    assert c.put(f"/api/lvgl/targets/{slug}", json={"pages": []}).status_code == 400
    bad_id = {"pages": [{"id": "../x", "html": ""}]}
    assert c.put(f"/api/lvgl/targets/{slug}", json=bad_id).status_code == 400
    dup = {"pages": [{"id": "a", "html": ""}, {"id": "a", "html": ""}]}
    assert c.put(f"/api/lvgl/targets/{slug}", json=dup).status_code == 400
    assert c.get("/api/lvgl/targets/does-not-exist").status_code == 404


def test_lvgl_targets_fw_pages(targets_client):
    """每個設計項目自己一套 LVGL 復現（fw/*.json）：寫／讀／綁定／匯入／HTML 存檔唔清走。"""
    c = targets_client
    slug = c.post("/api/lvgl/targets", json={"name": "fw"}).json()["target"]["slug"]

    # 一開始：冇復現（唔可以借其他項目或者韌體內建）
    fw = c.get(f"/api/lvgl/targets/{slug}/fw").json()["fw"]
    assert fw["pages"] == []
    assert fw["start"] is None
    assert fw["summary"]["bound"] == 0

    doc = {"root": {"type": "screen",
                    "children": [{"type": "label", "text": "x"}]}}
    r = c.put(f"/api/lvgl/targets/{slug}/fw/page-1", json={"doc": doc})
    assert r.status_code == 200, r.text
    assert r.json()["fw"]["pages"] == ["page-1"]
    assert r.json()["fw"]["start"] == "page-1"          # 第一頁自動做起點
    got = c.get(f"/api/lvgl/targets/{slug}/fw").json()["fw"]
    assert [p["id"] for p in got["pages"]] == ["page-1"]
    assert got["pages"][0]["doc"]["root"]["type"] == "screen"

    # 驗證：冇 root／root 冇 type／頁面 id 唔合法 → 400
    assert c.put(f"/api/lvgl/targets/{slug}/fw/x1", json={"doc": {"a": 1}}).status_code == 400
    assert c.put(f"/api/lvgl/targets/{slug}/fw/x2",
                 json={"doc": {"root": {"w": 1}}}).status_code == 400
    assert c.put(f"/api/lvgl/targets/{slug}/fw/bad.id", json={"doc": doc}).status_code == 400

    # 綁定（HTML 分頁 id → 復現頁 id）＋ 覆蓋率
    r = c.put(f"/api/lvgl/targets/{slug}/fw", json={"bind": {"page-1": "page-1"}})
    assert r.json()["fw"]["bind"] == {"page-1": "page-1"}
    assert r.json()["fw"]["bound"] == 1 and r.json()["fw"]["covered"] == ["page-1"]

    # 存 HTML（PUT 項目）唔可以清走 fw 區塊／復現頁
    put = c.put(f"/api/lvgl/targets/{slug}", json={"pages": [
        {"id": "page-1", "title": "A", "html": ""},
        {"id": "page-2", "title": "B", "html": ""}]}).json()["target"]
    assert put["fw"]["pages"] == ["page-1"]
    assert put["fw"]["bind"] == {"page-1": "page-1"}

    # 由韌體內建匯入：第一次全部入；第二次全部都係「已存在」
    imp = c.post(f"/api/lvgl/targets/{slug}/fw/import", json={"from": "ui_design"}).json()
    assert len(imp["imported"]) >= 9
    assert len(imp["fw"]["pages"]) == 1 + len(imp["imported"])
    again = c.post(f"/api/lvgl/targets/{slug}/fw/import", json={"from": "ui_design"}).json()
    assert again["imported"] == []
    assert sorted(again["skipped"]) == sorted(imp["imported"])

    # 刪一頁 → start／bind 自動修正
    r = c.delete(f"/api/lvgl/targets/{slug}/fw/page-1").json()["fw"]
    assert "page-1" not in r["pages"]
    assert r["start"] != "page-1"
    assert "page-1" not in r["bind"].values()


def test_wasm_sim_build_present():
    """真 LVGL wasm 產物（html/js/wasm/data）要喺 static/，而且 export 齊
    WebMaster 會用嘅 symbols。版本以 79-lvgl.js 的 WASM_SRC 為準，唔硬編。"""
    import re

    repo = Path(__file__).resolve().parents[3]
    static = Path(__file__).resolve().parents[1] / "static"
    studio = (static / "js" / "79-lvgl.js").read_text(encoding="utf-8")
    m = re.search(r'WASM_SRC\s*=\s*"([^"]+?\.html)', studio)
    assert m, "79-lvgl.js 冇 WASM_SRC"
    name = m.group(1).rsplit("/", 1)[-1][:-len(".html")]
    d = static / "wasm" / "lvgl"
    for ext, min_size in ((".html", 200), (".js", 1000), (".wasm", 1000), (".data", 1000)):
        p = d / f"{name}{ext}"
        assert p.is_file() and p.stat().st_size > min_size, p
    js = (d / f"{name}.js").read_text(encoding="utf-8", errors="replace")
    for sym in ("_sim_load_page", "_sim_rotary", "_sim_confirm", "_sim_back",
                "_sim_set_edit", "_sim_debug", "_sim_font_info",
                "FS_createDataFile", "FS_createPath",
                "FS_unlink", "ccall", "UTF8ToString"):
        assert sym in js, f"wasm js 缺少 {sym}"
    # 區塊 editing 的琥珀框靠 sim_set_edit；C 源碼／CMake export 兩邊都要有。
    sim_c = (repo / "web_tools" / "wasm" / "sim_main.c").read_text(encoding="utf-8")
    cmake = (repo / "web_tools" / "wasm" / "CMakeLists.txt").read_text(encoding="utf-8")
    assert "SIM_API void sim_set_edit(int on)" in sim_c
    assert "_sim_set_edit" in cmake
    # 左 pane 只有真 LVGL：唔可以再有「真 LVGL ⇄ JS canvas」toggle／記住選擇。
    assert "lvglWasmToggle" not in studio
    assert "espwm_lvgl_renderer" not in studio
    html = (static / "index.html").read_text(encoding="utf-8")
    assert 'id="lvglWasmToggle"' not in html
    assert 'id="lvglWasmFrame"' in html
    assert 'class="lvgl-device"' in html and "真 LVGL 模擬器" in html


def test_renderdock_target_fw_covers_every_html_page():
    """renderdock-glass：左右要一齊切——每個 HTML 分頁都要有同名（或 bind 過）的
    fw 復現頁；復現頁只可以用兩個 renderer 都畫到的 node／hex 顏色，nav 個 id
    亦一定要存在（唔係撳確認會冇反應）。呢個 test 就係擋「只有 control 可用」那類
    回歸。"""
    root = server.REPO_ROOT / "web_tools" / "ui_design" / "targets" / "renderdock-glass"
    proj = json.loads((root / "project.json").read_text(encoding="utf-8"))
    fw_dir = root / "fw"
    fw_ids = {p.stem for p in fw_dir.glob("*.json")}
    assert fw_ids, "renderdock-glass 冇 fw/ 復現"
    bind = (proj.get("fw") or {}).get("bind") or {}
    html_ids = [p["id"] for p in proj.get("pages") or []]
    missing = [h for h in html_ids if (bind.get(h) or h) not in fw_ids]
    assert not missing, f"設計分頁未有 LVGL 復現：{missing}"
    start = (proj.get("fw") or {}).get("start")
    assert start in fw_ids, f"fw.start={start!r} 唔係復現頁"

    allowed = {"screen", "obj", "label", "slider", "bar"}   # wasm／JS canvas 都畫到

    def walk(n, seen):
        nid = n.get("id")
        if nid:
            assert nid not in seen, f"id 重複：{nid}"
            seen.add(nid)
        assert n["type"] in allowed, f"{fname}: 未支援 type {n['type']}"
        if n["type"] in ("obj", "screen"):
            st = n.get("style") or {}
            for key in ("bg", "bg2", "border_color", "shadow_color"):
                v = st.get(key)
                if v is not None:
                    assert isinstance(v, str) and v.startswith("0x"), (fname, key, v)
        if n["type"] == "label":
            assert isinstance(n.get("color"), str) and n["color"].startswith("0x"), n
        for c in n.get("children") or []:
            walk(c, seen)

    for fid in sorted(fw_ids):
        fname = f"fw/{fid}.json"
        doc = json.loads((fw_dir / f"{fid}.json").read_text(encoding="utf-8"))
        seen: set[str] = set()
        walk(doc["root"], seen)
        for spec in doc.get("nav") or []:
            assert spec.get("id") in seen, f"{fname}: nav 指向唔存在嘅 id {spec.get('id')}"


def test_renderdock_target_fw_glyph_coverage():
    """RenderDock 復現頁的 label 字，要喺佢用嘅字型（zh／zh_s／icon）入面。

    2026-12-18：home 頁 zh_s 副標「7 個功能頁」缺 個／功／能 → 左邊真 LVGL 三個方框
    （右邊 HTML 用系統字型正常）。真 LVGL 子集字型冇 fallback，缺字一定係方框；
    呢個 test 擋住以後加字唔補 font 的回歸。
    """
    repo = Path(__file__).resolve().parents[3]
    tools = str(repo / "tools")
    if tools not in sys.path:
        sys.path.insert(0, tools)
    from ui_fontbin import BinFont

    fw_dir = repo / "web_tools" / "ui_design" / "targets" / "renderdock-glass" / "fw"
    fonts = {
        "zh": BinFont(repo / "web_tools" / "ui_design" / "fonts" / "zh_hant_16.bin"),
        "zh_s": BinFont(repo / "web_tools" / "ui_design" / "fonts" / "zh_hant_12.bin"),
        "icon": BinFont(repo / "web_tools" / "ui_design" / "fonts" / "icons_16.bin"),
    }
    missing: dict[str, set[str]] = {}

    def walk(n):
        if isinstance(n, dict):
            if n.get("type") == "label":
                font = n.get("font") or "zh"
                bf = fonts.get(font, fonts["zh"])
                for ch in n.get("text") or "":
                    if ch in "\n\r\t":
                        continue
                    if not bf.has_char(ch):
                        missing.setdefault(font, set()).add(ch)
            for v in n.values():
                walk(v)
        elif isinstance(n, list):
            for v in n:
                walk(v)

    for f in sorted(fw_dir.glob("*.json")):
        walk(json.loads(f.read_text(encoding="utf-8")))
    assert not missing, {k: "".join(sorted(v)) for k, v in missing.items()}

    # 今日補嘅 12px 字要留低（唔可以靠日後再縮小字集回去）
    for ch in "個功能運行中調整中":
        assert fonts["zh_s"].has_char(ch)


def test_firmware_lvgl_fonts_no_cmap_shadowing_and_runtime_text():
    """真機字型要過 LVGL 9.6 嘅 cmap lookup（唔止 union），runtime C 字串都要覆蓋。

    2026-12-29 根因：zh_hant_16.bin 舊 cmap 用 SPARSE_TINY 大表覆蓋 U+6230／7526／89BA，
    3 個字只放第二張表 → LVGL 第一張表搵唔到就 return 0，真機方格；zh_hant_12.bin
    舊 267 glyph 欠「停止／任何有／維修／甦醒／覺醒／儲能／戰爭／閒置／脈動」等。
    呢個 test 用 LVGL lookup 語義（BinFont.shadowed／has_char）擋住同類回歸。
    """
    repo = Path(__file__).resolve().parents[3]
    tools = str(repo / "tools")
    if tools not in sys.path:
        sys.path.insert(0, tools)
    from ui_fontbin import BinFont
    from ui_spec import UiDesign, scan_runtime_ui_strings

    fonts = {
        "zh": BinFont(repo / "firmware" / "components" / "ui" / "lvgl" / "fonts" / "zh_hant_16.bin"),
        "zh_s": BinFont(repo / "firmware" / "components" / "ui" / "lvgl" / "fonts" / "zh_hant_12.bin"),
    }
    for role, f in fonts.items():
        assert not f.shadowed, f"{role} cmap 遮蔽：{''.join(chr(c) for c in sorted(f.shadowed))}"
        # 兩顆字型都要收到動態模式名／runtime 狀態字（同一字串可能用 zh 或 zh_s）
        for ch in "甦覺戰維修儲能爭閒脈動亮點播放停止待機暫停計時中倒數中未有任何模式":
            assert f.has_char(ch), f"{role} 缺 U+{ord(ch):04X} {ch}"

    # C runtime 非 log 中文字串：兩顆字型都要覆蓋（ui_spec check 同樣會擋）。
    for fname, line, text in scan_runtime_ui_strings():
        for ch in text:
            if ord(ch) < 0x80:
                continue
            assert fonts["zh"].has_char(ch) and fonts["zh_s"].has_char(ch), (
                f"{fname}:{line} {text!r} 缺 {ch!r}")

    ui = UiDesign(repo / "firmware" / "components" / "ui" / "lvgl")
    assert not ui.rep.errors, ui.rep.errors[:5]


def test_pixel_controller_mode_labels_use_cjk_roles():
    """CP-F 模式輪盤上下行 zh_s 12px、中心 zh 16px；唔可以用 Montserrat（冇 CJK）。"""
    repo = Path(__file__).resolve().parents[3]
    for rel in (
        "firmware/components/ui/lvgl/pages/pixel_controller.json",
        "web_tools/ui_design/targets/renderdock-glass/fw/pixel_controller.json",
    ):
        doc = json.loads((repo / rel).read_text(encoding="utf-8"))
        found: dict[str, str] = {}

        def walk(n):
            if isinstance(n, dict):
                if n.get("type") == "label" and n.get("id") in ("mode_prev", "mode_cur", "mode_next"):
                    found[n["id"]] = n.get("font", "zh")
                for v in n.values():
                    walk(v)
            elif isinstance(n, list):
                for v in n:
                    walk(v)

        walk(doc)
        assert found == {"mode_prev": "zh_s", "mode_cur": "zh", "mode_next": "zh_s"}, (rel, found)


def test_pixel_controller_empty_mode_text_fits_one_line():
    """CP-F 冇 mode 時的提示要用「未有任何模式」；唔可以用全形括號（120 px 會折行）。"""
    repo = Path(__file__).resolve().parents[3]
    tools = str(repo / "tools")
    if tools not in sys.path:
        sys.path.insert(0, tools)
    from ui_fontbin import BinFont

    src = (repo / "firmware" / "components" / "tasks" / "lvgl_task" /
           "nc_ui_spec.c").read_text(encoding="utf-8")
    assert 'lv_label_set_text(s_cp_label[1], "未有任何模式");' in src
    assert 'lv_label_set_text(s_cp_label[1], "（未有任何模式）")' not in src
    assert "lv_obj_set_width(s_cp_label[1], 120)" in src
    zh = BinFont(repo / "firmware" / "components" / "ui" / "lvgl" / "fonts" / "zh_hant_16.bin")
    assert zh.measure("未有任何模式") <= 120
    assert zh.has_char("未") and zh.has_char("模") and zh.has_char("式")


def test_ui_font_extend_preserves_glyphs_kern_and_loca(tmp_path):
    """ui_font_extend 改 cmap／加字唔可以整壞原有 glyph id、loca 格式或 kern table。

    2027-01-02 發現舊版永遠寫 u32 loca 但 zh_hant_12 個 head[34]=0（u16）→ LVGL 讀錯位，
    全部 glyph 向前移；亦會靜靜丟咗 zh_hant_12 個 2,704 B kern table。
    """
    repo = Path(__file__).resolve().parents[3]
    tools = str(repo / "tools")
    if tools not in sys.path:
        sys.path.insert(0, tools)
    import ui_font_extend as fx
    from ui_fontbin import BinFont

    src = repo / "firmware" / "components" / "ui" / "lvgl" / "fonts" / "zh_hant_12.bin"
    out = tmp_path / "zh12_rt.bin"
    fx.build(fx.BinFont(str(src)), [], [], str(out))
    orig, rt = BinFont(src), BinFont(out)
    assert orig.index_to_loc_format == 0 and rt.index_to_loc_format == 0
    assert not rt.shadowed
    assert set(rt._code_to_gid) == set(orig._code_to_gid)
    for cp, gid in orig._code_to_gid.items():
        go, gr = orig._glyphs[gid], rt._glyphs[gid]
        assert (go.adv, go.ofs_x, go.ofs_y, go.w, go.h, bytes(go.pixels or b"")) == (
            gr.adv, gr.ofs_x, gr.ofs_y, gr.w, gr.h, bytes(gr.pixels or b"")
        ), f"U+{cp:04X} glyph 變咗"

    def _table(path: Path, tag: bytes) -> bytes | None:
        b = path.read_bytes()
        o = int.from_bytes(b[:4], "little")
        while o + 8 <= len(b):
            sz = int.from_bytes(b[o:o + 4], "little")
            if b[o + 4:o + 8] == tag:
                return b[o:o + ((sz + 3) & ~3)]
            o += (sz + 3) & ~3
        return None

    assert _table(src, b"kern") is not None
    assert _table(src, b"kern") == _table(out, b"kern")


def test_renderdock_simulator_flow_wiring():
    """RenderDock 模擬器操作流程：按鈕有 action、action 有 JS handler、nav 到得到。

    呢啲流程只係工具側嘅快速原型（唔改 firmware）。有人加返 page JSON 但漏
    on_press／nav，就會又變返「有掣但撳完冇反應」。
    """
    repo = Path(__file__).resolve().parents[3]
    root = repo / "web_tools" / "ui_design" / "targets" / "renderdock-glass"
    proj = json.loads((root / "project.json").read_text(encoding="utf-8"))
    js = (repo / "web_tools" / "webmaster" / "static" / "js" / "79-lvgl.js").read_text(
        encoding="utf-8")

    # wasm 仍然用 control_panel 揀 harness；pixel_controller 要寫別名才入得去。
    assert re.search(r"WASM_HARNESS_ALIAS\s*=\s*\{\s*pixel_controller:\s*\"control_panel\"",
                     js), "pixel_controller 冇映射去 control_panel harness"
    for fn in ("refreshFwSim", "runNowSettingAction", "runRemoteAction",
               "runPcaAction", "runLabAction", "simSpecialRotary",
               "simPreConfirm", "simPreBack", "wrapIndex", "currentSimFocusId",
               "currentEditKind", "clearSimPageEdits", "wasmSetEdit"):
        assert f"function {fn}(" in js, f"79-lvgl.js 缺少 {fn}"

    # 右邊 HTML 主頁七行要對返 project 頁 id（之前留咗舊 system／lab／network／status）。
    home_html = (root / "pages" / "home.html").read_text(encoding="utf-8")
    menu_pages = re.findall(r'<div class="item" data-page="([^"]+)" data-nav>', home_html)
    assert menu_pages == [p["id"] for p in proj["pages"] if p["id"] != "home"]

    # 2026-12-20：舊 project 只有 7 個功能頁；RenderDock 的 ports／system 靜態
    # dashboard 冇 nav、亦唔在舊 UI，暫時移除（project、HTML、fw 三處都要冇）。
    assert [p["id"] for p in proj["pages"]] == [
        "home", "pixel_controller", "pixel_lab_pca", "pixel_lab_rgb",
        "pixel_lab_apa", "remote", "now_setting", "settings",
    ]
    for gone in ("ports", "system"):
        assert gone not in menu_pages
        assert not (root / "pages" / f"{gone}.html").exists(), f"{gone}.html 仲喺度"
        assert not (root / "fw" / f"{gone}.json").exists(), f"{gone}.json 仲喺度"
    home_doc = json.loads((root / "fw" / "home.json").read_text(encoding="utf-8"))
    assert [n["id"] for n in home_doc.get("nav") or []] == [
        "row_pixel_controller", "row_pixel_lab_pca", "row_pixel_lab_rgb",
        "row_pixel_lab_apa", "row_remote", "row_now_setting", "row_settings",
    ]
    assert "7 個功能頁 · 旋鈕選頁" in json.dumps(home_doc, ensure_ascii=False)

    def nodes(doc, page):
        out = {}
        stack = [doc["root"]]
        while stack:
            n = stack.pop()
            if n.get("id"):
                assert n["id"] not in out, f"{page}: id 重複 {n['id']}"
                out[n["id"]] = n
            stack.extend(n.get("children") or [])
        return out

    def load(page):
        return json.loads((root / "fw" / f"{page}.json").read_text(encoding="utf-8"))

    checks = {
        "settings": {"wifi_sw": "wifi.toggle"},
        "now_setting": {
            "now_enable": "now.toggle_enable", "now_channel": "now.channel_step",
            "now_encrypt": "now.toggle_encrypt", "btn_0": "now.scan", "btn_1": "now.add",
            "btn_2": "now.remove", "btn_3": "now.apply", "btn_4": "now.clear",
        },
        "remote": {
            "btn_0": "remote.scan", "btn_1": "remote.bind", "btn_2": "remote.unbind",
            "btn_3": "remote.fetch_list", "btn_4": "remote.fetch_details",
        },
        "pixel_lab_pca": {"pca_scan": "pca.scan"},
        # 舊 SimplePage：轉動已套用；confirm 只係確認同一個 index（唔可以再 +1）。
        "pixel_lab_rgb": {"idx_box": "lab.commit", "lab_apply": "lab.commit"},
        "pixel_lab_apa": {"idx_box": "lab.commit", "lab_apply": "lab.commit"},
    }
    wanted_nav_all = {
        "settings": ["wifi_sw"],
        # 第一層＝區塊（2 張表係 block，唔係逐 row focus）；逐 row focus 係舊平層 bug。
        "now_setting": ["now_enable", "now_channel", "now_encrypt", "now_opt_panel",
                        "now_sel_panel", "btn_0", "btn_1", "btn_2", "btn_3", "btn_4"],
        "remote": ["remote_node_list", "btn_0", "btn_1", "btn_2", "btn_3", "btn_4"],
        "pixel_lab_pca": ["pca_targets", "pca_channel_txt", "pca_scan"],
        "pixel_lab_rgb": ["lab_targets", "idx_box", "lab_apply"],
        "pixel_lab_apa": ["lab_targets", "idx_box", "lab_apply"],
    }
    for page, wanted in checks.items():
        doc = load(page)
        by_id = nodes(doc, page)
        for nid, action in wanted.items():
            assert by_id[nid].get("on_press") == action, f"{page}.{nid}: on_press 唔啱"
        wanted_nav = wanted_nav_all[page]
        assert [n["id"] for n in doc.get("nav") or []] == wanted_nav, f"{page}: nav 唔啱"
        for nid in wanted_nav:
            assert nid in by_id, f"{page}: nav 指向唔存在嘅 id {nid}"
            # 焦點框係 widget 外 2px：nav 唔可以指住 raw label（會貼住／蓋住字）。
            # 一律用有 padding 嘅 obj 包住（channel／output／optional rows 都係咁）。
            assert by_id[nid]["type"] == "obj", f"{page}.{nid}: 焦點目標要用有 padding 嘅 obj"

    # 區塊入面嘅 row 仍然要存在，只係唔再逐個做第一層 nav target。
    grouped = {
        "now_setting": {"now_opt_panel": ["opt_row_0", "opt_row_1", "opt_row_2"],
                        "now_sel_panel": ["sel_ff"]},
        "remote": {"remote_node_list": ["node_0", "node_1", "node_2"]},
        "pixel_lab_pca": {"pca_targets": ["tgt_0", "tgt_1", "tgt_2"]},
        "pixel_lab_rgb": {"lab_targets": ["lab_tgt_0", "lab_tgt_1", "lab_tgt_2"]},
        "pixel_lab_apa": {"lab_targets": ["lab_tgt_0", "lab_tgt_1"]},
    }
    for page, groups in grouped.items():
        doc = load(page)
        by_id = nodes(doc, page)
        flat_nav = {n["id"] for n in doc.get("nav") or []}
        for gid, children in groups.items():
            assert gid in flat_nav, f"{page}: 區塊 {gid} 唔係 nav target"
            nested = set()
            stack = [by_id[gid]]
            while stack:
                n = stack.pop()
                nested.add(n.get("id"))
                stack.extend(n.get("children") or [])
            for cid in children:
                assert cid in nested, f"{page}: {gid} 包唔到 {cid}"
                assert cid not in flat_nav, f"{page}: {cid} 仍然係平層 nav target"

    # 2026-12-20 細節回復：home 頁數綁定＋generic obj scroll；pixel_controller timer ids；
    # settings 動態值同舊有固件／IDF 文字。
    def walk_n(doc):
        out = {}
        st = [doc["root"]]
        while st:
            n = st.pop()
            out.setdefault(n.get("id"), []).append(n)
            st.extend(n.get("children") or [])
        return out
    hp = walk_n(load("home"))
    assert any(n.get("bind", {}).get("text") == "state:ui.pages.count" for n in hp[None])
    assert load("home")["root"]["children"][-1].get("scroll") is True
    pc = walk_n(load("pixel_controller"))
    for nid in ("timer_chip", "timer_val", "timer_track", "timer_bar"):
        assert nid in pc and pc[nid][0].get("type") in ("label", "obj"), f"timer id {nid} 遺失"
    st_doc = load("settings")
    st_nodes = []
    stack = [st_doc["root"]]
    while stack:
        n = stack.pop()
        st_nodes.append(n)
        stack.extend(n.get("children") or [])
    labels = [n.get("text") for n in st_nodes if n.get("type") == "label"]
    assert "固件" in labels and "IDF" in labels
    binds = [n.get("bind", {}).get("text") for n in st_nodes if n.get("bind")]
    assert {"state:sys.fw", "state:sys.idf", "state:net.hostname",
            "state:net.wifi.ssid", "state:dev.id", "state:dev.mac"} <= set(binds)
    csrc = (repo / "firmware" / "components" / "tasks" / "lvgl_task" /
            "nc_ui_spec.c").read_text(encoding="utf-8")
    assert "lv_obj_set_scrollable(o, scroll_ok);" in csrc
    assert "lv_obj_set_scroll_dir(o, LV_DIR_VER);" in csrc

    # 2026-12-20：firmware 不可以用設計稿 sample value 當真實資料。
    fw_pages = repo / "firmware" / "components" / "ui" / "lvgl" / "pages"
    fw_remote = json.loads((fw_pages / "remote.json").read_text(encoding="utf-8"))
    assert "remote_cid_txt" in json.dumps(fw_remote) and "remote_mac_txt" in json.dumps(fw_remote)
    fw_settings = json.loads((fw_pages / "settings.json").read_text(encoding="utf-8"))
    assert "state:node.master" in json.dumps(fw_settings)
    fw_bindings = json.loads((repo / "firmware/components/ui/lvgl/bindings.json").read_text())
    assert "node.master" in fw_bindings["keys"]
    for page in ("now_setting", "remote", "pixel_lab_pca", "pixel_lab_rgb", "pixel_lab_apa"):
        txt = (fw_pages / f"{page}.json").read_text(encoding="utf-8")
        for sample in ("node·0012", "node·1401", "node·5960", "Sweet Rain", "Aurora",
                       "0x40", "0x41", "0x70 廣播", "-48 dBm", "-61 dBm",
                       "16 × 600", "16 × 300", "192.168.1.83"):
            assert sample not in txt, f"firmware {page} 仲有設計稿 sample {sample!r}"
    assert "未連" in (fw_pages / "now_setting.json").read_text(encoding="utf-8")
    assert "flow_data_available" in csrc
    assert "flow_data_available(\"now.available\")" in csrc
    assert "flow_data_available(\"remote.available\")" in csrc

    # 2026-12-20 操作：page.back 還原上次 focus；CP 第一格 focus frame 要 invalidate；
    # PixelLab PCA／RGB／APA 有第二層 edit，唔再係 flat nav。
    assert "s_history_focus" in csrc
    assert "lv_obj_invalidate(s_cp_frame);" in csrc
    assert "FLOW_EDIT_PCA_TARGETS" in csrc and "FLOW_EDIT_LAB_TARGETS" in csrc
    for page, prefix, count in (("pixel_lab_pca", "tgt_", 3), ("pixel_lab_rgb", "lab_tgt_", 3),
                                 ("pixel_lab_apa", "lab_tgt_", 2)):
        doc = json.loads((fw_pages / f"{page}.json").read_text(encoding="utf-8"))
        ids = {}
        stack = [doc["root"]]
        while stack:
            n = stack.pop()
            if n.get("id"):
                ids[n["id"]] = n
            stack.extend(n.get("children") or [])
        for i in range(count):
            st = ids[f"{prefix}{i}"].get("style", {})
            assert st.get("opa") == 0 and st.get("border") == 0, f"{page} target {i} 初始仍被選中"
    disp_c = (repo / "firmware" / "components" / "tasks" / "lvgl_task" /
              "nc_lvgl_task.c").read_text(encoding="utf-8")
    for token in (r'\"focus\":%d', r'\"editing\":%d', r'\"focus_id\":\"%s\"'):
        assert token in disp_c

    # ESP-NOW transport / remote scan+bind wiring（2026-12-20）。
    esp_c = (repo / "firmware" / "main" / "nc4_espnow.c").read_text(encoding="utf-8")
    main_c = (repo / "firmware" / "main" / "main.c").read_text(encoding="utf-8")
    ui_spec_c = (repo / "firmware" / "components" / "tasks" / "lvgl_task" / "nc_ui_spec.c").read_text(encoding="utf-8")
    # 2026-12-22 大掃除：SPIRAM_MALLOC_ALWAYSINTERNAL=0 已由 project 搬入
    # hardware/sdkconfig.defaults（board.py check 0 errors）；sdkconfig 生效
    # 係 project → hardware 疊加，所以兩份一齊睇。
    sdk_proj = (repo / "ports/project/S3/ESP32-S3-Control-Panel-F/sdkconfig.defaults").read_text()
    sdk_hw = (repo / "ports/hardware/S3/ESP32-S3-Control-Panel-F/sdkconfig.defaults").read_text()
    sdk = sdk_proj + "\n" + sdk_hw
    for text in ("nc4_espnow_scan", "nc4_espnow_bind", "nc4_espnow_unbind",
                 "now_bound_add", "now_bound_remove", "0x100D", "0x1016"):
        assert text in esp_c, f"ESP-NOW core missing {text}"
    assert "on_identify_rsp" in main_c and "nc4_espnow_boot(s_decoder[0])" in main_c
    assert main_c.index("nc4_espnow_boot(s_decoder[0])") < main_c.index("nc_task_boot();")
    assert "nc4_espnow_peer_count()" in ui_spec_c and "nc4_espnow_scan()" in ui_spec_c
    assert "CONFIG_NETCORE_WIFI=y" in sdk and "CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=0" in sdk
    assert "nc4_espnow_ready()" in (repo / "firmware/components/tasks/lvgl_task/nc_ui_data.c").read_text(encoding="utf-8")
    # 2026-12-20：launcher 焦點置中捲動（唔用 scroll_to_view：向上時 visible 行會唔捲）。
    assert "static void list_scroll_focus" in ui_spec_c and "lv_obj_scroll_to_y" in ui_spec_c
    assert "nc_ui_scroll_y" in ui_spec_c

    # 2026-12-20 開機首頁首焦框 + 未初始化清單 0 行（唔假設 3／16）。
    assert "lv_obj_invalidate(s_list_frame);" in csrc
    assert "flow_home_sync();" in csrc
    assert "flow_show(id, false);" in csrc and "flow_lab_unavailable_sync();" in csrc
    fw_home = json.loads((fw_pages / "home.json").read_text(encoding="utf-8"))
    assert "pages_count_txt" in json.dumps(fw_home)
    assert "PCA9685 16 通道" not in json.dumps(fw_home, ensure_ascii=False)
    fw_pca = json.loads((fw_pages / "pixel_lab_pca.json").read_text(encoding="utf-8"))
    assert "16" not in fw_pca["meta"].get("desc", "")
    assert "flow_data_available(\"pca.available\")" in csrc
    assert "flow_data_available(\"pixel.available\")" in csrc

    # 2026-12-20：三個 PixelLab icon 顏色跟返內部 accent；數字 placeholder 唔可以係
    # Montserrat 冇嘅 em dash（真機會變豆腐），用 `--` / `---` 並由 ui_spec numeric font check 擋。
    home_doc = json.loads((root / "fw" / "home.json").read_text(encoding="utf-8"))
    hd = {}
    stack = [home_doc["root"]]
    while stack:
        n = stack.pop()
        if n.get("id"):
            hd[n["id"]] = n
        stack.extend(n.get("children") or [])
    for rid, col in (("row_pixel_lab_pca", "0xD97706"), ("row_pixel_lab_rgb", "0x3DDC97"),
                     ("row_pixel_lab_apa", "0xB18CFF")):
        row = hd[rid]
        assert row["style"]["bg"] == col and row["style"]["border_color"] == col
        assert any(c.get("font") == "icon" and c.get("color") == col for c in row["children"])
    for page, label, expect in (("pixel_lab_pca", "pca_channel_val", "--"),
                                 ("pixel_lab_rgb", "lab_index_txt", "---"),
                                 ("pixel_lab_apa", "lab_index_txt", "---")):
        doc = json.loads((fw_pages / f"{page}.json").read_text(encoding="utf-8"))
        stack = [doc["root"]]
        while stack:
            n = stack.pop()
            if n.get("id") == label:
                assert n.get("text") == expect, f"{page}/{label} 仍然係缺字 placeholder"
                break
            stack.extend(n.get("children") or [])
        else:
            raise AssertionError(label)
    # 4 位數自動由 Montserrat48 轉 28，5 位 22、6+ 16；唔靠 placeholder 加長。
    assert "static void flow_numxl_fit" in csrc
    assert "if (n == 4) f = &lv_font_montserrat_28;" in csrc
    assert "else if (n == 5) f = &lv_font_montserrat_22;" in csrc
    assert "flow_numxl_fit(id);" in csrc


def test_renderdock_pwm_visual_details():
    """PWM：channel 大字 00..16（16＝全部，初始 16）；已拿走中央亮度圖、百分比、
    16 點索引同 output；底部只用呼吸／選中兩條 bar。target 次序／HTML 鏡像要鎖住。"""
    repo = Path(__file__).resolve().parents[3]
    root = repo / "web_tools" / "ui_design" / "targets" / "renderdock-glass"
    doc = json.loads((root / "fw" / "pixel_lab_pca.json").read_text(encoding="utf-8"))
    by_id = {}
    stack = [doc["root"]]
    while stack:
        n = stack.pop()
        if n.get("id"):
            assert n["id"] not in by_id, f"pixel_lab_pca: id 重複 {n['id']}"
            by_id[n["id"]] = n
        stack.extend(n.get("children") or [])
    labels = {n.get("text") for n in by_id.values() if n.get("type") == "label"}

    # Focus 框包住大字讀數、分隔線、16 點索引。
    fan = by_id["pca_channel_txt"]
    assert (fan["x"], fan["y"], fan["w"], fan["h"]) == (4, 22, 176, 110)
    assert fan["type"] == "obj" and not (fan.get("children") or [])
    assert "pca_die" not in by_id
    assert "pca_pct_val" not in by_id
    assert "pca_cell_t0" not in by_id and "pca_ch_lbl_0" not in by_id
    assert by_id["pca_channel_val"]["font"] == "numXL"
    assert by_id["pca_channel_val"]["text"] == "16"
    assert by_id["pca_channel_val"]["align"] == "center"
    assert (by_id["pca_channel_val"]["dx"], by_id["pca_channel_val"]["dy"]) == (0, -26)
    assert "pca_channel_total_txt" not in by_id, "上限唔顯示，目標／索引自己已經有"
    assert not any(i.startswith("pca_dot_") for i in by_id), "16 點唔要"
    assert "pca_output_txt" not in by_id, "output 唔要，最底只用呼吸／選中兩條 bar"
    # 呼吸／選中 bar：同 RGB／APA 一樣 72×4、x=12／100、y=149、w 初始 0（no %）。
    assert (by_id["pca_breath_bar"]["x"], by_id["pca_breath_bar"]["y"],
            by_id["pca_breath_bar"]["w"], by_id["pca_breath_bar"]["h"]) == (12, 149, 72, 4)
    assert (by_id["pca_sel_bar"]["x"], by_id["pca_sel_bar"]["y"],
            by_id["pca_sel_bar"]["w"], by_id["pca_sel_bar"]["h"]) == (100, 149, 72, 4)
    assert by_id["pca_breath_fill"]["w"] == 0 and by_id["pca_sel_fill"]["w"] == 0
    assert by_id["pca_breath_fill"]["style"]["bg"] == "0xD97706"
    assert by_id["pca_sel_fill"]["style"]["bg"] == "0xD97706"
    assert by_id["pca_io_txt"]["text"] == "I2C0"
    assert "選中通道" in labels
    assert not any("%" in t for t in labels), "H 設計唔可以有百分比讀數"
    assert "每路亮度" not in labels
    assert "pca_sync_txt" not in by_id and "pca_pins_txt" not in by_id
    assert by_id["pca_scan_lbl"]["text"] == "掃描"
    assert all(by_id[f"pca_tgt_{i}_txt"]["font"] == "zh_s" for i in range(3))

    def first_label(n):
        return next((c["text"] for c in n.get("children") or []
                     if c.get("type") == "label"), None)

    assert [first_label(n) for n in by_id["pca_targets"]["children"]] == [
        "0x40", "0x41", "0x70 廣播",
    ]
    assert by_id["pca_scan"]["on_press"] == "pca.scan"
    # 狀態 badge 回到原稿 amber；唔再係舊頁 online/sync 設計。
    assert by_id["pca_badge"]["style"]["bg"] == "0xD97706"

    # HTML 設計稿要鏡返同一結構（right preview 同 left wasm 對得上）。
    html = (root / "pages" / "pixel_lab_pca.html").read_text(encoding="utf-8")
    for token in ("選中通道", "0x40", "0x41", "0x70 廣播", "I2C0",
                  "h-read", "h-num", "呼吸", "選中"):
        assert token in html, f"pixel_lab_pca.html 缺少 {token!r}"
    assert "h-total" not in html and "/ 16" not in html
    assert "h-rail" not in html and "2048 / 4095" not in html
    assert ">50%<" not in html
    assert html.count('class="track"') == 2
    assert '<span class="h-num mono">16</span>' in html

    # 用家 2026-12-20：16 代表全部（初始 16），唔用文字 ALL。
    js = (repo / "web_tools" / "webmaster" / "static" / "js" /
          "79-lvgl.js").read_text(encoding="utf-8")
    pwm_js = js[js.index("function pcaFlow()"):js.index("function runPcaAction(")]
    assert "ALL" not in pwm_js
    assert "channel: 16" in pwm_js
    assert "s.channel > 16" in pwm_js
    assert "i), 16]" in pwm_js
    assert "Array.from({ length: 16 }" in pwm_js
    assert "pca_dot_" not in pwm_js and "pca_output" not in pwm_js
    assert "pca_breath_fill" in pwm_js and "pca_sel_fill" in pwm_js
    # 只在 channel 編輯時由 00 開始；退出編輯／換頁即返 16＝全部。
    assert 's.channel = 0;' in js
    assert 'if (s.edit === "channel") s.channel = 16;' in js
    assert 'if (ps && ps.edit === "channel") ps.channel = 16;' in js


def test_renderdock_led_pages_h_style():
    """RGB 目標顯示 GPIO、APA 顯示 SPI；index 跟該總線 LED 長度（600／300），
    唔係固定 16；保留 H 大字／底部呼吸＋選中 bar（冇 %）；冇點點、冇進度條。"""
    repo = Path(__file__).resolve().parents[3]
    root = repo / "web_tools" / "ui_design" / "targets" / "renderdock-glass"
    cases = (("pixel_lab_rgb", "0x3DDC97", ["GPIO 1", "GPIO 2", "GPIO 3"], "600"),
             ("pixel_lab_apa", "0xB18CFF", ["SPI0", "SPI1"], "300"))
    for page, accent, targets, length in cases:
        doc = json.loads((root / "fw" / f"{page}.json").read_text(encoding="utf-8"))
        by_id = {}
        stack = [doc["root"]]
        while stack:
            n = stack.pop()
            if n.get("id"):
                assert n["id"] not in by_id, f"{page}: id 重複 {n['id']}"
                by_id[n["id"]] = n
            stack.extend(n.get("children") or [])
        assert (by_id["lab_left_card"]["x"], by_id["lab_left_card"]["y"],
                by_id["lab_left_card"]["w"], by_id["lab_left_card"]["h"]) == (12, 42, 104, 168)
        tg = by_id["lab_targets"]
        assert (tg["x"], tg["y"], tg["w"], tg["h"]) == (4, 24, 96, 92)
        assert [c["id"] for c in tg["children"]] == [f"lab_tgt_{i}" for i in range(len(targets))]
        for i, text in enumerate(targets):
            assert by_id[f"lab_tgt_{i}_txt"]["text"] == text
            assert by_id[f"lab_tgt_{i}_txt"]["x"] == 8 and by_id[f"lab_tgt_{i}_txt"]["y"] == 6
            assert by_id[f"lab_tgt_{i}_len"]["text"] == length
            assert by_id[f"lab_tgt_{i}_len"]["x"] == 68 and by_id[f"lab_tgt_{i}_len"]["y"] == 6
            assert by_id[f"lab_tgt_{i}"]["y"] == i * 32
        assert by_id["lab_tgt_0"]["style"]["opa"] == 20
        assert by_id["lab_tgt_1"]["style"]["opa"] == 0
        assert by_id["lab_apply"]["on_press"] == "lab.commit"
        assert by_id["lab_apply_lbl"]["text"] == "套用"
        assert (by_id["lab_panel"]["x"], by_id["lab_panel"]["y"],
                by_id["lab_panel"]["w"], by_id["lab_panel"]["h"]) == (124, 42, 184, 168)
        idx = by_id["lab_index_txt"]
        assert idx["font"] == "numXL" and idx["text"] == "000"
        assert idx["align"] == "center" and (idx["dx"], idx["dy"]) == (0, -26)
        assert "lab_index_total_txt" not in by_id, "上限只喺目標 row 顯示"
        assert (by_id["idx_box"]["x"], by_id["idx_box"]["y"],
                by_id["idx_box"]["w"], by_id["idx_box"]["h"]) == (128, 64, 176, 110)
        assert "lab_dot_0" not in by_id, "16 點係 PWM channel，RGB/APA 長度唔係固定 16"
        assert "lab_pos_track" not in by_id and "lab_pos_fill" not in by_id, "進度條唔要"
        assert by_id["lab_io_txt"]["text"] == "IO —"
        assert by_id["lab_badge"]["style"]["bg"] == accent
        assert by_id["lab_breath_fill"]["style"]["bg"] == accent
        assert by_id["lab_sel_fill"]["style"]["bg"] == accent
        assert by_id["lab_breath_fill"]["w"] == 0 and by_id["lab_sel_fill"]["w"] == 0
        assert "lab_breath_pct" not in by_id and "lab_sel_pct" not in by_id
        assert by_id["breath_bar"]["w"] == 72 and by_id["sel_bar"]["w"] == 72
        assert by_id["breath_bar"]["y"] == 149 and by_id["sel_bar"]["y"] == 149

        html = (root / "pages" / f"{page}.html").read_text(encoding="utf-8")
        for token in ("目標", "套用", "選取 INDEX", "h-read", "h-num",
                      "class=\"track\"", "data-nav"):
            assert token in html, f"{page}.html 缺少 {token!r}"
        assert all(t in html for t in targets)
        assert '<span class="h-num mono">000</span>' in html
        assert "h-rail" not in html and "h-total" not in html and "pos-track" not in html
        assert html.count('class="track"') == 2
        assert html.count('<b class="on"></b>') == 0

    js = (repo / "web_tools" / "webmaster" / "static" / "js" /
          "79-lvgl.js").read_text(encoding="utf-8")
    lab_js = js[js.index("const LAB_PAGES"):js.index("function runLabAction")]
    assert "index: 0" in lab_js and "target: 0" in lab_js
    assert "LAB_TARGETS" in lab_js and "LAB_BAR_W = 72" in lab_js
    assert "len: 600" in lab_js and "len: 300" in lab_js
    assert "labStepTarget" in lab_js and "lab_pos_fill" not in lab_js
    assert "lab_dot_" not in lab_js
    assert 'id === "lab_targets"' in js
    assert "lab_index_total_txt" not in lab_js
    assert "lab_breath_pct" not in lab_js


def test_firmware_focus_navigation_clamps_at_list_edges():
    """頂端再向上、底端再向下要停住；唔可以 wrap 去另一端扮方向反轉。"""
    repo = Path(__file__).resolve().parents[3]
    src = (repo / "firmware" / "components" / "tasks" / "lvgl_task" /
           "nc_ui_spec.c").read_text(encoding="utf-8")
    start = src.index("void nc_ui_focus_next(int delta)")
    end = src.index("static const char *find_widget_id", start)
    fn = src[start:end]
    assert "% s_nnav" not in fn, "focus_next 仍然 wrap 去另一端"
    assert "if (next < 0)" in fn and "next = 0;" in fn
    assert "next = s_nnav - 1;" in fn


def test_firmware_first_focus_frame_is_laid_out_and_restored_before_draw():
    """page.back／build 第一幀：先用 layout，再以還原 focus 直接畫框（唔經 focus 0 動畫）。"""
    repo = Path(__file__).resolve().parents[3]
    src = (repo / "firmware" / "components" / "tasks" / "lvgl_task" /
           "nc_ui_spec.c").read_text(encoding="utf-8")
    bp = src[src.index("static bool build_page("):src.index("static const nc_ui_page_src_t")]
    assert bp.index("lv_obj_update_layout(lv_screen_active())") < bp.index("focus_apply();")
    assert bp.index("load_nav(page)") < bp.index("s_pending_focus >= 0") < bp.index("focus_apply();")
    assert bp.index("s_focus_no_anim = true;") < bp.index("focus_apply();")
    pb = src[src.index("bool nc_ui_page_back(void)"):src.index("const char *nc_ui_page_current(void)")]
    assert pb.index("s_pending_focus =") < pb.index("nc_ui_load_page(id)")
    assert "s_focus_no_anim" in src


def test_firmware_boot_never_publishes_lvgl_default_white_screen():
    """s_ui_delay 首次 render 只用嚟配置 draw buffer；空 screen frame 要 discard。"""
    repo = Path(__file__).resolve().parents[3]
    src = (repo / "firmware" / "components" / "tasks" / "lvgl_task" /
           "nc_lvgl_task.c").read_text(encoding="utf-8")
    assert "s_page_dirty && s_started && s_ui_pending" in src, "partial 模式冇 discard 首個空 screen"
    assert "lv_obj_set_style_bg_color(lv_screen_active(), lv_color_hex(0x000000), 0)" in src
    start = src.index("if (s_page_dirty && s_started && s_ui_pending)")
    # 2026-12-28：page ring 搬去 tft 層，producer 改用 nc_display_ring_claim_slot()
    assert start < src.index("nc_display_ring_claim_slot()", start)
    # FULL 模式的 flush_cb 也一樣，第一 frame 直接 flush_ready、唔送 job。
    flush = src[src.index("static void flush_cb("):src.index("// ── OSD")]
    assert "s_ui_pending" in flush[:flush.index("#else")]


def test_firmware_backlight_turns_on_only_after_first_successful_frame():
    """Init／黑幀期間背光 OFF；第一張正式 page submit 成功後才開 PWM。"""
    repo = Path(__file__).resolve().parents[3]
    backend = (repo / "firmware" / "components" / "tasks" / "render_task" /
               "nc_display_backend.c").read_text(encoding="utf-8")
    boot = backend[backend.index("esp_err_t nc_display_backend_boot(void)"):
                   backend.index("void nc_display_backend_teardown(void)")]
    assert "nc_tft_backlight(true)" not in boot
    helper = backend[backend.index("void nc_display_backend_first_frame_done(uint32_t seq)"):]
    assert "nc_tft_backlight(true)" in helper and "s_first_frame_shown" in helper
    step = backend[backend.index("bool nc_display_backend_step(uint32_t wait_ms)"):
                   backend.index("void nc_display_backend_first_frame_done(uint32_t seq)")]
    assert "nc_display_backend_first_frame_done(job.seq)" in step
    rt = (repo / "firmware" / "components" / "tasks" / "render_task" /
          "nc_render_task.c").read_text(encoding="utf-8")
    out = rt[rt.index("static void lcd_out_loop(void *arg)"):]
    assert "nc_display_backend_first_frame_done(page.job.seq)" in out


def test_espnow_settings_line_pairing_and_remote_mode_flow_are_wired():
    """now_setting 真 backend、outbound→ESPNOW route、remote 0x3101/0x3107/0x3105。"""
    repo = Path(__file__).resolve().parents[3]
    main_c = (repo / "firmware" / "main" / "main.c").read_text(encoding="utf-8")
    esp_c = (repo / "firmware" / "main" / "nc4_espnow.c").read_text(encoding="utf-8")
    ui_c = (repo / "firmware" / "components" / "tasks" / "lvgl_task" /
            "nc_ui_spec.c").read_text(encoding="utf-8")
    data_c = (repo / "firmware" / "components" / "tasks" / "lvgl_task" /
              "nc_ui_data.c").read_text(encoding="utf-8")
    bus_c = (repo / "firmware" / "components" / "sys" / "nc4" / "nc4_bus.c").read_text(encoding="utf-8")

    # now_setting：以前全部係 UI-only sample state，而家真叫 transport。
    for sym in ("nc4_espnow_set_enabled", "nc4_espnow_set_channel",
                "nc4_espnow_encrypt_on", "nc4_espnow_bound_count",
                "nc4_espnow_clear_peers"):
        assert sym in esp_c and sym in ui_c, f"now_setting 未接 {sym}"
    assert "nc4_espnow_set_enabled(!nc4_espnow_enabled())" in ui_c
    assert 'strcmp(key, "now.available") == 0' in data_c
    assert "nc4_espnow_ready() ? 1 : 0" in data_c
    assert "now.available" in ui_c

    # 線路配對：CP 專案 links[] 有 ESPNOW 佔位 link；outbound→ESPNOW、ESPNOW→decode0。
    sysf = json.loads((repo / "ports/project/S3/ESP32-S3-Control-Panel-F/data/config/system.json")
                      .read_text(encoding="utf-8"))
    links = sysf["nc4"]["links"]
    assert any(l.get("name") == "ESPNOW" and l.get("kind") == "espnow" for l in links)
    routes = {r["in"]: r["out"] for r in sysf["nc4"]["routes"]}
    assert routes["outbound"] == ["ESPNOW"], routes
    assert routes["ESPNOW"] == ["decode0"], routes
    assert routes["nctx"] == ["decode0"], "nctx 唔應該變成本機→外（會泄漏 HW_CTL）"
    assert "outbound_bus_setup" in main_c and "nc4_bus_set_outbound" in main_c
    assert "nc4_bus_outbound_send" in bus_c

    # remote：fetch_list 用 outbound 0x3101（唔經 USB）、fetch_details 逐個 0x3107；
    # 冇 pixel 管線嘅 CP 由 pixel_controller confirm 經 0x3105 設定遠端 mode。
    assert "nc4_bus_outbound_send(p.cid, 0x3101, &type, 1)" in ui_c
    assert "nc4_bus_outbound_send(p.cid, 0x3107, pl, 2)" in ui_c
    assert "flow_remote_set_mode" in ui_c and "nc4_bus_outbound_send(tgt, 0x3105" in ui_c
    assert "nc_mode_catalog_count()" in ui_c  # remote_mode_0/1 讀真目錄
    assert "vTaskDelay(pdMS_TO_TICKS(10))" in ui_c, "fetch_details 要節流（TX queue 4 格）"

    # espnow rx task 要 internal stack：handler 會寫 NVS／FAT（PSRAM stack 寫 flash 會 assert）。
    assert "MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT" in esp_c
    assert "esp_task_stack_is_sane_cache_disabled" in esp_c or "internal stack" in esp_c.lower()


def test_lvgl_display_loop_ms_clock_does_not_truncate_microseconds_first():
    """長時間跑（71.58 分鐘）LVGL 凍結：先 cast 32-bit µs 再 /1000 → now 歸零 → vTaskDelay 4.29e6ms。"""
    repo = Path(__file__).resolve().parents[3]
    src = (repo / "firmware" / "components" / "tasks" / "lvgl_task" /
           "nc_lvgl_task.c").read_text(encoding="utf-8")
    assert "const uint32_t now = (uint32_t)esp_timer_get_time() / 1000" not in src, "先截 32-bit µs 再做除法（71.58 分鐘 wrap）"
    dl = src[src.index("static void display_loop(void *arg)"):
             src.index("// ── 試作：synthetic full-page stress")]
    assert "const uint32_t now = tick_ms();" in dl
    # 除 49.7 日 wrap 外，再加兩道保險：wrap 對時（now 向後跳 → next=now）＋
    # 反常 due > 一個 period 一律重設，唔准 vTaskDelay 幾百萬 ms。
    assert "if (have_prev_now && (int32_t)(now - prev_now) < 0)" in dl
    assert "due > (int32_t)DISP_PERIOD_MS" in dl
    assert "vTaskDelay(pdMS_TO_TICKS(due));" in dl


def test_system_level_task_watchdog_is_owned_by_task_manager():
    """看門狗放 sys/task（所有 loop 都經 trampoline），唔係某個 display loop 自己加。"""
    repo = Path(__file__).resolve().parents[3]
    tsh = (repo / "firmware" / "components" / "sys" / "task" / "include" /
           "nc_task.h").read_text(encoding="utf-8")
    tloop = (repo / "firmware" / "components" / "sys" / "task" /
             "nc_task_loop.c").read_text(encoding="utf-8")
    assert "bool watchdog;" in tsh
    assert "esp_task_wdt_add(NULL)" in tloop
    assert "esp_task_wdt_delete(NULL)" in tloop
    beat = tloop[tloop.index("void nc_task_beat(void)"):]
    assert "esp_task_wdt_reset()" in beat
    assert "wd_subscribed" in tloop

    lvgl = (repo / "firmware" / "components" / "tasks" / "lvgl_task" /
            "nc_lvgl_task.c").read_text(encoding="utf-8")
    main = (repo / "firmware" / "main" / "main.c").read_text(encoding="utf-8")
    render = (repo / "firmware" / "components" / "tasks" / "render_task" /
              "nc_render_task.c").read_text(encoding="utf-8")
    trig = (repo / "firmware" / "components" / "tasks" / "trigger_task" /
            "nc_trigger_task.c").read_text(encoding="utf-8")
    assert lvgl.count(".watchdog = true") >= 1
    assert main.count(".watchdog = true") >= 2          # decode0/decode1
    assert render.count(".watchdog = true") >= 2        # 兩份 lcd_out（pixel／display-only）
    assert trig.count(".watchdog = true") >= 1


def test_time_wrap_audit_fixed_absolute_time_comparisons():
    """2026-12-21 時間 wrap 審計：三個絕對時間比較已改 signed/差值（同 §7.877）。"""
    repo = Path(__file__).resolve().parents[3]
    stats = (repo / "firmware" / "components" / "tasks" / "pixel_effect_task" /
             "nc_px_pipe_stats.c").read_text(encoding="utf-8")
    net = (repo / "firmware" / "components" / "bus" / "bus_net" /
           "nc_net_lines.c").read_text(encoding="utf-8")
    paint = (repo / "firmware" / "components" / "tasks" / "pixel_paint_task" /
             "nc_px_paint_task.c").read_text(encoding="utf-8")
    assert "(int32_t)((uint32_t)(esp_timer_get_time() / 1000) - s_burn_until_us) >= 0" in stats
    assert "(TickType_t)(xTaskGetTickCount() - start) < timeout_ticks" in net
    assert "int32_t lat_d = (int32_t)(t_now_us - s_eff_frame.t_pub_us)" in paint


def test_task_json_watchdog_field_overrides_loop_default():
    """tasks.json 的 per-task `watchdog` 可改：有寫跟 config，冇寫跟 loop 固件預設。"""
    repo = Path(__file__).resolve().parents[3]
    cfg_types = (repo / "firmware" / "components" / "sys" / "config" /
                 "include" / "nc_cfg_types.h").read_text(encoding="utf-8")
    cfg_load = (repo / "firmware" / "components" / "sys" / "config" /
                "nc_cfg_load.c").read_text(encoding="utf-8")
    task_c = (repo / "firmware" / "components" / "sys" / "task" /
              "nc_task.c").read_text(encoding="utf-8")
    tloop = (repo / "firmware" / "components" / "sys" / "task" /
             "nc_task_loop.c").read_text(encoding="utf-8")
    assert "bool   has_watchdog;" in cfg_types and "bool   watchdog;" in cfg_types
    assert 'item(it, "watchdog")' in cfg_load
    assert "s->cfg_watchdog_seen = t->has_watchdog;" in task_c
    assert "rt->watchdog = s->cfg_watchdog_seen" in task_c
    assert "NC_TASK_SYSTEM ? d->watchdog : false" in task_c
    assert "if (rt->watchdog) {" in tloop
    assert '\\"watchdog\\": false' in task_c       # append_missing_to_cfg new entry
    tj = (repo / "ports" / "project" / "S3" / "ESP32-S3-Control-Panel-F" /
          "data" / "config" / "tasks.json").read_text(encoding="utf-8")
    assert '"watchdog": true' in tj

    # Every task entry in every project tasks.json now carries the bool, default false
    # (except the two CP core flags explicitly true). 14 default projects after the
    # 2026-12-22 cleanup; assert the current set so deleting presets can't silently
    # shrink what this contract covers.
    import json as _json
    files = list((repo / "ports" / "project").glob("*/*/data/config/tasks.json"))
    assert len(files) == 14
    n_false = 0
    for fp in files:
        d = _json.loads(fp.read_text(encoding="utf-8"))
        for t in d.get("tasks", []):
            assert isinstance(t.get("watchdog"), bool), (fp, t.get("name"))
            if t["watchdog"] is False:
                n_false += 1
    assert n_false > 0


def test_nce_effect_auto_load_prio_and_mailbox_reload_are_wired():
    """2026-12-21 NCE 修尾：效果器 load 前要 merge_cfg（否則 e->prio=0 → 全部 .nce
    被 nc_mod_load_cfg 的 prio<1 檢查拒收 → loaded=0），paint 見到 mailbox 0→N 要
    自動 reload layout（否則開機 layout 用 nv=0 skip_prog → 永遠 fallback）。"""
    repo = Path(__file__).resolve().parents[3]
    boot = (repo / "firmware" / "components" / "sys" / "ncm_boot" /
            "nc_ncm_boot.c").read_text(encoding="utf-8")
    fn = boot[boot.index("static void ncm_effect_load(void)"):]
    fn = fn[:fn.index("// 效果器每圈叫")]
    assert "nc_mod_merge_cfg(sc);" in fn
    assert fn.index("nc_mod_merge_cfg(sc);") < fn.index("nc_mod_load_all(sc)")

    paint = (repo / "firmware" / "components" / "tasks" / "pixel_paint_task" /
             "nc_px_paint_task.c").read_text(encoding="utf-8")
    assert '#include "nc_px_nce.h"' in paint
    assert "static uint32_t s_nce_bytes_seen;" in paint
    assert "if (nce_bytes != s_nce_bytes_seen) {" in paint
    assert "s_nce_bytes_seen = nc_px_nce_bytes();" in paint
    loop = paint[paint.index("static void content_loop(void *arg)"):]
    assert loop.index("nce_bytes != s_nce_bytes_seen") < loop.index("nc_content_take_request(&req)")
