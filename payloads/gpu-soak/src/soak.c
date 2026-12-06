/*
 * Iteration/verification scheduling for gpu-soak. See soak.h for the contract.
 *
 * Kept free of any payload or console dependency so tests/host can compile it
 * directly; it uses only the C library.
 */
#define _POSIX_C_SOURCE 200809L

#include "soak.h"

#include <string.h>
#include <time.h>

#define TICK_INTERVAL_US 1000000ULL

static uint64_t monotonic_us(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL +
           (uint64_t)ts.tv_nsec / 1000ULL;
}

uint64_t gpu_soak_marker_value(uint64_t seed, uint64_t iter)
{
    uint64_t x = seed + UINT64_C(0x9E3779B97F4A7C15) * iter;

    x ^= x >> 30;
    x *= UINT64_C(0xBF58476D1CE4E5B9);
    x ^= x >> 27;
    x *= UINT64_C(0x94D049BB133111EB);
    x ^= x >> 31;
    return x;
}

int gpu_soak_run(const gpu_soak_opts *opts, uint64_t seed,
                 gpu_soak_submit_fn submit, void *submit_ctx,
                 gpu_soak_verify_fn verify, void *verify_ctx,
                 gpu_soak_tick_fn tick, void *tick_ctx,
                 gpu_soak_timeout_fn on_timeout, void *timeout_ctx,
                 gpu_soak_result *result)
{
    uint64_t start_us;
    uint64_t deadline_us;
    uint64_t next_tick_us;
    uint64_t last_fenced = 0; /* 1-based number of the last fenced iteration */
    unsigned every;
    unsigned max_timeouts;
    uint64_t iter = 0;

    if (result == NULL || opts == NULL || submit == NULL) {
        return -1;
    }
    if (opts->iterations == 0 && opts->seconds == 0) {
        return -1;
    }

    memset(result, 0, sizeof *result);

    /* The config clamps these to >= 1; the fallback keeps the loop well-defined
     * if the struct is ever filled by hand (as the host test does). */
    every = opts->verify_every != 0 ? opts->verify_every : 1u;
    max_timeouts = opts->max_timeouts != 0 ? opts->max_timeouts : 1u;
    deadline_us = opts->iterations == 0
                      ? (uint64_t)opts->seconds * 1000000ULL
                      : 0; /* unused when iteration-bounded */

    start_us = monotonic_us();
    next_tick_us = start_us + TICK_INTERVAL_US;

    for (;;) {
        uint64_t now = monotonic_us();

        /* Per-second progress ticks. Fired before the termination checks so a
         * run that ends exactly on a second boundary still records that second,
         * and a slow iteration (a long fence timeout) can fire more than one. */
        if (tick != NULL) {
            while (now >= next_tick_us) {
                tick(tick_ctx, (now - start_us) / 1000000ULL,
                     result->submits, result->timeouts, result->max_fence_us);
                next_tick_us += TICK_INTERVAL_US;
            }
        }

        if (opts->iterations != 0) {
            if (iter >= opts->iterations) {
                break;
            }
        } else if (now - start_us >= deadline_us) {
            break;
        }
        /* Stop entirely after this many timeouts: a GPU that times out over
         * and over is the fault being hunted, and hammering it further is
         * pointless. A single timeout is only a stall, so it does not stop the
         * loop by itself. */
        if (result->timeouts >= max_timeouts) {
            break;
        }

        {
            uint64_t n = iter + 1; /* 1-based iteration number */
            uint64_t value = gpu_soak_marker_value(seed, iter);
            gpu_soak_fence fence;

            if (submit(submit_ctx, iter, value, &fence) != 0) {
                result->submit_errors++;
            } else if (fence.fenced) {
                result->fenced++;
                result->fence_sum_us += fence.elapsed_us;
                if (fence.elapsed_us > result->max_fence_us) {
                    result->max_fence_us = fence.elapsed_us;
                }
                last_fenced = n;
                /* Verify every verify_every iterations, but only a write that
                 * actually fenced can be read back meaningfully. */
                if (verify != NULL && (n % every) == 0) {
                    result->verifies++;
                    if (verify(verify_ctx, n, value) != 0) {
                        result->verify_errors++;
                    }
                }
            } else {
                result->timeouts++;
                if (on_timeout != NULL) {
                    on_timeout(timeout_ctx, n, fence.elapsed_us);
                }
            }
            result->submits++;
        }

        iter++;
    }

    result->elapsed_us = monotonic_us() - start_us;

    /* Always verify the final fenced iteration, even when it was not a
     * verify_every multiple; an iteration that already was a multiple is not
     * verified twice. */
    if (verify != NULL && last_fenced != 0 && (last_fenced % every) != 0) {
        result->verifies++;
        if (verify(verify_ctx, last_fenced,
                   gpu_soak_marker_value(seed, last_fenced - 1)) != 0) {
            result->verify_errors++;
        }
    }

    return 0;
}
