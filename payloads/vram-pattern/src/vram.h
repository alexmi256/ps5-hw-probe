#ifndef PS5_PROBE_VRAM_PATTERN_VRAM_H
#define PS5_PROBE_VRAM_PATTERN_VRAM_H

/*
 * The host-testable core of vram-pattern: the 32-bit pattern the compute
 * shader writes, the CPU fill that must be overwritten before a dispatch is
 * believable, and the verifier that reports bad offsets and a stray-write
 * histogram.
 *
 * Deliberately free of any console header so tests/host can compile it with the
 * host compiler; it uses only the C library. A verifier that passes on the
 * host and disagrees on the console is a memory fault, not a bookkeeping bug.
 */

#include <stddef.h>
#include <stdint.h>

/* One compute group of 64 threads writes one word each (wave64, 1 dword per
 * thread — the shader in src/compute_fill.s). */
#define VRAM_WORDS_PER_GROUP 64u

/* Buckets for the per-region mismatch histogram. */
#define VRAM_HISTOGRAM_BUCKETS 16u

/* Maximum separate direct-memory regions in one run (issue #56). */
#define VRAM_MAX_REGIONS 16u

/* Cap on detail records the payload prints, whatever the real bad count is. */
#define VRAM_MAX_BAD 8u

typedef struct {
    size_t offset;   /* byte offset of the bad 32-bit word */
    uint32_t expected;
    uint32_t got;
} vram_bad_slot;

typedef struct {
    size_t checked;                      /* words actually compared */
    size_t mismatches;                   /* words that did not match */
    size_t histogram[VRAM_HISTOGRAM_BUCKETS]; /* mismatches per region */
    vram_bad_slot bad[VRAM_MAX_BAD];     /* first VRAM_MAX_BAD bad words */
    size_t bad_count;                    /* how many of `bad` are filled */
} vram_verify_result;

/*
 * Fold the configured 64-bit seed into the 32-bit seed handed to the shader.
 * Deterministic, so a run replays from its own log.
 */
uint32_t vram_fill_seed(uint64_t seed);

/*
 * The seed for one 0-based dispatch: the folded base seed plus the dispatch
 * index, modulo 2^32. A soak rotates this every submission, so a value left
 * behind by an earlier dispatch cannot match the expected pattern of a later
 * one.
 */
uint32_t vram_dispatch_seed(uint64_t seed, uint64_t dispatch_index);

/* The value the GPU must write into word `index` (wraps modulo 2^32). */
uint32_t vram_fill_word(uint32_t seed, size_t index);

/*
 * The value the CPU writes before a dispatch: the complement of the expected
 * word, so an untouched word is always a mismatch and cannot be mistaken for
 * a correct GPU write.
 */
uint32_t vram_prefill_word(uint32_t seed, size_t index);

/* Fill `bytes` of `base` with vram_prefill_word(). A trailing partial word is
 * left untouched. */
void vram_prefill(void *base, size_t bytes, uint32_t seed);

/*
 * Compare every 32-bit word of `base` against vram_fill_word(seed, index).
 * Fills `out` with the totals, the first VRAM_MAX_BAD bad words, and a
 * region-wide histogram. A trailing partial word is not compared.
 */
void vram_verify_fill(const void *base, size_t bytes, uint32_t seed,
                      vram_verify_result *out);

/*
 * Number of 64-thread groups needed to cover `bytes` at one word per thread,
 * rounded up. Returns 0 for an empty region. The payload dispatches exactly
 * this many groups, so the shader's group x ID and count bound agree.
 */
unsigned long vram_dispatch_groups(size_t bytes);

/*
 * Payload-visible coverage: `regions_ok` separate allocations of `size_mib`
 * MiB. A VRAM total is not known to a payload, so this is the numerator only;
 * the summary records it as `coverage_mib=` with no percentage.
 */
uint64_t vram_coverage_mib(size_t regions_ok, size_t size_mib);

/* Aggregate summary for one run (the `summary` record). */
typedef struct {
    unsigned regions_requested;
    unsigned regions_obtained;
    uint64_t covered_mib;
    uint64_t dispatches;
    unsigned completed;
    size_t size_mib;
    unsigned long groups;
    uint64_t mismatches;
    unsigned submit_errors;
    int fence_timeout;
    unsigned log_every;
} vram_summary;

/*
 * Format the aggregate summary line body, including `regions=` and
 * `coverage_mib=` (no percentage: the VRAM total is unknown to a payload).
 * Returns the length written, or -1 when the buffer is too small.
 */
int vram_format_summary(char *buf, size_t cap, const vram_summary *s);

/*
 * Format one per-region record body. `alloc_rc` and `map_rc` are the syscall
 * return codes (0 on success), so a refused region names its error instead of
 * disappearing from the transcript. Returns the length written, or -1 when the
 * buffer is too small.
 */
int vram_format_region(char *buf, size_t cap, unsigned index, unsigned alloc_rc,
                       unsigned map_rc, uint64_t obtained_mib,
                       uint64_t mismatches);

#endif /* PS5_PROBE_VRAM_PATTERN_VRAM_H */
