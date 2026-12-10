#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 EA5JQP
# Flash ONLY the DSP image (flash offset 0x100000 = CPU 0x18100000) over J-Link,
# with ListenAI's J-Link 7.58 (see SETUP.md). Never touches the ARM image at 0x0.
# No BOOT mode needed: the core is caught at the ROM reset vector (DEMCR.VC_CORERESET +
# AIRCR.SYSRESETREQ), before OpenRTX starts, so the flash loader has a clean core. SWD must
# be reachable: BOOT mode, or an OpenRTX built with C62_ENABLE_SWD.
# At the end the DSP diag mirror (AP 0x280BF000 up to the last audio_fw word in apps/audio_fw/diag.h) is cleared, because Data RAM survives ARM
# resets and stale words would look like fresh output; then the ARM is rebooted, so OpenRTX
# reloads the DSP from flash.
#
#   tools/flash_dsp_jlink.sh [image.bin]     default: dsp_firmware.bin
#
# Env: JLINK_DIR (default ~/tools/jlink-venus), JLINK_SPEED (default 1000 kHz)

set -e
PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMG="$(realpath "${1:-$PROJECT_ROOT/dsp_firmware.bin}")"
JLINK_DIR="${JLINK_DIR:-$HOME/tools/jlink-venus}"
JLINK_SPEED="${JLINK_SPEED:-1000}"
DSP_ADDR=0x18100000

[ -f "$IMG" ] || { echo "No such image: $IMG"; exit 1; }
[ -x "$JLINK_DIR/JLinkExe" ] || { echo "No JLinkExe in $JLINK_DIR, see SETUP.md"; exit 1; }
SIZE=$(stat -c %s "$IMG")
# The DSP region is 1 MB (0x100000-0x200000; stock "IFLY" container, OpenRTX copies all of it)
[ "$SIZE" -le $((0x100000)) ] || { echo "Image too big for the 1 MB DSP partition"; exit 1; }

# Diag mirror to clear: board words from +0, audio_fw words from +0xC0, one per DW_* name.
DIAG_WORDS=$(sed -n '/enum diag_word/,/DW_COUNT/p' "$PROJECT_ROOT/apps/audio_fw/diag.h" |
             grep -c '^\s*DW_[A-Z0-9_]*,')
DIAG_END=$((0xC0 + 4 * DIAG_WORDS))

TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
# DisableAutoUpdateFW first: never let this older DLL touch the probe firmware.
cat > "$TMP/flash.jlink" <<EOS
exec DisableAutoUpdateFW
connect
h
w4 0xE000EDFC 0x01000001
w4 0xE000ED0C 0x05FA0004
sleep 300
mem32 0x18000000, 2
loadbin $IMG, $DSP_ADDR
savebin $TMP/readback.bin $DSP_ADDR $(printf '0x%x' "$SIZE")
mem32 0x18000000, 2
w4 0x46100028 0x00007FFF
w4 0xE000EDFC 0x00000000
w4 0xE000ED0C 0x05FA0004
qc
EOS

( cd "$JLINK_DIR" && timeout 300 ./JLinkExe -device Venus -if SWD -speed "$JLINK_SPEED" \
    -autoconnect 0 -nogui 1 -CommandFile "$TMP/flash.jlink" </dev/null ) | tee "$TMP/log.txt" \
    | grep -E "^1800|Flash download|Error|ERROR|Could not|not established"

if [ -f "$TMP/readback.bin" ] && cmp -s "$TMP/readback.bin" "$IMG"; then
    echo "DSP image flashed and verified ($SIZE bytes @ $DSP_ADDR)"
else
    # No reboot either: the J-Link was not reachable, or the flash holds something else now.
    echo "FAILED: the DSP region does not read back as $IMG (probe connected? see the log above)"
    exit 1
fi

# Before each reboot the CP->AP mailbox is cleared (REG_CP_MAILBOX_IRQ, W1C): a DSP that is
# streaming leaves one unread message there, and the rebooting OpenRTX enables its mailbox
# interrupt before it has a handler, then hangs in Default_Handler until a power cycle.
# (apps/audio_fw also withdraws it itself, see modules/urpc/src/urpc_mbox_server.c.)
#
# The first reboot (right after the flash loader) leaves the QSPI in a state where OpenRTX does
# not bring the DSP up. A second reboot does. The diag mirror is cleared just before it,
# because Data RAM survives ARM resets and stale words would look like fresh output.
sleep 6
cat > "$TMP/reboot.jlink" <<EOS
exec DisableAutoUpdateFW
connect
$(for o in $(seq 0 4 $((DIAG_END - 4))); do printf 'w4 0x%X 0\n' $((0x280BF000 + o)); done)
w4 0x46100028 0x00007FFF
w4 0xE000EDFC 0x00000000
w4 0xE000ED0C 0x05FA0004
qc
EOS
( cd "$JLINK_DIR" && timeout 120 ./JLinkExe -device Cortex-M33 -if SWD -speed "$JLINK_SPEED" \
    -autoconnect 0 -nogui 1 -CommandFile "$TMP/reboot.jlink" </dev/null ) >/dev/null 2>&1
echo "ARM rebooted: OpenRTX reloads the DSP. Read it with tools/jlink_diag.sh."
