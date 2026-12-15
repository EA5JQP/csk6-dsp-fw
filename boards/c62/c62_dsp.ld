/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 EA5JQP
 */
/*
 * Linker script for the CSK6 (c62) HiFi4 CP, loaded by the ARM (OpenRTX) firmware.
 *
 * Ported from helloworld_c62dsp/c62_dsp_hello/boards/c62_dsp.ld (proven to boot):
 *   - 0x48-byte boot header at the start of PSRAM, read by the AP-side loader
 *   - vectors linked in PSRAM at 0x60008700 (header VECBASE), copied to IRAM by entry.S
 *   - SDK fast data (.dram0.*) in HiFi4 Data RAM 0 at 0x5FDE0000, copied/zeroed
 *     by entry.S
 *   - everything else (code, data, bss, heap, stack) in PSRAM
 *   - .sharedmem.* (LUNA/NPU command blocks and small NPU buffers) in HiFi4
 *     Data RAM 1 at 0x5FEA0000, the 128KB "sharedmem1" segment ListenAI's own
 *     Thinker LSP and the stock c62 DSP firmware use. Loaded from PSRAM and
 *     copied/zeroed by entry.S. 0x5FE00000-0x5FEA0000 (640KB) stays free for
 *     NPU working memory (Thinker's SHARE_MEM).
 *
 * Vector offsets match the vendor min-rt LSP (arch/min-rt in 460f9fe): each vector has a
 * 4-byte literal slot right before it, which the SDK's XOS vectors (built with
 * -mlongcalls) use.
 */

ENTRY(_header_start)

_memmap_cacheattr_reset = 0x2222424F;   /* what entry.S sets (C62_CACHEATTR) */
_memmap_vecbase_reset   = 0x60008700;

MEMORY
{
  iram_seg       : org = 0x5ff00000, len = 0x40000
  psram_seg      : org = 0x60000000, len = 4M
  /* HiFi4 Data RAM 1 (768KB, uncached alias 0x48000000); LUNA maps 0x5FE00000
   * to NPU address 0. The first 640KB is the AP's SHMEM (0x28000000, unused by
   * OpenRTX) and is left to the application; the last 128KB holds .sharedmem. */
  sharedmem_seg  : org = 0x5fea0000, len = 128K
  share_sram_seg : org = 0x200c0000, len = 64k
  /* HiFi4 Data RAM 0 (local, uncached). The stock image keeps the SDK's
   * _FAST_DATA there too: driver state, DMA bookkeeping, XOS interrupt stack. */
  dram0_seg      : org = 0x5fde0000, len = 128K
}

SECTIONS
{
  .header 0x60000000 : ALIGN(4)
  {
    _header_vma_start = .;
    _header_start = .;

    /* Copied from the production DSP image; field meanings partly unknown. */
    LONG(0x00001106)
    LONG(0x00000000)              /* optional pre-init hook (called if non-zero) */
    LONG(0x60008700)              /* VECBASE used by the bootstrap */
    LONG(0x00008000)
    LONG(0x00004000)
    LONG(0x00001000)
    LONG(0x00001044)
    LONG(0x2222424f)              /* CACHEATTR */
    LONG(0xe0000000)
    LONG(0x600000e3)
    LONG(0x00000001)
    LONG(0x00000000)
    LONG(ABSOLUTE(_dsp_start))
    LONG(0x00000000)
    LONG(0x00000000)
    LONG(0x00000000)
    LONG(0x00000000)
    LONG(ABSOLUTE(_dsp_start))

    . = _header_vma_start + 0x48;
    KEEP(*(.entry_code))
    . = ALIGN(4);
  } > psram_seg

  .vecbase 0x60008700 :
  {
    _vecbase_start = .;
    KEEP(*(.WindowVectors.text))
    . = 0x178; KEEP(*(.Level2InterruptVector.literal))
    . = 0x17c; KEEP(*(.Level2InterruptVector.text))
    . = 0x198; KEEP(*(.Level3InterruptVector.literal))
    . = 0x19c; KEEP(*(.Level3InterruptVector.text))
    . = 0x1b8; KEEP(*(.Level4InterruptVector.literal))
    . = 0x1bc; KEEP(*(.Level4InterruptVector.text))
    . = 0x1d8; KEEP(*(.Level5InterruptVector.literal))
    . = 0x1dc; KEEP(*(.Level5InterruptVector.text))
    . = 0x1f8; KEEP(*(.DebugExceptionVector.literal))
    . = 0x1fc; KEEP(*(.DebugExceptionVector.text))
    . = 0x218; KEEP(*(.NMIExceptionVector.literal))
    . = 0x21c; KEEP(*(.NMIExceptionVector.text))
    . = 0x238; KEEP(*(.KernelExceptionVector.literal))
    . = 0x23c; KEEP(*(.KernelExceptionVector.text))
    . = 0x258; KEEP(*(.UserExceptionVector.literal))
    . = 0x25c; KEEP(*(.UserExceptionVector.text))
    . = 0x278; KEEP(*(.DoubleExceptionVector.literal))
    . = 0x27c; KEEP(*(.DoubleExceptionVector.text))
    . = ALIGN(32);
    _vecbase_end = .;
  } > psram_seg

  /* Size entry.S copies to IRAM (bytes, multiple of 32). */
  _vecbase_size = _vecbase_end - _vecbase_start;

  /* Fail the link (instead of booting a broken image) if the XOS vectors
   * were not pulled in or did not land at their architectural offsets. */
  ASSERT(_WindowOverflow4 == _vecbase_start, "c62: window vectors missing/misplaced in .vecbase")
  ASSERT(_UserExceptionVector == _vecbase_start + 0x25c, "c62: _UserExceptionVector misplaced")
  ASSERT(_KernelExceptionVector == _vecbase_start + 0x23c, "c62: _KernelExceptionVector misplaced")
  ASSERT(_DoubleExceptionVector == _vecbase_start + 0x27c, "c62: _DoubleExceptionVector misplaced")

  .text : ALIGN(4)
  {
    _stext = .;
    /* entry.S first so the `j _dsp_start` in .entry_code stays in range */
    KEEP(*(.dsp_start.literal)) KEEP(*(.dsp_start.text))
    *(.entry.text)
    *(.init.literal) KEEP(*(.init))
    *(.fini.literal) KEEP(*(.fini))
    *(.ResetHandler.text)
    *(.literal .text .literal.* .text.* .stub)
    /* SDK "fast" code/data (_FAST_FUNC_RO etc.) simply runs from PSRAM here.
     * Not IRAM: the CSK6 gives the HiFi4 only ~4KB of usable IRAM (the stock
     * image's boot header says 0x1000 and it uses <2.5KB of it); code linked
     * at 0x5FF01C28 never ran. Hot paths can be locked into the I-cache. */
    *(.iram0.literal .iram0.text .iram.text)
    *(.sram.literal .sram.text .rtos.literal .rtos.text .clib.literal .clib.text)
    _etext = .;

    . = ALIGN(4);
    *(.rodata .rodata.* .sram.rodata .clib.rodata .rtos.rodata)
    KEEP(*(.eh_frame))
    . = ALIGN(4);
    KEEP(*crtbegin.o(.ctors)) KEEP(*(EXCLUDE_FILE(*crtend.o) .ctors)) KEEP(*(SORT(.ctors.*))) KEEP(*(.ctors))
    KEEP(*crtbegin.o(.dtors)) KEEP(*(EXCLUDE_FILE(*crtend.o) .dtors)) KEEP(*(SORT(.dtors.*))) KEEP(*(.dtors))

    /* Image is loaded straight into PSRAM, so .data needs no copy */
    . = ALIGN(4);
    _data_start = .;
    *(.data .data.* .sdata .sdata.* .sram.data)
    *(.clib.data .clib.percpu.data .rtos.percpu.data .rtos.data)
    /* XOS interrupt stack + handler table */
    . = ALIGN(16);
    KEEP(*(.intr.top))
    . = ALIGN(16);
    KEEP(*(.intr.data))
    _data_end = .;
  } > psram_seg

  .bss (NOLOAD) : ALIGN(16)
  {
    _bss_start = .;
    *(.dynsbss .sbss .sbss.* .scommon .dynbss)
    *(.bss .bss.* COMMON)
    *(.sram.bss)
    *(.clib.bss .clib.percpu.bss .rtos.percpu.bss .rtos.bss)
    . = ALIGN(4);
    _bss_end = .;
  } > psram_seg

  /* SDK "fast" data (_FAST_DATA_VI/_ZI, _DMA: driver state, DMA channel
   * bookkeeping, the 8KB XOS interrupt stack) in Data RAM 0, as in the stock
   * image, instead of PSRAM: the codec DMA interrupt path touches it every
   * 10 ms and must finish within the ~170 us the codec FIFOs last.
   * Initialized part loaded from PSRAM and copied by entry.S, rest zeroed. */
  .dram0.data : ALIGN(16)
  {
    _dram0_data_start = .;
    *(.dram0.rodata .dram1.rodata .dram0.data .dram1.data)
    . = ALIGN(4);
    _dram0_data_end = .;
  } > dram0_seg AT > psram_seg
  _dram0_data_load = LOADADDR(.dram0.data);

  .dram0.bss (NOLOAD) : ALIGN(16)
  {
    _dram0_bss_start = .;
    *(.dram0.bss .dram1.bss .dram0.zi)    /* .dram0.zi: GCC builds, see venus_cp.h */
    . = ALIGN(4);
    _dram0_bss_end = .;
  } > dram0_seg

  /* NPU-visible data. LUNA keeps its command blocks in .sharedmem.text.* and
   * parameter blocks in .sharedmem.bss; LUNA operands must live here too. */
  .sharedmem : ALIGN(16)
  {
    _sharedmem_start = .;
    *(.sharedmem.literal .sharedmem.literal.*)
    *(.sharedmem.text .sharedmem.text.*)
    *(.sharedmem.rodata .sharedmem.rodata.*)
    *(.sharedmem.data .sharedmem.data.*)
    . = ALIGN(4);
    _sharedmem_end = .;
  } > sharedmem_seg AT > psram_seg
  _sharedmem_load = LOADADDR(.sharedmem);

  .sharedmem.bss (NOLOAD) : ALIGN(16)
  {
    _sharedmem_bss_start = .;
    *(.sharedmem.bss .sharedmem.bss.*)
    . = ALIGN(4);
    _sharedmem_bss_end = .;
  } > sharedmem_seg
  /* The diagnostic mirror (c62_diag.h) uses the segment's last 4KB. */
  ASSERT(_sharedmem_bss_end <= 0x5febf000, ".sharedmem overlaps the diag mirror at 0x5FEBF000")

  /* Consumed by crt1-boards (linked via the min-rt specs, but not executed). */
  .bss.table : ALIGN(4)
  {
    _bss_table_start = .;
    LONG(ABSOLUTE(_bss_start))
    LONG(ABSOLUTE(_bss_end))
    _bss_table_end = .;
  } > psram_seg

  _end = .;

  .heap (NOLOAD) : ALIGN(16)
  {
    _heap_start = .;
    . += 64K;
    _heap_sentry = .;
  } > psram_seg

  .stack (NOLOAD) : ALIGN(16)
  {
    _stack_sentry = .;
    . += 32K;
    __stack = ALIGN(., 16);
  } > psram_seg

  .share_sram.data (NOLOAD) : ALIGN(32)
  {
    KEEP(*(.share_sram.data))
  } > share_sram_seg

  /DISCARD/ :
  {
    *(.ResetVector.text) *(.ResetVector.literal)
    *(.ResetHandler.literal)
    *(.note.*) *(.comment)
  }
}
