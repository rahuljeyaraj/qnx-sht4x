/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/* Tests of the script and control-line player for the simulated SHT4x. */

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "sht4x_script.h"
#include "sht4x_sim.h"
#include "t.h"

#define MS_US 1000ULL

static int
parse(struct sim_script *sc, const char *text, size_t *bad)
{
	return (sim_script_parse(sc, text, strlen(text), bad));
}

static int
control(struct sim_script *sc, const struct sht4x_sim *s, const char *text)
{
	return (sim_script_control(sc, s, text, strlen(text)));
}

/* Moves the sim's clock to ms after its start and plays the script. */
static size_t
run_at(struct sim_script *sc, struct sht4x_sim *s, uint64_t ms)
{
	sim_advance_us(s, ms * MS_US - sim_now_ns(s) / 1000);
	return (sim_script_run(sc, s));
}

static void
test_parse(void)
{
	static const char text[] = "# warm and humid, then faults\n"
				   "\n"
				   "0 env -5000 30000\n"
				   "  100\tmute 50   # unplugged\n"
				   "10 nack 3\r\n"
				   "10 crc 2\n"
				   "10 power\n"
				   "10 busy 20\n"
				   "10 swap 0x0A06087a\n"
				   "10 swap 4294967295\n"
				   "10 loop";
	struct sim_script sc;
	size_t bad;

	T_EQ_U32(parse(&sc, text, &bad), 0);
	T_EQ_U32(bad, 0);
	if (!T_EQ_U32(sc.n, 9))
		return;
	T_EQ_U32(sc.line[0].cmd, SIM_SCRIPT_ENV);
	T_EQ_I64(sc.line[0].arg[0], -5000);
	T_EQ_I64(sc.line[0].arg[1], 30000);
	T_EQ_U32(sc.line[1].delay_ms, 100);
	T_EQ_U32(sc.line[1].cmd, SIM_SCRIPT_MUTE);
	T_EQ_I64(sc.line[1].arg[0], 50);
	T_EQ_U32(sc.line[2].cmd, SIM_SCRIPT_NACK);
	T_EQ_I64(sc.line[2].arg[0], 3);
	T_EQ_U32(sc.line[3].cmd, SIM_SCRIPT_CRC);
	T_EQ_U32(sc.line[4].cmd, SIM_SCRIPT_POWER);
	T_EQ_U32(sc.line[5].cmd, SIM_SCRIPT_BUSY);
	T_EQ_I64(sc.line[5].arg[0], 20);
	T_EQ_U32(sc.line[6].cmd, SIM_SCRIPT_SWAP);
	T_EQ_I64(sc.line[6].arg[0], 0x0a06087a);
	T_EQ_I64(sc.line[7].arg[0], 0xffffffff);
	T_EQ_U32(sc.line[8].cmd, SIM_SCRIPT_LOOP);
}

static void
test_parse_errors(void)
{
	static const struct {
		const char *text;
		int err;
		size_t line;
	} v[] = {
		{ "0 env 1 2\n0 heat 20\n", EINVAL, 2 },
		{ "0 env 1\n", EINVAL, 1 },
		{ "0 env 1 2 3\n", EINVAL, 1 },
		{ "0 power 1\n", EINVAL, 1 },
		{ "-1 power\n", EINVAL, 1 },
		{ "0 mute -1\n", EINVAL, 1 },
		{ "3600001 power\n", EINVAL, 1 },
		{ "0 nack 1001\n", EINVAL, 1 },
		{ "0 env 200001 0\n", EINVAL, 1 },
		{ "0 env 0 -200001\n", EINVAL, 1 },
		{ "0 swap 0x\n", EINVAL, 1 },
		{ "0 swap 0xzz\n", EINVAL, 1 },
		{ "0 swap 0x100000000\n", EINVAL, 1 },
		{ "0 swap 4294967296\n", EINVAL, 1 },
		{ "0 swap -1\n", EINVAL, 1 },
		{ "0 nack 0x10\n", EINVAL, 1 },
		{ "0 env 1x 2\n", EINVAL, 1 },
		{ "\n# a loop that takes no time\n0 loop\n", EINVAL, 3 },
		{ "power\n", EINVAL, 1 },
	};
	struct sim_script sc;
	char text[64 * 8 + 16];
	size_t bad, i;
	int n;

	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		bad = 0;
		if (!T_EQ_U32(parse(&sc, v[i].text, &bad), v[i].err) ||
		    !T_EQ_U32(bad, v[i].line))
			t_diag("script: %s", v[i].text);
	}

	/* One line more than a script holds. */
	n = 0;
	for (i = 0; i <= SIM_SCRIPT_LINES; i++)
		n += snprintf(text + n, sizeof(text) - (size_t)n, "1 power\n");
	T_EQ_U32(parse(&sc, text, &bad), E2BIG);
	T_EQ_U32(bad, SIM_SCRIPT_LINES + 1);
}

static void
test_play(void)
{
	static const char text[] = "100 env 30000 40000\n"
				   "50 nack 2\n"
				   "0 crc 3\n"
				   "50 busy 20\n";
	struct sht4x_sim s;
	struct sim_script sc;
	size_t bad;

	sim_init(&s);
	T_EQ_U32(parse(&sc, text, &bad), 0);
	sim_script_start(&sc, &s);
	T_EQ_U32(run_at(&sc, &s, 99), 0);
	T_EQ_I64(s.env_mc, SIM_ENV_MC_DEFAULT);
	T_EQ_U32(run_at(&sc, &s, 100), 1);
	T_EQ_I64(s.env_mc, 30000);
	T_EQ_I64(s.env_mpct, 40000);
	T_EQ_U32(run_at(&sc, &s, 150), 2);
	T_EQ_U32(s.nack_left, 2);
	T_EQ_U32(s.crc_left, 3);
	T_ASSERT(!sim_script_done(&sc));
	/* Run late, at 210 ms: the line was due at 200 ms and runs now. */
	T_EQ_U32(run_at(&sc, &s, 210), 1);
	T_EQ_U64(s.busy_until_ns, 230 * 1000000ULL);
	T_ASSERT(sim_script_done(&sc));
	T_EQ_U32(run_at(&sc, &s, 1000), 0);
}

static void
test_play_faults(void)
{
	static const char text[] = "10 mute 50\n"
				   "100 power\n"
				   "10 swap 0x11223344\n";
	struct sht4x_sim s;
	struct sim_script sc;
	uint8_t c, b[SIM_ANSWER_LEN];
	size_t bad;

	sim_init(&s);
	T_EQ_U32(parse(&sc, text, &bad), 0);
	sim_script_start(&sc, &s);
	run_at(&sc, &s, 10);
	T_ASSERT(s.muted);
	run_at(&sc, &s, 59);
	T_ASSERT(s.muted);
	T_ASSERT(!sim_script_done(&sc));
	/* Plugged in again at 60 ms: it powers up for 1 ms. */
	run_at(&sc, &s, 60);
	T_ASSERT(!s.muted);
	T_EQ_U64(s.boot_until_ns, 61 * 1000000ULL);
	run_at(&sc, &s, 110);
	T_EQ_U64(s.boot_until_ns, 111 * 1000000ULL);
	run_at(&sc, &s, 120);
	T_EQ_U32(s.serial, 0x11223344);
	T_ASSERT(sim_script_done(&sc));

	run_at(&sc, &s, 121);
	c = SIM_CMD_SERIAL;
	T_EQ_U32(sim_write(&s, SIM_ADDR, &c, 1), 0);
	sim_advance_us(&s, 1000);
	T_EQ_U32(sim_read(&s, SIM_ADDR, b, sizeof(b)), 0);
	T_EQ_U32(b[0], 0x11);
	T_EQ_U32(b[4], 0x44);
	T_EQ_U32(s.rule_violations, 0);
}

static void
test_play_mute_overlap(void)
{
	static const char text[] = "0 mute 100\n"
				   "50 mute 10\n";
	struct sht4x_sim s;
	struct sim_script sc;
	size_t bad;

	/* A shorter mute inside a longer one does not end it early. */
	sim_init(&s);
	T_EQ_U32(parse(&sc, text, &bad), 0);
	sim_script_start(&sc, &s);
	run_at(&sc, &s, 0);
	run_at(&sc, &s, 70);
	T_ASSERT(s.muted);
	run_at(&sc, &s, 100);
	T_ASSERT(!s.muted);

	/* Run late, a mute still ends ms after it was due. */
	sim_init(&s);
	T_EQ_U32(parse(&sc, "10 mute 50\n", &bad), 0);
	sim_script_start(&sc, &s);
	run_at(&sc, &s, 30);
	T_ASSERT(s.muted);
	run_at(&sc, &s, 60);
	T_ASSERT(!s.muted);
}

static void
test_loop(void)
{
	static const char text[] = "100 env 1000 1000\n"
				   "100 env 2000 2000\n"
				   "0 loop\n";
	struct sht4x_sim s;
	struct sim_script sc;
	size_t bad;

	sim_init(&s);
	T_EQ_U32(parse(&sc, text, &bad), 0);
	sim_script_start(&sc, &s);
	T_EQ_U32(run_at(&sc, &s, 100), 1);
	T_EQ_I64(s.env_mc, 1000);
	T_EQ_U32(run_at(&sc, &s, 200), 2);
	T_EQ_I64(s.env_mc, 2000);
	T_EQ_U32(run_at(&sc, &s, 300), 1);
	T_EQ_I64(s.env_mc, 1000);
	T_ASSERT(!sim_script_done(&sc));
	/* Far behind: a bounded number of lines per call. */
	T_EQ_U32(run_at(&sc, &s, 1000000), SIM_SCRIPT_LINES);
}

static void
test_empty(void)
{
	struct sht4x_sim s;
	struct sim_script sc;
	size_t bad;

	sim_init(&s);
	T_EQ_U32(sim_script_parse(&sc, "", 0, &bad), 0);
	T_EQ_U32(sc.n, 0);
	sim_script_start(&sc, &s);
	T_ASSERT(sim_script_done(&sc));
	T_EQ_U32(run_at(&sc, &s, 10), 0);
}

static void
test_control(void)
{
	struct sht4x_sim s;
	struct sim_script sc;
	size_t bad, i;

	sim_init(&s);
	T_EQ_U32(parse(&sc, "", &bad), 0);
	sim_script_start(&sc, &s);
	run_at(&sc, &s, 100);

	/* delay_ms counts from when the line is added. */
	T_EQ_U32(control(&sc, &s, "20 nack 3\n"), 0);
	T_EQ_U32(control(&sc, &s, "20 crc 4"), 0);
	T_EQ_U32(control(&sc, &s, "# nothing\n"), 0);
	T_EQ_U32(control(&sc, &s, ""), 0);
	T_EQ_U32(sc.nctl, 2);
	T_ASSERT(!sim_script_done(&sc));
	T_EQ_U32(run_at(&sc, &s, 119), 0);
	T_EQ_U32(run_at(&sc, &s, 120), 2);
	T_EQ_U32(s.nack_left, 3);
	T_EQ_U32(s.crc_left, 4);
	T_ASSERT(sim_script_done(&sc));

	/* Run in the order they were added. */
	T_EQ_U32(control(&sc, &s, "5 env 1000 1000"), 0);
	T_EQ_U32(control(&sc, &s, "0 env 2000 2000"), 0);
	T_EQ_U32(control(&sc, &s, "5 env 3000 3000"), 0);
	T_EQ_U32(run_at(&sc, &s, 120), 1);
	T_EQ_I64(s.env_mc, 2000);
	T_EQ_U32(run_at(&sc, &s, 125), 2);
	T_EQ_I64(s.env_mc, 3000);

	/* A control mute ends by itself. */
	T_EQ_U32(control(&sc, &s, "0 mute 10"), 0);
	run_at(&sc, &s, 125);
	T_ASSERT(s.muted);
	T_ASSERT(!sim_script_done(&sc));
	run_at(&sc, &s, 135);
	T_ASSERT(!s.muted);

	T_EQ_U32(control(&sc, &s, "10 loop"), EINVAL);
	T_EQ_U32(control(&sc, &s, "10 power\n10 power\n"), EINVAL);
	T_EQ_U32(control(&sc, &s, "10 heat"), EINVAL);
	T_EQ_U32(sc.nctl, 0);
	for (i = 0; i < SIM_SCRIPT_CONTROLS; i++)
		T_EQ_U32(control(&sc, &s, "10 power"), 0);
	T_EQ_U32(control(&sc, &s, "10 power"), EAGAIN);
	T_EQ_U32(run_at(&sc, &s, 145), SIM_SCRIPT_CONTROLS);
	T_ASSERT(sim_script_done(&sc));
}

/* Script and control lines together, as the simulated backend runs them. */
static void
test_control_with_script(void)
{
	struct sht4x_sim s;
	struct sim_script sc;
	size_t bad;

	sim_init(&s);
	T_EQ_U32(parse(&sc, "100 env 30000 40000\n", &bad), 0);
	sim_script_start(&sc, &s);
	T_EQ_U32(control(&sc, &s, "50 nack 1"), 0);
	T_EQ_U32(run_at(&sc, &s, 50), 1);
	T_EQ_U32(s.nack_left, 1);
	T_EQ_U32(run_at(&sc, &s, 100), 1);
	T_EQ_I64(s.env_mc, 30000);
	T_ASSERT(sim_script_done(&sc));
}

int
main(void)
{
	static const struct t_case cases[] = {
		T_CASE(test_parse),
		T_CASE(test_parse_errors),
		T_CASE(test_play),
		T_CASE(test_play_faults),
		T_CASE(test_play_mute_overlap),
		T_CASE(test_loop),
		T_CASE(test_empty),
		T_CASE(test_control),
		T_CASE(test_control_with_script),
	};

	return (t_main(cases, T_NCASES(cases)));
}
