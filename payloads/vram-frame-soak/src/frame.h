#ifndef PS5_PROBE_VRAM_FRAME_SOAK_FRAME_H
#define PS5_PROBE_VRAM_FRAME_SOAK_FRAME_H

/*
 * Frame-loop scheduling and summary arithmetic for vram-frame-soak.
 *
 * Kept free of any payload or console dependency so tests/host can compile it
 * directly; it uses only the C library. The payload supplies the clock, does
 * the compute dispatch and flip, and calls these helpers to decide when the run
 * ends, when a full-region verify is due, and what the tick and final records
 * report.
 *
 * `frames == 0` means no frame-count limit and `seconds == 0` means no time
 * limit. Both zero is deliberately one frame, never an unbounded run. When both
 * are non-zero the run stops at whichever comes first.
 */

#include <stddef.h>
#include <stdint.h>

typedef struct {
    unsigned seconds;      /* run duration, s; 0 = no time limit */
    uint64_t frames;       /* frame limit; 0 = no frame-count limit */
    unsigned tick_s;       /* seconds between tick records */
    unsigned verify_every; /* verify the full region every N frames */
} vram_frame_schedule;

typedef struct {
    uint64_t start_us;         /* monotonic start of the run */
    uint64_t deadline_us;      /* monotonic deadline; UINT64_MAX if unbounded */
    uint64_t frame_limit;      /* frame limit; UINT64_MAX if unlimited */
    uint64_t tick_interval_us;
    uint64_t next_tick_us;
    uint64_t frames;           /* frames dispatched */
    uint64_t bytes;            /* bytes dispatched */
    uint64_t verified_bytes;   /* bytes read back and verified */
    uint64_t mismatches;       /* mismatched words seen by the verifier */
} vram_frame_state;

/* Reset `state` for a run starting at `start_us`. */
void vram_frame_init(vram_frame_state *state, const vram_frame_schedule *cfg,
                     uint64_t start_us);

/* Account for one dispatched frame and, when the verifier ran, its result. */
void vram_frame_note_frame(vram_frame_state *state, uint64_t bytes);
void vram_frame_note_verify(vram_frame_state *state, uint64_t bytes,
                            uint64_t mismatches);

/*
 * True once the run has dispatched all the frames it should: the frame limit
 * was reached, the deadline passed (but at least one frame always runs), or —
 * when both limits are zero — one frame has run. `now_us` is ignored when the
 * run has no time limit.
 */
int vram_frame_done(const vram_frame_state *state,
                    const vram_frame_schedule *cfg, uint64_t now_us);

/*
 * True when the just-completed frame must be followed by a full-region verify:
 * every cfg->verify_every-th frame, and always the last one (`done`). A
 * non-positive verify_every is treated as 1.
 */
int vram_frame_verify_due(const vram_frame_state *state,
                          const vram_frame_schedule *cfg, int done);

/*
 * If a tick is due at `now_us`, store its scheduled elapsed time in
 * *elapsed_us and advance the schedule. Returns 1 when a tick was emitted, 0
 * otherwise. Call repeatedly to catch up after a long verify; the elapsed time
 * is the scheduled one, not the (late) clock reading.
 */
int vram_frame_tick_due(vram_frame_state *state, uint64_t now_us,
                        uint64_t *elapsed_us);

/* Whole frames per second over the run so far. Returns 0 below one second. */
unsigned long vram_frame_fps(const vram_frame_state *state, uint64_t now_us);

#endif /* PS5_PROBE_VRAM_FRAME_SOAK_FRAME_H */
