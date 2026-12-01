/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Unit conversions (SHT4x datasheet, section 4.6). The datasheet gives
 *
 *	T  = -45 + 175 * S / (2^16 - 1)	degrees Celsius
 *	RH =  -6 + 125 * S / (2^16 - 1)	%RH
 *
 * for the 16-bit output S. Both are worked out in milli-units with
 * 64-bit integers and the exact divisor 65535, then rounded half away
 * from zero. The divisor is odd, so a result never lies exactly halfway
 * between two units.
 */

#include <stdbool.h>
#include <stdint.h>

#include "rht_units.h"

#define TICKS_FULL 65535 /* 2^16 - 1, the divisor of both formulas */

/* Temperature: offset -45 degC, span 175 degC (datasheet section 4.6). */
#define T_OFFSET_MC (-45000)
#define T_SPAN_MC   175000

/* Humidity: offset -6 %RH, span 125 %RH (datasheet section 4.6). */
#define RH_OFFSET_MPCT (-6000)
#define RH_SPAN_MPCT   125000

/*
 * Returns offset + span * ticks / TICKS_FULL, rounded half away from
 * zero. The whole value is formed over the divisor first, so the offset
 * takes part in the rounding.
 */
static int32_t
scale(uint16_t ticks, int32_t offset, int32_t span)
{
	int64_t n;

	n = (int64_t)span * ticks + (int64_t)offset * TICKS_FULL;
	if (n >= 0)
		return ((int32_t)((n + TICKS_FULL / 2) / TICKS_FULL));
	return ((int32_t)(-((-n + TICKS_FULL / 2) / TICKS_FULL)));
}

int32_t
rht_temp_mc(uint16_t ticks)
{
	return (scale(ticks, T_OFFSET_MC, T_SPAN_MC));
}

int32_t
rht_rh_mpct(uint16_t ticks)
{
	return (scale(ticks, RH_OFFSET_MPCT, RH_SPAN_MPCT));
}

bool
rht_rh_clamped(int32_t rh_mpct)
{
	return (rh_mpct < RHT_RH_MIN_MPCT || rh_mpct > RHT_RH_MAX_MPCT);
}
