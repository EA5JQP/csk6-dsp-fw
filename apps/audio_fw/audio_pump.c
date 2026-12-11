/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * The pump: the one thread that moves audio. Every 10 ms (a periodic XOS
 * timer posting a semaphore) it
 *   1. hands every finished capture frame to the ARM (capture_take ->
 *      capture_stream_put), while the record runs;
 *   2. lets the playback backend refill what the DAC has played
 *      (playback_tick -> playback_render).
 * It runs at the highest thread priority, so a busy service thread cannot
 * delay it; all frame copies happen here, never in interrupt context.
 *
 * The timer runs only while there is work: pump_kick() starts it (record or
 * track start), and the pump stops it once no record or track runs and the
 * playback backend is idle (DAC standby). In between the CP sleeps in the XOS
 * idle thread (waiti) apart from the system tick.
 */
#include "audio_fw.h"
#include "diag.h"
#include "xos_timer.h"

static XosTimer s_timer;
static XosSem s_tick;
static bool s_ticking;		/* timer running; changed with interrupts masked */
static uint32_t s_ticks;
static uint32_t s_max_cycles;

static void
timer_expired(void *arg)
{
	(void)arg;
	xos_sem_put(&s_tick);
}

void
pump_init(void)
{
	xos_sem_create(&s_tick, XOS_SEM_WAIT_PRIORITY, 0);
	xos_timer_init(&s_timer);
}

void
pump_kick(void)
{
	uint32_t ps = xos_disable_interrupts();

	if (!s_ticking) {
		s_ticking = true;
		xos_timer_start(&s_timer, xos_msecs_to_cycles(FRAME_MS), XOS_TIMER_PERIODIC,
				timer_expired, NULL);
	}
	xos_restore_interrupts(ps);
}

/*
 * Stop the timer if nothing needs it. Masking interrupts orders this against
 * pump_kick(): the service thread sets record_running / track[].running before kicking,
 * so either this check sees the new state, or the kick comes after the stop
 * and restarts the timer.
 */
static void
stop_if_idle(void)
{
	uint32_t ps = xos_disable_interrupts();

	if (s_ticking && !g_af.record_running && !tracks_running() && !playback_active()) {
		s_ticking = false;
		xos_timer_stop(&s_timer);
	}
	xos_restore_interrupts(ps);
}

int32_t
audio_pump_task(void *arg, int32_t unused)
{
	(void)arg;
	(void)unused;

	for (;;) {
		const int16_t *frame;

		xos_sem_get(&s_tick);
		uint32_t start = xos_get_ccount();

		diag_set(DW_PUMP_TICKS, ++s_ticks);

		while ((frame = capture_take()) != NULL)
			if (g_af.record_running)
				(void)capture_stream_put(frame);	/* drops are counted inside */

		playback_tick();

		diag_set(DW_MBX_WITHDRAWN, urpc_mbox_server_withdrawn());

		uint32_t cycles = xos_get_ccount() - start;

		diag_trace(DW_TRACE_PUMP_CYCLES, cycles);
		if (cycles > s_max_cycles)
			diag_trace(DW_TRACE_PUMP_MAX, s_max_cycles = cycles);
		stop_if_idle();
	}
	return 0;
}
