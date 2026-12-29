/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Adaptive audio in the firmware: see aa_fw.h.
 *
 * The network runs inside the pump: about 45k cycles of a 10 ms frame's
 * 3,000,000, too little to be worth a thread and the frame of delay its
 * hand-over would add. The pump is the NPU's only user once audio runs.
 */
#include <math.h>
#include <string.h>

#include "ClockManager.h"
#include "aa.h"
#include "aa_fw.h"
#include "audio_fw.h"
#include "diag.h"
#include "luna.h"

/* HiFi4 Data RAM 1, the part boards/c62/c62_dsp.ld leaves to the application. */
#define NPU_MEMORY       ((int8_t *)0x5FE00000u)
#define NPU_MEMORY_SIZE  (640u * 1024u)
#define OTHER_MEMORY_SIZE  (16u * 1024u)

/* DW_AA_FORCE: 0x5A00 | strength */
#define FORCE_MASK   0xFFFFFF00u
#define FORCE_MAGIC  0x00005A00u

extern const int8_t aa_model[], aa_model_end[];		/* aa_data.S, from CMakeLists.txt */

static __attribute__((aligned(64))) int8_t s_other_memory[OTHER_MEMORY_SIZE];

static bool s_loaded;
static bool s_active;		/* the last frame went through the chain */
static int32_t s_gain_db10;	/* input gain s_gain was computed from */
static float s_gain = 1.0f;
static float s_level_in, s_level_out;	/* mean squares, smoothed over about 1 s */
static uint32_t s_init_error, s_faults, s_frames, s_cycles_max;

#ifdef AUDIO_FW_AA_BENCH
static uint32_t s_bench_cycles, s_bench_chain_cycles, s_bench_max_error, s_bench_differ;
#endif

/* ---- what Thinker and its NPU library need from the platform --------------- */

/* Cadence's C library has vectorized memset and memcpy under these names. */
#if !defined(__XCC__)
void *__vec_memset(void *d, int c, size_t n);
void *__vec_memcpy(void *d, const void *s, size_t n);

void *
__vec_memset(void *d, int c, size_t n)
{
	return memset(d, c, n);
}

void *
__vec_memcpy(void *d, const void *s, size_t n)
{
	return memcpy(d, s, n);
}
#endif

/*
 * Copies between PSRAM and the NPU's memory. The SDK's opicpy does them by
 * DMA; the few bytes per frame this model moves aren't worth sharing the DMA
 * controller with the codec, so the CPU copies. Data RAM 1 isn't cached.
 */
void dma_cpy_async(int chn, void *dst, void *src, int32_t size);
void dma_wait_complete(int chn);
void opi_psram_cpy_out(void *dst, void *src, int32_t size);

void
dma_cpy_async(int chn, void *dst, void *src, int32_t size)
{
	(void)chn;
	memcpy(dst, src, (size_t)size);
}

void
dma_wait_complete(int chn)
{
	(void)chn;
}

void
opi_psram_cpy_out(void *dst, void *src, int32_t size)
{
	memcpy(dst, src, (size_t)size);
}

/* ---- self-test --------------------------------------------------------------- */

#ifdef AUDIO_FW_AA_BENCH
/*
 * Test hook: the 8 kHz part on recorded frames, against what the same code
 * gave on the host with Thinker's x86 executor (c62-nn, check_dsp.py), and
 * its cost. The FPU and the host's may round differently, so a few samples may
 * differ by an LSB or, where a feature falls on a rounding edge, by more.
 */
extern const int16_t aa_bench_in[], aa_bench_in_end[], aa_bench_ref[];

static void
bench(void)
{
	static int16_t wide[CODEC_FRAME_VALUES];
	const size_t frames = (size_t)(aa_bench_in_end - aa_bench_in) / AA_NS_FRAME;
	int16_t out[AA_NS_FRAME];
	struct aa_levels levels;
	uint32_t cycles = 0;

	for (size_t f = 0; f < frames; f++) {
		const int16_t *ref = aa_bench_ref + f * AA_NS_FRAME;
		const uint32_t start = xos_get_ccount();

		(void)aa_rx_frame(aa_bench_in + f * AA_NS_FRAME, out, AA_NS_20DB, 1.0f, &levels);
		cycles += xos_get_ccount() - start;
		for (int i = 0; i < AA_NS_FRAME; i++) {
			const uint32_t d = (uint32_t)(out[i] > ref[i] ? out[i] - ref[i]
								      : ref[i] - out[i]);

			s_bench_differ += d != 0;
			s_bench_max_error = d > s_bench_max_error ? d : s_bench_max_error;
		}
	}
	s_bench_cycles = cycles / frames;

	for (int i = 0; i < CODEC_FRAME_VALUES; i++)
		wide[i] = aa_bench_in[i];
	aa_rx_reset();
	(void)aa_rx_process(wide, CODEC_CHANNELS, AA_NS_20DB, 1.0f, &levels);	/* warm caches */
	const uint32_t start = xos_get_ccount();
	(void)aa_rx_process(wide, CODEC_CHANNELS, AA_NS_20DB, 1.0f, &levels);
	s_bench_chain_cycles = xos_get_ccount() - start;
	aa_rx_reset();
}
#endif

/* ---- the chain ----------------------------------------------------------------- */

void
aa_fw_init(void)
{
	const struct aa_npu_memory mem = {
		.npu = NPU_MEMORY,
		.npu_size = NPU_MEMORY_SIZE,
		.other = s_other_memory,
		.other_size = sizeof(s_other_memory),
	};

	/* main() has started the NPU's clock and released its reset. */
	luna_init();
	s_init_error = aa_init(aa_model, (size_t)(aa_model_end - aa_model), &mem);
	s_loaded = s_init_error == 0;
#ifdef AUDIO_FW_AA_BENCH
	if (s_loaded)
		bench();
#endif
}

void
aa_fw_publish(void)
{
	diag_set(DW_AA_INIT, s_loaded ? 1 : s_init_error);
#ifdef AUDIO_FW_AA_BENCH
	diag_set(DW_AA_BENCH_CYCLES, s_bench_cycles);
	diag_set(DW_AA_BENCH_CHAIN, s_bench_chain_cycles);
	diag_set(DW_AA_BENCH_DIFFER, s_bench_differ);
	diag_set(DW_AA_BENCH_MAX_ERROR, s_bench_max_error);
#endif
}

void
aa_fw_rx_restart(void)
{
	if (s_loaded)
		aa_rx_reset();
}

/* The strength to apply now: the ARM's parameters, or a debugger's override. */
static enum aa_strength
strength(void)
{
	const uint32_t force = diag_get(DW_AA_FORCE);
	int32_t s = g_af.aa_enable ? g_af.aa_ns_rx : 0;

	if ((force & FORCE_MASK) == FORCE_MAGIC)
		s = (int32_t)(force & ~FORCE_MASK);
	return s <= 0 ? AA_NS_OFF : s >= AA_NS_20DB ? AA_NS_20DB : (enum aa_strength)s;
}

/* Tenths of a dB relative to full scale (mean square 1.0), -1000 for silence. */
static int32_t
db10(float mean_square)
{
	return mean_square > 1e-10f ? (int32_t)(100.0f * log10f(mean_square)) : -1000;
}

void
aa_fw_rx(int16_t *frame)
{
	const enum aa_strength s = s_loaded ? strength() : AA_NS_OFF;
	struct aa_levels levels;

	if (s == AA_NS_OFF) {
		s_active = false;
		return;
	}
	const uint32_t start = xos_get_ccount();

	if (!s_active) {		/* just switched on */
		aa_rx_reset();
		s_active = true;
	}
	const int32_t gain = g_af.aa_ns_rx_gain;

	if (gain != s_gain_db10) {
		s_gain = powf(10.0f, (float)gain * 0.01f);	/* an energy: dB / 10 */
		s_gain_db10 = gain;
	}
	if (aa_rx_process(frame, CODEC_CHANNELS, s, s_gain, &levels) != 0)
		diag_set(DW_AA_FAULTS, ++s_faults);

	const uint32_t cycles = xos_get_ccount() - start;

	diag_set(DW_AA_CYCLES, cycles);
	if (cycles > s_cycles_max)
		diag_set(DW_AA_CYCLES_MAX, s_cycles_max = cycles);
	diag_set(DW_AA_FRAMES, ++s_frames);
	s_level_in += (levels.in - s_level_in) * 0.01f;
	s_level_out += (levels.out - s_level_out) * 0.01f;
	if (s_frames % 50 == 0) {
		diag_set(DW_AA_LEVEL_IN, (uint32_t)db10(s_level_in));
		diag_set(DW_AA_LEVEL_OUT, (uint32_t)db10(s_level_out));
	}
}
