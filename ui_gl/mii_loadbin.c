/*
 * mii_loadbin.c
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
#include <sys/inotify.h>
#include <pthread.h>
#include <libgen.h>

#include "mii.h"
#include "mii_bank.h"
#include "mii_mui_settings.h"
#include "mii_thread.h"

void *
mii_thread_loadbin(
		void *arg)
{
	mii_thread_t * thread = arg;
	int fd = inotify_init1(IN_NONBLOCK);
	int wd = -1;
	char current_path[1024] = {0};
	bool pending_reload = false;
	struct timeval timeout = {0, 0};
	mii_loadbin_conf_t conf = {0};
	bool terminate = false;

	printf("%s: started\n", __func__);
	while (!terminate) {
		if (strcmp(conf.path, current_path) != 0) {
			if (wd != -1)
				inotify_rm_watch(fd, wd);
			wd = -1;
			strcpy(current_path, conf.path);
			if (current_path[0]) {
				char dir[1024];
				strcpy(dir, current_path);
				char * dname = dirname(dir);
				wd = inotify_add_watch(fd, dname, IN_CLOSE_WRITE | IN_MOVED_TO);
				if (wd == -1)
					perror("inotify_add_watch");
			}
		}

		fd_set rfds;
		FD_ZERO(&rfds);
		FD_SET(fd, &rfds);
		FD_SET(thread->msg_fd[0], &rfds);

		int max_fd = fd > thread->msg_fd[0] ? fd : thread->msg_fd[0];
		struct timeval tv = { 1, 0 }; // Default 1s wake up to check for config changes
		if (pending_reload) {
			tv = timeout;
		}

		int ret = select(max_fd + 1, &rfds, NULL, NULL, &tv);
		if (ret < 0) {
			perror("select");
			break;
		}
		if (FD_ISSET(thread->msg_fd[0], &rfds)) {
			char dummy;
			read(thread->msg_fd[0], &dummy, 1);
			while (!mii_th_fifo_isempty(&thread->msg)) {
				mii_th_signal_t sig = mii_th_fifo_read(&thread->msg);
				switch (sig.cmd) {
					case SIGNAL_THREAD_TERMINATE:
						terminate = true;
						break;
					case SIGNAL_LOADBIN: {
						mii_loadbin_conf_t * new_conf = sig.ptr;
						conf = *new_conf;
					}	break;
				}
			}
			continue;
		}
		if (ret == 0 && pending_reload) {
			// Timeout expired, debounce finished!
			pending_reload = false;
			printf("%s: reloading %s\n", __func__, conf.path);
			mii_th_signal_t sig = {
				.cmd = SIGNAL_LOADBIN,
				.ptr = &conf, // Use our local copy
			};
			// Signal back to CPU thread. We need threads pointer here...
			// But wait, mii_thread_signal needs threads_t.
			// Let's use a trick: thread[0] is always CPU.
			// mii_thread_t is part of mii_threads_t array.
			mii_threads_t * threads = (mii_threads_t *)(thread - MII_THREAD_LOADBIN);
			mii_thread_signal(threads, MII_THREAD_CPU, sig);
		}
		if (FD_ISSET(fd, &rfds)) {
			char buf[4096] __attribute__ ((aligned(__alignof__(struct inotify_event))));
			const struct inotify_event *event;
			ssize_t len = read(fd, buf, sizeof(buf));
			if (len > 0) {
				for (char *ptr = buf; ptr < buf + len;
						ptr += sizeof(struct inotify_event) + event->len) {
					event = (const struct inotify_event *) ptr;
					if (event->len && conf.auto_reload) {
						char tmp[1024];
						strcpy(tmp, conf.path);
						if (strcmp(basename(tmp), event->name) == 0) {
							// File changed, start/reset debounce timer (100ms)
							pending_reload = true;
							timeout.tv_sec = 0;
							timeout.tv_usec = 100000;
						}
					}
				}
			}
		}
	}
	if (wd != -1)
		inotify_rm_watch(fd, wd);
	close(fd);
	printf("%s: terminated\n", __func__);
	return NULL;
}
