"""`/api/build`、`/api/build/info`、`/api/build/artifact` 的測試（**唔會真 build**）。

真的 IDF build 要好幾分鐘＋工具鏈，測試全部 mock `subprocess.run`，只驗：
1. command 組裝：`sys.executable`、cwd=repo 根、`--project/--tests/--fresh` 次序、
   **冇 shell=True**、timeout=600、env 帶 `IDF_PATH`（同 `PYTHONUTF8`）；
2. 輸出解析：`lines`／`artifact`（由 make.py 印的「產物 …」）／`size`／`elapsed`；
3. 失敗／timeout 都係 HTTP 200 + ok:false（唔會 500），artifact 留空；
4. `/api/build/info` 由 WebMaster 自己的 ports 副本（web_catalog）讀 boards/projects；
5. artifact endpoint 只准 `repo/artifacts/*.bin` 或 WebMaster `builds/*.bin`（path traversal／非 .bin 要拒絕）；
   燒錄來源清單只掃 WebMaster 自己嘅 `web_tools/webmaster/builds/`（唔列主程式 artifacts/）。
"""
import json
import os
import subprocess
import sys
from pathlib import Path

import pytest
from fastapi.testclient import TestClient

import server

BOARD = "ESP32-S3-Matrix"
PROJECT = "ESP32-S3-Matrix-Show"


def _write(path: Path, data: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(data, encoding="utf-8")


@pytest.fixture()
def fake_repo(workdir, monkeypatch):
    """假 repo：make.py ＋ ports/hardware ＋ ports/project ＋ 一個假 IDF。"""
    root = workdir / "repo"
    _write(root / "make.py", "#!/usr/bin/env python3\nprint('fake make.py')\n")
    _write(root / "ports/hardware/S3/ESP32-S3-Matrix/board.json",
           json.dumps({"name": BOARD, "chip": "esp32s3"}))
    _write(root / "ports/hardware/P4/ESP32-P4-ETH/board.json",
           json.dumps({"name": "ESP32-P4-ETH", "chip": "esp32p4"}))
    _write(root / "ports/project/S3/ESP32-S3-Matrix/project.json",
           json.dumps({"name": BOARD, "hardware": "S3/ESP32-S3-Matrix",
                       "default": True, "seed": ["hardware"]}))
    _write(root / "ports/project/S3/ESP32-S3-Matrix/data/config/system.json",
           json.dumps({"name": "fake-system", "n": 1}))
    _write(root / "ports/project/S3/ESP32-S3-Matrix-Show/project.json",
           json.dumps({"name": PROJECT, "hardware": "S3/ESP32-S3-Matrix"}))
    # 中央工具選項來源＝網頁自己嘅 ports 副本（每 test 用獨立 catalog，synced from fake repo ports）。
    cat_base = workdir / "catalog"
    monkeypatch.setattr(server.web_catalog, "PORTS_DIR", cat_base / "ports")
    monkeypatch.setattr(server.web_catalog, "META_PATH", cat_base / "meta.json")
    server.web_catalog.sync_from_ports(source_ports=root / "ports")
    idf = workdir / "fake-idf"
    (idf / "tools").mkdir(parents=True)
    (idf / "tools" / "idf.py").write_text("# fake idf.py\n", encoding="utf-8")
    monkeypatch.setattr(server, "REPO_ROOT", root)
    monkeypatch.setattr(server, "_resolve_build_idf", lambda: (idf, "test"))
    # Windows 本機 backend 的「真係行得通」檢查喺測試入面用 fake；WSL 一律話冇，
    # 免得測試受主機有冇安裝／用唔用到 WSL 影響。
    monkeypatch.setattr(server.env, "native_build_ready", lambda _idf: (True, "test"))
    monkeypatch.setattr(server.wsl_env, "probe", lambda force=False, win_repo=None: {
        "supported": os.name == "nt", "exe": None, "distros": [],
        "usable": False, "error": "test: 冇 WSL", "checkedAt": 0,
    })
    return {"root": root, "idf": idf}


class FakeProc:
    def __init__(self, returncode: int = 0, stdout: str = ""):
        self.returncode = returncode
        self.stdout = stdout


@pytest.fixture()
def client(workdir, fake_repo):
    app = server.create_app(sim_root=workdir / "fs")
    with TestClient(app) as c:
        yield c


def _mock_run(monkeypatch, calls, *, returncode=0, stdout="", before=None):
    def fake_run(cmd, **kwargs):
        calls.append((cmd, kwargs))
        if before is not None:
            before()
        return FakeProc(returncode, stdout)
    monkeypatch.setattr(server.subprocess, "run", fake_run)


# ── info ───────────────────────────────────────────────

def test_build_info_lists_boards_and_projects(client, fake_repo):
    r = client.get("/api/build/info")
    assert r.status_code == 200, r.text
    data = r.json()["data"]
    assert data["repo"] == str(fake_repo["root"])
    assert data["makePyExists"] is True
    assert data["python"] == sys.executable
    assert data["timeout"] == 600
    assert data["idfPath"] == str(fake_repo["idf"])
    assert data["canBuild"] is True
    boards = {b["name"]: b for b in data["boards"]}
    assert set(boards) == {BOARD, "ESP32-P4-ETH"}
    matrix = boards[BOARD]
    assert matrix["chip"] == "esp32s3"
    names = [p["name"] for p in matrix["projects"]]
    assert names == [BOARD, PROJECT]          # default（同名）排最前
    assert matrix["projects"][0]["default"] is True
    assert PROJECT in data["projects"]
    assert data["lastBuild"] is None


def test_build_info_without_make_py(workdir, monkeypatch):
    empty = workdir / "empty-repo"
    empty.mkdir()
    monkeypatch.setattr(server, "REPO_ROOT", empty)
    monkeypatch.setattr(server, "_resolve_build_idf", lambda: (None, ""))
    no_cat = workdir / "no-catalog"
    monkeypatch.setattr(server.web_catalog, "PORTS_DIR", no_cat / "ports")
    monkeypatch.setattr(server.web_catalog, "META_PATH", no_cat / "meta.json")
    app = server.create_app(sim_root=workdir / "fs2")
    with TestClient(app) as c:
        data = c.get("/api/build/info").json()["data"]
    assert data["makePyExists"] is False
    assert data["idfPath"] is None
    assert data["canBuild"] is False
    assert data["boards"] == [] and data["projects"] == []


def test_build_catalog_isolated_from_repo_ports_until_sync(client, fake_repo):
    """選項來自網頁副本：主程式 ports 加新 board 唔會自動影響 WebMaster；要 confirm sync。"""
    data = client.get("/api/build/info").json()["data"]
    cat = data["catalog"]
    assert cat["exists"] is True
    assert cat["boardCount"] == 2 and cat["projectCount"] == 2
    assert cat["sourceChanged"] is False
    full = client.get("/api/build/catalog").json()["data"]
    assert sorted(b["name"] for b in full["boards"]) == sorted([BOARD, "ESP32-P4-ETH"])

    root = fake_repo["root"]
    _write(root / "ports/hardware/S3/ESP32-S3-New/board.json",
           json.dumps({"name": "ESP32-S3-New", "chip": "esp32s3"}))
    _write(root / "ports/project/S3/ESP32-S3-New/project.json",
           json.dumps({"name": "ESP32-S3-New", "hardware": "S3/ESP32-S3-New"}))
    info = client.get("/api/build/info").json()["data"]
    assert "ESP32-S3-New" not in [b["name"] for b in info["boards"]]
    assert info["catalog"]["sourceChanged"] is True

    bad = client.post("/api/build/catalog/sync", json={})
    assert bad.status_code == 400
    assert "confirm" in bad.json()["detail"]
    ok = client.post("/api/build/catalog/sync", json={"confirm": True})
    assert ok.status_code == 200, ok.text
    assert ok.json()["data"]["boards"] == 3
    info2 = client.get("/api/build/info").json()["data"]
    assert "ESP32-S3-New" in [b["name"] for b in info2["boards"]]
    assert info2["catalog"]["sourceChanged"] is False


def test_catalog_project_edit_create_and_file_isolation(client, fake_repo):
    """Project 細節設定／新增 project／改 config 檔：只寫網頁副本，主程式 ports 唔變。"""
    root = fake_repo["root"]
    q = {"board": BOARD}
    r = client.get("/api/build/catalog/project", params=q)
    assert r.status_code == 200, r.text
    d = r.json()["data"]
    assert d["project"] == BOARD and d["isDefault"] is True
    assert "data/config/system.json" in d["editableFiles"]
    assert "project.json" not in d["editableFiles"]

    # 改 project.json flags：tft／lvgl／player／pixel／wifi；seed 自動跟 data/config
    save = client.post("/api/build/catalog/project/save", json={
        "board": BOARD, "project": BOARD,
        "patch": {"tft": True, "lvgl": True, "player": True,
                  "pixel": True, "wifi": False}})
    assert save.status_code == 200, save.text
    pj = save.json()["data"]["projectJson"]
    assert (pj["tft"] is True and pj["lvgl"] is True and pj["player"] is True
            and pj["pixel"] is True and pj["wifi"] is False and "display" not in pj)
    # 前端唔再送 seed；server 由實際 data/config 推導（fake project 只有 system.json）
    assert pj["seed"] == ["system"]
    seed_bad = client.post("/api/build/catalog/project/save", json={
        "board": BOARD, "project": BOARD,
        "patch": {"seed": ["hardware", "system"]}})
    assert seed_bad.status_code == 400, seed_bad.text
    # lvgl／player 要 tft；單獨開 lvgl 而 tft=false → 400（唔准靜默 build 唔到）
    dep_bad = client.post("/api/build/catalog/project/save", json={
        "board": BOARD, "project": BOARD,
        "patch": {"tft": False, "lvgl": True, "player": False}})
    assert dep_bad.status_code == 400, dep_bad.text
    assert "tft" in dep_bad.json()["detail"]
    dep_bad2 = client.post("/api/build/catalog/project/save", json={
        "board": BOARD, "project": BOARD,
        "patch": {"tft": False, "lvgl": False, "player": True}})
    assert dep_bad2.status_code == 400 and "tft" in dep_bad2.json()["detail"]
    # 舊 display 欄位仍接受：map 去 tft+lvgl
    legacy = client.post("/api/build/catalog/project/save", json={
        "board": BOARD, "project": BOARD,
        "patch": {"display": False, "player": False}})
    assert legacy.status_code == 200, legacy.text
    lpj = legacy.json()["data"]["projectJson"]
    assert (lpj["tft"] is False and lpj["lvgl"] is False
            and lpj["player"] is False and "display" not in lpj)
    # 還原 tft／lvgl／player 為 true（保持下面 project/new template 用）
    again = client.post("/api/build/catalog/project/save", json={
        "board": BOARD, "project": BOARD,
        "patch": {"tft": True, "lvgl": True, "player": True}})
    assert again.status_code == 200, again.text
    # 主程式 ports 的 project.json 冇被改（隔離）
    main_pj = json.loads((root / "ports/project/S3/ESP32-S3-Matrix/project.json")
                         .read_text(encoding="utf-8"))
    assert "tft" not in main_pj and "pixel" not in main_pj
    bad = client.post("/api/build/catalog/project/save", json={
        "board": BOARD, "project": BOARD, "patch": {"name": "Hacked"}})
    assert bad.status_code == 400

    # 改細節 config 檔（只准 web 副本）
    getf = client.get("/api/build/catalog/project/file", params={
        "board": BOARD, "project": BOARD, "path": "data/config/system.json"})
    assert getf.status_code == 200
    assert json.loads(getf.json()["data"]["content"])["n"] == 1
    wf = client.post("/api/build/catalog/project/file", json={
        "board": BOARD, "project": BOARD, "path": "data/config/system.json",
        "content": json.dumps({"name": "edited", "n": 2})})
    assert wf.status_code == 200, wf.text
    getf2 = client.get("/api/build/catalog/project/file", params={
        "board": BOARD, "project": BOARD, "path": "data/config/system.json"})
    assert json.loads(getf2.json()["data"]["content"]) == {"name": "edited", "n": 2}
    assert json.loads((root / "ports/project/S3/ESP32-S3-Matrix/data/config/system.json")
                      .read_text(encoding="utf-8"))["n"] == 1
    inv = client.post("/api/build/catalog/project/file", json={
        "board": BOARD, "project": BOARD, "path": "data/config/system.json",
        "content": "{not json"})
    assert inv.status_code == 400
    trav = client.get("/api/build/catalog/project/file", params={
        "board": BOARD, "project": BOARD, "path": "../ESP32-S3-Matrix-Show/project.json"})
    assert trav.status_code == 400

    # 新增 project（由預設 project copy）；要 confirm；只出現在 web 副本
    no_confirm = client.post("/api/build/catalog/project/new", json={
        "board": BOARD, "name": "My-Demo", "template": BOARD})
    assert no_confirm.status_code == 400
    newr = client.post("/api/build/catalog/project/new", json={
        "board": BOARD, "name": "My-Demo", "template": BOARD, "confirm": True,
        "fields": {"tft": True, "lvgl": True, "player": True,
                   "pixel": False, "wifi": True}})
    assert newr.status_code == 200, newr.text
    newd = newr.json()["data"]
    assert newd["project"] == "My-Demo" and newd["isDefault"] is False
    assert newd["projectJson"]["name"] == "My-Demo"
    assert newd["projectJson"]["hardware"] == "S3/ESP32-S3-Matrix"
    assert (newd["projectJson"]["tft"] is True and newd["projectJson"]["lvgl"] is True
            and newd["projectJson"]["player"] is True)
    assert "data/config/system.json" in newd["files"]
    info = client.get("/api/build/info").json()["data"]
    b = next(x for x in info["boards"] if x["name"] == BOARD)
    assert "My-Demo" in [p["name"] for p in b["projects"]]
    assert "My-Demo" in info["projects"]
    assert not (root / "ports/project/S3/My-Demo").exists()
    assert (root / "ports/project/S3/ESP32-S3-Matrix/project.json").is_file()


def test_catalog_project_write_blocked_while_build_running(client):
    job = client.app.state.esp.build_job
    job.running = True
    try:
        r = client.post("/api/build/catalog/project/save", json={
            "board": BOARD, "project": BOARD, "patch": {"tft": False}})
        assert r.status_code == 409
    finally:
        job.running = False


def test_catalog_structured_config_validation_api(client, fake_repo):
    """結構化 config（tasks／network／hardware）經既有 project/file API 寫入：
    壞值 400 且唔改檔；合法寫入回 warnings（server 對齊 firmware parser 驗證）。"""
    root = fake_repo["root"]
    cfg = root / "ports/project/S3/ESP32-S3-Matrix/data/config"
    cfg.mkdir(parents=True, exist_ok=True)
    (cfg / "tasks.json").write_text(json.dumps({
        "version": 1,
        "tasks": [
            {"name": "render_task", "level": 4, "affinity": [0, 1],
             "prio": 6, "watchdog": False},
        ],
    }), encoding="utf-8")
    (cfg / "network.json").write_text(json.dumps({
        "version": 1,
        "wifi": {"enable": 0, "ssid": "", "ssid_pw": "", "timeout_s": 60, "mode": "sta"},
    }), encoding="utf-8")
    (cfg / "hardware.json").write_text(json.dumps({
        "version": 1,
        "I2C": {"enable": 1, "list": [{"freq": 400000, "GPIO": {"scl": 12, "sda": 11}}]},
    }), encoding="utf-8")
    assert client.post("/api/build/catalog/sync", json={"confirm": True}).status_code == 200
    q = {"board": BOARD, "project": BOARD}

    def get_file(path):
        r = client.get("/api/build/catalog/project/file",
                       params={**q, "path": path})
        assert r.status_code == 200, r.text
        return json.loads(r.json()["data"]["content"])

    def save_file(path, obj):
        return client.post("/api/build/catalog/project/file", json={
            **q, "path": path, "content": json.dumps(obj),
        })

    # tasks：非法 affinity → 400；檔案保持原狀
    bad_tasks = {
        "version": 1,
        "tasks": [{"name": "render_task", "level": 4, "affinity": [1, 1]}],
    }
    r = save_file("data/config/tasks.json", bad_tasks)
    assert r.status_code == 400 and "affinity" in r.json()["detail"]
    assert get_file("data/config/tasks.json")["tasks"][0]["affinity"] == [0, 1]
    # tasks：合法；只 1 條標準 task → warnings 提未列標準 task
    r = save_file("data/config/tasks.json", {
        "version": 1,
        "tasks": [{"name": "render_task", "level": -2, "affinity": [0, 0],
                   "prio": 6, "watchdog": True}],
    })
    assert r.status_code == 200, r.text
    d = r.json()["data"]
    assert d["path"] == "data/config/tasks.json" and d["size"] > 0
    assert any("未列標準 task" in w for w in d["warnings"])
    assert get_file("data/config/tasks.json")["tasks"][0]["level"] == -2
    # 主程式 ports 未被改
    main_tasks = json.loads((cfg / "tasks.json").read_text(encoding="utf-8"))
    assert main_tasks["tasks"][0]["level"] == 4

    # network：ssid 太長 → 400；合法 enable=1 但 project.json wifi=false → warning
    r = save_file("data/config/network.json", {
        "version": 1,
        "wifi": {"enable": 1, "ssid": "x" * 33, "ssid_pw": "12345678",
                 "timeout_s": 30, "mode": "sta"},
    })
    assert r.status_code == 400 and "ssid" in r.json()["detail"]
    r = save_file("data/config/network.json", {
        "version": 1,
        "wifi": {"enable": 1, "ssid": "lab-ap", "ssid_pw": "12345678",
                 "timeout_s": 30, "mode": "sta"},
    })
    assert r.status_code == 200, r.text
    assert any("project.json wifi=false" in w for w in r.json()["data"]["warnings"])
    nw = get_file("data/config/network.json")
    assert nw["wifi"]["enable"] == 1 and nw["wifi"]["ssid"] == "lab-ap"

    # hardware：GPIO 99 超出範圍 → 400；合法寫入
    r = save_file("data/config/hardware.json", {
        "version": 1,
        "I2C": {"enable": 1, "list": [{"freq": 400000, "GPIO": {"scl": 99, "sda": 11}}]},
    })
    assert r.status_code == 400 and "GPIO" in r.json()["detail"]
    r = save_file("data/config/hardware.json", {
        "version": 1,
        "I2C": {"enable": 1, "list": [{"freq": 400000, "GPIO": {"scl": 12, "sda": 11}}]},
        "USB": {"enable": 1, "list": []},
    })
    assert r.status_code == 200, r.text
    assert any("USB" in w and "未型別化" in w for w in r.json()["data"]["warnings"])
    hw = get_file("data/config/hardware.json")
    assert hw["I2C"]["list"][0]["GPIO"]["scl"] == 12 and hw["USB"]["enable"] == 1


WEB_BUILDS = "web_tools/webmaster/builds"


def test_build_artifacts_lists_only_webmaster_builds_dir(client, fake_repo):
    """燒錄來源清單只掃 WebMaster 自己的 builds/；主程式 artifacts/ 嘅 CLI build 唔會入。"""
    root = fake_repo["root"]
    art = root / "web_tools" / "webmaster" / "builds"
    art.mkdir(parents=True, exist_ok=True)

    def add(directory, bin_name: str, board_meta: str, built_at: str, mtime: float) -> None:
        bp = directory / bin_name
        bp.parent.mkdir(parents=True, exist_ok=True)
        bp.write_bytes(b"\x00" * 16)
        os.utime(bp, (mtime, mtime))
        meta = {
            "board": board_meta, "file": bin_name, "size": 16,
            "built_at": built_at, "chip": "esp32s3", "sha256": "abc",
        }
        (directory / bin_name.replace(".bin", ".json")).write_text(
            json.dumps(meta), encoding="utf-8")

    add(art, f"{BOARD}.bin", BOARD, "2026-12-24T10:00:00", 1_800_000_200)
    add(art, f"{BOARD}_2026_12_23_10_00_00.bin", BOARD, "2026-12-23T10:00:00", 1_800_000_100)
    add(art, f"{BOARD}__{PROJECT}.bin", f"{BOARD}__{PROJECT}", "2026-12-24T09:00:00", 1_800_000_150)
    # 主程式 artifacts/（CLI make.py build）有一顆，但唔屬於 WebMaster 映像庫
    add(root / "artifacts", f"{BOARD}_cli.bin", BOARD, "2026-12-24T11:00:00", 1_800_000_300)

    r = client.get("/api/build/artifacts", params={"board": BOARD})
    assert r.status_code == 200, r.text
    d = r.json()["data"]
    assert d["board"] == BOARD and d["project"] == BOARD
    assert d["outputName"] == BOARD
    names = [i["name"] for i in d["items"]]
    assert names == [f"{BOARD}.bin", f"{BOARD}_2026_12_23_10_00_00.bin"]
    assert d["items"][0]["latest"] is True and d["items"][0]["size"] == 16
    assert d["items"][0]["path"] == f"{WEB_BUILDS}/{BOARD}.bin"
    assert f"{BOARD}_cli.bin" not in names

    r2 = client.get("/api/build/artifacts", params={"board": BOARD, "project": PROJECT})
    assert r2.status_code == 200
    d2 = r2.json()["data"]
    assert d2["outputName"] == f"{BOARD}__{PROJECT}"
    assert [i["name"] for i in d2["items"]] == [f"{BOARD}__{PROJECT}.bin"]
    assert client.get("/api/build/artifacts").status_code == 400
    assert client.get("/api/build/artifacts", params={"board": "No-Such"}).status_code == 400


def test_webmaster_build_enters_artifact_list_cli_build_does_not(
        client, fake_repo, monkeypatch):
    """WebMaster build（NC_ARTIFACTS_DIR）入自己 builds/ → 清單見到；CLI 的 artifacts/ 唔見。"""
    root = fake_repo["root"]
    builds = root / WEB_BUILDS
    calls = []

    def create_artifact():
        art = builds / f"{BOARD}.bin"
        art.parent.mkdir(parents=True, exist_ok=True)
        art.write_bytes(b"\x00" * 7)
        art.with_suffix(".json").write_text(json.dumps({
            "board": BOARD, "file": f"{BOARD}.bin", "chip": "esp32s3", "size": 7,
        }), encoding="utf-8")

    stdout = (
        "✔ 建置完成  ESP32-S3-Matrix  (12s)\n"
        f"  產物    {WEB_BUILDS}/{BOARD}.bin，+12 B vs 上一顆\n"
    )
    _mock_run(monkeypatch, calls, stdout=stdout, before=create_artifact)
    r = client.post("/api/build", json={"board": BOARD})
    assert r.status_code == 200 and r.json()["ok"] is True
    assert r.json()["artifact"] == f"{WEB_BUILDS}/{BOARD}.bin"
    # build 子進程用 web 自有映像庫／build dir env
    env = calls[0][1]["env"]
    assert env["NC_ARTIFACTS_DIR"] == str(builds)
    assert env["NC_BUILD_ROOT"] == str(builds / "build")

    items = client.get("/api/build/artifacts", params={"board": BOARD}).json()["data"]["items"]
    assert [i["name"] for i in items] == [f"{BOARD}.bin"]
    # 主程式 CLI build 直接寫 artifacts/：有 .bin＋sidecar，但唔入 WebMaster 清單
    cli_bin = root / "artifacts" / f"{BOARD}_cli.bin"
    cli_bin.parent.mkdir(parents=True, exist_ok=True)
    cli_bin.write_bytes(b"\x01" * 8)
    cli_bin.with_suffix(".json").write_text(json.dumps({
        "board": BOARD, "file": cli_bin.name, "chip": "esp32s3", "size": 8,
    }), encoding="utf-8")
    items2 = client.get("/api/build/artifacts", params={"board": BOARD}).json()["data"]["items"]
    assert [i["name"] for i in items2] == [f"{BOARD}.bin"]


def test_catalog_board_new_clones_board_default_project(client, fake_repo):
    """建立固件模式：新增版型由 template copy 入 web 副本，連一個 default project。"""
    root = fake_repo["root"]
    no_confirm = client.post("/api/build/catalog/board/new", json={
        "template": BOARD, "name": "ESP32-S3-MyBoard"})
    assert no_confirm.status_code == 400
    r = client.post("/api/build/catalog/board/new", json={
        "template": BOARD, "name": "ESP32-S3-MyBoard", "confirm": True})
    assert r.status_code == 200, r.text
    d = r.json()["data"]
    assert d["board"]["name"] == "ESP32-S3-MyBoard"
    assert d["board"]["dir"] == "S3/ESP32-S3-MyBoard"
    assert d["project"] == "ESP32-S3-MyBoard"

    info = client.get("/api/build/info").json()["data"]
    nb = next(b for b in info["boards"] if b["name"] == "ESP32-S3-MyBoard")
    assert nb["chip"] == "esp32s3"
    assert [p["name"] for p in nb["projects"]] == ["ESP32-S3-MyBoard"]
    assert info["catalog"]["boardCount"] == 3
    assert info["catalog"]["projectCount"] == 3
    # 新版型 default project 可以照 project 細節 editor 讀／改
    pg = client.get("/api/build/catalog/project", params={"board": "ESP32-S3-MyBoard"})
    assert pg.status_code == 200
    assert pg.json()["data"]["project"] == "ESP32-S3-MyBoard"
    assert "data/config/system.json" in pg.json()["data"]["files"]
    # 主程式 ports 冇被改
    assert not (root / "ports/hardware/S3/ESP32-S3-MyBoard").exists()
    assert not (root / "ports/project/S3/ESP32-S3-MyBoard").exists()
    # 命名要 chip prefix、重複要拒
    assert client.post("/api/build/catalog/board/new", json={
        "template": BOARD, "name": "MyBoard", "confirm": True}).status_code == 400
    assert client.post("/api/build/catalog/board/new", json={
        "template": BOARD, "name": "ESP32-S3-MyBoard", "confirm": True}).status_code == 400


# ── POST /api/build ────────────────────────────────────

def test_build_runs_make_py_without_shell(client, fake_repo, monkeypatch):
    calls = []

    def create_artifact():
        art = fake_repo["root"] / "artifacts" / f"{BOARD}.bin"
        art.parent.mkdir(parents=True, exist_ok=True)
        art.write_bytes(b"\x00" * 321)
        (art.with_suffix(".json")).write_text(
            json.dumps({"chip": "esp32s3"}), encoding="utf-8")

    stdout = (
        "→ 建置 ESP32-S3-Matrix（esp32s3，IDF v6.1）\n"
        "✔ 建置完成  ESP32-S3-Matrix  (12s)\n"
        "  image   511.3 KiB  (0x7fdc0)\n"
        f"  產物    artifacts/{BOARD}.bin，+12 B vs 上一顆\n"
    )
    _mock_run(monkeypatch, calls, stdout=stdout, before=create_artifact)

    r = client.post("/api/build", json={
        "board": BOARD, "project": PROJECT, "tests": True, "fresh": True})
    assert r.status_code == 200, r.text
    body = r.json()
    assert body["ok"] is True
    assert body["returncode"] == 0
    assert body["timeout"] is False
    assert body["artifact"] == f"artifacts/{BOARD}.bin"
    assert body["size"] == 321
    assert body["chip"] == "esp32s3"
    assert body["elapsed"] >= 0
    assert body["lines"] == stdout.splitlines()
    assert body["cmd"] == [sys.executable, str(fake_repo["root"] / "make.py"),
                           "build", BOARD, "--project", PROJECT,
                           "--tests", "--fresh"]

    assert len(calls) == 1
    cmd, kwargs = calls[0]
    assert cmd == body["cmd"]
    assert kwargs["cwd"] == str(fake_repo["root"])
    assert kwargs["timeout"] == 600
    assert "shell" not in kwargs or kwargs["shell"] is False
    # stdout/stderr 一齊 capture（stderr 併入 stdout，保留次序）
    assert kwargs["stdout"] == subprocess.PIPE
    assert kwargs["stderr"] == subprocess.STDOUT
    assert kwargs["env"]["IDF_PATH"] == str(fake_repo["idf"])
    assert kwargs["env"]["PYTHONUTF8"] == "1"
    # build 用網頁自己的 ports 副本，唔讀主程式 ports/
    assert kwargs["env"]["NC_PORTS_ROOT"] == str(server.web_catalog.PORTS_DIR)

    # 結果記入 app.state，info 帶得到
    assert client.app.state.esp.last_build["artifact"] == f"artifacts/{BOARD}.bin"
    info = client.get("/api/build/info").json()["data"]
    assert info["lastBuild"]["ok"] is True
    # build 子進程用 WebMaster 自己嘅映像庫／build dir（唔寫主程式 artifacts/）
    builds = fake_repo["root"] / "web_tools" / "webmaster" / "builds"
    assert kwargs["env"]["NC_ARTIFACTS_DIR"] == str(builds)
    assert kwargs["env"]["NC_BUILD_ROOT"] == str(builds / "build")


def test_build_board_query_alias(client, fake_repo, monkeypatch):
    calls = []
    _mock_run(monkeypatch, calls, stdout="✔ 建置完成\n")
    r = client.post("/api/build", json={"board_query": "S3/ESP32-S3-Matrix"})
    assert r.status_code == 200, r.text
    cmd = calls[0][0]
    assert cmd[2:] == ["build", "S3/ESP32-S3-Matrix"]
    assert "--project" not in cmd
    assert r.json()["project"] is None


def test_build_failure_keeps_lines_and_no_artifact(client, fake_repo, monkeypatch):
    calls = []
    stdout = "→ 建置 ESP32-S3-Matrix\n✘ 建置失敗（3s）\n  error: something broke\n"
    _mock_run(monkeypatch, calls, returncode=2, stdout=stdout)
    r = client.post("/api/build", json={"board": BOARD})
    assert r.status_code == 200, r.text
    body = r.json()
    assert body["ok"] is False
    assert body["returncode"] == 2
    assert body["artifact"] is None and body["size"] == 0
    assert any("error: something broke" in line for line in body["lines"])


def test_build_timeout_reports_partial_output(client, fake_repo, monkeypatch):
    def fake_run(cmd, **kwargs):
        raise subprocess.TimeoutExpired(cmd, 600, output="partial line\n")

    monkeypatch.setattr(server.subprocess, "run", fake_run)
    r = client.post("/api/build", json={"board": BOARD})
    assert r.status_code == 200, r.text
    body = r.json()
    assert body["ok"] is False
    assert body["timeout"] is True
    assert body["returncode"] == -1
    joined = "\n".join(body["lines"])
    assert "partial line" in joined
    assert "600s" in joined


def test_build_missing_make_py(workdir, monkeypatch):
    empty = workdir / "empty-repo2"
    empty.mkdir()
    monkeypatch.setattr(server, "REPO_ROOT", empty)
    app = server.create_app(sim_root=workdir / "fs3")
    with TestClient(app) as c:
        r = c.post("/api/build", json={"board": BOARD})
    assert r.status_code == 400
    assert "make.py" in str(r.json()["detail"])


def test_build_requires_board_and_rejects_bad_chars(client):
    assert client.post("/api/build", json={}).status_code == 400
    bad = client.post("/api/build", json={"board": "-rf /"})
    assert bad.status_code == 400
    assert "格式" in str(bad.json()["detail"])


def test_build_already_running_returns_409(client):
    lock = client.app.state.esp.build_lock
    assert lock.acquire(blocking=False)
    try:
        r = client.post("/api/build", json={"board": BOARD})
    finally:
        lock.release()
    assert r.status_code == 409


def test_build_recorded_in_activity(client, fake_repo, monkeypatch):
    """任務要求：build 完成後要入 `state.activity`（UI 活動面板／AI 都睇到）。"""
    calls = []
    _mock_run(monkeypatch, calls, stdout="✔ 建置完成\n")
    assert client.post("/api/connect", json={"sim": True}).status_code == 200
    assert client.post("/api/build", json={"board": BOARD}).status_code == 200
    events = client.get("/api/activity?n=50").json()["events"]
    builds = [e for e in events if e.get("action") == "build"]
    assert builds, f"activity 冇 build：{events}"
    last = builds[-1]
    assert last["actor"] == "ui"
    assert last["board"] == BOARD
    assert last["ok"] is True
    assert last["returncode"] == 0


def _wsl_ok():
    return {
        "supported": True, "exe": "wsl.exe", "usable": True, "error": None,
        "checkedAt": 0,
        "distros": [{
            "name": "Ubuntu", "version": 2, "default": True,
            "state": "ok", "usable": True, "wslRepo": "/mnt/c/repo",
            "repoOk": True, "py3": True, "error": None,
            "idfs": [{"path": "/home/user/esp/esp-idf", "version": "v6.1.1"}],
        }],
    }


def test_build_info_lists_backends_and_auto_prefers_wsl(client, fake_repo, monkeypatch):
    """auto 要先揀 WSL（用家：本機 Windows 裝唔到 6.1.1）；本機 make 係後備。"""
    monkeypatch.setattr(server.wsl_env, "probe",
                        lambda force=False, win_repo=None: _wsl_ok())
    data = client.get("/api/build/info").json()["data"]
    ids = [b["id"] for b in data["backends"]]
    assert ids == ["make", "wsl:Ubuntu"]
    assert data["canBuild"] is True
    assert data["defaultBackend"] == "wsl:Ubuntu"
    wsl = data["backends"][1]
    assert wsl["ok"] is True and wsl["kind"] == "wsl"
    assert wsl["idf"] == "/home/user/esp/esp-idf"
    assert wsl["idfVersion"] == "v6.1.1"


def test_build_info_auto_falls_back_to_local_when_no_wsl(client):
    data = client.get("/api/build/info").json()["data"]
    assert data["defaultBackend"] == "make"


def test_build_auto_runs_wsl_when_available(client, fake_repo, monkeypatch):
    """auto 喺 WSL 可用時真係行 WSL（唔使 UI 硬揀 wsl:Ubuntu）。"""
    monkeypatch.setattr(server.wsl_env, "probe",
                        lambda force=False, win_repo=None: _wsl_ok())
    calls = []
    _mock_run(monkeypatch, calls, stdout="✔ 建置完成\n")
    r = client.post("/api/build", json={"board": BOARD})
    assert r.status_code == 200, r.text
    body = r.json()
    assert body["backend"] == "wsl:Ubuntu" and body["backendKind"] == "wsl"
    assert calls[0][0][0].lower().endswith("wsl.exe")


def test_build_without_any_backend_is_400_not_false_hope(client, monkeypatch):
    monkeypatch.setattr(server, "_build_backends", lambda idf: [{
        "id": "make", "label": "make.py", "kind": "local", "ok": False,
        "detail": "冇 IDF Python env", "idf": None,
    }])
    info = client.get("/api/build/info").json()["data"]
    assert info["canBuild"] is False and info["defaultBackend"] is None
    r = client.post("/api/build", json={"board": BOARD})
    assert r.status_code == 400
    assert "冇可用建置方式" in r.json()["detail"]


def test_build_wsl_backend_runs_make_py_inside_distro(client, fake_repo, monkeypatch):
    monkeypatch.setattr(server.wsl_env, "probe",
                        lambda force=False, win_repo=None: _wsl_ok())
    calls = []
    _mock_run(monkeypatch, calls, stdout="✔ 建置完成\n")
    r = client.post("/api/build", json={
        "board": BOARD, "project": PROJECT, "tests": True, "fresh": True,
        "backend": "wsl:Ubuntu"})
    assert r.status_code == 200, r.text
    body = r.json()
    cmd, kwargs = calls[0]
    assert cmd == body["cmd"]
    assert cmd[0].lower().endswith("wsl.exe")
    assert cmd[1:6] == ["-d", "Ubuntu", "--", "bash", "-lc"]
    script = cmd[6]
    import shlex
    assert "cd " + shlex.quote(server.wsl_env.win_to_wsl(fake_repo["root"])) in script
    assert "IDF_PATH=/home/user/esp/esp-idf" in script
    # WSL／Windows 原生嘅 CMakeCache 路徑唔可以共用 → WSL build dir 加 __wsl
    assert "NC_BUILD_SUFFIX=__wsl" in script
    assert ("NC_PORTS_ROOT=" + shlex.quote(
        server.wsl_env.win_to_wsl(str(server.web_catalog.PORTS_DIR)))) in script
    web_builds_wsl = server.wsl_env.win_to_wsl(server._web_builds_dir()).rstrip("/")
    assert ("NC_ARTIFACTS_DIR=" + shlex.quote(web_builds_wsl)) in script
    assert ("NC_BUILD_ROOT=" + shlex.quote(web_builds_wsl + "/build")) in script
    assert f"python3 make.py build {BOARD}" in script
    assert f"--project {PROJECT}" in script
    assert "--tests" in script and "--fresh" in script
    assert kwargs["env"]["WSL_UTF8"] == "1"
    assert body["backend"] == "wsl:Ubuntu"
    assert body["backendKind"] == "wsl"
    assert body["idf"] == "/home/user/esp/esp-idf"
    assert client.app.state.esp.last_build["backend"] == "wsl:Ubuntu"


def test_build_wsl_backend_rejects_unavailable_backend(client, fake_repo, monkeypatch):
    bad = _wsl_ok()
    bad["usable"] = False
    bad["distros"][0].update({"usable": False, "state": "error",
                              "error": "存取被拒。錯誤碼: Wsl/E_ACCESSDENIED"})
    monkeypatch.setattr(server.wsl_env, "probe",
                        lambda force=False, win_repo=None: bad)
    r = client.post("/api/build", json={"board": BOARD, "backend": "wsl:Ubuntu"})
    assert r.status_code == 400
    assert "唔可用" in r.json()["detail"]


# ── background build job（UI 進度：start → job?since=N）────────────────

def test_build_start_streams_lines_and_result(client, fake_repo, monkeypatch):
    import time as _time
    from threading import Event
    gate = Event()
    seen = {}

    class GatedPopen:
        def __init__(self, cmd, **kwargs):
            seen["cmd"] = cmd
            seen["kwargs"] = kwargs
            self.cmd = cmd
            self.killed = False

            def gen():
                yield "first line\n"
                gate.wait(5)
                yield "[1/2] compile one\n"
                yield "[2/2] link\n"
                yield "✔ 建置完成\n"

            self.stdout = gen()

        def wait(self):
            return 0

        def kill(self):
            self.killed = True

    monkeypatch.setattr(server.subprocess, "Popen", GatedPopen)
    r = client.post("/api/build/start", json={"board": BOARD})
    assert r.status_code == 202, r.text
    data = r.json()["data"]
    assert data["running"] is True and data["backend"] == "make"
    assert data["id"]
    assert client.get("/api/build/info").json()["data"]["buildRunning"] is True
    assert seen["cmd"][:3] == [sys.executable, str(fake_repo["root"] / "make.py"), "build"]

    since = 0
    lines = []
    deadline = _time.time() + 8
    while _time.time() < deadline and not lines:
        j = client.get(f"/api/build/job?since={since}").json()["data"]
        lines += j["lines"]
        since = j["total"]
        if not lines:
            _time.sleep(0.02)
    assert any("first line" in x for x in lines), f"stream 冇即時輸出：{lines}"
    assert j["running"] is True
    gate.set()
    while _time.time() < deadline:
        j = client.get(f"/api/build/job?since={since}").json()["data"]
        lines += j["lines"]
        since = j["total"]
        if not j["running"]:
            break
        _time.sleep(0.02)
    assert j["running"] is False
    result = j["result"]
    assert result["ok"] is True and result["returncode"] == 0
    assert any("compile one" in x for x in lines)
    assert [x for x in lines].count("[2/2] link") == 1
    assert seen["kwargs"]["env"]["PYTHONUNBUFFERED"] == "1"
    assert seen["kwargs"]["stdout"] == subprocess.PIPE
    assert seen["kwargs"]["stderr"] == subprocess.STDOUT
    assert client.app.state.esp.last_build["ok"] is True
    assert client.get("/api/build/info").json()["data"]["buildRunning"] is False


def test_build_start_409_when_build_lock_held(client):
    lock = client.app.state.esp.build_lock
    assert lock.acquire(blocking=False)
    try:
        r = client.post("/api/build/start", json={"board": BOARD})
    finally:
        lock.release()
    assert r.status_code == 409
    assert "已經有 build" in r.json()["detail"]


def test_build_job_before_any_build_is_idle(client):
    d = client.get("/api/build/job?since=0").json()["data"]
    assert d["running"] is False and d["id"] is None
    assert d["lines"] == [] and d["total"] == 0 and d["result"] is None


# ── artifact endpoint（一鍵 OTA 用）────────────────────

def test_find_artifact_from_make_output(fake_repo):
    art = fake_repo["root"] / "artifacts" / f"{BOARD}.bin"
    art.parent.mkdir(parents=True)
    art.write_bytes(b"x" * 7)
    found = server._find_artifact(
        [f"  產物    artifacts/{BOARD}.bin，+12 B vs 上一顆\n"], BOARD, started=0)
    assert found["path"] == f"artifacts/{BOARD}.bin"
    assert found["size"] == 7


def test_find_artifact_newest_file_fallback(fake_repo):
    """archive 關掉／output 冇「產物」行時，用 artifacts/ 下新過 build 開始時間的最新 .bin。"""
    import time as _time
    art = fake_repo["root"] / "artifacts" / "Whatever.bin"
    art.parent.mkdir(parents=True)
    art.write_bytes(b"xyz")
    found = server._find_artifact([], "NO-SUCH-BOARD", started=_time.time() - 1)
    assert found["path"] == "artifacts/Whatever.bin"
    assert server._find_artifact([], BOARD, started=_time.time() + 60) is None


def test_artifact_endpoint_serves_bin(client, fake_repo):
    art = fake_repo["root"] / "artifacts" / f"{BOARD}.bin"
    art.parent.mkdir(parents=True)
    art.write_bytes(b"BIN-DATA")
    r = client.get(f"/api/build/artifact?path=artifacts/{BOARD}.bin")
    assert r.status_code == 200, r.text
    assert r.content == b"BIN-DATA"
    assert r.headers["content-type"] == "application/octet-stream"


def test_artifact_endpoint_rejects_outside_and_non_bin(client, fake_repo):
    root = fake_repo["root"]
    (root / "artifacts").mkdir()
    (root / "secret.bin").write_bytes(b"secret")
    (root / "artifacts/notes.txt").write_text("x", encoding="utf-8")

    outside = client.get("/api/build/artifact?path=secret.bin")
    assert outside.status_code == 400
    traversal = client.get("/api/build/artifact?path=../secret.bin")
    assert traversal.status_code == 400
    txt = client.get("/api/build/artifact?path=artifacts/notes.txt")
    assert txt.status_code == 400
    missing = client.get("/api/build/artifact?path=artifacts/nope.bin")
    assert missing.status_code == 404


# ── AI 能力清單 ────────────────────────────────────────

def test_build_endpoints_documented_in_ai(client):
    paths = [item["path"] for item in client.get("/api/ai").json()["endpoints"]]
    assert "/api/build" in paths
    assert "/api/build/info" in paths
    assert any(p.startswith("/api/build/artifact") for p in paths)


def test_ai_documents_guided_flow_and_connection_apis(client):
    """AI 可以靠 /api/ai 清單控制完整流程：port／build／catalog／artifact／flash。"""
    doc = client.get("/api/ai").json()
    paths = [item["path"] for item in doc["endpoints"]]
    for need in ("/api/ports", "/api/connect", "/api/disconnect",
                 "/api/port/state", "/api/build/info", "/api/build/start",
                 "/api/build/job?since=0", "/api/build/artifacts?board=ESP32-S3-Matrix&project=",
                 "/api/build/catalog/project", "/api/build/catalog/board/new",
                 "/api/flash/esptool?offset=0x0&baud=460800&chip=esp32p4&before=usb_reset",
                 "/api/firmware?apply=1&expect_chip=esp32s3"):
        assert any(p.startswith(need) for p in paths), f"/api/ai 缺 {need}"
    assert any("web_tools/webmaster/builds/" in p for p in paths)
    gf = doc["guided_flow"]
    assert "ota" in gf["flash"] and "esptool" in gf["flash"]
    assert "start" in gf["build"] and "board_new" in gf["build"]
    assert "ui_only" in gf
    assert client.get("/api/build/info").json()["data"]["webBuildsDir"] == \
        "web_tools/webmaster/builds"
