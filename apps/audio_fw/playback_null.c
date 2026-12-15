/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Playback backend for AUDIO_FW_TEST_TONE builds: no codec access at all.
 * Consumes the track at the real frame rate (paced by the CPU cycle counter)
 * and discards it, so the transport from the ARM can be tested independently
 * of the DAC.
 */
#include "audio_fw.h"
#include "xos_timer.h"

static uint64_t s_next_due;		/* system cycles at which the next frame is due */
static bool s_was_running;

void
playback_tick(void)
{
	uint64_t now = xos_get_system_cycles();

	if (g_af.track_running && !s_was_running)
		s_next_due = now;
	s_was_running = g_af.track_running;

	if (!g_af.track_running) {
		playback_render(NULL);	/* drains a stopped or flushed track */
		return;
	}
	while (now >= s_next_due) {
		playback_render(NULL);
		s_next_due += xos_msecs_to_cycles(PCM_FRAME_MS);
	}
}

bool
playback_active(void)
{
	return g_af.track_running;
}

int
playback_apply_gains(void)
{
	return 0;
}
