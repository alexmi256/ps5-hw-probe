#ifndef PS5_PROBE_COVERAGE_H
#define PS5_PROBE_COVERAGE_H

/*
 * Coverage accounting shared by the memory payloads (issue #56).
 *
 * A clean memory run is a statement about the bytes the payload actually
 * owned, not about the console's whole memory. Every payload summary therefore
 * carries `coverage_mib=` and, when the total is known, `coverage_pct=`, so a
 * reader cannot mistake a narrow window for a package-wide verdict.
 *
 * Deliberately free of any platform header so the same code compiles for the
 * console and for the host test suite.
 */

#include <stddef.h>
#include <stdint.h>

/*
 * A 16 GiB console, in MiB. This is a reporting denominator, not a promise
 * that the payload can reach it: the operating system owns most of the
 * package and only releases what it hands to the process.
 */
#define COVERAGE_RAM_TOTAL_MIB 16384ull

/*
 * Partial-allocation accounting. Each attempt is counted; only a successful
 * one contributes to `obtained_mib`. The payloads feed this from their
 * per-segment / per-region allocation results, so a run that lost half its
 * regions reports the half it actually covered instead of refusing outright.
 */
typedef struct {
    size_t requested;      /* allocations attempted */
    size_t obtained;       /* allocations that allocated and mapped */
    uint64_t obtained_mib; /* usable MiB summed over the successes */
} coverage_tally;

void coverage_init(coverage_tally *t);

/* Account for one allocation attempt. `ok` is non-zero for a usable region. */
void coverage_note(coverage_tally *t, int ok, uint64_t mib);

/*
 * Coverage in tenths of a percent, so 12.5 % prints exactly. Returns 0 when
 * `total_mib` is 0 (unknown total), and saturates at 1000 (100.0 %) when the
 * covered amount meets or exceeds the denominator.
 */
unsigned long coverage_pct_tenths(uint64_t covered_mib, uint64_t total_mib);

/*
 * Format the coverage fields:
 *
 *   total_mib != 0   "coverage_mib=<n> coverage_pct=<p>.<t>"
 *   total_mib == 0   "coverage_mib=<n>"
 *
 * A VRAM total is not known to a payload, so its summaries use the second
 * form rather than inventing a denominator. Returns the number of characters
 * written excluding the NUL, or -1 when the buffer was too small.
 */
int coverage_format(char *buf, size_t cap, uint64_t covered_mib,
                    uint64_t total_mib);

#endif /* PS5_PROBE_COVERAGE_H */
