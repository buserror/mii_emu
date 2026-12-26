/*
 * mish_client_input_test.c
 *
 * Copyright (C) 2026 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>

#include "mish_priv.h"
#include "mish_priv_cmd.h"

#include "../src/mish_vt.c"
#include "../src/mish_line.c"
#include "../src/mish_input.c"
#include "../src/mish_send.c"
#include "../src/mish_client_input.c"

/* stubs for things not under test */
uint64_t
_mish_stamp_ms()
{
	return 0;
}

int
_mish_telnet_parse(
		mish_client_p c,
		uint8_t ch)
{
	(void) c;
	(void) ch;
	return 0;
}

static char last_cmd[128];

int
mish_cmd_call(
		const char *cmd_line,
		void *c)
{
	(void) c;
	snprintf(last_cmd, sizeof(last_cmd), "%s", cmd_line);
	return 0;
}

static int errors = 0;

#define T_CHECK(_cond) do { \
	if (!(_cond)) { \
		printf(MISH_COLOR_RED "FAIL %d: %s" MISH_COLOR_RESET "\n", \
				__LINE__, #_cond); \
		errors++; \
	} } while (0)

static void
feed(
		mish_p m,
		mish_input_p in,
		const char *s)
{
	for (; *s; s++)
		_mish_client_vt_parse_input(m, in, (uint8_t)*s);
}

int
main()
{
	mish_p m = (mish_p)calloc(1, sizeof(*m));
	FD_ZERO(&m->select.read);
	FD_ZERO(&m->select.write);
	TAILQ_INIT(&m->backlog.log);
	TAILQ_INIT(&m->clients);

	mish_client_p c = (mish_client_p)calloc(1, sizeof(*c));
	mish_input_p in = &c->input;
	c->mish = m;
	c->input.refcon = c;
	TAILQ_INIT(&in->backlog);
	in->process_char = _mish_client_vt_parse_input;
	_mish_line_reserve(&in->line, 16);
	_mish_line_reserve(&c->output.sqb, 16);
	c->window_size.w = 80;
	c->window_size.h = 24;

	/* type two commands and run them, to build up some history */
	feed(m, in, "hello world");
	T_CHECK(c->cmd && c->cmd->len == 11);
	T_CHECK(c->cmd && !strcmp(c->cmd->line, "hello world"));
	T_CHECK(c->cmd && c->cmd->done == 11);
	feed(m, in, "\r");
	T_CHECK(!strcmp(last_cmd, "hello world"));
	T_CHECK(c->cmd == NULL);

	feed(m, in, "ls -la");
	T_CHECK(c->cmd && !strcmp(c->cmd->line, "ls -la"));
	feed(m, in, "\r");
	T_CHECK(!strcmp(last_cmd, "ls -la"));
	T_CHECK(c->cmd == NULL);

	/* UP arrow (CSI) recalls the last command, like CTRL-P */
	feed(m, in, "\x1b[A");
	T_CHECK(c->cmd && !strcmp(c->cmd->line, "ls -la"));
	T_CHECK(c->flags & MISH_CLIENT_UPDATE_PROMPT);
	feed(m, in, "\x10");
	T_CHECK(c->cmd && !strcmp(c->cmd->line, "hello world"));
	/* UP on the oldest entry does not wrap around */
	feed(m, in, "\x1b[A");
	T_CHECK(c->cmd && !strcmp(c->cmd->line, "hello world"));
	/* DOWN arrow goes back forward, to the current (empty) line */
	feed(m, in, "\x1b[B");
	T_CHECK(c->cmd && !strcmp(c->cmd->line, "ls -la"));
	feed(m, in, "\x1b[B");
	T_CHECK(c->cmd && c->cmd->len == 0);

	/* LEFT/RIGHT arrows move the cursor, like CTRL-B/CTRL-F */
	feed(m, in, "abcd");
	T_CHECK(c->cmd && c->cmd->done == 4);
	feed(m, in, "\x1b[D");
	T_CHECK(c->cmd && c->cmd->done == 3);
	{
		const char *sq = c->output.sqb->line;
		T_CHECK(c->output.sqb->len >= 4 &&
				!memcmp(sq + c->output.sqb->len - 4, "\x1b[1D", 4));
	}
	feed(m, in, "\x1b[D\x1b[D");
	T_CHECK(c->cmd && c->cmd->done == 1);
	feed(m, in, "\x1b[D");
	T_CHECK(c->cmd && c->cmd->done == 0);	// clamped at start of line
	feed(m, in, "\x1b[C\x1b[C\x1b[C\x1b[C\x1b[C");
	T_CHECK(c->cmd && c->cmd->done == 4);	// clamped at end of line
	feed(m, in, "\x1b[C");
	T_CHECK(c->cmd && c->cmd->done == 4);

	/* typing in the middle of the line inserts at the cursor */
	feed(m, in, "\x1b[DXY");
	T_CHECK(!strcmp(c->cmd->line, "abcXYd"));
	T_CHECK(c->cmd && c->cmd->done == 5 && c->cmd->len == 6);

	/* the DEL key (CSI 3 ~) deletes the char at the cursor */
	feed(m, in, "\x1b[3~");
	T_CHECK(!strcmp(c->cmd->line, "abcXY"));
	T_CHECK(c->cmd && c->cmd->len == 5 && c->cmd->done == 5);
	{
		const char *sq = c->output.sqb->line;
		T_CHECK(c->output.sqb->len >= 3 &&
				!memcmp(sq + c->output.sqb->len - 3, "\033[P", 3));
	}
	/* CTRL-D does the same; at the end of the line it is a no-op */
	feed(m, in, "\x04");
	T_CHECK(!strcmp(c->cmd->line, "abcXY") && c->cmd->len == 5);
	feed(m, in, "\x1b[D\x1b[D");
	T_CHECK(c->cmd && c->cmd->done == 3);
	feed(m, in, "\x04");
	T_CHECK(!strcmp(c->cmd->line, "abcY"));
	T_CHECK(c->cmd && c->cmd->len == 4 && c->cmd->done == 3);

	/* and backspace still works */
	feed(m, in, "\x7f");
	T_CHECK(!strcmp(c->cmd->line, "abY"));
	T_CHECK(c->cmd && c->cmd->len == 3 && c->cmd->done == 2);

	/* the same keys in application cursor mode (ESC O ..) */
	feed(m, in, "\x1bOA");
	T_CHECK(c->cmd && !strcmp(c->cmd->line, "ls -la"));
	feed(m, in, "\x1bOB");
	T_CHECK(c->cmd && !strcmp(c->cmd->line, "abY"));
	feed(m, in, "\x1bOD");
	T_CHECK(c->cmd && c->cmd->done == 2);	// recall put cursor at EOL
	feed(m, in, "\x1bOC");
	T_CHECK(c->cmd && c->cmd->done == 3);

	/*
	 * horizontal prompt window: narrow the 'terminal' to 20 columns;
	 * prompt_gc is 0 in this harness, so vis == 19
	 */
	c->window_size.w = 20;
	/* current line is "abY" done/len 3; type up to exactly vis chars */
	for (int i = 0; i < 15; i++)
		feed(m, in, "x");		// len 18, cursor 18, still fits
	T_CHECK(c->cmd->len == 18 && c->cmd->done == 18);
	T_CHECK(c->cmd_left == 0);
	c->flags &= ~MISH_CLIENT_UPDATE_PROMPT;
	feed(m, in, "y");				// char #19 == vis → window must slide
	T_CHECK(c->cmd->len == 19 && c->cmd->done == 19);
	T_CHECK(c->flags & MISH_CLIENT_UPDATE_PROMPT);
	T_CHECK(c->cmd->done - c->cmd_left == _mish_client_cmd_vis(c) - 1);
	T_CHECK(c->cmd_left == 1);
	/* one more typed char slides the window one column again */
	c->flags &= ~MISH_CLIENT_UPDATE_PROMPT;
	feed(m, in, "z");
	T_CHECK(c->cmd_left == 2);
	T_CHECK(c->cmd->done - c->cmd_left == _mish_client_cmd_vis(c) - 1);
	T_CHECK(c->flags & MISH_CLIENT_UPDATE_PROMPT);
	/* ^A: cursor home, window resets to the head of the line */
	c->flags &= ~MISH_CLIENT_UPDATE_PROMPT;
	feed(m, in, "\x01");
	T_CHECK(c->cmd->done == 0 && c->cmd_left == 0);
	T_CHECK(c->flags & MISH_CLIENT_UPDATE_PROMPT);
	/* typing at the head of a clipped line redraws (no echo) instead */
	c->flags &= ~MISH_CLIENT_UPDATE_PROMPT;
	feed(m, in, "Q");
	T_CHECK(c->cmd->line[0] == 'Q' && c->cmd->done == 1);
	T_CHECK(c->cmd_left == 0);
	T_CHECK(c->flags & MISH_CLIENT_UPDATE_PROMPT);
	/* ^K erases the tail; the terminal 'K' handles the view itself */
	feed(m, in, "\x0b");
	T_CHECK(c->cmd->len == 1 && c->cmd->done == 1);
	/* type a run of chars past the edge: the window slides with it */
	for (int i = 0; i < 20; i++)
		feed(m, in, "x");
	T_CHECK(c->cmd->len == 21);
	T_CHECK(c->cmd->done == 21 && c->cmd_left == 3);
	feed(m, in, "\x1b[D");		// one LEFT at the end, no slide needed
	T_CHECK(c->cmd->done == 20 && c->cmd->done - c->cmd_left == 17);
	/* LEFT enough times, the cursor exits the left edge and the
	 * window slides back to track it */
	c->flags &= ~MISH_CLIENT_UPDATE_PROMPT;
	for (int i = 0; i < 18; i++)
		feed(m, in, "\x1b[D");
	T_CHECK(c->cmd->done == 2);
	T_CHECK(c->cmd->done == c->cmd_left);	// window tracked the cursor
	T_CHECK(c->flags & MISH_CLIENT_UPDATE_PROMPT);

	/* recalling a line longer than the window: cursor goes to the
	 * end of the line, the window slides to show its tail */
	feed(m, in, "\r");		// run it, forget the current line
	T_CHECK(c->cmd == NULL);
	T_CHECK(c->cmd_left == 0);
	c->flags &= ~MISH_CLIENT_UPDATE_PROMPT;
	feed(m, in, "\x1b[A");	// recall the 21 char line
	T_CHECK(c->cmd && c->cmd->len == 21);
	T_CHECK(c->cmd->done == 21);
	T_CHECK(c->cmd_left == 21 - _mish_client_cmd_vis(c) + 1);
	T_CHECK(c->flags & MISH_CLIENT_UPDATE_PROMPT);

	/* status line scrollback position "top / total" */
	c->footer_height = 2;
	int save_h = c->window_size.h;
	c->window_size.h = 10;				// view shows 8 lines
	mish_line_p bl[20];
	for (int i = 0; i < 20; i++)
		bl[i] = _mish_line_add(&m->backlog.log, "line", 4);
	m->backlog.size += 20;
	int top = 0, total = 0;
	c->flags |= MISH_CLIENT_SCROLLING;	// live: nothing shown
	c->bottom = bl[19];
	T_CHECK(_mish_client_scroll_info(m, c, &top, &total) == 0);
	c->flags &= ~MISH_CLIENT_SCROLLING;
	c->bottom = bl[13];					// 14th line at the bottom
	T_CHECK(_mish_client_scroll_info(m, c, &top, &total) == 1);
	T_CHECK(top == 7 && total == 20);
	c->bottom = bl[19];					// last line, parked view
	T_CHECK(_mish_client_scroll_info(m, c, &top, &total) == 1);
	T_CHECK(top == 13 && total == 20);
	c->bottom = bl[3];					// clamps to the first line
	T_CHECK(_mish_client_scroll_info(m, c, &top, &total) == 1);
	T_CHECK(top == 1 && total == 20);
	/* a bottom line no longer in the backlog (trimmed away): hidden */
	mish_line_p foreign = _mish_line_add(&m->backlog.log, "x", 1);
	TAILQ_REMOVE(&m->backlog.log, foreign, self);
	m->backlog.size--;
	c->bottom = foreign;
	T_CHECK(_mish_client_scroll_info(m, c, &top, &total) == 0);
	free(foreign);
	c->window_size.h = save_h;

	/*
	 * Regression: input bytes arriving while the output flush is in
	 * flight are 'stored', they must be processed exactly once when
	 * the buffer is later flushed (they used to be re-inserted on
	 * every subsequent keystroke).
	 */
	{
		int sk[2];
		T_CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sk) == 0);
		mish_input_t in2 = {};
		_mish_input_init(m, &in2, sk[0]);
		in2.process_char = _mish_client_vt_parse_input;
		in2.refcon = c;
		_mish_line_reserve(&in2.line, 16);
		fd_set rf;
		FD_ZERO(&rf);
		FD_SET(sk[0], &rf);

		feed(m, in, "\r");		// start the command fresh
		c->output.sqb->done = 1;	// fake an in-flight output flush
		T_CHECK(write(sk[1], "mi", 2) == 2);
		_mish_input_read(m, &rf, &in2);	// both bytes only stored
		T_CHECK(c->cmd == NULL || c->cmd->len == 0);
		c->output.sqb->done = 0;		// flush finished
		T_CHECK(write(sk[1], "sh", 2) == 2);
		_mish_input_read(m, &rf, &in2);
		T_CHECK(write(sk[1], "!\r", 2) == 2);
		_mish_input_read(m, &rf, &in2);
		T_CHECK(!strcmp(last_cmd, "mish!"));
		_mish_input_clear(m, &in2);
	}

	/*
	 * _mish_send_flush must drain the input it locked: a lone
	 * keystroke that arrived while output was in flight may not
	 * wait for another keystroke to be processed.
	 */
	{
		int out[2];
		T_CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, out) == 0);
		c->output.fd = out[0];
		feed(m, in, "\r");			// start on a new line
		_mish_send_queue(c, "hello");		// pending output
		in->line->line[in->line->done++] = 'o';	// lone held keystroke
		in->line->len = in->line->done;
		int r;
		do
			r = _mish_send_flush(m, c);
		while (r);
		T_CHECK(c->cmd && !strcmp(c->cmd->line, "o"));
		T_CHECK(c->output.sqb->done == 0);
		close(out[0]);
		close(out[1]);
		c->output.fd = -1;
	}

	/*
	 * _mish_send_flush must drain the input it locked: a lone
	 * keystroke that arrived while output was in flight may not
	 * wait for another keystroke to be processed.
	 */
	{
		int out[2];
		T_CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, out) == 0);
		c->output.fd = out[0];
		feed(m, in, "\r");			// start on a new line
		_mish_send_queue(c, "hello");		// pending output
		in->line->line[in->line->done++] = 'o';	// lone held keystroke
		in->line->len = in->line->done;
		int r;
		do
			r = _mish_send_flush(m, c);
		while (r);
		T_CHECK(c->cmd && !strcmp(c->cmd->line, "o"));
		T_CHECK(c->output.sqb->done == 0);
		close(out[0]);
		close(out[1]);
		c->output.fd = -1;
	}

	/* cleanup, we free everything */
	{
		mish_line_p l;
		while ((l = TAILQ_FIRST(&in->backlog)) != NULL) {
			TAILQ_REMOVE(&in->backlog, l, self);
			free(l);
		}
		while ((l = TAILQ_FIRST(&m->backlog.log)) != NULL) {
			TAILQ_REMOVE(&m->backlog.log, l, self);
			free(l);
		}
		free(in->line);
		free(c->output.sqb);
		free(c->output.v);
	}
	free(c);
	free(m);

	if (errors) {
		printf(MISH_COLOR_RED "%d error(s)" MISH_COLOR_RESET "\n", errors);
		return 1;
	}
	printf(MISH_COLOR_GREEN "mish_client_input_test: OK" MISH_COLOR_RESET "\n");
	return 0;
}
