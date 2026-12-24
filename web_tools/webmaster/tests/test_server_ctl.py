"""環境頁 WebMaster server 重啟／停止 endpoints＋helper。"""
import sys
import time
from pathlib import Path

import pytest
from fastapi.testclient import TestClient

import server
import server_ctl


class FakeUv:
    should_exit = False


@pytest.fixture()
def ctl_client(workdir):
    app = server.create_app(sim_root=workdir / "fs")
    with TestClient(app) as c:
        yield c


def _wait_exit(fake, timeout=2.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if fake.should_exit:
            return True
        time.sleep(0.05)
    return fake.should_exit


def test_restart_command_keeps_args_and_no_open():
    cmd = server_ctl.restart_command(["run.py", "--sim", "--port", "8011"])
    assert cmd[0] == sys.executable
    assert Path(cmd[1]).name == "run.py"
    assert "--sim" in cmd and "8011" in cmd
    assert cmd[-1] == "--no-open"


def test_server_restart_requires_confirm(ctl_client):
    r = ctl_client.post("/api/server/restart", json={})
    assert r.status_code == 400
    assert "confirm" in r.json()["detail"]


def test_server_restart_calls_helper_and_signals_exit(ctl_client, monkeypatch):
    app = ctl_client.app
    fake = FakeUv()
    app.state.uvicorn_server = fake
    app.state.server_host = "127.0.0.1"
    app.state.server_port = 8011
    calls = {}

    def fake_spawn(pid, host, port, cmd, cwd=None):
        calls.update(pid=pid, host=host, port=port, cmd=cmd)
        return 4321

    monkeypatch.setattr(server.server_ctl, "spawn_restart_helper", fake_spawn)
    monkeypatch.setattr(server.server_ctl, "restart_command", lambda: ["NEW-CMD"])
    r = ctl_client.post("/api/server/restart", json={"confirm": True})
    assert r.status_code == 200, r.text
    d = r.json()["data"]
    assert d["restarting"] is True and d["helperPid"] == 4321
    assert calls["pid"] == server.os.getpid()
    assert calls["host"] == "127.0.0.1" and calls["port"] == 8011
    assert calls["cmd"] == ["NEW-CMD"]
    assert _wait_exit(fake), "restart handler must set uvicorn_server.should_exit"


def test_server_stop_requires_confirm_and_signals_exit(ctl_client):
    assert ctl_client.post("/api/server/stop", json={}).status_code == 400
    fake = FakeUv()
    ctl_client.app.state.uvicorn_server = fake
    r = ctl_client.post("/api/server/stop", json={"confirm": True})
    assert r.status_code == 200
    assert r.json()["data"]["stopping"] is True
    assert _wait_exit(fake)


def test_server_control_blocked_while_build_running(ctl_client):
    job = ctl_client.app.state.esp.build_job
    job.running = True
    try:
        r = ctl_client.post("/api/server/restart", json={"confirm": True})
        assert r.status_code == 409
        r2 = ctl_client.post("/api/server/stop", json={"confirm": True})
        assert r2.status_code == 409
    finally:
        job.running = False


def test_server_control_without_uvicorn_reports_unsupported(ctl_client):
    """冇 uvicorn_server（例如只 create_app 測試）→409，唔好 crash。"""
    r = ctl_client.post("/api/server/stop", json={"confirm": True})
    assert r.status_code == 409
    assert "run.py" in r.json()["detail"]


def test_ai_documents_server_control(ctl_client):
    paths = [e["path"] for e in ctl_client.get("/api/ai").json()["endpoints"]]
    assert "/api/server/restart" in paths
    assert "/api/server/stop" in paths
