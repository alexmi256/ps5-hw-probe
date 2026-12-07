#ifndef PS5_PROBE_GPU_SOAK_CONFIG_H
#define PS5_PROBE_GPU_SOAK_CONFIG_H

/*
 * Configuration for the gpu-soak payload.
 *
 * The loader passes no argv, so the payload reads a small key=value file at
 * /data/ps5-hw-probe/gpu-soak.conf. This module parses that file. It is a
 * separate translation unit (and free of any platform header) so the host test
 * suite can exercise it without a payload runtime.
 *
 * Parsing is deliberately defensive, exactly like ram-pattern's and
 * gpu-smoke's: blank lines and comments are ignored, whitespace around keys and
 * values is tolerated, a missing file means the defaults stand, and an
 * out-of-range value is clamped rather than trusted. A malformed line is
 * dropped and counted.
 */

#include <stddef.h>
#include <stdint.h>

/* Clamp bounds. A value outside these is pulled back to the boundary. */
#define GPU_SOAK_CONFIG_SECONDS_MIN 1u
#define GPU_SOAK_CONFIG_SECONDS_MAX 3600u
#define GPU_SOAK_CONFIG_ITERATIONS_MAX 1000000u
#define GPU_SOAK_CONFIG_FENCE_TIMEOUT_MS_MIN 1u
#define GPU_SOAK_CONFIG_FENCE_TIMEOUT_MS_MAX 60000u
#define GPU_SOAK_CONFIG_VERIFY_EVERY_MIN 1u
#define GPU_SOAK_CONFIG_VERIFY_EVERY_MAX 1000000u
#define GPU_SOAK_CONFIG_MAX_TIMEOUTS_MIN 1u
#define GPU_SOAK_CONFIG_MAX_TIMEOUTS_MAX 1000u
#define GPU_SOAK_CONFIG_INIT_TIMEOUT_MS_MIN 1u
#define GPU_SOAK_CONFIG_INIT_TIMEOUT_MS_MAX 60000u
#define GPU_SOAK_CONFIG_TEARDOWN_CALL_MIN 0u
#define GPU_SOAK_CONFIG_TEARDOWN_CALL_MAX 1u

/* Defaults, applied when the file is absent or a key is missing. */
#define GPU_SOAK_CONFIG_DEFAULT_SECONDS 30u
#define GPU_SOAK_CONFIG_DEFAULT_ITERATIONS 0u /* 0 = time-bounded by seconds */
#define GPU_SOAK_CONFIG_DEFAULT_SEED 24242ull
#define GPU_SOAK_CONFIG_DEFAULT_FENCE_TIMEOUT_MS 2000u
#define GPU_SOAK_CONFIG_DEFAULT_VERIFY_EVERY 100u
#define GPU_SOAK_CONFIG_DEFAULT_MAX_TIMEOUTS 3u
#define GPU_SOAK_CONFIG_DEFAULT_INIT_TIMEOUT_MS 5000u
#define GPU_SOAK_CONFIG_DEFAULT_TEARDOWN_CALL 0u

typedef struct {
    unsigned seconds;      /* time-bounded duration, s */
    uint64_t iterations;   /* iteration-bounded count; 0 means time-bounded */
    uint64_t seed;         /* seed for the marker value */
    unsigned fence_timeout_ms; /* per-iteration fence poll deadline, ms */
    unsigned verify_every; /* verify the readback every N iterations */
    unsigned max_timeouts; /* stop entirely after this many fence timeouts */
    unsigned init_timeout_ms; /* AGC init watchdog deadline, ms */
    unsigned teardown_call; /* 1 = actually call the AGC teardown symbols */
} gpu_soak_config;

/* Reset `cfg` to the defaults. */
void gpu_soak_config_init(gpu_soak_config *cfg);

/*
 * Parse one line (without any trailing newline). Returns:
 *
 *   0  the line was applied, or was intentionally ignored (blank, comment,
 *      unknown key, or a line without '=').
 *  -1  a recognised key carried a value that is not an unsigned integer; the
 *      field is left unchanged.
 *
 * seconds is clamped to [GPU_SOAK_CONFIG_SECONDS_MIN,
 * GPU_SOAK_CONFIG_SECONDS_MAX]; iterations is clamped to
 * [0, GPU_SOAK_CONFIG_ITERATIONS_MAX] (0 is legal and means time-bounded);
 * fence_timeout_ms is clamped to [GPU_SOAK_CONFIG_FENCE_TIMEOUT_MS_MIN,
 * GPU_SOAK_CONFIG_FENCE_TIMEOUT_MS_MAX]; verify_every is clamped to
 * [GPU_SOAK_CONFIG_VERIFY_EVERY_MIN, GPU_SOAK_CONFIG_VERIFY_EVERY_MAX];
 * max_timeouts is clamped to [GPU_SOAK_CONFIG_MAX_TIMEOUTS_MIN,
 * GPU_SOAK_CONFIG_MAX_TIMEOUTS_MAX]; init_timeout_ms is clamped to
 * [GPU_SOAK_CONFIG_INIT_TIMEOUT_MS_MIN, GPU_SOAK_CONFIG_INIT_TIMEOUT_MS_MAX];
 * teardown_call is clamped to [GPU_SOAK_CONFIG_TEARDOWN_CALL_MIN,
 * GPU_SOAK_CONFIG_TEARDOWN_CALL_MAX]; seed accepts any uint64_t.
 */
int gpu_soak_config_parse_line(gpu_soak_config *cfg, const char *line,
                               size_t len);

/*
 * Load and apply `path` on top of an already-initialised `cfg`. Returns 0 on
 * success or when the file does not exist (defaults stand), -1 when the file
 * exists but cannot be read. A malformed line is skipped and, when `rejected`
 * is non-NULL, counted there so the caller can report it.
 */
int gpu_soak_config_load(gpu_soak_config *cfg, const char *path,
                         size_t *rejected);

#endif /* PS5_PROBE_GPU_SOAK_CONFIG_H */
