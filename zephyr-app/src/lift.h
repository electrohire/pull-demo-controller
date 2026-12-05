/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Lift terminal adapter: the C interface between main.c (Bluetooth
 * setup and the console GATT service) and lift.cpp (the per-identity
 * lift channels: shell sessions, Iono GPIO, motor safety sequencing).
 */
#ifndef LIFT_H
#define LIFT_H

#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

struct bt_conn;
struct bt_gatt_attr;

#define LIFT_IDENTITY_COUNT 2

/* Advertised name of an identity ("CRP_P_0001_RF" / "CRP_P_0001_LF"). */
const char *lift_identity_name(uint8_t id);

/* Configure the relay outputs (idle off) and the limit inputs, and
 * take the initial input readings. Call before bt_enable() so the
 * relays are in a known off state before Bluetooth starts. */
void lift_gpio_init(void);

/* Bind the console service TX characteristic attribute, used for all
 * terminal notifications. Call once at startup. */
void lift_bind_tx(const struct bt_gatt_attr *tx_attr);

/* Load the per-identity run timeouts and access codes from settings
 * and wire up the shell instances. Call after settings_load() and
 * after the BLE identities exist. */
void lift_settings_init(void);

/* Connection lifecycle for one identity. lift_on_connect starts a
 * fresh (locked) shell session; lift_on_disconnect stops that
 * identity's motor channel immediately and re-locks the session. */
void lift_on_connect(uint8_t id, struct bt_conn *conn);
void lift_on_disconnect(uint8_t id);

/* A CCC changed somewhere on the console service: greet any
 * connected session whose notifications are now enabled. */
void lift_on_ccc_changed(void);

/* Feed received RX bytes for one identity's session. Returns len,
 * like a GATT write callback. */
ssize_t lift_on_write(uint8_t id, struct bt_conn *conn,
		      const uint8_t *data, uint16_t len);

/* Task watchdog glue. main() creates the watchdog channels and hands
 * the lift channel to lift_watchdog_arm(); the limit poll then feeds
 * it on every run, so a wedged system workqueue (the poll, the motor
 * sequencing and the run timeout all run on it) starves the channel.
 * lift_watchdog_trip() is the expiry action for the relay half: it
 * runs in the task watchdog's timer (ISR) context and drives all
 * six relay outputs off with plain GPIO writes only, no mutexes, no
 * work items, nothing that waits on the code that hung. The caller
 * resets the system right after it returns. */
void lift_watchdog_arm(int channel_id);
void lift_watchdog_trip(void);

#ifdef __cplusplus
}
#endif

#endif /* LIFT_H */
