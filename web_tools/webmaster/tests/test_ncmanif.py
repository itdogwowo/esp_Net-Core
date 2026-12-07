"""NCMANIF（檔案索引）parser ── 同 firmware nc_manifest.c 一對一。"""

import struct
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ncbin          # noqa: E402
import ncmanif        # noqa: E402
import pytest         # noqa: E402

# 同 tools/hosttest/ncManif_test 同一組 golden（Python zlib 算出）
GOLD_SET = bytes.fromhex(
    "0102002f6134120000" + "aa" * 32 + "01" + "859fc7b7")
GOLD_DEL = bytes.fromhex("0202002f615505423e")
GOLD_FLAG = bytes.fromhex("0302002f610056db6102")


def _hdr(ver: int = 1) -> bytes:
    return b"NCMANIF\x00" + struct.pack("<HHI", ver, 0, 0)


def _rec_set(path: str, size: int, sha: bytes, flags: int = 0) -> bytes:
    p = path.encode()
    body = bytes([1]) + struct.pack("<H", len(p)) + p + struct.pack("<I", size) + sha + bytes([flags])
    return body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)


def _rec_del(path: str) -> bytes:
    p = path.encode()
    body = bytes([2]) + struct.pack("<H", len(p)) + p
    return body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)


def _rec_flag(path: str, flags: int) -> bytes:
    p = path.encode()
    body = bytes([3]) + struct.pack("<H", len(p)) + p + bytes([flags])
    return body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)


def test_golden_records_match_c_test():
    """C 的 nc_manifest.c 產生同一串 bytes；呢度釘死兩邊一致。"""
    assert _rec_set("/a", 0x1234, b"\xaa" * 32, 1) == GOLD_SET
    assert _rec_del("/a") == GOLD_DEL
    assert _rec_flag("/a", 0) == GOLD_FLAG


def test_parse_set_del_flag():
    sha = b"\x11" * 32
    blob = (_hdr()
            + _rec_set("/config/a.json", 10, sha, 0)
            + _rec_set("/config/b.json", 20, sha, ncmanif.FLAG_PENDING)
            + _rec_del("/config/a.json")
            + _rec_set("/cache/c.ncst", 30, sha, 0))
    m = ncmanif.parse(blob)
    assert set(m) == {"/config/b.json", "/cache/c.ncst"}
    assert m["/config/b.json"] == {"s": 20, "h": sha.hex(), "p": 1}
    assert m["/cache/c.ncst"] == {"s": 30, "h": sha.hex(), "p": 0}

    # FLAG 只改 pending，唔影響 size／sha
    blob2 = _hdr() + _rec_set("/x", 5, sha, ncmanif.FLAG_PENDING) + _rec_flag("/x", 0)
    assert ncmanif.parse(blob2)["/x"]["p"] == 0


def test_crc_break_stops_but_keeps_earlier():
    sha = b"\x22" * 32
    good = _hdr() + _rec_set("/ok", 1, sha, 0)
    bad = bytearray(_rec_set("/bad", 2, sha, 0))
    bad[-1] ^= 0xFF
    m = ncmanif.parse(good + bytes(bad) + _rec_set("/lost", 3, sha, 0))
    assert set(m) == {"/ok"}                       # 壞 record 之後全部當冇


def test_truncated_tail_is_ignored():
    sha = b"\x33" * 32
    rec = _rec_set("/tail", 9, sha, 0)
    blob = _hdr() + _rec_set("/head", 1, sha, 0) + rec[: len(rec) - 3]
    assert set(ncmanif.parse(blob)) == {"/head"}


def test_bad_magic_and_version():
    with pytest.raises(ncmanif.ManifestError):
        ncmanif.parse(b"NCMANIF\x00" + struct.pack("<HHI", 2, 0, 0))
    with pytest.raises(ncmanif.ManifestError):
        ncmanif.parse(b"NOTMANIF" + bytes(8))
    with pytest.raises(ncmanif.ManifestError):
        ncmanif.parse(_hdr()[:10])


def test_ncbin_viewer_kind():
    sha = b"\x44" * 32
    blob = (_hdr() + _rec_set("/config/system.json", 967, sha, 0)
            + _rec_del("/gone.json") + _rec_flag("/config/system.json", 1))
    r = ncbin.parse(blob, "/cache/manifest.ncst")
    assert r["kind"] == "ncmanifest"
    assert r["magic"] == "NCMANIF"
    assert r["valid"] is True
    assert [x["type_name"] for x in r["records"]] == ["set", "del", "flag"]
    assert r["records"][0]["size"] == 967
    assert r["records"][2]["pending"] == 1
