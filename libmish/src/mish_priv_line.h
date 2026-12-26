/*
 * mish_priv_line.h
 *
 * Copyright (C) 2020 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef LIBMISH_SRC_MISH_PRIV_LINE_H_
#define LIBMISH_SRC_MISH_PRIV_LINE_H_

#include <stdint.h>
#include "bsd_queue.h"

#define MISH_MAX_LINE_SIZE	0xffff

/*! The SGR attributes a line was printed with. The 'pen' of the terminal as
 *  it was when the line started being printed, see mish_pen.c */
enum {
	MISH_PEN_BOLD = (1 << 0),
	MISH_PEN_FAINT = (1 << 1),
	MISH_PEN_ITALIC = (1 << 2),
	MISH_PEN_UNDERLINE = (1 << 3),
	MISH_PEN_BLINK = (1 << 4),
	MISH_PEN_REVERSE = (1 << 5),
	MISH_PEN_INVISIBLE = (1 << 6),
	MISH_PEN_CROSSED = (1 << 7),
};

struct mish_line_t {
	TAILQ_ENTRY(mish_line_t) 	self;
	/* The stamp is made with _mish_get_stamp, which returns epoch
	 * milliseconds, so we don't need the 64 bits for the stamp here,
	 * lets say 34 bits seconds + 10 bits milliseconds
	 */
	uint64_t		stamp : 44;
	uint64_t		err: 1, use: 4, draw_stamp: 1,
					size : 16, len: 16, // len <= size
					done: 16;	// done <= len
	/* The 'pen' this line was printed with, so it can be drawn (or drawn
	 * again, from the scrollback) with the right colors. Colors are the
	 * xterm-256 palette index plus one, 0 is the terminal default.
	 */
	uint64_t		pen_flags: 8, pen_fg: 9, pen_bg: 9;
	char			line[0];
};

typedef struct mish_line_t mish_line_t, *mish_line_p;

typedef TAILQ_HEAD(mish_line_queue_t, mish_line_t)	mish_line_queue_t;

/*
 * mish_line tools
 */
int
_mish_line_reserve(
		mish_line_p *line,
		uint32_t count);
mish_line_p
_mish_line_add(
		mish_line_queue_t * q,
		char * buffer,
		size_t length );

#endif /* LIBMISH_SRC_MISH_PRIV_LINE_H_ */
