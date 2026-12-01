/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of src/rht_hal.c together with Sensirion's driver, on a mock bus
 * that records every transfer and every wait. The expected bytes are the
 * SHT4x commands and CRCs of the datasheet (section 4.4, Table 7 and
 * Table 8), written out here, not taken from the code under test.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "rht_bus.h"
#include "rht_hal.h"
#include "rht_units.h"
#include "sensirion_common.h"
#include "sensirion_i2c.h"
#include "sensirion_i2c_hal.h"
#include "sht4x_i2c.h"
#include "t.h"

#define ADDR	   0x44 /* SHT4x address on the Adafruit 4885 board */
#define ANSWER_LEN 6	/* two words, each with its CRC byte */
#define MAX_EVENTS 8
#define MAX_BYTES  8

enum ev_kind { EV_WRITE, EV_READ, EV_DELAY };

struct ev {
	enum ev_kind kind;
	uint8_t addr;
	size_t len;
	uint8_t buf[MAX_BYTES]; /* the bytes written */
	uint32_t us;		/* the wait */
};

struct mock {
	struct ev ev[MAX_EVENTS];
	size_t nev;
	bool overflow;
	uint8_t answer[ANSWER_LEN]; /* what each read returns */
	int write_err;		    /* errno each write returns */
	int read_err;		    /* errno each read returns */
};

static struct mock m;

static struct ev *
mock_event(struct mock *mk, enum ev_kind kind)
{
	struct ev *e;

	if (mk->nev == MAX_EVENTS) {
		mk->overflow = true;
		return (NULL);
	}
	e = &mk->ev[mk->nev++];
	memset(e, 0, sizeof(*e));
	e->kind = kind;
	return (e);
}

static int
mock_write(void *arg, uint8_t addr, const uint8_t *buf, size_t len)
{
	struct mock *mk = arg;
	struct ev *e;

	e = mock_event(mk, EV_WRITE);
	if (e != NULL) {
		e->addr = addr;
		e->len = len;
		memcpy(e->buf, buf, len < MAX_BYTES ? len : MAX_BYTES);
	}
	return (mk->write_err);
}

static int
mock_read(void *arg, uint8_t addr, uint8_t *buf, size_t len)
{
	struct mock *mk = arg;
	struct ev *e;

	e = mock_event(mk, EV_READ);
	if (e != NULL) {
		e->addr = addr;
		e->len = len;
	}
	if (mk->read_err != 0)
		return (mk->read_err);
	memset(buf, 0, len);
	memcpy(buf, mk->answer, len < ANSWER_LEN ? len : ANSWER_LEN);
	return (0);
}

static void
mock_delay_us(void *arg, uint32_t us)
{
	struct mock *mk = arg;
	struct ev *e;

	e = mock_event(mk, EV_DELAY);
	if (e != NULL)
		e->us = us;
}

static uint64_t
mock_now_ns(void *arg)
{
	(void)arg;
	return (0);
}

static const struct rht_bus_ops mock_ops = {
	.write = mock_write,
	.read = mock_read,
	.delay_us = mock_delay_us,
	.now_ns = mock_now_ns,
};

/* A good answer: ticks 0xBEEF and 0x0A06 with their CRCs (DS Table 7). */
static const uint8_t good_answer[ANSWER_LEN] = { 0xBE, 0xEF, 0x92, 0x0A, 0x06,
	0xC9 };

/* Fresh mock with a good answer, bound, Sensirion's driver at 0x44. */
static void
setup(void)
{
	memset(&m, 0, sizeof(m));
	memcpy(m.answer, good_answer, ANSWER_LEN);
	rht_hal_bind(&mock_ops, &m);
	sht4x_init(ADDR);
}

/*
 * CRC-8 of one word: polynomial 0x31, initial value 0xFF, no reflection,
 * no final XOR (SHT4x datasheet, section 4.4, Table 7). Written out here
 * so the test does not depend on Sensirion's CRC.
 */
static uint8_t
crc8(uint16_t word)
{
	uint8_t data[2] = { (uint8_t)(word >> 8), (uint8_t)word };
	uint8_t crc = 0xFF;
	int i, bit;

	for (i = 0; i < 2; i++) {
		crc ^= data[i];
		for (bit = 0; bit < 8; bit++)
			crc = (crc & 0x80) != 0 ? (uint8_t)((crc << 1) ^ 0x31) :
						  (uint8_t)(crc << 1);
	}
	return (crc);
}

static void
set_answer(uint16_t w0, uint16_t w1)
{
	m.answer[0] = (uint8_t)(w0 >> 8);
	m.answer[1] = (uint8_t)w0;
	m.answer[2] = crc8(w0);
	m.answer[3] = (uint8_t)(w1 >> 8);
	m.answer[4] = (uint8_t)w1;
	m.answer[5] = crc8(w1);
}

/* Each Sensirion call the driver uses, with one signature for the table. */
static uint16_t got_t, got_rh;
static uint32_t got_serial;

static int16_t
do_high(void)
{
	return (sht4x_measure_high_precision_ticks(&got_t, &got_rh));
}

static int16_t
do_medium(void)
{
	return (sht4x_measure_medium_precision_ticks(&got_t, &got_rh));
}

static int16_t
do_low(void)
{
	return (sht4x_measure_lowest_precision_ticks(&got_t, &got_rh));
}

static int16_t
do_serial(void)
{
	return (sht4x_serial_number(&got_serial));
}

static int16_t
do_reset(void)
{
	return (sht4x_soft_reset());
}

static int16_t
do_heat_200_long(void)
{
	return (
	    sht4x_activate_highest_heater_power_long_ticks(&got_t, &got_rh));
}

static int16_t
do_heat_200_short(void)
{
	return (
	    sht4x_activate_highest_heater_power_short_ticks(&got_t, &got_rh));
}

static int16_t
do_heat_110_long(void)
{
	return (sht4x_activate_medium_heater_power_long_ticks(&got_t, &got_rh));
}

static int16_t
do_heat_110_short(void)
{
	return (
	    sht4x_activate_medium_heater_power_short_ticks(&got_t, &got_rh));
}

static int16_t
do_heat_20_long(void)
{
	return (sht4x_activate_lowest_heater_power_long_ticks(&got_t, &got_rh));
}

static int16_t
do_heat_20_short(void)
{
	return (
	    sht4x_activate_lowest_heater_power_short_ticks(&got_t, &got_rh));
}

/*
 * Every command: its byte (SHT4x datasheet, Table 8), the wait Sensirion
 * puts between the command and the answer, and whether an answer is
 * read. The soft reset has no answer.
 */
static const struct cmd_case {
	const char *name;
	int16_t (*fn)(void);
	uint8_t cmd;
	uint32_t wait_us;
	bool answer;
} cmd_cases[] = {
	{ "measure high", do_high, 0xFD, 10000, true },
	{ "measure medium", do_medium, 0xF6, 5000, true },
	{ "measure low", do_low, 0xE0, 2000, true },
	{ "serial number", do_serial, 0x89, 10000, true },
	{ "soft reset", do_reset, 0x94, 10000, false },
	{ "heater 200 mW 1 s", do_heat_200_long, 0x39, 1100000, true },
	{ "heater 200 mW 0.1 s", do_heat_200_short, 0x32, 110000, true },
	{ "heater 110 mW 1 s", do_heat_110_long, 0x2F, 1100000, true },
	{ "heater 110 mW 0.1 s", do_heat_110_short, 0x24, 110000, true },
	{ "heater 20 mW 1 s", do_heat_20_long, 0x1E, 1100000, true },
	{ "heater 20 mW 0.1 s", do_heat_20_short, 0x15, 110000, true },
};

/*
 * Each command is one byte written to 0x44, then Sensirion's wait, then
 * one 6-byte read from 0x44: nothing else reaches the bus.
 */
static void
test_command_bytes(void)
{
	const struct cmd_case *c;
	size_t i;
	bool ok;

	for (i = 0; i < T_NCASES(cmd_cases); i++) {
		c = &cmd_cases[i];
		setup();
		ok = T_EQ_U32(c->fn(), NO_ERROR);
		ok &= T_EQ_U32(m.nev, c->answer ? 3 : 2);
		ok &= T_ASSERT(!m.overflow);
		if (m.nev >= 2) {
			ok &= T_EQ_U32(m.ev[0].kind, EV_WRITE);
			ok &= T_EQ_U32(m.ev[0].addr, ADDR);
			ok &= T_EQ_U32(m.ev[0].len, 1);
			ok &= T_EQ_U32(m.ev[0].buf[0], c->cmd);
			ok &= T_EQ_U32(m.ev[1].kind, EV_DELAY);
			ok &= T_EQ_U32(m.ev[1].us, c->wait_us);
		}
		if (c->answer && m.nev >= 3) {
			ok &= T_EQ_U32(m.ev[2].kind, EV_READ);
			ok &= T_EQ_U32(m.ev[2].addr, ADDR);
			ok &= T_EQ_U32(m.ev[2].len, ANSWER_LEN);
		}
		if (!ok)
			t_diag("command: %s", c->name);
	}
}

/* An answer with good CRCs gives its ticks; no error is stored. */
static void
test_answer_ticks(void)
{
	int err;
	enum rht_hal_step step;

	setup();
	T_EQ_U32(do_high(), NO_ERROR);
	T_EQ_U32(got_t, 0xBEEF);
	T_EQ_U32(got_rh, 0x0A06);

	setup();
	set_answer(0x0000, 0xFFFF);
	/*
	 * CRC(0x0000) = 0x81 and CRC(0xFFFF) = 0xAC, worked out from the
	 * definition in Table 7: this also checks crc8() above.
	 */
	T_EQ_U32(m.answer[2], 0x81);
	T_EQ_U32(m.answer[5], 0xAC);
	T_EQ_U32(do_low(), NO_ERROR);
	T_EQ_U32(got_t, 0x0000);
	T_EQ_U32(got_rh, 0xFFFF);

	/* A serial number: the first word is the high half. */
	setup();
	m.answer[0] = 0x12;
	m.answer[1] = 0x34;
	m.answer[2] = 0x37;
	m.answer[3] = 0x56;
	m.answer[4] = 0x78;
	m.answer[5] = 0x7D;
	T_EQ_U32(do_serial(), NO_ERROR);
	T_EQ_U32(got_serial, 0x12345678);

	rht_hal_take_err(&err, &step);
	T_EQ_U32(err, 0);
	T_EQ_U32(step, RHT_HAL_STEP_NONE);
}

/*
 * A wrong CRC in either word gives CRC_ERROR. The transfer itself worked,
 * so no errno is stored.
 */
static void
test_answer_bad_crc(void)
{
	int err;
	enum rht_hal_step step;
	size_t pos;

	for (pos = 2; pos < ANSWER_LEN; pos += 3) {
		setup();
		m.answer[pos] ^= 0x01;
		if (!T_EQ_U32(do_high(), CRC_ERROR))
			t_diag("CRC byte %zu", pos);
		rht_hal_take_err(&err, &step);
		T_EQ_U32(err, 0);
		T_EQ_U32(step, RHT_HAL_STEP_NONE);
	}

	/* A data bit flipped, CRC unchanged. */
	setup();
	m.answer[4] ^= 0x80;
	T_EQ_U32(do_serial(), CRC_ERROR);
}

/* EIO on the write is a NACK; Sensirion then neither waits nor reads. */
static void
test_write_nack(void)
{
	int err;
	enum rht_hal_step step;

	setup();
	m.write_err = EIO;
	T_EQ_U32(do_high(), I2C_NACK_ERROR);
	T_EQ_U32(m.nev, 1);
	rht_hal_take_err(&err, &step);
	T_EQ_U32(err, EIO);
	T_EQ_U32(step, RHT_HAL_STEP_WRITE);
	T_ASSERT(strcmp(rht_hal_step_name(step), "write") == 0);
}

/* EIO on the read is a NACK too: the sensor was still busy. */
static void
test_read_nack(void)
{
	int err;
	enum rht_hal_step step;

	setup();
	m.read_err = EIO;
	T_EQ_U32(do_high(), I2C_NACK_ERROR);
	T_EQ_U32(m.nev, 3);
	rht_hal_take_err(&err, &step);
	T_EQ_U32(err, EIO);
	T_EQ_U32(step, RHT_HAL_STEP_READ);
	T_ASSERT(strcmp(rht_hal_step_name(step), "read") == 0);
}

/* Any other errno is a bus error, and that errno is kept. */
static void
test_other_errno(void)
{
	int err;
	enum rht_hal_step step;

	setup();
	m.write_err = ETIMEDOUT;
	T_EQ_U32(do_reset(), I2C_BUS_ERROR);
	rht_hal_take_err(&err, &step);
	T_EQ_U32(err, ETIMEDOUT);
	T_EQ_U32(step, RHT_HAL_STEP_WRITE);

	setup();
	m.read_err = EAGAIN;
	T_EQ_U32(do_serial(), I2C_BUS_ERROR);
	rht_hal_take_err(&err, &step);
	T_EQ_U32(err, EAGAIN);
	T_EQ_U32(step, RHT_HAL_STEP_READ);
}

/*
 * When two calls fail, the first errno and step are kept until they are
 * taken; taking them clears them.
 */
static void
test_first_err_kept(void)
{
	int err;
	enum rht_hal_step step;

	setup();
	m.write_err = ETIMEDOUT;
	T_EQ_U32(do_reset(), I2C_BUS_ERROR);
	m.write_err = 0;
	m.read_err = EIO;
	T_EQ_U32(do_serial(), I2C_NACK_ERROR);
	rht_hal_take_err(&err, &step);
	T_EQ_U32(err, ETIMEDOUT);
	T_EQ_U32(step, RHT_HAL_STEP_WRITE);

	rht_hal_take_err(&err, &step);
	T_EQ_U32(err, 0);
	T_EQ_U32(step, RHT_HAL_STEP_NONE);
	T_ASSERT(strcmp(rht_hal_step_name(step), "none") == 0);

	/* After the take, the next failure is stored again. */
	T_EQ_U32(do_serial(), I2C_NACK_ERROR);
	rht_hal_take_err(&err, NULL);
	T_EQ_U32(err, EIO);
	rht_hal_take_err(NULL, &step);
	T_EQ_U32(step, RHT_HAL_STEP_NONE);
}

/* Binding again forgets a stored error. */
static void
test_bind_clears(void)
{
	int err;
	enum rht_hal_step step;

	setup();
	m.write_err = EIO;
	T_EQ_U32(do_reset(), I2C_NACK_ERROR);
	rht_hal_bind(&mock_ops, &m);
	rht_hal_take_err(&err, &step);
	T_EQ_U32(err, 0);
	T_EQ_U32(step, RHT_HAL_STEP_NONE);
}

/* Unbound, transfers fail with ENODEV and waits do nothing. */
static void
test_unbound(void)
{
	int err;
	enum rht_hal_step step;

	setup();
	rht_hal_bind(NULL, NULL);
	T_EQ_U32(do_reset(), I2C_BUS_ERROR);
	rht_hal_take_err(&err, &step);
	T_EQ_U32(err, ENODEV);
	T_EQ_U32(step, RHT_HAL_STEP_WRITE);

	T_EQ_U32(sensirion_i2c_hal_read(ADDR, m.answer, ANSWER_LEN),
	    I2C_BUS_ERROR);
	rht_hal_take_err(&err, &step);
	T_EQ_U32(err, ENODEV);
	T_EQ_U32(step, RHT_HAL_STEP_READ);

	sensirion_i2c_hal_sleep_usec(1000);
	T_EQ_U32(m.nev, 0);
}

/*
 * Nothing reaches the general call address 0x00: a general call reset
 * would reset every device on the bus (SHT4x datasheet, section 4.8).
 */
static void
test_general_call_refused(void)
{
	uint8_t buf[ANSWER_LEN];
	int err;
	enum rht_hal_step step;

	setup();
	T_EQ_U32(sensirion_i2c_general_call_reset(), I2C_BUS_ERROR);
	T_EQ_U32(m.nev, 0);
	rht_hal_take_err(&err, &step);
	T_EQ_U32(err, EINVAL);
	T_EQ_U32(step, RHT_HAL_STEP_WRITE);

	setup();
	T_EQ_U32(sensirion_i2c_hal_read(0x00, buf, ANSWER_LEN), I2C_BUS_ERROR);
	T_EQ_U32(m.nev, 0);
	rht_hal_take_err(&err, &step);
	T_EQ_U32(err, EINVAL);
	T_EQ_U32(step, RHT_HAL_STEP_READ);
}

/* The functions Sensirion's platform layer must have and we leave empty. */
static void
test_select_init_free(void)
{
	setup();
	sensirion_i2c_hal_init();
	T_EQ_U32(sensirion_i2c_hal_select_bus(0), NO_ERROR);
	T_EQ_U32(sensirion_i2c_hal_select_bus(1), NO_ERROR);
	sensirion_i2c_hal_free();
	T_EQ_U32(m.nev, 0);
}

static int64_t
abs64(int64_t v)
{
	return (v < 0 ? -v : v);
}

/*
 * Our units against Sensirion's own conversions, for every tick value
 * through the whole Sensirion path. Sensirion's are approximations
 * (a shift by 13 bits instead of the division by 2^16 - 1): never more
 * than 4 m-degC and 3 m-%RH away from ours.
 */
static void
test_units_vs_sensirion(void)
{
	int32_t sn_t, sn_rh;
	int64_t dt, drh, max_dt, max_drh;
	uint32_t ticks;
	int nfail;

	setup();
	max_dt = max_drh = 0;
	nfail = 0;
	for (ticks = 0; ticks <= UINT16_MAX && nfail < 5; ticks++) {
		m.nev = 0;
		set_answer((uint16_t)ticks, (uint16_t)ticks);
		if (!T_EQ_U32(sht4x_measure_high_precision(&sn_t, &sn_rh),
			NO_ERROR)) {
			nfail++;
			continue;
		}
		dt = abs64((int64_t)rht_temp_mc((uint16_t)ticks) - sn_t);
		drh = abs64((int64_t)rht_rh_mpct((uint16_t)ticks) - sn_rh);
		if (dt > max_dt)
			max_dt = dt;
		if (drh > max_drh)
			max_drh = drh;
		if (!T_ASSERT(dt <= 4) || !T_ASSERT(drh <= 3)) {
			t_diag("ticks %u: ours %d %d, Sensirion %d %d",
			    (unsigned)ticks, (int)rht_temp_mc((uint16_t)ticks),
			    (int)rht_rh_mpct((uint16_t)ticks), (int)sn_t,
			    (int)sn_rh);
			nfail++;
		}
	}
	/* The two differ somewhere, so the comparison really ran. */
	T_ASSERT(max_dt > 0);
	T_ASSERT(max_drh > 0);
}

int
main(void)
{
	static const struct t_case cases[] = {
		T_CASE(test_command_bytes),
		T_CASE(test_answer_ticks),
		T_CASE(test_answer_bad_crc),
		T_CASE(test_write_nack),
		T_CASE(test_read_nack),
		T_CASE(test_other_errno),
		T_CASE(test_first_err_kept),
		T_CASE(test_bind_clears),
		T_CASE(test_unbound),
		T_CASE(test_general_call_refused),
		T_CASE(test_select_init_free),
		T_CASE(test_units_vs_sensirion),
	};

	return (t_main(cases, T_NCASES(cases)));
}
