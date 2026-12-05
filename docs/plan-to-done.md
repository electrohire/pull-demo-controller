# Plan to done: two peripherals, the CHMS app as the real controller

Ordered by Tristen Pierson, 2026-12-04; scope corrected the same day:
Device Admin is a testing tool and only ever needs one connection at
a time. The real application is the CHMS app: the full dual-corner
idea is added there on a branch of its master. This plan is executed
stage by stage without stopping at checkpoints. A stage that hits a
genuine blocker names the blocker and its owner, and work continues
on every stage that does not depend on it. Status is reported as
stages close, with the evidence, not as percentages.

## Status addendum, 2026-12-05

The project is renamed: it is the Pull-Down Controller, and the
repositories are electrohire/pull-demo-controller (this one) and
Creative-Racing-Products/pull-demo-controller (the shipping
firmware). Shipped device identities are unchanged (CRP_LIFT_ /
CRPL- on the v0.7.0 units; CRP_P_ on this platform).

Stage D is closed (CHMS branch feature/pull-down-dual-corner).
Stage E is executed; its record is the bench log, sections 1 to
15. C1 is supported. Four defects found on the way were fixed:
the HCI flow-control bring-up failure (bc9402c), the advertising
restart lost after a disconnect (7b52b82), the one-slot bond
store (61c4937, CONFIG_BT_MAX_PAIRED=4), and the CHMS app's
auth-write race (fixed in the app, CHMS commit 1f9d5b7). The
diagnostic register stream (f99876f) is in the tree, off in the
product build.

C2 is blocked, and the blocker is named: the ESP32-S3
controller's link layer kills any second connection to the same
central about six connection events in, with zero ACL traffic
on the new connection (bench log sections 14 and 15). The
version bisection in section 15 settles that no ESP-IDF pin
escapes it (5.5.6, 6.1.1 and the 6.3.0-dev snapshot all fail
identically); the common element is Espressif's closed
controller library. Stage F therefore dispositions C2 against
a changed controller architecture. The controller-tree
recommendation from section 15.4 is recorded, not actioned: no
re-vendoring of esp32-controller/ is warranted; if the program
later prefers a tagged release for supportability, v6.1.1 is
the candidate of record. The upstream deliverable is a defect
report to Espressif carrying sections 14 and 15.

## Definition of done

All six, demonstrated on the bench, with the evidence recorded in
this repository:

1. One UNO R4 WiFi running this firmware advertises two connectable
   peripherals at the same time, `CRP_P_0001_RF` and `CRP_P_0001_LF`,
   with distinct identity addresses (claim C1).
2. Both identities hold connections at the same time with
   independent GATT sessions, proven with a BLE test client
   (claim C2). Device Admin is not the tool for this proof; it is a
   one-at-a-time testing tool.
3. Device Admin works with the board for testing: it scans,
   classifies, connects to, authenticates with, and commands each
   identity one at a time, for both identities.
4. Each identity bonds independently; both bonds survive a board
   power cycle and an app restart (claim C3).
5. Disconnecting one corner stops that corner's running motor and
   leaves the other corner's state untouched (claim C5), and a
   command on one identity never actuates the other channel
   (claim C4).
6. The CHMS app, on a branch of its master, carries the full idea:
   it connects to both corners and controls both, with the corner
   layout and ride-height integration from the 2026-12-01 design.
   The ESP32-S3 stock bridge restore is proven on the bench board
   (restore, verify normal Arduino use, reflash the HCI firmware,
   re-verify item 1).

## Stage A: Settings persistence (firmware, software only) — DONE

Closed 2026-12-04, commit ea0287a. Build clean with
CONFIG_SETTINGS_NVS and a storage partition on the data flash;
persistence is build-verified, not yet bench-proven (the C3 proof
belongs to Stages E and F). Two premises in the original stage text
were wrong and were corrected on evidence: the RA4M1 is a Flash LP
part, not HP (the HAL feature header says so), so the LP flash
driver is the path; and the RA4M1 devicetree already describes the
data flash, so the app adds only the storage partition, following
the ek_ra2a1 pattern. Details in docs/build-notes.md.

## Stage B: Pull-down firmware port (firmware, software only) — DONE

Port the shipping Pull-Down Controller's behavior (v0.7.0 semantics) into
the Zephyr app, per identity:

- The console service becomes the pull-down terminal: the existing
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

Done 2026-12-04: build exit 0 (FLASH 157,280 of 240 KB, RAM 30,220
of 32 KB, 92.22 percent, under the 95 percent ceiling). The port
record, pin mapping table, command cross-check and deviations are
in docs/pull-down-port.md; build facts in docs/build-notes.md. One
correction to this stage's working summary, recorded in
docs/pull-down-port.md: the auth gate follows the sources (Shell.h,
TERMINAL.md, SECURITY.md), which gate motion and settings changes
only, not every command but `auth`. Build-verified only; the
behavior claims are bench work in Stages E and F.

## Stage C: Device Admin as the test tool (app, software only) — DONE

Closed 2026-12-04, crscale commit 40fb91e4, app version 1.4.1
staged (not swapped in). Root cause of the classification defect:
the scan-time rule required the Nordic UART Service UUID in the
scan record's service list, which macOS scans routinely omit, so
genuine pull-down units classified as "other" and took the scale path. The
fix classifies deterministically from the advertised name. Two
corrections the code forced: the Route B firmware serves its
terminal on the console service, not the Nordic UART Service, so
Device Admin now accepts either service after GATT discovery; and
CRP_P_ connects skip the Arduino boards' bond drop, because this
firmware keeps its bonds by design. Suites: 1011 passed, the same
3 pre-existing environmental failures as the baseline (Node is not
installed on that Mac), zero regressions; harness 22 of 22. The
detail is in the crscale repo's record.

Device Admin stays a single-session tool. What it needs for this
program, in the crscale repo under its existing test discipline:

- Reliable pull-down classification at scan time for CRP_LIFT_ and
  CRP_P_ names, so a pull-down unit never takes the scale connect path
  (the 2026-12-04 defect: a misclassified unit's bond reset poisons the
  state for the correct path).
- The existing pull-down test controls working against a CRP_P_
  identity: connect, auth, per-direction run, stop, status, with
  the corner (RF or LF) shown from the device name.
- Exit proof: the full crscale test suites pass, plus the browser
  harness across the relevant states. The new version is staged
  only; it is swapped in when Tristen's running window is closed,
  and verification runs through his instance or not at all. Device
  Admin is never relaunched on his Mac by the agent.

## Stage D: CHMS application (the real app) — DONE

Closed 2026-12-05, CHMS branch feature/pull-down-dual-corner
(commit 1f9d5b7): the branch builds, carries the dual-corner
pull-down control, and is installed on the Pixel 6. Its bench
exercise against the board is Stage F.

The CHMS project (set up on tower-compute with Android Studio and
its SDK requirements pinned) is where the product lives:

- Branch its master for this work.
- Add the dual-peripheral pull-down control: discover and connect
  both CRP_P_ corners, hold both sessions, and present the corner
  layout from the 2026-12-01 design (per-corner card, direction
  controls with the cumulative step box, GO against the corner's
  CHMS ride-height reading, STOP per corner and STOP ALL, release
  all).
- The test device of record is Tristen's Pixel 6, connected to
  tower-compute by USB and already in developer mode with USB ADB
  and Wireless ADB enabled; no phone setup is owed by anyone.
- Exit proof: the branch builds; the feature is exercised against
  the bench board in Stage F, with the branch build installed on
  the Pixel 6 over ADB from tower-compute.

## Stage E: Bench bring-up (hardware gate) — EXECUTED

Executed 2026-12-04 and 2026-12-05. The record is
docs/bench-log-2026-12-04.md, sections 1 to 15: C1 proven, the
bridge restore proven, and C2 falsified on the current
controller build (see the status addendum above).

The bench stack, an Iono Uno with an Arduino UNO R4 WiFi, is
connected to tower-compute by USB (owner, 2026-12-04), the same
machine that hosts the Pixel 6. Flashing and bench work run from
the tower. The only remaining gate is tower-compute being powered
on; no hardware setup is owed by anyone.

- Flash the ESP32-S3 HCI controller firmware (ESP download mode),
  then the Zephyr application to the RA4M1.
- Prove C1 and C2 with a BLE test client before any app is
  involved: both names in one scan, both connected at once, a write
  on one session invisible on the other.
- Prove the bridge restore and reflash (definition of done, item 6,
  second half).
- Fallback if the ESP32-S3 controller refuses two extended
  advertising sets over HCI (open item 1): switch the app to
  per-identity legacy advertising and retest; if the controller
  refuses two simultaneous connections, the route is falsified and
  that verdict is reported, not worked around silently.

## Stage F: Integration proof (hardware gate, same board as E)

Status 2026-12-05: the items that need two simultaneous
connections from one central are blocked on the ESP32-S3
controller defect recorded in the status addendum; they wait
on the changed-controller decision. The remaining items
proceed.

- Through Device Admin on the Mac, one identity at a time: scan,
  classify, connect, auth, run each motor channel with the real
  motors wired, disconnect-stop per corner.
- CRScale regression: the same staged Device Admin build against a
  real CRScale. Stage C changed shared classification, transport,
  and connect code, and the unit suites passing is not a hardware
  regression proof. Connect, live readings, and the standard scale
  workflows must behave as they did before the Stage C changes;
  any regression blocks this stage's close and is fixed before the
  plan proceeds.
- Through the CHMS branch on the Pixel 6 (installed over ADB from
  tower-compute): both corners connected, independent control of
  both channels, ride-height driven GO and STOP.
- Power-cycle the board and restart the apps: both bonds hold (C3).
- Run every claim's falsifier as a test, not a demo: try to make
  C1 to C5 fail, and record what actually happened.
- Exit proof: results written into docs/ with the claim statuses in
  specs/001-dual-peripheral/aee-claims.json updated to match the
  evidence, no further.

## Stage H: Multiplexed terminal (Spec 002) — bench proof DONE 2026-12-05, two CHMS defects open

Commissioned by the owner's multiplex decision of 2026-12-05
(one encrypted connection, two independently authenticated
corner sessions), after the two-link experiments closed
(section 17 on main). Phases 1 to 3 built the spec, the
firmware, and the app wrapper; Phase 4 ran the bench proof
(bench log section 18).

- C2 disposition: superseded by the owner's 2026-12-05
  multiplex decision; the underlying controller defect record
  (sections 14–15, Espressif issue #19564) stands.
- Claims M1 to M6 are all supported on the bench evidence:
  independent per-corner auth on one connection (M1), no
  cross-corner actuation at the pins by the register stream
  (M2), CLOSE stopping only its corner (M3), link loss
  stopping both corners with both timings measured (M4),
  lease expiry stopping a silent app's corner at its 3000 ms
  bound (M5), and the single bond plus per-corner settings
  surviving a power cycle (M6). The companion ESP32 image
  closed the section 16.6 register-stream transport gap.
- Two firmware defects were found by the proof and fixed:
  the BT RX stack overflow that faulted every corner command
  (CONFIG_BT_RX_STACK_SIZE 1200 to 3072) and the silently
  dropped reply lines past the 3-deep ACL TX pool (bounded
  -ENOMEM retry in tx_line).
- Two CHMS v37 defects are recorded open (bench log 18.6):
  the first-attach ordering that loses the auth trigger, and
  the untagged stop sent before the session is ready. The
  app's steady path (one connection, both corners authed,
  both cards Ready) is proven. The pull-down-via-CHMS item of
  the definition of done closes for the multiplexed board
  when those two are fixed and re-proven.
- Board state at the stage's close: the owner's 09:24 ET
  order stopped board operations and assigned the tower board
  carrying the multiplex build to an Arduino-stack restore by
  another agent; the board was left in the verified multiplex
  product configuration (bench log 18.7) for that restore to
  take over.

## Stage G: Close-out

- The rename and slop pass ordered on 2026-12-04 ran on
  2026-12-05 across all four codebases (this repository, the
  firmware repository, Device Admin in crscale, and the CHMS
  branch); the rest of this stage closes after Stage F.
- Slop check over everything this plan produced, in all three
  places it lives: this repository, the Device Admin changes in the
  crscale repo, and the CHMS branch. Every claim in every document
  and commit checked against its evidence, stale statements and
  leftover placeholder markers removed, names and numbers
  consistent across files, nothing asserted that the bench record
  does not show. The plan is not done until this pass is done.
- Build notes and findings brought current; the plan marked
  complete stage by stage.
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
