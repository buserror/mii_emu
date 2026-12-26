/*
 * mui_mui_menus.h
 *
 * Copyright (C) 2023 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once
#include "mui.h"
#include "mui/mui_types.h"

#define MUI_MENU_
// Enum for Menu Item UIDs, using FCC values for compatibility
typedef enum mii_menu_id_e {
	// Top-level menus
	MII_MENU_APPLE 				= FCC('a','p','p','l'),
	MII_MENU_FILE 				= FCC('f','i','l','e'),
	MII_MENU_MACHINE 			= FCC('m','a','c','h'),
	MII_MENU_VIDEO 				= FCC('v','i','d','e'),
	MII_MENU_CPU 				= FCC('c','p','u','m'),

	// Apple Menu
	MII_MENU_ABOUT 				= FCC('a','b','o','t'),

	// File Menu
	MII_MENU_NO_DRIVES 			= FCC('l','d','i','m'), // Placeholder
	MII_MENU_LOAD_RUN_BINARY 	= FCC('l','r','u','n'),
	MII_MENU_PREFS 				= FCC('p','r','e','f'),
	MII_MENU_QUIT 				= FCC('q','u','i','t'),
	// Dynamic slot config items base
	MII_MENU_SLOT_CONF_BASE 	= FCC('s','l','t','0'), // Base for Slot 1..7 config
	MII_MENU_SLOT_CONF_0 		= FCC_INDEXED(MII_MENU_SLOT_CONF_BASE, 0),
	MII_MENU_SLOT_CONF_1 		= FCC_INDEXED(MII_MENU_SLOT_CONF_BASE, 1),
	MII_MENU_SLOT_CONF_2 		= FCC_INDEXED(MII_MENU_SLOT_CONF_BASE, 2),
	MII_MENU_SLOT_CONF_3 		= FCC_INDEXED(MII_MENU_SLOT_CONF_BASE, 3),
	MII_MENU_SLOT_CONF_4 		= FCC_INDEXED(MII_MENU_SLOT_CONF_BASE, 4),
	MII_MENU_SLOT_CONF_5 		= FCC_INDEXED(MII_MENU_SLOT_CONF_BASE, 5),
	MII_MENU_SLOT_CONF_6 		= FCC_INDEXED(MII_MENU_SLOT_CONF_BASE, 6),

	// Video Menu
	MII_MENU_SHOW_HIDE_MENUS 	= FCC('s','h','m','b'),
	MII_MENU_TOGGLE_FULLSCREEN 	= FCC('t','g','l','F'),
	MII_MENU_VIDEO_DISTORTION 	= FCC('v','d','d','s'),
	MII_MENU_VIDEO_ROM_SUBMENU 	= FCC('v','r','o','m'),
	MII_MENU_CYCLE_COLOR_MODE 	= FCC('v','d','C','l'),
	MII_MENU_COLOR_NTSC 		= FCC('v','d','c','0'),
	MII_MENU_COLOR_NTSC_ALT 	= FCC('v','d','c','1'),
	MII_MENU_COLOR_MEGA2 		= FCC('v','d','c','2'),
	MII_MENU_COLOR_GREEN 		= FCC('v','d','c','3'),
	MII_MENU_COLOR_AMBER 		= FCC('v','d','c','4'),

	// Video ROM Submenu
	MII_MENU_VIDEO_ROM_INTL_SWITCH = FCC('a','l','t','f'),
	MII_MENU_VIDEO_ROM_US 		= FCC('v','d','R','0'),
	MII_MENU_VIDEO_ROM_FR 		= FCC('v','d','R','1'),
	MII_MENU_VIDEO_ROM_UK 		= FCC('v','d','R','2'),

	// Audio Menu (within Machine)
	MII_MENU_AUDIO_SUBMENU 		= FCC('s','a','u','d'),
	MII_MENU_AUDIO_MUTE 		= FCC('a','u','d','0'),
	MII_MENU_AUDIO_LOUDER 		= FCC('a','u','d','+'),
	MII_MENU_AUDIO_QUIETER 		= FCC('a','u','d','-'),

	// Machine Menu
	MII_MENU_CTRL_OAPPLE_RESET 	= FCC('c','r','e','s'),
	MII_MENU_CTRL_RESET 		= FCC('r','e','s','t'),
	MII_MENU_CONFIGURE_SLOTS 	= FCC('s','l','o','t'),
	MII_MENU_JOYSTICK 			= FCC('j','o','y','s'),

	// CPU Menu
	MII_MENU_CPU_1MHZ 			= FCC('m','h','z','1'),
	MII_MENU_CPU_3MHZ 			= FCC('m','h','z','3'),
	MII_MENU_CPU_STOP 			= FCC('s','t','o','p'),
	MII_MENU_CPU_RUN 			= FCC('r','u','n',' '),
	MII_MENU_CPU_STEP 			= FCC('s','t','e','p'),
	MII_MENU_CPU_NEXT 			= FCC('n','e','x','t'),

} mii_menu_id_e;


extern mui_menu_item_t m_apple_menu[];
extern mui_menu_item_t m_file_menu[];
extern mui_menu_item_t m_video_menu[];
extern mui_menu_item_t m_audio_menu[];
extern mui_menu_item_t m_machine_menu[];
extern mui_menu_item_t m_cpu_menu[];

#ifdef MII_MUI_MENUS_C
#define MII_MUI_APPLE_LOGO_DEFINE
#include "mii_mui_apple_logo.h"
mui_menu_item_t m_apple_menu[] = {
	{ .color_icon = mii_mui_apple_logo, .is_menutitle = 1, },
	{ .title = "About MII…",
			.uid = MII_MENU_ABOUT },
//	{ .title = "-", },
	{ },
};

mui_menu_item_t m_file_menu[] = {
	/* Placeholder for dynamic drive menus */
	{ .title = "No Drives Installed…",
			.disabled = 1,
			.uid = MII_MENU_NO_DRIVES, // Placeholder, may not be needed if dynamic items replace it
			.kcombo = MUI_GLYPH_SHIFT MUI_GLYPH_COMMAND "N" },
	{ .title = "-", },
	{ .title = "Load & Run Binary…",
			.disabled = 1, // Enabled when appropriate
			.uid = MII_MENU_LOAD_RUN_BINARY, },
	{ .title = "Preferences…",
			.uid = MII_MENU_PREFS,
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_RCTRL|MUI_MODIFIER_RSUPER, ','),
			.kcombo = MUI_GLYPH_CONTROL MUI_GLYPH_COMMAND "," },
	{ .title = "-" },
	{ .title = "Quit",
			.uid = MII_MENU_QUIT,
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_RCTRL|MUI_MODIFIER_RSUPER, 'Q'),
			.kcombo = MUI_GLYPH_CONTROL MUI_GLYPH_COMMAND "Q" },
	{ },
};

mui_menu_item_t m_video_rom_menu[] = {
	{ .title = "Intl. Font Switch",
		.uid = MII_MENU_VIDEO_ROM_INTL_SWITCH,
		.key_equ = MUI_KEY_EQU(MUI_MODIFIER_RCTRL, MUI_KEY_F10),
		.kcombo = MUI_GLYPH_CONTROL MUI_GLYPH_F10 },
	{ .title = "-" },
	{ .title = MUI_GLYPH_IIE " US ROM",
		.mark = MUI_GLYPH_TICK,
		.uid = MII_MENU_VIDEO_ROM_US },
	{ .title = MUI_GLYPH_IIE " French",
		.uid = MII_MENU_VIDEO_ROM_FR },
	{ .title = MUI_GLYPH_IIE " GB (UK)",
		.uid = MII_MENU_VIDEO_ROM_UK },
	{ },
};

mui_menu_item_t m_video_menu[] = {
	{ .title = "Show/Hide Menus",
			.uid = MII_MENU_SHOW_HIDE_MENUS,
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_RCTRL, MUI_KEY_F1),
			.kcombo = MUI_GLYPH_CONTROL MUI_GLYPH_F1 },
	{ .title = "Toggle Fullscreen",	// Handled in the X11 layer, not MUI
			.uid = MII_MENU_TOGGLE_FULLSCREEN,
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_RCTRL|MUI_MODIFIER_RSHIFT, '\x1b'),
			.kcombo = MUI_GLYPH_CONTROL MUI_GLYPH_SHIFT MUI_GLYPH_ESC },
	{ .title = "Video Distortion",
		.uid = MII_MENU_VIDEO_DISTORTION,
//		.key_equ = MUI_KEY_EQU(MUI_MODIFIER_RCTRL, MUI_KEY_F10),
//		.kcombo = MUI_GLYPH_CONTROL MUI_GLYPH_F10
	},
	{ .title = "Character ROM",
			.kcombo = MUI_GLYPH_SUBMENU,
			.uid = MII_MENU_VIDEO_ROM_SUBMENU,
			.submenu = m_video_rom_menu },
	{ .title = "Cycle Color Mode",
			.uid = MII_MENU_CYCLE_COLOR_MODE,
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_RCTRL, MUI_KEY_F11),
			.kcombo = MUI_GLYPH_CONTROL MUI_GLYPH_F11 },
	{ .title = "-", },
	{ .title = "Color NTSC",
			.mark = MUI_GLYPH_TICK,
			.uid = MII_MENU_COLOR_NTSC },
	{ .title = "Color NTSC (Alt)",
			.mark = MUI_GLYPH_TICK,
			.uid = MII_MENU_COLOR_NTSC_ALT },
	{ .title = "Color Mega2",
			.mark = MUI_GLYPH_TICK,
			.uid = MII_MENU_COLOR_MEGA2 },
	{ .title = "Green",
			.uid = MII_MENU_COLOR_GREEN },
	{ .title = "Amber",
			.uid = MII_MENU_COLOR_AMBER },
	{ },
};
mui_menu_item_t m_audio_menu[] = {
	{ .title = "Mute",
			.uid = MII_MENU_AUDIO_MUTE,
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_RCTRL, MUI_KEY_F10),
			.kcombo = MUI_GLYPH_CONTROL MUI_GLYPH_F10 },
	{ .title = "-", },
	{ .title = "Louder",
			.uid = MII_MENU_AUDIO_LOUDER,
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_RCTRL|MUI_MODIFIER_RSHIFT, '+'),
			.kcombo = MUI_GLYPH_CONTROL MUI_GLYPH_SHIFT "+" },
	{ .title = "Quieter",
			.uid = MII_MENU_AUDIO_QUIETER,
			// shift-minus is _ (underscore)
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_RCTRL|MUI_MODIFIER_RSHIFT, '_'),
			.kcombo = MUI_GLYPH_CONTROL MUI_GLYPH_SHIFT "-" },
	{ },
};
mui_menu_item_t m_machine_menu[] = {
	{ .title = MUI_GLYPH_OAPPLE "-Control-Reset",
			.uid = MII_MENU_CTRL_OAPPLE_RESET,
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_RCTRL|MUI_MODIFIER_RSHIFT, MUI_KEY_F12),
			.kcombo = MUI_GLYPH_CONTROL MUI_GLYPH_SHIFT MUI_GLYPH_F12 },
	{ .title = "Control-Reset",
			.uid = MII_MENU_CTRL_RESET,
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_RCTRL, MUI_KEY_F12),
			.kcombo = MUI_GLYPH_CONTROL MUI_GLYPH_F12 },
	{ .title = "-", },
	{ .title = "Configure Slots…",
			.uid = MII_MENU_CONFIGURE_SLOTS },
	{ .title = "Joystick…",
			.uid = MII_MENU_JOYSTICK },
	{ .title = "-", },
//	{ .title = "Video",
//			.kcombo = MUI_GLYPH_SUBMENU,
//			.submenu = m_video_menu },
	{ .title = "Audio",
			.kcombo = MUI_GLYPH_SUBMENU,
			.uid = MII_MENU_AUDIO_SUBMENU,
			.submenu = m_audio_menu },
	{ },
};
mui_menu_item_t m_cpu_menu[] = {
	{ .title = "Normal: 1MHz",
			.uid = MII_MENU_CPU_1MHZ,
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_LSUPER, MUI_KEY_F2),
			.kcombo = MUI_GLYPH_COMMAND MUI_GLYPH_F2 },
	{ .title = "Fast: 3.5MHz",
			.uid = MII_MENU_CPU_3MHZ,
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_LSUPER, MUI_KEY_F3),
			.kcombo = MUI_GLYPH_COMMAND MUI_GLYPH_F3 },
	{ .title = "-", },
	{ .title = "Stop",
			.kcombo = MUI_GLYPH_COMMAND MUI_GLYPH_F4,
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_LSUPER, MUI_KEY_F4),
			.uid = MII_MENU_CPU_STOP },
	{ .title = "Running",
			.kcombo = MUI_GLYPH_COMMAND MUI_GLYPH_F5,
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_LSUPER, MUI_KEY_F5),
			.uid = MII_MENU_CPU_RUN },
	{ .title = "Step",
			.kcombo = MUI_GLYPH_COMMAND MUI_GLYPH_F6,
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_LSUPER, MUI_KEY_F6),
			.uid = MII_MENU_CPU_STEP },
	{ .title = "Next",
			.kcombo = MUI_GLYPH_COMMAND MUI_GLYPH_F7,
			.key_equ = MUI_KEY_EQU(MUI_MODIFIER_LSUPER, MUI_KEY_F7),
			.uid = MII_MENU_CPU_NEXT },
	{ },
};

#endif
