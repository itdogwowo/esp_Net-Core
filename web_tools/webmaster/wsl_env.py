"""WSL 自動探測（Windows）：列出 distro、喺入面搵 ESP-IDF 同 repo 路徑。

為什麼要呢個 module：Windows 的主機可能有兩個 IDF 來源——Windows 原生（repo
`.idf`／`~/esp`）同 WSL 入面（`$HOME/esp/esp-idf`）。WebMaster 之前只探 Windows
路徑，所以「WSL 有個 IDF 可以 build」係睇唔到嘅。呢度只讀探測：唔會安裝、唔會
改任何 WSL 設定。

實測兩個陷阱：
1. `wsl.exe -l -v` 輸出係 UTF-16LE（混入 NUL byte），直接當 UTF-8 讀會亂碼；
   → 一律收 bytes，再由 `_decode()` 判斷。
2. 裝了 WSL 唔等於用得到：服務／權限問題會回 `Wsl/E_ACCESSDENIED`。
   → 每個 distro 都係獨立 state（error／no-idf／no-repo／ok），唔會扮成功。
"""
from __future__ import annotations

import os
import re
import shlex
import shutil
import subprocess
import threading
import time
from pathlib import Path

PROBE_TIMEOUT = 20.0
CACHE_TTL = 60.0
_REPO_ROOT = Path(__file__).resolve().parents[2]

_lock = threading.Lock()
_cache: dict = {"at": 0.0, "data": None}


def _is_windows() -> bool:
    """獨立成函式：測試可以 patch 佢，而唔需要改 os.name（會搞壞 pathlib）。"""
    return os.name == "nt"


def _decode(raw: bytes | str | None) -> str:
    """WSL CLI 可能係 UTF-16LE（有 BOM 或 NUL）、UTF-8、或 Windows ANSI。"""
    if raw is None:
        return ""
    if isinstance(raw, str):
        return raw.replace("\x00", "").strip()
    if raw.startswith(b"\xff\xfe"):
        return raw[2:].decode("utf-16-le", "replace").strip("\x00\r\n \t")
    if raw.startswith(b"\xfe\xff"):
        return raw[2:].decode("utf-16-be", "replace").strip("\x00\r\n \t")
    if b"\x00" in raw[:240]:
        return raw.decode("utf-16-le", "replace").strip("\x00\r\n \t")
    try:
        return raw.decode("utf-8").strip()
    except UnicodeDecodeError:
        pass
    try:
        return raw.decode("mbcs").strip()          # Windows 限定
    except (LookupError, UnicodeDecodeError):
        return raw.decode("utf-8", "replace").strip()


def _wsl_exe() -> str | None:
    if not _is_windows():
        return None
    return shutil.which("wsl.exe") or shutil.which("wsl")


def _registry_distros() -> list[dict]:
    """由 HKCU\\...\\Lxss 讀 distro 清單（唔使開 WSL 就拎到名／版本／預設）。"""
    try:
        import winreg
    except ImportError:
        return []
    path = r"Software\Microsoft\Windows\CurrentVersion\Lxss"
    try:
        root = winreg.OpenKey(winreg.HKEY_CURRENT_USER, path)
    except OSError:
        return []
    try:
        default_guid = ""
        try:
            default_guid = str(winreg.QueryValueEx(root, "DefaultDistribution")[0])
        except OSError:
            pass
        out: list[dict] = []
        i = 0
        while True:
            try:
                guid = winreg.EnumKey(root, i)
            except OSError:
                break
            i += 1
            try:
                with winreg.OpenKey(root, guid) as sub:
                    name = str(winreg.QueryValueEx(sub, "DistributionName")[0])
                    try:
                        version = int(winreg.QueryValueEx(sub, "Version")[0])
                    except (OSError, ValueError, TypeError):
                        version = 0
                    try:
                        base = str(winreg.QueryValueEx(sub, "BasePath")[0])
                    except OSError:
                        base = ""
            except OSError:
                continue
            out.append({"name": name, "version": version,
                        "default": bool(default_guid and guid == default_guid),
                        "basePath": base})
        return out
    finally:
        try:
            winreg.CloseKey(root)
        except OSError:
            pass


def win_to_wsl(path: str | os.PathLike) -> str:
    """`C:\\a\\b` → `/mnt/c/a/b`（WSL 預設掛載）。非磁碟機路徑就只轉斜線。"""
    s = str(path).replace("\\", "/")
    m = re.match(r"^([A-Za-z]):/?(.*)$", s)
    if m:
        drive, rest = m.group(1).lower(), m.group(2).lstrip("/")
        return f"/mnt/{drive}/{rest}" if rest else f"/mnt/{drive}"
    return s


def _run_wsl(args: list[str], timeout: float = PROBE_TIMEOUT,
             input_text: str | None = None) -> tuple[int, str]:
    """跑 wsl.exe（argv，唔經 Windows shell）；回 (rc, 文字)。唔會 raise。

    input_text 會寫去 WSL 子進程的 stdin（probe script 用 `sh -s` 由 stdin 讀）。
    """
    exe = _wsl_exe()
    if not exe:
        return 127, "搵唔到 wsl.exe"
    # WSL_UTF8=1：wsl.exe 本身的錯誤訊息用 UTF-8（預設係混合 UTF-16LE／ANSI，
    # 實測 `wsl -d Ubuntu` 回 E_ACCESSDENIED 時直接 decode 會亂碼）。
    env2 = dict(os.environ)
    env2["WSL_UTF8"] = "1"
    data = input_text.encode("utf-8") if isinstance(input_text, str) else input_text
    try:
        r = subprocess.run([exe, *args], input=data, capture_output=True,
                           timeout=timeout, env=env2)
    except subprocess.TimeoutExpired:
        return 124, f"wsl.exe 冇回應（超過 {timeout:.0f}s）"
    except OSError as e:
        return 127, f"wsl.exe 執行失敗：{e}"
    out = _decode(r.stdout)
    err = _decode(r.stderr)
    return r.returncode, "\n".join(x for x in (out, err) if x)


def _probe_script(wsl_repo: str | None) -> str:
    """喺 distro 入面行的一次性唯讀 shell；輸出用 TAB 分隔，方便 parse。"""
    lines = ['printf "HOME\\t%s\\n" "$HOME"']
    if wsl_repo:
        q = shlex.quote(wsl_repo)
        lines.append(f"if [ -d {q} ]; then printf 'REPO_OK\\t1\\n'; else printf 'REPO_OK\\t0\\n'; fi")
    lines += [
        'for d in "$HOME/esp/esp-idf" "$HOME/esp-idf" /opt/esp-idf "$HOME"/esp/esp-idf-*; do',
        '  if [ -f "$d/tools/idf.py" ]; then',
        '    v="?"',
        '    if [ -f "$d/version.txt" ]; then v=$(tr -d "\\r\\n" < "$d/version.txt"); '
        'elif command -v git >/dev/null 2>&1; then '
        'v=$(git -C "$d" describe --tags --always --dirty 2>/dev/null || echo "?"); fi',
        '    printf "IDF\\t%s\\t%s\\n" "$d" "$v"',
        '  fi',
        'done',
        'command -v python3 >/dev/null 2>&1 && printf "PY3\\t1\\n" || printf "PY3\\t0\\n"',
        'printf "PROBE_OK\\t1\\n"',
    ]
    return "\n".join(lines)


def _parse_probe(out: str) -> dict:
    infos: dict = {"idf": [], "home": None, "repoOk": False, "py3": False, "ok": False}
    for line in out.splitlines():
        parts = line.rstrip("\r").split("\t")
        tag = parts[0].strip()
        if tag == "IDF" and len(parts) >= 3:
            item = {"path": parts[1], "version": parts[2] or "?"}
            if item not in infos["idf"]:
                infos["idf"].append(item)
        elif tag == "HOME" and len(parts) >= 2:
            infos["home"] = parts[1]
        elif tag == "REPO_OK" and len(parts) >= 2:
            infos["repoOk"] = parts[1] == "1"
        elif tag == "PY3" and len(parts) >= 2:
            infos["py3"] = parts[1] == "1"
        elif tag == "PROBE_OK":
            infos["ok"] = True
    return infos


def probe_distro(name: str, version: int = 0, default: bool = False,
                 win_repo: str | os.PathLike | None = None) -> dict:
    """探一個 distro：有冇 IDF、睇唔睇到 repo、有冇 python3。"""
    repo = win_repo if win_repo is not None else _REPO_ROOT
    wsl_repo = win_to_wsl(repo)
    # ⚠ 唔可以 `sh -c <script>`：wsl.exe 經 Windows command line 傳多行 script，
    # 內裡嘅 `$d`／引號會被拆爛（實測 `$d` 變空 → IDF 永遠探唔到）。把 script 經
    # stdin 餵畀 `sh -s`，shell 唔使再處理 Windows 引號。
    rc, out = _run_wsl(["-d", name, "--", "sh", "-s"],
                       input_text=_probe_script(wsl_repo))
    d: dict = {"name": name, "version": version, "default": default,
               "wslRepo": wsl_repo, "idfs": [], "state": "error",
               "error": None, "usable": False}
    if rc != 0:
        msg = " ".join(ln.strip() for ln in out.splitlines() if ln.strip())
        d["error"] = (msg[:240] or f"wsl.exe 回傳 {rc}")
        if "E_ACCESSDENIED" in msg:
            # 2026-12-24 實測：DSH workspace-write 沙箱會將 workspace 內 exe 標
            # Low Mandatory Level；由佢啟動嘅 Python 再叫 wsl.exe 會 E_ACCESSDENIED。
            # 唔係唔夠 admin，係進程 integrity 太低；正常權限（Medium）啟動即可。
            d["hint"] = ("WSL 拒絕低完整性（Low integrity）進程："
                         "用正常權限的 Python 啟動 WebMaster（唔好由受限沙箱啟動），"
                         "或將該 python.exe 設回 Medium integrity。")
        return d
    parsed = _parse_probe(out)
    d["idfs"] = parsed["idf"]
    d["repoOk"] = parsed["repoOk"]
    d["py3"] = parsed["py3"]
    if not parsed["ok"]:
        first = next((ln.strip() for ln in out.splitlines() if ln.strip()), "")
        d["error"] = "WSL 探測輸出唔完整" + (f"：{first[:160]}" if first else "")
        return d
    if not parsed["idf"]:
        d["state"] = "no-idf"
        d["error"] = "WSL 入面搵唔到 ESP-IDF（$HOME/esp/esp-idf 等）"
        return d
    if not parsed["repoOk"]:
        d["state"] = "no-repo"
        d["error"] = f"WSL 見唔到 repo：{wsl_repo}"
        return d
    if not parsed["py3"]:
        d["state"] = "no-python"
        d["error"] = "WSL 入面冇 python3（make.py 需要）"
        return d
    d["state"] = "ok"
    d["usable"] = True
    return d


def probe(force: bool = False, win_repo: str | os.PathLike | None = None) -> dict:
    """完整 WSL 狀態；有 60s cache（`force=True` 重新探）。唔會 raise。"""
    if not _is_windows():
        return {"supported": False, "exe": None, "distros": [], "usable": False,
                "error": None, "checkedAt": time.time(),
                "reason": "非 Windows：唔需要 WSL"}
    now = time.time()
    with _lock:
        if (not force and _cache["data"] is not None
                and now - _cache["at"] < CACHE_TTL):
            return _cache["data"]
    exe = _wsl_exe()
    distros: list[dict] = []
    error = None
    if not exe:
        error = "搵唔到 wsl.exe（WSL 未安裝？）"
    else:
        try:
            distros = _registry_distros()
        except Exception as e:                       # 註冊表讀唔到都唔應該 500
            distros = []
            error = f"讀 WSL distro 清單失敗：{e}"
        if not distros and not error:
            error = "WSL 未安裝任何 distro"
        for item in distros:
            try:
                item.update(probe_distro(item["name"], item.get("version", 0),
                                         item.get("default", False), win_repo))
            except Exception as e:                   # 單一 distro 失敗唔影響其他
                item.update({"state": "error", "usable": False, "error": str(e),
                             "idfs": [], "repoOk": False})
        if distros and error is None:
            usable_any = any(d.get("usable") for d in distros)
            if not usable_any:
                error = next((d.get("error") for d in distros if d.get("error")), None)
    data = {"supported": True, "exe": exe, "distros": distros,
            "usable": any(d.get("usable") for d in distros),
            "error": error, "checkedAt": now}
    with _lock:
        _cache["at"] = now
        _cache["data"] = data
    return data


def clear_cache() -> None:
    """測試用：清 cache。"""
    with _lock:
        _cache["at"] = 0.0
        _cache["data"] = None
