# hifi4-base (CSK6 / c62 port)

Base project for writing software for the HiFi4 DSP ("CP") of the ListenAI CSK6
on the c62 board. It is ListenAI's `hifi4-base` SDK (XOS, BSP, drivers, URPC,
logging) plus a board port that produces an image the c62 ARM firmware
(OpenRTX) can load and boot.

Its main application is **`apps/audio_fw`**, an open replacement for ListenAI's
closed DSP audio firmware that OpenRTX's c62 audio driver runs on unmodified
(see `apps/audio_fw/README.md`; project status in `STATUS.md`).

## Quick start

```bash
git submodule update --init      # third_party/lsf (ListenAI's LSF, OpenRTX mirror)
tools/build_c62.sh               # apps/audio_fw -> build/audio_fw/venus_cp.bin, ./dsp_firmware.bin
```

`tools/build_c62.sh` runs in the `hifi4-dev` container (Cadence toolchain, image not
built here; `SETUP.md` section 1). The image goes at flash offset `0x100000`, next to
OpenRTX at `0x0` (OpenRTX's `platform/targets/c62/README.md`); to write only the DSP
region over the serial cable, in BOOT mode:

```bash
cskburn -s /dev/ttyUSB0 -C 6 -b 115200 -v --verify-all 0x100000 dsp_firmware.bin
```

After flashing, **power-cycle the device in NORMAL mode**. With `audio_fw`, the
OpenRTX console (UART2) shows `DSP ready` and `All services initialized`; the
DSP's own state is read over SWD (`tools/jlink_diag.sh`, `apps/audio_fw/diag.h`).
On a stock radio, back up the whole 4 MiB flash first (OpenRTX's
`platform/targets/c62/README.md`).

Build options: `APP=<dir under apps/>` (e.g. `hello_world`, `lsf_test`,
`npu_test`), `CMAKE_ARGS="-DAUDIO_FW_TEST_TONE=ON -DCSK6_CHIP=CSK6001_MPW"`.

## Building with the GNU toolchain (xtensa-gcc-venus)

The DSP apps also build without Cadence's tools, with
[xtensa-gcc-venus](https://github.com/EA5JQP/xtensa-gcc-venus): GCC 14.2, binutils
and newlib for this core, with hardware floating point (`float` on the HiFi4 FPU,
xt-clang's calling convention, so objects from both compilers can be linked
together). `audio_fw` runs with either compiler.

1. Build the toolchain once (podman, about 25 min), next to this repository:

   ```bash
   cd .. && git clone https://github.com/EA5JQP/xtensa-gcc-venus.git
   cd xtensa-gcc-venus && ./build.sh      # -> x-tools/xtensa-venus-elf/, image xtensa-gcc-build
   ```

   Elsewhere: `export XTENSA_GCC_VENUS=/path/to/xtensa-gcc-venus`.

2. Build an app with `-DXTENSA_TOOLCHAIN=gcc`, in the toolchain's `xtensa-gcc-build`
   image (it has CMake). Mount the parent directory so that `../xtensa-gcc-venus`
   resolves at the same path:

   ```bash
   R=$PWD; podman run --rm --userns=keep-id --security-opt label=disable \
       -v "$(dirname "$R"):$(dirname "$R")" -w "$R" xtensa-gcc-build bash -c \
       "cmake -S apps/audio_fw -B build/audio_fw_gcc -DSDK_PATH=$R -DXTENSA_TOOLCHAIN=gcc &&
        cmake --build build/audio_fw_gcc -j"
   ```

   The image is `build/audio_fw_gcc/venus_cp.bin` (other apps: change `apps/audio_fw`).
   `tools/build_c62.sh` uses Cadence's container and doesn't build with GCC.

3. Flash only the DSP region (`0x100000`), keeping the radio's OpenRTX:
   - over SWD: `JLINK_DIR=~/tools/jlink-venus tools/flash_dsp_jlink.sh build/audio_fw_gcc/venus_cp.bin`
     (`SETUP.md` section 3), then check it with `tools/afw_diag.sh`;
   - over the serial cable, in BOOT mode:
     `cskburn -s /dev/ttyUSB0 -C 6 -b 115200 -v --verify-all 0x100000 build/audio_fw_gcc/venus_cp.bin`.

Differences from xt-clang: no HiFi4 intrinsics in C and no SIMD vectorization (2-way SIMD
goes through the toolchain's `hwfp` library, in assembly); `double` is software; GCC
contracts `a * b + c` into `madd.s` (`-ffp-contract=off` for xt-clang's results); GCC
aligns only what C requires (byte-only objects used as words need `aligned`). LSF is
compiled from a patched copy for GCC (`cmake/lsf_sources.cmake`).

## Tests

Host unit tests for the portable parts of the firmware (the resampler), with Catch2
v3.13.0 (fetched by CMake at configure time) and the host's C/C++ compiler:

```bash
cmake -S tests -B build/tests && cmake --build build/tests -j &&
ctest --test-dir build/tests --output-on-failure
```

## Neural networks on the NPU

Neural networks for the NPU (training with Linger, packing and running with
Thinker, and a demo app built against this repository) are developed in a
separate repository, c62-nn.

## Layout

```
apps/<app>/          one CP application per directory (CMake project)
boards/c62/          boot header + linker script + entry.S + diag helpers
cmake/sdk.cmake      stand-in for ListenAI's (unavailable) cmake/sdk.py tooling
modules/             vendor SDK libraries: xos, bsp, driver, debug(dbg), urpc, opicpy
third_party/         luna (NPU library); lsf [submodule]: LSF inter-core framework
tests/               host unit tests (Catch2)
tools/               DSP build script; resampler filter generator; J-Link flash and diag helpers
                     (see docs/jlink.md)
docs/                J-Link guide, mailbox/IPC investigation, history from helloworld_c62dsp
```

## License

The work in this repository (the c62 board port, `cmake/`, `apps/`, `tools/`
and the documentation) is licensed under the
**GNU General Public License v3.0 or later** (`LICENSE`), the same license as
OpenRTX, whose DSP firmware it is.

Third-party code keeps its own license and copyright notices:

| Component | License |
|---|---|
| ListenAI `hifi4-base` SDK (`modules/bsp`, `driver`, `urpc`, `opicpy`, `debug`, `apps/hello_world`, `sdk_vars.cmake`), imported unmodified in the first commit | Apache-2.0: upstream now ships a `LICENSE` with the same sources, as ListenAI confirmed (2026-11); copy in `LICENSES/Apache-2.0.txt`; per-file headers are kept as they are (some say BSD-3-Clause, some carry a ChipSky Technology copyright). Files changed here say so at the top |
| `modules/debug` tinyprintf | LGPL-2.1-or-later |
| `modules/xos` (Cadence XOS) | MIT-style, see the file headers |
| `third_party/luna` (ListenAI `libluna.a`) | Apache-2.0, `third_party/luna/LICENSE` |
| `third_party/lsf` (submodule: OpenRTX/listenai-modules-lsf, ListenAI's LSF module, mirrored by OpenRTX and also used by OpenRTX's c62 target; `lsf_server` is compiled into `audio_fw` and `lsf_test`) | no license file upstream, as in OpenRTX's own use |

The CSK6011B datasheet referenced in `docs/` is not redistributed here; it is
available from ListenAI's documentation center (<https://docs.listenai.com>).

ListenAI's original SDK README: `docs/vendor-README.md`.
