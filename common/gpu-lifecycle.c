/*
 * Platform-specific GPU lifecycle: the driver-call watchdog and the teardown.
 * See gpu-lifecycle.h for the contract.
 *
 * The watchdog is signal-based because the SDK does not expose pthread: its
 * libpthread.a is an empty archive and pthread_create is only an undefined
 * reference in libc.a's C11-thread support. FreeBSD's own thread primitives
 * (thr_new/thr_create) would need a hand-built ucontext and stack, so an
 * setitimer(ITIMER_REAL)/SIGALRM handler is the least-fragile fallback. The
 * handler is safe because it runs while main() is wedged inside a driver call
 * (sceAgcInit, or sceAgcDriverSubmitDcb) and therefore not inside the probe
 * logger: the write-through-probe.c verdict is the only stdio user at that
 * instant. The same timer is re-armed per phase with a name so the verdict
 * distinguishes "AGC init stalled" from "submit stalled".
 */
#define _POSIX_C_SOURCE 200809L

#include "gpu-lifecycle.h"

#include <dlfcn.h>
#include <signal.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "gpu.h"
#include "probe.h"

/* Set once the guarded driver call has returned, so a late-but-pending
 * SIGALRM is a no-op. */
static volatile sig_atomic_t g_watchdog_done;

/* Copied from the caller at arm time so the handler only reads a stable
 * buffer and never dereferences a caller-owned pointer in the signal path. */
static char g_watchdog_phase[32] = "AGC init";

static void set_phase(const char *phase)
{
    size_t i = 0;

    if (phase == NULL || phase[0] == '\0') {
        phase = "driver call";
    }
    while (i + 1u < sizeof g_watchdog_phase && phase[i] != '\0') {
        g_watchdog_phase[i] = phase[i];
        i++;
    }
    g_watchdog_phase[i] = '\0';
}

static void watchdog_handler(int sig)
{
    (void)sig;

    if (g_watchdog_done) {
        return; /* the call returned; the disarm just lost the race */
    }

    /*
     * This is the one place a payload may call _exit(): main() is wedged
     * inside a driver call and cannot return. Write the verdict through
     * common/probe.c exactly like any other run, then terminate the process
     * without running the CRT/atexit teardown.
     */
    (void)probe_result(-1, "%s stalled", g_watchdog_phase);
    _exit(3);
}

int gpu_watchdog_arm_phase(unsigned timeout_ms, const char *phase)
{
    struct sigaction sa;
    struct itimerval itv;

    set_phase(phase);
    g_watchdog_done = 0;

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = watchdog_handler;
    sa.sa_flags = 0;
    if (sigaction(SIGALRM, &sa, NULL) != 0) {
        return -1;
    }

    memset(&itv, 0, sizeof itv);
    itv.it_value.tv_sec = timeout_ms / 1000u;
    itv.it_value.tv_usec = (timeout_ms % 1000u) * 1000u;
    if (setitimer(ITIMER_REAL, &itv, NULL) != 0) {
        return -1;
    }
    return 0;
}

int gpu_watchdog_arm(unsigned timeout_ms)
{
    return gpu_watchdog_arm_phase(timeout_ms, "AGC init");
}

void gpu_watchdog_disarm(void)
{
    struct itimerval zero;

    g_watchdog_done = 1;
    memset(&zero, 0, sizeof zero);
    (void)setitimer(ITIMER_REAL, &zero, NULL);
}

int gpu_alloc_ladder(size_t requested_mib, size_t alignment, int memory_type,
                     gpu_alloc *out)
{
    size_t ladder[GPU_LADDER_MAX_STEPS];
    size_t n = gpu_ladder_plan(requested_mib, ladder, GPU_LADDER_MAX_STEPS);
    size_t i;

    for (i = 0; i < n; i++) {
        size_t bytes = ladder[i] * 1024u * 1024u;
        int64_t offset = -1;
        int rc = sceKernelAllocateMainDirectMemory(bytes, alignment,
                                                   memory_type, &offset);

        probe_record("alloc size_mib=%lu rc=0x%08x", (unsigned long)ladder[i],
                     (unsigned)rc);
        if (rc == 0) {
            out->offset = offset;
            out->size_mib = ladder[i];
            out->bytes = bytes;
            return 0;
        }
    }
    return -1;
}

/*
 * Resolve one teardown symbol and, if do_call is set, invoke it. Returns 1 when
 * the symbol exists and 0 when it does not, so the caller can record a total of
 * zero as "none-available". The signatures are unverified (see the header):
 * with do_call == 0 this only proves the symbol resolves, and nothing is called.
 */
static int teardown_symbol(void *handle, const char *name, int do_call)
{
    typedef int (*teardown_fn)(void);
    teardown_fn fn = (teardown_fn)dlsym(handle, name);

    if (fn == NULL) {
        return 0;
    }
    if (do_call == 0) {
        probe_record("teardown=%s=present", name);
    } else {
        probe_record("teardown=%s=0x%08x", name, (unsigned)fn());
    }
    return 1;
}

int gpu_teardown(void *agc, void *driver, int do_call)
{
    int found = 0;

    /* Reverse order of init: undo sceAgcInit first, then the driver. */
    found += teardown_symbol(agc, "sceAgcShutdown", do_call);
    found += teardown_symbol(driver, "sceAgcDriverShutdown", do_call);
    found += teardown_symbol(driver, "sceAgcDriverClose", do_call);

    if (found == 0) {
        probe_record("teardown=none-available");
    }
    return found;
}

void gpu_teardown_and_clear(void *agc, void *driver, int do_call)
{
    (void)gpu_teardown(agc, driver, do_call);
    /* Cleared even with do_call == 0: discovery touched nothing, so a clean run
     * leaves the stack as it found it and must not force a reboot. */
    (void)gpu_marker_clear();
    probe_record("gpu-busy=cleared");
}
