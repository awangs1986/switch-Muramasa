#include "t39_var_cache.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t g_assertions;

static void check(int condition, const char *message)
{
    ++g_assertions;
    if (!condition) {
        fprintf(stderr, "FAIL[%u]: %s\n", g_assertions, message);
        exit(1);
    }
}

static void check_stats(const T39VarCache *cache,
                        uint64_t hits,
                        uint64_t misses,
                        uint64_t evictions,
                        uint64_t invalid_drops,
                        const char *label)
{
    T39VarCacheStats stats;

    memset(&stats, 0xA5, sizeof(stats));
    t39_var_cache_get_stats(cache, &stats);
    check(stats.hits == hits, label);
    check(stats.misses == misses, label);
    check(stats.evictions == evictions, label);
    check(stats.invalid_drops == invalid_drops, label);
}

static void make_name(char *out, size_t cap, uint32_t id)
{
    char digits[16];
    size_t digit_count = 0u;
    size_t pos = 0u;

    memset(out, 0, cap);
    do {
        digits[digit_count++] = (char)('0' + (id % 10u));
        id /= 10u;
    } while (id != 0u && digit_count < sizeof(digits));

    out[pos++] = 'v';
    while (digit_count > 0u && pos + 1u < cap)
        out[pos++] = digits[--digit_count];
    out[pos] = '\0';
}

static int collect_names_for_set(uint32_t set_index,
                                 char *names,
                                 size_t stride,
                                 uint32_t count)
{
    char temp[24];
    uint32_t found = 0u;
    uint32_t id = 0u;

    while (found < count && id < 200000u) {
        uint64_t hash;

        make_name(temp, sizeof(temp), id);
        ++id;
        hash = t39_var_cache_fnv1a64(temp, strlen(temp));
        if (((uint32_t)hash & (uint32_t)(T39_VAR_CACHE_SETS - 1)) !=
            set_index)
            continue;
        memcpy(names + (size_t)found * stride, temp, sizeof(temp));
        ++found;
    }
    return found == count;
}

static void test_constants_hash_and_init(void)
{
    T39VarCache cache;
    T39VarCacheStats stats;

    check(T39_VAR_CACHE_SLOTS == 256, "256 slots");
    check(T39_VAR_CACHE_WAYS == 2, "2 ways");
    check(T39_VAR_CACHE_SETS == 128, "128 sets");
    check(T39_VAR_CACHE_NAME_CAP == 96, "96-byte name storage");
    check(T39_VAR_CACHE_NAME_MAX == 95, "95-byte max name");
    check(T39_VAR_CACHE_SETS * T39_VAR_CACHE_WAYS ==
              T39_VAR_CACHE_SLOTS,
          "sets times ways equals slots");

    check(t39_var_cache_fnv1a64("", 0u) ==
              14695981039346656037ULL,
          "FNV-1a empty vector");
    check(t39_var_cache_fnv1a64(NULL, 0u) ==
              14695981039346656037ULL,
          "FNV-1a NULL empty vector");
    check(t39_var_cache_fnv1a64("a", 1u) ==
              0xaf63dc4c8601ec8cULL,
          "FNV-1a a vector");
    check(t39_var_cache_fnv1a64("foobar", 6u) ==
              0x85944171f73967e8ULL,
          "FNV-1a foobar vector");
    check(t39_var_cache_fnv1a64(NULL, 1u) == 0u,
          "FNV-1a NULL nonzero rejected");

    memset(&cache, 0xA5, sizeof(cache));
    t39_var_cache_init(&cache);
    check(cache.generation == T39_VAR_CACHE_GENERATION_INIT,
          "init generation is 1");
    check(t39_var_cache_generation(&cache) == 1u,
          "generation getter returns 1");
    t39_var_cache_get_stats(&cache, &stats);
    check(stats.hits == 0u, "init hits zero");
    check(stats.misses == 0u, "init misses zero");
    check(stats.evictions == 0u, "init evictions zero");
    check(stats.invalid_drops == 0u, "init invalid drops zero");

    memset(&cache, 0x5A, sizeof(cache));
    t39_var_cache_clear(&cache);
    check(cache.generation == 1u, "clear resets generation");
    check_stats(&cache, 0u, 0u, 0u, 0u, "clear resets stats");
}

static void test_basic_hit_miss_and_refresh(void)
{
    T39VarCache cache;
    uint32_t out = 0xDEADBEEFu;

    t39_var_cache_init(&cache);

    check(t39_var_cache_lookup(&cache, "$a", 2u, &out) == 0,
          "initial lookup misses");
    check(out == 0xDEADBEEFu, "miss leaves output untouched");
    check_stats(&cache, 0u, 1u, 0u, 0u, "one miss");

    check(t39_var_cache_insert(&cache, "$a", 2u, 0x100u) == 1,
          "insert $a");
    check(t39_var_cache_lookup(&cache, "$a", 2u, &out) == 1,
          "lookup $a hits");
    check(out == 0x100u, "$a value");
    check_stats(&cache, 1u, 1u, 0u, 0u, "one hit one miss");

    check(t39_var_cache_insert(&cache, "#b", 2u, 0x200u) == 1,
          "insert #b");
    check(t39_var_cache_insert(&cache, "b", 1u, 0x300u) == 1,
          "insert bare b");
    check(t39_var_cache_lookup(&cache, "#b", 2u, &out) == 1,
          "#b hit");
    check(out == 0x200u, "#b value");
    check(t39_var_cache_lookup(&cache, "b", 1u, &out) == 1,
          "b hit");
    check(out == 0x300u, "b value");
    check(t39_var_cache_fnv1a64("#b", 2u) !=
              t39_var_cache_fnv1a64("b", 1u),
          "sigil differentiates names");
    check_stats(&cache, 3u, 1u, 0u, 0u, "three hits one miss");

    check(t39_var_cache_insert(&cache, "#b", 2u, 0x201u) == 1,
          "refresh #b in place");
    check(t39_var_cache_lookup(&cache, "#b", 2u, &out) == 1,
          "#b refreshed hit");
    check(out == 0x201u, "#b refreshed value");
    check_stats(&cache, 4u, 1u, 0u, 0u,
                "refresh does not evict or drop");
}

static void test_argument_validation_and_zero_va(void)
{
    T39VarCache cache;
    T39VarCacheStats before;
    T39VarCacheStats after;
    uint32_t out = 0xFEEDFACEu;

    t39_var_cache_init(&cache);
    check(t39_var_cache_insert(&cache, "$keep", 5u, 0x111u) == 1,
          "seed keep");
    t39_var_cache_get_stats(&cache, &before);

    check(t39_var_cache_insert(NULL, "x", 1u, 1u) == 0,
          "insert NULL cache rejected");
    check(t39_var_cache_insert(&cache, NULL, 1u, 1u) == 0,
          "insert NULL name rejected");
    check(t39_var_cache_insert(&cache, "x", 0u, 1u) == 0,
          "insert zero length rejected");
    check(t39_var_cache_insert(&cache, "x",
                               (size_t)T39_VAR_CACHE_NAME_CAP,
                               1u) == 0,
          "insert cap length rejected");
    check(t39_var_cache_insert(&cache, "x", 1000000u, 1u) == 0,
          "insert huge length rejected");
    check(t39_var_cache_insert(&cache, "x", 1u, 0u) == 0,
          "insert zero VA rejected");
    check(t39_var_cache_insert(&cache, "$keep", 5u, 0u) == 0,
          "zero VA refresh rejected");
    t39_var_cache_get_stats(&cache, &after);
    check(memcmp(&before, &after, sizeof(before)) == 0,
          "rejected inserts do not change stats");

    check(t39_var_cache_lookup(&cache, "$keep", 5u, &out) == 1,
          "keep survives rejected inserts");
    check(out == 0x111u, "keep VA unchanged");
    t39_var_cache_get_stats(&cache, &before);

    check(t39_var_cache_lookup(NULL, "x", 1u, &out) == 0,
          "lookup NULL cache rejected");
    check(t39_var_cache_lookup(&cache, NULL, 1u, &out) == 0,
          "lookup NULL name rejected");
    check(t39_var_cache_lookup(&cache, "x", 0u, &out) == 0,
          "lookup zero length rejected");
    check(t39_var_cache_lookup(
              &cache, "x", (size_t)T39_VAR_CACHE_NAME_CAP, &out) == 0,
          "lookup cap length rejected");
    check(t39_var_cache_lookup(&cache, "x", 1000000u, &out) == 0,
          "lookup huge length rejected");
    check(t39_var_cache_lookup(&cache, "x", 1u, NULL) == 0,
          "lookup NULL output rejected");
    t39_var_cache_get_stats(&cache, &after);
    check(memcmp(&before, &after, sizeof(before)) == 0,
          "rejected lookups do not change stats");
    check(out == 0x111u, "rejected lookup leaves output untouched");

    t39_var_cache_init(&cache);
    out = 0xABABABABu;
    check(t39_var_cache_lookup(&cache, "fresh", 5u, &out) == 0,
          "zero-VA insertion was not stored");
    check(out == 0xABABABABu, "zero-VA lookup miss leaves output");
}

static void test_name_bounds_and_exact_byte_keys(void)
{
    T39VarCache cache;
    char max_name[T39_VAR_CACHE_NAME_CAP];
    char too_long[T39_VAR_CACHE_NAME_CAP + 1];
    const char embedded_b[3] = {'a', '\0', 'b'};
    const char embedded_c[3] = {'a', '\0', 'c'};
    const char len3[4] = {'l', 'e', 'n', '\0'};
    const char len4[5] = {'l', 'e', 'n', '\0', '\0'};
    uint32_t out = 0u;

    t39_var_cache_init(&cache);
    memset(max_name, 'x', T39_VAR_CACHE_NAME_MAX);
    max_name[T39_VAR_CACHE_NAME_MAX] = '\0';
    memset(too_long, 'y', T39_VAR_CACHE_NAME_CAP);
    too_long[T39_VAR_CACHE_NAME_CAP] = '\0';

    check(t39_var_cache_insert(&cache, max_name,
                               (size_t)T39_VAR_CACHE_NAME_MAX,
                               0x95u) == 1,
          "max length 95 accepted");
    check(t39_var_cache_lookup(&cache, max_name,
                               (size_t)T39_VAR_CACHE_NAME_MAX,
                               &out) == 1,
          "max length 95 hits");
    check(out == 0x95u, "max length value");
    check(t39_var_cache_insert(&cache, too_long,
                               (size_t)T39_VAR_CACHE_NAME_CAP,
                               0x96u) == 0,
          "length 96 rejected");
    check(t39_var_cache_lookup(&cache, too_long,
                               (size_t)T39_VAR_CACHE_NAME_CAP,
                               &out) == 0,
          "length 96 lookup rejected");
    check(t39_var_cache_insert(&cache, "z", 1u, 0x01u) == 1,
          "minimum length 1 accepted");
    check(t39_var_cache_lookup(&cache, "z", 1u, &out) == 1,
          "minimum length 1 hits");
    check(out == 0x01u, "minimum length value");

    check(t39_var_cache_insert(&cache, embedded_b, 3u, 0x301u) == 1,
          "embedded NUL b inserted");
    check(t39_var_cache_insert(&cache, embedded_c, 3u, 0x302u) == 1,
          "embedded NUL c inserted");
    check(t39_var_cache_lookup(&cache, embedded_b, 3u, &out) == 1,
          "embedded NUL b hits");
    check(out == 0x301u, "embedded NUL b value");
    check(t39_var_cache_lookup(&cache, embedded_c, 3u, &out) == 1,
          "embedded NUL c hits");
    check(out == 0x302u, "embedded NUL c value");
    check(t39_var_cache_lookup(&cache, "a", 1u, &out) == 0,
          "prefix without embedded bytes misses");

    check(t39_var_cache_insert(&cache, len3, 3u, 0x401u) == 1,
          "len3 with trailing NUL byte inserted");
    check(t39_var_cache_insert(&cache, len4, 4u, 0x402u) == 1,
          "len4 with second NUL byte inserted");
    check(t39_var_cache_lookup(&cache, len3, 3u, &out) == 1,
          "len3 hits");
    check(out == 0x401u, "len3 value");
    check(t39_var_cache_lookup(&cache, len4, 4u, &out) == 1,
          "len4 hits");
    check(out == 0x402u, "len4 value");

    check(t39_var_cache_insert(&cache, "", 0u, 0x77u) == 0,
          "empty name rejected");
    check(t39_var_cache_lookup(&cache, "", 0u, &out) == 0,
          "empty lookup rejected");
    check(t39_var_cache_insert(&cache, NULL, 0u, 0x77u) == 0,
          "NULL empty insert rejected");
}

static void test_hash_set_collisions_and_two_way_lru(void)
{
    T39VarCache cache;
    char names[3][24];
    uint32_t out = 0u;

    t39_var_cache_init(&cache);
    check(collect_names_for_set(9u, &names[0][0], sizeof(names[0]), 3u),
          "found three distinct names in set 9");
    check(t39_var_cache_fnv1a64(names[0], strlen(names[0])) !=
              t39_var_cache_fnv1a64(names[1], strlen(names[1])),
          "set-colliding names have distinct hashes");
    check(t39_var_cache_fnv1a64(names[1], strlen(names[1])) !=
              t39_var_cache_fnv1a64(names[2], strlen(names[2])),
          "second pair has distinct hashes");

    check(t39_var_cache_insert(&cache, names[0], strlen(names[0]),
                               0xA001u) == 1,
          "insert colliding A");
    check(t39_var_cache_insert(&cache, names[1], strlen(names[1]),
                               0xA002u) == 1,
          "insert colliding B");
    check(t39_var_cache_lookup(&cache, names[0], strlen(names[0]),
                               &out) == 1,
          "A hit");
    check(out == 0xA001u, "A not confused with B");
    check(t39_var_cache_lookup(&cache, names[1], strlen(names[1]),
                               &out) == 1,
          "B hit");
    check(out == 0xA002u, "B not confused with A");
    check_stats(&cache, 2u, 0u, 0u, 0u,
                "two colliding hashes coexist without eviction");

    /* The last lookup made B MRU and A LRU.  C must evict A. */
    check(t39_var_cache_insert(&cache, names[2], strlen(names[2]),
                               0xA003u) == 1,
          "insert colliding C");
    check_stats(&cache, 2u, 0u, 1u, 0u,
                "third current entry evicts one way");
    check(t39_var_cache_lookup(&cache, names[0], strlen(names[0]),
                               &out) == 0,
          "evicted A misses");
    check(t39_var_cache_lookup(&cache, names[1], strlen(names[1]),
                               &out) == 1,
          "B survives");
    check(out == 0xA002u, "B survives with value");
    check(t39_var_cache_lookup(&cache, names[2], strlen(names[2]),
                               &out) == 1,
          "C survives");
    check(out == 0xA003u, "C survives with value");
    check_stats(&cache, 4u, 1u, 1u, 0u,
                "2-way LRU eviction accounting");

    /* Refresh A into cache, then create reverse recency order. */
    t39_var_cache_init(&cache);
    check(t39_var_cache_insert(&cache, names[0], strlen(names[0]),
                               0xB001u) == 1,
          "LRU2 insert A");
    check(t39_var_cache_insert(&cache, names[1], strlen(names[1]),
                               0xB002u) == 1,
          "LRU2 insert B");
    check(t39_var_cache_lookup(&cache, names[0], strlen(names[0]),
                               &out) == 1,
          "LRU2 touch A");
    check(t39_var_cache_lookup(&cache, names[0], strlen(names[0]),
                               &out) == 1,
          "LRU2 touch A again");
    check(t39_var_cache_insert(&cache, names[2], strlen(names[2]),
                               0xB003u) == 1,
          "LRU2 insert C evicts B");
    check(t39_var_cache_lookup(&cache, names[1], strlen(names[1]),
                               &out) == 0,
          "LRU2 B evicted");
    check(t39_var_cache_lookup(&cache, names[0], strlen(names[0]),
                               &out) == 1,
          "LRU2 A survives");
    check(t39_var_cache_lookup(&cache, names[2], strlen(names[2]),
                               &out) == 1,
          "LRU2 C survives");
    check_stats(&cache, 4u, 1u, 1u, 0u,
                "repeated hit keeps A MRU");

    /* Updating an existing key in a full set must not evict the other. */
    check(t39_var_cache_insert(&cache, names[0], strlen(names[0]),
                               0xB011u) == 1,
          "update A in full set");
    check(t39_var_cache_lookup(&cache, names[2], strlen(names[2]),
                               &out) == 1,
          "C still present after A update");
    check(t39_var_cache_lookup(&cache, names[0], strlen(names[0]),
                               &out) == 1,
          "A updated hit");
    check(out == 0xB011u, "A updated value");
    check_stats(&cache, 6u, 1u, 1u, 0u,
                "in-place update adds no eviction");
}

static void test_full_256_slot_capacity(void)
{
    static char names[T39_VAR_CACHE_SLOTS][24];
    T39VarCache cache;
    char extra[3][24];
    uint32_t set_index;
    uint32_t i;
    uint32_t out = 0u;

    t39_var_cache_init(&cache);
    for (set_index = 0u; set_index < (uint32_t)T39_VAR_CACHE_SETS;
         ++set_index) {
        check(collect_names_for_set(
                  set_index,
                  &names[set_index * 2u][0],
                  24u, 2u),
              "generated two names for every set");
    }

    check(T39_VAR_CACHE_SETS * 2u == 256u, "capacity is 256 entries");
    for (i = 0u; i < (uint32_t)T39_VAR_CACHE_SLOTS; ++i) {
        check(t39_var_cache_insert(&cache, names[i], strlen(names[i]),
                                   0x5000u + i) == 1,
              "fill slot");
    }
    check_stats(&cache, 0u, 0u, 0u, 0u,
                "filling exactly 256 slots has no eviction");

    for (i = 0u; i < (uint32_t)T39_VAR_CACHE_SLOTS; ++i) {
        check(t39_var_cache_lookup(&cache, names[i], strlen(names[i]),
                                   &out) == 1,
              "all 256 slots lookup");
        check(out == 0x5000u + i, "all 256 slot values exact");
    }
    check_stats(&cache, 256u, 0u, 0u, 0u,
                "all 256 slots count as hits");

    /* Every set's second way was touched last, so way 0 is LRU. */
    check(collect_names_for_set(0u, &extra[0][0], sizeof(extra[0]), 3u),
          "generated extra set-0 name");
    check(strcmp(extra[2], names[0]) != 0 &&
              strcmp(extra[2], names[1]) != 0,
          "extra name is distinct");
    check(t39_var_cache_insert(&cache, extra[2], strlen(extra[2]),
                               0x6000u) == 1,
          "257th entry inserted");
    check_stats(&cache, 256u, 0u, 1u, 0u,
                "257th entry evicts exactly once");
    check(t39_var_cache_lookup(&cache, names[0], strlen(names[0]),
                               &out) == 0,
          "LRU way of set 0 evicted");
    check(t39_var_cache_lookup(&cache, names[1], strlen(names[1]),
                               &out) == 1,
          "MRU way of set 0 survives");
    check(t39_var_cache_lookup(&cache, extra[2], strlen(extra[2]),
                               &out) == 1,
          "new set-0 entry hits");
    check(out == 0x6000u, "new set-0 entry value");
    check(t39_var_cache_lookup(&cache, names[2], strlen(names[2]),
                               &out) == 1,
          "other sets unaffected by eviction");
}

static void test_generation_invalidation(void)
{
    T39VarCache cache;
    char names[3][24];
    T39VarCacheStats before;
    T39VarCacheStats after;
    uint32_t out = 0x77777777u;
    uint32_t generation;

    check(collect_names_for_set(11u, &names[0][0], sizeof(names[0]), 3u),
          "found three names for generation set");
    t39_var_cache_init(&cache);
    check(t39_var_cache_insert(&cache, names[0], strlen(names[0]),
                               0x1101u) == 1,
          "gen insert A");
    check(t39_var_cache_insert(&cache, names[1], strlen(names[1]),
                               0x1102u) == 1,
          "gen insert B");
    check_stats(&cache, 0u, 0u, 0u, 0u, "pre-bump stats");
    t39_var_cache_get_stats(&cache, &before);

    generation = t39_var_cache_bump_generation(&cache);
    check(generation == 2u, "bump returns 2");
    check(t39_var_cache_generation(&cache) == 2u,
          "generation getter returns 2");
    t39_var_cache_get_stats(&cache, &after);
    check(memcmp(&before, &after, sizeof(before)) == 0,
          "generation bump is lazy and changes no counters");

    check(t39_var_cache_lookup(&cache, names[0], strlen(names[0]),
                               &out) == 0,
          "stale A misses");
    check(out == 0x77777777u, "stale miss leaves output untouched");
    check_stats(&cache, 0u, 1u, 0u, 2u,
                "both stale ways dropped when set probed");
    check(t39_var_cache_lookup(&cache, names[0], strlen(names[0]),
                               &out) == 0,
          "dropped stale A misses again");
    check_stats(&cache, 0u, 2u, 0u, 2u,
                "already-dropped stale entries not counted twice");

    check(t39_var_cache_insert(&cache, names[0], strlen(names[0]),
                               0x2201u) == 1,
          "reinsert A in new generation");
    check(t39_var_cache_lookup(&cache, names[0], strlen(names[0]),
                               &out) == 1,
          "new-gen A hits");
    check(out == 0x2201u, "new-gen A value");
    check_stats(&cache, 1u, 2u, 0u, 2u,
                "stale slots reused without eviction");

    check(t39_var_cache_insert(&cache, names[1], strlen(names[1]),
                               0x2202u) == 1,
          "reinsert B in new generation");
    check(t39_var_cache_lookup(&cache, names[1], strlen(names[1]),
                               &out) == 1,
          "new-gen B hits");
    check(out == 0x2202u, "new-gen B value");

    generation = t39_var_cache_invalidate(&cache);
    check(generation == 3u, "invalidate alias bumps to 3");
    check(t39_var_cache_lookup(&cache, names[0], strlen(names[0]),
                               &out) == 0,
          "invalidate makes A stale");
    check(t39_var_cache_lookup(&cache, names[1], strlen(names[1]),
                               &out) == 0,
          "invalidate makes B stale");
    check_stats(&cache, 2u, 4u, 0u, 4u,
                "invalidate-counted lazy drops");

    /* Stale entries are reused, not treated as evictions. */
    t39_var_cache_init(&cache);
    check(t39_var_cache_insert(&cache, names[0], strlen(names[0]),
                               0x3301u) == 1,
          "reuse insert A");
    check(t39_var_cache_insert(&cache, names[1], strlen(names[1]),
                               0x3302u) == 1,
          "reuse insert B");
    check(t39_var_cache_bump_generation(&cache) == 2u,
          "reuse bump");
    check(t39_var_cache_insert(&cache, names[0], strlen(names[0]),
                               0x3311u) == 1,
          "reuse insert new A");
    check_stats(&cache, 0u, 0u, 0u, 2u,
                "full stale set reused without eviction");
    check(t39_var_cache_insert(&cache, names[1], strlen(names[1]),
                               0x3312u) == 1,
          "reuse insert new B");
    check_stats(&cache, 0u, 0u, 0u, 2u,
                "new-generation set fills two ways");
    check(t39_var_cache_lookup(&cache, names[0], strlen(names[0]),
                               &out) == 1,
          "new A hit after reuse");
    check(t39_var_cache_lookup(&cache, names[1], strlen(names[1]),
                               &out) == 1,
          "new B hit after reuse");

    /* Lazy drop of stale entries in an unprobed set. */
    t39_var_cache_init(&cache);
    check(t39_var_cache_insert(&cache, names[0], strlen(names[0]),
                               0x4401u) == 1,
          "lazy insert A");
    check(t39_var_cache_insert(&cache, names[1], strlen(names[1]),
                               0x4402u) == 1,
          "lazy insert B");
    check(t39_var_cache_bump_generation(&cache) == 2u, "lazy bump");
    check(t39_var_cache_insert(&cache, names[0], strlen(names[0]),
                               0x4411u) == 1,
          "lazy reinsert A");
    check_stats(&cache, 0u, 0u, 0u, 2u,
                "insert scans and drops both stale ways");
    check(t39_var_cache_insert(&cache, names[1], strlen(names[1]),
                               0x4412u) == 1,
          "lazy reinsert B");
    check_stats(&cache, 0u, 0u, 0u, 2u,
                "dropped stale slots reused without extra drops");

    /* Old generation values must not alias a later same-numbered key. */
    t39_var_cache_init(&cache);
    check(t39_var_cache_insert(&cache, names[2], strlen(names[2]),
                               0x5501u) == 1,
          "alias seed");
    check(t39_var_cache_bump_generation(&cache) == 2u, "alias bump 2");
    check(t39_var_cache_insert(&cache, names[2], strlen(names[2]),
                               0x5502u) == 1,
          "alias insert gen 2");
    check(t39_var_cache_lookup(&cache, names[2], strlen(names[2]),
                               &out) == 1,
          "alias gen 2 hit");
    check(out == 0x5502u, "alias gen 2 value");
    t39_var_cache_reset_stats(&cache);
    check_stats(&cache, 0u, 0u, 0u, 0u,
                "reset stats zeroes all counters");
}

static void test_null_safety_and_clear(void)
{
    T39VarCache cache;
    T39VarCacheStats stats;
    uint32_t out = 0u;

    t39_var_cache_init(NULL);
    t39_var_cache_clear(NULL);
    t39_var_cache_reset_stats(NULL);
    check(t39_var_cache_generation(NULL) == 0u,
          "NULL generation returns zero");
    check(t39_var_cache_bump_generation(NULL) == 0u,
          "NULL bump returns zero");
    check(t39_var_cache_invalidate(NULL) == 0u,
          "NULL invalidate returns zero");
    t39_var_cache_get_stats(&cache, NULL);
    memset(&stats, 0xCC, sizeof(stats));
    t39_var_cache_get_stats(NULL, &stats);
    check(stats.hits == 0u && stats.misses == 0u &&
              stats.evictions == 0u && stats.invalid_drops == 0u,
          "NULL cache stats are zero");

    t39_var_cache_init(&cache);
    check(t39_var_cache_insert(&cache, "alpha", 5u, 0x700u) == 1,
          "clear seed");
    check(t39_var_cache_lookup(&cache, "alpha", 5u, &out) == 1,
          "clear seed hit");
    check(t39_var_cache_bump_generation(&cache) == 2u,
          "clear seed bump");
    t39_var_cache_clear(&cache);
    check(t39_var_cache_generation(&cache) == 1u,
          "clear resets generation to 1");
    check_stats(&cache, 0u, 0u, 0u, 0u, "clear resets stats");
    check(t39_var_cache_lookup(&cache, "alpha", 5u, &out) == 0,
          "clear removes entries");
    check_stats(&cache, 0u, 1u, 0u, 0u,
                "clear leaves an empty cache");
}

static void test_repeated_insert_lookup_stress(void)
{
    T39VarCache cache;
    uint32_t i;

    t39_var_cache_init(&cache);
    for (i = 0u; i < 600u; ++i) {
        char name[24];
        uint32_t out = 0u;
        uint32_t va = 0x8000u + i;

        make_name(name, sizeof(name), i % 97u);
        check(t39_var_cache_insert(&cache, name, strlen(name), va) == 1,
              "stress insert succeeds");
        check(t39_var_cache_lookup(&cache, name, strlen(name), &out) == 1,
              "stress immediate lookup hits");
        check(out == va, "stress value exact after refresh");
    }
    check(t39_var_cache_generation(&cache) == 1u,
          "stress stays in generation 1");
}

int main(void)
{
    test_constants_hash_and_init();
    test_basic_hit_miss_and_refresh();
    test_argument_validation_and_zero_va();
    test_name_bounds_and_exact_byte_keys();
    test_hash_set_collisions_and_two_way_lru();
    test_full_256_slot_capacity();
    test_generation_invalidation();
    test_null_safety_and_clear();
    test_repeated_insert_lookup_stress();

    check(g_assertions >= 150u, "at least 150 assertions executed");
    printf("PASS: %u assertions, test_t39_var_cache rc=0\n",
           g_assertions);
    return 0;
}
