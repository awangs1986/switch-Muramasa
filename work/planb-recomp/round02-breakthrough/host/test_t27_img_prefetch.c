/* Unit, LRU, generation, prefetch, shutdown and concurrency tests for
 * t27_img_prefetch. */
#if defined(_MSC_VER) && defined(_DEBUG)
#define _CRTDBG_MAP_ALLOC
#endif

#include "t27_img_prefetch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>
#include <time.h>

#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif

static unsigned long g_assertions;

static void check_impl(int ok, const char *expr, const char *file, int line)
{
    g_assertions++;
    if (!ok) {
        fprintf(stderr, "T27_IMG_PREFETCH_TEST FAIL %s:%d: %s\n",
                file, line, expr);
        exit(1);
    }
}

#define CHECK(cond) check_impl((cond) ? 1 : 0, #cond, __FILE__, __LINE__)

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void fill_pattern(uint8_t *pixels, uint32_t seed, uint32_t width,
                         uint32_t height, uint32_t stride)
{
    uint32_t y;
    uint32_t x;
    size_t row_bytes = (size_t)width * 4u;
    for (y = 0u; y < height; ++y) {
        for (x = 0u; x < stride; ++x) {
            uint32_t v = seed * 2654435761u + y * 2246822519u +
                         x * 3266489917u;
            v ^= v >> 15;
            pixels[(size_t)y * stride + x] = (uint8_t)(v ^ (v >> 8));
            if ((size_t)x >= row_bytes)
                pixels[(size_t)y * stride + x] ^= 0xa5u;
        }
    }
    if (width > 0u && height > 0u) {
        /* Canonical BGRA byte order check sample. */
        pixels[0] = 0x12u;
        pixels[1] = 0x34u;
        pixels[2] = 0x56u;
        pixels[3] = 0x78u;
    }
}

static T27ImgFrame make_frame(uint32_t seed, uint32_t width, uint32_t height,
                              uint32_t stride)
{
    T27ImgFrame frame;
    size_t bytes = (size_t)stride * (size_t)height;
    memset(&frame, 0, sizeof(frame));
    frame.pixels = (uint8_t *)malloc(bytes);
    if (frame.pixels == NULL) {
        fprintf(stderr, "test frame allocation failed\n");
        exit(1);
    }
    fill_pattern(frame.pixels, seed, width, height, stride);
    frame.width = width;
    frame.height = height;
    frame.stride = stride;
    frame.format = T27_IMG_FORMAT_BGRA8888;
    return frame;
}

static T27ImgKey make_key(uint64_t hash, uint32_t len, uint32_t generation)
{
    T27ImgKey key;
    key.source_hash64 = hash;
    key.src_len = len;
    key.generation = generation;
    return key;
}

static int frames_equal(const T27ImgFrame *a, const T27ImgFrame *b)
{
    size_t bytes;
    if (a->width != b->width || a->height != b->height ||
        a->stride != b->stride || a->format != b->format)
        return 0;
    bytes = (size_t)a->stride * (size_t)a->height;
    return memcmp(a->pixels, b->pixels, bytes) == 0;
}

typedef enum {
    DEC_NORMAL = 0,
    DEC_FAIL,
    DEC_OVERSIZE
} DecodeMode;

typedef struct {
    mtx_t lock;
    cnd_t cv;
    int block;
    int release;
    int entered;
    int mode;
    uint64_t calls;
    uint64_t finished;
    uint8_t captured[128];
    size_t captured_len;
    int len_mismatch;
    T27ImgKey captured_key;
    int have_key;
} DecodeCtx;

static void ctx_init(DecodeCtx *ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    CHECK(mtx_init(&ctx->lock, mtx_plain) == thrd_success);
    CHECK(cnd_init(&ctx->cv) == thrd_success);
    ctx->mode = DEC_NORMAL;
}

static void ctx_destroy(DecodeCtx *ctx)
{
    cnd_destroy(&ctx->cv);
    mtx_destroy(&ctx->lock);
}

static void ctx_arm_block(DecodeCtx *ctx)
{
    (void)mtx_lock(&ctx->lock);
    ctx->block = 1;
    ctx->release = 0;
    ctx->entered = 0;
    ctx->mode = DEC_NORMAL;
    (void)mtx_unlock(&ctx->lock);
}

static void ctx_wait_entered(DecodeCtx *ctx)
{
    (void)mtx_lock(&ctx->lock);
    while (ctx->entered == 0)
        (void)cnd_wait(&ctx->cv, &ctx->lock);
    (void)mtx_unlock(&ctx->lock);
}

static void ctx_release(DecodeCtx *ctx)
{
    (void)mtx_lock(&ctx->lock);
    ctx->release = 1;
    (void)cnd_broadcast(&ctx->cv);
    (void)mtx_unlock(&ctx->lock);
}

static void ctx_set_mode(DecodeCtx *ctx, int mode)
{
    (void)mtx_lock(&ctx->lock);
    ctx->mode = mode;
    (void)mtx_unlock(&ctx->lock);
}

static size_t make_source(uint8_t *buf, size_t len, uint32_t width,
                          uint32_t height, uint32_t stride, uint32_t seed)
{
    size_t i;
    wr32(buf, width);
    wr32(buf + 4, height);
    wr32(buf + 8, stride);
    wr32(buf + 12, seed);
    for (i = 16u; i < len; ++i)
        buf[i] = (uint8_t)(seed * 31u + (uint32_t)i * 17u +
                           (uint32_t)(i >> 1));
    return len;
}

static int decode_source(const uint8_t *source, size_t source_len,
                         T27ImgFrame *out)
{
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t seed;
    uint64_t bytes;
    uint64_t hash;
    size_t i;
    uint8_t *pixels;
    uint32_t mixed_seed;

    if (source_len < 16u)
        return 0;
    width = rd32(source);
    height = rd32(source + 4);
    stride = rd32(source + 8);
    seed = rd32(source + 12);
    if (width == 0u || height == 0u ||
        (uint64_t)width * 4ull > (uint64_t)stride)
        return 0;
    bytes = (uint64_t)stride * (uint64_t)height;
    if (bytes == 0ull || bytes > (uint64_t)SIZE_MAX)
        return 0;
    hash = 1469598103934665603ull;
    for (i = 0u; i < source_len; ++i)
        hash = (hash ^ (uint64_t)source[i]) * 1099511628211ull;
    mixed_seed = seed ^ (uint32_t)hash ^ (uint32_t)(hash >> 32);
    pixels = (uint8_t *)malloc((size_t)bytes);
    if (pixels == NULL)
        return 0;
    fill_pattern(pixels, mixed_seed, width, height, stride);
    memset(out, 0, sizeof(*out));
    out->width = width;
    out->height = height;
    out->stride = stride;
    out->format = T27_IMG_FORMAT_BGRA8888;
    out->pixels = pixels;
    return 1;
}

static void ctx_mark_finished(DecodeCtx *ctx)
{
    (void)mtx_lock(&ctx->lock);
    ctx->finished++;
    (void)cnd_broadcast(&ctx->cv);
    (void)mtx_unlock(&ctx->lock);
}

static int test_decoder(void *user, const T27ImgKey *key,
                        const uint8_t *source, size_t source_len,
                        T27ImgFrame *out)
{
    DecodeCtx *ctx = (DecodeCtx *)user;
    int mode;
    size_t copy_len;

    (void)mtx_lock(&ctx->lock);
    ctx->calls++;
    if (!ctx->have_key) {
        ctx->captured_key = *key;
        ctx->have_key = 1;
    }
    if (source_len != (size_t)key->src_len)
        ctx->len_mismatch = 1;
    copy_len = source_len < sizeof(ctx->captured) ?
               source_len : sizeof(ctx->captured);
    memcpy(ctx->captured, source, copy_len);
    ctx->captured_len = copy_len;
    if (ctx->block) {
        ctx->entered++;
        (void)cnd_broadcast(&ctx->cv);
        while (!ctx->release)
            (void)cnd_wait(&ctx->cv, &ctx->lock);
    }
    mode = ctx->mode;
    (void)mtx_unlock(&ctx->lock);

    if (mode == DEC_FAIL) {
        ctx_mark_finished(ctx);
        return 0;
    }
    if (mode == DEC_OVERSIZE) {
        uint8_t *small = (uint8_t *)malloc(4u);
        if (small == NULL) {
            ctx_mark_finished(ctx);
            return 0;
        }
        memset(small, 0x5au, 4u);
        memset(out, 0, sizeof(*out));
        out->width = 8192u;
        out->height = 2049u;
        out->stride = 32768u;
        out->format = T27_IMG_FORMAT_BGRA8888;
        out->pixels = small;
        ctx_mark_finished(ctx);
        return 1;
    }
    if (!decode_source(source, source_len, out)) {
        ctx_mark_finished(ctx);
        return 0;
    }
    ctx_mark_finished(ctx);
    return 1;
}

static void test_config_and_invalid_args(void)
{
    DecodeCtx ctx;
    T27ImgCacheConfig cfg;
    T27ImgCache *cache;
    T27ImgCacheStats stats;
    T27ImgFrame frame;
    T27ImgKey key;
    T27ImgFrame out;
    uint8_t dummy = 0u;

    ctx_init(&ctx);
    memset(&cfg, 0, sizeof(cfg));
    cfg.decode = test_decoder;
    cfg.decode_user = &ctx;

    CHECK(t27_img_cache_create(NULL) == NULL);
    cfg.decode = NULL;
    CHECK(t27_img_cache_create(&cfg) == NULL);
    cfg.decode = test_decoder;
    cfg.max_bytes = T27_IMG_CACHE_MAX_BYTES + 1ull;
    CHECK(t27_img_cache_create(&cfg) == NULL);
    cfg.max_bytes = UINT64_MAX;
    CHECK(t27_img_cache_create(&cfg) == NULL);
    cfg.max_bytes = 0ull;
    cfg.ring_capacity = T27_IMG_PREFETCH_MAX_RING + 1u;
    CHECK(t27_img_cache_create(&cfg) == NULL);

    cfg.ring_capacity = 0u;
    cfg.generation = 1u;
    cache = t27_img_cache_create(&cfg);
    CHECK(cache != NULL);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.budget_bytes == T27_IMG_CACHE_MAX_BYTES);
    CHECK(stats.bytes_used == 0ull);
    CHECK(stats.peak_bytes == 0ull);
    CHECK(stats.entry_count == 0ull);

    CHECK(t27_img_cache_insert(NULL, NULL, NULL) == T27_IMG_INVALID_ARGUMENT);
    key = make_key(1u, 16u, 1u);
    CHECK(t27_img_cache_insert(cache, NULL, NULL) ==
          T27_IMG_INVALID_ARGUMENT);
    frame = make_frame(1u, 4u, 2u, 16u);
    CHECK(t27_img_cache_insert(cache, &key, NULL) ==
          T27_IMG_INVALID_ARGUMENT);
    frame.width = 0u;
    CHECK(t27_img_cache_insert(cache, &key, &frame) ==
          T27_IMG_INVALID_ARGUMENT);
    frame.width = 4u;
    frame.format = 99u;
    CHECK(t27_img_cache_insert(cache, &key, &frame) ==
          T27_IMG_INVALID_ARGUMENT);
    frame.format = T27_IMG_FORMAT_BGRA8888;
    frame.stride = 12u;
    CHECK(t27_img_cache_insert(cache, &key, &frame) ==
          T27_IMG_INVALID_ARGUMENT);
    frame.stride = 16u;
    {
        uint8_t *saved = frame.pixels;
        frame.pixels = NULL;
        CHECK(t27_img_cache_insert(cache, &key, &frame) ==
              T27_IMG_INVALID_ARGUMENT);
        frame.pixels = saved;
    }
    /* 8192*4 <= 32768, 32768*2049 > 64 MiB: rejected before copy. */
    {
        uint8_t *saved = frame.pixels;
        frame.width = 8192u;
        frame.height = 2049u;
        frame.stride = 32768u;
        frame.pixels = &dummy;
        CHECK(t27_img_cache_insert(cache, &key, &frame) ==
              T27_IMG_OVER_LIMIT);
        frame.pixels = saved;
        frame.width = 4u;
        frame.height = 2u;
        frame.stride = 16u;
    }

    memset(&out, 0xff, sizeof(out));
    CHECK(t27_img_cache_lookup(NULL, &key, &out) ==
          T27_IMG_INVALID_ARGUMENT);
    CHECK(out.pixels == NULL);
    CHECK(t27_img_cache_lookup(cache, NULL, &out) ==
          T27_IMG_INVALID_ARGUMENT);
    CHECK(t27_img_cache_lookup(cache, &key, NULL) ==
          T27_IMG_INVALID_ARGUMENT);
    CHECK(t27_img_cache_lookup(cache, &key, &out) == T27_IMG_MISS);
    CHECK(out.pixels == NULL);
    t27_img_frame_release(NULL);

    CHECK(t27_img_prefetch_submit(NULL, &key, &dummy, 1u) ==
          T27_IMG_INVALID_ARGUMENT);
    CHECK(t27_img_prefetch_submit(cache, NULL, &dummy, 1u) ==
          T27_IMG_INVALID_ARGUMENT);
    CHECK(t27_img_prefetch_submit(cache, &key, NULL, 16u) ==
          T27_IMG_INVALID_ARGUMENT);
    CHECK(t27_img_prefetch_submit(cache, &key, &dummy, 0u) ==
          T27_IMG_INVALID_ARGUMENT);
    CHECK(t27_img_prefetch_submit(cache, &key, &dummy, 15u) ==
          T27_IMG_INVALID_ARGUMENT);
    CHECK(t27_img_prefetch_flush(cache) == T27_IMG_OK);
    CHECK(t27_img_cache_set_generation(cache, 1u) == T27_IMG_OK);

    t27_img_frame_release(&frame);
    CHECK(t27_img_cache_shutdown(cache) == T27_IMG_OK);
    CHECK(t27_img_cache_shutdown(cache) == T27_IMG_OK);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.bytes_used == 0ull);
    CHECK(stats.entry_count == 0ull);
    CHECK(t27_img_cache_lookup(cache, &key, &out) == T27_IMG_STOPPED);
    CHECK(t27_img_cache_set_generation(cache, 2u) == T27_IMG_STOPPED);
    frame = make_frame(2u, 4u, 2u, 16u);
    CHECK(t27_img_cache_insert(cache, &key, &frame) == T27_IMG_STOPPED);
    CHECK(t27_img_prefetch_submit(cache, &key, &dummy, 16u) ==
          T27_IMG_STOPPED);
    CHECK(t27_img_prefetch_flush(cache) == T27_IMG_STOPPED);
    t27_img_frame_release(&frame);
    t27_img_cache_destroy(cache);
    t27_img_cache_destroy(NULL);
    t27_img_cache_stats(NULL, &stats);
    CHECK(stats.bytes_used == 0ull);
    t27_img_cache_stats(NULL, NULL);
    ctx_destroy(&ctx);
}

static void test_roundtrip(void)
{
    static const struct {
        uint32_t seed;
        uint32_t width;
        uint32_t height;
        uint32_t stride;
    } cases[] = {
        { 11u, 1u, 1u, 4u },
        { 22u, 3u, 2u, 16u },
        { 33u, 5u, 3u, 24u },
        { 44u, 17u, 9u, 72u },
        { 55u, 64u, 33u, 256u },
        { 66u, 7u, 5u, 28u }
    };
    DecodeCtx ctx;
    T27ImgCacheConfig cfg;
    T27ImgCache *cache;
    T27ImgCacheStats stats;
    size_t i;
    T27ImgKey first_key = { 0u, 0u, 0u };

    ctx_init(&ctx);
    memset(&cfg, 0, sizeof(cfg));
    cfg.max_bytes = 1024u * 1024u;
    cfg.ring_capacity = 4u;
    cfg.generation = 1u;
    cfg.decode = test_decoder;
    cfg.decode_user = &ctx;
    cache = t27_img_cache_create(&cfg);
    CHECK(cache != NULL);

    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        T27ImgFrame source = make_frame(cases[i].seed, cases[i].width,
                                        cases[i].height, cases[i].stride);
        T27ImgFrame expected = make_frame(cases[i].seed, cases[i].width,
                                          cases[i].height, cases[i].stride);
        T27ImgFrame got;
        T27ImgKey key = make_key(0x1000ull + (uint64_t)i * 17ull,
                                 (uint32_t)(16u + i), 1u);
        size_t bytes = (size_t)cases[i].stride * cases[i].height;
        CHECK(t27_img_cache_insert(cache, &key, &source) == T27_IMG_OK);
        source.pixels[0] ^= 0xffu;
        source.pixels[bytes - 1u] ^= 0x55u;
        CHECK(t27_img_cache_lookup(cache, &key, &got) == T27_IMG_OK);
        CHECK(frames_equal(&got, &expected));
        CHECK(got.pixels[0] == 0x12u);
        CHECK(got.pixels[1] == 0x34u);
        CHECK(got.pixels[2] == 0x56u);
        CHECK(got.pixels[3] == 0x78u);
        got.pixels[0] = 0xeeu;
        t27_img_frame_release(&got);
        CHECK(got.pixels == NULL);
        CHECK(t27_img_cache_lookup(cache, &key, &got) == T27_IMG_OK);
        CHECK(frames_equal(&got, &expected));
        t27_img_frame_release(&got);
        if (i == 0u)
            first_key = key;
        t27_img_frame_release(&source);
        t27_img_frame_release(&expected);
    }
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.entry_count == 6ull);
    CHECK(stats.inserts == 6ull);
    CHECK(stats.hits == 12ull);
    CHECK(stats.lookups == 12ull);
    CHECK(stats.bytes_used > 0ull);
    CHECK(stats.bytes_used == stats.peak_bytes);
    CHECK(first_key.generation == 1u);

    t27_img_cache_clear(cache);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.entry_count == 0ull);
    CHECK(stats.bytes_used == 0ull);
    CHECK(stats.inserts == 6ull);
    {
        T27ImgFrame out;
        CHECK(t27_img_cache_lookup(cache, &first_key, &out) == T27_IMG_MISS);
        CHECK(out.pixels == NULL);
    }
    t27_img_cache_destroy(cache);
    ctx_destroy(&ctx);
}

static void test_lru_and_cap(void)
{
    DecodeCtx ctx;
    T27ImgCacheConfig cfg;
    T27ImgCache *cache;
    T27ImgCacheStats stats;
    T27ImgFrame frames[6];
    T27ImgKey keys[6];
    T27ImgFrame got;
    uint32_t i;

    ctx_init(&ctx);
    memset(&cfg, 0, sizeof(cfg));
    cfg.max_bytes = 128u;
    cfg.ring_capacity = 4u;
    cfg.generation = 1u;
    cfg.decode = test_decoder;
    cfg.decode_user = &ctx;
    cache = t27_img_cache_create(&cfg);
    CHECK(cache != NULL);

    for (i = 0u; i < 6u; ++i)
        frames[i] = make_frame(100u + i, 4u, 2u, 16u); /* 32 bytes each */
    for (i = 0u; i < 6u; ++i)
        keys[i] = make_key(0x2000ull + i, 16u + i, 1u);

    /* Fill exactly to the cap: A B C D. */
    for (i = 0u; i < 4u; ++i)
        CHECK(t27_img_cache_insert(cache, &keys[i], &frames[i]) ==
              T27_IMG_OK);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.bytes_used == 128ull);
    CHECK(stats.peak_bytes == 128ull);
    CHECK(stats.entry_count == 4ull);
    CHECK(stats.evictions == 0ull);

    /* Touch A, making B the LRU tail. */
    CHECK(t27_img_cache_lookup(cache, &keys[0], &got) == T27_IMG_OK);
    t27_img_frame_release(&got);
    /* Insert E (32 bytes) must evict B only. */
    CHECK(t27_img_cache_insert(cache, &keys[4], &frames[4]) == T27_IMG_OK);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.bytes_used == 128ull);
    CHECK(stats.peak_bytes == 128ull);
    CHECK(stats.entry_count == 4ull);
    CHECK(stats.evictions == 1ull);
    CHECK(t27_img_cache_lookup(cache, &keys[1], &got) == T27_IMG_MISS);
    CHECK(t27_img_cache_lookup(cache, &keys[0], &got) == T27_IMG_OK);
    CHECK(frames_equal(&got, &frames[0]));
    t27_img_frame_release(&got);
    CHECK(t27_img_cache_lookup(cache, &keys[2], &got) == T27_IMG_OK);
    CHECK(frames_equal(&got, &frames[2]));
    t27_img_frame_release(&got);
    CHECK(t27_img_cache_lookup(cache, &keys[3], &got) == T27_IMG_OK);
    t27_img_frame_release(&got);
    CHECK(t27_img_cache_lookup(cache, &keys[4], &got) == T27_IMG_OK);
    t27_img_frame_release(&got);

    /* Lookup C makes D LRU; inserting F evicts D. */
    CHECK(t27_img_cache_lookup(cache, &keys[2], &got) == T27_IMG_OK);
    t27_img_frame_release(&got);
    CHECK(t27_img_cache_insert(cache, &keys[5], &frames[5]) == T27_IMG_OK);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.evictions == 2ull);
    CHECK(stats.bytes_used == 128ull);
    CHECK(t27_img_cache_lookup(cache, &keys[0], &got) == T27_IMG_MISS);
    CHECK(t27_img_cache_lookup(cache, &keys[2], &got) == T27_IMG_OK);
    t27_img_frame_release(&got);
    CHECK(t27_img_cache_lookup(cache, &keys[5], &got) == T27_IMG_OK);
    t27_img_frame_release(&got);
    CHECK(t27_img_cache_lookup(cache, &keys[3], &got) == T27_IMG_OK);
    t27_img_frame_release(&got);
    CHECK(t27_img_cache_lookup(cache, &keys[4], &got) == T27_IMG_OK);
    t27_img_frame_release(&got);

    /* Replacement with a larger frame must evict enough LRU entries. */
    {
        T27ImgFrame big = make_frame(999u, 8u, 2u, 32u); /* 64 bytes */
        T27ImgFrame big_expected = make_frame(999u, 8u, 2u, 32u);
        CHECK(t27_img_cache_insert(cache, &keys[4], &big) == T27_IMG_OK);
        t27_img_cache_stats(cache, &stats);
        CHECK(stats.bytes_used <= 128ull);
        CHECK(stats.peak_bytes <= 128ull);
        CHECK(stats.entry_count <= 4ull);
        CHECK(stats.replacements == 1ull);
        CHECK(t27_img_cache_lookup(cache, &keys[4], &got) == T27_IMG_OK);
        CHECK(frames_equal(&got, &big_expected));
        t27_img_frame_release(&got);
        t27_img_frame_release(&big);
        t27_img_frame_release(&big_expected);
    }
    /* Replacement with a smaller frame reduces live bytes. */
    {
        T27ImgFrame small = make_frame(777u, 2u, 2u, 8u); /* 16 bytes */
        T27ImgFrame small_expected = make_frame(777u, 2u, 2u, 8u);
        CHECK(t27_img_cache_insert(cache, &keys[4], &small) == T27_IMG_OK);
        t27_img_cache_stats(cache, &stats);
        CHECK(stats.replacements == 2ull);
        CHECK(stats.bytes_used <= 128ull);
        CHECK(t27_img_cache_lookup(cache, &keys[4], &got) == T27_IMG_OK);
        CHECK(frames_equal(&got, &small_expected));
        t27_img_frame_release(&got);
        t27_img_frame_release(&small);
        t27_img_frame_release(&small_expected);
    }
    /* An entry larger than the configured cap is rejected without eviction. */
    {
        T27ImgFrame too_big = make_frame(555u, 8u, 5u, 32u); /* 160 bytes */
        T27ImgCacheStats before;
        t27_img_cache_stats(cache, &before);
        CHECK(t27_img_cache_insert(cache, &keys[0], &too_big) ==
              T27_IMG_OVER_LIMIT);
        t27_img_cache_stats(cache, &stats);
        CHECK(stats.bytes_used == before.bytes_used);
        CHECK(stats.entry_count == before.entry_count);
        CHECK(stats.evictions == before.evictions);
        t27_img_frame_release(&too_big);
    }
    /* Exact budget acceptance and eviction in a fresh tiny cache. */
    {
        T27ImgCacheConfig tiny_cfg = cfg;
        T27ImgCache *tiny;
        T27ImgFrame a = make_frame(1u, 4u, 2u, 16u);
        T27ImgFrame b = make_frame(2u, 4u, 2u, 16u);
        T27ImgKey ka = make_key(0x3100ull, 16u, 1u);
        T27ImgKey kb = make_key(0x3200ull, 16u, 1u);
        tiny_cfg.max_bytes = 32u;
        tiny = t27_img_cache_create(&tiny_cfg);
        CHECK(tiny != NULL);
        CHECK(t27_img_cache_insert(tiny, &ka, &a) == T27_IMG_OK);
        CHECK(t27_img_cache_insert(tiny, &kb, &b) == T27_IMG_OK);
        t27_img_cache_stats(tiny, &stats);
        CHECK(stats.bytes_used == 32ull);
        CHECK(stats.peak_bytes == 32ull);
        CHECK(stats.entry_count == 1ull);
        CHECK(stats.evictions == 1ull);
        CHECK(t27_img_cache_lookup(tiny, &ka, &got) == T27_IMG_MISS);
        CHECK(t27_img_cache_lookup(tiny, &kb, &got) == T27_IMG_OK);
        t27_img_frame_release(&got);
        t27_img_frame_release(&a);
        t27_img_frame_release(&b);
        t27_img_cache_destroy(tiny);
    }

    for (i = 0u; i < 6u; ++i)
        t27_img_frame_release(&frames[i]);
    t27_img_cache_destroy(cache);
    ctx_destroy(&ctx);
}

static void test_prefetch_and_ring(void)
{
    DecodeCtx ctx;
    T27ImgCacheConfig cfg;
    T27ImgCache *cache;
    T27ImgCacheStats stats;
    T27ImgKey key1;
    T27ImgKey key2;
    T27ImgKey key3;
    T27ImgKey key4;
    uint8_t source1[48];
    uint8_t original1[48];
    uint8_t source2[48];
    uint8_t source3[48];
    uint8_t source4[48];
    T27ImgFrame expected;
    T27ImgFrame got;

    ctx_init(&ctx);
    memset(&cfg, 0, sizeof(cfg));
    cfg.max_bytes = 4096u;
    cfg.ring_capacity = 2u;
    cfg.generation = 10u;
    cfg.decode = test_decoder;
    cfg.decode_user = &ctx;
    cache = t27_img_cache_create(&cfg);
    CHECK(cache != NULL);

    make_source(source1, sizeof(source1), 5u, 3u, 24u, 0x41u);
    memcpy(original1, source1, sizeof(source1));
    key1 = make_key(0x5001ull, (uint32_t)sizeof(source1), 10u);
    key2 = make_key(0x5002ull, (uint32_t)sizeof(source2), 10u);
    key3 = make_key(0x5003ull, (uint32_t)sizeof(source3), 10u);
    key4 = make_key(0x5004ull, (uint32_t)sizeof(source4), 10u);
    make_source(source2, sizeof(source2), 4u, 2u, 16u, 0x42u);
    make_source(source3, sizeof(source3), 3u, 2u, 16u, 0x43u);
    make_source(source4, sizeof(source4), 3u, 2u, 16u, 0x44u);

    /* Hold the first job in-flight. */
    ctx_arm_block(&ctx);
    CHECK(t27_img_prefetch_submit(cache, &key1, source1, sizeof(source1)) ==
          T27_IMG_OK);
    /* Caller mutates its submitted buffer immediately after return: the
     * worker must still see the private snapshot captured at submit time. */
    memset(source1, 0xee, sizeof(source1));
    ctx_wait_entered(&ctx);
    {
        int capture_ok;
        (void)mtx_lock(&ctx.lock);
        capture_ok = ctx.captured_len == sizeof(original1) &&
                     memcmp(ctx.captured, original1, sizeof(original1)) == 0;
        CHECK(ctx.calls == 1ull);
        CHECK(ctx.len_mismatch == 0);
        CHECK(ctx.captured_key.source_hash64 == key1.source_hash64);
        CHECK(ctx.captured_key.src_len == key1.src_len);
        CHECK(ctx.captured_key.generation == key1.generation);
        (void)mtx_unlock(&ctx.lock);
        CHECK(capture_ok);
    }

    /* Ring capacity 2 is fully occupied by one in-flight + one queued. */
    CHECK(t27_img_prefetch_submit(cache, &key2, source2, sizeof(source2)) ==
          T27_IMG_OK);
    CHECK(t27_img_prefetch_submit(cache, &key1, source1, sizeof(source1)) ==
          T27_IMG_ALREADY_PENDING);
    CHECK(t27_img_prefetch_submit(cache, &key2, source2, sizeof(source2)) ==
          T27_IMG_ALREADY_PENDING);
    CHECK(t27_img_prefetch_submit(cache, &key3, source3, sizeof(source3)) ==
          T27_IMG_QUEUE_FULL);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.prefetch_submitted == 2ull);
    CHECK(stats.prefetch_rejected == 3ull);

    ctx_release(&ctx);
    CHECK(t27_img_prefetch_flush(cache) == T27_IMG_OK);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.prefetch_submitted == 2ull);
    CHECK(stats.prefetch_decoded == 2ull);
    CHECK(stats.prefetch_failed == 0ull);
    CHECK(stats.prefetch_cancelled == 0ull);
    CHECK(stats.entry_count == 2ull);
    CHECK(stats.bytes_used == (24u * 3u) + (16u * 2u));
    CHECK(stats.bytes_used <= cfg.max_bytes);
    CHECK(ctx.calls == 2ull);
    CHECK(ctx.finished == 2ull);

    CHECK(decode_source(original1, sizeof(original1), &expected));
    CHECK(t27_img_cache_lookup(cache, &key1, &got) == T27_IMG_OK);
    CHECK(frames_equal(&got, &expected));
    t27_img_frame_release(&got);
    t27_img_frame_release(&expected);
    CHECK(decode_source(source2, sizeof(source2), &expected));
    CHECK(t27_img_cache_lookup(cache, &key2, &got) == T27_IMG_OK);
    CHECK(frames_equal(&got, &expected));
    t27_img_frame_release(&got);
    t27_img_frame_release(&expected);

    CHECK(t27_img_prefetch_submit(cache, &key1, source1, sizeof(source1)) ==
          T27_IMG_ALREADY_CACHED);
    CHECK(t27_img_prefetch_submit(cache, &key1, source1, 15u) ==
          T27_IMG_INVALID_ARGUMENT);

    /* Decoder failure leaves cache and byte accounting untouched. */
    ctx_set_mode(&ctx, DEC_FAIL);
    CHECK(t27_img_prefetch_submit(cache, &key3, source3, sizeof(source3)) ==
          T27_IMG_OK);
    CHECK(t27_img_prefetch_flush(cache) == T27_IMG_OK);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.prefetch_failed == 1ull);
    CHECK(t27_img_cache_lookup(cache, &key3, &got) == T27_IMG_MISS);

    /* Oversized decoder output is rejected and freed, never breaking the cap. */
    ctx_set_mode(&ctx, DEC_OVERSIZE);
    CHECK(t27_img_prefetch_submit(cache, &key4, source4, sizeof(source4)) ==
          T27_IMG_OK);
    CHECK(t27_img_prefetch_flush(cache) == T27_IMG_OK);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.prefetch_failed == 2ull);
    CHECK(stats.bytes_used <= cfg.max_bytes);
    CHECK(t27_img_cache_lookup(cache, &key4, &got) == T27_IMG_MISS);
    ctx_set_mode(&ctx, DEC_NORMAL);
    CHECK(t27_img_prefetch_flush(cache) == T27_IMG_OK);

    t27_img_cache_destroy(cache);
    ctx_destroy(&ctx);
}

static void test_generation_invalidation(void)
{
    DecodeCtx ctx;
    T27ImgCacheConfig cfg;
    T27ImgCache *cache;
    T27ImgCacheStats stats;
    T27ImgKey key_a;
    T27ImgKey key_a2;
    T27ImgKey key_q;
    T27ImgKey key_r;
    T27ImgKey key_new;
    T27ImgFrame frame_a;
    T27ImgFrame frame_a2;
    T27ImgFrame got;
    uint8_t source_q[32];
    uint8_t source_r[32];
    uint8_t source_new[32];

    ctx_init(&ctx);
    memset(&cfg, 0, sizeof(cfg));
    cfg.max_bytes = 4096u;
    cfg.ring_capacity = 4u;
    cfg.generation = 1u;
    cfg.decode = test_decoder;
    cfg.decode_user = &ctx;
    cache = t27_img_cache_create(&cfg);
    CHECK(cache != NULL);

    key_a = make_key(0x6001ull, 16u, 1u);
    key_a2 = make_key(0x6001ull, 16u, 2u);
    key_q = make_key(0x6100ull, (uint32_t)sizeof(source_q), 2u);
    key_r = make_key(0x6200ull, (uint32_t)sizeof(source_r), 2u);
    key_new = make_key(0x6300ull, (uint32_t)sizeof(source_new), 3u);
    frame_a = make_frame(1u, 4u, 2u, 16u);
    frame_a2 = make_frame(2u, 4u, 2u, 16u);
    make_source(source_q, sizeof(source_q), 4u, 2u, 16u, 0x51u);
    make_source(source_r, sizeof(source_r), 4u, 2u, 16u, 0x52u);
    make_source(source_new, sizeof(source_new), 4u, 2u, 16u, 0x53u);

    CHECK(t27_img_cache_insert(cache, &key_a, &frame_a) == T27_IMG_OK);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.entry_count == 1ull);
    CHECK(stats.bytes_used == 32ull);

    CHECK(t27_img_cache_set_generation(cache, 2u) == T27_IMG_OK);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.entry_count == 0ull);
    CHECK(stats.bytes_used == 0ull);
    CHECK(stats.invalidations == 1ull);
    CHECK(t27_img_cache_lookup(cache, &key_a, &got) ==
          T27_IMG_STALE_GENERATION);
    CHECK(got.pixels == NULL);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.stale_lookups == 1ull);
    CHECK(t27_img_cache_insert(cache, &key_a, &frame_a) ==
          T27_IMG_STALE_GENERATION);
    CHECK(t27_img_cache_lookup(cache, &key_a2, &got) == T27_IMG_MISS);
    CHECK(t27_img_cache_insert(cache, &key_a2, &frame_a2) == T27_IMG_OK);
    CHECK(t27_img_cache_lookup(cache, &key_a2, &got) == T27_IMG_OK);
    CHECK(frames_equal(&got, &frame_a2));
    t27_img_frame_release(&got);

    /* Old generation cannot be submitted anymore. */
    CHECK(t27_img_prefetch_submit(cache, &key_a, source_r, 16u) ==
          T27_IMG_STALE_GENERATION);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.prefetch_rejected == 1ull);

    /* Queue old-generation job R behind a blocked generation-2 job Q. */
    ctx_arm_block(&ctx);
    CHECK(t27_img_prefetch_submit(cache, &key_q, source_q, sizeof(source_q)) ==
          T27_IMG_OK);
    ctx_wait_entered(&ctx);
    CHECK(t27_img_prefetch_submit(cache, &key_r, source_r, sizeof(source_r)) ==
          T27_IMG_OK);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.prefetch_submitted == 2ull);

    /* Advance while Q is in flight: A2 and queued R are purged now; Q is
     * dropped when its callback returns. */
    CHECK(t27_img_cache_set_generation(cache, 3u) == T27_IMG_OK);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.entry_count == 0ull);
    CHECK(stats.bytes_used == 0ull);
    CHECK(stats.invalidations == 2ull);
    CHECK(stats.prefetch_cancelled == 1ull);

    ctx_release(&ctx);
    CHECK(t27_img_prefetch_flush(cache) == T27_IMG_OK);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.prefetch_cancelled == 2ull);
    CHECK(stats.prefetch_decoded == 0ull);
    CHECK(stats.entry_count == 0ull);
    CHECK(stats.bytes_used == 0ull);
    CHECK(t27_img_cache_lookup(cache, &key_q, &got) ==
          T27_IMG_STALE_GENERATION);
    {
        T27ImgKey key_q3 = key_q;
        key_q3.generation = 3u;
        CHECK(t27_img_cache_lookup(cache, &key_q3, &got) == T27_IMG_MISS);
    }
    {
        T27ImgKey key_r3 = key_r;
        key_r3.generation = 3u;
        CHECK(t27_img_cache_lookup(cache, &key_r3, &got) == T27_IMG_MISS);
    }

    /* New-generation work succeeds normally after stale purge. */
    ctx_set_mode(&ctx, DEC_NORMAL);
    CHECK(t27_img_prefetch_submit(cache, &key_new, source_new,
                                  sizeof(source_new)) == T27_IMG_OK);
    CHECK(t27_img_prefetch_flush(cache) == T27_IMG_OK);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.prefetch_decoded == 1ull);
    CHECK(stats.entry_count == 1ull);
    CHECK(t27_img_cache_lookup(cache, &key_new, &got) == T27_IMG_OK);
    {
        T27ImgFrame expected;
        CHECK(decode_source(source_new, sizeof(source_new), &expected));
        CHECK(frames_equal(&got, &expected));
        t27_img_frame_release(&expected);
    }
    t27_img_frame_release(&got);

    t27_img_frame_release(&frame_a);
    t27_img_frame_release(&frame_a2);
    t27_img_cache_destroy(cache);
    ctx_destroy(&ctx);
}

#define CONCURRENT_THREADS 6u
#define CONCURRENT_KEYS 8u
#define CONCURRENT_ITERS 250u

typedef struct {
    T27ImgCache *cache;
    T27ImgFrame *frames;
    T27ImgKey *keys;
    unsigned tid;
    unsigned long hits;
    unsigned long misses;
    unsigned long errors;
    unsigned long inserts_ok;
} ConcArg;

static int conc_worker(void *arg)
{
    ConcArg *a = (ConcArg *)arg;
    unsigned long i;
    for (i = 0u; i < CONCURRENT_ITERS; ++i) {
        unsigned idx = (a->tid * 3u + (unsigned)i * 5u) % CONCURRENT_KEYS;
        unsigned idx2 = (idx + 3u) % CONCURRENT_KEYS;
        T27ImgFrame got;
        T27ImgStatus st;

        st = t27_img_cache_insert(a->cache, &a->keys[idx], &a->frames[idx]);
        if (st == T27_IMG_OK)
            a->inserts_ok++;
        else
            a->errors++;

        st = t27_img_cache_lookup(a->cache, &a->keys[idx], &got);
        if (st == T27_IMG_OK) {
            if (!frames_equal(&got, &a->frames[idx]))
                a->errors++;
            else
                a->hits++;
            t27_img_frame_release(&got);
        } else if (st == T27_IMG_MISS) {
            a->misses++;
        } else {
            a->errors++;
        }

        st = t27_img_cache_lookup(a->cache, &a->keys[idx2], &got);
        if (st == T27_IMG_OK) {
            if (!frames_equal(&got, &a->frames[idx2]))
                a->errors++;
            else
                a->hits++;
            t27_img_frame_release(&got);
        } else if (st == T27_IMG_MISS) {
            a->misses++;
        } else {
            a->errors++;
        }
    }
    return 0;
}

static void test_concurrent_lookup_insert(void)
{
    DecodeCtx ctx;
    T27ImgCacheConfig cfg;
    T27ImgCache *cache;
    T27ImgCacheStats stats;
    T27ImgFrame frames[CONCURRENT_KEYS];
    T27ImgKey keys[CONCURRENT_KEYS];
    ConcArg args[CONCURRENT_THREADS];
    thrd_t threads[CONCURRENT_THREADS];
    unsigned long total_hits = 0u;
    unsigned long total_misses = 0u;
    uint32_t i;

    ctx_init(&ctx);
    memset(&cfg, 0, sizeof(cfg));
    cfg.max_bytes = 4096u; /* room for 4 x 1024-byte entries */
    cfg.ring_capacity = 8u;
    cfg.generation = 7u;
    cfg.decode = test_decoder;
    cfg.decode_user = &ctx;
    cache = t27_img_cache_create(&cfg);
    CHECK(cache != NULL);

    for (i = 0u; i < CONCURRENT_KEYS; ++i) {
        frames[i] = make_frame(0x700u + i, 16u, 16u, 64u); /* 1024 bytes */
        keys[i] = make_key(0x700000ull + i, 64u + i, 7u);
    }
    memset(args, 0, sizeof(args));
    for (i = 0u; i < CONCURRENT_THREADS; ++i) {
        args[i].cache = cache;
        args[i].frames = frames;
        args[i].keys = keys;
        args[i].tid = i;
        CHECK(thrd_create(&threads[i], conc_worker, &args[i]) ==
              thrd_success);
    }
    for (i = 0u; i < CONCURRENT_THREADS; ++i) {
        int res = 0;
        CHECK(thrd_join(threads[i], &res) == thrd_success);
        CHECK(res == 0);
        CHECK(args[i].errors == 0u);
        CHECK(args[i].inserts_ok == CONCURRENT_ITERS);
        CHECK(args[i].hits + args[i].misses ==
              2u * (unsigned long)CONCURRENT_ITERS);
        total_hits += args[i].hits;
        total_misses += args[i].misses;
    }
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.inserts ==
          (uint64_t)CONCURRENT_THREADS * (uint64_t)CONCURRENT_ITERS);
    CHECK(stats.lookups ==
          (uint64_t)CONCURRENT_THREADS * 2ull * (uint64_t)CONCURRENT_ITERS);
    CHECK(stats.hits == (uint64_t)total_hits);
    CHECK(stats.misses == (uint64_t)total_misses);
    CHECK(stats.hits > 0ull);
    CHECK(stats.misses > 0ull);
    CHECK(stats.bytes_used <= cfg.max_bytes);
    CHECK(stats.peak_bytes <= cfg.max_bytes);
    CHECK(stats.entry_count >= 1ull);
    CHECK(stats.entry_count <= 4ull);
    CHECK(stats.evictions > 0ull);

    for (i = 0u; i < CONCURRENT_KEYS; ++i)
        t27_img_frame_release(&frames[i]);
    t27_img_cache_destroy(cache);
    ctx_destroy(&ctx);
}

typedef struct {
    T27ImgCache *cache;
    T27ImgStatus status;
    int done;
} ShutdownArg;

static int shutdown_worker(void *arg)
{
    ShutdownArg *a = (ShutdownArg *)arg;
    a->status = t27_img_cache_shutdown(a->cache);
    a->done = 1;
    return 0;
}

typedef struct {
    DecodeCtx *ctx;
    int started;
} ReleaseArg;

static int release_worker(void *arg)
{
    ReleaseArg *a = (ReleaseArg *)arg;
    struct timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 50 * 1000 * 1000;
    (void)thrd_sleep(&ts, NULL);
    a->started = 1;
    ctx_release(a->ctx);
    return 0;
}

static void test_clean_shutdown_and_leaks(void)
{
    DecodeCtx ctx;
    T27ImgCacheConfig cfg;
    T27ImgCache *cache;
    T27ImgCacheStats stats;
    T27ImgKey keys[6];
    uint8_t sources[6][32];
    T27ImgFrame frames[2];
    ShutdownArg sarg;
    thrd_t shutdown_thread;
    uint32_t i;

    ctx_init(&ctx);
    memset(&cfg, 0, sizeof(cfg));
    cfg.max_bytes = 4096u;
    cfg.ring_capacity = 4u;
    cfg.generation = 5u;
    cfg.decode = test_decoder;
    cfg.decode_user = &ctx;
    cache = t27_img_cache_create(&cfg);
    CHECK(cache != NULL);

    /* Populate cached pixels, then block one job and queue three more. */
    for (i = 0u; i < 2u; ++i) {
        frames[i] = make_frame(0x800u + i, 4u, 2u, 16u);
        keys[i] = make_key(0x8000ull + i, 16u, 5u);
        CHECK(t27_img_cache_insert(cache, &keys[i], &frames[i]) ==
              T27_IMG_OK);
    }
    ctx_arm_block(&ctx);
    for (i = 2u; i < 6u; ++i) {
        keys[i] = make_key(0x8000ull + i, (uint32_t)sizeof(sources[i]), 5u);
        make_source(sources[i], sizeof(sources[i]), 4u, 2u, 16u,
                    0x80u + i);
    }
    CHECK(t27_img_prefetch_submit(cache, &keys[2], sources[2],
                                  sizeof(sources[2])) == T27_IMG_OK);
    ctx_wait_entered(&ctx);
    CHECK(t27_img_prefetch_submit(cache, &keys[3], sources[3],
                                  sizeof(sources[3])) == T27_IMG_OK);
    CHECK(t27_img_prefetch_submit(cache, &keys[4], sources[4],
                                  sizeof(sources[4])) == T27_IMG_OK);
    CHECK(t27_img_prefetch_submit(cache, &keys[5], sources[5],
                                  sizeof(sources[5])) == T27_IMG_OK);
    CHECK(t27_img_prefetch_submit(cache, &keys[3], sources[3],
                                  sizeof(sources[3])) ==
          T27_IMG_ALREADY_PENDING);

    memset(&sarg, 0, sizeof(sarg));
    sarg.cache = cache;
    sarg.status = T27_IMG_INVALID_ARGUMENT;
    CHECK(thrd_create(&shutdown_thread, shutdown_worker, &sarg) ==
          thrd_success);
    {
        struct timespec ts;
        ts.tv_sec = 0;
        ts.tv_nsec = 50 * 1000 * 1000;
        (void)thrd_sleep(&ts, NULL);
    }
    ctx_release(&ctx);
    {
        int res = 0;
        CHECK(thrd_join(shutdown_thread, &res) == thrd_success);
        CHECK(res == 0);
    }
    CHECK(sarg.done == 1);
    CHECK(sarg.status == T27_IMG_OK);
    CHECK(ctx.calls == 1ull);
    CHECK(ctx.finished == 1ull);
    t27_img_cache_stats(cache, &stats);
    CHECK(stats.bytes_used == 0ull);
    CHECK(stats.entry_count == 0ull);
    /* 3 queued jobs purged by shutdown + 1 blocked in-flight job cancelled. */
    CHECK(stats.prefetch_cancelled == 4ull);
    CHECK(stats.prefetch_decoded == 0ull);
    CHECK(t27_img_prefetch_submit(cache, &keys[3], sources[3],
                                  sizeof(sources[3])) == T27_IMG_STOPPED);
    CHECK(t27_img_prefetch_flush(cache) == T27_IMG_STOPPED);
    CHECK(t27_img_cache_shutdown(cache) == T27_IMG_OK);
    for (i = 0u; i < 2u; ++i)
        t27_img_frame_release(&frames[i]);
    t27_img_cache_destroy(cache);

    /* destroy() itself must cancel queued work and join a blocked callback. */
    {
        DecodeCtx ctx2;
        T27ImgCacheConfig cfg2;
        T27ImgCache *cache2;
        T27ImgKey key_a;
        T27ImgKey key_b;
        uint8_t src_a[24];
        uint8_t src_b[24];
        ReleaseArg rarg;
        thrd_t release_thread;

        ctx_init(&ctx2);
        memset(&cfg2, 0, sizeof(cfg2));
        cfg2.max_bytes = 1024u;
        cfg2.ring_capacity = 2u;
        cfg2.generation = 1u;
        cfg2.decode = test_decoder;
        cfg2.decode_user = &ctx2;
        cache2 = t27_img_cache_create(&cfg2);
        CHECK(cache2 != NULL);
        make_source(src_a, sizeof(src_a), 4u, 2u, 16u, 0x91u);
        make_source(src_b, sizeof(src_b), 4u, 2u, 16u, 0x92u);
        key_a = make_key(0x9100ull, (uint32_t)sizeof(src_a), 1u);
        key_b = make_key(0x9200ull, (uint32_t)sizeof(src_b), 1u);
        ctx_arm_block(&ctx2);
        CHECK(t27_img_prefetch_submit(cache2, &key_a, src_a,
                                      sizeof(src_a)) == T27_IMG_OK);
        ctx_wait_entered(&ctx2);
        CHECK(t27_img_prefetch_submit(cache2, &key_b, src_b,
                                      sizeof(src_b)) == T27_IMG_OK);
        rarg.ctx = &ctx2;
        rarg.started = 0;
        CHECK(thrd_create(&release_thread, release_worker, &rarg) ==
              thrd_success);
        t27_img_cache_destroy(cache2);
        {
            int res = 0;
            CHECK(thrd_join(release_thread, &res) == thrd_success);
            CHECK(res == 0);
        }
        CHECK(rarg.started == 1);
        CHECK(ctx2.calls == 1ull);
        CHECK(ctx2.finished == 1ull);
        ctx_destroy(&ctx2);
    }
    ctx_destroy(&ctx);
}

int main(void)
{
#if defined(_MSC_VER) && defined(_DEBUG)
    _CrtMemState start_state;
    _CrtMemState end_state;
    _CrtMemState diff_state;
    _CrtSetDbgFlag(_CRTDBG_ALLOC_MEM_DF | _CRTDBG_LEAK_CHECK_DF);
    _CrtMemCheckpoint(&start_state);
#endif

    test_config_and_invalid_args();
    test_roundtrip();
    test_lru_and_cap();
    test_prefetch_and_ring();
    test_generation_invalidation();
    test_concurrent_lookup_insert();
    test_clean_shutdown_and_leaks();

#if defined(_MSC_VER) && defined(_DEBUG)
    _CrtMemCheckpoint(&end_state);
    CHECK(_CrtMemDifference(&diff_state, &start_state, &end_state) == 0);
    CHECK(_CrtDumpMemoryLeaks() == 0);
#endif

    printf("T27_IMG_PREFETCH_TEST pass assertions=%lu\n", g_assertions);
    return 0;
}
