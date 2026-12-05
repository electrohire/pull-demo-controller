# Pull-Down terminal (Spec 002 multiplexed design)

The Zephyr app carries the shipping Pull-Down Controller's behavior
(v0.7.0 semantics, from the pull-demo-controller repo) for both
motor corners on ONE board, over ONE BLE connection. This page
records the terminal grammar, the pin mapping, the safety and
session rules, and the deliberate deviations. The two-identity
design this replaces (Spec 001) is recorded in the git history of
this file and in the bench log; it was superseded by the owner's
architecture decision of 2026-12-05 after the ESP32-S3 controller
defect (bench log sections 14 and 15, espressif/esp-idf #19564)
falsified two simultaneous connections to one central.

Sources of truth used for the port: the firmware repo's
`docs/TERMINAL.md`, `docs/BLE-INTERFACE.md`, `docs/SECURITY.md`,
`docs/PORTING.md`, the sketch and headers (`Shell.h`,
`MotorControl.h`, `Settings.h`, `BLEControl.h`, `Iono.h`, `Iono.cpp`,
`boardConf.h`), Spec 001 (the platform and the channel layer), and
Spec 002 (the multiplexed terminal itself).

## Structure

- `zephyr-app/src/Shell.h` is the firmware repo's terminal core,
  unchanged from the Spec 001 port (its one marked PORT change —
  per-instance session state — is what makes this design cheap:
  each corner has its own Shell instance, hence its own auth gate,
  exactly as the two per-identity sessions had). Command parsing,
  replies, and the gate are the original code.
- `zephyr-app/src/pull_down.cpp` is the Zephyr adapter: GPIO, motor
  sequencing on delayed work, limit polling with the Iono debounce
  intervals, per-corner settings, the motion leases, and — new in
  this design — the multiplexing dispatcher that parses the corner
  field, strips it, executes the line on that corner's shell, and
  tags the replies. Board-level commands are answered by the
  dispatcher itself.
- `zephyr-app/src/main.c` brings up ONE identity and ONE
  advertiser and hands the single connection to the adapter.

## Terminal service

One custom GATT service on the single connection (the Stage 1
scaffold's UUIDs, unchanged): service
`43525001-4c49-4654-8000-000000000001`, RX (write) `...0002`, TX
(notify) `...0003`. RX keeps `BT_GATT_PERM_WRITE_ENCRYPT`; TX read
and its CCC keep encrypted permissions. The board advertises as
`CRP_P_0001` (identity 0, its public address). The greeting
(`CONNECTED` then the prompt `crp> `) is sent when the TX
subscription is observed; if a client writes before subscribing,
the greeting is sent first, ahead of that command's reply.

## The grammar

One command per LF-terminated line, CR ignored, 95 character
maximum, `crp> ` prompt after every command. Commands are
case-insensitive. There are two families:

**Board commands** (no corner; replies untagged): `help [command]`,
`version`, `name`, `serial`, `uptime`, `ping`, `echo <text>`,
`clear`, `history`.

**Corner commands** (the corner is the first argument; every reply
line is tagged `<corner> `, and so is every asynchronous notice):

| Command | Effect |
|---|---|
| `auth <corner> <code>` | Authenticate that corner's session |
| `fwd <corner>` / `bck <corner>` (`rev` alias) | Run that corner's motor (auth) |
| `stop <corner>` | Stop that corner's motor and end its session |
| `status <corner>` | The corner's state, limits, runout, auth — plus dispatcher lines `session: <n>` and `lease: <ms>\|off` |
| `limits <corner>` | That corner's limit switch states |
| `runout <corner>` / `runout <corner> <ms>` | Show / set that corner's run timeout (set needs auth) |
| `passwd <corner> <code>` | Change that corner's access code (auth) |
| `lock <corner>` | Lock that corner's session again |
| `close <corner>` | Stop that corner and end its session; replies `<corner> OK closed` |
| `ping <corner>` | Replies `<corner> pong`; refreshes that corner's motion lease |

`<corner>` is `RF` or `LF`. A corner command with a missing or
unknown corner is refused with `error: corner required (use RF or
LF)` and actuates nothing. Unknown commands get
`error: unknown command (try 'help')`, as in the core. Command
history (the `history` command) keeps the last 8 lines in the raw
corner grammar, with `auth` and `passwd` lines redacted, as the
core redacts them.

Notices are tagged with their corner: `<corner> STOPPED:LIMIT_FWD`,
`<corner> STOPPED:LIMIT_BCK`, `<corner> STOPPED:TIMEOUT`, and the
new `<corner> STOPPED:LEASE` when the motion lease expires.

## Sessions, auth, leases (Spec 002 R3 to R5)

- Each corner's session is bound to the one encrypted connection
  and to the corner's own passcode. Factory code is the system id,
  `0001`, for both corners; changeable per corner with `passwd`
  (4 to 16 characters, no spaces) and stored per corner in
  settings (keys `pulldown/0/code` for RF, `pulldown/1/code` for
  LF — the same keys the two-identity build used, the index now
  naming the corner, so stored codes and run timeouts keep their
  meaning). The gate is the core's own, per corner: five failed
  attempts lock that corner's session until reconnect; motion
  (`fwd`, `bck`) and settings changes (`runout` set, `passwd`)
  are gated; read-only commands, `stop`, and `close` are never
  gated.
- **Motion lease.** While a corner is running, any corner-scoped
  command addressed to that corner refreshes its lease (an
  explicit `ping <corner>` is the keepalive form). The lease is
  3000 ms. If it expires, the board stops that corner, invalidates
  its session, and sends `<corner> STOPPED:LEASE`. The check runs
  in the 5 ms limit poll, so the stop lands within one poll of the
  deadline. The absolute run timeout is unchanged and independent:
  per corner, settable through `runout`, stored per corner,
  60,000 ms factory default, armed when the power relay turns on.
- **Invalidation.** A corner's session is invalidated (auth
  revoked, session generation advanced, lease disarmed) on STOP,
  on CLOSE, on lease expiry, and on disconnect, before any further
  motion command for that corner is accepted; the next motion
  command meets `error: locked (auth required)` until the corner
  authenticates again. The generation is reported by
  `status <corner>` (`session: <n>`), so an app can observe that a
  session it held is gone. CLOSE drops only its corner: the other
  corner's motion, auth, and lease are untouched. A disconnect
  drops BOTH corners and invalidates both sessions; a reconnect
  starts idle (both stopped, both locked).

## Pin mapping

Unchanged from the Spec 001 port. Arduino pin numbers are the
vendored Iono library's assignments (`Iono.h`, IONO_UNO build);
the ioport column is the board devicetree's Arduino header
gpio-map. Relay roles are MotorControl.h's: per channel, power /
forward / backward relays in DO order. Pin HIGH on a DI means the
limit contact is closed (not at limit), LOW means open (at limit),
and DI3 HIGH means limits are enforced.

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

## Safety semantics carried from v0.7.0

- A running channel stops on its own running direction's limit
  only. The opposite direction's limit never stops motion (it is
  displayed in `status`/`limits` and nothing more).
- DI3 is the shared limits-enable jumper: without it, limits
  display but never gate motion, on either channel.
- Direction changes sequence through a stop with about 0.5 s of
  dead time before the other direction's relays engage (500 ms in
  the port, matching the sketch's `DEADTIME_MS`), with the 50 ms
  direction-relay settle before the power relay, as in
  MotorControl.h.
- Limit inputs use the Iono subscribe-debounce intervals from the
  sketch: 50 ms on DI1/DI4, 70 ms on DI2/DI5, 50 ms on DI3, polled
  every 5 ms.
- The task watchdog is unchanged: Zephyr's task watchdog subsystem
  at the shipping build's 5 s timeout, two channels (the pull-down
  channel fed by the 5 ms limit poll, the main channel fed by the
  supervision loop), the expiry callback driving all six relays
  off from ISR context before `sys_reboot`, and the RA hardware
  watchdog as the subsystem's fallback layer.

## Deliberate deviations from the Spec 001 terminal

1. **The corner field itself**, and the reply tagging that comes
   with it: the two-identity terminal's per-connection lines were
   untagged because the connection named the corner. Here the
   corner travels in the protocol instead. The per-corner command
   set and reply texts are otherwise the core's own, byte for byte
   behind the tag.
2. **STOP and CLOSE end the session.** In the two-identity design
   (and in v0.7.0), `stop` left the session authenticated. Spec
   002 R5 revokes the corner's authorization on STOP, CLOSE, and
   lease expiry, so a motion command queued behind a stop meets a
   locked session. `lock <corner>` remains for an explicit
   re-lock that is not a stop.
3. **Bare legacy forms are gone.** The 0.1.x single-word forms
   (`FWD`, `BCK`, `STOP`, `RUNOUT=<ms>`) named no corner and
   cannot be carried into a multiplexed grammar; they now draw
   the corner-required or unknown-command error. The `rev` alias
   for `bck` is kept, as a corner command.
4. **Multi-line writes.** If several LF-terminated lines arrive
   in one BLE write, the port executes each completed line in
   order, as the Spec 001 port did (the Arduino build keeps only
   the last line; TERMINAL.md's contract is one command per line
   and a reply per command).
5. **Serial number source.** `serial` reports `CRPL-` plus the 12
   hex digits of identity 0's Bluetooth address, as in the Spec
   001 port (the Arduino build derives its serial from the RA4M1
   factory unique ID; this app does not read the factory ID
   block).
6. **Version string.** `version` reports this app's own version,
   `0.2.0`, and target `uno-r4-wifi`. 0.1.0 was the two-identity
   terminal; the wire protocol changed, so the version moves.
7. **`simlimit`** answers `error: simlimit unsupported`, which is
   what a normal v0.7.0 build answers too (the hook is never wired
   in a normal build).

## Build result

Standard west build, exit 0. Product configuration (register
stream off): FLASH 161,240 B of 240 KB (65.61%), RAM 26,912 B
of 32 KB (82.13%). The register-stream variant
(CONFIG_PULL_DOWN_REG_STREAM=y) also builds clean: FLASH
161,888 B (65.88%), RAM 28,648 B (87.45%). The stream itself is
unchanged (it decodes the same DO/DI pins from the silicon
registers, which is what the M2 to M5 falsifiers read); reading
it while the ESP32 runs the HCI controller image needs the
console-forwarding companion image in `esp32-companion/`,
because the product controller image does not forward the
RA4M1 console to USB (bench log section 16.6).
