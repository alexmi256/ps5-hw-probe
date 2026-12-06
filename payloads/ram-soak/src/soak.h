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
 * number and the pattern that pass used. May be NULL. */
typedef void (*soak_pass)(void *ctx, uint64_t pass, pattern_id pattern);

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

#endif /* PS5_PROBE_SOAK_H */
