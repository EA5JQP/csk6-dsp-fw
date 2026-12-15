/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * CSK6 (c62) HiFi4 CP bootstrap.
 *
 * Ported from helloworld_c62dsp/c62_dsp_hello/src/entry.S (proven on hardware).
 * Replaces the standard Xtensa reset vector / crt1 path: the AP-side loader
 * enters at _bootstrap_entry (header + 0x48), which reports boot status in
 * shared PSRAM and jumps to _dsp_start.
 *
 * Changes vs. the original:
 *   - vector copy size comes from the linker (_vecbase_start/_vecbase_size)
 *     instead of a hard-coded 0x280, which truncated the DoubleException vector
 *   - _dsp_start lives in .dsp_start.text so the linker script can place it
 *     first in .text (keeps `j _dsp_start` in range)
 */

#include <xtensa/coreasm.h>
#include <xtensa/cacheattrasm.h>

/*
 * Cache attributes, one nibble per 512MB region (region 0 = lowest nibble),
 * as the stock image sets them at boot (its literals are the header words
 * 0x2222424F / 0xE0000000 / 0x600000E3 in c62_dsp.ld):
 *   0x00000000  F  invalid (traps NULL-region accesses)
 *   0x20000000  4  write-back: AP SRAM, incl. the shared bank at 0x200C0000
 *   0x40000000  2  bypass: peripherals, local RAMs (0x5FDE0000..0x5FFFFFFF)
 *   0x60000000  4  write-back: PSRAM (code, data, heap, stacks)
 *   others      2  bypass
 * The core comes out of reset with every region in bypass, i.e. uncached.
 */
#define C62_CACHEATTR   0x2222424F

/* Shared-PSRAM status words read by the ARM side (see include/c62_diag.h) */
#define C62_STATUS_HI   0x607   /* 0x607 << 20 = 0x60700000 */

/* Boot stage marker for SWD debugging: last stage reached, in the Data RAM 1
 * diag mirror at 0x5FEBF040 (AP 0x280BF040). Clobbers a13/a14. */
.macro STAGE n
    movi    a13, 0x5FEBF040
    movi    a14, \n
    s32i    a14, a13, 0
    dhwb    a13, 0
    dsync
.endm



.section .entry_code, "ax"
.align 4
.global _bootstrap_entry
_bootstrap_entry:
    /* status = 0x42: bootstrap reached */
    movi    a3, C62_STATUS_HI
    slli    a3, a3, 20
    movi.n  a4, 0x42
    s32i.n  a4, a3, 0
    dhwb    a3, 0
    dsync
    /* same word mirrored in HiFi4 Data RAM 1 (0x5FEBF000 = AP 0x280BF000): readable over SWD */
    movi    a5, 0x5FE
    slli    a5, a5, 20
    movi    a6, 0xBF
    slli    a6, a6, 12
    add     a5, a5, a6          /* 0x5FEBF000 */
    s32i.n  a4, a5, 0
    dhwb    a5, 0
    dsync

    /* optional pre-init hook from header word 1 */
    movi    a3, 0x600
    slli    a3, a3, 20
    l32i.n  a2, a3, 4
    beqz.n  a2, 1f
    callx0  a2
1:
    movi.n  a0, 0
    wsr.intenable a0

    /* VECBASE from header word 2 (PSRAM copy of the vectors) */
    l32i.n  a2, a3, 8
    wsr.vecbase a2
    rsync

    /* status = 1, magic = 0x600d0001, word2 = 2, word3 = 0xD0000001 */
    movi    a3, C62_STATUS_HI
    slli    a3, a3, 20
    movi.n  a4, 1
    s32i.n  a4, a3, 0
    dhwb    a3, 0
    dsync
    movi    a5, 0x5FE
    slli    a5, a5, 20
    movi    a6, 0xBF
    slli    a6, a6, 12
    add     a5, a5, a6          /* 0x5FEBF000 */
    s32i.n  a4, a5, 0
    dhwb    a5, 0
    dsync

    movi    a4, 0x63
    slli    a4, a4, 16
    addi    a4, a4, -1
    sub     a4, a3, a4
    s32i.n  a4, a3, 4
    dhwb    a3, 4
    dsync

    movi.n  a4, 2
    s32i.n  a4, a3, 8
    dhwb    a3, 8
    dsync

    addi    a2, a3, 12
    movi.n  a4, 13
    slli    a4, a4, 28
    addi    a4, a4, 1
    s32i.n  a4, a2, 0
    dhwb    a2, 0
    dsync

    j       _dsp_start

.section .dsp_start.text, "ax"
.global _dsp_start
.type _dsp_start, @function
.align 4
_dsp_start:
    /* --- Cache invalidation (matching production firmware sequence) --- */

    /* I-cache pass 1: iiu (32KB, 64B/iter) */
    movi    a3, 0
1:  iiu     a3, 0
    iiu     a3, 0x20
    addi    a3, a3, 0x40
    movi    a4, 0x8000
    blt     a3, a4, 1b
    isync

    /* I-cache pass 2: iii (16KB, 64B/iter) */
    movi    a3, 0
2:  iii     a3, 0
    iii     a3, 0x20
    addi    a3, a3, 0x40
    movi    a4, 0x4000
    blt     a3, a4, 2b
    isync

    /* D-cache pass 1: diu (16KB, 64B/iter) */
    movi    a3, 0
3:  diu     a3, 0
    diu     a3, 0x20
    addi    a3, a3, 0x40
    movi    a4, 0x4000
    blt     a3, a4, 3b

    /* D-cache pass 2: dii (4KB, 64B/iter) */
    movi    a3, 0
4:  dii     a3, 0
    dii     a3, 0x20
    addi    a3, a3, 0x40
    movi    a4, 0x1000
    blt     a3, a4, 4b

    /* --- Cache attributes: enable the caches for SRAM and PSRAM ---
     * Must follow the invalidation above. cacheattr_set (toolchain macro)
     * handles changing the attributes of the region it runs from.
     * Clobbers a3-a8. */
    movi    a2, C62_CACHEATTR
    cacheattr_set

    /* --- Copy vector table from PSRAM to IRAM ---
     * Vectors reach their handlers via literals placed in the 4-byte slot
     * before each vector (l32r is PC-relative), so a verbatim copy is safe.
     */
    .extern _vecbase_start
    .extern _vecbase_size
    movi    a2, _vecbase_start
    movi    a3, 0x5FF00000
    movi    a4, _vecbase_size

5:  l32i    a5, a2, 0
    s32i    a5, a3, 0
    addi    a2, a2, 4
    addi    a3, a3, 4
    addi    a4, a4, -4
    bnez    a4, 5b

    /* Flush D-cache writes + invalidate I-cache for the copied vectors */
    movi    a2, 0x5FF00000
    movi    a3, _vecbase_size
6:  dhwb    a2, 0
    iii     a2, 0
    addi    a2, a2, 32
    addi    a3, a3, -32
    bgez    a3, 6b
    dsync

    /* VECBASE = 0x5FF00000 (IRAM, matching production firmware) */
    /* VECBASE = 0x5FF00000 (IRAM, matching production firmware) */
    movi    a2, 0x5FF00000
    wsr.vecbase a2
    rsync
    STAGE   0x201

    .extern __stack
    .extern _bss_start
    .extern _bss_end
    .extern main

    movi    a1, __stack

    /* Zero the base save area below the initial frame. The window-overflow handler
     * (_WindowOverflow8: l32e a0, a1, -12) reads the "caller's sp" from there for the
     * oldest frame and then stores through it. .stack is NOLOAD, so it holds whatever
     * the ARM copied in after the image (0xFF flash fill): garbage a0 faults inside the
     * handler (double exception, endless loop). The standard crt1 zeroes this too. */
    movi    a3, 0
    addi    a2, a1, -16
    s32i    a3, a2, 0
    s32i    a3, a2, 4
    s32i    a3, a2, 8
    s32i    a3, a2, 12

    /* Zero .bss */
    movi    a4, _bss_start
    movi    a5, _bss_end
    movi    a3, 0
    bgeu    a4, a5, 8f
7:  s32i.n  a3, a4, 0
    addi    a4, a4, 4
    bltu    a4, a5, 7b
8:

    /* Copy .sharedmem (NPU command blocks) from its PSRAM load address to
     * Data RAM 1, then zero .sharedmem.bss. Both ranges are word-aligned. */
    .extern _sharedmem_load
    .extern _sharedmem_start
    .extern _sharedmem_end
    .extern _sharedmem_bss_start
    .extern _sharedmem_bss_end
    movi    a2, _sharedmem_load
    movi    a4, _sharedmem_start
    movi    a5, _sharedmem_end
    bgeu    a4, a5, 10f
9:  l32i.n  a6, a2, 0
    s32i.n  a6, a4, 0
    addi    a2, a2, 4
    addi    a4, a4, 4
    bltu    a4, a5, 9b
10:
    movi    a4, _sharedmem_bss_start
    movi    a5, _sharedmem_bss_end
    bgeu    a4, a5, 12f
11: s32i.n  a3, a4, 0
    addi    a4, a4, 4
    bltu    a4, a5, 11b
12:
    /* SDK fast data in Data RAM 0 (c62_dsp.ld .dram0.*): copy, then zero bss.
     * Before any C code and before XOS enables interrupts: the XOS interrupt
     * stack lives there. */
    .extern _dram0_data_load
    .extern _dram0_data_start
    .extern _dram0_data_end
    .extern _dram0_bss_start
    .extern _dram0_bss_end
    movi    a2, _dram0_data_load
    movi    a4, _dram0_data_start
    movi    a5, _dram0_data_end
    bgeu    a4, a5, 21f
20: l32i.n  a6, a2, 0
    s32i.n  a6, a4, 0
    addi    a2, a2, 4
    addi    a4, a4, 4
    bltu    a4, a5, 20b
21:
    movi    a3, 0
    movi    a4, _dram0_bss_start
    movi    a5, _dram0_bss_end
    bgeu    a4, a5, 23f
22: s32i.n  a3, a4, 0
    addi    a4, a4, 4
    bltu    a4, a5, 22b
23:
    STAGE   0x202


    /* Window registers (matching production firmware) */
    movi    a0, 0
    movi    a2, 1
    wsr.windowstart a2
    wsr.windowbase a0
    rsync

    /* ATOMCTL = 0x15 (matching production firmware) */
    movi    a3, 0x15
    wsr.atomctl a3

    rsil    a2, 1

    /* MEMCTL |= 1 (matching production firmware) */
    rsr.memctl a3
    movi    a4, 1
    or      a3, a3, a4
    wsr.memctl a3

    /* PS.WOE=1, PS.UM=1, PS.EXCM=0, PS.INTLEVEL=0 */
    movi    a2, 0x00040020
    wsr.ps  a2
    rsync

    STAGE   0x204
    /* callx8: works wherever main is linked */
    movi    a8, main
    callx8  a8

    /* main returned: write 0xDEAD0000 to 0x60700018 and spin */
    movi    a2, C62_STATUS_HI
    slli    a2, a2, 20
    addi    a2, a2, 0x18
    movi    a3, 0xDEAD0000
    s32i    a3, a2, 0
    dhwb    a2, 0
    dsync

.Lspin:
    j       .Lspin
