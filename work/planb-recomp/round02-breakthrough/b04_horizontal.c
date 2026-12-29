/*
 * b04_horizontal.c - runtime horizontal-text mode for the B04 harness.
 *
 * See b04_horizontal.h for the mechanism and the upstream reference.
 *
 * The rewrite is a byte-level token substitution over the CP936 script text.
 * Every replacement is equal-length or shorter, so it is performed in place
 * (the destination cursor never overtakes the source cursor).  CP936
 * double-byte characters are copied as opaque units so a trail byte can never
 * be mistaken for the start of an ASCII identifier, and a match is only
 * accepted on an identifier boundary followed by '(' - exactly the call
 * syntax the scripts use.
 */
#include "b04_horizontal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Durable console evidence (b04_probe.c).  On the Switch target the emulator
 * keeps no stderr log, so the mode banner is mirrored into the evidence file
 * next to the frame dumps. */
void b04_sw_evidence(const char *text);

/* Upstream table (MuramasaHorizontal/muramasa/solve.py).  Only the *call*
 * forms that the story scripts use appear here; the H wrappers themselves are
 * already defined by the shipped function.nss, which we never rewrite. */
static const struct {
    const char *from;
    const char *to;
} b04_h_map[] = {
    /* boxed typing macros: centre/right/left x intro/out/instant */
    { "TypeBeginCI",        "TypeBeginHI" },
    { "TypeBeginCO",        "TypeBeginHO" },
    { "TypeBeginCIO",       "TypeBeginHIO" },
    { "TypeBeginCIFO",      "TypeBeginHIFO" },
    { "TypeBeginRI",        "TypeBeginHI" },
    { "TypeBeginRO",        "TypeBeginHO" },
    { "TypeBeginRIO",       "TypeBeginHIO" },
    { "TypeBeginRIFO",      "TypeBeginHIFO" },
    { "TypeBeginLI",        "TypeBeginHI" },
    { "TypeBeginLO",        "TypeBeginHO" },
    { "TypeBeginLIO",       "TypeBeginHIO" },
    { "TypeBeginLIFO",      "TypeBeginHIFO" },
    { "TypeBeginTimeCI",    "TypeBeginTimeHI" },
    { "TypeBeginTimeCO",    "TypeBeginTimeHO" },
    { "TypeBeginTimeCIO",   "TypeBeginTimeHIO" },
    { "TypeBeginTimeCIFO",  "TypeBeginTimeHIFO" },
    { "TypeBeginTimeRI",    "TypeBeginTimeHI" },
    { "TypeBeginTimeRO",    "TypeBeginTimeHO" },
    { "TypeBeginTimeRIO",   "TypeBeginTimeHIO" },
    { "TypeBeginTimeRIFO",  "TypeBeginTimeHIFO" },
    { "TypeBeginTimeLI",    "TypeBeginTimeHI" },
    { "TypeBeginTimeLO",    "TypeBeginTimeHO" },
    { "TypeBeginTimeLIO",   "TypeBeginTimeHIO" },
    { "TypeBeginTimeLIFO",  "TypeBeginTimeHIFO" },
    /* the text object itself: font, LoadText box and Move */
    { "SetTextEXC",         "SetTextEXH" },
    { "SetTextEXR",         "SetTextEXH" },
    { "SetTextEXL",         "SetTextEXH" },
    { "SetTextEXCH",        "SetTextEXH" },
    { "SetTextEXhyperR",    "SetTextEXH" },
    { "SetTextA",           "SetTextAH" },
    { "TypeBeginNOHIO",     "TypeBeginHIO" },
    { "TypeBeginEXIO",      "TypeBeginHIO" },
    /* face-window (Fw) and no-window (Nw) helpers */
    { "SetFwC",             "SetFwH" },
    { "SetFwL",             "SetFwH" },
    { "SetFwR",             "SetFwH" },
    { "SetNwC",             "SetNwH" },
    { "SetNwL",             "SetNwH" },
    { "SetNwR",             "SetNwH" },
    { "FwC",                "FwH" },
    { "FwL",                "FwH" },
    { "FwR",                "FwH" },
    { "NwC",                "NwH" },
    { "NwL",                "NwH" },
    { "NwR",                "NwH" }
};

static int b04_h_mode = -1;
static int b04_h_font = -1;
static const char *b04_h_source = "default";
static int b04_h_banner_done;

static int b04_h_ident(unsigned char c)
{
    return c == '_' || (c >= '0' && c <= '9') ||
           (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int b04_h_lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c;
}

int b04_horizontal_enabled(void)
{
    if (b04_h_mode < 0) {
        const char *env = getenv("B04_HORIZONTAL");
        b04_h_mode = 1;
        if (env != NULL && env[0] != '\0') {
            b04_h_source = (env[0] == '0') ? "B04_HORIZONTAL=0" : "B04_HORIZONTAL";
            b04_h_mode = (env[0] == '0') ? 0 : 1;
        } else {
#if defined(__SWITCH__)
            /* A/B switch that survives a console deploy with no env: the
             * presence of this file restores the original vertical mode. */
            FILE *f = fopen("sdmc:/muramasa/b04-vertical.txt", "rb");
            if (f != NULL) {
                fclose(f);
                b04_h_mode = 0;
                b04_h_source = "sdmc:/muramasa/b04-vertical.txt";
            }
#else
            b04_h_source = "default";
#endif
        }
    }
    return b04_h_mode;
}

int b04_horizontal_font_upright(void)
{
    if (b04_h_font < 0) {
        if (!b04_horizontal_enabled()) {
            b04_h_font = 0;
        } else {
            const char *v = getenv("B04_FONT_UPRIGHT");
            /* Default 0.  The shipped horizontal ADV wrappers ask for the
             * face "黑体" (no '@'), so the dialogue is already upright on both
             * backends.  The '@' requests that remain belong to the *vertical*
             * UI this patch leaves alone: function_select.nss sets @黑体 and
             * then Rotate($choicenut,...,90), so GDI/stb pre-rotate each glyph
             * and the object rotation cancels it.  Stripping '@' there would
             * lay the choice strips on their side.  B04_FONT_UPRIGHT=1 is the
             * diagnostic that forces upright glyphs for every '@' face
             * (implemented and verified in PLANB-51, see the report). */
            b04_h_font = (v != NULL && (v[0] == '1' || v[0] == 'y')) ? 1 : 0;
        }
    }
    return b04_h_font;
}

const char *b04_horizontal_source(void)
{
    (void)b04_horizontal_enabled();
    return b04_h_source;
}

void b04_horizontal_banner(void)
{
    char line[160];
    if (b04_h_banner_done) return;
    b04_h_banner_done = 1;
    snprintf(line, sizeof(line), "HORIZONTAL=%d font_upright=%d scripts=%s source=%s",
             b04_horizontal_enabled(), b04_horizontal_font_upright(),
             b04_horizontal_enabled() ? "on" : "off", b04_horizontal_source());
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
    b04_sw_evidence(line);
}

/* Story scripts are the files upstream rewrites: basename starts with 'm'
 * (ma/mb/mc/md/mz...) and ends with ".nss".  function*.nss and sys*.nss keep
 * their vertical defaults and the H wrapper definitions. */
int b04_h_story_script(const char *path)
{
    const char *base = path;
    size_t n, len;
    if (path == NULL) return 0;
    for (const char *p = path; *p != '\0'; ++p) {
        if (*p == '/' || *p == (char)0x5C) base = p + 1;
    }
    n = strlen(base);
    if (n < 5) return 0;
    if (b04_h_lower((unsigned char)base[0]) != 'm') return 0;
    len = n;
    if (!(b04_h_lower((unsigned char)base[len - 4]) == '.' &&
          b04_h_lower((unsigned char)base[len - 3]) == 'n' &&
          b04_h_lower((unsigned char)base[len - 2]) == 's' &&
          b04_h_lower((unsigned char)base[len - 1]) == 's')) {
        return 0;
    }
    return 1;
}

static int s7_rewrite_filter;
void b04_horizontal_prefix_filter(int enabled) { s7_rewrite_filter = enabled; }

static uint8_t *b04_horizontal_rewrite_script_ref(const char *guest_path, uint8_t *bytes,
                                                  uint32_t *size, unsigned *changes_out)
{
    static const char red_from[] = "SetTextEXCColor(\"RED\");";
    static const char dark_from[] = "SetTextEXCColor(\"#990000\");";
    static const char to_h[] = "SetTextEXH();";
    static unsigned long seen;
    const uint8_t *in;
    uint8_t *out;
    uint32_t src = 0u, dst = 0u, in_size;
    unsigned changes = 0u;

    if (changes_out != NULL) *changes_out = 0u;
    if (size == NULL || *size == 0u || bytes == NULL) return bytes;
    in_size = *size;
    if (!b04_horizontal_enabled() || !b04_h_story_script(guest_path)) return bytes;

    /* Worst case is one extra byte per "SetTextA(" occurrence; the +64 covers
     * a final NUL.  A dedicated output block keeps the rewrite independent of
     * the member's packing, which may grow the text. */
    out = (uint8_t *)malloc((size_t)in_size + (size_t)in_size / 4u + 64u);
    if (out == NULL) return bytes;
    in = bytes;

    while (src < in_size) {
        unsigned char c = in[src];
        /* CP936 lead byte: a trail byte is 0x40..0xFE, so the pair is opaque
         * for ASCII matching. */
        if (c >= 0x81u && src + 1u < in_size && in[src + 1u] >= 0x40u) {
            out[dst++] = in[src++];
            out[dst++] = in[src++];
            continue;
        }
        if ((!s7_rewrite_filter || c == 'T' || c == 'S' || c == 'F' || c == 'N') &&
            (src == 0u || !b04_h_ident(in[src - 1u]))) {
            if (src + (uint32_t)sizeof(red_from) - 1u <= in_size &&
                memcmp(in + src, red_from, sizeof(red_from) - 1u) == 0) {
                memcpy(out + dst, to_h, sizeof(to_h) - 1u);
                dst += (uint32_t)sizeof(to_h) - 1u;
                src += (uint32_t)sizeof(red_from) - 1u;
                ++changes;
                continue;
            }
            if (src + (uint32_t)sizeof(dark_from) - 1u <= in_size &&
                memcmp(in + src, dark_from, sizeof(dark_from) - 1u) == 0) {
                memcpy(out + dst, to_h, sizeof(to_h) - 1u);
                dst += (uint32_t)sizeof(to_h) - 1u;
                src += (uint32_t)sizeof(dark_from) - 1u;
                ++changes;
                continue;
            }
            {
                size_t i;
                int matched = 0;
                for (i = 0; i < sizeof(b04_h_map) / sizeof(b04_h_map[0]); ++i) {
                    if (s7_rewrite_filter && c != (uint8_t)b04_h_map[i].from[0]) continue;
                    size_t n = strlen(b04_h_map[i].from);
                    size_t m = strlen(b04_h_map[i].to);
                    if (src + n >= in_size) continue;
                    if (memcmp(in + src, b04_h_map[i].from, n) != 0) continue;
                    if (in[src + n] != '(') continue;
                    memcpy(out + dst, b04_h_map[i].to, m);
                    out[dst + m] = '(';
                    dst += (uint32_t)(m + 1u);
                    src += (uint32_t)(n + 1u);
                    ++changes;
                    matched = 1;
                    break;
                }
                if (matched) continue;
            }
        }
        out[dst++] = in[src++];
    }

    if (changes == 0u) {
        free(out);
        return bytes;
    }
    out[dst] = 0u;
    free(bytes);
    ++seen;
    if (seen <= 200u || (seen % 50u) == 0u) {
        char line[300];
        snprintf(line, sizeof(line),
                 "HORIZONTAL_SCRIPT path=%s bytes=%u->%u changes=%u",
                 guest_path, in_size, dst, changes);
        fprintf(stderr, "%s\n", line);
        fflush(stderr);
        /* Keep the first few rewrites in the durable console evidence so a
         * Switch run that reaches a chapter proves the same rewrite ran. */
        if (seen <= 8u) b04_sw_evidence(line);
    }
    if (changes_out != NULL) *changes_out = changes;
    *size = dst;
    return out;
}

/* ---- PLANB T27: opt-in repeated script rewrite memo + scan fast path ----
 * Default OFF.  A marker/env enables this path only in the T27 candidate B
 * run; marker absent runs the original reference function above unchanged. */
#define B04_T27_HCACHE_SLOTS 4u
#define B04_T27_HCACHE_BUDGET (8u * 1024u * 1024u)
#define B04_T27_HMAP_N (sizeof(b04_h_map) / sizeof(b04_h_map[0]))

typedef struct {
    int used;
    uint64_t stamp;
    uint64_t hash;
    uint8_t *src;
    uint32_t src_len;
    uint8_t *out;
    uint32_t out_len;
    unsigned changes;
} B04T27HCache;

static B04T27HCache b04_t27_hcache[B04_T27_HCACHE_SLOTS];
static uint32_t b04_t27_hcache_bytes;
static uint64_t b04_t27_hcache_stamp;
static int b04_t27_hcache_mode = -1;
static int b04_t27_hcache_banner;
static size_t b04_t27_hlen_from[B04_T27_HMAP_N];
static size_t b04_t27_hlen_to[B04_T27_HMAP_N];
static int b04_t27_hmap_ready;

static int b04_t27_hcache_enabled(void)
{
    if (b04_t27_hcache_mode < 0) {
        int on = 0;
#ifdef __SWITCH__
        FILE *f = fopen("sdmc:/muramasa/b04-t27-script-cache.txt", "rb");
        if (f != NULL) {
            char buf[16] = {0};
            if (fgets(buf, sizeof(buf), f) != NULL) {
                buf[strcspn(buf, "\r\n \t")] = 0;
                on = buf[0] != 0 && buf[0] != '0' && strcmp(buf, "off") != 0;
            }
            fclose(f);
        }
#else
        const char *v = getenv("B04_T27_SCRIPT_CACHE");
        on = v != NULL && v[0] != 0 && v[0] != '0' && strcmp(v, "off") != 0;
#endif
        b04_t27_hcache_mode = on ? 1 : 0;
        if (on && !b04_t27_hcache_banner) {
            static const char msg[] = "T27_SCRIPT_CACHE mode=native";
            fprintf(stderr, "%s\n", msg);
            fflush(stderr);
            b04_sw_evidence(msg);
            b04_t27_hcache_banner = 1;
        }
    }
    return b04_t27_hcache_mode;
}

static uint64_t b04_t27_hhash(const uint8_t *p, uint32_t n)
{
    uint64_t h = 1469598103934665603ull;
    while (n--) { h = (h ^ (uint64_t)*p++) * 1099511628211ull; }
    return h;
}

static void b04_t27_hmap_init(void)
{
    size_t i;
    if (b04_t27_hmap_ready) return;
    for (i = 0u; i < B04_T27_HMAP_N; ++i) {
        b04_t27_hlen_from[i] = strlen(b04_h_map[i].from);
        b04_t27_hlen_to[i] = strlen(b04_h_map[i].to);
    }
    b04_t27_hmap_ready = 1;
}

static void b04_t27_hcache_evict_one(void)
{
    uint32_t i, best = B04_T27_HCACHE_SLOTS;
    uint64_t best_stamp = 0ull;
    for (i = 0u; i < B04_T27_HCACHE_SLOTS; ++i) {
        if (!b04_t27_hcache[i].used) continue;
        if (best == B04_T27_HCACHE_SLOTS || b04_t27_hcache[i].stamp < best_stamp) {
            best = i;
            best_stamp = b04_t27_hcache[i].stamp;
        }
    }
    if (best == B04_T27_HCACHE_SLOTS) return;
    b04_t27_hcache_bytes -= b04_t27_hcache[best].src_len + b04_t27_hcache[best].out_len;
    free(b04_t27_hcache[best].src);
    free(b04_t27_hcache[best].out);
    memset(&b04_t27_hcache[best], 0, sizeof(b04_t27_hcache[best]));
}

static void b04_t27_hcache_store(const uint8_t *src, uint32_t src_len,
                                 uint64_t hash, const uint8_t *out,
                                 uint32_t out_len, unsigned changes)
{
    uint32_t i, slot = B04_T27_HCACHE_SLOTS;
    uint32_t need = src_len + out_len;
    uint8_t *src_copy, *out_copy;
    if (need == 0u || need > B04_T27_HCACHE_BUDGET) return;
    for (i = 0u; i < B04_T27_HCACHE_SLOTS; ++i) {
        if (!b04_t27_hcache[i].used) { slot = i; break; }
    }
    while (slot == B04_T27_HCACHE_SLOTS &&
           b04_t27_hcache_bytes + need > B04_T27_HCACHE_BUDGET) {
        b04_t27_hcache_evict_one();
        for (i = 0u; i < B04_T27_HCACHE_SLOTS; ++i) {
            if (!b04_t27_hcache[i].used) { slot = i; break; }
        }
        if (b04_t27_hcache_bytes == 0u && slot == B04_T27_HCACHE_SLOTS) break;
    }
    if (slot == B04_T27_HCACHE_SLOTS) return;
    src_copy = (uint8_t *)malloc(src_len);
    out_copy = (uint8_t *)malloc(out_len + 1u);
    if (src_copy == NULL || out_copy == NULL) {
        free(src_copy);
        free(out_copy);
        return;
    }
    memcpy(src_copy, src, src_len);
    memcpy(out_copy, out, out_len);
    out_copy[out_len] = 0u;
    b04_t27_hcache[slot].used = 1;
    b04_t27_hcache[slot].stamp = ++b04_t27_hcache_stamp;
    b04_t27_hcache[slot].hash = hash;
    b04_t27_hcache[slot].src = src_copy;
    b04_t27_hcache[slot].src_len = src_len;
    b04_t27_hcache[slot].out = out_copy;
    b04_t27_hcache[slot].out_len = out_len;
    b04_t27_hcache[slot].changes = changes;
    b04_t27_hcache_bytes += need;
}

static uint8_t *b04_t27_hcache_lookup(const uint8_t *src, uint32_t src_len,
                                      uint64_t hash, uint32_t *out_len,
                                      unsigned *changes)
{
    uint32_t i;
    for (i = 0u; i < B04_T27_HCACHE_SLOTS; ++i) {
        B04T27HCache *c = &b04_t27_hcache[i];
        uint8_t *copy;
        if (!c->used || c->hash != hash || c->src_len != src_len) continue;
        if (memcmp(c->src, src, src_len) != 0) continue;
        copy = (uint8_t *)malloc((size_t)c->out_len + 1u);
        if (copy == NULL) return NULL;
        memcpy(copy, c->out, (size_t)c->out_len + 1u);
        c->stamp = ++b04_t27_hcache_stamp;
        *out_len = c->out_len;
        *changes = c->changes;
        return copy;
    }
    return NULL;
}

/* Optimized scan using precomputed token lengths and first-byte rejection;
 * bytes and changes are compared against the reference in the selftest. */
static uint8_t *b04_t27_hrewrite_scan(const char *guest_path, uint8_t *bytes,
                                      uint32_t *size, unsigned *changes_out,
                                      int use_cache)
{
    static const char red_from[] = "SetTextEXCColor(\"RED\");";
    static const char dark_from[] = "SetTextEXCColor(\"#990000\");";
    static const char to_h[] = "SetTextEXH();";
    static unsigned long seen;
    const uint8_t *in;
    uint8_t *out;
    uint32_t src = 0u, dst = 0u, in_size;
    unsigned changes = 0u;

    if (changes_out != NULL) *changes_out = 0u;
    if (size == NULL || *size == 0u || bytes == NULL) return bytes;
    in_size = *size;
    if (!b04_horizontal_enabled() || !b04_h_story_script(guest_path)) return bytes;
    if (use_cache) {
        uint64_t h = b04_t27_hhash(bytes, in_size);
        uint32_t clen = 0u;
        unsigned cchanges = 0u;
        uint8_t *hit = b04_t27_hcache_lookup(bytes, in_size, h, &clen, &cchanges);
        if (hit != NULL) {
            free(bytes);
            ++seen;
            if (changes_out != NULL) *changes_out = cchanges;
            *size = clen;
            return hit;
        }
    }
    b04_t27_hmap_init();
    out = (uint8_t *)malloc((size_t)in_size + (size_t)in_size / 4u + 64u);
    if (out == NULL) return bytes;
    in = bytes;
    while (src < in_size) {
        unsigned char c = in[src];
        if (c >= 0x81u && src + 1u < in_size && in[src + 1u] >= 0x40u) {
            out[dst++] = in[src++];
            out[dst++] = in[src++];
            continue;
        }
        if (src == 0u || !b04_h_ident(in[src - 1u])) {
            if (c == (unsigned char)red_from[0] &&
                src + (uint32_t)sizeof(red_from) - 1u <= in_size &&
                memcmp(in + src, red_from, sizeof(red_from) - 1u) == 0) {
                memcpy(out + dst, to_h, sizeof(to_h) - 1u);
                dst += (uint32_t)sizeof(to_h) - 1u;
                src += (uint32_t)sizeof(red_from) - 1u;
                ++changes;
                continue;
            }
            if (c == (unsigned char)dark_from[0] &&
                src + (uint32_t)sizeof(dark_from) - 1u <= in_size &&
                memcmp(in + src, dark_from, sizeof(dark_from) - 1u) == 0) {
                memcpy(out + dst, to_h, sizeof(to_h) - 1u);
                dst += (uint32_t)sizeof(to_h) - 1u;
                src += (uint32_t)sizeof(dark_from) - 1u;
                ++changes;
                continue;
            }
            {
                size_t i;
                int matched = 0;
                for (i = 0u; i < B04_T27_HMAP_N; ++i) {
                    size_t n;
                    if ((unsigned char)b04_h_map[i].from[0] != c) continue;
                    n = b04_t27_hlen_from[i];
                    if (src + n >= in_size) continue;
                    if (memcmp(in + src, b04_h_map[i].from, n) != 0) continue;
                    if (in[src + n] != '(') continue;
                    memcpy(out + dst, b04_h_map[i].to, b04_t27_hlen_to[i]);
                    out[dst + b04_t27_hlen_to[i]] = '(';
                    dst += (uint32_t)(b04_t27_hlen_to[i] + 1u);
                    src += (uint32_t)(n + 1u);
                    ++changes;
                    matched = 1;
                    break;
                }
                if (matched) continue;
            }
        }
        out[dst++] = in[src++];
    }
    if (changes == 0u) {
        free(out);
        return bytes;
    }
    out[dst] = 0u;
    if (use_cache) {
        uint64_t h = b04_t27_hhash(bytes, in_size);
        b04_t27_hcache_store(bytes, in_size, h, out, dst, changes);
    }
    free(bytes);
    ++seen;
    if (changes_out != NULL) *changes_out = changes;
    *size = dst;
    return out;
}

uint8_t *b04_horizontal_rewrite_script(const char *guest_path, uint8_t *bytes,
                                       uint32_t *size, unsigned *changes_out)
{
    if (b04_t27_hcache_enabled()) {
        return b04_t27_hrewrite_scan(guest_path, bytes, size, changes_out, 1);
    }
    return b04_horizontal_rewrite_script_ref(guest_path, bytes, size, changes_out);
}

int b04_t27_script_selftest(void)
{
    static const char *const samples[] = {
        "TypeBeginCIFO(1); SetTextA(\"abc\"); FwC(1); TypeBeginHI(0);",
        "SetTextEXCColor(\"RED\");SetTextEXCColor(\"#990000\");SetTextAH(1);",
        "xSetTextA(1) TypeBeginX(1) Fw(1) NwC(1) SetFwC",
        "\xb2\xe2\xca\xd4 SetTextA(1) \xc4\xe3 SetTextEXCColor(\"#990000\");",
        "NoTokenHere(1); abc/def TypeBeginNOHIO(0);"
    };
    int ok = 1, si = 0;
    uint8_t *base = NULL;
    uint32_t base_len = 162088u;
    uint32_t ref_len = 0u;
    unsigned ref_changes = 0u;
    clock_t t0, t1, ref_clk = 0, opt_clk = 0, cache_clk = 0;
    size_t off = 0u;
    base = (uint8_t *)malloc(base_len + 1u);
    if (base == NULL) return 0;
    while (off < base_len) {
        const char *s = samples[si % 5];
        size_t sl = strlen(s);
        size_t pos = 0u;
        while (pos < 1536u && off + pos < base_len) {
            base[off + pos] = (uint8_t)s[(pos + (size_t)si * 7u) % sl];
            ++pos;
        }
        off += pos;
        ++si;
    }
    base[base_len] = 0u;
    b04_horizontal_enabled();
    b04_t27_hmap_init();
    for (si = 0; si < 5; ++si) {
        size_t len = strlen(samples[si]);
        uint32_t sa = (uint32_t)len, sb = (uint32_t)len;
        unsigned ca = 0u, cb = 0u;
        uint8_t *a = (uint8_t *)malloc(len + 1u);
        uint8_t *b = (uint8_t *)malloc(len + 1u);
        if (a == NULL || b == NULL) { free(a); free(b); ok = 0; break; }
        memcpy(a, samples[si], len + 1u); memcpy(b, samples[si], len + 1u);
        a = b04_horizontal_rewrite_script_ref("ma00_test.nss", a, &sa, &ca);
        b = b04_t27_hrewrite_scan("ma00_test.nss", b, &sb, &cb, 0);
        if (sa != sb || ca != cb || memcmp(a, b, sa) != 0) ok = 0;
        free(a); free(b);
    }
    /* Large fixed input: reference vs optimized timing and byte equality. */
    {
        uint32_t sa = base_len, sb = base_len;
        unsigned ca = 0u, cb = 0u;
        uint8_t *a = (uint8_t *)malloc(base_len + 1u);
        uint8_t *b = (uint8_t *)malloc(base_len + 1u);
        memcpy(a, base, base_len + 1u); memcpy(b, base, base_len + 1u);
        t0 = clock();
        a = b04_horizontal_rewrite_script_ref("ma00_test.nss", a, &sa, &ca);
        t1 = clock(); ref_clk = t1 - t0;
        t0 = clock();
        b = b04_t27_hrewrite_scan("ma00_test.nss", b, &sb, &cb, 0);
        t1 = clock(); opt_clk = t1 - t0;
        if (sa != sb || ca != cb || memcmp(a, b, sa) != 0) ok = 0;
        ref_len = sa; ref_changes = ca;
        free(a); free(b);
    }
    /* Cache miss then hit must match the reference output byte-for-byte. */
    {
        int rep;
        for (rep = 0; rep < 2; ++rep) {
            uint32_t sc = base_len, sr = base_len;
            unsigned cc = 0u, cr = 0u;
            uint8_t *c = (uint8_t *)malloc(base_len + 1u);
            uint8_t *r = (uint8_t *)malloc(base_len + 1u);
            memcpy(c, base, base_len + 1u);
            memcpy(r, base, base_len + 1u);
            t0 = clock();
            c = b04_t27_hrewrite_scan("ma00_test.nss", c, &sc, &cc, 1);
            t1 = clock();
            if (rep == 1) cache_clk = t1 - t0;
            r = b04_horizontal_rewrite_script_ref("ma00_test.nss", r, &sr, &cr);
            if (sc != sr || cc != cr || sc != ref_len || cc != ref_changes ||
                memcmp(c, r, sr) != 0) ok = 0;
            free(c);
            free(r);
        }
    }
    {
        uint32_t z = 0u; unsigned zc = 7u; uint8_t *zr = b04_t27_hrewrite_scan("ma00_test.nss", NULL, &z, &zc, 1);
        if (zr != NULL || z != 0u || zc != 0u) ok = 0;
    }
    free(base);
    fprintf(stderr,
            "T27_SCRIPT_SELFTEST ok=%d ref_ms=%lld opt_ms=%lld cache_hit_ms=%lld cases=5 "
            "large_bytes=%u ref_len=%u changes=%u\n",
            ok, (long long)(ref_clk * 1000 / (CLOCKS_PER_SEC ? CLOCKS_PER_SEC : 1)),
            (long long)(opt_clk * 1000 / (CLOCKS_PER_SEC ? CLOCKS_PER_SEC : 1)),
            (long long)(cache_clk * 1000 / (CLOCKS_PER_SEC ? CLOCKS_PER_SEC : 1)),
            (unsigned)base_len, (unsigned)ref_len, (unsigned)ref_changes);
    fflush(stderr);
    return ok;
}
