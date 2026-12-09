#!/usr/bin/env python3
"""檢查 nc_cache representation cache 檔（32 B header＋payload）。

用法：
  python3 tools/cache_admin.py /path/ui_registry.ncr [...]
先由板下載：
  python3 tools/nc4_file.py --port ... get /cache/ui_registry.ncr /tmp/ui.ncr
"""
import struct
import sys
import zlib
from pathlib import Path

MAGIC = b"NCRED\x00\x00\x00"


def inspect(p: Path) -> int:
    b = p.read_bytes()
    if len(b) < 32:
        print(f"{p}: 太短（{len(b)} B）")
        return 1
    magic, ver, codec, _rsv, ssize, smtime, plen, pcrc, hcrc = struct.unpack_from(
        "<8sHBBIIIII", b, 0)
    ok_magic = magic == MAGIC
    ok_hdr = (zlib.crc32(b[:28]) & 0xFFFFFFFF) == hcrc
    payload = b[32:32 + plen]
    ok_pay = len(payload) == plen and (zlib.crc32(payload) & 0xFFFFFFFF) == pcrc
    print(f"{p}: magic={'OK' if ok_magic else 'BAD'} ver={ver} codec={codec} "
          f"src={ssize:#010x}/{smtime} payload={plen} B "
          f"hdr={'OK' if ok_hdr else 'BAD'} payload={'OK' if ok_pay else 'BAD'}")
    return 0 if (ok_magic and ok_hdr and ok_pay) else 1


def main(argv: list[str]) -> int:
    if len(argv) < 2:
        print(__doc__)
        return 2
    rc = 0
    for a in argv[1:]:
        rc |= inspect(Path(a))
    return rc


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
