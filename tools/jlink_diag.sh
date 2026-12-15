#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# Read the DSP's shared-PSRAM diag words through J-Link (ARM debug port), no UART needed.
# See docs/jlink.md §6 and boards/c62/include/c62_diag.h.
#
#   tools/jlink_diag.sh        one read
#   tools/jlink_diag.sh -w     repeat every second (Ctrl+C to stop)
#
# Env: JLINK_EXE (default /opt/SEGGER/JLink/JLinkExe), JLINK_DEVICE (Cortex-M33),
#      JLINK_SPEED (1000; at 4000 attach fails and J-Link falls back to connect
#      under reset, which reboots the radio, see docs/jlink.md §8)

# Diag words are read from their SRAM mirror (HiFi4 Data RAM 1, AP 0x280BF000), because
# PSRAM (0x30000000 on the ARM) reads as noise through the debug port. Needs a DSP image
# built with the mirror (boards/c62/include/c62_diag.h) and an ARM build with C62_ENABLE_SWD
# if the radio is in NORMAL mode. exec DisableAutoUpdateFW keeps newer DLLs off the probe.
JLINK_EXE="${JLINK_EXE:-/opt/SEGGER/JLink/JLinkExe}"
JLINK_DEVICE="${JLINK_DEVICE:-Cortex-M33}"
JLINK_SPEED="${JLINK_SPEED:-1000}"

CMD=$(mktemp --suffix=.jlink)
trap 'rm -f "$CMD"' EXIT
# mem32 <addr>, <count>: count is parsed as hex. 7 words = 0x280BF000..0x280BF018.
# No halt: Cortex-M debug access reads memory while the core runs.
printf 'exec DisableAutoUpdateFW\nconnect\nmem32 0x280BF000, 7\nqc\n' > "$CMD"

read_once() {
    "$JLINK_EXE" -device "$JLINK_DEVICE" -if SWD -speed "$JLINK_SPEED" \
        -autoconnect 1 -nogui 1 -CommandFile "$CMD" 2>&1 |
    awk '$1 ~ /^280BF000/ && $2 == "=" { st=$3; mg=$4; d0=$6; a=1 }
         $1 ~ /^280BF010/ && $2 == "=" { d1=$3; dd=$5; b=1 }
         END {
           if (!(a && b)) { print "no data (probe/connection problem; run JLinkExe by hand)"; exit 1 }
           printf "status=%s magic=%s diag0=%s diag1=%s dead=%s\n", st, mg, d0, d1, dd }'
}

if [ "$1" = "-w" ]; then
    while true; do printf '%s ' "$(date +%T)"; read_once; sleep 1; done
else
    read_once
fi
