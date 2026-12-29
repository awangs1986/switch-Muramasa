/* PLANB T26 route diagnostic: experimental auto-advance stop at text0080.
 * Included inside t26_hooks.inc (same translation unit as b04_probe.c).
 * Default OFF.  Only a fresh isolated profile with the explicit route marker
 * enables it; normal builds never stop or read/write route captures. */
#ifndef B04_T26_ROUTE_INC
#define B04_T26_ROUTE_INC

#ifdef __SWITCH__

static int b04_t26_route_on;
static volatile uint32_t t26_route_active_story;
static volatile uint32_t t26_route_stop;
static volatile uint32_t t26_route_stopped_once;
static volatile uint64_t t26_route_first_text[12];
static volatile uint64_t t26_route_endglyph;
static volatile uint32_t t26_route_glyph_total;
static volatile uint32_t t26_route_dumped;
static volatile uint32_t t26_route_snap[5];
static uint64_t t26_route_stamp[5];

typedef struct {
    uint64_t tick;
    uint32_t ch, tid, pc;
} T26RouteGlyph;

static T26RouteGlyph *t26_route_glyphs;
static uint32_t *t26_route_glyph_valid;
static uint8_t *t26_route_shots;      /* only allocated when route is on */
static uint32_t t26_route_textid[12] = {10,20,30,40,41,42,43,44,50,60,70,80};
static const uint16_t t26_route_keys[12][3] = {
    {0xd5e2, 0xd2bb, 0xc8d5}, {0xd2bb, 0xd7f9, 0xd0a1}, {0xced2, 0xd6aa, 0xb5c0},
    {0xc4c7, 0xc3fc, 0xc1ee}, {0xb2f2, 0xc0c7, 0xd2b0}, {0xcbe4, 0xcede, 0xd3c2},
    {0xc1f9, 0xb2a8, 0xc2de}, {0xbcb8, 0xbaf5, 0xd2aa}, {0xb9ab, 0xb8e6, 0xd4d9},
    {0xb3d0, 0xc3c9, 0xb4f3}, {0xcbfb, 0xd7df, 0xc9cf}, {0xb4e5, 0xc8cb, 0xd3eb}
};

static void t26_route_evidence(const char *s)
{
    fprintf(stderr, "%s\n", s);
    fflush(stderr);
    b04_sw_evidence(s);
}

#include "s10_roi.inc"

void b04_t26_route_init(void)
{
    if (b04_t26_route_on) return;
#ifdef __SWITCH__
    b04_t26_route_on = t26_read_on_option("sdmc:/muramasa/b04-t26-route.txt",
                                          NULL);
#else
    b04_t26_route_on = t26_read_on_option("", "B04_T26_ROUTE");
#endif
    if (!b04_t26_route_on) return;
    t26_route_glyphs = (T26RouteGlyph *)calloc(32768u, sizeof(*t26_route_glyphs));
    t26_route_glyph_valid = (uint32_t *)calloc(32768u, sizeof(*t26_route_glyph_valid));
    t26_route_shots = (uint8_t *)calloc(5u, 1024u * 576u * 4u);
    if (!t26_route_glyphs || !t26_route_glyph_valid || !t26_route_shots) {
        b04_t26_route_on = 0;
        b04_sw_evidence("T26 route allocation_failed");
        return;
    }
    s10_roi_init();
    t26_route_evidence("T26_ROUTE enabled=1 stop_text=80 captures=5");
}

int b04_t26_route_enabled(void)
{
    return b04_t26_route_on;
}

int b04_t26_route_stop_requested(void)
{
    return b04_t26_route_on && b04_t26_ld32(&t26_route_stop);
}

void b04_t26_route_nss(const char *path)
{
    uint64_t now;
    if (!b04_t26_route_on || path == NULL) return;
    if (strstr(path, "ma00_000") == NULL) return;
    if (b04_t26_ld32(&t26_route_active_story)) return;
    b04_t26_st32(&t26_route_active_story, 1u);
    b04_t26_st32(&t26_story_started, 1u);
    now = b04_t26_tick();
    t26_story_tick = now;
    if (b04_t26_on)
        b04_t26_event_push(T26_EV_ROUTE_START, (uint32_t)g_insn_pc, 0u,
                           0u, 0u, 0u, 0u, now, 0u, 1);
}

void b04_t26_route_glyph(uint32_t ch, unsigned tid, unsigned pc)
{
    static uint32_t prev[64], prev2[64], cnt[64];
    static uint64_t times[64], times2[64];
    uint64_t now;
    unsigned i, k;
    if (!b04_t26_route_on || !b04_t26_ld32(&t26_route_active_story)) return;
    if (tid >= 64u || ch < 0xb000u || ch > 0xfeffu) return;
    if (prev[tid] == ch) return;
    now = b04_t26_tick();
    i = b04_t26_ld32(&t26_route_glyph_total);
    if (t26_route_glyphs != NULL && i < 32768u) {
        t26_route_glyphs[i].tick = now;
        t26_route_glyphs[i].ch = ch;
        t26_route_glyphs[i].tid = tid;
        t26_route_glyphs[i].pc = pc;
        b04_t26_st32(&t26_route_glyph_valid[i], 1u);
    }
    b04_t26_st32(&t26_route_glyph_total, i + 1u);
    for (k = 0u; k < 12u; ++k) {
        if (ch == t26_route_keys[k][2] &&
            prev[tid] == t26_route_keys[k][1] &&
            prev2[tid] == t26_route_keys[k][0]) {
            uint64_t zero = 0ull;
            __atomic_compare_exchange_n(&t26_route_first_text[k], &zero,
                                        times2[tid], 0, __ATOMIC_RELEASE,
                                        __ATOMIC_RELAXED);
            if (zero == 0ull || __atomic_load_n(&t26_route_first_text[k], __ATOMIC_ACQUIRE) == times2[tid]) {
                if (zero == 0ull) {
                    if (b04_t26_on)
                        b04_t26_event_push(T26_EV_TEXT_MARK, pc, 0u,
                                           t26_route_textid[k], 0u, 0u, 0u,
                                           times2[tid], 0u, 0);
                }
            }
            if (k == 11u) {
                b04_t26_st32(&t26_route_stop, 1u);
                if (!b04_t26_ld32(&t26_route_stopped_once)) {
                    b04_t26_st32(&t26_route_stopped_once, 1u);
                    if (b04_t26_on)
                        b04_t26_event_push(T26_EV_ROUTE_STOP, pc, 0u,
                                           80u, 0u, 0u, 0u,
                                           now, 0u, 1);
                }
            }
        }
    }
    if (ch == 0xbce4u) cnt[tid] = 1u;
    if (ch == 0xb6feu && cnt[tid]) cnt[tid] = 2u;
    if (ch == 0xb6d4u && cnt[tid] >= 2u) {
        b04_t26_st32(&t26_route_stop, 1u);
        if (!b04_t26_ld32(&t26_route_stopped_once)) {
            b04_t26_st32(&t26_route_stopped_once, 1u);
            if (b04_t26_on)
                b04_t26_event_push(T26_EV_ROUTE_STOP, pc, 0u,
                                   81u, 0u, 0u, 0u,
                                   now, 0u, 1);
        }
    }
    if (ch == 0xd6c5u &&
        (prev[tid] == 0xb6d4u || cnt[tid] >= 2u ||
         b04_t26_ld32(&t26_route_stop))) {
        uint64_t zero = 0ull;
        __atomic_compare_exchange_n(&t26_route_endglyph, &zero, now,
                                    0, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
        b04_t26_st32(&t26_route_stop, 1u);
    }
    prev2[tid] = prev[tid];
    prev[tid] = ch;
    times2[tid] = times[tid];
    times[tid] = now;
}

void b04_t26_route_capture(const void *pixels, unsigned seq, uint64_t tick)
{
    static const unsigned which[5] = {0u, 2u, 9u, 11u, 11u};
    unsigned i;
    if (!b04_t26_route_on || !b04_t26_ld32(&t26_route_active_story) ||
        pixels == NULL || t26_route_shots == NULL) return;
    s10_roi_capture((const uint8_t*)pixels,seq,tick);
    for (i = 0u; i < 5u; ++i) {
        uint64_t mark;
        uint64_t delay;
        if (b04_t26_ld32(&t26_route_snap[i])) continue;
        mark = __atomic_load_n(&t26_route_first_text[which[i]], __ATOMIC_ACQUIRE);
        if (i == 4u) mark = __atomic_load_n(&t26_route_endglyph, __ATOMIC_ACQUIRE);
        delay = (i == 4u) ? 38400000ull : 9600000ull;
        if (!mark || tick < mark + delay) continue;
        memcpy(t26_route_shots + (size_t)i * 1024u * 576u * 4u,
               pixels, 1024u * 576u * 4u);
        t26_route_stamp[i] = tick;
        b04_t26_st32(&t26_route_snap[i], seq ? seq : 1u);
    }
}

static void t26_route_dump(void)
{
    unsigned i, sent;
    char line[200];
    char path[120];
    FILE *f;
    if (!b04_t26_route_on || b04_t26_ld32(&t26_route_dumped)) return;
    b04_t26_st32(&t26_route_dumped, 1u);
    s10_roi_dump();
    for (i = 0u; i < 12u; ++i) {
        uint64_t t = __atomic_load_n(&t26_route_first_text[i], __ATOMIC_ACQUIRE);
        if (!t) continue;
        snprintf(line, sizeof(line), "T26R text=%u tick=%llu",
                 t26_route_textid[i], (unsigned long long)t);
        t26_route_evidence(line);
    }
    sent = b04_t26_ld32(&t26_route_glyph_total);
    if (sent > 32768u) sent = 32768u;
    snprintf(path, sizeof(path), "%s", "sdmc:/muramasa/route26-g.csv");
#ifndef __SWITCH__
    snprintf(path, sizeof(path), "%s", "route26-g.csv");
#endif
    f = fopen(path, "wx");
    if (f != NULL) {
        unsigned n = 0u;
        fprintf(f, "tick,code,tid,pc\n");
        for (i = 0u; i < sent; ++i) {
            if (!t26_route_glyph_valid[i]) continue;
            fprintf(f, "%llu,%u,%u,%u\n",
                    (unsigned long long)t26_route_glyphs[i].tick,
                    t26_route_glyphs[i].ch, t26_route_glyphs[i].tid,
                    t26_route_glyphs[i].pc);
            ++n;
        }
        fclose(f);
        snprintf(line, sizeof(line), "T26R glyphs=%u total=%u", n, sent);
        t26_route_evidence(line);
    }
    for (i = 0u; i < 5u; ++i) {
        unsigned seq = b04_t26_ld32(&t26_route_snap[i]);
        if (!seq) continue;
        snprintf(path, sizeof(path), "sdmc:/muramasa/route26-%u.raw", i);
#ifndef __SWITCH__
        snprintf(path, sizeof(path), "route26-%u.raw", i);
#endif
        f = fopen(path, "wb");
        if (f == NULL) continue;
        {
            size_t n = fwrite(t26_route_shots + (size_t)i * 1024u * 576u * 4u,
                              1u, 1024u * 576u * 4u, f);
            fclose(f);
            snprintf(line, sizeof(line),
                     "T26R capture=%u seq=%u tick=%llu bytes=%u",
                     i, seq, (unsigned long long)t26_route_stamp[i], (unsigned)n);
            t26_route_evidence(line);
        }
    }
    {
        uint64_t end = __atomic_load_n(&t26_route_endglyph, __ATOMIC_ACQUIRE);
        uint64_t first80 = __atomic_load_n(&t26_route_first_text[11], __ATOMIC_ACQUIRE);
        if (!end) end = first80;
        snprintf(line, sizeof(line),
                 "T26R END last=%llu glyphs=%u stopping=%u",
                 (unsigned long long)end, sent,
                 (unsigned)b04_t26_ld32(&t26_route_stop));
        t26_route_evidence(line);
    }
}

int b04_t26_route_done(void)
{
    uint64_t end, now;
    if (!b04_t26_route_on || !b04_t26_ld32(&t26_route_stop)) return 0;
    if (!b04_t26_ld32(&t26_route_active_story)) return 0;
    end = __atomic_load_n(&t26_route_endglyph, __ATOMIC_ACQUIRE);
    if (!end) end = __atomic_load_n(&t26_route_first_text[11], __ATOMIC_ACQUIRE);
    if (!end) return 0;
    now = b04_t26_tick();
    if (now < end + 57600000ull) return 0; /* 3 s tail */
    t26_route_dump();
    return 1;
}

void b04_t26_route_finish(void)
{
    if (b04_t26_route_on) t26_route_dump();
}

#else /* !__SWITCH__: route capture/auto-stop is Switch diagnostic only */

static int b04_t26_route_on;
void b04_t26_route_init(void) { b04_t26_route_on = 0; }
int b04_t26_route_enabled(void) { return 0; }
int b04_t26_route_stop_requested(void) { return 0; }
void b04_t26_route_nss(const char *path) { (void)path; }
void b04_t26_route_glyph(uint32_t ch, unsigned tid, unsigned pc)
{ (void)ch; (void)tid; (void)pc; }
void b04_t26_route_capture(const void *pixels, unsigned seq, uint64_t tick)
{ (void)pixels; (void)seq; (void)tick; }
int b04_t26_route_done(void) { return 0; }
void b04_t26_route_finish(void) { }

#endif

#endif /* B04_T26_ROUTE_INC */
