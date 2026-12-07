"""讀裝置 log（唔會 reset：pyserial 直接 open 會寫 DTR/RTS → S3 USB-JTAG 當 reset 序列）。"""
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from nc4_demux import open_serial  # noqa: E402

port = sys.argv[1] if len(sys.argv) > 1 else "COM11"
secs = float(sys.argv[2]) if len(sys.argv) > 2 else 8.0
s = open_serial(port, 115200, timeout=0.2)
t0 = time.time()
data = b""
while time.time() - t0 < secs:
    data += s.read(8192)
s.close()
sys.stdout.reconfigure(errors="replace")
print("bytes:", len(data))
print(data.decode("utf-8", "replace"))
