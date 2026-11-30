"""Проверка размещения критических ISR-функций и статических буферов ESP32-C3."""

import argparse
import re
import subprocess

parser = argparse.ArgumentParser()
parser.add_argument("elf")
parser.add_argument("--bench", action="store_true")
args = parser.parse_args()
symbols = {}
for line in subprocess.check_output(["riscv32-esp-elf-nm", "-n", args.elf], text=True).splitlines():
    match = re.match(r"([0-9a-f]+)\s+\w\s+(\S+)", line)
    if match:
        symbols.setdefault(match[2], []).append(int(match[1], 16))
functions = ["pulse_input_isr", "gpio_get_level", "xQueueGenericSendFromISR", "esp_timer_get_time"]
data = ["s_queue_storage", "s_queue_control", "s_queue"]
if args.bench:
    functions += ["alarm_callback", "gpio_set_level", "gptimer_set_alarm_action", "gptimer_stop"]
    data += ["s_starts", "s_deadline", "s_high_started"]
errors = []
for name in functions + data:
    addresses = symbols.get(name, [])
    if not addresses:
        errors.append("Отсутствует символ " + name)
    for address in addresses:
        valid = (0x40000000 <= address < 0x40080000 or 0x40380000 <= address < 0x403E0000) if name in functions else 0x3FC80000 <= address < 0x3FCE0000
        if not valid:
            errors.append(f"{name}: недопустимый адрес {address:#x}")
for error in errors:
    print(error)
if not errors:
    print(f"ISR placement: PASS ({len(functions)} функций, {len(data)} статических объектов)")
raise SystemExit(bool(errors))
