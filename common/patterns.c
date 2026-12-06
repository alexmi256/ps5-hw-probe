#include "patterns.h"

#include <string.h>

static uint64_t splitmix64(uint64_t x)
{
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

const char *pattern_name(pattern_id id)
{
    switch (id) {
    case PATTERN_ADDRESS:
        return "address-in-address";
    case PATTERN_WALKING:
        return "walking-ones";
    case PATTERN_PRNG:
        return "prng";
    case PATTERN_BLOCKXOR:
        return "block-xor";
    default:
        return "unknown";
    }
}

uint64_t pattern_word(pattern_id id, const void *base, size_t offset, uint64_t seed)
{
    uint64_t self = (uint64_t)(uintptr_t)((const char *)base + offset);

    switch (id) {
    case PATTERN_ADDRESS:
        /* The word names the address it lives at: a word that reads back as
         * another offset means the address path aliased. */
        return self;
    case PATTERN_WALKING:
        return 1ULL << ((offset / sizeof(uint64_t)) % 64);
    case PATTERN_PRNG:
        return splitmix64(seed ^ (offset / sizeof(uint64_t)));
    case PATTERN_BLOCKXOR:
        return ((offset / 64) & 1) ? ~self : self;
    default:
        return 0;
    }
}

void pattern_fill(pattern_id id, void *buf, size_t len, uint64_t seed)
{
    uint8_t *bytes = buf;
    size_t off;

    for (off = 0; off + sizeof(uint64_t) <= len; off += sizeof(uint64_t)) {
        uint64_t word = pattern_word(id, buf, off, seed);
        memcpy(bytes + off, &word, sizeof word);
    }
    /* Tail: a short buffer should not be silently rounded down, but the tests
     * only ever run on multiples of 8. Fill the remainder deterministically. */
    if (off < len) {
        uint64_t word = pattern_word(id, buf, off, seed);
        memcpy(bytes + off, &word, len - off);
    }
}

size_t pattern_verify(pattern_id id, const void *buf, size_t len, uint64_t seed,
                      pattern_mismatch *out, size_t max_out)
{
    const uint8_t *bytes = buf;
    size_t off, bad = 0;

    for (off = 0; off + sizeof(uint64_t) <= len; off += sizeof(uint64_t)) {
        uint64_t want = pattern_word(id, buf, off, seed);
        uint64_t got;

        memcpy(&got, bytes + off, sizeof got);
        if (got == want) {
            continue;
        }
        if (out != NULL && bad < max_out) {
            out[bad].offset = off;
            out[bad].expected = want;
            out[bad].got = got;
        }
        bad++;
    }
    return bad;
}
