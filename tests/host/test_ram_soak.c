/*
 * Host tests for payloads/ram-soak/src/soak.c and its config parser.
 *
 * The point is the same as the pattern tests: a soak whose verifier cannot be
 * made to fail proves nothing on the console. Every mode is therefore run twice
 * — once clean (must report 0 errors), once with a known flip injected exactly
 * where the run is about to look (must be caught at the right offset). The
 * seeded shuffle is checked to be a permutation, since a random sweep that
 * missed blocks would be a test of only part of the memory.
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../common/coverage.h"
#include "../../common/patterns.h"
#include "../../payloads/ram-soak/src/config.h"
#include "../../payloads/ram-soak/src/soak.h"

#define TEST_BLOCKS 16u
#define TEST_LEN (TEST_BLOCKS * SOAK_BLOCK_BYTES)
#define DEADLINE_US 20000ULL

static int failures;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);               \
            fprintf(stderr, __VA_ARGS__);                                      \
            fputc('\n', stderr);                                               \
            failures++;                                                        \
        }                                                                      \
    } while (0)

/* Injects a single-bit flip into `target` the first time the soak is about to
 * verify it, so a corrupt block is caught at a known offset in every mode. */
typedef struct {
    size_t target;
    int fired;
    int fires;      /* flips injected so far */
    int max_fires;  /* 1 for a single segment, one per segment otherwise */
} inject_ctx;

static void inject_flip(void *opaque, size_t block_idx, void *buf, size_t len,
                        uint64_t seed)
{
    inject_ctx *c = opaque;

    (void)len;
    (void)seed;
    if (block_idx == c->target && c->fires < c->max_fires) {
        c->fired = 1;
        c->fires++;
        ((unsigned char *)buf)[block_idx * SOAK_BLOCK_BYTES] ^= 0x01u;
    }
}

static void test_clean_every_mode(void)
{
    unsigned char *buf = malloc(TEST_LEN);
    soak_mode m;

    if (buf == NULL) {
        CHECK(0, "malloc failed");
        return;
    }

    for (m = 0; m < SOAK_MODE_COUNT; m++) {
        soak_options opts;
        soak_result r;

        memset(buf, 0xA5, TEST_LEN);
        memset(&opts, 0, sizeof opts);
        opts.deadline_us = DEADLINE_US;

        CHECK(soak_run(buf, TEST_LEN, m, 0x5EED, &opts, &r) == 0,
              "soak_run(%s) failed", soak_mode_name(m));
        CHECK(r.mismatches == 0, "%s: clean buffer reported %llu mismatches",
              soak_mode_name(m), (unsigned long long)r.mismatches);
        CHECK(r.detail_count == 0, "%s: clean buffer recorded %zu details",
              soak_mode_name(m), r.detail_count);
        CHECK(r.bytes_written > 0, "%s: wrote no bytes", soak_mode_name(m));
        CHECK(r.first_error_us == UINT64_MAX,
              "%s: clean buffer recorded a first error", soak_mode_name(m));
    }

    free(buf);
}

static void test_corruption_every_mode(void)
{
    unsigned char *buf = malloc(TEST_LEN);
    const size_t target = 5;
    soak_mode m;

    if (buf == NULL) {
        CHECK(0, "malloc failed");
        return;
    }

    for (m = 0; m < SOAK_MODE_COUNT; m++) {
        soak_options opts;
        soak_result r;
        inject_ctx ic;

        memset(buf, 0xA5, TEST_LEN);
        ic.target = target;
        ic.fired = 0;
        ic.fires = 0;
        ic.max_fires = 1;
        memset(&opts, 0, sizeof opts);
        opts.deadline_us = DEADLINE_US;
        opts.before_verify = inject_flip;
        opts.hook_ctx = &ic;

        CHECK(soak_run(buf, TEST_LEN, m, 0x5EED, &opts, &r) == 0,
              "soak_run(%s) failed", soak_mode_name(m));
        CHECK(ic.fired, "%s: injection hook never fired", soak_mode_name(m));
        CHECK(r.mismatches == 1, "%s: expected 1 mismatch, got %llu",
              soak_mode_name(m), (unsigned long long)r.mismatches);
        CHECK(r.detail_count == 1, "%s: expected 1 detail, got %zu",
              soak_mode_name(m), r.detail_count);
        if (r.detail_count >= 1) {
            CHECK(r.detail[0].offset == target * SOAK_BLOCK_BYTES,
                  "%s: offset 0x%llx, want 0x%llx", soak_mode_name(m),
                  (unsigned long long)r.detail[0].offset,
                  (unsigned long long)(target * SOAK_BLOCK_BYTES));
            CHECK((r.detail[0].expected ^ r.detail[0].got) == 0x01ULL,
                  "%s: xor 0x%llx, want 0x1", soak_mode_name(m),
                  (unsigned long long)(r.detail[0].expected ^ r.detail[0].got));
        }
        CHECK(r.first_error_us != UINT64_MAX,
              "%s: first error time not recorded", soak_mode_name(m));
    }

    free(buf);
}

/* Records the first few pass notifications from SOAK_MODE_ALL so the test can
 * assert the pattern cycle and the 1-based pass numbering. */
typedef struct {
    uint64_t passno[8];
    pattern_id pattern[8];
    size_t segment[8];
    size_t count;
} pass_log_ctx;

static void record_pass(void *opaque, size_t segment, uint64_t pass,
                        pattern_id id)
{
    pass_log_ctx *c = opaque;

    if (c->count < sizeof c->passno / sizeof c->passno[0]) {
        c->passno[c->count] = pass;
        c->pattern[c->count] = id;
        c->segment[c->count] = segment;
        c->count++;
    }
}

static void test_mode_all_cycle(void)
{
    unsigned char *buf = malloc(TEST_LEN);
    soak_options opts;
    soak_result r;
    pass_log_ctx pc;
    size_t i;

    if (buf == NULL) {
        CHECK(0, "malloc failed");
        return;
    }

    memset(buf, 0xA5, TEST_LEN);
    memset(&pc, 0, sizeof pc);
    memset(&opts, 0, sizeof opts);
    opts.deadline_us = DEADLINE_US;
    opts.on_pass = record_pass;
    opts.pass_ctx = &pc;

    CHECK(soak_run(buf, TEST_LEN, SOAK_MODE_ALL, 0x5EED, &opts, &r) == 0,
          "soak_run(all) failed");
    CHECK(r.mismatches == 0, "all: clean buffer reported %llu mismatches",
          (unsigned long long)r.mismatches);

    /* The deadline is long enough for several full passes over 64 KiB. */
    CHECK(r.passes >= PATTERN_COUNT, "all: expected >= %d full passes, got %llu",
          PATTERN_COUNT, (unsigned long long)r.passes);

    /* The first PATTERN_COUNT passes must be the four patterns in order, with
     * 1-based pass numbers. */
    CHECK(pc.count >= PATTERN_COUNT, "all: on_pass fired %zu times, want >= %d",
          pc.count, PATTERN_COUNT);
    for (i = 0; i < PATTERN_COUNT && i < pc.count; i++) {
        CHECK(pc.passno[i] == (uint64_t)(i + 1),
              "all: pass[%zu]=%llu, want %zu", i,
              (unsigned long long)pc.passno[i], i + 1);
        CHECK(pc.pattern[i] == (pattern_id)i,
              "all: pass[%zu] pattern=%s, want %s", i,
              pattern_name(pc.pattern[i]), pattern_name((pattern_id)i));
        CHECK(pc.segment[i] == 0, "all: pass[%zu] segment=%zu, want 0", i,
              pc.segment[i]);
    }

    free(buf);
}

static void test_multi_segment_clean(void)
{
    enum { SEGS = 3 };
    unsigned char *bufs[SEGS];
    size_t lens[SEGS];
    soak_result per[SEGS];
    soak_result total;
    soak_options opts;
    size_t s;

    memset(&opts, 0, sizeof opts);
    opts.deadline_us = DEADLINE_US;

    for (s = 0; s < SEGS; s++) {
        lens[s] = (size_t)(4u + s * 4u) * SOAK_BLOCK_BYTES;
        bufs[s] = malloc(lens[s]);
        if (bufs[s] == NULL) {
            CHECK(0, "malloc failed for segment %zu", s);
            while (s > 0) {
                free(bufs[--s]);
            }
            return;
        }
        memset(bufs[s], 0xA5, lens[s]);
    }

    CHECK(soak_run_segments((void *const *)bufs, lens, SEGS, SOAK_MODE_ALL,
                            0x5EED, &opts, &total, per) == 0,
          "multi-segment run failed");
    CHECK(total.mismatches == 0, "multi-segment clean run reported %llu",
          (unsigned long long)total.mismatches);
    CHECK(total.detail_count == 0, "multi-segment clean run recorded details");

    {
        uint64_t written = 0;
        uint64_t verified = 0;
        uint64_t passes = 0;

        for (s = 0; s < SEGS; s++) {
            CHECK(per[s].bytes_written > 0, "segment %zu wrote no bytes", s);
            CHECK(per[s].bytes_verified > 0, "segment %zu verified no bytes",
                  s);
            CHECK(per[s].mismatches == 0, "segment %zu reported %llu",
                  s, (unsigned long long)per[s].mismatches);
            CHECK(per[s].passes > 0, "segment %zu completed no pass", s);
            written += per[s].bytes_written;
            verified += per[s].bytes_verified;
            passes += per[s].passes;
        }
        CHECK(total.bytes_written == written,
              "aggregate written %llu, want %llu",
              (unsigned long long)total.bytes_written,
              (unsigned long long)written);
        CHECK(total.bytes_verified == verified,
              "aggregate verified %llu, want %llu",
              (unsigned long long)total.bytes_verified,
              (unsigned long long)verified);
        CHECK(total.passes == passes, "aggregate passes %llu, want %llu",
              (unsigned long long)total.passes,
              (unsigned long long)passes);
    }

    for (s = 0; s < SEGS; s++) {
        free(bufs[s]);
    }
}

static void test_multi_segment_corruption(void)
{
    enum { SEGS = 2 };
    unsigned char *bufs[SEGS];
    size_t lens[SEGS];
    soak_result per[SEGS];
    soak_result total;
    soak_options opts;
    inject_ctx ic;
    size_t s;

    for (s = 0; s < SEGS; s++) {
        lens[s] = TEST_LEN;
        bufs[s] = malloc(lens[s]);
        if (bufs[s] == NULL) {
            CHECK(0, "malloc failed");
            while (s > 0) {
                free(bufs[--s]);
            }
            return;
        }
        memset(bufs[s], 0xA5, lens[s]);
    }

    ic.target = 3;
    ic.fired = 0;
    ic.fires = 0;
    ic.max_fires = SEGS;
    memset(&opts, 0, sizeof opts);
    opts.deadline_us = DEADLINE_US;
    opts.before_verify = inject_flip;
    opts.hook_ctx = &ic;

    CHECK(soak_run_segments((void *const *)bufs, lens, SEGS,
                            SOAK_MODE_SEQUENTIAL, 0x5EED, &opts, &total,
                            per) == 0,
          "multi-segment corruption run failed");
    CHECK(ic.fired, "injection never fired");
    CHECK(total.mismatches == SEGS,
          "aggregate mismatches %llu, want %d",
          (unsigned long long)total.mismatches, SEGS);
    for (s = 0; s < SEGS; s++) {
        CHECK(per[s].mismatches == 1, "segment %zu mismatches %llu, want 1",
              s, (unsigned long long)per[s].mismatches);
    }
    CHECK(total.detail_count == SEGS,
          "aggregate detail cap/record count %zu, want %d",
          total.detail_count, SEGS);
    for (s = 0; s < total.detail_count; s++) {
        CHECK(total.detail[s].offset == 3u * SOAK_BLOCK_BYTES,
              "mismatch %zu offset 0x%llx, want 0x%llx", s,
              (unsigned long long)total.detail[s].offset,
              (unsigned long long)(3u * SOAK_BLOCK_BYTES));
    }

    for (s = 0; s < SEGS; s++) {
        free(bufs[s]);
    }
}

static void test_offset_rotation(void)
{
    CHECK(soak_offset_mib(2048, 0, 1024) == 0, "run_index=0 rotated");
    CHECK(soak_offset_mib(2048, 5, 0) == 0, "step=0 rotated");
    CHECK(soak_offset_mib(2048, 2, 1024) == 2048,
          "run_index=2 step=1024 gave %zu, want 2048",
          soak_offset_mib(2048, 2, 1024));
    CHECK(soak_offset_mib(2048, 1, 1024) == 1024,
          "run_index=1 step=1024 gave %zu, want 1024",
          soak_offset_mib(2048, 1, 1024));
    /* The prefix is clamped so segment + offset never exceeds 8192 MiB. */
    CHECK(soak_offset_mib(4096, 8, 1024) == 4096,
          "4096 MiB segment rotated to %zu, want 4096",
          soak_offset_mib(4096, 8, 1024));
    CHECK(soak_offset_mib(8192, 1, 1024) == 0,
          "a full-size segment rotated");
    /* An absurd run_index must not overflow the multiply. */
    CHECK(soak_offset_mib(2048, 1000000u, 4096) == 4096,
          "huge rotation gave %zu, want 4096",
          soak_offset_mib(2048, 1000000u, 4096));
    CHECK(soak_segment_alloc_mib(2048, 1024) == 3072,
          "alloc bytes for 2048+1024 not 3072");
    CHECK(soak_segment_alloc_mib(4096, 4096) == 8192,
          "alloc bytes for 4096+4096 not 8192");
    /* A refused rotated allocation falls back to 0; a successful one keeps
     * the rotation. */
    CHECK(soak_offset_used(2048, 1) == 2048,
          "successful rotation was discarded");
    CHECK(soak_offset_used(2048, 0) == 0,
          "failed rotation did not fall back to offset 0");
}

static void test_pool_selection(void)
{
    soak_config cfg;

    CHECK(strcmp(soak_pool_name(SOAK_POOL_DIRECT), "direct") == 0,
          "direct pool name got '%s'", soak_pool_name(SOAK_POOL_DIRECT));
    CHECK(strcmp(soak_pool_name(SOAK_POOL_FLEXIBLE), "flexible") == 0,
          "flexible pool name got '%s'", soak_pool_name(SOAK_POOL_FLEXIBLE));

    soak_config_init(&cfg);
    CHECK(cfg.pool == SOAK_POOL_DIRECT, "default pool is not direct");
    CHECK(cfg.chunk_mib == 256u, "default chunk_mib %zu, want 256",
          cfg.chunk_mib);
    CHECK(soak_config_parse_line(&cfg, "pool=flexible",
                                 strlen("pool=flexible")) == 0,
          "pool=flexible rejected");
    CHECK(cfg.pool == SOAK_POOL_FLEXIBLE, "pool=flexible did not apply");
    CHECK(soak_config_parse_line(&cfg, "pool=direct",
                                 strlen("pool=direct")) == 0,
          "pool=direct rejected");
    CHECK(cfg.pool == SOAK_POOL_DIRECT, "pool=direct did not apply");
    CHECK(soak_config_parse_line(&cfg, "pool=pooled",
                                 strlen("pool=pooled")) == -1,
          "garbage pool not rejected");
    CHECK(cfg.pool == SOAK_POOL_DIRECT, "garbage pool changed the selection");
}

static void test_chunk_clamp_and_arithmetic(void)
{
    soak_config cfg;

    soak_config_init(&cfg);
    CHECK(soak_config_parse_line(&cfg, "chunk_mib=0",
                                 strlen("chunk_mib=0")) == 0,
          "chunk_mib=0 rejected");
    CHECK(cfg.chunk_mib == SOAK_CONFIG_CHUNK_MIB_MIN,
          "chunk_mib=0 clamped to %zu, want %u", cfg.chunk_mib,
          SOAK_CONFIG_CHUNK_MIB_MIN);
    CHECK(soak_config_parse_line(&cfg, "chunk_mib=15",
                                 strlen("chunk_mib=15")) == 0,
          "chunk_mib=15 rejected");
    CHECK(cfg.chunk_mib == SOAK_CONFIG_CHUNK_MIB_MIN,
          "chunk_mib=15 clamped to %zu, want %u", cfg.chunk_mib,
          SOAK_CONFIG_CHUNK_MIB_MIN);
    CHECK(soak_config_parse_line(&cfg, "chunk_mib=99999",
                                 strlen("chunk_mib=99999")) == 0,
          "chunk_mib huge rejected");
    CHECK(cfg.chunk_mib == SOAK_CONFIG_CHUNK_MIB_MAX,
          "chunk_mib huge clamped to %zu, want %u", cfg.chunk_mib,
          SOAK_CONFIG_CHUNK_MIB_MAX);
    CHECK(soak_config_parse_line(&cfg, "chunk_mib=-1",
                                 strlen("chunk_mib=-1")) == -1,
          "chunk_mib=-1 not rejected");

    CHECK(soak_requested_mib(0, 256) == 0, "zero chunks requested memory");
    CHECK(soak_requested_mib(1, 256) == 256, "one 256 MiB chunk not 256");
    CHECK(soak_requested_mib(8, 1024) == 8192,
          "8 x 1024 MiB chunks not 8192");
}

typedef struct {
    int map_calls;
    int fail_at;      /* 1-based mapping call that is refused, 0 = none */
    int release_calls;
    int release_fail_at;
    size_t last_bytes;
} chunk_fake;

static int fake_map(void *ctx, size_t bytes, void **out)
{
    chunk_fake *f = ctx;

    f->map_calls++;
    f->last_bytes = bytes;
    if (f->map_calls == f->fail_at) {
        *out = NULL;
        return (int)0x8002000cu;
    }
    *out = (void *)(uintptr_t)(0x1000u * (unsigned)f->map_calls);
    return 0;
}

static int fake_release(void *ctx, void *addr, size_t bytes)
{
    chunk_fake *f = ctx;

    (void)addr;
    (void)bytes;
    f->release_calls++;
    return f->release_calls == f->release_fail_at ? -1 : 0;
}

static uint64_t fake_now(void *ctx)
{
    return *(const uint64_t *)ctx;
}

static void test_flexible_partial_failure_and_release(void)
{
    soak_chunk chunks[SOAK_MAX_SEGMENTS];
    soak_chunk_tally tally;
    soak_chunk_ops ops;
    chunk_fake fake;
    size_t i;

    memset(&fake, 0, sizeof fake);
    fake.fail_at = 3;
    fake.release_fail_at = 2;
    memset(&ops, 0, sizeof ops);
    ops.ctx = &fake;
    ops.map = fake_map;
    ops.release = fake_release;
    ops.segments = 4;
    ops.chunk_mib = 256;

    soak_chunk_tally_init(&tally);
    CHECK(soak_chunks_alloc(&ops, chunks, SOAK_MAX_SEGMENTS, &tally) == 0,
          "flexible allocation failed");
    CHECK(fake.map_calls == 3, "mapping attempted %d times, want 3",
          fake.map_calls);
    CHECK(fake.last_bytes == (size_t)256u * 1024u * 1024u,
          "mapping requested %zu bytes, want 256 MiB", fake.last_bytes);
    CHECK(tally.attempted == 3, "attempted %zu, want 3", tally.attempted);
    CHECK(tally.obtained == 2, "obtained %zu, want 2", tally.obtained);
    CHECK(tally.failed == 1, "failed %zu, want 1", tally.failed);
    CHECK(tally.obtained_mib == 512, "obtained_mib %llu, want 512",
          (unsigned long long)tally.obtained_mib);
    CHECK(chunks[2].addr == NULL && chunks[2].map_rc == 0x8002000cu,
          "refused chunk did not keep its code");
    CHECK(chunks[3].addr == NULL && chunks[3].map_rc == 0xffffffffu,
          "untried chunk was not left empty");

    soak_chunks_release(&ops, chunks, tally.attempted, &tally);
    CHECK(fake.release_calls == 2, "release called %d times, want 2",
          fake.release_calls);
    CHECK(tally.released == 1, "released %zu, want 1", tally.released);
    CHECK(tally.release_failed == 1, "release_failed %zu, want 1",
          tally.release_failed);
    CHECK(tally.released_mib == 512, "released_mib %llu, want 512",
          (unsigned long long)tally.released_mib);
    for (i = 0; i < 2; i++) {
        CHECK(chunks[i].released, "chunk %zu was not marked released", i);
    }

    /* A second call must not release anything twice. */
    soak_chunks_release(&ops, chunks, tally.attempted, &tally);
    CHECK(fake.release_calls == 2, "second release called the mapper again");
}

static void test_flexible_deadline(void)
{
    soak_chunk chunks[SOAK_MAX_SEGMENTS];
    soak_chunk_tally tally;
    soak_chunk_ops ops;
    chunk_fake fake;
    uint64_t now = 100;

    memset(&fake, 0, sizeof fake);
    memset(&ops, 0, sizeof ops);
    ops.ctx = &now; /* fake_now reads a uint64_t; map is never reached */
    ops.map = fake_map;
    ops.release = fake_release;
    ops.deadline_us = 50;
    ops.now_us = fake_now;
    ops.segments = 4;
    ops.chunk_mib = 256;

    soak_chunk_tally_init(&tally);
    CHECK(soak_chunks_alloc(&ops, chunks, SOAK_MAX_SEGMENTS, &tally) == 0,
          "deadline allocation failed");
    CHECK(tally.attempted == 0,
          "deadline passed but %zu chunks were attempted", tally.attempted);
}

static void test_summary_carries_coverage(void)
{
    soak_summary s;
    soak_result r;
    char line[512];

    memset(&s, 0, sizeof s);
    s.mode = SOAK_MODE_ALL;
    s.pool = SOAK_POOL_FLEXIBLE;
    s.segments_requested = 4;
    s.segments_obtained = 2;
    s.requested_mib = 8192;
    s.obtained_mib = 4096;
    s.bytes_written = 4096ull * 1024ull * 1024ull;
    s.seconds = 60;
    s.throughput_mib_s = 68;

    CHECK(soak_format_summary(line, sizeof line, &s) > 0,
          "summary formatting failed");
    CHECK(strstr(line, "pool=flexible") != NULL,
          "summary lost the flexible pool name: %s", line);
    CHECK(strstr(line, "coverage_mib=4096") != NULL,
          "summary lost coverage_mib: %s", line);
    CHECK(strstr(line, "coverage_pct=25.0") != NULL,
          "summary lost coverage_pct: %s", line);
    CHECK(strstr(line, "segments=2/4") != NULL,
          "summary lost the partial segment count: %s", line);

    /* A run that obtained nothing still states its coverage. */
    memset(&s, 0, sizeof s);
    s.mode = SOAK_MODE_MIXED;
    s.segments_requested = 2;
    s.requested_mib = 4096;
    CHECK(soak_format_summary(line, sizeof line, &s) > 0,
          "zero-coverage summary formatting failed");
    CHECK(strstr(line, "coverage_mib=0") != NULL,
          "zero-coverage summary lost coverage_mib: %s", line);
    CHECK(strstr(line, "coverage_pct=0.0") != NULL,
          "zero-coverage summary lost coverage_pct: %s", line);

    memset(&r, 0, sizeof r);
    r.first_error_us = UINT64_MAX;
    CHECK(soak_format_segment(line, sizeof line, 1, 0xffffffffu, 0, 1024,
                              &r) > 0,
          "failed-segment formatting failed");
    CHECK(strstr(line, "segment=1") != NULL &&
              strstr(line, "alloc=0xffffffff") != NULL &&
              strstr(line, "obtained_mib=0") != NULL,
          "failed-segment record omitted its refusal: %s", line);

    CHECK(soak_format_chunk(line, sizeof line, 2, 0x8002000cu, 0, &r) > 0,
          "failed-chunk formatting failed");
    CHECK(strstr(line, "chunk=2") != NULL &&
              strstr(line, "alloc=0x8002000c") != NULL &&
              strstr(line, "obtained_mib=0") != NULL,
          "failed-chunk record omitted its refusal: %s", line);
    r.bytes_written = 256ull * 1024ull * 1024ull;
    r.bytes_verified = r.bytes_written;
    r.passes = 3;
    CHECK(soak_format_chunk(line, sizeof line, 0, 0, 256, &r) > 0,
          "clean-chunk formatting failed");
    CHECK(strstr(line, "chunk=0") != NULL &&
              strstr(line, "obtained_mib=256") != NULL &&
              strstr(line, "pass=3") != NULL,
          "clean-chunk record lost its values: %s", line);
}

static void test_partial_allocation_tally(void)
{
    coverage_tally t;

    coverage_init(&t);
    coverage_note(&t, 1, 2048);
    coverage_note(&t, 0, 2048);
    coverage_note(&t, 1, 2048);
    CHECK(t.requested == 3, "requested %zu, want 3", t.requested);
    CHECK(t.obtained == 2, "obtained %zu, want 2", t.obtained);
    CHECK(t.obtained_mib == 4096, "obtained_mib %llu, want 4096",
          (unsigned long long)t.obtained_mib);
    CHECK(coverage_pct_tenths(t.obtained_mib, COVERAGE_RAM_TOTAL_MIB) == 250,
          "4096/16384 is not 25.0%%");
}

static void test_shuffle_permutation(void)
{
    enum { N = 64 };
    size_t order[N];
    unsigned char seen[N];
    size_t i;
    unsigned s;

    for (s = 0; s < 8; s++) {
        memset(seen, 0, sizeof seen);
        soak_shuffle(order, N, 0x5EED + s);
        for (i = 0; i < N; i++) {
            CHECK(order[i] < N, "seed %u: order[%zu]=%zu out of range",
                  s, i, order[i]);
            CHECK(seen[order[i]] == 0, "seed %u: block %zu visited twice",
                  s, order[i]);
            seen[order[i]] = 1;
        }
        for (i = 0; i < N; i++) {
            CHECK(seen[i] == 1, "seed %u: block %zu never visited", s, i);
        }
    }
}

static void test_shuffle_edges(void)
{
    size_t one[1];
    size_t zero[1];

    soak_shuffle(one, 1, 7);
    CHECK(one[0] == 0, "single-block shuffle gave %zu", one[0]);

    soak_shuffle(zero, 0, 7); /* no blocks: must be a no-op */
}

static void test_mode_name(void)
{
    CHECK(strcmp(soak_mode_name(SOAK_MODE_SEQUENTIAL), "sequential") == 0,
          "sequential name got '%s'", soak_mode_name(SOAK_MODE_SEQUENTIAL));
    CHECK(strcmp(soak_mode_name(SOAK_MODE_RANDOM), "random") == 0,
          "random name got '%s'", soak_mode_name(SOAK_MODE_RANDOM));
    CHECK(strcmp(soak_mode_name(SOAK_MODE_MIXED), "mixed") == 0,
          "mixed name got '%s'", soak_mode_name(SOAK_MODE_MIXED));
    CHECK(strcmp(soak_mode_name(SOAK_MODE_ALL), "all") == 0,
          "all name got '%s'", soak_mode_name(SOAK_MODE_ALL));
}

static void test_config_defaults(void)
{
    soak_config cfg;

    soak_config_init(&cfg);
    CHECK(cfg.segments == 1u, "default segments %zu, want 1", cfg.segments);
    CHECK(cfg.segment_mib == 2048u, "default segment_mib %zu, want 2048",
          cfg.segment_mib);
    CHECK(cfg.offset_step_mib == 0u, "default offset_step_mib %zu, want 0",
          cfg.offset_step_mib);
    CHECK(cfg.run_index == 0u, "default run_index %u, want 0", cfg.run_index);
    CHECK(cfg.seconds == 60u, "default seconds %u, want 60", cfg.seconds);
    CHECK(cfg.mode == SOAK_MODE_MIXED, "default mode is not mixed");
    CHECK(cfg.tick_s == 1u, "default tick_s %u, want 1", cfg.tick_s);
    CHECK(cfg.seed == 24242ull, "default seed %llu, want 24242",
          (unsigned long long)cfg.seed);
    CHECK(cfg.log_mode == PROBE_LOG_MODE_APPEND,
          "default log_mode is not append (the #31 decision)");
}

static void test_config_parse(void)
{
    soak_config cfg;

    soak_config_init(&cfg);
    CHECK(soak_config_parse_line(&cfg, "segments=4",
                                 strlen("segments=4")) == 0,
          "segments=4 rejected");
    CHECK(soak_config_parse_line(&cfg, "segment_mib=1024",
                                 strlen("segment_mib=1024")) == 0,
          "segment_mib=1024 rejected");
    CHECK(soak_config_parse_line(&cfg, "offset_step_mib=512",
                                 strlen("offset_step_mib=512")) == 0,
          "offset_step_mib=512 rejected");
    CHECK(soak_config_parse_line(&cfg, "run_index=3",
                                 strlen("run_index=3")) == 0,
          "run_index=3 rejected");
    CHECK(soak_config_parse_line(&cfg, "seconds=120",
                                 strlen("seconds=120")) == 0,
          "seconds=120 rejected");
    CHECK(soak_config_parse_line(&cfg, "mode=random",
                                 strlen("mode=random")) == 0,
          "mode=random rejected");
    CHECK(soak_config_parse_line(&cfg, "tick_s=60",
                                 strlen("tick_s=60")) == 0,
          "tick_s=60 rejected");
    CHECK(soak_config_parse_line(&cfg, "seed=999", strlen("seed=999")) == 0,
          "seed=999 rejected");
    CHECK(soak_config_parse_line(&cfg, "log_mode=truncate",
                                 strlen("log_mode=truncate")) == 0,
          "log_mode=truncate rejected");
    CHECK(cfg.segments == 4u, "segments %zu, want 4", cfg.segments);
    CHECK(cfg.segment_mib == 1024u, "segment_mib %zu, want 1024",
          cfg.segment_mib);
    CHECK(cfg.offset_step_mib == 512u, "offset_step_mib %zu, want 512",
          cfg.offset_step_mib);
    CHECK(cfg.run_index == 3u, "run_index %u, want 3", cfg.run_index);
    CHECK(cfg.seconds == 120u, "seconds %u, want 120", cfg.seconds);
    CHECK(cfg.mode == SOAK_MODE_RANDOM, "mode not random");
    CHECK(cfg.tick_s == 60u, "tick_s %u, want 60", cfg.tick_s);
    CHECK(cfg.seed == 999ull, "seed %llu, want 999",
          (unsigned long long)cfg.seed);
    CHECK(cfg.log_mode == PROBE_LOG_MODE_TRUNCATE,
          "log_mode=truncate did not put the parser in truncate mode");

    /* Pre-#56 profiles still speak size_mib; it means segment_mib. */
    CHECK(soak_config_parse_line(&cfg, "size_mib=768",
                                 strlen("size_mib=768")) == 0,
          "size_mib alias rejected");
    CHECK(cfg.segment_mib == 768u, "size_mib alias set %zu, want 768",
          cfg.segment_mib);

    CHECK(soak_config_parse_line(&cfg, "log_mode=append",
                                 strlen("log_mode=append")) == 0,
          "log_mode=append rejected");
    CHECK(cfg.log_mode == PROBE_LOG_MODE_APPEND,
          "log_mode=append did not put the parser in append mode");

    CHECK(soak_config_parse_line(&cfg, "mode=sequential",
                                 strlen("mode=sequential")) == 0,
          "mode=sequential rejected");
    CHECK(cfg.mode == SOAK_MODE_SEQUENTIAL, "mode not sequential");
    CHECK(soak_config_parse_line(&cfg, "mode=mixed", strlen("mode=mixed")) == 0,
          "mode=mixed rejected");
    CHECK(cfg.mode == SOAK_MODE_MIXED, "mode not mixed");
    CHECK(soak_config_parse_line(&cfg, "mode=all", strlen("mode=all")) == 0,
          "mode=all rejected");
    CHECK(cfg.mode == SOAK_MODE_ALL, "mode not all");
}

static void test_config_rejects(void)
{
    static const char *lines[] = {
        "segments=abc",
        "segments=",
        "segment_mib=abc",
        "segment_mib=-1",
        "size_mib=abc",
        "size_mib=-1",
        "offset_step_mib=abc",
        "offset_step_mib=",
        "run_index=abc",
        "run_index=-1",
        "seconds=",
        "seconds=3601x",
        "mode=backwards",
        "mode=rand0m",
        "tick_s=",
        "tick_s=abc",
        "seed=",
        "seed=12x",
        "log_mode=truncated",
        "log_mode=",
        "log_mode=rewrite",
    };
    soak_config cfg;
    size_t i;

    soak_config_init(&cfg);
    for (i = 0; i < sizeof lines / sizeof lines[0]; i++) {
        CHECK(soak_config_parse_line(&cfg, lines[i], strlen(lines[i])) == -1,
              "garbage line '%s' should be rejected", lines[i]);
    }
    CHECK(cfg.segments == 1u && cfg.segment_mib == 2048u &&
          cfg.offset_step_mib == 0u && cfg.run_index == 0u &&
          cfg.seconds == 60u && cfg.mode == SOAK_MODE_MIXED &&
          cfg.tick_s == 1u && cfg.seed == 24242ull &&
          cfg.log_mode == PROBE_LOG_MODE_APPEND,
          "rejection changed a field");
}

static void test_config_clamp(void)
{
    soak_config cfg;

    soak_config_init(&cfg);
    CHECK(soak_config_parse_line(&cfg, "segments=0",
                                 strlen("segments=0")) == 0,
          "segments=0 rejected");
    CHECK(cfg.segments == SOAK_CONFIG_SEGMENTS_MIN,
          "segments=0 clamped to %u, got %zu", SOAK_CONFIG_SEGMENTS_MIN,
          cfg.segments);
    CHECK(soak_config_parse_line(&cfg, "segments=99",
                                 strlen("segments=99")) == 0,
          "segments=99 rejected");
    CHECK(cfg.segments == SOAK_CONFIG_SEGMENTS_MAX,
          "segments=99 clamped to %u, got %zu", SOAK_CONFIG_SEGMENTS_MAX,
          cfg.segments);

    soak_config_init(&cfg);
    CHECK(soak_config_parse_line(&cfg, "segment_mib=0",
                                 strlen("segment_mib=0")) == 0,
          "segment_mib=0 rejected");
    CHECK(cfg.segment_mib == SOAK_CONFIG_SEGMENT_MIB_MIN,
          "segment_mib=0 clamped to %u, got %zu",
          SOAK_CONFIG_SEGMENT_MIB_MIN, cfg.segment_mib);
    CHECK(soak_config_parse_line(&cfg, "segment_mib=999999",
                                 strlen("segment_mib=999999")) == 0,
          "segment_mib huge rejected");
    CHECK(cfg.segment_mib == SOAK_CONFIG_SEGMENT_MIB_MAX,
          "segment_mib huge clamped to %u, got %zu",
          SOAK_CONFIG_SEGMENT_MIB_MAX, cfg.segment_mib);

    soak_config_init(&cfg);
    CHECK(soak_config_parse_line(&cfg, "offset_step_mib=999999",
                                 strlen("offset_step_mib=999999")) == 0,
          "offset_step_mib huge rejected");
    CHECK(cfg.offset_step_mib == SOAK_CONFIG_OFFSET_STEP_MIB_MAX,
          "offset_step_mib huge clamped to %u, got %zu",
          SOAK_CONFIG_OFFSET_STEP_MIB_MAX, cfg.offset_step_mib);

    soak_config_init(&cfg);
    CHECK(soak_config_parse_line(&cfg, "run_index=99999999",
                                 strlen("run_index=99999999")) == 0,
          "run_index huge rejected");
    CHECK(cfg.run_index == SOAK_CONFIG_RUN_INDEX_MAX,
          "run_index huge clamped to %u, got %u", SOAK_CONFIG_RUN_INDEX_MAX,
          cfg.run_index);

    soak_config_init(&cfg);
    CHECK(soak_config_parse_line(&cfg, "size_mib=999999",
                                 strlen("size_mib=999999")) == 0,
          "size_mib huge rejected");
    CHECK(cfg.segment_mib == SOAK_CONFIG_SEGMENT_MIB_MAX,
          "size_mib alias huge clamped to %u, got %zu",
          SOAK_CONFIG_SEGMENT_MIB_MAX, cfg.segment_mib);

    soak_config_init(&cfg);
    CHECK(soak_config_parse_line(&cfg, "seconds=0", strlen("seconds=0")) == 0,
          "seconds=0 rejected");
    CHECK(cfg.seconds == SOAK_CONFIG_SECONDS_MIN,
          "seconds=0 clamped to %u, got %u", SOAK_CONFIG_SECONDS_MIN,
          cfg.seconds);
    CHECK(soak_config_parse_line(&cfg, "seconds=999999",
                                 strlen("seconds=999999")) == 0,
          "seconds huge rejected");
    CHECK(cfg.seconds == SOAK_CONFIG_SECONDS_MAX,
          "seconds huge clamped to %u, got %u", SOAK_CONFIG_SECONDS_MAX,
          cfg.seconds);

    soak_config_init(&cfg);
    CHECK(soak_config_parse_line(&cfg, "tick_s=0", strlen("tick_s=0")) == 0,
          "tick_s=0 rejected");
    CHECK(cfg.tick_s == SOAK_CONFIG_TICK_S_MIN,
          "tick_s=0 clamped to %u, got %u", SOAK_CONFIG_TICK_S_MIN,
          cfg.tick_s);
    CHECK(soak_config_parse_line(&cfg, "tick_s=999999",
                                 strlen("tick_s=999999")) == 0,
          "tick_s huge rejected");
    CHECK(cfg.tick_s == SOAK_CONFIG_TICK_S_MAX,
          "tick_s huge clamped to %u, got %u", SOAK_CONFIG_TICK_S_MAX,
          cfg.tick_s);
}

static void test_config_load(void)
{
    char tmpl[] = "/tmp/ram-soak-config-XXXXXX";
    const char *body =
        "segments=3\n"
        "segment_mib=512\n"
        "offset_step_mib=256\n"
        "run_index=2\n"
        "seconds=30\n"
        "mode=all\n"
        "tick_s=15\n"
        "seed=4242\n"
        "log_mode=truncate\n"
        "mode=sideways\n";
    int fd = mkstemp(tmpl);
    FILE *f;
    soak_config cfg;
    size_t rejected = 0;

    if (fd < 0) {
        CHECK(0, "mkstemp failed");
        return;
    }
    close(fd);

    f = fopen(tmpl, "w");
    if (f == NULL) {
        CHECK(0, "fopen %s failed", tmpl);
        unlink(tmpl);
        return;
    }
    CHECK(fputs(body, f) >= 0, "fputs to %s failed", tmpl);
    fclose(f);

    soak_config_init(&cfg);
    CHECK(soak_config_load(&cfg, tmpl, &rejected) == 0,
          "load of %s failed", tmpl);
    CHECK(rejected == 1u, "expected 1 rejected line, got %zu", rejected);
    CHECK(cfg.segments == 3u, "segments %zu, want 3", cfg.segments);
    CHECK(cfg.segment_mib == 512u, "segment_mib %zu, want 512",
          cfg.segment_mib);
    CHECK(cfg.offset_step_mib == 256u, "offset_step_mib %zu, want 256",
          cfg.offset_step_mib);
    CHECK(cfg.run_index == 2u, "run_index %u, want 2", cfg.run_index);
    CHECK(cfg.seconds == 30u, "seconds %u, want 30", cfg.seconds);
    CHECK(cfg.mode == SOAK_MODE_ALL, "mode not all");
    CHECK(cfg.tick_s == 15u, "tick_s %u, want 15", cfg.tick_s);
    CHECK(cfg.seed == 4242ull, "seed %llu, want 4242",
          (unsigned long long)cfg.seed);
    CHECK(cfg.log_mode == PROBE_LOG_MODE_TRUNCATE,
          "loaded log_mode is not truncate");

    unlink(tmpl);
}

int main(void)
{
    test_clean_every_mode();
    test_corruption_every_mode();
    test_mode_all_cycle();
    test_multi_segment_clean();
    test_multi_segment_corruption();
    test_offset_rotation();
    test_pool_selection();
    test_chunk_clamp_and_arithmetic();
    test_flexible_partial_failure_and_release();
    test_flexible_deadline();
    test_summary_carries_coverage();
    test_partial_allocation_tally();
    test_shuffle_permutation();
    test_shuffle_edges();
    test_mode_name();
    test_config_defaults();
    test_config_parse();
    test_config_rejects();
    test_config_clamp();
    test_config_load();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("ram-soak: soak + config OK\n");
    return 0;
}
