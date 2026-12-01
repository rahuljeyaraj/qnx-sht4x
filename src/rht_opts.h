/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * The driver's command line options and their checks. Portable C99, so
 * the host tests check every option; the usage text that describes them
 * is in rht_main.c.
 */

#ifndef RHT_OPTS_H
#define RHT_OPTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "rht.h"

#define RHT_OPTS_MAX_GROUPS 16
#define RHT_OPTS_PATH_MAX   256 /* -n: longest path, with its NUL */
#define RHT_RING_MIN	    16
#define RHT_RING_MAX	    65536
#define RHT_PRIO_MIN	    1
#define RHT_PRIO_MAX	    255

struct rht_opts {
	const char *i2c_path;  /* -d: the I2C device */
	uint8_t addr;	       /* -a: 7-bit I2C address */
	const char *path;      /* -n: the path to attach */
	struct rht_config cfg; /* -r, -p */
	uint32_t ring;	       /* -q: records kept, a power of two */
	uint32_t mode;	       /* -m: permission bits of the path */
	bool drop;	       /* -U given */
	uint32_t uid;
	uint32_t gid;
	size_t ngroups;
	uint32_t groups[RHT_OPTS_MAX_GROUPS];
	int prio;	    /* -P: priority of the thread that talks to the
			     * sensor */
	uint32_t backend;   /* -b: RHT_BACKEND_I2C or RHT_BACKEND_SIM */
	const char *script; /* -s: simulator script, or NULL */
	const char *ctl;    /* -c: simulator control file, or NULL */
	int verbose;	    /* -v, counted */
};

/* Fills o with the defaults of every option. */
void rht_opts_default(struct rht_opts *o);

/*
 * Parses argv[1..argc-1] into o, which holds the defaults. Options may
 * be grouped (-vv) and take their value in the same word (-r200) or the
 * next one; "--" ends the options. Strings in o point into argv.
 *
 * Returns 0, or EINVAL with a one-line message naming the bad option and
 * the values it takes in msg (msglen bytes, NUL-terminated). Start-up
 * only.
 */
int rht_opts_parse(struct rht_opts *o, int argc, char *const argv[], char *msg,
    size_t msglen);

/* "high", "medium" or "low" for RHT_PREC_*, "?" for anything else. */
const char *rht_opts_prec_name(uint32_t precision);

#endif /* RHT_OPTS_H */
