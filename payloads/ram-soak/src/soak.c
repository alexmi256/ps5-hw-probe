/*
 * Mode/sweep logic for the ram-soak payload. See soak.h for the contract.
 *
 * Kept free of any payload or console dependency so tests/host can compile it
 * directly; it uses only the C library and common/patterns.h.
 */
#define _POSIX_C_SOURCE 200809L

#include "soak.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../../common/coverage.h"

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

const char *soak_pool_name(soak_pool pool)
{
    switch (pool) {
    case SOAK_POOL_DIRECT:
        return "direct";
    case SOAK_POOL_FLEXIBLE:
        return "flexible";
    default:
        return "unknown";
    }
}

void soak_chunk_tally_init(soak_chunk_tally *t)
{
    if (t == NULL) {
        return;
    }
    t->attempted = 0;
    t->obtained = 0;
    t->failed = 0;
    t->obtained_mib = 0;
    t->released = 0;
    t->release_failed = 0;
    t->released_mib = 0;
}

uint64_t soak_requested_mib(size_t chunks, size_t chunk_mib)
{
    return (uint64_t)chunks * (uint64_t)chunk_mib;
}

static size_t chunk_bytes(size_t chunk_mib)
{
    return (size_t)((uint64_t)chunk_mib * 1024ull * 1024ull);
}

int soak_chunks_alloc(const soak_chunk_ops *ops, soak_chunk *chunks, size_t cap,
                      soak_chunk_tally *tally)
{
    size_t limit;
    size_t i;

    if (ops == NULL || chunks == NULL || tally == NULL || ops->map == NULL) {
        return -1;
    }

    limit = ops->segments < cap ? ops->segments : cap;

    /* Clear every slot the plan could reach, so a chunk that was never tried
     * is distinguishable from one that was refused (map_rc stays the sentinel,
     * addr stays NULL). */
    for (i = 0; i < limit; i++) {
        chunks[i].addr = NULL;
        chunks[i].mib = ops->chunk_mib;
        chunks[i].map_rc = 0xffffffffu;
        chunks[i].release_rc = 0xffffffffu;
        chunks[i].released = 0;
    }

    for (i = 0; i < limit; i++) {
        soak_chunk *chunk = &chunks[i];
        void *addr = NULL;
        int rc;

        if (ops->deadline_us != 0 && ops->now_us != NULL &&
            ops->now_us(ops->ctx) >= ops->deadline_us) {
            break;
        }

        rc = ops->map(ops->ctx, chunk_bytes(ops->chunk_mib), &addr);
        tally->attempted++;
        if (rc != 0 || addr == NULL) {
            chunk->map_rc = rc != 0 ? (unsigned)rc : 0xffffffffu;
            tally->failed++;
            break; /* keep the chunks that did map */
        }

        chunk->addr = addr;
        chunk->map_rc = 0;
        tally->obtained++;
        tally->obtained_mib += (uint64_t)ops->chunk_mib;
    }
    return 0;
}

void soak_chunks_release(const soak_chunk_ops *ops, soak_chunk *chunks,
                         size_t count, soak_chunk_tally *tally)
{
    size_t i;

    if (ops == NULL || chunks == NULL || tally == NULL) {
        return;
    }

    for (i = 0; i < count; i++) {
        soak_chunk *chunk = &chunks[i];
        unsigned rc;

        if (chunk->addr == NULL || chunk->released) {
            continue;
        }
        rc = ops->release != NULL
                 ? (unsigned)ops->release(ops->ctx, chunk->addr,
                                          chunk_bytes(chunk->mib))
                 : 0xffffffffu;
        chunk->release_rc = rc;
        chunk->released = 1;
        tally->released_mib += (uint64_t)chunk->mib;
        if (rc == 0) {
            tally->released++;
        } else {
            tally->release_failed++;
        }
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
    soak_result *result; /* segment currently being swept */
    soak_result *total;  /* aggregate across every segment */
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
    return c->total->mismatches >= SOAK_MAX_MISMATCHES ||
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
                      c->total->bytes_written, c->total->mismatches);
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
    c->total->bytes_written += n;
}

static void verify_one(run_ctx *c, void *buf, size_t len, size_t block_idx)
{
    pattern_mismatch local[SOAK_MAX_DETAIL];
    size_t cap = SOAK_MAX_DETAIL - c->total->detail_count;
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
    c->total->bytes_verified += n;
    if (bad == 0) {
        return;
    }
    if (c->result->mismatches == 0) {
        c->result->first_error_us = monotonic_us() - c->start_us;
    }
    if (c->total->mismatches == 0) {
        c->total->first_error_us = monotonic_us() - c->start_us;
    }
    c->result->mismatches += bad;
    c->total->mismatches += bad;
    for (i = 0; i < bad && i < cap; i++) {
        c->total->detail[c->total->detail_count++] = local[i];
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

static void result_reset(soak_result *r)
{
    memset(r, 0, sizeof *r);
    r->first_error_us = UINT64_MAX;
}

int soak_run_segments(void *const *bufs, const size_t *lens, size_t count,
                      soak_mode mode, uint64_t seed,
                      const soak_options *opts, soak_result *total,
                      soak_result *per_segment)
{
    run_ctx ctx;
    soak_result aggregate;
    size_t max_blocks = 0;
    size_t *order = NULL;
    uint64_t sweep = 0;
    uint64_t round = 0;
    size_t s;

    if (count > SOAK_MAX_SEGMENTS || (count != 0 && (bufs == NULL || lens == NULL))) {
        return -1;
    }
    if (total == NULL) {
        return -1;
    }
    result_reset(total);
    if (count == 0) {
        return 0;
    }
    if (per_segment == NULL) {
        return -1;
    }

    result_reset(&aggregate);
    for (s = 0; s < count; s++) {
        size_t nblocks;

        result_reset(&per_segment[s]);
        nblocks = soak_block_count(lens[s]);
        if (nblocks > max_blocks) {
            max_blocks = nblocks;
        }
    }

    memset(&ctx, 0, sizeof ctx);
    ctx.opts = opts;
    ctx.seed = seed;
    ctx.deadline_us = opts != NULL ? opts->deadline_us : 0;
    ctx.pattern = SOAK_PATTERN;
    ctx.tick_interval_us = (opts != NULL && opts->tick_interval_us != 0)
                               ? opts->tick_interval_us
                               : 1000000ULL;
    ctx.total = &aggregate;

    if (mode == SOAK_MODE_RANDOM || mode == SOAK_MODE_MIXED) {
        order = malloc((max_blocks != 0 ? max_blocks : 1) * sizeof *order);
        if (order == NULL) {
            return -1;
        }
    }

    ctx.start_us = monotonic_us();
    ctx.next_tick_us = ctx.start_us + ctx.tick_interval_us;

    while (!stop_now(&ctx)) {
        if (mode == SOAK_MODE_SEQUENTIAL) {
            for (s = 0; s < count && !stop_now(&ctx); s++) {
                ctx.result = &per_segment[s];
                sequential_sweep(&ctx, bufs[s], lens[s],
                                 soak_block_count(lens[s]));
            }
        } else if (mode == SOAK_MODE_RANDOM) {
            for (s = 0; s < count && !stop_now(&ctx); s++) {
                ctx.result = &per_segment[s];
                random_sweep(&ctx, bufs[s], lens[s],
                             soak_block_count(lens[s]), order, sweep + s);
            }
        } else if (mode == SOAK_MODE_ALL) {
            const pattern_id pattern = (pattern_id)(round % PATTERN_COUNT);

            for (s = 0; s < count && !stop_now(&ctx); s++) {
                ctx.result = &per_segment[s];
                pattern_pass(&ctx, bufs[s], lens[s],
                             soak_block_count(lens[s]), pattern);
                /* Only a pass that ran to completion counts. */
                if (!stop_now(&ctx)) {
                    per_segment[s].passes++;
                    aggregate.passes++;
                    if (ctx.opts != NULL && ctx.opts->on_pass != NULL) {
                        ctx.opts->on_pass(ctx.opts->pass_ctx, s,
                                          per_segment[s].passes, pattern);
                    }
                }
            }
            round++;
        } else {
            for (s = 0; s < count && !stop_now(&ctx); s++) {
                size_t seg_blocks = soak_block_count(lens[s]);

                ctx.result = &per_segment[s];
                if ((sweep & 1u) == 0) {
                    sequential_sweep(&ctx, bufs[s], lens[s], seg_blocks);
                } else {
                    random_sweep(&ctx, bufs[s], lens[s], seg_blocks, order,
                                 sweep + s);
                }
            }
        }
        sweep++;
    }

    aggregate.elapsed_us = monotonic_us() - ctx.start_us;
    *total = aggregate;
    free(order);
    return 0;
}

int soak_run(void *buf, size_t len, soak_mode mode, uint64_t seed,
             const soak_options *opts, soak_result *result)
{
    soak_result aggregate;
    int rc;

    if (result == NULL) {
        return -1;
    }
    rc = soak_run_segments(&buf, &len, 1, mode, seed, opts, &aggregate, result);
    if (rc == 0) {
        *result = aggregate;
    }
    return rc;
}

size_t soak_offset_mib(size_t segment_mib, unsigned run_index,
                       size_t offset_step_mib)
{
    uint64_t requested;
    size_t max_offset;

    if (segment_mib >= SOAK_ALLOC_MAX_MIB) {
        return 0;
    }
    max_offset = SOAK_ALLOC_MAX_MIB - segment_mib;
    if (max_offset > SOAK_OFFSET_MAX_MIB) {
        max_offset = SOAK_OFFSET_MAX_MIB;
    }
    if (run_index == 0 || offset_step_mib == 0) {
        return 0;
    }
    requested = (uint64_t)run_index * (uint64_t)offset_step_mib;
    if (requested > max_offset) {
        requested = max_offset;
    }
    return (size_t)requested;
}

size_t soak_segment_alloc_mib(size_t segment_mib, size_t offset_mib)
{
    if (segment_mib > SOAK_ALLOC_MAX_MIB - offset_mib) {
        return SOAK_ALLOC_MAX_MIB;
    }
    return segment_mib + offset_mib;
}

size_t soak_offset_used(size_t rotated_mib, int alloc_ok)
{
    return alloc_ok ? rotated_mib : 0;
}

int soak_format_summary(char *buf, size_t cap, const soak_summary *s)
{
    char coverage[96];
    int cov;
    int n;

    if (buf == NULL || cap == 0 || s == NULL) {
        return -1;
    }
    cov = coverage_format(coverage, sizeof coverage, s->obtained_mib,
                          COVERAGE_RAM_TOTAL_MIB);
    if (cov < 0) {
        return -1;
    }
    n = snprintf(buf, cap,
                 "soak=pool=%s mode=%s bytes=%llu verified=%llu seconds=%llu "
                 "throughput_mib_s=%llu pass=%llu segments=%lu/%lu "
                 "requested_mib=%llu obtained_mib=%llu %s",
                 soak_pool_name(s->pool), soak_mode_name(s->mode),
                 (unsigned long long)s->bytes_written,
                 (unsigned long long)s->bytes_verified,
                 (unsigned long long)s->seconds,
                 (unsigned long long)s->throughput_mib_s,
                 (unsigned long long)s->passes,
                 (unsigned long)s->segments_obtained,
                 (unsigned long)s->segments_requested,
                 (unsigned long long)s->requested_mib,
                 (unsigned long long)s->obtained_mib, coverage);
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    return n;
}

int soak_format_segment(char *buf, size_t cap, size_t index, unsigned alloc_rc,
                        uint64_t obtained_mib, uint64_t offset_mib,
                        const soak_result *r)
{
    int n;

    if (buf == NULL || cap == 0 || r == NULL) {
        return -1;
    }
    n = snprintf(buf, cap,
                 "segment=%lu alloc=0x%08x obtained_mib=%llu "
                 "offset_used_mib=%llu bytes=%llu verified=%llu "
                 "mismatches=%llu pass=%llu",
                 (unsigned long)index, alloc_rc,
                 (unsigned long long)obtained_mib,
                 (unsigned long long)offset_mib,
                 (unsigned long long)r->bytes_written,
                 (unsigned long long)r->bytes_verified,
                 (unsigned long long)r->mismatches,
                 (unsigned long long)r->passes);
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    return n;
}

int soak_format_chunk(char *buf, size_t cap, size_t index, unsigned alloc_rc,
                      uint64_t obtained_mib, const soak_result *r)
{
    int n;

    if (buf == NULL || cap == 0 || r == NULL) {
        return -1;
    }
    n = snprintf(buf, cap,
                 "chunk=%lu alloc=0x%08x obtained_mib=%llu bytes=%llu "
                 "verified=%llu mismatches=%llu pass=%llu",
                 (unsigned long)index, alloc_rc,
                 (unsigned long long)obtained_mib,
                 (unsigned long long)r->bytes_written,
                 (unsigned long long)r->bytes_verified,
                 (unsigned long long)r->mismatches,
                 (unsigned long long)r->passes);
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    return n;
}
