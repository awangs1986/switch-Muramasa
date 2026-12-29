/* PLANB NS1 playability, item 1: native PNG/JPEG decoder at the
 * 0x464DD8 -> 0x464E14 display-surface hook.
 *
 * M16 hits keep serving from the pack as before.  On an M16 miss (or with
 * b04-m16.txt=off) this path decodes the PNG/JPEG in portable C
 * (stb/b04_image_stb.c) and fills the guest display surface exactly like
 * m16_fill did, then the generated 0x464DD8 hook jumps straight to
 * 0x464E14 (row table creation).  The slow lifted x86 libpng/libjpeg
 * decoder is skipped.  Any unsupported/failed image returns 0 before any
 * guest write so the original lifted decoder runs unchanged.
 *
 * Toggle: sdmc:/muramasa/b04-natimg.txt (Switch) / B04_NATIMG (Win64;
 * the file is also honored if present) with:
 *   on      default: native decode replaces the lifted decoder
 *   off     rollback: original lifted decoder only (no behavior change)
 *   verify  run the original lifted decoder and decode natively too,
 *           comparing dimensions, surface format, alpha and every pixel.
 *           PNG must have 0 byte diffs; JPEG max per-byte diff must be
 *           <= 2 with 0 alpha/structural diffs.
 *
 * Stats line: NATIMG_STATS mode=.. hits=.. png=.. jpg=.. fallback=..
 *             decode_us=.. fill_us=.. verify_ok=.. verify_bad=.. max_diff=..
 */
#ifndef B04_NATIMG_INC
#define B04_NATIMG_INC

enum { B04_NATIMG_OFF = 0, B04_NATIMG_ON = 1, B04_NATIMG_VERIFY = 2 };
static const char *const b04_natimg_mode_names[3] = { "off", "on", "verify" };
static int b04_natimg_mode = B04_NATIMG_ON;
static volatile uint32_t b04_natimg_inited;
static volatile uint32_t b04_natimg_hits;
static volatile uint32_t b04_natimg_png;
static volatile uint32_t b04_natimg_jpg;
static volatile uint32_t b04_natimg_fallback;
static volatile uint64_t b04_natimg_decode_us;
static volatile uint64_t b04_natimg_fill_us;
static volatile uint32_t b04_natimg_verify_ok;
static volatile uint32_t b04_natimg_verify_bad;
static volatile uint32_t b04_natimg_max_diff;
static volatile uint64_t b04_natimg_png_diff_bytes;
static volatile uint64_t b04_natimg_jpg_diff_pixels;
static volatile uint32_t b04_natimg_jpg_max_diff;
static volatile uint32_t b04_natimg_diff_logs;
static volatile uint32_t b04_natimg_jpg_logs;

static void b04_natimg_add64(volatile uint64_t *p, uint64_t v)
{
#ifdef _MSC_VER
    InterlockedExchangeAdd64((volatile LONG64 *)p, (LONG64)v);
#else
    __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
#endif
}

static void b04_natimg_bump_max(volatile uint32_t *p, uint32_t v)
{
    /* Statistics only: a benign read/compare/store race can at worst
     * under-report one sample; never touches guest state. */
    if (v > *p) *p = v;
}

void b04_natimg_init(void)
{
    char mode[24] = {0};
    char cfg[800];
    const char *root;
    int got = 0;
    int n;
    int selected = B04_NATIMG_ON;
    if (b04_atomic_load_u32(&b04_natimg_inited)) return;
    root = guest_game_root();
    n = snprintf(cfg, sizeof cfg, "%s/b04-natimg.txt", root ? root : ".");
    if (n > 0 && (size_t)n < sizeof cfg) {
        FILE *f = fopen(cfg, "rb");
        if (f != NULL) {
            char other[2];
            int fields = fscanf(f, "%23s %1s", mode, other);
            fclose(f);
            if (fields == 1) got = 1;
        }
    }
#ifndef __SWITCH__
    {
        const char *env = getenv("B04_NATIMG");
        if (env != NULL && env[0] != '\0') {
            snprintf(mode, sizeof mode, "%s", env);
            got = 1;
        }
    }
#endif
    if (got) {
        if (strcmp(mode, "off") == 0) selected = B04_NATIMG_OFF;
        else if (strcmp(mode, "verify") == 0) selected = B04_NATIMG_VERIFY;
        else selected = B04_NATIMG_ON;
    }
    b04_natimg_mode = selected;
    b04_natimg_inited = 1u;
    fprintf(stderr, "NATIMG_MODE mode=%s source=%s\n",
            b04_natimg_mode_names[selected], got ? "config" : "default");
    fflush(stderr);
}

static int b04_natimg_clean(void)
{
    return b04_native_leaves_enabled &&
           (!b04_pc_diag_active || b04_t04_on) &&
           !b04_mem_bookkeeping && !watch_active && !startupinfo_watch_active;
}

static int b04_natimg_read_source(uint32_t file, uint8_t **src, unsigned *n)
{
    uint32_t len, va;
    if (!file || b04_blit_avail(file) < 0x120u) return 0;
    len = b04_read32(file + 0x108u);
    va = b04_read32(file + 0x11cu);
    if (!va || len < 12u || len > (32u << 20)) return 0;
    if (!b04_nat_span(va, len, src)) return 0;
    *n = len;
    return 1;
}

static int b04_natimg_is_png_jpg(const uint8_t *src, unsigned n)
{
    if (src == NULL || n < 12u) return 0;
    if (src[0] == 0x89u && src[1] == 'P' && src[2] == 'N' && src[3] == 'G') return 1;
    if (src[0] == 0xFFu && src[1] == 0xD8u && src[2] == 0xFFu) return 1;
    return 0;
}

/* Runtime path (mode=on): decode natively and fill the pristine guest
 * display surface.  Returns 1 only when the surface is complete and the
 * caller may jump directly to 0x464E14.  Any decode/validation/allocation
 * failure returns 0 with guest memory untouched. */
int b04_natimg_try_image(uint32_t file, uint32_t obj)
{
    uint8_t *src = NULL, *pix = NULL;
    unsigned n = 0, w = 0, h = 0, fmt = 0;
    uint64_t t0, t1, dec_us = 0ull;
    int ok, filled, async_hit = 0, prefetch_hit = 0;
    t25_image_begin();
    t26_phase_img_begin();
    b04_t27_img_begin();
    if (!b04_atomic_load_u32(&b04_natimg_inited)) b04_natimg_init();
    if (b04_natimg_mode != B04_NATIMG_ON) return 0;
    if (b04_m16_mode == M16_CAPTURE || b04_m16_mode == M16_PROFILE) return 0;
    if (!b04_natimg_clean()) return 0;
    T27_ENTER(T27_PH_IMG_SOURCE, file, obj, 0);
    if (!b04_natimg_read_source(file, &src, &n) || !b04_natimg_is_png_jpg(src, n)) {
        T27_LEAVE(T27_PH_IMG_SOURCE);
        return 0;
    }
    T27_LEAVE(T27_PH_IMG_SOURCE);
    t0 = b04_p2_now_us();
    T27_ENTER(T27_PH_IMG_DECODE_TOTAL, n, 0, 0);
    if (b04_t29_prefetch_try_take_image(src, n, &pix, &w, &h, &fmt)) {
        ok = 1;
        prefetch_hit = 1;
    } else if (b04_t28_async_try_take(src, n, &pix, &w, &h, &fmt)) {
        ok = 1;
        async_hit = 1;
    } else {
        ok = b04_t27_img_decode(src, n, &pix, &w, &h, &fmt);
    }
    T27_LEAVE(T27_PH_IMG_DECODE_TOTAL);
    t1 = b04_p2_now_us();
    dec_us = t1 >= t0 ? t1 - t0 : 0ull;
    b04_natimg_add64(&b04_natimg_decode_us, dec_us);
    if (!ok || pix == NULL || !w || !h || w > 4096u || h > 4096u ||
        (uint64_t)w * (uint64_t)h > (4u << 20) ||
        (fmt != 1u && fmt != 7u && fmt != 0x101u)) {
        if (pix != NULL) free(pix);
        b04_p2_atomic_add(&b04_natimg_fallback, 1u);
        return 0;
    }
    t0 = b04_p2_now_us();
    T27_ENTER(T27_PH_IMG_SURFACE_FILL, w, h, fmt);
    filled = b04_surface_fill(obj, w, h, fmt, pix);
    T27_LEAVE(T27_PH_IMG_SURFACE_FILL);
    t1 = b04_p2_now_us();
    b04_natimg_add64(&b04_natimg_fill_us, t1 - t0);
    if (filled && !async_hit && !prefetch_hit &&
        b04_t28_async_submit(src, n, pix, w, h, fmt, dec_us)) {
        pix = NULL; /* ownership moves to the bounded async preparation job */
    }
    free(pix);
    if (!filled) {
        b04_p2_atomic_add(&b04_natimg_fallback, 1u);
        return 0;
    }
    b04_p2_atomic_add(fmt == 1u ? &b04_natimg_jpg : &b04_natimg_png, 1u);
    b04_p2_atomic_add(&b04_natimg_hits, 1u);
    t25_image_end(1);
    return 1;
}

/* Verify path (mode=verify): invoked at 0x464E14 after the original lifted
 * decoder (or an M16 pack hit) produced the guest surface.  Decodes the
 * same source natively and compares dimensions, format, alpha and every
 * byte.  Never writes guest memory. */
void b04_natimg_verify_image(uint32_t file, uint32_t obj)
{
    uint8_t *src = NULL, *pix = NULL, *gpix = NULL;
    unsigned n = 0, nw = 0, nh = 0, nfmt = 0;
    uint64_t t0, t1;
    int ok;
    uint32_t ow, oh, ofmt, pva;
    unsigned img_max = 0;
    uint64_t img_diff_bytes = 0, img_diff_px = 0, alpha_diff = 0;
    int shape_ok, pass = 0;
    b04_t27_img_end();
    t25_image_end(0);
    t26_phase_img_end();
    if (!b04_atomic_load_u32(&b04_natimg_inited)) b04_natimg_init();
    if (b04_natimg_mode != B04_NATIMG_VERIFY) return;
    if (!obj || b04_blit_avail(obj) < 0x80u) return;
    if (!b04_natimg_read_source(file, &src, &n) || !b04_natimg_is_png_jpg(src, n))
        return;
    t0 = b04_p2_now_us();
    ok = b04_natimg_decode_stb(src, n, &pix, &nw, &nh, &nfmt);
    t1 = b04_p2_now_us();
    b04_natimg_add64(&b04_natimg_decode_us, t1 - t0);
    if (!ok || pix == NULL || !nw || !nh) {
        if (pix != NULL) free(pix);
        b04_p2_atomic_add(&b04_natimg_fallback, 1u);
        return;
    }
    b04_p2_atomic_add(nfmt == 1u ? &b04_natimg_jpg : &b04_natimg_png, 1u);
    b04_p2_atomic_add(&b04_natimg_hits, 1u);
    ow = b04_read32(obj + 8u);
    oh = b04_read32(obj + 12u);
    ofmt = b04_read16(obj + 4u);
    pva = b04_read32(obj + 40u);
    shape_ok = (ow == nw && oh == nh && ofmt == nfmt && ow && oh &&
                ow <= 4096u && oh <= 4096u &&
                (uint64_t)ow * (uint64_t)oh <= (4u << 20) &&
                b04_nat_span(pva, ow * oh * 4u, &gpix) && gpix != NULL);
    if (!shape_ok) {
        uint32_t seq = b04_p2_atomic_add(&b04_natimg_diff_logs, 1u);
        b04_p2_atomic_add(&b04_natimg_verify_bad, 1u);
        if (seq < 16u) {
            char line[256];
            snprintf(line, sizeof line,
                     "NATIMG_DIFF kind=shape nat_w=%u nat_h=%u nat_fmt=%u obj_w=%u obj_h=%u obj_fmt=%u",
                     nw, nh, nfmt, ow, oh, ofmt);
            fprintf(stderr, "%s\n", line);
            b04_sw_evidence(line);
        }
        free(pix);
        return;
    }
    if (nfmt == 1u) {
        size_t bytes = (size_t)ow * (size_t)oh * 4u;
        size_t p;
        for (p = 0; p < bytes; p += 4u) {
            int pd = 0, k;
            for (k = 0; k < 4; ++k) {
                int d = (int)pix[p + (size_t)k] - (int)gpix[p + (size_t)k];
                if (d < 0) d = -d;
                if (d != 0) {
                    ++img_diff_bytes;
                    pd = 1;
                    if (k == 3) ++alpha_diff;
                }
                if ((unsigned)d > img_max) img_max = (unsigned)d;
            }
            if (pd) ++img_diff_px;
        }
        b04_natimg_add64(&b04_natimg_jpg_diff_pixels, img_diff_px);
        b04_natimg_bump_max(&b04_natimg_jpg_max_diff, img_max);
        b04_natimg_bump_max(&b04_natimg_max_diff, img_max);
        pass = (img_max <= 2u && alpha_diff == 0u);
        if (b04_atomic_load_u32(&b04_natimg_jpg_logs) < 32u) {
            uint32_t seq = b04_p2_atomic_add(&b04_natimg_jpg_logs, 1u);
            if (seq < 32u) {
                char line[256];
                snprintf(line, sizeof line,
                         "NATIMG_JPEG w=%u h=%u max_abs_diff=%u diff_pixels=%llu alpha_diffs=%llu ok=%d",
                         ow, oh, img_max, (unsigned long long)img_diff_px,
                         (unsigned long long)alpha_diff, pass ? 1 : 0);
                fprintf(stderr, "%s\n", line);
                b04_sw_evidence(line);
            }
        }
    } else {
        size_t bytes = (size_t)ow * (size_t)oh * 4u, p;
        size_t first_off = (size_t)-1;
        int first_got = 0, first_want = 0;
        for (p = 0; p < bytes; ++p) {
            int d = (int)pix[p] - (int)gpix[p];
            if (d < 0) d = -d;
            if (d != 0) {
                if (img_diff_bytes == 0u) {
                    first_off = p;
                    first_got = (int)pix[p];
                    first_want = (int)gpix[p];
                }
                ++img_diff_bytes;
                if ((unsigned)d > img_max) img_max = (unsigned)d;
            }
        }
        b04_natimg_add64(&b04_natimg_png_diff_bytes, img_diff_bytes);
        b04_natimg_bump_max(&b04_natimg_max_diff, img_max);
        pass = (img_diff_bytes == 0u);
        if (!pass) {
            uint32_t seq = b04_p2_atomic_add(&b04_natimg_diff_logs, 1u);
            if (seq < 16u) {
                char line[256];
                snprintf(line, sizeof line,
                         "NATIMG_DIFF kind=png w=%u h=%u fmt=%u diff_bytes=%llu max_diff=%u "
                         "first_off=%llu got=%d want=%d",
                         ow, oh, ofmt, (unsigned long long)img_diff_bytes, img_max,
                         (unsigned long long)first_off, first_got, first_want);
                fprintf(stderr, "%s\n", line);
                b04_sw_evidence(line);
            }
        }
    }
    free(pix);
    if (pass) b04_p2_atomic_add(&b04_natimg_verify_ok, 1u);
    else b04_p2_atomic_add(&b04_natimg_verify_bad, 1u);
}

void b04_natimg_report(const char *stage)
{
    char line[768];
    if (!b04_atomic_load_u32(&b04_natimg_inited)) b04_natimg_init();
    snprintf(line, sizeof line,
             "NATIMG_STATS mode=%s hits=%u png=%u jpg=%u fallback=%u decode_us=%llu fill_us=%llu "
             "verify_ok=%u verify_bad=%u max_diff=%u png_diff_bytes=%llu jpeg_diff_pixels=%llu "
             "jpeg_max_diff=%u stage=%s",
             b04_natimg_mode_names[b04_natimg_mode],
             b04_atomic_load_u32(&b04_natimg_hits),
             b04_atomic_load_u32(&b04_natimg_png),
             b04_atomic_load_u32(&b04_natimg_jpg),
             b04_atomic_load_u32(&b04_natimg_fallback),
             (unsigned long long)b04_natimg_decode_us,
             (unsigned long long)b04_natimg_fill_us,
             b04_atomic_load_u32(&b04_natimg_verify_ok),
             b04_atomic_load_u32(&b04_natimg_verify_bad),
             b04_atomic_load_u32(&b04_natimg_max_diff),
             (unsigned long long)b04_natimg_png_diff_bytes,
             (unsigned long long)b04_natimg_jpg_diff_pixels,
             b04_atomic_load_u32(&b04_natimg_jpg_max_diff),
             stage ? stage : "report");
    fprintf(stderr, "%s\n", line);
    b04_sw_evidence(line);
}

#endif
