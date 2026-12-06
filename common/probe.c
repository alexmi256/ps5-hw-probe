#define _POSIX_C_SOURCE 200809L

#include "probe.h"

#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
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

void probe_set_path(const char *path)
{
    g_path = path;
}

int probe_open(const char *name, const char *version)
{
    char buf[256];
    const char *path = g_path;
    int fd;
    FILE *f;

    if (path == NULL) {
        int n = snprintf(buf, sizeof buf, "/data/probe-%s.log", name);
        if (n < 0 || (size_t)n >= sizeof buf) {
            return -1;
        }
        path = buf;
    }

    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) {
        return -1;
    }
    f = fdopen(fd, "w");
    if (f == NULL) {
        close(fd);
        return -1;
    }

    g_fd = fd;
    g_file = f;

    if (fprintf(g_file, "probe=%s version=%s\n", name, version) < 0 ||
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
