#ifndef PS5_PROBE_VRAM_PATTERN_CONFIG_H
#define PS5_PROBE_VRAM_PATTERN_CONFIG_H

/*
 * Configuration for the vram-pattern payload.
 *
 * The loader passes no argv, so the payload reads a small key=value file at
 * /data/ps5-hw-probe/vram-pattern.conf. This module parses that file. It is a
 * separate translation unit (and free of any platform header) so the host test
 * suite can exercise it without a payload runtime.
 *
 * Parsing is deliberately defensive, exactly like ram-pattern's: blank lines
 * and comments are ignored, whitespace around keys and values is tolerated, a
 * missing file means the defaults stand, and an out-of-range value is clamped
 * rather than trusted. A malformed line is dropped and counted.
 */

#include <stddef.h>
#include <stdint.h>

/* Clamp bounds. A value outside these is pulled back to the boundary. */
#define VRAM_CONFIG_SIZE_MIB_MIN 1u
#define VRAM_CONFIG_SIZE_MIB_MAX 512u
#define VRAM_CONFIG_MARKERS_MIN 1u
#define VRAM_CONFIG_MARKERS_MAX 16384u
#define VRAM_CONFIG_BATCH_MIN 1u
#define VRAM_CONFIG_BATCH_MAX 32u
#define VRAM_CONFIG_FENCE_TIMEOUT_MS_MIN 1u
#define VRAM_CONFIG_FENCE_TIMEOUT_MS_MAX 60000u
#define VRAM_CONFIG_INIT_TIMEOUT_MS_MIN 1u
#define VRAM_CONFIG_INIT_TIMEOUT_MS_MAX 60000u
#define VRAM_CONFIG_TEARDOWN_CALL_MIN 0u
#define VRAM_CONFIG_TEARDOWN_CALL_MAX 1u

/* Defaults, applied when the file is absent or a key is missing. */
#define VRAM_CONFIG_DEFAULT_SIZE_MIB 64u
#define VRAM_CONFIG_DEFAULT_MARKERS 2048u
#define VRAM_CONFIG_DEFAULT_BATCH 1u
#define VRAM_CONFIG_DEFAULT_SEED 24242ull
#define VRAM_CONFIG_DEFAULT_FENCE_TIMEOUT_MS 5000u
#define VRAM_CONFIG_DEFAULT_INIT_TIMEOUT_MS 5000u
#define VRAM_CONFIG_DEFAULT_TEARDOWN_CALL 0u

typedef struct {
    size_t size_mib;         /* requested allocation size, MiB */
    unsigned markers;        /* number of 8-byte GPU write slots */
    unsigned batch;          /* markers per sceAgcDriverSubmitDcb call */
    uint64_t seed;           /* PRNG seed for the CPU fill and sentinels */
    unsigned fence_timeout_ms; /* fence/marker poll deadline, ms */
    unsigned init_timeout_ms;  /* AGC init watchdog deadline, ms */
    unsigned teardown_call;  /* 1 = actually call the AGC teardown symbols */
} vram_config;

/* Reset `cfg` to the defaults. */
void vram_config_init(vram_config *cfg);

/*
 * Parse one line (without any trailing newline). Returns:
 *
 *   0  the line was applied, or was intentionally ignored (blank, comment,
 *      unknown key, or a line without '=').
 *  -1  a recognised key carried a value that is not an unsigned integer; the
 *      field is left unchanged.
 *
 * size_mib is clamped to [VRAM_CONFIG_SIZE_MIB_MIN, VRAM_CONFIG_SIZE_MIB_MAX],
 * markers to [VRAM_CONFIG_MARKERS_MIN, VRAM_CONFIG_MARKERS_MAX], batch to
 * [VRAM_CONFIG_BATCH_MIN, VRAM_CONFIG_BATCH_MAX], and
 * fence_timeout_ms to [VRAM_CONFIG_FENCE_TIMEOUT_MS_MIN,
 * VRAM_CONFIG_FENCE_TIMEOUT_MS_MAX]; init_timeout_ms is clamped to
 * [VRAM_CONFIG_INIT_TIMEOUT_MS_MIN, VRAM_CONFIG_INIT_TIMEOUT_MS_MAX];
 * teardown_call is clamped to [VRAM_CONFIG_TEARDOWN_CALL_MIN,
 * VRAM_CONFIG_TEARDOWN_CALL_MAX]; the seed accepts any uint64_t.
 */
int vram_config_parse_line(vram_config *cfg, const char *line, size_t len);

/*
 * Load and apply `path` on top of an already-initialised `cfg`. Returns 0 on
 * success or when the file does not exist (defaults stand), -1 when the file
 * exists but cannot be read. A malformed line is skipped and, when `rejected`
 * is non-NULL, counted there so the caller can report it.
 */
int vram_config_load(vram_config *cfg, const char *path, size_t *rejected);

#endif /* PS5_PROBE_VRAM_PATTERN_CONFIG_H */
