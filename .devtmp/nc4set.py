"""經 WebMaster /api/cmd 送 NC4 STATUS_SET（0x1103）JSON，印回覆。

    python .devtmp/nc4set.py '{"wifi":{"cred":{"list":1}}}'
"""
import json
import sys
import urllib.request

BASE = "http://127.0.0.1:8011"


def str_u16(s: str) -> bytes:
    b = s.encode("utf-8")
    return len(b).to_bytes(2, "little") + b


def post(path: str, body: dict) -> dict:
    req = urllib.request.Request(
        BASE + path,
        data=json.dumps(body).encode(),
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.loads(r.read().decode("utf-8"))


def main() -> int:
    js = sys.argv[1] if len(sys.argv) > 1 else '{"wifi":{"cred":{"list":1}}}'
    payload = str_u16(js) + b"\x00"
    try:
        out = post("/api/cmd", {"cmd": "0x1103", "payload_hex": payload.hex(),
                                "expect": ["0x1104"], "timeout": 8})
    except Exception as e:  # noqa: BLE001
        print("ERR", e)
        return 1
    print("cmd:", out.get("cmd"))
    raw = bytes.fromhex(out.get("hex") or "")
    if raw:
        ok = raw[0]
        n = int.from_bytes(raw[1:3], "little")
        msg = raw[3:3 + n].decode("utf-8", "replace")
        print("ok:", ok)
        print("msg:", msg)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
