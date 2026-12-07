#ifndef PS5_PROBE_SOAK_H
#define PS5_PROBE_SOAK_H

/*
 * Mode/sweep logic for the ram-soak payload.
 *
 * Deliberately free of any platform header so the same code compiles for the
 * console and for the host test suite. The one invariant from the architecture
 * is preserved: the correct value of a word is decided only by
 * common/patterns.c (via pattern_word()); soak.c never invents its own pattern.
 */

#include <stddef.h>
#include <stdint.h>

#include "../../../common/patterns.h"

/* One random-access chunk. Blocks are 4 KiB so a sweep touches one page at a
 * time in a shuffled order — the access pattern a GPU's texture reads stress. */
#define SOAK_BLOCK_BYTES 4096u

/* Segment count ceiling, matching SOAK_CONFIG_SEGMENTS_MAX. */
#define SOAK_MAX_SEGMENTS 8u

/* The largest region one allocation may request (segment + rotation prefix). */
#define SOAK_ALLOC_MAX_MIB 8192u

/* Per-run rotation offset ceiling. */
#define SOAK_OFFSET_MAX_MIB 4096u

/* Stop early once this many mismatched words have been seen: a memory that is
 * failing should not be hammered indefinitely, and the verdict does not get
 * more informative past a few hundred bad words. */
#define SOAK_MAX_MISMATCHES 1000u

/* Cap on the "mismatch offset=... expected=... got=..." detail lines recorded. */
#define SOAK_MAX_DETAIL 8u

/*
 * The pattern the sequential/random/mixed modes write and verify. PATTERN_PRNG
 * is seeded, so the same seed reproduces the same run (R6), and it is the one
 * pattern whose job is catching random single-bit flips under sustained load.
 *
 * SOAK_MODE_ALL ignores this and cycles all four patterns instead, one full
 * pass each (address-in-address, walking-ones, prng, block-xor), so a single
 * run exercises every failure mode the patterns are designed to catch.
 */
#define SOAK_PATTERN PATTERN_PRNG

typedef enum {
    SOAK_MODE_SEQUENTIAL = 0, /* write pattern A, verify rolled behind the cursor */
    SOAK_MODE_RANDOM,         /* 4 KiB blocks in a seeded shuffled order */
    SOAK_MODE_MIXED,          /* alternate sequential and random sweeps */
    SOAK_MODE_ALL,            /* cycle all four patterns, one full pass each */
    SOAK_MODE_COUNT
} soak_mode;

/*
 * Which allocator owns the tested regions (issue #58). `direct` is the
 * malloc'd CPU-visible allocation the payload has always used. `flexible`
 * maps fixed-size chunks with sceKernelMapFlexibleMemory instead, so a run can
 * test the pool the operating system exposes for a title's flexible-memory
 * budget. The two pools are never mixed in one run: that is what makes a
 * result attributable to one allocator.
 */
typedef enum {
    SOAK_POOL_DIRECT = 0,
    SOAK_POOL_FLEXIBLE,
    SOAK_POOL_COUNT
} soak_pool;

typedef struct {
    uint64_t bytes_written;   /* bytes written across the whole run */
    uint64_t bytes_verified;  /* bytes verified across the whole run */
    uint64_t mismatches;      /* total mismatched words */
    uint64_t first_error_us;  /* monotonic us of the first error; UINT64_MAX if none */
    uint64_t elapsed_us;      /* monotonic us the run took */
    uint64_t passes;          /* completed full passes (SOAK_MODE_ALL only) */
    size_t detail_count;      /* entries in detail[] */
    pattern_mismatch detail[SOAK_MAX_DETAIL];
} soak_result;

/*
 * Invoked immediately before the soak verifies `block_idx`. A host test uses it
 * to inject a flip exactly where the run is about to look, which is how the
 * verifier is proved to actually look. May be NULL.
 */
typedef void (*soak_before_verify)(void *ctx, size_t block_idx, void *buf,
                                   size_t len, uint64_t seed);

/* Invoked once per tick interval with cumulative progress. May be NULL. */
typedef void (*soak_tick)(void *ctx, uint64_t elapsed_us, uint64_t bytes_written,
                          uint64_t mismatches);

/* Invoked as each full pass completes in SOAK_MODE_ALL, with the 1-based pass
 * number, the segment it covered, and the pattern that pass used. May be
 * NULL. */
typedef void (*soak_pass)(void *ctx, size_t segment, uint64_t pass,
                          pattern_id pattern);

typedef struct {
    uint64_t deadline_us;         /* run until this many monotonic us elapse */
    uint64_t tick_interval_us;    /* interval between ticks; 0 means 1 s */
    soak_before_verify before_verify;
    void *hook_ctx;
    soak_tick tick;
    void *tick_ctx;
    soak_pass on_pass;
    void *pass_ctx;
} soak_options;

const char *soak_mode_name(soak_mode mode);
const char *soak_pool_name(soak_pool pool);

/*
 * Chunk arithmetic for pool=flexible (issue #58).
 *
 * A chunk is one sceKernelMapFlexibleMemory mapping of `chunk_mib`. A run
 * attempts at most `segments` chunks, stops on the first refused mapping, and
 * can also stop at an absolute monotonic deadline. The mapping and release
 * calls are supplied as callbacks, so this module stays free of the console
 * ABI and the host suite can test refusal and release accounting with fakes.
 *
 * `map` returns 0 on success and stores the mapping in *out. `release` returns
 * 0 on success. `now_us` is optional (NULL means no deadline is enforced).
 */
typedef int (*soak_chunk_map_fn)(void *ctx, size_t bytes, void **out);
typedef int (*soak_chunk_release_fn)(void *ctx, void *addr, size_t bytes);
typedef uint64_t (*soak_chunk_now_fn)(void *ctx);

typedef struct {
    void *ctx;
    soak_chunk_map_fn map;
    soak_chunk_release_fn release;
    soak_chunk_now_fn now_us; /* optional; used only with deadline_us */
    uint64_t deadline_us;     /* absolute monotonic us; 0 = no deadline */
    size_t segments;          /* maximum chunks to attempt, 1..8 */
    size_t chunk_mib;         /* size of one mapping, MiB */
} soak_chunk_ops;

typedef struct {
    void *addr;        /* NULL when this chunk was refused */
    size_t mib;        /* requested chunk size */
    unsigned map_rc;   /* 0 on success, the map failure code otherwise */
    unsigned release_rc; /* 0 on success, the release code otherwise */
    int released;      /* release attempted (never retried) */
} soak_chunk;

typedef struct {
    size_t attempted;      /* chunks the allocator tried */
    size_t obtained;       /* chunks that mapped */
    size_t failed;         /* refused chunks (0 or 1: allocation stops there) */
    uint64_t obtained_mib; /* sum over the chunks that mapped */
    size_t released;       /* chunks whose release returned 0 */
    size_t release_failed; /* chunks whose release returned non-zero */
    uint64_t released_mib; /* MiB offered to release, success or not */
} soak_chunk_tally;

void soak_chunk_tally_init(soak_chunk_tally *t);

/*
 * Attempt up to min(ops->segments, cap) chunks. Stops before a chunk when the
 * deadline has passed, and after the first mapping refusal. Fills `chunks[0..
 * tally->attempted)` including the refused attempt. Returns 0 on success
 * (including a partial/zero result), -1 on an invalid argument.
 */
int soak_chunks_alloc(const soak_chunk_ops *ops, soak_chunk *chunks, size_t cap,
                      soak_chunk_tally *tally);

/*
 * Release every mapped chunk in chunks[0..count). A chunk is released at most
 * once; chips already marked released are skipped. Counts successes, failures
 * and MiB into `tally`.
 */
void soak_chunks_release(const soak_chunk_ops *ops, soak_chunk *chunks,
                         size_t count, soak_chunk_tally *tally);

/* chunks * chunk_mib, as a 64-bit MiB count (no overflow at the clamped max). */
uint64_t soak_requested_mib(size_t chunks, size_t chunk_mib);

/* Number of whole SOAK_BLOCK_BYTES blocks that fit in `len`. */
size_t soak_block_count(size_t len);

/* Fill order[0..nblocks) with a seeded permutation of 0..nblocks-1, so a random
 * sweep visits every block exactly once. */
void soak_shuffle(size_t *order, size_t nblocks, uint64_t seed);

/* Write one pattern into one block, and verify one block (returning the number
 * of bad words and recording up to max_out of them). */
void soak_write_block(void *buf, size_t len, size_t block_idx, uint64_t seed,
                      pattern_id pattern);
size_t soak_verify_block(const void *buf, size_t len, size_t block_idx,
                         uint64_t seed, pattern_id pattern,
                         pattern_mismatch *out, size_t max_out);

/*
 * Run the soak over buf[0..len) in `mode` until opts->deadline_us elapses or
 * SOAK_MAX_MISMATCHES are seen. Fills *result. Returns 0 on success, -1 if the
 * shuffled order could not be allocated (random/mixed modes).
 *
 * In SOAK_MODE_ALL the four patterns are cycled in order (address-in-address,
 * walking-ones, prng, block-xor), one full write+verify pass each;
 * result->passes counts completed full passes and opts->on_pass (when set) is
 * called with the 1-based pass number and pattern as each completes.
 *
 * len is rounded down to a whole number of blocks; the trailing partial block,
 * if any, is left untouched. The caller allocates and frees buf.
 */
int soak_run(void *buf, size_t len, soak_mode mode, uint64_t seed,
             const soak_options *opts, soak_result *result);

/*
 * Run the same modes across `count` allocated regions under one shared
 * deadline (issue #56). A run stops when the deadline is reached or the
 * aggregate mismatch budget is spent; no segment gets its own extended
 * deadline, so total written traffic stays bounded by `opts->deadline_us`.
 *
 * `per_segment` receives one result per region (bytes, mismatches, passes,
 * first error). `total` receives the aggregate; its detail[] holds the first
 * SOAK_MAX_DETAIL mismatches across all regions, and its `passes` is the sum
 * of the per-segment completed passes. The pattern cycle in SOAK_MODE_ALL is
 * shared: every region runs pattern `round % PATTERN_COUNT` in a round, so all
 * regions see all four patterns.
 *
 * Returns 0 on success, -1 if the random sweep order could not be allocated.
 * `count` must be 1..SOAK_MAX_SEGMENTS; a count of 0 is a no-op that returns
 * 0 with zeroed results.
 */
int soak_run_segments(void *const *bufs, const size_t *lens, size_t count,
                      soak_mode mode, uint64_t seed,
                      const soak_options *opts, soak_result *total,
                      soak_result *per_segment);

/*
 * The rotation offset a run should use, in MiB, from the configured segment
 * size, run index and per-run step. The result is clamped so that
 * `segment_mib + offset` never exceeds SOAK_ALLOC_MAX_MIB and the offset
 * itself never exceeds SOAK_CONFIG_OFFSET_STEP_MIB_MAX. A step or index of 0
 * yields 0; a segment already at SOAK_ALLOC_MAX_MIB cannot be rotated.
 */
size_t soak_offset_mib(size_t segment_mib, unsigned run_index,
                       size_t offset_step_mib);

/* Bytes to request for one segment, including the rotation prefix. */
size_t soak_segment_alloc_mib(size_t segment_mib, size_t offset_mib);

/*
 * The offset a segment actually used. A rotated allocation that was refused
 * (`alloc_ok == 0`) falls back to 0, so the run still covers something and the
 * transcript can say the rotation was lost.
 */
size_t soak_offset_used(size_t rotated_mib, int alloc_ok);

/* Aggregate summary for one run (the `soak=` record). */
typedef struct {
    soak_mode mode;
    soak_pool pool;
    uint64_t bytes_written;
    uint64_t bytes_verified;
    uint64_t seconds;
    uint64_t throughput_mib_s;
    uint64_t passes;
    size_t segments_requested;
    size_t segments_obtained;
    uint64_t requested_mib;
    uint64_t obtained_mib;
} soak_summary;

/*
 * Format the aggregate summary line body, including `coverage_mib=` and
 * `coverage_pct=` (the RAM total is known). Returns the length written, or -1
 * when the buffer is too small.
 */
int soak_format_summary(char *buf, size_t cap, const soak_summary *s);

/*
 * Format one per-segment record body. `alloc_rc` is 0 for a usable segment and
 * a non-zero failure code otherwise, so a partial run says which segments it
 * lost and why. Returns the length written, or -1 when the buffer is too
 * small.
 */
int soak_format_segment(char *buf, size_t cap, size_t index, unsigned alloc_rc,
                        uint64_t obtained_mib, uint64_t offset_mib,
                        const soak_result *r);

/*
 * Format one flexible chunk's result. The allocation itself is recorded as
 * `chunk=<n> alloc=0x... obtained_mib=...`; this is the post-run line with the
 * traffic and mismatch counts for the same chunk. Returns the length written,
 * or -1 when the buffer is too small.
 */
int soak_format_chunk(char *buf, size_t cap, size_t index, unsigned alloc_rc,
                      uint64_t obtained_mib, const soak_result *r);

#endif /* PS5_PROBE_SOAK_H */
