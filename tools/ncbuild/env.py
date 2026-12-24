"""路徑、IDF 解析、子行程。所有模組都從這裡拿共用的東西。"""
from __future__ import annotations

import json
import os
import re
import shlex
import shutil
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

TOOLS = Path(__file__).resolve().parent.parent      # tools/
ROOT = TOOLS.parent                                  # repo 根
FIRMWARE = ROOT / "firmware"
ARTIFACTS_NAME = "artifacts"

# 讓 `import board` 找得到 tools/board.py（板子 metadata 的真相）
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))


# ───────────────────────── 設定 ─────────────────────────

DEFAULT_CONFIG = {
    "default_board": None,
    "build": {
        "jobs": None,          # None = idf.py 自己決定（nproc）
        "archive": True,       # 產物複製到 artifacts/ 並帶時間戳
        "doctor": True,        # build 前跑環境健檢（快檢，不是全套）
        "output_dir": ARTIFACTS_NAME,
        "build_dir": None,     # None = <output_dir>/build（每塊板一個子目錄）
        "keep": 10,            # 每塊板子保留幾個歷史產物
    },
    "idf": {
        "path": None,          # 沒設就 ~/esp/esp-idf
        "per_chip": {},        # 例如 {"P4": "~/esp/esp-idf-p4"}
    },
    "serial": {"port": None, "baud": 115200},
}


def load_config(explicit: str | None = None) -> dict:
    """讀 make_config.json（或 --config 指定的），缺的鍵用預設補。"""
    path = None
    if explicit:
        path = Path(explicit).expanduser().resolve()
        if not path.exists():
            raise SystemExit(f"找不到設定檔：{path}")
    else:
        for name in ("make_config.json", "ncbuild.json", "make_config.example.json"):
            cand = ROOT / name
            if cand.exists():
                path = cand
                break

    cfg = json.loads(json.dumps(DEFAULT_CONFIG))  # deep copy
    if path and path.exists():
        try:
            user = json.loads(path.read_text(encoding="utf-8"))
        except json.JSONDecodeError as e:
            raise SystemExit(f"{path.name} 不是合法 JSON：{e}")
        for k, v in user.items():
            if isinstance(v, dict) and isinstance(cfg.get(k), dict):
                cfg[k].update(v)
            else:
                cfg[k] = v
        cfg["_path"] = str(path)
    return cfg


def artifacts_dir(cfg: dict) -> Path:
    # NC_ARTIFACTS_DIR：WebMaster 用自己嘅映像庫（同主程式 artifacts/ 分開）。
    # 只係 env override；CLI 冇設＝舊行為。
    d = Path(os.environ.get("NC_ARTIFACTS_DIR")
             or cfg.get("build", {}).get("output_dir") or ARTIFACTS_NAME).expanduser()
    return d if d.is_absolute() else ROOT / d


def build_root(cfg: dict) -> Path:
    """所有 CMake/IDF 中間檔的統一父目錄。

    預設 <artifacts>/build；`build.build_dir` 可以指到專案外（例如
    `~/.cache/esp_Net-Core/build`），專案樹就不會有 build_p4、build_p4c6。
    """
    raw = os.environ.get("NC_BUILD_ROOT") or (cfg.get("build") or {}).get("build_dir")
    if raw:
        d = Path(str(raw)).expanduser()
        return d if d.is_absolute() else ROOT / d
    return artifacts_dir(cfg) / "build"


def legacy_build_residue() -> list[Path]:
    """舊版 or 手動 idf.py 留喺 firmware/ 同 repo 根嘅建置生成物。

    只認已知嘅生成物路徑（build 目錄／sdkconfig），唔會碰源碼或 artifacts/。
    repo 根嗰批係更早期 IDF project root 仍在 repo 根嘅遺留；現時 IDF root
    係 firmware/，所以佢哋唔會再被任何 build 用，只會令人誤會／俾舊 target 嘅
    sdkconfig 誤導。make.py clean 會用同一份清單。
    """
    out: list[Path] = []
    for p in sorted(FIRMWARE.iterdir()):
        if p.is_dir() and (p.name == "build" or p.name.startswith("build_")):
            out.append(p)
    for name in ("sdkconfig", "sdkconfig.old"):
        p = FIRMWARE / name
        if p.exists():
            out.append(p)
    for p in sorted(ROOT.iterdir()):
        if p.is_dir() and (p.name == "build" or p.name.startswith("build_")):
            out.append(p)
    for name in ("sdkconfig", "sdkconfig.old", "managed_components", "dependencies.lock"):
        p = ROOT / name
        if p.exists():
            out.append(p)
    return out


def build_slug(port: "Port") -> str:
    """一個「板 × project」一個 build dir：<chip>_<output_name>。

    default project 用番 <chip>_<board>（同以前一樣）；非 default project 加
    __<project 目錄名>，避免同一個 build dir 互相洗掉 cache／sdkconfig。
    """
    return f"{port.hw.parent.name}_{port.output_name}"


def build_dir(cfg: dict, port: "Port") -> Path:
    # NC_BUILD_SUFFIX：WebMaster 的 WSL backend 用 "__wsl"——Windows 原生同 WSL
    # 產生的 CMakeCache 內有各自的絕對路徑，唔可以共用同一個 build dir（會 rebuild
    # 爆或者偷偷 configure 錯）。唔設＝舊行為。
    suffix = os.environ.get("NC_BUILD_SUFFIX") or ""
    return build_root(cfg) / f"{build_slug(port)}{suffix}"


def sdkconfig_path(cfg: dict, port: "Port") -> Path:
    return build_dir(cfg, port) / "sdkconfig"


# ───────────────────────── 板子 ─────────────────────────

@dataclass(frozen=True)
class Port:
    """一次建置的兩層身分：硬體板（必）＋ project（選）。"""
    hw: Path
    pj: Path | None
    board: dict
    chip: str
    default_pj: Path | None = None   # 這塊板的 default project（用來判斷 output 名）

    @property
    def hw_rel(self) -> str:
        return f"{self.hw.parent.name}/{self.hw.name}"

    @property
    def pj_rel(self) -> str:
        return "" if self.pj is None else f"{self.pj.parent.name}/{self.pj.name}"

    @property
    def name(self) -> str:
        return self.board.get("name", self.hw.name)

    @property
    def output_name(self) -> str:
        """artifacts／build dir／log 用的名字。

        - default project（或冇 project）：<硬體板>（同以前一樣）
        - `--no-project` 但這塊板有 default：<硬體板>__bare（唔會蓋走 default 的 image）
        - 指定非 default project：<硬體板>__<project 目錄名>
        """
        base = self.name
        if self.pj is None:
            return base if self.default_pj is None else f"{base}__bare"
        if self.default_pj is not None and self.pj == self.default_pj:
            return base
        return f"{base}__{self.pj.name}"


def resolve_board(query: str | None, *, project: str | None = None,
                  no_project: bool = False, require: bool = True) -> Port:
    """回傳硬體板 + project 的身分。

    查詢可以命中任一層：硬體板名、project 名、<chip>/<board>。
    沒有 project 參數 → 用這塊板的 default project（同名的或 default:true 的）；
    連 default 都沒有 → 純硬體（冇 project 預置）。

    project  = 指定 project（短名可：`--project demo` 會中 <硬體板>-Demo）
    no_project = 明確唔要 project（就算有 default 都用純硬體）
    """
    import board as boardmod   # tools/board.py

    try:
        pairs = boardmod.find_ports(query) if query else boardmod.find_ports(None)
    except SystemExit as e:
        raise SystemExit(str(e))
    if not pairs:
        raise SystemExit("ports/ 下沒有任何 board.json —— 先 python3 tools/board.py new …")
    if query is None and require:
        names = "、".join(boardmod.load_board(d).get("name", d.name) for d, _ in pairs)
        raise SystemExit(
            f"沒有指定板子（目前有：{names}）\n"
            f"  → python3 make.py build <硬體板> [--project <project>]\n"
            f"  → 常用的那塊可寫進 make_config.json 的 default_board"
        )
    d, p = pairs[0]
    b = boardmod.load_board(d)
    default_pj = boardmod.default_project_for_hardware(d)
    chosen: Path | None = default_pj

    if project is not None:
        if p is not None and default_pj is not None and p != default_pj:
            raise SystemExit(f"查詢 {query!r} 已經係 project {p.name!r}，"
                             f"唔可以同時再加 --project {project!r}")
        hit = boardmod.find_project_for_hardware(d, project)
        if hit is None:
            avail = boardmod.projects_for_hardware(d)
            hint = ("；有：" + "、".join(
                x.name + ("（default）" if x == default_pj else "") for x in avail)
                if avail else "（一個 project 都冇）")
            raise SystemExit(f"{b.get('name', d.name)} 冇 project {project!r}{hint}")
        chosen = hit
    elif no_project:
        chosen = None
    elif p is not None and p != default_pj:
        chosen = p          # 查詢本身就係非 default project（塊板冇 default 時亦然）
    else:
        chosen = default_pj
    return Port(hw=d, pj=chosen, board=b, chip=b["chip"], default_pj=default_pj)


def port_name(d: Path) -> str:
    """傳給 CMake 的 -DPORT（相對於 ports/hardware/）。"""
    return f"{d.parent.name}/{d.name}"


def project_name(d: Path | None) -> str:
    """傳給 CMake 的 -DPROJECT（相對於 ports/project/）；空字串 = 沒有 project。"""
    return "" if d is None else f"{d.parent.name}/{d.name}"


# ───────────────────────── IDF ─────────────────────────

def _webmaster_idf_dir(repo: Path) -> str | None:
    """讀 WebMaster 的設定（settings.local.json 優先），支援它裝在非慣例位置。"""
    for name in ("settings.local.json", "settings.json"):
        f = repo / "web_tools" / name
        if not f.exists():
            continue
        try:
            data = json.loads(f.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        d = (data.get("env") or {}).get("idf_dir")
        if d:
            return str(d)
    return None


# IDF checkout 的判準。用 tools/idf.py 而唔用 export.sh：
#   · Windows 版 IDF 只有 export.bat／export.ps1，用 export.sh 會令 Windows 永遠
#     找不到 IDF；
#   · 純 git clone（未跑 install.sh）都有 tools/idf.py，所以它答的是「係唔係 IDF」
#     而不是「裝好未」——後者由 idf.py --version 回答。
IDF_MARKER = Path("tools") / "idf.py"


def looks_like_idf(p: Path | None) -> bool:
    return p is not None and (Path(p) / IDF_MARKER).exists()


def idf_candidates(chip: str | None, cfg: dict) -> list[tuple[str, Path, bool]]:
    """回傳 [(來源, 路徑, 是否明確指定)]，順序 = 優先級。

    明確指定（環境變數、make_config、WebMaster、tenv 的 pin）即使路徑不存在都保留：
    出錯時要指住用戶寫的那個路徑，不可以靜靜跳去另一個 IDF——否則「以為用 6.1.1
    建置，實際用 6.0.3」正是版本記錄會騙人的原因。

    自動候選（repo 內 .idf、~/esp/**）要由呼叫端用 looks_like_idf() 過濾，避免一個
    空目錄（例如只剩 .idf/ 的空殼）遮住真正安裝好的 IDF。
    """
    per = (cfg.get("idf") or {}).get("per_chip") or {}
    repo = Path(__file__).resolve().parents[2]
    home = Path.home()
    out: list[tuple[str, Path, bool]] = []

    def add(source: str, raw, *, explicit: bool) -> None:
        if not raw:
            return
        p = Path(str(raw)).expanduser()
        if any(q == p for _, q, _ in out):
            return
        out.append((source, p, explicit))

    if chip:
        add(f"env IDF_{chip.upper()}", os.environ.get(f"IDF_{chip.upper()}"), explicit=True)
        add(f"make_config idf.per_chip[{chip.upper()}]",
            per.get(chip.upper()) or per.get(chip), explicit=True)
    add("env IDF_PATH", os.environ.get("IDF_PATH"), explicit=True)
    add("make_config idf.path", (cfg.get("idf") or {}).get("path"), explicit=True)
    add("env ESPWM_IDF_DIR", os.environ.get("ESPWM_IDF_DIR"), explicit=True)
    add("webmaster settings", _webmaster_idf_dir(repo), explicit=True)

    # 自動候選：先 repo 內（受限環境），再 ~/esp，再常見安裝位置。
    add("repo .idf/esp-idf", repo / ".idf" / "esp-idf", explicit=False)
    add("~/esp/esp-idf", home / "esp" / "esp-idf", explicit=False)
    esp = home / "esp"
    if esp.is_dir():
        for p in sorted(esp.glob("esp-idf-*")):
            add(f"~/esp/{p.name}", p, explicit=False)
    add("/opt/esp-idf", Path("/opt/esp-idf"), explicit=False)
    if os.name == "nt":
        for p in sorted(Path("C:/Espressif/frameworks").glob("esp-idf-*")):
            add(f"C:/Espressif/frameworks/{p.name}", p, explicit=False)
    add("~/.espressif/frameworks/esp-idf", home / ".espressif" / "frameworks" / "esp-idf",
        explicit=False)
    return out


def idf_path_for(chip: str, cfg: dict) -> Path:
    """決定這次建置用哪個 IDF。

    明確指定永遠優先（就算路徑錯都照回，讓 doctor／build 大聲報錯）；否則回第一個
    **真的存在** 的自動候選。舊版回第一個「字串」——repo 內一個空的 .idf/ 目錄就會遮住
    ~/esp/esp-idf，令 doctor 說找不到 IDF（2026-11-26 實際發生）。
    """
    cands = idf_candidates(chip, cfg)
    for _source, p, explicit in cands:
        if explicit:
            return p
    for _source, p, _explicit in cands:
        if looks_like_idf(p):
            return p
    return cands[0][1] if cands else Path.home() / "esp" / "esp-idf"


def idf_version(idf: Path) -> str | None:
    """version.txt 在新版 IDF 可能不存在（純 git clone），退回 git describe。"""
    vf = idf / "version.txt"
    if vf.exists():
        return vf.read_text().strip()
    if (idf / ".git").exists():
        rc, out = _git_capture(["describe", "--tags", "--always"], cwd=idf)
        if rc == 0 and out:
            return out.strip()
    return None


def export_prefix(idf: Path) -> str:
    return f'. "{idf}/export.sh" >/dev/null 2>&1'


def run_capture(argv: list, cwd: Path | None = None, timeout: float = 60,
                env: dict | None = None) -> tuple[int, str]:
    """直接執行 argv（唔經 shell／bash）；回 (rc, 合併輸出)。"""
    try:
        r = subprocess.run(
            [str(x) for x in argv],
            cwd=str(cwd) if cwd else None,
            env=env,
            capture_output=True, text=True, timeout=timeout,
            encoding="utf-8", errors="replace",
        )
        out = (r.stdout or "") + (r.stderr or "")
        return r.returncode, out.strip()
    except subprocess.TimeoutExpired:
        return 124, "timeout"
    except OSError as e:
        return 127, str(e)


def _stream_process(p: subprocess.Popen, log: Path | None, echo: bool,
                    header: str) -> int:
    """把子進程的 stdout（已含 stderr）同時寫去 console 同 log。"""
    fh = None
    if log:
        log.parent.mkdir(parents=True, exist_ok=True)
        fh = log.open("w", encoding="utf-8")
        fh.write(f"# {header}\n\n")
    try:
        assert p.stdout is not None
        for line in p.stdout:
            if echo:
                sys.stdout.write(line)
                sys.stdout.flush()
            if fh:
                fh.write(line)
    finally:
        if fh:
            fh.close()
    return p.wait()


def bash(cmd: str, cwd: Path | None = None, log: Path | None = None,
         echo: bool = True) -> int:
    """跑 bash -c；有 log 就同時寫檔。回傳 exit code。"""
    p = subprocess.Popen(
        ["bash", "-c", cmd],
        cwd=str(cwd) if cwd else None,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        # Windows 的 console 預設 cp950：idf.py／git 一印中文或 box-drawing 字元就
        # UnicodeDecodeError（reader thread 死掉 → stdout 變 None）。一律用 UTF-8。
        encoding="utf-8",
        errors="replace",
        bufsize=1,
    )
    return _stream_process(p, log, echo, cmd)


def bash_capture(cmd: str, cwd: Path | None = None, timeout: int = 60) -> tuple[int, str]:
    try:
        r = subprocess.run(["bash", "-c", cmd], cwd=str(cwd) if cwd else None,
                           capture_output=True, text=True, timeout=timeout,
                           encoding="utf-8", errors="replace")
        out = (r.stdout or "") + (r.stderr or "")
        return r.returncode, out.strip()
    except subprocess.TimeoutExpired:
        return 124, "timeout"


def idf_env(idf_dir: Path | None = None) -> dict:
    """砌出「可以直接跑 idf.py」的環境（Windows 原生唔經 bash）。

    同 web_tools/webmaster/env.py 的 idf_env 一樣：唔行 export.ps1（佢在非互動
    subprocess 會 psutil.NoSuchProcess），直接組 IDF_PATH／工具鏈 PATH／
    IDF_PYTHON_ENV_PATH。2026-11-18 hello_world 實測 set-target 19.1s＋build 27.7s。
    """
    d = Path(idf_dir) if idf_dir else (ROOT / ".idf" / "esp-idf")
    tools = Path(os.environ.get("IDF_TOOLS_PATH") or (d.parent / "tools"))
    e = dict(os.environ)
    e["IDF_PATH"] = str(d)
    e["IDF_TOOLS_PATH"] = str(tools)
    e["PYTHONIOENCODING"] = "utf-8"
    e["PYTHONUTF8"] = "1"

    ver = None
    vf = d / "version.txt"
    if vf.exists():
        try:
            ver = vf.read_text(encoding="utf-8").strip()
        except OSError:
            ver = None
    if not ver and (d / ".git").exists():
        rc, out = _git_capture(["describe", "--tags", "--always"], cwd=d, timeout=8)
        if rc == 0 and out:
            ver = out.splitlines()[0].strip()
    if ver:
        e["ESP_IDF_VERSION"] = ver.lstrip("v")

    extra: list[str] = []
    penv_root = tools / "python_env"
    if penv_root.is_dir():
        for c in sorted(penv_root.glob("idf*_py*_env")):
            e["IDF_PYTHON_ENV_PATH"] = str(c)
            for sub in ("Scripts", "bin"):
                if (c / sub).is_dir():
                    extra.append(str(c / sub))
            break

    tdir = tools / "tools"
    if tdir.is_dir():
        # gcc／cmake 等工具在 <tool>/<version>/bin；ninja／idf-exe／ccache 則直接
        # 放 exe 在版本目錄。兩款都要入 PATH，否則 idf.py 會搵系統版或者話冇 ninja。
        for b in list(tdir.glob("*/*/bin")) + list(tdir.glob("*/*/*/bin")):
            if b.is_dir():
                extra.append(str(b))
        for exe_name in ("ninja.exe", "idf.py.exe", "ccache.exe"):
            try:
                for hit in tdir.glob(f"**/{exe_name}"):
                    extra.append(str(hit.parent))
            except OSError:
                pass
        rom_root = tdir / "esp-rom-elfs"
        if rom_root.is_dir():
            vers = sorted(p for p in rom_root.iterdir() if p.is_dir())
            if vers:
                e["ESP_ROM_ELF_DIR"] = str(vers[-1]) + os.sep

    # component manager 的 cache 預設喺 %LOCALAPPDATA%／~/.espressif；受限帳戶
    # 或沙箱可能寫唔到 → 指去 repo 內（唔係原始碼）的 cache。已設定就尊重。
    e.setdefault("IDF_COMPONENT_CACHE_PATH",
                 str(ROOT / "artifacts" / "build" / "_cmp_cache"))

    tmp_dir = tools / "tmp"
    try:
        tmp_dir.mkdir(parents=True, exist_ok=True)
        e["TMP"] = str(tmp_dir)
        e["TEMP"] = str(tmp_dir)
    except OSError:
        pass

    if extra:
        seen, uniq = set(), []
        for p in extra:
            if p not in seen:
                seen.add(p)
                uniq.append(p)
        e["PATH"] = os.pathsep.join(uniq + [e.get("PATH", "")])
    return e


def idf_python(idf: Path) -> Path | None:
    """IDF 自己的 python（Windows 原生跑 idf.py 用）。"""
    try:
        penv = idf_env(idf).get("IDF_PYTHON_ENV_PATH")
    except Exception:
        return None
    if not penv:
        return None
    root = Path(penv)
    for rel in ("Scripts/python.exe", "Scripts/python", "bin/python", "bin/python3"):
        cand = root / rel
        if cand.is_file():
            return cand
    return None


def idf_shell_command(idf: Path, args: list, extra_env: dict | None = None,
                      cwd: Path | None = None) -> str:
    """POSIX（macOS／Linux／真 bash）行 idf.py 的 shell 命令。"""
    env_prefix = "".join(f"{k}={shlex.quote(str(v))} "
                         for k, v in (extra_env or {}).items())
    return (f'{export_prefix(idf)} && cd {shlex.quote(str(cwd or FIRMWARE))} && '
            f'{env_prefix}idf.py '
            + " ".join(shlex.quote(str(a)) for a in args))


def idf_run(idf: Path, args: list, *, extra_env: dict | None = None,
            cwd: Path | None = None, log: Path | None = None,
            echo: bool = True) -> int:
    """跑 idf.py：Windows 直接 subprocess（唔經 bash／WSL），POSIX 用 export.sh。

    為什麼 Windows 要繞過 bash：Windows 的 `bash` 通常係 WSL，讀唔到 `C:\\...`
    路徑；Git Bash 又唔一定有。直接叫 IDF 自己的 python＋idf_env 最可靠。
    args 係未加引號的參數 list；shell quoting 只喺 POSIX 分支做。
    """
    cwd = cwd or FIRMWARE
    if os.name == "nt":
        e = idf_env(idf)
        py = idf_python(idf)
        if py is None:
            print(f"✘ 搵唔到 IDF 的 python env（{idf}）")
            return 127
        e.update({str(k): str(v) for k, v in (extra_env or {}).items()})
        idfpy = idf / IDF_MARKER
        argv = [str(py), str(idfpy), *[str(a) for a in args]]
        p = subprocess.Popen(
            argv, cwd=str(cwd), env=e,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, encoding="utf-8", errors="replace", bufsize=1,
        )
        return _stream_process(p, log, echo, f"{py} {idfpy} " + " ".join(argv[2:]))
    cmd = idf_shell_command(idf, args, extra_env, cwd)
    return bash(cmd, log=log, echo=echo)


def idf_capture(idf: Path, args: list, *, timeout: float = 120) -> tuple[int, str]:
    """跑 idf.py 並收回輸出（doctor 用）。"""
    if os.name == "nt":
        e = idf_env(idf)
        py = idf_python(idf)
        if py is None:
            return 127, "搵唔到 IDF 的 python env"
        return run_capture([py, idf / IDF_MARKER, *args], cwd=FIRMWARE,
                           timeout=timeout, env=e)
    cmd = (f'{export_prefix(idf)} && cd {shlex.quote(str(FIRMWARE))} && idf.py '
           + " ".join(shlex.quote(str(a)) for a in args))
    return bash_capture(cmd, timeout=int(timeout))


def idf_python_capture(idf: Path, args: list, *, timeout: float = 120) -> tuple[int, str]:
    """用 IDF python 跑 `python ...`（例如 `-m esptool version`）。"""
    if os.name == "nt":
        e = idf_env(idf)
        py = idf_python(idf)
        if py is None:
            return 127, "搵唔到 IDF 的 python env"
        return run_capture([py, *args], cwd=FIRMWARE, timeout=timeout, env=e)
    cmd = (f'{export_prefix(idf)} && cd {shlex.quote(str(FIRMWARE))} && python '
           + " ".join(shlex.quote(str(a)) for a in args))
    return bash_capture(cmd, timeout=int(timeout))


# ───────────────────────── 雜項 ─────────────────────────

def human(n: int | float) -> str:
    for unit in ("B", "KB", "MB", "GB"):
        if abs(n) < 1024 or unit == "GB":
            return f"{n:.1f} {unit}" if unit != "B" else f"{int(n)} B"
        n /= 1024
    return f"{n:.1f} GB"


def _git_capture(args: list[str], cwd: Path = ROOT, timeout: float = 20) -> tuple[int, str]:
    """直接跑 git（唔經 bash）——Windows 冇可用 bash 時版本／dirty 仍然準。"""
    return run_capture(["git", *args], cwd=cwd, timeout=timeout)


def git_rev() -> str:
    rc, out = _git_capture(["rev-parse", "--short", "HEAD"])
    return out.splitlines()[-1] if rc == 0 and out.strip() else "unknown"


def project_ver() -> str:
    """韌體版本＝git describe --tags --always --dirty。

    同一次 configure 只計一次；build dir 會 cache PROJECT_VER，所以一定要在每次
    idf.py 都明確傳 -DPROJECT_VER，否則改完 code 但 build dir 重 configure 時
    可能沿用舊版本（status／OTA／image 三方版本就會唔一致）。
    """
    rc, out = _git_capture(["describe", "--tags", "--always", "--dirty"])
    return out.strip() if rc == 0 and out.strip() else git_rev()


def git_dirty() -> bool:
    rc, out = _git_capture(["status", "--porcelain"])
    return rc == 0 and bool(out)


def _port_sort_key(p: str) -> list[tuple[int, object]]:
    """自然排序：COM3 < COM10（純字串排序會把 COM10 排前面）。"""
    out: list[tuple[int, object]] = []
    for token in re.split(r"(\d+)", p):
        if not token:
            continue
        out.append((0, int(token)) if token.isdigit() else (1, token.lower()))
    return out


def serial_ports() -> list[str]:
    """USB 序列埠。

    glob 只覆蓋 POSIX 的慣例路徑；Windows 的 COM* 要靠 pyserial 的 list_ports。
    tenv／doctor 要在三種機器上都答得出「有冇板」，所以這裡統一做一次；其餘工具
    只拿結果，不再各自判斷平台。
    """
    out: list[str] = []
    for pat in ("/dev/cu.usbmodem*", "/dev/tty.usbmodem*", "/dev/ttyACM*", "/dev/ttyUSB*"):
        out.extend(str(p) for p in sorted(Path("/").glob(pat.lstrip("/"))))
    # Windows 的 COM* 唔會出現在 /dev，要靠 pyserial。POSIX 的 glob 已經夠，
    # 而且 pyserial 會把 Bluetooth／debug console 也列出來——那些不是板，
    # 混進來會令 flash 選錯 port、tenv 每次白等 timeout。
    if os.name == "nt":
        try:
            from serial.tools import list_ports   # pyserial；冇裝就跳過
            for info in list_ports.comports():
                dev = getattr(info, "device", None)
                # vid 有值 = 真 USB 序列裝置；主機板內建 COM1 沒有 vid。
                if dev and getattr(info, "vid", None) is not None and dev not in out:
                    out.append(str(dev))
        except Exception:
            pass       # 沒有 pyserial 不是致命錯：build 不需要 serial

    return sorted(set(out), key=_port_sort_key)


def pick_port(cfg: dict, explicit: str | None) -> str | None:
    if explicit:
        return explicit
    cfgp = (cfg.get("serial") or {}).get("port")
    if cfgp:
        return cfgp
    ports = serial_ports()
    return ports[0] if ports else None


def which(name: str) -> str | None:
    return shutil.which(name)
