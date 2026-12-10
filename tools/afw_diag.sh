#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# afw_diag.sh [-w SECONDS] [name...]
#
# Read apps/audio_fw's diagnostic words over SWD (ARM debug port, J-Link) and print them with
# their names. The word map is taken from apps/audio_fw/diag.h at run time (enum diag_word,
# DW_* in order from AP 0x280BF0C0), so this script never goes stale. Names are given in lower
# case without the prefix, e.g. `afw_diag.sh cap_frames play_underruns`; none = all words.
# -w SECONDS repeats the read every SECONDS seconds until interrupted.
#
# Reads only (DIAG0/DIAG1 and the Data RAM 1 mirror); the radio keeps running. Needs SWD access:
# BOOT mode, or OpenRTX built with C62_ENABLE_SWD.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/.." && pwd)
JLINK=${JLINK:-/opt/SEGGER/JLink/JLinkExe}
DIAG_H=$ROOT/apps/audio_fw/diag.h

interval=
if [ "${1:-}" = -w ]; then interval=$2; shift 2; fi

# DW_* enumerators in declaration order, up to DW_COUNT.
names=$(sed -n '/enum diag_word/,/DW_COUNT/p' "$DIAG_H" |
        grep -o '^\s*DW_[A-Z0-9_]*' | sed 's/^\s*DW_//' | grep -v '^COUNT$' | tr 'A-Z' 'a-z')
count=$(echo "$names" | wc -l)

CMD=$(mktemp)
trap 'rm -f "$CMD"' EXIT
# DIAG0/DIAG1 (+0C, +10), then the audio words; mem32's count is parsed as hex.
printf 'exec DisableAutoUpdateFW\nconnect\nmem32 0x280BF00C, 2\nmem32 0x280BF0C0, %X\nqc\n' \
       "$count" > "$CMD"

read_once() {
    "$JLINK" -device Cortex-M33 -if SWD -speed 1000 -autoconnect 1 -nogui 1 \
             -CommandFile "$CMD" </dev/null 2>&1 | grep '^280BF' |
    awk -v names="$(echo $names)" -v want="$*" '
        { for (i = 3; i <= NF; i++) w[n++] = $i }
        END {
            if (n < 2) { print "no data (SWD not reachable?)"; exit 1 }
            nn = split(names, nm, " "); nw = split(want, wl, " ")
            for (i = 1; i <= nw; i++) sel[wl[i]] = 1
            printf "%s diag0=%s diag1=%s", strftime("%T"), w[0], w[1]
            for (i = 1; i <= nn; i++) {
                if (nw && !(nm[i] in sel)) continue
                v = w[i + 1]
                # bit fields and codes in hex, counters in decimal
                if (nm[i] ~ /^state$|gains|faults|volume|withdrawn|_err$|code|info|evt|binder|result|format/)
                    printf " %s=%s", nm[i], v
                else
                    printf " %s=%d", nm[i], strtonum("0x" v)
            }
            print ""
        }'
}

if [ -z "$interval" ]; then
    read_once "$@"
else
    while :; do read_once "$@"; sleep "$interval"; done
fi
