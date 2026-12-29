/* PLANB T27 decoded-BGRA image cache + async prefetch queue.
 *
 * Standalone, pure-C11 module.  The cache is keyed by the exact immutable
 * source identity (source_hash64, src_len, generation), stores exact BGRA
 * geometry (width, height, stride, format) and pixels, and enforces a hard
 * 64 MiB default/maximum payload cap with LRU eviction.  A bounded background
 * ring drives a caller-supplied decoder callback with private copies of the
 * submitted source bytes, so decoding never touches guest memory directly.
 *
 * Thread-safety: all cache and prefetch entry points are safe to call from
 * multiple threads.  The T27ImgCache handle itself must stay alive while used;
 * call t27_img_cache_destroy() only after other users have stopped using it.
 */
#ifndef B04_T27_IMG_PREFETCH_H
#define B04_T27_IMG_PREFETCH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Hard payload ceiling; a cache cannot be configured above this value. */
#define T27_IMG_CACHE_MAX_BYTES (64ull * 1024ull * 1024ull)
#define T27_IMG_PREFETCH_DEFAULT_RING 16u
#define T27_IMG_PREFETCH_MAX_RING 64u
#define T27_IMG_FORMAT_BGRA8888 1u

typedef struct T27ImgCache T27ImgCache;

typedef enum {
    T27_IMG_OK = 0,
    T27_IMG_MISS,
    T27_IMG_INVALID_ARGUMENT,
    T27_IMG_NO_MEMORY,
    T27_IMG_OVER_LIMIT,
    T27_IMG_STALE_GENERATION,
    T27_IMG_QUEUE_FULL,
    T27_IMG_ALREADY_CACHED,
    T27_IMG_ALREADY_PENDING,
    T27_IMG_STOPPED
} T27ImgStatus;

typedef struct {
    uint64_t source_hash64;
    uint32_t src_len;
    uint32_t generation;
} T27ImgKey;

/* Exact decoded BGRA frame.  `stride` is bytes per row and must be at least
 * width * 4; `pixels` holds stride * height bytes (including row padding). */
typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t format;
    uint8_t *pixels;
} T27ImgFrame;

/* Decoder callback run on the single background worker.
 * - `source` is a private cache-owned copy of the submitted bytes.
 * - Return nonzero on success and fill `out` with exact BGRA geometry and a
 *   malloc-allocated `pixels` buffer.  On nonzero return the cache always
 *   takes ownership of `out->pixels` (freeing it if the result is stale,
 *   stopped, oversized, or otherwise rejected).
 * - Return 0 on failure; `out` is then ignored and the callback retains
 *   ownership of anything it allocated. */
typedef int (*T27ImgDecodeFn)(void *user,
                              const T27ImgKey *key,
                              const uint8_t *source,
                              size_t source_len,
                              T27ImgFrame *out);

typedef struct {
    uint64_t max_bytes;       /* 0 => T27_IMG_CACHE_MAX_BYTES (64 MiB) */
    uint32_t ring_capacity;   /* 0 => T27_IMG_PREFETCH_DEFAULT_RING */
    uint32_t generation;      /* initial generation */
    T27ImgDecodeFn decode;
    void *decode_user;
} T27ImgCacheConfig;

typedef struct {
    uint64_t budget_bytes;
    uint64_t bytes_used;
    uint64_t peak_bytes;
    uint64_t entry_count;
    uint64_t lookups;
    uint64_t hits;
    uint64_t misses;
    uint64_t stale_lookups;
    uint64_t inserts;
    uint64_t replacements;
    uint64_t evictions;
    uint64_t invalidations;
    uint64_t prefetch_submitted;
    uint64_t prefetch_decoded;
    uint64_t prefetch_failed;
    uint64_t prefetch_cancelled;
    uint64_t prefetch_rejected;
} T27ImgCacheStats;

/* Create a cache and its background worker.  Returns NULL on invalid config
 * (including max_bytes > 64 MiB, null decoder, or bad ring capacity) or on
 * allocation/thread startup failure. */
T27ImgCache *t27_img_cache_create(const T27ImgCacheConfig *config);

/* Cancel queued prefetch work, wait for any in-flight callback to return,
 * join the worker, and clear all cached frames.  Idempotent and safe to call
 * concurrently.  Must not be called from inside the decoder callback. */
T27ImgStatus t27_img_cache_shutdown(T27ImgCache *cache);

/* Calls shutdown (if needed), destroys synchronization objects and frees the
 * handle.  Safe with NULL. */
void t27_img_cache_destroy(T27ImgCache *cache);

/* Free a frame's pixels and zero the descriptor.  Safe with NULL. */
void t27_img_frame_release(T27ImgFrame *frame);

/* Advance/change the cache generation.  All cached entries and queued jobs
 * whose generation differs are dropped immediately; an in-flight decode is
 * discarded when it returns.  Cached and queued results must match the new
 * generation to be accepted. */
T27ImgStatus t27_img_cache_set_generation(T27ImgCache *cache,
                                          uint32_t generation);

/* Copy `frame->pixels` into the cache under `key`, evicting LRU entries until
 * the payload cap is respected.  The caller keeps ownership of its buffer.
 * Rejecting an entry never leaves the cache over budget. */
T27ImgStatus t27_img_cache_insert(T27ImgCache *cache, const T27ImgKey *key,
                                  const T27ImgFrame *frame);

/* On a hit, allocate a fresh BGRA copy in `*out` and mark the entry MRU.  The
 * caller releases it with t27_img_frame_release().  On miss/error `*out` is
 * zeroed.  Stale-generation keys return T27_IMG_STALE_GENERATION. */
T27ImgStatus t27_img_cache_lookup(T27ImgCache *cache, const T27ImgKey *key,
                                  T27ImgFrame *out);

/* Drop every cached frame without changing generation, queue state, or
 * cumulative statistics. */
void t27_img_cache_clear(T27ImgCache *cache);

/* Copy `source_len` bytes privately and enqueue a prefetch for `key`.
 * Non-blocking: returns T27_IMG_QUEUE_FULL when the bounded ring (including
 * the in-flight callback) is full, T27_IMG_ALREADY_CACHED /
 * T27_IMG_ALREADY_PENDING for duplicate work, and T27_IMG_STALE_GENERATION
 * when key->generation does not match the cache. */
T27ImgStatus t27_img_prefetch_submit(T27ImgCache *cache, const T27ImgKey *key,
                                     const uint8_t *source, size_t source_len);

/* Wait until every submitted prefetch has finished and the worker is idle.
 * Returns T27_IMG_STOPPED if the cache is shutting down. */
T27ImgStatus t27_img_prefetch_flush(T27ImgCache *cache);

/* Snapshot cache and worker counters.  Safe with NULL (leaves output zeroed). */
void t27_img_cache_stats(T27ImgCache *cache, T27ImgCacheStats *out);

#ifdef __cplusplus
}
#endif

#endif /* B04_T27_IMG_PREFETCH_H */
