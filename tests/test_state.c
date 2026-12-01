/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the state machine (src/rht_state.c): every state with every
 * event, the count of failed measurements, RECOVERY and the way back,
 * and the names for the log.
 */

#include <string.h>

#include "rht.h"
#include "rht_state.h"
#include "t.h"

#define NO_CHANGE 0xff /* the state stays as it was */

/* Puts sm in state st by the events that lead there. */
static void
go(struct rht_sm *sm, enum rht_sm_state st)
{
	rht_sm_init(sm);
	if (st == RHT_SM_RUN)
		rht_sm_event(sm, RHT_EV_START_OK);
	else if (st == RHT_SM_RECOVERY)
		rht_sm_event(sm, RHT_EV_START_FAIL);
	T_EQ_U32(sm->state, st);
	sm->recoveries = 0;
}

/* One event in one state: the next state, the actions, recoveries. */
static void
test_table(void)
{
	static const struct {
		enum rht_sm_state from;
		enum rht_sm_event ev;
		unsigned int to; /* enum rht_sm_state or NO_CHANGE */
		unsigned int act;
		uint32_t recoveries;
	} row[] = {
		/* INIT: the first bring-up decides. */
		{ RHT_SM_INIT, RHT_EV_START_OK, RHT_SM_RUN, RHT_ACT_LOG, 0 },
		{ RHT_SM_INIT, RHT_EV_START_FAIL, RHT_SM_RECOVERY, RHT_ACT_LOG,
		    1 },
		{ RHT_SM_INIT, RHT_EV_PERIOD, NO_CHANGE, 0, 0 },
		{ RHT_SM_INIT, RHT_EV_MEAS_OK, NO_CHANGE, 0, 0 },
		{ RHT_SM_INIT, RHT_EV_MEAS_FAIL, NO_CHANGE, 0, 0 },
		{ RHT_SM_INIT, RHT_EV_TICK, NO_CHANGE, 0, 0 },
		{ RHT_SM_INIT, RHT_EV_STOP, RHT_SM_INIT, 0, 0 },
		/* RUN: the period timer drives measurements. */
		{ RHT_SM_RUN, RHT_EV_START_OK, NO_CHANGE, 0, 0 },
		{ RHT_SM_RUN, RHT_EV_START_FAIL, NO_CHANGE, 0, 0 },
		{ RHT_SM_RUN, RHT_EV_PERIOD, NO_CHANGE, RHT_ACT_MEASURE, 0 },
		{ RHT_SM_RUN, RHT_EV_MEAS_OK, NO_CHANGE, 0, 0 },
		{ RHT_SM_RUN, RHT_EV_MEAS_FAIL, NO_CHANGE, 0, 0 },
		{ RHT_SM_RUN, RHT_EV_TICK, NO_CHANGE, 0, 0 },
		{ RHT_SM_RUN, RHT_EV_STOP, RHT_SM_INIT, 0, 0 },
		/* RECOVERY: the bring-up on every tick. */
		{ RHT_SM_RECOVERY, RHT_EV_START_OK, RHT_SM_RUN, RHT_ACT_LOG,
		    0 },
		{ RHT_SM_RECOVERY, RHT_EV_START_FAIL, NO_CHANGE, 0, 0 },
		{ RHT_SM_RECOVERY, RHT_EV_PERIOD, NO_CHANGE, 0, 0 },
		{ RHT_SM_RECOVERY, RHT_EV_MEAS_OK, NO_CHANGE, 0, 0 },
		{ RHT_SM_RECOVERY, RHT_EV_MEAS_FAIL, NO_CHANGE, 0, 0 },
		{ RHT_SM_RECOVERY, RHT_EV_TICK, NO_CHANGE, RHT_ACT_START, 0 },
		{ RHT_SM_RECOVERY, RHT_EV_STOP, RHT_SM_INIT, 0, 0 },
	};
	struct rht_sm sm;
	unsigned int act, to;
	size_t i;

	for (i = 0; i < T_NCASES(row); i++) {
		go(&sm, row[i].from);
		act = rht_sm_event(&sm, row[i].ev);
		to = row[i].to == NO_CHANGE ? (unsigned int)row[i].from :
					      row[i].to;
		if (!T_EQ_U32(sm.state, to) || !T_EQ_U32(act, row[i].act) ||
		    !T_EQ_U32(sm.recoveries, row[i].recoveries))
			t_diag("row %lu: %s, %s", (unsigned long)i,
			    rht_sm_state_name(row[i].from),
			    rht_sm_event_text(row[i].ev));
		/* At most one action that ends in an event of its own. */
		T_ASSERT((act & (RHT_ACT_MEASURE | RHT_ACT_START)) !=
		    (RHT_ACT_MEASURE | RHT_ACT_START));
	}
}

/* Only RHT_SM_FAILS failed measurements in a row leave RUN. */
static void
test_fails_in_a_row(void)
{
	struct rht_sm sm;
	int i;

	go(&sm, RHT_SM_RUN);
	for (i = 0; i < 10; i++) {
		T_EQ_U32(rht_sm_event(&sm, RHT_EV_MEAS_FAIL), 0);
		T_EQ_U32(rht_sm_event(&sm, RHT_EV_MEAS_FAIL), 0);
		/* A record clears the count. */
		T_EQ_U32(rht_sm_event(&sm, RHT_EV_MEAS_OK), 0);
		T_EQ_U32(sm.state, RHT_SM_RUN);
	}
	/* Ticks and periods between do not clear it. */
	T_EQ_U32(rht_sm_event(&sm, RHT_EV_MEAS_FAIL), 0);
	T_EQ_U32(rht_sm_event(&sm, RHT_EV_TICK), 0);
	T_EQ_U32(rht_sm_event(&sm, RHT_EV_MEAS_FAIL), 0);
	T_EQ_U32(rht_sm_event(&sm, RHT_EV_PERIOD), RHT_ACT_MEASURE);
	T_EQ_U32(rht_sm_event(&sm, RHT_EV_MEAS_FAIL), RHT_ACT_LOG);
	T_EQ_U32(sm.state, RHT_SM_RECOVERY);
	T_EQ_U32(sm.recoveries, 1);
	T_ASSERT(!rht_sm_running(&sm));
}

/*
 * An outage: one line going into RECOVERY, none for the failed tries,
 * one coming back; then RUN starts counting from zero again.
 */
static void
test_outage(void)
{
	struct rht_sm sm;
	unsigned int logs;
	int i;

	go(&sm, RHT_SM_RUN);
	T_ASSERT(rht_sm_running(&sm));
	logs = 0;
	for (i = 0; i < RHT_SM_FAILS; i++)
		if ((rht_sm_event(&sm, RHT_EV_MEAS_FAIL) & RHT_ACT_LOG) != 0)
			logs++;
	for (i = 0; i < 5; i++) {
		T_EQ_U32(rht_sm_event(&sm, RHT_EV_PERIOD), 0);
		T_EQ_U32(rht_sm_event(&sm, RHT_EV_TICK), RHT_ACT_START);
		if ((rht_sm_event(&sm, RHT_EV_START_FAIL) & RHT_ACT_LOG) != 0)
			logs++;
	}
	T_EQ_U32(logs, 1);
	T_EQ_U32(rht_sm_event(&sm, RHT_EV_TICK), RHT_ACT_START);
	T_EQ_U32(rht_sm_event(&sm, RHT_EV_START_OK), RHT_ACT_LOG);
	T_EQ_U32(sm.state, RHT_SM_RUN);
	T_EQ_U32(sm.recoveries, 1);
	T_EQ_U32(rht_sm_event(&sm, RHT_EV_MEAS_FAIL), 0);
	T_EQ_U32(rht_sm_event(&sm, RHT_EV_MEAS_FAIL), 0);
	T_EQ_U32(sm.state, RHT_SM_RUN);
	T_EQ_U32(rht_sm_event(&sm, RHT_EV_MEAS_FAIL), RHT_ACT_LOG);
	T_EQ_U32(sm.recoveries, 2);
}

/* A start-up without a sensor waits in RECOVERY, then runs. */
static void
test_start_without_sensor(void)
{
	struct rht_sm sm;

	rht_sm_init(&sm);
	T_EQ_U32(sm.state, RHT_SM_INIT);
	T_EQ_U32(sm.state, RHT_STATE_INIT);
	T_EQ_U32(rht_sm_event(&sm, RHT_EV_START_FAIL), RHT_ACT_LOG);
	T_EQ_U32(sm.state, RHT_STATE_RECOVERY);
	T_EQ_U32(rht_sm_event(&sm, RHT_EV_TICK), RHT_ACT_START);
	T_EQ_U32(rht_sm_event(&sm, RHT_EV_START_OK), RHT_ACT_LOG);
	T_EQ_U32(sm.state, RHT_STATE_RUN);
	T_EQ_U32(sm.recoveries, 1);
}

static void
test_names(void)
{
	T_ASSERT(strcmp(rht_sm_state_name(RHT_SM_INIT), "INIT") == 0);
	T_ASSERT(strcmp(rht_sm_state_name(RHT_SM_RUN), "RUN") == 0);
	T_ASSERT(strcmp(rht_sm_state_name(RHT_SM_RECOVERY), "RECOVERY") == 0);
	T_ASSERT(strcmp(rht_sm_state_name((enum rht_sm_state)7), "?") == 0);
	T_ASSERT(strcmp(rht_sm_event_text(RHT_EV_START_FAIL),
		     "the sensor does not answer") == 0);
	T_ASSERT(strcmp(rht_sm_event_text(RHT_EV_MEAS_FAIL),
		     "3 measurements in a row failed") == 0);
	T_ASSERT(strcmp(rht_sm_event_text((enum rht_sm_event)99), "?") == 0);
}

static const struct t_case cases[] = {
	T_CASE(test_table),
	T_CASE(test_fails_in_a_row),
	T_CASE(test_outage),
	T_CASE(test_start_without_sensor),
	T_CASE(test_names),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
