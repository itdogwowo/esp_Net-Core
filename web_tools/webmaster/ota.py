#!/usr/bin/env python3
"""NC4 OTA client（0x22xx）。

流程（同 tools/ota.py 一致）：
  CAPS(0x2210) → BEGIN(0x2201) → [WRITE(0x2202) → ACK(0x2204)]* → END(0x2203)
  → STATE_RSP(0x221B) → APPLY(0x2220)

只服務 ESP；唔依賴 mp_Net-Core。
"""
from __future__ import annotations

import hashlib
import struct
import time
from typing import Callable

import nc4
from link import LinkError

CMD_OTA_BEGIN = 0x2201
CMD_OTA_WRITE = 0x2202
CMD_OTA_END = 0x2203
CMD_OTA_ACK = 0x2204
CMD_OTA_ABORT = 0x2205
CMD_OTA_CAPS_QUERY = 0x2210
CMD_OTA_CAPS_RSP = 0x2211
CMD_OTA_STATE_QUERY = 0x221A
CMD_OTA_STATE_RSP = 0x221B
CMD_OTA_ERROR_RSP = 0x221C
CMD_OTA_APPLY = 0x2220

ERROR_NAMES = [
    "err_begin_partition_conflict", "err_begin_no_partition", "err_begin_size_too_big",
    "err_write_offset_mismatch", "err_write_flash_fail", "err_write_chunk_too_big",
    "err_end_validate_fail", "err_end_not_writing", "err_apply_set_boot_fail",
    "err_not_in_verified_state", "err_already_active",
]


class OtaError(RuntimeError):
    def __init__(self, names: list[str], detail: dict | None = None):
        self.names = names
        self.detail = detail or {}
        super().__init__(", ".join(names) or "OTA 失敗")


def _parse_error(payload: bytes) -> OtaError:
    flags = payload[:11]
    names = [ERROR_NAMES[i] for i, v in enumerate(flags) if v]
    detail = {}
    if len(payload) >= 19:
        failed, written = struct.unpack_from("<II", payload, 11)
        detail = {"failed_offset": failed, "written": written}
    return OtaError(names, detail)


def _parse_state(payload: bytes) -> dict | None:
    if len(payload) < 3:
        return None
    target = ""
    if len(payload) >= 6:
        n = struct.unpack_from("<H", payload, 4)[0]
        target = payload[6:6 + n].decode("utf-8", "replace")
    return {"idle": bool(payload[0]), "writing": bool(payload[1]),
            "verified": bool(payload[2]), "target": target}


def query_state(link) -> dict | None:
    """問 OTA 狀態；舊 firmware 唔識／暫時冇回覆就回 None（唔阻正常 OTA）。"""
    try:
        cmd, rsp = link.request(CMD_OTA_STATE_QUERY, b"",
                                expect={CMD_OTA_STATE_RSP}, timeout=2.0)
    except LinkError:
        return None
    if cmd != CMD_OTA_STATE_RSP:
        return None
    return _parse_state(rsp)


def abort_session(link) -> bool:
    """送 OTA_ABORT；等 STATE_RSP，收到就當已清（之後再 query 確認 idle）。"""
    try:
        cmd, _rsp = link.request(CMD_OTA_ABORT, b"",
                                 expect={CMD_OTA_STATE_RSP}, timeout=3.0)
    except LinkError:
        return False
    return cmd == CMD_OTA_STATE_RSP


def reset_session(link, on_note: Callable[[str], None] | None = None) -> bool:
    """清走上次中斷留低嘅 OTA session。

    CLI tools/ota.py 有 --abort；WebMaster 以前冇，所以用戶上次被中斷之後再按
    OTA，BEGIN 一定回 err_begin_partition_conflict。呢度先查 STATE，有殘留就
    ABORT，再確認返 idle。唔喺度送 REBOOT：USB CDC reboot 會令 link 斷開，
    交返俾 server／UI 自動重連處理。
    """
    st = query_state(link)
    if st is None or st["idle"]:
        return True
    if on_note:
        on_note("OTA：偵測到上次殘留 session（writing=%d）→ 自動 ABORT 清理"
                % (1 if st["writing"] else 0))
    if not abort_session(link):
        return False
    st = query_state(link)
    return st is not None and st["idle"]


def ota_update(link, data: bytes, chunk_size: int = 4096, apply: bool = True,
               delay_ms: int = 500, version: str | None = None,
               progress: Callable[[int, int], None] | None = None,
               on_note: Callable[[str], None] | None = None) -> dict:
    data = bytes(data)
    if not data:
        raise OtaError(["empty image"])
    digest = hashlib.sha256(data).digest()
    fw_ver = version or ("ota-" + time.strftime("%Y%m%d-%H%M%S"))
    t0 = time.time()

    # CAPS：唔一定回，唔阻流程
    try:
        cmd, rsp = link.request(CMD_OTA_CAPS_QUERY, b"",
                                expect={CMD_OTA_CAPS_RSP}, timeout=1.5)
        if cmd == CMD_OTA_CAPS_RSP and len(rsp) >= 6:
            max_chunk = struct.unpack_from("<H", rsp, 0)[0]
            if max_chunk:
                chunk_size = min(chunk_size, max_chunk)
    except LinkError:
        pass

    # 開始前先清殘留 session（上次超時／拔線留下的 writing 狀態）。
    if not reset_session(link, on_note=on_note):
        raise OtaError(["err_begin_partition_conflict"],
                       {"hint": "殘留 OTA session 自動 ABORT 失敗；請重新連線／重開板再試"})

    payload = struct.pack("<IH", len(data), chunk_size) + digest + nc4.str_u16(fw_ver)
    begin_timeout = max(30.0, 10.0 + len(data) / 100_000.0)
    attempt = 0
    while True:
        try:
            cmd, rsp = link.request(CMD_OTA_BEGIN, payload,
                                    expect={CMD_OTA_ACK, CMD_OTA_ERROR_RSP},
                                    timeout=begin_timeout)
        except LinkError:
            # ACK 可能只是遲到（erase 未完）；問 STATE，如果裝置已經 writing／
            # verified 就當已開始，同 tools/ota.py 一致。
            st = query_state(link)
            if st is not None and (st["writing"] or st["verified"]):
                cmd, rsp = CMD_OTA_ACK, struct.pack("<II", 0, 0)
            else:
                raise
        if cmd == CMD_OTA_ACK:
            break
        err = _parse_error(rsp)
        # 種族條件：pre-check 之後至 BEGIN 之間又留低 session；清一次再試。
        if (attempt == 0
                and "err_begin_partition_conflict" in err.names
                and reset_session(link, on_note=on_note)):
            attempt += 1
            continue
        raise err

    off = 0
    while off < len(data):
        chunk = data[off:off + chunk_size]
        cmd, rsp = link.request(CMD_OTA_WRITE, struct.pack("<I", off) + chunk,
                                expect={CMD_OTA_ACK, CMD_OTA_ERROR_RSP}, timeout=10.0)
        if cmd == CMD_OTA_ERROR_RSP:
            raise _parse_error(rsp)
        ack_off, written = struct.unpack_from("<II", rsp, 0)
        if ack_off != off:
            raise OtaError(["err_write_offset_mismatch"],
                           {"ack": ack_off, "expect": off})
        off = written
        if progress:
            progress(off, len(data))

    cmd, rsp = link.request(CMD_OTA_END, b"",
                            expect={CMD_OTA_STATE_RSP, CMD_OTA_ERROR_RSP}, timeout=90.0)
    if cmd == CMD_OTA_ERROR_RSP:
        raise _parse_error(rsp)
    idle, writing, verified = rsp[0], rsp[1], rsp[2]
    if not verified:
        raise OtaError(["not_verified"], {"idle": idle, "writing": writing})

    if apply:
        try:
            link.request(CMD_OTA_APPLY, struct.pack("<BI", 0, delay_ms),
                         expect={CMD_OTA_STATE_RSP}, timeout=2.0)
        except LinkError:
            pass          # 板子可能即刻 reboot，收唔到回覆係正常

    return {
        "ok": True,
        "size": len(data),
        "sha256": digest.hex(),
        "version": fw_ver,
        "seconds": round(time.time() - t0, 2),
        "applied": bool(apply),
    }
