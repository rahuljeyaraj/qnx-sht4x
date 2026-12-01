/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Bring-up, measurement and the guarded heater pulse; see rht_core.h.
 *
 * The sensor commands are Sensirion's *_ticks functions, which send the
 * command, wait and read the answer. The conversions are ours
 * (rht_units.c), not Sensirion's, which are approximations.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "rht.h"
#include "rht_bus.h"
#include "rht_core.h"
#include "rht_hal.h"
#include "rht_log.h"
#include "rht_units.h"
#include "sensirion_common.h"
#include "sensirion_i2c.h"
#include "sht4x_i2c.h"

#define NS_PER_US 1000ULL
#define NS_PER_MS 1000000ULL

/*
 * Typical measurement times (SHT4x datasheet, Table 5). A record's time
 * is the time of its command plus this, the best guess of when the
 * sensor sampled.
 */
#define MEAS_HIGH_TYP_US   6900
#define MEAS_MEDIUM_TYP_US 3700
#define MEAS_LOW_TYP_US	   1300

/*
 * Maximum high-precision measurement time (SHT4x datasheet, Table 5):
 * the measurement at the end of a heater pulse can take this long.
 */
#define MEAS_HIGH_MAX_US 8300

/* Heater times, nominal and maximum (SHT4x datasheet, Table 9). */
#define HEAT_SHORT_MS	  100
#define HEAT_SHORT_MAX_US 110000
#define HEAT_LONG_MS	  1000
#define HEAT_LONG_MAX_US  1100000

/* Heater powers (SHT4x datasheet, Table 9). */
#define HEAT_LOW_MW    20
#define HEAT_MEDIUM_MW 110
#define HEAT_HIGH_MW   200

/*
 * The heater may be on at most 10 % of the time (SHT4x datasheet,
 * section 4.9). A pulse followed by 9 times its length with the heater
 * off is on for 10 % of that time; see guard().
 */
#define HEAT_OFF_FACTOR 9

/*
 * No heater pulse above 65 degC (SHT4x datasheet, section 4.9). The
 * datasheet means the ambient temperature; the sensor's own reading,
 * which a pulse raises, is used, which is stricter.
 */
#define HEAT_MAX_MC 65000

/* Wait before each read retry after a heater command. */
#define READ_RETRY_US 5000

/*
 * An answer is two 16-bit words, each followed by its CRC byte (SHT4x
 * datasheet, section 4.3). Sensirion's read takes the number of data
 * bytes and reads the CRC bytes too.
 */
#define ANSWER_LEN	6
#define ANSWER_DATA_LEN 4

typedef int16_t (*ticks_fn)(uint16_t *t_ticks, uint16_t *rh_ticks);

/* Measurement commands by precision (SHT4x datasheet, Table 8). */
static const struct meas_cmd {
	ticks_fn fn;
	uint32_t typ_us;
} meas_cmds[] = {
	[RHT_PREC_HIGH] = { sht4x_measure_high_precision_ticks,
	    MEAS_HIGH_TYP_US },
	[RHT_PREC_MEDIUM] = { sht4x_measure_medium_precision_ticks,
	    MEAS_MEDIUM_TYP_US },
	[RHT_PREC_LOW] = { sht4x_measure_lowest_precision_ticks,
	    MEAS_LOW_TYP_US },
};

/* Heater commands (SHT4x datasheet, Table 9). */
static const struct heat_cmd {
	uint32_t mw;
	uint32_t ms;
	uint32_t max_us;
	ticks_fn fn;
} heat_cmds[] = {
	{ HEAT_HIGH_MW, HEAT_LONG_MS, HEAT_LONG_MAX_US,
	    sht4x_activate_highest_heater_power_long_ticks },
	{ HEAT_HIGH_MW, HEAT_SHORT_MS, HEAT_SHORT_MAX_US,
	    sht4x_activate_highest_heater_power_short_ticks },
	{ HEAT_MEDIUM_MW, HEAT_LONG_MS, HEAT_LONG_MAX_US,
	    sht4x_activate_medium_heater_power_long_ticks },
	{ HEAT_MEDIUM_MW, HEAT_SHORT_MS, HEAT_SHORT_MAX_US,
	    sht4x_activate_medium_heater_power_short_ticks },
	{ HEAT_LOW_MW, HEAT_LONG_MS, HEAT_LONG_MAX_US,
	    sht4x_activate_lowest_heater_power_long_ticks },
	{ HEAT_LOW_MW, HEAT_SHORT_MS, HEAT_SHORT_MAX_US,
	    sht4x_activate_lowest_heater_power_short_ticks },
};

#define N_HEAT_CMDS (sizeof(heat_cmds) / sizeof(heat_cmds[0]))

static uint64_t
now_ns(const struct rht_core *core)
{
	return (core->ops->now_ns(core->arg));
}

/*
 * Turns Sensirion's result into 0 or an errno. On a failure it keeps
 * the errno and the transfer in core->err and core->err_step; a bad CRC
 * gives EIO with no transfer. Takes the HAL's stored error either way,
 * so the next call starts clean. Counts nothing.
 */
static int
result(struct rht_core *core, int16_t rc)
{
	enum rht_hal_step step;
	int err;

	rht_hal_take_err(&err, &step);
	if (rc == NO_ERROR)
		return (0);
	if (rc == CRC_ERROR) {
		err = EIO;
		step = RHT_HAL_STEP_NONE;
	} else if (err == 0) {
		err = EIO;
	}
	core->err = err;
	core->err_step = step;
	return (err);
}

/* Counts a failure as a CRC error or as a bus error. */
static void
tally(struct rht_core *core, int16_t rc)
{
	if (rc == CRC_ERROR)
		core->stats.crc_errors++;
	else if (rc != NO_ERROR)
		core->stats.i2c_errors++;
}

/* result() and tally() together. */
static int
count_result(struct rht_core *core, int16_t rc)
{
	tally(core, rc);
	return (result(core, rc));
}

/*
 * Fills *rec from the sensor's output. The flags waiting for the next
 * record go with it, and its temperature becomes the one the heater
 * guard checks.
 */
static void
make_record(struct rht_core *core, struct rht_record *rec, uint16_t t_ticks,
    uint16_t rh_ticks, uint8_t precision, uint64_t t_ns, uint8_t flags)
{
	memset(rec, 0, sizeof(*rec));
	rec->t_ns = t_ns;
	rec->t_ticks = t_ticks;
	rec->rh_ticks = rh_ticks;
	rec->t_mc = rht_temp_mc(t_ticks);
	rec->rh_mpct = rht_rh_mpct(rh_ticks);
	rec->precision = precision;
	rec->flags = flags | core->next_flags;
	if (rht_rh_clamped(rec->rh_mpct))
		rec->flags |= RHT_REC_CLAMPED;
	core->next_flags = 0;
	core->have_temp = true;
	core->last_t_mc = rec->t_mc;
}

void
rht_core_default_config(struct rht_config *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->size = sizeof(*cfg);
	cfg->period_ms = RHT_PERIOD_DEFAULT_MS;
	cfg->precision = RHT_PREC_HIGH;
}

int
rht_core_cfg_check(const struct rht_config *cfg)
{
	if (cfg->period_ms < RHT_PERIOD_MIN_MS ||
	    cfg->period_ms > RHT_PERIOD_MAX_MS)
		return (EINVAL);
	if (cfg->precision != RHT_PREC_HIGH &&
	    cfg->precision != RHT_PREC_MEDIUM && cfg->precision != RHT_PREC_LOW)
		return (EINVAL);
	return (0);
}

int
rht_core_init(struct rht_core *core, const struct rht_bus_ops *ops, void *arg,
    uint8_t addr)
{
	/* The two SHT4x addresses Sensirion's sht4x_i2c.h names. */
	if (addr != SHT40_I2C_ADDR_44 && addr != SHT40_I2C_ADDR_45)
		return (EINVAL);
	memset(core, 0, sizeof(*core));
	core->ops = ops;
	core->arg = arg;
	core->addr = addr;
	core->read_retries = RHT_CORE_READ_RETRIES;
	rht_core_default_config(&core->cfg);
	rht_hal_bind(ops, arg);
	sht4x_init(addr);
	return (0);
}

int
rht_core_set_config(struct rht_core *core, const struct rht_config *cfg)
{
	int err;

	err = rht_core_cfg_check(cfg);
	if (err != 0)
		return (err);
	core->cfg = *cfg;
	core->cfg.size = sizeof(core->cfg);
	core->next_flags |= RHT_REC_CONFIG;
	return (0);
}

int
rht_core_start(struct rht_core *core, struct rht_record *rec)
{
	uint32_t serial;
	int16_t rc;
	int err;

	sht4x_init(core->addr);

	/*
	 * The soft reset stops whatever the sensor was still doing (SHT4x
	 * datasheet, section 4.8); Sensirion's 10 ms wait covers its 1 ms
	 * (Table 5). A failure is only counted: the serial number below
	 * decides whether a sensor is there.
	 */
	(void)count_result(core, sht4x_soft_reset());

	/*
	 * The answer is gone once read, so a bad CRC means asking again.
	 * Once: a second bad CRC points at the bus, not at chance.
	 */
	rc = sht4x_serial_number(&serial);
	if (rc == CRC_ERROR) {
		(void)count_result(core, rc);
		rc = sht4x_serial_number(&serial);
	}
	err = count_result(core, rc);
	if (err != 0)
		return (err);

	if (core->have_serial && serial != core->serial) {
		core->stats.sensor_changes++;
		rht_log(RHT_LOG_WARN,
		    "sensor changed: serial 0x%08lx, was 0x%08lx",
		    (unsigned long)serial, (unsigned long)core->serial);
	}
	core->serial = serial;
	core->have_serial = true;
	if (core->started)
		core->next_flags |= RHT_REC_RESTART;

	err = rht_core_measure(core, rec);
	if (err != 0)
		return (err);
	core->started = true;
	return (0);
}

int
rht_core_measure(struct rht_core *core, struct rht_record *rec)
{
	const struct meas_cmd *m;
	uint16_t t_ticks = 0, rh_ticks = 0;
	uint64_t t0;
	uint8_t flags;
	int16_t rc;
	int err;

	m = &meas_cmds[core->cfg.precision];
	t0 = now_ns(core);
	rc = m->fn(&t_ticks, &rh_ticks);
	if (rc == CRC_ERROR) {
		/* As in rht_core_start(): the answer is gone; measure again. */
		(void)count_result(core, rc);
		t0 = now_ns(core);
		rc = m->fn(&t_ticks, &rh_ticks);
	}
	err = count_result(core, rc);
	if (err != 0)
		return (err);

	flags = 0;
	/* Still warm from a heater pulse (SHT4x datasheet, section 4.9). */
	if (core->heated && t0 < core->warm_until_ns)
		flags |= RHT_REC_HEATED;
	make_record(core, rec, t_ticks, rh_ticks, (uint8_t)core->cfg.precision,
	    t0 + m->typ_us * NS_PER_US, flags);
	return (0);
}

static const struct heat_cmd *
find_heat_cmd(uint32_t power_mw, uint32_t ms)
{
	size_t i;

	for (i = 0; i < N_HEAT_CMDS; i++)
		if (heat_cmds[i].mw == power_mw && heat_cmds[i].ms == ms)
			return (&heat_cmds[i]);
	return (NULL);
}

/*
 * The heater guard. Returns EAGAIN if the pulse h would heat more than
 * 10 % of the time, ERANGE if the sensor is too hot or its temperature
 * is not known, else 0.
 *
 * Duty: each pulse is on for at most the longer of its maximum time d
 * (Table 9) and the time p the previous pulse took from its command to
 * its end, which is longer than that pulse's heater time. Waiting 9
 * times that after the previous pulse ended keeps every pulse and the
 * pause around it at 10 % or less, also when a short pulse follows a
 * long one or the sensor runs at its maximum times.
 */
static int
guard(const struct rht_core *core, const struct heat_cmd *h)
{
	uint64_t d, now, off, p;

	if (core->heated) {
		d = h->max_us * NS_PER_US;
		p = core->heat_end_ns - core->heat_start_ns;
		off = HEAT_OFF_FACTOR * (d > p ? d : p);
		/* The previous pulse may not have ended yet. */
		now = now_ns(core);
		if (now < core->heat_end_ns || now - core->heat_end_ns < off)
			return (EAGAIN);
	}
	if (!core->have_temp || core->last_t_mc > HEAT_MAX_MC)
		return (ERANGE);
	return (0);
}

int
rht_core_heater(struct rht_core *core, uint32_t power_mw, uint32_t ms,
    struct rht_record *rec)
{
	const struct heat_cmd *h;
	uint8_t buf[ANSWER_LEN];
	uint16_t t_ticks = 0, rh_ticks = 0;
	uint64_t latest, t0, warm;
	unsigned int i;
	int16_t rc;
	int err;

	h = find_heat_cmd(power_mw, ms);
	if (h == NULL)
		return (EINVAL);
	err = guard(core, h);
	if (err != 0)
		return (err);

	t0 = now_ns(core);
	rc = h->fn(&t_ticks, &rh_ticks);
	err = result(core, rc);

	/*
	 * Sensirion reads after the heater's maximum time, before the
	 * measurement that follows it can be done (Table 5, Table 9), and
	 * the sensor does not acknowledge a read while busy (section 4.1).
	 * So a read that was not acknowledged is tried again.
	 */
	for (i = 0; i < core->read_retries && rc == I2C_NACK_ERROR &&
	     core->err_step == RHT_HAL_STEP_READ;
	     i++) {
		core->stats.read_retries++;
		core->ops->delay_us(core->arg, READ_RETRY_US);
		rc = sensirion_i2c_read_data_inplace(core->addr, buf,
		    ANSWER_DATA_LEN);
		err = result(core, rc);
		if (err == 0) {
			t_ticks = sensirion_common_bytes_to_uint16_t(&buf[0]);
			rh_ticks = sensirion_common_bytes_to_uint16_t(&buf[2]);
		}
	}

	/*
	 * The sensor heats once it has taken the command, whatever happens
	 * to the answer. Only a command it did not acknowledge is left out
	 * of the guard's book-keeping. The pulse ends with its answer, but
	 * not before its latest possible end, the maximum heater time plus
	 * the maximum measurement time (Table 5, Table 9): when the bus
	 * reported an error after the sensor took the command, nothing was
	 * waited for, and the sensor may still be busy.
	 */
	if (!(err == EIO && core->err_step == RHT_HAL_STEP_WRITE)) {
		core->heated = true;
		core->heat_start_ns = t0;
		core->heat_end_ns = now_ns(core);
		latest = t0 + (h->max_us + MEAS_HIGH_MAX_US) * NS_PER_US;
		if (core->heat_end_ns < latest)
			core->heat_end_ns = latest;
		warm = core->heat_end_ns +
		    (uint64_t)(h->ms == HEAT_LONG_MS ? RHT_CORE_WARM_LONG_MS :
						       RHT_CORE_WARM_SHORT_MS) *
			NS_PER_MS;
		if (warm > core->warm_until_ns)
			core->warm_until_ns = warm;
		core->stats.heater_pulses++;
		core->stats.heater_ms += h->ms;
	}

	/* A pulse is not repeated for a bad CRC: it would heat again. */
	tally(core, rc);
	if (err != 0)
		return (err);
	make_record(core, rec, t_ticks, rh_ticks, RHT_PREC_HIGH,
	    t0 + h->ms * NS_PER_MS + MEAS_HIGH_TYP_US * NS_PER_US,
	    RHT_REC_HEATED);
	return (0);
}

bool
rht_core_skip_due(struct rht_core *core, uint64_t due_ns)
{
	if (!core->heated || due_ns < core->heat_start_ns ||
	    due_ns >= core->heat_end_ns)
		return (false);
	core->stats.skipped++;
	return (true);
}
