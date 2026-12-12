#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# Build a CP (DSP) app and copy its image to ./dsp_firmware.bin. The ARM
# firmware (OpenRTX) is built in its own repository; the DSP image is flashed
# separately at 0x100000.
#
#   tools/build_c62.sh                         # apps/audio_fw
#   APP=hello_world tools/build_c62.sh         # another app under apps/
#   CMAKE_ARGS="-DCSK6_CHIP=CSK6001_MPW" tools/build_c62.sh
#   XTENSA_TOOLCHAIN=xcc tools/build_c62.sh    # Cadence xt-clang
#
# GCC (default) builds on this machine with CMake: the toolchain is
# xtensa-gcc-venus, from XTENSA_GCC_VENUS or else ../xtensa-gcc-venus (README).
# xt-clang builds in the HIFI4_CONTAINER container (default hifi4-dev), which
# bind-mounts this repository at the same absolute path (SETUP.md section 1).

set -e

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
APP="${APP:-audio_fw}"
XTENSA_TOOLCHAIN="${XTENSA_TOOLCHAIN:-gcc}"
APP_DIR="$PROJECT_ROOT/apps/$APP"
BUILD_DIR="$PROJECT_ROOT/build/$APP"
BUILD="rm -rf '$BUILD_DIR' &&
    cmake -S '$APP_DIR' -B '$BUILD_DIR' -DSDK_PATH='$PROJECT_ROOT' -DXTENSA_TOOLCHAIN=$XTENSA_TOOLCHAIN $CMAKE_ARGS &&
    cmake --build '$BUILD_DIR' -j"

[ -d "$APP_DIR" ] || { echo "No such app: $APP_DIR"; exit 1; }

case "$XTENSA_TOOLCHAIN" in
gcc)
    echo "=== Building DSP app '$APP' with GCC ==="
    bash -c "$BUILD"
    ;;
xcc)
    HIFI4_CONTAINER="${HIFI4_CONTAINER:-hifi4-dev}"
    # docker, or rootless podman (DOCKER=... to choose)
    DOCKER="${DOCKER:-$(command -v docker || command -v podman)}"
    [ -n "$DOCKER" ] || { echo "Neither docker nor podman found"; exit 1; }
    echo "=== Building DSP app '$APP' with xt-clang in $HIFI4_CONTAINER container ==="
    "$DOCKER" exec -w "$PROJECT_ROOT" "$HIFI4_CONTAINER" bash -c "$BUILD"
    ;;
*)
    echo "XTENSA_TOOLCHAIN must be gcc or xcc"; exit 1
    ;;
esac

DSP_BIN=$(ls "$BUILD_DIR"/*.bin | head -n1)
cp "$DSP_BIN" "$PROJECT_ROOT/dsp_firmware.bin"
echo "DSP image: $DSP_BIN -> dsp_firmware.bin"
