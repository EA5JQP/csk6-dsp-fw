/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Fault reporting, see fault.h.
 */
#include "fault.h"

#include "audio_fw.h"
#include "diag.h"
#include "xos_thread.h"

static volatile uint32_t s_fault_code;	/* first fault, FAULT_NONE until then */

/* Record a fault; returns false if an earlier fault was already recorded. */
static bool
fault_record(enum fault_code code, uint32_t info0, uint32_t info1, uint32_t info2)
{
	uint32_t ps = xos_disable_interrupts();
	bool first = s_fault_code == FAULT_NONE;

	if (first)
		s_fault_code = code;
	xos_restore_interrupts(ps);
	if (!first)
		return false;

	diag_set(DW_FAULT_INFO0, info0);
	diag_set(DW_FAULT_INFO1, info1);
	diag_set(DW_FAULT_INFO2, info2);
	diag_set(DW_FAULT_CODE, (uint32_t)code);
	c62_diag0(0xDEAD0000u | (uint32_t)code);
	return true;
}

__attribute__((noreturn)) static void
fault_halt(void)
{
	(void)xos_disable_interrupts();
	for (;;)
		__asm__ volatile("waiti 15");
}

/* Stop the calling thread if possible (others keep running), else the CP. */
__attribute__((noreturn)) static void
fault_stop_caller(void)
{
	(void)xos_thread_suspend(XOS_THREAD_SELF);	/* fails in interrupt context */
	fault_halt();
}

void
fault_assert(const char *file, int line)
{
	fault_record(FAULT_ASSERT, (uint32_t)line, (uint32_t)file, 0);
	fault_stop_caller();
}

void
fault_bringup(uint32_t stage)
{
	fault_record(FAULT_BRINGUP, stage, 0, 0);
	fault_stop_caller();
}

/*
 * CPU exceptions. XOS's default handler terminates a faulting thread silently
 * (only exceptions in OS or interrupt context become fatal errors), so ours
 * records the fault first and then hands over to it. XOS keeps its own
 * handlers for window, alloca, coprocessor and level-1 interrupt causes;
 * these are the fault causes (Xtensa ISA, EXCCAUSE values).
 */
static const uint8_t s_fault_causes[] = {
	0,	/* IllegalInstruction */
	2,	/* InstructionFetchError */
	3,	/* LoadStoreError */
	6,	/* IntegerDivideByZero */
	8,	/* Privileged */
	9,	/* LoadStoreAlignment */
	12, 13,	/* InstrPIFDataError, LoadStorePIFDataError */
	14, 15,	/* InstrPIFAddrError, LoadStorePIFAddrError */
	16, 17, 18, 20,		/* instruction TLB miss / multihit / privilege, fetch prohibited */
	24, 25, 26, 28, 29,	/* load/store TLB miss / multihit / privilege, load/store prohibited */
};

static XosExcHandlerFunc *s_xos_default_handler;

static void
exception_handler(XosExcFrame *frame)
{
	fault_record(FAULT_EXCEPTION, frame->exccause, frame->pc, frame->excvaddr);
	s_xos_default_handler(frame);
}

void
fault_init(void)
{
	for (size_t i = 0; i < sizeof(s_fault_causes); i++) {
		XosExcHandlerFunc *previous =
			xos_register_exception_handler(s_fault_causes[i], exception_handler);

		/* All causes start out with the same default handler. */
		if (s_xos_default_handler == NULL)
			s_xos_default_handler = previous;
	}
}

/*
 * XOS fatal error handler (registered in main.c). Also reached for unhandled
 * exceptions, so the exception registers are captured as well.
 */
__attribute__((noreturn)) void
XosFatalProc(int32_t code, const char *msg)
{
	uint32_t epc1, exccause, excvaddr;

	(void)msg;
	__asm__ volatile("rsr.epc1 %0" : "=a"(epc1));
	__asm__ volatile("rsr.exccause %0" : "=a"(exccause));
	__asm__ volatile("rsr.excvaddr %0" : "=a"(excvaddr));
	fault_record(FAULT_XOS, (uint32_t)code, epc1, exccause << 16 | (excvaddr & 0xFFFFu));
	fault_halt();
}
