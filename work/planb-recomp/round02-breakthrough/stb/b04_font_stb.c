/*
 * b04_font_stb.c - portable TrueType glyph backend for the B04 harness.
 *
 * See stb/b04_font_stb.h for the contract.  Everything below is plain C99 and
 * is compiled identically for Windows x64 and Switch ARM64, so a glyph the
 * Win64 host rasterizes with B04_FONT_BACKEND=stb is the same glyph the NRO
 * rasterizes on console.
 *
 * Layout facts this file preserves, all measured against real GDI:
 *   - rows of every GGO_* bitmap are padded to a multiple of 4 bytes,
 *   - GGO_GRAY8_BITMAP has 65 levels (0..64), GGO_GRAY4 17 (0..16),
 *     GGO_GRAY2 5 (0..4),
 *   - GGO_BITMAP packs 1 bit per pixel, most significant bit leftmost,
 *   - GGO_METRICS reports gmBlackBoxX/Y as the ink box, gmptGlyphOrigin as the
 *     ink box left edge and top edge relative to the baseline,
 *   - an '@' face rotates every glyph 90 degrees counter-clockwise about the
 *     centre of the em box, and the metrics are rotated with the ink.  For
 *     SimHei at lfHeight=-20 the centre is ((20/2), (17-3)/2) = (10, 7), which
 *     reproduces GDI's boxes exactly (one: 18x3 at (1,9) -> 3x18 at (8,16)).
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "b04_font_stb.h"
#include "cp936_to_ucs2.h"
#include "b04_horizontal.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#if defined(_WIN32)
#  include <windows.h>
#elif defined(__SWITCH__)
#  include <switch.h>
#endif

#define B04_STB_MAX_FACES 32

typedef struct {
    int used;
    uint32_t generation;
    int32_t lf_height;
    int32_t pixel_height;
    int32_t weight;
    int vertical;
    float scale;
    int32_t ascent;
    int32_t descent;
    int32_t max_char_width;
} B04StbFace;

static stbtt_fontinfo g_font;
static int g_font_ok;
static const unsigned char *g_font_data;
static size_t g_font_size;
static unsigned char *g_font_owned;
static char g_font_source[200];
static int g_init_failed;
static int g_pl_inited;
static B04StbFace g_faces[B04_STB_MAX_FACES];
static uint32_t g_face_generation;
static uint32_t g_font_generation;
static unsigned long g_calls;
static unsigned long g_mapped;
static unsigned long g_missing;
static int g_log_budget = 24;

/* PLANB T26 P1: opt-in rendered glyph cache.  The key includes face and font
 * generations so a reused face slot or reloaded font can never serve stale
 * bytes.  Only glyph outputs up to 1 KiB are cached; larger or truncated
 * bitmap requests go through the original uncached code. */
#define B04_STB_CACHE_SLOTS 1024u
#define B04_STB_CACHE_MAX 1024u
#define B04_STB_P1_MAX_CASE 8192u
typedef struct {
    uint32_t valid;
    uint32_t slot;
    uint32_t cp936;
    uint32_t format;
    uint32_t face_gen;
    uint32_t font_gen;
    uint32_t len;
    uint8_t data[B04_STB_CACHE_MAX];
} B04StbGlyphCacheEntry;
static B04StbGlyphCacheEntry g_glyph_cache[B04_STB_CACHE_SLOTS];
static int g_p1_mode = -1;
static unsigned long g_p1_hits;
static unsigned long g_p1_misses;
static unsigned long g_p1_verify_checks;
static unsigned long g_p1_verify_bad;
static unsigned long g_p1_cached_bytes;

/* --- serialization ------------------------------------------------------
 * The guest render thread is the only caller in practice, but GetGlyphOutline
 * is also reachable from the asset/loader threads, and stb_truetype keeps
 * scratch state inside the fontinfo it is handed.  A spin lock keeps the
 * backend re-entrant without pulling in Win32-only primitives. */
#if defined(_WIN32)
static volatile LONG g_lock;
static void b04_stb_lock(void)
{
    while (InterlockedCompareExchange(&g_lock, 1, 0) != 0) Sleep(0);
}
static void b04_stb_unlock(void)
{
    InterlockedExchange(&g_lock, 0);
}
#else
static volatile int g_lock;
static void b04_stb_lock(void)
{
    while (__atomic_exchange_n(&g_lock, 1, __ATOMIC_ACQUIRE)) {
        /* spin: rasterization is microseconds */
    }
}
static void b04_stb_unlock(void)
{
    __atomic_store_n(&g_lock, 0, __ATOMIC_RELEASE);
}
#endif

/* --- exact CP936 ------------------------------------------------------- */
uint16_t b04_stbfont_cp936_to_ucs2(uint32_t cp936)
{
    if (cp936 == 0u) return 0xFFFDu;
    if (cp936 <= 0xFFu) return (uint16_t)cp936;
    {
        uint32_t lead = (cp936 >> 8) & 0xFFu;
        uint32_t trail = cp936 & 0xFFu;
        uint16_t u = b04_cp936_table_lookup(lead, trail);
        if (u != 0u) return u;
    }
    return (uint16_t)(cp936 & 0xFFu);
}

static uint16_t cp936_is_pair(uint32_t cp936)
{
    if (cp936 <= 0xFFu) return 0u;
    {
        uint32_t lead = (cp936 >> 8) & 0xFFu;
        uint32_t trail = cp936 & 0xFFu;
        return b04_cp936_table_lookup(lead, trail);
    }
}

const char *b04_stbfont_utf8(uint32_t cp936)
{
    static char buf[4][64];
    static unsigned slot;
    char *out = buf[slot++ & 3u];
    uint16_t u = cp936_is_pair(cp936);
    unsigned n = 0;
    if (u == 0u) u = b04_stbfont_cp936_to_ucs2(cp936);
    if (u < 0x80u) {
        out[n++] = (char)u;
    } else if (u < 0x800u) {
        out[n++] = (char)(0xC0u | (u >> 6));
        out[n++] = (char)(0x80u | (u & 0x3Fu));
    } else {
        out[n++] = (char)(0xE0u | (u >> 12));
        out[n++] = (char)(0x80u | ((u >> 6) & 0x3Fu));
        out[n++] = (char)(0x80u | (u & 0x3Fu));
    }
    out[n] = 0;
    return out;
}

/* --- PLANB T26 P1 mode ------------------------------------------------ */
static int b04_stb_p1_mode(void)
{
    char buf[32] = {0};
    if (g_p1_mode >= 0) return g_p1_mode;
#ifdef __SWITCH__
    {
        FILE *f = fopen("sdmc:/muramasa/b04-t26-p1.txt", "rb");
        if (f != NULL) {
            if (!fgets(buf, sizeof(buf), f)) buf[0] = 0;
            fclose(f);
        }
    }
#else
    {
        const char *v = getenv("B04_T26_P1");
        if (v != NULL && strlen(v) < sizeof(buf)) memcpy(buf, v, strlen(v) + 1u);
    }
#endif
    buf[strcspn(buf, "\r\n \t")] = 0;
    g_p1_mode = 0;
    if (buf[0] != 0 && strcmp(buf, "0") != 0 && strcmp(buf, "off") != 0) {
        g_p1_mode = strstr(buf, "verify") != NULL ? 2 : 1;
        fprintf(stderr, "T26_P1 mode=%s\n", g_p1_mode == 2 ? "verify" : "native");
    }
    return g_p1_mode;
}

static int g_p2_mode = -1;
static int b04_stb_p2_mode(void)
{
    char buf[32] = {0};
    if (g_p2_mode >= 0) return g_p2_mode;
#ifdef __SWITCH__
    {
        FILE *f = fopen("sdmc:/muramasa/b04-t26-p2.txt", "rb");
        if (f != NULL) {
            if (!fgets(buf, sizeof(buf), f)) buf[0] = 0;
            fclose(f);
        }
    }
#else
    {
        const char *v = getenv("B04_T26_P2");
        if (v != NULL && strlen(v) < sizeof(buf)) memcpy(buf, v, strlen(v) + 1u);
    }
#endif
    buf[strcspn(buf, "\r\n \t")] = 0;
    g_p2_mode = 0;
    if (buf[0] != 0 && strcmp(buf, "0") != 0 && strcmp(buf, "off") != 0) {
        g_p2_mode = 1;
        fprintf(stderr, "T26_P2 mode=native\n");
    }
    return g_p2_mode;
}

/* --- font data --------------------------------------------------------- */

static const char *sfnt_description(const unsigned char *d, size_t size, int off)
{
    static char buf[4][160];
    static unsigned slot;
    char *out = buf[slot++ & 3u];
    const char *kind = "unknown";
    int has_glyf = 0, has_cff = 0;
    unsigned tables = 0u;
    size_t base;
    if (d == NULL || size < 12u) {
        snprintf(out, 160, "too-small");
        return out;
    }
    base = (size_t)off;
    if (base + 12u > size) base = 0u;
    if (memcmp(d + base, "OTTO", 4) == 0) kind = "OTTO";
    else if (memcmp(d + base, "\0\1\0\0", 4) == 0) kind = "TrueType";
    else if (memcmp(d + base, "true", 4) == 0) kind = "true";
    else if (memcmp(d + base, "ttcf", 4) == 0) kind = "ttcf";
    else if (memcmp(d + base, "wOFF", 4) == 0) kind = "wOFF";
    else if (memcmp(d + base, "wOF2", 4) == 0) kind = "wOF2";
    if (base + 12u <= size) {
        unsigned n = ((unsigned)d[base + 4] << 8) | d[base + 5];
        if (n > 64u) n = 64u;
        for (unsigned i = 0; i < n; ++i) {
            size_t rec = base + 12u + (size_t)i * 16u;
            if (rec + 4u > size) break;
            ++tables;
            if (memcmp(d + rec, "glyf", 4) == 0) has_glyf = 1;
            if (memcmp(d + rec, "CFF ", 4) == 0) has_cff = 1;
            if (memcmp(d + rec, "CFF2", 4) == 0) has_cff = 1;
        }
    }
    snprintf(out, 160, "%s/tables=%u/glyf=%d/cff=%d", kind, tables, has_glyf, has_cff);
    return out;
}

/* Attempt to use a font blob.  Returns 1 on success.  `owned` is set when the
 * blob was read from disk (and must be freed on shutdown); shared-font memory
 * is owned by libnx and must never be freed here. */
static int try_font(const unsigned char *data, size_t size, const char *label,
                    unsigned char *owned)
{
    int offset;
    if (data == NULL || size < 64u) {
        fprintf(stderr, "STB_FONT_REJECT label=%s reason=empty size=%u\n",
                label, (unsigned)size);
        return 0;
    }
    offset = stbtt_GetFontOffsetForIndex(data, 0);
    if (offset < 0 || (size_t)offset >= size) offset = 0;
    if (!stbtt_InitFont(&g_font, data, offset)) {
        fprintf(stderr, "STB_FONT_REJECT label=%s reason=stbtt_InitFont size=%u kind=%s\n",
                label, (unsigned)size, sfnt_description(data, size, offset));
        return 0;
    }
    g_font_ok = 1;
    g_font_data = data;
    g_font_size = size;
    g_font_owned = owned;
    ++g_font_generation;
    if (g_font_generation == 0u) g_font_generation = 1u;
    snprintf(g_font_source, sizeof(g_font_source), "%s [%s, %u bytes]",
             label, sfnt_description(data, size, offset), (unsigned)size);
    fprintf(stderr, "STB_FONT_LOAD source=%s offset=0x%x glyphs=%d advance_scale=1\n",
            g_font_source, offset, g_font.numGlyphs > 0 ? g_font.numGlyphs : 0);
    return 1;
}

static unsigned char *read_file(const char *path, size_t *out_size)
{
    FILE *f;
    long len;
    unsigned char *buf;
    *out_size = 0;
    if (path == NULL || path[0] == 0) return NULL;
    f = fopen(path, "rb");
    if (f == NULL) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    len = ftell(f);
    if (len <= 0) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    buf = (unsigned char *)malloc((size_t)len);
    if (buf == NULL) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)len, f) != (size_t)len) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_size = (size_t)len;
    return buf;
}

static int try_file(const char *path)
{
    size_t size = 0;
    unsigned char *data;
    char label[200];
    if (path == NULL || path[0] == 0) return 0;
#ifdef __SWITCH__
    extern unsigned char *b04_s20_read_font(const char *,size_t *,
                                           unsigned char *(*)(const char *,size_t *));
    data=b04_s20_read_font(path,&size,read_file);
#else
    data = read_file(path, &size);
#endif
    if (data == NULL) {
        fprintf(stderr, "STB_FONT_FILE_MISS path=%s\n", path);
        return 0;
    }
    snprintf(label, sizeof(label), "%s", path);
    if (try_font(data, size, label, data)) return 1;
    free(data);
    return 0;
}

#if defined(__SWITCH__)
static int try_shared_font(PlSharedFontType type, const char *name)
{
    PlFontData font;
    memset(&font, 0, sizeof(font));
    Result rc = plGetSharedFontByType(&font, type);
    if (R_FAILED(rc) || font.address == NULL || font.size == 0u) {
        fprintf(stderr, "STB_FONT_SHARED_MISS type=%s rc=0x%08x\n", name, (unsigned)rc);
        return 0;
    }
    fprintf(stderr, "STB_FONT_SHARED type=%s address=%p size=%u\n",
            name, font.address, (unsigned)font.size);
    /* font.address/font.size go straight into stbtt_InitFont: no copy, and the
     * shared memory stays valid because plExit() is deferred to shutdown. */
    return try_font((const unsigned char *)font.address, (size_t)font.size, name, NULL);
}
#endif

static int load_font(void)
{
    const char *env = getenv("B04_FONT_FILE");
    char tried[512];
    tried[0] = 0;
    if (env != NULL && env[0] != '\0') {
        if (try_file(env)) return 1;
        snprintf(tried + strlen(tried), sizeof(tried) - strlen(tried), "env:%s ", env);
    }
#if defined(__SWITCH__)
    if (try_file("sdmc:/muramasa/font.ttf")) return 1;
    snprintf(tried + strlen(tried), sizeof(tried) - strlen(tried),
             "sdmc:/muramasa/font.ttf ");
    /* Shared fonts are OpenType containers; pl:u hands us the raw file. */
    if (R_SUCCEEDED(plInitialize(PlServiceType_User))) {
        g_pl_inited = 1;
        if (try_shared_font(PlSharedFontType_ChineseSimplified, "pl-shared-cn")) return 1;
        if (try_shared_font(PlSharedFontType_ExtChineseSimplified, "pl-shared-cn-ext")) return 1;
        if (try_shared_font(PlSharedFontType_Standard, "pl-shared-standard")) return 1;
        if (try_shared_font(PlSharedFontType_ChineseTraditional, "pl-shared-cn-trad")) return 1;
    } else {
        fprintf(stderr, "STB_FONT_SHARED_INIT_FAIL plInitialize\n");
    }
#elif defined(_WIN32)
    if (try_file("C:\\Windows\\Fonts\\simhei.ttf")) return 1;
    snprintf(tried + strlen(tried), sizeof(tried) - strlen(tried),
             "simhei.ttf ");
    if (try_file("C:\\Windows\\Fonts\\msyh.ttc")) return 1;
    if (try_file("C:\\Windows\\Fonts\\msyh.ttf")) return 1;
    if (try_file("C:\\Windows\\Fonts\\simsun.ttc")) return 1;
    if (try_file("C:\\Windows\\Fonts\\simsun.ttf")) return 1;
    if (try_file("C:\\Windows\\Fonts\\deng.ttf")) return 1;
    snprintf(tried + strlen(tried), sizeof(tried) - strlen(tried),
             "msyh/simsun/deng");
#endif
    fprintf(stderr, "STB_FONT_NONE tried=%s\n", tried);
    snprintf(g_font_source, sizeof(g_font_source), "no font (%s)", tried);
    return 0;
}

int b04_stbfont_ready(void)
{
    return g_font_ok;
}

int b04_stbfont_ensure(void)
{
    if (g_font_ok) return 0;
    if (g_init_failed) return -1;
    if (!load_font()) {
        g_init_failed = 1;
        return -1;
    }
    return 0;
}

const char *b04_stbfont_source(void)
{
    return g_font_source[0] ? g_font_source : "(not initialised)";
}

void b04_stbfont_stats(unsigned long *calls, unsigned long *mapped,
                       unsigned long *missing)
{
    if (calls) *calls = g_calls;
    if (mapped) *mapped = g_mapped;
    if (missing) *missing = g_missing;
}

void b04_stbfont_shutdown(void)
{
    if (g_font_owned != NULL) {
        free(g_font_owned);
        g_font_owned = NULL;
    }
    g_font_data = NULL;
    g_font_ok = 0;
    g_init_failed = 0;
    ++g_font_generation;
    if (g_font_generation == 0u) g_font_generation = 1u;
#if defined(__SWITCH__)
    if (g_pl_inited) {
        plExit();
        g_pl_inited = 0;
    }
#endif
}

/* --- faces ------------------------------------------------------------- */

static int32_t pixel_height_from_lf(int32_t lf_height)
{
    int32_t h = lf_height < 0 ? -lf_height : lf_height;
    if (h == 0) h = 16;
    if (h < 6) h = 6;
    if (h > 128) h = 128;
    return h;
}

int b04_stbfont_create(int32_t lf_height, int32_t weight, int vertical)
{
    int slot = -1;
    int va, vd, vlg;
    int32_t px;
    int requested_vertical = vertical ? 1 : 0;
    if (b04_stbfont_ensure() != 0) return -1;
    /* PLANB-51: with B04_FONT_UPRIGHT=1 (and horizontal text mode on) the
     * '@' face rotation and the punctuation/bracket re-centring that goes
     * with it are switched off at the face level, so every glyph is rendered
     * with the ordinary horizontal baseline and advance.  The shipped
     * horizontal ADV scripts ask for the non-'@' face anyway; the flag is the
     * diagnostic for any leftover '@' request. */
    if (vertical && b04_horizontal_font_upright()) vertical = 0;
    for (unsigned i = 0; i < B04_STB_MAX_FACES; ++i) {
        if (!g_faces[i].used) { slot = (int)i; break; }
    }
    if (slot < 0) return -1;
    px = pixel_height_from_lf(lf_height);
    memset(&g_faces[slot], 0, sizeof(g_faces[slot]));
    g_faces[slot].used = 1;
    g_faces[slot].generation = ++g_face_generation;
    if (g_faces[slot].generation == 0u)
        g_faces[slot].generation = ++g_face_generation;
    g_faces[slot].lf_height = lf_height;
    g_faces[slot].pixel_height = px;
    g_faces[slot].weight = weight;
    g_faces[slot].vertical = vertical ? 1 : 0;
    g_faces[slot].scale = stbtt_ScaleForPixelHeight(&g_font, (float)px);
    stbtt_GetFontVMetrics(&g_font, &va, &vd, &vlg);
    {
        int32_t ascent = (int32_t)((float)va * g_faces[slot].scale + 0.5f);
        if (ascent < px / 2) ascent = px / 2;
        if (ascent > px - 1) ascent = px - 1;
        g_faces[slot].ascent = ascent;
        g_faces[slot].descent = px - ascent;
    }
    g_faces[slot].max_char_width = px;
    fprintf(stderr,
            "STB_FONT_FACE slot=%d lf_h=%d px=%d weight=%d vertical=%d "
            "requested_vertical=%d "
            "ascent=%d descent=%d scale=%.4f\n",
            slot, (int)lf_height, (int)px, (int)weight, (int)vertical,
            requested_vertical,
            (int)g_faces[slot].ascent, (int)g_faces[slot].descent,
            (double)g_faces[slot].scale);
    return slot;
}

void b04_stbfont_release(int slot)
{
    if (slot < 0 || slot >= (int)B04_STB_MAX_FACES) return;
    g_faces[slot].used = 0;
    g_faces[slot].generation = 0u;
}

static B04StbFace *face_of(int slot)
{
    if (slot < 0 || slot >= (int)B04_STB_MAX_FACES) return NULL;
    if (!g_faces[slot].used) return NULL;
    return &g_faces[slot];
}

void b04_stbfont_text_metrics(int slot, B04StbTextMetrics *out)
{
    B04StbFace *f = face_of(slot);
    int32_t px = f ? f->pixel_height : 16;
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    out->height = px;
    out->ascent = f ? f->ascent : (px * 3) / 4;
    out->descent = f ? f->descent : px - (px * 3) / 4;
    out->internal_leading = 0;
    out->external_leading = (px + 3) / 7;   /* GDI reports 3 at 20px */
    out->ave_char_width = px / 2;
    out->max_char_width = px;
    out->weight = f ? f->weight : 400;
    out->charset = 134u;                    /* GB2312_CHARSET */
}

extern void b04_sw_evidence(const char *text);

/* --- glyph geometry ---------------------------------------------------- */

typedef struct {
    int glyph;
    uint16_t ucs2;
    int32_t bx, by;      /* black box, after any vertical rotation */
    int32_t ox, oy;      /* ink origin relative to the baseline */
    int32_t incx, incy;  /* cell advance */
    int vert_class;      /* 0 = ideograph, 1 = small punctuation,
                            2 = bracket, 3 = stays unrotated */
    int rotated;         /* the ink below is rotated 90 degrees CCW */
    int blank;           /* no ink: GDI still reports a 1x1 box at (0,0) */
    int32_t uw, uh;      /* upright (unrotated) ink box, for rasterizing */
} B04StbShape;

#define B04_STB_SHAPE_SLOTS 1024u
typedef struct {
    uint32_t valid;
    uint32_t slot;
    uint32_t cp936;
    uint32_t face_gen;
    uint32_t font_gen;
    int32_t ret;
    B04StbShape shape;
} B04StbShapeCacheEntry;
static B04StbShapeCacheEntry g_shape_cache[B04_STB_SHAPE_SLOTS];
static unsigned long g_p2_hits;
static unsigned long g_p2_misses;

/* How GDI's '@' face treats a character, measured one glyph at a time against
 * real GDI with SimHei at lfHeight=-20:
 *   - ideographs and kana are rotated 90 degrees CCW about the em centre
 *     (one: 18x3 at (1,9) -> 3x18 at (8,16), this: 19x19 -> 19x19 at (0,16)),
 *   - small punctuation is rotated and re-centred at the top of the cell
 *     (comma: 4x7 at (2,3) -> 7x3 at (6,14)),
 *   - brackets are rotated and centred horizontally (open paren -> (7,17)),
 *   - ASCII, Latin and the em dash are left exactly as designed
 *     (A stays 10x14 with the same origin; the em dash stays 20x2 at (0,8)).
 * Reproducing that per-character choice is what makes a stb_truetype frame
 * line up with the GDI frame produced by the same guest calls. */
static int vertical_class(uint16_t u)
{
    switch (u) {
    case 0x3001: case 0x3002: case 0x3005: case 0xFF0C: case 0xFF0E:
    case 0xFF1A: case 0xFF1B: case 0xFF01: case 0xFF1F: case 0x2026:
        return 1;
    case 0xFF08: case 0xFF09: case 0x3008: case 0x3009: case 0x300A:
    case 0x300B: case 0x300C: case 0x300D: case 0x300E: case 0x300F:
    case 0x3010: case 0x3011: case 0x3014: case 0x3015: case 0x3016:
    case 0x3017: case 0x3018: case 0x3019: case 0x301A: case 0x301B:
    case 0xFF3B: case 0xFF3D: case 0xFF5B: case 0xFF5D:
        return 2;
    default:
        break;
    }
    if (u >= 0x3000u && u <= 0x303Fu) return 1;
    if (u >= 0x3400u && u <= 0x4DBFu) return 0;
    if (u >= 0x4E00u && u <= 0x9FFFu) return 0;
    if (u >= 0xF900u && u <= 0xFAFFu) return 0;
    if (u >= 0x3040u && u <= 0x30FFu) return 0;
    if (u >= 0xAC00u && u <= 0xD7A3u) return 0;
    return 3;
}

static int vertical_rotate_mode(void)
{
    static int mode = -1;
    if (mode < 0) {
        const char *v = getenv("B04_STB_VERTICAL");
        /* rotate (default, GDI parity), upright (diagnostic: no rotation) */
        mode = (v != NULL && (v[0] == 'u' || v[0] == 'U')) ? 0 : 1;
    }
    return mode;
}

static int shape_of(B04StbFace *f, uint32_t cp936, B04StbShape *s)
{
    int bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
    int adv = 0, lsb = 0;
    uint16_t ucs2 = cp936_is_pair(cp936);
    if (ucs2 == 0u) ucs2 = b04_stbfont_cp936_to_ucs2(cp936);
    memset(s, 0, sizeof(*s));
    s->ucs2 = ucs2;
    s->glyph = stbtt_FindGlyphIndex(&g_font, (int)ucs2);
    if (s->glyph == 0 && ucs2 != 0u) return -1;
    stbtt_GetGlyphBitmapBoxSubpixel(&g_font, s->glyph, f->scale, f->scale,
                                    0.0f, 0.0f, &bx0, &by0, &bx1, &by1);
    stbtt_GetGlyphHMetrics(&g_font, s->glyph, &adv, &lsb);
    (void)lsb;
    s->bx = bx1 - bx0;
    s->by = by1 - by0;
    s->uw = s->bx;
    s->uh = s->by;
    s->ox = bx0;
    s->oy = -by0;
    s->incx = (int32_t)((float)adv * f->scale + 0.5f);
    s->incy = 0;
    s->vert_class = f->vertical ? vertical_class(ucs2) : 3;
    if (s->uw <= 0 || s->uh <= 0) {
        /* GDI never reports a zero-sized black box: an empty glyph (the
         * ideographic space U+3000 most notably) comes back as 1x1 at (0,0)
         * with a 0-byte bitmap.  The guest divides the returned byte count by
         * the box width, so a 0 here is a hard divide-by-zero at 0x4420E3. */
        s->blank = 1;
        s->uw = 1;
        s->uh = 1;
        s->bx = 1;
        s->by = 1;
        s->ox = 0;
        s->oy = 0;
        s->rotated = 0;
        return 0;
    }
    if (f->vertical && vertical_rotate_mode() && s->vert_class != 3) {
        /* 90 degree CCW rotation; the em box centre is ((incx)/2,
         * (ascent-descent)/2), which is (10, 7) for SimHei at 20px. */
        int32_t cx = s->incx / 2;
        int32_t cy = (f->ascent - f->descent) / 2;
        int32_t old_bx = s->bx;
        int32_t old_ox = s->ox;
        int32_t old_oy = s->oy;
        s->bx = s->by;
        s->by = old_bx;
        s->ox = cx + cy - old_oy;
        s->oy = cy + old_ox + old_bx - cx;
        s->rotated = 1;
        if (s->vert_class == 1) {
            /* Small punctuation sits centred at the top of the cell. */
            s->ox = (f->max_char_width - s->bx) / 2;
            s->oy = f->ascent - 2;
            if (s->oy < s->by) s->oy = s->by;
        } else if (s->vert_class == 2) {
            /* Brackets sit centred horizontally, full em height. */
            s->ox = (f->max_char_width - s->bx) / 2;
            if (s->bx > f->max_char_width) s->ox = 0;
            s->oy = f->ascent;
            if (s->by > f->ascent) s->oy = s->by;
        }
    }
    return 0;
}

static uint32_t b04_stb_shape_index(uint32_t slot, uint32_t face_gen,
                                   uint32_t font_gen, uint32_t cp936)
{
    uint32_t h = 2166136261u;
    h = (h ^ slot) * 16777619u;
    h = (h ^ face_gen) * 16777619u;
    h = (h ^ font_gen) * 16777619u;
    h = (h ^ cp936) * 16777619u;
    return (h ^ (h >> 16)) & (B04_STB_SHAPE_SLOTS - 1u);
}

static int b04_stb_shape_cached(B04StbFace *f, int slot, uint32_t cp936,
                                B04StbShape *out)
{
    B04StbShapeCacheEntry *e;
    uint32_t idx;
    int r;
    if (b04_stb_p2_mode() == 0) return shape_of(f, cp936, out);
    idx = b04_stb_shape_index((uint32_t)slot, f->generation,
                              g_font_generation, cp936);
    e = &g_shape_cache[idx];
    if (e->valid && e->slot == (uint32_t)slot && e->cp936 == cp936 &&
        e->face_gen == f->generation && e->font_gen == g_font_generation) {
        ++g_p2_hits;
        *out = e->shape;
        return e->ret;
    }
    r = shape_of(f, cp936, out);
    ++g_p2_misses;
    e->valid = 1u;
    e->slot = (uint32_t)slot;
    e->cp936 = cp936;
    e->face_gen = f->generation;
    e->font_gen = g_font_generation;
    e->ret = (int32_t)r;
    if (r == 0) e->shape = *out;
    else memset(&e->shape, 0, sizeof(e->shape));
    return r;
}

static uint32_t format_stride(uint32_t width)
{
    return ((width + 3u) / 4u) * 4u;   /* GDI pads every GGO_* row to 4 bytes */
}

int b04_stbfont_metrics(int slot, uint32_t cp936, B04StbGlyph *out)
{
    B04StbFace *f = face_of(slot);
    B04StbShape s;
    if (f == NULL || out == NULL) return -1;
    b04_stb_lock();
    if (b04_stb_shape_cached(f, slot, cp936, &s) != 0) {
        b04_stb_unlock();
        return -1;
    }
    b04_stb_unlock();
    out->black_box_x = s.bx;
    out->black_box_y = s.by;
    out->origin_x = s.ox;
    out->origin_y = s.oy;
    out->cell_inc_x = s.incx;
    out->cell_inc_y = s.incy;
    return 0;
}

static int b04_stb_render_formatted_locked(B04StbFace *f, const B04StbShape *s,
                                           uint32_t format, uint8_t *dst,
                                           uint32_t written, uint32_t need)
{
    unsigned char *bitmap;
    unsigned char *rot;
    uint32_t stride = format_stride((uint32_t)s->bx);
    uint32_t w = (uint32_t)s->bx;
    uint32_t h = (uint32_t)s->by;
    (void)need;
    bitmap = (unsigned char *)malloc((size_t)s->uw * (size_t)s->uh + 4u);
    if (bitmap == NULL) return -1;
    memset(bitmap, 0, (size_t)s->uw * (size_t)s->uh + 4u);
    stbtt_MakeGlyphBitmapSubpixel(&g_font, bitmap, s->uw, s->uh, s->uw,
                                  f->scale, f->scale, 0.0f, 0.0f, s->glyph);
    if (s->rotated) {
        int32_t rw = s->uh;
        int32_t rh = s->uw;
        rot = (unsigned char *)malloc((size_t)rw * (size_t)rh + 4u);
        if (rot == NULL) {
            free(bitmap);
            return -1;
        }
        for (int32_t v2 = 0; v2 < rh; ++v2) {
            for (int32_t u2 = 0; u2 < rw; ++u2) {
                int32_t su = s->uw - 1 - v2;
                int32_t sv = u2;
                unsigned char px = 0;
                if (su >= 0 && su < s->uw && sv >= 0 && sv < s->uh)
                    px = bitmap[(size_t)sv * (size_t)s->uw + (size_t)su];
                rot[(size_t)v2 * (size_t)rw + (size_t)u2] = px;
            }
        }
        free(bitmap);
        bitmap = rot;
    }
    memset(dst, 0, written);
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            unsigned cov = bitmap[(size_t)y * (size_t)w + (size_t)x];
            uint32_t off = y * stride + x;
            if (off >= written) continue;
            if (format == B04_STB_FMT_BITMAP) {
                if (cov >= 128u) dst[off / 8u] |= (uint8_t)(0x80u >> (x & 7u));
            } else if (format == B04_STB_FMT_GRAY2) {
                dst[off] = (uint8_t)((cov * 4u + 127u) / 255u);
            } else if (format == B04_STB_FMT_GRAY4) {
                dst[off] = (uint8_t)((cov * 16u + 127u) / 255u);
            } else {
                dst[off] = (uint8_t)((cov * 64u + 127u) / 255u);
            }
        }
    }
    free(bitmap);
    return 0;
}

static uint32_t b04_stb_cache_index(uint32_t slot, uint32_t face_gen,
                                    uint32_t font_gen, uint32_t cp936,
                                    uint32_t format)
{
    uint32_t h = 2166136261u;
    h = (h ^ slot) * 16777619u;
    h = (h ^ face_gen) * 16777619u;
    h = (h ^ font_gen) * 16777619u;
    h = (h ^ cp936) * 16777619u;
    h = (h ^ format) * 16777619u;
    return (h ^ (h >> 16)) & (B04_STB_CACHE_SLOTS - 1u);
}

static int32_t b04_stbfont_glyph_p1(B04StbFace *f, int slot, uint32_t cp936,
                                    uint32_t format, uint8_t *out,
                                    uint32_t out_cap)
{
    B04StbShape s;
    B04StbGlyphCacheEntry *e;
    unsigned char *ref;
    uint32_t stride, need, written;
    uint32_t index;
    int cacheable = 0, hit = 0, mode = b04_stb_p1_mode();
    int32_t result;
    ++g_calls;
    b04_stb_lock();
    if (b04_stb_shape_cached(f, slot, cp936, &s) != 0) {
        b04_stb_unlock();
        ++g_missing;
        return -1;
    }
    ++g_mapped;
    if (format == B04_STB_FMT_METRICS) {
        b04_stb_unlock();
        return 0;
    }
    if (s.blank) {
        b04_stb_unlock();
        return 0;
    }
    stride = format_stride((uint32_t)s.bx);
    need = stride * (uint32_t)s.by;
    if (need == 0u) {
        b04_stb_unlock();
        return 0;
    }
    written = need;
    if (out != NULL && out_cap > 0u && out_cap < written) written = out_cap;
    cacheable = mode != 0 && need <= B04_STB_CACHE_MAX &&
                !(format == B04_STB_FMT_BITMAP && written < need);
    if (cacheable) {
        index = b04_stb_cache_index((uint32_t)slot, f->generation,
                                    g_font_generation, cp936, format);
        e = &g_glyph_cache[index];
        if (e->valid && e->slot == (uint32_t)slot &&
            e->cp936 == cp936 && e->format == format &&
            e->face_gen == f->generation &&
            e->font_gen == g_font_generation && e->len == need) hit = 1;
    }
    if (hit) {
        ++g_p1_hits;
        g_p1_cached_bytes += written;
        if (mode == 2) {
            uint8_t refbuf[B04_STB_CACHE_MAX];
            if (b04_stb_render_formatted_locked(f, &s, format, refbuf,
                                                need, need) != 0) {
                b04_stb_unlock();
                return -1;
            }
            ++g_p1_verify_checks;
            if (memcmp(refbuf, e->data, need) != 0) {
                ++g_p1_verify_bad;
                memcpy(e->data, refbuf, need);
                if (out != NULL && out_cap > 0u && written != 0u)
                    memcpy(out, refbuf, written);
            } else if (out != NULL && out_cap > 0u && written != 0u) {
                memcpy(out, e->data, written);
            }
        } else if (out != NULL && out_cap > 0u && written != 0u) {
            memcpy(out, e->data, written);
        }
    } else {
        uint32_t render_len = cacheable ? need : written;
        ref = (unsigned char *)malloc(need != 0u ? need : 1u);
        if (ref == NULL) {
            b04_stb_unlock();
            return -1;
        }
        if (b04_stb_render_formatted_locked(f, &s, format, ref, render_len,
                                            need) != 0) {
            free(ref);
            b04_stb_unlock();
            return -1;
        }
        if (mode != 0) ++g_p1_misses;
        if (cacheable) {
            index = b04_stb_cache_index((uint32_t)slot, f->generation,
                                        g_font_generation, cp936, format);
            e = &g_glyph_cache[index];
            e->valid = 1u;
            e->slot = (uint32_t)slot;
            e->cp936 = cp936;
            e->format = format;
            e->face_gen = f->generation;
            e->font_gen = g_font_generation;
            e->len = need;
            memcpy(e->data, ref, need);
        }
        if (out != NULL && out_cap > 0u && written != 0u)
            memcpy(out, ref, written);
        free(ref);
    }
    result = (int32_t)need;
    b04_stb_unlock();
    if (g_log_budget > 0) {
        --g_log_budget;
        fprintf(stderr,
                "STB_GLYPH cp=0x%04X u=U+%04X glyph=%d fmt=%u vertical=%d "
                "bytes=%d bx=%d by=%d ox=%d oy=%d inc=%d face=\"%s\"\n",
                cp936 & 0xFFFFu, (unsigned)s.ucs2, s.glyph, format, f->vertical,
                (int)need, (int)s.bx, (int)s.by, (int)s.ox, (int)s.oy,
                (int)s.incx, b04_stbfont_utf8(cp936));
    }
    if ((g_calls % 512u) == 0u) {
        fprintf(stderr, "STB_GLYPHSTAT calls=%lu mapped=%lu missing=%lu font=%s\n",
                g_calls, g_mapped, g_missing, g_font_source);
    }
    return result;
}

void b04_stbfont_t26_report(void)
{
    char line[256];
    int mode = b04_stb_p1_mode();
    if (mode == 0) return;
    snprintf(line, sizeof(line),
             "T26_P1 mode=%s hits=%lu misses=%lu cached_bytes=%lu verify_checks=%lu verify_bad=%lu",
             mode == 2 ? "verify" : "native", g_p1_hits, g_p1_misses,
             g_p1_cached_bytes, g_p1_verify_checks, g_p1_verify_bad);
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
    b04_sw_evidence(line);
}

int b04_stbfont_p1_selftest(void)
{
    static const uint32_t chars[] = {
        0x41u, 0x3000u, 0xFF0Cu, 0x4E2Du, 0xE4F7u,
        0xA1A1u, 0xFF08u, 0x2026u, 0x7Eu, 0x1234u
    };
    static const uint32_t fmts[] = {
        B04_STB_FMT_BITMAP, B04_STB_FMT_GRAY2,
        B04_STB_FMT_GRAY4, B04_STB_FMT_GRAY8
    };
    static const uint32_t cap_pick[] = { 0u, 1u, 7u, 0xFFFFFFFFu, 0xFFFFFFFEu, 0xFFFFFFFDu };
    int ok = 1, saved = g_p1_mode;
    int slots[2];
    unsigned long cases = 0;
    unsigned long hits0 = g_p1_hits;
    unsigned long verify0 = g_p1_verify_checks;
    unsigned long bad0 = g_p1_verify_bad;
    if (b04_stbfont_ensure() != 0) {
        fprintf(stderr, "T26_P1_SELFTEST ok=0 reason=no_font\n");
        return 0;
    }
    slots[0] = b04_stbfont_create(-20, 500, 0);
    slots[1] = b04_stbfont_create(-20, 500, 1);
    if (slots[0] < 0 || slots[1] < 0) {
        fprintf(stderr, "T26_P1_SELFTEST ok=0 reason=no_face\n");
        return 0;
    }
    for (unsigned fi = 0; fi < sizeof(fmts) / sizeof(fmts[0]) && ok; ++fi) {
        for (unsigned si = 0; si < 2u && ok; ++si) {
            for (unsigned ci = 0; ci < sizeof(chars) / sizeof(chars[0]) && ok; ++ci) {
                uint32_t fmt = fmts[fi];
                uint32_t ch = chars[ci];
                int32_t rneed;
                g_p1_mode = 0;
                rneed = b04_stbfont_glyph(slots[si], ch, fmt, NULL, 0u);
                g_p1_mode = 1;
                if (b04_stbfont_glyph(slots[si], ch, fmt, NULL, 0u) != rneed) ok = 0;
                g_p1_mode = 2;
                if (b04_stbfont_glyph(slots[si], ch, fmt, NULL, 0u) != rneed) ok = 0;
                ++cases;
                if (!ok || rneed < 0) continue;
                for (unsigned vi = 0; vi < sizeof(cap_pick) / sizeof(cap_pick[0]) && ok; ++vi) {
                    uint8_t ref[B04_STB_P1_MAX_CASE];
                    uint8_t got[B04_STB_P1_MAX_CASE];
                    uint8_t ver[B04_STB_P1_MAX_CASE];
                    uint32_t cap = cap_pick[vi];
                    int32_t rr, rg, rv;
                    if (cap == 0xFFFFFFFFu) cap = (uint32_t)rneed;
                    else if (cap == 0xFFFFFFFEu) cap = (uint32_t)(rneed > 0 ? rneed - 1 : 0);
                    else if (cap == 0xFFFFFFFDu) cap = (uint32_t)rneed / 2u;
                    if (cap > B04_STB_P1_MAX_CASE || rneed > (int32_t)B04_STB_P1_MAX_CASE) continue;
                    memset(ref, 0xA5, sizeof(ref));
                    memset(got, 0xA5, sizeof(got));
                    memset(ver, 0xA5, sizeof(ver));
                    g_p1_mode = 0;
                    rr = b04_stbfont_glyph(slots[si], ch, fmt, ref, cap);
                    g_p1_mode = 1;
                    rg = b04_stbfont_glyph(slots[si], ch, fmt, got, cap);
                    g_p1_mode = 2;
                    rv = b04_stbfont_glyph(slots[si], ch, fmt, ver, cap);
                    if (rr != rg || rr != rv ||
                        memcmp(ref, got, sizeof(ref)) != 0 ||
                        memcmp(ref, ver, sizeof(ver)) != 0) {
                        fprintf(stderr, "T26_P1_DIFF si=%u ci=%u fi=%u cap=%u rr=%d rg=%d rv=%d\n",
                                si, ci, fi, cap, (int)rr, (int)rg, (int)rv);
                        ok = 0;
                    }
                    ++cases;
                }
            }
        }
    }
    /* Face-slot reuse with changed size must not hit the old generation. */
    b04_stbfont_release(slots[0]);
    slots[0] = b04_stbfont_create(-32, 500, 0);
    if (slots[0] >= 0) {
        for (unsigned ci = 0; ci < sizeof(chars) / sizeof(chars[0]) && ok; ++ci) {
            uint8_t ref[B04_STB_P1_MAX_CASE], got[B04_STB_P1_MAX_CASE];
            int32_t rr, rg;
            memset(ref, 0xA5, sizeof(ref));
            memset(got, 0xA5, sizeof(got));
            g_p1_mode = 0;
            rr = b04_stbfont_glyph(slots[0], chars[ci], B04_STB_FMT_GRAY8, ref, sizeof(ref));
            g_p1_mode = 1;
            rg = b04_stbfont_glyph(slots[0], chars[ci], B04_STB_FMT_GRAY8, got, sizeof(got));
            if (rr != rg || memcmp(ref, got, sizeof(ref)) != 0) ok = 0;
            ++cases;
        }
    }
    /* METRICS format and missing glyph retain their return contract. */
    {
        int32_t rr, rg;
        g_p1_mode = 0; rr = b04_stbfont_glyph(slots[0], 0x41u, B04_STB_FMT_METRICS, NULL, 0u);
        g_p1_mode = 1; rg = b04_stbfont_glyph(slots[0], 0x41u, B04_STB_FMT_METRICS, NULL, 0u);
        if (rr != 0 || rg != 0) ok = 0;
        ++cases;
        g_p1_mode = 0; rr = b04_stbfont_glyph(slots[0], 0xFFFFu, B04_STB_FMT_GRAY8, NULL, 0u);
        g_p1_mode = 1; rg = b04_stbfont_glyph(slots[0], 0xFFFFu, B04_STB_FMT_GRAY8, NULL, 0u);
        if (rr != rg) ok = 0;
        ++cases;
    }
    if (g_p1_hits == hits0 || g_p1_verify_checks == verify0 ||
        g_p1_verify_bad != bad0) ok = 0;
    fprintf(stderr,
            "T26_P1_SELFTEST ok=%d cases=%lu hits=%lu misses=%lu verify_checks=%lu verify_bad=%lu\n",
            ok, cases, g_p1_hits - hits0, g_p1_misses,
            g_p1_verify_checks - verify0, g_p1_verify_bad - bad0);
    fflush(stderr);
    b04_stbfont_release(slots[0]);
    b04_stbfont_release(slots[1]);
    g_p1_mode = saved;
    return ok;
}

void b04_stbfont_t26_p2_report(void)
{
    char line[200];
    if (b04_stb_p2_mode() == 0) return;
    snprintf(line, sizeof(line),
             "T26_P2_STATS mode=native hits=%lu misses=%lu",
             g_p2_hits, g_p2_misses);
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
    b04_sw_evidence(line);
}

int b04_stbfont_p2_selftest(void)
{
    static const uint32_t chars[] = {
        0x41u, 0x3000u, 0xFF0Cu, 0x4E2Du, 0xE4F7u, 0xA1A1u, 0xFF08u
    };
    static const uint32_t fmts[] = {
        B04_STB_FMT_BITMAP, B04_STB_FMT_GRAY2,
        B04_STB_FMT_GRAY4, B04_STB_FMT_GRAY8
    };
    int ok = 1, saved_p1 = g_p1_mode, saved_p2 = g_p2_mode;
    unsigned long cases = 0, hits0 = g_p2_hits;
    int s0, s1;
    if (b04_stbfont_ensure() != 0) {
        fprintf(stderr, "T26_P2_SELFTEST ok=0 reason=no_font\n");
        return 0;
    }
    g_p1_mode = 0;
    s0 = b04_stbfont_create(-20, 500, 0);
    s1 = b04_stbfont_create(-20, 500, 1);
    if (s0 < 0 || s1 < 0) {
        fprintf(stderr, "T26_P2_SELFTEST ok=0 reason=no_face\n");
        return 0;
    }
    for (unsigned si = 0; si < 2u && ok; ++si) {
        int slot = si == 0 ? s0 : s1;
        for (unsigned ci = 0; ci < sizeof(chars) / sizeof(chars[0]) && ok; ++ci) {
            uint32_t ch = chars[ci];
            for (unsigned fi = 0; fi <= sizeof(fmts) / sizeof(fmts[0]) && ok; ++fi) {
                uint32_t fmt = fi == 0 ? B04_STB_FMT_METRICS : fmts[fi - 1u];
                uint8_t ref[B04_STB_P1_MAX_CASE], got[B04_STB_P1_MAX_CASE];
                int32_t rr, rg;
                memset(ref, 0xA5, sizeof(ref));
                memset(got, 0xA5, sizeof(got));
                g_p2_mode = 0;
                rr = b04_stbfont_glyph(slot, ch, fmt, ref, sizeof(ref));
                g_p2_mode = 1;
                rg = b04_stbfont_glyph(slot, ch, fmt, got, sizeof(got));
                if (rr != rg || memcmp(ref, got, sizeof(ref)) != 0) {
                    fprintf(stderr, "T26_P2_DIFF si=%u ci=%u fi=%u rr=%d rg=%d\n",
                            si, ci, fi, (int)rr, (int)rg);
                    ok = 0;
                }
                ++cases;
                if (fmt != B04_STB_FMT_METRICS) {
                    B04StbGlyph mref, mgot;
                    memset(&mref, 0xA5, sizeof(mref));
                    memset(&mgot, 0xA5, sizeof(mgot));
                    g_p2_mode = 0;
                    rr = b04_stbfont_metrics(slot, ch, &mref);
                    g_p2_mode = 1;
                    rg = b04_stbfont_metrics(slot, ch, &mgot);
                    if (rr != rg || memcmp(&mref, &mgot, sizeof(mref)) != 0) ok = 0;
                    ++cases;
                }
            }
            /* Truncated/short output buffers keep the same prefix. */
            for (unsigned ci2 = 0; ci2 < 3u && ok; ++ci2) {
                uint32_t cap = (uint32_t)(ci2 == 0u ? 1u : (ci2 == 1u ? 7u : 64u));
                uint8_t ref[B04_STB_P1_MAX_CASE], got[B04_STB_P1_MAX_CASE];
                int32_t rr, rg;
                memset(ref, 0xA5, sizeof(ref));
                memset(got, 0xA5, sizeof(got));
                g_p2_mode = 0;
                rr = b04_stbfont_glyph(slot, ch, B04_STB_FMT_GRAY8, ref, cap);
                g_p2_mode = 1;
                rg = b04_stbfont_glyph(slot, ch, B04_STB_FMT_GRAY8, got, cap);
                if (rr != rg || memcmp(ref, got, sizeof(ref)) != 0) ok = 0;
                ++cases;
            }
        }
    }
    /* Face-slot reuse invalidates cached shapes through generation keys. */
    b04_stbfont_release(s0);
    s0 = b04_stbfont_create(-32, 500, 0);
    if (s0 >= 0) {
        for (unsigned ci = 0; ci < sizeof(chars) / sizeof(chars[0]) && ok; ++ci) {
            uint8_t ref[B04_STB_P1_MAX_CASE], got[B04_STB_P1_MAX_CASE];
            int32_t rr, rg;
            memset(ref, 0xA5, sizeof(ref));
            memset(got, 0xA5, sizeof(got));
            g_p2_mode = 0;
            rr = b04_stbfont_glyph(s0, chars[ci], B04_STB_FMT_GRAY8, ref, sizeof(ref));
            g_p2_mode = 1;
            rg = b04_stbfont_glyph(s0, chars[ci], B04_STB_FMT_GRAY8, got, sizeof(got));
            if (rr != rg || memcmp(ref, got, sizeof(ref)) != 0) ok = 0;
            ++cases;
        }
    }
    {
        uint8_t ref[B04_STB_P1_MAX_CASE], got[B04_STB_P1_MAX_CASE];
        int32_t rr, rg;
        g_p2_mode = 0;
        rr = b04_stbfont_glyph(s0, 0xFFFFu, B04_STB_FMT_GRAY8, ref, sizeof(ref));
        g_p2_mode = 1;
        rg = b04_stbfont_glyph(s0, 0xFFFFu, B04_STB_FMT_GRAY8, got, sizeof(got));
        if (rr != rg) ok = 0;
        ++cases;
    }
    if (g_p2_hits == hits0) ok = 0;
    fprintf(stderr, "T26_P2_SELFTEST ok=%d cases=%lu hits=%lu misses=%lu\n",
            ok, cases, g_p2_hits - hits0, g_p2_misses);
    fflush(stderr);
    b04_stbfont_release(s0);
    b04_stbfont_release(s1);
    g_p1_mode = saved_p1;
    g_p2_mode = saved_p2;
    return ok;
}

static int32_t glyph_impl(int slot, uint32_t cp936, uint32_t format,
                          uint8_t *out, uint32_t out_cap, unsigned query,
                          uint32_t *expected)
{
    B04StbFace *f = face_of(slot);
    B04StbShape s;
    unsigned char *bitmap = NULL;
    uint32_t stride, need;
    int32_t result;
    if (f == NULL) return -1;
    if (b04_stb_p1_mode() != 0)
        return b04_stbfont_glyph_p1(f, slot, cp936, format, out, out_cap);
    ++g_calls;
    b04_stb_lock();
    if (b04_stb_shape_cached(f, slot, cp936, &s) != 0) {
        b04_stb_unlock();
        ++g_missing;
        return -1;
    }
    ++g_mapped;
    if (format == B04_STB_FMT_METRICS) {
        b04_stb_unlock();
        return 0;
    }
    if (s.blank) {
        /* GDI reports 0 bytes for a glyph with no ink. */
        b04_stb_unlock();
        return 0;
    }
    stride = format_stride((uint32_t)s.bx);
    need = stride * (uint32_t)s.by;
    if (need == 0u) {
        b04_stb_unlock();
        return 0;
    }
    {
        /* Render the upright glyph first: stb_truetype only knows horizontal
         * outlines, and the '@' face rotation is a pure bitmap transform. */
        size_t src = (size_t)s.uw * (size_t)s.uh;
        bitmap = (unsigned char *)malloc(src + 4u);
        if (bitmap == NULL) {
            b04_stb_unlock();
            return -1;
        }
        /* Size-only probes have no destination. Keep shape resolution,
         * blank handling, allocation failure and both bitmap cache paths.
         * Rotated faces stay on the original path including rot allocation. */
        if (query && !s.rotated && format==B04_STB_FMT_GRAY8 &&
            out==NULL && !out_cap && expected) {
            *expected=need;
            if (query==1u) {
                b04_stb_unlock();
                free(bitmap);
                return (int32_t)need;
            }
        }
        memset(bitmap, 0, src + 4u);
        stbtt_MakeGlyphBitmapSubpixel(&g_font, bitmap, s.uw, s.uh, s.uw,
                                      f->scale, f->scale, 0.0f, 0.0f, s.glyph);
    }
    if (s.rotated) {
        /* 90 degrees CCW.  Source pixel (u, v) moves to (v, uw-1-u), so the
         * destination is uh wide and uw tall: (u', v') reads (uw-1-v', u'). */
        int32_t w = s.uh;   /* destination width  */
        int32_t h = s.uw;   /* destination height */
        unsigned char *rot = (unsigned char *)malloc((size_t)w * (size_t)h + 4u);
        if (rot == NULL) {
            free(bitmap);
            b04_stb_unlock();
            return -1;
        }
        for (int32_t v2 = 0; v2 < h; ++v2) {
            for (int32_t u2 = 0; u2 < w; ++u2) {
                int32_t su = s.uw - 1 - v2;
                int32_t sv = u2;
                unsigned char px = 0;
                if (su >= 0 && su < s.uw && sv >= 0 && sv < s.uh) {
                    px = bitmap[(size_t)sv * (size_t)s.uw + (size_t)su];
                }
                rot[(size_t)v2 * (size_t)w + (size_t)u2] = px;
            }
        }
        free(bitmap);
        bitmap = rot;
    }
    b04_stb_unlock();

    result = (int32_t)need;
    if (out != NULL && out_cap > 0u) {
        uint32_t written = need < out_cap ? need : out_cap;
        uint32_t w = (uint32_t)s.bx;
        uint32_t h = (uint32_t)s.by;
        memset(out, 0, written);
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                unsigned cov = bitmap[(size_t)y * (size_t)w + (size_t)x];
                uint32_t off = y * stride + x;
                if (off >= written) continue;
                if (format == B04_STB_FMT_BITMAP) {
                    if (cov >= 128u) {
                        out[off / 8u] |= (uint8_t)(0x80u >> (x & 7u));
                    }
                } else if (format == B04_STB_FMT_GRAY2) {
                    out[off] = (uint8_t)((cov * 4u + 127u) / 255u);
                } else if (format == B04_STB_FMT_GRAY4) {
                    out[off] = (uint8_t)((cov * 16u + 127u) / 255u);
                } else {
                    out[off] = (uint8_t)((cov * 64u + 127u) / 255u);
                }
            }
        }
    }
    if (g_log_budget > 0) {
        --g_log_budget;
        fprintf(stderr,
                "STB_GLYPH cp=0x%04X u=U+%04X glyph=%d fmt=%u vertical=%d "
                "bytes=%d bx=%d by=%d ox=%d oy=%d inc=%d face=\"%s\"\n",
                cp936 & 0xFFFFu, (unsigned)s.ucs2, s.glyph, format, f->vertical,
                (int)need, (int)s.bx, (int)s.by, (int)s.ox, (int)s.oy,
                (int)s.incx, b04_stbfont_utf8(cp936));
    }
    if ((g_calls % 512u) == 0u) {
        fprintf(stderr, "STB_GLYPHSTAT calls=%lu mapped=%lu missing=%lu font=%s\n",
                g_calls, g_mapped, g_missing, g_font_source);
    }
    free(bitmap);
    return result;
}

int32_t b04_stbfont_glyph(int slot, uint32_t cp936, uint32_t format,
                          uint8_t *out, uint32_t out_cap)
{
    return glyph_impl(slot,cp936,format,out,out_cap,0u,NULL);
}

int32_t b04_stbfont_gray8_query(int slot,uint32_t cp936,unsigned mode,uint32_t *expected)
{
    *expected=0u;
    return glyph_impl(slot,cp936,B04_STB_FMT_GRAY8,NULL,0u,mode,expected);
}
