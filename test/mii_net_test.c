/*
 * mii_net_test.c
 *
 * Copyright (C) 2026 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>

#include "mii_net.h"

static int
_wait_event(
		mii_net_client_t * c,
		uint8_t type,
		mii_net_event_t * ev,
		int timeout )
{
	for (int i = 0; i < timeout; i++) {
		while (mii_net_client_event_pop(c, ev)) {
			if (ev->type == type)
				return 1;
		}
		usleep(1000);
	}
	return 0;
}

static int
_test_tcp(void)
{
	mii_net_event_t ev;
	mii_net_client_t * srv = mii_net_client_new("tcp srv");
	mii_net_client_t * cli = mii_net_client_new("tcp cli");
	int res = -1;
	if (!srv || !cli)
		goto exit;
	mii_net_client_open(srv, MII_NET_MODE_TCP, 35333,
				MII_NET_FLAG_REUSE, 1);
	mii_net_client_listen(srv, 35333, MII_NET_FLAG_REUSE, 1);
	if (!_wait_event(srv, MII_NET_EV_LISTENING, &ev, 1000)) {
		printf("tcp: no listen event\n");
		goto exit;
	}
	mii_net_client_open(cli, MII_NET_MODE_TCP, 0, 0, 1);
	mii_net_client_connect(cli, htonl(0x7f000001), 35333, 1);
	if (!_wait_event(cli, MII_NET_EV_CONNECTED, &ev, 1000)) {
		printf("tcp: no connect event\n");
		goto exit;
	}
	if (!_wait_event(srv, MII_NET_EV_ACCEPTED, &ev, 1000)) {
		printf("tcp: no accept event\n");
		goto exit;
	}
	mii_net_client_send(cli, (const uint8_t *)"hello", 5,
			0, 0, 0, 1);
	if (!_wait_event(srv, MII_NET_EV_DATA, &ev, 1000) ||
			ev.len != 5) {
		printf("tcp: no data event\n");
		goto exit;
	}
	char buf[16] = {};
	mii_net_client_data_read(srv, (uint8_t *)buf, ev.len);
	if (memcmp(buf, "hello", 5) != 0) {
		printf("tcp: bad data '%s'\n", buf);
		goto exit;
	}
	mii_net_client_send(srv, (const uint8_t *)"world", 5,
			0, 0, 0, 1);
	if (!_wait_event(cli, MII_NET_EV_DATA, &ev, 1000) ||
			ev.len != 5) {
		printf("tcp: no reply event\n");
		goto exit;
	}
	memset(buf, 0, sizeof(buf));
	mii_net_client_data_read(cli, (uint8_t *)buf, ev.len);
	if (memcmp(buf, "world", 5) != 0) {
		printf("tcp: bad reply '%s'\n", buf);
		goto exit;
	}
	res = 0;
exit:
	mii_net_client_dispose(cli);
	mii_net_client_dispose(srv);
	return res;
}

static int
_test_udp(void)
{
	mii_net_event_t ev;
	mii_net_client_t * a = mii_net_client_new("udp a");
	mii_net_client_t * b = mii_net_client_new("udp b");
	int res = -1;
	if (!a || !b)
		goto exit;
	mii_net_client_open(a, MII_NET_MODE_UDP, 35334,
				MII_NET_FLAG_REUSE, 1);
	mii_net_client_open(b, MII_NET_MODE_UDP, 35335,
				MII_NET_FLAG_REUSE, 1);
	if (!_wait_event(a, MII_NET_EV_OPENED, &ev, 1000) ||
			!_wait_event(b, MII_NET_EV_OPENED, &ev, 1000)) {
		printf("udp: no open event\n");
		goto exit;
	}
	mii_net_client_send(b, (const uint8_t *)"ping", 4,
			htonl(0x7f000001), 35334, 0, 1);
	if (!_wait_event(a, MII_NET_EV_DATA, &ev, 1000) ||
			ev.len != 4 || ev.port != 35335) {
		printf("udp: no data event\n");
		goto exit;
	}
	char buf[16] = {};
	mii_net_client_data_read(a, (uint8_t *)buf, ev.len);
	if (memcmp(buf, "ping", 4) != 0) {
		printf("udp: bad data '%s'\n", buf);
		goto exit;
	}
	mii_net_client_send(a, (const uint8_t *)"pong", 4,
			ev.ip, ev.port, 0, 1);
	if (!_wait_event(b, MII_NET_EV_DATA, &ev, 1000) ||
			ev.len != 4) {
		printf("udp: no reply event\n");
		goto exit;
	}
	memset(buf, 0, sizeof(buf));
	mii_net_client_data_read(b, (uint8_t *)buf, ev.len);
	if (memcmp(buf, "pong", 4) != 0) {
		printf("udp: bad reply '%s'\n", buf);
		goto exit;
	}
	res = 0;
exit:
	mii_net_client_dispose(a);
	mii_net_client_dispose(b);
	return res;
}

static int
_test_raw(void)
{
	if (!mii_net_raw_available())
		return 0;
	mii_net_event_t ev;
	mii_net_client_t * c = mii_net_client_new("raw");
	const uint8_t frame[42] = {
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
		0x00, 0x08, 0xdc, 0x11, 0x11, 0x11,
		0x08, 0x06,
		0x00, 0x01, 0x08, 0x00, 0x06, 0x04, 0x00, 0x01,
		0x00, 0x08, 0xdc, 0x11, 0x11, 0x11,
		0x0a, 0x00, 0x02, 0x0f,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
		0x0a, 0x00, 0x02, 0x02,
	};
	int res = -1;
	if (!c)
		return -1;
	mii_net_client_open(c, MII_NET_MODE_RAW, 0, 0, 1);
	if (!_wait_event(c, MII_NET_EV_OPENED, &ev, 1000)) {
		printf("raw: no open event\n");
		goto exit;
	}
	mii_net_client_raw_send(c, frame, sizeof(frame), 1);
	if (!_wait_event(c, MII_NET_EV_DATA, &ev, 1000) || ev.len < 42) {
		printf("raw: no ARP reply\n");
		goto exit;
	}
	uint8_t reply[128] = {};
	mii_net_client_data_read(c, reply, ev.len);
	if (reply[12] != 0x08 || reply[13] != 0x06 ||
			reply[20] != 0x00 || reply[21] != 0x02) {
		printf("raw: bad ARP reply\n");
		goto exit;
	}
	res = 0;
exit:
	mii_net_client_dispose(c);
	return res;
}

int
main(void)
{
	int res = 0;
	if (_test_tcp() < 0)
		res = 1;
	if (_test_udp() < 0)
		res = 1;
	if (_test_raw() < 0)
		res = 1;
	if (!res)
		printf("mii_net_test: OK\n");
	return res;
}
