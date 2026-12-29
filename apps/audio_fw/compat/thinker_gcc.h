/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 *
 * Included first in Thinker's sources for GCC builds: Thinker's utils.c
 * calls the RISC-V cycle counter of ListenAI's other chip without declaring
 * it (xt-clang only warns). On this core it is CCOUNT.
 */
#include <stdint.h>

static inline uint32_t __get_rv_cycle(void)
{
	uint32_t c;

	__asm__ volatile("rsr.ccount %0" : "=a"(c));
	return c;
}
