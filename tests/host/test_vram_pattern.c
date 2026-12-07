/*
 * Host tests for payloads/vram-pattern/src/vram.c (marker selection + stray
 * write classification) and src/config.c (the parser).
 *
 * The selection and classification decide what a run actually proves — which
 * slots are markers, and whether a bad slot is a marker the GPU failed to
 * write or a stray write that landed somewhere else — so they are pinned here
 * before the payload ever runs. All of it runs without a console, so it is
 * part of `make check`.
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../common/patterns.h"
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

static void put64(void *buf, size_t off, uint64_t v)
{
    memcpy((unsigned char *)buf + off, &v, sizeof v);
}

/* ---- marker selection ---- */

static void check_selection(size_t size, size_t count, const vram_marker *m)
{
    size_t region = size / count;
    size_t i;

    for (i = 0; i < count; i++) {
        /* in-bounds and aligned */
        CHECK(m[i].offset + 8u <= size, "marker %zu offset 0x%lx out of bounds",
              i, (unsigned long)m[i].offset);
        CHECK(m[i].offset % 8u == 0u, "marker %zu offset 0x%lx not 8-aligned",
              i, (unsigned long)m[i].offset);
        /* uniqueness */
        if (i > 0) {
            CHECK(m[i].offset > m[i - 1].offset,
                  "marker %zu offset 0x%lx not distinct from previous 0x%lx",
                  i, (unsigned long)m[i].offset,
                  (unsigned long)m[i - 1].offset);
        }
    }

    /* spread: first at the start, last near the end, no oversized gaps */
    CHECK(m[0].offset == 0u, "first marker offset %zu, want 0",
          m[0].offset);
    CHECK(m[count - 1].offset >= size - region - 8u,
          "last marker offset 0x%lx too far from the top of 0x%lx",
          (unsigned long)m[count - 1].offset, (unsigned long)size);
    for (i = 1; i < count; i++) {
        size_t gap = m[i].offset - m[i - 1].offset;
        CHECK(gap <= region + 8u, "gap %zu at marker %zu too large (region %zu)",
              gap, i, region);
    }
}

static void test_select_typical(void)
{
    const size_t size = 1024u * 1024u; /* 1 MiB */
    const size_t count = 16u;
    vram_marker m[16];

    CHECK(vram_select_markers(size, count, m) == 0,
          "selection over 1 MiB / 16 markers failed");
    check_selection(size, count, m);
}

static void test_select_one(void)
{
    vram_marker m[1];

    CHECK(vram_select_markers(4096u, 1u, m) == 0, "single-marker selection failed");
    CHECK(m[0].offset == 0u, "single marker offset %zu, want 0", m[0].offset);
}

static void test_select_minimum_spacing(void)
{
    /* size == 8*count: the tightest legal packing, still distinct. */
    const size_t count = 256u;
    const size_t size = count * 8u;
    vram_marker m[256];

    CHECK(vram_select_markers(size, count, m) == 0,
          "minimum-spacing selection failed");
    check_selection(size, count, m);
}

static void test_select_rejects(void)
{
    vram_marker m[4];

    /* count 0 */
    CHECK(vram_select_markers(4096u, 0u, m) == -1, "count 0 must be rejected");
    /* size not a multiple of 8 */
    CHECK(vram_select_markers(4095u, 1u, m) == -1, "non-multiple-of-8 size must be rejected");
    /* not enough room for distinct slots */
    CHECK(vram_select_markers(8u, 2u, m) == -1, "size < 8*count must be rejected");
    CHECK(vram_select_markers(16u, 3u, m) == -1, "16 bytes cannot hold 3 distinct slots");
}

/* ---- sentinel ---- */

static void test_sentinel(void)
{
    /* deterministic */
    CHECK(vram_sentinel(24242ull, 0u) == vram_sentinel(24242ull, 0u),
          "sentinel not deterministic");
    /* distinct across indices */
    CHECK(vram_sentinel(24242ull, 0u) != vram_sentinel(24242ull, 1u),
          "sentinel(0) == sentinel(1)");
    CHECK(vram_sentinel(24242ull, 1u) != vram_sentinel(24242ull, 2u),
          "sentinel(1) == sentinel(2)");
    /* distinct across seeds */
    CHECK(vram_sentinel(24242ull, 0u) != vram_sentinel(1ull, 0u),
          "sentinel not seed-sensitive");
}

/* ---- verification / stray-write classification ---- */

static void test_verify_clean(void)
{
    const size_t size = 4096u;
    const size_t count = 32u;
    unsigned char *buf = malloc(size);
    vram_marker m[32];
    vram_verify_result ver;
    size_t i;

    CHECK(buf != NULL, "malloc failed");
    if (buf == NULL) {
        return;
    }

    CHECK(vram_select_markers(size, count, m) == 0, "selection failed");

    pattern_fill(PATTERN_PRNG, buf, size, 24242ull);
    /* simulate a fully-successful GPU: write the sentinel into every marker */
    for (i = 0; i < count; i++) {
        put64(buf, m[i].offset, vram_sentinel(24242ull, (uint32_t)i));
    }

    vram_verify(buf, size, m, count, PATTERN_PRNG, 24242ull, &ver);

    CHECK(ver.markers_checked == count, "markers_checked %zu, want %zu",
          ver.markers_checked, count);
    CHECK(ver.markers_ok == count, "markers_ok %zu, want %zu", ver.markers_ok,
          count);
    CHECK(ver.markers_bad == 0u, "markers_bad %zu, want 0", ver.markers_bad);
    CHECK(ver.stray_writes == 0u, "stray_writes %zu, want 0", ver.stray_writes);
    CHECK(ver.total_bad == 0u, "total_bad %zu, want 0", ver.total_bad);
    CHECK(ver.bad_count == 0u, "bad_count %zu, want 0", ver.bad_count);

    free(buf);
}

static void test_verify_marker_corruption(void)
{
    const size_t size = 4096u;
    const size_t count = 32u;
    unsigned char *buf = malloc(size);
    vram_marker m[32];
    vram_verify_result ver;
    size_t i;

    CHECK(buf != NULL, "malloc failed");
    if (buf == NULL) {
        return;
    }

    CHECK(vram_select_markers(size, count, m) == 0, "selection failed");
    pattern_fill(PATTERN_PRNG, buf, size, 24242ull);
    for (i = 0; i < count; i++) {
        put64(buf, m[i].offset, vram_sentinel(24242ull, (uint32_t)i));
    }

    /* corrupt one marker slot */
    put64(buf, m[5].offset, vram_sentinel(24242ull, 5u) ^ 1ull);

    vram_verify(buf, size, m, count, PATTERN_PRNG, 24242ull, &ver);

    CHECK(ver.markers_bad == 1u, "markers_bad %zu, want 1", ver.markers_bad);
    CHECK(ver.stray_writes == 0u, "stray_writes %zu, want 0", ver.stray_writes);
    CHECK(ver.total_bad == 1u, "total_bad %zu, want 1", ver.total_bad);
    CHECK(ver.bad_count == 1u, "bad_count %zu, want 1", ver.bad_count);
    CHECK(ver.bad[0].is_marker == 1, "corrupted marker classified as stray");
    CHECK(ver.bad[0].offset == m[5].offset,
          "bad offset 0x%lx, want marker 5 at 0x%lx",
          (unsigned long)ver.bad[0].offset, (unsigned long)m[5].offset);

    free(buf);
}

static void test_verify_stray_write(void)
{
    const size_t size = 4096u;
    const size_t count = 32u;
    unsigned char *buf = malloc(size);
    vram_marker m[32];
    vram_verify_result ver;
    /* 64 is between marker 0 (offset 0) and marker 1 (offset 128), so it is
     * guaranteed to be a non-marker slot for size=4096, count=32. */
    size_t stray_off = 64u;
    size_t i;
    size_t bucket;

    CHECK(buf != NULL, "malloc failed");
    if (buf == NULL) {
        return;
    }

    CHECK(vram_select_markers(size, count, m) == 0, "selection failed");

    pattern_fill(PATTERN_PRNG, buf, size, 24242ull);
    for (i = 0; i < count; i++) {
        put64(buf, m[i].offset, vram_sentinel(24242ull, (uint32_t)i));
    }

    /* a stray GPU write lands on a non-marker slot */
    put64(buf, stray_off, pattern_word(PATTERN_PRNG, buf, stray_off, 24242ull) ^ 1ull);

    vram_verify(buf, size, m, count, PATTERN_PRNG, 24242ull, &ver);

    CHECK(ver.markers_bad == 0u, "markers_bad %zu, want 0", ver.markers_bad);
    CHECK(ver.stray_writes == 1u, "stray_writes %zu, want 1", ver.stray_writes);
    CHECK(ver.total_bad == 1u, "total_bad %zu, want 1", ver.total_bad);
    CHECK(ver.bad_count == 1u, "bad_count %zu, want 1", ver.bad_count);
    CHECK(ver.bad[0].is_marker == 0, "stray write classified as marker");
    CHECK(ver.bad[0].offset == stray_off,
          "bad offset 0x%lx, want stray slot at 0x%lx",
          (unsigned long)ver.bad[0].offset, (unsigned long)stray_off);

    bucket = (size_t)(((uint64_t)stray_off * VRAM_HISTOGRAM_BUCKETS) / size);
    CHECK(ver.histogram[bucket] == 1u, "histogram[%zu] %zu, want 1", bucket,
          ver.histogram[bucket]);

    free(buf);
}

/* ---- config parser ---- */

static void test_config_defaults(void)
{
    vram_config cfg;

    vram_config_init(&cfg);
    CHECK(cfg.size_mib == 64u, "default size_mib %zu, want 64", cfg.size_mib);
    CHECK(cfg.markers == 2048u, "default markers %u, want 2048", cfg.markers);
    CHECK(cfg.batch == 1u, "default batch %u, want 1", cfg.batch);
    CHECK(cfg.seed == 24242ull, "default seed %llu, want 24242",
          (unsigned long long)cfg.seed);
    CHECK(cfg.fence_timeout_ms == 5000u, "default fence_timeout_ms %u, want 5000",
          cfg.fence_timeout_ms);
    CHECK(cfg.init_timeout_ms == 5000u, "default init_timeout_ms %u, want 5000",
          cfg.init_timeout_ms);
    CHECK(cfg.teardown_call == 0u, "default teardown_call %u, want 0",
          cfg.teardown_call);
}

static void test_config_parse(void)
{
    vram_config cfg;

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "size_mib=128", strlen("size_mib=128")) == 0,
          "size_mib=128 rejected");
    CHECK(vram_config_parse_line(&cfg, "markers=4096", strlen("markers=4096")) == 0,
          "markers=4096 rejected");
    CHECK(vram_config_parse_line(&cfg, "batch=8", strlen("batch=8")) == 0,
          "batch=8 rejected");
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

    CHECK(cfg.size_mib == 128u, "size_mib %zu, want 128", cfg.size_mib);
    CHECK(cfg.markers == 4096u, "markers %u, want 4096", cfg.markers);
    CHECK(cfg.batch == 8u, "batch %u, want 8", cfg.batch);
    CHECK(cfg.seed == 999ull, "seed %llu, want 999", (unsigned long long)cfg.seed);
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
    CHECK(vram_config_parse_line(&cfg, "size_mib=999999", strlen("size_mib=999999")) == 0,
          "size_mib huge rejected");
    CHECK(cfg.size_mib == VRAM_CONFIG_SIZE_MIB_MAX, "size_mib huge not clamped to max");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "markers=0", strlen("markers=0")) == 0,
          "markers=0 rejected");
    CHECK(cfg.markers == VRAM_CONFIG_MARKERS_MIN, "markers=0 not clamped to min");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "markers=999999", strlen("markers=999999")) == 0,
          "markers huge rejected");
    CHECK(cfg.markers == VRAM_CONFIG_MARKERS_MAX, "markers huge not clamped to max");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "batch=0", strlen("batch=0")) == 0,
          "batch=0 rejected");
    CHECK(cfg.batch == VRAM_CONFIG_BATCH_MIN, "batch=0 not clamped to min");

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "batch=999", strlen("batch=999")) == 0,
          "batch huge rejected");
    CHECK(cfg.batch == VRAM_CONFIG_BATCH_MAX, "batch huge not clamped to max");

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
    CHECK(vram_config_parse_line(&cfg, "size_mib=abc", strlen("size_mib=abc")) == -1,
          "garbage size_mib not rejected");
    CHECK(cfg.size_mib == 64u, "garbage changed size_mib to %zu", cfg.size_mib);

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "markers=banana", strlen("markers=banana")) == -1,
          "garbage markers not rejected");
    CHECK(cfg.markers == 2048u, "garbage changed markers to %u", cfg.markers);

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "batch=abc", strlen("batch=abc")) == -1,
          "garbage batch not rejected");
    CHECK(cfg.batch == 1u, "garbage changed batch to %u", cfg.batch);

    vram_config_init(&cfg);
    CHECK(vram_config_parse_line(&cfg, "seed=12x3", strlen("seed=12x3")) == -1,
          "garbage seed not rejected");
}

int main(void)
{
    test_select_typical();
    test_select_one();
    test_select_minimum_spacing();
    test_select_rejects();
    test_sentinel();
    test_verify_clean();
    test_verify_marker_corruption();
    test_verify_stray_write();
    test_config_defaults();
    test_config_parse();
    test_config_clamp_and_reject();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("vram-pattern: marker selection + stray-write classification OK\n");
    return 0;
}
