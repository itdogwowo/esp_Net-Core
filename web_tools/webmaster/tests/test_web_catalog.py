"""WebMaster ports 副本（web_catalog）：選項清單同主程式 ports 隔離、獨立一份。"""
import json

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
