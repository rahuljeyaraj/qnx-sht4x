/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * QNX platform layer. See rht_qnx.h for what each function does and
 * which thread calls it.
 *
 * The I2C bus is a client connection to a QNX I2C master driver
 * (DCMD_I2C_* in <hw/i2c.h>). The events are pulses on a private
 * channel: the timers send them, and other threads send them with
 * rht_qnx_send().
 */

#include <sys/neutrino.h>

#include <devctl.h>
#include <errno.h>
#include <fcntl.h>
#include <hw/i2c.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "rht_bus.h"
#include "rht_qnx.h"

#if RHT_QNX_XFER_MAX > MAX_I2C_DATA_LEN
#error "RHT_QNX_XFER_MAX must not exceed MAX_I2C_DATA_LEN in <hw/i2c.h>"
#endif

#define NS_PER_US 1000ULL
#define NS_PER_MS 1000000ULL
#define NS_PER_S  1000000000ULL

/* How often rht_qnx_wait_path() looks for the path. */
#define RHT_QNX_PATH_POLL_MS 100

/* Device addresses are 7 bits (rht_bus.h). */
#define RHT_QNX_ADDR_MAX 0x7f

/*
 * The I2C driver answers EAGAIN while another client's transfer holds
 * the bus, which is shared with other devices. Try again this many
 * times, this long apart, before giving up.
 */
#define RHT_QNX_EAGAIN_RETRIES 10
#define RHT_QNX_EAGAIN_WAIT_US 1000

/*
 * Waits shorter than this spin. A sleep lasts until the next clock tick
 * at the earliest, which is longer than such a wait needs to be.
 */
#define RHT_QNX_SPIN_MAX_US 100

/*
 * Each event has its own pulse code on the private channel: the event
 * number above the first code free for programs.
 */
#define RHT_QNX_PULSE_CODE(ev) (_PULSE_CODE_MINAVAIL + (int)(ev))
#define RHT_QNX_EV_LAST	       RHT_QNX_EV_SIMTICK

/* The devctl header in front of the data; both have the same size. */
union rht_qnx_i2c_hdr {
	i2c_send_t send;
	i2c_recv_t recv;
};

/* The header and the data, rounded up to whole words. */
#define RHT_QNX_MSG_BYTES (sizeof(union rht_qnx_i2c_hdr) + RHT_QNX_XFER_MAX)
#define RHT_QNX_MSG_WORDS ((RHT_QNX_MSG_BYTES + 3) / 4)

struct rht_qnx_timer {
	bool created;
	timer_t id;
};

struct rht_qnx {
	int chid; /* private channel the pulses arrive on */
	int coid; /* our own connection to it */

	int i2c_fd;
	uint8_t i2c_addr;
	uint32_t i2c_status; /* status bits of the last failed transfer */
	/*
	 * The devctl message: an i2c_send_t or i2c_recv_t header, then the
	 * data. Words, so that the header is aligned.
	 */
	uint32_t i2c_msg[RHT_QNX_MSG_WORDS];

	struct rht_qnx_timer period;
	struct rht_qnx_timer tick;
	struct rht_qnx_timer simtick;

	/*
	 * The period timer sends its generation in each pulse, so a pulse
	 * of a timer started before can be told apart and dropped.
	 */
	unsigned int period_gen;
	uint64_t period_t0_ns; /* when the period timer was started */
	uint64_t period_ns;
	uint64_t period_count; /* periods due since period_t0_ns */
	uint64_t period_due_ns;
	uint64_t period_n; /* periods the latest period pulse stands for */
};

static int rht_qnx_write(void *arg, uint8_t addr, const uint8_t *buf,
    size_t len);
static int rht_qnx_read(void *arg, uint8_t addr, uint8_t *buf, size_t len);
static void rht_qnx_delay_us(void *arg, uint32_t us);
static uint64_t rht_qnx_now_ns(void *arg);

const struct rht_bus_ops rht_qnx_bus_ops = {
	.write = rht_qnx_write,
	.read = rht_qnx_read,
	.delay_us = rht_qnx_delay_us,
	.now_ns = rht_qnx_now_ns,
};

/*
 * CLOCK_MONOTONIC, not CLOCK_REALTIME: record times and the heater
 * guard's pauses must not move when the time of day is set.
 */
static uint64_t
rht_qnx_clock_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ((uint64_t)ts.tv_sec * NS_PER_S + (uint64_t)ts.tv_nsec);
}

static void
rht_qnx_sleep_us(uint32_t us)
{
	struct timespec ts;

	ts.tv_sec = us / 1000000u;
	ts.tv_nsec = (long)(us % 1000000u) * 1000;
	while (nanosleep(&ts, &ts) == -1 && errno == EINTR)
		;
}

int
rht_qnx_wait_path(const char *path, uint32_t timeout_ms)
{
	uint64_t deadline;

	deadline = rht_qnx_clock_ns() + (uint64_t)timeout_ms * NS_PER_MS;
	for (;;) {
		if (access(path, F_OK) == 0)
			return (0);
		if (rht_qnx_clock_ns() >= deadline)
			return (ETIMEDOUT);
		rht_qnx_sleep_us(RHT_QNX_PATH_POLL_MS * 1000u);
	}
}

int
rht_qnx_create(struct rht_qnx **qp)
{
	struct rht_qnx *q;
	int error;

	q = calloc(1, sizeof(*q));
	if (q == NULL)
		return (ENOMEM);
	q->i2c_fd = -1;

	q->chid = ChannelCreate(_NTO_CHF_PRIVATE);
	if (q->chid == -1) {
		error = errno;
		goto out_free;
	}
	q->coid = ConnectAttach(0, 0, q->chid, _NTO_SIDE_CHANNEL, 0);
	if (q->coid == -1) {
		error = errno;
		goto out_channel;
	}
	*qp = q;
	return (0);

out_channel:
	ChannelDestroy(q->chid);
out_free:
	free(q);
	return (error);
}

static void
rht_qnx_timer_delete(struct rht_qnx_timer *t)
{
	if (t->created)
		timer_delete(t->id);
	t->created = false;
}

void
rht_qnx_destroy(struct rht_qnx *q)
{
	if (q == NULL)
		return;
	rht_qnx_timer_delete(&q->period);
	rht_qnx_timer_delete(&q->tick);
	rht_qnx_timer_delete(&q->simtick);
	if (q->i2c_fd != -1)
		close(q->i2c_fd);
	ConnectDetach(q->coid);
	ChannelDestroy(q->chid);
	free(q);
}

int
rht_qnx_i2c_open(struct rht_qnx *q, const char *path, uint8_t addr)
{
	if (q->i2c_fd != -1 || addr > RHT_QNX_ADDR_MAX)
		return (EINVAL);
	q->i2c_fd = open(path, O_RDWR);
	if (q->i2c_fd == -1)
		return (errno);
	q->i2c_addr = addr;
	q->i2c_status = 0;
	return (0);
}

int
rht_qnx_i2c_info(struct rht_qnx *q, struct rht_qnx_i2c_info *info)
{
	i2c_driver_info_t di;
	int error;

	if (q->i2c_fd == -1)
		return (ENXIO);
	memset(&di, 0, sizeof(di));
	error = devctl(q->i2c_fd, DCMD_I2C_DRIVER_INFO, &di, sizeof(di), NULL);
	if (error != EOK)
		return (error);
	info->speed_mode = di.speed_mode;
	info->addr_mode = di.addr_mode;
	info->verbosity = di.verbosity;
	info->caps = di.caps;
	return (0);
}

uint32_t
rht_qnx_i2c_status(const struct rht_qnx *q)
{
	return (q->i2c_status);
}

/*
 * Sends the devctl in q->i2c_msg, trying again while the driver answers
 * EAGAIN. On failure keeps the driver's account of it for the caller.
 */
static int
rht_qnx_i2c_devctl(struct rht_qnx *q, int cmd, size_t nbytes)
{
	i2c_status_t st;
	int error, tries;

	for (tries = 0;; tries++) {
		error = devctl(q->i2c_fd, cmd, q->i2c_msg, nbytes, NULL);
		if (error != EAGAIN || tries == RHT_QNX_EAGAIN_RETRIES)
			break;
		rht_qnx_sleep_us(RHT_QNX_EAGAIN_WAIT_US);
	}
	if (error == EOK)
		return (0);
	st = 0;
	if (devctl(q->i2c_fd, DCMD_I2C_STATUS, &st, sizeof(st), NULL) != EOK)
		st = 0;
	q->i2c_status = (uint32_t)st;
	return (error);
}

/* The checks every transfer passes before the bus. */
static int
rht_qnx_xfer_check(const struct rht_qnx *q, uint8_t addr, size_t len)
{
	if (q->i2c_fd == -1)
		return (ENXIO);
	/* The bus is shared: only the device opened is talked to. */
	if (addr != q->i2c_addr || len == 0)
		return (EINVAL);
	if (len > RHT_QNX_XFER_MAX)
		return (EMSGSIZE);
	return (0);
}

/*
 * One DCMD_I2C_SEND: the address, the bytes and a stop. For the SHT4x a
 * command (SHT4x datasheet, section 4.1, Table 8).
 */
static int
rht_qnx_write(void *arg, uint8_t addr, const uint8_t *buf, size_t len)
{
	struct rht_qnx *q = arg;
	i2c_send_t *s;
	int error;

	/* A refusal before the bus leaves no bus status behind. */
	q->i2c_status = 0;
	error = rht_qnx_xfer_check(q, addr, len);
	if (error != 0)
		return (error);
	s = (i2c_send_t *)q->i2c_msg;
	s->slave.addr = addr;
	s->slave.fmt = I2C_ADDRFMT_7BIT;
	s->len = (uint32_t)len;
	s->stop = 1;
	memcpy(s + 1, buf, len);
	return (rht_qnx_i2c_devctl(q, DCMD_I2C_SEND, sizeof(*s) + len));
}

/*
 * One DCMD_I2C_RECV: the address, the bytes and a stop. For the SHT4x
 * the answer to the command before, which it acknowledges only once it
 * is done (SHT4x datasheet, section 4.1). The driver puts what it
 * received after the header.
 */
static int
rht_qnx_read(void *arg, uint8_t addr, uint8_t *buf, size_t len)
{
	struct rht_qnx *q = arg;
	i2c_recv_t *r;
	int error;

	/* A refusal before the bus leaves no bus status behind. */
	q->i2c_status = 0;
	error = rht_qnx_xfer_check(q, addr, len);
	if (error != 0)
		return (error);
	r = (i2c_recv_t *)q->i2c_msg;
	r->slave.addr = addr;
	r->slave.fmt = I2C_ADDRFMT_7BIT;
	r->len = (uint32_t)len;
	r->stop = 1;
	error = rht_qnx_i2c_devctl(q, DCMD_I2C_RECV, sizeof(*r) + len);
	if (error != 0)
		return (error);
	memcpy(buf, r + 1, len);
	return (0);
}

static void
rht_qnx_delay_us(void *arg, uint32_t us)
{
	(void)arg;
	if (us < RHT_QNX_SPIN_MAX_US)
		(void)nanospin_ns(us * NS_PER_US);
	else
		rht_qnx_sleep_us(us);
}

static uint64_t
rht_qnx_now_ns(void *arg)
{
	(void)arg;
	return (rht_qnx_clock_ns());
}

static void
rht_qnx_ns_to_ts(uint64_t ns, struct timespec *ts)
{
	ts->tv_sec = (time_t)(ns / NS_PER_S);
	ts->tv_nsec = (long)(ns % NS_PER_S);
}

/*
 * Creates t on CLOCK_MONOTONIC to send ev with value, and starts it:
 * the first event at first_ns on that clock, then one every period_ns.
 */
static int
rht_qnx_timer_start(struct rht_qnx *q, struct rht_qnx_timer *t,
    enum rht_qnx_event ev, int value, uint64_t first_ns, uint64_t period_ns)
{
	struct itimerspec its;
	struct sigevent sev;
	int error;

	SIGEV_PULSE_INT_INIT(&sev, q->coid, SIGEV_PULSE_PRIO_INHERIT,
	    RHT_QNX_PULSE_CODE(ev), value);
	if (timer_create(CLOCK_MONOTONIC, &sev, &t->id) == -1)
		return (errno);
	t->created = true;
	rht_qnx_ns_to_ts(first_ns, &its.it_value);
	rht_qnx_ns_to_ts(period_ns, &its.it_interval);
	if (timer_settime(t->id, TIMER_ABSTIME, &its, NULL) == -1) {
		error = errno;
		rht_qnx_timer_delete(t);
		return (error);
	}
	return (0);
}

/* Starts t once, for a timer that runs until rht_qnx_destroy(). */
static int
rht_qnx_timer_once(struct rht_qnx *q, struct rht_qnx_timer *t,
    enum rht_qnx_event ev, uint32_t period_ms)
{
	uint64_t period;

	if (t->created || period_ms == 0)
		return (EINVAL);
	period = (uint64_t)period_ms * NS_PER_MS;
	return (rht_qnx_timer_start(q, t, ev, 0, rht_qnx_clock_ns() + period,
	    period));
}

int
rht_qnx_period_start(struct rht_qnx *q, uint32_t period_ms)
{
	struct rht_qnx_timer t = { .created = false };
	uint64_t period, t0;
	unsigned int gen;
	int error;

	if (period_ms == 0)
		return (EINVAL);
	/*
	 * A new timer with a new generation: deleting the old one does not
	 * take back a pulse of it that is already queued. The old timer
	 * goes only once the new one runs, so a failure leaves the period
	 * as it was. Its events cannot be taken in before the generation
	 * below is set: this thread is the one that takes them in.
	 */
	gen = q->period_gen + 1;
	period = (uint64_t)period_ms * NS_PER_MS;
	t0 = rht_qnx_clock_ns();
	error = rht_qnx_timer_start(q, &t, RHT_QNX_EV_PERIOD, (int)gen,
	    t0 + period, period);
	if (error != 0)
		return (error);
	rht_qnx_timer_delete(&q->period);
	q->period = t;
	q->period_gen = gen;
	q->period_t0_ns = t0;
	q->period_ns = period;
	q->period_count = 0;
	q->period_due_ns = 0;
	q->period_n = 0;
	return (0);
}

uint64_t
rht_qnx_period_due(const struct rht_qnx *q)
{
	return (q->period_due_ns);
}

uint64_t
rht_qnx_period_n(const struct rht_qnx *q)
{
	return (q->period_n);
}

int
rht_qnx_tick_start(struct rht_qnx *q, uint32_t period_ms)
{
	return (rht_qnx_timer_once(q, &q->tick, RHT_QNX_EV_TICK, period_ms));
}

int
rht_qnx_simtick_start(struct rht_qnx *q, uint32_t period_ms)
{
	struct rht_qnx_timer *t = &q->simtick;

	return (rht_qnx_timer_once(q, t, RHT_QNX_EV_SIMTICK, period_ms));
}

/*
 * Takes in a period pulse. Returns false for a pulse of a timer that
 * was replaced. The count adds one per pulse plus the timer's overrun
 * count, so it holds whether the expiries arrive as separate pulses
 * or as overruns.
 */
static bool
rht_qnx_period_pulse(struct rht_qnx *q, int gen)
{
	int over;

	if (!q->period.created || (unsigned int)gen != q->period_gen)
		return (false);
	over = timer_getoverrun(q->period.id);
	if (over < 0)
		over = 0;
	q->period_n = 1 + (uint64_t)over;
	q->period_count += q->period_n;
	q->period_due_ns = q->period_t0_ns + q->period_count * q->period_ns;
	return (true);
}

int
rht_qnx_wait(struct rht_qnx *q, uint32_t timeout_ms, enum rht_qnx_event *ev)
{
	struct _pulse p;
	uint64_t deadline, left, now;
	enum rht_qnx_event e;

	deadline = rht_qnx_clock_ns() + (uint64_t)timeout_ms * NS_PER_MS;
	for (;;) {
		if (timeout_ms != 0) {
			now = rht_qnx_clock_ns();
			if (now >= deadline)
				return (ETIMEDOUT);
			left = deadline - now;
			if (TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE,
				NULL, &left, NULL) == -1)
				return (errno);
		}
		if (MsgReceivePulse(q->chid, &p, sizeof(p), NULL) == -1) {
			if (errno == EINTR)
				continue;
			return (errno);
		}
		/* The kernel's own pulses have codes below ours. */
		if (p.code < RHT_QNX_PULSE_CODE(0) ||
		    p.code > RHT_QNX_PULSE_CODE(RHT_QNX_EV_LAST))
			continue;
		e = (enum rht_qnx_event)(p.code - RHT_QNX_PULSE_CODE(0));
		if (e == RHT_QNX_EV_PERIOD &&
		    !rht_qnx_period_pulse(q, p.value.sival_int))
			continue;
		*ev = e;
		return (0);
	}
}

int
rht_qnx_send(struct rht_qnx *q, enum rht_qnx_event ev)
{
	/*
	 * The period event carries its timer's generation; one sent here
	 * would not, so only the events other threads send are taken.
	 */
	if (ev != RHT_QNX_EV_CMD && ev != RHT_QNX_EV_STOP)
		return (EINVAL);
	if (MsgSendPulse(q->coid, -1, RHT_QNX_PULSE_CODE(ev), 0) == -1)
		return (errno);
	return (0);
}
