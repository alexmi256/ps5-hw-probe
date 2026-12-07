/*
 * Host tests for common/probe.c.
 *
 * The output channel is the one thing every payload depends on, so its format
 * is pinned here: a header line first, a log=append|truncated record naming the
 * resolved path, then key=value records in order, then exactly one RESULT: line
 * as the last line. probe_result() must also return the process exit code, and
 * each of the three verdict forms must be producible — a FAIL that has never
 * been exercised is a "PASS" that means nothing on the console.
 *
 * The append/truncate decision is pinned too: probe_open() appends, so a rerun
 * keeps the previous run's records, while probe_open_flags(..., PROBE_LOG_TRUNCATE)
 * truncates once and says so. Truncate keeps a trailing run= marker written by
 * the burn-in runner, because that line is the identity of the run now starting,
 * but drops a marker followed by its own records (a stale earlier run).
 * probe_path() must return the file that was actually opened, so hello-log
 * cannot print a different path again.
 */
#define _POSIX_C_SOURCE 200809L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../common/probe.h"

#define BUF_CAP (1u << 12)
#define MAX_LINES 64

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

static int read_log(const char *path, char *buf, size_t cap)
{
    FILE *f = fopen(path, "rb");
    size_t n;

    if (f == NULL) {
        return -1;
    }
    n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = '\0';
    return 0;
}

static int write_log(const char *path, const char *body)
{
    FILE *f = fopen(path, "wb");

    if (f == NULL) {
        return -1;
    }
    if (fputs(body, f) < 0) {
        fclose(f);
        return -1;
    }
    return fclose(f) == 0 ? 0 : -1;
}

static size_t split_lines(char *buf, char **lines, size_t max_lines)
{
    size_t n = 0;
    char *p = buf;

    while (n < max_lines && *p != '\0') {
        char *nl;

        lines[n++] = p;
        nl = strchr(p, '\n');
        if (nl == NULL) {
            break;
        }
        *nl = '\0';
        p = nl + 1;
    }
    return n;
}

static void test_pass(const char *path)
{
    char buf[BUF_CAP];
    char *lines[MAX_LINES];
    char log_line[BUF_CAP];
    size_t n;

    (void)unlink(path);
    probe_set_path(path);
    CHECK(probe_open("hello", "0.1.0") == 0, "probe_open returned non-zero");
    CHECK(probe_path() != NULL && strcmp(probe_path(), path) == 0,
          "probe_path '%s', want the opened path '%s'",
          probe_path() != NULL ? probe_path() : "(null)", path);
    CHECK(probe_record("channel=flat-file") == 0, "probe_record channel failed");
    CHECK(probe_record("note=host test") == 0, "probe_record note failed");
    CHECK(probe_result(0, NULL) == 0, "probe_result(0) must return 0");

    CHECK(read_log(path, buf, sizeof buf) == 0, "read_log failed for %s", path);
    n = split_lines(buf, lines, MAX_LINES);
    CHECK(n == 5, "expected 5 lines, got %zu", n);

    if (n >= 5) {
        CHECK(strcmp(lines[0], "probe=hello version=0.1.0") == 0,
              "header got '%s'", lines[0]);
        CHECK(strstr(lines[0], "probe=") != NULL, "header missing probe=");
        CHECK(strstr(lines[0], "version=") != NULL, "header missing version=");
        (void)snprintf(log_line, sizeof log_line, "log=append path=%s", path);
        CHECK(strcmp(lines[1], log_line) == 0, "log record got '%s'",
              lines[1]);
        CHECK(strcmp(lines[2], "channel=flat-file") == 0,
              "record 1 got '%s'", lines[2]);
        CHECK(strcmp(lines[3], "note=host test") == 0,
              "record 2 got '%s'", lines[3]);
        CHECK(strcmp(lines[4], "RESULT: PASS") == 0,
              "last line got '%s'", lines[4]);
    }
}

static void test_fail(const char *path)
{
    char buf[BUF_CAP];
    char *lines[MAX_LINES];
    size_t n;

    (void)unlink(path);
    probe_set_path(path);
    CHECK(probe_open("hello", "0.1.0") == 0, "probe_open returned non-zero");
    CHECK(probe_record("errors=3") == 0, "probe_record failed");
    CHECK(probe_result(3, NULL) == 1, "probe_result(3) must return 1");

    CHECK(read_log(path, buf, sizeof buf) == 0, "read_log failed for %s", path);
    n = split_lines(buf, lines, MAX_LINES);
    CHECK(n == 4, "expected 4 lines, got %zu", n);

    if (n >= 4) {
        CHECK(strcmp(lines[3], "RESULT: FAIL 3 errors") == 0,
              "last line got '%s'", lines[3]);
    }
}

static void test_skip(const char *path)
{
    char buf[BUF_CAP];
    char *lines[MAX_LINES];
    size_t n;

    (void)unlink(path);
    probe_set_path(path);
    CHECK(probe_open("hello", "0.1.0") == 0, "probe_open returned non-zero");
    CHECK(probe_result(-1, "no GPU context") == 0,
          "probe_result(-1) must return 0");

    CHECK(read_log(path, buf, sizeof buf) == 0, "read_log failed for %s", path);
    n = split_lines(buf, lines, MAX_LINES);
    CHECK(n == 3, "expected 3 lines, got %zu", n);

    if (n >= 3) {
        CHECK(strcmp(lines[2], "RESULT: SKIP no GPU context") == 0,
              "last line got '%s'", lines[2]);
    }
}

static void test_append_preserves_previous_run(const char *path)
{
    char buf[BUF_CAP];
    char *lines[MAX_LINES];
    size_t n;

    CHECK(write_log(path, "previous=run\n") == 0, "cannot seed %s", path);
    probe_set_path(path);
    CHECK(probe_open("hello", "0.1.0") == 0, "probe_open returned non-zero");
    CHECK(probe_record("second=run") == 0, "probe_record failed");
    CHECK(probe_result(0, NULL) == 0, "probe_result(0) must return 0");

    CHECK(read_log(path, buf, sizeof buf) == 0, "read_log failed for %s", path);
    n = split_lines(buf, lines, MAX_LINES);
    CHECK(n == 5, "expected 5 lines after append, got %zu", n);

    if (n >= 5) {
        CHECK(strcmp(lines[0], "previous=run") == 0,
              "append lost the previous record: line 1 is '%s'", lines[0]);
        CHECK(strcmp(lines[1], "probe=hello version=0.1.0") == 0,
              "second header got '%s'", lines[1]);
        CHECK(strstr(lines[2], "log=append path=") == lines[2],
              "append record got '%s'", lines[2]);
        CHECK(strcmp(lines[3], "second=run") == 0, "second record got '%s'",
              lines[3]);
        CHECK(strcmp(lines[4], "RESULT: PASS") == 0, "last line got '%s'",
              lines[4]);
    }
}

static void test_truncate_flag(const char *path)
{
    char buf[BUF_CAP];
    char *lines[MAX_LINES];
    size_t n;

    CHECK(write_log(path, "previous=run\n") == 0, "cannot seed %s", path);
    probe_set_path(path);
    CHECK(probe_open_flags("hello", "0.1.0", PROBE_LOG_TRUNCATE) == 0,
          "probe_open_flags returned non-zero");
    CHECK(probe_record("fresh=run") == 0, "probe_record failed");
    CHECK(probe_result(0, NULL) == 0, "probe_result(0) must return 0");

    CHECK(read_log(path, buf, sizeof buf) == 0, "read_log failed for %s", path);
    n = split_lines(buf, lines, MAX_LINES);
    CHECK(n == 4, "expected 4 lines after truncate, got %zu", n);
    CHECK(strstr(buf, "previous=run") == NULL,
          "PROBE_LOG_TRUNCATE left the previous run in place");

    if (n >= 4) {
        CHECK(strcmp(lines[0], "probe=hello version=0.1.0") == 0,
              "header got '%s'", lines[0]);
        CHECK(strstr(lines[1], "log=truncated path=") == lines[1],
              "truncate record got '%s'", lines[1]);
        CHECK(strcmp(lines[2], "fresh=run") == 0, "fresh record got '%s'",
              lines[2]);
        CHECK(strcmp(lines[3], "RESULT: PASS") == 0, "last line got '%s'",
              lines[3]);
    }
}

static void test_truncate_keeps_run_marker(const char *path)
{
    char buf[BUF_CAP];
    char *lines[MAX_LINES];
    const char *marker =
        "run=1700000000-1234 profile=/tmp/ram-soak.conf size_mib=64 seconds=60";
    char seeded[BUF_CAP];
    size_t n;

    /* A runner appends its marker just before launching. Truncate discards the
     * earlier run but must keep that marker: it is the identity of this run. */
    (void)snprintf(seeded, sizeof seeded,
                   "old=run\nRESULT: PASS\n%s\n", marker);
    CHECK(write_log(path, seeded) == 0, "cannot seed %s", path);
    probe_set_path(path);
    CHECK(probe_open_mode("hello", "0.1.0", PROBE_LOG_MODE_TRUNCATE) == 0,
          "probe_open_mode(truncate) returned non-zero");
    CHECK(strcmp(probe_log_mode_name(PROBE_LOG_MODE_TRUNCATE), "truncate") == 0,
          "truncate mode name is not 'truncate'");
    CHECK(strcmp(probe_log_mode_name(PROBE_LOG_MODE_APPEND), "append") == 0,
          "append mode name is not 'append'");
    CHECK(probe_record("fresh=run") == 0, "probe_record failed");
    CHECK(probe_result(0, NULL) == 0, "probe_result(0) must return 0");

    CHECK(read_log(path, buf, sizeof buf) == 0, "read_log failed for %s", path);
    n = split_lines(buf, lines, MAX_LINES);
    CHECK(n == 5, "expected 5 lines after truncate + marker, got %zu", n);
    CHECK(strstr(buf, "old=run") == NULL,
          "PROBE_LOG_TRUNCATE left the earlier run in place");

    if (n >= 5) {
        CHECK(strcmp(lines[0], "probe=hello version=0.1.0") == 0,
              "header got '%s'", lines[0]);
        CHECK(strstr(lines[1], "log=truncated path=") == lines[1],
              "truncate record got '%s'", lines[1]);
        CHECK(strcmp(lines[2], marker) == 0,
              "run marker was not kept: got '%s'", lines[2]);
        CHECK(strcmp(lines[3], "fresh=run") == 0, "fresh record got '%s'",
              lines[3]);
        CHECK(strcmp(lines[4], "RESULT: PASS") == 0, "last line got '%s'",
              lines[4]);
    }
}

static void test_truncate_drops_stale_marker(const char *path)
{
    char buf[BUF_CAP];
    char *lines[MAX_LINES];
    size_t n;

    /* A marker followed by its own records belongs to an older, unfinished
     * run. A manual truncating send must not inherit that identity. */
    CHECK(write_log(path,
                    "run=1600000000-99 profile=/tmp/old.conf size_mib=1 "
                    "seconds=1\ntick elapsed_s=1 bytes=1 errors=0\n") == 0,
          "cannot seed %s", path);
    probe_set_path(path);
    CHECK(probe_open_mode("hello", "0.1.0", PROBE_LOG_MODE_TRUNCATE) == 0,
          "probe_open_mode(truncate) returned non-zero");
    CHECK(probe_record("fresh=run") == 0, "probe_record failed");
    CHECK(probe_result(0, NULL) == 0, "probe_result(0) must return 0");

    CHECK(read_log(path, buf, sizeof buf) == 0, "read_log failed for %s", path);
    n = split_lines(buf, lines, MAX_LINES);
    CHECK(n == 4, "expected 4 lines after dropping a stale marker, got %zu", n);
    CHECK(strstr(buf, "run=1600000000-99") == NULL,
          "a stale run marker was kept");
}

static void test_result_without_open(const char *path)
{
    /* The previous test closed the log, so the module is already in its
     * unopened state. A payload that cannot write its verdict has not passed,
     * so probe_result() must report failure rather than a silent 0. */
    probe_set_path(path);
    CHECK(probe_result(0, NULL) == 1,
          "probe_result without probe_open must return 1");
}

/* ---- log budget ---- */

static void test_log_iteration_sampling(void)
{
    uint64_t i;
    const uint64_t last = 10u;
    const unsigned every = 4u;

    /* log_every=1 is the default: every iteration is written. */
    for (i = 0; i <= last; i++) {
        CHECK(probe_log_iteration(i, 1u, 0) == 1,
              "iteration %llu was sampled away at log_every=1",
              (unsigned long long)i);
    }

    /* Every fourth 0-based iteration, plus the last even when it does not
     * fall on the interval. */
    for (i = 0; i <= last; i++) {
        const int want = ((i % every) == 0u) || i == last;

        CHECK(probe_log_iteration(i, every, i == last) == want,
              "iteration %llu logged=%d, want %d at log_every=%u",
              (unsigned long long)i,
              probe_log_iteration(i, every, i == last), want, every);
    }

    /* The last iteration is never sampled away, whatever the interval. */
    CHECK(probe_log_iteration(9u, 1000000u, 1) == 1,
          "the last iteration was sampled away by a large log_every");
    /* A zero interval means every iteration, not none. */
    CHECK(probe_log_iteration(3u, 0u, 0) == 1,
          "log_every=0 suppressed an iteration instead of logging every one");
}

static void test_log_histogram_policy(void)
{
    size_t histograms = 0;
    unsigned i;

    /* A clean run verifies every iteration but writes only the final
     * histogram. */
    for (i = 0; i < 10u; i++) {
        const int last = i == 9u;

        if (probe_log_histogram(1, 0u, last)) {
            histograms++;
        }
    }
    CHECK(histograms == 1u,
          "a clean frame run wrote %zu histograms, want exactly 1",
          histograms);

    /* A mismatching non-final frame writes one. */
    CHECK(probe_log_histogram(1, 3u, 0) == 1,
          "a mismatching frame did not emit a histogram");

    /* A mismatching final frame writes exactly one, not one for the mismatch
     * plus another for the end of the run. */
    histograms = 0;
    for (i = 0; i < 10u; i++) {
        const int last = i == 9u;
        const size_t mismatches = last ? 7u : 0u;

        if (probe_log_histogram(1, mismatches, last)) {
            histograms++;
        }
    }
    CHECK(histograms == 1u,
          "a mismatching final frame wrote %zu histograms, want exactly 1",
          histograms);

    /* An iteration that was not verified never writes one, whatever the
     * mismatch count says. */
    CHECK(probe_log_histogram(0, 5u, 0) == 0,
          "an unverified iteration emitted a histogram");
}

int main(void)
{
    char tmpl[] = "/tmp/probe-test-XXXXXX";
    int fd = mkstemp(tmpl);

    if (fd < 0) {
        fprintf(stderr, "mkstemp failed\n");
        return 1;
    }
    close(fd);

    test_pass(tmpl);
    test_fail(tmpl);
    test_skip(tmpl);
    test_append_preserves_previous_run(tmpl);
    test_truncate_flag(tmpl);
    test_truncate_keeps_run_marker(tmpl);
    test_truncate_drops_stale_marker(tmpl);
    test_result_without_open(tmpl);
    test_log_iteration_sampling();
    test_log_histogram_policy();

    unlink(tmpl);

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("probe: output channel + path + append/truncate + log budget OK\n");
    return 0;
}
