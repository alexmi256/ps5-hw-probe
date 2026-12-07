/*
 * Coverage accounting shared by the memory payloads. See coverage.h for the
 * contract.
 *
 * Kept free of any payload or console dependency so tests/host compiles it
 * directly; it uses only the C library.
 */
#include "coverage.h"

#include <stdio.h>

void coverage_init(coverage_tally *t)
{
    t->requested = 0;
    t->obtained = 0;
    t->obtained_mib = 0;
}

void coverage_note(coverage_tally *t, int ok, uint64_t mib)
{
    t->requested++;
    if (!ok) {
        return;
    }
    t->obtained++;
    t->obtained_mib += mib;
}

unsigned long coverage_pct_tenths(uint64_t covered_mib, uint64_t total_mib)
{
    if (total_mib == 0) {
        return 0;
    }
    if (covered_mib >= total_mib) {
        return 1000;
    }
    /* covered < total <= 16 GiB, so covered * 1000 cannot overflow 64 bits. */
    return (unsigned long)((covered_mib * 1000u) / total_mib);
}

int coverage_format(char *buf, size_t cap, uint64_t covered_mib,
                    uint64_t total_mib)
{
    int n;

    if (buf == NULL || cap == 0) {
        return -1;
    }

    if (total_mib == 0) {
        n = snprintf(buf, cap, "coverage_mib=%llu",
                     (unsigned long long)covered_mib);
    } else {
        unsigned long tenths = coverage_pct_tenths(covered_mib, total_mib);

        n = snprintf(buf, cap, "coverage_mib=%llu coverage_pct=%lu.%lu",
                     (unsigned long long)covered_mib, tenths / 10u,
                     tenths % 10u);
    }
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    return n;
}
