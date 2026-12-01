/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Tests of the option parser (src/rht_opts.c): the defaults, every
 * option with good and bad values, grouping, and the checks across
 * options. A bad option must name itself and the values it takes in the
 * message.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "rht.h"
#include "rht_opts.h"
#include "t.h"

#define MAX_ARGS 40

static struct rht_opts o;
static char msg[160];

/* Parses the words of line (split at spaces) after a program name. */
static int
parse(const char *line)
{
	static char buf[512];
	char *argv[MAX_ARGS + 1], *p;
	int argc;

	rht_opts_default(&o);
	(void)snprintf(buf, sizeof(buf), "%s", line);
	argc = 0;
	argv[argc++] = "rht-sht4x";
	for (p = strtok(buf, " "); p != NULL && argc < MAX_ARGS;
	     p = strtok(NULL, " "))
		argv[argc++] = p;
	argv[argc] = NULL;
	return (rht_opts_parse(&o, argc, argv, msg, sizeof(msg)));
}

static void
test_defaults(void)
{
	if (!T_EQ_U32(parse(""), 0))
		t_diag("%s", msg);
	T_ASSERT(strcmp(o.i2c_path, "/dev/i2c1") == 0);
	T_EQ_U32(o.addr, 0x44);
	T_ASSERT(strcmp(o.path, "/dev/rht0") == 0);
	T_EQ_U32(o.cfg.size, sizeof(struct rht_config));
	T_EQ_U32(o.cfg.period_ms, 1000);
	T_EQ_U32(o.cfg.precision, RHT_PREC_HIGH);
	T_EQ_U32(o.ring, 256);
	T_EQ_U32(o.mode, 0644);
	T_ASSERT(!o.drop);
	T_EQ_I64(o.prio, 15);
	T_EQ_U32(o.backend, RHT_BACKEND_I2C);
	T_ASSERT(o.script == NULL);
	T_ASSERT(o.ctl == NULL);
	T_EQ_I64(o.verbose, 0);
	T_EQ_U32(msg[0], 0);
}

static void
test_good_values(void)
{
	if (!T_EQ_U32(parse("-d /dev/i2c3 -a 0x45 -n /dev/rht1 -r 3600000 "
			    "-p low -q 65536 -m 0440 -P 255 -b sim -s a.txt "
			    "-c /tmp/ctl"),
		0)) {
		t_diag("%s", msg);
		return;
	}
	T_ASSERT(strcmp(o.i2c_path, "/dev/i2c3") == 0);
	T_EQ_U32(o.addr, 0x45);
	T_ASSERT(strcmp(o.path, "/dev/rht1") == 0);
	T_EQ_U32(o.cfg.period_ms, 3600000);
	T_EQ_U32(o.cfg.precision, RHT_PREC_LOW);
	T_EQ_U32(o.ring, 65536);
	T_EQ_U32(o.mode, 0440);
	T_EQ_I64(o.prio, 255);
	T_EQ_U32(o.backend, RHT_BACKEND_SIM);
	T_ASSERT(strcmp(o.script, "a.txt") == 0);
	T_ASSERT(strcmp(o.ctl, "/tmp/ctl") == 0);

	T_EQ_U32(parse("-r 100 -p medium -q 16 -P 1 -m 0 -a 0x44 -b i2c"), 0);
	T_EQ_U32(o.cfg.period_ms, 100);
	T_EQ_U32(o.cfg.precision, RHT_PREC_MEDIUM);
	T_EQ_U32(o.ring, 16);
	T_EQ_I64(o.prio, 1);
	T_EQ_U32(o.mode, 0);
	T_EQ_U32(o.addr, 0x44);
	T_EQ_U32(o.backend, RHT_BACKEND_I2C);
	T_EQ_U32(parse("-p high -m 777"), 0);
	T_EQ_U32(o.cfg.precision, RHT_PREC_HIGH);
	T_EQ_U32(o.mode, 0777);
}

/* The 31-character limit of -d is the size of rht_info.bus. */
static void
test_paths(void)
{
	char line[300];

	/* "-d /" and a path of RHT_PATH_LEN - 1 characters in all. */
	memset(line, 0, sizeof(line));
	memcpy(line, "-d /", 4);
	memset(line + 4, 'd', RHT_PATH_LEN - 2);
	T_EQ_U32(parse(line), 0);
	T_EQ_U32(strlen(o.i2c_path), RHT_PATH_LEN - 1);
	line[4 + RHT_PATH_LEN - 2] = 'd';
	T_EQ_U32(parse(line), EINVAL);
	T_ASSERT(strstr(msg, "-d") != NULL && strstr(msg, "31") != NULL);
	T_EQ_U32(parse("-d dev/i2c1"), EINVAL);
	T_EQ_U32(parse("-d /"), EINVAL);
	T_EQ_U32(parse("-n rht0"), EINVAL);
	T_ASSERT(strstr(msg, "-n rht0") != NULL);
	T_EQ_U32(parse("-n /"), EINVAL);

	memset(line, 0, sizeof(line));
	memcpy(line, "-n /", 4);
	memset(line + 4, 'x', RHT_OPTS_PATH_MAX - 2);
	T_EQ_U32(parse(line), 0);
	T_EQ_U32(strlen(o.path), RHT_OPTS_PATH_MAX - 1);
	line[4 + RHT_OPTS_PATH_MAX - 2] = 'x';
	T_EQ_U32(parse(line), EINVAL);
}

/* Each bad value names the option and lists what it takes. */
static void
test_bad_values(void)
{
	static const struct {
		const char *line;
		const char *in_msg;
	} bad[] = {
		{ "-a 0x46", "-a 0x46: must be 0x44 or 0x45" },
		{ "-a 68", "0x44 or 0x45" },
		{ "-a 0X44", "0x44 or 0x45" },
		{ "-r 99", "-r 99: must be 100 to 3600000 (ms)" },
		{ "-r 3600001", "100 to 3600000" },
		{ "-r 1s", "100 to 3600000" },
		{ "-r -100", "100 to 3600000" },
		{ "-r 99999999999", "100 to 3600000" },
		{ "-p max", "-p max: must be high, medium or low" },
		{ "-p HIGH", "high, medium or low" },
		{ "-q 100", "-q 100: must be a power of two, 16 to 65536" },
		{ "-q 8", "power of two" },
		{ "-q 131072", "power of two" },
		{ "-m 0800", "-m 0800: must be octal, 0 to 0777" },
		{ "-m 01000", "octal" },
		{ "-m x", "octal" },
		{ "-P 0", "-P 0: must be 1 to 255" },
		{ "-P 256", "1 to 255" },
		{ "-b spi", "-b spi: must be i2c or sim" },
		{ "-U 0:0", "-U 0:0: must be uid:gid" },
		{ "-U 1000", "uid:gid" },
		{ "-U 1000:", "uid:gid" },
		{ "-U :1000", "uid:gid" },
		{ "-U 1000:1000,", "uid:gid" },
		{ "-U 1000:x", "uid:gid" },
		{ "-U 1000:1000,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17",
		    "at most 16 groups" },
		{ "-x", "unknown option -x" },
		{ "-r", "-r needs a value" },
		{ "extra", "unexpected argument extra" },
		{ "-v extra", "unexpected argument extra" },
		{ "-s a.txt", "-s works only with -b sim" },
		{ "-c ctl", "-c works only with -b sim" },
		{ "-b i2c -s a.txt", "-s works only with -b sim" },
	};
	size_t i;

	for (i = 0; i < T_NCASES(bad); i++) {
		if (!T_EQ_U32(parse(bad[i].line), EINVAL) ||
		    !T_ASSERT(strstr(msg, bad[i].in_msg) != NULL))
			t_diag("\"%s\" gave \"%s\"", bad[i].line, msg);
	}
}

static void
test_ids(void)
{
	T_EQ_U32(parse("-U 1000:1000,525"), 0);
	T_ASSERT(o.drop);
	T_EQ_U32(o.uid, 1000);
	T_EQ_U32(o.gid, 1000);
	T_EQ_U32(o.ngroups, 1);
	T_EQ_U32(o.groups[0], 525);

	T_EQ_U32(parse("-U 1000:1000"), 0);
	T_EQ_U32(o.ngroups, 0);
	T_EQ_U32(parse("-U 1:0,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15"), 0);
	T_EQ_U32(o.ngroups, RHT_OPTS_MAX_GROUPS);
	T_EQ_U32(o.groups[15], 15);
	T_EQ_U32(parse("-U 2147483647:2147483647"), 0);
	T_EQ_U32(o.uid, 2147483647u);
	T_EQ_U32(parse("-U 2147483648:1"), EINVAL);
}

/* getopt()'s rules: grouping, values in the same word, "--". */
static void
test_grouping(void)
{
	T_EQ_U32(parse("-vvv"), 0);
	T_EQ_I64(o.verbose, 3);
	T_EQ_U32(parse("-vr200 -plow"), 0);
	T_EQ_I64(o.verbose, 1);
	T_EQ_U32(o.cfg.period_ms, 200);
	T_EQ_U32(o.cfg.precision, RHT_PREC_LOW);
	T_EQ_U32(parse("-v -- -r"), EINVAL);
	T_ASSERT(strstr(msg, "unexpected argument -r") != NULL);
	T_EQ_U32(parse("-v --"), 0);
	T_EQ_U32(parse("-bsim -sfile -v"), 0);
	T_EQ_U32(o.backend, RHT_BACKEND_SIM);
	T_ASSERT(strcmp(o.script, "file") == 0);
	/* The value of -r is the next word, even if it looks like an option. */
	T_EQ_U32(parse("-r -v"), EINVAL);
	T_ASSERT(strstr(msg, "-r -v") != NULL);
}

static void
test_prec_names(void)
{
	T_ASSERT(strcmp(rht_opts_prec_name(RHT_PREC_HIGH), "high") == 0);
	T_ASSERT(strcmp(rht_opts_prec_name(RHT_PREC_MEDIUM), "medium") == 0);
	T_ASSERT(strcmp(rht_opts_prec_name(RHT_PREC_LOW), "low") == 0);
	T_ASSERT(strcmp(rht_opts_prec_name(3), "?") == 0);
}

/* A small message buffer is cut, not overrun. */
static void
test_short_msg(void)
{
	char small[8];
	char *argv[] = { "rht-sht4x", "-r", "1", NULL };

	rht_opts_default(&o);
	T_EQ_U32(rht_opts_parse(&o, 3, argv, small, sizeof(small)), EINVAL);
	T_EQ_U32(strlen(small), sizeof(small) - 1);
	rht_opts_default(&o);
	T_EQ_U32(rht_opts_parse(&o, 3, argv, NULL, 0), EINVAL);
}

int
main(void)
{
	static const struct t_case cases[] = {
		T_CASE(test_defaults),
		T_CASE(test_good_values),
		T_CASE(test_paths),
		T_CASE(test_bad_values),
		T_CASE(test_ids),
		T_CASE(test_grouping),
		T_CASE(test_prec_names),
		T_CASE(test_short_msg),
	};

	return (t_main(cases, T_NCASES(cases)));
}
