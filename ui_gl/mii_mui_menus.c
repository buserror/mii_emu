/*
 * mii_mui_menus.c
 *
 * Copyright (C) 2023 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>

#include "mii_mui.h"
#include "mii_thread.h"
#define MII_MUI_MENUS_C
#include "mii_mui_menus.h"
#include "mii_mui_settings.h"
#include "mii_rom.h"

struct mii_x11_t;
void
mii_x11_reload_config(
	struct mii_x11_t *ui,
	bool reboot );
void
mii_ui_reconfigure_slot(
		mii_t * mii,
		mii_machine_config_t * config,
		int slot );


static int
mii_quit_confirm_cb(
		mui_window_t *win,
		void * cb_param,
		uint32_t what,
		void * param)
{
	mii_mui_t * ui = cb_param;
//	printf("%s %4.4s\n", __func__, (char*)&what);
	if (what == MUI_CONTROL_ACTION_SELECT) {
		mui_control_t * c = param;
//		printf("%s %4.4s\n", __func__, (char*)&c->uid);
		if (c->uid == MUI_ALERT_BUTTON_OK) {
//			printf("%s Quit\n", __func__);
			mii_t * mii = &ui->mii;
			mii->state = MII_TERMINATE;
		}
	}
	return 0;
}

static int
mii_config_save_cb(
		mui_window_t *win,
		void * cb_param,
		uint32_t what,
		void * param)
{
	mii_mui_t * ui = cb_param;
	printf("%s %4.4s\n", __func__, (char*)&what);
	switch (what) {
		case MII_MUI_SLOTS_SAVE:
			printf("%s *** Rebooting\n", __func__);
			mii_x11_reload_config((void*)ui, true);
			mii_emu_save(&ui->cf, &ui->config);
			break;
		case MII_MUI_DISK2_SAVE:
		case MII_MUI_SMARTPORT_SAVE: {
			mii_2dsk_conf_t * conf = param;
			mii_t * mii = &ui->mii;
			mii_machine_config_t * config = &ui->config;
			mii_ui_reconfigure_slot(mii, config, conf->slot_id + 1);
			mii_emu_save(&ui->cf, &ui->config);
		}	break;
		case MII_MUI_1MB_SAVE: {
			mii_1mb_conf_t * conf = param;
			mii_t * mii = &ui->mii;
			mii_machine_config_t * config = &ui->config;
			mii_ui_reconfigure_slot(mii, config, conf->slot_id + 1);
			mii_emu_save(&ui->cf, &ui->config);
		}	break;
		case MII_MUI_SSC_SAVE: {
			mii_ssc_conf_t * conf = param;
			mii_t * mii = &ui->mii;
			mii_machine_config_t * config = &ui->config;
			mii_ui_reconfigure_slot(mii, config, conf->slot_id + 1);
			mii_emu_save(&ui->cf, &ui->config);
		}	break;
		case MII_MUI_LOADBIN_SAVE: {
			mii_loadbin_conf_t * conf = param;
		//	mii_t * mii = &ui->mii;
		//	mii_machine_config_t * config = &ui->config;
			mii_th_signal_t sig = {
				.cmd = SIGNAL_LOADBIN,
				.ptr = conf,
			};
			mii_thread_signal(&ui->threads, MII_THREAD_CPU, sig);
			mii_thread_signal(&ui->threads, MII_THREAD_LOADBIN, sig);
			mii_emu_save(&ui->cf, &ui->config);
		}	break;
		case MII_MUI_JOYSTICK_SAVE: {
			mii_joystick_conf_t * conf = param;
			mii_th_signal_t sig = {
				.cmd = SIGNAL_JOYSTICK_UPDATE,
				.ptr = conf,
			};
			mii_thread_signal(&ui->threads, MII_THREAD_JOYSTICK, sig);
			mii_emu_save(&ui->cf, &ui->config);
		}	break;
		case MII_MUI_PREFS_SAVE: {
			printf("%s *** Syncing Preferences\n", __func__);
			mii_x11_reload_config((void*)ui, false);
			mii_emu_save(&ui->cf, &ui->config);
		}	break;
	}
	return 0;
}

void
mii_config_open_slots_dialog(
		mii_mui_t * ui)
{
	mui_window_set_action(
		mii_mui_configure_slots(&ui->mui, &ui->config),
		mii_config_save_cb, ui);
}

// this probably needs to be declared differently
void
mii_mui_toggle_fullscreen(
	mii_mui_t * _ui );
void
mii_mui_toggle_distortion(
	mii_mui_t * _ui );


static int
mii_menubar_action(
		mui_window_t *win,	// window (menubar)
		void * cb_param,
		uint32_t what,
		void * param)
{
	mii_mui_t * ui = cb_param;
	mui_t * mui = &ui->mui;
	mii_t * mii = &ui->mii;

//	printf("%s %4.4s\n", __func__, (char*)&what);

	switch (what) {
		case MUI_MENUBAR_ACTION_PREPARE: {
			mui_menu_item_t * items = param;
		//	printf("%s prepare (%s)\n", __func__, items[0].title);
			for (int i = 0; items[i].title; i++) {
				// Cast uid to the enum type for the switch
				switch ((mii_menu_id_e)items[i].uid) {
					case MII_MENU_COLOR_NTSC:
					case MII_MENU_COLOR_NTSC_ALT:
					case MII_MENU_COLOR_MEGA2:
					case MII_MENU_COLOR_GREEN:
					case MII_MENU_COLOR_AMBER: {
						// Derive index from enum value relative to the base color enum
						int idx = FCC_INDEX(items[i].uid);
						if (mii->video.color_mode == idx)
							strcpy(items[i].mark, MUI_GLYPH_TICK);
						else
							items[i].mark[0] = 0;
					}	break;
					case MII_MENU_VIDEO_DISTORTION: {
						if (ui->config.video.distortion)
							strcpy(items[i].mark, MUI_GLYPH_TICK);
						else
							items[i].mark[0] = 0;
					}	break;
					case MII_MENU_VIDEO_ROM_US:
					case MII_MENU_VIDEO_ROM_FR:
					case MII_MENU_VIDEO_ROM_UK: {	// video rom switch
						// Derive index from enum value relative to the base ROM enum
						int idx = FCC_INDEX(items[i].uid);
						int rom_idx = mii_rom_get_rom_index(
								"video", mii->video.rom->name);
						if (rom_idx == idx)
							strcpy(items[i].mark, MUI_GLYPH_TICK);
						else
							items[i].mark[0] = 0;
					}	break;
					case MII_MENU_AUDIO_MUTE:
						if (mii->audio.muted)
							strcpy(items[i].mark, MUI_GLYPH_TICK);
						else
							items[i].mark[0] = 0;
						break;
					case MII_MENU_AUDIO_LOUDER:
						items[i].disabled = mii->speaker.source.volume >= 10;
						break;
					case MII_MENU_AUDIO_QUIETER:
						items[i].disabled = mii->speaker.source.volume <= 0.1;
						break;
					case MII_MENU_AUDIO_SUBMENU:
						// are we in silent mode ?
						items[i].disabled = mii->audio.drv == NULL;
						break;
					case MII_MENU_CPU_1MHZ:
						if (mii->speed <= 1.1 && mii->speed >= 0.9)
							strcpy(items[i].mark, MUI_GLYPH_TICK);
						else
							items[i].mark[0] = 0;
						break;
					case MII_MENU_CPU_3MHZ:
						if (mii->speed >= 2)
							strcpy(items[i].mark, MUI_GLYPH_TICK);
						else
							items[i].mark[0] = 0;
						break;
					case MII_MENU_CPU_STOP: {
						if (mii->state == MII_STOPPED) {
							items[i].title = "Stopped";
							strcpy(items[i].mark, MUI_GLYPH_TICK);
						} else {
							items[i].title = "Stop";
							items[i].mark[0] = 0;
						}
					}	break;
					case MII_MENU_CPU_RUN: {
						if (mii->state == MII_RUNNING) {
							items[i].title = "Running";
							strcpy(items[i].mark, MUI_GLYPH_TICK);
						} else {
							items[i].title = "Continue";
							items[i].mark[0] = 0;
						}
					}	break;
					case MII_MENU_CPU_NEXT:
					case MII_MENU_CPU_STEP: {
						items[i].disabled = mii->state == MII_RUNNING;
					}	break;
					/*
					 * These menu items are disabled when a window/dialog
					 * is open.
					 */
					case MII_MENU_JOYSTICK:
					case MII_MENU_LOAD_RUN_BINARY:
					case MII_MENU_ABOUT:
					case MII_MENU_CONFIGURE_SLOTS: {
						items[i].disabled = mui_window_front(mui) != NULL;
					}	break;
					case MII_MENU_SHOW_HIDE_MENUS: {
						items[i].disabled =
								(mui_window_front(mui) != NULL) ||
								(ui->transition.state != MII_MUI_TRANSITION_NONE);
					}	break;
					case MII_MENU_VIDEO_ROM_INTL_SWITCH: {
						items[i].disabled = mii->video.rom->len < (8*1024);
						// bank zero is the international one
						if (mii->video.rom_bank == 0 && !items[i].disabled)
							strcpy(items[i].mark, MUI_GLYPH_TICK);
						else
							items[i].mark[0] = 0;
					}	break;
					case MII_MENU_SLOT_CONF_0:
					case MII_MENU_SLOT_CONF_1:
					case MII_MENU_SLOT_CONF_2:
					case MII_MENU_SLOT_CONF_3:
					case MII_MENU_SLOT_CONF_4:
					case MII_MENU_SLOT_CONF_5:
					case MII_MENU_SLOT_CONF_6: {
						// Slot items are always enabled unless a window is front
							items[i].disabled = mui_window_front(mui) != NULL;
					}	break;
					// Default case to handle any UIDs not explicitly covered
					default:
						break;
				}
			}
		}	break;
		case MUI_MENUBAR_ACTION_SELECT: {
			mui_menu_item_t * item = param;
		//	printf("%s Selected %4.4s '%s'\n", __func__,
		//			(char*)&item->uid, item->title);
			// Cast uid to the enum type for the switch
			switch ((mii_menu_id_e)item->uid) {
				case MII_MENU_ABOUT: {
					mii_mui_about(&ui->mui);
				}	break;
				case MII_MENU_QUIT: {
					if (!ui->mui_visible &&
								ui->transition.state == MII_MUI_TRANSITION_NONE)
						ui->transition.state = MII_MUI_TRANSITION_SHOW_UI;
					mui_window_t * really = mui_window_get_by_id(
											&ui->mui, MII_MENU_QUIT); // Use enum
					if (really)
						mui_window_select(really);
					else {
						really = mui_alert(mui, C2_PT(0,0),
										"Quitting",
										"Do you really want to quit the emulator?",
										MUI_ALERT_WARN);
						// Use the same enum for the alert window ID for consistency
						really->uid = MII_MENU_QUIT;
						mui_window_set_action(really, mii_quit_confirm_cb, ui);
					}
				}	break;
				case MII_MENU_SHOW_HIDE_MENUS: {
					if (ui->transition.state != MII_MUI_TRANSITION_NONE)
						break;
					if (ui->mui_visible) {
						ui->transition.state = MII_MUI_TRANSITION_HIDE_UI;
					} else {
						ui->transition.state = MII_MUI_TRANSITION_SHOW_UI;
					}
				}	break;
				case MII_MENU_SLOT_CONF_0:
				case MII_MENU_SLOT_CONF_1:
				case MII_MENU_SLOT_CONF_2:
				case MII_MENU_SLOT_CONF_3:
				case MII_MENU_SLOT_CONF_4:
				case MII_MENU_SLOT_CONF_5:
				case MII_MENU_SLOT_CONF_6: {
					// Derive slot index from enum value relative to the base slot enum
					int slot = FCC_INDEX(item->uid);
					printf("%s configure slot %4.4s %d\n", __func__,
							(char*)&item->uid, slot);

					mui_window_set_action(
						mii_mui_configure_slot(&ui->mui, &ui->config, slot),
						mii_config_save_cb, ui);
				}	break;
				case MII_MENU_CONFIGURE_SLOTS: {
					mii_config_open_slots_dialog(ui);
				}	break;
				case MII_MENU_JOYSTICK: {
					mui_window_set_action(
						mii_mui_configure_joystick(&ui->mui, &ui->config.joystick),
						mii_config_save_cb, ui);
				}	break;
				case MII_MENU_LOAD_RUN_BINARY: {
					mui_window_set_action(
						mii_mui_load_binary(&ui->mui, &ui->config.loadbin),
						mii_config_save_cb, ui);
				}	break;
				case MII_MENU_PREFS: {
					mui_window_set_action(
						mii_mui_configure_prefs(&ui->mui, &ui->config),
						mii_config_save_cb, ui);
				}	break;
				case MII_MENU_CTRL_OAPPLE_RESET: {
					mii_x11_reload_config((void*)ui, true);
				}	break;
				case MII_MENU_CTRL_RESET: {
					mii_th_signal_t sig = {
						.cmd = SIGNAL_RESET,
						.data = 0,
					};
					mii_thread_signal(&ui->threads, MII_THREAD_CPU, sig);
				}	break;
				case MII_MENU_AUDIO_MUTE:
					mii->audio.muted = !mii->audio.muted;
					ui->config.audio_muted = mii->audio.muted;
					break;
				case MII_MENU_AUDIO_LOUDER:
					mii_audio_sink_volume(&mii->audio,
							mii->audio.volume + 1);
					ui->config.audio_volume = mii->audio.volume;
					break;
				case MII_MENU_AUDIO_QUIETER:
					mii_audio_sink_volume(&mii->audio,
							mii->audio.volume - 1);
					ui->config.audio_volume = mii->audio.volume;
					break;
				case MII_MENU_CYCLE_COLOR_MODE: {
//					printf("%s Cycle video\n", __func__);
					// this is auto clamped
					mii_video_set_mode(mii, mii->video.color_mode + 1);
					ui->config.video.mode = mii->video.color_mode;
				}	break;
				case MII_MENU_COLOR_NTSC:
				case MII_MENU_COLOR_NTSC_ALT:
				case MII_MENU_COLOR_MEGA2:
				case MII_MENU_COLOR_GREEN:
				case MII_MENU_COLOR_AMBER: {
					int idx = FCC_INDEX(item->uid);
					// Derive index from enum value relative to the base color enum
					mii_video_set_mode(mii, idx);
					ui->config.video.mode = mii->video.color_mode;
				}	break;
				case MII_MENU_VIDEO_ROM_INTL_SWITCH: {
					mii->video.rom_bank = !mii->video.rom_bank;
					// this forces a refresh
					mii_video_set_mode(mii, mii->video.color_mode);
				}	break;
				case MII_MENU_VIDEO_DISTORTION: {
				//	ui->config.video.distortion = !ui->config.video.distortion;
					mii_mui_toggle_distortion(ui);
				}	break;
				case MII_MENU_VIDEO_ROM_US:
				case MII_MENU_VIDEO_ROM_FR:
				case MII_MENU_VIDEO_ROM_UK: {	// video rom switch
					// Derive index from enum value relative to the base ROM enum
					int idx = FCC_INDEX(item->uid);
					char name[64];
					if (mii_rom_get_rom_name(
							"video", idx, sizeof(name), name) == 0) {
						mii_rom_t * rom = mii_rom_get(name);
						if (rom) {
							mii->video.rom = rom;
							mii->video.rom_bank = 0;
							mii_video_set_mode(mii, mii->video.color_mode);
						} else {
							printf("%s can't find video rom %s\n",
									__func__, name);
						}
					}
				}	break;
				case MII_MENU_TOGGLE_FULLSCREEN:
					printf("Toggle Fullscreen\n");
					mii_mui_toggle_fullscreen(ui);
					break;
				case MII_MENU_CPU_1MHZ:
					mii->speed = MII_SPEED_NTSC;
					break;
				case MII_MENU_CPU_3MHZ:
					mii->speed = MII_SPEED_TITAN;
					break;
				case MII_MENU_CPU_STOP: {
					mii_th_signal_t sig = {
						.cmd = SIGNAL_STOP,
					};
					mii_thread_signal(&ui->threads, MII_THREAD_CPU, sig);
				}	break;
				case MII_MENU_CPU_STEP: {
					mii_th_signal_t sig = {
						.cmd = SIGNAL_STEP,
					};
					mii_thread_signal(&ui->threads, MII_THREAD_CPU, sig);
				}	break;
				case MII_MENU_CPU_NEXT: {
					mii_th_signal_t sig = {
						.cmd = SIGNAL_NEXT,
					};
					mii_thread_signal(&ui->threads, MII_THREAD_CPU, sig);
				}	break;
				case MII_MENU_CPU_RUN: {
					mii_th_signal_t sig = {
						.cmd = SIGNAL_RUN,
					};
					mii_thread_signal(&ui->threads, MII_THREAD_CPU, sig);
				}	break;
				default:
					// Use %x to print the UID if it's not a known enum
					printf("%s menu item UID 0x%x '%4.4s' %s IGNORED\n",
							__func__, item->uid, (char *)&item->uid, item->title);
					break;
			}
		}	break;
		case MUI_MENUBAR_ACTION_OPEN:
		case MUI_MENUBAR_ACTION_CLOSE:
			// Menu is closing, no action needed for now
			break;
		default:
			// Use %d for what as it's not necessarily an FCC anymore
			printf("%s action %4.4s IGNORED?\n", __func__, (char *)&what);
			break;
	}
	return 0;
}

void
mii_mui_menu_slot_menu_update(
	mii_mui_t * ui)
{
	mui_window_t * mbar = mui_menubar_get(&ui->mui);
	// Use enum for getting the menu control
	mui_control_t * m = mui_control_get_by_id(mbar, MII_MENU_FILE);
	mui_menu_items_t * items = mui_popupmenu_get_items(m);

//	printf("%s items %p count %d RO:%d\n",
//		__func__, items, items? items->count : 0, items? items->read_only : 0);

	mui_menu_items_clear(items);
	if (!items->read_only)
		mui_menu_items_free(items);
	static const mui_menu_items_t zero = {0};
	*items = zero;

	for (int i = 0; i < 7; i++) {
		static char static_label[7][64];
		char * label = static_label[i];
		label[0] = 0;
		int slot = i + 1;

		switch (ui->config.slot[i].driver) {
			case MII_SLOT_DRIVER_SSC:
				sprintf(label, "%d: Super Serial…", slot);
				break;
			case MII_SLOT_DRIVER_SMARTPORT:
				sprintf(label, "%d: SmartPort…", slot);
				break;
			case MII_SLOT_DRIVER_DISK2:
				sprintf(label, "%d: Disk ][…", slot);
				break;
			case MII_SLOT_DRIVER_ROM1MB:
				sprintf(label, "%d: ROM 1MB…", slot);
				break;
			default:
				break;
		}
		if (label[0]) {
			mui_menu_items_push(items, (mui_menu_item_t){
				.title = label,
				// Use base enum + index for slot config UIDs
				.uid = FCC_INDEXED(MII_MENU_SLOT_CONF_BASE, i),
			});
		}
	}
	int start = items->count ? 1 : 0;
	for (int i = start; m_file_menu[i].title; i++) {
		mui_menu_items_push(items, m_file_menu[i]);
	}
	// array is NULL terminated
	mui_menu_items_push(items, (mui_menu_item_t){});
}

void
mii_mui_menus_init(
	mii_mui_t * ui)
{
//	printf("%s\n", __func__);
	mui_window_t * mbar = mui_menubar_new(&ui->mui);
	mui_window_set_action(mbar, mii_menubar_action, ui);

	// Use enums for menu UIDs and the correct apple menu array name
	mui_menubar_add_menu(mbar, MII_MENU_APPLE, m_apple_menu, 2);
	mui_menubar_add_simple(mbar, "File",
								MII_MENU_FILE,
								m_file_menu);
	mui_menubar_add_simple(mbar, "Machine",
								MII_MENU_MACHINE,
								m_machine_menu);
	mui_menubar_add_simple(mbar, "Video",
								MII_MENU_VIDEO,
								m_video_menu);
	mui_menubar_add_simple(mbar, "CPU",
								MII_MENU_CPU,
								m_cpu_menu);
}
