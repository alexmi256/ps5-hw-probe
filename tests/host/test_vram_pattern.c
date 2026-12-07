/*
 * Host tests for payloads/vram-pattern/src/vram.c (the GPU pattern, the CPU
 * prefill and the mismatch verifier) and src/config.c (the parser).
 *
 * The verifier decides what a run actually proves — that the GPU wrote every
 * word, and exactly which words it did not — so it is pinned here before the
 * payload ever runs. All of it runs without a console, so it is part of
 * `make check`. The shader toolchain (llvm-mc-18) is never touched here.
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../payloads/vram-pattern/src/config.h"
#include "../../payloads/vram-pattern/src/soak.h"
#include "../../payloads/vram-pattern/src/vram.h"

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

static void put32(void *buf, size_t off, uint32_t v)
{
    memcpy((unsigned char *)buf + off, &v, sizeof v);
}

static uint32_t get32(const void *buf, size_t off)
{
    uint32_t v;

    memcpy(&v, (const unsigned char *)buf + off, sizeof v);
    return v;
}

/* ---- pattern ---- */

static void test_fill_seed(void)
{
    CHECK(vram_fill_seed(24242ull) == vram_fill_seed(24242ull),
          "fill seed not deterministic");
    CHECK(vram_fill_seed(24242ull) != vram_fill_seed(24243ull),
          "fill seed not seed-sensitive");
    CHECK(vram_fill_seed(0ull) == vram_fill_seed(0ull),
          "fill seed(0) not deterministic");
}

static void test_dispatch_seed_rotation(void)
{
    const uint64_t seed = 24242ull;
    const uint32_t base = vram_fill_seed(seed);
    unsigned i;

    CHECK(vram_dispatch_seed(seed, 0) == base,
          "dispatch 0 seed 0x%08x, want base 0x%08x",
          (unsigned)vram_dispatch_seed(seed, 0), (unsigned)base);
    for (i = 1; i < 16; i++) {
        CHECK(vram_dispatch_seed(seed, i) == base + i,
              "dispatch %u seed 0x%08x, want 0x%08x", i,
              (unsigned)vram_dispatch_seed(seed, i), (unsigned)(base + i));
        CHECK(vram_dispatch_seed(seed, i) !=
                  vram_dispatch_seed(seed, i - 1u),
              "dispatch %u did not rotate the seed", i);
    }
    /* The rotation is 32-bit like the shader's user data. */
    CHECK(vram_dispatch_seed(seed, UINT64_C(0xffffffff)) == base - 1u,
          "seed did not wrap at UINT32_MAX");
    CHECK(vram_dispatch_seed(seed, UINT64_C(0x100000000)) == base,
          "seed did not wrap at 2^32 dispatches");
}

static void test_fill_word(void)
{
    const uint32_t seed = 0x13579bdfu;

    CHECK(vram_fill_word(seed, 0u) == seed, "word 0 is not the seed");
    CHECK(vram_fill_word(seed, 1u) == seed + 1u, "word 1 is not seed+1");
    CHECK(vram_fill_word(seed, 63u) == seed + 63u, "word 63 is not seed+63");
    /* 32-bit wrap, exactly what the shader's v_add_nc_u32 does. */
    CHECK(vram_fill_word(0xffffffffu, 1u) == 0u, "word did not wrap at 2^32");
    CHECK(vram_fill_word(0xfffffff0u, 32u) == 0x10u,
          "word did not wrap at 2^32 from a distant seed");
}

static void test_prefill_is_complement(void)
{
    const uint32_t seed = 0xdeadbeefu;
    size_t i;

    for (i = 0; i < 64; i++) {
        CHECK(vram_prefill_word(seed, i) == ~vram_fill_word(seed, i),
              "prefill word %zu is not the complement of the expected word",
              i);
    }
}

/* ---- verifier ---- */

static unsigned char *make_filled(size_t bytes, uint32_t seed)
{
    unsigned char *buf = malloc(bytes);

    CHECK(buf != NULL, "malloc(%zu) failed", bytes);
    if (buf != NULL) {
        vram_prefill(buf, bytes, seed);
        /* simulate a fully-successful GPU */
        {
            size_t off;

            for (off = 0; off + 4u <= bytes; off += 4u) {
                put32(buf, off, vram_fill_word(seed, off / 4u));
            }
        }
    }
    return buf;
}

static void test_verify_clean(void)
{
    const size_t bytes = 4096u;
    const uint32_t seed = 0x5a5a5a5au;
    unsigned char *buf = make_filled(bytes, seed);
    vram_verify_result ver;

    if (buf == NULL) {
        return;
    }

    vram_verify_fill(buf, bytes, seed, &ver);
    CHECK(ver.checked == bytes / 4u, "checked %zu, want %zu", ver.checked,
          bytes / 4u);
    CHECK(ver.mismatches == 0u, "mismatches %zu, want 0", ver.mismatches);
    CHECK(ver.bad_count == 0u, "bad_count %zu, want 0", ver.bad_count);

    free(buf);
}

static void test_verify_untouched_region(void)
{
    const size_t bytes = 4096u;
    const uint32_t seed = 0x01020304u;
    unsigned char *buf = malloc(bytes);
    vram_verify_result ver;

    CHECK(buf != NULL, "malloc failed");
    if (buf == NULL) {
        return;
    }

    /* A GPU that did nothing leaves the CPU prefill in place: every word must
     * be reported, not just some. */
    vram_prefill(buf, bytes, seed);
    vram_verify_fill(buf, bytes, seed, &ver);

    CHECK(ver.checked == bytes / 4u, "checked %zu, want %zu", ver.checked,
          bytes / 4u);
    CHECK(ver.mismatches == bytes / 4u,
          "mismatches %zu, want every word (%zu)", ver.mismatches, bytes / 4u);
    CHECK(ver.bad_count == VRAM_MAX_BAD, "bad_count %zu, want %u",
          ver.bad_count, (unsigned)VRAM_MAX_BAD);
    CHECK(ver.bad[0].offset == 0u, "first bad offset %zu, want 0",
          ver.bad[0].offset);
    CHECK(ver.bad[0].expected == vram_fill_word(seed, 0u),
          "first expected 0x%08x, want 0x%08x", (unsigned)ver.bad[0].expected,
          (unsigned)vram_fill_word(seed, 0u));
    CHECK(ver.bad[0].got == vram_prefill_word(seed, 0u),
          "first got 0x%08x, want the prefill 0x%08x",
          (unsigned)ver.bad[0].got, (unsigned)vram_prefill_word(seed, 0u));

    free(buf);
}

static void test_verify_bad_offsets(void)
{
    const size_t bytes = 4096u;
    const uint32_t seed = 0x0badf00du;
    const size_t bad_offsets[] = {0u, 1024u, 4092u};
    unsigned char *buf = make_filled(bytes, seed);
    vram_verify_result ver;
    size_t i;

    if (buf == NULL) {
        return;
    }

    for (i = 0; i < sizeof bad_offsets / sizeof bad_offsets[0]; i++) {
        uint32_t got = get32(buf, bad_offsets[i]) ^ 0x1u;

        put32(buf, bad_offsets[i], got);
    }

    vram_verify_fill(buf, bytes, seed, &ver);

    CHECK(ver.mismatches == 3u, "mismatches %zu, want 3", ver.mismatches);
    CHECK(ver.bad_count == 3u, "bad_count %zu, want 3", ver.bad_count);
    for (i = 0; i < ver.bad_count && i < 3u; i++) {
        CHECK(ver.bad[i].offset == bad_offsets[i],
              "bad[%zu] offset 0x%lx, want 0x%lx", i,
              (unsigned long)ver.bad[i].offset,
              (unsigned long)bad_offsets[i]);
        CHECK(ver.bad[i].expected ==
                  vram_fill_word(seed, bad_offsets[i] / 4u),
              "bad[%zu] expected 0x%08x, want 0x%08x", i,
              (unsigned)ver.bad[i].expected,
              (unsigned)vram_fill_word(seed, bad_offsets[i] / 4u));
        CHECK(ver.bad[i].got ==
                  (vram_fill_word(seed, bad_offsets[i] / 4u) ^ 0x1u),
              "bad[%zu] got 0x%08x, want the corrupted value", i,
              (unsigned)ver.bad[i].got);
    }

    free(buf);
}

static void test_verify_caps_detail(void)
{
    const size_t bytes = 4096u;
    const uint32_t seed = 0x12345678u;
    unsigned char *buf = make_filled(bytes, seed);
    vram_verify_result ver;
    size_t i;

    if (buf == NULL) {
        return;
    }

    /* Corrupt 12 words but keep only the first VRAM_MAX_BAD (8) as detail. */
    for (i = 0; i < 12u; i++) {
        size_t off = i * 4u;

        put32(buf, off, get32(buf, off) ^ 0xffffffffu);
    }

    vram_verify_fill(buf, bytes, seed, &ver);

    CHECK(ver.mismatches == 12u, "mismatches %zu, want 12", ver.mismatches);
    CHECK(ver.bad_count == VRAM_MAX_BAD, "bad_count %zu, want %u",
          ver.bad_count, (unsigned)VRAM_MAX_BAD);
    for (i = 0; i < VRAM_MAX_BAD; i++) {
        CHECK(ver.bad[i].offset == i * 4u,
              "bad[%zu] offset 0x%lx, want 0x%lx", i,
              (unsigned long)ver.bad[i].offset, (unsigned long)(i * 4u));
    }

    free(buf);
}

static void test_verify_partial_write(void)
{
    const size_t bytes = 4096u;
    const uint32_t seed = 0x77aa77aau;
    unsigned char *buf = malloc(bytes);
    vram_verify_result ver;

    CHECK(buf != NULL, "malloc failed");
    if (buf == NULL) {
        return;
    }

    /* The GPU covered only the first half: the second half must be reported as
     * untouched, with the first bad offset exactly at the boundary. */
    vram_prefill(buf, bytes, seed);
    {
        size_t off;

        for (off = 0; off < bytes / 2u; off += 4u) {
            put32(buf, off, vram_fill_word(seed, off / 4u));
        }
    }
    vram_verify_fill(buf, bytes, seed, &ver);

    CHECK(ver.mismatches == bytes / 8u, "mismatches %zu, want %zu",
          ver.mismatches, bytes / 8u);
    CHECK(ver.bad_count == VRAM_MAX_BAD, "bad_count %zu, want %u",
          ver.bad_count, (unsigned)VRAM_MAX_BAD);
    CHECK(ver.bad[0].offset == bytes / 2u, "first bad offset 0x%lx, want 0x%lx",
          (unsigned long)ver.bad[0].offset, (unsigned long)(bytes / 2u));

    free(buf);
}

static void test_verify_histogram(void)
{
    const size_t bytes = 4096u;
    const uint32_t seed = 0xcafef00du;
    unsigned char *buf = make_filled(bytes, seed);
    vram_verify_result ver;
    const size_t bad_off = 3u * bytes / 4u + 4u;
    size_t bucket = (size_t)(((uint64_t)bad_off * VRAM_HISTOGRAM_BUCKETS) /
                             (uint64_t)bytes);

    if (buf == NULL) {
        return;
    }

    put32(buf, bad_off, get32(buf, bad_off) ^ 0x80000000u);
    vram_verify_fill(buf, bytes, seed, &ver);

    CHECK(ver.mismatches == 1u, "mismatches %zu, want 1", ver.mismatches);
    CHECK(ver.histogram[bucket] == 1u, "histogram[%zu] %zu, want 1", bucket,
          ver.histogram[bucket]);
    {
        size_t i;
        size_t sum = 0;

        for (i = 0; i < VRAM_HISTOGRAM_BUCKETS; i++) {
            sum += ver.histogram[i];
        }
        CHECK(sum == ver.mismatches, "histogram sum %zu, want %zu", sum,
              ver.mismatches);
    }

    free(buf);
}

static void test_verify_trailing_partial_word(void)
{
    const uint32_t seed = 0xabcdef01u;
    unsigned char buf[10];
    vram_verify_result ver;

    vram_prefill(buf, sizeof buf, seed);
    buf[8] = 0x11;
    buf[9] = 0x22; /* not a full word: never compared */
    put32(buf, 0u, vram_fill_word(seed, 0u));
    put32(buf, 4u, vram_fill_word(seed, 1u));

    vram_verify_fill(buf, sizeof buf, seed, &ver);
    CHECK(ver.checked == 2u, "checked %zu, want 2", ver.checked);
    CHECK(ver.mismatches == 0u, "trailing partial word was compared");
}

/* ---- dispatch sizing ---- */

static void test_dispatch_groups(void)
{
    CHECK(vram_dispatch_groups(0u) == 0ul, "0 bytes dispatched groups");
    CHECK(vram_dispatch_groups(4u) == 1ul, "one word is not one group");
    CHECK(vram_dispatch_groups(256u) == 1ul, "256 bytes is not one group");
    CHECK(vram_dispatch_groups(260u) == 2ul, "257 bytes is not two groups");
    CHECK(vram_dispatch_groups(255u) == 1ul, "255 bytes is not one group");
    CHECK(vram_dispatch_groups(1024u * 1024u) == 4096ul,
          "1 MiB is not 4096 groups of 64 words");
    CHECK(vram_dispatch_groups(4u * 1024u * 1024u) == 16384ul,
          "4 MiB is not 16384 groups of 64 words");
}

/* ---- soak schedule ---- */

static void test_coverage_and_region_summary(void)
{
    vram_summary s;
    char line[512];

    CHECK(vram_coverage_mib(0, 32) == 0, "zero regions covered bytes");
    CHECK(vram_coverage_mib(1, 32) == 32, "one 32 MiB region not 32 MiB");
    CHECK(vram_coverage_mib(8, 32) == 256, "8 x 32 MiB is not 256 MiB");
    CHECK(vram_coverage_mib(16, 64) == 1024, "16 x 64 MiB is not 1024 MiB");

    memset(&s, 0, sizeof s);
    s.regions_requested = 8;
    s.regions_obtained = 5;
    s.covered_mib = vram_coverage_mib(s.regions_obtained, 32);
    s.size_mib = 32;
    s.dispatches = 80;
    s.completed = 80;
    s.groups = 8192;
    s.log_every = 60;

    CHECK(vram_format_summary(line, sizeof line, &s) > 0,
          "vram summary formatting failed");
    CHECK(strstr(line, "regions=5/8") != NULL,
          "summary lost the region count: %s", line);
    CHECK(strstr(line, "coverage_mib=160") != NULL,
          "summary lost coverage_mib: %s", line);
    /* The VRAM total is unknown to a payload: no invented percentage. */
    CHECK(strstr(line, "coverage_pct") == NULL,
          "summary invented a VRAM coverage percentage: %s", line);

    /* A run that obtained no region still states coverage_mib=0. */
    memset(&s, 0, sizeof s);
    s.regions_requested = 4;
    s.size_mib = 64;
    CHECK(vram_format_summary(line, sizeof line, &s) > 0,
          "zero-region summary formatting failed");
    CHECK(strstr(line, "coverage_mib=0") != NULL,
          "zero-region summary lost coverage_mib: %s", line);

    CHECK(vram_format_region(line, sizeof line, 3, 0x80020023u, 0, 0, 0) > 0,
          "region formatting failed");
    CHECK(strstr(line, "region=3") != NULL &&
              strstr(line, "alloc=0x80020023") != NULL &&
              strstr(line, "obtained_mib=0") != NULL,
          "region record lost its refusal code: %s", line);
}

static void test_multi_region_schedule(void)
{
    vram_soak_config cfg;
    vram_soak_state state;
    unsigned i;

    memset(&cfg, 0, sizeof cfg);
    cfg.seconds = 0;
    cfg.regions = 3;
    cfg.dispatches = 2; /* two rounds = 6 submissions */
    cfg.tick_s = 60;
    cfg.verify_every = 1;

    vram_soak_init(&state, &cfg, 0);
    for (i = 1; i <= 5; i++) {
        vram_soak_note_dispatch(&state, 4u);
        CHECK(!vram_soak_done(&state, &cfg, 0),
              "single pass ended after %u of 6 submissions", i);
    }
    vram_soak_note_dispatch(&state, 4u);
    CHECK(vram_soak_done(&state, &cfg, 0),
          "single pass did not end after 2 rounds x 3 regions");
    CHECK(state.dispatches == 6u, "ran %llu dispatches, want 6",
          (unsigned long long)state.dispatches);
}

static void test_tick_schedule(void)
{
    vram_soak_config cfg;
    vram_soak_state state;
    const uint64_t start = 1000000ull;
    uint64_t elapsed = 0;

    memset(&cfg, 0, sizeof cfg);
    cfg.seconds = 3600;
    cfg.dispatches = 1;
    cfg.tick_s = 60;
    cfg.verify_every = 1;

    vram_soak_init(&state, &cfg, start);
    CHECK(!vram_soak_tick_due(&state, start + 59999999ull, &elapsed),
          "tick fired before the first interval");
    CHECK(vram_soak_tick_due(&state, start + 60000000ull, &elapsed),
          "tick did not fire at 60 s");
    CHECK(elapsed == 60000000ull, "first tick elapsed %llu, want 60000000",
          (unsigned long long)elapsed);
    CHECK(!vram_soak_tick_due(&state, start + 60000000ull, &elapsed),
          "tick fired twice for one interval");

    /* A long verify can overrun several intervals; catch up on the scheduled
     * times, not on the late clock reading. */
    CHECK(vram_soak_tick_due(&state, start + 180000000ull, &elapsed),
          "missed tick at 120 s");
    CHECK(elapsed == 120000000ull, "second tick elapsed %llu, want 120000000",
          (unsigned long long)elapsed);
    CHECK(vram_soak_tick_due(&state, start + 180000000ull, &elapsed),
          "missed tick at 180 s");
    CHECK(elapsed == 180000000ull, "third tick elapsed %llu, want 180000000",
          (unsigned long long)elapsed);
    CHECK(!vram_soak_tick_due(&state, start + 180000000ull, &elapsed),
          "tick schedule did not stop at 180 s");
}

static void test_verify_schedule(void)
{
    vram_soak_config cfg;
    vram_soak_state state;
    unsigned i;

    memset(&cfg, 0, sizeof cfg);
    cfg.seconds = 0;       /* single pass */
    cfg.dispatches = 10;
    cfg.tick_s = 60;
    cfg.verify_every = 3;

    vram_soak_init(&state, &cfg, 0);
    for (i = 1; i <= 10; i++) {
        int done;
        int due;
        int want;

        vram_soak_note_dispatch(&state, 4096);
        done = vram_soak_done(&state, &cfg, 0);
        due = vram_soak_verify_due(&state, &cfg, done);
        want = (i % 3 == 0) || (i == 10);
        CHECK(due == want, "dispatch %u verify=%d, want %d", i, due, want);
        if (due) {
            vram_soak_note_verify(&state, 4096, 1);
        }
    }
    CHECK(state.dispatches == 10u, "single pass ran %llu dispatches, want 10",
          (unsigned long long)state.dispatches);
    CHECK(state.verified_bytes == 4u * 4096u,
          "verified %llu bytes, want 4 dispatches",
          (unsigned long long)state.verified_bytes);
    CHECK(state.mismatches == 4u, "mismatches %llu, want 4",
          (unsigned long long)state.mismatches);
}

static void test_zero_seconds_is_one_pass(void)
{
    vram_soak_config cfg;
    vram_soak_state state;

    memset(&cfg, 0, sizeof cfg);
    cfg.seconds = 0;
    cfg.dispatches = 1;
    cfg.tick_s = 60;
    cfg.verify_every = 1;

    vram_soak_init(&state, &cfg, 100);
    CHECK(!vram_soak_done(&state, &cfg, 100),
          "single pass was already done before its first dispatch");
    vram_soak_note_dispatch(&state, 4u * 1024u * 1024u);
    CHECK(vram_soak_done(&state, &cfg, 100),
          "seconds=0 did not finish after exactly one pass");
    CHECK(vram_soak_verify_due(&state, &cfg, 1),
          "seconds=0 did not verify the single pass");
    CHECK(state.dispatches == 1u, "seconds=0 ran %llu dispatches, want 1",
          (unsigned long long)state.dispatches);
}

static void test_throughput(void)
{
    vram_soak_config cfg;
    vram_soak_state state;

    memset(&cfg, 0, sizeof cfg);
    cfg.seconds = 3600;
    cfg.dispatches = 1;
    cfg.tick_s = 60;
    cfg.verify_every = 1;

    vram_soak_init(&state, &cfg, 0);
    CHECK(vram_soak_throughput_mib_s(&state, 500000ull) == 0ul,
          "throughput below one second is not zero");
    vram_soak_note_dispatch(&state, 100ull * 1024ull * 1024ull);
    CHECK(vram_soak_throughput_mib_s(&state, 10000000ull) == 10ul,
          "throughput over 10 s is not 10 MiB/s");
}

/* ---- config parser ---- */

static void test_config_defaults(void)
{
    vram_config cfg;

    vram_config_init(&cfg);
    CHECK(cfg.size_mib == 1u, "default size_mib %zu, want 1", cfg.size_mib);
    CHECK(cfg.requested_size_mib == 1u,
          "default requested_size_mib %llu, want 1",
          (unsigned long long)cfg.requested_size_mib);
    CHECK(cfg.alloc == VRAM_ALLOC_DIRECT,
          "default allocator is not direct");
    CHECK(strcmp(vram_alloc_name(cfg.alloc), "direct") == 0,
          "direct allocator name got '%s'", vram_alloc_name(cfg.alloc));
    CHECK(cfg.regions == 1u, "default regions %u, want 1", cfg.regions);
    CHECK(cfg.dispatches == 1u, "default dispatches %u, want 1",
          cfg.dispatches);
    CHECK(cfg.seconds == 0u, "default seconds %u, want 0 (single pass)",
          cfg.seconds);
    CHECK(cfg.tick_s == 60u, "default tick_s %u, want 60", cfg.tick_s);
    CHECK(cfg.verify_every == 1u, "default verify_every %u, want 1",
          cfg.verify_every);
    CHECK(cfg.seed == 24242ull, "default seed %llu, want 24242",
          (unsigned long long)cfg.seed);
    CHECK(cfg.fence_timeout_ms == 5000u,
          "default fence_timeout_ms %u, want 5000", cfg.fence_timeout_ms);
    CHECK(cfg.init_timeout_ms == 5000u,
          "default init_timeout_ms %u, want 5000", cfg.init_timeout_ms);
    CHECK(cfg.teardown_call == 0u, "default teardown_call %u, want 0",
          cfg.teardown_call);
    CHECK(cfg.log_every == 1u, "default log_every %u, want 1", cfg.log_every);
    CHECK(cfg.log_mode == PROBE_LOG_MODE_APPEND,
          "default log_mode is not append (the #31 decision)");
}

static void test_config_parse(void)
{
    vram_config cfg;

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "alloc=main", strlen("alloc=main")) == 0,
          "alloc=main rejected");
    CHECK(cfg.alloc == VRAM_ALLOC_MAIN, "alloc=main did not apply");
    CHECK(strcmp(vram_alloc_name(cfg.alloc), "main") == 0,
          "main allocator name got '%s'", vram_alloc_name(cfg.alloc));
    CHECK(vram_config_parse_line(&cfg, "size_mib=16", strlen("size_mib=16")) ==
              0,
          "size_mib=16 rejected");
    CHECK(vram_config_parse_line(&cfg, "regions=8",
                                 strlen("regions=8")) == 0,
          "regions=8 rejected");
    CHECK(vram_config_parse_line(&cfg, "dispatches=8",
                                 strlen("dispatches=8")) == 0,
          "dispatches=8 rejected");
    CHECK(vram_config_parse_line(&cfg, "seconds=3600",
                                 strlen("seconds=3600")) == 0,
          "seconds=3600 rejected");
    CHECK(vram_config_parse_line(&cfg, "tick_s=300",
                                 strlen("tick_s=300")) == 0,
          "tick_s=300 rejected");
    CHECK(vram_config_parse_line(&cfg, "verify_every=16",
                                 strlen("verify_every=16")) == 0,
          "verify_every=16 rejected");
    CHECK(vram_config_parse_line(&cfg, "seed=999", strlen("seed=999")) == 0,
          "seed=999 rejected");
    CHECK(vram_config_parse_line(&cfg, "fence_timeout_ms=2000",
                                 strlen("fence_timeout_ms=2000")) == 0,
          "fence_timeout_ms=2000 rejected");
    CHECK(vram_config_parse_line(&cfg, "init_timeout_ms=7500",
                                 strlen("init_timeout_ms=7500")) == 0,
          "init_timeout_ms=7500 rejected");
    CHECK(vram_config_parse_line(&cfg, "teardown_call=1",
                                 strlen("teardown_call=1")) == 0,
          "teardown_call=1 rejected");
    CHECK(vram_config_parse_line(&cfg, "log_every=10",
                                 strlen("log_every=10")) == 0,
          "log_every=10 rejected");
    CHECK(vram_config_parse_line(&cfg, "log_mode=truncate",
                                 strlen("log_mode=truncate")) == 0,
          "log_mode=truncate rejected");

    CHECK(cfg.size_mib == 16u, "size_mib %zu, want 16", cfg.size_mib);
    CHECK(cfg.requested_size_mib == 16u,
          "requested_size_mib %llu, want 16",
          (unsigned long long)cfg.requested_size_mib);
    CHECK(cfg.regions == 8u, "regions %u, want 8", cfg.regions);
    CHECK(cfg.dispatches == 8u, "dispatches %u, want 8", cfg.dispatches);
    CHECK(cfg.seconds == 3600u, "seconds %u, want 3600", cfg.seconds);
    CHECK(cfg.tick_s == 300u, "tick_s %u, want 300", cfg.tick_s);
    CHECK(cfg.verify_every == 16u, "verify_every %u, want 16",
          cfg.verify_every);
    CHECK(cfg.seed == 999ull, "seed %llu, want 999",
          (unsigned long long)cfg.seed);
    CHECK(cfg.fence_timeout_ms == 2000u, "fence_timeout_ms %u, want 2000",
          cfg.fence_timeout_ms);
    CHECK(cfg.init_timeout_ms == 7500u, "init_timeout_ms %u, want 7500",
          cfg.init_timeout_ms);
    CHECK(cfg.teardown_call == 1u, "teardown_call %u, want 1",
          cfg.teardown_call);
    CHECK(cfg.log_every == 10u, "log_every %u, want 10", cfg.log_every);
    CHECK(cfg.log_mode == PROBE_LOG_MODE_TRUNCATE,
          "log_mode=truncate did not put the parser in truncate mode");

    CHECK(vram_config_parse_line(&cfg, "log_mode=append",
                                 strlen("log_mode=append")) == 0,
          "log_mode=append rejected");
    CHECK(cfg.log_mode == PROBE_LOG_MODE_APPEND,
          "log_mode=append did not put the parser in append mode");
}

static void test_config_clamp_and_reject(void)
{
    vram_config cfg;

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "size_mib=0", strlen("size_mib=0")) == 0,
          "size_mib=0 rejected");
    CHECK(cfg.size_mib == VRAM_CONFIG_SIZE_MIB_MIN,
          "size_mib=0 not clamped to min");
    CHECK(cfg.requested_size_mib == 0u, "size_mib=0 lost the request");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "size_mib=64",
                                 strlen("size_mib=64")) == 0,
          "size_mib=64 rejected");
    CHECK(cfg.size_mib == 64u && cfg.requested_size_mib == 64u,
          "size_mib=64 was not kept as requested/effective 64");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "size_mib=48",
                                 strlen("size_mib=48")) == 0,
          "size_mib=48 rejected");
    CHECK(cfg.size_mib == 48u && cfg.requested_size_mib == 48u,
          "size_mib=48 was not kept as requested/effective 48");
    CHECK(cfg.requested_size_mib > VRAM_CONFIG_CASTATION_TIMEOUT_MIB,
          "a 48 MiB request is not above the 32 MiB timeout threshold");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "size_mib=999999",
                                 strlen("size_mib=999999")) == 0,
          "size_mib huge rejected");
    CHECK(cfg.size_mib == VRAM_CONFIG_SIZE_MIB_MAX,
          "size_mib huge not clamped to max");
    CHECK(cfg.requested_size_mib == 999999u,
          "size_mib huge lost the requested value");
    CHECK(cfg.requested_size_mib > VRAM_CONFIG_CASTATION_TIMEOUT_MIB,
          "a huge request is not above the 32 MiB timeout threshold");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "regions=0", strlen("regions=0")) == 0,
          "regions=0 rejected");
    CHECK(cfg.regions == VRAM_CONFIG_REGIONS_MIN,
          "regions=0 not clamped to min");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "regions=999",
                                 strlen("regions=999")) == 0,
          "regions huge rejected");
    CHECK(cfg.regions == VRAM_CONFIG_REGIONS_MAX,
          "regions huge not clamped to max");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "regions=octuple",
                                 strlen("regions=octuple")) == -1,
          "garbage regions not rejected");
    CHECK(cfg.regions == 1u, "garbage changed regions to %u", cfg.regions);

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "dispatches=0",
                                 strlen("dispatches=0")) == 0,
          "dispatches=0 rejected");
    CHECK(cfg.dispatches == VRAM_CONFIG_DISPATCHES_MIN,
          "dispatches=0 not clamped to min");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "dispatches=999",
                                 strlen("dispatches=999")) == 0,
          "dispatches huge rejected");
    CHECK(cfg.dispatches == VRAM_CONFIG_DISPATCHES_MAX,
          "dispatches huge not clamped to max");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "seconds=0",
                                 strlen("seconds=0")) == 0,
          "seconds=0 rejected");
    CHECK(cfg.seconds == 0u, "seconds=0 did not stay at 0 (single pass)");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "seconds=999999",
                                 strlen("seconds=999999")) == 0,
          "seconds huge rejected");
    CHECK(cfg.seconds == VRAM_CONFIG_SECONDS_MAX,
          "seconds huge not clamped to max");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "tick_s=0", strlen("tick_s=0")) == 0,
          "tick_s=0 rejected");
    CHECK(cfg.tick_s == VRAM_CONFIG_TICK_S_MIN,
          "tick_s=0 not clamped to min");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "tick_s=999999",
                                 strlen("tick_s=999999")) == 0,
          "tick_s huge rejected");
    CHECK(cfg.tick_s == VRAM_CONFIG_TICK_S_MAX,
          "tick_s huge not clamped to max");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "verify_every=0",
                                 strlen("verify_every=0")) == 0,
          "verify_every=0 rejected");
    CHECK(cfg.verify_every == VRAM_CONFIG_VERIFY_EVERY_MIN,
          "verify_every=0 not clamped to min");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "verify_every=999999",
                                 strlen("verify_every=999999")) == 0,
          "verify_every huge rejected");
    CHECK(cfg.verify_every == VRAM_CONFIG_VERIFY_EVERY_MAX,
          "verify_every huge not clamped to max");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "init_timeout_ms=0",
                                 strlen("init_timeout_ms=0")) == 0,
          "init_timeout_ms=0 rejected");
    CHECK(cfg.init_timeout_ms == VRAM_CONFIG_INIT_TIMEOUT_MS_MIN,
          "init_timeout_ms=0 not clamped to min");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "init_timeout_ms=999999",
                                 strlen("init_timeout_ms=999999")) == 0,
          "init_timeout_ms huge rejected");
    CHECK(cfg.init_timeout_ms == VRAM_CONFIG_INIT_TIMEOUT_MS_MAX,
          "init_timeout_ms huge not clamped to max");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "teardown_call=0",
                                 strlen("teardown_call=0")) == 0,
          "teardown_call=0 rejected");
    CHECK(cfg.teardown_call == VRAM_CONFIG_TEARDOWN_CALL_MIN,
          "teardown_call=0 not kept at min");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "teardown_call=2",
                                 strlen("teardown_call=2")) == 0,
          "teardown_call=2 rejected");
    CHECK(cfg.teardown_call == VRAM_CONFIG_TEARDOWN_CALL_MAX,
          "teardown_call=2 not clamped to max");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "log_every=0",
                                 strlen("log_every=0")) == 0,
          "log_every=0 rejected");
    CHECK(cfg.log_every == VRAM_CONFIG_LOG_EVERY_MIN,
          "log_every=0 not clamped to min");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "log_every=9999999",
                                 strlen("log_every=9999999")) == 0,
          "log_every huge rejected");
    CHECK(cfg.log_every == VRAM_CONFIG_LOG_EVERY_MAX,
          "log_every huge not clamped to max");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "size_mib=abc",
                                 strlen("size_mib=abc")) == -1,
          "garbage size_mib not rejected");
    CHECK(cfg.size_mib == 1u, "garbage changed size_mib to %zu", cfg.size_mib);
    CHECK(cfg.requested_size_mib == 1u,
          "garbage changed requested_size_mib to %llu",
          (unsigned long long)cfg.requested_size_mib);

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "dispatches=banana",
                                 strlen("dispatches=banana")) == -1,
          "garbage dispatches not rejected");
    CHECK(cfg.dispatches == 1u, "garbage changed dispatches to %u",
          cfg.dispatches);

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "seconds=soon",
                                 strlen("seconds=soon")) == -1,
          "garbage seconds not rejected");
    CHECK(cfg.seconds == 0u, "garbage changed seconds to %u", cfg.seconds);

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "tick_s=later",
                                 strlen("tick_s=later")) == -1,
          "garbage tick_s not rejected");
    CHECK(cfg.tick_s == 60u, "garbage changed tick_s to %u", cfg.tick_s);

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "verify_every=often",
                                 strlen("verify_every=often")) == -1,
          "garbage verify_every not rejected");
    CHECK(cfg.verify_every == 1u, "garbage changed verify_every to %u",
          cfg.verify_every);

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "seed=12x3", strlen("seed=12x3")) == -1,
          "garbage seed not rejected");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "log_every=often",
                                 strlen("log_every=often")) == -1,
          "garbage log_every not rejected");
    CHECK(cfg.log_every == 1u, "garbage changed log_every to %u",
          cfg.log_every);

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "log_mode=truncated",
                                 strlen("log_mode=truncated")) == -1,
          "garbage log_mode not rejected");
    CHECK(cfg.log_mode == PROBE_LOG_MODE_APPEND,
          "garbage changed log_mode");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "alloc=flexible",
                                 strlen("alloc=flexible")) == -1,
          "garbage alloc not rejected");
    CHECK(cfg.alloc == VRAM_ALLOC_DIRECT,
          "garbage alloc changed the allocator");
}

int main(void)
{
    test_fill_seed();
    test_dispatch_seed_rotation();
    test_fill_word();
    test_prefill_is_complement();
    test_verify_clean();
    test_verify_untouched_region();
    test_verify_bad_offsets();
    test_verify_caps_detail();
    test_verify_partial_write();
    test_verify_histogram();
    test_verify_trailing_partial_word();
    test_dispatch_groups();
    test_coverage_and_region_summary();
    test_multi_region_schedule();
    test_tick_schedule();
    test_verify_schedule();
    test_zero_seconds_is_one_pass();
    test_throughput();
    test_config_defaults();
    test_config_parse();
    test_config_clamp_and_reject();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("vram-pattern: compute pattern + verifier OK\n");
    return 0;
}
