// SPDX-License-Identifier: Apache-2.0
/*
 * Pull-down terminal adapter for the Spec 002 multiplexed app.
 *
 * This is the Zephyr equivalent of the Arduino adapter in the Pull-Down
 * Controller firmware (BLEControl.h + MotorControl.h + Settings.h +
 * the sketch's ShellOps wiring), restructured for one connection
 * carrying two corner sessions (Spec 002, which supersedes the
 * two-identity design of Spec 001 after the ESP32-S3 controller
 * defect recorded in the bench log, sections 14 and 15):
 *
 *   corner 0 = RF channel: relays DO1 (power), DO2 (forward),
 *              DO3 (reverse); limits DI1 (forward), DI2 (reverse)
 *   corner 1 = LF channel: relays DO4 (power), DO5 (forward),
 *              DO6 (reverse); limits DI4 (forward), DI5 (reverse)
 *   DI3 is the shared limits-enable jumper for both channels.
 *
 * The terminal core is Shell.h, carried over from that firmware,
 * and it still runs per corner: each corner has its own Shell
 * instance, hence its own auth gate state, exactly as the
 * per-identity sessions did under Spec 001. What lives here, around
 * the core, is the multiplexing: the line dispatcher parses the
 * corner field (docs/pull-down-port.md defines the grammar), strips
 * it, and executes the line on that corner's shell; replies come
 * back tagged with the corner. Board-level commands (help, version,
 * name, serial, uptime, ping, echo, clear, history) are answered by
 * the dispatcher itself, untagged.
 *
 * Per-corner session rules (Spec 002 R3 to R5), enforced here:
 * a corner's authorization is bound to the one encrypted connection
 * and to the corner's own passcode; STOP, CLOSE, lease expiry and
 * disconnect invalidate the corner's session (auth revoked, session
 * generation advanced) before any further motion command is
 * accepted; CLOSE drops only its corner; disconnect drops both.
 * While a corner is running, a board-enforced motion lease
 * (MOTION_LEASE_MS) bounds how long it may run without hearing
 * from the app: any corner-scoped command for that corner refreshes
 * it, and expiry stops the corner from the limit poll.
 *
 * The motor behaviour mirrors the Arduino implementation point for
 * point: relay sequencing (direction relay, 50 ms settle, power
 * relay), 500 ms dead time on a direction change, run timeout armed
 * at each start, limit stops only for the running direction and
 * only when the DI3 jumper is fitted. Where the Arduino code blocks
 * (the dead time and settle delays), this adapter schedules the
 * same steps on delayed work; the relay timing on the wire is the
 * same.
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
#include <ctype.h>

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

/* 0.2.0: the Spec 002 multiplexed terminal. 0.1.0 was the
 * two-identity terminal of Spec 001; the wire protocol changed
 * (corner field), so the version moves with it. */
#define PULL_DOWN_FW_VERSION "0.2.0"
#define PULL_DOWN_TARGET_NAME "uno-r4-wifi"

#define RUNOUT_DEFAULT_MS 60000
#define RUNOUT_MIN_MS 1000
#define RUNOUT_MAX_MS 3600000

#define DEAD_TIME_MS 500
#define RELAY_SETTLE_MS 50
#define INPUT_POLL_MS 5

/* Motion lease (Spec 002 R4): while a corner is running, the app
 * must address that corner (any corner-scoped command, an explicit
 * ping <corner> included) at least this often, or the board stops
 * the corner and invalidates its session. The CHMS app's GO engine
 * polls continuously during a run, so 3000 ms is several missed
 * polls of headroom, not a tight bound; it exists so a frozen or
 * silenced app has a measured stop bound even while the BLE link
 * itself stays up (bench claim M5 measures it). */
#define MOTION_LEASE_MS 3000

/* Factory access code for both corners: the 4 digit system id from
 * the device name (CRP_P_0001). Changeable per corner with the
 * passwd command; stored per corner in settings. */
#define FACTORY_CODE "0001"

#define BOARD_NAME "CRP_P_0001"

const char *pull_down_board_name(void)
{
	return BOARD_NAME;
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
/* Channels (one per corner) and the one terminal (one connection)    */
/* ------------------------------------------------------------------ */

struct Channel {
	uint8_t id;          /* corner index: 0 = RF, 1 = LF */
	const char *tag;     /* reply tag: "RF" / "LF" */
	const struct gpio_dt_spec *rly_pwr;
	const struct gpio_dt_spec *rly_fwd;
	const struct gpio_dt_spec *rly_bck;

	Shell shell;

	uint8_t state;       /* 0 idle, 1 forward, 2 reverse */
	uint8_t pending_dir; /* direction waiting on dead time / settle */
	uint8_t start_phase; /* 0 none, 1 dead time, 2 settle */
	bool fwd_limit_open;
	bool bck_limit_open;

	/* Per-corner session state (Spec 002 R5): the generation
	 * advances at every invalidation (STOP, CLOSE, lease expiry,
	 * disconnect) and is reported by status <corner>, so the app
	 * can observe that a session it held is gone. The lease
	 * fields arm only while the corner is running. */
	uint32_t session_gen;
	bool lease_armed;
	int64_t lease_deadline_ms;

	uint32_t runout_ms;
	char code[17];

	struct k_mutex lock;
	struct k_work_delayable start_work;
	struct k_work_delayable runout_work;
};

static Channel channels[PULL_DOWN_CORNER_COUNT];
static bool limits_enabled; /* DI3 jumper fitted (shared) */
static char device_serial[24] = "CRPL-000000000000";

static const struct bt_gatt_attr *tx_attr;

/* The one terminal: connection state, the receive line buffer, the
 * greeting, and the connection-level command history (the per-corner
 * shells keep their own history of the stripped lines they executed;
 * the history command answers from this one, in the raw corner
 * grammar the client sent). */
#define HIST_N 8

struct Terminal {
	struct bt_conn *conn;
	bool greeted;
	uint8_t greet_attempts;
	char rx[96];
	uint8_t rx_len;
	struct k_work_delayable greet_work;
	char hist[HIST_N][96];
	int hist_next;
	int hist_count;
};

static Terminal terminal;

static void start_work_handler(struct k_work *work);
static void runout_work_handler(struct k_work *work);
static void greet_work_handler(struct k_work *work);
static void invalidate_session(Channel *ch);

/* ------------------------------------------------------------------ */
/* Terminal output: one payload per line, LF terminated, sent as      */
/* notifications on the one connection. Lines for a corner carry     */
/* its tag ("RF ", "LF "); board-level lines pass tag NULL.          */
/* ------------------------------------------------------------------ */

static void tx_line(const char *tag, const char *text)
{
	struct bt_conn *conn = terminal.conn;

	if (conn == NULL || tx_attr == NULL) {
		return;
	}
	if (!bt_gatt_is_subscribed(conn, tx_attr, BT_GATT_CCC_NOTIFY)) {
		return;
	}

	/* The Arduino adapter sends each payload as text + "\n" in one
	 * characteristic value. Keep the same byte stream; split into
	 * MTU sized notifications where a long line needs it. */
	char payload[168];
	size_t n;

	if (tag != NULL) {
		snprintk(payload, sizeof(payload) - 1, "%s %s", tag, text);
		n = strlen(payload);
	} else {
		n = strlen(text);
		if (n > sizeof(payload) - 2) {
			n = sizeof(payload) - 2;
		}
		memcpy(payload, text, n);
	}
	payload[n++] = '\n';

	uint16_t mtu = bt_gatt_get_mtu(conn);
	uint16_t chunk = mtu > 3 ? (uint16_t)(mtu - 3) : 20;

	for (size_t off = 0; off < n; off += chunk) {
		uint16_t len = (uint16_t)((n - off) > chunk ? chunk : (n - off));

		/* The ACL TX pool is 3 buffers deep, so a multi-line
		 * reply burst (status prints six lines) outruns it:
		 * bt_gatt_notify then fails -ENOMEM and the line is
		 * lost. Wait for a buffer instead of dropping the
		 * line: retry for up to ~200 ms per chunk, which the
		 * connection interval drains several times over. Any
		 * other error (link gone) still drops the line.
		 * Proven on the bench 2026-12-05 (Stage H Phase 4):
		 * without the retry, status replies arrived truncated
		 * at exactly the pool depth. */
		int err = -ENOMEM;

		for (int tries = 0; tries < 40 && err == -ENOMEM; tries++) {
			err = bt_gatt_notify(conn, tx_attr, payload + off, len);
			if (err == -ENOMEM) {
				k_msleep(5);
			}
		}
	}
}

static void send_notice(Channel *ch, const char *notice)
{
	tx_line(ch->tag, notice);
}

static void greet_if_ready(void)
{
	if (terminal.conn == NULL || terminal.greeted) {
		return;
	}
	if (!bt_gatt_is_subscribed(terminal.conn, tx_attr, BT_GATT_CCC_NOTIFY)) {
		return;
	}
	terminal.greeted = true;
	tx_line(NULL, "CONNECTED");
	tx_line(NULL, "crp> ");
}

static void greet_work_handler(struct k_work *work)
{
	(void)work;
	greet_if_ready();
	if (!terminal.greeted && terminal.conn != NULL &&
	    ++terminal.greet_attempts < 6) {
		k_work_reschedule(&terminal.greet_work, K_MSEC(500));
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

/* Caller holds ch->lock, or the channel is idle in start_work.
 * Every stop path funnels through here, so the motion lease disarms
 * here too: a stopped corner has no lease to expire. */
static void stop_channel_locked(Channel *ch)
{
	k_work_cancel_delayable(&ch->runout_work);
	k_work_cancel_delayable(&ch->start_work);
	ch->pending_dir = 0;
	ch->start_phase = 0;
	ch->lease_armed = false;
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
/* Session invalidation (Spec 002 R5): revoke the corner's          */
/* authorization and advance its session generation. Called after    */
/* STOP, CLOSE, lease expiry and disconnect, so a motion command     */
/* queued behind any of them meets a locked session, never a live    */
/* one.                                                              */
/* ------------------------------------------------------------------ */

static void invalidate_session(Channel *ch)
{
	ch->shell.resetSession();
	ch->session_gen++;
	ch->lease_armed = false;
}

/* Refresh a running corner's motion lease (Spec 002 R4). Called by
 * the dispatcher for every corner-scoped command that is not itself
 * a stop or a close; a corner that is not running has no lease. */
static void lease_refresh(Channel *ch)
{
	if (ch->state != 0 || ch->pending_dir != 0) {
		ch->lease_deadline_ms = k_uptime_get() + MOTION_LEASE_MS;
		ch->lease_armed = true;
	}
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

	/* Motion leases (Spec 002 R4): a running corner whose app has
	 * gone silent is stopped by the board at its lease deadline
	 * and its session is invalidated, without waiting for the
	 * link itself to notice anything. The check rides this 5 ms
	 * poll, so the stop lands within one poll of the deadline.
	 * The other corner is untouched. */
	for (size_t i = 0; i < PULL_DOWN_CORNER_COUNT; i++) {
		Channel *ch = &channels[i];

		if (!ch->lease_armed) {
			continue;
		}
		if (ch->state == 0 && ch->pending_dir == 0) {
			ch->lease_armed = false;
		} else if (now >= ch->lease_deadline_ms) {
			stop_channel(ch);
			invalidate_session(ch);
			send_notice(ch, "STOPPED:LEASE");
		}
	}

	k_work_reschedule(&poll_work, K_MSEC(INPUT_POLL_MS));
}

/* ------------------------------------------------------------------ */
/* Settings: per-corner run timeout and access code. The corner      */
/* index keeps the keys the two-identity build used:                 */
/* pulldown/<corner>/runout (uint32 ms), pulldown/<corner>/code      */
/* (17 bytes), with corner 0 = RF and corner 1 = LF, so codes and    */
/* run timeouts stored by the Spec 001 build keep their meaning.     */
/* ------------------------------------------------------------------ */

static void settings_key(char *buf, size_t size, uint8_t id, const char *leaf)
{
	snprintk(buf, size, "pulldown/%u/%s", id, leaf);
}

static int settings_load_cb(const char *key, size_t len,
			    settings_read_cb read_cb, void *cb_arg, void *param)
{
	/* key is relative to "pulldown/": "<corner>/runout" or "<corner>/code". */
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
/* ShellOps: the sketch's adapter wiring, one instance per corner.   */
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
	(void)ctx;
	return BOARD_NAME;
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
	/* A corner shell's replies always carry its corner's tag. */
	tx_line(((Channel *)ctx)->tag, line);
}

/* ------------------------------------------------------------------ */
/* The multiplexing dispatcher. Grammar (docs/pull-down-port.md):    */
/* board commands are bare; corner commands are "<verb> <corner>     */
/* [args]" with corner RF or LF. The dispatcher strips the corner     */
/* and executes "<verb> [args]" on that corner's shell, whose        */
/* replies the emit path tags. CLOSE and the corner form of ping     */
/* are the dispatcher's own: the core has no close, and its ping     */
/* is board-level.                                                   */
/* ------------------------------------------------------------------ */

static bool tok_eq(const char *tok, size_t len, const char *word)
{
	size_t wlen = strlen(word);

	if (len != wlen) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		if (tolower((unsigned char)tok[i]) !=
		    tolower((unsigned char)word[i])) {
			return false;
		}
	}
	return true;
}

static bool word_eq(const char *a, const char *b)
{
	return tok_eq(a, strlen(a), b);
}

static bool is_corner_verb(const char *verb)
{
	static const char *const verbs[] = {
		"auth", "fwd", "bck", "rev", "stop", "status", "limits",
		"runout", "passwd", "lock", "close", "simlimit",
	};

	for (size_t i = 0; i < ARRAY_SIZE(verbs); i++) {
		if (word_eq(verb, verbs[i])) {
			return true;
		}
	}
	return false;
}

/* Connection history, Zephyr shell style like the core's: the last
 * HIST_N executed lines, listed by the history command. auth and
 * passwd lines are recorded redacted, as in the core. */
static void record_history(const char *text)
{
	char *slot = terminal.hist[terminal.hist_next];

	snprintk(slot, sizeof(terminal.hist[0]), "%s", text);
	terminal.hist_next = (terminal.hist_next + 1) % HIST_N;
	if (terminal.hist_count < HIST_N) {
		terminal.hist_count++;
	}
}

static void print_history(void)
{
	if (!terminal.hist_count) {
		tx_line(NULL, "history is empty");
		return;
	}
	char out[112];

	for (int i = 0; i < terminal.hist_count; i++) {
		int idx = (terminal.hist_next - terminal.hist_count + i + HIST_N) % HIST_N;

		snprintk(out, sizeof(out), "  %d  %s", i + 1, terminal.hist[idx]);
		tx_line(NULL, out);
	}
}

/* Help for the multiplexed grammar, in the core's Zephyr layout.
 * With an argument, only the matching command's lines print. */
static void print_help(const char *only)
{
	struct HelpEntry {
		const char *usage;
		const char *desc;
	};
	static const HelpEntry kHelp[] = {
		{"help [command]", "List commands, or show help for one command"},
		{"version", "Show device name, firmware version, and target"},
		{"name", "Show the advertised device name"},
		{"serial", "Show the unique per-board serial number"},
		{"uptime", "Show milliseconds since boot"},
		{"ping", "Reply pong"},
		{"ping <corner>", "Reply pong and refresh the corner's motion lease"},
		{"echo <text>", "Echo the text back"},
		{"clear", "Clear the screen"},
		{"history", "List recently executed commands"},
		{"auth <corner> <code>", "Unlock one corner's motion and settings"},
		{"fwd <corner>", "Run the corner's motor forward (auth)"},
		{"bck <corner>", "Run the corner's motor backward (auth); rev is an alias"},
		{"stop <corner>", "Stop the corner's motor and end its session"},
		{"status <corner>", "Show the corner's motion state, limits, and settings"},
		{"limits <corner>", "Show the corner's limit switch states"},
		{"runout <corner>", "Show the corner's run timeout in ms"},
		{"runout <corner> <ms>", "Set the corner's run timeout (auth)"},
		{"passwd <corner> <code>", "Change the corner's access code (auth)"},
		{"lock <corner>", "Lock the corner's session again"},
		{"close <corner>", "Stop the corner and end its session"},
	};
	char out[128];
	bool found = false;

	if (!only || !*only) {
		tx_line(NULL, "Available commands:");
	}
	for (size_t i = 0; i < ARRAY_SIZE(kHelp); i++) {
		if (only && *only) {
			char word[24];
			size_t w = 0;

			while (kHelp[i].usage[w] && kHelp[i].usage[w] != ' ' &&
			       w < sizeof(word) - 1) {
				word[w] = kHelp[i].usage[w];
				w++;
			}
			word[w] = 0;
			if (!word_eq(word, only)) {
				continue;
			}
		}
		found = true;
		snprintk(out, sizeof(out), "  %-24s - %s",
			 kHelp[i].usage, kHelp[i].desc);
		tx_line(NULL, out);
	}
	if (only && *only && !found) {
		tx_line(NULL, "error: unknown command (try 'help')");
	}
}

static void execute_line(char *line)
{
	/* Trim trailing spaces and line endings, skip leading spaces. */
	size_t n = strlen(line);

	while (n && (line[n - 1] == ' ' || line[n - 1] == '\r' ||
		     line[n - 1] == '\n')) {
		line[--n] = 0;
	}
	char *p = line;

	while (*p == ' ') {
		p++;
	}
	if (!*p) {
		return;
	}

	/* Split the verb from the rest. */
	char *sp = strchr(p, ' ');
	char verb[16];
	size_t vlen = sp ? (size_t)(sp - p) : strlen(p);

	if (vlen >= sizeof(verb)) {
		vlen = sizeof(verb) - 1;
	}
	memcpy(verb, p, vlen);
	verb[vlen] = 0;
	const char *rest = sp ? sp + 1 : "";

	while (*rest == ' ') {
		rest++;
	}

	bool corner_verb = is_corner_verb(verb) ||
			   (word_eq(verb, "ping") && *rest);

	/* Parse the corner up front when the verb needs one, so the
	 * history record can redact auth and passwd with the corner
	 * named and the code never written down. */
	Channel *ch = NULL;

	if (corner_verb) {
		size_t clen = 0;

		while (rest[clen] && rest[clen] != ' ') {
			clen++;
		}
		if (tok_eq(rest, clen, "RF")) {
			ch = &channels[0];
		} else if (tok_eq(rest, clen, "LF")) {
			ch = &channels[1];
		}
	}

	if (word_eq(verb, "auth") || word_eq(verb, "passwd")) {
		char rec[48];

		if (ch != NULL) {
			snprintk(rec, sizeof(rec), "%s %s (code redacted)",
				 verb, ch->tag);
		} else {
			snprintk(rec, sizeof(rec), "%s (code redacted)", verb);
		}
		record_history(rec);
	} else {
		record_history(p);
	}

	char out[128];

	if (!corner_verb) {
		/* Board-level commands, answered untagged. */
		if (word_eq(verb, "help")) {
			print_help(rest);
		} else if (word_eq(verb, "clear")) {
			tx_line(NULL, "\033[2J\033[H");
		} else if (word_eq(verb, "history")) {
			print_history();
		} else if (word_eq(verb, "version")) {
			snprintk(out, sizeof(out), "%s fw %s (%s)", BOARD_NAME,
				 PULL_DOWN_FW_VERSION, PULL_DOWN_TARGET_NAME);
			tx_line(NULL, out);
		} else if (word_eq(verb, "name")) {
			tx_line(NULL, BOARD_NAME);
		} else if (word_eq(verb, "serial")) {
			tx_line(NULL, device_serial);
		} else if (word_eq(verb, "ping")) {
			tx_line(NULL, "pong");
		} else if (word_eq(verb, "uptime")) {
			snprintk(out, sizeof(out), "uptime %lu ms",
				 (unsigned long)k_uptime_get());
			tx_line(NULL, out);
		} else if (word_eq(verb, "echo")) {
			tx_line(NULL, rest);
		} else {
			tx_line(NULL, "error: unknown command (try 'help')");
		}
		return;
	}

	if (ch == NULL) {
		tx_line(NULL, "error: corner required (use RF or LF)");
		return;
	}

	/* Arguments after the corner token. */
	const char *args = rest;

	while (*args && *args != ' ') {
		args++;
	}
	while (*args == ' ') {
		args++;
	}

	if (word_eq(verb, "close")) {
		/* CLOSE is the dispatcher's: stop the corner, end its
		 * session, confirm. The other corner is untouched. */
		stop_channel(ch);
		invalidate_session(ch);
		tx_line(ch->tag, "OK closed");
		return;
	}
	if (word_eq(verb, "ping")) {
		tx_line(ch->tag, "pong");
		lease_refresh(ch);
		return;
	}

	/* Rebuild the line in the core's per-corner grammar
	 * ("<verb> [args]") and execute it on the corner's shell. */
	char sline[96];

	if (*args) {
		snprintk(sline, sizeof(sline), "%s %s", verb, args);
	} else {
		snprintk(sline, sizeof(sline), "%s", verb);
	}
	ch->shell.execute(sline);

	if (word_eq(verb, "stop")) {
		/* STOP ends the corner's session (Spec 002 R5): the
		 * core's stop op has already stopped the motor; revoke
		 * the authorization so a motion command queued behind
		 * the stop meets a locked session, not a live one. */
		invalidate_session(ch);
		return;
	}
	if (word_eq(verb, "status")) {
		/* The dispatcher's own status lines: the session
		 * generation and the live lease, which the core's
		 * status does not know about. */
		snprintk(out, sizeof(out), "session: %u", ch->session_gen);
		tx_line(ch->tag, out);
		if (ch->lease_armed &&
		    (ch->state != 0 || ch->pending_dir != 0)) {
			int64_t rem = ch->lease_deadline_ms - k_uptime_get();

			if (rem < 0) {
				rem = 0;
			}
			snprintk(out, sizeof(out), "lease: %lld ms", rem);
		} else {
			snprintk(out, sizeof(out), "lease: off");
		}
		tx_line(ch->tag, out);
	}
	lease_refresh(ch);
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
	channels[0].tag = "RF";
	channels[0].rly_pwr = &rf_pwr;
	channels[0].rly_fwd = &rf_fwd;
	channels[0].rly_bck = &rf_bck;
	channels[1].id = 1;
	channels[1].tag = "LF";
	channels[1].rly_pwr = &lf_pwr;
	channels[1].rly_fwd = &lf_fwd;
	channels[1].rly_bck = &lf_bck;

	for (size_t i = 0; i < PULL_DOWN_CORNER_COUNT; i++) {
		Channel *ch = &channels[i];

		ch->runout_ms = RUNOUT_DEFAULT_MS;
		memset(ch->code, 0, sizeof(ch->code));
		memcpy(ch->code, FACTORY_CODE, sizeof(FACTORY_CODE));
		k_mutex_init(&ch->lock);
		k_work_init_delayable(&ch->start_work, start_work_handler);
		k_work_init_delayable(&ch->runout_work, runout_work_handler);
	}
	k_work_init_delayable(&terminal.greet_work, greet_work_handler);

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
	bt_addr_le_t addrs[1];
	size_t count = 1;

	bt_id_get(addrs, &count);
	if (count > 0) {
		const bt_addr_t *a = &addrs[0].a;

		snprintk(device_serial, sizeof(device_serial),
			 "CRPL-%02X%02X%02X%02X%02X%02X",
			 a->val[5], a->val[4], a->val[3],
			 a->val[2], a->val[1], a->val[0]);
	}

	settings_load_subtree_direct("pulldown", settings_load_cb, NULL);

	for (size_t i = 0; i < PULL_DOWN_CORNER_COUNT; i++) {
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

void pull_down_on_connect(struct bt_conn *conn)
{
	terminal.conn = bt_conn_ref(conn);
	terminal.greeted = false;
	terminal.greet_attempts = 0;
	terminal.rx_len = 0;
	/* A connection starts idle (Spec 002 R5): both corners
	 * stopped, both sessions locked, fresh per-corner auth
	 * required before any motion. A live connection can only
	 * follow a disconnect, which already stopped both corners;
	 * the stops here keep the invariant true by construction. */
	for (size_t i = 0; i < PULL_DOWN_CORNER_COUNT; i++) {
		stop_channel(&channels[i]);
		channels[i].shell.resetSession();
	}
	k_work_schedule(&terminal.greet_work, K_MSEC(300));
	greet_if_ready();
}

void pull_down_on_disconnect(void)
{
	/* Link loss drops BOTH corners (Spec 002 R5): stop each
	 * channel immediately and invalidate each session. */
	for (size_t i = 0; i < PULL_DOWN_CORNER_COUNT; i++) {
		stop_channel(&channels[i]);
		invalidate_session(&channels[i]);
	}
	k_work_cancel_delayable(&terminal.greet_work);
	terminal.greeted = false;
	terminal.rx_len = 0;
	if (terminal.conn != NULL) {
		bt_conn_unref(terminal.conn);
		terminal.conn = NULL;
	}
}

void pull_down_on_ccc_changed(void)
{
	greet_if_ready();
}

ssize_t pull_down_on_write(struct bt_conn *conn, const uint8_t *data, uint16_t len)
{
	(void)conn;
	for (uint16_t i = 0; i < len; i++) {
		uint8_t b = data[i];

		if (b == '\n') {
			if (terminal.rx_len > 0) {
				terminal.rx[terminal.rx_len] = 0;
				terminal.rx_len = 0;
				/* Fallback greeting: a central that
				 * subscribed before the greet work
				 * ran still sees CONNECTED first. */
				greet_if_ready();
				execute_line(terminal.rx);
				tx_line(NULL, "crp> ");
			}
			continue;
		}
		if (b == '\r') {
			continue;
		}
		if (terminal.rx_len < sizeof(terminal.rx) - 1) {
			terminal.rx[terminal.rx_len++] = (char)b;
		}
	}
	return len;
}
