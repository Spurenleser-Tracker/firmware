# Board setup and testing

## T-Call A7670E V1.0 (H700, 4 MiB)

Use ESP-IDF 6.1 and a separate build directory from the repository root.

    idf.py -B build/tcall -DTRACKER_TCALL=ON -DSDKCONFIG="$PWD/build/tcall/sdkconfig" -DSDKCONFIG_DEFAULTS=sdkconfig.tcall build

Check the V1.0 silkscreen before connecting. V1.1 uses different GPIOs.
TX26, RX25, DTR14, PWRKEY4, LED12. External power only. No deep sleep,
microSD or battery ADC. The local profile prints coordinates over USB.
The modem stays in automatic LTE/GSM mode for SMS and PPP. The A7670E
uses CGNSSINFO, GNSS mode 3 and local hot start. From 0.16.1 the configured
T-Call also requests [A-GPS assistance](runtime.md#t-call-a-gps) over the
SIM after a minute without a 3D fix. This can use metered data and expose
device identifiers or approximate location to the modem's external service.

The board ID is `lilygo_t_call_a7670_v1_0`, layout `tcall_ota_4m_v1`.
The two OTA slots are 1280 KiB each. For first conversion, back up all
4 MiB, verify the existing NVS and OTA offsets against partitions-tcall.csv,
confirm the active slot and check that 0x290000 through 0x3effff is unused.
The circular telemetry journal replaces that empty SPIFFS area. On the
tested unit app0 is active. Only write the bootloader at 0x1000, partition
table at 0x8000 and spurtrak_tcall_a7670_v10.bin at 0x10000 for that case.
Preserve NVS, OTA selection and app1. A later OTA can replace app1.
Use the same owner and cloud onboarding steps below with fresh credentials.
For a blank board or a tracker already using `tcall_ota_4m_v1`, open the
[T-Call USB installer](https://spurenleser-tracker.github.io/spurenleser/install/?board=tcall).
The public T-Call build disables USB position logging and sets
`CONFIG_TRACKER_SERIAL_LIVE=y` to disconnect PPP before GNSS polling.
The local defaults enable logging and use CMUX in Live mode.

## T-SIM7000G hardware

Use a LILYGO T-SIM7000G PCB 20200415 with an ESP32-WROVER-E and 16 MiB flash.
Connect the cellular and GNSS antennas and use a SIM with supported packet data service. Firmware 0.10.3 enables
GSM between exchanges and prefers LTE-M or NB-IoT for server data, with GSM fallback.
LTE access depends on the SIM and operator.
LilyGO lists SMS support as GSM-only. Disable the SIM PIN in a phone first. The firmware does not enter a
SIM PIN. Check coverage, roaming and the carrier APN before field use.

| Function | Connection |
| --- | --- |
| Modem UART1 | ESP32 TX GPIO27, RX GPIO26 |
| Modem control | DTR GPIO25, PWRKEY GPIO4 |
| GNSS antenna enable | SIM7000G GPIO48 |
| microSD over SPI | MOSI GPIO15, MISO GPIO2, CLK GPIO14, CS GPIO13 |
| Battery divider | GPIO35, ADC1 channel 7 |
| USB console | UART0, 115200 baud |

On SIM7000G, firmware 0.15.2 logs the GPIO48 command acknowledgement and
the receiver power query at startup. The acknowledgement does not measure
antenna voltage. During polling, USB reports run and fix flags, satellites
in view and satellites used approximately every 15 seconds. A value of
`-1` means the modem omitted the field or returned an invalid value.
After three consecutive unsuccessful 120-second searches in one wake
period, the tracker cycles GNSS power and reissues the antenna enable
command. A successful search clears the counter. This recovery leaves
the cellular modem running.

For private GPS testing, enable `CONFIG_TRACKER_USB_POSITION_LOG` in
`idf.py menuconfig`. At 115200 baud the console prints each fresh fix
before smoothing, with UTC, latitude, longitude and HDOP. The option
defaults to off. Anyone with serial access can read the coordinates
when it is enabled. Keep captures private.

GPIO5 is unavailable as a modem reset control. An inserted microSD card has
interfered with downloader boot on GPIO2. Remove it before USB flashing.

## Build and host tests

Install ESP-IDF v6.1.1 for ESP32 and activate it in your shell.

```sh
. /path/to/esp-idf/export.sh
idf.py --version
idf.py build
bash tests/run.sh
```

Build from the firmware repository root. ESP-IDF reads the board configuration
from `sdkconfig.defaults` and the flash layout from `partitions.csv`. The app
image is `build/spurtrak_tsim7000g_20200415.bin`.

Host tests need a C compiler, OpenSSL development files and the cJSON source
fetched by the ESP-IDF build. On Debian-based hosts install `libssl-dev`.
The suite covers authorization, settings persistence, SMS
PDUs, mocked modem and BLE traffic, power and motion policy, journal failures,
upload acknowledgements, retry scheduling and OTA manifest and signature
validation. Tests use ASan/UBSan and host crypto adapters. The ESP-IDF build
checks the target PSA implementation and reports whether the image fits.

## USB installation and initial registration

For a clean LILYGO T-SIM7000G PCB 20200415, install firmware 0.12.0 or later
with `idf.py -p PORT flash` or the USB installer. This installs the bootloader,
partition table, application and initial OTA selection. An existing tracker
must retain its NVS and telemetry partitions: back up its flash privately and
follow the [USB update procedure](signed-ota.md#usb-bootstrap-and-rollback).
Do not erase flash or write a generated NVS image during an update.

At first boot the firmware derives the 12-character device ID from the ESP32
Wi-Fi station MAC and generates a 256-bit device token and a 128-bit claim
code using the hardware RNG while the bootloader entropy source is enabled.
It commits them together to NVS before making any network request. Reboots,
connection failures and ordinary updates reuse the same credentials.

1. Insert a SIM with PIN disabled, SMS balance and mobile data. Connect the
   antennas and keep the tracker powered.
2. From the owner's phone, send one SMS containing
   `SET OWNER OWNER_PHONE PIN NEW_PIN`. Replace the placeholders with your
   international phone number and a new 6–8 digit SMS command PIN. Wait for
   the settings-saved reply. Skip this step if an owner already exists.
3. Choose an operator in the website's Add tracker guide. Copy each numbered
   SMS card in order and wait for its reply. A typical combined command is
   `SET APN internet APN_USER - APN_PASS - SERVER https://tracker.pmat.pp.ua ROAMING ON`.
   Use the actual APN and credentials for the SIM. `-` clears unused credentials.
4. Send `GET NETWORK`, then `GET CONFIG`, then `UPLOAD NOW` as separate SMS.
   `OK UPLOAD_QUEUED` means the next work cycle will attempt a connection.
5. Allow a few minutes. Send `GET CLOUD`; once `registered=1`, send `GET CLAIM`.
   Only the saved owner phone can retrieve the code over SMS. The reply is
   `OK id=<12hex> claim=claim_<32hex>`. Copy the values into the site's ID and
   claim-code fields, choose a name and add the tracker.
6. Send `UPLOAD NOW` again after linking. Coordinates appear after a GNSS fix
   and a confirmed upload. Before linking, the device retains queued telemetry.

`ERR REGISTRATION_PENDING` means the board has not confirmed registration;
check APN, mobile data, antennas and `GET CLOUD`. HTTP 409 means a conflicting
identity or a retired device ID. Do not regenerate keys to bypass a conflict.
`ERR ALREADY_CLAIMED` means the board has observed its successful account link.
The server consumes the code atomically even if the board has not yet observed it.

Android 0.15.0 or later can perform this setup over Bluetooth: save owner/network
settings, request an upload, wait up to five minutes for registration, then
complete the server challenge and board proof. Older prepared devices retain
their existing Bluetooth onboarding flow.

### Previously provisioned boards

Existing `cloud.device_token` and `cloud.claim_key` values take precedence and
are never replaced. These devices return `ERR LEGACY_PROVISIONING` for
`GET CLAIM`; use their original unused server-issued code or Android Bluetooth.
The administrative `tracker-admin` and `prepare_cloud_nvs.py` workflow remains
available for legacy provisioning, but is no longer needed for a new board.
Never apply its NVS image to a configured tracker. Keep credentials and full
flash backups outside Git with private file permissions.

## CI artifacts and browser installation

The **Firmware** GitHub Actions workflow builds and tests every push, pull request
and manual run. Successful runs retain one bundle per board for 30 days. Each
name includes the board ID, firmware version, source commit and run attempt.
Unzip it and run `sha256sum -c SHA256SUMS` to verify its contents.

The bundle contains the application, bootloader, partition table, initial OTA
selection data and two browser manifests. Packaging checks the embedded board,
version, release and layout against the source, checks image sizes and flash
headers, and rejects an unexpected partition table. It copies only these public
images. Device tokens, NVS images, backups and private signing keys are excluded.
These are USB installation files, not a signed OTA publication.

After a successful `main` build, the workflow publishes both boards together.
Each directory contains both manifests and the images they reference.

| USB installer | Firmware directory | Layout | App partition | OTA selection |
| --- | --- | --- | --- | --- |
| [T-SIM7000G PCB 20200415](https://spurenleser-tracker.github.io/spurenleser/install/?board=tsim) | `/firmware/` | `tracker_ota_v1` | `factory` at `0x10000` | `0x510000` |
| [T-Call A7670E V1.0 H700](https://spurenleser-tracker.github.io/spurenleser/install/?board=tcall) | `/firmware/tcall/` | `tcall_ota_4m_v1` | `app0` at `0x10000` | `0xE000` |

The installer requires a desktop browser with Web Serial, such as Chrome or
Edge, an HTTPS connection and a USB data cable. Close serial monitors and remove
the microSD card from the T-SIM7000G before connecting. Check the printed
revision. The installer checks the chip and flash size, but cannot distinguish
T-Call V1.0 from V1.1 by those values.

For an existing tracker, `manifest.json` writes only the initial application and
OTA selection data. The installer first compares the device's partition table
with the selected board's table and checks the images' SHA-256 hashes.
It does not erase the entire flash or write NVS and telemetry partitions.
An incompatible layout requires the manual conversion described for that board.

For a clean supported board, `manifest-install.json` also writes the bootloader
and partition table. The installer accepts a blank or matching partition table.
For a board with factory firmware and a different partition table, back up
the flash and review the conversion steps first. Configure the owner and
network after flashing. Firmware 0.12.0+ registers automatically.
Never merge these images into one padded binary: padding would overwrite the
settings and journal between the application and OTA selection partitions.

After building both targets with the commands above, test and package them locally.

```sh
python3 -m unittest discover -s tools -p 'test_package_firmware.py'
python3 tools/package_firmware.py --board tsim --output /tmp/spurenleser-usb-bundle
python3 tools/package_firmware.py --board tcall --output /tmp/spurenleser-usb-bundle/tcall
```

Use an empty output directory. The script records the checked-out Git commit;
CI records the exact workflow commit through `GITHUB_SHA`.

## Hardware checks

1. Monitor the USB console with `idf.py -p PORT monitor`. Check modem
   detection, SIM readiness, serving radio and packet registration, BLE advertising and storage.
2. Commission over BLE, reconnect and verify owner settings after a restart.
   Check authorized `STATUS` and `LOC` over SMS plus owner control of Bluetooth.
3. Acquire an outdoor GNSS fix and confirm that the backend receives the
   corresponding position. Test the carrier APN and HTTPS origin on the SIM
   the tracker will use.
4. Check storage with and without microSD. Verify power transitions, sleep
   and timer wake on the exact hardware. Measure battery draw and check
   tracking during real movement.
5. On a test unit, check signed OTA acceptance, power gating and rollback.
   Verify the running release and the retained settings after reboot.

Host tests cannot establish carrier delivery, antenna performance, real-world
motion thresholds or SD behavior after sudden power loss.
