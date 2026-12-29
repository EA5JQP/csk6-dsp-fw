/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Adaptive audio, receive chain (c62-nn, docs/adaptive_audio.md, F3): neural
 * noise suppression on what the speaker plays.
 *
 *   48 kHz -> 8 kHz -> 300 Hz high-pass -> noise suppression -> 48 kHz
 *
 * It works on one codec channel at 48 kHz, whatever the stream's format. The
 * delay is 15 ms: 5 in the two resamplers, 10 in the overlap-add. Portable C;
 * the firmware side (parameters, counters) is aa_fw.c.
 */
#ifndef AA_H
#define AA_H

#include "aa_npu.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AA_RATIO 6			/* 48 kHz to the 8 kHz of the processing */
#define AA_CODEC_FRAME (AA_NS_FRAME * AA_RATIO)

/* Suppression strength: the most any band is attenuated. */
enum aa_strength {
	AA_NS_OFF,			/* the caller skips the chain */
	AA_NS_6DB,
	AA_NS_12DB,
	AA_NS_20DB,
};

struct aa_levels {			/* mean squares of the last frame at 8 kHz */
	float in, out;			/* full scale sine = 0.5 */
};

/** Load the model and set up the chain: as aa_npu_init(). */
uint32_t aa_init(const int8_t *model, size_t size, const struct aa_npu_memory *mem);

/** Forget all earlier audio: at the start of a stream. */
void aa_rx_reset(void);

/**
 * The part at 8 kHz: high-pass and noise suppression of one 10 ms frame.
 *
 * @param in, out: 80 samples; may be the same.
 * @param strength: not AA_NS_OFF.
 * @param input_gain: see aa_ns_analyze().
 * @param levels: set to the frame's levels.
 * @return 0, or an error of aa_npu_run(); the frame is then only high-passed.
 */
uint32_t aa_rx_frame(const int16_t *in, int16_t *out, enum aa_strength strength,
		     float input_gain, struct aa_levels *levels);

/**
 * The whole chain on 10 ms of one codec channel, in place.
 *
 * @param pcm: AA_CODEC_FRAME samples, `stride` values apart.
 */
uint32_t aa_rx_process(int16_t *pcm, size_t stride, enum aa_strength strength,
		       float input_gain, struct aa_levels *levels);

#ifdef __cplusplus
}
#endif

#endif /* AA_H */
