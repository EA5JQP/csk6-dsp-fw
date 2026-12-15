# Project Status: CSK6 DSP Firmware -- Dual-Thread Hello World (June 2026)

The DSP (Xtensa HiFi4) fully boots, runs XOS RTOS, and executes two semaphore-coordinated worker threads (prime counting + MAC). The ARM (Cortex-M) polls DSP diagnostics via shared PSRAM every second.

## Current UART Output
```text
*** Booting Zephyr OS build zephyr-v3.4.0-46-gb8fcc47cc045 ***
=== LSF Controller Init Start ===
Checking DSP boot status (0x30700000): 0x00000001
Checking DSP magic (0x30700004): 0x600d0001
[DSP] prime=0xcafe0009  mac=0xbeef10b0
[DSP] prime=0xcafe000e  mac=0xbeef19cf
[DSP] prime=0xcafe0012  mac=0xbeef2328
```

## Architecture

| Component | Status |
|-----------|--------|
| DSP bootstrap + VECBASE | Working (PSRAM 0x60008700 for bootstrap, IRAM 0x5FF00000 for runtime) |
| DSP `entry` instruction | Working (window handlers use s32e/l32e/rfwo -- zero l32r) |
| XOS RTOS (xos_init, scheduler) | Working |
| LSF server (lsf_init) | Working (RPC server initialized, mailbox ISR registered) |
| Hello service registration | Working |
| lsf_connect() (DSP side) | Working (RPC_Server_Start called, thread runs past it) |
| Semaphore coordination (xos_sem) | Working |
| prime_thread | Working (integer-heavy, ~50ms/iter, diag 0xCAFE_IIII) |
| mac_thread | Working (500x1024 MAC ops/cycle, ~2.5M MAC/sec, diag 0xBEEF_JJJJ) |
| ARM UART | Working |
| ARM diag polling (0x6070000C + 0x60700010) | Working (1Hz) |
| ARM lsf_connect() / mailbox IPC | Blocked (not yet working) |

## Two Threads via Semaphores

```
sem_prime = 1  (prime starts first)
sem_mac   = 0  (mac waits)

prime_thread:                mac_thread:
  xos_sem_get(&sem_prime)      xos_sem_get(&sem_mac)
  count primes (50ms)          500 batches x 1024 MAC (47ms)
  dw(0xCAFE_IIII)              dw2(0xBEEF_JJJJ)
  xos_sem_put(&sem_mac)        xos_sem_put(&sem_prime)
```

XOS lacks same-priority time-slicing, so semaphores prevent CPU starvation.

## Build & Flash

```bash
tools/build_c62.sh    # Builds DSP (hifi4 container) + ARM (csk6 container)
tools/flash_c62.sh    # Flashes both, prompts for BOOT mode
```

After flashing, power-cycle in NORMAL mode to boot. The ARM outputs diag values every second.

## Key Fixes Applied

### VECBASE Bootstrap Order (June 2026)
- Header VECBASE must stay at PSRAM (0x60008700) for safe early bootstrap.
- During `_dsp_start`, copy vectors from PSRAM to IRAM (0x5FF00000), flush caches, then switch VECBASE.
- Window handlers use only windowed register ops (s32e/l32e/rfwo) -- no l32r, so the IRAM copy is safe.
- The "literal pool proximity" theory was a red herring: all 533 l32r instructions are within range.

### UART Restoration
- `c62.dts`: pinctrl must reference both RX+TX for UART to work.
- `c62_pinctrl.dtsi`: RX pinctrl must be active.
- `lsf.c`: Use polling loop with printk() instead of blocking ICFence_wait().
- Device must be power-cycled in NORMAL mode after serial flashing.

### ABI and Window Overflow
- Windowed ABI (call8/entry/retw) -- never use call0 with libxos.a.
- 3 call8 levels max (entry.S -> main -> xos_start_main_int -> xos_init).
- PS.WOE=1, WindowStart=1, WindowBase=0 set in entry.S.

### Compiler Optimization Pitfalls
- At `-O2`, the compiler eliminates unused computation loops (dead code elimination).
- Adding `volatile` to result variables forces the compiler to materialize computations.
- `xos_get_ccount()` prevents the compiler from precomputing LCG-based MAC loops.
- Without runtime-dependent seeds, the compiler computes dot products of static arrays at compile time.

## Remaining Work

### Mailbox IPC (`lsf_connect()`) — Hardware Verified, Interrupt Broken
- **Hardware verified working**: ARM writes to AP data registers (0x46100010-0x1C), DSP reads them back via polling. `AP_MAILBOX_IRQ` bit 0 is set after ARM send. DSP can clear IRQ and send CP notify back to ARM (confirmed: `CP_IRQ = 0x00008000` on ARM side).
- **Broken**: DSP mailbox interrupt (vector 0) never fires. DSP must poll `AP_MAILBOX_IRQ` (0x46100008) to detect incoming messages.
- **Fix path**: Implement polling-based mailbox handler in DSP that feeds received `urpc_frame` data into `_urpc_recv_notify_server()` message queues. This bypasses the non-functional ISR entirely.
- **Workaround**: ARM uses `lsf_init()` only (mailbox initialized), then polls DSP diag via shared PSRAM.

### MAC Performance
- Use HiFi4 AE intrinsics (`AE_MULAF32S_HH`, `ae_int16x4`) for SIMD: 300M MAC/sec vs current ~5M.
