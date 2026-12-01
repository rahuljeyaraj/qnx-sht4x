/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Option parsing for rht-sht4x. See rht_opts.h. The getopt() of the C
 * library is not C99, so the few rules it follows are done here: grouped
 * flags, a value in the same word or the next, and "--".
 */

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "rht.h"
#include "rht_opts.h"

#define DEFAULT_RING 256
#define DEFAULT_PRIO 15
/*
 * SHT4x parts answer at 0x44 or 0x45, the two addresses Sensirion's
 * sht4x_i2c.h names. The Adafruit 4885 board has 0x44.
 */
#define DEFAULT_ADDR 0x44
#define ALT_ADDR     0x45

/* Options that take a value; the rest are flags. */
static const char with_value[] = "danrpqmUPbsc";

static const char *const prec_names[] = {
	[RHT_PREC_HIGH] = "high",
	[RHT_PREC_MEDIUM] = "medium",
	[RHT_PREC_LOW] = "low",
};

#define N_PREC (sizeof(prec_names) / sizeof(prec_names[0]))

void
rht_opts_default(struct rht_opts *o)
{
	memset(o, 0, sizeof(*o));
	o->i2c_path = "/dev/i2c1";
	o->addr = DEFAULT_ADDR;
	o->path = "/dev/rht0";
	o->cfg.size = sizeof(o->cfg);
	o->cfg.period_ms = RHT_PERIOD_DEFAULT_MS;
	o->cfg.precision = RHT_PREC_HIGH;
	o->ring = DEFAULT_RING;
	o->mode = 0644;
	o->prio = DEFAULT_PRIO;
	o->backend = RHT_BACKEND_I2C;
}

const char *
rht_opts_prec_name(uint32_t precision)
{
	if (precision >= N_PREC)
		return ("?");
	return (prec_names[precision]);
}

static int fail(char *msg, size_t msglen, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static int
fail(char *msg, size_t msglen, const char *fmt, ...)
{
	va_list ap;

	if (msglen > 0) {
		va_start(ap, fmt);
		(void)vsnprintf(msg, msglen, fmt, ap);
		va_end(ap);
	}
	return (EINVAL);
}

/* A decimal number from min to max, digits only. */
static bool
parse_u32(const char *s, uint32_t min, uint32_t max, uint32_t *out)
{
	uint32_t d, v;

	if (*s == '\0')
		return (false);
	for (v = 0; *s != '\0'; s++) {
		if (*s < '0' || *s > '9')
			return (false);
		d = (uint32_t)(*s - '0');
		if (v > (UINT32_MAX - d) / 10)
			return (false);
		v = v * 10 + d;
	}
	if (v < min || v > max)
		return (false);
	*out = v;
	return (true);
}

/* "uid:gid[,gid...]" for -U; uid 0 would not drop anything. */
static bool
parse_ids(struct rht_opts *o, const char *arg)
{
	char num[12];
	const char *p, *end;
	size_t len, field;
	uint32_t v;

	o->ngroups = 0;
	field = 0;
	for (p = arg;; p = end + 1) {
		end = p + strcspn(p, field == 0 ? ":" : ",");
		len = (size_t)(end - p);
		if (len == 0 || len >= sizeof(num))
			return (false);
		memcpy(num, p, len);
		num[len] = '\0';
		if (!parse_u32(num, 0, INT32_MAX, &v))
			return (false);
		if (field == 0) {
			if (v == 0 || *end != ':')
				return (false);
			o->uid = v;
		} else if (field == 1) {
			o->gid = v;
		} else {
			if (o->ngroups == RHT_OPTS_MAX_GROUPS)
				return (false);
			o->groups[o->ngroups++] = v;
		}
		field++;
		if (*end == '\0')
			break;
	}
	if (field < 2)
		return (false);
	o->drop = true;
	return (true);
}

/* Octal permission bits, at most 0777. */
static bool
parse_mode(const char *s, uint32_t *mode)
{
	uint32_t v;

	if (*s == '\0')
		return (false);
	for (v = 0; *s != '\0'; s++) {
		if (*s < '0' || *s > '7' || v > 0777)
			return (false);
		v = v * 8 + (uint32_t)(*s - '0');
	}
	if (v > 0777)
		return (false);
	*mode = v;
	return (true);
}

static bool
abs_path(const char *s, size_t max)
{
	return (s[0] == '/' && s[1] != '\0' && strlen(s) < max);
}

static bool
parse_prec(const char *s, uint32_t *prec)
{
	uint32_t i;

	for (i = 0; i < N_PREC; i++)
		if (strcmp(s, prec_names[i]) == 0) {
			*prec = i;
			return (true);
		}
	return (false);
}

/* One option with its value (NULL for a flag). */
static int
opt(struct rht_opts *o, int c, const char *arg, char *msg, size_t msglen)
{
	uint32_t v;

	switch (c) {
	case 'd':
		if (!abs_path(arg, RHT_PATH_LEN))
			return (fail(msg, msglen,
			    "-d %s: must be an absolute path of at most %d "
			    "characters",
			    arg, RHT_PATH_LEN - 1));
		o->i2c_path = arg;
		return (0);
	case 'a':
		if (strcmp(arg, "0x44") == 0)
			o->addr = DEFAULT_ADDR;
		else if (strcmp(arg, "0x45") == 0)
			o->addr = ALT_ADDR;
		else
			return (fail(msg, msglen, "-a %s: must be 0x44 or 0x45",
			    arg));
		return (0);
	case 'n':
		if (!abs_path(arg, RHT_OPTS_PATH_MAX))
			return (fail(msg, msglen,
			    "-n %s: must be an absolute path of at most %d "
			    "characters",
			    arg, RHT_OPTS_PATH_MAX - 1));
		o->path = arg;
		return (0);
	case 'r':
		if (!parse_u32(arg, RHT_PERIOD_MIN_MS, RHT_PERIOD_MAX_MS, &v))
			return (
			    fail(msg, msglen, "-r %s: must be %d to %d (ms)",
				arg, RHT_PERIOD_MIN_MS, RHT_PERIOD_MAX_MS));
		o->cfg.period_ms = v;
		return (0);
	case 'p':
		if (!parse_prec(arg, &o->cfg.precision))
			return (fail(msg, msglen,
			    "-p %s: must be high, medium or low", arg));
		return (0);
	case 'q':
		if (!parse_u32(arg, RHT_RING_MIN, RHT_RING_MAX, &v) ||
		    (v & (v - 1)) != 0)
			return (fail(msg, msglen,
			    "-q %s: must be a power of two, %d to %d", arg,
			    RHT_RING_MIN, RHT_RING_MAX));
		o->ring = v;
		return (0);
	case 'm':
		if (!parse_mode(arg, &o->mode))
			return (fail(msg, msglen,
			    "-m %s: must be octal, 0 to 0777", arg));
		return (0);
	case 'U':
		if (!parse_ids(o, arg))
			return (fail(msg, msglen,
			    "-U %s: must be uid:gid[,gid...], uid not 0, at "
			    "most %d groups",
			    arg, RHT_OPTS_MAX_GROUPS));
		return (0);
	case 'P':
		if (!parse_u32(arg, RHT_PRIO_MIN, RHT_PRIO_MAX, &v))
			return (fail(msg, msglen, "-P %s: must be %d to %d",
			    arg, RHT_PRIO_MIN, RHT_PRIO_MAX));
		o->prio = (int)v;
		return (0);
	case 'b':
		if (strcmp(arg, "i2c") == 0)
			o->backend = RHT_BACKEND_I2C;
		else if (strcmp(arg, "sim") == 0)
			o->backend = RHT_BACKEND_SIM;
		else
			return (fail(msg, msglen, "-b %s: must be i2c or sim",
			    arg));
		return (0);
	case 's':
	case 'c':
		if (arg[0] == '\0')
			return (fail(msg, msglen, "-%c needs a file name", c));
		if (c == 's')
			o->script = arg;
		else
			o->ctl = arg;
		return (0);
	case 'v':
		o->verbose++;
		return (0);
	default:
		return (fail(msg, msglen, "unknown option -%c", c));
	}
}

/* The checks that need more than one option. */
static int
check_all(const struct rht_opts *o, char *msg, size_t msglen)
{
	if (o->backend != RHT_BACKEND_SIM &&
	    (o->script != NULL || o->ctl != NULL))
		return (fail(msg, msglen, "-%c works only with -b sim",
		    o->script != NULL ? 's' : 'c'));
	return (0);
}

int
rht_opts_parse(struct rht_opts *o, int argc, char *const argv[], char *msg,
    size_t msglen)
{
	const char *w, *arg;
	int c, i, error;

	if (msglen > 0)
		msg[0] = '\0';
	for (i = 1; i < argc; i++) {
		w = argv[i];
		if (w[0] != '-' || w[1] == '\0')
			break;
		if (strcmp(w, "--") == 0) {
			i++;
			break;
		}
		for (w++; *w != '\0'; w++) {
			c = (unsigned char)*w;
			if (strchr(with_value, c) == NULL) {
				if ((error = opt(o, c, NULL, msg, msglen)) != 0)
					return (error);
				continue;
			}
			if (w[1] != '\0') {
				arg = w + 1;
			} else if (i + 1 < argc) {
				arg = argv[++i];
			} else {
				return (
				    fail(msg, msglen, "-%c needs a value", c));
			}
			if ((error = opt(o, c, arg, msg, msglen)) != 0)
				return (error);
			break;
		}
	}
	if (i < argc)
		return (fail(msg, msglen, "unexpected argument %s", argv[i]));
	return (check_all(o, msg, msglen));
}
