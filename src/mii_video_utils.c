/*
 * mii_video_utils.c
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
#include "mii_video_utils.h" // Include the new header


/*
 * Colors were lifted from
 * https://comp.sys.apple2.narkive.com/lTSrj2ZI/apple-ii-colour-rgb
 * and
 * https://www.mrob.com/pub/xapple2/colors.html
 */
#define HI_LUMA(r,g,b) \
		((uint8_t)(0.2126 * (r) + 0.7152 * (g) + 0.0722 * (b)))

/*
 * You migth have to tweak this for performance reasons. At least on nVidia
 * cards, GL_BGRA is faster than GL_RGBA.
 */
#define HI_RGB(_r,_g,_b) (0xff000000 | ((_b) << 16) | ((_g) << 8) | (_r))
#define HI_C_RGB(_r,_g,_b)	(mii_color_t) \
		(0xff000000 | ((_b) << 16) | ((_g) << 8) | (_r))

#define HI_GET_RGB(_rgb, _r, _g, _b) { \
		(_r) = (_rgb) & 0xff; \
		(_g) = ((_rgb) >> 8) & 0xff; \
		(_b) = ((_rgb) >> 16) & 0xff; \
	}

// these are more or less arbitrary orders really
enum mii_video_color_mode_e {
	CI_BLACK = 0,
	CI_PURPLE, CI_GREEN, CI_BLUE, CI_ORANGE, CI_WHITE, CI_MAGENTA,
	CI_DARKBLUE,CI_DARKGREEN,CI_GRAY1,CI_GRAY2,CI_LIGHTBLUE,
	CI_BROWN,CI_PINK,CI_YELLOW,CI_AQUA,
};

const mii_palette_t palettes[] = {
	[0] = {
		.name = "Color NTSC",
		.color = {
			[CI_BLACK] 		= HI_C_RGB(0x00,0x00,0x00),
			[CI_PURPLE] 	= HI_C_RGB(0xff,0x44,0xfd),
			[CI_GREEN] 		= HI_C_RGB(0x14,0xf5,0x3c),
			[CI_BLUE] 		= HI_C_RGB(0x14,0xcf,0xfd),
			[CI_ORANGE] 	= HI_C_RGB(0xff,0x6a,0x3c),
			[CI_WHITE] 		= HI_C_RGB(0xff,0xff,0xff),
			[CI_MAGENTA] 	= HI_C_RGB(0xe3,0x1e,0x60),
			[CI_DARKBLUE] 	= HI_C_RGB(0x60,0x4e,0xbd),
			[CI_DARKGREEN] 	= HI_C_RGB(0x00,0xa3,0x60),
			[CI_GRAY1] 		= HI_C_RGB(0x9c,0x9c,0x9c),
			[CI_GRAY2] 		= HI_C_RGB(0x9c,0x9c,0x9c),
			[CI_LIGHTBLUE] 	= HI_C_RGB(0xd0,0xc3,0xff),
			[CI_BROWN] 		= HI_C_RGB(0x60,0x72,0x03),
			[CI_PINK] 		= HI_C_RGB(0xff,0xa0,0xd0),
			[CI_YELLOW] 	= HI_C_RGB(0xd0,0xdd,0x8d),
			[CI_AQUA] 		= HI_C_RGB(0x72,0xff,0xd0),
		},
	},
	[1] = {
		.name = "NTSC 2",
		.color = {
			[CI_BLACK]		= HI_C_RGB(0x00,0x00,0x00),
			[CI_MAGENTA] 	= HI_C_RGB(0x9F,0x1B,0x48),
			[CI_DARKBLUE] 	= HI_C_RGB(0x48,0x32,0xEB),
			[CI_PURPLE] 	= HI_C_RGB(0xD6,0x43,0xFF),
			[CI_DARKGREEN]	= HI_C_RGB(0x19,0x75,0x44),
			[CI_GRAY1]		= HI_C_RGB(0x81,0x81,0x81),
			[CI_BLUE] 		= HI_C_RGB(0x36,0x92,0xFF),
			[CI_LIGHTBLUE]	= HI_C_RGB(0xB8,0x9E,0xFF),
			[CI_BROWN] 		= HI_C_RGB(0x49,0x65,0x00),
			[CI_ORANGE] 	= HI_C_RGB(0xD8,0x73,0x00),
			[CI_GRAY2] 		= HI_C_RGB(0x81,0x81,0x81),
			[CI_PINK] 		= HI_C_RGB(0xFB,0x8F,0xBC),
			[CI_GREEN] 		= HI_C_RGB(0x3C,0xCC,0x00),
			[CI_YELLOW] 	= HI_C_RGB(0xBC,0xD6,0x00),
			[CI_AQUA] 		= HI_C_RGB(0x6C,0xE6,0xB8),
			[CI_WHITE] 		= HI_C_RGB(0xF1,0xF1,0xF1),
		},
	},
	[2] = {
		.name = "Color Mega2",
		.color = {
			[CI_BLACK	] = HI_C_RGB(0x00,0x00,0x00),
			[CI_MAGENTA	] = HI_C_RGB(0xDB,0x1F,0x42),
			[CI_DARKBLUE] = HI_C_RGB(0x0C,0x11,0xA4),
			[CI_PURPLE	] = HI_C_RGB(0xDC,0x43,0xE1),
			[CI_DARKGREEN]= HI_C_RGB(0x1C,0x82,0x31),
			[CI_GRAY1	] = HI_C_RGB(0x63,0x63,0x63),
			[CI_BLUE	] = HI_C_RGB(0x39,0x3D,0xFF),
			[CI_LIGHTBLUE]= HI_C_RGB(0x7A,0xB3,0xFF),
			[CI_BROWN	] = HI_C_RGB(0x91,0x64,0x00),
			[CI_ORANGE	] = HI_C_RGB(0xFA,0x77,0x00),
			[CI_GRAY2	] = HI_C_RGB(0xB3,0xB3,0xB3),
			[CI_PINK	] = HI_C_RGB(0xFB,0xA5,0x93),
			[CI_GREEN	] = HI_C_RGB(0x40,0xDE,0x00),
			[CI_YELLOW	] = HI_C_RGB(0xFE,0xFE,0x00),
			[CI_AQUA	] = HI_C_RGB(0x67,0xFC,0xA3),
			[CI_WHITE	] = HI_C_RGB(0xFF,0xFF,0xFF),
		},
	},
	[3] = {
		.name = "Green",
		.mono_color = HI_C_RGB(0x14, 0xf5, 0x3c)
	},
	[4] = {
		.name = "Amber",
		.mono_color = HI_C_RGB(0xfd, 0xcf, 0x14),
	},
};

/*
 * All video mode colors. Note that this is not REALLY a color palette in this
 * state, instead, it is a color index in the palette that has been chosen by
 * the user... The set_video_mode function will synthetize the actual colors,
 * as well as the 'dim' variant use for artifacts.
 */
const mii_video_clut_t mii_base_clut = {
	.lores = {{
		[0x0] = CI_BLACK,	[0x1] = CI_MAGENTA,	[0x2] = CI_DARKBLUE,[0x3] = CI_PURPLE,
		[0x4] = CI_DARKGREEN,[0x5] = CI_GRAY1,	[0x6] = CI_BLUE,	[0x7] = CI_LIGHTBLUE,
		[0x8] = CI_BROWN,	[0x9] = CI_ORANGE,	[0xa] = CI_GRAY2,	[0xb] = CI_PINK,
		[0xc] = CI_GREEN,	[0xd] = CI_YELLOW,	[0xe] = CI_AQUA,	[0xf] = CI_WHITE,
		},{
		[0x0] = CI_BLACK,	[0x1] = CI_DARKBLUE,[0x2] = CI_DARKGREEN,[0x3] = CI_BLUE,
		[0x4] = CI_BROWN,	[0x5] = CI_GRAY2,	[0x6] = CI_GREEN,	[0x7] = CI_AQUA,
		[0x8] = CI_MAGENTA,	[0x9] = CI_PURPLE,	[0xa] = CI_GRAY1,	[0xb] = CI_LIGHTBLUE,
		[0xc] = CI_ORANGE,	[0xd] = CI_PINK,	[0xe] = CI_YELLOW,	[0xf] = CI_WHITE,
	} },
	.dhires = {
		[0x0] = CI_BLACK,	[0x1] = CI_MAGENTA,	[0x2] = CI_BROWN,	[0x3] = CI_ORANGE,
		[0x4] = CI_DARKGREEN,[0x5] = CI_GRAY1,	[0x6] = CI_GREEN,	[0x7] = CI_YELLOW,
		[0x8] = CI_DARKBLUE,[0x9] = CI_PURPLE,	[0xa] = CI_GRAY2,	[0xb] = CI_PINK,
		[0xc] = CI_BLUE,	[0xd] = CI_LIGHTBLUE,[0xe] = CI_AQUA,	[0xf] = CI_WHITE,
	},
	.hires = {
		CI_BLACK, CI_PURPLE, CI_GREEN, CI_GREEN, CI_PURPLE,
		CI_BLUE, CI_ORANGE, CI_ORANGE, CI_BLUE, CI_WHITE,
	},
#if 0
	.hires2 = {
		CI_BLACK, CI_GREEN, CI_PURPLE, CI_WHITE,
		CI_BLACK, CI_ORANGE, CI_BLUE, CI_WHITE,
	},
#endif
	.mono = { CI_BLACK, CI_WHITE },
};

/*
 * check if addr is in the current text page, including page2 switch --
 * this also works for lowres (and mixed mode)
 */
void
_mii_line_check_text_lores(
		struct mii_video_t *video,
		uint32_t 			sw,
		uint16_t 			addr)
{
	bool 	store80 = SWW_GETSTATE(sw, SW80STORE);
	bool 	page2 	= store80 ? 0 : SWW_GETSTATE(sw, SWPAGE2);
	uint16_t a = 0x400 + (0x400 * page2);

	// if addr is in the text/lores page, convert the addr into a line number
	// and mark that line as dirty. In this particular, case, we need to mark
	// 7 video lines as dirty obviously
	if (addr >= a && addr < a + 0x400) {
		a = addr - a;
		int line = _mii_addr_to_line_text_lores(a);
		if (line < 0)
			return;
		for (int i = line; i < line + 8; i++) {
			video->lines_dirty[i / 64] |= 1ULL << (i & 63);
		}
	}
}

/*
 * check if addr is in the current graphic page, including page2 switch
 * We don't have to care about dhires etc, as either bank would be same addresses
 *
 * This means in the unlikely case where code writes to the aux memory at the
 * same address as the main memory for that graphic mode, we will dirty lines
 * that don't need to be dirty, but it is a small price to pay for this
 * unusual case. Also, this would just have a slight impact on performance anyway.
 *
 * Also handle mixed mode, when mixed is on, check the bottom lines of text
 * for any changes
 */
void
_mii_line_check_hires_dires(
		struct mii_video_t *video,
		uint32_t 			sw,
		uint16_t 			addr)
{
	bool 	store80 = SWW_GETSTATE(sw, SW80STORE);
	bool 	page2 	= store80 ? 0 : SWW_GETSTATE(sw, SWPAGE2);
	bool	mixed 	= SWW_GETSTATE(sw, SWMIXED);
	uint16_t a = (0x2000 + (0x2000 * page2));

	if (addr >= a && addr < a + 0x2000) {
		a = addr - a;
		int hole = (a & 0x78) == 0x78;// (a & 0x7f) > 0x77;
		if (hole)
			return;
		int g = ((a >> 7) & 0x7);
		int g2 = (a >> 10) & 0x7;
		int gline = (a & 0x7f) / 40;
		int line = (gline * 64) + (g * 8) + g2;

		if (!mixed || line < MII_VIDEO_MIXED_LINE)
			video->lines_dirty[line / 64] |= 1ULL << (line & 63);
	}
	if (mixed) {
		a = 0x400 + (0x400 * page2);
		if (addr >= a && addr < a + 0x400) {
			a = addr - a;
			int line = _mii_addr_to_line_text_lores(a);
			if (line < MII_VIDEO_MIXED_LINE)
				return;
			for (int i = line; i < line + 8; i++) {
				video->lines_dirty[i / 64] |= 1ULL << (i & 63);
			}
		}
	}
}
