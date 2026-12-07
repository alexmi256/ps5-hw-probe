#ifndef PS5_PROBE_GPU_LIFECYCLE_H
#define PS5_PROBE_GPU_LIFECYCLE_H

/*
 * Platform-specific GPU lifecycle helpers shared by vram-pattern and gpu-soak:
 * the AGC-init watchdog and the AGC teardown. These need the console's signal,
 * dlopen and direct-memory facilities, so they are NOT compiled into the host
 * test suite — the host-testable parts (the ladder and the busy marker) live in
 * gpu.{h,c}.
 */

#include <stddef.h>
#include <stdint.h>

/* Direct-memory syscall, imported from libkernel (linked by default). */
int sceKernelAllocateMainDirectMemory(size_t len, size_t alignment,
                                      int memory_type, int64_t *offset);

typedef struct {
    int64_t offset;   /* allocation offset, valid on success */
    size_t size_mib;  /* the ladder step that succeeded */
    size_t bytes;     /* size_mib * 1 MiB */
} gpu_alloc;

/*
 * Allocate GPU-visible direct memory, descending from `requested_mib` (halving
 * down to 4 MiB) until sceKernelAllocateMainDirectMemory succeeds. Records
 * "alloc size_mib=<n> rc=<code>" for every attempt. On success fills `*out`
 * and returns 0; returns -1 when even the smallest step is refused (the caller
 * then emits RESULT: SKIP).
 */
int gpu_alloc_ladder(size_t requested_mib, size_t alignment, int memory_type,
                     gpu_alloc *out);

/*
 * Arm the watchdog for one driver-call phase. If the call has not returned
 * within `timeout_ms`, a SIGALRM handler writes
 * "RESULT: SKIP <phase> stalled" through common/probe.c and terminates the
 * process with _exit(3). `phase` is copied at arm time (payloads pass a string
 * literal such as "submit").
 *
 * The same timer can be re-armed before each call, which resets the deadline
 * for that call; disarm as soon as the last call returns. Returns 0 on
 * success, -1 if the timer could not be armed (the caller records that and
 * proceeds without a watchdog rather than aborting the run).
 */
int gpu_watchdog_arm_phase(unsigned timeout_ms, const char *phase);

/*
 * Arm the watchdog for AGC init. Equivalent to
 * gpu_watchdog_arm_phase(timeout_ms, "AGC init"); kept as the original API so
 * existing callers are unchanged.
 */
int gpu_watchdog_arm(unsigned timeout_ms);

/*
 * Disarm the watchdog after a driver call returns. This also marks the call as
 * done, so a SIGALRM that was already pending when it returned is a harmless
 * no-op rather than a spurious kill.
 */
void gpu_watchdog_disarm(void);

/*
 * Inspect (and, when do_call is set, invoke) the AGC teardown entry points, in
 * reverse order of init: sceAgcShutdown (undoes sceAgcInit), then
 * sceAgcDriverShutdown, then sceAgcDriverClose.
 *
 * The SDK declares none of these — there are no AGC headers — so their
 * signatures are unverified. On x86-64 SysV a call with no arguments still
 * passes whatever happens to be in rdi/rsi/rdx; if a function really expects a
 * context pointer, invoking it is a wild pointer into the graphics stack. That
 * guess costs a wedged console, which is exactly what this code exists to
 * avoid. So with do_call == 0 (the default) this only *discovers* the symbols
 * and records "teardown=<sym>=present" for each (or
 * "teardown=none-available" when none exist), and calls nothing. Set do_call
 * (config teardown_call=1) to actually call them and record
 * "teardown=<sym>=<rc>", on a rebooted console, with the watchdog armed.
 *
 * Returns the number of teardown symbols found. Only call once the GPU is
 * known idle (no fence timeout).
 */
int gpu_teardown(void *agc, void *driver, int do_call);

/*
 * Convenience for any normal exit after a successful sceAgcInit where the run
 * cannot continue (allocation/map/selection failures): runs gpu_teardown() and
 * clears the busy marker, so the next run is not refused. The marker is cleared
 * regardless of do_call — with discovery only the teardown touched nothing, so
 * a clean run leaves the stack as it found it and must not force a reboot.
 * Only call when the GPU is known idle — never on a fence timeout.
 */
void gpu_teardown_and_clear(void *agc, void *driver, int do_call);

#endif /* PS5_PROBE_GPU_LIFECYCLE_H */
