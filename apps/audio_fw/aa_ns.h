/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Noise suppression, signal side: 8 kHz frames to the network's features, and
 * the network's band gains back to 8 kHz audio. The framing and the features
 * are those the network was trained with (c62-nn, examples/fm_nr/train.py,
 * "bandgru"); change them only together.
 *
 *   frame t: samples [t-1, t] x 160-point sine window, zero-padded to 256 ->
 *   real FFT -> 128 bins (Nyquist dropped) -> energies in 32 triangular bands
 *   -> features: log10(energy + 1e-5), and its change since the last frame
 *   gains, one per band, >= a floor -> interpolated to the bins -> inverse
 *   FFT x sine window -> overlap-add
 *
 * The output is one frame (10 ms) behind the input. Float on the FPU, no
 * libm calls per frame. Portable C: also built on the host (tests/).
 */
#ifndef AA_NS_H
#define AA_NS_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AA_NS_FRAME     80	/* samples per frame, 10 ms at 8 kHz */
#define AA_NS_FFT       256
#define AA_NS_BINS      (AA_NS_FFT / 2)
#define AA_NS_BANDS     32
#define AA_NS_FEATURES  (2 * AA_NS_BANDS)

struct aa_ns {
	bool started;				/* energy_prev is valid */
	float hist[AA_NS_FRAME];		/* the previous frame */
	float overlap[AA_NS_FRAME];		/* second half of the last output window */
	float energy_prev[AA_NS_BANDS];		/* log10 */
	__attribute__((aligned(8))) float spec[AA_NS_FFT];	/* re, im per bin; [1]: Nyquist */
};

/** Compute the shared tables. Call once, before anything else here. */
void aa_ns_init(void);

/**
 * Forget all earlier audio.
 *
 * @param s: state.
 */
void aa_ns_reset(struct aa_ns *s);

/**
 * Take one frame and compute the network's input. Keeps the spectrum for
 * aa_ns_synthesize().
 *
 * @param s: state.
 * @param in: 80 samples, full scale = 1.0.
 * @param input_gain: energy factor (gain squared) for the features only: the
 * network sees the signal that much louder. Doesn't change the output level.
 * @param features: 32 log energies, then their 32 changes.
 */
void aa_ns_analyze(struct aa_ns *s, const float in[AA_NS_FRAME], float input_gain,
		   float features[AA_NS_FEATURES]);

/**
 * Apply band gains to the last analyzed frame.
 *
 * @param s: state.
 * @param gains: one per band, 0 to 1.
 * @param floor: lowest gain applied (0.1: at most 20 dB of suppression).
 * @param out: 80 samples, one frame behind the input.
 */
void aa_ns_synthesize(struct aa_ns *s, const float gains[AA_NS_BANDS], float floor,
		      float out[AA_NS_FRAME]);

#ifdef __cplusplus
}
#endif

#endif /* AA_NS_H */
