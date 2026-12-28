/*
 * mii_mb.c
 *
 * Mockingboard driver for MII.
 * This driver supports two modes of operation:
 *
 * 1. Explicit: The user specifies a slot for the Mockingboard using the -s
 *    <slot>:mockingboard command line argument.
 *
 * 2. Stealth: When the MII_INIT_MOCKINGBOARD flag is set (e.g. via UI or global
 *    --mockingboard flag), the driver auto-probes and installs itself in Slot 4
 *    if no other Mockingboard is already present.
 *
 * This "Stealth" mode is designed to work alongside other cards in the same
 * slot (typically a Mouse card). Since most software accesses the Mockingboard
 * via its known register addresses in the $Cn00 range, we intercept only those
 * specific addresses and allow all other ROM accesses to fall through to the
 * other card's firmware.
 *
 * Copyright (C) 2024 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mii.h"
#include "mii_audio.h"
#include "mockingboard.h"

typedef struct mii_mb_t {
	mii_t			  *mii;
	uint8_t			   init;	   // init sequence bits
	bool			   init_done;
	bool			   stealth;	   // true if auto-probed in Slot 4
	uint8_t			   timer;
	uint8_t			   irq_num;
	struct mb_t		  *mb;
	mii_audio_source_t source;
	uint64_t		   flush_cycle_count;
	uint64_t		   last_flush_cycle;
	float			   audio[4096];
	char			   name[32];
	mii_bank_access_t  old_access; // for chaining in Stealth mode
} mii_mb_t;

static void
_mii_mb_update_irq(				   //
	mii_mb_t  *mb,
	mb_clock_t *clock)
{
	uint32_t irq = mb_io_sync(mb->mb, clock);
	if (irq & MB_CARD_IRQ)
		mii_irq_raise(mb->mii, mb->irq_num);
	else
		mii_irq_clear(mb->mii, mb->irq_num);
}

static uint64_t
_mii_mb_timer(					   //
	mii_t *mii,
	void  *param)
{
	mii_mb_t  *mb = param;
	mb_clock_t clock = {
		.ref_step = MB_CLOCKS_PHI0_CYCLE,
		.ts = mii->cpu.total_cycle * MB_CLOCKS_PHI0_CYCLE,
	};
	uint64_t res = 1 + -mii_timer_get(mii, mb->timer);

	_mii_mb_update_irq(mb, &clock);

	mb->flush_cycle_count = 128 * mb->mii->audio.clk_per_sample;
	if (mb->flush_cycle_count < 100)
		mb->flush_cycle_count = 1000;

	if ((mii->cpu.total_cycle - mb->last_flush_cycle) >= mb->flush_cycle_count) {
		mb->last_flush_cycle = mii->cpu.total_cycle;

		mii_audio_frame_t *f = &mb->source.fifo;
		uint32_t		   avail = mii_audio_frame_get_write_size(f);
		if (avail > 2048)
			avail = 2048;

		int r = mb_ay3_render(mb->mb, mb->audio, avail, 2, MII_AUDIO_FREQ);
		if (r > 0) {
			for (int i = 0; i < r * 2; i += 2) {
				mii_audio_sample_t s = (mb->audio[i] + mb->audio[i + 1]);
				mii_audio_frame_write(f, s);
			}
		}
	}
	return res;
}

static void
mii_mb_start(			 //
	mii_mb_t *mb)
{
	if (mb->init_done)
		return;
	printf("%s: MB Active\n", mb->name);
	mb->init = 0;
	mb->init_done = true;
}

static bool
_mii_mb_romspace_access( //
	struct mii_bank_t *bank,
	void			  *param,
	uint16_t		   addr,
	uint8_t			  *byte,
	bool			   write)
{
	mii_mb_t *mb = param;
	if (!bank) {
		printf("%s: disposing of MB\n", __func__);
		if (mb) {
			if (mb->old_access.cb)
				mb->old_access.cb(NULL, mb->old_access.param, 0, NULL, false);
			mii_irq_unregister(mb->mii, mb->irq_num);
			mii_timer_set(mb->mii, mb->timer, 0);
			mb_dispose(mb->mb);
			free(mb);
		}
		return false;
	}

	switch (addr & 0xff) {
		case MB_CARD_MOCKINGBOARD_ORB1 ... MB_CARD_MOCKINGBOARD_ORB1 + 0xf:
		case MB_CARD_MOCKINGBOARD_ORB2 ... MB_CARD_MOCKINGBOARD_ORB2 + 0xf: {
			mb_clock_t clock = {
				.ref_step = MB_CLOCKS_PHI0_CYCLE,
				.ts = mb->mii->cpu.total_cycle * MB_CLOCKS_PHI0_CYCLE,
			};
			_mii_mb_update_irq(mb, &clock);

			uint8_t offset = addr & 0xff;
			/*
				* Detection logic: any write to a VIA register space OR any
				* read of a register that is NOT part of the standard Mouse
				* signature (5, 7, B, C) or common card ID (1) activates it.
				*/
			bool	is_mouse_sig =
				(offset == 0x05 || offset == 0x07 || offset == 0x0b ||
					offset == 0x0c || offset == 0x01 || offset == 0x00);
			if (!mb->init_done) {
				if (write || !is_mouse_sig) {
					printf(
						"%s: Stealth Activation at offset %02x (%s) PC:%04x\n",
						mb->name,
						offset,
						write ? "wr" : "rd",
						mb->mii->cpu.PC);
					mii_mb_start(mb);
				} else {
					// Silent dormant read of signature bytes
					// printf("%s: Dormant read of offset %02x\n", mb->name,
					// offset);
				}
			}

			if (write) {
				mb_io_write(mb->mb, *byte, addr & 0xff);
				// a write (e.g. clearing IFR/IER) may have changed
				// the IRQ state; update the shared line immediately
				// so a CLI/RTI cannot see a stale IRQ.
				_mii_mb_update_irq(mb, &clock);
			} else if (mb->init_done) {
				/*
					* Even when active, we only intercept registers that the
					* VIA emulation actually supports reading.
					*/
				uint8_t reg = offset & 0x0f;
				if (reg != 0x0a && reg != 0x0c) {
					mb_io_read(mb->mb, byte, addr & 0xff);
					// reading T1CL/T2CL clears the IFR; refresh the
					// shared IRQ line before returning to the CPU.
					_mii_mb_update_irq(mb, &clock);
				} else {
					// Fall through to ROM for SR and PCR
					goto fallback;
				}
			}
			if (mb->init_done)
				return true;
		}	break;
	}
fallback:
	/*
	 * If we didn't handle the access (either because it's not a VIA register
	 * or because we're not activated yet), chain to the previous handler.
	 */
	if (mb->old_access.cb)
		return mb->old_access.cb(bank, mb->old_access.param, addr, byte, write);

	return false;
}

static void
_mii_mb_audio_reset_cb( //
	mii_audio_source_t *source)
{
	mii_mb_t *mb =
		(mii_mb_t *)((uint8_t *)source - __builtin_offsetof(mii_mb_t, source));
	memset(mb->audio, 0, sizeof(mb->audio));
	/*
	 * If we're in stealth mode, return to dormant state on reset to allow
	 * other cards to be probed.
	 */
	if (mb->stealth)
		mb->init_done = false;
	mb_clock_t clock = {
		.ref_step = MB_CLOCKS_PHI0_CYCLE,
		.ts = mb->mii->cpu.total_cycle * MB_CLOCKS_PHI0_CYCLE,
	};
	mb_io_reset(mb->mb, &clock);
}

static mii_mb_t *
_mii_mb_init_internal( //
	mii_t *mii,
	int	   slot_id,
	bool   stealth)
{
	mii_mb_t *mb = calloc(1, sizeof(*mb));
	mb->mii = mii;
	mb->mb = mb_alloc();
	mb->source.reset = _mii_mb_audio_reset_cb;
	mb->stealth = stealth;
	mb_clock_t clock = {
		.ref_step = MB_CLOCKS_PHI0_CYCLE,
		.ts = mii->cpu.total_cycle * MB_CLOCKS_PHI0_CYCLE,
	};
	mb_io_reset(mb->mb, &clock);

	snprintf(mb->name, sizeof(mb->name), "MB %d", slot_id + 1);
	mb->source.name = mb->name;

	mb->timer = mii_timer_register(mb->mii, _mii_mb_timer, mb, 1000, mb->name);
	mb->irq_num = mii_irq_register(mb->mii, mb->name);

	uint16_t	addr = 0xc100 + (slot_id * 0x100);
	uint8_t		page = addr >> 8;
	mii_bank_t *card_rom = &mii->bank[MII_BANK_CARD_ROM];
	if (card_rom->access) {
		mb->old_access = card_rom->access[page - (card_rom->base >> 8)];
	}

	mb->flush_cycle_count = 128 * mii->audio.clk_per_sample;
	mii_audio_add_source(&mii->audio, &mb->source);

	mii_bank_install_access_cb(card_rom, _mii_mb_romspace_access, mb, page, page);
	return mb;
}

static int
_mii_mb_probe( //
	mii_t	*mii,
	uint32_t flags)
{
	if (!(flags & MII_INIT_MOCKINGBOARD))
		return 0;
	// Check if a mockingboard is already registered in some slot
	for (int i = 0; i < 7; i++)
		if (mii->slot[i].drv && !strcmp(mii->slot[i].drv->name, "mockingboard"))
			return 1;
	// if not, auto-install in Slot 4 in stealth mode
	printf("%s: auto-probed Mockingboard in Slot 4 (Stealth)\n", __func__);
	_mii_mb_init_internal(mii, 3, true);
	return 1;
}

static int
_mii_mb_init(  //
	mii_t			  *mii,
	struct mii_slot_t *slot)
{
	printf("%s slot %d\n", __func__, slot->id + 1);
	slot->drv_priv = _mii_mb_init_internal(mii, slot->id, false);
	mii_mb_start((mii_mb_t *)slot->drv_priv);
	return 0;
}

static void
_mii_mb_reset( //
	mii_t			  *mii,
	struct mii_slot_t *slot)
{
	mii_mb_t *mb = slot->drv_priv;
	if (!mb)
		return;
	// _mii_mb_audio_reset_cb will handle the reset via mii_audio_reset
}

static uint8_t
_mii_mb_iospace_access( //
	mii_t			  *mii,
	struct mii_slot_t *slot,
	uint16_t		   addr,
	uint8_t			   byte,
	bool			   write)
{
	//	mii_mb_t *mb = slot->drv_priv;
	if (!write)
		byte = mii_video_get_vapor(mii);
	return byte;
}

static mii_slot_drv_t _driver = {
	.name = "mockingboard",
	.desc = "Mockingboard",
	.enable_flag = MII_INIT_MOCKINGBOARD,
	.init = _mii_mb_init,
	.reset = _mii_mb_reset,
	.access = _mii_mb_iospace_access,
	.probe = _mii_mb_probe,
};
MI_DRIVER_REGISTER(_driver);
