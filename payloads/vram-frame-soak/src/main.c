/*
 * vram-frame-soak — the proven vram-pattern compute dispatch, driven by a
 * VideoOut frame loop.
 *
 * The crash evidence is a game crash within seconds to minutes, while the
 * compute-only VRAM tests stay clean for ten minutes. The remaining difference
 * in context is that a title owns a VideoOut swapchain, presents a frame every
 * vblank, and submits work in a frame cadence. This payload puts the proven
 * compute dispatch into exactly that cadence:
 *
 *   1. open VideoOut, allocate and register a double-buffered 1920x1080 frame
 *      region;
 *   2. allocate `size_mib` (1..32 MiB) of direct memory for the pattern, map it,
 *      but every dispatch writes it through the same compute shader vram-pattern
 *      uses;
 *   3. per frame: CPU-prefill the region with the complement of the expected
 *      pattern, dispatch, suspend, wait on a bounded completion marker, flip,
 *      and wait for the vblank under a deadline;
 *   4. verify the whole pattern region on the CPU every `verify_every` frames
 *      and always after the last one, reporting bad offsets and a histogram;
 *   5. stop when `seconds` elapses, or when `frames` frames have run, whichever
 *      comes first. `frames=0` is unlimited within `seconds`, `seconds=0` is
 *      unlimited within `frames`, and both zero is one frame — never an
 *      unbounded run.
 *
 * Records:
 *
 *   frame=<n> submit=<rc> suspend=<rc> fence_us=<n> flip=<rc> mismatches=<n>
 *   tick elapsed_s=<n> frames=<n> bytes=<n> mismatches=<n> fps=<n>
 *   frame_soak=frames=<n> bytes=<n> verified_bytes=<n> seconds=<n> fps=<n>
 *              mismatches=<n>
 *
 * VideoOut is not optional. If the open or registration fails the run says
 * `RESULT: SKIP videout open=<rc>` or `RESULT: SKIP videout register=<rc>` and
 * does not fall back to the non-presenting path: presenting frames is the whole
 * point of this payload.
 *
 * The VideoOut call order and parameter types are copied from castation:
 *
 *   - open, close, flip and vblank wait: tooling/probes/gpu_probe_present.hpp
 *     `show_triangle()` (compiled into gpu-triangle.elf by
 *     tooling/probes/gpu_submit.cpp with -DGPU_TRIANGLE);
 *   - the 2 x 16 MiB direct-memory frame allocation, 0x200000 alignment, type 3
 *     mapping and the `SubmitFlip` + `WaitVblank` cadence:
 *     tooling/probes/gpu_probe_present.hpp and src/demo_renderer.cpp;
 *   - attribute/flip-rate/register argument shape:
 *     tooling/probes/gpu_present.cpp and gpu_probe_present.hpp.
 *
 * The shader, command stream, fence idiom and verifier are vram-pattern's
 * (`payloads/vram-pattern/src`), reused rather than re-invented. The shader is
 * still assembled by the payload Makefile with llvm-mc-18 / llvm-objcopy-18,
 * exactly as castation's tools/build-gpu-probe.sh does. See NOTICE.md.
 *
 * GPU lifecycle safety (issue #24): the busy marker is written before AGC is
 * initialised and cleared only after a clean teardown; the driver-call watchdog
 * covers init, submit/suspend and the flip plus vblank wait; a timeout leaves
 * the marker set. The mappings are deliberately not released after a fence
 * timeout because a submission may still be in flight.
 *
 * Non-destructive: only the direct-memory regions this process allocated and
 * the frame buffer it registered are written. The verdict is written by
 * common/probe.c; this file returns from main, never exit()s.
 */
#define _POSIX_C_SOURCE 200809L

#include <dlfcn.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "../../../common/gpu-lifecycle.h"
#include "../../../common/gpu.h"
#include "../../../common/probe.h"
#include "../../vram-pattern/src/vram.h"
#include "config.h"
#include "frame.h"

#define CONFIG_PATH "/data/ps5-hw-probe/vram-frame-soak.conf"
#define VERSION "0.1.0"

/* 16 KiB alignment, matching vram-pattern's pattern and control allocations. */
#define ALIGNMENT 0x4000u

/*
 * One small GPU-visible control region holds the shader code, the parameter
 * block, the completion marker and the command buffer, so the pattern surface
 * stays entirely pattern.
 */
#define CONTROL_BYTES (64u * 1024u)
#define CODE_OFFSET 0x1000u
#define PARAM_OFFSET 0x2000u
#define MARKER_OFFSET 0x2010u
#define CMD_OFFSET 0x2100u

/* Completion-marker value base; each frame adds its 1-based index so a stale
 * marker from the previous frame cannot satisfy the next fence. */
#define FENCE_MARKER_BASE 0x43415354u

/*
 * VideoOut frame region. The 1920x1080 frame is 0x1000000 bytes per buffer in
 * castation's probes, and the allocation is 2 x 0x1000000 bytes, 0x200000
 * aligned, memory type 3 (gpu_probe_present.hpp; demo_renderer.cpp:66-78).
 */
#define FRAME_WIDTH 1920u
#define FRAME_HEIGHT 1080u
#define FRAME_BYTES 0x1000000u
#define FRAME_BUFFERS 2u
/* Fallback upper bound for the direct-memory search when the platform call
 * reports 0 (see the frame-pool comment below). 8 GiB comfortably covers
 * the frame buffers a payload may register. */
#define FRAME_POOL_FALLBACK_BYTES (8LL * 1024 * 1024 * 1024)
#define FRAME_ALIGNMENT 0x200000u
#define FRAME_MEMORY_TYPE 3

/* Direct-memory syscalls, imported from libkernel (linked by default).
 * sceKernelAllocateMainDirectMemory is declared in common/gpu-lifecycle.h. */
int sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end,
                                  size_t len, size_t alignment, int memory_type,
                                  int64_t *physical);
int64_t sceKernelGetDirectMemorySize(void);
int sceKernelMapDirectMemory(void **address, size_t len, int prot, int flags,
                             int64_t offset, size_t alignment);
int sceKernelMunmap(void *address, size_t len);
int sceKernelReleaseDirectMemory(int64_t offset, size_t len);

/*
 * VideoOut entry points. These are deliberately the same declarations, in the
 * same order, as castation's gpu_probe_present.hpp, gpu_present.cpp and
 * demo_renderer.cpp; libSceVideoOut is linked by the Makefile.
 */
typedef struct {
    void *data;
    void *metadata;
    void *r0;
    void *r1;
} videout_buffer;

typedef struct {
    uint8_t bytes[80];
} videout_attribute;

int sceVideoOutOpen(int user_id, int bus_type, int index, const void *param);
void sceVideoOutSetBufferAttribute2(void *attribute, uint64_t format,
                                    uint32_t aspect, uint32_t width,
                                    uint32_t height, uint64_t pitch,
                                    uint32_t option, uint64_t reserved);
int sceVideoOutSetFlipRate(int handle, int rate);
int sceVideoOutRegisterBuffers2(int handle, int set_index, int start_index,
                                void *buffers, int buffer_count, void *attribute,
                                int option, void *reserved);
int sceVideoOutSubmitFlip(int handle, int buffer_index, uint32_t flip_mode,
                          int64_t flip_arg);
int sceVideoOutWaitVblank(int handle);
int sceVideoOutClose(int handle);

/*
 * The shader binary produced by the build's llvm-mc-18 / llvm-objcopy-18 step.
 * `.incbin` is how castation's probes embed compute_fill.bin, and the path is
 * relative to the payload directory, which is make's cwd.
 */
__asm__(".pushsection .rodata\n"
        ".global vram_frame_shader_start\n"
        "vram_frame_shader_start:\n"
        ".incbin \"build/compute_fill.bin\"\n"
        ".global vram_frame_shader_end\n"
        "vram_frame_shader_end:\n"
        ".popsection\n");
extern const unsigned char vram_frame_shader_start[];
extern const unsigned char vram_frame_shader_end[];

/* Parameter block the shader loads: base address, pattern seed, word count. */
typedef struct {
    uint64_t base;
    uint32_t seed;
    uint32_t count;
} vram_params;

static uint64_t now_us(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;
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
 * Push CPU writes out to a direct-memory mapping so the GPU sees the shader
 * code, parameter block, command words, reset marker and frame contents.
 * Follows BrinooTk/castation tooling/probes/gpu_submit.cpp:115-117.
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

int main(void)
{
    vram_frame_config cfg;
    vram_frame_schedule sched;
    vram_frame_state state;
    size_t rejected = 0;
    void *agc = NULL;
    void *driver = NULL;
    gpu_entry_points ep;
    const char *skip;
    uint64_t agc_state = 0;
    int init_rc;
    int64_t surface_offset = -1;
    int64_t control_offset = -1;
    void *surface = NULL;
    void *control = NULL;
    size_t surface_bytes = 0;
    size_t used_mib = 0;
    vram_params *params = NULL;
    uint32_t fill_seed = 0;
    unsigned long groups = 0;
    size_t code_bytes;
    int video = -1;
    int64_t frame_offset = -1;
    void *frame = NULL;
    size_t frame_bytes = 0;
    unsigned buffer_index = 0;
    unsigned submit_errors = 0;
    unsigned flip_errors = 0;
    unsigned completed = 0;
    int timed_out = 0;
    int submit_watchdog_logged = 0;
    int flip_watchdog_logged = 0;
    int surface_allocated = 0;
    int surface_mapped = 0;
    int control_allocated = 0;
    int control_mapped = 0;
    int frame_allocated = 0;
    int frame_mapped = 0;
    int result_failed = -1;
    char skip_reason[160];
    uint64_t run_start_us;

    skip_reason[0] = '\0';

    /* The log mode comes from the config, so the config is read first. A
     * config we cannot read is reported in a normal append-mode log. */
    vram_frame_config_init(&cfg);
    if (vram_frame_config_load(&cfg, CONFIG_PATH, &rejected) != 0) {
        if (probe_open("vram-frame-soak", VERSION) != 0) {
            return 1;
        }
        probe_record("config=error path=%s", CONFIG_PATH);
        return probe_result(-1, "cannot read %s", CONFIG_PATH);
    }
    if (probe_open_mode("vram-frame-soak", VERSION, cfg.log_mode) != 0) {
        return 1;
    }
    probe_record("config=size_mib=%lu requested_size_mib=%llu seconds=%u "
                 "tick_s=%u frames=%llu verify_every=%u flip_timeout_s=%u "
                 "seed=%lu fence_timeout_ms=%u init_timeout_ms=%u "
                 "teardown_call=%u log_mode=%s rejected=%lu",
                 (unsigned long)cfg.size_mib,
                 (unsigned long long)cfg.requested_size_mib, cfg.seconds,
                 cfg.tick_s, (unsigned long long)cfg.frames, cfg.verify_every,
                 cfg.flip_timeout_s, (unsigned long)cfg.seed,
                 cfg.fence_timeout_ms, cfg.init_timeout_ms, cfg.teardown_call,
                 probe_log_mode_name(cfg.log_mode), (unsigned long)rejected);
    probe_record("requested=%llu effective_mib=%lu",
                 (unsigned long long)cfg.requested_size_mib,
                 (unsigned long)cfg.size_mib);

    fill_seed = vram_fill_seed(cfg.seed);
    probe_record("pattern=seed=0x%08x formula=seed+index rotation=per-frame",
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
     * basename with RTLD_LAZY, never by absolute path with RTLD_NOW. */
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

    if (gpu_resolve_entry_points(agc, driver, &ep) != 0) {
        return probe_result(-1, "AGC entry points unavailable");
    }

    /* Without the suspend point only the first submission executes, so a
     * repeated frame loop would "pass" having proven nothing after frame 1. */
    skip = gpu_skip_reason(&ep);
    if (skip != NULL) {
        return probe_result(-1, "%s", skip);
    }

    /* 2. Claim the GPU, then initialise AGC under a watchdog. The marker is
     * written before the first AGC call and cleared only after a clean
     * teardown; if this process hangs or wedges, the marker stays. */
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
    init_rc = ep.init(&agc_state, (uint32_t)sizeof agc_state);
    gpu_watchdog_disarm();
    probe_record("agc_init=0x%08x", (unsigned)init_rc);
    if (init_rc != 0) {
        (void)gpu_marker_clear();
        probe_record("gpu-busy=cleared");
        return probe_result(-1, "AGC init refused 0x%08x", (unsigned)init_rc);
    }

    /* 3. Allocate and map the pattern surface. Protection 0x33, type 0x0c.
     * The allocation ladder descends from the requested size, so a refused
     * region degrades instead of failing outright. */
    {
        gpu_alloc alloc;

        if (gpu_alloc_ladder(cfg.size_mib, ALIGNMENT, 0x0c, &alloc) != 0) {
            snprintf(skip_reason, sizeof skip_reason,
                     "surface allocation refused at %lu MiB",
                     (unsigned long)cfg.size_mib);
            goto cleanup;
        }
        surface_offset = alloc.offset;
        surface_bytes = alloc.bytes;
        used_mib = alloc.size_mib;
        surface_allocated = 1;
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
            snprintf(skip_reason, sizeof skip_reason,
                     "surface map failed 0x%08x",
                     (unsigned)(map_rc != 0 ? map_rc : -1));
            goto cleanup;
        }
        surface_mapped = 1;
    }

    /* 4. Allocate and map the control region (shader, parameters, marker and
     * command buffer). Kept out of the surface so the whole surface is
     * pattern and the verifier needs no exclusions. */
    {
        int alloc_rc = sceKernelAllocateMainDirectMemory(
            CONTROL_BYTES, ALIGNMENT, 0x0c, &control_offset);

        probe_record("control=allocate=0x%08x offset=0x%llx bytes=%lu",
                     (unsigned)alloc_rc, (unsigned long long)control_offset,
                     (unsigned long)CONTROL_BYTES);
        if (alloc_rc != 0) {
            snprintf(skip_reason, sizeof skip_reason,
                     "control allocation failed 0x%08x", (unsigned)alloc_rc);
            goto cleanup;
        }
        control_allocated = 1;
    }
    {
        int map_rc = sceKernelMapDirectMemory(&control, CONTROL_BYTES, 0x33, 0,
                                              control_offset, ALIGNMENT);

        probe_record("control=map=0x%08x address=0x%llx", (unsigned)map_rc,
                     (unsigned long long)(uintptr_t)control);
        if (map_rc != 0 || control == NULL) {
            snprintf(skip_reason, sizeof skip_reason,
                     "control map failed 0x%08x",
                     (unsigned)(map_rc != 0 ? map_rc : -1));
            goto cleanup;
        }
        control_mapped = 1;
    }

    /* 5. Copy the embedded shader into the control region and fill the
     * parameter block. One word per 64-thread group, so the dispatch covers
     * exactly surface_bytes / 4 words. */
    code_bytes = (size_t)(vram_frame_shader_end - vram_frame_shader_start);
    probe_record("shader=bytes=%lu builder=llvm-mc-18",
                 (unsigned long)code_bytes);
    if (code_bytes == 0 || code_bytes > PARAM_OFFSET - CODE_OFFSET) {
        snprintf(skip_reason, sizeof skip_reason,
                 "shader binary missing or too large");
        goto cleanup;
    }
    memcpy((unsigned char *)control + CODE_OFFSET, vram_frame_shader_start,
           code_bytes);

    groups = vram_dispatch_groups(surface_bytes);
    if (groups == 0 || groups > UINT32_MAX) {
        snprintf(skip_reason, sizeof skip_reason,
                 "surface size cannot be dispatched");
        goto cleanup;
    }
    params = (vram_params *)((unsigned char *)control + PARAM_OFFSET);
    params->base = (uint64_t)(uintptr_t)surface;
    params->seed = fill_seed;
    params->count = (uint32_t)(surface_bytes / sizeof(uint32_t));
    probe_record("dispatch_plan groups=%lu words=%u threads_per_group=%u "
                 "seconds=%u frames=%llu tick_s=%u verify_every=%u",
                 groups, params->count, (unsigned)VRAM_WORDS_PER_GROUP,
                 cfg.seconds, (unsigned long long)cfg.frames, cfg.tick_s,
                 cfg.verify_every);

    /* 6. VideoOut: open, allocate and register the frame buffers. This is
     * castation's gpu_probe_present.hpp `show_triangle()` sequence and the
     * demo_renderer.cpp allocation parameters. A failure here is a SKIP, not a
     * quiet fall back to the compute-only path. */
    if (gpu_watchdog_arm_phase(cfg.init_timeout_ms, "videout open") != 0) {
        probe_record("watchdog=arm-failed phase=videout-open");
    }
    video = sceVideoOutOpen(0xff, 0, 0, NULL);
    gpu_watchdog_disarm();
    probe_record("videout_open=0x%08x", (unsigned)video);
    if (video < 0) {
        snprintf(skip_reason, sizeof skip_reason, "videout open=0x%08x",
                 (unsigned)video);
        goto cleanup;
    }

    frame_bytes = (size_t)FRAME_BYTES * FRAME_BUFFERS;
    {
        /* Do not pre-judge the pool. castation's gpu_probe_present.hpp passes
         * sceKernelGetDirectMemorySize() straight through as the search bound and
         * lets the allocator decide; on firmware 13.60 that call reports 0 from a
         * payload, so treating it as "no memory" skipped every frame run
         * (issue #45). The allocator result is the authority; a zero or negative
         * report just means "use a generous fixed bound", which is recorded. */
        int64_t pool = sceKernelGetDirectMemorySize();
        int64_t search_end = (pool > 0) ? pool : FRAME_POOL_FALLBACK_BYTES;
        int alloc_rc;

        alloc_rc = sceKernelAllocateDirectMemory(
            0, search_end, frame_bytes, FRAME_ALIGNMENT, FRAME_MEMORY_TYPE,
            &frame_offset);
        probe_record("videout_frame=pool_reported=%lld search_end=0x%llx "
                     "allocate=0x%08x offset=0x%llx bytes=%lu",
                     (long long)pool, (unsigned long long)search_end,
                     (unsigned)alloc_rc, (unsigned long long)frame_offset,
                     (unsigned long)frame_bytes);
        if (alloc_rc != 0) {
            snprintf(skip_reason, sizeof skip_reason,
                     "videout frame allocation failed 0x%08x",
                     (unsigned)alloc_rc);
            goto cleanup;
        }
        frame_allocated = 1;
    }
    {
        int map_rc = sceKernelMapDirectMemory(&frame, frame_bytes, 0x33, 0,
                                              frame_offset, FRAME_ALIGNMENT);

        probe_record("videout_frame=map=0x%08x address=0x%llx",
                     (unsigned)map_rc, (unsigned long long)(uintptr_t)frame);
        if (map_rc != 0 || frame == NULL) {
            snprintf(skip_reason, sizeof skip_reason,
                     "videout frame map failed 0x%08x",
                     (unsigned)(map_rc != 0 ? map_rc : -1));
            goto cleanup;
        }
        frame_mapped = 1;
    }

    /* The frame buffers are ours; make them deterministic (black) and flush
     * them before VideoOut can read them. Nothing else is written. */
    memset(frame, 0, frame_bytes);
    cache_flush(frame, frame_bytes);

    {
        videout_buffer buffers[FRAME_BUFFERS];
        videout_attribute attribute;
        unsigned i;
        int rate_rc;
        int register_rc;

        for (i = 0; i < FRAME_BUFFERS; i++) {
            buffers[i].data = (unsigned char *)frame + (size_t)i * FRAME_BYTES;
            buffers[i].metadata = NULL;
            buffers[i].r0 = NULL;
            buffers[i].r1 = NULL;
        }
        memset(&attribute, 0, sizeof attribute);

        /* Same order as castation's gpu_probe_present.hpp show_triangle():
         * SetBufferAttribute2, SetFlipRate, RegisterBuffers2. */
        sceVideoOutSetBufferAttribute2(&attribute,
                                       UINT64_C(0x8000000022000000), 0,
                                       FRAME_WIDTH, FRAME_HEIGHT, 0, 0, 0);
        rate_rc = sceVideoOutSetFlipRate(video, 0);
        probe_record("videout_flip_rate=0x%08x", (unsigned)rate_rc);

        if (gpu_watchdog_arm_phase(cfg.init_timeout_ms,
                                   "videout register") != 0) {
            probe_record("watchdog=arm-failed phase=videout-register");
        }
        register_rc = sceVideoOutRegisterBuffers2(
            video, 0, 0, buffers, (int)FRAME_BUFFERS, &attribute, 0, NULL);
        gpu_watchdog_disarm();
        probe_record("videout_register=0x%08x", (unsigned)register_rc);
        if (register_rc != 0) {
            snprintf(skip_reason, sizeof skip_reason,
                     "videout register=0x%08x", (unsigned)register_rc);
            goto cleanup;
        }
    }

    /* 7. Frame loop: dispatch -> suspend -> bounded fence -> flip -> vblank.
     * The whole pattern region is verified every verify_every frames and
     * always after the last one. No more than one submission is in flight. */
    sched.seconds = cfg.seconds;
    sched.frames = cfg.frames;
    sched.tick_s = cfg.tick_s;
    sched.verify_every = cfg.verify_every;
    run_start_us = now_us();
    vram_frame_init(&state, &sched, run_start_us);

    for (;;) {
        const uint64_t frame_index = state.frames;
        const uint32_t dispatch_seed =
            vram_dispatch_seed(cfg.seed, frame_index);
        uint32_t fence_value =
            FENCE_MARKER_BASE + (uint32_t)(frame_index + 1u);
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
        int flip_rc = -1; /* -1: not attempted because submit/fence failed */
        int done;
        int verify;
        size_t verify_mismatches = 0;
        uint64_t now;

        vram_prefill(surface, surface_bytes, dispatch_seed);
        params->seed = dispatch_seed;
        *completion = ~fence_value;

        cmd_words = build_commands(cmd, (uintptr_t)((unsigned char *)control +
                                                   CODE_OFFSET),
                                   (uintptr_t)((unsigned char *)control +
                                               PARAM_OFFSET),
                                   (uintptr_t)completion, groups, fence_value);

        cache_flush(control, CONTROL_BYTES);
        cache_flush(surface, surface_bytes);

        if (gpu_watchdog_arm_phase(cfg.init_timeout_ms, "submit") != 0) {
            if (!submit_watchdog_logged) {
                probe_record("watchdog=arm-failed phase=submit");
                submit_watchdog_logged = 1;
            }
        } else if (!submit_watchdog_logged) {
            probe_record("watchdog=armed phase=submit timeout_ms=%u",
                         cfg.init_timeout_ms);
            submit_watchdog_logged = 1;
        }

        desc.words = cmd;
        desc.count = (uint32_t)cmd_words;
        desc.flag = 0;
        desc.pad[0] = 0;
        desc.pad[1] = 0;
        desc.pad[2] = 0;

        probe_record("submit frame=%llu rc=pending",
                     (unsigned long long)(frame_index + 1u));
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
        vram_frame_note_frame(&state, surface_bytes);

        /* A flip is only attempted once the submission has fenced. If the
         * console stops flipping, the watchdog converts the blocking
         * SubmitFlip/WaitVblank into a RESULT line and leaves the busy marker
         * set; "flip stalled" names the stage. */
        if (rc == 0 && fenced) {
            if (gpu_watchdog_arm_phase(cfg.flip_timeout_s * 1000u,
                                       "flip") != 0) {
                if (!flip_watchdog_logged) {
                    probe_record("watchdog=arm-failed phase=flip");
                    flip_watchdog_logged = 1;
                }
                flip_rc = -1;
            } else {
                if (!flip_watchdog_logged) {
                    probe_record("watchdog=armed phase=flip timeout_s=%u",
                                 cfg.flip_timeout_s);
                    flip_watchdog_logged = 1;
                }
                flip_rc = sceVideoOutSubmitFlip(video, (int)buffer_index, 1, 1);
                if (flip_rc == 0) {
                    int wait_rc = sceVideoOutWaitVblank(video);

                    if (wait_rc != 0) {
                        flip_rc = wait_rc;
                    }
                }
                gpu_watchdog_disarm();
            }
            if (flip_rc != 0) {
                flip_errors++;
            }
            buffer_index ^= 1u;
        }

        now = now_us();
        done = vram_frame_done(&state, &sched, now);
        if (rc != 0 || !fenced || flip_rc != 0) {
            done = 1; /* never submit over unknown state */
        }
        verify = vram_frame_verify_due(&state, &sched, done);

        if (verify) {
            size_t i;

            vram_verify_fill(surface, surface_bytes, dispatch_seed, &ver);
            verify_mismatches = ver.mismatches;
            vram_frame_note_verify(&state, surface_bytes,
                                   (uint64_t)ver.mismatches);

            for (i = 0; i < ver.bad_count; i++) {
                probe_record("bad frame=%llu offset=0x%lx expected=0x%08x "
                             "got=0x%08x",
                             (unsigned long long)state.frames,
                             (unsigned long)ver.bad[i].offset,
                             (unsigned)ver.bad[i].expected,
                             (unsigned)ver.bad[i].got);
            }
            for (i = 0; i < VRAM_HISTOGRAM_BUCKETS; i++) {
                size_t lo = (size_t)(((uint64_t)surface_bytes * i) /
                                     VRAM_HISTOGRAM_BUCKETS);
                size_t hi = (size_t)(((uint64_t)surface_bytes * (i + 1u)) /
                                     VRAM_HISTOGRAM_BUCKETS);

                probe_record("histogram frame=%llu bucket=%lu "
                             "offset=0x%lx-0x%lx count=%lu",
                             (unsigned long long)state.frames,
                             (unsigned long)i, (unsigned long)lo,
                             (unsigned long)hi,
                             (unsigned long)ver.histogram[i]);
            }
        }

        probe_record("frame=%llu submit=0x%08x suspend=0x%08x fence_us=%llu "
                     "flip=0x%08x mismatches=%lu",
                     (unsigned long long)state.frames, (unsigned)rc,
                     (unsigned)suspend_rc, (unsigned long long)fence_us,
                     (unsigned)(flip_rc < 0 ? -1 : flip_rc),
                     (unsigned long)verify_mismatches);

        {
            uint64_t tick_now = now_us();
            uint64_t tick_elapsed_us;

            while (vram_frame_tick_due(&state, tick_now, &tick_elapsed_us)) {
                probe_record("tick elapsed_s=%lu frames=%llu bytes=%llu "
                             "mismatches=%llu fps=%lu",
                             (unsigned long)(tick_elapsed_us / 1000000ULL),
                             (unsigned long long)state.frames,
                             (unsigned long long)state.bytes,
                             (unsigned long long)state.mismatches,
                             vram_frame_fps(&state, tick_now));
            }
        }

        if (done) {
            break;
        }
    }

    {
        uint64_t now = now_us();
        unsigned long elapsed_s = now > run_start_us
                                      ? (unsigned long)((now - run_start_us) /
                                                        1000000ULL)
                                      : 0ul;
        uint64_t errors64 = state.mismatches + (uint64_t)submit_errors +
                            (uint64_t)flip_errors +
                            (timed_out ? 1u : 0u);

        probe_record("frame_soak=frames=%llu bytes=%llu verified_bytes=%llu "
                     "seconds=%lu fps=%lu mismatches=%llu",
                     (unsigned long long)state.frames,
                     (unsigned long long)state.bytes,
                     (unsigned long long)state.verified_bytes, elapsed_s,
                     vram_frame_fps(&state, now),
                     (unsigned long long)state.mismatches);
        probe_record("summary frames=%llu completed=%u size_mib=%lu groups=%lu "
                     "mismatches=%llu submit_errors=%u flip_errors=%u "
                     "fence_timeout=%d",
                     (unsigned long long)state.frames, completed,
                     (unsigned long)used_mib, groups,
                     (unsigned long long)state.mismatches, submit_errors,
                     flip_errors, timed_out);

        result_failed = errors64 > (uint64_t)INT_MAX ? INT_MAX
                                                     : (int)errors64;
    }

cleanup:
    /* Only release mappings when the GPU is known idle. A fence timeout means
     * a submission may still be in flight, and a VideoOut flip may still be
     * owned by the display; in both cases keep everything (including the busy
     * marker) for the next boot. */
    if (!timed_out) {
        if (video >= 0) {
            int close_rc = sceVideoOutClose(video);

            probe_record("videout_close=0x%08x", (unsigned)close_rc);
        }
        if (frame_mapped) {
            (void)sceKernelMunmap(frame, frame_bytes);
        }
        if (frame_allocated) {
            (void)sceKernelReleaseDirectMemory(frame_offset, frame_bytes);
        }
        if (surface_mapped) {
            (void)sceKernelMunmap(surface, surface_bytes);
        }
        if (surface_allocated) {
            (void)sceKernelReleaseDirectMemory(surface_offset, surface_bytes);
        }
        if (control_mapped) {
            (void)sceKernelMunmap(control, CONTROL_BYTES);
        }
        if (control_allocated) {
            (void)sceKernelReleaseDirectMemory(control_offset, CONTROL_BYTES);
        }
        gpu_teardown_and_clear(agc, driver, cfg.teardown_call);
    } else {
        probe_record("gpu-busy=kept reason=fence-timeout");
    }

    if (result_failed < 0) {
        return probe_result(-1, "%s",
                            skip_reason[0] != '\0' ? skip_reason
                                                   : "run stopped");
    }
    return probe_result(result_failed, NULL);
}
