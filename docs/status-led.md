# WS2812B status indicator

Firmware 0.11.0 supports one WS2812B on GPIO32 of the
LILYGO T-SIM7000G PCB 20200415. Connect GPIO32 through 330 ohms to DIN,
3V3 to VDD, and GND to GND. Leave DOUT disconnected. Fit 100 nF across
VDD and GND close to the LED. The LED terminal names are not a physical
package pinout. Disconnect USB and the battery before soldering.

Powering this 5 V LED from 3.3 V is an experimental choice for this device;
correct colors and reliable operation require a test on the actual LED.
The header's 5V pin is USB VBUS and does not provide 5 V on battery power.

## Timing and colors

Brightness is limited to 10/255 (about 4%). Normal states are continuously
lit for the first three minutes after a reset other than deep-sleep wake,
and whenever external power is detected. After that, battery-powered
operation uses the patterns below. Unknown power also uses these patterns
once the startup period ends. The initial sleep grace is three minutes;
completing commissioning can extend it, but cannot shorten it.

| State | Color | Battery pattern after startup |
| --- | --- | --- |
| Startup, except deep-sleep wake | White | One 150 ms flash |
| Searching for cellular registration | Blue | One flash every 3 s |
| Registered, waiting for a fresh GNSS fix | Yellow | One flash every 3 s |
| Registered, fix less than 120 s old | Green | One flash every 10 s |
| Upload failed; awaiting retry | Orange | Two flashes every 10 s |
| Bluetooth connection active | Cyan | One flash every 3 s |
| Known battery charge below 50% | Red | One flash every 15 s |
| Firmware download and verification | Purple | Breathing, 1.6 s period |
| Modem/SIM, storage, BLE startup or OTA failure | Red | Three flashes every 3 s |
| Server acknowledgement persisted locally | Green | Two flashes |
| Deep sleep | Off | Black frame sent before sleep; GPIO32 held low |

Flashes last 150 ms with 150 ms gaps. During continuous indication,
acknowledgement uses two short dark intervals separated by green, then
returns to the current state. OTA and error patterns remain animated
regardless of power source. The LED's internal controller can still draw
current while its RGB channels are off.

Priority: error, OTA, startup flash, low battery, Bluetooth,
acknowledgement, upload failure, network search, GNSS search, normal.
The low-battery threshold uses the existing 50% energy-saving boundary.
No separate charging or charge-complete state is inferred: firmware only
has the board's indirect external-power detection.

Registration changes come from modem observations, including LTE/GSM
switches. GNSS freshness expires automatically after 120 seconds.
An acknowledgement appears only after the server response validates and
the queue cursor is persisted, not merely after sending a request.
A failed OTA indication remains until another download attempt or reset.

## Implementation and validation

A separate task renders the indicator every 50 ms, independently of
blocking modem/HTTP operations. RMT sends one 24-bit GRB pixel followed by
a 400 microsecond low reset interval. The complete frame fits in RMT memory.
LED initialization/output errors are logged without stopping tracking.
Power-source changes follow the existing battery sampling schedule.

Run `bash tests/run.sh` for host tests and `idf.py build` for ESP32 validation.
Host tests cover the startup boundary, deep-sleep behavior, USB/battery
modes, GNSS expiry, status priorities, and acknowledgement patterns.
Uploader tests verify that rejected or unpersisted acknowledgements do
not trigger a success signal.

On the actual board, check primary and mixed colors at 3.3 V, startup and
USB/battery transitions, confirmed upload pulses, and darkness during deep
sleep. These optical and electrical checks cannot be established by a build.
