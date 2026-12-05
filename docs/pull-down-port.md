# Pull-Down firmware port (Stage B)

The Zephyr app now carries the shipping Pull-Down Controller's behavior
(v0.7.0 semantics, from the pull-demo-controller repo) per Bluetooth
identity: identity 0 is the RF corner, identity 1 is the LF corner,
both on the one Iono board. This page records the pin mapping, the
terminal cross-check against the v0.7.0 terminal documentation, and
the deliberate deviations. Bench proof of the behavior is Stages E
and F; this stage is build-verified only.

(Renamed 2026-12-05: this file was docs/lift-port.md, the
adapter was src/lift.cpp, and the settings keys cited below
were lift/<id>/...; all are pull-down names now. See the
rename section of docs/build-notes.md.)

Sources of truth used for the port: the firmware repo's
`docs/TERMINAL.md`, `docs/BLE-INTERFACE.md`, `docs/SECURITY.md`,
`docs/PORTING.md`, the sketch and headers (`Shell.h`,
`MotorControl.h`, `Settings.h`, `BLEControl.h`, `Iono.h`, `Iono.cpp`,
`boardConf.h`), and spec 001 requirements R3 to R5 in this repo.

## Structure

- `zephyr-app/src/Shell.h` is the firmware repo's terminal core carried
  over unchanged except one patch, documented in the file: the
  access-gate session state (authed flag, failure count) moved from
  file-static globals into the `Shell` struct, because two terminal
  sessions run at once here, one per identity. Command parsing,
  replies, history and the gate itself are the original code.
- `zephyr-app/src/pull_down.cpp` is the Zephyr adapter behind the core's
  ops table, mirroring the Arduino `BLEControl.h` + `MotorControl.h`
  + `Settings.h` wiring: GPIO, motor sequencing on delayed work,
  limit polling with the Iono debounce intervals, per-identity
  settings, and TX delivery to the owning connection only.
- `zephyr-app/src/main.c` keeps the Stage 1 console service shape
  and routes RX writes by the connection's identity.

## Terminal service

One custom GATT service per identity (the Stage 1 scaffold's UUIDs,
unchanged): service `43525001-4c49-4654-8000-000000000001`, RX
(write) `...0002`, TX (notify) `...0003`. RX keeps
`BT_GATT_PERM_WRITE_ENCRYPT`; TX read and its CCC keep encrypted
permissions. A write is executed only on the channel that owns the
connection (the identity is taken from the connection, never from
the payload), and every reply and notice goes only to that channel's
connection, and only while it is subscribed.

Wire behavior matches TERMINAL.md: LF-terminated lines, CR ignored,
95 character maximum, `crp> ` prompt after every command, notices
`STOPPED:LIMIT_FWD`, `STOPPED:LIMIT_BCK` and `STOPPED:TIMEOUT` sent
the moment the stop happens. The greeting (`CONNECTED` then the
prompt) is sent when the TX subscription is observed; Zephyr cannot
notify before that. If a client writes before subscribing, the
greeting is sent first, ahead of that command's reply, so the byte
sequence a client sees is the same.

## Pin mapping

Arduino pin numbers are the vendored Iono library's assignments
(`Iono.h`, IONO_UNO build: DO1..DO6 and DI1..DI6 below). The
ioport column is the board devicetree's Arduino header gpio-map
(`boards/arduino/uno_r4/arduino_uno_r4_wifi.overlay` in the Zephyr
tree). The app overlay defines the signals as gpio specs on
`&arduino_header`, so the mapping is resolved by devicetree, not by
raw port numbers in code. Relay roles are MotorControl.h's: per
channel, power / forward / backward relays in DO order. The Iono
library drives DO with a plain `digitalWrite` and reads DI with a
plain `digitalRead`, no inversion; pin HIGH on a DI means the limit
contact is closed (not at limit), LOW means open (at limit), and
DI3 HIGH means limits are enforced.

| Iono signal | Role | Arduino pin | RA4M1 ioport pin |
|---|---|---|---|
| DO1 | RF power relay | A4 | P101 |
| DO2 | RF forward relay | A5 | P100 |
| DO3 | RF backward relay | D5 | P107 |
| DO4 | LF power relay | D6 | P111 |
| DO5 | LF forward relay | D7 | P112 |
| DO6 | LF backward relay | D8 | P304 |
| DI1 | RF forward limit | A0 | P014 |
| DI2 | RF backward limit | A1 | P000 |
| DI3 | Limits-enable jumper (shared) | A2 | P001 |
| DI4 | LF forward limit | A3 | P002 |
| DI5 | LF backward limit | D2 | P104 |
| DI6 | Unused | D3 | P105 |

All six relay outputs are configured and driven off in
`pull_down_gpio_init()`, which runs before Bluetooth is enabled.

## Safety semantics (spec R4, R5)

Carried over exactly from v0.7.0:

- Disconnect stops only that identity's channel; the other channel
  is untouched. A disconnect also re-locks that channel's session.
- A running channel stops on its own running direction's limit
  only. The opposite direction's limit never stops motion (it is
  displayed in `status`/`limits` and nothing more).
- DI3 is the shared limits-enable jumper: without it, limits
  display but never gate motion, on either channel.
- Run timeout is per identity: command-settable through `runout
  set`, stored per identity in settings (keys `pulldown/0/runout`,
  `pulldown/1/runout`), 60,000 ms factory default, armed when the power
  relay turns on, exactly as the Arduino build arms it.
- Direction changes sequence through a stop with about 0.5 s of
  dead time before the other direction's relays engage (500 ms in
  the port, matching the sketch's `DEADTIME_MS`), with the 50 ms
  direction-relay settle before the power relay, as in
  MotorControl.h.
- Limit inputs use the Iono subscribe-debounce intervals from the
  sketch: 50 ms on DI1/DI4, 70 ms on DI2/DI5, 50 ms on DI3, polled
  every 5 ms.

## Auth codes

Factory access code per identity is the 4-digit system id from the
device name: `0001` for both `CRP_P_0001_RF` and `CRP_P_0001_LF`.
This is a deliberate choice for this firmware, recorded here per
the Stage B brief: the v0.7.0 units derive the factory code from
the unit number in each board's own `CRP_LIFT_XXXX` name, and the
Route B board's system id is 0001 for both of its identities. The
code is changeable per identity with `passwd` (4 to 16 characters,
no spaces) and stored per identity in settings (keys
`pulldown/0/code`, `pulldown/1/code`). Gate behavior is the terminal
core's own: five failed attempts lock the session until reconnect,
disconnect re-locks, and the gate refuses motion commands (`fwd`,
`bck`) and settings changes (`runout set`, `passwd`, `simlimit`)
while locked. Read-only commands (`help`, `version`, `status`,
`limits`, `name`, `serial`, `uptime`, `ping`, `echo`, `clear`,
`history`), `stop`, `lock` and `runout` show are never gated; that
is how `Shell.h`, TERMINAL.md and SECURITY.md all describe the
shipping firmware, and the port follows them. (The Stage B brief's
summary line said a pre-auth session may only run `auth`; the
sources contradict it, so the sources win. Noted for the record.)

## Command set cross-check against TERMINAL.md

Every command in TERMINAL.md is implemented by the carried-over
terminal core with the documented replies: `help`, `version`,
`status`, `limits`, `name`, `serial`, `uptime`, `ping`, `echo`,
`clear`, `history`, `fwd`, `bck` (and `rev`), `stop`, `runout`
(show and set, including the legacy `RUNOUT=<ms>` form and the
legacy bare `FWD`/`BCK`/`STOP` forms), `auth`, `lock`, `passwd`,
`simlimit`. Unknown commands get the documented
`error: unknown command (try 'help')`; command history keeps the
last 8 with `auth`/`passwd` lines redacted, as documented.

Deliberate deviations, each justified:

1. **Multi-line writes.** If several LF-terminated lines arrive in
   one BLE write, the port executes each completed line in order.
   The Arduino build keeps only the last line in that case (its
   single input slot is overwritten before its loop runs).
   TERMINAL.md's contract is one command per line and a reply per
   command; executing all lines follows the document, and the
   Arduino drop is an artifact of its loop, not specified
   behavior.
2. **Serial number source.** `serial` reports `CRPL-` plus the 12
   hex digits of identity 0's Bluetooth address. The Arduino build
   derives its serial from the RA4M1 factory unique ID
   (`boardConf.h`); this app does not read the factory ID block.
   The value is stable per board and identical on both identities,
   matching the one-serial-per-unit behavior.
3. **Version and target strings.** `version` reports this app's own
   version, `0.1.0`, and target `uno-r4-wifi`. The port is not the
   shipping firmware and does not claim its `0.7.0` string.
4. **`simlimit`** answers `error: simlimit unsupported`, which is
   what a normal v0.7.0 build answers too (the hook is never wired
   in a normal build, per the core's own comment). No deviation in
   behavior; listed because the command exists in the help text's
   family.
5. **Task watchdog.** The Arduino build runs a 5 s watchdog
   (`WATCHDOG_TIMEOUT` in `boardConf.h`). The port runs Zephyr's
   task watchdog subsystem at the same 5 s timeout, with two
   channels: the pull-down channel, fed by the 5 ms limit poll (the
   poll, the motor sequencing and the run timeout all run on the
   system workqueue, so a wedged queue starves it), and the main
   channel, fed by the supervision loop the main thread runs after
   startup. On expiry the callback runs in the subsystem's timer
   (ISR) context: it drives all six relay outputs off with plain
   GPIO writes (`pull_down_watchdog_trip()`; no locks, no work items,
   nothing that waits on the hung code), then resets with
   `sys_reboot`. The RA hardware watchdog is the subsystem's
   fallback layer (the app overlay enables the `&wdt` node for
   this): the subsystem feeds it only while its own timer keeps
   running, on a 3000 ms requested window fed at least every
   1000 ms, so a hang that stops the timer or locks interrupts
   still ends in a hardware reset, which drops the relays the
   same way the Arduino build's watchdog reset does.
   Build-verified like the rest of this stage; the bench proof
   (a deliberate hang) belongs to Stages E and F.

## Build result

Standard west build, exit 0. FLASH 160,536 of 240 KB (65.32
percent), RAM 30,444 of 32 KB (92.91 percent), under the 95 percent
ceiling. (The Stage B port alone measured FLASH 157,280, RAM
30,220 / 92.22 percent; the task watchdog follow-up above added
the rest.) The port first built at 97.69 percent RAM; the trims
that brought it under are logged in `prj.conf` and
`docs/build-notes.md` (log level to warning, deferred log ring
512, log thread stack 512, ISR stack 1024).
