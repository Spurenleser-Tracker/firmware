import hashlib
import json
from pathlib import Path
import tempfile
import unittest

from package_firmware import ROOT, package


class PackageTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.directory = Path(self.temporary.name)
        self.build = self.directory / "build"
        self.build.mkdir()
        source = ROOT / "build"
        self.args = json.loads((source / "flasher_args.json").read_text())
        for role in ("app", "bootloader", "partition-table", "otadata"):
            name = self.args[role]["file"]
            target = self.build / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes((source / name).read_bytes())
        self.save_args()
        self.output = self.directory / "output"

    def save_args(self):
        (self.build / "flasher_args.json").write_text(json.dumps(self.args))

    def test_public_bundle_checksums_and_update_write_ranges(self):
        package(self.build, self.output, "a" * 40)
        manifest = json.loads((self.output / "manifest.json").read_text())
        parts = manifest["builds"][0]["parts"]
        self.assertEqual([part["offset"] for part in parts], [0x10000, 0x510000])
        self.assertEqual(manifest["partition_table"]["offset"], 0x8000)
        install = json.loads((self.output / "manifest-install.json").read_text())
        self.assertEqual(len(install["builds"][0]["parts"]), 4)
        for part in install["builds"][0]["parts"]:
            data = (self.output / part["path"]).read_bytes()
            self.assertEqual(hashlib.sha256(data).hexdigest(), part["sha256"])
            self.assertEqual(len(data), part["size"])
        for line in (self.output / "SHA256SUMS").read_text().splitlines():
            digest, name = line.split("  ", 1)
            self.assertEqual(digest, hashlib.sha256((self.output / name).read_bytes()).hexdigest())
        self.assertEqual(len(list(self.output.rglob("*.bin"))), 4)

    def test_wrong_board_is_rejected(self):
        path = self.build / self.args["app"]["file"]
        image = bytearray(path.read_bytes())
        image[296] = ord("X")
        path.write_bytes(image)
        with self.assertRaisesRegex(ValueError, "board_id"):
            package(self.build, self.output, "a" * 40)
        self.assertFalse(self.output.exists())

    def test_overlapping_nvs_write_is_rejected(self):
        self.args["app"]["offset"] = "0x9000"
        self.save_args()
        with self.assertRaisesRegex(ValueError, "address"):
            package(self.build, self.output, "a" * 40)

    def test_missing_binary_is_rejected(self):
        (self.build / self.args["otadata"]["file"]).unlink()
        with self.assertRaises(FileNotFoundError):
            package(self.build, self.output, "a" * 40)

    def test_incorrect_flash_header_is_rejected(self):
        path = self.build / self.args["bootloader"]["file"]
        image = bytearray(path.read_bytes())
        image[3] = 0x20
        path.write_bytes(image)
        with self.assertRaisesRegex(ValueError, "16 MB"):
            package(self.build, self.output, "a" * 40)

    def test_incorrect_partition_layout_is_rejected(self):
        path = self.build / self.args["partition-table"]["file"]
        table = bytearray(path.read_bytes())
        table[5] = 0
        path.write_bytes(table)
        with self.assertRaisesRegex(ValueError, "Partition table"):
            package(self.build, self.output, "a" * 40)

    def test_incorrect_partition_checksum_is_rejected(self):
        path = self.build / self.args["partition-table"]["file"]
        table = bytearray(path.read_bytes())
        table[7 * 32 + 16] ^= 1
        path.write_bytes(table)
        with self.assertRaisesRegex(ValueError, "checksum"):
            package(self.build, self.output, "a" * 40)

    def test_duplicate_partition_is_rejected(self):
        path = self.build / self.args["partition-table"]["file"]
        table = path.read_bytes()
        path.write_bytes(table[:224] + table[:32] + table[224:])
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            package(self.build, self.output, "a" * 40)


if __name__ == "__main__":
    unittest.main()
