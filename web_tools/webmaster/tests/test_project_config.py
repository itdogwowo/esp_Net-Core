"""Project data/config 結構化驗證（tasks／network WiFi／hardware GPIO）。

規則對齊 firmware parser；WebMaster 只寫 catalog 副本，呢度用純 Python + fake catalog
驗證，唔會掂主程式 ports/。
"""
import json

import pytest

import project_config as pc
import web_catalog


def _tasks():
    return {
        "version": 1,
        "_comment": ["keep"],
        "tasks": [
            {"name": "render_task", "level": 4, "affinity": [0, 1], "prio": 6, "watchdog": False},
            {"name": "lvgl_task", "level": 4, "affinity": [1, 0], "prio": 5, "watchdog": False},
            {"name": "pixel_encode_task", "level": -2, "affinity": [0, 1], "prio": 6, "watchdog": False},
            {"name": "pixel_paint_task", "level": -2, "affinity": [0, 1], "prio": 5, "watchdog": False},
            {"name": "pixel_effect_task", "level": -2, "affinity": [1, 0], "prio": 5, "watchdog": False},
            {"name": "trigger_task", "level": 2, "affinity": [1, 0], "prio": 6, "watchdog": False},
            {"name": "schedule_task", "level": -2, "affinity": [0, 0], "prio": 6, "watchdog": False},
            {"name": "player_task", "level": 4, "affinity": [0, 1], "prio": 5, "watchdog": False},
            {"name": "player_read_task", "level": 4, "affinity": [0, 1], "prio": 5, "watchdog": False},
            {"name": "player_decode_task", "level": 4, "affinity": [0, 1], "prio": 5, "watchdog": False},
            {"name": "player_mix_task", "level": 4, "affinity": [0, 1], "prio": 5, "watchdog": False},
        ],
    }


def _network():
    return {
        "version": 1,
        "_comment": ["keep"],
        "wifi": {"enable": 0, "ssid": "", "ssid_pw": "", "timeout_s": 60, "mode": "sta"},
    }


def _hardware():
    return {
        "version": 1,
        "_comment": ["keep"],
        "ETH": {"enable": 0, "GPIO": {"mdc": -1, "mdio": -1, "ref_clk": -1, "spi": -1}},
        "PIN": {"enable": 0, "list": [{"GPIO": None, "label": "btn", "mode": "IN"}]},
        "SPI": {"enable": 0, "list": [
            {"baudrate": 80000000, "GPIO": {"sck": -1, "mosi": -1, "miso": -1, "data": []}}
        ]},
        "I2C": {"enable": 1, "list": [{"freq": 400000, "GPIO": {"scl": 12, "sda": 11}}]},
        "I80": {"enable": 0, "list": [{"data": [], "wr": -1, "dc": -1, "cs": -1}]},
        "ENC": {"enable": 0, "list": [{"GPIO": {"a": None, "b": None}}]},
        "RMT": {"enable": 0, "list": [{"gpio": -1, "mode": "tx"}]},
        "USB": {"enable": 0, "list": []},
    }


# ── tasks.json ────────────────────────────────────────────────

def test_tasks_accepts_valid_and_warns_missing_standard():
    d = _tasks()
    assert pc.validate_tasks(d) == []
    d["tasks"] = d["tasks"][:2]
    warns = pc.validate_tasks(d)
    assert any("未列標準 task" in w and "pixel_encode_task" in w for w in warns)
    d["tasks"] = [{"name": "some_runtime_task", "level": 1}]
    warns = pc.validate_tasks(d)
    assert any("非標準 task 名" in w for w in warns)


@pytest.mark.parametrize("task,bad", [
    ({"name": "x", "level": 8}, "level"),
    ({"name": "x", "level": -3}, "level"),
    ({"name": "x", "prio": 0}, "prio"),
    ({"name": "x", "prio": 7}, "prio"),
    ({"name": "x", "watchdog": "yes"}, "watchdog"),
    ({"name": "x", "affinity": [1, 1]}, "affinity"),
    ({"name": "x", "affinity": [0]}, "affinity"),
    ({"name": "x", "affinity": [0, 2]}, "affinity"),
])
def test_tasks_rejects_bad_values(task, bad):
    d = _tasks()
    d["tasks"].append(task)
    with pytest.raises(ValueError) as e:
        pc.validate_tasks(d)
    assert bad in str(e.value)


def test_tasks_rejects_duplicate_long_and_too_many():
    d = _tasks()
    d["tasks"].append({"name": "render_task", "level": 4})
    with pytest.raises(ValueError, match="重複"):
        pc.validate_tasks(d)
    d = _tasks()
    d["tasks"].append({"name": "a" * 24, "level": 1})
    with pytest.raises(ValueError, match="name"):
        pc.validate_tasks(d)
    d = _tasks()
    d["tasks"] = [{"name": f"t{i}", "level": 1} for i in range(21)]
    with pytest.raises(ValueError, match="最多 20"):
        pc.validate_tasks(d)
    with pytest.raises(ValueError, match="version"):
        pc.validate_tasks({**_tasks(), "version": 2})
    with pytest.raises(ValueError, match="version"):
        pc.validate_tasks({**_tasks(), "version": None})     # 顯式 null → firmware bad_version
    with pytest.raises(ValueError, match="tasks 要係 array"):
        pc.validate_tasks({**_tasks(), "tasks": {}})


def test_tasks_warns_missing_level_and_affinity():
    d = _tasks()
    d["tasks"].append({"name": "custom_task"})
    warns = pc.validate_tasks(d)
    assert any("缺 level" in w and "custom_task" in w for w in warns)
    assert any("缺 affinity" in w and "custom_task" in w for w in warns)
    assert any("非標準 task 名" in w for w in warns)


def test_tasks_project_flag_two_layer_warnings():
    """lvgl／player 係 project flag＋tasks.json level 兩層閘：互相唔一致要提醒。"""
    d = _tasks()
    off_flags = {"tft": False, "lvgl": False, "player": False}
    warns = pc.validate_project_config(pc.TASKS_PATH, d, project_json=off_flags)
    assert any("lvgl=false" in w for w in warns)
    assert any("player=false" in w for w in warns)
    on_flags = {"tft": True, "lvgl": True, "player": True}
    assert pc.validate_project_config(pc.TASKS_PATH, d, project_json=on_flags) == []
    # lvgl=true 但 lvgl_task level=-2；player=true 但 player tasks 全部 -2
    off_tasks = _tasks()
    for t in off_tasks["tasks"]:
        if t["name"] == "lvgl_task" or t["name"].startswith("player"):
            t["level"] = -2
    warns = pc.validate_project_config(pc.TASKS_PATH, off_tasks, project_json=on_flags)
    assert any("lvgl_task level=-2" in w for w in warns)
    assert any("player tasks 全部 level=-2" in w for w in warns)
    # 舊 project.json display=true 當 lvgl=true（player 另外旗）
    legacy = {"display": True, "player": True}
    assert pc.validate_project_config(pc.TASKS_PATH, d, project_json=legacy) == []
    warns = pc.validate_project_config(pc.TASKS_PATH, off_tasks, project_json=legacy)
    assert any("lvgl_task level=-2" in w for w in warns)


# ── network.json ──────────────────────────────────────────────

def test_network_wifi_valid_and_build_flag_warning():
    d = _network()
    d["wifi"].update({"enable": 1, "ssid": "lab-ap", "ssid_pw": "secret123",
                      "timeout_s": 30, "mode": "sta"})
    # project.json wifi=false → 提醒唔會編入
    warns = pc.validate_network(d, {"wifi": False})
    assert any("project.json wifi=false" in w for w in warns)
    assert pc.validate_network(d, {"wifi": True}) == []
    # bool enable 都收；ap 短密碼提醒
    d["wifi"]["enable"] = True
    d["wifi"]["mode"] = "ap"
    d["wifi"]["ssid_pw"] = "1234"
    warns = pc.validate_network(d, {"wifi": True})
    assert any("開放熱點" in w for w in warns)


@pytest.mark.parametrize("mutate,bad", [
    (lambda w: w.update({"enable": 2}), "enable"),
    (lambda w: w.update({"mode": "apsta"}), "mode"),
    (lambda w: w.update({"timeout_s": 0}), "timeout_s"),
    (lambda w: w.update({"timeout_s": 601}), "timeout_s"),
    (lambda w: w.update({"ssid": "x" * 33}), "ssid"),
    (lambda w: w.update({"ssid_pw": "x" * 65}), "ssid_pw"),
    (lambda w: w.update({"credentials": [{"ssid": "x" * 33, "pw": "p"}]}), "credentials"),
])
def test_network_rejects_bad_wifi_fields(mutate, bad):
    d = _network()
    mutate(d["wifi"])
    with pytest.raises(ValueError) as e:
        pc.validate_network(d, {"wifi": False})
    assert bad in str(e.value)


def test_network_preserves_other_fields_and_credentials():
    d = _network()
    d["hostname"] = "board-1"
    d["wifi"]["credentials"] = [{"ssid": "a", "pw": "12345678"}]
    assert pc.validate_network(d, {"wifi": True}) == []
    assert d["hostname"] == "board-1"


def test_network_ap_limits_bool_enable_and_credentials_warnings():
    d = _network()
    d["wifi"].update({"enable": True, "mode": "ap", "ssid": "a" * 32,
                      "ssid_pw": "12345678", "timeout_s": 60})
    # AP：ssid 最多 31 bytes；bool enable 要提醒；AP 唔用 credentials 亦唔會 off_no_cred
    with pytest.raises(ValueError, match="31 bytes"):
        pc.validate_network(d, {"wifi": True})
    d["wifi"]["ssid"] = "a" * 31
    warns = pc.validate_network(d, {"wifi": True})
    assert any("bool true" in w for w in warns)
    assert not any("off_no_cred" in w for w in warns)
    # AP 密碼用 bytes 計：3 個中文字 9 bytes 唔算短；1 個中文字 3 bytes 會變開放
    d["wifi"]["ssid_pw"] = "密碼"          # 2 字 = 6 bytes → 開放提醒
    warns = pc.validate_network(d, {"wifi": True})
    assert any("開放熱點" in w for w in warns)
    d["wifi"]["ssid_pw"] = "密碼碼"        # 3 字 = 9 bytes → OK
    assert not any("開放熱點" in w for w in pc.validate_network(d, {"wifi": True}))
    # credentials > 10 組／缺 key → warning（唔 raise，raw 檔都寫得入）
    d["wifi"]["credentials"] = [{"ssid": f"ap{i}", "pw": "12345678"} for i in range(11)]
    warns = pc.validate_network(d, {"wifi": True})
    assert any("多過 10 組" in w for w in warns)
    d["wifi"]["credentials"].append({"ssid": "", "pw": "x"})
    warns = pc.validate_network(d, {"wifi": True})
    assert any("靜默略過" in w for w in warns)


# ── hardware.json ─────────────────────────────────────────────

def test_hardware_valid_baseline_and_gpio_ranges():
    d = _hardware()
    assert pc.validate_hardware(d) == []
    d["I2C"]["list"][0]["GPIO"] = {"scl": 54, "sda": 0}
    assert pc.validate_hardware(d) == []
    d["I2C"]["list"][0]["GPIO"] = {"scl": 55, "sda": 0}
    with pytest.raises(ValueError, match="0..54|-1..54"):
        pc.validate_hardware(d)
    d = _hardware()
    d["I2C"]["list"][0]["GPIO"] = {"scl": True, "sda": 0}
    with pytest.raises(ValueError):
        pc.validate_hardware(d)


def test_hardware_eth_and_sdio_strict_int_pins():
    d = _hardware()
    d["ETH"]["GPIO"]["mdc"] = None
    with pytest.raises(ValueError, match="null"):
        pc.validate_hardware(d)
    d = _hardware()
    d["ETH"]["GPIO"]["spi"] = 0      # SPI list index，唔係 pin
    pc.validate_hardware(d)
    assert "ETH.GPIO.spi" not in [
        ".".join(str(x) for x in f["path"]) for f in pc._collect_hw_pins(d)]
    d["ETH"]["GPIO"]["spi"] = 9      # SPI index 上限 8
    with pytest.raises(ValueError, match="ETH.GPIO.spi"):
        pc.validate_hardware(d)


def test_hardware_arrays_sparse_and_limits():
    d = _hardware()
    d["SDIO"] = {"enable": 0, "list": [
        {"width": 4, "GPIO": {"sck": -1, "cmd": -1, "data": [-1, -1, -1, -1]}}
    ]}
    assert pc.validate_hardware(d) == []
    d["SDIO"]["list"][0]["GPIO"]["data"] = [-1, -1, -1, -1, -1]
    with pytest.raises(ValueError, match="最多 4"):
        pc.validate_hardware(d)
    d = _hardware()
    d["SPI"]["list"][0]["GPIO"]["data"] = [1] * 9
    with pytest.raises(ValueError, match="最多 8"):
        pc.validate_hardware(d)
    d = _hardware()
    d["I80"] = {"enable": 0, "list": [{"data": [-1, 14], "wr": -1, "dc": -1, "cs": -1}]}
    assert pc.validate_hardware(d) == []
    d["I80"]["list"][0]["data"] = [55]
    with pytest.raises(ValueError):
        pc.validate_hardware(d)
    d["I80"]["list"][0]["data"] = [1] * 17
    with pytest.raises(ValueError, match="最多 16"):
        pc.validate_hardware(d)


def test_hardware_chip_aware_gpio_max():
    d = _hardware()
    d["I2C"]["list"][0]["GPIO"] = {"scl": 49, "sda": 11}
    pc.validate_hardware(d)                         # 未知 chip：只擋 firmware 54
    with pytest.raises(ValueError, match="48"):
        pc.validate_hardware(d, chip="esp32s3")
    d["I2C"]["list"][0]["GPIO"] = {"scl": 22, "sda": 11}
    pc.validate_hardware(d, chip="esp32s3")         # 22 .. 48 係 S3 有效腳位
    with pytest.raises(ValueError, match="21"):
        pc.validate_hardware(d, chip="esp32c3")


def test_hardware_enable_types_list_limits_and_untyped_warning():
    d = _hardware()
    d["PIN"]["enable"] = 2
    with pytest.raises(ValueError, match="enable"):
        pc.validate_hardware(d)
    d = _hardware()
    d["SPI"]["list"] = d["SPI"]["list"] * 3
    with pytest.raises(ValueError, match="最多 2"):
        pc.validate_hardware(d)
    d = _hardware()
    d["USB"]["enable"] = 1
    warns = pc.validate_hardware(d)
    assert any("USB" in w and "未型別化" in w for w in warns)
    # USB 有 GPIO 都檢查 range
    d["USB"]["list"] = [{"phy": "otg-fs", "GPIO": {"dm": 19, "dp": 20}}]
    assert pc.validate_hardware(d)
    d["USB"]["list"][0]["GPIO"]["dp"] = 99
    with pytest.raises(ValueError):
        pc.validate_hardware(d)


def test_hardware_soft_required_pins_and_duplicates():
    d = _hardware()
    d["ENC"] = {"enable": 1, "list": [{"GPIO": {"a": 41, "b": 41}}]}
    warns = pc.validate_hardware(d)
    assert any("ENC.list[0]" in w for w in warns)
    d = _hardware()
    d["TFT"] = {"enable": 1, "GPIO": {"cs": None, "dc": 12}}
    warns = pc.validate_hardware(d)
    assert any("TFT" in w and "cs" in w for w in warns)
    d = _hardware()
    d["I80"] = {"enable": 1, "list": [{"data": [], "wr": -1, "dc": -1, "cs": -1}]}
    warns = pc.validate_hardware(d)
    assert any("I80.list[0]" in w for w in warns)
    d = _hardware()
    d["SPI"]["enable"] = 1
    d["SPI"]["list"][0]["GPIO"].update({"sck": -1, "mosi": -1})
    warns = pc.validate_hardware(d)
    assert any("SPI.list[0]" in w for w in warns)
    d = _hardware()
    d["RMT"]["enable"] = 1
    d["RMT"]["list"] = [{"gpio": -1}]
    warns = pc.validate_hardware(d)
    assert any("RMT.list[0]" in w for w in warns)
    d = _hardware()
    d["I2C"]["GPIO"] = {"scl": 12, "sda": 11}
    d["PIN"]["enable"] = 1
    d["PIN"]["list"] = [
        {"GPIO": 12, "label": "a"}, {"GPIO": 12, "label": "b"},
    ]
    warns = pc.validate_hardware(d)
    assert any("GPIO12" in w and "同時出現" in w for w in warns)


def test_hardware_duplicate_warning_avoids_known_aliases_and_checks_i2c_tft():
    # SPI mosi＝data[0] 係 alias，唔算重複 claim
    d = _hardware()
    d["SPI"]["enable"] = 1
    d["SPI"]["list"][0]["GPIO"] = {"sck": 21, "mosi": 14, "miso": -1, "data": [14]}
    assert not any("同時出現" in w for w in pc.validate_hardware(d))
    # UART tx==rx 係合法半雙工，唔應該報重複
    d["UART"] = {"enable": 1, "list": [{"GPIO": {"tx": 17, "rx": 17, "en": -1}}]}
    assert not any("GPIO17" in w and "同時出現" in w for w in pc.validate_hardware(d))
    # I2C sda==scl → warning
    d = _hardware()
    d["I2C"]["list"][0]["GPIO"] = {"scl": 12, "sda": 12}
    assert any("sda 同 scl" in w for w in pc.validate_hardware(d))
    # TFT bus 引用要合理
    d = _hardware()
    d["SPI"]["enable"] = 1
    d["SPI"]["list"][0]["GPIO"] = {"sck": 21, "mosi": 14, "miso": -1, "data": [14]}
    d["TFT"] = {"enable": 1, "bus": {"type": "spi", "index": 0},
                "GPIO": {"cs": 11, "dc": 12, "rst": 13, "bl": 10}}
    assert not any("TFT bus" in w for w in pc.validate_hardware(d))
    d["TFT"]["bus"] = {"type": "spi", "index": 5}
    assert any("指唔到" in w for w in pc.validate_hardware(d))
    d["TFT"]["bus"] = {"type": "spi", "index": 0}
    d["SPI"]["enable"] = 0
    assert any("enable=0" in w for w in pc.validate_hardware(d))


def test_hardware_preserves_non_pin_fields_and_rejects_bad_version():
    d = _hardware()
    d["SPI"]["list"][0]["baudrate"] = 40000000
    d["SPI"]["list"][0]["GPIO"]["data"] = [15, 16, 17, 18]
    pc.validate_hardware(d)
    assert d["SPI"]["list"][0]["baudrate"] == 40000000
    with pytest.raises(ValueError, match="version"):
        pc.validate_hardware({**_hardware(), "version": 2})


# ── web_catalog.write_project_file integration（只寫 catalog 副本）──

def _mini_catalog(workdir, monkeypatch):
    src = workdir / "main-ports"
    (src / "hardware/S3/Board-A").mkdir(parents=True)
    (src / "hardware/S3/Board-A/board.json").write_text(
        json.dumps({"name": "Board-A", "chip": "esp32s3"}), encoding="utf-8")
    pdir = src / "project/S3/Board-A"
    (pdir / "data/config").mkdir(parents=True)
    (pdir / "project.json").write_text(json.dumps({
        "name": "Board-A", "hardware": "S3/Board-A", "default": True,
        "tft": True, "lvgl": True, "player": True, "pixel": False, "wifi": False,
    }), encoding="utf-8")
    for name, data in (("tasks.json", _tasks()), ("network.json", _network()),
                       ("hardware.json", _hardware())):
        (pdir / "data/config" / name).write_text(json.dumps(data), encoding="utf-8")
    (pdir / "data/config/system.json").write_text(json.dumps({"name": "sys"}),
                                                  encoding="utf-8")
    dest = workdir / "catalog" / "ports"
    meta = workdir / "catalog" / "meta.json"
    monkeypatch.setattr(web_catalog, "PORTS_DIR", dest)
    monkeypatch.setattr(web_catalog, "META_PATH", meta)
    web_catalog.sync_from_ports(source_ports=src, dest_ports=dest, meta_path=meta)
    return src, dest


def test_write_project_file_structured_validation_and_warnings(workdir, monkeypatch):
    src, dest = _mini_catalog(workdir, monkeypatch)
    # tasks：合法寫入，回 warnings；寫入後 canonical indent
    d = _tasks()
    wr = web_catalog.write_project_file("Board-A", "Board-A",
                                        "data/config/tasks.json",
                                        json.dumps(d, ensure_ascii=False))
    assert wr["warnings"] == []
    saved = json.loads((dest / "project/S3/Board-A/data/config/tasks.json")
                       .read_text(encoding="utf-8"))
    assert saved["_comment"] == ["keep"] and saved["tasks"][0]["name"] == "render_task"
    # 主程式 ports 不變
    assert json.loads((src / "project/S3/Board-A/data/config/tasks.json")
                      .read_text(encoding="utf-8")) == d

    # tasks：壞值 400-equivalent（ValueError），檔案保持原狀
    before = (dest / "project/S3/Board-A/data/config/tasks.json").read_text(encoding="utf-8")
    bad = _tasks()
    bad["tasks"][0]["affinity"] = [1, 1]
    with pytest.raises(ValueError, match="affinity"):
        web_catalog.write_project_file("Board-A", "Board-A",
                                       "data/config/tasks.json", json.dumps(bad))
    assert (dest / "project/S3/Board-A/data/config/tasks.json").read_text(encoding="utf-8") == before

    # network：wifi=false 的 build flag 提醒會回傳
    n = _network()
    n["wifi"].update({"enable": 1, "ssid": "lab", "ssid_pw": "12345678", "timeout_s": 10})
    wr = web_catalog.write_project_file("Board-A", "Board-A",
                                        "data/config/network.json", json.dumps(n))
    assert any("project.json wifi=false" in w for w in wr["warnings"])
    # hardware：duplicate warning 回傳；壞 GPIO 拒絕
    h = _hardware()
    h["PIN"]["enable"] = 1
    h["PIN"]["list"] = [{"GPIO": 12, "label": "x"}]
    wr = web_catalog.write_project_file("Board-A", "Board-A",
                                        "data/config/hardware.json", json.dumps(h))
    assert any("GPIO12" in w for w in wr["warnings"])
    h["PIN"]["list"][0]["GPIO"] = 99
    with pytest.raises(ValueError, match="GPIO"):
        web_catalog.write_project_file("Board-A", "Board-A",
                                       "data/config/hardware.json", json.dumps(h))
    # 其他 JSON 保持舊行為（只驗合法 JSON）
    wr = web_catalog.write_project_file("Board-A", "Board-A",
                                        "data/config/system.json", '{"a":1}')
    assert wr["warnings"] == []
