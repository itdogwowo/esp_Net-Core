"""NC 機器檔檢視器（`.ncst` / `.ncc`）：信封 ＋ 記錄。

**設計語言（四種 magic、同一個信封）**：身份由檔頭 magic 決定，唔靠檔名或路徑。
所以同一種副檔名可以裝唔同身份嘅東西，而 loader 永遠唔會靜靜讀錯。

| magic      | 身份                     | 可重建 | 位置               |
|------------|--------------------------|:------:|--------------------|
| `NCSTATE\\0` | 派生值快取（sparse）     | ✅     | `/data/cache/`     |
| `NCSTORE\\0` | 權威資料 DB（用戶資料）  | ❌     | `/data/config/`    |
| `NCNAMES\\0` | 名稱字典（id → 字串）    | ✅     | `/data/cache/`     |
| `NCLAYOUT`   | pixel layout 大表快取    | ✅     | `/data/cache/`     |

`NCSTATE`／`NCSTORE` 信封（**ver 2 = 30 B**，全 LE；ver 1 = 26 B 舊檔照讀）：

```text
offset  size  field                    備註
0       8     magic = "NCSTATE\\0"
8       2     ver                      1（26 B）／2（30 B）
10      2     flags                    低 8 bit = 造檔時讀到幾個 config 檔
12      2     count                    record 數
14      4     file_fp    (ver 2)       config bytes hash＋schema 版本（快路徑守門）
18      4     src_hash                 值集 CRC32
22      4     payload_len
26      4     payload_crc              payload CRC32
```
（ver 1 冇 file_fp：`src_hash` @14、`payload_len` @18、`payload_crc` @22。）

記錄（TLV，自描述，可跳過唔識嘅）：

```text
type u8 | key varint | len varint | value
  1 = uint   （LEB128）
  2 = sint   （zigzag LEB128）
  3 = bytes／UTF-8 字串（raw）
  4 = bool   （1 byte）
```

`NCNAMES` 記錄比較舊（`id u32 | len u16 | pad u16 | UTF-8`），所以佢自己有 parser；
`NCLAYOUT` payload 係大 binary 表，只解 header。

呢個模組**只讀**：唔會寫、唔會改檔。純粹把裝置上嘅二進位檔變成睇得明嘅表。
"""
from __future__ import annotations

import hashlib
import json
import struct
import zlib
from functools import lru_cache
from pathlib import Path
from typing import Any

# 信封：ver 1 = 26 B（舊檔），ver 2 = 30 B（加 file_fp）。兩種都要讀 ——
# cache 檔由 firmware 寫，舊機／舊 .bak 仍然會撞到 ver 1。
_ENV_LEN_V1 = 26
_ENV_V1 = struct.Struct("<8sHHHIII")
_ENV_LEN_V2 = 30
_ENV_V2 = struct.Struct("<8sHHHIIII")

# 記錄 type
T_UINT = 1
T_SINT = 2
T_BYTES = 3
T_BOOL = 4

_TYPE_NAME = {T_UINT: "uint", T_SINT: "sint", T_BYTES: "bytes", T_BOOL: "bool"}

# magic → (kind, 人讀名, 身份, 可否重建)
_KINDS: dict[bytes, tuple[str, str, str, bool]] = {
    b"NCSTATE\x00": ("ncstate", "NCSTATE", "派生狀態快取", True),
    b"NCSTORE\x00": ("ncstore", "NCSTORE", "權威資料 DB", False),
    b"NCNAMES\x00": ("ncnames", "NCNAMES", "名稱字典快取", True),
    b"NCLAYOUT": ("nclayout", "NCLAYOUT", "pixel layout 快取", True),
    b"NCMANIF\x00": ("ncmanifest", "NCMANIF", "檔案索引（manifest）", True),
    b"NCMODES\x00": ("nccatalog", "NCMODES", "模式目錄（local／remote）", True),
}


# ── schema（key id → 名／unit／型別）────────────────────────────
@lru_cache(maxsize=4)
def _load_schema() -> dict[int, dict[str, Any]]:
    """讀 `schema/state-keys.json`（唯一 key 名單）。讀唔到就回空表。"""
    here = Path(__file__).resolve()
    for base in (here.parent.parent.parent, here.parent):
        p = base / "schema" / "state-keys.json"
        if p.is_file():
            try:
                o = json.loads(p.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                return {}
            out: dict[int, dict[str, Any]] = {}
            for k in o.get("keys") or []:
                try:
                    kid = int(k["id"], 16) if isinstance(k["id"], str) else int(k["id"])
                except (KeyError, ValueError, TypeError):
                    continue
                out[kid] = k
            return out
    return {}


def _key_info(key: int) -> dict[str, Any]:
    k = _load_schema().get(key)
    if not k:
        return {}
    return {
        "name": k.get("name"),
        "unit": k.get("unit"),
        "cls": k.get("class"),
        "path": k.get("path"),
        "desc": k.get("desc"),
    }


# ── WiFi 憑證（NCSTORE，key domain 0x0E）─────────────────────
# key 空間：`0x0E000000 | slot<<8 | field`（1 = ssid、2 = pw）。
# 呢啲 key 刻意**唔入 schema**（憑證係用家資料，唔係派生狀態），但網頁工具睇得明
# 會方便好多：名同 unit 喺呢度補，唔使改 schema 亦唔會撞 key。
_CRED_DOMAIN = 0x0E000000


def _cred_key_info(key: int) -> dict[str, Any] | None:
    """domain 0x0E 的人讀名；唔屬呢個 domain 就 None（交返 schema 那一邊）。"""
    if (key & 0xFF000000) != _CRED_DOMAIN:
        return None
    if key == 0x0E0000FF:
        return {"name": "cred.last（最後成功連線的 slot）", "unit": "slot", "cls": "cred"}
    if key == 0x0E00FF00:
        return {"name": "meta.gen（世代）", "unit": "gen", "cls": "cred"}
    if key == 0x0E00FF01:
        return {"name": "meta.last", "unit": "u32", "cls": "cred"}
    slot = (key >> 8) & 0xFF
    field = key & 0xFF
    if field == 1:
        return {"name": f"cred[{slot}].ssid", "unit": "ssid", "cls": "cred"}
    if field == 2:
        return {"name": f"cred[{slot}].pw", "unit": "pw", "cls": "cred"}
    return {"name": f"cred[{slot}].?{field}", "unit": "?", "cls": "cred"}


def _is_cred_pw(key: int) -> bool:
    """WiFi 密碼：預設遮蔽（工具／截圖／log 都唔應該見到明文）。"""
    return ((key & 0xFF000000) == _CRED_DOMAIN
            and (key & 0xFF) == 2 and ((key >> 8) & 0xFF) < 0x10)


# ── 基礎解碼 ──────────────────────────────────────────────────
def _varint(buf: bytes, pos: int, end: int) -> tuple[int, int] | None:
    """LEB128 無號 varint。回 (value, new_pos)；越界／超長回 None。"""
    v = 0
    shift = 0
    while pos < end:
        b = buf[pos]
        pos += 1
        v |= (b & 0x7F) << shift
        if not (b & 0x80):
            return v, pos
        shift += 7
        if shift > 35:          # 32-bit 最多 5 byte
            return None
    return None


def _zigzag(u: int) -> int:
    return (u >> 1) ^ -(u & 1)


def _decode_single_varint(raw: bytes, errs: list[str], idx: int) -> tuple[int | None, int]:
    """UINT／SINT 的值：一個 varint。壞掉唔好拋 exception（web 工具要照顯示）。"""
    got = _varint(raw, 0, len(raw))
    if got is None:
        errs.append(f"第 {idx + 1} 筆：值 varint 壞")
        return None, 0
    return got


def _fmt_bytes(raw: bytes) -> tuple[str, str]:
    """bytes 記錄的人讀表示：(value_text, note)。"""
    try:
        s = raw.decode("utf-8")
    except UnicodeDecodeError:
        return raw.hex(), "（非 UTF-8，hex）"
    if not s or not s.isprintable():
        return raw.hex(), "（不可列印，hex）"
    return s, ""


def _crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def _h32(v: int) -> str:
    return f"0x{v:08x}"


# ── 記錄解析 ──────────────────────────────────────────────────
def _parse_tlv(payload: bytes, count: int) -> tuple[list[dict[str, Any]], list[str], int]:
    """NCSTATE／NCSTORE 的 TLV 記錄。回 (records, errors, 走到的 byte 數)。"""
    recs: list[dict[str, Any]] = []
    errs: list[str] = []
    pos = 0
    end = len(payload)
    for i in range(count):
        if pos >= end:
            errs.append(f"第 {i + 1} 筆：payload 已完（header 話有 {count} 筆）")
            break
        start = pos
        rtype = payload[pos]
        pos += 1
        got = _varint(payload, pos, end)
        if got is None:
            errs.append(f"第 {i + 1} 筆：key varint 壞")
            break
        key, pos = got
        got = _varint(payload, pos, end)
        if got is None:
            errs.append(f"第 {i + 1} 筆：len varint 壞")
            break
        vlen, pos = got
        if pos + vlen > end:
            errs.append(f"第 {i + 1} 筆：值長 {vlen} 超出 payload")
            break
        raw = payload[pos:pos + vlen]
        pos += vlen

        rec: dict[str, Any] = {
            "n": i + 1,
            "type": rtype,
            "type_name": _TYPE_NAME.get(rtype, f"?{rtype}"),
            "key": _h32(key),
            "len": vlen,
            "offset": start,
            "bytes": vlen,
        }
        rec[_RAW] = raw          # 原值 bytes：核對值集 CRC 用，輸出前會被剝走
        info = _key_info(key) or _cred_key_info(key) or {}
        rec.update({k: v for k, v in info.items() if v})

        if rtype == T_UINT:
            v, _ = _decode_single_varint(raw, errs, i)
            rec["value"] = v
            rec["value_text"] = str(v) if v is not None else "（varint 壞）"
        elif rtype == T_SINT:
            v, _ = _decode_single_varint(raw, errs, i)
            rec["value"] = None if v is None else _zigzag(v)
            rec["value_text"] = str(rec["value"]) if v is not None else "（varint 壞）"
        elif rtype == T_BOOL:
            rec["value"] = raw[0] if raw else None
            rec["value_text"] = "true" if raw and raw[0] else "false"
        elif rtype == T_BYTES:
            txt, note = _fmt_bytes(raw)
            if _is_cred_pw(key):
                # 唔好將密碼寫入 value_text：呢個 dict 會經 HTTP 出街、亦會上截圖。
                txt = "••••••（已遮蔽）"
                note = f"WiFi 密碼，{vlen} B（工具刻意唔顯示明文）"
            rec["value_text"] = txt
            if note:
                rec["value_note"] = note
        else:
            rec["value_text"] = raw.hex()
            rec["value_note"] = "未知 type（靠 len 跳過）"
        recs.append(rec)
    return recs, errs, pos


def _records_crc(recs: list[dict[str, Any]]) -> int:
    """同 firmware `nc_state_blob_rec_crc()` 同一條算式（type｜key｜len｜value）。

    只計返 records 內已解出的原值；用嚟核對 header `src_hash` 對唔對得上。

    注意：firmware 係「raw reflected CRC、init 0xFFFFFFFF、最後取反」＝
    標準 CRC-32。**唔可以** 中途餵 `zlib.crc32(b, crc)`（佢會自己再反一次），
    所以這裡先砌齊 bytes 再一次過算。
    """
    buf = bytearray()
    for r in recs:
        key = int(r["key"], 16)
        buf.append(int(r["type"]))
        buf += _varint_bytes(key)
        buf += _varint_bytes(int(r["len"]))
        raw = _record_value_bytes(r)
        if raw is not None:
            buf += raw
    return _crc32(bytes(buf))


def _varint_bytes(v: int) -> bytes:
    out = bytearray()
    while v > 0x7F:
        out.append((v & 0x7F) | 0x80)
        v >>= 7
    out.append(v)
    return bytes(out)


# 解析時把原始 value bytes 暫時保存在 records 內（唔對外輸出）
_RAW = "_raw"


def _record_value_bytes(r: dict[str, Any]) -> bytes | None:
    raw = r.get(_RAW)
    return raw if isinstance(raw, (bytes, bytearray)) else None


def _strip_raw(recs: list[dict[str, Any]]) -> None:
    for r in recs:
        r.pop(_RAW, None)


# ── 各 magic 的 parser ────────────────────────────────────────
def _parse_envelope(data: bytes, kind: str, ident: str, rebuildable: bool) -> dict[str, Any]:
    out: dict[str, Any] = {
        "kind": kind,
        "identity": ident,
        "rebuildable": rebuildable,
        "errors": [],
        "warnings": [],
        "records": [],
    }
    if len(data) < _ENV_LEN_V1:
        out["errors"].append(f"檔太短（{len(data)} B < header {_ENV_LEN_V1} B）")
        out["valid"] = False
        return out
    # ver 決定 header 長度：firmware 只會寫 ver 2，但 .bak／舊機仍然有 ver 1。
    ver = struct.unpack_from("<H", data, 8)[0]
    if ver >= 2:
        hdr_len = _ENV_LEN_V2
        if len(data) < hdr_len:
            out["errors"].append(f"檔太短（{len(data)} B < header {hdr_len} B）")
            out["valid"] = False
            return out
        _m, ver, flags, count, file_fp, src_hash, plen, pcrc = _ENV_V2.unpack_from(data, 0)
    else:
        hdr_len = _ENV_LEN_V1
        _m, ver, flags, count, src_hash, plen, pcrc = _ENV_V1.unpack_from(data, 0)
        file_fp = 0
    payload = data[hdr_len:]
    is_store = (kind == "ncstore")
    out["header"] = {
        "ver": ver,
        "hdr_len": hdr_len,
        "flags": flags,
        "count": count,
        "payload_len": plen,
        "payload_crc": _h32(pcrc),
    }
    if is_store:
        # NCSTORE 借用 NCSTATE 的信封：flags = generation（每次寫入 +1），
        # file_fp／src_hash 冇意義（DB 唔會自動重建、亦冇「來源 hash」）。
        out["header"]["generation"] = flags
    else:
        out["header"]["n_files"] = flags & 0xFF   # 低 8 bit = 造檔時讀到幾個 config 檔
        out["header"]["src_hash"] = _h32(src_hash)
        if ver >= 2:
            out["header"]["file_fp"] = _h32(file_fp)

    if plen != len(payload):
        out["errors"].append(
            f"payload 長度唔夾：header 話 {plen} B，實際 {len(payload)} B（有尾垃圾或截斷）"
        )
    body = payload[:plen] if 0 <= plen <= len(payload) else payload
    real_crc = _crc32(body)
    out["payload_crc_ok"] = real_crc == pcrc
    if not out["payload_crc_ok"]:
        out["errors"].append(
            f"payload CRC 唔對：計到 {_h32(real_crc)}，header 寫 {_h32(pcrc)}"
        )

    recs, errs, used = _parse_tlv(body, count)
    out["errors"].extend(errs)
    out["records"] = recs
    if used != len(body) and not errs:
        out["warnings"].append(f"解完 {used} B，payload 有 {len(body)} B（尾段唔屬記錄）")

    # 值集 CRC：核對 header 的 src_hash（NCSTATE 係咁定義；NCSTORE 冇呢個欄位）
    val_crc = _records_crc(recs)
    out["value_crc"] = _h32(val_crc)
    if is_store:
        out["src_hash_ok"] = None          # 唔適用：DB 唔用 src_hash
    else:
        out["src_hash_ok"] = val_crc == src_hash
        if kind == "ncstate" and not out["src_hash_ok"]:
            out["warnings"].append(
                f"值集 CRC 唔對：計到 {_h32(val_crc)}，header 寫 {_h32(src_hash)}"
                "（cache 可能被手改過，或者 firmware 版本的算式唔同）"
            )
    _strip_raw(recs)
    out["valid"] = not out["errors"]
    return out


def _parse_ncnames(data: bytes) -> dict[str, Any]:
    """NCNAMES：`magic[8] | ver u16 | flags u16 | count u32 | payload_bytes u32 | crc u32`。

    記錄：`id u32 | len u16 | pad u16 | UTF-8 bytes`。
    """
    out: dict[str, Any] = {
        "kind": "ncnames",
        "identity": "名稱字典快取",
        "rebuildable": True,
        "errors": [],
        "warnings": [],
        "records": [],
    }
    hdr = struct.Struct("<8sHHIII")
    if len(data) < hdr.size:
        out["errors"].append(f"檔太短（{len(data)} B < header {hdr.size} B）")
        out["valid"] = False
        return out
    _m, ver, flags, count, plen, pcrc = hdr.unpack_from(data, 0)
    payload = data[hdr.size:]
    out["header"] = {
        "ver": ver,
        "flags": flags,
        "count": count,
        "payload_len": plen,
        "payload_crc": _h32(pcrc),
    }
    body = payload[:plen] if 0 <= plen <= len(payload) else payload
    out["payload_crc_ok"] = _crc32(body) == pcrc
    if not out["payload_crc_ok"]:
        out["errors"].append("payload CRC 唔對")
    pos = 0
    rec = struct.Struct("<IHH")
    for i in range(count):
        if pos + rec.size > len(body):
            out["errors"].append(f"第 {i + 1} 筆：記錄頭超出 payload")
            break
        rid, ln, _pad = rec.unpack_from(body, pos)
        pos += rec.size
        if pos + ln > len(body):
            out["errors"].append(f"第 {i + 1} 筆：字串長 {ln} 超出 payload")
            break
        raw = body[pos:pos + ln]
        pos += ln
        txt, note = _fmt_bytes(raw)
        item = {
            "n": i + 1,
            "id": _h32(rid),
            "id_dec": rid,
            "len": ln,
            "value_text": txt,
        }
        if note:
            item["value_note"] = note
        out["records"].append(item)
    out["valid"] = not out["errors"]
    return out


def _parse_nclayout(data: bytes) -> dict[str, Any]:
    """NCLAYOUT：大 binary 表，只解 header（payload 唔逐筆解）。"""
    out: dict[str, Any] = {
        "kind": "nclayout",
        "identity": "pixel layout 快取",
        "rebuildable": True,
        "errors": [],
        "warnings": [],
        "records": [],
    }
    hdr = struct.Struct("<8sIIIIIIIII")
    if len(data) < hdr.size:
        out["errors"].append(f"檔太短（{len(data)} B < header {hdr.size} B）")
        out["valid"] = False
        return out
    (_m, ver, key, px, naprog, njobs, nruns, nvals, plen, pcrc) = hdr.unpack_from(data, 0)
    payload = data[hdr.size:]
    out["header"] = {
        "ver": ver,
        "key": _h32(key),
        "px": px,
        "naprog": naprog,
        "njobs": njobs,
        "nruns": nruns,
        "nvals": nvals,
        "payload_len": plen,
        "payload_crc": _h32(pcrc),
    }
    body = payload[:plen] if 0 <= plen <= len(payload) else payload
    out["payload_crc_ok"] = _crc32(body) == pcrc
    if not out["payload_crc_ok"]:
        out["errors"].append("payload CRC 唔對（layout 會自動重建）")
    if plen != len(payload):
        out["warnings"].append(
            f"payload 長度唔夾：header {plen} B，實際 {len(payload)} B"
        )
    out["valid"] = not out["errors"]
    return out


# ── 對外入口 ──────────────────────────────────────────────────
def _parse_ncmanifest(data: bytes) -> dict[str, Any]:
    """NCMANIF：file 索引。逐筆顯示 SET／DEL／FLAG（同 nc_manifest.c 一對一）。"""
    import ncmanif                      # 同一個 parser，唔好寫兩份

    out: dict[str, Any] = {
        "kind": "ncmanifest",
        "identity": "檔案索引（manifest）",
        "valid": True,
        "rebuildable": True,
        "errors": [],
        "warnings": [],
        "header": {"ver": int.from_bytes(data[8:10], "little") if len(data) >= 10 else 0},
        "records": [],
    }
    try:
        recs = list(ncmanif.records(data))
    except ncmanif.ManifestError as e:
        out["valid"] = False
        out["errors"].append(str(e))
        return out
    type_name = {ncmanif.REC_SET: "set", ncmanif.REC_DEL: "del", ncmanif.REC_FLAG: "flag"}
    for i, r in enumerate(recs, 1):
        row: dict[str, Any] = {
            "n": i,
            "type_name": type_name.get(r["type"], "?"),
            "key": r["path"],
            "name": r["path"],
            "offset": r["offset"],
            "bytes": r["bytes"],
        }
        if r["type"] == ncmanif.REC_SET:
            row["value_text"] = f"{r['size']} B, sha={r['sha'][:12]}…"
            row["size"] = r["size"]
            row["sha"] = r["sha"]
        row["pending"] = 1 if (r.get("flags", 0) & ncmanif.FLAG_PENDING) else 0
        out["records"].append(row)
    return out


def _parse_ncmode_catalog(data: bytes) -> dict[str, Any]:
    """NCMODES：模式目錄（同 nc_mode_catalog.c 一對一）。

    header 20 B：magic[8] | ver u16 | source u8 | reserved u8 |
                  count u32 | records_crc u32
    record ver 3： id u16 | maxF u16 | steps u32 | name_len u8 | name
    record ver 2： id u16 | steps u32 | name_len u8 | name
    record ver 1： id u16 | name_len u8 | name        （舊檔，steps／maxF 當 0）

    `steps` ＝ 模式一輪幾多步（視覺幀）；時間 = steps × frame_interval_ms（system.json）。
    `maxF` ＝ 模式每次播放上限（幀，0=唔限；remote 協議冇 → 0）。
    """
    out: dict[str, Any] = {
        "kind": "nccatalog",
        "identity": "模式目錄（local／remote）",
        "valid": True,
        "rebuildable": True,
        "errors": [],
        "warnings": [],
        "header": {},
        "records": [],
    }
    HDR = 20
    if len(data) < HDR:
        out["valid"] = False
        out["errors"].append(f"太短：{len(data)} B < header {HDR} B")
        return out
    ver = int.from_bytes(data[8:10], "little")
    src = data[10]
    count = int.from_bytes(data[12:16], "little")
    crc = int.from_bytes(data[16:20], "little")
    recs = data[HDR:]
    src_name = {0: "none", 1: "local", 2: "remote"}.get(src, f"?{src}")
    out["header"] = {"ver": ver, "source": src, "source_name": src_name,
                     "count": count, "records_crc": f"{crc:08x}"}
    if ver not in (1, 2, 3):
        out["warnings"].append(f"ver={ver}（預期 1／2／3）")
    calc = zlib.crc32(recs) & 0xFFFFFFFF
    if calc != crc:
        out["valid"] = False
        out["errors"].append(f"records CRC 唔對：header {crc:08x}，實際 {calc:08x}")
    off = 0
    steps_sum = 0
    for i in range(count):
        if off + 3 > len(recs):
            out["valid"] = False
            out["errors"].append(f"第 {i + 1} 筆被截斷（off={off}）")
            break
        mid = int.from_bytes(recs[off:off + 2], "little")
        if ver >= 3:
            if off + 9 > len(recs):
                out["valid"] = False
                out["errors"].append(f"第 {i + 1} 筆被截斷（maxF／steps）")
                break
            maxf = int.from_bytes(recs[off + 2:off + 4], "little")
            steps = int.from_bytes(recs[off + 4:off + 8], "little")
            nlen = recs[off + 8]
            name_off = off + 9
            rec_len = 9 + nlen
        elif ver == 2:
            if off + 7 > len(recs):
                out["valid"] = False
                out["errors"].append(f"第 {i + 1} 筆被截斷（steps）")
                break
            maxf = 0
            steps = int.from_bytes(recs[off + 2:off + 6], "little")
            nlen = recs[off + 6]
            name_off = off + 7
            rec_len = 7 + nlen
        else:
            maxf = 0
            steps = 0
            nlen = recs[off + 2]
            name_off = off + 3
            rec_len = 3 + nlen
        if name_off + nlen > len(recs):
            out["valid"] = False
            out["errors"].append(f"第 {i + 1} 筆 name 被截斷")
            break
        name = recs[name_off:name_off + nlen].decode("utf-8", "replace")
        off = name_off + nlen
        steps_sum += steps
        out["records"].append({
            "n": i + 1,
            "type_name": "mode",
            "key": f"{mid:04x}",
            "name": name,
            "id": mid,
            "mode_type": (mid >> 8) & 0xFF or 1,
            "mode_id": mid & 0xFF,
            "maxF": maxf,
            "steps": steps,
            "bytes": rec_len,
        })
    if ver >= 2:
        out["header"]["steps_sum"] = steps_sum
    if off != len(recs):
        out["warnings"].append(f"尾段多咗 {len(recs) - off} B（count={count}）")
    return out


def parse(data: bytes, path: str = "") -> dict[str, Any]:
    """解析一個 `.ncst`／`.ncc` 檔；唔認得 magic 就回 `kind="unknown"`。"""
    out: dict[str, Any] = {
        "file": {
            "path": path,
            "name": path.rstrip("/").split("/")[-1] if path else "",
            "size": len(data),
            "sha256": hashlib.sha256(data).hexdigest(),
        },
        "magic": data[:8].decode("ascii", "replace").rstrip("\x00") if len(data) >= 8 else "",
    }
    kind = _KINDS.get(data[:8])
    if kind is None:
        out.update({
            "kind": "unknown",
            "identity": "未登記的格式",
            "valid": False,
            "errors": [f"magic 唔認得：{out['magic']!r}（登記表見 state-storage-format.md §6）"],
            "warnings": [],
            "records": [],
        })
        return out
    k, ident, idname, rebuild = kind
    if k in ("ncstate", "ncstore"):
        body = _parse_envelope(data, k, idname, rebuild)
    elif k == "ncmanifest":
        body = _parse_ncmanifest(data)
    elif k == "nccatalog":
        body = _parse_ncmode_catalog(data)
    elif k == "ncnames":
        body = _parse_ncnames(data)
    else:
        body = _parse_nclayout(data)
    out.update(body)
    out["magic"] = ident
    out["stats"] = _stats(out.get("records") or [])
    return out


def _stats(recs: list[dict[str, Any]]) -> dict[str, Any]:
    by_type: dict[str, int] = {}
    by_unit: dict[str, int] = {}
    for r in recs:
        t = str(r.get("type_name") or "?")
        by_type[t] = by_type.get(t, 0) + 1
        u = str(r.get("unit") or "（未登記）")
        by_unit[u] = by_unit.get(u, 0) + 1
    return {"n": len(recs), "by_type": by_type, "by_unit": by_unit}
