/*
 * mii_video_utils.h
 *
 * Copyright (C) 2023 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

// Forward declarations to avoid circular dependencies if possible,
// but including mii_video.h is safer for full definitions.
struct mii_video_t;
struct mii_bank_t;
struct mii_sw_t; // Assuming mii_sw.h defines this, needed for SWW_GETSTATE

// Include the main video header for types like mii_color_t, mii_video_clut_t etc.
#include "mii_video.h"
#include "mii_sw.h" // For SWW_GETSTATE macro

// Moved from mii_video.h as static inline
static inline uint8_t reverse4(uint8_t b) {
	b = (b & 0b0001) << 3 | (b & 0b0010) << 1 |
		(b & 0b0100) >> 1 | (b & 0b1000) >> 3;
	return b;
}
static inline uint8_t reverse8(uint8_t b) {
	b = reverse4(b) << 4 | reverse4(b >> 4);
	return b;
}
static inline uint16_t
_mii_line_to_video_addr(
		uint16_t addr,
		uint8_t line)
{
	addr += ((line & 0x07) << 10) |
				 (((line >> 3) & 7) << 7) |
					((line >> 6) << 5) | ((line >> 6) << 3);
	return addr;
}

/* get exactly 1 bits from position bit from the buffer */
static inline uint8_t
_mii_get_1bits(
		uint8_t * buffer,
		int bit)
{
	int in_byte = (bit) / 8;
	int in_bit 	= 7 - ((bit) % 8);
	uint8_t b = (buffer[in_byte] >> in_bit) & 1;
	return b;
}

static inline int
_mii_addr_to_line_text_lores(
		uint16_t a)	// ZERO based, not 0x400 based
{
	int hole = (a & 0x7f) > 0x77;
	if (hole)
		return -1;
	int group = ((a >> 7) & 0x7);
	int gline = (a & 0x7f) / 40;
	int line = (group + (gline * 8)) * 8;
	return line;
}

// Rendering functions (private to video subsystem)
void
_mii_line_render_dhires_mono(
		struct mii_video_t *video,
		uint32_t 			sw,
		struct mii_bank_t * main,
		struct mii_bank_t * aux );
void
_mii_line_render_dhires_color(
		struct mii_video_t *video,
		uint32_t 			sw,
		struct mii_bank_t * main,
		struct mii_bank_t * aux );
void
_mii_line_render_dhires_mixed(
		struct mii_video_t *video,
		uint32_t 			sw,
		struct mii_bank_t * main,
		struct mii_bank_t * aux );
void
_mii_line_render_hires(
		struct mii_video_t *video,
		uint32_t 			sw,
		struct mii_bank_t * main,
		struct mii_bank_t * aux );
void
_mii_line_render_text(
		struct mii_video_t *video,
		uint32_t 			sw,
		struct mii_bank_t * main,
		struct mii_bank_t * aux );
void
_mii_line_render_lores(
		struct mii_video_t *video,
		uint32_t 			sw,
		struct mii_bank_t * main,
		struct mii_bank_t * aux );

// Check functions (private to video subsystem)
void
_mii_line_check_text_lores(
		struct mii_video_t *video,
		uint32_t 			sw,
		uint16_t 			addr);
void
_mii_line_check_hires_dires(
		struct mii_video_t *video,
		uint32_t 			sw,
		uint16_t 			addr);
