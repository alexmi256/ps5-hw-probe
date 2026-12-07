/*
 * Config-file parsing for vram-frame-soak. See config.h for the contract.
 *
 * Kept free of any payload or console dependency so tests/host can compile it
 * directly; it uses only the C library.
 */
#include "config.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *vram_kernel_name(vram_kernel kernel)
{
    return kernel == VRAM_KERNEL_BURN ? "burn" : "fill";
}

int vram_kernel_select(vram_kernel requested, size_t fill_bytes,
                       size_t burn_bytes, vram_kernel *out)
{
    size_t available = requested == VRAM_KERNEL_BURN ? burn_bytes : fill_bytes;

    if (available == 0) {
        return -1;
    }
    if (out != NULL) {
        *out = requested;
    }
    return 0;
}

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
static int parse_unsigned(const char *s, const char *end,
                          unsigned long long *out)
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
    if (v < VRAM_FRAME_CONFIG_SIZE_MIB_MIN) {
        return VRAM_FRAME_CONFIG_SIZE_MIB_MIN;
    }
    if (v > VRAM_FRAME_CONFIG_SIZE_MIB_MAX) {
        return VRAM_FRAME_CONFIG_SIZE_MIB_MAX;
    }
    return (size_t)v;
}

static unsigned clamp_seconds(unsigned long long v)
{
    /* parse_unsigned() has already rejected a sign, so 0 is the floor. */
    if (v > VRAM_FRAME_CONFIG_SECONDS_MAX) {
        return VRAM_FRAME_CONFIG_SECONDS_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_tick_s(unsigned long long v)
{
    if (v < VRAM_FRAME_CONFIG_TICK_S_MIN) {
        return VRAM_FRAME_CONFIG_TICK_S_MIN;
    }
    if (v > VRAM_FRAME_CONFIG_TICK_S_MAX) {
        return VRAM_FRAME_CONFIG_TICK_S_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_verify_every(unsigned long long v)
{
    if (v < VRAM_FRAME_CONFIG_VERIFY_EVERY_MIN) {
        return VRAM_FRAME_CONFIG_VERIFY_EVERY_MIN;
    }
    if (v > VRAM_FRAME_CONFIG_VERIFY_EVERY_MAX) {
        return VRAM_FRAME_CONFIG_VERIFY_EVERY_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_flip_timeout_s(unsigned long long v)
{
    if (v < VRAM_FRAME_CONFIG_FLIP_TIMEOUT_S_MIN) {
        return VRAM_FRAME_CONFIG_FLIP_TIMEOUT_S_MIN;
    }
    if (v > VRAM_FRAME_CONFIG_FLIP_TIMEOUT_S_MAX) {
        return VRAM_FRAME_CONFIG_FLIP_TIMEOUT_S_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_fence_timeout_ms(unsigned long long v)
{
    if (v < VRAM_FRAME_CONFIG_FENCE_TIMEOUT_MS_MIN) {
        return VRAM_FRAME_CONFIG_FENCE_TIMEOUT_MS_MIN;
    }
    if (v > VRAM_FRAME_CONFIG_FENCE_TIMEOUT_MS_MAX) {
        return VRAM_FRAME_CONFIG_FENCE_TIMEOUT_MS_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_init_timeout_ms(unsigned long long v)
{
    if (v < VRAM_FRAME_CONFIG_INIT_TIMEOUT_MS_MIN) {
        return VRAM_FRAME_CONFIG_INIT_TIMEOUT_MS_MIN;
    }
    if (v > VRAM_FRAME_CONFIG_INIT_TIMEOUT_MS_MAX) {
        return VRAM_FRAME_CONFIG_INIT_TIMEOUT_MS_MAX;
    }
    return (unsigned)v;
}

/* 0 is legal (discovery only), so only the top is clamped. */
static unsigned clamp_teardown_call(unsigned long long v)
{
    return v > VRAM_FRAME_CONFIG_TEARDOWN_CALL_MAX
               ? VRAM_FRAME_CONFIG_TEARDOWN_CALL_MAX
               : (unsigned)v;
}

static unsigned clamp_burn_iters(unsigned long long v)
{
    if (v < VRAM_FRAME_CONFIG_BURN_ITERS_MIN) {
        return VRAM_FRAME_CONFIG_BURN_ITERS_MIN;
    }
    if (v > VRAM_FRAME_CONFIG_BURN_ITERS_MAX) {
        return VRAM_FRAME_CONFIG_BURN_ITERS_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_queue_depth(unsigned long long v)
{
    if (v < VRAM_FRAME_CONFIG_QUEUE_DEPTH_MIN) {
        return VRAM_FRAME_CONFIG_QUEUE_DEPTH_MIN;
    }
    if (v > VRAM_FRAME_CONFIG_QUEUE_DEPTH_MAX) {
        return VRAM_FRAME_CONFIG_QUEUE_DEPTH_MAX;
    }
    return (unsigned)v;
}

static unsigned clamp_present(unsigned long long v)
{
    return v > VRAM_FRAME_CONFIG_PRESENT_MAX ? VRAM_FRAME_CONFIG_PRESENT_MAX
                                             : (unsigned)v;
}

static unsigned clamp_log_every(unsigned long long v)
{
    if (v < VRAM_FRAME_CONFIG_LOG_EVERY_MIN) {
        return VRAM_FRAME_CONFIG_LOG_EVERY_MIN;
    }
    if (v > VRAM_FRAME_CONFIG_LOG_EVERY_MAX) {
        return VRAM_FRAME_CONFIG_LOG_EVERY_MAX;
    }
    return (unsigned)v;
}

static int parse_kernel(const char *s, const char *end, vram_kernel *out)
{
    if (key_matches(s, end, "fill")) {
        *out = VRAM_KERNEL_FILL;
        return 0;
    }
    if (key_matches(s, end, "burn")) {
        *out = VRAM_KERNEL_BURN;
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

void vram_frame_config_init(vram_frame_config *cfg)
{
    cfg->requested_size_mib = VRAM_FRAME_CONFIG_DEFAULT_SIZE_MIB;
    cfg->size_mib = VRAM_FRAME_CONFIG_DEFAULT_SIZE_MIB;
    cfg->seconds = VRAM_FRAME_CONFIG_DEFAULT_SECONDS;
    cfg->tick_s = VRAM_FRAME_CONFIG_DEFAULT_TICK_S;
    cfg->frames = VRAM_FRAME_CONFIG_DEFAULT_FRAMES;
    cfg->verify_every = VRAM_FRAME_CONFIG_DEFAULT_VERIFY_EVERY;
    cfg->flip_timeout_s = VRAM_FRAME_CONFIG_DEFAULT_FLIP_TIMEOUT_S;
    cfg->seed = VRAM_FRAME_CONFIG_DEFAULT_SEED;
    cfg->fence_timeout_ms = VRAM_FRAME_CONFIG_DEFAULT_FENCE_TIMEOUT_MS;
    cfg->init_timeout_ms = VRAM_FRAME_CONFIG_DEFAULT_INIT_TIMEOUT_MS;
    cfg->teardown_call = VRAM_FRAME_CONFIG_DEFAULT_TEARDOWN_CALL;
    cfg->kernel = VRAM_KERNEL_FILL;
    cfg->burn_iters = VRAM_FRAME_CONFIG_DEFAULT_BURN_ITERS;
    cfg->queue_depth = VRAM_FRAME_CONFIG_DEFAULT_QUEUE_DEPTH;
    cfg->present = VRAM_FRAME_CONFIG_DEFAULT_PRESENT;
    cfg->log_every = VRAM_FRAME_CONFIG_DEFAULT_LOG_EVERY;
    cfg->log_mode = VRAM_FRAME_CONFIG_DEFAULT_LOG_MODE;
}

int vram_frame_config_parse_line(vram_frame_config *cfg, const char *line,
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

    if (key_matches(p, key_end, "size_mib")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->requested_size_mib = (uint64_t)v;
        cfg->size_mib = clamp_size_mib(v);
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
    if (key_matches(p, key_end, "frames")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->frames = (uint64_t)v;
        return 0;
    }
    if (key_matches(p, key_end, "verify_every")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->verify_every = clamp_verify_every(v);
        return 0;
    }
    if (key_matches(p, key_end, "flip_timeout_s")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->flip_timeout_s = clamp_flip_timeout_s(v);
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
    if (key_matches(p, key_end, "kernel")) {
        if (parse_kernel(val, val_end, &cfg->kernel) != 0) {
            return -1;
        }
        return 0;
    }
    if (key_matches(p, key_end, "burn_iters")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->burn_iters = clamp_burn_iters(v);
        return 0;
    }
    if (key_matches(p, key_end, "queue_depth")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->queue_depth = clamp_queue_depth(v);
        return 0;
    }
    if (key_matches(p, key_end, "present")) {
        if (parse_unsigned(val, val_end, &v) != 0) {
            return -1;
        }
        cfg->present = clamp_present(v);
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

int vram_frame_config_load(vram_frame_config *cfg, const char *path,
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
        if (vram_frame_config_parse_line(cfg, line, n) != 0 &&
            rejected != NULL) {
            (*rejected)++;
        }
    }

    fclose(f);
    return 0;
}
