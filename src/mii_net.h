/*
 * mii_net.h
 *
 * Copyright (C) 2026 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * Shared lock-free network worker service.  The worker thread is started
 * lazily when the first client starts and stopped when the last client is
 * disposed.  All calls on a client must be made from the emulation thread;
 * the worker only touches its own socket state and the lock-free FIFOs.
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>

typedef struct mii_net_client_t mii_net_client_t;

enum mii_net_mode_e {
	MII_NET_MODE_TCP = 1,
	MII_NET_MODE_UDP,
	MII_NET_MODE_RAW,
};

enum mii_net_cmd_e {
	MII_NET_CMD_NONE = 0,
	MII_NET_CMD_OPEN,
	MII_NET_CMD_LISTEN,
	MII_NET_CMD_CONNECT,
	MII_NET_CMD_CLOSE,
	MII_NET_CMD_SEND,
	MII_NET_CMD_RAW_SEND,
	MII_NET_CMD_RESET,
};

enum mii_net_event_e {
	MII_NET_EV_NONE = 0,
	MII_NET_EV_OPENED,
	MII_NET_EV_LISTENING,
	MII_NET_EV_CONNECTED,
	MII_NET_EV_ACCEPTED,
	MII_NET_EV_DATA,
	MII_NET_EV_SEND_DONE,
	MII_NET_EV_CLOSED,
	MII_NET_EV_ERROR,
	MII_NET_EV_TIMEOUT,
};

enum mii_net_flag_e {
	MII_NET_FLAG_GRACEFUL	= (1 << 0),
	MII_NET_FLAG_BROADCAST	= (1 << 1),
	MII_NET_FLAG_REUSE		= (1 << 2),
	MII_NET_FLAG_MULTICAST	= (1 << 3),
	MII_NET_FLAG_NODELAY	= (1 << 4),
};

typedef struct mii_net_event_t {
	uint8_t			type;
	uint8_t			mode;
	uint8_t			flags;
	uint8_t			error;
	uint16_t		len;	// payload length in the data FIFO
	uint16_t		port;	// peer port, host byte order
	uint32_t		ip;		// peer IPv4, network byte order
	uint32_t		generation;
} mii_net_event_t;

mii_net_client_t *
mii_net_client_new(
		const char * name);

void
mii_net_client_dispose(
		mii_net_client_t * c);

void
mii_net_client_start(
		mii_net_client_t * c);

void
mii_net_client_stop(
		mii_net_client_t * c);

int
mii_net_client_open(
		mii_net_client_t * c,
		uint8_t mode,
		uint16_t local_port,
		uint8_t flags,
		uint32_t generation);

int
mii_net_client_listen(
		mii_net_client_t * c,
		uint16_t local_port,
		uint8_t flags,
		uint32_t generation);

int
mii_net_client_connect(
		mii_net_client_t * c,
		uint32_t ip,
		uint16_t port,
		uint32_t generation);

int
mii_net_client_close(
		mii_net_client_t * c,
		uint8_t flags,
		uint32_t generation);

int
mii_net_client_send(
		mii_net_client_t * c,
		const uint8_t * data,
		uint32_t len,
		uint32_t ip,
		uint16_t port,
		uint8_t flags,
		uint32_t generation);

int
mii_net_client_raw_send(
		mii_net_client_t * c,
		const uint8_t * data,
		uint32_t len,
		uint32_t generation);

int
mii_net_client_reset(
		mii_net_client_t * c,
		uint32_t generation);

int
mii_net_client_event_peek(
		mii_net_client_t * c,
		mii_net_event_t * ev);

int
mii_net_client_event_pop(
		mii_net_client_t * c,
		mii_net_event_t * ev);

uint32_t
mii_net_client_data_read(
		mii_net_client_t * c,
		uint8_t * data,
		uint32_t len);

uint32_t
mii_net_client_data_available(
		mii_net_client_t * c);

bool
mii_net_raw_available(void);

/*
 * Debugging / introspection.  These functions are safe to call from the
 * emulator shell; the worker only updates the snapshot records atomically
 * where needed and never blocks on the debug path.
 */
void
mii_net_debug_trace(
		bool enable);

bool
mii_net_debug_trace_enabled(void);

void
mii_net_debug_dump(
		FILE * out);

void
mii_net_debug_clear(void);
