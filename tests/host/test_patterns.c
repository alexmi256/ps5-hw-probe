/*
 * Host tests for common/patterns.c.
 *
 * The point of these tests is not coverage for its own sake: a pattern whose
 * verifier cannot be made to fail is worthless on the console, because a "PASS"
 * would mean the verifier never looked. Every pattern is therefore exercised
 * twice — once clean, once with a known corruption that must be caught at a
 * known offset.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../common/patterns.h"

#define LEN (64u * 1024u)

static int failures;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);               \
            fprintf(stderr, __VA_ARGS__);                                      \
            fputc('\n', stderr);                                               \
            failures++;                                                        \
        }                                                                      \
    } while (0)

static void test_roundtrip(pattern_id id, uint64_t seed)
{
    static unsigned char buf[LEN];
    size_t bad;

    memset(buf, 0xA5, sizeof buf);
    pattern_fill(id, buf, LEN, seed);
    bad = pattern_verify(id, buf, LEN, seed, NULL, 0);
    CHECK(bad == 0, "%s: clean buffer reported %zu bad words", pattern_name(id), bad);
}

static void test_detects_bitflip(pattern_id id, uint64_t seed)
{
    static unsigned char buf[LEN];
    pattern_mismatch m[4];
    size_t bad;
    const size_t victim = 4096;

    pattern_fill(id, buf, LEN, seed);
    buf[victim] ^= 0x01;

    bad = pattern_verify(id, buf, LEN, seed, m, 4);
    CHECK(bad == 1, "%s: expected 1 bad word, got %zu", pattern_name(id), bad);
    CHECK(m[0].offset == victim, "%s: reported offset %zu, expected %zu",
          pattern_name(id), m[0].offset, victim);
    CHECK((m[0].expected ^ m[0].got) == 0x01ull,
          "%s: xor %#llx, expected 0x1", pattern_name(id),
          (unsigned long long)(m[0].expected ^ m[0].got));
}

static void test_catches_swapped_words(pattern_id id, uint64_t seed)
{
    static unsigned char buf[LEN];
    pattern_mismatch m[4];
    uint64_t a, b;
    size_t bad;

    pattern_fill(id, buf, LEN, seed);
    memcpy(&a, buf + 128, sizeof a);
    memcpy(&b, buf + 256, sizeof b);
    memcpy(buf + 128, &b, sizeof b);
    memcpy(buf + 256, &a, sizeof a);

    bad = pattern_verify(id, buf, LEN, seed, m, 4);
    if (a == b) {
        CHECK(bad == 0, "%s: identical words, nothing to detect", pattern_name(id));
    } else {
        CHECK(bad == 2, "%s: swapped words gave %zu mismatches", pattern_name(id), bad);
    }
}

static void test_address_pattern_localises(void)
{
    static unsigned char buf[LEN];
    pattern_mismatch m[1];
    size_t bad;

    pattern_fill(PATTERN_ADDRESS, buf, LEN, 0);
    /* Simulate an aliased read: the word at 64 holds the value of the word at
     * 32, as a broken address path would produce. */
    memcpy(buf + 64, buf + 32, sizeof(uint64_t));

    bad = pattern_verify(PATTERN_ADDRESS, buf, LEN, 0, m, 1);
    CHECK(bad == 1, "address pattern: expected 1, got %zu", bad);
    CHECK(m[0].got == (uint64_t)(uintptr_t)(buf + 32),
          "address pattern: got does not name the source word");
}

static void test_seed_changes_stream(void)
{
    static unsigned char a[LEN], b[LEN];

    pattern_fill(PATTERN_PRNG, a, LEN, 1);
    pattern_fill(PATTERN_PRNG, b, LEN, 2);
    CHECK(memcmp(a, b, LEN) != 0, "prng: different seeds produced identical data");
}

int main(void)
{
    pattern_id id;

    for (id = 0; id < PATTERN_COUNT; id++) {
        test_roundtrip(id, 0x5EED);
        test_detects_bitflip(id, 0x5EED);
        test_catches_swapped_words(id, 0x5EED);
    }
    test_address_pattern_localises();
    test_seed_changes_stream();

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("patterns: %d patterns OK\n", (int)PATTERN_COUNT);
    return 0;
}
