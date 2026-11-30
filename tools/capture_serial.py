"""Один последовательный сеанс записи; состояние управляющих линий задано до открытия."""

import argparse
import time

import serial

parser = argparse.ArgumentParser()
parser.add_argument("--port", default="/dev/ttyACM0")
parser.add_argument("--seconds", type=float, required=True)
parser.add_argument("--output", required=True)
parser.add_argument("--until-matrix-done", action="store_true")
args = parser.parse_args()
port = serial.Serial()
port.port = args.port
port.baudrate = 115200
port.timeout = 0.2
port.exclusive = True
port.dtr = False
port.rts = False
port.open()
deadline = time.monotonic() + args.seconds
with port, open(args.output, "wb") as output:
    pending = b""
    while time.monotonic() < deadline:
        data = port.read(port.in_waiting or 1)
        output.write(data)
        output.flush()
        pending = (pending + data)[-4096:]
        if args.until_matrix_done and b"MATRIX_DONE series=18\r\n" in pending:
            break
    else:
        if args.until_matrix_done:
            raise SystemExit("Не получен MATRIX_DONE до истечения времени")
