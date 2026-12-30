# Spurenleser tracker firmware

Spurenleser records GNSS positions, battery readings and modem diagnostics on
LILYGO T-SIM7000G and T-Call A7670E V1.0 boards. The tracker writes events to
microSD or internal flash. Firmware 0.15.0 exchanges Protobuf telemetry and
commands over TLS on TCP port 18443. Enable the backend device listener
before installation. Registration and OTA use HTTPS. The Android app
commissions the tracker over Bluetooth. Authorized users can also query and
configure it by SMS.

The T-SIM7000G target uses PCB revision 20200415 with an ESP32-WROVER-E and 16 MiB
flash. It keeps GSM selected for SMS between exchanges. It prefers
LTE-M or NB-IoT for telemetry, commands and OTA. GSM is the fallback when LTE
registration is unavailable or roaming is disallowed. Connection or TLS
transport failures trigger one further exchange over GSM. Explicit server
errors, invalid acknowledgements and storage failures do not trigger this retry.
The modem returns to GSM after the exchange. See
[network selection and validation](docs/runtime.md#cellular-network-selection).

The ESP-IDF project name `spurtrak_tsim7000g_20200415`, OTA signing key ID
`spurtrak-ota-p256-v1` and BLE claim domain `spurtrak-claim` remain in use for
compatibility with existing devices and firmware releases.

See [automatic power management](docs/runtime.md#automatic-power-management-0160)
for the optional Auto and Guard schedules, home parking and temporary Live.

## Build and test

Install and activate the ESP-IDF version in [`.idf-version`](.idf-version).
Run these commands from the repository root.

```sh
. /path/to/esp-idf/export.sh
idf.py build
bash tests/run.sh
```

The host tests require a C compiler, OpenSSL development files and the cJSON
source fetched by the ESP-IDF build. They use protobuf-c from ESP-IDF.
For existing builds enable `CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS` in sdkconfig.
Every successful **Firmware** workflow run saves two USB bundles with SHA-256
checksums for 30 days. Choose the artifact for your board, T-SIM7000G PCB
20200415 (16 MiB) or T-Call A7670E V1.0 H700 (4 MiB).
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
- [Issues](https://github.com/Spurenleser-Tracker/firmware/issues)
