#ifndef PS5_PROBE_GPU_H
#define PS5_PROBE_GPU_H

/*
 * Host-testable GPU helpers shared by the GPU payloads (gpu-smoke, gpu-soak,
 * vram-pattern). Three concerns live here, all pinned by tests/host without a
 * console:
 *
 *   - the AGC entry points: resolving sceAgcInit, sceAgcDriverSubmitDcb and
 *     sceAgcSuspendPoint by name, and the one submission round — submit, then
 *     suspend, then fence — that every payload must follow;
 *   - the allocation ladder: the descending sequence of sizes a payload tries
 *     when sceKernelAllocateMainDirectMemory refuses the requested size;
 *   - the busy marker: a flat file a payload writes before its first AGC call
 *     and clears only after a clean teardown, so a run that hangs leaves a
 *     signal for the next run to refuse on.
 *
 * Deliberately free of any console header so tests/host compiles this file
 * with the host compiler; it uses only the C library, dlsym and the shared
 * probe logger. The platform-specific pieces (the init watchdog and the AGC
 * teardown) live in gpu-lifecycle.{h,c}.
 */

#include <stddef.h>
#include <stdint.h>

/* ---- AGC entry points and one submission round ------------------------- */

/*
 * 16-byte submission descriptor, byte-compatible with the reference:
 * BrinooTk/castation tooling/probes/gpu_submit.cpp:20-21 and gpu_repeat.cpp
 *   struct Submission { void *words; uint32_t count; uint8_t flag; uint8_t pad[3]; };
 */
typedef struct {
    void *words;    /* pointer to the command buffer, in uint32_t words */
    uint32_t count; /* number of words */
    uint8_t flag;
    uint8_t pad[3];
} gpu_submission;

typedef int (*gpu_init_fn)(void *state, uint32_t size);
typedef int (*gpu_submit_fn)(gpu_submission *desc);
typedef int (*gpu_suspend_fn)(void); /* sceAgcSuspendPoint */

/*
 * The AGC entry points a GPU payload needs. Resolve them once, after dlopen
 * and before sceAgcInit, with gpu_resolve_entry_points().
 */
typedef struct {
    gpu_init_fn init;
    gpu_submit_fn submit;
    gpu_suspend_fn suspend; /* NULL when the module has no suspend point */
} gpu_entry_points;

/*
 * Resolve sceAgcInit (from `agc`), sceAgcDriverSubmitDcb (from `driver`) and
 * sceAgcSuspendPoint (from `agc`) by name, recording
 * "dlsym=<name> result=ok|missing" for each. Never calls any of them.
 *
 * Returns 0 when init and submit resolved. A missing suspend point is not a
 * hard error here — a single submission still executes — but a run of more
 * than one cannot: the caller must consult gpu_skip_reason() and report SKIP.
 * Returns -1 when init or submit is missing (a genuine FAIL).
 */
int gpu_resolve_entry_points(void *agc, void *driver, gpu_entry_points *out);

/*
 * The exact reason a GPU payload must print as
 * "RESULT: SKIP sceAgcSuspendPoint unavailable" when the symbol did not
 * resolve, or NULL when the entry points are complete. Without the suspend
 * point only the first submission in a process executes, so the rest of any
 * repeated test is meaningless.
 */
const char *gpu_skip_reason(const gpu_entry_points *ep);

/*
 * Submit `desc` and, if the submit was accepted, call sceAgcSuspendPoint
 * immediately afterwards — before any fence poll. This is the order the
 * reference implementation uses (gpu_repeat.cpp:145-153) and the reason more
 * than one submission executes at all. A non-zero suspend rc is recorded by
 * the caller but is not fatal: work may still be in flight, so the fence (not
 * the suspend rc) decides completion.
 *
 * Returns the submit rc, 0 on success. *suspend_rc receives the suspend point's
 * rc (0 when the submit failed and the suspend point was not called). When the
 * entry points are incomplete (no submit or no suspend) nothing is called and
 * -1 is returned; gpu_skip_reason() says why.
 */
int gpu_submit_then_suspend(const gpu_entry_points *ep, gpu_submission *desc,
                            int *suspend_rc);

/* Completion check for one submission round: non-zero when the fence landed. */
typedef int (*gpu_fence_fn)(void *ctx);

typedef enum {
    GPU_ROUND_FENCED = 0,  /* submit, suspend and the fence all ran */
    GPU_ROUND_SUBMIT_ERROR, /* submit refused; suspend and fence were not called */
    GPU_ROUND_NO_SUSPEND,   /* no suspend point: nothing was called at all */
    GPU_ROUND_TIMEOUT       /* submit and suspend ran; the fence did not land */
} gpu_round_status;

/*
 * One full submission round in the required order: submit, suspend, fence.
 *
 * `fence` may be NULL when the caller fences on a later submission instead
 * (vram-pattern polls the last marker once, after every batch); the round is
 * then GPU_ROUND_FENCED once the suspend point returns. `submit_rc` and
 * `suspend_rc` may be NULL; otherwise they receive the two call results, with
 * `submit_rc` 0 and `suspend_rc` 0 when the round was refused for a missing
 * suspend point (nothing was called).
 *
 * This is the whole contract the host test pins: submit comes first, suspend
 * immediately after it, and the fence only after the suspend point returned.
 */
gpu_round_status gpu_submit_round(const gpu_entry_points *ep,
                                  gpu_submission *desc,
                                  gpu_fence_fn fence, void *fence_ctx,
                                  int *submit_rc, int *suspend_rc);

/* ---- allocation ladder and busy marker -------------------------------- */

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
 * files. It is deliberately a plain, human-readable key=value file an operator
 * can fetch over FTP and read:
 *
 *   probe=<payload name> version=<payload version>
 *   written=<UTC timestamp, YYYY-MM-DDTHH:MM:SSZ>
 *   boot_mono=<CLOCK_MONOTONIC seconds when the marker was written>
 *   state=wedged
 *
 * Unknown lines are ignored; boot_mono is the only field read back.
 *
 * CLOCK_MONOTONIC resets at boot, so a marker whose stored boot_mono is more
 * than GPU_MARKER_BOOT_TOLERANCE_S ahead of the current monotonic clock cannot
 * have been written in this boot: it is stale, from an earlier boot. The
 * tolerance absorbs two things that can make a same-boot reading look a little
 * old: the clock's granularity (a coarse CLOCK_MONOTONIC may advance in ticks
 * rather than seconds) and the marker being written while the payload starts.
 * NTP cannot move CLOCK_MONOTONIC, so a wall-clock step is not a factor.
 *
 * gpu_marker_check() is the read path a payload uses. It returns WEDGED for a
 * same-boot marker (refuse), and STALE for an earlier-boot marker after
 * recording "gpu-busy=stale stored_mono=<n> current_mono=<n> action=cleared"
 * and removing it. A marker that exists but has no parseable boot_mono (an old
 * format, a truncated write or hand-edited file) is treated as WEDGED: it
 * cannot prove a reboot, and clearing it could defeat the same-boot refusal.
 * An absent or empty file is ABSENT, matching the old contract.
 *
 * gpu_marker_write() creates (or truncates) the marker before the first AGC
 * call. gpu_marker_clear() removes it after a clean teardown; it returns 0 when
 * the marker is gone afterwards (an already-absent marker is success).
 *
 * gpu_marker_present() is the pre-boot-identity convenience wrapper: it returns
 * 1 only when gpu_marker_check() says WEDGED, so callers that only need the
 * boolean still get the stale-marker handling.
 *
 * gpu_marker_set_path() overrides the path for the host test suite only; a
 * payload uses the fixed /data path. Call before any marker function; the path
 * string must remain valid for the duration of the process.
 */
#ifndef GPU_MARKER_BOOT_TOLERANCE_S
#define GPU_MARKER_BOOT_TOLERANCE_S 5
#endif

typedef enum {
    GPU_MARKER_ABSENT = 0, /* no marker, or an empty one */
    GPU_MARKER_WEDGED = 1, /* same-boot marker: refuse and tell the operator */
    GPU_MARKER_STALE = 2   /* earlier-boot marker: recorded, cleared, continue */
} gpu_marker_state;

/* Pure boot-identity decision; exposed so the host tests can pin the boundary
 * exactly. True when `current_mono_s` is below `stored_mono_s` by more than the
 * tolerance, i.e. the stored value is from an earlier boot. */
int gpu_marker_is_stale(long long stored_mono_s, long long current_mono_s);

void gpu_marker_set_path(const char *path);
const char *gpu_marker_path(void);
gpu_marker_state gpu_marker_check(void);
int gpu_marker_present(void);
int gpu_marker_write(void);
int gpu_marker_clear(void);

#endif /* PS5_PROBE_GPU_H */
