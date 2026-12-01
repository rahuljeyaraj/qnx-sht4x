/*
 * SPDX-FileCopyrightText: 2026 Rahul Jeyaraj
 * SPDX-License-Identifier: Apache-2.0
 */

/* Script player for the simulated SHT4x; the format is in the header. */

#include <errno.h>
#include <string.h>

#include "sht4x_script.h"

#define NS_PER_MS  1000000ULL
#define MAX_TOKENS (2 + SIM_SCRIPT_MAX_ARGS)

/* Argument kinds. */
enum arg {
	ARG_MS,
	ARG_N,
	ARG_MC,
	ARG_MPCT,
	ARG_SERIAL,
};

static const struct {
	const char *name;
	enum sim_script_cmd cmd;
	unsigned int nargs;
	enum arg arg[SIM_SCRIPT_MAX_ARGS];
} cmds[] = {
	{ "env", SIM_SCRIPT_ENV, 2, { ARG_MC, ARG_MPCT } },
	{ "mute", SIM_SCRIPT_MUTE, 1, { ARG_MS } },
	{ "nack", SIM_SCRIPT_NACK, 1, { ARG_N } },
	{ "crc", SIM_SCRIPT_CRC, 1, { ARG_N } },
	{ "power", SIM_SCRIPT_POWER, 0, { ARG_MS } },
	{ "busy", SIM_SCRIPT_BUSY, 1, { ARG_MS } },
	{ "swap", SIM_SCRIPT_SWAP, 1, { ARG_SERIAL } },
	{ "loop", SIM_SCRIPT_LOOP, 0, { ARG_MS } },
};

#define NCMDS (sizeof(cmds) / sizeof(cmds[0]))

struct token {
	const char *p;
	size_t len;
};

static int
digit(char c, unsigned int base)
{
	if (c >= '0' && c <= '9')
		return (c - '0');
	if (base == 16 && c >= 'a' && c <= 'f')
		return (c - 'a' + 10);
	if (base == 16 && c >= 'A' && c <= 'F')
		return (c - 'A' + 10);
	return (-1);
}

/*
 * Parses a number of magnitude at most max: decimal, with a leading
 * minus sign if neg_ok, or hexadecimal after "0x" if hex_ok. Returns
 * false if it is not one.
 */
static bool
parse_num(const struct token *t, bool neg_ok, bool hex_ok, uint64_t max,
    int64_t *out)
{
	unsigned int base;
	uint64_t v;
	size_t i;
	bool neg;
	int d;

	i = 0;
	base = 10;
	neg = t->len > 0 && t->p[0] == '-';
	if (neg) {
		if (!neg_ok)
			return (false);
		i = 1;
	} else if (hex_ok && t->len > 2 && t->p[0] == '0' &&
	    (t->p[1] == 'x' || t->p[1] == 'X')) {
		base = 16;
		i = 2;
	}
	if (i == t->len)
		return (false);
	v = 0;
	for (; i < t->len; i++) {
		d = digit(t->p[i], base);
		if (d < 0 || v > (max - (uint64_t)d) / base)
			return (false);
		v = v * base + (uint64_t)d;
	}
	*out = neg ? -(int64_t)v : (int64_t)v;
	return (true);
}

static bool
parse_arg(const struct token *t, enum arg kind, int64_t *out)
{
	switch (kind) {
	case ARG_MS:
		return (parse_num(t, false, false, SIM_SCRIPT_MAX_MS, out));
	case ARG_N:
		return (parse_num(t, false, false, SIM_SCRIPT_MAX_N, out));
	case ARG_MC:
		return (parse_num(t, true, false, SIM_SCRIPT_MAX_MC, out));
	case ARG_MPCT:
		return (parse_num(t, true, false, SIM_SCRIPT_MAX_MPCT, out));
	case ARG_SERIAL:
		return (parse_num(t, false, true, UINT32_MAX, out));
	}
	return (false);
}

/*
 * Splits the line [p, end) into tokens, up to a "#". Returns the number
 * of tokens, or MAX_TOKENS + 1 if there are too many.
 */
static size_t
split(const char *p, const char *end, struct token *tok)
{
	size_t n;

	n = 0;
	for (;;) {
		while (p < end && (*p == ' ' || *p == '\t' || *p == '\r'))
			p++;
		if (p == end || *p == '#')
			return (n);
		if (n == MAX_TOKENS)
			return (MAX_TOKENS + 1);
		tok[n].p = p;
		while (p < end && *p != ' ' && *p != '\t' && *p != '\r' &&
		    *p != '#')
			p++;
		tok[n].len = (size_t)(p - tok[n].p);
		n++;
	}
}

static bool
parse_line(const struct token *tok, size_t ntok, struct sim_line *l)
{
	int64_t delay;
	size_t i, k;

	if (ntok < 2 ||
	    !parse_num(&tok[0], false, false, SIM_SCRIPT_MAX_MS, &delay))
		return (false);
	l->delay_ms = (uint32_t)delay;
	for (i = 0; i < NCMDS; i++)
		if (strlen(cmds[i].name) == tok[1].len &&
		    memcmp(cmds[i].name, tok[1].p, tok[1].len) == 0)
			break;
	if (i == NCMDS || ntok != 2 + cmds[i].nargs)
		return (false);
	l->cmd = cmds[i].cmd;
	memset(l->arg, 0, sizeof(l->arg));
	for (k = 0; k < cmds[i].nargs; k++)
		if (!parse_arg(&tok[2 + k], cmds[i].arg[k], &l->arg[k]))
			return (false);
	return (true);
}

/*
 * Parses the len bytes of text into sc and readies it to start; no
 * control lines wait. Returns 0, EINVAL for a line that is not a command
 * (its number, from 1, goes to *bad_line), or E2BIG for more than
 * SIM_SCRIPT_LINES commands. A loop must come after some delay, so that
 * playing it takes time. An empty text gives a script with no lines.
 */
int
sim_script_parse(struct sim_script *sc, const char *text, size_t len,
    size_t *bad_line)
{
	struct token tok[MAX_TOKENS];
	const char *p, *end, *eol;
	uint64_t total_ms;
	size_t lineno, ntok;

	memset(sc, 0, sizeof(*sc));
	p = text;
	end = text + len;
	lineno = 0;
	total_ms = 0;
	while (p < end) {
		lineno++;
		eol = memchr(p, '\n', (size_t)(end - p));
		if (eol == NULL)
			eol = end;
		ntok = split(p, eol, tok);
		p = eol < end ? eol + 1 : end;
		if (ntok == 0)
			continue;
		*bad_line = lineno;
		if (sc->n == SIM_SCRIPT_LINES)
			return (E2BIG);
		if (!parse_line(tok, ntok, &sc->line[sc->n]))
			return (EINVAL);
		total_ms += sc->line[sc->n].delay_ms;
		if (sc->line[sc->n].cmd == SIM_SCRIPT_LOOP && total_ms == 0)
			return (EINVAL);
		sc->n++;
	}
	*bad_line = 0;
	return (0);
}

/* Starts playing from the first line, timed from the sim's clock now. */
void
sim_script_start(struct sim_script *sc, const struct sht4x_sim *s)
{
	sc->next = 0;
	sc->due_ns = sim_now_ns(s);
	if (sc->n > 0)
		sc->due_ns += (uint64_t)sc->line[0].delay_ms * NS_PER_MS;
}

/*
 * Adds one control line, to run delay_ms after the sim's clock now. text
 * may end in a newline. A blank or comment line adds nothing. Returns 0,
 * EINVAL if the text is not one command or is a loop, or EAGAIN if
 * SIM_SCRIPT_CONTROLS lines are already waiting.
 */
int
sim_script_control(struct sim_script *sc, const struct sht4x_sim *s,
    const char *text, size_t len)
{
	struct token tok[MAX_TOKENS];
	struct sim_control *c;
	const char *end;
	size_t ntok;

	end = memchr(text, '\n', len);
	if (end != NULL && end != text + len - 1)
		return (EINVAL);
	if (end == NULL)
		end = text + len;
	ntok = split(text, end, tok);
	if (ntok == 0)
		return (0);
	if (sc->nctl == SIM_SCRIPT_CONTROLS)
		return (EAGAIN);
	c = &sc->ctl[sc->nctl];
	if (!parse_line(tok, ntok, &c->line) || c->line.cmd == SIM_SCRIPT_LOOP)
		return (EINVAL);
	c->due_ns = sim_now_ns(s) + (uint64_t)c->line.delay_ms * NS_PER_MS;
	sc->nctl++;
	return (0);
}

/* Runs line l, which was due at due_ns. */
static void
run_line(struct sim_script *sc, struct sht4x_sim *s, const struct sim_line *l,
    uint64_t due_ns)
{
	uint64_t end;

	switch (l->cmd) {
	case SIM_SCRIPT_ENV:
		sim_set_env(s, (int32_t)l->arg[0], (int32_t)l->arg[1]);
		break;
	case SIM_SCRIPT_MUTE:
		sim_fault_mute(s, true);
		end = due_ns + (uint64_t)l->arg[0] * NS_PER_MS;
		if (!sc->muting || end > sc->mute_end_ns)
			sc->mute_end_ns = end;
		sc->muting = true;
		break;
	case SIM_SCRIPT_NACK:
		sim_fault_nack(s, (uint32_t)l->arg[0]);
		break;
	case SIM_SCRIPT_CRC:
		sim_fault_crc(s, (uint32_t)l->arg[0]);
		break;
	case SIM_SCRIPT_POWER:
		sim_fault_power_cycle(s);
		break;
	case SIM_SCRIPT_BUSY:
		sim_fault_stuck_busy(s, (uint32_t)l->arg[0]);
		break;
	case SIM_SCRIPT_SWAP:
		sim_fault_swap(s, (uint32_t)l->arg[0]);
		break;
	case SIM_SCRIPT_LOOP:
		break;
	}
}

/*
 * Runs every script and control line that is due on the sim's clock and
 * ends a mute that is over. Each script line is timed from when the
 * previous one was due, so a late call does not shift the rest of the
 * script. At most SIM_SCRIPT_LINES script lines run per call, so a
 * looping script cannot hold up the caller. Returns the number of lines
 * run.
 */
size_t
sim_script_run(struct sim_script *sc, struct sht4x_sim *s)
{
	const struct sim_line *l;
	uint64_t now;
	size_t i, ran, nscript;

	now = sim_now_ns(s);
	nscript = 0;
	while (nscript < SIM_SCRIPT_LINES && sc->next < sc->n &&
	    now >= sc->due_ns) {
		l = &sc->line[sc->next];
		run_line(sc, s, l, sc->due_ns);
		nscript++;
		sc->next = l->cmd == SIM_SCRIPT_LOOP ? 0 : sc->next + 1;
		if (sc->next < sc->n)
			sc->due_ns += (uint64_t)sc->line[sc->next].delay_ms *
			    NS_PER_MS;
	}
	ran = nscript;
	i = 0;
	while (i < sc->nctl) {
		if (now < sc->ctl[i].due_ns) {
			i++;
			continue;
		}
		run_line(sc, s, &sc->ctl[i].line, sc->ctl[i].due_ns);
		ran++;
		/* Keep the rest in the order they were added. */
		memmove(&sc->ctl[i], &sc->ctl[i + 1],
		    (sc->nctl - i - 1) * sizeof(sc->ctl[0]));
		sc->nctl--;
	}
	if (sc->muting && now >= sc->mute_end_ns) {
		sim_fault_mute(s, false);
		sc->muting = false;
	}
	return (ran);
}

/* True once every line has run and no mute is still in force. */
bool
sim_script_done(const struct sim_script *sc)
{
	return (sc->next >= sc->n && sc->nctl == 0 && !sc->muting);
}
