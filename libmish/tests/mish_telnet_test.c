/*
 * mish_telnet_test.c
 *
 * Copyright (C) 2026 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdio.h>
#include <string.h>
#include <arpa/telnet.h>

#include "mish_priv.h"

/*
 * Regression tests for the telnet NAWS decoder. Real clients send an empty
 * IAC SB NAWS IAC SE when they do not know the terminal size yet, and the
 * old parser ate the IAC SE bytes as the window dimensions.
 */

static int errors;

#define T_CHECK(_cond) do { \
	if (!(_cond)) { \
		printf("FAIL %d: %s\n", __LINE__, #_cond); \
		errors++; \
	} } while (0)

static void
feed(
		mish_client_p c,
		const unsigned char * b,
		size_t count)
{
	for (size_t i = 0; i < count; i++)
		_mish_telnet_parse(c, b[i]);
}

int
main()
{
	mish_client_t c = {};

	/* normal 80x24 NAWS */
	const unsigned char naws[] = {
		IAC, SB, TELOPT_NAWS, 0, 80, 0, 24, IAC, SE
	};
	feed(&c, naws, sizeof(naws));
	T_CHECK(c.window_size.w == 80);
	T_CHECK(c.window_size.h == 24);
	T_CHECK(c.flags & MISH_CLIENT_HAS_WINDOW_SIZE);
	T_CHECK(c.vts.seq == MISH_VT_RAW);

	/* empty NAWS followed by the rest of a typical negotiation */
	memset(&c, 0, sizeof(c));
	const unsigned char empty[] = {
		IAC, SB, TELOPT_NAWS, IAC, SE,
		IAC, DO, TELOPT_ECHO,
		IAC, DO, TELOPT_SGA,
	};
	feed(&c, empty, sizeof(empty));
	T_CHECK(!(c.flags & MISH_CLIENT_HAS_WINDOW_SIZE));
	T_CHECK(c.window_size.w == 0);
	T_CHECK(c.window_size.h == 0);
	T_CHECK(c.vts.seq == MISH_VT_RAW);
	/* the ESC of a cursor-position reply is not part of telnet data */
	T_CHECK(_mish_telnet_parse(&c, 0x1b) == 0);

	/* an escaped 0xff in the NAWS payload is a data byte, not IAC SE */
	memset(&c, 0, sizeof(c));
	const unsigned char escaped[] = {
		IAC, SB, TELOPT_NAWS, 0, IAC, IAC, 0, 24, IAC, SE
	};
	feed(&c, escaped, sizeof(escaped));
	T_CHECK(c.window_size.w == 255);
	T_CHECK(c.window_size.h == 24);
	T_CHECK(c.flags & MISH_CLIENT_HAS_WINDOW_SIZE);
	T_CHECK(c.vts.seq == MISH_VT_RAW);

	if (errors)
		printf("mish_telnet_test: %d failure(s)\n", errors);
	return errors ? 1 : 0;
}
