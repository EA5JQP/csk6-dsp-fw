/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Shared-PSRAM diagnostic words for the CSK6 (c62) CP.
 *
 * The CP has no console of its own by default. The ARM (OpenRTX) firmware
 * reads these words with dcache invalidation and prints them over its UART
 * once per second, e.g. "[DSP] prime=0x%08x  mac=0x%08x" for DIAG0/DIAG1.
 *
 *   0x60700000  boot status   (entry.S: 0x42 -> 1)
 *   0x60700004  boot magic    (entry.S: 0x600d0001)
 *   0x6070000C  DIAG0
 *   0x60700010  DIAG1
 *   0x60700018  0xDEAD0000 if main() returned
 *
 * Every word is also mirrored into HiFi4 Data RAM 1 (CP 0x5FEBF000 = AP
 * 0x280BF000), at base + (offset from 0x60700000), e.g. DIAG0 at AP 0x280BF00C.
 * Unlike PSRAM, the ARM debug port (J-Link) can read it (PSRAM reads over SWD
 * return noise), so tools/jlink_diag.sh uses it. It is the last 4KB of the
 * .sharedmem segment (0x5FEA0000-0x5FEC0000); c62_dsp.ld checks that
 * .sharedmem stays below it.
 *
 * 0x60700014 is NOT visible to the ARM side (see
 * docs/history/milestone1-mailbox-ipc-issues.md).
 * Every write must be followed by dhwb + dsync so it leaves the CP D-cache.
 */
#ifndef C62_DIAG_H
#define C62_DIAG_H

#include <stdint.h>

#define C62_BOOT_STATUS_ADDR  0x60700000u
#define C62_DIAG0_ADDR        0x6070000Cu
#define C62_DIAG1_ADDR        0x60700010u
#define C62_DIAG_PSRAM_BASE   0x60700000u
#define C62_DIAG_MIRROR_BASE  0x5FEBF000u

static inline void c62_diag_write(uint32_t addr, uint32_t val)
{
	uint32_t mirror = C62_DIAG_MIRROR_BASE + (addr - C62_DIAG_PSRAM_BASE);

	*(volatile uint32_t *)addr = val;
	__asm__ volatile("dhwb %0, 0\n\tdsync" ::"r"(addr) : "memory");
	*(volatile uint32_t *)mirror = val;
	__asm__ volatile("dhwb %0, 0\n\tdsync" ::"r"(mirror) : "memory");
}

#define c62_diag0(v) c62_diag_write(C62_DIAG0_ADDR, (v))
#define c62_diag1(v) c62_diag_write(C62_DIAG1_ADDR, (v))

#endif /* C62_DIAG_H */
