/* PLANB T27 decoded-BGRA LRU cache and bounded async prefetch worker. */
#include "t27_img_prefetch.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
/* MSVC exposes <threads.h> only in C11 mode; the shared host build uses the
 * default C mode, where _Noreturn is not yet a keyword. */
#if defined(_MSC_VER) && !defined(__cplusplus) && \
    (!defined(__STDC_VERSION__) || __STDC_VERSION__ < 201112L)
#define _Noreturn __declspec(noreturn)
#endif
#include <threads.h>

#define T27_IMG_BUCKETS 256u

typedef struct T27ImgEntry {
    struct T27ImgEntry *hash_next;
    struct T27ImgEntry *lru_prev;
    struct T27ImgEntry *lru_next;
    T27ImgKey key;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t format;
    uint64_t bytes;
    uint8_t *pixels;
} T27ImgEntry;

typedef struct {
    T27ImgKey key;
    uint8_t *source;
    size_t source_len;
} T27ImgJob;

struct T27ImgCache {
    mtx_t mutex;
    cnd_t state_cv;
    thrd_t worker;
    int worker_started;
    int worker_joined;
    int joining;
    int stopped;
    int inflight_active;
    T27ImgKey inflight_key;
    T27ImgDecodeFn decode;
    void *decode_user;
    uint32_t generation;
    uint32_t ring_capacity;
    uint64_t max_bytes;
    T27ImgEntry *buckets[T27_IMG_BUCKETS];
    T27ImgEntry *lru_head;
    T27ImgEntry *lru_tail;
    T27ImgJob *ring;
    uint32_t ring_head;
    uint32_t ring_tail;
    uint32_t ring_count;
    T27ImgCacheStats stats;
};

static uint64_t t27_mix64(uint64_t x)
{
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebull;
    x ^= x >> 31;
    return x;
}

static size_t t27_bucket_index(const T27ImgKey *key)
{
    uint64_t h = key->source_hash64 ^
                 ((uint64_t)key->src_len << 32) ^
                 (uint64_t)key->generation;
    return (size_t)(t27_mix64(h) & (uint64_t)(T27_IMG_BUCKETS - 1u));
}

static int t27_key_equal(const T27ImgKey *a, const T27ImgKey *b)
{
    return a->source_hash64 == b->source_hash64 &&
           a->src_len == b->src_len &&
           a->generation == b->generation;
}

static T27ImgStatus t27_validate_frame(uint32_t width, uint32_t height,
                                       uint32_t stride, uint32_t format,
                                       const uint8_t *pixels,
                                       uint64_t max_bytes, uint64_t *bytes_out)
{
    uint64_t bytes;
    if (pixels == NULL || format != T27_IMG_FORMAT_BGRA8888 ||
        width == 0u || height == 0u)
        return T27_IMG_INVALID_ARGUMENT;
    if ((uint64_t)width * 4ull > (uint64_t)stride)
        return T27_IMG_INVALID_ARGUMENT;
    bytes = (uint64_t)stride * (uint64_t)height;
    if (bytes == 0ull || bytes > (uint64_t)SIZE_MAX)
        return T27_IMG_OVER_LIMIT;
    if (bytes > max_bytes)
        return T27_IMG_OVER_LIMIT;
    *bytes_out = bytes;
    return T27_IMG_OK;
}

static T27ImgEntry *t27_find_locked(T27ImgCache *cache, const T27ImgKey *key)
{
    T27ImgEntry *entry = cache->buckets[t27_bucket_index(key)];
    while (entry != NULL) {
        if (t27_key_equal(&entry->key, key))
            return entry;
        entry = entry->hash_next;
    }
    return NULL;
}

static void t27_lru_unlink(T27ImgCache *cache, T27ImgEntry *entry)
{
    if (entry->lru_prev != NULL)
        entry->lru_prev->lru_next = entry->lru_next;
    else
        cache->lru_head = entry->lru_next;
    if (entry->lru_next != NULL)
        entry->lru_next->lru_prev = entry->lru_prev;
    else
        cache->lru_tail = entry->lru_prev;
    entry->lru_prev = NULL;
    entry->lru_next = NULL;
}

static void t27_lru_push_front(T27ImgCache *cache, T27ImgEntry *entry)
{
    entry->lru_prev = NULL;
    entry->lru_next = cache->lru_head;
    if (cache->lru_head != NULL)
        cache->lru_head->lru_prev = entry;
    else
        cache->lru_tail = entry;
    cache->lru_head = entry;
}

static void t27_hash_unlink(T27ImgCache *cache, T27ImgEntry *entry)
{
    size_t bucket = t27_bucket_index(&entry->key);
    T27ImgEntry **link = &cache->buckets[bucket];
    while (*link != NULL) {
        if (*link == entry) {
            *link = entry->hash_next;
            entry->hash_next = NULL;
            return;
        }
        link = &(*link)->hash_next;
    }
}

static void t27_clear_entries_locked(T27ImgCache *cache)
{
    while (cache->lru_tail != NULL) {
        T27ImgEntry *entry = cache->lru_tail;
        t27_lru_unlink(cache, entry);
        t27_hash_unlink(cache, entry);
        free(entry->pixels);
        free(entry);
    }
    cache->lru_head = NULL;
    cache->lru_tail = NULL;
    cache->stats.bytes_used = 0ull;
    cache->stats.entry_count = 0ull;
}

static void t27_purge_generation_locked(T27ImgCache *cache, uint32_t generation)
{
    uint32_t bucket;
    for (bucket = 0u; bucket < T27_IMG_BUCKETS; ++bucket) {
        T27ImgEntry **link = &cache->buckets[bucket];
        while (*link != NULL) {
            T27ImgEntry *entry = *link;
            if (entry->key.generation != generation) {
                *link = entry->hash_next;
                t27_lru_unlink(cache, entry);
                if (cache->stats.bytes_used >= entry->bytes)
                    cache->stats.bytes_used -= entry->bytes;
                else
                    cache->stats.bytes_used = 0ull;
                if (cache->stats.entry_count > 0ull)
                    cache->stats.entry_count--;
                cache->stats.invalidations++;
                free(entry->pixels);
                free(entry);
            } else {
                link = &entry->hash_next;
            }
        }
    }
}

static void t27_purge_all_jobs_locked(T27ImgCache *cache)
{
    uint32_t i;
    for (i = 0u; i < cache->ring_count; ++i) {
        T27ImgJob *job = &cache->ring[(cache->ring_head + i) %
                                      cache->ring_capacity];
        free(job->source);
        job->source = NULL;
        cache->stats.prefetch_cancelled++;
    }
    if (cache->ring != NULL)
        memset(cache->ring, 0,
               (size_t)cache->ring_capacity * sizeof(*cache->ring));
    cache->ring_head = 0u;
    cache->ring_tail = 0u;
    cache->ring_count = 0u;
}

static void t27_purge_stale_jobs_locked(T27ImgCache *cache,
                                        uint32_t generation)
{
    uint32_t capacity = cache->ring_capacity;
    uint32_t count = cache->ring_count;
    uint32_t kept = 0u;
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        T27ImgJob job = cache->ring[(cache->ring_head + i) % capacity];
        if (job.key.generation == generation) {
            cache->ring[(cache->ring_head + kept) % capacity] = job;
            kept++;
        } else {
            free(job.source);
            cache->stats.prefetch_cancelled++;
        }
    }
    for (i = kept; i < count; ++i)
        memset(&cache->ring[(cache->ring_head + i) % capacity], 0,
               sizeof(T27ImgJob));
    cache->ring_tail = (cache->ring_head + kept) % capacity;
    cache->ring_count = kept;
}

/* Always consumes `pixels` (frees it on every failure path). */
static T27ImgStatus t27_insert_owned_locked(T27ImgCache *cache,
                                            const T27ImgKey *key,
                                            uint32_t width, uint32_t height,
                                            uint32_t stride, uint32_t format,
                                            uint8_t *pixels)
{
    T27ImgEntry *node;
    T27ImgEntry *existing;
    T27ImgStatus status;
    uint64_t bytes = 0ull;
    size_t bucket;

    if (cache->stopped) {
        free(pixels);
        return T27_IMG_STOPPED;
    }
    if (key->generation != cache->generation) {
        free(pixels);
        return T27_IMG_STALE_GENERATION;
    }
    status = t27_validate_frame(width, height, stride, format, pixels,
                                cache->max_bytes, &bytes);
    if (status != T27_IMG_OK) {
        free(pixels);
        return status;
    }
    node = (T27ImgEntry *)malloc(sizeof(*node));
    if (node == NULL) {
        free(pixels);
        return T27_IMG_NO_MEMORY;
    }
    memset(node, 0, sizeof(*node));
    node->key = *key;
    node->width = width;
    node->height = height;
    node->stride = stride;
    node->format = format;
    node->bytes = bytes;
    node->pixels = pixels;

    existing = t27_find_locked(cache, key);
    if (existing != NULL) {
        t27_lru_unlink(cache, existing);
        t27_hash_unlink(cache, existing);
        cache->stats.bytes_used -= existing->bytes;
        cache->stats.entry_count--;
        free(existing->pixels);
        free(existing);
        cache->stats.replacements++;
    }

    while (cache->stats.bytes_used + bytes > cache->max_bytes &&
           cache->lru_tail != NULL) {
        T27ImgEntry *victim = cache->lru_tail;
        t27_lru_unlink(cache, victim);
        t27_hash_unlink(cache, victim);
        cache->stats.bytes_used -= victim->bytes;
        cache->stats.entry_count--;
        cache->stats.evictions++;
        free(victim->pixels);
        free(victim);
    }
    if (cache->stats.bytes_used + bytes > cache->max_bytes) {
        free(node->pixels);
        free(node);
        return T27_IMG_OVER_LIMIT;
    }

    bucket = t27_bucket_index(key);
    node->hash_next = cache->buckets[bucket];
    cache->buckets[bucket] = node;
    t27_lru_push_front(cache, node);
    cache->stats.bytes_used += bytes;
    cache->stats.entry_count++;
    cache->stats.inserts++;
    if (cache->stats.bytes_used > cache->stats.peak_bytes)
        cache->stats.peak_bytes = cache->stats.bytes_used;
    return T27_IMG_OK;
}

static int t27_job_pending_locked(T27ImgCache *cache, const T27ImgKey *key)
{
    uint32_t i;
    if (cache->inflight_active &&
        t27_key_equal(&cache->inflight_key, key))
        return 1;
    for (i = 0u; i < cache->ring_count; ++i) {
        const T27ImgJob *job = &cache->ring[(cache->ring_head + i) %
                                            cache->ring_capacity];
        if (t27_key_equal(&job->key, key))
            return 1;
    }
    return 0;
}

static int t27_worker_main(void *arg)
{
    T27ImgCache *cache = (T27ImgCache *)arg;
    for (;;) {
        T27ImgJob job;
        T27ImgFrame frame;
        int decoded;
        int stop_after;

        (void)mtx_lock(&cache->mutex);
        while (!cache->stopped && cache->ring_count == 0u)
            (void)cnd_wait(&cache->state_cv, &cache->mutex);
        if (cache->stopped) {
            (void)mtx_unlock(&cache->mutex);
            break;
        }
        job = cache->ring[cache->ring_head];
        memset(&cache->ring[cache->ring_head], 0, sizeof(T27ImgJob));
        cache->ring_head = (cache->ring_head + 1u) % cache->ring_capacity;
        cache->ring_count--;
        cache->inflight_active = 1;
        cache->inflight_key = job.key;
        (void)cnd_broadcast(&cache->state_cv);
        (void)mtx_unlock(&cache->mutex);

        memset(&frame, 0, sizeof(frame));
        decoded = cache->decode(cache->decode_user, &job.key, job.source,
                                job.source_len, &frame);

        (void)mtx_lock(&cache->mutex);
        cache->inflight_active = 0;
        memset(&cache->inflight_key, 0, sizeof(cache->inflight_key));
        if (!decoded) {
            cache->stats.prefetch_failed++;
        } else if (cache->stopped || job.key.generation != cache->generation) {
            cache->stats.prefetch_cancelled++;
            free(frame.pixels);
        } else {
            T27ImgStatus status = t27_insert_owned_locked(
                cache, &job.key, frame.width, frame.height, frame.stride,
                frame.format, frame.pixels);
            if (status == T27_IMG_OK)
                cache->stats.prefetch_decoded++;
            else if (status == T27_IMG_STALE_GENERATION)
                cache->stats.prefetch_cancelled++;
            else
                cache->stats.prefetch_failed++;
        }
        free(job.source);
        stop_after = cache->stopped;
        (void)cnd_broadcast(&cache->state_cv);
        (void)mtx_unlock(&cache->mutex);
        if (stop_after)
            break;
    }
    return 0;
}

T27ImgCache *t27_img_cache_create(const T27ImgCacheConfig *config)
{
    T27ImgCache *cache;
    uint64_t max_bytes;
    uint32_t ring_capacity;

    if (config == NULL || config->decode == NULL)
        return NULL;
    max_bytes = config->max_bytes == 0ull ? T27_IMG_CACHE_MAX_BYTES :
                                            config->max_bytes;
    if (max_bytes > T27_IMG_CACHE_MAX_BYTES)
        return NULL;
    ring_capacity = config->ring_capacity == 0u ?
                    T27_IMG_PREFETCH_DEFAULT_RING : config->ring_capacity;
    if (ring_capacity == 0u || ring_capacity > T27_IMG_PREFETCH_MAX_RING)
        return NULL;

    cache = (T27ImgCache *)calloc(1u, sizeof(*cache));
    if (cache == NULL)
        return NULL;
    cache->ring = (T27ImgJob *)calloc((size_t)ring_capacity,
                                      sizeof(*cache->ring));
    if (cache->ring == NULL) {
        free(cache);
        return NULL;
    }
    if (mtx_init(&cache->mutex, mtx_plain) != thrd_success) {
        free(cache->ring);
        free(cache);
        return NULL;
    }
    if (cnd_init(&cache->state_cv) != thrd_success) {
        mtx_destroy(&cache->mutex);
        free(cache->ring);
        free(cache);
        return NULL;
    }
    cache->decode = config->decode;
    cache->decode_user = config->decode_user;
    cache->generation = config->generation;
    cache->ring_capacity = ring_capacity;
    cache->max_bytes = max_bytes;
    cache->stats.budget_bytes = max_bytes;
    if (thrd_create(&cache->worker, t27_worker_main, cache) != thrd_success) {
        cnd_destroy(&cache->state_cv);
        mtx_destroy(&cache->mutex);
        free(cache->ring);
        free(cache);
        return NULL;
    }
    cache->worker_started = 1;
    return cache;
}

T27ImgStatus t27_img_cache_shutdown(T27ImgCache *cache)
{
    int do_join = 0;
    int worker_result = 0;

    if (cache == NULL)
        return T27_IMG_INVALID_ARGUMENT;

    (void)mtx_lock(&cache->mutex);
    if (!cache->stopped) {
        cache->stopped = 1;
        t27_purge_all_jobs_locked(cache);
        cache->joining = 1;
        (void)cnd_broadcast(&cache->state_cv);
        do_join = 1;
    } else if (cache->joining) {
        while (cache->joining)
            (void)cnd_wait(&cache->state_cv, &cache->mutex);
    }
    (void)mtx_unlock(&cache->mutex);

    if (do_join) {
        if (cache->worker_started) {
            (void)thrd_join(cache->worker, &worker_result);
            (void)worker_result;
        }
        (void)mtx_lock(&cache->mutex);
        cache->worker_joined = 1;
        cache->joining = 0;
        (void)cnd_broadcast(&cache->state_cv);
        (void)mtx_unlock(&cache->mutex);
    }

    (void)mtx_lock(&cache->mutex);
    t27_clear_entries_locked(cache);
    (void)mtx_unlock(&cache->mutex);
    return T27_IMG_OK;
}

void t27_img_cache_destroy(T27ImgCache *cache)
{
    if (cache == NULL)
        return;
    (void)t27_img_cache_shutdown(cache);
    cnd_destroy(&cache->state_cv);
    mtx_destroy(&cache->mutex);
    free(cache->ring);
    free(cache);
}

void t27_img_frame_release(T27ImgFrame *frame)
{
    if (frame == NULL)
        return;
    free(frame->pixels);
    memset(frame, 0, sizeof(*frame));
}

T27ImgStatus t27_img_cache_set_generation(T27ImgCache *cache,
                                          uint32_t generation)
{
    if (cache == NULL)
        return T27_IMG_INVALID_ARGUMENT;
    (void)mtx_lock(&cache->mutex);
    if (cache->stopped) {
        (void)mtx_unlock(&cache->mutex);
        return T27_IMG_STOPPED;
    }
    if (cache->generation != generation) {
        cache->generation = generation;
        t27_purge_generation_locked(cache, generation);
        t27_purge_stale_jobs_locked(cache, generation);
        (void)cnd_broadcast(&cache->state_cv);
    }
    (void)mtx_unlock(&cache->mutex);
    return T27_IMG_OK;
}

T27ImgStatus t27_img_cache_insert(T27ImgCache *cache, const T27ImgKey *key,
                                  const T27ImgFrame *frame)
{
    T27ImgStatus status;
    uint64_t bytes = 0ull;
    uint8_t *copy;

    if (cache == NULL || key == NULL || frame == NULL)
        return T27_IMG_INVALID_ARGUMENT;
    status = t27_validate_frame(frame->width, frame->height, frame->stride,
                                frame->format, frame->pixels, cache->max_bytes,
                                &bytes);
    if (status != T27_IMG_OK)
        return status;
    copy = (uint8_t *)malloc((size_t)bytes);
    if (copy == NULL)
        return T27_IMG_NO_MEMORY;
    memcpy(copy, frame->pixels, (size_t)bytes);

    (void)mtx_lock(&cache->mutex);
    status = t27_insert_owned_locked(cache, key, frame->width, frame->height,
                                     frame->stride, frame->format, copy);
    (void)mtx_unlock(&cache->mutex);
    return status;
}

T27ImgStatus t27_img_cache_lookup(T27ImgCache *cache, const T27ImgKey *key,
                                  T27ImgFrame *out)
{
    T27ImgEntry *entry;
    uint8_t *copy;

    if (out != NULL)
        memset(out, 0, sizeof(*out));
    if (cache == NULL || key == NULL || out == NULL)
        return T27_IMG_INVALID_ARGUMENT;

    (void)mtx_lock(&cache->mutex);
    if (cache->stopped) {
        (void)mtx_unlock(&cache->mutex);
        return T27_IMG_STOPPED;
    }
    cache->stats.lookups++;
    if (key->generation != cache->generation) {
        cache->stats.stale_lookups++;
        cache->stats.misses++;
        (void)mtx_unlock(&cache->mutex);
        return T27_IMG_STALE_GENERATION;
    }
    entry = t27_find_locked(cache, key);
    if (entry == NULL) {
        cache->stats.misses++;
        (void)mtx_unlock(&cache->mutex);
        return T27_IMG_MISS;
    }
    copy = (uint8_t *)malloc((size_t)entry->bytes);
    if (copy == NULL) {
        (void)mtx_unlock(&cache->mutex);
        return T27_IMG_NO_MEMORY;
    }
    memcpy(copy, entry->pixels, (size_t)entry->bytes);
    out->width = entry->width;
    out->height = entry->height;
    out->stride = entry->stride;
    out->format = entry->format;
    out->pixels = copy;
    t27_lru_unlink(cache, entry);
    t27_lru_push_front(cache, entry);
    cache->stats.hits++;
    (void)mtx_unlock(&cache->mutex);
    return T27_IMG_OK;
}

void t27_img_cache_clear(T27ImgCache *cache)
{
    if (cache == NULL)
        return;
    (void)mtx_lock(&cache->mutex);
    t27_clear_entries_locked(cache);
    (void)mtx_unlock(&cache->mutex);
}

T27ImgStatus t27_img_prefetch_submit(T27ImgCache *cache, const T27ImgKey *key,
                                     const uint8_t *source, size_t source_len)
{
    uint8_t *copy;
    T27ImgStatus status = T27_IMG_OK;

    if (cache == NULL || key == NULL || source == NULL ||
        source_len == 0u || source_len != (size_t)key->src_len)
        return T27_IMG_INVALID_ARGUMENT;
    copy = (uint8_t *)malloc(source_len);
    if (copy == NULL)
        return T27_IMG_NO_MEMORY;
    memcpy(copy, source, source_len);

    (void)mtx_lock(&cache->mutex);
    if (cache->stopped) {
        cache->stats.prefetch_rejected++;
        status = T27_IMG_STOPPED;
    } else if (key->generation != cache->generation) {
        cache->stats.prefetch_rejected++;
        status = T27_IMG_STALE_GENERATION;
    } else if (t27_find_locked(cache, key) != NULL) {
        cache->stats.prefetch_rejected++;
        status = T27_IMG_ALREADY_CACHED;
    } else if (t27_job_pending_locked(cache, key)) {
        cache->stats.prefetch_rejected++;
        status = T27_IMG_ALREADY_PENDING;
    } else if (cache->ring_count + (cache->inflight_active ? 1u : 0u) >=
               cache->ring_capacity) {
        cache->stats.prefetch_rejected++;
        status = T27_IMG_QUEUE_FULL;
    } else {
        T27ImgJob *job = &cache->ring[cache->ring_tail];
        job->key = *key;
        job->source = copy;
        job->source_len = source_len;
        cache->ring_tail = (cache->ring_tail + 1u) % cache->ring_capacity;
        cache->ring_count++;
        cache->stats.prefetch_submitted++;
        copy = NULL;
        (void)cnd_signal(&cache->state_cv);
    }
    (void)mtx_unlock(&cache->mutex);
    free(copy);
    return status;
}

T27ImgStatus t27_img_prefetch_flush(T27ImgCache *cache)
{
    T27ImgStatus status;

    if (cache == NULL)
        return T27_IMG_INVALID_ARGUMENT;
    (void)mtx_lock(&cache->mutex);
    while (!cache->stopped &&
           (cache->ring_count != 0u || cache->inflight_active))
        (void)cnd_wait(&cache->state_cv, &cache->mutex);
    status = cache->stopped ? T27_IMG_STOPPED : T27_IMG_OK;
    (void)mtx_unlock(&cache->mutex);
    return status;
}

void t27_img_cache_stats(T27ImgCache *cache, T27ImgCacheStats *out)
{
    if (out == NULL)
        return;
    memset(out, 0, sizeof(*out));
    if (cache == NULL)
        return;
    (void)mtx_lock(&cache->mutex);
    *out = cache->stats;
    (void)mtx_unlock(&cache->mutex);
}
