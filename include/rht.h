/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Interface of the rht-sht4x resource manager for applications.
 *
 * read() on the device (/dev/rht0 by default) returns whole records of
 * struct rht_record. Records are little-endian, like the only supported
 * target. devctl() reads the driver's state, changes what it measures
 * and runs a heater pulse with the DCMD_RHT_* commands at the end of
 * this file.
 *
 * The structures are plain C and need no QNX header; the commands need
 * <devctl.h> and are defined only when building for QNX.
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

/* Backends (rht_info.backend). */
#define RHT_BACKEND_I2C 1 /* the sensor on an I2C bus */
#define RHT_BACKEND_SIM 2 /* the simulated sensor inside the driver */

#define RHT_NAME_LEN	16
#define RHT_PATH_LEN	32

/* What the driver runs on (DCMD_RHT_GET_INFO). Strings end in a NUL. */
struct rht_info {
	uint32_t size;		    /* sizeof(struct rht_info) */
	char part[RHT_NAME_LEN];    /* "SHT4x" */
	char version[RHT_NAME_LEN]; /* driver version, such as "0.1.0" */
	char bus[RHT_PATH_LEN];	    /* I2C device, such as "/dev/i2c1" */
	uint32_t backend;	    /* RHT_BACKEND_I2C or RHT_BACKEND_SIM */
	uint32_t serial;	    /* sensor serial number, 0 if not known */
	uint32_t addr;		    /* 7-bit I2C address */
	struct rht_config config;   /* what the driver measures now */
	uint32_t record_size;	    /* sizeof(struct rht_record) */
	uint32_t ring_size;	    /* records the driver keeps */
};

/*
 * Heater powers and times (DCMD_RHT_HEATER), as the sensor's heater
 * commands have them (SHT4x datasheet, Table 9).
 */
#define RHT_HEATER_20MW	    20
#define RHT_HEATER_110MW    110
#define RHT_HEATER_200MW    200
#define RHT_HEATER_SHORT_MS 100
#define RHT_HEATER_LONG_MS  1000

/*
 * A heater pulse (DCMD_RHT_HEATER). The application fills in size,
 * power_mw and time_ms; the driver returns the measurement the sensor
 * makes at the end of the pulse in rec, flagged RHT_REC_HEATED.
 */
struct rht_heater {
	uint32_t size;	   /* sizeof(struct rht_heater) */
	uint32_t power_mw; /* RHT_HEATER_20MW, _110MW or _200MW */
	uint32_t time_ms;  /* RHT_HEATER_SHORT_MS or _LONG_MS */
	uint32_t reserved; /* 0 */
	struct rht_record rec;
};

/*
 * Counters since the driver started (DCMD_RHT_GET_STATS). The last two
 * are for the file descriptor the command came on.
 */
struct rht_stats {
	uint32_t size;		 /* sizeof(struct rht_stats) */
	uint32_t state;		 /* RHT_STATE_* */
	uint64_t records;	 /* records made */
	uint32_t i2c_errors;	 /* bus transfers that failed for good */
	uint32_t crc_errors;	 /* answers with a bad CRC */
	uint32_t read_retries;	 /* reads tried again after a heater pulse */
	uint32_t skipped;	 /* periods due during a heater pulse */
	uint32_t recoveries;	 /* times the sensor stopped answering */
	uint32_t sensor_changes; /* re-inits that found another serial */
	uint32_t heater_pulses;	 /* heater pulses the sensor took */
	uint32_t reserved;	 /* 0 */
	uint64_t heater_ms;	 /* their heater time, nominal */
	uint64_t fd_records;	 /* records read on this file descriptor */
	uint64_t fd_lost;	 /* records it missed by reading too slowly */
};

#ifdef __QNX__
#include <devctl.h>

/*
 * devctl() commands. Each passes its structure with nbytes at least the
 * structure's size; the driver sets .size in what it returns, and
 * refuses a SET_CONFIG or HEATER whose .size it does not know, and a
 * HEATER whose reserved field is not 0 (EINVAL).
 *
 * SET_CONFIG and HEATER need a file descriptor opened for writing
 * (EPERM otherwise), so the permissions of the device decide who may use
 * them. SET_CONFIG with a period or precision the driver does not
 * support gets EINVAL; the next record has RHT_REC_CONFIG.
 *
 * HEATER runs one heater pulse and returns its record, which readers get
 * too. It is refused before the sensor is touched with EINVAL for a power
 * or time the sensor does not have; EAGAIN while the sensor is not
 * running, or when the pulse would heat more than 10 % of the time;
 * ERANGE when the sensor is above 65 degC or no temperature is known yet
 * (SHT4x datasheet, section 4.9). SET_CONFIG and HEATER go one at a
 * time: another one meanwhile gets EBUSY.
 *
 * FLUSH moves this file descriptor to the newest record.
 */
#define DCMD_RHT_GET_INFO   __DIOF(_DCMD_MISC, 0x40, struct rht_info)
#define DCMD_RHT_GET_CONFIG __DIOF(_DCMD_MISC, 0x41, struct rht_config)
#define DCMD_RHT_SET_CONFIG __DIOT(_DCMD_MISC, 0x42, struct rht_config)
#define DCMD_RHT_HEATER	    __DIOTF(_DCMD_MISC, 0x43, struct rht_heater)
#define DCMD_RHT_GET_STATS  __DIOF(_DCMD_MISC, 0x44, struct rht_stats)
#define DCMD_RHT_FLUSH	    __DION(_DCMD_MISC, 0x45)
#endif /* __QNX__ */

#endif /* RHT_H */
