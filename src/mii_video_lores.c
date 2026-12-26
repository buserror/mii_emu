/*
 * mii_video_lores.c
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
_mii_line_render_text(
		struct mii_video_t *video,
		uint32_t 			sw,
		mii_bank_t * 		main,
		mii_bank_t * 		aux )
{
	bool page2 	= SWW_GETSTATE(sw, SW80STORE) ? 0 : SWW_GETSTATE(sw, SWPAGE2);
	uint16_t a = (0x400 + (0x400 * page2));

	video->base_addr = a;
	int i = video->line >> 3;
	a += ((i & 0x07) << 7) | ((i >> 3) << 5) | ((i >> 3) << 3);
	video->line_addr = a;
	const uint8_t *rom_base = video->rom->rom;

	// International ROMS are 8K, the rom_bank variable allows switching between
	// the default (0) US ROM and the International ROM
	rom_base += video->rom->len > (4*1024) && video->rom_bank ? (4*1024) : 0;

	bool 	col80 	= SWW_GETSTATE(sw, SW80COL);
	bool 	altset 	= SWW_GETSTATE(sw, SWALTCHARSET);
	int 	flash 	= video->frame_count & MII_VIDEO_FLASH_FRAME_MASK ?
							-0x40 : 0x40;
	uint32_t * screen = video->pixels +
						(video->line * MII_VIDEO_WIDTH * 2);

	for (int x = 0; x < 40 + (40 * col80); x++) {
		uint8_t c = 0;
		if (col80)
			c = mii_bank_peek(x & 1 ? main : aux, a + (x >> 1));
		else
			c = mii_bank_peek(main, a + x);
		if (!altset) {
			/* $40-$5F flashes; $60-$7F is inverse lowercase on IIe */
			if (c >= 0x40 && c <= 0x5f)
				c = (int)c + flash;
		}
		const uint8_t * rom = rom_base + (c << 3);
		uint8_t bits = rom[video->line & 0x07];
		for (int pi = 0; pi < 7; pi++) {
			uint8_t pixel = (bits >> pi) & 1;
			uint32_t col = video->clut.mono[!pixel];
			*screen++ = col;
			if (!col80)
				*screen++ = col;
		}
	}
}

void
_mii_line_render_lores(
		struct mii_video_t *video,
		uint32_t 			sw,
		mii_bank_t * 		main,
		mii_bank_t * 		aux )
{
	bool page2 	= SWW_GETSTATE(sw, SW80STORE) ? 0 : SWW_GETSTATE(sw, SWPAGE2);
	uint16_t a = (0x400 + (0x400 * page2));

	video->base_addr = a;
	int i = video->line >> 3;
	a += ((i & 0x07) << 7) | ((i >> 3) << 5) | ((i >> 3) << 3);
	video->line_addr = a;

	bool 	col80 	= SWW_GETSTATE(sw, SW80COL);
	uint32_t * screen = video->pixels +
						(video->line * MII_VIDEO_WIDTH * 2);
	mii_video_clut_t * clut = &video->clut;
	mii_video_clut_t * clut_low = &video->clut_low;
	uint32_t lastcolor = 0;
	for (int x = 0; x < 40 + (40 * col80); x++) {
		uint16_t c = 0;
		if (col80)
			c = mii_bank_peek(x & 1 ? main : aux, a + (x >> 1));
		else
			c = mii_bank_peek(main, a + x);

		int lo_line = video->line / 4;
		c = (c >> ((lo_line & 1) * 4)) & 0xf;
//		c |= (c << 4);
		uint32_t color = clut->lores[(x & col80) ^ col80][c & 0x0f];
		uint32_t dim = clut_low->lores[(x & col80) ^ col80][c & 0x0f];
		if (!video->monochrome) {
			for (int pi = 0; pi < 7; pi++) {
				uint32_t pixel = color;
				if (pixel != lastcolor) {
					pixel = dim;
					lastcolor = color;
				}
				*screen++ = pixel;
				if (!col80)
					*screen++ = pixel;
			}
		} else {
			c = reverse4(c);
			c |= c << 4;
			c |= c << 8;
			if (col80) {
				for (int pi = 0; pi < 7; pi++) {
					uint8_t b = (c >> pi) & 1;
					uint32_t pixel = b ? color : dim;
					*screen++ = pixel;
				}
			} else {
				if (x & 1) c >>= 2;
				for (int pi = 0; pi < 14; pi++) {
					uint8_t b = (c >> pi) & 1;
					uint32_t pixel = b ? color : dim;
					*screen++ = pixel;
				}
			}
		}
	}
}
