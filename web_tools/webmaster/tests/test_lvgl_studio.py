"""LVGL Studio API：讀設計、字型、設計版本儲存、真機 HW_CTL 直送。"""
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
    assert zh.status_code == 200 and len(zh.content) > 1000
    assert icon.status_code == 200 and len(icon.content) > 1000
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
    """LVGL 係 SPA 內的一個 view（rail 按鈕＋section＋獨立 JS 模組），唔再係 iframe。"""
    static = Path(__file__).resolve().parents[1] / "static"
    index = (static / "index.html").read_text(encoding="utf-8")
    assert 'data-view="lvgl"' in index
    assert 'id="lvglScreen"' in index                 # 模擬器 canvas 喺 view 內
    assert "/static/js/79-lvgl.js" in index           # view 模組由外殼載入
    assert "/static/js/78-lvfont.js" in index         # 真機 .bin 字型庫
    assert "<iframe" not in index                     # 唔再係縫一個獨立頁
    assert not (static / "lvgl").exists()             # 舊 static/lvgl/ 已刪，避免兩套 UI
