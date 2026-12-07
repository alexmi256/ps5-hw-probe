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
} inject_ctx;

static void inject_flip(void *opaque, size_t block_idx, void *buf, size_t len,
                        uint64_t seed)
{
    inject_ctx *c = opaque;

    (void)len;
    (void)seed;
    if (block_idx == c->target && !c->fired) {
        c->fired = 1;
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
    size_t count;
} pass_log_ctx;

static void record_pass(void *opaque, uint64_t pass, pattern_id id)
{
    pass_log_ctx *c = opaque;

    if (c->count < sizeof c->passno / sizeof c->passno[0]) {
        c->passno[c->count] = pass;
        c->pattern[c->count] = id;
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
    }

    free(buf);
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
    CHECK(cfg.size_mib == 256u, "default size_mib %zu, want 256", cfg.size_mib);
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
    CHECK(soak_config_parse_line(&cfg, "size_mib=1024",
                                 strlen("size_mib=1024")) == 0,
          "size_mib=1024 rejected");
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
    CHECK(cfg.size_mib == 1024u, "size_mib %zu, want 1024", cfg.size_mib);
    CHECK(cfg.seconds == 120u, "seconds %u, want 120", cfg.seconds);
    CHECK(cfg.mode == SOAK_MODE_RANDOM, "mode not random");
    CHECK(cfg.tick_s == 60u, "tick_s %u, want 60", cfg.tick_s);
    CHECK(cfg.seed == 999ull, "seed %llu, want 999",
          (unsigned long long)cfg.seed);
    CHECK(cfg.log_mode == PROBE_LOG_MODE_TRUNCATE,
          "log_mode=truncate did not put the parser in truncate mode");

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
        "size_mib=abc",
        "size_mib=-1",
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
    CHECK(cfg.size_mib == 256u && cfg.seconds == 60u &&
          cfg.mode == SOAK_MODE_MIXED && cfg.tick_s == 1u &&
          cfg.seed == 24242ull && cfg.log_mode == PROBE_LOG_MODE_APPEND,
          "rejection changed a field");
}

static void test_config_clamp(void)
{
    soak_config cfg;

    soak_config_init(&cfg);
    CHECK(soak_config_parse_line(&cfg, "size_mib=0",
                                 strlen("size_mib=0")) == 0,
          "size_mib=0 rejected");
    CHECK(cfg.size_mib == SOAK_CONFIG_SIZE_MIB_MIN,
          "size_mib=0 clamped to %u, got %zu", SOAK_CONFIG_SIZE_MIB_MIN,
          cfg.size_mib);
    CHECK(soak_config_parse_line(&cfg, "size_mib=999999",
                                 strlen("size_mib=999999")) == 0,
          "size_mib huge rejected");
    CHECK(cfg.size_mib == SOAK_CONFIG_SIZE_MIB_MAX,
          "size_mib huge clamped to %u, got %zu", SOAK_CONFIG_SIZE_MIB_MAX,
          cfg.size_mib);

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
        "size_mib=768\n"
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
    CHECK(cfg.size_mib == 768u, "size_mib %zu, want 768", cfg.size_mib);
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
