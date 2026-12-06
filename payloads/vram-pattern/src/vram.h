#ifndef PS5_PROBE_VRAM_PATTERN_VRAM_H
#define PS5_PROBE_VRAM_PATTERN_VRAM_H

/*
 * The host-testable core of vram-pattern: marker-offset selection and the
 * verification that classifies every bad 8-byte slot as either a marker the
 * GPU failed to write or a stray write landing outside a marker.
 *
 * Deliberately free of any console header so tests/host can compile it with the
 * host compiler; it uses only common/patterns.h (also platform-free). A
 * classification that passes on the host and disagrees on the console is a
 * memory fault, not a bookkeeping bug.
 */

#include <stddef.h>
#include <stdint.h>

#include "../../../common/patterns.h"

/* Buckets for the per-region stray-write histogram. */
#define VRAM_HISTOGRAM_BUCKETS 16u

/* Cap on detail records the payload prints, whatever the real bad count is. */
#define VRAM_MAX_BAD 8u

/* One distinct 8-byte slot the GPU is told to write. */
typedef struct {
    size_t offset; /* byte offset within the allocation */
} vram_marker;

typedef struct {
    size_t offset;   /* byte offset of the bad slot */
    uint64_t expected;
    uint64_t got;
    int is_marker;   /* 1 = marker slot, 0 = stray (non-marker) slot */
} vram_bad_slot;

typedef struct {
    size_t markers_checked;              /* marker slots actually visited */
    size_t markers_ok;                   /* marker slots holding the sentinel */
    size_t markers_bad;                  /* marker slots holding anything else */
    size_t stray_writes;                 /* non-marker slots holding the wrong value */
    size_t total_bad;                    /* markers_bad + stray_writes */
    size_t histogram[VRAM_HISTOGRAM_BUCKETS]; /* stray writes per region */
    vram_bad_slot bad[VRAM_MAX_BAD];     /* first VRAM_MAX_BAD bad slots */
    size_t bad_count;                    /* how many of `bad` are filled */
} vram_verify_result;

/*
 * The 64-bit sentinel the GPU must write into marker `index`. Deterministic
 * function of the seed and the index so a run replays from its own log.
 */
uint64_t vram_sentinel(uint64_t seed, uint32_t index);

/*
 * Choose `count` distinct, evenly-spread, 8-byte-aligned slot offsets within
 * `[0, size)` and store them (ascending) in `markers` (caller provides `count`
 * entries). Marker i sits near the start of the i-th of `count` equal
 * sub-ranges, so the whole allocation is sampled and two markers are never
 * adjacent.
 *
 * Returns 0 on success, -1 if `size` is not a multiple of 8, or `count` is 0,
 * or the region cannot hold `count` distinct slots (`size < 8*count`).
 */
int vram_select_markers(size_t size, size_t count, vram_marker *markers);

/*
 * Verify every 8-byte slot of the allocation against its expected value:
 * marker slots must hold vram_sentinel(seed, i); every other slot must hold
 * pattern_word(id, base, off, seed). Fills `out` with the totals, the first
 * VRAM_MAX_BAD bad slots (marker or stray), and a stray-write histogram.
 *
 * `markers` must be sorted ascending (vram_select_markers output).
 */
void vram_verify(const void *base, size_t size, const vram_marker *markers,
                 size_t count, pattern_id id, uint64_t seed,
                 vram_verify_result *out);

#endif /* PS5_PROBE_VRAM_PATTERN_VRAM_H */
