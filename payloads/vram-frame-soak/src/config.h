#ifndef PS5_PROBE_VRAM_FRAME_SOAK_CONFIG_H
#define PS5_PROBE_VRAM_FRAME_SOAK_CONFIG_H

/*
 * Configuration for the vram-frame-soak payload.
 *
 * The loader passes no argv, so the payload reads a small key=value file at
 * /data/ps5-hw-probe/vram-frame-soak.conf. This module parses that file. It is
 * a separate translation unit (and free of any platform header) so the host
 * test suite can exercise it without a payload runtime.
 *
 * Parsing follows vram-pattern's contract: blank lines and comments are
 * ignored, whitespace around keys and values is tolerated, a missing file means
 * the defaults stand, and an out-of-range value is clamped rather than trusted.
 * A malformed line is dropped and counted.
 *
 * `seconds` and `frames` together bound the run. A non-zero `frames` is a
 * frame-count limit, and a non-zero `seconds` is a wall-clock limit; the run
 * stops at whichever comes first. `frames=0` means no frame-count limit, and
 * `seconds=0` means no time limit. Both zero is deliberately *not* unbounded:
 * it is one frame, the same way vram-pattern's `seconds=0, dispatches=1` is one
 * pass. The default is a bounded 60 s run.
 *
 * Issue #50 adds `kernel=fill|burn` (the light shader or the dependent burn
 * loop), `burn_iters` (the loop count), `queue_depth=1..4` (back-to-back
 * dispatches per frame, each with its own fence) and `present=0|1`
 * (VideoOut/flip/vblank, or dispatch only). Selecting `burn` when its binary
 * was not assembled is a run-time SKIP, never a fallback to fill.
 *
 * Issue #53 adds `log_every` (default 1): every Nth frame writes its
 * per-iteration records, and the final frame always does, so a multi-hour run
 * can trade per-frame detail for a readable log without losing its tail.
 */

#include <stddef.h>
#include <stdint.h>

#include "../../../common/probe.h"

/* Clamp bounds. A value outside these is pulled back to the boundary. */
#define VRAM_FRAME_CONFIG_SIZE_MIB_MIN 1u
#define VRAM_FRAME_CONFIG_SIZE_MIB_MAX 32u
#define VRAM_FRAME_CONFIG_SECONDS_MIN 0u
#define VRAM_FRAME_CONFIG_SECONDS_MAX 86400u
#define VRAM_FRAME_CONFIG_TICK_S_MIN 1u
#define VRAM_FRAME_CONFIG_TICK_S_MAX 86400u
#define VRAM_FRAME_CONFIG_VERIFY_EVERY_MIN 1u
#define VRAM_FRAME_CONFIG_VERIFY_EVERY_MAX 1024u
#define VRAM_FRAME_CONFIG_FLIP_TIMEOUT_S_MIN 1u
#define VRAM_FRAME_CONFIG_FLIP_TIMEOUT_S_MAX 3600u
#define VRAM_FRAME_CONFIG_FENCE_TIMEOUT_MS_MIN 1u
#define VRAM_FRAME_CONFIG_FENCE_TIMEOUT_MS_MAX 60000u
#define VRAM_FRAME_CONFIG_INIT_TIMEOUT_MS_MIN 1u
#define VRAM_FRAME_CONFIG_INIT_TIMEOUT_MS_MAX 60000u
#define VRAM_FRAME_CONFIG_TEARDOWN_CALL_MIN 0u
#define VRAM_FRAME_CONFIG_TEARDOWN_CALL_MAX 1u
#define VRAM_FRAME_CONFIG_BURN_ITERS_MIN 1u
#define VRAM_FRAME_CONFIG_BURN_ITERS_MAX 1000000u
#define VRAM_FRAME_CONFIG_QUEUE_DEPTH_MIN 1u
#define VRAM_FRAME_CONFIG_QUEUE_DEPTH_MAX 4u
#define VRAM_FRAME_CONFIG_PRESENT_MIN 0u
#define VRAM_FRAME_CONFIG_PRESENT_MAX 1u
#define VRAM_FRAME_CONFIG_LOG_EVERY_MIN 1u
#define VRAM_FRAME_CONFIG_LOG_EVERY_MAX 1000000u

/* Defaults, applied when the file is absent or a key is missing. The default
 * run is bounded: 60 s, 4 MiB, one dispatch and one flip per frame. */
#define VRAM_FRAME_CONFIG_DEFAULT_SECONDS 60u
#define VRAM_FRAME_CONFIG_DEFAULT_TICK_S 60u
#define VRAM_FRAME_CONFIG_DEFAULT_FRAMES 0ull
#define VRAM_FRAME_CONFIG_DEFAULT_VERIFY_EVERY 1u
#define VRAM_FRAME_CONFIG_DEFAULT_SIZE_MIB 4u
#define VRAM_FRAME_CONFIG_DEFAULT_FLIP_TIMEOUT_S 5u
#define VRAM_FRAME_CONFIG_DEFAULT_SEED 24242ull
#define VRAM_FRAME_CONFIG_DEFAULT_FENCE_TIMEOUT_MS 5000u
#define VRAM_FRAME_CONFIG_DEFAULT_INIT_TIMEOUT_MS 5000u
#define VRAM_FRAME_CONFIG_DEFAULT_TEARDOWN_CALL 0u
#define VRAM_FRAME_CONFIG_DEFAULT_BURN_ITERS 1000u
#define VRAM_FRAME_CONFIG_DEFAULT_QUEUE_DEPTH 1u
#define VRAM_FRAME_CONFIG_DEFAULT_PRESENT 1u
#define VRAM_FRAME_CONFIG_DEFAULT_LOG_EVERY 1u

/*
 * The work the shader does per thread. `fill` is the proven vram-pattern
 * compute shader: one word written per thread, then exit. `burn` is the
 * issue #50 kernel: a dependent integer and FP loop with LDS and a strided
 * global read/write walk, so dispatch load scales with `burn_iters` rather
 * than only with grid size. Both end with the same `seed + index` surface, so
 * the verifier is unchanged.
 */
typedef enum {
    VRAM_KERNEL_FILL = 0,
    VRAM_KERNEL_BURN = 1
} vram_kernel;

/* "fill" or "burn"; never NULL for a valid enum value. */
const char *vram_kernel_name(vram_kernel kernel);

/*
 * Decide whether the requested kernel was actually built. `fill_bytes` and
 * `burn_bytes` are the sizes of the embedded shader binaries. Returns 0 and
 * stores the kernel in *out when it is available; returns -1 when the selected
 * kernel is absent. The caller must report `RESULT: SKIP kernel unavailable`
 * rather than silently running the other kernel: a fill run labelled burn
 * would answer a different question than the one asked.
 */
int vram_kernel_select(vram_kernel requested, size_t fill_bytes,
                       size_t burn_bytes, vram_kernel *out);

/*
 * log_mode defaults to append, preserving the #31 decision; the frame-soak
 * profiles and tools/vram-frame-burn-in.sh choose truncate so each run starts
 * from a clean file. Truncation happens once at open and keeps the runner's
 * trailing run= marker, so the file still identifies its own run.
 */
#define VRAM_FRAME_CONFIG_DEFAULT_LOG_MODE PROBE_LOG_MODE_APPEND

typedef struct {
    uint64_t requested_size_mib; /* size_mib as written, before clamping */
    size_t size_mib;             /* effective allocation request, MiB */
    unsigned seconds;            /* run duration, s; 0 = no time limit */
    unsigned tick_s;             /* seconds between tick records */
    uint64_t frames;             /* frame limit; 0 = no frame-count limit */
    unsigned verify_every;       /* verify the full region every N frames */
    unsigned flip_timeout_s;     /* bound on one flip + vblank wait, s */
    uint64_t seed;               /* PRNG seed for the GPU pattern */
    unsigned fence_timeout_ms;   /* completion-marker poll deadline, ms */
    unsigned init_timeout_ms;    /* AGC init/VideoOut watchdog deadline, ms */
    unsigned teardown_call;      /* 1 = actually call the AGC teardown symbols */
    vram_kernel kernel;          /* fill (default) or burn */
    unsigned burn_iters;         /* burn loop iterations per thread */
    unsigned queue_depth;        /* dispatches submitted back-to-back per frame */
    unsigned present;            /* 1 = flip and wait for vblank; 0 = dispatch only */
    unsigned log_every;          /* write every Nth frame's per-iteration records */
    probe_log_mode log_mode;     /* append (default) or truncate at open */
} vram_frame_config;

/* Reset `cfg` to the defaults. */
void vram_frame_config_init(vram_frame_config *cfg);

/*
 * Parse one line (without any trailing newline). Returns:
 *
 *   0  the line was applied, or was intentionally ignored (blank, comment,
 *      unknown key, or a line without '=').
 *  -1  a recognised key carried a value that is not an unsigned integer; the
 *      field is left unchanged.
 *
 * size_mib is kept as requested_size_mib and clamped to
 * [VRAM_FRAME_CONFIG_SIZE_MIB_MIN, VRAM_FRAME_CONFIG_SIZE_MIB_MAX]; seconds to
 * [VRAM_FRAME_CONFIG_SECONDS_MIN, VRAM_FRAME_CONFIG_SECONDS_MAX] (0 means no
 * time limit); tick_s to [VRAM_FRAME_CONFIG_TICK_S_MIN,
 * VRAM_FRAME_CONFIG_TICK_S_MAX]; frames accepts any uint64_t (0 means no
 * frame-count limit); verify_every to [VRAM_FRAME_CONFIG_VERIFY_EVERY_MIN,
 * VRAM_FRAME_CONFIG_VERIFY_EVERY_MAX]; flip_timeout_s to
 * [VRAM_FRAME_CONFIG_FLIP_TIMEOUT_S_MIN,
 * VRAM_FRAME_CONFIG_FLIP_TIMEOUT_S_MAX]; fence_timeout_ms to
 * [VRAM_FRAME_CONFIG_FENCE_TIMEOUT_MS_MIN,
 * VRAM_FRAME_CONFIG_FENCE_TIMEOUT_MS_MAX]; init_timeout_ms to
 * [VRAM_FRAME_CONFIG_INIT_TIMEOUT_MS_MIN,
 * VRAM_FRAME_CONFIG_INIT_TIMEOUT_MS_MAX]; teardown_call to
 * [VRAM_FRAME_CONFIG_TEARDOWN_CALL_MIN,
 * VRAM_FRAME_CONFIG_TEARDOWN_CALL_MAX]; kernel accepts only fill|burn;
 * burn_iters to [VRAM_FRAME_CONFIG_BURN_ITERS_MIN,
 * VRAM_FRAME_CONFIG_BURN_ITERS_MAX]; queue_depth to
 * [VRAM_FRAME_CONFIG_QUEUE_DEPTH_MIN, VRAM_FRAME_CONFIG_QUEUE_DEPTH_MAX] and
 * present to [VRAM_FRAME_CONFIG_PRESENT_MIN,
 * VRAM_FRAME_CONFIG_PRESENT_MAX]; log_every to
 * [VRAM_FRAME_CONFIG_LOG_EVERY_MIN, VRAM_FRAME_CONFIG_LOG_EVERY_MAX];
 * log_mode accepts only append|truncate; the seed accepts any uint64_t.
 */
int vram_frame_config_parse_line(vram_frame_config *cfg, const char *line,
                                 size_t len);

/*
 * Load and apply `path` on top of an already-initialised `cfg`. Returns 0 on
 * success or when the file does not exist (defaults stand), -1 when the file
 * exists but cannot be read. A malformed line is skipped and, when `rejected`
 * is non-NULL, counted there so the caller can report it.
 */
int vram_frame_config_load(vram_frame_config *cfg, const char *path,
                           size_t *rejected);

#endif /* PS5_PROBE_VRAM_FRAME_SOAK_CONFIG_H */
