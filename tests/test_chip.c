/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the driver's event handling (src/rht_chip.c) on the simulated
 * backend with a host clock of the test's own, records going into a
 * record ring as in the driver: start-up with and without a sensor,
 * periods skipped by their due time during a heater pulse, also when
 * one event stands for several periods, the heater refused outside RUN
 * and counted by the state machine, its record in the ring,
 * configuration changes and the counters.
 *
 * The recovery tests run the driver's events as its sensor thread gets
 * them (periods with their due times, the tick, the simulated sensor's
 * clock) and inject the simulated sensor's faults through control lines,
 * as -c does: every fault the sensor thread handles, a wrong address,
 * and a restart that finds the sensor still in a heater pulse.
 */

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rht.h"
#include "rht_chip.h"
#include "rht_log.h"
#include "rht_ring.h"
#include "rht_simdev.h"
#include "rht_state.h"
#include "sht4x_sim.h"
#include "t.h"

#define US_NS	      1000ULL
#define MS_NS	      1000000ULL
#define S_NS	      1000000000ULL

#define HOST_START_NS (500 * S_NS)
#define RING	      64

static uint64_t host_ns;
static struct rht_simdev sd;
static struct rht_chip chip;
static struct rht_record store[RING];
static struct rht_ring ring;
static struct rht_ring_reader rd;
static unsigned int records; /* calls of the record hook */
static char log_text[200];
static unsigned int log_lines;

/* The latest log lines, for tests that look further back than one. */
#define LOG_KEPT 32
static char log_kept[LOG_KEPT][200];

/* The event loop of the recovery tests: see run_for(). */
static uint32_t loop_period_ms;
static uint64_t next_period, next_tick, next_simtick;

/*
 * Bus operations around the simulated backend, for faults its control
 * lines cannot make: a sensor that does not acknowledge anything while
 * it is busy, and one that hangs in the middle of a measurement.
 */
static struct {
	bool nack_busy;	   /* refuse every transfer while busy */
	uint32_t stick_ms; /* after the next measurement command, busy */
} wrap;

void
rht_log(int level, const char *fmt, ...)
{
	va_list ap;

	(void)level;
	va_start(ap, fmt);
	vsnprintf(log_text, sizeof(log_text), fmt, ap);
	va_end(ap);
	memcpy(log_kept[log_lines % LOG_KEPT], log_text, sizeof(log_text));
	log_lines++;
}

/* Log lines since the last setup that contain text. */
static unsigned int
logged(const char *text)
{
	unsigned int i, n, first;

	n = 0;
	first = log_lines > LOG_KEPT ? log_lines - LOG_KEPT : 0;
	for (i = first; i < log_lines; i++)
		if (strstr(log_kept[i % LOG_KEPT], text) != NULL)
			n++;
	return (n);
}

static uint64_t
host_now_ns(void *arg)
{
	(void)arg;
	return (host_ns);
}

static void
host_sleep_us(void *arg, uint32_t us)
{
	(void)arg;
	host_ns += us * US_NS;
}

/* As the resource manager: append, and report the number given. */
static void
hook_record(void *arg, struct rht_record *rec)
{
	(void)arg;
	rec->seq = ring.head_seq;
	rht_ring_append(&ring, rec, 1);
	records++;
}

static void
hook_detail(void *arg, char *buf, size_t len)
{
	(void)arg;
	snprintf(buf, len, " (detail)");
}

static bool
sim_busy(void)
{
	return (sd.sim.busy_until_ns > sim_now_ns(&sd.sim));
}

static int
wrap_write(void *arg, uint8_t addr, const uint8_t *buf, size_t len)
{
	int err;

	/* Brings the sim clock up to the host's before asking. */
	(void)rht_simdev_bus_ops.now_ns(arg);
	if (wrap.nack_busy && sim_busy())
		return (EIO);
	err = rht_simdev_bus_ops.write(arg, addr, buf, len);
	if (err == 0 && wrap.stick_ms != 0 && len == 1 &&
	    buf[0] == SIM_CMD_MEASURE_HIGH) {
		sim_fault_stuck_busy(&sd.sim, wrap.stick_ms);
		wrap.stick_ms = 0;
	}
	return (err);
}

static int
wrap_read(void *arg, uint8_t addr, uint8_t *buf, size_t len)
{
	(void)rht_simdev_bus_ops.now_ns(arg);
	if (wrap.nack_busy && sim_busy())
		return (EIO);
	return (rht_simdev_bus_ops.read(arg, addr, buf, len));
}

static void
wrap_delay_us(void *arg, uint32_t us)
{
	rht_simdev_bus_ops.delay_us(arg, us);
}

static uint64_t
wrap_now_ns(void *arg)
{
	return (rht_simdev_bus_ops.now_ns(arg));
}

static const struct rht_bus_ops wrap_ops = {
	.write = wrap_write,
	.read = wrap_read,
	.delay_us = wrap_delay_us,
	.now_ns = wrap_now_ns,
};

/*
 * A new simulated sensor, ring and chip, with the chip talking through
 * ops to address addr.
 */
static void
setup_with(const struct rht_bus_ops *ops, uint8_t addr, uint32_t period_ms)
{
	static const struct rht_simdev_hooks sh = {
		.now_ns = host_now_ns,
		.sleep_us = host_sleep_us,
	};
	static const struct rht_chip_hooks ch = {
		.record = hook_record,
		.xfer_detail = hook_detail,
	};
	struct rht_config cfg = {
		.size = sizeof(cfg),
		.period_ms = period_ms,
		.precision = RHT_PREC_HIGH,
	};

	host_ns = HOST_START_NS;
	rht_simdev_init(&sd, &sh);
	memset(store, 0, sizeof(store));
	T_EQ_U32(rht_ring_init(&ring, store, RING), 0);
	rht_ring_reader_init(&ring, &rd);
	records = 0;
	log_lines = 0;
	log_text[0] = '\0';
	memset(&wrap, 0, sizeof(wrap));
	T_EQ_U32(rht_chip_init(&chip, ops, &sd, addr, &cfg, "in the simulator",
		     &ch),
	    0);
}

static void
setup_period(uint32_t period_ms)
{
	setup_with(&rht_simdev_bus_ops, SIM_ADDR, period_ms);
}

static void
setup(void)
{
	setup_period(1000);
}

/* The newest record in the ring. */
static struct rht_record
newest(void)
{
	return (store[(ring.head_seq - 1) % RING]);
}

/*
 * Starts the driver's events: the first bring-up now, then periods every
 * loop_period_ms from now, the tick every second half a second out of
 * step with them, and the simulated sensor's clock every 10 ms.
 */
static void
loop_start(void)
{
	loop_period_ms = chip.core.cfg.period_ms;
	rht_chip_start(&chip);
	next_period = host_ns + loop_period_ms * MS_NS;
	next_tick = host_ns + 500 * MS_NS;
	next_simtick = host_ns + 10 * MS_NS;
}

/*
 * Runs the driver's events for ms, as its sensor thread handles them:
 * one at a time, each period with the time it fell due. A measurement
 * moves the host clock on, so events may be handled after their time.
 */
static void
run_for(uint32_t ms)
{
	uint64_t end, next;

	end = host_ns + ms * MS_NS;
	for (;;) {
		next = next_simtick;
		if (next_period < next)
			next = next_period;
		if (next_tick < next)
			next = next_tick;
		if (next > end)
			break;
		if (host_ns < next)
			host_ns = next;
		if (next == next_simtick) {
			rht_simdev_tick(&sd);
			next_simtick += 10 * MS_NS;
		} else if (next == next_period) {
			rht_chip_period(&chip, next_period);
			next_period += loop_period_ms * MS_NS;
		} else {
			rht_chip_tick(&chip);
			next_tick += S_NS;
		}
	}
	if (host_ns < end)
		host_ns = end;
}

/* A control line for the simulated sensor, as the driver's -c file. */
static void
ctl(const char *text)
{
	size_t bad_line = 0;

	if (!T_EQ_U32(rht_simdev_ctl(&sd, text, strlen(text), &bad_line), 0))
		t_diag("line %zu of \"%s\"", bad_line, text);
}

/* The sequence numbers in the ring have no gap: each is one more. */
static bool
seq_continuous(void)
{
	uint32_t i;

	for (i = ring.head_seq > RING ? ring.head_seq - RING : 0;
	     i < ring.head_seq; i++)
		if (store[i % RING].seq != i)
			return (false);
	return (true);
}

static void
test_init_checks(void)
{
	struct rht_config bad = { sizeof(bad), 99, RHT_PREC_HIGH };
	static const struct rht_chip_hooks ch = { .record = hook_record };
	struct rht_chip c;

	setup();
	T_EQ_U32(chip.sm.state, RHT_SM_INIT);
	T_EQ_U32(chip.core.cfg.period_ms, 1000);
	T_EQ_U32(rht_chip_init(&c, &rht_simdev_bus_ops, &sd, SIM_ADDR, &bad,
		     "x", &ch),
	    EINVAL);
	bad.period_ms = 1000;
	T_EQ_U32(rht_chip_init(&c, &rht_simdev_bus_ops, &sd, 0x40, &bad, "x",
		     &ch),
	    EINVAL);
}

static void
test_start(void)
{
	struct rht_record rec;

	setup();
	rht_chip_start(&chip);
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);
	T_EQ_U32(records, 1);
	T_EQ_U32(ring.head_seq, 1);
	T_EQ_U32(log_lines, 1);
	T_ASSERT(
	    strcmp(log_text,
		"RUN: sensor running in the simulator, serial 0x0a06087a") ==
	    0);
	/* The start-up configuration is no change: no CONFIG flag. */
	rec = newest();
	T_EQ_U32(rec.flags & RHT_REC_CONFIG, 0);

	rht_chip_period(&chip, host_ns);
	T_EQ_U32(records, 2);
	T_EQ_U32(newest().seq, 1);
	T_EQ_U32(sd.sim.rule_violations, 0);
}

/*
 * No sensor at start-up: RECOVERY with one line naming the failure, no
 * record, quiet retries on each tick, then RUN once it answers.
 */
static void
test_start_without_sensor(void)
{
	int i;

	setup();
	sim_fault_mute(&sd.sim, true);
	rht_chip_start(&chip);
	T_EQ_U32(chip.sm.state, RHT_SM_RECOVERY);
	T_EQ_U32(records, 0);
	T_EQ_U32(log_lines, 1);
	if (!T_ASSERT(strstr(log_text,
			  "RECOVERY: the sensor does not answer "
			  "in the simulator: ") != NULL &&
		strstr(log_text, " (detail)") != NULL))
		t_diag("%s", log_text);

	for (i = 0; i < 3; i++) {
		host_ns += S_NS;
		rht_chip_period(&chip, host_ns);
		rht_chip_tick(&chip);
	}
	T_EQ_U32(chip.sm.state, RHT_SM_RECOVERY);
	T_EQ_U32(log_lines, 1);
	T_EQ_U32(records, 0);

	sim_fault_mute(&sd.sim, false);
	host_ns += S_NS;
	rht_chip_tick(&chip);
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);
	T_EQ_U32(records, 1);
	T_EQ_U32(log_lines, 2);
	T_ASSERT(strstr(log_text, "RUN: sensor running") != NULL);
	T_EQ_U32(sd.sim.rule_violations, 0);
}

/*
 * The periods are due at t0 + k x period, as from the platform's period
 * timer. The test feeds one period event per period, each with the time
 * its period fell due, some of them only after a 1 s heater pulse is
 * over and later than they fell due. The event handling decides by the
 * due time, not by when the event is handled: periods that fell due
 * while the pulse ran are skipped and counted, the rest measure.
 */
static void
test_periods_during_heater(void)
{
	struct rht_record rec;
	struct rht_stats st;
	uint64_t t0, due, end;
	unsigned int k, last, skipped, measured, before;

	setup_period(100);
	rht_chip_start(&chip);
	t0 = host_ns;
	for (k = 1; k <= 3; k++) {
		host_ns = t0 + k * 100 * MS_NS;
		rht_chip_period(&chip, host_ns);
	}
	T_EQ_U32(records, 4);

	/* The pulse starts between two periods. */
	host_ns = t0 + 350 * MS_NS;
	if (!T_EQ_U32(rht_chip_heater(&chip, 200, 1000, &rec), 0))
		return;
	end = chip.core.heat_end_ns;
	T_ASSERT(host_ns > t0 + 1400 * MS_NS);
	T_EQ_U32(chip.core.stats.skipped, 0);

	/*
	 * 300 ms after the pulse, one event for each period from 400 ms to
	 * 1700 ms, each with its due time.
	 */
	host_ns += 300 * MS_NS;
	last = (unsigned int)((host_ns - t0) / (100 * MS_NS));
	T_EQ_U32(last, 17);
	before = records;
	skipped = measured = 0;
	for (k = 4; k <= last; k++) {
		due = t0 + k * 100 * MS_NS;
		if (due < end)
			skipped++;
		else
			measured++;
		rht_chip_period(&chip, due);
	}
	/* 400 ms to 1400 ms fall in [350 ms, 350 ms + 1.1 s + 8.3 ms). */
	T_EQ_U32(skipped, 11);
	T_EQ_U32(measured, 3);
	T_EQ_U32(chip.core.stats.skipped, 11);
	T_EQ_U32(records, before + 3);
	rht_chip_stats(&chip, &st);
	T_EQ_U32(st.skipped, 11);

	/* The records soon after the pulse are still warm. */
	T_ASSERT((store[before % RING].flags & RHT_REC_HEATED) != 0);
	T_ASSERT((store[(before + 1) % RING].flags & RHT_REC_HEATED) != 0);
	T_ASSERT((store[(before + 2) % RING].flags & RHT_REC_HEATED) != 0);
	T_EQ_U32(sd.sim.rule_violations, 0);
	T_EQ_U32(sd.sim.nacks, 0);
}

/*
 * Starts the sensor at a 100 ms period, measures at 300 and 400 ms with
 * events that stand for more periods than have passed, runs a 200 mW
 * 1 s pulse from 450 ms, then hands in one event for n periods, the
 * latest due at due_ms. Returns the records made by that last event.
 */
static unsigned int
overrun_after_pulse(uint64_t due_ms, uint64_t n)
{
	struct rht_record rec;
	uint64_t t0;
	unsigned int before;

	setup_period(100);
	rht_chip_start(&chip);
	t0 = host_ns;

	/* No pulse yet: one measurement each, nothing skipped. */
	host_ns = t0 + 300 * MS_NS;
	before = records;
	rht_chip_periods(&chip, host_ns, 3);
	host_ns = t0 + 400 * MS_NS;
	rht_chip_periods(&chip, host_ns, UINT64_MAX);
	T_EQ_U32(records, before + 2);
	T_EQ_U32(chip.core.stats.skipped, 0);

	/* The pulse lasts from 450 ms to 450 ms + 1.1 s + 8.3 ms. */
	host_ns = t0 + 450 * MS_NS;
	if (!T_EQ_U32(rht_chip_heater(&chip, 200, 1000, &rec), 0))
		return (0);
	T_EQ_U64(chip.core.heat_start_ns, t0 + 450 * MS_NS);
	T_EQ_U64(chip.core.heat_end_ns, t0 + 1558300 * US_NS);

	host_ns += 300 * MS_NS;
	before = records;
	rht_chip_periods(&chip, t0 + due_ms * MS_NS, n);
	T_EQ_U32(sd.sim.rule_violations, 0);
	T_EQ_U32(sd.sim.nacks, 0);
	return (records - before);
}

/*
 * The pulse of test_periods_during_heater, with the periods after it
 * counted by the timer as overruns: one event stands for several
 * periods. Those inside the pulse are skipped and counted, and one
 * measurement stands for the rest.
 */
static void
test_periods_overrun(void)
{
	/* 500 ms to 1800 ms: 500 to 1500 ms fall inside the pulse. */
	T_EQ_U32(overrun_after_pulse(1800, 14), 1);
	T_EQ_U32(chip.core.stats.skipped, 11);
	T_EQ_U32(newest().flags & RHT_REC_HEATED, RHT_REC_HEATED);

	/* More periods than have passed: the same, the loop ends early. */
	T_EQ_U32(overrun_after_pulse(1800, UINT64_MAX), 1);
	T_EQ_U32(chip.core.stats.skipped, 11);

	/* Only the latest period: rht_chip_period(). */
	T_EQ_U32(overrun_after_pulse(1800, 1), 1);
	T_EQ_U32(chip.core.stats.skipped, 0);

	/* The latest period inside the pulse is skipped too. */
	T_EQ_U32(overrun_after_pulse(1500, 3), 0);
	T_EQ_U32(chip.core.stats.skipped, 3);
}

/* The heater only while the sensor runs: not in INIT, not in RECOVERY. */
static void
test_heater_outside_run(void)
{
	struct rht_record rec;

	setup();
	T_EQ_U32(rht_chip_heater(&chip, 20, 100, &rec), EAGAIN);

	sim_fault_mute(&sd.sim, true);
	rht_chip_start(&chip);
	T_EQ_U32(chip.sm.state, RHT_SM_RECOVERY);
	sim_fault_mute(&sd.sim, false);
	T_EQ_U32(rht_chip_heater(&chip, 20, 100, &rec), EAGAIN);
	T_EQ_U32(sd.sim.heater_pulses, 0);
	T_EQ_U32(chip.core.stats.heater_pulses, 0);
	T_EQ_U32(records, 0);
	T_EQ_U32(sd.sim.commands, 0);
}

/*
 * The heater record goes to the ring like any other, with the flags
 * waiting for the next record (here CONFIG), and the caller gets the
 * same record with its number.
 */
static void
test_heater_record_in_ring(void)
{
	struct rht_config cfg = { sizeof(cfg), 2000, RHT_PREC_LOW };
	struct rht_record rec, got[2];
	uint32_t lost;

	setup();
	rht_chip_start(&chip);
	rht_ring_flush(&ring, &rd);
	T_EQ_U32(rht_chip_set_config(&chip, &cfg), 0);
	T_ASSERT(strstr(log_text, "every 2000 ms, low precision") != NULL);
	if (!T_EQ_U32(rht_chip_heater(&chip, 20, 100, &rec), 0))
		return;
	T_ASSERT(strcmp(log_text, "heater pulse: 20 mW, 100 ms") == 0);
	T_EQ_U32(rec.flags & (RHT_REC_HEATED | RHT_REC_CONFIG),
	    RHT_REC_HEATED | RHT_REC_CONFIG);
	T_EQ_U32(rec.precision, RHT_PREC_HIGH);
	T_EQ_U32(rht_ring_read(&ring, &rd, got, 2, &lost), 1);
	T_EQ_U32(got[0].seq, rec.seq);
	T_EQ_U32(got[0].seq, 1);
	T_EQ_U32(got[0].flags, rec.flags);
	T_EQ_U64(got[0].t_ns, rec.t_ns);
	T_EQ_I64(got[0].t_mc, rec.t_mc);

	/* The next periodic record has the new precision and no CONFIG. */
	host_ns += 2 * S_NS;
	rht_chip_period(&chip, host_ns);
	T_EQ_U32(newest().precision, RHT_PREC_LOW);
	T_EQ_U32(newest().flags & RHT_REC_CONFIG, 0);
}

/*
 * A heater pulse that reached the bus counts like a measurement: a
 * failed one is the third failure in a row and leads to RECOVERY, a
 * good one ends a run of failures. A pulse refused before the bus
 * counts for nothing.
 */
static void
test_heater_counts_for_state(void)
{
	struct rht_record rec;
	int i;

	setup();
	rht_chip_start(&chip);
	sim_fault_mute(&sd.sim, true);
	for (i = 0; i < 2; i++) {
		host_ns += S_NS;
		rht_chip_period(&chip, host_ns);
	}
	T_EQ_U32(chip.sm.fails, 2);
	T_EQ_U32(rht_chip_heater(&chip, 20, 100, &rec), EIO);
	T_EQ_U32(chip.sm.state, RHT_SM_RECOVERY);
	T_EQ_U32(chip.sm.recoveries, 1);
	T_ASSERT(strstr(log_text, "RECOVERY: 3 measurements in a row failed") !=
	    NULL);
	T_EQ_U32(records, 1);

	/* A good pulse after two failures: the count starts again. */
	setup();
	rht_chip_start(&chip);
	sim_fault_nack(&sd.sim, 2);
	for (i = 0; i < 2; i++) {
		host_ns += S_NS;
		rht_chip_period(&chip, host_ns);
	}
	T_EQ_U32(chip.sm.fails, 2);
	if (!T_EQ_U32(rht_chip_heater(&chip, 20, 100, &rec), 0))
		return;
	T_EQ_U32(chip.sm.fails, 0);

	/*
	 * Refused by the guard, well inside the 9 x 118.3 ms pause after the
	 * pulse: two failures stay two, not three, not 0.
	 */
	sim_fault_nack(&sd.sim, 2);
	for (i = 0; i < 2; i++) {
		host_ns += 100 * MS_NS;
		rht_chip_period(&chip, host_ns);
	}
	T_EQ_U32(chip.sm.fails, 2);
	T_EQ_U32(rht_chip_heater(&chip, 20, 100, &rec), EAGAIN);
	T_EQ_U32(chip.sm.fails, 2);
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);
	T_EQ_U32(rht_chip_heater(&chip, 30, 100, &rec), EINVAL);
	T_EQ_U32(chip.sm.fails, 2);
	T_EQ_U32(sd.sim.heater_pulses, 1);
	T_EQ_U32(sd.sim.rule_violations, 0);
}

static void
test_set_config(void)
{
	struct rht_config bad[] = {
		{ sizeof(bad[0]), 99, RHT_PREC_HIGH },
		{ sizeof(bad[0]), 3600001, RHT_PREC_HIGH },
		{ sizeof(bad[0]), 1000, 3 },
	};
	struct rht_config good = { sizeof(good), 200, RHT_PREC_MEDIUM };
	size_t i;

	setup();
	rht_chip_start(&chip);
	for (i = 0; i < T_NCASES(bad); i++)
		T_EQ_U32(rht_chip_set_config(&chip, &bad[i]), EINVAL);
	T_EQ_U32(chip.core.cfg.period_ms, 1000);
	T_EQ_U32(rht_chip_set_config(&chip, &good), 0);
	T_EQ_U32(chip.core.cfg.period_ms, 200);
	host_ns += 200 * MS_NS;
	rht_chip_period(&chip, host_ns);
	T_EQ_U32(newest().flags & RHT_REC_CONFIG, RHT_REC_CONFIG);
	T_EQ_U32(newest().precision, RHT_PREC_MEDIUM);
}

/* The period_start hook: what it was asked, and what it answers. */
static struct {
	unsigned int calls;
	uint32_t period_ms;
	int error;
} timer;

static int
hook_period_start(void *arg, uint32_t period_ms)
{
	(void)arg;
	timer.calls++;
	timer.period_ms = period_ms;
	return (timer.error);
}

/*
 * SET_CONFIG with a new period starts the timer first, and a timer that
 * cannot be started leaves everything as it was. A new precision alone
 * leaves the timer alone.
 */
static void
test_set_config_timer(void)
{
	struct rht_config bad = { sizeof(bad), 99, RHT_PREC_LOW };
	struct rht_config prec = { sizeof(prec), 1000, RHT_PREC_LOW };
	struct rht_config period = { sizeof(period), 200, RHT_PREC_MEDIUM };
	struct rht_record rec;

	setup();
	chip.h.period_start = hook_period_start;
	memset(&timer, 0, sizeof(timer));
	rht_chip_start(&chip);

	/* Bad values: refused before the timer. */
	T_EQ_U32(rht_chip_set_config(&chip, &bad), EINVAL);
	T_EQ_U32(timer.calls, 0);

	/* The timer cannot be started: nothing changes. */
	timer.error = EAGAIN;
	T_EQ_U32(rht_chip_set_config(&chip, &period), EAGAIN);
	T_EQ_U32(timer.calls, 1);
	T_EQ_U32(timer.period_ms, 200);
	T_EQ_U32(chip.core.cfg.period_ms, 1000);
	T_EQ_U32(chip.core.cfg.precision, RHT_PREC_HIGH);
	T_EQ_U32(logged("period timer: "), 1);
	T_EQ_U32(logged("; not changed"), 1);
	T_EQ_U32(logged("configuration changed"), 0);
	host_ns += 1000 * MS_NS;
	rht_chip_period(&chip, host_ns);
	rec = newest();
	T_EQ_U32(rec.flags & RHT_REC_CONFIG, 0);
	T_EQ_U32(rec.precision, RHT_PREC_HIGH);

	/* The timer starts: the new period and precision apply. */
	timer.error = 0;
	T_EQ_U32(rht_chip_set_config(&chip, &period), 0);
	T_EQ_U32(timer.calls, 2);
	T_EQ_U32(timer.period_ms, 200);
	T_EQ_U32(chip.core.cfg.period_ms, 200);
	T_EQ_U32(chip.core.cfg.precision, RHT_PREC_MEDIUM);

	/* The same period with a new precision: no new timer. */
	prec.period_ms = 200;
	T_EQ_U32(rht_chip_set_config(&chip, &prec), 0);
	T_EQ_U32(timer.calls, 2);
	T_EQ_U32(chip.core.cfg.precision, RHT_PREC_LOW);
	host_ns += 200 * MS_NS;
	rht_chip_period(&chip, host_ns);
	rec = newest();
	T_EQ_U32(rec.flags & RHT_REC_CONFIG, RHT_REC_CONFIG);
	T_EQ_U32(rec.precision, RHT_PREC_LOW);
}

/* A fault cannot flood the log: at most 5 lines a second of a kind. */
static void
test_log_rate(void)
{
	int i;

	setup();
	rht_chip_start(&chip);
	log_lines = 0;
	/* Every other measurement fails (two bad CRCs), well within 1 s. */
	for (i = 0; i < 10; i++) {
		sim_fault_crc(&sd.sim, 2);
		rht_chip_period(&chip, host_ns);
		rht_chip_period(&chip, host_ns);
	}
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);
	T_EQ_U32(chip.core.stats.crc_errors, 20);
	T_EQ_U32(log_lines, RHT_CHIP_LOG_BURST);
	T_ASSERT(strcmp(log_text, "measurement failed: bad CRC") == 0);

	/* A bus error is another kind: its line gets through. */
	sim_fault_nack(&sd.sim, 1);
	rht_chip_period(&chip, host_ns);
	T_EQ_U32(log_lines, RHT_CHIP_LOG_BURST + 1);
	T_ASSERT(strstr(log_text, "measurement failed: ") != NULL &&
	    strstr(log_text, " at the write (detail)") != NULL);

	/* A second later, CRC lines get through again. */
	host_ns += S_NS;
	sim_fault_crc(&sd.sim, 2);
	rht_chip_period(&chip, host_ns);
	T_EQ_U32(log_lines, RHT_CHIP_LOG_BURST + 2);
	T_ASSERT(strcmp(log_text, "measurement failed: bad CRC") == 0);
}

static void
test_stats(void)
{
	struct rht_record rec;
	struct rht_stats st;

	setup();
	rht_chip_start(&chip);
	sim_fault_crc(&sd.sim, 1);
	host_ns += S_NS;
	rht_chip_period(&chip, host_ns);
	T_EQ_U32(rht_chip_heater(&chip, 110, 100, &rec), 0);
	rht_chip_stats(&chip, &st);
	T_EQ_U32(st.size, sizeof(st));
	T_EQ_U32(st.state, RHT_STATE_RUN);
	T_EQ_U64(st.records, 0);
	T_EQ_U32(st.crc_errors, 1);
	T_EQ_U32(st.i2c_errors, 0);
	T_EQ_U32(st.heater_pulses, 1);
	T_EQ_U64(st.heater_ms, 100);
	T_EQ_U32(st.recoveries, 0);

	rht_chip_stop(&chip);
	rht_chip_stats(&chip, &st);
	T_EQ_U32(st.state, RHT_STATE_INIT);
}

/*
 * Commands the sensor does not acknowledge: two in a row change nothing;
 * three take the driver to RECOVERY with one line, and the next tick
 * brings it back to RUN with RESTART on the first record.
 */
static void
test_recover_nack(void)
{
	struct rht_stats st;
	unsigned int before;

	setup();
	loop_start();
	run_for(2000);
	T_EQ_U32(records, 3);
	log_lines = 0;

	ctl("0 nack 2\n");
	run_for(3000);
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);
	T_EQ_U32(chip.core.stats.i2c_errors, 2);
	T_EQ_U32(records, 4);
	T_EQ_U32(logged("measurement failed: "), 2);
	T_EQ_U32(logged(" at the write (detail)"), 2);
	T_EQ_U32(newest().flags & RHT_REC_RESTART, 0);

	log_lines = 0;
	before = records;
	ctl("0 nack 3\n");
	run_for(3000);
	T_EQ_U32(chip.sm.state, RHT_SM_RECOVERY);
	T_EQ_U32(chip.sm.recoveries, 1);
	T_EQ_U32(records, before);
	T_EQ_U32(chip.core.stats.i2c_errors, 5);
	T_EQ_U32(logged("RECOVERY: 3 measurements in a row failed in the "
			"simulator: "),
	    1);
	/* The next tick, before the next period. */
	run_for(600);
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);
	T_EQ_U32(logged("RUN: sensor running in the simulator, serial "
			"0x0a06087a"),
	    1);
	T_EQ_U32(records, before + 1);
	T_EQ_U32(newest().flags, RHT_REC_RESTART);
	run_for(2000);
	T_EQ_U32(newest().flags, 0);
	rht_chip_stats(&chip, &st);
	T_EQ_U32(st.state, RHT_STATE_RUN);
	T_EQ_U32(st.recoveries, 1);
	T_EQ_U32(st.sensor_changes, 0);
	T_ASSERT(seq_continuous());
	T_EQ_U32(sd.sim.rule_violations, 0);
}

/*
 * The sensor unplugged for 5 s: three failed measurements, one line for
 * the outage however long it lasts, and RUN once it is back.
 */
static void
test_recover_mute(void)
{
	unsigned int before;

	setup();
	loop_start();
	run_for(1500);
	log_lines = 0;
	before = records;
	ctl("0 mute 5000\n");
	run_for(4500);
	T_EQ_U32(chip.sm.state, RHT_SM_RECOVERY);
	T_EQ_U32(records, before);
	T_EQ_U32(logged("measurement failed: "), 3);
	T_EQ_U32(logged("RECOVERY: "), 1);
	T_EQ_U32(log_lines, 4);

	run_for(2000);
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);
	T_EQ_U32(chip.sm.recoveries, 1);
	T_EQ_U32(logged("RUN: sensor running"), 1);
	T_EQ_U32(log_lines, 5);
	T_ASSERT(records > before);
	T_EQ_U32(store[before % RING].flags, RHT_REC_RESTART);
	/* The tries in RECOVERY count their failed transfers. */
	T_ASSERT(chip.core.stats.i2c_errors > 3);
	T_ASSERT(seq_continuous());
	T_EQ_U32(sd.sim.rule_violations, 0);
}

/*
 * A bad CRC is measured again at once: one bad answer loses no record
 * and logs nothing. Five bad answers fail two measurements in a row,
 * which RUN takes; six fail three and lead to RECOVERY.
 */
static void
test_recover_crc(void)
{
	unsigned int before;

	setup();
	loop_start();
	run_for(1500);
	log_lines = 0;
	before = records;
	ctl("0 crc 1\n");
	run_for(3000);
	T_EQ_U32(chip.core.stats.crc_errors, 1);
	T_EQ_U32(records, before + 3);
	T_EQ_U32(log_lines, 0);
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);

	before = records;
	ctl("0 crc 5\n");
	run_for(3000);
	T_EQ_U32(chip.core.stats.crc_errors, 6);
	T_EQ_U32(records, before + 1);
	T_EQ_U32(logged("measurement failed: bad CRC"), 2);
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);
	T_EQ_U32(chip.sm.fails, 0);
	T_EQ_U32(chip.sm.recoveries, 0);

	before = records;
	ctl("0 crc 6\n");
	run_for(2600);
	T_EQ_U32(chip.core.stats.crc_errors, 12);
	T_EQ_U32(chip.sm.state, RHT_SM_RECOVERY);
	/* The next tick, before the next period. */
	run_for(500);
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);
	T_EQ_U32(records, before + 1);
	T_EQ_U32(newest().flags, RHT_REC_RESTART);
	T_EQ_U32(chip.core.stats.i2c_errors, 0);
	T_ASSERT(seq_continuous());
	T_EQ_U32(sd.sim.rule_violations, 0);
}

/*
 * Another sensor in place of the first. The serial number is read at
 * each bring-up, so a swap shows once the outage of unplugging has taken
 * the driver through RECOVERY: sensor_changes, a log line, RESTART and
 * the new serial number. A power loss alone (a brown-out) leaves nothing
 * to see: the sensor keeps no settings and answers again at once.
 */
static void
test_recover_swap(void)
{
	struct rht_stats st;
	unsigned int before;

	setup();
	loop_start();
	run_for(1500);
	before = records;
	log_lines = 0;
	ctl("0 power\n");
	run_for(3000);
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);
	T_EQ_U32(records, before + 3);
	T_EQ_U32(log_lines, 0);
	T_EQ_U32(chip.core.stats.i2c_errors, 0);
	T_EQ_U32(newest().flags, 0);

	before = records;
	ctl("0 mute 3500\n0 swap 0x12345678\n");
	run_for(6000);
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);
	T_EQ_U32(chip.sm.recoveries, 1);
	T_EQ_U32(chip.core.serial, 0x12345678);
	T_EQ_U32(logged("sensor changed: serial 0x12345678, was 0x0a06087a"),
	    1);
	T_EQ_U32(logged("RUN: sensor running in the simulator, serial "
			"0x12345678"),
	    1);
	T_EQ_U32(store[before % RING].flags, RHT_REC_RESTART);
	rht_chip_stats(&chip, &st);
	T_EQ_U32(st.sensor_changes, 1);
	T_EQ_U32(sd.sim.rule_violations, 0);
}

/*
 * A sensor that stays busy. While it is, its answer is not ready and it
 * takes no command (SHT4x datasheet, section 4.1), and the driver cannot
 * tell that from a sensor that is gone except by trying: the simulated
 * sensor counts each command sent meanwhile as a broken rule. The soft
 * reset of the bring-up stops what the sensor was doing (section 4.8).
 */
static void
test_recover_busy(void)
{
	unsigned int before;

	/* Stuck in the middle of a measurement: the read is refused. */
	setup_with(&wrap_ops, SIM_ADDR, 1000);
	loop_start();
	run_for(1500);
	before = records;
	log_lines = 0;
	wrap.stick_ms = 500;
	run_for(2000);
	T_EQ_U32(chip.core.stats.i2c_errors, 1);
	T_EQ_U32(logged(" at the read (detail)"), 1);
	T_EQ_U32(records, before + 1);
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);
	T_EQ_U32(sd.sim.rule_violations, 0);

	/*
	 * Busy for 2 s at a 200 ms period: three refused commands, RECOVERY,
	 * and the bring-up at the next tick ends it.
	 */
	setup_period(200);
	loop_start();
	run_for(1100);
	before = records;
	ctl("0 busy 2000\n");
	run_for(700);
	T_EQ_U32(chip.sm.state, RHT_SM_RECOVERY);
	T_EQ_U32(chip.core.stats.i2c_errors, 3);
	T_EQ_U32(logged(" at the write (detail)"), 4);
	T_EQ_U32(sd.sim.rule_violations, 3);
	run_for(1000);
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);
	T_EQ_U32(store[before % RING].flags, RHT_REC_RESTART);
	T_EQ_U32(sd.sim.rule_violations, 3);
	T_EQ_U32(chip.sm.recoveries, 1);
}

/*
 * The wrong address: nothing answers, so the path stays and the driver
 * stays in RECOVERY with one line, trying again on every tick; each try
 * counts its soft reset and serial number command.
 */
static void
test_wrong_address(void)
{
	setup_with(&rht_simdev_bus_ops, 0x45, 1000);
	loop_start();
	T_EQ_U32(chip.sm.state, RHT_SM_RECOVERY);
	T_EQ_U32(chip.core.stats.i2c_errors, 2);
	run_for(5000);
	T_EQ_U32(chip.sm.state, RHT_SM_RECOVERY);
	T_EQ_U32(log_lines, 1);
	T_ASSERT(strstr(log_text,
		     "RECOVERY: the sensor does not answer in the "
		     "simulator: ") != NULL);
	T_EQ_U32(chip.core.stats.i2c_errors, 2 + 2 * 5);
	T_EQ_U32(records, 0);
	T_EQ_U32(sd.sim.commands, 0);
	T_EQ_U32(sd.sim.rule_violations, 0);
}

/*
 * The driver was killed during a 1 s heater pulse and starts again at
 * once, so its first bring-up finds the sensor still heating. The
 * bring-up starts with a soft reset, which stops a running command
 * (SHT4x datasheet, section 4.8). Whether the sensor acknowledges a soft
 * reset while it is busy is not known; the simulated sensor does. Either
 * way the driver gets to RUN: at once if the reset is taken, else on the
 * first tick after the pulse.
 */
static void
test_restart_during_heater(void)
{
	const uint8_t heat = SIM_CMD_HEAT_20MW_1S;

	/* The reset is taken and stops the pulse. */
	setup();
	T_EQ_U32(sim_write(&sd.sim, SIM_ADDR, &heat, 1), 0);
	host_ns += 300 * MS_NS;
	loop_start();
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);
	T_EQ_U32(chip.core.stats.i2c_errors, 0);
	T_EQ_U32(records, 1);
	T_EQ_U32(sd.sim.rule_violations, 0);

	/* The reset is refused like everything else while busy. */
	setup_with(&wrap_ops, SIM_ADDR, 1000);
	wrap.nack_busy = true;
	T_EQ_U32(sim_write(&sd.sim, SIM_ADDR, &heat, 1), 0);
	host_ns += 300 * MS_NS;
	loop_start();
	T_EQ_U32(chip.sm.state, RHT_SM_RECOVERY);
	T_EQ_U32(chip.core.stats.i2c_errors, 2);
	T_EQ_U32(log_lines, 1);
	/* The first tick comes while the pulse still runs. */
	run_for(600);
	T_EQ_U32(chip.sm.state, RHT_SM_RECOVERY);
	T_EQ_U32(chip.core.stats.i2c_errors, 4);
	run_for(1000);
	T_EQ_U32(chip.sm.state, RHT_SM_RUN);
	T_EQ_U32(log_lines, 2);
	T_EQ_U32(records, 1);
	T_EQ_U32(sd.sim.rule_violations, 0);
}

int
main(void)
{
	static const struct t_case cases[] = {
		T_CASE(test_init_checks),
		T_CASE(test_start),
		T_CASE(test_start_without_sensor),
		T_CASE(test_periods_during_heater),
		T_CASE(test_periods_overrun),
		T_CASE(test_heater_outside_run),
		T_CASE(test_heater_record_in_ring),
		T_CASE(test_heater_counts_for_state),
		T_CASE(test_set_config),
		T_CASE(test_set_config_timer),
		T_CASE(test_log_rate),
		T_CASE(test_stats),
		T_CASE(test_recover_nack),
		T_CASE(test_recover_mute),
		T_CASE(test_recover_crc),
		T_CASE(test_recover_swap),
		T_CASE(test_recover_busy),
		T_CASE(test_wrong_address),
		T_CASE(test_restart_during_heater),
	};

	return (t_main(cases, T_NCASES(cases)));
}
