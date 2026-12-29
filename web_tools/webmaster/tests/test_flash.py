import flash
import pytest
from fastapi.testclient import TestClient

from server import create_app


def test_build_write_cmd():
    cmd = flash.build_cmd("/dev/cu.usbmodem1401", "/tmp/app.bin", offset=0x20000,
                          baud=460800, chip="esp32p4", before="usb_reset")
    assert cmd[:3] == [flash.sys.executable, "-m", "esptool"]
    assert "--chip" in cmd and "esp32p4" in cmd
    assert "--before" in cmd and "usb_reset" in cmd
    assert "write_flash" in cmd and "0x20000" in cmd and "/tmp/app.bin" in cmd


def test_build_erase_cmd():
    cmd = flash.build_cmd("/dev/x", None, erase=True, chip="esp32s3")
    assert "erase_flash" in cmd
    assert "write_flash" not in cmd


def test_usb_reset_uses_watchdog_after():
    """USJ 板：hard reset 會令晶片留喺 download mode；一定要 watchdog reset。"""
    cmd = flash.build_cmd("/dev/cu.usbmodem1401", "/tmp/app.bin", before="usb_reset")
    i = cmd.index("--after")
    assert cmd[i + 1] == "watchdog_reset"
    # 舊 v4 風格底線名（server 設定檔用）一樣要認得。
    cmd2 = flash.build_cmd("/dev/cu.usbmodem1401", "/tmp/app.bin", before="usb-reset")
    assert cmd2[cmd2.index("--after") + 1] == "watchdog_reset"


def test_uart_reset_keeps_hard_after():
    cmd = flash.build_cmd("/dev/ttyUSB0", "/tmp/app.bin", before="default-reset")
    assert cmd[cmd.index("--after") + 1] == "hard_reset"


def test_erase_keeps_hard_after():
    cmd = flash.build_cmd("/dev/cu.usbmodem1401", None, erase=True, before="usb_reset")
    assert cmd[cmd.index("--after") + 1] == "hard_reset"


def test_flash_info_usb_reset_uses_watchdog_after():
    cmd = flash.build_info_cmd("/dev/cu.usbmodem1401")
    assert cmd[cmd.index("--after") + 1] == "watchdog_reset"


# 用 conftest 的 `workdir` 而唔係 pytest 的 `tmp_path`：Windows sandbox 會為
# tmp_path 加一個「只俾建立者」的 ACL，之後 scandir / 建子資料夾都 WinError 5。
def test_esptool_sim_rejected(workdir):
    app = create_app(sim_root=workdir / "fs")
    with TestClient(app) as c:
        assert c.post("/api/connect", json={"sim": True}).status_code == 200
        r = c.post("/api/flash/esptool?erase=1")
        assert r.status_code == 409


def test_flash_info_sim_rejected(workdir):
    app = create_app(sim_root=workdir / "fs2")
    with TestClient(app) as c:
        assert c.post("/api/connect", json={"sim": True}).status_code == 200
        assert c.get("/api/flash/info").status_code == 409


def _full_folder(root):
    folder = root / "built"
    folder.mkdir(parents=True, exist_ok=True)
    for name in ("bootloader.bin", "partition-table.bin",
                 "ota_data_initial.bin", "esp_net_core.bin"):
        (folder / name).write_bytes(b"x")
    (folder / "flash_args").write_text(
        "--flash-mode dio --flash-freq 80m --flash-size 16MB\n"
        "0x0 bootloader/bootloader.bin\n"
        "0x8000 partition_table/partition-table.bin\n"
        "0xf000 ota_data_initial.bin\n"
        "0x20000 esp_net_core.bin\n", encoding="utf-8")
    return folder


def test_full_flash_cmd_includes_every_partition_and_flash_options(workdir):
    folder = _full_folder(workdir)
    cmd = flash.build_full_cmd("/dev/cu.usbmodem1401", folder,
                               chip="esp32s3", before="usb_reset")
    assert cmd[:3] == [flash.sys.executable, "-m", "esptool"]
    assert "write_flash" in cmd
    assert cmd[cmd.index("--after") + 1] == "watchdog_reset"
    for opt in ("--flash_mode", "dio", "--flash_freq", "80m",
                "--flash_size", "16MB"):
        assert opt in cmd
    for off, name in (("0x0", "bootloader.bin"),
                      ("0x8000", "partition-table.bin"),
                      ("0xf000", "ota_data_initial.bin"),
                      ("0x20000", "esp_net_core.bin")):
        assert off in cmd
        assert str(folder.resolve() / name) in cmd


def test_full_flash_rejects_missing_file_and_traversal(workdir):
    folder = _full_folder(workdir)
    (folder / "ota_data_initial.bin").unlink()
    with pytest.raises(flash.FlashError, match="缺檔"):
        flash.parse_flash_args(folder)

    folder2 = _full_folder(workdir / "second")
    (folder2 / "flash_args").write_text(
        "--flash-mode dio\n0x0 ../evil.bin\n", encoding="utf-8")
    with pytest.raises(flash.FlashError, match="跳出"):
        flash.parse_flash_args(folder2)


def test_full_flash_sim_rejected(workdir):
    app = create_app(sim_root=workdir / "fs3")
    with TestClient(app) as c:
        assert c.post("/api/connect", json={"sim": True}).status_code == 200
        r = c.post("/api/flash/full?path=x")
        assert r.status_code == 409
