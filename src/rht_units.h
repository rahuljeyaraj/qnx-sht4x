/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Conversions from the sensor's output to the units of struct
 * rht_record. Portable C99: built by qcc into the driver and by the host
 * tests.
 */

#ifndef RHT_UNITS_H
#define RHT_UNITS_H

#include <stdbool.h>
#include <stdint.h>

/* Lowest and highest physical relative humidity, in m-%RH. */
#define RHT_RH_MIN_MPCT 0
#define RHT_RH_MAX_MPCT 100000

/*
 * Temperature output in milli-degrees Celsius, rounded to the nearest
 * unit. Pure; any thread.
 */
int32_t rht_temp_mc(uint16_t ticks);

/*
 * Relative humidity output in milli-%RH, rounded to the nearest unit and
 * not clamped: the result lies between -6000 and 119000. Pure; any
 * thread.
 */
int32_t rht_rh_mpct(uint16_t ticks);

/*
 * Returns true if rh_mpct lies outside 0 to 100 %RH, where the record
 * gets RHT_REC_CLAMPED. Pure; any thread.
 */
bool rht_rh_clamped(int32_t rh_mpct);

#endif /* RHT_UNITS_H */
