/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/* Adaptive audio, receive chain: see aa.h. */
#include <math.h>
#include <string.h>

#include "aa.h"
#include "resampler.h"

#define HPF_HZ     300.0f	/* below: CTCSS tones and hum, removed in training too */
#define HPF_STAGES 2		/* biquads, 4th order */

/*
 * Digital silence, as between receptions: not in the network's training, and
 * its states drift there, which costs 2-3 dB of quality in the first second of
 * the speech that follows. After QUIET_FRAMES of it the network is kept reset.
 */
#define QUIET_LEVEL  1e-8f	/* mean square, -80 dBFS */
#define QUIET_FRAMES 10

static struct {
	struct aa_ns ns;
	struct resampler down, up;
	float hpf[HPF_STAGES][2];
	unsigned int quiet;		/* consecutive frames below QUIET_LEVEL */
} s_rx;

static float s_hpf_b0, s_hpf_a1, s_hpf_a2;	/* b1 = -2 b0, b2 = b0 */

uint32_t
aa_init(const int8_t *model, size_t size, const struct aa_npu_memory *mem)
{
	const float w = 2.0f * 3.14159265358979f * HPF_HZ / 8000.0f;
	const float alpha = sinf(w) / (2.0f * 0.707f), a0 = 1.0f + alpha;

	s_hpf_b0 = 0.5f * (1.0f + cosf(w)) / a0;
	s_hpf_a1 = -2.0f * cosf(w) / a0;
	s_hpf_a2 = (1.0f - alpha) / a0;
	aa_ns_init();
	(void)resampler_init(&s_rx.down, RESAMPLER_DECIMATE, AA_RATIO);
	(void)resampler_init(&s_rx.up, RESAMPLER_INTERPOLATE, AA_RATIO);

	const uint32_t error = aa_npu_init(model, size, mem);

	if (error == 0)
		aa_rx_reset();
	return error;
}

void
aa_rx_reset(void)
{
	aa_ns_reset(&s_rx.ns);
	aa_npu_reset();
	resampler_reset(&s_rx.down);
	resampler_reset(&s_rx.up);
	memset(s_rx.hpf, 0, sizeof(s_rx.hpf));
	s_rx.quiet = 0;
}

/* Transposed direct form II. A tiny offset keeps the state out of the
 * denormal range in silence. */
static void
high_pass(float *x)
{
	for (int s = 0; s < HPF_STAGES; s++) {
		float z0 = s_rx.hpf[s][0], z1 = s_rx.hpf[s][1];

		for (int i = 0; i < AA_NS_FRAME; i++) {
			const float in = x[i] * s_hpf_b0, y = in + z0;

			z0 = z1 - 2.0f * in - s_hpf_a1 * y;
			z1 = in - s_hpf_a2 * y + 1e-20f;
			x[i] = y;
		}
		s_rx.hpf[s][0] = z0;
		s_rx.hpf[s][1] = z1;
	}
}

static float
mean_square(const float *x)
{
	float sum = 0.0f;

	for (int i = 0; i < AA_NS_FRAME; i++)
		sum += x[i] * x[i];
	return sum * (1.0f / AA_NS_FRAME);
}

static int16_t
to_pcm(float v)
{
	v *= 32768.0f;
	v += v >= 0.0f ? 0.5f : -0.5f;
	return v >= 32767.0f ? 32767 : v <= -32768.0f ? -32768 : (int16_t)v;
}

uint32_t
aa_rx_frame(const int16_t *in, int16_t *out, enum aa_strength strength, float input_gain,
	    struct aa_levels *levels)
{
	/* 10^(-dB / 20) */
	static const float floors[] = { 1.0f, 0.501187f, 0.251189f, 0.1f };
	float x[AA_NS_FRAME], features[AA_NS_FEATURES], gains[AA_NS_BANDS];

	for (int i = 0; i < AA_NS_FRAME; i++)
		x[i] = (float)in[i] * (1.0f / 32768.0f);
	high_pass(x);
	levels->in = mean_square(x);

	s_rx.quiet = levels->in < QUIET_LEVEL ? s_rx.quiet + 1 : 0;
	const bool idle = s_rx.quiet >= QUIET_FRAMES;

	if (idle) {
		s_rx.quiet = QUIET_FRAMES;	/* don't wrap */
		aa_npu_reset();
		s_rx.ns.started = false;
	}
	aa_ns_analyze(&s_rx.ns, x, input_gain, features);

	const uint32_t error = idle ? 0 : aa_npu_run(features, gains);

	if (idle || error != 0)
		for (int b = 0; b < AA_NS_BANDS; b++)
			gains[b] = 1.0f;
	aa_ns_synthesize(&s_rx.ns, gains, floors[strength], x);
	levels->out = mean_square(x);
	for (int i = 0; i < AA_NS_FRAME; i++)
		out[i] = to_pcm(x[i]);
	return error;
}

uint32_t
aa_rx_process(int16_t *pcm, size_t stride, enum aa_strength strength, float input_gain,
	      struct aa_levels *levels)
{
	int16_t frame[AA_NS_FRAME];

	(void)resampler_decimate(&s_rx.down, pcm, stride, AA_CODEC_FRAME, frame, 1);

	const uint32_t error = aa_rx_frame(frame, frame, strength, input_gain, levels);

	(void)resampler_interpolate(&s_rx.up, frame, 1, AA_NS_FRAME, pcm, stride);
	return error;
}
