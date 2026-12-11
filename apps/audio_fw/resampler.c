/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Polyphase FIR resampler, see resampler.h.
 *
 * The history is kept twice, in hist[0 .. hlen) and hist[hlen .. 2 hlen), as
 * in OpenRTX's Fir (openrtx/include/core/fir.hpp): hist[pos + k] is then the
 * sample k steps before the newest one for every k < hlen, without wrapping.
 *
 * Decimator, prototype h of length N:  y[n] = sum_k h[k] x[nM - k], computed
 * only for the samples kept.
 * Interpolator, factor L:  output phase p of input n is
 * L * sum_k h[p + kL] x[n - k], the zero-stuffed samples skipped.
 *
 * Every output is one dot product of a filter (the prototype, or branch p
 * times L) with the history from hist[pos]. To keep both operands 8-byte
 * aligned for 2-way SIMD loads, it starts at hist[pos & ~1] instead, with a
 * copy of the filter shifted by one sample when pos is odd; the tables
 * (resampler_taps.c, tools/gen_resampler_taps.py) hold both copies, padded
 * with zeros to an even length. The padding reads history beyond the filter,
 * always finite (hist is zeroed at reset), times zero.
 */
#include <string.h>

#include "resampler.h"

#ifdef RESAMPLER_HWFP
#include "hwfp.h"	/* xtensa-gcc-venus: 2-way SIMD on the HiFi4 FPU */

/* n even, h and x 8-byte aligned. */
static inline float
dot(const float *h, const float *x, unsigned int n)
{
	return hwfp_vdot(h, x, (int)n);
}
#else
/*
 * sum h[k] x[k], k < n; n even. Four accumulators: each add waits only for
 * its own chain, so the FPU's add latency overlaps instead of adding up per
 * tap.
 */
static float
dot(const float *h, const float *x, unsigned int n)
{
	float a0 = 0.0f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
	const float *end4 = h + (n & ~3u);

	while (h < end4) {
		a0 += h[0] * x[0];
		a1 += h[1] * x[1];
		a2 += h[2] * x[2];
		a3 += h[3] * x[3];
		h += 4;
		x += 4;
	}
	if (n & 2) {
		a0 += h[0] * x[0];
		a1 += h[1] * x[1];
	}
	return (a0 + a1) + (a2 + a3);
}
#endif

static int16_t
to_pcm(float v)
{
	v += v >= 0.0f ? 0.5f : -0.5f;
	if (v >= 32767.0f)
		return 32767;
	if (v <= -32768.0f)
		return -32768;
	return (int16_t)v;
}

static void
push(struct resampler *r, int16_t sample)
{
	r->pos = r->pos == 0 ? r->hlen - 1 : r->pos - 1;
	r->hist[r->pos] = sample;
	r->hist[r->pos + r->hlen] = sample;
}

/* The aligned history window for the current position, and the filter copy that goes with it. */
static inline const float *
window(const struct resampler *r, const float **taps)
{
	*taps = r->pos & 1 ? r->taps + r->shifted : r->taps;
	return &r->hist[r->pos & ~1u];
}

bool
resampler_factor_supported(unsigned int factor)
{
	return factor == 1 || factor == 2 || factor == 3 || factor == 6;
}

int
resampler_init(struct resampler *r, enum resampler_mode mode, unsigned int factor)
{
	const bool dec = mode == RESAMPLER_DECIMATE;
	unsigned int ntaps;

	switch (factor) {
	case 1:
		r->taps = NULL;
		r->len = 0;
		ntaps = 0;
		break;
#define RESAMPLER_CASE(n)							\
	case n:									\
		r->taps = dec ? resampler_dec_##n : resampler_int_##n;		\
		r->len = dec ? RESAMPLER_DEC_LEN_##n : RESAMPLER_INT_LEN_##n;	\
		ntaps = RESAMPLER_TAPS_##n;					\
		break;
	RESAMPLER_CASE(2)
	RESAMPLER_CASE(3)
	RESAMPLER_CASE(6)
#undef RESAMPLER_CASE
	default:
		return -1;
	}
	r->factor = factor;
	r->hlen = dec ? ntaps : ntaps / factor;
	r->shifted = dec ? r->len : factor * r->len;	/* after the plain copies */
	resampler_reset(r);
	return 0;
}

void
resampler_reset(struct resampler *r)
{
	memset(r->hist, 0, sizeof(r->hist));
	r->pos = 0;
	r->phase = 0;
}

size_t
resampler_decimate(struct resampler *r, const int16_t *in, size_t in_stride, size_t count,
		   int16_t *out, size_t out_stride)
{
	size_t written = 0;

	if (r->factor == 1) {
		for (size_t i = 0; i < count; i++)
			out[i * out_stride] = in[i * in_stride];
		return count;
	}

	for (size_t i = 0; i < count; i++) {
		push(r, in[i * in_stride]);
		if (++r->phase < r->factor)
			continue;
		r->phase = 0;

		const float *h;
		const float *x = window(r, &h);

		out[written * out_stride] = to_pcm(dot(h, x, r->len));
		written++;
	}
	return written;
}

size_t
resampler_interpolate(struct resampler *r, const int16_t *in, size_t in_stride, size_t count,
		      int16_t *out, size_t out_stride)
{
	const unsigned int factor = r->factor;

	if (factor == 1) {
		for (size_t i = 0; i < count; i++)
			out[i * out_stride] = in[i * in_stride];
		return count;
	}

	for (size_t i = 0; i < count; i++) {
		push(r, in[i * in_stride]);

		const float *h;
		const float *x = window(r, &h);
		const unsigned int len = r->len;

		for (unsigned int p = 0; p < factor; p++)
			out[(i * factor + p) * out_stride] = to_pcm(dot(h + p * len, x, len));
	}
	return count * factor;
}
