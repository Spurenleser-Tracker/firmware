# Tracking, storage and diagnostics

## Power and motion

The battery estimate comes from the GPIO35 divider and an approximate Li-ion
voltage curve. The board's Q7 circuit disconnects this divider from the cell
under USB power. Two low readings 100 ms apart infer external power. ADC
failure or an implausible voltage leaves the source unknown. Check the
estimate on battery power and verify the voltage with a multimeter.

Since firmware 0.13.0 the timing is stored with the settings and set with
`SET` over SMS, Bluetooth or the server. `GET TIMING` returns it, and the
server settings snapshot includes it. The defaults match the Balanced profile.

| Power and motion state | Parameter | Default | Range |
| --- | --- | --- | --- |
| External power, stationary or unknown motion: point every N seconds | `EXT_RECORD` | 30 | 5–3600 |
| External power, moving: point every N seconds, plus a point at each turn | `EXT_MOVING_RECORD` | 10 | 2–600 |
| External power: upload every N seconds | `EXT_SEND` | 600 | 30–86400 |
| Battery, moving at any known charge level | `BAT_MOVING_RECORD` | 60 | 60–86400 |
| Battery at or above `LOW_BATTERY`: parked interval in seconds | `BAT_RECORD` | 300 | 60–86400 |
| Battery at or above `LOW_BATTERY`: upload every N base intervals | `BAT_SEND_EVERY` | 4 | 1–96 |
| Battery below `LOW_BATTERY`, or unknown power or charge: parked interval in seconds | `LOW_RECORD` | 900 | 60–86400 |
| Battery below `LOW_BATTERY`: upload every N base intervals | `LOW_SEND_EVERY` | 4 | 1–96 |
| Low battery threshold, percent | `LOW_BATTERY` | 50 | 1–99 |

From 0.13.9 the T-SIM7000G uses `BAT_MOVING_RECORD` between battery wake
cycles during motion, including below the low battery threshold. Older profiles
and stored settings default to 60 seconds for this field. `SET BAT_MOVING_RECORD 120`
changes only the moving interval to two minutes. The tracker sleeps for the
remainder of each cycle. A long GNSS search or upload can
overrun that target. Detection starts at the next scheduled fix, so the first
part of a trip can still fall between parked samples.

The tracker compares consecutive valid fixes before parking smoothing.
Displacement over 70 m with speed at least 3 km/h, or over 300 m regardless
of speed, selects the moving interval. On the first fix without a previous point,
20 km/h suffices. During motion the displacement thresholds drop to 25 m
and 70 m respectively. Two consecutive quiet or missing fixes restore the
base interval. External power clears the battery motion history.

The base interval for uploads is the parked interval at the current charge.
The tracker uploads at the first wake when the elapsed time reaches this
interval multiplied by the configured upload count. Extra moving samples do not accelerate uploads.
With the defaults the tracker uploads every 10 minutes on external power,
every 20 minutes on a charged battery and every hour below 50%. On battery a
wake without an upload takes a fix, checks SMS and sleeps without opening a
data session; the fixes wait in the journal. A failed battery upload is retried
at the next wake, and a cold start uploads at the first wake. Server commands,
including a new profile, reach a battery tracker at its next upload. Settings
from older firmware keep their existing timing values during migration.

### Automatic power management (0.16.0)

The owner can choose **Manual**, **Auto** or **Guard** in the web and Android
tracker settings. Manual is the default and uses the timing profile above.
Auto and Guard select temporary intervals locally. The saved profile, NVS
layout and tracking history stay intact. Selecting Manual restores that
profile, including continuous Live if previously selected.

The first authenticated device poll reports the effective mode. The reply
carries the current policy and the optional center of one of the owner's saved
places. A missing policy restores Manual. The last policy and motion timers
survive timer sleep in RTC memory. The tracker starts with its saved profile
after a cold restart and receives the policy at the next successful poll.
A sleeping device cannot receive a request or detect a departure until it
wakes. The last reported mode describes the device before that poll's reply.

The table shows target seconds between recorded fixes and between uploads.
External power has no battery percentage requirement. T-Call V1.0 operates
only in this column. The other columns apply to the T-SIM7000G on battery.

| Situation | External | Battery | Low battery |
| --- | --- | --- | --- |
| Parked away or no home set | 60 / 300 | 300 / 900 | 600 / 1800 |
| Parked at home for 30 minutes | 120 / 900 | 900 / 3600 | 1800 / 7200 |
| Guard while parked | 5 / 60 | 60 / 180 | 120 / 360 |
| First 90 seconds of confirmed motion | 2 / 60 | 60 / 60 | 120 / 120 |
| Driving | 8 or 4 / 60 | 60 / 180 | 120 / 360 |
| Driving with Guard | 2 / 60 | 60 / 180 | 120 / 360 |
| Temporary Live | 1 / 10 fixes or 30 seconds | 60 / 60 | Regular mode |
| Reserve | — | — | 1800 / 7200 |

- Home needs stationary fixes within 100 m over 30 minutes. An established
  home stay tolerates drift up to 150 m. Movement, a missing battery fix,
  loss of GNSS for two minutes on external power or a changed home clears it.
- On external power the parked probe interval is 5 seconds away, 10 at home
  and 2 in Guard. Confirmed movement triggers an early upload subject to
  retry backoff. Driving records every 4 seconds from 70 km/h and returns
  to 8 below 60 km/h. Turn detection can add points. Guard prioritizes
  motion detection and does not send an alarm.
- Below 30% the low column applies until charge recovers to 35%. At 10%
  or less reserve overrides motion, Guard and Live until charge reaches
  15%. Reserve limits the initial GNSS search to 60 seconds. Unknown power
  uses 900 / 3600. The modem and GNSS can take longer than a target interval.
- A Live request lasts 15 minutes from the owner's request. The device uses
  the remaining time at sync and a local timer that includes sleep. It
  expires even when connectivity is lost. A request can expire before
  a sleeping tracker connects. Live on battery still uses timed sleep.

### Live Tracking

Firmware 0.13.7 recognizes Live Tracking on external power by the combination
`EXT_RECORD=5`, `EXT_MOVING_RECORD=2`, `EXT_SEND=30`. Profiles send only timing
values, so a custom profile with the same three values behaves identically.
Changing any of them restores normal timed recording. Battery settings are unchanged.

After initial GNSS acquisition and settling, the tracker polls once per second
while the modem is available. Starting with 0.15.1, the first settled position counts toward the ten
fresh positions required to start an upload. Each later series starts after the
previous exchange. Repeated timestamps, invalid fixes and failed journal writes
do not count. After 30 seconds in the sampling loop it sends whatever is available
and polls commands even if the fix was lost. Network retry delays still apply.
Live positions carry `live: true` and bypass stop compression in the upload queue.
One exchange can include other events, queued history and multiple requests.

### Regular tracking

Since firmware 0.13.1 a stop is uploaded as two positions per batch: every fix
is still written to the journal, but positions that continue the same stay
(`stay_fixes` above 1) between the first and the last of a batch are not sent.
Battery, diagnostic and other records are sent unchanged. When movement starts,
the batch carries the stop's first and last positions, then the moving ones.

These are target intervals. Since firmware 0.12.4 the battery never stays awake
for motion: it sleeps between periodic fixes even while moving, to save charge.
On external power a moving tracker samples GNSS every 2 seconds and records a
point every 10 seconds, or sooner when the course over ground turns by 30° or
more at 10 km/h or faster. Uploads interrupt sampling for the length of the
data session. The first fix of each wake is the median of several fixes taken
after the receiver settles, and stationary fixes within 25 m are averaged
across wakes. A wake fix outside that radius but within 70 m does not end
the stay: the tracker keeps reporting the averaged position and accepts the
move after three such fixes in a row. A single modem task owns GNSS, SMS and data
sessions. A blocking radio operation can delay the next sample. The tracker
skips missed samples. Boot and the end of commissioning provide a two-minute
setup window when Bluetooth is enabled. During deep sleep the tracker cannot
receive commands or detect motion or a power connection. A timer or manual
reset wakes it.

On T-Call A7670E (0.13.8) the receiver can report road speed on a desk.
On external power the tracker samples every 2 s even when parked, or every
second in Live Tracking. Modem operations can still interrupt sampling.
The configured stationary recording and upload intervals remain in effect.
The first five nearby fixes refine the center. Once parked, each fix within
30 m moves the center by 1/64 of the offset. The tracker reports zero speed
and no course until departure.

Outside 40 m the tracker buffers the first eight fixes and then one every
10 s. A return inside the radius cancels the tentative departure. Consistent
fixes confirm departure in any of these cases.

- Three or more consecutive fixes beyond 100 m spanning at least 24 s,
  or 6 s if the latest fix has reached 180 m.
- Four or more fixes spanning at least 45 s with at least 30 m of outward
  progress and a final distance of at least 85 m.
- Three or more fixes remaining outside for at least 180 s.

Confirmation releases buffered fixes with their original GNSS times.
Short excursions can be suppressed. The initial stationary window is
60 s. After movement the tracker requires 180 s within 40 m to stop.

In Manual on T-SIM7000G two successive segments need
at least 1.5 km/h reported speed and 8 m displacement to confirm movement.
In Auto and Guard on external power, two successive segments at least five
seconds apart require 3 km/h or more and at least 12 m displacement each.
Initial stationary detection needs three quiet fixes over at least 60 seconds
within a 20 m area. After movement, the stationary threshold is 180 seconds.
Invalid data or gaps over 90 seconds clear evidence. After 120 seconds
without a valid fix, the motion state returns to unknown. A trip that starts
during timer sleep may lose its first segment. Field walks and drives are
needed to validate the thresholds.

Outside reserve each cycle tries to get an initial fix for up to 120 seconds, subject to modem
timeouts. It records valid positions and battery readings. It rejects repeated
GNSS timestamps and fixes with HDOP above 5. The automatic policy controls
recording and sending intervals. Older persisted interval fields remain for
compatibility.

Before sleep the firmware stops BLE, drains in-flight configuration access,
requests modem shutdown, closes the journal and sets a timer. It subtracts
elapsed work from the cycle and sleeps for at least one second. A power
connection detected during shutdown triggers a restart. Connecting external
power after the tracker falls asleep takes effect at the next wake.

## Local event journal

The tracker prefers FAT microSD mounted over SPI. At boot it opens a new
exclusive JSONL file and flushes each write to disk. A missing, full or failed
card causes the tracker to switch to the internal flash ring for the rest of
the boot. Reboot after inserting a card. The firmware does not format cards,
configure exFAT, delete archived SD files or move records between media.
A successful filesystem flush cannot guarantee FAT or SD controller recovery
after sudden power loss.

The 2 MiB `telemetry` partition begins at `0x310000`. Each 4096-byte sector
has a 512-byte header and seven 512-byte slots. CRC32 and a commit marker let
a scan skip torn writes. Each event can hold up to 496 bytes including the
JSONL line ending. The ring holds 3,578–3,584 records depending on rotation.
It overwrites the oldest sector when full, even while the device is offline.
Boot, settings, SMS and diagnostics events use the same space as positions.

Events carry device, boot and sequence IDs. The uploader reads both media.
A failed SD write can leave a copy on each medium, and a lost acknowledgement
can result in a replay. The backend deduplicates by event identity. The
firmware saves flash progress in NVS and SD progress in per-server offsets
after the backend commits the batch and returns status 200 with the SHA-256
digest of the exact inner batch (32 bytes). A missing or mismatched
digest leaves the queue in place.

Both boards use [telemetry.proto](../main/telemetry.proto). In 0.15.0
the uploader converts journal rows in place to a Protobuf batch (16 events
and 8192 bytes maximum). A TLS 1.2 socket carries a version 1 Request with
a device token, serialized batch and optional command poll. Requests and
replies each have a two-byte big-endian length prefix excluding the prefix.
The device uses the DNS name or IPv4 address from SERVER and a separate
`CONFIG_TRACKER_TLS_PORT` (18443 by default). Registration and OTA still
use the HTTPS URL. There is no HTTP fallback for telemetry or commands.

Enable `CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS` in existing sdkconfig files
when upgrading. Both board defaults enable it for new builds. RTC memory
holds up to 3072 bytes of serialized TLS session state for up to one hour,
scoped to the configured server. Changing server, handshake failure, clock
rollback or a cold boot discards that state. It is never written to flash.
GNSS fixes and battery samples use typed fields. Other event types keep
their JSON data inside the binary message. The first compact GNSS timestamp
sets the UTC millisecond base. Signed offsets allow out-of-order fixes.
Boot IDs can change within a batch. Deploy the backend before the firmware.

Regenerate the checked-in C files from `main/` with
`protoc --c_out=. telemetry.proto` using protoc-gen-c 1.5.1. ESP-IDF
supplies the protobuf-c runtime. Keep the schema and the host test vector
in sync with the backend's `src/main/proto/telemetry.proto` and
`src/test/resources/telemetry.hex`.

## Cellular network selection

### T-Call A-GPS

Starting with 0.16.1, the A7670E can download assistance over the SIM.
After 60 seconds of `no_3d` replies, the modem task checks for a configured
owner and APN, a clock reading from 2025 or later, a ready SIM and data registration. Roaming
must be allowed in the tracker settings if the SIM is roaming. The modem
contacts its external service, which may receive device identifiers or
approximate location. Mobile data charges can apply.

`AT+CAGPS` acknowledges the command separately from the result. The modem
task waits up to 20 seconds after acknowledgement for `+AGPS` or `+CAGPS`.
Polling pauses during the exchange. A `diagnostics` event with stage
`agps` reports the attempt and result. Only a fresh GNSS fix can create
a position. A successful download does not guarantee a fix.

The minimum interval between attempts is one hour after confirmed success
or 20 minutes after rejection, failure or missing confirmation. The tracker
saves the deadline in NVS for restarts and uses monotonic time while running.
It keeps polling GNSS during these intervals. A valid 3D fix resets the
one-minute search window. The intervals never trigger a download on their own.

### T-Call A7670E Live

On external power in Live, T-Call normally uses GSM 07.10 basic CMUX on UART1.
The modem task opens DLCI 0 for control, DLCI 1 for PPP and DLCI 2 for AT.
A single reader separates incoming frames. GNSS and SMS use the AT channel
between synchronous exchanges while PPP and the TLS socket remain open.
The sampling loop pauses during an exchange. An idle socket that fails
during transfer gets one reconnect and replay. OTA closes the device socket
before opening its own HTTPS client.

For the comparison build set `CONFIG_TRACKER_SERIAL_LIVE=y` in the
dedicated T-Call sdkconfig. This skips CMUX negotiation and closes PPP
before the next GNSS or SMS poll. The GNSS receiver remains powered.
Compare AT timeouts, resets, queue depth and successful uploads under the
same power, network, GNSS reception and Live settings. A modem left in
CMUX by an earlier boot can still be recovered.

Before reusing PPP the tracker checks registration and roaming permission.
A changed configuration revision, loss of the link, failed exchange or
modem recovery closes the connection. When negotiation of CMUX is rejected
or fails, the tracker falls back to the single-channel mode for that boot.
T-Call leaves network selection automatic during the fallback.

In upload_status, ppp_session_uses counts use of the current open PPP session
including the first exchange. Zero indicates no retained session. The field
arrives in a later telemetry batch. The USB console logs CMUX open and reuse.

### SIM7000G

Version 0.10.3 keeps GSM selected for SMS between exchanges. Startup verifies
`AT+CNMP=13` and `AT+CMNB=3`. Each exchange prefers LTE-only with
`AT+CNMP=38`, allowing both LTE-M and NB-IoT. It waits up to 45 seconds for
allowed LTE packet registration, then tries GSM with a 30-second registration
timeout if LTE is unavailable or roaming is disallowed. A roaming network
always requires ROAMING ON. The firmware does not force an operator or change band masks.

Telemetry, command polling, manifest checks and firmware downloads share the
active connection. Since 0.13.7 the first eligible exchange after startup checks
the manifest. Later checks wait at least an hour from the previous request,
including failed attempts. RTC memory retains the timestamp through deep sleep.
A cold boot or a backward clock correction permits a fresh check. No extra wake
is scheduled. OTA transport failures leave acknowledged uploads successful and
wait for the next hourly check.

A failed data connection or command/telemetry TLS transport triggers one
further exchange forced to GSM, after closing the first connection. This retry
also applies if registration already fell back to GSM. There are at most two
exchange attempts. Explicit server errors, invalid ACKs, rejected images and
local storage failures do not trigger a network retry. Partial OTA writes are
aborted before retry; the image restarts from the beginning. Confirmed telemetry
stays acknowledged and remote commands retain their existing deduplication.
If both attempts fail, the normal retry schedule retains pending records.

No network switch interrupts an active firmware download. When PPP closes,
the firmware selects GSM again, including failed dial attempts with a late CONNECT.
SMS polling resumes after the exchange, with delivery dependent on GSM
registration and the carrier. Switching technologies adds registration time;
recording and sending intervals remain targets rather than deadlines. Deep
sleep still prevents SMS reception. Existing matching mode settings are read
back without rewriting them; every changed setting is verified.

The configured APN is supplied before network selection so LTE attachment can
use it. An APN rejection leaves GNSS and SMS setup available; data sessions
still require successful APN setup. LTE uses EPS registration from `CEREG`;
GSM uses packet registration from `CGREG`. The serving technology from `CPSI`
selects the appropriate check. Unknown technology or unreadable registration
blocks data rather than assuming a home network. Home and roaming status are
checked again before dialing, and roaming requires the existing ROAMING setting.
SMS-only LTE registration does not authorize a data session.

The USB log reports radio technology and operation state without cell IDs.
`packet_registered` describes data registration; `sms_registration` is the
separate circuit-switched registration status, not proof of SMS delivery.
LilyGO lists SIM7000G SMS support as GSM-only. During an LTE exchange, new
SMS may remain queued by the carrier until GSM service returns. Check
LOC/STATUS delivery on the deployed SIM, including after an upload.

Host tests cover GSM, LTE-M and NB-IoT registration responses, roaming rejection,
unsolicited registration lines before a query response, unknown service,
mode readback, APN rejection, PPP dialing, delayed CONNECT cleanup and
GSM restoration. Clock tests cover timezone offsets and malformed dates. Hardware registration and traffic
still need verification for each operator/SIM combination. Failed registration
in one test location is not proof that the operator never supports that network.

References: [SIMCom AT manual, CNMP/CMNB/CPSI/CGREG/CEREG](https://wiki.wirenboard.com/wiki/images/2/27/SIM7000E_AT_commands.pdf)
and [LilyGO board capabilities](https://github.com/Xinyuan-LilyGO/LilyGo-Modem-Series/blob/main/docs/en/esp32/sim7000-esp32/README.MD).

## Cellular exchange and settings

An exchange requires an owner, device token, configured APN and HTTPS server,
and a valid clock. GNSS fixes set UTC. Before a fix, the firmware can initialize
an unset clock from the modem RTC. SIM7000G enables network time updates
with `AT+CLTS=1`. On T-Call check `AT+CTZU?` during commissioning. The
A7670E can report `70/01/01` after losing power, which the two-digit year
parser interprets as 2070. Enable network time with `AT+CTZU=1` on the
modem and verify `AT+CCLK?` against UTC, accounting for the zone offset.
The operator must supply time for an automatic correction. See the
[SIMCom A76XX AT command manual, sections 3.2.10 and 4.2.12](https://files.waveshare.com/wiki/A7670E-Cat-1-GNSS-HAT/A76XX_Series_AT_Command_Manual_V1.09.pdf#page=103).
The tracker validates the date and converts the modem timezone to UTC.
The modem time must be from 2025 or later; this check does not prove a fresh
network time update. A stale modem RTC can still block TLS until GNSS supplies
the time. No location is invented when uploading without a fix. The SIM7000G connects to packet data through PPP on the selected network. The ESP32 validates TLS against its certificate bundle and refuses
redirects. GNSS and SMS polling pause while PPP owns the UART.

The tracker requests a command with the first telemetry batch or polls
alone when the queue is empty. It sends up to eight 16-event batches
subject to the time budget. A pending command
result survives restart and is retried against the original server. If
execution was interrupted before the result could be saved, the tracker
reports `ERR EXECUTION_INTERRUPTED` and avoids executing it twice. The remote
command whitelist allows settings and device status operations and excludes
BLE key access.

Every saved configuration revision places a `GET SETTINGS` snapshot in a
two-entry NVS outbox. The tracker moves its chunks into the event journal
for delivery to the backend. The snapshot reports PIN and APN password
presence, and excludes PIN values, BLE keys and APN passwords. A successful
local settings write can prompt an early send. The initial boot snapshot
follows the upload schedule. Settings visibility still depends on available
journal space and a successful cellular exchange.

Non-command SMS messages use separate bounded journal fragments. The
tracker retains the SIM slot if journaling fails. The backend reconstructs
and deduplicates the fragments.

## Upload timing profile

The USB console emits `timing`, `device_tls`, `device_link` and `http_timing` records in milliseconds from
the monotonic ESP timer. Profiling records contain stage names, durations,
status codes and payload sizes. They exclude URLs, credentials, phone numbers
and coordinates. Other console messages can contain private data, so filter
these tags before sharing a capture.

Filter a saved serial capture with:

```sh
rg '(timing|http_timing|device_tls|device_link):' serial.log
```

| Stage | Measurement |
| --- | --- |
| `queue_read` | Local journal reads |
| `cellular_connect` | Parent duration covering PPP setup, APN, network selection, packet attach and PPP negotiation |
| `ppp_setup`, `apn` | Local PPP configuration and modem APN configuration |
| `lte_select`, `lte_registration` | Mode change and polling until allowed LTE packet registration |
| `gsm_registration` | GSM packet registration for ordinary exchanges or network fallback |
| `packet_attach`, `modem_dial`, `ppp_negotiation` | Packet attachment, AT dial and PPP/IP establishment |
| `ack_persist` | Local cursor persistence |
| `ota_check` | Parent duration of the update check, including a download when offered |
| `ota_manifest_check`, `ota_download` | Manifest processing and full image operation |
| `cellular_disconnect` | Parent duration of PPP shutdown, modem hangup and GSM selection |
| `ppp_stop`, `ppp_rx_stop`, `modem_hangup`, `gsm_select` | Shutdown steps and return to GSM mode |
| `gsm_registration_observed` | Time from the start of the last GSM selection until a later SMS poll observes GSM registration; includes mode selection and is limited by polling |
| `uploader_attempt` | One exchange attempt including local work, commands, telemetry, OTA and disconnect |
| `uploader_total` | Both attempts when GSM retry is needed, otherwise the single attempt |

Parent durations include their child stages. Do not add both to a total.
`gsm_registration_observed` overlaps the selection and waiting period. Do not
add it to `gsm_select` or `uploader_total`. It is an upper bound for observed
recovery, not an exact registration latency.
Normal GSM selection finishes before network registration necessarily completes.
The modem can still report LTE briefly after accepting the GSM selection command.
A successful OTA restarts before returning to the uploader, so it emits
`ota_download` but no final `uploader_total` for that exchange.

`device_tls` reports connect time and whether the client offered a saved
session. Only the server can confirm acceptance from these logs.
`device_link` reports the status, framed byte counts and elapsed time
including any connection setup. Byte counts exclude TCP and TLS overhead.
The legacy `http_status` field in upload diagnostics also carries native
reply codes.

For streaming `ota_manifest` and `ota_image` requests, `open_ms` measures
connection establishment and request headers; `request_body_ms` measures the
body write; `fetch_headers_ms` measures receiving headers; `body_read_ms` sums
body read calls. Prefetched response data can make subsequent read calls short.
An absent callback phase is `-1`, not zero. Timings on failed operations show
only the phases reached. Firmware image hashing and flash writes are included
in the full `ota_download` duration, not its `body_read_ms`.

## Retry and recovery

Failed uploads increase the retry delay up to 30 minutes. Position recording
continues during backoff, and RTC memory preserves the remaining retry delay
across timer sleep. Consecutive cellular link failures trigger a network
reattach attempt, then a modem power cycle. HTTP failures leave the modem
running.

The USB console reports the active storage medium, modem state, power source,
OTA progress and failure reasons. The backend also receives boot and reset
information, power transitions, upload outcomes, and modem recovery events.
Upload diagnostics include GNSS search time, last-fix age, AT error counts,
signal readings and a bounded queue estimate. These diagnostics use the same
delivery path as telemetry and may arrive once service comes back.

The target firmware supports GNSS, SMS, BLE and cellular upload. CAN control,
motion-triggered wake, SD hot insertion and automatic SD retention are
outside the current implementation.

On external power, the first successful modem recovery during a link outage
schedules a single retry after five seconds and a SIM status refresh.
The failure counter resets only on a successful upload. T-Call also restarts
the modem if the PPP hangup and escape sequence cannot restore AT responses.
A completed upload remains acknowledged in this case.

The upload_status record includes the most recent timed-out AT verb without
arguments, a cumulative hangup_failures count and the last GNSS sample state.
T-Call distinguishes starting, at_failed, no_3d, invalid, hdop, duplicate
and fresh. The initial state is idle. Check fix_age_s for elapsed time.

T-Call 0.13.11 checks the command channel after a missing terminal response,
including during GNSS and SMS polling between uploads. It accepts a late reply
or probes AT twice at 115200 baud. If both probes fail, the modem task starts
stage 2 without waiting for a network retry. It skips power-off commands on
a silent UART, releases PPP via DTR and checks AT before each of at most two
PWRKEY pulses. ESP32 stays running. Stage 2 has a 60-second cooldown measured
from completion. Normal registration failures retain the network retry policy.
