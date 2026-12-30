import hashlib
import json
from pathlib import Path
import tempfile
import unittest

from package_firmware import ROOT, package


class PackageTests(unittest.TestCase):
    board = "tsim"
    source = ROOT / "build"
    flash_mb = 16
    ota = 0x510000
    entries = 7
    table_hash = "011c7b20a6a6825b175aa927efb245e8e25baeb4353e8d0a179da9598adf4578"

    def bundle(self):
        return package(self.build, self.output, "a" * 40, self.board)

    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.directory = Path(self.temporary.name)
        self.build = self.directory / "build"
        self.build.mkdir()
        source = self.source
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
        self.bundle()
        manifest = json.loads((self.output / "manifest.json").read_text())
        parts = manifest["builds"][0]["parts"]
        self.assertEqual([part["offset"] for part in parts], [0x10000, self.ota])
        self.assertEqual(manifest["partition_table"]["offset"], 0x8000)
        self.assertEqual(manifest["partition_table"]["sha256"], self.table_hash,
                         "A changed partition table requires an installer compatibility review")
        install = json.loads((self.output / "manifest-install.json").read_text())
        self.assertEqual([part["offset"] for part in install["builds"][0]["parts"]],
                         [0x1000, 0x8000, 0x10000, self.ota])
        self.assertEqual(manifest["flash_size"], self.flash_mb * 1024 * 1024)
        self.assertEqual(install["board_id"], manifest["board_id"])
        self.assertEqual(install["partition_table"], manifest["partition_table"])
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
            self.bundle()
        self.assertFalse(self.output.exists())

    def test_overlapping_nvs_write_is_rejected(self):
        self.args["app"]["offset"] = "0x9000"
        self.save_args()
        with self.assertRaisesRegex(ValueError, "address"):
            self.bundle()

    def test_missing_binary_is_rejected(self):
        (self.build / self.args["otadata"]["file"]).unlink()
        with self.assertRaises(FileNotFoundError):
            self.bundle()

    def test_incorrect_flash_header_is_rejected(self):
        path = self.build / self.args["bootloader"]["file"]
        image = bytearray(path.read_bytes())
        image[3] ^= 0x60
        path.write_bytes(image)
        with self.assertRaisesRegex(ValueError, f"{self.flash_mb} MB"):
            self.bundle()

    def test_incorrect_partition_layout_is_rejected(self):
        path = self.build / self.args["partition-table"]["file"]
        table = bytearray(path.read_bytes())
        table[5] = 0
        path.write_bytes(table)
        with self.assertRaisesRegex(ValueError, "Partition table"):
            self.bundle()

    def test_incorrect_partition_checksum_is_rejected(self):
        path = self.build / self.args["partition-table"]["file"]
        table = bytearray(path.read_bytes())
        table[self.entries * 32 + 16] ^= 1
        path.write_bytes(table)
        with self.assertRaisesRegex(ValueError, "checksum"):
            self.bundle()

    def test_duplicate_partition_is_rejected(self):
        path = self.build / self.args["partition-table"]["file"]
        table = path.read_bytes()
        end = self.entries * 32
        path.write_bytes(table[:end] + table[:32] + table[end:-32])
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            self.bundle()

    def test_other_board_profile_is_rejected(self):
        other = "tcall" if self.board == "tsim" else "tsim"
        with self.assertRaisesRegex(ValueError, "flash settings"):
            package(self.build, self.output, "a" * 40, other)
        self.assertFalse(self.output.exists())

    def test_nonempty_ota_selection_is_rejected(self):
        (self.build / self.args["otadata"]["file"]).write_bytes(bytes(0x2000))
        with self.assertRaisesRegex(ValueError, "OTA selection"):
            self.bundle()


class TCallPackageTests(PackageTests):
    board = "tcall"
    source = ROOT / "build/tcall"
    flash_mb = 4
    ota = 0xE000
    entries = 6
    table_hash = "7a0156be586dc3f6da3e5c04caf2d87cd9c06a8edbe0c2655cade7b112cabeec"


if __name__ == "__main__":
    unittest.main()
