/*
 * Host tests for payloads/ram-pattern/src/config.c.
 *
 * The parser decides what a run actually did (size, passes, seed), so it is
 * pinned here before the payload ever runs: defaults, a full and a partial
 * file, comments and whitespace, garbage values that must be rejected, and
 * out-of-range values that must be clamped. All of it runs without a console,
 * so it is part of `make check`.
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../payloads/ram-pattern/src/config.h"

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

static void test_defaults(void)
{
    ram_config cfg;

    ram_config_init(&cfg);
    CHECK(cfg.size_mib == 512u, "default size_mib %zu, want 512", cfg.size_mib);
    CHECK(cfg.passes == 4u, "default passes %u, want 4", cfg.passes);
    CHECK(cfg.seed == 24242ull, "default seed %llu, want 24242",
          (unsigned long long)cfg.seed);
}

static void test_full_file(void)
{
    ram_config cfg;

    ram_config_init(&cfg);
    CHECK(ram_config_parse_line(&cfg, "size_mib=1024", strlen("size_mib=1024")) == 0,
          "size_mib=1024 rejected");
    CHECK(ram_config_parse_line(&cfg, "passes=8", strlen("passes=8")) == 0,
          "passes=8 rejected");
    CHECK(ram_config_parse_line(&cfg, "seed=999", strlen("seed=999")) == 0,
          "seed=999 rejected");

    CHECK(cfg.size_mib == 1024u, "size_mib %zu, want 1024", cfg.size_mib);
    CHECK(cfg.passes == 8u, "passes %u, want 8", cfg.passes);
    CHECK(cfg.seed == 999ull, "seed %llu, want 999", (unsigned long long)cfg.seed);
}

static void test_partial_file(void)
{
    ram_config cfg;

    ram_config_init(&cfg);
    CHECK(ram_config_parse_line(&cfg, "passes=2", strlen("passes=2")) == 0,
          "passes=2 rejected");
    CHECK(cfg.passes == 2u, "passes %u, want 2", cfg.passes);
    CHECK(cfg.size_mib == 512u, "size_mib changed to %zu, want default 512",
          cfg.size_mib);
    CHECK(cfg.seed == 24242ull, "seed changed to %llu, want default",
          (unsigned long long)cfg.seed);
}

static void test_comments_and_whitespace(void)
{
    static const char *lines[] = {
        "",
        "   ",
        "\t\t",
        "# a comment",
        "  # indented comment",
        "; alternate comment",
        " size_mib = 256  ",
        "\tpasses\t=\t6\t",
        "seed = 1234",
        "no equals sign here",
        "unknown_key=42",
    };
    ram_config cfg;
    size_t i;

    ram_config_init(&cfg);
    for (i = 0; i < sizeof lines / sizeof lines[0]; i++) {
        CHECK(ram_config_parse_line(&cfg, lines[i], strlen(lines[i])) == 0,
              "line %zu ('%s') should be tolerated", i, lines[i]);
    }

    CHECK(cfg.size_mib == 256u, "size_mib %zu, want 256", cfg.size_mib);
    CHECK(cfg.passes == 6u, "passes %u, want 6", cfg.passes);
    CHECK(cfg.seed == 1234ull, "seed %llu, want 1234",
          (unsigned long long)cfg.seed);
}

static void test_garbage_rejected(void)
{
    static const char *lines[] = {
        "size_mib=abc",
        "size_mib=512x",
        "size_mib=",
        "passes=banana",
        "passes=-1",
        "seed=",
        "seed=12x3",
        "seed=18446744073709551616", /* overflows uint64_t */
    };
    ram_config cfg;
    size_t i;

    ram_config_init(&cfg);
    for (i = 0; i < sizeof lines / sizeof lines[0]; i++) {
        CHECK(ram_config_parse_line(&cfg, lines[i], strlen(lines[i])) == -1,
              "garbage line '%s' should be rejected", lines[i]);
    }

    /* Rejection must leave every field untouched. */
    CHECK(cfg.size_mib == 512u, "garbage changed size_mib to %zu", cfg.size_mib);
    CHECK(cfg.passes == 4u, "garbage changed passes to %u", cfg.passes);
    CHECK(cfg.seed == 24242ull, "garbage changed seed to %llu",
          (unsigned long long)cfg.seed);
}

static void test_out_of_range_clamped(void)
{
    ram_config cfg;

    ram_config_init(&cfg);
    CHECK(ram_config_parse_line(&cfg, "size_mib=0", strlen("size_mib=0")) == 0,
          "size_mib=0 rejected");
    CHECK(cfg.size_mib == RAM_CONFIG_SIZE_MIB_MIN,
          "size_mib=0 clamped to %zu, got %zu",
          (size_t)RAM_CONFIG_SIZE_MIB_MIN, cfg.size_mib);

    ram_config_init(&cfg);
    CHECK(ram_config_parse_line(&cfg, "size_mib=999999999",
                                strlen("size_mib=999999999")) == 0,
          "size_mib huge rejected");
    CHECK(cfg.size_mib == RAM_CONFIG_SIZE_MIB_MAX,
          "size_mib huge clamped to %zu, got %zu",
          (size_t)RAM_CONFIG_SIZE_MIB_MAX, cfg.size_mib);

    ram_config_init(&cfg);
    CHECK(ram_config_parse_line(&cfg, "passes=0", strlen("passes=0")) == 0,
          "passes=0 rejected");
    CHECK(cfg.passes == RAM_CONFIG_PASSES_MIN,
          "passes=0 clamped to %u, got %u", RAM_CONFIG_PASSES_MIN, cfg.passes);

    ram_config_init(&cfg);
    CHECK(ram_config_parse_line(&cfg, "passes=999999999",
                                strlen("passes=999999999")) == 0,
          "passes huge rejected");
    CHECK(cfg.passes == RAM_CONFIG_PASSES_MAX,
          "passes huge clamped to %u, got %u", RAM_CONFIG_PASSES_MAX, cfg.passes);

    /* The seed has no range: the full uint64_t is legal, not clamped. */
    ram_config_init(&cfg);
    CHECK(ram_config_parse_line(&cfg, "seed=18446744073709551615",
                                strlen("seed=18446744073709551615")) == 0,
          "seed max rejected");
    CHECK(cfg.seed == 18446744073709551615ull, "seed max not preserved");
}

static void test_load_missing_file(void)
{
    ram_config cfg;
    size_t rejected = 42;

    ram_config_init(&cfg);
    CHECK(ram_config_load(&cfg, "/tmp/no-such-ram-pattern.conf", &rejected) == 0,
          "missing file should load as defaults");
    CHECK(rejected == 0u, "missing file reported %zu rejected lines", rejected);
    CHECK(cfg.size_mib == 512u && cfg.passes == 4u && cfg.seed == 24242ull,
          "missing file changed a default");
}

static void test_load_file(void)
{
    char tmpl[] = "/tmp/ram-pattern-config-XXXXXX";
    const char *body =
        "# generated by the host test\n"
        "\n"
        "size_mib = 768   \n"
        "passes=7\n"
        "seed=4242\r\n"
        "size_mib=bogus\n";
    int fd = mkstemp(tmpl);
    FILE *f;
    ram_config cfg;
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

    ram_config_init(&cfg);
    CHECK(ram_config_load(&cfg, tmpl, &rejected) == 0, "load of %s failed", tmpl);
    CHECK(rejected == 1u, "expected 1 rejected line, got %zu", rejected);
    CHECK(cfg.size_mib == 768u, "size_mib %zu, want 768", cfg.size_mib);
    CHECK(cfg.passes == 7u, "passes %u, want 7", cfg.passes);
    CHECK(cfg.seed == 4242ull, "seed %llu, want 4242",
          (unsigned long long)cfg.seed);

    unlink(tmpl);
}

int main(void)
{
    test_defaults();
    test_full_file();
    test_partial_file();
    test_comments_and_whitespace();
    test_garbage_rejected();
    test_out_of_range_clamped();
    test_load_missing_file();
    test_load_file();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("ram-pattern: config parser OK\n");
    return 0;
}
