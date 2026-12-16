# Signed OTA updates

Firmware 0.10.3 checks for updates and downloads images over the existing
cellular HTTPS connection. LTE-M or NB-IoT is preferred, with GSM fallback.
An HTTPS transport failure triggers at most one GSM exchange retry. A partial
image is aborted and downloaded again from the beginning after a new manifest
check. Signature, compatibility, size, hash and power failures do not trigger
this network retry. The modem returns to GSM after completion or failure.
It requires external power or a fresh battery estimate strictly above 70%.
Power is checked again during download. The tracker finishes or aborts the
OTA operation before it can enter deep sleep.

## Image compatibility and signatures

| Field | Firmware 0.10.3 |
| --- | --- |
| Board | `lilygo_t_sim7000g_20200415` |
| Chip | `esp32` |
| Partition layout | `tracker_ota_v1` |
| ESP-IDF project | `spurtrak_tsim7000g_20200415` |
| Release number | `1003` |

Keep the CMake project version and `main/firmware_identity.h` aligned when
building a new release. Each hardware target needs its own identity and a
matching board catalog entry. See the [backend publishing guide](https://github.com/Spurenleser-Tracker/backend/blob/main/firmware/README.md).

The server manifest supplies these signing fields.

| Field | Format |
| --- | --- |
| `signature_algorithm` | `ecdsa-p256-sha256` |
| `key_id` | `spurtrak-ota-p256-v1` |
| `signature` | 128 lowercase hex characters encoding the 32-byte `r` then the 32-byte `s`, both in big-endian order |

Before downloading, PSA Crypto verifies the detached signature over the
application image's SHA-256 digest using the SEC1 public key compiled into
`main/ota_signing_key.h`. Missing or invalid signatures reject the update.
The tracker takes the image from the configured HTTPS server origin and
checks the length, SHA-256 digest, ESP32 header, project, version, embedded
board and layout descriptor, and release number. These checks bind
compatibility to the signed binary.

The publisher and backend pin the matching public key. Keep the private key
and its backup outside all repositories and off the serving host. Either sign
locally or supply a detached signature to the publisher. Replacing the pinned
key requires a trusted provisioning path such as USB. This update verification
runs inside the application. The board uses neither hardware secure boot nor
flash encryption.

## Partition layout

| Partition | Offset | Size |
| --- | --- | --- |
| NVS | `0x9000` | 24 KiB |
| PHY | `0xf000` | 4 KiB |
| Factory application | `0x10000` | 3 MiB |
| Telemetry journal | `0x310000` | 2 MiB |
| OTA selection data | `0x510000` | 8 KiB |
| OTA slot 0 | `0x520000` | 3 MiB |
| OTA slot 1 | `0x820000` | 3 MiB |

## USB bootstrap and rollback

Back up existing flash before writing an installed tracker. Pre-OTA devices
need the matching bootloader, partition table, factory application and initial
OTA selection data over USB. Preserve NVS and the telemetry partition.

The trust bootstrap from unsigned 0.8.0 to signed 0.9.0 or later also uses USB.
Version 0.8.0
does not enforce signatures. Check the running partition first because
writing only the factory slot leaves a selected OTA slot active. Use the
existing layout and preserve NVS and journal data. Verify the running release
after reboot. Use the authenticated OTA path for subsequent updates.

The updater writes the inactive slot and switches boot selection after the
complete image passes validation. Failed transfers leave the active application
in place and can be retried on a later cellular cycle. The download has a
ten-minute budget. A watchdog restarts the previous application when an HTTP
operation stalls.

After restarting, the new application must initialize storage and the modem
within 180 seconds to confirm the boot. GSM registration is not required for
confirmation. If the application fails startup, bootloader rollback selects
the previous image. The device remembers the failed release and suppresses
it on subsequent checks.
