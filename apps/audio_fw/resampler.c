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
 */
#include <string.h>

#include "resampler.h"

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

bool
resampler_factor_supported(unsigned int factor)
{
	return factor == 1 || factor == 2 || factor == 3 || factor == 6;
}

int
resampler_init(struct resampler *r, enum resampler_mode mode, unsigned int factor)
{
	switch (factor) {
	case 1:
		r->taps = NULL;
		r->ntaps = 0;
		break;
	case 2:
		r->taps = resampler_taps_2;
		r->ntaps = RESAMPLER_TAPS_2;
		break;
	case 3:
		r->taps = resampler_taps_3;
		r->ntaps = RESAMPLER_TAPS_3;
		break;
	case 6:
		r->taps = resampler_taps_6;
		r->ntaps = RESAMPLER_TAPS_6;
		break;
	default:
		return -1;
	}
	r->factor = factor;
	r->hlen = mode == RESAMPLER_DECIMATE ? r->ntaps : r->ntaps / factor;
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

		const float *x = &r->hist[r->pos];
		float acc = 0.0f;
		for (unsigned int k = 0; k < r->ntaps; k++)
			acc += r->taps[k] * x[k];
		out[written * out_stride] = to_pcm(acc);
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

		const float *x = &r->hist[r->pos];
		for (unsigned int p = 0; p < factor; p++) {
			float acc = 0.0f;
			for (unsigned int k = 0; k < r->hlen; k++)
				acc += r->taps[p + k * factor] * x[k];
			out[(i * factor + p) * out_stride] = to_pcm(acc * (float)factor);
		}
	}
	return count * factor;
}
