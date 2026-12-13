#!/usr/bin/env python3
"""Talk to the hub's console over the native USB port, on macOS, Linux or Windows.

    python scripts/hub.py status
    python scripts/hub.py pair lamp1 34970112332     # follows the log until done
    python scripts/hub.py set lamp1 on level=30
    python scripts/hub.py wifi "MyNetwork" "MyPassword"
    python scripts/hub.py channel 25
    python scripts/hub.py log 30                      # just watch the log for 30 s
    python scripts/hub.py ports                       # show which port is which

Every command except `log` and `ports` is sent as `matter esp hub <words>`.
Needs pyserial (included in the ESP-IDF Python environment; otherwise `pip install pyserial`).
Opening the port never resets the board.
"""
import argparse
import re
import sys
import time

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    sys.exit("pyserial is missing: pip install pyserial (or source the ESP-IDF export script first)")

ESPRESSIF_VID = 0x303A           # native USB-Serial-JTAG of the ESP32-C6
UART_BRIDGE_VIDS = {0x1A86: "CH34x", 0x10C4: "CP210x", 0x0403: "FTDI"}
ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")


def find_native_port():
    ports = [p for p in list_ports.comports() if p.vid == ESPRESSIF_VID]
    if len(ports) == 1:
        return ports[0].device
    if not ports:
        sys.exit("No ESP32-C6 native USB port found. Plug the board in directly (no dock or USB hub),\n"
                 "or unplug and re-plug it if you just flashed it. Use --port to pick one by hand.")
    sys.exit("Several Espressif ports found: " + ", ".join(p.device for p in ports) + ". Use --port.")


def show_ports():
    for p in list_ports.comports():
        if p.vid == ESPRESSIF_VID:
            kind = "native USB: console (this script)"
        elif p.vid in UART_BRIDGE_VIDS:
            kind = f"UART bridge ({UART_BRIDGE_VIDS[p.vid]}): flashing"
        else:
            continue
        print(f"{p.device:32} {kind}")


def open_port(name):
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = name, 115200, 0.2
    s.dtr, s.rts = True, False  # DTR on so output flows; RTS off so the chip is not reset
    s.open()
    return s


def lines(s, seconds):
    """Yield clean log lines for up to `seconds`."""
    buf, end = b"", time.time() + seconds
    while time.time() < end:
        buf += s.read(4096)
        *done, buf = buf.split(b"\n")
        for raw in done:
            text = ANSI.sub("", raw.decode(errors="replace")).rstrip()
            if text:
                yield text


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="native USB port (default: auto-detect)")
    ap.add_argument("--seconds", type=float, default=4, help="how long to print the reply (default 4)")
    ap.add_argument("--all", action="store_true", help="also print chatty OpenThread/CHIP debug lines")
    ap.add_argument("words", nargs="+", help="hub command, or: log [seconds] | ports")
    a = ap.parse_args()

    if a.words[0] == "ports":
        show_ports()
        return
    s = open_port(a.port or find_native_port())
    noisy = re.compile(r"OPENTHREAD:\[I\]|^\s*(src|dst):|HandlePlatformSpecificBLEEvent|chip\[EM\]")
    keep = lambda t: a.all or not noisy.search(t)

    if a.words[0] == "log":
        for t in lines(s, float(a.words[1]) if len(a.words) > 1 else 30):
            if keep(t):
                print(t, flush=True)
        return

    time.sleep(0.3)
    s.read(65536)  # drop anything already queued
    command = "matter esp hub " + " ".join(f'"{w}"' if " " in w else w for w in a.words)
    s.write((command + "\r").encode())

    if a.words[0] == "pair" and len(a.words) == 3:
        slot = a.words[1]
        print(f"Pairing {slot}. Keep the device powered and close to the hub; this takes up to 2 minutes.")
        result = None
        for t in lines(s, 180):
            if re.search(r"hub:|lamps:|Commissioning complete|Commissioning failed|rror", t) and keep(t):
                print(t, flush=True)
            if f"{slot} state subscribed" in t or f"{slot} listening" in t:
                result = "paired and live"
            elif re.search(r"Commissioning failed|not found in pairing mode|Pairing session failed", t):
                result = "failed (see the lines above)"
            if result:
                break
        print("RESULT:", result or "no final result within 3 minutes; run `status` to check")
        return

    printed = False
    for t in lines(s, a.seconds):
        if keep(t):
            print(t, flush=True)
            printed = True
    if not printed:
        print("(no reply) If you just flashed or reset the board, unplug and re-plug it, then try again.")


if __name__ == "__main__":
    main()
