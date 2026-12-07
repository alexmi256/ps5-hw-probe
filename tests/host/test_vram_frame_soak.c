/*
 * Host tests for payloads/vram-frame-soak/src/config.c (the parser) and
 * src/frame.c (the frame/verify schedule and summary arithmetic).
 *
 * VideoOut is deliberately not unit-tested here: it exists only on the console
 * and the payload treats an open/register failure as a SKIP. What the host can
 * pin is every decision that happens off the console — the clamps, when the run
 * ends, when the whole region is verified, and the numbers the final record
 * reports. The shader toolchain is never touched.
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <string.h>

#include "../../payloads/vram-frame-soak/src/config.h"
#include "../../payloads/vram-frame-soak/src/frame.h"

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

#define PARSE(cfg, text)                                                       \
    vram_frame_config_parse_line((cfg), (text), strlen(text))

/* ---- config parser ---- */

static void test_config_defaults(void)
{
    vram_frame_config cfg;

    vram_frame_config_init(&cfg);
    CHECK(cfg.requested_size_mib == 4ull,
          "default requested_size_mib %llu, want 4",
          (unsigned long long)cfg.requested_size_mib);
    CHECK(cfg.size_mib == 4u, "default size_mib %zu, want 4", cfg.size_mib);
    CHECK(cfg.seconds == 60u, "default seconds %u, want 60 (bounded)",
          cfg.seconds);
    CHECK(cfg.tick_s == 60u, "default tick_s %u, want 60", cfg.tick_s);
    CHECK(cfg.frames == 0ull, "default frames %llu, want 0 (unlimited)",
          (unsigned long long)cfg.frames);
    CHECK(cfg.verify_every == 1u, "default verify_every %u, want 1",
          cfg.verify_every);
    CHECK(cfg.flip_timeout_s == 5u, "default flip_timeout_s %u, want 5",
          cfg.flip_timeout_s);
    CHECK(cfg.seed == 24242ull, "default seed %llu, want 24242",
          (unsigned long long)cfg.seed);
    CHECK(cfg.fence_timeout_ms == 5000u,
          "default fence_timeout_ms %u, want 5000", cfg.fence_timeout_ms);
    CHECK(cfg.init_timeout_ms == 5000u,
          "default init_timeout_ms %u, want 5000", cfg.init_timeout_ms);
    CHECK(cfg.teardown_call == 0u, "default teardown_call %u, want 0",
          cfg.teardown_call);
    CHECK(cfg.kernel == VRAM_KERNEL_FILL, "default kernel is not fill");
    CHECK(cfg.burn_iters == 1000u, "default burn_iters %u, want 1000",
          cfg.burn_iters);
    CHECK(cfg.queue_depth == 1u, "default queue_depth %u, want 1",
          cfg.queue_depth);
    CHECK(cfg.present == 1u, "default present %u, want 1", cfg.present);
    CHECK(cfg.log_every == 1u, "default log_every %u, want 1", cfg.log_every);
    CHECK(cfg.log_mode == PROBE_LOG_MODE_APPEND,
          "default log_mode is not append");
}

static void test_config_kernel(void)
{
    vram_frame_config cfg;

    vram_frame_config_init(&cfg);
    CHECK(PARSE(&cfg, "kernel=burn") == 0, "kernel=burn rejected");
    CHECK(cfg.kernel == VRAM_KERNEL_BURN, "kernel=burn did not take");
    CHECK(strcmp(vram_kernel_name(cfg.kernel), "burn") == 0,
          "kernel name for burn is not \"burn\"");
    CHECK(PARSE(&cfg, "kernel=fill") == 0, "kernel=fill rejected");
    CHECK(cfg.kernel == VRAM_KERNEL_FILL, "kernel=fill did not take");
    CHECK(strcmp(vram_kernel_name(cfg.kernel), "fill") == 0,
          "kernel name for fill is not \"fill\"");
    CHECK(PARSE(&cfg, "kernel=burn ") == 0,
          "kernel=burn with trailing space rejected");
    CHECK(cfg.kernel == VRAM_KERNEL_BURN, "kernel with trailing space lost");
    CHECK(PARSE(&cfg, "kernel=blur") == -1,
          "an unknown kernel was accepted");
    CHECK(cfg.kernel == VRAM_KERNEL_BURN,
          "a rejected kernel changed the selection");

    /* Selecting a kernel that was not assembled is a SKIP, never a fall back
     * to the other kernel. */
    {
        vram_kernel out = VRAM_KERNEL_FILL;

        CHECK(vram_kernel_select(VRAM_KERNEL_BURN, 324u, 0u, &out) == -1,
              "burn with no burn binary was selected");
        CHECK(out == VRAM_KERNEL_FILL,
              "a failed burn selection overwrote the output kernel");
        CHECK(vram_kernel_select(VRAM_KERNEL_FILL, 0u, 324u, &out) == -1,
              "fill with no fill binary was selected");
        CHECK(vram_kernel_select(VRAM_KERNEL_FILL, 324u, 0u, &out) == 0,
              "an available fill kernel was refused");
        CHECK(out == VRAM_KERNEL_FILL, "fill selection returned the wrong kernel");
        CHECK(vram_kernel_select(VRAM_KERNEL_BURN, 324u, 512u, &out) == 0,
              "an available burn kernel was refused");
        CHECK(out == VRAM_KERNEL_BURN,
              "burn selection returned the wrong kernel");
    }
}

static void test_config_size(void)
{
    vram_frame_config cfg;

    vram_frame_config_init(&cfg);
    CHECK(PARSE(&cfg, "size_mib=32") == 0, "size_mib=32 rejected");
    CHECK(cfg.size_mib == 32u, "size_mib=32 became %zu", cfg.size_mib);
    CHECK(PARSE(&cfg, "size_mib=64") == 0, "size_mib=64 rejected");
    CHECK(cfg.requested_size_mib == 64ull,
          "requested size was not kept separately");
    CHECK(cfg.size_mib == 32u, "size_mib=64 was not clamped to 32, got %zu",
          cfg.size_mib);
    CHECK(PARSE(&cfg, "size_mib=0") == 0, "size_mib=0 rejected");
    CHECK(cfg.size_mib == 1u, "size_mib=0 was not clamped to 1, got %zu",
          cfg.size_mib);
}

static void test_config_seconds_and_frames(void)
{
    vram_frame_config cfg;

    vram_frame_config_init(&cfg);
    CHECK(PARSE(&cfg, "seconds=0") == 0, "seconds=0 rejected");
    CHECK(cfg.seconds == 0u, "seconds=0 became %u", cfg.seconds);
    CHECK(PARSE(&cfg, "seconds=86400") == 0, "seconds=86400 rejected");
    CHECK(cfg.seconds == 86400u, "seconds=86400 became %u", cfg.seconds);
    CHECK(PARSE(&cfg, "seconds=100000") == 0, "seconds=100000 rejected");
    CHECK(cfg.seconds == 86400u, "seconds=100000 was not clamped, got %u",
          cfg.seconds);
    CHECK(PARSE(&cfg, "frames=0") == 0, "frames=0 rejected");
    CHECK(cfg.frames == 0ull, "frames=0 became %llu",
          (unsigned long long)cfg.frames);
    CHECK(PARSE(&cfg, "frames=12345") == 0, "frames=12345 rejected");
    CHECK(cfg.frames == 12345ull, "frames=12345 became %llu",
          (unsigned long long)cfg.frames);
}

static void test_config_clamps(void)
{
    vram_frame_config cfg;

    vram_frame_config_init(&cfg);
    CHECK(PARSE(&cfg, "tick_s=0") == 0, "tick_s=0 rejected");
    CHECK(cfg.tick_s == 1u, "tick_s=0 was not clamped to 1, got %u",
          cfg.tick_s);
    CHECK(PARSE(&cfg, "tick_s=90000") == 0, "tick_s=90000 rejected");
    CHECK(cfg.tick_s == 86400u, "tick_s=90000 was not clamped, got %u",
          cfg.tick_s);

    CHECK(PARSE(&cfg, "verify_every=0") == 0, "verify_every=0 rejected");
    CHECK(cfg.verify_every == 1u, "verify_every=0 was not clamped, got %u",
          cfg.verify_every);
    CHECK(PARSE(&cfg, "verify_every=5000") == 0,
          "verify_every=5000 rejected");
    CHECK(cfg.verify_every == 1024u,
          "verify_every=5000 was not clamped, got %u", cfg.verify_every);

    CHECK(PARSE(&cfg, "flip_timeout_s=0") == 0,
          "flip_timeout_s=0 rejected");
    CHECK(cfg.flip_timeout_s == 1u,
          "flip_timeout_s=0 was not clamped, got %u", cfg.flip_timeout_s);
    CHECK(PARSE(&cfg, "flip_timeout_s=5000") == 0,
          "flip_timeout_s=5000 rejected");
    CHECK(cfg.flip_timeout_s == 3600u,
          "flip_timeout_s=5000 was not clamped, got %u", cfg.flip_timeout_s);

    CHECK(PARSE(&cfg, "fence_timeout_ms=0") == 0,
          "fence_timeout_ms=0 rejected");
    CHECK(cfg.fence_timeout_ms == 1u,
          "fence_timeout_ms=0 was not clamped, got %u",
          cfg.fence_timeout_ms);
    CHECK(PARSE(&cfg, "init_timeout_ms=999999") == 0,
          "init_timeout_ms=999999 rejected");
    CHECK(cfg.init_timeout_ms == 60000u,
          "init_timeout_ms was not clamped, got %u", cfg.init_timeout_ms);

    CHECK(PARSE(&cfg, "teardown_call=5") == 0, "teardown_call=5 rejected");
    CHECK(cfg.teardown_call == 1u, "teardown_call=5 was not clamped, got %u",
          cfg.teardown_call);

    CHECK(PARSE(&cfg, "burn_iters=0") == 0, "burn_iters=0 rejected");
    CHECK(cfg.burn_iters == 1u, "burn_iters=0 was not clamped, got %u",
          cfg.burn_iters);
    CHECK(PARSE(&cfg, "burn_iters=1000000") == 0,
          "burn_iters=1000000 rejected");
    CHECK(cfg.burn_iters == 1000000u,
          "burn_iters=1000000 became %u", cfg.burn_iters);
    CHECK(PARSE(&cfg, "burn_iters=1000001") == 0,
          "burn_iters=1000001 rejected");
    CHECK(cfg.burn_iters == 1000000u,
          "burn_iters above the maximum was not clamped, got %u",
          cfg.burn_iters);

    CHECK(PARSE(&cfg, "queue_depth=0") == 0, "queue_depth=0 rejected");
    CHECK(cfg.queue_depth == 1u, "queue_depth=0 was not clamped, got %u",
          cfg.queue_depth);
    CHECK(PARSE(&cfg, "queue_depth=4") == 0, "queue_depth=4 rejected");
    CHECK(cfg.queue_depth == 4u, "queue_depth=4 became %u", cfg.queue_depth);
    CHECK(PARSE(&cfg, "queue_depth=9") == 0, "queue_depth=9 rejected");
    CHECK(cfg.queue_depth == 4u, "queue_depth=9 was not clamped, got %u",
          cfg.queue_depth);

    CHECK(PARSE(&cfg, "present=0") == 0, "present=0 rejected");
    CHECK(cfg.present == 0u, "present=0 became %u", cfg.present);
    CHECK(PARSE(&cfg, "present=1") == 0, "present=1 rejected");
    CHECK(cfg.present == 1u, "present=1 became %u", cfg.present);
    CHECK(PARSE(&cfg, "present=7") == 0, "present=7 rejected");
    CHECK(cfg.present == 1u, "present=7 was not clamped, got %u", cfg.present);

    CHECK(PARSE(&cfg, "log_every=0") == 0, "log_every=0 rejected");
    CHECK(cfg.log_every == 1u, "log_every=0 was not clamped, got %u",
          cfg.log_every);
    CHECK(PARSE(&cfg, "log_every=10") == 0, "log_every=10 rejected");
    CHECK(cfg.log_every == 10u, "log_every=10 became %u", cfg.log_every);
    CHECK(PARSE(&cfg, "log_every=1000001") == 0,
          "log_every=1000001 rejected");
    CHECK(cfg.log_every == 1000000u,
          "log_every above the maximum was not clamped, got %u",
          cfg.log_every);

    CHECK(PARSE(&cfg, "seed=0") == 0, "seed=0 rejected");
    CHECK(cfg.seed == 0ull, "seed=0 became %llu",
          (unsigned long long)cfg.seed);
    CHECK(PARSE(&cfg, "seed=18446744073709551615") == 0,
          "seed=UINT64_MAX rejected");
    CHECK(cfg.seed == UINT64_MAX, "seed=UINT64_MAX was not kept");
}

static void test_config_log_mode(void)
{
    vram_frame_config cfg;

    vram_frame_config_init(&cfg);
    CHECK(PARSE(&cfg, "log_mode=truncate") == 0, "log_mode=truncate rejected");
    CHECK(cfg.log_mode == PROBE_LOG_MODE_TRUNCATE,
          "log_mode=truncate did not take");
    CHECK(PARSE(&cfg, "log_mode=append") == 0, "log_mode=append rejected");
    CHECK(cfg.log_mode == PROBE_LOG_MODE_APPEND,
          "log_mode=append did not take");
    CHECK(PARSE(&cfg, "log_mode=truncated") == -1,
          "invalid log_mode was not rejected");
    CHECK(cfg.log_mode == PROBE_LOG_MODE_APPEND,
          "invalid log_mode changed the field");
}

static void test_config_rejects_malformed(void)
{
    vram_frame_config cfg;
    const size_t before_size = 7u;

    vram_frame_config_init(&cfg);
    cfg.size_mib = before_size;
    CHECK(PARSE(&cfg, "size_mib=abc") == -1,
          "non-numeric size_mib was accepted");
    CHECK(cfg.size_mib == before_size,
          "a rejected value changed size_mib to %zu", cfg.size_mib);
    CHECK(PARSE(&cfg, "seconds=-1") == -1, "negative seconds was accepted");
    CHECK(PARSE(&cfg, "frames=12x") == -1, "trailing junk was accepted");
    CHECK(PARSE(&cfg, "log_every=often") == -1,
          "garbage log_every was accepted");
    CHECK(PARSE(&cfg, "# comment") == 0, "comment was rejected");
    CHECK(PARSE(&cfg, "  ") == 0, "blank line was rejected");
    CHECK(PARSE(&cfg, "unknown_key=3") == 0, "unknown key was rejected");
    CHECK(PARSE(&cfg, "not a key value line") == 0,
          "line without '=' was rejected");
}

/* ---- frame schedule ---- */

static void make_schedule(vram_frame_schedule *cfg, unsigned seconds,
                          uint64_t frames, unsigned tick_s,
                          unsigned verify_every)
{
    memset(cfg, 0, sizeof *cfg);
    cfg->seconds = seconds;
    cfg->frames = frames;
    cfg->tick_s = tick_s;
    cfg->verify_every = verify_every;
}

static void test_time_limit(void)
{
    vram_frame_schedule cfg;
    vram_frame_state state;

    make_schedule(&cfg, 10, 0, 5, 3);
    vram_frame_init(&state, &cfg, 1000000ull);
    CHECK(!vram_frame_done(&state, &cfg, 1000000ull),
          "a timed run was done before its first frame");
    vram_frame_note_frame(&state, 4096);
    CHECK(!vram_frame_done(&state, &cfg, 9999999ull),
          "a timed run ended before its deadline");
    CHECK(vram_frame_done(&state, &cfg, 11000000ull),
          "a timed run did not end at its deadline");
}

static void test_frame_limit(void)
{
    vram_frame_schedule cfg;
    vram_frame_state state;
    unsigned i;

    make_schedule(&cfg, 0, 5, 60, 1);
    vram_frame_init(&state, &cfg, 0);
    for (i = 1; i <= 5; i++) {
        vram_frame_note_frame(&state, 4096);
        CHECK(vram_frame_done(&state, &cfg, 0) == (i == 5),
              "frame %u done=%d after a 5-frame limit", i,
              vram_frame_done(&state, &cfg, 0));
    }
}

static void test_either_limit(void)
{
    vram_frame_schedule cfg;
    vram_frame_state state;

    /* Both limits set: the frame count can end the run before the deadline. */
    make_schedule(&cfg, 10, 5, 60, 1);
    vram_frame_init(&state, &cfg, 0);
    vram_frame_note_frame(&state, 4096);
    vram_frame_note_frame(&state, 4096);
    vram_frame_note_frame(&state, 4096);
    vram_frame_note_frame(&state, 4096);
    vram_frame_note_frame(&state, 4096);
    CHECK(vram_frame_done(&state, &cfg, 1000000ull),
          "the frame limit did not end the run before the deadline");

    /* The deadline can end it with fewer frames than the limit. */
    make_schedule(&cfg, 10, 1000, 60, 1);
    vram_frame_init(&state, &cfg, 0);
    vram_frame_note_frame(&state, 4096);
    CHECK(vram_frame_done(&state, &cfg, 10000000ull),
          "the deadline did not end the run before the frame limit");
}

static void test_both_zero_is_one_frame(void)
{
    vram_frame_schedule cfg;
    vram_frame_state state;

    make_schedule(&cfg, 0, 0, 60, 1);
    vram_frame_init(&state, &cfg, 0);
    CHECK(!vram_frame_done(&state, &cfg, 0),
          "both limits zero was done before any frame");
    vram_frame_note_frame(&state, 4096);
    CHECK(vram_frame_done(&state, &cfg, 0),
          "both limits zero did not stop after one frame");
}

static void test_verify_schedule(void)
{
    vram_frame_schedule cfg;
    vram_frame_state state;
    unsigned i;

    make_schedule(&cfg, 0, 10, 60, 3);
    vram_frame_init(&state, &cfg, 0);
    for (i = 1; i <= 10; i++) {
        int done;
        int due;
        int want;

        vram_frame_note_frame(&state, 4096);
        done = vram_frame_done(&state, &cfg, 0);
        due = vram_frame_verify_due(&state, &cfg, done);
        want = (i % 3 == 0) || (i == 10);
        CHECK(due == want, "frame %u verify=%d, want %d", i, due, want);
        if (due) {
            vram_frame_note_verify(&state, 4096, 1);
        }
    }
    CHECK(state.frames == 10u, "ran %llu frames, want 10",
          (unsigned long long)state.frames);
    CHECK(state.verified_bytes == 4u * 4096u,
          "verified %llu bytes, want 4 frames",
          (unsigned long long)state.verified_bytes);
    CHECK(state.mismatches == 4u, "mismatches %llu, want 4",
          (unsigned long long)state.mismatches);
}

static void test_verify_every_zero_is_one(void)
{
    vram_frame_schedule cfg;
    vram_frame_state state;

    make_schedule(&cfg, 0, 2, 60, 0);
    vram_frame_init(&state, &cfg, 0);
    vram_frame_note_frame(&state, 4096);
    CHECK(vram_frame_verify_due(&state, &cfg, 0) == 1,
          "verify_every=0 did not verify every frame");
}

static void test_tick_schedule(void)
{
    vram_frame_schedule cfg;
    vram_frame_state state;
    const uint64_t start = 1000000ull;
    uint64_t elapsed = 0;

    make_schedule(&cfg, 3600, 0, 60, 1);
    vram_frame_init(&state, &cfg, start);
    CHECK(!vram_frame_tick_due(&state, start + 59999999ull, &elapsed),
          "tick fired before the first interval");
    CHECK(vram_frame_tick_due(&state, start + 60000000ull, &elapsed),
          "tick did not fire at 60 s");
    CHECK(elapsed == 60000000ull, "first tick elapsed %llu, want 60000000",
          (unsigned long long)elapsed);
    CHECK(!vram_frame_tick_due(&state, start + 60000000ull, &elapsed),
          "tick fired twice for one interval");
    CHECK(vram_frame_tick_due(&state, start + 180000000ull, &elapsed),
          "missed tick at 120 s");
    CHECK(elapsed == 120000000ull, "second tick elapsed %llu, want 120000000",
          (unsigned long long)elapsed);
    CHECK(vram_frame_tick_due(&state, start + 180000000ull, &elapsed),
          "missed tick at 180 s");
    CHECK(elapsed == 180000000ull, "third tick elapsed %llu, want 180000000",
          (unsigned long long)elapsed);
    CHECK(!vram_frame_tick_due(&state, start + 180000000ull, &elapsed),
          "tick schedule did not stop at 180 s");
}

/* ---- summary arithmetic ---- */

static void test_summary_arithmetic(void)
{
    vram_frame_schedule cfg;
    vram_frame_state state;
    const uint64_t frame_bytes = 4ull * 1024ull * 1024ull;
    unsigned i;

    make_schedule(&cfg, 10, 0, 60, 2);
    vram_frame_init(&state, &cfg, 0);

    for (i = 0; i < 600; i++) {
        vram_frame_note_frame(&state, frame_bytes);
        if (i % 2 == 1) {
            vram_frame_note_verify(&state, frame_bytes, 0);
        }
    }

    CHECK(state.frames == 600u, "frames %llu, want 600",
          (unsigned long long)state.frames);
    CHECK(state.bytes == 600ull * frame_bytes,
          "bytes %llu, want %llu",
          (unsigned long long)state.bytes,
          (unsigned long long)(600ull * frame_bytes));
    CHECK(state.verified_bytes == 300ull * frame_bytes,
          "verified_bytes %llu, want %llu",
          (unsigned long long)state.verified_bytes,
          (unsigned long long)(300ull * frame_bytes));
    CHECK(state.mismatches == 0u, "mismatches %llu, want 0",
          (unsigned long long)state.mismatches);
    CHECK(vram_frame_fps(&state, 0) == 0ul, "fps below one second is not 0");
    CHECK(vram_frame_fps(&state, 10000000ull) == 60ul,
          "fps over 10 s is %lu, want 60",
          vram_frame_fps(&state, 10000000ull));
    CHECK(vram_frame_fps(&state, 60000000ull) == 10ul,
          "fps over 60 s is %lu, want 10",
          vram_frame_fps(&state, 60000000ull));

    /* A deliberate mismatch is carried into the total, so a clean run cannot
     * report zero by accident. */
    vram_frame_note_verify(&state, frame_bytes, 7);
    CHECK(state.mismatches == 7u, "mismatches %llu, want 7",
          (unsigned long long)state.mismatches);
}

int main(void)
{
    test_config_defaults();
    test_config_kernel();
    test_config_size();
    test_config_seconds_and_frames();
    test_config_clamps();
    test_config_log_mode();
    test_config_rejects_malformed();

    test_time_limit();
    test_frame_limit();
    test_either_limit();
    test_both_zero_is_one_frame();
    test_verify_schedule();
    test_verify_every_zero_is_one();
    test_tick_schedule();
    test_summary_arithmetic();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("vram-frame-soak: config + frame schedule + summary OK\n");
    return 0;
}
