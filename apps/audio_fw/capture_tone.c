/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Capture backend for AUDIO_FW_TEST_TONE builds: no codec access at all. While
 * the record runs, produces a 1 kHz sine on both channels at the real frame
 * rate (paced by the CPU cycle counter), so the transport to the ARM can be
 * tested independently of the ADC.
 */
#include "audio_fw.h"
#include "xos_timer.h"

/* 1 kHz at 48 kHz: 48 samples per period, 10 whole periods per frame. */
#define TONE_PERIOD 48
_Static_assert(PCM_FRAME_SAMPLES % TONE_PERIOD == 0, "the tone must be continuous across frames");

static const int16_t s_sine[TONE_PERIOD] = {
	0, 1069, 2120, 3135, 4096, 4987, 5793, 6499,
	7094, 7568, 7913, 8122, 8192, 8122, 7913, 7568,
	7094, 6499, 5793, 4987, 4096, 3135, 2120, 1069,
	0, -1069, -2120, -3135, -4096, -4987, -5793, -6499,
	-7094, -7568, -7913, -8122, -8192, -8122, -7913, -7568,
	-7094, -6499, -5793, -4987, -4096, -3135, -2120, -1069,
};

static int16_t s_frame[PCM_FRAME_VALUES];
static volatile bool s_running;
static uint64_t s_next_due;		/* system cycles at which the next frame is ready */

int
capture_start(void)
{
	for (int i = 0; i < PCM_FRAME_SAMPLES; i++)
		s_frame[2 * i] = s_frame[2 * i + 1] = s_sine[i % TONE_PERIOD];
	s_next_due = xos_get_system_cycles() + xos_msecs_to_cycles(PCM_FRAME_MS);
	s_running = true;
	return 0;
}

void
capture_stop(void)
{
	s_running = false;
}

int
capture_apply_gains(void)
{
	return 0;
}

const int16_t *
capture_take(void)
{
	if (!s_running || xos_get_system_cycles() < s_next_due)
		return NULL;
	s_next_due += xos_msecs_to_cycles(PCM_FRAME_MS);
	return s_frame;
}
