"""WebMaster ports 副本（web_catalog）：選項清單同主程式 ports 隔離、獨立一份。"""
import json
from pathlib import Path

import web_catalog


def _write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(value, encoding="utf-8")


def _board(src, chip, name, **extra):
    _write(src / "hardware" / chip / name / "board.json",
           json.dumps({"name": name, "chip": chip.lower(), **extra}))


def _project(src, chip, name, hardware, **extra):
    _write(src / "project" / chip / name / "project.json",
           json.dumps({"name": name, "hardware": hardware, **extra}))


def test_sync_makes_independent_copy_until_explicit_resync(workdir):
    src = workdir / "main-ports"
    _board(src, "S3", "Board-A")
    _project(src, "S3", "Proj-A", "S3/Board-A")
    _write(src / "README.md", "v1")
    dest = workdir / "catalog" / "ports"
    meta = workdir / "catalog" / "meta.json"

    r = web_catalog.sync_from_ports(source_ports=src, dest_ports=dest, meta_path=meta)
    assert r["boards"] == 1 and r["projects"] == 1
    assert r["meta"]["files"] == 3 and r["meta"]["treeHash"]
    cat = web_catalog.load_catalog(dest, meta)
    assert cat["exists"] is True
    assert [b["name"] for b in cat["boards"]] == ["Board-A"]
    assert cat["projects"] == ["Proj-A"]
    old_hash = cat["treeHash"]

    # 改主程式 ports／新增 board：網頁副本唔會偷偷變（隔離）。
    _write(src / "README.md", "v2")
    _board(src, "S3", "Board-B")
    _project(src, "S3", "Proj-B", "S3/Board-B")
    cat_before = web_catalog.load_catalog(dest, meta)
    assert [b["name"] for b in cat_before["boards"]] == ["Board-A"]
    st = web_catalog.source_status(src, meta)
    assert st["changed"] is True and st["sourceTreeHash"]

    # 只有 explicit sync 才更新副本（而且唔會寫返主程式）。
    r2 = web_catalog.sync_from_ports(source_ports=src, dest_ports=dest, meta_path=meta)
    assert r2["boards"] == 2 and r2["projects"] == 2
    cat2 = web_catalog.load_catalog(dest, meta)
    assert sorted(b["name"] for b in cat2["boards"]) == ["Board-A", "Board-B"]
    assert cat2["treeHash"] != old_hash
    assert (src / "README.md").read_text(encoding="utf-8") == "v2"
    assert web_catalog.source_status(src, meta)["changed"] is False


def test_load_catalog_missing_is_empty(workdir):
    c = web_catalog.load_catalog(workdir / "none" / "ports",
                                 workdir / "none" / "meta.json")
    assert c["exists"] is False and c["boards"] == [] and c["projects"] == []
    assert c["treeHash"] is None


def test_project_links_to_hardware_and_default_sorted_first(workdir):
    src = workdir / "ports2"
    _board(src, "S3", "Board-A")
    _project(src, "S3", "Z-Proj", "S3/Board-A")
    _project(src, "S3", "Board-A", "S3/Board-A", default=True,
             seed=["hardware", "driver"])
    c = web_catalog.scan_ports(src)
    assert c["projects"] == ["Board-A", "Z-Proj"]
    assert [p["name"] for p in c["boards"][0]["projects"]] == ["Board-A", "Z-Proj"]
    assert c["boards"][0]["projects"][0]["default"] is True


def _mini_catalog(workdir, monkeypatch):
    src = workdir / "main-ports"
    _board(src, "S3", "Board-A")
    _project(src, "S3", "Board-A", "S3/Board-A", default=True,
             seed=["hardware"], tft=False, lvgl=False, player=False,
             pixel=False, wifi=False)
    _write(src / "project/S3/Board-A/data/config/system.json",
           json.dumps({"name": "sys", "n": 1}))
    dest = workdir / "catalog" / "ports"
    meta = workdir / "catalog" / "meta.json"
    monkeypatch.setattr(web_catalog, "PORTS_DIR", dest)
    monkeypatch.setattr(web_catalog, "META_PATH", meta)
    web_catalog.sync_from_ports(source_ports=src, dest_ports=dest, meta_path=meta)
    return src, dest, meta


def test_get_and_save_project_fields_only_web_copy(workdir, monkeypatch):
    src, dest, meta = _mini_catalog(workdir, monkeypatch)
    d = web_catalog.get_project("Board-A")          # 空 project → default
    assert d["project"] == "Board-A" and d["isDefault"] is True
    assert "data/config/system.json" in d["editableFiles"]
    assert "project.json" not in d["editableFiles"]
    # seed 由實際檔案推導，唔理 project.json 舊 manifest
    assert d["seed"] == ["system"]

    out = web_catalog.save_project("Board-A", "Board-A", {
        "tft": True, "lvgl": True, "player": True,
        "pixel": True, "wifi": False})
    pj = out["projectJson"]
    assert (pj["tft"] is True and pj["lvgl"] is True and pj["player"] is True
            and pj["pixel"] is True and pj["wifi"] is False and "display" not in pj)
    assert pj["seed"] == ["system"]          # 自動由 data/config 推導
    assert out["taskSync"] == []              # 冇 tasks.json → 唔聯動
    # 只寫網頁副本
    mp = json.loads((src / "project/S3/Board-A/project.json").read_text(encoding="utf-8"))
    assert (mp["tft"] is False and mp["lvgl"] is False and mp["player"] is False
            and mp["pixel"] is False and mp["wifi"] is False)
    assert mp["seed"] == ["hardware"]
    assert web_catalog.source_status(src, meta)["changed"] is True
    # 唔准經 patch 改 name／hardware
    for bad in ({"name": "x"}, {"tft": "yes"}, {"lvgl": "yes"}, {"player": 1},
                {"seed": "hardware"}, {"seed": ["hardware", "system"]}):
        try:
            web_catalog.save_project("Board-A", "Board-A", bad)
            raise AssertionError(f"應該拒絕 {bad}")
        except ValueError:
            pass
    # lvgl／player 都要求 tft=true
    for bad in ({"tft": False, "lvgl": True, "player": False},
                {"tft": False, "lvgl": False, "player": True}):
        try:
            web_catalog.save_project("Board-A", "Board-A", bad)
            raise AssertionError(f"應該拒絕 {bad}")
        except ValueError as e:
            assert "tft" in str(e)
    # 舊 display 欄位兼容：map 去 tft+lvgl（唔再寫 display）
    legacy = web_catalog.save_project("Board-A", "Board-A", {"display": True})
    lp = legacy["projectJson"]
    assert lp["tft"] is True and lp["lvgl"] is True and "display" not in lp


def test_save_project_syncs_task_levels_with_flag_changes(workdir, monkeypatch):
    """pixel／lvgl／player／render task 跟 flags 聯動；只改 level，其他欄位保留。"""
    src, dest, meta = _mini_catalog(workdir, monkeypatch)
    tp = dest / "project/S3/Board-A/data/config/tasks.json"
    tasks = [
        {"name": "render_task", "level": -2, "affinity": [1, 0], "prio": 6},
        {"name": "pixel_encode_task", "level": -2, "affinity": [0, 1], "prio": 6},
        {"name": "pixel_paint_task", "level": -2, "affinity": [0, 1], "prio": 5},
        {"name": "pixel_effect_task", "level": -2, "affinity": [1, 0], "prio": 5},
        {"name": "lvgl_task", "level": -2, "affinity": [1, 0], "prio": 5},
        {"name": "trigger_task", "level": 2, "affinity": [1, 0], "prio": 6},
        {"name": "player_task", "level": -2},
        {"name": "player_read_task", "level": -2},
        {"name": "player_decode_task", "level": -2},
        {"name": "player_mix_task", "level": -2},
    ]
    tp.write_text(json.dumps({"version": 1, "tasks": tasks}, indent=2) + "\n", encoding="utf-8")

    def snapshot():
        return {t["name"]: t for t in json.loads(tp.read_text(encoding="utf-8"))["tasks"]}

    # pixel 開啟：pixel_* 由 -2 → 4，render_task 跟 pixel 一齊開
    out = web_catalog.save_project("Board-A", "Board-A", {"pixel": True})
    assert {c["name"] for c in out["taskSync"]} == {
        "render_task", "pixel_encode_task", "pixel_paint_task", "pixel_effect_task"}
    assert all(c["from"] == -2 and c["to"] == 4 for c in out["taskSync"])
    snap = snapshot()
    assert snap["pixel_paint_task"]["level"] == 4
    assert snap["pixel_paint_task"]["affinity"] == [0, 1]
    assert snap["pixel_paint_task"]["prio"] == 5
    assert snap["lvgl_task"]["level"] == -2 and snap["trigger_task"]["level"] == 2

    # pixel 關、tft 開：pixel_* 回 -2；render_task 仍由 tft 支撐 → 保持 4
    out = web_catalog.save_project("Board-A", "Board-A", {"pixel": False, "tft": True})
    assert {c["name"] for c in out["taskSync"]} == {
        "pixel_encode_task", "pixel_paint_task", "pixel_effect_task"}
    assert all(c["to"] == -2 for c in out["taskSync"])
    assert snapshot()["render_task"]["level"] == 4

    # tft 關：render_task 回 -2
    out = web_catalog.save_project("Board-A", "Board-A", {"tft": False})
    assert out["taskSync"] == [{"name": "render_task", "from": 4, "to": -2}]
    assert snapshot()["render_task"]["level"] == -2

    # 原本已手動設 -1：開 flag 時保留 -1；render／player group 仍由 -2 → 4
    data = json.loads(tp.read_text(encoding="utf-8"))
    for t in data["tasks"]:
        if t["name"] == "lvgl_task":
            t["level"] = -1
    tp.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    out = web_catalog.save_project("Board-A", "Board-A", {
        "tft": True, "lvgl": True, "player": True})
    names = {c["name"] for c in out["taskSync"]}
    assert names == {"render_task", "player_task", "player_read_task",
                     "player_decode_task", "player_mix_task"}
    assert snapshot()["lvgl_task"]["level"] == -1

    # 關 lvgl：-1 → -2；再開：-2 → 4（正常 level）
    out = web_catalog.save_project("Board-A", "Board-A", {"lvgl": False})
    assert out["taskSync"] == [{"name": "lvgl_task", "from": -1, "to": -2}]
    out = web_catalog.save_project("Board-A", "Board-A", {"lvgl": True})
    assert out["taskSync"] == [{"name": "lvgl_task", "from": -2, "to": 4}]

    # 只改 wifi：唔碰 tasks
    out = web_catalog.save_project("Board-A", "Board-A", {"wifi": True})
    assert out["taskSync"] == []


def test_project_file_read_write_validation(workdir, monkeypatch):
    src, dest, meta = _mini_catalog(workdir, monkeypatch)
    got = web_catalog.read_project_file("Board-A", "Board-A", "data/config/system.json")
    assert json.loads(got["content"]) == {"name": "sys", "n": 1}
    wr = web_catalog.write_project_file(
        "Board-A", "Board-A", "data/config/system.json",
        '{"name":"web","n":2}')
    assert wr["size"] > 0
    assert json.loads(web_catalog.read_project_file(
        "Board-A", "Board-A", "data/config/system.json")["content"]) == {"name": "web", "n": 2}
    # 主程式原本文件冇變
    assert json.loads((src / "project/S3/Board-A/data/config/system.json")
                      .read_text(encoding="utf-8"))["n"] == 1
    bad_cases = [
        ("data/config/system.json", "{bad json"),
        ("../Board-B/project.json", "{}"),
        ("project.json", "{}"),
        ("data/config/missing.json", "{}"),
    ]
    for path, content in bad_cases:
        try:
            web_catalog.write_project_file("Board-A", "Board-A", path, content)
            raise AssertionError(f"應該拒絕 {path}")
        except ValueError:
            pass
    try:
        web_catalog.write_project_file("Board-A", "Board-A", "data/config/x.txt", "x")
        raise AssertionError("txt 應該拒絕")
    except ValueError:
        pass


def test_create_project_copies_template_into_web_copy_only(workdir, monkeypatch):
    src, dest, meta = _mini_catalog(workdir, monkeypatch)
    out = web_catalog.create_project("Board-A", "My-Demo", template="Board-A",
                                     fields={"tft": True, "lvgl": True, "player": True,
                                             "pixel": False, "wifi": True})
    assert out["project"] == "My-Demo" and out["isDefault"] is False
    pj = out["projectJson"]
    assert pj["name"] == "My-Demo" and pj["hardware"] == "S3/Board-A"
    assert (pj["tft"] is True and pj["lvgl"] is True and pj["player"] is True
            and pj["pixel"] is False and pj["wifi"] is True and "display" not in pj)
    assert "data/config/system.json" in out["files"]
    assert pj["seed"] == ["system"]
    assert (dest / "project/S3/My-Demo/data/config/system.json").is_file()
    assert not (src / "project/S3/My-Demo").exists()
    assert web_catalog.source_status(src, meta)["changed"] is True
    names = [p["name"] for p in web_catalog.get_project("Board-A", "Board-A")["board"]["projects"]]
    assert "My-Demo" in names
    # template project 本身冇被改
    assert json.loads((src / "project/S3/Board-A/project.json").read_text(encoding="utf-8"))["name"] == "Board-A"

    for bad_name in ("1bad", "a", "has space", "../evil"):
        try:
            web_catalog.create_project("Board-A", bad_name, template="Board-A")
            raise AssertionError(f"應該拒絕 {bad_name!r}")
        except ValueError:
            pass
    try:
        web_catalog.create_project("Board-A", "My-Demo", template="Board-A")
        raise AssertionError("重複 project 應該拒絕")
    except ValueError:
        pass
    try:
        web_catalog.create_project("Board-A", "Bad-Dep", template="Board-A",
                                   fields={"tft": False, "lvgl": True})
        raise AssertionError("lvgl 而冇 tft 應該拒絕")
    except ValueError as e:
        assert "tft" in str(e)


def _chip_catalog(workdir, monkeypatch):
    src = workdir / "main-ports3"
    _write(src / "hardware/S3/ESP32-S3-Board-A/board.json",
           json.dumps({"name": "ESP32-S3-Board-A", "chip": "esp32s3"}))
    _project(src, "S3", "ESP32-S3-Board-A", "S3/ESP32-S3-Board-A",
             default=True, seed=["hardware"], tft=False, lvgl=False, player=False,
             pixel=False, wifi=False)
    _write(src / "project/S3/ESP32-S3-Board-A/data/config/system.json",
           json.dumps({"name": "sys", "n": 1}))
    dest = workdir / "catalog3" / "ports"
    meta = workdir / "catalog3" / "meta.json"
    monkeypatch.setattr(web_catalog, "PORTS_DIR", dest)
    monkeypatch.setattr(web_catalog, "META_PATH", meta)
    web_catalog.sync_from_ports(src, dest, meta)
    return src, dest, meta


def test_create_board_clones_template_board_and_default_project(workdir, monkeypatch):
    src, dest, meta = _chip_catalog(workdir, monkeypatch)
    out = web_catalog.create_board("ESP32-S3-Board-A", "ESP32-S3-Board-B")
    assert out["project"] == "ESP32-S3-Board-B"
    b = out["board"]
    assert b["name"] == "ESP32-S3-Board-B" and b["dir"] == "S3/ESP32-S3-Board-B"
    assert any(p["name"] == "ESP32-S3-Board-B" and p["default"] for p in b["projects"])

    bm = json.loads((dest / "hardware/S3/ESP32-S3-Board-B/board.json")
                    .read_text(encoding="utf-8"))
    assert bm["name"] == "ESP32-S3-Board-B" and bm["chip"] == "esp32s3"
    assert "aliases" not in bm
    pj = json.loads((dest / "project/S3/ESP32-S3-Board-B/project.json")
                    .read_text(encoding="utf-8"))
    assert pj["name"] == "ESP32-S3-Board-B"
    assert pj["hardware"] == "S3/ESP32-S3-Board-B" and pj["default"] is True
    assert (dest / "project/S3/ESP32-S3-Board-B/data/config/system.json").is_file()
    # 只寫 web 副本
    assert not (src / "hardware/S3/ESP32-S3-Board-B").exists()
    assert not (src / "project/S3/ESP32-S3-Board-B").exists()
    assert json.loads((src / "hardware/S3/ESP32-S3-Board-A/board.json")
                      .read_text(encoding="utf-8"))["name"] == "ESP32-S3-Board-A"
    assert web_catalog.source_status(src, meta)["changed"] is True

    for bad in ("Board-B", "ESP32-P4-Board-B", "lowercase-name", "ESP32-S3-" + "A" * 80):
        try:
            web_catalog.create_board("ESP32-S3-Board-A", bad)
            raise AssertionError(f"應該拒絕 {bad!r}")
        except ValueError:
            pass
    try:
        web_catalog.create_board("ESP32-S3-Board-A", "ESP32-S3-Board-B")
        raise AssertionError("重複版型應該拒絕")
    except ValueError:
        pass


def test_firmware_main_cmake_honours_nc_ports_root():
    """新版型只存在 web catalog；firmware/main 的 component-context fallback 一定要用
    NC_PORTS_ROOT（唔可以跌返 repo ports，否則新 board build 會話搵唔到 port）。"""
    p = Path(__file__).resolve().parents[3] / "firmware" / "main" / "CMakeLists.txt"
    txt = p.read_text(encoding="utf-8")
    assert "$ENV{NC_PORTS_ROOT}" in txt
    assert "${NC_PORTS_ROOT}/hardware/${PORT}" in txt
    assert "${NC_PORTS_ROOT}/project/${PROJECT}" in txt
    assert "${NC_PORTS_ROOT}/hardware/_chips/*.json" in txt


def test_ncbuild_env_honours_webmaster_artifacts_env():
    """WebMaster 用 NC_ARTIFACTS_DIR／NC_BUILD_ROOT 指住自己嘅 builds/（CLI 未設＝舊行為）。"""
    p = Path(__file__).resolve().parents[3] / "tools" / "ncbuild" / "env.py"
    txt = p.read_text(encoding="utf-8")
    assert 'os.environ.get("NC_ARTIFACTS_DIR")' in txt
    assert 'os.environ.get("NC_BUILD_ROOT")' in txt
