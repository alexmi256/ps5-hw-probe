#ifndef PS5_PROBE_GPU_SOAK_SOAK_H
#define PS5_PROBE_GPU_SOAK_SOAK_H

/*
 * Iteration/verification scheduling for the gpu-soak payload.
 *
 * The GPU test is repetition: submit a WRITE_DATA pair and wait on the fence
 * over and over, because a ring timeout (a submission that never completes) is
 * the failure the console shows in games, and it only appears after seconds to
 * minutes of continuous work. This module owns the loop's *schedule* — when to
 * submit, when to verify, when to tick, and when a run of timeouts means stop —
 * while the caller owns the hardware: main.c submits through AGC, and the host
 * test feeds scripted outcomes. Keeping the schedule free of any platform
 * header is what lets tests/host pin it without a console.
 */

#include <stddef.h>
#include <stdint.h>

/*
 * The 64-bit value the GPU writes for iteration `iter` (0-based): a
 * deterministic splitmix64 of the seed and the iteration, so a run is
 * replayable from its own log and a fresh value per iteration cannot be masked
 * by a stale cache line. Same mixing as gpu-smoke's marker_value().
 */
uint64_t gpu_soak_marker_value(uint64_t seed, uint64_t iter);

/* One iteration's fence outcome, reported back by the submit callback. */
typedef struct {
    int fenced;          /* 1 = the marker reached the value in time */
    uint64_t elapsed_us; /* fence wait duration */
} gpu_soak_fence;

/*
 * Perform one iteration: write the marker, submit, call the suspend point,
 * and wait on the fence.
 * `iter` is 0-based; `value` is gpu_soak_marker_value(seed, iter). Fill *fence
 * with the outcome. Return 0 on success; a non-zero return means the submit
 * itself failed (the iteration still counts as a submit, but produced no fence).
 */
typedef int (*gpu_soak_submit_fn)(void *ctx, uint64_t iter, uint64_t value,
                                  gpu_soak_fence *fence);

/*
 * Verify the readback for iteration `iter` (1-based). Called only every
 * verify_every iterations and always on the final fenced iteration. Return 0 on
 * a clean readback, non-zero on a mismatch.
 */
typedef int (*gpu_soak_verify_fn)(void *ctx, uint64_t iter, uint64_t value);

/* Invoked once per elapsed second with cumulative progress. */
typedef void (*gpu_soak_tick_fn)(void *ctx, uint64_t elapsed_s,
                                 uint64_t submits, uint64_t timeouts,
                                 uint64_t max_fence_us);

/* Invoked as each fence timeout occurs. `iter` is 1-based. */
typedef void (*gpu_soak_timeout_fn)(void *ctx, uint64_t iter,
                                    uint64_t elapsed_us);

typedef struct {
    unsigned seconds;      /* time-bounded duration; used when iterations == 0 */
    uint64_t iterations;   /* iteration-bounded count; 0 means time-bounded */
    unsigned verify_every; /* verify every N iterations (and the last); >= 1 */
    unsigned max_timeouts; /* stop entirely after this many fence timeouts */
} gpu_soak_opts;

typedef struct {
    uint64_t submits;       /* iterations that reached the submit step */
    uint64_t fenced;        /* iterations whose fence completed */
    uint64_t timeouts;      /* fence timeouts seen */
    uint64_t submit_errors; /* submits that returned non-zero */
    uint64_t verifies;      /* verifications scheduled */
    uint64_t verify_errors; /* verifications that failed */
    uint64_t fence_sum_us;  /* total fence wait over fenced iterations */
    uint64_t max_fence_us;  /* longest fence wait */
    uint64_t elapsed_us;    /* wall clock the loop ran */
} gpu_soak_result;

/*
 * Run the soak. Exactly one bound applies: opts->iterations when non-zero,
 * else opts->seconds (which must then be non-zero). verify_every and
 * max_timeouts must be >= 1. `submit` is required; the other callbacks may be
 * NULL. Returns 0, or -1 if the bound is unusable (both zero, or submit NULL).
 */
int gpu_soak_run(const gpu_soak_opts *opts, uint64_t seed,
                 gpu_soak_submit_fn submit, void *submit_ctx,
                 gpu_soak_verify_fn verify, void *verify_ctx,
                 gpu_soak_tick_fn tick, void *tick_ctx,
                 gpu_soak_timeout_fn on_timeout, void *timeout_ctx,
                 gpu_soak_result *result);

#endif /* PS5_PROBE_GPU_SOAK_SOAK_H */
