/*
 * ram-pattern — exercise GDDR6 from the CPU side.
 *
 * PS5 system RAM is GDDR6, so a CPU-side fill + verify over a large malloc'd
 * region exercises the same silicon the GPU reads for textures and buffers.
 * Four independent patterns (see common/patterns.h) each catch a different
 * failure mode; between patterns the buffer is fully rewritten so a stale line
 * can never mask a bad cell.
 *
 * The loader passes no argv, so configuration comes from
 * /data/ps5-hw-probe/ram-pattern.conf (see config.h): optional size_mib, passes
 * and seed lines. Defaults stand when the file is absent or a key is missing.
 *
 * Non-destructive: only the buffer this process allocated is written. The
 * verdict is written by common/probe.c; this file returns from main, never
 * exit()s.
 */
#define _POSIX_C_SOURCE 200809L

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

#include "../../../common/patterns.h"
#include "../../../common/probe.h"
#include "config.h"

#define CONFIG_PATH "/data/ps5-hw-probe/ram-pattern.conf"
#define VERSION "0.1.0"

/* Cap on the per-pattern "mismatch offset=... expected=... got=..." detail
 * lines, regardless of how many bad words a pass finds. */
#define MAX_MISMATCH_DETAIL 8u

static uint64_t elapsed_us(const struct timespec *start, const struct timespec *end)
{
    long long sec = (long long)end->tv_sec - (long long)start->tv_sec;
    long long nsec = (long long)end->tv_nsec - (long long)start->tv_nsec;

    if (nsec < 0) {
        sec--;
        nsec += 1000000000LL;
    }
    return (uint64_t)(sec * 1000000LL + nsec / 1000);
}

int main(void)
{
    ram_config cfg;
    size_t rejected = 0;
    size_t requested_bytes;
    size_t total_errors = 0;
    void *buf;
    pattern_id id;

    if (probe_open("ram-pattern", VERSION) != 0) {
        return 1;
    }

    ram_config_init(&cfg);
    if (ram_config_load(&cfg, CONFIG_PATH, &rejected) != 0) {
        probe_record("config=error path=%s", CONFIG_PATH);
        return probe_result(-1, "cannot read %s", CONFIG_PATH);
    }

    /* Record what was actually used, including how many malformed lines the
     * parser had to drop, so a run is reproducible from its own log. */
    probe_record("config=size_mib=%lu passes=%u seed=%lu rejected=%lu",
                 (unsigned long)cfg.size_mib, cfg.passes,
                 (unsigned long)cfg.seed, (unsigned long)rejected);

    requested_bytes = cfg.size_mib * 1024u * 1024u;
    buf = malloc(requested_bytes);
    if (buf == NULL) {
        /* A short (here: refused) allocation is a SKIP, not a failure: the
         * test did not run, so it must not claim the memory is fine. */
        probe_record("alloc=requested_mib=%lu obtained_mib=0",
                     (unsigned long)cfg.size_mib);
        return probe_result(-1, "short allocation");
    }
    probe_record("alloc=requested_mib=%lu obtained_mib=%lu",
                 (unsigned long)cfg.size_mib, (unsigned long)cfg.size_mib);

    for (id = 0; id < PATTERN_COUNT; id++) {
        struct timespec t0, t1;
        pattern_mismatch detail[MAX_MISMATCH_DETAIL];
        size_t detail_count = 0;
        size_t pattern_errors = 0;
        size_t first_offset = 0;
        int passed = 1;
        unsigned pass;

        clock_gettime(CLOCK_MONOTONIC, &t0);

        for (pass = 0; pass < cfg.passes; pass++) {
            size_t bad;

            /* Every pass rewrites the whole buffer before verifying: a stale
             * line in cache must never return a good value for a bad cell. */
            pattern_fill(id, buf, requested_bytes, cfg.seed);
            if (passed) {
                bad = pattern_verify(id, buf, requested_bytes, cfg.seed,
                                     detail, MAX_MISMATCH_DETAIL);
                if (bad > 0) {
                    passed = 0;
                    first_offset = detail[0].offset;
                    detail_count = bad < MAX_MISMATCH_DETAIL
                                       ? bad
                                       : MAX_MISMATCH_DETAIL;
                }
            } else {
                /* Later passes only contribute to the error count. */
                bad = pattern_verify(id, buf, requested_bytes, cfg.seed, NULL, 0);
            }
            pattern_errors += bad;
        }

        clock_gettime(CLOCK_MONOTONIC, &t1);

        /* `pass` is a verdict flag for the pattern: 1 = every pass clean,
         * 0 = at least one pass found a mismatch. */
        if (passed) {
            probe_record("pattern=%s pass=1 errors=0 time_us=%lu",
                         pattern_name(id), (unsigned long)elapsed_us(&t0, &t1));
        } else {
            size_t i;

            probe_record("pattern=%s pass=0 errors=%lu first=0x%lx time_us=%lu",
                         pattern_name(id), (unsigned long)pattern_errors,
                         (unsigned long)first_offset,
                         (unsigned long)elapsed_us(&t0, &t1));
            for (i = 0; i < detail_count; i++) {
                probe_record("mismatch offset=0x%lx expected=0x%lx got=0x%lx",
                             (unsigned long)detail[i].offset,
                             (unsigned long)detail[i].expected,
                             (unsigned long)detail[i].got);
            }
        }
        total_errors += pattern_errors;
    }

    free(buf);

    /* probe_result() formats the count with %d; clamp so an absurd number of
     * mismatches cannot overflow the verdict line. */
    {
        int failed = total_errors > (size_t)INT_MAX ? INT_MAX
                                                    : (int)total_errors;
        return probe_result(failed, NULL);
    }
}
