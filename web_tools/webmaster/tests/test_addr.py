import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import server  # noqa: E402
from link import LinkError  # noqa: E402


class _FakeLink:
    """夠 _identify_addr 用的假 link：記錄送咗乜，回固定 frame／raise。"""

    addr = 0xFFFF

    def __init__(self, rsp: bytes | None = None, err: Exception | None = None):
        self.rsp = rsp
        self.err = err
        self.sent: tuple[int, bytes] | None = None

    def request(self, cmd, payload=b"", expect=None, timeout=3.0):
        self.sent = (cmd, payload)
        if self.err is not None:
            raise self.err
        return 0x100E, self.rsp


def test_identify_learns_cid_little_endian():
    rsp = bytes([1, 0x68, 0x38, 2, 0, 0, 0, 0, 0, 0])
    f = _FakeLink(rsp)
    assert server._identify_addr(f) == 0x3868
    assert f.sent is not None and f.sent[0] == 0x100D
    # 廣播 handshake：reply_cid 一定要係 FF（唔係就收唔到回覆）
    assert f.sent[1][1:3] == b"\xff\xff"


def test_identify_broadcast_reply_is_ignored():
    f = _FakeLink(bytes([1, 0xFF, 0xFF, 2]))
    assert server._identify_addr(f) is None


def test_identify_timeout_keeps_broadcast():
    f = _FakeLink(err=LinkError("timeout"))
    assert server._identify_addr(f) is None


def test_identify_short_reply_is_ignored():
    f = _FakeLink(bytes([1, 0x68]))
    assert server._identify_addr(f) is None
