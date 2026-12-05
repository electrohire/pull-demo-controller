/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Pull-down terminal adapter: the C interface between main.c (Bluetooth
 * setup and the console GATT service) and pull_down.cpp (the per-identity
 * pull-down channels: shell sessions, Iono GPIO, motor safety sequencing).
 */
#ifndef PULL_DOWN_H
#define PULL_DOWN_H

#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

struct bt_conn;
struct bt_gatt_attr;

#define PULL_DOWN_IDENTITY_COUNT 2

/* Advertised name of an identity ("CRP_P_0001_RF" / "CRP_P_0001_LF"). */
const char *pull_down_identity_name(uint8_t id);

/* Configure the relay outputs (idle off) and the limit inputs, and
 * take the initial input readings. Call before bt_enable() so the
 * relays are in a known off state before Bluetooth starts. */
void pull_down_gpio_init(void);

/* Bind the console service TX characteristic attribute, used for all
 * terminal notifications. Call once at startup. */
void pull_down_bind_tx(const struct bt_gatt_attr *tx_attr);

/* Load the per-identity run timeouts and access codes from settings
 * and wire up the shell instances. Call after settings_load() and
 * after the BLE identities exist. */
void pull_down_settings_init(void);

/* Connection lifecycle for one identity. pull_down_on_connect starts a
 * fresh (locked) shell session; pull_down_on_disconnect stops that
 * identity's motor channel immediately and re-locks the session. */
void pull_down_on_connect(uint8_t id, struct bt_conn *conn);
void pull_down_on_disconnect(uint8_t id);

/* A CCC changed somewhere on the console service: greet any
 * connected session whose notifications are now enabled. */
void pull_down_on_ccc_changed(void);

/* Feed received RX bytes for one identity's session. Returns len,
 * like a GATT write callback. */
ssize_t pull_down_on_write(uint8_t id, struct bt_conn *conn,
		      const uint8_t *data, uint16_t len);

/* Task watchdog glue. main() creates the watchdog channels and hands
 * the pull-down channel to pull_down_watchdog_arm(); the limit poll then feeds
 * it on every run, so a wedged system workqueue (the poll, the motor
 * sequencing and the run timeout all run on it) starves the channel.
 * pull_down_watchdog_trip() is the expiry action for the relay half: it
 * runs in the task watchdog's timer (ISR) context and drives all
 * six relay outputs off with plain GPIO writes only, no mutexes, no
 * work items, nothing that waits on the code that hung. The caller
 * resets the system right after it returns. */
void pull_down_watchdog_arm(int channel_id);
void pull_down_watchdog_trip(void);

#ifdef __cplusplus
}
#endif

#endif /* PULL_DOWN_H */
