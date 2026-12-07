/*
 * Host tests for payloads/gpu-smoke/src/config.c.
 *
 * The parser decides what a run actually did (fence deadline, iteration count,
 * marker seed), so it is pinned here before the payload ever runs: defaults, a
 * full and a partial file, comments and whitespace, garbage values that must be
 * rejected, and out-of-range values that must be clamped. All of it runs
 * without a console, so it is part of `make check`.
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../payloads/gpu-smoke/src/config.h"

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
    gpu_config cfg;

    gpu_config_init(&cfg);
    CHECK(cfg.fence_timeout_ms == 3000u, "default fence_timeout_ms %u, want 3000",
          cfg.fence_timeout_ms);
    CHECK(cfg.iterations == 1u, "default iterations %u, want 1", cfg.iterations);
    CHECK(cfg.value_seed == 24242ull, "default value_seed %llu, want 24242",
          (unsigned long long)cfg.value_seed);
    CHECK(cfg.strategy == GPU_STRATEGY_PLAIN,
          "default strategy %d, want plain (%d)", (int)cfg.strategy,
          (int)GPU_STRATEGY_PLAIN);
    CHECK(cfg.submit_mode == 0, "default submit_mode %d, want 0",
          cfg.submit_mode);
    CHECK(cfg.init_timeout_ms == 5000u,
          "default init_timeout_ms %u, want 5000", cfg.init_timeout_ms);
    CHECK(cfg.teardown_call == 0u, "default teardown_call %u, want 0",
          cfg.teardown_call);
}

static void test_strategy_selection(void)
{
    static const struct {
        const char *line;
        gpu_strategy want;
    } cases[] = {
        {"strategy=plain", GPU_STRATEGY_PLAIN},
        {"strategy=wait_clear", GPU_STRATEGY_WAIT_CLEAR},
        {"strategy=reset", GPU_STRATEGY_RESET},
        {"strategy=set_mode", GPU_STRATEGY_SET_MODE},
        {"strategy=multi", GPU_STRATEGY_MULTI},
    };
    static const char *invalid[] = {
        "strategy=",
        "strategy=wait-clear",
        "strategy=PLAIN",
        "strategy=unknown",
        "strategy=wait_clear x",
    };
    gpu_config cfg;
    size_t i;

    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        gpu_config_init(&cfg);
        CHECK(gpu_config_parse_line(&cfg, cases[i].line,
                                    strlen(cases[i].line)) == 0,
              "%s rejected", cases[i].line);
        CHECK(cfg.strategy == cases[i].want,
              "%s selected %d, want %d", cases[i].line, (int)cfg.strategy,
              (int)cases[i].want);
    }

    for (i = 0; i < sizeof invalid / sizeof invalid[0]; i++) {
        gpu_config_init(&cfg);
        CHECK(gpu_config_parse_line(&cfg, invalid[i], strlen(invalid[i])) == -1,
              "invalid strategy '%s' should be rejected", invalid[i]);
        CHECK(cfg.strategy == GPU_STRATEGY_PLAIN,
              "invalid strategy '%s' changed the selection to %d", invalid[i],
              (int)cfg.strategy);
    }
}

static void test_submit_mode_clamped(void)
{
    gpu_config cfg;

    gpu_config_init(&cfg);
    CHECK(gpu_config_parse_line(&cfg, "submit_mode=7",
                                strlen("submit_mode=7")) == 0,
          "submit_mode=7 rejected");
    CHECK(cfg.submit_mode == 7, "submit_mode %d, want 7", cfg.submit_mode);

    gpu_config_init(&cfg);
    CHECK(gpu_config_parse_line(&cfg, "submit_mode=2147483647",
                                strlen("submit_mode=2147483647")) == 0,
          "submit_mode max rejected");
    CHECK(cfg.submit_mode == GPU_CONFIG_SUBMIT_MODE_MAX,
          "submit_mode max got %d, want %d", cfg.submit_mode,
          GPU_CONFIG_SUBMIT_MODE_MAX);

    gpu_config_init(&cfg);
    CHECK(gpu_config_parse_line(&cfg, "submit_mode=2147483648",
                                strlen("submit_mode=2147483648")) == 0,
          "submit_mode over max rejected");
    CHECK(cfg.submit_mode == GPU_CONFIG_SUBMIT_MODE_MAX,
          "submit_mode over max got %d, want clamp %d", cfg.submit_mode,
          GPU_CONFIG_SUBMIT_MODE_MAX);

    gpu_config_init(&cfg);
    CHECK(gpu_config_parse_line(&cfg, "submit_mode=999999999999",
                                strlen("submit_mode=999999999999")) == 0,
          "submit_mode huge rejected");
    CHECK(cfg.submit_mode == GPU_CONFIG_SUBMIT_MODE_MAX,
          "submit_mode huge got %d, want clamp %d", cfg.submit_mode,
          GPU_CONFIG_SUBMIT_MODE_MAX);

    gpu_config_init(&cfg);
    CHECK(gpu_config_parse_line(&cfg, "submit_mode=-1",
                                strlen("submit_mode=-1")) == -1,
          "negative submit_mode should be rejected");
    CHECK(cfg.submit_mode == 0, "rejected submit_mode changed the value to %d",
          cfg.submit_mode);
}

static void test_full_file(void)
{
    gpu_config cfg;

    gpu_config_init(&cfg);
    CHECK(gpu_config_parse_line(&cfg, "fence_timeout_ms=5000",
                                strlen("fence_timeout_ms=5000")) == 0,
          "fence_timeout_ms=5000 rejected");
    CHECK(gpu_config_parse_line(&cfg, "iterations=4",
                                strlen("iterations=4")) == 0,
          "iterations=4 rejected");
    CHECK(gpu_config_parse_line(&cfg, "value_seed=999",
                                strlen("value_seed=999")) == 0,
          "value_seed=999 rejected");
    CHECK(gpu_config_parse_line(&cfg, "strategy=multi",
                                strlen("strategy=multi")) == 0,
          "strategy=multi rejected");
    CHECK(gpu_config_parse_line(&cfg, "submit_mode=3",
                                strlen("submit_mode=3")) == 0,
          "submit_mode=3 rejected");
    CHECK(gpu_config_parse_line(&cfg, "init_timeout_ms=7000",
                                strlen("init_timeout_ms=7000")) == 0,
          "init_timeout_ms=7000 rejected");
    CHECK(gpu_config_parse_line(&cfg, "teardown_call=1",
                                strlen("teardown_call=1")) == 0,
          "teardown_call=1 rejected");

    CHECK(cfg.fence_timeout_ms == 5000u, "fence_timeout_ms %u, want 5000",
          cfg.fence_timeout_ms);
    CHECK(cfg.iterations == 4u, "iterations %u, want 4", cfg.iterations);
    CHECK(cfg.value_seed == 999ull, "value_seed %llu, want 999",
          (unsigned long long)cfg.value_seed);
    CHECK(cfg.strategy == GPU_STRATEGY_MULTI, "strategy %d, want multi",
          (int)cfg.strategy);
    CHECK(cfg.submit_mode == 3, "submit_mode %d, want 3", cfg.submit_mode);
    CHECK(cfg.init_timeout_ms == 7000u, "init_timeout_ms %u, want 7000",
          cfg.init_timeout_ms);
    CHECK(cfg.teardown_call == 1u, "teardown_call %u, want 1",
          cfg.teardown_call);
}

static void test_partial_file(void)
{
    gpu_config cfg;

    gpu_config_init(&cfg);
    CHECK(gpu_config_parse_line(&cfg, "iterations=3",
                                strlen("iterations=3")) == 0,
          "iterations=3 rejected");
    CHECK(cfg.iterations == 3u, "iterations %u, want 3", cfg.iterations);
    CHECK(cfg.fence_timeout_ms == 3000u,
          "fence_timeout_ms changed to %u, want default 3000",
          cfg.fence_timeout_ms);
    CHECK(cfg.value_seed == 24242ull, "value_seed changed to %llu, want default",
          (unsigned long long)cfg.value_seed);
    CHECK(cfg.strategy == GPU_STRATEGY_PLAIN,
          "strategy changed to %d, want default plain", (int)cfg.strategy);
    CHECK(cfg.submit_mode == 0, "submit_mode changed to %d, want default 0",
          cfg.submit_mode);
    CHECK(cfg.init_timeout_ms == 5000u,
          "init_timeout_ms changed to %u, want default 5000",
          cfg.init_timeout_ms);
    CHECK(cfg.teardown_call == 0u,
          "teardown_call changed to %u, want default 0", cfg.teardown_call);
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
        " fence_timeout_ms = 6000  ",
        "\titerations\t=\t2\t",
        "value_seed = 1234",
        "no equals sign here",
        "unknown_key=42",
    };
    gpu_config cfg;
    size_t i;

    gpu_config_init(&cfg);
    for (i = 0; i < sizeof lines / sizeof lines[0]; i++) {
        CHECK(gpu_config_parse_line(&cfg, lines[i], strlen(lines[i])) == 0,
              "line %zu ('%s') should be tolerated", i, lines[i]);
    }

    CHECK(cfg.fence_timeout_ms == 6000u, "fence_timeout_ms %u, want 6000",
          cfg.fence_timeout_ms);
    CHECK(cfg.iterations == 2u, "iterations %u, want 2", cfg.iterations);
    CHECK(cfg.value_seed == 1234ull, "value_seed %llu, want 1234",
          (unsigned long long)cfg.value_seed);
}

static void test_garbage_rejected(void)
{
    static const char *lines[] = {
        "fence_timeout_ms=abc",
        "fence_timeout_ms=3000x",
        "fence_timeout_ms=",
        "iterations=banana",
        "iterations=-1",
        "value_seed=",
        "value_seed=12x3",
        "value_seed=18446744073709551616", /* overflows uint64_t */
        "strategy=bogus",
        "strategy=",
        "submit_mode=abc",
        "submit_mode=",
        "submit_mode=-1",
        "init_timeout_ms=abc",
        "init_timeout_ms=",
        "teardown_call=abc",
        "teardown_call=",
        "teardown_call=-1",
    };
    gpu_config cfg;
    size_t i;

    gpu_config_init(&cfg);
    for (i = 0; i < sizeof lines / sizeof lines[0]; i++) {
        CHECK(gpu_config_parse_line(&cfg, lines[i], strlen(lines[i])) == -1,
              "garbage line '%s' should be rejected", lines[i]);
    }

    /* Rejection must leave every field untouched. */
    CHECK(cfg.fence_timeout_ms == 3000u, "garbage changed fence_timeout_ms to %u",
          cfg.fence_timeout_ms);
    CHECK(cfg.iterations == 1u, "garbage changed iterations to %u",
          cfg.iterations);
    CHECK(cfg.value_seed == 24242ull, "garbage changed value_seed to %llu",
          (unsigned long long)cfg.value_seed);
    CHECK(cfg.strategy == GPU_STRATEGY_PLAIN,
          "garbage changed strategy to %d", (int)cfg.strategy);
    CHECK(cfg.submit_mode == 0, "garbage changed submit_mode to %d",
          cfg.submit_mode);
    CHECK(cfg.init_timeout_ms == 5000u,
          "garbage changed init_timeout_ms to %u", cfg.init_timeout_ms);
    CHECK(cfg.teardown_call == 0u, "garbage changed teardown_call to %u",
          cfg.teardown_call);
}

static void test_out_of_range_clamped(void)
{
    gpu_config cfg;

    gpu_config_init(&cfg);
    CHECK(gpu_config_parse_line(&cfg, "fence_timeout_ms=0",
                                strlen("fence_timeout_ms=0")) == 0,
          "fence_timeout_ms=0 rejected");
    CHECK(cfg.fence_timeout_ms == GPU_CONFIG_FENCE_TIMEOUT_MS_MIN,
          "fence_timeout_ms=0 clamped to %u, got %u",
          GPU_CONFIG_FENCE_TIMEOUT_MS_MIN, cfg.fence_timeout_ms);

    gpu_config_init(&cfg);
    CHECK(gpu_config_parse_line(&cfg, "fence_timeout_ms=999999999",
                                strlen("fence_timeout_ms=999999999")) == 0,
          "fence_timeout_ms huge rejected");
    CHECK(cfg.fence_timeout_ms == GPU_CONFIG_FENCE_TIMEOUT_MS_MAX,
          "fence_timeout_ms huge clamped to %u, got %u",
          GPU_CONFIG_FENCE_TIMEOUT_MS_MAX, cfg.fence_timeout_ms);

    gpu_config_init(&cfg);
    CHECK(gpu_config_parse_line(&cfg, "iterations=0",
                                strlen("iterations=0")) == 0,
          "iterations=0 rejected");
    CHECK(cfg.iterations == GPU_CONFIG_ITERATIONS_MIN,
          "iterations=0 clamped to %u, got %u", GPU_CONFIG_ITERATIONS_MIN,
          cfg.iterations);

    gpu_config_init(&cfg);
    CHECK(gpu_config_parse_line(&cfg, "iterations=999999999",
                                strlen("iterations=999999999")) == 0,
          "iterations huge rejected");
    CHECK(cfg.iterations == GPU_CONFIG_ITERATIONS_MAX,
          "iterations huge clamped to %u, got %u", GPU_CONFIG_ITERATIONS_MAX,
          cfg.iterations);

    /* The seed has no range: the full uint64_t is legal, not clamped. */
    gpu_config_init(&cfg);
    CHECK(gpu_config_parse_line(&cfg, "value_seed=18446744073709551615",
                                strlen("value_seed=18446744073709551615")) == 0,
          "value_seed max rejected");
    CHECK(cfg.value_seed == 18446744073709551615ull, "value_seed max not preserved");

    gpu_config_init(&cfg);
    CHECK(gpu_config_parse_line(&cfg, "init_timeout_ms=0",
                                strlen("init_timeout_ms=0")) == 0,
          "init_timeout_ms=0 rejected");
    CHECK(cfg.init_timeout_ms == GPU_CONFIG_INIT_TIMEOUT_MS_MIN,
          "init_timeout_ms=0 clamped to %u, got %u",
          GPU_CONFIG_INIT_TIMEOUT_MS_MIN, cfg.init_timeout_ms);

    gpu_config_init(&cfg);
    CHECK(gpu_config_parse_line(&cfg, "init_timeout_ms=999999999",
                                strlen("init_timeout_ms=999999999")) == 0,
          "init_timeout_ms huge rejected");
    CHECK(cfg.init_timeout_ms == GPU_CONFIG_INIT_TIMEOUT_MS_MAX,
          "init_timeout_ms huge clamped to %u, got %u",
          GPU_CONFIG_INIT_TIMEOUT_MS_MAX, cfg.init_timeout_ms);

    gpu_config_init(&cfg);
    CHECK(gpu_config_parse_line(&cfg, "teardown_call=9",
                                strlen("teardown_call=9")) == 0,
          "teardown_call=9 rejected");
    CHECK(cfg.teardown_call == GPU_CONFIG_TEARDOWN_CALL_MAX,
          "teardown_call=9 clamped to %u, got %u",
          GPU_CONFIG_TEARDOWN_CALL_MAX, cfg.teardown_call);
}

static void test_load_missing_file(void)
{
    gpu_config cfg;
    size_t rejected = 42;

    gpu_config_init(&cfg);
    CHECK(gpu_config_load(&cfg, "/tmp/no-such-gpu-smoke.conf", &rejected) == 0,
          "missing file should load as defaults");
    CHECK(rejected == 0u, "missing file reported %zu rejected lines", rejected);
    CHECK(cfg.fence_timeout_ms == 3000u && cfg.iterations == 1u &&
          cfg.value_seed == 24242ull &&
          cfg.strategy == GPU_STRATEGY_PLAIN && cfg.submit_mode == 0 &&
          cfg.init_timeout_ms == 5000u && cfg.teardown_call == 0u,
          "missing file changed a default");
}

static void test_load_file(void)
{
    char tmpl[] = "/tmp/gpu-smoke-config-XXXXXX";
    const char *body =
        "# generated by the host test\n"
        "\n"
        "fence_timeout_ms = 7500   \n"
        "iterations=7\n"
        "value_seed=4242\r\n"
        "strategy=reset\n"
        "submit_mode=9\n"
        "init_timeout_ms=8000\n"
        "teardown_call=1\n"
        "iterations=bogus\n";
    int fd = mkstemp(tmpl);
    FILE *f;
    gpu_config cfg;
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

    gpu_config_init(&cfg);
    CHECK(gpu_config_load(&cfg, tmpl, &rejected) == 0, "load of %s failed", tmpl);
    CHECK(rejected == 1u, "expected 1 rejected line, got %zu", rejected);
    CHECK(cfg.fence_timeout_ms == 7500u, "fence_timeout_ms %u, want 7500",
          cfg.fence_timeout_ms);
    CHECK(cfg.iterations == 7u, "iterations %u, want 7", cfg.iterations);
    CHECK(cfg.value_seed == 4242ull, "value_seed %llu, want 4242",
          (unsigned long long)cfg.value_seed);
    CHECK(cfg.strategy == GPU_STRATEGY_RESET, "strategy %d, want reset",
          (int)cfg.strategy);
    CHECK(cfg.submit_mode == 9, "submit_mode %d, want 9", cfg.submit_mode);
    CHECK(cfg.init_timeout_ms == 8000u, "init_timeout_ms %u, want 8000",
          cfg.init_timeout_ms);
    CHECK(cfg.teardown_call == 1u, "teardown_call %u, want 1",
          cfg.teardown_call);

    unlink(tmpl);
}

int main(void)
{
    test_defaults();
    test_strategy_selection();
    test_submit_mode_clamped();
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
    printf("gpu-smoke: config parser OK\n");
    return 0;
}
