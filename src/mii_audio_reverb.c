/*
 * mii_audio_reverb.c
 *
 * Simple Freeverb algorithmic reverb.
 *
 * Copyright (C) 2024 Michel Pollet <buserror@gmail.com>
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <string.h>
#include "mii_audio_reverb.h"

#if defined(__AVX2__)
#include <immintrin.h>
#endif

// Standard Freeverb tunings for 44.1kHz
static const int comb_tunings[8] = { 1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617 };
static const int allpass_tunings[4] = { 225, 341, 441, 556 };

void
mii_audio_reverb_init(
    mii_audio_reverb_t *r)
{
    memset(r, 0, sizeof(*r));
    r->enabled = false;
    r->mix = 0.2f;

    int total_size = 0;
    for(int i = 0; i < 8; i++) total_size += comb_tunings[i];
    for(int i = 0; i < 4; i++) total_size += allpass_tunings[i];

    r->buffer = calloc(total_size, sizeof(float));
    float *ptr = r->buffer;

    for(int i = 0; i < 8; i++) {
        r->comb_size[i] = comb_tunings[i];
        r->comb_buffer[i] = ptr;
        r->filterstore[i] = 0.0f;
        r->comb_idx[i] = 0;
        ptr += comb_tunings[i];
    }
    for(int i = 0; i < 4; i++) {
        r->allpasses[i].size = allpass_tunings[i];
        r->allpasses[i].buffer = ptr;
        r->allpasses[i].idx = 0;
        ptr += allpass_tunings[i];
    }
}

void
mii_audio_reverb_dispose(
    mii_audio_reverb_t *r)
{
    if (r->buffer)
        free(r->buffer);
    memset(r, 0, sizeof(*r));
}

void
mii_audio_reverb_process(
    mii_audio_reverb_t *r,
    float *inout,
    int num_samples)
{
    if (!r->enabled || r->mix <= 0.0f)
        return;

    const float feedback = 0.84f;
    const float damp = 0.2f;
    const float damp2 = 1.0f - damp;
    const float allpass_feedback = 0.5f;

    float wet = r->mix;
    float dry = 1.0f - (wet * 0.5f);

#if defined(__AVX2__)
    const __m256 v_damp = _mm256_set1_ps(damp);
    const __m256 v_damp2 = _mm256_set1_ps(damp2);
    const __m256 v_feedback = _mm256_set1_ps(feedback);
#endif

    for (int i = 0; i < num_samples; i++) {
        float in = inout[i] * 0.015f; // Scale down for combs
        float out = 0.0f;

#if defined(__AVX2__)
        __m256 v_in = _mm256_set1_ps(in);

        // Gather comb_out (still needs set_ps since buffers/indices are scattered)
        __m256 v_comb_out = _mm256_set_ps(
            r->comb_buffer[7][r->comb_idx[7]],
            r->comb_buffer[6][r->comb_idx[6]],
            r->comb_buffer[5][r->comb_idx[5]],
            r->comb_buffer[4][r->comb_idx[4]],
            r->comb_buffer[3][r->comb_idx[3]],
            r->comb_buffer[2][r->comb_idx[2]],
            r->comb_buffer[1][r->comb_idx[1]],
            r->comb_buffer[0][r->comb_idx[0]]
        );

        // Fast load of filterstore
        __m256 v_filterstore = _mm256_load_ps(r->filterstore);

        v_filterstore = _mm256_fmadd_ps(v_comb_out, v_damp, _mm256_mul_ps(v_filterstore, v_damp2));
        __m256 v_new_buf = _mm256_fmadd_ps(v_filterstore, v_feedback, v_in);

        // Fast store of filterstore
        _mm256_store_ps(r->filterstore, v_filterstore);

        // Still need individual stores for ring buffers and index management
        float temp_nb[8] __attribute__((aligned(32)));
        _mm256_store_ps(temp_nb, v_new_buf);

        for (int c = 0; c < 8; c++) {
            r->comb_buffer[c][r->comb_idx[c]] = temp_nb[c];
            if (++r->comb_idx[c] >= r->comb_size[c]) r->comb_idx[c] = 0;
        }

        // Horizontal sum for comb_out to get mono 'out'
        __m128 lo = _mm256_castps256_ps128(v_comb_out);
        __m128 hi = _mm256_extractf128_ps(v_comb_out, 1);
        lo = _mm_add_ps(lo, hi);
        __m128 shuf = _mm_movehl_ps(lo, lo);
        lo = _mm_add_ps(lo, shuf);
        shuf = _mm_shuffle_ps(lo, lo, 1);
        lo = _mm_add_ss(lo, shuf);
        out = _mm_cvtss_f32(lo);
#else
        // 8 parallel combs
        for (int c = 0; c < 8; c++) {
            float comb_out = r->comb_buffer[c][r->comb_idx[c]];
            r->filterstore[c] = (comb_out * damp) + (r->filterstore[c] * damp2);
            r->comb_buffer[c][r->comb_idx[c]] = in + (r->filterstore[c] * feedback);
            if (++r->comb_idx[c] >= r->comb_size[c]) r->comb_idx[c] = 0;
            out += comb_out;
        }
#endif

        // 4 series allpasses
        for (int a = 0; a < 4; a++) {
            mii_allpass_t *ap = &r->allpasses[a];
            float ap_out = ap->buffer[ap->idx];
            ap->buffer[ap->idx] = out + (ap_out * allpass_feedback);
            out = -out + ap_out;
            if (++ap->idx >= ap->size) ap->idx = 0;
        }

        inout[i] = (inout[i] * dry) + (out * wet);
    }
}
