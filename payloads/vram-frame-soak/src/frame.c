/*
 * Frame-loop scheduling and summary arithmetic for vram-frame-soak. See
 * frame.h for the contract.
 *
 * Kept free of any payload or console dependency so tests/host can compile it
 * directly; it uses only the C library.
 */
#include "frame.h"

void vram_frame_init(vram_frame_state *state, const vram_frame_schedule *cfg,
                     uint64_t start_us)
{
    const uint64_t tick_s = cfg->tick_s != 0 ? cfg->tick_s : 1u;

    state->start_us = start_us;
    state->deadline_us = cfg->seconds != 0
                             ? start_us + (uint64_t)cfg->seconds * 1000000ULL
                             : UINT64_MAX;
    state->frame_limit = cfg->frames != 0 ? cfg->frames : UINT64_MAX;
    state->tick_interval_us = tick_s * 1000000ULL;
    state->next_tick_us = start_us + state->tick_interval_us;
    state->frames = 0;
    state->bytes = 0;
    state->verified_bytes = 0;
    state->mismatches = 0;
}

void vram_frame_note_frame(vram_frame_state *state, uint64_t bytes)
{
    state->frames++;
    state->bytes += bytes;
}

void vram_frame_note_verify(vram_frame_state *state, uint64_t bytes,
                            uint64_t mismatches)
{
    state->verified_bytes += bytes;
    state->mismatches += mismatches;
}

int vram_frame_done(const vram_frame_state *state,
                    const vram_frame_schedule *cfg, uint64_t now_us)
{
    if (cfg->frames != 0 && state->frames >= cfg->frames) {
        return 1;
    }
    if (cfg->seconds != 0) {
        /* Always make at least one frame, even if a caller checks the clock
         * before the first dispatch. */
        return state->frames != 0 && now_us >= state->deadline_us;
    }
    if (cfg->frames == 0) {
        /* Neither limit: one frame, never an unbounded loop. */
        return state->frames >= 1;
    }
    return 0;
}

int vram_frame_verify_due(const vram_frame_state *state,
                          const vram_frame_schedule *cfg, int done)
{
    const uint64_t every = cfg->verify_every != 0 ? cfg->verify_every : 1u;

    if (done) {
        return 1;
    }
    return state->frames != 0 && (state->frames % every) == 0;
}

int vram_frame_tick_due(vram_frame_state *state, uint64_t now_us,
                        uint64_t *elapsed_us)
{
    if (state->tick_interval_us == 0 || now_us < state->next_tick_us) {
        return 0;
    }

    if (elapsed_us != NULL) {
        *elapsed_us = state->next_tick_us - state->start_us;
    }
    state->next_tick_us += state->tick_interval_us;
    return 1;
}

unsigned long vram_frame_fps(const vram_frame_state *state, uint64_t now_us)
{
    const uint64_t elapsed_us =
        now_us > state->start_us ? now_us - state->start_us : 0;
    const uint64_t seconds = elapsed_us / 1000000ULL;

    if (seconds == 0) {
        return 0ul;
    }
    return (unsigned long)(state->frames / seconds);
}
