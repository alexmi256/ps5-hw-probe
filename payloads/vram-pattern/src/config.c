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

static unsigned clamp_regions(unsigned long long v)
{
    if (v < VRAM_CONFIG_REGIONS_MIN) {
        return VRAM_CONFIG_REGIONS_MIN;
    }
    if (v > VRAM_CONFIG_REGIONS_MAX) {
        return VRAM_CONFIG_REGIONS_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_dispatches(unsigned long long v)
{
    if (v < VRAM_CONFIG_DISPATCHES_MIN) {
        return VRAM_CONFIG_DISPATCHES_MIN;
    }
    if (v > VRAM_CONFIG_DISPATCHES_MAX) {
        return VRAM_CONFIG_DISPATCHES_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_seconds(unsigned long long v)
{
    /* parse_unsigned() has already rejected a sign, so 0 is the floor. */
    if (v > VRAM_CONFIG_SECONDS_MAX) {
        return VRAM_CONFIG_SECONDS_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_tick_s(unsigned long long v)
{
    if (v < VRAM_CONFIG_TICK_S_MIN) {
        return VRAM_CONFIG_TICK_S_MIN;
    }
    if (v > VRAM_CONFIG_TICK_S_MAX) {
        return VRAM_CONFIG_TICK_S_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_verify_every(unsigned long long v)
{
    if (v < VRAM_CONFIG_VERIFY_EVERY_MIN) {
        return VRAM_CONFIG_VERIFY_EVERY_MIN;
    }
    if (v > VRAM_CONFIG_VERIFY_EVERY_MAX) {
        return VRAM_CONFIG_VERIFY_EVERY_MAX;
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

static unsigned clamp_log_every(unsigned long long v)
{
    if (v < VRAM_CONFIG_LOG_EVERY_MIN) {
        return VRAM_CONFIG_LOG_EVERY_MIN;
    }
    if (v > VRAM_CONFIG_LOG_EVERY_MAX) {
        return VRAM_CONFIG_LOG_EVERY_MAX;
    }
    return (unsigned)v;
}

static int parse_alloc(const char *s, const char *end, vram_alloc *out)
{
    if (key_matches(s, end, "direct")) {
        *out = VRAM_ALLOC_DIRECT;
        return 0;
    }
    if (key_matches(s, end, "main")) {
        *out = VRAM_ALLOC_MAIN;
        return 0;
    }
    return -1;
}

static int parse_log_mode(const char *s, const char *end, probe_log_mode *out)
{
    if (key_matches(s, end, "append")) {
        *out = PROBE_LOG_MODE_APPEND;
        return 0;
    }
    if (key_matches(s, end, "truncate")) {
        *out = PROBE_LOG_MODE_TRUNCATE;
        return 0;
    }
    return -1;
}

const char *vram_alloc_name(vram_alloc alloc)
{
    switch (alloc) {
    case VRAM_ALLOC_MAIN:
        return "main";
    case VRAM_ALLOC_DIRECT:
    default:
        return "direct";
    }
}

void vram_config_init(vram_config *cfg)
{
    cfg->requested_size_mib = VRAM_CONFIG_DEFAULT_SIZE_MIB;
    cfg->size_mib = VRAM_CONFIG_DEFAULT_SIZE_MIB;
    cfg->alloc = VRAM_ALLOC_DIRECT;
    cfg->regions = VRAM_CONFIG_DEFAULT_REGIONS;
    cfg->dispatches = VRAM_CONFIG_DEFAULT_DISPATCHES;
    cfg->seconds = VRAM_CONFIG_DEFAULT_SECONDS;
    cfg->tick_s = VRAM_CONFIG_DEFAULT_TICK_S;
    cfg->verify_every = VRAM_CONFIG_DEFAULT_VERIFY_EVERY;
    cfg->seed = VRAM_CONFIG_DEFAULT_SEED;
    cfg->fence_timeout_ms = VRAM_CONFIG_DEFAULT_FENCE_TIMEOUT_MS;
    cfg->init_timeout_ms = VRAM_CONFIG_DEFAULT_INIT_TIMEOUT_MS;
    cfg->teardown_call = VRAM_CONFIG_DEFAULT_TEARDOWN_CALL;
    cfg->log_every = VRAM_CONFIG_DEFAULT_LOG_EVERY;
    cfg->log_mode = VRAM_CONFIG_DEFAULT_LOG_MODE;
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
    vram_alloc alloc;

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

    if (key_matches(p, key_end, "alloc")) {
        if (parse_alloc(val, val_end, &alloc) != 0) {
            return -1;
        }
        cfg->alloc = alloc;
        return 0;
    }
    if (key_matches(p, key_end, "size_mib")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->requested_size_mib = (uint64_t)v;
        cfg->size_mib = clamp_size_mib(v);
        return 0;
    }
    if (key_matches(p, key_end, "regions")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->regions = clamp_regions(v);
        return 0;
    }
    if (key_matches(p, key_end, "dispatches")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->dispatches = clamp_dispatches(v);
        return 0;
    }
    if (key_matches(p, key_end, "seconds")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->seconds = clamp_seconds(v);
        return 0;
    }
    if (key_matches(p, key_end, "tick_s")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->tick_s = clamp_tick_s(v);
        return 0;
    }
    if (key_matches(p, key_end, "verify_every")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->verify_every = clamp_verify_every(v);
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
    if (key_matches(p, key_end, "log_every")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->log_every = clamp_log_every(v);
        return 0;
    }
    if (key_matches(p, key_end, "log_mode")) {
        if (parse_log_mode(val, val_end, &cfg->log_mode) != 0) {
            return -1;
        }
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
