/*
 * ram-soak — sustained, random-access memory stress with rolling verification.
 *
 * PS5 system RAM is GDDR6, so a sustained CPU-side write + verify over a large
 * malloc'd region exercises the same silicon the GPU reads for textures and
 * buffers, for a bounded wall-clock time instead of a single pass. The
 * distinction from ram-pattern is duration: this test runs for `seconds` and
 * keeps touching memory the whole time, which is what a crash that appears
 * "after a few minutes" needs.
 *
 * Issue #56 widened the window this test can reach. A single run now allocates
 * up to `segments` (1..8) regions of `segment_mib` (1..4096 MiB) each, cycles
 * the patterns across all of them under one shared deadline, and reports the
 * bytes it actually obtained as `coverage_mib=` / `coverage_pct=`. A segment
 * that cannot be allocated does not abort the run: the segments that did
 * succeed are kept and the loss is recorded. `run_index` * `offset_step_mib`
 * rotates the start of each allocation so successive runs land on different
 * pages; if the rotated request is refused the payload falls back to offset 0
 * and says so.
 *
 * Issue #58 adds `pool=direct|flexible`. `direct` keeps the malloc'd
 * CPU-visible regions above. `flexible` maps `chunk_mib` (default 256, clamp
 * 16..1024) chunks with sceKernelMapFlexibleMemory, up to `segments` chunks,
 * stopping at the first refusal or when `seconds` has elapsed; every mapped
 * chunk is released with sceKernelReleaseFlexibleMemory on every exit path.
 * The two pools are never mixed in one run, so a result names one allocator.
 *
 * The loader passes no argv, so configuration comes from
 * /data/ps5-hw-probe/ram-soak.conf (see config.h): optional pool, chunk_mib,
 * segments, segment_mib, offset_step_mib, run_index, seconds, mode, tick_s and
 * seed lines. Defaults stand when the file is absent or a key is missing.
 * mode=all cycles the four patterns and records a pass=<n> line as each full
 * pass completes, so a multi-hour run can be read at a glance.
 *
 * Non-destructive: only the buffers this process allocated are written. The
 * verdict is written by common/probe.c; this file returns from main, never
 * exit()s.
 */
#define _POSIX_C_SOURCE 200809L

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../../common/coverage.h"
#include "../../../common/probe.h"
#include "config.h"
#include "soak.h"

#define CONFIG_PATH "/data/ps5-hw-probe/ram-soak.conf"
#define VERSION "0.3.0"

#define MIB (1024u * 1024u)
#define SOAK_ALLOC_FAILED 0xffffffffu

/*
 * Flexible memory (issue #58). The SDK stubs in target/lib/libkernel.so export
 * these symbols (nm -D); they carry no prototype. The arity used here is the
 * public PS4/PS5 libkernel ABI for the same names, cross-checked against
 * shadPS4's memory.h and AnyPS5's flexible-memory tests:
 *
 *   int sceKernelMapFlexibleMemory(void **addr, size_t len, int prot, int flags);
 *   int sceKernelReleaseFlexibleMemory(void *addr, size_t len);
 *
 * sceKernelMapNamedFlexibleMemory, sceKernelAllocateDirectMemory2 and
 * sceKernelAllocateDirectMemoryForApp are also exported but are not called by
 * this payload; their exact signatures remain unresolved here rather than
 * guessed.
 */
int sceKernelMapFlexibleMemory(void **addr, size_t len, int prot, int flags);
int sceKernelReleaseFlexibleMemory(void *addr, size_t len);

/* CPU read/write + GPU read/write, the same protection the direct regions use. */
#define FLEXIBLE_PROT 0x33

static uint64_t monotonic_us(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL +
           (uint64_t)ts.tv_nsec / 1000ULL;
}

static int map_flexible_chunk(void *ctx, size_t bytes, void **out)
{
    (void)ctx;
    if (out == NULL) {
        return -1;
    }
    *out = NULL;
    return sceKernelMapFlexibleMemory(out, bytes, FLEXIBLE_PROT, 0);
}

static int release_flexible_chunk(void *ctx, void *addr, size_t bytes)
{
    (void)ctx;
    return sceKernelReleaseFlexibleMemory(addr, bytes);
}

static uint64_t flexible_now_us(void *ctx)
{
    (void)ctx;
    return monotonic_us();
}

/* One attempted segment, including the rotation prefix inside its allocation. */
typedef struct {
    void *base;        /* malloc base to free */
    void *buf;         /* verified region (base + offset) */
    size_t obtained_mib; /* 0 when the segment was not obtained */
    size_t offset_mib;   /* rotation prefix actually used */
    unsigned alloc_rc;   /* 0 on success, SOAK_ALLOC_FAILED otherwise */
    int rotated;         /* 0 when this segment used offset 0 */
} segment_slot;

static void on_tick(void *ctx, uint64_t elapsed_us, uint64_t bytes,
                    uint64_t errors)
{
    (void)ctx;

    probe_record("tick elapsed_s=%lu bytes=%lu errors=%lu",
                 (unsigned long)(elapsed_us / 1000000ULL),
                 (unsigned long)bytes, (unsigned long)errors);
}

static void on_pass(void *ctx, size_t segment, uint64_t pass, pattern_id id)
{
    const unsigned *map = ctx;
    unsigned slot = map != NULL ? map[segment] : (unsigned)segment;

    probe_record("segment=%lu pass=%lu pattern=%s", (unsigned long)slot,
                 (unsigned long)pass, pattern_name(id));
}

static unsigned long long mib_bytes(size_t mib)
{
    return (unsigned long long)mib * MIB;
}

/*
 * Release every mapped flexible chunk and record the accounting. Called on
 * every exit path after the allocation phase - normal completion, no usable
 * chunks, and a failed shuffle - so a run that mapped memory never leaves it
 * unreleased. The direct path uses free() and has no equivalent record.
 */
static void release_flexible_chunks(soak_chunk *chunks, size_t count,
                                    soak_chunk_tally *tally)
{
    soak_chunk_ops ops;
    size_t i;

    memset(&ops, 0, sizeof ops);
    ops.release = release_flexible_chunk;
    soak_chunks_release(&ops, chunks, count, tally);

    for (i = 0; i < count; i++) {
        if (chunks[i].addr == NULL) {
            continue;
        }
        probe_record("chunk=%lu release=0x%08x", (unsigned long)i,
                     chunks[i].release_rc);
    }
    probe_record("release=pool=flexible mapped=%lu released=%lu failed=%lu "
                 "released_mib=%llu",
                 (unsigned long)tally->obtained,
                 (unsigned long)tally->released,
                 (unsigned long)tally->release_failed,
                 (unsigned long long)tally->released_mib);
}

int main(void)
{
    soak_config cfg;
    size_t rejected = 0;
    segment_slot slots[SOAK_MAX_SEGMENTS];
    soak_chunk chunks[SOAK_MAX_SEGMENTS];
    soak_chunk_tally chunk_tally;
    soak_chunk_ops chunk_ops;
    void *bufs[SOAK_MAX_SEGMENTS];
    size_t lens[SOAK_MAX_SEGMENTS];
    unsigned usable_slot[SOAK_MAX_SEGMENTS];
    soak_result per_segment[SOAK_MAX_SEGMENTS];
    soak_result total;
    soak_options opts;
    size_t planned_offset;
    size_t usable = 0;
    size_t obtained_mib = 0;
    size_t attempted = 0;
    int flexible;
    size_t s;
    size_t i;
    char line[512];

    /* The log mode comes from the config, so the config is read first. A
     * config we cannot read is reported in a normal append-mode log. */
    soak_config_init(&cfg);
    flexible = cfg.pool == SOAK_POOL_FLEXIBLE;
    if (soak_config_load(&cfg, CONFIG_PATH, &rejected) != 0) {
        if (probe_open("ram-soak", VERSION) != 0) {
            return 1;
        }
        probe_record("config=error path=%s", CONFIG_PATH);
        return probe_result(-1, "cannot read %s", CONFIG_PATH);
    }
    if (probe_open_mode("ram-soak", VERSION, cfg.log_mode) != 0) {
        return 1;
    }
    flexible = cfg.pool == SOAK_POOL_FLEXIBLE;

    /* Record what was actually used, including how many malformed lines the
     * parser had to drop, so a run is reproducible from its own log. */
    probe_record("config=pool=%s chunk_mib=%lu segments=%lu segment_mib=%lu "
                 "offset_step_mib=%lu run_index=%u seconds=%u mode=%s tick_s=%u "
                 "seed=%lu log_mode=%s rejected=%lu",
                 soak_pool_name(cfg.pool), (unsigned long)cfg.chunk_mib,
                 (unsigned long)cfg.segments,
                 (unsigned long)cfg.segment_mib,
                 (unsigned long)cfg.offset_step_mib, cfg.run_index,
                 cfg.seconds, soak_mode_name(cfg.mode), cfg.tick_s,
                 (unsigned long)cfg.seed, probe_log_mode_name(cfg.log_mode),
                 (unsigned long)rejected);

    if (flexible) {
        /* Chunks are mapped up to the segment limit, the run deadline, or the
         * first refusal. Nothing is allocated without a bound on all three. */
        memset(&chunk_ops, 0, sizeof chunk_ops);
        chunk_ops.map = map_flexible_chunk;
        chunk_ops.release = release_flexible_chunk;
        chunk_ops.now_us = flexible_now_us;
        chunk_ops.deadline_us =
            monotonic_us() + (uint64_t)cfg.seconds * 1000000ULL;
        chunk_ops.segments = cfg.segments;
        chunk_ops.chunk_mib = cfg.chunk_mib;
        soak_chunk_tally_init(&chunk_tally);
        probe_record("flexible=requested_chunks=%lu chunk_mib=%lu "
                     "requested_mib=%llu",
                     (unsigned long)cfg.segments,
                     (unsigned long)cfg.chunk_mib,
                     (unsigned long long)soak_requested_mib(cfg.segments,
                                                             cfg.chunk_mib));

        if (soak_chunks_alloc(&chunk_ops, chunks, SOAK_MAX_SEGMENTS,
                              &chunk_tally) != 0) {
            return probe_result(-1, "flexible chunk plan invalid");
        }
        attempted = chunk_tally.attempted;
        obtained_mib = (size_t)chunk_tally.obtained_mib;
        for (s = 0; s < attempted; s++) {
            probe_record("chunk=%lu alloc=0x%08x obtained_mib=%lu",
                         (unsigned long)s, chunks[s].map_rc,
                         (unsigned long)(chunks[s].addr != NULL
                                             ? chunks[s].mib
                                             : 0u));
            if (chunks[s].addr == NULL) {
                continue;
            }
            bufs[usable] = chunks[s].addr;
            lens[usable] = (size_t)mib_bytes(chunks[s].mib);
            usable_slot[usable] = (unsigned)s;
            usable++;
        }
    } else {
        planned_offset = soak_offset_mib(cfg.segment_mib, cfg.run_index,
                                         cfg.offset_step_mib);
        probe_record("rotation=run_index=%u offset_step_mib=%lu "
                     "offset_used_mib=%lu requested_total_mib=%llu",
                     cfg.run_index, (unsigned long)cfg.offset_step_mib,
                     (unsigned long)planned_offset,
                     (unsigned long long)cfg.segments *
                         (unsigned long long)cfg.segment_mib);

        for (s = 0; s < cfg.segments; s++) {
            segment_slot *slot = &slots[s];
            size_t offset = planned_offset;
            size_t alloc_mib = soak_segment_alloc_mib(cfg.segment_mib, offset);
            void *base;

            slot->base = NULL;
            slot->buf = NULL;
            slot->obtained_mib = 0;
            slot->offset_mib = offset;
            slot->alloc_rc = SOAK_ALLOC_FAILED;
            slot->rotated = offset != 0;

            base = malloc((size_t)mib_bytes(alloc_mib));
            if (base == NULL && offset != 0) {
                /* The rotated request was refused. Fall back to offset 0 so the
                 * run still covers something, and say which segment lost the
                 * rotation. */
                probe_record("offset=fallback segment=%lu requested_mib=%lu "
                             "used_mib=0 reason=alloc-failed",
                             (unsigned long)s, (unsigned long)alloc_mib);
                offset = soak_offset_used(offset, 0);
                slot->offset_mib = offset;
                slot->rotated = 0;
                alloc_mib = cfg.segment_mib;
                base = malloc((size_t)mib_bytes(alloc_mib));
            }

            if (base == NULL) {
                probe_record("segment=%lu alloc=0x%08x requested_mib=%lu "
                             "obtained_mib=0 offset_used_mib=%lu",
                             (unsigned long)s, SOAK_ALLOC_FAILED,
                             (unsigned long)alloc_mib,
                             (unsigned long)slot->offset_mib);
                continue; /* keep the segments that did succeed */
            }

            slot->base = base;
            slot->buf = (unsigned char *)base + mib_bytes(offset);
            slot->obtained_mib = cfg.segment_mib;
            slot->alloc_rc = 0;
            obtained_mib += cfg.segment_mib;
            bufs[usable] = slot->buf;
            lens[usable] = (size_t)mib_bytes(cfg.segment_mib);
            usable_slot[usable] = (unsigned)s;
            usable++;
            probe_record("segment=%lu alloc=0x%08x requested_mib=%lu "
                         "obtained_mib=%lu offset_used_mib=%lu",
                         (unsigned long)s, 0u, (unsigned long)alloc_mib,
                         (unsigned long)cfg.segment_mib,
                         (unsigned long)slot->offset_mib);
        }
    }

    opts.deadline_us = (uint64_t)cfg.seconds * 1000000ULL;
    opts.tick_interval_us = (uint64_t)cfg.tick_s * 1000000ULL;
    opts.before_verify = NULL;
    opts.hook_ctx = NULL;
    opts.tick = on_tick;
    opts.tick_ctx = NULL;
    opts.on_pass = on_pass;
    opts.pass_ctx = usable_slot;

    if (usable == 0) {
        soak_summary empty;

        if (flexible) {
            release_flexible_chunks(chunks, attempted, &chunk_tally);
        }
        memset(&empty, 0, sizeof empty);
        empty.mode = cfg.mode;
        empty.pool = cfg.pool;
        empty.segments_requested = cfg.segments;
        empty.requested_mib = flexible
                                  ? soak_requested_mib(cfg.segments,
                                                       cfg.chunk_mib)
                                  : (uint64_t)cfg.segments *
                                        (uint64_t)cfg.segment_mib;
        if (soak_format_summary(line, sizeof line, &empty) >= 0) {
            probe_record("%s", line);
        }
        return probe_result(-1, "short allocation");
    }

    if (soak_run_segments(bufs, lens, usable, cfg.mode, cfg.seed, &opts,
                          &total, per_segment) != 0) {
        if (flexible) {
            release_flexible_chunks(chunks, attempted, &chunk_tally);
        } else {
            for (s = 0; s < cfg.segments; s++) {
                free(slots[s].base);
            }
        }
        probe_record("alloc=shuffle_bytes=0");
        return probe_result(-1, "shuffle allocation failed");
    }

    /* Record per-chunk/per-segment results in allocation order, including the
     * attempts that never allocated, then the aggregate with its coverage. */
    if (flexible) {
        size_t result_at = 0;

        for (s = 0; s < attempted; s++) {
            soak_result zero;

            if (chunks[s].addr == NULL) {
                memset(&zero, 0, sizeof zero);
                zero.first_error_us = UINT64_MAX;
                if (soak_format_chunk(line, sizeof line, s, chunks[s].map_rc,
                                      0, &zero) >= 0) {
                    probe_record("%s", line);
                }
                continue;
            }
            if (soak_format_chunk(line, sizeof line, s, 0, chunks[s].mib,
                                  &per_segment[result_at]) >= 0) {
                probe_record("%s", line);
            }
            result_at++;
        }
        release_flexible_chunks(chunks, attempted, &chunk_tally);
    } else {
        size_t result_at = 0;

        for (s = 0; s < cfg.segments; s++) {
            soak_result zero;

            if (slots[s].alloc_rc != 0) {
                memset(&zero, 0, sizeof zero);
                zero.first_error_us = UINT64_MAX;
                if (soak_format_segment(line, sizeof line, s,
                                        slots[s].alloc_rc, 0,
                                        slots[s].offset_mib, &zero) >= 0) {
                    probe_record("%s", line);
                }
                continue;
            }
            if (soak_format_segment(line, sizeof line, s, 0,
                                    slots[s].obtained_mib,
                                    slots[s].offset_mib,
                                    &per_segment[result_at]) >= 0) {
                probe_record("%s", line);
            }
            result_at++;
        }

        for (s = 0; s < cfg.segments; s++) {
            free(slots[s].base);
        }
    }

    {
        soak_summary summary;
        unsigned long sec = (unsigned long)(total.elapsed_us / 1000000ULL);
        unsigned long mib = (unsigned long)(total.bytes_written / MIB);
        unsigned long mib_s = sec != 0 ? mib / sec : 0;

        memset(&summary, 0, sizeof summary);
        summary.mode = cfg.mode;
        summary.pool = cfg.pool;
        summary.bytes_written = total.bytes_written;
        summary.bytes_verified = total.bytes_verified;
        summary.seconds = sec;
        summary.throughput_mib_s = mib_s;
        summary.passes = total.passes;
        summary.segments_requested = cfg.segments;
        summary.segments_obtained = usable;
        summary.requested_mib = flexible
                                    ? soak_requested_mib(cfg.segments,
                                                         cfg.chunk_mib)
                                    : (uint64_t)cfg.segments *
                                          (uint64_t)cfg.segment_mib;
        summary.obtained_mib = obtained_mib;

        if (soak_format_summary(line, sizeof line, &summary) >= 0) {
            probe_record("%s", line);
        }
    }

    if (total.mismatches == 0) {
        probe_record("errors=0");
    } else {
        probe_record("errors=%lu first_error_us=%lu",
                     (unsigned long)total.mismatches,
                     (unsigned long)total.first_error_us);
        for (i = 0; i < total.detail_count; i++) {
            probe_record("mismatch offset=0x%lx expected=0x%lx got=0x%lx",
                         (unsigned long)total.detail[i].offset,
                         (unsigned long)total.detail[i].expected,
                         (unsigned long)total.detail[i].got);
        }
    }

    /* probe_result() formats the count with %d; clamp so an absurd number of
     * mismatches cannot overflow the verdict line. */
    {
        int failed = total.mismatches > (uint64_t)INT_MAX
                         ? INT_MAX
                         : (int)total.mismatches;

        return probe_result(failed, NULL);
    }
}
