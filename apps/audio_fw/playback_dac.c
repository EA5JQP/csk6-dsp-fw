/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Playback backend: DAC01 (left = speaker, right = BK4819 TX audio), 48 kHz,
 * 16-bit, interleaved stereo.
 *
 * Setup, in the driver's required order:
 *   DAC_Initialize -> PowerControl(FULL) -> Control -> SetVolume -> SetMute(0)
 * 48 kHz needs oversampling 125 (driver table) and runs from the 24 MHz
 * crystal; no audio PLL. The DAC stays powered once set up, like in the stock
 * firmware.
 *
 * The DAC's DMA is the playback clock. One transfer covers a ring of
 * CODEC_RING_FRAMES frames in shared SRAM and is re-armed from the completion
 * callback once per ring (see capture_adc.c). Each pump tick, the frames the
 * DMA has finished are refilled through playback_render(), so the data the DAC
 * plays was rendered (CODEC_RING_FRAMES - 1) frames earlier.
 *
 * Owned by the pump thread alone (playback_tick); the interrupt callback only
 * re-arms the ring and recovers from FIFO underruns. State machine:
 *
 *   UNCONFIGURED --track starts--> RUNNING (after one-time setup)
 *   IDLE         --track starts--> RUNNING
 *   RUNNING      --no track for DAC_STANDBY_MS--> STOPPING (ring not re-armed)
 *   STOPPING     --ring completes (interrupt)--> IDLE
 *   STOPPING     --track starts--> RUNNING (standby cancelled)
 *
 * Standby lets the last ring play out instead of aborting the DMA: aborting
 * waits for the DMA FIFO to drain, which hangs if a FIFO underrun has just
 * switched the APC channel off.
 *
 * The APC driver does no cache maintenance for memory-to-peripheral DMA: every
 * frame is written back from the cache before the DMA can reach it.
 */
#include <string.h>

#include "audio_fw.h"
#include "diag.h"

#include "Driver_DAC.h"

#define RING_VALUES (CODEC_RING_FRAMES * CODEC_FRAME_VALUES)
_Static_assert(RING_VALUES <= 4095, "the playback ring must fit one DMA block (4095 items)");

#define STANDBY_FRAMES (DAC_STANDBY_MS / FRAME_MS)

SHARE_SRAM static int16_t s_ring[CODEC_RING_FRAMES][CODEC_FRAME_VALUES];

enum dac_state {
	DAC_UNCONFIGURED,
	DAC_IDLE,
	DAC_RUNNING,
	DAC_STOPPING,
};

static volatile enum dac_state s_state;	/* written by the pump and (STOPPING -> IDLE) the ISR */
static uint32_t s_refill;		/* next ring frame to refill */
static uint32_t s_idle_frames;		/* frames played with no track running */
static uint32_t s_underruns, s_errors, s_rings, s_standbys, s_callbacks;

static void *
dac(void)
{
	return DAC01();
}

/* Ring frame the DMA is reading now. */
static uint32_t
dma_frame(void)
{
	uint32_t offset = DAC_DmaAddr(dac()) - (uint32_t)s_ring;

	return offset / CODEC_FRAME_BYTES % CODEC_RING_FRAMES;
}

static int32_t
start_ring(void)
{
	return DAC_Send(dac(), (const uint32_t *)s_ring, RING_VALUES, DAC_BMP_STEREO,
			DAC_TX_FLAG_START_NOW);
}

/* Driver callback, interrupt context. */
static void
dac_event(uint32_t event, uint32_t user)
{
	int32_t ret = CSK_DRIVER_OK;

	(void)user;
	if (event & CSK_DAC_EVENT_SEND_COMPLETE) {
		s_rings++;
		if (s_state == DAC_RUNNING)
			ret = start_ring();
		else if (s_state == DAC_STOPPING)
			s_state = DAC_IDLE;
	}
	/*
	 * On a TX FIFO underrun the APC driver switches the channel off and drops
	 * its DMA request (apc_irq_handler), so the pending transfer would never
	 * complete. Switching the channel back on resumes it.
	 */
	if ((event & (CSK_DAC_EVENT_TX_FIFO_UNDERRUN | CSK_DAC_EVENT_OTHER_ERROR)) &&
	    (s_state == DAC_RUNNING || s_state == DAC_STOPPING)) {
		s_underruns++;
		ret = DAC_Enable(dac(), DAC_BMP_STEREO, 0);
	}
	if (ret != CSK_DRIVER_OK)
		s_errors++;

	diag_set(DW_DAC_FAULTS, (s_underruns & 0xFFFFu) | s_errors << 16);
	diag_set(DW_DAC_RINGS, s_rings);
	diag_trace(DW_TRACE_DAC_ISR, ++s_callbacks);
	diag_trace(DW_TRACE_DAC_EVT, (event & 0xFFFFu) | (uint32_t)ret << 16);
}

static int
clamp(int v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

int
playback_apply_gains(void)
{
	if (s_state == DAC_UNCONFIGURED)
		return 0;

	uint32_t a_l = DAC_GAIN_A_VAL(clamp(g_af.dac_gain_a[0], DAC_GAIN_A_MIN_DB, DAC_GAIN_A_MAX_DB));
	uint32_t a_r = DAC_GAIN_A_VAL(clamp(g_af.dac_gain_a[1], DAC_GAIN_A_MIN_DB, DAC_GAIN_A_MAX_DB));
	uint32_t d_l = DAC_GAIN_D_VAL(clamp(g_af.dac_gain_d[0], DAC_GAIN_D_MIN_DB, DAC_GAIN_D_MAX_DB));
	uint32_t d_r = DAC_GAIN_D_VAL(clamp(g_af.dac_gain_d[1], DAC_GAIN_D_MIN_DB, DAC_GAIN_D_MAX_DB));

	diag_set(DW_DAC_GAINS, a_l | a_r << 8 | d_l << 16 | d_r << 24);
	return DAC_SetVolume(dac(), a_l | a_r << 16, d_l | d_r << 16,
			     DAC_VOL_FLAG_A_LEFT | DAC_VOL_FLAG_A_RIGHT |
			     DAC_VOL_FLAG_D_LEFT | DAC_VOL_FLAG_D_RIGHT);
}

/* One-time setup. Returns 0 or stage << 8 | (driver error & 0xFF). */
static int32_t
configure(void)
{
	int32_t ret;

	if ((ret = DAC_Initialize(dac(), dac_event, 0, DAC_BMP_STEREO, 0,
				  DAC_USE_16BITS)) != CSK_DRIVER_OK)
		return 0x100 | (ret & 0xFF);
	if ((ret = DAC_PowerControl(dac(), CSK_POWER_FULL)) != CSK_DRIVER_OK)
		return 0x200 | (ret & 0xFF);
	if ((ret = DAC_Control(dac(), CSK_DAC_SR_48KHZ | CSK_DAC_OSR_125 |
				      CSK_DAC_TXCFG_STEREO_SRC_STEREO, 0)) != CSK_DRIVER_OK)
		return 0x300 | (ret & 0xFF);
	s_state = DAC_IDLE;
	if ((ret = playback_apply_gains()) != CSK_DRIVER_OK)
		return 0x400 | (ret & 0xFF);
	if ((ret = DAC_SetMute(dac(), 0, DAC_BMP_STEREO)) != CSK_DRIVER_OK)
		return 0x500 | (ret & 0xFF);
	return 0;
}

/* IDLE -> RUNNING, starting from a silent ring. Returns 0 or an error code. */
static int32_t
start(void)
{
	memset(s_ring, 0, sizeof(s_ring));
	xthal_dcache_region_writeback(s_ring, sizeof(s_ring));
	s_refill = 0;
	s_idle_frames = 0;
	s_state = DAC_RUNNING;

	int32_t ret = start_ring();

	if (ret != CSK_DRIVER_OK) {
		s_state = DAC_IDLE;
		return 0x600 | (ret & 0xFF);
	}
	return 0;
}

/* Refill every ring frame the DMA has finished since the last tick. */
static void
refill(void)
{
	uint32_t playing = dma_frame();

	while (s_refill != playing) {
		int16_t *frame = s_ring[s_refill];

		playback_render(frame);
		xthal_dcache_region_writeback(frame, CODEC_FRAME_BYTES);
		s_refill = (s_refill + 1) % CODEC_RING_FRAMES;
		s_idle_frames = g_af.track_running ? 0 : s_idle_frames + 1;
	}
}

void
playback_tick(void)
{
	if (g_af.track_running && s_state == DAC_STOPPING) {
		/* Cancel the standby, atomically with the interrupt's STOPPING -> IDLE. */
		uint32_t ps = xos_disable_interrupts();

		if (s_state == DAC_STOPPING)
			s_state = DAC_RUNNING;
		xos_restore_interrupts(ps);
	}
	if (g_af.track_running && (s_state == DAC_UNCONFIGURED || s_state == DAC_IDLE)) {
		int32_t err = s_state == DAC_UNCONFIGURED ? configure() : 0;

		if (err == 0)
			err = start();
		diag_set(DW_DAC_ERR, (uint32_t)err);
	}

	switch (s_state) {
	case DAC_RUNNING:
		refill();
#ifdef DAC_STANDBY_STRESS_FRAMES
		/* Test hook: force a standby every N frames even while a track runs,
		 * so the STOPPING -> RUNNING (cancel) and STOPPING -> IDLE -> RUNNING
		 * (restart) transitions run constantly under load. */
		static uint32_t s_stress;
		if (++s_stress >= DAC_STANDBY_STRESS_FRAMES) {
			s_stress = 0;
			s_idle_frames = STANDBY_FRAMES;
		}
#endif
		if (s_idle_frames >= STANDBY_FRAMES) {
			s_state = DAC_STOPPING;	/* the interrupt completes it */
			diag_set(DW_DAC_STANDBYS, ++s_standbys);
		}
		break;
	case DAC_STOPPING:
		refill();		/* keeps rendering silence while the ring plays out */
		break;
	default:
		playback_render(NULL);	/* no output: still drain/flush the stream */
		break;
	}
}

bool
playback_active(void)
{
	return s_state == DAC_RUNNING || s_state == DAC_STOPPING;
}
