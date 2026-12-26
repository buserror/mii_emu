/*
 * mui_mui_1mb.c
 *
 * Copyright (C) 2023 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <libgen.h>
#include <sys/stat.h>

#include "mui.h"
#include "mii_mui_settings.h"

enum {
	MII_1MB_WINDOW_ID 		= FCC('1','m','b','c'),
	MII_1MB_SAVE 			= FCC('s','a','v','e'),
	MII_1MB_CANCEL 			= FCC('c','a','n','c'),
	MII_1MB_SELECT 			= FCC('s','e','l','e'),
	MII_1MB_USE_FILE 		= FCC('r','o','m','0'),
	MII_1MB_USE_BIN 		= FCC('r','o','m','1'),
};

typedef struct mii_mui_1mb_t {
	mui_window_t			win;
	mui_control_t * 		load, *icon, *fname;
	mui_control_t * 		r0, *r1;

	mii_1mb_conf_t * 		dst;
	mii_1mb_conf_t 			config;
} mii_mui_1mb_t;

// TODO: Dedup that with mii_mui_2dsk.c
void
_size_string(
		size_t s,
		char *out,
		int out_size,
		uint16_t flags);

static int
_mii_check_1mb_file(
		struct mui_t *mui,
		const char * path)
{
	struct stat st;
	if (stat(path, &st) < 0) {
		char *msg;
		asprintf(&msg, "'%s': %s", path, strerror(errno));
		mui_alert(mui, C2_PT(0,0),
					"Could not find file",
					msg, MUI_ALERT_FLAG_OK);
		free(msg);
		return -1;
	}
	if (st.st_size != 1024*1024) {
		char stt[64];
		long delta = 1024*1024 - st.st_size;
		_size_string(delta < 0 ? -delta : delta, stt, sizeof(stt)-2, 1);
		strcat(stt + strlen(stt), "B");
		char *msg;
		asprintf(&msg, "File '%s' is the wrong size, %s too %s.",
					basename((char*)path),
					stt, delta < 0 ? "big" : "small");
		mui_alert(mui, C2_PT(0,0),
					"Invalid file",
					msg, MUI_ALERT_FLAG_OK);
		free(msg);
		return -1;
	}
	FILE * f = fopen(path, "rb");
	if (!f) {
		char *msg;
		asprintf(&msg, "Could not open '%s' for reading: %s",
					path, strerror(errno));
		mui_alert(mui, C2_PT(0,0),
					"Failed to open!",
					msg, MUI_ALERT_FLAG_OK);
		free(msg);
		return -1;
	}
	uint8_t buf[4];
	if (fseek(f, 512, SEEK_SET) < 0) {
		fclose(f);
		return -1;
	}
	if (fread(buf, 1, 4, f) != 4) {
		fclose(f);
		return -1;
	}
	fclose(f);
//	printf("%s %02x %02x %02x %02x\n", __func__, buf[0], buf[1], buf[2], buf[3]);
	if (buf[0] != 0x20 || buf[1] != 0x58 || buf[2] != 0xfc || buf[3] != 0xa0) {
		char *msg;
		asprintf(&msg, "WARNING: '%s' Lacks the 'bootloader' in block #1, "
					"this will likely not boot properly.", path);
		mui_alert(mui, C2_PT(0,0),
					"No bootloader found",
					msg, MUI_ALERT_FLAG_OK);
		free(msg);
		return 0;
	}
	return 1;
}

static int
_mii_1mb_stdfile_cb(
		mui_window_t *	w,
		void * 			cb_param, // mii_mui_1mb_t
		uint32_t 		what,
		void * 			param)	// not used
{
	mii_mui_1mb_t * m = cb_param;
	switch (what) {
		case MUI_STDF_ACTION_SELECT: {
			char * path = mui_stdfile_get_selected_path(w);
		//	printf("%s select %s\n", __func__, path);
			if (_mii_check_1mb_file(w->ui, path) < 0) {
				if (m->fname) mui_control_set_title(m->fname, "Click \"Select\" to pick a file");
				if (m->fname) mui_control_set_state(m->fname, MUI_CONTROL_STATE_DISABLED);
				if (m->icon) mui_control_set_state(m->icon, MUI_CONTROL_STATE_DISABLED);
				if (m->load) mui_control_set_state(m->load, MUI_CONTROL_STATE_DISABLED);
				break;
			}
			strncpy(m->config.drive.disk, path, sizeof(m->config.drive.disk)-1);
			if (m->fname) mui_control_set_state(m->fname, MUI_CONTROL_STATE_NORMAL);
			char *dup = strdup(path);
			if (m->fname) mui_control_set_title(m->fname, basename(dup));
			free(dup);
			if (m->icon) mui_control_set_state(m->icon, MUI_CONTROL_STATE_NORMAL);
			if (m->load) mui_control_set_state(m->load, MUI_CONTROL_STATE_NORMAL);
			if (m->r0) mui_control_set_value(m->r0, 1);
			if (m->r1) mui_control_set_value(m->r1, 0);
			m->config.use_default = 0;
			mui_window_dispose(w);
		}	break;
		case MUI_STDF_ACTION_CANCEL:
		//	printf("%s cancel\n", __func__);
			mui_window_dispose(w);
			break;
	}
	return 0;
}

static int
_mii_1mb_action_cb(
		mui_control_t * c,
		void * 			cb_param, // mii_mui_1mb_t
		uint32_t 		what,
		void * 			param)	// not used
{
//	printf("%s %4.4s\n", __func__, (char*)&what);
	mii_mui_1mb_t * m = cb_param;
	uint32_t uid = mui_control_get_uid(c);

	switch (what) {
		case MUI_CONTROL_ACTION_SELECT:
		//	printf("%s control %4.4s\n", __func__, (char*)&uid);
			switch (uid) {
				case MII_1MB_SAVE: {
					// save the config
			//		printf("%s save\n", __func__);
					if (m->dst)
						*m->dst = m->config;
					mui_window_action(&m->win, MII_MUI_1MB_SAVE, m->dst);
					mui_window_dispose(&m->win);
				}	break;
				case MII_1MB_CANCEL: {
					// cancel the config
			//		printf("%s cancel\n", __func__);
					mui_window_dispose(&m->win);
				}	break;
				case MII_1MB_SELECT: {
					// select a file
			//		printf("%s select\n", __func__);
					mui_window_t * w = mui_stdfile_get(m->win.ui,
						C2_PT(0, 0),
						"Select a file (Exactly 1MB in size)",
						"\\.(po|hdv|bin|rom)$",
						getenv("HOME"),
						MUI_STDF_FLAG_REGEXP);
					mui_window_set_action(w, _mii_1mb_stdfile_cb, m);
				}	break;
				case MII_1MB_USE_BIN:
					if (m->load) mui_control_set_state(m->load, MUI_CONTROL_STATE_NORMAL);
					m->config.use_default = 1;
					break;
				case MII_1MB_USE_FILE: {
					m->config.use_default = 1;
					if (m->config.drive.disk[0] == 0) {
						if (m->load) mui_control_set_state(m->load, MUI_CONTROL_STATE_DISABLED);
					} else {
						m->config.use_default = 0;
						if (m->load) mui_control_set_state(m->load, MUI_CONTROL_STATE_NORMAL);
					}
				}	break;
			}
			break;
	}
	return 0;
}

struct mui_window_t *
mii_mui_load_1mbrom(
		struct mui_t *mui,
		mii_1mb_conf_t *config)
{
	mui_t *ui = mui;

	mui_window_t *w = mui_window_get_by_id(mui, MII_1MB_WINDOW_ID);
	if (w) {
		mui_window_select(w);
		return w;
	}

	w = mui_dialog_load(mui, "edit_rom_card", MUI_WINDOW_LAYER_MODAL, sizeof(mii_mui_1mb_t));
	if (!w) {
		printf("%s: failed to load edit_rom_card dialog from resources\n", __func__);
		return NULL;
	}
	mii_mui_1mb_t *m = (mii_mui_1mb_t*)w;
	printf("%s: edit_rom_card loaded from resources\n", __func__);
	mui_window_set_id(w, MII_1MB_WINDOW_ID);
	// Center it
	c2_rect_t wpos = w->frame;
	c2_coord_t width = c2_rect_width(&wpos);
	c2_coord_t height = c2_rect_height(&wpos);
	wpos.l = (ui->screen_size.x / 2) - (width / 2);
	wpos.t = (ui->screen_size.y * 0.4) - (height / 2);
	wpos.r = wpos.l + width;
	wpos.b = wpos.t + height;
	mui_window_set_frame(w, wpos);

	m->load = mui_control_get_by_id(w, MII_1MB_SAVE);
	m->r0 = mui_control_get_by_id(w, MII_1MB_USE_FILE);
	m->r1 = mui_control_get_by_id(w, MII_1MB_USE_BIN);
	m->fname = mui_control_get_by_id(w, FCC('f','n','a','m'));
	m->icon = mui_control_get_by_id(w, FCC('i','c','o','n'));

	mui_control_t * c = mui_controls_first(&w->controls, MUI_CONTROLS_ALL);
	for (; c; c = mui_controls_next(c, MUI_CONTROLS_ALL)) {
		if (mui_control_get_uid(c) == 0)
			continue;
		mui_control_set_action(c, _mii_1mb_action_cb, m);
	}
	m->config = *config;
	if (m->config.drive.disk[0] &&
				_mii_check_1mb_file(mui, m->config.drive.disk) >= 0) {
		char * path = m->config.drive.disk;
		if (m->fname) mui_control_set_state(m->fname, MUI_CONTROL_STATE_NORMAL);
		char *dup = strdup(path);
		if (m->fname) mui_control_set_title(m->fname, basename(dup));
		free(dup);
		if (m->icon) mui_control_set_state(m->icon, MUI_CONTROL_STATE_NORMAL);
		if (m->load) mui_control_set_state(m->load, MUI_CONTROL_STATE_NORMAL);
	} else {
		m->config.drive.disk[0] = 0;
		if (m->load) mui_control_set_state(m->load, MUI_CONTROL_STATE_NORMAL);
	}
	mui_window_show(w);
	return w;
}