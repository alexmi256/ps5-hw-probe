#ifndef PS5_PROBE_VRAM_PATTERN_SOAK_H
#define PS5_PROBE_VRAM_PATTERN_SOAK_H

/*
 * Scheduling for vram-pattern's soak mode.
 *
 * Kept free of any payload or console dependency so tests/host can compile it
 * directly; it uses only the C library. The decisions that matter for a
 * multi-hour run live here: when the run ends, when a full-region verify is
 * due, and when a tick record is due. The payload supplies the clock and does
 * the GPU work through callbacks of its own, so this module is testable without
 * a console.
 *
 * `seconds == 0` is the single-pass mode: exactly `dispatches` submissions, with
 * the same verify_every rule (and therefore a final verify). With `seconds > 0`
 * the run continues until the monotonic deadline passes, always making at least
 * one submission.
 */

#include <stddef.h>
#include <stdint.h>

typedef struct {
    unsigned seconds;      /* run duration, s; 0 = single pass */
    unsigned regions;      /* separate regions dispatched per round, 1..16 */
    unsigned dispatches;   /* rounds in a single pass (seconds == 0) */
    unsigned tick_s;       /* seconds between tick records */
    unsigned verify_every; /* verify the full region every N dispatches */
} vram_soak_config;

typedef struct {
    uint64_t start_us;        /* monotonic start of the run */
    uint64_t deadline_us;     /* monotonic deadline; UINT64_MAX for single pass */
    uint64_t tick_interval_us;
    uint64_t next_tick_us;
    uint64_t dispatches;      /* submissions completed */
    uint64_t bytes;           /* bytes dispatched */
    uint64_t verified_bytes;  /* bytes read back and verified */
    uint64_t mismatches;      /* mismatched words seen by the verifier */
} vram_soak_state;

/* Reset `state` for a run starting at `start_us`. */
void vram_soak_init(vram_soak_state *state, const vram_soak_config *cfg,
                    uint64_t start_us);

/* Account for one completed submission and, when the verifier ran, its result. */
void vram_soak_note_dispatch(vram_soak_state *state, uint64_t bytes);
void vram_soak_note_verify(vram_soak_state *state, uint64_t bytes,
                           uint64_t mismatches);

/*
 * True once the run has made all the submissions it should. A single pass ends
 * after cfg->dispatches * regions submissions (one submission per region per
 * round, so a pass covers every region); a timed run ends when now_us has
 * reached the deadline. `now_us` is ignored in single-pass mode.
 */
int vram_soak_done(const vram_soak_state *state, const vram_soak_config *cfg,
                   uint64_t now_us);

/*
 * True when the just-completed submission must be followed by a full-region
 * verify: every cfg->verify_every-th submission, and always the last one
 * (`done`). A non-positive verify_every is treated as 1.
 */
int vram_soak_verify_due(const vram_soak_state *state,
                         const vram_soak_config *cfg, int done);

/*
 * If a tick is due at `now_us`, store its scheduled elapsed time in
 * *elapsed_us and advance the schedule. Returns 1 when a tick was emitted, 0
 * otherwise. Call repeatedly to catch up after a long verify; the elapsed time
 * is the scheduled one, not the (late) clock reading, so a run reports ticks at
 * 60, 120, 180 ... even when a verify overran an interval.
 */
int vram_soak_tick_due(vram_soak_state *state, uint64_t now_us,
                       uint64_t *elapsed_us);

/* Whole MiB/s over the run so far. Returns 0 below one second. */
unsigned long vram_soak_throughput_mib_s(const vram_soak_state *state,
                                         uint64_t now_us);

#endif /* PS5_PROBE_VRAM_PATTERN_SOAK_H */
