/*
 * mii_rom.h
 *
 * Copyright (C) 2023 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 *
 */

#pragma once
#ifdef __cplusplus
extern "C" {
#endif

/*
 * ROM and rom queue declaration. The ROM queue is just a single list of ROM
 * that auto-add themselves to the list. There is a small utility function to
 * locate a rom by name, or by class.
 */

#include <stdint.h>
#include "bsd_queue.h"

typedef struct mii_rom_t {
	SLIST_ENTRY(mii_rom_t) self;
	char *			name;
	char *			cls;
	char *			description;
	const uint8_t *	rom;
	uint32_t 		len;
} mii_rom_t;


void
mii_rom_register(
		struct mii_rom_t *rom);

mii_rom_t *
mii_rom_get(
		const char *name);

mii_rom_t *
mii_rom_get_class(
		mii_rom_t * prev,
		const char *cls);

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
#define MII_ROM(_d) \
class __singleton_rom_##_d { \
public: \
	__singleton_rom_##_d() { \
		mii_rom_register(&_d); \
	} \
}; \
static __singleton_rom_##_d __decl_rom_##_d;
#else	// __cplusplus

// return the index of the rom 'name' of the class 'class' in the list
// or -1 if not found
int
mii_rom_get_rom_index(
		const char *class,
		const char *name);
// return the name of the rom 'index' of the class 'class' in the list
// or -1 if not found
int
mii_rom_get_rom_name(
		const char *class,
		unsigned	index,
		unsigned int len,
		char 		name[len]);

#define MII_ROM(_d) \
	__attribute__((constructor,used)) \
	static void _mii_rom_register_##_d() { \
		mii_rom_register(&_d); \
	}
#endif // __cplusplus