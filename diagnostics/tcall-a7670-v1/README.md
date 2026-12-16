# LILYGO T-Call A7670 V1.0 diagnostics

Standalone ESP-IDF 6.1.1 application for the H700 with ESP32-WROVER-E
and A7670E. V1.1 and T-SIM7000G have different wiring. See the
[LILYGO example](https://github.com/Xinyuan-LilyGO/LilyGo-Modem-Series/blob/main/examples/ATdebug/utilities.h).
ESP32 UART1 uses TX26 and RX25 at 115200 baud. DTR is GPIO14 and
PWRKEY is GPIO4.

Build with `idf.py build` in this directory. Back up the full flash first.
On the tested factory layout, app0 starts at 0x10000 with 0x140000
bytes available. Verify the partition table, active slot and binary size
on each device before using the application-only command below.
This board originally booted app1. Writing app0 alone does not select it.

    esptool --chip esp32 -p "$PORT" -b 460800 write-flash 0x10000 build/tcall_v1_diag.bin

Watch the USB serial console at 115200 baud after reset. The LED should
blink three times. No SIM is needed. Both Wi-Fi and BLE use
passive scans. On a fresh GNSS start the firmware waits up to 30 seconds for
the modem's READY notification. If GNSS is already powered or READY times
out, it checks the data directly. Version 0.4.0 polls every five seconds until the first
fix, then every second for up to 15 minutes total. For a stationary test
it skips the first ten seconds of fixes and requires five different epochs
with a 3D solution, HDOP up to 2 and reported speed up to 5 km/h when
available. All five points must be within 10 m of their component-wise
median. A fresh valid NMEA position must follow the window. The radius
measures repeatability, not absolute accuracy. Raw points remain diagnostic
only. A moving tracker needs a separate motion policy.

A zero failure count alone
does not confirm a satellite fix, LED visibility or cellular service.

The test periodically reads NMEA on the modem UART, checks each checksum,
logs GSV satellite reports and counts GGA and RMC messages with valid
positions. These counts include multiple messages for the same epoch.
GNSS shuts down after the test. By default serial output omits coordinates, IMEI,
Wi-Fi names and BLE device addresses. Count BLE packets as reports,
not distinct devices. Reset to run the test again.

For private USB tests, enable CONFIG_DIAG_LOG_POSITION in menuconfig.
This prints GGA, RMC and valid CGNSSINFO records. Keep these logs private.

Version 0.2.2 requests AP flash assistance on GNSS startup, falls back
to normal startup if rejected and requests saving hot-start data on
shutdown only after a fix. AIDINFO reports ephemeris masks when supported.
GSA shows satellites used in the solution. A GSV entry alone does not
confirm signal tracking or participation in a fix.

Version 0.3.0 accepts one three-byte command on UART0 within three seconds
of the "USB test window" prompt. Send U0 followed by LF for an unassisted
run using the existing constellation mode. Replace 0 with 1 through 4 for
a temporary selection. The firmware attempts to restore the original mode
at the end. Verify the mode after any interrupted test.

Use A instead of U only with permission to contact the modem's external
GNSS assistance service over cellular data. This can disclose device or
network information and incur data charges. Without input the firmware
does not request assistance. An OK response alone does not confirm the
download. Check the subsequent result and the actual AT and NMEA fixes.
