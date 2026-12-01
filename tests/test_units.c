/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the unit conversions and of the layout of the structures
 * applications see (include/rht.h). The expected values are worked out
 * from the formulas of SHT4x datasheet section 4.6 with exact fractions,
 * not computed with the code under test.
 */

#include <stddef.h>
#include <stdint.h>

#include "rht.h"
#include "rht_units.h"
#include "t.h"

static void
test_record_layout(void)
{
	T_EQ_U32(sizeof(struct rht_record), 32);
	T_EQ_U32(offsetof(struct rht_record, t_ns), 0);
	T_EQ_U32(offsetof(struct rht_record, seq), 8);
	T_EQ_U32(offsetof(struct rht_record, t_ticks), 12);
	T_EQ_U32(offsetof(struct rht_record, rh_ticks), 14);
	T_EQ_U32(offsetof(struct rht_record, t_mc), 16);
	T_EQ_U32(offsetof(struct rht_record, rh_mpct), 20);
	T_EQ_U32(offsetof(struct rht_record, flags), 24);
	T_EQ_U32(offsetof(struct rht_record, precision), 25);
	T_EQ_U32(offsetof(struct rht_record, reserved), 26);
	T_EQ_U32(sizeof(((struct rht_record *)NULL)->reserved), 6);
}

/*
 * The devctl() structures are part of the interface too: an application
 * built against another version of the header must find every field in
 * the same place.
 */
static void
test_devctl_layout(void)
{
	T_EQ_U32(sizeof(struct rht_config), 12);
	T_EQ_U32(offsetof(struct rht_config, size), 0);
	T_EQ_U32(offsetof(struct rht_config, period_ms), 4);
	T_EQ_U32(offsetof(struct rht_config, precision), 8);

	T_EQ_U32(sizeof(struct rht_info), 100);
	T_EQ_U32(offsetof(struct rht_info, size), 0);
	T_EQ_U32(offsetof(struct rht_info, part), 4);
	T_EQ_U32(offsetof(struct rht_info, version), 20);
	T_EQ_U32(offsetof(struct rht_info, bus), 36);
	T_EQ_U32(offsetof(struct rht_info, backend), 68);
	T_EQ_U32(offsetof(struct rht_info, serial), 72);
	T_EQ_U32(offsetof(struct rht_info, addr), 76);
	T_EQ_U32(offsetof(struct rht_info, config), 80);
	T_EQ_U32(offsetof(struct rht_info, record_size), 92);
	T_EQ_U32(offsetof(struct rht_info, ring_size), 96);

	T_EQ_U32(sizeof(struct rht_heater), 48);
	T_EQ_U32(offsetof(struct rht_heater, size), 0);
	T_EQ_U32(offsetof(struct rht_heater, power_mw), 4);
	T_EQ_U32(offsetof(struct rht_heater, time_ms), 8);
	T_EQ_U32(offsetof(struct rht_heater, reserved), 12);
	T_EQ_U32(offsetof(struct rht_heater, rec), 16);

	T_EQ_U32(sizeof(struct rht_stats), 72);
	T_EQ_U32(offsetof(struct rht_stats, size), 0);
	T_EQ_U32(offsetof(struct rht_stats, state), 4);
	T_EQ_U32(offsetof(struct rht_stats, records), 8);
	T_EQ_U32(offsetof(struct rht_stats, i2c_errors), 16);
	T_EQ_U32(offsetof(struct rht_stats, crc_errors), 20);
	T_EQ_U32(offsetof(struct rht_stats, read_retries), 24);
	T_EQ_U32(offsetof(struct rht_stats, skipped), 28);
	T_EQ_U32(offsetof(struct rht_stats, recoveries), 32);
	T_EQ_U32(offsetof(struct rht_stats, sensor_changes), 36);
	T_EQ_U32(offsetof(struct rht_stats, heater_pulses), 40);
	T_EQ_U32(offsetof(struct rht_stats, reserved), 44);
	T_EQ_U32(offsetof(struct rht_stats, heater_ms), 48);
	T_EQ_U32(offsetof(struct rht_stats, fd_records), 56);
	T_EQ_U32(offsetof(struct rht_stats, fd_lost), 64);

	/* The numbers applications compare against. */
	T_EQ_U32(RHT_BACKEND_I2C, 1);
	T_EQ_U32(RHT_BACKEND_SIM, 2);
	T_EQ_U32(RHT_STATE_INIT, 0);
	T_EQ_U32(RHT_STATE_RUN, 1);
	T_EQ_U32(RHT_STATE_RECOVERY, 2);
}

static void
test_flag_bits(void)
{
	static const uint32_t flags[] = { RHT_REC_LOST, RHT_REC_HEATED,
		RHT_REC_CLAMPED, RHT_REC_CONFIG, RHT_REC_RESTART };
	uint32_t seen;
	size_t i;

	/* Each flag is one bit of its own, and all fit in the flags byte. */
	seen = 0;
	for (i = 0; i < T_NCASES(flags); i++) {
		T_EQ_U32(flags[i] & (flags[i] - 1), 0);
		T_EQ_U32(seen & flags[i], 0);
		seen |= flags[i];
	}
	T_ASSERT(seen <= UINT8_MAX);

	T_EQ_U32(RHT_PREC_HIGH, 0);
	T_ASSERT(RHT_PREC_MEDIUM != RHT_PREC_HIGH);
	T_ASSERT(RHT_PREC_LOW != RHT_PREC_HIGH);
	T_ASSERT(RHT_PREC_LOW != RHT_PREC_MEDIUM);
	T_ASSERT(RHT_PREC_LOW <= UINT8_MAX);
}

/* Both ends of the range and points in between, with the clamp flag. */
static const struct {
	uint16_t ticks;
	int32_t t_mc;
	int32_t rh_mpct;
	int clamped;
} golden[] = {
	{ 0x0000, -45000, -6000, 1 },
	{ 0x0001, -44997, -5998, 1 },
	{ 0x0c49, -36602, -1, 1 },
	{ 0x6666, 25000, 44000, 0 },
	{ 0x8000, 42501, 56501, 0 },
	{ 0xd915, 103398, 99999, 0 },
	{ 0xf5c2, 123001, 114001, 1 },
	{ 0xffff, 130000, 119000, 1 },
};

static void
test_temp_golden(void)
{
	size_t i;

	for (i = 0; i < T_NCASES(golden); i++) {
		if (!T_EQ_I64(rht_temp_mc(golden[i].ticks), golden[i].t_mc))
			t_diag("ticks 0x%04x", (unsigned)golden[i].ticks);
	}
}

static void
test_rh_golden(void)
{
	size_t i;

	for (i = 0; i < T_NCASES(golden); i++) {
		if (!T_EQ_I64(rht_rh_mpct(golden[i].ticks),
			golden[i].rh_mpct) ||
		    !T_EQ_U32(rht_rh_clamped(golden[i].rh_mpct),
			golden[i].clamped))
			t_diag("ticks 0x%04x", (unsigned)golden[i].ticks);
	}
}

/*
 * Results with a fraction below and above one half, on both sides of
 * zero, so rounding toward zero, toward minus infinity or not at all
 * each fails at least one row.
 */
static void
test_rounding(void)
{
	/* -44997.33 and -44994.66 */
	T_EQ_I64(rht_temp_mc(1), -44997);
	T_EQ_I64(rht_temp_mc(2), -44995);
	/* 0.38 and 5.72 */
	T_EQ_I64(rht_temp_mc(16852), 0);
	T_EQ_I64(rht_temp_mc(16854), 6);
	/* -5994.28 and -5986.65 */
	T_EQ_I64(rht_rh_mpct(3), -5994);
	T_EQ_I64(rht_rh_mpct(7), -5987);
	/* 0.61 and 6.33 */
	T_EQ_I64(rht_rh_mpct(3146), 1);
	T_EQ_I64(rht_rh_mpct(3149), 6);
}

/*
 * The clamp flag changes between 3145 and 3146 at the bottom and between
 * 55573 and 55574 at the top. 55574 gives 100000.61 m-%RH.
 */
static void
test_clamp_boundaries(void)
{
	T_EQ_I64(rht_rh_mpct(3145), -1);
	T_ASSERT(rht_rh_clamped(rht_rh_mpct(3145)));
	T_EQ_I64(rht_rh_mpct(3146), 1);
	T_ASSERT(!rht_rh_clamped(rht_rh_mpct(3146)));
	T_EQ_I64(rht_rh_mpct(55573), 99999);
	T_ASSERT(!rht_rh_clamped(rht_rh_mpct(55573)));
	T_EQ_I64(rht_rh_mpct(55574), 100001);
	T_ASSERT(rht_rh_clamped(rht_rh_mpct(55574)));

	/* The limits themselves are physical values. */
	T_ASSERT(rht_rh_clamped(-1));
	T_ASSERT(!rht_rh_clamped(0));
	T_ASSERT(!rht_rh_clamped(100000));
	T_ASSERT(rht_rh_clamped(100001));
	T_ASSERT(rht_rh_clamped(INT32_MIN));
	T_ASSERT(rht_rh_clamped(INT32_MAX));
}

/*
 * Rounds x to the nearest integer. No result lies within 1/131070 of a
 * half, far more than the error of a double here, so this independent
 * check sees the same answer as exact arithmetic.
 */
static int64_t
round_double(double x)
{
	if (x >= 0)
		return ((int64_t)(x + 0.5));
	return (-(int64_t)(-x + 0.5));
}

/* Every possible output against the datasheet formula in doubles. */
static void
test_all_ticks(void)
{
	uint32_t t;
	int nfail;

	nfail = 0;
	for (t = 0; t <= UINT16_MAX && nfail < 5; t++) {
		if (!T_EQ_I64(rht_temp_mc((uint16_t)t),
			round_double(-45000.0 + 175000.0 * t / 65535.0)) ||
		    !T_EQ_I64(rht_rh_mpct((uint16_t)t),
			round_double(-6000.0 + 125000.0 * t / 65535.0))) {
			t_diag("ticks %u", (unsigned)t);
			nfail++;
		}
	}
}

int
main(void)
{
	static const struct t_case cases[] = {
		T_CASE(test_record_layout),
		T_CASE(test_devctl_layout),
		T_CASE(test_flag_bits),
		T_CASE(test_temp_golden),
		T_CASE(test_rh_golden),
		T_CASE(test_rounding),
		T_CASE(test_clamp_boundaries),
		T_CASE(test_all_ticks),
	};

	return (t_main(cases, T_NCASES(cases)));
}
