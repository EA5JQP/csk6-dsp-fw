/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * CP LSF server bring-up for the CSK6 (c62): lsf_init() + lsf_connect() over
 * URPC, to see whether the ARM side (OpenRTX LSF client) can connect.
 *
 *   DIAG0: 0xCC00000N boot stages (1 main, 2 clock, 3 threads created)
 *          0x1F000001 lsf_init done, 0x1F000002 entering lsf_connect,
 *          0x1F000003 lsf_connect returned (ARM connected)
 *   DIAG1: 0xBEEF_nnnn 4 Hz heartbeat. 0xDEAD_xxxx in DIAG0 = XOS fatal.
 */
#include "ClockManager.h"
#include "c62_diag.h"
#include "venus_log.h"
#include "xos.h"
#include "xos_thread.h"
#include "xos_timer.h"
#include "lsf.h"

#ifdef DSP_UART_LOG
#define LOG(...) CLOGI(__VA_ARGS__)
#else
#define LOG(...) do { } while (0)
#endif

#define TASK_PRIO_NORMAL       (7)
#define TASK_PRIO_ABOVE_NORMAL (8)

static XosThread tick_tcb, fast_tcb;
static __attribute__((aligned(16))) uint8_t tick_stk[XCHAL_TOTAL_SA_SIZE + 0x2000];
static __attribute__((aligned(16))) uint8_t fast_stk[XCHAL_TOTAL_SA_SIZE + 0x600];

__attribute__((__noreturn__)) void
XosFatalProc(int32_t code, const char *msg)
{
	(void)msg;
	c62_diag0(0xDEAD0000u | ((uint32_t)code & 0xFFFFu));
	LOG("os-fatal: code=%#x(%d) task=%s", (uint16_t)code, code,
		xos_thread_get_name(XOS_THREAD_SELF));
	while (1)
		;
}

static int32_t
tick_task(void *arg, int32_t wake)
{
	(void)arg;
	(void)wake;
	lsf_init();
	c62_diag0(0x1F000001u);
	c62_diag0(0x1F000002u);
	lsf_connect();		/* blocks until the AP answers */
	c62_diag0(0x1F000003u);
	for (;;)
		xos_thread_sleep_msec(1000);
	return 0;
}

static int32_t
fast_task(void *arg, int32_t wake)
{
	(void)arg;
	(void)wake;
	for (uint32_t i = 0;; i++) {
		c62_diag1(0xBEEF0000u | (i & 0xFFFFu));
		xos_thread_sleep_msec(250);
	}
	return 0;
}

int
main(void)
{
	c62_diag0(0xCC000001u);

	xthal_set_cache_prefetch(XTHAL_DCACHE_PREFETCH_OFF);
	c62_diag0(0xCC000011u);
	__HAL_CRM_NPU_CLK_ENABLE();
	c62_diag0(0xCC000012u);
	if (IP_SYSCTRL->REG_SW_RESET_NPU.all) IP_SYSCTRL->REG_SW_RESET_NPU.all = 0xCAFE000C;
	c62_diag0(0xCC000013u);

	uint32_t cpfreq = CRM_GetCpFreq();
	c62_diag1(cpfreq);
	c62_diag0(0xCC000014u);
	xos_set_clock_freq(cpfreq);
	xos_register_fatal_error_handler(XosFatalProc);
	c62_diag0(0xCC000002u);

#ifdef DSP_UART_LOG
	logInit(2, 115200);
#endif

	xos_thread_create(&tick_tcb, 0, tick_task, 0, "lsf", tick_stk, sizeof(tick_stk),
		TASK_PRIO_ABOVE_NORMAL, NULL, 0);
	xos_thread_create(&fast_tcb, 0, fast_task, 0, "fast", fast_stk, sizeof(fast_stk),
		TASK_PRIO_NORMAL, NULL, 0);
	c62_diag0(0xCC000003u);

	xos_start_system_timer(0, xos_get_clock_freq() / 100);
	xos_start(0);

	return -1;  // never reached
}
