# Project status

Last update: 2026-12-10. Goal (`docs/milestone2-plan.md`): replace ListenAI's closed DSP image
(`dsp_firmware.bin` at flash `0x100000`) with one built from this repo, which OpenRTX's c62 audio
driver (`csk6_codec.c`) accepts **unmodified**.

| Milestone / phase | State |
|---|---|
| 1. DSP boots under OpenRTX, LSF connects (`apps/lsf_test`) | done (before this log, see `SETUP.md` §8) |
| 2a. "DSP ready" and the three ICStreams | **done, verified on hardware** |
| 2b. Binder services (ServiceManager, AudioFlinger, Policy, Track, Record) | **done, verified** (`csk6codec_init()` succeeds) |
| 2c. Capture from ADC01 (mic left, BK4819 RX right) | **done, verified** without a speaker (DMA/stream counters) |
| 2d. Playback to DAC01 (speaker left, BK4819 TX right) | **done, verified** without a speaker (DMA/stream counters) |
| 2e. Hardening and integration | **done** (M17 TX/RX confirmed 2026-11-15): ARM-reboot hang and codec glitches fixed, code reviewed and restructured, jitter buffer, DAC standby, idle pump, fault reporting; first audible tests on a stock radio pass; user accepted the stock-radio testing as successful |

Branch `c62-audio-fw` (see "Repository state").

The NPU apps (`apps/npu_test`, `apps/npu_bench`, `apps/fp_bench`) and `third_party/luna` were
removed when the repository moved to OpenRTX (2026-12-14): it holds the DSP firmware only. The
entries below that use them refer to commit `04227c3` and earlier.

---

## 0. Latest: per-stream formats (2026-12-10)

Branch `per-stream-rates`, for OpenRTX's request to run the mic at 8 kHz (Codec2) and the BK4819
RX at 24 kHz (M17 demodulator) with filtering on the DSP: a polyphase FIR resampler
(`resampler.c`, host unit tests in `tests/`), a record on one channel set at 8/16/24/48 kHz, and
two tracks at their own rates (`apps/audio_fw/README.md` section 4). Today's OpenRTX (one 48 kHz
stereo track and record) runs unchanged: on radio #1 FM RX and M17 RX were clean by the counters
(5522 capture frames, no drops or faults), on radio #2 M17 TX and RX work by ear. Both radios run
that image (radio #2 without a DSP backup). The OpenRTX side (`csk6_codec.c` opening mono
streams at the rates it uses) is still to do.

## 0'''''. GCC with hardware floating point (2026-11-28)

xtensa-gcc-venus now compiles `float` to the HiFi4 FPU with xt-clang's calling convention
(floats in `aed0`..`aed15`; objects from both compilers link together), at about xt-clang's
speed. Its GCC testsuite run (88,571 passes) found and fixed literal, long-loop, `va_arg` and
LRA bugs before this build. `audio_fw` built with it (`build/audio_fw_gcc`, 130,356 bytes;
`dist/c62-openrtx-dsp/dsp_firmware_gcc_fpu.bin`): flashed over SWD it boots like the xt-clang
image (DIAG0 `2A000008`, 17 RPCs, state `0x0C`, no faults), and flashed over serial (DSP only)
the audio tested fine on air. How to build: `README.md`, "Building with the GNU toolchain".
The soft-float limits in the two GCC entries below no longer apply.

## 0''''. Hardware floating point under GCC (2026-11-16, removed 2026-11-20)

GCC can't allocate the HiFi4 FPU registers (AE_DR) and compiles float C to soft float
(`apps/fp_bench`: multiply-add 113 vs 7.1 cycles, `tanhf` 2,365 vs 363 with xt-clang).
`modules/hwfp` gave GCC builds a hardware path (inline asm + 2-way SIMD loops: `vdot` 1.7
cycles/element, `vtanh` 14) and `apps/hwfp_test` showed XOS saves the FPU (coprocessor 1)
lazily across preemption. audio_fw doesn't use it, so both were removed to keep the
repository to audio_fw; the last commit with them is `338fbb8`.

## 0'''. GCC builds (2026-11-15)

`-DXTENSA_TOOLCHAIN=gcc` builds the SDK and apps with a GNU toolchain for this core
(GCC 14.2, binutils 2.43.1, newlib 4.5; github.com/EA5JQP/xtensa-gcc-venus), no Cadence tools.
`hello_world` and `audio_fw` run: SWD radio stage 8, ~9,900 frames each way in 100 s, no
underruns or faults; stock radio #1 FM/M17 by ear fine (`dist/c62-openrtx-dsp/dsp_firmware_gcc.bin`).
Limits: no HiFi4 intrinsics in C (assembly only), soft float. GCC needed explicit alignment on
byte-only objects used as words (LSF message queues, `urpc_frame`, URPC stacks); LSF is compiled
from a patched copy (`cmake/lsf_sources.cmake`). `npu_test` and `npu_bench` (libluna) work the same under GCC (subframe on the NPU 89,435
cycles vs 89,330); npu_bench's HiFi4 matrix kernel in GCC inline asm: 1.53 MAC/cycle (xt-clang
intrinsics 2.20, which bundle FLIX).

## 0''. Caches enabled, NPU benchmark (2026-11-15)

**The CP ran without caches until now.** This core has no CACHEATTR register; its cache
attributes are TLB entries (`XCHAL_HAVE_MIMIC_CACHEATTR`), all "bypass" out of reset. The stock
image sets `0x2222424F` at boot (the header words `0x2222424F/0xE0000000/0x600000E3` we copied are
the literals of that code); our `entry.S` didn't, so all code and data in PSRAM and shared SRAM
were uncached. `entry.S` now applies it with the toolchain's `cacheattr_set`. Effect: HiFi4 code
25-30x faster; `audio_fw` on the SWD radio has 0 underruns and 0 codec FIFO faults (before: ~1
underrun/min, ~1 FIFO fault per 17k frames); audio checked by ear on stock radio #1 (FM, M17).

**NPU vs HiFi4** (`apps/npu_bench`, the 13 matrix-vector products of a small neural vocoder's subframe,
~746k MACs; budget 750,000 cycles per 2.5 ms subframe):

| | cycles / subframe | share |
|---|---|---|
| NPU (`luna_mat_mul_q7_int32`), weights in Data RAM 1 | 89,330 (~100k with layers split to 64 KB) | 12-13% |
| HiFi4 intrinsics kernel (2.2 MAC/cycle), weights in Data RAM 1 | 339,738 | 45% |
| HiFi4, weights in PSRAM (~125 MB/s) | 1,784,523 | over budget |

NPU: 8-10 MAC/cycle on large layers, ~530 cycles fixed per call, exact against the CPU. Limits:
at most 64 KB of matrix per call (silently wrong above; row splitting works), operands must be
in Data RAM 1 (PSRAM reads give garbage), int4 weights (`q7q3`, low nibble first) only in the
transposed layout (about 32k weights per call), no faster than int8. Memory is the constraint:
the 640 KB of Data RAM 1 left to the application hold at most ~640k int8 weights.

Radios: #1 = our experiments (open `audio_fw`), #2 = official releases only (upstream OpenRTX
`bc77d23d` + the pinned ListenAI DSP image, `dist/c62-openrtx-official/`; its stock backup in
`dist/c62-openrtx-dsp/backup_20261115_173722/`, two reads identical except the calibration
journal, which the stock firmware compacted between them).

## 0'. Review and restructuring of `apps/audio_fw` (2026-11-15)

The firmware was reorganized for readers outside the project; `apps/audio_fw/README.md` now
documents architecture, threads, timing, memory and power. Functional changes:

- **Backends behind one interface** (`audio_fw.h`): `capture_adc.c` / `capture_tone.c`,
  `playback_dac.c` / `playback_null.c`; `streams.c` holds the ICStream side
  (`capture_stream_put`, `playback_render`). `af_proto.h` has compile-time checks of every wire
  struct's size and of the control block layout.
- **Playback jitter buffer** (2 frames) after track start, flush and underrun; underruns and
  primes are counted separately. Steady state on the SWD radio: ~1 underrun per minute, during
  squelch churn.
- **DAC standby** 3 s after the last track stops (`RUNNING → STOPPING → IDLE`, race with a new
  START handled under masked interrupts). Stress build forcing a standby every 0.5 s: 218
  standbys in 90 s, no stall, no fault.
- **Idle pump**: the 10 ms timer stops when nothing runs (CP in `waiti`).
- **Fault reporting** (`fault.c`): CPU exceptions (XOS's default handler killed threads
  silently), XOS fatal errors, LSF `IC_ASSERT`s (`lsf_assert.h`) and bring-up failures set DIAG0
  to `0xDEAD0000 | code` plus code/PC/cause words. Tested on hardware with an injected assertion
  (line and file reported, audio kept running) and an illegal instruction (cause 0, PC in
  `bringup_task`, audio kept running).
- **Diagnostic word map** reorganized (`diag.h`, section 4); `tools/afw_diag.sh` prints it by name.
- Half-FIFO APC threshold re-measured with the fast interrupt path: full depth 0 ADC / 2 DAC
  faults in ~20k frames vs. half depth 1 / 0 in ~45k: no measurable difference, half kept.
- Final image on the SWD radio, 80 s: 0 faults, 0 codec FIFO faults, ~8,000 frames each way.
- `dist/c62-openrtx-dsp/` DSP images rebuilt from this code and flashed to the stock radio
  (DSP region only): **M17 TX and RX confirmed working** by the user. Milestone 2 closed.

## 0a. NPU smoke test (2026-11-15)

`apps/npu_test` on the SWD radio: **all three LUNA operations pass** (DIAG0 `0x900D0007`). NPU
clock 300 MHz, ID register `0x4476`, `luna_version()` `0x03000200`. Vector add (64 × q7) exact;
dot product exact (1331); 4×32 · 32×16 matrix multiply within ±1 LSB of the CPU reference (27/64
exact, the rest rounding vs. truncation), 7,142 CP cycles on the NPU against 198,713 for a plain
C loop (not a vectorized HiFi4 kernel). So `libluna.a`, the NPU clock/reset sequence and the
`.sharedmem` placement in Data RAM 1 work with this board port. The report is now mirrored to AP
`0x280BF040` (`mem32 0x280BF040, 10`).

## 0b. First stock radio (2026-11-15)

- Stock C62, chip ID `300EC702988F32DB`: full 4 MB backup (two identical reads,
  `dist/c62-openrtx-dsp/backup_20261115_300EC702988F32DB/`, copy in `backup/`), then flashed
  with the `dist/c62-openrtx-dsp` images (MD5 verified).
- First boot: `DSP ready`, `All services initialized`, no `csk6_codec` errors, factory TX
  calibration used.
- **FM RX audio heard on the speaker** (voice from a second radio) and **FM TX works** (mic
  → BK4819): capture and playback paths and their left/right order are correct.
- The Kenwood jack mutes the internal speaker while a plug is in: console (UART2 on that jack)
  and speaker cannot be used together.
- Audio quality judged fine by ear (no clicks heard), on RX and on TX.
- **M17 TX works**: a second radio hears a digital signal (no M17 receiver available to decode
  it, and no M17 transmitter to test M17 RX).
- Still to do from the test plan: voice prompts, M17 decode/RX, start/stop and power cycles,
  1-hour soak.

## 1. Test setup

Two radios:

- **SWD radio** (the one on the bench): OpenRTX built with `C62_ENABLE_SWD`, J-Link on the ARM's
  SWD pins, CH340 on UART2 (ARM console, `/dev/ttyUSB0`). **No speaker, no keyboard.** Audio can
  only be observed through DSP diag counters. Its FM squelch on 430.000 MHz opens by itself on
  noise, which starts the RX audio route (capture + playback) on its own; the green LED blinking
  is exactly that (OpenRTX `OpMode_FM`: green = RF squelch open), not a DSP effect.
- **Stock radio** (not yet used): for everything audible. Package: `dist/c62-openrtx-dsp/`.

Loop on the SWD radio (no BOOT mode, no manual steps):

```bash
R=$PWD; podman exec -w $R hifi4-dev bash -c "cmake --build build/audio_fw -j"
JLINK_DIR=~/tools/jlink-venus tools/flash_dsp_jlink.sh build/audio_fw/venus_cp.bin
tools/jlink_diag.sh        # + mem32 0x280BF0C0.. for the audio_fw counters (section 4)
```

---

## 2. What OpenRTX expects, and how `apps/audio_fw` provides it

OpenRTX (`platform/targets/c62/lsf.c`, `csk6_codec.c`, ListenAI's `af` client library) does, in
order: `lsf_init`/`lsf_connect`, waits on **fence 0** ("DSP ready"), connects **ICStreams 0, 1**
(playback, ARM produces) and **3** (capture, ARM consumes), then calls binder services over LSF
properties to set gains and sample format and to open a 48 kHz stereo record and track.

### 2.1 Structure (`apps/audio_fw/`, ~2400 lines)

See `apps/audio_fw/README.md` for the full description.

| File | Role |
|---|---|
| `main.c` | Boot, XOS threads, LSF bring-up: fence 0 + streams created before `lsf_connect()`, then `ICFence_syncWithRemote` + `ICFence_notify` ("DSP ready"), stream syncs |
| `af_proto.h` | The wire contract, copied from the `af` client sources, with static size/offset checks |
| `af_service.c` | The five services as LSF property handlers, run in a task (`LSF_PROPERTY_CONTEXT_TASK` + XOS msgq; `CONTEXT_NONE` does nothing in this LSF version). Replies are allocated from `g_pAllocator`, flushed, and returned as the int `lsf_set()` gives back to the client |
| `streams.c` | ICStreams 0/1/3; capture frames to the ARM; playback rendering with volume, mute, flush and jitter buffer |
| `capture_adc.c` / `capture_tone.c` | ADC01 → ring of 4×10 ms frames in shared SRAM, or a test tone |
| `playback_dac.c` / `playback_null.c` | Ring of 4×10 ms frames → DAC01 with standby state machine, or a null sink |
| `audio_pump.c` | Highest-priority thread on a 10 ms XOS periodic timer, stopped when idle |
| `fault.c`, `lsf_assert.h` | Fault capture and reporting |
| `diag.h` | Diagnostic word map |

Threads (priority): pump 9, bring-up 8 (exits), service 7 (binder calls), heartbeat 6.

### 2.2 Services (what the client really sends)

Only these calls go over the wire; the rest of the `af` API is local in the client:

- ServiceManager `getService(123 | 234)` → AudioFlinger / AudioPolicy binders.
- AudioFlinger `createTrack`, `openRecord`, `setParameters`, `getParameters`, master volume/mute.
  (Output sample rate, frame count and latency are hard-coded client-side: 16000 / 160 / 20.)
- AudioPolicy `getOutput` (→ handle 1), `getInput` (→ handle 2). Start/stop/release are local stubs.
- AudioTrack `getCblk`, `start`, `stop`, `flush`, `mute`, `pause`, unref (funcID −1).
- AudioRecord `getCblk`, `start`, `stop`, unref.

Details that matter:
- `setParameters` takes `key=value;...` (ADC/DAC gains in dB, `samplingRate`, `channels`); gains
  are applied to the codec immediately once it is set up.
- Record cblk: `frameCount 480`, `channels 2`, `streamID 0` (the client adds input base 3).
  Track cblk: `frameCount 1920`, `frameSize 4`, `channels 2`, `streamID 0`.
- `createTrack`'s `sharedBuffer` is **never NULL**: the client forwards the address of a local
  (`void **`). Rejecting non-NULL made the track open fail with −22 (fixed).
- Record and track START bring the codec up **synchronously**: OpenRTX writes ADC01 R6
  (`disableAdcHpf2()`) right after `AudioRecord_start()` returns and expects the ADC enabled.

### 2.3 Streams and memory

- ICStreams: 48 kHz, 16-bit, stereo, 480 samples/frame, 4 frames of FIFO, PCM buffers and
  `ICStreamShare` in **AP SYS_RAM bank 4** (`0x200C0000`, `.share_sram.data`, same address on both
  cores, `apAddrOffset 0`). The ARM zeroes the bank before starting the CP. ~46 KB of 64 KB used.
- Codec DMA rings (capture and playback, 4×1920 bytes each) also in bank 4. The stock image puts
  its capture buffer there too (`0x200C7800`).

### 2.4 Codec

- **ADC01** (AON codec), analog mic mode, 48 kHz OSR 250 from the 24 MHz XTAL (no audio PLL),
  16-bit, `RXCFG_MIXED` = interleaved L/R in one DMA stream, HPF1 on, HPF2 off. Order:
  `Initialize → PowerControl(FULL) → Control → SetVolume → SetMute(0) → Receive(START_NOW)`
  (`Control` needs the ADC powered).
- **DAC01**: 48 kHz **OSR 125** (driver table), XTAL clock, stereo source. Same order with `Send`.
  Starts with the first track; goes to standby (DMA stopped, codec powered) 3 s after the last.
- Gains reach the registers exactly as OpenRTX specifies them (checked: ADC A 9/9, D 0x5F/0x69;
  DAC A 9/3, D 0xE1/0xE1 = mic +6/+10 dB, RX +6/+20 dB, speaker −6/0 dB, TX −18/0 dB).
- DMA: one transfer per 4-frame ring, re-armed from the completion callback (every 40 ms). The
  pump finds finished frames from the DMA's current address (`ADC_PDM_DmaAddr`/`DAC_DmaAddr`,
  added to the SDK). FIFO overrun/underrun events are recovered by re-enabling the channel.

---

## 3. Problems found and fixed (chronological)

1. **ARM reboot loop after "All services initialized"** (2a). Not the DSP: OpenRTX's power-off
   check is `Vbat > 3 V`, and power-off on the C62 is a reset. The `C62_ENABLE_SWD` build already
   skipped the boot wait; now it also skips the shutdown check
   (`openrtx/src/core/threads.c` in a local OpenRTX checkout, `#ifndef C62_ENABLE_SWD`, uncommitted).
2. **`createTrack` −22** (2b): see `sharedBuffer` above.
3. **Record START never returned** (2d smoke test). The SDK libraries log at debug level; without
   `logInit()`, `logDbg()` writes into an uninitialized ring buffer/event and blocks the caller.
   `apps/audio_fw/CMakeLists.txt` now builds all SDK libraries with `CLOG_LEVEL=0` too.
4. **Streams died after seconds.** On an RX overrun / TX underrun the SDK's APC IRQ handler
   disables the channel and drops its DMA request, so the in-flight block never completes and the
   chain stops for good. Fix: re-enable the channel from the callback (`ADC_PDM_Enable` /
   `DAC_Enable`). `ADC_PDM_Abort`/`DAC_Abort` must **not** be used there: they spin until the DMA
   FIFO drains into the disabled channel, i.e. forever, with interrupts masked (hung the CP).
5. **ARM hung after a reboot while the DSP streamed** (needed a power cycle; happened on most
   J-Link flashes and would happen on power-off while receiving). Cause, confirmed over SWD: one
   unread CP→AP mailbox message (`REG_CP_MAILBOX_IRQ`, `0x46100028` = `0x4`); OpenRTX enables its
   mailbox IRQ at `POST_KERNEL 0` before URPC registers a handler → `Default_Handler`. Writing
   the bit back clears it (W1C) and the ARM then boots normally. Fixes, DSP side only (OpenRTX
   stays untouched):
   - `modules/urpc/src/urpc_mbox_server.c`: if the AP has not read a message within 20 ms, withdraw
     it and drop further sends (reported as sent) until the AP sends something again. Verified: a
     withdrawal happened on a reboot and the ARM came up.
   - `tools/flash_dsp_jlink.sh` clears the register before each reboot.
6. **Codec FIFO glitches** (~2% of frames per direction at first). Measured with ISR probes: the
   DMA re-arm inside the interrupt took up to **259 µs** and interrupt entry jittered by **176 µs**,
   while a 16-entry FIFO lasts ~170 µs. Steps:
   - APC stereo DMA threshold/burst from full to half FIFO depth (`apc_venus.c`): ~½ the faults.
     (The stock driver uses full depth; kept as extra margin.)
   - Re-arm once per 4-frame ring instead of every frame: capture faults ÷4, playback unchanged.
   - **Root cause:** SDK "fast" data (`.dram0.*`: APC/DMA driver state, DMA channel bookkeeping and
     the 8 KB **XOS interrupt stack**) was folded into PSRAM by the board port. Moved to HiFi4
     **Data RAM 0** (`0x5FDE0000`), as the stock image does. Result over 8 minutes: **1 capture
     glitch in 16,776 frames, 0 in ~45,000 playback frames.**
   - Tried without effect: DMA rings in PSRAM, SRAM or Data RAM 0; phase-aligning ADC and DAC
     block boundaries. Tried and abandoned: code in IRAM (code at `0x5FF01C28` never ran; the stock
     image uses only ~2.5 KB of IRAM), DMA auto-reload (`CFG_LO.RELOAD_*`: the transfer stops after
     the first block, then FIFO events storm at ~10 kHz).

Pitfalls noted on the way:
- J-Link reads and writes of **ARM RAM** bypass the M33's D-cache (old probe firmware). A write to
  OpenRTX's `rtxStatus` hung the ARM; reads of `state`/RSSI were stale. Only DSP diag words and
  peripheral registers are reliable over SWD.
- Python rewrites of the vendor sources turned CRLF files into LF; restored (diffs are minimal).

---

## 4. Diagnostics

DSP words in the Data RAM 1 mirror, read over SWD at AP `0x280BF000` (`tools/jlink_diag.sh` for
the boot words, `tools/afw_diag.sh [-w s] [name...]` for the audio words by name):

| AP address | Meaning |
|---|---|
| `+00` | boot status (1 = bootstrap done) |
| `+0C` DIAG0 | `0xCC00000N` boot, `0x2A0000nn` bring-up stage (`08` = running), `0xDEAD0000 \| code` fault (`fault.h`) |
| `+10` DIAG1 | `0xBEEFnnnn` 1 Hz heartbeat |
| `+40` | `entry.S` stage: `0x201` vectors, `0x202` bss/sharedmem/Data RAM 0, `0x204` before `main` |
| `+C0..+DC` | RPC count, last binder, funcID, result; state bits; rate; channels; setParameters count |
| `+E0..+F4` | capture: frames, drops, ADC setup error, gain registers, FIFO faults, rings |
| `+F8..+118` | playback: frames, underruns, primes, DAC setup error, gains, FIFO faults, rings, standbys, effective volume |
| `+11C..+130` | pump ticks, mailbox withdrawals (bit 31 = AP lost now), fault code and info words |
| `+134..+140` | per-interrupt trace (only with `AUDIO_FW_TRACE`) |

The authoritative map is the `enum diag_word` in `apps/audio_fw/diag.h`. The flash script zeroes
`+00..+140`; `af_service_init()` zeroes all audio words at boot.

---

## 5. Changes outside `apps/audio_fw`

All marked "c62 port" in the code.

**`boards/c62`** (all apps):
- `c62_dsp.ld`: `.dram0.*` in Data RAM 0 (`dram0_seg`, loaded from PSRAM); comment on IRAM.
- `entry.S`: copies/zeroes Data RAM 0 before C, boot stage markers, `callx8 main`.

**`modules/driver`** (vendor SDK):
- `apc_venus.c`: stereo DMA threshold = half FIFO; `apc_dual_channel_dma_addr()`.
- `dma_venus.c`: `dma_channel_cur_addr()`. `adc_pdm_venus.c` / `dac_venus.c`: `ADC_PDM_DmaAddr`,
  `DAC_DmaAddr`.
- `mbox.c` / `Driver_MBX.h`: `CSK_MBX_CP_CTRL_WITHDRAW`, `CSK_MBX_CP_CTRL_GET_TX`.

**`modules/urpc/src/urpc_mbox_server.c`**: send timeout, withdrawal, resume (section 3, item 5).

**`tools/flash_dsp_jlink.sh`**: clears the CP→AP mailbox before rebooting.

**`CLAUDE.md`**: memory layout, boot sequence, two new pitfalls.

**Local OpenRTX checkout** (branch `c62-enable-swd`, uncommitted):
- `threads.c`: skips the power-off check in `C62_ENABLE_SWD` builds.
- `platform.c`: the earlier boot-wait change.

**Builds checked:** `audio_fw`, `audio_fw` with `-DAUDIO_FW_TEST_TONE=ON`, `lsf_test`,
`hello_world`, `npu_test`.

---

## 6. Reverse engineering of the stock image

A local Ghidra project ("LUNA DSP") holds `dsp_firmware.bin` as raw
`Xtensa:LE:32:default` at `0x60000000`, with named functions (`ADC_PDM_Receive 0x60046C70`,
`apc_dual_channel_setup 0x60048AB0`, `AudioStreamInVenus_read 0x6001B200` / `_ctor 0x6001B130`,
`DAC_Send_Body 0x6004B228`) and labels (APC FIFO table `0x60069064`, IRAM image `0x60071648`).
Ghidra cannot decompile it (no HiFi4 FLIX support); `build/re/dis.sh <start> <stop>` disassembles
with the Xtensa toolchain instead. The Ghidra plugin can be driven over HTTP on `127.0.0.1:8089`.

Findings:
- The driver comes from a newer SDK (`cp_6012_nano`).
- APC FIFO depth is 16 on every channel, and the stereo threshold is the full depth, both the same
  as our original SDK.
- Capture: one 10 ms `ADC_PDM_Receive(START_NOW)` per read, then the thread waits on a semaphore.
  That is a thread-context re-arm at every frame, more exposed than our ISR re-arm per ring.
- Linked-list DMA is compiled in but unused.
- Driver data lives in Data RAM 0 (e.g. `0x5FDE19F4`).
- The IRAM image is ~2.5 KB and uses L32R from IRAM.
- Header words `0x8000/0x4000/0x1000` are cache-invalidate loop bounds, not memory sizes.

---

## 7. Open items (2e)

1. **Optional stock-radio extras** (accepted without them) (`dist/c62-openrtx-dsp/README.md`): voice prompts,
   M17 RX, start/stop and knob power cycles, 1-hour soak; listen for the new jitter buffer and
   DAC standby (first prompt after a quiet period complete).
2. **Default `dsp_firmware.bin`**: `tools/build_c62.sh` builds `audio_fw` now, but OpenRTX pins the
   stock image's SHA-256 (`C62_DSP_FIRMWARE_SHA256`); the open image is flashed separately for now.
3. Optional:
   - move XOS's own globals to Data RAM 0 as well;
   - fix the SDK's `apc_channel_read_LLP_internal()` range check (checks OUT channels for reads);
   - test the XOS fatal-error path (exception in interrupt context) on hardware.

---

## 8. Repository state

- Branch `c62-audio-fw`: `460f9fe` vendor import, `cc61da2` board port and milestone 1,
  `a80c9c7` audio firmware, `16251bc` first stock radio, then the restructuring above.
- Not tracked: flash backups (`backup/`, `dist/c62-openrtx-dsp/backup_*`), images in `dist/`,
  toolchain tarballs, `build/` (builds and `build/re/`, stock image copy + `dis.sh`).
- The SWD radio runs the final `audio_fw` image (DSP region only); its ARM image is the
  `C62_ENABLE_SWD` build with the `threads.c` change (local OpenRTX checkout, uncommitted).
