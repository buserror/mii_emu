/*
 * mish_pen.c
 *
 * Copyright (C) 2026 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "mish_priv.h"

/*
 * mish draws the backlog one line at a time, and can draw any line at any
 * time (scrolling, resize, a new client connecting), so a line must carry
 * its own text attributes: the terminal's 'pen' can not be relied upon to
 * still be the one the line was printed with.
 *
 * This parses the captured output for SGR sequences ('\033[ ... m') and
 * keeps the resulting pen state around; when a line is stored in the
 * backlog it gets stamped with the pen state it *started* with, which is
 * the state left over by all the lines before it.
 *
 * Only what fits in a line's stamp is tracked: the attributes below, and
 * the 8/16/256 colors. Truecolor ('\033[38;2;r:g:b') is not inherited by
 * the following lines, but it is stored verbatim in the line it was printed
 * in, so a line that colors itself is always exact.
 */

void
_mish_pen_clear(
		mish_pen_p p)
{
	p->flags = 0;
	p->fg = p->bg = MISH_PEN_DEFAULT;
}

/* Apply a SGR sequence to the pen state. 'count' is the number of valid
 * parameters; an empty list ('\033[m') means 'reset', like parameter 0 */
void
_mish_pen_sgr(
		mish_pen_p p,
		const int *params,
		int count)
{
	if (!count) {
		_mish_pen_clear(p);
		return;
	}
	for (int i = 0; i < count; i++) {
		int v = params[i];
		switch (v) {
			case 0:	// reset everything
				_mish_pen_clear(p);
				break;
			case 1: p->flags |= MISH_PEN_BOLD; break;
			case 2: p->flags |= MISH_PEN_FAINT; break;
			case 3: p->flags |= MISH_PEN_ITALIC; break;
			case 4: p->flags |= MISH_PEN_UNDERLINE; break;
			case 5: case 6:	// slow and fast blink
				p->flags |= MISH_PEN_BLINK;
				break;
			case 7: p->flags |= MISH_PEN_REVERSE; break;
			case 8: p->flags |= MISH_PEN_INVISIBLE; break;
			case 9: p->flags |= MISH_PEN_CROSSED; break;
			case 21: case 22:	// bold (and faint) off
				p->flags &= ~(MISH_PEN_BOLD | MISH_PEN_FAINT);
				break;
			case 23: p->flags &= ~MISH_PEN_ITALIC; break;
			case 24: p->flags &= ~MISH_PEN_UNDERLINE; break;
			case 25: p->flags &= ~MISH_PEN_BLINK; break;
			case 27: p->flags &= ~MISH_PEN_REVERSE; break;
			case 28: p->flags &= ~MISH_PEN_INVISIBLE; break;
			case 29: p->flags &= ~MISH_PEN_CROSSED; break;
			case 30 ... 37:	// foreground, the standard 8
				p->fg = v - 30 + MISH_PEN_COLOR_BASE;
				break;
			case 90 ... 97:	// foreground, the bright 8
				p->fg = v - 90 + 8 + MISH_PEN_COLOR_BASE;
				break;
			case 39:		// foreground default
				p->fg = MISH_PEN_DEFAULT;
				break;
			case 40 ... 47:	// background, the standard 8
				p->bg = v - 40 + MISH_PEN_COLOR_BASE;
				break;
			case 100 ... 107:	// background, the bright 8
				p->bg = v - 100 + 8 + MISH_PEN_COLOR_BASE;
				break;
			case 49:		// background default
				p->bg = MISH_PEN_DEFAULT;
				break;
			case 38: case 48: {	// extended color: ';5;<idx>' or ';2;<r>;<g>;<b>'
				uint16_t *dest = v == 38 ? &p->fg : &p->bg;
				if (i + 2 < count && params[i + 1] == 5) {
					*dest = (uint16_t)(params[i + 2] + MISH_PEN_COLOR_BASE);
					i += 2;
				} else if (i + 4 < count && params[i + 1] == 2) {
					*dest = MISH_PEN_DEFAULT;	// truecolor, see top
					i += 4;
				}
			}	break;
			default:
				break;
		}
	}
}

/*
 * The process_char() callback for the captured stdout/stderr of the
 * program. Everything is stored as-is (the escape sequences are part of the
 * line, which keeps the output faithful to what was printed) while the pen
 * state is tracked on the side.
 */
int
_mish_console_process_char(
		mish_p m,
		mish_input_p in,
		uint8_t ch)
{
	if (_mish_vt_sequence_char(&in->pen.seq, ch)) {
		if (!in->pen.seq.error &&
				in->pen.seq.seq == MISH_VT_SEQ(CSI, 'm'))
			_mish_pen_sgr(&in->pen.now, in->pen.seq.p, in->pen.seq.pn);
	}
	return ch == '\n' ? MISH_IN_SPLIT : MISH_IN_STORE;
}
