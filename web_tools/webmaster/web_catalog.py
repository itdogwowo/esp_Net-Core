"""WebMaster 中央工具的 build ports 目錄（網頁內部獨立副本）。

為什麼要副本：WebMaster 打算做中央 build 工具，選項唔應該跟住主程式 `ports/`
改；所有 boards／projects（連 _profiles／_chips／TFT）有一份喺
`web_tools/webmaster/catalog/ports/`。

- 正常 build 用 `NC_PORTS_ROOT` 指住呢份副本（server 傳；firmware CMake 同
  tools/board.py 都識讀）→ **唔會讀主程式 ports**，亦唔會寫主程式 ports。
- 只有用家按「匯入 ports」/`POST /api/build/catalog/sync` 才由主程式 `ports/`
  快照一份入網頁副本（覆蓋副本，唔掂主程式）。冇自動同步，所以主程式改 ports
  唔會偷偷影響中央工具已選的選項。
"""
from __future__ import annotations

import hashlib
import json
import os
import shutil
import time
from pathlib import Path
from typing import Any

BASE = Path(__file__).resolve().parent / "catalog"
PORTS_DIR = BASE / "ports"
META_PATH = BASE / "meta.json"
REPO_ROOT = Path(__file__).resolve().parents[2]
SCHEMA = 1


def _read_json(path: Path) -> dict:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}
    return data if isinstance(data, dict) else {}


def looks_like_ports(root: Path | str | None) -> bool:
    p = Path(root) if root is not None else PORTS_DIR
    return ((p / "hardware").is_dir() and (p / "project").is_dir())


def scan_ports(ports_root: Path | str | None = None) -> dict:
    """掃 `<ports_root>` 的 hardware／project → boards[]／projects[]（唔跑 build）。

    同之前 server `_scan_build_targets(repo)` 一樣的形狀；來源改為 web catalog
    的 ports 副本（或者 sync 時傳入主程式 ports 路徑讀取）。
    """
    root = Path(ports_root) if ports_root is not None else PORTS_DIR
    boards: list[dict[str, Any]] = []
    hw_root = root / "hardware"
    try:
        chip_dirs = sorted(p for p in hw_root.iterdir() if p.is_dir())
    except OSError:
        chip_dirs = []
    for chip_dir in chip_dirs:
        try:
            board_dirs = sorted(p for p in chip_dir.iterdir() if p.is_dir())
        except OSError:
            continue
        for bdir in board_dirs:
            meta = _read_json(bdir / "board.json")
            if not meta:
                continue
            boards.append({
                "name": str(meta.get("name") or bdir.name),
                "chip": str(meta.get("chip") or chip_dir.name).lower(),
                "dir": f"{chip_dir.name}/{bdir.name}",
                "projects": [],
            })
    by_dir = {b["dir"]: b for b in boards}
    by_name = {b["name"]: b for b in boards if b.get("name")}
    projects: list[str] = []
    proj_root = root / "project"
    try:
        p_chip_dirs = sorted(p for p in proj_root.iterdir() if p.is_dir())
    except OSError:
        p_chip_dirs = []
    for chip_dir in p_chip_dirs:
        try:
            pdirs = sorted(p for p in chip_dir.iterdir() if p.is_dir())
        except OSError:
            continue
        for pdir in pdirs:
            meta = _read_json(pdir / "project.json")
            if not meta:
                continue            # 未寫完／壞的 project 當唔存在（make.py 一樣）
            name = pdir.name
            if name not in projects:
                projects.append(name)
            hw = str(meta.get("hardware") or "")
            board = by_dir.get(hw) or by_name.get(hw) or by_name.get(name)
            if board is None:
                continue
            default = bool(meta.get("default")) or board["name"] == name
            board["projects"].append({"name": name, "default": default,
                                      "seed": meta.get("seed") or []})
    for board in boards:
        board["projects"].sort(key=lambda p: (not p["default"], p["name"]))
    return {"boards": boards, "projects": sorted(projects)}


def tree_hash(root: Path | str | None = None) -> str:
    """整個 ports 樹的內容 hash（sort path＋bytes）；用嚟知 copy 有冇過期。"""
    base = Path(root) if root is not None else PORTS_DIR
    h = hashlib.sha256()
    try:
        files = sorted(p for p in base.rglob("*") if p.is_file())
    except OSError:
        files = []
    for p in files:
        try:
            rel = p.relative_to(base).as_posix().encode("utf-8")
            data = p.read_bytes()
        except OSError:
            continue
        h.update(rel)
        h.update(b"\0")
        h.update(data)
        h.update(b"\0")
    return h.hexdigest()


def load_catalog(ports_dir: Path | str | None = None,
                 meta_path: Path | str | None = None) -> dict:
    """讀網頁副本的選項＋metadata（唔會讀主程式 ports）。"""
    dest = Path(ports_dir) if ports_dir is not None else PORTS_DIR
    mp = Path(meta_path) if meta_path is not None else META_PATH
    meta = _read_json(mp)
    exists = looks_like_ports(dest)
    if not exists:
        return {"exists": False, "boards": [], "projects": [], "meta": meta or None,
                "path": str(dest), "treeHash": None}
    targets = scan_ports(dest)
    return {"exists": True, "boards": targets["boards"],
            "projects": targets["projects"], "meta": meta or None,
            "path": str(dest), "treeHash": tree_hash(dest),
            "capturedAt": meta.get("capturedAt"),
            "source": meta.get("source") or "ports/",
            "files": meta.get("files")}


def source_status(source_ports: Path | str | None = None,
                  meta_path: Path | str | None = None) -> dict:
    """主程式 ports 同網頁副本有冇唔同（只讀；唔會自動 sync）。"""
    src = Path(source_ports) if source_ports is not None else REPO_ROOT / "ports"
    mp = Path(meta_path) if meta_path is not None else META_PATH
    meta = _read_json(mp)
    src_exists = looks_like_ports(src)
    src_hash = tree_hash(src) if src_exists else None
    copy_hash = meta.get("treeHash")
    return {"source": "ports/", "sourceExists": src_exists,
            "sourceTreeHash": src_hash, "copyTreeHash": copy_hash,
            "changed": bool(src_hash and copy_hash and src_hash != copy_hash),
            "unknown": not bool(src_hash and copy_hash)}


def _write_json_atomic(path: Path, data: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_name(path.name + f".tmp-{os.getpid()}")
    tmp.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n",
                   encoding="utf-8")
    os.replace(tmp, path)


def sync_from_ports(source_ports: Path | str | None = None,
                    dest_ports: Path | str | None = None,
                    meta_path: Path | str | None = None) -> dict:
    """由主程式 ports 快照一份入網頁副本（唯一會覆蓋副本的入口；要 explicit call）。"""
    src = Path(source_ports) if source_ports is not None else REPO_ROOT / "ports"
    dest = Path(dest_ports) if dest_ports is not None else PORTS_DIR
    mp = Path(meta_path) if meta_path is not None else META_PATH
    if not looks_like_ports(src):
        raise ValueError(f"{src} 唔似 ports/（要 hardware/＋project/）")
    dest.parent.mkdir(parents=True, exist_ok=True)
    tmp = dest.with_name(dest.name + f".tmp-{os.getpid()}-{int(time.time() * 1000)}")
    try:
        if tmp.exists():
            shutil.rmtree(tmp)
        shutil.copytree(src, tmp)
        if dest.exists():
            shutil.rmtree(dest)
        os.replace(tmp, dest)
        files = sum(1 for p in dest.rglob("*") if p.is_file())
        meta = {
            "schema": SCHEMA,
            "kind": "webmaster-ports-copy",
            "source": "ports/",
            "capturedAt": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
            "treeHash": tree_hash(dest),
            "files": files,
            "note": "WebMaster 中央工具自己的 ports 副本；build 用 NC_PORTS_ROOT 指住呢度，"
                    "正常操作唔會讀主程式 ports；只有用家按『匯入 ports』才重新快照。",
        }
        _write_json_atomic(mp, meta)
    finally:
        if tmp.exists():
            shutil.rmtree(tmp, ignore_errors=True)
    cat = load_catalog(dest, mp)
    return {"ok": True, "meta": meta, "boards": len(cat["boards"]),
            "projects": len(cat["projects"]), "catalog": _summary(cat)}


def _summary(cat: dict, source: dict | None = None) -> dict:
    out = {k: cat.get(k) for k in ("exists", "path", "treeHash", "capturedAt",
                                   "source", "files")}
    out["boardCount"] = len(cat.get("boards") or [])
    out["projectCount"] = len(cat.get("projects") or [])
    if source is not None:
        out["sourceChanged"] = bool(source.get("changed"))
        out["sourceExists"] = bool(source.get("sourceExists"))
    return out


def catalog_info(source_ports: Path | str | None = None) -> dict:
    """Server `/api/build/info` 用：選項由 web 副本讀；另附主程式有冇更新（只讀）。"""
    cat = load_catalog()
    src = source_status(source_ports)
    s = _summary(cat, src)
    s["sourceHash"] = src.get("sourceTreeHash")
    s["sourcePath"] = "ports/"
    return s


def catalog_payload(source_ports: Path | str | None = None) -> dict:
    """`/api/build/catalog`：完整副本＋來源狀態。"""
    cat = load_catalog()
    src = source_status(source_ports)
    return {**_summary(cat, src), "boards": cat.get("boards") or [],
            "projects": cat.get("projects") or [], "meta": cat.get("meta")}
