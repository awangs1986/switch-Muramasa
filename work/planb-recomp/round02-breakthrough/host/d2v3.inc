/* PLANB T05b-CPU: single-call D2 v3 (0x0041DF90 variant_08 / ALPHA)
 * internal page-lookup optimization, directly consuming the original guest
 * rows and page table.
 *
 * Scope
 * -----
 * Only the per-pixel page lookup of 0x0041DF90's ALPHA row form
 * (flags & 0x100, S != 0, page resolved per pixel) is changed.  Each D2 call
 * still executes synchronously in the native blitter, row by row, in the
 * exact original order, writing directly into the real destination canvas.
 * Nothing from the batch is copied: the original guest row descriptors
 * (P/Q/R/S/F/dst) and the original guest page table are consumed in place.
 * The safety pass stores only control metadata and resolved host pointers for
 * the page-table entries the call actually touches.
 *
 * Modes (opt-in, default OFF):
 *   sdmc:/muramasa/b04-d2v3.txt   Win64: B04_D2V3
 *     off     exact original implementation (default when absent/unknown)
 *     naive   direct page-lookup naive inner loop
 *     seg     direct page-lookup segmented inner loop (constant-qidx runs)
 *     auto    small-area / short-run rows -> naive, larger -> seg
 *     verify  three-way same-source check (orig / naive / seg) on identical
 *             copies of the exact pre-D2 destination surface before the real
 *             call runs; any mismatch or unproven safety falls back to orig.
 *
 * This file is included once in b04_probe.c just before b04_b52_walk().
 */

#ifndef B04_D2V3_INC
#define B04_D2V3_INC

static int b04_b52_walk(unsigned kind, const B04BlitHead *h, int exec,
                        uint32_t *lo, uint32_t *hi);

#define B04_D2V3_CANVAS_BYTES (1024u * 576u * 4u)
#define B04_D2V3_TBL_MAX      4096u
#define B04_D2V3_ROW_MAX      640u
#define B04_D2V3_DST_MAX      640u
#define B04_D2V3_CAP_MAGIC    0x33563244u   /* "D2V3" */
#define B04_D2V3_CAP_VERSION  1u

enum {
    B04_D2V3_MODE_OFF = 0,
    B04_D2V3_MODE_NAIVE,
    B04_D2V3_MODE_SEG,
    B04_D2V3_MODE_AUTO,
    B04_D2V3_MODE_VERIFY
};

enum {
    B04_D2V3_K_ORIG = 0,
    B04_D2V3_K_NAIVE,
    B04_D2V3_K_SEG,
    B04_D2V3_K_COUNT
};

enum {
    B04_D2V3_R_NONE = 0,
    B04_D2V3_R_GEOMETRY,
    B04_D2V3_R_PHASE_WRAP,
    B04_D2V3_R_TABLE_RANGE,
    B04_D2V3_R_TABLE_SPAN,
    B04_D2V3_R_NULL_PAGE,
    B04_D2V3_R_SRC_WRAP,
    B04_D2V3_R_SRC_SPAN,
    B04_D2V3_R_ALIAS_TABLE,
    B04_D2V3_R_ALIAS_SRC,
    B04_D2V3_R_BOOKKEEPING,
    B04_D2V3_R_STRIDE,
    B04_D2V3_R_MISMATCH,
    B04_D2V3_R_COUNT
};

static const char *const b04_d2v3_reason_name[B04_D2V3_R_COUNT] = {
    "none", "geometry", "phase_wrap", "table_range", "table_span",
    "null_page", "src_wrap", "src_span", "alias_table", "alias_src",
    "bookkeeping", "stride", "mismatch"
};

static const char *const b04_d2v3_mode_name[5] = {
    "off", "naive", "seg", "auto", "verify"
};

/* ---- timing (QPC on Win64, system tick on Switch) ------------------- */
static uint64_t b04_d2v3_freq_cached;
static uint64_t b04_d2v3_ticks(void)
{
#ifdef __SWITCH__
    return armGetSystemTick();
#else
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    return (uint64_t)q.QuadPart;
#endif
}
static uint64_t b04_d2v3_freq(void)
{
    if (b04_d2v3_freq_cached == 0u) {
#ifdef __SWITCH__
        b04_d2v3_freq_cached = (uint64_t)armGetSystemTickFreq();
#else
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        b04_d2v3_freq_cached = (uint64_t)f.QuadPart;
#endif
        if (b04_d2v3_freq_cached == 0u) b04_d2v3_freq_cached = 1u;
    }
    return b04_d2v3_freq_cached;
}
static uint32_t b04_d2v3_us(uint64_t dt)
{
    uint64_t us = (dt * 1000000ull) / b04_d2v3_freq();
    if (us > 0xFFFFFFFFull) us = 0xFFFFFFFFull;
    return (uint32_t)us;
}

static void b04_d2v3_evidence(const char *line)
{
    if (line == NULL || line[0] == 0) return;
#ifdef __SWITCH__
    b04_sw_evidence(line);
#else
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
#endif
}

/* ---- configuration -------------------------------------------------- */
static int b04_d2v3_mode = -1;
static int b04_d2v3_capture_on;
static int b04_d2v3_cap_limit;
static char b04_d2v3_cap_dir[256];
static int b04_d2v3_cap_counter;
static int b04_d2v3_hard_fail;

static char b04_d2v3_lc(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int b04_d2v3_parse_mode(const char *s)
{
    char b[32];
    int n = 0;
    const char *p = s;
    if (s == NULL) return B04_D2V3_MODE_OFF;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    while (*p != 0 && n < 31 &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        b[n++] = b04_d2v3_lc(*p);
        ++p;
    }
    b[n] = 0;
    if (n == 0 || strcmp(b, "off") == 0 || strcmp(b, "0") == 0) {
        return B04_D2V3_MODE_OFF;
    }
    if (strcmp(b, "naive") == 0) return B04_D2V3_MODE_NAIVE;
    if (strcmp(b, "seg") == 0) return B04_D2V3_MODE_SEG;
    if (strcmp(b, "auto") == 0) return B04_D2V3_MODE_AUTO;
    if (strcmp(b, "verify") == 0) return B04_D2V3_MODE_VERIFY;
    return B04_D2V3_MODE_OFF;
}

static void b04_d2v3_mkdir(const char *dir)
{
    if (dir == NULL || dir[0] == 0) return;
#ifdef __SWITCH__
    (void)mkdir(dir, 0777);
#else
    (void)CreateDirectoryA(dir, NULL);
#endif
}

static void b04_d2v3_mode_init(void)
{
    char cfg[128];
    if (b04_d2v3_mode >= 0) return;
    b04_d2v3_mode = B04_D2V3_MODE_OFF;
    b04_d2v3_capture_on = 0;
    b04_d2v3_cap_limit = 16;
    b04_d2v3_cap_dir[0] = 0;
    b04_d2v3_cap_counter = 0;
    cfg[0] = 0;
#ifdef __SWITCH__
    {
        FILE *f = fopen("sdmc:/muramasa/b04-d2v3.txt", "rb");
        if (f != NULL) {
            if (fgets(cfg, (int)sizeof(cfg), f) == NULL) cfg[0] = 0;
            fclose(f);
        }
        b04_d2v3_mode = b04_d2v3_parse_mode(cfg);
        {
            FILE *d = fopen("sdmc:/muramasa/b04-d2v3-dump.txt", "rb");
            if (d != NULL) {
                char db[64];
                if (fgets(db, (int)sizeof(db), d) == NULL) db[0] = 0;
                fclose(d);
                b04_d2v3_capture_on = 1;
                {
                    long n = strtol(db, NULL, 10);
                    if (n > 0 && n <= 32) b04_d2v3_cap_limit = (int)n;
                }
                snprintf(b04_d2v3_cap_dir, sizeof(b04_d2v3_cap_dir),
                         "sdmc:/muramasa/t05b_cpu-lab");
                b04_d2v3_mkdir(b04_d2v3_cap_dir);
            }
        }
    }
#else
    {
        const char *v = getenv("B04_D2V3");
        if (v != NULL) {
            snprintf(cfg, sizeof(cfg), "%s", v);
            b04_d2v3_mode = b04_d2v3_parse_mode(cfg);
        }
        {
            const char *dd = getenv("B04_D2V3_DUMP_DIR");
            const char *dl = getenv("B04_D2V3_DUMP_MAX");
            if (dd != NULL && dd[0]) {
                snprintf(b04_d2v3_cap_dir, sizeof(b04_d2v3_cap_dir), "%s", dd);
                b04_d2v3_capture_on = 1;
                b04_d2v3_mkdir(b04_d2v3_cap_dir);
                if (dl != NULL && dl[0]) {
                    long n = strtol(dl, NULL, 10);
                    if (n > 0 && n <= 32) b04_d2v3_cap_limit = (int)n;
                }
            }
        }
    }
#endif
    if (b04_d2v3_mode != B04_D2V3_MODE_OFF || b04_d2v3_capture_on) {
        char line[320];
        snprintf(line, sizeof(line),
                 "D2V3 init mode=%s capture=%d cap_limit=%d dir=%s",
                 b04_d2v3_mode_name[b04_d2v3_mode], b04_d2v3_capture_on,
                 b04_d2v3_cap_limit, b04_d2v3_cap_dir);
        b04_d2v3_evidence(line);
    }
}

/* ---- statistics ----------------------------------------------------- */
static struct {
    uint64_t calls;
    uint64_t rows, pixels, segments;
    uint64_t k_used[B04_D2V3_K_COUNT];
    uint64_t rej[B04_D2V3_R_COUNT];
    uint64_t fallback;
    uint64_t verify_calls, verify_compare_bytes, verify_diffs;
    uint64_t verify_bad_bytes, verify_state_diffs, verify_counter_diffs;
    uint64_t prep_ticks, exec_ticks;
    uint64_t cap_written;
    uint64_t auto_naive, auto_seg;
} b04_d2v3_stat;

static uint64_t b04_d2v3_cur_exec_ticks;

/* ---- plan ----------------------------------------------------------- */
typedef struct {
    uint32_t y;
    uint32_t xs;
    uint32_t nb;
    uint32_t wb;
    uint32_t npix;
    uint32_t P, Q, R, S;
    uint32_t dst_va;
    uint32_t dst_off;
} B04D2V3V3Row;

typedef struct {
    int active;
    int call_ready;
    int has_v3;
    int guard_ok;
    int refined;
    unsigned reject_reason;
    int chosen;                 /* B04_D2V3_K_* */
    uint32_t qmin, qmax, qcount;
    uint32_t tbl_va;
    const uint8_t *tbl_host;    /* host pointer at tbl_va + qmin*4 */
    uint32_t v3_n;
    uint32_t dst_n;
    uint64_t npix_total;
    uint64_t segments_total;
    uint64_t prep_ticks;
    uint32_t frame;
    uint32_t mode_at_call;
    B04D2V3V3Row v3[B04_D2V3_ROW_MAX];
    struct {
        const uint8_t *host;
        uint32_t va;
        uint32_t len;
    } dst[B04_D2V3_DST_MAX];
    uint8_t used[B04_D2V3_TBL_MAX];
    uint32_t pi_min[B04_D2V3_TBL_MAX];
    uint32_t pi_max[B04_D2V3_TBL_MAX];
    uint32_t page_va[B04_D2V3_TBL_MAX];
    const uint8_t *page_host[B04_D2V3_TBL_MAX]; /* adjusted: + (pi<<2) */
} B04D2V3Plan;

static B04D2V3Plan b04_d2v3_plan;
static int b04_d2v3_force_kernel = -1;
static uint32_t b04_d2v3_call_seq;

typedef struct {
    int pending;
    uint32_t frame;
    uint32_t mode;
    uint32_t chosen;
    uint32_t guard_ok;
    uint32_t reject;
    uint32_t rows;
    uint32_t qmin, qmax;
    uint32_t verify_ran;
    uint32_t verify_diffs;
    uint32_t verify_state_diffs;
    uint32_t verify_counter_diffs;
    uint32_t verify_bad_bytes;
    uint32_t verify_us[3];
    uint64_t pixels;
    uint64_t segments;
    uint64_t prep_ticks;
    uint64_t exec_ticks;
} B04D2V3LogPend;

static B04D2V3LogPend b04_d2v3_logpend;

static void b04_d2v3_reject(unsigned reason)
{
    if (b04_d2v3_plan.reject_reason == (unsigned)B04_D2V3_R_NONE) {
        b04_d2v3_plan.reject_reason = reason;
    }
}

static void b04_d2v3_plan_begin(const B04BlitHead *h)
{
    B04D2V3Plan *p = &b04_d2v3_plan;
    b04_d2v3_mode_init();
    p->active = 0;
    p->call_ready = 0;
    p->has_v3 = 0;
    p->guard_ok = 0;
    p->refined = 0;
    p->reject_reason = (unsigned)B04_D2V3_R_NONE;
    p->chosen = B04_D2V3_K_ORIG;
    p->qmin = 0xFFFFFFFFu;
    p->qmax = 0u;
    p->qcount = 0u;
    p->tbl_va = (h != NULL) ? h->tbl : 0u;
    p->tbl_host = NULL;
    p->v3_n = 0u;
    p->dst_n = 0u;
    p->npix_total = 0u;
    p->segments_total = 0u;
    p->prep_ticks = 0u;
    p->frame = b04_frame_counter;
    p->mode_at_call = (uint32_t)b04_d2v3_mode;
    if (b04_d2v3_mode == B04_D2V3_MODE_OFF && !b04_d2v3_capture_on) return;
    p->active = 1;
}

static void b04_d2v3_plan_add_dst(const uint8_t *host, uint32_t va, uint32_t len)
{
    B04D2V3Plan *p = &b04_d2v3_plan;
    if (!p->active || len == 0u || host == NULL) return;
    if (p->dst_n >= B04_D2V3_DST_MAX) {
        b04_d2v3_reject(B04_D2V3_R_GEOMETRY);
        return;
    }
    p->dst[p->dst_n].host = host;
    p->dst[p->dst_n].va = va;
    p->dst[p->dst_n].len = len;
    ++p->dst_n;
}

static void b04_d2v3_plan_add_v3(const B04B52Row *row, uint32_t y,
                                 uint32_t xs, uint32_t nb, uint32_t wb,
                                 uint32_t dst_va, const uint8_t *dst_host)
{
    B04D2V3Plan *p = &b04_d2v3_plan;
    uint32_t npix;
    int64_t pend, qend;
    uint32_t qlo, qhi;
    B04D2V3V3Row *r;
    (void)dst_host;
    if (!p->active || row->variant != (unsigned)B04_B52_V_ALPHA) return;
    p->has_v3 = 1;
    if (p->v3_n >= B04_D2V3_ROW_MAX) {
        b04_d2v3_reject(B04_D2V3_R_GEOMETRY);
        return;
    }
    npix = row->groups * 2u + row->tail;
    if (npix == 0u) {
        b04_d2v3_reject(B04_D2V3_R_GEOMETRY);
        return;
    }
    pend = (int64_t)(uint32_t)row->P +
           (int64_t)(int32_t)row->R * (int64_t)(npix - 1u);
    qend = (int64_t)(uint32_t)row->Q +
           (int64_t)(int32_t)row->S * (int64_t)(npix - 1u);
    if (pend < 0 || pend > 0xFFFFFFFFll ||
        qend < 0 || qend > 0xFFFFFFFFll) {
        b04_d2v3_reject(B04_D2V3_R_PHASE_WRAP);
        return;
    }
    qlo = (uint32_t)(qend < (int64_t)row->Q ? qend : (int64_t)row->Q) >> 16;
    qhi = (uint32_t)(qend > (int64_t)row->Q ? qend : (int64_t)row->Q) >> 16;
    if (p->qmin > qlo) p->qmin = qlo;
    if (p->qmax < qhi) p->qmax = qhi;
    r = &p->v3[p->v3_n++];
    r->y = y;
    r->xs = xs;
    r->nb = nb;
    r->wb = wb;
    r->npix = npix;
    r->P = row->P;
    r->Q = row->Q;
    r->R = row->R;
    r->S = row->S;
    r->dst_va = dst_va;
    p->npix_total += npix;
    {
        int32_t Ss = (int32_t)row->S;
        uint64_t seg;
        if (Ss == 0) {
            seg = 1u;
        } else {
            uint32_t mag = (Ss > 0) ? (uint32_t)Ss : (uint32_t)(-(int64_t)Ss);
            uint64_t qspan = (uint64_t)qhi - (uint64_t)qlo + 1u;
            seg = (mag >= 65536u) ? (uint64_t)npix : qspan;
            if (seg > (uint64_t)npix) seg = (uint64_t)npix;
            if (seg == 0u) seg = 1u;
        }
        p->segments_total += seg;
    }
}

static int b04_d2v3_overlap_u64(uint64_t a, uint64_t alen,
                                uint64_t b, uint64_t blen)
{
    if (alen == 0u || blen == 0u) return 0;
    return (a < b + blen) && (b < a + alen);
}

static void b04_d2v3_mark_entry(B04D2V3Plan *p, uint32_t qi,
                                uint32_t p_lo, uint32_t p_hi)
{
    uint32_t idx;
    if (qi < p->qmin || qi > p->qmax || p->qcount == 0u) {
        b04_d2v3_reject(B04_D2V3_R_TABLE_RANGE);
        return;
    }
    idx = qi - p->qmin;
    if (idx >= p->qcount) {
        b04_d2v3_reject(B04_D2V3_R_TABLE_RANGE);
        return;
    }
    p->used[idx] = 1u;
    if (p_lo < p->pi_min[idx]) p->pi_min[idx] = p_lo;
    if (p_hi > p->pi_max[idx]) p->pi_max[idx] = p_hi;
}

/* Rebuild the per-qidx pixel bounds.  exact==0 uses a conservative bound (the
 * row's full monotone P range for every qidx the row touches); exact==1 scans
 * every pixel for the tight bounds.  The conservative pass is O(rows*qidx)
 * with no divisions; exact is only needed when a tight mapping or a large
 * stride (|S| >= 1.0 pixel/px) requires it. */
static void b04_d2v3_build_entries(B04D2V3Plan *p, int exact)
{
    uint32_t k, j;
    for (j = 0u; j < p->qcount; ++j) {
        p->used[j] = 0u;
        p->pi_min[j] = 0xFFFFFFFFu;
        p->pi_max[j] = 0u;
        p->page_va[j] = 0u;
        p->page_host[j] = NULL;
    }
    for (k = 0u; k < p->v3_n; ++k) {
        const B04D2V3V3Row *r = &p->v3[k];
        int64_t pend = (int64_t)r->P +
                       (int64_t)(int32_t)r->R * (int64_t)(r->npix - 1u);
        uint32_t pu = (uint32_t)(pend < (int64_t)r->P ? pend : (int64_t)r->P);
        uint32_t pv = (uint32_t)(pend > (int64_t)r->P ? pend : (int64_t)r->P);
        uint32_t p_lo = pu >> 16;
        uint32_t p_hi = pv >> 16;
        int64_t qs = (int64_t)(int32_t)r->S;
        uint32_t mag;
        if (exact || qs <= -65536 || qs >= 65536) {
            uint32_t i;
            for (i = 0u; i < r->npix; ++i) {
                int64_t Pv = (int64_t)r->P +
                             (int64_t)(int32_t)r->R * (int64_t)i;
                int64_t Qv = (int64_t)r->Q + qs * (int64_t)i;
                uint32_t pi = (uint32_t)Pv >> 16;
                uint32_t qi = (uint32_t)Qv >> 16;
                b04_d2v3_mark_entry(p, qi, pi, pi);
                if (p->reject_reason != (unsigned)B04_D2V3_R_NONE) return;
            }
            continue;
        }
        if (qs == 0) {
            b04_d2v3_mark_entry(p, (uint32_t)r->Q >> 16, p_lo, p_hi);
            if (p->reject_reason != (unsigned)B04_D2V3_R_NONE) return;
            continue;
        }
        {
            int64_t qend = (int64_t)r->Q + qs * (int64_t)(r->npix - 1u);
            uint32_t qlo = (uint32_t)(qend < (int64_t)r->Q ? qend : (int64_t)r->Q) >> 16;
            uint32_t qhi = (uint32_t)(qend > (int64_t)r->Q ? qend : (int64_t)r->Q) >> 16;
            uint32_t qi;
            mag = (qs > 0) ? (uint32_t)qs : (uint32_t)(-qs);
            (void)mag;
            for (qi = qlo; qi <= qhi; ++qi) {
                b04_d2v3_mark_entry(p, qi, p_lo, p_hi);
                if (p->reject_reason != (unsigned)B04_D2V3_R_NONE) return;
                if (qi == 0xFFFFFFFFu) break;
            }
        }
    }
}

#include "t14_v3.inc"

/* Resolve the visited table entries to host page pointers and prove spans and
 * alias safety.  Returns 1 when every check passed. */
static int b04_d2v3_resolve_pages(B04D2V3Plan *p)
{
    T14Envelope env=t14_v3_envelope(p);
    uint32_t idx;
    uint64_t tbl_bytes = (uint64_t)p->qcount * 4u;
    for (idx = 0u; idx < p->qcount; ++idx) {
        uint32_t page, pi_lo, pi_hi, start_va, len_bytes;
        uint64_t pbase64, hi64, start64;
        const uint8_t *host_min, *host_adj;
        uint32_t avail;
        uint32_t d;
        if (!p->used[idx]) continue;
        page = *(const uint32_t *)(const void *)(p->tbl_host + ((size_t)idx << 2));
        p->page_va[idx] = page;
        if (page == 0u) {
            b04_d2v3_reject(B04_D2V3_R_NULL_PAGE);
            return 0;
        }
        pi_lo = p->pi_min[idx];
        pi_hi = p->pi_max[idx];
        if (pi_lo > pi_hi) {
            b04_d2v3_reject(B04_D2V3_R_SRC_SPAN);
            return 0;
        }
        pbase64 = (uint64_t)page;
        hi64 = pbase64 + ((uint64_t)pi_hi << 2) + 4u;
        if (hi64 > 0x100000000ull) {
            b04_d2v3_reject(B04_D2V3_R_SRC_WRAP);
            return 0;
        }
        len_bytes = (pi_hi - pi_lo) * 4u + 4u;
        avail = b04_blit_src_avail(page);
        if ((uint64_t)avail >= ((uint64_t)pi_hi << 2) + 4u) {
            start64 = pbase64 + ((uint64_t)pi_lo << 2);
            if (start64 > 0xFFFFFFFFull) {
                b04_d2v3_reject(B04_D2V3_R_SRC_WRAP);
                return 0;
            }
            start_va = (uint32_t)start64;
            host_min = b04_mem8_ptr(start_va);
        } else {
            start64 = pbase64 + ((uint64_t)pi_lo << 2);
            if (start64 > 0xFFFFFFFFull) {
                b04_d2v3_reject(B04_D2V3_R_SRC_WRAP);
                return 0;
            }
            start_va = (uint32_t)start64;
            if ((uint64_t)b04_blit_src_avail(start_va) < (uint64_t)len_bytes) {
                b04_d2v3_reject(B04_D2V3_R_SRC_SPAN);
                return 0;
            }
            host_min = b04_mem8_ptr(start_va);
        }
        if (host_min == NULL) {
            b04_d2v3_reject(B04_D2V3_R_SRC_SPAN);
            return 0;
        }
        host_adj = (const uint8_t *)((uintptr_t)host_min -
                                     (uintptr_t)((uint64_t)pi_lo << 2));
        int separate=t14_v3_clear_page(env,host_min,start_va,len_bytes);
        if (separate) {
            b04_p2_atomic_add(&t14_v3_pages,1u);
            if (t14_v3_mode==1u) {
                p->page_host[idx]=host_adj;
                continue;
            }
        }
        /* alias: source page span vs every destination row written by the call */
        for (d = 0u; d < p->dst_n; ++d) {
            uint64_t dh = (uint64_t)(uintptr_t)p->dst[d].host;
            uint64_t rh = (uint64_t)(uintptr_t)host_min;
            if (b04_d2v3_overlap_u64(rh, len_bytes, dh, p->dst[d].len) ||
                b04_d2v3_overlap_u64((uint64_t)start_va, len_bytes,
                                     (uint64_t)p->dst[d].va, p->dst[d].len)) {
                if (separate) b04_p2_atomic_add(&t14_v3_bad,1u);
                b04_d2v3_reject(B04_D2V3_R_ALIAS_SRC);
                return 0;
            }
        }
        if (separate) b04_p2_atomic_add(&t14_v3_tested,1u);
        (void)tbl_bytes;
        p->page_host[idx] = host_adj;
    }
    return 1;
}

/* ---- capture (raw original page table + pages + pre/post canvas) ---- */
#pragma pack(push, 1)
typedef struct {
    uint32_t magic, version;
    uint32_t frame, seq;
    uint32_t flags, F, tbl_va, canvas_va, canvas_bytes;
    uint32_t qmin, qmax, qcount;
    uint32_t rows_n, pages_n, dst_n;
    uint32_t guard_ok, reject;
    uint64_t npix_total, segments_total;
} B04D2V3CapHeader;

typedef struct {
    uint32_t y, xs, nb, wb, npix, P, Q, R, S, dst_va, dst_off;
} B04D2V3CapRow;

typedef struct {
    uint32_t page_va, pi_lo, pi_count;
} B04D2V3CapPageRec;
#pragma pack(pop)

typedef struct {
    uint32_t page_va;
    uint32_t pi_lo;
    uint32_t pi_hi;
    uint8_t *bytes;
} B04D2V3CapPage;

typedef struct {
    int active;
    uint32_t seq, frame;
    B04D2V3CapHeader hdr;
    B04D2V3CapRow *rows;
    B04D2V3CapPage *pages;
    uint32_t pages_n;
    uint8_t *tbl_bytes;
    uint8_t *before;
    uint8_t *after;
    uint32_t *canvas_va_out;
    uint8_t *canvas_host;
} B04D2V3Capture;

static B04D2V3Capture b04_d2v3_cap;

static void b04_d2v3_cap_free(void)
{
    uint32_t i;
    if (b04_d2v3_cap.pages != NULL) {
        for (i = 0u; i < b04_d2v3_cap.pages_n; ++i) {
            free(b04_d2v3_cap.pages[i].bytes);
        }
        free(b04_d2v3_cap.pages);
    }
    free(b04_d2v3_cap.rows);
    free(b04_d2v3_cap.tbl_bytes);
    free(b04_d2v3_cap.before);
    free(b04_d2v3_cap.after);
    memset(&b04_d2v3_cap, 0, sizeof(b04_d2v3_cap));
}

static void b04_d2v3_cap_abort(void)
{
    if (b04_d2v3_cap.active) b04_d2v3_cap_free();
}

static int b04_d2v3_capture_begin(const B04BlitHead *h, B04D2V3Plan *p)
{
    uint32_t qcount = p->qcount;
    uint32_t *elo = NULL, *ehi = NULL;
    uint8_t *ev = NULL;
    uint8_t *base = NULL;
    uint32_t canvas_va;
    uint32_t k, idx;
    uint32_t max_pages = qcount;
    if (!b04_d2v3_capture_on || b04_d2v3_cap_counter >= b04_d2v3_cap_limit)
        return 0;
    if (p->tbl_host == NULL || qcount == 0u || qcount > B04_D2V3_TBL_MAX)
        return 0;
    if (h == NULL || h->A == 0u) return 0;
    canvas_va = b04_read32(h->A + 0x14u);
    if (!b04_blit_span(canvas_va, B04_D2V3_CANVAS_BYTES, &base) || base == NULL)
        return 0;
    elo = (uint32_t *)malloc((size_t)qcount * 4u);
    ehi = (uint32_t *)malloc((size_t)qcount * 4u);
    ev = (uint8_t *)malloc((size_t)qcount);
    if (elo == NULL || ehi == NULL || ev == NULL) {
        free(elo); free(ehi); free(ev);
        return 0;
    }
    for (idx = 0u; idx < qcount; ++idx) {
        elo[idx] = 0xFFFFFFFFu; ehi[idx] = 0u; ev[idx] = 0u;
    }
    /* exact per-qidx accessed pixel range */
    for (k = 0u; k < p->v3_n; ++k) {
        const B04D2V3V3Row *r = &p->v3[k];
        uint32_t i;
        int64_t R = (int64_t)(int32_t)r->R;
        int64_t S = (int64_t)(int32_t)r->S;
        for (i = 0u; i < r->npix; ++i) {
            int64_t Pv = (int64_t)r->P + R * (int64_t)i;
            int64_t Qv = (int64_t)r->Q + S * (int64_t)i;
            uint32_t pi = (uint32_t)Pv >> 16;
            uint32_t qi = (uint32_t)Qv >> 16;
            uint32_t ix;
            if (qi < p->qmin || qi > p->qmax) continue;
            ix = qi - p->qmin;
            if (ix >= qcount) continue;
            ev[ix] = 1u;
            if (pi < elo[ix]) elo[ix] = pi;
            if (pi > ehi[ix]) ehi[ix] = pi;
        }
    }
    b04_d2v3_cap.pages = (B04D2V3CapPage *)calloc((size_t)max_pages,
                                                  sizeof(B04D2V3CapPage));
    if (b04_d2v3_cap.pages == NULL) {
        free(elo); free(ehi); free(ev);
        return 0;
    }
    b04_d2v3_cap.pages_n = 0u;
    for (idx = 0u; idx < qcount; ++idx) {
        uint32_t page, pi_lo, pi_hi, find;
        if (!ev[idx]) continue;
        page = *(const uint32_t *)(const void *)(p->tbl_host + ((size_t)idx << 2));
        if (page == 0u) continue;
        pi_lo = elo[idx]; pi_hi = ehi[idx];
        if (pi_lo > pi_hi) continue;
        find = b04_d2v3_cap.pages_n;
        for (k = 0u; k < b04_d2v3_cap.pages_n; ++k) {
            if (b04_d2v3_cap.pages[k].page_va == page) { find = k; break; }
        }
        if (find == b04_d2v3_cap.pages_n) {
            if (b04_d2v3_cap.pages_n >= max_pages) break;
            b04_d2v3_cap.pages[find].page_va = page;
            b04_d2v3_cap.pages[find].pi_lo = pi_lo;
            b04_d2v3_cap.pages[find].pi_hi = pi_hi;
            b04_d2v3_cap.pages[find].bytes = NULL;
            b04_d2v3_cap.pages_n++;
        } else {
            if (pi_lo < b04_d2v3_cap.pages[find].pi_lo)
                b04_d2v3_cap.pages[find].pi_lo = pi_lo;
            if (pi_hi > b04_d2v3_cap.pages[find].pi_hi)
                b04_d2v3_cap.pages[find].pi_hi = pi_hi;
        }
    }
    free(elo); free(ehi); free(ev);
    for (k = 0u; k < b04_d2v3_cap.pages_n; ++k) {
        B04D2V3CapPage *pg = &b04_d2v3_cap.pages[k];
        uint64_t start64 = (uint64_t)pg->page_va + ((uint64_t)pg->pi_lo << 2);
        uint32_t start_va;
        uint32_t bytes;
        const uint8_t *host;
        if (start64 > 0xFFFFFFFFull) { b04_d2v3_cap_free(); return 0; }
        start_va = (uint32_t)start64;
        bytes = (pg->pi_hi - pg->pi_lo + 1u) * 4u;
        if ((uint64_t)b04_blit_src_avail(pg->page_va) <
            ((uint64_t)pg->pi_hi << 2) + 4u) {
            if ((uint64_t)b04_blit_src_avail(start_va) < (uint64_t)bytes) {
                b04_d2v3_cap_free();
                return 0;
            }
        }
        host = b04_mem8_ptr(start_va);
        if (host == NULL) { b04_d2v3_cap_free(); return 0; }
        pg->bytes = (uint8_t *)malloc(bytes);
        if (pg->bytes == NULL) { b04_d2v3_cap_free(); return 0; }
        memcpy(pg->bytes, host, bytes);
    }
    b04_d2v3_cap.tbl_bytes = (uint8_t *)malloc((size_t)qcount * 4u);
    b04_d2v3_cap.before = (uint8_t *)malloc((size_t)B04_D2V3_CANVAS_BYTES);
    b04_d2v3_cap.after = (uint8_t *)malloc((size_t)B04_D2V3_CANVAS_BYTES);
    b04_d2v3_cap.rows = (B04D2V3CapRow *)calloc((size_t)p->v3_n,
                                                sizeof(B04D2V3CapRow));
    if (b04_d2v3_cap.tbl_bytes == NULL || b04_d2v3_cap.before == NULL ||
        b04_d2v3_cap.after == NULL || b04_d2v3_cap.rows == NULL) {
        b04_d2v3_cap_free();
        return 0;
    }
    memcpy(b04_d2v3_cap.tbl_bytes, p->tbl_host, (size_t)qcount * 4u);
    memcpy(b04_d2v3_cap.before, base, (size_t)B04_D2V3_CANVAS_BYTES);
    for (k = 0u; k < p->v3_n; ++k) {
        const B04D2V3V3Row *r = &p->v3[k];
        B04D2V3CapRow *cr = &b04_d2v3_cap.rows[k];
        cr->y = r->y; cr->xs = r->xs; cr->nb = r->nb; cr->wb = r->wb;
        cr->npix = r->npix; cr->P = r->P; cr->Q = r->Q;
        cr->R = r->R; cr->S = r->S;
        cr->dst_va = r->dst_va;
        cr->dst_off = r->dst_va - canvas_va;
    }
    b04_d2v3_cap.seq = b04_d2v3_cap_counter + 1u;
    b04_d2v3_cap.frame = b04_frame_counter;
    b04_d2v3_cap.canvas_va_out = NULL;
    b04_d2v3_cap.canvas_host = base;
    memset(&b04_d2v3_cap.hdr, 0, sizeof(b04_d2v3_cap.hdr));
    b04_d2v3_cap.hdr.magic = B04_D2V3_CAP_MAGIC;
    b04_d2v3_cap.hdr.version = B04_D2V3_CAP_VERSION;
    b04_d2v3_cap.hdr.frame = b04_d2v3_cap.frame;
    b04_d2v3_cap.hdr.seq = b04_d2v3_cap.seq;
    b04_d2v3_cap.hdr.flags = h->flags;
    b04_d2v3_cap.hdr.F = h->F;
    b04_d2v3_cap.hdr.tbl_va = p->tbl_va;
    b04_d2v3_cap.hdr.canvas_va = canvas_va;
    b04_d2v3_cap.hdr.canvas_bytes = B04_D2V3_CANVAS_BYTES;
    b04_d2v3_cap.hdr.qmin = p->qmin;
    b04_d2v3_cap.hdr.qmax = p->qmax;
    b04_d2v3_cap.hdr.qcount = qcount;
    b04_d2v3_cap.hdr.rows_n = p->v3_n;
    b04_d2v3_cap.hdr.pages_n = b04_d2v3_cap.pages_n;
    b04_d2v3_cap.hdr.dst_n = p->dst_n;
    b04_d2v3_cap.hdr.guard_ok = (uint32_t)p->guard_ok;
    b04_d2v3_cap.hdr.reject = p->reject_reason;
    b04_d2v3_cap.hdr.npix_total = p->npix_total;
    b04_d2v3_cap.hdr.segments_total = p->segments_total;
    b04_d2v3_cap.active = 1;
    (void)canvas_va;
    return 1;
}

static void b04_d2v3_capture_end(void)
{
    B04D2V3Capture *c = &b04_d2v3_cap;
    char path[512];
    FILE *f;
    uint32_t i;
    if (!c->active) return;
    if (c->canvas_host != NULL)
        memcpy(c->after, c->canvas_host, (size_t)B04_D2V3_CANVAS_BYTES);
#ifdef __SWITCH__
    snprintf(path, sizeof(path), "%s/frame%05u_c%03u_v3.bin",
#else
    snprintf(path, sizeof(path), "%s\\frame%05u_c%03u_v3.bin",
#endif
             b04_d2v3_cap_dir, c->frame, c->seq);
    f = fopen(path, "wb");
    if (f != NULL) {
        fwrite(&c->hdr, sizeof(c->hdr), 1u, f);
        fwrite(c->rows, sizeof(B04D2V3CapRow), c->hdr.rows_n, f);
        fwrite(c->tbl_bytes, 4u, c->hdr.qcount, f);
        for (i = 0u; i < c->pages_n; ++i) {
            B04D2V3CapPageRec rec;
            rec.page_va = c->pages[i].page_va;
            rec.pi_lo = c->pages[i].pi_lo;
            rec.pi_count = c->pages[i].pi_hi - c->pages[i].pi_lo + 1u;
            fwrite(&rec, sizeof(rec), 1u, f);
        }
        for (i = 0u; i < c->pages_n; ++i) {
            uint32_t bytes = (c->pages[i].pi_hi - c->pages[i].pi_lo + 1u) * 4u;
            fwrite(c->pages[i].bytes, 1u, bytes, f);
        }
        fwrite(c->before, 1u, (size_t)B04_D2V3_CANVAS_BYTES, f);
        fwrite(c->after, 1u, (size_t)B04_D2V3_CANVAS_BYTES, f);
        fclose(f);
        ++b04_d2v3_cap_counter;
        b04_d2v3_stat.cap_written++;
        {
            char line[360];
            snprintf(line, sizeof(line),
                     "D2V3_CAPTURE path=%s frame=%u seq=%u rows=%u pages=%u "
                     "qmin=%u qmax=%u npix=%llu",
                     path, c->frame, c->seq, c->hdr.rows_n, c->pages_n,
                     c->hdr.qmin, c->hdr.qmax,
                     (unsigned long long)c->hdr.npix_total);
            b04_d2v3_evidence(line);
        }
    } else {
        char line[360];
        snprintf(line, sizeof(line), "D2V3_CAPTURE_FAIL path=%s", path);
        b04_d2v3_evidence(line);
    }
    b04_d2v3_cap_free();
#if 0
    f = NULL;
#endif
}

/* ---- plan finalisation: safety guard before any write -------------- */
static void b04_d2v3_plan_finish(const B04BlitHead *h)
{
    B04D2V3Plan *p = &b04_d2v3_plan;
    uint64_t t0 = b04_d2v3_ticks();
    uint64_t tbl_bytes;
    uint64_t tstart64;
    uint32_t idx, d;
    T14V3Receipt *t14_receipt=NULL;

    if (!p->active) return;
    p->active = 0;              /* consumed */
    p->prep_ticks = 0u;
    if (!p->has_v3) return;
    if (p->v3_n == 0u && p->reject_reason == (unsigned)B04_D2V3_R_NONE) {
        b04_d2v3_reject(B04_D2V3_R_GEOMETRY);
    }

    if (p->reject_reason != (unsigned)B04_D2V3_R_NONE) goto failed;
    if (b04_mem_bookkeeping) {
        b04_d2v3_reject(B04_D2V3_R_BOOKKEEPING);
        goto failed;
    }
    if (p->qmin == 0xFFFFFFFFu || p->qmax < p->qmin ||
        (uint64_t)p->qmax - (uint64_t)p->qmin + 1u > (uint64_t)B04_D2V3_TBL_MAX ||
        p->qmax > 0xFFFFu) {
        b04_d2v3_reject(B04_D2V3_R_TABLE_RANGE);
        goto failed;
    }
    p->qcount = p->qmax - p->qmin + 1u;
    tbl_bytes = (uint64_t)p->qcount * 4u;
    tstart64 = (uint64_t)p->tbl_va + ((uint64_t)p->qmin << 2);
    if (tstart64 > 0xFFFFFFFFull ||
        tstart64 + tbl_bytes > 0x100000000ull) {
        b04_d2v3_reject(B04_D2V3_R_TABLE_SPAN);
        goto failed;
    }
    {
        uint32_t tstart = (uint32_t)tstart64;
        if ((uint64_t)b04_blit_src_avail(tstart) < tbl_bytes) {
            b04_d2v3_reject(B04_D2V3_R_TABLE_SPAN);
            goto failed;
        }
        p->tbl_host = b04_mem8_ptr(tstart);
        if (p->tbl_host == NULL) {
            b04_d2v3_reject(B04_D2V3_R_TABLE_SPAN);
            goto failed;
        }
        for (d = 0u; d < p->dst_n; ++d) {
            uint64_t th = (uint64_t)(uintptr_t)p->tbl_host;
            uint64_t dh = (uint64_t)(uintptr_t)p->dst[d].host;
            if (b04_d2v3_overlap_u64(th, tbl_bytes, dh, p->dst[d].len) ||
                b04_d2v3_overlap_u64((uint64_t)tstart, tbl_bytes,
                                     (uint64_t)p->dst[d].va, p->dst[d].len)) {
                b04_d2v3_reject(B04_D2V3_R_ALIAS_TABLE);
                goto failed;
            }
        }
    }

    if (t14_v3_try(p,&t14_receipt)) goto proved;
    /* Conservative per-qidx bounds, with one exact refinement if the
     * conservative (row-wide) span is not provable. */
    for (;;) {
        unsigned save_reason = p->reject_reason;
        p->reject_reason = (unsigned)B04_D2V3_R_NONE;
        b04_d2v3_build_entries(p, p->refined);
        if (p->reject_reason == (unsigned)B04_D2V3_R_NONE) {
            if (b04_d2v3_resolve_pages(p)) break;   /* proved */
        }
        if (!p->refined) {
            p->refined = 1;
            p->reject_reason = save_reason;
            continue;
        }
        goto failed;
    }
proved:
    (void)idx;
    p->guard_ok = 1;
    if (b04_d2v3_hard_fail) {
        p->guard_ok = 0;
        p->chosen = B04_D2V3_K_ORIG;
        p->reject_reason = (unsigned)B04_D2V3_R_MISMATCH;
        goto failed;
    }
    switch (p->mode_at_call) {
    case B04_D2V3_MODE_NAIVE:
        p->chosen = B04_D2V3_K_NAIVE;
        break;
    case B04_D2V3_MODE_SEG:
        p->chosen = B04_D2V3_K_SEG;
        break;
    case B04_D2V3_MODE_AUTO:
        {
            /* Short runs (small area / tiny rows such as the 1706 shot)
             * dispatch to the naive loop; long runs to the segmented loop.
             * segments_total is exact for |S| < 1.0 px/px and equals the
             * pixel count for larger strides. */
            uint64_t segs = p->segments_total != 0u ? p->segments_total : 1u;
            if (p->npix_total >= segs * 2u) {
                p->chosen = B04_D2V3_K_SEG;
                b04_d2v3_stat.auto_seg++;
            } else {
                p->chosen = B04_D2V3_K_NAIVE;
                b04_d2v3_stat.auto_naive++;
            }
        }
        break;
    default:
        p->chosen = B04_D2V3_K_ORIG;   /* verify / capture-only */
        break;
    }
    p->call_ready = 1;
    if (b04_d2v3_mode != B04_D2V3_MODE_OFF) {
        uint64_t dt = b04_d2v3_ticks() - t0;
        p->prep_ticks = dt;
        b04_d2v3_stat.prep_ticks += dt;
    }
    if (b04_d2v3_capture_on) (void)b04_d2v3_capture_begin(h, p);
    goto logged;

failed:
    p->guard_ok = 0;
    p->chosen = B04_D2V3_K_ORIG;
    p->call_ready = 1;
    if (b04_d2v3_mode != B04_D2V3_MODE_OFF) {
        uint64_t dt = b04_d2v3_ticks() - t0;
        p->prep_ticks = dt;
        b04_d2v3_stat.prep_ticks += dt;
        b04_d2v3_stat.fallback++;
        if (p->reject_reason < (unsigned)B04_D2V3_R_COUNT) {
            b04_d2v3_stat.rej[p->reject_reason]++;
        }
    }
    if (b04_d2v3_capture_on && h != NULL) {
        /* capture still wants the raw rows if the table itself is readable */
        if (p->tbl_host != NULL && p->qcount != 0u) {
            (void)b04_d2v3_capture_begin(h, p);
        }
    }
logged:
    t14_v3_compare(p,t14_receipt);
    if (b04_d2v3_mode != B04_D2V3_MODE_OFF) {
        uint32_t m = (uint32_t)b04_d2v3_mode;
        b04_d2v3_stat.calls++;
        b04_d2v3_stat.rows += p->v3_n;
        b04_d2v3_stat.pixels += p->npix_total;
        b04_d2v3_stat.segments += p->segments_total;
        if (p->guard_ok) {
            if (p->chosen >= 0 && p->chosen < B04_D2V3_K_COUNT)
                b04_d2v3_stat.k_used[p->chosen]++;
        }
        memset(&b04_d2v3_logpend, 0, sizeof(b04_d2v3_logpend));
        b04_d2v3_logpend.pending = 1;
        b04_d2v3_logpend.frame = p->frame;
        b04_d2v3_logpend.mode = m;
        b04_d2v3_logpend.chosen = (uint32_t)p->chosen;
        b04_d2v3_logpend.guard_ok = (uint32_t)p->guard_ok;
        b04_d2v3_logpend.reject = p->reject_reason;
        b04_d2v3_logpend.rows = p->v3_n;
        b04_d2v3_logpend.qmin = p->qmin;
        b04_d2v3_logpend.qmax = p->qmax;
        b04_d2v3_logpend.pixels = p->npix_total;
        b04_d2v3_logpend.segments = p->segments_total;
        b04_d2v3_logpend.prep_ticks = p->prep_ticks;
    }
}

/* ---- execution kernels (consume original rows / page tables) -------- */

/* Naive: direct per-pixel page-table lookup through the resolved host page
 * pointers, exact original pair grouping and integer math. */
static void b04_d2v3_exec_naive(const B04B52Row *row, const B04D2V3Plan *p)
{
    uint32_t P = row->P, Q = row->Q;
    const uint32_t R = row->R, S = row->S, F = row->F;
    const uint32_t qmin = p->qmin;
    const uint8_t *const *tbl = p->page_host;
    uint8_t *dp = row->dst;
    uint32_t g = row->groups;
    for (; g != 0u; --g) {
        const uint8_t *ph0 = tbl[(Q >> 16) - qmin];
        uint32_t s0 = *(const uint32_t *)(const void *)(ph0 + ((P >> 16) << 2));
        P += R; Q += S;
        {
            const uint8_t *ph1 = tbl[(Q >> 16) - qmin];
            uint32_t s1 = *(const uint32_t *)(const void *)(ph1 + ((P >> 16) << 2));
            uint8_t buf[8];
            P += R; Q += S;
            *(uint32_t *)(void *)buf = s0;
            *(uint32_t *)(void *)(buf + 4u) = s1;
#ifdef B04_BLIT_NEON
            b04_b52_pair_d2a_neon(dp, buf, F);
#else
            b04_b52_pair_d2a(dp, buf, F);
#endif
        }
        dp += 8;
    }
    if (row->tail != 0u) {
        const uint8_t *ph = tbl[(Q >> 16) - qmin];
        uint32_t s = *(const uint32_t *)(const void *)(ph + ((P >> 16) << 2));
        b04_b52_one_d2a(dp, s, F);
    }
}

/* Segmented: a contiguous run inside one source page keeps the resolved page
 * pointer in a register; the page table is only consulted when the constant
 * qidx run ends (Q >> 16 changes).  Pair grouping stays aligned to the row,
 * and there is no per-segment division: the run boundary is detected by the
 * cheap qidx compare itself, so the 1706-sized rows (avg run 1.05 px) pay
 * only that compare, while long runs (avg 5..80 px) drop the per-pixel table
 * load. */
static void b04_d2v3_exec_seg(const B04B52Row *row, const B04D2V3Plan *p)
{
    uint32_t P = row->P, Q = row->Q;
    const uint32_t R = row->R, S = row->S, F = row->F;
    (void)S;
    const uint32_t qmin = p->qmin;
    const uint8_t *const *tbl = p->page_host;
    uint8_t *dp = row->dst;
    const uint8_t *ph = NULL;
    uint32_t cur_q = 0xFFFFFFFFu, qn;
    uint32_t g = row->groups;
    for (; g != 0u; --g) {
        qn = Q >> 16;
        if (qn != cur_q) { cur_q = qn; ph = tbl[qn - qmin]; }
        {
            uint32_t s0 = *(const uint32_t *)(const void *)(ph + ((P >> 16) << 2));
            P += R; Q += S;
            qn = Q >> 16;
            if (qn != cur_q) { cur_q = qn; ph = tbl[qn - qmin]; }
            {
                uint32_t s1 = *(const uint32_t *)(const void *)(ph + ((P >> 16) << 2));
                uint8_t buf[8];
                P += R; Q += S;
                *(uint32_t *)(void *)buf = s0;
                *(uint32_t *)(void *)(buf + 4u) = s1;
#ifdef B04_BLIT_NEON
                b04_b52_pair_d2a_neon(dp, buf, F);
#else
                b04_b52_pair_d2a(dp, buf, F);
#endif
            }
        }
        dp += 8;
    }
    if (row->tail != 0u) {
        qn = Q >> 16;
        if (qn != cur_q) { cur_q = qn; ph = tbl[qn - qmin]; }
        {
            uint32_t s = *(const uint32_t *)(const void *)(ph + ((P >> 16) << 2));
            b04_b52_one_d2a(dp, s, F);
        }
    }
}

static int b04_d2v3_row_kernel(const B04B52Row *row)
{
    const B04D2V3Plan *p = &b04_d2v3_plan;
    int k;
    if (!p->call_ready || !p->guard_ok || b04_d2v3_hard_fail) return B04_D2V3_K_ORIG;
    if (row == NULL || row->variant != (unsigned)B04_B52_V_ALPHA) return B04_D2V3_K_ORIG;
    if (row->tbl != p->tbl_va) return B04_D2V3_K_ORIG;
    k = (b04_d2v3_force_kernel >= 0) ? b04_d2v3_force_kernel : p->chosen;
    if (k != B04_D2V3_K_NAIVE && k != B04_D2V3_K_SEG) return B04_D2V3_K_ORIG;
    return k;
}

static void b04_d2v3_exec_row(const B04B52Row *row, int kernel)
{
    if (kernel == B04_D2V3_K_NAIVE) b04_d2v3_exec_naive(row, &b04_d2v3_plan);
    else if (kernel == B04_D2V3_K_SEG) b04_d2v3_exec_seg(row, &b04_d2v3_plan);
    else b04_b52_pair_d2a_samp(row, 1);
}

/* ---- three-way verify on private copies of the real canvas -------- */
static uint8_t *b04_d2v3_vbuf[4];
static size_t b04_d2v3_vbuf_cap;

static int b04_d2v3_vbuf_alloc(void)
{
    size_t i;
    if (b04_d2v3_vbuf_cap >= (size_t)B04_D2V3_CANVAS_BYTES) return 1;
    for (i = 0u; i < 4u; ++i) {
        b04_d2v3_vbuf[i] = (uint8_t *)calloc(1u, (size_t)B04_D2V3_CANVAS_BYTES);
        if (b04_d2v3_vbuf[i] == NULL) {
            size_t j;
            for (j = 0u; j < 4u; ++j) {
                free(b04_d2v3_vbuf[j]);
                b04_d2v3_vbuf[j] = NULL;
            }
            return 0;
        }
    }
    b04_d2v3_vbuf_cap = (size_t)B04_D2V3_CANVAS_BYTES;
    return 1;
}

static void b04_d2v3_verify_run(unsigned kind, const B04BlitHead *h,
                                uint32_t *lo, uint32_t *hi)
{
    B04D2V3Plan *p = &b04_d2v3_plan;
    uint32_t va, d, i, bad_on = 0u, bad_os = 0u, bad_ns = 0u, first = 0u;
    uint8_t *base = NULL;
    B04CpuState cpu_saved;
    B04CpuState cpu_after[3];
    unsigned long var_saved[B04_B52_V_COUNT];
    unsigned long var_after[3][B04_B52_V_COUNT];
    unsigned long rows_saved;
    unsigned long rows_after[3];
    unsigned long long wb_saved;
    unsigned long long wb_after[3];
    int ok_after[3];
    uint32_t us[3];
    uint64_t exec_save;
    int state_eq, counter_eq;
    if (!p->call_ready || !p->guard_ok || b04_d2v3_hard_fail) return;
    va = b04_read32(h->A + 0x14u);
    if (!b04_blit_span(va, (uint32_t)B04_D2V3_CANVAS_BYTES, &base) || base == NULL)
        return;
    for (d = 0u; d < p->dst_n; ++d) {
        uint64_t dh = (uint64_t)(uintptr_t)p->dst[d].host;
        uint64_t bh = (uint64_t)(uintptr_t)base;
        if (dh < bh || dh + p->dst[d].len > bh + B04_D2V3_CANVAS_BYTES ||
            p->dst[d].va < va ||
            p->dst[d].va + p->dst[d].len > va + B04_D2V3_CANVAS_BYTES) {
            char line[256];
            snprintf(line, sizeof(line),
                     "D2V3_VERIFY_SKIP frame=%u reason=dst_outside_canvas dst_va=%08x len=%u",
                     p->frame, p->dst[d].va, p->dst[d].len);
            b04_d2v3_evidence(line);
            return;
        }
    }
    if (!b04_d2v3_vbuf_alloc()) return;
    memcpy(b04_d2v3_vbuf[0], base, (size_t)B04_D2V3_CANVAS_BYTES);
    cpu_saved = g_b04_cpu;
    memcpy(var_saved, b04_b52_var[kind], sizeof(var_saved));
    rows_saved = b04_b52_rows[kind];
    wb_saved = b04_b52_wbytes[kind];
    exec_save = b04_d2v3_cur_exec_ticks;
    for (i = 0u; i < 3u; ++i) {
        uint64_t t0;
        memcpy(base, b04_d2v3_vbuf[0], (size_t)B04_D2V3_CANVAS_BYTES);
        g_b04_cpu = cpu_saved;
        memcpy(b04_b52_var[kind], var_saved, sizeof(var_saved));
        b04_b52_rows[kind] = rows_saved;
        b04_b52_wbytes[kind] = wb_saved;
        b04_d2v3_force_kernel = (i == 0u) ? B04_D2V3_K_ORIG :
                                (i == 1u) ? B04_D2V3_K_NAIVE : B04_D2V3_K_SEG;
        b04_d2v3_cur_exec_ticks = 0u;
        t0 = b04_d2v3_ticks();
        ok_after[i] = b04_b52_walk(B04_B52_D2, h, 1, lo, hi);
        us[i] = b04_d2v3_us(b04_d2v3_ticks() - t0);
        memcpy(b04_d2v3_vbuf[i + 1u], base, (size_t)B04_D2V3_CANVAS_BYTES);
        cpu_after[i] = g_b04_cpu;
        memcpy(var_after[i], b04_b52_var[kind], sizeof(var_after[i]));
        rows_after[i] = b04_b52_rows[kind];
        wb_after[i] = b04_b52_wbytes[kind];
    }
    b04_d2v3_force_kernel = -1;
    b04_d2v3_cur_exec_ticks = exec_save;
    /* restore the real destination and the entry state; the normal exec path
     * below will run orig for real and publish the single true result. */
    memcpy(base, b04_d2v3_vbuf[0], (size_t)B04_D2V3_CANVAS_BYTES);
    g_b04_cpu = cpu_saved;
    memcpy(b04_b52_var[kind], var_saved, sizeof(var_saved));
    b04_b52_rows[kind] = rows_saved;
    b04_b52_wbytes[kind] = wb_saved;
    b04_d2v3_stat.verify_calls++;
    b04_d2v3_stat.verify_compare_bytes += (uint64_t)B04_D2V3_CANVAS_BYTES;
    for (i = 0u; i < (uint32_t)B04_D2V3_CANVAS_BYTES; ++i) {
        const uint8_t *o = b04_d2v3_vbuf[1];
        const uint8_t *nv = b04_d2v3_vbuf[2];
        const uint8_t *sg = b04_d2v3_vbuf[3];
        int d_on = (o[i] != nv[i]);
        int d_os = (o[i] != sg[i]);
        int d_ns = (nv[i] != sg[i]);
        if (d_on || d_os || d_ns) {
            if (first == 0u && (d_on || d_os)) first = i;
            bad_on += (uint32_t)d_on;
            bad_os += (uint32_t)d_os;
            bad_ns += (uint32_t)d_ns;
        }
    }
    state_eq = (memcmp(&cpu_after[0], &cpu_after[1], sizeof(B04CpuState)) == 0 &&
                memcmp(&cpu_after[0], &cpu_after[2], sizeof(B04CpuState)) == 0);
    counter_eq = (memcmp(var_after[0], var_after[1], sizeof(var_after[0])) == 0 &&
                  memcmp(var_after[0], var_after[2], sizeof(var_after[0])) == 0 &&
                  rows_after[0] == rows_after[1] && rows_after[0] == rows_after[2] &&
                  wb_after[0] == wb_after[1] && wb_after[0] == wb_after[2] &&
                  ok_after[0] == ok_after[1] && ok_after[0] == ok_after[2]);
    if (!state_eq) b04_d2v3_stat.verify_state_diffs++;
    if (!counter_eq) b04_d2v3_stat.verify_counter_diffs++;
    if (bad_on || bad_os || bad_ns || !state_eq || !counter_eq) {
        b04_d2v3_stat.verify_diffs++;
        b04_d2v3_stat.verify_bad_bytes += (uint64_t)(bad_on + bad_os + bad_ns);
        b04_d2v3_hard_fail = 1;
        {
            char line[420];
            snprintf(line, sizeof(line),
                     "D2V3_MISMATCH frame=%u first_off=%u x=%u y=%u diff_on=%u "
                     "diff_os=%u diff_ns=%u state_eq=%d counter_eq=%d "
                     "ret=%d/%d/%d orig_us=%u naive_us=%u seg_us=%u",
                     p->frame, first, (first >> 2u) & 1023u, first >> 12u,
                     bad_on, bad_os, bad_ns, state_eq, counter_eq,
                     ok_after[0], ok_after[1], ok_after[2],
                     us[0], us[1], us[2]);
            b04_d2v3_evidence(line);
        }
    }
    {
        char line[420];
        snprintf(line, sizeof(line),
                 "D2V3_VERIFY frame=%u rows=%u px=%llu segs=%llu q=%u..%u "
                 "prep_us=%u orig_us=%u naive_us=%u seg_us=%u "
                 "diff_on=%u diff_os=%u diff_ns=%u state_eq=%d counter_eq=%d "
                 "ret=%d/%d/%d ok=%d",
                 p->frame, p->v3_n,
                 (unsigned long long)p->npix_total,
                 (unsigned long long)p->segments_total,
                 p->qmin, p->qmax, b04_d2v3_us(p->prep_ticks),
                 us[0], us[1], us[2], bad_on, bad_os, bad_ns,
                 state_eq, counter_eq,
                 ok_after[0], ok_after[1], ok_after[2],
                 (bad_on == 0u && bad_os == 0u && bad_ns == 0u && state_eq &&
                  counter_eq && ok_after[0] == 1 && ok_after[1] == 1 &&
                  ok_after[2] == 1) ? 1 : 0);
        b04_d2v3_evidence(line);
    }
    if (b04_d2v3_logpend.pending) {
        b04_d2v3_logpend.verify_ran = 1u;
        b04_d2v3_logpend.verify_diffs = b04_d2v3_stat.verify_diffs ? 1u : 0u;
        b04_d2v3_logpend.verify_state_diffs = (uint32_t)(state_eq ? 0 : 1);
        b04_d2v3_logpend.verify_counter_diffs = (uint32_t)(counter_eq ? 0 : 1);
        b04_d2v3_logpend.verify_bad_bytes = bad_on + bad_os + bad_ns;
        b04_d2v3_logpend.verify_us[0] = us[0];
        b04_d2v3_logpend.verify_us[1] = us[1];
        b04_d2v3_logpend.verify_us[2] = us[2];
    }
}

/* ---- per-call lifecycle hooks --------------------------------------- */
static void b04_d2v3_call_begin(void)
{
    b04_d2v3_plan_begin(NULL);
    b04_d2v3_cur_exec_ticks = 0u;
    memset(&b04_d2v3_logpend, 0, sizeof(b04_d2v3_logpend));
    b04_d2v3_cap_abort();
    ++b04_d2v3_call_seq;
}

static void b04_d2v3_summary_line(const char *tag)
{
    char line[1200];
    snprintf(line, sizeof(line),
        "D2V3_SUMMARY tag=%s mode=%s calls=%llu rows=%llu px=%llu segs=%llu "
        "k_orig=%llu k_naive=%llu k_seg=%llu fallback=%llu "
        "rej_geom=%llu rej_phase_wrap=%llu rej_table_range=%llu "
        "rej_table_span=%llu rej_null_page=%llu rej_src_wrap=%llu "
        "rej_src_span=%llu rej_alias_table=%llu rej_alias_src=%llu "
        "rej_bookkeeping=%llu rej_stride=%llu rej_mismatch=%llu "
        "verify_calls=%llu verify_bytes=%llu verify_diffs=%llu verify_bad_bytes=%llu "
        "verify_state_diffs=%llu verify_counter_diffs=%llu "
        "auto_naive=%llu auto_seg=%llu prep_ms=%llu exec_ms=%llu cap=%llu failed=%d",
        tag ? tag : "final",
        b04_d2v3_mode_name[(b04_d2v3_mode >= 0 && b04_d2v3_mode < 5) ? b04_d2v3_mode : 0],
        (unsigned long long)b04_d2v3_stat.calls,
        (unsigned long long)b04_d2v3_stat.rows,
        (unsigned long long)b04_d2v3_stat.pixels,
        (unsigned long long)b04_d2v3_stat.segments,
        (unsigned long long)b04_d2v3_stat.k_used[B04_D2V3_K_ORIG],
        (unsigned long long)b04_d2v3_stat.k_used[B04_D2V3_K_NAIVE],
        (unsigned long long)b04_d2v3_stat.k_used[B04_D2V3_K_SEG],
        (unsigned long long)b04_d2v3_stat.fallback,
        (unsigned long long)b04_d2v3_stat.rej[B04_D2V3_R_GEOMETRY],
        (unsigned long long)b04_d2v3_stat.rej[B04_D2V3_R_PHASE_WRAP],
        (unsigned long long)b04_d2v3_stat.rej[B04_D2V3_R_TABLE_RANGE],
        (unsigned long long)b04_d2v3_stat.rej[B04_D2V3_R_TABLE_SPAN],
        (unsigned long long)b04_d2v3_stat.rej[B04_D2V3_R_NULL_PAGE],
        (unsigned long long)b04_d2v3_stat.rej[B04_D2V3_R_SRC_WRAP],
        (unsigned long long)b04_d2v3_stat.rej[B04_D2V3_R_SRC_SPAN],
        (unsigned long long)b04_d2v3_stat.rej[B04_D2V3_R_ALIAS_TABLE],
        (unsigned long long)b04_d2v3_stat.rej[B04_D2V3_R_ALIAS_SRC],
        (unsigned long long)b04_d2v3_stat.rej[B04_D2V3_R_BOOKKEEPING],
        (unsigned long long)b04_d2v3_stat.rej[B04_D2V3_R_STRIDE],
        (unsigned long long)b04_d2v3_stat.rej[B04_D2V3_R_MISMATCH],
        (unsigned long long)b04_d2v3_stat.verify_calls,
        (unsigned long long)b04_d2v3_stat.verify_compare_bytes,
        (unsigned long long)b04_d2v3_stat.verify_diffs,
        (unsigned long long)b04_d2v3_stat.verify_bad_bytes,
        (unsigned long long)b04_d2v3_stat.verify_state_diffs,
        (unsigned long long)b04_d2v3_stat.verify_counter_diffs,
        (unsigned long long)b04_d2v3_stat.auto_naive,
        (unsigned long long)b04_d2v3_stat.auto_seg,
        (unsigned long long)(b04_d2v3_stat.prep_ticks * 1000ull / b04_d2v3_freq()),
        (unsigned long long)(b04_d2v3_stat.exec_ticks * 1000ull / b04_d2v3_freq()),
        (unsigned long long)b04_d2v3_stat.cap_written,
        b04_d2v3_hard_fail);
    b04_d2v3_evidence(line);
}

static void b04_d2v3_call_end(void)
{
    if (b04_d2v3_cap.active) b04_d2v3_capture_end();
    if (!b04_d2v3_logpend.pending) return;
    b04_d2v3_logpend.exec_ticks = b04_d2v3_cur_exec_ticks;
    if (b04_d2v3_mode != B04_D2V3_MODE_OFF) {
        char line[640];
        b04_d2v3_stat.exec_ticks += b04_d2v3_cur_exec_ticks;
        snprintf(line, sizeof(line),
            "D2V3_CALL frame=%u mode=%s chosen=%s guard=%u rej=%s rows=%u "
            "px=%llu segs=%llu q=%u..%u prep_us=%u exec_us=%u "
            "verify=%u vdiff=%u vstate=%u vcnt=%u orig_us=%u naive_us=%u seg_us=%u",
            b04_d2v3_logpend.frame,
            b04_d2v3_mode_name[b04_d2v3_logpend.mode < 5 ? b04_d2v3_logpend.mode : 0],
            b04_d2v3_logpend.chosen == B04_D2V3_K_NAIVE ? "naive" :
            (b04_d2v3_logpend.chosen == B04_D2V3_K_SEG ? "seg" : "orig"),
            b04_d2v3_logpend.guard_ok,
            b04_d2v3_reason_name[b04_d2v3_logpend.reject < B04_D2V3_R_COUNT ?
                                 b04_d2v3_logpend.reject : B04_D2V3_R_NONE],
            b04_d2v3_logpend.rows,
            (unsigned long long)b04_d2v3_logpend.pixels,
            (unsigned long long)b04_d2v3_logpend.segments,
            b04_d2v3_logpend.qmin, b04_d2v3_logpend.qmax,
            b04_d2v3_us(b04_d2v3_logpend.prep_ticks),
            b04_d2v3_us(b04_d2v3_logpend.exec_ticks),
            b04_d2v3_logpend.verify_ran,
            b04_d2v3_logpend.verify_diffs,
            b04_d2v3_logpend.verify_state_diffs,
            b04_d2v3_logpend.verify_counter_diffs,
            b04_d2v3_logpend.verify_us[0],
            b04_d2v3_logpend.verify_us[1],
            b04_d2v3_logpend.verify_us[2]);
        b04_d2v3_evidence(line);
        b04_d2v3_summary_line("call");
    }
    b04_d2v3_logpend.pending = 0;
}

void b04_d2v3_report(void)
{
    if (b04_d2v3_mode != B04_D2V3_MODE_OFF) {
        b04_d2v3_summary_line("final");
    }
    b04_d2v3_cap_abort();
}

/* ---- standalone Win64 verification / micro-benchmark harness ------- */
#ifndef __SWITCH__

static FILE *b04_d2v3_hlog_file;
static int b04_d2v3_hfails;
static int b04_d2v3_hcases;
static int b04_d2v3_hiter = 7;

static void b04_d2v3_hlog(const char *line)
{
    if (line == NULL) return;
    fprintf(stderr, "%s\n", line);
    fflush(stderr);
    if (b04_d2v3_hlog_file != NULL) {
        fprintf(b04_d2v3_hlog_file, "%s\n", line);
        fflush(b04_d2v3_hlog_file);
    }
}

/* ---- synthetic / replay guest heap ---- */
typedef struct {
    HeapHandle *h;
    uint32_t token;
} B04D2V3HHeap;
static B04D2V3HHeap b04_d2v3_hheap;

static int b04_d2v3_hheap_init(void)
{
    heap_reset_all();
    b04_d2v3_hheap.h = register_process_heap();
    if (b04_d2v3_hheap.h == NULL) return 0;
    b04_d2v3_hheap.token = b04_d2v3_hheap.h->token;
    return 1;
}

static uint32_t b04_d2v3_halloc(uint32_t size, uint8_t **host)
{
    GuestHeapAlloc *a = NULL;
    uint32_t va = 0u;
    HeapOpStatus st;
    if (host != NULL) *host = NULL;
    if (size == 0u) size = 0x10u;
    st = heap_alloc_op(b04_d2v3_hheap.token, HEAP_ZERO_MEMORY, size, &a, &va);
    if (st != HEAP_OP_OK || a == NULL || va == 0u) return 0u;
    if (host != NULL) *host = b04_mem8_ptr(va);
    return va;
}

/* ---- synthetic full-walk cases ---- */
#define D2V3_SYN_PAGES 6u
#define D2V3_SYN_PAGE_BYTES 0x4000u
#define D2V3_SYN_T_BYTES 0x10000u
#define D2V3_SYN_TBL_ENTRIES 512u

static uint32_t syn_canvas_va;
static uint8_t *syn_canvas_host;
static uint32_t syn_T_va;
static uint8_t *syn_T_host;
static uint32_t syn_tbl_va;
static uint8_t *syn_tbl_host;
static uint32_t syn_page_va[D2V3_SYN_PAGES];
static uint8_t *syn_page_host[D2V3_SYN_PAGES];
static uint8_t *syn_before;
static uint8_t *syn_res[3];
static uint32_t syn_rng = 0x1234567u;

static uint32_t syn_rand(void)
{
    uint32_t x = syn_rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    syn_rng = x;
    return x;
}

static void syn_init_blocks(void)
{
    uint32_t i, p;
    syn_canvas_va = b04_d2v3_halloc(B04_D2V3_CANVAS_BYTES, &syn_canvas_host);
    syn_T_va = b04_d2v3_halloc(D2V3_SYN_T_BYTES, &syn_T_host);
    syn_tbl_va = b04_d2v3_halloc(D2V3_SYN_TBL_ENTRIES * 4u, &syn_tbl_host);
    for (p = 0u; p < D2V3_SYN_PAGES; ++p) {
        syn_page_va[p] = b04_d2v3_halloc(D2V3_SYN_PAGE_BYTES, &syn_page_host[p]);
    }
    syn_before = (uint8_t *)malloc((size_t)B04_D2V3_CANVAS_BYTES);
    for (i = 0u; i < 3u; ++i)
        syn_res[i] = (uint8_t *)malloc((size_t)B04_D2V3_CANVAS_BYTES);
}

static void syn_fill_random(void)
{
    uint32_t i, p;
    for (i = 0u; i < (uint32_t)(B04_D2V3_CANVAS_BYTES / 4u); ++i)
        ((uint32_t *)(void *)syn_canvas_host)[i] = syn_rand();
    for (p = 0u; p < D2V3_SYN_PAGES; ++p) {
        for (i = 0u; i < (uint32_t)(D2V3_SYN_PAGE_BYTES / 4u); ++i)
            ((uint32_t *)(void *)syn_page_host[p])[i] = syn_rand();
    }
    memset(syn_T_host, 0, (size_t)D2V3_SYN_T_BYTES);
    memset(syn_tbl_host, 0, (size_t)D2V3_SYN_TBL_ENTRIES * 4u);
}

static void syn_map_table(uint32_t first, uint32_t count, uint32_t page0)
{
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        uint32_t qi = first + i;
        if (qi >= D2V3_SYN_TBL_ENTRIES) break;
        ((uint32_t *)(void *)syn_tbl_host)[qi] =
            syn_page_va[(page0 + i) % D2V3_SYN_PAGES];
    }
}

static void syn_head(B04BlitHead *h, uint32_t flags, uint32_t F,
                     int32_t maxh, uint32_t rowE, int32_t cx0, uint32_t xend,
                     int use_descB)
{
    memset(h, 0, sizeof(*h));
    h->flags = flags;
    h->F = F;
    h->tbl = syn_tbl_va;
    h->T = syn_T_va;
    h->Pb = h->T + 0x36F4u;
    h->Qb = h->T + 0x3FF4u;
    h->Rb = h->T + 0x48F4u;
    h->Sb = h->T + 0x51F4u;
    h->descBbase = use_descB ? (syn_T_va + 0x8000u) : 0u;
    h->rowbase = syn_canvas_va + ((uint32_t)maxh << 12);
    h->cx0 = cx0;
    h->xend = xend;
    h->maxh = maxh;
    h->rowE = rowE;
}

static void syn_set_row(B04BlitHead *h, uint32_t i, int32_t w0, int32_t w1,
                        uint32_t dirty, uint32_t P, uint32_t Q,
                        uint32_t R, uint32_t S)
{
    uint32_t da = 0xF4u + i * 20u;
    uint16_t u0 = (uint16_t)(w0 & 0xFFFF);
    uint16_t u1 = (uint16_t)(w1 & 0xFFFF);
    *(uint16_t *)(void *)(syn_T_host + da) = u0;
    *(uint16_t *)(void *)(syn_T_host + da + 2u) = u1;
    *(uint32_t *)(void *)(syn_T_host + 0x2DF4u + i * 4u) = dirty;
    *(uint32_t *)(void *)(syn_T_host + 0x36F4u + i * 4u) = P;
    *(uint32_t *)(void *)(syn_T_host + 0x3FF4u + i * 4u) = Q;
    *(uint32_t *)(void *)(syn_T_host + 0x48F4u + i * 4u) = R;
    *(uint32_t *)(void *)(syn_T_host + 0x51F4u + i * 4u) = S;
}

static void syn_set_descB(B04BlitHead *h, uint32_t i, int32_t a0, int32_t a1)
{
    uint32_t db = 0x8000u + i * 20u;
    *(uint16_t *)(void *)(syn_T_host + db) = (uint16_t)(a0 & 0xFFFF);
    *(uint16_t *)(void *)(syn_T_host + db + 2u) = (uint16_t)(a1 & 0xFFFF);
}

static void syn_reset_plan_state(int mode)
{
    b04_d2v3_capture_on = 0;
    b04_d2v3_hard_fail = 0;
    b04_d2v3_force_kernel = -1;
    b04_d2v3_mode = mode;
    b04_d2v3_call_begin();
}

static int d2v3_syn_accept(const char *name, B04BlitHead *h, int require_refined,
                           uint32_t expect_rows, uint32_t check_untouched_row)
{
    uint32_t lo = 0u, hi = 0u;
    unsigned long var_before[B04_B52_V_COUNT];
    unsigned long long wb_before;
    unsigned long rows_before;
    B04CpuState cpu_before;
    B04CpuState cpu_after[3];
    unsigned long var_after[3][B04_B52_V_COUNT];
    unsigned long rows_after[3];
    unsigned long long wb_after[3];
    int ok_after[3];
    uint32_t us[3];
    uint32_t diff_on = 0u, diff_os = 0u, diff_ns = 0u, first = 0u, i;
    int k, state_eq, counter_eq, ok = 1;
    uint64_t exec_save = b04_d2v3_cur_exec_ticks;
    char line[900];

    memcpy(syn_before, syn_canvas_host, (size_t)B04_D2V3_CANVAS_BYTES);
    syn_reset_plan_state(B04_D2V3_MODE_AUTO);
    b04_d2v3_plan_begin(h);
    if (!b04_b52_walk(B04_B52_D2, h, 0, &lo, &hi)) {
        snprintf(line, sizeof(line), "D2V3_SYNTH name=%s ok=0 why=dry_walk_failed", name);
        b04_d2v3_hlog(line);
        return 0;
    }
    if (!b04_d2v3_plan.guard_ok) {
        snprintf(line, sizeof(line),
                 "D2V3_SYNTH name=%s ok=0 why=guard_rejected rej=%s refined=%d",
                 name, b04_d2v3_reason_name[b04_d2v3_plan.reject_reason <
                     B04_D2V3_R_COUNT ? b04_d2v3_plan.reject_reason : 0],
                 b04_d2v3_plan.refined);
        b04_d2v3_hlog(line);
        return 0;
    }
    if (require_refined && !b04_d2v3_plan.refined) ok = 0;
    if (expect_rows != 0u && b04_d2v3_plan.v3_n != expect_rows) ok = 0;
    cpu_before = g_b04_cpu;
    memcpy(var_before, b04_b52_var[B04_B52_D2], sizeof(var_before));
    rows_before = b04_b52_rows[B04_B52_D2];
    wb_before = b04_b52_wbytes[B04_B52_D2];
    for (k = 0; k < 3; ++k) {
        uint64_t t0;
        memcpy(syn_canvas_host, syn_before, (size_t)B04_D2V3_CANVAS_BYTES);
        g_b04_cpu = cpu_before;
        memcpy(b04_b52_var[B04_B52_D2], var_before, sizeof(var_before));
        b04_b52_rows[B04_B52_D2] = rows_before;
        b04_b52_wbytes[B04_B52_D2] = wb_before;
        b04_d2v3_force_kernel = (k == 0) ? B04_D2V3_K_ORIG :
                                (k == 1) ? B04_D2V3_K_NAIVE : B04_D2V3_K_SEG;
        b04_d2v3_cur_exec_ticks = 0u;
        t0 = b04_d2v3_ticks();
        ok_after[k] = b04_b52_walk(B04_B52_D2, h, 1, &lo, &hi);
        us[k] = b04_d2v3_us(b04_d2v3_ticks() - t0);
        memcpy(syn_res[k], syn_canvas_host, (size_t)B04_D2V3_CANVAS_BYTES);
        cpu_after[k] = g_b04_cpu;
        memcpy(var_after[k], b04_b52_var[B04_B52_D2], sizeof(var_after[k]));
        rows_after[k] = b04_b52_rows[B04_B52_D2];
        wb_after[k] = b04_b52_wbytes[B04_B52_D2];
    }
    b04_d2v3_force_kernel = -1;
    b04_d2v3_cur_exec_ticks = exec_save;
    for (i = 0u; i < (uint32_t)B04_D2V3_CANVAS_BYTES; ++i) {
        int d_on = (syn_res[0][i] != syn_res[1][i]);
        int d_os = (syn_res[0][i] != syn_res[2][i]);
        int d_ns = (syn_res[1][i] != syn_res[2][i]);
        if (d_on || d_os || d_ns) {
            if (first == 0u && (d_on || d_os)) first = i;
            diff_on += (uint32_t)d_on;
            diff_os += (uint32_t)d_os;
            diff_ns += (uint32_t)d_ns;
        }
    }
    state_eq = (memcmp(&cpu_after[0], &cpu_after[1], sizeof(B04CpuState)) == 0 &&
                memcmp(&cpu_after[0], &cpu_after[2], sizeof(B04CpuState)) == 0);
    counter_eq = (memcmp(var_after[0], var_after[1], sizeof(var_after[0])) == 0 &&
                  memcmp(var_after[0], var_after[2], sizeof(var_after[0])) == 0 &&
                  rows_after[0] == rows_after[1] && rows_after[0] == rows_after[2] &&
                  wb_after[0] == wb_after[1] && wb_after[0] == wb_after[2] &&
                  ok_after[0] == ok_after[1] && ok_after[0] == ok_after[2]);
    if (diff_on || diff_os || diff_ns || !state_eq || !counter_eq ||
        ok_after[0] != 1 || ok_after[1] != 1 || ok_after[2] != 1) ok = 0;
    if (check_untouched_row != 0xFFFFFFFFu) {
        uint32_t off = check_untouched_row * 0x1000u;
        if (memcmp(syn_res[0] + off, syn_before + off, 0x1000u) != 0) ok = 0;
    }
    snprintf(line, sizeof(line),
             "D2V3_SYNTH name=%s ok=%d rows=%u px=%llu segs=%llu q=%u..%u "
             "refined=%d auto=%s prep_us=%u orig_us=%u naive_us=%u seg_us=%u "
             "diff_on=%u diff_os=%u diff_ns=%u state_eq=%d counter_eq=%d "
             "ret=%d/%d/%d",
             name, ok, b04_d2v3_plan.v3_n,
             (unsigned long long)b04_d2v3_plan.npix_total,
             (unsigned long long)b04_d2v3_plan.segments_total,
             b04_d2v3_plan.qmin, b04_d2v3_plan.qmax,
             b04_d2v3_plan.refined,
             b04_d2v3_plan.chosen == B04_D2V3_K_SEG ? "seg" : "naive",
             b04_d2v3_us(b04_d2v3_plan.prep_ticks), us[0], us[1], us[2],
             diff_on, diff_os, diff_ns, state_eq, counter_eq,
             ok_after[0], ok_after[1], ok_after[2]);
    b04_d2v3_hlog(line);
    b04_d2v3_hcases++;
    if (!ok) b04_d2v3_hfails++;
    return ok;
}

static int d2v3_syn_reject(const char *name, B04BlitHead *h,
                           unsigned expect_reason, uint32_t expect_rows)
{
    uint32_t lo = 0u, hi = 0u;
    uint64_t rej_before = b04_d2v3_stat.rej[expect_reason];
    int ok = 1, unchanged;
    char line[600];
    memcpy(syn_before, syn_canvas_host, (size_t)B04_D2V3_CANVAS_BYTES);
    syn_reset_plan_state(B04_D2V3_MODE_NAIVE);
    b04_d2v3_plan_begin(h);
    if (!b04_b52_walk(B04_B52_D2, h, 0, &lo, &hi)) ok = 0;
    unchanged = (memcmp(syn_canvas_host, syn_before,
                        (size_t)B04_D2V3_CANVAS_BYTES) == 0);
    if (b04_d2v3_plan.guard_ok) ok = 0;
    if (b04_d2v3_plan.reject_reason != expect_reason) ok = 0;
    if (expect_rows != 0u && b04_d2v3_plan.v3_n != expect_rows) ok = 0;
    if (b04_d2v3_plan.chosen != B04_D2V3_K_ORIG) ok = 0;
    if (expect_reason < B04_D2V3_R_COUNT &&
        b04_d2v3_stat.rej[expect_reason] != rej_before + 1u) ok = 0;
    if (!unchanged) ok = 0;
    snprintf(line, sizeof(line),
             "D2V3_SYNTH name=%s ok=%d kind=reject expect=%s got=%s rows=%u "
             "px=%llu canvas_unchanged=%d rej_count=%llu",
             name, ok, b04_d2v3_reason_name[expect_reason],
             b04_d2v3_reason_name[b04_d2v3_plan.reject_reason <
                                  B04_D2V3_R_COUNT ?
                                  b04_d2v3_plan.reject_reason : 0],
             b04_d2v3_plan.v3_n,
             (unsigned long long)b04_d2v3_plan.npix_total, unchanged,
             (unsigned long long)b04_d2v3_stat.rej[expect_reason]);
    b04_d2v3_hlog(line);
    b04_d2v3_hcases++;
    if (!ok) b04_d2v3_hfails++;
    return ok;
}

static int d2v3_synthetic_suite(void)
{
    B04BlitHead h;
    uint32_t i, t;

    syn_init_blocks();
    if (syn_canvas_va == 0u || syn_T_va == 0u || syn_tbl_va == 0u ||
        syn_page_va[0] == 0u || syn_before == NULL || syn_res[0] == NULL) {
        b04_d2v3_hlog("D2V3_SYNTH setup failed: guest heap allocation error");
        return 1;
    }

    /* 1. cross-page table entries mid-row */
    syn_fill_random();
    syn_map_table(0u, 128u, 0u);
    syn_head(&h, 0x101u, 127u, 0, 6u, 0, 4096u, 0);
    for (i = 0u; i < 6u; ++i)
        syn_set_row(&h, i, (int32_t)(10 + i * 17), (int32_t)(10 + i * 17 + 97),
                    1u, ((i * 7u) << 16) + 0x1234u, 0x00008000u + i * 0x800u,
                    0x8000u, 0x4000u);
    d2v3_syn_accept("xpage_basic", &h, 0, 6u, 0xFFFFFFFFu);

    /* 2. partial head/tail source pages */
    syn_fill_random();
    syn_map_table(0u, 64u, 0u);
    syn_head(&h, 0x101u, 105u, 0, 4u, 0, 4096u, 0);
    for (i = 0u; i < 4u; ++i)
        syn_set_row(&h, i, (int32_t)(3u + i * 5u), (int32_t)(3u + i * 5u + 35u),
                    1u, 0x00010000u + i * 0x2000u, 0x8000u,
                    0x7000u, 0x8000u);
    syn_set_row(&h, 3u, 3, 3 + 65, 1u, 0x00010000u, 0x8000u, 0x7000u, 0x8000u);
    d2v3_syn_accept("partial_head_tail", &h, 0, 4u, 0xFFFFFFFFu);

    /* 3. odd tail pixels 1,3,5,7,9,13,17,21 px */
    syn_fill_random();
    syn_map_table(0u, 64u, 0u);
    syn_head(&h, 0x101u, 63u, 0, 8u, 0, 4096u, 0);
    {
        static const int widths[8] = {1, 3, 5, 7, 9, 13, 17, 21};
        for (i = 0u; i < 8u; ++i) {
            uint32_t x = (i * 37u) & 1023u;
            if (x + (uint32_t)widths[i] > 1024u) x = 0u;
            syn_set_row(&h, i, (int32_t)x, (int32_t)(x + (uint32_t)widths[i]),
                        1u, 0x00022000u + i * 0x1333u,
                        0x00010000u + i * 0x2000u, 0x9000u, 0x6000u);
        }
    }
    d2v3_syn_accept("odd_tail_1_3_5_7", &h, 0, 8u, 0xFFFFFFFFu);

    /* 4. clipping left/right (cx0/xend) + descB + top/bottom (maxh/rowE) */
    syn_fill_random();
    syn_map_table(0u, D2V3_SYN_TBL_ENTRIES, 0u);
    syn_head(&h, 0x101u, 111u, 4, 20u, 256, 2048u, 1);
    for (i = 4u; i < 20u; ++i) {
        int32_t w0 = 10, w1 = 300;
        uint32_t dirty = 1u;
        if (i == 4u) { w0 = 10; w1 = 300; }        /* left clip 64px */
        if (i == 5u) { w0 = 100; w1 = 900; }       /* right clip 512px */
        if (i == 6u) { w0 = 100; w1 = 700; }       /* outside right */
        if (i == 7u) dirty = 0u;                   /* dirty==0 skip */
        if (i == 8u) { w0 = 0x400; w1 = 500; }     /* w0>=0x400 skip */
        if (i == 9u) { w0 = 10; w1 = -1; }         /* negative w1 skip */
        syn_set_row(&h, i, w0, w1, dirty,
                    0x00030000u + i * 0x111u, 0x00010000u + i * 0x1800u,
                    0x8000u, 0x5000u);
    }
    for (i = 4u; i < 20u; ++i) syn_set_descB(&h, i, 0, 1023);
    syn_set_descB(&h, 5u, 80, 120);                /* descB narrow left/right */
    syn_set_descB(&h, 11u, 150, 400);              /* normal with descB */
    syn_set_descB(&h, 12u, 0, 0);                  /* zero width */
    syn_set_descB(&h, 13u, 300, 200);              /* a0>a1 skip */
    d2v3_syn_accept("clipping_lr_tb_descB", &h, 0, 0u, 7u);

    /* 5. fixed-point carry */
    syn_fill_random();
    syn_map_table(0u, 128u, 0u);
    syn_head(&h, 0x101u, 127u, 0, 5u, 0, 4096u, 0);
    for (i = 0u; i < 5u; ++i)
        syn_set_row(&h, i, 2, 102, 1u,
                    0x00008000u + i * 0x1111u, 0x00012345u + i * 0x2000u,
                    0x12345u, 0x0FEDCu);
    d2v3_syn_accept("fixed_carry", &h, 0, 5u, 0xFFFFFFFFu);

    /* 6. negative / descending stride */
    syn_fill_random();
    syn_map_table(0u, 64u, 0u);
    syn_head(&h, 0x101u, 127u, 0, 4u, 0, 4096u, 0);
    for (i = 0u; i < 4u; ++i)
        syn_set_row(&h, i, 5, 105, 1u,
                    (200u << 16) + i * 0x400u, (30u << 16) + 0x8000u,
                    (uint32_t)(-(int32_t)0x8000), (uint32_t)(-(int32_t)0x4000));
    d2v3_syn_accept("negative_stride", &h, 0, 4u, 0xFFFFFFFFu);

    /* 7. unaligned fractional stride + large >=1.0 qidx stride */
    syn_fill_random();
    syn_map_table(0u, 128u, 0u);
    syn_head(&h, 0x101u, 99u, 0, 3u, 0, 4096u, 0);
    syn_set_row(&h, 0u, 1, 65, 1u, 0x5555u, 0x1234u, 0x3333u, 0x7777u);
    syn_set_row(&h, 1u, 1, 65, 1u, 0x9000u, 0x2000u, 0x4444u, 0x9999u);
    syn_set_row(&h, 2u, 1, 9, 1u, 0x1000u, 0x1200u, 0x20000u, 0x18000u);
    d2v3_syn_accept("unaligned_large_stride", &h, 0, 3u, 0xFFFFFFFFu);

    /* 8. negative descA bias (fixed-point negphase) */
    syn_fill_random();
    syn_map_table(0u, 64u, 0u);
    syn_head(&h, 0x101u, 88u, 0, 2u, 0, 4096u, 0);
    syn_set_row(&h, 0u, -3, 50, 1u, 0x00010000u, 0x00018000u, 0x8000u, 0x1000u);
    syn_set_row(&h, 1u, -7, 50, 1u, 0x00014000u, 0x00020000u, 0x9000u, 0x2000u);
    d2v3_syn_accept("negphase_bias", &h, 0, 2u, 0xFFFFFFFFu);

    /* 9. tight partial mapping: conservative fails, exact refinement passes */
    syn_fill_random();
    syn_map_table(0u, 128u, 1u);
    {
        uint32_t tight_va = b04_d2v3_halloc(0x101u, NULL);
        if (tight_va != 0u) ((uint32_t *)(void *)syn_tbl_host)[0] = tight_va;
        syn_head(&h, 0x101u, 77u, 0, 1u, 0, 4096u, 0);
        syn_set_row(&h, 0u, 0, 100, 1u, 0x00000000u, 0xE000u,
                    0x10000u, 0x2000u);
        d2v3_syn_accept("tight_partial_refine", &h, 1, 1u, 0xFFFFFFFFu);
    }

    /* 10. null page pointer -> reject before write */
    syn_fill_random();
    syn_map_table(0u, 128u, 0u);
    ((uint32_t *)(void *)syn_tbl_host)[1] = 0u;
    syn_head(&h, 0x101u, 127u, 0, 2u, 0, 4096u, 0);
    for (i = 0u; i < 2u; ++i)
        syn_set_row(&h, i, 0, 64, 1u, 0x10000u, 0x8000u, 0x8000u, 0x4000u);
    d2v3_syn_reject("null_page", &h, B04_D2V3_R_NULL_PAGE, 2u);

    /* 11. source page alias into destination canvas */
    syn_fill_random();
    syn_map_table(0u, 128u, 0u);
    ((uint32_t *)(void *)syn_tbl_host)[0] = syn_canvas_va;
    syn_head(&h, 0x101u, 127u, 0, 1u, 0, 4096u, 0);
    syn_set_row(&h, 0u, 0, 33, 1u, 0x00000000u, 0x00000000u, 0x8000u, 0x4000u);
    d2v3_syn_reject("alias_src_canvas", &h, B04_D2V3_R_ALIAS_SRC, 1u);

    /* 12. page table alias into a destination row */
    syn_fill_random();
    syn_map_table(0u, 128u, 0u);
    {
        uint32_t tv = syn_canvas_va + 0x1000u;
        uint8_t *th = b04_mem8_ptr(tv);
        if (th != NULL) memcpy(th, syn_tbl_host, 128u * 4u);
        syn_head(&h, 0x101u, 127u, 0, 2u, 0, 4096u, 0);
        h.tbl = tv;
        syn_set_row(&h, 0u, 0, 32, 1u, 0x10000u, 0x8000u, 0x8000u, 0x4000u);
        syn_set_row(&h, 1u, 0, 64, 1u, 0x10000u, 0x8000u, 0x8000u, 0x4000u);
        d2v3_syn_reject("alias_table_canvas", &h, B04_D2V3_R_ALIAS_TABLE, 2u);
    }

    /* 13. fixed-point P/Q wrap -> reject before write */
    syn_fill_random();
    syn_map_table(0u, 128u, 0u);
    syn_head(&h, 0x101u, 127u, 0, 2u, 0, 4096u, 0);
    syn_set_row(&h, 0u, 0, 100, 1u, 0xFFFF0000u, 0x10000u, 0x20000u, 0x10000u);
    syn_set_row(&h, 1u, 0, 100, 1u, 0x10000u, 0xFFFF0000u, 0x10000u, 0x20000u);
    d2v3_syn_reject("phase_wrap", &h, B04_D2V3_R_PHASE_WRAP, 0u);

    /* 14. source span crosses end of mapping -> reject before write */
    syn_fill_random();
    syn_map_table(0u, 128u, 1u);
    {
        uint32_t tight_va = b04_d2v3_halloc(0x101u, NULL);
        if (tight_va != 0u) ((uint32_t *)(void *)syn_tbl_host)[0] = tight_va;
        syn_head(&h, 0x101u, 127u, 0, 1u, 0, 4096u, 0);
        syn_set_row(&h, 0u, 0, 100, 1u, 0x00000000u, 0x00000000u,
                    0x10000u, 0x0100u);
        d2v3_syn_reject("src_span_cross", &h, B04_D2V3_R_SRC_SPAN, 1u);
    }

    (void)t;
    return b04_d2v3_hfails == 0 ? 0 : 1;
}

/* ---- raw capture replay + per-case timing breakdown ---- */
static void d2v3_bench_addr_only(const B04B52Row *rows, uint32_t n,
                                 const B04D2V3Plan *p, int kernel,
                                 uint32_t *scratch, uint32_t *sink)
{
    uint32_t r, out = 0u;
    const uint32_t qmin = p->qmin;
    const uint8_t *const *tbl = p->page_host;
    for (r = 0u; r < n; ++r) {
        const B04B52Row *row = &rows[r];
        uint32_t P = row->P, Q = row->Q;
        const uint32_t R = row->R, S = row->S;
        uint32_t npix = row->groups * 2u + row->tail;
        uint32_t i;
        if (kernel == B04_D2V3_K_SEG) {
            const uint8_t *ph = NULL;
            uint32_t cur_q = 0xFFFFFFFFu;
            for (i = 0u; i < npix; ++i) {
                uint32_t qn = Q >> 16;
                if (qn != cur_q) { cur_q = qn; ph = tbl[qn - qmin]; }
                scratch[out++] = *(const uint32_t *)(const void *)
                    (ph + ((P >> 16) << 2));
                P += R; Q += S;
            }
        } else {
            for (i = 0u; i < npix; ++i) {
                const uint8_t *ph = tbl[(Q >> 16) - qmin];
                scratch[out++] = *(const uint32_t *)(const void *)
                    (ph + ((P >> 16) << 2));
                P += R; Q += S;
            }
        }
    }
    { uint32_t i; for (i = 0u; i < out; ++i) sink[0] ^= scratch[i]; }
}

static void d2v3_bench_blend_only(const B04B52Row *rows, uint32_t n,
                                  const uint32_t *scratch)
{
    uint32_t r, si = 0u;
    for (r = 0u; r < n; ++r) {
        const B04B52Row *row = &rows[r];
        uint8_t *dp = row->dst;
        uint32_t g = row->groups;
        for (; g != 0u; --g) {
            uint32_t s0 = scratch[si++];
            uint32_t s1 = scratch[si++];
            uint8_t buf[8];
            *(uint32_t *)(void *)buf = s0;
            *(uint32_t *)(void *)(buf + 4u) = s1;
#ifdef B04_BLIT_NEON
            b04_b52_pair_d2a_neon(dp, buf, row->F);
#else
            b04_b52_pair_d2a(dp, buf, row->F);
#endif
            dp += 8;
        }
        if (row->tail != 0u) {
            uint32_t s = scratch[si++];
            b04_b52_one_d2a(dp, s, row->F);
        }
    }
}

static int d2v3_replay_file(const char *path)
{
    FILE *f = NULL;
    B04D2V3CapHeader hdr;
    B04D2V3CapRow *crows = NULL;
    uint32_t *tbl_orig = NULL;
    B04D2V3CapPageRec *precs = NULL;
    uint8_t **pblobs = NULL;
    uint8_t *before = NULL, *after = NULL;
    uint32_t *new_page_va = NULL;
    uint32_t *need_len = NULL;
    B04B52Row *rows = NULL;
    uint32_t *row_dst_va = NULL;
    uint32_t *srcs = NULL;
    uint32_t *sink = NULL;
    uint8_t *canvas_host = NULL;
    uint32_t canvas_va = 0u;
    uint32_t tbl_new_va = 0u;
    uint8_t *tbl_new_host = NULL;
    B04BlitHead h;
    uint32_t i, r, k, qcount, pages_n;
    int ok = 0, loaded = 0, logged = 0;
    uint32_t diff_naive = 0u, diff_seg = 0u, diff_after = 0u, first = 0u;
    uint32_t prep_us = 0u, total_us[3] = {0u, 0u, 0u};
    uint32_t addr_us[2] = {0u, 0u}, blend_us[2] = {0u, 0u};
    uint64_t npix_total = 0u, segs_total = 0u;
    char line[1100];
    uint64_t ticks; int reps, it;

    f = fopen(path, "rb");
    if (f == NULL) return 0;
    if (fread(&hdr, sizeof(hdr), 1u, f) != 1u ||
        hdr.magic != B04_D2V3_CAP_MAGIC || hdr.version != B04_D2V3_CAP_VERSION ||
        hdr.rows_n == 0u || hdr.qcount == 0u || hdr.qcount > B04_D2V3_TBL_MAX ||
        hdr.pages_n > B04_D2V3_TBL_MAX ||
        hdr.canvas_bytes != (uint32_t)B04_D2V3_CANVAS_BYTES) {
        fclose(f);
        return 0;
    }
    qcount = hdr.qcount;
    pages_n = hdr.pages_n;
    crows = (B04D2V3CapRow *)calloc(hdr.rows_n, sizeof(B04D2V3CapRow));
    tbl_orig = (uint32_t *)calloc(qcount, 4u);
    precs = (B04D2V3CapPageRec *)calloc(pages_n ? pages_n : 1u,
                                        sizeof(B04D2V3CapPageRec));
    pblobs = (uint8_t **)calloc(pages_n ? pages_n : 1u, sizeof(uint8_t *));
    before = (uint8_t *)malloc((size_t)B04_D2V3_CANVAS_BYTES);
    after = (uint8_t *)malloc((size_t)B04_D2V3_CANVAS_BYTES);
    if (!crows || !tbl_orig || !precs || !pblobs || !before || !after) goto done;
    if (fread(crows, sizeof(B04D2V3CapRow), hdr.rows_n, f) != hdr.rows_n) goto done;
    if (fread(tbl_orig, 4u, qcount, f) != qcount) goto done;
    if (fread(precs, sizeof(B04D2V3CapPageRec), pages_n, f) != pages_n) goto done;
    for (i = 0u; i < pages_n; ++i) {
        uint32_t bytes = precs[i].pi_count * 4u;
        pblobs[i] = (uint8_t *)malloc(bytes ? bytes : 4u);
        if (!pblobs[i]) goto done;
        if (fread(pblobs[i], 1u, bytes, f) != bytes) goto done;
    }
    if (fread(before, 1u, (size_t)B04_D2V3_CANVAS_BYTES, f) !=
        (size_t)B04_D2V3_CANVAS_BYTES) goto done;
    if (fread(after, 1u, (size_t)B04_D2V3_CANVAS_BYTES, f) !=
        (size_t)B04_D2V3_CANVAS_BYTES) goto done;
    fclose(f); f = NULL;

    /* Build a fresh guest heap layout reproducing the original call. */
    if (!b04_d2v3_hheap_init()) goto done;
    canvas_va = b04_d2v3_halloc(B04_D2V3_CANVAS_BYTES, &canvas_host);
    if (canvas_va == 0u || canvas_host == NULL) goto done;
    tbl_new_va = b04_d2v3_halloc(qcount * 4u, &tbl_new_host);
    if (tbl_new_va == 0u || tbl_new_host == NULL) goto done;
    new_page_va = (uint32_t *)calloc(pages_n ? pages_n : 1u, 4u);
    need_len = (uint32_t *)calloc(pages_n ? pages_n : 1u, 4u);
    if (!new_page_va || !need_len) goto done;
    for (i = 0u; i < pages_n; ++i) {
        need_len[i] = (precs[i].pi_lo + precs[i].pi_count) * 4u;
    }
    /* conservative lengths the guard will need (row p_hi for each qidx) */
    for (r = 0u; r < hdr.rows_n; ++r) {
        const B04D2V3CapRow *cr = &crows[r];
        int64_t pend = (int64_t)cr->P + (int64_t)(int32_t)cr->R * (int64_t)(cr->npix - 1u);
        uint32_t p_hi = (uint32_t)(pend > (int64_t)cr->P ? pend : (int64_t)cr->P) >> 16;
        int64_t qs = (int64_t)(int32_t)cr->S;
        if (qs <= -65536 || qs >= 65536) {
            for (i = 0u; i < cr->npix; ++i) {
                int64_t Pv = (int64_t)cr->P + (int64_t)(int32_t)cr->R * (int64_t)i;
                int64_t Qv = (int64_t)cr->Q + qs * (int64_t)i;
                uint32_t qi = (uint32_t)Qv >> 16;
                uint32_t pi = (uint32_t)Pv >> 16;
                uint32_t page, pj;
                if (qi < hdr.qmin || qi > hdr.qmax) continue;
                page = tbl_orig[qi - hdr.qmin];
                for (pj = 0u; pj < pages_n; ++pj)
                    if (precs[pj].page_va == page) {
                        uint32_t need = (pi + 1u) * 4u;
                        if (need > need_len[pj]) need_len[pj] = need;
                        break;
                    }
            }
        } else if (cr->Q != 0u || qs != 0) {
            int64_t qend = (int64_t)cr->Q + qs * (int64_t)(cr->npix - 1u);
            uint32_t qlo = (uint32_t)(qend < (int64_t)cr->Q ? qend : (int64_t)cr->Q) >> 16;
            uint32_t qhi = (uint32_t)(qend > (int64_t)cr->Q ? qend : (int64_t)cr->Q) >> 16;
            uint32_t qi;
            for (qi = qlo; qi <= qhi; ++qi) {
                uint32_t page, pj;
                if (qi < hdr.qmin || qi > hdr.qmax) continue;
                page = tbl_orig[qi - hdr.qmin];
                for (pj = 0u; pj < pages_n; ++pj)
                    if (precs[pj].page_va == page) {
                        uint32_t need = (p_hi + 1u) * 4u;
                        if (need > need_len[pj]) need_len[pj] = need;
                        break;
                    }
                if (qi == 0xFFFFFFFFu) break;
            }
        }
    }
    for (i = 0u; i < pages_n; ++i) {
        uint8_t *phost = NULL;
        if (need_len[i] < precs[i].pi_lo * 4u + precs[i].pi_count * 4u)
            need_len[i] = precs[i].pi_lo * 4u + precs[i].pi_count * 4u;
        new_page_va[i] = b04_d2v3_halloc(need_len[i], &phost);
        if (new_page_va[i] == 0u || phost == NULL) goto done;
        memcpy(phost + (size_t)precs[i].pi_lo * 4u, pblobs[i],
               (size_t)precs[i].pi_count * 4u);
    }
    memcpy(tbl_new_host, tbl_orig, (size_t)qcount * 4u);
    for (i = 0u; i < qcount; ++i) {
        uint32_t page = ((uint32_t *)(void *)tbl_new_host)[i];
        for (r = 0u; r < pages_n; ++r) {
            if (precs[r].page_va == page) {
                ((uint32_t *)(void *)tbl_new_host)[i] = new_page_va[r];
                break;
            }
        }
    }

    rows = (B04B52Row *)calloc(hdr.rows_n, sizeof(B04B52Row));
    row_dst_va = (uint32_t *)calloc(hdr.rows_n, 4u);
    if (!rows || !row_dst_va) goto done;
    npix_total = 0u;
    for (r = 0u; r < hdr.rows_n; ++r) {
        const B04D2V3CapRow *cr = &crows[r];
        B04B52Row *rw = &rows[r];
        memset(rw, 0, sizeof(*rw));
        rw->kind = B04_B52_D2;
        rw->variant = B04_B52_V_ALPHA;
        rw->groups = cr->npix >> 1;
        rw->tail = cr->npix & 1u;
        rw->P = cr->P; rw->Q = cr->Q; rw->R = cr->R; rw->S = cr->S;
        rw->F = hdr.F;
        rw->tbl = tbl_new_va;
        rw->dst = canvas_host + cr->dst_off;
        row_dst_va[r] = canvas_va + cr->dst_off;
        npix_total += cr->npix;
    }
    memset(&h, 0, sizeof(h));
    h.tbl = tbl_new_va;
    h.flags = hdr.flags;
    h.F = hdr.F;
    loaded = 1;
    ok = 1;

    /* one validation pass: orig/naive/seg vs each other and captured after */
    {
        uint8_t *out[3];
        uint32_t kk;
        for (kk = 0u; kk < 3u; ++kk)
            out[kk] = (uint8_t *)malloc((size_t)B04_D2V3_CANVAS_BYTES);
        if (!out[0] || !out[1] || !out[2]) goto done;
        for (kk = 0u; kk < 3u; ++kk) {
            memcpy(canvas_host, before, (size_t)B04_D2V3_CANVAS_BYTES);
            b04_d2v3_capture_on = 0; b04_d2v3_hard_fail = 0;
            b04_d2v3_force_kernel = -1;
            b04_d2v3_mode = B04_D2V3_MODE_AUTO;
            b04_d2v3_call_begin();
            b04_d2v3_plan_begin(&h);
            for (r = 0u; r < hdr.rows_n; ++r) {
                uint32_t wb = rows[r].groups * 8u + rows[r].tail * 4u;
                b04_d2v3_plan_add_dst(rows[r].dst, row_dst_va[r], wb);
                b04_d2v3_plan_add_v3(&rows[r], r, 0u, wb, wb, row_dst_va[r], rows[r].dst);
            }
            b04_d2v3_plan_finish(&h);
            if (!b04_d2v3_plan.guard_ok) { ok = 0; break; }
            for (r = 0u; r < hdr.rows_n; ++r)
                b04_d2v3_exec_row(&rows[r], (int)kk);
            memcpy(out[kk], canvas_host, (size_t)B04_D2V3_CANVAS_BYTES);
        }
        if (ok) {
            for (i = 0u; i < (uint32_t)B04_D2V3_CANVAS_BYTES; ++i) {
                if (out[0][i] != out[1][i]) diff_naive++;
                if (out[0][i] != out[2][i]) diff_seg++;
                if (out[0][i] != after[i]) {
                    if (diff_after == 0u && first == 0u) first = i;
                    diff_after++;
                }
            }
            if (diff_naive || diff_seg || diff_after) ok = 0;
        }
        for (kk = 0u; kk < 3u; ++kk) free(out[kk]);
    }

    /* benchmark: builds plan + runs kernels over the same rows */
    if (ok) {
        uint64_t prep_ticks = 0u, tticks[3] = {0u, 0u, 0u};
        uint64_t aticks[2] = {0u, 0u}, bticks[2] = {0u, 0u};
        srcs = (uint32_t *)malloc((size_t)npix_total * 4u);
        sink = (uint32_t *)malloc(4u);
        if (!srcs || !sink) { ok = 0; }
        else {
            *sink = 0u;
            reps = b04_d2v3_hiter;
            if (npix_total > 300000u && reps > 5) reps = 5;
            if (npix_total > 500000u && reps > 3) reps = 3;
            /* prep */
            for (it = 0; it < reps * 4; ++it) {
                b04_d2v3_capture_on = 0; b04_d2v3_hard_fail = 0;
                b04_d2v3_force_kernel = -1;
                b04_d2v3_mode = B04_D2V3_MODE_AUTO;
                b04_d2v3_call_begin();
                b04_d2v3_plan_begin(&h);
                ticks = b04_d2v3_ticks();
                for (r = 0u; r < hdr.rows_n; ++r) {
                    uint32_t wb = rows[r].groups * 8u + rows[r].tail * 4u;
                    b04_d2v3_plan_add_dst(rows[r].dst, row_dst_va[r], wb);
                    b04_d2v3_plan_add_v3(&rows[r], r, 0u, wb, wb, row_dst_va[r], rows[r].dst);
                }
                b04_d2v3_plan_finish(&h);
                prep_ticks += b04_d2v3_ticks() - ticks;
            }
            prep_ticks /= (uint64_t)(reps * 4);
            prep_us = b04_d2v3_us(prep_ticks);
            if (!b04_d2v3_plan.guard_ok) ok = 0;
            segs_total = b04_d2v3_plan.segments_total;
            /* fused kernel totals */
            if (ok) {
                for (k = 0u; k < 3u; ++k) {
                    for (it = 0; it < reps; ++it) {
                        ticks = b04_d2v3_ticks();
                        for (r = 0u; r < hdr.rows_n; ++r)
                            b04_d2v3_exec_row(&rows[r], (int)k);
                        tticks[k] += b04_d2v3_ticks() - ticks;
                    }
                    tticks[k] /= (uint64_t)reps;
                    total_us[k] = b04_d2v3_us(tticks[k]);
                }
                /* breakdown: addressing-only then blending-only */
                for (k = 1u; k < 3u; ++k) {
                    for (it = 0; it < reps; ++it) {
                        ticks = b04_d2v3_ticks();
                        d2v3_bench_addr_only(rows, hdr.rows_n, &b04_d2v3_plan,
                                             (int)k, srcs, sink);
                        aticks[k - 1u] += b04_d2v3_ticks() - ticks;
                    }
                    aticks[k - 1u] /= (uint64_t)reps;
                    addr_us[k - 1u] = b04_d2v3_us(aticks[k - 1u]);
                    for (it = 0; it < reps; ++it) {
                        ticks = b04_d2v3_ticks();
                        d2v3_bench_blend_only(rows, hdr.rows_n, srcs);
                        bticks[k - 1u] += b04_d2v3_ticks() - ticks;
                    }
                    bticks[k - 1u] /= (uint64_t)reps;
                    blend_us[k - 1u] = b04_d2v3_us(bticks[k - 1u]);
                }
            }
        }
    }

    snprintf(line, sizeof(line),
             "D2V3_REPLAY file=%s frame=%u seq=%u ok=%d rows=%u px=%llu "
             "segs=%llu avg_run=%.2f q=%u..%u guard=%s refined=%d auto=%s "
             "diff_naive=%u diff_seg=%u diff_after=%u first=%u "
             "prep_us=%u orig_us=%u naive_us=%u seg_us=%u "
             "naive_addr_us=%u naive_blend_us=%u seg_addr_us=%u seg_blend_us=%u",
             path, hdr.frame, hdr.seq, ok, hdr.rows_n,
             (unsigned long long)npix_total,
             (unsigned long long)segs_total,
             segs_total ? (double)npix_total / (double)segs_total : 0.0,
             hdr.qmin, hdr.qmax,
             b04_d2v3_plan.guard_ok ? "ok" : b04_d2v3_reason_name[
                 b04_d2v3_plan.reject_reason < B04_D2V3_R_COUNT ?
                 b04_d2v3_plan.reject_reason : 0],
             b04_d2v3_plan.refined,
             b04_d2v3_plan.chosen == B04_D2V3_K_SEG ? "seg" : "naive",
             diff_naive, diff_seg, diff_after, first,
             prep_us, total_us[0], total_us[1], total_us[2],
             addr_us[0], blend_us[0], addr_us[1], blend_us[1]);
    b04_d2v3_hlog(line);
    logged = 1;
    b04_d2v3_hcases++;
    if (!ok) b04_d2v3_hfails++;

done:
    if (f) fclose(f);
    free(crows); free(tbl_orig); free(precs);
    if (pblobs) { for (i = 0u; i < pages_n; ++i) free(pblobs[i]); free(pblobs); }
    free(before); free(after); free(new_page_va); free(need_len);
    free(rows); free(row_dst_va); free(srcs); free(sink);
    if (!logged) {
        char l2[700];
        snprintf(l2, sizeof(l2), "D2V3_REPLAY_FAIL file=%s loaded=%d", path, loaded);
        b04_d2v3_hlog(l2);
        b04_d2v3_hcases++;
        b04_d2v3_hfails++;
    }
    return ok;
}

static int d2v3_replay_run(void)
{
    const char *dir = getenv("B04_D2V3_REPLAY_DIR");
    const char *file = getenv("B04_D2V3_REPLAY_FILE");
    int files = 0, fails = 0;
    if (file != NULL && file[0]) {
        if (!d2v3_replay_file(file)) fails++;
        files++;
    } else if (dir != NULL && dir[0]) {
        char pat[512];
        WIN32_FIND_DATAA fd;
        HANDLE hfind;
        snprintf(pat, sizeof(pat), "%s\\*.bin", dir);
        hfind = FindFirstFileA(pat, &fd);
        if (hfind != INVALID_HANDLE_VALUE) {
            do {
                char fp[768];
                snprintf(fp, sizeof(fp), "%s\\%s", dir, fd.cFileName);
                if (!d2v3_replay_file(fp)) fails++;
                files++;
            } while (FindNextFileA(hfind, &fd));
            FindClose(hfind);
        }
    } else {
        return -1;
    }
    {
        char line[256];
        snprintf(line, sizeof(line),
                 "D2V3_REPLAY_SUMMARY files=%d ok=%d fails=%d",
                 files, files - fails, fails);
        b04_d2v3_hlog(line);
    }
    return (files > 0 && fails == 0) ? 0 : 1;
}

static int b04_d2v3_cli_impl(void)
{
    const char *st = getenv("B04_D2V3_SELFTEST");
    const char *rd = getenv("B04_D2V3_REPLAY_DIR");
    const char *rf = getenv("B04_D2V3_REPLAY_FILE");
    const char *outp = getenv("B04_D2V3_OUT");
    const char *iv = getenv("B04_D2V3_ITERS");
    int want_syn = (st != NULL && st[0] != 0 && st[0] != '0');
    int want_rep = ((rd != NULL && rd[0] != 0) ||
                    (rf != NULL && rf[0] != 0));
    int rc = 0;
    if (!want_syn && !want_rep) return -1;
    t14_v3_init();
    if (iv != NULL && iv[0]) {
        long n = strtol(iv, NULL, 10);
        if (n >= 1 && n <= 100) b04_d2v3_hiter = (int)n;
    }
    if (outp != NULL && outp[0]) {
        b04_d2v3_hlog_file = fopen(outp, "w");
    }
    b04_d2v3_hfails = 0;
    b04_d2v3_hcases = 0;
    b04_d2v3_mode_init();
    if (!b04_d2v3_hheap_init()) {
        b04_d2v3_hlog("D2V3_HARNESS heap_init failed");
        if (b04_d2v3_hlog_file) fclose(b04_d2v3_hlog_file);
        return 1;
    }
    if (want_syn) {
        if (d2v3_synthetic_suite() != 0) rc = 1;
    }
    if (want_rep) {
        if (d2v3_replay_run() != 0) rc = 1;
    }
    t14_v3_report();
    if (t14_v3_bad) rc=1;
    {
        char line[256];
        snprintf(line, sizeof(line), "D2V3_HARNESS cases=%d fails=%d rc=%d",
                 b04_d2v3_hcases, b04_d2v3_hfails, rc);
        b04_d2v3_hlog(line);
    }
    if (b04_d2v3_hlog_file != NULL) { fclose(b04_d2v3_hlog_file); b04_d2v3_hlog_file = NULL; }
    return rc;
}

static int b04_d2v3_cli(void)
{
    return b04_d2v3_cli_impl();
}
#else
static int b04_d2v3_cli(void) { return -1; }
#endif

#endif /* B04_D2V3_INC */
