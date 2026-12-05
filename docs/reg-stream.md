# Diagnostic register stream

A build-time diagnostic that streams the RA4M1's own ioport
registers over the USB serial console, so pin states can be
verified independently of the application, without 12 V on the
Iono and without a debug probe on the RA4M1 (the board's USB port
lands on the ESP32 bridge; the RA4M1's SWD is a separate header).

## What it is

With `CONFIG_PULL_DOWN_REG_STREAM=y`, a dedicated thread in the Zephyr
app (`zephyr-app/src/reg_stream.c`) snapshots three registers per
port for the ports carrying the Iono channel pins (ports 0, 1 and
3 on the RA4M1):

- **PODR**, the port output data latch: the level each output pin
  is commanded to.
- **PIDR**, the port input data register: the actual level at
  each input pin.

Frames are plain text, one line per snapshot, on the existing
console (SCI9 through the ESP32 bridge; the board enumerates as a
ttyACM on the host). A frame is emitted at a fixed 10 Hz
(`CONFIG_PULL_DOWN_REG_STREAM_PERIOD_MS`, default 100 ms) and
immediately (within the 10 ms poll cadence) whenever the decoded
pin set changes:

```
REG t=123456 PODR0=0000 PIDR0=4005 PODR1=0003 PIDR1=0790 PODR3=0000 PIDR3=0000 DO1=0 DO2=0 DO3=0 DO4=0 DO5=0 DO6=0 DI1=1 DI2=1 DI3=1 DI4=1 DI5=1
```

`t` is firmware uptime in milliseconds. The register values are
hex. The decoded section lists the eleven Iono signals from
docs/pull-down-port.md: outputs DO1..DO6 decoded from PODR (DO1 P101,
DO2 P100, DO3 P107, DO4 P111, DO5 P112, DO6 P304), inputs
DI1..DI5 decoded from PIDR (DI1 P014, DI2 P000, DI3 P001, the
shared limits-enable, DI4 P002, DI5 P104).

## What it proves, and its limits

The values are the silicon's registers, not the application's
state variables. If a BLE `fwd` command arrives and the app
believes the RF channel is running but PODR1 does not show the
DO1/DO2 bits set, the defect is between the app's variables and
the pins (wrong pin, wrong port, output not configured), and the
stream shows it directly. Input states come from PIDR, so limit
inputs can be exercised at the MCU header pins (jumper to 3.3 V or
ground) with the Iono field side unpowered: USB power alone runs
the whole stream.

Limits:

- The stream cannot survive the firmware hanging: the thread stops
  and the frames stop. A stopped stream is itself evidence (the
  host monitor's timestamps show exactly when frames ceased), and
  the task watchdog plus the RA hardware watchdog cover the hang
  case by resetting the board, which drops the relays.
- PIDR on an output pin reads the pin level, which under USB-only
  power is the MCU's own drive; the stream does not prove the
  Iono relay coils switched (that needs 12 V and is the meter
  route's other half: probe the header pins at 3.3 V logic).
- At 10 Hz of ~190-byte frames the stream is a real load on the
  polled console output. It is a diagnostic build only.

## Building with the stream

The option defaults off (`zephyr-app/Kconfig`), and the source
file is only compiled when it is on, so the product build is
untouched. Enable it on the build line:

```
west build -b arduino_uno_r4@wifi -p always \
    -d ../build-zephyr-regstream \
    ../pull-demo-controller/zephyr-app \
    -- -DCONFIG_PULL_DOWN_REG_STREAM=y
```

## Host monitor

`tools/regstream_monitor.py` opens the console tty, prefixes each
frame with a host wall-clock timestamp, flags every pin
transition against the previous frame, and optionally appends to
a log file:

```
tools/regstream_monitor.py /dev/ttyACM1 --file stage-f-regstream.log
```

It uses only the Python standard library (termios for the tty);
pyserial is not required. Non-frame console output (boot banner,
log lines) is passed through marked `[other]`.

## How Stage F uses it

The Stage F test driver runs against a stream build flashed for
the bench session. For each BLE command under test (connect,
auth, `fwd`, `bck`, `stop`, disconnect), the driver records the
wall-clock time it sent the command; the monitor log gives the
register transitions with host timestamps on the same clock, so
command-to-pin causality is read off the two logs directly: the
right PODR bits move for the right channel, the other channel's
bits do not move (claim C4), and a disconnect drops the running
channel's bits (claim C5). Input-side checks jumper the limit
pins at the header and watch the PIDR bits and the resulting
stop. The product build (stream off) is what ships; the stream
build is a bench instrument, swapped in and out like one.
