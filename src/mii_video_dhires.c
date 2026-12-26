/*
 * mii_video_dhires.c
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
_mii_line_render_dhires_mono(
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

	const uint32_t clut[2] = {
			video->clut.mono[0],
			video->clut.mono[1] };
	for (int x = 0; x < 40; x++) {
		uint32_t ext = (mii_bank_peek(aux, a + x) & 0x7f) |
						((mii_bank_peek(main, a + x) & 0x7f) << 7);
		for (int bi = 0; bi < 14; bi++) {
			uint8_t pixel = (ext >> bi) & 1;
			uint32_t col = clut[pixel];
			*screen++ = col;
		}
	}
}

void
_mii_line_render_dhires_color(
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

	uint8_t bits[71] = { 0 };

	for (int x = 0; x < 80; x++) {
		uint8_t b = mii_bank_peek(x & 1 ? main : aux, a + (x / 2));
		// this reverse the 7 bits of each bytes into the bit buffer
		for (int i = 0; i < 7; i++) {
			int out_index = 2 + (x * 7) + i;
			int out_byte = out_index / 8;
			int out_bit = 7 - (out_index % 8);
			int bit = (b >> i) & 1;
			bits[out_byte] |= bit << out_bit;
		}
	}
	// destination pixels are offset by 2 pixels, so the image is centered
	// with an 'artifact' on the left and right side, seems to match pictures I've
	// seen on TFT screens.
	for (int i = 0, d = 2; i < 560; i++, d++) {
		const uint8_t pixel =
			(_mii_get_1bits(bits, i + 3) << (3 - ((d + 3) % 4))) +
			(_mii_get_1bits(bits, i + 2) << (3 - ((d + 2) % 4))) +
			(_mii_get_1bits(bits, i + 1) << (3 - ((d + 1) % 4))) +
			(_mii_get_1bits(bits, i) << (3 - (d % 4)));
		uint32_t col = video->clut.dhires[pixel];
		*screen++ = col;
	}
}

/*
 * Helper function to get a data bit from the 560-bit stream for DHGR Mixed mode
 */
static inline uint8_t
_mii_dhgr_mixed_get_stream_bit(
	uint16_t s,
	uint16_t base_addr, // line base address (a)
	mii_bank_t *main,
	mii_bank_t *aux)
{
	uint16_t x = s / 14;
	uint8_t bp = s % 14;
	bool is_main = bp >= 7;
	uint8_t bb = bp % 7;
	mii_bank_t *bank = is_main ? main : aux;
	uint16_t addr = base_addr + x;
	uint8_t byte_data = mii_bank_peek(bank, addr) & 0x7f;
	return (byte_data >> bb) & 1;
}

/*
 * Helper function to get the mode (0=mono, 1=color) for a quadruplet
 * for DHGR Mixed mode. Mode is determined by bit 7 of the byte containing
 * bit 0 of the quadruplet.
 */
static inline uint8_t
_mii_dhgr_mixed_get_quad_mode(
	uint16_t q,
	uint16_t base_addr, // line base address (a)
	mii_bank_t *main,
	mii_bank_t *aux)
{
	uint16_t s0 = q * 4; // Stream index of bit 0
	uint16_t x0 = s0 / 14;
	uint8_t bp0 = s0 % 14;
	bool is_main0 = bp0 >= 7;
	mii_bank_t *bank0 = is_main0 ? main : aux;
	uint16_t addr0 = base_addr + x0;
	uint8_t mode_byte = mii_bank_peek(bank0, addr0);
	return (mode_byte & 0x80) >> 7;
}

/*
 * http://underground2e.free.fr/Underground/Anim_Et_Graph/Extasie_Chat_Mauve_Reloaded/Extasie_Chat_Mauve_Reloaded.html
 * This is a "special mode" that uses teh normally unused 7th bit of the
 * byte to decide wether to render it as color, or as monochrome.
 */
void
_mii_line_render_dhires_mixed(
		struct mii_video_t *video,
		uint32_t 			sw,
		mii_bank_t * 		main,
		mii_bank_t * 		aux )
{
	bool page2 	= SWW_GETSTATE(sw, SW80STORE) ? 0 : SWW_GETSTATE(sw, SWPAGE2);
	uint16_t a = (0x2000 + (0x2000 * page2));
	uint32_t scratch_color = 0;

	video->base_addr = a;
	a = _mii_line_to_video_addr(a, video->line);
	video->line_addr = a;
	uint32_t * screen = video->pixels +
						(video->line * MII_VIDEO_WIDTH * 2);

	for (int p = 0; p < MII_VIDEO_WIDTH; p++) {
		uint16_t q = p / 4; // Quadruplet index
		uint8_t mode = _mii_dhgr_mixed_get_quad_mode(q, a, main, aux);

		if (mode == 1) { // Color mode
			// Only calculate color once per quadruplet
			if ((p % 4) == 0) {
				uint8_t bit0 = _mii_dhgr_mixed_get_stream_bit(
								q * 4 + 0, a, main, aux);
				uint8_t bit1 = _mii_dhgr_mixed_get_stream_bit(
								q * 4 + 1, a, main, aux);
				uint8_t bit2 = _mii_dhgr_mixed_get_stream_bit(
								q * 4 + 2, a, main, aux);
				uint8_t bit3 = _mii_dhgr_mixed_get_stream_bit(
								q * 4 + 3, a, main, aux);
				// Reverse the bit order for color index calculation
				uint8_t color_index = (bit0 << 3) | (bit1 << 2) |
								(bit2 << 1) | bit3;
				scratch_color = video->clut.dhires[color_index];
			}
			*screen++ = scratch_color;
		} else { // Monochrome mode
			uint8_t bit_index_in_quad = p % 4;
			uint8_t mono_bit_value = _mii_dhgr_mixed_get_stream_bit(
								q * 4 + bit_index_in_quad, a, main, aux);
			*screen++ = video->clut.mono[mono_bit_value];
		}
	}
}
