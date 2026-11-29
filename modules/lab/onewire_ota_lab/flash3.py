#!/usr/bin/env python3
"""flash3.py — 三塊 SuperMini 的「一次過準備」：掃 port → 派角色 → 上配置 → OTA → 驗證。

用家流程（2026-11-30）：
    1. 三塊板插 USB（同一 hub 亦可）＋一線匯流排接好（共地）
    2. python3 modules/lab/onewire_ota_lab/flash3.py            # 只掃描、印計劃（乾跑）
    3. python3 modules/lab/onewire_ota_lab/flash3.py --go       # 真的做

派角色規則（可用 --master／--slave-a／--slave-b 明确指定 port 覆寫）：
    · 已經係 cID=0x0001 的板 → Master（用家講現在接着嗰塊係 Master）
    · 其餘兩塊按 port 名排序 → slave-a(0x0011)、slave-b(0x0012)

每塊板的次序：**先上角色配置、再 OTA**。
    先配置的原因：配置寫入 FAT，OTA 的 APPLY reboot 之後即刻生效；咁就唔需要在
    OTA 之後再搵返（可能已改名的）port。配置對舊 firmware 無害（未知 key 會被 ignore）。

⚠ 未回答 NC4 的板（空白／Arduino／舊 firmware 冇 NC4）：要 download mode
   （拔 USB → 按住 BOOT → 插 USB 2–3 s → 放開），再 `make.py flash … --full`。
"""
from __future__ import annotations

import argparse
import glob
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
TOOLS = ROOT / "tools"
LAB = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(LAB))

from owlab import ROLES, status  # noqa: E402

ROLE_CID = {"master": 0x0001, "slave-a": 0x0011, "slave-b": 0x0012}


def ports() -> list[str]:
    return sorted(glob.glob("/dev/cu.usbmodem*"))


def probe(port: str, timeout: float = 1.5):
    """回 {'cid','fw','app','up_s'} 或 None（未回答 NC4）。"""
    st = status(port, "sys", 0xFFFF, timeout=timeout, verbose=False)
    if st is None:
        return None
    s = st.get("sys", st)
    try:
        cid = int(s.get("cid", 0))
    except (TypeError, ValueError):
        cid = 0
    return {"cid": cid, "fw": s.get("fw", "?"), "app": s.get("app", "?"),
            "up_s": s.get("up_s", "?")}


def find_port_by_cid(cid: int):
    for p in ports():
        d = probe(p, 1.0)
        if d is not None and d["cid"] == cid:
            return p, d
    return None, None


def image_version(path: Path) -> str:
    try:
        sys.path.insert(0, str(TOOLS))
        import ota  # tools/ota.py（有 __main__ guard，import 安全）
        return ota.image_app_version(path.read_bytes())
    except Exception:                                       # noqa: BLE001
        return ""


def run(cmd: list[str]) -> int:
    r = subprocess.run(cmd, text=True, capture_output=True)
    out = (r.stdout or "").strip()
    err = (r.stderr or "").strip()
    for line in (out or err).splitlines()[-6:]:
        print("    " + line)
    return r.returncode


def main() -> int:
    ap = argparse.ArgumentParser(description="三塊 SuperMini 一次過準備（lab）")
    ap.add_argument("--image", default=str(ROOT / "artifacts" / "ESP32-S3-SuperMini.bin"),
                    help="要 OTA 的 image（預設 bridge 映像）")
    ap.add_argument("--master", help="明確指定 Master 的 port")
    ap.add_argument("--slave-a", help="明確指定 slave-a 的 port")
    ap.add_argument("--slave-b", help="明確指定 slave-b 的 port")
    ap.add_argument("--go", action="store_true", help="真的上配置＋OTA（預設只乾跑）")
    ap.add_argument("--skip-ota", action="store_true", help="只上配置，不 OTA")
    ap.add_argument("--force-ota", action="store_true", help="fw 已經一樣都照推")
    args = ap.parse_args()

    img = Path(args.image)
    if not img.is_file():
        print(f"image 唔存在：{img}")
        return 2
    ver = image_version(img)
    print(f"image：{img}（{img.stat().st_size} B，version={ver or '?'}）")

    found = []
    for p in ports():
        d = probe(p)
        found.append((p, d))
        if d is None:
            print(f"  {p}: **冇 NC4 回應**（空白板／未起 app → 要 BOOT+download mode）")
        else:
            print(f"  {p}: cid=0x{d['cid']:04X} fw={d['fw']} app={d['app']} up={d['up_s']}s")
    if not found:
        print("冇任何 /dev/cu.usbmodem* —— 請先插 USB")
        return 2

    # ── 派角色 ──
    plan: dict[str, str] = {}
    if args.master:
        plan[args.master] = "master"
    if args.slave_a:
        plan[args.slave_a] = "slave-a"
    if args.slave_b:
        plan[args.slave_b] = "slave-b"

    def by_cid(cid):
        for p, d in found:
            if d is not None and d["cid"] == cid:
                return p
        return None

    if "master" not in plan.values():
        p = by_cid(0x0001)
        if p is not None:
            plan[p] = "master"
    # 其餘有回應的板 → slave-a / slave-b
    rest = [p for p, d in found if d is not None and p not in plan]
    for role in ("slave-a", "slave-b"):
        if role in plan.values():
            continue
        if rest:
            plan[rest.pop(0)] = role

    print("\n計劃：")
    for p, role in sorted(plan.items(), key=lambda kv: kv[1]):
        d = dict(found).get(p)
        cur = f"cid=0x{d['cid']:04X}" if d else "冇回應"
        print(f"  {p} → {role}（目標 cid 0x{ROLE_CID[role]:04X}；目前 {cur}）")
    unassigned = [p for p, d in found if p not in plan]
    for p in unassigned:
        print(f"  {p} → 未派（只會保持現狀）")
    if not plan:
        print("冇板可派（全部冇回應）")
        return 2

    if not args.go:
        print("\n（乾跑）加 --go 才會上配置＋OTA。")
        return 0

    # ── 逐塊做：先配置、後 OTA ──
    rc = 0
    for role in ("master", "slave-a", "slave-b"):
        p = next((pp for pp, rr in plan.items() if rr == role), None)
        if p is None:
            continue
        print(f"\n== {role} @ {p} ==")
        print("  1) 上角色配置（不 reboot）")
        if run([sys.executable, str(LAB / "owlab.py"), "role", "--port", p,
                "--role", role, "--no-reboot"]) != 0:
            print(f"  ⚠ {role} 配置上傳失敗")
            rc = 1
            continue
        if args.skip_ota:
            print("  2) --skip-ota：唔 OTA（下次 reboot 才生效）")
            continue
        cur = dict(found).get(p)
        if not args.force_ota and cur is not None and ver and cur["fw"] == ver:
            print(f"  2) fw 已經係 {ver} → 跳過 OTA（--force-ota 可強制）")
            # 配置啱啱上咗 FAT，但未 reboot 就未生效；呢個分支一定要 reboot，
            # 否則之後「按 cID 驗證」會失敗（用廣播：新 cID 未生效前舊 cID 會過濾單播）。
            run([sys.executable, str(TOOLS / "nc4.py"), "--port", p, "reboot"])
            time.sleep(4)
            continue
        print("  2) OTA")
        if run([sys.executable, str(TOOLS / "ota.py"), "--port", p, str(img)]) != 0:
            print(f"  ⚠ {role} OTA 失敗")
            rc = 1
            continue
        time.sleep(3)

    # ── 驗證：按 cID 掃返三塊 ──
    print("\n驗證（等 reboot 之後按 cID 掃）：")
    want = {role: cid for role, cid in ROLE_CID.items()
            if role in plan.values()}
    t_end = time.time() + 25
    got: dict[int, str] = {}
    while time.time() < t_end and len(got) < len(want):
        for cid in want.values():
            if cid in got:
                continue
            p, d = find_port_by_cid(cid)
            if p is not None:
                got[cid] = p
        time.sleep(1.0)
    for role, cid in sorted(want.items(), key=lambda kv: kv[1]):
        p = got.get(cid)
        if p is not None:
            d = probe(p, 2.0)
            print(f"  {role:8s} cid=0x{cid:04X} @ {p}  fw={d['fw'] if d else '?'}")
        else:
            print(f"  {role:8s} cid=0x{cid:04X}  ✗ 25 s 內冇回覆")
            rc = 1
    return rc


if __name__ == "__main__":
    raise SystemExit(main())
