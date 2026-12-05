/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Pull-down terminal adapter: the C interface between main.c (Bluetooth
 * setup and the console GATT service) and pull_down.cpp (the multiplexed
 * terminal: one connection, two per-corner shell sessions, Iono GPIO,
 * motor safety sequencing, motion leases).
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

/* Two motor corners on one board: corner 0 is RF, corner 1 is LF.
 * The index is also the corner's settings index (pulldown/<corner>/...)
 * and its channel index in the GPIO map. */
#define PULL_DOWN_CORNER_COUNT 2

/* Advertised name of the board's single identity ("CRP_P_0001"). */
const char *pull_down_board_name(void);

/* Configure the relay outputs (idle off) and the limit inputs, and
 * take the initial input readings. Call before bt_enable() so the
 * relays are in a known off state before Bluetooth starts. */
void pull_down_gpio_init(void);

/* Bind the console service TX characteristic attribute, used for all
 * terminal notifications. Call once at startup. */
void pull_down_bind_tx(const struct bt_gatt_attr *tx_attr);

/* Load the per-corner run timeouts and access codes from settings
 * and wire up the per-corner shell instances. Call after
 * settings_load(). */
void pull_down_settings_init(void);

/* Connection lifecycle for the single connection.
 * pull_down_on_connect starts both corner sessions fresh (stopped,
 * locked); pull_down_on_disconnect stops BOTH corner channels
 * immediately and invalidates both sessions (Spec 002 R5). */
void pull_down_on_connect(struct bt_conn *conn);
void pull_down_on_disconnect(void);

/* A CCC changed somewhere on the console service: greet the
 * connection if its notifications are now enabled. */
void pull_down_on_ccc_changed(void);

/* Feed received RX bytes to the multiplexed terminal. Returns len,
 * like a GATT write callback. */
ssize_t pull_down_on_write(struct bt_conn *conn,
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
