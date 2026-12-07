/*
 * Config-file parsing for vram-pattern. See config.h for the contract.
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

static size_t clamp_size_mib(unsigned long long v)
{
    if (v < VRAM_CONFIG_SIZE_MIB_MIN) {
        return VRAM_CONFIG_SIZE_MIB_MIN;
    }
    if (v > VRAM_CONFIG_SIZE_MIB_MAX) {
        return VRAM_CONFIG_SIZE_MIB_MAX;
    }
    return (size_t)v;
}

static unsigned clamp_markers(unsigned long long v)
{
    if (v < VRAM_CONFIG_MARKERS_MIN) {
        return VRAM_CONFIG_MARKERS_MIN;
    }
    if (v > VRAM_CONFIG_MARKERS_MAX) {
        return VRAM_CONFIG_MARKERS_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_batch(unsigned long long v)
{
    if (v < VRAM_CONFIG_BATCH_MIN) {
        return VRAM_CONFIG_BATCH_MIN;
    }
    if (v > VRAM_CONFIG_BATCH_MAX) {
        return VRAM_CONFIG_BATCH_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_fence_timeout_ms(unsigned long long v)
{
    if (v < VRAM_CONFIG_FENCE_TIMEOUT_MS_MIN) {
        return VRAM_CONFIG_FENCE_TIMEOUT_MS_MIN;
    }
    if (v > VRAM_CONFIG_FENCE_TIMEOUT_MS_MAX) {
        return VRAM_CONFIG_FENCE_TIMEOUT_MS_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_init_timeout_ms(unsigned long long v)
{
    if (v < VRAM_CONFIG_INIT_TIMEOUT_MS_MIN) {
        return VRAM_CONFIG_INIT_TIMEOUT_MS_MIN;
    }
    if (v > VRAM_CONFIG_INIT_TIMEOUT_MS_MAX) {
        return VRAM_CONFIG_INIT_TIMEOUT_MS_MAX;
    }
    return (unsigned)v;
}

/* 0 is legal (discovery only), so only the top is clamped. */
static unsigned clamp_teardown_call(unsigned long long v)
{
    return v > VRAM_CONFIG_TEARDOWN_CALL_MAX
               ? VRAM_CONFIG_TEARDOWN_CALL_MAX
               : (unsigned)v;
}

void vram_config_init(vram_config *cfg)
{
    cfg->size_mib = VRAM_CONFIG_DEFAULT_SIZE_MIB;
    cfg->markers = VRAM_CONFIG_DEFAULT_MARKERS;
    cfg->batch = VRAM_CONFIG_DEFAULT_BATCH;
    cfg->seed = VRAM_CONFIG_DEFAULT_SEED;
    cfg->fence_timeout_ms = VRAM_CONFIG_DEFAULT_FENCE_TIMEOUT_MS;
    cfg->init_timeout_ms = VRAM_CONFIG_DEFAULT_INIT_TIMEOUT_MS;
    cfg->teardown_call = VRAM_CONFIG_DEFAULT_TEARDOWN_CALL;
}

int vram_config_parse_line(vram_config *cfg, const char *line, size_t len)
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

    if (key_matches(p, key_end, "size_mib")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->size_mib = clamp_size_mib(v);
        return 0;
    }
    if (key_matches(p, key_end, "markers")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->markers = clamp_markers(v);
        return 0;
    }
    if (key_matches(p, key_end, "batch")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->batch = clamp_batch(v);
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

int vram_config_load(vram_config *cfg, const char *path, size_t *rejected)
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
        if (vram_config_parse_line(cfg, line, n) != 0 && rejected != NULL) {
            (*rejected)++;
        }
    }

    fclose(f);
    return 0;
}
