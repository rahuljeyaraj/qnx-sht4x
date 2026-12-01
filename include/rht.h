/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Interface of the rht-sht4x resource manager for applications.
 *
 * read() on the device (/dev/rht0 by default) returns whole records of
 * struct rht_record. Records are little-endian, like the only supported
 * target.
 */

#ifndef RHT_H
#define RHT_H

#include <stdint.h>

/* Record flags (rht_record.flags). */
#define RHT_REC_LOST	0x01 /* data was lost just before this record */
#define RHT_REC_HEATED	0x02 /* heater pulse result, or sensor still warm */
#define RHT_REC_CLAMPED 0x04 /* humidity outside 0..100 %RH */
#define RHT_REC_CONFIG	0x08 /* first record after a configuration change */
#define RHT_REC_RESTART 0x10 /* first record after a sensor re-init */

/*
 * Measurement precision (rht_record.precision): the sensor's high,
 * medium and low precision measurement commands (SHT4x datasheet,
 * Table 8). High is 0, so a zeroed setting means the default.
 */
#define RHT_PREC_HIGH	0
#define RHT_PREC_MEDIUM 1
#define RHT_PREC_LOW	2

/* Limits of rht_config.period_ms. */
#define RHT_PERIOD_MIN_MS     100
#define RHT_PERIOD_MAX_MS     3600000
#define RHT_PERIOD_DEFAULT_MS 1000

/* What the driver measures, and how often. */
struct rht_config {
	uint32_t size;	    /* sizeof(struct rht_config) */
	uint32_t period_ms; /* time between measurements */
	uint32_t precision; /* RHT_PREC_HIGH, _MEDIUM, _LOW */
};

/* Driver states. */
#define RHT_STATE_INIT	   0 /* starting: no bring-up has finished yet */
#define RHT_STATE_RUN	   1 /* the period timer drives measurements */
#define RHT_STATE_RECOVERY 2 /* the sensor does not answer */

/*
 * One measurement. t_mc and rh_mpct are the sensor output converted
 * with the formulas of SHT4x datasheet section 4.6, rounded to the
 * nearest unit. rh_mpct is not clamped: values outside 0 to 100000 are
 * kept and flagged with RHT_REC_CLAMPED, so an application can clamp
 * them itself. t_ticks and rh_ticks hold the sensor's own output, so an
 * application can apply its own formula.
 */
struct rht_record {
	uint64_t t_ns;	     /* CLOCK_MONOTONIC, ns */
	uint32_t seq;	     /* +1 per record the driver made */
	uint16_t t_ticks;    /* sensor output, temperature */
	uint16_t rh_ticks;   /* sensor output, humidity */
	int32_t t_mc;	     /* temperature, m-degC */
	int32_t rh_mpct;     /* humidity, m-%RH, not clamped */
	uint8_t flags;	     /* RHT_REC_LOST, ... */
	uint8_t precision;   /* RHT_PREC_HIGH, _MEDIUM, _LOW */
	uint8_t reserved[6]; /* 0 */
};

/* The size is part of the interface: read() returns multiples of it. */
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(struct rht_record) == 32,
    "struct rht_record must be 32 bytes");
#endif

#endif /* RHT_H */
