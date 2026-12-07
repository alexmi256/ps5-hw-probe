/*
 * Host tests for payloads/gpu-soak/src/{config.c,soak.c}.
 *
 * The schedule is the point: gpu-soak's verdict comes from a loop that submits
 * repeatedly and verifies sparingly, so a schedule bug (verifying too often,
 * or not stopping after N timeouts) would either waste the console's time or
 * miss the ring timeout entirely. Every rule is pinned here with scripted
 * outcomes — no console, no clock injection for the iteration-bounded cases —
 * so it is part of `make check`.
 *
 *   - config parser: defaults, full/partial files, comments/whitespace,
 *     garbage rejection, out-of-range clamping, missing file.
 *   - marker value: deterministic, fresh per iteration.
 *   - iteration-bounded scheduling: verify every verify_every and always the
 *     last fenced iteration, never twice.
 *   - stop-after-N-timeouts: a single timeout keeps going; the Nth stops the
 *     loop even with iterations left.
 *   - time-bounded: iterations == 0 runs against the wall clock and ticks.
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../payloads/gpu-soak/src/config.h"
#include "../../payloads/gpu-soak/src/soak.h"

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

/* ---- config parser ----------------------------------------------------- */

static void test_config_defaults(void)
{
    gpu_soak_config cfg;

    gpu_soak_config_init(&cfg);
    CHECK(cfg.seconds == 30u, "default seconds %u, want 30", cfg.seconds);
    CHECK(cfg.iterations == 0ull, "default iterations %llu, want 0",
          (unsigned long long)cfg.iterations);
    CHECK(cfg.seed == 24242ull, "default seed %llu, want 24242",
          (unsigned long long)cfg.seed);
    CHECK(cfg.fence_timeout_ms == 2000u, "default fence_timeout_ms %u, want 2000",
          cfg.fence_timeout_ms);
    CHECK(cfg.verify_every == 100u, "default verify_every %u, want 100",
          cfg.verify_every);
    CHECK(cfg.max_timeouts == 3u, "default max_timeouts %u, want 3",
          cfg.max_timeouts);
    CHECK(cfg.init_timeout_ms == 5000u, "default init_timeout_ms %u, want 5000",
          cfg.init_timeout_ms);
    CHECK(cfg.teardown_call == 0u, "default teardown_call %u, want 0",
          cfg.teardown_call);
}

static void test_config_parse(void)
{
    gpu_soak_config cfg;

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "seconds=60",
                                     strlen("seconds=60")) == 0,
          "seconds=60 rejected");
    CHECK(gpu_soak_config_parse_line(&cfg, "iterations=5000",
                                     strlen("iterations=5000")) == 0,
          "iterations=5000 rejected");
    CHECK(gpu_soak_config_parse_line(&cfg, "seed=999", strlen("seed=999")) == 0,
          "seed=999 rejected");
    CHECK(gpu_soak_config_parse_line(&cfg, "fence_timeout_ms=1500",
                                     strlen("fence_timeout_ms=1500")) == 0,
          "fence_timeout_ms=1500 rejected");
    CHECK(gpu_soak_config_parse_line(&cfg, "verify_every=50",
                                     strlen("verify_every=50")) == 0,
          "verify_every=50 rejected");
    CHECK(gpu_soak_config_parse_line(&cfg, "max_timeouts=5",
                                     strlen("max_timeouts=5")) == 0,
          "max_timeouts=5 rejected");
    CHECK(gpu_soak_config_parse_line(&cfg, "init_timeout_ms=7500",
                                     strlen("init_timeout_ms=7500")) == 0,
          "init_timeout_ms=7500 rejected");
    CHECK(gpu_soak_config_parse_line(&cfg, "teardown_call=1",
                                     strlen("teardown_call=1")) == 0,
          "teardown_call=1 rejected");

    CHECK(cfg.seconds == 60u, "seconds %u, want 60", cfg.seconds);
    CHECK(cfg.iterations == 5000ull, "iterations %llu, want 5000",
          (unsigned long long)cfg.iterations);
    CHECK(cfg.seed == 999ull, "seed %llu, want 999", (unsigned long long)cfg.seed);
    CHECK(cfg.fence_timeout_ms == 1500u, "fence_timeout_ms %u, want 1500",
          cfg.fence_timeout_ms);
    CHECK(cfg.verify_every == 50u, "verify_every %u, want 50", cfg.verify_every);
    CHECK(cfg.max_timeouts == 5u, "max_timeouts %u, want 5", cfg.max_timeouts);
    CHECK(cfg.init_timeout_ms == 7500u, "init_timeout_ms %u, want 7500",
          cfg.init_timeout_ms);
    CHECK(cfg.teardown_call == 1u, "teardown_call %u, want 1",
          cfg.teardown_call);
}

static void test_config_partial(void)
{
    gpu_soak_config cfg;

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "seconds=45",
                                     strlen("seconds=45")) == 0,
          "seconds=45 rejected");
    CHECK(cfg.seconds == 45u, "seconds %u, want 45", cfg.seconds);
    /* Everything else stays at its default. */
    CHECK(cfg.iterations == 0ull && cfg.seed == 24242ull &&
          cfg.fence_timeout_ms == 2000u && cfg.verify_every == 100u &&
          cfg.max_timeouts == 3u && cfg.init_timeout_ms == 5000u &&
          cfg.teardown_call == 0u,
          "a partial file changed a field it did not name");
}

static void test_config_comments_and_whitespace(void)
{
    static const char *lines[] = {
        "",
        "   ",
        "\t\t",
        "# a comment",
        "  # indented comment",
        "; alternate comment",
        " seconds = 90  ",
        "\tverify_every\t=\t25\t",
        "no equals sign here",
        "unknown_key=42",
    };
    gpu_soak_config cfg;
    size_t i;

    gpu_soak_config_init(&cfg);
    for (i = 0; i < sizeof lines / sizeof lines[0]; i++) {
        CHECK(gpu_soak_config_parse_line(&cfg, lines[i], strlen(lines[i])) == 0,
              "line %zu ('%s') should be tolerated", i, lines[i]);
    }
    CHECK(cfg.seconds == 90u, "seconds %u, want 90", cfg.seconds);
    CHECK(cfg.verify_every == 25u, "verify_every %u, want 25", cfg.verify_every);
}

static void test_config_garbage_rejected(void)
{
    static const char *lines[] = {
        "seconds=abc",
        "seconds=30x",
        "seconds=",
        "iterations=banana",
        "iterations=-1",
        "seed=",
        "seed=12x3",
        "fence_timeout_ms=",
        "fence_timeout_ms=1.5",
        "verify_every=nope",
        "max_timeouts=",
        "max_timeouts=3x",
        "init_timeout_ms=",
        "init_timeout_ms=abc",
        "seed=18446744073709551616", /* overflows uint64_t */
    };
    gpu_soak_config cfg;
    size_t i;

    gpu_soak_config_init(&cfg);
    for (i = 0; i < sizeof lines / sizeof lines[0]; i++) {
        CHECK(gpu_soak_config_parse_line(&cfg, lines[i], strlen(lines[i])) == -1,
              "garbage line '%s' should be rejected", lines[i]);
    }
    CHECK(cfg.seconds == 30u && cfg.iterations == 0ull && cfg.seed == 24242ull &&
          cfg.fence_timeout_ms == 2000u && cfg.verify_every == 100u &&
          cfg.max_timeouts == 3u && cfg.init_timeout_ms == 5000u &&
          cfg.teardown_call == 0u,
          "garbage changed a field");
}

static void test_config_clamp(void)
{
    gpu_soak_config cfg;

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "seconds=0", strlen("seconds=0")) == 0,
          "seconds=0 rejected");
    CHECK(cfg.seconds == GPU_SOAK_CONFIG_SECONDS_MIN,
          "seconds=0 clamped to %u, got %u", GPU_SOAK_CONFIG_SECONDS_MIN,
          cfg.seconds);

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "seconds=999999999",
                                     strlen("seconds=999999999")) == 0,
          "seconds huge rejected");
    CHECK(cfg.seconds == GPU_SOAK_CONFIG_SECONDS_MAX,
          "seconds huge clamped to %u, got %u", GPU_SOAK_CONFIG_SECONDS_MAX,
          cfg.seconds);

    /* iterations=0 is legal (time-bounded) and must survive unclamped. */
    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "iterations=0",
                                     strlen("iterations=0")) == 0,
          "iterations=0 rejected");
    CHECK(cfg.iterations == 0ull, "iterations=0 changed to %llu",
          (unsigned long long)cfg.iterations);

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "iterations=999999999",
                                     strlen("iterations=999999999")) == 0,
          "iterations huge rejected");
    CHECK(cfg.iterations == GPU_SOAK_CONFIG_ITERATIONS_MAX,
          "iterations huge clamped to %u, got %llu",
          GPU_SOAK_CONFIG_ITERATIONS_MAX,
          (unsigned long long)cfg.iterations);

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "fence_timeout_ms=0",
                                     strlen("fence_timeout_ms=0")) == 0,
          "fence_timeout_ms=0 rejected");
    CHECK(cfg.fence_timeout_ms == GPU_SOAK_CONFIG_FENCE_TIMEOUT_MS_MIN,
          "fence_timeout_ms=0 clamped to %u, got %u",
          GPU_SOAK_CONFIG_FENCE_TIMEOUT_MS_MIN, cfg.fence_timeout_ms);

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "fence_timeout_ms=999999999",
                                     strlen("fence_timeout_ms=999999999")) == 0,
          "fence_timeout_ms huge rejected");
    CHECK(cfg.fence_timeout_ms == GPU_SOAK_CONFIG_FENCE_TIMEOUT_MS_MAX,
          "fence_timeout_ms huge clamped to %u, got %u",
          GPU_SOAK_CONFIG_FENCE_TIMEOUT_MS_MAX, cfg.fence_timeout_ms);

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "verify_every=0",
                                     strlen("verify_every=0")) == 0,
          "verify_every=0 rejected");
    CHECK(cfg.verify_every == GPU_SOAK_CONFIG_VERIFY_EVERY_MIN,
          "verify_every=0 clamped to %u, got %u",
          GPU_SOAK_CONFIG_VERIFY_EVERY_MIN, cfg.verify_every);

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "verify_every=999999999",
                                     strlen("verify_every=999999999")) == 0,
          "verify_every huge rejected");
    CHECK(cfg.verify_every == GPU_SOAK_CONFIG_VERIFY_EVERY_MAX,
          "verify_every huge clamped to %u, got %u",
          GPU_SOAK_CONFIG_VERIFY_EVERY_MAX, cfg.verify_every);

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "max_timeouts=0",
                                     strlen("max_timeouts=0")) == 0,
          "max_timeouts=0 rejected");
    CHECK(cfg.max_timeouts == GPU_SOAK_CONFIG_MAX_TIMEOUTS_MIN,
          "max_timeouts=0 clamped to %u, got %u",
          GPU_SOAK_CONFIG_MAX_TIMEOUTS_MIN, cfg.max_timeouts);

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "max_timeouts=999999999",
                                     strlen("max_timeouts=999999999")) == 0,
          "max_timeouts huge rejected");
    CHECK(cfg.max_timeouts == GPU_SOAK_CONFIG_MAX_TIMEOUTS_MAX,
          "max_timeouts huge clamped to %u, got %u",
          GPU_SOAK_CONFIG_MAX_TIMEOUTS_MAX, cfg.max_timeouts);

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "init_timeout_ms=0",
                                     strlen("init_timeout_ms=0")) == 0,
          "init_timeout_ms=0 rejected");
    CHECK(cfg.init_timeout_ms == GPU_SOAK_CONFIG_INIT_TIMEOUT_MS_MIN,
          "init_timeout_ms=0 clamped to %u, got %u",
          GPU_SOAK_CONFIG_INIT_TIMEOUT_MS_MIN, cfg.init_timeout_ms);

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "init_timeout_ms=999999999",
                                     strlen("init_timeout_ms=999999999")) == 0,
          "init_timeout_ms huge rejected");
    CHECK(cfg.init_timeout_ms == GPU_SOAK_CONFIG_INIT_TIMEOUT_MS_MAX,
          "init_timeout_ms huge clamped to %u, got %u",
          GPU_SOAK_CONFIG_INIT_TIMEOUT_MS_MAX, cfg.init_timeout_ms);

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "teardown_call=0",
                                     strlen("teardown_call=0")) == 0,
          "teardown_call=0 rejected");
    CHECK(cfg.teardown_call == GPU_SOAK_CONFIG_TEARDOWN_CALL_MIN,
          "teardown_call=0 clamped to %u, got %u",
          GPU_SOAK_CONFIG_TEARDOWN_CALL_MIN, cfg.teardown_call);

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "teardown_call=2",
                                     strlen("teardown_call=2")) == 0,
          "teardown_call=2 rejected");
    CHECK(cfg.teardown_call == GPU_SOAK_CONFIG_TEARDOWN_CALL_MAX,
          "teardown_call=2 clamped to %u, got %u",
          GPU_SOAK_CONFIG_TEARDOWN_CALL_MAX, cfg.teardown_call);

    /* The seed has no range: the full uint64_t is legal, not clamped. */
    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_parse_line(&cfg, "seed=18446744073709551615",
                                     strlen("seed=18446744073709551615")) == 0,
          "seed max rejected");
    CHECK(cfg.seed == 18446744073709551615ull, "seed max not preserved");
}

static void test_config_load_missing_file(void)
{
    gpu_soak_config cfg;
    size_t rejected = 42;

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_load(&cfg, "/tmp/no-such-gpu-soak.conf", &rejected) == 0,
          "missing file should load as defaults");
    CHECK(rejected == 0u, "missing file reported %zu rejected lines", rejected);
    CHECK(cfg.seconds == 30u && cfg.iterations == 0ull && cfg.seed == 24242ull &&
          cfg.fence_timeout_ms == 2000u && cfg.verify_every == 100u &&
          cfg.max_timeouts == 3u && cfg.init_timeout_ms == 5000u &&
          cfg.teardown_call == 0u,
          "missing file changed a default");
}

static void test_config_load_file(void)
{
    char tmpl[] = "/tmp/gpu-soak-config-XXXXXX";
    const char *body =
        "# generated by the host test\n"
        "\n"
        "seconds = 120   \n"
        "iterations=7\n"
        "seed=4242\r\n"
        "fence_timeout_ms=2500\n"
        "verify_every=8\n"
        "max_timeouts=9\n"
        "init_timeout_ms=8000\n"
        "teardown_call=1\n"
        "iterations=bogus\n";
    int fd = mkstemp(tmpl);
    FILE *f;
    gpu_soak_config cfg;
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

    gpu_soak_config_init(&cfg);
    CHECK(gpu_soak_config_load(&cfg, tmpl, &rejected) == 0, "load of %s failed",
          tmpl);
    CHECK(rejected == 1u, "expected 1 rejected line, got %zu", rejected);
    CHECK(cfg.seconds == 120u, "seconds %u, want 120", cfg.seconds);
    CHECK(cfg.iterations == 7ull, "iterations %llu, want 7",
          (unsigned long long)cfg.iterations);
    CHECK(cfg.seed == 4242ull, "seed %llu, want 4242",
          (unsigned long long)cfg.seed);
    CHECK(cfg.fence_timeout_ms == 2500u, "fence_timeout_ms %u, want 2500",
          cfg.fence_timeout_ms);
    CHECK(cfg.verify_every == 8u, "verify_every %u, want 8", cfg.verify_every);
    CHECK(cfg.max_timeouts == 9u, "max_timeouts %u, want 9", cfg.max_timeouts);
    CHECK(cfg.init_timeout_ms == 8000u, "init_timeout_ms %u, want 8000",
          cfg.init_timeout_ms);
    CHECK(cfg.teardown_call == 1u, "teardown_call %u, want 1",
          cfg.teardown_call);

    unlink(tmpl);
}

/* ---- schedule ---------------------------------------------------------- */

static void test_marker_value(void)
{
    uint64_t a = gpu_soak_marker_value(0x5EED, 0);
    uint64_t b = gpu_soak_marker_value(0x5EED, 1);
    uint64_t a2 = gpu_soak_marker_value(0x5EED, 0);

    CHECK(a == a2, "marker value not deterministic");
    CHECK(a != b, "marker value identical across iterations");
}

typedef struct {
    uint64_t fixed_us;          /* elapsed_us reported for every iteration */
    const uint64_t *timeouts;   /* 0-based iteration indices that time out */
    size_t timeout_count;
    int all_timeout;            /* if set, every iteration times out */
    uint64_t calls;
    uint64_t last_iter;
    uint64_t last_value;
} fake_submit;

static int fake_submit_fn(void *ctx, uint64_t iter, uint64_t value,
                          gpu_soak_fence *fence)
{
    fake_submit *f = ctx;
    size_t i;
    int timed_out = f->all_timeout;

    f->calls++;
    f->last_iter = iter;
    f->last_value = value;

    for (i = 0; i < f->timeout_count; i++) {
        if (f->timeouts[i] == iter) {
            timed_out = 1;
            break;
        }
    }

    fence->elapsed_us = f->fixed_us;
    fence->fenced = timed_out ? 0 : 1;
    return 0;
}

typedef struct {
    uint64_t iters[256];
    size_t count;
} fake_verify;

static int fake_verify_fn(void *ctx, uint64_t iter, uint64_t value)
{
    fake_verify *v = ctx;

    (void)value;
    if (v->count < sizeof v->iters / sizeof v->iters[0]) {
        v->iters[v->count] = iter;
    }
    v->count++;
    return 0;
}

static void count_tick(void *ctx, uint64_t elapsed_s, uint64_t submits,
                       uint64_t timeouts, uint64_t max_fence_us)
{
    int *n = ctx;

    (void)elapsed_s;
    (void)submits;
    (void)timeouts;
    (void)max_fence_us;
    (*n)++;
}

static void test_iteration_bounded_verify_schedule(void)
{
    gpu_soak_opts opts;
    gpu_soak_result r;
    fake_submit fs;
    fake_verify fv;
    size_t i;

    memset(&opts, 0, sizeof opts);
    opts.iterations = 100;
    opts.verify_every = 10;
    opts.max_timeouts = 3;

    memset(&fs, 0, sizeof fs);
    fs.fixed_us = 15500;
    memset(&fv, 0, sizeof fv);

    CHECK(gpu_soak_run(&opts, 0x5EED, fake_submit_fn, &fs, fake_verify_fn, &fv,
                       NULL, NULL, NULL, NULL, &r) == 0,
          "iteration-bounded run failed");
    CHECK(r.submits == 100, "submits %lu, want 100", (unsigned long)r.submits);
    CHECK(r.fenced == 100, "fenced %lu, want 100", (unsigned long)r.fenced);
    CHECK(r.timeouts == 0, "timeouts %lu, want 0", (unsigned long)r.timeouts);
    CHECK(fv.count == 10, "verify count %lu, want 10", (unsigned long)fv.count);
    for (i = 0; i < fv.count; i++) {
        CHECK(fv.iters[i] == (uint64_t)((i + 1) * 10),
              "verify[%zu] iter %lu, want %zu", i, (unsigned long)fv.iters[i],
              (i + 1) * 10);
    }

    /* The submit callback saw the last iteration and its marker value. */
    CHECK(fs.last_iter == 99, "last submit iter %lu, want 99",
          (unsigned long)fs.last_iter);
    CHECK(fs.last_value == gpu_soak_marker_value(0x5EED, 99),
          "last marker value did not match gpu_soak_marker_value");

    /* Stats: uniform 15500 us fences. */
    CHECK(r.max_fence_us == 15500, "max_fence_us %lu, want 15500",
          (unsigned long)r.max_fence_us);
    CHECK(r.fence_sum_us == 100ull * 15500ull, "fence_sum_us %lu, want %llu",
          (unsigned long)r.fence_sum_us, (unsigned long long)(100ull * 15500ull));
}

static void test_verify_always_last(void)
{
    gpu_soak_opts opts;
    gpu_soak_result r;
    fake_submit fs;
    fake_verify fv;

    memset(&opts, 0, sizeof opts);
    opts.iterations = 7;
    opts.verify_every = 10; /* no in-loop multiple of 7 */
    opts.max_timeouts = 3;
    memset(&fs, 0, sizeof fs);
    fs.fixed_us = 1000;
    memset(&fv, 0, sizeof fv);

    CHECK(gpu_soak_run(&opts, 7, fake_submit_fn, &fs, fake_verify_fn, &fv,
                       NULL, NULL, NULL, NULL, &r) == 0,
          "run failed");
    CHECK(r.submits == 7, "submits %lu, want 7", (unsigned long)r.submits);
    CHECK(fv.count == 1, "verify count %lu, want 1", (unsigned long)fv.count);
    CHECK(fv.iters[0] == 7, "last verify iter %lu, want 7",
          (unsigned long)fv.iters[0]);
}

static void test_verify_last_not_double(void)
{
    gpu_soak_opts opts;
    gpu_soak_result r;
    fake_submit fs;
    fake_verify fv;

    memset(&opts, 0, sizeof opts);
    opts.iterations = 10;
    opts.verify_every = 10; /* last is also a multiple */
    opts.max_timeouts = 3;
    memset(&fs, 0, sizeof fs);
    memset(&fv, 0, sizeof fv);

    CHECK(gpu_soak_run(&opts, 7, fake_submit_fn, &fs, fake_verify_fn, &fv,
                       NULL, NULL, NULL, NULL, &r) == 0,
          "run failed");
    CHECK(r.submits == 10, "submits %lu, want 10", (unsigned long)r.submits);
    CHECK(fv.count == 1, "verify count %lu, want 1 (no double)",
          (unsigned long)fv.count);
    CHECK(fv.iters[0] == 10, "verify iter %lu, want 10",
          (unsigned long)fv.iters[0]);
}

static void test_stop_after_max_timeouts(void)
{
    gpu_soak_opts opts;
    gpu_soak_result r;
    fake_submit fs;
    fake_verify fv;

    memset(&opts, 0, sizeof opts);
    opts.iterations = 100;
    opts.verify_every = 100;
    opts.max_timeouts = 3;
    memset(&fs, 0, sizeof fs);
    fs.all_timeout = 1;
    fs.fixed_us = 2000000;
    memset(&fv, 0, sizeof fv);

    CHECK(gpu_soak_run(&opts, 7, fake_submit_fn, &fs, fake_verify_fn, &fv,
                       NULL, NULL, NULL, NULL, &r) == 0,
          "run failed");
    CHECK(r.submits == 3, "submits %lu, want 3 (stopped after 3 timeouts)",
          (unsigned long)r.submits);
    CHECK(r.timeouts == 3, "timeouts %lu, want 3", (unsigned long)r.timeouts);
    CHECK(r.fenced == 0, "fenced %lu, want 0", (unsigned long)r.fenced);
    CHECK(fv.count == 0, "no verify on a timeout, got %lu",
          (unsigned long)fv.count);
}

static void test_single_timeout_keeps_going(void)
{
    gpu_soak_opts opts;
    gpu_soak_result r;
    fake_submit fs;
    fake_verify fv;
    uint64_t timeouts[1] = {0};

    memset(&opts, 0, sizeof opts);
    opts.iterations = 5;
    opts.verify_every = 100;
    opts.max_timeouts = 3;
    memset(&fs, 0, sizeof fs);
    fs.timeouts = timeouts;
    fs.timeout_count = 1;
    fs.fixed_us = 1000;
    memset(&fv, 0, sizeof fv);

    CHECK(gpu_soak_run(&opts, 7, fake_submit_fn, &fs, fake_verify_fn, &fv,
                       NULL, NULL, NULL, NULL, &r) == 0,
          "run failed");
    CHECK(r.submits == 5, "submits %lu, want 5", (unsigned long)r.submits);
    CHECK(r.timeouts == 1, "timeouts %lu, want 1", (unsigned long)r.timeouts);
    CHECK(r.fenced == 4, "fenced %lu, want 4", (unsigned long)r.fenced);
    /* The only verify is the last fenced iteration (5). */
    CHECK(fv.count == 1 && fv.iters[0] == 5, "verify count %lu, want 1 at 5",
          (unsigned long)fv.count);
}

static void test_interleaved_timeouts_stop(void)
{
    gpu_soak_opts opts;
    gpu_soak_result r;
    fake_submit fs;
    fake_verify fv;
    uint64_t timeouts[3] = {1, 3, 5}; /* ok, timeout, ok, timeout, ok, timeout */

    memset(&opts, 0, sizeof opts);
    opts.iterations = 100;
    opts.verify_every = 100;
    opts.max_timeouts = 3;
    memset(&fs, 0, sizeof fs);
    fs.timeouts = timeouts;
    fs.timeout_count = 3;
    memset(&fv, 0, sizeof fv);

    CHECK(gpu_soak_run(&opts, 7, fake_submit_fn, &fs, fake_verify_fn, &fv,
                       NULL, NULL, NULL, NULL, &r) == 0,
          "run failed");
    CHECK(r.submits == 6, "submits %lu, want 6 (3 ok + 3 timeouts)",
          (unsigned long)r.submits);
    CHECK(r.timeouts == 3, "timeouts %lu, want 3", (unsigned long)r.timeouts);
    CHECK(r.fenced == 3, "fenced %lu, want 3", (unsigned long)r.fenced);
}

static void test_time_bounded(void)
{
    gpu_soak_opts opts;
    gpu_soak_result r;
    fake_submit fs;
    int ticks = 0;

    memset(&opts, 0, sizeof opts);
    opts.iterations = 0; /* time-bounded */
    opts.seconds = 1;
    opts.verify_every = 1000;
    opts.max_timeouts = 3;
    memset(&fs, 0, sizeof fs);
    fs.fixed_us = 0; /* instant fence */

    CHECK(gpu_soak_run(&opts, 7, fake_submit_fn, &fs, NULL, NULL, count_tick,
                       &ticks, NULL, NULL, &r) == 0,
          "time-bounded run failed");
    CHECK(r.submits > 0, "time-bounded run submitted nothing");
    CHECK(r.timeouts == 0, "timeouts %lu, want 0", (unsigned long)r.timeouts);
    CHECK(r.elapsed_us >= 900000, "elapsed_us %lu, want >= 900000",
          (unsigned long)r.elapsed_us);
    CHECK(r.elapsed_us < 5000000, "elapsed_us %lu, want < 5000000",
          (unsigned long)r.elapsed_us);
    CHECK(ticks >= 1, "per-second tick never fired");
}

static void test_invalid_bounds(void)
{
    gpu_soak_opts opts;
    gpu_soak_result r;
    fake_submit fs;

    memset(&opts, 0, sizeof opts);
    opts.iterations = 0;
    opts.seconds = 0; /* both zero: no bound at all */
    memset(&fs, 0, sizeof fs);

    CHECK(gpu_soak_run(&opts, 7, fake_submit_fn, &fs, NULL, NULL, NULL, NULL,
                       NULL, NULL, &r) == -1,
          "both-zero bounds must be refused");

    CHECK(gpu_soak_run(&opts, 7, NULL, &fs, NULL, NULL, NULL, NULL, NULL, NULL,
                       &r) == -1,
          "NULL submit must be refused");
}

int main(void)
{
    test_config_defaults();
    test_config_parse();
    test_config_partial();
    test_config_comments_and_whitespace();
    test_config_garbage_rejected();
    test_config_clamp();
    test_config_load_missing_file();
    test_config_load_file();
    test_marker_value();
    test_iteration_bounded_verify_schedule();
    test_verify_always_last();
    test_verify_last_not_double();
    test_stop_after_max_timeouts();
    test_single_timeout_keeps_going();
    test_interleaved_timeouts_stop();
    test_time_bounded();
    test_invalid_bounds();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("gpu-soak: config + soak schedule OK\n");
    return 0;
}
