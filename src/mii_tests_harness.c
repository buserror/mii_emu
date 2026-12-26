/*
 * mii_tests_harness.c
 *
 * Copyright (C) 2024 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "mii_tests_harness.h"
#include "mii_bank.h"
#include "mii_sw.h"

typedef enum {
	MII_TEST_ACTION_KEY,
	MII_TEST_ACTION_EXIT,
} mii_test_action_t;

typedef struct mii_test_trigger_t {
	char * pattern;
	mii_test_action_t action;
	union {
		uint8_t key;
		int exit_code;
	};
	bool triggered;
} mii_test_trigger_t;

struct mii_tests_harness_t {
	mii_t * mii;
	bool 	text_dump;
	struct {
		mii_test_trigger_t * ptr;
		int count;
	} triggers;
	struct {
		int timeout_seconds;
		char * message;
		int exit_code;
		time_t last_trigger_time;
	} hang_timeout;
	char 	last_screen[24 * 82];
};

mii_tests_harness_t *
mii_tests_harness_init(
		mii_t * mii)
{
	mii_tests_harness_t * h = calloc(1, sizeof(*h));
	h->mii = mii;
	return h;
}

void
mii_tests_harness_dispose(
		mii_tests_harness_t * h)
{
	for (int i = 0; i < h->triggers.count; i++) {
		free(h->triggers.ptr[i].pattern);
	}
	free(h->triggers.ptr);
	if (h->hang_timeout.message)
		free(h->hang_timeout.message);
	free(h);
}

int
mii_tests_harness_argv_parse(
		mii_tests_harness_t * h,
		int argc,
		const char * argv[],
		int * index)
{
	int i = *index;
	const char * arg = argv[i];

	if (!strcmp(arg, "--debug-text-dump")) {
		h->text_dump = true;
		*index = i + 1;
		return 1;
	}
	if (!strcmp(arg, "--debug-on-text-key") && i + 1 < argc) {
		const char * p = argv[++i];
		char * pattern = strdup(p);
		char * key_str = strchr(pattern, ':');
		if (key_str) {
			*key_str++ = 0;
			h->triggers.ptr = realloc(h->triggers.ptr,
					(h->triggers.count + 1) * sizeof(mii_test_trigger_t));
			mii_test_trigger_t * t = &h->triggers.ptr[h->triggers.count++];
			t->pattern = strdup(pattern);
			t->action = MII_TEST_ACTION_KEY;
			t->key = key_str[0];
			t->triggered = false;
		}
		free(pattern);
		*index = i + 1;
		return 1;
	}
	if (!strcmp(arg, "--debug-on-text-exit") && i + 1 < argc) {
		const char * p = argv[++i];
		char * pattern = strdup(p);
		char * code_str = strchr(pattern, ':');
		if (code_str) {
			*code_str++ = 0;
			h->triggers.ptr = realloc(h->triggers.ptr,
					(h->triggers.count + 1) * sizeof(mii_test_trigger_t));
			mii_test_trigger_t * t = &h->triggers.ptr[h->triggers.count++];
			t->pattern = strdup(pattern);
			t->action = MII_TEST_ACTION_EXIT;
			t->exit_code = atoi(code_str);
			t->triggered = false;
		}
		free(pattern);
		*index = i + 1;
		return 1;
	}
	if (!strcmp(arg, "--debug-on-hang-exit") && i + 1 < argc) {
		const char * p = argv[++i];
		char * pattern = strdup(p);
		char * msg_str = strchr(pattern, ':');
		if (msg_str) {
			*msg_str++ = 0;
			char * code_str = strrchr(msg_str, ':');
			if (code_str) {
				*code_str++ = 0;
				h->hang_timeout.timeout_seconds = atoi(pattern);
				if (msg_str[0] == '"' && msg_str[strlen(msg_str)-1] == '"') {
					msg_str[strlen(msg_str)-1] = 0;
					msg_str++;
				}
				h->hang_timeout.message = strdup(msg_str);
				h->hang_timeout.exit_code = atoi(code_str);
				h->hang_timeout.last_trigger_time = 0;
			}
		}
		free(pattern);
		*index = i + 1;
		return 1;
	}
	return 0;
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

void
mii_tests_harness_run(
		mii_tests_harness_t * h)
{
	time_t now = time(NULL);
	if (h->hang_timeout.timeout_seconds > 0) {
		if (h->hang_timeout.last_trigger_time == 0) {
			h->hang_timeout.last_trigger_time = now;
		} else if (now - h->hang_timeout.last_trigger_time >= h->hang_timeout.timeout_seconds) {
			printf("mii_tests_harness: hang timeout reached (%d s): %s\n",
					h->hang_timeout.timeout_seconds, h->hang_timeout.message);
			exit(h->hang_timeout.exit_code);
		}
	}

	mii_t * mii = h->mii;
	mii_bank_t * main = &mii->bank[MII_BANK_MAIN];
	mii_bank_t * aux = &mii->bank[MII_BANK_AUX_BASE];
	uint16_t a = 0x400;
	bool page2 	= SW_GETSTATE(mii, SW80STORE) ? 0 : SW_GETSTATE(mii, SWPAGE2);
	int col80 = SW_GETSTATE(mii, SW80COL);

	char current_screen[24 * 82];
	char * dst = current_screen;

	for (int li = 0; li < 24; li++) {
		int i = li;
		a = (0x400 + (0x400 * page2));
		a += ((i & 0x07) << 7) | ((i >> 3) << 5) | ((i >> 3) << 3);
		for (int x = 0; x < 40 + (40 * col80); x++) {
			uint8_t c = 0;
			if (col80)
				c = mii_bank_peek(x & 1 ? main : aux, a + (x >> 1));
			else
				c = mii_bank_peek(main, a + x);
			c = c & 0x7f;
			*dst++ = apple2_charset[c];
		}
		*dst++ = '\n';
	}
	*dst = 0;

	bool changed = strcmp(h->last_screen, current_screen) != 0;
	if (changed) {
		if (h->text_dump) {
			printf("--- SCREEN DUMP ---\n%s\n", current_screen);
		}
		strcpy(h->last_screen, current_screen);

		for (int i = 0; i < h->triggers.count; i++) {
			mii_test_trigger_t * t = &h->triggers.ptr[i];
			if (strstr(current_screen, t->pattern)) {
				if (t->triggered)
					continue;
				t->triggered = true;
				if (h->hang_timeout.timeout_seconds > 0)
					h->hang_timeout.last_trigger_time = now;
				switch (t->action) {
					case MII_TEST_ACTION_KEY:
						printf("mii_tests_harness: triggering key '%c' for pattern '%s'\n",
								t->key, t->pattern);
						mii_keypress(mii, t->key);
						break;
					case MII_TEST_ACTION_EXIT:
						printf("mii_tests_harness: exiting with code %d for pattern '%s'\n",
								t->exit_code, t->pattern);
						exit(t->exit_code);
						break;
				}
			} else {
				// Reset triggered flag if pattern is no longer on screen?
				// Maybe not, we might want it to trigger only once.
				// But for keys, we might want to trigger again if it reappears.
				t->triggered = false;
			}
		}
	}
}
