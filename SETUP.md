# Setup: building and flashing the c62 DSP image

Everything here was done on Fedora with rootless **podman**. The scripts in `tools/` use
`docker` if installed, else `podman` (`DOCKER=...` overrides). All commands run from the repo
root.

## 1. Toolchain container (DSP builds)

The image `localhost/hifi4-dsp-env:test` holds the Xtensa toolchain in `/opt/hifi4`.
The `hifi4-dev` container must bind-mount the repo at the **same absolute path**:

```bash
podman start hifi4-dev            # already created with the bind mount
podman inspect hifi4-dev --format '{{json .Mounts}}'   # Source == Destination == this repo
```

Building the image is not covered by this repository.

If the container does not exist, `tools/create_containers.sh` creates it (and the `csk6`
container for the lisa ARM build); or by hand:
`podman run -d --name hifi4-dev --userns=keep-id -v "$PWD:$PWD" -w "$PWD" hifi4-dsp-env:test tail -f /dev/null`.
A container with another name works too: `HIFI4_CONTAINER=<name> tools/build_c62.sh`.

## 2. Build a DSP app

```bash
R=$PWD APP=lsf_test
podman exec -w $R hifi4-dev bash -c "rm -rf build/$APP &&
  cmake -S apps/$APP -B build/$APP -DSDK_PATH=$R &&
  cmake --build build/$APP -j"
# -> build/$APP/venus_cp.{elf,bin,map}
```

Apps: `hello_world` (diag counters), `npu_test`, `lsf_test` (LSF server bring-up,
milestone 1 of a DSP image compatible with OpenRTX's LSF audio client).
`lsf_test` compiles the LSF server from
`OpenRTX/platform/targets/c62/modules/lib/lsf/lsf_server/src`.
`tools/build_c62.sh` does the same (`DSP_ONLY=1` to skip the ARM build).

## 3. Flash the DSP over J-Link (fully automated, no serial adapter)

The DSP image lives in flash at offset `0x100000` (CPU `0x18100000`), the ARM image at
`0x0`. **Only ever write the DSP region.** The boot ROM is in on-chip ROM, not flash.

### 3.1 One-time: ListenAI's J-Link build
Stock SEGGER J-Link V7.98i **rejects** ListenAI's flash loaders
(`FlashDevice.SectorInfo[] NumEntries = 2048, max. allowed = 512`). Use the J-Link 7.58
build ListenAI ships (see `src/install.ts` in github.com/LISTENAI/binary-jlink-venus,
cloned below as `binary-jlink-venus`):

```bash
mkdir -p ~/tools/jlink-venus ~/tools/dl && cd ~/tools/dl
curl -fL -C - -o jlink.tar.zst https://cdn.iflyos.cn/public/lisa-binary/jlink/jlink-7.58-linux_x64.tar.zst
sha256sum jlink.tar.zst     # 7bf75840bfd8ef6ac6aa4e48fe43262b91dea118a2114f4317729dd23007d5df (40038739 bytes)
zstd -dc jlink.tar.zst | tar -x -C ~/tools/jlink-venus
git clone https://github.com/LISTENAI/binary-jlink-venus.git
cp -r binary-jlink-venus/fixture/. ~/tools/jlink-venus/   # adds the "Venus" device + .FLM loaders
```

It is a third-party binary: it runs only from `~/tools/jlink-venus`, nothing is installed
system-wide. udev: the stock `99-jlink.rules` is already installed.

**Probe firmware:** 7.58 is newer than the probe's firmware (V9, May 2021) and could
auto-update it. Every command file must start with `exec DisableAutoUpdateFW`;
`tools/flash_dsp_jlink.sh` does. Check the probe still reports
`Firmware: J-Link V9 compiled May  7 2021 16:26:12`.

### 3.2 Flash
1. SWD must answer. **No BOOT mode needed** if OpenRTX was built with `C62_ENABLE_SWD`
   (section 5): the script catches the core at the ROM reset vector before OpenRTX runs
   (`DEMCR=0x01000001`, `AIRCR=0x05FA0004`), which gives the flash loader a clean core.
   Without that build, SWD only answers in BOOT mode (power off, hold the lower side key,
   power on, release; screen stays dark).
2. `tools/flash_dsp_jlink.sh [image.bin]` (default `dsp_firmware.bin`). It attaches at
   1 MHz with device `Venus`, writes only `0x18100000`.., reads it back and compares it.
   Takes about 5 s. It prints the words at `0x18000000` before and after (they must be
   `0009B188 18015FFD`, the OpenRTX vector table).
3. The script reboots the ARM at the end (`AIRCR.SYSRESETREQ`), so OpenRTX reloads the DSP.

Backups of the original flash are in `backup/` (read-only dumps, `savebin`):
`flash_arm_0x0_1M.bin`, `flash_dsp_0x100000_512K.bin`. To restore the DSP:
`tools/flash_dsp_jlink.sh backup/flash_dsp_0x100000_512K.bin` (it exceeds the size guard
only if the dump is full-size; trim it to the real image length first).

## 4. Reading the DSP

`tools/jlink_diag.sh [-w]` reads the shared-PSRAM diag words (`0x60700000..`) through the
ARM debug port. It uses the stock J-Link in `/opt/SEGGER/JLink` at 1 MHz, so it needs SWD
reachable (BOOT mode never starts the DSP; use a `C62_ENABLE_SWD` ARM build for NORMAL mode).
Markers: see `CLAUDE.md` (Debugging) and the header of `apps/lsf_test/main.c`
(`0x1F00000N` = lsf_init / entering lsf_connect / connected).

## 5. SWD with the radio running (ARM side, local branch)

OpenRTX branch `c62-enable-swd` (local, not pushed) adds `C62_ENABLE_SWD`: the speaker
enable (`GPIO_A_01`) is never driven and the LCD reset (`GPIO_A_00`) goes to an emulated
GPIO, so the debug port survives. Build: `west build -b c62 -d build . -- -DC62_ENABLE_SWD=ON`
(or the environment variable). Cost: no speaker, LCD reset only at power-on.

## 6. Pitfalls we hit

- **J-Link will not open ("Cannot connect to J-Link", 38 s hang)**: unplug/replug the probe.
- **JLinkExe hangs forever** when the device is not valid: it waits at a `Please specify
  device` prompt on stdin. Always pass `</dev/null`, redirect output to a file and use `timeout`.
- **Attaching halts the core** (DHCSR `0x00030003`). In BOOT mode a halted ROM no longer
  answers cskburn. After `g` the debug port stops answering until a reset. Don't mix J-Link
  and cskburn without a power-cycle in between.
- **cskburn** (in `localhost/openrtx-c62`, `/opt/cskburn/bin/cskburn`) cannot reset the radio
  through a plain CH340 adapter, so it needs a manual BOOT power-cycle each time. Hence J-Link.
  From a rootless container it needs `--userns=keep-id --device /dev/ttyUSB0 --group-add keep-groups
  --security-opt label=disable`.
- **Never** use `monitor flash erase` / chip erase / the loader at `0x18000000`: it also
  wipes the DSP image or the ARM firmware.
- `pkill -f <name>` kills your own shell if the name appears in the command line.
- The ARM build pins the stock DSP image by sha256 (`C62_DSP_FIRMWARE_SHA256` in
  `OpenRTX/platform/targets/c62/CMakeLists.txt`); an OpenRTX image embedding our own DSP
  image needs that check relaxed (not done yet).

## 7. Findings from the first NORMAL-mode run (ARM built with `C62_ENABLE_SWD`)

- Writing the ARM image to `0x0` replaces OpenRTX itself, not a bootloader (the boot ROM is
  on-chip; the c62 devicetree says "no bootloader"). Offsets above ~0x57000 held other data
  (calibration etc.) that the loader leaves alone: it only erases the sectors it programs.
- The first `loadbin` of the ARM image failed with `PC of target system has unexpected
  value after preparing target`; a fresh attach and a second try worked. Retry once.
- SWD works with the radio running (NORMAL mode) with the `C62_ENABLE_SWD` build.
- **A power-cycle with the J-Link attached may not remove power** (suspected back-powering
  through the probe; not verified). After the first "power-cycle" the ROM was still in its
  download loop (PC `0x20FC`, `VTOR=0`, stale SRAM); after a full power-off it booted OpenRTX
  (`VTOR=0x18000000`). Fully power the radio off, with the probe's target connection
  unplugged if needed, before expecting a fresh boot.
- **The flash loader fails while OpenRTX is running** (`Timeout while preparing target, core
  does not stop`; the compare fails before any erase, nothing is lost). Fix: catch the core at
  the ROM reset vector first (see 3.2). Then it works in NORMAL mode too, no BOOT mode.
- **OpenRTX starts the DSP only after the "power button" check**: `platform_init_csk6()` loops
  until `platform_getVbat() > 3000` (mV). A board powered through the probe, with no battery,
  never gets past it and the DSP is never loaded. Local change: that wait is skipped when
  `C62_ENABLE_SWD` is set.
- **PSRAM reads over SWD return noise.** ARM address `0x30000000` (not `0x60000000`, which is
  the DSP's view) is readable but returns `AAAAAAAA`-like data at every address. DSP diag words
  are therefore mirrored into HiFi4 Data RAM 1 (CP `0x5FEBF000` = AP `0x280BF000`, readable), see `c62_diag.h`.
- CP state registers from the ARM side (`0x46000000`+): `CP_CTRL1` +0x08 (RUNSTALL),
  `AP_CTRL1` +0x14, `CORE_CLK_CFG` +0x30, `SW_RESET_CP` +0x54, `CP_CTRL2` +0x5C (boot address).
  With the SWD build running they read `0`, `0`, `0x44204871`, `1`, `0x60000000`.
- Halting the ARM with `h` and resuming with `g` is safe with the SWD build.
- The ARM build does not embed the DSP image: it only pins and copies it next to
  `zephyr.bin`; the DSP is flashed separately at `0x100000`.

## 8. DSP bring-up status under OpenRTX (milestone 1, `apps/lsf_test`)

Workflow that works end to end, no BOOT mode, no serial adapter, nothing manual:
`build (podman) -> tools/flash_dsp_jlink.sh image.bin -> read the diag mirror`.

- **Reboot twice.** The first ARM reboot right after the flash loader does not reliably bring the
  DSP up; the script therefore reboots again after 6 s. Before each reboot it also clears the
  CP->AP mailbox (`0x46100028`): a streaming DSP leaves one unread message there, which hangs the
  rebooting OpenRTX in `Default_Handler` until a power cycle (see milestone 2 below).
- **Clear the mirror before rebooting.** Data RAM survives ARM resets: old values look like fresh
  output. The script zeroes AP `0x280BF000..FF` before the final reboot.
- **Read the DSP**: `tools/jlink_diag.sh`, or `mem32 0x280BF000,N` (mirror, CP `0x5FEBF000`):
  `+0x00` boot status (1 = bootstrap done), `+0x0C` DIAG0, `+0x10` DIAG1, `+0x40..` entry.S stage
  markers `0x101..0x107` (`MARK n`), `+0x80..` clock debug values, `+0x100/+0x140` call-depth probe.
- **ARM console**: UART2 at 115200 on the CH340 shows Zephyr boot (`lsf_dsp_init: Auto load DSP
  firmware...`, `lsf_controller_init`). Capture it while rebooting over SWD.
- **Verified**: the CP is released and runs the image: bootstrap, cache invalidation, vector copy,
  VECBASE switch (all markers), `main()`, the NPU clock enable and inline clock code. CP clock is
  **300 MHz** (root source 8, N=1, M=1).
- **Resolved (milestone 1): the DSP LSF server connects to OpenRTX.** DIAG0 reads `0x1F000003`
  (`lsf_connect()` returned) and the ARM console prints `lsf_controller_init: DSP synced`.
  Two root causes, both now fixed in the tree:
  1. **First register-window overflow killed the CP.** The core has 32 address registers, so the
     third nested `call8` spills `_dsp_start`'s frame. `_WindowOverflow8` reads the "caller's sp"
     from `a1-12` of that frame and then stores through it. `.stack` is NOLOAD, so that slot held
     the `0xFF` flash fill the ARM copies in after the image; the stores faulted inside the handler
     (double exception, endless loop). `entry.S` now zeroes the 16 bytes below `__stack` (the
     standard crt1 does the same). Symptom: calls deeper than 2 hang (`CRM_GetCpFreq()`,
     `xos_thread_create()`).
  2. **`CLOG*` without `logInit()` hangs** (`IC_Allocator_ctor` logs with `CLOGD`). `apps/lsf_test`
     builds with `CLOG_LEVEL=0` unless `DSP_UART_LOG=ON`.
- Dead ends, for the record: VECBASE in IRAM vs PSRAM made no difference, nor did enabling the NPU
  clock first; the old loader's `AP2CP_INTE`/`CP2AP_INTE` writes are not needed for the connect.
- CP clock under OpenRTX: 300 MHz (root source 8, N=1, M=1).
- Next (milestone 2): ServiceManager and AudioFlinger/AudioPolicy services on top of `lsf_server`,
  until `AudioSystem_initialize`, `AudioTrack_ctor` and `AudioRecord_ctor` succeed in OpenRTX.

## 9. Milestone 2: the audio firmware (`apps/audio_fw`)

Done: OpenRTX's audio runs on `apps/audio_fw` (architecture in `apps/audio_fw/README.md`, full
history and measurements in `STATUS.md`). Working notes for this setup:

- **Build and flash** as in sections 2-3 with `apps/audio_fw` (now the default app of
  `tools/build_c62.sh` and `tools/build_flash_c62.sh`). Stock radios: cskburn over the K-plug
  serial cable, each `cskburn` run in a fresh BOOT mode entry, full 4 MB backup first (~12 min
  per read at 115200 baud).
- **Observe**: the audio_fw diag words start at AP `0x280BF0C0` (`apps/audio_fw/diag.h`); read them
  with `mem32` over SWD while the radio runs. DIAG0 `0x2A000008` = bring-up complete,
  `0xDEAD000n` = fault (`apps/audio_fw/fault.h`).
- **Do not write ARM RAM over J-Link**: the probe firmware ignores the M33's D-cache; a write to
  OpenRTX's `rtxStatus` hung the ARM. Reads of cached ARM RAM are unreliable too. DSP diag words
  and peripheral registers are fine.
- **The SWD radio has no speaker or keys.** Its FM squelch (430.000 MHz) opens on noise every few
  seconds, which starts and stops the RX audio route: enough to exercise capture and playback, not
  to test standby or audio by ear (use the stock radio for that). The green LED is that squelch.
- **Test builds** go through `-DAUDIO_FW_DEFINES=...` (`CMAKE_C_FLAGS` is ignored by `sdk.cmake`).
