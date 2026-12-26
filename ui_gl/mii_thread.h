/*
 * mii_thread.h
 *
 * Copyright (C) 2023 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdint.h>
#include "fifo_declare.h"

enum mii_th_state_e {
	SIGNAL_RESET,
	SIGNAL_STOP,
	SIGNAL_STEP,
	SIGNAL_NEXT,
	SIGNAL_RUN,
	SIGNAL_PASTE,
	SIGNAL_LOADBIN,
	SIGNAL_JOYSTICK_UPDATE,
	SIGNAL_THREAD_TERMINATE,
};

typedef struct mii_th_signal_t {
	uint8_t 	cmd;
	union {
		uint32_t 	data;
		void * 		ptr;
	};
} mii_th_signal_t;

DECLARE_FIFO(mii_th_signal_t, mii_th_fifo, 16);
DEFINE_FIFO(mii_th_signal_t, mii_th_fifo);

typedef struct  mii_thread_t {
	pthread_t			thread;
	uint8_t		 		state;
	struct mii_t *		mii;
	void *				conf;

	mii_th_fifo_t 		msg;
	int 				msg_fd[2];
} mii_thread_t;

struct mii_t;

enum mii_thread_e {
	MII_THREAD_CPU = 0,
	MII_THREAD_JOYSTICK,
	MII_THREAD_LOADBIN,
	MII_THREAD_COUNT,
	MII_THREAD_ALL = 0xff,
};

typedef struct mii_threads_t {
	mii_thread_t 		thread[MII_THREAD_COUNT];
} mii_threads_t;

int
mii_threads_start(
		mii_threads_t *threads,
		struct mii_t *mii,
		void *conf);
void
mii_threads_stop(
		mii_threads_t *threads);
void
mii_thread_signal(
		mii_threads_t *threads,
		enum mii_thread_e thread,
		mii_th_signal_t sig);
int
mii_thread_set_fps(
		mii_threads_t *threads,
		int timerfd,
		float fps);

void *
mii_thread_loadbin(
		void * arg);
