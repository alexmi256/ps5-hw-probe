#define _POSIX_C_SOURCE 200809L

#include "probe.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/*
 * The log is a single FILE* owned by this module: probe_open() opens it,
 * probe_record() appends to it, and probe_result() writes the verdict and
 * closes it. Keeping the descriptor here means a payload never has to thread a
 * handle through its own code, and the close + fsync happen in exactly one
 * place.
 */
static FILE *g_file = NULL;
static int g_fd = -1;
static const char *g_path = NULL;
static char g_resolved[256];
static char g_name[64] = "unknown";
static char g_version[64] = "unknown";

/* A run marker line is short (an id, a config path and two integers). */
#define PROBE_RUN_MARKER_MAX 512

/*
 * Remember the "run=..." line that ends an existing log. Truncate mode uses
 * this to keep the identity of the run that is starting while discarding every
 * earlier record: tools/burn-in.sh appends its marker as the last line just
 * before launching, and O_TRUNC would otherwise erase it. A marker followed by
 * records belongs to an older, unfinished run and is not kept, so an operator's
 * manual truncating send cannot inherit a stale identity. Best effort: an
 * unreadable file simply means nothing is preserved.
 */
static void read_last_run_marker(const char *path, char *out, size_t cap)
{
    FILE *f;
    char line[PROBE_RUN_MARKER_MAX];

    out[0] = '\0';
    f = fopen(path, "r");
    if (f == NULL) {
        return;
    }
    while (fgets(line, sizeof line, f) != NULL) {
        size_t n;

        n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) {
            n--;
        }
        if (n == 0) {
            continue; /* blank line: the marker is still the last record */
        }
        if (strncmp(line, "run=", 4) == 0 && n < cap) {
            memcpy(out, line, n);
            out[n] = '\0';
        } else {
            /* Any other record after the marker makes it stale. */
            out[0] = '\0';
        }
    }
    fclose(f);
}

void probe_set_path(const char *path)
{
    g_path = path;
    g_resolved[0] = '\0';
}

const char *probe_name(void)
{
    return g_name;
}

const char *probe_version(void)
{
    return g_version;
}

static void copy_identity(char *dst, size_t size, const char *src)
{
    int n;

    if (src == NULL || src[0] == '\0') {
        src = "unknown";
    }
    n = snprintf(dst, size, "%s", src);
    if (n < 0 || (size_t)n >= size) {
        /* Truncation is harmless here: an identity in the marker is for a
         * human reading it, not part of the output contract. */
        dst[size - 1u] = '\0';
    }
}

const char *probe_path(void)
{
    if (g_resolved[0] != '\0') {
        return g_resolved;
    }
    return g_path;
}

int probe_open(const char *name, const char *version)
{
    return probe_open_flags(name, version, PROBE_LOG_APPEND);
}

int probe_open_mode(const char *name, const char *version, probe_log_mode mode)
{
    return probe_open_flags(name, version,
                            mode == PROBE_LOG_MODE_TRUNCATE
                                ? PROBE_LOG_TRUNCATE
                                : PROBE_LOG_APPEND);
}

const char *probe_log_mode_name(probe_log_mode mode)
{
    return mode == PROBE_LOG_MODE_TRUNCATE ? "truncate" : "append";
}

int probe_log_iteration(uint64_t iteration, unsigned log_every, int last)
{
    const unsigned every = log_every != 0 ? log_every : 1u;

    if (last) {
        return 1;
    }
    return (iteration % every) == 0u;
}

int probe_log_histogram(int verified, size_t mismatches, int last)
{
    if (!verified) {
        return 0;
    }
    return last || mismatches > 0u;
}

int probe_open_flags(const char *name, const char *version, unsigned flags)
{
    const int truncate = (flags & PROBE_LOG_TRUNCATE) != 0u;
    const int oflags = O_WRONLY | O_CREAT |
                       (truncate ? O_TRUNC : O_APPEND);
    const char *mode = truncate ? "w" : "a";
    char run_marker[PROBE_RUN_MARKER_MAX];
    int fd;
    FILE *f;
    int n;

    run_marker[0] = '\0';

    if (g_path != NULL) {
        n = snprintf(g_resolved, sizeof g_resolved, "%s", g_path);
    } else {
        n = snprintf(g_resolved, sizeof g_resolved, "/data/probe-%s.log",
                     name);
    }
    if (n < 0 || (size_t)n >= sizeof g_resolved) {
        g_resolved[0] = '\0';
        return -1;
    }

    /* Read before O_TRUNC: the runner's marker names this run. */
    if (truncate) {
        read_last_run_marker(g_resolved, run_marker, sizeof run_marker);
    }

    fd = open(g_resolved, oflags, 0666);
    if (fd < 0) {
        return -1;
    }
    f = fdopen(fd, mode);
    if (f == NULL) {
        close(fd);
        return -1;
    }

    g_fd = fd;
    g_file = f;
    copy_identity(g_name, sizeof g_name, name);
    copy_identity(g_version, sizeof g_version, version);

    if (fprintf(g_file, "probe=%s version=%s\n", name, version) < 0 ||
        fprintf(g_file, "log=%s path=%s\n", truncate ? "truncated" : "append",
                g_resolved) < 0 ||
        (run_marker[0] != '\0' &&
         fprintf(g_file, "%s\n", run_marker) < 0) ||
        fflush(g_file) != 0) {
        fclose(g_file);
        g_file = NULL;
        g_fd = -1;
        return -1;
    }
    return 0;
}

int probe_record(const char *fmt, ...)
{
    va_list ap;
    int n;

    if (g_file == NULL) {
        return -1;
    }

    va_start(ap, fmt);
    n = vfprintf(g_file, fmt, ap);
    va_end(ap);
    if (n < 0 || fputc('\n', g_file) == EOF) {
        return -1;
    }
    return fflush(g_file) == 0 ? 0 : -1;
}

int probe_result(int failed, const char *fmt, ...)
{
    int code;

    if (g_file == NULL) {
        /* A payload that cannot write its verdict has not passed. */
        return 1;
    }

    code = failed > 0 ? 1 : 0;

    if (failed < 0) {
        fputs("RESULT: SKIP ", g_file);
        if (fmt != NULL) {
            va_list ap;
            va_start(ap, fmt);
            vfprintf(g_file, fmt, ap);
            va_end(ap);
        }
        fputc('\n', g_file);
    } else if (failed > 0) {
        fprintf(g_file, "RESULT: FAIL %d errors\n", failed);
    } else {
        fputs("RESULT: PASS\n", g_file);
    }

    fflush(g_file);
    fsync(g_fd);
    fclose(g_file);
    g_file = NULL;
    g_fd = -1;

    return code;
}
