/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * A simulated SHT4x on a virtual clock, for the host tests and the
 * driver's simulated backend. It is written from the SHT4x datasheet
 * alone, except for its heater model, which is fitted to readings of a
 * real sensor. It includes no driver or Sensirion header, so that it
 * cannot share a misreading with the driver.
 *
 * The caller owns a struct sht4x_sim and moves its clock on with
 * sim_delay_us() or sim_advance_us(); nothing happens between calls.
 * Each bus transfer goes through sim_write() or sim_read(), which return
 * 0 when the sensor acknowledges and EIO when it does not (a NACK).
 *
 * What it does, with the datasheet section it follows. Where the
 * datasheet leaves the behaviour open, the line says "our choice,
 * unverified".
 *
 * - A one-byte write is a command (Table 8, Table 9). The sensor is then
 *   busy for the command's time on the virtual clock, typical or maximum
 *   (sim_set_timing()). While busy it does not acknowledge a read
 *   (section 4.1: no clock stretching).
 * - When a measurement or the serial number is done, its 6 bytes can be
 *   read once: two 16-bit words, each followed by its CRC (section 4.3,
 *   section 4.4). A read may stop early. A read of more than 6 bytes
 *   gets 0xff after the sixth byte (our choice, unverified: the sensor
 *   has nothing more to send, and the pull-ups hold SDA high).
 * - A read with no result ready is not acknowledged (our choice,
 *   unverified).
 * - A new command drops a result not read yet (our choice, unverified).
 * - A command while busy is a rule violation and is not acknowledged
 *   (our choice, unverified). The soft reset is the exception: it is
 *   acknowledged and stops the running command. The datasheet says a
 *   soft reset stops a running command (section 4.8); that the sensor
 *   acknowledges it while busy is our choice, unverified.
 * - An unknown command is a rule violation and is not acknowledged (our
 *   choice, unverified).
 * - A write that is not one byte is a rule violation and is not
 *   acknowledged (our choice, unverified: the sensor probably
 *   acknowledges its address and the first byte).
 * - The general call reset is acknowledged and resets the sensor like a
 *   soft reset (section 4.8); the acknowledge is our choice, unverified.
 * - Temperature and humidity come from sim_set_env() through the inverse
 *   of the conversion formulas (section 4.6), rounded to the nearest
 *   tick. High precision adds no noise; medium and low precision add up
 *   to 1 and 2 ticks of repeatable noise (our choice).
 * - Heater commands (section 4.9, Table 9) heat for 0.1 s or 1 s, then
 *   measure at high precision. The heater model is our choice, fitted
 *   to heater pulses on one SHT40 at about 75 %RH: the temperature
 *   reading rises while the heater is on and falls back over seconds;
 *   the humidity reading rises a little while the heater is on, then
 *   falls below the air's for seconds and comes back, in proportion to
 *   the air's humidity. A 20 mW pulse of 0.1 s reads about 2.8 degC
 *   warmer, one of 200 mW about 25 degC; seconds later the humidity
 *   reads up to about 6 % (of its value) low. The pulses of 1 s at 110
 *   and 200 mW were not measured: the model's values for them are
 *   extrapolated.
 * - The soft reset keeps the sensor busy for 1 ms and drops a result not
 *   yet read (Table 5, section 4.8). The datasheet gives only this
 *   maximum; using it for typical timing too is our choice, unverified.
 * - A power cycle, or plugging the sensor in again, keeps it off the
 *   bus for the maximum power-up time, 1 ms (Table 5): it acknowledges
 *   nothing, and a write is not a rule violation. Using the maximum for
 *   typical timing too, and not acknowledging at all, is our choice,
 *   unverified.
 *
 * Rules the driver must keep, counted in rule_violations with the latest
 * message in last_rule:
 *
 * - no command while the sensor is busy (section 4.1), except the soft
 *   reset;
 * - heater on at most 10 % of the time (section 4.9). The real on time
 *   of each pulse counts, typical or maximum, and a pulse cut short by a
 *   reset counts only until the reset. The window ends at the new
 *   pulse's end. Its length is 10 times the longest pulse that is in
 *   it, or that ended less than 10 times its own length before that
 *   end: 10 s for 1 s pulses, 11 s at maximum timing (our choice);
 * - no heater command with the sensor above 65 degC (section 4.9). The
 *   datasheet speaks of the ambient temperature; using the sensor's
 *   own temperature, air plus heater warming, is our choice and
 *   stricter;
 * - no transfer to the general call address 0x00 (section 4.8: the
 *   general call reset resets every device on the bus);
 * - every write is exactly one command byte (Table 8).
 */

#ifndef SHT4X_SIM_H
#define SHT4X_SIM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Address of the Adafruit 4885 board, fixed on the board. */
#define SIM_ADDR 0x44
/* General call address and its reset byte (SHT4x datasheet, 4.8). */
#define SIM_GENERAL_CALL       0x00
#define SIM_GENERAL_CALL_RESET 0x06

/* Commands (SHT4x datasheet, Table 8; heater commands Table 9). */
#define SIM_CMD_MEASURE_HIGH	 0xfd
#define SIM_CMD_MEASURE_MEDIUM	 0xf6
#define SIM_CMD_MEASURE_LOW	 0xe0
#define SIM_CMD_SERIAL		 0x89
#define SIM_CMD_SOFT_RESET	 0x94
#define SIM_CMD_HEAT_200MW_1S	 0x39
#define SIM_CMD_HEAT_200MW_100MS 0x32
#define SIM_CMD_HEAT_110MW_1S	 0x2f
#define SIM_CMD_HEAT_110MW_100MS 0x24
#define SIM_CMD_HEAT_20MW_1S	 0x1e
#define SIM_CMD_HEAT_20MW_100MS	 0x15

/* Answer to a measurement or serial number command (datasheet, 4.3). */
#define SIM_ANSWER_LEN 6

/* Serial number the simulated sensor starts with. */
#define SIM_SERIAL_DEFAULT 0x0a06087aU

/* Air the simulated sensor starts in: 25 degC, 50 %RH (our choice). */
#define SIM_ENV_MC_DEFAULT   25000
#define SIM_ENV_MPCT_DEFAULT 50000

/* Parts of the heater model (sht4x_sim.c). */
#define SIM_HEAT_PARTS 4
/* Heater pulses remembered for the duty rule. */
#define SIM_HEAT_HISTORY 32
#define SIM_RULE_MSG_LEN 80

enum sim_timing {
	SIM_TIMING_TYP, /* typical command times (default) */
	SIM_TIMING_MAX, /* maximum command times */
};

/* What the sensor is working on. */
enum sim_job {
	SIM_JOB_NONE,	 /* idle, or a soft reset */
	SIM_JOB_MEASURE, /* a measurement, maybe after a heater pulse */
	SIM_JOB_SERIAL,	 /* the serial number */
};

struct sim_pulse {
	uint64_t start_ns; /* the command's time */
	uint64_t end_ns;   /* when the heater went off, or will */
};

struct sht4x_sim {
	/* Set by sim_init(); a test may change addr before use. */
	uint8_t addr;
	uint32_t serial;
	enum sim_timing timing;
	int32_t env_mc;	  /* air temperature, m-degC */
	int32_t env_mpct; /* air humidity, m-%RH */

	/* Virtual clock. */
	uint64_t now_ns;

	/* The command in progress and its result. */
	uint64_t busy_until_ns; /* busy while now_ns is before this */
	uint64_t boot_until_ns; /* off the bus while now_ns is before this */
	enum sim_job job;	/* the result due when busy_until_ns comes */
	uint8_t job_cmd;	/* the command that started it */
	uint64_t meas_at_ns;	/* when the measurement samples the sensor */
	bool ready;		/* answer[] holds a result not read yet */
	uint8_t answer[SIM_ANSWER_LEN];

	/* Heater: the latest pulse, and the warming it left. */
	uint32_t heat_mw;	/* the model's power of the latest pulse */
	uint64_t heat_start_ns; /* when it started */
	uint64_t heat_end_ns;	/* when it ended or will end */
	int64_t heat_part0_uw[SIM_HEAT_PARTS]; /* model at heat_start_ns, uW */
	struct sim_pulse pulse[SIM_HEAT_HISTORY];
	size_t pulse_next; /* slot for the next pulse */

	/* Faults. */
	uint32_t nack_left; /* transfers still to refuse */
	uint32_t crc_left;  /* answers still to send with bad CRCs */
	bool muted;	    /* off the bus */

	uint32_t noise; /* state of the noise generator */

	/* Counters for tests. */
	uint32_t commands;		  /* commands acknowledged */
	uint32_t reads;			  /* reads acknowledged */
	uint32_t nacks;			  /* transfers not acknowledged */
	uint32_t heater_pulses;		  /* heater commands acknowledged */
	uint32_t rule_violations;	  /* rules the driver broke */
	char last_rule[SIM_RULE_MSG_LEN]; /* the latest one, or "" */
};

void sim_init(struct sht4x_sim *s);
int sim_write(struct sht4x_sim *s, uint8_t addr, const uint8_t *buf,
    size_t len);
int sim_read(struct sht4x_sim *s, uint8_t addr, uint8_t *buf, size_t len);
void sim_delay_us(struct sht4x_sim *s, uint32_t us);
void sim_advance_us(struct sht4x_sim *s, uint64_t us);
uint64_t sim_now_ns(const struct sht4x_sim *s);
void sim_set_env(struct sht4x_sim *s, int32_t mc, int32_t mpct);
void sim_set_serial(struct sht4x_sim *s, uint32_t serial);
void sim_set_timing(struct sht4x_sim *s, enum sim_timing timing);
int32_t sim_sensor_mc(const struct sht4x_sim *s);
uint8_t sim_crc8(const uint8_t *p, size_t len);

void sim_fault_nack(struct sht4x_sim *s, uint32_t n);
void sim_fault_mute(struct sht4x_sim *s, bool on);
void sim_fault_crc(struct sht4x_sim *s, uint32_t n);
void sim_fault_power_cycle(struct sht4x_sim *s);
void sim_fault_stuck_busy(struct sht4x_sim *s, uint32_t ms);
void sim_fault_swap(struct sht4x_sim *s, uint32_t serial);

#endif /* SHT4X_SIM_H */
