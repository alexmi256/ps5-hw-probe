#ifndef PS5_PROBE_RAM_SOAK_CONFIG_H
#define PS5_PROBE_RAM_SOAK_CONFIG_H

/*
 * Configuration for the ram-soak payload.
 *
 * The loader passes no argv, so the payload reads a small key=value file at
 * /data/ps5-hw-probe/ram-soak.conf. This module parses that file. It is a
 * separate translation unit (and free of any platform header) so the host test
 * suite can exercise it without a payload runtime.
 *
 * Parsing is deliberately defensive, exactly like ram-pattern's: blank lines
 * and comments are ignored, whitespace around keys and values is tolerated, a
 * missing file means the defaults stand, and an out-of-range value is clamped
 * rather than trusted. A malformed line is dropped and counted.
 */

#include <stddef.h>
#include <stdint.h>

#include "../../../common/probe.h"
#include "soak.h" /* for soak_mode */

/* Clamp bounds. A value outside these is pulled back to the boundary. */
#define SOAK_CONFIG_SEGMENTS_MIN 1u
#define SOAK_CONFIG_SEGMENTS_MAX 8u
#define SOAK_CONFIG_SEGMENT_MIB_MIN 1u
#define SOAK_CONFIG_SEGMENT_MIB_MAX 4096u
#define SOAK_CONFIG_OFFSET_STEP_MIB_MIN 0u
#define SOAK_CONFIG_OFFSET_STEP_MIB_MAX 4096u
#define SOAK_CONFIG_RUN_INDEX_MIN 0u
#define SOAK_CONFIG_RUN_INDEX_MAX 1000000u
#define SOAK_CONFIG_SECONDS_MIN 1u
#define SOAK_CONFIG_SECONDS_MAX 86400u
#define SOAK_CONFIG_TICK_S_MIN 1u
#define SOAK_CONFIG_TICK_S_MAX 3600u
#define SOAK_CONFIG_CHUNK_MIB_MIN 16u
#define SOAK_CONFIG_CHUNK_MIB_MAX 1024u

/* Defaults, applied when the file is absent or a key is missing. */
#define SOAK_CONFIG_DEFAULT_SEGMENTS 1u
#define SOAK_CONFIG_DEFAULT_SEGMENT_MIB 2048u
#define SOAK_CONFIG_DEFAULT_POOL SOAK_POOL_DIRECT
#define SOAK_CONFIG_DEFAULT_CHUNK_MIB 256u
#define SOAK_CONFIG_DEFAULT_OFFSET_STEP_MIB 0u
#define SOAK_CONFIG_DEFAULT_RUN_INDEX 0u
#define SOAK_CONFIG_DEFAULT_SECONDS 60u
#define SOAK_CONFIG_DEFAULT_MODE SOAK_MODE_MIXED
#define SOAK_CONFIG_DEFAULT_SEED 24242ull
#define SOAK_CONFIG_DEFAULT_TICK_S 1u

/*
 * log_mode defaults to append, preserving the #31 decision: a hang keeps the
 * records produced so far and a rerun does not destroy the previous evidence.
 * tools/burn-in.sh writes log_mode=truncate into the effective config so a
 * long run starts from a clean file; truncate is applied once at open and the
 * runner's run= marker is retained.
 */
#define SOAK_CONFIG_DEFAULT_LOG_MODE PROBE_LOG_MODE_APPEND

typedef struct {
    soak_pool pool;         /* direct (malloc) or flexible (chunked map) */
    size_t chunk_mib;       /* flexible chunk size, MiB, 16..1024 */
    size_t segments;        /* regions/chunks to allocate, 1..8 */
    size_t segment_mib;     /* size of each direct region, MiB, 1..4096 */
    size_t offset_step_mib; /* per-run offset advance, MiB */
    unsigned run_index;     /* rotation index; offset = index * step */
    unsigned seconds;       /* run duration, s */
    soak_mode mode;         /* sequential | random | mixed | all */
    unsigned tick_s;        /* seconds between tick records */
    uint64_t seed;          /* PRNG and shuffle seed */
    probe_log_mode log_mode; /* append (default) or truncate at open */
} soak_config;

/* Reset `cfg` to the defaults. */
void soak_config_init(soak_config *cfg);

/*
 * Parse one line (without any trailing newline). Returns:
 *
 *   0  the line was applied, or was intentionally ignored (blank, comment,
 *      unknown key, or a line without '=').
 *  -1  a recognised key carried a value that is not valid for it (a
 *      non-integer for segments/segment_mib/chunk_mib/offset_step_mib/
 *      run_index/seconds/tick_s/seed, a pool string that is not
 *      direct|flexible, or a mode string that is not one of
 *      sequential|random|mixed|all); the field is left unchanged.
 *
 * pool selects direct|flexible (default direct). chunk_mib is the flexible
 * chunk size and is clamped to [SOAK_CONFIG_CHUNK_MIB_MIN,
 * SOAK_CONFIG_CHUNK_MIB_MAX]. segments is clamped to
 * [SOAK_CONFIG_SEGMENTS_MIN, SOAK_CONFIG_SEGMENTS_MAX];
 * segment_mib to [SOAK_CONFIG_SEGMENT_MIB_MIN, SOAK_CONFIG_SEGMENT_MIB_MAX];
 * offset_step_mib to [SOAK_CONFIG_OFFSET_STEP_MIB_MIN,
 * SOAK_CONFIG_OFFSET_STEP_MIB_MAX]; run_index to [SOAK_CONFIG_RUN_INDEX_MIN,
 * SOAK_CONFIG_RUN_INDEX_MAX]; seconds to [SOAK_CONFIG_SECONDS_MIN,
 * SOAK_CONFIG_SECONDS_MAX]; tick_s to [SOAK_CONFIG_TICK_S_MIN,
 * SOAK_CONFIG_TICK_S_MAX]; log_mode accepts only append|truncate; the seed
 * accepts any uint64_t.
 *
 * `size_mib` is accepted as a deprecated alias for `segment_mib`, so a profile
 * written before the multi-segment change keeps working. New profiles should
 * use `segment_mib` and `segments`.
 */
int soak_config_parse_line(soak_config *cfg, const char *line, size_t len);

/*
 * Load and apply `path` on top of an already-initialised `cfg`. Returns 0 on
 * success or when the file does not exist (defaults stand), -1 when the file
 * exists but cannot be read. A malformed line is skipped and, when `rejected`
 * is non-NULL, counted there so the caller can report it.
 */
int soak_config_load(soak_config *cfg, const char *path, size_t *rejected);

#endif /* PS5_PROBE_RAM_SOAK_CONFIG_H */
