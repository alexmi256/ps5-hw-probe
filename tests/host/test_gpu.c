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
 *     empty file means not present (a truncated marker must not refuse).
 */
#define _POSIX_C_SOURCE 200809L

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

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

    CHECK(file_contains(log, "dlsym=sceAgcInit result=missing"),
          "log missing dlsym=sceAgcInit result=missing");
    CHECK(file_contains(log, "dlsym=sceAgcDriverSubmitDcb result=missing"),
          "log missing dlsym=sceAgcDriverSubmitDcb result=missing");
    CHECK(file_contains(log, "dlsym=sceAgcSuspendPoint result=missing"),
          "log missing dlsym=sceAgcSuspendPoint result=missing");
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

static void test_marker_default_path(void)
{
    /* A payload never overrides the path; it must be the fixed /data file. */
    CHECK(strcmp(gpu_marker_path(), "/data/ps5-hw-probe/gpu-busy") == 0,
          "marker path '%s', want /data/ps5-hw-probe/gpu-busy",
          gpu_marker_path());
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
    test_resolve_records_missing();
    test_ladder_typical();
    test_ladder_floor();
    test_ladder_sub_floor();
    test_ladder_clamps_to_floor();
    test_ladder_max();
    test_ladder_respects_capacity();
    test_marker_default_path();
    test_marker_lifecycle();
    test_marker_empty_not_present();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("gpu: submit/suspend round + ladder + busy marker OK\n");
    return 0;
}
