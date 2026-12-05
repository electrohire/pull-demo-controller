#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Host monitor for the Pull-Down Controller register stream.

Reads REG frames from the board's USB serial console (the SCI9 link
through the ESP32 bridge, a /dev/ttyACM* device on the tower),
prefixes each frame with a host wall-clock timestamp, and flags
every pin transition against the previous frame. Output goes to
stdout and, with --file, to a log file a test driver can correlate
against the BLE commands it sent.

Frame format (one line, firmware uptime in ms):

    REG t=123456 PODR0=0000 PIDR0=4005 PODR1=0003 PIDR1=0790 \
        PODR3=0000 PIDR3=0000 DO1=0 DO2=0 DO3=0 DO4=0 DO5=0 DO6=0 \
        DI1=1 DI2=1 DI3=1 DI4=1 DI5=1

PODR is the RA4M1 port output latch, PIDR the port input state;
the DOn/DIn fields are the same registers decoded per Iono pin.
See docs/reg-stream.md in this repository.

Standard library only (termios for the tty setup); pyserial is
NOT required. Usage:

    tools/regstream_monitor.py /dev/ttyACM1 [--file stage-f.log]
"""

import argparse
import os
import re
import sys
import termios
import time
from datetime import datetime

BAUD_RATES = {
    9600: termios.B9600,
    57600: termios.B57600,
    115200: termios.B115200,
    230400: termios.B230400,
    460800: termios.B460800,
}

FRAME_RE = re.compile(
    r"^REG t=(?P<t>\d+)"
    r"(?P<regs>(?: (?:PODR|PIDR)\d=[0-9a-fA-F]{4})+)"
    r"(?P<pins>(?: D[OI]\d+=[01])+)$"
)
PIN_RE = re.compile(r"(D[OI]\d+)=([01])")


def open_serial(path, baud):
    """Open the tty raw at the given baud rate (8N1, no flow control)."""
    if baud not in BAUD_RATES:
        raise SystemExit(f"unsupported baud rate {baud}")
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0  # iflag: no input processing
    attrs[1] = 0  # oflag: no output processing
    attrs[2] = BAUD_RATES[baud] | termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] = 0  # lflag: raw, no echo, no canonical mode
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 1  # 0.1 s read timeout
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    termios.tcflush(fd, termios.TCIOFLUSH)
    return fd


def host_stamp():
    now = datetime.now()
    return now.strftime("%Y-%m-%d %H:%M:%S.") + f"{now.microsecond // 1000:03d}"


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("device", help="serial device, e.g. /dev/ttyACM1")
    parser.add_argument("--file", help="also append the log to this file")
    parser.add_argument("--baud", type=int, default=115200,
                        help="baud rate (default 115200, the console rate)")
    args = parser.parse_args()

    log = open(args.file, "a", buffering=1) if args.file else None

    def emit(text):
        print(text, flush=True)
        if log:
            log.write(text + "\n")

    fd = open_serial(args.device, args.baud)
    emit(f"# regstream monitor on {args.device} at {args.baud} baud, "
         f"started {host_stamp()}")

    prev_pins = None
    buf = b""
    try:
        while True:
            try:
                chunk = os.read(fd, 4096)
            except OSError as exc:
                emit(f"# read failed: {exc}")
                return 1
            if not chunk:
                time.sleep(0.02)
                continue
            buf += chunk
            while b"\n" in buf:
                raw, buf = buf.split(b"\n", 1)
                line = raw.decode("ascii", errors="replace").strip()
                if not line:
                    continue
                match = FRAME_RE.match(line)
                if match is None:
                    # Boot banner, log lines, anything else on the
                    # console: keep it, marked as not-a-frame.
                    emit(f"[{host_stamp()}] [other] {line}")
                    continue
                pins = {name: int(val)
                        for name, val in PIN_RE.findall(match.group("pins"))}
                emit(f"[{host_stamp()}] {line}")
                if prev_pins is not None:
                    for name in pins:
                        if pins[name] != prev_pins.get(name):
                            emit(f"[{host_stamp()}]   TRANSITION "
                                 f"{name} {prev_pins.get(name)}->{pins[name]}"
                                 f" (t={match.group('t')})")
                prev_pins = pins
    except KeyboardInterrupt:
        emit(f"# stopped {host_stamp()}")
        return 0
    finally:
        os.close(fd)
        if log:
            log.close()


if __name__ == "__main__":
    sys.exit(main())
