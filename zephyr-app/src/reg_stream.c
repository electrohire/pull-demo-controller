/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Diagnostic register stream (CONFIG_PULL_DOWN_REG_STREAM, default off).
 *
 * A dedicated thread snapshots the RA4M1 ioport registers for the
 * ports carrying the Iono channel pins and prints one text frame
 * per snapshot on the existing USB serial console (SCI9, through
 * the ESP32 bridge). Frames go out at a fixed rate
 * (CONFIG_PULL_DOWN_REG_STREAM_PERIOD_MS, 100 ms = 10 Hz by default)
 * and immediately whenever the decoded pin set changes.
 *
 * The values are read straight from the silicon: PODR is the port
 * output data latch (what the pins are commanded to), PIDR is the
 * port input data register (the actual pin levels). Nothing here
 * reads the application's own state variables, so a wrong-pin or
 * wrong-logic defect in the app shows up as registers that do not
 * match the BLE command that was sent. See docs/reg-stream.md.
 *
 * Register layout (R7FA4M1AB CMSIS header in the Renesas HAL, and
 * the RA4M1 hardware manual, IOPORT): port n registers sit at
 * 0x40040000 + n * 0x20. PODR is the 16-bit register at offset
 * 0x00 (low half of PCNTR1); PIDR is the 16-bit register at offset
 * 0x06 (high half of PCNTR2).
 *
 * Pin assignment (docs/pull-down-port.md): the Iono signals live on
 * ports 0, 1 and 3.
 *   DO1 P101, DO2 P100, DO3 P107, DO4 P111, DO5 P112, DO6 P304
 *   DI1 P014, DI2 P000, DI3 P001 (shared limits-enable),
 *   DI4 P002, DI5 P104
 * Outputs are decoded from PODR, inputs from PIDR.
 */

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#define IOPORT_BASE 0x40040000u
#define IOPORT_STRIDE 0x20u
#define PODR_OFFSET 0x00u
#define PIDR_OFFSET 0x06u

/* Poll cadence for change detection; frames are emitted on change
 * or every CONFIG_PULL_DOWN_REG_STREAM_PERIOD_MS, whichever is first. */
#define POLL_MS 10

/* Let main() run pull_down_gpio_init() before the first frame, so the
 * stream starts from configured pins rather than reset state. */
#define START_DELAY_MS 250

#define PIN_COUNT 11

struct reg_pin {
	const char *name;
	uint8_t port; /* RA4M1 ioport number */
	uint8_t bit;  /* pin number within the port */
	bool output;  /* true: decode from PODR; false: from PIDR */
};

static const struct reg_pin pins[PIN_COUNT] = {
	{ "DO1", 1, 1, true },	 /* P101, RF power relay */
	{ "DO2", 1, 0, true },	 /* P100, RF forward relay */
	{ "DO3", 1, 7, true },	 /* P107, RF backward relay */
	{ "DO4", 1, 11, true },	 /* P111, LF power relay */
	{ "DO5", 1, 12, true },	 /* P112, LF forward relay */
	{ "DO6", 3, 4, true },	 /* P304, LF backward relay */
	{ "DI1", 0, 14, false }, /* P014, RF forward limit */
	{ "DI2", 0, 0, false },	 /* P000, RF backward limit */
	{ "DI3", 0, 1, false },	 /* P001, shared limits-enable */
	{ "DI4", 0, 2, false },	 /* P002, LF forward limit */
	{ "DI5", 1, 4, false },	 /* P104, LF backward limit */
};

/* The ports the pins above touch, in frame order. */
static const uint8_t ports[] = { 0, 1, 3 };
#define PORT_COUNT ARRAY_SIZE(ports)

struct snapshot {
	uint16_t podr[PORT_COUNT];
	uint16_t pidr[PORT_COUNT];
	uint16_t decoded; /* one bit per entry in pins[] */
};

static uint16_t reg_read(uint8_t port, uint32_t offset)
{
	uintptr_t addr = IOPORT_BASE + (uintptr_t)port * IOPORT_STRIDE + offset;

	return *(volatile uint16_t *)addr;
}

static void take_snapshot(struct snapshot *snap)
{
	for (size_t p = 0; p < PORT_COUNT; p++) {
		snap->podr[p] = reg_read(ports[p], PODR_OFFSET);
		snap->pidr[p] = reg_read(ports[p], PIDR_OFFSET);
	}

	snap->decoded = 0;
	for (size_t i = 0; i < PIN_COUNT; i++) {
		size_t p = 0;

		while (ports[p] != pins[i].port) {
			p++;
		}
		uint16_t reg = pins[i].output ? snap->podr[p] : snap->pidr[p];

		if (reg & BIT(pins[i].bit)) {
			snap->decoded |= BIT(i);
		}
	}
}

static void emit_frame(const struct snapshot *snap, int64_t uptime_ms)
{
	char line[256];
	int n = snprintk(line, sizeof(line), "REG t=%lld", uptime_ms);

	for (size_t p = 0; p < PORT_COUNT; p++) {
		n += snprintk(line + n, sizeof(line) - n,
			      " PODR%u=%04x PIDR%u=%04x",
			      ports[p], snap->podr[p], ports[p], snap->pidr[p]);
	}
	for (size_t i = 0; i < PIN_COUNT; i++) {
		n += snprintk(line + n, sizeof(line) - n, " %s=%u",
			      pins[i].name,
			      (snap->decoded & BIT(i)) ? 1u : 0u);
	}

	printk("%s\n", line);
}

static void reg_stream_thread(void *arg1, void *arg2, void *arg3)
{
	ARG_UNUSED(arg1);
	ARG_UNUSED(arg2);
	ARG_UNUSED(arg3);

	struct snapshot prev;
	bool have_prev = false;
	int64_t last_emit = 0;

	k_sleep(K_MSEC(START_DELAY_MS));

	for (;;) {
		struct snapshot cur;
		int64_t now = k_uptime_get();

		take_snapshot(&cur);
		if (!have_prev || cur.decoded != prev.decoded ||
		    (now - last_emit) >= CONFIG_PULL_DOWN_REG_STREAM_PERIOD_MS) {
			emit_frame(&cur, now);
			prev = cur;
			have_prev = true;
			last_emit = now;
		}
		k_sleep(K_MSEC(POLL_MS));
	}
}

K_THREAD_DEFINE(reg_stream_tid, 1536, reg_stream_thread, NULL, NULL, NULL,
		10, 0, 0);
