/*
 * mii_net.c
 *
 * Copyright (C) 2026 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * Shared lock-free network worker.  It is modelled after the SSC worker:
 * one global thread shared by all clients, started lazily and stopped when
 * the last client goes away.  The emulation side owns the client commands
 * and reads back events; the worker only owns host sockets and FIFOs.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <poll.h>
#include <time.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>

#include "bsd_queue.h"
#include "fifo_declare.h"
#include "mii_net.h"

#ifdef HAS_LIBSLIRP
#include <libslirp.h>
// libslirp 4.9.0 introduced slirp_os_socket and the *_socket poll API.
// Older distro versions (e.g. Debian 12 ships 4.7.x) only have the int-fd
// variants, so use those when needed.
#if defined(SLIRP_CHECK_VERSION) && SLIRP_CHECK_VERSION(4, 9, 0)
#define MII_NET_SLIRP_SOCKET			slirp_os_socket
#define MII_NET_SLIRP_POLLFDS_FILL		slirp_pollfds_fill_socket
#else
#define MII_NET_SLIRP_SOCKET			int
#define MII_NET_SLIRP_POLLFDS_FILL		slirp_pollfds_fill
#endif
#endif

#define MII_NET_FIFO_SIZE		16384
#define MII_NET_READ_CHUNK		1024
#define MII_NET_DGRAM_MAX		2048
#define MII_NET_DEBUG_SLOTS		32
#define MII_NET_DEBUG_LOG		16
#define MII_NET_DEBUG_TEXT		96
#define MII_NET_DEBUG_FLOWS		8

enum {
	MII_NET_DBG_FREE = 0,
	MII_NET_DBG_INIT,
	MII_NET_DBG_ACTIVE,
};

enum {
	MII_NET_DBG_STATE_CLOSED = 0,
	MII_NET_DBG_STATE_OPEN,
	MII_NET_DBG_STATE_LISTEN,
	MII_NET_DBG_STATE_CONNECTING,
	MII_NET_DBG_STATE_CONNECTED,
	MII_NET_DBG_STATE_RAW,
};

enum {
	MII_NET_CLOSE_LOCAL = 1,
	MII_NET_CLOSE_REMOTE,
	MII_NET_CLOSE_ERROR,
	MII_NET_CLOSE_RESET,
};

typedef struct mii_net_debug_log_t {
	uint32_t	ms;
	uint8_t		close_cause;
	char		text[MII_NET_DEBUG_TEXT];
} mii_net_debug_log_t;

enum {
	MII_NET_FLOW_FREE = 0,
	MII_NET_FLOW_SYN_SENT,
	MII_NET_FLOW_SYN_RECV,
	MII_NET_FLOW_ESTABLISHED,
	MII_NET_FLOW_CLOSING,
	MII_NET_FLOW_CLOSED,
};

typedef struct mii_net_debug_flow_t {
	uint8_t		used;
	uint8_t		state;
	uint8_t		close_cause;
	uint8_t		fin_mask;
	uint16_t	local_port, remote_port;
	uint32_t	local_ip, remote_ip;
	uint32_t	first_ms, last_ms, close_ms;
	uint32_t	tx_packets, rx_packets;
	uint64_t	tx_bytes, rx_bytes;
	char		close_text[64];
} mii_net_debug_flow_t;

typedef struct mii_net_debug_info_t {
	volatile int	active;
	uint32_t		id;
	char			name[32];
	uint8_t			mode;
	uint8_t			state;
	uint16_t		local_port;
	uint32_t		peer_ip;
	uint16_t		peer_port;
	uint32_t		last_error;
	uint32_t		opens, listens, connects, accepts;
	uint32_t		closes_local, closes_remote, closes_error, closes_reset;
	uint32_t		rx_packets, tx_packets, rx_dropped;
	uint64_t		rx_bytes, tx_bytes;
	uint32_t		last_close_ms;
	char			last_close[MII_NET_DEBUG_TEXT + 32];
	uint32_t		flow_opens;
	uint32_t		flow_closes_local, flow_closes_remote;
	uint32_t		flow_closes_error;
	mii_net_debug_flow_t flows[MII_NET_DEBUG_FLOWS];
	uint32_t		log_seq;
	mii_net_debug_log_t log[MII_NET_DEBUG_LOG];
} mii_net_debug_info_t;

typedef struct mii_net_stats_t {
	uint64_t		commands, events;
	uint64_t		opens, listens, connects, accepts;
	uint64_t		closes_local, closes_remote, closes_error, closes_reset;
	uint64_t		flow_opens;
	uint64_t		flow_closes_local, flow_closes_remote;
	uint64_t		flow_closes_error;
	uint64_t		tx_packets, rx_packets, tx_bytes, rx_bytes;
	uint64_t		drops, errors;
} mii_net_stats_t;

static mii_net_debug_info_t _mii_net_debug[MII_NET_DEBUG_SLOTS];
static mii_net_stats_t _mii_net_stats;
static volatile int _mii_net_trace_on;
static uint32_t _mii_net_debug_next_id;

enum {
	MII_NET_STATE_INIT = 0,
	MII_NET_STATE_STARTING,
	MII_NET_STATE_RUNNING,
	MII_NET_STATE_STOPPING,
	MII_NET_STATE_STOPPED,
};

enum {
	MII_NET_GCMD_START = 1,
	MII_NET_GCMD_STOP,
	MII_NET_GCMD_TERMINATE,
};

typedef struct mii_net_cmd_t {
	uint8_t		type;
	uint8_t		mode;
	uint8_t		flags;
	uint8_t		pad;
	uint16_t	local_port;
	uint16_t	port;
	uint32_t	ip;
	uint32_t	len;
	uint32_t	generation;
} mii_net_cmd_t;

typedef struct mii_net_gcmd_t {
	uint8_t				type;
	mii_net_client_t *	client;
} mii_net_gcmd_t;

typedef struct mii_net_tx_t {
	struct mii_net_tx_t * next;
	uint8_t *			data;
	uint32_t			len;
	uint32_t			off;
	uint32_t			ip;
	uint16_t			port;
	uint32_t			generation;
	uint8_t				flags;
} mii_net_tx_t;

static int64_t
_mii_net_now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static uint32_t
_mii_net_now_ms(void)
{
	return (uint32_t)(_mii_net_now_ns() / 1000000LL);
}

static uint32_t
_mii_net_uptime_ms(void)
{
	static int64_t base;
	int64_t now = _mii_net_now_ns();
	int64_t b = __atomic_load_n(&base, __ATOMIC_RELAXED);
	if (!b) {
		int64_t expected = 0;
		if (__atomic_compare_exchange_n(&base, &expected, now, 0,
					__ATOMIC_RELAXED, __ATOMIC_RELAXED))
			b = now;
		else
			b = expected;
	}
	return (uint32_t)((now - b) / 1000000LL);
}

DECLARE_FIFO(mii_net_cmd_t, mii_net_cmd_fifo, 16);
DEFINE_FIFO(mii_net_cmd_t, mii_net_cmd_fifo);

DECLARE_FIFO(mii_net_event_t, mii_net_event_fifo, 32);
DEFINE_FIFO(mii_net_event_t, mii_net_event_fifo);

DECLARE_FIFO(uint8_t, mii_net_data_fifo, MII_NET_FIFO_SIZE);
DEFINE_FIFO(uint8_t, mii_net_data_fifo);

DECLARE_FIFO(mii_net_gcmd_t, mii_net_gcmd_fifo, 16);
DEFINE_FIFO(mii_net_gcmd_t, mii_net_gcmd_fifo);

struct mii_net_client_t {
	STAILQ_ENTRY(mii_net_client_t) self;
	char				name[32];
	volatile int		state;
	bool				active;		// CPU thread only
	mii_net_cmd_fifo_t	cmd;
	mii_net_event_fifo_t ev;
	mii_net_data_fifo_t tx, rx;

	// Everything below is owned by the worker thread.
	int					fd;
	uint8_t				mode;
	uint8_t				flags;
	uint8_t				raw_active;
	uint8_t				listening;
	uint8_t				connecting;
	uint8_t				connected;
	uint8_t				bound;
	uint16_t			local_port;
	uint32_t			generation;
	mii_net_tx_t *		tx_head, *tx_tail;
	int					debug_idx;
};

STAILQ_HEAD(, mii_net_client_t)
		_mii_net_started = STAILQ_HEAD_INITIALIZER(_mii_net_started);

static pthread_t	_mii_net_thread_id;
static bool			_mii_net_thread_running;
static int			_mii_net_signal[2] = { -1, -1 };
static int			_mii_net_active;
static mii_net_gcmd_fifo_t _mii_net_gcmd;

#ifdef HAS_LIBSLIRP
static Slirp * _mii_net_slirp;
static Slirp * _mii_net_slirp_ensure(void);
#endif

static void * _mii_net_thread_main(void * param);

static void
_mii_net_wake(void)
{
	if (_mii_net_signal[1] >= 0) {
		const uint8_t b = 0x55;
		ssize_t r = write(_mii_net_signal[1], &b, sizeof(b));
		(void)r;
	}
}

static void
_mii_net_stat_add(
		uint64_t * p,
		uint64_t v )
{
	__atomic_add_fetch(p, v, __ATOMIC_RELAXED);
}

static void
_mii_net_stat_inc(
		uint64_t * p )
{
	_mii_net_stat_add(p, 1);
}

static const char *
_mii_net_mode_name(
		uint8_t mode )
{
	switch (mode) {
		case MII_NET_MODE_TCP:	return "tcp";
		case MII_NET_MODE_UDP:	return "udp";
		case MII_NET_MODE_RAW:	return "raw";
		default:				return "-";
	}
}

static const char *
_mii_net_state_name(
		uint8_t state )
{
	switch (state) {
		case MII_NET_DBG_STATE_OPEN:		return "open";
		case MII_NET_DBG_STATE_LISTEN:		return "listen";
		case MII_NET_DBG_STATE_CONNECTING:	return "connecting";
		case MII_NET_DBG_STATE_CONNECTED:	return "connected";
		case MII_NET_DBG_STATE_RAW:			return "raw";
		case MII_NET_DBG_STATE_CLOSED:
		default:							return "closed";
	}
}

static const char *
_mii_net_close_name(
		int cause )
{
	switch (cause) {
		case MII_NET_CLOSE_LOCAL:	return "local";
		case MII_NET_CLOSE_REMOTE:	return "remote";
		case MII_NET_CLOSE_ERROR:	return "error";
		case MII_NET_CLOSE_RESET:	return "reset";
		default:					return "?";
	}
}

static mii_net_debug_info_t *
_mii_net_dbg(
		mii_net_client_t * c )
{
	if (!c || c->debug_idx < 0 ||
			c->debug_idx >= MII_NET_DEBUG_SLOTS)
		return NULL;
	return &_mii_net_debug[c->debug_idx];
}

static int
_mii_net_debug_alloc(
		mii_net_client_t * c )
{
	for (int i = 0; i < MII_NET_DEBUG_SLOTS; i++) {
		mii_net_debug_info_t * d = &_mii_net_debug[i];
		int expected = MII_NET_DBG_FREE;
		if (__atomic_compare_exchange_n(&d->active, &expected,
					MII_NET_DBG_INIT, 0,
					__ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
			memset(d, 0, sizeof(*d));
			d->id = __atomic_add_fetch(&_mii_net_debug_next_id, 1,
					__ATOMIC_RELAXED);
			snprintf(d->name, sizeof(d->name), "%s", c->name);
			d->state = MII_NET_DBG_STATE_CLOSED;
			__atomic_store_n(&d->active, MII_NET_DBG_ACTIVE,
					__ATOMIC_RELEASE);
			return i;
		}
	}
	return -1;
}

static void
_mii_net_debug_free(
		mii_net_client_t * c )
{
	mii_net_debug_info_t * d = _mii_net_dbg(c);
	if (d)
		__atomic_store_n(&d->active, MII_NET_DBG_FREE,
				__ATOMIC_RELEASE);
	c->debug_idx = -1;
}

static void
_mii_net_log_va(
		mii_net_client_t * c,
		int close_cause,
		const char * fmt,
		va_list ap )
{
	char text[MII_NET_DEBUG_TEXT];
	vsnprintf(text, sizeof(text), fmt, ap);
	uint32_t ms = _mii_net_uptime_ms();
	mii_net_debug_info_t * d = _mii_net_dbg(c);
	if (d) {
		uint32_t seq = d->log_seq++;
		mii_net_debug_log_t * e = &d->log[seq % MII_NET_DEBUG_LOG];
		e->ms = ms;
		e->close_cause = close_cause;
		snprintf(e->text, sizeof(e->text), "%s", text);
	}
	if (__atomic_load_n(&_mii_net_trace_on, __ATOMIC_RELAXED)) {
		printf("mii_net %u.%03u [%s] %s\n",
				ms / 1000, ms % 1000, c ? c->name : "-", text);
		fflush(stdout);
	}
}

static void
_mii_net_log(
		mii_net_client_t * c,
		int close_cause,
		const char * fmt,
		... )
{
	va_list ap;
	va_start(ap, fmt);
	_mii_net_log_va(c, close_cause, fmt, ap);
	va_end(ap);
}

static void
_mii_net_trace(
		mii_net_client_t * c,
		const char * fmt,
		... )
{
	if (!__atomic_load_n(&_mii_net_trace_on, __ATOMIC_RELAXED))
		return;
	char text[MII_NET_DEBUG_TEXT * 2];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	uint32_t ms = _mii_net_uptime_ms();
	printf("mii_net %u.%03u [%s] %s\n",
			ms / 1000, ms % 1000, c ? c->name : "-", text);
	fflush(stdout);
}

static void
_mii_net_debug_close(
		mii_net_client_t * c,
		int cause,
		const char * fmt,
		... )
{
	char reason[MII_NET_DEBUG_TEXT];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(reason, sizeof(reason), fmt, ap);
	va_end(ap);
	mii_net_debug_info_t * d = _mii_net_dbg(c);
	uint32_t ms = _mii_net_uptime_ms();
	if (d) {
		d->state = MII_NET_DBG_STATE_CLOSED;
		d->last_close_ms = ms;
		snprintf(d->last_close, sizeof(d->last_close),
				"%s: %s", _mii_net_close_name(cause), reason);
		switch (cause) {
			case MII_NET_CLOSE_LOCAL:
				d->closes_local++;
				_mii_net_stat_inc(&_mii_net_stats.closes_local);
				break;
			case MII_NET_CLOSE_REMOTE:
				d->closes_remote++;
				_mii_net_stat_inc(&_mii_net_stats.closes_remote);
				break;
			case MII_NET_CLOSE_ERROR:
				d->closes_error++;
				_mii_net_stat_inc(&_mii_net_stats.closes_error);
				break;
			case MII_NET_CLOSE_RESET:
				d->closes_reset++;
				_mii_net_stat_inc(&_mii_net_stats.closes_reset);
				break;
		}
	}
	_mii_net_log(c, cause, "CLOSE %s: %s",
			_mii_net_close_name(cause), reason);
}

static void _mii_net_debug_ip(char * dst, size_t len, uint32_t ip);

static const char *
_mii_net_flow_state_name(
		uint8_t state )
{
	switch (state) {
		case MII_NET_FLOW_SYN_SENT:		return "syn_sent";
		case MII_NET_FLOW_SYN_RECV:		return "syn_recv";
		case MII_NET_FLOW_ESTABLISHED:	return "established";
		case MII_NET_FLOW_CLOSING:		return "closing";
		case MII_NET_FLOW_CLOSED:		return "closed";
		default:						return "-";
	}
}

static void
_mii_net_flow_name(
		mii_net_debug_flow_t * f,
		char * dst,
		size_t len )
{
	char lip[32], rip[32];
	_mii_net_debug_ip(lip, sizeof(lip), f->local_ip);
	_mii_net_debug_ip(rip, sizeof(rip), f->remote_ip);
	snprintf(dst, len, "%s:%u <-> %s:%u",
			lip, f->local_port, rip, f->remote_port);
}

static mii_net_debug_flow_t *
_mii_net_flow_get(
		mii_net_client_t * c,
		uint32_t local_ip,
		uint16_t local_port,
		uint32_t remote_ip,
		uint16_t remote_port,
		bool * is_new )
{
	mii_net_debug_info_t * d = _mii_net_dbg(c);
	if (is_new)
		*is_new = false;
	if (!d)
		return NULL;
	for (int i = 0; i < MII_NET_DEBUG_FLOWS; i++) {
		mii_net_debug_flow_t * f = &d->flows[i];
		if (f->used && f->local_ip == local_ip &&
				f->local_port == local_port &&
				f->remote_ip == remote_ip &&
				f->remote_port == remote_port)
			return f;
	}
	int idx = -1;
	uint32_t oldest = 0xffffffff;
	for (int i = 0; i < MII_NET_DEBUG_FLOWS; i++) {
		mii_net_debug_flow_t * f = &d->flows[i];
		if (!f->used) {
			idx = i;
			break;
		}
		if (f->state == MII_NET_FLOW_CLOSED &&
				f->close_ms < oldest) {
			oldest = f->close_ms;
			idx = i;
		}
	}
	if (idx < 0) {
		oldest = 0xffffffff;
		for (int i = 0; i < MII_NET_DEBUG_FLOWS; i++) {
			mii_net_debug_flow_t * f = &d->flows[i];
			if (f->last_ms < oldest) {
				oldest = f->last_ms;
				idx = i;
			}
		}
	}
	mii_net_debug_flow_t * f = &d->flows[idx];
	memset(f, 0, sizeof(*f));
	f->used = 1;
	f->local_ip = local_ip;
	f->local_port = local_port;
	f->remote_ip = remote_ip;
	f->remote_port = remote_port;
	f->first_ms = f->last_ms = _mii_net_uptime_ms();
	if (is_new)
		*is_new = true;
	return f;
}

static void
_mii_net_flow_closed(
		mii_net_client_t * c,
		mii_net_debug_flow_t * f,
		int cause,
		const char * text )
{
	mii_net_debug_info_t * d = _mii_net_dbg(c);
	uint32_t ms = _mii_net_uptime_ms();
	bool first = f->close_cause == 0;
	if (first) {
		f->close_cause = cause;
		f->close_ms = ms;
		snprintf(f->close_text, sizeof(f->close_text), "%s", text);
		if (d) {
			switch (cause) {
				case MII_NET_CLOSE_LOCAL:
					d->flow_closes_local++;
					break;
				case MII_NET_CLOSE_REMOTE:
					d->flow_closes_remote++;
					break;
				default:
					d->flow_closes_error++;
					break;
			}
		}
		switch (cause) {
			case MII_NET_CLOSE_LOCAL:
				_mii_net_stat_inc(&_mii_net_stats.flow_closes_local);
				break;
			case MII_NET_CLOSE_REMOTE:
				_mii_net_stat_inc(&_mii_net_stats.flow_closes_remote);
				break;
			default:
				_mii_net_stat_inc(&_mii_net_stats.flow_closes_error);
				break;
		}
	}
	char name[80];
	_mii_net_flow_name(f, name, sizeof(name));
	_mii_net_log(c, first ? cause : 0, "TCP %s: %s (%s)",
			first ? "CLOSE" : "EVENT", text, name);
}

static const char *
_mii_net_tcp_flags(
		uint8_t flags,
		char * buf,
		size_t len )
{
	char * p = buf;
	size_t left = len;
	*p = 0;
	const struct { uint8_t bit; const char * name; } fl[] = {
		{ 0x02, "SYN" }, { 0x10, "ACK" }, { 0x01, "FIN" },
		{ 0x04, "RST" }, { 0x08, "PSH" }, { 0x20, "URG" },
	};
	for (int i = 0; i < (int)(sizeof(fl) / sizeof(fl[0])); i++) {
		if (!(flags & fl[i].bit))
			continue;
		int n = snprintf(p, left, "%s%s",
				*p ? "," : "", fl[i].name);
		if (n < 0 || (size_t)n >= left)
			break;
		p += n;
		left -= n;
	}
	if (!buf[0])
		snprintf(buf, len, "none");
	return buf;
}

/*
 * Track the TCP flows carried inside MAC Raw frames.  This gives the
 * 'net' command visibility into guest stacks (Contiki, Marinetti, ...)
 * that run their own TCP/IP over the raw W5100 socket.
 */
static void
_mii_net_raw_observe(
		mii_net_client_t * c,
		const uint8_t * frame,
		uint32_t len,
		bool from_guest )
{
	mii_net_debug_info_t * d = _mii_net_dbg(c);
	if (!d || len < 14)
		return;
	uint32_t off = 12;
	uint16_t ethertype = ((uint16_t)frame[off] << 8) | frame[off + 1];
	off += 2;
	if (ethertype == 0x8100) {
		if (len < off + 4)
			return;
		ethertype = ((uint16_t)frame[off + 2] << 8) |
					frame[off + 3];
		off += 4;
	}
	if (ethertype != 0x0800 || len < off + 20)
		return;
	const uint8_t * ip = frame + off;
	if ((ip[0] >> 4) != 4)
		return;
	uint32_t ihl = (ip[0] & 0x0F) * 4;
	if (ihl < 20 || len < off + ihl)
		return;
	if (ip[9] != 6)	// TCP
		return;
	if (((ip[6] & 0x1F) << 8) | ip[7])	// fragment offset
		return;
	uint16_t ip_total = ((uint16_t)ip[2] << 8) | ip[3];
	if (ip_total < ihl + 20 || off + ip_total > len)
		ip_total = len - off;
	uint32_t l4 = off + ihl;
	const uint8_t * tcp = frame + l4;
	uint32_t tcp_hlen = ((tcp[12] >> 4) & 0x0F) * 4;
	if (tcp_hlen < 20 || ip_total < ihl + tcp_hlen)
		return;
	uint16_t sport = ((uint16_t)tcp[0] << 8) | tcp[1];
	uint16_t dport = ((uint16_t)tcp[2] << 8) | tcp[3];
	uint8_t flags = tcp[13];
	uint32_t payload = ip_total - ihl - tcp_hlen;
	uint32_t src_ip, dst_ip;
	memcpy(&src_ip, ip + 12, 4);
	memcpy(&dst_ip, ip + 16, 4);
	uint32_t local_ip = from_guest ? src_ip : dst_ip;
	uint16_t local_port = from_guest ? sport : dport;
	uint32_t remote_ip = from_guest ? dst_ip : src_ip;
	uint16_t remote_port = from_guest ? dport : sport;

	mii_net_debug_flow_t * f = NULL;
	for (int i = 0; i < MII_NET_DEBUG_FLOWS; i++) {
		mii_net_debug_flow_t * t = &d->flows[i];
		if (t->used && t->local_ip == local_ip &&
				t->local_port == local_port &&
				t->remote_ip == remote_ip &&
				t->remote_port == remote_port) {
			f = t;
			break;
		}
	}
	bool is_new = false;
	if (f && f->state == MII_NET_FLOW_CLOSED &&
			(flags & 0x02) && !(flags & 0x10)) {
		memset(f, 0, sizeof(*f));
		f = NULL;
	}
	if (!f) {
		f = _mii_net_flow_get(c, local_ip, local_port,
				remote_ip, remote_port, &is_new);
		if (!f)
			return;
		if (is_new) {
			d->flow_opens++;
			_mii_net_stat_inc(&_mii_net_stats.flow_opens);
			char name[80];
			_mii_net_flow_name(f, name, sizeof(name));
			_mii_net_log(c, 0, "TCP OPEN %s", name);
		}
	}
	if (!f)
		return;
	uint32_t ms = _mii_net_uptime_ms();
	f->last_ms = ms;
	if (from_guest) {
		f->tx_packets++;
		f->tx_bytes += payload;
	} else {
		f->rx_packets++;
		f->rx_bytes += payload;
	}
	char fb[32], name[80];
	_mii_net_tcp_flags(flags, fb, sizeof(fb));
	_mii_net_flow_name(f, name, sizeof(name));
	_mii_net_trace(c, "TCP %s->%s %s flags=%s len=%u",
			from_guest ? "guest" : "host",
			from_guest ? "host" : "guest", name, fb, payload);

	if (flags & 0x04) {	// RST
		f->state = MII_NET_FLOW_CLOSED;
		_mii_net_flow_closed(c, f,
				from_guest ? MII_NET_CLOSE_LOCAL :
						MII_NET_CLOSE_REMOTE,
				from_guest ? "guest sent RST" :
						"remote sent RST");
		return;
	}
	if (flags & 0x02) {	// SYN
		if (from_guest) {
			if (f->state == MII_NET_FLOW_FREE ||
					f->state == MII_NET_FLOW_CLOSED)
				f->state = MII_NET_FLOW_SYN_SENT;
			else if (f->state == MII_NET_FLOW_ESTABLISHED) {
				/* new connection reusing the tuple */
				f->state = MII_NET_FLOW_SYN_SENT;
			}
		} else {
			if (flags & 0x10)
				f->state = MII_NET_FLOW_SYN_RECV;
		}
		return;
	}
	if (flags & 0x01) {	// FIN
		uint8_t bit = from_guest ? 1 : 2;
		f->fin_mask |= bit;
		if (f->fin_mask == 3)
			f->state = MII_NET_FLOW_CLOSED;
		else
			f->state = MII_NET_FLOW_CLOSING;
		_mii_net_flow_closed(c, f,
				from_guest ? MII_NET_CLOSE_LOCAL :
						MII_NET_CLOSE_REMOTE,
				from_guest ? "guest sent FIN" :
						"remote sent FIN");
		return;
	}
	if (!from_guest && f->state == MII_NET_FLOW_SYN_RECV &&
			(flags & 0x10)) {
		f->state = MII_NET_FLOW_ESTABLISHED;
		_mii_net_log(c, 0, "TCP ESTABLISHED %s", name);
		return;
	}
	if (from_guest && (f->state == MII_NET_FLOW_SYN_SENT ||
				f->state == MII_NET_FLOW_SYN_RECV) &&
			(flags & 0x10)) {
		f->state = MII_NET_FLOW_ESTABLISHED;
		_mii_net_log(c, 0, "TCP ESTABLISHED %s", name);
	}
}

static void
_mii_net_gcmd_push(
		uint8_t type,
		mii_net_client_t * c)
{
	mii_net_gcmd_t cmd = { .type = type, .client = c };
	while (mii_net_gcmd_fifo_isfull(&_mii_net_gcmd))
		usleep(100);
	mii_net_gcmd_fifo_write(&_mii_net_gcmd, cmd);
}

static int
_mii_net_cmd_push(
		mii_net_client_t * c,
		const mii_net_cmd_t * cmd)
{
	if (mii_net_cmd_fifo_isfull(&c->cmd))
		return -1;
	mii_net_cmd_fifo_write(&c->cmd, *cmd);
	_mii_net_wake();
	return 0;
}

static void
_mii_net_client_worker_reset(
		mii_net_client_t * c )
{
	if (c->fd >= 0) {
		close(c->fd);
		c->fd = -1;
	}
	while (c->tx_head) {
		mii_net_tx_t * t = c->tx_head;
		c->tx_head = t->next;
		free(t->data);
		free(t);
	}
	c->tx_tail = NULL;
	c->mode = 0;
	c->flags = 0;
	c->raw_active = 0;
	c->listening = 0;
	c->connecting = 0;
	c->connected = 0;
	c->bound = 0;
	c->local_port = 0;
}

void
mii_net_client_start(
		mii_net_client_t * c )
{
	if (!c)
		return;
	if (c->state == MII_NET_STATE_STARTING ||
			c->state == MII_NET_STATE_RUNNING)
		return;
	if (c->state == MII_NET_STATE_STOPPING)
		return;
	c->state = MII_NET_STATE_STARTING;
	c->active = true;
	_mii_net_active++;
	if (!_mii_net_thread_running) {
		if (socketpair(AF_UNIX, SOCK_STREAM, 0, _mii_net_signal) < 0) {
			perror("mii_net socketpair");
			c->active = false;
			_mii_net_active--;
			c->state = MII_NET_STATE_STOPPED;
			return;
		}
		for (int i = 0; i < 2; i++) {
			int flags = fcntl(_mii_net_signal[i], F_GETFL, 0);
			if (flags >= 0)
				fcntl(_mii_net_signal[i], F_SETFL,
						flags | O_NONBLOCK);
		}
		_mii_net_gcmd_push(MII_NET_GCMD_START, c);
		if (pthread_create(&_mii_net_thread_id, NULL,
					_mii_net_thread_main, NULL) != 0) {
			perror("mii_net pthread_create");
			close(_mii_net_signal[0]);
			close(_mii_net_signal[1]);
			_mii_net_signal[0] = _mii_net_signal[1] = -1;
			mii_net_gcmd_fifo_reset(&_mii_net_gcmd);
			c->active = false;
			_mii_net_active--;
			c->state = MII_NET_STATE_STOPPED;
			return;
		}
		_mii_net_thread_running = true;
	} else {
		_mii_net_gcmd_push(MII_NET_GCMD_START, c);
		_mii_net_wake();
	}
}

void
mii_net_client_stop(
		mii_net_client_t * c )
{
	if (!c)
		return;
	if (c->state == MII_NET_STATE_STARTING ||
			c->state == MII_NET_STATE_RUNNING) {
		c->state = MII_NET_STATE_STOPPING;
		_mii_net_gcmd_push(MII_NET_GCMD_STOP, c);
		_mii_net_wake();
		while (c->state != MII_NET_STATE_STOPPED)
			usleep(1000);
	}
	if (c->active) {
		c->active = false;
		_mii_net_active--;
	}
	if (_mii_net_active == 0 && _mii_net_thread_running) {
		_mii_net_gcmd_push(MII_NET_GCMD_TERMINATE, NULL);
		_mii_net_wake();
		pthread_join(_mii_net_thread_id, NULL);
		_mii_net_thread_running = false;
		if (_mii_net_signal[0] >= 0)
			close(_mii_net_signal[0]);
		if (_mii_net_signal[1] >= 0)
			close(_mii_net_signal[1]);
		_mii_net_signal[0] = _mii_net_signal[1] = -1;
		mii_net_gcmd_fifo_reset(&_mii_net_gcmd);
	}
}

mii_net_client_t *
mii_net_client_new(
		const char * name )
{
	mii_net_client_t * c = calloc(1, sizeof(*c));
	if (!c)
		return NULL;
	if (name)
		snprintf(c->name, sizeof(c->name), "%s", name);
	c->state = MII_NET_STATE_INIT;
	c->fd = -1;
	c->debug_idx = _mii_net_debug_alloc(c);
	return c;
}

void
mii_net_client_dispose(
		mii_net_client_t * c )
{
	if (!c)
		return;
	_mii_net_trace(c, "CLIENT DISPOSE");
	mii_net_client_stop(c);
	_mii_net_debug_free(c);
	free(c);
}

static int
_mii_net_emit(
		mii_net_client_t * c,
		uint8_t type,
		uint8_t flags,
		uint8_t error,
		uint32_t ip,
		uint16_t port,
		uint16_t len,
		uint32_t generation )
{
	if (mii_net_event_fifo_isfull(&c->ev))
		return -1;
	if (type == MII_NET_EV_ERROR || type == MII_NET_EV_TIMEOUT)
		_mii_net_stat_inc(&_mii_net_stats.errors);
	_mii_net_stat_inc(&_mii_net_stats.events);
	mii_net_event_t ev = {
		.type = type,
		.mode = c->mode,
		.flags = flags,
		.error = error,
		.len = len,
		.port = port,
		.ip = ip,
		.generation = generation,
	};
	mii_net_event_fifo_write(&c->ev, ev);
	return 0;
}

static int
_mii_net_emit_data(
		mii_net_client_t * c,
		uint32_t ip,
		uint16_t port,
		const uint8_t * data,
		uint32_t len,
		uint32_t generation )
{
	if (len > 0xffff || len > (uint32_t)MII_NET_FIFO_SIZE ||
			mii_net_data_fifo_get_write_size(&c->rx) < len ||
			mii_net_event_fifo_isfull(&c->ev)) {
		_mii_net_stat_inc(&_mii_net_stats.drops);
		mii_net_debug_info_t * d = _mii_net_dbg(c);
		if (d)
			d->rx_dropped++;
		_mii_net_trace(c, "DROP RX %u bytes (fifo full)",
				(unsigned)len);
		return -1;
	}
	if (len)
		mii_net_data_fifo_write_count(&c->rx, len, (uint8_t *)data);
	return _mii_net_emit(c, MII_NET_EV_DATA, 0, 0, ip, port,
				(uint16_t)len, generation);
}

static int
_mii_net_make_socket(
		int type )
{
	int fd = socket(AF_INET, type, 0);
	if (fd < 0)
		return -1;
	int flags = fcntl(fd, F_GETFL, 0);
	if (flags >= 0)
		fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	return fd;
}

static void
_mii_net_txq_append(
		mii_net_client_t * c,
		mii_net_tx_t * t )
{
	t->next = NULL;
	if (c->tx_tail)
		c->tx_tail->next = t;
	else
		c->tx_head = t;
	c->tx_tail = t;
}

static void
_mii_net_flush_tx(
		mii_net_client_t * c )
{
	while (c->tx_head) {
		mii_net_tx_t * t = c->tx_head;
		if (c->fd < 0) {
			_mii_net_emit(c, MII_NET_EV_ERROR, 0, EBADF,
					0, 0, 0, t->generation);
			c->tx_head = t->next;
			if (!c->tx_head)
				c->tx_tail = NULL;
			free(t->data);
			free(t);
			continue;
		}
		if (c->mode == MII_NET_MODE_TCP) {
			if (!c->connected)
				break;
			ssize_t r = send(c->fd, t->data + t->off,
						t->len - t->off, MSG_NOSIGNAL);
			if (r > 0) {
				t->off += r;
				mii_net_debug_info_t * d = _mii_net_dbg(c);
				if (d)
					d->tx_bytes += r;
				_mii_net_stat_add(&_mii_net_stats.tx_bytes, r);
				if (t->off >= t->len) {
					c->tx_head = t->next;
					if (!c->tx_head)
						c->tx_tail = NULL;
					uint32_t orig_len = t->len;
					uint32_t gen = t->generation;
					free(t->data);
					free(t);
					if (d)
						d->tx_packets++;
					_mii_net_stat_inc(&_mii_net_stats.tx_packets);
					_mii_net_trace(c, "TX %u bytes",
							orig_len);
					_mii_net_emit(c, MII_NET_EV_SEND_DONE, 0, 0,
							0, 0, (uint16_t)orig_len, gen);
				} else
					_mii_net_trace(c, "TX %zd bytes (queued)",
							r);
				continue;
			}
			if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK ||
						errno == EINTR))
				break;
			{
				int e = errno ? errno : EPIPE;
				uint32_t gen = t->generation;
				mii_net_debug_info_t * d = _mii_net_dbg(c);
				if (d)
					d->last_error = e;
				int cause = (e == EPIPE || e == ECONNRESET ||
							e == ENOTCONN) ?
							MII_NET_CLOSE_REMOTE :
							MII_NET_CLOSE_ERROR;
				_mii_net_debug_close(c, cause, "send: %s",
						strerror(e));
				_mii_net_client_worker_reset(c);
				_mii_net_emit(c, MII_NET_EV_ERROR, 0, e,
						0, 0, 0, gen);
				return;
			}
		}
		if (c->mode == MII_NET_MODE_UDP) {
			struct sockaddr_in dest = {
				.sin_family = AF_INET,
				.sin_addr.s_addr = t->ip,
				.sin_port = htons(t->port),
			};
			ssize_t r = sendto(c->fd, t->data, t->len, 0,
						(const struct sockaddr *)&dest,
						sizeof(dest));
			if (r >= 0) {
				c->tx_head = t->next;
				if (!c->tx_head)
					c->tx_tail = NULL;
				uint32_t orig_len = t->len;
				uint32_t gen = t->generation;
				uint32_t ip = t->ip;
				uint16_t port = t->port;
				free(t->data);
				free(t);
				mii_net_debug_info_t * d = _mii_net_dbg(c);
				if (d) {
					d->tx_bytes += orig_len;
					d->tx_packets++;
				}
				_mii_net_stat_add(&_mii_net_stats.tx_bytes,
						orig_len);
				_mii_net_stat_inc(&_mii_net_stats.tx_packets);
				_mii_net_trace(c, "TX UDP %u bytes to %08x:%u",
						orig_len, ip, port);
				_mii_net_emit(c, MII_NET_EV_SEND_DONE, 0, 0,
						0, 0, (uint16_t)orig_len, gen);
				continue;
			}
			if (errno == EAGAIN || errno == EWOULDBLOCK ||
						errno == EINTR)
				break;
			{
				int e = errno;
				uint32_t gen = t->generation;
				c->tx_head = t->next;
				if (!c->tx_head)
					c->tx_tail = NULL;
				free(t->data);
				free(t);
				mii_net_debug_info_t * d = _mii_net_dbg(c);
				if (d)
					d->last_error = e;
				_mii_net_log(c, 0, "TX UDP error: %s",
						strerror(e));
				_mii_net_emit(c, MII_NET_EV_ERROR, 0, e,
						0, 0, 0, gen);
				continue;
			}
		}
		break;
	}
}

static void
_mii_net_worker_close(
		mii_net_client_t * c,
		uint8_t flags,
		uint32_t generation )
{
	bool was_connected = c->connected;
	uint8_t mode = c->mode;
	if (was_connected || mode)
		_mii_net_debug_close(c, MII_NET_CLOSE_LOCAL,
				(flags & MII_NET_FLAG_GRACEFUL) ?
					"DISCON command" : "CLOSE command");
	if (c->fd >= 0) {
		if ((flags & MII_NET_FLAG_GRACEFUL) &&
				mode == MII_NET_MODE_TCP)
			shutdown(c->fd, SHUT_WR);
		close(c->fd);
		c->fd = -1;
	}
	_mii_net_client_worker_reset(c);
	c->generation = generation;
	if (was_connected || mode)
		_mii_net_emit(c, MII_NET_EV_CLOSED, flags, 0,
				0, 0, 0, generation);
}

static void
_mii_net_worker_open(
		mii_net_client_t * c,
		const mii_net_cmd_t * cmd )
{
	_mii_net_client_worker_reset(c);
	c->mode = cmd->mode;
	c->flags = cmd->flags;
	c->local_port = cmd->local_port;
	c->generation = cmd->generation;
	mii_net_debug_info_t * d = _mii_net_dbg(c);
	if (d) {
		d->mode = cmd->mode;
		d->state = (cmd->mode == MII_NET_MODE_RAW) ?
					MII_NET_DBG_STATE_RAW : MII_NET_DBG_STATE_OPEN;
		d->local_port = cmd->local_port;
		d->peer_ip = 0;
		d->peer_port = 0;
		d->last_error = 0;
		d->opens++;
	}
	_mii_net_stat_inc(&_mii_net_stats.opens);
	_mii_net_log(c, 0, "OPEN %s local=%u flags=%02x",
			_mii_net_mode_name(cmd->mode), cmd->local_port,
			cmd->flags);
	if (cmd->mode == MII_NET_MODE_RAW) {
#ifdef HAS_LIBSLIRP
		if (_mii_net_slirp_ensure() != NULL) {
			c->raw_active = 1;
			_mii_net_emit(c, MII_NET_EV_OPENED, 0, 0,
					0, 0, 0, c->generation);
		} else {
			if (d)
				d->last_error = ENOSYS;
			_mii_net_debug_close(c, MII_NET_CLOSE_ERROR,
					"open raw: libslirp unavailable");
			_mii_net_emit(c, MII_NET_EV_ERROR, 0, ENOSYS,
					0, 0, 0, c->generation);
		}
#else
		_mii_net_debug_close(c, MII_NET_CLOSE_ERROR,
				"open raw: libslirp unavailable");
		_mii_net_emit(c, MII_NET_EV_ERROR, 0, ENOSYS,
				0, 0, 0, c->generation);
#endif
		return;
	}
	int type = (cmd->mode == MII_NET_MODE_TCP) ?
				SOCK_STREAM : SOCK_DGRAM;
	int fd = _mii_net_make_socket(type);
	if (fd < 0) {
		int e = errno;
		if (d)
			d->last_error = e;
		_mii_net_debug_close(c, MII_NET_CLOSE_ERROR,
				"open: %s", strerror(e));
		_mii_net_emit(c, MII_NET_EV_ERROR, 0, e,
				0, 0, 0, c->generation);
		return;
	}
	int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (cmd->flags & MII_NET_FLAG_BROADCAST)
		setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
	if (cmd->mode == MII_NET_MODE_TCP &&
			(cmd->flags & MII_NET_FLAG_NODELAY))
		setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	if (cmd->mode == MII_NET_MODE_UDP) {
		struct sockaddr_in sin = {
			.sin_family = AF_INET,
			.sin_addr.s_addr = htonl(INADDR_ANY),
			.sin_port = htons(cmd->local_port),
		};
		if (bind(fd, (const struct sockaddr *)&sin, sizeof(sin)) < 0) {
			int e = errno;
			close(fd);
			if (d)
				d->last_error = e;
			_mii_net_debug_close(c, MII_NET_CLOSE_ERROR,
					"bind: %s", strerror(e));
			_mii_net_emit(c, MII_NET_EV_ERROR, 0, e,
					0, 0, 0, c->generation);
			return;
		}
		c->bound = 1;
		c->connected = 1;
	}
	c->fd = fd;
	_mii_net_emit(c, MII_NET_EV_OPENED, 0, 0,
			0, 0, 0, c->generation);
}

static void
_mii_net_worker_listen(
		mii_net_client_t * c,
		const mii_net_cmd_t * cmd )
{
	mii_net_debug_info_t * d = _mii_net_dbg(c);
	if (c->mode != MII_NET_MODE_TCP || c->fd < 0) {
		_mii_net_emit(c, MII_NET_EV_ERROR, 0, EINVAL,
				0, 0, 0, cmd->generation);
		return;
	}
	int one = 1;
	setsockopt(c->fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	uint16_t port = cmd->local_port ? cmd->local_port : c->local_port;
	struct sockaddr_in sin = {
		.sin_family = AF_INET,
		.sin_addr.s_addr = htonl(INADDR_ANY),
		.sin_port = htons(port),
	};
	if (bind(c->fd, (const struct sockaddr *)&sin, sizeof(sin)) < 0) {
		int e = errno;
		close(c->fd);
		c->fd = -1;
		if (d)
			d->last_error = e;
		_mii_net_debug_close(c, MII_NET_CLOSE_ERROR,
				"listen bind: %s", strerror(e));
		_mii_net_emit(c, MII_NET_EV_ERROR, 0, e,
				0, 0, 0, cmd->generation);
		return;
	}
	if (listen(c->fd, 4) < 0) {
		int e = errno;
		close(c->fd);
		c->fd = -1;
		if (d)
			d->last_error = e;
		_mii_net_debug_close(c, MII_NET_CLOSE_ERROR,
				"listen: %s", strerror(e));
		_mii_net_emit(c, MII_NET_EV_ERROR, 0, e,
				0, 0, 0, cmd->generation);
		return;
	}
	c->bound = 1;
	c->listening = 1;
	c->local_port = port;
	if (d) {
		d->state = MII_NET_DBG_STATE_LISTEN;
		d->local_port = port;
		d->listens++;
	}
	_mii_net_stat_inc(&_mii_net_stats.listens);
	_mii_net_log(c, 0, "LISTEN port=%u", port);
	_mii_net_emit(c, MII_NET_EV_LISTENING, 0, 0,
			0, 0, 0, cmd->generation);
}

static void
_mii_net_worker_connect(
		mii_net_client_t * c,
		const mii_net_cmd_t * cmd )
{
	mii_net_debug_info_t * d = _mii_net_dbg(c);
	if (c->mode != MII_NET_MODE_TCP || c->fd < 0) {
		_mii_net_emit(c, MII_NET_EV_ERROR, 0, EINVAL,
				0, 0, 0, cmd->generation);
		return;
	}
	if (!c->bound && c->local_port) {
		struct sockaddr_in sin = {
			.sin_family = AF_INET,
			.sin_addr.s_addr = htonl(INADDR_ANY),
			.sin_port = htons(c->local_port),
		};
		int one = 1;
		setsockopt(c->fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
		if (bind(c->fd, (const struct sockaddr *)&sin, sizeof(sin)) == 0)
			c->bound = 1;
	}
	if (d) {
		d->state = MII_NET_DBG_STATE_CONNECTING;
		d->peer_ip = cmd->ip;
		d->peer_port = cmd->port;
		d->connects++;
	}
	_mii_net_stat_inc(&_mii_net_stats.connects);
	{
		struct in_addr in = { .s_addr = cmd->ip };
		char ips[32];
		inet_ntop(AF_INET, &in, ips, sizeof(ips));
		_mii_net_log(c, 0, "CONNECT %s:%u", ips, cmd->port);
	}
	struct sockaddr_in dest = {
		.sin_family = AF_INET,
		.sin_addr.s_addr = cmd->ip,
		.sin_port = htons(cmd->port),
	};
	int r = connect(c->fd, (const struct sockaddr *)&dest, sizeof(dest));
	if (r == 0) {
		c->connected = 1;
		if (d)
			d->state = MII_NET_DBG_STATE_CONNECTED;
		_mii_net_log(c, 0, "CONNECTED %08x:%u", cmd->ip, cmd->port);
		_mii_net_emit(c, MII_NET_EV_CONNECTED, 0, 0,
				cmd->ip, cmd->port, 0, cmd->generation);
		return;
	}
	if (errno == EINPROGRESS) {
		c->connecting = 1;
		return;
	}
	{
		int e = errno;
		close(c->fd);
		c->fd = -1;
		if (d)
			d->last_error = e;
		_mii_net_debug_close(c, MII_NET_CLOSE_ERROR,
				"connect: %s", strerror(e));
		_mii_net_emit(c, MII_NET_EV_ERROR, 0, e,
				0, 0, 0, cmd->generation);
	}
}

static void
_mii_net_worker_send(
		mii_net_client_t * c,
		const mii_net_cmd_t * cmd )
{
	uint32_t len = cmd->len;
	uint32_t avail = mii_net_data_fifo_get_read_size(&c->tx);
	if (avail < len)
		len = avail;
	if (!len) {
		_mii_net_emit(c, MII_NET_EV_SEND_DONE, 0, 0,
				0, 0, 0, cmd->generation);
		return;
	}
	mii_net_tx_t * t = calloc(1, sizeof(*t));
	if (!t) {
		_mii_net_emit(c, MII_NET_EV_ERROR, 0, ENOMEM,
				0, 0, 0, cmd->generation);
		return;
	}
	t->data = malloc(len);
	if (!t->data) {
		free(t);
		_mii_net_emit(c, MII_NET_EV_ERROR, 0, ENOMEM,
				0, 0, 0, cmd->generation);
		return;
	}
	t->len = mii_net_data_fifo_read_count(&c->tx, len, t->data);
	t->off = 0;
	t->ip = cmd->ip;
	t->port = cmd->port;
	t->flags = cmd->flags;
	t->generation = cmd->generation;
	_mii_net_trace(c, "TX QUEUE %u bytes", len);
	_mii_net_txq_append(c, t);
	_mii_net_flush_tx(c);
}

static void
_mii_net_worker_raw_send(
		mii_net_client_t * c,
		const mii_net_cmd_t * cmd )
{
	uint32_t len = cmd->len;
	uint32_t avail = mii_net_data_fifo_get_read_size(&c->tx);
	if (avail < len)
		len = avail;
	if (len > 0) {
		uint8_t * buf = malloc(len);
		if (!buf) {
			_mii_net_emit(c, MII_NET_EV_ERROR, 0, ENOMEM,
					0, 0, 0, cmd->generation);
			return;
		}
		mii_net_data_fifo_read_count(&c->tx, len, buf);
#ifdef HAS_LIBSLIRP
		if (c->raw_active && _mii_net_slirp) {
			mii_net_debug_info_t * d = _mii_net_dbg(c);
			if (d) {
				d->tx_bytes += len;
				d->tx_packets++;
			}
			_mii_net_stat_add(&_mii_net_stats.tx_bytes, len);
			_mii_net_stat_inc(&_mii_net_stats.tx_packets);
			_mii_net_trace(c, "RAW TX %u bytes", len);
			_mii_net_raw_observe(c, buf, len, true);
			slirp_input(_mii_net_slirp, buf, len);
			free(buf);
			_mii_net_emit(c, MII_NET_EV_SEND_DONE, 0, 0,
					0, 0, (uint16_t)len, cmd->generation);
			return;
		}
#endif
		free(buf);
	}
	_mii_net_emit(c, MII_NET_EV_ERROR, 0, ENOSYS,
			0, 0, 0, cmd->generation);
}

static void
_mii_net_worker_cmd(
		mii_net_client_t * c,
		const mii_net_cmd_t * cmd )
{
	switch (cmd->type) {
		case MII_NET_CMD_OPEN:
			_mii_net_worker_open(c, cmd);
			break;
		case MII_NET_CMD_LISTEN:
			_mii_net_worker_listen(c, cmd);
			break;
		case MII_NET_CMD_CONNECT:
			_mii_net_worker_connect(c, cmd);
			break;
		case MII_NET_CMD_CLOSE:
			_mii_net_worker_close(c, cmd->flags, cmd->generation);
			break;
		case MII_NET_CMD_SEND:
			_mii_net_worker_send(c, cmd);
			break;
		case MII_NET_CMD_RAW_SEND:
			_mii_net_worker_raw_send(c, cmd);
			break;
		case MII_NET_CMD_RESET:
			if (c->mode || c->connected || c->fd >= 0)
				_mii_net_debug_close(c, MII_NET_CLOSE_RESET,
						"card reset");
			_mii_net_client_worker_reset(c);
			c->generation = cmd->generation;
			break;
		default:
			break;
	}
}

static bool
_mii_net_can_read(
		mii_net_client_t * c )
{
	if (mii_net_event_fifo_isfull(&c->ev))
		return false;
	uint32_t room = mii_net_data_fifo_get_write_size(&c->rx);
	if (c->mode == MII_NET_MODE_UDP)
		return room >= MII_NET_DGRAM_MAX;
	return room > 0;
}

static void
_mii_net_worker_accept(
		mii_net_client_t * c )
{
	struct sockaddr_in peer;
	socklen_t plen = sizeof(peer);
	int fd = accept(c->fd, (struct sockaddr *)&peer, &plen);
	if (fd < 0) {
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
			return;
		{
			int e = errno;
			uint32_t gen = c->generation;
			mii_net_debug_info_t * d = _mii_net_dbg(c);
			if (d)
				d->last_error = e;
			_mii_net_debug_close(c, MII_NET_CLOSE_ERROR,
					"accept: %s", strerror(e));
			_mii_net_client_worker_reset(c);
			_mii_net_emit(c, MII_NET_EV_ERROR, 0, e,
					0, 0, 0, gen);
		}
		return;
	}
	int flags = fcntl(fd, F_GETFL, 0);
	if (flags >= 0)
		fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	int one = 1;
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
	close(c->fd);
	c->fd = fd;
	c->listening = 0;
	c->connected = 1;
	c->connecting = 0;
	mii_net_debug_info_t * d = _mii_net_dbg(c);
	if (d) {
		d->state = MII_NET_DBG_STATE_CONNECTED;
		d->peer_ip = peer.sin_addr.s_addr;
		d->peer_port = ntohs(peer.sin_port);
		d->accepts++;
	}
	_mii_net_stat_inc(&_mii_net_stats.accepts);
	{
		struct in_addr in = { .s_addr = peer.sin_addr.s_addr };
		char ips[32];
		inet_ntop(AF_INET, &in, ips, sizeof(ips));
		_mii_net_log(c, 0, "ACCEPTED %s:%u", ips,
				ntohs(peer.sin_port));
	}
	_mii_net_emit(c, MII_NET_EV_ACCEPTED, 0, 0,
			peer.sin_addr.s_addr, ntohs(peer.sin_port), 0,
			c->generation);
}

static void
_mii_net_worker_read_tcp(
		mii_net_client_t * c )
{
	uint32_t room = mii_net_data_fifo_get_write_size(&c->rx);
	if (room > MII_NET_READ_CHUNK)
		room = MII_NET_READ_CHUNK;
	if (!room || mii_net_event_fifo_isfull(&c->ev))
		return;
	uint8_t buf[MII_NET_READ_CHUNK];
	ssize_t r = recv(c->fd, buf, room, 0);
	if (r > 0) {
		mii_net_debug_info_t * d = _mii_net_dbg(c);
		if (d) {
			d->rx_bytes += r;
			d->rx_packets++;
		}
		_mii_net_stat_add(&_mii_net_stats.rx_bytes, r);
		_mii_net_stat_inc(&_mii_net_stats.rx_packets);
		_mii_net_trace(c, "RX %zd bytes", r);
		if (_mii_net_emit_data(c, 0, 0, buf, r, c->generation) < 0)
			{ /* drop already counted */ };
		return;
	}
	if (r == 0) {
		uint32_t gen = c->generation;
		_mii_net_debug_close(c, MII_NET_CLOSE_REMOTE,
				"peer sent FIN");
		_mii_net_client_worker_reset(c);
		_mii_net_emit(c, MII_NET_EV_CLOSED,
				MII_NET_FLAG_GRACEFUL, 0, 0, 0, 0, gen);
		return;
	}
	if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
		return;
	{
		int e = errno;
		uint32_t gen = c->generation;
		mii_net_debug_info_t * d = _mii_net_dbg(c);
		if (d)
			d->last_error = e;
		if (e == ECONNRESET)
			_mii_net_debug_close(c, MII_NET_CLOSE_REMOTE,
					"peer sent RST (ECONNRESET)");
		else
			_mii_net_debug_close(c, MII_NET_CLOSE_ERROR,
					"recv: %s", strerror(e));
		_mii_net_client_worker_reset(c);
		_mii_net_emit(c, MII_NET_EV_ERROR, 0, e,
				0, 0, 0, gen);
	}
}

static void
_mii_net_worker_read_udp(
		mii_net_client_t * c )
{
	uint8_t buf[MII_NET_DGRAM_MAX];
	struct sockaddr_in src;
	socklen_t slen = sizeof(src);
	ssize_t r = recvfrom(c->fd, buf, sizeof(buf), 0,
				(struct sockaddr *)&src, &slen);
	if (r >= 0) {
		mii_net_debug_info_t * d = _mii_net_dbg(c);
		if (d) {
			d->rx_bytes += r;
			d->rx_packets++;
		}
		_mii_net_stat_add(&_mii_net_stats.rx_bytes, r);
		_mii_net_stat_inc(&_mii_net_stats.rx_packets);
		_mii_net_trace(c, "RX UDP %zd bytes", r);
		_mii_net_emit_data(c, src.sin_addr.s_addr,
				ntohs(src.sin_port), buf, r, c->generation);
		return;
	}
	if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
		return;
	{
		int e = errno ? errno : ECONNRESET;
		uint32_t gen = c->generation;
		mii_net_debug_info_t * d = _mii_net_dbg(c);
		if (d)
			d->last_error = e;
		_mii_net_debug_close(c, MII_NET_CLOSE_ERROR,
				"recv: %s", strerror(e));
		_mii_net_client_worker_reset(c);
		_mii_net_emit(c, MII_NET_EV_ERROR, 0, e,
				0, 0, 0, gen);
	}
}

static void
_mii_net_worker_connect_done(
		mii_net_client_t * c )
{
	int err = 0;
	socklen_t len = sizeof(err);
	if (getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0)
		err = errno;
	if (err == 0) {
		c->connecting = 0;
		c->connected = 1;
		mii_net_debug_info_t * d = _mii_net_dbg(c);
		if (d)
			d->state = MII_NET_DBG_STATE_CONNECTED;
		_mii_net_log(c, 0, "CONNECTED");
		_mii_net_emit(c, MII_NET_EV_CONNECTED, 0, 0,
				0, 0, 0, c->generation);
		return;
	}
	uint32_t gen = c->generation;
	mii_net_debug_info_t * d = _mii_net_dbg(c);
	if (d)
		d->last_error = err;
	_mii_net_debug_close(c, MII_NET_CLOSE_ERROR,
			"connect: %s", strerror(err));
	_mii_net_client_worker_reset(c);
	_mii_net_emit(c, MII_NET_EV_ERROR, 0, err,
			0, 0, 0, gen);
}

static void
_mii_net_worker_client_events(
		mii_net_client_t * c,
		short revents )
{
	if (!revents)
		return;
	if (c->connecting &&
			(revents & (POLLOUT | POLLERR | POLLHUP))) {
		_mii_net_worker_connect_done(c);
		revents &= ~POLLOUT;
	}
	if (c->listening && c->fd >= 0 && (revents & POLLIN)) {
		_mii_net_worker_accept(c);
		revents &= ~POLLIN;
	}
	if (c->connected && c->fd >= 0) {
		if (c->mode == MII_NET_MODE_TCP &&
				(revents & (POLLIN | POLLHUP | POLLERR)))
			_mii_net_worker_read_tcp(c);
		if (c->mode == MII_NET_MODE_UDP &&
				(revents & (POLLIN | POLLERR)))
			_mii_net_worker_read_udp(c);
	}
	if (c->connected && c->fd >= 0 && (revents & POLLOUT))
		_mii_net_flush_tx(c);
	if (c->mode == MII_NET_MODE_UDP && c->fd >= 0 &&
			(revents & POLLOUT))
		_mii_net_flush_tx(c);
}

static short
_mii_net_client_poll_events(
		mii_net_client_t * c )
{
	if (c->fd < 0)
		return 0;
	short ev = 0;
	if (c->listening)
		ev |= POLLIN;
	if (c->connecting)
		ev |= POLLOUT;
	if (c->connected) {
		if (c->mode == MII_NET_MODE_TCP) {
			if (_mii_net_can_read(c))
				ev |= POLLIN;
		} else if (c->mode == MII_NET_MODE_UDP) {
			if (_mii_net_can_read(c))
				ev |= POLLIN;
		}
		if (c->tx_head)
			ev |= POLLOUT;
	}
	if (c->mode == MII_NET_MODE_UDP && c->tx_head)
		ev |= POLLOUT;
	return ev;
}

/*
 * Optional libslirp user-mode stack for MAC Raw mode.
 */
#ifdef HAS_LIBSLIRP
typedef struct mii_net_slirp_timer_t {
	struct mii_net_slirp_timer_t * next;
	SlirpTimerCb	cb;
	void *			cb_opaque;
	int64_t			expire;
	bool			active;
} mii_net_slirp_timer_t;

static mii_net_slirp_timer_t * _mii_net_slirp_timers;

static ssize_t
_mii_net_slirp_send_packet(
		const void * buf,
		size_t len,
		void * opaque )
{
	mii_net_client_t * c;
	STAILQ_FOREACH(c, &_mii_net_started, self) {
		if (c->raw_active && c->mode == MII_NET_MODE_RAW) {
			mii_net_debug_info_t * d = _mii_net_dbg(c);
			if (d) {
				d->rx_bytes += len;
				d->rx_packets++;
			}
			_mii_net_stat_add(&_mii_net_stats.rx_bytes, len);
			_mii_net_stat_inc(&_mii_net_stats.rx_packets);
			_mii_net_trace(c, "RAW RX %zu bytes", len);
			_mii_net_raw_observe(c, buf, len, false);
			_mii_net_emit_data(c, 0, 0, buf, len, c->generation);
			break;
		}
	}
	(void)opaque;
	return len;
}

static void
_mii_net_slirp_guest_error(
		const char * msg,
		void * opaque )
{
	printf("mii_net slirp: guest error: %s\n", msg);
	(void)opaque;
}

static int64_t
_mii_net_slirp_clock_get_ns(
		void * opaque )
{
	(void)opaque;
	return _mii_net_now_ns();
}

static void *
_mii_net_slirp_timer_new(
		SlirpTimerCb cb,
		void * cb_opaque,
		void * opaque )
{
	mii_net_slirp_timer_t * t = calloc(1, sizeof(*t));
	if (!t)
		return NULL;
	t->cb = cb;
	t->cb_opaque = cb_opaque;
	t->next = _mii_net_slirp_timers;
	_mii_net_slirp_timers = t;
	(void)opaque;
	return t;
}

static void
_mii_net_slirp_timer_free(
		void * timer,
		void * opaque )
{
	mii_net_slirp_timer_t ** pp = &_mii_net_slirp_timers;
	while (*pp) {
		if (*pp == timer) {
			*pp = (*pp)->next;
			free(timer);
			break;
		}
		pp = &(*pp)->next;
	}
	(void)opaque;
}

static void
_mii_net_slirp_timer_mod(
		void * timer,
		int64_t expire_time,
		void * opaque )
{
	mii_net_slirp_timer_t * t = timer;
	if (!t)
		return;
	t->expire = expire_time;
	t->active = true;
	(void)opaque;
}

static void
_mii_net_slirp_register_poll_fd(
		int fd,
		void * opaque )
{
	(void)fd;
	(void)opaque;
}

static void
_mii_net_slirp_unregister_poll_fd(
		int fd,
		void * opaque )
{
	(void)fd;
	(void)opaque;
}

static void
_mii_net_slirp_notify(
		void * opaque )
{
	(void)opaque;
}

static void
_mii_net_slirp_handle_timers(void)
{
	int64_t now = _mii_net_now_ms();
	mii_net_slirp_timer_t * t = _mii_net_slirp_timers;
	while (t) {
		mii_net_slirp_timer_t * next = t->next;
		if (t->active && t->expire <= now) {
			t->active = false;
			if (t->cb)
				t->cb(t->cb_opaque);
		}
		t = next;
	}
}

static int
_mii_net_slirp_timeout_ms(void)
{
	int64_t now = _mii_net_now_ms();
	int timeout = 1000;
	mii_net_slirp_timer_t * t = _mii_net_slirp_timers;
	while (t) {
		if (t->active) {
			int64_t d = t->expire - now;
			if (d < 0)
				d = 0;
			if (d < timeout)
				timeout = (int)d;
		}
		t = t->next;
	}
	return timeout;
}

static Slirp *
_mii_net_slirp_ensure(void)
{
	if (_mii_net_slirp)
		return _mii_net_slirp;
	SlirpConfig cfg = {
		.version = 4,
		.restricted = 0,
		.in_enabled = true,
		.vnetwork = { .s_addr = htonl(0x0a000200) }, // 10.0.2.0
		.vnetmask = { .s_addr = htonl(0xffffff00) },
		.vhost = { .s_addr = htonl(0x0a000202) }, // 10.0.2.2
		.in6_enabled = false,
		.vdhcp_start = { .s_addr = htonl(0x0a00020f) }, // 10.0.2.15
		.vnameserver = { .s_addr = htonl(0x0a000203) }, // 10.0.2.3
		.vdomainname = "localdomain",
		.if_mtu = 1500,
		.if_mru = 1500,
		.disable_host_loopback = false,
		.enable_emu = false,
		.disable_dns = false,
		.disable_dhcp = false,
	};
	static SlirpCb cb;
	cb = (SlirpCb){
		.send_packet = _mii_net_slirp_send_packet,
		.guest_error = _mii_net_slirp_guest_error,
		.clock_get_ns = _mii_net_slirp_clock_get_ns,
		.timer_new = _mii_net_slirp_timer_new,
		.timer_free = _mii_net_slirp_timer_free,
		.timer_mod = _mii_net_slirp_timer_mod,
		.register_poll_fd = _mii_net_slirp_register_poll_fd,
		.unregister_poll_fd = _mii_net_slirp_unregister_poll_fd,
		.notify = _mii_net_slirp_notify,
	};
	_mii_net_slirp = slirp_new(&cfg, &cb, NULL);
	if (!_mii_net_slirp)
		printf("mii_net: failed to initialize libslirp\n");
	return _mii_net_slirp;
}

static void
_mii_net_slirp_cleanup(void)
{
	if (_mii_net_slirp) {
		slirp_cleanup(_mii_net_slirp);
		_mii_net_slirp = NULL;
	}
	while (_mii_net_slirp_timers) {
		mii_net_slirp_timer_t * t = _mii_net_slirp_timers;
		_mii_net_slirp_timers = t->next;
		free(t);
	}
}
#endif

typedef struct mii_net_poll_ctx_t {
	struct pollfd *		fds;
	mii_net_client_t **	map;
	int					fd_count;
	int					fd_cap;
} mii_net_poll_ctx_t;

static int
_mii_net_poll_add(
		mii_net_poll_ctx_t * ctx,
		int fd,
		short events,
		mii_net_client_t * c )
{
	if (ctx->fd_count >= ctx->fd_cap) {
		int cap = ctx->fd_cap ? ctx->fd_cap * 2 : 16;
		struct pollfd * nf = realloc(ctx->fds,
					cap * sizeof(*nf));
		if (!nf)
			return -1;
		ctx->fds = nf;
		mii_net_client_t ** nm = realloc(ctx->map,
					cap * sizeof(*nm));
		if (!nm)
			return -1;
		ctx->map = nm;
		ctx->fd_cap = cap;
	}
	int idx = ctx->fd_count++;
	ctx->fds[idx].fd = fd;
	ctx->fds[idx].events = events;
	ctx->fds[idx].revents = 0;
	ctx->map[idx] = c;
	return idx;
}

#ifdef HAS_LIBSLIRP
static int
_mii_net_slirp_add_poll(
		MII_NET_SLIRP_SOCKET fd,
		int events,
		void * opaque )
{
	mii_net_poll_ctx_t * ctx = opaque;
	short pev = 0;
	if (events & SLIRP_POLL_IN)
		pev |= POLLIN;
	if (events & SLIRP_POLL_OUT)
		pev |= POLLOUT;
	if (events & SLIRP_POLL_PRI)
		pev |= POLLPRI;
	return _mii_net_poll_add(ctx, (int)fd, pev, NULL);
}

static int
_mii_net_slirp_get_revents(
		int idx,
		void * opaque )
{
	mii_net_poll_ctx_t * ctx = opaque;
	if (idx < 0 || idx >= ctx->fd_count)
		return 0;
	short re = ctx->fds[idx].revents;
	int res = 0;
	if (re & POLLIN)
		res |= SLIRP_POLL_IN;
	if (re & POLLOUT)
		res |= SLIRP_POLL_OUT;
	if (re & POLLPRI)
		res |= SLIRP_POLL_PRI;
	if (re & POLLERR)
		res |= SLIRP_POLL_ERR;
	if (re & POLLHUP)
		res |= SLIRP_POLL_HUP;
	return res;
}
#endif

static bool
_mii_net_worker_global_cmds(void)
{
	bool terminate = false;
	while (!mii_net_gcmd_fifo_isempty(&_mii_net_gcmd)) {
		mii_net_gcmd_t cmd = mii_net_gcmd_fifo_read(&_mii_net_gcmd);
		switch (cmd.type) {
			case MII_NET_GCMD_START:
				if (cmd.client) {
					_mii_net_client_worker_reset(cmd.client);
					STAILQ_INSERT_TAIL(&_mii_net_started,
							cmd.client, self);
					cmd.client->state = MII_NET_STATE_RUNNING;
				}
				break;
			case MII_NET_GCMD_STOP:
				if (cmd.client) {
					_mii_net_client_worker_reset(cmd.client);
					STAILQ_REMOVE(&_mii_net_started,
							cmd.client, mii_net_client_t, self);
					cmd.client->state = MII_NET_STATE_STOPPED;
				}
				break;
			case MII_NET_GCMD_TERMINATE:
				terminate = true;
				break;
		}
	}
	return terminate;
}

static void
_mii_net_worker_handle_cmds(void)
{
	mii_net_client_t * c;
	STAILQ_FOREACH(c, &_mii_net_started, self) {
		while (!mii_net_cmd_fifo_isempty(&c->cmd)) {
			mii_net_cmd_t cmd = mii_net_cmd_fifo_read(&c->cmd);
			_mii_net_stat_inc(&_mii_net_stats.commands);
			_mii_net_worker_cmd(c, &cmd);
		}
		_mii_net_flush_tx(c);
	}
}

static void *
_mii_net_thread_main(
		void * param )
{
	(void)param;
	printf("mii_net: thread start\n");
	for (;;) {
		if (_mii_net_worker_global_cmds())
			break;
		_mii_net_worker_handle_cmds();

		mii_net_poll_ctx_t ctx = {0};
		_mii_net_poll_add(&ctx, _mii_net_signal[0], POLLIN, NULL);
		mii_net_client_t * c;
		STAILQ_FOREACH(c, &_mii_net_started, self) {
			short ev = _mii_net_client_poll_events(c);
			if (ev)
				_mii_net_poll_add(&ctx, c->fd, ev, c);
		}
		int timeout = 1000;
#ifdef HAS_LIBSLIRP
		uint32_t slirp_timeout = 1000;
		int slirp_active = _mii_net_slirp != NULL;
		if (slirp_active) {
			MII_NET_SLIRP_POLLFDS_FILL(_mii_net_slirp, &slirp_timeout,
					_mii_net_slirp_add_poll, &ctx);
			int st = _mii_net_slirp_timeout_ms();
			if (st < timeout)
				timeout = st;
			if (slirp_timeout != UINT32_MAX &&
					slirp_timeout < (uint32_t)timeout)
				timeout = (int)slirp_timeout;
		}
#endif
		int r = poll(ctx.fds, ctx.fd_count, timeout);
		if (r < 0) {
			if (errno != EINTR)
				perror("mii_net poll");
			free(ctx.fds);
			free(ctx.map);
			continue;
		}
		if (r > 0 && (ctx.fds[0].revents & POLLIN)) {
			uint8_t buf[32];
			while (read(_mii_net_signal[0], buf, sizeof(buf)) > 0)
				; // drain wakeup
		}
		for (int i = 1; i < ctx.fd_count; i++) {
			if (!ctx.map[i] || !ctx.fds[i].revents)
				continue;
			_mii_net_worker_client_events(ctx.map[i],
					ctx.fds[i].revents);
		}
#ifdef HAS_LIBSLIRP
		if (slirp_active) {
			slirp_pollfds_poll(_mii_net_slirp, r < 0,
					_mii_net_slirp_get_revents, &ctx);
			_mii_net_slirp_handle_timers();
		}
#endif
		free(ctx.fds);
		free(ctx.map);
		_mii_net_worker_handle_cmds();
	}
	_mii_net_worker_handle_cmds();
#ifdef HAS_LIBSLIRP
	_mii_net_slirp_cleanup();
#endif
	printf("mii_net: thread stop\n");
	return NULL;
}

int
mii_net_client_open(
		mii_net_client_t * c,
		uint8_t mode,
		uint16_t local_port,
		uint8_t flags,
		uint32_t generation )
{
	if (!c)
		return -1;
	mii_net_client_start(c);
	mii_net_cmd_t cmd = {
		.type = MII_NET_CMD_OPEN,
		.mode = mode,
		.flags = flags,
		.local_port = local_port,
		.generation = generation,
	};
	return _mii_net_cmd_push(c, &cmd);
}

int
mii_net_client_listen(
		mii_net_client_t * c,
		uint16_t local_port,
		uint8_t flags,
		uint32_t generation )
{
	if (!c)
		return -1;
	mii_net_client_start(c);
	mii_net_cmd_t cmd = {
		.type = MII_NET_CMD_LISTEN,
		.flags = flags,
		.local_port = local_port,
		.generation = generation,
	};
	return _mii_net_cmd_push(c, &cmd);
}

int
mii_net_client_connect(
		mii_net_client_t * c,
		uint32_t ip,
		uint16_t port,
		uint32_t generation )
{
	if (!c)
		return -1;
	mii_net_client_start(c);
	mii_net_cmd_t cmd = {
		.type = MII_NET_CMD_CONNECT,
		.ip = ip,
		.port = port,
		.generation = generation,
	};
	return _mii_net_cmd_push(c, &cmd);
}

int
mii_net_client_close(
		mii_net_client_t * c,
		uint8_t flags,
		uint32_t generation )
{
	if (!c)
		return -1;
	if (c->state != MII_NET_STATE_RUNNING &&
			c->state != MII_NET_STATE_STARTING)
		return 0;
	mii_net_cmd_t cmd = {
		.type = MII_NET_CMD_CLOSE,
		.flags = flags,
		.generation = generation,
	};
	return _mii_net_cmd_push(c, &cmd);
}

int
mii_net_client_send(
		mii_net_client_t * c,
		const uint8_t * data,
		uint32_t len,
		uint32_t ip,
		uint16_t port,
		uint8_t flags,
		uint32_t generation )
{
	if (!c)
		return -1;
	mii_net_client_start(c);
	if (len > mii_net_data_fifo_get_write_size(&c->tx))
		return -1;
	if (len)
		mii_net_data_fifo_write_count(&c->tx, len, (uint8_t *)data);
	__sync_synchronize();
	mii_net_cmd_t cmd = {
		.type = MII_NET_CMD_SEND,
		.flags = flags,
		.ip = ip,
		.port = port,
		.len = len,
		.generation = generation,
	};
	return _mii_net_cmd_push(c, &cmd);
}

int
mii_net_client_raw_send(
		mii_net_client_t * c,
		const uint8_t * data,
		uint32_t len,
		uint32_t generation )
{
	if (!c)
		return -1;
	mii_net_client_start(c);
	if (len > mii_net_data_fifo_get_write_size(&c->tx))
		return -1;
	if (len)
		mii_net_data_fifo_write_count(&c->tx, len, (uint8_t *)data);
	__sync_synchronize();
	mii_net_cmd_t cmd = {
		.type = MII_NET_CMD_RAW_SEND,
		.len = len,
		.generation = generation,
	};
	return _mii_net_cmd_push(c, &cmd);
}

int
mii_net_client_reset(
		mii_net_client_t * c,
		uint32_t generation )
{
	if (!c)
		return -1;
	if (c->state != MII_NET_STATE_RUNNING &&
			c->state != MII_NET_STATE_STARTING)
		return 0;
	mii_net_cmd_t cmd = {
		.type = MII_NET_CMD_RESET,
		.generation = generation,
	};
	return _mii_net_cmd_push(c, &cmd);
}

int
mii_net_client_event_peek(
		mii_net_client_t * c,
		mii_net_event_t * ev )
{
	if (!c || !ev || mii_net_event_fifo_isempty(&c->ev))
		return 0;
	*ev = mii_net_event_fifo_read_at(&c->ev, 0);
	return 1;
}

int
mii_net_client_event_pop(
		mii_net_client_t * c,
		mii_net_event_t * ev )
{
	if (!c || !ev || mii_net_event_fifo_isempty(&c->ev))
		return 0;
	*ev = mii_net_event_fifo_read(&c->ev);
	return 1;
}

uint32_t
mii_net_client_data_read(
		mii_net_client_t * c,
		uint8_t * data,
		uint32_t len )
{
	if (!c || !data || !len)
		return 0;
	uint32_t avail = mii_net_data_fifo_get_read_size(&c->rx);
	if (len > avail)
		len = avail;
	if (!len)
		return 0;
	return mii_net_data_fifo_read_count(&c->rx, len, data);
}

uint32_t
mii_net_client_data_available(
		mii_net_client_t * c )
{
	if (!c)
		return 0;
	return mii_net_data_fifo_get_read_size(&c->rx);
}

bool
mii_net_raw_available(void)
{
#ifdef HAS_LIBSLIRP
	return true;
#else
	return false;
#endif
}

void
mii_net_debug_trace(
		bool enable )
{
	__atomic_store_n(&_mii_net_trace_on, enable ? 1 : 0, __ATOMIC_RELAXED);
}

bool
mii_net_debug_trace_enabled(void)
{
	return __atomic_load_n(&_mii_net_trace_on, __ATOMIC_RELAXED) != 0;
}

static void
_mii_net_debug_ip(
		char * dst,
		size_t len,
		uint32_t ip )
{
	if (!ip) {
		snprintf(dst, len, "-");
		return;
	}
	struct in_addr in = { .s_addr = ip };
	if (!inet_ntop(AF_INET, &in, dst, len))
		snprintf(dst, len, "%08x", ip);
}

void
mii_net_debug_dump(
		FILE * out )
{
	if (!out)
		out = stdout;
	fprintf(out,
			"mii_net: thread=%s active=%d trace=%s\n",
			_mii_net_thread_running ? "running" : "stopped",
			_mii_net_active,
			mii_net_debug_trace_enabled() ? "ON" : "OFF");
	fprintf(out,
			"  stats: cmd=%llu ev=%llu open=%llu listen=%llu "
			"connect=%llu accept=%llu close(local/remote/error/reset)="
			"%llu/%llu/%llu/%llu "
			"tcp(open/local/remote/error)=%llu/%llu/%llu/%llu "
			"tx=%llu/%llu rx=%llu/%llu drops=%llu errors=%llu\n",
			(unsigned long long)_mii_net_stats.commands,
			(unsigned long long)_mii_net_stats.events,
			(unsigned long long)_mii_net_stats.opens,
			(unsigned long long)_mii_net_stats.listens,
			(unsigned long long)_mii_net_stats.connects,
			(unsigned long long)_mii_net_stats.accepts,
			(unsigned long long)_mii_net_stats.closes_local,
			(unsigned long long)_mii_net_stats.closes_remote,
			(unsigned long long)_mii_net_stats.closes_error,
			(unsigned long long)_mii_net_stats.closes_reset,
			(unsigned long long)_mii_net_stats.flow_opens,
			(unsigned long long)_mii_net_stats.flow_closes_local,
			(unsigned long long)_mii_net_stats.flow_closes_remote,
			(unsigned long long)_mii_net_stats.flow_closes_error,
			(unsigned long long)_mii_net_stats.tx_packets,
			(unsigned long long)_mii_net_stats.tx_bytes,
			(unsigned long long)_mii_net_stats.rx_packets,
			(unsigned long long)_mii_net_stats.rx_bytes,
			(unsigned long long)_mii_net_stats.drops,
			(unsigned long long)_mii_net_stats.errors);
	for (int i = 0; i < MII_NET_DEBUG_SLOTS; i++) {
		if (__atomic_load_n(&_mii_net_debug[i].active,
					__ATOMIC_ACQUIRE) != MII_NET_DBG_ACTIVE)
			continue;
		mii_net_debug_info_t snap = _mii_net_debug[i];
		char ip[32];
		_mii_net_debug_ip(ip, sizeof(ip), snap.peer_ip);
		fprintf(out,
				"  #%u %-22s mode=%-3s state=%-10s local=%u "
				"peer=%s:%u\n",
				snap.id, snap.name,
				_mii_net_mode_name(snap.mode),
				_mii_net_state_name(snap.state),
				snap.local_port, ip, snap.peer_port);
		fprintf(out,
				"     tx=%llu/%u rx=%llu/%u drops=%u "
				"open=%u listen=%u connect=%u accept=%u "
				"close L/R/E/X=%u/%u/%u/%u err=%u\n",
				(unsigned long long)snap.tx_bytes,
				snap.tx_packets,
				(unsigned long long)snap.rx_bytes,
				snap.rx_packets,
				snap.rx_dropped,
				snap.opens, snap.listens,
				snap.connects, snap.accepts,
				snap.closes_local, snap.closes_remote,
				snap.closes_error, snap.closes_reset,
				snap.last_error);
		if (snap.last_close[0])
			fprintf(out, "     last_close: %s\n",
					snap.last_close);
		if (snap.flow_opens || snap.flow_closes_local ||
				snap.flow_closes_remote ||
				snap.flow_closes_error) {
			fprintf(out, "     tcp flows: open=%u close L/R/E=%u/%u/%u\n",
					snap.flow_opens, snap.flow_closes_local,
					snap.flow_closes_remote,
					snap.flow_closes_error);
			for (int fi = 0; fi < MII_NET_DEBUG_FLOWS; fi++) {
				mii_net_debug_flow_t * fl = &snap.flows[fi];
				if (!fl->used)
					continue;
				char lip[32], rip[32], close[80];
				_mii_net_debug_ip(lip, sizeof(lip), fl->local_ip);
				_mii_net_debug_ip(rip, sizeof(rip), fl->remote_ip);
				close[0] = 0;
				if (fl->close_text[0])
					snprintf(close, sizeof(close),
							" last_close=%s", fl->close_text);
				fprintf(out,
						"       tcp %s:%u <-> %s:%u state=%s "
						"tx=%u/%llu rx=%u/%llu last=%u.%03us%s\n",
						lip, fl->local_port, rip, fl->remote_port,
						_mii_net_flow_state_name(fl->state),
						fl->tx_packets,
						(unsigned long long)fl->tx_bytes,
						fl->rx_packets,
						(unsigned long long)fl->rx_bytes,
						fl->last_ms / 1000,
						fl->last_ms % 1000,
						close);
			}
		}
		uint32_t count = snap.log_seq < MII_NET_DEBUG_LOG ?
					snap.log_seq : MII_NET_DEBUG_LOG;
		uint32_t start = snap.log_seq - count;
		for (uint32_t k = 0; k < count; k++) {
			mii_net_debug_log_t * e = &snap.log[
					(start + k) % MII_NET_DEBUG_LOG];
			fprintf(out, "     %u.%03u %s\n",
					e->ms / 1000, e->ms % 1000, e->text);
		}
	}
	fflush(out);
}

void
mii_net_debug_clear(void)
{
	memset(&_mii_net_stats, 0, sizeof(_mii_net_stats));
	for (int i = 0; i < MII_NET_DEBUG_SLOTS; i++) {
		mii_net_debug_info_t * d = &_mii_net_debug[i];
		if (__atomic_load_n(&d->active, __ATOMIC_ACQUIRE) !=
				MII_NET_DBG_ACTIVE)
			continue;
		d->opens = d->listens = d->connects = d->accepts = 0;
		d->closes_local = d->closes_remote = 0;
		d->closes_error = d->closes_reset = 0;
		d->rx_packets = d->tx_packets = d->rx_dropped = 0;
		d->rx_bytes = d->tx_bytes = 0;
		d->last_error = 0;
		d->last_close_ms = 0;
		d->last_close[0] = 0;
		d->flow_opens = 0;
		d->flow_closes_local = d->flow_closes_remote = 0;
		d->flow_closes_error = 0;
		memset(d->flows, 0, sizeof(d->flows));
		d->log_seq = 0;
		memset(d->log, 0, sizeof(d->log));
	}
}
