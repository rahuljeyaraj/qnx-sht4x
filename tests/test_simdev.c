/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the simulated backend (src/rht_simdev.c) on a host clock of
 * the test's own: the sim clock follows the host clock and is on its
 * scale, a wait counts in full even when the host wakes early, the core
 * measures and heats through it, and scripts and control lines run when
 * they are due.
 */

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rht.h"
#include "rht_core.h"
#include "rht_log.h"
#include "rht_simdev.h"
#include "sht4x_sim.h"
#include "t.h"

#define US_NS 1000ULL
#define MS_NS 1000000ULL
#define S_NS  1000000000ULL

/* The host clock starts far from 0, as CLOCK_MONOTONIC does. */
#define HOST_START_NS (1234 * S_NS + 567891)

static struct {
	uint64_t now_ns;
	uint32_t early_us; /* sleep_us() returns this much early */
	uint32_t sleeps;
} host;

static struct rht_simdev sd;
static struct rht_core core;

void
rht_log(int level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
}

static uint64_t
host_now_ns(void *arg)
{
	(void)arg;
	return (host.now_ns);
}

static void
host_sleep_us(void *arg, uint32_t us)
{
	(void)arg;
	host.sleeps++;
	host.now_ns += (uint64_t)(us > host.early_us ? us - host.early_us : 0) *
	    US_NS;
}

static void
setup(void)
{
	static const struct rht_simdev_hooks h = {
		.now_ns = host_now_ns,
		.sleep_us = host_sleep_us,
		.arg = NULL,
	};

	memset(&host, 0, sizeof(host));
	host.now_ns = HOST_START_NS;
	rht_simdev_init(&sd, &h);
	T_EQ_U32(rht_core_init(&core, &rht_simdev_bus_ops, &sd, SIM_ADDR), 0);
}

static uint64_t
sim_ns(void)
{
	return (sim_now_ns(&sd.sim));
}

/* The sim clock is the host clock, to the microsecond below it. */
static void
test_clock_follows_host(void)
{
	setup();
	T_ASSERT(sim_ns() <= HOST_START_NS);
	T_ASSERT(HOST_START_NS - sim_ns() < US_NS);
	T_EQ_U64(rht_simdev_bus_ops.now_ns(&sd), sim_ns());

	host.now_ns += 2 * S_NS;
	T_ASSERT(
	    HOST_START_NS + 2 * S_NS - rht_simdev_bus_ops.now_ns(&sd) < US_NS);
	rht_simdev_tick(&sd);
	T_ASSERT(HOST_START_NS + 2 * S_NS - sim_ns() < US_NS);
}

/* Bring-up and a measurement through the backend, in the default air. */
static void
test_measure(void)
{
	struct rht_record rec;

	setup();
	if (!T_EQ_U32(rht_core_start(&core, &rec), 0))
		return;
	T_EQ_U32(core.serial, SIM_SERIAL_DEFAULT);
	/* One tick is 175000 / 65535 m-degC and 125000 / 65535 m-%RH. */
	T_ASSERT(rec.t_mc >= SIM_ENV_MC_DEFAULT - 3 &&
	    rec.t_mc <= SIM_ENV_MC_DEFAULT + 3);
	T_ASSERT(rec.rh_mpct >= SIM_ENV_MPCT_DEFAULT - 2 &&
	    rec.rh_mpct <= SIM_ENV_MPCT_DEFAULT + 2);
	/* The record time is on the host scale. */
	T_ASSERT(rec.t_ns > HOST_START_NS && rec.t_ns < host.now_ns);
	T_ASSERT(host.sleeps > 0);

	host.now_ns += S_NS;
	T_EQ_U32(rht_core_measure(&core, &rec), 0);
	T_ASSERT(rec.t_ns > HOST_START_NS + S_NS);
	T_EQ_U32(sd.sim.rule_violations, 0);
	T_EQ_U32(sd.sim.nacks, 0);
}

/*
 * A host that wakes early: the sim clock still moves by the full wait,
 * so the sensor is done when the core reads. Then the sim clock is
 * ahead, and stays put until the host clock catches up.
 */
static void
test_delay_counts_in_full(void)
{
	struct rht_record rec;
	uint64_t ahead;

	setup();
	host.early_us = 5000;
	if (!T_EQ_U32(rht_core_start(&core, &rec), 0))
		return;
	T_EQ_U32(rht_core_measure(&core, &rec), 0);
	T_EQ_U32(sd.sim.nacks, 0);
	T_EQ_U32(sd.sim.rule_violations, 0);
	T_ASSERT(sim_ns() > host.now_ns);

	ahead = sim_ns();
	host.now_ns += 1000;
	rht_simdev_tick(&sd);
	T_EQ_U64(sim_ns(), ahead);
	host.now_ns = ahead + 10 * MS_NS;
	rht_simdev_tick(&sd);
	T_ASSERT(sim_ns() > ahead);
}

/*
 * The heater pulse's times are on the host scale too, so a period due
 * time from the host's timer falls inside it.
 */
static void
test_heater_on_host_scale(void)
{
	struct rht_record rec;
	uint64_t t0;

	setup();
	if (!T_EQ_U32(rht_core_start(&core, &rec), 0))
		return;
	t0 = host.now_ns;
	if (!T_EQ_U32(rht_core_heater(&core, 20, 100, &rec), 0))
		return;
	T_ASSERT((rec.flags & RHT_REC_HEATED) != 0);
	T_ASSERT(core.heat_start_ns >= t0 - US_NS);
	T_ASSERT(rht_core_skip_due(&core, t0 + 50 * MS_NS));
	T_ASSERT(!rht_core_skip_due(&core, t0 + 200 * MS_NS));
	T_EQ_U32(core.stats.skipped, 1);
	T_EQ_U32(sd.sim.heater_pulses, 1);
	T_EQ_U32(sd.sim.rule_violations, 0);
}

static void
test_script(void)
{
	static const char good[] = "# air\n"
				   "0 env 30000 40000\n"
				   "1000 env 10000 20000\n";
	static const char bad[] = "0 env 1 2\n500 heat 20\n";
	size_t line;

	setup();
	line = 99;
	T_EQ_U32(rht_simdev_script(&sd, bad, sizeof(bad) - 1, &line), EINVAL);
	T_EQ_U32(line, 2);
	T_EQ_U32(sd.script.n, 0);
	T_EQ_I64(sd.sim.env_mc, SIM_ENV_MC_DEFAULT);

	T_EQ_U32(rht_simdev_script(&sd, good, sizeof(good) - 1, &line), 0);
	T_EQ_U32(sd.script.n, 2);
	T_EQ_I64(sd.sim.env_mc, 30000);
	T_EQ_I64(sd.sim.env_mpct, 40000);

	host.now_ns += 999 * MS_NS;
	rht_simdev_tick(&sd);
	T_EQ_I64(sd.sim.env_mc, 30000);
	host.now_ns += MS_NS;
	rht_simdev_tick(&sd);
	T_EQ_I64(sd.sim.env_mc, 10000);
	T_EQ_I64(sd.sim.env_mpct, 20000);
}

static void
test_ctl(void)
{
	static const char lines[] = "0 nack 1\n"
				    "\n"
				    "# unplug for a while\n"
				    "500 mute 200\n";
	static const char bad[] = "0 crc 1\n0 loop\n0 crc 2\n";
	static const char now9[] = "0 crc 1\n0 crc 2\n0 crc 3\n0 crc 4\n"
				   "0 crc 5\n0 crc 6\n0 crc 7\n0 crc 8\n"
				   "0 crc 9\n";
	static const char later9[] = "100 crc 1\n100 crc 2\n100 crc 3\n"
				     "100 crc 4\n100 crc 5\n100 crc 6\n"
				     "100 crc 7\n100 crc 8\n100 crc 9\n";
	size_t line;

	setup();
	T_EQ_U32(rht_simdev_ctl(&sd, lines, sizeof(lines) - 1, &line), 0);
	T_EQ_U32(sd.sim.nack_left, 1);
	T_ASSERT(!sd.sim.muted);
	T_EQ_U32(sd.script.nctl, 1);

	host.now_ns += 500 * MS_NS;
	rht_simdev_tick(&sd);
	T_ASSERT(sd.sim.muted);
	host.now_ns += 199 * MS_NS;
	rht_simdev_tick(&sd);
	T_ASSERT(sd.sim.muted);
	host.now_ns += MS_NS;
	rht_simdev_tick(&sd);
	T_ASSERT(!sd.sim.muted);

	/* A loop is no control line; the line before it ran. */
	setup();
	line = 0;
	T_EQ_U32(rht_simdev_ctl(&sd, bad, sizeof(bad) - 1, &line), EINVAL);
	T_EQ_U32(line, 2);
	T_EQ_U32(sd.sim.crc_left, 1);

	/*
	 * Lines due now run at once, so more of them than places for
	 * waiting lines are fine.
	 */
	setup();
	line = 0;
	T_EQ_U32(rht_simdev_ctl(&sd, "1000 nack 1\n", 12, &line), 0);
	T_EQ_U32(rht_simdev_ctl(&sd, now9, sizeof(now9) - 1, &line), 0);
	T_EQ_U32(sd.sim.crc_left, 9);
	T_EQ_U32(sd.script.nctl, 1);

	/* At most SIM_SCRIPT_CONTROLS wait at once. */
	setup();
	line = 0;
	T_EQ_U32(rht_simdev_ctl(&sd, later9, sizeof(later9) - 1, &line),
	    EAGAIN);
	T_EQ_U32(line, SIM_SCRIPT_CONTROLS + 1);
	T_EQ_U32(sd.script.nctl, SIM_SCRIPT_CONTROLS);
}

int
main(void)
{
	static const struct t_case cases[] = {
		T_CASE(test_clock_follows_host),
		T_CASE(test_measure),
		T_CASE(test_delay_counts_in_full),
		T_CASE(test_heater_on_host_scale),
		T_CASE(test_script),
		T_CASE(test_ctl),
	};

	return (t_main(cases, T_NCASES(cases)));
}
