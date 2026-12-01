/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * What the thread that talks to the sensor does with each event: the
 * core's sequences (rht_core.h) driven by the state machine
 * (rht_state.h), with the log lines and the records that come out of
 * them. rht_main.c waits for the events and calls these functions; the
 * records go to the resource manager through a hook.
 *
 * Portable C99, so the host tests run the driver's own event handling
 * against the simulated sensor. Not thread-safe: only the thread that
 * talks to the sensor calls it.
 */

#ifndef RHT_CHIP_H
#define RHT_CHIP_H

#include <stddef.h>
#include <stdint.h>

#include "rht.h"
#include "rht_bus.h"
#include "rht_core.h"
#include "rht_state.h"

/*
 * Log lines of one kind per second, so a fault cannot flood the log. The
 * kinds are changes of state, bus errors and bad CRCs, each with its own
 * limit, so that a burst of one kind cannot hide the others.
 */
#define RHT_CHIP_LOG_BURST 5

struct rht_chip_hooks {
	void *arg;
	/*
	 * A new record for the readers. The hook appends it to the ring
	 * and sets rec->seq to the number the ring gave it. Must not block.
	 */
	void (*record)(void *arg, struct rht_record *rec);
	/*
	 * Writes extra text for the log line of a failed transfer, such as
	 * " (I2C status 0x10)", into buf (len bytes). May be NULL.
	 */
	void (*xfer_detail)(void *arg, char *buf, size_t len);
	/*
	 * Starts the period timer anew with period_ms, for a configuration
	 * change with a new period. Returns 0 or an errno; on failure the
	 * timer must run on as before. May be NULL when the caller times
	 * the periods itself.
	 */
	int (*period_start)(void *arg, uint32_t period_ms);
};

/* At most RHT_CHIP_LOG_BURST lines per second of one kind. */
struct rht_chip_rate {
	uint64_t start_ns;
	unsigned int n;
};

struct rht_chip {
	struct rht_core core;
	struct rht_sm sm;
	struct rht_chip_hooks h;
	const char *where; /* for log lines: "at 0x44 on /dev/i2c1" */
	struct rht_chip_rate rl_state;
	struct rht_chip_rate rl_bus;
	struct rht_chip_rate rl_crc;
};

/*
 * Sets chip up for the sensor at addr through ops and arg, measuring as
 * cfg says. where names the sensor in log lines and must stay valid.
 * Does no I/O. Start-up. Returns 0 or EINVAL.
 */
int rht_chip_init(struct rht_chip *chip, const struct rht_bus_ops *ops,
    void *arg, uint8_t addr, const struct rht_config *cfg, const char *where,
    const struct rht_chip_hooks *h);

/*
 * The first bring-up. The sensor then runs (RUN) or, if it does not
 * answer, the bring-up is tried again on every tick (RECOVERY).
 */
void rht_chip_start(struct rht_chip *chip);

/*
 * A measurement period fell due at due_ns, on the clock of the bus
 * operations' now_ns. The time the period fell due, not the time this
 * is called, decides whether it fell inside a heater pulse: such a
 * period is skipped and counted, not measured late.
 */
void rht_chip_period(struct rht_chip *chip, uint64_t due_ns);

/*
 * One period event that stands for n periods: the latest fell due at
 * due_ns, the n - 1 before it one period apart before that, as when a
 * timer counts periods it could not deliver as overruns. Each earlier
 * period that fell inside a heater pulse is skipped and counted, as
 * rht_chip_period() does. The other earlier ones are neither measured
 * nor counted: the one measurement of the latest period stands for
 * them. With n 1 or 0 it is rht_chip_period().
 */
void rht_chip_periods(struct rht_chip *chip, uint64_t due_ns, uint64_t n);

/* The 1 s tick: in RECOVERY, the bring-up is tried again. */
void rht_chip_tick(struct rht_chip *chip);

/*
 * Runs a heater pulse of power_mw for ms and puts its record in *rec;
 * the record also goes to the readers. Refused with EAGAIN while the
 * sensor is not running, and as rht_core_heater() says. A pulse that
 * reached the bus counts for the state machine like a measurement, good
 * or failed. Returns 0 or an errno.
 */
int rht_chip_heater(struct rht_chip *chip, uint32_t power_mw, uint32_t ms,
    struct rht_record *rec);

/*
 * Makes cfg what the driver measures from now on; the next record gets
 * RHT_REC_CONFIG. A new period first starts the period timer anew
 * through the period_start hook. All or nothing: bad values give EINVAL
 * and a timer that cannot be started gives its errno, and either way
 * the configuration stays as it was. Does no I/O on the sensor.
 * Returns 0 or an errno.
 */
int rht_chip_set_config(struct rht_chip *chip, const struct rht_config *cfg);

/* The driver stops: back to INIT. */
void rht_chip_stop(struct rht_chip *chip);

/*
 * Fills st with the driver's counters and state. records, fd_records and
 * fd_lost are left 0: the resource manager knows them.
 */
void rht_chip_stats(const struct rht_chip *chip, struct rht_stats *st);

#endif /* RHT_CHIP_H */
