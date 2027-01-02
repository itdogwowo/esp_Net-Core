#!/usr/bin/env python3
"""USB 板標準工序：先備份 /data 檔案 → 建置 → NC4 OTA → 還原上傳 → 驗證。

已實機驗證：ESP32-S3-Control-Panel-F（USB-Serial-JTAG、ST7789、LVGL UI）。
流程刻意只做「檔案層級」備份（唔係整粒 flash dump）：
  1. 用 0x100D 找 NC4 節點（CID）；CP-F status 要單播。
  2. 0x200B FILE_SCAN 重建 /data 索引 → 下載 manifest → 逐檔下載＋核 SHA-256。
  3. 用 make.py 建置（預設 --fresh）→ 取最新 app image。
  4. tools/ota.py --addr <CID> 推上板；等重開後 status sys 對 fw／app hash。
  5. 新版 firmware 若 fw_hash 一變會 factory reset /data；之後把備份檔案上傳回原位。
     ★ 已知遷移：
       - ui.json 舊 start="control_panel" → "pixel_controller"；categories 跟新版預設（丟舊 control）
       - cache/ui_registry.ncr 係舊 cache 檔名，新 firmware 用 ui_registry.ncst；略過唔上傳
       - config/tasks.json 新 firmware 可能自動補新 task 條目（舊條目保留即可）
  6. 逐檔 confirm、reboot；FILE_SCAN 後逐檔對 SHA-256，並檢查 display.ui.page。
     ⚠ firmware 自己重建嘅 cache（/cache/ui_registry.ncst、/cache/cfg.ncst、/cache/tft.ncst）
     唔會同備份 SHA 一樣（例如新字型／新 UI hash 會令 ui_registry 重建）；視為容忍，
     唔當還原失敗。

用法（喺 repo root 跑）：
  python3 tools/board_update.py --port /dev/cu.usbmodemXXXX update --yes
  python3 tools/board_update.py --port /dev/cu.usbmodemXXXX backup
  python3 tools/board_update.py --port /dev/cu.usbmodemXXXX restore --backup <dir> --yes
  python3 tools/board_update.py selftest

⚠ update／restore 會寫板；update 換版會 factory reset /data。冇 --yes 時會要求互動確認；
  非 TTY 一定要明示 --yes。更新前會先做完整檔案備份，備份留在
  artifacts/backup/<board>_<mac>_<timestamp>/（artifacts 已 gitignore）。
"""
from __future__ import annotations

import argparse
import copy
import datetime as dt
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ROOT / "tools"
DEFAULT_BOARD = "ESP32-S3-Control-Panel-F"
DEFAULT_IDF = Path.home() / "esp" / "esp-idf"
TOOL_VERSION = 1

# 新 firmware 已刪／改名嘅 cache：唔上傳（舊檔仍留在備份）
SKIP_RESTORE = {
    "/cache/ui_registry.ncr": "新 firmware 用 /cache/ui_registry.ncst；舊 .ncr 會自動清走",
}

# UI 頁面 id 遷移（舊 → 新）。新 firmware 已冇 control_panel（併入 pixel_controller）。
UI_PAGE_ALIASES = {
    "control_panel": "pixel_controller",
}


class UpdateError(RuntimeError):
    """工序失敗：訊息要可以直接俾用家睇。"""


def log(msg: str) -> None:
    print(msg, flush=True)


def sh(cmd, *, env=None, timeout=None, check=True, cwd=ROOT):
    """跑 subprocess 並 capture text；失敗時只保留尾段，唔會刷版。"""
    p = subprocess.run(
        [str(x) for x in cmd],
        cwd=str(cwd),
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
    )
    if check and p.returncode != 0:
        detail = ((p.stdout or "") + "\n" + (p.stderr or "")).strip()
        raise UpdateError(
            f"指令失敗（rc={p.returncode}）：{' '.join(str(x) for x in cmd)}\n"
            + (detail[-3000:] if detail else "(冇輸出)")
        )
    return p


def json_from_output(out: str):
    """工具輸出前面可能夾住 log 行；由第一個 { 起搵一個完整 JSON。"""
    start = out.find("{")
    if start < 0:
        return None
    try:
        obj, _ = json.JSONDecoder().raw_decode(out[start:])
        return obj
    except json.JSONDecodeError:
        return None


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def hex_cid(cid: int) -> str:
    return f"0x{cid:04X}"


def find_single_port() -> str:
    ports = sorted(str(p) for p in Path("/dev").glob("cu.usbmodem*"))
    if not ports:
        raise UpdateError("搵唔到 /dev/cu.usbmodem*：請確認 USB 線／供電，或者用 --port 指定")
    if len(ports) > 1:
        raise UpdateError("有多過一個 USB 序列埠，請用 --port 指定：\n  " + "\n  ".join(ports))
    return ports[0]


def identify_nodes(port: str):
    p = sh(
        [sys.executable, TOOLS / "nc4_identify.py", "--port", port, "--json",
         "--timeout-ms", "800", "--rounds", "2"],
        check=False,
        timeout=60,
    )
    data = json_from_output(p.stdout or "")
    if p.returncode != 0 or not data or not data.get("nodes"):
        detail = ((p.stdout or "") + "\n" + (p.stderr or "")).strip()
        raise UpdateError("搵唔到 NC4 節點（板冇開機／USB 斷／port 錯？）：\n" + detail[-1200:])
    return data["nodes"]


def resolve_device(port: str, addr_arg):
    nodes = identify_nodes(port)
    if addr_arg is None:
        if len(nodes) != 1:
            raise UpdateError(
                f"搵到 {len(nodes)} 個 NC4 節點，請用 --addr 指定：" +
                "、".join(n["cid"] for n in nodes)
            )
        node = nodes[0]
    else:
        want = int(addr_arg, 0) if isinstance(addr_arg, str) else int(addr_arg)
        match = [n for n in nodes if int(n["cid_num"]) == want]
        if not match:
            raise UpdateError(f"NC4 掃描搵唔到 --addr {hex_cid(want)}；見到：" +
                              "、".join(n["cid"] for n in nodes))
        node = match[0]
    return {
        "port": port,
        "cid": int(node["cid_num"]),
        "mac": node.get("mac", ""),
        "fw": node.get("fw", ""),
        "app": node.get("app", ""),
        "up_s": node.get("up_s", ""),
        "role": node.get("role", ""),
    }


def nc4_status(port: str, cid: int, what: str, *, retries: int = 1):
    for attempt in range(retries):
        p = sh(
            [sys.executable, TOOLS / "nc4.py", "--port", port, "--addr", hex_cid(cid),
             "status", what],
            check=False,
            timeout=30,
        )
        data = json_from_output(p.stdout or "")
        if p.returncode == 0 and data:
            return data
        if attempt + 1 < retries:
            time.sleep(1.0)
    return None


def nc4_file(port: str, cid: int, *args, settle="0.4", timeout=120, check=True):
    return sh(
        [sys.executable, TOOLS / "nc4_file.py", "--port", port, "--addr", hex_cid(cid),
         "--settle", str(settle), *args],
        check=check,
        timeout=timeout,
    )


def nc4_raw(port: str, cid: int, cmd: str, payload: str = ""):
    return sh(
        [sys.executable, TOOLS / "nc4.py", "--port", port, "--addr", hex_cid(cid),
         "raw", cmd, payload],
        check=False,
        timeout=30,
    )


def nc4_reboot(port: str, cid: int):
    return sh(
        [sys.executable, TOOLS / "nc4.py", "--port", port, "--addr", hex_cid(cid), "reboot"],
        check=False,
        timeout=30,
    )


# ── NCMANIF（/cache/manifest.ncst）────────────────────────────────────────────
def parse_manifest_bytes(data: bytes):
    """驗 header、逐筆 CRC、乾淨 EOF；回 (entries, records)。

    entries: path -> {size, sha256, flags}（已套用 SET／DEL／FLAG）。
    """
    if len(data) < 16 or data[:8] != b"NCMANIF\0":
        raise UpdateError("manifest 唔係 NCMANIF（或太短）")
    ver = struct.unpack_from("<H", data, 8)[0]
    if ver != 1:
        raise UpdateError(f"manifest 版本唔支援：{ver}")
    off = 16
    records = 0
    entries: dict[str, dict] = {}
    while off < len(data):
        if off + 3 > len(data):
            raise UpdateError("manifest 截斷（record header）")
        typ = data[off]
        plen = struct.unpack_from("<H", data, off + 1)[0]
        body_start = off
        off += 3
        if off + plen > len(data):
            raise UpdateError("manifest 截斷（path）")
        try:
            path = data[off:off + plen].decode("utf-8")
        except UnicodeDecodeError as e:
            raise UpdateError(f"manifest path 唔係 UTF-8：{e}") from e
        off += plen
        if not path.startswith("/") or any(p == ".." for p in path.split("/")):
            raise UpdateError(f"manifest path 唔合法：{path!r}")
        paylen = {1: 37, 2: 0, 3: 1}.get(typ)
        if paylen is None:
            raise UpdateError(f"manifest record type 唔識：{typ}")
        if off + paylen + 4 > len(data):
            raise UpdateError(f"manifest 截斷（{path}）")
        body = data[body_start:off + paylen]
        payload = data[off:off + paylen]
        crc = struct.unpack_from("<I", data, off + paylen)[0]
        off += paylen + 4
        if (zlib.crc32(body) & 0xFFFFFFFF) != crc:
            raise UpdateError(f"manifest CRC 錯：{path}")
        if typ == 1:
            size = struct.unpack_from("<I", payload, 0)[0]
            sha = payload[4:36].hex()
            entries[path] = {"size": size, "sha256": sha, "flags": payload[36]}
        elif typ == 2:
            entries.pop(path, None)
        else:
            if path in entries:
                entries[path]["flags"] = payload[0]
        records += 1
    return entries, records


def fetch_manifest(port: str, cid: int, dest: Path):
    """叫 FILE_SCAN，等板重建索引，再下載 manifest；失敗重試。"""
    dest.parent.mkdir(parents=True, exist_ok=True)
    last_err = None
    for attempt in range(3):
        nc4_raw(port, cid, "0x200B", "00")
        time.sleep(2.5 if attempt == 0 else 3.0)
        p = nc4_file(port, cid, "get", "/cache/manifest.ncst", str(dest), settle="0.4",
                     timeout=60, check=False)
        if p.returncode == 0 and dest.exists():
            try:
                entries, records = parse_manifest_bytes(dest.read_bytes())
                if entries or records == 0:
                    return entries, records
                last_err = "manifest valid but 0 entries"
            except UpdateError as e:
                last_err = str(e)
        else:
            last_err = ((p.stdout or "") + p.stderr).strip()[-500:]
        time.sleep(1.0)
    raise UpdateError(f"拎唔到有效 manifest：{last_err}")


# ── 備份 ───────────────────────────────────────────────────────────────────────
def backup_device(port: str, dev: dict, board: str, project: str, out_dir: Path | None):
    cid = dev["cid"]
    stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    safe_mac = dev["mac"].replace(":", "-").lower() or "unknown-mac"
    if out_dir is None:
        final_dir = ROOT / "artifacts" / "backup" / f"{board}_{safe_mac}_{stamp}"
    else:
        final_dir = Path(out_dir).expanduser()
        if not final_dir.is_absolute():
            final_dir = ROOT / final_dir
    if final_dir.exists():
        raise UpdateError(f"備份目錄已存在，唔覆蓋：{final_dir}")
    work = final_dir.with_name(final_dir.name + ".partial")
    if work.exists():
        raise UpdateError(f"上次未完成嘅備份目錄仍在（請先睇／移走）：{work}")
    work.mkdir(parents=True)
    log(f"[backup] 目標：{dev['mac']}（CID {hex_cid(cid)}，fw={dev['fw']} app={dev['app']}）")
    log(f"[backup] 寫入：{final_dir}")

    entries, records = fetch_manifest(port, cid, work / "manifest.ncst")
    files_meta = []
    total = 0
    for path in sorted(entries):
        e = entries[path]
        rel = path.lstrip("/")
        local = work / "data" / rel
        local.parent.mkdir(parents=True, exist_ok=True)
        p = nc4_file(port, cid, "get", path, str(local), settle="0.4", timeout=120, check=False)
        if p.returncode != 0 or not local.exists():
            raise UpdateError(f"下載失敗 {path}：{((p.stdout or '') + p.stderr).strip()[-500:]}")
        size = local.stat().st_size
        sha = sha256_file(local)
        if size != e["size"] or sha != e["sha256"]:
            raise UpdateError(
                f"備份校驗失敗 {path}：size {size}/{e['size']} sha {sha}/{e['sha256']}"
            )
        files_meta.append({"path": path, "size": size, "sha256": sha,
                           "file": f"data/{rel}"})
        total += size
        log(f"[backup] OK {path}（{size} B）")

    sysd = nc4_status(port, cid, "sys", retries=2) or {}
    sysd = sysd.get("sys", {})
    meta = {
        "tool": "board_update.py",
        "tool_version": TOOL_VERSION,
        "created": dt.datetime.now().astimezone().isoformat(timespec="seconds"),
        "board": board,
        "project": project,
        "port": port,
        "cid": hex_cid(cid),
        "mac": dev["mac"],
        "fw_before": sysd.get("fw", dev.get("fw", "")),
        "app_before": sysd.get("app", dev.get("app", "")),
        "idf": sysd.get("idf", ""),
        "manifest_records": records,
        "file_count": len(files_meta),
        "total_bytes": total,
        "files": files_meta,
    }
    (work / "meta.json").write_text(json.dumps(meta, ensure_ascii=False, indent=2) + "\n",
                                     encoding="utf-8")
    # checksum 檔覆蓋所有備份內容（唔包自己）
    lines = []
    for f in sorted(p for p in work.rglob("*") if p.is_file()):
        lines.append(f"{sha256_file(f)}  {f.relative_to(work).as_posix()}")
    (work / "SHA256SUMS").write_text("\n".join(lines) + "\n", encoding="utf-8")
    work.rename(final_dir)
    log(f"[backup] 完成：{len(files_meta)} 個檔案、{total} B、manifest records={records}")
    return final_dir, meta


# ── UI json 遷移 ──────────────────────────────────────────────────────────────
def _ui_dirs(board: str):
    """目前 firmware 的 UI 設計檔（同 repo build 同一份）。"""
    return ROOT / "firmware" / "components" / "ui" / "lvgl"


def migrate_ui_json(raw: bytes) -> tuple[bytes, dict | None]:
    """舊 ui.json → 新版可用。回 (bytes, info)；info=None 表示冇需要改。

    原則：保留舊檔其他欄位；start 經 alias 對新版頁面 id；categories 跟新版預設
    （舊 firmware 有 control category，新 firmware 已刪）。
    """
    try:
        old = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as e:
        raise UpdateError(f"備份 ui.json 唔係合法 UTF-8 JSON：{e}") from e
    if not isinstance(old, dict):
        raise UpdateError("備份 ui.json 唔係 JSON object")
    ui_dir = _ui_dirs(DEFAULT_BOARD)
    template_path = ui_dir / "ui.json"
    try:
        template = json.loads(template_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as e:
        raise UpdateError(f"讀唔到目前 firmware UI 範本 {template_path}：{e}") from e
    page_ids = set()
    pages_dir = ui_dir / "pages"
    if pages_dir.is_dir():
        for p in pages_dir.glob("*.json"):
            try:
                d = json.loads(p.read_text(encoding="utf-8"))
                pid = (d.get("meta") or {}).get("id")
                if pid:
                    page_ids.add(pid)
                page_ids.add(p.stem)
            except Exception:
                continue
    new = copy.deepcopy(old)
    # 補上新版先有嘅欄位
    for k, v in template.items():
        new.setdefault(k, copy.deepcopy(v))
    info = None
    old_start = old.get("start")
    if isinstance(old_start, str) and old_start:
        mapped = UI_PAGE_ALIASES.get(old_start, old_start)
        if not page_ids or mapped in page_ids:
            new["start"] = mapped
            if mapped != old_start:
                info = {"old_start": old_start, "new_start": mapped}
                log(f"[migrate] ui.json start：{old_start} → {mapped}")
        else:
            # 舊 start 在新 firmware 冇呢頁：保持 template 的 fallback start，但講明。
            fallback = template.get("start", "launcher")
            new["start"] = fallback
            info = {"old_start": old_start, "new_start": fallback, "reason": "page-not-found"}
            log(f"[migrate] ⚠ ui.json start={old_start!r} 新版冇呢頁 → 用 {fallback!r}")
    if "categories" in template:
        new["categories"] = copy.deepcopy(template["categories"])
    out = (json.dumps(new, ensure_ascii=False, indent=2) + "\n").encode("utf-8")
    if out == raw:
        return raw, None
    return out, info


# ── 還原 ───────────────────────────────────────────────────────────────────────
def _safe_rel(root: Path, path: Path) -> str:
    rel = path.relative_to(root).as_posix()
    if rel.startswith("/") or any(part == ".." for part in rel.split("/")):
        raise UpdateError(f"備份路徑唔安全：{rel!r}")
    return rel


def load_backup_files(backup_dir: Path):
    """讀備份目錄；支援新 layout（data/）與舊 layout（config/... 喺根）。"""
    if not backup_dir.is_dir():
        raise UpdateError(f"備份目錄唔存在：{backup_dir}")
    root = backup_dir / "data"
    if not root.is_dir():
        # 舊 layout：根目錄有 config/pixel/ui/cache，另加 manifest.ncst/SHA256SUMS 等
        root = backup_dir
    files = {}
    for p in sorted(root.rglob("*")):
        if not p.is_file():
            continue
        rel = _safe_rel(root, p)
        if root == backup_dir and "/" not in rel:
            continue  # 舊 layout 的根層 manifest／checksum／meta 唔係 /data 檔案
        files["/" + rel] = p
    if not files:
        raise UpdateError(f"備份目錄冇檔案：{backup_dir}")
    return files


def expected_after_migration(path: str, local: Path):
    """回 (upload_bytes_or_None(用原檔), expected_sha, note)。"""
    raw = local.read_bytes()
    if path == "/ui/ui.json":
        new, info = migrate_ui_json(raw)
        if new == raw:
            return None, hashlib.sha256(new).hexdigest(), "unchanged"
        return new, hashlib.sha256(new).hexdigest(), ("migrated:" + (info or {}).get("new_start", ""))
    return None, hashlib.sha256(raw).hexdigest(), "unchanged"


# Firmware reboot 後自己重建嘅 cache：備份只作種子，SHA 同舊備份唔同係正常。
DERIVED_CACHE_PATHS = {
    "/cache/ui_registry.ncst",
    "/cache/cfg.ncst",
    "/cache/tft.ncst",
}


def confirm_or_fail(yes: bool, prompt: str):
    if yes:
        return
    if sys.stdin.isatty():
        ans = input(prompt + " [y/N] ").strip().lower()
        if ans in ("y", "yes"):
            return
    raise UpdateError("未確認（要加 --yes 或互動輸入 y）；冇寫任何板。")


def wait_for_boot(port: str, cid: int, expected_app: str | None = None,
                  expected_version: str | None = None, timeout: float = 90.0):
    t0 = time.time()
    last = None
    while time.time() - t0 < timeout:
        data = nc4_status(port, cid, "sys", retries=1)
        if data:
            s = data.get("sys", {})
            app = str(s.get("app", "")).lower()
            fw = str(s.get("fw", ""))
            last = f"fw={fw} app={app}"
            ok_app = (not expected_app) or app == expected_app.lower()
            ok_ver = (not expected_version) or fw == expected_version
            if ok_app and ok_ver:
                return s
        time.sleep(2.0)
    raise UpdateError(f"等板重開超時（{timeout:.0f}s）；最後狀態：{last}")


def restore_backup(port: str, cid: int, backup_dir: Path, *, board: str,
                   do_reboot: bool = True, yes: bool = False):
    files = load_backup_files(backup_dir)
    plan = []
    for path in sorted(files):
        local = files[path]
        raw_sha = sha256_file(local)
        if path in SKIP_RESTORE:
            log(f"[restore] 略過 {path}：{SKIP_RESTORE[path]}")
            continue
        upload_bytes, expected_sha, note = expected_after_migration(path, local)
        plan.append({"path": path, "local": local, "upload_bytes": upload_bytes,
                     "expected_sha": expected_sha, "note": note,
                     "raw_sha": raw_sha})
    ui_plan = next((x for x in plan if x["path"] == "/ui/ui.json"), None)
    expected_start = None
    if ui_plan is not None:
        try:
            expected_start = json.loads(
                (ui_plan["upload_bytes"] or ui_plan["local"].read_bytes()).decode()
            ).get("start")
        except Exception:
            expected_start = None
    log(f"[restore] {backup_dir}：{len(plan)} 個檔案會上傳（{len(files) - len(plan)} 個略過）")
    if not yes:
        confirm_or_fail(yes, f"確定上傳 {len(plan)} 個檔案到 CID {hex_cid(cid)} 並"
                            + ("重新開機？" if do_reboot else "寫入？"))
    with tempfile.TemporaryDirectory(prefix="board_update_") as tmp:
        tmp_path = Path(tmp)
        # 1) upload
        for item in plan:
            path = item["path"]
            if item["upload_bytes"] is not None:
                src = tmp_path / "ui.json"
                src.write_bytes(item["upload_bytes"])
            else:
                src = item["local"]
            p = nc4_file(port, cid, "put", str(src), path, settle="0.4", timeout=180, check=False)
            if p.returncode != 0:
                raise UpdateError(f"上傳失敗 {path}：{((p.stdout or '') + p.stderr).strip()[-600:]}")
            log(f"[restore] put OK {path}（{item['note']}）")
        # 2) confirm（清 .bak，正式生效）
        for item in plan:
            p = nc4_file(port, cid, "confirm", item["path"], settle="0.4", timeout=60, check=False)
            if p.returncode != 0:
                raise UpdateError(f"confirm 失敗 {item['path']}：{((p.stdout or '') + p.stderr).strip()[-400:]}")
        if not do_reboot:
            log("[restore] 已寫入但未 reboot；UI／pixel 變更要 reboot 先生效。")
            return {"uploaded": len(plan), "verified": None, "expected_start": expected_start}
        log("[restore] reboot…")
        nc4_reboot(port, cid)
        time.sleep(7.0)
        wait_for_boot(port, cid, timeout=60)

    # 3) reboot 後：FILE_SCAN→驗每檔；特殊容忍 firmware 自動補 tasks.json
    with tempfile.TemporaryDirectory(prefix="board_update_verify_") as tmp:
        tmp_path = Path(tmp)
        manifest = tmp_path / "manifest.ncst"
        entries, _records = fetch_manifest(port, cid, manifest)
        log(f"[verify] manifest：{len(entries)} 個檔案")
        ok = 0
        tolerated = []
        mismatches = []
        for item in plan:
            path = item["path"]
            if item["path"] == "/cache/ui_registry.ncr":
                continue
            out = tmp_path / ("f" + path.replace("/", "__"))
            p = nc4_file(port, cid, "get", path, str(out), settle="0.4", timeout=120, check=False)
            if p.returncode != 0 or not out.exists():
                mismatches.append(f"{path}：讀取失敗")
                continue
            actual = out.read_bytes()
            a_sha = hashlib.sha256(actual).hexdigest()
            if a_sha == item["expected_sha"]:
                ok += 1
                continue
            if path in DERIVED_CACHE_PATHS:
                tolerated.append(path)
                log(f"[verify] {path}：firmware 重建 cache（容忍；舊 {item['expected_sha'][:12]}… → 新 {a_sha[:12]}…）")
                continue
            if path == "/config/tasks.json":
                try:
                    old_doc = json.loads(item["local"].read_text(encoding="utf-8"))
                    new_doc = json.loads(actual.decode("utf-8"))
                    old_tasks = {t.get("name"): t for t in old_doc.get("tasks", []) if isinstance(t, dict)}
                    new_tasks = {t.get("name"): t for t in new_doc.get("tasks", []) if isinstance(t, dict)}
                    bad = [n for n, t in old_tasks.items()
                           if n not in new_tasks or any(
                               new_tasks[n].get(k) != t.get(k) for k in ("level", "affinity", "prio")
                           )]
                    if not bad:
                        ok += 1
                        log("[verify] config/tasks.json：新 firmware 自動補 task 條目；舊條目全部保留（容忍）")
                        continue
                except Exception as e:
                    mismatches.append(f"tasks.json：JSON 解析失敗 {e}")
                    continue
            mismatches.append(f"{path}：sha {a_sha[:16]}… != {item['expected_sha'][:16]}…")
        # 4) UI 起始頁（有 display 才驗）
        ui_ok = None
        if expected_start:
            disp = nc4_status(port, cid, "display", retries=2)
            if disp:
                d = disp.get("display", {})
                ui = d.get("ui", {})
                page = ui.get("page")
                errs = ui.get("errors")
                ui_ok = (page == expected_start and errs == 0)
                log(f"[verify] display.ui.page={page!r}（期望 {expected_start!r}）、"
                    f"errors={errs}、font={ui.get('font')!r}")
                if not ui_ok:
                    mismatches.append(f"display.ui：page={page!r} errors={errs}（期望 {expected_start!r}/0）")
        log(f"[verify] 檔案 {ok}/{len(plan)} 對 SHA-256" +
            (f"；{len(tolerated)} 個 firmware 重建 cache 容忍" if tolerated else "") +
            ("；UI OK" if ui_ok else ""))
        if mismatches:
            raise UpdateError("還原後驗證失敗：\n  " + "\n  ".join(mismatches))
    return {"uploaded": len(plan), "verified": ok, "expected_start": expected_start}


# ── image 版本／ELF hash ───────────────────────────────────────────────────────
def read_image_info(path: Path):
    """由 ESP32 app image 讀 PROJECT_VER 同 app ELF SHA-256（status sys 的 app 前 8 hex）。"""
    data = path.read_bytes()
    desc_off = 0x20
    magic = struct.unpack_from("<I", data, desc_off)[0] if len(data) >= desc_off + 4 else 0
    if magic != 0xABCD5432:
        raise UpdateError(f"{path} 唔似 ESP-IDF app image（desc magic={magic:#x}）")
    version = data[desc_off + 0x10:desc_off + 0x30].split(b"\0", 1)[0].decode("ascii", "replace")
    elf_sha = data[desc_off + 0x90:desc_off + 0xB0].hex()
    file_sha = sha256_file(path)
    return {"version": version, "app_hash": elf_sha[:8], "elf_sha256": elf_sha,
            "file_sha256": file_sha, "size": len(data)}


def build_image(board: str, project: str | None, incremental: bool, image: str | None):
    if image:
        p = Path(image).expanduser()
        if not p.is_absolute():
            p = ROOT / p
        if not p.is_file():
            raise UpdateError(f"--image 唔存在：{p}")
        return p
    idf = os.environ.get("IDF_PATH") or (str(DEFAULT_IDF) if DEFAULT_IDF.is_dir() else "")
    if not idf or not Path(idf).is_dir():
        raise UpdateError(
            "搵唔到 ESP-IDF：請設定 IDF_PATH（例：IDF_PATH=$HOME/esp/esp-idf）"
        )
    env = os.environ.copy()
    env["IDF_PATH"] = idf
    cmd = [sys.executable, ROOT / "make.py", "build", board]
    if project:
        cmd += ["--project", project]
    if not incremental:
        cmd += ["--fresh"]
    log("[build] " + " ".join(str(x) for x in cmd) + f"（IDF_PATH={idf}）")
    t0 = time.time()
    p = sh(cmd, env=env, timeout=1800, check=False)
    if p.returncode != 0:
        raise UpdateError("build 失敗：\n" + (((p.stdout or "") + "\n" + (p.stderr or "")).strip()[-3000:]))
    log("[build] 完成：" + " ".join((p.stdout or "").strip().splitlines()[-2:]))
    candidates = []
    for name in (f"{board}__{project}.bin" if project else None, f"{board}__{board}.bin",
                 f"{board}.bin"):
        if not name:
            continue
        f = ROOT / "artifacts" / name
        if f.is_file() and f.stat().st_mtime >= t0 - 5:
            candidates.append(f)
    if not candidates:
        raise UpdateError("build 成功但搵唔到最新 app image（artifacts/…bin）")
    return max(candidates, key=lambda f: f.stat().st_mtime)


def update_flow(args):
    port = args.port or find_single_port()
    log(f"[1/8] 識別裝置（{port}）")
    dev = resolve_device(port, args.addr)
    cid = dev["cid"]
    log(f"      MAC={dev['mac']} CID={hex_cid(cid)} fw={dev['fw']} app={dev['app']}")
    project = args.project or args.board
    if args.dry_run:
        log(f"[dry-run] 會備份 /data → artifacts/backup/{args.board}_{dev['mac'].replace(':','-').lower()}_<time>/")
        log(f"[dry-run] 會 build {args.board}（{'incremental' if args.incremental else 'fresh'}）→ OTA → 還原 → reboot／驗證")
        log("[dry-run] 冇寫入板、冇 build。")
        return 0

    confirm_or_fail(
        args.yes,
        f"這會 OTA 新 firmware 到 {dev['mac']}（CID {hex_cid(cid)}）；"
        "如果 fw_hash 一變，/data 會 factory reset（會先完整備份 /data）。繼續？",
    )

    log("[2/8] 備份 /data 檔案（FILE_SCAN→manifest→逐檔下載）")
    backup_dir, meta = backup_device(port, dev, args.board, project, args.backup_dir)
    log(f"      備份：{backup_dir}（{meta['file_count']} 檔，{meta['total_bytes']} B）")

    log("[3/8] 建置新 firmware")
    image_path = build_image(args.board, project, args.incremental, args.image)
    info = read_image_info(image_path)
    log(f"      image={image_path} {info['size']} B sha256={info['file_sha256']}")
    log(f"      version={info['version']} app_hash={info['app_hash']}")

    log("[4/8] NC4 OTA 推上板（unbuffered 直寫；會先抹目標 OTA 分區）")
    p = sh([sys.executable, TOOLS / "ota.py", "--port", port, "--addr", hex_cid(cid),
            str(image_path)], timeout=900, check=False)
    if p.returncode != 0:
        raise UpdateError("OTA 失敗：\n" + (((p.stdout or "") + "\n" + (p.stderr or "")).strip()[-2500:]))
    tail = (p.stdout or "").replace("\r", "\n").strip().splitlines()
    for line in tail[-5:]:
        log("      " + line)

    log("[5/8] 等新 firmware 重開（status sys 對 fw／app hash；factory reset 由新 firmware 做）")
    s = wait_for_boot(port, cid, expected_version=info["version"],
                      expected_app=info["app_hash"], timeout=120)
    log(f"      新板狀態：fw={s.get('fw')} app={s.get('app')} up_s={s.get('up_s')} rst={s.get('rst')}")
    time.sleep(2.0)

    log("[6/8] 還原 /data 檔案（ui.json 遷移；舊 ui_registry.ncr 由新 firmware 管理）")
    restore_backup(port, cid, backup_dir, board=args.board, do_reboot=True, yes=True)

    log("[7/8] 最後狀態")
    s = wait_for_boot(port, cid, expected_version=info["version"],
                      expected_app=info["app_hash"], timeout=60)
    disp = nc4_status(port, cid, "display", retries=2)
    if disp:
        d = disp.get("display", {})
        ui = d.get("ui", {})
        log(f"      page={ui.get('page')} errors={ui.get('errors')} font={ui.get('font')} "
            f"draws={d.get('draws')} fail={d.get('fail')}")

    log("[8/8] 完成")
    log(f"  備份：{backup_dir}")
    log(f"  映像：{image_path}（fw={info['version']} app={info['app_hash']}）")
    log(f"  板：{dev['mac']}（CID {hex_cid(cid)}）")
    return 0


def backup_flow(args):
    port = args.port or find_single_port()
    dev = resolve_device(port, args.addr)
    out = args.out
    bdir, meta = backup_device(port, dev, args.board, args.project or args.board, out)
    log(f"備份完成：{bdir}")
    return 0


def restore_flow(args):
    port = args.port or find_single_port()
    dev = resolve_device(port, args.addr)
    bdir = Path(args.backup).expanduser()
    if not bdir.is_absolute():
        bdir = ROOT / bdir
    report = restore_backup(port, dev["cid"], bdir, board=args.board,
                            do_reboot=not args.no_reboot, yes=args.yes)
    log(f"還原／驗證完成：{report}")
    return 0


# ── selftest（唔使板）──────────────────────────────────────────────────────────
def cmd_selftest():
    # 1) manifest parser：header + SET + FLAG + DEL + CRC
    def rec_set(path, size, sha, flags):
        body = struct.pack("<BH", 1, len(path.encode())) + path.encode() + \
               struct.pack("<I", size) + bytes.fromhex(sha) + bytes([flags])
        return body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)

    def rec_flag(path, flags):
        body = struct.pack("<BH", 3, len(path.encode())) + path.encode() + bytes([flags])
        return body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)

    def rec_del(path):
        body = struct.pack("<BH", 2, len(path.encode())) + path.encode()
        return body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)

    sha = "00" * 32
    raw = b"NCMANIF\0" + struct.pack("<HH", 1, 0) + b"\0\0\0\0"
    raw += rec_set("/a.txt", 3, sha, 1) + rec_flag("/a.txt", 0) + rec_set("/b", 9, sha, 1) + rec_del("/b")
    entries, recs = parse_manifest_bytes(raw)
    assert recs == 4 and entries == {"/a.txt": {"size": 3, "sha256": sha, "flags": 0}}, entries
    # 2) ui.json migration
    old = json.dumps({"_x": 1, "start": "control_panel", "refresh_ms": 16,
                      "categories": [{"id": "control", "title": "控制"},
                                     {"id": "pixel", "title": "燈效", "icon": "lightbulb", "order": 20}]}).encode()
    newb, info = migrate_ui_json(old)
    new = json.loads(newb)
    assert new["start"] == "pixel_controller" and "_x" in new, new
    assert all(c.get("id") != "control" for c in new["categories"]), new["categories"]
    assert info and info["old_start"] == "control_panel", info
    # 3) image descriptor（合成）
    buf = bytearray(0x20 + 0x100)
    struct.pack_into("<I", buf, 0x20, 0xABCD5432)
    buf[0x30:0x30 + 6] = b"v-test"
    buf[0xB0:0xB0 + 32] = bytes(range(32))
    with tempfile.NamedTemporaryFile(suffix=".bin") as f:
        f.write(buf)
        f.flush()
        inf = read_image_info(Path(f.name))
        assert inf["version"] == "v-test" and inf["app_hash"] == bytes(range(4)).hex(), inf
    log("selftest OK（manifest parser／ui.json 遷移／image descriptor）")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="USB 序列埠（唔填：只有一個 /dev/cu.usbmodem* 時自動用）")
    ap.add_argument("--addr", help="NC4 CID（例如 0x912C；唔填自動由 0x100D identify）")
    ap.add_argument("--board", default=DEFAULT_BOARD, help=f"board/project（預設 {DEFAULT_BOARD}）")
    ap.add_argument("--project", default=None, help="project 名（預設同 board）")
    sub = ap.add_subparsers(dest="cmd", required=True)
    up = sub.add_parser("update", help="備份→build→OTA→還原→驗證（標準全流程）")
    up.add_argument("--image", help="用指定 app image（跳過 build）")
    up.add_argument("--incremental", action="store_true", help="build 唔用 --fresh（預設 fresh）")
    up.add_argument("--backup-dir", help="備份輸出目錄（預設 artifacts/backup/…）")
    up.add_argument("--yes", action="store_true", help="確認會 OTA／factory reset／寫板")
    up.add_argument("--dry-run", action="store_true", help="只顯示計劃，唔寫板、唔 build")
    bp = sub.add_parser("backup", help="只備份 /data 檔案（唔 build、唔 OTA）")
    bp.add_argument("--out", help="備份輸出目錄")
    rp = sub.add_parser("restore", help="把備份上傳回板（含 ui.json 遷移）")
    rp.add_argument("--backup", required=True, help="備份目錄")
    rp.add_argument("--yes", action="store_true", help="確認寫板")
    rp.add_argument("--no-reboot", action="store_true", help="只上傳＋confirm，唔 reboot／唔驗證")
    sub.add_parser("selftest", help="唔使板，跑 parser／遷移／descriptor 自測")
    args = ap.parse_args(argv)
    try:
        if args.cmd == "selftest":
            return cmd_selftest()
        if args.cmd == "update":
            return update_flow(args)
        if args.cmd == "backup":
            return backup_flow(args)
        if args.cmd == "restore":
            return restore_flow(args)
        ap.error("未知指令")
    except UpdateError as e:
        print(f"❌ {e}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\n❌ 中斷（可能有未完成備份；重跑前先睇 artifacts/backup/*.partial）", file=sys.stderr)
        return 130


if __name__ == "__main__":
    raise SystemExit(main())
