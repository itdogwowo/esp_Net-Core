"""NCMANIF：檔案索引（manifest）binary 格式.

同 firmware `components/action/file_action/nc_manifest.c` 一對一：

    Header 16 B : "NCMANIF\\0" | ver u16 | reserved u16 | reserved u32
    Record      : type u8 | path_len u16 | path | payload | crc32 u32
                  SET  = 1, payload = size u32 | sha256[32] | flags u8
                  DEL  = 2, payload = 無
                  FLAG = 3, payload = flags u8

逐筆 CRC（覆蓋 type..payload）。reader 由頭讀到尾套用；最後一筆寫壞
（斷電 append）就停在那裡，之前的 entry 仍然有效。
"""

from __future__ import annotations

import zlib

MAGIC = b"NCMANIF\0"
HDR = 16
VER = 1

REC_SET = 1
REC_DEL = 2
REC_FLAG = 3

FLAG_PENDING = 0x01


class ManifestError(ValueError):
    """檔頭／版本唔對，或者完全冇一條合法 record。"""


def _u16(b: bytes, off: int) -> int:
    return b[off] | (b[off + 1] << 8)


def _u32(b: bytes, off: int) -> int:
    return b[off] | (b[off + 1] << 8) | (b[off + 2] << 16) | (b[off + 3] << 24)


def records(blob: bytes):
    """逐條 yield dict（畀檢視器用）；壞 record 就停。"""
    if len(blob) < HDR or blob[:8] != MAGIC:
        raise ManifestError("唔係 NCMANIF（magic／長度唔對）")
    ver = _u16(blob, 8)
    if ver != VER:
        raise ManifestError(f"NCMANIF 版本 {ver}（只識 {VER}）")
    off = HDR
    while off + 3 <= len(blob):
        typ = blob[off]
        plen = _u16(blob, off + 1)
        body = 3 + plen
        if typ == REC_SET:
            body += 4 + 32 + 1
        elif typ == REC_DEL:
            pass
        elif typ == REC_FLAG:
            body += 1
        else:
            return
        total = body + 4
        if plen == 0 or off + total > len(blob):
            return
        raw = blob[off:off + body]
        if (_u32(blob, off + body) & 0xFFFFFFFF) != (zlib.crc32(raw) & 0xFFFFFFFF):
            return
        path = raw[3:3 + plen].decode("utf-8", "replace")
        rec = {"type": typ, "path": path, "offset": off, "bytes": total}
        if typ == REC_SET:
            p = 3 + plen
            rec.update(size=_u32(raw, p), sha=raw[p + 4:p + 36].hex(), flags=raw[p + 36])
        elif typ == REC_FLAG:
            rec.update(flags=raw[3 + plen])
        yield rec
        off += total


def parse(blob: bytes) -> dict[str, dict]:
    """回 `{path: {"s": size, "h": sha256hex, "p": pending}}`（同舊 JSON 一樣）。"""
    out: dict[str, dict] = {}
    for rec in records(blob):
        path = rec["path"]
        if rec["type"] == REC_SET:
            out[path] = {
                "s": rec["size"],
                "h": rec["sha"],
                "p": 1 if rec["flags"] & FLAG_PENDING else 0,
            }
        elif rec["type"] == REC_DEL:
            out.pop(path, None)
        else:  # FLAG
            cur = out.get(path)
            if cur is not None:
                cur["p"] = 1 if rec["flags"] & FLAG_PENDING else 0
    return out
