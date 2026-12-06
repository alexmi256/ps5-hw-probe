/*
 * Mode/sweep logic for the ram-soak payload. See soak.h for the contract.
 *
 * Kept free of any payload or console dependency so tests/host can compile it
 * directly; it uses only the C library and common/patterns.h.
 */
#define _POSIX_C_SOURCE 200809L

#include "soak.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

/*
 * Rolling verification lag, in blocks: while the write cursor advances block by
 * block, the block SOAK_ROLLING_LAG behind it is verified. A flip is therefore
 * caught within a handful of blocks of when it happened, not only at the end of
 * the sweep.
 */
#define SOAK_ROLLING_LAG 4u

static uint64_t monotonic_us(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL +
           (uint64_t)ts.tv_nsec / 1000ULL;
}

/* xorshift64* — a self-contained PRNG for the shuffle. Deliberately not the
 * pattern stream, so the access order and the bytes written do not correlate. */
static uint64_t rng_next(uint64_t *state)
{
    uint64_t x = *state;

    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *state = x;
    return x * 0x2545F4914F6CDD1DULL;
}

const char *soak_mode_name(soak_mode mode)
{
    switch (mode) {
    case SOAK_MODE_SEQUENTIAL:
        return "sequential";
    case SOAK_MODE_RANDOM:
        return "random";
    case SOAK_MODE_MIXED:
        return "mixed";
    case SOAK_MODE_ALL:
        return "all";
    default:
        return "unknown";
    }
}

size_t soak_block_count(size_t len)
{
    return len / SOAK_BLOCK_BYTES;
}

void soak_shuffle(size_t *order, size_t nblocks, uint64_t seed)
{
    uint64_t rng = seed != 0 ? seed : 0x9E3779B97F4A7C15ULL;
    size_t i;

    for (i = 0; i < nblocks; i++) {
        order[i] = i;
    }
    /* Fisher-Yates: every permutation is reachable and every block is visited
     * exactly once. */
    for (i = nblocks; i > 1; i--) {
        size_t j = (size_t)(rng_next(&rng) % i);
        size_t tmp = order[i - 1];

        order[i - 1] = order[j];
        order[j] = tmp;
    }
}

void soak_write_block(void *buf, size_t len, size_t block_idx, uint64_t seed,
                      pattern_id pattern)
{
    size_t off = block_idx * SOAK_BLOCK_BYTES;
    size_t end = off + SOAK_BLOCK_BYTES;
    char *bytes = buf;

    if (off >= len) {
        return;
    }
    if (end > len) {
        end = len;
    }
    while (off + sizeof(uint64_t) <= end) {
        uint64_t word = pattern_word(pattern, buf, off, seed);

        memcpy(bytes + off, &word, sizeof word);
        off += sizeof(uint64_t);
    }
    if (off < end) {
        uint64_t word = pattern_word(pattern, buf, off, seed);

        memcpy(bytes + off, &word, end - off);
    }
}

size_t soak_verify_block(const void *buf, size_t len, size_t block_idx,
                         uint64_t seed, pattern_id pattern,
                         pattern_mismatch *out, size_t max_out)
{
    size_t off = block_idx * SOAK_BLOCK_BYTES;
    size_t end = off + SOAK_BLOCK_BYTES;
    const char *bytes = buf;
    size_t bad = 0;

    if (off >= len) {
        return 0;
    }
    if (end > len) {
        end = len;
    }
    while (off + sizeof(uint64_t) <= end) {
        uint64_t want = pattern_word(pattern, buf, off, seed);
        uint64_t got;

        memcpy(&got, bytes + off, sizeof got);
        if (got == want) {
            off += sizeof(uint64_t);
            continue;
        }
        if (out != NULL && bad < max_out) {
            out[bad].offset = off;
            out[bad].expected = want;
            out[bad].got = got;
        }
        bad++;
        off += sizeof(uint64_t);
    }
    return bad;
}

typedef struct {
    const soak_options *opts;
    uint64_t seed;
    uint64_t deadline_us;
    uint64_t start_us;
    uint64_t next_tick_us;
    uint64_t tick_interval_us;
    pattern_id pattern;
    soak_result *result;
} run_ctx;

static size_t block_len(size_t len, size_t block_idx)
{
    size_t off = block_idx * SOAK_BLOCK_BYTES;

    if (off >= len) {
        return 0;
    }
    return (len - off) < SOAK_BLOCK_BYTES ? (len - off) : SOAK_BLOCK_BYTES;
}

static int stop_now(const run_ctx *c)
{
    return c->result->mismatches >= SOAK_MAX_MISMATCHES ||
           monotonic_us() - c->start_us >= c->deadline_us;
}

static void maybe_tick(run_ctx *c)
{
    uint64_t now;

    if (c->opts == NULL || c->opts->tick == NULL) {
        return;
    }
    now = monotonic_us();
    while (now >= c->next_tick_us) {
        c->opts->tick(c->opts->tick_ctx, now - c->start_us,
                      c->result->bytes_written, c->result->mismatches);
        c->next_tick_us += c->tick_interval_us;
    }
}

static void write_one(run_ctx *c, void *buf, size_t len, size_t block_idx)
{
    size_t n = block_len(len, block_idx);

    if (n == 0) {
        return;
    }
    soak_write_block(buf, len, block_idx, c->seed, c->pattern);
    c->result->bytes_written += n;
}

static void verify_one(run_ctx *c, void *buf, size_t len, size_t block_idx)
{
    pattern_mismatch local[SOAK_MAX_DETAIL];
    size_t cap = SOAK_MAX_DETAIL - c->result->detail_count;
    size_t n = block_len(len, block_idx);
    size_t bad;
    size_t i;

    if (n == 0) {
        return;
    }
    if (c->opts != NULL && c->opts->before_verify != NULL) {
        c->opts->before_verify(c->opts->hook_ctx, block_idx, buf, len, c->seed);
    }
    bad = soak_verify_block(buf, len, block_idx, c->seed, c->pattern, local, cap);
    c->result->bytes_verified += n;
    if (bad == 0) {
        return;
    }
    if (c->result->mismatches == 0) {
        c->result->first_error_us = monotonic_us() - c->start_us;
    }
    c->result->mismatches += bad;
    for (i = 0; i < bad && i < cap; i++) {
        c->result->detail[c->result->detail_count++] = local[i];
    }
}

static void sequential_sweep(run_ctx *c, void *buf, size_t len, size_t nblocks)
{
    size_t i;
    size_t written;

    for (i = 0; i < nblocks && !stop_now(c); i++) {
        write_one(c, buf, len, i);
        if (i >= SOAK_ROLLING_LAG) {
            verify_one(c, buf, len, i - SOAK_ROLLING_LAG);
        }
        maybe_tick(c);
    }

    /* Verify whatever was written but not yet verified: the trailing window
     * behind the cursor, including a write pass the deadline cut short. */
    written = i;
    {
        size_t tail_start = (written > SOAK_ROLLING_LAG)
                                ? written - SOAK_ROLLING_LAG
                                : 0;
        size_t v;

        for (v = tail_start; v < written && !stop_now(c); v++) {
            verify_one(c, buf, len, v);
            maybe_tick(c);
        }
    }
}

static void random_sweep(run_ctx *c, void *buf, size_t len, size_t nblocks,
                         size_t *order, uint64_t sweep_idx)
{
    size_t k;

    soak_shuffle(order, nblocks, c->seed + sweep_idx);
    for (k = 0; k < nblocks && !stop_now(c); k++) {
        size_t p = order[k];

        write_one(c, buf, len, p);
        verify_one(c, buf, len, p);
        maybe_tick(c);
    }
}

/*
 * One full pass with a single pattern: rewrite the whole buffer, then verify
 * the whole buffer. Used by SOAK_MODE_ALL, where the caller cycles the four
 * patterns and counts each completed pass. Write-all-then-verify-all mirrors
 * ram-pattern so a stale cache line can never mask a bad cell.
 */
static void pattern_pass(run_ctx *c, void *buf, size_t len, size_t nblocks,
                         pattern_id pattern)
{
    size_t i;

    c->pattern = pattern;
    for (i = 0; i < nblocks && !stop_now(c); i++) {
        write_one(c, buf, len, i);
        maybe_tick(c);
    }
    for (i = 0; i < nblocks && !stop_now(c); i++) {
        verify_one(c, buf, len, i);
        maybe_tick(c);
    }
}

int soak_run(void *buf, size_t len, soak_mode mode, uint64_t seed,
             const soak_options *opts, soak_result *result)
{
    run_ctx ctx;
    size_t nblocks = soak_block_count(len);
    size_t *order = NULL;
    uint64_t sweep = 0;

    memset(result, 0, sizeof *result);
    result->first_error_us = UINT64_MAX;

    memset(&ctx, 0, sizeof ctx);
    ctx.opts = opts;
    ctx.seed = seed;
    ctx.deadline_us = opts != NULL ? opts->deadline_us : 0;
    ctx.pattern = SOAK_PATTERN;
    ctx.tick_interval_us = (opts != NULL && opts->tick_interval_us != 0)
                               ? opts->tick_interval_us
                               : 1000000ULL;
    ctx.result = result;

    if (mode == SOAK_MODE_RANDOM || mode == SOAK_MODE_MIXED) {
        order = malloc((nblocks != 0 ? nblocks : 1) * sizeof *order);
        if (order == NULL) {
            return -1;
        }
    }

    ctx.start_us = monotonic_us();
    ctx.next_tick_us = ctx.start_us + ctx.tick_interval_us;

    while (!stop_now(&ctx)) {
        if (mode == SOAK_MODE_SEQUENTIAL) {
            sequential_sweep(&ctx, buf, len, nblocks);
        } else if (mode == SOAK_MODE_RANDOM) {
            random_sweep(&ctx, buf, len, nblocks, order, sweep);
        } else if (mode == SOAK_MODE_ALL) {
            pattern_pass(&ctx, buf, len, nblocks,
                         (pattern_id)(ctx.result->passes % PATTERN_COUNT));
            /* Only a pass that ran to completion counts: a pass the deadline cut
             * short is not a "full pass". stop_now() is false only when the pass
             * wrote and verified every block without exhausting the deadline or
             * the mismatch budget. */
            if (!stop_now(&ctx)) {
                pattern_id id =
                    (pattern_id)(ctx.result->passes % PATTERN_COUNT);

                ctx.result->passes++;
                if (ctx.opts != NULL && ctx.opts->on_pass != NULL) {
                    ctx.opts->on_pass(ctx.opts->pass_ctx, ctx.result->passes,
                                      id);
                }
            }
        } else if ((sweep & 1u) == 0) {
            sequential_sweep(&ctx, buf, len, nblocks);
        } else {
            random_sweep(&ctx, buf, len, nblocks, order, sweep);
        }
        sweep++;
    }

    result->elapsed_us = monotonic_us() - ctx.start_us;
    free(order);
    return 0;
}
