/*
 * mii_uthernet2.c
 *
 * Copyright (C) 2026 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * Uthernet II card emulation.  The card is a WIZnet W5100 on the Apple II
 * slot bus; it has no ROM and exposes its indirect bus interface at the
 * four slot I/O locations $C0x4-$C0x7.
 *
 * The host side uses the shared lock-free mii_net worker service.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include <unistd.h>

#include "mii.h"
#include "mii_bank.h"
#include "mii_net.h"

enum {
	W5100_MR			= 0x0000,
	W5100_IR			= 0x0015,
	W5100_IMR			= 0x0016,
	W5100_RTR0			= 0x0017,
	W5100_RTR1			= 0x0018,
	W5100_RCR			= 0x0019,
	W5100_RMSR			= 0x001A,
	W5100_TMSR			= 0x001B,
	W5100_PTIMER		= 0x0028,

	W5100_SOCK_BASE		= 0x0400,
	W5100_TX_BASE		= 0x4000,
	W5100_RX_BASE		= 0x6000,
	W5100_MEM_SIZE		= 0x8000,

	W5100_SN_MR			= 0x00,
	W5100_SN_CR			= 0x01,
	W5100_SN_IR			= 0x02,
	W5100_SN_SR			= 0x03,
	W5100_SN_PORT0		= 0x04,
	W5100_SN_PORT1		= 0x05,
	W5100_SN_DHAR0		= 0x06,
	W5100_SN_DIPR0		= 0x0C,
	W5100_SN_DPORT0		= 0x10,
	W5100_SN_MSS0		= 0x12,
	W5100_SN_PROTO		= 0x14,
	W5100_SN_TOS		= 0x15,
	W5100_SN_TTL		= 0x16,
	W5100_SN_TX_FSR0	= 0x20,
	W5100_SN_TX_RR0		= 0x22,
	W5100_SN_TX_WR0		= 0x24,
	W5100_SN_RX_RSR0	= 0x26,
	W5100_SN_RX_RD0		= 0x28,

	W5100_SN_MR_TCP		= 0x01,
	W5100_SN_MR_UDP		= 0x02,
	W5100_SN_MR_IPRAW	= 0x03,
	W5100_SN_MR_MACRAW	= 0x04,
	W5100_SN_MR_PPPOE	= 0x05,

	W5100_CR_OPEN		= 0x01,
	W5100_CR_LISTEN		= 0x02,
	W5100_CR_CONNECT	= 0x04,
	W5100_CR_DISCON		= 0x08,
	W5100_CR_CLOSE		= 0x10,
	W5100_CR_SEND		= 0x20,
	W5100_CR_SEND_MAC	= 0x21,
	W5100_CR_SEND_KEEP	= 0x22,
	W5100_CR_RECV		= 0x40,

	W5100_SR_CLOSED		= 0x00,
	W5100_SR_INIT		= 0x13,
	W5100_SR_LISTEN		= 0x14,
	W5100_SR_SYNSENT	= 0x15,
	W5100_SR_ESTABLISHED= 0x17,
	W5100_SR_CLOSE_WAIT	= 0x1C,
	W5100_SR_UDP		= 0x22,
	W5100_SR_IPRAW		= 0x32,
	W5100_SR_MACRAW		= 0x42,
	W5100_SR_PPPOE		= 0x5F,

	W5100_IR_CON		= 0,
	W5100_IR_DISCON		= 1,
	W5100_IR_RECV		= 2,
	W5100_IR_TIMEOUT	= 3,
	W5100_IR_SEND_OK	= 4,
};

typedef struct mii_uthernet2_t mii_uthernet2_t;

typedef struct mii_uthernet2_socket_t {
	mii_uthernet2_t *	card;
	uint8_t				id;
	mii_net_client_t *	net;
	uint8_t				cr;
	uint8_t				ir;
	uint8_t				sr;
	uint16_t			tx_wr;
	uint16_t			tx_rd;
	uint16_t			rx_rd;
	uint16_t			rx_wr;
	uint16_t			rx_rsr;
	uint16_t			tx_base, tx_size, tx_mask;
	uint16_t			rx_base, rx_size, rx_mask;
	uint32_t			generation;
} mii_uthernet2_socket_t;

struct mii_uthernet2_t {
	struct mii_slot_t *	slot;
	mii_t *				mii;
	uint8_t				irq_num;
	uint8_t				timer_check;
	uint32_t			timer_delay;
	uint16_t			addr_ptr;
	uint8_t				mr;
	uint8_t				ir_hi;
	uint8_t				mem[W5100_MEM_SIZE];
	mii_uthernet2_socket_t sock[4];
	uint8_t				tx_scratch[8192];
	bool				net_started;
};

static uint8_t
_mii_uthernet2_ir_value(
		mii_uthernet2_t * c )
{
	uint8_t ir = c->ir_hi & 0xE0;
	for (int i = 0; i < 4; i++)
		if (c->sock[i].ir)
			ir |= 1 << i;
	return ir;
}

static void
_mii_uthernet2_update_irq(
		mii_uthernet2_t * c )
{
	uint8_t ir = _mii_uthernet2_ir_value(c);
	uint8_t imr = c->mem[W5100_IMR] & 0xEF;
	if (ir & imr)
		mii_irq_raise(c->mii, c->irq_num);
	else
		mii_irq_clear(c->mii, c->irq_num);
}

static uint16_t
_mii_uthernet2_mem16(
		mii_uthernet2_t * c,
		uint16_t addr )
{
	return ((uint16_t)c->mem[addr] << 8) | c->mem[addr + 1];
}

static uint32_t
_mii_uthernet2_mem32(
		mii_uthernet2_t * c,
		uint16_t addr )
{
	uint32_t ip;
	memcpy(&ip, &c->mem[addr], sizeof(ip));
	return ip;
}

static uint16_t
_mii_uthernet2_size_from_nibble(
		uint8_t reg,
		int socket )
{
	uint16_t size = 1024 << ((reg >> (socket * 2)) & 3);
	return size;
}

static void
_mii_uthernet2_update_buffers(
		mii_uthernet2_t * c )
{
	uint32_t rx_off = 0, tx_off = 0;
	for (int i = 0; i < 4; i++) {
		mii_uthernet2_socket_t * s = &c->sock[i];
		uint16_t rx = _mii_uthernet2_size_from_nibble(
					c->mem[W5100_RMSR], i);
		if (rx_off + rx > 8192)
			rx = 0;
		if (rx) {
			s->rx_base = W5100_RX_BASE + rx_off;
			s->rx_size = rx;
			s->rx_mask = rx - 1;
			rx_off += rx;
		} else {
			s->rx_base = 0;
			s->rx_size = 0;
			s->rx_mask = 0;
		}
		uint16_t tx = _mii_uthernet2_size_from_nibble(
					c->mem[W5100_TMSR], i);
		if (tx_off + tx > 8192)
			tx = 0;
		if (tx) {
			s->tx_base = W5100_TX_BASE + tx_off;
			s->tx_size = tx;
			s->tx_mask = tx - 1;
			tx_off += tx;
		} else {
			s->tx_base = 0;
			s->tx_size = 0;
			s->tx_mask = 0;
		}
	}
}

static void
_mii_uthernet2_reset_regs(
		mii_uthernet2_t * c,
		bool power_cycle )
{
	uint16_t ptr = c->addr_ptr;
	c->mr = 0;
	c->ir_hi = 0;
	memset(c->mem, 0, sizeof(c->mem));
	c->mem[W5100_RTR0] = 0x07;
	c->mem[W5100_RTR1] = 0xD0;
	c->mem[W5100_RCR] = 0x08;
	c->mem[W5100_RMSR] = 0x55;
	c->mem[W5100_TMSR] = 0x55;
	c->mem[W5100_PTIMER] = 0x28;
	for (int i = 0; i < 4; i++) {
		mii_uthernet2_socket_t * s = &c->sock[i];
		uint16_t base = W5100_SOCK_BASE + (i << 8);
		s->cr = 0;
		s->ir = 0;
		s->sr = W5100_SR_CLOSED;
		s->tx_wr = s->tx_rd = 0;
		s->rx_rd = s->rx_wr = s->rx_rsr = 0;
		s->generation++;
		memset(&c->mem[base + W5100_SN_DHAR0], 0xff, 6);
		c->mem[base + W5100_SN_TTL] = 0x80;
	}
	_mii_uthernet2_update_buffers(c);
	if (power_cycle)
		c->addr_ptr = 0;
	else
		c->addr_ptr = ptr;
	if (c->net_started) {
		for (int i = 0; i < 4; i++)
			mii_net_client_reset(c->sock[i].net,
					c->sock[i].generation);
	}
	_mii_uthernet2_update_irq(c);
}

static uint16_t
_mii_uthernet2_tx_free(
		mii_uthernet2_socket_t * s )
{
	if (!s->tx_size)
		return 0;
	uint16_t used = s->tx_wr - s->tx_rd;
	if (used >= s->tx_size)
		return 0;
	return s->tx_size - used;
}

static uint8_t
_mii_uthernet2_read(
		mii_uthernet2_t * c,
		uint16_t addr )
{
	addr &= W5100_MEM_SIZE - 1;
	if (addr < 0x30) {
		if (addr == W5100_MR)
			return c->mr;
		if (addr == W5100_IR)
			return _mii_uthernet2_ir_value(c);
		return c->mem[addr];
	}
	if (addr >= W5100_SOCK_BASE && addr < W5100_SOCK_BASE + 0x400) {
		int i = (addr - W5100_SOCK_BASE) >> 8;
		uint16_t base = W5100_SOCK_BASE + (i << 8);
		uint8_t reg = addr & 0xFF;
		mii_uthernet2_socket_t * s = &c->sock[i];
		switch (reg) {
			case W5100_SN_MR:
				return c->mem[addr];
			case W5100_SN_CR:
				return s->cr;
			case W5100_SN_IR:
				return s->ir;
			case W5100_SN_SR:
				return s->sr;
			case W5100_SN_TX_FSR0:
				return _mii_uthernet2_tx_free(s) >> 8;
			case W5100_SN_TX_FSR0 + 1:
				return _mii_uthernet2_tx_free(s) & 0xFF;
			case W5100_SN_TX_RR0:
				return s->tx_rd >> 8;
			case W5100_SN_TX_RR0 + 1:
				return s->tx_rd & 0xFF;
			case W5100_SN_TX_WR0:
				return s->tx_wr >> 8;
			case W5100_SN_TX_WR0 + 1:
				return s->tx_wr & 0xFF;
			case W5100_SN_RX_RSR0:
				return s->rx_rsr >> 8;
			case W5100_SN_RX_RSR0 + 1:
				return s->rx_rsr & 0xFF;
			case W5100_SN_RX_RD0:
				return s->rx_rd >> 8;
			case W5100_SN_RX_RD0 + 1:
				return s->rx_rd & 0xFF;
			case 0x2A:
			case 0x2B:
				return 0;
			default:
				return c->mem[base + reg];
		}
	}
	if (addr >= W5100_TX_BASE)
		return c->mem[addr];
	return 0;
}

static void
_mii_uthernet2_rx_write(
		mii_uthernet2_t * c,
		mii_uthernet2_socket_t * s,
		const uint8_t * data,
		uint32_t len )
{
	if (!s->rx_size)
		return;
	uint32_t off = s->rx_wr & s->rx_mask;
	while (len) {
		uint32_t chunk = s->rx_size - off;
		if (chunk > len)
			chunk = len;
		memcpy(&c->mem[s->rx_base + off], data, chunk);
		data += chunk;
		len -= chunk;
		s->rx_wr += chunk;
		off = s->rx_wr & s->rx_mask;
	}
}

static uint32_t
_mii_uthernet2_tx_copy(
		mii_uthernet2_t * c,
		mii_uthernet2_socket_t * s,
		uint32_t len )
{
	if (!s->tx_size)
		return 0;
	if (len > s->tx_size)
		len = s->tx_size;
	uint32_t off = s->tx_rd & s->tx_mask;
	uint32_t first = s->tx_size - off;
	if (first > len)
		first = len;
	memcpy(c->tx_scratch, &c->mem[s->tx_base + off], first);
	if (len > first)
		memcpy(c->tx_scratch + first, &c->mem[s->tx_base], len - first);
	return len;
}

static uint32_t
_mii_uthernet2_discard_data(
		mii_net_client_t * net,
		uint32_t len )
{
	uint8_t tmp[256];
	uint32_t done = 0;
	while (done < len) {
		uint32_t chunk = len - done;
		if (chunk > sizeof(tmp))
			chunk = sizeof(tmp);
		uint32_t r = mii_net_client_data_read(net, tmp, chunk);
		if (!r)
			break;
		done += r;
	}
	return done;
}

static void
_mii_uthernet2_socket_event(
		mii_uthernet2_t * c,
		mii_uthernet2_socket_t * s )
{
	uint16_t base = W5100_SOCK_BASE + (s->id << 8);
	while (1) {
		mii_net_event_t ev;
		if (!mii_net_client_event_peek(s->net, &ev))
			break;
		if (ev.generation != s->generation) {
			mii_net_client_event_pop(s->net, &ev);
			if (ev.type == MII_NET_EV_DATA && ev.len)
				_mii_uthernet2_discard_data(s->net, ev.len);
			continue;
		}
		if (ev.type == MII_NET_EV_DATA) {
			uint8_t mode = c->mem[base + W5100_SN_MR] & 0x0F;
			uint32_t header = 0;
			uint8_t hdr[8];
			if (mode == W5100_SN_MR_UDP) {
				header = 8;
				memcpy(hdr, &ev.ip, 4);
				hdr[4] = ev.port >> 8;
				hdr[5] = ev.port & 0xFF;
				hdr[6] = ev.len >> 8;
				hdr[7] = ev.len & 0xFF;
			} else if (mode == W5100_SN_MR_MACRAW) {
				header = 2;
				uint16_t total = ev.len + 2;
				hdr[0] = total >> 8;
				hdr[1] = total & 0xFF;
			}
			uint32_t need = ev.len + header;
			if (!s->rx_size || need > s->rx_size) {
				/* cannot ever fit, drop it */
				mii_net_client_event_pop(s->net, &ev);
				if (ev.len)
					_mii_uthernet2_discard_data(s->net, ev.len);
				continue;
			}
			uint16_t used = s->rx_wr - s->rx_rd;
			if (used > s->rx_size)
				used = s->rx_size;
			if ((uint32_t)used + need > s->rx_size)
				break;	// wait for the guest to make room
			mii_net_client_event_pop(s->net, &ev);
			if (header)
				_mii_uthernet2_rx_write(c, s, hdr, header);
			uint32_t left = ev.len;
			while (left) {
				uint8_t tmp[256];
				uint32_t chunk = left;
				if (chunk > sizeof(tmp))
					chunk = sizeof(tmp);
				uint32_t got = mii_net_client_data_read(s->net,
							tmp, chunk);
				if (!got)
					break;
				_mii_uthernet2_rx_write(c, s, tmp, got);
				left -= got;
			}
			s->rx_rsr += need - left;
			s->ir |= 1 << W5100_IR_RECV;
			_mii_uthernet2_update_irq(c);
			continue;
		}
		mii_net_client_event_pop(s->net, &ev);
		switch (ev.type) {
			case MII_NET_EV_LISTENING:
				if (s->sr == W5100_SR_INIT ||
						s->sr == W5100_SR_LISTEN)
					s->sr = W5100_SR_LISTEN;
				break;
			case MII_NET_EV_CONNECTED:
			case MII_NET_EV_ACCEPTED:
				s->sr = W5100_SR_ESTABLISHED;
				if (ev.type == MII_NET_EV_ACCEPTED) {
					memcpy(&c->mem[base + W5100_SN_DIPR0],
							&ev.ip, 4);
					c->mem[base + W5100_SN_DPORT0] =
							ev.port >> 8;
					c->mem[base + W5100_SN_DPORT0 + 1] =
							ev.port & 0xFF;
				}
				s->ir |= 1 << W5100_IR_CON;
				_mii_uthernet2_update_irq(c);
				break;
			case MII_NET_EV_SEND_DONE:
				s->tx_rd = (uint16_t)(s->tx_rd + ev.len);
				if (s->cr == W5100_CR_SEND ||
						s->cr == W5100_CR_SEND_MAC)
					s->cr = 0;
				s->ir |= 1 << W5100_IR_SEND_OK;
				_mii_uthernet2_update_irq(c);
				break;
			case MII_NET_EV_CLOSED:
				if (s->sr == W5100_SR_ESTABLISHED) {
					s->sr = W5100_SR_CLOSE_WAIT;
					s->ir |= 1 << W5100_IR_DISCON;
				} else if (s->sr != W5100_SR_CLOSED) {
					s->sr = W5100_SR_CLOSED;
					s->ir |= 1 << W5100_IR_DISCON;
				}
				if (s->cr)
					s->cr = 0;
				_mii_uthernet2_update_irq(c);
				break;
			case MII_NET_EV_ERROR:
			case MII_NET_EV_TIMEOUT:
				s->sr = W5100_SR_CLOSED;
				s->cr = 0;
				s->ir |= 1 << W5100_IR_TIMEOUT;
				_mii_uthernet2_update_irq(c);
				break;
			default:
				break;
		}
	}
}

static void
_mii_uthernet2_poll(
		mii_uthernet2_t * c )
{
	for (int i = 0; i < 4; i++)
		_mii_uthernet2_socket_event(c, &c->sock[i]);
	_mii_uthernet2_update_irq(c);
}

static void
_mii_uthernet2_command(
		mii_uthernet2_t * c,
		mii_uthernet2_socket_t * s,
		uint8_t cmd )
{
	uint16_t base = W5100_SOCK_BASE + (s->id << 8);
	uint8_t mode = c->mem[base + W5100_SN_MR] & 0x0F;
	switch (cmd) {
		case W5100_CR_OPEN: {
			s->generation++;
			s->cr = 0;
			s->ir = 0;
			s->sr = W5100_SR_CLOSED;
			s->tx_wr = s->tx_rd = 0;
			s->rx_rd = s->rx_wr = s->rx_rsr = 0;
			uint16_t port = _mii_uthernet2_mem16(c,
						base + W5100_SN_PORT0);
			if (mode == W5100_SN_MR_TCP) {
				s->sr = W5100_SR_INIT;
				mii_net_client_open(s->net, MII_NET_MODE_TCP,
						port, MII_NET_FLAG_REUSE,
						s->generation);
			} else if (mode == W5100_SN_MR_UDP) {
				s->sr = W5100_SR_UDP;
				mii_net_client_open(s->net, MII_NET_MODE_UDP,
						port,
						MII_NET_FLAG_REUSE |
						MII_NET_FLAG_BROADCAST,
						s->generation);
			} else if (mode == W5100_SN_MR_IPRAW) {
				s->sr = W5100_SR_IPRAW;
				mii_net_client_reset(s->net, s->generation);
			} else if (mode == W5100_SN_MR_MACRAW &&
					s->id == 0) {
				s->sr = W5100_SR_MACRAW;
				mii_net_client_open(s->net, MII_NET_MODE_RAW,
						0, 0, s->generation);
			} else if (mode == W5100_SN_MR_PPPOE && s->id == 0) {
				s->sr = W5100_SR_PPPOE;
				mii_net_client_reset(s->net, s->generation);
			}
			_mii_uthernet2_update_irq(c);
		}	break;
		case W5100_CR_LISTEN: {
			uint16_t port = _mii_uthernet2_mem16(c,
						base + W5100_SN_PORT0);
			if (mode == W5100_SN_MR_TCP &&
					s->sr == W5100_SR_INIT) {
				s->sr = W5100_SR_LISTEN;
				mii_net_client_listen(s->net, port,
						MII_NET_FLAG_REUSE, s->generation);
			}
			s->cr = 0;
		}	break;
		case W5100_CR_CONNECT: {
			if (mode == W5100_SN_MR_TCP &&
					s->sr == W5100_SR_INIT) {
				uint32_t ip = _mii_uthernet2_mem32(c,
							base + W5100_SN_DIPR0);
				uint16_t port = _mii_uthernet2_mem16(c,
							base + W5100_SN_DPORT0);
				s->sr = W5100_SR_SYNSENT;
				mii_net_client_connect(s->net, ip, port,
						s->generation);
			}
			s->cr = 0;
		}	break;
		case W5100_CR_DISCON:
		case W5100_CR_CLOSE: {
			uint8_t flags = cmd == W5100_CR_DISCON ?
						MII_NET_FLAG_GRACEFUL : 0;
			mii_net_client_close(s->net, flags, s->generation);
			s->generation++;
			s->sr = W5100_SR_CLOSED;
			s->cr = 0;
			s->ir = 0;
			_mii_uthernet2_update_irq(c);
		}	break;
		case W5100_CR_SEND:
		case W5100_CR_SEND_MAC: {
			if (s->sr == W5100_SR_MACRAW && s->id == 0) {
				uint32_t len = (uint16_t)(s->tx_wr - s->tx_rd);
				len = _mii_uthernet2_tx_copy(c, s, len);
				if (len && mii_net_client_raw_send(s->net,
							c->tx_scratch, len,
							s->generation) == 0)
					s->cr = cmd;
				else if (!len) {
					s->ir |= 1 << W5100_IR_SEND_OK;
					s->cr = 0;
				} else {
					s->cr = 0;
					s->ir |= 1 << W5100_IR_TIMEOUT;
				}
				_mii_uthernet2_update_irq(c);
				break;
			}
			if (mode == W5100_SN_MR_TCP &&
					s->sr != W5100_SR_ESTABLISHED) {
				s->cr = 0;
				break;
			}
			if (mode == W5100_SN_MR_UDP &&
					s->sr != W5100_SR_UDP) {
				s->cr = 0;
				break;
			}
			if (mode != W5100_SN_MR_TCP && mode != W5100_SN_MR_UDP) {
				s->cr = 0;
				break;
			}
			uint32_t len = (uint16_t)(s->tx_wr - s->tx_rd);
			len = _mii_uthernet2_tx_copy(c, s, len);
			if (!len) {
				s->ir |= 1 << W5100_IR_SEND_OK;
				s->cr = 0;
				_mii_uthernet2_update_irq(c);
				break;
			}
			uint32_t ip = _mii_uthernet2_mem32(c,
						base + W5100_SN_DIPR0);
			uint16_t port = _mii_uthernet2_mem16(c,
						base + W5100_SN_DPORT0);
			if (mii_net_client_send(s->net, c->tx_scratch, len,
						ip, port, 0, s->generation) == 0)
				s->cr = cmd;
			else {
				s->cr = 0;
				s->ir |= 1 << W5100_IR_TIMEOUT;
			}
			_mii_uthernet2_update_irq(c);
		}	break;
		case W5100_CR_SEND_KEEP:
			s->cr = 0;
			s->ir |= 1 << W5100_IR_SEND_OK;
			_mii_uthernet2_update_irq(c);
			break;
		case W5100_CR_RECV: {
			uint16_t used = s->rx_wr - s->rx_rd;
			if (used > s->rx_size)
				used = s->rx_size;
			s->rx_rsr = used;
			if (used)
				s->ir |= 1 << W5100_IR_RECV;
			s->cr = 0;
			_mii_uthernet2_update_irq(c);
		}	break;
		default:
			s->cr = 0;
			break;
	}
}

static void
_mii_uthernet2_write(
		mii_uthernet2_t * c,
		uint16_t addr,
		uint8_t value )
{
	addr &= W5100_MEM_SIZE - 1;
	if (addr == W5100_MR) {
		if (value & 0x80) {
			_mii_uthernet2_reset_regs(c, false);
			c->mr = value & 0x7F;
		} else
			c->mr = value;
		return;
	}
	if (addr < 0x30) {
		if (addr == W5100_IR) {
			if (value == 0)
				c->ir_hi = 0;
			else
				c->ir_hi &= ~(value & 0xE0);
			_mii_uthernet2_update_irq(c);
			return;
		}
		if (addr == W5100_IMR) {
			c->mem[addr] = value;
			_mii_uthernet2_update_irq(c);
			return;
		}
		if (addr == W5100_RMSR || addr == W5100_TMSR) {
			c->mem[addr] = value;
			_mii_uthernet2_update_buffers(c);
			return;
		}
		if ((addr >= 0x0001 && addr <= 0x0012) ||
				(addr >= W5100_RTR0 && addr <= W5100_TMSR) ||
				(addr >= W5100_PTIMER && addr <= 0x0029)) {
			c->mem[addr] = value;
		}
		return;
	}
	if (addr >= W5100_SOCK_BASE && addr < W5100_SOCK_BASE + 0x400) {
		int i = (addr - W5100_SOCK_BASE) >> 8;
		uint16_t base = W5100_SOCK_BASE + (i << 8);
		uint8_t reg = addr & 0xFF;
		mii_uthernet2_socket_t * s = &c->sock[i];
		switch (reg) {
			case W5100_SN_MR:
				c->mem[addr] = value;
				break;
			case W5100_SN_CR:
				_mii_uthernet2_command(c, s, value);
				break;
			case W5100_SN_IR:
				if (value == 0)
					s->ir = 0;
				else
					s->ir &= ~value;
				_mii_uthernet2_update_irq(c);
				break;
			case W5100_SN_TX_WR0:
				s->tx_wr = (s->tx_wr & 0x00FF) |
							((uint16_t)value << 8);
				break;
			case W5100_SN_TX_WR0 + 1:
				s->tx_wr = (s->tx_wr & 0xFF00) | value;
				break;
			case W5100_SN_RX_RD0:
				s->rx_rd = (s->rx_rd & 0x00FF) |
							((uint16_t)value << 8);
				break;
			case W5100_SN_RX_RD0 + 1:
				s->rx_rd = (s->rx_rd & 0xFF00) | value;
				break;
			default:
				if (reg >= 0x04 && reg < 0x18)
					c->mem[base + reg] = value;
				break;
		}
		return;
	}
	if (addr >= W5100_TX_BASE)
		c->mem[addr] = value;
}

static uint64_t
_mii_uthernet2_timer_cb(
		mii_t * mii,
		void * param )
{
	mii_uthernet2_t * c = param;
	if (!c->net_started)
		return 0;
	_mii_uthernet2_poll(c);
	return c->timer_delay;
}

static void
_mii_uthernet2_start_net(
		mii_uthernet2_t * c )
{
	if (c->net_started)
		return;
	for (int i = 0; i < 4; i++)
		mii_net_client_start(c->sock[i].net);
	c->net_started = true;
	mii_timer_set(c->mii, c->timer_check, c->timer_delay);
}

static int
_mii_uthernet2_init(
		mii_t * mii,
		struct mii_slot_t * slot )
{
	mii_uthernet2_t * c = calloc(1, sizeof(*c));
	if (!c)
		return -1;
	c->slot = slot;
	c->mii = mii;
	slot->drv_priv = c;
	c->timer_delay = 1000;
	for (int i = 0; i < 4; i++) {
		mii_uthernet2_socket_t * s = &c->sock[i];
		s->card = c;
		s->id = i;
		char name[32];
		snprintf(name, sizeof(name), "Uthernet II S%d.%d",
				slot->id + 1, i);
		s->net = mii_net_client_new(name);
		if (!s->net) {
			for (int j = 0; j < i; j++)
				mii_net_client_dispose(c->sock[j].net);
			free(c);
			slot->drv_priv = NULL;
			return -1;
		}
	}
	char name[32];
	snprintf(name, sizeof(name), "Uthernet II S%d", slot->id + 1);
	c->timer_check = mii_timer_register(mii,
				_mii_uthernet2_timer_cb, c, 0, strdup(name));
	c->irq_num = mii_irq_register(mii, strdup(name));
	_mii_uthernet2_reset_regs(c, true);
	printf("%s loading in slot %d\n", __func__, slot->id + 1);
	return 0;
}

static void
_mii_uthernet2_dispose(
		mii_t * mii,
		struct mii_slot_t * slot )
{
	mii_uthernet2_t * c = slot->drv_priv;
	if (!c)
		return;
	c->net_started = false;
	mii_timer_set(mii, c->timer_check, 0);
	for (int i = 0; i < 4; i++)
		mii_net_client_dispose(c->sock[i].net);
	mii_irq_clear(mii, c->irq_num);
	mii_irq_unregister(mii, c->irq_num);
	free(c);
	slot->drv_priv = NULL;
}

static void
_mii_uthernet2_reset(
		mii_t * mii,
		struct mii_slot_t * slot )
{
	mii_uthernet2_t * c = slot->drv_priv;
	if (!c)
		return;
	_mii_uthernet2_reset_regs(c, true);
	if (c->net_started)
		mii_timer_set(mii, c->timer_check, c->timer_delay);
}

static uint8_t
_mii_uthernet2_access(
		mii_t * mii,
		struct mii_slot_t * slot,
		uint16_t addr,
		uint8_t byte,
		bool write )
{
	mii_uthernet2_t * c = slot->drv_priv;
	uint8_t res = 0;
	if (!c)
		return 0;
	if (!c->net_started)
		_mii_uthernet2_start_net(c);
	_mii_uthernet2_poll(c);
	switch (addr & 0x0F) {
		case 0x4:
			if (write)
				_mii_uthernet2_write(c, W5100_MR, byte);
			else
				res = _mii_uthernet2_read(c, W5100_MR);
			break;
		case 0x5:
			if (write)
				c->addr_ptr = (c->addr_ptr & 0x00FF) |
							((uint16_t)byte << 8);
			else
				res = c->addr_ptr >> 8;
			break;
		case 0x6:
			if (write)
				c->addr_ptr = (c->addr_ptr & 0xFF00) | byte;
			else
				res = c->addr_ptr & 0xFF;
			break;
		case 0x7: {
			uint16_t a = c->addr_ptr & (W5100_MEM_SIZE - 1);
			if (write)
				_mii_uthernet2_write(c, a, byte);
			else
				res = _mii_uthernet2_read(c, a);
			if (c->mr & 0x02) {
				if (c->addr_ptr == 0x5FFF)
					c->addr_ptr = 0x4000;
				else if (c->addr_ptr == 0x7FFF)
					c->addr_ptr = 0x6000;
				else if (c->addr_ptr == 0xFFFF)
					c->addr_ptr = 0xE000;
				else
					c->addr_ptr++;
			}
		}	break;
		default:
			break;
	}
	return res;
}

static mii_slot_drv_t _driver = {
	.name = "uthernet2",
	.desc = "Uthernet II Ethernet card",
	.init = _mii_uthernet2_init,
	.dispose = _mii_uthernet2_dispose,
	.reset = _mii_uthernet2_reset,
	.access = _mii_uthernet2_access,
};
MI_DRIVER_REGISTER(_driver);
