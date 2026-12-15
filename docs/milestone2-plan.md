# Milestone 2 plan: a DSP audio firmware OpenRTX accepts

Written 2026-11-14, after milestone 1 (DSP LSF server connects, ARM prints `DSP synced`).
Read `SETUP.md` (build/flash/debug loop, section 8 = status) and `CLAUDE.md` first.

Markers used below: **[verified]** = read in source or observed on hardware in milestone 1,
**[check]** = inferred, confirm before relying on it.

## 1. Goal and acceptance

Replace ListenAI's closed DSP image with one built from this repo that OpenRTX's c62 audio
driver (`platform/drivers/audio/csk6_codec.c` in OpenRTX's c62 audio branch) works with, unmodified.

Done when, with our image at flash `0x100000` and the OpenRTX `C62_ENABLE_SWD` build:

1. ARM console (UART2, 115200, `/dev/ttyUSB0`) shows `DSP ready` and `All services initialized`.
2. `csk6codec_init()` succeeds: no `csk6_codec` `LOG_ERR` lines (gains, sample format,
   `AudioRecord_ctor`, layout checks, `AudioTrack_ctor`).
3. Capture delivers 48 kHz stereo 16-bit frames (mic left, BK4819 RX right) and playback
   consumes them (speaker left, BK4819 TX right), for minutes, without the ARM worker's
   `IO_TIMEOUT_MS` (1 s) errors.

Not in scope: NPU/LUNA, VAD, echo capture, sample-rate conversion, mixing several tracks,
the OpenRTX PR. Stop and report at the end of each phase.

## 2. What the ARM does, in order **[verified]**

`platform_init_csk6()` -> `lsf_dsp_init()` (load + start CP) -> `lsf_controller_init()`
(`platform/targets/c62/lsf.c`) -> `audio_init()` -> `csk6codec_init()`.

1. `lsf_init()`, `lsf_connect()`: works since milestone 1.
2. `IC_Proxy_getRemoteFence(0)`, `ICFence_syncWithRemote()` -> log `DSP synced` (works now),
   then **`ICFence_wait(fence, &val)`** -> log `DSP ready`. The DSP must notify fence 0.
   Today the ARM blocks here forever.
3. Each `LSF_SERVICE_DEFINE` service: only `lsf_audio` -> `AudioSystem_initialize()`:
   - `StreamManager_connect()`: `IC_Proxy_getRemoteICStream()` + sync for **output streams
     ID 0 and 1** (ARM is producer) and **input stream ID 3** (ARM is consumer). They must
     already exist on the DSP, each blocks until the DSP side syncs.
   - `lsf_import_properties(group 0, audioflinger_property_defs)`.
4. `csk6codec_init()` -> `openDsp()`:
   - `AudioSystem_setParameters(0, "ADC_PDM_GAIN_A_LEFT=..;ADC_PDM_GAIN_D_LEFT=..;ADC_PDM_GAIN_A_RIGHT=..;ADC_PDM_GAIN_D_RIGHT=..")`
   - `AudioSystem_setParameters(0, "samplingRate=48000;channels=<CHANNEL_IN_LEFT|CHANNEL_IN_RIGHT>")`
   - `AudioRecord_ctor(source 0, 48000, PCM_16_BIT, stereo in, 480 frames)`: `getInput`
     (policy), `openRecord` (flinger), `getCblk` (record), then
     `StreamManager_getStream(INPUT, cblk->streamID)`. `checkRecordLayout()` needs
     `share->sampleCountPerFrame == cblk->frameCount`, `share->channelCount == cblk->channels >= 2`,
     `sampleCountPerFrame` in 1..7680.
   - `AudioTrack_ctor(48000, PCM_16_BIT, CHANNEL_OUT_STEREO, 0 frames)`: output sampling
     rate / frame count / latency queries, `getOutput`, `createTrack`, `getCblk`, then
     `StreamManager_getStream(OUTPUT, cblk->streamID)`. `checkPlaybackLayout()` needs
     `cblk->channels == 2`, `cblk->frameSize == 4`, `share->channelCount == 2`,
     `share->cellSize == 2`, `share->sampleCountPerFrame > 0`.
   - `AudioSystem_setParameters(0, "DAC_GAIN_A_LEFT=..;DAC_GAIN_D_LEFT=..;DAC_GAIN_A_RIGHT=..;DAC_GAIN_D_RIGHT=..")`
5. Runtime: `AudioRecord_start/stop`, `AudioTrack_start/stop/flush`; data moves through the
   ICStream FIFOs only (`ICStream_Consumer_*` for capture, `AudioTrack_obtainBuffer` /
   `releaseBuffer` -> `ICStream_Producer_*` for playback). `AudioRecord_dtor` /
   `AudioTrack_dtor` on terminate.

## 3. Wire protocol **[verified in the client sources]**

Client sources: `~/.cache/openrtx-c62-ws/modules/lib/af/` (`IServiceManager.c`,
`IAudioFlinger.c`, `IAudioPolicyService.c`, `IAudioTrack.c`, `IAudioRecord.c`,
`AudioTrack.c`, `AudioRecord.c`, `AudioSystem.c`, `StreamManager.c`, `base.h`,
`AudioTrackShared.h`, `audioflinger_property_def.h`). Copy the `_ARGS`/`_RETS` structs and
the function-ID enums from there verbatim into a shared header: they are the contract.

- **Properties**: group 0, IDs `ISERVICEMANAGER=0, IAUDIOFLINGER=1, IAUDIOTRACK=2,
  IAUDIORECORD=3, IAUDIOPOLICYSERVICE=4`, all `SYNC | SET_ONLY`, type `BUF`. The DSP must
  `lsf_export_properties(0, defs, 5)` and `lsf_register()` each one.
- **Call**: every RPC is an `lsf_set()` on one of those properties with a `type_membuf`
  variant: `{ uint32_t target_binder; int funcID; ...args }`, optionally followed by raw
  bytes (`setParameters`: `keyValuePairs_bytes` bytes of the string after the struct).
- **Binder**: `BINDER_U32(group, property, interface)` = 10/10/10 bits (`base.h`). The
  service manager is `BINDER_U32(0, 0, 0)`. `getService(name)` with name `123`
  (AudioFlinger) or `234` (AudioPolicyService) returns a binder; tracks and records get
  binders with a per-object interface ID. `funcID == -1` (`IBINDER_FUNCID_UNREF`) releases one.
- **Return**: the DSP's `OnSetFunc` returns an `int`, which `LsfPropertyService_execute()`
  sends back; the client casts it to a **pointer to the `_RETS` struct**. So the handler
  allocates the result with `IC_Allocator_alloc(g_pAllocator, size)` (pool in
  `.share_sram.data`, AP SYS_RAM bank 4, same address on both cores), fills it, flushes it
  (`IC_Sharemem_updateAndDetach`), and returns the pointer. The client frees it through
  `g_pFreeer`. **[check]** the exact alloc/flush/ownership calls against
  `lsf_server/src/ic_allocator.c` and how the stock strings name them
  (`%s: group_id: %d property_id:%d : new_var: %p`).
- **cblk**: `getCblk` returns a pointer to an `audio_track_cblk_t` in shared memory. Every
  field is cache-line aligned (`IC_MAX_DCACHE_LINESIZE`), the client reads `frameCount`,
  `streamID`, `channels`, `frameSize`, `sampleRate` and writes `out`, `volumeLR`,
  `bufferTimeoutMs`, `waitTimeMs`. Use the identical struct definition.
- **Streams**: `ICStream_ctor(addr, config, objID, pcmBuffer, len, mode)` on the DSP,
  `ICStreamShare` in shared memory. IDs: 0 and 1 = playback (DSP is **consumer**), 3 =
  capture (DSP is **producer**). `lsf_server/src/ic_stream_producer.c` holds both the
  producer and the consumer API despite its name.
- **Function IDs needed** (rest may return an error status): ServiceManager `GETSERVICE`;
  AudioFlinger `CREATE_TRACK, OPEN_RECORD, SAMPLE_RATE, FRAME_COUNT, LATENCY,
  SET_PARAMETERS, GET_PARAMETERS, GET_INPUTBUFFERSIZE, OPEN_OUTPUT, OPEN_INPUT`
  **[check which the two ctors really send: trace `AudioSystem_getOutput*` and
  `AudioSystem_getInput`]**; AudioPolicyService `GETOUTPUT, STARTOUTPUT, STOPOUTPUT,
  RELEASEOUTPUT, GETINPUT, STARTINPUT, STOPINPUT, RELEASEINPUT`; AudioTrack `GET_CBLK,
  START, STOP, FLUSH, MUTE, PAUSE`; AudioRecord `GET_CBLK, START, STOP`.

The DSP and ARM `lsf_server`/`lsf_client` trees are byte-identical between
`OpenRTX/platform/targets/c62/modules/lib/lsf` (this repo's submodule, what `lsf_test`
compiles) and `~/.cache/openrtx-c62-ws/modules/lib/lsf` (what OpenRTX builds) **[verified]**.

## 4. Phases

Each phase ends with a flash and an observation. Keep `apps/lsf_test` as it is (regression
check for milestone 1) and do the work in a new app, `apps/audio_fw`, copied from it.

### 2a. "DSP ready" and streams (the ARM gets through `lsf_controller_init`)
- Before `lsf_connect()`: create fence 0 (`ICFence_Creator_createObj(0)`), construct
  ICStreams 0, 1 (consumer) and 3 (producer) with 48 kHz stereo 16-bit, 480 samples per
  frame, PCM buffers and `ICStreamShare` in shared memory, export and register the five
  properties (handlers can return an error for now).
- After `lsf_connect()`: `ICFence_syncWithRemote`, then `ICFence_notify(fence, value)`.
  **[check]** fence API order and the value ListenAI's controller expects (the ARM ignores it).
- Service the stream sync requests (`ICStream_Consumer_syncWithProducer` /
  `ICStream_Producer_syncWithConsumer`), each in a thread that can block.
- **Memory budget**: bank 4 is 64 KB and already holds two 3200-byte allocator pools.
  One 10 ms stereo frame is 1920 bytes. **[check]** where the stock firmware puts PCM
  buffers and whether `apAddrOffset` lets them live in PSRAM (AP `0x30000000` = CP
  `0x60000000`), which both cores can reach; sizes decide `frameCount_In/Out/InternalBuf`.
- **Accept**: ARM log shows `DSP ready`, `Initializing service lsf_audio`,
  `All services initialized`; it then fails later in `csk6codec_init()` with a logged error.

### 2b. Binder services, no hardware (the ARM gets through `openDsp()`)
- One dispatcher per property: check `target_binder`, switch on `funcID`, return an
  allocated `_RETS`. Run handlers in a task (`LSF_PROPERTY_CONTEXT_TASK` + an XOS msgq
  drained with `lsf_defaultMsgProc()`), not in the URPC thread, so they may block.
- State: one output (handle 1), one input (handle 2), one track, one record, each with a
  cblk. `setParameters` parses `key=value;...` and stores the values (gains, `samplingRate`,
  `channels`). Capture cblk: `frameCount = 480`, `channels = 2`, `streamID = 0` (the ARM
  adds the input base 3 itself: `StreamManager_getStream(INPUT, id)` indexes
  `s_icStream_Input[id]`). Playback cblk: `channels = 2`, `frameSize = 4`, `streamID = 0`.
- **Accept**: no `csk6_codec` errors at boot, ARM reaches its normal UI state. Then let the
  capture stream produce a synthetic 1 kHz sine and discard playback frames at 48 kHz pace
  (XOS timer), so the transport is proven before any codec work: RX audio path shows the
  tone (or check with a J-Link read of an ARM-side buffer), no timeouts for 5 minutes.

### 2c. Capture hardware
- ADC01 (the AON codec, mic left / BK4819 RX right) through `Driver_ADC_PDM.h`
  (`modules/driver/src/adc_pdm`), DMA into 480-sample stereo blocks, pushed with
  `ICStream_Producer_acquireFrame/releaseFrame/commitRemote`. Apply the stored ADC gains.
- The stock image logs `ADC_PDM_Initialize/PowerControl/Control/Receive/SetVolume` and
  "ADC01 GAIN A[0..1] / D[0..1]" (run `strings` on
  `<OpenRTX>/build_c62/zephyr/dsp_firmware.bin`): follow that call order.
- OpenRTX touches the codec itself after start (`disableAdcHpf2()` writes ADC01 R6 and
  expects R5 bits 7|8 set) and restores pins in `restore_dsp_overwrites()`: don't fight it.
- **Accept**: received audio audible / M17 RX works; frame cadence 10 ms +- jitter.

### 2d. Playback hardware
- DAC through `Driver_DAC.h` (`modules/driver/src/dac`, APC in `src/apc`), fed from the
  consumer stream; underrun -> zeros and `cblk->flowControlFlag`. `start/stop/flush/mute`.
- **Accept**: voice prompts / FM audio on the speaker (needs a non-SWD ARM build, or the
  speaker enable driven some other way: in `C62_ENABLE_SWD` builds the speaker stays off),
  TX modulation on the BK4819.

### 2e. Hardening and integration
- stop/start cycles, `dtor` + re-`ctor`, ARM reboot while the DSP runs, 1 hour soak.
- `apps/audio_fw` becomes the default `dsp_firmware.bin`. In OpenRTX make
  `C62_DSP_FIRMWARE_SHA256` overridable (local branch only), since the build pins the stock hash.
- Update `CLAUDE.md`, `SETUP.md`, and retire `docs/mailbox-ipc-issues.md`.

## 5. How to work (all automated, see `SETUP.md`)

```bash
R=$PWD; podman exec -w $R hifi4-dev bash -c "cmake -S apps/audio_fw -B build/audio_fw -DSDK_PATH=$R && cmake --build build/audio_fw -j"
JLINK_DIR=~/tools/jlink-venus tools/flash_dsp_jlink.sh build/audio_fw/venus_cp.bin   # ~25 s, reboots twice
tools/jlink_diag.sh                      # DIAG0/DIAG1 mirror at AP 0x280BF000 (wait ~12 s after flash)
stty -F /dev/ttyUSB0 115200 raw -echo; timeout 20 cat /dev/ttyUSB0 | strings   # ARM console, start before a reboot
```

- Reboot the ARM without flashing: `w4 0xE000EDFC 0` + `w4 0xE000ED0C 0x05FA0004` (see the
  reboot block in `tools/flash_dsp_jlink.sh`).
- Put progress markers in DIAG0 (`c62_diag0()`) and extra words anywhere in
  `0x5FEBF000..0x5FEBF0FF` (AP `0x280BF000..FF`, cleared by the flash script). That is the
  only DSP visibility: there is no DSP debugger, and the ARM console is the second witness.
- ARM-side breakpoints/backtraces: `JLinkGDBServerCLExe` + `arm-zephyr-eabi-gdb` in the
  `localhost/openrtx-c62` image with `<OpenRTX>/build_c62_swd/zephyr/zephyr.elf`.

## 6. Rules and traps (learned in milestone 1)

- No pushes, no PRs. Never update the J-Link probe firmware (`exec DisableAutoUpdateFW`
  first in every command file for the 7.58 build). Never erase or write flash outside the
  DSP region `0x18100000+`; the ARM image at `0x18000000` only with an explicit request.
  Backups: `backup/`.
- Keep the SWD pins free: only use the `C62_ENABLE_SWD` ARM build while debugging.
- `CLOG*` hangs without `logInit()`: build with `CLOG_LEVEL=0`. `DSP_UART_LOG` uses UART2,
  which is also the ARM console (`dsp.c` masks the ARM's UART2 IRQ for that reason): avoid it.
- `entry.S` must keep zeroing the 16 bytes below `__stack` (window-overflow base save area).
- Never read IRAM (`0x5FF00000`) with `l32i`: it killed the CP.
- Windowed ABI only; XOS has no time slicing between equal priorities; `modules/xos` is `-Werror`.
- LSF sources need `-include xos.h` and the `compat/xtensa/` shims (see `apps/lsf_test/CMakeLists.txt`).
- Don't edit files under `OpenRTX/` (submodule) except as throwaway debugging, and restore them.
- `rm -rf` inside `podman exec ... bash -c` is blocked by the harness safety check: build
  incrementally, or ask the user to delete a build directory.
- Stale data: Data RAM and PSRAM survive ARM resets. Clear or version anything you read back.

## 7. Open questions to settle early

1. PCM buffer and `ICStreamShare` placement (bank 4 size vs PSRAM with `apAddrOffset`).
2. Exact server-side return convention (allocator calls, who frees, cache flushes).
3. Which AudioFlinger/Policy function IDs the two ctors really send, and their `_RETS`.
4. Fence 0 notify value and ordering relative to the stream syncs.
5. Clocking: 48 kHz needs the audio PLL (`AUDIOPLL_*` in `ClockManager.c`); who configures
   it, ARM or DSP? The CP root clock is 300 MHz from source 8 **[verified]**.
6. Whether ADC01 (AON domain) is fully drivable from the CP with this SDK's driver, or
   needs the ARM (`csk6_codec.c` says it is "not in hal_listenai").
