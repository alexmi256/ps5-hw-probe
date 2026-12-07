/*
 * Pattern, prefill and verification for vram-pattern's compute path. See
 * vram.h for the contract. Kept free of any payload or console dependency so
 * tests/host can compile it directly; it uses only the C library.
 */
#include "vram.h"

#include <stdio.h>
#include <string.h>

#include "../../../common/coverage.h"

uint32_t vram_fill_seed(uint64_t seed)
{
    /* splitmix64, then fold to 32 bits: the shader's user data is one dword.
     * Same mixing shape as common/patterns.c, so the two are recognisably the
     * same family without sharing state. */
    uint64_t x = seed + UINT64_C(0x9E3779B97F4A7C15);

    x = (x ^ (x >> 30)) * UINT64_C(0xBF58476D1CE4E5B9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94D049BB133111EB);
    x ^= x >> 31;
    return (uint32_t)(x >> 32);
}

uint32_t vram_dispatch_seed(uint64_t seed, uint64_t dispatch_index)
{
    return vram_fill_seed(seed) + (uint32_t)dispatch_index;
}

uint32_t vram_fill_word(uint32_t seed, size_t index)
{
    /* Word i names its own index on top of the seed. A constant fill is blind
     * to a permutation inside the region; this is not. */
    return seed + (uint32_t)index;
}

uint32_t vram_prefill_word(uint32_t seed, size_t index)
{
    return ~vram_fill_word(seed, index);
}

void vram_prefill(void *base, size_t bytes, uint32_t seed)
{
    unsigned char *p = base;
    size_t off;

    for (off = 0; off + sizeof(uint32_t) <= bytes; off += sizeof(uint32_t)) {
        uint32_t word = vram_prefill_word(seed, off / sizeof(uint32_t));

        memcpy(p + off, &word, sizeof word);
    }
}

void vram_verify_fill(const void *base, size_t bytes, uint32_t seed,
                      vram_verify_result *out)
{
    const unsigned char *p = base;
    size_t off;

    memset(out, 0, sizeof *out);

    for (off = 0; off + sizeof(uint32_t) <= bytes; off += sizeof(uint32_t)) {
        uint32_t want = vram_fill_word(seed, off / sizeof(uint32_t));
        uint32_t got;

        memcpy(&got, p + off, sizeof got);
        out->checked++;
        if (got == want) {
            continue;
        }

        out->mismatches++;
        {
            size_t bucket;

            if (bytes == 0) {
                bucket = 0;
            } else {
                bucket = (size_t)(((uint64_t)off * VRAM_HISTOGRAM_BUCKETS) /
                                  (uint64_t)bytes);
            }
            if (bucket >= VRAM_HISTOGRAM_BUCKETS) {
                bucket = VRAM_HISTOGRAM_BUCKETS - 1u;
            }
            out->histogram[bucket]++;
        }
        if (out->bad_count < VRAM_MAX_BAD) {
            out->bad[out->bad_count].offset = off;
            out->bad[out->bad_count].expected = want;
            out->bad[out->bad_count].got = got;
            out->bad_count++;
        }
    }
}

unsigned long vram_dispatch_groups(size_t bytes)
{
    size_t words = bytes / sizeof(uint32_t);

    return (unsigned long)((words + VRAM_WORDS_PER_GROUP - 1u) /
                           VRAM_WORDS_PER_GROUP);
}

uint64_t vram_coverage_mib(size_t regions_ok, size_t size_mib)
{
    return (uint64_t)regions_ok * (uint64_t)size_mib;
}

int vram_format_summary(char *buf, size_t cap, const vram_summary *s)
{
    char coverage[96];
    int cov;
    int n;

    if (buf == NULL || cap == 0 || s == NULL) {
        return -1;
    }
    /* total_mib == 0: a payload does not know the VRAM total, so it records
     * the numerator and leaves coverage_pct out rather than inventing one. */
    cov = coverage_format(coverage, sizeof coverage, s->covered_mib, 0);
    if (cov < 0) {
        return -1;
    }
    n = snprintf(buf, cap,
                 "summary dispatches=%llu completed=%u size_mib=%lu "
                 "groups=%lu mismatches=%llu submit_errors=%u "
                 "fence_timeout=%d sampled=1/%u regions=%u/%u %s",
                 (unsigned long long)s->dispatches, s->completed,
                 (unsigned long)s->size_mib, s->groups,
                 (unsigned long long)s->mismatches, s->submit_errors,
                 s->fence_timeout, s->log_every, s->regions_obtained,
                 s->regions_requested, coverage);
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    return n;
}

int vram_format_region(char *buf, size_t cap, unsigned index, unsigned alloc_rc,
                       unsigned map_rc, uint64_t obtained_mib,
                       uint64_t mismatches)
{
    int n;

    if (buf == NULL || cap == 0) {
        return -1;
    }
    n = snprintf(buf, cap,
                 "region=%u alloc=0x%08x map=0x%08x obtained_mib=%llu "
                 "mismatches=%llu",
                 index, alloc_rc, map_rc, (unsigned long long)obtained_mib,
                 (unsigned long long)mismatches);
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    return n;
}
