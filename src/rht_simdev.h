/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The simulated SHT4x as the driver's sensor, for "-b sim". The core's
 * bus operations go to a struct sht4x_sim instead of the I2C bus, the
 * simulator's clock follows the host's, and a script and control lines
 * change the air and inject faults (sim/sht4x_script.h).
 *
 * The simulator's clock is the host's clock itself, not the time since
 * start: record times and the times the core keeps for the heater are
 * then on the same scale as the period timer's due times, as with the
 * real sensor.
 *
 * Portable C99. The host provides the clock and the sleep as hooks, so
 * the host tests run this code on a clock of their own. Not
 * thread-safe: only the thread that talks to the sensor calls it, or
 * start-up before that thread exists.
 */

#ifndef RHT_SIMDEV_H
#define RHT_SIMDEV_H

#include <stddef.h>
#include <stdint.h>

#include "rht_bus.h"
#include "sht4x_script.h"
#include "sht4x_sim.h"

/* What the host provides. Each function gets arg. */
struct rht_simdev_hooks {
	uint64_t (*now_ns)(void *arg);		  /* a monotonic clock */
	void (*sleep_us)(void *arg, uint32_t us); /* waits at least us */
	void *arg;
};

struct rht_simdev {
	struct sht4x_sim sim;
	struct sim_script script; /* the -s script and the control lines */
	struct rht_simdev_hooks h;
};

/*
 * The bus operations for the core. Their argument is the struct
 * rht_simdev. now_ns() is the simulator's clock, which follows the
 * host's.
 */
extern const struct rht_bus_ops rht_simdev_bus_ops;

/*
 * Sets up the simulated sensor, powered and idle, in the default air
 * (25 degC, 50 %RH), with its clock at the host's clock and an empty
 * script.
 */
void rht_simdev_init(struct rht_simdev *sd, const struct rht_simdev_hooks *h);

/*
 * Parses a script (the format of sht4x_script.h) from the len bytes of
 * text and starts playing it now; lines due at once run here. Start-up.
 * Returns 0, or the error of sim_script_parse() (EINVAL, E2BIG) with the
 * bad line's number in *bad_line; the empty script then stays.
 */
int rht_simdev_script(struct rht_simdev *sd, const char *text, size_t len,
    size_t *bad_line);

/*
 * Adds each line of text (len bytes) as a control line, timed from now,
 * next to the script; a line due at once runs here. Blank and comment
 * lines add nothing. Returns 0, or EINVAL (not a command, or a loop) or
 * EAGAIN (SIM_SCRIPT_CONTROLS lines already wait) with that line's
 * number in *bad_line; the lines before it stay added.
 */
int rht_simdev_ctl(struct rht_simdev *sd, const char *text, size_t len,
    size_t *bad_line);

/*
 * The simulator's timer: brings its clock up to the host's and runs the
 * script and control lines that are due. Called every few milliseconds
 * by the thread that talks to the sensor.
 */
void rht_simdev_tick(struct rht_simdev *sd);

#endif /* RHT_SIMDEV_H */
