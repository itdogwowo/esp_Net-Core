"""`/api/format` 同 `formatting.py` 的測試。

格式化係「server 係唯一真相」：UI 按格式化 → 打呢個 API → 改編輯器內容。
所以三件事要鎖住：正確輸出、壞 JSON 唔改內容（帶行／欄）、非 JSON 拒絕。
"""
import json

import formatting
import pytest
from fastapi.testclient import TestClient

from server import create_app


def test_format_json_basic():
    # 最內層（全部都係 scalar）→ 成員擠同一行（用家 2026-12-08 定案）
    r = formatting.format_text("/config/system.json", '{"b":2,"a":1}')
    assert r["changed"] is True
    assert r["text"] == '{\n  "b": 2,"a": 1\n}\n'
    assert r["bytes_out"] > r["bytes_in"]


def test_format_leaf_object_one_line():
    """用家提供的例子：tasks 裡面每個 task 一行，scalar array 冇空格。"""
    src = '{"tasks":[{"name":"display","level":4,"affinity":[0,1],"prio":5}]}'
    r = formatting.format_text("/config/tasks.json", src)
    assert r["text"] == (
        '{\n'
        '  "tasks": [\n'
        '    {\n'
        '      "name": "display","level": 4,"affinity": [0,1],"prio": 5\n'
        '    }\n'
        '  ]\n'
        '}\n'
    )


def test_format_nested_object_recurses_to_innermost():
    src = '{"a":{"b":1,"c":{"d":2,"e":3}}}'
    r = formatting.format_text("/config/x.json", src)
    assert r["text"] == (
        '{\n'
        '  "a": {\n'
        '    "b": 1,\n'
        '    "c": {\n'
        '      "d": 2,"e": 3\n'
        '    }\n'
        '  }\n'
        '}\n'
    )


def test_format_leaf_fits_under_limit_compacts():
    """典型 STATUS sys（13 欄、約 198 字）仍然壓成一行——用家要的「最內層一行過」。"""
    sys_obj = {"chip": "esp32s3", "fw": "137872b-dirty", "app": "b6a50eb8", "heap": 36723,
               "up_s": 1191, "idf": "v6.1.1", "cid": 38960, "ndec": 1,
               "h_int": 36723, "h_dma": 28935, "h_ps": 8195204, "rep_ps": 1, "rst": 3}
    out = formatting.dump_json({"sys": sys_obj})
    lines = out.split("\n")
    assert len(lines) == 5, out            # { / "sys": { / 成員一行 / } / }
    assert '"chip": "esp32s3","fw": "137872b-dirty"' in out


def test_format_long_leaf_stays_multiline():
    """一行過長（> INLINE_MAX）就唔壓，寧願多行。"""
    value = {"a": "x" * 150, "b": "y" * 150}     # 約 320 字 > 240
    out = formatting.dump_json(value)
    assert out.count("\n") == 3, out
    # 短 array（scalar）照壓
    assert formatting.dump_json({"a": 1, "b": [1, 2]}) == '{\n  "a": 1,"b": [1,2]\n}'



def test_format_json_already_standard_is_noop():
    src = '{\n  "a": 1\n}\n'
    r = formatting.format_text("/config/x.json", src)
    assert r["changed"] is False
    assert r["text"] == src


def test_format_json_sort_keys():
    r = formatting.format_text("/config/x.json", '{"b":2,"a":1}', sort_keys=True)
    assert r["text"].index('"a"') < r["text"].index('"b"')


def test_format_json_utf8_not_escaped():
    r = formatting.format_text("/config/x.json", '{"名":"值"}')
    assert "名" in r["text"] and "\\u" not in r["text"]


def test_format_rejects_bad_json_with_position():
    with pytest.raises(formatting.FormatError) as ei:
        formatting.format_text("/config/x.json", '{\n  "a": }')
    err = ei.value
    assert err.line == 2
    assert err.col >= 1
    assert str(err)


def test_format_rejects_non_json_path():
    with pytest.raises(formatting.FormatError):
        formatting.format_text("/config/x.txt", "hello")


def test_format_rejects_oversized():
    big = '{"a":"' + "x" * formatting.MAX_INPUT + '"}'
    with pytest.raises(formatting.FormatError):
        formatting.format_text("/config/x.json", big)


def test_format_api_ok(workdir):
    app = create_app(sim_root=workdir / "fs")
    with TestClient(app) as c:
        r = c.post("/api/format", json={"path": "/config/x.json",
                                        "text": '{"a":1}'})
        assert r.status_code == 200, r.text
        body = r.json()
        assert body["ok"] is True
        assert body["data"]["text"] == '{\n  "a": 1\n}\n'


def test_format_api_bad_json_is_200_with_detail(workdir):
    app = create_app(sim_root=workdir / "fs2")
    with TestClient(app) as c:
        r = c.post("/api/format", json={"path": "/config/x.json", "text": '{"a":}'})
        assert r.status_code == 200
        body = r.json()
        assert body["ok"] is False
        assert body["detail"]["line"] == 1
        # 唔可以回半成品文字：UI 一改就毀資料
        assert "text" not in body


def test_format_api_requires_text(workdir):
    app = create_app(sim_root=workdir / "fs3")
    with TestClient(app) as c:
        assert c.post("/api/format", json={"path": "/config/x.json"}).status_code == 400
