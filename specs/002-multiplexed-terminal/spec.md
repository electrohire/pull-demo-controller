# Spec 002: One connection, two corner sessions (multiplexed terminal)

## Problem

Spec 001 put the two corners on two BLE identities so that one UNO
R4 WiFi could hold two simultaneous connections, one per corner.
The bench record (docs/bench-log-2026-12-04.md, sections 14 and 15)
falsified that path on this hardware: the ESP32-S3 controller's
link layer kills any second connection to the same central about
six connection events in, with zero ACL traffic on the new
connection, on every ESP-IDF generation tested (v5.5.6, v6.1.1,
and the 6.3.0-dev master snapshot). The defect is in Espressif's
closed controller library; it is filed upstream as
espressif/esp-idf issue #19564. Two connections to two different
centrals work, and every single connection is flawless, so the
failure is specific to a repeated peer address, not to the board,
the Zephyr host, or the app.

The product requirement underneath Spec 001 has not changed: one
phone, one board, both corners controllable in one app session,
with per-corner authentication and per-corner stop semantics.

A second, independent defect points the same way, and it is
what ruled the sequential alternative out. Stage F
(bench log section 16.3) characterized a pairing collapse
specific to the Android central pairing with identity 1, the
random-static-address identity: the phone's SMP dies about
1.8 s after the pairing consent in every geometry tried (6
collapses), while the tower pairs with that identity and the
phone pairs with identity 0 without trouble. Any design that
needs the phone bonded to the LF identity, including taking
the two corners in sequence over two connections, is blocked
by that undiagnosed defect. The design below needs only
identity 0, which the phone pairs with cleanly, so the defect
is moot for the product path and no work in this spec is
spent on it.

## Decision

Owner's decision, 2026-12-05: keep the UNO R4 WiFi and serve both
corners over ONE encrypted BLE connection, as two independently
authenticated corner sessions on one terminal. This supersedes
Spec 001's two-identity architecture for the product path (see
Supersession below). The design follows the adopted analysis in
the program record (one ACL, two corner sessions, with its
stop-behavior rules carried into R4 and R5 verbatim in substance).

## Approach

- One board identity: identity 0, its public address, one
  connectable advertiser named `CRP_P_0001` (the system id, no
  corner suffix). One connection at a time
  (BT_ID_MAX = BT_EXT_ADV_MAX_ADV_SET = BT_MAX_CONN = 1). The
  ESP32-S3 runs the same controller_hci_uart firmware as Spec 001;
  nothing on the controller side changes.
- One console GATT service on that connection (the same UUIDs as
  Spec 001), carrying one terminal. Every corner-scoped command
  names its corner as the first argument (`auth RF 0001`,
  `fwd LF`, `stop RF`, `close LF`); every reply to a corner-scoped
  command, and every asynchronous notice, is tagged with its
  corner (`RF OK auth`, `LF STOPPED:LIMIT_FWD`). Board-level
  commands (help, version, name, serial, uptime, ping, echo,
  clear, history) carry no corner and are answered untagged. The
  full grammar is defined in docs/pull-down-port.md.
- The terminal core (src/Shell.h, the shipping firmware's core)
  still runs per corner: each corner has its own Shell instance,
  hence its own auth gate state, exactly as the per-identity
  sessions did under Spec 001. The multiplexing dispatch lives in
  the Zephyr adapter (src/pull_down.cpp); the core is unchanged.
- Per-corner state on the RA4M1: authorization (bound to the one
  encrypted connection and to the corner's own passcode), motion
  state, a board-enforced motion lease, the absolute run timeout,
  and a session generation. Settings stay per corner under the
  keys the two-identity build already used (pulldown/0/... is RF,
  pulldown/1/... is LF), so stored codes and run timeouts keep
  their meaning across the change.

## Requirements

- R1: The board advertises one connectable peripheral, `CRP_P_0001`,
  and holds one BLE connection. No second identity or advertiser
  exists.
- R2: The terminal protocol carries a corner field on every
  corner-scoped command and reply, as defined in
  docs/pull-down-port.md. A corner-scoped command with a missing
  or unknown corner is refused with an error and actuates nothing.
- R3: Each corner authenticates independently, bound to the
  current encrypted connection: the corner's own passcode (factory
  0001 for both corners, changeable per corner with `passwd`,
  stored per corner in settings), the shipping gate rules (five
  failed attempts lock that corner's session until reconnect;
  motion and settings changes are gated, read-only commands and
  stop are not). Authenticating one corner confers nothing on the
  other.
- R4: Each corner has a board-enforced motion lease (default
  3000 ms) and the existing absolute run timeout (per corner,
  BLE-settable, stored, 60,000 ms factory default). While a
  corner is running, any corner-scoped command addressed to that
  corner refreshes its lease (an explicit `ping <corner>` exists
  for keepalive). If the lease expires, the board stops that
  corner and invalidates its session. The v0.7.0 safety semantics
  carry over unchanged per corner: per-direction limit stop (the
  running direction's own limit only), the DI3 limits-enable
  jumper shared by both channels, about 0.5 s dead time on a
  direction change, stop on limit, stop on run timeout.
- R5: Session invalidation. A corner's session is invalidated
  (authorization revoked, session generation advanced) on STOP,
  on CLOSE, on lease expiry, and on disconnect, before any further
  motion command for that corner is accepted; a motion command
  for an invalidated corner is refused as locked until the corner
  authenticates again. CLOSE stops only its own corner and ends
  only its session; the other corner's motion, authorization, and
  control are unaffected. Link loss (disconnect, or controller
  loss detected by the RA4M1, or a watchdog trip) stops BOTH
  corners and invalidates both sessions. A reconnect starts idle:
  both corners stopped, both sessions locked, fresh per-corner
  auth required before any motion.
- R6: Persistence. The board holds one BLE bond per central
  (CONFIG_BT_MAX_PAIRED unchanged); the bond and the per-corner
  settings (access code, run timeout) survive a board power
  cycle, so a bonded central re-encrypts without re-pairing and
  finds its corner settings intact.
- R7: The watchdog discipline of the Spec 001 build is unchanged:
  the task watchdog with the RA hardware fallback drives all six
  relay outputs off and resets on expiry, whichever corner or
  session caused the hang.

## Supersession

- Spec 001 claims C1 and C2 are superseded by this architecture
  decision (owner, 2026-12-05). C1's two-advertiser requirement
  and C2's two-simultaneous-connections requirement describe the
  abandoned design, not a defect in what shipped: C1 was proven
  before the controller defect was isolated, and C2 was falsified
  by the controller defect recorded in bench log sections 14 and
  15, not by this program's code. Both claims stay in Spec 001's
  record with their evidence; this spec is the product path now.
- Spec 001 claims C4 and C5 carry over in substance: C4 (a command
  actuates only its own channel) becomes M2, and C5 (disconnect
  stops the running motor) becomes part of M3 and M4, restated for
  one connection carrying two corner sessions. Spec 001 claim C3
  (per-identity bonds survive a power cycle) becomes M6, restated
  for the single bond plus per-corner settings.

## Phases

- Phase 1: This spec and its claims.
- Phase 2: Firmware. The Zephyr app serves the multiplexed
  terminal: single identity and advertiser, corner-field
  dispatch, per-corner sessions with leases, docs/pull-down-port.md
  rewritten to define the grammar exactly. Product and
  register-stream builds clean.
- Phase 3: CHMS app. One PullDownBleManager, one connection, two
  corner session state machines driving the existing Pull-Down
  screen and All-in-One jog controls; GO refreshes the running
  corner's lease; leaving the screen closes both sessions and
  disconnects.
- Phase 4: Bench proof. The M1 to M6 falsifiers run as tests
  against the bench board, with register-stream evidence for the
  pin-level claims (M2, M3, M4, M5) and measured stop timings for
  M4 and M5. Claim statuses updated to match the evidence, no
  further.

## Out of scope

- Two simultaneous BLE connections from one central (falsified on
  this controller; upstream issue #19564 tracks it). The two
  exploratory experiments on that path (initiator-address change,
  true extended advertising) are diagnostics only and do not gate
  this spec.
- Device Admin changes. Device Admin is a one-at-a-time testing
  tool; its classifier's handling of the unsuffixed `CRP_P_0001`
  name is a named follow-up for the owner, recorded with this
  spec's delivery, not part of it.
- More than two corners, and any change to the ESP32 controller
  firmware.
