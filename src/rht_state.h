/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The driver's state machine, as plain decisions: given the state and an
 * event, the next state and the actions the caller carries out. The
 * thread that talks to the sensor owns the sensor, the timers and the
 * log; this file owns only the choice, so that the host tests can check
 * every transition.
 *
 *   INIT      start-up, until the first bring-up has finished
 *   RUN       the period timer drives measurements
 *   RECOVERY  the sensor does not answer: the bring-up is tried again on
 *             every tick until it works
 *
 * Plain C99 with no OS headers, so the host tests can build it. Not
 * thread-safe: one thread calls it.
 */

#ifndef RHT_STATE_H
#define RHT_STATE_H

#include <stdbool.h>
#include <stdint.h>

#include "rht.h"

/* The same numbers as RHT_STATE_*. */
enum rht_sm_state {
	RHT_SM_INIT = RHT_STATE_INIT,
	RHT_SM_RUN = RHT_STATE_RUN,
	RHT_SM_RECOVERY = RHT_STATE_RECOVERY,
};

enum rht_sm_event {
	RHT_EV_START_OK,   /* a bring-up worked */
	RHT_EV_START_FAIL, /* a bring-up failed */
	RHT_EV_PERIOD,	   /* the period timer fired */
	RHT_EV_MEAS_OK,	   /* a measurement or heater pulse gave a record */
	RHT_EV_MEAS_FAIL,  /* a measurement or heater pulse failed */
	RHT_EV_TICK,	   /* the one-second tick */
	RHT_EV_STOP,	   /* the driver stops */
};

/* Failed measurements in a row after which the sensor counts as gone. */
#define RHT_SM_FAILS 3

/*
 * Actions, carried out in this order. MEASURE and START end in an event
 * of their own, and at most one of them is returned at a time: MEASURE
 * in MEAS_OK or MEAS_FAIL, START in START_OK or START_FAIL.
 */
#define RHT_ACT_LOG	0x01 /* one line naming the change of state */
#define RHT_ACT_MEASURE 0x02 /* measure (rht_core_measure()) */
#define RHT_ACT_START	0x04 /* bring the sensor up (rht_core_start()) */

struct rht_sm {
	enum rht_sm_state state;
	unsigned int fails;  /* failed measurements in a row */
	uint32_t recoveries; /* RECOVERY entered */
};

/* Starts in INIT. */
void rht_sm_init(struct rht_sm *sm);

/*
 * Moves sm on by one event and returns the actions (RHT_ACT_*) the
 * caller must carry out. An event a state does not expect changes
 * nothing and returns 0.
 */
unsigned int rht_sm_event(struct rht_sm *sm, enum rht_sm_event ev);

/* Whether the sensor is running: RUN. */
bool rht_sm_running(const struct rht_sm *sm);

/*
 * Names for log lines: "RECOVERY", and the reason an event gives for a
 * change of state, such as "the sensor does not answer".
 */
const char *rht_sm_state_name(enum rht_sm_state st);
const char *rht_sm_event_text(enum rht_sm_event ev);

#endif /* RHT_STATE_H */
