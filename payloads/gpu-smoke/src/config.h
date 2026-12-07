#ifndef PS5_PROBE_GPU_SMOKE_CONFIG_H
#define PS5_PROBE_GPU_SMOKE_CONFIG_H

/*
 * Configuration for the gpu-smoke payload.
 *
 * The loader passes no argv, so the payload reads a small key=value file at
 * /data/ps5-hw-probe/gpu-smoke.conf. This module parses that file. It is a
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

#include "../../../common/gpu-strategy.h"

/* Clamp bounds. A value outside these is pulled back to the boundary. */
#define GPU_CONFIG_FENCE_TIMEOUT_MS_MIN 1u
#define GPU_CONFIG_FENCE_TIMEOUT_MS_MAX 60000u
#define GPU_CONFIG_ITERATIONS_MIN 1u
#define GPU_CONFIG_ITERATIONS_MAX 1000u
#define GPU_CONFIG_INIT_TIMEOUT_MS_MIN 1u
#define GPU_CONFIG_INIT_TIMEOUT_MS_MAX 60000u
#define GPU_CONFIG_TEARDOWN_CALL_MIN 0u
#define GPU_CONFIG_TEARDOWN_CALL_MAX 1u

/*
 * submit_mode is passed to sceAgcSetSubmitMode as an int. The strategy call is
 * only selected with strategy=set_mode; the value is clamped so a config typo
 * cannot become an implementation-defined int conversion.
 */
#define GPU_CONFIG_SUBMIT_MODE_MIN 0
#define GPU_CONFIG_SUBMIT_MODE_MAX 2147483647

/* Defaults, applied when the file is absent or a key is missing. */
#define GPU_CONFIG_DEFAULT_FENCE_TIMEOUT_MS 3000u
#define GPU_CONFIG_DEFAULT_ITERATIONS 1u
#define GPU_CONFIG_DEFAULT_VALUE_SEED 24242ull
#define GPU_CONFIG_DEFAULT_SUBMIT_MODE 0
#define GPU_CONFIG_DEFAULT_INIT_TIMEOUT_MS 5000u
#define GPU_CONFIG_DEFAULT_TEARDOWN_CALL 0u

typedef struct {
    unsigned fence_timeout_ms; /* fence/marker poll deadline, ms */
    unsigned iterations;       /* submit + verify cycles */
    uint64_t value_seed;       /* seed for the marker value */
    gpu_strategy strategy;     /* inter-submission strategy, default plain */
    int submit_mode;           /* value for strategy=set_mode */
    unsigned init_timeout_ms;  /* AGC init and driver-call watchdog, ms */
    unsigned teardown_call;    /* 1 = actually call the AGC teardown symbols */
} gpu_config;

/* Reset `cfg` to the defaults. */
void gpu_config_init(gpu_config *cfg);

/*
 * Parse one line (without any trailing newline). Returns:
 *
 *   0  the line was applied, or was intentionally ignored (blank, comment,
 *      unknown key, or a line without '=').
 *  -1  a recognised key carried a value that is not an unsigned integer; the
 *      field is left unchanged.
 *
 * fence_timeout_ms is clamped to [GPU_CONFIG_FENCE_TIMEOUT_MS_MIN,
 * GPU_CONFIG_FENCE_TIMEOUT_MS_MAX]; iterations is clamped to
 * [GPU_CONFIG_ITERATIONS_MIN, GPU_CONFIG_ITERATIONS_MAX]; submit_mode is
 * clamped to [GPU_CONFIG_SUBMIT_MODE_MIN, GPU_CONFIG_SUBMIT_MODE_MAX];
 * init_timeout_ms is clamped to [GPU_CONFIG_INIT_TIMEOUT_MS_MIN,
 * GPU_CONFIG_INIT_TIMEOUT_MS_MAX]; teardown_call is clamped to
 * [GPU_CONFIG_TEARDOWN_CALL_MIN, GPU_CONFIG_TEARDOWN_CALL_MAX]; value_seed
 * accepts any uint64_t. strategy must be one of plain, wait_clear, reset,
 * set_mode or multi; an unknown name is rejected and leaves the field
 * unchanged (the default is plain, and a strategy is never silently selected).
 */
int gpu_config_parse_line(gpu_config *cfg, const char *line, size_t len);

/*
 * Load and apply `path` on top of an already-initialised `cfg`. Returns 0 on
 * success or when the file does not exist (defaults stand), -1 when the file
 * exists but cannot be read. A malformed line is skipped and, when `rejected`
 * is non-NULL, counted there so the caller can report it.
 */
int gpu_config_load(gpu_config *cfg, const char *path, size_t *rejected);

#endif /* PS5_PROBE_GPU_SMOKE_CONFIG_H */
