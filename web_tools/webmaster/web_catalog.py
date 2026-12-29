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
import re
import shutil
import time
from pathlib import Path
from typing import Any

import project_config

BASE = Path(__file__).resolve().parent / "catalog"
PORTS_DIR = BASE / "ports"
META_PATH = BASE / "meta.json"
REPO_ROOT = Path(__file__).resolve().parents[2]
SCHEMA = 1
PROJECT_NAME_RE = re.compile(r"^[A-Za-z][A-Za-z0-9._-]{1,63}$")
PROJECT_FIELDS = ("tft", "lvgl", "player", "pixel", "wifi")
# seed 唔再由人維護：一律由 project 的 data/config/*.json 自動推導（見 project_seed_names）。
PROJECT_EDIT_KEYS = {"tft", "lvgl", "player", "pixel", "wifi", "display"}
SEED_ORDER = ("hardware", "system", "network", "tasks", "resources", "driver")
TASK_SYNC_ON_LEVEL = 4
TASK_SYNC_OFF_LEVEL = -2
TASK_SYNC_GROUPS = {
    "pixel": ("pixel_encode_task", "pixel_paint_task", "pixel_effect_task"),
    "lvgl": ("lvgl_task",),
    "player": ("player_task", "player_read_task",
               "player_decode_task", "player_mix_task"),
}
BOARD_NAME_RE = re.compile(r"^[A-Z][A-Za-z0-9]*(?:-[A-Za-z0-9]+)*$")
CHIP_NAME_PREFIX = {
    "esp32": "ESP32", "esp32s2": "ESP32-S2", "esp32s3": "ESP32-S3",
    "esp32c3": "ESP32-C3", "esp32c5": "ESP32-C5", "esp32c6": "ESP32-C6",
    "esp32c61": "ESP32-C61", "esp32h2": "ESP32-H2", "esp32p4": "ESP32-P4",
}


def _read_json(path: Path) -> dict:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}
    return data if isinstance(data, dict) else {}


def project_seed_names(pdir: Path | str) -> list[str]:
    """project runtime config layers＝實際存在於 data/config 的 *.json。

    seed list 只係 project.json 的相容 manifest，唔影響 build（CMake 逐個嵌入
    實際檔案）；所以永遠由檔案推導，唔好靠人記住／手改。
    """
    cfg = Path(pdir) / "data" / "config"
    try:
        names = {p.stem for p in cfg.glob("*.json") if p.is_file()}
    except OSError:
        names = set()
    return [n for n in SEED_ORDER if n in names] + sorted(names - set(SEED_ORDER))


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
                                      "seed": project_seed_names(pdir)})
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


def project_flags(pj: dict) -> dict[str, bool]:
    """有效 project build flags（舊單一 display 兼容 → tft=lvgl=display）。"""
    flags = {k: bool(pj[k]) for k in PROJECT_FIELDS
             if isinstance(pj.get(k), bool)}
    if "tft" not in flags and "lvgl" not in flags and isinstance(pj.get("display"), bool):
        flags["tft"] = flags["lvgl"] = pj["display"]
    return flags


def validate_project_flag_deps(flags: dict[str, bool]) -> None:
    """LVGL／player 都要 TFT 輸出；唔可以只開 lvgl／player 而 tft=false。"""
    if flags.get("lvgl") and not flags.get("tft"):
        raise ValueError("lvgl=true 需要 tft=true（LVGL UI 要 TFT 輸出層）")
    if flags.get("player") and not flags.get("tft"):
        raise ValueError("player=true 需要 tft=true（播放器要 TFT 輸出層）")


def _migrate_legacy_flags(pj: dict) -> None:
    """把舊 project.json 的 display 換成 tft＋lvgl（保留其他新 flag 優先）。"""
    if "display" not in pj:
        return
    legacy = pj.pop("display")
    if isinstance(legacy, bool):
        pj.setdefault("tft", legacy)
        pj.setdefault("lvgl", legacy)


def sync_tasks_with_project_flags(pdir: Path | str, before: dict,
                                  after: dict) -> list[dict]:
    """project flags 改變時，順便聯動 tasks.json 對應 task 的 level。

    - pixel／lvgl／player 各自對應 pixel_*／lvgl_task／player_*；
    - render_task 跟 tft OR pixel（pixel 輸出唔一定要 TFT）；
    - 關 flag：對應 task level → -2（唔編入 build）；
    - 開 flag：原本 level == -2 才 → 4（正常運行）；原本 -1／>=0 保留。
    其他 task、affinity／prio／watchdog 全部不變；tasks.json 唔存在／壞就唔改。
    回傳實際改動 [{"name", "from", "to"}]。
    """
    tasks_path = Path(pdir) / "data" / "config" / "tasks.json"
    data = _read_json(tasks_path)
    tasks = data.get("tasks")
    if not isinstance(tasks, list):
        return []
    want_on: dict[str, bool] = {}
    for flag, names in TASK_SYNC_GROUPS.items():
        was, now = bool(before.get(flag)), bool(after.get(flag))
        if was == now:
            continue
        for name in names:
            want_on[name] = now
    render_was = bool(before.get("tft")) or bool(before.get("pixel"))
    render_now = bool(after.get("tft")) or bool(after.get("pixel"))
    if render_was != render_now:
        want_on["render_task"] = render_now
    if not want_on:
        return []
    changes: list[dict] = []
    for t in tasks:
        if not isinstance(t, dict):
            continue
        name = t.get("name")
        if name not in want_on:
            continue
        old = t.get("level")
        if want_on[name]:
            if old != TASK_SYNC_OFF_LEVEL:
                continue
            new = TASK_SYNC_ON_LEVEL
        else:
            if old == TASK_SYNC_OFF_LEVEL:
                continue
            new = TASK_SYNC_OFF_LEVEL
        t["level"] = new
        changes.append({"name": name, "from": old, "to": new})
    if changes:
        _write_json_atomic(tasks_path, data)
    return changes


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


# ── Project 細節管理（只寫 WebMaster ports 副本；項目名／路徑全部驗證）────────

def _find_board(cat: dict, board_query: str) -> dict:
    q = str(board_query or "").strip()
    for b in cat.get("boards") or []:
        if q in (b.get("name"), b.get("dir")) or q.lower() in (
                str(b.get("name", "")).lower(), str(b.get("dir", "")).lower()):
            return b
    raise ValueError(f"搵唔到板：{q!r}")


def _project_record(board: dict, project_name: str | None) -> dict:
    ps = board.get("projects") or []
    if project_name:
        rec = next((p for p in ps if p.get("name") == project_name), None)
    else:
        rec = (next((p for p in ps if p.get("default")), None)
               or next((p for p in ps if p.get("name") == board.get("name")), None)
               or (ps[0] if ps else None))
    if rec is None:
        raise ValueError(f"{board.get('name')} 冇 project {project_name or '（default）'}")
    return rec


def _project_path(board: dict, name: str) -> Path:
    chip_key = str(board["dir"]).split("/")[0]
    return Path(PORTS_DIR) / "project" / chip_key / name


def _refresh_catalog_meta() -> None:
    """改完副本內容：更新 meta 的 treeHash／files（capturedAt 保持上次 sync 時間）。"""
    mp = Path(META_PATH)
    meta = _read_json(mp) or {"schema": SCHEMA, "kind": "webmaster-ports-copy",
                              "source": "ports/"}
    meta["treeHash"] = tree_hash(PORTS_DIR)
    meta["files"] = sum(1 for p in Path(PORTS_DIR).rglob("*") if p.is_file())
    meta["editedAt"] = time.strftime("%Y-%m-%dT%H:%M:%S%z")
    _write_json_atomic(mp, meta)


def get_project(board_query: str, project_name: str | None = None) -> dict:
    """回一個 project 的 project.json＋可編輯檔案清單（預設 project 可傳空）。"""
    cat = load_catalog()
    if not cat.get("exists"):
        raise ValueError("WebMaster ports 副本未建立")
    board = _find_board(cat, board_query)
    rec = _project_record(board, project_name)
    pdir = _project_path(board, rec["name"])
    pj = _read_json(pdir / "project.json")
    if not pdir.is_dir() or not pj:
        raise ValueError(f"{board['name']} / {rec['name']} 的 project.json 唔存在或壞咗")
    _migrate_legacy_flags(pj)
    files = sorted(p.relative_to(pdir).as_posix()
                   for p in pdir.rglob("*") if p.is_file())
    editable = [f for f in files
                if f != "project.json"
                and (f.endswith(".json") or f.endswith(".defaults"))]
    return {
        "board": board,
        "project": rec["name"],
        "isDefault": bool(rec.get("default")),
        "projectDir": f"{str(board['dir']).split('/')[0]}/{rec['name']}",
        "projectJson": pj,
        "seed": project_seed_names(pdir),
        "files": files,
        "editableFiles": editable,
    }


def save_project(board_query: str, project_name: str, patch: dict) -> dict:
    """改 project.json 的 flags（tft／lvgl／player／pixel／wifi／舊 display；只限網頁副本）。

    seed 唔可經 patch 改；每次儲存都會由 data/config 實際檔案重新推導寫回。
    """
    if not isinstance(patch, dict):
        raise ValueError("patch 要係 JSON object")
    cat = load_catalog()
    if not cat.get("exists"):
        raise ValueError("WebMaster ports 副本未建立")
    board = _find_board(cat, board_query)
    rec = _project_record(board, project_name)
    pdir = _project_path(board, rec["name"])
    pj = _read_json(pdir / "project.json")
    if not pj:
        raise ValueError(f"{rec['name']} 的 project.json 唔存在或壞咗")
    _migrate_legacy_flags(pj)
    before = {k: bool(pj.get(k, False)) for k in PROJECT_FIELDS}
    for key, value in patch.items():
        if key not in PROJECT_EDIT_KEYS:
            raise ValueError(f"project.json 唔可以經呢度改 {key!r}"
                             f"（可改：{sorted(PROJECT_EDIT_KEYS)}）")
        if key == "display":
            # 舊單一開關（TFT＋LVGL）；map 去新兩個 flag，唔再寫 display。
            if not isinstance(value, bool):
                raise ValueError("display 要係 true／false")
            pj["tft"] = value
            pj["lvgl"] = value
        else:
            if not isinstance(value, bool):
                raise ValueError(f"{key} 要係 true／false")
            pj[key] = value
    _migrate_legacy_flags(pj)
    validate_project_flag_deps(project_flags(pj))
    pj["seed"] = project_seed_names(pdir)
    _write_json_atomic(pdir / "project.json", pj)
    after = {k: bool(pj.get(k, False)) for k in PROJECT_FIELDS}
    task_sync = sync_tasks_with_project_flags(pdir, before, after)
    _refresh_catalog_meta()
    out = get_project(board["name"], rec["name"])
    out["taskSync"] = task_sync
    return out


def create_project(board_query: str, name: str, template: str | None = None,
                   fields: dict | None = None) -> dict:
    """由同一塊板的一個 template copy 新 project 入 WebMaster 副本。

    只會寫 `web_tools/webmaster/catalog/ports/project/...`，唔掂主程式 ports/。
    """
    name = str(name or "").strip()
    if not PROJECT_NAME_RE.match(name):
        raise ValueError("project 名只准 2–64 字元：英文字母開頭，之後英數 . _ -")
    cat = load_catalog()
    if not cat.get("exists"):
        raise ValueError("WebMaster ports 副本未建立")
    board = _find_board(cat, board_query)
    chip_key = str(board["dir"]).split("/")[0]
    dest = _project_path(board, name)
    if dest.exists():
        raise ValueError(f"project {name!r} 已存在")

    # template：指定的一定要係同一塊板的 project；否則用呢塊板嘅 default。
    trec = None
    if template:
        trec = _project_record(board, template)
    else:
        ps = board.get("projects") or []
        trec = (next((p for p in ps if p.get("default")), None)
                or next((p for p in ps if p.get("name") == board.get("name")), None)
                or (ps[0] if ps else None))
    src_dir = _project_path(board, trec["name"]) if trec else None
    if src_dir is not None and not src_dir.is_dir():
        raise ValueError(f"模板 project {trec['name']!r} 目錄唔存在")
    dest.parent.mkdir(parents=True, exist_ok=True)
    try:
        if src_dir is not None:
            shutil.copytree(src_dir, dest)
            pj = _read_json(dest / "project.json")
        else:
            dest.mkdir(parents=True, exist_ok=True)
            pj = {}
        pj["name"] = name
        pj["hardware"] = board["dir"]
        pj["default"] = False
        _migrate_legacy_flags(pj)
        for key, value in (fields or {}).items():
            if key == "display":
                if not isinstance(value, bool):
                    raise ValueError("display 要係 true／false")
                pj["tft"] = value
                pj["lvgl"] = value
                continue
            if key not in PROJECT_FIELDS:
                raise ValueError(f"唔可以設定 {key!r}（可設：{PROJECT_FIELDS}）")
            if not isinstance(value, bool):
                raise ValueError(f"{key} 要係 true／false")
            pj[key] = value
        _migrate_legacy_flags(pj)
        validate_project_flag_deps(project_flags(pj))
        pj["seed"] = project_seed_names(dest)
        _write_json_atomic(dest / "project.json", pj)
    except Exception:
        if dest.exists():
            shutil.rmtree(dest, ignore_errors=True)
        raise
    _refresh_catalog_meta()
    return get_project(board["name"], name)


def _safe_project_file(pdir: Path, rel: str) -> tuple[Path, str]:
    rel_norm = str(rel or "").replace("\\", "/").strip()
    if (not rel_norm or rel_norm.startswith("/") or ".." in rel_norm.split("/")
            or rel_norm == "project.json"):
        raise ValueError("檔案路徑唔允許（只可以 project 內既 .json／.defaults，project.json 用表單）")
    p = (pdir / rel_norm).resolve()
    try:
        p.relative_to(pdir.resolve())
    except ValueError:
        raise ValueError("檔案路徑走出 project 目錄")
    if not p.is_file():
        raise ValueError(f"檔案唔存在：{rel_norm}")
    if not (rel_norm.endswith(".json") or rel_norm.endswith(".defaults")):
        raise ValueError("只可以編輯 .json／.defaults 文字檔")
    return p, rel_norm


def read_project_file(board_query: str, project_name: str, rel: str) -> dict:
    cat = load_catalog()
    if not cat.get("exists"):
        raise ValueError("WebMaster ports 副本未建立")
    board = _find_board(cat, board_query)
    rec = _project_record(board, project_name)
    pdir = _project_path(board, rec["name"])
    p, rel_norm = _safe_project_file(pdir, rel)
    return {"path": rel_norm, "content": p.read_text(encoding="utf-8")}


def write_project_file(board_query: str, project_name: str, rel: str,
                       content: str) -> dict:
    """寫 project 內一個文字檔（只限 .json／.defaults；JSON 要先 validate）。

    tasks.json／network.json／hardware.json 會再做結構化驗證（對齊 firmware
    parser），唔合法 raise ValueError（API 轉 400）；soft 問題回 warnings。
    """
    cat = load_catalog()
    if not cat.get("exists"):
        raise ValueError("WebMaster ports 副本未建立")
    board = _find_board(cat, board_query)
    rec = _project_record(board, project_name)
    pdir = _project_path(board, rec["name"])
    p, rel_norm = _safe_project_file(pdir, rel)
    text = str(content if content is not None else "")
    warnings: list[str] = []
    if rel_norm.endswith(".json"):
        try:
            parsed = json.loads(text)
        except ValueError as exc:
            raise ValueError(f"JSON 無效：{exc}")
        if not isinstance(parsed, (dict, list)):
            raise ValueError("JSON 根要係 object／array")
        if rel_norm in project_config.KNOWN_CONFIGS:
            warnings = project_config.validate_project_config(
                rel_norm, parsed, project_json=_read_json(pdir / "project.json"),
                chip=board.get("chip"))
        text = json.dumps(parsed, ensure_ascii=False, indent=2) + "\n"
    tmp = p.with_name(p.name + f".tmp-{os.getpid()}")
    tmp.write_text(text, encoding="utf-8")
    os.replace(tmp, p)
    _refresh_catalog_meta()
    return {"path": rel_norm, "size": p.stat().st_size, "warnings": warnings}


def artifact_owner_name(board_query: str, project_name: str | None = None) -> dict:
    """board／project → 佢 build 出嘅 artifact 名（同 ncbuild Port.output_name 一致）。"""
    cat = load_catalog()
    if not cat.get("exists"):
        raise ValueError("WebMaster ports 副本未建立")
    board = _find_board(cat, board_query)
    rec = _project_record(board, project_name)
    output_name = (board["name"] if rec.get("default")
                   else f"{board['name']}__{rec['name']}")
    return {"boardName": board["name"], "project": rec["name"],
            "outputName": output_name, "chip": board.get("chip") or ""}


def get_board(board_query: str) -> dict:
    """回 web catalog 入面一個 board 的 scan record（name/dir/chip/projects）。"""
    cat = load_catalog()
    if not cat.get("exists"):
        raise ValueError("WebMaster ports 副本未建立")
    return _find_board(cat, board_query)


def create_board(template: str, name: str) -> dict:
    """由同 chip 嘅 template board copy 新版型入 web catalog（+ 預設 project 副本）。

    只寫 `web_tools/webmaster/catalog/ports/`；唔會寫主程式 ports/。
    新版型 = hardware/<chip>/<name>/（board.json name 改新名、清走舊 aliases）＋
    一個同名 default project（由 template board 的 default project copy）。
    """
    name = str(name or "").strip()
    if len(name) > 64 or not BOARD_NAME_RE.match(name):
        raise ValueError("版型名要 2–64 字元、ASCII 英數／'-'，每個 '-' 後要大寫字母開頭"
                         "（例：ESP32-S3-MyBoard）")
    cat = load_catalog()
    if not cat.get("exists"):
        raise ValueError("WebMaster ports 副本未建立")
    tb = _find_board(cat, template)
    chip = str(tb.get("chip") or "")
    pref = CHIP_NAME_PREFIX.get(chip)
    if pref and not name.startswith(pref + "-"):
        raise ValueError(f"版型名要以 {pref}- 開頭（例：{pref}-MyBoard）")
    if any(b.get("name") == name for b in cat.get("boards") or []):
        raise ValueError(f"版型 {name!r} 已存在")
    chip_dir = str(tb["dir"]).split("/")[0]
    src_board = Path(PORTS_DIR) / "hardware" / str(tb["dir"])
    dest_board = Path(PORTS_DIR) / "hardware" / chip_dir / name
    dest_project = Path(PORTS_DIR) / "project" / chip_dir / name
    if dest_board.exists() or dest_project.exists():
        raise ValueError(f"同名目錄已存在：{name}")

    trec = None
    try:
        trec = _project_record(tb, None)
    except ValueError:
        trec = None
    try:
        shutil.copytree(src_board, dest_board)
        bmeta = _read_json(dest_board / "board.json")
        if not bmeta:
            raise ValueError(f"模板 {tb['name']} 的 board.json 唔存在或壞咗")
        bmeta["name"] = name
        bmeta.pop("aliases", None)       # 舊板 alias 唔可以留喺新版型
        old_notes = str(bmeta.get("notes") or "")
        note = f"WebMaster 由 {tb['name']} 複製的版型副本（build 前請自行核對 hardware／driver）。"
        bmeta["notes"] = (old_notes + "；" + note) if old_notes else note
        _write_json_atomic(dest_board / "board.json", bmeta)

        cloned_project = None
        if trec is not None:
            src_proj = _project_path(tb, trec["name"])
            if src_proj.is_dir():
                shutil.copytree(src_proj, dest_project)
                pj = _read_json(dest_project / "project.json")
                pj["name"] = name
                pj["hardware"] = f"{chip_dir}/{name}"
                pj["default"] = True
                _migrate_legacy_flags(pj)
                validate_project_flag_deps(project_flags(pj))
                pj["seed"] = project_seed_names(dest_project)
                _write_json_atomic(dest_project / "project.json", pj)
                cloned_project = name
    except Exception:
        if dest_board.exists():
            shutil.rmtree(dest_board, ignore_errors=True)
        if dest_project.exists():
            shutil.rmtree(dest_project, ignore_errors=True)
        raise
    _refresh_catalog_meta()
    new_board = get_board(name)
    return {"board": new_board, "project": cloned_project}
