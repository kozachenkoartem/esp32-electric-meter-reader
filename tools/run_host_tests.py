"""Воспроизводимая проверка фильтра, точной арифметики и отказов NVS без ESP32."""
import argparse
import pathlib
import subprocess
import tempfile

parser = argparse.ArgumentParser()
parser.add_argument("--output-dir", type=pathlib.Path)
args = parser.parse_args()
root = pathlib.Path(__file__).resolve().parents[1]
temporary = tempfile.TemporaryDirectory(prefix="meter-host-") if args.output_dir is None else None
output = args.output_dir or pathlib.Path(temporary.name)
output.mkdir(parents=True, exist_ok=True)
common = ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined"]
cases = {
    "pulse_logic": ["-Icomponents/pulse_counter/include", "tests/pulse_logic_test.c", "components/pulse_counter/pulse_logic.c", "components/pulse_counter/pulse_observer.c"],
    "pulse_restart": ["-Icomponents/pulse_counter/include", "tests/pulse_restart_test.c", "components/pulse_counter/pulse_restart_control.c"],
    "meter_math": ["-Icomponents/meter_state/include", "tests/meter_math_test.c", "components/meter_state/meter_math.c", "-lm"],
    "meter_correction": ["-Itests/stubs", "-Icomponents/meter_state/include", "tests/meter_correction_test.c", "components/meter_state/meter_correction.c", "components/meter_state/meter_math.c", "-lm"],
    "meter_storage": ["-Itests/stubs", "-Icomponents/meter_state/include", "-Icomponents/meter_storage/include", "-Icomponents/meter_persistence/include", "tests/meter_storage_test.c", "components/meter_state/meter_math.c", "components/meter_state/meter_state.c", "components/meter_storage/meter_storage.c", "-lm"],
}
cases["meter_storage_production"] = ["-DHOST_PRODUCTION", *cases["meter_storage"]]
cases["meter_storage_stress_expiry"] = ["-DHOST_STRESS_EXPIRY", *cases["meter_storage"]]
cases["meter_persistence"] = ["-Itests/stubs", "-Icomponents/meter_persistence/include", "tests/meter_persistence_test.c", "components/meter_persistence/meter_persistence.c"]
for name, sources in cases.items():
    binary = output / name
    subprocess.run([*common, *sources, "-o", str(binary)], cwd=root, check=True)
    subprocess.run([str(binary)], cwd=root, check=True)
    print(name + ": PASS", flush=True)
subprocess.run(["python3", "-m", "unittest", "discover", "-s", "tests", "-p", "test_*.py", "-v"], cwd=root, check=True)
if temporary:
    temporary.cleanup()
