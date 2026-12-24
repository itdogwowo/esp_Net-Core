"""WebMaster server 自己嘅重啟 helper（由 /api/server/restart 叫）。

流程：
- server endpoint 叫 `spawn_restart_helper(...)` 起一個 detached helper 子進程，
  然後叫 uvicorn `should_exit = True`。
- helper 等舊 PID 死、port 空返，再用原本 run.py 嘅命令行參數開新 server
  （強制加 --no-open，唔會重複開瀏覽器分頁）。stdout/stderr 寫去 temp log。
- Stop 唔需要 helper：endpoint 直接叫 uvicorn should_exit。

呢個 module 只係 process control，唔改任何 ports／catalog／artifact state。
"""
from __future__ import annotations

import json
import os
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def restart_command(argv: list[str] | None = None) -> list[str]:
    """用原本 sys.argv（run.py + 原本 flags）砌新 server command，強制 --no-open。"""
    av = list(sys.argv if argv is None else argv)
    run_py = Path(av[0]).resolve()
    cmd = [sys.executable, str(run_py), *av[1:]]
    if "--no-open" not in cmd:
        cmd.append("--no-open")
    return cmd


def _pid_alive(pid: int) -> bool:
    """跨平台問「呢個 PID 仲生存？」（Windows 唔用 os.kill(pid,0)，會 terminate）。"""
    if os.name == "nt":
        try:
            import ctypes
            k32 = ctypes.windll.kernel32
            handle = k32.OpenProcess(0x1000, False, int(pid))  # PROCESS_QUERY_LIMITED_INFORMATION
            if not handle:
                return False
            try:
                k32.CloseHandle(handle)
            except Exception:
                pass
            return True
        except Exception:
            return False
    try:
        os.kill(int(pid), 0)
        return True
    except OSError:
        return False


def _port_open(host: str, port: int) -> bool:
    try:
        with socket.create_connection((host, int(port)), timeout=0.25):
            return True
    except OSError:
        return False


def wait_for_old_exit(pid: int, host: str, port: int, timeout: float = 45.0) -> bool:
    """等舊 process 消失（最多 timeout 秒）；之後再等 port 真係放返。"""
    deadline = time.time() + timeout
    while time.time() < deadline:
        if not _pid_alive(pid):
            break
        time.sleep(0.2)
    else:
        return False
    # 有機會 PID 冇咗但 socket 仲未 release（Windows 極少）；最多再等 10 秒。
    while time.time() < deadline + 10:
        if not _port_open(host, port):
            return True
        time.sleep(0.2)
    return True


def _popen_detached(cmd: list[str], cwd: str | None,
                    stdout=None, stderr=None,
                    env: dict | None = None) -> subprocess.Popen:
    kwargs: dict = {
        "cwd": cwd,
        "stdin": subprocess.DEVNULL,
        "stdout": stdout if stdout is not None else subprocess.DEVNULL,
        "stderr": stderr if stderr is not None else subprocess.DEVNULL,
        "close_fds": True,
    }
    if env is not None:
        kwargs["env"] = env
    if os.name == "nt":
        kwargs["creationflags"] = (
            getattr(subprocess, "DETACHED_PROCESS", 0x8)
            | getattr(subprocess, "CREATE_NEW_PROCESS_GROUP", 0x200)
            | getattr(subprocess, "CREATE_NO_WINDOW", 0x8000000)
        )
    else:
        kwargs["start_new_session"] = True
    return subprocess.Popen(cmd, **kwargs)


def spawn_restart_helper(pid: int, host: str, port: int, cmd: list[str],
                         cwd: str | None = None, log_path: str | None = None) -> int:
    """起 detached helper；returns helper pid。server endpoint 跟住叫 uvicorn exit。"""
    info = {
        "pid": int(pid), "host": host, "port": int(port),
        "cmd": list(cmd), "cwd": cwd or os.getcwd(),
        "log": log_path or str(Path(tempfile.gettempdir()) / "esp-webmaster-server.log"),
    }
    env = dict(os.environ)
    env["ESPWM_SERVER_CTL"] = json.dumps(info, ensure_ascii=False)
    helper = [sys.executable, str(Path(__file__).resolve())]
    proc = _popen_detached(helper, cwd=cwd or os.getcwd(), env=env)
    return proc.pid


def _run_helper(info: dict) -> int:
    """helper 主體：等舊 server 完全退出 → 重新開 run.py → exit。"""
    log_path = info.get("log") or str(Path(tempfile.gettempdir()) / "esp-webmaster-server.log")
    ok = wait_for_old_exit(int(info["pid"]), info.get("host", "127.0.0.1"),
                           int(info["port"]), timeout=45.0)
    # 唔好阻住 helper 自己：就算 timeout 都試一次（可能係 PID 重用），由新 server 自己揀。
    try:
        os.makedirs(os.path.dirname(log_path), exist_ok=True)
    except OSError:
        pass
    try:
        out = open(log_path, "ab")
    except OSError:
        out = None
    try:
        _popen_detached(info["cmd"], cwd=info.get("cwd"), stdout=out, stderr=out)
    except OSError as exc:
        if out:
            try:
                out.write(f"[esp_webmaster] restart failed: {exc}\n".encode("utf-8", "replace"))
            except OSError:
                pass
        return 3
    finally:
        if out:
            out.close()
    return 0 if ok else 4


def main() -> int:
    raw = os.environ.pop("ESPWM_SERVER_CTL", "")
    if not raw:
        return 2
    try:
        info = json.loads(raw)
    except ValueError:
        return 2
    if not isinstance(info, dict) or "cmd" not in info:
        return 2
    return _run_helper(info)


if __name__ == "__main__":
    raise SystemExit(main())
