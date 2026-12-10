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

`tools/build_c62.sh` builds with the GNU toolchain
[xtensa-gcc-venus](https://github.com/OpenRTX/xtensa-gcc-venus) and CMake (see
below); `XTENSA_TOOLCHAIN=xcc tools/build_c62.sh` uses Cadence's xt-clang instead, in
the `hifi4-dev` container (`SETUP.md` section 1). Releases of `audio_fw` are built
by CI (see Releases below). The image goes at flash offset `0x100000`, next to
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

Build options: `APP=<dir under apps/>` (e.g. `hello_world`, `lsf_test`),
`CMAKE_ARGS="-DAUDIO_FW_TEST_TONE=ON -DCSK6_CHIP=CSK6001_MPW"`.

## Toolchains

The apps build with [xtensa-gcc-venus](https://github.com/OpenRTX/xtensa-gcc-venus)
(default): GCC 14.2, binutils and newlib for this core, with hardware floating point
(`float` on the HiFi4 FPU, xt-clang's calling convention, so objects from both
compilers can be linked together). Cadence's xt-clang (RI-2021.7, needs a Cadence
license) still works with `-DXTENSA_TOOLCHAIN=xcc`; `audio_fw` runs with either.

1. Get the toolchain: unpack a release of xtensa-gcc-venus (Linux x86_64) next to this
   repository and rename its top directory to `../xtensa-gcc-venus`, or build it from
   source there (`./build.sh`, podman, about 25 min). Elsewhere: `export XTENSA_GCC_VENUS=/path/to/it`.

2. Build: `tools/build_c62.sh` (CMake and make on this machine), or directly:

   ```bash
   cmake -S apps/audio_fw -B build/audio_fw -DSDK_PATH=$PWD && cmake --build build/audio_fw -j
   ```

   The image is `build/audio_fw/venus_cp.bin` (other apps: change `apps/audio_fw`).
   Build paths are mapped out of the image (`-ffile-prefix-map`), so the same sources
   give the same image wherever they are built; CI checks it.

3. Flash only the DSP region (`0x100000`), keeping the radio's OpenRTX:
   - over SWD: `JLINK_DIR=~/tools/jlink-venus tools/flash_dsp_jlink.sh build/audio_fw/venus_cp.bin`
     (`SETUP.md` section 3), then check it with `tools/afw_diag.sh`;
   - over the serial cable, in BOOT mode:
     `cskburn -s /dev/ttyUSB0 -C 6 -b 115200 -v --verify-all 0x100000 build/audio_fw/venus_cp.bin`.

Differences from xt-clang: no HiFi4 intrinsics in C and no SIMD vectorization (2-way SIMD
goes through the toolchain's `hwfp` library, in assembly); `double` is software; GCC
contracts `a * b + c` into `madd.s` (`-ffp-contract=off` for xt-clang's results); GCC
aligns only what C requires (byte-only objects used as words need `aligned`). LSF is
compiled from a patched copy for GCC (`cmake/lsf_sources.cmake`).

## Releases

[release-please](https://github.com/googleapis/release-please) keeps a release pull
request open on `main` (`.github/workflows/release.yml`, `release-please-config.json`).
Its version and `CHANGELOG.md` follow the commit subjects since the last release.
Merging it tags `vX.Y.Z[-rc.N]`, builds `audio_fw` from the tag and publishes a GitHub
release with `dsp_firmware.bin`, `dsp_firmware.bin.sha256` and `dsp_firmware.elf`:
the URL and SHA-256 that OpenRTX's C62 build pins (`C62_DSP_FIRMWARE_URL`/`_SHA256`).

Releases are prereleases for now, numbered `0.1.0-rc.1`, `0.1.0-rc.2`, ...: `feat`,
`fix` and breaking changes all bump the `rc` number. To release another version, put a
`Release-As: 0.1.0` footer in a commit message (for example in an empty
`chore: release 0.1.0` commit); later changes then go to `0.1.1-rc.1` (`fix`) or
`0.2.0-rc.1` (`feat`, breaking).

## Commit messages

Commit subjects follow [Conventional Commits](https://www.conventionalcommits.org/):
`type(area): summary`, where the area is the app, module or directory, as in

```
feat(audio_fw): resample the 8 kHz streams on the DSP
fix(bsp): clear the mailbox before enabling its interrupt
build: pin xtensa-gcc-venus v0.1.0
```

| Type | Use for | Release |
|---|---|---|
| `feat` | something the DSP image can do that it couldn't | listed under Features |
| `fix` | a bug fix in the image | listed under Bug Fixes |
| `perf` | the same behaviour, faster or smaller | listed under Performance |
| `build` | toolchain, CMake or compiler flags (can change the image) | listed under Build |
| `revert` | reverting an earlier commit | listed under Reverts |
| `docs`, `ci`, `refactor`, `test`, `style`, `chore` | everything else | not listed, no release on its own |

`type(area)!: summary`, or a `BREAKING CHANGE:` footer, marks a change that needs a
matching OpenRTX (for example a changed mailbox or LSF interface). Each commit of a pull
request is checked with [commitlint](https://commitlint.js.org/) and its
`config-conventional` preset, which also wants the summary to
start in lower case and the header and body lines to stay within 100 characters. The
pull request title is checked too (`.github/workflows/commits.yml`). Each commit goes into
the changelog, so keep them one change each. Pull requests are merged with "Rebase and
merge", which keeps those commits as they are. A squashed pull request becomes one commit
with the title as its subject. Merge commits are turned off: they would repeat the pull
request title in the changelog. Release pull requests are squashed.

To check your commits before pushing:

```
npx -p @commitlint/cli -p @commitlint/config-conventional commitlint \
    --extends @commitlint/config-conventional --from origin/main
```

## Tests

Host unit tests for the portable parts of the firmware (the resampler), with Catch2
v3.13.0 (fetched by CMake at configure time) and the host's C/C++ compiler:

```bash
cmake -S tests -B build/tests && cmake --build build/tests -j &&
ctest --test-dir build/tests --output-on-failure
```

## NPU

This repository holds the DSP firmware only. The NPU (LUNA) experiments
(`apps/npu_test`, `apps/npu_bench`, `apps/fp_bench` and ListenAI's prebuilt
`libluna.a`) were removed; the last commit with them is `04227c3`.

## Layout

```
apps/<app>/          one CP application per directory (CMake project)
boards/c62/          boot header + linker script + entry.S + diag helpers
cmake/sdk.cmake      stand-in for ListenAI's (unavailable) cmake/sdk.py tooling
modules/             vendor SDK libraries: xos, bsp, driver, debug(dbg), urpc, opicpy
third_party/lsf      [submodule] LSF inter-core framework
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
| `third_party/lsf` (submodule: OpenRTX/listenai-modules-lsf, ListenAI's LSF module, mirrored by OpenRTX and also used by OpenRTX's c62 target; `lsf_server` is compiled into `audio_fw` and `lsf_test`) | no license file upstream, as in OpenRTX's own use |

The CSK6011B datasheet referenced in `docs/` is not redistributed here; it is
available from ListenAI's documentation center (<https://docs.listenai.com>).

ListenAI's original SDK README: `docs/vendor-README.md`.
