/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The simulated SHT4x behind the core's bus operations. See
 * rht_simdev.h.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "rht_bus.h"
#include "rht_simdev.h"
#include "sht4x_script.h"
#include "sht4x_sim.h"

#define NS_PER_US 1000ULL

static int simdev_write(void *arg, uint8_t addr, const uint8_t *buf,
    size_t len);
static int simdev_read(void *arg, uint8_t addr, uint8_t *buf, size_t len);
static void simdev_delay_us(void *arg, uint32_t us);
static uint64_t simdev_now_ns(void *arg);

const struct rht_bus_ops rht_simdev_bus_ops = {
	.write = simdev_write,
	.read = simdev_read,
	.delay_us = simdev_delay_us,
	.now_ns = simdev_now_ns,
};

/*
 * Moves the sim clock up to the host clock, in whole microseconds. The
 * sim clock never goes back: after a wait it may be ahead, and then
 * stays put until the host clock catches up.
 */
static void
sync_clock(struct rht_simdev *sd)
{
	uint64_t now, t;

	now = sd->h.now_ns(sd->h.arg);
	t = sim_now_ns(&sd->sim);
	if (now > t)
		sim_advance_us(&sd->sim, (now - t) / NS_PER_US);
}

void
rht_simdev_init(struct rht_simdev *sd, const struct rht_simdev_hooks *h)
{
	size_t bad_line;

	memset(sd, 0, sizeof(*sd));
	sd->h = *h;
	sim_init(&sd->sim);
	sync_clock(sd);
	/* An empty script, to which control lines can be added. */
	(void)sim_script_parse(&sd->script, "", 0, &bad_line);
	sim_script_start(&sd->script, &sd->sim);
}

int
rht_simdev_script(struct rht_simdev *sd, const char *text, size_t len,
    size_t *bad_line)
{
	struct sim_script sc;
	int error;

	if ((error = sim_script_parse(&sc, text, len, bad_line)) != 0)
		return (error);
	sync_clock(sd);
	sd->script = sc;
	sim_script_start(&sd->script, &sd->sim);
	(void)sim_script_run(&sd->script, &sd->sim);
	return (0);
}

int
rht_simdev_ctl(struct rht_simdev *sd, const char *text, size_t len,
    size_t *bad_line)
{
	const char *p, *end, *eol;
	size_t lineno;
	int error;

	sync_clock(sd);
	p = text;
	end = text + len;
	lineno = 0;
	error = 0;
	while (p < end) {
		lineno++;
		eol = memchr(p, '\n', (size_t)(end - p));
		if (eol == NULL)
			eol = end;
		error = sim_script_control(&sd->script, &sd->sim, p,
		    (size_t)(eol - p));
		if (error != 0) {
			*bad_line = lineno;
			break;
		}
		/* A line due now runs at once and frees its place. */
		(void)sim_script_run(&sd->script, &sd->sim);
		p = eol < end ? eol + 1 : end;
	}
	return (error);
}

void
rht_simdev_tick(struct rht_simdev *sd)
{
	sync_clock(sd);
	(void)sim_script_run(&sd->script, &sd->sim);
}

static int
simdev_write(void *arg, uint8_t addr, const uint8_t *buf, size_t len)
{
	struct rht_simdev *sd = arg;

	sync_clock(sd);
	return (sim_write(&sd->sim, addr, buf, len));
}

static int
simdev_read(void *arg, uint8_t addr, uint8_t *buf, size_t len)
{
	struct rht_simdev *sd = arg;

	sync_clock(sd);
	return (sim_read(&sd->sim, addr, buf, len));
}

/*
 * Waits on the host clock, then makes sure the sim clock moved at least
 * us, so a wait the core makes counts in full against the times the
 * simulator checks (busy times, the heater duty), even if the host woke
 * early.
 */
static void
simdev_delay_us(void *arg, uint32_t us)
{
	struct rht_simdev *sd = arg;
	uint64_t want;

	want = sim_now_ns(&sd->sim) + us * NS_PER_US;
	sd->h.sleep_us(sd->h.arg, us);
	sync_clock(sd);
	if (sim_now_ns(&sd->sim) < want)
		sim_advance_us(&sd->sim,
		    (want - sim_now_ns(&sd->sim) + NS_PER_US - 1) / NS_PER_US);
}

static uint64_t
simdev_now_ns(void *arg)
{
	struct rht_simdev *sd = arg;

	sync_clock(sd);
	return (sim_now_ns(&sd->sim));
}
