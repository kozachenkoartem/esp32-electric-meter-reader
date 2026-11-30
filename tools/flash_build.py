"""Прошивка собранного ESP32-C3 с однозначным выбором USB-порта после переобнаружения."""
import argparse
import pathlib
import subprocess
import sys
from serial.tools import list_ports

parser = argparse.ArgumentParser()
parser.add_argument("build", type=pathlib.Path)
parser.add_argument("--port")
parser.add_argument("--after", default="watchdog_reset", choices=("watchdog_reset", "hard_reset", "soft_reset"))
args = parser.parse_args()
port = args.port
if not port:
    ports = [p.device for p in list_ports.comports() if p.vid == 0x303A and p.pid == 0x1001]
    if len(ports) != 1:
        raise SystemExit("Expected one ESP USB/JTAG port; use --port explicitly")
    port = ports[0]
build = args.build.resolve()
if not (build / "flash_args").is_file():
    raise SystemExit("Build directory has no flash_args")
print("ESP port: " + port, flush=True)
subprocess.run([sys.executable, "-m", "esptool", "--chip", "esp32c3", "-p", port,
                "-b", "460800", "--after", args.after, "write_flash", "@flash_args"], cwd=build, check=True)
