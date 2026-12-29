#!/usr/bin/env python3
"""ESPTOOL（ROM／USB-Serial-JTAG）燒錄：server 暫放序列埠，跑 esptool，再重新連線。

為什麼不是瀏覽器 Web Serial（esptool-js）：
  序列埠只可以有一個擁有者。這個工作臺的價值是「UI 與 AI 同時用同一條線」，
  所以燒錄都經 server；UI 只是下指令。功能等同 esptool-js，但多 client 安全。
"""
from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path
from typing import Callable

PCT_RE = re.compile(r"\((\d+)\s*%\)")
_FLASH_ARG_OPTIONS = {
    "--flash-mode": "--flash_mode",
    "--flash-freq": "--flash_freq",
    "--flash-size": "--flash_size",
    # 部分舊／新 IDF 版本會寫底線
    "--flash_mode": "--flash_mode",
    "--flash_freq": "--flash_freq",
    "--flash_size": "--flash_size",
}


class FlashError(RuntimeError):
    pass


def _after_for(before: str, *, erase: bool = False) -> str:
    """揀 `--after`：USB-Serial-JTAG 一定要 watchdog reset。

    esptool 預設 hard reset 對 USJ 只係脈衝 RTS：核心 reset 但**唔會重新取 boot 腳位**，
    晶片會留喺 download mode → 燒完 app 唔起、server 亦連唔返（`build_and_flash.md`
    §5.4 記錄過的坑）。watchdog reset 會真正重新開機，board 返 app。
    UART（default-reset）板照用 hard reset。erase-flash 例外：抹完冇 app，
    留喺 ROM 等下一次燒錄更合理。
    """
    if erase:
        return "hard_reset"
    return "watchdog_reset" if before.replace("-", "_") == "usb_reset" else "hard_reset"


def build_cmd(port: str, image_path: str | None, *, offset: int = 0,
              baud: int = 460800, chip: str = "", before: str = "usb_reset",
              erase: bool = False) -> list[str]:
    cmd = [sys.executable, "-m", "esptool", "--port", port, "--baud", str(baud)]
    if chip:
        cmd += ["--chip", chip]
    cmd += ["--before", before, "--after", _after_for(before, erase=erase), "--no-stub"]
    if erase:
        cmd.append("erase_flash")
    elif image_path:
        cmd += ["write_flash", hex(int(offset)), image_path]
    else:
        raise FlashError("冇 image 又冇 erase")
    return cmd


def build_info_cmd(port: str, *, chip: str = "", before: str = "usb_reset") -> list[str]:
    cmd = [sys.executable, "-m", "esptool", "--port", port]
    if chip:
        cmd += ["--chip", chip]
    cmd += ["--before", before, "--after", _after_for(before), "--no-stub", "flash_id"]
    return cmd


def parse_flash_args(folder: Path | str) -> tuple[list[str], list[tuple[int, Path]]]:
    """讀 WebMaster build 收集出嚟嘅 flash_args（bootloader／partition／app）。

    collect_flash_bins() 會把檔案攤平放喺同一個 folder，但 flash_args 仍然
    保留 bootloader/bootloader.bin 呢種相對路徑；所以兩種都搵。任何缺檔／
    未支援選項／path traversal 都大聲報錯，唔會靜默漏燒其中一格。
    """
    folder = Path(folder)
    args_path = folder / "flash_args"
    try:
        lines = [ln.strip() for ln in args_path.read_text(encoding="utf-8").splitlines()
                 if ln.strip() and not ln.lstrip().startswith("#")]
    except OSError as e:
        raise FlashError(f"讀唔到完整更新清單 {args_path}：{e}") from e
    if not lines:
        raise FlashError("flash_args 係空")

    opts: list[str] = []
    tokens = lines[0].split()
    i = 0
    while i < len(tokens):
        tok = tokens[i]
        if tok not in _FLASH_ARG_OPTIONS:
            raise FlashError(f"flash_args 有未支援選項：{tok}")
        if i + 1 >= len(tokens):
            raise FlashError(f"flash_args 選項 {tok} 缺值")
        opts += [_FLASH_ARG_OPTIONS[tok], tokens[i + 1]]
        i += 2

    root = folder.resolve()
    images: list[tuple[int, Path]] = []
    for line in lines[1:]:
        parts = line.split()
        if len(parts) < 2:
            continue
        try:
            off = int(parts[0], 0)
        except ValueError as e:
            raise FlashError(f"flash_args 位址唔啱：{line!r}") from e
        rel = Path(parts[1])
        if rel.is_absolute() or ".." in rel.parts:
            raise FlashError(f"flash_args 路徑唔准跳出 build 目錄：{parts[1]!r}")
        candidates = [folder / rel]
        if rel.parent != Path("."):
            candidates.append(folder / rel.name)  # 收集後已攤平
        found = None
        for cand in candidates:
            try:
                resolved = cand.resolve()
                resolved.relative_to(root)
            except (OSError, ValueError):
                continue
            if resolved.is_file():
                found = resolved
                break
        if found is None:
            raise FlashError(f"完整更新缺檔：{parts[1]}")
        images.append((off, found))
    if not images:
        raise FlashError("flash_args 冇任何可燒映像")
    return opts, images


def build_full_cmd(port: str, folder: Path | str, *, baud: int = 460800,
                   chip: str = "", before: str = "usb_reset") -> list[str]:
    """完整更新：用 esptool 一次過寫 bootloader＋分割表＋ota_data＋app。"""
    opts, images = parse_flash_args(folder)
    cmd = [sys.executable, "-m", "esptool", "--port", port, "--baud", str(baud)]
    if chip:
        cmd += ["--chip", chip]
    cmd += ["--before", before, "--after", _after_for(before), "--no-stub",
            "write_flash", *opts]
    for off, path in images:
        cmd += [hex(off), str(path)]
    return cmd


def run_flash(cmd: list[str], *, timeout: float = 240.0,
              on_line: Callable[[str], None] | None = None,
              on_progress: Callable[[int], None] | None = None) -> int:
    """行 esptool，逐行 callback；回傳 exit code。"""
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, bufsize=1)
    assert proc.stdout is not None
    try:
        for line in proc.stdout:
            line = line.rstrip("\r\n")
            if not line:
                continue
            if on_line:
                on_line(line)
            m = PCT_RE.search(line)
            if m and on_progress:
                on_progress(int(m.group(1)))
        return proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        raise FlashError(f"esptool timeout（>{timeout:.0f}s）")
    finally:
        try:
            proc.stdout.close()
        except Exception:
            pass
