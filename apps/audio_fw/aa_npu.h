/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Noise suppression, network side: one recurrent model on the NPU through
 * ListenAI's Thinker executor, one 10 ms frame per call, its states carried
 * from call to call. The model is the one packed by c62-nn (train.py,
 * "bandgru"): input "x" of AA_NS_FEATURES int8, states "sK_in" / "sK_out",
 * and a result of AA_NS_BANDS int8, the band gains before the sigmoid.
 *
 * One model, one user: call from a single thread at a time. Portable C, given
 * Thinker's x86 library: c62-nn's check_dsp.py runs it on the host.
 */
#ifndef AA_NPU_H
#define AA_NPU_H

#include <stddef.h>
#include <stdint.h>

#include "aa_ns.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Memory the model works in: NPU-reachable (Data RAM 1 on the DSP) and any. */
struct aa_npu_memory {
	int8_t *npu;		/* 64-byte aligned */
	size_t npu_size;
	int8_t *other;		/* 64-byte aligned */
	size_t other_size;
};

/**
 * Load the model.
 *
 * @param model: the packed model; stays in use.
 * @param size: its size in bytes.
 * @param mem: working memory; stays in use.
 * @return 0, or an error: step << 16 | detail (Thinker's status, a size, ...).
 */
uint32_t aa_npu_init(const int8_t *model, size_t size, const struct aa_npu_memory *mem);

/** Clear the states, as at the start of a reception. */
void aa_npu_reset(void);

/**
 * Run the network on one frame.
 *
 * @param features: from aa_ns_analyze().
 * @param gains: band gains, 0 to 1.
 * @return 0, or an error as aa_npu_init()'s; gains are not valid then.
 */
uint32_t aa_npu_run(const float features[AA_NS_FEATURES], float gains[AA_NS_BANDS]);

#ifdef __cplusplus
}
#endif

#endif /* AA_NPU_H */
