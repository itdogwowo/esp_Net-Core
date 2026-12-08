import struct
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import ncbin                          # noqa: E402
import pytest                         # noqa: E402

# ── 真機 bytes（ESP32-S3-Control-Panel-F，/cache/state.ncst，89 B）──────────
# sys 4 筆（frame_ms=20 / num_pixels=0 / log_debug=0 / cID=60084）
# spi 7 筆（enable / baud=80MHz / phase / pol / sck=21 / mosi=14 / miso=-1）
REAL = bytes.fromhex(
    "4e43535441544500"      # magic "NCSTATE\0"
    "0100"                  # ver 1
    "0000"                  # flags 0
    "0b00"                  # count 11
    "b584aa2c"              # src_hash（值集 CRC）
    "3f000000"              # payload_len 63
    "b584aa2c"              # payload_crc
    "01020114"              # uint 0x00000002 len1 = 20
    "01030100"              # uint 0x00000003 len1 = 0
    "01040100"              # uint 0x00000004 len1 = 0
    "010103b4d503"          # uint 0x00000001 len3 = 60084
    "048180200101"          # bool 0x00080001 = true（key 佔 3 byte）
    "018280200480e89226"    # uint 0x00080002 len4 = 80000000
    "018380200100"          # uint 0x00080003 = 0
    "018480200100"          # uint 0x00080004 = 0
    "02858020012a"          # sint 0x00080005 = 21
    "02868020011c"          # sint 0x00080006 = 14
    "028780200101"          # sint 0x00080007 = -1
)


def _crc(b: bytes) -> int:
    return zlib.crc32(b) & 0xFFFFFFFF


def _varint(v: int) -> bytes:
    out = bytearray()
    while v > 0x7F:
        out.append((v & 0x7F) | 0x80)
        v >>= 7
    out.append(v)
    return bytes(out)


def build_ncstate(recs, magic=b"NCSTATE\0", src_hash=None, ver=2, flags=0, file_fp=0):
    """recs: [(type, key, value_bytes)]；src_hash 預設照 firmware 算式計。

    ver 2（30 B header，有 file_fp）係現在 firmware 寫的版本；
    ver 1（26 B）係舊檔，reader 要照讀得到。
    """
    payload = b""
    for rtype, key, val in recs:
        payload += bytes([rtype]) + _varint(key) + _varint(len(val)) + val
    if src_hash is None:
        src_hash = _crc(payload)
    if ver >= 2:
        hdr = struct.pack("<8sHHHIIII", magic, ver, flags, len(recs), file_fp,
                          src_hash, len(payload), _crc(payload))
    else:
        hdr = struct.pack("<8sHHHIII", magic, ver, flags, len(recs), src_hash,
                          len(payload), _crc(payload))
    return hdr + payload


# ── 真機檔 ────────────────────────────────────────────────────
def test_real_state_ncst():
    r = ncbin.parse(REAL, "/cache/state.ncst")
    assert r["magic"] == "NCSTATE"
    assert r["kind"] == "ncstate"
    assert r["rebuildable"] is True
    assert r["valid"] is True, r["errors"]
    assert r["errors"] == [] and r["warnings"] == []
    assert r["payload_crc_ok"] is True
    assert r["src_hash_ok"] is True          # 值集 CRC 重算 = header
    assert r["value_crc"] == "0x2caa84b5"
    assert r["header"]["ver"] == 1           # 真機舊檔（26 B header）
    assert r["header"]["hdr_len"] == 26
    assert "file_fp" not in r["header"]
    assert r["header"]["count"] == 11
    assert r["header"]["payload_len"] == 63
    assert r["file"]["size"] == 89
    assert len(r["file"]["sha256"]) == 64

    assert r["stats"] == {"n": 11,
                          "by_type": {"uint": 7, "bool": 1, "sint": 3},
                          "by_unit": {"sys": 4, "spi": 7}}
    by_name = {x["name"]: x for x in r["records"]}
    assert by_name["NC_KEY_SYS_FRAME_MS"]["value"] == 20
    assert by_name["NC_KEY_SYS_CID"]["value"] == 60084
    assert by_name["NC_KEY_SPI_BAUD"]["value"] == 80000000
    assert by_name["NC_KEY_SPI_MISO"]["value"] == -1
    assert by_name["NC_KEY_SPI_SCK"]["value"] == 21
    assert by_name["NC_KEY_SPI_ENABLE"]["value_text"] == "true"
    # schema 反查：名／unit／class／來源 JSON path
    assert by_name["NC_KEY_SYS_FRAME_MS"]["unit"] == "sys"
    assert by_name["NC_KEY_SYS_FRAME_MS"]["cls"] == "value"
    assert by_name["NC_KEY_SPI_BAUD"]["path"].startswith("hardware.json")
    # 內部用的 raw bytes 唔應該漏出 API
    assert all("_raw" not in x for x in r["records"])


def test_real_payload_matches_rebuilt_stream():
    """重砌的 record 串流一定要同 payload 逐 byte 一樣（否則值集 CRC 無意義）。"""
    body = REAL[26:]
    recs, errs, pos = ncbin._parse_tlv(body, 11)
    assert errs == [] and pos == len(body)
    for rec in recs:
        assert ncbin._record_value_bytes(rec) is not None
    assert ncbin._records_crc(recs) == _crc(body)


# ── 損壞／邊界 ────────────────────────────────────────────────
def test_bad_magic_is_unknown():
    r = ncbin.parse(b"hello world!" * 4, "/config/system.json")
    assert r["kind"] == "unknown"
    assert r["valid"] is False
    assert r["records"] == []
    assert any("magic" in e for e in r["errors"])


def test_truncated_header():
    r = ncbin.parse(REAL[:20], "/cache/x.ncst")
    assert r["valid"] is False
    assert any("header" in e for e in r["errors"])


def test_payload_crc_broken():
    bad = bytearray(REAL)
    bad[-1] ^= 0xFF
    r = ncbin.parse(bytes(bad), "/cache/x.ncst")
    assert r["valid"] is False
    assert r["payload_crc_ok"] is False
    assert any("payload CRC" in e for e in r["errors"])


def test_value_crc_mismatch_is_warning_only():
    """值改過但 payload CRC 一齊改：仍然「格式合法」，只警告值集 CRC 唔對。

    這正是 config 改過、state 快取變舊的情形 —— 唔應該當壞檔刪。
    """
    blob = build_ncstate([(1, 0x02, b"\x14")], src_hash=0x11223344)
    r = ncbin.parse(blob, "/cache/x.ncst")
    assert r["valid"] is True
    assert r["src_hash_ok"] is False
    assert r["payload_crc_ok"] is True
    assert any("值集 CRC" in w for w in r["warnings"])


def test_unknown_record_type_is_skipped():
    blob = build_ncstate([(1, 0x02, b"\x14"), (9, 0x03, b"\xaa\xbb")])
    r = ncbin.parse(blob, "/cache/x.ncst")
    assert r["valid"] is True
    assert [x["type_name"] for x in r["records"]] == ["uint", "?9"]
    assert r["records"][1]["value_text"] == "aabb"


def test_ncstore_shares_envelope():
    blob = build_ncstate([(1, 0x02, b"abc")], magic=b"NCSTORE\0")
    r = ncbin.parse(blob, "/config/store.ncst")
    assert r["magic"] == "NCSTORE"
    assert r["kind"] == "ncstore"
    assert r["rebuildable"] is False
    assert r["valid"] is True, r["errors"]


def test_ncstore_flags_is_generation():
    """NCSTORE 借用 flags 做 generation：唔應該再扮成「config 檔數」／src_hash。"""
    blob = build_ncstate([(1, 0x02, b"\x01")], magic=b"NCSTORE\0", flags=7)
    r = ncbin.parse(blob, "/config/store.ncst")
    h = r["header"]
    assert h["generation"] == 7
    assert "n_files" not in h
    assert "src_hash" not in h and "file_fp" not in h
    assert r["src_hash_ok"] is None          # 唔適用（唔應該當「對唔上」）
    assert r["value_crc"]                    # 仍然計，方便手動核對


def test_ncstore_cred_names_and_password_masked():
    """憑證 key（domain 0x0E）要有名；密碼一律遮蔽（唔經 HTTP 出街）。"""
    blob = build_ncstate([
        (3, 0x0E000001, b"Lab-A-2G"),        # cred[0].ssid
        (3, 0x0E000002, b"s3cret-a"),        # cred[0].pw
        (3, 0x0E000101, b"Lab-B-5G"),        # cred[1].ssid
        (1, 0x0E0000FF, b"\x01"),            # cred.last = slot 1
    ], magic=b"NCSTORE\0")
    r = ncbin.parse(blob, "/config/store.ncst")
    assert r["valid"] is True, r["errors"]
    names = [x.get("name") for x in r["records"]]
    assert names == ["cred[0].ssid", "cred[0].pw", "cred[1].ssid",
                     "cred.last（最後成功連線的 slot）"]
    assert [x.get("unit") for x in r["records"]] == ["ssid", "pw", "ssid", "slot"]
    assert "s3cret-a" not in str(r["records"])
    assert r["records"][1]["value_text"] == "••••••（已遮蔽）"


def test_ver2_header_has_file_fp():
    """ver 2（30 B）：file_fp／n_files 要顯示，payload 由 offset 30 開始。"""
    blob = build_ncstate([(1, 0x02, b"\x14")], flags=4, file_fp=0xDEADBEEF)
    r = ncbin.parse(blob, "/cache/x.ncst")
    assert r["valid"] is True, r["errors"]
    h = r["header"]
    assert h["ver"] == 2 and h["hdr_len"] == 30
    assert h["file_fp"] == "0xdeadbeef"
    assert h["n_files"] == 4
    assert r["records"][0]["value"] == 20


# ── NCNAMES（/data/cache/names.ncc）────────────────────────────
def _build_ncnames(items):
    payload = b""
    for i, s in enumerate(items):
        raw = s.encode()
        payload += struct.pack("<IHH", i, len(raw), 0) + raw
    hdr = struct.pack("<8sHHIII", b"NCNAMES\0", 1, 0, len(items), len(payload),
                      _crc(payload))
    return hdr + payload


@pytest.mark.parametrize("items", [
    ["solid", "breath", "rainbow"],
    ["彩虹", "波浪"],                      # UTF-8 多 byte
    [],
])
def test_ncnames(items):
    r = ncbin.parse(_build_ncnames(items), "/cache/names.ncc")
    assert r["magic"] == "NCNAMES"
    assert r["kind"] == "ncnames"
    assert r["valid"] is True, r["errors"]
    assert r["header"]["count"] == len(items)
    assert [x["value_text"] for x in r["records"]] == items


def test_ncnames_bad_crc():
    blob = bytearray(_build_ncnames(["a", "b"]))
    blob[-1] ^= 0xFF
    r = ncbin.parse(bytes(blob), "/cache/names.ncc")
    assert r["valid"] is False
    assert r["payload_crc_ok"] is False


# ── NCLAYOUT（/data/cache/<key>.ncc）──────────────────────────
def _build_nclayout(plen=8, ver=3, key=0xDEADBEEF, n=(2, 3, 4, 5)):
    payload = bytes(range(plen))
    hdr = struct.pack("<8sIIIIIIIII", b"NCLAYOUT", ver, key, 300,
                      n[0], n[1], n[2], n[3], plen, _crc(payload))
    return hdr + payload


def test_nclayout():
    r = ncbin.parse(_build_nclayout(), "/cache/1a2b3c4d.ncc")
    assert r["magic"] == "NCLAYOUT"
    assert r["kind"] == "nclayout"
    assert r["valid"] is True, r["errors"]
    h = r["header"]
    assert h["ver"] == 3 and h["key"] == "0xdeadbeef" and h["px"] == 300
    assert (h["naprog"], h["njobs"], h["nruns"], h["nvals"]) == (2, 3, 4, 5)
    assert r["records"] == []                 # layout 只解 header
    assert r["payload_crc_ok"] is True


def test_nclayout_payload_length_mismatch():
    blob = _build_nclayout(plen=8)[:-2]       # 剪短 payload
    r = ncbin.parse(blob, "/cache/x.ncc")
    assert r["valid"] is False                # CRC 對唔上
    assert any("CRC" in e for e in r["errors"])
    assert any("長度" in w for w in r["warnings"])


# ── NCMODES（模式目錄）：38 B 真機 bytes＋注入檔 36 B ──────────────
MODES_DEVICE = bytes.fromhex(
    "4e434d4f44455300"      # magic "NCMODES\0"
    "0100"                  # ver 1
    "01"                    # source 1 = local
    "00"                    # reserved
    "02000000"              # count 2
    "addf6fe5"              # records CRC（LE；真機 /cache/modes.ncst）
    "0301" "04" "64656d6f"          # id 0x0103 "demo"
    "0401" "08" "64656d6f5f627566"  # id 0x0104 "demo_buf"
)


def test_ncmodes_device_bytes():
    d = ncbin.parse(MODES_DEVICE, "/cache/modes.ncst")
    assert d["kind"] == "nccatalog"
    assert d["valid"] is True
    assert d["header"]["source_name"] == "local"
    assert [r["name"] for r in d["records"]] == ["demo", "demo_buf"]
    assert [r["key"] for r in d["records"]] == ["0103", "0104"]


def test_ncmodes_crc_bad():
    bad = bytearray(MODES_DEVICE)
    bad[16] ^= 0xFF
    d = ncbin.parse(bytes(bad), "/x")
    assert d["valid"] is False
    assert any("CRC" in e for e in d["errors"])


def test_ncmodes_injected_remote():
    recs = b""
    for mid, name in ((0x0105, b"INJ-A"), (0x0106, b"INJ-B")):
        recs += mid.to_bytes(2, "little") + bytes([len(name)]) + name
    blob = (b"NCMODES\x00" + (1).to_bytes(2, "little") + bytes([2, 0]) +
            (2).to_bytes(4, "little") + zlib.crc32(recs).to_bytes(4, "little") + recs)
    d = ncbin.parse(blob, "/cache/modes.ncst")
    assert d["valid"] is True
    assert d["header"]["source_name"] == "remote"
    assert [r["name"] for r in d["records"]] == ["INJ-A", "INJ-B"]


def _modes_blob(ver, items, src=1):
    """items = [(id, name_bytes, steps[, maxF])]；按 ver 1／2／3 砌 record。"""
    recs = b""
    for it in items:
        mid, name, steps = it[0], it[1], it[2]
        maxf = it[3] if len(it) > 3 else 0
        if ver >= 3:
            recs += (mid.to_bytes(2, "little") + maxf.to_bytes(2, "little") +
                     steps.to_bytes(4, "little") + bytes([len(name)]) + name)
        elif ver == 2:
            recs += (mid.to_bytes(2, "little") + steps.to_bytes(4, "little") +
                     bytes([len(name)]) + name)
        else:
            recs += mid.to_bytes(2, "little") + bytes([len(name)]) + name
    return (b"NCMODES\x00" + ver.to_bytes(2, "little") + bytes([src, 0]) +
            len(items).to_bytes(4, "little") +
            zlib.crc32(recs).to_bytes(4, "little") + recs)


def test_ncmodes_v3_maxf():
    """ver 3：record 多 maxF（每次播放上限）＋steps 仍在；v2 讀得、maxF 當 0。"""
    blob = _modes_blob(3, [(0x0101, b"breathe", 256, 0),
                           (0x0102, b"color", 100, 100)])
    d = ncbin.parse(blob, "/cache/modes.ncst")
    assert d["valid"] is True
    assert d["header"]["ver"] == 3
    assert [(r["name"], r["steps"], r["maxF"]) for r in d["records"]] == [
        ("breathe", 256, 0), ("color", 100, 100)]
    assert d["records"][0]["bytes"] == 9 + len(b"breathe")
    # v2 舊檔仍然讀（maxF=0）
    d2 = ncbin.parse(_modes_blob(2, [(0x0103, b"demo", 256)]), "/x")
    assert d2["valid"] is True and d2["records"][0]["maxF"] == 0


def test_ncmodes_v2_steps():
    """ver 2：record 多 steps（模式報數＝一輪幾多步）；header 有 steps_sum。"""
    blob = _modes_blob(2, [(0x0101, b"breathe", 256), (0x0102, b"color", 128)])
    d = ncbin.parse(blob, "/cache/modes.ncst")
    assert d["valid"] is True
    assert d["header"]["ver"] == 2
    assert d["header"]["steps_sum"] == 384
    assert [(r["name"], r["steps"]) for r in d["records"]] == [
        ("breathe", 256), ("color", 128)]
    assert d["records"][0]["bytes"] == 7 + len(b"breathe")


def test_ncmodes_v1_backcompat_steps_zero():
    """舊 ver 1 檔仍然讀得（steps 當 0），唔好當壞檔。"""
    d = ncbin.parse(_modes_blob(1, [(0x0103, b"demo", 0)]), "/x")
    assert d["valid"] is True
    assert d["header"]["ver"] == 1
    assert d["records"][0]["steps"] == 0
    assert d["records"][0]["name"] == "demo"
