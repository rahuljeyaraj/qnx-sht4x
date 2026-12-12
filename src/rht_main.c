/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * rht-sht4x: start-up, the sensor thread and shutdown.
 *
 * main() parses the options, opens the sensor's backend (the I2C bus, or
 * the simulated sensor), attaches the device path, gives up the
 * privileges only start-up needs (a security policy's type after start-up,
 * or the user given with -U), and starts two threads:
 *   - the sensor thread, the only one that talks to the sensor: it
 *     brings it up, measures on each period, runs the clients' commands
 *     and handles the timers (rht_chip.h);
 *   - the signal thread, which turns SIGTERM, SIGINT and SIGHUP into a
 *     stop event for the sensor thread.
 * The main thread then runs the resource manager until the sensor
 * thread stops it.
 */

#ifdef __USAGE
%C - driver for the Sensirion SHT4x temperature and humidity sensor

%C [options]

Sensor:
 -b backend i2c (default) or sim: a simulated SHT4x inside the driver,
            for testing without the sensor (-d and -a are ignored)
 -d path    I2C device (default /dev/i2c1)
 -a addr    I2C address, 0x44 or 0x45 (default 0x44)
 -r ms      time between measurements, 100 to 3600000 (default 1000)
 -p prec    measurement precision: high, medium or low (default high)
 -s file    sim: script of air changes and faults, played from the start
 -c file    sim: control file, read once a second and then deleted

Device:
 -n path    path to attach (default /dev/rht0)
 -m mode    permissions of the path, octal, at most 0777 (default 0644).
            Changing the period or the precision and running a heater
            pulse need write permission.
 -q n       records kept for the readers, a power of two, 16 to 65536
            (default 256)
 -U uid:gid[,gid...]
            user ID, group ID and supplementary group IDs to run as
            once the path is attached. Attaching a path needs root, so
            start as root and give -U. With a security policy, start
            the driver as that user and with its type instead:
            on -T type -u uid:gid[,gid...] %C
 -P prio    priority of the thread that talks to the sensor, 1 to 255
            (default 15)
 -v         more log output (repeat for more)

The driver runs in the foreground and logs to the system log (slog2info)
and to standard error. It stops on SIGTERM, SIGINT or SIGHUP.
#endif

#include <sys/slog2.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <secpol/secpol.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "rht.h"
#include "rht_chip.h"
#include "rht_log.h"
#include "rht_opts.h"
#include "rht_qnx.h"
#include "rht_resmgr.h"
#include "rht_simdev.h"
#include "version.h"

#ifndef RHT_VERSION
#error "RHT_VERSION is not defined; see version.h"
#endif

#define RHT_NAME     "rht-sht4x"
#define RHT_LOG_LINE 256

/* Waiting for the I2C resource manager at boot. */
#define PATH_WAIT_MS 10000

#define TICK_MS	     1000 /* RECOVERY retries, the control file */
#define SIMTICK_MS   10	  /* the simulated sensor's clock and script */

/* A script or control file is small: a few lines. */
#define SIM_FILE_MAX 8192

struct rht_drv {
	struct rht_opts o;
	struct rht_qnx *q;
	struct rht_simdev sd;
	struct rht_chip chip;
	struct rht_rm rm;
	const struct rht_bus_ops *ops;
	void *bus_arg;
	char where[48]; /* the sensor, for log lines */

	/* Sensor thread only. */
	struct rht_info info; /* what DCMD_RHT_GET_INFO returns */
	char file_buf[SIM_FILE_MAX];

	atomic_int stop_signo; /* set by the signal thread */
	int exit_code;
};

static struct rht_drv drv;
static slog2_buffer_t log_buf;
static int log_level = RHT_LOG_INFO;
static sigset_t stop_signals;

void
rht_log(int level, const char *fmt, ...)
{
	static const uint8_t severity[] = {
		[RHT_LOG_ERR] = SLOG2_ERROR,
		[RHT_LOG_WARN] = SLOG2_WARNING,
		[RHT_LOG_INFO] = SLOG2_INFO,
		[RHT_LOG_DEBUG] = SLOG2_DEBUG1,
	};
	static bool slog_failed;
	char line[RHT_LOG_LINE];
	va_list ap;
	int n;

	if (level < RHT_LOG_ERR || level > log_level)
		return;
	n = snprintf(line, sizeof(line), "%s: ", RHT_NAME);
	va_start(ap, fmt);
	vsnprintf(line + n, sizeof(line) - n, fmt, ap);
	va_end(ap);

	fprintf(stderr, "%s\n", line);
	if (log_buf != NULL &&
	    slog2c(log_buf, 0, severity[level], line) == -1 && !slog_failed) {
		slog_failed = true;
		fprintf(stderr, "%s: slog2c: %s\n", RHT_NAME, strerror(errno));
	}
}

/*
 * Registers the slog2 buffer. Without one (no slogger2 running) the
 * driver still logs to standard error.
 */
static void
log_open(int verbose)
{
	slog2_buffer_set_config_t cfg;

	memset(&cfg, 0, sizeof(cfg));
	cfg.buffer_set_name = RHT_NAME;
	cfg.num_buffers = 1;
	cfg.verbosity_level = SLOG2_DEBUG1;
	cfg.buffer_config[0].buffer_name = RHT_NAME;
	cfg.buffer_config[0].num_pages = 4;
	if (slog2_register(&cfg, &log_buf, 0) == -1) {
		log_buf = NULL;
		fprintf(stderr, "%s: slog2_register: %s\n", RHT_NAME,
		    strerror(errno));
	}
	log_level = RHT_LOG_INFO + verbose;
	if (log_level > RHT_LOG_DEBUG)
		log_level = RHT_LOG_DEBUG;
}

static uint64_t
mono_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec);
}

/*
 * Start-up needs more abilities than the driver does afterwards. With a
 * security policy in force, this changes the process to the type that the
 * policy derives from its current one with the name "run", and that type
 * has the abilities to go on with. Returns false if the type did not
 * change: there is no policy, or it has no such type. The driver then goes
 * on as it would without a policy.
 */
static bool
change_type(void)
{
	if (secpol_transition_type(NULL, NULL, 0) == -1)
		return (false);
	rht_log(RHT_LOG_INFO, "security policy: changed type after start-up");
	return (true);
}

/*
 * Gives up root for good: supplementary groups first, then the group,
 * then the user, because each later call needs the privilege the earlier
 * ones still have. setuid() as root sets the real, effective and saved
 * user IDs, so getting root back must fail afterwards.
 */
static int
drop_privileges(const struct rht_opts *o)
{
	gid_t groups[RHT_OPTS_MAX_GROUPS];
	size_t i;
	int error;

	for (i = 0; i < o->ngroups; i++)
		groups[i] = (gid_t)o->groups[i];
	if (setgroups((int)o->ngroups, groups) == -1) {
		error = errno;
		rht_log(RHT_LOG_ERR, "setgroups: %s", strerror(error));
		return (error);
	}
	if (setgid((gid_t)o->gid) == -1) {
		error = errno;
		rht_log(RHT_LOG_ERR, "setgid %u: %s", (unsigned)o->gid,
		    strerror(error));
		return (error);
	}
	if (setuid((uid_t)o->uid) == -1) {
		error = errno;
		rht_log(RHT_LOG_ERR, "setuid %u: %s", (unsigned)o->uid,
		    strerror(error));
		return (error);
	}
	if (setuid(0) != -1) {
		rht_log(RHT_LOG_ERR, "root privileges are still available");
		return (EPERM);
	}
	return (0);
}

/*
 * Reads the whole of a small file into d->file_buf. Returns its length,
 * or -1 with errno set (EFBIG if it does not fit). It is opened
 * non-blocking: if someone puts a FIFO there, the sensor thread gets
 * EAGAIN or nothing instead of waiting for a writer.
 */
static ssize_t
read_file(struct rht_drv *d, const char *path)
{
	ssize_t n, total;
	int error, fd;

	fd = open(path, O_RDONLY | O_NONBLOCK);
	if (fd == -1)
		return (-1);
	total = 0;
	for (;;) {
		n = read(fd, d->file_buf + total,
		    sizeof(d->file_buf) - (size_t)total);
		if (n == -1 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		total += n;
		if ((size_t)total == sizeof(d->file_buf)) {
			n = -1;
			errno = EFBIG;
			break;
		}
	}
	if (n == -1) {
		error = errno;
		close(fd);
		errno = error;
		return (-1);
	}
	close(fd);
	return (total);
}

static const char *
script_error(int error)
{
	switch (error) {
	case E2BIG:
		return ("too many lines");
	case EAGAIN:
		return ("too many lines waiting");
	default:
		return ("not a command");
	}
}

/* The -s script: read and started once, at start-up. */
static int
load_script(struct rht_drv *d)
{
	size_t line;
	ssize_t len;
	int error;

	len = read_file(d, d->o.script);
	if (len == -1) {
		error = errno;
		rht_log(RHT_LOG_ERR, "-s %s: %s", d->o.script, strerror(error));
		return (error);
	}
	error = rht_simdev_script(&d->sd, d->file_buf, (size_t)len, &line);
	if (error != 0) {
		rht_log(RHT_LOG_ERR, "-s %s: line %zu: %s", d->o.script, line,
		    script_error(error));
		return (error);
	}
	rht_log(RHT_LOG_INFO, "script %s: %zu line%s", d->o.script,
	    d->sd.script.n, d->sd.script.n == 1 ? "" : "s");
	return (0);
}

/*
 * The -c control file: if it exists, its lines are added and it is
 * deleted, so the next lines can be written to it. Sensor thread, each
 * tick.
 */
static void
poll_ctl(struct rht_drv *d)
{
	size_t line;
	ssize_t len;
	int error;

	len = read_file(d, d->o.ctl);
	if (len == -1) {
		error = errno;
		if (error == ENOENT)
			return;
		rht_log(RHT_LOG_WARN, "-c %s: %s", d->o.ctl, strerror(error));
	}
	if (unlink(d->o.ctl) == -1)
		rht_log(RHT_LOG_WARN, "-c %s: delete: %s", d->o.ctl,
		    strerror(errno));
	if (len == -1)
		return;
	error = rht_simdev_ctl(&d->sd, d->file_buf, (size_t)len, &line);
	if (error != 0)
		rht_log(RHT_LOG_WARN,
		    "-c %s: line %zu: %s; it and the lines "
		    "after it not run",
		    d->o.ctl, line, script_error(error));
	else
		rht_log(RHT_LOG_INFO, "control file %s read", d->o.ctl);
}

/* The simulated sensor's hooks. */
static uint64_t
sim_host_ns(void *arg)
{
	(void)arg;
	return (mono_ns());
}

static void
sim_sleep_us(void *arg, uint32_t us)
{
	struct timespec ts;

	(void)arg;
	ts.tv_sec = us / 1000000u;
	ts.tv_nsec = (long)(us % 1000000u) * 1000;
	while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
		;
}

/* The chip hooks; sensor thread. */
static void
chip_record(void *arg, struct rht_record *rec)
{
	struct rht_drv *d = arg;

	rht_rm_records(&d->rm, rec, 1);
}

/* The I2C status after a failed transfer, for its log line. */
static void
chip_xfer_detail(void *arg, char *buf, size_t len)
{
	struct rht_drv *d = arg;

	snprintf(buf, len, " (I2C status 0x%x)",
	    (unsigned)rht_qnx_i2c_status(d->q));
}

/*
 * Publishes what DCMD_RHT_GET_INFO and DCMD_RHT_GET_STATS return: the
 * configuration and serial number in force now, and the counters.
 * Sensor thread, after every event.
 */
static void
publish(struct rht_drv *d)
{
	struct rht_stats st;

	d->info.config = d->chip.core.cfg;
	d->info.serial = d->chip.core.have_serial ? d->chip.core.serial : 0;
	rht_chip_stats(&d->chip, &st);
	rht_rm_publish(&d->rm, &d->info, &st);
}

/*
 * The period_start hook of the event handling, for a SET_CONFIG with a
 * new period: the periods then fall due from now on. Sensor thread.
 */
static int
chip_period_start(void *arg, uint32_t period_ms)
{
	struct rht_drv *d = arg;

	return (rht_qnx_period_start(d->q, period_ms));
}

/* SET_CONFIG: all or nothing, as rht_chip_set_config() says. */
static void
cmd_set_config(struct rht_drv *d, struct rht_rm_cmd *cmd)
{
	cmd->error = rht_chip_set_config(&d->chip, &cmd->u.cfg);
}

static void
cmd_heater(struct rht_drv *d, struct rht_rm_cmd *cmd)
{
	struct rht_heater *h = &cmd->u.heater;

	cmd->error = rht_chip_heater(&d->chip, h->power_mw, h->time_ms,
	    &h->rec);
	h->size = sizeof(*h);
}

static void
run_cmd(struct rht_drv *d)
{
	struct rht_rm_cmd cmd;

	if (!rht_rm_cmd_take(&d->rm, &cmd))
		return;
	switch (cmd.kind) {
	case RHT_RM_CMD_SET_CONFIG:
		cmd_set_config(d, &cmd);
		break;
	case RHT_RM_CMD_HEATER:
		cmd_heater(d, &cmd);
		break;
	}
	publish(d);
	rht_rm_cmd_done(&d->rm, &cmd);
}

/*
 * The sensor thread: the only thread that talks to the sensor. It waits
 * for one event at a time on the platform layer's channel and hands it
 * to the event handling of rht_chip.c. A heater pulse keeps it busy for
 * up to about 1.1 s, so an event may be handled later than it happened.
 * Each period event carries the time its period fell due
 * (rht_qnx_period_due()) and how many periods it stands for
 * (rht_qnx_period_n()), and the event handling decides by those times,
 * not by when the event is handled.
 */
static void *
sensor_thread(void *arg)
{
	struct rht_drv *d = arg;
	enum rht_qnx_event ev;
	int error;

	rht_chip_start(&d->chip);
	publish(d);
	error = rht_qnx_period_start(d->q, d->chip.core.cfg.period_ms);
	if (error != 0) {
		rht_log(RHT_LOG_ERR, "period timer: %s", strerror(error));
		d->exit_code = 1;
		goto out_stop;
	}
	for (;;) {
		error = rht_qnx_wait(d->q, 0, &ev);
		if (error != 0) {
			rht_log(RHT_LOG_ERR, "wait: %s", strerror(error));
			/* Not from a signal: the driver cannot go on. */
			d->exit_code = 1;
			break;
		}
		switch (ev) {
		case RHT_QNX_EV_PERIOD:
			rht_chip_periods(&d->chip, rht_qnx_period_due(d->q),
			    rht_qnx_period_n(d->q));
			break;
		case RHT_QNX_EV_TICK:
			/* A fault from the control file shows this tick. */
			if (d->o.ctl != NULL)
				poll_ctl(d);
			rht_chip_tick(&d->chip);
			break;
		case RHT_QNX_EV_SIMTICK:
			rht_simdev_tick(&d->sd);
			break;
		case RHT_QNX_EV_CMD:
			run_cmd(d);
			break;
		case RHT_QNX_EV_STOP:
			goto out_stop;
		}
		publish(d);
	}

out_stop:
	rht_chip_stop(&d->chip);
	publish(d);
	error = rht_rm_stop(&d->rm, atomic_load(&d->stop_signo));
	if (error != 0) {
		rht_log(RHT_LOG_ERR, "stop pulse: %s", strerror(error));
		exit(1);
	}
	return (NULL);
}

/* Waits for a stop signal and passes it on to the sensor thread. */
static void *
signal_thread(void *arg)
{
	struct rht_drv *d = arg;
	siginfo_t info;
	int error, signo;

	for (;;) {
		signo = sigwaitinfo(&stop_signals, &info);
		if (signo == -1) {
			if (errno == EINTR)
				continue;
			rht_log(RHT_LOG_ERR, "sigwaitinfo: %s",
			    strerror(errno));
			exit(1);
		}
		atomic_store(&d->stop_signo, signo);
		error = rht_qnx_send(d->q, RHT_QNX_EV_STOP);
		if (error != 0) {
			rht_log(RHT_LOG_ERR, "stop event: %s", strerror(error));
			exit(1);
		}
		return (NULL);
	}
}

static int
rm_cmd_hook(void *arg)
{
	struct rht_drv *d = arg;

	return (rht_qnx_send(d->q, RHT_QNX_EV_CMD));
}

/* Opens what the backend needs. Start-up, before privileges are dropped. */
static int
open_backend(struct rht_drv *d)
{
	struct rht_simdev_hooks sh = {
		.now_ns = sim_host_ns,
		.sleep_us = sim_sleep_us,
		.arg = d,
	};
	int error;

	if (d->o.backend == RHT_BACKEND_SIM) {
		rht_simdev_init(&d->sd, &sh);
		d->ops = &rht_simdev_bus_ops;
		d->bus_arg = &d->sd;
		d->o.addr = SIM_ADDR;
		snprintf(d->where, sizeof(d->where), "in the simulator");
		if (d->o.script != NULL && (error = load_script(d)) != 0)
			return (error);
		return (0);
	}

	if ((error = rht_qnx_wait_path(d->o.i2c_path, PATH_WAIT_MS)) != 0) {
		rht_log(RHT_LOG_ERR, "%s: %s", d->o.i2c_path, strerror(error));
		return (error);
	}
	if ((error = rht_qnx_i2c_open(d->q, d->o.i2c_path, d->o.addr)) != 0) {
		rht_log(RHT_LOG_ERR, "open %s: %s", d->o.i2c_path,
		    strerror(error));
		return (error);
	}
	d->ops = &rht_qnx_bus_ops;
	d->bus_arg = d->q;
	snprintf(d->where, sizeof(d->where), "at 0x%02x on %s",
	    (unsigned)d->o.addr, d->o.i2c_path);
	return (0);
}

static void
init_info(struct rht_drv *d)
{
	struct rht_info *in = &d->info;

	memset(in, 0, sizeof(*in));
	in->size = sizeof(*in);
	snprintf(in->part, sizeof(in->part), "SHT4x");
	snprintf(in->version, sizeof(in->version), "%s", RHT_VERSION);
	in->backend = d->o.backend;
	if (d->o.backend == RHT_BACKEND_I2C)
		snprintf(in->bus, sizeof(in->bus), "%s", d->o.i2c_path);
	in->addr = d->o.addr;
	in->config = d->o.cfg;
	in->record_size = sizeof(struct rht_record);
	in->ring_size = d->o.ring;
}

static int
start_sensor_thread(struct rht_drv *d, pthread_t *tid)
{
	struct sched_param sp;
	pthread_attr_t attr;
	int error;

	pthread_attr_init(&attr);
	pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
	pthread_attr_setschedpolicy(&attr, SCHED_RR);
	memset(&sp, 0, sizeof(sp));
	sp.sched_priority = d->o.prio;
	pthread_attr_setschedparam(&attr, &sp);
	error = pthread_create(tid, &attr, sensor_thread, d);
	pthread_attr_destroy(&attr);
	if (error != 0) {
		rht_log(RHT_LOG_ERR, "sensor thread at priority %d: %s",
		    d->o.prio, strerror(error));
		return (error);
	}
	pthread_setname_np(*tid, "rht-chip");
	return (0);
}

static void
log_start(struct rht_drv *d)
{
	char what[64];

	snprintf(what, sizeof(what), "every %u ms, %s precision",
	    (unsigned)d->o.cfg.period_ms,
	    rht_opts_prec_name(d->o.cfg.precision));
	if (d->o.backend == RHT_BACKEND_SIM)
		rht_log(RHT_LOG_INFO, "simulated SHT4x, %s, %s, driver %s",
		    what, d->o.path, RHT_VERSION);
	else
		rht_log(RHT_LOG_INFO,
		    "SHT4x at 0x%02x on %s, %s, %s, driver %s",
		    (unsigned)d->o.addr, d->o.i2c_path, what, d->o.path,
		    RHT_VERSION);
	/* The attach may have set the permissions of a security policy. */
	rht_log(RHT_LOG_INFO, "%s mode %04o, running as uid %d gid %d",
	    d->o.path, (unsigned)(d->rm.attr.mode & 0777), (int)getuid(),
	    (int)getgid());
}

/*
 * Stops the signal thread, which may be waiting for a signal or may
 * have passed one on already, so that nothing uses the driver's state
 * while it is torn down. Its ID stays valid until it is joined.
 */
static void
stop_signal_thread(pthread_t tid)
{
	pthread_cancel(tid);
	pthread_join(tid, NULL);
}

int
main(int argc, char *argv[])
{
	struct rht_drv *d = &drv;
	struct rht_rm_hooks rh = { .arg = d, .cmd = rm_cmd_hook };
	struct rht_chip_hooks ch = {
		.arg = d,
		.record = chip_record,
		.period_start = chip_period_start,
	};
	pthread_t chip_tid, sig_tid;
	char msg[160];
	bool typed;
	int error;

	rht_opts_default(&d->o);
	if (rht_opts_parse(&d->o, argc, argv, msg, sizeof(msg)) != 0) {
		fprintf(stderr, "%s: %s\n", RHT_NAME, msg);
		fprintf(stderr, "%s: see \"use %s\"\n", RHT_NAME, RHT_NAME);
		return (1);
	}
	log_open(d->o.verbose);

	/*
	 * Blocked before any thread exists, so that every thread inherits
	 * the mask and only the signal thread takes these signals.
	 */
	sigemptyset(&stop_signals);
	sigaddset(&stop_signals, SIGTERM);
	sigaddset(&stop_signals, SIGINT);
	sigaddset(&stop_signals, SIGHUP);
	error = pthread_sigmask(SIG_BLOCK, &stop_signals, NULL);
	if (error != 0) {
		rht_log(RHT_LOG_ERR, "pthread_sigmask: %s", strerror(error));
		return (1);
	}

	if ((error = rht_qnx_create(&d->q)) != 0) {
		rht_log(RHT_LOG_ERR, "channel: %s", strerror(error));
		return (1);
	}
	if (open_backend(d) != 0)
		goto out_destroy;
	init_info(d);
	if (rht_rm_attach(&d->rm, d->o.path, (mode_t)d->o.mode, d->o.ring,
		&d->info, &rh) != 0)
		goto out_destroy;
	/*
	 * Here the path is attached and the bus is open, which the type after
	 * start-up then needs no abilities for. With a policy the driver can
	 * be started as its user instead of root, and -U has nothing to drop.
	 */
	typed = change_type();
	if (d->o.drop && (!typed || geteuid() == 0)) {
		if (drop_privileges(&d->o) != 0)
			goto out_detach;
	} else if (geteuid() == 0) {
		rht_log(RHT_LOG_WARN,
		    "running as root; give -U to run as another user");
	}

	if (d->o.backend == RHT_BACKEND_I2C)
		ch.xfer_detail = chip_xfer_detail;
	if (rht_chip_init(&d->chip, d->ops, d->bus_arg, d->o.addr, &d->o.cfg,
		d->where, &ch) != 0) {
		rht_log(RHT_LOG_ERR, "sensor set-up refused");
		goto out_detach;
	}
	if ((error = rht_qnx_tick_start(d->q, TICK_MS)) != 0) {
		rht_log(RHT_LOG_ERR, "tick timer: %s", strerror(error));
		goto out_detach;
	}
	if (d->o.backend == RHT_BACKEND_SIM &&
	    (error = rht_qnx_simtick_start(d->q, SIMTICK_MS)) != 0) {
		rht_log(RHT_LOG_ERR, "simulator timer: %s", strerror(error));
		goto out_detach;
	}

	log_start(d);
	if (start_sensor_thread(d, &chip_tid) != 0)
		goto out_detach;
	error = pthread_create(&sig_tid, NULL, signal_thread, d);
	if (error != 0) {
		rht_log(RHT_LOG_ERR, "pthread_create: %s", strerror(error));
		/* Stops the sensor thread, which then stops the dispatch loop.
		 */
		if (rht_qnx_send(d->q, RHT_QNX_EV_STOP) == 0)
			(void)rht_rm_run(&d->rm);
		pthread_join(chip_tid, NULL);
		goto out_detach;
	}
	pthread_setname_np(sig_tid, "rht-signal");

	if (rht_rm_run(&d->rm) != 0) {
		/* The sensor thread still runs: stop it before waiting. */
		d->exit_code = 1;
		(void)rht_qnx_send(d->q, RHT_QNX_EV_STOP);
	}
	pthread_join(chip_tid, NULL);
	stop_signal_thread(sig_tid);
	if (d->rm.stop_signo != 0)
		rht_log(RHT_LOG_INFO, "%s: stopped",
		    strsignal(d->rm.stop_signo));
	else
		rht_log(RHT_LOG_INFO, "stopped");
	rht_rm_detach(&d->rm);
	rht_qnx_destroy(d->q);
	return (d->exit_code);

out_detach:
	rht_rm_detach(&d->rm);
out_destroy:
	rht_qnx_destroy(d->q);
	return (1);
}
