# Build notes

## Toolchains (staged 2026-12-04)

- Zephyr: upstream `zephyrproject-rtos/zephyr` at commit `66471af`
  (VERSION 4.5.99), west workspace at `~/workspace/akash-lift/route-b/ws`
  on the build VM. SDK 1.0.1 (`arm-zephyr-eabi` toolchain only) at
  `~/workspace/akash-lift/route-b/tools/zephyr-sdk-1.0.1`.
  Verified 2026-12-04: `arm-zephyr-eabi-gcc` 14.3.0 runs. The piecemeal
  SDK download has no SDK cmake package, so builds use
  `ZEPHYR_TOOLCHAIN_VARIANT=gnuarmemb` with
  `GNUARMEMB_TOOLCHAIN_PATH` set to `tools/gnuarmemb`, a shim folder
  whose `bin/` symlinks the SDK binaries under `arm-none-eabi-*`
  names (the gnuarmemb variant looks for that prefix; the SDK ships
  `arm-zephyr-eabi-*`).
  Host tools (dtc) installed at `tools/hosttools` (poky sysroot
  `usr/bin` goes on PATH); ninja comes from the route-b venv.
- ESP-IDF: upstream master, full clone at
  `~/workspace/akash-lift/route-b/tools/esp-idf`, tools at
  `~/workspace/akash-lift/route-b/tools/esp-idf-tools`.
- Staging scripts: `~/workspace/akash-lift/route-b/tools/stage-*.sh`.

## Licensing note

Nordic's `peripheral_with_multiple_identities` sample (sdk-nrf) is
`LicenseRef-Nordic-5-Clause`, not Apache-2.0. This repository is
Apache-2.0 for clean upstreaming to Zephyr, so the Zephyr application
here is original code written against the Zephyr Bluetooth APIs. The
sample informed the configuration pattern and the design only; do not
copy its source into this repo.

## ESP32 controller build (2026-12-04)

The ESP-IDF `controller_hci_uart` example builds clean for esp32s3
with this repo's sdkconfig (build exit 0). The compiled configuration
was verified in the generated sdkconfig: UART port 1, 115200 baud,
flow control off, TX GPIO5, RX GPIO6 (the dangerous TX GPIO4 default
is not in effect). Application binary 390,448 bytes, SHA-256
a1b46a2b1338663d... Build tree (not in git):
`~/workspace/akash-lift/route-b/build-esp32/controller_hci_uart`.

## Zephyr application build (2026-12-04)

`west build -b arduino_uno_r4@wifi` builds the app clean (exit 0):
FLASH 140,528 of 240 KB, RAM 27,564 of 32 KB. The generated
configuration and devicetree were verified: BT_ID_MAX,
BT_EXT_ADV_MAX_ADV_SET and BT_MAX_CONN all 2, SMP and settings on,
the `zephyr,bt-hci` chosen pointing at the bt-hci-uart node under
SCI1. Build tree (not in git): `~/workspace/akash-lift/route-b/build-zephyr`.

One gap found by that verification: the build has
`CONFIG_SETTINGS_NONE` and no flash driver, so settings (and with
them, bonds) have no persistent storage yet. That was open item 4;
it is closed by the Stage A work recorded below.

## Stage A: settings persistence (2026-12-04)

The app now carries a real settings backend, so bonds can persist
across a power cycle. Two corrections to what this file and the
plan said before the work was done:

- The RA4M1 is a Flash LP part, not Flash HP. The HAL's
  bsp_feature.h for the SoC states FLASH_HP is not available and
  FLASH_LP is, with the data flash at 0x40100000, 1 byte write
  size and a 1 KB erase block. The driver is therefore
  `soc_flash_renesas_ra_lp` (its FSP source, r_flash_lp.c, is
  compiled by the HAL when the driver is selected), not the HP
  driver named in the earlier version of open item 4.
- The RA4M1 package devicetree (r7fa4m1ab3cfm.dtsi) already
  describes both flash controllers and the 8 KB data flash region,
  with values matching the HAL header. What was missing was only a
  storage partition on the data flash and a settings backend
  selection in the app.

What changed: the app overlay adds a `storage` partition spanning
the data flash (the boards/renesas/ek_ra2a1 pattern), and prj.conf
selects CONFIG_FLASH, CONFIG_FLASH_MAP, CONFIG_NVS and
CONFIG_SETTINGS_NVS. Verified in the resulting build (exit 0):
the generated .config shows CONFIG_SETTINGS_NVS=y,
CONFIG_SETTINGS_NONE not set, CONFIG_FLASH=y, CONFIG_NVS=y and
CONFIG_SOC_FLASH_RENESAS_RA_LP=y; the generated devicetree shows
the storage partition under /soc/data-flash-ctrl/data-flash@40100000.
Sizes: FLASH 150,324 of 240 KB, RAM 29,244 of 32 KB (89 percent,
up from 84 percent before this stage).

This is build-verified only. Bond survival across an actual power
cycle is claim C3 and is proven at the bench, not here.

## Stage B: lift firmware port (2026-12-04)

The console service is now the lift terminal, per identity. Full
record in docs/lift-port.md; the short version:

- `src/Shell.h` is the lift repo's terminal core with one patch
  (session gate state moved into the struct; two sessions run at
  once). `src/lift.cpp` is the Zephyr adapter behind its ops table:
  per-channel motor sequencing on delayed work (50 ms relay settle,
  500 ms direction dead time), limit polling at 5 ms with the Iono
  debounce intervals, per-identity runout and access code in
  settings (`lift/<id>/runout`, `lift/<id>/code`), disconnect stop
  per channel. The console service gained the TX notify
  characteristic (`...0003`); RX writes route by the connection's
  identity and replies go only to the owning connection.
- Pins are gpio specs on `&arduino_header` in the app overlay
  (zephyr,user node), resolved through the board's gpio-map; relay
  outputs are driven off before Bluetooth starts. The mapping
  table is in docs/lift-port.md.
- Two build facts worth keeping: Zephyr 4.5's C++ switch is
  CONFIG_CPP (CONFIG_CPLUSPLUS does not exist), and Shell.h's
  `strncasecmp` needs `<strings.h>` under Zephyr's libc, included
  from lift.cpp.
- RAM: the port first built at 97.69 percent, over the 95 percent
  ceiling. Trims in prj.conf (log default level to warning, log
  ring 512, log thread stack 512, ISR stack 1024) brought it to
  92.22 percent. Final sizes: FLASH 157,280 of 240 KB (64.00
  percent), RAM 30,220 of 32 KB. Build exit 0.

Build-verified only, like Stage A. The behavior claims (C4, C5)
are proven at the bench in Stages E and F.

## Stage B follow-up: task watchdog (2026-12-04)

The Stage B port carried one known gap, recorded in
docs/lift-port.md: no task watchdog, where the Arduino build runs
a 5 s one. Closed the same day, before any flash:

- Mechanism: Zephyr's task watchdog subsystem (CONFIG_TASK_WDT),
  two channels at 5000 ms, the Arduino build's WATCHDOG_TIMEOUT.
  The lift channel is fed from the limit poll handler (5 ms, on
  the system workqueue with the motor sequencing and run timeout
  work); the main channel is fed from a supervision loop in the
  main thread after startup. The feeds come from those work
  points, not from a separate feeder thread.
- Expiry: the subsystem's timer callback (ISR context) drives all
  six relay outputs off with plain GPIO writes first
  (lift_watchdog_trip in src/lift.cpp: no mutexes, no work items),
  then sys_reboot(SYS_REBOOT_COLD).
- Hardware layer: the RA watchdog (wdt_renesas_ra driver; the
  app overlay enables the SoC's &wdt node) runs as the
  subsystem's hardware fallback. It is fed only while the
  subsystem timer runs: 3000 ms requested window
  (CONFIG_TASK_WDT_MIN_TIMEOUT 1000 + HW_FALLBACK_DELAY 2000;
  the driver picks the closest period its divider/cycle table
  supports), fed at least every 1000 ms. A hang that stops the
  timer or locks interrupts therefore still ends in a hardware
  reset, and the reset drops the relays.
- Verified in the build (exit 0): CONFIG_TASK_WDT=y,
  CONFIG_TASK_WDT_CHANNELS=2, CONFIG_TASK_WDT_HW_FALLBACK=y and
  CONFIG_WDT_RENESAS_RA=y in the generated .config, and the wdt
  node at status "okay" in the generated devicetree. Sizes:
  FLASH 160,536 of 240 KB (65.32 percent), RAM 30,444 of 32 KB
  (92.91 percent, 224 bytes over the Stage B build, under the
  95 percent ceiling).

Build-verified only. A deliberate-hang bench test is Stages E/F
work, alongside claims C4/C5.

## Diagnostic register stream (2026-12-05)

Pre-Stage-F instrument, build-verified only, not flashed. Full
design in docs/reg-stream.md. The short version:

- `zephyr-app/Kconfig` adds CONFIG_LIFT_REG_STREAM (default n)
  and CONFIG_LIFT_REG_STREAM_PERIOD_MS (default 100). With the
  option on, `zephyr-app/src/reg_stream.c` compiles in (wired via
  target_sources_ifdef in the app CMakeLists): a thread snapshots
  the RA4M1 ioport PODR (output latch) and PIDR (input state) for
  ports 0, 1 and 3 straight from the registers (bases 0x40040000 +
  n * 0x20, PODR at +0x00, PIDR at +0x06, per the RA4M1 CMSIS
  header) and printk's one text frame per snapshot on the existing
  SCI9 console, at 10 Hz and on any change in the decoded pin set.
  The frame carries firmware uptime, the raw registers, and the
  eleven Iono signals decoded per pin, so a host monitor
  (tools/regstream_monitor.py, Python standard library only) can
  timestamp and flag transitions for Stage F's command-to-pin
  correlation.
- Product build unchanged, proven not assumed: the tree at
  bc9402c (before this change) and the product build after it
  produce a bit-identical zephyr.bin (SHA-256
  c3377849ac36bdbc6f4dc75b067cc8b7a1e25818c7046ff2b13240316c7480c5),
  FLASH 159,740 of 240 KB (65.00 percent), RAM 26,608 of 32 KB
  (81.20 percent). The product .config shows the option not set,
  the ELF carries no stream format strings, and no reg_stream
  object is compiled.
- Stream build (west build with -DCONFIG_LIFT_REG_STREAM=y, build
  tree ../build-zephyr-regstream): exit 0, FLASH 160,392 of
  240 KB (65.26 percent), RAM 28,344 of 32 KB (86.50 percent);
  +652 B FLASH and +1,736 B RAM over the product build (the
  1536-byte stream thread stack plus its statics). The generated
  .config shows CONFIG_LIFT_REG_STREAM=y and PERIOD_MS=100, and
  the frame format strings are present in the ELF.
- The host monitor was exercised against a pty with synthetic
  frames: banner passthrough, frame parsing and per-pin transition
  flagging all verified. It has not run against the board; that is
  Stage F, which flashes the stream build for its bench session.

## Rename pass (2026-12-05)

The project is renamed Pull-Down Controller (owner order,
2026-12-04). The GitHub repo is electrohire/pull-demo-controller;
the local clone moved to
`~/workspace/akash-lift/route-b/pull-demo-controller`.

- `src/lift.cpp` / `src/lift.h` are now `src/pull_down.cpp` /
  `src/pull_down.h`; the `lift_*` adapter API is `pull_down_*`;
  `LIFT_IDENTITY_COUNT`, `LIFT_FW_VERSION` and
  `LIFT_TARGET_NAME` are `PULL_DOWN_*`; the log module is
  `pull_down_terminal`.
- `CONFIG_LIFT_REG_STREAM` and `CONFIG_LIFT_REG_STREAM_PERIOD_MS`
  are `CONFIG_PULL_DOWN_REG_STREAM` and
  `CONFIG_PULL_DOWN_REG_STREAM_PERIOD_MS`.
- The settings subtree is renamed `lift/` -> `pulldown/` (keys
  `pulldown/<id>/runout`, `pulldown/<id>/code`). Consequence:
  per-identity run timeouts and changed access codes stored
  under the old keys are not read by the renamed build; both
  identities come up on factory defaults (60,000 ms, code 0001)
  at the first boot of the renamed build and store under the
  new keys from then on. Bonds are unaffected: they live under
  the `bt/` subtree, which is unchanged.
- `docs/lift-port.md` is now `docs/pull-down-port.md`.
  Historical records (the bench log, the dated sections above,
  findings-2026-12-04.md) keep their original wording.
- Builds after the rename (same west loop): product FLASH
  160,204 of 240 KB, RAM 27,048 of 32 KB. Against the
  pre-rename tree built the same day (160,188 / 27,048):
  FLASH +16 B, exactly the growth of the renamed string
  literals (settings key format +4, subtree name +4, log
  module name +4, one log string +4); RAM unchanged.
  Register-stream build: FLASH 160,856, RAM 28,784; the
  stream's cost over the product build is unchanged at
  +652 B FLASH and +1,736 B RAM. The product ELF carries no
  stream format strings and its .config shows the option not
  set; the stream build's .config shows
  CONFIG_PULL_DOWN_REG_STREAM=y, and the host monitor still
  passes its pty check (banner passthrough, frame parsing,
  transition flagging).

## Known open items before first flash

1. ESP32-S3 controller: maximum extended advertising set count over
   HCI. Spec C1 needs 2. Proven or killed by the Phase 1 bench test.
4. ~~Settings persistence~~ Done 2026-12-04: see the Stage A
   section above. NVS backend on a storage partition spanning the
   RA4M1 data flash, build-verified; bench proof is claim C3.
2. ~~Zephyr RA pinctrl values for SCI1 on P501/P502~~ Done
   2026-12-04 from the staged tree: the board target is
   `arduino_uno_r4@wifi`; the SoC devicetree (ra4-cm4-common.dtsi)
   already carries the sci1 node with its uart child and interrupt
   slots 4-7; the pin groups use `RA_PSEL(RA_PSEL_SCI_1, 5, 1)` for
   TXD1 on P501 and `RA_PSEL(RA_PSEL_SCI_1, 5, 2)` for RXD1 on P502,
   mirroring the board's own sci9_default. The app overlay was
   rewritten to this idiom (the scaffold referenced a `&uart1` label
   that does not exist in the RA devicetree and carried no pinctrl).
3. ~~ESP-IDF Kconfig symbol names for the HCI UART pins and flow
   control~~ Done 2026-12-04: symbols verified against
   `components/bt/controller/esp32c3/Kconfig.in` (covers the S3) and
   pinned in `esp32-controller/sdkconfig.defaults.esp32s3`; the
   controller firmware builds clean for esp32s3.
