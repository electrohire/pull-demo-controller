# Two BLE peripherals on one Arduino UNO R4 WiFi

One Arduino UNO R4 WiFi presenting itself as **two independent Bluetooth LE
peripherals** at the same time: two names, two identity addresses, two
bonding relationships, two simultaneous connections, two GATT sessions.
That is the goal this repository is held to; the Status section below
records what is proven so far and what is not.

Built for the Creative Racing Products Pull-Down Controller, where one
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
  ESP32-S3 radio supports multiple advertising sets and simultaneous
  connections; the Arduino bridge firmware and ArduinoBLE simply
  never expose that. One limit the bench work found in the
  controller itself is recorded under Status.

The ESP32-S3 side is reversible by design: Arduino documents an espflash
procedure that restores the stock bridge firmware. That restore is
proven on the Phase 1 bench board (bench log section 7: restore,
normal Arduino use verified, HCI firmware reflashed, item 1 of the
definition of done re-verified).

## Status

Phase 0 (source investigation) is complete; its findings are in `docs/`.
Phase 1 ran on the bench on 2026-12-04 and 2026-12-05; the full record
is `docs/bench-log-2026-12-04.md`, sections 1 to 15.

Claim C1 is **supported**: one board advertises `CRP_P_0001_RF` and
`CRP_P_0001_LF` at the same time, with distinct identity addresses,
and the CHMS app has connected to each identity. Holding both
connections at once from one central is exactly what the controller
defect below prevents.

Four defects found on the way were fixed in this repository: the HCI
flow-control bring-up failure (commit bc9402c), the advertising
restart lost after a disconnect (7b52b82), the one-slot bond store
(61c4937, `CONFIG_BT_MAX_PAIRED=4`), and the diagnostic register
stream added as a pre-Stage-F instrument (f99876f, off in the product
build).

Claim C2 is **blocked on the ESP32-S3 controller**: its link layer
kills any second connection to the same central about six connection
events in, with zero ACL traffic on the new connection (bench log
sections 14 and 15; reproduced from three central stacks, and across
ESP-IDF 5.5.6, 6.1.1 and the 6.3.0-dev snapshot, so no ESP-IDF
version pin escapes it). Two links to two different centrals work
concurrently. C2 will be dispositioned against a changed controller
architecture, not a configuration or version change; the shipping
one-Iono-per-motor topology remains the known-good fallback. The
upstream deliverable is a defect report to Espressif carrying
sections 14 and 15.

Claims C3 to C5 remain draft; their bench proof is Stage F work in
`docs/plan-to-done.md`. See `specs/001-dual-peripheral/` for the
requirements, claims, and falsifiers this project is held to.

This project does **not** replace the shipping Pull-Down Controller
firmware (Arduino, v0.7.0) used at the PRI 2026 show. It is the
platform track that may succeed it.

## Layout

- `specs/` — spec-kit specifications with AEE claims and falsifiers
- `zephyr-app/` — the RA4M1 Zephyr application (Phase 1)
- `esp32-controller/` — ESP-IDF HCI controller project for the ESP32-S3 (Phase 1)
- `docs/` — the Phase 0 findings, the build notes, the plan to done,
  and the bench log

## License

Apache-2.0, matching Zephyr, so the work can be contributed upstream
without relicensing friction.
