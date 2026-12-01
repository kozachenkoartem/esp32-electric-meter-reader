"""Проверяемая USB-миграция с приватной копией flash и сохранением основной NVS."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys

FLASH_BYTES = 0x400000
NVS_OFFSET = 0x9000
NVS_BYTES = 0x6000
APP_OFFSET = 0x60000
SLOT_BYTES = 0x1D0000
EXPECTED = {
    "nvs": (1, 2, NVS_OFFSET, NVS_BYTES),
    "phy_init": (1, 1, 0xF000, 0x1000),
    "otadata": (1, 0, 0x10000, 0x2000),
    "ota_0": (0, 0x10, APP_OFFSET, SLOT_BYTES),
    "ota_1": (0, 0x11, 0x230000, SLOT_BYTES),
}
REPO = Path(__file__).resolve().parents[1]


def _file(build, name):
    path = (build / name).resolve()
    if not path.is_relative_to(build) or not path.is_file():
        raise ValueError("Build file is missing or outside the build directory")
    return path


def _partitions(data):
    if not data or len(data) > 0x1000 or len(data) % 32:
        raise ValueError("Invalid partition table size")
    result = {}
    checksum = False
    for offset in range(0, len(data), 32):
        record = data[offset:offset + 32]
        magic = struct.unpack_from("<H", record)[0]
        if magic == 0xEBEB:
            if record[:16] != b"\xeb\xeb" + b"\xff" * 14 or record[16:] != hashlib.md5(data[:offset], usedforsecurity=False).digest():
                raise ValueError("Partition table checksum mismatch")
            if data[offset + 32:] != b"\xff" * (len(data) - offset - 32):
                raise ValueError("Unexpected bytes after partition checksum")
            checksum = True
            break
        if magic != 0x50AA:
            raise ValueError("Invalid partition record")
        _, kind, subtype, address, size, label, flags = struct.unpack("<HBBII16sI", record)
        name = label.split(b"\0", 1)[0].decode("ascii")
        if name in result or flags or not size or address % 4096 or address + size > FLASH_BYTES:
            raise ValueError("Invalid, encrypted or duplicate partition")
        result[name] = (kind, subtype, address, size)
    if not checksum:
        raise ValueError("Partition checksum is required")
    end = 0
    for _, _, address, size in sorted(result.values(), key=lambda item: item[2]):
        if address < end:
            raise ValueError("Partitions overlap")
        end = address + size
    return result


def validate_build(directory):
    build = Path(directory).resolve()
    args = json.loads((build / "flasher_args.json").read_text())
    if args.get("flash_settings") != {"flash_mode": "dio", "flash_size": "4MB", "flash_freq": "80m"}:
        raise ValueError("Expected the approved DIO/80MHz/4MiB build settings")
    if args.get("extra_esptool_args", {}).get("chip") != "esp32c3":
        raise ValueError("Expected ESP32-C3 build")
    files = {int(offset, 0): _file(build, name) for offset, name in args["flash_files"].items()}
    if set(files) != {0, 0x8000, 0x10000, APP_OFFSET}:
        raise ValueError("Migration may write only bootloader, table, otadata and ota_0")
    for label, expected_offset in (("app", APP_OFFSET), ("partition-table", 0x8000)):
        item = args[label]
        if int(item["offset"], 0) != expected_offset or _file(build, item["file"]) != files[expected_offset] or str(item.get("encrypted", "false")).lower() not in ("false", "0"):
            raise ValueError("Inconsistent or encrypted flash metadata")
    parts = _partitions(files[0x8000].read_bytes())
    if any(parts.get(name) != value for name, value in EXPECTED.items()):
        raise ValueError("Layout does not preserve NVS/PHY or match the approved OTA slots")
    extras = {name: value for name, value in parts.items() if name not in EXPECTED}
    normal = {"audit": (1, 0x40, 0x12000, 0x43000)}
    probe = {"nvs_probe": (1, 2, 0x12000, 0x6000), "reserved": (1, 0x40, 0x18000, 0x3D000)}
    if extras not in (normal, probe):
        raise ValueError("Unexpected partition outside the approved management layout")
    limits = {0: 0x8000, 0x8000: 0x1000, 0x10000: 0x2000, APP_OFFSET: SLOT_BYTES}
    for offset, path in files.items():
        if not 0 < path.stat().st_size <= limits[offset]:
            raise ValueError("Flash file exceeds its permitted region")
    if files[0x10000].read_bytes() != b"\xff" * 0x2000:
        raise ValueError("Initial otadata must erase both complete selector sectors")
    if files[APP_OFFSET].read_bytes()[0] != 0xE9:
        raise ValueError("Application is not an ESP image")
    return {"build": build, "files": files, "app_offset": APP_OFFSET, "partitions": parts}


def _source_layout(image):
    if image == b"\xff" * FLASH_BYTES:
        return "blank"
    parts = _partitions(image[0x8000:0x9000])
    base = {name: EXPECTED[name] for name in ("nvs", "phy_init")}
    if any(parts.get(name) != value for name, value in base.items()):
        raise ValueError("Source NVS/PHY locations are incompatible; no flash writes permitted")
    if set(parts) == {"nvs", "phy_init", "factory"}:
        if parts["factory"] in ((0, 0, 0x10000, 0x100000), (0, 0, 0x10000, 0x200000)):
            return "legacy_factory"
    if any(parts.get(name) != value for name, value in EXPECTED.items()):
        raise ValueError("Unsupported source partition layout")
    extras = {name: value for name, value in parts.items() if name not in EXPECTED}
    if extras == {"audit": (1, 0x40, 0x12000, 0x43000)}:
        return "managed"
    if extras == {"nvs_probe": (1, 2, 0x12000, 0x6000), "reserved": (1, 0x40, 0x18000, 0x3D000)}:
        return "capacity_probe"
    raise ValueError("Source has unrecognized protected data partitions")


def _table_checksum_valid(data):
    for offset in range(0, len(data), 32):
        record = data[offset:offset + 32]
        if record[:16] == b"\xeb\xeb" + b"\xff" * 14 and record[16:] == hashlib.md5(data[:offset], usedforsecurity=False).digest():
            return True
    return False


def _images(checked):
    return {hex(offset): hashlib.sha256(path.read_bytes()).hexdigest() for offset, path in checked["files"].items()}


def _sync_file(path):
    with path.open("rb") as source:
        os.fsync(source.fileno())


def _sync_directory(path):
    descriptor = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(descriptor)
    finally:
        os.close(descriptor)


def _freeze_images(checked, backup):
    destination = backup / "images"
    destination.mkdir(mode=0o700)
    files = {}
    for offset, source in checked["files"].items():
        path = destination / f"image-{offset:x}.bin"
        path.write_bytes(source.read_bytes())
        path.chmod(0o400)
        _sync_file(path)
        files[hex(offset)] = path.name
    arguments = {"flash_settings": {"flash_mode": "dio", "flash_size": "4MB", "flash_freq": "80m"},
                 "extra_esptool_args": {"chip": "esp32c3"}, "flash_files": files,
                 "app": {"offset": hex(APP_OFFSET), "file": files[hex(APP_OFFSET)], "encrypted": "false"},
                 "partition-table": {"offset": "0x8000", "file": files["0x8000"], "encrypted": "false"}}
    metadata = destination / "flasher_args.json"
    metadata.write_text(json.dumps(arguments))
    metadata.chmod(0o400)
    _sync_file(metadata)
    _sync_directory(destination)
    return validate_build(destination)


def _recovery_proof(path, device, images):
    path = Path(path).resolve()
    manifest = json.loads(path.read_text())
    if manifest.get("device_sha256") != device or manifest.get("images_sha256") != images:
        raise ValueError("Recovery manifest belongs to another device or another image set")
    full = (path.parent / "flash-before.bin").read_bytes()
    if len(full) != FLASH_BYTES or hashlib.sha256(full).hexdigest() != manifest.get("flash_before_sha256"):
        raise ValueError("Original migration backup is incomplete or changed")
    _source_layout(full)


def _manifest(path, value):
    temporary = path.with_suffix(".tmp")
    with temporary.open("w") as output:
        output.write(json.dumps(value, indent=2) + "\n")
        output.flush()
        os.fsync(output.fileno())
    temporary.replace(path)
    _sync_directory(path.parent)


def _run(arguments, cwd, log):
    with Path(log).open("wb") as output:
        result = subprocess.run(arguments, cwd=cwd, stdout=output, stderr=subprocess.STDOUT, timeout=180)
    if result.returncode:
        raise RuntimeError(f"Device command failed; inspect private log {log}")
    return Path(log).read_text(errors="replace")


def migrate(directory, port, backup_directory, runner=_run, recovery_manifest=None):
    checked = validate_build(directory)
    backup = Path(backup_directory).resolve()
    if backup.is_relative_to(REPO):
        raise ValueError("Private flash backups must be outside the source checkout")
    if not backup.parent.is_dir():
        raise ValueError("Backup parent directory does not exist")
    previous_umask = os.umask(0o077)
    try:
        backup.mkdir(mode=0o700)
        _sync_directory(backup.parent)
        checked = _freeze_images(checked, backup)
        base = [sys.executable, "-m", "esptool", "--chip", "esp32c3", "--port", port, "-b", "460800"]

        def command(name, tail, after="no_reset"):
            return runner([*base, "--after", after, *tail], checked["build"], backup / (name + ".log"))

        identified = command("identify", ["flash_id"])
        if not re.search(r"Detected flash size:\s*4MB\b", identified, re.IGNORECASE):
            raise ValueError("The connected device is not the expected 4MiB target")
        identity = re.search(r"\bMAC:\s*([0-9a-f]{2}(?::[0-9a-f]{2}){5})\b", identified, re.IGNORECASE)
        if not identity:
            raise ValueError("Device identity could not be verified")
        device = hashlib.sha256(identity[1].lower().encode()).hexdigest()
        images = _images(checked)
        if recovery_manifest:
            _recovery_proof(recovery_manifest, device, images)
        security = command("security", ["get_security_info"])
        for feature in (r"Secure Boot(?:\s*\([^)]*\))?", r"Flash Encryption"):
            if not re.search(feature + r":\s*Disabled\b", security, re.IGNORECASE):
                raise ValueError("Target security settings are enabled or unknown; migration stopped")
        full = backup / "flash-before.bin"
        command("backup", ["read_flash", "0x0", hex(FLASH_BYTES), str(full)])
        if full.stat().st_size != FLASH_BYTES:
            raise ValueError("Full flash backup is incomplete; nothing was flashed")
        full.chmod(0o600)
        _sync_file(full)
        original = full.read_bytes()
        try:
            source_layout = _source_layout(original)
        except ValueError:
            # Разрешаем только повреждённую таблицу прерванной известной миграции.
            # Валидную, но несовместимую разметку recovery-флаг не обходит.
            if not recovery_manifest or _table_checksum_valid(original[0x8000:0x9000]):
                raise
            source_layout = "interrupted_recovery"
        preserved = original[NVS_OFFSET:NVS_OFFSET + NVS_BYTES]
        (backup / "nvs-before.bin").write_bytes(preserved)
        _sync_file(backup / "nvs-before.bin")
        manifest = {"app_offset": APP_OFFSET, "source_layout": source_layout, "device_sha256": device,
                    "images_sha256": images, "stage": "backup_complete",
                    "application_sha256": images[hex(APP_OFFSET)],
                    "flash_before_sha256": hashlib.sha256(original).hexdigest(),
                    "nvs_sha256": hashlib.sha256(preserved).hexdigest()}
        _manifest(backup / "manifest.json", manifest)
        write = ["write_flash", "--flash_mode", "dio", "--flash_size", "4MB", "--flash_freq", "80m"]
        for offset, path in sorted(checked["files"].items()):
            write += [hex(offset), str(path)]
        command("flash", write)
        after = backup / "nvs-after.bin"
        command("verify-nvs", ["read_flash", hex(NVS_OFFSET), hex(NVS_BYTES), str(after)])
        if after.read_bytes() != preserved:
            raise ValueError("NVS preservation verification failed; device left in download mode")
        _sync_file(after)
        manifest.update(stage="nvs_verified", nvs_unchanged_before_boot=True)
        _manifest(backup / "manifest.json", manifest)
        command("start", ["read_mac"], after="watchdog_reset")
        return manifest
    finally:
        os.umask(previous_umask)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("--port")
    parser.add_argument("--execute", action="store_true")
    parser.add_argument("--backup-dir", type=Path)
    parser.add_argument("--recover-from", type=Path, help="Original pre-write manifest from the interrupted migration")
    args = parser.parse_args()
    checked = validate_build(args.build)
    print(f"Validated ESP32-C3 layout; application {checked['files'][APP_OFFSET].stat().st_size}/{SLOT_BYTES} bytes")
    if not args.execute:
        print("Validation only; no device accessed")
        return
    if args.backup_dir is None:
        parser.error("--backup-dir is required for migration")
    port = args.port
    if not port:
        from serial.tools import list_ports
        ports = [item.device for item in list_ports.comports() if item.vid == 0x303A and item.pid == 0x1001]
        if len(ports) != 1:
            parser.error("Expected one ESP USB/JTAG device; specify --port")
        port = ports[0]
    migrate(args.build, port, args.backup_dir, recovery_manifest=args.recover_from)
    print("Migration complete; NVS preserved, private backups retained")


if __name__ == "__main__":
    main()
