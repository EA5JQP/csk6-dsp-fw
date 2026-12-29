/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/* Noise suppression, signal side: see aa_ns.h. */
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "aa_ns.h"

#define WINDOW   (2 * AA_NS_FRAME)
#define CFFT     (AA_NS_FFT / 2)	/* the real FFT runs as a complex one of half the size */
#define CFFT_LOG 7

/* Centre bins of the bands, ERB-spaced: train.py, band_matrix(). */
static const uint8_t band_centre[AA_NS_BANDS] = {
	0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 13, 15, 17, 20, 23,
	26, 29, 32, 36, 41, 45, 50, 56, 62, 69, 77, 85, 94, 104, 115, 127,
};

static float s_window[WINDOW];
static float s_twiddle[AA_NS_FFT];	/* cos, sin of 2 pi k / 256, k < 128 */
static uint8_t s_bitrev[CFFT];
static uint8_t s_band[AA_NS_BINS];	/* bin k lies between bands s_band[k] and + 1 */
static float s_weight[AA_NS_BINS];	/* weight of band s_band[k] + 1; the other's is 1 - it */

void
aa_ns_init(void)
{
	const float pi = 3.14159265358979f;

	for (int i = 0; i < WINDOW; i++)
		s_window[i] = sinf(pi * ((float)i + 0.5f) / WINDOW);
	for (int k = 0; k < CFFT; k++) {
		s_twiddle[2 * k] = cosf(2.0f * pi * (float)k / AA_NS_FFT);
		s_twiddle[2 * k + 1] = sinf(2.0f * pi * (float)k / AA_NS_FFT);
		unsigned int r = 0;
		for (int b = 0; b < CFFT_LOG; b++)
			r |= (unsigned int)(k >> b & 1) << (CFFT_LOG - 1 - b);
		s_bitrev[k] = (uint8_t)r;
	}
	/* Bins outside the outer centres belong to the outer bands alone. */
	for (int k = 0, b = 0; k < AA_NS_BINS; k++) {
		while (b < AA_NS_BANDS - 2 && k >= band_centre[b + 1])
			b++;
		float w = ((float)k - band_centre[b]) / (float)(band_centre[b + 1] - band_centre[b]);
		s_band[k] = (uint8_t)b;
		s_weight[k] = w < 0.0f ? 0.0f : w > 1.0f ? 1.0f : w;
	}
}

void
aa_ns_reset(struct aa_ns *s)
{
	memset(s, 0, sizeof(*s));
}

/*
 * Complex FFT of CFFT points in place, input in bit-reversed order (radix 2,
 * decimation in time). sign: 1 forward, -1 inverse (unscaled).
 */
static void
cfft(float *x, float sign)
{
	/* First stage: twiddle 1. */
	for (float *a = x; a < x + 2 * CFFT; a += 4) {
		float re = a[2], im = a[3];

		a[2] = a[0] - re;
		a[3] = a[1] - im;
		a[0] += re;
		a[1] += im;
	}
	for (int half = 2; half < CFFT; half *= 2) {
		const int step = AA_NS_FFT / (2 * half);	/* in s_twiddle's units */

		for (int j = 0; j < half; j++) {
			const float c = s_twiddle[2 * j * step];
			const float d = sign * s_twiddle[2 * j * step + 1];
			float *a = x + 2 * j, *b = a + 2 * half;

			for (int i = j; i < CFFT; i += 2 * half) {
				float re = b[0] * c + b[1] * d;
				float im = b[1] * c - b[0] * d;

				b[0] = a[0] - re;
				b[1] = a[1] - im;
				a[0] += re;
				a[1] += im;
				a += 4 * half;
				b += 4 * half;
			}
		}
	}
}

/*
 * Between the FFT Z of z[n] = x[2n] + j x[2n + 1] and that of the real x,
 * for bins k and N - k (N = CFFT) at once, in place:
 *   X[k] = E + W^k O,  E = (Z[k] + Z*[N-k]) / 2,  O = -j (Z[k] - Z*[N-k]) / 2
 * and its inverse, which is the same with j and W^k conjugated.
 * Bin 0 holds X[0] and X[N] (Nyquist), both real, as re and im.
 */
static void
split(float *x, float sign)
{
	for (int k = 1; k <= CFFT / 2; k++) {
		float *p = x + 2 * k, *q = x + 2 * (CFFT - k);
		const float er = 0.5f * (p[0] + q[0]), ei = 0.5f * (p[1] - q[1]);
		const float dr = 0.5f * (p[0] - q[0]), di = 0.5f * (p[1] + q[1]);
		const float or = sign * di, oi = -sign * dr;
		const float c = s_twiddle[2 * k], d = sign * s_twiddle[2 * k + 1];
		const float tr = or * c + oi * d, ti = oi * c - or * d;

		p[0] = er + tr;
		p[1] = ei + ti;
		q[0] = er - tr;
		q[1] = ti - ei;
	}
}

/* log10 of a positive, normal float; error below 1e-6 */
static inline float
fast_log10(float v)
{
	union { float f; uint32_t u; } m = { v };
	int e = (int)(m.u >> 23) - 127;

	m.u = (m.u & 0x7FFFFFu) | 0x3F800000u;		/* [1, 2) */
	if (m.f > 1.41421356f) {
		m.f *= 0.5f;
		e++;
	}
	/* ln m = 2 atanh(s), |s| < 0.172 */
	const float s = (m.f - 1.0f) / (m.f + 1.0f), s2 = s * s;
	const float ln = 2.0f * s * (1.0f + s2 * (1.0f / 3 + s2 * (1.0f / 5 + s2 * (1.0f / 7))));

	return (float)e * 0.301029996f + ln * 0.434294482f;
}

void
aa_ns_analyze(struct aa_ns *s, const float in[AA_NS_FRAME], float input_gain,
	      float features[AA_NS_FEATURES])
{
	float energy[AA_NS_BANDS] = { 0 };
	float *x = s->spec;

	/* Windowed frame, zero-padded, as complex values in bit-reversed order. */
	for (int n = 0; n < CFFT; n++) {
		float *z = x + 2 * s_bitrev[n];
		const int i = 2 * n;

		if (i < AA_NS_FRAME) {
			z[0] = s->hist[i] * s_window[i];
			z[1] = s->hist[i + 1] * s_window[i + 1];
		} else if (i < WINDOW) {
			z[0] = in[i - AA_NS_FRAME] * s_window[i];
			z[1] = in[i + 1 - AA_NS_FRAME] * s_window[i + 1];
		} else {
			z[0] = 0.0f;
			z[1] = 0.0f;
		}
	}
	memcpy(s->hist, in, sizeof(s->hist));
	cfft(x, 1.0f);
	const float r0 = x[0], i0 = x[1];
	x[0] = r0 + i0;
	x[1] = r0 - i0;
	split(x, 1.0f);

	for (int k = 0; k < AA_NS_BINS; k++) {
		const float im = k == 0 ? 0.0f : x[2 * k + 1];
		const float p = x[2 * k] * x[2 * k] + im * im;
		const float upper = s_weight[k] * p;

		energy[s_band[k]] += p - upper;
		energy[s_band[k] + 1] += upper;
	}
	for (int b = 0; b < AA_NS_BANDS; b++) {
		const float e = fast_log10(energy[b] * input_gain + 1e-5f);

		features[b] = e;
		features[AA_NS_BANDS + b] = s->started ? e - s->energy_prev[b] : 0.0f;
		s->energy_prev[b] = e;
	}
	s->started = true;
}

void
aa_ns_synthesize(struct aa_ns *s, const float gains[AA_NS_BANDS], float floor,
		 float out[AA_NS_FRAME])
{
	float g[AA_NS_BANDS];
	float z[AA_NS_FFT] __attribute__((aligned(8)));
	float *x = s->spec;

	for (int b = 0; b < AA_NS_BANDS; b++)
		g[b] = gains[b] > floor ? gains[b] : floor;
	for (int k = 0; k < AA_NS_BINS; k++) {
		const int b = s_band[k];
		const float v = g[b] + s_weight[k] * (g[b + 1] - g[b]);

		x[2 * k] *= v;
		x[2 * k + 1] *= v;
	}
	/* Real spectrum to the half-size complex one; Nyquist = 0. */
	x[0] *= 0.5f;
	x[1] = x[0];
	split(x, -1.0f);
	for (int n = 0; n < CFFT; n++) {
		z[2 * s_bitrev[n]] = x[2 * n];
		z[2 * s_bitrev[n] + 1] = x[2 * n + 1];
	}
	cfft(z, -1.0f);

	for (int i = 0; i < AA_NS_FRAME; i++) {
		out[i] = s->overlap[i] + z[i] * s_window[i] * (1.0f / CFFT);
		s->overlap[i] = z[AA_NS_FRAME + i] * s_window[AA_NS_FRAME + i] * (1.0f / CFFT);
	}
}
