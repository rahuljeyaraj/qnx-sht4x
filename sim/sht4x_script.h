/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Script player for the simulated SHT4x: timed changes of the air and
 * faults, parsed from text and played against a struct sht4x_sim on its
 * virtual clock. One command per line:
 *
 *	<delay_ms> <command> [arguments]
 *
 * delay_ms is the time since the previous line was due (for the first
 * line, since sim_script_start()). Commands:
 *
 *	env mc mpct	the air: temperature in m-degC, humidity in m-%RH
 *	mute ms		the sensor is unplugged for ms, then powers up
 *	nack n		the next n transfers are not acknowledged
 *	crc n		the next n results have bad CRCs
 *	power		power off and on
 *	busy ms		the sensor stays busy for ms
 *	swap serial	another sensor with this serial number is plugged in
 *	loop		start again from the first line
 *
 * Numbers are decimal. env takes a leading minus sign; swap also takes
 * a hexadecimal serial number with a leading "0x". "#" starts a comment;
 * blank lines are ignored.
 *
 * Control lines have the same form and are added one at a time while a
 * script plays, with sim_script_control(): delay_ms then counts from the
 * sim's clock when the line is added. A control line cannot be a loop.
 */

#ifndef SHT4X_SCRIPT_H
#define SHT4X_SCRIPT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sht4x_sim.h"

#define SIM_SCRIPT_LINES    64	    /* lines in one script */
#define SIM_SCRIPT_CONTROLS 8	    /* control lines waiting at once */
#define SIM_SCRIPT_MAX_MS   3600000 /* largest delay or duration */
#define SIM_SCRIPT_MAX_N    1000    /* largest count */
#define SIM_SCRIPT_MAX_MC   200000  /* largest temperature, 200 degC */
#define SIM_SCRIPT_MAX_MPCT 200000  /* largest humidity, 200 %RH */
#define SIM_SCRIPT_MAX_ARGS 2

enum sim_script_cmd {
	SIM_SCRIPT_ENV,
	SIM_SCRIPT_MUTE,
	SIM_SCRIPT_NACK,
	SIM_SCRIPT_CRC,
	SIM_SCRIPT_POWER,
	SIM_SCRIPT_BUSY,
	SIM_SCRIPT_SWAP,
	SIM_SCRIPT_LOOP,
};

struct sim_line {
	uint32_t delay_ms;
	enum sim_script_cmd cmd;
	int64_t arg[SIM_SCRIPT_MAX_ARGS];
};

struct sim_control {
	struct sim_line line;
	uint64_t due_ns; /* when it runs, on the sim clock */
};

struct sim_script {
	struct sim_line line[SIM_SCRIPT_LINES];
	size_t n;	 /* lines parsed */
	size_t next;	 /* next line to run */
	uint64_t due_ns; /* when line[next] runs, on the sim clock */
	struct sim_control ctl[SIM_SCRIPT_CONTROLS];
	size_t nctl;	      /* control lines waiting */
	bool muting;	      /* a mute line is in force */
	uint64_t mute_end_ns; /* until then */
};

int sim_script_parse(struct sim_script *sc, const char *text, size_t len,
    size_t *bad_line);
void sim_script_start(struct sim_script *sc, const struct sht4x_sim *s);
int sim_script_control(struct sim_script *sc, const struct sht4x_sim *s,
    const char *text, size_t len);
size_t sim_script_run(struct sim_script *sc, struct sht4x_sim *s);
bool sim_script_done(const struct sim_script *sc);

#endif /* SHT4X_SCRIPT_H */
