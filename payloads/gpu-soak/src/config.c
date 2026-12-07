/*
 * Config-file parsing for gpu-soak. See config.h for the contract.
 *
 * Kept free of any payload or console dependency so tests/host can compile it
 * directly; it uses only the C library.
 */
#include "config.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *trim_left(const char *s, const char *end)
{
    while (s < end && (*s == ' ' || *s == '\t' || *s == '\r' ||
                       *s == '\f' || *s == '\v')) {
        s++;
    }
    return s;
}

static const char *trim_right(const char *s, const char *end)
{
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' ||
                       end[-1] == '\f' || end[-1] == '\v')) {
        end--;
    }
    return end;
}

static int key_matches(const char *s, const char *end, const char *key)
{
    size_t n = strlen(key);

    return (size_t)(end - s) == n && memcmp(s, key, n) == 0;
}

/* Parse a bare unsigned decimal; rejects a sign, trailing junk, or overflow. */
static int parse_unsigned(const char *s, const char *end, unsigned long long *out)
{
    char *e;
    const char *tail;
    unsigned long long v;

    if (s == end || *s == '-') {
        return -1;
    }

    errno = 0;
    v = strtoull(s, &e, 10);
    if (errno != 0) {
        return -1;
    }
    tail = trim_left(e, end);
    if (tail != end) {
        return -1;
    }

    *out = v;
    return 0;
}

static unsigned clamp_seconds(unsigned long long v)
{
    if (v < GPU_SOAK_CONFIG_SECONDS_MIN) {
        return GPU_SOAK_CONFIG_SECONDS_MIN;
    }
    if (v > GPU_SOAK_CONFIG_SECONDS_MAX) {
        return GPU_SOAK_CONFIG_SECONDS_MAX;
    }
    return (unsigned)v;
}

/* 0 is a legal value (time-bounded), so only the top is clamped. */
static uint64_t clamp_iterations(unsigned long long v)
{
    return v > GPU_SOAK_CONFIG_ITERATIONS_MAX ? GPU_SOAK_CONFIG_ITERATIONS_MAX
                                             : (uint64_t)v;
}

static unsigned clamp_fence_timeout_ms(unsigned long long v)
{
    if (v < GPU_SOAK_CONFIG_FENCE_TIMEOUT_MS_MIN) {
        return GPU_SOAK_CONFIG_FENCE_TIMEOUT_MS_MIN;
    }
    if (v > GPU_SOAK_CONFIG_FENCE_TIMEOUT_MS_MAX) {
        return GPU_SOAK_CONFIG_FENCE_TIMEOUT_MS_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_verify_every(unsigned long long v)
{
    if (v < GPU_SOAK_CONFIG_VERIFY_EVERY_MIN) {
        return GPU_SOAK_CONFIG_VERIFY_EVERY_MIN;
    }
    if (v > GPU_SOAK_CONFIG_VERIFY_EVERY_MAX) {
        return GPU_SOAK_CONFIG_VERIFY_EVERY_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_max_timeouts(unsigned long long v)
{
    if (v < GPU_SOAK_CONFIG_MAX_TIMEOUTS_MIN) {
        return GPU_SOAK_CONFIG_MAX_TIMEOUTS_MIN;
    }
    if (v > GPU_SOAK_CONFIG_MAX_TIMEOUTS_MAX) {
        return GPU_SOAK_CONFIG_MAX_TIMEOUTS_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_init_timeout_ms(unsigned long long v)
{
    if (v < GPU_SOAK_CONFIG_INIT_TIMEOUT_MS_MIN) {
        return GPU_SOAK_CONFIG_INIT_TIMEOUT_MS_MIN;
    }
    if (v > GPU_SOAK_CONFIG_INIT_TIMEOUT_MS_MAX) {
        return GPU_SOAK_CONFIG_INIT_TIMEOUT_MS_MAX;
    }
    return (unsigned)v;
}

/* 0 is legal (discovery only), so only the top is clamped. */
static unsigned clamp_teardown_call(unsigned long long v)
{
    return v > GPU_SOAK_CONFIG_TEARDOWN_CALL_MAX
               ? GPU_SOAK_CONFIG_TEARDOWN_CALL_MAX
               : (unsigned)v;
}

void gpu_soak_config_init(gpu_soak_config *cfg)
{
    cfg->seconds = GPU_SOAK_CONFIG_DEFAULT_SECONDS;
    cfg->iterations = GPU_SOAK_CONFIG_DEFAULT_ITERATIONS;
    cfg->seed = GPU_SOAK_CONFIG_DEFAULT_SEED;
    cfg->fence_timeout_ms = GPU_SOAK_CONFIG_DEFAULT_FENCE_TIMEOUT_MS;
    cfg->verify_every = GPU_SOAK_CONFIG_DEFAULT_VERIFY_EVERY;
    cfg->max_timeouts = GPU_SOAK_CONFIG_DEFAULT_MAX_TIMEOUTS;
    cfg->init_timeout_ms = GPU_SOAK_CONFIG_DEFAULT_INIT_TIMEOUT_MS;
    cfg->teardown_call = GPU_SOAK_CONFIG_DEFAULT_TEARDOWN_CALL;
}

int gpu_soak_config_parse_line(gpu_soak_config *cfg, const char *line,
                               size_t len)
{
    const char *end = line + len;
    const char *p = trim_left(line, end);
    const char *eq;
    const char *key_end;
    const char *val;
    const char *val_end;
    unsigned long long v;

    if (p == end || *p == '#' || *p == ';') {
        return 0; /* blank or comment */
    }

    eq = memchr(p, '=', (size_t)(end - p));
    if (eq == NULL) {
        return 0; /* not a key=value line */
    }

    key_end = trim_right(p, eq);
    val = trim_left(eq + 1, end);
    val_end = trim_right(val, end);

    if (key_matches(p, key_end, "seconds")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->seconds = clamp_seconds(v);
        return 0;
    }
    if (key_matches(p, key_end, "iterations")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->iterations = clamp_iterations(v);
        return 0;
    }
    if (key_matches(p, key_end, "seed")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->seed = (uint64_t)v;
        return 0;
    }
    if (key_matches(p, key_end, "fence_timeout_ms")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->fence_timeout_ms = clamp_fence_timeout_ms(v);
        return 0;
    }
    if (key_matches(p, key_end, "verify_every")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->verify_every = clamp_verify_every(v);
        return 0;
    }
    if (key_matches(p, key_end, "max_timeouts")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->max_timeouts = clamp_max_timeouts(v);
        return 0;
    }
    if (key_matches(p, key_end, "init_timeout_ms")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->init_timeout_ms = clamp_init_timeout_ms(v);
        return 0;
    }
    if (key_matches(p, key_end, "teardown_call")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->teardown_call = clamp_teardown_call(v);
        return 0;
    }
    return 0; /* unknown key */
}

int gpu_soak_config_load(gpu_soak_config *cfg, const char *path,
                         size_t *rejected)
{
    FILE *f;
    char line[256];

    if (rejected != NULL) {
        *rejected = 0;
    }

    f = fopen(path, "r");
    if (f == NULL) {
        return errno == ENOENT ? 0 : -1;
    }

    while (fgets(line, sizeof line, f) != NULL) {
        size_t n = strlen(line);

        if (n > 0 && line[n - 1] == '\n') {
            n--;
        }
        if (n > 0 && line[n - 1] == '\r') {
            n--;
        }
        if (gpu_soak_config_parse_line(cfg, line, n) != 0 && rejected != NULL) {
            (*rejected)++;
        }
    }

    fclose(f);
    return 0;
}
