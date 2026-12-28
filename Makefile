# Makefile
#
# Copyright (C) 2024 Michel Pollet <buserror@gmail.com>
#
# SPDX-License-Identifier: MIT

# GCC is default -- simply because it's faster to compile!
# From cursory tests, clang doesn't really add anything in terms of perfs.
CC				= gcc
SHELL			= /bin/bash
# This is where (g)make looks for the source files for implicit rules
VPATH			:= src src/format src/drivers src/roms contrib
VPATH 			+= ui_gl

CPPFLAGS		+= -Isrc -Isrc/format -Isrc/roms -Isrc/drivers
CPPFLAGS		+= -Icontrib
CPPFLAGS		+= -Ilibmish/src
CPPFLAGS		+= -Ilibmui/src -Ilibmui/contrib

OPTIMIZE		?= -O3 -march=native -ffast-math -ftree-vectorize
#OPTIMIZE		?= -O0 -g -fno-omit-frame-pointer
CFLAGS			+= --std=gnu99 -Wall -Wextra -g
# This is useful for debugging, not so much for actual use
#CFLAGS			+= -fno-omit-frame-pointer
CFLAGS			+= $(OPTIMIZE)
CFLAGS			+= -Wno-unused-parameter -Wno-unused-function \
						-Wno-unused-result
LDLIBS			+= -lX11 -lGL -lGLU
LDLIBS			+= -lpthread -lutil -lm

# better/faster linker
HAS_MOLD		:= $(shell which mold && echo 1)
ifeq ($(HAS_MOLD),1)
LDFLAGS 		+= -B/usr/libexec/mold
endif

VERSION			:= ${shell \
						echo $$(git describe --tags --abbrev=0 2>/dev/null || \
							echo "(dev)") \
						$$(git log -1 --date=short --pretty="%h %cd")}
CPPFLAGS		+= -DMII_VERSION="\"$(VERSION)\""
# Version made safe to use in a filename, e.g. "dev-d743375-2026-12-23"
VERSION_SLUG	:= $(shell echo "$(VERSION)" | \
						tr -cs 'A-Za-z0-9._-' '-' | \
						sed -e 's/^-//' -e 's/-$$//')
APPIMAGE_ARCH	:= $(shell uname -m)

HAS_ALSA		:= $(shell pkg-config --exists alsa && echo 1)
ifeq ($(HAS_ALSA),1)
LDLIBS			+= $(shell pkg-config --libs alsa)
CPPFLAGS		+= $(shell pkg-config --cflags alsa) -DHAS_ALSA
else
${warning ALSA not found, no sound support}
endif

# Optional libslirp backend for Uthernet II MAC Raw mode
HAS_LIBSLIRP	:= $(shell pkg-config --exists slirp && echo 1)
LIBSLIRP_PC		:= slirp
ifneq ($(HAS_LIBSLIRP),1)
HAS_LIBSLIRP	:= $(shell pkg-config --exists libslirp && echo 1)
LIBSLIRP_PC		:= libslirp
endif
ifeq ($(HAS_LIBSLIRP),1)
CPPFLAGS		+= $(shell pkg-config --cflags $(LIBSLIRP_PC)) \
						-DHAS_LIBSLIRP
LDLIBS			+= $(shell pkg-config --libs $(LIBSLIRP_PC))
else
${warning libslirp not found, Uthernet II MAC raw networking disabled}
endif

O 				:= build-$(shell $(CC) -dumpmachine)
BIN 			:= $(O)/bin
LIB 			:= $(O)/lib
OBJ 			:= $(O)/obj

all				: $(BIN)/mii_emu_gl.mapp

MII_SRC			:= $(wildcard src/*.c src/format/*.c \
							src/drivers/*.c contrib/*.c src/roms/*.c)
UI_SRC			:= $(wildcard ui_gl/*.c)

SRC				:= $(MII_SRC) $(UI_SRC)
ALL_OBJ			:= ${patsubst %, ${OBJ}/%, ${notdir ${SRC:.c=.o}}}

CPPFLAGS		+= ${shell pkg-config --cflags pixman-1}
LDLIBS			+= ${shell pkg-config --libs pixman-1}

# this requires 64 bits ints, as it's used by xorg
# This uses tinycc, which is handy to run that sort of tools
ui_gl/mii_icon64.h	: contrib/mii-icon-64.png
	tcc -run libmui/utils/png2raw.c -t "unsigned long" -n mii_icon64 -o $@ $<
ui_gl/mii_mui_apple_logo.h : docs/Apple_logo_rainbow_version2_28x28.png
	tcc -run libmui/utils/png2raw.c -n mii_mui_apple_logo -o $@ $<

ASSETS_ZIP 		:= $(OBJ)/mii_emu_gl_assets.zip

$(ASSETS_ZIP) 	: resources/dialogs.dtb | $(OBJ)
	@echo "  ZIP     $@"
	$(Q)rm -f $@
	$(Q)cd resources && zip -q -r ../$@ dialogs.dtb

$(BIN)/.mii_emu_gl.elf : $(ALL_OBJ) $(LIB)/libmish.a $(LIB)/libmui.a | mish mui
	@echo "  LD      $@"
	$(Q)$(CC) $(LDFLAGS) -o $@ $(filter %.o %.a,$^) $(LDLIBS)

$(BIN)/mii_emu_gl.mapp : $(BIN)/.mii_emu_gl.elf $(ASSETS_ZIP)
	@echo "  MKAPP   $@"
	$(Q)cat $^ > $@.temp
	$(Q)chmod +x $@.temp
	$(Q)mv $@.temp $@

.PHONY			: mish mui
mish 			: $(LIB)/libmish.a
LDLIBS 			+= $(LIB)/libmish.a
$(LIB)/libmish.a : ${wildcard libmish/src/*} | $(LIB) $(OBJ) $(BIN)
	mkdir -p $(OBJ)/libmish && \
	make -j -C libmish O="../" CC="$(CC)" V="$(V)" static

LDLIBS 			+= $(LIB)/libmui.a
mui 			: $(LIB)/libmui.a
$(LIB)/libmui.a : ${wildcard libmui/src/*.[ch]} \
						${wildcard libmui/src/*/*.[ch]} | $(LIB) $(OBJ) $(BIN)
	mkdir -p $(OBJ)/libmui && \
	make -j -C libmui BUILD_DIR="../" CC="$(CC)" \
			V="$(V)" OPTIMIZE="$(OPTIMIZE)" static

#  Smartport firmware needs the assembler first
test/asm/%.bin	: test/asm/%.asm | $(BIN)/mii_asm
	$(BIN)/mii_asm -v -o $@ $<

include src/roms/Makefile.inc

clean			:
	rm -rf $(O); make -C libmui clean; make -C libmish clean

.PHONY			: watch tests
# This is for development purpose. This will recompile the project
# everytime a file is modified.
watch			:
	while true; do \
		clear; $(MAKE) -j all ; \
		inotifywait -qre close_write src src/format ui_gl test \
					libmui libmui/src; \
	done

tests				: $(BIN)/mii_test $(BIN)/mii_cpu_test $(BIN)/mii_asm \
						$(BIN)/mb_test $(BIN)/mii_net_test

ifeq ($(V),1)
Q :=
else
Q := @
endif

$(BIN)/mb_test 	: test/mb_test.c src/drivers/mockingboard.h
	@echo "  TEST" ${filter -O%, $(CPPFLAGS) $(CFLAGS)} $@
	$(Q)$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test/mb_test.c -lm

$(BIN)/mii_net_test : test/mii_net_test.c src/mii_net.c src/mii_net.h
$(BIN)/mii_net_test : CPPFLAGS = -Isrc -Icontrib -Ilibmish/src \
							$(if $(filter 1,$(HAS_LIBSLIRP)),\
								$(shell pkg-config --cflags $(LIBSLIRP_PC)) -DHAS_LIBSLIRP)
$(BIN)/mii_net_test : LDLIBS = -lpthread \
							$(if $(filter 1,$(HAS_LIBSLIRP)),\
								$(shell pkg-config --libs $(LIBSLIRP_PC)))
$(BIN)/mii_net_test :
	@echo "  TEST" ${filter -O%, $(CPPFLAGS) $(CFLAGS)} $@
	$(Q)$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ test/mii_net_test.c src/mii_net.c $(LDLIBS)

# Base test without the UI -- this re-include all C source in one big
# executable, ignoring the existing .o files, just so we can have custom flags
# for the test
$(BIN)/mii_test 	: test/mii_test.c ${MII_SRC}
$(BIN)/mii_test		: CFLAGS = --std=gnu99 -Wall -Wextra -g -O0 -Og \
							-Wno-unused-parameter -Wno-unused-function
$(BIN)/mii_test		: CPPFLAGS = -DMII_TEST \
							-Isrc -Isrc/format -Isrc/roms -Isrc/drivers -Icontrib \
							-Ilibmish/src \
							$(if $(filter 1,$(HAS_LIBSLIRP)),\
								$(shell pkg-config --cflags $(LIBSLIRP_PC)) -DHAS_LIBSLIRP)
$(BIN)/mii_test		: LDLIBS = $(if $(filter 1,$(HAS_LIBSLIRP)),\
								$(shell pkg-config --libs $(LIBSLIRP_PC)))
$(BIN)/mii_test 	:
	@echo "  TEST" ${filter -O%, $(CPPFLAGS) $(CFLAGS)} $@
	$(Q)$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $^ $(LIB)/libmish.a $(LDLIBS)


$(BIN)/mii_cpu_test	: CFLAGS := -O0 -Og ${filter-out -O%, $(CFLAGS)}
$(BIN)/mii_cpu_test	: CPPFLAGS += -DMII_TEST -DMII_65C02_DIRECT_ACCESS=0
$(BIN)/mii_cpu_test : test/mii_cpu_test.c src/mii_65c02*.c
	@echo "  TEST" ${filter -O%, $(CPPFLAGS) $(CFLAGS)} $@
	$(Q)$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $^

# Assembler for the 6502 -- it picks the .c it needs, no need for other objects

$(BIN)/mii_asm	 	: test/mii_asm.c
	@echo "  CC+LD" ${filter -O%, $(CPPFLAGS) $(CFLAGS)} $@
	$(Q)$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $^

$(OBJ)/%.o 			: %.c | $(OBJ)
	@echo "  CC" ${filter -O%, $(CPPFLAGS) $(CFLAGS)} "$<"
	$(Q)$(CC) -MMD $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

$(BIN)/%			:  | $(BIN)
	@echo "  LD      $@"
	$(Q)$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

$(OBJ) $(BIN) $(LIB) :
	@mkdir -p $@

# Generates the necessary file to help clangd index the files properly.
# This currently has to be done manually, but helps a lot if you use 'kate'
# editor or anthing else that is compatible with the LSP protocol (vscode too)
compile_commands.json: lsp
lsp:
	{ $$(which gmake) CC=gcc V=1 --always-make --dry-run all tests; \
		$$(which gmake) CC=gcc V=1 --always-make --dry-run -C libmish ; \
		$$(which gmake) CC=gcc V=1 --always-make --dry-run -C libmui all tests ; } | \
		sh utils/clangd_gen.sh >compile_commands.json

-include $(O)/*.d
-include $(O)/obj/*.d

DESTDIR		:= /usr/local

.PHONY		: install avail

install:
	mkdir -p $(DESTDIR)/bin
	cp $(BIN)/mii_emu_gl.mapp $(DESTDIR)/bin/mii_emu_gl

avail:
	mkdir -p $(DESTDIR)/bin
	rm -f $(DESTDIR)/bin/mii_emu_gl && \
		ln -sf $(realpath $(BIN)/mii_emu_gl.mapp) $(DESTDIR)/bin/mii_emu_gl

APPDIR			:= $(O)/AppDir
APPIMAGE		:= $(O)/mii_emu_gl-$(VERSION_SLUG)-$(APPIMAGE_ARCH).AppImage

# Build in a Debian 12 container so the AppImage runs on older glibc
# (2.36+) too. appimage-local builds with the host toolchain instead.
.PHONY			: appimage appimage-local appimage-portable
appimage		: appimage-portable
appimage-portable	:
	@echo "  APPIMAGE (portable) $(APPIMAGE)"
	$(Q)utils/build-appimage-portable.sh $(APPIMAGE)

appimage-local	: $(APPIMAGE)

$(APPIMAGE)		: $(BIN)/mii_emu_gl.mapp contrib/AppRun \
						contrib/mii_emu.desktop contrib/mii-icon-64.png \
						utils/make-appimage.sh
	@echo "  APPIMAGE $@"
	$(Q)utils/make-appimage.sh $(BIN)/mii_emu_gl.mapp \
				$(APPDIR) $@ $(APPIMAGE_ARCH)


-include Makefile-extras*.local
