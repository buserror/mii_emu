/*
 * mii_audio_reverb.h
 *
 * Simple Freeverb algorithmic reverb.
 *
 * Copyright (C) 2024 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int size;
    int idx;
    float *buffer;
} mii_allpass_t;

typedef struct mii_audio_reverb_t {
    float mix; // wet
    bool enabled;

    // 8 parallel comb filters
    float filterstore[8] __attribute__((aligned(32)));
    float *comb_buffer[8];
    int comb_idx[8];
    int comb_size[8];

    mii_allpass_t allpasses[4];
    float *buffer;
} mii_audio_reverb_t;

void
mii_audio_reverb_init(
    mii_audio_reverb_t *r);

void
mii_audio_reverb_process(
    mii_audio_reverb_t *r,
    float *inout,
    int num_samples);

void
mii_audio_reverb_dispose(
    mii_audio_reverb_t *r);
