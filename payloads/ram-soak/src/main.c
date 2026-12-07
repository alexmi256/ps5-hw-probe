/*
 * ram-soak — sustained, random-access memory stress with rolling verification.
 *
 * PS5 system RAM is GDDR6, so a sustained CPU-side write + verify over a large
 * malloc'd region exercises the same silicon the GPU reads for textures and
 * buffers, for a bounded wall-clock time instead of a single pass. The
 * distinction from ram-pattern is duration: this test runs for `seconds` and
 * keeps touching memory the whole time, which is what a crash that appears
 * "after a few minutes" needs.
 *
 * The loader passes no argv, so configuration comes from
 * /data/ps5-hw-probe/ram-soak.conf (see config.h): optional size_mib, seconds,
 * mode, tick_s and seed lines. Defaults stand when the file is absent or a key
 * is missing. mode=all cycles the four patterns and records a pass=<n> line as
 * each full pass completes, so a multi-hour run can be read at a glance.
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

#include "../../../common/probe.h"
#include "config.h"
#include "soak.h"

#define CONFIG_PATH "/data/ps5-hw-probe/ram-soak.conf"
#define VERSION "0.1.0"

static void on_tick(void *ctx, uint64_t elapsed_us, uint64_t bytes,
                    uint64_t errors)
{
    (void)ctx;

    probe_record("tick elapsed_s=%lu bytes=%lu errors=%lu",
                 (unsigned long)(elapsed_us / 1000000ULL),
                 (unsigned long)bytes, (unsigned long)errors);
}

static void on_pass(void *ctx, uint64_t pass, pattern_id id)
{
    (void)ctx;

    probe_record("pass=%lu pattern=%s", (unsigned long)pass, pattern_name(id));
}

int main(void)
{
    soak_config cfg;
    size_t rejected = 0;
    size_t requested_bytes;
    void *buf;
    soak_options opts;
    soak_result result;
    size_t i;

    /* The log mode comes from the config, so the config is read first. A
     * config we cannot read is reported in a normal append-mode log. */
    soak_config_init(&cfg);
    if (soak_config_load(&cfg, CONFIG_PATH, &rejected) != 0) {
        if (probe_open("ram-soak", VERSION) != 0) {
            return 1;
        }
        probe_record("config=error path=%s", CONFIG_PATH);
        return probe_result(-1, "cannot read %s", CONFIG_PATH);
    }
    if (probe_open_mode("ram-soak", VERSION, cfg.log_mode) != 0) {
        return 1;
    }

    /* Record what was actually used, including how many malformed lines the
     * parser had to drop, so a run is reproducible from its own log. */
    probe_record("config=size_mib=%lu seconds=%u mode=%s tick_s=%u "
                 "seed=%lu log_mode=%s rejected=%lu",
                 (unsigned long)cfg.size_mib, cfg.seconds,
                 soak_mode_name(cfg.mode), cfg.tick_s,
                 (unsigned long)cfg.seed, probe_log_mode_name(cfg.log_mode),
                 (unsigned long)rejected);

    requested_bytes = cfg.size_mib * 1024u * 1024u;
    buf = malloc(requested_bytes);
    if (buf == NULL) {
        /* A short (here: refused) allocation is a SKIP, not a failure: the test
         * did not run, so it must not claim the memory is fine. */
        probe_record("alloc=requested_mib=%lu obtained_mib=0",
                     (unsigned long)cfg.size_mib);
        return probe_result(-1, "short allocation");
    }
    probe_record("alloc=requested_mib=%lu obtained_mib=%lu",
                 (unsigned long)cfg.size_mib, (unsigned long)cfg.size_mib);

    opts.deadline_us = (uint64_t)cfg.seconds * 1000000ULL;
    opts.tick_interval_us = (uint64_t)cfg.tick_s * 1000000ULL;
    opts.before_verify = NULL;
    opts.hook_ctx = NULL;
    opts.tick = on_tick;
    opts.tick_ctx = NULL;
    opts.on_pass = on_pass;
    opts.pass_ctx = NULL;

    if (soak_run(buf, requested_bytes, cfg.mode, cfg.seed, &opts, &result) != 0) {
        free(buf);
        probe_record("alloc=shuffle_bytes=0");
        return probe_result(-1, "shuffle allocation failed");
    }

    free(buf);

    {
        unsigned long sec = (unsigned long)(result.elapsed_us / 1000000ULL);
        unsigned long mib =
            (unsigned long)(result.bytes_written / (1024u * 1024u));
        unsigned long mib_s = sec != 0 ? mib / sec : 0;

        probe_record("soak=mode=%s bytes=%lu verified=%lu seconds=%lu "
                     "throughput_mib_s=%lu pass=%lu",
                     soak_mode_name(cfg.mode),
                     (unsigned long)result.bytes_written,
                     (unsigned long)result.bytes_verified, sec, mib_s,
                     (unsigned long)result.passes);
    }

    if (result.mismatches == 0) {
        probe_record("errors=0");
    } else {
        probe_record("errors=%lu first_error_us=%lu",
                     (unsigned long)result.mismatches,
                     (unsigned long)result.first_error_us);
        for (i = 0; i < result.detail_count; i++) {
            probe_record("mismatch offset=0x%lx expected=0x%lx got=0x%lx",
                         (unsigned long)result.detail[i].offset,
                         (unsigned long)result.detail[i].expected,
                         (unsigned long)result.detail[i].got);
        }
    }

    /* probe_result() formats the count with %d; clamp so an absurd number of
     * mismatches cannot overflow the verdict line. */
    {
        int failed = result.mismatches > (uint64_t)INT_MAX
                         ? INT_MAX
                         : (int)result.mismatches;

        return probe_result(failed, NULL);
    }
}
