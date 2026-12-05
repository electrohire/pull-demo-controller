# ESP32-S3 HCI controller firmware

The ESP32-S3 on the UNO R4 WiFi runs Espressif's stock controller-only
HCI firmware, so Zephyr on the RA4M1 sees a standard Bluetooth controller
over the inter-chip UART.

## Base

ESP-IDF example `examples/bluetooth/hci/controller_hci_uart`
(ESP32-S3 is a listed supported target). Build that example with the
sdkconfig in this folder; no example code changes are needed.

## Required configuration for this board

The example's defaults do **not** match the R4's wiring. Applying them
unmodified would put HCI TX on GPIO4, which on this board is the
RA4M1's RESET line. Verify every row before flashing:

| Setting | Value | Why |
| --- | --- | --- |
| Target | esp32s3 | The module on the R4 WiFi |
| HCI mode | UART H4 | Standard HCI for a third-party host |
| HCI UART | UART1 | The board's modem link (not UART0, the console link) |
| TX pin | GPIO5 | To RA4M1 P502 (SCI1 RX) |
| RX pin | GPIO6 | From RA4M1 P501 (SCI1 TX) |
| Baud | 115200 | Matches the board link; also the example default |
| HW flow control | **disabled** | RTS/CTS are not wired between the chips |
| Vendor-specific HCI commands | disabled (default) | Required for a third-party host stack |

The Kconfig symbols are pinned in `sdkconfig.defaults.esp32s3`,
verified against `components/bt/controller/esp32c3/Kconfig.in` in
ESP-IDF master (that controller Kconfig covers the ESP32-S3). The
firmware builds clean from these files; see `docs/build-notes.md`.

## Flashing and restore

Flashing uses ESP download mode on the R4 (the documented Arduino
procedure). The stock bridge firmware can be restored at any time with
the documented espflash procedure, returning the board to normal
Arduino use. Record the restore proof for the Phase 1 board in
`../docs/` when it is done.
