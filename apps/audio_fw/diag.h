/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Diagnostics: the DSP has no console and no debugger in this setup, so state
 * and counters go to words in HiFi4 Data RAM 1, which the ARM's debug port can
 * read (CP 0x5FEBF000 = AP 0x280BF000; see boards/c62/include/c62_diag.h and
 * tools/jlink_diag.sh). Board-level words (boot status, DIAG0, DIAG1) are at
 * +0x00..+0x18; audio_fw's words start at +0xC0, listed below with their AP
 * address. All are zeroed by af_service_init() at boot.
 *
 * Writes are plain stores plus a cache-line writeback (Data RAM 1 is not
 * cached, so this costs a few cycles). Counters are kept by their owner and
 * only mirrored here; several writers never share a word.
 *
 * AUDIO_FW_TRACE (CMake option) adds per-interrupt trace words, off by default.
 */
#ifndef DIAG_H
#define DIAG_H

#include <stdint.h>

#include "c62_diag.h"

enum diag_word {
	/* binder calls (service thread) */
	DW_RPC_COUNT,		/* +C0  calls received */
	DW_RPC_BINDER,		/* +C4  last target binder */
	DW_RPC_FUNC,		/* +C8  last funcID */
	DW_RPC_RESULT,		/* +CC  last status or handle returned */
	DW_STATE,		/* +D0  bits, see DS_* below */
	DW_RATE,		/* +D4  samplingRate (setParameters) */
	DW_CHANNELS,		/* +D8  channels (setParameters) */
	DW_PARAM_COUNT,		/* +DC  setParameters calls */

	/* capture */
	DW_CAP_FRAMES,		/* +E0  frames handed to the ARM */
	DW_CAP_DROPS,		/* +E4  frames dropped, ARM FIFO full */
	DW_ADC_ERR,		/* +E8  setup error: stage << 8 | driver code, 0 = ok */
	DW_ADC_GAINS,		/* +EC  registers: A_L | A_R << 8 | D_L << 16 | D_R << 24 */
	DW_ADC_FAULTS,		/* +F0  FIFO overruns | recovery errors << 16 */
	DW_ADC_RINGS,		/* +F4  DMA rings completed */

	/* playback */
	DW_PLAY_FRAMES,		/* +F8  frames taken from the ARM */
	DW_PLAY_UNDERRUNS,	/* +FC  ARM frame missing after priming (10 ms silence) */
	DW_PLAY_PRIMES,		/* +100 jitter buffer (re)fills: track starts + underruns */
	DW_DAC_ERR,		/* +104 setup error: stage << 8 | driver code, 0 = ok */
	DW_DAC_GAINS,		/* +108 registers: A_L | A_R << 8 | D_L << 16 | D_R << 24 */
	DW_DAC_FAULTS,		/* +10C FIFO underruns | recovery errors << 16 */
	DW_DAC_RINGS,		/* +110 DMA rings completed */
	DW_DAC_STANDBYS,	/* +114 standby entries */
	DW_DAC_VOLUME,		/* +118 effective volume, 4.12: left << 16 | right */

	/* scheduler, transport, faults */
	DW_PUMP_TICKS,		/* +11C 10 ms ticks processed */
	DW_MBX_WITHDRAWN,	/* +120 CP->AP messages withdrawn | bit 31: AP lost now */
	DW_FAULT_CODE,		/* +124 enum fault_code, 0 = none (fault.h) */
	DW_FAULT_INFO0,		/* +128 fault details, see fault.h */
	DW_FAULT_INFO1,		/* +12C */
	DW_FAULT_INFO2,		/* +130 */

	/* AUDIO_FW_TRACE only */
	DW_TRACE_ADC_ISR,	/* +134 ADC callbacks */
	DW_TRACE_ADC_EVT,	/* +138 last ADC event | last driver result << 16 */
	DW_TRACE_DAC_ISR,	/* +13C DAC callbacks */
	DW_TRACE_DAC_EVT,	/* +140 last DAC event | last driver result << 16 */

	/* stream formats: rate in Hz | enum stream_channels << 24 */
	DW_RECORD_FORMAT,	/* +144 set at openRecord */
	DW_TRACK0_FORMAT,	/* +148 set at createTrack, track on ICStream 0 */
	DW_TRACK1_FORMAT,	/* +14C set at createTrack, track on ICStream 1 */

	/* AUDIO_FW_TRACE only: CPU cycles of the pump's work per tick (after the wakeup) */
	DW_TRACE_PUMP_CYCLES,	/* +150 last tick */
	DW_TRACE_PUMP_MAX,	/* +154 most since boot */

	/* AUDIO_FW_RESAMPLER_BENCH only (test hook): CPU cycles per 10 ms of one channel,
	 * measured once after bring-up; the CPU clock to compare them with */
	DW_BENCH_CPU_HZ,	/* +158 */
	DW_BENCH_DECIMATE_2,	/* +15C 48 -> 24 kHz */
	DW_BENCH_DECIMATE_3,	/* +160 48 -> 16 kHz */
	DW_BENCH_DECIMATE_6,	/* +164 48 ->  8 kHz */
	DW_BENCH_INTERPOLATE_2,	/* +168 24 -> 48 kHz */
	DW_BENCH_INTERPOLATE_3,	/* +16C 16 -> 48 kHz */
	DW_BENCH_INTERPOLATE_6,	/* +170  8 -> 48 kHz */
	DW_BENCH_MAX_ERROR,	/* +174 largest difference from a double-precision reference, LSB */

	/* AUDIO_FW_AA only: receive noise suppression (aa_fw.c) */
	DW_AA_INIT,		/* +178 1: model loaded, else the error, step << 16 | detail (aa_npu.c) */
	DW_AA_FRAMES,		/* +17C frames processed */
	DW_AA_FAULTS,		/* +180 frames the network failed on (played without suppression) */
	DW_AA_CYCLES,		/* +184 CPU cycles of the last frame, resampling included */
	DW_AA_CYCLES_MAX,	/* +188 most since boot */
	DW_AA_LEVEL_IN,		/* +18C level at the network's input, 0.1 dBFS, signed, ~1 s average */
	DW_AA_LEVEL_OUT,	/* +190 the same at its output */
	DW_AA_FORCE,		/* +194 written by a debugger: 0x5A00 | strength (0-3) overrides the
				 * ARM's parameters; 0: no override */
	/* AUDIO_FW_AA_BENCH only (test hook), measured once at bring-up */
	DW_AA_BENCH_CYCLES,	/* +198 mean per frame, the part at 8 kHz */
	DW_AA_BENCH_CHAIN,	/* +19C one frame of the whole chain */
	DW_AA_BENCH_DIFFER,	/* +1A0 output samples that differ from the host's */
	DW_AA_BENCH_MAX_ERROR,	/* +1A4 largest difference, LSB */

	DW_COUNT
};

/* DW_STATE bits */
#define DS_RECORD_RUNNING  (1u << 0)
#define DS_TRACK_RUNNING   (1u << 1)	/* track 0; track 1 << DS_TRACK_SHIFT */
#define DS_RECORD_ALIVE    (1u << 2)
#define DS_TRACK_ALIVE     (1u << 3)	/* track 0; track 1 << DS_TRACK_SHIFT */
#define DS_TRACK_SHIFT     8

#define DIAG_WORDS_OFFSET  0xC0u

static inline void
diag_set(enum diag_word w, uint32_t val)
{
	uint32_t a = C62_DIAG_MIRROR_BASE + DIAG_WORDS_OFFSET + 4u * (uint32_t)w;

	*(volatile uint32_t *)a = val;
	__asm__ volatile("dhwb %0, 0\n\tdsync" ::"r"(a) : "memory");
}

/* Read back a word: for the ones a debugger writes. */
static inline uint32_t
diag_get(enum diag_word w)
{
	return *(volatile uint32_t *)(C62_DIAG_MIRROR_BASE + DIAG_WORDS_OFFSET + 4u * (uint32_t)w);
}

/* Trace words: written only with AUDIO_FW_TRACE; the value is still evaluated,
 * so counters passed in keep counting either way. */
#ifdef AUDIO_FW_TRACE
#define diag_trace(w, val) diag_set((w), (val))
#else
#define diag_trace(w, val) ((void)(val))
#endif

#endif /* DIAG_H */
