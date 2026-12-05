# Two BLE peripherals on one Arduino UNO R4 WiFi

One Arduino UNO R4 WiFi presenting itself as **two independent Bluetooth LE
peripherals** at the same time: two names, two identity addresses, two
bonding relationships, two simultaneous connections, two GATT sessions.

Built for the Creative Racing Products pull-down lift controller, where one
controller box drives two motors (right front and left front car corners)
and the control app expects each corner to be its own device. The technique
is general, and the goal is to contribute it back to the Zephyr community.

## How it works

The UNO R4 WiFi has two processors:

- **Renesas RA4M1** (the main MCU, wired to the shield headers) runs a
  **Zephyr** application with Zephyr's Bluetooth host. Zephyr supports
  multiple local identities (`CONFIG_BT_ID_MAX`), each with its own
  advertiser, so one physical device appears as several distinct devices.
- **ESP32-S3** (the connectivity module) runs Espressif's stock
  **HCI controller firmware** (ESP-IDF `controller_hci_uart` example) and
  acts as a standard Bluetooth controller over the inter-chip UART. The
  ESP32-S3 radio supports multiple advertising sets and multiple
  simultaneous connections; the Arduino bridge firmware and ArduinoBLE
  simply never expose that.

Nothing in this repository modifies the RA4M1's Arduino bootloader path
beyond what the Zephyr board support already uses, and the ESP32-S3 can be
restored to the stock Arduino bridge firmware with the documented
espflash procedure at any time.

## Status

Phase 0 (source investigation) in progress. See `specs/001-dual-peripheral/`
for the requirements, claims, and falsifiers this project is held to.

This project does **not** replace the shipping lift controller firmware
(Arduino, v0.7.0) used at the PRI 2026 show. It is the platform track that
may succeed it.

## Layout

- `specs/` — spec-kit specifications with AEE claims and falsifiers
- `zephyr-app/` — the RA4M1 Zephyr application (Phase 1)
- `esp32-controller/` — ESP-IDF HCI controller project for the ESP32-S3 (Phase 1)
- `docs/` — wiring/UART facts, flashing and restore procedures, findings

## License

Apache-2.0, matching Zephyr, so the work can be contributed upstream
without relicensing friction.
