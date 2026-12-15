> **Obsolete (kept for history).** These were the bring-up failures of the earlier
> `helloworld_c62dsp` project. They were not mailbox problems: the causes were the missing XOS
> system timer, the first register-window overflow in `entry.S`, and `CLOG*` without `logInit()`
> (see `CLAUDE.md`, "Known issues and pitfalls"). The working LSF bring-up is `apps/lsf_test`,
> and the full audio firmware is `apps/audio_fw`.

# DSP Inter-Core Communication Problems

## Overview

The CSK6 dual-core SoC (ARM Cortex-M33 AP + Xtensa HiFi4 DSP CP) uses a hardware mailbox at `0x46100000` for inter-core communication. The mailbox hardware has been **verified working** for bidirectional data transfer, but the software stack (URPC/LSF) cannot establish a connection because both cores' mailbox interrupts are non-functional.

## Verified Working

| Component | Status | Evidence |
|-----------|--------|----------|
| Mailbox hardware (AP→CP) | Working | DSP reads `0x01` from `AP_MAILBOX_IRQ` after ARM sends |
| Mailbox hardware (CP→AP) | Working | ARM sees `0x00000001` in `CP_MAILBOX_IRQ` after DSP responds |
| DSP volatile read from `0x46100008` | Working | Prime thread detects IRQ bit via `*(volatile uint32_t *)0x46100008` |
| DSP write to `0x46100030` (CP data regs) | Working | ARM receives CP response |
| ARM write to `0x46100010` (AP data regs) | Working | DSP reads ARM test data (`0xDEAD0001`) |
| `dw()`/`dw2()` functions (dhwb+dsync) | Working | ARM sees diag values at `0x6070000C` and `0x60700010` |
| MBX_Poll() from main() context | Working | Data detected when called before scheduler starts |
| Cache coherency for PSRAM | Working | Direct volatile reads work without explicit cache invalidation |

## Problem 1: DSP Mailbox Interrupt (Vector 0) Never Fires

**Symptom:** The DSP mailbox ISR registered for `IRQ_MAILBOX_VECTOR = 0` never executes. Hardware data is present in the mailbox registers (confirmed by polling), but the ISR callback (`mbox_cb` in `urpc_mbox_server.c`) is never invoked.

**Attempted fix:** Changed ISR vector from `IRQ_MAILBOX_VECTOR` (0) to `IRQ_AP2CP_VECTOR` (17) — the combined AP→CP interrupt. The mailbox is a subordinate interrupt (sub-IRQ 21) routed through this combined handler. No effect — interrupts still don't fire.

**Impact:** `lsf_connect()` on the DSP blocks in `urpc_accept()` (waiting for ARM PING response via `accepted_sem`). Without the ISR, `ping_handler` never fires and `accepted_sem` is never signaled.

**Files:** `/hal_listenai/csk6/drivers/hifi4/mbox.c`, `/OpenRTX/.../lsf_server/src/rpc_server.c`

## Problem 2: ARM Mailbox Interrupt (Vector 21) Never Fires

**Symptom:** The ARM mailbox ISR registered for `IRQ_CMN_MAILBOX_VECTOR = 21` never executes. The ARM can send data (MBX_Send returns 0), but responses from the DSP are never processed by the ISR.

**Factory firmware insight:** The factory firmware uses the following architecture (per CSK6011B inter-core spec, Section 5.4):
- Mailbox interrupt handled via **IRQ 23** (not 21)
- **PendSV** (0xe000ed04) is used to defer processing to thread context
- A dedicated **Zephyr dispatcher thread `urpc_rx_thread`** at priority 23 reads frames
- The low-level ISR just writes `PENDSVSET` to NVIC ICSR, and actual processing happens in the PendSV handler

Our code uses `IRQ_CMN_MAILBOX_VECTOR = 21` which may be wrong for this hardware revision.

**Impact:** ARM `lsf_connect()` blocks in `RPC_Client_Start()` (waiting for DSP PING RESPONSE via URPC sync queue). Without the ISR, `_urpc_recv_notify_client()` is never called and the sync queue remains empty.

**Files:** `/hal_listenai/csk6/drivers/cm33/mbox.c`, `/OpenRTX/.../lsf_client/src/rpc_client.c`

## Problem 3: MBX_Poll() Crashes When Called from Worker Threads

**Symptom:** DSP hard-faults (`0xFFFFFFFF` in diag) when `MBX_Poll()` is called from any XOS worker thread (prime_thread, mac_thread, or a dedicated poll thread). The same function works correctly when called from `main()` context (app_boot_task) before the scheduler starts.

**Investigation:** `MBX_Poll()` accesses the `mbx_res` static structure in `hifi4/mbox.c`:
- `mbx_res.rx_buf` — pointer to URPC receive buffer
- `mbx_res.cb_event` — function pointer to URPC callback

Both are set by `MBX_Initialize()` during `lsf_connect()` → `RPC_Server_Start()` → `urpc_mbox_init_server()`. When called from a thread, the crash occurs before any NULL-check logic can prevent it. This suggests either:
- The `mbx_res.rx_buf` pointer points to invalid memory in the thread's context
- The `mbx_res.cb_event` function pointer is invalid
- A hardware access (struct member dereference) causes a bus fault in thread context

**Impact:** Cannot implement polling-based URPC feed from worker threads or dedicated poll threads.

**Files:** `/hal_listenai/csk6/drivers/hifi4/mbox.c`

## Problem 4: XOS Timer Callback Crashes DSP

**Symptom:** DSP hard-faults (`0xFFFFFFFF`) when an XOS periodic timer is started and the timer callback calls `MBX_Poll()`. The timer was configured with `xos_timer_start(timer, XOS_TIMER_PERIODIC, xos_clock_freq/100, mbox_timer_cb, NULL)` (~10ms period).

**Impact:** Cannot use XOS timer callbacks as a polling mechanism (ISR-like context for MBX_Poll).

**Files:** `/c62_dsp_hello/src/main.c`

## Problem 5: Main Thread's `while(1)` Loop Never Executes

**Symptom:** The DSP's `main()` function (app_boot_task at priority 3) enters a `while(1)` loop after `lsf_connect()` (or manual init). The loop body never executes — counter writes to `0x6070000C` via the proven `dw()` function never appear.

**Investigation:** The main thread runs at priority 3 (set by `xos_start_main_int("app_boot_task", 3, 0)`). Worker threads run at priority 2. With XOS priority 0 = lowest, main (3) should have HIGHER priority than workers (2) and should preempt them. However, the loop body never runs:
- `xos_thread_yield()` in the loop has no effect
- `xos_thread_sleep(300000)` (~1ms) in the loop — loop body still never runs
- A counter with `dw()` every 1024 iterations — counter never appears

The scheduler appears to run only the first thread after resume, then never schedules main's loop.

**Impact:** Cannot place mailbox polling in main's idle loop.

**Files:** `/c62_dsp_hello/src/main.c`

## Problem 6: `lsf_connect()` Blocks Forever on DSP

**Symptom:** `lsf_connect()` on the DSP never returns. It calls `RPC_Server_Start()` which enters an infinite accept loop:

```c
for(;;) {
    ret = urpc_accept(RPC_Server_stub);
    if (URPC_SUCCESS == ret) break;
}
```

`urpc_accept()` → `urpc_mbox_accept()` waits 1 second on `accepted_sem` (via `xos_sem_get_timeout`), times out, retries forever. The semaphore is only signaled by `ping_handler()` which is only invoked when the mailbox ISR fires (Problem 1) or when MBX_Poll feeds the URPC pipeline (Problem 3).

**Root cause:** The URPC pipeline is never fed with received data because:
1. The mailbox ISR doesn't fire (Problem 1)
2. MBX_Poll can't be called from threads (Problem 3)
3. MBX_Poll can't be called from timers (Problem 4)
4. Main's loop doesn't run (Problem 5)

**Impact:** DSP code after `lsf_connect()` is unreachable. Worker threads continue running independently, but the URPC server is stuck.

**Files:** `/OpenRTX/.../lsf_server/src/rpc_server.c`, `/OpenRTX/.../urpc/src/urpc_mbox_server.c`

## Problem 7: `lsf_connect()` Blocks Forever on ARM

**Symptom:** ARM `lsf_connect()` → `RPC_Client_Start()` loops calling `urpc_connect()`:

```c
for(;;) {
    ret = urpc_connect(RPC_Client_stub);
    if (URPC_SUCCESS == ret) break;
}
```

First call: sends PING via mailbox (MBX_Send returns 0 — hardware works). Waits for response via `_urpc_wait_sync_client()` with ~10ms timeout. Times out (-15) because DSP never responds. Subsequent calls fail with -2 (MBX_Send returns BUSY because first PING data is still pending in mailbox — DSP never consumed it).

**Root cause:** ARM's `_urpc_recv_notify_client()` is never called because the ARM mailbox ISR doesn't fire (Problem 2).

**Impact:** ARM code after `lsf_connect()` is unreachable.

**Files:** `/OpenRTX/.../lsf_client/src/rpc_client.c`, `/OpenRTX/.../urpc/src/urpc_mbox_client.c`

## Problem 8: `dw3()` / Direct Writes to `0x60700014` Not Visible

**Symptom:** Diagnostic writes to address `0x60700014` using the same pattern as `dw()`/`dw2()` (proven working at `0x6070000C` and `0x60700010`) are not visible to the ARM's `dcache_invalidate_range()` reads. All three addresses are in the same 32-byte cache line.

**Attempted approaches:**
- Inline `volatile` write + inline `dhwb`/`dsync` — not visible
- `dw3()` function matching `dw()`/`dw2()` pattern — not visible
- Using `dw()` to write to diag3 (different address) — not visible

The reason is unclear given that `dw()` at `0x6070000C` and `dw2()` at `0x60700010` both work and all three are in the same cache line.

**Impact:** Cannot use diag3 for uncontested diagnostic output during mailbox debugging.

**Files:** `/c62_dsp_hello/src/main.c`

## Problem 9: XOS Priority Semantics Ambiguity

The AN12765 document states "zero is the lowest priority level." However, empirical behavior doesn't consistently match this:
- Main at priority 3 runs before workers at priority 2 (matches "0=lowest")
- But main's while(1) loop never executes after scheduler starts (unexpected)
- Worker threads at priority 2 run reliably once started

The behavior may differ from the documentation, or the `xos_start_main_int()` priority may be treated specially.

## Problem 10: Separate Poll Thread Never Runs

Multiple attempts to create a dedicated XOS thread for mailbox polling failed:
- Priority 1 thread: never executed (may be too low)
- Priority 4 thread: never executed (may be too high, starving workers)
- Thread with `xos_thread_yield()`: never executed
- Thread with `xos_thread_sleep_msec(1)`: build error (function not found)
- Thread with `xos_thread_sleep(xos_clock_freq/1000)`: never executed

The thread was never observed to write its startup marker to any diag register.

## Summary of Interdependencies

```
lsf_connect() blocks (ARM + DSP)
  └─ urpc_accept() / urpc_connect() wait for PING RESPONSE
       └─ ping_handler must fire
            └─ Mailbox ISR must receive PING
                 ├─ DSP ISR (vector 0/17) never fires
                 └─ ARM ISR (vector 21) never fires
                      └─ Should be vector 23 with PendSV (per factory spec)

Workaround: MBX_Poll() polling
  ├─ Cannot call from worker threads (crash)
  ├─ Cannot call from timer callback (crash)
  ├─ Cannot call from main's while(1) (loop never runs)
  └─ Works from main() before scheduler starts (but data arrives later)
```

## Next Steps

1. **Fix ARM interrupt vector** — Change from 21 to 23, implement PendSV-based deferred processing per factory spec Section 5.4
2. **Fix DSP interrupt routing** — Enable `REG_AP2CP_INTE` (0x46000080) and verify interrupt reaches combined handler
3. **Investigate MBX_Poll thread crashes** — Determine why `mbx_res` struct accesses cause hard faults in thread context
4. **Investigate main loop scheduling** — Why does main's while(1) never execute?
