/*
 * gpu-soak — repeated GPU submissions to hunt the ring timeout.
 *
 * gpu-smoke proved a single submission fences in ~15 ms on firmware 13.60, but
 * the games fail after seconds to minutes of continuous GPU work, and the
 * console's signature fault is a ring timeout: a submission that never
 * completes. The interesting test is therefore repetition, not a single fence.
 *
 * This payload reuses gpu-smoke's proven on-hardware path — dlopen the AGC
 * modules, sceAgcInit, a 1 MiB direct-memory allocation, and a WRITE_DATA pair
 * submitted through sceAgcDriverSubmitDcb, with sceAgcSuspendPoint called
 * after every accepted submit (issue #29) — and drives it in a loop whose
 * schedule (when to submit, verify, tick, and stop) lives in soak.c so the host
 * test can pin it without a console. Every iteration writes a fresh marker
 * value and waits on a bounded fence; verification runs every verify_every
 * iterations (and always on the last fenced iteration) so the loop stays honest
 * about where its time goes. A single fence timeout is recorded and the loop
 * keeps going (it may be a stall), but the run stops entirely after
 * max_timeouts, because a GPU that times out repeatedly is the fault being
 * hunted and hammering it further is pointless.
 *
 * The loader passes no argv, so configuration comes from
 * /data/ps5-hw-probe/gpu-soak.conf (see config.h): seconds, iterations, seed,
 * fence_timeout_ms, verify_every, max_timeouts, init_timeout_ms and
 * teardown_call. Defaults stand when the file is absent or a key is missing.
 *
 * Non-destructive: only the direct-memory region this process allocated is
 * written. The verdict is written by common/probe.c; this file returns from
 * main, never exit()s. On a fence timeout the mapping is deliberately not
 * released, because the GPU may still hold the region.
 *
 * GPU lifecycle safety (issue #24): a busy marker written before sceAgcInit
 * and cleared only after a clean teardown; an init watchdog that _exit(3)s if
 * sceAgcInit blocks past init_timeout_ms (the one place _exit is allowed, since
 * main is wedged); and an allocation ladder that degrades instead of failing on
 * one size. See common/gpu-lifecycle.c and docs/02-architecture.md, "GPU path".
 *
 * The WRITE_DATA packet layout and the 16-byte submission descriptor follow
 * BrinooTk/castation tooling/probes/gpu_submit.cpp (GPL-3.0) via gpu-smoke;
 * see NOTICE.md.
 */
#define _POSIX_C_SOURCE 200809L

#include <dlfcn.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "../../../common/gpu-lifecycle.h"
#include "../../../common/gpu.h"
#include "../../../common/probe.h"
#include "config.h"
#include "soak.h"

#define CONFIG_PATH "/data/ps5-hw-probe/gpu-soak.conf"
#define VERSION "0.1.0"

/* 1 MiB, 16 KiB alignment, matching the reference allocation. The allocation
 * ladder requests GPU_MIB; 1 MiB is below the 4 MiB floor, so it is a single
 * step and the region stays exactly GPU_BYTES. */
#define GPU_MIB 1u
#define GPU_BYTES (GPU_MIB * 1024u * 1024u)
#define GPU_ALIGNMENT 0x4000u

/* The marker lives at 512 KiB so the command words (at offset 0) and the
 * write target can never overlap. */
#define MARKER_OFFSET 0x80000u

/* Direct-memory syscalls, imported from libkernel (linked by default).
 * sceKernelAllocateMainDirectMemory is declared in common/gpu-lifecycle.h. */
int sceKernelMapDirectMemory(void **address, size_t len, int prot, int flags,
                             int64_t offset, size_t alignment);
int sceKernelMunmap(void *address, size_t len);
int sceKernelReleaseDirectMemory(int64_t offset, size_t len);

/* The 16-byte submission descriptor and the AGC entry-point types are shared
 * with the other GPU payloads in common/gpu.h. */

static uint64_t elapsed_us(const struct timespec *start,
                           const struct timespec *end)
{
    long long sec = (long long)end->tv_sec - (long long)start->tv_sec;
    long long nsec = (long long)end->tv_nsec - (long long)start->tv_nsec;

    if (nsec < 0) {
        sec--;
        nsec += 1000000000LL;
    }
    return (uint64_t)(sec * 1000000LL + nsec / 1000);
}

/*
 * Push CPU writes out to the direct-memory mapping so the GPU sees the command
 * words and the reset marker. Follows
 * BrinooTk/castation tooling/probes/gpu_submit.cpp:115-117.
 */
static void cache_flush(const void *p, size_t len)
{
    const unsigned char *base = p;
    size_t at;

    for (at = 0; at < len; at += 64) {
        __asm__ volatile("clflush (%0)" : : "r"(base + at) : "memory");
    }
    __asm__ volatile("mfence" : : : "memory");
}

/*
 * Poll `marker` until it equals `value` or `timeout_ms` elapses. Returns 1 on
 * completion, 0 on timeout, and stores the elapsed time. Never blocks
 * indefinitely: the deadline is enforced against CLOCK_MONOTONIC.
 */
static int wait_for_value(volatile uint64_t *marker, uint64_t value,
                          unsigned timeout_ms, uint64_t *elapsed_out)
{
    const uint64_t deadline_us = (uint64_t)timeout_ms * 1000ULL;
    const struct timespec delay = {0, 1000000}; /* 1 ms */
    struct timespec t0;
    uint64_t spent;

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        struct timespec now;

        if (*marker == value) {
            clock_gettime(CLOCK_MONOTONIC, &now);
            spent = elapsed_us(&t0, &now);
            if (elapsed_out != NULL) {
                *elapsed_out = spent;
            }
            return 1;
        }

        clock_gettime(CLOCK_MONOTONIC, &now);
        spent = elapsed_us(&t0, &now);
        if (spent >= deadline_us) {
            if (elapsed_out != NULL) {
                *elapsed_out = spent;
            }
            return 0;
        }
        (void)nanosleep(&delay, NULL);
    }
}

/* Everything do_submit/do_verify need to reach the hardware. */
typedef struct {
    void *memory;                 /* base of the direct-memory mapping */
    uint32_t *words;              /* command words at offset 0 */
    volatile uint64_t *marker;    /* the 64-bit write target */
    gpu_entry_points ep;          /* init/submit/suspend, resolved once */
    unsigned fence_timeout_ms;
} submit_ctx;

typedef struct {
    volatile uint64_t *marker;
    uint64_t value;
    unsigned timeout_ms;
    uint64_t *elapsed_us;
} soak_fence_ctx;

static int soak_fence_wait(void *opaque)
{
    soak_fence_ctx *f = opaque;

    return wait_for_value(f->marker, f->value, f->timeout_ms, f->elapsed_us);
}

static int do_submit(void *opaque, uint64_t iter, uint64_t value,
                     gpu_soak_fence *fence)
{
    submit_ctx *c = opaque;
    const uintptr_t lo_addr = (uintptr_t)c->marker;
    const uintptr_t hi_addr = lo_addr + 4u;
    gpu_submission desc;
    soak_fence_ctx fctx;
    uint64_t elapsed = 0;
    int submit_rc = 0;
    int suspend_rc = 0;
    gpu_round_status status;

    /* Reset the marker to the bitwise complement of the target value so a
     * no-op GPU can never be mistaken for a completed write. */
    *c->marker = ~value;

    /*
     * Two TYPE3 WRITE_DATA packets, one per 32-bit half of the 64-bit value.
     * Layout follows BrinooTk/castation tooling/probes/gpu_submit.cpp:71-75,
     * emitted twice so the full 64-bit value lands in the marker.
     */
    c->words[0] = 0xc0033700u; /* WRITE_DATA, low half */
    c->words[1] = (5u << 8) | (1u << 20); /* memory dest + write confirm */
    c->words[2] = (uint32_t)lo_addr;
    c->words[3] = (uint32_t)(lo_addr >> 32);
    c->words[4] = (uint32_t)value;
    c->words[5] = 0xc0033700u; /* WRITE_DATA, high half */
    c->words[6] = (5u << 8) | (1u << 20);
    c->words[7] = (uint32_t)hi_addr;
    c->words[8] = (uint32_t)(hi_addr >> 32);
    c->words[9] = (uint32_t)(value >> 32);
    c->words[10] = 0xc0011000u; /* NOP */
    c->words[11] = 0;

    cache_flush(c->memory, GPU_BYTES);

    desc.words = c->words;
    desc.count = 12;
    desc.flag = 0;
    desc.pad[0] = 0;
    desc.pad[1] = 0;
    desc.pad[2] = 0;

    fctx.marker = c->marker;
    fctx.value = value;
    fctx.timeout_ms = c->fence_timeout_ms;
    fctx.elapsed_us = &elapsed;

    /* submit, then sceAgcSuspendPoint, then the fence. */
    status = gpu_submit_round(&c->ep, &desc, soak_fence_wait, &fctx,
                              &submit_rc, &suspend_rc);
    fence->fenced = (status == GPU_ROUND_FENCED);
    fence->elapsed_us = elapsed;

    /* A soak can run a million iterations, so the submit/suspend records are
     * kept to the first iteration and to anything that went wrong rather than
     * one line pair per submission. The first round is the one the missing
     * suspend point used to break (issue #29), and a failure names itself. */
    if (iter == 0 || submit_rc != 0 || suspend_rc != 0) {
        probe_record("submit i=%lu rc=0x%08x value=0x%llx",
                     (unsigned long)(iter + 1), (unsigned)submit_rc,
                     (unsigned long long)value);
        if (submit_rc == 0) {
            probe_record("suspend i=%lu rc=0x%08x", (unsigned long)(iter + 1),
                         (unsigned)suspend_rc);
        }
    }

    if (submit_rc != 0) {
        return -1;
    }

    /* A timeout is reported by soak.c's on_timeout callback, which owns the
     * 1-based iteration numbering for that record. */
    return 0;
}

static int do_verify(void *opaque, uint64_t iter, uint64_t value)
{
    submit_ctx *c = opaque;
    uint64_t got = *c->marker;

    if (got == value) {
        return 0;
    }
    probe_record("iter=%lu verify=mismatch got=0x%llx expected=0x%llx",
                 (unsigned long)iter, (unsigned long long)got,
                 (unsigned long long)value);
    return -1;
}

static void on_tick(void *opaque, uint64_t elapsed_s, uint64_t submits,
                    uint64_t timeouts, uint64_t max_fence_us)
{
    (void)opaque;

    probe_record("tick elapsed_s=%lu submits=%lu timeouts=%lu max_fence_us=%lu",
                 (unsigned long)elapsed_s, (unsigned long)submits,
                 (unsigned long)timeouts, (unsigned long)max_fence_us);
}

static void on_timeout(void *opaque, uint64_t iter, uint64_t elapsed_us)
{
    (void)opaque;

    probe_record("iter=%lu fence=timeout elapsed_us=%lu", (unsigned long)iter,
                 (unsigned long)elapsed_us);
}

int main(void)
{
    gpu_soak_config cfg;
    size_t rejected = 0;
    void *agc = NULL;
    void *driver = NULL;
    gpu_entry_points ep;
    const char *skip;
    uint64_t state = 0;
    int init_rc;
    int64_t offset = -1;
    void *memory = NULL;
    uint32_t *words;
    volatile uint64_t *marker;
    submit_ctx sctx;
    gpu_soak_opts opts;
    gpu_soak_result result;

    if (probe_open("gpu-soak", VERSION) != 0) {
        return 1;
    }

    gpu_soak_config_init(&cfg);
    if (gpu_soak_config_load(&cfg, CONFIG_PATH, &rejected) != 0) {
        probe_record("config=error path=%s", CONFIG_PATH);
        return probe_result(-1, "cannot read %s", CONFIG_PATH);
    }
    probe_record("config=seconds=%u iterations=%lu seed=%lu "
                 "fence_timeout_ms=%u verify_every=%u max_timeouts=%u "
                 "init_timeout_ms=%u teardown_call=%u rejected=%lu",
                 cfg.seconds, (unsigned long)cfg.iterations,
                 (unsigned long)cfg.seed, cfg.fence_timeout_ms,
                 cfg.verify_every, cfg.max_timeouts, cfg.init_timeout_ms,
                 cfg.teardown_call, (unsigned long)rejected);

    /* Precondition: refuse if this boot already wedged and failed to clear the
     * busy marker. A marker from an earlier boot is recorded, cleared and
     * allowed through. Checked before any AGC module is loaded. */
    if (gpu_marker_check() == GPU_MARKER_WEDGED) {
        return probe_result(
            -1,
            "graphics stack previously wedged; reboot the console or delete "
            "/data/ps5-hw-probe/gpu-busy");
    }

    /* 1. Load the AGC modules and resolve the AGC entry points. Load by
     * basename with RTLD_LAZY, never by absolute path with RTLD_NOW (a known
     * hang; see docs/07-agc-spike.md). */
    agc = dlopen("libSceAgc.sprx", RTLD_LAZY);
    if (agc == NULL) {
        const char *e = dlerror();
        probe_record("module=libSceAgc.sprx load=fail error=%s",
                     e != NULL ? e : "unknown");
    } else {
        probe_record("module=libSceAgc.sprx load=ok");
    }

    driver = dlopen("libSceAgcDriver.sprx", RTLD_LAZY);
    if (driver == NULL) {
        const char *e = dlerror();
        probe_record("module=libSceAgcDriver.sprx load=fail error=%s",
                     e != NULL ? e : "unknown");
    } else {
        probe_record("module=libSceAgcDriver.sprx load=ok");
    }

    if (agc == NULL || driver == NULL) {
        return probe_result(-1, "AGC modules unavailable");
    }

    /* Resolve the AGC entry points, including sceAgcSuspendPoint. The helper
     * records "dlsym=<name> result=ok|missing" for each. */
    if (gpu_resolve_entry_points(agc, driver, &ep) != 0) {
        return probe_result(-1, "AGC entry points unavailable");
    }

    /* Without the suspend point only the first submission executes, so a soak
     * would measure nothing at all. SKIP before AGC is initialised. */
    skip = gpu_skip_reason(&ep);
    if (skip != NULL) {
        return probe_result(-1, "%s", skip);
    }

    /* 2. Claim the GPU, then initialise AGC under a watchdog. The marker is
     * written before the first AGC call (sceAgcInit) and cleared only after a
     * clean teardown; if this process hangs or wedges, the marker stays and the
     * next run refuses (docs/02-architecture.md, "GPU path"). */
    if (gpu_marker_write() != 0) {
        probe_record("gpu-busy=write-failed");
    } else {
        probe_record("gpu-busy=set");
    }

    if (gpu_watchdog_arm(cfg.init_timeout_ms) != 0) {
        probe_record("watchdog=arm-failed");
    } else {
        probe_record("watchdog=armed timeout_ms=%u", cfg.init_timeout_ms);
    }
    init_rc = ep.init(&state, (uint32_t)sizeof state);
    gpu_watchdog_disarm();
    probe_record("agc_init=0x%08x", (unsigned)init_rc);
    if (init_rc != 0) {
        /* Init was refused, not wedged: nothing was initialised, so there is
         * nothing to tear down. Clear the marker and fail. */
        (void)gpu_marker_clear();
        probe_record("gpu-busy=cleared");
        return probe_result(1, NULL);
    }

    /* 3. Allocate GPU-visible direct memory through the allocation ladder.
     * Protection 0x33, type 0x0c. GPU_MIB (1 MiB) is below the 4 MiB floor, so
     * this is a single step, but it still records and degrades like any other. */
    {
        gpu_alloc alloc;

        if (gpu_alloc_ladder(GPU_MIB, GPU_ALIGNMENT, 0x0c, &alloc) != 0) {
            /* Nothing was submitted yet, so the GPU is idle: tear down and
             * clear the marker before refusing. */
            gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
            return probe_result(-1, "direct memory allocation refused");
        }
        offset = alloc.offset;
        probe_record("direct=allocate=ok size_mib=%lu offset=0x%llx",
                     (unsigned long)alloc.size_mib,
                     (unsigned long long)offset);
    }

    {
        int map_rc = sceKernelMapDirectMemory(&memory, GPU_BYTES, 0x33, 0,
                                              offset, GPU_ALIGNMENT);
        probe_record("direct=map=0x%08x address=0x%llx", (unsigned)map_rc,
                     (unsigned long long)(uintptr_t)memory);
        if (map_rc != 0 || memory == NULL) {
            (void)sceKernelReleaseDirectMemory(offset, GPU_BYTES);
            gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
            return probe_result(-1, "direct memory map failed 0x%08x",
                                (unsigned)(map_rc != 0 ? map_rc : -1));
        }
    }

    memset(memory, 0, GPU_BYTES);
    words = (uint32_t *)memory;
    marker = (volatile uint64_t *)((unsigned char *)memory + MARKER_OFFSET);

    sctx.memory = memory;
    sctx.words = words;
    sctx.marker = marker;
    sctx.ep = ep;
    sctx.fence_timeout_ms = cfg.fence_timeout_ms;

    opts.seconds = cfg.seconds;
    opts.iterations = cfg.iterations;
    opts.verify_every = cfg.verify_every;
    opts.max_timeouts = cfg.max_timeouts;

    if (gpu_soak_run(&opts, cfg.seed,
                     do_submit, &sctx,
                     do_verify, &sctx,
                     on_tick, NULL,
                     on_timeout, NULL,
                     &result) != 0) {
        /* Unreachable in practice: config clamps seconds to >= 1. */
        (void)sceKernelMunmap(memory, GPU_BYTES);
        (void)sceKernelReleaseDirectMemory(offset, GPU_BYTES);
        gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
        return probe_result(-1, "invalid soak bounds");
    }

    {
        uint64_t sec = result.elapsed_us / 1000000ULL;
        uint64_t avg = result.fenced != 0 ? result.fence_sum_us / result.fenced
                                          : 0;
        uint64_t subs_per_s = sec != 0 ? result.submits / sec : 0;

        probe_record("soak submits=%lu timeouts=%lu seconds=%lu "
                     "avg_fence_us=%lu max_fence_us=%lu subs_per_s=%lu",
                     (unsigned long)result.submits,
                     (unsigned long)result.timeouts, (unsigned long)sec,
                     (unsigned long)avg, (unsigned long)result.max_fence_us,
                     (unsigned long)subs_per_s);
    }

    /* Tear AGC down, release the mapping, and clear the marker only when the
     * GPU is known idle: any fence timeout means a submission may still be in
     * flight (docs/07-agc-spike.md §6), so the stack may be wedged. On timeout
     * the process returns, releases nothing, and leaves the marker for the next
     * run to refuse on until the console is rebooted. */
    if (result.timeouts == 0) {
        (void)sceKernelMunmap(memory, GPU_BYTES);
        (void)sceKernelReleaseDirectMemory(offset, GPU_BYTES);
        gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
    } else {
        probe_record("gpu-busy=kept reason=fence-timeout");
    }

    {
        uint64_t total =
            result.timeouts + result.submit_errors + result.verify_errors;
        int failed = total > (uint64_t)INT_MAX ? INT_MAX : (int)total;

        return probe_result(failed, NULL);
    }
}
