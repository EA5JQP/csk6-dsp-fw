/*
 * Modified by EA5JQP (2026) for the CSK6 c62 board port;
 * see the git history of this repository for the changes.
 */
/*
 * CP hello world for the CSK6 (c62) board.
 *
 * Follows the vendor startup (real CP clock, XOS system timer, xos_start) and
 * reports through the shared-PSRAM diag words the OpenRTX firmware prints:
 *
 *   DIAG0 = 0xCAFE_nnnn  "tick" thread, +1 per second   (xos_thread_sleep_msec)
 *   DIAG1 = 0xBEEF_nnnn  "fast" thread, +4 per second
 *
 * Boot-stage markers in DIAG0 before the scheduler runs:
 *   0xCC000001 main entered, 0xCC000002 clock set, 0xCC000003 threads created
 * Fatal XOS error: DIAG0 = 0xDEADxxxx (low 16 bits = XOS error code).
 *
 * If both counters advance, the system timer and sleeping work, which is
 * what the old helloworld_c62dsp build lacked.
 */
#include "ClockManager.h"
#include "c62_diag.h"
#include "venus_log.h"
#include "xos.h"
#include "xos_thread.h"
#include "xos_timer.h"

#ifdef DSP_UART_LOG
#define LOG(...) CLOGI(__VA_ARGS__)
#else
#define LOG(...) do { } while (0)
#endif

#define TASK_PRIO_NORMAL       (7)
#define TASK_PRIO_ABOVE_NORMAL (8)

static XosThread tick_tcb, fast_tcb;
static __attribute__((aligned(16))) uint8_t tick_stk[XCHAL_TOTAL_SA_SIZE + 0x600];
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
	LOG("Hello world from the CP!");
	for (uint32_t i = 0;; i++) {
		c62_diag0(0xCAFE0000u | (i & 0xFFFFu));
		LOG("CP: %d", (int)i);
		xos_thread_sleep_msec(1000);
	}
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
	__HAL_CRM_NPU_CLK_ENABLE();
	if (IP_SYSCTRL->REG_SW_RESET_NPU.all) IP_SYSCTRL->REG_SW_RESET_NPU.all = 0xCAFE000C;

	xos_set_clock_freq(CRM_GetCpFreq());
	xos_register_fatal_error_handler(XosFatalProc);
	c62_diag0(0xCC000002u);

#ifdef DSP_UART_LOG
	logInit(2, 115200);
#endif

	xos_thread_create(&tick_tcb, 0, tick_task, 0, "tick", tick_stk, sizeof(tick_stk),
		TASK_PRIO_ABOVE_NORMAL, NULL, 0);
	xos_thread_create(&fast_tcb, 0, fast_task, 0, "fast", fast_stk, sizeof(fast_stk),
		TASK_PRIO_NORMAL, NULL, 0);
	c62_diag0(0xCC000003u);

	xos_start_system_timer(0, xos_get_clock_freq() / 100);
	xos_start(0);

	return -1;  // never reached
}
