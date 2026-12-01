/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * rht-check: checks the I2C bus and the SHT4x through the driver's own
 * code: the QNX platform layer, Sensirion's driver on top of it, and
 * the driver's sequences with their heater guard. For bring-up on the
 * target; see docs/build.md.
 *
 * Every check prints one "pass:" or "FAIL:" line. Behaviour the
 * datasheet leaves open is printed on "seen:" lines, which are not
 * checks. The exit status is 0 only if every check passed, 1 if one
 * failed and 2 for a usage error or a refused address.
 */

#include <errno.h>
#include <getopt.h>
#include <hw/i2c.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rht.h"
#include "rht_bus.h"
#include "rht_core.h"
#include "rht_hal.h"
#include "rht_log.h"
#include "rht_qnx.h"
#include "sensirion_common.h"
#include "sensirion_i2c.h"
#include "sht4x_i2c.h"
#include "version.h"

#define DEFAULT_I2C  "/dev/i2c1"
#define DEFAULT_ADDR SHT40_I2C_ADDR_44
#define OPTSTRING    "d:a:"
#define MISSING_PATH "/dev/rht-check-missing"

/* Commands the busy check sends itself (SHT4x datasheet, Table 8). */
#define CMD_MEASURE_HIGH 0xfd
#define CMD_MEASURE_LOW	 0xe0
#define CMD_SOFT_RESET	 0x94
#define CMD_SERIAL	 0x89

/*
 * An answer: two 16-bit words, each followed by its CRC byte (SHT4x
 * datasheet, section 4.3).
 */
#define ANSWER_LEN 6
#define WORD_LEN   2
#define WORD_CRC   2 /* offset of the CRC after each word */

/*
 * Waits of the busy check. A read 1 ms after a high-precision command
 * comes well before its 6.9 ms typical time; 10 ms is past the longest
 * measurement (8.3 ms) and the soft reset (1 ms); 2 ms is past the
 * longest low-precision measurement (1.6 ms). SHT4x datasheet, Table 5.
 */
#define EARLY_READ_US	1000
#define LONG_WAIT_US	10000
#define LOW_WAIT_US	2000
#define MEAS_LOW_TYP_NS 1300000ULL

/* The status the I2C driver reports for a missing acknowledge. */
#define STATUS_NACK I2C_STATUS_NACK

/*
 * Timer period of the events check, how long it lets periods pass
 * unseen, and how long to wait for a path. Generous, since they only
 * bound the waits.
 */
#define TIMER_MS      10
#define OVERRUN_MS    55
#define EVENT_WAIT_MS 100
#define QUIET_WAIT_MS 30
#define PATH_WAIT_MS  300
#define NS_PER_MS     1000000ULL

struct opts {
	const char *i2c;
	unsigned int addr;
};

static int failures;

/* Transfers that reached the platform layer, for the heater check. */
static unsigned int transfers;

static void
say(const char *tag, bool fail, const char *fmt, va_list ap)
{
	printf("%s: ", tag);
	vprintf(fmt, ap);
	putchar('\n');
	if (fail)
		failures++;
}

static void check(bool ok, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
static void seen(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static void
check(bool ok, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	say(ok ? "pass" : "FAIL", !ok, fmt, ap);
	va_end(ap);
}

static void
seen(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	say("seen", false, fmt, ap);
	va_end(ap);
}

/* The core logs through this; the tool prints it. */
void
rht_log(int level, const char *fmt, ...)
{
	va_list ap;

	(void)level;
	fprintf(stderr, "rht-check: ");
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

static const char *
err_str(int error)
{
	return (error == 0 ? "ok" : strerror(error));
}

static _Noreturn void usage(void);

static unsigned long
number(const char *s, unsigned long min, unsigned long max)
{
	unsigned long v;
	char *end;

	errno = 0;
	v = strtoul(s, &end, 0);
	if (errno != 0 || end == s || *end != '\0' || v < min || v > max)
		usage();
	return (v);
}

/* The platform layer's operations, counted. */
static int
count_write(void *arg, uint8_t addr, const uint8_t *buf, size_t len)
{
	transfers++;
	return (rht_qnx_bus_ops.write(arg, addr, buf, len));
}

static int
count_read(void *arg, uint8_t addr, uint8_t *buf, size_t len)
{
	transfers++;
	return (rht_qnx_bus_ops.read(arg, addr, buf, len));
}

static void
pass_delay_us(void *arg, uint32_t us)
{
	rht_qnx_bus_ops.delay_us(arg, us);
}

static uint64_t
pass_now_ns(void *arg)
{
	return (rht_qnx_bus_ops.now_ns(arg));
}

static const struct rht_bus_ops counted_ops = {
	.write = count_write,
	.read = count_read,
	.delay_us = pass_delay_us,
	.now_ns = pass_now_ns,
};

static struct rht_qnx *
create(void)
{
	struct rht_qnx *q;
	int error;

	error = rht_qnx_create(&q);
	if (error != 0) {
		fprintf(stderr, "rht-check: %s\n", strerror(error));
		exit(1);
	}
	return (q);
}

static bool
i2c_open(struct rht_qnx *q, const struct opts *o)
{
	int error;

	error = rht_qnx_i2c_open(q, o->i2c, (uint8_t)o->addr);
	check(error == 0, "open %s: %s", o->i2c, err_str(error));
	return (error == 0);
}

/* Opens the bus and sets the driver's core up on it. */
static struct rht_qnx *
core_open(const struct opts *o, struct rht_core *core)
{
	struct rht_qnx *q;
	int error;

	q = create();
	if (!i2c_open(q, o)) {
		rht_qnx_destroy(q);
		return (NULL);
	}
	error = rht_core_init(core, &counted_ops, q, (uint8_t)o->addr);
	if (error != 0) {
		check(false, "set up the core: %s", strerror(error));
		rht_qnx_destroy(q);
		return (NULL);
	}
	return (q);
}

/* A failed transfer, with what the I2C driver said about it. */
static void
bus_fail(struct rht_qnx *q, const struct opts *o, const char *what, int error)
{
	check(false, "%s at 0x%02x on %s: %s (errno %d, I2C status 0x%x)", what,
	    o->addr, o->i2c, strerror(error), error, rht_qnx_i2c_status(q));
}

/*
 * A failed core call: no sensor if its first command was not
 * acknowledged, else the transfer that failed, or a bad CRC.
 */
static void
core_fail(struct rht_qnx *q, const struct opts *o, const struct rht_core *core,
    const char *what, int error)
{
	if (error == EIO && core->err_step == RHT_HAL_STEP_NONE)
		check(false, "%s: bad CRC", what);
	else if (error == EIO && core->err_step == RHT_HAL_STEP_WRITE)
		bus_fail(q, o, "no SHT4x", error);
	else
		check(false,
		    "%s at 0x%02x on %s: %s failed: %s (errno %d, "
		    "I2C status 0x%x)",
		    what, o->addr, o->i2c, rht_hal_step_name(core->err_step),
		    strerror(error), error, rht_qnx_i2c_status(q));
}

/* Prints milli-units as a decimal number with three places. */
static void
print_milli(const char *name, int32_t v, const char *unit)
{
	int64_t a = v < 0 ? -(int64_t)v : v;

	printf("%s: %s%lld.%03lld %s\n", name, v < 0 ? "-" : "",
	    (long long)(a / 1000), (long long)(a % 1000), unit);
}

static void
print_record(const struct rht_record *r)
{
	static const char *const prec[] = { "high", "medium", "low" };

	printf("ticks: temperature 0x%04x, humidity 0x%04x, %s precision\n",
	    r->t_ticks, r->rh_ticks,
	    r->precision <= RHT_PREC_LOW ? prec[r->precision] : "?");
	print_milli("temperature", r->t_mc, "degC");
	print_milli("humidity", r->rh_mpct, "%RH");
	printf("flags:%s%s%s%s%s%s\n", r->flags == 0 ? " none" : "",
	    (r->flags & RHT_REC_HEATED) != 0 ? " heated" : "",
	    (r->flags & RHT_REC_CLAMPED) != 0 ? " clamped" : "",
	    (r->flags & RHT_REC_CONFIG) != 0 ? " config" : "",
	    (r->flags & RHT_REC_RESTART) != 0 ? " restart" : "",
	    (r->flags & RHT_REC_LOST) != 0 ? " lost" : "");
}

static void
print_bits(uint32_t v, const uint32_t *bits, const char *const *names, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		if ((v & bits[i]) != 0)
			printf(" %s", names[i]);
}

static int
cmd_info(const struct opts *o, int argc, char **argv)
{
	static const uint32_t speed_bits[] = { I2C_SPEED_STANDARD,
		I2C_SPEED_FAST, I2C_SPEED_HIGH };
	static const char *const speed_names[] = { "standard", "fast", "high" };
	static const uint32_t addr_bits[] = { I2C_ADDRFMT_7BIT,
		I2C_ADDRFMT_10BIT };
	static const char *const addr_names[] = { "7-bit", "10-bit" };
	struct rht_qnx_i2c_info info;
	struct rht_qnx *q;
	int error;

	(void)argv;
	if (argc != 0)
		usage();
	q = create();
	if (!i2c_open(q, o))
		goto out;
	error = rht_qnx_i2c_info(q, &info);
	if (error == 0) {
		printf("speed modes: 0x%x", info.speed_mode);
		print_bits(info.speed_mode, speed_bits, speed_names, 3);
		printf("\naddress modes: 0x%x", info.addr_mode);
		print_bits(info.addr_mode, addr_bits, addr_names, 2);
		printf("\ncapabilities: 0x%x\n", info.caps);
		printf("verbosity: %u\n", info.verbosity);
	}
	check(error == 0, "read I2C driver information: %s", err_str(error));
out:
	rht_qnx_destroy(q);
	return (0);
}

/*
 * Reads the serial number (SHT4x datasheet, Table 8), the first thing
 * the driver asks at bring-up. A sensor that does not acknowledge the
 * command is not there.
 */
static int
cmd_probe(const struct opts *o, int argc, char **argv)
{
	struct rht_core core;
	struct rht_qnx *q;
	enum rht_hal_step step;
	uint32_t serial;
	int16_t rc;
	int error;

	(void)argv;
	if (argc != 0)
		usage();
	q = core_open(o, &core);
	if (q == NULL)
		return (0);
	rc = sht4x_serial_number(&serial);
	rht_hal_take_err(&error, &step);
	if (rc == CRC_ERROR)
		check(false, "serial number at 0x%02x on %s: bad CRC", o->addr,
		    o->i2c);
	else if (rc != NO_ERROR && step == RHT_HAL_STEP_WRITE && error == EIO)
		bus_fail(q, o, "no SHT4x", error);
	else if (rc != NO_ERROR)
		bus_fail(q, o, "serial number", error != 0 ? error : EIO);
	else
		check(true, "serial number at 0x%02x on %s: 0x%08lx", o->addr,
		    o->i2c, (unsigned long)serial);
	rht_qnx_destroy(q);
	return (0);
}

static int
cmd_measure(const struct opts *o, int argc, char **argv)
{
	static const char *const names[] = { "high", "medium", "low" };
	struct rht_config cfg;
	struct rht_record rec;
	struct rht_core core;
	struct rht_qnx *q;
	unsigned int prec;
	int error;

	if (argc > 1)
		usage();
	prec = RHT_PREC_HIGH;
	if (argc == 1) {
		for (prec = 0; prec <= RHT_PREC_LOW; prec++)
			if (strcmp(argv[0], names[prec]) == 0)
				break;
		if (prec > RHT_PREC_LOW)
			usage();
	}
	q = core_open(o, &core);
	if (q == NULL)
		return (0);
	rht_core_default_config(&cfg);
	cfg.precision = prec;
	error = rht_core_set_config(&core, &cfg);
	if (error != 0) {
		check(false, "set the precision: %s", strerror(error));
		goto out;
	}
	error = rht_core_measure(&core, &rec);
	if (error != 0) {
		core_fail(q, o, &core, "measure", error);
		goto out;
	}
	print_record(&rec);
	check(core.stats.crc_errors == 0, "answers with a bad CRC: %u",
	    core.stats.crc_errors);
	/* The operating range (SHT4x datasheet, section 2.3). */
	check(rec.t_mc >= -40000 && rec.t_mc <= 125000 &&
		(rec.flags & RHT_REC_CLAMPED) == 0,
	    "%s precision measurement at 0x%02x on %s within the sensor's "
	    "range",
	    names[prec], o->addr, o->i2c);
out:
	rht_qnx_destroy(q);
	return (0);
}

static int
cmd_reset(const struct opts *o, int argc, char **argv)
{
	struct rht_core core;
	struct rht_qnx *q;
	enum rht_hal_step step;
	int16_t rc;
	int error;

	(void)argv;
	if (argc != 0)
		usage();
	q = core_open(o, &core);
	if (q == NULL)
		return (0);
	/* Sensirion's call waits past the 1 ms reset (Table 5). */
	rc = sht4x_soft_reset();
	rht_hal_take_err(&error, &step);
	if (rc != NO_ERROR)
		bus_fail(q, o, "soft reset", error != 0 ? error : EIO);
	else
		check(true, "soft reset at 0x%02x on %s", o->addr, o->i2c);
	rht_qnx_destroy(q);
	return (0);
}

/*
 * One heater pulse through the driver's guard, then a second request
 * at once, which the guard must refuse before anything reaches the bus
 * (SHT4x datasheet, section 4.9: at most 10 % of the time). The guard
 * needs a temperature first, so a measurement comes before the pulse.
 * The guard knows only the pulses of this run.
 */
static int
cmd_heater(const struct opts *o, int argc, char **argv)
{
	struct rht_record before, heated, again;
	struct rht_core core;
	struct rht_qnx *q;
	unsigned int ms, mw, n;
	int error;

	if (argc != 2)
		usage();
	mw = (unsigned int)number(argv[0], 0, UINT32_MAX);
	ms = (unsigned int)number(argv[1], 0, UINT32_MAX);
	if ((mw != 20 && mw != 110 && mw != 200) || (ms != 100 && ms != 1000))
		usage();
	q = core_open(o, &core);
	if (q == NULL)
		return (0);
	error = rht_core_measure(&core, &before);
	if (error != 0) {
		core_fail(q, o, &core, "measure before the pulse", error);
		goto out;
	}
	printf("before the pulse:\n");
	print_record(&before);

	error = rht_core_heater(&core, mw, ms, &heated);
	if (error != 0) {
		if (error == EAGAIN || error == ERANGE)
			check(false,
			    "heater %u mW %u ms refused by the guard: "
			    "%s",
			    mw, ms, strerror(error));
		else
			core_fail(q, o, &core, "heater pulse", error);
		goto out;
	}
	printf("at the end of the pulse:\n");
	print_record(&heated);
	print_milli("rise", heated.t_mc - before.t_mc, "degC");
	check((heated.flags & RHT_REC_HEATED) != 0,
	    "heater %u mW %u ms at 0x%02x on %s: record marked heated", mw, ms,
	    o->addr, o->i2c);
	check(heated.t_mc > before.t_mc, "temperature rose during the pulse");
	if (core.stats.read_retries != 0)
		seen("reads tried again after the pulse: %u",
		    core.stats.read_retries);

	n = transfers;
	error = rht_core_heater(&core, mw, ms, &again);
	check(error == EAGAIN && transfers == n,
	    "second pulse at once refused before the bus: %s, %u transfers",
	    err_str(error), transfers - n);
out:
	rht_qnx_destroy(q);
	return (0);
}

/* Prints an answer and whether both CRCs match. */
static void
seen_answer(const char *what, const uint8_t *b)
{
	bool ok;

	ok = sensirion_i2c_generate_crc(&b[0], WORD_LEN) == b[WORD_CRC] &&
	    sensirion_i2c_generate_crc(&b[3], WORD_LEN) == b[3 + WORD_CRC];
	seen("%s: acknowledged, %02x %02x %02x %02x %02x %02x, CRC %s", what,
	    b[0], b[1], b[2], b[3], b[4], b[5], ok ? "ok" : "bad");
}

/* Reads an answer and prints what came. Returns the read's errno. */
static int
seen_read(struct rht_qnx *q, const struct opts *o, const char *what)
{
	uint8_t b[ANSWER_LEN];
	int error;

	memset(b, 0, sizeof(b));
	error = rht_qnx_bus_ops.read(q, (uint8_t)o->addr, b, sizeof(b));
	if (error == 0)
		seen_answer(what, b);
	else
		seen("%s: %s (errno %d, I2C status 0x%x)", what,
		    strerror(error), error, rht_qnx_i2c_status(q));
	return (error);
}

static int
send_cmd(struct rht_qnx *q, const struct opts *o, uint8_t cmd)
{
	return (rht_qnx_bus_ops.write(q, (uint8_t)o->addr, &cmd, 1));
}

static void
wait_us(struct rht_qnx *q, uint32_t us)
{
	rht_qnx_bus_ops.delay_us(q, us);
}

/* A soft reset and its wait: the sensor is idle with nothing to read. */
static bool
reset_idle(struct rht_qnx *q, const struct opts *o)
{
	int error;

	error = send_cmd(q, o, CMD_SOFT_RESET);
	if (error != 0) {
		bus_fail(q, o, "soft reset", error);
		return (false);
	}
	wait_us(q, LONG_WAIT_US);
	return (true);
}

/*
 * How the sensor answers while it is busy and when it has nothing to
 * send. The datasheet says it does not acknowledge a read while it
 * measures (section 4.1); the rest it leaves open, so those lines are
 * "seen", not checks. One command is sent while the sensor is busy, on
 * purpose, at low precision, and a soft reset follows it.
 */
static int
cmd_busy(const struct opts *o, int argc, char **argv)
{
	uint8_t b[ANSWER_LEN];
	struct rht_qnx *q;
	uint64_t t0, t1;
	int e1, e2, error;

	(void)argv;
	if (argc != 0)
		usage();
	q = create();
	if (!i2c_open(q, o) || !reset_idle(q, o))
		goto out;

	/* 1. A read before a high-precision measurement is done. */
	error = send_cmd(q, o, CMD_MEASURE_HIGH);
	if (error != 0) {
		bus_fail(q, o, "measure, high precision", error);
		goto out;
	}
	wait_us(q, EARLY_READ_US);
	error = rht_qnx_bus_ops.read(q, (uint8_t)o->addr, b, sizeof(b));
	check(error == EIO && (rht_qnx_i2c_status(q) & STATUS_NACK) != 0,
	    "read 1 ms after a high-precision command not acknowledged: %s "
	    "(errno %d, I2C status 0x%x)",
	    err_str(error), error, error != 0 ? rht_qnx_i2c_status(q) : 0);
	wait_us(q, LONG_WAIT_US);
	(void)seen_read(q, o, "read after the measurement time");

	/* 2. The same result read twice. */
	error = send_cmd(q, o, CMD_MEASURE_LOW);
	if (error != 0) {
		bus_fail(q, o, "measure, low precision", error);
		goto out;
	}
	wait_us(q, LOW_WAIT_US);
	error = rht_qnx_bus_ops.read(q, (uint8_t)o->addr, b, sizeof(b));
	if (error != 0) {
		bus_fail(q, o, "first read of a low-precision result", error);
		goto out;
	}
	check(true, "first read of a low-precision result");
	seen_answer("first read", b);
	(void)seen_read(q, o, "second read of the same result");

	/* 3. A read with no measurement before it. */
	if (!reset_idle(q, o))
		goto out;
	(void)seen_read(q, o, "read after a soft reset, no command since");

	/* 4. A command while busy, then a soft reset. */
	t0 = rht_qnx_bus_ops.now_ns(q);
	e1 = send_cmd(q, o, CMD_MEASURE_LOW);
	e2 = send_cmd(q, o, CMD_MEASURE_LOW);
	t1 = rht_qnx_bus_ops.now_ns(q);
	check(e1 == 0, "low-precision command: %s", err_str(e1));
	seen("second low-precision command at once, %s the first could "
	     "be done: %s (errno %d, I2C status 0x%x)",
	    t1 - t0 < MEAS_LOW_TYP_NS ? "before" : "maybe after",
	    e2 == 0 ? "acknowledged" : strerror(e2), e2,
	    e2 != 0 ? rht_qnx_i2c_status(q) : 0);
	wait_us(q, LONG_WAIT_US);
	(void)seen_read(q, o, "read after both");
	(void)seen_read(q, o, "read again");
	if (reset_idle(q, o))
		check(true, "soft reset after the command while busy");
out:
	rht_qnx_destroy(q);
	return (0);
}

static void
expect_event(struct rht_qnx *q, enum rht_qnx_event want, const char *name)
{
	enum rht_qnx_event ev;
	int error;

	error = rht_qnx_wait(q, EVENT_WAIT_MS, &ev);
	check(error == 0 && ev == want, "%s event: %s", name,
	    error != 0	   ? strerror(error) :
		ev == want ? "ok" :
			     "wrong event");
}

static void
send_and_expect(struct rht_qnx *q, enum rht_qnx_event ev, const char *name)
{
	int error;

	error = rht_qnx_send(q, ev);
	check(error == 0, "send %s: %s", name, err_str(error));
	expect_event(q, ev, name);
}

/*
 * The period timer: its events, the time each period fell due, the
 * periods counted while nobody waited, and a restart that drops an
 * event of the timer before.
 */
static void
check_period(struct rht_qnx *q)
{
	uint64_t due1, due2, now, period;
	enum rht_qnx_event ev;
	unsigned int n;
	int error;

	period = TIMER_MS * NS_PER_MS;
	error = rht_qnx_period_start(q, TIMER_MS);
	check(error == 0, "start period timer: %s", err_str(error));
	expect_event(q, RHT_QNX_EV_PERIOD, "first period");
	due1 = rht_qnx_period_due(q);
	expect_event(q, RHT_QNX_EV_PERIOD, "second period");
	due2 = rht_qnx_period_due(q);
	now = rht_qnx_bus_ops.now_ns(q);
	check(due1 != 0 && due2 > due1 && (due2 - due1) % period == 0 &&
		due2 <= now,
	    "periods fall due whole periods apart, not in the future");

	rht_qnx_bus_ops.delay_us(q, OVERRUN_MS * 1000u);
	n = 0;
	while (rht_qnx_wait(q, 1, &ev) == 0)
		if (ev == RHT_QNX_EV_PERIOD)
			n++;
	due1 = rht_qnx_period_due(q);
	now = rht_qnx_bus_ops.now_ns(q);
	check(n > 0 && due1 <= now && now - due1 < period &&
		(due1 - due2) % period == 0,
	    "periods that passed unseen are counted (%u event%s)", n,
	    n == 1 ? "" : "s");

	error = rht_qnx_period_start(q, TIMER_MS);
	rht_qnx_bus_ops.delay_us(q, TIMER_MS * 1000u * 3 / 2);
	if (error == 0)
		error = rht_qnx_period_start(q, 1000);
	check(error == 0, "restart period timer: %s", err_str(error));
	error = rht_qnx_wait(q, EVENT_WAIT_MS, &ev);
	check(error == ETIMEDOUT,
	    "event of the timer before a restart dropped: %s",
	    error == 0 ? "got an event" : strerror(error));
}

/*
 * Transfers the platform layer must refuse before the bus: to another
 * address (the bus is shared), with no bytes, or with more bytes than
 * it takes. A refusal is EINVAL or EMSGSIZE with no I2C status left; a
 * transfer that reached the bus would succeed or come back as a NACK
 * (EIO, with the NACK status).
 */
static void
refused(struct rht_qnx *q, int error, int want, const char *what)
{
	check(error == want && rht_qnx_i2c_status(q) == 0,
	    "%s refused before the bus: %s (I2C status 0x%x)", what,
	    err_str(error), rht_qnx_i2c_status(q));
}

static void
check_refusals(struct rht_qnx *q, const struct opts *o)
{
	uint8_t buf[RHT_QNX_XFER_MAX + 1], other;
	const struct rht_bus_ops *ops = &rht_qnx_bus_ops;

	/* The other SHT4x address; nothing is sent to it. */
	other = (uint8_t)(o->addr ^ 1);
	memset(buf, 0, sizeof(buf));
	buf[0] = CMD_SERIAL;
	refused(q, ops->write(q, other, buf, 1), EINVAL,
	    "write to an address not opened");
	refused(q, ops->read(q, other, buf, ANSWER_LEN), EINVAL,
	    "read from an address not opened");
	refused(q, ops->write(q, (uint8_t)o->addr, buf, 0), EINVAL,
	    "write of no bytes");
	refused(q, ops->read(q, (uint8_t)o->addr, buf, 0), EINVAL,
	    "read of no bytes");
	refused(q, ops->write(q, (uint8_t)o->addr, buf, sizeof(buf)), EMSGSIZE,
	    "write longer than a transfer");
	refused(q, ops->read(q, (uint8_t)o->addr, buf, sizeof(buf)), EMSGSIZE,
	    "read longer than a transfer");
}

static int
cmd_events(const struct opts *o, int argc, char **argv)
{
	enum rht_qnx_event ev;
	struct rht_qnx *q;
	int error;

	(void)argv;
	if (argc != 0)
		usage();
	error = rht_qnx_wait_path(o->i2c, PATH_WAIT_MS);
	check(error == 0, "wait for %s: %s", o->i2c, err_str(error));
	error = rht_qnx_wait_path(MISSING_PATH, PATH_WAIT_MS);
	check(error == ETIMEDOUT, "wait for a path that does not exist: %s",
	    err_str(error));

	q = create();
	if (i2c_open(q, o))
		check_refusals(q, o);
	rht_qnx_destroy(q);

	q = create();
	error = rht_qnx_wait(q, QUIET_WAIT_MS, &ev);
	check(error == ETIMEDOUT, "wait with nothing sent: %s",
	    error == 0 ? "got an event" : strerror(error));
	send_and_expect(q, RHT_QNX_EV_STOP, "stop");
	send_and_expect(q, RHT_QNX_EV_CMD, "command");
	error = rht_qnx_send(q, RHT_QNX_EV_PERIOD);
	check(error == EINVAL, "send a timer's event: %s", err_str(error));
	check_period(q);
	rht_qnx_destroy(q);

	q = create();
	error = rht_qnx_tick_start(q, TIMER_MS);
	check(error == 0, "start tick timer: %s", err_str(error));
	expect_event(q, RHT_QNX_EV_TICK, "first tick");
	expect_event(q, RHT_QNX_EV_TICK, "second tick");
	error = rht_qnx_tick_start(q, TIMER_MS);
	check(error == EINVAL, "start tick timer twice: %s", err_str(error));
	rht_qnx_destroy(q);

	q = create();
	error = rht_qnx_simtick_start(q, TIMER_MS);
	check(error == 0, "start simulator timer: %s", err_str(error));
	expect_event(q, RHT_QNX_EV_SIMTICK, "first simulator tick");
	expect_event(q, RHT_QNX_EV_SIMTICK, "second simulator tick");
	rht_qnx_destroy(q);
	return (0);
}

static const struct {
	const char *name;
	int (*fn)(const struct opts *, int, char **);
	const char *args;
	const char *help;
} cmds[] = {
	{ "info", cmd_info, "", "show what the I2C driver reports" },
	{ "probe", cmd_probe, "", "read the serial number" },
	{ "measure", cmd_measure, " [high|medium|low]",
	    "measure once (default high)" },
	{ "reset", cmd_reset, "", "send a soft reset" },
	{ "heater", cmd_heater, " mW ms",
	    "one guarded heater pulse: 20, 110 or 200 mW, 100 or 1000 ms" },
	{ "busy", cmd_busy, "", "how the sensor answers while busy" },
	{ "events", cmd_events, "",
	    "the driver's timers, events and refused transfers" },
};
#define NCMDS (sizeof(cmds) / sizeof(cmds[0]))

static _Noreturn void
usage(void)
{
	char name[32];
	size_t i;

	fprintf(stderr,
	    "rht-check %s\n"
	    "usage: rht-check [options] command [arguments]\n"
	    "  -d, --i2c path   I2C device (default " DEFAULT_I2C ")\n"
	    "  -a, --addr addr  SHT4x address, 0x%02x or 0x%02x "
	    "(default 0x%02x)\n"
	    "commands:\n",
	    RHT_VERSION, SHT40_I2C_ADDR_44, SHT40_I2C_ADDR_45, DEFAULT_ADDR);
	for (i = 0; i < NCMDS; i++) {
		snprintf(name, sizeof(name), "%s%s", cmds[i].name,
		    cmds[i].args);
		fprintf(stderr, "  %-26s %s\n", name, cmds[i].help);
	}
	fprintf(stderr,
	    "The heater guard knows only the pulses of one run. Before the\n"
	    "next run, wait 10 s after a 1000 ms pulse and 1.1 s after a\n"
	    "100 ms one (heater on at most 10 %% of the time).\n");
	exit(2);
}

int
main(int argc, char **argv)
{
	static const struct option longopts[] = {
		{ "i2c", required_argument, NULL, 'd' },
		{ "addr", required_argument, NULL, 'a' },
		{ NULL, 0, NULL, 0 },
	};
	struct opts o;
	size_t i;
	int c;

	o.i2c = DEFAULT_I2C;
	o.addr = DEFAULT_ADDR;
	while ((c = getopt_long(argc, argv, OPTSTRING, longopts, NULL)) != -1) {
		switch (c) {
		case 'd':
			o.i2c = optarg;
			break;
		case 'a':
			/*
			 * The bus is shared with other devices: only the two
			 * addresses an SHT4x can have are talked to.
			 */
			o.addr = (unsigned int)number(optarg, 0, 0x7f);
			if (o.addr != SHT40_I2C_ADDR_44 &&
			    o.addr != SHT40_I2C_ADDR_45) {
				fprintf(stderr,
				    "rht-check: address 0x%02x refused: an "
				    "SHT4x is at 0x%02x or 0x%02x\n",
				    o.addr, SHT40_I2C_ADDR_44,
				    SHT40_I2C_ADDR_45);
				exit(2);
			}
			break;
		default:
			usage();
		}
	}
	if (optind >= argc)
		usage();

	setvbuf(stdout, NULL, _IOLBF, 0);
	for (i = 0; i < NCMDS; i++) {
		if (strcmp(argv[optind], cmds[i].name) == 0) {
			cmds[i].fn(&o, argc - optind - 1, argv + optind + 1);
			return (failures == 0 ? 0 : 1);
		}
	}
	usage();
}
