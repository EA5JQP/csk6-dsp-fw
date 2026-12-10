# audio_fw: open DSP audio firmware for OpenRTX on the Retevis C62

`audio_fw` runs on the HiFi4 DSP ("CP") of the ListenAI CSK6 SoC. It replaces ListenAI's
closed `dsp_firmware.bin`. OpenRTX on the Cortex-M33 ("AP") keeps using its audio driver
(`platform/drivers/audio/csk6_codec.c`, on top of ListenAI's "af" client library) unmodified.
The DSP owns the audio codec: microphone and BK4819 receive audio are captured, and speaker
and BK4819 transmit audio are played, all as 48 kHz 16-bit stereo, in 10 ms frames.

Status: in daily use on a stock radio (FM RX/TX, M17 TX/RX by ear). With the CPU caches
enabled (2026-11-15) the debug radio shows no codec FIFO glitches and no playback underruns. History and measurements are in `../../STATUS.md`.

## 1. System view

```
 Cortex-M33 (OpenRTX)                         HiFi4 DSP (this firmware)
 ---------------------                        ------------------------------------------
 csk6_codec.c                                                       ADC01 (mic | BK4819 RX)
   AudioSystem / AudioTrack / AudioRecord                              |  DMA ring, 4 x 10 ms
     | binder calls (LSF properties) ----URPC/mailbox---> service   capture_adc.c
     |                                                    thread      |  capture_take()
     | ICStream 3: frames  <---shared SRAM + URPC---- pump thread <---+
     | ICStream 0: frames  ----shared SRAM + URPC---> pump thread ---+
                                                                      |  playback_render()
                                                                    playback_dac.c
                                                                      |  DMA ring, 4 x 10 ms
                                                                    DAC01 (speaker | BK4819 TX)
```

- **Control:** the ARM calls the binder services: ServiceManager, AudioFlinger,
  AudioPolicyService, AudioTrack and AudioRecord. Each call is a synchronous LSF property set
  carrying a C struct (`af_proto.h`); the reply is a struct in shared memory.
- **Data:** ICStreams, i.e. FIFOs of whole 10 ms frames in AP SYS_RAM bank 4, which both cores
  address identically. Indices sit in shared memory; one URPC message per committed frame wakes
  the other side.
- **The LSF server** (inter-core framework) is ListenAI's code, compiled unmodified from
  the submodule `third_party/lsf/lsf_server` (OpenRTX's mirror of ListenAI's LSF module). This firmware
  supplies everything above it.

## 2. Modules

| File | Responsibility |
|---|---|
| `main.c` | Boot, threads, the bring-up sequence OpenRTX's LSF controller expects (fence 0 = "DSP ready", streams, properties) |
| `af_proto.h` | The wire contract, copied from the af client sources, with compile-time size and offset checks |
| `af_service.c` | The binder services, `setParameters`/`getParameters`, control blocks |
| `streams.c` | The three ICStreams, `capture_stream_put()`, `playback_render()` (volume, mute, flush, jitter buffer) |
| `audio_pump.c` | The 10 ms scheduler; runs only while audio is active |
| `capture_adc.c` / `capture_tone.c` | Capture backend: ADC01, or a 1 kHz test tone (`AUDIO_FW_TEST_TONE`) |
| `playback_dac.c` / `playback_null.c` | Playback backend: DAC01, or a real-time null sink (`AUDIO_FW_TEST_TONE`) |
| `fault.c`, `fault.h`, `lsf_assert.h` | Fault reporting: CPU exceptions, XOS fatal errors, LSF assertions, bring-up failures |
| `diag.h` | The diagnostic word map, readable over SWD |
| `compat/` | Shims so the LSF sources find the SDK's XOS headers |

The two backend pairs implement the same interface (`audio_fw.h`). The rest of the code
doesn't know which pair is built.

## 3. Threads, priorities and interrupts

XOS is preemptive and has no time slicing between equal priorities.

| Priority | Thread | Does |
|---|---|---|
| 9 | pump | All frame copies, codec ring refills, DAC state machine |
| 8 | bring-up | The LSF bring-up sequence, then exits |
| 7 | service | Binder calls (queued by the LSF RPC thread), codec setup for capture |
| 6 | heartbeat | 1 Hz counter in DIAG1 |
| (LSF) | RPC threads | Created by `lsf_connect()`; URPC message dispatch |

The DMA completion callbacks run in interrupt context. They do two things only: re-arm a codec
ring, and recover from codec FIFO overruns/underruns. They never copy audio and never touch an
ICStream.

**Shared state** (`struct af_state` in `audio_fw.h`) is written by the service thread and read
by the pump.
- The fields are single words, and `volatile` stops the pump from caching them.
- Requests that must not be lost are sequence counters, not flags (`track_flush_seq`).
- The DAC is owned by the pump thread alone: track START only sets `track_running` and kicks the
  pump.
- Capture starts in the service thread, because OpenRTX touches ADC01 registers as soon as the
  record START call returns. The ordering of `s_running` in `capture_adc.c` makes that safe
  against the higher-priority pump.

## 4. Data path and timing

**Capture.**
1. ADC01's DMA writes a ring of 4 frames, re-armed from the completion interrupt once per ring.
2. On each tick the pump compares its read position with the DMA's current destination address
   (`ADC_PDM_DmaAddr`).
3. It invalidates every finished frame from the cache, then commits it to ICStream 3.
4. If the ARM's FIFO is full, the frame is dropped and counted.

**Playback.**
1. The DAC's DMA reads a ring of 4 frames. Each tick, the frames it has finished are re-rendered
   through `playback_render()` and written back from the cache.
2. The DAC's crystal is therefore the playback clock. OpenRTX produces frames on its own clock,
   and a 2-frame **jitter buffer** sits between the two:
   - after a track start, a flush or an underrun, frames are taken only once 2 are queued;
   - an underrun (ARM late) costs one silent frame and a refill.
3. **Latency:** 2 frames of jitter buffer plus up to 3 frames of ring, roughly 30–50 ms.

**Why rings, why re-arm once per ring.**
- The codec FIFOs hold 16 samples, about 170 µs at 48 kHz stereo.
- Re-arming a DMA transfer goes through the SDK's APC and DMA drivers. With driver data in PSRAM,
  that took up to 260 µs.
- With the driver data now in Data RAM 0 (section 5) the path is fast, and re-arming once per
  40 ms keeps the exposure low.
- The controller's auto-reload, which would avoid re-arming entirely, doesn't work on this DMA:
  the transfer stops after the first block.

**FIFO faults.** On an overrun or underrun the SDK's APC interrupt handler disables the channel,
so the pending DMA transfer would never complete. The callbacks switch the channel back on. The
SDK's `*_Abort()` is deliberately not used in interrupt context: it waits for the DMA FIFO to
drain into a disabled channel, which never happens.

## 5. Memory placement

| Where | What | Why |
|---|---|---|
| AP SYS_RAM bank 4, `0x200C0000` (`SHARE_SRAM`) | ICStream FIFOs and shares, control blocks, LSF allocator pools, codec DMA rings | Same address on both cores and for the DMA. Cached on the CP: writeback before hand-over, invalidate before reading foreign data |
| HiFi4 Data RAM 0, `0x5FDE0000` (`.dram0.*`, `boards/c62`) | SDK driver state, DMA channel bookkeeping, the XOS interrupt stack | Local and uncached: the interrupt path must not miss in PSRAM. The stock image does the same |
| HiFi4 Data RAM 1, `0x5FEBF000` | Diagnostic words | Readable through the ARM's debug port |
| PSRAM, `0x60000000` | Code, data, heap, thread stacks | Loaded there by the ARM |

Control blocks (`audio_track_cblk_t`) put every field on its own 32-byte cache line. Each core
writes back only the lines it owns, so neither ever overwrites the other's fields.

## 6. Power behaviour

- The codec is powered at the first record or track start and stays powered, like the stock
  firmware.
- **DAC standby:** 3 s after the last track stops (`DAC_STANDBY_MS`), the DAC's ring is no longer
  re-armed and the DMA stops (`RUNNING → STOPPING → IDLE`). A new track restarts it, and also
  cancels a pending standby.
- **Idle pump:** the pump's 10 ms timer runs only while a record or track runs or the DAC hasn't
  reached standby. Outside that, the CP sleeps in XOS's idle `waiti`, apart from the 100 Hz
  system tick and the 1 Hz heartbeat.

## 7. Faults

See `fault.h`. CPU exceptions, XOS fatal errors, LSF `IC_ASSERT`s and bring-up failures are
recorded: DIAG0 becomes `0xDEAD0000 | code`, and the code, PC/line and cause go to the diagnostic
words. The faulting thread stops; the others keep running where possible, so the report stays
readable.

The DSP cannot restart itself usefully: the ARM owns the LSF session and only rebuilds it when it
reloads the DSP. So containment and visibility are the goal.

The mailbox transport (`modules/urpc/src/urpc_mbox_server.c`, c62 port) withdraws a DSP→ARM
message the ARM hasn't read within 20 ms. A rebooting ARM would otherwise take that stale
interrupt before it has a handler, and hang until a power cycle.

## 8. Build, flash, observe

```bash
R=$PWD; podman exec -w $R hifi4-dev bash -c \
  "cmake -S apps/audio_fw -B build/audio_fw -DSDK_PATH=$R && cmake --build build/audio_fw -j"
JLINK_DIR=~/tools/jlink-venus tools/flash_dsp_jlink.sh build/audio_fw/venus_cp.bin   # SWD radio
tools/jlink_diag.sh                                                                  # DIAG0/DIAG1
tools/afw_diag.sh -w 5                                                               # audio words by name
```

Stock radios are flashed over the serial cable with cskburn, after a full flash backup (OpenRTX's
`platform/targets/c62/README.md`).

CMake options:
- `AUDIO_FW_TEST_TONE`: test-tone capture and null playback, no codec access. It separates
  codec problems from transport problems.
- `AUDIO_FW_TRACE`: per-interrupt trace words.
- `AUDIO_FW_DEFINES`: extra definitions for test builds. `CMAKE_C_FLAGS` doesn't work, because
  `sdk.cmake` sets the compiler flags itself. Test hooks:
  - `DAC_STANDBY_MS=<ms>`: shorter standby delay.
  - `DAC_STANDBY_STRESS_FRAMES=<n>`: force a standby every n frames while audio runs, to exercise
    the standby races.
  - `AUDIO_FW_FAULT_TEST=1|2`: trigger an assertion or an illegal instruction after bring-up.

The diagnostic words (`diag.h`) start at AP `0x280BF0C0`. `tools/afw_diag.sh` reads them over
SWD by name (the map is parsed from `diag.h`) while the radio runs; reads are non-intrusive.

## 9. Verified, and known limits

**Verified on hardware:**
- clean boot with OpenRTX, and FM RX/TX plus M17 TX by ear on a stock radio;
- streaming for minutes with codec glitches around 1 in 17,000 frames;
- 218 forced standbys under load with no stall;
- the fault paths: assertion and illegal instruction;
- ARM reboot while streaming, with the stale mailbox message withdrawn.

**Limits:**
- one track and one record, 48 kHz only, no mixing;
- ICStream 1 is connected but unused;
- `getParameters` only knows the keys `setParameters` stores;
- a merely slow ARM (over 20 ms without reading the mailbox) costs one stream message, which the
  streams tolerate;
- M17 RX and the 1-hour soak are not yet verified.
