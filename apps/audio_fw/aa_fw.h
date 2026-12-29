/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Adaptive audio in the firmware (CMake option AUDIO_FW_AA): loads the model,
 * runs the receive chain (aa.h) on the speaker's channel with the parameters
 * the ARM set, and publishes its counters.
 */
#ifndef AA_FW_H
#define AA_FW_H

#include <stdint.h>

/** Load the model (bring-up thread, before any audio). On an error the chain
 * stays off, and audio plays unprocessed. */
void aa_fw_init(void);

/** The speaker's track (re)starts: forget earlier audio. Pump thread. */
void aa_fw_rx_restart(void);

/**
 * Process the speaker channel of a codec frame in place, or leave it as it is
 * when noise suppression is off. Pump thread, before the volume.
 *
 * @param frame: codec frame; its left channel is the speaker.
 */
void aa_fw_rx(int16_t *frame);

/** Publish the counters again after diag.h's words were cleared. */
void aa_fw_publish(void);

#endif /* AA_FW_H */
