import hashlib
import json
import os
from pathlib import Path
import struct
import tempfile
import unittest
import subprocess
import sys
from unittest.mock import patch

from tools.migrate_managed import migrate, validate_build


def table_bytes(parts):
    raw = b"".join(struct.pack("<HBBII16sI", 0x50AA, kind, subtype, offset, size, name.encode(), 0)
                   for name, kind, subtype, offset, size in parts)
    raw += b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(raw, usedforsecurity=False).digest()
    return raw + b"\xff" * (0xC00 - len(raw))


class MigrationTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.build = self.root / "build"
        self.build.mkdir()
        self.parts = [("nvs", 1, 2, 0x9000, 0x6000), ("phy_init", 1, 1, 0xF000, 0x1000),
                      ("otadata", 1, 0, 0x10000, 0x2000), ("audit", 1, 0x40, 0x12000, 0x43000),
                      ("ota_0", 0, 0x10, 0x60000, 0x1D0000), ("ota_1", 0, 0x11, 0x230000, 0x1D0000)]
        self.arguments = {"flash_settings": {"flash_mode": "dio", "flash_size": "4MB", "flash_freq": "80m"},
                          "extra_esptool_args": {"chip": "esp32c3"},
                          "flash_files": {"0x0": "boot.bin", "0x8000": "table.bin", "0x10000": "ota.bin", "0x60000": "app.bin"},
                          "partition-table": {"offset": "0x8000", "file": "table.bin", "encrypted": "false"},
                          "app": {"offset": "0x60000", "file": "app.bin", "encrypted": "false"}}
        (self.build / "boot.bin").write_bytes(b"\xe9" * 64)
        (self.build / "app.bin").write_bytes(b"\xe9" * 64)
        (self.build / "ota.bin").write_bytes(b"\xff" * 0x2000)
        self.save()

    def save(self):
        (self.build / "table.bin").write_bytes(table_bytes(self.parts))
        (self.build / "flasher_args.json").write_text(json.dumps(self.arguments))

    def source_image(self, parts=None):
        image = bytearray(b"U" * 0x400000)
        table = table_bytes(self.parts if parts is None else parts)
        image[0x8000:0x9000] = table + b"\xff" * (0x1000 - len(table))
        return bytes(image)

    def identity(self):
        mac = ":".join(f"{byte:02x}" for byte in (2, 0, 0, 0, 0, 1))
        return f"MAC: {mac}\nDetected flash size: 4MB\n"

    def test_accepts_compatible_ota_layout(self):
        result = validate_build(self.build)
        self.assertEqual(result["app_offset"], 0x60000)

    def test_rejects_moved_counter_partition(self):
        self.parts[0] = ("nvs", 1, 2, 0x9000, 0x7000)
        self.save()
        with self.assertRaises(ValueError):
            validate_build(self.build)

    def test_rejects_factory_app_or_nvs_write(self):
        self.arguments["app"]["offset"] = "0x10000"
        self.save()
        with self.assertRaises(ValueError):
            validate_build(self.build)
        self.arguments["app"]["offset"] = "0x60000"
        self.arguments["flash_files"]["0x9000"] = "app.bin"
        self.save()
        with self.assertRaises(ValueError):
            validate_build(self.build)

    def test_rejects_path_escape(self):
        (self.root / "outside.bin").write_bytes(b"private")
        self.arguments["flash_files"]["0x0"] = "../outside.bin"
        self.save()
        with self.assertRaises(ValueError):
            validate_build(self.build)

    def test_rejects_bad_partition_checksum(self):
        data = bytearray((self.build / "table.bin").read_bytes())
        data[8] ^= 1
        (self.build / "table.bin").write_bytes(data)
        with self.assertRaises(ValueError):
            validate_build(self.build)

    def test_backup_precedes_write_and_is_private(self):
        backup = self.root / "backup"
        image = self.source_image([self.parts[0], self.parts[1], ("factory", 0, 0, 0x10000, 0x200000)])
        stages = []

        def runner(arguments, cwd, log):
            if "flash_id" in arguments:
                stages.append("identify")
                return self.identity()
            if "get_security_info" in arguments:
                stages.append("security")
                return "Secure Boot: Disabled\nFlash Encryption: Disabled\n"
            if "read_flash" in arguments:
                start = int(arguments[arguments.index("read_flash") + 1], 0)
                stages.append("read" if start == 0 else "verify")
                Path(arguments[-1]).write_bytes(image if start == 0 else image[0x9000:0xF000])
                return ""
            if "read_mac" in arguments:
                stages.append("reset")
                return ""
            self.assertIn("write_flash", arguments)
            self.assertEqual((backup / "flash-before.bin").read_bytes(), image)
            self.assertEqual((backup / "nvs-before.bin").read_bytes(), image[0x9000:0xF000])
            self.assertEqual(os.stat(backup / "flash-before.bin").st_mode & 0o077, 0)
            self.assertEqual(os.stat(backup / "nvs-before.bin").st_mode & 0o077, 0)
            self.assertNotIn("erase_flash", arguments)
            stages.append("write")
            return ""

        migrate(self.build, "/dev/ttyTEST", backup, runner=runner)
        self.assertEqual(stages, ["identify", "security", "read", "write", "verify", "reset"])

    def test_incomplete_backup_never_flashes(self):
        stages = []

        def runner(arguments, cwd, log):
            if "flash_id" in arguments:
                return self.identity()
            if "get_security_info" in arguments:
                return "Secure Boot: Disabled\nFlash Encryption: Disabled\n"
            if "read_flash" in arguments:
                Path(arguments[-1]).write_bytes(b"truncated")
                return ""
            stages.append("write")

        with self.assertRaises(ValueError):
            migrate(self.build, "/dev/ttyTEST", self.root / "backup", runner=runner)
        self.assertEqual(stages, [])

    def test_legacy_flash_helper_refuses_managed_layout(self):
        (self.build / "flash_args").write_text("not used")
        helper = Path(__file__).resolve().parents[1] / "tools" / "flash_build.py"
        result = subprocess.run([sys.executable, str(helper), str(self.build), "--port", "/dev/ttyTEST"], capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("migrate_managed.py", result.stderr)

    def test_unknown_security_never_reads_or_writes_flash(self):
        stages = []

        def runner(arguments, cwd, log):
            if "flash_id" in arguments:
                return self.identity()
            if "get_security_info" in arguments:
                return "Secure Boot: Enabled\nFlash Encryption: Disabled\n"
            stages.append("unexpected")

        with self.assertRaises(ValueError):
            migrate(self.build, "/dev/ttyTEST", self.root / "backup", runner=runner)
        self.assertEqual(stages, [])

    def test_failed_nvs_verification_does_not_start_application(self):
        image = self.source_image()
        reset = []

        def runner(arguments, cwd, log):
            if "flash_id" in arguments:
                return self.identity()
            if "get_security_info" in arguments:
                return "Secure Boot: Disabled\nFlash Encryption: Disabled\n"
            if "read_flash" in arguments:
                start = int(arguments[arguments.index("read_flash") + 1], 0)
                Path(arguments[-1]).write_bytes(image if start == 0 else b"X" * 0x6000)
            if "read_mac" in arguments:
                reset.append(True)
            return ""

        with self.assertRaises(ValueError):
            migrate(self.build, "/dev/ttyTEST", self.root / "backup", runner=runner)
        self.assertEqual(reset, [])

    def test_requires_full_erased_initial_otadata(self):
        for invalid in (b"\0", b"\xff", b"\0" * 0x2000):
            with self.subTest(size=len(invalid)):
                (self.build / "ota.bin").write_bytes(invalid)
                with self.assertRaises(ValueError):
                    validate_build(self.build)

    def test_rejects_source_layout_with_counter_nvs_elsewhere(self):
        image = self.source_image([("nvs", 1, 2, 0x10000, 0x6000), ("phy_init", 1, 1, 0xF000, 0x1000),
                                   ("factory", 0, 0, 0x20000, 0x100000)])
        writes = []

        def runner(arguments, cwd, log):
            if "flash_id" in arguments:
                return self.identity()
            if "get_security_info" in arguments:
                return "Secure Boot: Disabled\nFlash Encryption: Disabled\n"
            if "read_flash" in arguments:
                start = int(arguments[arguments.index("read_flash") + 1], 0)
                Path(arguments[-1]).write_bytes(image if start == 0 else image[0x9000:0xF000])
            if "write_flash" in arguments:
                writes.append(True)
            return ""

        with self.assertRaises(ValueError):
            migrate(self.build, "/dev/ttyTEST", self.root / "backup", runner=runner)
        self.assertEqual(writes, [])

    def interrupted(self):
        original = self.source_image()
        first = self.root / "interrupted"

        def runner(arguments, cwd, log):
            if "flash_id" in arguments:
                return self.identity()
            if "get_security_info" in arguments:
                return "Secure Boot: Disabled\nFlash Encryption: Disabled\n"
            if "read_flash" in arguments:
                Path(arguments[-1]).write_bytes(original)
            if "write_flash" in arguments:
                raise RuntimeError("Simulated USB interruption")
            return ""

        with self.assertRaises(RuntimeError):
            migrate(self.build, "/dev/ttyTEST", first, runner=runner)
        self.assertEqual(json.loads((first / "manifest.json").read_text())["stage"], "backup_complete")
        return first / "manifest.json", original

    def test_explicit_recovery_preserves_current_not_old_nvs(self):
        manifest, original = self.interrupted()
        current = bytearray(original)
        current[0x8000:0x9000] = b"\0" * 0x1000
        current[0x9000:0xF000] = b"N" * 0x6000

        def runner(arguments, cwd, log):
            if "flash_id" in arguments:
                return self.identity()
            if "get_security_info" in arguments:
                return "Secure Boot: Disabled\nFlash Encryption: Disabled\n"
            if "read_flash" in arguments:
                start = int(arguments[arguments.index("read_flash") + 1], 0)
                Path(arguments[-1]).write_bytes(current if start == 0 else current[0x9000:0xF000])
            return ""

        recovered = self.root / "recovered"
        migrate(self.build, "/dev/ttyTEST", recovered, runner=runner, recovery_manifest=manifest)
        self.assertEqual((recovered / "nvs-before.bin").read_bytes(), b"N" * 0x6000)
        self.assertTrue(json.loads((recovered / "manifest.json").read_text())["nvs_unchanged_before_boot"])

    def test_recovery_rejects_another_device(self):
        manifest, _ = self.interrupted()
        other_mac = ":".join(f"{byte:02x}" for byte in (2, 0, 0, 0, 0, 2))
        writes = []

        def other_device(arguments, cwd, log):
            if "flash_id" in arguments:
                return f"MAC: {other_mac}\nDetected flash size: 4MB\n"
            writes.append(True)
            return ""

        with self.assertRaises(ValueError):
            migrate(self.build, "/dev/ttyTEST", self.root / "wrong-device", runner=other_device, recovery_manifest=manifest)
        self.assertEqual(writes, [])

    def test_build_replacement_during_backup_cannot_change_flashed_image(self):
        original_app = (self.build / "app.bin").read_bytes()
        image = self.source_image()

        def runner(arguments, cwd, log):
            if "flash_id" in arguments:
                return self.identity()
            if "get_security_info" in arguments:
                (self.build / "app.bin").write_bytes(b"\xe9" + b"N" * 63)
                return "Secure Boot: Disabled\nFlash Encryption: Disabled\n"
            if "read_flash" in arguments:
                start = int(arguments[arguments.index("read_flash") + 1], 0)
                Path(arguments[-1]).write_bytes(image if start == 0 else image[0x9000:0xF000])
            if "write_flash" in arguments:
                actual_app = Path(arguments[arguments.index("0x60000") + 1]).read_bytes()
                self.assertEqual(actual_app, original_app)
            return ""

        migrate(self.build, "/dev/ttyTEST", self.root / "snapshot", runner=runner)

    def test_recovery_backup_and_directory_are_synced_before_flash(self):
        backup = self.root / "durable"
        image = self.source_image()
        synced = set()
        actual_fsync = os.fsync

        def fsync(descriptor):
            synced.add(Path(os.readlink(f"/proc/self/fd/{descriptor}")).resolve())
            return actual_fsync(descriptor)

        def runner(arguments, cwd, log):
            if "flash_id" in arguments:
                return self.identity()
            if "get_security_info" in arguments:
                return "Secure Boot: Disabled\nFlash Encryption: Disabled\n"
            if "read_flash" in arguments:
                start = int(arguments[arguments.index("read_flash") + 1], 0)
                Path(arguments[-1]).write_bytes(image if start == 0 else image[0x9000:0xF000])
            if "write_flash" in arguments:
                self.assertIn(backup.resolve(), synced)
                self.assertIn(backup.parent.resolve(), synced)
                self.assertIn((backup / "flash-before.bin").resolve(), synced)
                self.assertIn((backup / "nvs-before.bin").resolve(), synced)
            return ""

        with patch("tools.migrate_managed.os.fsync", side_effect=fsync):
            migrate(self.build, "/dev/ttyTEST", backup, runner=runner)

    def test_recovery_cannot_override_valid_incompatible_layout(self):
        manifest, _ = self.interrupted()
        writes = []
        incompatible = self.source_image([("nvs", 1, 2, 0x10000, 0x6000), ("phy_init", 1, 1, 0xF000, 0x1000),
                                          ("factory", 0, 0, 0x20000, 0x100000)])

        def changed_layout(arguments, cwd, log):
            if "flash_id" in arguments:
                return self.identity()
            if "get_security_info" in arguments:
                return "Secure Boot: Disabled\nFlash Encryption: Disabled\n"
            if "read_flash" in arguments:
                Path(arguments[-1]).write_bytes(incompatible)
            if "write_flash" in arguments:
                writes.append(True)
            return ""

        with self.assertRaises(ValueError):
            migrate(self.build, "/dev/ttyTEST", self.root / "wrong-layout", runner=changed_layout, recovery_manifest=manifest)
        self.assertEqual(writes, [])


if __name__ == "__main__":
    unittest.main()
