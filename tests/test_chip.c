/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the driver's event handling (src/rht_chip.c) on the simulated
 * backend with a host clock of the test's own, records going into a
 * record ring as in the driver: start-up with and without a sensor,
 * periods skipped by their due time during a heater pulse, the heater
 * refused outside RUN and counted by the state machine, its record in
 * the ring, configuration changes and the counters.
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

void
rht_log(int level, const char *fmt, ...)
{
	va_list ap;

	(void)level;
	va_start(ap, fmt);
	vsnprintf(log_text, sizeof(log_text), fmt, ap);
	va_end(ap);
	log_lines++;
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

static void
setup_period(uint32_t period_ms)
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
	T_EQ_U32(rht_chip_init(&chip, &rht_simdev_bus_ops, &sd, SIM_ADDR, &cfg,
		     "in the simulator", &ch),
	    0);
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

	/* The first two records after the pulse are still warm. */
	T_ASSERT((store[before % RING].flags & RHT_REC_HEATED) != 0);
	T_ASSERT((store[(before + 1) % RING].flags & RHT_REC_HEATED) != 0);
	T_EQ_U32(store[(before + 2) % RING].flags & RHT_REC_HEATED, 0);
	T_EQ_U32(sd.sim.rule_violations, 0);
	T_EQ_U32(sd.sim.nacks, 0);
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

int
main(void)
{
	static const struct t_case cases[] = {
		T_CASE(test_init_checks),
		T_CASE(test_start),
		T_CASE(test_start_without_sensor),
		T_CASE(test_periods_during_heater),
		T_CASE(test_heater_outside_run),
		T_CASE(test_heater_record_in_ring),
		T_CASE(test_heater_counts_for_state),
		T_CASE(test_set_config),
		T_CASE(test_log_rate),
		T_CASE(test_stats),
	};

	return (t_main(cases, T_NCASES(cases)));
}
