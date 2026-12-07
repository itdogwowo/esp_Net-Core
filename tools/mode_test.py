#!/usr/bin/env python3
"""模式流程測試（JSON → 倒數發送 → 緩衝上傳 → 指令取回）。

用法（預設經 WebMaster API，板子要連住 8011）：

    python3 tools/mode_test.py --base http://127.0.0.1:8011 status
    python3 tools/mode_test.py --base http://127.0.0.1:8011 clean
    python3 tools/mode_test.py --base http://127.0.0.1:8011 json   --id 3 --name demo
    python3 tools/mode_test.py --base http://127.0.0.1:8011 set    --id 3 --delay-ms 3000
    python3 tools/mode_test.py --base http://127.0.0.1:8011 buffer --id 4 --name demo2
    python3 tools/mode_test.py --base http://127.0.0.1:8011 fetch
    python3 tools/mode_test.py --base http://127.0.0.1:8011 all

每一步印 PASS／SKIP／FAIL 同證據。SKIP = 目標板冇 pixel（0x3103／0xF06F 冇 handler），
唔當失敗 —— 換一塊有 pixel 的板（Matrix／Show）就會真跑。

模式檔案格式（firmware 掃 /data/pixel/modes/*.json）：
    {"version":1,"id":3,"name":"demo","index":3,
     "play_loop":-1,"maxF":0,"mapping":"matrix","white":0,
     "map":[{"group":"matrix.full","effect":"breathe","write":"rgb"}]}
"""

from __future__ import annotations

import argparse
import json
import sys
import time
import urllib.parse
import urllib.request

# ── 協定常數（同 firmware 一致）────────────────────────────────
CMD_MODE_LIST = 0x3101
RSP_MODE_LIST = 0x3102
CMD_MODE_GET = 0x3103
RSP_MODE_GET = 0x3104
CMD_MODE_SET = 0x3105
CMD_MODE_DETAIL = 0x3107
RSP_MODE_DETAIL = 0x3108
CMD_RELOAD = 0xF06F
RSP_RELOAD = 0xF070

MODE_TYPE_LED = 1


class Api:
    def __init__(self, base: str):
        self.base = base.rstrip("/")

    def _get(self, path: str, timeout: float = 8.0) -> bytes:
        with urllib.request.urlopen(self.base + path, timeout=timeout) as r:
            return r.read()

    def status_cfg(self) -> dict:
        try:
            d = json.loads(self._get("/api/status?keys=cfg"))
        except Exception:
            return {}
        return d.get("data") or {}

    def cmd(self, cmd: int, payload: bytes = b"", expect=None,
            timeout: float = 6.0) -> tuple[int | None, bytes]:
        body = {
            "cmd": f"0x{cmd:04X}",
            "payload_hex": payload.hex(),
            "expect": [f"0x{x:04X}" for x in (expect or [])] or None,
            "timeout": timeout,
        }
        req = urllib.request.Request(
            self.base + "/api/cmd",
            data=json.dumps(body).encode(),
            headers={"Content-Type": "application/json"},
            method="POST",
        )
        try:
            with urllib.request.urlopen(req, timeout=timeout + 8) as r:
                d = json.loads(r.read())
        except Exception as e:
            return None, str(e).encode()
        if not d.get("ok"):
            return None, str(d.get("detail", "")).encode()
        return int(str(d["cmd"]), 16), bytes.fromhex(d.get("hex", ""))

    def put(self, path: str, data: bytes) -> dict:
        req = urllib.request.Request(
            self.base + "/api/file?path=" + urllib.parse.quote(path),
            data=data, method="PUT",
        )
        with urllib.request.urlopen(req, timeout=20) as r:
            return json.loads(r.read())


def show(step: str, verdict: str, detail: str = ""):
    print(f"[{verdict:4s}] {step}{('：' + detail) if detail else ''}")


def mode_list(api: Api, mtype: int = 0) -> list[int] | None:
    cmd, rsp = api.cmd(CMD_MODE_LIST, bytes([mtype]), [RSP_MODE_LIST])
    if cmd != RSP_MODE_LIST or len(rsp) < 2:
        return None
    n = rsp[1]
    ids = []
    for i in range(n):
        off = 2 + i * 2
        if off + 2 > len(rsp):
            break
        ids.append(rsp[off] | (rsp[off + 1] << 8))
    return ids


def mode_detail(api: Api, mid: int) -> str | None:
    mtype = (mid >> 8) & 0xFF or MODE_TYPE_LED
    cmd, rsp = api.cmd(CMD_MODE_DETAIL, bytes([mtype, mid & 0xFF]),
                       [RSP_MODE_DETAIL])
    if cmd != RSP_MODE_DETAIL or len(rsp) < 10:
        return None
    n = rsp[8] | (rsp[9] << 8)
    return rsp[10:10 + n].decode("utf-8", "replace")


def mode_get(api: Api) -> tuple[int, int, int] | None:
    """回 (mode_id, elapsed_ms, running)；冇 handler 回 None。"""
    cmd, rsp = api.cmd(CMD_MODE_GET, b"", [RSP_MODE_GET])
    if cmd != RSP_MODE_GET or len(rsp) < 11:
        return None
    elapsed = int.from_bytes(rsp[2:6], "little")
    return rsp[1], elapsed, rsp[10]


def mode_json(mid: int, name: str, effect: str = "breathe") -> bytes:
    doc = {
        "version": 1, "id": mid, "name": name, "index": mid,
        "play_loop": -1, "maxF": 0, "mapping": "matrix", "white": 0,
        "map": [{"group": "matrix.full", "effect": effect, "write": "rgb"}],
    }
    return (json.dumps(doc, ensure_ascii=False, indent=2) + "\n").encode()


def reload(api: Api) -> bool:
    cmd, _ = api.cmd(CMD_RELOAD, b"", [RSP_RELOAD], timeout=3.0)
    return cmd == RSP_RELOAD


# ── 步驟 ──────────────────────────────────────────────────────
def step_status(api: Api) -> bool:
    cfg = api.status_cfg()
    modes = cfg.get("modes") or {}
    show("status", "INFO", f"modes.source={modes.get('src')} n={modes.get('n')} "
                          f"run={((cfg.get('act') or {}).get('run'))}")
    ids = mode_list(api)
    if ids is None:
        show("0x3101 模式清單", "FAIL", "冇回覆（firmware 舊／handler 未註冊）")
        return False
    show("0x3101 模式清單", "PASS", f"{len(ids)} 筆 {[hex(i) for i in ids]}")
    return True


def step_clean(api: Api) -> bool:
    """乾淨底：模式清單必須 0 筆（唔會刪檔案，只係確認）。"""
    ids = mode_list(api)
    if ids is None:
        show("乾淨底", "FAIL", "0x3101 冇回覆")
        return False
    if ids:
        show("乾淨底", "FAIL", f"預期 0 筆，實際 {len(ids)} 筆（先清 /pixel/modes）")
        return False
    show("乾淨底", "PASS", "0 筆模式")
    return True


def step_json(api: Api, mid: int, name: str) -> bool:
    """① JSON 文件建立模式 → reload → 清單見到 + detail 有名。"""
    path = f"/pixel/modes/{name}.json"
    try:
        r = api.put(path, mode_json(mid, name))
    except Exception as e:
        show("上傳 JSON 模式", "FAIL", f"{path}: {e}")
        return False
    show("上傳 JSON 模式", "PASS", f"{path} {r.get('size')} B")

    if not reload(api):
        show("reload（0xF06F）", "SKIP", "目標板冇 pixel（冇 content 任務）")
        return False
    show("reload（0xF06F）", "PASS", "已排隊")
    for _ in range(8):
        time.sleep(0.5)
        ids = mode_list(api) or []
        if mid in [i & 0xFF for i in ids]:
            break
    ids = mode_list(api) or []
    if mid in [i & 0xFF for i in ids]:
        show("清單見到新模式", "PASS", f"{[hex(i) for i in ids]}")
    else:
        show("清單見到新模式", "FAIL", f"清單 {[hex(i) for i in ids]}")
        return False
    detail = mode_detail(api, (MODE_TYPE_LED << 8) | mid)
    show("0x3107 取細節", "PASS" if detail == name else "FAIL",
         f"name={detail!r}")
    return detail == name


def step_set(api: Api, mid: int, delay_ms: int, brightness: int = 200) -> bool:
    """② 倒數發送：0x3105 delay → 之前 running=0／之後 mode 生效。"""
    before = mode_get(api)
    if before is None:
        show("0x3103 讀當前模式", "SKIP", "目標板冇 pixel（MODE_GET 冇 handler）")
        return False
    show("0x3103（送之前）", "INFO", f"id={before[0]} elapsed={before[1]} run={before[2]}")

    payload = bytes([MODE_TYPE_LED, mid & 0xFF,
                     delay_ms & 0xFF, (delay_ms >> 8) & 0xFF, brightness])
    cmd, _ = api.cmd(CMD_MODE_SET, payload, [], timeout=3.0)
    # MODE_SET 冇 ACK（mp 語義）—— timeout 係正常；用 0x3103 驗結果。
    show("0x3105 MODE_SET", "INFO", f"type=1 id={mid} delay={delay_ms}ms bright={brightness}")

    got = mode_get(api)
    if got is None:
        show("倒數期間 0x3103", "SKIP", "MODE_GET 冇回覆")
        return False
    show("倒數期間 0x3103", "INFO", f"id={got[0]} elapsed={got[1]} run={got[2]}")
    if got[0] == mid & 0xFF and got[2] == 0:
        show("倒數未到（run=0）", "PASS", f"delay={delay_ms}ms")
    else:
        show("倒數未到（run=0）", "WARN", f"id={got[0]} run={got[2]}（可能 delay 太短）")

    time.sleep(delay_ms / 1000.0 + 0.3)
    after = mode_get(api)
    if after is None:
        show("倒數後 0x3103", "FAIL", "冇回覆")
        return False
    show("倒數後 0x3103", "PASS" if after[2] == 1 else "FAIL",
         f"id={after[0]} elapsed={after[1]} run={after[2]}")
    return after[2] == 1 and after[0] == (mid & 0xFF)


def step_buffer(api: Api, mid: int, name: str) -> bool:
    """③ 緩衝文件輸入：raw FILE_BEGIN/CHUNK/END（唔經 API 的方便方法）。"""
    data = mode_json(mid, name, effect="breathe")
    r = api.put(f"/pixel/modes/{name}.json", data)   # PUT 內部就是 FILE 三連
    show("緩衝上傳", "PASS" if r.get("size") == len(data) else "FAIL",
         f"/pixel/modes/{name}.json {r.get('size')} B")
    if not reload(api):
        show("reload", "SKIP", "冇 pixel")
        return False
    for _ in range(8):
        time.sleep(0.5)
        ids = [i & 0xFF for i in (mode_list(api) or [])]
        if mid in ids:
            break
    ids = [i & 0xFF for i in (mode_list(api) or [])]
    ok = mid in ids
    show("清單見到緩衝上傳的模式", "PASS" if ok else "FAIL", f"{ids}")
    return ok


def step_fetch(api: Api) -> bool:
    """④ 指令取回：0x3101 全清單 + 逐筆 0x3107 名。"""
    ids = mode_list(api)
    if ids is None:
        show("0x3101", "FAIL", "冇回覆")
        return False
    show("0x3101", "PASS", f"{len(ids)} 筆 {[hex(i) for i in ids]}")
    ok = True
    for mid in ids:
        name = mode_detail(api, mid)
        if name is None:
            show(f"0x3107 {mid:#06x}", "FAIL", "冇回覆")
            ok = False
        else:
            show(f"0x3107 {mid:#06x}", "PASS", f"name={name!r}")
    return ok


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", default="http://127.0.0.1:8011")
    ap.add_argument("stage", choices=["status", "clean", "json", "set",
                                      "buffer", "fetch", "all"])
    ap.add_argument("--id", type=int, default=3)
    ap.add_argument("--name", default="demo")
    ap.add_argument("--delay-ms", type=int, default=3000)
    args = ap.parse_args()

    api = Api(args.base)
    if args.stage == "status":
        return 0 if step_status(api) else 1
    if args.stage == "clean":
        return 0 if step_clean(api) else 1
    if args.stage == "json":
        return 0 if step_json(api, args.id, args.name) else 1
    if args.stage == "set":
        return 0 if step_set(api, args.id, args.delay_ms) else 1
    if args.stage == "buffer":
        return 0 if step_buffer(api, args.id + 1, args.name + "2") else 1
    if args.stage == "fetch":
        return 0 if step_fetch(api) else 1

    # all
    ok = step_status(api) and step_clean(api)
    ok = step_json(api, args.id, args.name) and ok
    ok = step_set(api, args.id, args.delay_ms) and ok
    ok = step_buffer(api, args.id + 1, args.name + "2") and ok
    ok = step_fetch(api) and ok
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
