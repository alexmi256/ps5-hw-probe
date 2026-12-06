/*
 * Host tests for common/probe.c.
 *
 * The output channel is the one thing every payload depends on, so its format
 * is pinned here: a header line first, then key=value records in order, then
 * exactly one RESULT: line as the last line. probe_result() must also return
 * the process exit code, and each of the three verdict forms must be
 * producible — a FAIL that has never been exercised is a "PASS" that means
 * nothing on the console.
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
    size_t n;

    probe_set_path(path);
    CHECK(probe_open("hello", "0.1.0") == 0, "probe_open returned non-zero");
    CHECK(probe_record("channel=flat-file") == 0, "probe_record channel failed");
    CHECK(probe_record("note=host test") == 0, "probe_record note failed");
    CHECK(probe_result(0, NULL) == 0, "probe_result(0) must return 0");

    CHECK(read_log(path, buf, sizeof buf) == 0, "read_log failed for %s", path);
    n = split_lines(buf, lines, MAX_LINES);
    CHECK(n == 4, "expected 4 lines, got %zu", n);

    if (n >= 4) {
        CHECK(strcmp(lines[0], "probe=hello version=0.1.0") == 0,
              "header got '%s'", lines[0]);
        CHECK(strstr(lines[0], "probe=") != NULL, "header missing probe=");
        CHECK(strstr(lines[0], "version=") != NULL, "header missing version=");
        CHECK(strcmp(lines[1], "channel=flat-file") == 0,
              "record 1 got '%s'", lines[1]);
        CHECK(strcmp(lines[2], "note=host test") == 0,
              "record 2 got '%s'", lines[2]);
        CHECK(strcmp(lines[3], "RESULT: PASS") == 0,
              "last line got '%s'", lines[3]);
    }
}

static void test_fail(const char *path)
{
    char buf[BUF_CAP];
    char *lines[MAX_LINES];
    size_t n;

    probe_set_path(path);
    CHECK(probe_open("hello", "0.1.0") == 0, "probe_open returned non-zero");
    CHECK(probe_record("errors=3") == 0, "probe_record failed");
    CHECK(probe_result(3, NULL) == 1, "probe_result(3) must return 1");

    CHECK(read_log(path, buf, sizeof buf) == 0, "read_log failed for %s", path);
    n = split_lines(buf, lines, MAX_LINES);
    CHECK(n == 3, "expected 3 lines, got %zu", n);

    if (n >= 3) {
        CHECK(strcmp(lines[2], "RESULT: FAIL 3 errors") == 0,
              "last line got '%s'", lines[2]);
    }
}

static void test_skip(const char *path)
{
    char buf[BUF_CAP];
    char *lines[MAX_LINES];
    size_t n;

    probe_set_path(path);
    CHECK(probe_open("hello", "0.1.0") == 0, "probe_open returned non-zero");
    CHECK(probe_result(-1, "no GPU context") == 0,
          "probe_result(-1) must return 0");

    CHECK(read_log(path, buf, sizeof buf) == 0, "read_log failed for %s", path);
    n = split_lines(buf, lines, MAX_LINES);
    CHECK(n == 2, "expected 2 lines, got %zu", n);

    if (n >= 2) {
        CHECK(strcmp(lines[1], "RESULT: SKIP no GPU context") == 0,
              "last line got '%s'", lines[1]);
    }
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
    test_result_without_open(tmpl);

    unlink(tmpl);

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("probe: output channel OK\n");
    return 0;
}
