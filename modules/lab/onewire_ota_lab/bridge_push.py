#!/usr/bin/env python3
"""bridge_push.py — 經 Master 橋（UART／ESP-NOW）可靠地推檔案去 Slave。

背景：ESP-NOW 橋上轉寄會間歇失幀（實測 ~50% ACK 遺失），`nc4_file.py put` 一失
ACK 就放棄，所以需要**逐 chunk 重傳＋offset 核對**嘅版本：

  * CHUNK 送出去之後等 ACK；逾時就同一 chunk 再送（最多 N 次）。
  * 如果收到 err_offset_mismatch，error payload 有 `written` 欄位：
      - written == off + n  → 其實上一 chunk 已經寫入（只係 ACK 遺失）→ 前進
      - written == off       → 未寫入 → 再送
      - 其他               → 重開 session（BEGIN）
  * END 之後等 FILE_QUERY_RSP；收到就代表 SHA 驗證＋rename 成功。
  * err_busy／err_not_active → 送 REBOOT 俾 slave（清 session）再重試。

用法：
    python3 modules/lab/onewire_ota_lab/bridge_push.py \
        --port COM15 --addr 0x0011 \
        modules/lab/onewire_ota_lab/config/hardware-uart-i80-48-mosfet-19200.json \
        /config/hardware.json
"""
from __future__ import annotations

import argparse
import hashlib
import random
import struct
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools"))
from nc4_demux import Reader, open_serial, pack  # noqa: E402

FILE_BEGIN = 0x2001
FILE_CHUNK = 0x2002
FILE_END = 0x2003
FILE_ACK = 0x2004
FILE_QUERY_RSP = 0x2006
FILE_ERROR_RSP = 0x2010
CMD_REBOOT = 0x100F
ERR_NAMES = ["err_no_space", "err_write_fail", "err_offset_mismatch", "err_id_mismatch",
             "err_sha_mismatch", "err_not_active", "err_busy"]


def err_info(p: bytes):
    """解析 FILE_ERROR_RSP payload → (names, failed, written, path)。"""
    names = [n for i, n in enumerate(ERR_NAMES) if i < len(p) and p[i]]
    failed = struct.unpack_from("<I", p, 7)[0] if len(p) >= 11 else 0
    written = struct.unpack_from("<I", p, 11)[0] if len(p) >= 15 else 0
    return names, failed, written


class Bridge:
    def __init__(self, port: str, addr: int):
        self.addr = addr
        self.s = open_serial(port, 115200, timeout=0.05)
        time.sleep(0.5)
        self.s.reset_input_buffer()
        self.rd = Reader(self.s)

    def close(self):
        try:
            self.s.close()
        except Exception:                                    # noqa: BLE001
            pass

    def send(self, cmd: int, payload: bytes = b""):
        self.s.write(pack(cmd, payload, self.addr))
        self.s.flush()

    def wait(self, cmds: set[int], tmo: float):
        return self.rd.wait_for(cmds, tmo)

    def reboot(self, wait_s: float = 8.0):
        self.send(CMD_REBOOT, struct.pack("<I", 0))
        time.sleep(wait_s)

    def put(self, data: bytes, remote: str, chunk: int, retries: int) -> bool:
        sha = hashlib.sha256(data).digest()
        for attempt in range(1, retries + 1):
            fid = random.randint(1, 0xFFFF)
            begin = struct.pack("<HIH", fid, len(data), chunk) + sha + _str16(remote)
            self.send(FILE_BEGIN, begin)
            f = self.wait({FILE_ACK, FILE_ERROR_RSP}, 8.0)
            if f is None:
                print(f"  BEGIN 冇回覆（attempt {attempt}）", flush=True)
                self.reboot()
                continue
            if f[0] == FILE_ERROR_RSP:
                names, _, _ = err_info(f[1])
                print(f"  BEGIN 失敗：{names}（attempt {attempt}）", flush=True)
                if "err_busy" in names or "err_not_active" in names:
                    self.reboot()
                continue
            off = 0
            ok = True
            while off < len(data):
                n = min(chunk, len(data) - off)
                part = data[off:off + n]
                done = False
                for t in range(4):
                    self.send(FILE_CHUNK, struct.pack("<HI", fid, off) + part)
                    r = self.wait({FILE_ACK, FILE_ERROR_RSP}, 3.0)
                    if r is None:
                        continue                      # ACK 遺失：同一 chunk 再送
                    if r[0] == FILE_ACK:
                        ack_off = struct.unpack_from("<I", r[1], 2)[0] if len(r[1]) >= 6 else -1
                        if ack_off == off:
                            off += n
                            done = True
                            break
                        # ACK 到但 off 唔對：可能係上一個 chunk 的遲來 ACK
                        continue
                    names, _, written = err_info(r[1])
                    if "err_offset_mismatch" in names:
                        if written == off + n:
                            off += n                # 上次其實已寫入
                            done = True
                            break
                        if written == off:
                            continue                # 未寫入，再送
                    print(f"  CHUNK @{off} 失敗：{names} written={written}", flush=True)
                    ok = False
                    break
                if not done:
                    ok = False
                    break
            if not ok:
                print(f"  session 中途失敗，重開（attempt {attempt}/{retries}）", flush=True)
                continue
            self.send(FILE_END, struct.pack("<H", fid))
            r = self.wait({FILE_QUERY_RSP, FILE_ERROR_RSP}, 10.0)
            if r is not None and r[0] == FILE_QUERY_RSP:
                print(f"  OK {remote}（{len(data)} B，attempt {attempt}）", flush=True)
                return True
            if r is not None:
                names, _, _ = err_info(r[1])
                print(f"  END 失敗：{names}", flush=True)
            else:
                print("  END 冇回覆", flush=True)
        return False


def _str16(s: str) -> bytes:
    b = s.encode()
    return struct.pack("<H", len(b)) + b


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--addr", required=True, type=lambda v: int(v, 0))
    ap.add_argument("--chunk", type=int, default=224)
    ap.add_argument("--retries", type=int, default=6)
    ap.add_argument("local")
    ap.add_argument("remote")
    a = ap.parse_args()
    data = Path(a.local).read_bytes()
    br = Bridge(a.port, a.addr)
    try:
        ok = br.put(data, a.remote, a.chunk, a.retries)
    finally:
        br.close()
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
