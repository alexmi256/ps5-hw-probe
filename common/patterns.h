#ifndef PS5_PROBE_PATTERNS_H
#define PS5_PROBE_PATTERNS_H

/*
 * Deterministic memory patterns and their verifiers.
 *
 * Deliberately free of any platform header so the same code compiles for the
 * console and for the host test suite. A verifier that has been exercised on
 * the host failing on the console is a memory fault; without that, a failure is
 * ambiguous.
 */

#include <stddef.h>
#include <stdint.h>

typedef enum {
    PATTERN_ADDRESS = 0, /* each word holds its own address */
    PATTERN_WALKING,     /* one bit set per word, rotating */
    PATTERN_PRNG,        /* splitmix64 stream, seeded */
    PATTERN_BLOCKXOR,    /* alternates word and its complement per 64 B block */
    PATTERN_COUNT
} pattern_id;

typedef struct {
    size_t offset;   /* byte offset within the buffer */
    uint64_t expected;
    uint64_t got;
} pattern_mismatch;

const char *pattern_name(pattern_id id);

/*
 * The value a word at `offset` must hold for this pattern. `base` is the
 * buffer's own address; the ADDRESS pattern uses it, which is what makes
 * aliasing visible.
 */
uint64_t pattern_word(pattern_id id, const void *base, size_t offset, uint64_t seed);

void pattern_fill(pattern_id id, void *buf, size_t len, uint64_t seed);

/*
 * Compare the buffer against the pattern. Returns the total number of bad
 * words (which may exceed max_out) and records up to max_out of them.
 * `out` may be NULL with max_out == 0 when only a count is wanted.
 */
size_t pattern_verify(pattern_id id, const void *buf, size_t len, uint64_t seed,
                      pattern_mismatch *out, size_t max_out);

#endif /* PS5_PROBE_PATTERNS_H */
