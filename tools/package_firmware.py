#!/usr/bin/env python3
"""Package public USB firmware images and browser manifests from an IDF build."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess

ROOT = Path(__file__).resolve().parents[1]
PARTS = {
    "bootloader": (0x1000, 0x7000),
    "partition-table": (0x8000, 0x1000),
    "app": (0x10000, 0x300000),
    "otadata": (0x510000, 0x2000),
}
LAYOUT = {
    "nvs": (1, 2, 0x9000, 0x6000),
    "phy_init": (1, 1, 0xF000, 0x1000),
    "factory": (0, 0, 0x10000, 0x300000),
    "telemetry": (1, 0x40, 0x310000, 0x200000),
    "otadata": (1, 0, 0x510000, 0x2000),
    "ota_0": (0, 0x10, 0x520000, 0x300000),
    "ota_1": (0, 0x11, 0x820000, 0x300000),
}


def string_at(data, offset, size=32):
    return data[offset:offset + size].split(b"\0", 1)[0].decode("ascii")


def package(build, output, commit):
    if not re.fullmatch(r"[0-9a-f]{40}", commit):
        raise ValueError("A full Git commit SHA is required")
    defines = dict(re.findall(r'^#define TRACKER_(\w+) "([^"]+)"',
                             (ROOT / "main/firmware_identity.h").read_text(), re.M))
    release = int(re.findall(r"#define TRACKER_FIRMWARE_RELEASE (\d+)",
                            (ROOT / "main/firmware_identity.h").read_text())[-1])
    identity = {field.lower(): defines[field] for field in
                ("BOARD_ID", "CHIP", "LAYOUT_ID", "PROJECT_NAME")}
    version = defines["FIRMWARE_VERSION"]
    if identity["chip"] != "esp32" or identity["layout_id"] != "tracker_ota_v1":
        raise ValueError("Add a reviewed flash layout before packaging a different board")
    args = json.loads((build / "flasher_args.json").read_text())
    if args["flash_settings"] != {"flash_mode": "dio", "flash_size": "16MB", "flash_freq": "40m"}:
        raise ValueError("Expected the supported board's DIO / 16 MB / 40 MHz flash settings")
    images = {}
    for role, (offset, capacity) in PARTS.items():
        entry = args[role]
        data = (build / entry["file"]).read_bytes()
        if int(entry["offset"], 0) != offset or not 0 < len(data) <= capacity:
            raise ValueError(f"Invalid {role} address or size")
        images[role] = data
    app = images["app"]
    if len(app) < 396 or app[0] != 0xE9 or struct.unpack_from("<H", app, 12)[0] != 0:
        raise ValueError("Expected an ESP32 application image")
    if string_at(app, 48) != version or string_at(app, 80) != identity["project_name"]:
        raise ValueError("Built application version/project does not match the source")
    if app[288:296] != b"SPUROTA1" or struct.unpack_from("<I", app, 392)[0] != release:
        raise ValueError("Built application compatibility descriptor/release does not match")
    for key, offset, size in (("board_id", 296, 48), ("chip", 344, 16), ("layout_id", 360, 32)):
        if string_at(app, offset, size) != identity[key]:
            raise ValueError(f"Built application {key} does not match the source")
    # Web flashing uses the compiled headers without esptool's write-time patching.
    for role in ("bootloader", "app"):
        if images[role][0:1] != b"\xe9" or images[role][2:4] != b"\x02\x40":
            raise ValueError(f"{role} must already specify DIO / 16 MB / 40 MHz")
    if images["otadata"] != b"\xff" * 0x2000:
        raise ValueError("Expected initial OTA selection data for booting the factory app")
    table = images["partition-table"]
    layout = {}
    for offset in range(0, len(table), 32):
        if table[offset:offset + 2] != b"\xaa\x50":
            break
        _, kind, subtype, address, size, label, flags = struct.unpack_from("<HBBII16sI", table, offset)
        if flags:
            raise ValueError("Unexpected partition flags")
        label = label.split(b"\0", 1)[0].decode("ascii")
        if label in layout:
            raise ValueError("Duplicate partition label")
        layout[label] = (kind, subtype, address, size)
    if layout != LAYOUT:
        raise ValueError("Partition table does not match tracker_ota_v1")
    checksum = hashlib.md5(table[:offset], usedforsecurity=False).digest()
    if table[offset:offset + 32] != b"\xeb\xeb" + b"\xff" * 14 + checksum:
        raise ValueError("Partition table checksum is invalid")
    if any(value != 0xFF for value in table[offset + 32:]):
        raise ValueError("Unexpected trailing partition data")
    if output.exists() and any(output.iterdir()):
        raise ValueError("Output directory must be empty")
    destination = output / "releases" / commit
    destination.mkdir(parents=True, exist_ok=True)
    name = f"spurenleser-{identity['board_id']}-{version}-{commit[:12]}"
    parts = {}
    for role, data in images.items():
        path = f"releases/{commit}/{name}-{role}.bin"
        (output / path).write_bytes(data)
        parts[role] = {"path": path, "offset": PARTS[role][0], "size": len(data),
                       "sha256": hashlib.sha256(data).hexdigest()}
    metadata = dict(identity, version=version, release=release, commit=commit,
                    name="Spurenleser", flash_size=16 * 1024 * 1024,
                    partition_table=parts["partition-table"])
    for filename, roles in (("manifest.json", ("app", "otadata")),
                            ("manifest-install.json", tuple(PARTS))):
        manifest = dict(metadata, builds=[{"chipFamily": "ESP32",
                                          "parts": [parts[role] for role in roles]}])
        (output / filename).write_text(json.dumps(manifest, indent=2) + "\n")
    (output / "README.txt").write_text(
        f"Spurenleser {version} / {identity['board_id']} / {identity['layout_id']}\n"
        f"Source commit: {commit}\n\n"
        "Public USB images only. No device credentials or OTA signature are included.\n"
        "manifest.json updates an existing matching layout (app + OTA selection).\n"
        "manifest-install.json installs the bootloader and partition table as well.\n"
        "Do not merge images across gaps or erase flash: NVS and telemetry occupy those gaps.\n"
        "Use the browser installer: https://spurenleser-tracker.github.io/spurenleser/install/\n"
        "Firmware 0.12.0+ generates keys; configure the owner and network by SMS or Android, then claim the board.\n"
        "Verify this bundle with: sha256sum -c SHA256SUMS\n")
    checksums = [f"{hashlib.sha256(path.read_bytes()).hexdigest()}  {path.relative_to(output).as_posix()}"
                 for path in sorted(output.rglob("*")) if path.is_file()]
    (output / "SHA256SUMS").write_text("\n".join(checksums) + "\n")
    return name


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument("--output", type=Path, default=ROOT / "build/artifact")
    parser.add_argument("--commit", default=os.environ.get("GITHUB_SHA"))
    arguments = parser.parse_args()
    commit = arguments.commit or subprocess.check_output(
        ["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
    name = package(arguments.build, arguments.output, commit)
    if os.environ.get("GITHUB_OUTPUT"):
        with open(os.environ["GITHUB_OUTPUT"], "a") as output:
            output.write(f"name={name}\n")
    print(name)


if __name__ == "__main__":
    main()
