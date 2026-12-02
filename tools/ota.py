#!/usr/bin/env python3
"""把 firmware 透過 NC4 OTA（0x22xx）推上板子 —— 不需要 download mode、不需要按鍵。

用法：
    tools/ota.py --port /dev/cu.usbmodem* firmware/build/esp_net_core.bin
    tools/ota.py --port /dev/cu.usbmodem* firmware/build/esp_net_core.bin --no-apply   # 只驗證不切換
    tools/ota.py --port /dev/cu.usbmodem* --abort          # 清掉殘留的 OTA session（唔寫任何嘢）

流程照 slave/schema/ota.json：
    0x2201 OTA_BEGIN  image_size(u32) chunk_size(u16) sha256(32B) fw_ver(str)
    0x2202 OTA_WRITE  offset(u32) data(bytes_rest)
    0x2204 OTA_ACK    offset(u32) written(u32)
    0x2203 OTA_END
    0x221B OTA_STATE_RSP  idle/writing/verified/error + target_slot
    0x221C OTA_ERROR_RSP  11 個 bool + failed_offset + written_up_to + target_slot
    0x2220 OTA_APPLY  set_boot_only(u8) restart_delay_ms(u32)

console 的 log 跟 NC4 回覆共用同一條 CDC，所以這裡自己掃 SOF + 驗 CRC 找回帧。

**BEGIN 要好等**（2026-11-17 修正）：韌體的 on_begin 會先 esp_ota_begin() 把目標
分區整段抹掉才回 ACK。1,224,272 B 的 test 映像在 S3 上實測 **5.17 s**（≈237 KB/s，
4 KB sector 逐個 erase）——舊版這裡硬等 5.0 s，於是映像大少少就變成假故障
（`BEGIN 失敗: no reply`，但裝置其實已經入咗 writing）。現在照映像大小估。
"""
import argparse
import hashlib
import os
import struct
import sys
import time

# 協議實作只有一份：tools/nc4_demux.py（嚴格 CRC、失敗只前進 1 byte）
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from nc4_demux import ADDR_BROADCAST, SOF, VERSION, pack, str_u16, Reader, open_serial  # noqa: E402

CMD_BEGIN = 0x2201
CMD_WRITE = 0x2202
CMD_END = 0x2203
CMD_ACK = 0x2204
CMD_ABORT = 0x2205
CMD_VERSION_RSP = 0x2207
CMD_CAPS_RSP = 0x2211
CMD_PROGRESS_RSP = 0x2219
CMD_STATE_QUERY = 0x221A
CMD_STATE_RSP = 0x221B
CMD_ERROR_RSP = 0x221C
CMD_APPLY = 0x2220
CMD_REBOOT = 0x100F

# 目標節點位址（--addr）。經 1-wire 橋／多節點匯流排時，master 會按 ADDR 轉寄；
# 預設廣播＝直接對接上的那塊板（舊行為）。CLI 一次性執行，所以用模組全域。
_ADDR = ADDR_BROADCAST


def pkt(cmd: int, payload: bytes = b"") -> bytes:
    """帶 --addr 的整幀；所有 OTA 指令都經這裡（唯一出口，唔會漏一兩個）。"""
    return pack(cmd, payload, _ADDR)

ERROR_NAMES = [
    "err_begin_partition_conflict", "err_begin_no_partition", "err_begin_size_too_big",
    "err_write_offset_mismatch", "err_write_flash_fail", "err_write_chunk_too_big",
    "err_end_validate_fail", "err_end_not_writing", "err_apply_set_boot_fail",
    "err_not_in_verified_state", "err_already_active",
]

# 抹 flash 的實測速率 ≈ 237 KB/s（S3、16 MB QIO、4 KB sector）。用 100 KB/s 估
# （慢一倍的餘裕）再加 10 s 固定開銷：1.2 MB → 22 s；4 MB 上限 → 50 s。
_ERASE_BYTES_PER_S = 100_000.0


def begin_timeout_for(image_size: int) -> float:
    return 10.0 + image_size / _ERASE_BYTES_PER_S


# app image：image header 0x00..0x1F，esp_app_desc_t 由 0x20 開始；
# version 在 esp_app_desc_t + 0x10（magic 4 + secure_version 4 + reserv1 8）。
_APP_DESC_OFF = 0x20
_APP_DESC_MAGIC = 0xABCD5432
_APP_VER_OFF = _APP_DESC_OFF + 0x10
_APP_VER_LEN = 32


def image_app_version(data: bytes) -> str:
    """由 image 讀 PROJECT_VER；讀不到回空字串（呼叫端再 fallback）。"""
    if len(data) < _APP_VER_OFF + _APP_VER_LEN:
        return ""
    magic = struct.unpack_from("<I", data, _APP_DESC_OFF)[0]
    if magic != _APP_DESC_MAGIC:
        return ""
    raw = data[_APP_VER_OFF:_APP_VER_OFF + _APP_VER_LEN].split(b"\x00", 1)[0]
    try:
        ver = raw.decode("ascii")
    except UnicodeDecodeError:
        return ""
    if not ver or any(ord(c) < 32 or ord(c) > 126 for c in ver):
        return ""
    return ver


def _str16(payload: bytes, off: int) -> str:
    if len(payload) < off + 2:
        return ""
    n = struct.unpack_from("<H", payload, off)[0]
    return payload[off + 2:off + 2 + n].decode("utf-8", "replace")


def query_state(ser, rd):
    """回 {'idle','writing','verified','target'} 或 None。"""
    ser.write(pkt(CMD_STATE_QUERY))
    f = rd.wait_for({CMD_STATE_RSP}, 3.0)
    if f is None:
        return None
    p = f[1]
    return {
        "idle": bool(p[0]) if len(p) > 0 else False,
        "writing": bool(p[1]) if len(p) > 1 else False,
        "verified": bool(p[2]) if len(p) > 2 else False,
        "target": _str16(p, 4),
    }


def abort_session(ser, rd):
    """送 OTA_ABORT；成功回 True（state 回到 idle）。"""
    ser.write(pkt(CMD_ABORT))
    return rd.wait_for({CMD_STATE_RSP}, 3.0) is not None

def parse_ota_error(p: bytes):
    """OTA_ERROR_RSP → (which_names, failed_offset, written, target)。"""
    flags = p[:len(ERROR_NAMES)]
    which = [ERROR_NAMES[i] for i, v in enumerate(flags) if v]
    base = len(ERROR_NAMES)
    failed = struct.unpack_from("<I", p, base)[0] if len(p) >= base + 4 else 0
    written = struct.unpack_from("<I", p, base + 4)[0] if len(p) >= base + 8 else 0
    target = _str16(p, base + 8)
    return which, failed, written, target


def reset_session(ser, rd, allow_reboot: bool = True) -> bool:
    """清走任何殘留 session（避免「上次超時」污染下一次 OTA）。

    先講 ABORT；ABORT 冇回覆（例如殘留 session 卡死）就經同一條線送 REBOOT，
    等 6 s 再查一次。回 True = 現在可以開始新的 OTA。
    """
    st = query_state(ser, rd)
    if st is None or st["idle"]:
        return True
    print(f"state : 殘留 session（writing={int(st['writing'])} target={st['target'] or '-'}）→ 自動清理")
    if abort_session(ser, rd):
        st = query_state(ser, rd)
        if st is not None and st["idle"]:
            print("ABORT ok → idle")
            return True
    if not allow_reboot:
        return False
    print("ABORT 無效 → 送 REBOOT 清 session")
    ser.write(pkt(CMD_REBOOT, struct.pack("<I", 0)))
    time.sleep(6.0)
    st = query_state(ser, rd)
    if st is None:
        return True          # 板重開中：BEGIN 會再確認
    if st["idle"]:
        print("REBOOT ok → idle")
        return True
    # verified（新映像已驗證）也算可開始
    if st["verified"]:
        return True
    return False


def wait_alive(ser, rd, budget: float = 15.0) -> bool:
    """等裝置回應 STATE（開 port 會經 DTR／RTS 令板重開）。

    2026-12-02 實測：reset_session() 在板仲未開完機時 query_state() 收唔到嘢
    就當「冇殘留 session」，BEGIN 即刻送出 → 板未 mount NC4，成個 BEGIN
    掉進海裏，然後白等 25 s 抹分區 timeout。所以 BEGIN 之前一定要先確認在線。
    """
    t0 = time.time()
    while time.time() - t0 < budget:
        if query_state(ser, rd) is not None:
            return True
        time.sleep(0.4)
    return False


def begin(ser, rd, data: bytes, digest: bytes, chunk: int, fw_ver: str,
          override_timeout: float = None):
    """送 OTA_BEGIN，等 ACK／ERROR／超時。

    回傳 (ok, note)：ok=False 時 note 是給人看的失敗原因。
    """
    timeout = override_timeout if override_timeout else begin_timeout_for(len(data))
    payload = struct.pack("<IH", len(data), chunk) + digest + str_u16(fw_ver)
    print(f"BEGIN : 目標分區要先抹 {len(data) / 1024:.0f} KB"
          f"（估 ≤ {timeout:.0f} s），等 ACK…")
    t0 = time.time()
    ser.write(pkt(CMD_BEGIN, payload))
    f = rd.wait_for({CMD_ACK, CMD_ERROR_RSP}, timeout=timeout)
    dt = time.time() - t0

    if f is None:
        # 回覆可能只是遲到（erase 比估算更慢）：用 STATE 問返實際情況。
        st = query_state(ser, rd)
        if st is not None and (st["writing"] or st["verified"]):
            print(f"BEGIN : ACK 未收到，但裝置已在 {st['target']} writing"
                  f"（等了 {dt:.1f} s）→ 當作已開始，繼續")
            return True, "late"
        return False, f"no reply（等咗 {timeout:.0f}s；state={st}）"

    if f[0] == CMD_ACK:
        offset, written = struct.unpack_from("<II", f[1])
        print(f"BEGIN ok（{dt:.1f} s，offset={offset} written={written}）")
        return True, "ok"

    flags = f[1][:len(ERROR_NAMES)]
    which = [ERROR_NAMES[i] for i, v in enumerate(flags) if v]
    print(f"BEGIN 失敗（{dt:.1f} s）:", ", ".join(which) if which else f[1].hex())
    if flags and flags[0]:      # err_begin_partition_conflict
        print("提示：裝置仍有 OTA session（多半是上次 BEGIN 超時留下的）。"
              "\n      tools/ota.py --port <port> --abort  清掉後再試。")
    return False, "error"


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True)
    ap.add_argument("--addr", type=lambda v: int(v, 0), default=ADDR_BROADCAST,
                    help="目標節點 ADDR（0x…）；經 1-wire 橋轉寄時填 slave 的 cID")
    ap.add_argument("image", nargs="?", help="要推的 app image（--abort 時可省略）")
    ap.add_argument("--chunk", type=int, default=4096)
    ap.add_argument("--window", type=int, default=1,
                    help="同時在途的 WRITE 數（pipelining；1 = 逐個等 ACK）")
    ap.add_argument("--no-apply", action="store_true")
    ap.add_argument("--delay-ms", type=int, default=500)
    ap.add_argument("--abort", action="store_true",
                    help="只送 OTA_ABORT 清掉殘留 session（不讀 image、不寫 flash）")
    ap.add_argument("--ack-retries", type=int, default=6,
                    help="WRITE 冇 ACK 時同一 offset 最多重送幾次（預設 6）")
    ap.add_argument("--restarts", type=int, default=2,
                    help="整個 OTA 最多重開幾次（session 遺失時；預設 2）")
    ap.add_argument("--fw-ver", default=None,
                    help="覆寫 OTA 版本字串；預設讀 image 的 app descriptor（PROJECT_VER）")
    ap.add_argument("--begin-timeout", type=float, default=None,
                    help="覆寫 BEGIN（抹分區）等 ACK 的秒數；預設按 image 大小估。"
                         "抹 flash 期間 CPU 停在 IRAM，慢的板可能要 60–180 s")
    ap.add_argument("--reboot", action="store_true",
                    help="BEGIN 之前先送 REBOOT 等板重開（2026-12-02 實測：某些情況下"
                         "OTA 指令會『完全冇反應但 STATE 照答』，重開就即刻正常）")
    args = ap.parse_args()

    global _ADDR
    _ADDR = args.addr & 0xFFFF

    if not args.abort and not args.image:
        ap.error("需要 image（或者用 --abort）")

    data = b""
    digest = b""
    fw_ver = ""
    if not args.abort:
        data = open(args.image, "rb").read()
        digest = hashlib.sha256(data).digest()
        image_ver = image_app_version(data)
        fw_ver = args.fw_ver or image_ver or ("ota-" + time.strftime("%Y%m%d-%H%M%S"))
        print(f"image : {args.image}  {len(data)} bytes")
        print(f"sha256: {digest.hex()}")
        print(f"version: {fw_ver}" + ("（image app descriptor）" if fw_ver == image_ver and image_ver else ""))

    import serial

    with open_serial(args.port, 115200, timeout=0.01) as ser:
        time.sleep(0.5)
        rd = Reader(ser)

        if args.reboot:
            # 先重開一次：某些情況下 OTA 指令會完全冇反應（STATE 照答 idle），
            # 但同一顆映像重開之後 BEGIN 5.6 s 就過（2026-12-02 實測兩次）。
            print("REBOOT: 先請板重開（等 14 s）…")
            ser.write(pkt(CMD_REBOOT, struct.pack("<I", 0)))
            ser.flush()
            time.sleep(14.0)
            if not wait_alive(ser, rd, 20.0):
                print("REBOOT 後 20 s 都收唔到 STATE → 繼續試")

        if args.abort:
            st = query_state(ser, rd)
            print(f"state : {st}")
            if st is not None and st["idle"]:
                print("已經係 idle，唔需要 ABORT")
                return 0
            if abort_session(ser, rd):
                print("ABORT ok → idle")
                return 0
            print("ABORT 失敗: no reply")
            return 1

        # ── 能力查詢 ──
        ser.write(pkt(0x2210))
        f = rd.wait_for({CMD_CAPS_RSP}, timeout=2.0)
        if f:
            max_chunk, sb, fe, rb, diff = struct.unpack_from("<HBBBB", f[1])
            print(f"caps  : max_chunk={max_chunk} secure_boot={sb} rollback={rb}")
            if args.chunk > max_chunk:
                args.chunk = max_chunk
        else:
            print("caps  : 沒回覆（繼續，用預設 chunk）")

        # ── 開始前先清殘留 session（唔靠人手 --abort，亦唔留污染）──
        if not reset_session(ser, rd):
            print("BEGIN 前清 session 失敗（ABORT／REBOOT 都無效）")
            return 1

        # ── BEGIN（conflict 自動清一次再試）──
        def do_begin() -> bool:
            # 板開完機先送 BEGIN（見 wait_alive 的註解）
            if not wait_alive(ser, rd, 20.0):
                print("BEGIN 前等裝置回應：20 s 都收唔到 STATE")
                return False
            ok, note = begin(ser, rd, data, digest, args.chunk, fw_ver,
                             args.begin_timeout)
            if ok:
                return True
            if note == "error":
                print("BEGIN 失敗 → 自動清 session 再試一次")
                if reset_session(ser, rd) and wait_alive(ser, rd, 20.0):
                    ok, note = begin(ser, rd, data, digest, args.chunk, fw_ver,
                                     args.begin_timeout)
                    if ok:
                        return True
            print("BEGIN 失敗:", note)
            return False

        ack_retries = max(1, int(args.ack_retries))
        restarts = 0
        offset = 0
        ser_ok = True
        while True:
            if offset == 0:
                if not do_begin():
                    return 1
            # ── WRITE：逐 chunk；失 ACK 重送同一 offset；
            #    offset 回聲 > 目前位置 = 之前其實已寫入（ACK 遺失）→ 直接前進。
            t0 = time.time()
            done = False
            while offset < len(data):
                chunk = data[offset:offset + args.chunk]
                clen = len(chunk)
                ser.write(pkt(CMD_WRITE, struct.pack("<I", offset) + chunk))
                f = rd.wait_for({CMD_ACK, CMD_ERROR_RSP}, timeout=10.0)
                ntry = 0
                while True:
                    if f is None:
                        ntry += 1
                        if ntry > ack_retries:
                            print(f"\nWRITE @ {offset} 連續 {ack_retries} 次冇 ACK")
                            ser_ok = False
                            break
                        ser.write(pkt(CMD_WRITE, struct.pack("<I", offset) + chunk))
                        f = rd.wait_for({CMD_ACK, CMD_ERROR_RSP}, timeout=10.0)
                        continue
                    if f[0] == CMD_ACK:
                        ack_off, written = struct.unpack_from("<II", f[1])
                        if ack_off == offset or written >= offset + clen:
                            offset = written if written else offset + clen
                            break
                        # 遲來的舊 ACK：唔可以當前進，繼續等目前 offset 的回覆
                        f = rd.wait_for({CMD_ACK, CMD_ERROR_RSP}, timeout=3.0)
                        continue
                    which, failed, written, _target = parse_ota_error(f[1])
                    if "err_write_offset_mismatch" in which:
                        if written >= offset + clen:
                            offset = written           # 已經寫過（ACK 遺失）
                            break
                        if written == offset:
                            ntry += 1
                            if ntry > ack_retries:
                                print(f"\nWRITE @ {offset} offset_mismatch 重送 {ack_retries} 次")
                                ser_ok = False
                                break
                            ser.write(pkt(CMD_WRITE, struct.pack("<I", offset) + chunk))
                            f = rd.wait_for({CMD_ACK, CMD_ERROR_RSP}, timeout=10.0)
                            continue
                        # written 落後（裝置回到更早位置）：由 written 重推
                        offset = written
                        break
                    print(f"\nWRITE @ {offset} 失敗：{which} failed={failed} written={written}")
                    ser_ok = False
                    break
                if offset >= len(data):
                    done = True
                    break
                if not ser_ok:
                    break
                pct = 100.0 * offset / len(data)
                print(f"\r  {offset}/{len(data)}  {pct:5.1f}%", end="", flush=True)

            if done:
                dt = time.time() - t0
                print(f"\nWRITE ok（{dt:.1f}s，{len(data)/dt/1024:.1f} KB/s）")
                break

            restarts += 1
            if restarts > max(0, int(args.restarts)):
                print(f"\nWRITE 失敗（重開 {restarts-1} 次後）→ ABORT 清 session 再放棄")
                abort_session(ser, rd)
                return 1
            print(f"\n→ 重開整個 OTA（第 {restarts} 次）：清 session、重新 BEGIN")
            if not reset_session(ser, rd):
                return 1
            ser_ok = True
            offset = 0

        # ── END（有重試；session 死了就 ABORT）──
        end_ok = False
        for _try in range(3):
            ser.write(pkt(CMD_END))
            f = rd.wait_for({CMD_STATE_RSP, CMD_ERROR_RSP}, timeout=30.0)
            if f is not None and f[0] == CMD_STATE_RSP:
                print("END ok（驗證通過）")
                end_ok = True
                break
            if f is not None:
                which, failed, written, _target = parse_ota_error(f[1])
                print("END 錯誤:", which, f"written={written}")
                if "err_end_not_writing" in which:
                    abort_session(ser, rd)
                    return 1
            else:
                print("END 冇回覆 → 重試")
            time.sleep(1.0)
        if not end_ok:
            print("END 失敗 → ABORT 清 session")
            abort_session(ser, rd)
            return 1

        if args.no_apply:
            print("--no-apply：不切換開機分區")
            return 0

        # ── APPLY ──
        ser.write(pkt(CMD_APPLY, struct.pack("<BI", 0, args.delay_ms)))
        rd.wait_for({CMD_STATE_RSP}, timeout=3.0)
        print("APPLY 已送出，板子重啟中…")
        ser.close()

    time.sleep(args.delay_ms / 1000.0 + 2.0)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
