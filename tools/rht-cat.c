/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * rht-cat: a client of the rht-sht4x resource manager. It prints the
 * records read from the device, one per line, and runs the devctl()
 * commands of include/rht.h. It needs nothing but that header.
 */

/* clang-format off */
#ifdef __USAGE
%C - print records from the rht-sht4x driver and run its commands

%C [-d path] [-n count] [-w] [-f]
%C [-d path] -i | -s | -C ms,prec | -H mW,ms

 -d path    device (default /dev/rht0)
 -n count   stop after count records (default: until interrupted)
 -w         non-blocking reads, waiting in select() between them
 -f         skip to the newest record before reading (DCMD_RHT_FLUSH)
 -i         print what the driver runs on
 -s         print the counters of the driver
 -C ms,prec set the time between measurements (100 to 3600000 ms) and
            the precision (high, medium or low); needs write permission
            on the device
 -H mW,ms   run one heater pulse of 20, 110 or 200 mW for 100 or 1000 ms
            and print its record; needs write permission on the device

A record line holds the time in seconds (CLOCK_MONOTONIC), the sequence
number, the flags (or -), the temperature in degrees Celsius and the
relative humidity in percent. Humidity outside 0 to 100 percent is shown
clamped, marked with a star and the CLAMPED flag. On SIGINT or SIGTERM,
or after count records, a summary goes to standard error: records, gaps
in the sequence numbers, and records flagged LOST.

Exit status: 0 on success, 1 on an error, 2 for a bad option.
#endif
/* clang-format on */

#include <sys/select.h>

#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "rht.h"

#define NAME	 "rht-cat"
#define READ_MAX 16 /* records per read() */

/* Humidity is shown clamped to the physical range, 0 to 100 %RH. */
#define RH_MIN_MPCT 0
#define RH_MAX_MPCT 100000

static volatile sig_atomic_t stop;

/* What the summary reports. */
struct tally {
	uint64_t records;  /* read */
	uint64_t seq_gaps; /* records whose seq is not the last + 1 */
	uint64_t lost;	   /* records flagged RHT_REC_LOST */
	uint64_t wakeups;  /* select() returns with data */
	bool have_seq;
	uint32_t last_seq;
};

static void
on_signal(int signo)
{
	(void)signo;
	stop = 1;
}

static void
usage(void)
{
	fprintf(stderr, "%s: see \"use %s\"\n", NAME, NAME);
	exit(2);
}

static void
flag_names(uint8_t flags, char *buf, size_t len)
{
	static const struct {
		uint8_t bit;
		const char *name;
	} f[] = {
		{ RHT_REC_LOST, "LOST" },
		{ RHT_REC_HEATED, "HEATED" },
		{ RHT_REC_CLAMPED, "CLAMPED" },
		{ RHT_REC_CONFIG, "CONFIG" },
		{ RHT_REC_RESTART, "RESTART" },
	};
	size_t i, n;

	buf[0] = '\0';
	for (i = 0; i < sizeof(f) / sizeof(f[0]); i++) {
		if ((flags & f[i].bit) == 0)
			continue;
		n = strlen(buf);
		snprintf(buf + n, len - n, "%s%s", n == 0 ? "" : ",",
		    f[i].name);
	}
	if (buf[0] == '\0')
		snprintf(buf, len, "-");
}

/* A value in thousandths as a decimal number with a sign. */
static void
milli(char *buf, size_t len, int32_t v)
{
	uint32_t a = v < 0 ? (uint32_t)(-(int64_t)v) : (uint32_t)v;

	snprintf(buf, len, "%c%u.%03u", v < 0 ? '-' : '+', (unsigned)(a / 1000),
	    (unsigned)(a % 1000));
}

static void
print_record(const struct rht_record *r)
{
	char fl[48], t[16], rh[16];
	int32_t mpct;
	bool clamped;

	flag_names(r->flags, fl, sizeof(fl));
	mpct = r->rh_mpct;
	clamped = mpct < RH_MIN_MPCT || mpct > RH_MAX_MPCT;
	if (mpct < RH_MIN_MPCT)
		mpct = RH_MIN_MPCT;
	else if (mpct > RH_MAX_MPCT)
		mpct = RH_MAX_MPCT;
	milli(t, sizeof(t), r->t_mc);
	milli(rh, sizeof(rh), mpct);
	printf("%llu.%09llu %10u %-14s %9s C %8s%s %%RH\n",
	    (unsigned long long)(r->t_ns / 1000000000u),
	    (unsigned long long)(r->t_ns % 1000000000u), (unsigned)r->seq, fl,
	    t, rh, clamped ? "*" : "");
}

static void
count(struct tally *t, const struct rht_record *r)
{
	t->records++;
	if (t->have_seq && r->seq != t->last_seq + 1)
		t->seq_gaps++;
	t->have_seq = true;
	t->last_seq = r->seq;
	if ((r->flags & RHT_REC_LOST) != 0)
		t->lost++;
}

static void
summary(const struct tally *t, bool wait)
{
	fprintf(stderr, "%s: %llu records, seq gaps %llu, LOST %llu", NAME,
	    (unsigned long long)t->records, (unsigned long long)t->seq_gaps,
	    (unsigned long long)t->lost);
	if (wait)
		fprintf(stderr, ", select wake-ups %llu",
		    (unsigned long long)t->wakeups);
	fprintf(stderr, "\n");
}

/* Waits in select() until fd has records. Returns 0, or an errno. */
static int
wait_input(int fd, struct tally *t)
{
	fd_set rfds;
	int n;

	FD_ZERO(&rfds);
	FD_SET(fd, &rfds);
	n = select(fd + 1, &rfds, NULL, NULL, NULL);
	if (n == -1)
		return (errno);
	if (n > 0 && FD_ISSET(fd, &rfds))
		t->wakeups++;
	return (0);
}

static int
stream(int fd, uint64_t want, bool wait)
{
	struct rht_record r[READ_MAX];
	struct tally t;
	ssize_t got;
	size_t i, n;
	int error;

	memset(&t, 0, sizeof(t));
	error = 0;
	while (!stop && (want == 0 || t.records < want)) {
		got = read(fd, r, sizeof(r));
		if (got == -1) {
			if (errno == EINTR)
				break;
			if (errno == EAGAIN && wait) {
				if ((error = wait_input(fd, &t)) == EINTR) {
					error = 0;
					break;
				}
				if (error != 0) {
					fprintf(stderr, "%s: select: %s\n",
					    NAME, strerror(error));
					break;
				}
				continue;
			}
			error = errno;
			fprintf(stderr, "%s: read: %s\n", NAME,
			    strerror(error));
			break;
		}
		if (got == 0 || got % (ssize_t)sizeof(r[0]) != 0) {
			fprintf(stderr,
			    "%s: read %zd bytes, not whole records\n", NAME,
			    got);
			error = EIO;
			break;
		}
		n = (size_t)got / sizeof(r[0]);
		for (i = 0; i < n && (want == 0 || t.records < want); i++) {
			count(&t, &r[i]);
			print_record(&r[i]);
		}
		fflush(stdout);
	}
	summary(&t, wait);
	return (error == 0 ? 0 : 1);
}

static int
command(int fd, int dcmd, void *data, size_t len, const char *what)
{
	int error;

	error = devctl(fd, dcmd, data, len, NULL);
	if (error != EOK) {
		fprintf(stderr, "%s: %s: %s\n", NAME, what, strerror(error));
		return (1);
	}
	return (0);
}

static const char *
prec_name(uint32_t p)
{
	switch (p) {
	case RHT_PREC_HIGH:
		return ("high");
	case RHT_PREC_MEDIUM:
		return ("medium");
	case RHT_PREC_LOW:
		return ("low");
	default:
		return ("?");
	}
}

static int
cmd_info(int fd)
{
	struct rht_info in;

	memset(&in, 0, sizeof(in));
	in.size = sizeof(in);
	if (command(fd, DCMD_RHT_GET_INFO, &in, sizeof(in), "GET_INFO") != 0)
		return (1);
	printf("part        %s\n", in.part);
	printf("driver      %s\n", in.version);
	if (in.backend == RHT_BACKEND_SIM)
		printf("backend     sim (simulated sensor)\n");
	else
		printf("backend     i2c, %s at 0x%02x\n", in.bus,
		    (unsigned)in.addr);
	if (in.serial != 0)
		printf("serial      0x%08x\n", (unsigned)in.serial);
	else
		printf("serial      not known yet\n");
	printf("config      every %u ms, %s precision\n",
	    (unsigned)in.config.period_ms, prec_name(in.config.precision));
	printf("records     %u bytes, ring of %u\n", (unsigned)in.record_size,
	    (unsigned)in.ring_size);
	return (0);
}

static const char *
state_name(uint32_t s)
{
	switch (s) {
	case RHT_STATE_INIT:
		return ("INIT");
	case RHT_STATE_RUN:
		return ("RUN");
	case RHT_STATE_RECOVERY:
		return ("RECOVERY");
	default:
		return ("?");
	}
}

static int
cmd_stats(int fd)
{
	struct rht_stats s;

	memset(&s, 0, sizeof(s));
	s.size = sizeof(s);
	if (command(fd, DCMD_RHT_GET_STATS, &s, sizeof(s), "GET_STATS") != 0)
		return (1);
	printf("state          %s\n", state_name(s.state));
	printf("records        %llu\n", (unsigned long long)s.records);
	printf("i2c_errors     %u\n", (unsigned)s.i2c_errors);
	printf("crc_errors     %u\n", (unsigned)s.crc_errors);
	printf("read_retries   %u\n", (unsigned)s.read_retries);
	printf("skipped        %u\n", (unsigned)s.skipped);
	printf("recoveries     %u\n", (unsigned)s.recoveries);
	printf("sensor_changes %u\n", (unsigned)s.sensor_changes);
	printf("heater_pulses  %u\n", (unsigned)s.heater_pulses);
	printf("heater_ms      %llu\n", (unsigned long long)s.heater_ms);
	printf("fd_records     %llu\n", (unsigned long long)s.fd_records);
	printf("fd_lost        %llu\n", (unsigned long long)s.fd_lost);
	return (0);
}

/* Two numbers separated by a comma; the second may be a word. */
static bool
split2(const char *arg, unsigned long *a, const char **rest)
{
	char *end;

	if (*arg < '0' || *arg > '9')
		return (false);
	errno = 0;
	*a = strtoul(arg, &end, 10);
	if (errno != 0 || *end != ',' || end[1] == '\0')
		return (false);
	*rest = end + 1;
	return (true);
}

/* "-C ms,prec" into c. Returns false for a malformed value. */
static bool
parse_config(const char *arg, struct rht_config *c)
{
	unsigned long ms;
	const char *p;

	memset(c, 0, sizeof(*c));
	c->size = sizeof(*c);
	if (!split2(arg, &ms, &p) || ms > UINT32_MAX)
		return (false);
	c->period_ms = (uint32_t)ms;
	if (strcmp(p, "high") == 0)
		c->precision = RHT_PREC_HIGH;
	else if (strcmp(p, "medium") == 0)
		c->precision = RHT_PREC_MEDIUM;
	else if (strcmp(p, "low") == 0)
		c->precision = RHT_PREC_LOW;
	else
		return (false);
	return (true);
}

/* "-H mW,ms" into h. Returns false for a malformed value. */
static bool
parse_heater(const char *arg, struct rht_heater *h)
{
	unsigned long mw, ms;
	const char *p;
	char *end;

	memset(h, 0, sizeof(*h));
	h->size = sizeof(*h);
	if (!split2(arg, &mw, &p) || *p < '0' || *p > '9')
		return (false);
	errno = 0;
	ms = strtoul(p, &end, 10);
	if (errno != 0 || *end != '\0' || mw > UINT32_MAX || ms > UINT32_MAX)
		return (false);
	h->power_mw = (uint32_t)mw;
	h->time_ms = (uint32_t)ms;
	return (true);
}

static int
cmd_config(int fd, struct rht_config *c)
{
	if (command(fd, DCMD_RHT_SET_CONFIG, c, sizeof(*c), "SET_CONFIG") != 0)
		return (1);
	printf("configuration changed: every %u ms, %s precision\n",
	    (unsigned)c->period_ms, prec_name(c->precision));
	return (0);
}

static int
cmd_heater(int fd, struct rht_heater *h)
{
	if (command(fd, DCMD_RHT_HEATER, h, sizeof(*h), "HEATER") != 0)
		return (1);
	print_record(&h->rec);
	return (0);
}

int
main(int argc, char *argv[])
{
	const char *path = "/dev/rht0", *cfg = NULL, *heat = NULL;
	bool wait = false, info = false, stats = false, flush = false;
	struct rht_config config;
	struct rht_heater heater;
	struct sigaction sa;
	uint64_t want = 0;
	char *end;
	int c, fd, rc;

	while ((c = getopt(argc, argv, "C:d:fH:in:sw")) != -1) {
		switch (c) {
		case 'C':
			cfg = optarg;
			break;
		case 'd':
			path = optarg;
			break;
		case 'f':
			flush = true;
			break;
		case 'H':
			heat = optarg;
			break;
		case 'i':
			info = true;
			break;
		case 'n':
			errno = 0;
			want = strtoull(optarg, &end, 10);
			if (errno != 0 || *end != '\0' || want == 0 ||
			    optarg[0] < '0' || optarg[0] > '9')
				usage();
			break;
		case 's':
			stats = true;
			break;
		case 'w':
			wait = true;
			break;
		default:
			usage();
		}
	}
	if (optind != argc)
		usage();
	/* Bad values are reported before the device is touched. */
	if (cfg != NULL && !parse_config(cfg, &config)) {
		fprintf(stderr, "%s: -C %s: must be ms,high|medium|low\n", NAME,
		    cfg);
		return (2);
	}
	if (heat != NULL && !parse_heater(heat, &heater)) {
		fprintf(stderr, "%s: -H %s: must be mW,ms\n", NAME, heat);
		return (2);
	}

	/*
	 * Changing the configuration and heating need a descriptor opened
	 * for writing. If the device does not allow that, ask anyway on a
	 * read-only one, so the driver's own answer is shown.
	 */
	fd = -1;
	if (cfg != NULL || heat != NULL) {
		fd = open(path, O_RDWR);
		if (fd == -1 && errno == EACCES)
			fprintf(stderr,
			    "%s: %s: no write permission; asking read-only\n",
			    NAME, path);
	}
	if (fd == -1)
		fd = open(path, O_RDONLY | (wait ? O_NONBLOCK : 0));
	if (fd == -1) {
		fprintf(stderr, "%s: %s: %s\n", NAME, path, strerror(errno));
		return (1);
	}

	if (cfg != NULL || heat != NULL || info || stats) {
		rc = 0;
		if (cfg != NULL && rc == 0)
			rc = cmd_config(fd, &config);
		if (heat != NULL && rc == 0)
			rc = cmd_heater(fd, &heater);
		if (info && rc == 0)
			rc = cmd_info(fd);
		if (stats && rc == 0)
			rc = cmd_stats(fd);
		close(fd);
		return (rc);
	}

	if (flush && command(fd, DCMD_RHT_FLUSH, NULL, 0, "FLUSH") != 0) {
		close(fd);
		return (1);
	}

	/* No SA_RESTART: a signal ends a blocked read() with EINTR. */
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	rc = stream(fd, want, wait);
	close(fd);
	return (rc);
}
