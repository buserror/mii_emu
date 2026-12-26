/*
 * mii_mish.c
 *
 * Copyright (C) 2023 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <fcntl.h>
#include <unistd.h>

#include "mii.h"
#include "mii_net.h"
#include "mii_bank.h"
#include "mii_sw.h"
#include "mii_65c02_ops.h"
#include "mii_65c02_disasm.h"
#include "mii_rom.h"

void
mii_hexdump(
		const char * prompt,
		unsigned int display_offset,
		const void *buffer,
		unsigned int len)
{
	const uint8_t *buf = buffer;
	static const char *hex = "0123456789abcdef";
	char line[80];
	unsigned int o = 0;
	const int line_l = 16;
	if (prompt)
		printf("%s (%d/0x%x):\n", prompt, len, len);
	for (unsigned int i = 0; i < len; ) {
		memset(line, ' ', 80 - 1);
		char *dst = line;
		char *txt = dst + (line_l * 3);
		unsigned int so = o;
		for (int c = 0; c < line_l && i < len; c++, i++, o++) {
			uint8_t b = *buf++;
			*dst++ = hex[b >> 4];
			*dst++ = hex[b & 0xf];
			dst++; // space
			*txt++ = b < ' ' || b > 126 ? '.' : b;
		}
		*txt = 0;
		printf("%04x: %s\n", display_offset + so, line);
	}
}

static const char * apple2_charset =
"@ABCDEFGHIJKLMNO"
"PQRSTUVWXYZ[\\]^_"
" !\"#$%&'()*+,-./"
"0123456789:;<=>?"
"@ABCDEFGHIJKLMNO"
"PQRSTUVWXYZ[\\]^_"
"`abcdefghijklmno"
"pqrstuvwxyz{|}~";


static uint16_t
_mii_text_line_addr(
		int line,
		bool page2)
{
	uint16_t a = 0x400 + (0x400 * page2);
	a += ((line & 0x07) << 7) | ((line >> 3) << 5) | ((line >> 3) << 3);
	return a;
}

static void
_mii_text_read_row(
		mii_t * mii,
		uint16_t addr,
		bool col80,
		bool altset,
		char * text,
		char * attrs)
{
	mii_bank_t * main = &mii->bank[MII_BANK_MAIN];
	mii_bank_t * aux = &mii->bank[MII_BANK_AUX_BASE];
	int count = 40 + (40 * col80);
	for (int x = 0; x < count; x++) {
		uint8_t c = col80 ?
				mii_bank_peek(x & 1 ? main : aux, addr + (x >> 1)) :
				mii_bank_peek(main, addr + x);
		char attr = 'N';
		char ch;
		if (!(c & 0x80)) {
			/* On the IIe, $40-$5F flashes (or is MouseText when
			 * ALTCHARSET is on); $60-$7F is inverse lowercase. */
			if (c >= 0x40 && c <= 0x5f)
				attr = altset ? 'M' : 'F';
			else
				attr = 'I';
		}
		if (attr == 'M')
			ch = '?';
		else
			ch = apple2_charset[c & 0x7f];
		text[x] = ch;
		attrs[x] = attr;
	}
	text[count] = 0;
	attrs[count] = 0;
}

static void
_mii_text_emit_attr(
		char attr)
{
	switch (attr) {
		case 'I': fputs("\033[7m", stdout); break;
		case 'F': fputs("\033[5;7m", stdout); break;
		default: fputs("\033[0m", stdout); break;
	}
}

static void
_mii_text_json_string(
		const char * s)
{
	putchar('"');
	for (; *s; s++) {
		unsigned char c = *s;
		switch (c) {
			case '"': fputs("\\\"", stdout); break;
			case '\\': fputs("\\\\", stdout); break;
			case '\b': fputs("\\b", stdout); break;
			case '\f': fputs("\\f", stdout); break;
			case '\n': fputs("\\n", stdout); break;
			case '\r': fputs("\\r", stdout); break;
			case '\t': fputs("\\t", stdout); break;
			default:
				if (c < 0x20)
					printf("\\u%04x", c);
				else
					putchar(c);
				break;
		}
	}
	putchar('"');
}

static void
_mii_text_usage(void)
{
	printf("text: show the Apple II text page\n");
	printf(" <default>: 24 lines, auto 40/80 columns, reverse video shown\n");
	printf(" json: machine-readable JSON with text and attribute grids\n");
	printf(" addr|-a: prefix each line with its hex memory address\n");
	printf(" 40|80: override column mode\n");
	printf(" page1|page2: choose the text page to display\n");
	printf(" help: this help\n");
}

void
_mii_mish_text(
		void * param,
		int argc,
		const char * argv[])
{
	mii_t * mii = param;
	bool sw80col = SW_GETSTATE(mii, SW80COL);
	bool swpage2 = SW_GETSTATE(mii, SWPAGE2);
	bool sw80store = SW_GETSTATE(mii, SW80STORE);
	bool swaltset = SW_GETSTATE(mii, SWALTCHARSET);
	bool col80 = sw80col;
	bool page2 = sw80store ? 0 : swpage2;
	bool altset = swaltset;
	bool json = false;
	bool show_addr = false;

	for (int i = 1; i < argc; i++) {
		const char * arg = argv[i];
		if (!strcmp(arg, "json") || !strcmp(arg, "-j"))
			json = true;
		else if (!strcmp(arg, "addr") || !strcmp(arg, "-a"))
			show_addr = true;
		else if (!strcmp(arg, "40"))
			col80 = false;
		else if (!strcmp(arg, "80"))
			col80 = true;
		else if (!strcmp(arg, "page1"))
			page2 = false;
		else if (!strcmp(arg, "page2"))
			page2 = true;
		else if (!strcmp(arg, "help") || !strcmp(arg, "-h") ||
				!strcmp(arg, "--help")) {
			_mii_text_usage();
			return;
		} else {
			printf("text: unknown argument '%s'\n", arg);
			_mii_text_usage();
			return;
		}
	}
	int count = 40 + (40 * col80);
	if (json) {
		char lines[24][81];
		char attrs[24][81];
		for (int li = 0; li < 24; li++) {
			uint16_t a = _mii_text_line_addr(li, page2);
			_mii_text_read_row(mii, a, col80, altset,
								lines[li], attrs[li]);
		}
		printf("{\n");
		printf("  \"columns\": %d,\n", count);
		printf("  \"rows\": 24,\n");
		printf("  \"page\": %d,\n", page2 ? 2 : 1);
		printf("  \"softswitches\": {\n");
		printf("    \"80col\": %s,\n", sw80col ? "true" : "false");
		printf("    \"page2\": %s,\n", swpage2 ? "true" : "false");
		printf("    \"80store\": %s,\n", sw80store ? "true" : "false");
		printf("    \"altcharset\": %s\n", swaltset ? "true" : "false");
		printf("  },\n");
		printf("  \"lines\": [\n");
		for (int li = 0; li < 24; li++) {
			printf("    ");
			_mii_text_json_string(lines[li]);
			printf("%s\n", li < 23 ? "," : "");
		}
		printf("  ],\n");
		printf("  \"attrs\": [\n");
		for (int li = 0; li < 24; li++) {
			printf("    ");
			_mii_text_json_string(attrs[li]);
			printf("%s\n", li < 23 ? "," : "");
		}
		printf("  ]\n");
		printf("}\n");
		return;
	}
	for (int li = 0; li < 24; li++) {
		uint16_t a = _mii_text_line_addr(li, page2);
		char text[81];
		char attrs[81];
		_mii_text_read_row(mii, a, col80, altset, text, attrs);
		if (show_addr)
			printf("%04x: ", a);
		char current = 'N';
		for (int x = 0; x < count; x++) {
			if (attrs[x] != current) {
				_mii_text_emit_attr(attrs[x]);
				current = attrs[x];
			}
			putchar(text[x]);
		}
		if (current != 'N')
			fputs("\033[0m", stdout);
		putchar('\n');
	}
}

static void
_mii_mish_cmd(
		void * param,
		int argc,
		const char * argv[])
{
	const char * state[] = {
			"INIT", "RUNNING", "STOPPED", "STEP", "TERMINATE"};
	mii_t * mii = param;
	if (!argv[1]) {
show_state:
		printf("mii: %s Target speed: %.3fMHz\n",
				state[mii->state], mii->speed);
		mii_dump_run_trace(mii);
		mii_dump_trace_state(mii);

		for (int i = 0; mii_sw_names[i]; i++) {
			char buf[32];
			sprintf(buf, "%s:%d", mii_sw_names[i],
					!!(mii->sw_state & (1 << i)));
			printf("%-13.13s%s", buf, !((i+1) % 6) ? "\n" : " ");
		}
		printf("\n");
		printf("RGB Video Mode: %d\n", mii->video.color_mode);
		return;
	}
	if (!strcmp(argv[1], "reset")) {
		mii_reset(mii, 0);
		return;
	}
	if (!strcmp(argv[1], "rgb")) {
		if (argc < 3) {
			printf("rgb: missing argument\n");
			return;
		}
		uint8_t val = strtol(argv[2], NULL, 16);
		mii_video_set_mode(mii, val);
		return;
	}

	if (!strcmp(argv[1], "mem")) {
		printf("mii: memory map:\n");
		for (int i = 0; i < MII_BANK_COUNT; i++)
			printf("%0d:%s ", i, mii->bank[i].name);
		printf("\n");
		for (int i = 0; i < 16; i++) {
			printf("%02x: ", i * 16);
			for (int j = 0; j < 16; j++)
				printf("%d:%d ", mii->mem[(i * 16) + j].read,
					mii->mem[(i * 16) + j].write);
			printf("\n");
		}
		return;
	}
	if (!strcmp(argv[1], "analog")) {
		printf("analog: %3d %3d %3d %3d\n", mii->analog.v[0].value,
				mii->analog.v[1].value, mii->analog.v[2].value,
				mii->analog.v[3].value);
		return;
	}
	if (!strcmp(argv[1], "trace")) {
		mii->trace_cpu = !mii->trace_cpu;
		printf("trace_cpu %d\n", mii->trace_cpu);
		return;
	}
	if (!strcmp(argv[1], "poke")) {
		if (argc < 4) {
			printf("poke: missing argument\n");
			return;
		}
		uint16_t addr = strtol(argv[2], NULL, 16);
		uint8_t val = strtol(argv[3], NULL, 16);
		mii_mem_access(mii, addr, &val, true, true);
		return;
	}
	if (!strcmp(argv[1], "peek")) {
		if (argc < 3) {
			printf("peek: missing argument\n");
			return;
		}
		uint16_t addr = strtol(argv[2], NULL, 16);
		uint8_t val;
		mii_mem_access(mii, addr, &val, false, true);
		printf("%04x: %02x\n", addr, val);
		return;
	}
	if (!strcmp(argv[1], "speed")) {
		if (argc < 3) {
			printf("speed: missing argument\n");
			return;
		}
		float speed = atof(argv[2]);
		if (speed < 0.1 || speed > 30.0) {
			printf("speed: speed must be between 0.0 and 30.0\n");
			return;
		}
		mii->speed = speed;
		printf("speed: %.3fMHz\n", speed);
		return;
	}
	if (!strcmp(argv[1], "stop")) {
		mii->state = MII_STOPPED;
		goto show_state;
	}
	if (!strcmp(argv[1], "quit") || !strcmp(argv[1], "exit")) {
		mii->state = MII_TERMINATE;
		printf("mii: terminating\n");
		return;
	}
	if (!strcmp(argv[1], "timers")) {
		uint64_t timer = mii->timer.map;
		printf("mii: %d cycle timers\n", __builtin_popcountll(timer));
		while (timer) {
			int i = ffsll(timer) - 1;
			timer &= ~(1ull << i);
			printf("%2d: %8ld %s\n", i, mii->timer.timers[i].when,
					mii->timer.timers[i].name);
		}
		return;
	}
	if (!strcmp(argv[1], "roms")) {
		mii_rom_t * rom = mii_rom_get(NULL);
		while (rom) {
			printf("rom: %-20s %-12s %7d %s\n", rom->name, rom->cls,
					rom->len, rom->description);
			rom = SLIST_NEXT(rom, self);
		}
		return;
	}
	if (!strcmp(argv[1], "irq")) {
		uint16_t irq = mii->irq.map;
		printf("mii: %d IRQs\n", __builtin_popcount(irq));
		for (int i = 0; i < 16; i++) {
			if (irq & (1 << i))
				printf("%2d: %-10s %6d\n", i,
					mii->irq.irq[i].name, mii->irq.irq[i].count);
		}
		return;
	}
	printf("mii: unknown command %s\n", argv[1]);
}

void
_mii_mish_bp(
		void * param,
		int argc,
		const char * argv[])
{
	mii_t * mii = param;
	if (!argv[1] || !strcmp(argv[1], "list")) {
		printf("breakpoints: map %04x\n", mii->debug.bp_map);
		for (int i = 0; i < (int)sizeof(mii->debug.bp_map)*8; i++) {
			printf("%2d %c %04x %c%c%c size:%2d\n", i,
					(mii->debug.bp_map & (1 << i)) ? '*' : ' ',
					mii->debug.bp[i].addr,
					(mii->debug.bp[i].kind & MII_BP_R) ? 'r' : '-',
					(mii->debug.bp[i].kind & MII_BP_W) ? 'w' : '-',
					(mii->debug.bp[i].kind & MII_BP_STICKY) ? 's' : '-',
					mii->debug.bp[i].size);
		}
		return;
	}
	const char *p = argv[1];
	if (p[0] == '+') {
		p++;
		int addr = strtol(p, NULL, 16);
		int kind = 0;
		if (strchr(p, 'r'))
			kind |= MII_BP_R;
		if (strchr(p, 'w'))
			kind |= MII_BP_W;
		if (strchr(p, 's'))
			kind |= MII_BP_STICKY;
		if (!kind || kind == MII_BP_STICKY)
			kind |= MII_BP_R;
		int size = 1;
		if (argv[2])
			size = strtol(argv[2], NULL, 16);
		if (!size) size++;
		for (int i = 0; i < (int)sizeof(mii->debug.bp_map)*8; i++) {
			if (!(mii->debug.bp_map & (1 << i)) || mii->debug.bp[i].addr == addr) {
				mii->debug.bp_map |= 1 << i;
				mii->debug.bp[i].addr = addr;
				mii->debug.bp[i].kind = kind;
				mii->debug.bp[i].size = size;
				printf("breakpoint %d set at %04x size %d\n", i, addr, size);
				break;
			}
		}
		return;
	}
	if (p[0] == '-') {
		p++;
		int idx = strtol(p, NULL, 10);
		if (idx >= 0 && idx < 7) {
			mii->debug.bp_map &= ~(1 << idx);
			printf("breakpoint %d cleared\n", idx);
		}
	}
}


static void
_mii_mish_il(
		void * param,
		int argc,
		const char * argv[])
{
	static uint16_t addr = 0x800;
	if (argv[1]) {
		addr = strtol(argv[1], NULL, 16);
		if (addr >= 0xffff)
			addr = 0xfff0;
	}
	mii_t * mii = param;

	for (int li = 0; li < 20; li++) {
		uint8_t op[16];
		for (int bi = 0; bi < 4; bi++)
			mii_mem_access(mii, addr + bi, op + bi, false, false);
		char dis[64];
		addr += mii_cpu_disasm_one(op, addr, dis, sizeof(dis),
					MII_DUMP_DIS_PC | MII_DUMP_DIS_DUMP_HEX);
		printf("%s\n", dis);
	}
}


static void
_mii_mish_mm(
		void * param,
		int argc,
		const char * argv[])
{
	static uint32_t addr = 0x800;
	if (argv[1]) {
		if (!strcmp(argv[1], "help")) {
			printf("mb/w/a [addr] : Dump memory for raw banks\n");
			printf("  Banks: ");
			const char * mii_bank_names[] = {
				[MII_BANK_MAIN] 		= "main",
				[MII_BANK_BSR] 			= "bsr",
				[MII_BANK_BSR_P2] 		= "bsr_p2",
				[MII_BANK_AUX_BASE] 	= "aux_base",
				[MII_BANK_AUX] 			= "aux",
				[MII_BANK_AUX_BSR] 		= "aux_bsr",
				[MII_BANK_AUX_BSR_P2] 	= "aux_bsr_p2",
				[MII_BANK_ROM] 			= "rom",
				[MII_BANK_CARD_ROM] 	= "card_rom",
				[MII_BANK_SW] 			= "sw",
				NULL,
			};
			for (int i = 0; mii_bank_names[i]; i++)
				printf("%02x:%s ", i, mii_bank_names[i]);
			printf("\n");
			return;
		}
		addr = strtol(argv[1], NULL, 16);
		if (addr > (MII_BANK_COUNT << 16))
			addr = 0x00fff0;
	}
	mii_t * mii = param;
	int bi = (addr >> 16) & 0xf;
	if (bi >= MII_BANK_COUNT) {
		printf("mii: invalid bank index %02x (0:%x)\n", bi, MII_BANK_COUNT);
		return;
	}
	//addr &= 0xffff;
	mii_bank_t * bank = &mii->bank[bi];
//	addr -= bank->base;
	if (!strcmp(argv[0], "mm")) {
		printf("%s %04x\n", bank->name, addr);
		for (int i = 0; i < 8; i++) {
			printf("%06x: ", addr);
			for (int j = 0; j < 16; j++, addr++)
				printf("%02x ", mii_bank_peek(bank, addr & 0xffff));
			printf("\n");
		}
		return;
	}
	if (!strcmp(argv[0], "mb")) {
		printf("%s: %06x: ", bank->name, addr);
		printf("%02x ", mii_bank_peek(bank, addr & 0xffff));
		addr++;
		printf("\n");
		return;
	}
	if (!strcmp(argv[0], "mw") || !strcmp(argv[0], "ma")) {
		printf("%s: %06x: ", bank->name, addr);
		uint8_t l = mii_bank_peek(bank, (addr & 0xffff));
		uint8_t h = mii_bank_peek(bank, (addr & 0xffff) + 1);
		addr += 2;
		printf("%02x%02x", h, l);
		printf("\n");
		return;
	}
}

static void
_mii_mish_dm(
		void * param,
		int argc,
		const char * argv[])
{
	static uint16_t addr = 0x800;
	if (argv[1]) {
		addr = strtol(argv[1], NULL, 16);
		if (addr >= 0xffff)
			addr = 0xfff0;
	}
	mii_t * mii = param;
	if (!strcmp(argv[0], "dm")) {
		printf("dm: %04x\n", addr);
		for (int i = 0; i < 8; i++) {
			printf("%04x: ", addr);
			for (int j = 0; j < 16; j++)
				printf("%02x ", mii_read_one(mii, addr++));
			printf("\n");
		}
		return;
	}
	if (!strcmp(argv[0], "db")) {
		printf("%s: %04x: ", argv[0], addr);
		printf("%02x ", mii_read_one(mii, addr++));
		printf("\n");
		return;
	}
	if (!strcmp(argv[0], "dw") || !strcmp(argv[0], "da")) {
		printf("%s: %04x: ", argv[0], addr);
		uint8_t l = mii_read_one(mii, addr++);
		uint8_t h = mii_read_one(mii, addr++);
		printf("%02x%02x", h, l);
		printf("\n");
		return;
	}
}


static void
_mii_mish_sr(
		void * param,
		int argc,
		const char * argv[])
{
	// set register
	mii_t * mii = param;
	if (argc < 3) {
		printf("sr: missing argument <A,X,Y,S,PC,P> <Value>)\n");
		return;
	}
	uint16_t val = strtol(argv[2], NULL, 16);
	if (!strcasecmp(argv[1], "A"))
		mii->cpu.A = val;
	else if (!strcasecmp(argv[1], "X"))
		mii->cpu.X = val;
	else if (!strcasecmp(argv[1], "Y"))
		mii->cpu.Y = val;
	else if (!strcasecmp(argv[1], "S"))
		mii->cpu.S = val;
	else if (!strcasecmp(argv[1], "PC"))
		mii->cpu.PC = val;
	else if (!strcasecmp(argv[1], "P")) {
		MII_SET_P(&mii->cpu, val);
	} else {
		printf("sr: unknown register %s\n", argv[1]);
		return;
	}
	mii_dump_trace_state(mii);
}

static void
_mii_mish_step(
		void * param,
		int argc,
		const char * argv[])
{
	if (argv[0][0] == 's') {
		mii_t * mii = param;
		if (mii->state != MII_STOPPED) {
			printf("mii: can't step/next, not stopped\n");
			return;
		}
		int count = 1;
		if (argv[1])
			count = strtol(argv[1], NULL, 10);
		mii_cpu_step(mii, count);
		return;
	}
	if (argv[0][0] == 'n') {
		mii_t * mii = param;
		mii_cpu_next(mii);
		return;
	}
	if (argv[0][0] == 'c') {
		mii_t * mii = param;
		mii->trace.step_inst = 0;
		mii->state = MII_RUNNING;
		return;
	}
	if (argv[0][0] == 'h') {
		mii_t * mii = param;
		mii->trace.step_inst = 0;
		mii->state = MII_STOPPED;
		return;
	}
}

#include <math.h>
extern int mii_speaker_debug;

static void
_mii_mish_audio(
		void * param,
		int argc,
		const char * argv[])
{
	mii_t * mii = param;
	if (argc < 2) {
		printf("audio: master volume %.3f (amp: %.4f) muted:%d\n",
					mii->audio.volume,
					mii->audio.vol_multiplier,
					mii->audio.muted);
		printf("audio: reverb: %s (mix: %.2f)\n",
					mii->audio.reverb.enabled ? "on" : "off",
					mii->audio.reverb.mix);
		printf("audio: sources:\n");
		mii_audio_source_t *s;
		SLIST_FOREACH(s, &mii->audio.source, self) {
			printf("  %-15s: volume %.3f (amp: %.4f)\n",
				s->name ? s->name : "unknown",
				s->volume, s->vol_multiplier);
		}
		return;
	}
	if (!strcmp(argv[1], "record")) {
#if 1
		if (mii_speaker_debug) {
//			close(mii_speaker_debug_fd);
//			mii_speaker_debug_fd = -1;
			mii_speaker_debug = 0;
			printf("audio: stop recording\n");
		} else {
			mii_speaker_debug = 1;
		//	mii_speaker_debug_fd = open("audio.raw",
		//								O_WRONLY | O_CREAT | O_TRUNC, 0644);
			printf("audio: start recording\n");
		}
#endif
	} else if (!strcmp(argv[1], "mute")) {
		if (argv[2] && !strcmp(argv[2], "off"))
			mii->audio.muted = false;
		else if (argv[2] && !strcmp(argv[2], "on"))
			mii->audio.muted = true;
		else if (!argv[2] || (argv[2] && !strcmp(argv[2], "toggle")))
			mii->audio.muted = !mii->audio.muted;
		printf("audio: %s\n", mii->audio.muted ? "muted" : "unmuted");
	} else if (!strcmp(argv[1], "volume") || !strcmp(argv[1], "master")) {
		if (argc < 3) {
			printf("audio: missing volume\n");
			return;
		}
		float vol = atof(argv[2]);
		mii_audio_sink_volume(&mii->audio, vol);
		printf("audio: master volume %.3f (amp: %.4f)\n",
					mii->audio.volume, mii->audio.vol_multiplier);
	} else if (!strcmp(argv[1], "reverb")) {
		if (argc < 3) {
			printf("audio: reverb: %s (mix: %.2f)\n",
						mii->audio.reverb.enabled ? "on" : "off",
						mii->audio.reverb.mix);
			return;
		}
		if (!strcmp(argv[2], "on")) {
			mii->audio.reverb.enabled = true;
		} else if (!strcmp(argv[2], "off")) {
			mii->audio.reverb.enabled = false;
		} else if (!strcmp(argv[2], "mix") && argc > 3) {
			mii->audio.reverb.mix = atof(argv[3]);
		}
		printf("audio: reverb: %s (mix: %.2f)\n",
					mii->audio.reverb.enabled ? "on" : "off",
					mii->audio.reverb.mix);
	} else {
		// check if argv[1] is a source name
		mii_audio_source_t *s;
		SLIST_FOREACH(s, &mii->audio.source, self) {
			if (s->name && !strcasecmp(s->name, argv[1])) {
				if (argc > 3 && !strcmp(argv[2], "volume")) {
					mii_audio_source_volume(s, atof(argv[3]));
					printf("audio: source %s volume %.3f\n", s->name, s->volume);
				} else {
					printf("audio: source %s volume %.3f\n", s->name, s->volume);
				}
				return;
			}
		}
		printf("audio: unknown command or source %s\n", argv[1]);
	}
}

static void
_mii_mish_bsave(
		void * param,
		int argc,
		const char * argv[])
{
	mii_t * mii = param;
	if (argc < 4) {
		printf("bsave: missing argument <file> <addr> <size>\n");
		return;
	}
	const char * file = argv[1];
	uint16_t addr = strtol(argv[2], NULL, 16);
	if (!strcmp(argv[0], "bsave")) {
		uint16_t size = strtol(argv[3], NULL, 16);
		if (addr + size > 0x10000) {
			printf("bsave: size too big\n");
			return;
		}
		FILE * f = fopen(file, "wb");
		if (!f) {
			printf("bsave: can't open %s\n", file);
			return;
		}
		mii_bank_t * bank = &mii->bank[MII_BANK_MAIN];

		fwrite(bank->mem + addr, size, 1, f);
		fclose(f);
		printf("bsave: %s saved %d bytes at %04x\n", file, size, addr);
	} else if (!strcmp(argv[0], "bload")) {
		FILE * f = fopen(file, "rb");
		if (!f) {
			printf("bsave: can't open %s\n", file);
			return;
		}
		fseek(f, 0, SEEK_END);
		uint16_t size = ftell(f);
		fseek(f, 0, SEEK_SET);
		if (addr + size > 0x10000) {
			printf("bsave: size too big\n");
			fclose(f);
			return;
		}
		mii_bank_t * bank = &mii->bank[MII_BANK_MAIN];
		fread(bank->mem + addr, size, 1, f);
		fclose(f);
		printf("bsave: %s loaded %d bytes at %04x\n", file, size, addr);
	} else {
		printf("%s: unknown command\n", argv[0]);
		return;
	}
}

static void
_mii_mish_net(
		void * param,
		int argc,
		const char * argv[])
{
	(void)param;
	if (argc < 2) {
		mii_net_debug_dump(stdout);
		return;
	}
	if (!strcmp(argv[1], "trace")) {
		if (argc < 3) {
			printf("net: trace %s\n",
					mii_net_debug_trace_enabled() ? "on" : "off");
			return;
		}
		if (!strcasecmp(argv[2], "on") ||
				!strcmp(argv[2], "1")) {
			mii_net_debug_trace(true);
		} else if (!strcasecmp(argv[2], "off") ||
				!strcmp(argv[2], "0")) {
			mii_net_debug_trace(false);
		} else {
			printf("net: trace expects on|off\n");
			return;
		}
		printf("net: trace %s\n",
				mii_net_debug_trace_enabled() ? "on" : "off");
		return;
	}
	if (!strcmp(argv[1], "clear")) {
		mii_net_debug_clear();
		printf("net: statistics and socket logs cleared\n");
		return;
	}
	if (!strcmp(argv[1], "dump") || !strcmp(argv[1], "stats")) {
		mii_net_debug_dump(stdout);
		return;
	}
	printf("net: usage: net [dump|stats|clear|trace [on|off]]\n");
}

#include "mish.h"

MISH_CMD_NAMES(mii, "mii");
MISH_CMD_HELP(mii,
		"mii: access internals, trace, reset, speed, etc",
		" <default> : dump current state",
		" rgb <val>: Set RGB mode to <val>(0:color,1:green,2:amber)",
		" reset : reset the cpu",
		" t|trace : toggle trace_cpu (WARNING HUGE traces!))",
		" mem : dump memory and bank map",
		" poke <addr> <val> : poke a value in memory (respect SW)",
		" peek <addr> : peek a value in memory (respect SW)",
		" speed <speed> : set speed in MHz",
		" stop : stop the cpu",
		" quit|exit : quit the emulator",
		" timers : list active timers",
		" roms : list loaded roms",
		" irq : list active IRQs"
		);
MII_MISH(mii, _mii_mish_cmd);

MISH_CMD_NAMES(bp, "bp");
MISH_CMD_HELP(bp,
		"mii: breakpoints. 'sticky' means the breakpoint is re-armed after hit",
		" <default> : dump state",
		" +<addr>[r|w][s] [size]: add at <addr> for read/write, sticky",
		" -<index> : disable (don't clear) breakpoint <index>"
		);
MII_MISH(bp, _mii_mish_bp);

MISH_CMD_NAMES(il, "il");
MISH_CMD_HELP(il,
		"mii: disassembly",
		" <default> : list next 20 instructions.",
		" [addr]: start at address addr"
		);
MII_MISH(il, _mii_mish_il);

MISH_CMD_NAMES(dm, "dm","db","dw","da");
MISH_CMD_HELP(dm,
		"mii: dump memory, byte, word, address",
		" <default>|dm <addr>: dump 64 bytes.",
		" db [<addr>]: dump one byte.",
		" dw [<addr>]: dump one word.",
		" da [<addr>]: dump one address.",
		" [addr]: start at address addr"
		);
MII_MISH(dm, _mii_mish_dm);

MISH_CMD_NAMES(mm, "mm","mb","mw","ma");
MISH_CMD_HELP(mm,
		"mii: dump memory, byte, word, [raw address]",
		" <default>|mm <addr>: dump 64 bytes.",
		" mb [<addr>]: dump one byte.",
		" mw [<addr>]: dump one word.",
		" ma [<addr>]: dump one address.",
		" [addr]: 24 bits address addr 00 main, 01 aux"
		);
MII_MISH(mm, _mii_mish_mm);

MISH_CMD_NAMES(step, "s","step","n","next","cont","h","halt");
MISH_CMD_HELP(step,
		"mii: step instructions",
		" s|step [num]: step [num, or one] instruction.",
		" n|next : step one instruction, skip subroutines.",
		" cont   :  continue execution."
		);
MII_MISH(step, _mii_mish_step);

MISH_CMD_NAMES(sr, "sr");
MISH_CMD_HELP(sr,
		"mii: set register",
		" <reg> <val>: set register to value",
		"    <reg>: A, X, Y, S, PC, P"
		);
MII_MISH(sr, _mii_mish_sr);

MISH_CMD_NAMES(text, "text");
MISH_CMD_HELP(text,
		"mii: show text page",
		" <default> : 24 lines, auto 40/80 cols, reverse video shown",
		" json : machine-readable JSON (lines + per-cell attrs)",
		" addr|-a : prefix each line with its hex address",
		" 40|80 : override column mode",
		" page1|page2 : choose the text page"
		);
MII_MISH(text, _mii_mish_text);

MISH_CMD_NAMES(net, "net");
MISH_CMD_HELP(net,
		"net: network clients, sockets, stats and tracing",
		" <default>|dump|stats : dump network internals and socket logs",
		" clear : clear stats and socket logs",
		" trace : show trace state",
		" trace on|off : toggle live network event tracing"
		);
MII_MISH(net, _mii_mish_net);

MISH_CMD_NAMES(audio, "audio");
MISH_CMD_HELP(audio,
		"audio: audio control/debug",
		" record: record/stop debug file.",
		" mute: mute/unmute audio.",
		" volume: set volume (0.0 to 1.0)."
		);
MII_MISH(audio, _mii_mish_audio);


MISH_CMD_NAMES(bsave, "bsave","bload");
MISH_CMD_HELP(bsave,
		"bsave/bload: save/load binary data from ram",
		" bsave <file> <addr> <size>: save binary data to file.",
		" bload <file> <addr>: load binary data from file."
		);
MII_MISH(bsave, _mii_mish_bsave);
