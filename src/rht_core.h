/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The sequences the driver runs on the sensor: bring-up, a measurement,
 * a guarded heater pulse. They are written against Sensirion's driver
 * (sensirion/), which reaches the bus through rht_hal.c and the bus
 * operations of rht_bus.h. Portable C99: the host tests run the same
 * code against the simulated sensor.
 *
 * Only the thread that talks to the sensor calls these functions; they
 * take no lock, and Sensirion's driver keeps the address in a
 * file-scope variable, so there is one core per process. Each call
 * blocks for the waits the sensor needs: about 30 ms for a bring-up, up
 * to 10 ms for a measurement, and up to about 1.1 s for a heater pulse.
 *
 * Every function that returns int returns 0 or a positive errno. After
 * a failure, core->err and core->err_step say which transfer failed, for
 * the log. Records leave with seq 0: the record ring numbers them.
 */

#ifndef RHT_CORE_H
#define RHT_CORE_H

#include <stdbool.h>
#include <stdint.h>

#include "rht.h"
#include "rht_bus.h"
#include "rht_hal.h"

/*
 * Reads tried again, 5 ms apart, when the answer to a heater command is
 * not ready yet. Sensirion's driver reads after the longest heater time
 * but before the measurement that follows it can be done (SHT4x
 * datasheet, Table 5 and Table 9), and the sensor does not acknowledge
 * a read while it is busy (section 4.1).
 */
#define RHT_CORE_READ_RETRIES 3

/* Periodic records after a heater pulse that still get RHT_REC_HEATED. */
#define RHT_CORE_WARM_RECORDS 2

/* Counters since rht_core_init(). */
struct rht_core_stats {
	uint32_t i2c_errors;	 /* transfers that failed for good */
	uint32_t crc_errors;	 /* answers with a bad CRC */
	uint32_t read_retries;	 /* reads tried again after a heater command */
	uint32_t skipped;	 /* periods due while a heater pulse ran */
	uint32_t sensor_changes; /* re-inits that found a new serial number */
	uint32_t heater_pulses;	 /* heater commands the sensor took */
	uint64_t heater_ms;	 /* their heater time, nominal */
};

/* Owned by the thread that talks to the sensor. */
struct rht_core {
	const struct rht_bus_ops *ops;
	void *arg;
	uint8_t addr;
	struct rht_config cfg;

	bool have_serial; /* serial holds the sensor's serial number */
	uint32_t serial;
	bool started;	    /* a bring-up succeeded: the next is a re-init */
	uint8_t next_flags; /* RHT_REC_CONFIG, _RESTART for the next record */
	unsigned int warm_left; /* periodic records still to mark heated */

	bool have_temp;	   /* last_t_mc holds a good temperature */
	int32_t last_t_mc; /* from the latest record */

	/*
	 * The latest heater pulse the sensor took, from its command to its
	 * answer, or to its latest possible end by the datasheet if that is
	 * later, for the guard and for rht_core_skip_due().
	 */
	bool heated;
	uint64_t heat_start_ns;
	uint64_t heat_end_ns;

	/*
	 * Reads tried again after a heater command: RHT_CORE_READ_RETRIES.
	 * Tests set it to 0 to show what the retry is for.
	 */
	unsigned int read_retries;

	int err;		    /* errno of the latest failure */
	enum rht_hal_step err_step; /* its transfer; NONE for a bad CRC */
	struct rht_core_stats stats;
};

/* Fills cfg with the defaults: once a second, high precision. */
void rht_core_default_config(struct rht_config *cfg);

/*
 * Checks the period and the precision of cfg. Does no I/O. Returns 0 or
 * EINVAL.
 */
int rht_core_cfg_check(const struct rht_config *cfg);

/*
 * Sets core up for the sensor at addr (0x44 or 0x45) through ops and
 * arg, with the default configuration, and binds Sensirion's driver to
 * ops. Does no I/O. Called once, at start-up. Returns 0 or EINVAL.
 */
int rht_core_init(struct rht_core *core, const struct rht_bus_ops *ops,
    void *arg, uint8_t addr);

/*
 * Makes cfg the configuration measurements use from now on; the next
 * record gets RHT_REC_CONFIG. Does no I/O. Returns 0 or EINVAL.
 */
int rht_core_set_config(struct rht_core *core, const struct rht_config *cfg);

/*
 * Brings the sensor up: soft reset, serial number, first measurement,
 * which goes to *rec. After an earlier successful bring-up this is a
 * re-init: the record gets RHT_REC_RESTART, and a new serial number
 * counts in sensor_changes. Returns 0, the errno of the transfer that
 * failed (the serial number write fails when no sensor answers), or EIO
 * after two bad CRCs in a row.
 */
int rht_core_start(struct rht_core *core, struct rht_record *rec);

/*
 * Measures once at the configured precision into *rec. A bad CRC is
 * counted and the measurement run once more at once. Returns 0, the
 * errno of the transfer that failed, or EIO after two bad CRCs.
 */
int rht_core_measure(struct rht_core *core, struct rht_record *rec);

/*
 * Runs one heater pulse of power_mw (20, 110 or 200) for ms (100 or
 * 1000), and puts the measurement the sensor makes at its end in *rec,
 * with RHT_REC_HEATED; the next RHT_CORE_WARM_RECORDS records from
 * rht_core_measure() get the flag too. Before any transfer the guard
 * refuses a pulse with EAGAIN when it would heat more than 10 % of the
 * time, and with ERANGE when the latest temperature is above 65 degC or
 * there is none yet. Returns 0, EINVAL for a power or time the sensor
 * does not have, EAGAIN, ERANGE, the errno of the transfer that failed,
 * or EIO for a bad CRC (a heater pulse is not repeated).
 */
int rht_core_heater(struct rht_core *core, uint32_t power_mw, uint32_t ms,
    struct rht_record *rec);

/*
 * Called with the time a measurement period fell due, before
 * rht_core_measure(). Returns true, and counts the period in skipped,
 * if it fell due while the latest heater pulse ran: its measurement is
 * dropped, not made late.
 */
bool rht_core_skip_due(struct rht_core *core, uint64_t due_ns);

#endif /* RHT_CORE_H */
