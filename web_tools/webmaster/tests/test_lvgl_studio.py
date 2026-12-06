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
