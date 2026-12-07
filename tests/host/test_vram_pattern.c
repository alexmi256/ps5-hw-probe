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

/* ---- config parser ---- */

static void test_config_defaults(void)
{
    vram_config cfg;

    vram_config_init(&cfg);
    CHECK(cfg.size_mib == 1u, "default size_mib %zu, want 1", cfg.size_mib);
    CHECK(cfg.dispatches == 1u, "default dispatches %u, want 1",
          cfg.dispatches);
    CHECK(cfg.seed == 24242ull, "default seed %llu, want 24242",
          (unsigned long long)cfg.seed);
    CHECK(cfg.fence_timeout_ms == 5000u,
          "default fence_timeout_ms %u, want 5000", cfg.fence_timeout_ms);
    CHECK(cfg.init_timeout_ms == 5000u,
          "default init_timeout_ms %u, want 5000", cfg.init_timeout_ms);
    CHECK(cfg.teardown_call == 0u, "default teardown_call %u, want 0",
          cfg.teardown_call);
}

static void test_config_parse(void)
{
    vram_config cfg;

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "size_mib=4", strlen("size_mib=4")) == 0,
          "size_mib=4 rejected");
    CHECK(vram_config_parse_line(&cfg, "dispatches=8",
                                 strlen("dispatches=8")) == 0,
          "dispatches=8 rejected");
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

    CHECK(cfg.size_mib == 4u, "size_mib %zu, want 4", cfg.size_mib);
    CHECK(cfg.dispatches == 8u, "dispatches %u, want 8", cfg.dispatches);
    CHECK(cfg.seed == 999ull, "seed %llu, want 999",
          (unsigned long long)cfg.seed);
    CHECK(cfg.fence_timeout_ms == 2000u, "fence_timeout_ms %u, want 2000",
          cfg.fence_timeout_ms);
    CHECK(cfg.init_timeout_ms == 7500u, "init_timeout_ms %u, want 7500",
          cfg.init_timeout_ms);
    CHECK(cfg.teardown_call == 1u, "teardown_call %u, want 1",
          cfg.teardown_call);
}

static void test_config_clamp_and_reject(void)
{
    vram_config cfg;

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "size_mib=0", strlen("size_mib=0")) == 0,
          "size_mib=0 rejected");
    CHECK(cfg.size_mib == VRAM_CONFIG_SIZE_MIB_MIN, "size_mib=0 not clamped to min");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "size_mib=999999",
                                 strlen("size_mib=999999")) == 0,
          "size_mib huge rejected");
    CHECK(cfg.size_mib == VRAM_CONFIG_SIZE_MIB_MAX,
          "size_mib huge not clamped to max");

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
    CHECK(vram_config_parse_line(&cfg, "size_mib=abc",
                                 strlen("size_mib=abc")) == -1,
          "garbage size_mib not rejected");
    CHECK(cfg.size_mib == 1u, "garbage changed size_mib to %zu", cfg.size_mib);

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "dispatches=banana",
                                 strlen("dispatches=banana")) == -1,
          "garbage dispatches not rejected");
    CHECK(cfg.dispatches == 1u, "garbage changed dispatches to %u",
          cfg.dispatches);

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "seed=12x3", strlen("seed=12x3")) == -1,
          "garbage seed not rejected");
}

int main(void)
{
    test_fill_seed();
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
