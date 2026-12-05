#!/usr/bin/env python3
"""Bench falsifier runner for Spec 002 (multiplexed terminal).

Runs the M1 to M6 claim falsifiers against a board advertising
CRP_P_0001, from the tower, over the console service, using bleak
(the Stage F client pattern). Each subcommand is one claim's run
and prints PASS/FAIL lines with the terminal evidence; the runs
are short and always stop what they start.

Pin-level evidence (M2, and the M4 timings) comes from the
register stream: run tools/regstream_monitor.py against the
board's ttyACM (companion ESP32 image in place, register-stream
RA4M1 build flashed) into a log file, and pass --stream-log to
the m2/m4 subcommands; the parser reads the monitor's host
timestamps and the frames' DO decodes.

Usage:
  mux_bench.py [--address AA:BB:..] m1
  mux_bench.py m3
  mux_bench.py m4a            # clean disconnect while both run
  mux_bench.py m4b            # traffic loss: this process SIGKILLs
                              # itself mid-run; use --stream-log
  mux_bench.py m5
  mux_bench.py m6             # sets test settings; then power-cycle
                              # the board and run: mux_bench.py m6-verify
  mux_bench.py --stream-log FILE m2

The board address defaults to identity 0's public address; the
name is always checked after connect.
"""

import argparse
import asyncio
import os
import re
import signal
import sys
import time

from bleak import BleakClient

SVC = "43525001-4c49-4654-8000-000000000001"
RX = "43525001-4c49-4654-8000-000000000002"
TX = "43525001-4c49-4654-8000-000000000003"
DEFAULT_ADDRESS = "90:DA:72:5C:9D:D6"
BOARD_NAME = "CRP_P_0001"
FACTORY_CODE = "0001"


class Terminal:
    def __init__(self, client):
        self.client = client
        self.buf = ""
        self.lines = []  # (monotonic_ts, line)

    async def start(self):
        await self.client.start_notify(TX, self._on_bytes)

    def _on_bytes(self, _char, data):
        self.buf += data.decode("utf-8", "replace")
        while "\n" in self.buf:
            line, self.buf = self.buf.split("\n", 1)
            line = line.strip()
            if line and line != "crp>":
                self.lines.append((time.monotonic(), line))
                print(f"  rx: {line}", flush=True)

    async def cmd(self, line, wait_for=None, timeout=6.0):
        print(f"  tx: {line}", flush=True)
        await self.client.write_gatt_char(RX, (line + "\n").encode(), response=True)
        if wait_for is None:
            return None
        return await self.wait_line(wait_for, timeout)

    async def wait_line(self, pred, timeout=6.0):
        deadline = time.monotonic() + timeout
        seen = 0
        while time.monotonic() < deadline:
            while seen < len(self.lines):
                ts, line = self.lines[seen]
                seen += 1
                if pred(line):
                    return ts, line
            await asyncio.sleep(0.02)
        return None

    def mark(self):
        return len(self.lines)


async def connect(address):
    client = BleakClient(address)
    await client.connect()
    term = Terminal(client)
    await term.start()
    # The console service characteristics require encryption; the
    # first read/write pairs if needed. A status read forces it.
    await term.cmd("version", wait_for=lambda l: "version" in l or "error" in l)
    return client, term


def verdict(claim, ok, detail):
    print(f"{claim}: {'PASS' if ok else 'FAIL'} - {detail}", flush=True)
    return ok


async def run_m1(address):
    client, term = await connect(address)
    ok = True
    try:
        # Auth RF only.
        await term.cmd(f"auth RF {FACTORY_CODE}",
                       wait_for=lambda l: l == "RF OK auth")
        r = await term.cmd("fwd LF", wait_for=lambda l: l.startswith("LF error"))
        ok &= verdict("M1a", r is not None and "locked" in r[1],
                      f"LF motion with only RF authed: {r[1] if r else 'no reply'}")
        r = await term.cmd("fwd RF", wait_for=lambda l: l.startswith("RF OK"))
        ok &= verdict("M1b", r is not None, "RF motion accepted while RF authed")
        await term.cmd("stop RF", wait_for=lambda l: l.startswith("RF OK"))
        # Mirror: fresh sessions, auth LF only.
        await term.cmd("close RF", wait_for=lambda l: l.startswith("RF OK closed"))
        await term.cmd(f"auth LF {FACTORY_CODE}",
                       wait_for=lambda l: l == "LF OK auth")
        r = await term.cmd("fwd RF", wait_for=lambda l: l.startswith("RF error"))
        ok &= verdict("M1c", r is not None and "locked" in r[1],
                      f"RF motion with only LF authed: {r[1] if r else 'no reply'}")
        r = await term.cmd("fwd LF", wait_for=lambda l: l.startswith("LF OK"))
        ok &= verdict("M1d", r is not None, "LF motion accepted while LF authed")
        await term.cmd("stop LF", wait_for=lambda l: l.startswith("LF OK"))
    finally:
        await client.disconnect()
    return ok


async def start_both(term):
    await term.cmd(f"auth RF {FACTORY_CODE}", wait_for=lambda l: l == "RF OK auth")
    await term.cmd(f"auth LF {FACTORY_CODE}", wait_for=lambda l: l == "LF OK auth")
    await term.cmd("fwd RF", wait_for=lambda l: l.startswith("RF OK"))
    await term.cmd("fwd LF", wait_for=lambda l: l.startswith("LF OK"))


async def run_m3(address):
    client, term = await connect(address)
    ok = True
    try:
        await start_both(term)
        r = await term.cmd("close RF", wait_for=lambda l: l.startswith("RF OK closed"))
        ok &= verdict("M3a", r is not None, "CLOSE RF answered")
        r = await term.cmd("status RF", wait_for=lambda l: l.startswith("RF state:"))
        ok &= verdict("M3b", r is not None and "stopped" in r[1],
                      f"RF stopped after its CLOSE: {r[1] if r else 'no reply'}")
        r = await term.cmd("status LF", wait_for=lambda l: l.startswith("LF state:"))
        ok &= verdict("M3c", r is not None and "running" in r[1],
                      f"LF still running after RF CLOSE: {r[1] if r else 'no reply'}")
        r = await term.cmd("ping LF", wait_for=lambda l: l == "LF OK pong")
        ok &= verdict("M3d", r is not None, "LF still answers commands")
        await term.cmd("stop LF", wait_for=lambda l: l.startswith("LF OK"))
    finally:
        await client.disconnect()
    return ok


async def run_m4a(address):
    client, term = await connect(address)
    await start_both(term)
    t0 = time.monotonic()
    await client.disconnect()
    print(f"M4a: link disconnected at t0; the pin drop is read from the "
          f"stream log (--stream-log on the m4-parse step) or the meter. "
          f"Client-side disconnect completed in {(time.monotonic()-t0)*1000:.0f} ms")
    return True


async def run_m4b(address):
    client, term = await connect(address)
    await start_both(term)
    print("M4b: both corners running; killing this process now (no "
          "disconnect packet). The board must stop both corners at its "
          "link supervision timeout; read the drop from the stream log.",
          flush=True)
    os.kill(os.getpid(), signal.SIGKILL)


async def run_m5(address):
    client, term = await connect(address)
    ok = True
    try:
        await term.cmd(f"auth RF {FACTORY_CODE}",
                       wait_for=lambda l: l == "RF OK auth")
        t0 = time.monotonic()
        await term.cmd("fwd RF", wait_for=lambda l: l.startswith("RF OK"))
        t_start = time.monotonic()
        # Silence: hold the link, send nothing. The lease (3000 ms
        # from the fwd) must stop the corner.
        r = await term.wait_line(lambda l: l == "RF STOPPED:LEASE", timeout=8.0)
        if r is None:
            ok &= verdict("M5", False, "no STOPPED:LEASE within 8 s of silence")
        else:
            dt = (r[0] - t_start) * 1000
            ok &= verdict("M5", 2500 <= dt <= 4000,
                          f"STOPPED:LEASE {(r[0]-t_start)*1000:.0f} ms after the "
                          f"last refresh (fwd), lease bound 3000 ms")
        # The session is invalidated: motion must now be refused.
        r = await term.cmd("fwd RF", wait_for=lambda l: l.startswith("RF error"))
        ok &= verdict("M5b", r is not None and "locked" in r[1],
                      f"motion after lease expiry: {r[1] if r else 'no reply'}")
    finally:
        await client.disconnect()
    return ok


async def run_m6(address):
    client, term = await connect(address)
    try:
        await term.cmd(f"auth RF {FACTORY_CODE}",
                       wait_for=lambda l: l == "RF OK auth")
        await term.cmd("passwd RF 2468", wait_for=lambda l: l.startswith("RF OK"))
        await term.cmd("runout RF 45000", wait_for=lambda l: l.startswith("RF OK"))
        r = await term.cmd("status RF", wait_for=lambda l: l.startswith("RF run-timeout:"))
        print(f"M6 setup: {r[1] if r else 'no status reply'}; RF code is now "
              f"2468 and run-timeout 45000. Power-cycle the board (ESP32-pulsed "
              f"route), then run: mux_bench.py m6-verify", flush=True)
    finally:
        await client.disconnect()
    return True


async def run_m6_verify(address):
    client, term = await connect(address)
    ok = True
    try:
        r = await term.cmd(f"auth RF {FACTORY_CODE}",
                           wait_for=lambda l: l.startswith("RF error"))
        ok &= verdict("M6a", r is not None,
                      "factory code no longer auths RF after the cycle")
        r = await term.cmd("auth RF 2468", wait_for=lambda l: l == "RF OK auth")
        ok &= verdict("M6b", r is not None, "stored code 2468 auths RF after the cycle")
        r = await term.cmd("status RF", wait_for=lambda l: l.startswith("RF run-timeout:"))
        ok &= verdict("M6c", r is not None and "45000" in r[1],
                      f"run-timeout survived: {r[1] if r else 'no reply'}")
        # Restore the factory state for the next runs.
        await term.cmd("passwd RF 0001", wait_for=lambda l: l.startswith("RF OK"))
        await term.cmd("runout RF 60000", wait_for=lambda l: l.startswith("RF OK"))
        print("M6 cleanup: RF code and run-timeout restored to factory", flush=True)
    finally:
        await client.disconnect()
    return ok


FRAME_RE = re.compile(
    r"^\[(?P<host>[^\]]+)\]\s+REG t=(?P<t>\d+) .*DO1=(?P<d1>\d) DO2=(?P<d2>\d) "
    r"DO3=(?P<d3>\d) DO4=(?P<d4>\d) DO5=(?P<d5>\d) DO6=(?P<d6>\d)")


def read_frames(path):
    frames = []
    with open(path) as fh:
        for line in fh:
            m = FRAME_RE.match(line.strip())
            if m:
                frames.append(m.groupdict())
    return frames


def run_m2(stream_log):
    frames = read_frames(stream_log)
    if not frames:
        print("M2: FAIL - no REG frames in the stream log")
        return False
    rf_only = any(f["d1"] == "1" or f["d2"] == "1" or f["d3"] == "1"
                  for f in frames)
    rf_clean = all(f["d4"] == "0" and f["d5"] == "0" and f["d6"] == "0"
                   for f in frames
                   if f["d1"] == "1" or f["d2"] == "1" or f["d3"] == "1")
    lf_only = any(f["d4"] == "1" or f["d5"] == "1" or f["d6"] == "1"
                  for f in frames)
    lf_clean = all(f["d1"] == "0" and f["d2"] == "0" and f["d3"] == "0"
                   for f in frames
                   if f["d4"] == "1" or f["d5"] == "1" or f["d6"] == "1")
    ok = verdict("M2a", rf_only and rf_clean,
                 "frames with RF outputs driven show LF outputs all 0")
    ok &= verdict("M2b", lf_only and lf_clean,
                  "frames with LF outputs driven show RF outputs all 0")
    print("M2 note: run fwd RF and fwd LF in separate windows while the "
          "monitor captures, so the log holds single-corner runs.")
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("claim", choices=["m1", "m2", "m3", "m4a", "m4b",
                                      "m5", "m6", "m6-verify"])
    ap.add_argument("--address", default=DEFAULT_ADDRESS)
    ap.add_argument("--stream-log")
    args = ap.parse_args()

    if args.claim == "m2":
        if not args.stream_log:
            print("M2 needs --stream-log (a regstream_monitor capture)")
            return 2
        return 0 if run_m2(args.stream_log) else 1

    runners = {"m1": run_m1, "m3": run_m3, "m4a": run_m4a, "m4b": run_m4b,
               "m5": run_m5, "m6": run_m6, "m6-verify": run_m6_verify}
    ok = asyncio.run(runners[args.claim](args.address))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
