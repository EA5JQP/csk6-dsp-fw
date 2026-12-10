/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Capture backend: ADC01, the always-on codec (left = microphone, right =
 * BK4819 RX audio), 48 kHz, 16-bit, interleaved stereo.
 *
 * Setup, in the driver's required order (Control needs the ADC powered):
 *   ADC_PDM_Initialize -> PowerControl(FULL) -> Control -> SetVolume ->
 *   SetMute(0)
 * 48 kHz with oversampling 250 runs from the 24 MHz crystal (ADC01 supports
 * no other main clock); no audio PLL. HPF1 (DC block) on, HPF2 off, as
 * OpenRTX wants (it also clears HPF2 itself after every record start, in
 * disableAdcHpf2(), and checks that the ADC is enabled: so capture_start()
 * runs synchronously inside the record START call). The ADC stays powered
 * once set up, like in the stock firmware.
 *
 * DMA: one transfer over a ring of CODEC_RING_FRAMES frames in shared SRAM,
 * re-armed from the completion callback (DMA interrupt) once per ring. The
 * codec FIFO holds 16 samples (~170 us); re-arming takes driver time inside
 * the interrupt, so it is done once per ring rather than once per frame.
 * The pump finds finished frames from the DMA's current destination address.
 *
 * Threads: capture_start/stop run in the service thread, capture_take in the
 * pump (higher priority), the callback in interrupt context. Ordering of the
 * s_running writes (set after the ring is reset, cleared before the DMA is
 * stopped) keeps capture_take from ever seeing a half-initialized ring.
 */
#include "audio_fw.h"
#include "diag.h"

#include "Driver_ADC_PDM.h"

#define RING_VALUES (CODEC_RING_FRAMES * CODEC_FRAME_VALUES)
_Static_assert(RING_VALUES <= 4095, "the capture ring must fit one DMA block (4095 items)");

SHARE_SRAM static int16_t s_ring[CODEC_RING_FRAMES][CODEC_FRAME_VALUES];

static bool s_configured;		/* setup done (stays so: ADC stays powered) */
static volatile bool s_running;		/* DMA ring active */
static uint32_t s_next;			/* next ring frame capture_take() returns */
static uint32_t s_overruns, s_errors, s_rings, s_callbacks;

static void *
adc(void)
{
	return ADC_PDM01();
}

/* Ring frame the DMA is writing now. */
static uint32_t
dma_frame(void)
{
	uint32_t offset = ADC_PDM_DmaAddr(adc()) - (uint32_t)s_ring;

	return offset / CODEC_FRAME_BYTES % CODEC_RING_FRAMES;
}

static int32_t
start_ring(void)
{
	return ADC_PDM_Receive(adc(), (uint32_t *)s_ring, RING_VALUES, ADC_PDM_BMP_STEREO,
			       ADC_PDM_RX_FLAG_START_NOW);
}

/* Driver callback, interrupt context. */
static void
adc_event(uint32_t event, uint32_t user)
{
	int32_t ret = CSK_DRIVER_OK;

	(void)user;
	if ((event & CSK_ADCPDM_EVENT_RECEIVE_COMPLETE) && s_running) {
		ret = start_ring();
		s_rings++;
	}
	/*
	 * On an RX FIFO overrun the APC driver switches the channel off and
	 * drops its DMA request (apc_irq_handler), so the pending transfer would
	 * never complete. Switching the channel back on resumes it; a few
	 * samples are lost. (ADC_PDM_Abort() is no option here: it waits for the
	 * DMA FIFO to drain, which a switched-off channel never does.)
	 */
	if ((event & (CSK_ADCPDM_EVENT_RX_FIFO_OVERRUN | CSK_ADCPDM_EVENT_OTHER_ERROR)) && s_running) {
		s_overruns++;
		ret = ADC_PDM_Enable(adc(), ADC_PDM_BMP_STEREO);
	}
	if (ret != CSK_DRIVER_OK)
		s_errors++;

	diag_set(DW_ADC_FAULTS, (s_overruns & 0xFFFFu) | s_errors << 16);
	diag_set(DW_ADC_RINGS, s_rings);
	diag_trace(DW_TRACE_ADC_ISR, ++s_callbacks);
	diag_trace(DW_TRACE_ADC_EVT, (event & 0xFFFFu) | (uint32_t)ret << 16);
}

static int
clamp(int v, int lo, int hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

int
capture_apply_gains(void)
{
	if (!s_configured)
		return 0;

	uint32_t a_l = ADC_PDM_GAIN_A_VAL(clamp(g_af.adc_gain_a[0], ADC_PDM_GAIN_A_MIN_DB, ADC_PDM_GAIN_A_MAX_DB));
	uint32_t a_r = ADC_PDM_GAIN_A_VAL(clamp(g_af.adc_gain_a[1], ADC_PDM_GAIN_A_MIN_DB, ADC_PDM_GAIN_A_MAX_DB));
	uint32_t d_l = ADC_PDM_GAIN_D_VAL(clamp(g_af.adc_gain_d[0], ADC_PDM_GAIN_D_MIN_DB, ADC_PDM_GAIN_D_MAX_DB));
	uint32_t d_r = ADC_PDM_GAIN_D_VAL(clamp(g_af.adc_gain_d[1], ADC_PDM_GAIN_D_MIN_DB, ADC_PDM_GAIN_D_MAX_DB));

	diag_set(DW_ADC_GAINS, a_l | a_r << 8 | d_l << 16 | d_r << 24);
	return ADC_PDM_SetVolume(adc(), a_l | a_r << 16, d_l | d_r << 16,
				 ADC_PDM_VOL_FLAG_A_LEFT | ADC_PDM_VOL_FLAG_A_RIGHT |
				 ADC_PDM_VOL_FLAG_D_LEFT | ADC_PDM_VOL_FLAG_D_RIGHT);
}

/* One-time setup. Returns 0 or stage << 8 | (driver error & 0xFF). */
static int32_t
configure(void)
{
	int32_t ret;

	if ((ret = ADC_PDM_Initialize(adc(), adc_event, 0, ADC_PDM_BMP_STEREO,
				      ADC_PDM_USE_16BITS)) != CSK_DRIVER_OK)
		return 0x100 | (ret & 0xFF);
	if ((ret = ADC_PDM_PowerControl(adc(), CSK_POWER_FULL)) != CSK_DRIVER_OK)
		return 0x200 | (ret & 0xFF);
	if ((ret = ADC_PDM_Control(adc(), CSK_ADCPDM_SR_48KHZ | CSK_ADCPDM_OSR_250 |
					  CSK_ADCPDM_HPF_SET | CSK_ADCPDM_RXCFG_MIXED,
				   CSK_ADCPDM_ARG_HPF1_EN)) != CSK_DRIVER_OK)
		return 0x300 | (ret & 0xFF);
	s_configured = true;
	if ((ret = capture_apply_gains()) != CSK_DRIVER_OK)
		return 0x400 | (ret & 0xFF);
	if ((ret = ADC_PDM_SetMute(adc(), 0, ADC_PDM_BMP_STEREO)) != CSK_DRIVER_OK)
		return 0x500 | (ret & 0xFF);
	return 0;
}

int
capture_start(void)
{
	int32_t err = 0;

	if (s_running)
		return 0;
	if (!s_configured)
		err = configure();
	if (err == 0) {
		s_next = 0;
		s_running = true;
		int32_t ret = start_ring();

		if (ret != CSK_DRIVER_OK) {
			s_running = false;
			err = 0x600 | (ret & 0xFF);
		}
	}
	diag_set(DW_ADC_ERR, (uint32_t)err);
	return err;
}

void
capture_stop(void)
{
	if (!s_running)
		return;
	s_running = false;
	/* Safe outside interrupts: a peripheral-to-memory DMA FIFO always drains. */
	ADC_PDM_Abort(adc(), ADC_PDM_BMP_STEREO);
}

const int16_t *
capture_take(void)
{
	if (!s_running || s_next == dma_frame())
		return NULL;

	const int16_t *frame = s_ring[s_next];

	s_next = (s_next + 1) % CODEC_RING_FRAMES;
	/* Written by the DMA: drop stale lines from earlier laps. */
	xthal_dcache_region_invalidate((void *)frame, CODEC_FRAME_BYTES);
	return frame;
}
