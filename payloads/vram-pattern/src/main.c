/*
 * vram-pattern — exercise GDDR6 from the GPU side.
 *
 * The console faults with GPU page faults in both directions
 * (docs/01-evidence.md), so the question is now the GPU's view of memory and
 * its address translation. This payload allocates a large direct-memory region,
 * fills it from the CPU with a known pattern, then has the GPU write a distinct
 * 64-bit sentinel into each of many evenly-spread marker slots, and finally
 * verifies every 8-byte word from the CPU:
 *
 *   - every marker slot holds its sentinel (the GPU really wrote it), and
 *   - every other slot still holds the CPU pattern (a stray GPU write anywhere
 *     else corrupts a known value, and its offset is the interesting datum).
 *
 * A TYPE3 WRITE_DATA packet writes one 32-bit word, so markers are written as
 * two-packet pairs (low + high half), exactly as gpu-smoke does. By default one
 * marker pair is one submission, matching the proven gpu-smoke path; the batch
 * config key groups 1..32 markers into a single sceAgcDriverSubmitDcb call when
 * a run explicitly asks for it. Every accepted submit is followed immediately
 * by sceAgcSuspendPoint (issue #29): without it only the first batch executes
 * and every later marker keeps its complement.
 *
 * The loader passes no argv, so configuration comes from
 * /data/ps5-hw-probe/vram-pattern.conf (see config.h): optional size_mib,
 * markers, batch, seed, fence_timeout_ms, init_timeout_ms and teardown_call
 * lines. Defaults stand when the file is absent or a key is missing.
 *
 * Non-destructive: only the direct-memory regions this process allocated are
 * written. The verdict is written by common/probe.c; this file returns from
 * main, never exit()s. On a fence timeout the mapping is deliberately NOT
 * released (a submission may still be in flight; docs/07-agc-spike.md §6).
 *
 * GPU lifecycle safety (issue #24): a busy marker written before sceAgcInit
 * and cleared only after a clean teardown; a driver-call watchdog that
 * _exit(3)s if sceAgcInit or any submission blocks past its deadline (the one
 * place _exit is allowed, since main is wedged); and an allocation ladder that
 * degrades instead of failing on one size. The submission loop records each
 * call before and after it returns and emits a per-second tick, so a stalled
 * call is identifiable from the log alone (issue #26). See
 * common/gpu-lifecycle.c and docs/02-architecture.md, "GPU path".
 *
 * The WRITE_DATA packet layout, the 16-byte submission descriptor and the
 * cache-flush-before-submit idiom follow gpu-smoke, which follows
 * BrinooTk/castation tooling/probes/gpu_submit.cpp (GPL-3.0); see NOTICE.md.
 */
#define _POSIX_C_SOURCE 200809L

#include <dlfcn.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../../common/gpu-lifecycle.h"
#include "../../../common/gpu.h"
#include "../../../common/patterns.h"
#include "../../../common/probe.h"
#include "config.h"
#include "vram.h"

#define CONFIG_PATH "/data/ps5-hw-probe/vram-pattern.conf"
#define VERSION "0.1.0"

/* 16 KiB alignment, matching gpu-smoke's reference allocation. */
#define ALIGNMENT 0x4000u

/* Words per marker: WRITE_DATA low (5) + WRITE_DATA high (5) + NOP (2). */
#define WORDS_PER_MARKER 12u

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
 * Push CPU writes out to a direct-memory mapping so the GPU sees the command
 * words and the reset markers. Follows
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

/* Release both direct-memory regions. Only called when the GPU is known idle. */
static void release_regions(void *surface, size_t surface_bytes,
                            int64_t surface_offset, void *cmd, size_t cmd_bytes,
                            int64_t cmd_offset)
{
    (void)sceKernelMunmap(surface, surface_bytes);
    (void)sceKernelReleaseDirectMemory(surface_offset, surface_bytes);
    (void)sceKernelMunmap(cmd, cmd_bytes);
    (void)sceKernelReleaseDirectMemory(cmd_offset, cmd_bytes);
}

int main(void)
{
    vram_config cfg;
    size_t rejected = 0;
    void *agc = NULL;
    void *driver = NULL;
    gpu_entry_points ep;
    const char *skip;
    uint64_t state = 0;
    int init_rc;
    int64_t surface_offset = -1;
    int64_t cmd_offset = -1;
    void *surface = NULL;
    void *cmd = NULL;
    size_t surface_bytes;
    size_t used_mib = 0;
    size_t cmd_words;
    size_t cmd_bytes;
    vram_marker *markers = NULL;
    uint32_t *cmd_buf;
    unsigned batches;
    unsigned submits_done = 0;
    unsigned submit_timeout_ms;
    int watchdog_logged = 0;
    int submit_errors = 0;
    int timed_out = 0;
    uint64_t fence_us = 0;
    vram_verify_result ver;
    size_t total_errors;
    size_t i;

    if (probe_open("vram-pattern", VERSION) != 0) {
        return 1;
    }

    vram_config_init(&cfg);
    if (vram_config_load(&cfg, CONFIG_PATH, &rejected) != 0) {
        probe_record("config=error path=%s", CONFIG_PATH);
        return probe_result(-1, "cannot read %s", CONFIG_PATH);
    }
    probe_record("config=size_mib=%lu markers=%u batch=%u seed=%lu "
                 "fence_timeout_ms=%u init_timeout_ms=%u teardown_call=%u "
                 "rejected=%lu",
                 (unsigned long)cfg.size_mib, cfg.markers, cfg.batch,
                 (unsigned long)cfg.seed, cfg.fence_timeout_ms,
                 cfg.init_timeout_ms, cfg.teardown_call,
                 (unsigned long)rejected);

    /* Every driver call gets the same deadline as AGC init; the phase name in
     * the verdict tells the operator which call blocked. */
    submit_timeout_ms = cfg.init_timeout_ms;

    /* Precondition: refuse if a previous run wedged and failed to clear the
     * busy marker. Checked before any AGC module is loaded. */
    if (gpu_marker_present()) {
        return probe_result(-1,
                            "graphics stack previously wedged; reboot the console");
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

    /* Without the suspend point only the first submission executes, so every
     * marker after the first would still hold its complement — the test would
     * "pass" having proven nothing about the rest of the surface. SKIP before
     * the busy marker is written and before AGC is initialised. */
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

    /* 3. Allocate and map the pattern surface. Protection 0x33, type 0x0c.
     * The allocation ladder descends from the requested size down to 4 MiB, so
     * a refused large region degrades instead of failing outright. */
    {
        gpu_alloc alloc;

        if (gpu_alloc_ladder(cfg.size_mib, ALIGNMENT, 0x0c, &alloc) != 0) {
            /* Nothing was submitted yet, so the GPU is idle: tear down and
             * clear the marker before refusing. */
            gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
            return probe_result(-1, "surface allocation refused at %u MiB",
                                GPU_LADDER_MIN_MIB);
        }
        surface_offset = alloc.offset;
        surface_bytes = alloc.bytes;
        used_mib = alloc.size_mib;
        probe_record("surface=allocate=ok size_mib=%lu offset=0x%llx",
                     (unsigned long)used_mib,
                     (unsigned long long)surface_offset);
    }
    {
        int map_rc = sceKernelMapDirectMemory(&surface, surface_bytes, 0x33, 0,
                                              surface_offset, ALIGNMENT);
        probe_record("surface=map=0x%08x address=0x%llx", (unsigned)map_rc,
                     (unsigned long long)(uintptr_t)surface);
        if (map_rc != 0 || surface == NULL) {
            (void)sceKernelReleaseDirectMemory(surface_offset, surface_bytes);
            gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
            return probe_result(-1, "surface map failed 0x%08x",
                                (unsigned)(map_rc != 0 ? map_rc : -1));
        }
    }

    /* 4. Allocate and map the command buffer (kept separate so the entire
     * pattern surface stays fully verified — no command words pollute it). */
    cmd_words = (size_t)cfg.markers * WORDS_PER_MARKER;
    cmd_bytes = cmd_words * sizeof(uint32_t);
    cmd_bytes = (cmd_bytes + ALIGNMENT - 1u) & ~(size_t)(ALIGNMENT - 1u);
    {
        int alloc_rc = sceKernelAllocateMainDirectMemory(
            cmd_bytes, ALIGNMENT, 0x0c, &cmd_offset);
        probe_record("cmd=allocate=0x%08x offset=0x%llx bytes=%lu",
                     (unsigned)alloc_rc, (unsigned long long)cmd_offset,
                     (unsigned long)cmd_bytes);
        if (alloc_rc != 0) {
            (void)sceKernelMunmap(surface, surface_bytes);
            (void)sceKernelReleaseDirectMemory(surface_offset, surface_bytes);
            gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
            return probe_result(-1, "command buffer allocation failed 0x%08x",
                                (unsigned)alloc_rc);
        }
    }
    {
        int map_rc = sceKernelMapDirectMemory(&cmd, cmd_bytes, 0x33, 0,
                                              cmd_offset, ALIGNMENT);
        probe_record("cmd=map=0x%08x address=0x%llx", (unsigned)map_rc,
                     (unsigned long long)(uintptr_t)cmd);
        if (map_rc != 0 || cmd == NULL) {
            (void)sceKernelMunmap(surface, surface_bytes);
            (void)sceKernelReleaseDirectMemory(surface_offset, surface_bytes);
            (void)sceKernelReleaseDirectMemory(cmd_offset, cmd_bytes);
            gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
            return probe_result(-1, "command buffer map failed 0x%08x",
                                (unsigned)(map_rc != 0 ? map_rc : -1));
        }
    }

    /* 5. Choose the marker offsets and fill the surface with the CPU pattern. */
    markers = malloc((size_t)cfg.markers * sizeof *markers);
    if (markers == NULL) {
        release_regions(surface, surface_bytes, surface_offset, cmd, cmd_bytes,
                        cmd_offset);
        gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
        return probe_result(-1, "marker array allocation failed");
    }
    if (vram_select_markers(surface_bytes, cfg.markers, markers) != 0) {
        free(markers);
        release_regions(surface, surface_bytes, surface_offset, cmd, cmd_bytes,
                        cmd_offset);
        gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
        return probe_result(-1, "marker selection failed");
    }

    pattern_fill(PATTERN_PRNG, surface, surface_bytes, cfg.seed);

    /* Reset every marker to the complement of its sentinel so a no-op GPU is
     * unmistakably a marker failure rather than a coincidental pattern match. */
    for (i = 0; i < cfg.markers; i++) {
        uint64_t sent = vram_sentinel(cfg.seed, (uint32_t)i);
        volatile uint64_t *slot =
            (volatile uint64_t *)((unsigned char *)surface + markers[i].offset);
        *slot = ~sent;
    }

    /* 6. Build the whole command stream once (it is only ever read by the GPU,
     * never overwritten between submissions). */
    cmd_buf = (uint32_t *)cmd;
    for (i = 0; i < cfg.markers; i++) {
        uintptr_t addr =
            (uintptr_t)((unsigned char *)surface + markers[i].offset);
        uint64_t sent = vram_sentinel(cfg.seed, (uint32_t)i);
        uint32_t *w = cmd_buf + i * WORDS_PER_MARKER;

        w[0] = 0xc0033700u; /* WRITE_DATA, low half */
        w[1] = (5u << 8) | (1u << 20); /* memory dest + write confirm */
        w[2] = (uint32_t)addr;
        w[3] = (uint32_t)(addr >> 32);
        w[4] = (uint32_t)sent;
        w[5] = 0xc0033700u; /* WRITE_DATA, high half */
        w[6] = (5u << 8) | (1u << 20);
        w[7] = (uint32_t)(addr + 4u);
        w[8] = (uint32_t)((addr + 4u) >> 32);
        w[9] = (uint32_t)(sent >> 32);
        w[10] = 0xc0011000u; /* NOP */
        w[11] = 0;
    }

    /* Flush the CPU's writes (pattern + marker resets + command words) out to
     * memory before the GPU runs. */
    cache_flush(surface, surface_bytes);
    cache_flush(cmd, cmd_words * sizeof(uint32_t));

    /* 7. Submit the markers, one packet pair per call by default. Each call is
     * surrounded by the phase watchdog and two records per driver call: the
     * pending line is on disk before the submit, the submit rc after it
     * returns, then the suspend rc, so a stall leaves the culprit (and the last
     * submission that did return) in the log. The suspend point is called
     * immediately after every accepted submit (issue #29); without it only the
     * first batch executes. The single submit deadline covers both calls,
     * because the suspend point is part of the same submission step. */
    batches = (cfg.markers + cfg.batch - 1u) / cfg.batch;
    {
        struct timespec submit_t0;
        uint64_t last_tick_us = 0;

        clock_gettime(CLOCK_MONOTONIC, &submit_t0);

        for (i = 0; i < batches; i++) {
            size_t first = i * cfg.batch;
            size_t n = cfg.markers - first;
            gpu_submission desc;
            int rc;
            int suspend_rc = 0;

            if (n > cfg.batch) {
                n = cfg.batch;
            }

            if (gpu_watchdog_arm_phase(submit_timeout_ms, "submit") != 0) {
                if (!watchdog_logged) {
                    probe_record("watchdog=arm-failed phase=submit");
                    watchdog_logged = 1;
                }
            } else if (!watchdog_logged) {
                probe_record("watchdog=armed phase=submit timeout_ms=%u",
                             submit_timeout_ms);
                watchdog_logged = 1;
            }

            desc.words = cmd_buf + first * WORDS_PER_MARKER;
            desc.count = (uint32_t)(n * WORDS_PER_MARKER);
            desc.flag = 0;
            desc.pad[0] = 0;
            desc.pad[1] = 0;
            desc.pad[2] = 0;

            probe_record("submit i=%lu batch=%lu rc=pending",
                         (unsigned long)i, (unsigned long)n);
            rc = gpu_submit_then_suspend(&ep, &desc, &suspend_rc);
            gpu_watchdog_disarm();
            probe_record("submit i=%lu batch=%lu rc=0x%08x",
                         (unsigned long)i, (unsigned long)n, (unsigned)rc);
            if (rc != 0) {
                submit_errors++;
            } else {
                probe_record("suspend i=%lu batch=%lu rc=0x%08x",
                             (unsigned long)i, (unsigned long)n,
                             (unsigned)suspend_rc);
            }
            submits_done++;

            {
                struct timespec now;
                uint64_t spent_us;

                clock_gettime(CLOCK_MONOTONIC, &now);
                spent_us = elapsed_us(&submit_t0, &now);
                if (spent_us >= last_tick_us + 1000000ULL) {
                    probe_record("tick submits=%u elapsed_s=%lu", submits_done,
                                 (unsigned long)(spent_us / 1000000ULL));
                    last_tick_us = spent_us;
                }
            }
        }

        /* Every iteration disarmed after its own call returned; this makes the
         * post-loop state explicit and covers the unexpected empty loop. */
        gpu_watchdog_disarm();
    }

    /* 8. Fence on the last marker: the ring executes submissions in order, so
     * once the last sentinel is visible every earlier write is complete. */
    {
        size_t fence_off = markers[cfg.markers - 1u].offset;
        uint64_t fence_sent = vram_sentinel(cfg.seed, cfg.markers - 1u);
        volatile uint64_t *fence =
            (volatile uint64_t *)((unsigned char *)surface + fence_off);

        if (!wait_for_value(fence, fence_sent, cfg.fence_timeout_ms,
                            &fence_us)) {
            timed_out = 1;
        }
    }
    probe_record("fence=%s elapsed_us=%llu", timed_out ? "timeout" : "ok",
                 (unsigned long long)fence_us);

    /* 9. Verify everything: markers must hold sentinels, non-markers the CPU
     * pattern. */
    vram_verify(surface, surface_bytes, markers, cfg.markers, PATTERN_PRNG,
                cfg.seed, &ver);

    /* 10. Report. */
    probe_record("markers=%lu size_mib=%lu submit=%lu fence_us=%llu "
                 "markers_ok=%lu stray_writes=%lu",
                 (unsigned long)cfg.markers, (unsigned long)used_mib,
                 (unsigned long)batches, (unsigned long long)fence_us,
                 (unsigned long)ver.markers_ok,
                 (unsigned long)ver.stray_writes);

    for (i = 0; i < ver.bad_count; i++) {
        probe_record("bad offset=0x%lx expected=0x%lx got=0x%lx kind=%s",
                     (unsigned long)ver.bad[i].offset,
                     (unsigned long)ver.bad[i].expected,
                     (unsigned long)ver.bad[i].got,
                     ver.bad[i].is_marker ? "marker" : "stray");
    }

    for (i = 0; i < VRAM_HISTOGRAM_BUCKETS; i++) {
        size_t lo = (size_t)(((uint64_t)surface_bytes * i) /
                             VRAM_HISTOGRAM_BUCKETS);
        size_t hi = (size_t)(((uint64_t)surface_bytes * (i + 1u)) /
                             VRAM_HISTOGRAM_BUCKETS);

        probe_record("stray_hist bucket=%lu offset=0x%lx-0x%lx count=%lu",
                     (unsigned long)i, (unsigned long)lo, (unsigned long)hi,
                     (unsigned long)ver.histogram[i]);
    }

    total_errors = ver.total_bad + (size_t)submit_errors +
                   (timed_out ? 1u : 0u);

    free(markers);

    /* Only release the mappings when the GPU is known idle: a fence timeout
     * means a submission may still be in flight (docs/07-agc-spike.md §6). On
     * timeout the process returns and lets the kernel reclaim the regions. */
    if (!timed_out) {
        release_regions(surface, surface_bytes, surface_offset, cmd, cmd_bytes,
                        cmd_offset);
    }

    /* Tear AGC down and clear the marker only when the GPU is known idle. On a
     * fence timeout the stack may be wedged (the submission may still be in
     * flight), so skip the teardown and leave the marker for the next run to
     * refuse on until the console is rebooted. */
    if (!timed_out) {
        gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
    } else {
        probe_record("gpu-busy=kept reason=fence-timeout");
    }

    {
        int failed = total_errors > (size_t)INT_MAX ? INT_MAX
                                                    : (int)total_errors;
        return probe_result(failed, NULL);
    }
}
