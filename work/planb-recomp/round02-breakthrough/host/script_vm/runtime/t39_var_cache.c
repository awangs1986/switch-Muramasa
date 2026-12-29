#include "t39_var_cache.h"

#include <string.h>

static const uint64_t t39_var_cache_fnv_offset = 14695981039346656037ULL;
static const uint64_t t39_var_cache_fnv_prime = 1099511628211ULL;

static int t39_var_cache_name_ok(const char *name, size_t name_len)
{
    return name != NULL &&
           name_len > 0u &&
           name_len < (size_t)T39_VAR_CACHE_NAME_CAP;
}

static uint32_t t39_var_cache_set_of(uint64_t hash)
{
    return (uint32_t)hash & (uint32_t)(T39_VAR_CACHE_SETS - 1);
}

static int t39_var_cache_entry_matches(const T39VarCacheEntry *entry,
                                       uint64_t hash,
                                       const char *name,
                                       size_t name_len)
{
    return entry->hash == hash &&
           (size_t)entry->name_len == name_len &&
           memcmp(entry->name, name, name_len) == 0;
}

uint64_t t39_var_cache_fnv1a64(const char *data, size_t len)
{
    uint64_t hash = t39_var_cache_fnv_offset;
    size_t i;

    if (data == NULL)
        return len == 0u ? hash : 0u;

    for (i = 0u; i < len; ++i) {
        hash ^= (uint64_t)(unsigned char)data[i];
        hash *= t39_var_cache_fnv_prime;
    }
    return hash;
}

void t39_var_cache_init(T39VarCache *cache)
{
    t39_var_cache_clear(cache);
}

void t39_var_cache_clear(T39VarCache *cache)
{
    if (cache == NULL)
        return;
    memset(cache, 0, sizeof(*cache));
    cache->generation = T39_VAR_CACHE_GENERATION_INIT;
}

void t39_var_cache_reset_stats(T39VarCache *cache)
{
    if (cache == NULL)
        return;
    memset(&cache->stats, 0, sizeof(cache->stats));
}

uint32_t t39_var_cache_generation(const T39VarCache *cache)
{
    if (cache == NULL)
        return 0u;
    return cache->generation;
}

uint32_t t39_var_cache_bump_generation(T39VarCache *cache)
{
    uint32_t next;

    if (cache == NULL)
        return 0u;

    next = cache->generation + 1u;
    if (next == 0u) {
        uint32_t set_index;
        uint32_t way;

        /* The generation space wrapped.  A rare full sweep prevents an entry
         * from an old generation 1 from aliasing the new generation 1. */
        for (set_index = 0u; set_index < (uint32_t)T39_VAR_CACHE_SETS;
             ++set_index) {
            for (way = 0u; way < (uint32_t)T39_VAR_CACHE_WAYS; ++way) {
                T39VarCacheEntry *entry =
                    &cache->entries[set_index][way];
                if (entry->valid != 0u) {
                    entry->valid = 0u;
                    ++cache->stats.invalid_drops;
                }
            }
        }
        cache->generation = T39_VAR_CACHE_GENERATION_INIT;
    } else {
        cache->generation = next;
    }
    return cache->generation;
}

uint32_t t39_var_cache_invalidate(T39VarCache *cache)
{
    return t39_var_cache_bump_generation(cache);
}

int t39_var_cache_lookup(T39VarCache *cache,
                         const char *name,
                         size_t name_len,
                         uint32_t *out_guest_var_va)
{
    uint64_t hash;
    uint32_t set_index;
    uint32_t way;

    if (cache == NULL || out_guest_var_va == NULL ||
        !t39_var_cache_name_ok(name, name_len))
        return 0;

    hash = t39_var_cache_fnv1a64(name, name_len);
    set_index = t39_var_cache_set_of(hash);

    for (way = 0u; way < (uint32_t)T39_VAR_CACHE_WAYS; ++way) {
        T39VarCacheEntry *entry = &cache->entries[set_index][way];

        if (entry->valid == 0u)
            continue;

        if (entry->generation != cache->generation) {
            entry->valid = 0u;
            ++cache->stats.invalid_drops;
            continue;
        }

        if (t39_var_cache_entry_matches(entry, hash, name, name_len)) {
            ++cache->stats.hits;
            cache->lru_way[set_index] = (uint8_t)(1u - way);
            *out_guest_var_va = entry->guest_var_va;
            return 1;
        }
    }

    ++cache->stats.misses;
    return 0;
}

int t39_var_cache_insert(T39VarCache *cache,
                         const char *name,
                         size_t name_len,
                         uint32_t guest_var_va)
{
    uint64_t hash;
    uint32_t set_index;
    uint32_t way;
    uint32_t free_way;
    uint32_t victim_way;
    int have_free;
    T39VarCacheEntry *victim;

    if (cache == NULL || guest_var_va == 0u ||
        !t39_var_cache_name_ok(name, name_len))
        return 0;

    hash = t39_var_cache_fnv1a64(name, name_len);
    set_index = t39_var_cache_set_of(hash);
    free_way = 0u;
    have_free = 0;

    /* First pass: refresh an existing key or reclaim stale/free slots. */
    for (way = 0u; way < (uint32_t)T39_VAR_CACHE_WAYS; ++way) {
        T39VarCacheEntry *entry = &cache->entries[set_index][way];

        if (entry->valid == 0u) {
            if (!have_free) {
                free_way = way;
                have_free = 1;
            }
            continue;
        }

        if (entry->generation != cache->generation) {
            entry->valid = 0u;
            ++cache->stats.invalid_drops;
            if (!have_free) {
                free_way = way;
                have_free = 1;
            }
            continue;
        }

        if (t39_var_cache_entry_matches(entry, hash, name, name_len)) {
            entry->guest_var_va = guest_var_va;
            cache->lru_way[set_index] = (uint8_t)(1u - way);
            return 1;
        }
    }

    if (have_free) {
        victim_way = free_way;
    } else {
        victim_way = (uint32_t)cache->lru_way[set_index];
        if (victim_way >= (uint32_t)T39_VAR_CACHE_WAYS)
            victim_way = 0u;
        ++cache->stats.evictions;
    }

    victim = &cache->entries[set_index][victim_way];
    memset(victim, 0, sizeof(*victim));
    victim->hash = hash;
    victim->guest_var_va = guest_var_va;
    victim->generation = cache->generation;
    victim->name_len = (uint32_t)name_len;
    victim->valid = 1u;
    memcpy(victim->name, name, name_len);
    victim->name[name_len] = '\0';
    cache->lru_way[set_index] = (uint8_t)(1u - victim_way);
    return 1;
}

void t39_var_cache_get_stats(const T39VarCache *cache,
                             T39VarCacheStats *out_stats)
{
    if (out_stats == NULL)
        return;
    if (cache == NULL) {
        memset(out_stats, 0, sizeof(*out_stats));
        return;
    }
    *out_stats = cache->stats;
}
