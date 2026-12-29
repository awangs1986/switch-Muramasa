/* Vendored stb_image (v2.19, public domain / MIT) wrapper.
 * Compiles identically on MSVC x64 and devkitA64 ARM64.  On ARM64 the NEON
 * chroma-upsample and YCbCr->RGB kernels are enabled (STBI_NEON); the JPEG
 * IDCT stays the exact IJG 6b integer transform below (stb's own NEON IDCT is
 * a different approximation and is deliberately never selected), and the
 * x86 SSE2 IDCT stays off so both hosts produce the same pixels.  Only PNG
 * and JPEG decoders are instantiated. */
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "b04_image_stb.h"
#include "host/t27_api.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#if defined(__aarch64__) || defined(__ARM_NEON)
#define STBI_NEON
#else
#define STBI_NO_SIMD
#endif
#define STBI_NO_FAILURE_STRINGS
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_MALLOC(sz)          malloc(sz)
#define STBI_REALLOC(p, newsz)   realloc((p), (newsz))
#define STBI_FREE(p)             free(p)
#include "stb_image.h"

#define B04_NATIMG_MAX_DIM    4096u
#define B04_NATIMG_MAX_PIXELS (4u * 1024u * 1024u)

static uint32_t b04_img_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* RGBA -> BGRA (and, for the surfaces the engine stores without alpha, opaque
 * alpha) for four pixels per iteration.  This is the last full-image pass of
 * every native decode, so it runs over the whole picture: on ARM64 one
 * vqtbl1q_u8 does the R/B swap for 16 bytes at a time instead of four
 * load/swap/store pixel steps.  Byte-for-byte identical to the scalar loop
 * below (the selftest/verify mode compares the whole surface against the
 * lifted decoder). */
static void b04_img_rgba_to_bgra(uint8_t *p, size_t pixels, int keep_alpha)
{
#if defined(__aarch64__) || defined(__ARM_NEON)
    static const uint8_t shuf[16] = {
        2u, 1u, 0u, 3u, 6u, 5u, 4u, 7u, 10u, 9u, 8u, 11u, 14u, 13u, 12u, 15u
    };
    static const uint8_t amask[16] = {
        0u, 0u, 0u, 0xFFu, 0u, 0u, 0u, 0xFFu,
        0u, 0u, 0u, 0xFFu, 0u, 0u, 0u, 0xFFu
    };
    const uint8x16_t vs = vld1q_u8(shuf);
    const uint8x16_t va = vld1q_u8(amask);
    size_t i = 0u;
    for (; i + 4u <= pixels; i += 4u) {
        uint8x16_t v = vqtbl1q_u8(vld1q_u8(p + i * 4u), vs);
        if (!keep_alpha) v = vorrq_u8(v, va);
        vst1q_u8(p + i * 4u, v);
    }
    for (; i < pixels; ++i) {
        unsigned char *q = p + i * 4u;
        unsigned char r = q[0];
        q[0] = q[2];
        q[2] = r;
        if (!keep_alpha) q[3] = 0xFFu;
    }
#else
    size_t i;
    for (i = 0u; i < pixels; ++i) {
        unsigned char *q = p + i * 4u;
        unsigned char r = q[0];
        q[0] = q[2];
        q[2] = r;
        if (!keep_alpha) q[3] = 0xFFu;
    }
#endif
}

/* Returns 1 for a PNG accepted by the native path, 0 for "let the lifted
 * decoder handle it".  *color_type_out receives the IHDR color type. */
static int b04_img_png_probe(const uint8_t *src, unsigned n,
                             unsigned *w, unsigned *h, unsigned *color_type_out)
{
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (n < 33u || memcmp(src, sig, 8u) != 0) return 0;
    if (b04_img_be32(src + 8u) != 13u) return 0;
    if (memcmp(src + 12u, "IHDR", 4u) != 0) return 0;
    unsigned pw = b04_img_be32(src + 16u);
    unsigned ph = b04_img_be32(src + 20u);
    unsigned depth = src[24];
    unsigned ct = src[25];
    if (pw == 0u || ph == 0u || pw > B04_NATIMG_MAX_DIM || ph > B04_NATIMG_MAX_DIM) return 0;
    if ((uint64_t)pw * (uint64_t)ph > B04_NATIMG_MAX_PIXELS) return 0;
    /* 8-bit RGB / palette / RGBA only.  Gray, gray+alpha and 16-bit images
     * take the original lifted decoder (rare/absent in this game's UI and
     * the lifted alpha-expansion paths for them are not reproduced here). */
    if (depth != 8u) return 0;
    if (ct != 2u && ct != 3u && ct != 6u) return 0;
    /* The lifted decoder's 3-byte->4-byte expansion ignores tRNS alpha on
     * RGB/palette PNGs; fall back to it when tRNS is present so pixel
     * output stays bit-identical. */
    if (ct != 6u) {
        unsigned off = 8u;
        while (off + 12u <= n) {
            uint32_t clen = b04_img_be32(src + off);
            if (clen > n || off + 12u + clen > n) break;
            if (memcmp(src + off + 4u, "tRNS", 4u) == 0) return 0;
            if (memcmp(src + off + 4u, "IDAT", 4u) == 0) break;
            off += 12u + clen;
        }
    }
    *w = pw;
    *h = ph;
    *color_type_out = ct;
    return 1;
}

int b04_natimg_decode_stb(const uint8_t *src, unsigned n,
                          uint8_t **out, unsigned *w, unsigned *h,
                          unsigned *fmt)
{
    if (out) *out = NULL;
    if (w) *w = 0u;
    if (h) *h = 0u;
    if (fmt) *fmt = 0u;
    if (src == NULL || n < 12u || out == NULL || w == NULL || h == NULL || fmt == NULL)
        return 0;

    int is_png = (src[0] == 0x89u && src[1] == 'P' && src[2] == 'N' && src[3] == 'G');
    int is_jpg = (src[0] == 0xFFu && src[1] == 0xD8u && src[2] == 0xFFu);
    if (!is_png && !is_jpg) return 0;

    unsigned pw = 0u, ph = 0u, color_type = 0u, use_fmt = 0u;
    int keep_alpha = 0;
    if (is_png) {
        if (!b04_img_png_probe(src, n, &pw, &ph, &color_type)) return 0;
        use_fmt = (color_type == 6u) ? 0x101u : 7u;
        keep_alpha = (color_type == 6u);
    } else {
        int iw = 0, ih = 0, icomp = 0;
        if (!stbi_info_from_memory(src, (int)n, &iw, &ih, &icomp)) return 0;
        if (iw <= 0 || ih <= 0 || (unsigned)iw > B04_NATIMG_MAX_DIM ||
            (unsigned)ih > B04_NATIMG_MAX_DIM) return 0;
        if ((uint64_t)(unsigned)iw * (uint64_t)(unsigned)ih > B04_NATIMG_MAX_PIXELS) return 0;
        /* Baseline/progressive RGB and grayscale only; CMYK/4-component
         * JPEGs are left to the original decoder. */
        if (icomp != 1 && icomp != 3) return 0;
        pw = (unsigned)iw;
        ph = (unsigned)ih;
        use_fmt = 1u;
        keep_alpha = 0;
    }
    if (pw == 0u || ph == 0u || (uint64_t)pw * (uint64_t)ph > B04_NATIMG_MAX_PIXELS) return 0;
    if ((uint64_t)pw * (uint64_t)ph * 4u > 0xFFFFFFFFu) return 0;

    int dw = 0, dh = 0, dcomp = 0;
    unsigned char *rgba;
    T27_ENTER(T27_PH_IMG_STBI_DECODE, n, is_png ? 0u : 1u, pw);
    rgba = stbi_load_from_memory(src, (int)n, &dw, &dh, &dcomp, 4);
    T27_LEAVE(T27_PH_IMG_STBI_DECODE);
    if (rgba == NULL) return 0;
    if (dw <= 0 || dh <= 0 || (unsigned)dw != pw || (unsigned)dh != ph) {
        stbi_image_free(rgba);
        return 0;
    }

    /* RGBA -> BGRA, forcing opaque alpha for surfaces the engine stores as
     * RGB only (JPEG, RGB/palette PNG).  RGBA PNG keeps its straight alpha
     * bytes untouched.
     *
     * The original lifted PNG loader rounds an odd image width up to the
     * next even width (`if (width & 1) width++` before computing its row
     * bytes and object width) because its row conversion/row-table runs on
     * 2-pixel blocks.  The extra pixel at the end of every row is never
     * written by the row decoder, so it stays the zero-initialised pad from
     * b04_alloc_aligned (00 00 00 00).  Reproduce that here so the object
     * dimensions, row stride and pad bytes are identical; verify mode in
     * natimg.inc checks the padding against the lifted object. */
    unsigned out_w = pw;
    if (is_png && (pw & 1u)) {
        out_w = pw + 1u;
        if ((uint64_t)out_w * (uint64_t)ph > B04_NATIMG_MAX_PIXELS ||
            (uint64_t)out_w * (uint64_t)ph * 4u > 0xFFFFFFFFu) {
            stbi_image_free(rgba);
            return 0;
        }
        unsigned char *pad = (unsigned char *)calloc((size_t)out_w * (size_t)ph, 4u);
        if (pad == NULL) {
            stbi_image_free(rgba);
            return 0;
        }
        T27_ENTER(T27_PH_IMG_CONVERT, (uint64_t)pw * (uint64_t)ph, 1, keep_alpha);
        for (unsigned y = 0; y < ph; ++y) {
            const unsigned char *srow = rgba + (size_t)y * (size_t)pw * 4u;
            unsigned char *drow = pad + (size_t)y * (size_t)out_w * 4u;
            for (unsigned x = 0; x < pw; ++x) {
                const unsigned char *s = srow + (size_t)x * 4u;
                unsigned char *d = drow + (size_t)x * 4u;
                d[0] = s[2];
                d[1] = s[1];
                d[2] = s[0];
                d[3] = keep_alpha ? s[3] : 0xFFu;
            }
        }
        T27_LEAVE(T27_PH_IMG_CONVERT);
        stbi_image_free(rgba);
        rgba = pad;
    } else {
        size_t pixels = (size_t)pw * (size_t)ph;
        T27_ENTER(T27_PH_IMG_CONVERT, (uint64_t)pixels, 0, keep_alpha);
        b04_img_rgba_to_bgra(rgba, pixels, keep_alpha);
        T27_LEAVE(T27_PH_IMG_CONVERT);
    }

    *out = (uint8_t *)rgba;
    *w = out_w;
    *h = ph;
    *fmt = use_fmt;
    return 1;
}
