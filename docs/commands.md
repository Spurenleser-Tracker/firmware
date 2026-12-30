# Commands and SMS

The tracker accepts one ASCII command per SMS, USB line or authenticated BLE request.
Command names and ON/OFF ignore case. Phone numbers use `+` and 7–15 digits.
The SMS command PIN uses 6–8 digits and is separate from the SIM PIN.

## Commissioning and permissions

Until the tracker has an owner, anyone nearby can attempt provisioning over
BLE or use SMS if they know the SIM's number. Commission it in a trusted
setting. Send an owner number and PIN in the same command, or use Android
setup.

```text
SET OWNER +12025550123 PIN 24681357
```

These values are examples. After commissioning, the owner manages settings.
Four optional trusted SMS numbers have read access. An unknown SMS number can
send `AUTH <PIN>` for 30 minutes of read access and then resend the original
command. `LOGOUT` ends that session. Wrong PINs receive no reply. Five incorrect
attempts block that number for 30 minutes. A global limit of twenty attempts
per 30 minutes also applies. Successful commands leave the expiry unchanged.
Timed deep sleep preserves the remaining access windows and SMS rate limit.
A full restart clears them. NVS stores a salted PBKDF2-HMAC-SHA256 verifier
for the command PIN.

BLE link encryption starts with LE Secure Connections Just Works pairing.
After commissioning, the app must prove it holds the independent BLE key.
A BLE bond alone cannot authorize commands. The owner can retrieve the key
through SMS with `GET BLEKEY`, which sends it over ordinary SMS. Rotating
the key revokes clients sharing the old one. Local app commissioning avoids
sending the key by SMS. See the [BLE protocol](ble-protocol.md).

## Command reference

| Command | Access and effect |
| --- | --- |
| `HELP`, `STATUS`, `LOC`, `GET CONFIG` | Read access or open commissioning. `LOC` returns the last fix when available. |
| `GET TIMING` | Read the current profile intervals, including `bat_moving_record` from firmware 0.13.9. |
| `GET NETWORK`, `GET PHONES` | Administration or open commissioning. The network reply reports APN password presence. |
| `SET <name> <value> [...]` | Administration or open commissioning, subject to the field rules below. |
| `OWNER SET <phone> PIN <PIN>` | Legacy commissioning command. The BLE app can supply `KEY <64hex>` too. |
| `PIN SET <PIN>`, `PHONE ADD <phone>`, `PHONE DEL <phone>` | Legacy administration commands for PINs and trusted numbers. |
| `GET BLEKEY`, `SET BLE_KEY <64hex>` | Owner administration. The backend command channel cannot use either operation. |
| `BT ON`, `BT OFF` | Administration or open commissioning. OFF stops advertising and shuts down the BLE stack after a reply window. |
| `UPLOAD NOW` | Owner only: queues a cellular exchange; returns `OK UPLOAD_QUEUED`. It runs on the next work cycle. |
| `IDENTIFY` | Owner only over SMS: returns the device ID, cloud capability and automatic registration flag. |
| `GET CLOUD` | Owner only over SMS: returns the last HTTP status, `registered` and `claimed`. |
| `GET CLAIM` | Owner only over SMS: returns ID and the unused code after automatic registration; never returns the device token. |

## Atomic settings batches

Each `SET` applies all validated pairs in one NVS update and increments the
revision once. Invalid, missing or repeated fields reject the batch. Values
cannot contain whitespace. Quoting is unavailable.

```text
SET APN example-apn SERVER https://tracker.example.net ROAMING OFF
SET PHONE2 +12025550124 PHONE3 -
SET BAT_RECORD 300 BAT_MOVING_RECORD 60 LOW_RECORD 900
```

| Fields | Values and rules |
| --- | --- |
| `OWNER`, `PIN` | Supply both when setting the first owner. An administrator can later replace either field. |
| `PHONE2` through `PHONE5` | International phone number or `-` to clear. Requires an owner. Occupied numbers must be unique. |
| `BT`, `ROAMING` | `ON` or `OFF`. |
| `BLE_KEY` | 64 hexadecimal characters. |
| `APN`, `APN_USER`, `APN_PASS` | Carrier settings. Use `-` to clear the username or password. |
| `SERVER` | HTTPS backend address. |
| `BAT_RECORD`, `BAT_MOVING_RECORD`, `LOW_RECORD` | Parked, moving and low-charge parked intervals in seconds (60–86400). See [profile settings](runtime.md#power-and-motion) for upload timing and external power. |
| `RECORD_INTERVAL`, `SEND_INTERVAL` | Automatic power management rejects these legacy commands. |

The old owner loses administrative access after a successful owner change.
Changing the owner, PIN or trusted numbers revokes temporary SMS sessions.
BLE keys are independent of these fields. A settings change saves its
snapshot in the same NVS blob as the configuration. If the persistent outbox
is full or the write fails, the command leaves the previous configuration
in place.

## SMS transport and console logs

LilyGO documents SMS support on this modem as GSM/2G-only. Firmware 0.10.3
keeps GSM between exchanges and prefers LTE-M or NB-IoT for data. Incoming SMS
may wait at the carrier until the exchange ends and GSM registration returns.
The modem polls SIM-stored messages in PDU mode while the
tracker is awake and the modem is available. Incoming commands must fit one
message. A GSM7 SMS carries up to 160 basic characters. A UCS2 SMS carries
up to 70 characters and its command text must still be ASCII. The parser
rejects multipart, binary and unsupported encodings. BLE accepts longer
commands up to 255 bytes.

SMS `STATUS` and `LOC` use Russian text. `LOC` includes coordinates, fix
age when known and a Google Maps link. It reports when a fix is unavailable.
The tracker sends location replies only on request. Outbound Unicode replies
can use up to four concatenated UCS2 segments. The modem sends up to 30
segments per hour and does not automatically retry unconfirmed submissions.
Carrier tariffs can charge each segment separately.

The tracker deletes processed commands from the SIM store. It journals
non-command SMS before deleting them, and retries failed deletions before
running another command from that slot during the same boot. A full restart
between command execution and SIM deletion can replay the command.

The USB console logs SIM storage, registration, signal quality, SMS slots
and the modem's send results. `TX network_accepted` records acceptance by
the modem and network. Handset delivery requires a separate check. Logs only
include full bodies for `STATUS`, `LOC` and `HELP`. Handle console captures
as private data because sender numbers and locations can appear in them.

For modem commands see the [SIM7000 AT manual](https://simcom.ee/documents/SIM7000x/SIM7000%20Series_AT%20Command%20Manual_V1.04.pdf).


New configurations default mobile data roaming to enabled. `SET ROAMING OFF`
disables it. Loading an existing saved configuration preserves its roaming value;
upgrading the firmware does not reset that choice.

## USB setup (0.13.6 and later)

Run `python tools/usb_setup.py --port /dev/ttyACM0` with the ESP-IDF Python
environment and the correct serial port. Close other serial monitors.
Use a trusted computer and cable. PIN entry is hidden on screen, but the
serial connection is plaintext and private builds can log GNSS fixes.

Enter the owner's international phone number and a new 6–8 digit PIN twice.
Enter a blank phone for read-only access. After setup the utility prompts
for the current PIN once and sends it with each command. Use NETWORK to
select the operator APN and HTTPS server. For APN credentials use SET and
enter the parameter/value pairs at the hidden prompt. Check GET NETWORK,
UPLOAD NOW, GET CLOUD, then GET CLAIM after registration. Enter the ID and
claim code on the website. Use EXIT to close the terminal.

Wire format is 115200 8N1, printable ASCII with LF or CRLF. Replies start
with `USB ` among diagnostic logs. `USB HELLO` returns the ID and setup
flag. Before provisioning use `USB SET OWNER <phone> PIN <pin>` or read
STATUS, GET CONFIG, GET NETWORK, GET TIMING and LOC. After provisioning
use `USB AUTH <pin> <command>` for each request. Five wrong PINs block
USB authentication for 30 minutes while powered. No authorized USB session
survives a command. Do not retry a write automatically after a timeout.

USB and BLE `STATUS` report `fix=1` for a saved position less than 120 seconds old. `LOC` still returns the last position and its age after this window.
