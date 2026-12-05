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
 * connection's identity, which is how Phase 2 maps a session to a motor
 * channel. The GATT database itself is shared (that is how Zephyr works);
 * session independence comes from the separate connections.
 *
 * Written from scratch against the Zephyr Bluetooth APIs. The config
 * pattern (BT_ID_MAX == BT_EXT_ADV_MAX_ADV_SET == BT_MAX_CONN) follows
 * the multi-identity design documented by Nordic's sdk-nrf sample of
 * the same name; no Nordic source code is used in this file.
 */

#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

LOG_MODULE_REGISTER(dual_peripheral, LOG_LEVEL_INF);

#define IDENTITY_COUNT 2

/* Product names. For the lift controller these follow the customer's
 * CRP_P_XXXX_XX convention: system id 0001, corners RF and LF. */
static const char *const identity_names[IDENTITY_COUNT] = {
	"CRP_P_0001_RF",
	"CRP_P_0001_LF",
};

static struct bt_le_ext_adv *advertisers[IDENTITY_COUNT];

/* ------------------------------------------------------------------ */
/* Console service: one writable characteristic. The write callback    */
/* receives the connection, so the handler knows which identity (and  */
/* therefore which motor channel) the command belongs to.             */
/* ------------------------------------------------------------------ */

static ssize_t console_write(struct bt_conn *conn,
			     const struct bt_gatt_attr *attr,
			     const void *buf, uint16_t len,
			     uint16_t offset, uint8_t flags)
{
	struct bt_conn_info info;
	int err = bt_conn_get_info(conn, &info);

	LOG_INF("console write: identity %u, %u bytes: %.*s",
		err == 0 ? info.id : 0, len, len, (const char *)buf);

	/* Phase 2: hand the line to this identity's motor channel. */
	return len;
}

static struct bt_uuid_128 console_svc_uuid =
	BT_UUID_INIT_128(BT_UUID_128_ENCODE(0x43525001, 0x4c49, 0x4654, 0x8000, 0x000000000001));
static struct bt_uuid_128 console_chr_uuid =
	BT_UUID_INIT_128(BT_UUID_128_ENCODE(0x43525001, 0x4c49, 0x4654, 0x8000, 0x000000000002));

BT_GATT_SERVICE_DEFINE(console_svc,
	BT_GATT_PRIMARY_SERVICE(&console_svc_uuid),
	BT_GATT_CHARACTERISTIC(&console_chr_uuid.uuid,
			       BT_GATT_CHRC_WRITE | BT_GATT_CHRC_WRITE_WITHOUT_RESP,
			       BT_GATT_PERM_WRITE_ENCRYPT,
			       NULL, console_write, NULL),
);

/* ------------------------------------------------------------------ */
/* Advertising                                                         */
/* ------------------------------------------------------------------ */

static int start_advertising(uint8_t id)
{
	struct bt_le_ext_adv *adv = advertisers[id];
	const char *name = identity_names[id];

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
	}
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
	struct bt_conn_info info;

	if (bt_conn_get_info(conn, &info) == 0 && info.id < IDENTITY_COUNT) {
		LOG_INF("disconnected: identity %u (reason %u)", info.id, reason);
		/* Phase 2: stop this identity's motor here. */
		start_advertising(info.id);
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

	for (uint8_t i = 0; i < IDENTITY_COUNT; i++) {
		err = create_advertiser(i);
		if (err) {
			return err;
		}
	}

	LOG_INF("two identities advertising");
	return 0;
}
