#ifndef PS5_PROBE_VRAM_PATTERN_CONFIG_H
#define PS5_PROBE_VRAM_PATTERN_CONFIG_H

/*
 * Configuration for the vram-pattern payload.
 *
 * The loader passes no argv, so the payload reads a small key=value file at
 * /data/ps5-hw-probe/vram-pattern.conf. This module parses that file. It is a
 * separate translation unit (and free of any platform header) so the host test
 * suite can exercise it without a payload runtime.
 *
 * Parsing is deliberately defensive, exactly like ram-pattern's: blank lines
 * and comments are ignored, whitespace around keys and values is tolerated, a
 * missing file means the defaults stand, and an out-of-range value is clamped
 * rather than trusted. A malformed line is dropped and counted.
 *
 * The default is the smallest region the compute path has evidence for: one
 * dispatch over 1 MiB. Growing the region is an explicit experiment, not a
 * default (issue #35; castation's gpu_memory.cpp saw 32 MiB time out). The
 * clamp now reaches 64 MiB (issue #38) so the boundary can be measured; the
 * payload records the requested size separately and flags a request above the
 * 32 MiB castation saw fail, instead of silently treating it as safe.
 *
 * Issue #53 adds `log_every` (default 1): every Nth dispatch writes its
 * per-iteration records, and the final dispatch always does, so a multi-hour
 * soak can trade per-dispatch detail for a readable log without losing its tail.
 */

#include <stddef.h>
#include <stdint.h>

#include "../../../common/probe.h"

/* Clamp bounds. A value outside these is pulled back to the boundary. */
#define VRAM_CONFIG_SIZE_MIB_MIN 1u
#define VRAM_CONFIG_SIZE_MIB_MAX 64u
#define VRAM_CONFIG_REGIONS_MIN 1u
#define VRAM_CONFIG_REGIONS_MAX 16u
#define VRAM_CONFIG_DISPATCHES_MIN 1u
#define VRAM_CONFIG_DISPATCHES_MAX 8u
#define VRAM_CONFIG_SECONDS_MIN 0u
#define VRAM_CONFIG_SECONDS_MAX 86400u
#define VRAM_CONFIG_TICK_S_MIN 1u
#define VRAM_CONFIG_TICK_S_MAX 86400u
#define VRAM_CONFIG_VERIFY_EVERY_MIN 1u
#define VRAM_CONFIG_VERIFY_EVERY_MAX 1024u
#define VRAM_CONFIG_FENCE_TIMEOUT_MS_MIN 1u
#define VRAM_CONFIG_FENCE_TIMEOUT_MS_MAX 60000u
#define VRAM_CONFIG_INIT_TIMEOUT_MS_MIN 1u
#define VRAM_CONFIG_INIT_TIMEOUT_MS_MAX 60000u
#define VRAM_CONFIG_TEARDOWN_CALL_MIN 0u
#define VRAM_CONFIG_TEARDOWN_CALL_MAX 1u
#define VRAM_CONFIG_LOG_EVERY_MIN 1u
#define VRAM_CONFIG_LOG_EVERY_MAX 1000000u

/*
 * Which direct-memory entry point owns the pattern regions (issue #58).
 * `direct` calls sceKernelAllocateDirectMemory over the whole direct-memory
 * range; `main` calls sceKernelAllocateMainDirectMemory, the convenience form
 * that makes the same request. Keeping both explicit lets a run say which
 * symbol was used when it probes the 32-64 MiB GPU-visible wall.
 */
typedef enum {
    VRAM_ALLOC_DIRECT = 0,
    VRAM_ALLOC_MAIN
} vram_alloc;

/* castation's gpu_memory.cpp found 32 MiB time out on every submission with
 * the dispatch held identical to a working 1 MiB run. A larger request is
 * allowed for measurement, but it is not a safe default and the payload says
 * so. */
#define VRAM_CONFIG_CASTATION_TIMEOUT_MIB 32ull

/* Defaults, applied when the file is absent or a key is missing. */
#define VRAM_CONFIG_DEFAULT_SIZE_MIB 1u
#define VRAM_CONFIG_DEFAULT_REGIONS 1u
#define VRAM_CONFIG_DEFAULT_DISPATCHES 1u
#define VRAM_CONFIG_DEFAULT_SECONDS 0u
#define VRAM_CONFIG_DEFAULT_TICK_S 60u
#define VRAM_CONFIG_DEFAULT_VERIFY_EVERY 1u
#define VRAM_CONFIG_DEFAULT_SEED 24242ull
#define VRAM_CONFIG_DEFAULT_FENCE_TIMEOUT_MS 5000u
#define VRAM_CONFIG_DEFAULT_INIT_TIMEOUT_MS 5000u
#define VRAM_CONFIG_DEFAULT_TEARDOWN_CALL 0u
#define VRAM_CONFIG_DEFAULT_LOG_EVERY 1u

/*
 * log_mode defaults to append, preserving the #31 decision; the vram-soak
 * profiles and tools/vram-burn-in.sh choose truncate so each long GPU run
 * starts from a clean file. Truncation happens once at open and keeps the
 * runner's trailing run= marker, so the file still identifies its own run.
 */
#define VRAM_CONFIG_DEFAULT_LOG_MODE PROBE_LOG_MODE_APPEND

typedef struct {
    uint64_t requested_size_mib; /* size_mib as written, before clamping */
    size_t size_mib;         /* effective allocation request, MiB */
    vram_alloc alloc;        /* direct or main direct-memory entry point */
    unsigned regions;        /* separate allocations per round, 1..16 */
    unsigned dispatches;     /* submissions in a single pass (seconds == 0) */
    unsigned seconds;        /* soak duration, s; 0 = single pass */
    unsigned tick_s;         /* seconds between tick records */
    unsigned verify_every;   /* verify the full region every N dispatches */
    uint64_t seed;           /* PRNG seed for the GPU pattern */
    unsigned fence_timeout_ms; /* completion-marker poll deadline, ms */
    unsigned init_timeout_ms;  /* AGC init watchdog deadline, ms */
    unsigned teardown_call;  /* 1 = actually call the AGC teardown symbols */
    unsigned log_every;      /* write every Nth dispatch's per-iteration records */
    probe_log_mode log_mode; /* append (default) or truncate at open */
} vram_config;

/* Reset `cfg` to the defaults. */
void vram_config_init(vram_config *cfg);

/* "direct" or "main"; used in every record that names the allocator. */
const char *vram_alloc_name(vram_alloc alloc);

/*
 * Parse one line (without any trailing newline). Returns:
 *
 *   0  the line was applied, or was intentionally ignored (blank, comment,
 *      unknown key, or a line without '=').
 *  -1  a recognised key carried a value that is not an unsigned integer; the
 *      field is left unchanged.
 *
 * alloc accepts direct|main (default direct); size_mib is kept as
 * requested_size_mib and clamped to
 * [VRAM_CONFIG_SIZE_MIB_MIN, VRAM_CONFIG_SIZE_MIB_MAX]; regions to
 * [VRAM_CONFIG_REGIONS_MIN, VRAM_CONFIG_REGIONS_MAX]; dispatches to
 * [VRAM_CONFIG_DISPATCHES_MIN, VRAM_CONFIG_DISPATCHES_MAX]; seconds to
 * [VRAM_CONFIG_SECONDS_MIN, VRAM_CONFIG_SECONDS_MAX] (0 means single pass);
 * tick_s to [VRAM_CONFIG_TICK_S_MIN, VRAM_CONFIG_TICK_S_MAX]; verify_every to
 * [VRAM_CONFIG_VERIFY_EVERY_MIN, VRAM_CONFIG_VERIFY_EVERY_MAX];
 * fence_timeout_ms to [VRAM_CONFIG_FENCE_TIMEOUT_MS_MIN,
 * VRAM_CONFIG_FENCE_TIMEOUT_MS_MAX]; init_timeout_ms is clamped to
 * [VRAM_CONFIG_INIT_TIMEOUT_MS_MIN, VRAM_CONFIG_INIT_TIMEOUT_MS_MAX];
 * teardown_call is clamped to [VRAM_CONFIG_TEARDOWN_CALL_MIN,
 * VRAM_CONFIG_TEARDOWN_CALL_MAX]; log_every to
 * [VRAM_CONFIG_LOG_EVERY_MIN, VRAM_CONFIG_LOG_EVERY_MAX]; log_mode accepts
 * only append|truncate; the seed accepts any uint64_t.
 */
int vram_config_parse_line(vram_config *cfg, const char *line, size_t len);

/*
 * Load and apply `path` on top of an already-initialised `cfg`. Returns 0 on
 * success or when the file does not exist (defaults stand), -1 when the file
 * exists but cannot be read. A malformed line is skipped and, when `rejected`
 * is non-NULL, counted there so the caller can report it.
 */
int vram_config_load(vram_config *cfg, const char *path, size_t *rejected);

#endif /* PS5_PROBE_VRAM_PATTERN_CONFIG_H */
