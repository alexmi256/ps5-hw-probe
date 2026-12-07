/*
 * vram-pattern — exercise GDDR6 from the GPU side, on the proven compute path.
 *
 * The console faults with GPU page faults in both directions
 * (docs/01-evidence.md), so the question is the GPU's view of memory and its
 * address translation. Earlier versions drove TYPE3 WRITE_DATA packets, but one
 * packet writes four bytes, so filling a real region needed hundreds of packets
 * in one submission — and that submission never executes. A compute shader
 * dispatched from a payload is proven to work on this console (castation's
 * gpu-triangle.elf: 65536 verified pixels), so this payload uses that path:
 *
 *   1. allocate up to `regions` (1..16) separate `size_mib` regions of direct
 *      memory and map each; a refused region is recorded and the rest continue;
 *   2. CPU-fill the region being dispatched with the complement of the
 *      expected pattern, so a word the GPU does not write is unmistakably a
 *      mismatch;
 *   3. dispatch a 64-thread-per-group compute shader that reads a base address,
 *      a 32-bit pattern seed and a word count from a parameter block and
 *      writes seed + index into every word;
 *   4. submit, suspend, wait on a GPU-written completion marker under a bounded
 *      deadline, then verify the whole region from the CPU;
 *   5. repeat until the run ends: `seconds=0` makes one pass of `dispatches`
 *      submissions (default 1); `seconds>0` keeps dispatching for that many
 *      seconds. The full region is verified every `verify_every` dispatches
 *      (default 1) and always after the last one. Never more than one
 *      submission is in flight.
 *
 * Each dispatch records
 *
 *   dispatch=<n> region=<r> groups=<n> size_mib=<n> submit=<rc> \
 *       suspend=<rc> fence_us=<n> verified=<0|1> mismatches=<n>
 *
 * A verified dispatch that found mismatches is followed by the first eight bad
 * offsets with expected/got and a 16-bucket histogram of the whole region; the
 * final verify always writes one histogram, so a clean run has exactly one.
 * `log_every=N` samples the per-dispatch submit/dispatch records, the final
 * dispatch is always written, and the summary records `sampled=1/N` (issue #53;
 * docs/03-conventions.md, "Log budget"). The CPU prefill is repeated before
 * every dispatch and the pattern seed rotates with the dispatch index
 * (seed + index), so an earlier round's writes cannot satisfy a later one.
 *
 * A soak records `tick elapsed_s=<n> dispatches=<n> bytes=<n> mismatches=<n>`
 * every `tick_s` (default 60) and a final
 *
 *   soak=size_mib=<n> dispatches=<n> bytes=<n> verified_bytes=<n> \
 *       seconds=<n> throughput_mib_s=<n> mismatches=<n>
 *
 * before the verdict, so a hang still leaves a readable tail.
 *
 * The shader (src/compute_fill.s) is assembled at payload build time with
 * llvm-mc-18 / llvm-objcopy-18 — see the Makefile and docs/02-architecture.md,
 * "GPU path". `make check` stays host-only: the host suite exercises the
 * verifier and the config parser, never the shader toolchain.
 *
 * The loader passes no argv, so configuration comes from
 * /data/ps5-hw-probe/vram-pattern.conf (see config.h): optional size_mib,
 * dispatches, seconds, tick_s, verify_every, seed, fence_timeout_ms,
 * init_timeout_ms, teardown_call, log_every and log_mode lines. Defaults stand
 * when the file is absent or a key is missing.
 *
 * Non-destructive: only the direct-memory regions this process allocated are
 * written. The verdict is written by common/probe.c; this file returns from
 * main, never exit()s. On a fence timeout the mappings are deliberately NOT
 * released (a submission may still be in flight; docs/07-agc-spike.md §6).
 *
 * GPU lifecycle safety (issue #24): a busy marker written before sceAgcInit
 * and cleared only after a clean teardown; a driver-call watchdog that
 * _exit(3)s if sceAgcInit or a submit/suspend blocks past its deadline (the
 * one place _exit is allowed, since main is wedged); and an allocation ladder
 * that degrades instead of failing on one size. See common/gpu-lifecycle.c.
 *
 * The submission descriptor, the command-packet layout, the SH-register
 * values and the cache-flush-before-submit idiom follow
 * BrinooTk/castation tooling/probes/gpu_submit.cpp and gpu_memory.cpp
 * (GPL-3.0); the shader is adapted from tooling/probes/compute_fill.s. See
 * NOTICE.md.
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
#include "vram.h"

#define CONFIG_PATH "/data/ps5-hw-probe/vram-pattern.conf"
#define VERSION "0.5.0"

/* 16 KiB alignment, matching gpu-smoke's reference allocation. */
#define ALIGNMENT 0x4000u

/*
 * One small GPU-visible control region holds the shader code, the parameter
 * block, the completion marker and the command buffer, so the pattern surface
 * stays entirely pattern (nothing the verifier must skip).
 */
#define CONTROL_BYTES (64u * 1024u)
#define CODE_OFFSET 0x1000u
#define PARAM_OFFSET 0x2000u
#define MARKER_OFFSET 0x2010u
#define CMD_OFFSET 0x2100u

/* Completion-marker value base; each dispatch adds its 1-based index so a
 * stale marker from the previous round cannot satisfy the next fence. */
#define FENCE_MARKER_BASE 0x43415354u

/* Direct-memory syscalls, imported from libkernel (linked by default).
 * sceKernelAllocateMainDirectMemory is declared in common/gpu-lifecycle.h.
 * The general entry point takes the explicit search range; the stubs export
 * both symbols, and the arity below is the public PS4/PS5 libkernel ABI. */
int sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end,
                                  size_t len, size_t alignment,
                                  int memory_type, int64_t *offset);
size_t sceKernelGetDirectMemorySize(void);
int sceKernelMapDirectMemory(void **address, size_t len, int prot, int flags,
                             int64_t offset, size_t alignment);
int sceKernelMunmap(void *address, size_t len);
int sceKernelReleaseDirectMemory(int64_t offset, size_t len);

/*
 * The shader binary produced by the build's llvm-mc-18 / llvm-objcopy-18 step.
 * `.incbin` is how castation's probes embed compute_fill.bin (gpu_submit.cpp),
 * and the path is relative to the payload directory, which is make's cwd.
 */
__asm__(".pushsection .rodata\n"
        ".global vram_shader_start\n"
        "vram_shader_start:\n"
        ".incbin \"build/compute_fill.bin\"\n"
        ".global vram_shader_end\n"
        "vram_shader_end:\n"
        ".popsection\n");
extern const unsigned char vram_shader_start[];
extern const unsigned char vram_shader_end[];

/* Parameter block the shader loads: base address, pattern seed, word count. */
typedef struct {
    uint64_t base;
    uint32_t seed;
    uint32_t count;
} vram_params;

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
 * Push CPU writes out to a direct-memory mapping so the GPU sees the shader
 * code, parameter block, command words and reset marker. Follows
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
static int wait_for_u32(volatile uint32_t *marker, uint32_t value,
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

/*
 * Append one SET_SH_REG packet (register offset + value) and return the new
 * write position. Register offsets and the packet shape follow castation's
 * gpu_submit.cpp, which took them from Mesa's gfx10 register definitions.
 */
static uint32_t *emit_reg(uint32_t *w, uint32_t reg, uint32_t value)
{
    *w++ = 0xc0017602u; /* TYPE3 SET_SH_REG, one register pair follows */
    *w++ = reg;
    *w++ = value;
    return w;
}

/*
 * Build the command stream for one dispatch: shader setup, the dispatch
 * itself, a CS partial flush, and a WRITE_DATA completion marker. Returns the
 * number of 32-bit words written.
 */
static size_t build_commands(uint32_t *w, uintptr_t code, uintptr_t params,
                             uintptr_t completion, unsigned long groups,
                             uint32_t fence_value)
{
    uint32_t *start = w;

    w = emit_reg(w, 0x204, 0); /* start x */
    w = emit_reg(w, 0x205, 0); /* start y */
    w = emit_reg(w, 0x206, 0); /* start z */
    w = emit_reg(w, 0x207, VRAM_WORDS_PER_GROUP); /* threads x */
    w = emit_reg(w, 0x208, 1); /* threads y */
    w = emit_reg(w, 0x209, 1); /* threads z */
    w = emit_reg(w, 0x20c, (uint32_t)(code >> 8)); /* shader address lo */
    w = emit_reg(w, 0x20d, (uint32_t)(code >> 40)); /* shader address hi */
    w = emit_reg(w, 0x212, 0xc02c0001u); /* 8 VGPRs, wave64, mem ordered */
    /* Two user SGPRs (parameter pointer) and the workgroup x ID in s2. */
    w = emit_reg(w, 0x213, (2u << 1) | (1u << 7));
    w = emit_reg(w, 0x215, 0); /* no artificial wave limit */
    w = emit_reg(w, 0x240, (uint32_t)params); /* user data 0/1: params */
    w = emit_reg(w, 0x241, (uint32_t)(params >> 32));

    *w++ = 0xc0031502u; /* TYPE3 DISPATCH_DIRECT */
    *w++ = (uint32_t)groups;
    *w++ = 1;
    *w++ = 1;
    *w++ = 1;

    *w++ = 0xc0004600u; /* CS_PARTIAL_FLUSH */
    *w++ = 7u | (4u << 8);

    *w++ = 0xc0033700u; /* TYPE3 WRITE_DATA, four following words */
    *w++ = (5u << 8) | (1u << 20); /* memory destination + confirmation */
    *w++ = (uint32_t)completion;
    *w++ = (uint32_t)((uint64_t)completion >> 32);
    *w++ = fence_value;

    return (size_t)(w - start);
}

typedef struct {
    int64_t offset;     /* direct-memory allocation offset */
    void *base;         /* CPU mapping */
    size_t bytes;       /* allocated and mapped bytes */
    size_t used_mib;    /* MiB this region contributes to coverage */
    unsigned alloc_rc;  /* sceKernelAllocateMainDirectMemory result */
    unsigned map_rc;    /* sceKernelMapDirectMemory result */
    unsigned long groups;
    uint64_t mismatches; /* words this region failed, accumulated */
} region_slot;

/*
 * Allocate one GPU-visible region through the configured entry point. `direct`
 * names the general search-range call explicitly; `main` uses the convenience
 * form the payload has always used. They request the same range, but keeping
 * the choice visible is what lets a 48/64 MiB run say which symbol the
 * 32-64 MiB wall was measured on (issue #58).
 */
static int allocate_gpu_region(vram_alloc alloc, size_t bytes, int64_t *offset)
{
    if (alloc == VRAM_ALLOC_MAIN) {
        return sceKernelAllocateMainDirectMemory(bytes, ALIGNMENT, 0x0c,
                                                 offset);
    }
    return sceKernelAllocateDirectMemory(
        0, (int64_t)sceKernelGetDirectMemorySize(), bytes, ALIGNMENT, 0x0c,
        offset);
}

static void release_regions(region_slot *regions, unsigned count)
{
    unsigned i;

    for (i = 0; i < count; i++) {
        if (regions[i].base != NULL) {
            (void)sceKernelMunmap(regions[i].base, regions[i].bytes);
            regions[i].base = NULL;
        }
        if (regions[i].alloc_rc == 0 && regions[i].offset >= 0) {
            (void)sceKernelReleaseDirectMemory(regions[i].offset,
                                               regions[i].bytes);
            regions[i].offset = -1;
        }
    }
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
    region_slot regions[VRAM_MAX_REGIONS];
    unsigned usable[VRAM_MAX_REGIONS];
    unsigned regions_obtained = 0;
    uint64_t covered_mib = 0;
    int64_t control_offset = -1;
    void *control = NULL;
    vram_params *params = NULL;
    uint32_t fill_seed = 0;
    unsigned long groups = 0;
    unsigned completed = 0;
    unsigned submit_errors = 0;
    uint64_t total_mismatches = 0;
    int timed_out = 0;
    int watchdog_logged = 0;
    size_t code_bytes;
    vram_soak_config soak_cfg;
    vram_soak_state soak_state;
    uint64_t run_start_us = 0;
    uint64_t single_pass_submissions = 0;
    struct timespec start_ts;
    unsigned r;

    /* The log mode comes from the config, so the config is read first. A
     * config we cannot read is reported in a normal append-mode log. */
    vram_config_init(&cfg);
    if (vram_config_load(&cfg, CONFIG_PATH, &rejected) != 0) {
        if (probe_open("vram-pattern", VERSION) != 0) {
            return 1;
        }
        probe_record("config=error path=%s", CONFIG_PATH);
        return probe_result(-1, "cannot read %s", CONFIG_PATH);
    }
    if (probe_open_mode("vram-pattern", VERSION, cfg.log_mode) != 0) {
        return 1;
    }
    probe_record("config=allocator=%s size_mib=%lu requested_size_mib=%llu "
                 "regions=%u dispatches=%u seconds=%u tick_s=%u verify_every=%u "
                 "seed=%lu fence_timeout_ms=%u init_timeout_ms=%u "
                 "teardown_call=%u log_every=%u log_mode=%s rejected=%lu",
                 vram_alloc_name(cfg.alloc), (unsigned long)cfg.size_mib,
                 (unsigned long long)cfg.requested_size_mib, cfg.regions,
                 cfg.dispatches, cfg.seconds, cfg.tick_s, cfg.verify_every,
                 (unsigned long)cfg.seed, cfg.fence_timeout_ms,
                 cfg.init_timeout_ms, cfg.teardown_call, cfg.log_every,
                 probe_log_mode_name(cfg.log_mode),
                 (unsigned long)rejected);
    probe_record("requested=%llu effective_mib=%lu regions=%u "
                 "requested_total_mib=%llu",
                 (unsigned long long)cfg.requested_size_mib,
                 (unsigned long)cfg.size_mib, cfg.regions,
                 (unsigned long long)cfg.requested_size_mib * cfg.regions);
    probe_record("allocator=%s direct_memory_size_mib=%llu",
                 vram_alloc_name(cfg.alloc),
                 (unsigned long long)(sceKernelGetDirectMemorySize() /
                                      (1024u * 1024u)));
    if (cfg.requested_size_mib > VRAM_CONFIG_CASTATION_TIMEOUT_MIB) {
        probe_record("warning=size_over_32 requested_mib=%llu "
                     "effective_mib=%lu reference=castation/gpu_memory.cpp "
                     "reference_mib=32 "
                     "note=32MiB-timed-out-on-every-submission "
                     "expected_failure=1",
                     (unsigned long long)cfg.requested_size_mib,
                     (unsigned long)cfg.size_mib);
    }

    fill_seed = vram_fill_seed(cfg.seed);
    probe_record("pattern=seed=0x%08x formula=seed+index rotation=per-dispatch",
                 (unsigned)fill_seed);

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

    /* Without the suspend point only the first submission executes, so a
     * repeated run would "pass" having proven nothing about the rest. SKIP
     * before the busy marker is written and before AGC is initialised. */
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
        /* No graphics context: nothing was initialised, so there is nothing
         * to tear down. This is a SKIP, not a failure of the pattern test. */
        (void)gpu_marker_clear();
        probe_record("gpu-busy=cleared");
        return probe_result(-1, "AGC init refused 0x%08x", (unsigned)init_rc);
    }

    memset(regions, 0, sizeof regions);
    for (r = 0; r < cfg.regions; r++) {
        regions[r].offset = -1;
        regions[r].map_rc = 0xffffffffu;
    }

    /* 3. Allocate and map `regions` separate pattern surfaces. Each region is
     * requested at exactly `size_mib`: the point of the multi-region run is to
     * see whether the 32-64 MiB wall is per allocation or global, so a silent
     * ladder fallback would hide the boundary. A refusal is recorded with its
     * return code and the regions that did succeed are kept. */
    for (r = 0; r < cfg.regions; r++) {
        region_slot *slot = &regions[r];
        const size_t bytes = cfg.size_mib * 1024u * 1024u;
        int alloc_rc;
        int map_rc;

        alloc_rc = allocate_gpu_region(cfg.alloc, bytes, &slot->offset);
        slot->alloc_rc = (unsigned)alloc_rc;
        probe_record("region=%u allocator=%s allocate=0x%08x "
                     "requested_mib=%lu offset=0x%llx",
                     r, vram_alloc_name(cfg.alloc), slot->alloc_rc,
                     (unsigned long)cfg.size_mib,
                     (unsigned long long)slot->offset);
        if (cfg.size_mib > VRAM_CONFIG_CASTATION_TIMEOUT_MIB) {
            if (alloc_rc == 0) {
                probe_record("region=%u allocator=%s wall_mib=32-64 "
                             "result=beaten obtained_mib=%lu",
                             r, vram_alloc_name(cfg.alloc),
                             (unsigned long)cfg.size_mib);
            } else {
                probe_record("region=%u allocator=%s wall_mib=32-64 "
                             "result=refused rc=0x%08x",
                             r, vram_alloc_name(cfg.alloc),
                             (unsigned)alloc_rc);
            }
        }
        if (alloc_rc != 0) {
            continue;
        }
        slot->bytes = bytes;
        slot->used_mib = cfg.size_mib;

        map_rc = sceKernelMapDirectMemory(&slot->base, bytes, 0x33, 0,
                                          slot->offset, ALIGNMENT);
        slot->map_rc = (unsigned)map_rc;
        probe_record("region=%u map=0x%08x address=0x%llx", r, slot->map_rc,
                     (unsigned long long)(uintptr_t)slot->base);
        if (map_rc != 0 || slot->base == NULL) {
            (void)sceKernelReleaseDirectMemory(slot->offset, bytes);
            slot->offset = -1;
            slot->base = NULL;
            continue;
        }

        slot->groups = vram_dispatch_groups(bytes);
        if (slot->groups == 0 || slot->groups > UINT32_MAX) {
            probe_record("region=%u dispatch=refused groups=%lu", r,
                         slot->groups);
            (void)sceKernelMunmap(slot->base, bytes);
            (void)sceKernelReleaseDirectMemory(slot->offset, bytes);
            slot->offset = -1;
            slot->base = NULL;
            continue;
        }

        usable[regions_obtained] = r;
        regions_obtained++;
        covered_mib += (uint64_t)cfg.size_mib;
    }

    if (regions_obtained == 0) {
        vram_summary empty;
        char line[512];

        memset(&empty, 0, sizeof empty);
        empty.regions_requested = cfg.regions;
        empty.size_mib = cfg.size_mib;
        empty.log_every = cfg.log_every;
        if (vram_format_summary(line, sizeof line, &empty) >= 0) {
            probe_record("%s", line);
        }
        gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
        return probe_result(-1, "surface allocation refused at %lu MiB x %u",
                            (unsigned long)cfg.size_mib, cfg.regions);
    }
    groups = regions[usable[0]].groups;

    /* 4. Allocate and map the control region (shader, parameters, marker and
     * command buffer). Kept out of the pattern regions so the whole of each
     * region is pattern and the verifier needs no exclusions. */
    {
        int alloc_rc = allocate_gpu_region(cfg.alloc, CONTROL_BYTES,
                                           &control_offset);

        probe_record("control=allocator=%s allocate=0x%08x offset=0x%llx "
                     "bytes=%lu",
                     vram_alloc_name(cfg.alloc), (unsigned)alloc_rc,
                     (unsigned long long)control_offset,
                     (unsigned long)CONTROL_BYTES);
        if (alloc_rc != 0) {
            release_regions(regions, cfg.regions);
            gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
            return probe_result(-1, "control allocation failed 0x%08x",
                                (unsigned)alloc_rc);
        }
    }
    {
        int map_rc = sceKernelMapDirectMemory(&control, CONTROL_BYTES, 0x33, 0,
                                              control_offset, ALIGNMENT);

        probe_record("control=map=0x%08x address=0x%llx", (unsigned)map_rc,
                     (unsigned long long)(uintptr_t)control);
        if (map_rc != 0 || control == NULL) {
            release_regions(regions, cfg.regions);
            (void)sceKernelReleaseDirectMemory(control_offset, CONTROL_BYTES);
            gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
            return probe_result(-1, "control map failed 0x%08x",
                                (unsigned)(map_rc != 0 ? map_rc : -1));
        }
    }

    /* 5. Copy the embedded shader into the control region. One word per
     * 64-thread group, so the dispatch covers a whole region. */
    code_bytes = (size_t)(vram_shader_end - vram_shader_start);
    probe_record("shader=bytes=%lu builder=llvm-mc-18",
                 (unsigned long)code_bytes);
    if (code_bytes == 0 || code_bytes > PARAM_OFFSET - CODE_OFFSET) {
        release_regions(regions, cfg.regions);
        (void)sceKernelMunmap(control, CONTROL_BYTES);
        (void)sceKernelReleaseDirectMemory(control_offset, CONTROL_BYTES);
        gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
        return probe_result(-1, "shader binary missing or too large");
    }
    memcpy((unsigned char *)control + CODE_OFFSET, vram_shader_start,
           code_bytes);

    params = (vram_params *)((unsigned char *)control + PARAM_OFFSET);
    probe_record("dispatch_plan regions=%u groups=%lu words_per_region=%u "
                 "threads_per_group=%u seconds=%u tick_s=%u verify_every=%u "
                 "log_every=%u",
                 regions_obtained, groups,
                 (unsigned)(regions[usable[0]].bytes / sizeof(uint32_t)),
                 (unsigned)VRAM_WORDS_PER_GROUP, cfg.seconds, cfg.tick_s,
                 cfg.verify_every, cfg.log_every);

    soak_cfg.seconds = cfg.seconds;
    soak_cfg.regions = regions_obtained;
    soak_cfg.dispatches = cfg.dispatches;
    soak_cfg.tick_s = cfg.tick_s;
    soak_cfg.verify_every = cfg.verify_every;
    single_pass_submissions = (uint64_t)(cfg.dispatches != 0 ? cfg.dispatches : 1u) *
                              (uint64_t)regions_obtained;
    clock_gettime(CLOCK_MONOTONIC, &start_ts);
    run_start_us = (uint64_t)start_ts.tv_sec * 1000000ULL +
                   (uint64_t)start_ts.tv_nsec / 1000ULL;
    vram_soak_init(&soak_state, &soak_cfg, run_start_us);

    /* 6. Dispatch until the run ends: submit -> suspend -> bounded fence, then
     * a CPU verify of the region just written when one is due. Submissions
     * rotate through the usable regions, so a round covers every region once.
     * The suspend point is called immediately after every accepted submit by
     * gpu_submit_then_suspend; without it only the first submission executes.
     * The pattern seed rotates with the dispatch index, and the CPU prefill is
     * rewritten, so a value left behind by an earlier dispatch cannot satisfy
     * this one. */
    for (;;) {
        const uint64_t dispatch_index = soak_state.dispatches;
        const unsigned region_index = usable[dispatch_index % regions_obtained];
        region_slot *slot = &regions[region_index];
        const unsigned d = (unsigned)(dispatch_index + 1u);
        const uint32_t dispatch_seed =
            vram_dispatch_seed(cfg.seed, dispatch_index);
        const uint32_t fence_value = FENCE_MARKER_BASE + d;
        volatile uint32_t *completion =
            (volatile uint32_t *)((unsigned char *)control + MARKER_OFFSET);
        vram_verify_result ver;
        gpu_submission desc;
        uint32_t *cmd = (uint32_t *)((unsigned char *)control + CMD_OFFSET);
        size_t cmd_words;
        int rc;
        int suspend_rc = 0;
        int fenced = 0;
        uint64_t fence_us = 0;
        int done;
        int verify;
        size_t verify_mismatches = 0;
        uint64_t loop_start_us;
        int predicted_last;
        int log_iteration;
        struct timespec loop_ts;

        /* The submit record is written before the driver call, so the last
         * dispatch is predicted here. The aggregated dispatch line below is
         * always logged when `done` is set, so the final iteration can never
         * be sampled away even if the deadline is crossed during the call. */
        clock_gettime(CLOCK_MONOTONIC, &loop_ts);
        loop_start_us = (uint64_t)loop_ts.tv_sec * 1000000ULL +
                        (uint64_t)loop_ts.tv_nsec / 1000ULL;
        if (cfg.seconds == 0) {
            predicted_last = dispatch_index + 1u >= single_pass_submissions;
        } else {
            predicted_last =
                dispatch_index != 0u && loop_start_us >= soak_state.deadline_us;
        }
        log_iteration =
            probe_log_iteration(dispatch_index, cfg.log_every, predicted_last);

        vram_prefill(slot->base, slot->bytes, dispatch_seed);
        params->base = (uint64_t)(uintptr_t)slot->base;
        params->seed = dispatch_seed;
        params->count = (uint32_t)(slot->bytes / sizeof(uint32_t));
        *completion = ~fence_value;

        cmd_words = build_commands(cmd, (uintptr_t)((unsigned char *)control +
                                                   CODE_OFFSET),
                                   (uintptr_t)((unsigned char *)control +
                                               PARAM_OFFSET),
                                   (uintptr_t)completion, slot->groups,
                                   fence_value);

        cache_flush(control, CONTROL_BYTES);
        cache_flush(slot->base, slot->bytes);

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

        desc.words = cmd;
        desc.count = (uint32_t)cmd_words;
        desc.flag = 0;
        desc.pad[0] = 0;
        desc.pad[1] = 0;
        desc.pad[2] = 0;

        if (log_iteration) {
            probe_record("submit dispatch=%u region=%u rc=pending", d,
                         region_index);
        }
        rc = gpu_submit_then_suspend(&ep, &desc, &suspend_rc);
        gpu_watchdog_disarm();
        if (rc != 0) {
            submit_errors++;
        } else {
            fenced = wait_for_u32(completion, fence_value,
                                  cfg.fence_timeout_ms, &fence_us);
            if (fenced) {
                completed++;
            } else {
                timed_out = 1;
            }
        }
        vram_soak_note_dispatch(&soak_state, slot->bytes);

        {
            struct timespec now_ts;
            uint64_t now_us;

            clock_gettime(CLOCK_MONOTONIC, &now_ts);
            now_us = (uint64_t)now_ts.tv_sec * 1000000ULL +
                     (uint64_t)now_ts.tv_nsec / 1000ULL;
            done = vram_soak_done(&soak_state, &soak_cfg, now_us);
            if (rc != 0 || !fenced) {
                done = 1; /* never submit again over unknown state */
            }
            verify = vram_soak_verify_due(&soak_state, &soak_cfg, done);
        }

        if (verify) {
            size_t b;

            vram_verify_fill(slot->base, slot->bytes, dispatch_seed, &ver);
            verify_mismatches = ver.mismatches;
            slot->mismatches += (uint64_t)ver.mismatches;
            total_mismatches += (uint64_t)ver.mismatches;
            vram_soak_note_verify(&soak_state, slot->bytes,
                                  (uint64_t)ver.mismatches);

            for (b = 0; b < ver.bad_count; b++) {
                probe_record("bad dispatch=%u region=%u offset=0x%lx "
                             "expected=0x%08x got=0x%08x",
                             d, region_index,
                             (unsigned long)ver.bad[b].offset,
                             (unsigned)ver.bad[b].expected,
                             (unsigned)ver.bad[b].got);
            }
            if (probe_log_histogram(1, verify_mismatches, done)) {
                for (b = 0; b < VRAM_HISTOGRAM_BUCKETS; b++) {
                    size_t lo =
                        (size_t)(((uint64_t)slot->bytes * b) /
                                 VRAM_HISTOGRAM_BUCKETS);
                    size_t hi =
                        (size_t)(((uint64_t)slot->bytes * (b + 1u)) /
                                 VRAM_HISTOGRAM_BUCKETS);

                    probe_record("histogram dispatch=%u region=%u bucket=%lu "
                                 "offset=0x%lx-0x%lx count=%lu",
                                 d, region_index, (unsigned long)b,
                                 (unsigned long)lo, (unsigned long)hi,
                                 (unsigned long)ver.histogram[b]);
                }
            }
        }

        if (probe_log_iteration(dispatch_index, cfg.log_every, done)) {
            probe_record("dispatch=%u region=%u groups=%lu size_mib=%lu "
                         "submit=0x%08x suspend=0x%08x fence_us=%llu "
                         "verified=%d mismatches=%lu",
                         d, region_index, slot->groups,
                         (unsigned long)slot->used_mib, (unsigned)rc,
                         (unsigned)suspend_rc, (unsigned long long)fence_us,
                         verify, (unsigned long)verify_mismatches);
        }

        {
            struct timespec now_ts;
            uint64_t now_us;
            uint64_t tick_elapsed_us;

            clock_gettime(CLOCK_MONOTONIC, &now_ts);
            now_us = (uint64_t)now_ts.tv_sec * 1000000ULL +
                     (uint64_t)now_ts.tv_nsec / 1000ULL;
            while (vram_soak_tick_due(&soak_state, now_us,
                                      &tick_elapsed_us)) {
                probe_record("tick elapsed_s=%lu dispatches=%llu bytes=%llu "
                             "mismatches=%llu",
                             (unsigned long)(tick_elapsed_us / 1000000ULL),
                             (unsigned long long)soak_state.dispatches,
                             (unsigned long long)soak_state.bytes,
                             (unsigned long long)soak_state.mismatches);
            }
        }

        if (done) {
            break;
        }
    }

    /* Per-region records first (refusals included), then the aggregate with
     * its coverage. A region that never mapped still names its return code. */
    for (r = 0; r < cfg.regions; r++) {
        char line[256];
        uint64_t obtained = regions[r].base != NULL ? regions[r].used_mib : 0;

        if (vram_format_region(line, sizeof line, r, regions[r].alloc_rc,
                               regions[r].map_rc, obtained,
                               regions[r].mismatches) >= 0) {
            probe_record("%s", line);
        }
    }
    {
        vram_summary summary;
        char line[512];

        memset(&summary, 0, sizeof summary);
        summary.regions_requested = cfg.regions;
        summary.regions_obtained = regions_obtained;
        summary.covered_mib = covered_mib;
        summary.dispatches = soak_state.dispatches;
        summary.completed = completed;
        summary.size_mib = cfg.size_mib;
        summary.groups = groups;
        summary.mismatches = total_mismatches;
        summary.submit_errors = submit_errors;
        summary.fence_timeout = timed_out;
        summary.log_every = cfg.log_every;

        if (vram_format_summary(line, sizeof line, &summary) >= 0) {
            probe_record("%s", line);
        }
    }

    /* Only release the mappings when the GPU is known idle: a fence timeout
     * means a submission may still be in flight (docs/07-agc-spike.md §6). On
     * timeout the process returns and lets the kernel reclaim the regions. */
    if (!timed_out) {
        release_regions(regions, cfg.regions);
        (void)sceKernelMunmap(control, CONTROL_BYTES);
        (void)sceKernelReleaseDirectMemory(control_offset, CONTROL_BYTES);
        gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
    } else {
        probe_record("gpu-busy=kept reason=fence-timeout");
    }

    {
        struct timespec now_ts;
        uint64_t now_us;
        unsigned long elapsed_s;
        unsigned long mib_s;
        uint64_t errors64;

        clock_gettime(CLOCK_MONOTONIC, &now_ts);
        now_us = (uint64_t)now_ts.tv_sec * 1000000ULL +
                 (uint64_t)now_ts.tv_nsec / 1000ULL;
        elapsed_s = now_us > run_start_us
                        ? (unsigned long)((now_us - run_start_us) / 1000000ULL)
                        : 0ul;
        mib_s = vram_soak_throughput_mib_s(&soak_state, now_us);

        probe_record("soak=size_mib=%lu regions=%u dispatches=%llu bytes=%llu "
                     "verified_bytes=%llu seconds=%lu throughput_mib_s=%lu "
                     "mismatches=%llu coverage_mib=%llu",
                     (unsigned long)cfg.size_mib, regions_obtained,
                     (unsigned long long)soak_state.dispatches,
                     (unsigned long long)soak_state.bytes,
                     (unsigned long long)soak_state.verified_bytes, elapsed_s,
                     mib_s,
                     (unsigned long long)soak_state.mismatches,
                     (unsigned long long)covered_mib);

        errors64 = total_mismatches + (uint64_t)submit_errors +
                   (timed_out ? 1u : 0u);
        {
            int failed = errors64 > (uint64_t)INT_MAX ? INT_MAX : (int)errors64;

            return probe_result(failed, NULL);
        }
    }
}
