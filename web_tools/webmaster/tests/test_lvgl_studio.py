"""LVGL Studio API：讀設計、字型、設計版本儲存、真機 HW_CTL 直送。"""
import json
import sys
from pathlib import Path

import pytest
from fastapi.testclient import TestClient

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import server  # noqa: E402


@pytest.fixture()
def lvgl_client(workdir, monkeypatch):
    """用臨時 variants dir，避免測試寫入 repo 的 ui_design/。"""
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
    # zh_s＝12 px 細字（zh_hant_12，221 字）：JS canvas 同真 LVGL 都要用同一份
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
    """設計目標（HTML 設計稿）API：用臨時 targets dir，避免寫 repo 的 ui_design/。"""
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
                "_sim_debug", "_sim_font_info", "FS_createDataFile", "FS_createPath",
                "FS_unlink", "ccall", "UTF8ToString"):
        assert sym in js, f"wasm js 缺少 {sym}"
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
    root = server.REPO_ROOT / "ui_design" / "targets" / "renderdock-glass"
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
