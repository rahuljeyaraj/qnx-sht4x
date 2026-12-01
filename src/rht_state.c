/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The driver's state machine; see rht_state.h.
 *
 * The rules behind the table:
 * - One failed measurement can be noise on the bus, and the next period
 *   tries again; only RHT_SM_FAILS in a row mean the sensor is gone. A
 *   record clears the count. A failed read counts like a failed command:
 *   either way no record came.
 * - A sensor that is gone may come back, or be replaced, at any time, so
 *   RECOVERY runs the whole bring-up again on every tick. The bring-up
 *   reads the serial number, which tells a swapped sensor.
 * - Each change of state is logged once. Failed tries in RECOVERY are
 *   not logged: the line that entered RECOVERY covers them.
 * - A sensor that reset by itself (a brown-out) keeps answering and
 *   holds no settings to lose, so nothing here notices it, and nothing
 *   needs to.
 */

#include <stdbool.h>
#include <stdint.h>

#include "rht_state.h"

/* A macro's value as a string literal. */
#define STR(x)	STR_(x)
#define STR_(x) #x

void
rht_sm_init(struct rht_sm *sm)
{
	sm->state = RHT_SM_INIT;
	sm->fails = 0;
	sm->recoveries = 0;
}

static unsigned int
enter_run(struct rht_sm *sm)
{
	sm->state = RHT_SM_RUN;
	sm->fails = 0;
	return (RHT_ACT_LOG);
}

/* The next bring-up comes with the next tick. */
static unsigned int
enter_recovery(struct rht_sm *sm)
{
	sm->state = RHT_SM_RECOVERY;
	sm->recoveries++;
	return (RHT_ACT_LOG);
}

unsigned int
rht_sm_event(struct rht_sm *sm, enum rht_sm_event ev)
{
	if (ev == RHT_EV_STOP) {
		sm->state = RHT_SM_INIT;
		return (0);
	}

	switch (sm->state) {
	case RHT_SM_INIT:
		if (ev == RHT_EV_START_OK)
			return (enter_run(sm));
		/* The path stays attached; readers wait for the sensor. */
		if (ev == RHT_EV_START_FAIL)
			return (enter_recovery(sm));
		return (0);
	case RHT_SM_RUN:
		switch (ev) {
		case RHT_EV_PERIOD:
			return (RHT_ACT_MEASURE);
		case RHT_EV_MEAS_OK:
			sm->fails = 0;
			return (0);
		case RHT_EV_MEAS_FAIL:
			if (++sm->fails < RHT_SM_FAILS)
				return (0);
			return (enter_recovery(sm));
		default:
			return (0);
		}
	case RHT_SM_RECOVERY:
		switch (ev) {
		case RHT_EV_TICK:
			return (RHT_ACT_START);
		case RHT_EV_START_OK:
			return (enter_run(sm));
		default:
			return (0);
		}
	}
	return (0);
}

bool
rht_sm_running(const struct rht_sm *sm)
{
	return (sm->state == RHT_SM_RUN);
}

const char *
rht_sm_state_name(enum rht_sm_state st)
{
	switch (st) {
	case RHT_SM_INIT:
		return ("INIT");
	case RHT_SM_RUN:
		return ("RUN");
	case RHT_SM_RECOVERY:
		return ("RECOVERY");
	}
	return ("?");
}

const char *
rht_sm_event_text(enum rht_sm_event ev)
{
	switch (ev) {
	case RHT_EV_START_OK:
		return ("sensor running");
	case RHT_EV_START_FAIL:
		return ("the sensor does not answer");
	case RHT_EV_PERIOD:
		return ("period");
	case RHT_EV_MEAS_OK:
		return ("measured");
	case RHT_EV_MEAS_FAIL:
		return (STR(RHT_SM_FAILS) " measurements in a row failed");
	case RHT_EV_TICK:
		return ("tick");
	case RHT_EV_STOP:
		return ("stopped");
	}
	return ("?");
}
