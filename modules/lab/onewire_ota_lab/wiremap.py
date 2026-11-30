#!/usr/bin/env python3
"""wiremap.py — 兩塊板（都要 tests 映像）遠端映射「實際邊支腳接埋一齊」。

為什麼要這支：單線半雙工的硬件用肉眼睇唔出邊條線插咗邊支腳、有冇接觸不良。
兩塊板都插住 USB 時，可以用 test_action 的 GPIO 指令做一個「遙控尋線器」：

  1. Slave 全部候選腳改成 input＋pull-up（浮空讀 1）。
  2. Master 逐支候選腳輸出 low → 讀 slave 全部腳；再輸出 high → 再讀。
  3. Slave 邊支腳跟住 0↔1 變 = 同 master 嗰支腳同一條 net。
  4. 反方向再做一次（slave 驅動、master 讀）互相確認。
  5. 兩塊板 reboot 還原 UART（GPIO_CFG 會改 IO MUX）。

用法：
    python3 modules/lab/onewire_ota_lab/wiremap.py \
        --master-port COM15 --slave-port COM17
    # 預設 addr：master 0x0001、slave 0x0012；--skip-reboot 可以睇住個狀態

⚠ 前提：兩塊板都要 flash 咗 `--tests` 映像（有 0xF025–0xF027）。
⚠ 驅動未知名腳 = 有機會同對面板的輸出打架（例如插咗落 GND／3V3）；每支只
   拉 low／high 幾十 ms，屬可接受測試，但唔好長時間做。
"""
from __future__ import annotations

import argparse
import json
import struct
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
TOOLS = ROOT / "tools"
sys.path.insert(0, str(TOOLS))
from nc4_demux import ADDR_BROADCAST, Reader, open_serial, pack  # noqa: E402

CMD_GPIO_CFG = 0xF025
CMD_GPIO_GET = 0xF027
CMD_TEST_RSP = 0xF004
CMD_REBOOT = 0x100F

# 兩塊板都係 ESP32-S3 SuperMini：呢啲腳係安全、而且會 break out 嘅。
# 避開 26–37（in-package flash/PSRAM）、19/20（USB）、43/44（呢塊板 console 走
# USJ，43/44 其實係自由腳，但板頭 label TX/RX 好容易插錯，所以照掃）、
# 0/3/45/46（strapping）、48（板載 LED）。
# 33–37 喺 espboards 的 SuperMini 表係 break out 的 GPIO（IO33–IO37）。呢塊係
# ESP32-S3FH4R2（in-package quad flash+PSRAM 用 26–32），33–37 唔係內部 flash 腳；
# repo 的 nc_hw_reserved 保守地列 26–37，但為咗搵用家實際插咗邊支腳，最後才掃
# 33–37（如果撞到內部功能，板只會 reboot，唔會壞）。
PINS = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 21,
        38, 39, 40, 41, 42, 43, 44, 47, 33, 34, 35, 36, 37]


def say(msg: str) -> None:
    print(msg, flush=True)


class Board:
    def __init__(self, port: str, addr: int):
        self.port = port
        self.addr = addr
        self.s = open_serial(port, 115200, timeout=0.05)
        time.sleep(0.35)
        self.rd = Reader(self.s)

    def close(self) -> None:
        try:
            self.s.close()
        except Exception:                                    # noqa: BLE001
            pass

    def q(self, cmd: int, payload: bytes, timeout: float = 1.0):
        self.s.write(pack(cmd, payload, self.addr))
        f = self.rd.wait_for({CMD_TEST_RSP}, timeout)
        if f is None:
            return None
        p = f[1]
        if len(p) < 2:
            return None
        n = struct.unpack_from("<H", p)[0]
        try:
            return json.loads(p[2:2 + n].decode("utf-8", "replace"))
        except json.JSONDecodeError:
            return None

    def cfg(self, pin: int, mode: int, pull: int, level: int = 0):
        return self.q(CMD_GPIO_CFG, bytes([pin, mode, pull, level]))

    def get(self, pins: list[int]):
        out: list[int] = []
        for i in range(0, len(pins), 8):
            chunk = pins[i:i + 8]
            r = self.q(CMD_GPIO_GET, bytes([len(chunk)] + chunk))
            if not isinstance(r, dict) or not isinstance(r.get("levels"), list):
                return None
            out.extend(r["levels"])
        return out

    def all_input_pullup(self, pins: list[int]) -> None:
        for p in pins:
            self.cfg(p, 1, 1)

    def reboot(self) -> None:
        self.s.write(pack(CMD_REBOOT, struct.pack("<I", 0), ADDR_BROADCAST))
        try:
            self.s.flush()
        except Exception:                                    # noqa: BLE001
            pass


def find_links(driver: Board, reader: Board, pins: list[int]) -> dict[int, int]:
    """driver 逐支腳拉 low／high，reader 全部腳讀；回 {讀到跟住變的腳: driver腳}。"""
    found: dict[int, int] = {}
    for m in pins:
        r = driver.cfg(m, 0, 0, 0)                  # output low
        if not isinstance(r, dict) or r.get("err") not in (None, "ESP_OK"):
            continue
        low = reader.get(pins)
        driver.cfg(m, 0, 0, 1)                      # output high
        high = reader.get(pins)
        driver.cfg(m, 1, 1)                         # 放返 input（pull-up）
        if low is None or high is None:
            continue
        for i, pin in enumerate(pins):
            if pin in found:
                continue
            if low[i] == 0 and high[i] == 1:
                found[pin] = m
                say(f"  對應：{driver.port} GPIO{m}  ←→  {reader.port} GPIO{pin}")
    return found


def main() -> int:
    ap = argparse.ArgumentParser(description="遠端映射兩塊板之間實際接線（要 tests 映像）")
    ap.add_argument("--master-port", required=True)
    ap.add_argument("--slave-port", required=True)
    ap.add_argument("--master-addr", default="0001")
    ap.add_argument("--slave-addr", default="0012")
    ap.add_argument("--skip-reboot", action="store_true")
    args = ap.parse_args()

    maddr = int(args.master_addr, 16)
    saddr = int(args.slave_addr, 16)
    master = Board(args.master_port, maddr)
    slave = Board(args.slave_port, saddr)
    try:
        say(f"== 接線映射：Master {args.master_port}@0x{maddr:04X} ↔ "
            f"Slave {args.slave_port}@0x{saddr:04X} ==")
        # 兩邊所有候選腳先變 input＋pull-up（唔好干擾）
        master.all_input_pullup(PINS)
        slave.all_input_pullup(PINS)
        say("① Master 驅動 → Slave 讀")
        fwd = find_links(master, slave, PINS)
        say("② Slave 驅動 → Master 讀")
        rev = find_links(slave, master, PINS)
        # 合併報告
        say("\n== 結果 ==")
        links = {}
        for sp, mp in fwd.items():
            links.setdefault((mp, sp), []).append("M→S")
        for mp2, sp2 in rev.items():
            links.setdefault((mp2, sp2), []).append("S→M")   # rev: driver=slave, reader=master
        if not links:
            say("  冇任何一對腳跟住變 → 兩塊板之間 **冇一條線真係接住**（或者兩塊板唔係"
                "同一組線／線斷／插錯板）。")
        else:
            for (mp, sp), dirs in sorted(links.items()):
                say(f"  Master GPIO{mp} ←→ Slave GPIO{sp}   ({'/'.join(sorted(set(dirs)))})")
        # 順便睇 slave 有冇腳被拉低／浮空
        say("\n提示：如果 M→S 全部唔通，先確認兩塊板真係用同一條線、共地，"
            "同埋冇插落 5V／3V3／GND。")
    finally:
        if not args.skip_reboot:
            say("\n還原：兩塊板 reboot（UART 腳重新 route）…")
            try:
                master.reboot()
                time.sleep(0.5)
                slave.reboot()
            except Exception as e:                           # noqa: BLE001
                say(f"  reboot 送出失敗：{e}")
        master.close()
        slave.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
