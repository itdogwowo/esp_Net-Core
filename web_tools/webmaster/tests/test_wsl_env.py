"""wsl_env：WSL 自動探測的 parser／path helper／狀態機（唔會真開 WSL）。"""
import pytest

import wsl_env


def test_decode_utf16le_and_utf8():
    assert wsl_env._decode("存取被拒。\r\n".encode("utf-16")) == "存取被拒。"
    assert wsl_env._decode("hello\r\n".encode("utf-8")) == "hello"
    assert wsl_env._decode(b"a\x00b\x00") == "ab"


def test_win_to_wsl_paths():
    assert wsl_env.win_to_wsl(r"C:\work\repo") == "/mnt/c/work/repo"
    assert wsl_env.win_to_wsl("D:/x y/z") == "/mnt/d/x y/z"
    assert wsl_env.win_to_wsl("/home/u/repo") == "/home/u/repo"


def test_parse_probe_output():
    out = ("HOME\t/home/u\nREPO_OK\t1\n"
           "IDF\t/home/u/esp/esp-idf\tv6.1.1\nPY3\t1\nPROBE_OK\t1\n")
    p = wsl_env._parse_probe(out)
    assert p["ok"] is True and p["repoOk"] is True and p["py3"] is True
    assert p["home"] == "/home/u"
    assert p["idf"] == [{"path": "/home/u/esp/esp-idf", "version": "v6.1.1"}]


def test_probe_distro_ok(monkeypatch):
    seen = {}

    def fake_run(args, timeout=None, input_text=None):
        seen["args"] = args
        seen["input"] = input_text
        return 0, ("HOME\t/home/u\nREPO_OK\t1\n"
                   "IDF\t/home/u/esp/esp-idf\tv6.1.1\nPY3\t1\nPROBE_OK\t1\n")

    monkeypatch.setattr(wsl_env, "_run_wsl", fake_run)
    d = wsl_env.probe_distro("Ubuntu", 2, True, r"C:\repo")
    assert d["state"] == "ok" and d["usable"] is True
    assert d["idfs"] == [{"path": "/home/u/esp/esp-idf", "version": "v6.1.1"}]
    assert d["wslRepo"] == "/mnt/c/repo"
    args = seen["args"]
    # script 要由 stdin 傳（`sh -s`）；唔可以 `sh -c <multi-line script>`
    assert args == ["-d", "Ubuntu", "--", "sh", "-s"]
    assert "/mnt/c/repo" in seen["input"] and "tools/idf.py" in seen["input"]


def test_probe_distro_access_denied(monkeypatch):
    monkeypatch.setattr(wsl_env, "_run_wsl",
                        lambda args, timeout=None, input_text=None:
                        (4294967295, "存取被拒。 錯誤碼: Wsl/E_ACCESSDENIED"))
    d = wsl_env.probe_distro("Ubuntu", 2, True, r"C:\repo")
    assert d["state"] == "error" and d["usable"] is False
    assert "E_ACCESSDENIED" in d["error"]
    assert "Low integrity" in d["hint"]


def test_probe_distro_no_idf_and_no_repo(monkeypatch):
    monkeypatch.setattr(wsl_env, "_run_wsl",
                        lambda args, timeout=None, input_text=None:
                        (0, "HOME\t/home/u\nREPO_OK\t1\nPY3\t1\nPROBE_OK\t1\n"))
    d = wsl_env.probe_distro("Ubuntu", 2, True, r"C:\repo")
    assert d["state"] == "no-idf" and d["usable"] is False

    monkeypatch.setattr(wsl_env, "_run_wsl",
                        lambda args, timeout=None, input_text=None:
                        (0, "HOME\t/home/u\nREPO_OK\t0\n"
                            "IDF\t/x\tv6\nPY3\t1\nPROBE_OK\t1\n"))
    d2 = wsl_env.probe_distro("Ubuntu", 2, True, r"C:\repo")
    assert d2["state"] == "no-repo" and d2["usable"] is False


def test_probe_full_cache_and_force(monkeypatch):
    wsl_env.clear_cache()
    calls = []

    def fake_probe(name, version=0, default=False, win_repo=None):
        calls.append(name)
        return {"name": name, "version": version, "default": default,
                "state": "ok", "usable": True, "repoOk": True,
                "idfs": [{"path": "/x/esp-idf", "version": "v6.1.1"}],
                "error": None}

    monkeypatch.setattr(wsl_env, "_is_windows", lambda: True)
    monkeypatch.setattr(wsl_env, "_wsl_exe", lambda: "wsl.exe")
    monkeypatch.setattr(wsl_env, "_registry_distros",
                        lambda: [{"name": "Ubuntu", "version": 2, "default": True}])
    monkeypatch.setattr(wsl_env, "probe_distro", fake_probe)
    try:
        p1 = wsl_env.probe(force=True)
        assert p1["supported"] is True and p1["usable"] is True
        p2 = wsl_env.probe()                 # 60s 內用 cache，唔再叫 probe_distro
        assert p2 == p1 and calls == ["Ubuntu"]
        monkeypatch.setattr(wsl_env, "_registry_distros",
                            lambda: [{"name": "Debian", "version": 2, "default": False}])
        assert wsl_env.probe()["distros"][0]["name"] == "Ubuntu"
        p3 = wsl_env.probe(force=True)
        assert p3["distros"][0]["name"] == "Debian" and calls == ["Ubuntu", "Debian"]
    finally:
        wsl_env.clear_cache()


def test_probe_unsupported_off_windows(monkeypatch):
    monkeypatch.setattr(wsl_env, "_is_windows", lambda: False)
    r = wsl_env.probe()
    assert r["supported"] is False and r["usable"] is False
    assert "非 Windows" in r["reason"]
