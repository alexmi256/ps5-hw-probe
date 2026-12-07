#ifndef PS5_PROBE_GPU_H
#define PS5_PROBE_GPU_H

/*
 * Host-testable GPU-safety helpers shared by the GPU payloads (vram-pattern,
 * gpu-soak). Two concerns live here, both pinned by tests/host without a
 * console:
 *
 *   - the allocation ladder: the descending sequence of sizes a payload tries
 *     when sceKernelAllocateMainDirectMemory refuses the requested size;
 *   - the busy marker: a flat file a payload writes before its first AGC call
 *     and clears only after a clean teardown, so a run that hangs leaves a
 *     signal for the next run to refuse on.
 *
 * Deliberately free of any console header so tests/host compiles this file
 * with the host compiler; it uses only the C library. The platform-specific
 * pieces (the init watchdog and the AGC teardown) live in gpu-lifecycle.{h,c}.
 */

#include <stddef.h>

/* The ladder never descends below 4 MiB. */
#define GPU_LADDER_MIN_MIB 4u

/* Longest ladder: 512 MiB -> 4 MiB is 8 steps; 16 is generous headroom. */
#define GPU_LADDER_MAX_STEPS 16u

/*
 * Fill `sizes` with the descending allocation ladder starting at
 * `requested_mib`: the requested size, then halves, floored at
 * GPU_LADDER_MIN_MIB (inclusive). Returns the number of entries written
 * (never more than `capacity`). A request at or below the floor yields a
 * single entry.
 *
 *   requested 64  ->  64 32 16 8 4
 *   requested  7  ->   7  4
 *   requested  4  ->   4
 *   requested  1  ->   1
 */
size_t gpu_ladder_plan(size_t requested_mib, size_t *sizes, size_t capacity);

/*
 * The busy marker lives at /data/ps5-hw-probe/gpu-busy, alongside the config
 * files. gpu_marker_present() returns 1 when the marker exists and is
 * non-empty — a previous run wedged and failed to clear it — and 0 otherwise.
 * gpu_marker_write() creates (or truncates) it before the first AGC call.
 * gpu_marker_clear() removes it after a clean teardown; it returns 0 when the
 * marker is gone afterwards (an already-absent marker is success).
 *
 * gpu_marker_set_path() overrides the path for the host test suite only; a
 * payload uses the fixed /data path. Call before any marker function; the path
 * string must remain valid for the duration of the process.
 */
void gpu_marker_set_path(const char *path);
const char *gpu_marker_path(void);
int gpu_marker_present(void);
int gpu_marker_write(void);
int gpu_marker_clear(void);

#endif /* PS5_PROBE_GPU_H */
