/*
 * mii_video_hires.c
 *
 * Copyright (C) 2023 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

#include "mii.h"
#include "mii_bank.h"
#include "mii_sw.h"
#include "mii_video.h"
#include "mii_video_utils.h" 


void
_mii_line_render_hires(
		struct mii_video_t *video,
		uint32_t 			sw,
		mii_bank_t * 		main,
		mii_bank_t * 		aux )
{
	bool page2 	= SWW_GETSTATE(sw, SW80STORE) ? 0 : SWW_GETSTATE(sw, SWPAGE2);
	uint16_t a = (0x2000 + (0x2000 * page2));

	video->base_addr = a;
	a = _mii_line_to_video_addr(a, video->line);
	video->line_addr = a;
	uint32_t * screen = video->pixels +
						(video->line * MII_VIDEO_WIDTH * 2);
	uint8_t *src = main->mem;

	uint8_t b0 = 0;
	uint8_t b1 = src[a + 0];
	uint32_t lastcol = 0;
	for (int x = 0; x < 40; x++) {
		// last columns are clear, don't wrap around
		uint8_t b2 	= x == 39 ? 0 : src[a + x + 1];
		// last 2 pixels, current 7 pixels, next 2 pixels
		uint16_t run =  ((b0 & 0x60) >> ( 5 )) |
						((b1 & 0x7f) << ( 2 )) |
						((b2 & 0x03) << ( 9 ));
		int odd = (x & 1) << 1;
		int offset = (b1 & 0x80) >> 5;
		if (!video->monochrome) {
			for (int i = 0; i < 7; i++) {
				uint8_t left = (run >> (1 + i)) & 1;
				uint8_t pixel = (run >> (2 + i)) & 1;
				uint8_t right = (run >> (3 + i)) & 1;

				int idx = 0;	// black
				if (pixel) {
					if (left || right) {
						idx = 9;	// white
					} else {
						idx = offset + odd + (i & 1) + 1;
					}
				} else {
					if (left && right) {
						idx = offset + odd + 1 - (i & 1) + 1;
					}
				}
				uint32_t col = video->clut.hires[idx];
				if (col != lastcol) {
					uint32_t nc  = video->clut_low.hires[idx];
					*screen++ = nc; //col & C_SCANLINE_MASK;
					*screen++ = nc; //col & C_SCANLINE_MASK;
					lastcol = col;
				} else {
					*screen++ = col;
					*screen++ = col;
				}
			}
		} else {
			for (int i = 0; i < 7; i++) {
				uint8_t pixel = (run >> (2 + i)) & 1;
				uint32_t col = video->clut.mono[pixel];
				if (col != lastcol) {
					*screen++ = col & C_SCANLINE_MASK;
					lastcol = col;
				} else
					*screen++ = col;
				*screen++ = col;
			}
		}
		b0 = b1;
		b1 = b2;
	}
}
