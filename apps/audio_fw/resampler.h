/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Integer-factor resampler between the codec rate (48 kHz) and a stream rate
 * (48 kHz / factor, factor 1, 2, 3 or 6): a linear-phase polyphase FIR,
 * passband to 0.4 x the stream rate, >= 60 dB stopband from the stream's
 * Nyquist frequency (resampler_taps.c). Factor 1 copies without filtering.
 *
 * 16-bit PCM in and out, float arithmetic (the HiFi4 FPU), rounded and
 * saturated on output. Strides let it read from and write into interleaved
 * codec frames directly. Portable C: also built on the host for the unit
 * tests (tests/).
 */
#ifndef RESAMPLER_H
#define RESAMPLER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "resampler_taps.h"

#ifdef __cplusplus
extern "C" {
#endif

enum resampler_mode {
	RESAMPLER_DECIMATE,	/* 48 kHz -> 48 kHz / factor */
	RESAMPLER_INTERPOLATE,	/* 48 kHz / factor -> 48 kHz */
};

struct resampler {
	const float *taps;	/* resampler_dec_N or resampler_int_N, NULL for factor 1 */
	uint16_t len;		/* taps per dot product (one filter copy) */
	uint16_t shifted;	/* offset of the shifted copies in taps */
	uint16_t hlen;		/* history length: the prototype's, or a branch's */
	uint16_t pos;		/* newest sample in hist[pos] and hist[pos + hlen] */
	uint8_t factor;
	uint8_t phase;		/* decimator: inputs since the last output */
	RESAMPLER_ALIGNED float hist[RESAMPLER_HIST];
};

/**
 * Whether a factor is supported.
 *
 * @param factor: ratio between 48 kHz and the stream rate.
 * @return true for 1, 2, 3 and 6.
 */
bool resampler_factor_supported(unsigned int factor);

/**
 * Set up a resampler and clear its history.
 *
 * @param r: resampler.
 * @param mode: decimate or interpolate.
 * @param factor: 1, 2, 3 or 6.
 * @return 0, or -1 if the factor is not supported.
 */
int resampler_init(struct resampler *r, enum resampler_mode mode, unsigned int factor);

/**
 * Clear the history, as after resampler_init(): the next output starts from
 * silence.
 *
 * @param r: resampler.
 */
void resampler_reset(struct resampler *r);

/**
 * Decimate: one output sample per `factor` input samples. The phase carries
 * over between calls, so any input count works; with counts that are
 * multiples of the factor, every call returns count / factor samples.
 *
 * @param r: resampler set up with RESAMPLER_DECIMATE.
 * @param in: input samples at 48 kHz, `in_stride` values apart.
 * @param in_stride: distance between input samples (2: one channel of an
 * interleaved stereo frame).
 * @param count: number of input samples.
 * @param out: output samples, `out_stride` values apart.
 * @param out_stride: distance between output samples.
 * @return number of output samples written.
 */
size_t resampler_decimate(struct resampler *r, const int16_t *in, size_t in_stride, size_t count,
			  int16_t *out, size_t out_stride);

/**
 * Interpolate: `factor` output samples per input sample.
 *
 * @param r: resampler set up with RESAMPLER_INTERPOLATE.
 * @param in: input samples at 48 kHz / factor, `in_stride` values apart.
 * @param in_stride: distance between input samples.
 * @param count: number of input samples.
 * @param out: output samples at 48 kHz, `out_stride` values apart.
 * @param out_stride: distance between output samples (2: one channel of an
 * interleaved stereo frame).
 * @return number of output samples written: count * factor.
 */
size_t resampler_interpolate(struct resampler *r, const int16_t *in, size_t in_stride, size_t count,
			     int16_t *out, size_t out_stride);

#ifdef __cplusplus
}
#endif

#endif /* RESAMPLER_H */
