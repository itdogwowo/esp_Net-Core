#!/usr/bin/env python3
"""ESP WebMaster —— 獨立 FastAPI 服務（唔依賴 mp_Net-Core）。

職責：開一條 CDC（或模擬裝置）、做 NC4 請求、將結果變成 REST/WS 給瀏覽器。
所有 device 操作經一把 lock 序列化（NC4 係一條線）。

檔案主路徑係 CDC FAT（0x2001–0x200B）：冇 USB driver 的 MCU 都通。
`/api/drive/*` 只係有 USB 的板子的可選 MSC 捷徑。
"""
from __future__ import annotations

import asyncio
import json
import os
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path
from typing import Any

from fastapi import Body, FastAPI, Header, HTTPException, Query, WebSocket, WebSocketDisconnect
from fastapi.responses import FileResponse, JSONResponse, RedirectResponse, Response
from fastapi.staticfiles import StaticFiles

import container
import env
import events
import files
import flash
import formatting
import nc4
import ncbin
import nccachedict
import ota
import scripts
import server_ctl
import settings
import web_catalog
import wsl_env
from link import LinkError, SerialLink, SimLink, find_board_port, is_likely_board, list_ports
from sim import SimDevice

BASE_DIR = Path(__file__).resolve().parent
STATIC_DIR = BASE_DIR / "static"

# 目錄結構（2026-11-18 起）：
#   <repo>/web_tools/                 ← 啟動腳本（web.sh / web.ps1 / WebMaster.bat…）
#   <repo>/web_tools/webmaster/       ← 本檔所在（server＋static）
#   <repo>/                           ← repo 根（make.py / build.sh …）
# 「啟動」頁要同時列出呢兩個地方嘅腳本，所以帶兩條根（每次 request 現算，
# 測試會 monkeypatch REPO_ROOT）。
REPO_ROOT = Path(os.environ.get("ESPWM_REPO_ROOT") or BASE_DIR.parent.parent).resolve()
# 頁面燒錄請求的暫存映像（用完即刪）。env 可覆寫；測試會 monkeypatch 佢。
FLASH_DIR = Path(os.environ.get("ESPWM_FLASH_DIR") or (BASE_DIR / ".flashq"))

# ── LVGL Studio（/lvgl）：讀 web_tools/ui_design/（工具工作區；獨立於 firmware）、儲存設計變體 ──
LVGL_UI_DIR = Path(os.environ.get("ESPWM_UI_DIR") or (REPO_ROOT / "web_tools" / "ui_design"))
LVGL_VARIANTS_DIR = Path(os.environ.get("ESPWM_UI_VARIANTS") or (LVGL_UI_DIR / "variants"))
# 設計目標（HTML 設計稿）：一個項目＝一整個設計，項目內部有自己的分頁。
# 存 web_tools/ui_design/targets/<slug>/project.json ＋ pages/<id>.html；獨立於 firmware/ui_design 正式版本。
LVGL_TARGETS_DIR = Path(os.environ.get("ESPWM_UI_TARGETS") or (LVGL_UI_DIR / "targets"))
LVGL_TARGET_STARTER_HTML = """<!doctype html>
<html lang="zh-Hant">
<head>
<meta charset="utf-8">
<title>設計目標</title>
<style>
  html, body { margin: 0; width: 320px; height: 240px; overflow: hidden; }
  body { font-family: "PingFang TC", "Noto Sans TC", system-ui, sans-serif;
         background: #f2f5fa; color: #1f2937; }
  .screen { width: 320px; height: 240px; box-sizing: border-box;
            padding: 14px; display: flex; flex-direction: column; gap: 8px; }
  h1 { margin: 0; font-size: 18px; }
  .hint { margin: 0; color: #6b7280; font-size: 11px; line-height: 1.5; }
  .card { background: #fff; border: 1px solid #d7dee8; border-radius: 10px;
          padding: 8px 10px; display: flex; align-items: center; gap: 8px; font-size: 13px; }
  .card b { font-weight: 600; }
  .card .sub { color: #6b7280; font-size: 11px; margin-left: auto; }
  .row { display: flex; gap: 8px; }
  .btn { flex: 1; background: #2f7cf6; color: #fff; border-radius: 8px;
         padding: 8px 10px; font-size: 13px; text-align: center; }
  .btn.ghost { background: #fff; color: #1f2937; border: 1px solid #d7dee8; }
  ol { margin: 0; padding-left: 18px; color: #374151; font-size: 12px; line-height: 1.6; }
</style>
</head>
<body>
  <div class="screen">
    <h1>設計目標</h1>
    <p class="hint">用 HTML／CSS 直接畫 320×240 的畫面；傾好之後 agent 會照稿轉成
      LVGL JSON（ui_design/pages）。</p>
    <div class="card"><b>項目</b><span class="sub">每個項目可以有多個分頁</span></div>
    <div class="card"><b>分頁</b><span class="sub">上面 tabs 切換</span></div>
    <div class="row"><div class="btn">主要按鈕</div><div class="btn ghost">次要</div></div>
    <ol><li>改 HTML／CSS</li><li>預覽即時更新</li><li>自動儲存到 ui_design/targets/</li></ol>
  </div>
</body>
</html>
"""


def script_roots() -> list[Path]:
    """啟動腳本要掃嘅根：`<repo>/web_tools` 同 repo 根（後者放建置腳本）。"""
    return [REPO_ROOT / "web_tools", REPO_ROOT]


COMMANDS = [
    {"cmd": "0x1101", "name": "STATUS_GET", "fields": ["keys"]},
    {"cmd": "0x1103", "name": "STATUS_SET", "fields": ["json", "persist"]},
    {"cmd": "0x100F", "name": "REBOOT", "fields": ["delay_ms"]},
    {"cmd": "0x2001", "name": "FILE_BEGIN", "fields": ["file_id", "total", "chunk", "sha256", "path"]},
    {"cmd": "0x2002", "name": "FILE_CHUNK", "fields": ["file_id", "offset", "data"]},
    {"cmd": "0x2003", "name": "FILE_END", "fields": ["file_id"]},
    {"cmd": "0x2005", "name": "FILE_QUERY", "fields": ["path"]},
    {"cmd": "0x2007", "name": "FILE_READ", "fields": ["path", "offset", "length"]},
    {"cmd": "0x2008", "name": "FILE_CONFIRM", "fields": ["path"]},
    {"cmd": "0x2009", "name": "FILE_DELETE", "fields": ["path"]},
    {"cmd": "0x200A", "name": "FILE_UNDO", "fields": ["path"]},
    {"cmd": "0x200B", "name": "FILE_SCAN", "fields": ["target"]},
    {"cmd": "0xF060", "name": "MATRIX", "fields": ["op", "..."], "test": True},
    {"cmd": "0x221B", "name": "OTA_STATE", "fields": []},
]


class Device:
    """一個已連線的裝置：自己的 link、lock、log ring、session。"""

    def __init__(self, key: str, link, port: str, sim: bool):
        self.key = key
        self.link = link
        self.port = port
        self.sim = sim
        self.lock = threading.RLock()
        self.events = events.EventLog(4000)
        self.session = f"{int(time.time() * 1000):x}-{os.getpid():x}-{key}"


class BuildJob:
    """背景建置工作：累積 stdout 行、狀態、結果；UI 用 `since=` 增量讀。

    為什麼要背景：idf.py 一次 build 幾十秒到幾分鐘，sync POST 期間 UI 冇任何
    輸出。`POST /api/build/start` 即刻回，之後 `GET /api/build/job?since=N`
    逐次攞新行（同 `/api/env/install` 同一套 polling）。
    """

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._lines: list[str] = []
        self.running = False
        self.id: str | None = None
        self.started: float | None = None
        self.finished: float | None = None
        self.board = ""
        self.project = ""
        self.backend = ""
        self.backend_label = ""
        self.result: dict[str, Any] | None = None
        self.error: str | None = None

    def begin(self, board: str, project: str | None, backend: str,
              backend_label: str) -> None:
        with self._lock:
            self._lines = []
            self.running = True
            self.id = f"b-{int(time.time() * 1000)}"
            self.started = time.time()
            self.finished = None
            self.board = board
            self.project = project or ""
            self.backend = backend
            self.backend_label = backend_label
            self.result = None
            self.error = None

    def append(self, text: str) -> None:
        with self._lock:
            lines = str(text).replace("\r\n", "\n").splitlines()
            self._lines.extend(lines or [""])

    def finish(self, result: dict[str, Any] | None = None,
               error: str | None = None) -> None:
        with self._lock:
            self.running = False
            self.finished = time.time()
            self.result = result
            self.error = error

    def snapshot(self, since: int = 0) -> dict[str, Any]:
        with self._lock:
            total = len(self._lines)
            start = max(0, min(int(since or 0), total))
            lines = self._lines[start:]
            now = self.finished or time.time()
            elapsed = (round(now - self.started, 1) if self.started is not None
                       else None)
            return {
                "id": self.id, "running": self.running,
                "lines": lines, "total": total, "since": start,
                "elapsed": elapsed,
                "board": self.board, "project": self.project or None,
                "backend": self.backend, "backendLabel": self.backend_label,
                "result": self.result, "error": self.error,
                "started": self.started, "finished": self.finished,
            }


class State:
    def __init__(self, sim_root: Path | None):
        self._admin = threading.RLock()
        self.devices: dict[str, Device] = {}
        # 每個 port 學過嘅 cid（NC4 單播位址）。firmware 對同一個問者的
        # 0x100D 廣播點名有去重（回過就唔回）—— 重連時再問只會白等，
        # 而且「唔回」本身代表「上次已經答過」，所以先記住、再驗證。
        self.cids: dict[str, int] = {}
        self.active: str | None = None
        self._empty_events = events.EventLog(8)
        self._fallback_lock = threading.RLock()
        self.sim_root = sim_root or (BASE_DIR / ".simfs")
        self.loop: asyncio.AbstractEventLoop | None = None
        self.clients: set[WebSocket] = set()
        # 開機自動連線失敗的「人話」原因（例如埠被另一個程式佔用）；
        # 有值就代表「設定叫你連，但連唔到」，UI 要顯示出嚟，唔可以靜靜當冇事。
        self.autoconnect_error: str | None = None
        # 序列埠交接（頁面燒錄 esptool-js 用）：
        #   None = server 自己揸住個埠
        #   {"port": "COM20", "at": epoch, "device": key} = 交咗畀瀏覽器
        # 呢段時間 server **唔會**自己重開埠，否則會同瀏覽器搶。
        self.handover: dict[str, Any] | None = None
        # 頁面燒錄請求（AI 下指令 → 人按一下 → 瀏覽器燒 → 結果回給 AI）。
        # 為什麼要人呢一下：Web Serial 的 requestPort() 必須有 user gesture，
        # 呢個係瀏覽器安全模型，唔可以（亦唔應該）繞。所以 AI 只能「排隊請求」。
        self.flash_request: dict[str, Any] | None = None
        self.flash_history: list[dict[str, Any]] = []
        # 最近一次 /api/build 的結果：GET /api/build/info 會帶返去，UI reload 都知。
        self.last_build: dict[str, Any] | None = None
        # 同一時間只准一個 build：兩個 idf.py 一齊寫同一個 build dir 一定死。
        self.build_lock = threading.Lock()
        # UI 用 background build job（POST /api/build/start → GET /api/build/job）
        self.build_job = BuildJob()

    # ── 作用中裝置的 facade（現有 endpoint 不用逐個改）──
    @property
    def dev(self) -> Device | None:
        return self.devices.get(self.active) if self.active else None

    @property
    def link(self):
        return self.dev.link if self.dev is not None else None

    @property
    def port(self) -> str | None:
        return self.dev.port if self.dev is not None else None

    @property
    def is_sim(self) -> bool:
        return self.dev.sim if self.dev is not None else False

    @property
    def lock(self):
        return self.dev.lock if self.dev is not None else self._fallback_lock

    @property
    def events(self):
        return self.dev.events if self.dev is not None else self._empty_events

    @property
    def session(self) -> str:
        return self.dev.session if self.dev is not None else ""

    def device_list(self) -> list[dict[str, Any]]:
        return [{"device": d.key, "port": d.port, "sim": d.sim,
                 "connected": bool(d.link and d.link.connected),
                 "addr": (hex(d.link.addr) if d.link is not None else None),
                 "active": d.key == self.active}
                for d in self.devices.values()]

    def bind(self, d: Device) -> None:
        d.link.on_line = lambda text: self.log_line(d, text)
        d.link.on_frame = lambda cmd, payload: self.log_frame(d, cmd, payload)
        d.link.on_close = lambda reason: self.log_close(d, reason)

    def log_line(self, d: Device, text: str) -> None:
        ev = d.events.add("line", text, device=d.key)
        self.broadcast(ev)

    def log_frame(self, d: Device, cmd: int, payload: bytes) -> None:
        # 大型資料幀只記長度，避免把 16 KB payload 塞進 log ring。
        hexdata = payload.hex() if len(payload) <= 256 else ""
        ev = d.events.add("frame", cmd=f"0x{cmd:04X}", hex=hexdata,
                          len=len(payload), device=d.key)
        self.broadcast(ev)

    def log_close(self, d: Device, reason: str) -> None:
        self.broadcast({"type": "disconnected", "device": d.key, "reason": reason})

    def activity(self, actor: str, action: str, **detail: Any) -> None:
        d = self.dev
        if d is None:
            return
        ev = d.events.add("activity", actor=actor, action=action,
                          device=d.key, **detail)
        self.broadcast(ev)

    def broadcast(self, ev: dict[str, Any]) -> None:
        if self.loop is None or not self.clients:
            return
        if "device" not in ev and self.active:
            ev = {**ev, "device": self.active}

        async def go() -> None:
            for ws in list(self.clients):
                try:
                    await ws.send_json(ev)
                except Exception:
                    self.clients.discard(ws)

        try:
            asyncio.run_coroutine_threadsafe(go(), self.loop)
        except RuntimeError:
            pass

    def require(self):
        if self.link is None or not self.link.connected:
            if self.handover is not None:
                raise HTTPException(
                    status_code=409,
                    detail="序列埠已交畀瀏覽器（頁面燒錄中）。燒完之後按「交還序列埠」，"
                           "或者喺固件頁按「重新連線」。")
            raise HTTPException(status_code=409, detail="未連線：先去左邊揀 port")
        return self.link



def _json_or_none(payload: bytes):
    text = nc4.decode_str_u16(payload)
    if text is None:
        return None
    try:
        return json.loads(text)
    except json.JSONDecodeError:
        return None


def _merge_status_pages(pages: list[bytes]):
    """合併 firmware 逐 key 推嘅 STATUS_RSP 分頁（每頁多 1 B more + 2 B timeout）。"""
    merged: dict = {}
    got = False
    for page in pages:
        part = _json_or_none(page)
        if isinstance(part, dict):
            merged.update(part)
            got = True
    return merged if got else None


def _deep_copy_for_validate(d: dict) -> dict:
    import copy
    return copy.deepcopy(d)


def _merge_for_validate(d: dict) -> dict:
    """把「只寫了 env 的 local 設定」合併到預設上，才做 schema 驗證。"""
    import copy
    merged = copy.deepcopy(settings.DEFAULTS)
    _deep = settings._deep_merge
    return _deep(merged, d)


def _friendly_connect_error(port: str, e: Exception) -> str:
    """把「自動連線失敗」翻譯成人話（呢個位最易令人以為板壞）。"""
    text = str(e)
    low = text.lower()
    busy_hints = ("access is denied", "permissionerror", "拒絕存取", "存取被拒",
                  "busy", "cannot open", "could not open", "unable to open")
    if any(h in low for h in busy_hints) or any(h in text for h in busy_hints):
        return (f"連唔到 {port}：個埠好似被另一個程式佔用"
                f"（另一個 WebMaster／Arduino 監控／PuTTY？）。關掉佢再按「連線」。")
    if "timeout" in low:
        return f"連唔到 {port}：開埠 timeout。確認板已插好、驅動正常。"
    return f"連唔到 {port}：{text}"


def _identify_addr(link) -> int | None:
    """連線後用 0x100D 學裝置 cid，之後全部請求改用單播。

    2026-12-01 起 firmware 嘅**廣播查詢預設 DROP**（只剩 0x100D 廣播會回），
    所以 WebMaster 唔可以再用 0xFFFF 問 STATUS／FILE／OTA——會全部 timeout。
    呢個 handshake 係廣播，舊 firmware 唔識就冇回覆 → 維持廣播（向後兼容）。
    """
    # ver, reply_cid=FF, timeout_ms=0, **force=1**
    # force=1 係必要：firmware 對同一個問者的廣播點名有「回過就唔回」去重
    # （disc_ff_recent）。WebMaster 每次重連都係同一條 link → 唔 force 就
    # 永遠學唔到 cid，之後全部請求用廣播 → 全部 timeout（2026-12-07 實測）。
    # 只在「完全唔知 cid」時才叫用；force=1 清 firmware 的去重記錄，
    # 保證一定答（正常重連會先用記住的 cid，唔會行到這裡）。
    # ⚠ 點名前一定要**廣播**：換板／換 port 之後，`_probe_addr()` 會把 link.addr
    # 留在「記住的舊 cid」；唔清就會變成「用舊 cid 問新板」→ 三次都靜默 timeout，
    # 之後所有請求都打去舊 cid（2026-12-10 實測：舊板 0x912C → 新板 0x36D8，
    # WebMaster 重連卡死喺 addr=0x912c、status 全部 timeout）。
    link.addr = 0xFFFF
    req = bytes([1, 0xFF, 0xFF, 0x00, 0x00, 0x01])
    # 剛開 port 時第一幀可能未打通（USJ 要等 driver settle），單次失敗 = 之後所有
    # 請求都用廣播 = 全部 timeout（2026-12-07 實測：addr 停在 0xffff，連
    # FILE_QUERY 都回唔到）。所以重試 3 次、每次 1.5 s。
    for attempt in range(3):
        try:
            cmd, rsp = link.request(0x100D, req, expect={0x100E}, timeout=1.5)
        except LinkError:
            time.sleep(0.3)
            continue
        if cmd == 0x100E and len(rsp) >= 3:
            cid = rsp[1] | (rsp[2] << 8)
            if 0 < cid < 0xFFFF:
                return cid
        time.sleep(0.3)
    return None


def _probe_addr(link, cid: int) -> bool:
    """用記住的 cid 發一個最便宜的請求，確認對面仍然是同一部機。

    STATUS_GET sys ≈ 200 B，比再點名一次便宜；而且唔會撞到 0x100D 的去重
    （去重只記「廣播點名」，唔記普通單播請求）。
    """
    link.addr = cid
    try:
        cmd, _ = link.request(0x1101, nc4.str_u16("sys"),
                              expect={0x1102, 0x2010}, timeout=1.5)
    except LinkError:
        return False
    return cmd == 0x1102


def _connect(state: State, body: dict) -> dict:
    sim = bool(body.get("sim"))
    port = "sim" if sim else str(body.get("port") or "").strip()
    if not port:
        raise HTTPException(status_code=400, detail="缺 port")
    key = "sim" if sim else port

    with state._admin:
        d = state.devices.get(key)
        if d is not None and d.link is not None and d.link.connected:
            if bool(body.get("activate")):
                state.active = key
            return {"ok": True, "port": d.port, "sim": d.sim,
                    "device": d.key, "active": state.active,
                    "devices": state.device_list()}

        if d is not None and d.link is not None:
            try:
                d.link.close()
            except Exception:
                pass
            d.link = None

        try:
            if sim:
                link = SimLink(SimDevice(state.sim_root))
            else:
                link = SerialLink(port)
                # 廣播查詢會被新 firmware DROP，所以要有單播 cid：
                #   ① 先用記住的（重連最常見；「0x100D 唔回」不代表錯，
                #      只代表上次已經答過）；
                #   ② 驗證唔到（換機／換 port）才 force 重點名。
                cid = state.cids.get(key)
                if cid is not None and not _probe_addr(link, cid):
                    cid = None
                    link.addr = 0xFFFF     # probe 已把 addr 設成舊 cid；清返做廣播
                if cid is None:
                    cid = _identify_addr(link)
                if cid is not None:
                    link.addr = cid
                    state.cids[key] = cid
        except LinkError as e:
            raise HTTPException(status_code=400, detail=str(e))

        if d is None:
            d = Device(key, link, port, sim)
            state.devices[key] = d
        else:
            d.link = link
            d.port = port
            d.sim = sim
        state.bind(d)
        cur = state.dev
        cur_ok = cur is not None and cur.link is not None and cur.link.connected
        if bool(body.get("activate")) or state.active is None or not cur_ok:
            state.active = key
        state.broadcast({"type": "devices", "active": state.active,
                         "devices": state.device_list()})
    return {"ok": True, "port": d.port, "sim": d.sim,
            "device": d.key, "active": state.active,
            "devices": state.device_list()}


# ── 建置（repo 根 make.py）────────────────────────────────────────────
# 完整流程 =「改 /pixel → build → OTA → 讀 frame」。build 一定要喺 repo 根跑
# make.py（板子真相喺 ports/，project 選擇喺 ports/project/），所以由 server 用
# `sys.executable` 起子進程。**唔用 shell=True**：跨平台之外，board／project
# 都冇機會變成 shell 語法。
BUILD_TIMEOUT = 600.0          # 秒；任務要求最長 600s
BUILD_MAX_LINES = 4000         # 回傳行數上限（IDF build log 可以幾萬行）
BUILD_ARG_RE = re.compile(r"^[A-Za-z0-9._:/-]{1,160}$")
_ARTIFACT_TOKEN_RE = re.compile(r"([A-Za-z0-9_./\\-]+\.bin)")


def _as_text(value: Any) -> str:
    """TimeoutExpired.stdout 有時係 bytes（視 Python 版本）；統一轉字串。"""
    if value is None:
        return ""
    if isinstance(value, bytes):
        return value.decode("utf-8", "replace")
    return str(value)


def _read_json_file(path: Path) -> dict:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}
    return data if isinstance(data, dict) else {}


def _build_idf_candidates() -> list[tuple[Path, str]]:
    """跑 make.py 可能要用的 IDF 路徑＋來源（順序＝優先）。

    次序：`IDF_PATH` → settings 的 `env.idf_dir` → `~/esp/esp-idf` →
    `<repo>/.idf/esp-idf` → WebMaster env.py 的候選（非慣例位置）。
    呢個 function 只列「想試邊度」，係唔係真 IDF 由 `_looks_like_idf()` 判斷。
    """
    out: list[tuple[Path, str]] = []
    envdir = os.environ.get("IDF_PATH")
    if envdir:
        out.append((Path(envdir).expanduser(), "IDF_PATH"))
    try:
        conf, _used = settings.load(quiet=True)
        cfg_dir = (conf.get("env") or {}).get("idf_dir")
        if cfg_dir:
            out.append((Path(str(cfg_dir)).expanduser(), "settings.env.idf_dir"))
    except settings.SettingsError:
        pass
    except Exception:                       # 設定檔壞咗都唔應該令 build API 死
        pass
    out.append((Path.home() / "esp" / "esp-idf", "~/esp/esp-idf"))
    out.append((REPO_ROOT / ".idf" / "esp-idf", "<repo>/.idf/esp-idf"))
    try:
        for cand in env.idf_dir_candidates():
            out.append((Path(cand), "env.py 候選"))
    except Exception:
        pass
    seen: set[str] = set()
    uniq: list[tuple[Path, str]] = []
    for path, source in out:
        key = str(path)
        if key in seen:
            continue
        seen.add(key)
        uniq.append((path, source))
    return uniq


def _looks_like_idf(path: Path) -> bool:
    try:
        return path.is_dir() and (
            (path / "tools" / "idf.py").is_file()
            or (path / "export.sh").is_file()
            or (path / "export.ps1").is_file())
    except OSError:
        return False


def _resolve_build_idf() -> tuple[Path | None, str]:
    """第一個「似 IDF」的候選；冇就 (None, "")（make.py 自己會再報錯）。"""
    for path, source in _build_idf_candidates():
        if _looks_like_idf(path):
            return path, source
    return None, ""


def _build_backends(idf: Path | None) -> list[dict]:
    """兩類建置路徑：本機 make.py（Windows 入面用原生 idf.py）＋ WSL distro。

    `ok` 係「真係行得通」唔係「檔案存在」：Windows 上 make.py 以前用 bash、遇
    到 WSL E_ACCESSDENIED 即死；所以用 env.native_build_ready()（IDF python env
    ＋ bundled cmake/ninja）。WSL 就靠 wsl_env.probe() 的每個 distro 結果。
    """
    out: list[dict] = []
    make_py = Path(REPO_ROOT) / "make.py"
    if idf is None:
        local_ok, local_detail = False, "搵唔到 ESP-IDF（IDF_PATH／repo .idf／~/esp）"
    elif not make_py.is_file():
        local_ok, local_detail = False, "repo 根冇 make.py"
    elif os.name == "nt":
        local_ok, local_detail = env.native_build_ready(idf)
    else:
        local_ok, local_detail = True, str(idf)
    out.append({
        "id": "make",
        "label": "make.py（Windows 原生 IDF）" if os.name == "nt" else "make.py（export.sh）",
        "kind": "local",
        "ok": bool(local_ok),
        "detail": local_detail,
        "idf": str(idf) if idf is not None else None,
    })

    wsl_info = wsl_env.probe()
    for d in (wsl_info.get("distros") or []):
        idfs = d.get("idfs") or []
        first = idfs[0] if idfs else None
        ok = (bool(d.get("usable")) and first is not None
              and (Path(REPO_ROOT) / "make.py").is_file())
        if ok:
            detail = f"{first['path']}（{first['version']}）"
        else:
            detail = d.get("error") or "WSL 未準備好"
        vers = f" · WSL{d.get('version')}" if d.get("version") else ""
        out.append({
            "id": f"wsl:{d.get('name', '')}",
            "label": f"WSL · {d.get('name', '?')}{vers}",
            "kind": "wsl",
            "ok": ok,
            "detail": detail,
            "distro": d.get("name"),
            "idf": first["path"] if first else None,
            "idfVersion": first["version"] if first else None,
        })
    if wsl_info.get("supported") and not (wsl_info.get("distros") or []):
        out.append({
            "id": "wsl", "label": "WSL", "kind": "wsl", "ok": False,
            "detail": wsl_info.get("error") or "WSL 未安裝任何 distro",
            "distro": None, "idf": None,
        })
    return out


def _pick_build_backend(backends: list[dict], requested: str | None) -> dict | None:
    """揀 backend：指定嘅要 ok；auto＝**WSL 優先**，冇可用 WSL 才 fallback 本機。

    用家 2026-12-24 指示：本機 Windows 裝唔到 ESP-IDF 6.1.1，所以 auto 要先用
    WSL 入面嗰個 v6.1.1；本機 `make`（Windows 原生 IDF）只做後備。
    """
    req = str(requested or "auto").strip()
    if req and req != "auto":
        for b in backends:
            if b.get("id") == req and b.get("ok"):
                return b
        return None
    for b in backends:
        if b.get("ok") and b.get("kind") == "wsl":
            return b
    return next((b for b in backends if b.get("ok")), None)


def _wsl_build_cmd(distro: str, repo: Path, idf_path: str, *, board: str,
                   project: str = "", tests: bool = False,
                   fresh: bool = False) -> list[str]:
    """砌 `wsl.exe -d <distro> -- bash -lc '… make.py build …'`（argv，唔經 Windows shell）。"""
    exe = wsl_env._wsl_exe() or "wsl.exe"
    repo_wsl = wsl_env.win_to_wsl(repo)
    ports_wsl = wsl_env.win_to_wsl(web_catalog.PORTS_DIR)
    builds_wsl = wsl_env.win_to_wsl(_web_builds_dir()).rstrip("/")
    build_root_wsl = builds_wsl + "/build"
    parts = [
        f"cd {shlex.quote(repo_wsl)}",
        f"env IDF_PATH={shlex.quote(idf_path)} NC_BUILD_SUFFIX=__wsl "
        f"PYTHONUNBUFFERED=1 NC_PORTS_ROOT={shlex.quote(ports_wsl)} "
        f"NC_ARTIFACTS_DIR={shlex.quote(builds_wsl)} "
        f"NC_BUILD_ROOT={shlex.quote(build_root_wsl)} "
        f"python3 make.py build {shlex.quote(board)}",
    ]
    if project:
        parts[-1] += f" --project {shlex.quote(project)}"
    if tests:
        parts[-1] += " --tests"
    if fresh:
        parts[-1] += " --fresh"
    return [exe, "-d", distro, "--", "bash", "-lc", " && ".join(parts)]


def _clean_build_arg(value: Any, field: str) -> str:
    """board／project 參數驗證（唔用 shell 都照驗：唔想奇怪輸入走入 make.py）。"""
    text = str(value or "").strip()
    if not text:
        return ""
    if text.startswith("-") or not BUILD_ARG_RE.match(text):
        raise HTTPException(
            status_code=400,
            detail=f"{field} 格式唔啱：{text!r}（只准英數、._:-/，唔可以 - 開頭）")
    return text


def _artifact_meta(path: Path) -> dict:
    repo = Path(REPO_ROOT)
    try:
        rel = path.resolve().relative_to(repo.resolve()).as_posix()
    except (OSError, ValueError):
        rel = str(path)
    size = 0
    try:
        size = path.stat().st_size
    except OSError:
        pass
    return {"path": rel, "size": size, "abs": path}


def _find_artifact(lines: list[str], board: str, started: float) -> dict | None:
    """由 build output／檔案時間找出最新 image（make.py 成功時印「產物 …」）。

    次序＝可靠度：make.py 印的產物路徑 → 任何 artifacts/*.bin → 固定路徑 →
    artifacts/ 下新過 build 開始時間的最新 .bin（archive 關掉時的兜底）。
    """
    repo = Path(REPO_ROOT)

    def _is_app_bin(path: Path) -> bool:
        """跳過 build 內部的 bootloader／分割表／ota_data，只認 app image。"""
        low = path.name.lower()
        return path.is_file() and low.endswith(".bin") and not any(
            bad in low for bad in ("partition-table", "bootloader", "ota_data", "flash_args"))

    # 最可靠：make.py 成功時自己印的「產物 …」行（只認這一行，避免 build log 內
    # 的 `/artifacts/build/.../partition-table.bin` 被當成 artifact）。
    for line in lines:
        if "產物" not in line:
            continue
        match = _ARTIFACT_TOKEN_RE.search(line)
        if not match:
            continue
        token = Path(match.group(1))
        cand = token if token.is_absolute() else (repo / token)
        if _is_app_bin(cand):
            return _artifact_meta(cand)
    for line in lines:
        if "artifact" not in line.lower():
            continue
        match = _ARTIFACT_TOKEN_RE.search(line)
        if not match:
            continue
        token = Path(match.group(1))
        cand = token if token.is_absolute() else (repo / token)
        if _is_app_bin(cand):
            return _artifact_meta(cand)
    for line in lines:
        match = re.search(r"(?:^|[\s(（])(artifacts[/\\][^\s'\"，,]+\.bin)", line)
        if match:
            cand = repo / match.group(1).replace("\\", "/")
            if cand.is_file():
                return _artifact_meta(cand)
    for rel in (f"artifacts/build/{board}/esp_net_core.bin",
                f"artifacts/{board}/esp_net_core.bin",
                f"artifacts/{board}.bin"):
        cand = repo / rel
        if cand.is_file():
            return _artifact_meta(cand)
    out_dir = repo / "artifacts"
    try:
        bins = [p for p in out_dir.glob("*.bin") if p.is_file()]
    except OSError:
        bins = []
    fresh: list[Path] = []
    for path in bins:
        try:
            if path.stat().st_mtime >= started - 2:
                fresh.append(path)
        except OSError:
            continue
    if fresh:
        return _artifact_meta(max(fresh, key=lambda p: p.stat().st_mtime))
    return None


def _artifact_chip(artifact: str | None) -> str:
    """由 archive 的 sidecar（<name>.bin → <name>.json）讀 chip。"""
    if not artifact:
        return ""
    path = Path(REPO_ROOT) / str(artifact)
    meta = _read_json_file(path.with_suffix(".json"))
    chip = str(meta.get("chip") or meta.get("target") or "").strip().lower()
    return chip


def _chip_hint(repo: Path, board: str, project: str = "") -> str:
    """可由 board／project 參數猜到晶片（artifact sidecar 缺失時用）。"""
    query = (board or "").strip().lower()
    proj = (project or "").strip().lower()
    # 用 WebMaster 自己的 ports 副本（唔讀主程式 ports/）。
    targets = web_catalog.load_catalog()
    for item in targets["boards"]:
        if query in (item["name"].lower(), item["dir"].lower()):
            return item["chip"]
    if proj:
        for item in targets["boards"]:
            for pj in item["projects"]:
                name = pj["name"].lower()
                if name == proj or name.endswith("-" + proj):
                    return item["chip"]
    return ""


def _web_builds_dir() -> Path:
    """WebMaster 自己的 build 映像庫（同主程式 artifacts/ 分開；gitignored）。

    `_prepare_build` 會傳 NC_ARTIFACTS_DIR／NC_BUILD_ROOT 指住呢度，所以
    make.py 由 WebMaster 跑時唔會寫主程式 artifacts/；CLI 未設 env＝舊行為。
    """
    return Path(REPO_ROOT) / "web_tools" / "webmaster" / "builds"


def _is_under(path: Path, root: Path) -> bool:
    try:
        path.relative_to(root)
        return True
    except ValueError:
        return False


def _safe_artifact_path(path: str) -> Path:
    """只准讀 build 映像 `.bin`（repo/artifacts 或 WebMaster builds；擋 traversal）。"""
    rel = str(path or "").strip()
    if not rel:
        raise HTTPException(status_code=400, detail="缺 path")
    repo = Path(REPO_ROOT)
    roots = [(repo / "artifacts").resolve(), _web_builds_dir().resolve()]
    raw = Path(rel)
    cand = raw if raw.is_absolute() else (repo / rel)
    try:
        resolved = cand.resolve()
    except OSError:
        raise HTTPException(status_code=400, detail=f"路徑錯：{rel}")
    if not any(_is_under(resolved, root) for root in roots):
        raise HTTPException(status_code=400,
                            detail="只准讀 repo/artifacts 或 WebMaster builds 入面嘅檔案")
    if resolved.suffix.lower() != ".bin":
        raise HTTPException(status_code=400, detail="只准 .bin")
    if not resolved.is_file():
        raise HTTPException(status_code=404,
                            detail=f"冇呢個 artifact：{rel}（先 build）")
    return resolved


def _list_build_artifacts(board_query: str, project_name: str | None = None) -> dict:
    """搵 board／project 經 **WebMaster** build 出嘅映像：只掃 WebMaster 自己的 builds/。

    CLI build 寫主程式 `artifacts/`，唔會入呢個目錄 → 唔會出現喺燒錄來源清單。
    我哋唔會修改主程式 artifact 的 sidecar metadata。
    """
    owner = web_catalog.artifact_owner_name(board_query, project_name)
    out_dir = _web_builds_dir()
    items: list[dict[str, Any]] = []
    try:
        jsons = list(out_dir.glob("*.json"))
    except OSError:
        jsons = []
    for jp in jsons:
        meta = _read_json_file(jp)
        if meta.get("board") != owner["outputName"]:
            continue
        bp = jp.with_suffix(".bin")
        try:
            if not bp.is_file():
                continue
            st = bp.stat()
        except OSError:
            continue
        try:
            rel = bp.relative_to(Path(REPO_ROOT)).as_posix()
        except ValueError:
            rel = str(bp)
        items.append({
            "path": rel, "name": bp.name,
            "size": int(meta.get("size") or st.st_size),
            "builtAt": meta.get("built_at"), "mtime": st.st_mtime,
            "chip": meta.get("chip") or meta.get("target") or owner.get("chip") or "",
            "sha256": meta.get("sha256"), "git": meta.get("git"),
            "latest": bp.name == f"{owner['outputName']}.bin",
            "full": (bp.with_suffix("") / "flash_args").is_file(),
        })
    items.sort(key=lambda x: (x.get("mtime") or 0, x.get("latest") or False),
               reverse=True)
    return {"board": owner["boardName"], "project": owner["project"],
            "outputName": owner["outputName"], "items": items[:30]}


# ── 快取字典（NCDICT v1）輔助 ───────────────────────────────────────────
# 統一 cache key 字典：`/cache/keys.ncst`（firmware `nc_cache_dict.c`）。
# payload 一律 `/cache/<basename>`（`.ncst`）；目錄索引（keys.ncst）唔入 NCMANIF。
CACHE_DICT_PATH = "/cache/keys.ncst"
CACHE_MANIFEST_PATH = "/cache/manifest.ncst"
CMD_PX_RELOAD = 0xF06F
CMD_PX_RELOAD_RSP = 0xF070
CACHE_VERIFY_HEAD = 64                 # verify 只讀 payload 檔頭（magic／ver），唔成個下載
CACHE_LEGACY_EXTS = (".ncc", ".ncr", ".layout", ".ncd")
CACHE_IGNORED_FILES = frozenset({"keys.ncst", "manifest.ncst"})


def _cache_issue(level: str, code: str, msg: str, **extra: Any) -> dict[str, Any]:
    item: dict[str, Any] = {"level": level, "code": code, "msg": msg}
    item.update(extra)
    return item


def _cache_missing_result(e: files.FileError | None = None) -> dict[str, Any]:
    """字典唔存在（舊 firmware／cache 未 init）→ 結構化 200（UI 分得出唔係連線錯）。"""
    msg = str(e) if e is not None else f"裝置上冇 {CACHE_DICT_PATH}"
    return {
        "ok": False,
        "valid": False,
        "path": CACHE_DICT_PATH,
        "detail": {"kind": "not_found", "msg": msg},
        "hint": "可能係舊 firmware（未有 NCDICT 字典），或者 cache 未初始化／keys.ncst 未寫入。",
        "dictionary": None,
        "entries": [],
        "summary": nccachedict.empty_summary(),
        "issues": [_cache_issue("error", "missing_dictionary",
                                f"讀唔到 cache 字典 {CACHE_DICT_PATH}：{msg}", path=CACHE_DICT_PATH)],
    }


def _cache_parsed_result(parsed: dict[str, Any], blob: bytes) -> dict[str, Any]:
    """parser 結果 → `GET /api/cache` 的 response 形狀。"""
    out: dict[str, Any] = {
        "ok": bool(parsed.get("ok")),
        "valid": bool(parsed.get("ok")),
        "path": CACHE_DICT_PATH,
        "size": len(blob),
        "dictionary": parsed.get("dictionary"),
        "entries": parsed.get("entries") or [],
        "summary": parsed.get("summary") or nccachedict.empty_summary(),
        "issues": parsed.get("issues") or [],
    }
    # `removable`（parser）＝ dynamic／非 pinned；但實際 delete 只支援 LAYOUT payload
    # （MODE 係來源 metadata，唔可以只刪 dict entry；fixed 一定唔得）。
    for e in out["entries"]:
        e["deletable"] = bool(e.get("removable")) and e.get("kind_name") == "layout"
    if not out["ok"]:
        errs = nccachedict.errors(parsed)
        out["detail"] = {"kind": "corrupt",
                         "msg": errs[0]["msg"] if errs else "NCDICT 驗證失敗"}
        out["hint"] = "字典損壞：firmware 下次開機／reconcile 會重建 keys.ncst（NCDICT v1）。"
    return out


def _cache_fetch_dict(link) -> tuple[bytes, dict[str, Any]]:
    """下載並 parse `/cache/keys.ncst`（caller 要持有 device lock）。"""
    blob = files.download(link, CACHE_DICT_PATH, timeout=8.0)
    return blob, nccachedict.parse(blob)


def _cache_trigger_reload(link, timeout: float = 5.0) -> dict[str, Any]:
    """送 0xF06F（pixel reload；期望 0xF070）。唔會拋 — 回傳有冇 sent／ack。"""
    info: dict[str, Any] = {
        "cmd": f"0x{CMD_PX_RELOAD:04X}", "sent": False, "ack": False, "ok": False,
    }
    try:
        cmd, rsp = link.request(
            CMD_PX_RELOAD, b"",
            expect={CMD_PX_RELOAD_RSP, files.CMD_FILE_ERROR_RSP},
            timeout=timeout,
        )
    except LinkError as e:
        # request() 可能已經送咗出去先 timeout；只有「未連線」肯定冇送。
        info["sent"] = (bool(getattr(link, "connected", False))
                        and "not connected" not in str(e).lower())
        info["error"] = str(e)
        return info
    info["sent"] = True
    if cmd == files.CMD_FILE_ERROR_RSP:
        info["reply_cmd"] = f"0x{cmd:04X}"
        info["error"] = "裝置拒絕 0xF06F（FILE_ERROR）"
        return info
    info.update({
        "ack": True,
        "ok": True,
        "reply_cmd": f"0x{cmd:04X}",
        "json": _json_or_none(rsp),
    })
    return info


def _cache_trigger_scan(link) -> dict[str, Any]:
    """送 0x200B FILE_SCAN（冇 ack）。唔會拋 — 回傳有冇 sent。"""
    try:
        files.scan(link, 0)
        return {"cmd": "0x200B", "sent": True, "ok": True}
    except LinkError as e:
        return {"cmd": "0x200B", "sent": False, "ok": False, "error": str(e)}


def _cache_probe(link, path: str, head: int = 0, timeout: float = 5.0) -> dict[str, Any]:
    """FILE_QUERY 一個 payload；`head>0` 時順手讀頭 `head` bytes（唔成個下載）。"""
    q = files.query(link, path, timeout=timeout)
    out: dict[str, Any] = {"exists": bool(q.get("exists")), "size": int(q.get("size") or 0)}
    out["head"] = b""
    if head > 0 and out["exists"] and out["size"] > 0:
        n = min(int(head), out["size"])
        cmd, rsp = link.request(
            files.CMD_FILE_READ,
            nc4.str_u16(path) + struct.pack("<IH", 0, n),
            expect={files.CMD_FILE_CHUNK, files.CMD_FILE_ERROR_RSP},
            timeout=timeout,
        )
        if cmd == files.CMD_FILE_ERROR_RSP:
            raise files.parse_error(rsp)
        if len(rsp) < 6:
            raise files.FileError("bad_reply", "FILE_READ 回覆太短")
        _rid, off = struct.unpack_from("<HI", rsp, 0)
        if off != 0:
            raise files.FileError("err_offset_mismatch", f"READ 錯位：{off} != 0")
        out["head"] = rsp[6:6 + n]
    return out


def _cache_parse_kind(value: Any) -> int:
    """Accept kind id（int／"9"／"0x9"）或 name（"layout"）。"""
    kind: int | None = None
    if isinstance(value, bool) or value is None:
        kind = None
    elif isinstance(value, int):
        kind = value
    elif isinstance(value, str):
        s = value.strip()
        if s:
            try:
                kind = int(s, 0)
            except ValueError:
                found = [k for k, name in nccachedict.KIND_NAMES.items()
                         if name == s.lower() and k != nccachedict.KIND_NONE]
                kind = found[0] if found else None
    if kind is None or kind not in nccachedict.KIND_NAMES or kind == nccachedict.KIND_NONE:
        names = ", ".join(nccachedict.KIND_NAMES[k] for k in nccachedict.KIND_ORDER)
        raise HTTPException(status_code=400,
                            detail=f"kind 唔啱：{value!r}（用 kind id 或名：{names}）")
    return int(kind)


def _cache_parse_id(value: Any) -> int:
    """Accept id int／"7"／"0x7"；必須 0..0xFFFFFFFF。"""
    eid: int | None = None
    if isinstance(value, bool) or value is None:
        eid = None
    elif isinstance(value, int):
        eid = value
    elif isinstance(value, str) and value.strip():
        try:
            eid = int(value.strip(), 0)
        except ValueError:
            eid = None
    if eid is None or not (0 <= eid <= 0xFFFFFFFF):
        raise HTTPException(status_code=400, detail=f"id 要係 0..0xFFFFFFFF 整數（收到 {value!r}）")
    return int(eid)


def _cache_verify_entry(link, entry: dict[str, Any],
                        manifest: dict[str, dict] | None) -> tuple[dict[str, Any], list[dict[str, Any]]]:
    """檢查一條 entry 的 payload：存在／大小／檔頭 magic+ver（＋manifest 對唔對）。"""
    kind = entry["kind"]
    kind_label = entry["kind_name"]
    eid = entry["id"]
    payload = entry.get("payload") or ""
    path = entry.get("path")
    issues: list[dict[str, Any]] = []

    def add(level: str, code: str, msg: str) -> None:
        issues.append({
            "level": level, "code": code, "msg": msg,
            "kind": kind, "kind_name": kind_label, "id": eid,
            "payload": payload, "path": path,
        })

    check: dict[str, Any] = {
        "kind": kind, "kind_name": kind_label, "id": eid,
        "payload": payload, "path": path,
        "exists": None, "size": None, "expected_size": int(entry.get("payload_size") or 0),
        "size_ok": None, "sniff": None, "in_manifest": None,
        "issues": issues,
    }
    if not payload:
        return check, issues
    if path is None:
        add("error", "unsafe_payload", "payload 名唔安全，拒絕探測")
        return check, issues
    try:
        probe = _cache_probe(link, path, head=CACHE_VERIFY_HEAD)
    except files.FileError as e:
        add("error", "probe_failed", f"FILE_QUERY／FILE_READ 失敗：{e}")
        return check, issues

    check["exists"] = bool(probe["exists"])
    check["size"] = int(probe["size"])
    if not check["exists"]:
        # Fixed keys 係 predeclare：payload 未有（例如未用過 schedule／未存過
        # store）時 dictionary state=EMPTY、payload_size=0 → 係正常「未有 cache」，
        # 唔應該當 verify error。只有 state 話 VALID／STALE 但檔唔見先係問題。
        if entry.get("state_name") == "empty" or entry.get("state") == 0:
            return check, issues
        check["size_ok"] = False
        add("error", "missing_payload", f"字典話有 payload，但裝置上冇 {path}")
        return check, issues

    expected_size = check["expected_size"]
    if expected_size == 0 and check["size"] > 0:
        add("warn", "size_unrecorded",
            f"字典 payload_size=0（未知），實際 {check['size']} B")
    elif expected_size != check["size"]:
        check["size_ok"] = False
        add("error", "size_mismatch",
            f"字典 payload_size={expected_size} B，實際 {check['size']} B")
    else:
        check["size_ok"] = True

    head = probe.get("head") or b""
    sniff = nccachedict.sniff_payload(head) if head else nccachedict.sniff_payload(b"")
    check["sniff"] = sniff
    expected_fmt = nccachedict.expected_payload_format(kind)
    if len(head) < 8:
        add("warn", "payload_too_short",
            f"payload 太短（{check['size']} B），嗅唔到檔頭 magic／ver")
    elif expected_fmt is None:
        add("warn", "no_expected_format", f"kind {kind_label} 冇登記預期 payload 格式")
    elif not sniff["known"]:
        add("warn", "unknown_payload_magic", f"payload magic 唔認得：{sniff['magic']!r}")
    elif sniff["expected_kind"] != kind_label:
        add("error", "magic_mismatch",
            f"payload magic 係 {sniff['magic']}（{sniff['format']}），"
            f"預期 kind {kind_label}（{expected_fmt['magic_text']}）")
    elif (sniff["ver"] is not None and entry.get("payload_ver") not in (0, None)
          and int(sniff["ver"]) != int(entry["payload_ver"])):
        add("error", "version_mismatch",
            f"payload 檔頭 ver={sniff['ver']}，字典 payload_ver={entry['payload_ver']}")

    if manifest is not None:
        if path == CACHE_MANIFEST_PATH:
            check["in_manifest"] = None      # manifest 自己唔入自己
        else:
            m = manifest.get(path)
            check["in_manifest"] = m is not None
            if m is None:
                add("warn", "not_in_manifest", f"{path} 唔喺 manifest（NCMANIF 可能未更新）")
            else:
                try:
                    msize = int(m.get("s"))
                except (TypeError, ValueError):
                    msize = -1
                if msize != check["size"]:
                    add("warn", "manifest_size_mismatch",
                        f"manifest size={msize} B，實際 {check['size']} B")
    return check, issues


def _cache_manifest_extras(manifest: dict[str, dict] | None,
                           entries: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """manifest 有、字典冇登記的 `/cache/*` 檔：legacy／孤兒。"""
    if manifest is None:
        return []
    referenced = {f"/cache/{e['payload']}" for e in entries
                  if e.get("payload") and e.get("payload_safe")}
    referenced.add(CACHE_DICT_PATH)
    referenced.add(CACHE_MANIFEST_PATH)
    out: list[dict[str, Any]] = []
    for path in sorted(manifest):
        if not isinstance(path, str) or not path.startswith("/cache/"):
            continue
        name = path[len("/cache/"):]
        if not name or "/" in name or name in CACHE_IGNORED_FILES:
            continue
        if path in referenced:
            continue
        low = name.lower()
        if low.endswith(CACHE_LEGACY_EXTS):
            out.append(_cache_issue(
                "warn", "legacy_cache_file",
                f"manifest 仲有 legacy cache 檔：{path}（遷移後應該清走）", path=path))
        elif low.endswith(".ncst"):
            out.append(_cache_issue(
                "warn", "orphan_cache_file",
                f"manifest 有、字典冇登記的 cache 檔：{path}（孤兒／未 reconcile）", path=path))
    return out


def _cache_verify_summary(checks: list[dict[str, Any]], issues: list[dict[str, Any]],
                          manifest_info: dict[str, Any], entries_count: int) -> dict[str, Any]:
    code_counts: dict[str, int] = {}
    for it in issues:
        code = str(it.get("code") or "")
        code_counts[code] = code_counts.get(code, 0) + 1
    header_codes = ("magic_mismatch", "version_mismatch", "unknown_payload_magic",
                    "payload_too_short", "probe_failed")
    manifest_codes = ("not_in_manifest", "manifest_size_mismatch", "manifest_unavailable",
                      "orphan_cache_file", "legacy_cache_file")
    return {
        "entries": int(entries_count),
        "checked": len(checks),
        "payloads": sum(1 for c in checks if c.get("payload")),
        "missing": code_counts.get("missing_payload", 0),
        "size_mismatch": code_counts.get("size_mismatch", 0),
        "header_issues": sum(code_counts.get(c, 0) for c in header_codes),
        "manifest_issues": sum(code_counts.get(c, 0) for c in manifest_codes),
        "orphans": code_counts.get("orphan_cache_file", 0),
        "legacy": code_counts.get("legacy_cache_file", 0),
        "errors": sum(1 for it in issues if it.get("level") == "error"),
        "warnings": sum(1 for it in issues if it.get("level") == "warn"),
        "issues": len(issues),
        "manifest": manifest_info,
    }


def create_app(sim_root: str | Path | None = None,
               autoconnect: str | None = None) -> FastAPI:
    app = FastAPI(title="ESP WebMaster", version="1.0.0")
    state = State(Path(sim_root) if sim_root else None)

    # ── 連線 ──
    @app.get("/api/ports")
    def api_ports():
        """列出序列埠；`board:true` = 疑似 ESP 板（UI 排前＋預設揀佢）。

        判斷邏輯只有一份：`link.is_likely_board()`（VID 白名單＋排除 AMT／藍牙）。
        """
        ports = list_ports()
        for p in ports:
            p["board"] = is_likely_board(p)
            p["suggested"] = False
        pick = find_board_port()
        for p in ports:
            if pick and p["device"] == pick:
                p["suggested"] = True
                break
        return {"ok": True, "data": ports, "suggested": pick}

    @app.get("/api/info")
    def api_info():
        return {
            "ok": True,
            "connected": bool(state.link and state.link.connected),
            "port": state.port,
            "sim": state.is_sim,
            "device": state.active,
            "devices": state.device_list(),
            # 設定叫你連但連唔到（例：埠被另一個程式佔用）→ UI 要出聲
            "autoconnectError": state.autoconnect_error,
            "version": "1.0.0",
        }

    @app.get("/api/devices")
    def api_devices():
        return {"ok": True, "active": state.active, "devices": state.device_list()}

    @app.post("/api/select")
    def api_select(body: dict = Body(...)):
        key = str(body.get("device") or "")
        with state._admin:
            if key not in state.devices:
                raise HTTPException(status_code=404, detail="冇這台裝置")
            state.active = key
        state.broadcast({"type": "devices", "active": state.active,
                         "devices": state.device_list()})
        return {"ok": True, "active": state.active, "devices": state.device_list()}

    @app.post("/api/connect")
    def api_connect(body: dict = Body(...)):
        return _connect(state, body)

    @app.post("/api/addr")
    def api_addr(body: dict = Body(...)):
        """手動設定 NC4 目標位址（null／0 = 廣播）。連線時會自動用 0x100D 學 cid。"""
        link = state.require()
        try:
            raw = body.get("addr")
            addr = 0xFFFF if raw in (None, "") else int(str(raw), 0)
        except (ValueError, TypeError):
            raise HTTPException(status_code=400, detail="addr 要係整數（例 0x3868）")
        if addr == 0:
            addr = 0xFFFF
        if not (0 <= addr <= 0xFFFF):
            raise HTTPException(status_code=400, detail="addr 超出 16-bit")
        link.addr = addr
        # 手動設定（換板／學唔到 cid 時）要記住：重連會先用記住的 cid probe，
        # 唔係就會再一次撞「舊 cid 問新板」。
        if addr not in (0, 0xFFFF) and state.active:
            state.cids[state.active] = addr
        return {"ok": True, "addr": hex(addr)}

    @app.post("/api/disconnect")
    def api_disconnect(device: str = Query("")):
        with state._admin:
            key = device or state.active
            d = state.devices.pop(key, None) if key else None
            if d is not None and d.link is not None:
                try:
                    d.link.close()
                except Exception:
                    pass
            if key is not None and state.active == key:
                state.active = next(iter(state.devices), None)
        state.broadcast({"type": "devices", "active": state.active,
                         "devices": state.device_list()})
        return {"ok": True, "active": state.active, "devices": state.device_list()}

    # ── 序列埠交接（頁面燒錄 esptool-js）──────────────────────────────
    # 設計：序列埠同一時間只能有一個主人。要做瀏覽器燒錄，server 必須先**主動放開**，
    # 並記住「而家交咗出去」——呢段時間 server 唔會偷偷重開（否則就係搶埠）。
    # 交還（reclaim）之後 server 重新連線，一切照舊。
    @app.get("/api/port/state")
    def api_port_state():
        hs = state.handover
        port = (hs or {}).get("port") or state.port
        age = (time.time() - hs["at"]) if hs else None
        try:
            conf, _ = settings.load(quiet=True)
            browser_flash = bool(conf.get("flash", {}).get("browser_flash", True))
        except settings.SettingsError:
            browser_flash = False
        return {
            "ok": True,
            "handover": hs is not None,
            "port": port,
            "heldByBrowser": hs is not None,
            "ageSec": round(age, 1) if age is not None else None,
            # 超過 10 分鐘冇交還：可能係頁面關掉了 → UI 提示可以手動收回
            "stale": bool(age is not None and age > 600),
            "browserFlash": browser_flash,
        }

    @app.post("/api/port/release")
    def api_port_release(x_actor: str = Header("")):
        """server 放開序列埠，準備交畀瀏覽器的 Web Serial。"""
        with state._admin:
            d = state.dev
            if d is None or d.link is None:
                raise HTTPException(status_code=409, detail="而家冇連線，唔需要交還")
            port = d.port
            try:
                d.link.close()
            except Exception:
                pass
            d.link = None
            state.handover = {"port": port, "at": time.time(),
                              "device": d.key, "sim": bool(d.sim)}
        state.activity(x_actor or "ui", "port/release", port=port)
        state.broadcast({"type": "handover", "handover": True, "port": port})
        return {"ok": True, "handover": True, "port": port}

    @app.post("/api/port/reclaim")
    def api_port_reclaim(port: str = Query(""), x_actor: str = Header("")):
        """瀏覽器燒完 → 交還，server 重新連線。"""
        with state._admin:
            hs = state.handover or {}
            target = port or hs.get("port") or state.port
            # 交出去的可能係模擬裝置（測試／開發），交還時要照樣連模擬
            use_sim = (target == "sim") or (not port and bool(hs.get("sim")))
            state.handover = None
            if not target:
                raise HTTPException(status_code=400, detail="唔知要連返邊個埠")
            try:
                res = _connect(state, {"sim": True, "activate": True} if use_sim
                               else {"port": target, "activate": True})
            except HTTPException as e:
                state.autoconnect_error = f"交還之後連唔返 {target}：{e.detail}"
                raise HTTPException(
                    status_code=409,
                    detail=f"交還之後連唔返 {target}：{e.detail}。"
                           f"板子可能仍然喺 ROM／bootloader 模式，按 RESET 再試。")
        state.activity(x_actor or "ui", "port/reclaim", port=target)
        state.broadcast({"type": "handover", "handover": False, "port": target})
        return {"ok": True, "handover": False, **res}

    # ── 狀態 ──
    @app.get("/api/status")
    def api_status(keys: str = ""):
        link = state.require()
        with state.lock:
            try:
                # firmware 逐 key 分頁推 0x1102（more=1）；要收齊，唔可以只讀第一張。
                cmd, pages = link.request_status(nc4.str_u16(keys), timeout=6.0)
            except LinkError as e:
                raise HTTPException(status_code=504, detail=str(e))
        if cmd == 0x2010:
            raise HTTPException(status_code=409, detail="裝置拒絕 STATUS_GET")
        data = _merge_status_pages(pages)
        return {"ok": True, "data": data, "raw": pages[0].hex() if pages else "",
                "pages": len(pages)}

    # ── 檔案 ──
    @app.get("/api/manifest")
    def api_manifest():
        link = state.require()
        with state.lock:
            try:
                data = files.fetch_manifest(link)
            except files.FileError as e:
                code = 404 if e.kind == "not_found" else 400
                raise HTTPException(status_code=code, detail={"kind": e.kind, "msg": str(e)})
            except LinkError as e:
                raise HTTPException(status_code=504, detail=str(e))
        return {"ok": True, "data": data}

    @app.post("/api/scan")
    def api_scan(target: int = 0):
        link = state.require()
        with state.lock:
            try:
                files.scan(link, target)
            except LinkError as e:
                raise HTTPException(status_code=504, detail=str(e))
        # 0x200B 冇回覆；UI 自己 poll /api/manifest
        return {"ok": True}

    @app.get("/api/file")
    def api_file_get(path: str = Query(...)):
        link = state.require()
        name = path.rstrip("/").split("/")[-1] or "file.bin"
        try:
            with state.lock:
                data = files.download(link, path)
        except files.FileError as e:
            raise HTTPException(status_code=404 if e.kind == "not_found" else 400,
                                detail={"kind": e.kind, "msg": str(e)})
        except LinkError as e:
            raise HTTPException(status_code=504, detail=str(e))
        return Response(content=data, media_type="application/octet-stream",
                        headers={"Content-Disposition": f'attachment; filename="{name}"'})

    @app.get("/api/container")
    def api_container(path: str = Query(...)):
        """讀 .nct／.nce（或任何 NCM 容器）→ 檔頭／manifest／meta／CRC。"""
        link = state.require()
        try:
            with state.lock:
                data = files.download(link, path)
        except files.FileError as e:
            raise HTTPException(status_code=404 if e.kind == "not_found" else 400,
                                detail={"kind": e.kind, "msg": str(e)})
        except LinkError as e:
            raise HTTPException(status_code=504, detail=str(e))
        return {"ok": True, "data": container.parse_container(data, path)}

    @app.get("/api/ncbin")
    def api_ncbin(path: str = Query(...)):
        """讀 `.ncst`／`.ncc` 機器檔 → 信封＋記錄，**唔下載，直接睇**。

        身份由檔頭 magic 決定（NCSTATE／NCSTORE／NCNAMES／NCLAYOUT），
        唔靠檔名或路徑 —— 同 firmware loader 同一條規矩。
        """
        link = state.require()
        # 文件樹用「FAT 根相對」路徑（/cache/state.ncst），但 firmware 內部常數
        # 係 VFS 全路徑（/data/cache/state.ncst，mount 點 = /data）。兩種都收，
        # 免得照文檔貼路徑時無故 404。
        cands = [path]
        if path.startswith("/data/"):
            cands.append(path[len("/data"):])
        err: Exception | None = None
        data = None
        for cand in cands:
            try:
                with state.lock:
                    data = files.download(link, cand)
                path = cand
                break
            except files.FileError as e:
                err = e
                if e.kind != "not_found":
                    break
            except LinkError as e:
                raise HTTPException(status_code=504, detail=str(e))
        if data is None:
            e = err if isinstance(err, files.FileError) else None
            raise HTTPException(status_code=404 if e and e.kind == "not_found" else 400,
                                detail={"kind": e.kind if e else "error",
                                        "msg": str(e) if e else "讀唔到檔"})
        return {"ok": True, "data": ncbin.parse(data, path)}

    # ── 快取字典（NCDICT v1；`/cache/keys.ncst`）────────────────────────
    @app.get("/api/cache")
    def api_cache():
        """讀 `/cache/keys.ncst`（NCDICT v1）→ entries／summary／issues。

        `keys.ncst` 唔入 NCMANIF，所以直接讀檔（唔靠 manifest）。
        字典唔存在／損壞都回 200 + `ok:false`（結構化），令 UI 分得出
        「舊 firmware／未有字典」同「連線失敗」；只有連線層錯誤才 4xx／504。
        """
        link = state.require()
        try:
            with state.lock:
                blob = files.download(link, CACHE_DICT_PATH, timeout=8.0)
        except files.FileError as e:
            if e.kind == "not_found":
                return _cache_missing_result(e)
            raise HTTPException(status_code=400, detail={"kind": e.kind, "msg": str(e)})
        except LinkError as e:
            raise HTTPException(status_code=504, detail=str(e))
        return _cache_parsed_result(nccachedict.parse(blob), blob)

    @app.post("/api/cache/scan")
    def api_cache_scan():
        """觸發 reconcile：0xF06F pixel reload（expect 0xF070）＋ 0x200B FILE_SCAN（冇 ack）。

        兩個動作獨立嘗試（一個失敗唔會阻止另一個）；連線仍然喺度就回 200：
        `ok` = 兩個都成功、`partial` = 只有一個成功。0xF06F 只係排隊，owner 喺
        背景 reconcile，所以 UI 請稍等再 Refresh `/api/cache`。
        """
        link = state.require()
        with state.lock:
            reload_info = _cache_trigger_reload(link)
            scan_info = _cache_trigger_scan(link)
        issues: list[dict[str, Any]] = []
        if not reload_info.get("ok"):
            issues.append(_cache_issue(
                "error", "reload_failed",
                f"0xF06F reload 失敗：{reload_info.get('error') or '冇 0xF070 ACK'}"))
        if not scan_info.get("ok"):
            issues.append(_cache_issue(
                "error", "scan_failed",
                f"0x200B FILE_SCAN 失敗：{scan_info.get('error') or '未知'}"))
        reload_ok = bool(reload_info.get("ok"))
        scan_ok = bool(scan_info.get("ok"))
        out: dict[str, Any] = {
            "ok": reload_ok and scan_ok,
            "partial": bool(reload_ok != scan_ok),
            "sent": {"reload": bool(reload_info.get("sent")),
                     "scan": bool(scan_info.get("sent"))},
            "reload": reload_info,
            "scan": scan_info,
            "issues": issues,
        }
        if out["ok"]:
            out["hint"] = "0xF06F 只係排隊；owner 喺背景 reconcile，稍後再 Refresh /api/cache。"
        else:
            out["detail"] = {
                "kind": "partial" if out["partial"] else "failed",
                "msg": "；".join(i["msg"] for i in issues),
            }
        return out

    @app.post("/api/cache/delete")
    def api_cache_delete(body: dict = Body(...), x_actor: str = Header("")):
        """刪一條 dynamic／非 pinned 的 cache entry。

        流程：讀 device 字典 → 驗 kind/id（拒絕固定／pinned／非 dynamic）→
        （有 payload 時）刪 `/cache/<payload>` → 送 0xF06F，等 owner reconcile
        移除字典 entry。payload 路徑一定嚟自字典，唔接受 caller 傳路徑，
        亦再驗 basename（防 traversal）。
        """
        kind = _cache_parse_kind(body.get("kind"))
        eid = _cache_parse_id(body.get("id"))
        kind_label = nccachedict.kind_name(kind)
        if kind in nccachedict.FIXED_KINDS and eid == 0:
            raise HTTPException(status_code=409, detail={
                "kind": "fixed_entry",
                "msg": f"{kind_label}/{eid} 係 fixed（PREDECLARED）項，唔可以刪",
            })
        link = state.require()
        try:
            with state.lock:
                _blob, parsed = _cache_fetch_dict(link)
        except files.FileError as e:
            if e.kind == "not_found":
                raise HTTPException(status_code=404, detail={
                    "kind": "not_found",
                    "msg": f"冇 cache 字典 {CACHE_DICT_PATH}；唔知 entry 詳情，唔會刪",
                })
            raise HTTPException(status_code=400, detail={"kind": e.kind, "msg": str(e)})
        except LinkError as e:
            raise HTTPException(status_code=504, detail=str(e))
        if not parsed["ok"]:
            errs = nccachedict.errors(parsed)
            raise HTTPException(status_code=409, detail={
                "kind": "bad_dictionary",
                "msg": errs[0]["msg"] if errs else "NCDICT 驗證失敗；拒絕用壞字典嚟刪檔",
                "issues": parsed["issues"][:10],
            })
        entry = next((e for e in parsed["entries"]
                      if e["kind"] == kind and e["id"] == eid), None)
        if entry is None:
            raise HTTPException(status_code=404, detail={
                "kind": "no_entry",
                "msg": f"字典冇 ({kind_label}, id={eid})",
            })
        if entry["fixed"] or entry["pinned"] or entry["predeclared"] or not entry["dynamic"]:
            reasons = []
            if entry["fixed"] or entry["predeclared"]:
                reasons.append("fixed／predeclared")
            if entry["pinned"]:
                reasons.append("pinned")
            if not entry["dynamic"]:
                reasons.append("非 dynamic")
            raise HTTPException(status_code=409, detail={
                "kind": "protected_entry",
                "msg": f"({kind_label}, id={eid}) 唔可以刪：{'、'.join(reasons)}",
                "flags": entry["flag_names"],
            })
        if kind_label == "mode":
            raise HTTPException(status_code=409, detail={
                "kind": "mode_entry_not_deletable",
                "msg": ("MODE entry 跟來源 /pixel/modes/<mode>.json，唔可以只刪字典 entry；"
                        "要移除請刪來源 mode JSON 再 reload（cleanup 會清 MODE／LAYOUT）。"),
            })
        if kind_label != "layout":
            raise HTTPException(status_code=409, detail={
                "kind": "not_deletable",
                "msg": f"kind {kind_label} 唔支援喺 WebMaster 刪；只支援 LAYOUT payload。",
            })
        payload = entry.get("payload") or ""
        path = entry.get("path")
        if payload and path is None:
            raise HTTPException(status_code=409, detail={
                "kind": "unsafe_payload",
                "msg": f"字典 payload 名唔安全：{payload!r}；拒絕砌路徑",
            })
        expect_payload = f"layout_{eid:04x}.ncst"
        if not payload or payload != expect_payload:
            raise HTTPException(status_code=409, detail={
                "kind": "unsafe_payload",
                "msg": f"LAYOUT payload 要係 {expect_payload}（收到 {payload!r}）；拒絕刪檔",
            })

        payload_result: dict[str, Any] = {
            "name": payload, "path": path, "existed": None, "deleted": False,
        }
        reload_info: dict[str, Any] = {
            "cmd": f"0x{CMD_PX_RELOAD:04X}", "sent": False, "ack": False, "ok": False,
        }
        try:
            with state.lock:
                if payload:
                    probe = _cache_probe(link, path, head=0)
                    payload_result["existed"] = bool(probe["exists"])
                    if probe["exists"]:
                        q = files.delete(link, path)
                        if q.get("exists"):
                            raise files.FileError("err_write_fail",
                                                  f"FILE_DELETE 之後檔案仍在：{path}")
                        payload_result["deleted"] = True
                reload_info = _cache_trigger_reload(link)
        except files.FileError as e:
            raise HTTPException(status_code=400, detail={
                "kind": e.kind, "msg": str(e), "stage": "delete_payload",
                "payload": payload_result,
            })
        except LinkError as e:
            raise HTTPException(status_code=504, detail=str(e))

        if payload_result["deleted"]:
            state.broadcast({"type": "file_changed", "path": path,
                             "actor": x_actor or "api", "size": 0, "deleted": True})
        reload_ok = bool(reload_info.get("ok"))
        out: dict[str, Any] = {
            "ok": reload_ok,
            "partial": bool(payload_result["deleted"] and not reload_ok),
            "kind": kind, "kind_name": kind_label, "id": eid,
            "entry": entry,
            "payload": payload_result,
            "reload": reload_info,
        }
        if not reload_ok:
            out["detail"] = {
                "kind": "reload_failed",
                "msg": f"payload 處理完成，但 0xF06F 冇確認："
                       f"{reload_info.get('error') or '冇 0xF070 ACK'}",
                "payload_deleted": bool(payload_result["deleted"]),
            }
            out["issues"] = [_cache_issue(
                "error", "reload_failed",
                f"0xF06F reload 失敗：{reload_info.get('error') or '冇 0xF070 ACK'}",
            )]
        else:
            out["hint"] = "0xF06F 只係排隊；owner（paint 等）喺背景 reconcile，稍後再 Refresh 睇字典。"
        return out

    @app.post("/api/cache/verify")
    def api_cache_verify():
        """下載字典＋manifest，檢查 payload：存在／大小／檔頭 magic+ver／manifest。

        - manifest 讀唔到只係 warning（照做直接 FILE_QUERY／檔頭探測）。
        - 字典唔存在／損壞 → 200 + `ok:false` 結構化（同 GET /api/cache）。
        - `ok` = 字典 ok 而且冇 error（warning 唔算）。
        - payload 只讀頭 64 B（唔成個下載）；payload CRC 唔重算（只顯示字典值）。
        """
        link = state.require()
        try:
            with state.lock:
                blob = files.download(link, CACHE_DICT_PATH, timeout=8.0)
        except files.FileError as e:
            if e.kind == "not_found":
                missing = _cache_missing_result(e)
                manifest_info = {"available": False, "count": 0, "error": None}
                missing.update({
                    "checks": [],
                    "manifest": manifest_info,
                    "summary": _cache_verify_summary(
                        [], missing["issues"], manifest_info, 0),
                })
                return missing
            raise HTTPException(status_code=400, detail={"kind": e.kind, "msg": str(e)})
        except LinkError as e:
            raise HTTPException(status_code=504, detail=str(e))
        parsed = nccachedict.parse(blob)
        manifest_info: dict[str, Any] = {"available": False, "count": 0, "error": None}
        if not parsed["ok"]:
            issues = list(parsed["issues"])
            errs = nccachedict.errors(parsed)
            return {
                "ok": False,
                "path": CACHE_DICT_PATH,
                "size": len(blob),
                "dictionary": parsed["dictionary"],
                "checks": [],
                "issues": issues,
                "summary": _cache_verify_summary([], issues, manifest_info,
                                                 len(parsed["entries"])),
                "manifest": manifest_info,
                "detail": {"kind": "corrupt",
                           "msg": errs[0]["msg"] if errs else "NCDICT 驗證失敗"},
            }
        issues = list(parsed["issues"])
        entries = parsed["entries"]
        checks: list[dict[str, Any]] = []
        manifest: dict[str, dict] | None = None
        try:
            with state.lock:
                try:
                    manifest = files.fetch_manifest(link)
                    manifest_info.update(available=True, count=len(manifest))
                except files.FileError as e:
                    manifest_info["error"] = str(e)
                    issues.append(_cache_issue(
                        "warn", "manifest_unavailable",
                        f"讀唔到 manifest：{e}（只做直接探測）"))
                except LinkError as e:
                    manifest_info["error"] = str(e)
                    issues.append(_cache_issue(
                        "warn", "manifest_unavailable",
                        f"讀 manifest 失敗：{e}（只做直接探測）"))
                for entry in entries:
                    check, eissues = _cache_verify_entry(link, entry, manifest)
                    checks.append(check)
                    issues.extend(eissues)
                issues.extend(_cache_manifest_extras(manifest, entries))
        except LinkError as e:
            raise HTTPException(status_code=504, detail=str(e))
        except files.FileError as e:
            raise HTTPException(status_code=400, detail={"kind": e.kind, "msg": str(e)})
        summary = _cache_verify_summary(checks, issues, manifest_info, len(entries))
        out: dict[str, Any] = {
            "ok": summary["errors"] == 0,
            "path": CACHE_DICT_PATH,
            "size": len(blob),
            "dictionary": parsed["dictionary"],
            "checks": checks,
            "issues": issues,
            "summary": summary,
            "manifest": manifest_info,
        }
        if not out["ok"]:
            out["detail"] = {
                "kind": "verify_failed",
                "msg": f"發現 {summary['errors']} 個 error（missing {summary['missing']}、"
                       f"size mismatch {summary['size_mismatch']}、"
                       f"header {summary['header_issues']}）",
            }
        return out

    @app.put("/api/file")
    def api_file_put(path: str = Query(...), body: bytes = Body(b""),
                     x_actor: str = Header("")):
        link = state.require()
        total = len(body)

        def progress(done: int, all_: int):
            state.broadcast({"type": "progress", "op": "upload", "path": path,
                             "done": done, "total": all_})

        try:
            with state.lock:
                q = files.upload(link, path, body, progress=progress)
                auto_confirmed = False
                if q.get("pending"):
                    # 用戶唔會手動按確認：寫入成功即刻刪 .bak（confirm）。
                    # 如果 confirm 失敗，保留 pending=true 讓 UI 顯示／重試。
                    try:
                        q = files.confirm(link, path)
                        auto_confirmed = True
                    except (files.FileError, LinkError):
                        pass
        except files.FileError as e:
            raise HTTPException(status_code=400, detail={
                "kind": e.kind, "msg": str(e), **e.detail})
        except LinkError as e:
            raise HTTPException(status_code=504, detail=str(e))
        state.broadcast({"type": "file_changed", "path": q["path"],
                         "actor": x_actor or "api", "size": q["size"],
                         "deleted": False})
        return {
            "ok": True, "path": q["path"], "size": q["size"],
            "sha256": q["sha256"].hex(), "pending": q["pending"], "free": q["free"],
            "auto_confirmed": auto_confirmed,
        }

    @app.post("/api/file/delete")
    def api_file_delete(body: dict = Body(...), x_actor: str = Header("")):
        return _simple_file_op(state, files.delete, body.get("path", ""), x_actor, True)

    @app.post("/api/file/confirm")
    def api_file_confirm(body: dict = Body(...), x_actor: str = Header("")):
        return _simple_file_op(state, files.confirm, body.get("path", ""), x_actor)

    @app.post("/api/file/undo")
    def api_file_undo(body: dict = Body(...), x_actor: str = Header("")):
        return _simple_file_op(state, files.undo, body.get("path", ""), x_actor)

    # ── 固件 ──
    @app.post("/api/firmware")
    def api_firmware(apply: int = 1, expect_chip: str = "", body: bytes = Body(...)):
        link = state.require()

        # 安全鎖：S3 同 P4 的 TinyUSB CDC 都係 303A:4003，Windows 分唔出。
        # OTA 前用 STATUS_GET sys 對 chip；舊 firmware 冇 chip 就放行（UI 會再 confirm）。
        if expect_chip:
            with state.lock:
                try:
                    cmd, rsp = link.request(0x1101, nc4.str_u16("sys"),
                                            expect={0x1102, 0x2010}, timeout=4.0)
                except LinkError as e:
                    raise HTTPException(status_code=504, detail=str(e))
            if cmd == 0x1102:
                j = _json_or_none(rsp) or {}
                got = str(((j.get("sys") or {}).get("chip") or "")).lower()
                norm = lambda s: s.replace("-", "").replace("_", "")
                if got and norm(got) != norm(expect_chip):
                    raise HTTPException(status_code=409, detail={
                        "kind": "chip_mismatch", "board": got, "image": expect_chip,
                        "msg": f"板子係 {got}，image 係 {expect_chip}；拒絕 OTA",
                    })

        def progress(done: int, all_: int):
            state.broadcast({"type": "progress", "op": "ota", "done": done, "total": all_})

        def note(text: str):
            state.broadcast({"type": "line", "text": text})

        try:
            with state.lock:
                res = ota.ota_update(link, body, apply=bool(apply),
                                     progress=progress, on_note=note)
        except ota.OtaError as e:
            raise HTTPException(status_code=400, detail={"names": e.names, **e.detail})
        except LinkError as e:
            raise HTTPException(status_code=504, detail=str(e))
        if apply and res.get("applied"):
            # 板子而家會重開：即刻放低 link，等前端／/api/connect 自動重連。
            # 唔主動關嘅話 /api/info 可能短暫仍然報 connected=true，UI 會誤以為
            # 已重連成功，之後就冇人再試。
            try:
                link.close()
            except Exception:
                pass
        return {"ok": True, "data": res}

    # ── 建置（repo 根 make.py；完整流程的第一站）────────────────────
    def _prepare_build(data: dict) -> dict:
        """驗證請求＋揀 backend＋砌 cmd/env；sync 同 background build 共用。"""
        if not isinstance(data, dict):
            raise HTTPException(status_code=400, detail="body 要係 JSON object")
        board = _clean_build_arg(data.get("board_query") or data.get("board"),
                                 "board")
        project = _clean_build_arg(data.get("project"), "project")
        if not board:
            raise HTTPException(
                status_code=400,
                detail="缺 board（板名／project 名／<chip>/<board>）")
        tests = bool(data.get("tests"))
        fresh = bool(data.get("fresh"))
        backend_req = str(data.get("backend") or "auto").strip()
        repo = Path(REPO_ROOT)
        make_py = repo / "make.py"
        if not make_py.is_file():
            raise HTTPException(status_code=400,
                                detail=f"搵唔到 {make_py}（repo 根要有 make.py）")
        idf, _idf_source = _resolve_build_idf()
        backends = _build_backends(idf)
        chosen = _pick_build_backend(backends, backend_req)
        if chosen is None:
            if backend_req != "auto":
                raise HTTPException(
                    status_code=400,
                    detail=f"建置方式唔可用：{backend_req}（睇 /api/build/info 的 backends）")
            raise HTTPException(
                status_code=400,
                detail="冇可用建置方式：" + "；".join(
                    f"{b.get('label')}：{b.get('detail')}" for b in backends))

        catalog = web_catalog.load_catalog()
        if not catalog.get("exists"):
            raise HTTPException(
                status_code=400,
                detail="WebMaster ports 副本未建立：先 POST /api/build/catalog/sync"
                       "（confirm:true）或喺 Build 卡按「匯入 ports」")
        # WebMaster 自己嘅映像庫／build 中間檔（同主程式 artifacts/ 分開；ignored）。
        builds = _web_builds_dir()
        builds.mkdir(parents=True, exist_ok=True)
        child_env = dict(os.environ)
        child_env.setdefault("PYTHONIOENCODING", "utf-8")
        child_env["PYTHONUTF8"] = "1"        # 子進程 output 用 UTF-8（Windows cp950 會爛）
        # 進度要即時見：Python 子進程 default 8KB block buffer，會成段 output 一次過
        # 先出現；PYTHONUNBUFFERED=1 令每一行 print 即時 flush 落 pipe。
        child_env["PYTHONUNBUFFERED"] = "1"
        if chosen["kind"] == "wsl":
            # 喺 WSL 入面跑 repo 的 make.py；IDF_PATH 用 WSL 探到嗰個（POSIX 路徑）。
            cmd = _wsl_build_cmd(chosen.get("distro") or "", repo,
                                 chosen.get("idf") or "", board=board,
                                 project=project, tests=tests, fresh=fresh)
            child_env["WSL_UTF8"] = "1"
            used_idf = chosen.get("idf")
        else:
            cmd = [sys.executable, str(make_py), "build", board]
            if project:
                cmd += ["--project", project]
            if tests:
                cmd.append("--tests")
            if fresh:
                cmd.append("--fresh")
            # IDF_PATH：由 IDF_PATH 環境變數／settings／慣例目錄揀第一個似 IDF 的。
            # make.py 內部會自己砌 PATH；Windows 用 IDF 自己的 python（唔經 bash）。
            if idf is not None:
                child_env["IDF_PATH"] = str(idf)
            # 中央工具用網頁自己的 ports 副本（唔讀主程式 ports/）；board.py 同
            # firmware/CMakeLists.txt 都識讀 NC_PORTS_ROOT。
            child_env["NC_PORTS_ROOT"] = str(web_catalog.PORTS_DIR)
            # 映像庫同 build dir 都用 WebMaster 自己嗰份（唔寫主程式 artifacts/）。
            child_env["NC_ARTIFACTS_DIR"] = str(builds)
            child_env["NC_BUILD_ROOT"] = str(builds / "build")
            used_idf = str(idf) if idf is not None else None
        return {"board": board, "project": project, "tests": tests,
                "fresh": fresh, "repo": repo, "idf": idf, "chosen": chosen,
                "cmd": cmd, "child_env": child_env, "used_idf": used_idf}

    def _finalize_build(prep: dict, returncode: int, output: str, started: float,
                        timed_out: bool, x_actor: str) -> dict:
        """收尾同一個地方做：sync `/api/build` 同 background job 都係呢度砌 result。"""
        board = prep["board"]
        project = prep["project"]
        repo = prep["repo"]
        chosen = prep["chosen"]
        cmd = prep["cmd"]
        elapsed = round(time.time() - started, 2)
        lines = output.splitlines()
        truncated = False
        if len(lines) > BUILD_MAX_LINES:
            lines = lines[-BUILD_MAX_LINES:]
            truncated = True
            lines.insert(0, f"（只顯示最後 {BUILD_MAX_LINES} 行）")
        artifact = _find_artifact(lines, board, started) if returncode == 0 else None
        chip = _artifact_chip(artifact["path"] if artifact else None)
        if not chip:
            chip = _chip_hint(repo, board, project)
        result = {
            "ok": returncode == 0,
            "returncode": returncode,
            "lines": lines,
            "truncated": truncated,
            "artifact": artifact["path"] if artifact else None,
            "size": int(artifact["size"]) if artifact else 0,
            "elapsed": elapsed,
            "timeout": timed_out,
            "maxLines": BUILD_MAX_LINES,
            "board": board,
            "project": project or None,
            "chip": chip,
            "repo": str(repo),
            "idf": prep["used_idf"],
            "cmd": cmd,
            "backend": chosen["id"],
            "backendLabel": chosen["label"],
            "backendKind": chosen["kind"],
        }
        state.last_build = {
            "board": board, "project": project or None, "tests": prep["tests"],
            "fresh": prep["fresh"], "ok": result["ok"], "returncode": returncode,
            "artifact": result["artifact"], "size": result["size"],
            "chip": chip, "elapsed": elapsed, "timeout": timed_out,
            "backend": chosen["id"], "backendLabel": chosen["label"],
            "at": time.time(),
        }
        state.activity(x_actor or "ui", "build",
                       board=board, project=project or None, tests=prep["tests"],
                       fresh=prep["fresh"], ok=result["ok"], returncode=returncode,
                       artifact=result["artifact"], elapsed=elapsed,
                       backend=chosen["id"])
        return result

    @app.get("/api/build/info")
    def api_build_info():
        """可建咩：repo／make.py／IDF／boards／projects。只讀，唔會跑 build。"""
        repo = Path(REPO_ROOT)
        make_py = repo / "make.py"
        # 選項（boards／projects）嚟自 WebMaster 自己的 ports 副本，唔係主程式 ports/。
        targets = web_catalog.load_catalog()
        catalog_info = web_catalog.catalog_info(
            source_ports=Path(REPO_ROOT) / "ports")
        idf, idf_source = _resolve_build_idf()
        backends = _build_backends(idf)
        default_backend = _pick_build_backend(backends, "auto")
        candidates = [{"path": str(path), "source": source,
                       "exists": _looks_like_idf(path)}
                      for path, source in _build_idf_candidates()]
        return {"ok": True, "data": {
            "repo": str(repo),
            "webBuildsDir": "web_tools/webmaster/builds",
            "makePy": "make.py",
            "makePyExists": make_py.is_file(),
            "python": sys.executable,
            "timeout": BUILD_TIMEOUT,
            "idfPath": str(idf) if idf is not None else None,
            "idfSource": idf_source,
            "idfCandidates": candidates,
            "boards": targets.get("boards") or [],
            "projects": targets.get("projects") or [],
            "catalog": catalog_info,
            "canBuild": bool(default_backend),
            "backends": backends,
            "defaultBackend": default_backend.get("id") if default_backend else None,
            "buildRunning": state.build_job.running,
            "buildJobId": state.build_job.id if state.build_job.running else None,
            "lastBuild": state.last_build,
        }}

    @app.get("/api/build/catalog")
    def api_build_catalog():
        """完整 WebMaster ports 副本（中央工具的選項來源）＋主程式有冇更新。"""
        return {"ok": True, "data": web_catalog.catalog_payload(
            source_ports=Path(REPO_ROOT) / "ports")}

    @app.post("/api/build/catalog/sync")
    def api_build_catalog_sync(body: dict | None = Body(None),
                               x_actor: str = Header("")):
        """由主程式 ports/ 快照入 WebMaster 副本（唯一會覆蓋副本的入口，要 confirm）。"""
        data = body or {}
        if not bool(data.get("confirm")):
            raise HTTPException(
                status_code=400,
                detail="要明確確認（confirm: true）才會由主程式 ports/ 匯入（會覆蓋網頁副本）")
        try:
            res = web_catalog.sync_from_ports(source_ports=Path(REPO_ROOT) / "ports")
        except (OSError, ValueError) as exc:
            raise HTTPException(status_code=400, detail=f"匯入 ports 失敗：{exc}")
        state.activity(x_actor or "ui", "build/catalog-sync",
                       boards=res.get("boards"), projects=res.get("projects"))
        return {"ok": True, "data": res}

    # ── Project 細節管理（只寫 WebMaster ports 副本；唔碰主程式 ports/）──────
    def _catalog_write_guard():
        if state.build_job.running:
            raise HTTPException(
                status_code=409,
                detail="build 進行中，等佢完成先改 WebMaster project 設定")

    @app.get("/api/build/catalog/project")
    def api_build_catalog_project(board: str = Query(...), project: str = ""):
        try:
            return {"ok": True, "data": web_catalog.get_project(board, project or None)}
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc))

    @app.post("/api/build/catalog/project/save")
    def api_build_catalog_project_save(body: dict | None = Body(None),
                                       x_actor: str = Header("")):
        _catalog_write_guard()
        data = body or {}
        try:
            out = web_catalog.save_project(str(data.get("board") or ""),
                                           str(data.get("project") or ""),
                                           data.get("patch") or {})
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc))
        return {"ok": True, "data": out}

    @app.post("/api/build/catalog/project/new")
    def api_build_catalog_project_new(body: dict | None = Body(None),
                                      x_actor: str = Header("")):
        _catalog_write_guard()
        data = body or {}
        if not bool(data.get("confirm")):
            raise HTTPException(status_code=400,
                                detail="要明確確認（confirm: true）才會新增 project 入 WebMaster 副本")
        try:
            out = web_catalog.create_project(
                str(data.get("board") or ""), str(data.get("name") or ""),
                template=data.get("template") or None,
                fields=data.get("fields") or None)
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc))
        state.activity(x_actor or "ui", "build/project-new",
                       board=out["board"]["name"], project=out["project"])
        return {"ok": True, "data": out}

    @app.get("/api/build/catalog/project/file")
    def api_build_catalog_project_file_get(board: str = Query(...),
                                           project: str = Query(...),
                                           path: str = Query(...)):
        try:
            return {"ok": True, "data": web_catalog.read_project_file(
                board, project, path)}
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc))

    @app.post("/api/build/catalog/project/file")
    def api_build_catalog_project_file_save(body: dict | None = Body(None),
                                            x_actor: str = Header("")):
        _catalog_write_guard()
        data = body or {}
        try:
            out = web_catalog.write_project_file(
                str(data.get("board") or ""), str(data.get("project") or ""),
                str(data.get("path") or ""),
                str(data.get("content") if data.get("content") is not None else ""))
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc))
        return {"ok": True, "data": out}

    @app.post("/api/build/catalog/board/new")
    def api_build_catalog_board_new(body: dict | None = Body(None),
                                    x_actor: str = Header("")):
        """新增版型：由同 chip template copy 一份 WebMaster 副本（連 default project）。"""
        _catalog_write_guard()
        data = body or {}
        if not bool(data.get("confirm")):
            raise HTTPException(status_code=400,
                                detail="要明確確認（confirm: true）才會新增版型入 WebMaster 副本")
        try:
            out = web_catalog.create_board(
                str(data.get("template") or ""), str(data.get("name") or ""))
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc))
        state.activity(x_actor or "ui", "build/board-new",
                       board=out["board"]["name"], project=out.get("project"))
        return {"ok": True, "data": out}

    @app.post("/api/build")
    def api_build(body: dict | None = Body(None), x_actor: str = Header("")):
        """Synchronous build（API／AI）：等 build 完先回完整 result。

        回 `{ok, returncode, lines, artifact, size, elapsed, …}`。build 失敗都係
        HTTP 200（`lines` 就係證據）；只有參數／make.py 缺失才 4xx。
        UI 想睇即時進度就用 `POST /api/build/start` → `GET /api/build/job?since=N`。
        """
        prep = _prepare_build(body if body is not None else {})
        if not state.build_lock.acquire(blocking=False):
            raise HTTPException(status_code=409,
                                detail="已經有 build 喺跑，等佢完先")
        started = time.time()
        timed_out = False
        try:
            try:
                proc = subprocess.run(
                    prep["cmd"], cwd=str(prep["repo"]), env=prep["child_env"],
                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                    text=True, encoding="utf-8", errors="replace",
                    timeout=BUILD_TIMEOUT,
                )
                returncode = int(proc.returncode)
                output = proc.stdout or ""
            except subprocess.TimeoutExpired as exc:
                timed_out = True
                returncode = -1
                output = (_as_text(getattr(exc, "stdout", ""))
                          + _as_text(getattr(exc, "stderr", "")))
                output += f"\n✘ 建置超過 {BUILD_TIMEOUT:.0f}s，已中止。\n"
            except OSError as exc:
                returncode = -2
                output = f"✘ 執行 make.py 失敗：{exc}\n"
        finally:
            state.build_lock.release()
        return _finalize_build(prep, returncode, output, started, timed_out,
                               x_actor)

    def _run_build_job(prep: dict, x_actor: str) -> None:
        """Background build worker（thread）：逐行 append 落 state.build_job。"""
        job = state.build_job
        started = time.time()
        chunks: list[str] = []
        returncode = -2
        flags = {"timed_out": False}
        try:
            proc = subprocess.Popen(
                prep["cmd"], cwd=str(prep["repo"]), env=prep["child_env"],
                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                text=True, encoding="utf-8", errors="replace", bufsize=1,
            )

            def _on_timeout() -> None:
                flags["timed_out"] = True
                try:
                    proc.kill()
                except OSError:
                    pass

            timer = threading.Timer(BUILD_TIMEOUT, _on_timeout)
            timer.daemon = True
            timer.start()
            try:
                assert proc.stdout is not None
                for line in proc.stdout:
                    chunks.append(line)
                    job.append(line)
                returncode = int(proc.wait())
            finally:
                timer.cancel()
            if flags["timed_out"]:
                returncode = -1
                tail = f"\n✘ 建置超過 {BUILD_TIMEOUT:.0f}s，已中止。\n"
                chunks.append(tail)
                job.append(tail)
        except OSError as exc:
            returncode = -2
            msg = f"✘ 執行 make.py 失敗：{exc}\n"
            chunks.append(msg)
            job.append(msg)
        except Exception as exc:
            returncode = -2
            msg = f"✘ 建置工作出錯：{exc}\n"
            chunks.append(msg)
            job.append(msg)
        finally:
            try:
                result = _finalize_build(prep, returncode, "".join(chunks),
                                         started, flags["timed_out"], x_actor)
                job.finish(result)
            except Exception as exc:
                job.finish(None, error=str(exc))
            finally:
                state.build_lock.release()

    @app.post("/api/build/start", status_code=202)
    def api_build_start(body: dict | None = Body(None), x_actor: str = Header("")):
        """UI 用：背景開始 build，即刻回 job；之後 GET /api/build/job?since=N 跟進。"""
        prep = _prepare_build(body if body is not None else {})
        if not state.build_lock.acquire(blocking=False):
            raise HTTPException(status_code=409,
                                detail="已經有 build 喺跑，等佢完先")
        try:
            state.build_job.begin(prep["board"], prep["project"],
                                  prep["chosen"]["id"], prep["chosen"]["label"])
            worker = threading.Thread(target=_run_build_job, args=(prep, x_actor),
                                      daemon=True, name="espwm-build")
            worker.start()
        except Exception as exc:
            state.build_lock.release()
            state.build_job.finish(None, error=str(exc))
            raise HTTPException(status_code=500, detail=f"開始建置失敗：{exc}")
        return {"ok": True, "data": state.build_job.snapshot(0)}

    @app.get("/api/build/job")
    def api_build_job(since: int = 0):
        """背景 build 進度：`since`＝已讀行數；回新行＋running／elapsed／result。"""
        return {"ok": True, "data": state.build_job.snapshot(since)}

    @app.get("/api/build/artifact")
    def api_build_artifact(path: str = Query(...)):
        """把 build 出的 .bin 回給瀏覽器（一鍵 OTA：fetch blob → POST /api/firmware）。"""
        file_path = _safe_artifact_path(path)
        return FileResponse(file_path, media_type="application/octet-stream",
                            filename=file_path.name,
                            headers={"Cache-Control": "no-store"})

    @app.get("/api/build/artifacts")
    def api_build_artifacts(board: str = Query(""), project: str = Query("")):
        """燒錄用：board／project 已 build 嘅映像清單（最新排先；用 /api/build/artifact 攞 blob）。"""
        if not str(board or "").strip():
            raise HTTPException(status_code=400, detail="缺 board")
        try:
            return {"ok": True, "data": _list_build_artifacts(board, project or None)}
        except ValueError as exc:
            raise HTTPException(status_code=400, detail=str(exc))

    # ── 共享 log／activity（Web UI 與 AI 同一份）──
    def _events_of(device: str):
        if device:
            d = state.devices.get(device)
            if d is None:
                raise HTTPException(status_code=404, detail="冇這台裝置")
            return d.events
        return state.events

    @app.get("/api/log/tail")
    def api_log_tail(n: int = 200, since: int = 0, device: str = ""):
        return {"ok": True, "events": _events_of(device).tail(n=n, since=since)}

    @app.get("/api/activity")
    def api_activity(n: int = 100, since: int = 0, device: str = ""):
        return {"ok": True, "events": _events_of(device).tail(n=n, since=since, kind="activity")}

    @app.post("/api/log/note")
    def api_log_note(body: dict = Body(...)):
        actor = str(body.get("actor") or "ai")
        text = str(body.get("text") or "").strip()
        if not text:
            raise HTTPException(status_code=400, detail="缺 text")
        state.activity(actor, "note", text=text[:2000])
        return {"ok": True}

    # AI／工具用的能力清單（人類看 README，AI 看這個）。
    @app.get("/api/ai")
    def api_ai():
        return {
            "ok": True,
            "mode": "single-owner serial broker",
            "note": "序列埠由 server 獨佔；AI 不要再開 COM port，請用本 API。"
                    "請帶 X-Actor: ai，活動會出現在 UI 的 Activity。",
            "endpoints": [
                {"method": "GET", "path": "/api/info"},
                {"method": "GET", "path": "/api/devices"},
                {"method": "GET", "path": "/api/ports"},
                {"method": "POST", "path": "/api/connect", "body": {"port": "COM6", "activate": True}},
                {"method": "POST", "path": "/api/disconnect"},
                {"method": "GET", "path": "/api/port/state"},
                {"method": "POST", "path": "/api/port/release"},
                {"method": "POST", "path": "/api/port/reclaim?port=COM6"},
                {"method": "POST", "path": "/api/select", "body": {"device": "..."}},
                {"method": "POST", "path": "/api/server/restart", "body": {"confirm": True}},
                {"method": "POST", "path": "/api/server/stop", "body": {"confirm": True}},
                {"method": "GET", "path": "/api/log/tail?n=200&since=0&device=..."},
                {"method": "GET", "path": "/api/activity?n=100"},
                {"method": "POST", "path": "/api/log/note", "body": {"text": "..."}},
                {"method": "GET", "path": "/api/status?keys=sys,storage,log"},
                {"method": "GET", "path": "/api/manifest"},
                {"method": "POST", "path": "/api/scan?target=0"},
                {"method": "GET", "path": "/api/cache"},
                {"method": "POST", "path": "/api/cache/scan"},
                {"method": "POST", "path": "/api/cache/delete", "body": {"kind": "layout", "id": 1}},
                {"method": "POST", "path": "/api/cache/verify"},
                {"method": "GET", "path": "/api/file?path=/config/system.json"},
                {"method": "PUT", "path": "/api/file?path=/config/x.json", "body": "raw bytes"},
                {"method": "POST", "path": "/api/file/confirm", "body": {"path": "..."}},
                {"method": "POST", "path": "/api/file/undo", "body": {"path": "..."}},
                {"method": "POST", "path": "/api/file/delete", "body": {"path": "..."}},
                {"method": "POST", "path": "/api/reboot"},
                {"method": "POST", "path": "/api/cmd", "body": {"cmd": "0x1101", "payload_hex": ""}},
                {"method": "POST", "path": "/api/firmware?apply=1&expect_chip=esp32s3", "body": "app bin"},
                {"method": "GET", "path": "/api/build/info"},
                {"method": "POST", "path": "/api/build", "body": {"board": "ESP32-S3-Matrix", "project": "ESP32-S3-Matrix-Show", "tests": False, "fresh": False}},
                {"method": "POST", "path": "/api/build/start", "body": {"board": "ESP32-S3-Matrix", "backend": "auto"}},
                {"method": "GET", "path": "/api/build/job?since=0"},
                {"method": "GET", "path": "/api/build/catalog"},
                {"method": "POST", "path": "/api/build/catalog/sync", "body": {"confirm": True}},
                {"method": "GET", "path": "/api/build/catalog/project?board=ESP32-S3-Matrix&project=ESP32-S3-Matrix"},
                {"method": "POST", "path": "/api/build/catalog/project/save", "body": {"board": "ESP32-S3-Matrix", "project": "ESP32-S3-Matrix", "patch": {"tft": False, "lvgl": False, "player": False, "pixel": True, "wifi": False}}},
                {"method": "POST", "path": "/api/build/catalog/project/new", "body": {"board": "ESP32-S3-Matrix", "name": "My-Demo", "template": "ESP32-S3-Matrix", "confirm": True}},
                {"method": "GET", "path": "/api/build/catalog/project/file?board=ESP32-S3-Matrix&project=ESP32-S3-Matrix&path=data/config/system.json"},
                {"method": "POST", "path": "/api/build/catalog/project/file", "body": {"board": "ESP32-S3-Matrix", "project": "ESP32-S3-Matrix", "path": "data/config/system.json", "content": "{}"}},
                {"method": "POST", "path": "/api/build/catalog/board/new", "body": {"template": "ESP32-S3-Matrix", "name": "ESP32-S3-MyBoard", "confirm": True}},
                {"method": "GET", "path": "/api/build/artifact?path=web_tools/webmaster/builds/ESP32-S3-Matrix.bin"},
                {"method": "GET", "path": "/api/build/artifacts?board=ESP32-S3-Matrix&project="},
                {"method": "POST", "path": "/api/cmd", "body": {"cmd": "0xF06B", "payload_hex": "", "expect": ["0xF06C"], "timeout": 5}},
                {"method": "GET", "path": "/api/flash/info?chip=esp32p4&before=usb_reset"},
                {"method": "POST", "path": "/api/flash/esptool?offset=0x0&baud=460800&chip=esp32p4&before=usb_reset", "body": "bin"},
                {"method": "GET", "path": "/api/container?path=/tasks/x.nct"},
                {"method": "GET", "path": "/api/scripts"},
                {"method": "GET", "path": "/api/scripts/one?name=web.sh"},
                {"method": "POST", "path": "/api/format", "body": {"path": "/config/x.json", "text": "..."}},
                {"method": "POST", "path": "/api/log/note", "body": {"text": "..."}},
            ],
            "guided_flow": {
                "note": "UI 的 Step 0／method tab 只係前端狀態；以下 API 做到同一件事。"
                        " 瀏覽器 Web Serial 燒錄係 browser-only；AI 可用 NC4 OTA 或 server esptool。",
                "flash": {
                    "sources": [
                        "GET /api/build/artifacts?board=<board>&project=<project or empty> → items[].path",
                        "GET /api/build/artifact?path=<items[].path> → .bin blob",
                        "或者自己上傳 .bin 直接用下面 ota／esptool body",
                    ],
                    "ota": "POST /api/firmware?apply=1&expect_chip=esp32s3（body=app .bin）",
                    "esptool": "POST /api/flash/esptool?offset=0x0&baud=460800&chip=esp32s3&before=usb_reset（body=.bin）",
                    "web_serial": "UI-only（Chrome／Edge Web Serial）",
                },
                "build": {
                    "info": "GET /api/build/info（boards／projects／backends／lastBuild）",
                    "start": "POST /api/build/start {board, project?, backend:'auto', tests?, fresh?}",
                    "poll": "GET /api/build/job?since=<N>（new lines[]；result when done）",
                    "catalog": "GET /api/build/catalog",
                    "catalog_sync": "POST /api/build/catalog/sync {confirm:true}",
                    "project": "GET /api/build/catalog/project?board=<>&project=<>",
                    "project_save": "POST /api/build/catalog/project/save {board,project,patch}",
                    "project_new": "POST /api/build/catalog/project/new {board,name,template?,confirm:true}",
                    "project_file_get": "GET /api/build/catalog/project/file?board=&project=&path=",
                    "project_file_save": "POST /api/build/catalog/project/file {board,project,path,content}"
                                         "（tasks／network／hardware 對齊 firmware parser 驗證；成功回 data.warnings[]）",
                    "project_flags": "GET /api/build/catalog/project → projectJson.{tft,lvgl,player,pixel,wifi}"
                                     "（compile 開關；lvgl／player 要 tft=true；legacy display 自動 map）；#flash 頁只讀顯示",
                    "board_new": "POST /api/build/catalog/board/new {template,name,confirm:true}",
                },
                "ui_only": ["Step 0 choice", "flash method tab", "browser Web Serial flash"],
            },
        }

    # ── WebMaster server 自己嘅重啟／停止（環境頁按鈕）────────────────────
    def _server_ctl_ready():
        if state.build_job.running:
            raise HTTPException(status_code=409, detail="build 進行中，等佢完先重啟／停止 server")
        if getattr(env.INSTALLER, "running", False):
            raise HTTPException(status_code=409, detail="工具安裝進行中，等佢完先重啟／停止 server")
        uv = getattr(app.state, "uvicorn_server", None)
        if uv is None:
            raise HTTPException(status_code=409,
                                detail="呢個 server 唔支援由頁面重啟／停止（要用 run.py 啟動）")
        return uv

    def _server_exit_later(uv) -> None:
        def _go():
            time.sleep(0.35)       # 等 HTTP response 同 UI message 送出去
            uv.should_exit = True
        threading.Thread(target=_go, daemon=True).start()

    @app.post("/api/server/restart")
    def api_server_restart(body: dict | None = Body(None)):
        """由頁面重啟 server（同 port／同設定）；helper detached 等舊 PID 死再開 run.py。"""
        data = body or {}
        if not bool(data.get("confirm")):
            raise HTTPException(status_code=400,
                                detail="要明確確認（confirm: true）才會重啟 WebMaster server")
        uv = _server_ctl_ready()
        host = getattr(app.state, "server_host", "127.0.0.1")
        port = int(getattr(app.state, "server_port", 8011))
        try:
            helper = server_ctl.spawn_restart_helper(
                os.getpid(), host, port, server_ctl.restart_command(), cwd=os.getcwd())
        except OSError as exc:
            raise HTTPException(status_code=500, detail=f"起 restart helper 失敗：{exc}")
        _server_exit_later(uv)
        return {"ok": True, "data": {"restarting": True, "host": host,
                                     "port": port, "helperPid": helper}}

    @app.post("/api/server/stop")
    def api_server_stop(body: dict | None = Body(None)):
        """由頁面停止 server（uvicorn graceful shutdown；再開要 run.py）。"""
        data = body or {}
        if not bool(data.get("confirm")):
            raise HTTPException(status_code=400,
                                detail="要明確確認（confirm: true）才會停止 WebMaster server")
        uv = _server_ctl_ready()
        _server_exit_later(uv)
        return {"ok": True, "data": {"stopping": True}}

    @app.middleware("http")
    async def activity_middleware(request, call_next):
        started = time.monotonic()
        response = await call_next(request)
        try:
            path = request.url.path
            actor_hdr = request.headers.get("x-actor")
            mutating = request.method in {"POST", "PUT", "DELETE", "PATCH"}
            # AI 的讀取也要看得見（X-Actor: ai），但避免 log/activity 自己回音。
            quiet = {"/api/log/tail", "/api/activity", "/api/info", "/api/ports",
                     "/api/commands", "/api/ai", "/api/cmd", "/api/log/note",
                     "/api/format", "/api/scripts/one"}
            skip_mut = path in {"/api/cmd", "/api/log/note", "/api/flash/esptool",
                                "/api/build", "/api/build/start"}
            watch = (mutating and not skip_mut) or (actor_hdr == "ai" and path not in quiet)
            if path.startswith("/api/") and watch:
                actor = actor_hdr or ("ui" if request.headers.get("referer") else "api")
                detail = {k: v for k, v in request.query_params.items()}
                state.activity(actor, f"{request.method} {path}",
                               status=response.status_code,
                               ms=round((time.monotonic() - started) * 1000, 1),
                               **detail)
        except Exception:
            pass
        return response

    @app.get("/api/flash/info")
    def api_flash_info(chip: str = Query(""), before: str = Query("usb_reset")):
        if state.is_sim or not state.port:
            raise HTTPException(status_code=409, detail="模擬模式／未連線")
        d = state.dev
        if d is None:
            raise HTTPException(status_code=409, detail="未連線")
        port = d.port
        lines: list[str] = []
        try:
            with d.lock:
                if d.link is not None:
                    try:
                        d.link.close()
                    except Exception:
                        pass
                    d.link = None
            cmd = flash.build_info_cmd(port, chip=chip, before=before)
            rc = flash.run_flash(cmd, timeout=60,
                                 on_line=lambda line: lines.append(line))
            try:
                _connect(state, {"port": port})
            except Exception:
                pass
            return {"ok": rc == 0, "rc": rc, "lines": lines}
        except flash.FlashError as e:
            try:
                _connect(state, {"port": port})
            except Exception:
                pass
            raise HTTPException(status_code=504, detail=str(e))

    # ── ESPTOOL（ROM／USB-Serial-JTAG）──
    @app.post("/api/flash/esptool")
    def api_flash_esptool(offset: str = Query("0x0"), baud: int = Query(460800),
                          chip: str = Query(""), before: str = Query("usb_reset"),
                          erase: int = Query(0), image: bytes = Body(b""),
                          x_actor: str = Header("")):
        if state.is_sim or not state.port:
            raise HTTPException(status_code=409, detail="模擬模式／未連線：唔可以 esptool 燒錄")
        if not erase and not image:
            raise HTTPException(status_code=400, detail="冇 image 又冇 erase")
        d = state.dev
        if d is None:
            raise HTTPException(status_code=409, detail="未連線")
        port = d.port
        try:
            off = int(str(offset), 0)
        except ValueError:
            raise HTTPException(status_code=400, detail=f"offset 唔係整數：{offset}")
        tmp = None
        try:
            if image:
                fd, tmp = tempfile.mkstemp(suffix=".bin", prefix="espwm-")
                with os.fdopen(fd, "wb") as f:
                    f.write(image)
            cmd = flash.build_cmd(port, tmp, offset=off, baud=baud,
                                  chip=chip, before=before, erase=bool(erase))
            state.activity(x_actor or "ui", "FLASH esptool", port=port,
                           bytes=len(image), offset=hex(off), erase=bool(erase))
            # 放開序列埠（一個 port 只可以一個 owner），燒完再連返。
            with d.lock:
                if d.link is not None:
                    try:
                        d.link.close()
                    except Exception:
                        pass
                    d.link = None
            state.broadcast({"type": "flash", "phase": "start", "port": port,
                             "bytes": len(image)})
            rc = flash.run_flash(
                cmd,
                on_line=lambda line: state.broadcast({"type": "line", "text": line, "flash": True}),
                on_progress=lambda pct: state.broadcast({"type": "progress", "op": "esptool",
                                                         "done": pct, "total": 100}),
            )
            state.broadcast({"type": "flash", "phase": "done", "rc": rc})
            # 重新連線（硬重置後同一個 port 通常會返嚟；失敗就交由 UI 手動重連）
            try:
                _connect(state, {"port": port})
            except Exception as e:
                state.broadcast({"type": "disconnected", "reason": f"flash 後重連失敗：{e}"})
            if rc != 0:
                raise HTTPException(status_code=500, detail=f"esptool exit {rc}")
            return {"ok": True, "rc": rc}
        except flash.FlashError as e:
            try:
                _connect(state, {"port": port})
            except Exception:
                pass
            raise HTTPException(status_code=504, detail=str(e))
        finally:
            if tmp:
                try:
                    os.unlink(tmp)
                except Exception:
                    pass

    # ── 完整更新（esptool 全片：bootloader＋分割表＋ota_data＋app）──
    @app.post("/api/flash/full")
    def api_flash_full(path: str = Query(""), baud: int = Query(460800),
                       chip: str = Query(""), before: str = Query("usb_reset"),
                       x_actor: str = Header("")):
        """用 WebMaster build 收集好嘅 flash folder 做 esptool 完整更新。

        OTA 只寫 app 分區；bootloader／分割表／ota_data 只可以經 esptool 寫。
        S3 TinyUSB CDC 要先入 download mode（BOOT 或 DFU）並揀 ROM port，
        server 會放開 NC4 link、燒完自動連返。
        """
        if state.is_sim or not state.port:
            raise HTTPException(status_code=409,
                                detail="模擬模式／未連線：唔可以完整更新")
        d = state.dev
        if d is None:
            raise HTTPException(status_code=409, detail="未連線")
        art = _safe_artifact_path(path)
        try:
            art.resolve().relative_to(_web_builds_dir().resolve())
        except ValueError:
            raise HTTPException(
                status_code=400,
                detail="完整更新只支援 WebMaster build 嘅映像（web_tools/webmaster/builds/...）")
        folder = art.with_suffix("")
        try:
            cmd = flash.build_full_cmd(d.port, folder, baud=baud,
                                       chip=chip, before=before)
        except flash.FlashError as e:
            raise HTTPException(status_code=400, detail=str(e))
        port = d.port
        try:
            state.activity(x_actor or "ui", "FLASH full", port=port,
                           artifact=str(art))
            with d.lock:
                if d.link is not None:
                    try:
                        d.link.close()
                    except Exception:
                        pass
                    d.link = None
            size = 0
            for f in folder.iterdir():
                if f.is_file() and f.suffix.lower() == ".bin":
                    size += f.stat().st_size
            state.broadcast({"type": "flash", "phase": "start", "port": port,
                             "bytes": size, "full": True})
            rc = flash.run_flash(
                cmd,
                on_line=lambda line: state.broadcast(
                    {"type": "line", "text": line, "flash": True, "flash_full": True}),
                on_progress=lambda pct: state.broadcast(
                    {"type": "progress", "op": "full", "done": pct, "total": 100}),
            )
            state.broadcast({"type": "flash", "phase": "done", "rc": rc, "full": True})
            # 硬重置後同一個 port 通常會返嚟；失敗就交由 UI 手動重連。
            try:
                _connect(state, {"port": port})
            except Exception as e:
                state.broadcast({"type": "disconnected",
                                 "reason": f"完整更新後重連失敗：{e}"})
            if rc != 0:
                raise HTTPException(status_code=500, detail=f"esptool exit {rc}")
            return {"ok": True, "rc": rc, "artifact": str(art)}
        except flash.FlashError as e:
            try:
                _connect(state, {"port": port})
            except Exception:
                pass
            raise HTTPException(status_code=504, detail=str(e))

    # ── 其他 ──
    @app.post("/api/reboot")
    def api_reboot():
        link = state.require()
        with state.lock:
            try:
                link.send(0x100F, struct.pack("<I", 0))
            except LinkError as e:
                raise HTTPException(status_code=504, detail=str(e))
        return {"ok": True}

    @app.get("/api/commands")
    def api_commands():
        return {"ok": True, "data": COMMANDS}

    # ── 設定（settings.json／settings.local.json，唯讀）──
    @app.get("/api/config")
    def api_config():
        """而家真正生效的基礎數值＋邊個檔提供。唔會回任何敏感資料。"""
        try:
            conf, used = settings.load(quiet=True)
        except settings.SettingsError as e:
            return {"ok": False, "detail": str(e)}
        return {
            "ok": True,
            "files": used,
            "path": str(settings.settings_path()),
            "localPath": str(settings.local_path()),
            "localExists": settings.local_path().exists(),
            # public() 去掉 `_comment` 這類說明欄位（唔係設定值）
            "effective": settings.public(conf),
        }

    # ── 啟動腳本（web_tools/ ＋ repo 根）──
    @app.get("/api/scripts")
    def api_scripts():
        """人用嘅啟動腳本清單：分類 → 平台 → 指令。唔會執行任何腳本。"""
        roots = script_roots()
        data = scripts.discover(roots)
        counts: dict[str, int] = {c: 0 for c, *_ in scripts.CATEGORIES}
        for s in data:
            counts[s["category"]] = counts.get(s["category"], 0) + 1
        return {
            "ok": True,
            "root": REPO_ROOT.name,
            "roots": [p.name for p in roots],
            "platforms": list(scripts.PLATFORMS),
            "categories": [{"key": k, "title": t, "desc": d, "icon": i}
                           for k, t, d, i in scripts.CATEGORIES],
            "counts": counts,
            "data": data,
        }

    @app.get("/api/scripts/one")
    def api_script_one(rel: str = Query(""), name: str = Query("")):
        """讀腳本全文。`rel` 由 repo 根起算（例如 `web_tools/web.sh`）；
        冇 `rel` 就用 `name` 在兩條根裡找第一個符合的。"""
        target = rel or name
        if not target:
            raise HTTPException(status_code=400, detail="要 rel 或 name")
        try:
            data = scripts.read(script_roots(), target)
        except ValueError as e:
            raise HTTPException(status_code=404, detail=str(e))
        return {"ok": True, "data": data}

    # ── 環境（doctor）＋安裝（IDF／deps／esptool）────────────────────
    @app.get("/api/env")
    def api_env(refresh: int = 0):
        """環境自檢：缺咩、缺咗有咩後果、點補。只讀，唔會裝任何東西。"""
        if refresh:
            wsl_env.probe(force=True)        # 「重新檢查」：唔用 60s 的 WSL cache
        rep = env.report()
        # 把「設定檔已選的晶片」也帶回去，UI 才可以預先勾好（例如 S31）
        try:
            conf, _used = settings.load(quiet=True)
            envcfg = conf.get("env") or {}
            rep["targets"]["configured"] = envcfg.get("idf_targets") or []
            rep["targets"]["configuredVersion"] = envcfg.get("idf_version")
            rep["targets"]["configuredDir"] = envcfg.get("idf_dir")
            mode = envcfg.get("auto_install") or "safe"
            rep["auto"]["mode"] = mode
            # 直接回「按呢個模式，開機時會做咩」——用戶見到「冇幫我裝」時，
            # 呢個欄位就係答案（blocked 會帶 hint）。
            try:
                rep["auto"]["plan"] = env.auto_plan(mode, rep)
            except Exception as e:                  # 計劃失敗唔應該令整頁爆
                rep["auto"]["plan"] = []
                rep["auto"]["planError"] = str(e)
        except settings.SettingsError as e:
            rep["targets"]["configured"] = []
            rep["settingsError"] = str(e)
        return {"ok": True, "data": rep}

    @app.get("/api/env/idf/versions")
    def api_idf_versions(force: int = 0, prerelease: int = 0):
        """ESP-IDF 可用版本（GitHub tags，快取 1 小時）。

        實測重要事實：**6.1.0 不存在**——ESP-IDF 用 6.1（發佈）+ 6.1.1（修補），
        冇 .0。所以前端要由呢個 API 取清單，唔好寫死。
        """
        info = env.fetch_idf_versions(force=bool(force))
        tags = info["tags"] if prerelease else env.stable_versions(info["tags"])
        best, note = env.normalize_version(None, tags)
        return {
            "ok": True,
            "data": {
                "versions": tags[:40],
                "latest": best,
                "error": info.get("error"),
                "cachedAt": info.get("at"),
                "note": note,
            },
        }

    @app.post("/api/env/config")
    def api_env_config(body: dict = Body(...), x_actor: str = Header("")):
        """把 env.* 寫入 **settings.local.json**（本機覆寫，唔會改團隊的 settings.json）。

        為什麼要這個 API：IDF 裝喺邊係「呢部機」的事（公司機／受限環境唔准寫家目錄），
        UI 一按就要生效，唔應該叫用戶手改 JSON。
        可用欄位：idf_dir / idf_version / auto_install / idf_targets。
        """
        allow = {"idf_dir", "idf_version", "auto_install", "idf_targets"}
        incoming = {k: v for k, v in (body or {}).items() if k in allow}
        if not incoming:
            raise HTTPException(status_code=400, detail=f"冇可寫欄位（可用：{sorted(allow)}）")
        local = settings.local_path()
        cur: dict = {}
        if local.exists():
            try:
                import json as _json
                cur = _json.loads(local.read_text(encoding="utf-8"))
                if not isinstance(cur, dict):
                    cur = {}
            except Exception:
                cur = {}
        env_sec = dict(cur.get("env") or {})
        env_sec.update(incoming)
        cur["env"] = env_sec
        # 先用 schema 驗一次，唔好寫入壞資料
        try:
            merged = _deep_copy_for_validate(cur)
            settings._validate(_merge_for_validate(merged), {})
        except settings.SettingsError as e:
            raise HTTPException(status_code=400, detail=str(e))
        try:
            import json as _json
            local.write_text(_json.dumps(cur, ensure_ascii=False, indent=2) + "\n",
                             encoding="utf-8")
        except OSError as e:
            raise HTTPException(status_code=500, detail=f"寫唔到 {local.name}：{e}")
        state.activity(x_actor or "ui", "env/config", **{k: v for k, v in incoming.items()})
        try:
            conf, used = settings.load(quiet=True)
        except settings.SettingsError as e:
            raise HTTPException(status_code=400, detail=str(e))
        return {"ok": True, "file": local.name, "files": used,
                "env": conf.get("env") or {}}

    @app.post("/api/env/install")
    def api_env_install(body: dict = Body(...), x_actor: str = Header("")):
        """跑官方安裝命令（deps／esptool／idf）。**一定要 confirm:true**。

        輸出唔會阻塞：用 GET /api/env/install 逐次讀新行（since=已讀行數）。
        """
        what = str(body.get("what") or "")
        # target 可以係 preset 名、逗號字串、或陣列（例如 ["esp32s3","esp32p4"]）
        raw_target = body.get("target", "all")
        if isinstance(raw_target, list):
            raw_target = ",".join(str(x) for x in raw_target)
        target = str(raw_target or "all")
        confirm = bool(body.get("confirm"))
        idf_dir = body.get("dir") or None
        version = body.get("version") or None
        try:
            snap = env.INSTALLER.start(
                what, target=target,
                idf_dir=Path(idf_dir) if idf_dir else None,
                confirm=confirm, version=version)
        except ValueError as e:
            raise HTTPException(status_code=400, detail=str(e))
        state.activity(x_actor or "ui", f"env/install {what}",
                       target=target, ok=True)
        return {"ok": True, "data": snap}

    @app.get("/api/env/install")
    def api_env_install_log(since: int = 0):
        return {"ok": True, "data": env.INSTALLER.snapshot(since)}

    # ── 頁面燒錄：AI 下指令 → 人按一下 → 瀏覽器燒 → 結果回 AI ──────
    # AI 本身已經可以經 ① NC4 OTA／② server esptool 燒錄；呢組 API 係為咗
    # 「③ 頁面燒錄」也可以由 AI 發起（例如 server 側冇 esptool、或者想用
    # 瀏覽器的埠）。唯一保留：真正嘅 `requestPort()` 必須由人手勢觸發，
    # 所以 AI 只能排隊，人等 UI 彈出時按一下。
    MAX_IMAGE = 8 * 1024 * 1024

    def _flash_dir() -> Path:
        d = FLASH_DIR
        d.mkdir(parents=True, exist_ok=True)
        return d

    def _req_public(req: dict) -> dict:
        return {k: v for k, v in req.items() if k not in ("path",)}

    @app.get("/api/flash/paths")
    def api_flash_paths():
        """三條燒錄路徑：邊條 AI 用得到、點解。"""
        rep = env.report()
        ready = rep.get("ready") or {}
        return {
            "ok": True,
            "data": {
                "paths": [
                    {"id": "nc4_ota", "label": "NC4 OTA",
                     "endpoint": "POST /api/firmware",
                     "aiCanInvoke": bool(ready.get("flash_nc4_ota")),
                     "needsPortHandover": False,
                     "requires": "firmware 有 NC4（S3／C3）",
                     "best": "日常更新，唔使放開序列埠"},
                    {"id": "server_esptool", "label": "server 側 esptool",
                     "endpoint": "POST /api/flash/esptool",
                     "aiCanInvoke": bool(ready.get("flash_esptool")),
                     "needsPortHandover": False,
                     "requires": "pip esptool＋ROM 模式",
                     "best": "P4、救磚、首燒 bootloader"},
                    {"id": "browser", "label": "頁面燒錄（esptool-js）",
                     "endpoint": "POST /api/flash/request → 人按一下 → UI 燒",
                     "aiCanInvoke": True,
                     "needsPortHandover": True,
                     "requires": "Chrome／Edge 89+、有人喺 UI 按確認",
                     "best": "server 側冇 esptool 時；AI 發起、人確認",
                     "note": "Web Serial 的 requestPort() 必須 user gesture，"
                             "所以 AI 只能排隊請求，最後一下一定要人按。"},
                ],
                "humanGestureRequired": ["browser"],
            },
        }

    @app.post("/api/flash/request")
    def api_flash_request(body: bytes = Body(b""),
                          offset: str = Query("0x0"),
                          flash_mode: str = Query("dio", alias="mode"),
                          flash_freq: str = Query("40m", alias="freq"),
                          flash_size: str = Query("4MB", alias="size"),
                          erase_all: int = Query(0),
                          note: str = Query(""),
                          x_actor: str = Header("")):
        """AI 發起頁面燒錄請求（上傳 .bin bytes）。等人喺 UI 按「執行」。"""
        if not body:
            raise HTTPException(status_code=400, detail="空檔案")
        if len(body) > MAX_IMAGE:
            raise HTTPException(status_code=413,
                                detail=f"映像太大（上限 {MAX_IMAGE // (1024*1024)} MiB）")
        try:
            off = int(offset, 0)
        except ValueError:
            raise HTTPException(status_code=400, detail=f"offset 唔合法：{offset!r}")
        if off < 0:
            raise HTTPException(status_code=400, detail="offset 唔可以係負數")
        with state._admin:
            if state.flash_request and state.flash_request.get("status") == "pending":
                raise HTTPException(
                    status_code=409,
                    detail="已經有一個待處理的燒錄請求；等佢完成或者取消再發。")
            rid = f"{int(time.time()*1000):x}"
            p = _flash_dir() / f"{rid}.bin"
            p.write_bytes(body)
            req = {
                "id": rid, "path": str(p), "size": len(body),
                "offset": off, "mode": flash_mode, "freq": flash_freq,
                "sizeOpt": flash_size, "eraseAll": bool(erase_all),
                "note": note[:300], "by": x_actor or "api",
                "status": "pending", "created": time.time(),
                "claimedAt": None, "finishedAt": None, "error": None,
            }
            state.flash_request = req
        state.activity(x_actor or "api", "flash/request",
                       id=rid, bytes=len(body), offset=hex(off), ok=True)
        state.broadcast({"type": "flash_request", **_req_public(req)})
        return {"ok": True, "data": _req_public(req)}

    @app.get("/api/flash/request")
    def api_flash_request_get():
        req = state.flash_request
        return {"ok": True, "data": _req_public(req) if req else None,
                "history": [_req_public(r) for r in state.flash_history[-5:]]}

    @app.get("/api/flash/request/{rid}/image")
    def api_flash_request_image(rid: str):
        req = state.flash_request
        if not req or req.get("id") != rid:
            raise HTTPException(status_code=404, detail="冇呢個請求")
        p = Path(req["path"])
        if not p.exists():
            raise HTTPException(status_code=410, detail="映像檔已經清走")
        return Response(content=p.read_bytes(), media_type="application/octet-stream")

    @app.post("/api/flash/request/{rid}/claim")
    def api_flash_request_claim(rid: str, x_actor: str = Header("")):
        """UI 表示「我接手燒」——之後人等瀏覽器彈出選埠。"""
        with state._admin:
            req = state.flash_request
            if not req or req.get("id") != rid:
                raise HTTPException(status_code=404, detail="冇呢個請求")
            if req["status"] != "pending":
                raise HTTPException(status_code=409, detail=f"狀態係 {req['status']}")
            req["status"] = "claimed"
            req["claimedAt"] = time.time()
        state.activity(x_actor or "ui", "flash/claim", id=rid)
        state.broadcast({"type": "flash_request", **_req_public(req)})
        return {"ok": True, "data": _req_public(req)}

    @app.post("/api/flash/request/{rid}/result")
    def api_flash_request_result(rid: str, body: dict = Body(default={}),
                                 x_actor: str = Header("")):
        """UI 燒完回報結果，AI 之後用 GET /api/flash/request 讀。"""
        with state._admin:
            req = state.flash_request
            if not req or req.get("id") != rid:
                raise HTTPException(status_code=404, detail="冇呢個請求")
            ok = bool(body.get("ok"))
            req["status"] = "done" if ok else "failed"
            req["error"] = None if ok else str(body.get("error") or "未知錯誤")[:400]
            req["finishedAt"] = time.time()
            state.flash_history.append(req)
            state.flash_request = None
            try:
                Path(req["path"]).unlink(missing_ok=True)   # 燒完即刪，唔留垃圾
            except OSError:
                pass
        state.activity(x_actor or "ui", "flash/result",
                       id=rid, ok=ok, error=req.get("error"))
        state.broadcast({"type": "flash_result", **_req_public(req)})
        return {"ok": True, "data": _req_public(req)}

    @app.post("/api/flash/request/{rid}/cancel")
    def api_flash_request_cancel(rid: str, x_actor: str = Header("")):
        with state._admin:
            req = state.flash_request
            if not req or req.get("id") != rid:
                raise HTTPException(status_code=404, detail="冇呢個請求")
            req["status"] = "cancelled"
            req["finishedAt"] = time.time()
            state.flash_history.append(req)
            state.flash_request = None
        try:
            Path(req["path"]).unlink(missing_ok=True)
        except OSError:
            pass
        state.activity(x_actor or "api", "flash/cancel", id=rid)
        state.broadcast({"type": "flash_result", **_req_public(req)})
        return {"ok": True, "data": _req_public(req)}

    # ── 格式化（server 係唯一真相；UI 用佢的結果）──
    @app.post("/api/format")
    def api_format(body: dict = Body(...), x_actor: str = Header("")):
        path = str(body.get("path") or "")
        text = body.get("text")
        if not isinstance(text, str):
            raise HTTPException(status_code=400, detail="text 必須係字串")
        # 排版旋鈕：預設跟 web_tools/settings.json 的 format 段，request 可臨時覆寫。
        conf, _used = settings.load(quiet=True)
        fmt = conf.get("format") or {}
        try:
            inline_max = int(body.get("inline_max", fmt.get("inline_max", formatting.INLINE_MAX)))
            min_depth = int(body.get("min_depth", fmt.get("min_depth", formatting.INLINE_MIN_DEPTH)))
            sort_keys = bool(body.get("sort_keys", fmt.get("sort_keys", False)))
            indent = int(body.get("indent", 2))
        except (TypeError, ValueError):
            raise HTTPException(status_code=400, detail="inline_max／min_depth／indent 要係整數")
        if not (0 <= inline_max <= 2000) or not (0 <= min_depth <= 64) or not (1 <= indent <= 8):
            raise HTTPException(status_code=400,
                                detail="範圍：inline_max 0–2000、min_depth 0–64、indent 1–8")
        try:
            res = formatting.format_text(path, text, indent=indent, sort_keys=sort_keys,
                                         inline_max=inline_max, min_depth=min_depth)
        except formatting.FormatError as e:
            return {"ok": False, "detail": {"msg": str(e), "line": e.line, "col": e.col}}
        state.activity(x_actor or "api", "format",
                       path=path, changed=res["changed"], ok=True)
        return {"ok": True, "data": res}

    @app.post("/api/cmd")
    def api_cmd(body: dict = Body(...), x_actor: str = Header("")):
        link = state.require()
        try:
            cmd = int(str(body.get("cmd", "0")), 0)
            payload = bytes.fromhex(str(body.get("payload_hex", "") or ""))
            expect = body.get("expect")
            exp = {int(str(x), 0) for x in expect} if expect else None
            timeout = float(body.get("timeout", 5))
            addr = body.get("addr")
            addr = int(str(addr), 0) & 0xFFFF if addr not in (None, "", False) else None
            no_ack = bool(body.get("no_ack"))
        except (ValueError, TypeError) as e:
            raise HTTPException(status_code=400, detail=f"參數錯：{e}")
        with state.lock:
            if no_ack:
                try:
                    link.send_frame(cmd, payload, addr=addr)
                except LinkError as e:
                    raise HTTPException(status_code=504, detail=str(e))
                state.activity(x_actor or "api", "NC4 send(no_ack)",
                               cmd=f"0x{cmd:04X}", bytes=len(payload),
                               addr=f"0x{(addr if addr is not None else link.addr):04X}", ok=True)
                return {"ok": True, "cmd": f"0x{cmd:04X}", "no_ack": True, "len": 0}
            try:
                if cmd == 0x1101:
                    rcmd, pages = link.request_status(payload, timeout=timeout, addr=addr)
                    rsp = pages[0]
                    state.activity(x_actor or "api", "NC4 cmd",
                                   cmd="0x1101", bytes=len(payload),
                                   rsp=f"0x{rcmd:04X}", ok=True)
                    return {"ok": True, "cmd": f"0x{rcmd:04X}", "hex": rsp.hex(),
                            "json": _merge_status_pages(pages), "len": len(rsp),
                            "pages": len(pages)}
                rcmd, rsp = link.request(cmd, payload, expect=exp, timeout=timeout, addr=addr)
            except LinkError as e:
                # 0x3102／0x3108 投喂冇 ACK，timeout 係預期；但 cache/modes.ncst
                # 已經寫入，順手叫一次 FILE_SCAN，令 WebMaster 檔案列表見到新檔。
                if cmd in (0x3102, 0x3108):
                    try:
                        files.scan(link, 0)
                    except LinkError:
                        pass
                    state.activity(x_actor or "api", "NC4 feed",
                                   cmd=f"0x{cmd:04X}", bytes=len(payload), ok=True)
                    return {"ok": True, "feed": True, "timeout": str(e)}
                state.activity(x_actor or "api", "NC4 cmd",
                               cmd=f"0x{cmd:04X}", bytes=len(payload), ok=False)
                raise HTTPException(status_code=504, detail=str(e))
        state.activity(x_actor or "api", "NC4 cmd",
                       cmd=f"0x{cmd:04X}", bytes=len(payload), rsp=f"0x{rcmd:04X}", ok=True)
        return {"ok": True, "cmd": f"0x{rcmd:04X}", "hex": rsp.hex(),
                "json": _json_or_none(rsp), "len": len(rsp)}

    # ── 本機隨身碟（MSC 捷徑）──
    @app.get("/api/drives")
    def api_drives():
        return {"ok": True, "data": _list_drives()}

    @app.get("/api/drive/list")
    def api_drive_list(root: str = Query(...), path: str = "/"):
        r, p = _drive_paths(root, path)
        if not p.is_dir():
            raise HTTPException(status_code=400, detail="唔係資料夾")
        entries = []
        try:
            children = sorted(p.iterdir(), key=lambda x: (not x.is_dir(), x.name.lower()))
        except OSError as e:
            raise HTTPException(status_code=400, detail=f"讀唔到：{e}")
        for child in children:
            try:
                st = child.stat()
            except OSError:
                continue
            entries.append({
                "n": child.name,
                "d": child.is_dir(),
                "s": 0 if child.is_dir() else st.st_size,
                "m": int(st.st_mtime),
            })
        return {"ok": True, "data": {"root": str(r), "path": _rel(r, p), "entries": entries}}

    @app.get("/api/drive/file")
    def api_drive_file_get(root: str = Query(...), path: str = Query(...)):
        r, p = _drive_paths(root, path)
        if not p.is_file():
            raise HTTPException(status_code=404, detail="檔案唔存在")
        try:
            data = p.read_bytes()
        except OSError as e:
            raise HTTPException(status_code=400, detail=f"讀唔到：{e}")
        return Response(content=data, media_type="application/octet-stream",
                        headers={"Content-Disposition": f'attachment; filename="{p.name}"'})

    @app.put("/api/drive/file")
    def api_drive_file_put(root: str = Query(...), path: str = Query(...),
                           body: bytes = Body(...)):
        r, p = _drive_paths(root, path)
        if p.is_dir():
            raise HTTPException(status_code=400, detail="目標係資料夾")
        if len(body) > 16 * 1024 * 1024:
            raise HTTPException(status_code=413, detail="檔案太大（>16 MiB）")
        try:
            p.parent.mkdir(parents=True, exist_ok=True)
            tmp = p.with_name(p.name + ".esptmp")
            tmp.write_bytes(body)
            os.replace(tmp, p)
        except OSError as e:
            raise HTTPException(status_code=400, detail=f"寫唔到：{e}")
        return {"ok": True, "data": {"path": _rel(r, p), "size": len(body)}}

    @app.post("/api/drive/delete")
    def api_drive_delete(body: dict = Body(...)):
        root = str(body.get("root") or "")
        rel = str(body.get("path") or "")
        r, p = _drive_paths(root, rel)
        if p == r:
            raise HTTPException(status_code=400, detail="唔准刪 root")
        try:
            if p.is_dir():
                if not body.get("recursive"):
                    raise HTTPException(status_code=400, detail="資料夾要 recursive=1")
                shutil.rmtree(p)
            else:
                p.unlink(missing_ok=True)
        except OSError as e:
            raise HTTPException(status_code=400, detail=f"刪唔到：{e}")
        return {"ok": True, "data": {"path": rel}}

    @app.post("/api/drive/mkdir")
    def api_drive_mkdir(body: dict = Body(...)):
        root = str(body.get("root") or "")
        rel = str(body.get("path") or "")
        r, p = _drive_paths(root, rel)
        try:
            p.mkdir()
        except FileExistsError:
            pass
        except OSError as e:
            raise HTTPException(status_code=400, detail=f"建唔到：{e}")
        return {"ok": True, "data": {"path": _rel(r, p)}}

    # ── WS 終端 ──
    @app.websocket("/ws/log")
    async def ws_log(ws: WebSocket):
        await ws.accept()
        state.loop = asyncio.get_running_loop()
        state.clients.add(ws)
        await ws.send_json({"type": "hello", "connected": bool(
            state.link and state.link.connected), "port": state.port, "sim": state.is_sim,
            "session": state.session, "device": state.active,
            "devices": state.device_list()})
        # 後連上的人先收 backlog；AI 也用 REST 讀同一份 ring。
        backlog = state.events.tail(300)
        if backlog:
            await ws.send_json({"type": "backlog", "events": backlog})
        try:
            while True:
                await ws.receive_text()
        except WebSocketDisconnect:
            pass
        except Exception:
            pass
        finally:
            state.clients.discard(ws)

    # ── 測試台（人手驗收：一鍵送指令 → 觀察 → 交接報告）─────────────────
    # 計劃檔（agent 寫）：<repo>/web_tools/testplans/*.json
    # 報告（唔入 git）：<repo>/artifacts/qa/testlab/<plan>-<ts>.json|.md
    testplan_dir = REPO_ROOT / "web_tools" / "testplans"
    testreport_dir = REPO_ROOT / "artifacts" / "qa" / "testlab"

    def _plan_files() -> list[tuple[Path, dict]]:
        out: list[tuple[Path, dict]] = []
        if not testplan_dir.is_dir():
            return out
        for f in sorted(testplan_dir.glob("*.json")):
            try:
                d = json.loads(f.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                continue
            if isinstance(d, dict):
                out.append((f, d))
        return out

    @app.get("/api/test/plans")
    def api_test_plans():
        out = []
        for f, d in _plan_files():
            out.append({
                "file": f.name,
                "id": d.get("id") or f.stem,
                "title": d.get("title") or f.stem,
                "board": d.get("board") or "",
                "project": d.get("project") or "",
                "steps": len(d.get("steps") or []),
                "updated": time.strftime("%Y-%m-%dT%H:%M:%S",
                                         time.localtime(f.stat().st_mtime)),
            })
        return {"ok": True, "data": out}

    @app.get("/api/test/plan")
    def api_test_plan(file: str = ""):
        files = _plan_files()
        if not files:
            raise HTTPException(status_code=404, detail="web_tools/testplans/ 冇計劃檔")
        pick = None
        if file:
            name = Path(file).name
            pick = next(((f, d) for f, d in files if f.name == name), None)
            if pick is None:
                raise HTTPException(status_code=404, detail=f"揾唔到計劃：{name}")
        else:
            pick = max(files, key=lambda fd: fd[0].stat().st_mtime)
        f, d = pick
        return {"ok": True, "file": f.name, "data": d,
                "updated": time.strftime("%Y-%m-%dT%H:%M:%S",
                                         time.localtime(f.stat().st_mtime))}

    @app.post("/api/test/report")
    def api_test_report(body: dict = Body(...)):
        plan = body.get("plan") if isinstance(body.get("plan"), dict) else {}
        steps = body.get("steps") if isinstance(body.get("steps"), list) else []
        device = body.get("device") if isinstance(body.get("device"), dict) else {}
        ts = time.strftime("%Y%m%d-%H%M%S")
        base = re.sub(r"[^0-9A-Za-z._-]+", "-", str(plan.get("id") or "test"))[:48] or "test"
        testreport_dir.mkdir(parents=True, exist_ok=True)
        jpath = testreport_dir / f"{base}-{ts}.json"
        mpath = testreport_dir / f"{base}-{ts}.md"

        summary = {"ok": 0, "bad": 0, "unsure": 0, "todo": 0}
        for st in steps:
            v = str((st or {}).get("verdict") or "")
            if v == "ok":
                summary["ok"] += 1
            elif v == "bad":
                summary["bad"] += 1
            elif v == "unsure":
                summary["unsure"] += 1
            else:
                summary["todo"] += 1

        payload = {
            "version": 1,
            "plan": {"id": plan.get("id"), "title": plan.get("title"),
                     "board": plan.get("board"), "project": plan.get("project")},
            "device": {**device, "port": state.port, "sim": state.is_sim},
            "startedAt": body.get("startedAt"),
            "finishedAt": body.get("finishedAt") or time.strftime("%Y-%m-%dT%H:%M:%S"),
            "summary": summary,
            "steps": steps,
        }
        jpath.write_text(json.dumps(payload, ensure_ascii=False, indent=2), encoding="utf-8")

        label = {"ok": "✅ 正常", "bad": "❌ 異常", "unsure": "⚠️ 唔確定", "": "⬜ 未做"}
        md = [f"# 測試交接：{plan.get('title') or plan.get('id') or '(無題)'}", ""]
        md.append(f"- 計劃：`{plan.get('id')}`（{plan.get('board') or '—'}／{plan.get('project') or '—'}）")
        if device:
            md.append("- 裝置：" + "，".join(f"{k}={v}" for k, v in device.items() if v))
        md.append(f"- 完成：{payload['finishedAt']}（port={state.port}）")
        md.append(f"- 統計：正常 {summary['ok']}、異常 {summary['bad']}、"
                  f"唔確定 {summary['unsure']}、未做 {summary['todo']}")
        md += ["", "| # | 步驟 | 結果 | 自動 | 備註 |", "|---|---|---|---|---|"]
        for i, st in enumerate(steps, 1):
            notes = str(st.get("note") or "").replace("|", "\\|").replace("\n", " ")
            auto = str(st.get("auto") or "—").replace("|", "\\|")
            md.append(f"| {i} | {st.get('title') or st.get('id') or ''} | "
                      f"{label.get(str(st.get('verdict') or ''), '⬜ 未做')} | {auto} | {notes} |")
        bad = [st for st in steps if str(st.get("verdict") or "") in ("bad", "unsure")]
        if bad:
            md += ["", "## 要跟進", ""]
            for st in bad:
                md.append(f"- **{st.get('title') or st.get('id')}**："
                          f"{st.get('note') or '（冇備註）'}")
        mpath.write_text("\n".join(md) + "\n", encoding="utf-8")
        return {"ok": True,
                "json": str(jpath.relative_to(REPO_ROOT)),
                "md": str(mpath.relative_to(REPO_ROOT)),
                "summary": summary,
                "text": "\n".join(md)}

    # ── LVGL Studio ──────────────────────────────────────
    # 前端係 SPA 內的一個 view（static/js/79-lvgl.js），只用呢幾條 API：
    # 讀設計、讀字型、存/載設計變體、真機 HW_CTL。
    # 刻意唔經 device FAT：工作室睇嘅係 host 上嘅 web_tools/ui_design/（工具工作區；firmware 用另一份 firmware/ui_design snapshot）。
    def _ui_json(rel: str) -> Any:
        p = LVGL_UI_DIR / rel
        if not p.is_file():
            raise HTTPException(status_code=404, detail=f"web_tools/ui_design/{rel} 唔存在")
        try:
            return json.loads(p.read_text(encoding="utf-8"))
        except json.JSONDecodeError as e:
            raise HTTPException(status_code=500, detail=f"web_tools/ui_design/{rel} JSON 錯：{e}")

    def _all_pages(project: dict) -> list[dict[str, Any]]:
        pages = []
        for rel in project.get("pages") or []:
            doc = _ui_json(rel)
            meta = doc.get("meta") or {}
            pages.append({
                "id": meta.get("id") or Path(rel).stem,
                "path": rel,
                "meta": meta,
                "doc": doc,
            })
        return pages

    def _items(project: dict, pages: list[dict[str, Any]]) -> dict[str, Any]:
        ordered = sorted(
            [p for p in pages if p["id"] not in ("home", "launcher")],
            key=lambda p: ((p["meta"] or {}).get("order", 0), p["id"]))
        ui_pages = [{
            "id": p["id"],
            "title": (p["meta"] or {}).get("title") or p["id"],
            "desc": (p["meta"] or {}).get("desc") or "",
            "icon": (p["meta"] or {}).get("icon") or "layout-dashboard",
        } for p in ordered]
        modes = [
            {"id": n.lower(), "title": n, "icon": "lightbulb", "desc": ""}
            for n in ("Solid", "Breath", "Wave", "Rainbow", "Zone")
        ]
        links: list[dict[str, Any]] = []
        routes: list[dict[str, Any]] = []
        # 有 project data config 就用真 system.json；冇就空 list（honest）
        try:
            proj_dir = web_catalog.PORTS_DIR / "project"     # 用網頁自己的 ports 副本
            cfg = None
            for cand in sorted(proj_dir.glob("S3/*/data/config/system.json")):
                if "Control-Panel" in str(cand):
                    cfg = cand
                    break
            if cfg is not None:
                sysdoc = json.loads(cfg.read_text(encoding="utf-8"))
                nc4 = sysdoc.get("nc4") or {}
                for ln in nc4.get("links") or []:
                    links.append({
                        "id": ln.get("name") or "link",
                        "title": ln.get("name") or "link",
                        "desc": f'{ln.get("kind", "?")} · {"on" if ln.get("enable", True) else "off"}',
                        "icon": "activity",
                    })
                for rt in nc4.get("routes") or []:
                    out = ",".join(rt.get("out") or []) or "(sink)"
                    routes.append({
                        "id": "route_" + str(rt.get("in") or ""),
                        "title": str(rt.get("in") or "?"),
                        "desc": "→ " + out,
                        "icon": "activity",
                    })
        except (OSError, json.JSONDecodeError):
            pass
        return {"ui.pages": ui_pages, "pixel.modes": modes,
                "nc4.links": links, "nc4.routes": routes}

    @app.get("/lvgl")
    def lvgl_studio():
        """舊獨立頁已併入 SPA（rail 的「LVGL」＝ #lvgl view）；保留路由做相容轉向。"""
        return RedirectResponse(url="/#lvgl", status_code=307)

    @app.get("/api/lvgl/design")
    def api_lvgl_design():
        project = _ui_json("project.json")
        pages = _all_pages(project)
        try:
            theme_light = _ui_json("theme.json")
        except HTTPException:
            theme_light = {}
        try:
            theme_dark = _ui_json("theme_dark.json")
        except HTTPException:
            theme_dark = theme_light
        try:
            icons = _ui_json("icons.json")
        except HTTPException:
            icons = {"icons": {}}
        try:
            osd = _ui_json("osd.json")
        except HTTPException:
            osd = {}
        start = project.get("start") or (project.get("pages") or [None])[0]
        start_id = None
        for p in pages:
            if p["path"] == start or p["id"] == start:
                start_id = p["id"]
                break
        return {
            "ok": True,
            "project": project,
            "pages": pages,
            "themes": {"light": theme_light, "dark": theme_dark},
            "icons": icons.get("icons") or icons,
            "osd": osd,
            "items": _items(project, pages),
            "start": start_id or (pages[0]["id"] if pages else None),
            "ui_dir": str(LVGL_UI_DIR.relative_to(REPO_ROOT)) if LVGL_UI_DIR.is_dir() else "",
        }

    @app.get("/api/lvgl/font")
    def api_lvgl_font(role: str = Query("zh")):
        # zh_s＝12 px 細字（zh_hant_12，224 字）：模擬器同真機一樣要用同一份
        # .bin 先量得準，唔可以靠瀏覽器系統字型。
        name = {"zh": "zh_hant_16.bin", "zh_s": "zh_hant_12.bin",
                "icon": "icons_16.bin"}.get(role)
        if name is None:
            raise HTTPException(status_code=400, detail="role 要 zh、zh_s 或 icon")
        p = LVGL_UI_DIR / "fonts" / name
        if not p.is_file():
            raise HTTPException(status_code=404, detail=f"字型 {name} 唔存在")
        return FileResponse(p, media_type="application/octet-stream")

    @app.get("/api/lvgl/designs")
    def api_lvgl_designs():
        out = []
        if LVGL_VARIANTS_DIR.is_dir():
            for p in sorted(LVGL_VARIANTS_DIR.glob("*.json")):
                try:
                    doc = json.loads(p.read_text(encoding="utf-8"))
                except (OSError, json.JSONDecodeError):
                    continue
                out.append({"name": doc.get("name") or p.stem,
                            "file": p.name,
                            "saved_at": doc.get("saved_at") or 0,
                            "pages": len(((doc.get("design") or {}).get("pages")) or [])})
        return {"ok": True, "designs": out}

    @app.post("/api/lvgl/designs")
    def api_lvgl_designs_save(body: dict = Body(...)):
        name = str(body.get("name") or "").strip()
        design = body.get("design")
        if not name or not isinstance(design, dict):
            raise HTTPException(status_code=400, detail="要 name + design")
        safe = re.sub(r"[^0-9A-Za-z._\-\u4e00-\u9fff]+", "_", name)[:64].strip("_")
        if not safe:
            raise HTTPException(status_code=400, detail="設計名冇合法字元")
        LVGL_VARIANTS_DIR.mkdir(parents=True, exist_ok=True)
        doc = {"version": 1, "name": name, "saved_at": int(time.time()),
               "design": design}
        path = LVGL_VARIANTS_DIR / (safe + ".json")
        path.write_text(json.dumps(doc, ensure_ascii=False, indent=2) + "\n",
                        encoding="utf-8")
        return {"ok": True, "file": path.name, "path": str(path.relative_to(REPO_ROOT))}

    @app.get("/api/lvgl/designs/{file}")
    def api_lvgl_design_load(file: str):
        safe = Path(file).name
        p = LVGL_VARIANTS_DIR / safe
        if not p.is_file():
            raise HTTPException(status_code=404, detail="設計唔存在")
        try:
            return {"ok": True, "design": json.loads(p.read_text(encoding="utf-8"))}
        except json.JSONDecodeError as e:
            raise HTTPException(status_code=500, detail=f"設計檔壞：{e}")

    @app.delete("/api/lvgl/designs/{file}")
    def api_lvgl_design_delete(file: str):
        safe = Path(file).name
        p = LVGL_VARIANTS_DIR / safe
        if p.is_file():
            p.unlink()
        return {"ok": True}

    # ── LVGL 設計目標：HTML 設計稿（多項目；每個項目自己一組分頁）──
    # 用家在 HTML 版直接畫目標，agent 照稿轉設計 JSON；呢啲檔只喺工具工作區，唔入 firmware build。
    def _target_dir(slug: str) -> Path:
        s = Path(str(slug or "")).name
        if not s or s in {".", ".."}:
            raise HTTPException(status_code=400, detail="設計項目名唔合法")
        root = LVGL_TARGETS_DIR.resolve()
        d = (LVGL_TARGETS_DIR / s).resolve()
        if d.parent != root:
            raise HTTPException(status_code=400, detail="設計項目路徑唔合法")
        return d

    def _target_meta(d: Path) -> dict:
        p = d / "project.json"
        if not p.is_file():
            raise HTTPException(status_code=404, detail="設計項目唔存在")
        try:
            doc = json.loads(p.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError) as e:
            raise HTTPException(status_code=500, detail=f"project.json 壞：{e}")
        if not isinstance(doc, dict):
            raise HTTPException(status_code=500, detail="project.json 格式錯")
        return doc

    # ── 每個設計項目自帶一套「模擬器真實復現」──────────────────
    # 設計原意：一個項目＝一套 HTML 設計 ＋ 同一套嘅 LVGL 復現。
    # 復現檔放 <項目>/fw/<頁面id>.json（同 firmware/ui_design/pages 同一種 spec），
    # 頁面 id 同 HTML 分頁 id 對應；唔對應嘅就喺 project.json 的 fw.bind 寫明。
    FW_PAGE_RE = re.compile(r"^[A-Za-z0-9_-]{1,40}$")

    def _fw_meta(d: Path) -> dict:
        p = d / "project.json"
        if not p.is_file():
            return {}
        try:
            doc = json.loads(p.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            return {}
        fw = (doc or {}).get("fw")
        return fw if isinstance(fw, dict) else {}

    def _fw_pages(d: Path) -> list[dict]:
        """讀 <項目>/fw/*.json（firmware 用的同一種頁面 spec）。"""
        out = []
        fw_dir = d / "fw"
        if not fw_dir.is_dir():
            return out
        for p in sorted(fw_dir.glob("*.json")):
            if p.stem == "project":
                continue
            try:
                doc = json.loads(p.read_text(encoding="utf-8"))
            except (OSError, json.JSONDecodeError):
                continue
            if not isinstance(doc, dict):
                continue
            meta = doc.get("meta") if isinstance(doc.get("meta"), dict) else {}
            out.append({"id": p.stem, "file": p.name,
                        "title": meta.get("title") or p.stem,
                        "meta": meta, "doc": doc})
        return out

    def _fw_state(d: Path) -> dict:
        """項目復現狀態：頁面清單＋起始頁＋HTML↔復現綁定＋覆蓋率。"""
        fw = _fw_meta(d)
        pages = _fw_pages(d)
        ids = {p["id"] for p in pages}
        bind = fw.get("bind") if isinstance(fw.get("bind"), dict) else {}
        bind = {str(k): str(v) for k, v in bind.items() if str(v) in ids}
        start = fw.get("start")
        if start not in ids:
            start = pages[0]["id"] if pages else None
        return {"pages": pages, "start": start, "bind": bind, "ids": ids}

    def _html_pages_of(d: Path) -> list[str]:
        """project.json 內的 HTML 分頁 id（唔讀 html 內文，夠快）。"""
        try:
            doc = json.loads((d / "project.json").read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            return []
        return [str(p.get("id")) for p in (doc.get("pages") or [])
                if isinstance(p, dict) and p.get("id")]

    def _fw_summary(d: Path) -> dict:
        st = _fw_state(d)
        html_ids = _html_pages_of(d)
        bound = [h for h in html_ids if (st["bind"].get(h) or h) in st["ids"]]
        return {"pages": [p["id"] for p in st["pages"]],
                "titles": {p["id"]: p["title"] for p in st["pages"]},
                "start": st["start"],
                "bind": st["bind"],
                "html": len(html_ids),
                "bound": len(bound),
                "covered": bound}

    def _fw_check(doc: Any) -> dict:
        if not isinstance(doc, dict):
            raise HTTPException(status_code=400, detail="頁面 JSON 要係物件")
        root = doc.get("root")
        if root is None and isinstance(doc.get("children"), list):
            root = doc                        # 容許直接寫 root 節點
            doc = {"root": root}
        if not isinstance(root, dict):
            raise HTTPException(status_code=400, detail="頁面 JSON 要有一個 root 物件")
        if not isinstance(root.get("type"), str):
            raise HTTPException(status_code=400, detail="root 要有一個 type（obj／label／slider／bar）")
        return doc

    def _proj_write(d: Path, doc: dict) -> None:
        (d / "project.json").write_text(
            json.dumps(doc, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")

    def _fw_write_page(slug: str, page: str, doc: Any) -> dict:
        if not FW_PAGE_RE.match(str(page or "")):
            raise HTTPException(status_code=400, detail="頁面 id 唔合法")
        doc = _fw_check(doc)
        d = _target_dir(slug)
        _target_meta(d)                        # 項目要存在（project.json 有檔）
        (d / "fw").mkdir(parents=True, exist_ok=True)
        (d / "fw" / f"{page}.json").write_text(
            json.dumps(doc, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        return {"id": page, "file": f"{page}.json"}

    def _target_read(slug: str) -> dict:
        d = _target_dir(slug)
        meta = _target_meta(d)
        # 兼容舊格式：舊 project.json 只有 start（當作主控畫面）。
        legacy_start = str(meta.get("home") or meta.get("start") or "")
        pages = []
        for item in meta.get("pages") or []:
            if not isinstance(item, dict):
                continue
            pid = str(item.get("id") or "")
            fp = d / "pages" / f"{pid}.html"
            if not re.fullmatch(r"[A-Za-z0-9_-]{1,40}", pid) or not fp.is_file():
                continue
            role = item.get("role")
            if role not in ("home", "page"):
                role = "home" if pid == legacy_start else "page"
            pages.append({"id": pid, "title": item.get("title") or pid, "role": role,
                          "html": fp.read_text(encoding="utf-8")})
        # 只准一個「主控畫面」：冇就第一頁；多過一個就保留第一個。
        homes = [x for x in pages if x["role"] == "home"]
        if pages and not homes:
            pages[0]["role"] = "home"
        elif len(homes) > 1:
            for x in homes[1:]:
                x["role"] = "page"
        home = next((x["id"] for x in pages if x["role"] == "home"), None)
        return {"slug": d.name,
                "name": meta.get("name") or d.name,
                "home": home,
                "start": home,          # 兼容舊 client（開機頁＝主控畫面）
                "updated_at": int(meta.get("updated_at") or 0),
                "fw": _fw_summary(d),
                "pages": pages}

    def _target_write(slug: str, body: dict) -> dict:
        pages = body.get("pages")
        if not isinstance(pages, list) or not pages:
            raise HTTPException(status_code=400, detail="至少要有一個分頁")
        if len(pages) > 64:
            raise HTTPException(status_code=400, detail="分頁太多（上限 64）")
        norm: list[dict[str, Any]] = []
        seen: set[str] = set()
        for item in pages:
            if not isinstance(item, dict):
                raise HTTPException(status_code=400, detail="pages[] 每項要物件")
            pid = str(item.get("id") or "").strip()
            if not re.fullmatch(r"[A-Za-z0-9_-]{1,40}", pid):
                raise HTTPException(status_code=400, detail=f"分頁 id 唔合法：{pid!r}")
            if pid in seen:
                raise HTTPException(status_code=400, detail=f"分頁 id 重複：{pid}")
            seen.add(pid)
            html = item.get("html")
            if not isinstance(html, str):
                raise HTTPException(status_code=400, detail=f"{pid} 冇 html 字串")
            if len(html.encode("utf-8")) > 512 * 1024:
                raise HTTPException(status_code=400, detail=f"{pid} HTML 太大（>512 KiB）")
            title = str(item.get("title") or pid).strip()[:60] or pid
            role = item.get("role")
            if role not in ("home", "page"):
                role = "page"
            norm.append({"id": pid, "title": title, "role": role, "html": html})
        # 指定「主控畫面」：收 role=home／home 欄位／舊 start 欄位（三者都收）
        want_home = str(body.get("home") or body.get("start") or "").strip()
        if want_home in seen:
            for p in norm:
                p["role"] = "home" if p["id"] == want_home else "page"
        homes = [p for p in norm if p["role"] == "home"]
        if not homes:
            norm[0]["role"] = "home"      # 冇指定 → 第一頁做主控
        elif len(homes) > 1:
            for p in homes[1:]:
                p["role"] = "page"        # 多過一個 → 只保留第一個
        home = next(p["id"] for p in norm if p["role"] == "home")
        name = str(body.get("name") or slug).strip()[:80] or slug
        d = _target_dir(slug)
        # 保留 fw（復現綁定）等舊欄位：HTML 存檔唔應該清走復現設定
        old: dict[str, Any] = {}
        if (d / "project.json").is_file():
            try:
                loaded = json.loads((d / "project.json").read_text(encoding="utf-8"))
                if isinstance(loaded, dict):
                    old = loaded
            except (OSError, json.JSONDecodeError):
                old = {}
        (d / "pages").mkdir(parents=True, exist_ok=True)
        keep = set()
        for p in norm:
            (d / "pages" / f'{p["id"]}.html').write_text(p["html"], encoding="utf-8")
            keep.add(f'{p["id"]}.html')
        # 分頁被刪 → 對應 .html 一齊清，唔會留孤兒檔
        for f in (d / "pages").glob("*.html"):
            if f.name not in keep:
                f.unlink()
        meta = dict(old)
        meta.update({
            "version": 2, "id": d.name, "name": name, "home": home,
            "updated_at": int(time.time()),
            "pages": [{"id": p["id"], "title": p["title"], "role": p["role"],
                       "file": f'pages/{p["id"]}.html'} for p in norm],
        })
        (d / "project.json").write_text(
            json.dumps(meta, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        return _target_read(d.name)

    @app.get("/api/lvgl/targets")
    def api_lvgl_targets():
        out = []
        if LVGL_TARGETS_DIR.is_dir():
            for d in sorted(p for p in LVGL_TARGETS_DIR.iterdir() if p.is_dir()):
                try:
                    meta = _target_meta(d)
                except HTTPException:
                    continue                      # 壞項目略過，唔好整個列表 500
                pages_meta = [p for p in (meta.get("pages") or []) if isinstance(p, dict)]
                home = meta.get("home")
                if not home:
                    roles = [p for p in pages_meta if p.get("role") == "home"]
                    home = (roles[0].get("id") if roles else None) or meta.get("start")
                out.append({"slug": d.name,
                            "name": meta.get("name") or d.name,
                            "pages": len(pages_meta),
                            "home": home,
                            "fw": _fw_summary(d),
                            "updated_at": int(meta.get("updated_at") or 0)})
        return {"ok": True, "targets": out}

    @app.post("/api/lvgl/targets")
    def api_lvgl_targets_create(body: dict | None = Body(default=None)):
        body = body or {}
        name = str(body.get("name") or "").strip()[:80] or "設計目標"
        base = re.sub(r"[^0-9A-Za-z._\-\u4e00-\u9fff]+", "_", name).strip("._-")[:48] or "target"
        page = {"id": "page-1", "title": "主頁", "role": "home",
                "html": LVGL_TARGET_STARTER_HTML}
        if body.get("html"):
            page["html"] = str(body.get("html"))
        LVGL_TARGETS_DIR.mkdir(parents=True, exist_ok=True)
        slug, i = base, 2
        while (LVGL_TARGETS_DIR / slug).exists():
            slug = f"{base}-{i}"
            i += 1
        target = _target_write(slug, {"name": name, "home": "page-1", "pages": [page]})
        return {"ok": True, "target": target}

    @app.get("/api/lvgl/targets/{slug}")
    def api_lvgl_target_get(slug: str):
        return {"ok": True, "target": _target_read(slug)}

    @app.put("/api/lvgl/targets/{slug}")
    def api_lvgl_target_put(slug: str, body: dict = Body(...)):
        return {"ok": True, "target": _target_write(Path(slug).name, body)}

    @app.delete("/api/lvgl/targets/{slug}")
    def api_lvgl_target_delete(slug: str):
        d = _target_dir(slug)
        if d.is_dir():
            shutil.rmtree(d)
        return {"ok": True}

    @app.get("/api/lvgl/targets/{slug}/fw")
    def api_lvgl_fw_get(slug: str):
        """項目自己那套 LVGL 復現：頁面 JSON 全文（前端注入 wasm MEMFS 用）。"""
        d = _target_dir(slug)
        _target_meta(d)
        st = _fw_state(d)
        return {"ok": True,
                "fw": {"start": st["start"], "bind": st["bind"],
                       "pages": st["pages"],
                       "summary": _fw_summary(d)}}

    @app.put("/api/lvgl/targets/{slug}/fw")
    def api_lvgl_fw_meta(slug: str, body: dict = Body(...)):
        """改復現的起始頁／HTML 分頁綁定（寫入 project.json 的 fw 區塊）。"""
        d = _target_dir(slug)
        proj = _target_meta(d)
        st = _fw_state(d)
        fw = _fw_meta(d)
        if "start" in body:
            v = str(body.get("start") or "")
            fw["start"] = v if v in st["ids"] else None
        if isinstance(body.get("bind"), dict):
            fw["bind"] = {str(k): str(v) for k, v in (body.get("bind") or {}).items()
                          if str(v) in st["ids"]}
        proj["fw"] = fw
        proj["updated_at"] = int(time.time())
        _proj_write(d, proj)
        return {"ok": True, "fw": _fw_summary(d)}

    @app.put("/api/lvgl/targets/{slug}/fw/{page}")
    def api_lvgl_fw_put(slug: str, page: str, body: dict = Body(...)):
        """寫一頁復現 JSON（同 firmware/ui_design/pages 同一種 spec）。"""
        doc = body.get("doc") if isinstance(body.get("doc"), dict) else body
        _fw_write_page(slug, page, doc)
        d = _target_dir(slug)
        fw = _fw_meta(d)
        if not fw.get("start"):
            fw["start"] = page
            proj = _target_meta(d)
            proj["fw"] = fw
            proj["updated_at"] = int(time.time())
            _proj_write(d, proj)
        return {"ok": True, "page": page, "fw": _fw_summary(d)}

    @app.delete("/api/lvgl/targets/{slug}/fw/{page}")
    def api_lvgl_fw_delete(slug: str, page: str):
        d = _target_dir(slug)
        _target_meta(d)
        if not FW_PAGE_RE.match(str(page or "")):
            raise HTTPException(status_code=400, detail="頁面 id 唔合法")
        p = d / "fw" / f"{page}.json"
        if p.is_file():
            p.unlink()
        fw = _fw_meta(d)
        changed = False
        if fw.get("start") == page:
            fw.pop("start", None)
            changed = True
        if isinstance(fw.get("bind"), dict) and page in fw["bind"].values():
            fw["bind"] = {k: v for k, v in fw["bind"].items() if v != page}
            changed = True
        if changed:
            proj = _target_meta(d)
            fw = {k: v for k, v in fw.items() if v}     # 清走空 start／空 bind
            if fw:
                proj["fw"] = fw
            else:
                proj.pop("fw", None)                    # 冇復現就唔好留一個空區塊
            proj["updated_at"] = int(time.time())
            _proj_write(d, proj)
        return {"ok": True, "fw": _fw_summary(d)}

    @app.post("/api/lvgl/targets/{slug}/fw/import")
    def api_lvgl_fw_import(slug: str, body: dict | None = Body(default=None)):
        """由工具工作區 pages（web_tools/ui_design/pages）或者另一個項目抄復現頁入嚟。"""
        body = body or {}
        d = _target_dir(slug)
        _target_meta(d)
        src = str(body.get("from") or "ui_design")
        want = body.get("ids")
        want = {str(x) for x in want} if isinstance(want, list) and want else None
        force = bool(body.get("force"))
        docs: dict[str, Any] = {}
        if src in ("ui_design", "firmware", "build"):
            pages_dir = LVGL_UI_DIR / "pages"
            if pages_dir.is_dir():
                for p in sorted(pages_dir.glob("*.json")):
                    if not FW_PAGE_RE.match(p.stem):
                        continue
                    try:
                        docs[p.stem] = json.loads(p.read_text(encoding="utf-8"))
                    except (OSError, json.JSONDecodeError):
                        continue
        else:
            if Path(src).name == d.name:
                raise HTTPException(status_code=400, detail="唔可以由自己匯入")
            src_d = _target_dir(src)
            _target_meta(src_d)
            docs = {p["id"]: p["doc"] for p in _fw_pages(src_d)}
        if want is not None:
            docs = {k: v for k, v in docs.items() if k in want}
        if not docs:
            raise HTTPException(status_code=404, detail=f"{src} 冇可匯入的復現頁")
        (d / "fw").mkdir(parents=True, exist_ok=True)
        imported, skipped = [], []
        for pid, doc in docs.items():
            if (d / "fw" / f"{pid}.json").exists() and not force:
                skipped.append(pid)
                continue
            try:
                _fw_write_page(slug, pid, doc)
            except HTTPException:
                skipped.append(pid)
                continue
            imported.append(pid)
        if imported:
            fw = _fw_meta(d)
            if not fw.get("start"):
                fw["start"] = imported[0]
                proj = _target_meta(d)
                proj["fw"] = fw
                proj["updated_at"] = int(time.time())
                _proj_write(d, proj)
        return {"ok": True, "imported": imported, "skipped": skipped,
                "fw": _fw_summary(d)}

    @app.post("/api/lvgl/hw")
    def api_lvgl_hw(body: dict = Body(...)):
        """真機操作：送舊 hw_actions 的 0x1401 HW_CTL（單向，唔等回覆）。"""
        link = state.require()
        try:
            hw_type = int(body.get("type", 8)) & 0xFF
            hw_id = int(body.get("id", 0)) & 0xFF
            label = str(body.get("label") or "").encode("utf-8")
            value = int(body.get("value", 0)) & 0xFFFF
        except (TypeError, ValueError):
            raise HTTPException(status_code=400, detail="type/id/value 要整數")
        if len(label) > 63:
            raise HTTPException(status_code=400, detail="label 太長")
        payload = bytes([hw_type, hw_id]) + struct.pack("<H", len(label)) + label + \
            struct.pack("<H", value)
        with state.lock:
            try:
                link.send(0x1401, payload)
            except LinkError as e:
                raise HTTPException(status_code=504, detail=str(e))
        state.activity("lvgl", "HW_CTL",
                       type=hw_type, id=hw_id, label=label.decode("utf-8", "replace"),
                       value=value, ok=True)
        return {"ok": True, "sent": payload.hex()}

    # ── 靜態 SPA ──
    if STATIC_DIR.is_dir():
        app.mount("/static", StaticFiles(directory=STATIC_DIR), name="static")

    @app.get("/")
    def index():
        f = STATIC_DIR / "index.html"
        if f.is_file():
            # no-store：UI 改版之後，用戶 refresh 一定拿到新檔（唔會卡舊 cache
            # 而搵唔到新控制項；2026-12-08 用家回報「倒數完」下拉搵唔到）。
            return FileResponse(f, headers={"Cache-Control": "no-store"})
        return JSONResponse({"ok": False, "err": "static/index.html 缺失"}, status_code=500)

    if autoconnect:
        try:
            _connect(state, {"sim": True} if autoconnect == "sim" else {"port": autoconnect})
        except Exception as e:                      # 開機自動連線失敗唔應該阻止 UI
            msg = _friendly_connect_error(autoconnect, e)
            state.autoconnect_error = msg
            print(f"[esp_webmaster] {msg}")

    app.state.esp = state        # 測試 / 除錯用：直接攞到 State
    return app


def _simple_file_op(state: State, fn, path: str, actor: str = "", deleted: bool = False):
    if not path:
        raise HTTPException(status_code=400, detail="缺 path")
    link = state.require()
    try:
        with state.lock:
            q = fn(link, path)
    except files.FileError as e:
        raise HTTPException(status_code=400, detail={"kind": e.kind, "msg": str(e)})
    except LinkError as e:
        raise HTTPException(status_code=504, detail=str(e))
    state.broadcast({"type": "file_changed", "path": q.get("path", path),
                     "actor": actor or "api", "size": q.get("size", 0),
                     "deleted": deleted})
    return {"ok": True, "data": {
        "path": q["path"], "exists": q["exists"], "size": q["size"],
        "sha256": q["sha256"].hex(), "pending": q["pending"], "free": q["free"],
    }}


# ── 本機隨身碟（MSC 捷徑）────────────────────────────────
# C 版 firmware 的官方做法：檔案上傳走 MSC，不需要 0x20xx。
# UI 只係讀寫「主機掛載咗嘅碟」；FAT 擁有權仍由 0x1103 file_mode 控制。

def _list_drives() -> list[dict]:
    out: list[dict] = []
    if os.name == "nt":
        for c in "CDEFGHIJKLMNOPQRSTUVWXYZ":
            p = Path(f"{c}:\\")
            try:
                if p.exists():
                    out.append({"path": str(p), "name": f"{c}:"})
            except OSError:
                pass
    elif sys.platform == "darwin":
        base = Path("/Volumes")
        if base.is_dir():
            for p in sorted(base.iterdir()):
                if p.is_dir() and not p.name.startswith("."):
                    out.append({"path": str(p), "name": p.name})
    else:
        for base in (Path("/media"), Path("/mnt"), Path("/run/media")):
            if base.is_dir():
                for p in sorted(base.iterdir()):
                    if p.is_dir():
                        out.append({"path": str(p), "name": p.name})
    return out


def _drive_paths(root: str, rel: str) -> tuple[Path, Path]:
    r = Path(root).expanduser().resolve()
    if not r.is_dir():
        raise HTTPException(status_code=400, detail="root 唔存在或唔係資料夾")
    s = str(rel or "/").replace("\\", "/").lstrip("/")
    parts = [x for x in s.split("/") if x and x != "."]
    if ".." in parts:
        raise HTTPException(status_code=400, detail="路徑唔准有 ..")
    p = (r.joinpath(*parts) if parts else r).resolve()
    try:
        p.relative_to(r)
    except ValueError:
        raise HTTPException(status_code=400, detail="路徑走出 root")
    return r, p


def _rel(root: Path, p: Path) -> str:
    return "/" if p == root else "/" + p.relative_to(root).as_posix()
