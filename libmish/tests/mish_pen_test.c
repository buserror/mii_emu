/*
 * mish_pen_test.c
 *
 * Copyright (C) 2026 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Checks that the SGR 'pen' of the captured output is tracked, stamped
 * onto the backlog lines, and sent back when a line is drawn.
 */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "mish_priv.h"

static int errors = 0;

#define T_CHECK(_cond) do { \
	if (!(_cond)) { \
		printf(MISH_COLOR_RED "FAIL %d: %s" MISH_COLOR_RESET "\n", \
				__LINE__, #_cond); \
		errors++; \
	} } while (0)

/* apply a SGR sequence to a pen, the same way the console parser does */
static void
_sgr(
		mish_pen_p p,
		const char *seq)
{
	mish_vt_sequence_t sq = {};
	for (const char *s = seq; *s; s++)
		if (_mish_vt_sequence_char(&sq, (uint8_t)*s)) {
			T_CHECK(!sq.error);
			T_CHECK(sq.seq == MISH_VT_SEQ(CSI, 'm'));
			_mish_pen_sgr(p, sq.p, sq.pn);
		}
}

#define BOLD	MISH_PEN_BOLD
#define UNDRL	MISH_PEN_UNDERLINE
#define GREEN	(28 + MISH_PEN_COLOR_BASE)
#define RED		(1 + MISH_PEN_COLOR_BASE)

static void
test_pen_sgr(void)
{
	mish_pen_t p;

	_mish_pen_clear(&p);
	T_CHECK(p.flags == 0 && p.fg == 0 && p.bg == 0);

	_sgr(&p, "\033[38;5;28m");
	T_CHECK(p.fg == GREEN && p.bg == 0 && p.flags == 0);

	/* '0' in the middle of a palette index must not be mistaken for the
	 * end of the parameter list */
	_sgr(&p, "\033[38;5;0m");
	T_CHECK(p.fg == MISH_PEN_COLOR_BASE);

	_sgr(&p, "\033[48;5;7m");
	T_CHECK(p.bg == 7 + MISH_PEN_COLOR_BASE && p.fg == MISH_PEN_COLOR_BASE);

	/* multiple parameters in one sequence */
	_sgr(&p, "\033[1;4;31m");
	T_CHECK(p.flags == (BOLD | UNDRL) && p.fg == RED);

	/* switching them back off */
	_sgr(&p, "\033[22;24;39m");
	T_CHECK(p.flags == 0 && p.fg == MISH_PEN_DEFAULT);

	/* bright colors, then a bare '\033[m' (reset) */
	_sgr(&p, "\033[93m");
	T_CHECK(p.fg == 11 + MISH_PEN_COLOR_BASE);
	_sgr(&p, "\033[m");
	T_CHECK(p.fg == 0 && p.bg == 0 && p.flags == 0);

	/* truecolor is deliberately not inherited by the next lines */
	_sgr(&p, "\033[38;2;10;20;30m");
	T_CHECK(p.fg == MISH_PEN_DEFAULT);
	_sgr(&p, "\033[4m\033[38;2;10;20;30m\033[1m");
	T_CHECK(p.fg == MISH_PEN_DEFAULT && (p.flags & UNDRL));
	_sgr(&p, "\033[0m");
	T_CHECK(p.flags == 0);
}

/* the lines of the fake program output, and the pen they start with */
static const struct {
	const char *text;
	uint8_t		flags;
	uint16_t	fg, bg;
} _lines[] = {
	{ "\033[38;5;28mgreen title\n",		0, 0, 0 },
	{ "  inherited green\n",			0, GREEN, 0 },
	{ "\033[0mreset\n",					0, GREEN, 0 },
	{ "\033[1;4;31minherits nothing\n",	0, 0, 0 },
	{ "  bold underline red\n",			BOLD | UNDRL, RED, 0 },
	{ "\033[22;24;39mdefault again\n",	BOLD | UNDRL, RED, 0 },
	{ "  still default\n",				0, 0, 0 },
	/* a color set without a newline applies to the line it lands in */
	{ "\033[48;5;7mbg white\n",			0, 0, 0 },
	{ "  on white\n",					0, 0, 7 + MISH_PEN_COLOR_BASE },
	{ "\033[m end\n",					0, 0, 7 + MISH_PEN_COLOR_BASE },
	{ 0, 0, 0, 0 },
};

static void
test_input_stamp(
		mish_p m)
{
	int pfd[2];
	if (pipe(pfd)) {
		perror("pipe");
		exit(1);
	}
	mish_input_t in = {};
	_mish_input_init(m, &in, pfd[0]);
	in.process_char = _mish_console_process_char;

	for (unsigned i = 0; _lines[i].text; i++) {
		size_t l = strlen(_lines[i].text);
		if (write(pfd[1], _lines[i].text, l) != (ssize_t)l) {
			perror("write");
			exit(1);
		}
	}

	/* everything is buffered already, this stops on EAGAIN; the write end
	 * is still open, closing it first would give an EOF instead */
	fd_set r;
	FD_ZERO(&r);
	FD_SET(pfd[0], &r);
	_mish_input_read(m, &r, &in);
	close(pfd[1]);

	int i = 0;
	mish_line_p l;
	TAILQ_FOREACH(l, &in.backlog, self) {
		if (!_lines[i].text) {
			printf("unexpected extra line '%s'\n", l->line);
			errors++;
			break;
		}
		T_CHECK(l->len == strlen(_lines[i].text));
		T_CHECK(!memcmp(l->line, _lines[i].text, l->len));
		T_CHECK(l->pen_flags == _lines[i].flags);
		T_CHECK(l->pen_fg == _lines[i].fg);
		T_CHECK(l->pen_bg == _lines[i].bg);
		i++;
	}
	T_CHECK(_lines[i].text == 0);
	printf("%d lines checked\n", i);

	_mish_input_clear(m, &in);
}

static void
test_send_pen(
		mish_p m)
{
	mish_client_p c = (mish_client_p)calloc(1, sizeof(*c));
	c->mish = m;
	_mish_line_reserve(&c->output.sqb, 128);

	mish_line_p l = _mish_line_add(&m->backlog.log, "hello\n", 6);
	/* plain line: just the reset */
	_mish_send_queue_pen(c, l);
	T_CHECK(c->output.sqb->len == 4);
	T_CHECK(!memcmp(c->output.sqb->line, "\033[0m", 4));

	l->pen_flags = BOLD | UNDRL;
	l->pen_fg = GREEN;
	l->pen_bg = 7 + MISH_PEN_COLOR_BASE;
	c->output.sqb->len = 0;
	c->output.count = 0;
	_mish_send_queue_pen(c, l);
	static const char expect[] =
			"\033[0m\033[1m\033[4m\033[38;5;28m\033[48;5;7m";
	T_CHECK(c->output.sqb->len == sizeof(expect) - 1);
	T_CHECK(!memcmp(c->output.sqb->line, expect, c->output.sqb->len));

	l->pen_flags = 0; l->pen_fg = 0; l->pen_bg = 0;
	l->err = 1;
	c->output.sqb->len = 0;
	c->output.count = 0;
	_mish_send_queue_pen(c, l);
	T_CHECK(c->output.sqb->len == strlen("\033[0m\033[38;5;125m"));
	T_CHECK(!memcmp(c->output.sqb->line,
			"\033[0m" MISH_COLOR_RED, c->output.sqb->len));

	// the line itself is freed by main(), it's still in the backlog queue
	free(c->output.sqb);
	free(c->output.v);
	free(c);
}

int
main()
{
	mish_p m = (mish_p)calloc(1, sizeof(*m));
	FD_ZERO(&m->select.read);
	FD_ZERO(&m->select.write);
	TAILQ_INIT(&m->backlog.log);
	TAILQ_INIT(&m->clients);

	test_pen_sgr();
	test_input_stamp(m);
	test_send_pen(m);

	mish_line_p l;
	while ((l = TAILQ_FIRST(&m->backlog.log)) != NULL) {
		TAILQ_REMOVE(&m->backlog.log, l, self);
		free(l);
	}
	free(m);

	if (errors) {
		printf(MISH_COLOR_RED "%d error(s)" MISH_COLOR_RESET "\n", errors);
		return 1;
	}
	printf(MISH_COLOR_GREEN "mish_pen_test: OK" MISH_COLOR_RESET "\n");
	return 0;
}
