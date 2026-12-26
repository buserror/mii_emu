/*
 * mii_thread.c
 *
 * Copyright (C) 2023 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */
#define _GNU_SOURCE // for asprintf
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <sys/timerfd.h>
#include <sys/socket.h>
#include <math.h>
#include <errno.h>
#include <stdarg.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/select.h>
// probably should wrap these into a HAVE_JOYSTICK define for non-linux
#ifndef HAVE_JOYSTICK
#define HAVE_JOYSTICK 1
#endif

#include "mii.h"
#include "mii_sw.h"
#include "mii_thread.h"
#include "miigl_counter.h"
#include "mii_mui_settings.h"

static float default_fps = 60;
//mii_th_fifo_t signal_fifo;


int
_mii_thread_set_fps(
		int timerfd,
		float fps)
{
	default_fps = fps;
	long target_fps_us = 1000000 / default_fps;
	struct itimerspec its = {
		.it_interval = { .tv_sec = 0, .tv_nsec = target_fps_us * 1000 },
		.it_value = { .tv_sec = 0, .tv_nsec = target_fps_us * 1000 },
	};
	if (timerfd_settime(timerfd, 0, &its, NULL) < 0) {
		perror(__func__);
		return -1;
	}
	return 0;
}

int
mii_thread_set_fps(
		mii_threads_t *threads,
		int timerfd,
		float fps)
{
	return _mii_thread_set_fps(timerfd, fps);
}

static void *
mii_thread_cpu_regulator(
		void *arg)
{
	mii_thread_t *thread = (mii_thread_t *)arg;

	mii_t *mii = thread->mii;
	uint32_t running 	= 1;

	// use a timerfd as regulation
	int timerfd = timerfd_create(CLOCK_MONOTONIC, 0);
	if (timerfd < 0) {
		perror(__func__);
		return NULL;
	}
	_mii_thread_set_fps(timerfd, default_fps);
	mii->state = MII_RUNNING;
	uint32_t last_frame = mii->video.frame_count;

//	miigl_counter_t frame_counter = {};
	uint8_t * 	paste_buffer = NULL;
	uint32_t 	paste_buffer_index = 0;
	while (running) {
		char buf[32];
		while (read(thread->msg_fd[0], buf, sizeof(buf)) > 0)
			; // flush the wakeup descriptor

		mii_th_signal_t sig;
		while (!mii_th_fifo_isempty(&thread->msg)) {
			sig = mii_th_fifo_read(&thread->msg);
			switch (sig.cmd) {
				case SIGNAL_RESET:
					mii_reset(mii, sig.data);
					break;
				case SIGNAL_STOP:
					mii_dump_run_trace(mii);
					mii_dump_trace_state(mii);
					mii->state = MII_STOPPED;
					break;
				case SIGNAL_STEP:
					mii_cpu_step(mii, 1);
					running = 1;
					break;
				case SIGNAL_NEXT:
					mii_cpu_next(mii);
					running = 1;
					break;
				case SIGNAL_RUN:
					mii->state = MII_RUNNING;
					running = 1;
					break;
				case SIGNAL_PASTE: {
					if (paste_buffer)
						free(paste_buffer);
					paste_buffer = sig.ptr;
					paste_buffer_index = 0;
				}	break;
				case SIGNAL_LOADBIN: {
					mii_loadbin_conf_t * conf = sig.ptr;
					printf("%s $%04x Loadbin %s\n",
							__func__, conf->addr, conf->path);
					FILE * f = fopen(conf->path, "rb");
					if (f) {
						fseek(f, 0, SEEK_END);
						size_t size = ftell(f);
						fseek(f, 0, SEEK_SET);
						uint8_t * buf = malloc(size);
						if (buf) {
							fread(buf, 1, size, f);
							for (size_t i = 0; i < size; i++) {
								mii_write_one(mii, conf->addr + i, buf[i]);
							}
							free(buf);
							if (conf->set_pc)
								mii->cpu.PC = conf->addr;
							printf("%s: Loaded %zu bytes at $%04x (PC %sset to $%04x)\n",
									__func__, size, conf->addr,
									conf->set_pc ? "" : "NOT ", conf->addr);
						}
						fclose(f);
					} else {
						printf("%s: failed to open %s\n", __func__, conf->path);
					}
				}	break;
				case SIGNAL_THREAD_TERMINATE:
					printf("%s: received SIGNAL_THREAD_TERMINATE\n", __func__);
					running = 0;
					break;
			}
		}
		if (mii->state != MII_STOPPED)
			mii_run(mii);
		bool sleep = false;
		switch (mii->state) {
			case MII_STOPPED:
				sleep = true;
				break;
			case MII_STEP:
				sleep = true;
				if (running) {
					running--;
					mii_dump_trace_state(mii);
					running = 1;
					if (mii->trace.step_inst)
						mii->trace.step_inst--;
					if (mii->trace.step_inst == 0)
						mii->state = MII_STOPPED;
				}
				break;
			case MII_RUNNING: {
				uint32_t fi = mii->video.frame_count;
				sleep = fi != last_frame;
				last_frame = fi;
			}	break;
			case MII_TERMINATE:
				running = 0;
				break;
		}
		if (sleep) {
			if (paste_buffer) {
				mii_bank_t * sw = &mii->bank[MII_BANK_SW];
				if (paste_buffer[paste_buffer_index] == 0) {
					free(paste_buffer);
					paste_buffer = NULL;
				} else if (!(mii_bank_peek(sw, SWAKD) & 0x80)) {
					mii_keypress(mii, paste_buffer[paste_buffer_index]);
					paste_buffer_index++;
				}
			}
			uint64_t timer_v;
			// this can be interrupted and return EINTR, but we don't care
			read(timerfd, &timer_v, sizeof(timer_v));
/*
			long current_fps = miigl_counter_tick(&frame_counter,
										miigl_get_time());
			if (!(last_frame % 60)) {
				printf("FPS: %4ld\n", current_fps);
			}
*/
		}
	}
	mii_dispose(mii);	// this sets mii->state to MII_INIT
	return NULL;
}

#if HAVE_JOYSTICK
#include <linux/joystick.h>

static void
_printf_once(
		char **last,
		const char *fmt,
		...)
{
	va_list ap;
	va_start(ap, fmt);
	char * error = NULL;
	vasprintf(&error, fmt, ap);
	va_end(ap);
	if (*last != NULL && strcmp(*last, error) != 0) {
		printf("%s", error);
		free(*last);
	} else if (*last == NULL) {
		printf("%s", error);
	}
	*last = error;
}

#include <sys/inotify.h>

static void *
mii_thread_joystick(
		void *arg)
{
	mii_thread_t *thread = (mii_thread_t *)arg;
	mii_machine_config_t *conf = thread->conf;
	mii_joystick_conf_t *jc = &conf->joystick;
	char * last_error = NULL;
	int terminate = 0;

	int inotify_fd = inotify_init1(IN_NONBLOCK);
	if (inotify_fd >= 0) {
		inotify_add_watch(inotify_fd, "/dev/input", IN_CREATE | IN_DELETE);
	}

	do {
		int config_updated = 0;
		char device[MII_PATH_SIZE_MAX];
		strcpy(device, jc->device);
		if (device[0] == 0)
			strcpy(device, "/dev/input/js0");

		int fd = open(device, O_RDONLY);
		if (fd < 0) {
			_printf_once(&last_error, "%s No Joystick found on %s (%s)\n",
						__func__, device, strerror(errno));
			goto retry;
		}
		uint8_t axes_count = 0, buttons_count = 0;
		char name[128] = "Unknown";
		if (ioctl(fd, JSIOCGAXES, &axes_count) == -1 ||
					ioctl(fd, JSIOCGBUTTONS, &buttons_count) == -1 ||
					ioctl(fd, JSIOCGNAME(sizeof(name)), name) == -1) {
			_printf_once(&last_error, "%s: %s\n",
						__func__, strerror(errno));
			goto retry;
		}
		_printf_once(&last_error, "%s Joystick found: '%s' (%d axes, %d buttons)\n",
					__func__, name, axes_count, buttons_count);

		struct js_event event;
		mii_t *mii = thread->mii;
		mii->analog.v[0].value = 127;
		mii->analog.v[1].value = 127;
		short axis[16] = { 0 };
		float reprojected[2] = { 0, 0 };
		do {
			fd_set fds;
			FD_ZERO(&fds);
			FD_SET(fd, &fds);
			FD_SET(thread->msg_fd[0], &fds);
			if (inotify_fd >= 0) FD_SET(inotify_fd, &fds);
			int max_fd = (fd > thread->msg_fd[0]) ? fd : thread->msg_fd[0];
			if (inotify_fd > max_fd) max_fd = inotify_fd;

			int rv = select(max_fd + 1, &fds, NULL, NULL, NULL);

			if (rv < 0) {
				if (errno == EINTR || errno == EAGAIN)
					continue;
				break;
			}
			if (FD_ISSET(thread->msg_fd[0], &fds)) {
				char buf[32];
				while (read(thread->msg_fd[0], buf, sizeof(buf)) > 0)
					;
				while (!mii_th_fifo_isempty(&thread->msg)) {
					mii_th_signal_t sig = mii_th_fifo_read(&thread->msg);
					if (sig.cmd == SIGNAL_THREAD_TERMINATE) {
						terminate = 1;
						break;
					}
					if (sig.cmd == SIGNAL_JOYSTICK_UPDATE) {
						printf("%s: received SIGNAL_JOYSTICK_UPDATE\n", __func__);
						config_updated = 1;
						break;
					}
				}
				if (terminate || config_updated)
					break;
			}
			if (inotify_fd >= 0 && FD_ISSET(inotify_fd, &fds)) {
				char buf[4096] __attribute__ ((aligned(__alignof__(struct inotify_event))));
				while (read(inotify_fd, buf, sizeof(buf)) > 0);
				printf("%s: inotify event, rescanning in 100ms\n", __func__);
				usleep(100000);
				config_updated = 1;
				break;
			}
			if (FD_ISSET(fd, &fds)) {
				ssize_t rd = read(fd, &event, sizeof(event));
				if (rd != sizeof(event)) break;

				switch (event.type & ~JS_EVENT_INIT) {
					case JS_EVENT_BUTTON:
						for (int i = 0; i < 2; i++) {
							if (event.number == jc->buttons[i]) {
								mii_bank_poke(&mii->bank[MII_BANK_SW],
										0xc061 + i,
										event.value ? 0x80 : 0);
							}
						}
						break;
					case JS_EVENT_AXIS:
						if (event.number < 16)
							axis[event.number] = event.value;

						reprojected[0] = axis[jc->axes[0]] / 256.0f;
						reprojected[1] = axis[jc->axes[1]] / 256.0f;

						/*
						 * This remaps the circular coordinates of the joystick to
						 * a square, the 'modern' joystick I use has a top left corner of
						 * -94,-94, bottom 130,130, so we need to remap the values to
						 * -127,127 - 127,127 to be able to use them as a joystick
						 * otherwise some games aren't happy (Wings of Fury for example)
						 *
						 * The formula is something I thrown together, I'm sure there's
						 * a better way to do this, but there isn't many of these events
						 * so it's not a big deal.
						 */
						if (jc->reproject) {
							float x = reprojected[0] / 128.0f;
							float y = reprojected[1] / 128.0f;
							reprojected[0] = reprojected[0] + (fabs(reprojected[1]) * x);
							reprojected[1] = reprojected[1] + (fabs(reprojected[0]) * y);
						}
						for (int i = 0; i < 2; i++) {
							int32_t v = reprojected[i] + 127;
							if (v > 255) v = 255; else if (v < 0) v = 0;
							mii->analog.v[i].value = v;
						}
						break;
				}
			}
		} while (1);
retry:
		if (fd >= 0)
			close(fd);
		if (terminate)
			break;
		if (config_updated) {
			printf("%s: config updated, looping back. Device: %s\n", __func__, jc->device);
			continue;
		}

		// sleep a bit before retrying, but wake up immediately if signaled
		fd_set fds;
		FD_ZERO(&fds);
		FD_SET(thread->msg_fd[0], &fds);
		if (inotify_fd >= 0) FD_SET(inotify_fd, &fds);
		int max_fd = thread->msg_fd[0];
		if (inotify_fd > max_fd) max_fd = inotify_fd;

		struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
		if (select(max_fd + 1, &fds, NULL, NULL, &tv) > 0) {
			char buf[32];
			while (read(thread->msg_fd[0], buf, sizeof(buf)) > 0)
				; // flush the wakeup descriptor

			while (!mii_th_fifo_isempty(&thread->msg)) {
				mii_th_signal_t sig = mii_th_fifo_read(&thread->msg);
				if (sig.cmd == SIGNAL_THREAD_TERMINATE) {
					printf("%s: received SIGNAL_THREAD_TERMINATE during retry\n", __func__);
					terminate = 1;
				}
				if (sig.cmd == SIGNAL_JOYSTICK_UPDATE) {
					config_updated = 1;
				}
			}
			if (inotify_fd >= 0 && FD_ISSET(inotify_fd, &fds)) {
				char buf[4096] __attribute__ ((aligned(__alignof__(struct inotify_event))));
				while (read(inotify_fd, buf, sizeof(buf)) > 0);
				printf("%s: inotify event during retry, rescanning in 100ms\n", __func__);
				usleep(100000);
				config_updated = 1;
			}
			if (terminate)
				break;
			if (config_updated) {
				printf("%s: config updated during retry, looping back. Device: %s\n", __func__, jc->device);
				continue;
			}
		}
	} while (1);

	if (inotify_fd >= 0) close(inotify_fd);
	printf("Joystick thread terminated\n");
	return NULL;
}
#endif

int
mii_threads_start(
		mii_threads_t *threads,
		mii_t *mii,
		void *conf)
{
	const mii_th_fifo_t zero = {};

	for (int i = 0; i < MII_THREAD_COUNT; i++) {
		threads->thread[i].mii = mii;
		threads->thread[i].conf = conf;
		threads->thread[i].state = 0;

		//mii_th_fifo_init(&threads->thread[i].msg);
		threads->thread[i].msg = zero;
		// use socketpair for message passing
		socketpair(AF_UNIX, SOCK_DGRAM, 0,
				threads->thread[i].msg_fd);
		fcntl(threads->thread[i].msg_fd[0], F_SETFL, O_NONBLOCK);
		fcntl(threads->thread[i].msg_fd[1], F_SETFL, O_NONBLOCK);

		switch (i) {
			case MII_THREAD_CPU:
				pthread_create(&threads->thread[i].thread, NULL,
						mii_thread_cpu_regulator, &threads->thread[i]);
				break;
			case MII_THREAD_LOADBIN:
				pthread_create(&threads->thread[i].thread, NULL,
						mii_thread_loadbin, &threads->thread[i]);
				break;
			case MII_THREAD_JOYSTICK:
#if HAVE_JOYSTICK
				pthread_create(&threads->thread[i].thread, NULL,
						mii_thread_joystick, &threads->thread[i]);
#endif
				break;
		}
	}

	return 0;
}

static struct mii_th_fifo_t*
mii_thread_get_fifo(
		mii_threads_t *threads,
		enum mii_thread_e thread)
{
	if (thread >= MII_THREAD_COUNT || thread < 0)
		return NULL;

	return &threads->thread[thread].msg;
}

void
mii_thread_signal(
		mii_threads_t *threads,
		enum mii_thread_e thread,
		mii_th_signal_t sig)
{
	printf("%s: sig.cmd=%d thread=%d\n", __func__, sig.cmd, thread);
	if (thread == MII_THREAD_ALL) {
		for (int i = 0; i < MII_THREAD_COUNT; i++) {
			mii_th_fifo_t *fifo = mii_thread_get_fifo(threads, i);
			mii_th_fifo_write(fifo, sig);
			write(threads->thread[i].msg_fd[1], "W", 1);
		}
	} else {
		mii_th_fifo_t *fifo = mii_thread_get_fifo(threads, thread);
		mii_th_fifo_write(fifo, sig);
		write(threads->thread[thread].msg_fd[1], "W", 1);
	}
}

void
mii_threads_stop(
		mii_threads_t *threads)
{
	printf("%s: stopping threads\n", __func__);
	mii_thread_signal(threads, MII_THREAD_ALL,
			(mii_th_signal_t){.cmd = SIGNAL_THREAD_TERMINATE});

	for (int i = 0; i < MII_THREAD_COUNT; i++) {
		if (threads->thread[i].thread) {
			printf("%s: joining thread %d\n", __func__, i);
			pthread_join(threads->thread[i].thread, NULL);
			printf("%s: joined thread %d\n", __func__, i);
		}
	}
	printf("%s: threads stopped\n", __func__);
}
