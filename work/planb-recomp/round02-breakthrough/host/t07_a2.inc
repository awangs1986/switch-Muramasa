/* T07: synchronous, constant-weight A2 only. This include follows the original
 * scalar and NEON kernels. No source pointer survives a row.
 *
 * Stage 3 validation result (Ryujinx 1.4.0, CPU 576p direct=1): under the
 * Ryujinx ARM64 JIT every candidate sub-path was slower than the original
 * NEON backend (isolated PAGE/LINEAR/SOLID runs and the one-shot `bench`
 * mode agree: PAGE +57%, LINEAR +9%, SOLID +6% whole-A2 cost).  The `fast`
 * mode is therefore pruned: the marker value is accepted but logs a one-shot
 * notice and routes every row to the verified original backend.  `verify`
 * still checks the candidate rows/vectors for Group V evidence, and the
 * diagnostic modes page/linear/solid/bench remain available for
 * reproduction.  Per-variant row/pixel counters are appended to T07_A2. */
enum { T07_OFF, T07_VERIFY, T07_FAST_PAGE, T07_FAST_LINEAR,
       T07_FAST_SOLID, T07_BENCH };
static int t07_mode;
static volatile uint32_t t07_checked[B04_BV_VARIANTS], t07_rejected, t07_bad;
static volatile uint64_t t07_px_checked[B04_BV_VARIANTS];
static volatile uint32_t t07_page_contig, t07_page_gather;

static void t07_vectors(void);
static void t07_bench(void);
static void t07_log(const char *s);

static uint64_t t07_add64(volatile uint64_t *p, uint64_t v)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedExchangeAdd64((volatile LONG64 *)p, (LONG64)v);
#else
    return __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
#endif
}

static void t07_init(void)
{
#ifdef __SWITCH__
    char line[32] = {0};
    FILE *fp = fopen("sdmc:/muramasa/b04-t07-a2.txt", "rb");
    if (fp) {
        if (!fgets(line, sizeof(line), fp)) line[0] = 0;
        fclose(fp);
    }
    line[strcspn(line, "\r\n")] = 0;
    const char *s = line;
#else
    const char *s = getenv("B04_T07_A2");
#endif
    t07_mode = !s ? T07_OFF :
               !strcmp(s, "verify") ? T07_VERIFY :
               !strcmp(s, "bench") ? T07_BENCH :
               (!strcmp(s, "page") || !strcmp(s, "page_only") ||
                !strcmp(s, "page-only")) ? T07_FAST_PAGE :
               (!strcmp(s, "linear") || !strcmp(s, "linear_only") ||
                !strcmp(s, "linear-only")) ? T07_FAST_LINEAR :
               (!strcmp(s, "solid") || !strcmp(s, "solid_only") ||
                !strcmp(s, "solid-only")) ? T07_FAST_SOLID :
               T07_OFF;
    /* Stage 3: `fast` is pruned (all sub-paths regressed under the Ryujinx
     * ARM64 JIT).  Keep the original backend and leave a one-shot marker so
     * a perf run still records which switch was requested. */
    if (s && !strcmp(s, "fast"))
        t07_log("T07_A2 mode=fast pruned=1 kernel=off reason=stage3_regression");
    if (t07_mode == T07_VERIFY) t07_vectors();
    if (t07_mode == T07_BENCH) { t07_bench(); t07_mode = T07_OFF; }
    t07_page_contig = 0;
    t07_page_gather = 0;
}

static const char *t07_mode_name(void)
{
    switch (t07_mode) {
    case T07_VERIFY:      return "verify";
    case T07_FAST_PAGE:   return "page";
    case T07_FAST_LINEAR: return "linear";
    case T07_FAST_SOLID:  return "solid";
    default:              return "off";
    }
}

static void t07_log(const char *s)
{
#ifdef __SWITCH__
    b04_sw_evidence(s);
#else
    fprintf(stderr, "%s\n", s);
#endif
}

void b04_t07_report(void)
{
    char line[320];
    if (t07_mode == T07_OFF) return;
    snprintf(line, sizeof(line),
             "T07_A2 mode=%s page=%u linear=%u solid=%u rejected=%u bad_rows=%u"
             " page_px=%llu linear_px=%llu solid_px=%llu"
             " page_contig=%u page_gather=%u",
             t07_mode_name(),
             b04_p2_atomic_add(&t07_checked[B04_BV_PAGE], 0),
             b04_p2_atomic_add(&t07_checked[B04_BV_LINEAR], 0),
             b04_p2_atomic_add(&t07_checked[B04_BV_SOLID], 0),
             b04_p2_atomic_add(&t07_rejected, 0), b04_p2_atomic_add(&t07_bad, 0),
             (unsigned long long)t07_add64(&t07_px_checked[B04_BV_PAGE], 0),
             (unsigned long long)t07_add64(&t07_px_checked[B04_BV_LINEAR], 0),
             (unsigned long long)t07_add64(&t07_px_checked[B04_BV_SOLID], 0),
             b04_p2_atomic_add(&t07_page_contig, 0),
             b04_p2_atomic_add(&t07_page_gather, 0));
    t07_log(line);
}

/* Dispatch all unsupported rows to exactly the original backend. */
static void t07_reference(const B04BlitRow *r)
{
#ifdef B04_BLIT_NEON
    switch (r->variant) {
    case B04_BV_ALPHA:  b04_blit_a2_alpha_neon(r); break;
    case B04_BV_LINEAR: b04_blit_a2_linear_neon(r); break;
    case B04_BV_SOLID:  b04_blit_a2_solid_neon(r); break;
    default:            b04_blit_a2_flat_neon(r); break;
    }
#else
    switch (r->variant) {
    case B04_BV_ALPHA:  b04_blit_a2_alpha(r); break;
    case B04_BV_LINEAR: b04_blit_a2_linear(r); break;
    case B04_BV_SOLID:  b04_blit_a2_solid(r); break;
    default:            b04_blit_a2_flat(r); break;
    }
#endif
}

/* For positive, non-wrapping R the two endpoints bound every source.
 * Retain the original path for overlap (including partial row overlap). */
static int t07_eligible(const B04BlitRow *r, const uint8_t **base)
{
    uintptr_t dst = (uintptr_t)r->dst, src;
    uint32_t len = r->n;
    if (r->pa || r->F > 255u || len < 64u || len > 4096u ||
        (len & 63u) || (dst & 3u)) return 0;
    if (r->variant == B04_BV_SOLID) return 1;
    if (r->variant == B04_BV_LINEAR) {
        *base = r->src;
    } else if (r->variant == B04_BV_PAGE && !r->S &&
               r->R >= 0x8000u && r->R <= 0x18000u) {
        uint64_t end = (uint64_t)r->P + (uint64_t)(len / 4u - 1u) * r->R;
        if (end > UINT32_MAX) return 0;
        len = ((uint32_t)(end >> 16) + 1u) * 4u;
#ifdef B04_BLIT_NEON
        *base = r->sbase; /* already bounded by the original walker */
#else
        if (b04_blit_src_avail(r->page) < len) return 0;
        *base = b04_mem8_ptr(r->page);
#endif
    } else return 0;
    if (!*base) return 0;
    src = (uintptr_t)*base;
    if (src & 3u) return 0;
    return src <= dst ? dst - src >= len : src - dst >= r->n;
}

#ifdef B04_BLIT_NEON
static B04_ALWAYS_INLINE uint8x16_t t07_scale(uint8x16_t s, uint8x8_t weight)
{
    uint16x8_t lo = vmull_u8(vget_low_u8(s), weight);
    uint16x8_t hi = vmull_u8(vget_high_u8(s), weight);
    return vcombine_u8(vshrn_n_u16(lo, 8), vshrn_n_u16(hi, 8));
}
#endif

static void t07_kernel(const B04BlitRow *r, const uint8_t *src, uint8_t *dst)
{
    uint32_t p = r->P, step = r->R;
    const int solid = r->variant == B04_BV_SOLID;
    const int linear = r->variant == B04_BV_LINEAR;
#ifdef B04_BLIT_NEON
    const uint8x8_t w = vdup_n_u8((uint8_t)r->F);
    uint8x16_t fill = vdupq_n_u8(0);
    uint32_t page_cg = 0u, page_gg = 0u;
    if (solid) {
        const uint32_t pair[4] = {r->color, r->color2, r->color, r->color2};
        fill = t07_scale(vld1q_u8((const uint8_t *)pair), w);
        if (!vmaxvq_u8(fill)) return;
    }
    for (uint32_t i = 0; i < r->n; i += 32u) {
        uint8x16_t a = fill, b = fill;
        if (!solid) {
            /* floor(P+k*R)-k is monotone for fixed R. Equal endpoints
             * therefore prove that all eight texels are consecutive. */
            uint32_t first = p >> 16;
            if (linear || ((p + 7u * step) >> 16) == first + 7u) {
                const uint8_t *sp = src + (linear ? i : first * 4u);
                if (!linear) ++page_cg;
                a = t07_scale(vld1q_u8(sp), w);
                b = t07_scale(vld1q_u8(sp + 16), w);
            } else {
                uint32_t pixels[8];
                ++page_gg;
                for (unsigned k = 0; k < 8; ++k)
                    pixels[k] = B04_BLIT_SRC3(src, p + k * step);
                a = t07_scale(vreinterpretq_u8_u32(vld1q_u32(pixels)), w);
                b = t07_scale(vreinterpretq_u8_u32(vld1q_u32(pixels + 4)), w);
            }
            p += 8u * step;
        }
        vst1q_u8(dst+i, vqaddq_u8(vld1q_u8(dst+i), a));
        vst1q_u8(dst+i+16, vqaddq_u8(vld1q_u8(dst+i+16), b));
    }
    if (page_cg) b04_p2_atomic_add(&t07_page_contig, page_cg);
    if (page_gg) b04_p2_atomic_add(&t07_page_gather, page_gg);
#else
    for (uint32_t i = 0; i < r->n; i += 4u) {
        uint32_t s, d;
        if (solid) s = (i & 4u) ? r->color2 : r->color;
        else memcpy(&s, src + (linear ? i : (p >> 16) * 4u), 4);
        memcpy(&d, dst + i, 4);
        d = b04_blit_px_add(d, s, r->F);
        memcpy(dst + i, &d, 4);
        p += step;
    }
#endif
}

/* Diagnostic only (mode "bench"): isolated per-row kernel timing on the
 * same synthetic 1024-pixel row for the original backend and the candidate.
 * Runs once at init and leaves t07_mode OFF afterwards. */
#ifdef B04_BLIT_NEON
static void t07_bench_case(const char *name, const B04BlitRow *row, int use_fast)
{
    static uint64_t bsrc[1024], bdst[1024];   /* 8 KiB each; row is 4096 B */
    const uint32_t n = 4096u;
    const uint32_t iters = 3000u;
    uint32_t k;
    B04BlitRow r = *row;
    char line[160];
    uint64_t t0, dt;
    double ns_px;
    for (k = 0; k < 2048u; ++k)
        ((uint32_t *)bsrc)[k] = 0x7fc10305u + k * 0x858313b9u;
    for (k = 0; k < 2048u; ++k)
        ((uint32_t *)bdst)[k] = 0x5afe0080u + k * 0x10203041u;
    r.n = n;
    r.F = 204u;
    r.pa = 0u;
    r.dst = (uint8_t *)bdst;
    r.src = (const uint8_t *)bsrc;
    r.sbase = (const uint8_t *)bsrc;
    for (k = 0; k < 64u; ++k) {
        if (use_fast) t07_kernel(&r, (const uint8_t *)bsrc, (uint8_t *)bdst);
        else t07_reference(&r);
    }
    t0 = b04_p2_now_us();
    for (k = 0; k < iters; ++k) {
        if (use_fast) t07_kernel(&r, (const uint8_t *)bsrc, (uint8_t *)bdst);
        else t07_reference(&r);
    }
    dt = b04_p2_now_us() - t0;
    ns_px = (double)dt * 1000.0 / ((double)iters * (double)(n >> 2));
    snprintf(line, sizeof(line),
             "T07_BENCH %s %s ns_px=%.2f us_total=%llu",
             name, use_fast ? "fast" : "orig", ns_px,
             (unsigned long long)dt);
    t07_log(line);
}

static void t07_bench(void)
{
    B04BlitRow r;
    memset(&r, 0, sizeof r);
    r.color = 0xf17f2345u;
    r.color2 = 0x0080ff01u;
    r.variant = B04_BV_PAGE;
    r.Q = 0u; r.S = 0u;
    r.P = 0x0000F000u; r.R = 0x10001u;
    t07_bench_case("page_contig", &r, 0);
    t07_bench_case("page_contig", &r, 1);
    r.P = 0x0000FFFDu; r.R = 0x18000u;
    t07_bench_case("page_gather", &r, 0);
    t07_bench_case("page_gather", &r, 1);
    r.P = 0u; r.R = 0x08000u;
    t07_bench_case("page_half", &r, 0);
    t07_bench_case("page_half", &r, 1);
    r.variant = B04_BV_LINEAR; r.P = 0u; r.R = 0x10000u;
    t07_bench_case("linear", &r, 0);
    t07_bench_case("linear", &r, 1);
    r.variant = B04_BV_SOLID; r.P = 0u; r.R = 0x10000u;
    t07_bench_case("solid", &r, 0);
    t07_bench_case("solid", &r, 1);
}
#else
static void t07_bench(void) { t07_log("T07_BENCH skipped non-neon"); }
#endif

/* Verification only. Synthetic rows use local storage, so no Guest address
 * resolution is required. Exercise both contiguous and gathered groups and
 * check the guard dwords. Actual mapping and rejection are checked in-game. */
static void t07_vectors(void)
{
    static const uint32_t steps[] = {0x8000,0xffff,0x10001,0x12345,0x18000};
    static const uint32_t weights[] = {0,1,127,204,255};
    uint32_t source[64], got[34], want[34], cases = 0, bad = 0;
    B04BlitRow r = {0};
    char line[96];
    for (uint32_t k = 0; k < 64; ++k)
        source[k] = 0x7fc10305u + k * 0x858313b9u;
    r.n = 128;
    r.color = 0xf17f2345u;
    r.color2 = 0x0080ff01u;
    for (unsigned v = 0; v < 7; ++v) {
        r.variant = v < 5 ? B04_BV_PAGE : v == 5 ? B04_BV_LINEAR : B04_BV_SOLID;
        r.R = v < 5 ? steps[v] : 0x10000u;
        r.P = v < 5 ? 0xfffdu : 0u;
        for (unsigned w = 0; w < 5; ++w) {
            r.F = weights[w];
            for (unsigned k = 0; k < 34; ++k)
                got[k] = want[k] = 0x5afe0080u + k * 0x10203041u;
            for (unsigned k = 0; k < 32; ++k) {
                uint32_t pixel = r.variant == B04_BV_SOLID ?
                    ((k & 1u) ? r.color2 : r.color) : source[(r.P + k*r.R) >> 16];
                want[k+1] = b04_blit_px_add(want[k+1], pixel, r.F);
            }
            t07_kernel(&r, (const uint8_t *)source, (uint8_t *)(got+1));
            ++cases;
            if (memcmp(got, want, sizeof(got))) ++bad;
        }
    }
    snprintf(line, sizeof(line), "T07_VECTORS cases=%u bad=%u", cases, bad);
    t07_log(line);
    if (bad) {
        b04_p2_atomic_add(&t07_bad, bad);
        t07_mode = T07_OFF;
    }
}

/* Only verify allocates a row. The reference always writes the visible row. */
#ifdef _MSC_VER
__declspec(noinline)
#else
__attribute__((noinline))
#endif
static void t07_verify(const B04BlitRow *r, const uint8_t *src)
{
    uint32_t scratch[1024];
    uint8_t *candidate = (uint8_t *)scratch;
    memcpy(candidate, r->dst, r->n);
    t07_kernel(r, src, candidate);
    t07_reference(r);
    if (memcmp(candidate, r->dst, r->n) &&
        b04_p2_atomic_add(&t07_bad, 1) == 0) {
        char line[192];
        uint32_t i = 0;
        while (i < r->n && candidate[i] == r->dst[i]) ++i;
        if (i == r->n) return;
        snprintf(line, sizeof(line),
                 "T07_DIFF variant=%u P=%08x R=%08x F=%u byte=%u ref=%u got=%u",
                 (unsigned)r->variant, r->P, r->R, r->F, i,
                 (unsigned)r->dst[i], (unsigned)candidate[i]);
        t07_log(line);
    }
}

static void t07_a2(const B04BlitRow *r, uint32_t *rows, uint32_t *px)
{
    const uint8_t *src = NULL;
    if (t07_mode == T07_OFF) { t07_reference(r); return; }
    if (!t07_eligible(r, &src)) {
        ++rows[B04_BV_DECLINE];
        t07_reference(r);
        return;
    }
    if (t07_mode == T07_VERIFY) {
        ++rows[r->variant];
        px[r->variant] += r->n >> 2;
        t07_verify(r, src);
        return;
    }
    if (t07_mode == T07_FAST_PAGE && r->variant == B04_BV_PAGE) {
        ++rows[r->variant];
        px[r->variant] += r->n >> 2;
        t07_kernel(r, src, r->dst);
        return;
    }
    if (t07_mode == T07_FAST_LINEAR && r->variant == B04_BV_LINEAR) {
        ++rows[r->variant];
        px[r->variant] += r->n >> 2;
        t07_kernel(r, src, r->dst);
        return;
    }
    if (t07_mode == T07_FAST_SOLID && r->variant == B04_BV_SOLID) {
        ++rows[r->variant];
        px[r->variant] += r->n >> 2;
        t07_kernel(r, src, r->dst);
        return;
    }
    t07_reference(r);
}

/* Keep atomic operations out of the pixel and row loops. A periodic snapshot
 * survives a bounded emulator stop even without a shutdown report. */
static void t07_commit_rows(const uint32_t *rows, const uint32_t *px)
{
    static volatile uint32_t draws;
    if (rows[B04_BV_DECLINE])
        b04_p2_atomic_add(&t07_rejected, rows[B04_BV_DECLINE]);
    for (unsigned v = 1; v < B04_BV_VARIANTS; ++v) {
        if (rows[v]) b04_p2_atomic_add(&t07_checked[v], rows[v]);
        if (px[v]) t07_add64(&t07_px_checked[v], px[v]);
    }
    if (t07_mode == T07_VERIFY) {
        if (!(b04_p2_atomic_add(&draws, 1) & 63u)) b04_t07_report();
    } else if (t07_mode != T07_OFF) {
        if (!(b04_p2_atomic_add(&draws, 1) & 15u)) b04_t07_report();
    }
}
