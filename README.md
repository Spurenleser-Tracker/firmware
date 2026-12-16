# Spurenleser tracker firmware

Spurenleser records GNSS positions, battery readings and modem diagnostics on a
LILYGO T-SIM7000G. The tracker writes events to microSD or internal flash and
uploads them to the Spurenleser backend over cellular HTTPS. The Android app
commissions the tracker over Bluetooth. Authorized users can also query and
configure it by SMS.

The supported board is PCB revision 20200415 with an ESP32-WROVER-E and 16 MiB
flash. Firmware 0.12.0 keeps GSM selected for SMS between exchanges. It prefers
LTE-M or NB-IoT for telemetry, commands and OTA. GSM is the fallback when LTE
registration is unavailable or roaming is disallowed. Connection or HTTPS
transport failures trigger one further exchange over GSM. Explicit HTTP
errors, invalid acknowledgements and storage failures do not trigger this retry.
The modem returns to GSM after the exchange. See
[network selection and validation](docs/runtime.md#cellular-network-selection).

The ESP-IDF project name `spurtrak_tsim7000g_20200415`, OTA signing key ID
`spurtrak-ota-p256-v1` and BLE claim domain `spurtrak-claim` remain in use for
compatibility with existing devices and firmware releases.

## Build and test

Install and activate the ESP-IDF version in [`.idf-version`](.idf-version).
Run these commands from the repository root.

```sh
. /path/to/esp-idf/export.sh
idf.py build
bash tests/run.sh
```

The host tests require a C compiler, OpenSSL development files and the cJSON
source fetched by the ESP-IDF build.
Every successful GitHub Actions run saves a versioned USB firmware bundle and
SHA-256 checksums for 30 days. Open the **Firmware** run and download its artifact.
The latest successful `main` build also publishes the files used by the
[browser installer](https://spurenleser-tracker.github.io/spurenleser/install/).
See [CI artifacts and browser installation](docs/board-setup.md#ci-artifacts-and-browser-installation).
The [board setup guide](docs/board-setup.md) covers provisioning, USB flashing
and hardware checks. Confirm the board revision and the device's existing
firmware before writing flash.

## Documentation

| Guide | What it covers |
| --- | --- |
| [Board setup and testing](docs/board-setup.md) | Pin assignments, SDK setup, automatic registration, USB flashing and hardware checks |
| [Commands and SMS](docs/commands.md) | Owner setup, permissions, atomic configuration changes, message limits and USB logs |
| [BLE protocol](docs/ble-protocol.md) | GATT identifiers, message framing, authentication and cloud onboarding |
| [Tracking, storage and diagnostics](docs/runtime.md) | Power and motion policy, journal limits, cellular exchange, retries and recovery |
| [Signed OTA updates](docs/signed-ota.md) | Board identity, manifest signatures, partition layout, trust bootstrap and rollback |

## Related repositories

- [Spurenleser website](https://spurenleser-tracker.github.io/spurenleser/) describes the system.
- [Spurenleser project](https://github.com/Spurenleser-Tracker/spurenleser) covers the system and board hardware.
- [Spurenleser Android client](https://github.com/Spurenleser-Tracker/android) handles setup and device management.
- [Spurenleser backend](https://github.com/Spurenleser-Tracker/backend) handles device accounts, telemetry, remote commands and firmware releases.
- [Project board](https://github.com/orgs/Spurenleser-Tracker/projects/1) tracks work across repositories.
