/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the simulated SHT4x against the SHT4x datasheet: command
 * times, NACK while busy, read once, CRC, serial number, soft reset,
 * heater, every rule and every fault.
 */

#include <errno.h>
#include <string.h>

#include "sht4x_sim.h"
#include "t.h"

#define US_NS 1000ULL

/* Command times in us (SHT4x datasheet, Table 8 and Table 9). */
#define HIGH_TYP_US 6900
#define HIGH_MAX_US 8300

static int
cmd(struct sht4x_sim *s, uint8_t c)
{
	return (sim_write(s, SIM_ADDR, &c, 1));
}

static int
read6(struct sht4x_sim *s, uint8_t *b)
{
	return (sim_read(s, SIM_ADDR, b, SIM_ANSWER_LEN));
}

static uint16_t
word(const uint8_t *b)
{
	return ((uint16_t)(b[0] << 8 | b[1]));
}

/* Both words of an answer carry their right CRC. */
static bool
crcs_ok(const uint8_t *b)
{
	return (sim_crc8(&b[0], 2) == b[2] && sim_crc8(&b[3], 2) == b[5]);
}

/*
 * Sends c, checks that a read is refused 1 us before us has passed and
 * accepted at us, and leaves the answer in b.
 */
static void
check_time(struct sht4x_sim *s, uint8_t c, uint64_t us, uint8_t *b)
{
	T_ASSERT(cmd(s, c) == 0);
	sim_advance_us(s, us - 1);
	if (!T_EQ_U32(read6(s, b), EIO))
		t_diag("command 0x%02x answered before %lu us", c,
		    (unsigned long)us);
	sim_advance_us(s, 1);
	if (!T_EQ_U32(read6(s, b), 0))
		t_diag("command 0x%02x not answered after %lu us", c,
		    (unsigned long)us);
}

static void
test_crc_examples(void)
{
	/*
	 * SHT4x datasheet, Table 7, and values computed with the CRC of
	 * section 4.4.
	 */
	static const struct {
		uint8_t w[2];
		uint8_t crc;
	} v[] = {
		{ { 0xbe, 0xef }, 0x92 },
		{ { 0x00, 0x00 }, 0x81 },
		{ { 0xff, 0xff }, 0xac },
		{ { 0x0a, 0x06 }, 0xc9 },
		{ { 0x08, 0x7a }, 0x95 },
	};
	size_t i;

	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++)
		T_EQ_U32(sim_crc8(v[i].w, 2), v[i].crc);
}

static void
test_serial_golden(void)
{
	static const uint8_t want[] = { 0x0a, 0x06, 0xc9, 0x08, 0x7a, 0x95 };
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	check_time(&s, SIM_CMD_SERIAL, 1000, b);
	T_EQ_BYTES(b, want, sizeof(want));
	T_EQ_U32(s.rule_violations, 0);
}

static void
test_serial_set(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	sim_set_serial(&s, 0x12345678);
	sim_set_timing(&s, SIM_TIMING_MAX);
	check_time(&s, SIM_CMD_SERIAL, 2000, b);
	T_EQ_U32(word(&b[0]), 0x1234);
	T_EQ_U32(word(&b[3]), 0x5678);
	T_ASSERT(crcs_ok(b));
}

static void
test_measure_times(void)
{
	static const struct {
		uint8_t cmd;
		uint32_t typ_us, max_us;
	} v[] = {
		{ SIM_CMD_MEASURE_HIGH, HIGH_TYP_US, HIGH_MAX_US },
		{ SIM_CMD_MEASURE_MEDIUM, 3700, 4500 },
		{ SIM_CMD_MEASURE_LOW, 1300, 1600 },
	};
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];
	size_t i;

	sim_init(&s);
	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		check_time(&s, v[i].cmd, v[i].typ_us, b);
		T_ASSERT(crcs_ok(b));
	}
	sim_set_timing(&s, SIM_TIMING_MAX);
	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		check_time(&s, v[i].cmd, v[i].max_us, b);
		T_ASSERT(crcs_ok(b));
	}
	T_EQ_U32(s.commands, 6);
	T_EQ_U32(s.reads, 6);
	T_EQ_U32(s.nacks, 6);
	T_EQ_U32(s.rule_violations, 0);
}

static void
test_heater_times(void)
{
	static const struct {
		uint8_t cmd;
		uint32_t typ_ms, max_ms;
	} v[] = {
		{ SIM_CMD_HEAT_200MW_1S, 1000, 1100 },
		{ SIM_CMD_HEAT_200MW_100MS, 100, 110 },
		{ SIM_CMD_HEAT_110MW_1S, 1000, 1100 },
		{ SIM_CMD_HEAT_110MW_100MS, 100, 110 },
		{ SIM_CMD_HEAT_20MW_1S, 1000, 1100 },
		{ SIM_CMD_HEAT_20MW_100MS, 100, 110 },
	};
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];
	size_t i;

	sim_init(&s);
	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		/* The pulse, then a high-precision measurement (4.9). */
		check_time(&s, v[i].cmd,
		    (uint64_t)v[i].typ_ms * 1000 + HIGH_TYP_US, b);
		/* Long enough for the duty rule and to cool down. */
		sim_advance_us(&s, 20000000);
	}
	sim_set_timing(&s, SIM_TIMING_MAX);
	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		check_time(&s, v[i].cmd,
		    (uint64_t)v[i].max_ms * 1000 + HIGH_MAX_US, b);
		sim_advance_us(&s, 20000000);
	}
	T_EQ_U32(s.heater_pulses, 12);
	if (!T_EQ_U32(s.rule_violations, 0))
		t_diag("%s", s.last_rule);
}

static void
test_read_once(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	check_time(&s, SIM_CMD_MEASURE_HIGH, HIGH_TYP_US, b);
	T_EQ_U32(read6(&s, b), EIO);
	check_time(&s, SIM_CMD_SERIAL, 1000, b);
	T_EQ_U32(read6(&s, b), EIO);
	T_EQ_U32(s.rule_violations, 0);
}

static void
test_read_nothing_ready(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	T_EQ_U32(read6(&s, b), EIO);
	T_EQ_U32(s.nacks, 1);
	T_EQ_U32(sim_read(&s, SIM_ADDR, b, 0), EINVAL);
	T_EQ_U32(s.rule_violations, 0);
}

static void
test_read_lengths(void)
{
	static const uint8_t serial[] = { 0x0a, 0x06, 0xc9, 0x08, 0x7a, 0x95,
		0xff, 0xff };
	struct sht4x_sim s;
	uint8_t b[8];

	sim_init(&s);
	/* A read may stop after the first word (4.4); the rest is gone. */
	T_ASSERT(cmd(&s, SIM_CMD_SERIAL) == 0);
	sim_advance_us(&s, 1000);
	T_EQ_U32(sim_read(&s, SIM_ADDR, b, 3), 0);
	T_EQ_BYTES(b, serial, 3);
	T_EQ_U32(sim_read(&s, SIM_ADDR, b, 3), EIO);
	/* Past the sixth byte the bus reads high. */
	T_ASSERT(cmd(&s, SIM_CMD_SERIAL) == 0);
	sim_advance_us(&s, 1000);
	T_EQ_U32(sim_read(&s, SIM_ADDR, b, sizeof(b)), 0);
	T_EQ_BYTES(b, serial, sizeof(serial));
}

/* Conversion vectors (SHT4x datasheet, section 4.6) run backwards. */
static void
test_vectors_backwards(void)
{
	static const struct {
		uint16_t ticks;
		int32_t mc, mpct;
	} v[] = {
		{ 0x0000, -45000, -6000 },
		{ 0x0001, -44997, -5998 },
		{ 0x0c49, -36602, -1 },
		{ 0x6666, 25000, 44000 },
		{ 0x8000, 42501, 56501 },
		{ 0xd915, 103398, 99999 },
		{ 0xf5c2, 123001, 114001 },
		{ 0xffff, 130000, 119000 },
	};
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];
	size_t i;

	sim_init(&s);
	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		sim_set_env(&s, v[i].mc, v[i].mpct);
		check_time(&s, SIM_CMD_MEASURE_HIGH, HIGH_TYP_US, b);
		T_EQ_U32(word(&b[0]), v[i].ticks);
		T_EQ_U32(word(&b[3]), v[i].ticks);
		T_ASSERT(crcs_ok(b));
	}
}

static void
test_env_out_of_range(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	sim_set_env(&s, -50000, -7000);
	check_time(&s, SIM_CMD_MEASURE_HIGH, HIGH_TYP_US, b);
	T_EQ_U32(word(&b[0]), 0);
	T_EQ_U32(word(&b[3]), 0);
	sim_set_env(&s, 140000, 130000);
	check_time(&s, SIM_CMD_MEASURE_HIGH, HIGH_TYP_US, b);
	T_EQ_U32(word(&b[0]), 0xffff);
	T_EQ_U32(word(&b[3]), 0xffff);
}

/* High precision is exact; medium and low wander by 1 and 2 ticks. */
static void
test_precision_noise(void)
{
	static const struct {
		uint8_t cmd;
		uint32_t us;
		int32_t amp;
	} v[] = {
		{ SIM_CMD_MEASURE_HIGH, HIGH_TYP_US, 0 },
		{ SIM_CMD_MEASURE_MEDIUM, 3700, 1 },
		{ SIM_CMD_MEASURE_LOW, 1300, 2 },
	};
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];
	int32_t d, lo, hi;
	size_t i, k;

	sim_init(&s);
	/*
	 * 25 degC and 44 %RH are 0x6666 ticks each (SHT4x datasheet,
	 * section 4.6).
	 */
	sim_set_env(&s, 25000, 44000);
	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		lo = hi = 0;
		for (k = 0; k < 50; k++) {
			check_time(&s, v[i].cmd, v[i].us, b);
			T_ASSERT(crcs_ok(b));
			d = (int32_t)word(&b[0]) - 0x6666;
			lo = d < lo ? d : lo;
			hi = d > hi ? d : hi;
			d = (int32_t)word(&b[3]) - 0x6666;
			lo = d < lo ? d : lo;
			hi = d > hi ? d : hi;
		}
		T_EQ_I64(lo, -v[i].amp);
		T_EQ_I64(hi, v[i].amp);
	}
}

static void
test_rule_command_while_busy(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	T_ASSERT(cmd(&s, SIM_CMD_MEASURE_HIGH) == 0);
	sim_advance_us(&s, 1000);
	T_EQ_U32(cmd(&s, SIM_CMD_MEASURE_LOW), EIO);
	T_EQ_U32(s.rule_violations, 1);
	T_ASSERT(strstr(s.last_rule, "while busy") != NULL);
	/* The first command runs on. */
	sim_advance_us(&s, HIGH_TYP_US - 1000);
	T_EQ_U32(read6(&s, b), 0);
	T_EQ_U32(s.commands, 1);
}

static void
test_soft_reset(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	/* Busy for 1 ms (Table 5); no answer to read. */
	T_EQ_U32(cmd(&s, SIM_CMD_SOFT_RESET), 0);
	sim_advance_us(&s, 999);
	T_EQ_U32(cmd(&s, SIM_CMD_MEASURE_HIGH), EIO);
	T_EQ_U32(s.rule_violations, 1);
	sim_advance_us(&s, 1);
	T_EQ_U32(read6(&s, b), EIO);
	check_time(&s, SIM_CMD_MEASURE_HIGH, HIGH_TYP_US, b);

	/* It stops a running command and drops its result (4.8). */
	T_ASSERT(cmd(&s, SIM_CMD_MEASURE_HIGH) == 0);
	sim_advance_us(&s, 1000);
	T_EQ_U32(cmd(&s, SIM_CMD_SOFT_RESET), 0);
	sim_advance_us(&s, 20000);
	T_EQ_U32(read6(&s, b), EIO);

	/* A finished result not read yet is dropped too. */
	T_ASSERT(cmd(&s, SIM_CMD_MEASURE_HIGH) == 0);
	sim_advance_us(&s, HIGH_TYP_US);
	T_EQ_U32(cmd(&s, SIM_CMD_SOFT_RESET), 0);
	sim_advance_us(&s, 1000);
	T_EQ_U32(read6(&s, b), EIO);
	T_EQ_U32(s.rule_violations, 1);
}

static void
test_new_command_drops_result(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	T_ASSERT(cmd(&s, SIM_CMD_SERIAL) == 0);
	sim_advance_us(&s, 1000);
	T_ASSERT(cmd(&s, SIM_CMD_MEASURE_HIGH) == 0);
	sim_advance_us(&s, 1000);
	T_EQ_U32(read6(&s, b), EIO);
	sim_advance_us(&s, HIGH_TYP_US);
	T_EQ_U32(read6(&s, b), 0);
	/* The measurement at 25 degC, not the serial number. */
	T_ASSERT(word(&b[0]) != 0x0a06);
	T_EQ_U32(read6(&s, b), EIO);
}

static void
test_wrong_address(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];
	uint8_t c;

	sim_init(&s);
	c = SIM_CMD_SERIAL;
	T_EQ_U32(sim_write(&s, 0x45, &c, 1), EIO);
	sim_advance_us(&s, 1000);
	T_EQ_U32(sim_read(&s, 0x45, b, sizeof(b)), EIO);
	T_EQ_U32(read6(&s, b), EIO);
	T_EQ_U32(s.commands, 0);
	T_EQ_U32(s.nacks, 3);
	T_EQ_U32(s.rule_violations, 0);
}

static void
test_rule_general_call(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];
	uint8_t c;

	sim_init(&s);
	T_ASSERT(cmd(&s, SIM_CMD_MEASURE_HIGH) == 0);
	/* The general call reset resets the sensor too (4.8). */
	c = SIM_GENERAL_CALL_RESET;
	T_EQ_U32(sim_write(&s, SIM_GENERAL_CALL, &c, 1), 0);
	T_EQ_U32(s.rule_violations, 1);
	T_ASSERT(strstr(s.last_rule, "general call") != NULL);
	sim_advance_us(&s, 999);
	T_EQ_U32(cmd(&s, SIM_CMD_MEASURE_HIGH), EIO);
	sim_advance_us(&s, 20000);
	T_EQ_U32(read6(&s, b), EIO);
	T_EQ_U32(sim_read(&s, SIM_GENERAL_CALL, b, sizeof(b)), EIO);
	T_EQ_U32(s.rule_violations, 3);
}

static void
test_rule_write_length(void)
{
	static const uint8_t two[] = { SIM_CMD_MEASURE_HIGH, 0x00 };
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	T_EQ_U32(sim_write(&s, SIM_ADDR, two, sizeof(two)), EIO);
	T_EQ_U32(s.rule_violations, 1);
	T_ASSERT(strstr(s.last_rule, "2 bytes") != NULL);
	T_EQ_U32(sim_write(&s, SIM_ADDR, two, 0), EIO);
	T_EQ_U32(s.rule_violations, 2);
	sim_advance_us(&s, 20000);
	T_EQ_U32(read6(&s, b), EIO);
	T_EQ_U32(s.commands, 0);
}

static void
test_rule_unknown_command(void)
{
	struct sht4x_sim s;

	sim_init(&s);
	T_EQ_U32(cmd(&s, 0x00), EIO);
	T_EQ_U32(s.rule_violations, 1);
	T_ASSERT(strstr(s.last_rule, "unknown") != NULL);
	T_EQ_U32(s.commands, 0);
}

/*
 * Within tol of want. The expected values of the heater model below were
 * computed apart from the simulator, with floating-point exponentials.
 */
static bool
near(int64_t got, int64_t want, int64_t tol)
{
	if (got >= want - tol && got <= want + tol)
		return (true);
	t_diag("got %lld, want %lld +- %lld", (long long)got, (long long)want,
	    (long long)tol);
	return (false);
}

/* The answer in b, in ticks, within 1 tick of t and rh. */
static void
check_ticks(const uint8_t *b, int32_t t, int32_t rh)
{
	T_ASSERT(near(word(&b[0]), t, 1));
	T_ASSERT(near(word(&b[3]), rh, 1));
	T_ASSERT(crcs_ok(b));
}

/* Ticks of the air the heater tests run in: 25 degC and 50 %RH (4.6). */
#define AIR_T_TICKS  26214
#define AIR_RH_TICKS 29360

static void
test_heater_warms(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	sim_set_env(&s, 25000, 50000);
	check_time(&s, SIM_CMD_MEASURE_HIGH, HIGH_TYP_US, b);
	check_ticks(b, AIR_T_TICKS, AIR_RH_TICKS);

	/* 20 mW for 0.1 s: 2.764 degC warmer, humidity 0.27 %RH up. */
	check_time(&s, SIM_CMD_HEAT_20MW_100MS, 100000 + HIGH_TYP_US, b);
	check_ticks(b, 27249, 29501);
	sim_advance_us(&s, 60000000);
	T_EQ_I64(sim_sensor_mc(&s), 25000);
	check_time(&s, SIM_CMD_MEASURE_HIGH, HIGH_TYP_US, b);
	check_ticks(b, AIR_T_TICKS, AIR_RH_TICKS);

	/*
	 * 200 mW for 1 s (180 mW in the model): 55.993 degC warmer, humidity
	 * 9.96 %RH down. A second later: 6.182 degC warmer, and the humidity
	 * 29.70 %RH down, lower than at the end of the pulse.
	 */
	check_time(&s, SIM_CMD_HEAT_200MW_1S, 1000000 + HIGH_TYP_US, b);
	check_ticks(b, 47183, 24137);
	sim_advance_us(&s, 1000000 - HIGH_TYP_US);
	T_ASSERT(near(sim_sensor_mc(&s), 31182, 2));
	check_time(&s, SIM_CMD_MEASURE_HIGH, HIGH_TYP_US, b);
	check_ticks(b, 28529, 13786);
	sim_advance_us(&s, 60000000);
	T_EQ_I64(sim_sensor_mc(&s), 25000);

	/* The maximum pulse, 1.1 s at 110 mW: 33.228 degC warmer. */
	sim_set_timing(&s, SIM_TIMING_MAX);
	check_time(&s, SIM_CMD_HEAT_110MW_1S, 1100000 + HIGH_MAX_US, b);
	check_ticks(b, 38657, 25462);
	T_EQ_U32(s.rule_violations, 0);
}

/* Rise of the reading in b above air at 28 degC and 75 %RH (4.6). */
static void
rise_28_75(const uint8_t *b, int32_t *mc, int32_t *mpct)
{
	*mc = (int32_t)(-45000 + 175000LL * word(&b[0]) / 65535) - 28000;
	*mpct = (int32_t)(-6000 + 125000LL * word(&b[3]) / 65535) - 75000;
}

/*
 * The heater model against heater pulses read on one SHT40 in air at
 * about 28 degC and 75 %RH, each from the sensor at rest: the rise of
 * the pulse's reading above the readings before it, within 10 % for the
 * temperature and 0.5 %RH for the humidity. The 1 s pulse is one from
 * another run: in the run the model was fitted to, it started while the
 * humidity reading was still low from the 200 mW pulse. Then the tail:
 * the readings 3 s and 10 s after the 200 mW pulse, within 0.05 degC
 * and 0.3 %RH.
 */
static void
test_heater_fit(void)
{
	static const struct {
		uint8_t cmd;
		uint32_t us;
		int32_t mc, mpct; /* rise seen on the sensor */
	} v[] = {
		{ SIM_CMD_HEAT_20MW_100MS, 100000, 2928, 507 },
		{ SIM_CMD_HEAT_110MW_100MS, 100000, 14669, 2290 },
		{ SIM_CMD_HEAT_20MW_1S, 1000000, 6262, -1317 },
		{ SIM_CMD_HEAT_200MW_100MS, 100000, 24760, 3505 },
	};
	static const struct {
		uint32_t after_ms;
		int32_t mc, mpct; /* seen on the sensor after 200 mW */
	} tail[] = {
		{ 3000, 270, -4060 },
		{ 10000, 70, -1056 },
	};
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];
	uint64_t end_ns;
	int32_t mc, mpct;
	size_t i;

	sim_init(&s);
	sim_set_env(&s, 28000, 75000);
	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		if (i > 0)
			sim_advance_us(&s, 60000000);
		check_time(&s, v[i].cmd, v[i].us + HIGH_TYP_US, b);
		rise_28_75(b, &mc, &mpct);
		if (!T_ASSERT(near(mc, v[i].mc, v[i].mc / 10)) ||
		    !T_ASSERT(near(mpct, v[i].mpct, 500)))
			t_diag("command 0x%02x", v[i].cmd);
	}
	/* The 200 mW pulse was the last; it measured at its end. */
	end_ns = sim_now_ns(&s) - HIGH_TYP_US * US_NS;
	for (i = 0; i < sizeof(tail) / sizeof(tail[0]); i++) {
		sim_advance_us(&s,
		    (end_ns + tail[i].after_ms * 1000000ULL - sim_now_ns(&s)) /
			US_NS);
		check_time(&s, SIM_CMD_MEASURE_HIGH, HIGH_TYP_US, b);
		rise_28_75(b, &mc, &mpct);
		if (!T_ASSERT(near(mc, tail[i].mc, 50)) ||
		    !T_ASSERT(near(mpct, tail[i].mpct, 300)))
			t_diag("%lu ms after the pulse",
			    (unsigned long)tail[i].after_ms);
	}
	T_EQ_U32(s.rule_violations, 0);
}

static void
test_soft_reset_stops_heater(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	T_ASSERT(cmd(&s, SIM_CMD_HEAT_200MW_1S) == 0);
	sim_advance_us(&s, 100000);
	T_ASSERT(near(sim_sensor_mc(&s), 49875, 2));
	T_EQ_U32(cmd(&s, SIM_CMD_SOFT_RESET), 0);
	/* The heater is off: the sensor cools as after a 0.1 s pulse. */
	sim_advance_us(&s, 100000);
	T_ASSERT(near(sim_sensor_mc(&s), 33633, 2));
	sim_advance_us(&s, 60000000);
	T_EQ_I64(sim_sensor_mc(&s), 25000);
	T_EQ_U32(read6(&s, b), EIO);
	T_EQ_U32(s.rule_violations, 0);
}

/*
 * Sends 20 mW heater command c at time ms and lets it finish: 1.2 s for
 * a 1 s pulse, 0.2 s for a 0.1 s pulse.
 */
static void
pulse_at(struct sht4x_sim *s, uint8_t c, uint64_t ms)
{
	uint8_t b[SIM_ANSWER_LEN];

	sim_advance_us(s, ms * 1000 - sim_now_ns(s) / US_NS);
	T_EQ_U32(cmd(s, c), 0);
	sim_advance_us(s, c == SIM_CMD_HEAT_20MW_1S ? 1200000 : 200000);
	T_EQ_U32(read6(s, b), 0);
}

static void
test_rule_heater_duty(void)
{
	struct sht4x_sim s;
	uint64_t ms;

	/* 1 s on, then again 9 s later: 2 s in the window [0, 10 s]. */
	sim_init(&s);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 0);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 9000);
	T_EQ_U32(s.rule_violations, 1);
	T_ASSERT(strstr(s.last_rule, "heater on") != NULL);

	/* Typical 1 s pulses every 10 s are 10 %. */
	sim_init(&s);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 0);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 10000);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 20000);
	T_EQ_U32(s.rule_violations, 0);

	/* Maximum 1.1 s pulses: every 11 s is 10 %, every 10 s is not. */
	sim_init(&s);
	sim_set_timing(&s, SIM_TIMING_MAX);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 0);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 11000);
	T_EQ_U32(s.rule_violations, 0);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 21000);
	T_EQ_U32(s.rule_violations, 1);
	T_ASSERT(strstr(s.last_rule, "in the last 11000 ms") != NULL);

	/* A short pulse soon after a long one: the long one sets 10 s. */
	sim_init(&s);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 0);
	pulse_at(&s, SIM_CMD_HEAT_20MW_100MS, 1500);
	T_EQ_U32(s.rule_violations, 1);
	T_ASSERT(strstr(s.last_rule, "in the last 10000 ms") != NULL);

	/*
	 * Short pulses after a long one that ended earlier are still checked
	 * over the long one's 10 s: 1.1 s on in the 10 s up to 2.0 s.
	 */
	sim_init(&s);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 0);
	pulse_at(&s, SIM_CMD_HEAT_20MW_100MS, 1900);
	T_EQ_U32(s.rule_violations, 1);
	T_ASSERT(strstr(s.last_rule,
		     "heater on 1100 ms in the last 10000 ms") != NULL);
	sim_init(&s);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 0);
	for (ms = 2000; ms <= 9000; ms += 1000)
		pulse_at(&s, SIM_CMD_HEAT_20MW_100MS, ms);
	T_EQ_U32(s.rule_violations, 8);

	/* 0.1 s starting 9 s after a 1 s pulse ended: 1 s in 10 s. */
	sim_init(&s);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 0);
	pulse_at(&s, SIM_CMD_HEAT_20MW_100MS, 10000);
	if (!T_EQ_U32(s.rule_violations, 0))
		t_diag("%s", s.last_rule);
	/* The same at maximum timing: 9.9 s after the 1.1 s pulse ended. */
	sim_init(&s);
	sim_set_timing(&s, SIM_TIMING_MAX);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 0);
	pulse_at(&s, SIM_CMD_HEAT_20MW_100MS, 11000);
	if (!T_EQ_U32(s.rule_violations, 0))
		t_diag("%s", s.last_rule);
	/* Then 1.1 s more: 1.21 s on in the 11 s up to 12.4 s. */
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 11300);
	T_EQ_U32(s.rule_violations, 1);

	/* A pulse cut short by a soft reset counts until the reset. */
	sim_init(&s);
	T_ASSERT(cmd(&s, SIM_CMD_HEAT_20MW_1S) == 0);
	sim_advance_us(&s, 100000);
	T_EQ_U32(cmd(&s, SIM_CMD_SOFT_RESET), 0);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 9500);
	T_EQ_U32(s.rule_violations, 0);
	sim_init(&s);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 0);
	pulse_at(&s, SIM_CMD_HEAT_20MW_1S, 9500);
	T_EQ_U32(s.rule_violations, 1);

	/* 0.1 s every second is 10 %; one more pulse is too much. */
	sim_init(&s);
	for (ms = 0; ms <= 10000; ms += 1000)
		pulse_at(&s, SIM_CMD_HEAT_20MW_100MS, ms);
	T_EQ_U32(s.rule_violations, 0);
	pulse_at(&s, SIM_CMD_HEAT_20MW_100MS, 10500);
	T_EQ_U32(s.rule_violations, 1);
}

static void
test_rule_heater_temperature(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	/* Not above 65 degC (4.9). */
	sim_init(&s);
	sim_set_env(&s, 65000, 20000);
	check_time(&s, SIM_CMD_HEAT_20MW_100MS, 100000 + HIGH_TYP_US, b);
	T_EQ_U32(s.rule_violations, 0);
	sim_advance_us(&s, 20000000);
	sim_set_env(&s, 65001, 20000);
	check_time(&s, SIM_CMD_HEAT_20MW_100MS, 100000 + HIGH_TYP_US, b);
	T_EQ_U32(s.rule_violations, 1);
	T_ASSERT(strstr(s.last_rule, "m-degC") != NULL);
}

static void
test_fault_nack(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	sim_fault_nack(&s, 2);
	T_EQ_U32(cmd(&s, SIM_CMD_SERIAL), EIO);
	T_EQ_U32(cmd(&s, SIM_CMD_SERIAL), EIO);
	check_time(&s, SIM_CMD_SERIAL, 1000, b);
	T_EQ_U32(s.commands, 1);
	T_EQ_U32(s.rule_violations, 0);

	/* A refused read leaves the result for the next one. */
	T_ASSERT(cmd(&s, SIM_CMD_SERIAL) == 0);
	sim_advance_us(&s, 1000);
	sim_fault_nack(&s, 1);
	T_EQ_U32(read6(&s, b), EIO);
	T_EQ_U32(read6(&s, b), 0);
}

static void
test_fault_mute(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	T_ASSERT(cmd(&s, SIM_CMD_MEASURE_HIGH) == 0);
	sim_fault_mute(&s, true);
	sim_advance_us(&s, 20000);
	T_EQ_U32(read6(&s, b), EIO);
	T_EQ_U32(cmd(&s, SIM_CMD_SOFT_RESET), EIO);
	/* Plugged in again: off the bus for the power-up time (Table 5). */
	sim_fault_mute(&s, false);
	sim_advance_us(&s, 999);
	T_EQ_U32(cmd(&s, SIM_CMD_SERIAL), EIO);
	sim_advance_us(&s, 1);
	T_EQ_U32(read6(&s, b), EIO);
	check_time(&s, SIM_CMD_SERIAL, 1000, b);
	T_EQ_U32(s.rule_violations, 0);
}

static void
test_fault_crc(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	sim_fault_crc(&s, 1);
	check_time(&s, SIM_CMD_SERIAL, 1000, b);
	T_EQ_U32(word(&b[0]), 0x0a06);
	T_ASSERT(sim_crc8(&b[0], 2) != b[2]);
	T_ASSERT(sim_crc8(&b[3], 2) != b[5]);
	check_time(&s, SIM_CMD_SERIAL, 1000, b);
	T_ASSERT(crcs_ok(b));
}

static void
test_fault_power_cycle(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	T_ASSERT(cmd(&s, SIM_CMD_MEASURE_HIGH) == 0);
	sim_fault_power_cycle(&s);
	sim_advance_us(&s, 999);
	T_EQ_U32(cmd(&s, SIM_CMD_SERIAL), EIO);
	sim_advance_us(&s, 20000);
	T_EQ_U32(read6(&s, b), EIO);
	check_time(&s, SIM_CMD_SERIAL, 1000, b);
	T_EQ_U32(s.rule_violations, 0);
}

static void
test_fault_stuck_busy(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	T_ASSERT(cmd(&s, SIM_CMD_MEASURE_HIGH) == 0);
	sim_fault_stuck_busy(&s, 50);
	sim_advance_us(&s, 49999);
	T_EQ_U32(read6(&s, b), EIO);
	sim_advance_us(&s, 1);
	T_EQ_U32(read6(&s, b), 0);
	T_ASSERT(crcs_ok(b));

	/* A result already done waits until the sensor is free again. */
	check_time(&s, SIM_CMD_MEASURE_HIGH, HIGH_TYP_US, b);
	T_ASSERT(cmd(&s, SIM_CMD_MEASURE_HIGH) == 0);
	sim_advance_us(&s, HIGH_TYP_US);
	sim_fault_stuck_busy(&s, 10);
	T_EQ_U32(read6(&s, b), EIO);
	sim_advance_us(&s, 10000);
	T_EQ_U32(read6(&s, b), 0);

	/* A soft reset ends it. */
	sim_fault_stuck_busy(&s, 50);
	T_EQ_U32(cmd(&s, SIM_CMD_SOFT_RESET), 0);
	sim_advance_us(&s, 1000);
	check_time(&s, SIM_CMD_SERIAL, 1000, b);
	T_EQ_U32(s.rule_violations, 0);
}

static void
test_fault_swap(void)
{
	struct sht4x_sim s;
	uint8_t b[SIM_ANSWER_LEN];

	sim_init(&s);
	T_ASSERT(cmd(&s, SIM_CMD_HEAT_20MW_1S) == 0);
	sim_advance_us(&s, 500000);
	sim_fault_swap(&s, 0x11223344);
	/* The new sensor is cold and has no heater history. */
	T_EQ_I64(sim_sensor_mc(&s), 25000);
	sim_advance_us(&s, 999);
	T_EQ_U32(read6(&s, b), EIO);
	sim_advance_us(&s, 1);
	check_time(&s, SIM_CMD_SERIAL, 1000, b);
	T_EQ_U32(word(&b[0]), 0x1122);
	T_EQ_U32(word(&b[3]), 0x3344);
	T_ASSERT(cmd(&s, SIM_CMD_HEAT_20MW_1S) == 0);
	T_EQ_U32(s.rule_violations, 0);
}

static void
test_clock(void)
{
	struct sht4x_sim s;

	sim_init(&s);
	T_EQ_U64(sim_now_ns(&s), 0);
	sim_delay_us(&s, 10);
	T_EQ_U64(sim_now_ns(&s), 10 * US_NS);
	sim_advance_us(&s, 5000000000ULL);
	T_EQ_U64(sim_now_ns(&s), 10 * US_NS + 5000000000ULL * US_NS);
}

int
main(void)
{
	static const struct t_case cases[] = {
		T_CASE(test_crc_examples),
		T_CASE(test_serial_golden),
		T_CASE(test_serial_set),
		T_CASE(test_measure_times),
		T_CASE(test_heater_times),
		T_CASE(test_read_once),
		T_CASE(test_read_nothing_ready),
		T_CASE(test_read_lengths),
		T_CASE(test_vectors_backwards),
		T_CASE(test_env_out_of_range),
		T_CASE(test_precision_noise),
		T_CASE(test_rule_command_while_busy),
		T_CASE(test_soft_reset),
		T_CASE(test_new_command_drops_result),
		T_CASE(test_wrong_address),
		T_CASE(test_rule_general_call),
		T_CASE(test_rule_write_length),
		T_CASE(test_rule_unknown_command),
		T_CASE(test_heater_warms),
		T_CASE(test_heater_fit),
		T_CASE(test_soft_reset_stops_heater),
		T_CASE(test_rule_heater_duty),
		T_CASE(test_rule_heater_temperature),
		T_CASE(test_fault_nack),
		T_CASE(test_fault_mute),
		T_CASE(test_fault_crc),
		T_CASE(test_fault_power_cycle),
		T_CASE(test_fault_stuck_busy),
		T_CASE(test_fault_swap),
		T_CASE(test_clock),
	};

	return (t_main(cases, T_NCASES(cases)));
}
