# Plan to done: two peripherals, two centrals, Device Admin working

Ordered by Tristen Pierson, 2026-12-04. This plan is executed stage by
stage without stopping at checkpoints. A stage that hits a genuine
blocker names the blocker and its owner, and work continues on every
stage that does not depend on it. Status is reported as stages close,
with the evidence, not as percentages.

## Definition of done

All five, demonstrated on the bench, with the evidence recorded in
this repository:

1. One UNO R4 WiFi running this firmware advertises two connectable
   peripherals at the same time, `CRP_P_0001_RF` and `CRP_P_0001_LF`,
   with distinct identity addresses (claim C1).
2. Device Admin holds both sessions at the same time and controls
   each corner's motor channel independently: forward, reverse, stop
   per corner, with no cross-talk (claims C2 and C4).
3. Each identity bonds independently; both bonds survive a board
   power cycle and an app restart (claim C3).
4. Disconnecting one corner stops that corner's running motor and
   leaves the other corner's state untouched (claim C5).
5. The ESP32-S3 stock bridge restore is proven on the bench board:
   restore to Arduino bridge firmware, verify normal Arduino use,
   then reflash the HCI controller firmware and re-verify item 1.

## Stage A: Settings persistence (firmware, software only)

The current Zephyr build has no settings backend, so bonds cannot
survive a power cycle. Fix that before any flashing, or C3 fails at
the bench.

- Enable the RA flash path in the app overlay: the Zephyr tree has
  the RA HP flash driver and FACI bindings; the UNO R4 board
  definition maps code flash read-only and does not describe the
  RA4M1 data flash at all. Other Renesas boards in the tree define a
  storage partition; follow their pattern.
- Add a storage partition, select NVS (or FCB) as the settings
  backend in prj.conf.
- Exit proof: build clean; the generated .config shows a real
  settings backend (not CONFIG_SETTINGS_NONE) and the generated
  devicetree shows the storage partition. RAM is at 84 percent
  before this stage; watch the build's RAM figure and trim logging
  if the stage pushes it over.

## Stage B: Lift firmware port (firmware, software only)

Port the shipping lift controller's behavior (v0.7.0 semantics) into
the Zephyr app, per identity:

- The console service becomes the lift terminal: the existing
  command set (auth, fwd, rev, stop, status, timeout, limits) with
  the per-identity auth gate (factory code, 5 failures lock the
  session until reconnect, disconnect re-locks).
- Iono channel driver on the RA4M1 under Zephyr GPIO: RF channel on
  relays DO1 to DO3 with limit inputs DI1 and DI2; LF channel on
  relays DO4 to DO6 with limit inputs DI4 and DI5; the limits-enable
  jumper on DI3 gates enforcement for both, as in v0.6.0 and later.
  Pin mapping comes from the vendored Iono library's Arduino pin
  assignments, translated through the board's Arduino header
  devicetree.
- Safety semantics carried over exactly: stop on disconnect per
  identity, per-direction limit stop, the running direction's own
  limit only (the opposite-direction limit never stops motion),
  run timeout (BLE-settable, stored in settings, 60 second default),
  about 0.5 second relay dead time between direction changes.
- Exit proof: build clean; the command routing and safety rules
  reviewed line by line against spec R4 and R5 and the v0.7.0
  terminal documentation.

## Stage C: Device Admin, two centrals (app, software only)

Device Admin today holds one device session at a time and has a
known scan-classification defect. Both are fixed here, in the
crscale repo, under its existing test discipline:

- Reliable lift classification at scan time for CRP_LIFT_ and
  CRP_P_ names, so a lift never takes the scale connect path (the
  2026-12-04 defect: a misclassified lift's bond reset poisons the
  state for the correct path).
- A two-session manager: two lift sessions held at once, keyed by
  identity, each with its own auth, status, and command channel.
- The pull-down corner page from the 2026-12-01 design: a card per
  connected corner (RF, LF), direction controls, cumulative step
  box, STOP per corner and STOP ALL.
- Exit proof: the full crscale test suites pass, plus the browser
  harness across the dual-session states. The new version is staged
  only; it is swapped in when Tristen's running window is closed,
  and verification runs through his instance or not at all. Device
  Admin is never relaunched on his Mac by the agent.

## Stage D: Bench bring-up (hardware gate)

Owner of the gate: Tristen (a spare R4 with an Iono, powered, with
USB access; the tower bench boards serve when the tower is on).

- Flash the ESP32-S3 HCI controller firmware (ESP download mode),
  then the Zephyr application to the RA4M1.
- Prove C1 and C2 with a BLE client before Device Admin is
  involved: both names in one scan, both connected at once, a write
  on one session invisible on the other.
- Prove definition-of-done item 5 (bridge restore and reflash).
- Fallback if the ESP32-S3 controller refuses two extended
  advertising sets over HCI (open item 1): switch the app to
  per-identity legacy advertising and retest; if the controller
  refuses two simultaneous connections, the route is falsified and
  that verdict is reported, not worked around silently.

## Stage E: Integration proof (hardware gate, same board as D)

- Through Device Admin on the Mac: scan, classify both corners,
  connect both, run each motor channel independently with the real
  motors wired, per-corner disconnect-stop, STOP ALL.
- Power-cycle the board and restart the app: both bonds hold (C3).
- Run every claim's falsifier as a test, not a demo: try to make
  C1 to C5 fail, and record what actually happened.
- Exit proof: results written into docs/ with the claim statuses in
  specs/001-dual-peripheral/aee-claims.json updated to match the
  evidence, no further.

## Stage F: Close-out

- Final slop pass over the repo; build notes and findings brought
  current; the plan marked complete stage by stage.
- A status note to Brett Barker drafted for Tristen's approval
  (nothing is sent without his approval of the exact text).
- PRI stance unchanged throughout: v0.7.0 stays the show firmware
  on the show units. This plan's firmware runs on the spare board
  only, until Tristen says otherwise.

## Standing constraints on execution

- Spec-kit and AEE discipline: every stage's claims carry
  falsifiers; a stage closes on evidence, not on effort.
- No commit claims a result the record does not show.
- The Mac rules: never relaunch Device Admin, never swap bundle
  files under a running session, never restart bluetoothd while
  his app runs.
- Communications with Brett, Colin, or Akash happen only on
  Tristen's explicit approval of the exact text.
