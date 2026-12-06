#ifndef PS5_PROBE_RAM_PATTERN_CONFIG_H
#define PS5_PROBE_RAM_PATTERN_CONFIG_H

/*
 * Configuration for the ram-pattern payload.
 *
 * The loader passes no argv, so the payload reads a small key=value file at
 * /data/ps5-hw-probe/ram-pattern.conf. This module parses that file. It is a
 * separate translation unit (and free of any platform header) so the host test
 * suite can exercise it without a payload runtime.
 *
 * Parsing is deliberately defensive: blank lines and comments are ignored,
 * whitespace around keys and values is tolerated, a missing file means the
 * defaults stand, and an out-of-range value is clamped rather than trusted.
 */

#include <stddef.h>
#include <stdint.h>

/* Clamp bounds. A value outside these is pulled back to the boundary. */
#define RAM_CONFIG_SIZE_MIB_MIN 1u
#define RAM_CONFIG_SIZE_MIB_MAX 2048u
#define RAM_CONFIG_PASSES_MIN 1u
#define RAM_CONFIG_PASSES_MAX 64u

/* Defaults, applied when the file is absent or a key is missing. */
#define RAM_CONFIG_DEFAULT_SIZE_MIB 512u
#define RAM_CONFIG_DEFAULT_PASSES 4u
#define RAM_CONFIG_DEFAULT_SEED 24242ull

typedef struct {
    size_t size_mib; /* allocation size, MiB */
    unsigned passes; /* fill+verify passes per pattern */
    uint64_t seed;   /* PRNG seed */
} ram_config;

/* Reset `cfg` to the defaults. */
void ram_config_init(ram_config *cfg);

/*
 * Parse one line (without any trailing newline). Returns:
 *
 *   0  the line was applied, or was intentionally ignored (blank, comment,
 *      unknown key, or a line without '=').
 *  -1  a recognised key carried a value that is not an unsigned integer; the
 *      field is left unchanged.
 *
 * Values are clamped to [RAM_CONFIG_*_MIN, RAM_CONFIG_*_MAX] for size_mib and
 * passes; the seed accepts any uint64_t.
 */
int ram_config_parse_line(ram_config *cfg, const char *line, size_t len);

/*
 * Load and apply `path` on top of an already-initialised `cfg`. Returns 0 on
 * success or when the file does not exist (defaults stand), -1 when the file
 * exists but cannot be read. A malformed line is skipped and, when `rejected`
 * is non-NULL, counted there so the caller can report it.
 */
int ram_config_load(ram_config *cfg, const char *path, size_t *rejected);

#endif /* PS5_PROBE_RAM_PATTERN_CONFIG_H */
