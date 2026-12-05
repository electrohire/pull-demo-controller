# Build notes

## Toolchains (staged 2026-12-04)

- Zephyr: upstream `zephyrproject-rtos/zephyr` at commit `66471af`
  (VERSION 4.5.99), west workspace at `~/workspace/akash-lift/route-b/ws`
  on the build VM. SDK 1.0.1 (`arm-zephyr-eabi` toolchain only) at
  `~/workspace/akash-lift/route-b/tools/zephyr-sdk-1.0.1`.
  Verified 2026-12-04: `arm-zephyr-eabi-gcc` 14.3.0 runs. The piecemeal
  SDK download has no SDK cmake package, so builds use
  `ZEPHYR_TOOLCHAIN_VARIANT=gnuarmemb` with
  `GNUARMEMB_TOOLCHAIN_PATH` set to the `arm-zephyr-eabi` folder.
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

## Known open items before first flash

1. ESP32-S3 controller: maximum extended advertising set count over
   HCI. Spec C1 needs 2. Proven or killed by the Phase 1 bench test.
2. Zephyr RA pinctrl values for SCI1 on P501/P502 (see the overlay
   file's VERIFY note).
3. ~~ESP-IDF Kconfig symbol names for the HCI UART pins and flow
   control~~ Done 2026-12-04: symbols verified against
   `components/bt/controller/esp32c3/Kconfig.in` (covers the S3) and
   pinned in `esp32-controller/sdkconfig.defaults.esp32s3`; the
   controller firmware builds clean for esp32s3.
