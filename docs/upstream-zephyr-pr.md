# Upstream Zephyr board-support PR (Thread A)

Recorded 2026-12-05. This is the Zephyr contribution owed at
close-out: the SCI1 + bt-hci-uart board support for the Arduino
UNO R4 WiFi that this program's firmware first carried as an
application overlay (zephyr-app/boards/arduino_uno_r4_wifi.overlay),
moved into the board definition upstream.

- PR: https://github.com/zephyrproject-rtos/zephyr/pull/128391
  (OPEN on submission; title "boards: arduino: uno_r4: add
  Bluetooth HCI support on WiFi")
- Fork and branch: tbitcs/zephyr, branch
  board/uno-r4-wifi-bt-hci, based on zephyrproject-rtos/zephyr
  main at 51a759b5ccb.
- Commit: 3b81339f481ddd18b2bfeec42731513b490545b3 (single
  commit, authored and signed off by Tristen Pierson).
- Files changed upstream (all under boards/arduino/uno_r4/):
  Kconfig.defconfig (new; BT_HCI_ACL_FLOW_CONTROL defaults to n
  when BT is on and the revision is wifi), arduino_uno_r4_wifi
  .overlay (SCI1 enabled with the bt-hci-uart child, zephyr,bt-hci
  chosen, storage partition over the 8 KiB data flash),
  arduino_uno_r4_wifi-pinctrl.dtsi (sci1_default: TXD1 P501,
  RXD1 P502), arduino_uno_r4_wifi.yaml (bluetooth listed as
  supported), doc/index.rst (Bluetooth section).

Verification on this machine before submission:

- samples/bluetooth/peripheral built for arduino_uno_r4@wifi
  with no application overlay: FLASH 156,512 B of 240 KB, RAM
  26,029 B of 32 KB. The generated devicetree carries the
  bt-hci-uart node on SCI1 at 115200 baud with zephyr,bt-hci
  pointing at it, and the generated config leaves
  CONFIG_BT_HCI_ACL_FLOW_CONTROL unset.
- samples/basic/blinky built clean for arduino_uno_r4@wifi and
  arduino_uno_r4@minima (no regression on either revision).
- scripts/ci/check_compliance.py -c upstream/main..HEAD: 36
  checks, 0 failures.
- The storage partition is the same layout this program proved
  on the bench board (bond persistence across power cycles,
  claim C3).

Working trees: the fork clone is at
~/workspace/akash-lift/route-b/zephyr-upstream on this machine,
inside a west workspace rooted at ~/workspace/akash-lift/route-b
(modules fetched there). The clone is a blob-filtered partial
clone seeded from the program's existing Zephyr tree; the
upstream remote is configured as its promisor.

Status tracking: the PR's state lives on GitHub. Reviewer
feedback is handled in the PR; this record is updated when the
PR merges or closes.
