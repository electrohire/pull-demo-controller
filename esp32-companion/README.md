# ESP32-S3 HCI controller + console-forwarding companion (TEST configuration)

This is a test-only variant of `esp32-controller/`. It runs the same
controller-only HCI firmware on UART1, and additionally bridges the
RA4M1's console link (ESP32 UART0, GPIO43/44, to the RA4M1's SCI9) to
the board's USB-Serial-JTAG port, so a host on the tower can read the
RA4M1's Zephyr console — and with it the diagnostic register stream
(`docs/reg-stream.md`) — while BLE works.

## Why it exists

With the product image in `esp32-controller/`, the RA4M1 console
reaches a host only through the stock Arduino bridge firmware, and
the bridge cannot be in place while the HCI controller firmware is
what makes BLE work. Stage F hit exactly that wall: the
register-stream build ran on the board, but zero frames were
observable on the tower (bench log section 16.6). This companion
closes the transport gap for bench work. It is not a product image
and is never the shipping configuration; the product image's
behavior is unchanged by this folder's existence.

## The delta from esp32-controller/

Everything is identical to `esp32-controller/` (same vendored
ESP-IDF `controller_hci_uart` example, same sdkconfig defaults,
same marked GPIO4/GPIO9 board patch in `main/main.c`) except, all
in `main/main.c` and marked "Companion-only addition" in the code:

- A bridge task pair started at the end of `app_main`: UART0
  (115200 8N1, TX GPIO43 / RX GPIO44) to USB-Serial-JTAG and back,
  1024-byte buffers each way.
- The ESP32's own logging is silenced (`esp_log_level_set("*",
  ESP_LOG_NONE)`) after the drivers are installed and before the
  bridge tasks start, so no ESP32 log line can land inside an
  RA4M1 frame on the shared USB wire. Boot lines (including the
  RA4M1 reset pulse line) are emitted before the silence and pass
  through the host monitor as non-frame lines.
- `main/CMakeLists.txt` adds `esp_driver_usb_serial_jtag` to the
  component requirements, and the project name is
  `controller_hci_uart_companion`.

The board configuration table in `esp32-controller/README.md`
(HCI on UART1, TX GPIO5 / RX GPIO6, 115200, flow control disabled)
applies here unchanged and is just as load-bearing: GPIO4 is the
RA4M1 reset line, not a UART pin.

## Bench use

Flash this image to the ESP32 in place of the product controller
image, and the register-stream Zephyr build to the RA4M1, by the
same routes Stage F used (ESP32 by its download route, RA4M1 by
the app-image route). The board then enumerates on the tower as
its usual ttyACM; `tools/regstream_monitor.py` reads the REG
frames from it. Restore the product controller image from
`esp32-controller/` when the bench work is done; the two images
are interchangeable on the ESP32 and nothing else on the board
changes.
