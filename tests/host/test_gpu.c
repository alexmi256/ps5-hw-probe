/*
 * Host tests for common/gpu.c: the AGC round, the allocation ladder and the
 * busy marker.
 *
 * These pieces decide whether a GPU payload runs at all — the round is the
 * submit/suspend/fence order every submission must follow, the ladder is how a
 * payload degrades when direct memory is scarce, and the marker is how a
 * wedged graphics stack is refused on the next run — so they are pinned here
 * before any payload ever touches a console.
 *
 *   - round: submit, then sceAgcSuspendPoint, then the fence — in that order,
 *     with a fake driver recording the calls;
 *   - no suspend symbol: nothing is called and the round refuses, which is
 *     what makes a payload report SKIP rather than run a test only its first
 *     iteration can execute;
 *   - ladder: requested, then halves floored at 4 MiB; a sub-floor request is a
 *     single step; capacity is respected.
 *   - marker: absent means not present, a non-empty file means present, and an
 *     empty file means not present (a truncated marker must not refuse). The
 *     marker now carries boot_mono, so an earlier-boot marker is stale and is
 *     recorded and cleared, while a same-boot marker still refuses.
 */
#define _POSIX_C_SOURCE 200809L

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "../../common/gpu-strategy.h"
#include "../../common/gpu.h"
#include "../../common/probe.h"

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

/* ---- submission round -------------------------------------------------- */

/*
 * A fake AGC driver that records the order of the calls the round makes:
 * 'S' submit, 'P' suspend point, 'F' fence. The entry-point signatures are the
 * real ones, so a change to the round's order (or a suspend call dropped from
 * it) fails here rather than on the console.
 */
typedef struct {
    char calls[8];
    size_t count;
    int submit_rc;
    int suspend_rc;
    int fence_ok;
} fake_driver;

/* The submit/suspend signatures carry no caller context, so the test keeps the
 * current fake here; the suite is single-threaded. */
static fake_driver *g_fake;

static void fake_log(fake_driver *d, char call)
{
    if (d->count + 1u < sizeof d->calls) {
        d->calls[d->count++] = call;
        d->calls[d->count] = '\0';
    }
}

static void fake_reset(fake_driver *d, int submit_rc, int suspend_rc,
                       int fence_ok)
{
    memset(d, 0, sizeof *d);
    d->submit_rc = submit_rc;
    d->suspend_rc = suspend_rc;
    d->fence_ok = fence_ok;
    g_fake = d;
}

static int fake_submit(gpu_submission *desc)
{
    (void)desc;
    fake_log(g_fake, 'S');
    return g_fake->submit_rc;
}

static int fake_suspend(void)
{
    fake_log(g_fake, 'P');
    return g_fake->suspend_rc;
}

static int fake_fence(void *ctx)
{
    fake_driver *d = ctx;

    fake_log(d, 'F');
    return d->fence_ok;
}

static void test_round_order(void)
{
    fake_driver d;
    gpu_entry_points ep;
    gpu_submission desc;
    gpu_round_status status;
    int submit_rc = -1;
    int suspend_rc = -1;

    fake_reset(&d, 0, 0, 1);
    ep.init = NULL;
    ep.submit = fake_submit;
    ep.suspend = fake_suspend;
    memset(&desc, 0, sizeof desc);

    status = gpu_submit_round(&ep, &desc, fake_fence, &d, &submit_rc,
                              &suspend_rc);

    CHECK(status == GPU_ROUND_FENCED, "status %d, want FENCED", (int)status);
    CHECK(strcmp(d.calls, "SPF") == 0,
          "call order '%s', want submit, suspend, fence", d.calls);
    CHECK(submit_rc == 0 && suspend_rc == 0,
          "rcs submit=%d suspend=%d, want 0/0", submit_rc, suspend_rc);
}

static void test_round_submit_error_no_suspend(void)
{
    fake_driver d;
    gpu_entry_points ep;
    gpu_submission desc;
    gpu_round_status status;
    int submit_rc = 0;
    int suspend_rc = -1;

    fake_reset(&d, 7, 0, 1);
    ep.init = NULL;
    ep.submit = fake_submit;
    ep.suspend = fake_suspend;
    memset(&desc, 0, sizeof desc);

    status = gpu_submit_round(&ep, &desc, fake_fence, &d, &submit_rc,
                              &suspend_rc);

    CHECK(status == GPU_ROUND_SUBMIT_ERROR, "status %d, want SUBMIT_ERROR",
          (int)status);
    /* The reference breaks the loop on a failed submit: no suspend, no fence. */
    CHECK(strcmp(d.calls, "S") == 0, "call order '%s', want submit only",
          d.calls);
    CHECK(submit_rc == 7, "submit rc %d, want 7", submit_rc);
    CHECK(suspend_rc == 0, "suspend rc %d, want 0 (not called)", suspend_rc);
}

static void test_round_suspend_error_still_fences(void)
{
    fake_driver d;
    gpu_entry_points ep;
    gpu_submission desc;
    gpu_round_status status;
    int submit_rc = 0;
    int suspend_rc = 0;

    fake_reset(&d, 0, 0x55, 1);
    ep.init = NULL;
    ep.submit = fake_submit;
    ep.suspend = fake_suspend;
    memset(&desc, 0, sizeof desc);

    status = gpu_submit_round(&ep, &desc, fake_fence, &d, &submit_rc,
                              &suspend_rc);

    /* A failed suspend point still leaves work in flight (docs/07-agc-spike
     * §6), so the fence decides completion and its rc is only recorded. */
    CHECK(status == GPU_ROUND_FENCED, "status %d, want FENCED", (int)status);
    CHECK(strcmp(d.calls, "SPF") == 0, "call order '%s', want submit,suspend,fence",
          d.calls);
    CHECK(submit_rc == 0, "submit rc %d, want 0", submit_rc);
    CHECK(suspend_rc == 0x55, "suspend rc %d, want 0x55", suspend_rc);
}

static void test_round_fence_timeout(void)
{
    fake_driver d;
    gpu_entry_points ep;
    gpu_submission desc;
    gpu_round_status status;
    int submit_rc = 0;
    int suspend_rc = 0;

    fake_reset(&d, 0, 0, 0);
    ep.init = NULL;
    ep.submit = fake_submit;
    ep.suspend = fake_suspend;
    memset(&desc, 0, sizeof desc);

    status = gpu_submit_round(&ep, &desc, fake_fence, &d, &submit_rc,
                              &suspend_rc);

    CHECK(status == GPU_ROUND_TIMEOUT, "status %d, want TIMEOUT", (int)status);
    CHECK(strcmp(d.calls, "SPF") == 0, "call order '%s', want submit,suspend,fence",
          d.calls);
}

static void test_round_without_suspend_skips(void)
{
    fake_driver d;
    gpu_entry_points ep;
    gpu_submission desc;
    gpu_round_status status;
    const char *reason;
    int submit_rc = -1;
    int suspend_rc = -1;

    fake_reset(&d, 0, 0, 1);
    ep.init = NULL;
    ep.submit = fake_submit;
    ep.suspend = NULL; /* the module does not export sceAgcSuspendPoint */
    memset(&desc, 0, sizeof desc);

    status = gpu_submit_round(&ep, &desc, fake_fence, &d, &submit_rc,
                              &suspend_rc);

    /* Without the suspend point only the first submission of a process
     * executes, so a repeated run must not submit at all — it SKIPs. */
    CHECK(status == GPU_ROUND_NO_SUSPEND, "status %d, want NO_SUSPEND",
          (int)status);
    CHECK(d.calls[0] == '\0', "call order '%s', want no calls", d.calls);
    CHECK(submit_rc == 0 && suspend_rc == 0,
          "rcs submit=%d suspend=%d, want 0/0", submit_rc, suspend_rc);

    reason = gpu_skip_reason(&ep);
    CHECK(reason != NULL &&
              strcmp(reason, "sceAgcSuspendPoint unavailable") == 0,
          "skip reason '%s', want 'sceAgcSuspendPoint unavailable'",
          reason != NULL ? reason : "(null)");

    ep.suspend = fake_suspend;
    CHECK(gpu_skip_reason(&ep) == NULL,
          "complete entry points must have no skip reason");
}

/* ---- inter-submission strategies --------------------------------------- */

/*
 * A fake strategy driver that records the order of every call:
 *   S submit (SubmitDcb)   A multi submit (AgrSubmitMultiDcbs)
 *   P suspend point        W wait-clear poll       R reset
 *   M set submit mode      F fence
 * Each fake also records the value/arguments it saw, so the test pins not just
 * the order but that multi receives the same descriptor SubmitDcb would.
 */
typedef struct {
    char calls[32];
    size_t count;
    int submit_rc;
    int suspend_rc;
    int fence_ok;
    int reset_rc;
    int mode_rc;
    int mode_seen;
    int in_flight_remaining;
    int multi_count;
    void *multi_words;
    uint32_t multi_dwords;
} fake_strategy;

static fake_strategy *g_sfake;

static void s_log(char call)
{
    if (g_sfake->count + 1u < sizeof g_sfake->calls) {
        g_sfake->calls[g_sfake->count++] = call;
        g_sfake->calls[g_sfake->count] = '\0';
    }
}

static void s_init(fake_strategy *d, int submit_rc, int suspend_rc,
                   int fence_ok)
{
    memset(d, 0, sizeof *d);
    d->submit_rc = submit_rc;
    d->suspend_rc = suspend_rc;
    d->fence_ok = fence_ok;
    g_sfake = d;
}

static int s_submit(gpu_submission *desc)
{
    (void)desc;
    s_log('S');
    return g_sfake->submit_rc;
}

static int s_suspend(void)
{
    s_log('P');
    return g_sfake->suspend_rc;
}

static int s_fence(void *ctx)
{
    (void)ctx;
    s_log('F');
    return g_sfake->fence_ok;
}

static int s_reset(void)
{
    s_log('R');
    return g_sfake->reset_rc;
}

static int s_set_mode(int mode)
{
    s_log('M');
    g_sfake->mode_seen = mode;
    return g_sfake->mode_rc;
}

static int s_in_flight(void)
{
    s_log('W');
    if (g_sfake->in_flight_remaining > 0) {
        g_sfake->in_flight_remaining--;
        return 1;
    }
    return 0;
}

static int s_multi(void *addresses, void *sizes, int count)
{
    uint32_t *const *addrs = addresses;
    const uint32_t *dwords = sizes;

    s_log('A');
    g_sfake->multi_count = count;
    g_sfake->multi_words = addrs[0];
    g_sfake->multi_dwords = dwords[0];
    return 0;
}

static void strategy_setup(fake_strategy *d, gpu_entry_points *ep,
                           gpu_strategy_ops *ops)
{
    s_init(d, 0, 0, 1);
    memset(ep, 0, sizeof *ep);
    memset(ops, 0, sizeof *ops);
    ep->submit = s_submit;
    ep->suspend = s_suspend;
}

static void test_strategy_names(void)
{
    gpu_strategy s = GPU_STRATEGY_COUNT;

    CHECK(strcmp(gpu_strategy_name(GPU_STRATEGY_PLAIN), "plain") == 0,
          "plain name mismatch");
    CHECK(strcmp(gpu_strategy_name(GPU_STRATEGY_WAIT_CLEAR), "wait_clear") == 0,
          "wait_clear name mismatch");
    CHECK(strcmp(gpu_strategy_name(GPU_STRATEGY_RESET), "reset") == 0,
          "reset name mismatch");
    CHECK(strcmp(gpu_strategy_name(GPU_STRATEGY_SET_MODE), "set_mode") == 0,
          "set_mode name mismatch");
    CHECK(strcmp(gpu_strategy_name(GPU_STRATEGY_MULTI), "multi") == 0,
          "multi name mismatch");
    CHECK(gpu_strategy_parse("multi", 5, &s) == 0 &&
              s == GPU_STRATEGY_MULTI,
          "parse multi failed");
    CHECK(gpu_strategy_parse("", 0, &s) == -1, "empty strategy must fail");
    CHECK(gpu_strategy_parse("Multi", 5, &s) == -1,
          "strategy names are case-sensitive");
}

static void test_strategy_plain_order(void)
{
    fake_strategy d;
    gpu_entry_points ep;
    gpu_strategy_ops ops;
    gpu_submission desc;
    gpu_strategy_result r;

    strategy_setup(&d, &ep, &ops);
    memset(&desc, 0, sizeof desc);

    CHECK(gpu_strategy_round(&ep, &ops, GPU_STRATEGY_PLAIN, 0, 50, &desc,
                             s_fence, &d, &r) == GPU_STRATEGY_FENCED,
          "plain round did not fence");
    CHECK(strcmp(d.calls, "SPF") == 0,
          "plain order '%s', want submit, suspend, fence", d.calls);
    CHECK(strcmp(r.api, "sceAgcDriverSubmitDcb") == 0,
          "plain api '%s', want sceAgcDriverSubmitDcb", r.api);
    CHECK(r.submit_rc == 0 && r.suspend_rc == 0 && r.extra_rc == 0,
          "plain rcs submit=%d suspend=%d extra=%d, want 0/0/0",
          r.submit_rc, r.suspend_rc, r.extra_rc);
}

static void test_strategy_submit_error_no_suspend(void)
{
    fake_strategy d;
    gpu_entry_points ep;
    gpu_strategy_ops ops;
    gpu_submission desc;
    gpu_strategy_result r;

    strategy_setup(&d, &ep, &ops);
    d.submit_rc = 7;
    memset(&desc, 0, sizeof desc);

    CHECK(gpu_strategy_round(&ep, &ops, GPU_STRATEGY_PLAIN, 0, 50, &desc,
                             s_fence, &d, &r) == GPU_STRATEGY_SUBMIT_ERROR,
          "submit error status mismatch");
    CHECK(strcmp(d.calls, "S") == 0,
          "submit error order '%s', want submit only", d.calls);
    CHECK(r.submit_rc == 7 && r.suspend_rc == 0,
          "submit error rcs submit=%d suspend=%d, want 7/0", r.submit_rc,
          r.suspend_rc);
}

static void test_strategy_wait_clear_order(void)
{
    fake_strategy d;
    gpu_entry_points ep;
    gpu_strategy_ops ops;
    gpu_submission desc;
    gpu_strategy_result r;

    strategy_setup(&d, &ep, &ops);
    ops.is_suspend_point_in_flight = s_in_flight;
    d.in_flight_remaining = 2; /* two polls report in flight, third clears */
    memset(&desc, 0, sizeof desc);

    CHECK(gpu_strategy_round(&ep, &ops, GPU_STRATEGY_WAIT_CLEAR, 0, 50, &desc,
                             s_fence, &d, &r) == GPU_STRATEGY_FENCED,
          "wait_clear round did not fence");
    CHECK(strcmp(d.calls, "SPWWWF") == 0,
          "wait_clear order '%s', want submit,suspend,3 polls,fence", d.calls);
    CHECK(r.extra_rc == 0, "wait_clear extra rc %d, want 0", r.extra_rc);
}

static void test_strategy_wait_clear_timeout(void)
{
    fake_strategy d;
    gpu_entry_points ep;
    gpu_strategy_ops ops;
    gpu_submission desc;
    gpu_strategy_result r;

    strategy_setup(&d, &ep, &ops);
    ops.is_suspend_point_in_flight = s_in_flight;
    d.in_flight_remaining = 100000; /* never clears */
    memset(&desc, 0, sizeof desc);

    CHECK(gpu_strategy_round(&ep, &ops, GPU_STRATEGY_WAIT_CLEAR, 0, 1, &desc,
                             s_fence, &d, &r) == GPU_STRATEGY_WAIT_TIMEOUT,
          "wait_clear never clearing must time out");
    CHECK(strncmp(d.calls, "SPW", 3) == 0,
          "wait_clear timeout order '%s', want submit,suspend,poll", d.calls);
    CHECK(strchr(d.calls, 'F') == NULL,
          "wait_clear timeout must not fence: '%s'", d.calls);
    CHECK(r.extra_rc == 1, "wait_clear timeout extra rc %d, want 1",
          r.extra_rc);
}

static void test_strategy_reset_between_iterations(void)
{
    fake_strategy d;
    gpu_entry_points ep;
    gpu_strategy_ops ops;
    gpu_submission desc;
    gpu_strategy_result r;

    strategy_setup(&d, &ep, &ops);
    ops.reset_gc = s_reset;
    memset(&desc, 0, sizeof desc);

    CHECK(gpu_strategy_round(&ep, &ops, GPU_STRATEGY_RESET, 0, 50, &desc,
                             s_fence, &d, &r) == GPU_STRATEGY_FENCED,
          "reset iteration 0 did not fence");
    CHECK(strcmp(d.calls, "SPF") == 0,
          "reset iteration 0 order '%s', want no reset", d.calls);

    s_init(&d, 0, 0, 1);
    d.reset_rc = 9;
    CHECK(gpu_strategy_round(&ep, &ops, GPU_STRATEGY_RESET, 1, 50, &desc,
                             s_fence, &d, &r) == GPU_STRATEGY_FENCED,
          "reset iteration 1 did not fence");
    CHECK(strcmp(d.calls, "RSPF") == 0,
          "reset iteration 1 order '%s', want reset,submit,suspend,fence",
          d.calls);
    CHECK(r.extra_rc == 9, "reset extra rc %d, want 9", r.extra_rc);
}

static void test_strategy_set_mode_before_loop(void)
{
    fake_strategy d;
    gpu_entry_points ep;
    gpu_strategy_ops ops;
    gpu_submission desc;
    gpu_strategy_result r;
    int rc = -1;

    strategy_setup(&d, &ep, &ops);
    ops.set_submit_mode = s_set_mode;
    memset(&desc, 0, sizeof desc);

    CHECK(gpu_strategy_begin(&ops, GPU_STRATEGY_SET_MODE, 42, &rc) == 0,
          "set_mode begin failed");
    CHECK(strcmp(d.calls, "M") == 0, "set_mode begin order '%s', want M",
          d.calls);
    CHECK(d.mode_seen == 42, "set_mode saw %d, want 42", d.mode_seen);
    CHECK(rc == 0, "set_mode begin rc %d, want 0", rc);

    CHECK(gpu_strategy_round(&ep, &ops, GPU_STRATEGY_SET_MODE, 0, 50, &desc,
                             s_fence, &d, &r) == GPU_STRATEGY_FENCED,
          "set_mode round did not fence");
    CHECK(strcmp(d.calls, "MSPF") == 0,
          "set_mode order '%s', want mode set once before submit", d.calls);

    /* begin() is a no-op for every other strategy. */
    s_init(&d, 0, 0, 1);
    CHECK(gpu_strategy_begin(&ops, GPU_STRATEGY_PLAIN, 42, &rc) == 0,
          "plain begin failed");
    CHECK(d.calls[0] == '\0', "plain begin called something: '%s'", d.calls);
}

static void test_strategy_multi_after_first(void)
{
    fake_strategy d;
    gpu_entry_points ep;
    gpu_strategy_ops ops;
    gpu_submission desc;
    gpu_strategy_result r;
    uint32_t words[2] = {0x11111111u, 0x22222222u};

    strategy_setup(&d, &ep, &ops);
    ops.agr_submit_multi_dcbs = s_multi;
    memset(&desc, 0, sizeof desc);
    desc.words = words;
    desc.count = 2;

    CHECK(gpu_strategy_round(&ep, &ops, GPU_STRATEGY_MULTI, 0, 50, &desc,
                             s_fence, &d, &r) == GPU_STRATEGY_FENCED,
          "multi iteration 0 did not fence");
    CHECK(strcmp(d.calls, "SPF") == 0,
          "multi iteration 0 order '%s', want SubmitDcb", d.calls);
    CHECK(strcmp(r.api, "sceAgcDriverSubmitDcb") == 0,
          "multi iteration 0 api '%s', want SubmitDcb", r.api);

    s_init(&d, 0, 0, 1);
    CHECK(gpu_strategy_round(&ep, &ops, GPU_STRATEGY_MULTI, 1, 50, &desc,
                             s_fence, &d, &r) == GPU_STRATEGY_FENCED,
          "multi iteration 1 did not fence");
    CHECK(strcmp(d.calls, "APF") == 0,
          "multi iteration 1 order '%s', want multi,suspend,fence", d.calls);
    CHECK(strcmp(r.api, "sceAgcDriverAgrSubmitMultiDcbs") == 0,
          "multi iteration 1 api '%s', want AgrSubmitMultiDcbs", r.api);
    CHECK(d.multi_count == 1 && d.multi_words == words && d.multi_dwords == 2,
          "multi args count=%d words=%p dwords=%u, want 1/%p/2", d.multi_count,
          d.multi_words, d.multi_dwords, (void *)words);
}

static void test_strategy_missing_symbols_skip(void)
{
    static const gpu_strategy need_symbol[] = {
        GPU_STRATEGY_WAIT_CLEAR,
        GPU_STRATEGY_RESET,
        GPU_STRATEGY_SET_MODE,
        GPU_STRATEGY_MULTI,
    };
    fake_strategy d;
    gpu_entry_points ep;
    gpu_strategy_ops ops;
    gpu_submission desc;
    gpu_strategy_result r;
    size_t i;
    int rc = 7;

    strategy_setup(&d, &ep, &ops);
    memset(&desc, 0, sizeof desc);

    CHECK(gpu_strategy_unavailable(&ops, GPU_STRATEGY_PLAIN) == NULL,
          "plain must not need an optional symbol");
    for (i = 0; i < sizeof need_symbol / sizeof need_symbol[0]; i++) {
        const char *reason = gpu_strategy_unavailable(&ops, need_symbol[i]);

        CHECK(reason != NULL && strcmp(reason, "strategy unavailable") == 0,
              "strategy %d reason '%s', want 'strategy unavailable'",
              (int)need_symbol[i], reason != NULL ? reason : "(null)");
    }

    CHECK(gpu_strategy_round(&ep, &ops, GPU_STRATEGY_WAIT_CLEAR, 0, 50,
                             &desc, s_fence, &d, &r) ==
              GPU_STRATEGY_UNAVAILABLE,
          "wait_clear without its symbol must be unavailable");
    CHECK(d.calls[0] == '\0', "unavailable strategy called '%s'", d.calls);

    CHECK(gpu_strategy_begin(&ops, GPU_STRATEGY_SET_MODE, 1, &rc) == -1,
          "set_mode begin must fail without its symbol");
    CHECK(rc == 0, "failed begin rc %d, want 0 (nothing was called)", rc);
}

/* ---- entry-point resolution -------------------------------------------- */

static int file_contains(const char *path, const char *needle)
{
    char buf[4096];
    FILE *f = fopen(path, "rb");
    size_t n;

    if (f == NULL) {
        return 0;
    }
    n = fread(buf, 1, sizeof buf - 1u, f);
    (void)fclose(f);
    buf[n] = '\0';
    return strstr(buf, needle) != NULL;
}

static void test_resolve_records_missing(void)
{
    static const char *log = "/tmp/ps5-hw-probe-gpu-resolve-test.log";
    void *self;
    gpu_entry_points ep;
    gpu_strategy_ops sops;

    (void)unlink(log);
    probe_set_path(log);
    CHECK(probe_open("gpu-resolve-test", "0.0.0") == 0,
          "cannot open probe log %s", log);

    /* The host process exports no AGC symbols, so every lookup must miss and
     * be recorded as such — the same line shape the payload writes when the
     * module lacks sceAgcSuspendPoint. */
    self = dlopen(NULL, RTLD_LAZY);
    CHECK(self != NULL, "dlopen(NULL) failed");
    CHECK(gpu_resolve_entry_points(self, self, &ep) == -1,
          "resolve with no AGC symbols must fail");
    CHECK(ep.init == NULL && ep.submit == NULL && ep.suspend == NULL,
          "entry points must all be NULL without AGC symbols");

    CHECK(gpu_strategy_resolve(self, self, &sops) == 0,
          "strategy resolve must record misses, not fail");
    CHECK(sops.is_suspend_point_in_flight == NULL &&
              sops.reset_gc == NULL && sops.set_submit_mode == NULL &&
              sops.agr_submit_multi_dcbs == NULL,
          "strategy function pointers must be NULL without AGC symbols");
    CHECK(gpu_strategy_unavailable(&sops, GPU_STRATEGY_WAIT_CLEAR) != NULL &&
              gpu_strategy_unavailable(&sops, GPU_STRATEGY_RESET) != NULL &&
              gpu_strategy_unavailable(&sops, GPU_STRATEGY_SET_MODE) != NULL &&
              gpu_strategy_unavailable(&sops, GPU_STRATEGY_MULTI) != NULL,
          "every optional strategy must be unavailable without its symbol");

    CHECK(file_contains(log, "dlsym=sceAgcInit result=missing"),
          "log missing dlsym=sceAgcInit result=missing");
    CHECK(file_contains(log, "dlsym=sceAgcDriverSubmitDcb result=missing"),
          "log missing dlsym=sceAgcDriverSubmitDcb result=missing");
    CHECK(file_contains(log, "dlsym=sceAgcSuspendPoint result=missing"),
          "log missing dlsym=sceAgcSuspendPoint result=missing");
    CHECK(file_contains(log,
                        "dlsym=sceAgcDriverIsSuspendPointInFlight result=missing"),
          "log missing IsSuspendPointInFlight lookup");
    CHECK(file_contains(log, "dlsym=sceAgcDriverResetGc result=missing"),
          "log missing ResetGc lookup");
    CHECK(file_contains(log, "dlsym=sceAgcSetSubmitMode result=missing"),
          "log missing SetSubmitMode lookup");
    CHECK(file_contains(log,
                        "dlsym=sceAgcDriverAgrSubmitMultiDcbs result=missing"),
          "log missing AgrSubmitMultiDcbs lookup");

    CHECK(probe_result(0, NULL) == 0, "cannot close probe log %s", log);
}

/* ---- ladder ------------------------------------------------------------ */

static void expect_ladder(size_t requested, const size_t *want, size_t want_n)
{
    size_t got[GPU_LADDER_MAX_STEPS];
    size_t n = gpu_ladder_plan(requested, got, GPU_LADDER_MAX_STEPS);
    size_t i;

    CHECK(n == want_n, "requested %lu: got %lu steps, want %lu",
          (unsigned long)requested, (unsigned long)n, (unsigned long)want_n);
    for (i = 0; i < want_n; i++) {
        CHECK(i < n && got[i] == want[i],
              "requested %lu step %lu: got %lu, want %lu",
              (unsigned long)requested, (unsigned long)i, (unsigned long)got[i],
              (unsigned long)want[i]);
    }
}

static void test_ladder_typical(void)
{
    static const size_t want[] = {64, 32, 16, 8, 4};

    expect_ladder(64, want, 5);
}

static void test_ladder_floor(void)
{
    static const size_t want[] = {4};

    expect_ladder(4, want, 1);
}

static void test_ladder_sub_floor(void)
{
    static const size_t want[] = {1};

    expect_ladder(1, want, 1);
}

static void test_ladder_clamps_to_floor(void)
{
    static const size_t seven[] = {7, 4};
    static const size_t five[] = {5, 4};

    expect_ladder(7, seven, 2);
    expect_ladder(5, five, 2);
}

static void test_ladder_max(void)
{
    static const size_t want[] = {512, 256, 128, 64, 32, 16, 8, 4};

    expect_ladder(512, want, 8);
}

static void test_ladder_respects_capacity(void)
{
    size_t got[3];
    size_t n = gpu_ladder_plan(512, got, 3);

    CHECK(n == 3, "capacity 3 truncated to %lu steps, want 3",
          (unsigned long)n);
    CHECK(got[0] == 512 && got[1] == 256 && got[2] == 128,
          "capacity 3 wrote %lu %lu %lu, want 512 256 128",
          (unsigned long)got[0], (unsigned long)got[1], (unsigned long)got[2]);
}

/* ---- marker ------------------------------------------------------------ */

static void write_file(const char *path, const char *body)
{
    FILE *f = fopen(path, "wb");

    if (f != NULL) {
        if (body != NULL) {
            (void)fputs(body, f);
        }
        (void)fclose(f);
    }
}

static long long test_mono_now(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (long long)ts.tv_sec;
}

static void write_marker_with_mono(const char *path, long long stored_mono)
{
    char body[256];

    (void)snprintf(body, sizeof body,
                   "probe=gpu-test version=0.0.0\n"
                   "written=1970-01-01T00:00:00Z\n"
                   "boot_mono=%lld\n"
                   "state=wedged\n",
                   stored_mono);
    write_file(path, body);
}

static void test_marker_default_path(void)
{
    /* A payload never overrides the path; it must be the fixed /data file. */
    CHECK(strcmp(gpu_marker_path(), "/data/ps5-hw-probe/gpu-busy") == 0,
          "marker path '%s', want /data/ps5-hw-probe/gpu-busy",
          gpu_marker_path());
}

static void test_marker_format(void)
{
    static const char *p = "/tmp/ps5-hw-probe-gpu-busy-format";
    static const char *log = "/tmp/ps5-hw-probe-gpu-busy-format.log";

    (void)unlink(p);
    (void)unlink(log);
    gpu_marker_set_path(p);
    probe_set_path(log);
    CHECK(probe_open("gpu-test", "9.9.9") == 0,
          "cannot open probe log %s", log);
    CHECK(gpu_marker_write() == 0, "marker write failed");

    /* The file must stay human-readable over FTP: named fields, one per line,
     * plus the monotonic value the read path needs. */
    CHECK(file_contains(p, "probe=gpu-test version=9.9.9"),
          "marker missing probe/version identity");
    CHECK(file_contains(p, "written=20"),
          "marker missing a timestamp");
    CHECK(file_contains(p, "boot_mono="),
          "marker missing boot_mono");
    CHECK(file_contains(p, "state=wedged"),
          "marker missing state=wedged");

    CHECK(probe_result(0, NULL) == 0, "cannot close probe log %s", log);
    (void)unlink(p);
    (void)unlink(log);
}

static void test_marker_tolerance(void)
{
    const long long stored = 100;
    const long long tol = (long long)GPU_MARKER_BOOT_TOLERANCE_S;

    CHECK(!gpu_marker_is_stale(stored, stored),
          "current == stored must be the same boot");
    CHECK(!gpu_marker_is_stale(stored, stored - tol),
          "current == stored - tolerance must still be the same boot");
    CHECK(!gpu_marker_is_stale(stored, stored + 1),
          "current > stored must be the same boot");
    CHECK(gpu_marker_is_stale(stored, stored - tol - 1),
          "current below stored - tolerance must be a previous boot");
    CHECK(!gpu_marker_is_stale(0, 0),
          "a marker from boot second 0 is not stale in that boot");
}

static void test_marker_stale_previous_boot(void)
{
    static const char *p = "/tmp/ps5-hw-probe-gpu-busy-stale";
    static const char *log = "/tmp/ps5-hw-probe-gpu-busy-stale.log";
    long long stored = test_mono_now() + 1000;

    (void)unlink(p);
    (void)unlink(log);
    gpu_marker_set_path(p);
    probe_set_path(log);
    CHECK(probe_open("gpu-test", "0.0.0") == 0,
          "cannot open probe log %s", log);

    /* A stored uptime beyond the current clock can only be an earlier boot. */
    write_marker_with_mono(p, stored);
    CHECK(gpu_marker_check() == GPU_MARKER_STALE,
          "earlier-boot marker must be STALE");
    CHECK(gpu_marker_present() == 0,
          "stale marker must not refuse after it is cleared");
    CHECK(access(p, F_OK) != 0,
          "stale marker file must be removed");
    CHECK(file_contains(log, "gpu-busy=stale stored_mono="),
          "stale marker decision was not recorded");
    CHECK(file_contains(log, "action=cleared"),
          "stale marker record must say it was cleared");

    CHECK(probe_result(0, NULL) == 0, "cannot close probe log %s", log);
    (void)unlink(p);
    (void)unlink(log);
}

static void test_marker_same_boot_refuses(void)
{
    static const char *p = "/tmp/ps5-hw-probe-gpu-busy-same-boot";
    long long stored = test_mono_now();

    (void)unlink(p);
    gpu_marker_set_path(p);
    write_marker_with_mono(p, stored);

    CHECK(gpu_marker_check() == GPU_MARKER_WEDGED,
          "same-boot marker must refuse");
    CHECK(gpu_marker_present() == 1,
          "same-boot marker must stay present");
    CHECK(access(p, F_OK) == 0,
          "same-boot marker must not be removed");

    (void)unlink(p);
}

static void test_marker_missing_boot_mono_refuses(void)
{
    static const char *p = "/tmp/ps5-hw-probe-gpu-busy-no-mono";
    static const char *old_log = "/tmp/ps5-hw-probe-gpu-busy-no-mono.log";

    (void)unlink(p);
    (void)unlink(old_log);
    gpu_marker_set_path(p);
    probe_set_path(old_log);
    CHECK(probe_open("gpu-test", "0.0.0") == 0,
          "cannot open probe log %s", old_log);

    /* Choice: fail closed. A marker without a usable boot_mono cannot prove it
     * came from a previous boot, so clearing it would weaken the same-boot
     * refusal. It stays WEDGED and the operator gets the reboot-or-delete
     * message. */
    write_file(p, "probe=gpu-test version=0.0.0\nstate=wedged\n");
    CHECK(gpu_marker_check() == GPU_MARKER_WEDGED,
          "marker without boot_mono must refuse");
    CHECK(access(p, F_OK) == 0,
          "marker without boot_mono must not be removed");

    write_file(p, "boot_mono=not-a-number\n");
    CHECK(gpu_marker_check() == GPU_MARKER_WEDGED,
          "unparseable boot_mono must refuse");
    CHECK(access(p, F_OK) == 0,
          "unparseable marker must not be removed");

    CHECK(file_contains(old_log, "gpu-busy=unreadable"),
          "unreadable marker refusal was not recorded");

    CHECK(probe_result(0, NULL) == 0, "cannot close probe log %s", old_log);
    (void)unlink(p);
    (void)unlink(old_log);
}

static void test_marker_lifecycle(void)
{
    static const char *p = "/tmp/ps5-hw-probe-gpu-busy-test";

    (void)unlink(p);
    gpu_marker_set_path(p);

    CHECK(gpu_marker_present() == 0, "fresh marker must be absent");
    CHECK(gpu_marker_write() == 0, "marker write failed");
    CHECK(gpu_marker_present() == 1, "marker must be present after write");
    CHECK(gpu_marker_clear() == 0, "marker clear failed");
    CHECK(gpu_marker_present() == 0, "marker must be absent after clear");
    /* Clearing an already-absent marker is success, not an error. */
    CHECK(gpu_marker_clear() == 0, "second clear must succeed");
    CHECK(gpu_marker_present() == 0, "still absent after second clear");
}

static void test_marker_empty_not_present(void)
{
    static const char *p = "/tmp/ps5-hw-probe-gpu-busy-empty";

    (void)unlink(p);
    gpu_marker_set_path(p);
    write_file(p, ""); /* exists but empty */

    CHECK(gpu_marker_present() == 0,
          "an empty marker must not be treated as wedged");
    (void)unlink(p);
}

int main(void)
{
    test_round_order();
    test_round_submit_error_no_suspend();
    test_round_suspend_error_still_fences();
    test_round_fence_timeout();
    test_round_without_suspend_skips();
    test_strategy_names();
    test_strategy_plain_order();
    test_strategy_submit_error_no_suspend();
    test_strategy_wait_clear_order();
    test_strategy_wait_clear_timeout();
    test_strategy_reset_between_iterations();
    test_strategy_set_mode_before_loop();
    test_strategy_multi_after_first();
    test_strategy_missing_symbols_skip();
    test_resolve_records_missing();
    test_ladder_typical();
    test_ladder_floor();
    test_ladder_sub_floor();
    test_ladder_clamps_to_floor();
    test_ladder_max();
    test_ladder_respects_capacity();
    test_marker_default_path();
    test_marker_format();
    test_marker_tolerance();
    test_marker_stale_previous_boot();
    test_marker_same_boot_refuses();
    test_marker_missing_boot_mono_refuses();
    test_marker_lifecycle();
    test_marker_empty_not_present();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("gpu: submit/suspend round + strategies + ladder + busy marker OK\n");
    return 0;
}
