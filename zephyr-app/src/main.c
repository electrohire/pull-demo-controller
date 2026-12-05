// SPDX-License-Identifier: Apache-2.0
/*
 * One BLE peripheral identity on one Arduino UNO R4 WiFi, serving
 * two motor corners over a single connection (Spec 002).
 *
 * The RA4M1 runs this Zephyr application and Zephyr's Bluetooth host.
 * The ESP32-S3 runs controller-only HCI firmware (see ../esp32-controller)
 * and is reached over the board's SCI1 UART link.
 *
 * The board advertises as CRP_P_0001 on identity 0 and holds one
 * connection. The connection carries one terminal whose commands
 * name their corner (pull_down.cpp): corner RF drives relays
 * DO1-DO3, corner LF drives DO4-DO6, each with its own
 * authenticated session on the one link. Spec 001's two-identity
 * design, which needed two simultaneous connections to one central,
 * was superseded after the ESP32-S3 controller defect recorded in
 * the bench log (sections 14 and 15) falsified that path.
 *
 * Written from scratch against the Zephyr Bluetooth APIs.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/task_wdt/task_wdt.h>

#include "pull_down.h"

LOG_MODULE_REGISTER(pull_down_controller, LOG_LEVEL_INF);

/* The shipping Arduino build's watchdog timeout (WATCHDOG_TIMEOUT
 * in its boardConf.h). Both task watchdog channels use it. */
#define WATCHDOG_TIMEOUT_MS 5000

static struct bt_le_ext_adv *advertiser;
static int wdt_main_channel = -1;

/* Task watchdog expiry, called from the subsystem's timer (ISR)
 * context: drive all six relays off first (plain GPIO writes in
 * pull_down.cpp, nothing that waits on the hung code), then reset. If
 * the hang stops the timer itself, the subsystem's hardware
 * fallback (the RA watchdog) is no longer fed and resets the SoC
 * on its own, which drops the relays the same way. */
static void watchdog_expired(int channel_id, void *user_data)
{
	(void)channel_id;
	(void)user_data;
	pull_down_watchdog_trip();
	sys_reboot(SYS_REBOOT_COLD);
}

/* ------------------------------------------------------------------ */
/* Console service: the pull-down terminal. RX carries command lines */
/* from the central, TX notifies reply lines back. The characteristics */
/* require an encrypted link, as in the shipping firmware.          */
/* ------------------------------------------------------------------ */

static ssize_t console_write(struct bt_conn *conn,
			     const struct bt_gatt_attr *attr,
			     const void *buf, uint16_t len,
			     uint16_t offset, uint8_t flags)
{
	(void)attr;
	(void)offset;
	(void)flags;
	return pull_down_on_write(conn, (const uint8_t *)buf, len);
}

static void console_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	(void)attr;
	if (value == BT_GATT_CCC_NOTIFY) {
		pull_down_on_ccc_changed();
	}
}

static struct bt_uuid_128 console_svc_uuid =
	BT_UUID_INIT_128(BT_UUID_128_ENCODE(0x43525001, 0x4c49, 0x4654, 0x8000, 0x000000000001));
static struct bt_uuid_128 console_rx_uuid =
	BT_UUID_INIT_128(BT_UUID_128_ENCODE(0x43525001, 0x4c49, 0x4654, 0x8000, 0x000000000002));
static struct bt_uuid_128 console_tx_uuid =
	BT_UUID_INIT_128(BT_UUID_128_ENCODE(0x43525001, 0x4c49, 0x4654, 0x8000, 0x000000000003));

BT_GATT_SERVICE_DEFINE(console_svc,
	BT_GATT_PRIMARY_SERVICE(&console_svc_uuid),
	BT_GATT_CHARACTERISTIC(&console_rx_uuid.uuid,
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_WRITE_WITHOUT_RESP,
			       BT_GATT_PERM_WRITE_ENCRYPT,
			       NULL, console_write, NULL),
	BT_GATT_CHARACTERISTIC(&console_tx_uuid.uuid,
			       BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_READ_ENCRYPT,
			       NULL, NULL, NULL),
	BT_GATT_CCC(console_ccc_changed,
		    BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT),
);

/* ------------------------------------------------------------------ */
/* Advertising                                                         */
/* ------------------------------------------------------------------ */

static int start_advertising(void)
{
	const char *name = pull_down_board_name();

	struct bt_data ad[] = {
		BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
		BT_DATA(BT_DATA_NAME_COMPLETE, name, strlen(name)),
	};

	int err = bt_le_ext_adv_set_data(advertiser, ad, ARRAY_SIZE(ad), NULL, 0);
	if (err) {
		LOG_ERR("set adv data failed (%d)", err);
		return err;
	}

	err = bt_le_ext_adv_start(advertiser, NULL);
	if (err) {
		LOG_ERR("adv start failed (%d)", err);
		return err;
	}

	LOG_INF("advertising as %s", name);
	return 0;
}

static int create_advertiser(void)
{
	struct bt_le_adv_param param =
		BT_LE_ADV_PARAM_INIT(BT_LE_ADV_OPT_CONN,
				     BT_GAP_ADV_FAST_INT_MIN_2,
				     BT_GAP_ADV_FAST_INT_MAX_2, NULL);
	param.id = 0;
	param.sid = 0;

	int err = bt_le_ext_adv_create(&param, NULL, &advertiser);
	if (err) {
		LOG_ERR("adv create failed (%d)", err);
		return err;
	}
	return start_advertising();
}

/* ------------------------------------------------------------------ */
/* Advertising restart after a disconnect                              */
/* ------------------------------------------------------------------ */

/* The restart cannot run inside the disconnected() callback.
 * Zephyr notifies the application from the connection's deferred
 * work, before the final unref that returns the connection object
 * to the pool; and a running connectable advertiser holds a
 * pre-allocated connection object of its own (le_adv_start_add_conn
 * in the host). With BT_MAX_CONN == 1 the pool is therefore
 * exhausted at callback time, an immediate bt_le_ext_adv_start()
 * fails with -ENOMEM, and the board stays dark until reboot (the
 * two-identity form of this defect is bench log section 10).
 * Defer the restart to the system workqueue: by the first attempt
 * the disconnecting connection has been released. A failed attempt
 * is retried a bounded number of times and the outcome is logged
 * either way. */
#define ADV_RESTART_DELAY_MS 100
#define ADV_RESTART_MAX_TRIES 10

static struct k_work_delayable adv_restart_work;
static uint8_t adv_restart_tries;

static void adv_restart_handler(struct k_work *work)
{
	(void)work;
	int err = start_advertising();

	if (!err) {
		adv_restart_tries = 0;
		return;
	}
	if (++adv_restart_tries < ADV_RESTART_MAX_TRIES) {
		LOG_WRN("adv restart try %u failed (%d), retrying",
			adv_restart_tries, err);
		(void)k_work_reschedule(&adv_restart_work,
					K_MSEC(ADV_RESTART_DELAY_MS));
	} else {
		LOG_ERR("adv restart gave up after %u tries (%d)",
			ADV_RESTART_MAX_TRIES, err);
		adv_restart_tries = 0;
	}
}

/* ------------------------------------------------------------------ */
/* Connection callbacks                                                */
/* ------------------------------------------------------------------ */

static void connected(struct bt_conn *conn, uint8_t err)
{
	if (err) {
		LOG_ERR("connection failed (%u)", err);
		return;
	}
	LOG_INF("connected");
	pull_down_on_connect(conn);
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	(void)conn;
	LOG_INF("disconnected (reason %u)", reason);
	/* Stop both corner motors and invalidate both sessions
	 * before anything else. */
	pull_down_on_disconnect();
	/* Restart advertising, deferred off the callback (see the
	 * restart block above). */
	adv_restart_tries = 0;
	(void)k_work_reschedule(&adv_restart_work,
				K_MSEC(ADV_RESTART_DELAY_MS));
}

BT_CONN_CB_DEFINE(conn_callbacks) = {
	.connected = connected,
	.disconnected = disconnected,
};

/* ------------------------------------------------------------------ */

int main(void)
{
	int err;

	/* Relays idle off and limit inputs live before Bluetooth. */
	pull_down_gpio_init();

	/* Arm the task watchdog before anything that can hang. Two
	 * channels at the shipping build's 5 s timeout: the pull-down
	 * channel, fed by the limit poll on the system workqueue
	 * (which also carries the motor sequencing, the run timeout
	 * and the motion leases), and the main channel, fed by the
	 * supervision loop at the bottom of main. The RA hardware
	 * watchdog is the fallback layer; if it is not usable, the
	 * task watchdog still runs on its own timer. */
	const struct device *hw_wdt = DEVICE_DT_GET(DT_NODELABEL(wdt));

	err = task_wdt_init(device_is_ready(hw_wdt) ? hw_wdt : NULL);
	if (err) {
		LOG_ERR("task watchdog init failed (%d)", err);
	}

	int pull_down_wdt_channel = task_wdt_add(WATCHDOG_TIMEOUT_MS,
					    watchdog_expired, NULL);

	if (pull_down_wdt_channel < 0) {
		LOG_ERR("pull-down watchdog channel failed (%d)", pull_down_wdt_channel);
	} else {
		pull_down_watchdog_arm(pull_down_wdt_channel);
	}

	wdt_main_channel = task_wdt_add(WATCHDOG_TIMEOUT_MS,
					watchdog_expired, NULL);
	if (wdt_main_channel < 0) {
		LOG_ERR("main watchdog channel failed (%d)", wdt_main_channel);
	}

	/* Hand the pull-down adapter the TX attribute it notifies on. */
	for (size_t i = 0; i < console_svc.attr_count; i++) {
		if (bt_uuid_cmp(console_svc.attrs[i].uuid,
				&console_tx_uuid.uuid) == 0) {
			pull_down_bind_tx(&console_svc.attrs[i]);
			break;
		}
	}

	/* Advertising restart work item, submitted from the
	 * disconnected() callback. */
	k_work_init_delayable(&adv_restart_work, adv_restart_handler);

	err = bt_enable(NULL);
	if (err) {
		LOG_ERR("bt_enable failed (%d)", err);
		return err;
	}
	if (IS_ENABLED(CONFIG_SETTINGS)) {
		settings_load();
	}

	/* Per-corner run timeouts and access codes, now that settings
	 * are loaded. Identity 0, the only identity, exists by
	 * default; no second identity is created (Spec 002 R1). */
	pull_down_settings_init();

	err = create_advertiser();
	if (err) {
		return err;
	}

	LOG_INF("one identity advertising, two corner sessions on one connection");

	/* Supervision loop: everything else in the app runs on work
	 * queues and Bluetooth threads, so the main thread's work
	 * point is feeding its own watchdog channel. If this loop is
	 * starved past the timeout, the channel expires. */
	for (;;) {
		k_sleep(K_MSEC(250));
		if (wdt_main_channel >= 0) {
			(void)task_wdt_feed(wdt_main_channel);
		}
	}
}
