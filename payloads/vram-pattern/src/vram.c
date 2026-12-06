/*
 * Marker selection and verification for vram-pattern. See vram.h for the
 * contract. Kept free of any payload or console dependency so tests/host can
 * compile it directly; it uses only the C library and common/patterns.c.
 */
#include "vram.h"

#include <string.h>

uint64_t vram_sentinel(uint64_t seed, uint32_t index)
{
    /* Same splitmix64 shape as common/patterns.c but seeded per (seed, index),
     * so a sentinel is essentially never equal to the CPU fill word at the
     * same slot: a no-op GPU is therefore always a marker failure. */
    uint64_t x = seed + UINT64_C(0x9E3779B97F4A7C15) * (uint64_t)(index + 1u);

    x ^= x >> 30;
    x *= UINT64_C(0xBF58476D1CE4E5B9);
    x ^= x >> 27;
    x *= UINT64_C(0x94D049BB133111EB);
    x ^= x >> 31;
    return x;
}

int vram_select_markers(size_t size, size_t count, vram_marker *markers)
{
    size_t i;
    size_t prev = 0;

    if (count == 0 || (size % 8u) != 0u || count > size / 8u) {
        return -1;
    }

    for (i = 0; i < count; i++) {
        size_t off = (size_t)(((uint64_t)size * (uint64_t)i) / (uint64_t)count);

        off &= ~(size_t)7u; /* 8-byte align */
        if (i > 0 && off <= prev) {
            return -1; /* alignment collapsed two slots together */
        }
        markers[i].offset = off;
        prev = off;
    }
    return 0;
}

void vram_verify(const void *base, size_t size, const vram_marker *markers,
                 size_t count, pattern_id id, uint64_t seed,
                 vram_verify_result *out)
{
    const unsigned char *bytes = base;
    size_t mi = 0;
    size_t next_marker = (count > 0) ? markers[0].offset : (size_t)-1;
    size_t off;

    memset(out, 0, sizeof *out);

    for (off = 0; off + sizeof(uint64_t) <= size; off += sizeof(uint64_t)) {
        uint64_t got;
        uint64_t want;
        int is_marker = 0;

        memcpy(&got, bytes + off, sizeof got);

        if (off == next_marker) {
            is_marker = 1;
            want = vram_sentinel(seed, (uint32_t)mi);
            out->markers_checked++;
            if (got == want) {
                out->markers_ok++;
            } else {
                out->markers_bad++;
            }
            mi++;
            next_marker = (mi < count) ? markers[mi].offset : (size_t)-1;
        } else {
            want = pattern_word(id, base, off, seed);
        }

        if (got != want) {
            out->total_bad++;
            if (!is_marker) {
                size_t bucket = (size_t)(((uint64_t)off *
                                          VRAM_HISTOGRAM_BUCKETS) /
                                         size);

                out->stray_writes++;
                if (bucket >= VRAM_HISTOGRAM_BUCKETS) {
                    bucket = VRAM_HISTOGRAM_BUCKETS - 1;
                }
                out->histogram[bucket]++;
            }
            if (out->bad_count < VRAM_MAX_BAD) {
                out->bad[out->bad_count].offset = off;
                out->bad[out->bad_count].expected = want;
                out->bad[out->bad_count].got = got;
                out->bad[out->bad_count].is_marker = is_marker;
                out->bad_count++;
            }
        }
    }
}
