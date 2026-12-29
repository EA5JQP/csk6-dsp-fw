/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * audio_fw entry point: boot, threads, and the LSF bring-up sequence OpenRTX's
 * LSF controller (platform/targets/c62/lsf.c) expects:
 *
 *   ARM                                   DSP (this file)
 *   ---                                   ---------------
 *                                         create fence 0, ICStreams, properties
 *   lsf_init(), lsf_connect()      <--->  lsf_connect()
 *   ICFence_syncWithRemote(0)      ---->  ICFence_syncWithRemote(0)
 *   ICFence_wait(0)  "DSP ready"   <----  ICFence_notify(0)
 *   StreamManager_connect()        ---->  streams_wait_connected()
 *   audio binder calls             ---->  af_service_task()
 *
 * Everything the ARM looks up (fence 0, the streams, the properties) must exist
 * before lsf_connect(): the LSF server answers lookups of missing objects with
 * NULL dereferences.
 *
 * Threads, by priority (XOS has no time slicing between equal priorities):
 *   9  pump       audio data path, 10 ms (audio_pump.c)
 *   8  bring-up   this sequence, then exits
 *   7  service    binder calls from the ARM (af_service.c), created by bring-up
 *   6  heartbeat  1 Hz liveness counter in DIAG1
 * plus the LSF/URPC threads created by lsf_connect().
 *
 * DIAG0 (AP 0x280BF00C) bring-up stages, 0x2A0000nn:
 *   01 lsf_init  02 fence  03 streams  04 services  05 connected
 *   06 fence synced  07 "DSP ready" sent  08 streams connected (running)
 * and 0xDEAD0000 | code on a fault (fault.h). DIAG1: 0xBEEFnnnn heartbeat.
 */
#include "ClockManager.h"
#ifdef AUDIO_FW_AA
#include "aa_fw.h"
#endif
#include "audio_fw.h"
#include "c62_diag.h"
#include "fault.h"
#include "ic_fence.h"
#include "lsf.h"
#include "xos_thread.h"

#ifdef AUDIO_FW_RESAMPLER_BENCH
#include "diag.h"
#include "resampler.h"
#endif

#define STACK(name, bytes) static __attribute__((aligned(16))) uint8_t name[XCHAL_TOTAL_SA_SIZE + (bytes)]

#ifdef AUDIO_FW_AA
STACK(s_pump_stack, 0x4000);		/* the network's executor runs on it */
STACK(s_bringup_stack, 0x4000);
#else
STACK(s_pump_stack, 0x1000);
STACK(s_bringup_stack, 0x2000);
#endif
STACK(s_service_stack, 0x2000);
STACK(s_heartbeat_stack, 0x600);

static XosThread s_pump_thread, s_bringup_thread, s_service_thread, s_heartbeat_thread;

#define DSP_READY_FENCE 0

static void
stage(uint32_t n)
{
	c62_diag0(0x2A000000u | n);
}

#ifdef AUDIO_FW_RESAMPLER_BENCH
/*
 * Test hook: check each resampler against a double-precision reference, time
 * it on 10 ms of one channel, as the pump runs it (stride 2 on the codec
 * side), and publish the results (diag.h). Runs once in
 * the bring-up thread, before any audio; the input changes per boot, so no
 * call can be optimized away.
 */
#define BENCH_RUNS 16

static int16_t s_bench_codec[CODEC_FRAME_VALUES];
static int16_t s_bench_stream[CODEC_FRAME_SAMPLES];
static int16_t s_bench_out[CODEC_FRAME_VALUES];

/* Rounded and saturated like the resampler's output. */
static int32_t
bench_pcm(double v)
{
	v += v >= 0.0 ? 0.5 : -0.5;
	return v >= 32767.0 ? 32767 : v <= -32768.0 ? -32768 : (int32_t)v;
}

static uint32_t
bench_error(int32_t got, double want)
{
	int32_t d = got - bench_pcm(want);

	return (uint32_t)(d < 0 ? -d : d);
}

/*
 * One call of each resampler from a fresh state against the direct form, in
 * double, from the prototype (resampler.c's header): the largest difference.
 */
static uint32_t
bench_check(unsigned int factor, const float *taps, unsigned int ntaps)
{
	static struct resampler r;
	const unsigned int hlen = ntaps / factor;
	const size_t stream_samples = CODEC_FRAME_SAMPLES / factor;
	uint32_t worst = 0;

	resampler_init(&r, RESAMPLER_DECIMATE, factor);
	resampler_decimate(&r, s_bench_codec, CODEC_CHANNELS, CODEC_FRAME_SAMPLES, s_bench_out, 1);
	for (size_t j = 0; j < stream_samples; j++) {
		const size_t n = j * factor + factor - 1;	/* newest input of output j */
		double acc = 0.0;

		for (size_t k = 0; k < ntaps && k <= n; k++)
			acc += (double)taps[k] * s_bench_codec[(n - k) * CODEC_CHANNELS];
		uint32_t e = bench_error(s_bench_out[j], acc);
		worst = e > worst ? e : worst;
	}

	resampler_init(&r, RESAMPLER_INTERPOLATE, factor);
	resampler_interpolate(&r, s_bench_codec, CODEC_CHANNELS, stream_samples, s_bench_out, 1);
	for (size_t i = 0; i < stream_samples; i++) {
		for (unsigned int p = 0; p < factor; p++) {
			double acc = 0.0;

			for (size_t k = 0; k < hlen && k <= i; k++)
				acc += (double)taps[p + k * factor] *
				       s_bench_codec[(i - k) * CODEC_CHANNELS];
			uint32_t e = bench_error(s_bench_out[i * factor + p], acc * factor);
			worst = e > worst ? e : worst;
		}
	}
	return worst;
}

static void
resampler_bench(void)
{
	static const struct {
		unsigned int factor;
		const float *taps;
		unsigned int ntaps;
		enum diag_word decimate, interpolate;
	} cases[] = {
		{ 2, resampler_taps_2, RESAMPLER_TAPS_2, DW_BENCH_DECIMATE_2, DW_BENCH_INTERPOLATE_2, },
		{ 3, resampler_taps_3, RESAMPLER_TAPS_3, DW_BENCH_DECIMATE_3, DW_BENCH_INTERPOLATE_3, },
		{ 6, resampler_taps_6, RESAMPLER_TAPS_6, DW_BENCH_DECIMATE_6, DW_BENCH_INTERPOLATE_6, },
	};
	static struct resampler r;
	uint32_t seed = xos_get_ccount();
	uint32_t worst = 0;

	for (unsigned int i = 0; i < CODEC_FRAME_VALUES; i++) {
		seed = seed * 1664525u + 1013904223u;
		s_bench_codec[i] = (int16_t)(seed >> 18);	/* about +-8000 */
	}
	diag_set(DW_BENCH_CPU_HZ, CRM_GetCpFreq());
	for (unsigned int c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
		uint32_t e = bench_check(cases[c].factor, cases[c].taps, cases[c].ntaps);
		worst = e > worst ? e : worst;
	}
	diag_set(DW_BENCH_MAX_ERROR, worst);

	for (unsigned int c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
		const unsigned int factor = cases[c].factor;
		const size_t stream_samples = CODEC_FRAME_SAMPLES / factor;
		uint32_t start;

		resampler_init(&r, RESAMPLER_DECIMATE, factor);
		resampler_decimate(&r, s_bench_codec, CODEC_CHANNELS, CODEC_FRAME_SAMPLES,
				   s_bench_stream, 1);	/* warm the caches */
		start = xos_get_ccount();
		for (int run = 0; run < BENCH_RUNS; run++)
			resampler_decimate(&r, s_bench_codec, CODEC_CHANNELS, CODEC_FRAME_SAMPLES,
					   s_bench_stream, 1);
		diag_set(cases[c].decimate, (xos_get_ccount() - start) / BENCH_RUNS);

		resampler_init(&r, RESAMPLER_INTERPOLATE, factor);
		resampler_interpolate(&r, s_bench_stream, 1, stream_samples, s_bench_codec,
				      CODEC_CHANNELS);
		start = xos_get_ccount();
		for (int run = 0; run < BENCH_RUNS; run++)
			resampler_interpolate(&r, s_bench_stream, 1, stream_samples,
					      s_bench_codec, CODEC_CHANNELS);
		diag_set(cases[c].interpolate, (xos_get_ccount() - start) / BENCH_RUNS);
	}
}
#endif

static int32_t
bringup_task(void *arg, int32_t unused)
{
	(void)arg;
	(void)unused;

#ifdef AUDIO_FW_AA
	aa_fw_init();
#endif
	lsf_init();
	stage(1);

	ICFenceHandle ready = ICFence_Creator_createObj(DSP_READY_FENCE);
	if (ready == NULL)
		fault_bringup(2);
	stage(2);

	if (streams_create() != 0)
		fault_bringup(3);
	stage(3);

	if (af_service_init() != 0)
		fault_bringup(4);
#ifdef AUDIO_FW_AA
	aa_fw_publish();	/* af_service_init() cleared the words */
#endif
	/* Only now: the service thread waits on the queue af_service_init() creates. */
	xos_thread_create(&s_service_thread, NULL, af_service_task, NULL, "service",
			  s_service_stack, sizeof(s_service_stack), 7, NULL, 0);
	stage(4);

	lsf_connect();		/* returns once the RPC server runs */
	stage(5);

	ICFence_syncWithRemote(ready);	/* the ARM has registered for notifications */
	stage(6);
	ICFence_notify(ready, 1);	/* "DSP ready"; the ARM ignores the value */
	stage(7);

	streams_wait_connected();
	stage(8);

#ifdef AUDIO_FW_RESAMPLER_BENCH
	resampler_bench();
#endif

#if defined(AUDIO_FW_FAULT_TEST) && AUDIO_FW_FAULT_TEST == 1
	/* Test hook: the assertion path (this thread stops, the others run on). */
	fault_assert(__FILE__, __LINE__);
#elif defined(AUDIO_FW_FAULT_TEST) && AUDIO_FW_FAULT_TEST == 2
	/* Test hook: an illegal instruction -> XOS fatal error, CP stopped. */
	__asm__ volatile("ill");
#endif
	return 0;
}

static int32_t
heartbeat_task(void *arg, int32_t unused)
{
	(void)arg;
	(void)unused;

	for (uint32_t n = 0;; n++) {
		c62_diag1(0xBEEF0000u | (n & 0xFFFFu));
		xos_thread_sleep_msec(1000);
	}
	return 0;
}

/* XOS fatal error handler, in fault.c */
void XosFatalProc(int32_t code, const char *msg);

int
main(void)
{
	c62_diag0(0xCC000001u);

	/* As in the vendor CP startup: no data prefetch, NPU clock on and out of reset. */
	xthal_set_cache_prefetch(XTHAL_DCACHE_PREFETCH_OFF);
	__HAL_CRM_NPU_CLK_ENABLE();
	if (IP_SYSCTRL->REG_SW_RESET_NPU.all)
		IP_SYSCTRL->REG_SW_RESET_NPU.all = 0xCAFE000C;

	xos_set_clock_freq(CRM_GetCpFreq());
	xos_register_fatal_error_handler(XosFatalProc);
	fault_init();
	c62_diag0(0xCC000002u);

	pump_init();
	xos_thread_create(&s_pump_thread, NULL, audio_pump_task, NULL, "pump",
			  s_pump_stack, sizeof(s_pump_stack), 9, NULL, 0);
	xos_thread_create(&s_bringup_thread, NULL, bringup_task, NULL, "bringup",
			  s_bringup_stack, sizeof(s_bringup_stack), 8, NULL, 0);
	xos_thread_create(&s_heartbeat_thread, NULL, heartbeat_task, NULL, "heartbeat",
			  s_heartbeat_stack, sizeof(s_heartbeat_stack), 6, NULL, 0);
	c62_diag0(0xCC000003u);

	/* The system tick drives XOS sleeps and timers (the pump's included). */
	xos_start_system_timer(0, xos_get_clock_freq() / 100);
	xos_start(0);

	return -1;	/* not reached */
}
