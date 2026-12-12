# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

A base for writing firmware for the HiFi4 DSP ("CP", Xtensa core `venus_hifi4`, RTOS XOS) of the ListenAI CSK6 on the c62 board. It is ListenAI's `hifi4-base` SDK (first commit = untouched vendor import) plus a c62 board port taken from the earlier `../helloworld_c62dsp` project. The ARM side ("AP", Cortex-M33, Zephyr/OpenRTX) is built from OpenRTX (branch `Retevis-c62`); it loads the DSP image from flash `0x100000` into PSRAM and boots the CP.

## Environment the scripts expect

Installing the toolchains and build images is handled outside this repository. The scripts in `tools/` only expect:

- `git submodule update --init` (`third_party/lsf`: OpenRTX/listenai-modules-lsf, branch `openrtx-c62`, ListenAI's LSF module).
- docker or rootless podman (`DOCKER=` overrides). Every container bind-mounts the repo at the **same absolute path**.
- The GNU toolchain xtensa-gcc-venus (default compiler): a release or build at `$XTENSA_GCC_VENUS`, else `../xtensa-gcc-venus`; CMake and make on the host.
- Only for Cadence's xt-clang (`XTENSA_TOOLCHAIN=xcc`): a container (`HIFI4_CONTAINER`, default `hifi4-dev`) with Cadence RI-2021.7 in `$XT_DEVTOOLS` (default `/opt/hifi4`).
- cskburn for flashing over serial. The ARM firmware (OpenRTX) is built and flashed from its own repository.
- Radio link: USB-serial (`/dev/ttyUSB0`) for cskburn; optionally a J-Link (`JLINK_DIR`, `SETUP.md` section 3) and a local `.mcp.json` (`docs/jlink.md` section 8).
- Optional GNU toolchain: `$XTENSA_GCC_VENUS` or `../xtensa-gcc-venus` (see below).

Check with `tools/build_c62.sh`: it should print the path of `build/audio_fw/venus_cp.bin`.

## Build / flash

No tests or linters. GCC builds run on the host; Cadence's toolchain lives in a container (docker or podman) that bind-mounts the repo at the same absolute path. CI (`.github/workflows/ci.yml`) builds every app with the pinned xtensa-gcc-venus release (`.github/actions/xtensa-gcc-venus`) and checks that audio_fw's image doesn't depend on the build directory; a tag `v*` publishes `dsp_firmware.bin` and its SHA-256 (`release.yml`).

```bash
git submodule update --init
tools/build_c62.sh                          # apps/audio_fw -> build/audio_fw/venus_cp.{elf,bin,map} -> dsp_firmware.bin
APP=foo tools/build_c62.sh                  # build apps/foo
CMAKE_ARGS="-DAUDIO_FW_TEST_TONE=ON" tools/build_c62.sh   # audio_fw without codec access
cskburn -s /dev/ttyUSB0 -C 6 -b 115200 -v --verify-all 0x100000 dsp_firmware.bin   # DSP region only, BOOT mode
```

- The DSP image is flashed separately at `0x100000`, next to OpenRTX at `0x0`; the ARM image doesn't embed it (OpenRTX's build only downloads its pinned DSP image, `C62_DSP_FIRMWARE_URL`/`SHA256`). `tools/build_c62.sh` deletes `build/<app>` on every run and copies the `.bin` to `./dsp_firmware.bin`. Over SWD: `tools/flash_dsp_jlink.sh`.
- Flashing needs BOOT mode. Afterwards **power-cycle in NORMAL mode**, otherwise nothing runs.
- GNU toolchain (default, `-DXTENSA_TOOLCHAIN=gcc`; `xcc` for Cadence's xt-clang), with `XTENSA_GCC_ROOT`/`XTENSA_GCC_SUPPORT` pointing at a release or build of github.com/OpenRTX/xtensa-gcc-venus (default: `$XTENSA_GCC_VENUS`, else `../xtensa-gcc-venus` next to this repo). `-ffile-prefix-map` keeps build paths out of the image (`cmake/sdk.cmake`). `float` compiles to the FPU with xt-clang's calling convention (floats in `aed0`..`aed15`), so GCC and xt-clang objects can call each other, and scalar float code runs at about xt-clang's speed (`apps/fp_bench`). The FPU rules are the same as with xt-clang: coprocessor 1, enabled lazily per XOS thread, no floats in interrupt handlers. `double` is software. No HiFi4 intrinsics in C and no SIMD vectorization: 2-way SIMD loops go through the toolchain's `hwfp` library (assembly). GCC contracts `a * b + c` into `madd.s` and xt-clang doesn't (`-ffp-contract=off` for identical results). `audio_fw` runs with either. For GCC, `cmake/lsf_sources.cmake` compiles LSF from a patched copy in the build tree. GCC aligns only what C requires: byte arrays or byte-only structs used as words need an explicit `aligned` (xt-clang aligned them by itself).
- CMake options: `CSK6_CHIP` = `CSK6001` (default, production silicon) or `CSK6001_MPW` (engineering sample; compiles out the AP2CP sub-IRQ support), defined in `cmake/sdk.cmake`. `DSP_UART_LOG` (CP prints on UART2 TX @ PB8; check the pin is free first; UART2 is also the OpenRTX console). It is defined in the **app's** `CMakeLists.txt` (hello_world, lsf_test), not in the SDK; `apps/audio_fw` has no console at all and uses the diag words instead (its options: `AUDIO_FW_TEST_TONE`, `AUDIO_FW_TRACE`, `AUDIO_FW_DEFINES`, see `apps/audio_fw/README.md`).

## The audio firmware

`apps/audio_fw` is the DSP firmware OpenRTX's c62 audio driver runs on (replacing ListenAI's closed image): LSF bring-up, the binder audio services, ADC01 capture and DAC01 playback over ICStreams. Architecture, threads, timing, memory placement and test hooks: `apps/audio_fw/README.md`; project history and measurements: `STATUS.md`. Stock radios are flashed with cskburn after a full flash backup (OpenRTX's `platform/targets/c62/README.md`).

## Build system

`cmake/sdk.cmake` stands in for ListenAI's unavailable `cmake` submodule (`sdk.py`). Apps keep the vendor API: `include(${SDK_PATH}/cmake/sdk.cmake)` before `project()`, then `add_binary_target(name)` (applies `sdk_vars.cmake` flags, builds `modules/` as static libs `xos dbg bsp driver opicpy urpc`, creates `name.elf` + `name.bin`), then `set_link_script(name dir)`. If `dir` has a `board.cmake` it is included (that's `boards/c62`); otherwise `dir` is used as an LSP via `-mlsp`. Toolchain root: `$XT_DEVTOOLS` (default `/opt/hifi4`) + `RI-2021.7-linux`. To add an app, copy `apps/hello_world` and point `set_link_script` at `${SDK_PATH}/boards/c62`.

## Boot path (boards/c62) — differs from the vendor LSP on purpose

The vendor min-rt LSP image (`arch/min-rt` in the vendor import `460f9fe`; reset vector at `0x60000000`, VECBASE `0x60000400`) does **not** match what the c62 ARM loader expects. `boards/c62` reproduces the layout that was proven on hardware:

- `c62_dsp.ld`: a 0x48-byte header at `0x60000000` (values copied from the production DSP image; word 2 = VECBASE, entry `_dsp_start`), then `.entry_code`. Vectors are linked at `0x60008700` using the vendor per-vector offsets, with a 4-byte literal slot before each vector (XOS vectors are built with `-mlongcalls`). Code, data, bss, heap 64K and stack 32K are in PSRAM; `.data` is not copied, because the image is loaded in place. SDK fast code (`.iram0.text`) is folded into PSRAM too. SDK fast data (`.dram0.*`: driver state, DMA bookkeeping, the 8KB XOS interrupt stack) lives in HiFi4 Data RAM 0 at `0x5FDE0000`, copied/zeroed by `entry.S`, as in the stock image: from PSRAM the codec DMA interrupt path was too slow for the 16-entry codec FIFOs (~1.5% of 10 ms frames glitched). Moving code into IRAM did not work (code linked at `0x5FF01C28` never ran; the stock image uses only ~2.5KB of IRAM).
- `entry.S`: `_bootstrap_entry` writes boot status/magic, sets VECBASE from the header and jumps to `_dsp_start`. `_dsp_start` invalidates caches, **enables them** (TLB cache attributes `0x2222424F`: write-back for AP SRAM `0x2xxxxxxx` and PSRAM `0x6xxxxxxx`, as the stock image does; out of reset everything is uncached, which made all code ~25x slower until 2026-11-15), copies the vectors to IRAM `0x5FF00000`, switches VECBASE, zeroes BSS, copies/zeroes `.sharedmem` and Data RAM 0 (`.dram0.*`), sets WindowStart/Base, ATOMCTL, MEMCTL and PS (WOE=1), then `callx8 main`. Boot stage markers `0x201`/`0x202`/`0x204` go to the diag mirror at AP `0x280BF040`. The standard crt1 `_start` is linked (via `-mlsp=min-rt` specs) but never runs, so there are no C++ constructors and no libc init.
- `main()` must follow the vendor sequence: `xos_set_clock_freq(CRM_GetCpFreq())`, create threads, `xos_start_system_timer(0, freq/100)`, `xos_start(0)`. Without the system timer, `xos_thread_sleep*` and XOS timers never fire (that was the root of several problems in `docs/history/milestone1-mailbox-ipc-issues.md`).
- Windowed ABI everywhere. Never `call0` into C.

## NPU (LUNA)

`third_party/luna` holds ListenAI's prebuilt `libluna.a` for `venus_hifi4` (from github.com/LISTENAI/thinker; see its README for the register protocol). LUNA operands and LUNA's own `.sharedmem.*` sections must be in HiFi4 Data RAM 1 (`0x5FE00000`, = AP SHMEM `0x28000000`), because LUNA maps `0x5FE00000` to NPU address 0. `c62_dsp.ld` places `.sharedmem.*` at `0x5FEA0000` (128KB, same as ListenAI's Thinker LSP and the stock firmware; LMA in PSRAM), leaving `0x5FE00000`-`0x5FEA0000` (640KB) for NPU working memory, and `entry.S` copies/zeroes it, so put NPU buffers in `__attribute__((section(".sharedmem.bss")))`. `apps/npu_test` is the smoke test (results mirrored at AP `0x280BF040`). `apps/npu_bench` times batch-1 int8 matrix-vector products (a small neural vocoder's 13 layers) on the NPU and the HiFi4 (results at AP `0x28060000`, decoded by `apps/npu_bench/read_results.sh`). NPU limits found: at most 64 KB of matrix per `luna_mat_mul_*` call (larger ones give silently wrong results; split by rows), no PSRAM operands, ~530 cycles fixed cost per call.

## Debugging

By default the CP has no console. `boards/c62/include/c62_diag.h` writes shared-PSRAM words that the ARM firmware prints once per second: `0x60700000` boot status, `0x60700004` magic, `0x6070000C` DIAG0, `0x60700010` DIAG1, `0x60700018` = `0xDEAD0000` if `main` returns. Always use the helpers (they do `dhwb` + `dsync`). `0x60700014` is not visible to the ARM. PSRAM reads over SWD return noise, so `c62_diag.h` also mirrors every word into Data RAM 1 at CP `0x5FEBF000` = AP `0x280BF000`, which `tools/jlink_diag.sh` reads. hello_world markers: DIAG0 `0xCC00000N` = boot stages, `0xCAFE_nnnn` = 1 Hz counter, `0xDEAD_xxxx` = XOS fatal error code. DIAG1 `0xBEEF_nnnn` = 4 Hz counter. Optional UART logging uses `CLOG*` from `modules/debug` after `logInit()`. Calling `CLOG*` without `logInit()` would crash (no output function set).

## J-Link

See `docs/jlink.md`. A `jlink` MCP server can be configured in a local, git-ignored `.mcp.json` (`docs/jlink.md` section 8; device `Cortex-M33`, SWD, J-Link install at `/opt/SEGGER/JLink`). Its `read_memory` tool can read the DSP diag words directly. In short: J-Link reaches only the **ARM** core (SWD on `GPIO_A_00` SWCLK / `GPIO_A_01` SWDIO, generic device `Cortex-M33`). It cannot debug the HiFi4. `tools/jlink_diag.sh [-w]` reads the DSP diag words from their Data RAM mirror through the ARM debug port. `tools/flash_dsp_jlink.sh image.bin` flashes only the DSP region over J-Link with ListenAI's J-Link 7.58 in `~/tools/jlink-venus` (stock J-Link rejects the flash loader), without BOOT mode, given SWD is reachable (OpenRTX built with `C62_ENABLE_SWD`); full procedure and pitfalls in `SETUP.md`. Never use ListenAI's generated `launch.json` unchanged: its `monitor flash erase` also wipes the DSP image at `0x100000`.

## Known issues and pitfalls

- `docs/history/milestone1-mailbox-ipc-issues.md`: obsolete, kept for history. On this base `apps/lsf_test` runs `lsf_init()` + `lsf_connect()` and the OpenRTX ARM side prints `DSP synced` (see `SETUP.md` section 8). The old failures were not mailbox problems. Two traps for any new c62 DSP app: (1) `entry.S` must zero the 16 bytes below `__stack`, otherwise the first register-window overflow (3rd nested `call8`) faults inside `_WindowOverflow8` and the CP hangs; (2) never call `CLOG*` without `logInit()`, build with `-DCLOG_LEVEL=0` instead. LSF (`lsf_*`) is not part of this SDK; `apps/lsf_test` and `apps/audio_fw` compile its `lsf_server` from `third_party/lsf`. Only URPC is in `modules/urpc`.
- `docs/helloworld-status.md`: history of the previous project (VECBASE bootstrap order, UART pinctrl on the ARM side, `-O2`/`-Os` dead-code elimination of benchmark loops: use `volatile` results and runtime seeds such as `xos_get_ccount()`).
- The SDK libraries log too (`ADC_PDM_Initialize` etc.): an app without `logInit()` must build them with `CLOG_LEVEL=0` as well (see `apps/audio_fw/CMakeLists.txt`, `foreach(lib xos dbg bsp driver opicpy urpc)`), or the first driver log line blocks the calling thread.
- An ARM reboot while the DSP streams leaves one unread CP->AP mailbox message (`REG_CP_MAILBOX_IRQ`, `0x46100028`, write-1-to-clear); OpenRTX enables its mailbox interrupt before it has a handler and hangs in `Default_Handler` until a power cycle. `modules/urpc/src/urpc_mbox_server.c` withdraws an unread message after 20 ms, and `tools/flash_dsp_jlink.sh` clears it before rebooting.
- XOS has no time slicing between equal priorities. Threads at the same priority must block or yield.
- `modules/xos` is compiled with `-Werror` and strict warnings.
