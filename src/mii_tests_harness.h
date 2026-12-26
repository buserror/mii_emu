/*
 * mii_tests_harness.h
 *
 * Copyright (C) 2024 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "mii.h"

typedef struct mii_tests_harness_t mii_tests_harness_t;

mii_tests_harness_t *
mii_tests_harness_init(
		mii_t * mii);

void
mii_tests_harness_dispose(
		mii_tests_harness_t * h);

int
mii_tests_harness_argv_parse(
		mii_tests_harness_t * h,
		int argc,
		const char * argv[],
		int * index);

void
mii_tests_harness_run(
		mii_tests_harness_t * h);
