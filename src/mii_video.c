/*
 * mii_video.c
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
#include "minipt.h"


#if defined(__AVX2__)
#include <immintrin.h>
typedef uint32_t u32_v __attribute__((vector_size(32)));
#define VEC_ALIGN 31
#define VEC_ECOUNT 8
#else
#if defined(__SSE2__)
#include <emmintrin.h>
#endif
typedef uint32_t u32_v __attribute__((vector_size(16)));
#define VEC_ALIGN 15
#define VEC_ECOUNT 4
#endif

enum {
	// https://rich12345.tripod.com/aiivideo/vbl.html
	MII_VBL_DOWN_CYCLES 	= 12480,
	MII_VBL_UP_CYCLES 		= 4550,
	MII_VIDEO_H_CYCLES 		= 40,
	MII_VIDEO_HB_CYCLES 	= 25,
};

#define MII_VIDEO_MIXED_LINE 		(192 - (4 * 8))
// frequency of the blinking text, in frames. When that bit changes, we flash
#define MII_VIDEO_FLASH_FRAME_MASK 	0x10

// this is the bank video memory is read from. This differs from the AUX
// bank as it doesn't change when the Ramworks card bank is changed
#define MII_VIDEO_BANK MII_BANK_AUX_BASE

/*
 * Colors were lifted from
 * https://comp.sys.apple2.narkive.com/lTSrj2ZI/apple-ii-colour-rgb
 * and
 * https://www.mrob.com/pub/xapple2/colors.html
 */
#define HI_LUMA(r,g,b) \
		((uint8_t)(0.2126 * (r) + 0.7152 * (g) + 0.0722 * (b)))

#define HI_RGB(_r,_g,_b) (0xff000000 | ((_b) << 16) | ((_g) << 8) | (_r))
#define HI_C_RGB(_r,_g,_b)	(mii_color_t) \
		(0xff000000 | ((_b) << 16) | ((_g) << 8) | (_r))

#define HI_GET_RGB(_rgb, _r, _g, _b) { \
		(_r) = (_rgb) & 0xff; \
		(_g) = ((_rgb) >> 8) & 0xff; \
		(_b) = ((_rgb) >> 16) & 0xff; \
	}

/*
 * This return the correct line drawing function callback for the mode
 * and softswitches
 */
static mii_video_cb_t
_mii_video_get_line_render_cb(
		mii_video_t *video,
		uint32_t sw_state)
{
	mii_video_cb_t res = { 0 };

	bool	text 	= SWW_GETSTATE(sw_state, SWTEXT);
	bool 	col80 	= SWW_GETSTATE(sw_state, SW80COL);
	bool 	hires 	= SWW_GETSTATE(sw_state, SWHIRES);
	bool 	dhires 	= SWW_GETSTATE(sw_state, SWDHIRES);

	if (hires && !text && col80 && dhires) {
		uint8_t reg = video->an3_mode;
		if (reg == 3 || video->monochrome)
			res.render = _mii_line_render_dhires_mono;
		else if (reg == 2)
			res.render = _mii_line_render_dhires_mixed;
		else
			res.render = _mii_line_render_dhires_color;
		res.check = _mii_line_check_hires_dires;
	} else if (hires && !text) {
		res.render = _mii_line_render_hires;
		res.check = _mii_line_check_hires_dires;
	} else if (text) {
		res.render = _mii_line_render_text;
		res.check = _mii_line_check_text_lores;
	} else {
		res.render = _mii_line_render_lores;
		res.check = _mii_line_check_text_lores;
	}
	return res;
}

static void
_mii_video_mark_dirty(
		mii_video_t *video)
{
	video->frame_dirty = 1;
	video->lines_dirty[0] =
			video->lines_dirty[1] =
			video->lines_dirty[2] = -1LL;
}

/*
 * This is called when the video mode changes, and we need to update the
 * line drawing callback
 */
static void
_mii_video_mode_changed(
		mii_video_t *video,
		uint32_t sw_state)
{
	mii_video_cb_t res = _mii_video_get_line_render_cb(video, sw_state);
	if (res.render != video->line_cb.render) {
		video->line_cb = res;
		_mii_video_mark_dirty(video);
	}
}


/*
 * This is called when writes are made from outside the 6502 emulation, for
 * example the DMA from smartport. Otherwise you could BLOAD an image in video
 * ram and there would be no way of knowing if the addresses *were* in the video
 * ram. So this call is used by anything doing DMA (currently just smartport)
 */
void
mii_video_OOB_write_check(
		mii_t *mii,
		uint16_t addr,
		uint16_t size)
{
	for (int i = 0; i < size; i += 40)
		mii->video.line_cb.check(&mii->video, mii->sw_state, addr + i);
}

/*
 * This is the state machine to draw a line of the video output
 * All timings lifted from https://rich12345.tripod.com/aiivideo/vbl.html
 *
 * This is a 'protothread' basically cooperative scheduling using an
 * old compiler trick. It's not a real thread, but it's a way to
 * write code that looks like a thread, and is easy to read.
 * + pt_start macro starts the 'thread' (and return to last yield point).
 * + pt_yield() yields until the function is called again.
 * + pt_end() macro ends the thread.
 * Remeber you cannot have locals in the thread, they must be
 * static or global.
 * *everything* before the pt_start call is ran every time, so you can use
 * that to reload some sort of state, as here, were we get all the
 * video mode softswitches.
 *
 * This function is also a 'cycle timer' it returns the number of 6502
 * cycles to wait until being called again, so it mostly returns the
 * number of cycles until the next horizontal blanking between each lines,
 * but also the number of cycles until the next vertical blanking once
 * the last line is drawn.
 */
static uint64_t
mii_video_timer_cb(
		mii_t *mii,
		void *param)
{
	uint64_t res = MII_VIDEO_H_CYCLES * mii->speed;

	mii_bank_t * sw = &mii->bank[MII_BANK_SW];
	uint32_t 	sw_state = mii->sw_state;
	mii_bank_t * main = &mii->bank[MII_BANK_MAIN];
	mii_bank_t * aux = &mii->bank[MII_VIDEO_BANK];
	mii_video_t * video = &mii->video;

	pt_start(video->state);
	/*
		We 'cheat' and draw a whole line at a time, then 'wait' until
		horizontal blanking, then wait until vertical blanking.
	*/
	do {
		// 'clear' VBL flag. Flag is 0 during retrace
		mii_bank_poke(sw, SWVBL, 0x80);

		mii_video_line_drawing_cb line_drawing = video->line_cb.render;
		/* If we are in mixed mode past line 160, check if we need to
		 * switch from the 'main mode' callback to the text callback */
		if (video->line >= MII_VIDEO_MIXED_LINE) {
			bool	mixed	= SWW_GETSTATE(sw_state, SWMIXED);
			if (mixed) {
				uint32_t sw 	= sw_state;
				SWW_SETSTATE(sw, SWTEXT, 1);
				if (sw != sw_state)
					line_drawing = _mii_video_get_line_render_cb(video, sw).render;
			}
		}
		if (video->lines_dirty[video->line / 64] &
								(1ULL << (video->line & 63))) {
			line_drawing(video, sw_state, main, aux);

			uint32_t * screen = video->pixels +
								(video->line * MII_VIDEO_WIDTH * 2);
			uint32_t * l2 = screen + MII_VIDEO_WIDTH;

#if defined(__AVX2__)
			const __m256i mask = _mm256_set1_epi32(C_SCANLINE_MASK);
			// Process scanline using AVX GCC intrinsic
			for (int i = 0; i < MII_VIDEO_WIDTH; i += 8) {
				__m256i src = _mm256_loadu_si256((__m256i *)(screen + i));
				__m256i result = _mm256_and_si256(src, mask);
				_mm256_storeu_si256((__m256i *)(l2 + i), result);
			}
#elif defined(__SSE2__)
			const __m128i mask = _mm_set1_epi32(C_SCANLINE_MASK);
			// Process scanline using SSE GCC intrinsic
			for (int i = 0; i < MII_VIDEO_WIDTH; i += 4) {
				__m128i src = _mm_loadu_si128((__m128i *)(screen + i));
				__m128i result = _mm_and_si128(src, mask);
				_mm_storeu_si128((__m128i *)(l2 + i), result);
			}
#else
#if 1	// generic vector code -- NEON and wasm?
			const u32_v mask = C_SCANLINE_MASK - (u32_v){};	// broadcast
			for (int i = 0; i < MII_VIDEO_WIDTH; i += VEC_ECOUNT,
							screen += VEC_ECOUNT, l2 += VEC_ECOUNT) {
				u32_v s = *(u32_v *)screen;
				s &= mask;
				*(u32_v *)l2 = s;
			}
#else
			for (int i = 0; i < MII_VIDEO_WIDTH; i++)
				*l2++ = *screen++ & C_SCANLINE_MASK;
#endif
#endif

			video->lines_dirty[video->line / 64] &=
								~(1ULL << (video->line & 63));
			video->frame_dirty = 1;
#if MII_VIDEO_DEBUG_HEAPMAP
			video->video_hmap[video->line] = 0xff;
#endif
		}
		video->line++;
		if (video->line == 192) {
			video->line = 0;
			video->line_addr = video->base_addr;
			video->timer_max = MII_VIDEO_H_CYCLES;
			res = video->timer_max * mii->speed;
			pt_yield(video->state);
			mii_bank_poke(sw, SWVBL, 0x00);
			video->timer_max = MII_VBL_UP_CYCLES;
			res = video->timer_max * mii->speed;
			/*
			 * This is to handle the corner case where text screen has some
			 * blinking text, and we need to redraw the screen.
			 *
			 * We only check every 16 frames, so we don't waste time redrawing
			 * the screen every frame. Also, the alt char set needs to be off,
			 * as the blinking text is only in the main charset.
			 */
			uint32_t new_frame = video->frame_count + 1;
			if ((new_frame & MII_VIDEO_FLASH_FRAME_MASK) !=
					(video->frame_count & MII_VIDEO_FLASH_FRAME_MASK)) {
				if (!SW_GETSTATE(mii, SWALTCHARSET))
					_mii_video_mark_dirty(video);
			}
			video->frame_count = new_frame;
			pt_yield(video->state);
			// check if we need to switch the video mode, in case the UI switches
			// Color/mono palette etc
			mii->cpu.instruction_run = 0;	// stop current instruction run!
			if (video->frame_dirty)
				video->frame_seed++;
			video->frame_dirty = 0;
		} else {
			video->timer_max = MII_VIDEO_H_CYCLES + MII_VIDEO_HB_CYCLES;
			res = video->timer_max * mii->speed;
			pt_yield(video->state);
		}
	} while (1);
	pt_end(video->state);
	return res;
}

/*
 * TODO: this doesn't work yet. Don't get overexcited about this.
 * Or, get overexcited about this and fix it! :-)
 *
 * This is mostly how it's supposed to work anyway. Any 'read' access should
 * be able to deduce where the 'beam' is by looking at what the remaining
 * timer cycles are, and the current line.
 * And then deduce the exact position horizontally on the screen.
 *
 * But, it doesn't really work for now.
 */
uint8_t
mii_video_get_vapor(
		mii_t *mii)
{
	uint8_t res = 0;
	int64_t timer = mii_timer_get(mii, mii->video.timer_id);
	timer = timer / mii->speed;
	uint16_t addr = mii->video.line_addr;
	int64_t current = mii->video.timer_max - timer;
	addr += current - 25;
	res = mii_bank_peek(&mii->bank[MII_BANK_MAIN], addr);
//	printf("VAPOR %5ld/%5ld %04x->%04x %02x\n",
//			current, mii->video.timer_max, mii->video.line_addr, addr, res);
	return res;
}

bool
mii_access_video(
		mii_t *mii,
		uint16_t addr,
		uint8_t * byte,
		bool write)
{
	bool res = false;
	if (write)
		mii->video.line_cb.check(&mii->video, mii->sw_state, addr);
	mii_bank_t * sw = &mii->bank[MII_BANK_SW];
	switch (addr) {
		case SWALTCHARSETOFF:
		case SWALTCHARSETON:
			if (!write) break;
			res = true;
			SW_SETSTATE(mii, SWALTCHARSET, addr & 1);
			mii_bank_poke(sw, SWALTCHARSET, (addr & 1) << 7);
			// in case there is some blinking text, we need to redraw
			_mii_video_mark_dirty(&mii->video);
			break;
		case SWVBL:
		case SW80COL:
		case SWTEXT:
		case SWMIXED:
		case SWPAGE2:
		case SWHIRES:
		case SWALTCHARSET:
		case SWRDDHIRES:
			res = true;
			/* we OR the return flag, as the lower 7 bits are keyboard related */
			if (!write)
				*byte |= mii_bank_peek(sw, addr);
			break;
		case SWHIRESOFF:
		case SWHIRESON:
		//	res = true;	// we return false here, so generic SW code is called
			SW_SETSTATE(mii, SWHIRES, addr & 1);
			mii_bank_poke(sw, SWHIRES, (addr & 1) << 7);
			_mii_video_mode_changed(&mii->video, mii->sw_state);
			break;
		case SWPAGE2OFF:
		case SWPAGE2ON:
		//	res = true;	// we return false here, so generic SW code is called
			SW_SETSTATE(mii, SWPAGE2, addr & 1);
			mii_bank_poke(sw, SWPAGE2, (addr & 1) << 7);
			if (!write)
				*byte = mii_bank_peek(sw, SWPAGE2);
			// 80STORE completely changes the meaning of PAGE2
			if (!SW_GETSTATE(mii, SW80STORE)) {
				_mii_video_mode_changed(&mii->video, mii->sw_state);
				_mii_video_mark_dirty(&mii->video);
			}
		 	break;
		case SW80COLOFF:
		case SW80COLON:
			if (!write) break;
			res = true;
			SW_SETSTATE(mii, SW80COL, addr & 1);
			mii_bank_poke(sw, SW80COL, (addr & 1) << 7);
			_mii_video_mode_changed(&mii->video, mii->sw_state);
			break;
		case SWDHIRESOFF: 	//  0xc05f,
		case SWDHIRESON: { 	// = 0xc05e,
			res = true;
			mii_video_t * video = &mii->video;
			uint8_t an3 = !!mii_bank_peek(sw, SWAN3);
			bool an3_on = !!(addr & 1); // 5f is ON, 5e is OFF
			uint8_t reg = mii_bank_peek(sw, SWAN3_REGISTER);
			if (an3_on && !an3) {
				uint8_t bit = !SW_GETSTATE(mii, SW80COL);
				reg = ((reg << 1) | bit) & 3;
			//	printf("%s VIDEO 80:%d REG now %x\n", __func__, bit, reg);
				video->an3_mode = reg;
				mii_bank_poke(sw, SWAN3_REGISTER, reg);
			}
			mii_bank_poke(sw, SWAN3, an3_on ? 0x80 : 0);
		//	printf("DHRES IS %s mode:%d\n", (addr & 1) ? "OFF" : "ON ", reg);
			SW_SETSTATE(mii, SWDHIRES, !(addr & 1));
			mii_bank_poke(sw, SWRDDHIRES, (!(addr & 1)) << 7);
			_mii_video_mark_dirty(video);
			_mii_video_mode_changed(&mii->video, mii->sw_state);
		}	break;
		case SWTEXTOFF:
		case SWTEXTON:
			res = true;
			SW_SETSTATE(mii, SWTEXT, addr & 1);
			mii_bank_poke(sw, SWTEXT, (addr & 1) << 7);
			_mii_video_mode_changed(&mii->video, mii->sw_state);
			if (!write)
				*byte = mii_video_get_vapor(mii);
			break;
		case SWMIXEDOFF:
		case SWMIXEDON:
			res = true;
			SW_SETSTATE(mii, SWMIXED, addr & 1);
			mii_bank_poke(sw, SWMIXED, (addr & 1) << 7);
			_mii_video_mode_changed(&mii->video, mii->sw_state);
			if (!write)
				*byte = mii_video_get_vapor(mii);
			break;
	}
	return res;
}

/*
 * This is mostly a debug function, to be able to 'force' a full screen
 * refresh, for example when the emulator is paused, and you want to see
 * the screen 'as it is' for example if you poke memory while debugging.
 */
void
mii_video_full_refresh(
		mii_t *mii)
{
	_mii_video_mark_dirty(&mii->video);

	if (mii->state == MII_RUNNING)
		return;

	mii_bank_t * sw = &mii->bank[MII_BANK_SW];
	_mii_video_mark_dirty(&mii->video);
	do {
		mii_video_timer_cb(mii, NULL);
	} while (mii_bank_peek(sw, SWVBL));
	do {
		mii_video_timer_cb(mii, NULL);
	} while (!mii_bank_peek(sw, SWVBL));
}

void
mii_video_init(
	mii_t *mii)
{
	mii_video_t * video = &mii->video;
	video->rom = mii_rom_get(
			mii->emu == MII_EMU_IIC ? "iic_video" : "iiee_video");
	mii->video.timer_id = mii_timer_register(mii,
				mii_video_timer_cb, NULL, MII_VIDEO_H_CYCLES, __func__);
	// start the DHRES in color
	mii_bank_t * sw = &mii->bank[MII_BANK_SW];
	mii_bank_poke(sw, SWAN3_REGISTER, 1);
	_mii_video_mode_changed(&mii->video, mii->sw_state);
	mii_video_set_mode(mii, 0);
}

typedef struct {
	double r,g,b; 	// a fraction between 0 and 1
} frgb_t;

typedef struct {
	double h;		// angle in degrees
	double s,v;		// a fraction between 0 and 1
} fhsv_t;

static fhsv_t
rgb2hsv(frgb_t in)
{
	fhsv_t out;
	double min, max, delta;

	min = in.r < in.g ? in.r : in.g;
	min = min < in.b ? min : in.b;
	max = in.r > in.g ? in.r : in.g;
	max = max > in.b ? max : in.b;

	out.v = max; // v
	delta = max - min;
	if (delta < 0.00001) {
		out.s = 0;
		out.h = 0; // undefined, maybe nan?
		return out;
	}
	if (max > 0.0) { // NOTE: if Max is == 0, this divide would cause a crash
		out.s = (delta / max); // s
	} else {
		// if max is 0, then r = g = b = 0
		// s = 0, h is undefined
		out.s = 0.0;
		out.h = NAN; // its now undefined
		return out;
	}
	if (in.r >= max) // > is bogus, just keeps compilor happy
		out.h = (in.g - in.b) / delta; // between yellow & magenta
	else if (in.g >= max)
		out.h = 2.0 + (in.b - in.r) / delta; // between cyan & yellow
	else
		out.h = 4.0 + (in.r - in.g) / delta; // between magenta & cyan
	out.h *= 60.0; // degrees
	if (out.h < 0.0)
		out.h += 360.0;
	return out;
}

static frgb_t
hsv2rgb(fhsv_t in)
{
	double hh, p, q, t, ff;
	long i;
	frgb_t out;

	if (in.s <= 0.0) {
		out.r = out.g = out.b = in.v;
		return out;
	}
	hh = in.h;
	if (hh >= 360.0) {
		hh = 0.0;
	}
	hh /= 60.0;
	i = (long)hh;
	ff = hh - i;
	p = in.v * (1.0 - in.s);
	q = in.v * (1.0 - (in.s * ff));
	t = in.v * (1.0 - (in.s * (1.0 - ff)));

	switch (i) {
		case 0: out.r = in.v; out.g = t; out.b = p; break;
		case 1: out.r = q; out.g = in.v; out.b = p; break;
		case 2: out.r = p; out.g = in.v; out.b = t; break;
		case 3: out.r = p; out.g = q; out.b = in.v; break;
		case 4: out.r = t; out.g = p; out.b = in.v; break;
		case 5:
		default: out.r = in.v; out.g = p; out.b = q; break;
	}
	return out;
}

/*
 * Takes a RGB color, and a base color, and returns a color that is
 * the same luminance as the RGB color, but with the hue of the base color
 * This is not an exact formula, and there are some chroma drifts, but it
 * will do for now.
 */
static inline uint32_t
_mii_rgb_to_lumed_color(
		uint32_t rgb,
		uint32_t base)
{
#if 0
	uint8_t r, g, b;
	HI_GET_RGB(rgb, r, g, b);
	uint8_t br, bg, bb;
	HI_GET_RGB(base, br, bg, bb);
	frgb_t in = { r / 255.0, g / 255.0, b / 255.0 };
	frgb_t base_in = { br / 255.0, bg / 255.0, bb / 255.0 };
	fhsv_t hsv = rgb2hsv(in);
	fhsv_t base_hsv = rgb2hsv(base_in);
	fhsv_t n = base_hsv;
	n.v *= hsv.v;
	frgb_t out = hsv2rgb(n);
	r = out.r * 255;
	g = out.g * 255;
	b = out.b * 255;
	return HI_RGB(r, g, b);
#else
	uint8_t r, g, b;
	HI_GET_RGB(rgb, r, g, b);
	uint8_t l = HI_LUMA(r, g, b);
	if (l == 0)
		return HI_RGB(0,0,0);
	uint8_t br, bg, bb;
	HI_GET_RGB(base, br, bg, bb);
//	uint8_t bl = HI_LUMA(br, bg, bb);
	r = (br * l) / 255;
	g = (bg * l) / 255;
	b = (bb * l) / 255;
	rgb = HI_RGB(r, g, b);
	return rgb;
#endif
}

/*
 * All this kitchen mess is to implement a 'palette' system, where we can
 * cycle through different color palettes. The palettes are defined in the
 * palettes array, and the mii_video_set_mode() function is used to switch
 * between them.
 *
 * It calculates a 'dimmed' version of the colors, and stores them in the
 * clut_low structure, the 'dimmed' colors are used for creating artifacts.
 */
void
mii_video_set_mode(
		mii_t *mii,
		uint8_t mode)
{
	mii_video_t * video = &mii->video;
	// used to implement cycling through palettes
	if (mode >= MII_VIDEO_PALETTE_COUNT)
		mode = 0;
//	printf("%s mode %d\n", __func__, mode);
	video->color_mode = mode;
	mii_video_clut_t * clut = &video->clut;

	uint32_t base = palettes[mode].mono_color;
	video->monochrome = base != 0;
	if (video->monochrome) {
		// convert one set of RGB colors to monochrome. arbitrarily 0
		const mii_palette_t * pal = &palettes[0];
		// base CLUT is using color *indexes* in the palette we picked
		for (uint i = 0; i < sizeof(clut->colors) / sizeof(clut->colors[0]); i++)
			clut->colors[i] = pal->color[mii_base_clut.colors[i]];
		for (uint i = 0; i < sizeof(clut->colors) / sizeof(clut->colors[0]); i++) {
			clut->colors[i] = _mii_rgb_to_lumed_color(
									pal->color[mii_base_clut.colors[i]], base);
		}
		// now calculate a new lores color table, with dimmer colors
		uint8_t br, bg, bb;
		HI_GET_RGB(base, br, bg, bb);
		frgb_t base_in = { br / 255.0, bg / 255.0, bb / 255.0 };
		fhsv_t base_hsv = rgb2hsv(base_in);
		base_hsv.v /= 2.0;
		frgb_t out = hsv2rgb(base_hsv);
		br = out.r * 255;
		bg = out.g * 255;
		bb = out.b * 255;
		base = HI_RGB(br, bg, bb);

		clut = &video->clut_low;
		*clut = video->clut;

		for (uint i = 0; i < sizeof(clut->colors) / sizeof(clut->colors[0]); i++) {
			clut->colors[i] = _mii_rgb_to_lumed_color(
								clut->colors[i], base);
		}
	} else {
		const mii_palette_t * pal = &palettes[mode];
		// base CLUT is using color *indexes* in the palette we picked
		for (uint i = 0; i < sizeof(clut->colors) / sizeof(clut->colors[0]); i++)
			clut->colors[i] = pal->color[mii_base_clut.colors[i]];
		clut = &video->clut_low;
		*clut = video->clut;

		for (uint i = 0; i < sizeof(clut->colors) / sizeof(clut->colors[0]); i++) {
			uint8_t br, bg, bb;
			HI_GET_RGB(clut->colors[i], br, bg, bb);
			frgb_t base_in = { br / 255.0, bg / 255.0, bb / 255.0 };
			fhsv_t base_hsv = rgb2hsv(base_in);
			base_hsv.s *= 0.75;
			base_hsv.v *= 0.75;
			frgb_t out = hsv2rgb(base_hsv);
			br = out.r * 255;
			bg = out.g * 255;
			bb = out.b * 255;
			clut->colors[i] = HI_RGB(br, bg, bb);
		}
	}
	mii_video_full_refresh(mii);
}


static void
_mii_mish_video(
		void * param,
		int argc,
		const char * argv[])
{
	mii_t * mii = param;
	mii_video_t * video = &mii->video;

	if (!argv[1]) {
		printf("VIDEO mode %d\n", video->color_mode);
		printf(" ROM %s (%s)\n", video->rom->name, video->rom->description);
		printf(" ROM bank %s\n", video->rom_bank ? "ON" : "OFF");
		printf(" AN3 mode %d\n", video->an3_mode);
		printf(" Monochrome %s\n", video->monochrome ? "ON" : "OFF");
		return;
	}
	if (!strcmp(argv[1], "clut")) {
		for (int i = 0; i < 16; i++) {
			printf("%01x: %08x %08x %08x\n", i,
					video->clut.lores[0][i],
					video->clut.lores[1][i],
					video->clut.dhires[i]);
		}
		return;
	}
	if (!strcmp(argv[1], "color")) {
		mii_bank_t * sw = &mii->bank[MII_BANK_SW];
		uint8_t reg = mii_bank_peek(sw, SWAN3_REGISTER);
		printf("AN3 REG %d -> %d\n", reg, 1);
		video->an3_mode = 1;
		mii_bank_poke(sw, SWAN3_REGISTER, 1);
		_mii_video_mode_changed(video, mii->sw_state);
		mii_video_full_refresh(mii);
		return;
	}
	if (!strcmp(argv[1], "mono")) {
		mii_bank_t * sw = &mii->bank[MII_BANK_SW];
		uint8_t reg = mii_bank_peek(sw, SWAN3_REGISTER);
		printf("AN3 REG %d -> %d\n", reg, 0);
		video->an3_mode = 3;
		mii_bank_poke(sw, SWAN3_REGISTER, 0);
		_mii_video_mode_changed(video, mii->sw_state);
		mii_video_full_refresh(mii);
		return;
	}
	if (!strcmp(argv[1], "dirty")) {
		_mii_video_mode_changed(video, mii->sw_state);
		mii_video_full_refresh(mii);
		return;
	}
	if (!strcmp(argv[1], "rom")) {
		const char * name = argv[2];
		mii_rom_t * rom = mii_rom_get_class(NULL, "video");
		while (rom && rom->name) {
			if (name && !strcmp(rom->name, name)) {
				printf("ROM set to %s (%s)\n", rom->name, rom->description);
				mii->video.rom = rom;
				mii_video_full_refresh(mii);
				return;
			} else if (!name) {
				printf("ROM %s (%s)\n", rom->name, rom->description);
			}
			rom = SLIST_NEXT(rom, self);
		}
		fprintf(stderr, "ROM %s not found\n", name);
		return;
	}
	if (!strcmp(argv[1], "bank")) {
		// toggle video_bank and display wether it will do anything with this ROM
		if (video->rom->len > (4*1024)) {
			video->rom_bank = !video->rom_bank;
			printf("ROM %s alternative bank %s\n",
					video->rom->name,
					video->rom_bank ? "ON" : "OFF");
			mii_video_full_refresh(mii);
		} else {
			printf("Video rom %s doesn't have alternative charsets\n",
					video->rom->name);
		}
		return;
	}
#ifdef TRACE
	if (!strcmp(argv[1], "trace")) {
		_trace = 1;
		mii_video_full_refresh(mii);
		_trace = 0;
		return;
	}
#endif
	fprintf(stderr, "Unknown video command %s\n", argv[1]);

	// print usage
	fprintf(stderr, "video: test patterns generator\n");
	fprintf(stderr, " <default>: dump color tables\n");
	fprintf(stderr, " list: dump color tables\n");
	fprintf(stderr, " color: set color mode\n");
	fprintf(stderr, " mono: set mono mode\n");
	fprintf(stderr, " dirty: force full refresh\n");
	fprintf(stderr, " rom <name>: set video rom\n");
	fprintf(stderr, " bank: toggle video rom bank\n");
}

#include "mish.h"

MISH_CMD_NAMES(video, "video");
MISH_CMD_HELP(video,
		"video: test patterns generator",
		" <default>: dump color tables",
		" rom [<name>]: set (or list) video roms",
		" bank: toggle video rom bank (if rom is > 4k)",
		" clut: dump color tables",
		" color: set color mode",
		" mono: set mono mode",
		" dirty: force full refresh"
		);
MII_MISH(video, _mii_mish_video);
