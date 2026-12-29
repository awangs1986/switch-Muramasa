#ifndef B04_T39_VAR_CACHE_H
#define B04_T39_VAR_CACHE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Standalone pure-C11 variable-pointer cache for the t39 fast evaluator.
 *
 * The cache maps a guest variable name to its resolved guest variable address
 * (guest_var_va).  It is a fixed-size, 256-slot, 2-way set-associative table
 * (128 sets x 2 ways) intended to live inside a per-thread runtime structure:
 * there are no locks, no heap allocation, no global mutable state and no
 * allocation callbacks.
 *
 * Key:
 *   (name_fnv1a64, name_len, name bytes, table generation)
 * Value:
 *   guest_var_va (must be nonzero)
 *
 * Invalidation is a generation bump.  Every entry records the generation in
 * which it was inserted; bumping the generation is O(1) and leaves stale
 * entries to be discarded lazily (counted as invalid_drops, never as
 * evictions) when a lookup or insert encounters them.  Normal lookup, insert
 * and hit-driven LRU updates are O(1): each touches at most one set of two
 * ways.  A full set evicts its least-recently-used way.
 *
 * Name length must be in [1, T39_VAR_CACHE_NAME_MAX].  Names are compared as
 * exact byte strings of the supplied length, so embedded NUL bytes and names
 * that differ only by trailing bytes are distinct keys.  Names are copied
 * into the cache; the caller's buffer need not remain alive.
 *
 * Accounting:
 * - hits: matching, current-generation entries returned by lookup.
 * - misses: well-formed lookups that did not find a current match.
 * - evictions: valid current-generation entries displaced by a full set.
 * - invalid_drops: stale-generation entries discarded on access/reuse.
 * Invalid arguments and zero guest_var_va insertions are rejected without
 * changing entries or counters.
 */

enum {
    T39_VAR_CACHE_SLOTS = 256,
    T39_VAR_CACHE_WAYS = 2,
    T39_VAR_CACHE_SETS = T39_VAR_CACHE_SLOTS / T39_VAR_CACHE_WAYS,
    T39_VAR_CACHE_NAME_CAP = 96,
    T39_VAR_CACHE_NAME_MAX = T39_VAR_CACHE_NAME_CAP - 1,
    T39_VAR_CACHE_GENERATION_INIT = 1u
};

typedef struct T39VarCacheStats {
    uint64_t hits;
    uint64_t misses;
    uint64_t evictions;
    uint64_t invalid_drops;
} T39VarCacheStats;

typedef struct T39VarCacheEntry {
    uint64_t hash;
    uint32_t guest_var_va;
    uint32_t generation;
    uint32_t name_len;
    uint8_t valid;
    uint8_t reserved[3];
    char name[T39_VAR_CACHE_NAME_CAP];
} T39VarCacheEntry;

/*
 * Storage is caller-owned.  A T39VarCache is about 30 KiB and can be placed
 * in a stack object, a static thread-local runtime block or another object;
 * it must not be shared concurrently without external serialization.
 */
typedef struct T39VarCache {
    uint32_t generation;
    uint32_t reserved;
    T39VarCacheStats stats;
    uint8_t lru_way[T39_VAR_CACHE_SETS];
    T39VarCacheEntry entries[T39_VAR_CACHE_SETS][T39_VAR_CACHE_WAYS];
} T39VarCache;

/* FNV-1a 64-bit hash over exactly len bytes.  NULL is treated as empty only
 * when len is zero; a NULL pointer with nonzero len returns zero. */
uint64_t t39_var_cache_fnv1a64(const char *data, size_t len);

/* Initialize/reset a cache to generation 1, empty entries and zero stats.
 * Passing NULL is a no-op. */
void t39_var_cache_init(T39VarCache *cache);

/* Restore the same fresh state as init while reusing caller storage. */
void t39_var_cache_clear(T39VarCache *cache);

/* Zero only the hit/miss/eviction/invalid_drop counters. */
void t39_var_cache_reset_stats(T39VarCache *cache);

/* Current generation, or zero when cache is NULL. */
uint32_t t39_var_cache_generation(const T39VarCache *cache);

/* O(1) invalidation: advance generation and return the new generation, or
 * zero when cache is NULL.  Stale entries are dropped lazily on access.
 * The generation is nonzero and skips zero on the uint32_t wrap boundary
 * (the rare wrap also clears stale entry-valid bits so an old generation-1
 * entry can never become current again). */
uint32_t t39_var_cache_bump_generation(T39VarCache *cache);

/* Alias for t39_var_cache_bump_generation. */
uint32_t t39_var_cache_invalidate(T39VarCache *cache);

/*
 * Look up name/name_len in the current generation.
 * Returns 1 and stores the nonzero guest_var_va in *out_guest_var_va on hit.
 * Returns 0 on miss.  On any rejection or miss, *out_guest_var_va is left
 * untouched.  Stale entries encountered in the selected set are discarded
 * and counted as invalid_drops.  Invalid arguments are rejected without
 * changing counters.
 */
int t39_var_cache_lookup(T39VarCache *cache,
                         const char *name,
                         size_t name_len,
                         uint32_t *out_guest_var_va);

/*
 * Insert or refresh name/name_len -> guest_var_va in the current generation.
 * Returns 1 when stored, 0 for invalid arguments, an out-of-range name length
 * or guest_var_va == 0.  An existing key is updated in place (no eviction).
 * Stale entries in the target set are reused first and counted as
 * invalid_drops; only a set holding two current entries evicts its LRU way
 * (counted as evictions).  The inserted/refreshed way becomes MRU.
 */
int t39_var_cache_insert(T39VarCache *cache,
                         const char *name,
                         size_t name_len,
                         uint32_t guest_var_va);

/* Copy a consistent counter snapshot; out_stats may be NULL. */
void t39_var_cache_get_stats(const T39VarCache *cache,
                             T39VarCacheStats *out_stats);

#ifdef __cplusplus
}
#endif

#endif /* B04_T39_VAR_CACHE_H */
