/*
 * gpu-smoke — the first GPU submission test.
 *
 * Proves that a payload can drive the GPU command processor: dlopen the AGC
 * modules, initialise a context, allocate GPU-visible direct memory, submit a
 * TYPE3 WRITE_DATA command that writes a known 64-bit value, call
 * sceAgcSuspendPoint so the ring advances, and read that value back through the
 * CPU mapping. A submission that never completes is the same ring timeout the
 * console already produces in games, so the fence wait has a hard deadline and
 * the payload always returns (see docs/02-architecture.md, "GPU path").
 *
 * Every submission is followed by the suspend point before the fence poll
 * (issue #29): without it only the first submission in a process executes.
 * That is still not enough on firmware 13.60 — the reference implementation
 * hangs the same way — so `strategy` selects one inter-submission experiment
 * (issue #33): plain, wait_clear, reset, set_mode or multi. common/gpu.c owns
 * the plain call order and common/gpu-strategy.c owns the experiments. A
 * strategy whose optional symbols are missing is a SKIP, never a fallback.
 *
 * The loader passes no argv, so configuration comes from
 * /data/ps5-hw-probe/gpu-smoke.conf (see config.h): optional fence_timeout_ms,
 * iterations, value_seed, strategy, submit_mode, init_timeout_ms and
 * teardown_call lines. Defaults stand when the file is absent or a key is
 * missing.
 *
 * GPU lifecycle safety matches gpu-soak and vram-pattern (issue #31): a busy
 * marker written before sceAgcInit and cleared only after a clean teardown; an
 * init watchdog and a per-submission watchdog that _exit(3)s with a SKIP if a
 * driver call blocks (the one place _exit is allowed, since main is wedged);
 * and the shared allocation ladder and teardown discovery. On a fence timeout
 * the marker is kept and nothing is released, because a submission may still be
 * in flight. See common/gpu-lifecycle.c and docs/02-architecture.md, "GPU path".
 *
 * Non-destructive: only the direct-memory region this process allocated is
 * written. The verdict is written by common/probe.c; this file returns from
 * main, never exit()s.
 *
 * The WRITE_DATA packet layout and the 16-byte submission descriptor follow
 * BrinooTk/castation tooling/probes/gpu_submit.cpp (GPL-3.0); see NOTICE.md.
 */
#define _POSIX_C_SOURCE 200809L

#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "../../../common/gpu-lifecycle.h"
#include "../../../common/gpu-strategy.h"
#include "../../../common/gpu.h"
#include "../../../common/probe.h"
#include "config.h"

#define CONFIG_PATH "/data/ps5-hw-probe/gpu-smoke.conf"
#define VERSION "0.1.0"

/* 1 MiB, 16 KiB alignment, matching the reference allocation. GPU_MIB is below
 * the allocation ladder's 4 MiB floor, so it is a single step. */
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

/* The value the GPU writes: a deterministic, well-mixed function of the seed
 * and the iteration index, so a run is replayable from its own log and a fresh
 * value per iteration cannot be masked by a stale cache line. */
static uint64_t marker_value(uint64_t seed, uint32_t iteration)
{
    uint64_t x = seed + UINT64_C(0x9E3779B97F4A7C15) * (uint64_t)iteration;

    x ^= x >> 30;
    x *= UINT64_C(0xBF58476D1CE4E5B9);
    x ^= x >> 27;
    x *= UINT64_C(0x94D049BB133111EB);
    x ^= x >> 31;
    return x;
}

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

/* The completion check for one round: the marker reaches the value. */
typedef struct {
    volatile uint64_t *marker;
    uint64_t value;
    unsigned timeout_ms;
    uint64_t *elapsed_us; /* set by wait_for_value */
} fence_ctx;

static int fence_marker(void *opaque)
{
    fence_ctx *f = opaque;

    return wait_for_value(f->marker, f->value, f->timeout_ms, f->elapsed_us);
}

int main(void)
{
    gpu_config cfg;
    size_t rejected = 0;
    void *agc = NULL;
    void *driver = NULL;
    gpu_entry_points ep;
    gpu_strategy_ops strategy_ops;
    const char *skip;
    uint64_t state = 0;
    int init_rc;
    int strategy_rc = 0;
    int strategy_errors = 0;
    int64_t offset = -1;
    void *memory = NULL;
    uint32_t *words;
    volatile uint64_t *marker;
    int timed_out = 0;
    int errors = 0;
    int watchdog_logged = 0;
    unsigned iter;

    if (probe_open("gpu-smoke", VERSION) != 0) {
        return 1;
    }

    gpu_config_init(&cfg);
    if (gpu_config_load(&cfg, CONFIG_PATH, &rejected) != 0) {
        probe_record("config=error path=%s", CONFIG_PATH);
        return probe_result(-1, "cannot read %s", CONFIG_PATH);
    }
    probe_record("config=fence_timeout_ms=%u iterations=%u value_seed=%lu "
                 "strategy=%s submit_mode=%d init_timeout_ms=%u "
                 "teardown_call=%u rejected=%lu",
                 cfg.fence_timeout_ms, cfg.iterations,
                 (unsigned long)cfg.value_seed,
                 gpu_strategy_name(cfg.strategy), cfg.submit_mode,
                 cfg.init_timeout_ms, cfg.teardown_call,
                 (unsigned long)rejected);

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

    /* Without the suspend point only the first submission executes, so the
     * remaining iterations cannot run. SKIP before AGC is even initialised. */
    skip = gpu_skip_reason(&ep);
    if (skip != NULL) {
        return probe_result(-1, "%s", skip);
    }

    /* Resolve the optional strategy symbols once, before AGC is initialised,
     * and refuse a strategy whose symbols are absent instead of quietly running
     * plain. Every lookup is recorded as dlsym=<name> result=ok|missing. */
    if (gpu_strategy_resolve(agc, driver, &strategy_ops) != 0) {
        return probe_result(-1, "strategy unavailable");
    }
    skip = gpu_strategy_unavailable(&strategy_ops, cfg.strategy);
    if (skip != NULL) {
        probe_record("strategy=%s available=0",
                     gpu_strategy_name(cfg.strategy));
        return probe_result(-1, "%s", skip);
    }
    probe_record("strategy=%s available=1", gpu_strategy_name(cfg.strategy));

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
     * this is a single step, but it still records and degrades like the other
     * GPU payloads. */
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

    /* The one pre-loop strategy step: set_mode calls sceAgcSetSubmitMode with
     * the configured value before any submission. The pending record is written
     * before the call so a hang names it. */
    if (gpu_strategy_begin(&strategy_ops, cfg.strategy, cfg.submit_mode,
                           &strategy_rc) != 0) {
        (void)sceKernelMunmap(memory, GPU_BYTES);
        (void)sceKernelReleaseDirectMemory(offset, GPU_BYTES);
        gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
        return probe_result(-1, "strategy unavailable");
    }
    if (strategy_rc != 0) {
        strategy_errors++;
    }

    /* 4 + 5. For each iteration: build a WRITE_DATA packet, submit it through
     * the selected strategy, then wait on the marker with a bounded deadline
     * and verify the readback. The suspend point is called after every accepted
     * submit (issue #29); the strategy decides what else happens between
     * iterations (issue #33). */
    for (iter = 0; iter < cfg.iterations; iter++) {
        const uint64_t value = marker_value(cfg.value_seed, iter);
        const uintptr_t lo_addr = (uintptr_t)marker;
        const uintptr_t hi_addr = lo_addr + 4u;
        uint64_t elapsed = 0;
        uint64_t got;
        gpu_strategy_result sres;
        gpu_strategy_status sstatus;
        fence_ctx fence;

        /* Reset the marker to the bitwise complement of the target value so a
         * no-op GPU can never be mistaken for a completed write. */
        *marker = ~value;

        /*
         * Two TYPE3 WRITE_DATA packets, one per 32-bit half of the 64-bit
         * value. Layout follows
         * BrinooTk/castation tooling/probes/gpu_submit.cpp:71-75, emitted
         * twice so the full 64-bit value lands in the marker.
         */
        words[0] = 0xc0033700u; /* WRITE_DATA, low half */
        words[1] = (5u << 8) | (1u << 20); /* memory dest + write confirm */
        words[2] = (uint32_t)lo_addr;
        words[3] = (uint32_t)(lo_addr >> 32);
        words[4] = (uint32_t)value;
        words[5] = 0xc0033700u; /* WRITE_DATA, high half */
        words[6] = (5u << 8) | (1u << 20);
        words[7] = (uint32_t)hi_addr;
        words[8] = (uint32_t)(hi_addr >> 32);
        words[9] = (uint32_t)(value >> 32);
        words[10] = 0xc0011000u; /* NOP */
        words[11] = 0;

        cache_flush(memory, GPU_BYTES);

        {
            gpu_submission desc;

            desc.words = words;
            desc.count = 12;
            desc.flag = 0;
            desc.pad[0] = 0;
            desc.pad[1] = 0;
            desc.pad[2] = 0;

            fence.marker = marker;
            fence.value = value;
            fence.timeout_ms = cfg.fence_timeout_ms;
            fence.elapsed_us = &elapsed;

            /* One deadline covers submit + suspend (and any strategy call):
             * they are one submission step, and a suspend point that blocks
             * is as much a stall as a submit that does not return. */
            if (gpu_watchdog_arm_phase(cfg.init_timeout_ms, "submit") != 0) {
                if (!watchdog_logged) {
                    probe_record("watchdog=arm-failed phase=submit");
                    watchdog_logged = 1;
                }
            } else if (!watchdog_logged) {
                probe_record("watchdog=armed phase=submit timeout_ms=%u",
                             cfg.init_timeout_ms);
                watchdog_logged = 1;
            }

            sstatus = gpu_strategy_round(&ep, &strategy_ops, cfg.strategy,
                                         iter, cfg.fence_timeout_ms, &desc,
                                         fence_marker, &fence, &sres);
            gpu_watchdog_disarm();
        }

        /* One line per iteration says which API was called and the rc of every
         * step, so a hang is always attributable to the iteration in flight. */
        probe_record("iter=%u api=%s submit=%d suspend=%d strategy=%s "
                     "extra=%d",
                     iter, sres.api, sres.submit_rc, sres.suspend_rc,
                     gpu_strategy_name(cfg.strategy), sres.extra_rc);

        if (sstatus == GPU_STRATEGY_NO_SUSPEND ||
            sstatus == GPU_STRATEGY_UNAVAILABLE) {
            errors++;
            continue;
        }
        if (sstatus == GPU_STRATEGY_WAIT_TIMEOUT) {
            /* The driver still reports a suspend point in flight after the
             * bounded wait. Do not stack another submission on top of it. */
            errors++;
            timed_out = 1;
            probe_record("iter=%u strategy=wait_clear result=timeout "
                         "last_rc=%d",
                         iter, sres.extra_rc);
            break;
        }
        if (sres.extra_rc != 0) {
            strategy_errors++;
        }
        if (sstatus == GPU_STRATEGY_SUBMIT_ERROR) {
            errors++;
            continue;
        }

        if (sstatus == GPU_STRATEGY_TIMEOUT) {
            errors++;
            timed_out = 1;
            got = *marker;
            probe_record("iter=%u fence=timeout elapsed_us=%llu", iter,
                         (unsigned long long)elapsed);
            probe_record("iter=%u readback=timeout got=0x%llx", iter,
                         (unsigned long long)got);
            continue;
        }
        probe_record("iter=%u fence=ok elapsed_us=%llu", iter,
                     (unsigned long long)elapsed);

        got = *marker;
        if (got != value) {
            errors++;
            probe_record("iter=%u readback=mismatch got=0x%llx "
                         "expected=0x%llx",
                         iter, (unsigned long long)got,
                         (unsigned long long)value);
        } else {
            probe_record("iter=%u readback=ok", iter);
        }
    }

    /* Only release the mapping and tear AGC down when the GPU is known idle: a
     * fence timeout means a submission may still be in flight
     * (docs/07-agc-spike.md §6). On timeout the process returns, releases
     * nothing, and leaves the busy marker for the next run to refuse on until
     * the console is rebooted. */
    if (!timed_out) {
        (void)sceKernelMunmap(memory, GPU_BYTES);
        (void)sceKernelReleaseDirectMemory(offset, GPU_BYTES);
        gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
    } else {
        probe_record("gpu-busy=kept reason=fence-timeout");
    }

    return probe_result(errors + strategy_errors, NULL);
}
