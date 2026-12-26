/*
 * mii_mui_joystick.c
 *
 * Copyright (C) 2023 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <linux/joystick.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __GNUC__
#pragma GCC diagnostic ignored "-Wformat-truncation"
#endif

#include <sys/inotify.h>
#include <unistd.h>

#include "cg.h"
#include "mii_mui_settings.h"
#include "mii_mui_utils.h"
#include "mui.h"

enum {
	MII_JOYSTICK_WINDOW_ID = FCC('j', 'o', 'y', 'c'),
	MII_JOY_SAVE = FCC('s', 'a', 'v', 'e'),
	MII_JOY_CANCEL = FCC('c', 'a', 'n', 'c'),
	MII_JOY_DEVICE = FCC('d', 'e', 'v', 'p'),
	MII_JOY_AXIS_X = FCC('a', 'x', 'i', 'x'),
	MII_JOY_AXIS_Y = FCC('a', 'x', 'i', 'y'),
	MII_JOY_BUT0 = FCC('b', 'u', 't', '0'),
	MII_JOY_BUT1 = FCC('b', 'u', 't', '1'),
	MII_JOY_PROJ = FCC('p', 'r', 'o', 'j'),
	MII_JOY_PLAC = FCC('p', 'l', 'a', 'c'),
};

#define MAX_JS_DEVICES 8

typedef struct {
	char	path[MII_PATH_SIZE_MAX];
	char	name[128];
	uint8_t axes;
	uint8_t buttons;
} js_device_info_t;

typedef struct mii_mui_joystick_t {
	mui_window_t		 win;
	mii_joystick_conf_t *dst, config;

	mui_control_t		*device_pop;
	mui_control_t		*axis_x_pop;
	mui_control_t		*axis_y_pop;
	mui_control_t		*but0_pop;
	mui_control_t		*but1_pop;
	mui_control_t		*reproject_check;
	mui_control_t		*visualizer;

	pthread_t			 test_thread;
	int					 terminate;
	int					 wake_pipe[2];

	struct {
		pthread_mutex_t	 mutex;
		int				 axes[2]; // -127 to 127
		bool			 buttons[2];

		short			 cur_axes[16];
		bool			 cur_buttons[32];

		bool			 ui_needs_update;
		js_device_info_t devices[MAX_JS_DEVICES];
		int				 device_count;

		char			 opened_device[MII_PATH_SIZE_MAX];
		char			 opened_name[128];
		uint8_t			 opened_axes_count;
		uint8_t			 opened_buttons_count;
	} state;

	char *device_paths[16];
	int	  device_paths_count;
} mii_mui_joystick_t;

static void
_scan_devices( //
	mii_mui_joystick_t *m)
{
	DIR *dir = opendir("/dev/input");
	if (!dir)
		return;

	js_device_info_t devs[MAX_JS_DEVICES];
	int				 count = 0;

	struct dirent	*de;
	while ((de = readdir(dir))) {
		if (strncmp(de->d_name, "js", 2) == 0) {
			char path[MII_PATH_SIZE_MAX];
			snprintf(path, sizeof(path), "/dev/input/%s", de->d_name);
			int tfd = open(path, O_RDONLY | O_NONBLOCK);
			if (tfd >= 0) {
				devs[count].axes = 0;
				devs[count].buttons = 0;
				strcpy(devs[count].name, "Unknown");
				ioctl(tfd, JSIOCGAXES, &devs[count].axes);
				ioctl(tfd, JSIOCGBUTTONS, &devs[count].buttons);
				ioctl(tfd, JSIOCGNAME(sizeof(devs[count].name)), devs[count].name);
				strcpy(devs[count].path, path);
				close(tfd);
				count++;
				if (count >= MAX_JS_DEVICES)
					break;
			} else {
				printf("Joystick UI: Found %s but could not open: %s\n", path, strerror(errno));
			}
		}
	}

	closedir(dir);

	pthread_mutex_lock(&m->state.mutex);
	m->state.device_count = count;
	memcpy(m->state.devices, devs, count * sizeof(js_device_info_t));

	if (m->config.device[0] == 0 && count > 0) {
		strcpy(m->config.device, devs[0].path);
		m->config.axes[0] = 0;
		m->config.axes[1] = 1;
		m->config.buttons[0] = 0;
		m->config.buttons[1] = 1;
		printf(
			"Joystick UI: Auto-connected to %s (%s)\n", devs[0].path, devs[0].name);
	}
	m->state.ui_needs_update = true;
	pthread_mutex_unlock(&m->state.mutex);
	mui_window_inval(&m->win, NULL);
}

static void
_mui_joystick_update_test_state( //
	mii_mui_joystick_t *m,
	int					axes_map[2],
	int					buttons_map[2],
	bool				reproject)
{
	float reprojected[2];
	reprojected[0] = m->state.cur_axes[axes_map[0]] / 256.0f;
	reprojected[1] = m->state.cur_axes[axes_map[1]] / 256.0f;

	if (reproject) {
		float x = reprojected[0] / 128.0f;
		float y = reprojected[1] / 128.0f;
		reprojected[0] = reprojected[0] + (fabs(reprojected[1]) * x);
		reprojected[1] = reprojected[1] + (fabs(reprojected[0]) * y);
	}

	pthread_mutex_lock(&m->state.mutex);
	for (int i = 0; i < 2; i++) {
		int v = (int)reprojected[i];
		if (v > 127)
			v = 127;
		else if (v < -127)
			v = -127;
		m->state.axes[i] = v;
		m->state.buttons[i] = m->state.cur_buttons[buttons_map[i]];
	}
	pthread_mutex_unlock(&m->state.mutex);
}

static void *
_mui_joystick_tester_thread(void *arg)
{
	mii_mui_joystick_t *m = arg;

	int					inotify_fd = inotify_init1(IN_NONBLOCK);
	if (inotify_fd >= 0) {
		inotify_add_watch(inotify_fd, "/dev/input", IN_CREATE | IN_DELETE);
	}

	_scan_devices(m);

	int fd = -1;

	while (!m->terminate) {
		char target_device[MII_PATH_SIZE_MAX];
		int	 axes_map[2], buttons_map[2];
		bool reproject;

		pthread_mutex_lock(&m->state.mutex);
		strcpy(target_device, m->config.device);
		axes_map[0] = m->config.axes[0];
		axes_map[1] = m->config.axes[1];
		buttons_map[0] = m->config.buttons[0];
		buttons_map[1] = m->config.buttons[1];
		reproject = m->config.reproject;
		pthread_mutex_unlock(&m->state.mutex);

		if (target_device[0])
			printf("Joystick UI: thread loop: device=%s, reproject=%d\n",
				   target_device,
				   reproject);

		if (fd >= 0 && strcmp(target_device, m->state.opened_device) != 0) {
			close(fd);
			fd = -1;
			pthread_mutex_lock(&m->state.mutex);
			m->state.opened_device[0] = 0;
			m->state.opened_axes_count = 0;
			m->state.opened_buttons_count = 0;
			m->state.ui_needs_update = true;
			pthread_mutex_unlock(&m->state.mutex);
			mui_window_inval(&m->win, NULL);
		}

		if (fd < 0 && target_device[0] != 0) {
			fd = open(target_device, O_RDONLY | O_NONBLOCK);
			if (fd >= 0) {
				uint8_t axes_count = 0, buttons_count = 0;
				char	name[128] = "Unknown";
				ioctl(fd, JSIOCGAXES, &axes_count);
				ioctl(fd, JSIOCGBUTTONS, &buttons_count);
				ioctl(fd, JSIOCGNAME(sizeof(name)), name);
				printf("Joystick UI: Opened '%s' (%d axes, %d buttons)\n",
					   name,
					   axes_count,
					   buttons_count);

				pthread_mutex_lock(&m->state.mutex);
				strcpy(m->state.opened_device, target_device);
				strcpy(m->state.opened_name, name);
				m->state.opened_axes_count = axes_count;
				m->state.opened_buttons_count = buttons_count;
				m->state.ui_needs_update = true;
				pthread_mutex_unlock(&m->state.mutex);
				mui_window_inval(&m->win, NULL);
			} else {
				usleep(200000);
			}
		}

		// Update state once even if no new events, to pick up mapping changes
		_mui_joystick_update_test_state(m, axes_map, buttons_map, reproject);
		mui_window_inval(&m->win, NULL);

		while (!m->terminate) {
			struct js_event event;
			fd_set			fds;
			FD_ZERO(&fds);
			if (fd >= 0)
				FD_SET(fd, &fds);
			FD_SET(m->wake_pipe[0], &fds);
			if (inotify_fd >= 0)
				FD_SET(inotify_fd, &fds);

			int max_fd = m->wake_pipe[0];
			if (fd > max_fd)
				max_fd = fd;
			if (inotify_fd > max_fd)
				max_fd = inotify_fd;

			struct timeval tv = {.tv_sec = 0, .tv_usec = 200000};
			int			   rv = select(max_fd + 1, &fds, NULL, NULL, &tv);

			if (rv < 0 && errno != EINTR)
				break;
			if (m->terminate)
				break;

			if (rv > 0 && FD_ISSET(m->wake_pipe[0], &fds)) {
				char buf[16];
				while (read(m->wake_pipe[0], buf, sizeof(buf)) > 0)
					;
				break;
			}

			if (rv > 0 && inotify_fd >= 0 && FD_ISSET(inotify_fd, &fds)) {
				char buf[4096]
					__attribute__((aligned(__alignof__(struct inotify_event))));
				while (read(inotify_fd, buf, sizeof(buf)) > 0)
					;
				printf("Joystick UI: Device change detected, rescanning...\n");
				usleep(100000);
				_scan_devices(m);
				break;
			}

			if (rv > 0 && fd >= 0 && FD_ISSET(fd, &fds)) {
				int rd = read(fd, &event, sizeof(event));
				if (rd <= 0) {
					if (errno == ENODEV) {
						printf("Joystick UI: Device unplugged\n");
						close(fd);
						fd = -1;
						pthread_mutex_lock(&m->state.mutex);
						m->config.device[0] = 0;
						m->state.opened_device[0] = 0;
						m->state.ui_needs_update = true;
						pthread_mutex_unlock(&m->state.mutex);
						mui_window_inval(&m->win, NULL);
					}
					break;
				}
				if (event.type & JS_EVENT_AXIS) {
					if (event.number < 16)
						m->state.cur_axes[event.number] = event.value;
				} else if (event.type & JS_EVENT_BUTTON) {
					if (event.number < 32)
						m->state.cur_buttons[event.number] = !!event.value;
				}
				_mui_joystick_update_test_state(
					m, axes_map, buttons_map, reproject);
				mui_window_inval(&m->win, NULL);
			}
		}
	}
	if (fd >= 0)
		close(fd);
	if (inotify_fd >= 0)
		close(inotify_fd);
	return NULL;
}

static void
_cg_set_source_mui_color(struct cg_ctx_t *cg, mui_color_t c)
{
	cg_set_source_rgba(cg, c.r / 255.0, c.g / 255.0, c.b / 255.0, c.a / 255.0);
}

static void
_mii_joystick_dispose_items( //
	mui_menu_items_t *mi)
{
	if (!mi)
		return;
	for (int i = 0; i < (int)mi->count; i++) {
		if (mi->e[i].title) {
			free(mi->e[i].title);
			mi->e[i].title = NULL;
		}
	}
}

static void
_mii_joystick_rebuild_ui( //
	mii_mui_joystick_t *m)
{
	pthread_mutex_lock(&m->state.mutex);
	js_device_info_t devs[MAX_JS_DEVICES];
	int				 dev_count = m->state.device_count;
	memcpy(devs, m->state.devices, dev_count * sizeof(js_device_info_t));

	char opened_device[MII_PATH_SIZE_MAX];
	if (m->state.opened_device[0])
		strcpy(opened_device, m->state.opened_device);
	else
		strcpy(opened_device, m->config.device);

	uint8_t axes_count = m->state.opened_axes_count;
	uint8_t buttons_count = m->state.opened_buttons_count;
	int		axis_map[2] = {(int)m->config.axes[0], (int)m->config.axes[1]};
	int		button_map[2] = {(int)m->config.buttons[0], (int)m->config.buttons[1]};
	pthread_mutex_unlock(&m->state.mutex);

	// Rebuild Device Popup
	mui_menu_items_t *items = mui_popupmenu_get_items(m->device_pop);
	if (items) {
		_mii_joystick_dispose_items(items);
		mui_menu_items_clear(items);

		for (int i = 0; i < m->device_paths_count; i++)
			free(m->device_paths[i]);
		m->device_paths_count = 0;

		if (dev_count == 0) {
			mui_menu_item_t none = {.title = strdup("None")};
			mui_menu_items_push(items, none);
		} else {
			for (int i = 0; i < dev_count; i++) {
				char temp_path[MII_PATH_SIZE_MAX];
				strcpy(temp_path, devs[i].path);
				char title[256];
				snprintf(title,
						 sizeof(title),
						 "%s: %s",
						 basename(temp_path),
						 devs[i].name);
				mui_menu_item_t it = {.title = strdup(title)};
				m->device_paths[m->device_paths_count++] = strdup(devs[i].path);
				mui_menu_items_push(items, it);
			}
		}
		mui_menu_items_push(items, (mui_menu_item_t){});

		int sel = 0;
		if (dev_count > 0 && opened_device[0] != 0) {
			for (int i = 0; i < dev_count; i++) {
				if (strcmp(devs[i].path, opened_device) == 0) {
					sel = i;
					break;
				}
			}
		}
		mui_popupmenu_prepare(m->device_pop);
		mui_control_set_value(m->device_pop, sel);
	}

	// Rebuild Axes / Buttons Popups
	if (axes_count == 0)
		axes_count = 8;
	if (buttons_count == 0)
		buttons_count = 16;

	mui_control_t *pops[4] = {
		m->axis_x_pop, m->axis_y_pop, m->but0_pop, m->but1_pop};
	int counts[4] = {axes_count, axes_count, buttons_count, buttons_count};
	int current_vals[4] = {axis_map[0], axis_map[1], button_map[0], button_map[1]};

	for (int p = 0; p < 4; p++) {
		mui_menu_items_t *mi = mui_popupmenu_get_items(pops[p]);
		if (mi) {
			_mii_joystick_dispose_items(mi);
			mui_menu_items_clear(mi);
			for (int i = 0; i < counts[p]; i++) {
				char *t;
				asprintf(&t, "%d", i);
				mui_menu_item_t it = {.title = t};
				mui_menu_items_push(mi, it);
			}
			mui_menu_items_push(mi, (mui_menu_item_t){});

			int val = current_vals[p];
			if (val >= counts[p]) {
				val = counts[p] - 1;
				if (val < 0)
					val = 0;
			}
			mui_popupmenu_prepare(pops[p]);
			mui_control_set_value(pops[p], val);
		}
	}
	mui_control_set_value(m->reproject_check, m->config.reproject);
}

static bool
mui_cdef_joystick_view( //
	mui_control_t *c,
	uint8_t		   what,
	void		  *param)
{
	if (what != MUI_CDEF_DRAW)
		return false;

	mii_mui_joystick_t *m = (mii_mui_joystick_t *)c->win;
	bool				needs_update = false;
	pthread_mutex_lock(&m->state.mutex);
	needs_update = m->state.ui_needs_update;
	m->state.ui_needs_update = false;
	pthread_mutex_unlock(&m->state.mutex);

	if (needs_update) {
		_mii_joystick_rebuild_ui(m);
	}

	mui_drawable_t	*dr = param;
	struct cg_ctx_t *cg = mui_drawable_get_cg(dr);
	c2_rect_t		 f = c->frame;
	c2_rect_offset(&f, c->win->content.l, c->win->content.t);

	// Draw base
	cg_set_line_width(cg, 2);
	_cg_set_source_mui_color(cg, MUI_COLOR(0x404040ff));
	cg_rectangle(cg, f.l, f.t, c2_rect_width(&f), c2_rect_height(&f));
	cg_stroke(cg);

	pthread_mutex_lock(&m->state.mutex);
	int	 jx = m->state.axes[0];
	int	 jy = m->state.axes[1];
	bool b0 = m->state.buttons[0];
	bool b1 = m->state.buttons[1];
	pthread_mutex_unlock(&m->state.mutex);

	// Map -127..127 to frame
	float px = f.l + (jx + 127) * c2_rect_width(&f) / 254.0f;
	float py = f.t + (jy + 127) * c2_rect_height(&f) / 254.0f;

	// Crosshair
	cg_set_line_width(cg, 1);
	_cg_set_source_mui_color(cg, MUI_COLOR(0x808080ff));
	cg_move_to(cg, f.l, py);
	cg_line_to(cg, f.r, py);
	cg_move_to(cg, px, f.t);
	cg_line_to(cg, px, f.b);
	cg_stroke(cg);

	// Stick
	_cg_set_source_mui_color(cg, MUI_COLOR(0xff0000ff));
	cg_circle(cg, px, py, 5);
	cg_fill(cg);

	// Buttons (vaguely apple 2 style)
	float	  bw = 20, bh = 20;
	c2_rect_t br[2] = {C2_RECT_WH(f.l + 5, f.t + bh + 15, bw, bh),
					   C2_RECT_WH(f.l + bw + 15, f.t + 5, bw, bh)};
	bool	  bs[2] = {b0, b1};
	for (int i = 0; i < 2; i++) {
		_cg_set_source_mui_color(
			cg, bs[i] ? MUI_COLOR(0x0080ff7f) : MUI_COLOR(0x0030f01f));
		cg_rectangle(cg, br[i].l, br[i].t, bw, bh);
		cg_fill(cg);
		_cg_set_source_mui_color(cg, MUI_COLOR(0x000000ff));
		cg_rectangle(cg, br[i].l, br[i].t, bw, bh);
		cg_stroke(cg);
	}
	return true;
}

static void
_mii_joystick_update_config_from_ui( //
	mii_mui_joystick_t *m)
{
	pthread_mutex_lock(&m->state.mutex);
	int idx = mui_control_get_value(m->device_pop);
	if (idx >= 0 && idx < m->device_paths_count)
		strcpy(m->config.device, m->device_paths[idx]);
	else
		m->config.device[0] = 0;

	m->config.axes[0] = mui_control_get_value(m->axis_x_pop);
	m->config.axes[1] = mui_control_get_value(m->axis_y_pop);
	m->config.buttons[0] = mui_control_get_value(m->but0_pop);
	m->config.buttons[1] = mui_control_get_value(m->but1_pop);
	m->config.reproject = mui_control_get_value(m->reproject_check);
	pthread_mutex_unlock(&m->state.mutex);

	printf("Joystick UI: Config updated: device=%s, axes=%d,%d, buttons=%d,%d, "
		   "reproject=%d\n",
		   m->config.device,
		   m->config.axes[0],
		   m->config.axes[1],
		   m->config.buttons[0],
		   m->config.buttons[1],
		   m->config.reproject);

	// Wake up thread to pick up new config/device
	write(m->wake_pipe[1], "w", 1);
}

static int
_mii_joystick_action_cb( //
	mui_control_t *c,
	void		  *cb_param,
	uint32_t	   what,
	void		  *param)
{
	mii_mui_joystick_t *m = cb_param;
	uint32_t			uid = mui_control_get_uid(c);

	if (what == MUI_CONTROL_ACTION_SELECT) {
		switch (uid) {
			case MII_JOY_SAVE:
				_mii_joystick_update_config_from_ui(m);
				*m->dst = m->config;
				mui_window_action(&m->win, MII_MUI_JOYSTICK_SAVE, m->dst);
				mui_window_dispose(&m->win);
				break;
			case MII_JOY_CANCEL:
				mui_window_dispose(&m->win);
				break;
			case MII_JOY_DEVICE:
			case MII_JOY_AXIS_X:
			case MII_JOY_AXIS_Y:
			case MII_JOY_BUT0:
			case MII_JOY_BUT1:
			case MII_JOY_PROJ:
				_mii_joystick_update_config_from_ui(m);
				break;
		}
	}
	return 0;
}

static int
_mii_joystick_window_action( //
	mui_window_t *win,
	void		 *cb_param,
	uint32_t	  what,
	void		 *param)
{
	mii_mui_joystick_t *m = cb_param;
	if (what == MUI_WINDOW_ACTION_CLOSE) {
		m->terminate = 1;
		write(m->wake_pipe[1], "t", 1);
		pthread_join(m->test_thread, NULL);
		close(m->wake_pipe[0]);
		close(m->wake_pipe[1]);
		pthread_mutex_destroy(&m->state.mutex);
		for (int i = 0; i < m->device_paths_count; i++)
			free(m->device_paths[i]);

		_mii_joystick_dispose_items(mui_popupmenu_get_items(m->device_pop));
		_mii_joystick_dispose_items(mui_popupmenu_get_items(m->axis_x_pop));
		_mii_joystick_dispose_items(mui_popupmenu_get_items(m->axis_y_pop));
		_mii_joystick_dispose_items(mui_popupmenu_get_items(m->but0_pop));
		_mii_joystick_dispose_items(mui_popupmenu_get_items(m->but1_pop));
	}
	return 0;
}

mui_window_t *
mii_mui_configure_joystick( //
	struct mui_t		*mui,
	mii_joystick_conf_t *config)
{
	mui_window_t *w = mui_window_get_by_id(mui, MII_JOYSTICK_WINDOW_ID);
	if (w) {
		mui_window_select(w);
		return w;
	}
	w = mui_dialog_load(mui,
						"configure_joystick",
						MUI_WINDOW_LAYER_NORMAL,
						sizeof(mii_mui_joystick_t));
	if (!w)
		return NULL;

	mii_mui_joystick_t *m = (mii_mui_joystick_t *)w;

	mui_window_set_id(w, MII_JOYSTICK_WINDOW_ID);

	// Center it
	c2_rect_t  wpos = w->frame;
	c2_coord_t width = c2_rect_width(&wpos);
	c2_coord_t height = c2_rect_height(&wpos);
	wpos.l = (mui->screen_size.x / 2) - (width / 2);
	wpos.t = (mui->screen_size.y * 0.4) - (height / 2);
	wpos.r = wpos.l + width;
	wpos.b = wpos.t + height;
	mui_window_set_frame(w, wpos);

	mui_window_show(w);

	m->dst = config;
	m->config = *config;

	m->device_pop = mui_control_get_by_id(w, MII_JOY_DEVICE);
	m->axis_x_pop = mui_control_get_by_id(w, MII_JOY_AXIS_X);
	m->axis_y_pop = mui_control_get_by_id(w, MII_JOY_AXIS_Y);
	m->but0_pop = mui_control_get_by_id(w, MII_JOY_BUT0);
	m->but1_pop = mui_control_get_by_id(w, MII_JOY_BUT1);
	m->reproject_check = mui_control_get_by_id(w, MII_JOY_PROJ);
	m->visualizer = mui_control_get_by_id(w, MII_JOY_PLAC);

	if (m->visualizer)
		m->visualizer->cdef = mui_cdef_joystick_view;

	mui_control_t *c = mui_controls_first(&w->controls, MUI_CONTROLS_ALL);
	for (; c; c = mui_controls_next(c, MUI_CONTROLS_ALL)) {
		if (mui_control_get_uid(c) == 0)
			continue;
		mui_control_set_action(c, _mii_joystick_action_cb, m);
	}

	// Populate Device Menu as empty initially
	mui_menu_items_t *items = mui_popupmenu_get_items(m->device_pop);
	if (items) {
		mui_menu_items_clear(items);
	}

	// Populate Axis/Button Menus as empty initially
	mui_control_t *pops[4] = {
		m->axis_x_pop, m->axis_y_pop, m->but0_pop, m->but1_pop};
	for (int p = 0; p < 4; p++) {
		mui_menu_items_t *mi = mui_popupmenu_get_items(pops[p]);
		if (mi) {
			mui_menu_items_clear(mi);
		}
	}

	mui_control_set_value(m->axis_x_pop, m->config.axes[0]);
	mui_control_set_value(m->axis_y_pop, m->config.axes[1]);
	mui_control_set_value(m->but0_pop, m->config.buttons[0]);
	mui_control_set_value(m->but1_pop, m->config.buttons[1]);
	mui_control_set_value(m->reproject_check, m->config.reproject);

	pthread_mutex_init(&m->state.mutex, NULL);
	pipe(m->wake_pipe);
	fcntl(m->wake_pipe[0], F_SETFL, O_NONBLOCK);
	pthread_create(&m->test_thread, NULL, _mui_joystick_tester_thread, m);

	mui_window_set_action(w, _mii_joystick_window_action, m);
	return w;
}
