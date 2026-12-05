// SPDX-License-Identifier: Apache-2.0
/*
 * Pull-down terminal adapter for the Route B dual-peripheral app.
 *
 * This is the Zephyr equivalent of the Arduino adapter in the Pull-Down
 * Controller firmware (BLEControl.h + MotorControl.h + Settings.h +
 * the sketch's ShellOps wiring). The terminal core is Shell.h, carried
 * over from that firmware; this file supplies its platform ops for two
 * channels, one per BLE identity:
 *
 *   identity 0 = RF channel: relays DO1 (power), DO2 (forward),
 *                DO3 (reverse); limits DI1 (forward), DI2 (reverse)
 *   identity 1 = LF channel: relays DO4 (power), DO5 (forward),
 *                DO6 (reverse); limits DI4 (forward), DI5 (reverse)
 *   DI3 is the shared limits-enable jumper for both channels.
 *
 * The behaviour mirrors the Arduino implementation point for point:
 * relay sequencing (direction relay, 50 ms settle, power relay),
 * 500 ms dead time on a direction change, run timeout armed at each
 * start, limit stops only for the running direction and only when the
 * DI3 jumper is fitted, stop on disconnect, and the auth gate in
 * Shell.h. Where the Arduino code blocks (the dead time and settle
 * delays), this adapter schedules the same steps on delayed work;
 * the relay timing on the wire is the same.
 *
 * GPIO levels follow the Iono library exactly: a relay is on when
 * its pin is HIGH, a limit input reads HIGH when its contact is
 * closed (not at the limit) and LOW when the contact opens (at the
 * limit), and limits are enforced while DI3 reads HIGH. Input
 * debounce follows the library's subscribe model (a new level must
 * be stable for the subscribe time before it is acted on): 50 ms
 * for the forward limits and DI3, 70 ms for the reverse limits,
 * the values the Arduino build subscribes with.
 */

#include <string.h>
#include <stdio.h>

#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/settings/settings.h>
#include <zephyr/sys/printk.h>
#include <zephyr/task_wdt/task_wdt.h>
#include <zephyr/logging/log.h>

#include "pull_down.h"

/* Shell.h uses strncasecmp (the RUNOUT=<ms> legacy form); under
 * Zephyr's libc it is declared in <strings.h>, not <string.h>. */
#include <strings.h>

#include "Shell.h"

LOG_MODULE_REGISTER(pull_down_terminal, LOG_LEVEL_INF);

#define PULL_DOWN_FW_VERSION "0.1.0"
#define PULL_DOWN_TARGET_NAME "uno-r4-wifi"

#define RUNOUT_DEFAULT_MS 60000
#define RUNOUT_MIN_MS 1000
#define RUNOUT_MAX_MS 3600000

#define DEAD_TIME_MS 500
#define RELAY_SETTLE_MS 50
#define INPUT_POLL_MS 5

/* Factory access code for both identities: the 4 digit system id
 * from the device names (CRP_P_0001_RF / CRP_P_0001_LF). Changeable
 * per identity with the passwd command; stored in settings. */
#define FACTORY_CODE "0001"

static const char *const identity_names[PULL_DOWN_IDENTITY_COUNT] = {
	"CRP_P_0001_RF",
	"CRP_P_0001_LF",
};

const char *pull_down_identity_name(uint8_t id)
{
	return id < PULL_DOWN_IDENTITY_COUNT ? identity_names[id] : "";
}

/* ------------------------------------------------------------------ */
/* GPIO (devicetree specs are in the board overlay, on zephyr,user)    */
/* ------------------------------------------------------------------ */

static const struct gpio_dt_spec rf_pwr =
	GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), rf_pwr_gpios);
static const struct gpio_dt_spec rf_fwd =
	GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), rf_fwd_gpios);
static const struct gpio_dt_spec rf_bck =
	GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), rf_bck_gpios);
static const struct gpio_dt_spec lf_pwr =
	GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), lf_pwr_gpios);
static const struct gpio_dt_spec lf_fwd =
	GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), lf_fwd_gpios);
static const struct gpio_dt_spec lf_bck =
	GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), lf_bck_gpios);

static const struct gpio_dt_spec di1 =
	GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), rf_fwd_lim_gpios);
static const struct gpio_dt_spec di2 =
	GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), rf_bck_lim_gpios);
static const struct gpio_dt_spec di3 =
	GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), lim_enable_gpios);
static const struct gpio_dt_spec di4 =
	GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), lf_fwd_lim_gpios);
static const struct gpio_dt_spec di5 =
	GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), lf_bck_lim_gpios);

/* ------------------------------------------------------------------ */
/* Channels                                                           */
/* ------------------------------------------------------------------ */

struct Channel {
	uint8_t id;
	const struct gpio_dt_spec *rly_pwr;
	const struct gpio_dt_spec *rly_fwd;
	const struct gpio_dt_spec *rly_bck;

	Shell shell;
	struct bt_conn *conn;
	bool greeted;
	uint8_t greet_attempts;
	char rx[96];
	uint8_t rx_len;

	uint8_t state;       /* 0 idle, 1 forward, 2 reverse */
	uint8_t pending_dir; /* direction waiting on dead time / settle */
	uint8_t start_phase; /* 0 none, 1 dead time, 2 settle */
	bool fwd_limit_open;
	bool bck_limit_open;

	uint32_t runout_ms;
	char code[17];

	struct k_mutex lock;
	struct k_work_delayable start_work;
	struct k_work_delayable runout_work;
	struct k_work_delayable greet_work;
};

static Channel channels[PULL_DOWN_IDENTITY_COUNT];
static bool limits_enabled; /* DI3 jumper fitted (shared) */
static char device_serial[24] = "CRPL-000000000000";

static const struct bt_gatt_attr *tx_attr;

static void start_work_handler(struct k_work *work);
static void runout_work_handler(struct k_work *work);
static void greet_work_handler(struct k_work *work);

/* ------------------------------------------------------------------ */
/* Terminal output: one payload per line, LF terminated, sent as      */
/* notifications to the channel's own connection only.                */
/* ------------------------------------------------------------------ */

static void tx_payload(Channel *ch, const char *text)
{
	struct bt_conn *conn = ch->conn;

	if (conn == NULL || tx_attr == NULL) {
		return;
	}
	if (!bt_gatt_is_subscribed(conn, tx_attr, BT_GATT_CCC_NOTIFY)) {
		return;
	}

	/* The Arduino adapter sends each payload as text + "\n" in one
	 * characteristic value. Keep the same byte stream; split into
	 * MTU sized notifications where a long line needs it. */
	char payload[160];
	size_t n = strlen(text);

	if (n > sizeof(payload) - 2) {
		n = sizeof(payload) - 2;
	}
	memcpy(payload, text, n);
	payload[n++] = '\n';

	uint16_t mtu = bt_gatt_get_mtu(conn);
	uint16_t chunk = mtu > 3 ? (uint16_t)(mtu - 3) : 20;

	for (size_t off = 0; off < n; off += chunk) {
		uint16_t len = (uint16_t)((n - off) > chunk ? chunk : (n - off));

		(void)bt_gatt_notify(conn, tx_attr, payload + off, len);
	}
}

static void send_notice(Channel *ch, const char *notice)
{
	tx_payload(ch, notice);
}

static void greet_if_ready(Channel *ch)
{
	if (ch->conn == NULL || ch->greeted) {
		return;
	}
	if (!bt_gatt_is_subscribed(ch->conn, tx_attr, BT_GATT_CCC_NOTIFY)) {
		return;
	}
	ch->greeted = true;
	tx_payload(ch, "CONNECTED");
	tx_payload(ch, "crp> ");
}

static void greet_work_handler(struct k_work *work)
{
	Channel *ch = CONTAINER_OF(work, Channel, greet_work);

	greet_if_ready(ch);
	if (!ch->greeted && ch->conn != NULL && ++ch->greet_attempts < 6) {
		k_work_reschedule(&ch->greet_work, K_MSEC(500));
	}
}

/* ------------------------------------------------------------------ */
/* Motor sequencing (MotorControl.h, with its blocking delays turned  */
/* into scheduled steps at the same timings)                          */
/* ------------------------------------------------------------------ */

static void relays_off(Channel *ch)
{
	gpio_pin_set_dt(ch->rly_pwr, 0);
	gpio_pin_set_dt(ch->rly_fwd, 0);
	gpio_pin_set_dt(ch->rly_bck, 0);
}

/* Caller holds ch->lock. Sets the direction relays for pending_dir
 * and schedules the power relay 50 ms later (relay settle). */
static void begin_settle(Channel *ch)
{
	gpio_pin_set_dt(ch->pending_dir == 1 ? ch->rly_bck : ch->rly_fwd, 0);
	gpio_pin_set_dt(ch->pending_dir == 1 ? ch->rly_fwd : ch->rly_bck, 1);
	ch->start_phase = 2;
	k_work_schedule(&ch->start_work, K_MSEC(RELAY_SETTLE_MS));
}

/* Caller holds ch->lock, or the channel is idle in start_work. */
static void stop_channel_locked(Channel *ch)
{
	k_work_cancel_delayable(&ch->runout_work);
	k_work_cancel_delayable(&ch->start_work);
	ch->pending_dir = 0;
	ch->start_phase = 0;
	relays_off(ch);
	ch->state = 0;
}

static void stop_channel(Channel *ch)
{
	k_mutex_lock(&ch->lock, K_FOREVER);
	stop_channel_locked(ch);
	k_mutex_unlock(&ch->lock);
}

static void start_channel(Channel *ch, uint8_t dir)
{
	k_mutex_lock(&ch->lock, K_FOREVER);
	if (ch->state == dir && ch->pending_dir == 0) {
		/* Already running that way: forward()/backward() return. */
		k_mutex_unlock(&ch->lock);
		return;
	}
	if (ch->pending_dir == dir) {
		/* A start for this direction is already in flight. */
		k_mutex_unlock(&ch->lock);
		return;
	}
	if (ch->state != 0 || ch->pending_dir != 0) {
		/* Direction change: stop, 500 ms dead time, then start. */
		stop_channel_locked(ch);
		ch->pending_dir = dir;
		ch->start_phase = 1;
		k_work_schedule(&ch->start_work, K_MSEC(DEAD_TIME_MS));
	} else {
		ch->pending_dir = dir;
		begin_settle(ch);
	}
	k_mutex_unlock(&ch->lock);
}

static void start_work_handler(struct k_work *work)
{
	Channel *ch = CONTAINER_OF(work, Channel, start_work);

	k_mutex_lock(&ch->lock, K_FOREVER);
	if (ch->start_phase == 1 && ch->pending_dir != 0) {
		begin_settle(ch);
	} else if (ch->start_phase == 2 && ch->pending_dir != 0) {
		/* Settle elapsed: power on and arm the run timeout,
		 * the order StartTimer() runs in forward()/backward(). */
		gpio_pin_set_dt(ch->rly_pwr, 1);
		ch->state = ch->pending_dir;
		ch->pending_dir = 0;
		ch->start_phase = 0;
		k_work_schedule(&ch->runout_work, K_MSEC(ch->runout_ms));
	}
	k_mutex_unlock(&ch->lock);
}

static void runout_work_handler(struct k_work *work)
{
	Channel *ch = CONTAINER_OF(work, Channel, runout_work);

	k_mutex_lock(&ch->lock, K_FOREVER);
	if (ch->state != 0) {
		stop_channel_locked(ch);
		k_mutex_unlock(&ch->lock);
		send_notice(ch, "STOPPED:TIMEOUT");
		return;
	}
	k_mutex_unlock(&ch->lock);
}

/* ------------------------------------------------------------------ */
/* Task watchdog: main() owns the channels; the pull-down channel is fed   */
/* from the limit poll below. The trip action is deliberately not     */
/* relays_off() on a channel: that path is for orderly stops. The     */
/* trip runs in the task watchdog's timer (ISR) context, after the    */
/* code it guards has already hung, so it writes the six relay pins   */
/* directly and touches no locks, no work items and no channel        */
/* state.                                                             */
/* ------------------------------------------------------------------ */

static int wdt_channel = -1;

void pull_down_watchdog_arm(int channel_id)
{
	wdt_channel = channel_id;
}

void pull_down_watchdog_trip(void)
{
	gpio_pin_set_dt(&rf_pwr, 0);
	gpio_pin_set_dt(&rf_fwd, 0);
	gpio_pin_set_dt(&rf_bck, 0);
	gpio_pin_set_dt(&lf_pwr, 0);
	gpio_pin_set_dt(&lf_fwd, 0);
	gpio_pin_set_dt(&lf_bck, 0);
}

/* ------------------------------------------------------------------ */
/* Limit inputs: polled with the Iono library's subscribe debounce.   */
/* A new level is acted on only after it has been stable for the      */
/* input's subscribe time (DI1/DI4 and DI3: 50 ms, DI2/DI5: 70 ms).   */
/* ------------------------------------------------------------------ */

enum InputKind { IN_FWD_LIM, IN_BCK_LIM, IN_LIM_EN };

struct Input {
	const struct gpio_dt_spec *spec;
	uint16_t stable_ms;
	InputKind kind;
	Channel *ch; /* NULL for the shared enable input */
	int reported;
	int candidate;
	int64_t candidate_since;
};

static Input inputs[] = {
	{ &di1, 50, IN_FWD_LIM, &channels[0], -1, -1, 0 },
	{ &di2, 70, IN_BCK_LIM, &channels[0], -1, -1, 0 },
	{ &di3, 50, IN_LIM_EN, NULL, -1, -1, 0 },
	{ &di4, 50, IN_FWD_LIM, &channels[1], -1, -1, 0 },
	{ &di5, 70, IN_BCK_LIM, &channels[1], -1, -1, 0 },
};

static void input_committed(Input *in, int level)
{
	switch (in->kind) {
	case IN_LIM_EN:
		limits_enabled = (level == 1);
		break;
	case IN_FWD_LIM:
		in->ch->fwd_limit_open = (level == 0);
		if (level == 0 && in->ch->state == 1 && limits_enabled) {
			stop_channel(in->ch);
			send_notice(in->ch, "STOPPED:LIMIT_FWD");
		}
		break;
	case IN_BCK_LIM:
		in->ch->bck_limit_open = (level == 0);
		if (level == 0 && in->ch->state == 2 && limits_enabled) {
			stop_channel(in->ch);
			send_notice(in->ch, "STOPPED:LIMIT_BCK");
		}
		break;
	}
}

static struct k_work_delayable poll_work;

static void poll_work_handler(struct k_work *work)
{
	/* The poll is the pull-down channel's watchdog feed point: it runs
	 * on the same system workqueue as the motor sequencing and
	 * run timeout work, so if that queue wedges, the feeds stop
	 * and the channel expires. */
	if (wdt_channel >= 0) {
		(void)task_wdt_feed(wdt_channel);
	}

	int64_t now = k_uptime_get();

	for (size_t i = 0; i < ARRAY_SIZE(inputs); i++) {
		Input *in = &inputs[i];
		int v = gpio_pin_get_dt(in->spec);

		if (v < 0) {
			continue;
		}
		if (v == in->reported) {
			in->candidate = v;
			continue;
		}
		if (in->candidate != v) {
			in->candidate = v;
			in->candidate_since = now;
		}
		if (now - in->candidate_since >= in->stable_ms) {
			in->reported = v;
			input_committed(in, v);
		}
	}
	k_work_reschedule(&poll_work, K_MSEC(INPUT_POLL_MS));
}

/* ------------------------------------------------------------------ */
/* Settings: per-identity run timeout and access code.                */
/* Keys: pulldown/<id>/runout (uint32 ms), pulldown/<id>/code (17 bytes). */
/* ------------------------------------------------------------------ */

static void settings_key(char *buf, size_t size, uint8_t id, const char *leaf)
{
	snprintk(buf, size, "pulldown/%u/%s", id, leaf);
}

static int settings_load_cb(const char *key, size_t len,
			    settings_read_cb read_cb, void *cb_arg, void *param)
{
	/* key is relative to "pulldown/": "<id>/runout" or "<id>/code". */
	if ((key[0] != '0' && key[0] != '1') || key[1] != '/' || key[2] == 0) {
		return 0;
	}
	Channel *ch = &channels[key[0] - '0'];
	const char *leaf = key + 2;

	if (strcmp(leaf, "runout") == 0 && len == sizeof(uint32_t)) {
		uint32_t v = 0;

		if (read_cb(cb_arg, &v, sizeof(v)) == (ssize_t)sizeof(v) &&
		    v >= RUNOUT_MIN_MS && v <= RUNOUT_MAX_MS) {
			ch->runout_ms = v;
		}
	} else if (strcmp(leaf, "code") == 0 && len >= 4 && len <= 17) {
		char buf[17] = { 0 };

		if (read_cb(cb_arg, buf, len) == (ssize_t)len) {
			memcpy(ch->code, buf, sizeof(ch->code));
			ch->code[16] = 0;
		}
	}
	return 0;
}

static bool store_runout(Channel *ch)
{
	char key[20];
	uint32_t v = ch->runout_ms;

	settings_key(key, sizeof(key), ch->id, "runout");
	return settings_save_one(key, &v, sizeof(v)) == 0;
}

static bool store_code(Channel *ch)
{
	char key[20];

	settings_key(key, sizeof(key), ch->id, "code");
	return settings_save_one(key, ch->code, sizeof(ch->code)) == 0;
}

/* ------------------------------------------------------------------ */
/* ShellOps: the sketch's adapter wiring, one instance per channel.   */
/* ------------------------------------------------------------------ */

static int op_try_forward(void *ctx)
{
	Channel *ch = (Channel *)ctx;

	if (ch->fwd_limit_open && limits_enabled) {
		return 1;
	}
	start_channel(ch, 1);
	return 0;
}

static int op_try_backward(void *ctx)
{
	Channel *ch = (Channel *)ctx;

	if (ch->bck_limit_open && limits_enabled) {
		return 1;
	}
	start_channel(ch, 2);
	return 0;
}

static void op_stop(void *ctx)
{
	stop_channel((Channel *)ctx);
}

static int op_state(void *ctx)
{
	return ((Channel *)ctx)->state;
}

static bool op_fwd_limit_open(void *ctx)
{
	return ((Channel *)ctx)->fwd_limit_open;
}

static bool op_bck_limit_open(void *ctx)
{
	return ((Channel *)ctx)->bck_limit_open;
}

static bool op_limits_enabled(void *ctx)
{
	(void)ctx;
	return limits_enabled;
}

static long op_get_runout(void *ctx)
{
	return (long)((Channel *)ctx)->runout_ms;
}

static bool op_set_runout(void *ctx, long ms)
{
	Channel *ch = (Channel *)ctx;

	if (ms < RUNOUT_MIN_MS || ms > RUNOUT_MAX_MS) {
		return false;
	}
	ch->runout_ms = (uint32_t)ms;
	/* No re-arm: the Arduino build reads the stored value when
	 * the next run starts, and so does this one. */
	return store_runout(ch);
}

static unsigned long op_uptime(void *ctx)
{
	(void)ctx;
	return (unsigned long)k_uptime_get();
}

static const char *op_name(void *ctx)
{
	return identity_names[((Channel *)ctx)->id];
}

static const char *op_version(void *ctx)
{
	(void)ctx;
	return PULL_DOWN_FW_VERSION;
}

static const char *op_target(void *ctx)
{
	(void)ctx;
	return PULL_DOWN_TARGET_NAME;
}

static const char *op_serial(void *ctx)
{
	(void)ctx;
	return device_serial;
}

static bool op_code_is(void *ctx, const char *code)
{
	Channel *ch = (Channel *)ctx;

	if (!code) {
		return false;
	}
	/* Constant-work comparison over the full field, as in the
	 * Arduino Settings.h. */
	unsigned char diff = 0;

	for (int i = 0; i < 16; i++) {
		char a = code[i];
		char b = ch->code[i];

		diff |= (unsigned char)(a ^ b);
		if (!a && !b) {
			break;
		}
	}
	return diff == 0 && code[0] != 0;
}

static bool op_code_set(void *ctx, const char *code)
{
	Channel *ch = (Channel *)ctx;

	if (!code) {
		return false;
	}
	size_t len = strlen(code);

	if (len < 4 || len > 16) {
		return false;
	}
	memset(ch->code, 0, sizeof(ch->code));
	memcpy(ch->code, code, len);
	return store_code(ch);
}

static void shell_emit(void *ctx, const char *line)
{
	tx_payload((Channel *)ctx, line);
}

/* ------------------------------------------------------------------ */
/* Adapter entry points (pull_down.h)                                      */
/* ------------------------------------------------------------------ */

void pull_down_gpio_init(void)
{
	static const struct gpio_dt_spec *const relays[] = {
		&rf_pwr, &rf_fwd, &rf_bck, &lf_pwr, &lf_fwd, &lf_bck,
	};

	channels[0].id = 0;
	channels[0].rly_pwr = &rf_pwr;
	channels[0].rly_fwd = &rf_fwd;
	channels[0].rly_bck = &rf_bck;
	channels[1].id = 1;
	channels[1].rly_pwr = &lf_pwr;
	channels[1].rly_fwd = &lf_fwd;
	channels[1].rly_bck = &lf_bck;

	for (size_t i = 0; i < PULL_DOWN_IDENTITY_COUNT; i++) {
		Channel *ch = &channels[i];

		ch->runout_ms = RUNOUT_DEFAULT_MS;
		memset(ch->code, 0, sizeof(ch->code));
		memcpy(ch->code, FACTORY_CODE, sizeof(FACTORY_CODE));
		k_mutex_init(&ch->lock);
		k_work_init_delayable(&ch->start_work, start_work_handler);
		k_work_init_delayable(&ch->runout_work, runout_work_handler);
		k_work_init_delayable(&ch->greet_work, greet_work_handler);
	}

	for (size_t i = 0; i < ARRAY_SIZE(relays); i++) {
		if (!gpio_is_ready_dt(relays[i])) {
			LOG_ERR("relay GPIO not ready");
			continue;
		}
		/* Idle off at boot, before Bluetooth starts. */
		gpio_pin_configure_dt(relays[i], GPIO_OUTPUT_INACTIVE);
	}

	for (size_t i = 0; i < ARRAY_SIZE(inputs); i++) {
		Input *in = &inputs[i];

		if (!gpio_is_ready_dt(in->spec)) {
			LOG_ERR("input GPIO not ready");
			continue;
		}
		gpio_pin_configure_dt(in->spec, GPIO_INPUT);
		int v = gpio_pin_get_dt(in->spec);

		if (v >= 0) {
			in->reported = v;
			in->candidate = v;
			input_committed(in, v);
		}
	}

	k_work_init_delayable(&poll_work, poll_work_handler);
	k_work_schedule(&poll_work, K_MSEC(INPUT_POLL_MS));
}

void pull_down_bind_tx(const struct bt_gatt_attr *attr)
{
	tx_attr = attr;
}

void pull_down_settings_init(void)
{
	/* Serial from identity 0's address, the board identity, in the
	 * CRPL-<12 hex> form the Arduino build derives from its MAC. */
	bt_addr_le_t addrs[PULL_DOWN_IDENTITY_COUNT];
	size_t count = PULL_DOWN_IDENTITY_COUNT;

	bt_id_get(addrs, &count);
	if (count > 0) {
		const bt_addr_t *a = &addrs[0].a;

		snprintk(device_serial, sizeof(device_serial),
			 "CRPL-%02X%02X%02X%02X%02X%02X",
			 a->val[5], a->val[4], a->val[3],
			 a->val[2], a->val[1], a->val[0]);
	}

	settings_load_subtree_direct("pulldown", settings_load_cb, NULL);

	for (size_t i = 0; i < PULL_DOWN_IDENTITY_COUNT; i++) {
		Channel *ch = &channels[i];
		ShellOps ops = {};

		ops.tryForward = op_try_forward;
		ops.tryBackward = op_try_backward;
		ops.stop = op_stop;
		ops.state = op_state;
		ops.fwdLimitOpen = op_fwd_limit_open;
		ops.limitsEnabled = op_limits_enabled;
		ops.bckLimitOpen = op_bck_limit_open;
		ops.getRunoutMs = op_get_runout;
		ops.setRunoutMs = op_set_runout;
		ops.uptimeMs = op_uptime;
		ops.deviceName = op_name;
		ops.fwVersion = op_version;
		ops.targetName = op_target;
		ops.deviceSerial = op_serial;
		ops.accessCodeIs = op_code_is;
		ops.accessCodeSet = op_code_set;
		ops.simLimit = nullptr;
		ops.ctx = ch;
		ch->shell.init(ops, shell_emit, ch);
	}
}

void pull_down_on_connect(uint8_t id, struct bt_conn *conn)
{
	if (id >= PULL_DOWN_IDENTITY_COUNT) {
		return;
	}
	Channel *ch = &channels[id];

	ch->conn = bt_conn_ref(conn);
	ch->greeted = false;
	ch->greet_attempts = 0;
	ch->rx_len = 0;
	/* Every connection starts locked (shellResetSession in the
	 * Arduino build's connect callback). */
	ch->shell.resetSession();
	k_work_schedule(&ch->greet_work, K_MSEC(300));
	greet_if_ready(ch);
}

void pull_down_on_disconnect(uint8_t id)
{
	if (id >= PULL_DOWN_IDENTITY_COUNT) {
		return;
	}
	Channel *ch = &channels[id];

	/* Stop this identity's motor immediately and re-lock its
	 * session; the other channel is untouched. */
	stop_channel(ch);
	ch->shell.resetSession();
	k_work_cancel_delayable(&ch->greet_work);
	ch->greeted = false;
	ch->rx_len = 0;
	if (ch->conn != NULL) {
		bt_conn_unref(ch->conn);
		ch->conn = NULL;
	}
}

void pull_down_on_ccc_changed(void)
{
	for (size_t i = 0; i < PULL_DOWN_IDENTITY_COUNT; i++) {
		greet_if_ready(&channels[i]);
	}
}

ssize_t pull_down_on_write(uint8_t id, struct bt_conn *conn,
		      const uint8_t *data, uint16_t len)
{
	if (id >= PULL_DOWN_IDENTITY_COUNT) {
		return len;
	}
	Channel *ch = &channels[id];

	(void)conn;
	for (uint16_t i = 0; i < len; i++) {
		uint8_t b = data[i];

		if (b == '\n') {
			if (ch->rx_len > 0) {
				ch->rx[ch->rx_len] = 0;
				ch->rx_len = 0;
				/* Fallback greeting: a central that
				 * subscribed before the greet work
				 * ran still sees CONNECTED first. */
				greet_if_ready(ch);
				ch->shell.execute(ch->rx);
				tx_payload(ch, "crp> ");
			}
			continue;
		}
		if (b == '\r') {
			continue;
		}
		if (ch->rx_len < sizeof(ch->rx) - 1) {
			ch->rx[ch->rx_len++] = (char)b;
		}
	}
	return len;
}
