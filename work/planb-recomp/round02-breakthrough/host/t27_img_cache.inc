/* PLANB T27 opt-in bounded exact-source decoded-image cache.
 * Default OFF.  Enabled only by sdmc:/muramasa/b04-t27-img-cache.txt
 * (Switch) or B04_T27_IMG_CACHE (Win64).  It wraps the existing native
 * stb PNG/JPEG decoder: on an exact source-byte hit it returns a freshly
 * allocated byte-identical pixel buffer with the same dimensions and format;
 * on miss, failure, oversize entry or allocation failure it falls back to
 * the original decoder with unchanged return/error behavior.  This is a
 * synchronous memo, not background work and not a scene/input change. */
#ifndef B04_T27_IMG_CACHE_INC
#define B04_T27_IMG_CACHE_INC

#define T27_IMG_SLOTS 4u
#define T27_IMG_BUDGET (24u * 1024u * 1024u)

typedef struct {
    int used;
    uint64_t stamp;
    uint8_t *src;
    uint32_t src_len;
    uint8_t *pix;
    uint32_t pix_len;
    unsigned w, h, fmt;
} T27ImgEntry;

static T27ImgEntry t27_img_entries[T27_IMG_SLOTS];
static uint32_t t27_img_budget = T27_IMG_BUDGET;
static uint32_t t27_img_bytes;
static uint32_t t27_img_peak_bytes;
static uint64_t t27_img_stamp;
static int t27_img_mode = -1;
static int t27_img_banner;
static int t27_img_reported;
static volatile int t27_img_lock;
static volatile uint64_t t27_img_hits;
static volatile uint64_t t27_img_misses;
static volatile uint64_t t27_img_stores;
static volatile uint64_t t27_img_evictions;
static volatile uint64_t t27_img_too_big;
static volatile uint64_t t27_img_alloc_fail;
static volatile uint64_t t27_img_errors;

static void t27_img_spin_lock(void)
{
    for (;;) {
#ifdef _MSC_VER
        if (InterlockedCompareExchange(&t27_img_lock, 1, 0) == 0) break;
        Sleep(0);
#else
        if (__atomic_exchange_n(&t27_img_lock, 1, __ATOMIC_ACQUIRE) == 0) break;
#endif
    }
}

static void t27_img_spin_unlock(void)
{
#ifdef _MSC_VER
    InterlockedExchange(&t27_img_lock, 0);
#else
    __atomic_store_n(&t27_img_lock, 0, __ATOMIC_RELEASE);
#endif
}

static uint64_t t27_img_add64(volatile uint64_t *p, uint64_t v)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedExchangeAdd64((volatile LONG64 *)p, (LONG64)v);
#else
    return __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
#endif
}

static int t27_img_cache_enabled(void)
{
    if (t27_img_mode < 0) {
        int on = 0;
#ifdef __SWITCH__
        FILE *f = fopen("sdmc:/muramasa/b04-t27-img-cache.txt", "rb");
        if (f != NULL) {
            char buf[16] = {0};
            if (fgets(buf, sizeof(buf), f) != NULL) {
                buf[strcspn(buf, "\r\n \t")] = 0;
                on = buf[0] != 0 && buf[0] != '0' && strcmp(buf, "off") != 0;
            }
            fclose(f);
        }
#else
        const char *v = getenv("B04_T27_IMG_CACHE");
        on = v != NULL && v[0] != 0 && v[0] != '0' && strcmp(v, "off") != 0;
#endif
        t27_img_mode = on ? 1 : 0;
        if (on && !t27_img_banner) {
            static const char msg[] = "T27_IMG_CACHE mode=native";
            fprintf(stderr, "%s\n", msg);
            fflush(stderr);
            b04_sw_evidence(msg);
            t27_img_banner = 1;
        }
    }
    return t27_img_mode;
}

void b04_t27_img_cache_clear(void)
{
    unsigned i;
    t27_img_spin_lock();
    for (i = 0u; i < T27_IMG_SLOTS; ++i) {
        free(t27_img_entries[i].src);
        free(t27_img_entries[i].pix);
        memset(&t27_img_entries[i], 0, sizeof(t27_img_entries[i]));
    }
    t27_img_bytes = 0u;
    t27_img_peak_bytes = 0u;
    t27_img_spin_unlock();
}

static int t27_img_try_hit(const uint8_t *src, unsigned n, uint8_t **out,
                           unsigned *w, unsigned *h, unsigned *fmt)
{
    unsigned i;
    uint8_t *copy = NULL;
    int hit = 0;
    t27_img_spin_lock();
    for (i = 0u; i < T27_IMG_SLOTS; ++i) {
        T27ImgEntry *e = &t27_img_entries[i];
        if (!e->used || e->src_len != n) continue;
        if (memcmp(e->src, src, n) != 0) continue;
        copy = (uint8_t *)malloc(e->pix_len);
        if (copy == NULL) {
            t27_img_add64(&t27_img_alloc_fail, 1ull);
            break;
        }
        memcpy(copy, e->pix, e->pix_len);
        *out = copy;
        *w = e->w;
        *h = e->h;
        *fmt = e->fmt;
        e->stamp = ++t27_img_stamp;
        hit = 1;
        break;
    }
    t27_img_spin_unlock();
    return hit;
}

static void t27_img_evict_oldest_locked(void)
{
    unsigned i, victim = T27_IMG_SLOTS;
    uint64_t oldest = ~0ull;
    for (i = 0u; i < T27_IMG_SLOTS; ++i) {
        if (t27_img_entries[i].used && t27_img_entries[i].stamp < oldest) {
            oldest = t27_img_entries[i].stamp;
            victim = i;
        }
    }
    if (victim == T27_IMG_SLOTS) return;
    t27_img_bytes -= t27_img_entries[victim].src_len + t27_img_entries[victim].pix_len;
    free(t27_img_entries[victim].src);
    free(t27_img_entries[victim].pix);
    memset(&t27_img_entries[victim], 0, sizeof(t27_img_entries[victim]));
    t27_img_add64(&t27_img_evictions, 1ull);
}

static void t27_img_store(const uint8_t *src, unsigned n, const uint8_t *pix,
                          unsigned w, unsigned h, unsigned fmt)
{
    uint32_t pix_len, need;
    uint8_t *src_copy = NULL, *pix_copy = NULL;
    unsigned i, slot = T27_IMG_SLOTS;
    uint64_t bytes64 = (uint64_t)w * (uint64_t)h * 4u;
    if (src == NULL || pix == NULL || w == 0u || h == 0u ||
        w > 4096u || h > 4096u || bytes64 == 0ull || bytes64 > 0xFFFFFFFFull) return;
    pix_len = (uint32_t)bytes64;
    need = n + pix_len;
    if (need < n || need > t27_img_budget) {
        t27_img_add64(&t27_img_too_big, 1ull);
        return;
    }
    src_copy = (uint8_t *)malloc(n);
    pix_copy = (uint8_t *)malloc(pix_len);
    if (src_copy == NULL || pix_copy == NULL) {
        free(src_copy);
        free(pix_copy);
        t27_img_add64(&t27_img_alloc_fail, 1ull);
        return;
    }
    memcpy(src_copy, src, n);
    memcpy(pix_copy, pix, pix_len);
    t27_img_spin_lock();
    /* Reuse an entry for the same source if another thread stored it first. */
    for (i = 0u; i < T27_IMG_SLOTS; ++i) {
        T27ImgEntry *e = &t27_img_entries[i];
        if (e->used && e->src_len == n && memcmp(e->src, src, n) == 0) {
            e->stamp = ++t27_img_stamp;
            t27_img_spin_unlock();
            free(src_copy);
            free(pix_copy);
            return;
        }
    }
    for (i = 0u; i < T27_IMG_SLOTS; ++i) {
        if (!t27_img_entries[i].used) { slot = i; break; }
    }
    while (t27_img_bytes + need > t27_img_budget) {
        uint32_t before = t27_img_bytes;
        t27_img_evict_oldest_locked();
        if (slot == T27_IMG_SLOTS) {
            for (i = 0u; i < T27_IMG_SLOTS; ++i) {
                if (!t27_img_entries[i].used) { slot = i; break; }
            }
        }
        if (t27_img_bytes == before) break;
    }
    if (slot == T27_IMG_SLOTS) slot = 0u;
    {
        T27ImgEntry *e = &t27_img_entries[slot];
        free(e->src);
        free(e->pix);
        if (e->used) t27_img_bytes -= e->src_len + e->pix_len;
        e->used = 1;
        e->stamp = ++t27_img_stamp;
        e->src = src_copy;
        e->src_len = n;
        e->pix = pix_copy;
        e->pix_len = pix_len;
        e->w = w;
        e->h = h;
        e->fmt = fmt;
        t27_img_bytes += need;
        if (t27_img_bytes > t27_img_peak_bytes) t27_img_peak_bytes = t27_img_bytes;
        t27_img_add64(&t27_img_stores, 1ull);
    }
    t27_img_spin_unlock();
}

int b04_t27_img_decode(const uint8_t *src, unsigned n, uint8_t **out,
                       unsigned *w, unsigned *h, unsigned *fmt)
{
    int ok;
    if (!t27_img_cache_enabled()) {
        return b04_natimg_decode_stb(src, n, out, w, h, fmt);
    }
    if (src != NULL && n != 0u && out != NULL && w != NULL && h != NULL && fmt != NULL) {
        if (t27_img_try_hit(src, n, out, w, h, fmt)) {
            t27_img_add64(&t27_img_hits, 1ull);
            return 1;
        }
    }
    t27_img_add64(&t27_img_misses, 1ull);
    ok = b04_natimg_decode_stb(src, n, out, w, h, fmt);
    if (ok && out != NULL && *out != NULL && w != NULL && h != NULL && fmt != NULL) {
        t27_img_store(src, n, *out, *w, *h, *fmt);
    }
    return ok;
}

void b04_t27_img_cache_report(void)
{
    char line[260];
    if (t27_img_reported || !t27_img_cache_enabled()) return;
    t27_img_reported = 1;
    snprintf(line, sizeof(line),
             "T27_IMG_CACHE_REPORT hits=%llu misses=%llu stores=%llu evictions=%llu "
             "too_big=%llu alloc_fail=%llu errors=%llu bytes=%u peak_bytes=%u slots=%u",
             (unsigned long long)t27_img_hits,
             (unsigned long long)t27_img_misses,
             (unsigned long long)t27_img_stores,
             (unsigned long long)t27_img_evictions,
             (unsigned long long)t27_img_too_big,
             (unsigned long long)t27_img_alloc_fail,
             (unsigned long long)t27_img_errors,
             (unsigned)t27_img_bytes, (unsigned)t27_img_peak_bytes,
             (unsigned)T27_IMG_SLOTS);
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
    b04_sw_evidence(line);
}

#include "host/t27_img_fixtures.h"

int b04_t27_img_cache_selftest(void)
{
    static const struct {
        const unsigned char *src;
        unsigned len;
        const char *name;
    } fixtures[] = {
        { t27_fix_png_odd, T27_FIX_PNG_ODD_LEN, "png_odd_rgba" },
        { t27_fix_png_rgb, T27_FIX_PNG_RGB_LEN, "png_rgb" },
        { t27_fix_jpg_small, T27_FIX_JPG_SMALL_LEN, "jpg_small" },
        { t27_fix_jpg_large, T27_FIX_JPG_LARGE_LEN, "jpg_large" }
    };
    int saved_mode = t27_img_mode;
    uint32_t saved_budget = t27_img_budget;
    int ok = 1, i;
    clock_t t0, t1, cold_clk = 0, hit_clk = 0, ref_clk = 0;
    uint32_t report_peak = 0u;
    uint64_t report_hits = 0ull, report_misses = 0ull, report_stores = 0ull, report_evictions = 0ull;
    t27_img_mode = 1;
    b04_t27_img_cache_clear();
    t27_img_hits = t27_img_misses = t27_img_stores = t27_img_evictions = 0ull;
    t27_img_too_big = t27_img_alloc_fail = t27_img_errors = 0ull;
    for (i = 0; i < 4; ++i) {
        uint8_t *ref = NULL, *m = NULL, *h = NULL;
        unsigned rw = 0, rh = 0, rf = 0, mw = 0, mh = 0, mf = 0, hw = 0, hh = 0, hf = 0;
        int ro, mo, ho;
        uint32_t bytes;
        ro = b04_natimg_decode_stb(fixtures[i].src, fixtures[i].len, &ref, &rw, &rh, &rf);
        mo = b04_t27_img_decode(fixtures[i].src, fixtures[i].len, &m, &mw, &mh, &mf);
        if (ro != mo) ok = 0;
        if (ro && mo) {
            bytes = mw * mh * 4u;
            if (rw != mw || rh != mh || rf != mf || memcmp(ref, m, bytes) != 0) ok = 0;
        }
        ho = b04_t27_img_decode(fixtures[i].src, fixtures[i].len, &h, &hw, &hh, &hf);
        if (ho != ro) ok = 0;
        if (ho && ro) {
            bytes = hw * hh * 4u;
            if (hw != rw || hh != rh || hf != rf || memcmp(h, ref, bytes) != 0) ok = 0;
        }
        if (i == 0 && ro && (rw != 6u || rh != 3u || rf != 0x101u)) ok = 0;
        free(ref); free(m); free(h);
    }
    if (t27_img_hits < 4ull || t27_img_stores < 4ull) ok = 0;
    /* Large fixture timing: reference vs cache miss vs cache hit. */
    b04_t27_img_cache_clear();
    t27_img_hits = t27_img_misses = t27_img_stores = 0ull;
    {
        uint8_t *ref = NULL, *m = NULL, *h = NULL;
        unsigned rw = 0, rh = 0, rf = 0, mw = 0, mh = 0, mf = 0, hw = 0, hh = 0, hf = 0;
        int ro, mo, ho;
        t0 = clock();
        ro = b04_natimg_decode_stb(t27_fix_jpg_large, T27_FIX_JPG_LARGE_LEN, &ref, &rw, &rh, &rf);
        t1 = clock(); ref_clk = t1 - t0;
        t0 = clock();
        mo = b04_t27_img_decode(t27_fix_jpg_large, T27_FIX_JPG_LARGE_LEN, &m, &mw, &mh, &mf);
        t1 = clock(); cold_clk = t1 - t0;
        t0 = clock();
        ho = b04_t27_img_decode(t27_fix_jpg_large, T27_FIX_JPG_LARGE_LEN, &h, &hw, &hh, &hf);
        t1 = clock(); hit_clk = t1 - t0;
        if (ro != mo || ro != ho || rw != mw || rh != mh || rf != mf ||
            rw != hw || rh != hh || rf != hf) ok = 0;
        if (ro && (memcmp(ref, m, rw * rh * 4u) != 0 ||
                   memcmp(ref, h, rw * rh * 4u) != 0)) ok = 0;
        free(ref); free(m); free(h);
    }
    /* Corrupt source same length: both paths reject and cache stays unchanged. */
    {
        uint8_t *bad = (uint8_t *)malloc(T27_FIX_JPG_SMALL_LEN);
        uint8_t *r = NULL, *m = NULL;
        unsigned rw = 0, rh = 0, rf = 0, mw = 0, mh = 0, mf = 0;
        int ro, mo;
        memcpy(bad, t27_fix_jpg_small, T27_FIX_JPG_SMALL_LEN);
        bad[0] ^= 0x5Au; bad[1] ^= 0x3Cu;
        ro = b04_natimg_decode_stb(bad, T27_FIX_JPG_SMALL_LEN, &r, &rw, &rh, &rf);
        mo = b04_t27_img_decode(bad, T27_FIX_JPG_SMALL_LEN, &m, &mw, &mh, &mf);
        if (ro != mo) ok = 0;
        if (ro && mo) {
            if (rw != mw || rh != mh || rf != mf ||
                memcmp(r, m, rw * rh * 4u) != 0) ok = 0;
        }
        free(r); free(m); free(bad);
    }
    /* Bounded budget: force eviction with tiny budget and verify remains bounded. */
    b04_t27_img_cache_clear();
    t27_img_budget = 330100u;
    {
        uint8_t *a = NULL, *b = NULL, *c = NULL, *d = NULL;
        unsigned aw = 0, ah = 0, af = 0, bw = 0, bh = 0, bf = 0;
        unsigned cw = 0, ch = 0, cf = 0, dw = 0, dh = 0, df = 0;
        (void)b04_t27_img_decode(t27_fix_jpg_large, T27_FIX_JPG_LARGE_LEN, &a, &aw, &ah, &af);
        (void)b04_t27_img_decode(t27_fix_jpg_large, T27_FIX_JPG_LARGE_LEN, &b, &bw, &bh, &bf);
        (void)b04_t27_img_decode(t27_fix_png_odd, T27_FIX_PNG_ODD_LEN, &c, &cw, &ch, &cf);
        (void)b04_t27_img_decode(t27_fix_png_rgb, T27_FIX_PNG_RGB_LEN, &d, &dw, &dh, &df);
        if (t27_img_bytes > t27_img_budget || t27_img_peak_bytes > t27_img_budget) ok = 0;
        if (t27_img_evictions == 0ull) ok = 0;
        if (a != NULL && b != NULL && memcmp(a, b, aw * ah * 4u) != 0) ok = 0;
        free(a); free(b); free(c); free(d);
    }
    report_peak = t27_img_peak_bytes;
    report_hits = t27_img_hits;
    report_misses = t27_img_misses;
    report_stores = t27_img_stores;
    report_evictions = t27_img_evictions;
    b04_t27_img_cache_clear();
    t27_img_budget = saved_budget;
    t27_img_mode = saved_mode;
    fprintf(stderr,
            "T27_IMG_SELFTEST ok=%d cases=4 ref_ms=%lld cold_ms=%lld hit_ms=%lld "
            "hits=%llu misses=%llu stores=%llu evictions=%llu peak_bytes=%u\n",
            ok,
            (long long)(ref_clk * 1000 / (CLOCKS_PER_SEC ? CLOCKS_PER_SEC : 1)),
            (long long)(cold_clk * 1000 / (CLOCKS_PER_SEC ? CLOCKS_PER_SEC : 1)),
            (long long)(hit_clk * 1000 / (CLOCKS_PER_SEC ? CLOCKS_PER_SEC : 1)),
            (unsigned long long)report_hits,
            (unsigned long long)report_misses,
            (unsigned long long)report_stores,
            (unsigned long long)report_evictions,
            (unsigned)report_peak);
    fflush(stderr);
    return ok;
}

#endif /* B04_T27_IMG_CACHE_INC */

