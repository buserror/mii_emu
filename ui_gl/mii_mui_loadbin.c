/*
 * mui_mui_loadbin.c
 *
 * Copyright (C) 2023 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <libgen.h>
#include "mui.h"

#include "mii_mui_settings.h"
#include "mii_mui_utils.h"

enum {
	MII_LBIN_WINDOW_ID 		= FCC('l','b','i','n'),
	MII_LBIN_SAVE 			= FCC('s','a','v','e'),
	MII_LBIN_CANCEL 		= FCC('c','a','n','c'),
	MII_LBIN_SELECT 		= FCC('s','e','l','e'),
	MII_LBIN_AUTO_RELOAD 	= FCC('a','u','t','o'),
	MII_LBIN_SET_PC			= FCC('r','e','s','t'),

	MII_LBIN_ADDR_0300		= FCC('a','d','d','0'),
	MII_LBIN_ADDR_0800		= FCC('a','d','d','1'),
	MII_LBIN_ADDR_2000		= FCC('a','d','d','2'),
	MII_LBIN_ADDR_OTHER		= FCC('a','d','d','3'),
	MII_LBIN_ADDR_EDIT		= FCC('a','d','d','r'),
};

typedef struct mii_mui_loadbin_t {
	mui_window_t			win;
	mii_mui_file_select_t	file;
	mui_control_t *			load;
	mii_loadbin_conf_t *	dst, config;
} mii_mui_loadbin_t;

static int
_mii_loadbin_stdfile_cb(
		mui_window_t *	w,
		void * 			cb_param, // mii_mui_loadbin_t
		uint32_t 		what,
		void * 			param)	// not used
{
	mii_mui_loadbin_t * m = cb_param;
	switch (what) {
		case MUI_STDF_ACTION_SELECT: {
			char *path = mui_stdfile_get_selected_path(w);
			printf("%s select %s\n", __func__, path);
			if (m->file.fname)
				mui_control_set_state(m->file.fname, MUI_CONTROL_STATE_NORMAL);
			strncpy(m->config.path, path, sizeof(m->config.path) - 1);
			char *dup = strdup(path);
			if (m->file.fname)
				mui_control_set_title(m->file.fname, basename(dup));
			free(dup);
			if (m->file.icon)
				mui_control_set_state(m->file.icon, MUI_CONTROL_STATE_NORMAL);
			if (m->load)
				mui_control_set_state(m->load, MUI_CONTROL_STATE_NORMAL);
			mui_window_dispose(w);
		}	break;
		case MUI_STDF_ACTION_CANCEL:
			printf("%s cancel\n", __func__);
			mui_window_dispose(w);
			break;
	}
	return 0;
}

static int
_mii_loadbin_action_cb(
		mui_control_t * c,
		void * 			cb_param, // mii_mui_loadbin_t
		uint32_t 		what,
		void * 			param)	// not used
{
	printf("%s %4.4s\n", __func__, (char*)&what);
	mii_mui_loadbin_t * m = cb_param;
	uint32_t uid = mui_control_get_uid(c);

	switch (what) {
		case MUI_CONTROL_ACTION_SELECT:
			printf("%s control %4.4s\n", __func__, (char*)&uid);
			switch (uid) {
				case MII_LBIN_SAVE: {
					// save the config
					printf("%s save\n", __func__);
					if (m->dst)
						*m->dst = m->config;
					mui_window_action(&m->win, MII_MUI_LOADBIN_SAVE, m->dst);
					mui_window_dispose(&m->win);
				}	break;
				case MII_LBIN_CANCEL: {
					// cancel the config
					printf("%s cancel\n", __func__);
					mui_window_dispose(&m->win);
				}	break;
				case MII_LBIN_SELECT: {
					// select a file
					printf("%s select\n", __func__);
					mui_window_t * w = mui_stdfile_get(m->win.ui,
						C2_PT(0, 0),
						"Select a .bin file to run",
						"\\.(bin|rom)$",
						getenv("HOME"),
						MUI_STDF_FLAG_REGEXP);
					mui_window_set_action(w, _mii_loadbin_stdfile_cb, m);
				}	break;
				case MII_LBIN_AUTO_RELOAD: {
					// toggle auto reload
					m->config.auto_reload = !!mui_control_get_value(c);
					printf("%s auto reload %d\n", __func__, m->config.auto_reload);
				}	break;
				case MII_LBIN_SET_PC: {
					// toggle set PC
					m->config.set_pc = !!mui_control_get_value(c);
					printf("%s set PC %d\n", __func__, m->config.set_pc);
				}	break;
				case MII_LBIN_ADDR_0300:
				case MII_LBIN_ADDR_0800:
				case MII_LBIN_ADDR_2000:
				case MII_LBIN_ADDR_OTHER: {
					mui_control_t * edit = mui_control_get_by_id(&m->win,
											MII_LBIN_ADDR_EDIT);
					mui_control_set_state(edit, uid == MII_LBIN_ADDR_OTHER ?
									MUI_CONTROL_STATE_NORMAL : MUI_CONTROL_STATE_DISABLED);
					if (uid == MII_LBIN_ADDR_OTHER) {
						char buf[16];
						mui_textedit_get_text(edit, buf, sizeof(buf));
						m->config.addr = strtol(buf, NULL, 16);
					} else {
						int idx = FCC_INDEX(uid);
						static const uint16_t addrs[] = { 0x0300, 0x0800, 0x2000 };
						m->config.addr = addrs[idx];
					}
					printf("%s load addr $%04x\n", __func__, m->config.addr);
				}	break;
			}
			break;
		case MUI_CONTROL_ACTION_VALUE_CHANGED:
			if (uid == MII_LBIN_ADDR_EDIT) {
				char buf[16];
				mui_textedit_get_text(c, buf, sizeof(buf));
				m->config.addr = strtol(buf, NULL, 16);
				printf("%s load addr changed to $%04x\n", __func__, m->config.addr);
			}
			break;
	}
	return 0;
}

struct mui_window_t *
mii_mui_load_binary(
		struct mui_t *mui,
		mii_loadbin_conf_t *config)
{
	mui_t *ui = mui;

	mui_window_t *w = mui_window_get_by_id(mui, MII_LBIN_WINDOW_ID);
	if (w) {
		mui_window_select(w);
		return w;
	}

	w = mui_dialog_load(mui, "load_binary",
			MUI_WINDOW_LAYER_NORMAL, sizeof(mii_mui_loadbin_t));
	if (!w) {
		printf("%s: failed to load load_binary dialog from resources\n",
				__func__);
		return NULL;
	}
	mii_mui_loadbin_t *m = (mii_mui_loadbin_t*)w;
	printf("%s: load_binary loaded from resources\n", __func__);
	mui_window_set_id(w, MII_LBIN_WINDOW_ID);
	// Center it
	c2_rect_t wpos = w->frame;
	c2_coord_t width = c2_rect_width(&wpos);
	c2_coord_t height = c2_rect_height(&wpos);
	wpos.l = (ui->screen_size.x / 2) - (width / 2);
	wpos.t = (ui->screen_size.y * 0.4) - (height / 2);
	wpos.r = wpos.l + width;
	wpos.b = wpos.t + height;
	mui_window_set_frame(w, wpos);

	m->load = mui_control_get_by_id(w, MII_LBIN_SAVE);
	m->file.button = mui_control_get_by_id(w, MII_LBIN_SELECT);
	m->file.fname = mui_control_get_by_id(w, FCC('f','n','a','m'));
	m->file.icon = mui_control_get_by_id(w, FCC('i','c','o','n'));

	mui_control_t * c = mui_controls_first(&w->controls, MUI_CONTROLS_ALL);
	for (; c; c = mui_controls_next(c, MUI_CONTROLS_ALL)) {
		if (mui_control_get_uid(c) == 0)
			continue;
		mui_control_set_action(c, _mii_loadbin_action_cb, m);
	}
	m->dst = config;
	m->config = *config;

	if (m->config.path[0]) {
		char *path = m->config.path;
		if (m->file.fname)
			mui_control_set_state(m->file.fname, MUI_CONTROL_STATE_NORMAL);
		char *dup = strdup(path);
		if (m->file.fname)
			mui_control_set_title(m->file.fname, basename(dup));
		free(dup);
		if (m->file.icon)
			mui_control_set_state(m->file.icon, MUI_CONTROL_STATE_NORMAL);
		if (m->load)
			mui_control_set_state(m->load, MUI_CONTROL_STATE_NORMAL);
	} else {
		m->config.path[0] = 0;
		if (m->load)
			mui_control_set_state(m->load, MUI_CONTROL_STATE_DISABLED);
	}
	int idx = 3;
	if (m->config.addr == 0x0300)
		idx = 0;
	else if (m->config.addr == 0x0800)
		idx = 1;
	else if (m->config.addr == 0x2000)
		idx = 2;

	mui_control_set_value(
			mui_control_get_by_id(w,
						FCC_INDEXED(MII_LBIN_ADDR_0300, idx)), 1);
	mui_control_t * edit = mui_control_get_by_id(w, MII_LBIN_ADDR_EDIT);
	if (idx == 3) {
		char buf[16];
		snprintf(buf, sizeof(buf), "%04X", m->config.addr);
		mui_textedit_set_text(edit, buf);
		mui_control_set_state(edit, MUI_CONTROL_STATE_NORMAL);
	} else {
		mui_control_set_state(edit, MUI_CONTROL_STATE_DISABLED);
	}
	// now check the auto reload
	mui_control_set_value(
			mui_control_get_by_id(w, MII_LBIN_AUTO_RELOAD),
			m->config.auto_reload);
	// now check the set PC
	mui_control_set_value(
			mui_control_get_by_id(w, MII_LBIN_SET_PC),
			m->config.set_pc);
	mui_window_show(w);
	return w;
}