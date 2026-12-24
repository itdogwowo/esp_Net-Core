"""環境健檢：在 build 之前把「會讓你卡半小時」的東西先抓出來。"""
from __future__ import annotations

import shutil
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

from . import env

OK, WARN, FAIL = "ok", "warn", "fail"
SYM = {OK: "✔", WARN: "△", FAIL: "✘"}


@dataclass
class Check:
    name: str
    status: str
    detail: str
    hint: str = ""


def _board_check() -> Check:
    rc, out = env.run_capture([sys.executable, env.TOOLS / "board.py", "check"],
                              cwd=env.ROOT, timeout=120)
    if rc == 0:
        tail = out.strip().splitlines()[-1] if out.strip() else ""
        return Check("板子設定", OK, tail or "全部通過")
    first = [ln for ln in out.splitlines() if "ERROR" in ln]
    return Check("板子設定", FAIL, f"{len(first)} 個錯誤",
                 "跑 python3 tools/board.py check 看細節")


def _sdkconfig_freshness(cfg: dict) -> Check:
    root = env.build_root(cfg)
    try:
        shown = root.relative_to(env.ROOT)
    except ValueError:
        shown = root
    sdkconfigs = sorted(root.glob("*/sdkconfig")) if root.exists() else []
    if not sdkconfigs:
        return Check("sdkconfig", OK, f"還沒有（第一次 build 會在 {shown}/ 產生）")
    # 只有 hardware 層有 build 設定；project 層唔參與 build。
    # 每塊板的 build dir 只同**自己的** defaults 比（<chip>_<board>）：
    # 用全 repo 最新的一份去比，會令「改 A 板 → B 板也被判舊」的假警告。
    common = env.FIRMWARE / "sdkconfig.defaults"
    hw_root = env.ROOT / "ports" / "hardware"
    hw_dirs = [d for d in hw_root.glob("*/*") if d.is_dir()]
    stale: list[Path] = []
    for sdk in sdkconfigs:
        slug = sdk.parent.name
        mine = [d for d in hw_dirs if f"{d.parent.name}_{d.name}" == slug]
        cands = [common] + [d / "sdkconfig.defaults" for d in mine]
        cands = [p for p in cands if p.exists()]
        if not cands:
            continue
        if sdk.stat().st_mtime < max(p.stat().st_mtime for p in cands):
            stale.append(sdk)
    if stale:
        return Check("sdkconfig", WARN,
                     f"{len(stale)} 個 build 的 sdkconfig 比**自己的** defaults 舊",
                     "改了不會生效：make.py build <board> --fresh（或 make.py clean）")
    return Check("sdkconfig", OK, f"與 defaults 同步（{len(sdkconfigs)} 個 build）")


def _legacy_build_residue() -> Check:
    residue = env.legacy_build_residue()
    if not residue:
        return Check("舊建置殘留", OK, "沒有")
    shown = "、".join(str(p.relative_to(env.ROOT)) for p in residue[:4])
    more = f" 等 {len(residue)} 項" if len(residue) > 4 else ""
    return Check("舊建置殘留", WARN, shown + more,
                 "舊版 sdkconfig／build 可能帶住另一個 target；make.py clean 會清")


def _pixel_ring_budget(cfg: dict) -> Check:
    """環（i80.prd）放 internal 會唔會食爆內部 RAM → pixel 任務起唔到（0 幀）。

    環 = slots × align64(64 + px×4)。px 係 **一條 lane** 的像素數，總數要乘 lane 數
    （driver.json 每條線一個 px，Kconfig 的 LEDS 係每條線的預設值）。

    量到的事實（B06，internal 預算 ~78 KB、7 條任務 stack 27.5 KB，見 status §7.544）：
        px=1     環 384 B      → 7/7 loop、50 fps
        16×150   環 28,992 B   → 7/7 loop、50 fps（剩 7.4 KB，好緊）
        16×250   環 48,064 B   → 6/7 loop、**0 幀**
        16×600   環 115,392 B  → plan ok:false，render 從未啟動
    所以超過 ~32 KB 就一定要 CONFIG_NETCORE_PIXEL_RING_PSRAM=y。
    """
    root = env.build_root(cfg)
    sdkconfigs = sorted(root.glob("*/sdkconfig")) if root.exists() else []
    bad: list[str] = []
    tight: list[str] = []
    checked = 0
    for sdk in sdkconfigs:
        v: dict[str, str] = {}
        for line in sdk.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith("CONFIG_") and "=" in line:
                k, _, val = line.partition("=")
                v[k] = val
        if v.get("CONFIG_NETCORE_PIXEL") != "y":
            continue
        # 只驗 esp32s3：上面那組數字係 S3 量出來的。P4 的內部 SRAM 大得多
        # （P4_check 同樣 115 KB 環放 internal 都夠），用同一個門檻會假報。
        if v.get("CONFIG_IDF_TARGET", "esp32s3").strip('"') != "esp32s3":
            continue
        lanes = int(v.get("CONFIG_NETCORE_PIXEL_I80_LANES", "1"))
        width = int(v.get("CONFIG_NETCORE_PIXEL_I80_BUS_WIDTH", "1"))
        led = int(v.get("CONFIG_NETCORE_PIXEL_LEDS", "1"))
        slots = int(v.get("CONFIG_NETCORE_PIXEL_RING_SLOTS", "3"))
        px = led * (lanes if width >= 8 else 1)      # 一條 data 線 = 一個 lane
        slot = ((64 + px * 4 + 63) // 64) * 64
        ring = slots * slot
        checked += 1
        if v.get("CONFIG_NETCORE_PIXEL_RING_PSRAM") == "y":
            continue                                  # 已放 PSRAM，冇問題
        if ring > 32768:
            bad.append(f"{sdk.parent.name}（{px} px → 環 {ring:,} B，internal 放唔落）")
        elif ring > 24576:
            tight.append(f"{sdk.parent.name}（{px} px → 環 {ring:,} B，剩餘空間好緊）")
    if bad:
        return Check("pixel 環", FAIL, "；".join(bad),
                     "加 CONFIG_NETCORE_PIXEL_RING_PSRAM=y 再 --fresh；"
                     "內情見 docs/00_pm/status.md §7.544")
    if tight:
        return Check("pixel 環", WARN, "；".join(tight),
                     "再大少少就會 0 幀（任務起唔到）：CONFIG_NETCORE_PIXEL_RING_PSRAM=y")
    if not checked:
        return Check("pixel 環", OK, "沒有 pixel build")
    return Check("pixel 環", OK, f"{checked} 個 build 都夠位（或已放 PSRAM）")


def run_checks(cfg: dict, board_query: str | None = None, quick: bool = False) -> list[Check]:
    checks: list[Check] = []

    # 1) Python
    v = sys.version_info
    checks.append(Check("Python", OK if v >= (3, 9) else FAIL,
                        f"{v.major}.{v.minor}.{v.micro}",
                        "" if v >= (3, 9) else "需要 3.9+"))

    # 2) 選一塊板子當代表（決定要檢查哪個 IDF）
    try:
        pt = env.resolve_board(board_query, require=False)
        chip = pt.chip
        board_label = f"{pt.name} ({chip})"
    except SystemExit as e:
        checks.append(Check("板子", FAIL, str(e), "python3 tools/board.py new …"))
        pt = None
        chip, board_label = "esp32s3", "?"

    idf = env.idf_path_for(chip, cfg)

    # 3) IDF 目錄
    if (idf / env.IDF_MARKER).exists():
        checks.append(Check("ESP-IDF", OK, f"{idf} ({env.idf_version(idf) or '版本未知'})"))
    else:
        checks.append(Check("ESP-IDF", FAIL, f"找不到 {idf}",
                            "設定 IDF_PATH，或 make_config.json 的 idf.path / idf.per_chip"))

    # 4/5) idf.py 與 esptool。Windows 用 IDF 自己的 python 直接跑（唔經 bash）；
    #      POSIX 行 export.sh。兩邊都由 env.idf_capture／idf_python_capture 揀路。
    if not quick and (idf / env.IDF_MARKER).exists():
        rc, out = env.idf_capture(idf, ["--version"], timeout=120)
        checks.append(Check("idf.py", OK if rc == 0 else FAIL,
                            out.splitlines()[-1] if out else "無輸出",
                            "" if rc == 0 else "idf.py 跑唔到；看 docs/02_guides/build_and_flash.md"))
        rc, out = env.idf_python_capture(idf, ["-m", "esptool", "version"], timeout=120)
        ver = next((ln for ln in out.splitlines() if ln.strip().startswith("esptool")), out[:60])
        checks.append(Check("esptool", OK if rc == 0 else FAIL, ver or "無輸出",
                            "" if rc == 0 else "IDF 的 python env 裡沒有 esptool"))
    else:
        checks.append(Check("idf.py / esptool", WARN, "已跳過（--quick）"))

    # 6) 主機端工具需要的 pyserial
    rc, out = env.run_capture([sys.executable, "-c", "import serial; print(serial.__version__)"],
                              timeout=30)
    checks.append(Check("pyserial", OK if rc == 0 else WARN, out or "未安裝",
                        "" if rc == 0 else "tools/*.py 需要：pip3 install pyserial"))

    # 7) 序列埠（資訊性）
    ports = env.serial_ports()
    checks.append(Check("序列埠", OK if ports else WARN,
                        ", ".join(ports) if ports else "沒有偵測到 USB 序列埠",
                        "" if ports else "只有 flash / monitor 需要；build 不需要"))

    # 8) 板子設定
    if pt is not None:
        checks.append(_board_check())

    # 9) sdkconfig 新鮮度
    checks.append(_sdkconfig_freshness(cfg))
    checks.append(_legacy_build_residue())

    # 9b) 環（i80.prd）放唔放得落 internal：唔夠就會「0 幀 + 7/7 少幾條」
    checks.append(_pixel_ring_budget(cfg))

    # 10) 磁碟
    du = shutil.disk_usage(env.ROOT)
    free_gb = du.free / (1024 ** 3)
    checks.append(Check("磁碟", OK if free_gb >= 2 else WARN,
                        f"{free_gb:.1f} GB 可用（build 約 0.3 GB）",
                        "" if free_gb >= 2 else "清掉 firmware/build 再試"))

    # 11) git
    dirty = env.git_dirty()
    checks.append(Check("git", WARN if dirty else OK,
                        f"{env.git_rev()}{'（有未提交變更）' if dirty else ''}",
                        "" if not dirty else "產物會標記 git_dirty；出貨前記得 commit"))

    # 12) 產物目錄
    out_dir = env.artifacts_dir(cfg)
    checks.append(Check("產物目錄", OK, str(out_dir.relative_to(env.ROOT))
                        if out_dir.is_relative_to(env.ROOT) else str(out_dir)))

    return checks


def report(checks: list[Check], title: str = "環境健檢") -> int:
    print(f"🩺 {title}")
    print("─" * 72)
    for c in checks:
        print(f"{SYM[c.status]} {c.name:<12} {c.detail}")
        if c.hint and c.status != OK:
            print(f"  {'':<12} → {c.hint}")
    fails = sum(1 for c in checks if c.status == FAIL)
    warns = sum(1 for c in checks if c.status == WARN)
    print("─" * 72)
    if fails:
        print(f"{fails} 個問題必須先修（{warns} 個警告）")
    elif warns:
        print(f"可以建置（{warns} 個警告）")
    else:
        print("全部正常")
    return 1 if fails else 0
