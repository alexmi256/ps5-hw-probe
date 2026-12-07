/*
 * Config-file parsing for ram-soak. See config.h for the contract.
 *
 * Kept free of any payload or console dependency so tests/host can compile it
 * directly; it uses only the C library and soak.h (for the mode enum).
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

static int parse_pool(const char *s, const char *end, soak_pool *out)
{
    if (key_matches(s, end, "direct")) {
        *out = SOAK_POOL_DIRECT;
        return 0;
    }
    if (key_matches(s, end, "flexible")) {
        *out = SOAK_POOL_FLEXIBLE;
        return 0;
    }
    return -1;
}

static int parse_mode(const char *s, const char *end, soak_mode *out)
{
    if (key_matches(s, end, "sequential")) {
        *out = SOAK_MODE_SEQUENTIAL;
        return 0;
    }
    if (key_matches(s, end, "random")) {
        *out = SOAK_MODE_RANDOM;
        return 0;
    }
    if (key_matches(s, end, "mixed")) {
        *out = SOAK_MODE_MIXED;
        return 0;
    }
    if (key_matches(s, end, "all")) {
        *out = SOAK_MODE_ALL;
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

static size_t clamp_segments(unsigned long long v)
{
    if (v < SOAK_CONFIG_SEGMENTS_MIN) {
        return SOAK_CONFIG_SEGMENTS_MIN;
    }
    if (v > SOAK_CONFIG_SEGMENTS_MAX) {
        return SOAK_CONFIG_SEGMENTS_MAX;
    }
    return (size_t)v;
}

static size_t clamp_segment_mib(unsigned long long v)
{
    if (v < SOAK_CONFIG_SEGMENT_MIB_MIN) {
        return SOAK_CONFIG_SEGMENT_MIB_MIN;
    }
    if (v > SOAK_CONFIG_SEGMENT_MIB_MAX) {
        return SOAK_CONFIG_SEGMENT_MIB_MAX;
    }
    return (size_t)v;
}

static size_t clamp_chunk_mib(unsigned long long v)
{
    if (v < SOAK_CONFIG_CHUNK_MIB_MIN) {
        return SOAK_CONFIG_CHUNK_MIB_MIN;
    }
    if (v > SOAK_CONFIG_CHUNK_MIB_MAX) {
        return SOAK_CONFIG_CHUNK_MIB_MAX;
    }
    return (size_t)v;
}

static size_t clamp_offset_step_mib(unsigned long long v)
{
    if (v > SOAK_CONFIG_OFFSET_STEP_MIB_MAX) {
        return SOAK_CONFIG_OFFSET_STEP_MIB_MAX;
    }
    return (size_t)v;
}

static unsigned clamp_run_index(unsigned long long v)
{
    if (v > SOAK_CONFIG_RUN_INDEX_MAX) {
        return SOAK_CONFIG_RUN_INDEX_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_seconds(unsigned long long v)
{
    if (v < SOAK_CONFIG_SECONDS_MIN) {
        return SOAK_CONFIG_SECONDS_MIN;
    }
    if (v > SOAK_CONFIG_SECONDS_MAX) {
        return SOAK_CONFIG_SECONDS_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_tick_s(unsigned long long v)
{
    if (v < SOAK_CONFIG_TICK_S_MIN) {
        return SOAK_CONFIG_TICK_S_MIN;
    }
    if (v > SOAK_CONFIG_TICK_S_MAX) {
        return SOAK_CONFIG_TICK_S_MAX;
    }
    return (unsigned)v;
}

void soak_config_init(soak_config *cfg)
{
    cfg->pool = SOAK_CONFIG_DEFAULT_POOL;
    cfg->chunk_mib = SOAK_CONFIG_DEFAULT_CHUNK_MIB;
    cfg->segments = SOAK_CONFIG_DEFAULT_SEGMENTS;
    cfg->segment_mib = SOAK_CONFIG_DEFAULT_SEGMENT_MIB;
    cfg->offset_step_mib = SOAK_CONFIG_DEFAULT_OFFSET_STEP_MIB;
    cfg->run_index = SOAK_CONFIG_DEFAULT_RUN_INDEX;
    cfg->seconds = SOAK_CONFIG_DEFAULT_SECONDS;
    cfg->mode = SOAK_CONFIG_DEFAULT_MODE;
    cfg->tick_s = SOAK_CONFIG_DEFAULT_TICK_S;
    cfg->seed = SOAK_CONFIG_DEFAULT_SEED;
    cfg->log_mode = SOAK_CONFIG_DEFAULT_LOG_MODE;
}

int soak_config_parse_line(soak_config *cfg, const char *line, size_t len)
{
    const char *end = line + len;
    const char *p = trim_left(line, end);
    const char *eq;
    const char *key_end;
    const char *val;
    const char *val_end;
    unsigned long long v;
    soak_mode m;
    soak_pool pl;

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

    if (key_matches(p, key_end, "pool")) {
        if (parse_pool(val, val_end, &pl) != 0) {
            return -1;
        }
        cfg->pool = pl;
        return 0;
    }
    if (key_matches(p, key_end, "chunk_mib")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->chunk_mib = clamp_chunk_mib(v);
        return 0;
    }
    if (key_matches(p, key_end, "segments")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->segments = clamp_segments(v);
        return 0;
    }
    if (key_matches(p, key_end, "segment_mib")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->segment_mib = clamp_segment_mib(v);
        return 0;
    }
    /* Deprecated spelling kept so pre-#56 profiles keep working. */
    if (key_matches(p, key_end, "size_mib")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->segment_mib = clamp_segment_mib(v);
        return 0;
    }
    if (key_matches(p, key_end, "offset_step_mib")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->offset_step_mib = clamp_offset_step_mib(v);
        return 0;
    }
    if (key_matches(p, key_end, "run_index")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->run_index = clamp_run_index(v);
        return 0;
    }
    if (key_matches(p, key_end, "seconds")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->seconds = clamp_seconds(v);
        return 0;
    }
    if (key_matches(p, key_end, "mode")) {
        if (parse_mode(val, val_end, &m) != 0) {
            return -1;
        }
        cfg->mode = m;
        return 0;
    }
    if (key_matches(p, key_end, "tick_s")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->tick_s = clamp_tick_s(v);
        return 0;
    }
    if (key_matches(p, key_end, "seed")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->seed = (uint64_t)v;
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

int soak_config_load(soak_config *cfg, const char *path, size_t *rejected)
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
        if (soak_config_parse_line(cfg, line, n) != 0 && rejected != NULL) {
            (*rejected)++;
        }
    }

    fclose(f);
    return 0;
}
