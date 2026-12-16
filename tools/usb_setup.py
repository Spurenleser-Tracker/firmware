"""Private Spurenleser USB terminal. Run with the ESP-IDF Python environment."""
import argparse
import getpass
import re
import sys
import time

import serial
from serial.tools import list_ports


def request(port, command):
    if not command.isascii() or not command.isprintable() or len(command) > 269:
        raise ValueError("Invalid command length or characters")
    port.write(b"USB " + command.encode("ascii") + b"\n")
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        line = port.readline()
        if line.startswith(b"USB ") and line.endswith(b"\n"):
            return line[4:].decode("utf-8").strip()
    raise TimeoutError("No complete USB response. Check STATUS before repeating a change.")


def read_pin(prompt):
    pin = getpass.getpass(prompt)
    if not re.fullmatch(r"[0-9]{6,8}", pin):
        raise ValueError("Use 6 to 8 digits")
    return pin


def terminal(port):
    for _ in range(3):
        try:
            hello = request(port, "HELLO")
            break
        except TimeoutError:
            continue
    else:
        raise TimeoutError("No tracker response. Check the port and firmware version.")
    if not re.fullmatch(r"OK setup=[01] id=[0-9a-f]{12}", hello):
        raise ValueError("Unexpected device response")
    print(hello)
    setup = "setup=1" in hello
    pin = None
    if setup:
        phone = input("Owner phone with country code (Enter for read-only): ").strip()
        if phone:
            if not re.fullmatch(r"\+[1-9][0-9]{6,14}", phone):
                raise ValueError("Invalid international phone number")
            pin = read_pin("New PIN: ")
            if read_pin("Repeat PIN: ") != pin:
                raise ValueError("PIN mismatch")
            result = request(port, f"SET OWNER {phone} PIN {pin}")
            print(result)
            if not result.startswith("OK SAVED"):
                return
            setup = False
    if not setup and not pin:
        pin = read_pin("Owner PIN: ")
    print("STATUS, LOC, GET CONFIG, GET TIMING, GET NETWORK, GET CLOUD, GET CLAIM, UPLOAD NOW, EXIT")
    if pin:
        print("NETWORK for guided APN/server setup, SET for other settings (hidden input)")
    while True:
        command = input("tracker> ").strip()
        if not command:
            continue
        if command.upper() == "EXIT":
            return
        if command.upper() == "NETWORK" and pin:
            apn = input("Carrier APN: ").strip()
            server = input("Server [https://tracker.pmat.pp.ua]: ").strip() or "https://tracker.pmat.pp.ua"
            if not re.fullmatch(r"[a-zA-Z0-9.-]{1,63}", apn) or not re.fullmatch(r"https://[^\s]+", server):
                print("Invalid APN or HTTPS server")
                continue
            if input(f"Connect to {server} via {apn} and allow telemetry after linking? [y/N] ").lower() != "y":
                continue
            command = f"SET APN {apn} SERVER {server}"
        if command.upper() == "SET":
            command = "SET " + getpass.getpass("Parameter/value pairs (hidden): ").strip()
        if len(command) >= 256 or not command.isascii() or not command.isprintable():
            print("Use at most 255 printable ASCII characters.")
            continue
        result = request(port, f"AUTH {pin} {command}" if pin else command)
        print(result)
        if result.startswith("ERR AUTH") or (result.startswith("OK SAVED") and "PIN" in command.upper().split()[1::2]):
            return


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="Serial port, e.g. /dev/ttyACM0")
    args = parser.parse_args()
    if not args.port:
        ports = [p.device for p in list_ports.comports() if p.vid == 0x1A86]
        if len(ports) != 1:
            parser.error("Choose --port explicitly. Candidates: " + ", ".join(ports))
        args.port = ports[0]
    with serial.Serial(None, 115200, timeout=0.3, write_timeout=2, exclusive=True) as port:
        port.port = args.port
        port.dtr = port.rts = False
        port.open()
        time.sleep(2)
        terminal(port)


if __name__ == "__main__":
    try:
        main()
    except (KeyboardInterrupt, EOFError):
        sys.exit(1)
    except (OSError, ValueError) as error:
        sys.exit(str(error))
