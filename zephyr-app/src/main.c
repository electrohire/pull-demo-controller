// SPDX-License-Identifier: Apache-2.0
/*
 * Two BLE peripheral identities on one Arduino UNO R4 WiFi.
 *
 * The RA4M1 runs this Zephyr application and Zephyr's Bluetooth host.
 * The ESP32-S3 runs controller-only HCI firmware (see ../esp32-controller)
 * and is reached over the board's SCI1 UART link.
 *
 * Identity 0 advertises as the RF corner, identity 1 as the LF corner.
 * Each identity has its own advertiser, its own bonding, and its own
 * connection. A write to the console characteristic is routed by the
 * connection's identity to that identity's pull-down channel (pull_down.cpp):
 * identity 0 drives the RF motor channel, identity 1 the LF channel.
 * The GATT database itself is shared (that is how Zephyr works);
 * session independence comes from the separate connections.
 *
 * Written from scratch against the Zephyr Bluetooth APIs. The config
 * pattern (BT_ID_MAX == BT_EXT_ADV_MAX_ADV_SET == BT_MAX_CONN) follows
 * the multi-identity design documented by Nordic's sdk-nrf sample of
 * the same name; no Nordic source code is used in this file.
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

LOG_MODULE_REGISTER(dual_peripheral, LOG_LEVEL_INF);

#define IDENTITY_COUNT PULL_DOWN_IDENTITY_COUNT

/* The shipping Arduino build's watchdog timeout (WATCHDOG_TIMEOUT
 * in its boardConf.h). Both task watchdog channels use it. */
#define WATCHDOG_TIMEOUT_MS 5000

static struct bt_le_ext_adv *advertisers[IDENTITY_COUNT];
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
/* Console service: the pull-down terminal. RX carries command lines from  */
/* the central, TX notifies reply lines back, and both are routed by  */
/* the connection's identity to that identity's pull-down channel. The     */
/* characteristics require an encrypted link, as in the shipping      */
/* firmware.                                                          */
/* ------------------------------------------------------------------ */

static ssize_t console_write(struct bt_conn *conn,
			     const struct bt_gatt_attr *attr,
			     const void *buf, uint16_t len,
			     uint16_t offset, uint8_t flags)
{
	struct bt_conn_info info;
	int err = bt_conn_get_info(conn, &info);

	(void)attr;
	(void)offset;
	(void)flags;
	if (err || info.id >= IDENTITY_COUNT) {
		return len;
	}
	return pull_down_on_write(info.id, conn, (const uint8_t *)buf, len);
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

static int start_advertising(uint8_t id)
{
	struct bt_le_ext_adv *adv = advertisers[id];
	const char *name = pull_down_identity_name(id);

	struct bt_data ad[] = {
		BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
		BT_DATA(BT_DATA_NAME_COMPLETE, name, strlen(name)),
	};

	int err = bt_le_ext_adv_set_data(adv, ad, ARRAY_SIZE(ad), NULL, 0);
	if (err) {
		LOG_ERR("identity %u: set adv data failed (%d)", id, err);
		return err;
	}

	err = bt_le_ext_adv_start(adv, NULL);
	if (err) {
		LOG_ERR("identity %u: adv start failed (%d)", id, err);
		return err;
	}

	LOG_INF("identity %u advertising as %s", id, name);
	return 0;
}

static int create_advertiser(uint8_t id)
{
	struct bt_le_adv_param param =
		BT_LE_ADV_PARAM_INIT(BT_LE_ADV_OPT_CONN,
				     BT_GAP_ADV_FAST_INT_MIN_2,
				     BT_GAP_ADV_FAST_INT_MAX_2, NULL);
	param.id = id;
	param.sid = id;

	int err = bt_le_ext_adv_create(&param, NULL, &advertisers[id]);
	if (err) {
		LOG_ERR("identity %u: adv create failed (%d)", id, err);
		return err;
	}
	return start_advertising(id);
}

/* ------------------------------------------------------------------ */
/* Advertising restart after a disconnect                              */
/* ------------------------------------------------------------------ */

/* The restart cannot run inside the disconnected() callback.
 * Zephyr notifies the application from the connection's deferred
 * work, before the final unref that returns the connection object
 * to the pool; and every running connectable advertiser holds a
 * pre-allocated connection object of its own (le_adv_start_add_conn
 * in the host). With BT_MAX_CONN == IDENTITY_COUNT the pool is
 * therefore exhausted at callback time, an immediate
 * bt_le_ext_adv_start() fails with -ENOMEM, and the identity stays
 * dark until reboot (bench log section 10). Defer the restart to
 * the system workqueue: by the first attempt the disconnecting
 * connection has been released. A failed attempt is retried a
 * bounded number of times and the outcome is logged either way. */
#define ADV_RESTART_DELAY_MS 100
#define ADV_RESTART_MAX_TRIES 10

static struct k_work_delayable adv_restart_work[IDENTITY_COUNT];
static uint8_t adv_restart_tries[IDENTITY_COUNT];

static void adv_restart_handler(struct k_work *work)
{
	struct k_work_delayable *dwork = k_work_delayable_from_work(work);
	uint8_t id = (uint8_t)(dwork - adv_restart_work);
	int err = start_advertising(id);

	if (!err) {
		adv_restart_tries[id] = 0;
		return;
	}
	if (++adv_restart_tries[id] < ADV_RESTART_MAX_TRIES) {
		LOG_WRN("identity %u: adv restart try %u failed (%d), retrying",
			id, adv_restart_tries[id], err);
		(void)k_work_reschedule(&adv_restart_work[id],
					K_MSEC(ADV_RESTART_DELAY_MS));
	} else {
		LOG_ERR("identity %u: adv restart gave up after %u tries (%d)",
			id, ADV_RESTART_MAX_TRIES, err);
		adv_restart_tries[id] = 0;
	}
}

/* ------------------------------------------------------------------ */
/* Connection callbacks                                                */
/* ------------------------------------------------------------------ */

static void connected(struct bt_conn *conn, uint8_t err)
{
	struct bt_conn_info info;

	if (err) {
		LOG_ERR("connection failed (%u)", err);
		return;
	}
	if (bt_conn_get_info(conn, &info) == 0) {
		LOG_INF("connected: identity %u", info.id);
		pull_down_on_connect(info.id, conn);
	}
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	struct bt_conn_info info;

	if (bt_conn_get_info(conn, &info) == 0 && info.id < IDENTITY_COUNT) {
		LOG_INF("disconnected: identity %u (reason %u)", info.id, reason);
		/* Stop this identity's motor before anything else. */
		pull_down_on_disconnect(info.id);
		/* Restart this identity's advertising, deferred off
		 * the callback (see the restart block above). */
		adv_restart_tries[info.id] = 0;
		(void)k_work_reschedule(&adv_restart_work[info.id],
					K_MSEC(ADV_RESTART_DELAY_MS));
	}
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
	 * (which also carries the motor sequencing and run timeout),
	 * and the main channel, fed by the supervision loop at the
	 * bottom of main. The RA hardware watchdog is the fallback
	 * layer; if it is not usable, the task watchdog still runs
	 * on its own timer. */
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

	/* Advertising restart work items, submitted from the
	 * disconnected() callback. */
	for (uint8_t i = 0; i < IDENTITY_COUNT; i++) {
		k_work_init_delayable(&adv_restart_work[i], adv_restart_handler);
	}

	err = bt_enable(NULL);
	if (err) {
		LOG_ERR("bt_enable failed (%d)", err);
		return err;
	}
	if (IS_ENABLED(CONFIG_SETTINGS)) {
		settings_load();
	}

	/* Identity 0 exists by default. Create identity 1, unless a
	 * previous boot already created it and settings restored it
	 * (creating another would break the two-identity invariant on
	 * every power cycle after the first). Each created identity
	 * gets a random static address and its own IRK. */
	bt_addr_le_t addrs[IDENTITY_COUNT];
	size_t count = IDENTITY_COUNT;

	bt_id_get(addrs, &count);
	if (count < IDENTITY_COUNT) {
		int new_id = bt_id_create(NULL, NULL);

		if (new_id != 1) {
			LOG_ERR("expected new identity 1, got %d", new_id);
			return -EIO;
		}
	}

	/* Per-identity run timeouts and access codes, now that the
	 * identities exist and settings are loaded. */
	pull_down_settings_init();

	for (uint8_t i = 0; i < IDENTITY_COUNT; i++) {
		err = create_advertiser(i);
		if (err) {
			return err;
		}
	}

	LOG_INF("two identities advertising");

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
