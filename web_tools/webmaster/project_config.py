"""WebMaster project data/config 的結構化驗證（tasks／WiFi／GPIO）。

為什麼要呢度驗：WebMaster 讓用家在網頁直接改 `data/config/*.json`。以前只驗
「係唔係合法 JSON」，但 firmware 對壞值多數係靜默 fallback／invalid++，用家
睇唔出。呢個 module 只驗 structured 表單會改的幾份檔，規則對齊 firmware parser：

- `data/config/tasks.json`：`nc_cfg_apply_tasks`（level -2..7、affinity、
  prio 1..6、watchdog bool、name <24 bytes、最多 20 條）。
- `data/config/network.json`：`nc_wifi.c`（ssid <=32 bytes、ssid_pw <=64 bytes、
  mode sta/ap、timeout_s 1..600、enable 0/1 或 bool）＋ project.json wifi flag
  的 build-time 提醒。
- `data/config/hardware.json`：`nc_cfg_apply_hardware`（GPIO -1..54／null、
  SPI/SDIO data 上限、I80 data、ENC/TFT/SPI/RMT 的必要腳位提醒）。

只寫 WebMaster ports 副本；呢個 module 唔掂檔案，只收 parsed JSON、回 warnings
或 raise ValueError（由 caller 轉 HTTP 400）。
"""
from __future__ import annotations

from typing import Any

GPIO_MAX = 54
SPI_DATA_MAX = 8
SDIO_DATA_MAX = 4
TASK_NAME_MAX = 24
TASK_MAX = 20
TASK_PRIO_MAX = 6

STANDARD_TASKS = [
    "render_task", "pixel_encode_task", "pixel_paint_task", "pixel_effect_task",
    "lvgl_task", "trigger_task", "schedule_task", "player_task",
    "player_read_task", "player_decode_task", "player_mix_task",
]

TASKS_PATH = "data/config/tasks.json"
NETWORK_PATH = "data/config/network.json"
HARDWARE_PATH = "data/config/hardware.json"
KNOWN_CONFIGS = (TASKS_PATH, NETWORK_PATH, HARDWARE_PATH)

HW_SECTIONS = ["ETH", "USB", "PIN", "SPI", "TFT", "I2C", "I80", "UART",
               "I2S", "PWM", "SDIO", "ENC", "XL9555", "RMT"]
HW_LIST_LIMITS = {"SDIO": 2, "PWM": 8, "UART": 3, "PIN": 16, "I80": 2,
                  "SPI": 2, "RMT": 8, "I2C": 3, "ENC": 2}
UNTYPED_SECTIONS = ("I2S", "XL9555", "USB")
CHIP_GPIO_MAX = {"esp32": 39, "esp32s2": 46, "esp32s3": 48, "esp32c3": 21,
                 "esp32p4": 54}


def _is_int(v: Any) -> bool:
    return isinstance(v, int) and not isinstance(v, bool)


def _bytes_len(s: str) -> int:
    return len(s.encode("utf-8"))


def _truthy_enable(v: Any) -> bool:
    return bool(v) if isinstance(v, (bool, int)) else False


# ── tasks.json ────────────────────────────────────────────────

def validate_tasks(data: Any) -> list[str]:
    warnings: list[str] = []
    if not isinstance(data, dict):
        raise ValueError("tasks.json 根要係 JSON object")
    if "version" in data and not (_is_int(data["version"]) and data["version"] == 1):
        raise ValueError("tasks.json version 要係 1（其他版本 firmware 會整層用預設）")
    tasks = data.get("tasks")
    if tasks is None:
        warnings.append("tasks.json 冇 tasks[]：firmware 會全部用預設宣告")
        return warnings
    if not isinstance(tasks, list):
        raise ValueError("tasks.json 的 tasks 要係 array")
    if len(tasks) > TASK_MAX:
        raise ValueError(f"tasks.json 最多 {TASK_MAX} 條（NC_CFG_MAX_TASKS）")
    seen: set[str] = set()
    missing_level: list[str] = []
    missing_aff: list[str] = []
    for i, t in enumerate(tasks):
        where = f"tasks[{i}]"
        if not isinstance(t, dict):
            raise ValueError(f"{where} 要係 object")
        name = t.get("name")
        if (not isinstance(name, str) or not name.strip()
                or _bytes_len(name) >= TASK_NAME_MAX):
            raise ValueError(f"{where}.name 要係非空字串、少於 {TASK_NAME_MAX} bytes")
        if name in seen:
            raise ValueError(f"{where}.name 重複：{name!r}")
        seen.add(name)
        if "level" in t:
            lv = t["level"]
            if not _is_int(lv) or lv < -2 or lv > 7:
                raise ValueError(f"{where}.level 要係 -2..7 整數（-2＝唔編入 build gate；-1＝runtime 唔啟動）")
        else:
            missing_level.append(name)
        if "prio" in t:
            pr = t["prio"]
            if not _is_int(pr) or pr < 1 or pr > TASK_PRIO_MAX:
                raise ValueError(f"{where}.prio 要係 1..{TASK_PRIO_MAX} 整數")
        if "watchdog" in t and not isinstance(t["watchdog"], bool):
            raise ValueError(f"{where}.watchdog 要係 true／false")
        if "affinity" in t:
            af = t["affinity"]
            if (not isinstance(af, list) or len(af) != 2
                    or not all(_is_int(x) and x in (0, 1) for x in af)):
                raise ValueError(f"{where}.affinity 要係兩個 0／1 整數，例如 [1,0]")
            if af[0] == 1 and af[1] == 1:
                raise ValueError(f"{where}.affinity 唔可以 [1,1]（一個任務只可跑一核；firmware 會當 (0,0)）")
        else:
            missing_aff.append(name)
    if missing_level:
        warnings.append("tasks 缺 level：" + "、".join(missing_level)
                        + "（會改用 firmware 宣告的 level，可能唔係你預期）")
    if missing_aff:
        warnings.append("tasks 缺 affinity：" + "、".join(missing_aff)
                        + "（firmware 當 (0,0) → 唔跑）")
    missing = [n for n in STANDARD_TASKS if n not in seen]
    if missing:
        warnings.append("tasks.json 未列標準 task：" + "、".join(missing)
                        + "（runtime 會自動補 level=-1／[0,0]）")
    unknown = sorted(n for n in seen if n not in STANDARD_TASKS)
    if unknown:
        warnings.append("tasks.json 有非標準 task 名（可能係 runtime .nct 租戶）："
                        + "、".join(unknown))
    return warnings


# ── network.json（WiFi）───────────────────────────────────────

def validate_network(data: Any, project_json: dict | None = None) -> list[str]:
    warnings: list[str] = []
    if not isinstance(data, dict):
        raise ValueError("network.json 根要係 JSON object")
    if "version" in data and not (_is_int(data["version"]) and data["version"] == 1):
        raise ValueError("network.json version 要係 1（呢個工具要求；network 目前冇 firmware version check）")
    wifi = data.get("wifi")
    if wifi is None:
        warnings.append("network.json 冇 wifi 段；WiFi 會用預設（enable=0）")
        return warnings
    if not isinstance(wifi, dict):
        raise ValueError("network.json 的 wifi 要係 object")
    en = wifi.get("enable")
    if "enable" in wifi:
        ok = isinstance(en, bool) or (_is_int(en) and en in (0, 1))
        if not ok:
            raise ValueError("wifi.enable 要係 true／false 或 0／1")
    mode = wifi.get("mode")
    if mode is not None and (not isinstance(mode, str) or mode not in ("sta", "ap")):
        raise ValueError('wifi.mode 只支援 "sta" 或 "ap"（其他值 firmware 會 off_unsupported）')
    mode_eff = mode if isinstance(mode, str) else "sta"
    if "timeout_s" in wifi:
        to = wifi["timeout_s"]
        if not _is_int(to) or to < 1 or to > 600:
            raise ValueError("wifi.timeout_s 要係 1..600 整數")
    for key, cap_sta, cap_ap in (("ssid", 32, 31), ("ssid_pw", 64, 63),
                                 ("password_pw", 64, 63), ("password", 64, 63)):
        cap = cap_ap if mode_eff == "ap" else cap_sta
        if key in wifi:
            s = wifi[key]
            if not isinstance(s, str):
                raise ValueError(f"wifi.{key} 要係字串")
            if _bytes_len(s) > cap:
                raise ValueError(f"wifi.{key} 最多 {cap} bytes"
                                 + ("（AP buffer 32-byte）" if mode_eff == "ap" and cap < cap_sta else "")
                                 + "（firmware buffer 會截斷）")
    creds = wifi.get("credentials")
    if creds is not None:
        if not isinstance(creds, list):
            raise ValueError("wifi.credentials 要係 array")
        if len(creds) > 10:
            warnings.append("wifi.credentials 多過 10 組：firmware 只收 10 組（多出會丟最舊）")
        for i, c in enumerate(creds):
            if not isinstance(c, dict):
                raise ValueError(f"wifi.credentials[{i}] 要係 object")
            if not c.get("ssid") or not c.get("pw"):
                warnings.append(f"wifi.credentials[{i}] 缺 ssid／pw：firmware 會靜默略過呢組")
            for key, cap in (("ssid", 32), ("pw", 64)):
                if key in c:
                    s = c[key]
                    if not isinstance(s, str):
                        raise ValueError(f"wifi.credentials[{i}].{key} 要係字串")
                    if _bytes_len(s) > cap:
                        raise ValueError(f"wifi.credentials[{i}].{key} 最多 {cap} bytes")

    enabled = _truthy_enable(en) if "enable" in wifi else False
    build_wifi = bool((project_json or {}).get("wifi", False))
    if isinstance(en, bool):
        warnings.append("wifi.enable 建議寫數字 1／0；firmware UI 只讀 number（bool true 會令 UI 顯示關）")
    if enabled and not build_wifi:
        warnings.append("project.json wifi=false（未編入 WiFi）→ 就算 wifi.enable=1 都只會 off_compile；"
                        "要先去 project.json 開 wifi flag 再 Build")
    if enabled and build_wifi and mode_eff != "ap" and not (wifi.get("ssid") or wifi.get("credentials")):
        warnings.append("wifi.enable=1 但 ssid／credentials 空白：STA 會 off_no_cred（除非 NCSTORE 已有憑證）")
    if mode_eff == "ap":
        eff_pw = wifi.get("ssid_pw") or wifi.get("password_pw") or wifi.get("password") or ""
        if isinstance(eff_pw, str) and 0 < _bytes_len(eff_pw) < 8:
            warnings.append("WiFi ap 模式密碼少於 8 bytes：firmware 會當開放熱點")
    return warnings


# ── hardware.json（GPIO mapping）──────────────────────────────

def _walk_pins(section: str, node: Any, path: list, label: str | None,
               out: list[dict]):
    """收集一個 section 內所有 GPIO 欄位（同前端表單用同一套規則）。"""
    if isinstance(node, dict):
        lbl = node.get("label") if isinstance(node.get("label"), str) else label
        gpio = node.get("GPIO", "__missing__")
        if gpio != "__missing__":
            base = path + ["GPIO"]
            if isinstance(gpio, dict):
                for k, v in gpio.items():
                    if section == "ETH" and k == "spi":
                        continue
                    out.append({
                        "section": section,
                        "path": base + [k],
                        "label": (f"{lbl} · " if lbl else "") + "GPIO." + str(k),
                        "kind": "list" if isinstance(v, list) else "scalar",
                        "value": v,
                    })
            elif isinstance(gpio, (int, float, type(None))) and not isinstance(gpio, bool):
                out.append({
                    "section": section, "path": base,
                    "label": (f"{lbl} · " if lbl else "") + "GPIO",
                    "kind": "scalar", "value": gpio,
                })
        if "gpio" in node:
            out.append({
                "section": section, "path": path + ["gpio"],
                "label": (f"{lbl} · " if lbl else "") + "gpio",
                "kind": "scalar", "value": node["gpio"],
            })
        if section == "I80":
            for k in ("data", "wr", "dc", "cs"):
                if k in node:
                    out.append({
                        "section": section, "path": path + [k],
                        "label": (f"{lbl} · " if lbl else "") + k,
                        "kind": "list" if k == "data" else "scalar",
                        "value": node[k],
                    })
        handled = {"GPIO", "gpio", "label", "_comment"}
        if section == "I80":
            handled |= {"data", "wr", "dc", "cs"}
        for k, v in node.items():
            if k in handled or str(k).startswith("_"):
                continue
            if isinstance(v, (dict, list)):
                _walk_pins(section, v, path + [k], lbl, out)
    elif isinstance(node, list):
        for i, v in enumerate(node):
            _walk_pins(section, v, path + [i], label, out)


def _path_text(path: list) -> str:
    s = ""
    for p in path:
        s += f"[{p}]" if isinstance(p, int) else ((("." if s else "") + str(p)))
    return s


def _validate_pin_field(f: dict, chip_max: int | None = None) -> None:
    sec = f["section"]
    where = _path_text(f["path"])
    v = f["value"]
    hi = GPIO_MAX if not chip_max else min(GPIO_MAX, int(chip_max))
    # ETH 及 SDIO 的 sck/cmd 用 get_int（唔收 null）；其餘 pin 欄用 get_pin_opt（收 null）。
    strict_int = (
        (sec == "ETH" and where.startswith("ETH.GPIO."))
        or (sec == "SDIO" and where.endswith(".GPIO.sck"))
        or (sec == "SDIO" and where.endswith(".GPIO.cmd"))
    )
    if f["kind"] == "list":
        if (sec == "I80" and where.endswith(".data")) or (
                sec == "SDIO" and where.endswith(".GPIO.data")):
            lo, top = -1, hi            # I80／SDIO data 支援負數＝未用（稀疏寫法）
        else:
            lo, top = 0, hi
        if not isinstance(v, list):
            raise ValueError(f"hardware.json {where} 要係 GPIO array")
        if sec == "I80" and where.endswith(".data") and len(v) > 16:
            raise ValueError(f"hardware.json {where} 最多 16 條（I80 bus width 上限）")
        if sec == "SPI" and len(v) > SPI_DATA_MAX:
            raise ValueError(f"hardware.json {where} 最多 {SPI_DATA_MAX} 條（NC_CFG_SPI_DATA_MAX）")
        if sec == "SDIO" and len(v) > SDIO_DATA_MAX:
            raise ValueError(f"hardware.json {where} 最多 {SDIO_DATA_MAX} 條")
        for i, x in enumerate(v):
            if not _is_int(x) or x < lo or x > top:
                rng = f"{lo}..{top}" if lo >= 0 else f"-1..{top}"
                raise ValueError(f"hardware.json {where}[{i}] 要係 {rng} 整數")
        return
    if v is None:
        if strict_int:
            raise ValueError(f"hardware.json {where} 唔可以 null（firmware 用 get_int；未用要寫 -1）")
        return
    if not _is_int(v) or v < -1 or v > hi:
        raise ValueError(f"hardware.json {where} 要係 -1..{hi} 整數（或 null，如原本係 null）")


def _collect_hw_pins(data: dict) -> list[dict]:
    out: list[dict] = []
    for sec in HW_SECTIONS:
        obj = data.get(sec)
        if isinstance(obj, dict):
            _walk_pins(sec, obj, [sec], None, out)
    return out


def _hw_at(data: Any, path: list):
    cur = data
    for p in path:
        if isinstance(p, int):
            if not isinstance(cur, list) or p >= len(cur):
                return None
            cur = cur[p]
        else:
            if not isinstance(cur, dict) or p not in cur:
                return None
            cur = cur[p]
    return cur


def validate_hardware(data: Any, chip: str | None = None) -> list[str]:
    warnings: list[str] = []
    if not isinstance(data, dict):
        raise ValueError("hardware.json 根要係 JSON object")
    if "version" in data and not (_is_int(data["version"]) and data["version"] == 1):
        raise ValueError("hardware.json version 要係 1（其他版本 firmware 會整層用預設）")
    chip_max = CHIP_GPIO_MAX.get(str(chip or "").lower())
    for sec in HW_SECTIONS:
        if sec not in data:
            continue
        o = data[sec]
        where = f"hardware.json {sec}"
        if not isinstance(o, dict):
            raise ValueError(f"{where} 要係 object")
        on = False
        if "enable" in o:
            en = o["enable"]
            if isinstance(en, bool):
                on = en
            elif _is_int(en) and en in (0, 1):
                on = bool(en)
            else:
                raise ValueError(f"{where}.enable 要係 true／false 或 0／1（firmware 會 ignore）")
        if sec in UNTYPED_SECTIONS and on:
            warnings.append(f"{sec} 段 firmware 未型別化／未有 driver：enable=1 會被忽略（只作紀錄）")
        if "list" in o and not isinstance(o["list"], list):
            raise ValueError(f"{where}.list 要係 array")
        lim = HW_LIST_LIMITS.get(sec)
        if lim and isinstance(o.get("list"), list) and len(o["list"]) > lim:
            raise ValueError(f"{where}.list 最多 {lim} 項（firmware NC_CFG_MAX_{sec}，多出會 invalid++）")
        for k in ("gpio",):
            if k in o and not (o[k] is None or _is_int(o[k])):
                raise ValueError(f"{where}.{k} 要係 GPIO 整數或 null")

    pins = _collect_hw_pins(data)
    for f in pins:
        _validate_pin_field(f, chip_max)
    eth = data.get("ETH")
    if isinstance(eth, dict) and isinstance(eth.get("GPIO"), dict) and "spi" in eth["GPIO"]:
        idx = eth["GPIO"]["spi"]
        if not _is_int(idx) or idx < -1 or idx > 8:
            raise ValueError("hardware.json ETH.GPIO.spi 要係 -1..8 整數（SPI list index，唔係 pin）")

    # 軟性檢查（firmware 會靜默略過／invalid，唔想用家唔知）
    for sec in ("ENC", "SPI", "I80", "TFT", "RMT", "I2C"):
        o = data.get(sec)
        if not isinstance(o, dict) or not _truthy_enable(o.get("enable", False)):
            continue
        items = o.get("list") if isinstance(o.get("list"), list) else []
        if sec == "ENC":
            for i, it in enumerate(items):
                g = it.get("GPIO") if isinstance(it, dict) else None
                g = g if isinstance(g, dict) else {}
                a, b = g.get("a"), g.get("b")
                if not (_is_int(a) and a >= 0 and _is_int(b) and b >= 0 and a != b):
                    warnings.append(f"ENC.list[{i}] 的 a／b 未齊或相同：firmware 會略過（invalid++）")
        elif sec == "SPI":
            for i, it in enumerate(items):
                g = it.get("GPIO") if isinstance(it, dict) else None
                g = g if isinstance(g, dict) else {}
                sck, mosi, dat = g.get("sck"), g.get("mosi"), g.get("data")
                n_data = len(dat) if isinstance(dat, list) else 0
                if not _is_int(sck) or sck < 0 or (not (_is_int(mosi) and mosi >= 0) and n_data == 0):
                    warnings.append(f"SPI.list[{i}] 缺 sck／mosi／data：firmware 會略過此 bus")
                elif n_data not in (0, 1, 2, 4, 8):
                    warnings.append(f"SPI.list[{i}].GPIO.data 有 {n_data} 條（firmware 只收 1／2／4／8；0＝用 mosi）")
        elif sec == "I80":
            for i, it in enumerate(items):
                dat = it.get("data") if isinstance(it, dict) else None
                valid = [x for x in (dat or []) if _is_int(x) and x >= 0]
                if not valid:
                    warnings.append(f"I80.list[{i}] enable=1 但 data[] 冇有效 GPIO：firmware 會略過（invalid++）")
        elif sec == "TFT":
            g = o.get("GPIO") if isinstance(o.get("GPIO"), dict) else {}
            if not (_is_int(g.get("cs")) and g.get("cs") >= 0):
                warnings.append("TFT enable=1 但 TFT.GPIO.cs 未設定：firmware 會略過 TFT 硬體（invalid++）")
            bus = o.get("bus")
            if (not isinstance(bus, dict) or bus.get("type") not in ("spi", "i80")
                    or not _is_int(bus.get("index")) or bus["index"] < 0):
                warnings.append("TFT bus 要係 {type:'spi'|'i80', index:N}：firmware 會忽略 TFT 硬體")
            else:
                sub = data.get("SPI" if bus["type"] == "spi" else "I80")
                lst = sub.get("list") if isinstance(sub, dict) else None
                if not isinstance(lst, list) or bus["index"] >= len(lst):
                    warnings.append(f"TFT.bus.index={bus['index']} 指唔到 {bus['type'].upper()}.list")
                elif not _truthy_enable(sub.get("enable", False)):
                    warnings.append(f"TFT.bus 指住 {bus['type'].upper()} 但該段 enable=0：firmware 會略過 TFT")
        elif sec == "RMT":
            for i, it in enumerate(items):
                gpio = it.get("gpio") if isinstance(it, dict) else None
                if not (_is_int(gpio) and gpio >= 0):
                    warnings.append(f"RMT.list[{i}] 冇 gpio：firmware 會當未接線略過")
                elif isinstance(it, dict) and it.get("mode") not in (None, "tx", "rx"):
                    raise ValueError(f"RMT.list[{i}].mode 只支援 tx／rx")
        elif sec == "I2C":
            for i, it in enumerate(items):
                g = it.get("GPIO") if isinstance(it, dict) else None
                g = g if isinstance(g, dict) else {}
                sda, scl = g.get("sda"), g.get("scl")
                if _is_int(sda) and sda >= 0 and _is_int(scl) and scl >= 0 and sda == scl:
                    warnings.append(f"I2C.list[{i}] sda 同 scl 唔可以同一支 GPIO（{sda}）")

    # 重複 pin 提醒（cross-section 有可能係刻意；firmware claim 會撞，只警告唔擋）
    active_pins: dict[int, list[str]] = {}
    for f in pins:
        sec = f["section"]
        o = data.get(sec)
        if not isinstance(o, dict) or not _truthy_enable(o.get("enable", False)):
            continue
        if sec == "UART":
            continue        # tx==rx 係合法半雙工
        v = f["value"]
        if sec == "SPI" and f["path"][-2:] == ["GPIO", "mosi"] and _is_int(v) and v >= 0:
            item = _hw_at(data, f["path"][:-2])
            dat = item.get("GPIO", {}).get("data") if isinstance(item, dict) else None
            if isinstance(dat, list) and dat and dat[0] == v:
                continue    # mosi 係 data[0] 的 alias
        where = _path_text(f["path"])
        vals = []
        if isinstance(v, list):
            vals = [(f"{where}[{i}]", x) for i, x in enumerate(v)
                    if _is_int(x) and x >= 0]
        elif _is_int(v) and v >= 0:
            vals = [(where, v)]
        for w, pin in vals:
            active_pins.setdefault(pin, []).append(w)
    for pin, where_list in sorted(active_pins.items()):
        if len(where_list) > 1:
            warnings.append(f"GPIO{pin} 同時出現喺 " + "、".join(where_list)
                            + "（firmware claim 可能衝突；請自行核對）")
    return warnings


def validate_project_config(rel_path: str, data: Any, *,
                            project_json: dict | None = None,
                            chip: str | None = None) -> list[str]:
    """驗 structured 表單支援的幾份 config；回 warnings list，錯就 raise ValueError。"""
    if rel_path == TASKS_PATH:
        warnings = validate_tasks(data)
        _tasks_flags_warnings(data, project_json or {}, warnings)
        return warnings
    if rel_path == NETWORK_PATH:
        return validate_network(data, project_json)
    if rel_path == HARDWARE_PATH:
        return validate_hardware(data, chip)
    return []


def _tasks_flags_warnings(data: Any, pj: dict, warnings: list[str]) -> None:
    """tasks.json level 同 project.json 的 lvgl／player flag 兩層閘互相提醒。

    Build gate：project flag 決定 component 會唔會加入；tasks.json level=-2 再過濾。
    兩層任何一層熄咗，task 都唔會喺 firmware 出現——寫清楚免得用家以為開咗。
    """
    if not isinstance(data, dict) or not isinstance(data.get("tasks"), list):
        return
    levels: dict[str, Any] = {}
    for t in data["tasks"]:
        if isinstance(t, dict) and isinstance(t.get("name"), str):
            levels[t["name"]] = t.get("level")
    # 舊 project.json display=true → tft=lvgl=true
    flags = {k: bool(pj.get(k)) for k in ("tft", "lvgl", "player")
             if isinstance(pj.get(k), bool)}
    if "tft" not in flags and "lvgl" not in flags and isinstance(pj.get("display"), bool):
        flags["tft"] = flags["lvgl"] = pj["display"]
    lvgl_level = levels.get("lvgl_task", "__missing__")
    if flags.get("lvgl"):
        if lvgl_level == -2:
            warnings.append("project.json lvgl=true 但 lvgl_task level=-2：LVGL task 唔會編入 build")
    elif lvgl_level != "__missing__" and lvgl_level != -2:
        warnings.append("project.json lvgl=false：lvgl_task 唔會編入（即使 tasks.json level>=0）")
    player_names = [n for n in ("player_task", "player_read_task",
                                "player_decode_task", "player_mix_task")]
    if flags.get("player"):
        if all(n in levels and levels[n] == -2 for n in player_names):
            warnings.append("project.json player=true 但 player tasks 全部 level=-2：player 唔會編入 build")
    elif any(n in levels and levels[n] != -2 for n in player_names):
        warnings.append("project.json player=false：player tasks 唔會編入（即使 tasks.json level>=0）")
