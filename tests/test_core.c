/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of src/rht_core.c with Sensirion's driver and the HAL, against
 * the simulated SHT4x: bring-up order, precision, CRC retry, the heater
 * with its read retry and its guard, the warm records after a pulse,
 * skipped periods and a swapped sensor. The simulator checks the
 * sensor's rules on every transfer, and no test may break one.
 *
 * A thin bus between the core and the simulator logs every transfer and
 * can refuse chosen ones.
 */

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rht.h"
#include "rht_bus.h"
#include "rht_core.h"
#include "rht_hal.h"
#include "rht_log.h"
#include "rht_state.h"
#include "sht4x_sim.h"
#include "t.h"

#define US_NS	  1000ULL
#define MS_NS	  1000000ULL
#define S_NS	  1000000000ULL

#define MAX_XFERS 64

/* Commands (SHT4x datasheet, Table 8 and Table 9). */
#define CMD_HIGH       0xfd
#define CMD_MEDIUM     0xf6
#define CMD_LOW	       0xe0
#define CMD_SERIAL     0x89
#define CMD_RESET      0x94
#define CMD_H20_1S     0x1e
#define CMD_H20_100MS  0x15
#define CMD_H110_1S    0x2f
#define CMD_H110_100MS 0x24
#define CMD_H200_1S    0x39
#define CMD_H200_100MS 0x32

/* Sensirion's waits after a measurement, a serial number, a reset. */
#define WAIT_HIGH_MS 10
#define WAIT_MS	     10

/* Typical times added to a record's command time (Table 5, Table 9). */
#define HIGH_TYP_NS   (6900 * US_NS)
#define MEDIUM_TYP_NS (3700 * US_NS)
#define LOW_TYP_NS    (1300 * US_NS)

struct xfer {
	char kind;   /* 'W' or 'R' */
	uint8_t cmd; /* the byte written */
	int err;     /* what the bus returned */
};

struct bus {
	struct sht4x_sim sim;
	struct xfer x[MAX_XFERS];
	size_t n;
	int nack_cmd;	     /* refuse writes of this byte, or -1 */
	int lost_cmd;	     /* report a timeout for this byte, or -1 */
	uint32_t nack_reads; /* refuse this many reads */
};

static struct bus b;
static struct rht_core core;
static uint8_t last_flags; /* of the latest record run_event() made */

static void
log_xfer(char kind, uint8_t cmd, int err)
{
	if (b.n < MAX_XFERS)
		b.x[b.n] = (struct xfer) { kind, cmd, err };
	b.n++;
}

static int
bus_write(void *arg, uint8_t addr, const uint8_t *buf, size_t len)
{
	struct bus *bp = arg;
	int err;

	if (len == 1 && bp->nack_cmd == buf[0]) {
		err = EIO;
	} else {
		err = sim_write(&bp->sim, addr, buf, len);
		/* The sensor took it, but the reply was lost on the way. */
		if (err == 0 && len == 1 && bp->lost_cmd == buf[0])
			err = ETIMEDOUT;
	}
	log_xfer('W', len > 0 ? buf[0] : 0, err);
	return (err);
}

static int
bus_read(void *arg, uint8_t addr, uint8_t *buf, size_t len)
{
	struct bus *bp = arg;
	int err;

	if (bp->nack_reads > 0) {
		bp->nack_reads--;
		err = EIO;
	} else {
		err = sim_read(&bp->sim, addr, buf, len);
	}
	log_xfer('R', 0, err);
	return (err);
}

static void
bus_delay_us(void *arg, uint32_t us)
{
	sim_delay_us(&((struct bus *)arg)->sim, us);
}

static uint64_t
bus_now_ns(void *arg)
{
	return (sim_now_ns(&((struct bus *)arg)->sim));
}

static const struct rht_bus_ops ops = {
	.write = bus_write,
	.read = bus_read,
	.delay_us = bus_delay_us,
	.now_ns = bus_now_ns,
};

/* The core logs through the driver's rht_log(); the tests keep the text. */
static char log_text[160];
static int log_lines;

void
rht_log(int level, const char *fmt, ...)
{
	va_list ap;

	(void)level;
	va_start(ap, fmt);
	vsnprintf(log_text, sizeof(log_text), fmt, ap);
	va_end(ap);
	log_lines++;
}

/* A fresh simulated sensor at 0x44 and a core bound to it. */
static void
setup(void)
{
	memset(&b, 0, sizeof(b));
	sim_init(&b.sim);
	b.nack_cmd = -1;
	b.lost_cmd = -1;
	log_text[0] = '\0';
	log_lines = 0;
	T_EQ_U32(rht_core_init(&core, &ops, &b, SIM_ADDR), 0);
}

/* setup(), then a bring-up that must work; the log starts empty. */
static void
setup_started(void)
{
	struct rht_record rec;

	setup();
	T_EQ_U32(rht_core_start(&core, &rec), 0);
	b.n = 0;
}

/* Every test ends here: the driver broke no rule of the sensor. */
static void
no_rule_broken(void)
{
	if (!T_EQ_U32(b.sim.rule_violations, 0))
		t_diag("last rule broken: %s", b.sim.last_rule);
}

/* Transfer i was a write of cmd with result err. */
static void
check_write(size_t i, uint8_t cmd, int err)
{
	if (!T_ASSERT(i < b.n))
		return;
	if (!T_EQ_U32(b.x[i].kind, 'W') || !T_EQ_U32(b.x[i].cmd, cmd) ||
	    !T_EQ_U32(b.x[i].err, err))
		t_diag("transfer %lu", (unsigned long)i);
}

/* Transfer i was a read with result err. */
static void
check_read(size_t i, int err)
{
	if (!T_ASSERT(i < b.n))
		return;
	if (!T_EQ_U32(b.x[i].kind, 'R') || !T_EQ_U32(b.x[i].err, err))
		t_diag("transfer %lu", (unsigned long)i);
}

/*
 * Within the simulator's rounding to whole ticks and its noise of up to
 * noise ticks. A tick is 2.7 m-degC and 1.9 m-%RH.
 */
static void
check_near(const struct rht_record *rec, int32_t mc, int32_t mpct,
    int32_t noise)
{
	T_ASSERT(
	    rec->t_mc >= mc - 2 - 3 * noise && rec->t_mc <= mc + 2 + 3 * noise);
	T_ASSERT(rec->rh_mpct >= mpct - 1 - 2 * noise &&
	    rec->rh_mpct <= mpct + 1 + 2 * noise);
}

static void
check_air(const struct rht_record *rec, int32_t mc, int32_t mpct)
{
	check_near(rec, mc, mpct, 0);
}

static void
advance_ms(uint64_t ms)
{
	sim_advance_us(&b.sim, ms * 1000);
}

static void
test_config(void)
{
	struct rht_config cfg;
	struct rht_core c;

	rht_core_default_config(&cfg);
	T_EQ_U32(cfg.size, sizeof(cfg));
	T_EQ_U32(cfg.period_ms, 1000);
	T_EQ_U32(cfg.precision, RHT_PREC_HIGH);
	T_EQ_U32(rht_core_cfg_check(&cfg), 0);

	cfg.period_ms = 99;
	T_EQ_U32(rht_core_cfg_check(&cfg), EINVAL);
	cfg.period_ms = 100;
	T_EQ_U32(rht_core_cfg_check(&cfg), 0);
	cfg.period_ms = 3600000;
	T_EQ_U32(rht_core_cfg_check(&cfg), 0);
	cfg.period_ms = 3600001;
	T_EQ_U32(rht_core_cfg_check(&cfg), EINVAL);
	cfg.period_ms = 1000;
	cfg.precision = RHT_PREC_LOW;
	T_EQ_U32(rht_core_cfg_check(&cfg), 0);
	cfg.precision = RHT_PREC_LOW + 1;
	T_EQ_U32(rht_core_cfg_check(&cfg), EINVAL);

	/* A refused configuration changes nothing. */
	setup();
	T_EQ_U32(rht_core_set_config(&core, &cfg), EINVAL);
	T_EQ_U32(core.cfg.precision, RHT_PREC_HIGH);
	T_EQ_U32(core.next_flags, 0);

	T_EQ_U32(rht_core_init(&c, &ops, &b, 0x44), 0);
	T_EQ_U32(rht_core_init(&c, &ops, &b, 0x45), 0);
	T_EQ_U32(rht_core_init(&c, &ops, &b, 0x00), EINVAL);
	T_EQ_U32(rht_core_init(&c, &ops, &b, 0x46), EINVAL);
	T_EQ_U32(b.n, 0);
}

/* Soft reset, serial number, first measurement, in that order. */
static void
test_bringup_order(void)
{
	struct rht_record rec;

	setup();
	memset(&rec, 0xa5, sizeof(rec));
	T_EQ_U32(rht_core_start(&core, &rec), 0);
	T_EQ_U32(b.n, 5);
	check_write(0, CMD_RESET, 0);
	check_write(1, CMD_SERIAL, 0);
	check_read(2, 0);
	check_write(3, CMD_HIGH, 0);
	check_read(4, 0);
	T_ASSERT(core.have_serial);
	T_EQ_U32(core.serial, SIM_SERIAL_DEFAULT);

	/* The measurement's command went out after both 10 ms waits. */
	T_EQ_U64(rec.t_ns, 2 * WAIT_MS * MS_NS + HIGH_TYP_NS);
	T_EQ_U32(rec.seq, 0);
	T_EQ_U32(rec.flags, 0);
	T_EQ_U32(rec.precision, RHT_PREC_HIGH);
	check_air(&rec, SIM_ENV_MC_DEFAULT, SIM_ENV_MPCT_DEFAULT);
	T_EQ_U32(core.stats.i2c_errors, 0);
	T_EQ_U32(log_lines, 0);
	no_rule_broken();
}

/* No answer to the serial number: its errno, and nothing more is sent. */
static void
test_bringup_no_sensor(void)
{
	struct rht_record rec;

	setup();
	b.nack_cmd = CMD_SERIAL;
	T_EQ_U32(rht_core_start(&core, &rec), EIO);
	T_EQ_U32(b.n, 2);
	check_write(0, CMD_RESET, 0);
	check_write(1, CMD_SERIAL, EIO);
	T_EQ_U32(core.err, EIO);
	T_EQ_U32(core.err_step, RHT_HAL_STEP_WRITE);
	T_EQ_U32(core.stats.i2c_errors, 1);
	T_ASSERT(!core.have_serial);
	T_ASSERT(!core.have_temp);
	no_rule_broken();

	/* Unplugged: the reset is refused too, and only counted. */
	setup();
	sim_fault_mute(&b.sim, true);
	T_EQ_U32(rht_core_start(&core, &rec), EIO);
	T_EQ_U32(b.n, 2);
	check_write(0, CMD_RESET, EIO);
	check_write(1, CMD_SERIAL, EIO);
	T_EQ_U32(core.stats.i2c_errors, 2);
	no_rule_broken();

	/* A sensor at another address does not answer at ours. */
	memset(&b, 0, sizeof(b));
	sim_init(&b.sim);
	b.nack_cmd = -1;
	b.lost_cmd = -1;
	T_EQ_U32(rht_core_init(&core, &ops, &b, 0x45), 0);
	T_EQ_U32(rht_core_start(&core, &rec), EIO);
	T_EQ_U32(b.n, 2);
	no_rule_broken();
}

/* A bad CRC on the serial number: asked once more, then EIO. */
static void
test_bringup_serial_crc(void)
{
	struct rht_record rec;

	setup();
	sim_fault_crc(&b.sim, 1);
	T_EQ_U32(rht_core_start(&core, &rec), 0);
	T_EQ_U32(b.n, 7);
	check_write(1, CMD_SERIAL, 0);
	check_read(2, 0);
	check_write(3, CMD_SERIAL, 0);
	check_read(4, 0);
	check_write(5, CMD_HIGH, 0);
	T_EQ_U32(core.serial, SIM_SERIAL_DEFAULT);
	T_EQ_U32(core.stats.crc_errors, 1);
	no_rule_broken();

	setup();
	sim_fault_crc(&b.sim, 2);
	T_EQ_U32(rht_core_start(&core, &rec), EIO);
	T_EQ_U32(b.n, 5);
	T_EQ_U32(core.err, EIO);
	T_EQ_U32(core.err_step, RHT_HAL_STEP_NONE);
	T_EQ_U32(core.stats.crc_errors, 2);
	T_ASSERT(!core.have_serial);
	no_rule_broken();
}

/* Each precision sends its command and labels its record. */
static void
test_precision(void)
{
	static const struct {
		uint32_t prec;
		uint8_t cmd;
		uint64_t typ_ns;
		int32_t noise; /* the simulator's, in ticks */
	} p[] = {
		{ RHT_PREC_HIGH, CMD_HIGH, HIGH_TYP_NS, 0 },
		{ RHT_PREC_MEDIUM, CMD_MEDIUM, MEDIUM_TYP_NS, 1 },
		{ RHT_PREC_LOW, CMD_LOW, LOW_TYP_NS, 2 },
	};
	struct rht_config cfg;
	struct rht_record rec;
	uint64_t t0;
	size_t i;

	setup_started();
	for (i = 0; i < T_NCASES(p); i++) {
		rht_core_default_config(&cfg);
		cfg.precision = p[i].prec;
		T_EQ_U32(rht_core_set_config(&core, &cfg), 0);
		advance_ms(1000);
		b.n = 0;
		t0 = sim_now_ns(&b.sim);
		T_EQ_U32(rht_core_measure(&core, &rec), 0);
		T_EQ_U32(b.n, 2);
		check_write(0, p[i].cmd, 0);
		check_read(1, 0);
		T_EQ_U32(rec.precision, p[i].prec);
		T_EQ_U32(rec.flags, RHT_REC_CONFIG);
		T_EQ_U64(rec.t_ns, t0 + p[i].typ_ns);
		check_near(&rec, SIM_ENV_MC_DEFAULT, SIM_ENV_MPCT_DEFAULT,
		    p[i].noise);

		/* Only the first record after the change says so. */
		advance_ms(1000);
		T_EQ_U32(rht_core_measure(&core, &rec), 0);
		T_EQ_U32(rec.flags, 0);
		T_EQ_U32(rec.precision, p[i].prec);
	}
	no_rule_broken();
}

/* Humidity outside 0 to 100 %RH is kept and flagged. */
static void
test_clamped(void)
{
	struct rht_record rec;

	setup_started();
	sim_set_env(&b.sim, 25000, 104000);
	T_EQ_U32(rht_core_measure(&core, &rec), 0);
	T_EQ_U32(rec.flags, RHT_REC_CLAMPED);
	T_ASSERT(rec.rh_mpct > 100000);
	advance_ms(1000);
	sim_set_env(&b.sim, 25000, 99000);
	T_EQ_U32(rht_core_measure(&core, &rec), 0);
	T_EQ_U32(rec.flags, 0);
	no_rule_broken();
}

/* A bad CRC: measured once more at once; two in a row give EIO. */
static void
test_measure_crc(void)
{
	struct rht_record rec;

	setup_started();
	sim_fault_crc(&b.sim, 1);
	T_EQ_U32(rht_core_measure(&core, &rec), 0);
	T_EQ_U32(b.n, 4);
	check_write(0, CMD_HIGH, 0);
	check_read(1, 0);
	check_write(2, CMD_HIGH, 0);
	check_read(3, 0);
	T_EQ_U32(core.stats.crc_errors, 1);
	check_air(&rec, SIM_ENV_MC_DEFAULT, SIM_ENV_MPCT_DEFAULT);

	advance_ms(1000);
	b.n = 0;
	sim_fault_crc(&b.sim, 2);
	T_EQ_U32(rht_core_measure(&core, &rec), EIO);
	T_EQ_U32(b.n, 4);
	T_EQ_U32(core.stats.crc_errors, 3);
	T_EQ_U32(core.err_step, RHT_HAL_STEP_NONE);
	T_EQ_U32(core.stats.i2c_errors, 0);
	no_rule_broken();
}

/* NACKs on a measurement: counted, the transfer named, no retry. */
static void
test_measure_nack(void)
{
	struct rht_record rec;

	setup_started();
	b.nack_cmd = CMD_HIGH;
	T_EQ_U32(rht_core_measure(&core, &rec), EIO);
	T_EQ_U32(b.n, 1);
	T_EQ_U32(core.err_step, RHT_HAL_STEP_WRITE);
	T_EQ_U32(core.stats.i2c_errors, 1);

	b.nack_cmd = -1;
	b.n = 0;
	b.nack_reads = 1;
	T_EQ_U32(rht_core_measure(&core, &rec), EIO);
	T_EQ_U32(b.n, 2);
	T_EQ_U32(core.err_step, RHT_HAL_STEP_READ);
	T_EQ_U32(core.stats.i2c_errors, 2);
	T_EQ_U32(core.stats.read_retries, 0);

	/* The next period works again. */
	advance_ms(1000);
	T_EQ_U32(rht_core_measure(&core, &rec), 0);
	no_rule_broken();
}

/* A sensor that reset by itself needs nothing: it keeps no settings. */
static void
test_brownout(void)
{
	struct rht_record rec;

	setup_started();
	sim_fault_power_cycle(&b.sim);
	advance_ms(2);
	T_EQ_U32(rht_core_measure(&core, &rec), 0);
	T_EQ_U32(rec.flags, 0);
	T_EQ_U32(b.n, 2);
	no_rule_broken();
}

/* Each power and time sends its own command; others touch nothing. */
static void
test_heater_commands(void)
{
	static const struct {
		uint32_t mw, ms;
		uint8_t cmd;
	} h[] = {
		{ 20, 1000, CMD_H20_1S },
		{ 20, 100, CMD_H20_100MS },
		{ 110, 1000, CMD_H110_1S },
		{ 110, 100, CMD_H110_100MS },
		{ 200, 1000, CMD_H200_1S },
		{ 200, 100, CMD_H200_100MS },
	};
	static const struct {
		uint32_t mw, ms;
	} bad[] = { { 0, 1000 }, { 50, 1000 }, { 20, 0 }, { 20, 500 },
		{ 200, 1100 } };
	struct rht_record rec;
	uint64_t t0;
	size_t i;

	setup_started();
	for (i = 0; i < T_NCASES(bad); i++)
		if (!T_EQ_U32(rht_core_heater(&core, bad[i].mw, bad[i].ms,
				  &rec),
			EINVAL))
			t_diag("%lu mW, %lu ms", (unsigned long)bad[i].mw,
			    (unsigned long)bad[i].ms);
	T_EQ_U32(b.n, 0);

	for (i = 0; i < T_NCASES(h); i++) {
		/* Cool down and wait out the duty limit. */
		advance_ms(20000);
		T_EQ_U32(rht_core_measure(&core, &rec), 0);
		b.n = 0;
		t0 = sim_now_ns(&b.sim);
		if (!T_EQ_U32(rht_core_heater(&core, h[i].mw, h[i].ms, &rec),
			0))
			t_diag("%lu mW, %lu ms", (unsigned long)h[i].mw,
			    (unsigned long)h[i].ms);
		T_EQ_U32(b.n, 2);
		check_write(0, h[i].cmd, 0);
		check_read(1, 0);
		T_EQ_U32(rec.flags, RHT_REC_HEATED);
		T_EQ_U32(rec.precision, RHT_PREC_HIGH);
		T_EQ_U64(rec.t_ns, t0 + h[i].ms * MS_NS + HIGH_TYP_NS);
		/* The sensor read warmer than the air. */
		T_ASSERT(rec.t_mc > SIM_ENV_MC_DEFAULT + 100);
	}
	T_EQ_U32(core.stats.heater_pulses, T_NCASES(h));
	T_EQ_U64(core.stats.heater_ms, 3 * 1000 + 3 * 100);
	T_EQ_U32(core.stats.read_retries, 0);
	no_rule_broken();
}

/*
 * The pulse's record is HEATED, and so are the records made until
 * RHT_CORE_WARM_SHORT_MS or RHT_CORE_WARM_LONG_MS after the pulse
 * ended, however many there are; later ones are not.
 */
static void
test_heater_warm_records(void)
{
	static const struct {
		uint32_t ms, warm_ms;
	} v[] = {
		{ 100, RHT_CORE_WARM_SHORT_MS },
		{ 1000, RHT_CORE_WARM_LONG_MS },
	};
	struct rht_record rec;
	uint64_t warm_end;
	size_t i;

	for (i = 0; i < T_NCASES(v); i++) {
		setup_started();
		T_EQ_U32(rht_core_heater(&core, 20, v[i].ms, &rec), 0);
		T_EQ_U32(rec.flags, RHT_REC_HEATED);
		warm_end = core.heat_end_ns + v[i].warm_ms * MS_NS;
		/* Every 100 ms, up to the last one before the end. */
		while (sim_now_ns(&b.sim) + 100 * MS_NS < warm_end) {
			advance_ms(100);
			T_EQ_U32(rht_core_measure(&core, &rec), 0);
			if (!T_EQ_U32(rec.flags, RHT_REC_HEATED))
				break;
		}
		advance_ms(100);
		T_EQ_U32(rht_core_measure(&core, &rec), 0);
		T_EQ_U32(rec.flags, 0);
		no_rule_broken();
	}

	/* A record long after a pulse is not HEATED, even the first one. */
	setup_started();
	T_EQ_U32(rht_core_heater(&core, 20, 100, &rec), 0);
	advance_ms(60000);
	T_EQ_U32(rht_core_measure(&core, &rec), 0);
	T_EQ_U32(rec.flags, 0);
	no_rule_broken();
}

/* A pulse never shortens the time the records of an earlier one get. */
static void
test_heater_warm_kept(void)
{
	struct rht_record rec;
	uint64_t later;

	setup_started();
	later = sim_now_ns(&b.sim) + 3600000 * MS_NS;
	core.warm_until_ns = later;
	T_EQ_U32(rht_core_heater(&core, 20, 100, &rec), 0);
	T_EQ_U64(core.warm_until_ns, later);
	advance_ms(60000);
	T_EQ_U32(rht_core_measure(&core, &rec), 0);
	T_EQ_U32(rec.flags, RHT_REC_HEATED);
	no_rule_broken();
}

/*
 * A re-init inside the time after a pulse keeps it: the first record
 * after the bring-up is RESTART and HEATED.
 */
static void
test_heater_warm_restart(void)
{
	struct rht_record rec;
	uint64_t until;

	setup_started();
	T_EQ_U32(rht_core_heater(&core, 20, 100, &rec), 0);
	until = core.warm_until_ns;
	advance_ms(1000);
	T_EQ_U32(rht_core_start(&core, &rec), 0);
	T_EQ_U32(rec.flags, RHT_REC_RESTART | RHT_REC_HEATED);
	T_EQ_U64(core.warm_until_ns, until);
	advance_ms(RHT_CORE_WARM_SHORT_MS);
	T_EQ_U32(rht_core_start(&core, &rec), 0);
	T_EQ_U32(rec.flags, RHT_REC_RESTART);
	no_rule_broken();
}

/*
 * At the sensor's maximum times the answer is not ready when Sensirion
 * reads (1.1 s or 110 ms after the command, then up to 8.3 ms more of
 * measurement): the read is tried again, twice here, 5 ms apart.
 */
static void
test_heater_read_retry(void)
{
	static const struct {
		uint32_t ms;
		int32_t mc, mpct;
	} v[] = {
		/*
		 * The simulator's heater model for 20 mW on for 1.1 times
		 * the nominal time, in its default air.
		 */
		{ 1000, 31329, 48584 },
		{ 100, 27884, 50285 },
	};
	struct rht_record rec;
	size_t i;

	for (i = 0; i < T_NCASES(v); i++) {
		setup_started();
		sim_set_timing(&b.sim, SIM_TIMING_MAX);
		T_EQ_U32(rht_core_heater(&core, 20, v[i].ms, &rec), 0);
		T_EQ_U32(b.n, 4);
		check_read(1, EIO);
		check_read(2, EIO);
		check_read(3, 0);
		T_EQ_U32(core.stats.read_retries, 2);
		T_EQ_U32(core.stats.i2c_errors, 0);
		T_EQ_U32(rec.flags, RHT_REC_HEATED);
		check_near(&rec, v[i].mc, v[i].mpct, 1);
		no_rule_broken();
	}

	/* Without the retry the same pulse fails. */
	setup_started();
	sim_set_timing(&b.sim, SIM_TIMING_MAX);
	core.read_retries = 0;
	T_EQ_U32(rht_core_heater(&core, 20, 1000, &rec), EIO);
	T_EQ_U32(core.err_step, RHT_HAL_STEP_READ);
	T_EQ_U32(core.stats.i2c_errors, 1);
	T_EQ_U32(core.stats.heater_pulses, 1);
	no_rule_broken();

	/* A sensor that never answers: three retries, then EIO. */
	setup_started();
	b.nack_reads = 4;
	T_EQ_U32(rht_core_heater(&core, 20, 100, &rec), EIO);
	T_EQ_U32(b.n, 5);
	T_EQ_U32(core.stats.read_retries, 3);
	T_EQ_U32(core.stats.i2c_errors, 1);
	T_EQ_U32(core.stats.heater_pulses, 1);
	no_rule_broken();
}

/* A bad CRC after a pulse is not answered with a second pulse. */
static void
test_heater_crc(void)
{
	struct rht_record rec;

	setup_started();
	sim_fault_crc(&b.sim, 1);
	T_EQ_U32(rht_core_heater(&core, 20, 100, &rec), EIO);
	T_EQ_U32(b.n, 2);
	T_EQ_U32(core.stats.crc_errors, 1);
	T_EQ_U32(core.stats.heater_pulses, 1);
	T_EQ_U32(core.stats.read_retries, 0);
	no_rule_broken();
}

/* A heater command the sensor refused did not heat: no wait after it. */
static void
test_heater_refused(void)
{
	struct rht_record rec;

	setup_started();
	b.nack_cmd = CMD_H20_1S;
	T_EQ_U32(rht_core_heater(&core, 20, 1000, &rec), EIO);
	T_EQ_U32(core.err_step, RHT_HAL_STEP_WRITE);
	T_EQ_U32(core.stats.heater_pulses, 0);
	b.nack_cmd = -1;
	T_EQ_U32(rht_core_heater(&core, 20, 1000, &rec), 0);
	T_EQ_U32(core.stats.heater_pulses, 1);
	no_rule_broken();
}

/*
 * Tries a 20 mW pulse of ms at wait_us after the previous one ended:
 * refused 1 us before, taken at it.
 */
static void
heater_at(uint64_t end_ns, uint64_t wait_us, uint32_t ms)
{
	struct rht_record rec;
	uint64_t at_ns;
	size_t n;

	at_ns = end_ns + wait_us * US_NS;
	if (!T_ASSERT(sim_now_ns(&b.sim) < at_ns))
		return;
	sim_advance_us(&b.sim, (at_ns - sim_now_ns(&b.sim)) / US_NS - 1);
	n = b.n;
	if (!T_EQ_U32(rht_core_heater(&core, 20, ms, &rec), EAGAIN))
		t_diag("%lu ms pulse taken 1 us early", (unsigned long)ms);
	/* Refused before any transfer. */
	T_EQ_U32(b.n, n);
	sim_advance_us(&b.sim, 1);
	if (!T_EQ_U32(rht_core_heater(&core, 20, ms, &rec), 0))
		t_diag("%lu ms pulse refused on time", (unsigned long)ms);
}

/*
 * The duty guard at typical times. The previous pulse counts from its
 * command until its latest possible end, the maximum heater time plus
 * the maximum measurement time: 1.1083 s or 118.3 ms (Table 5 and
 * Table 9), later than Sensirion's read at 1.1 s or 110 ms. The new one
 * may heat for up to 1.1 s or 110 ms. 9 times the longer must pass.
 */
static void
test_guard_duty(void)
{
	struct rht_record rec;
	uint64_t t0;

	setup_started();
	t0 = sim_now_ns(&b.sim);
	T_EQ_U32(rht_core_heater(&core, 20, 1000, &rec), 0);
	T_EQ_U64(core.heat_end_ns, t0 + 1108300 * US_NS);
	/* A second 1 s pulse within 9 s is refused. */
	advance_ms(9000);
	T_EQ_U32(rht_core_heater(&core, 20, 1000, &rec), EAGAIN);
	T_EQ_U32(rht_core_heater(&core, 20, 100, &rec), EAGAIN);
	/*
	 * Long after long, short after long, long after short, short after
	 * long, short after short.
	 */
	heater_at(core.heat_end_ns, 9974700, 1000);
	heater_at(core.heat_end_ns, 9974700, 100);
	heater_at(core.heat_end_ns, 9900000, 1000);
	heater_at(core.heat_end_ns, 9974700, 100);
	heater_at(core.heat_end_ns, 1064700, 100);
	T_EQ_U32(core.stats.heater_pulses, 6);
	no_rule_broken();
}

/*
 * At the sensor's maximum times each pulse takes 10 ms more from command
 * to answer (two read retries), later than its latest end by the
 * datasheet, and the guard's wait follows the answer. Pulses
 * as early as it allows break no duty rule of the simulator, which
 * counts the real heater time.
 */
static void
test_guard_duty_max(void)
{
	struct rht_record rec;
	int i;

	setup_started();
	sim_set_timing(&b.sim, SIM_TIMING_MAX);
	T_EQ_U32(rht_core_heater(&core, 20, 1000, &rec), 0);
	T_EQ_U64(core.heat_end_ns - core.heat_start_ns, 1110 * MS_NS);
	for (i = 0; i < 4; i++)
		heater_at(core.heat_end_ns, 9990000, 1000);
	heater_at(core.heat_end_ns, 9990000, 100);
	heater_at(core.heat_end_ns, 1080000, 100);
	heater_at(core.heat_end_ns, 9900000, 1000);
	T_EQ_U32(core.stats.heater_pulses, 8);
	T_EQ_U32(b.sim.heater_pulses, 8);
	no_rule_broken();
}

/* No pulse above 65 degC, nor without a temperature. */
static void
test_guard_temp(void)
{
	struct rht_record rec;

	/* Not started: no temperature yet. */
	setup();
	T_EQ_U32(rht_core_heater(&core, 20, 100, &rec), ERANGE);
	T_EQ_U32(b.n, 0);
	no_rule_broken();

	setup_started();
	sim_set_env(&b.sim, 66000, 20000);
	T_EQ_U32(rht_core_measure(&core, &rec), 0);
	b.n = 0;
	T_EQ_U32(rht_core_heater(&core, 20, 100, &rec), ERANGE);
	T_EQ_U32(b.n, 0);
	T_EQ_U32(core.stats.heater_pulses, 0);

	advance_ms(1000);
	sim_set_env(&b.sim, 64000, 20000);
	T_EQ_U32(rht_core_measure(&core, &rec), 0);
	T_EQ_U32(rht_core_heater(&core, 20, 100, &rec), 0);
	no_rule_broken();

	/* The limit itself, on the latest record's temperature. */
	setup_started();
	core.last_t_mc = 65001;
	T_EQ_U32(rht_core_heater(&core, 20, 100, &rec), ERANGE);
	core.last_t_mc = 65000;
	T_EQ_U32(rht_core_heater(&core, 20, 100, &rec), 0);
	no_rule_broken();
}

/*
 * The reading at the end of a pulse is the temperature the guard checks
 * next: after a strong pulse the sensor reads above 65 degC, and the
 * next pulse waits for a periodic record at the air temperature.
 */
static void
test_guard_heated_temp(void)
{
	struct rht_record rec;

	setup_started();
	T_EQ_U32(rht_core_heater(&core, 200, 1000, &rec), 0);
	T_ASSERT(rec.t_mc > 65000);
	/* Past the duty wait, with no periodic record between. */
	advance_ms(10000);
	b.n = 0;
	T_EQ_U32(rht_core_heater(&core, 20, 100, &rec), ERANGE);
	T_EQ_U32(b.n, 0);
	/* Long enough for the last of the warmth to fade. */
	advance_ms(90000);
	T_EQ_U32(rht_core_measure(&core, &rec), 0);
	check_air(&rec, SIM_ENV_MC_DEFAULT, SIM_ENV_MPCT_DEFAULT);
	T_EQ_U32(rht_core_heater(&core, 20, 100, &rec), 0);
	no_rule_broken();
}

/*
 * A heater command the sensor took although the bus reported another
 * error than a missing acknowledge (a timeout, say): the sensor heats
 * and measures, so the guard and the skipped periods must count the
 * pulse until its latest possible end, the maximum heater time plus the
 * maximum measurement time (SHT4x datasheet, Table 5 and Table 9).
 */
static void
test_heater_write_lost(void)
{
	struct rht_record rec;
	uint64_t t0, end;

	setup_started();
	sim_set_timing(&b.sim, SIM_TIMING_MAX);
	b.lost_cmd = CMD_H20_1S;
	t0 = sim_now_ns(&b.sim);
	T_EQ_U32(rht_core_heater(&core, 20, 1000, &rec), ETIMEDOUT);
	b.lost_cmd = -1;
	T_EQ_U32(b.sim.heater_pulses, 1);
	T_EQ_U32(core.err_step, RHT_HAL_STEP_WRITE);
	T_EQ_U32(core.stats.heater_pulses, 1);
	T_EQ_U32(core.stats.i2c_errors, 1);
	end = t0 + (1100000 + 8300) * US_NS;
	T_EQ_U64(core.heat_start_ns, t0);
	T_EQ_U64(core.heat_end_ns, end);

	/* Periods due while the sensor may still work are skipped. */
	T_ASSERT(rht_core_skip_due(&core, t0 + 1000 * MS_NS));
	T_ASSERT(rht_core_skip_due(&core, end - 1));
	T_ASSERT(!rht_core_skip_due(&core, end));

	/* A short pulse waits 9 times the long one's latest length. */
	advance_ms(990);
	T_EQ_U32(rht_core_heater(&core, 20, 100, &rec), EAGAIN);
	heater_at(end, 9 * (1100000 + 8300), 100);
	T_EQ_U32(core.stats.heater_pulses, 2);
	no_rule_broken();
}

/* A period due while a pulse ran is skipped, one due after it is not. */
static void
test_skip_due(void)
{
	struct rht_record rec;
	uint64_t t0;

	setup_started();
	T_ASSERT(!rht_core_skip_due(&core, sim_now_ns(&b.sim)));
	t0 = sim_now_ns(&b.sim);
	T_EQ_U32(rht_core_heater(&core, 20, 1000, &rec), 0);
	T_ASSERT(!rht_core_skip_due(&core, t0 - 1));
	T_ASSERT(rht_core_skip_due(&core, t0));
	T_ASSERT(rht_core_skip_due(&core, t0 + 500 * MS_NS));
	T_ASSERT(rht_core_skip_due(&core, core.heat_end_ns - 1));
	T_ASSERT(!rht_core_skip_due(&core, core.heat_end_ns));
	T_EQ_U32(core.stats.skipped, 3);
	no_rule_broken();
}

/* A re-init marks its record; a new serial number is counted. */
static void
test_reinit_swap(void)
{
	struct rht_record rec;

	setup_started();
	advance_ms(1000);
	T_EQ_U32(rht_core_start(&core, &rec), 0);
	T_EQ_U32(rec.flags, RHT_REC_RESTART);
	T_EQ_U32(core.stats.sensor_changes, 0);
	T_EQ_U32(log_lines, 0);

	advance_ms(1000);
	sim_fault_swap(&b.sim, 0x12345678);
	advance_ms(2);
	T_EQ_U32(rht_core_start(&core, &rec), 0);
	T_EQ_U32(rec.flags, RHT_REC_RESTART);
	T_EQ_U32(core.stats.sensor_changes, 1);
	T_EQ_U32(core.serial, 0x12345678);
	T_EQ_U32(log_lines, 1);
	T_ASSERT(strstr(log_text, "sensor changed") != NULL);

	/* The flag waits for the record when the measurement fails. */
	advance_ms(1000);
	b.nack_cmd = CMD_HIGH;
	T_EQ_U32(rht_core_start(&core, &rec), EIO);
	b.nack_cmd = -1;
	advance_ms(1000);
	T_EQ_U32(rht_core_measure(&core, &rec), 0);
	T_EQ_U32(rec.flags, RHT_REC_RESTART);
	no_rule_broken();
}

/*
 * Carries out the actions for one event the way the thread that talks
 * to the sensor does, and feeds each result back. Returns the log lines
 * asked for; *made says whether a record came.
 */
static unsigned int
run_event(struct rht_sm *sm, enum rht_sm_event ev, bool *made)
{
	struct rht_record rec;
	unsigned int act, logs;

	logs = 0;
	*made = false;
	act = rht_sm_event(sm, ev);
	while (act != 0) {
		if ((act & RHT_ACT_LOG) != 0)
			logs++;
		if ((act & RHT_ACT_MEASURE) != 0) {
			*made = rht_core_measure(&core, &rec) == 0;
			act = rht_sm_event(sm,
			    *made ? RHT_EV_MEAS_OK : RHT_EV_MEAS_FAIL);
		} else if ((act & RHT_ACT_START) != 0) {
			*made = rht_core_start(&core, &rec) == 0;
			act = rht_sm_event(sm,
			    *made ? RHT_EV_START_OK : RHT_EV_START_FAIL);
		} else {
			act = 0;
		}
		if (*made)
			last_flags = rec.flags;
	}
	return (logs);
}

/* One second on: the period timer and the tick both fire. */
static unsigned int
second(struct rht_sm *sm, bool *made)
{
	bool tick_made;
	unsigned int logs;

	advance_ms(1000);
	logs = run_event(sm, RHT_EV_PERIOD, made);
	logs += run_event(sm, RHT_EV_TICK, &tick_made);
	*made = *made || tick_made;
	return (logs);
}

/*
 * The state machine and the core together on the simulated sensor:
 * start-up without a sensor, the sensor plugged in, a lost read, a
 * brown-out, an outage during which the sensor is swapped.
 */
static void
test_recovery(void)
{
	struct rht_record rec;
	struct rht_sm sm;
	unsigned int logs;
	bool made;
	int i;

	setup();
	rht_sm_init(&sm);
	sim_fault_mute(&b.sim, true);
	T_EQ_U32(rht_core_start(&core, &rec), EIO);
	T_EQ_U32(rht_sm_event(&sm, RHT_EV_START_FAIL), RHT_ACT_LOG);
	T_EQ_U32(second(&sm, &made), 0);
	T_ASSERT(!made);

	/* Plugged in: the next tick brings it up, as a first start. */
	sim_fault_mute(&b.sim, false);
	T_EQ_U32(second(&sm, &made), 1);
	T_ASSERT(made);
	T_EQ_U32(last_flags, 0);
	T_EQ_U32(sm.state, RHT_SM_RUN);

	/* A lost read and a brown-out change nothing. */
	b.nack_reads = 1;
	T_EQ_U32(second(&sm, &made), 0);
	T_ASSERT(!made);
	sim_fault_power_cycle(&b.sim);
	T_EQ_U32(second(&sm, &made), 0);
	T_ASSERT(made);
	T_EQ_U32(last_flags, 0);
	T_EQ_U32(sm.state, RHT_SM_RUN);

	/* Unplugged: three failed periods, then RECOVERY. */
	sim_fault_mute(&b.sim, true);
	logs = 0;
	for (i = 0; i < RHT_SM_FAILS; i++)
		logs += second(&sm, &made);
	T_EQ_U32(logs, 1);
	T_EQ_U32(sm.state, RHT_SM_RECOVERY);
	for (i = 0; i < 3; i++)
		T_EQ_U32(second(&sm, &made), 0);

	/* Another sensor plugged in: back, restarted, the change counted. */
	sim_fault_swap(&b.sim, 0x12345678);
	sim_fault_mute(&b.sim, false);
	T_EQ_U32(second(&sm, &made), 1);
	T_ASSERT(made);
	T_EQ_U32(last_flags, RHT_REC_RESTART);
	T_EQ_U32(sm.state, RHT_SM_RUN);
	T_EQ_U32(core.stats.sensor_changes, 1);
	T_EQ_U32(sm.recoveries, 2);
	T_EQ_U32(second(&sm, &made), 0);
	T_ASSERT(made);
	T_EQ_U32(last_flags, 0);
	no_rule_broken();
}

static const struct t_case cases[] = {
	T_CASE(test_config),
	T_CASE(test_bringup_order),
	T_CASE(test_bringup_no_sensor),
	T_CASE(test_bringup_serial_crc),
	T_CASE(test_precision),
	T_CASE(test_clamped),
	T_CASE(test_measure_crc),
	T_CASE(test_measure_nack),
	T_CASE(test_brownout),
	T_CASE(test_heater_commands),
	T_CASE(test_heater_warm_records),
	T_CASE(test_heater_warm_kept),
	T_CASE(test_heater_warm_restart),
	T_CASE(test_heater_read_retry),
	T_CASE(test_heater_crc),
	T_CASE(test_heater_refused),
	T_CASE(test_heater_write_lost),
	T_CASE(test_guard_heated_temp),
	T_CASE(test_guard_duty),
	T_CASE(test_guard_duty_max),
	T_CASE(test_guard_temp),
	T_CASE(test_skip_due),
	T_CASE(test_reinit_swap),
	T_CASE(test_recovery),
};

int
main(void)
{
	return (t_main(cases, T_NCASES(cases)));
}
