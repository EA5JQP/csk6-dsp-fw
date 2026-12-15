# J-Link on the CSK6 (c62)

Goal: a faster edit → flash → observe loop than serial `cskburn` (which needs a
BOOT-mode / NORMAL-mode power-cycle every time), and real debugging on the ARM side.

Sources:
- ListenAI, *基于J-Link的GDB调试* (J-Link GDB debugging), <https://docs2.listenai.com/x/qGdFIAP2TRV>
  (CSK6-NanoKit / `csk6011a_nano`, Zephyr, VS Code + Cortex-Debug)
- ListenAI, *CSK6011B AI SoC Datasheet* v2.3 (pinout, §4.1 Core), from the ListenAI documentation center <https://docs.listenai.com> (not redistributed here)
- Local install: SEGGER J-Link **V7.98i** in `/opt/SEGGER/JLink`

Status markers: **[doc]** = stated by ListenAI/datasheet, **[local]** = checked on
this machine, **[untested]** = not yet verified on the c62 board.

---

## 1. What J-Link can and cannot do here

| Task | J-Link? | Notes |
|---|---|---|
| Connect to the ARM core and read memory | Yes **[local]** | Works on the c62 radio at 1 MHz (see §8 for limits) |
| Debug the ARM core (OpenRTX/Zephyr): breakpoints, step, variables | Yes **[doc]** | Generic `Cortex-M33` device over SWD, VS Code Cortex-Debug |
| Flash the ARM image without BOOT mode | Yes **[doc]** | `lisa zep flash --runner jlink`, needs lisa's `jlink-venus` package (custom flash loader) |
| Flash the DSP image (flash @ `0x100000`) | Probably **[untested]** | Same flash loader, `loadbin` at `0x18100000` (flash base `0x18000000`, see §9) |
| Read DSP diag words live (`0x60700000…`) | Not yet **[local]** | One attempt failed with `Could not read memory`. Cause unknown; the DSP may not have been loaded or PSRAM not enabled by that firmware |
| Debug the HiFi4 DSP itself (breakpoints in CP code) | **No** (not with J-Link GDB Server) | Xtensa needs Cadence `xt-ocd` + `xt-gdb`; HiFi4 JTAG access on CSK6 is undocumented (see §7) |

## 2. Hardware

SWD pins (datasheet v2.3, Table 3.1, PDF pages 10–11) **[doc]**. Pin numbers are CSK6011B
package pins, not c62 board pads:

| J-Link (20-pin) | CSK6 pin |
|---|---|
| SWDIO (pin 7) | pin 48, `GPIO_A_01` / SWDTMS |
| SWCLK (pin 9) | pin 47, `GPIO_A_00` / SWDCLK |
| GND (pin 4…) | GND |
| VTref (pin 1) | pin 30 `VDD_IO` (IO level, 3.3 V); **not** pin 29 `VCC` (2.7–5.5 V input) |
| nRESET (pin 15) | pin 19 `RESETN` (active low, ~80 kΩ pull-up); optional but recommended |

Don't confuse `RESETN` with pin 18 `TST`, which puts the chip in test mode when pulled low.

Wired and working on the c62 radio **[local]**: J-Link reports VTref ≈ 3.22 V. The first
attempt had SWDIO and SWCLK swapped: SWD then reads `ERROR` for every DP register even
at 100 kHz. Swapping the wires fixed it. While swapping, the J-Link dropped off USB until it
was unplugged and replugged. Check for shorts when rewiring with the board powered.

- ListenAI's NanoKit wiring uses SWDIO / SWCLK / RESET / GND **[doc]**. Find the
  equivalent pads on the c62 board (test points or the module's `A00`/`A01`).
- **Don't let anything else drive SWD.** ListenAI warns not to power the NanoKit from its
  DAPLink USB port while using J-Link, because the on-board debug chip occupies SWD **[doc]**.
- If the ARM firmware remuxes `GPIO_A_00/01` (pinctrl in `OpenRTX` `c62.dts` /
  `c62_pinctrl.dtsi`), SWD stops working once the firmware runs. Then connect
  under reset (§4) or keep those pins out of pinctrl.
- On the NanoKit the log UART is `A03` TX / `A02` RX at 115200 **[doc]**. The c62
  board uses its own console UART (see `../OpenRTX` dts).

## 3. Software

### Device name
Stock J-Link V7.98i has **no CSK6 / Venus device entry** **[local]**
(`JLinkExe` device list, `~/.config/SEGGER/JLinkDevices` only has a Puya part).
ListenAI's own config uses the generic core **[doc]**:

```
device: Cortex-M33   interface: SWD   endian: little
```

What J-Link actually finds on the c62 radio **[local]**:

```
SW-DP ID 0x6BA02477, CoreSight SoC-400
AP[0] AHB-AP (core, ROM table 0xE00FF000), AP[1] APB-AP
CPUID 0x631F1320: ARM China "STAR r1p0" (STAR-MC1, ARMv8-M Mainline), no TrustZone
L1 I-cache 32 KB, D-cache 16 KB, 8 hardware breakpoints
```

With `-device Cortex-M33`, J-Link warns `Identified core does not match configuration
(Found: STAR, Configured: Cortex-M33)` and continues; memory reads work. It also warns
that this probe's firmware (J-Link V9, firmware from May 2021) does not handle the I/D
caches correctly, so breakpoints and stepping may misbehave while the caches are on.

That is enough for debugging and RAM/PSRAM access. **Programming the external QSPI
flash needs a flash loader**, which stock J-Link doesn't have for this chip.

### lisa's `jlink-venus` package
lisa (≥ 1.6.2, check with `lisa info zephyr`, update with `lisa update zephyr`) bundles
its own J-Link build that includes the CSK6 ("Venus") support **[doc]**:

```
~/.listenai/lisa-zephyr/packages/node_modules/@binary/jlink-venus/binary/JLinkGDBServerCL
~/.listenai/lisa-zephyr/packages/node_modules/@binary/gcc-arm-none-eabi-9/binary/bin/
```

lisa ships in ListenAI's `listenai/csk6` image (a container named `csk6` below). To use that J-Link build on the
host (preferred, because USB passthrough into Docker is fiddly), copy it out once:

```bash
docker exec csk6 bash -c 'ls ~/.listenai/lisa-zephyr/packages/node_modules/@binary/jlink-venus/binary'
docker cp csk6:/root/.listenai/lisa-zephyr/packages/node_modules/@binary/jlink-venus/binary ~/tools/jlink-venus
# Find the device name + flash loader it adds:
grep -i -A3 '<Device' ~/tools/jlink-venus/JLinkDevices.xml | head -40
ls ~/tools/jlink-venus/Devices 2>/dev/null
```

(Adjust `/root` to the container user's home.) Record the device name you find in
§10. That name replaces `Cortex-M33` wherever flash programming is needed.

## 4. Fast flash loop

### Both images from the host with JLinkExe [untested]
Once the `jlink-venus` device name (`<VENUS_DEVICE>`) is known. The flash base is
`0x18000000` **[local]** (see §9):

```
// flash_c62.jlink: run with
//   ~/tools/jlink-venus/JLinkExe -device <VENUS_DEVICE> -if SWD -speed 1000 -autoconnect 1 -CommandFile flash_c62.jlink
r
h
loadfile <OpenRTX build>/zephyr/zephyr.hex
loadbin dsp_firmware.bin, 0x18100000
r
g
qc
```

cskburn writes ARM @ `0x0` and DSP @ `0x100000` as **flash
offsets**. `loadbin` needs the **CPU address**, so it's offset + `0x18000000`.

### Connecting when the firmware breaks SWD
If the application remuxes the SWD pins or sleeps, J-Link can't attach once the firmware runs.
Two ways around it **[untested]**:
- wire nRESET so J-Link can reset the chip and attach before the application starts, or
- power up in **BOOT mode**: only the ROM bootloader runs, so the SWD pins stay in their
  default function. Connect, flash, and reset into NORMAL mode afterwards.

**The c62 OpenRTX firmware does use both SWD pins** (`platform/targets/c62/`, commit `53d02ae`):

| SWD pin | c62 use | Where |
|---|---|---|
| `GPIO_A_01` (SWDIO) | speaker enable, set as GPIO output in `platform_init()` | `c62.dts` `speaker_enable`, `platform.c` |
| `GPIO_A_00` (SWCLK) | ST7735R LCD `reset-gpios` (driven by the display driver) | `c62.dts` `st7735r` node; marked `TODO: … it will kill SWD!` |

So an SWD session survives only until those pins are reconfigured. Observations that fit
this **[local]**: after resuming a halted core with `g`, the debug port stopped answering;
one read pass with the core running failed partway. While nRESET is held low the debug
port does not answer at all; about 2 s after release it answered normally (why it still
worked then is not understood).

JTAG does not avoid this: on ARM, JTAG TCK/TMS are the same pins as SWCLK/SWDIO (the
datasheet names them `SWDCLK`/`SWDTMS`). The fix is a debug build of OpenRTX that leaves
`A00`/`A01` alone: no `speaker_enable` output, and no LCD `reset-gpios` (patch the
driver to make it optional, or use the ST7735R software reset command `0x01`).

## 5. Debugging the ARM side (VS Code + Cortex-Debug)

Install the **Cortex-Debug** extension. ListenAI generates `.vscode/launch.json` with
`lisa zep ide` **[doc]**. This is its configuration adapted to this repo and Linux paths:

```jsonc
{
  "type": "cortex-debug",
  "request": "launch",
  "name": "c62 ARM (J-Link)",
  "cwd": "${workspaceRoot}",
  "executable": "${workspaceFolder}/OpenRTX/build/zephyr/zephyr.elf",
  "device": "Cortex-M33",
  "servertype": "jlink",
  "rtos": "Zephyr",
  "serverpath": "${userHome}/tools/jlink-venus/JLinkGDBServerCLExe",   // or /opt/SEGGER/JLink/JLinkGDBServerCLExe
  "armToolchainPath": "/usr/bin",                                      // any arm-none-eabi-gdb
  "toolchainPrefix": "arm-none-eabi",
  "interface": "swd",
  "runToEntryPoint": "main",
  "serverArgs": ["-timeout", "0", "-strict", "-singlerun", "-vd", "-ir",
                 "-localhostonly", "1", "-endian", "little"],
  "preLaunchCommands": ["monitor clrbp", "monitor reset"],
  "postLaunchCommands": ["set $sp=((int*)_vector_table)[0]"]
}
```

> ⚠ ListenAI's generated config has `"monitor flash erase"` in `preLaunchCommands`
> **[doc]**. On this project that would also erase the **DSP image at 0x100000**. It is
> removed above. Use `"request": "attach"` to debug a board that is already flashed.

Halting the ARM does **not** halt the DSP, so DSP diag words keep changing.

## 6. Watching the DSP through J-Link

The DSP's diag words are in PSRAM, which the ARM debug port can read
(`boards/c62/include/c62_diag.h`). `tools/jlink_diag.sh` dumps them without UART:

```bash
tools/jlink_diag.sh          # one read
tools/jlink_diag.sh -w       # every second
```

| Addr | Meaning |
|---|---|
| `0x60700000` | boot status (`0x42` bootstrap, `1` booted) |
| `0x60700004` | magic `0x600d0001` |
| `0x6070000C` | DIAG0 (`0xCC00000N` boot stages, `0xCAFE_nnnn` 1 Hz) |
| `0x60700010` | DIAG1 (`0xBEEF_nnnn` 4 Hz) |
| `0x60700018` | `0xDEAD0000` if `main()` returned |

From GDB (Cortex-Debug, ARM halted): `x/7wx 0x60700000`.

J-Link can also *write* PSRAM, so a future speed-up is loading a new DSP image straight into
PSRAM (`loadbin dsp_firmware.bin, 0x60000000`) and restarting the CP. That needs the
CP reset/run registers the ARM loader uses (in OpenRTX), which are not documented here yet.

## 7. Debugging the HiFi4 (open)

- J-Link GDB Server only speaks ARM/RISC-V. Xtensa cores are debugged with Cadence
  **`xt-ocd`** (OCD daemon) + **`xt-gdb`** from the Xtensa toolchain
  (`/opt/hifi4/RI-2021.7-linux/XtensaTools/bin` in `hifi4-dev`), through a JTAG probe
  configured in a `topology.xml`. Check `xt-ocd`'s documentation in that toolchain for
  which probes it supports before buying anything.
- The datasheet says the debug module supports 2-wire SWD and 4-wire JTAG **[doc]**, but
  it does not say whether or how the HiFi4 OCD is reachable (separate JTAG pins,
  daisy-chain behind the ARM DAP, or not bonded out). Ask ListenAI or check the full IOMUX
  sheet (`60XX_IOMUX.xlsx`, referenced by the datasheet).
- Until then, debug the DSP with diag words (§6) and optional CP UART logging
  (`-DDSP_UART_LOG=ON`).

## 8. Letting Claude drive the probe (jlink-mcp)

[jlink-mcp](https://github.com/Klievan/jlink-mcp) is an MCP server for J-Link (flash,
memory, registers, RTT, crash decoding). To use it with Claude Code, build it and create a
`.mcp.json` in the repository root (git-ignored, since the path is per machine; adjust
`args`). Claude Code asks to approve the server the first time it starts in this directory:

```json
{
  "mcpServers": {
    "jlink": {
      "command": "node",
      "args": ["/path/to/jlink-mcp/out/mcp/standalone.js"],
      "env": { "JLINK_DEVICE": "Cortex-M33", "JLINK_INTERFACE": "SWD", "JLINK_SPEED": "1000",
               "JLINK_INSTALL_DIR": "/opt/SEGGER/JLink" }
    }
  }
}
```

Its GDB-based tools need the target halted to read memory. `tools/jlink_diag.sh` reads
while the target runs.

### Link speed and side effects [local]
Stability test on the c62 radio (2026-11-11): 10 connects, each reading CPUID, DHCSR, the
ROM vector table, the `VENUS_ROM` tag, the OpenRTX and DSP image headers and a 4 KB ROM
checksum.

- **Use 1 MHz.** At 1 MHz the normal attach worked 5 out of 5 times. At 4 MHz it failed 5 out
  of 5 times (J-Link also reports `SWD speed too high, reduced to 2700 kHz`) and fell back to
  **connect under reset, which reboots the radio**. That is why the `.mcp.json` above and
  `tools/jlink_diag.sh` use 1000.
- **Reads are trustworthy.** Every successful read returned the expected value (10/10
  for each address, ROM checksum 9/9). A failed read returns `Could not read memory`,
  never wrong data. One run with the core running failed partway through, so retry on
  errors.
- **Sessions can leave the core halted.** In 6 of 10 connects the core was already
  halted (`DHCSR` `0x00030003`). The jlink-mcp connect under reset also left it halted, so
  OpenRTX stopped running. Check `mem32 0xE000EDF0, 1` after a session:
  `0x0003xxxx` = halted, `0x01000001` = running.
- **`g` (resume) over J-Link was unreliable.** After `g`, the debug port returned
  `ERROR`/`0x00000000` instead of the DP ID until the chip was reset through nRESET. To get
  a halted radio running again, pulse nRESET (`r0`, `r1`) or power-cycle in NORMAL mode.

## 9. Memory map and boot ROM [local]

Found by reading from the ARM side (no datasheet memory map exists):

| ARM address | Contents |
|---|---|
| `0x00000000–0x00003FFF` | Boot ROM (`VENUS_ROM`), 16 KB; code ends at `0x3D81` |
| `0x00004000–0x00007FFF` | Unmapped: single reads return leftover bus data, bulk reads return zeros |
| `0x00008000–0x0000FFFF` | Mirror of `0x0–0x7FFF` |
| `0x00010000–0x0001FFFF` | 16 KB block mirrored 4×, probably the ROM's working RAM (ROM stack top `0x00014000`) |
| `0x00020000+` | Not readable |
| `0x18000000` | External QSPI flash, memory-mapped. Flash offset `0x0` = OpenRTX vector table (reset `0x18015FFD`) |
| `0x18100000` | Flash offset `0x100000` = DSP image header (`00001106 00000000 60008700 …`, matches `boards/c62/c62_dsp.ld`) |

- The boot ROM is the only bootloader: flash starts directly with the OpenRTX image,
  with no second-stage loader in front of it.
- ROM vector table: SP `0x00014000`, reset `0x00001CB1`. At `0xD0` is the ASCII tag `VENUS_ROM`
  followed by what looks like a table of function pointers (`0x2229`, `0x287B`, …).
- A read-only dump (two passes, byte-identical) has SHA-256
  `268fe8215757f5fd65b891668534eb32b3a1d9f7c0a95eda4e2d5a20822fb85f`. To redo it:
  `JLinkExe -device Cortex-M33 -if SWD -speed 1000` → `connect`, `savebin rom.bin 0x0 0x4000`.

## 10. Open items

- [x] Locate SWDIO / SWCLK pads on the c62 board
- [x] Locate GND, VTref and nRESET on the c62 board (wired, working)
- [ ] OpenRTX debug build that leaves `GPIO_A_00/01` as SWD (today: speaker enable + LCD reset, see §4)
- [ ] Copy `jlink-venus` out of the `csk6` container; record its device name: `________`
- [x] Memory-mapped flash base: `0x18000000` (found by reading flash; not checked against OpenRTX's dts)
- [ ] Confirm `tools/jlink_diag.sh` reads PSRAM while running (first attempt failed)
- [ ] Find a reliable way to resume a halted core over J-Link
- [ ] Ask ListenAI how the HiFi4 OCD/JTAG is exposed on CSK6011
