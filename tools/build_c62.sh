#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# Build a CP (DSP) app in the hifi4-dev container and copy its image to
# ./dsp_firmware.bin. The ARM firmware (OpenRTX) is built in its own
# repository; the DSP image is flashed separately at 0x100000.
#
#   tools/build_c62.sh                 # apps/audio_fw
#   APP=hello_world tools/build_c62.sh # another app under apps/
#   CMAKE_ARGS="-DCSK6_CHIP=CSK6001_MPW" tools/build_c62.sh
#
# HIFI4_CONTAINER (default hifi4-dev) names the toolchain container, which
# bind-mounts this repository at the same absolute path (SETUP.md section 1).

set -e

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
APP="${APP:-audio_fw}"
HIFI4_CONTAINER="${HIFI4_CONTAINER:-hifi4-dev}"
# docker, or rootless podman (DOCKER=... to choose)
DOCKER="${DOCKER:-$(command -v docker || command -v podman)}"
[ -n "$DOCKER" ] || { echo "Neither docker nor podman found"; exit 1; }
APP_DIR="$PROJECT_ROOT/apps/$APP"
BUILD_DIR="$PROJECT_ROOT/build/$APP"

[ -d "$APP_DIR" ] || { echo "No such app: $APP_DIR"; exit 1; }

echo "=== Building DSP app '$APP' in $HIFI4_CONTAINER container ==="
"$DOCKER" exec -w "$PROJECT_ROOT" "$HIFI4_CONTAINER" bash -c "
    rm -rf '$BUILD_DIR' &&
    cmake -S '$APP_DIR' -B '$BUILD_DIR' -DSDK_PATH='$PROJECT_ROOT' $CMAKE_ARGS &&
    cmake --build '$BUILD_DIR' -j
"

DSP_BIN=$(ls "$BUILD_DIR"/*.bin | head -n1)
cp "$DSP_BIN" "$PROJECT_ROOT/dsp_firmware.bin"
echo "DSP image: $DSP_BIN -> dsp_firmware.bin"
