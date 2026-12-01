/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/* Simulated SHT4x; what it does and why is in the header. */

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "sht4x_sim.h"

#define NS_PER_US 1000ULL
#define NS_PER_MS 1000000ULL

/*
 * Command times in us, typical and maximum (SHT4x datasheet, Table 5,
 * Table 8 and Table 9).
 */
#define T_HIGH_TYP_US	    6900
#define T_HIGH_MAX_US	    8300
#define T_MEDIUM_TYP_US	    3700
#define T_MEDIUM_MAX_US	    4500
#define T_LOW_TYP_US	    1300
#define T_LOW_MAX_US	    1600
#define T_HEAT_1S_TYP_US    1000000
#define T_HEAT_1S_MAX_US    1100000
#define T_HEAT_100MS_TYP_US 100000
#define T_HEAT_100MS_MAX_US 110000
/*
 * The datasheet gives no time for the serial number. Our choice,
 * unverified: 1 ms typical and 2 ms at most, since a read 2 ms after the
 * command has been seen to get the answer.
 */
#define T_SERIAL_TYP_US 1000
#define T_SERIAL_MAX_US 2000
/*
 * Soft reset: 1 ms at most (Table 5). No typical time is given; using
 * 1 ms for typical timing too is our choice, unverified.
 */
#define T_SOFT_RESET_US 1000
/*
 * Power-up time, maximum (Table 5). Using it for typical timing too is
 * our choice, unverified.
 */
#define T_POWER_UP_US 1000

/*
 * Heater on at most 10 % of the time (4.9). It is checked over a window
 * 10 times the longest pulse in it (our choice).
 */
#define HEAT_DUTY_DIV 10
/* No heater above 65 degC (4.9). */
#define HEAT_MAX_MC 65000

/*
 * Heater model (our choice, fitted to heater pulses on one SHT40 in air
 * at about 28 degC and 75 %RH). The warming is the sum of four parts.
 * While the heater is on, each part moves towards the heater's power
 * along an exponential with the part's time constant; afterwards it
 * decays to zero along the same exponential. The temperature reading
 * rises by each part's gain times the part. The humidity reading
 * changes by each part's factor times the part, relative to the air's
 * humidity: up while the heater is on, then below the air's for
 * seconds, then back. The power each command heats with in the model is
 * fitted too, since the readings rose less than in proportion to the
 * datasheet's powers. The slowest time constant was chosen so that the
 * humidity reading 10 s after a 200 mW pulse of 0.1 s matches the
 * sensor's.
 *
 * Each part's exponential is kept as what is left of it after
 * HEAT_STEP_NS, in units of 2^-30.
 */
#define HEAT_STEP_NS 100000
#define Q30	     (1LL << 30)
#define UW_PER_MW    1000
#define PPM	     1000000

static const struct heat_part {
	int64_t keep_q30;   /* exp(-HEAT_STEP_NS / time constant) */
	int32_t uc_per_mw;  /* temperature, u-degC per mW */
	int32_t ppm_per_mw; /* humidity, ppm of the air's per mW */
} heat_parts[SIM_HEAT_PARTS] = {
	{ 1070168643, 78035, 47 },	/* 30 ms */
	{ 1073312413, 143445, 450 },	/* 250 ms */
	{ 1073562882, 86148, 3807 },	/* 600 ms */
	{ 1073721940, 132176, -27705 }, /* 5.4 s */
};

/* Conversion (4.6): T = -45 + 175 S / 65535, RH = -6 + 125 S / 65535. */
#define TICKS_MAX      65535
#define T_OFFSET_UC    45000000LL
#define T_SPAN_UC      175000000LL
#define RH_OFFSET_UPCT 6000000LL
#define RH_SPAN_UPCT   125000000LL

/* Noise in ticks for medium and low precision (our choice). */
#define NOISE_MEDIUM 1
#define NOISE_LOW    2
#define NOISE_SEED   0x2545f491U

/* CRC-8 of each data word (4.4, Table 7). */
#define CRC_POLY 0x31
#define CRC_INIT 0xff
#define CRC_BAD	 0xff /* XORed into a CRC byte to spoil it */

/* Heater commands, with the power the model heats with for each. */
static const struct heat_cmd {
	uint8_t cmd;
	uint32_t model_mw;
	bool long_pulse; /* 1 s, else 0.1 s */
} heat_cmds[] = {
	{ SIM_CMD_HEAT_200MW_1S, 180, true },
	{ SIM_CMD_HEAT_200MW_100MS, 180, false },
	{ SIM_CMD_HEAT_110MW_1S, 105, true },
	{ SIM_CMD_HEAT_110MW_100MS, 105, false },
	{ SIM_CMD_HEAT_20MW_1S, 20, true },
	{ SIM_CMD_HEAT_20MW_100MS, 20, false },
};

#define NHEAT_CMDS (sizeof(heat_cmds) / sizeof(heat_cmds[0]))

static uint64_t
pick_ns(const struct sht4x_sim *s, uint32_t typ_us, uint32_t max_us)
{
	return ((s->timing == SIM_TIMING_MAX ? max_us : typ_us) * NS_PER_US);
}

static uint64_t
measure_ns(const struct sht4x_sim *s, uint8_t cmd)
{
	switch (cmd) {
	case SIM_CMD_MEASURE_MEDIUM:
		return (pick_ns(s, T_MEDIUM_TYP_US, T_MEDIUM_MAX_US));
	case SIM_CMD_MEASURE_LOW:
		return (pick_ns(s, T_LOW_TYP_US, T_LOW_MAX_US));
	default:
		return (pick_ns(s, T_HIGH_TYP_US, T_HIGH_MAX_US));
	}
}

static const struct heat_cmd *
find_heat_cmd(uint8_t cmd)
{
	size_t i;

	for (i = 0; i < NHEAT_CMDS; i++)
		if (heat_cmds[i].cmd == cmd)
			return (&heat_cmds[i]);
	return (NULL);
}

static bool
busy(const struct sht4x_sim *s)
{
	return (s->now_ns < s->busy_until_ns);
}

static bool
booting(const struct sht4x_sim *s)
{
	return (s->now_ns < s->boot_until_ns);
}

/* What is left of a heater part's exponential after dt_ns, times 2^30. */
static int64_t
keep(const struct heat_part *hp, uint64_t dt_ns)
{
	uint64_t n;
	int64_t f, r;

	r = Q30;
	f = hp->keep_q30;
	for (n = dt_ns / HEAT_STEP_NS; n != 0; n >>= 1) {
		if ((n & 1) != 0)
			r = r * f / Q30;
		f = f * f / Q30;
	}
	/* Within the last step the exponential is close to a line. */
	return (r *
	    (Q30 -
		(Q30 - hp->keep_q30) * (int64_t)(dt_ns % HEAT_STEP_NS) /
		    HEAT_STEP_NS) /
	    Q30);
}

/* Heater part i at time t (t >= heat_start_ns), in uW. */
static int64_t
part_at(const struct sht4x_sim *s, int i, uint64_t t)
{
	const struct heat_part *hp = &heat_parts[i];
	uint64_t on_end;
	int64_t target, x;

	on_end = t < s->heat_end_ns ? t : s->heat_end_ns;
	target = (int64_t)s->heat_mw * UW_PER_MW;
	x = target +
	    (s->heat_part0_uw[i] - target) *
		keep(hp, on_end - s->heat_start_ns) / Q30;
	if (t > s->heat_end_ns)
		x = x * keep(hp, t - s->heat_end_ns) / Q30;
	return (x);
}

/* Warming of the sensor above the air at time t, in u-degC. */
static int64_t
rise_at(const struct sht4x_sim *s, uint64_t t)
{
	int64_t r;
	int i;

	r = 0;
	for (i = 0; i < SIM_HEAT_PARTS; i++)
		r += heat_parts[i].uc_per_mw * part_at(s, i, t) / UW_PER_MW;
	return (r);
}

/* Change of the humidity reading at time t, in ppm of the air's. */
static int64_t
rh_ppm_at(const struct sht4x_sim *s, uint64_t t)
{
	int64_t r;
	int i;

	r = 0;
	for (i = 0; i < SIM_HEAT_PARTS; i++)
		r += heat_parts[i].ppm_per_mw * part_at(s, i, t) / UW_PER_MW;
	return (r);
}

/* Inverse of the conversion formulas (4.6), to the nearest tick. */
static int32_t
to_ticks(int64_t above_min, int64_t span)
{
	int64_t q;

	if (above_min <= 0)
		return (0);
	q = (above_min * TICKS_MAX + span / 2) / span;
	return (q > TICKS_MAX ? TICKS_MAX : (int32_t)q);
}

/* Repeatable noise in [-amp, amp] (xorshift32). */
static int32_t
noise(struct sht4x_sim *s, int32_t amp)
{
	uint32_t x;

	if (amp == 0)
		return (0);
	x = s->noise;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	s->noise = x;
	return ((int32_t)(x % (uint32_t)(2 * amp + 1)) - amp);
}

static uint16_t
clamp_ticks(int32_t t)
{
	if (t < 0)
		return (0);
	if (t > TICKS_MAX)
		return (TICKS_MAX);
	return ((uint16_t)t);
}

static void
put_word(uint8_t *p, uint16_t w)
{
	p[0] = (uint8_t)(w >> 8);
	p[1] = (uint8_t)(w & 0xff);
	p[2] = sim_crc8(p, 2);
}

/* The 6 bytes of a finished measurement. */
static void
answer_measure(struct sht4x_sim *s)
{
	int64_t rh_upct, t_uc;
	int32_t amp, t, rh;

	switch (s->job_cmd) {
	case SIM_CMD_MEASURE_MEDIUM:
		amp = NOISE_MEDIUM;
		break;
	case SIM_CMD_MEASURE_LOW:
		amp = NOISE_LOW;
		break;
	default:
		amp = 0;
		break;
	}
	t_uc = (int64_t)s->env_mc * 1000 + rise_at(s, s->meas_at_ns);
	rh_upct = (int64_t)s->env_mpct * 1000 +
	    (int64_t)s->env_mpct * rh_ppm_at(s, s->meas_at_ns) / (PPM / 1000);
	t = to_ticks(t_uc + T_OFFSET_UC, T_SPAN_UC) + noise(s, amp);
	rh = to_ticks(rh_upct + RH_OFFSET_UPCT, RH_SPAN_UPCT) + noise(s, amp);
	put_word(&s->answer[0], clamp_ticks(t));
	put_word(&s->answer[3], clamp_ticks(rh));
}

/* Makes the result of a command that has finished readable. */
static void
settle(struct sht4x_sim *s)
{
	if (s->job == SIM_JOB_NONE || busy(s))
		return;
	if (s->job == SIM_JOB_MEASURE)
		answer_measure(s);
	else {
		put_word(&s->answer[0], (uint16_t)(s->serial >> 16));
		put_word(&s->answer[3], (uint16_t)(s->serial & 0xffff));
	}
	s->job = SIM_JOB_NONE;
	s->ready = true;
}

static int
refuse(struct sht4x_sim *s)
{
	s->nacks++;
	return (EIO);
}

static void
rule(struct sht4x_sim *s, const char *fmt, ...)
{
	va_list ap;

	s->rule_violations++;
	va_start(ap, fmt);
	vsnprintf(s->last_rule, sizeof(s->last_rule), fmt, ap);
	va_end(ap);
}

/*
 * Stops what the sensor was doing and drops its result. A heater pulse
 * ends now, in the duty history too.
 */
static void
stop_job(struct sht4x_sim *s)
{
	struct sim_pulse *p;

	if (s->now_ns < s->heat_end_ns) {
		s->heat_end_ns = s->now_ns;
		p = &s->pulse[(s->pulse_next + SIM_HEAT_HISTORY - 1) %
		    SIM_HEAT_HISTORY];
		if (p->end_ns > s->now_ns)
			p->end_ns = s->now_ns;
	}
	s->job = SIM_JOB_NONE;
	s->ready = false;
	s->busy_until_ns = s->now_ns;
}

/* Soft reset or general call reset: busy for 1 ms (4.8, Table 5). */
static void
reset(struct sht4x_sim *s)
{
	stop_job(s);
	s->busy_until_ns = s->now_ns + T_SOFT_RESET_US * NS_PER_US;
}

static void
boot(struct sht4x_sim *s)
{
	s->boot_until_ns = s->now_ns + T_POWER_UP_US * NS_PER_US;
}

/*
 * Heater on time in a window ending at end, counting a new pulse
 * [start, end). The window is HEAT_DUTY_DIV times the longest pulse that
 * matters: the new one, any earlier one whose own window of
 * HEAT_DUTY_DIV times its length reaches end, and any one in the window.
 * Its length goes to *window_ns.
 */
static uint64_t
heat_on_ns(const struct sht4x_sim *s, uint64_t start, uint64_t end,
    uint64_t *window_ns)
{
	uint64_t a, b, from, len, longest, sum, w;
	size_t i;

	/*
	 * A long pulse needs a long rest: start from the longest pulse whose
	 * own window still reaches end, so short pulses after a long one are
	 * checked over the long one's window.
	 */
	longest = end - start;
	for (i = 0; i < SIM_HEAT_HISTORY; i++) {
		len = s->pulse[i].end_ns - s->pulse[i].start_ns;
		if (len > longest &&
		    s->pulse[i].end_ns + len * HEAT_DUTY_DIV > end)
			longest = len;
	}
	/* Widen the window until the longest pulse in it sets its length. */
	do {
		w = longest * HEAT_DUTY_DIV;
		from = end > w ? end - w : 0;
		for (i = 0; i < SIM_HEAT_HISTORY; i++) {
			len = s->pulse[i].end_ns - s->pulse[i].start_ns;
			if (s->pulse[i].end_ns > from && len > longest)
				longest = len;
		}
	} while (longest * HEAT_DUTY_DIV != w);

	sum = end - start;
	for (i = 0; i < SIM_HEAT_HISTORY; i++) {
		a = s->pulse[i].start_ns > from ? s->pulse[i].start_ns : from;
		b = s->pulse[i].end_ns;
		if (b > a)
			sum += b - a;
	}
	*window_ns = w;
	return (sum);
}

static void
start_heater(struct sht4x_sim *s, const struct heat_cmd *h)
{
	struct sim_pulse *p;
	uint64_t len, on_ns, window_ns;
	int32_t mc;
	int i;

	mc = sim_sensor_mc(s);
	if (mc > HEAT_MAX_MC)
		rule(s, "heater 0x%02x with the sensor at %ld m-degC", h->cmd,
		    (long)mc);
	len = h->long_pulse ?
	    pick_ns(s, T_HEAT_1S_TYP_US, T_HEAT_1S_MAX_US) :
	    pick_ns(s, T_HEAT_100MS_TYP_US, T_HEAT_100MS_MAX_US);
	on_ns = heat_on_ns(s, s->now_ns, s->now_ns + len, &window_ns);
	if (on_ns * HEAT_DUTY_DIV > window_ns)
		rule(s, "heater on %lu ms in the last %lu ms",
		    (unsigned long)(on_ns / NS_PER_MS),
		    (unsigned long)(window_ns / NS_PER_MS));
	p = &s->pulse[s->pulse_next];
	p->start_ns = s->now_ns;
	p->end_ns = s->now_ns + len;
	s->pulse_next = (s->pulse_next + 1) % SIM_HEAT_HISTORY;

	for (i = 0; i < SIM_HEAT_PARTS; i++)
		s->heat_part0_uw[i] = part_at(s, i, s->now_ns);
	s->heat_start_ns = s->now_ns;
	s->heat_mw = h->model_mw;
	s->heat_end_ns = s->now_ns + len;
	/* At the end of the pulse it measures, still warm (4.9). */
	s->meas_at_ns = s->heat_end_ns;
	s->busy_until_ns = s->heat_end_ns + measure_ns(s, SIM_CMD_MEASURE_HIGH);
	s->heater_pulses++;
}

/*
 * Starts command cmd on an idle sensor. Returns false for an unknown
 * command.
 */
static bool
start(struct sht4x_sim *s, uint8_t cmd)
{
	const struct heat_cmd *h;

	h = find_heat_cmd(cmd);
	switch (cmd) {
	case SIM_CMD_MEASURE_HIGH:
	case SIM_CMD_MEASURE_MEDIUM:
	case SIM_CMD_MEASURE_LOW:
		s->meas_at_ns = s->now_ns;
		s->busy_until_ns = s->now_ns + measure_ns(s, cmd);
		s->job = SIM_JOB_MEASURE;
		break;
	case SIM_CMD_SERIAL:
		s->busy_until_ns = s->now_ns +
		    pick_ns(s, T_SERIAL_TYP_US, T_SERIAL_MAX_US);
		s->job = SIM_JOB_SERIAL;
		break;
	default:
		if (h == NULL)
			return (false);
		start_heater(s, h);
		s->job = SIM_JOB_MEASURE;
		break;
	}
	s->job_cmd = cmd;
	/* A new command drops a result not read (our choice, unverified). */
	s->ready = false;
	return (true);
}

/*
 * Sets up a powered, idle sensor at SIM_ADDR with the default serial
 * number, air and typical timing, at time 0. Called once before use.
 */
void
sim_init(struct sht4x_sim *s)
{
	memset(s, 0, sizeof(*s));
	s->addr = SIM_ADDR;
	s->serial = SIM_SERIAL_DEFAULT;
	s->timing = SIM_TIMING_TYP;
	s->env_mc = SIM_ENV_MC_DEFAULT;
	s->env_mpct = SIM_ENV_MPCT_DEFAULT;
	s->noise = NOISE_SEED;
}

/*
 * One write transfer of len bytes to addr: START, address, data, STOP.
 * Returns 0 if the sensor acknowledged, or EIO.
 */
int
sim_write(struct sht4x_sim *s, uint8_t addr, const uint8_t *buf, size_t len)
{
	uint8_t cmd;

	settle(s);
	if (addr == SIM_GENERAL_CALL) {
		rule(s, "general call");
		/*
		 * The reset resets us (4.8); the ACK is our choice,
		 * unverified.
		 */
		if (len == 1 && buf[0] == SIM_GENERAL_CALL_RESET && !s->muted &&
		    !booting(s)) {
			reset(s);
			return (0);
		}
		return (refuse(s));
	}
	if (addr != s->addr || s->muted || booting(s))
		return (refuse(s));
	if (s->nack_left > 0) {
		s->nack_left--;
		return (refuse(s));
	}
	/* NACKing the whole write is our choice, unverified. */
	if (len != 1) {
		rule(s, "write of %lu bytes", (unsigned long)len);
		return (refuse(s));
	}
	cmd = buf[0];
	/*
	 * A soft reset stops a running command (4.8), so it is taken while
	 * busy; that the sensor ACKs it then is our choice, unverified.
	 */
	if (cmd == SIM_CMD_SOFT_RESET) {
		reset(s);
		s->commands++;
		return (0);
	}
	/* NACKing a command while busy is our choice, unverified. */
	if (busy(s)) {
		rule(s, "command 0x%02x while busy", cmd);
		return (refuse(s));
	}
	if (!start(s, cmd)) {
		rule(s, "unknown command 0x%02x", cmd);
		return (refuse(s));
	}
	s->commands++;
	return (0);
}

/*
 * One read transfer of len bytes from addr: START, address, data, NACK,
 * STOP. Returns 0 with the result in buf, EIO if the sensor did not
 * acknowledge, or EINVAL for len 0.
 */
int
sim_read(struct sht4x_sim *s, uint8_t addr, uint8_t *buf, size_t len)
{
	size_t i;

	settle(s);
	if (len == 0)
		return (EINVAL);
	if (addr == SIM_GENERAL_CALL) {
		rule(s, "read at the general call address");
		return (refuse(s));
	}
	if (addr != s->addr || s->muted || booting(s))
		return (refuse(s));
	if (s->nack_left > 0) {
		s->nack_left--;
		return (refuse(s));
	}
	if (busy(s) || !s->ready)
		return (refuse(s));
	if (s->crc_left > 0) {
		s->crc_left--;
		s->answer[2] ^= CRC_BAD;
		s->answer[5] ^= CRC_BAD;
	}
	for (i = 0; i < len; i++)
		buf[i] = i < SIM_ANSWER_LEN ? s->answer[i] : 0xff;
	s->ready = false;
	s->reads++;
	return (0);
}

/* The driver waits us: the delay hook of the bus operations. */
void
sim_delay_us(struct sht4x_sim *s, uint32_t us)
{
	sim_advance_us(s, us);
}

/* Time passes outside the driver: tests and the simulated backend. */
void
sim_advance_us(struct sht4x_sim *s, uint64_t us)
{
	s->now_ns += us * NS_PER_US;
	settle(s);
}

/* The sim's clock: ns since sim_init(). */
uint64_t
sim_now_ns(const struct sht4x_sim *s)
{
	return (s->now_ns);
}

/*
 * Sets the air around the sensor. A measurement that has already
 * finished keeps the air it measured.
 */
void
sim_set_env(struct sht4x_sim *s, int32_t mc, int32_t mpct)
{
	settle(s);
	s->env_mc = mc;
	s->env_mpct = mpct;
}

/*
 * Sets the serial number the sensor reports, without plugging in another
 * sensor (that is sim_fault_swap()).
 */
void
sim_set_serial(struct sht4x_sim *s, uint32_t serial)
{
	s->serial = serial;
}

/* Typical or maximum command times, for commands sent from now on. */
void
sim_set_timing(struct sht4x_sim *s, enum sim_timing timing)
{
	s->timing = timing;
}

/* Temperature of the sensor now, air plus heater warming, in m-degC. */
int32_t
sim_sensor_mc(const struct sht4x_sim *s)
{
	return ((int32_t)(s->env_mc + rise_at(s, s->now_ns) / 1000));
}

/* CRC-8 over len bytes: polynomial 0x31, initial 0xff (4.4, Table 7). */
uint8_t
sim_crc8(const uint8_t *p, size_t len)
{
	uint8_t crc;
	size_t i;
	int bit;

	crc = CRC_INIT;
	for (i = 0; i < len; i++) {
		crc ^= p[i];
		for (bit = 0; bit < 8; bit++)
			crc = (uint8_t)(crc & 0x80 ? (crc << 1) ^ CRC_POLY :
						     crc << 1);
	}
	return (crc);
}

/* The next n transfers to the sensor are not acknowledged. */
void
sim_fault_nack(struct sht4x_sim *s, uint32_t n)
{
	s->nack_left = n;
}

/*
 * The sensor is unplugged (on) or plugged in again (off). Unplugged, it
 * loses power, so what it was doing is lost; plugged in, it powers up.
 */
void
sim_fault_mute(struct sht4x_sim *s, bool on)
{
	settle(s);
	if (on && !s->muted) {
		stop_job(s);
		s->muted = true;
	} else if (!on && s->muted) {
		s->muted = false;
		boot(s);
	}
}

/* The next n results are read with both CRC bytes wrong. */
void
sim_fault_crc(struct sht4x_sim *s, uint32_t n)
{
	s->crc_left = n;
}

/* Power off and on: the result is lost, then the sensor powers up. */
void
sim_fault_power_cycle(struct sht4x_sim *s)
{
	settle(s);
	stop_job(s);
	if (!s->muted)
		boot(s);
}

/*
 * The sensor stays busy for ms from now, as if its command hung. A
 * result due in that time comes at the end. A soft reset ends it.
 */
void
sim_fault_stuck_busy(struct sht4x_sim *s, uint32_t ms)
{
	uint64_t until;

	settle(s);
	until = s->now_ns + (uint64_t)ms * NS_PER_MS;
	if (until > s->busy_until_ns)
		s->busy_until_ns = until;
}

/*
 * Another sensor is plugged in in its place: a new serial number, no
 * heater history, and it powers up.
 */
void
sim_fault_swap(struct sht4x_sim *s, uint32_t serial)
{
	settle(s);
	stop_job(s);
	s->serial = serial;
	s->heat_mw = 0;
	memset(s->heat_part0_uw, 0, sizeof(s->heat_part0_uw));
	s->heat_start_ns = s->now_ns;
	s->heat_end_ns = s->now_ns;
	memset(s->pulse, 0, sizeof(s->pulse));
	s->pulse_next = 0;
	if (!s->muted)
		boot(s);
}
