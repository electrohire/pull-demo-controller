# Spec 001: Two BLE peripheral identities on one UNO R4 WiFi

## Problem

The Pull-Down Controller needs one physical box to appear to the
control app as two independent devices, one per car corner (RF and LF),
because the app's device model, and the customer's naming convention
(CRP_P_XXXX_RF, CRP_P_XXXX_LF), treat each corner as its own device.

The stock Arduino stack cannot do this: ArduinoBLE on the UNO R4 WiFi
exposes exactly one peripheral identity, one advertisement, and one
connection. The ESP32-S3 radio underneath supports multiple advertising
sets and multiple connections; the limitation is the firmware layers
above it.

## Approach (Route B)

- ESP32-S3: ESP-IDF `controller_hci_uart` firmware, controller only,
  standard HCI over the inter-chip UART.
- RA4M1: Zephyr application using Zephyr's Bluetooth host with two local
  identities, based on Nordic's sdk-nrf `peripheral_with_multiple_identities`
  sample (upstream Zephyr's `peripheral_identity` sample cycles one identity
  at a time and is not the base). Per-identity bonding is not in either
  sample; it is this project's own addition (R3).
- Phase 2 ports the Pull-Down Controller firmware onto this platform: one GATT console
  service per identity, the existing auth gate per identity, and an Iono
  driver for the two motor channels (relays DO1-DO3 and DO4-DO6, limit
  inputs DI1/DI2 and DI4/DI5, limits-enable jumper on DI3).

## Requirements

- R1: The board advertises two connectable peripherals simultaneously,
  with distinct names and distinct identity addresses.
- R2: Both identities accept and hold connections at the same time, with
  independent GATT sessions (a write on one session never appears on the
  other).
- R3: Each identity bonds independently; both bonds survive a board
  power cycle; an unauthenticated central cannot use a bonded identity's
  console service.
- R4 (Phase 2): A motor command received on one identity actuates only
  that identity's motor channel.
- R5 (Phase 2): Disconnecting an identity stops that identity's running
  motor, preserving the safety semantics of the shipping firmware
  (stop on disconnect, per-direction limit stop, run timeout).

## Phases

- Phase 0: Source investigation. Pin the inter-chip UART (channel, pins,
  baud, flow control), the Zephyr board definition's current state, the
  ESP-IDF example's configuration surface, and the multi-identity
  sample's exact requirements. Findings recorded in `docs/`.
- Phase 1: Platform proof on a spare board. ESP32-S3 HCI firmware plus
  the Zephyr multi-identity application; R1-R3 demonstrated against the
  Device Admin app on macOS. Stock bridge restore procedure proven on
  the same board.
- Phase 2: Pull-down port. R4-R5, bench tested with motors, per the
  Pull-Down Controller test checklist discipline.
- Phase 3: Upstream contribution. Board devicetree/documentation and a
  sample, pull requested to zephyrproject-rtos/zephyr; any ESP-IDF gap
  found in Phase 1 reported or pull requested to espressif/esp-idf.

## Out of scope

- Replacing the shipping PRI firmware on its show deadline.
- WiFi. The ESP32-S3 is dedicated to Bluetooth in this design; the stock
  bridge's WiFi modem function is not carried over.
- More than two identities (the design must not preclude it, but two is
  the requirement).
