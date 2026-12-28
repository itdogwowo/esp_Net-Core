"""project.json 的 tft／lvgl／player／pixel／wifi 開關 → builder flags。

builder 需要每次明確傳 -DNC_TFT／-DNC_LVGL／-DNC_PLAYER（CMake cache 會記舊值）；
舊 project.json 只有 display 時要 map 做 tft+lvgl。
"""
import json
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
if str(REPO) not in sys.path:
    sys.path.insert(0, str(REPO))

from tools.ncbuild import builder, env  # noqa: E402


def _port(workdir, meta: dict):
    hw = workdir / "ports" / "hardware" / "S3" / "Board-A"
    pj = workdir / "ports" / "project" / "S3" / "Board-A"
    (hw / "board.json").parent.mkdir(parents=True, exist_ok=True)
    (hw / "board.json").write_text(json.dumps({"name": "Board-A", "chip": "esp32s3"}),
                                   encoding="utf-8")
    pj.mkdir(parents=True, exist_ok=True)
    (pj / "project.json").write_text(json.dumps({"name": "Board-A", **meta}),
                                     encoding="utf-8")
    return env.Port(hw=hw, pj=pj, board={"name": "Board-A", "chip": "esp32s3"},
                    chip="esp32s3")


def test_project_flags_new_keys(workdir):
    port = _port(workdir, {"tft": True, "lvgl": False, "player": True,
                           "pixel": True, "wifi": False})
    flags = builder._project_flags(port)
    assert flags == {"tft": True, "lvgl": False, "player": True,
                     "pixel": True, "wifi": False}


def test_project_flags_legacy_display_maps_tft_and_lvgl(workdir):
    port = _port(workdir, {"display": True, "pixel": False, "wifi": True})
    flags = builder._project_flags(port)
    assert flags["tft"] is True and flags["lvgl"] is True and flags["player"] is False
    # 有新 key 就唔再用 legacy display（唔可以偷偷變 true）
    port2 = _port(workdir / "b", {"display": True, "tft": False, "lvgl": False,
                                  "player": False})
    flags2 = builder._project_flags(port2)
    assert flags2["tft"] is False and flags2["lvgl"] is False


def test_builder_args_pass_new_cmake_gates(workdir, monkeypatch):
    port = _port(workdir, {"tft": True, "lvgl": True, "player": False,
                           "pixel": False, "wifi": True})
    build = workdir / "build"
    monkeypatch.setattr(builder.env, "project_ver", lambda: "test-ver")
    args = builder._idf_args(port, build, minimal=False, tests=False)
    assert "-DNC_TFT=ON" in args
    assert "-DNC_LVGL=ON" in args
    assert "-DNC_PLAYER=OFF" in args
    assert not any(a.startswith("-DNC_DISPLAY") for a in args)
    assert "-DNC_ENABLE_TESTS=OFF" in args


def test_builder_detects_tft_lvgl_player_flag_change_for_fresh(workdir):
    """project_flags marker 改變 → 下次 build 要 fresh（避免 CMake cache／sdkconfig 沿用）。"""
    port = _port(workdir, {"tft": True, "lvgl": False, "player": False})
    build = workdir / "build"
    builder._write_flags_marker(build, builder._project_flags(port))
    assert builder._read_flags_marker(build) == {
        "tft": True, "lvgl": False, "player": False}
    port2 = _port(workdir, {"tft": True, "lvgl": True, "player": False})
    prev = builder._read_flags_marker(build)
    flags = builder._project_flags(port2)
    assert bool(prev["lvgl"]) != bool(flags["lvgl"])
