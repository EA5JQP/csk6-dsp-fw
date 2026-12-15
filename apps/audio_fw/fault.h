/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Fault reporting. The DSP cannot restart itself usefully: the ARM owns the
 * LSF session and only re-establishes it when it reloads the DSP. So a fault
 * is made visible and contained instead:
 *
 *   DIAG0 (AP 0x280BF00C)  0xDEAD0000 | code
 *   DW_FAULT_CODE..INFO2   code and details (diag.h), first fault wins
 *
 *   code             info0              info1          info2
 *   FAULT_XOS        XOS error code     EPC1           EXCCAUSE << 16 | (EXCVADDR & 0xFFFF)
 *   FAULT_ASSERT     source line        __FILE__ ptr   0
 *   FAULT_BRINGUP    bring-up stage     0              0
 *   FAULT_EXCEPTION  EXCCAUSE           PC             EXCVADDR
 *
 * An assertion in thread context suspends that thread (the others, the
 * heartbeat included, keep running, so the report stays readable). An
 * exception is recorded, then handled as XOS does by default: the thread is
 * terminated, or, in OS or interrupt context, it becomes an XOS fatal error.
 * XOS fatal errors stop the CP with interrupts masked.
 */
#ifndef FAULT_H
#define FAULT_H

#include <stdint.h>

enum fault_code {
	FAULT_NONE      = 0,
	FAULT_XOS       = 1,	/* XOS fatal error, incl. unhandled exceptions */
	FAULT_ASSERT    = 2,	/* IC_ASSERT in the LSF server (lsf_assert.h) */
	FAULT_BRINGUP   = 3,	/* LSF bring-up step failed (main.c) */
	FAULT_EXCEPTION = 4,	/* CPU exception (illegal instruction, bad access, ...) */
};

void fault_init(void);		/* register the exception handlers; before xos_start() */
void fault_assert(const char *file, int line);
__attribute__((noreturn)) void fault_bringup(uint32_t stage);

#endif /* FAULT_H */
