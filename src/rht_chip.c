/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The event handling of the thread that talks to the sensor. See
 * rht_chip.h.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rht.h"
#include "rht_bus.h"
#include "rht_chip.h"
#include "rht_core.h"
#include "rht_hal.h"
#include "rht_log.h"
#include "rht_opts.h"
#include "rht_state.h"

#define NS_PER_S  1000000000ULL
#define NS_PER_MS 1000000ULL

static bool
rate_ok(struct rht_chip *chip, struct rht_chip_rate *rl)
{
	uint64_t now;

	now = chip->core.ops->now_ns(chip->core.arg);
	if (rl->n == 0 || now - rl->start_ns >= NS_PER_S) {
		rl->start_ns = now;
		rl->n = 0;
	}
	return (rl->n++ < RHT_CHIP_LOG_BURST);
}

/*
 * Describes the latest failure for a log line: the errno and the
 * transfer, or a bad CRC, and what the platform adds.
 */
static void
why(struct rht_chip *chip, char *buf, size_t len)
{
	char detail[48];
	size_t n;

	if (chip->core.err_step == RHT_HAL_STEP_NONE) {
		(void)snprintf(buf, len, "bad CRC");
		return;
	}
	(void)snprintf(buf, len, "%s at the %s", strerror(chip->core.err),
	    rht_hal_step_name(chip->core.err_step));
	if (chip->h.xfer_detail != NULL) {
		detail[0] = '\0';
		chip->h.xfer_detail(chip->h.arg, detail, sizeof(detail));
		n = strlen(buf);
		(void)snprintf(buf + n, len - n, "%s", detail);
	}
}

/* One line for a change of state, naming the reason. */
static void
log_change(struct rht_chip *chip, enum rht_sm_event ev)
{
	char reason[96];

	if (!rate_ok(chip, &chip->rl_state))
		return;
	switch (ev) {
	case RHT_EV_START_FAIL:
	case RHT_EV_MEAS_FAIL:
		why(chip, reason, sizeof(reason));
		rht_log(RHT_LOG_WARN, "%s: %s %s: %s",
		    rht_sm_state_name(chip->sm.state), rht_sm_event_text(ev),
		    chip->where, reason);
		break;
	case RHT_EV_START_OK:
		/* A re-init may have found another sensor. */
		rht_log(RHT_LOG_INFO, "%s: %s %s, serial 0x%08lx",
		    rht_sm_state_name(chip->sm.state), rht_sm_event_text(ev),
		    chip->where, (unsigned long)chip->core.serial);
		break;
	default:
		rht_log(RHT_LOG_INFO, "%s: %s %s",
		    rht_sm_state_name(chip->sm.state), rht_sm_event_text(ev),
		    chip->where);
		break;
	}
}

/* One line for a failed measurement or heater pulse. */
static void
log_fail(struct rht_chip *chip, const char *what)
{
	struct rht_chip_rate *rl;
	char reason[96];

	if (chip->core.err_step == RHT_HAL_STEP_NONE)
		rl = &chip->rl_crc;
	else
		rl = &chip->rl_bus;
	if (!rate_ok(chip, rl))
		return;
	why(chip, reason, sizeof(reason));
	rht_log(RHT_LOG_WARN, "%s failed: %s", what, reason);
}

/*
 * Feeds ev to the state machine and carries out what it asks for, until
 * it asks for nothing more. Measurements and bring-ups end in events of
 * their own.
 */
static void
run(struct rht_chip *chip, enum rht_sm_event ev)
{
	struct rht_record rec;
	unsigned int act;
	int err;

	act = rht_sm_event(&chip->sm, ev);
	while (act != 0) {
		if ((act & RHT_ACT_LOG) != 0)
			log_change(chip, ev);
		if ((act & RHT_ACT_MEASURE) != 0) {
			err = rht_core_measure(&chip->core, &rec);
			if (err == 0)
				chip->h.record(chip->h.arg, &rec);
			else
				log_fail(chip, "measurement");
			ev = err == 0 ? RHT_EV_MEAS_OK : RHT_EV_MEAS_FAIL;
		} else if ((act & RHT_ACT_START) != 0) {
			err = rht_core_start(&chip->core, &rec);
			if (err == 0)
				chip->h.record(chip->h.arg, &rec);
			ev = err == 0 ? RHT_EV_START_OK : RHT_EV_START_FAIL;
		} else {
			break;
		}
		act = rht_sm_event(&chip->sm, ev);
	}
}

int
rht_chip_init(struct rht_chip *chip, const struct rht_bus_ops *ops, void *arg,
    uint8_t addr, const struct rht_config *cfg, const char *where,
    const struct rht_chip_hooks *h)
{
	int err;

	memset(chip, 0, sizeof(*chip));
	if ((err = rht_core_init(&chip->core, ops, arg, addr)) != 0)
		return (err);
	if ((err = rht_core_cfg_check(cfg)) != 0)
		return (err);
	/* The configuration given at start-up is no change: no CONFIG flag. */
	chip->core.cfg = *cfg;
	chip->core.cfg.size = sizeof(chip->core.cfg);
	rht_sm_init(&chip->sm);
	chip->h = *h;
	chip->where = where;
	return (0);
}

void
rht_chip_start(struct rht_chip *chip)
{
	struct rht_record rec;
	int err;

	err = rht_core_start(&chip->core, &rec);
	if (err == 0)
		chip->h.record(chip->h.arg, &rec);
	run(chip, err == 0 ? RHT_EV_START_OK : RHT_EV_START_FAIL);
}

void
rht_chip_period(struct rht_chip *chip, uint64_t due_ns)
{
	if (rht_sm_running(&chip->sm) && rht_core_skip_due(&chip->core, due_ns))
		return;
	run(chip, RHT_EV_PERIOD);
}

void
rht_chip_periods(struct rht_chip *chip, uint64_t due_ns, uint64_t n)
{
	const struct rht_core *core = &chip->core;
	uint64_t due, k, period_ns;

	/*
	 * Newest first. A period before the latest pulse began cannot lie
	 * inside it, so the loop ends there, and at the clock's zero.
	 */
	period_ns = (uint64_t)core->cfg.period_ms * NS_PER_MS;
	for (k = 1; k < n && rht_sm_running(&chip->sm) && core->heated &&
	     k <= due_ns / period_ns;
	     k++) {
		due = due_ns - k * period_ns;
		if (due < core->heat_start_ns)
			break;
		(void)rht_core_skip_due(&chip->core, due);
	}
	rht_chip_period(chip, due_ns);
}

void
rht_chip_tick(struct rht_chip *chip)
{
	run(chip, RHT_EV_TICK);
}

int
rht_chip_heater(struct rht_chip *chip, uint32_t power_mw, uint32_t ms,
    struct rht_record *rec)
{
	int err;

	if (!rht_sm_running(&chip->sm))
		return (EAGAIN);
	/*
	 * The core sets err only when a transfer failed or an answer had a
	 * bad CRC; a pulse refused before the bus leaves it 0.
	 */
	chip->core.err = 0;
	err = rht_core_heater(&chip->core, power_mw, ms, rec);
	if (err != 0 && chip->core.err == 0)
		return (err);
	if (err == 0) {
		chip->h.record(chip->h.arg, rec);
		rht_log(RHT_LOG_INFO, "heater pulse: %u mW, %u ms",
		    (unsigned)power_mw, (unsigned)ms);
	} else {
		log_fail(chip, "heater pulse");
	}
	run(chip, err == 0 ? RHT_EV_MEAS_OK : RHT_EV_MEAS_FAIL);
	return (err);
}

int
rht_chip_set_config(struct rht_chip *chip, const struct rht_config *cfg)
{
	int err;

	err = rht_core_cfg_check(cfg);
	if (err != 0)
		return (err);
	/*
	 * The timer first: if it cannot be started for the new period, the
	 * command fails before anything has changed.
	 */
	if (cfg->period_ms != chip->core.cfg.period_ms &&
	    chip->h.period_start != NULL) {
		err = chip->h.period_start(chip->h.arg, cfg->period_ms);
		if (err != 0) {
			rht_log(RHT_LOG_ERR, "period timer: %s; not changed",
			    strerror(err));
			return (err);
		}
	}
	err = rht_core_set_config(&chip->core, cfg);
	if (err != 0)
		return (err);
	rht_log(RHT_LOG_INFO,
	    "configuration changed: every %u ms, %s precision",
	    (unsigned)cfg->period_ms, rht_opts_prec_name(cfg->precision));
	return (0);
}

void
rht_chip_stop(struct rht_chip *chip)
{
	run(chip, RHT_EV_STOP);
}

void
rht_chip_stats(const struct rht_chip *chip, struct rht_stats *st)
{
	const struct rht_core_stats *cs = &chip->core.stats;

	memset(st, 0, sizeof(*st));
	st->size = sizeof(*st);
	st->state = (uint32_t)chip->sm.state;
	st->i2c_errors = cs->i2c_errors;
	st->crc_errors = cs->crc_errors;
	st->read_retries = cs->read_retries;
	st->skipped = cs->skipped;
	st->recoveries = chip->sm.recoveries;
	st->sensor_changes = cs->sensor_changes;
	st->heater_pulses = cs->heater_pulses;
	st->heater_ms = cs->heater_ms;
}
