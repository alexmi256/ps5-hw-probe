/*
 * Host tests for common/gpu.c: the allocation ladder and the busy marker.
 *
 * These two pieces decide whether a GPU payload runs at all — the ladder is how
 * a payload degrades when direct memory is scarce, and the marker is how a
 * wedged graphics stack is refused on the next run — so they are pinned here
 * before either payload ever touches a console.
 *
 *   - ladder: requested, then halves floored at 4 MiB; a sub-floor request is a
 *     single step; capacity is respected.
 *   - marker: absent means not present, a non-empty file means present, and an
 *     empty file means not present (a truncated marker must not refuse).
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../common/gpu.h"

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
    printf("gpu: ladder + busy marker OK\n");
    return 0;
}
