/* PLANB T04-S: 0x465B10 outer-loop breakdown + conditional native-C main loop.
 *
 * Default OFF.  Enabled only by the Switch SD marker
 *   sdmc:/muramasa/b04-t04s.txt
 * or the Win64 environment variable B04_T04S.  Accepted values:
 *   (absent) / off / 0  -> OFF (no instrumentation, no native replacement)
 *   prof / 1            -> outer-loop timing breakdown only (lifted path)
 *   native              -> lifted path except the 0x465C6B..0x465E25 main
 *                          loop is replaced by the native-C equivalent
 *   verify              -> lifted path; the native-C equivalent is also run
 *                          on the identical pre-mainloop state and compared
 *                          byte-for-byte (buffers + stack frame + registers)
 *
 * T07: native uses the title trigger without keeping P2 or T04-R alive.
 * Explicit T04_PROF, prof and verify still enable the shared window dumps.
 * The native implementation retains its own per-call section counters.
 *
 * Timing rule: clocks are read ONLY outside the pixel loops.  The six
 * requested sections are:
 *   1 indirect calls (0x465B59/5E/68/6D/70 sites; release path only)
 *   2 0x465EA0 (release path only)
 *   3 0x464EA0
 *   4 0x465770
 *   5 0x465C6B..0x465E25 main loop region (outer loop only)
 *   6 post-0x465E25 boundary handling (0x465E25..0x465E7B)
 * Outer/row/post-loop iteration counts are incremented at the loop tails (no
 * clock reads, no per-pixel hook at all).  Pixel iterations are derived from
 * the recorded width and the counted row iterations: the lifted loop runs
 * x = 4,8,...,4*(width-2) (width-2 iterations) whenever width*4-4 > 4, and
 * the row loop body is entered exactly row_iters times.  Residual time is
 * total 465B10 time minus the sum of the top-level section spans and is never
 * redistributed.
 */

/* T04S_MODE_* and T04S_S_* live in b04_probe.h (the generated lifted file
 * needs the section ids too). */
static const char *const t04s_sec_names[T04S_S_COUNT] = {
    "indirect_calls", "call_465EA0", "call_464EA0", "call_465770",
    "mainloop_465C6B_465E25", "post_465E25_boundary"
};

#define T04S_THREADS 64u
#define T04S_SECSTACK 8u

typedef struct {
    uint64_t calls;
    uint64_t total_us;
    uint64_t abnormal_calls;
    uint64_t sec_hits[T04S_S_COUNT];
    uint64_t sec_incl_us[T04S_S_COUNT];
    uint64_t sec_excl_us[T04S_S_COUNT];
    uint64_t outer_iters;
    uint64_t row_iters;
    uint64_t post_row_hits;
    uint64_t post_col_hits;
    uint64_t native_calls;
    uint64_t native_ok;
    uint64_t native_declined;
    uint64_t native_us;
    uint64_t verify_runs;
    uint64_t verify_ok;
    uint64_t verify_bad;
    uint64_t verify_bytes;
    uint64_t verify_buf_diffs;
    uint64_t verify_stack_diffs;
    uint64_t verify_reg_diffs;
    uint64_t verify_obj_diffs;
    uint64_t verify_tarr_diffs;
} T04SSum;

typedef struct {
    uint64_t seq;
    uint32_t tid;
    uint32_t a1, a2;
    uint64_t total_us;
    uint64_t residual_us;
    uint32_t w, h, factor, cache34, arg2stored;
    uint64_t sec_hits[T04S_S_COUNT];
    uint64_t sec_incl_us[T04S_S_COUNT];
    uint64_t sec_excl_us[T04S_S_COUNT];
    uint64_t outer_iters;
    uint64_t row_iters;
    uint64_t post_row_hits;
    uint64_t post_col_hits;
    uint64_t native_us;
    uint32_t native_ok;
    uint32_t native_case;
    uint32_t native_w, native_h, native_factor;
    uint64_t native_outer, native_row, native_pix;
    uint64_t verify_runs, verify_ok, verify_bad, verify_bytes;
    uint64_t verify_buf_diffs, verify_stack_diffs, verify_reg_diffs;
    uint64_t verify_obj_diffs, verify_tarr_diffs;
} T04SCallRec;

typedef struct {
    int active;
    uint64_t t0;
    uint32_t tid;
    uint32_t a1, a2;
    uint32_t w, h, factor, cache34, arg2stored;
    uint32_t info_seen;
    int depth;
    struct { int sec; uint64_t t0; uint64_t child_us; int parent_depth; } stk[T04S_SECSTACK];
    uint64_t sec_hits[T04S_S_COUNT];
    uint64_t sec_incl_us[T04S_S_COUNT];
    uint64_t sec_excl_us[T04S_S_COUNT];
    uint64_t sec_top_incl_us[T04S_S_COUNT];
    uint64_t outer_iters;
    uint64_t row_iters;
    uint64_t post_row_hits;
    uint64_t post_col_hits;
    uint64_t native_calls;
    uint64_t native_ok;
    uint64_t native_declined;
    uint64_t native_us;
    uint32_t native_case;
    uint32_t native_w, native_h, native_factor;
    uint64_t native_outer, native_row, native_pix;
    uint64_t verify_runs, verify_ok, verify_bad, verify_bytes;
    uint64_t verify_buf_diffs, verify_stack_diffs, verify_reg_diffs;
    uint64_t verify_obj_diffs, verify_tarr_diffs;
} T04SCall;

/* Optional native-C output state, mirroring the lifted block's exact final
 * stack-slot writes and register values at the entry to 0x465E25. */
typedef struct {
    int case_id;                 /* 0 skip, 1 h<=2, 2 w<=2, 3 full */
    uint32_t w, h, T, factor, limit;
    uint64_t outer, row, pix;
    uint32_t slot10, slot14, slot18, slot1c, slot20;
    uint32_t write_mask;         /* bit0..4 = slots 0x10..0x20, bit5 = regs */
    uint32_t reg_eax, reg_ecx, reg_edx, reg_ebx, reg_ebp, reg_esi, reg_edi;
} T04SNativeRes;

/* verify snapshot state (per thread; only one 0x465B10 call can be in flight
 * per guest thread) */
typedef struct {
    int pending;
    uint32_t tid;
    uint32_t obj, factor, w, h, T;
    uint32_t simple;             /* 1: no pixel loop, buffer snapshot skipped */
    size_t rowbytes;
    size_t total_bytes;
    uint32_t *row_va;
    uint8_t **row_ptr;
    uint8_t *pre_buf;
    uint8_t *post_buf;
    uint32_t pre_stack[8];
    uint32_t pre_regs[8];
    uint32_t post_stack[8];
    uint32_t post_regs[8];
    uint32_t pre_obj[14];
    uint32_t post_obj[14];
    uint32_t *pre_tarr;
    uint32_t *post_tarr;
} T04SVerify;

int b04_t04s_mode;               /* parsed marker value, 0 = OFF */
int b04_t04s_gate;               /* hooks fast-path: 0 until armed */
static int b04_t04s_init_done;
static uint64_t t04s_seq_counter;

static T04SSum t04s_sum[T04S_THREADS];
static T04SSum t04s_base[T04S_THREADS];
static T04SCall t04s_call[T04S_THREADS];
static T04SCallRec t04s_win_max[T04S_THREADS];
static int t04s_win_max_valid[T04S_THREADS];
static T04SVerify t04s_verify[T04S_THREADS];
static uint32_t t04s_native_local_ebp[T04S_THREADS];
static int t04s_native_local_ebp_valid[T04S_THREADS];

static inline int t04s_tid(void)
{
    int t = b04_thread_id;
    if (t < 0 || t >= (int)T04S_THREADS) t = 0;
    return t;
}

static int t04s_parse_value(const char *v)
{
    if (v == NULL) return T04S_MODE_OFF;
    while (*v == ' ' || *v == '\t' || *v == '\r' || *v == '\n') ++v;
    if (v[0] == 0 || v[0] == '0') return T04S_MODE_OFF;
    if (v[0] == 'p' || v[0] == 'P') return T04S_MODE_PROF;
    if (v[0] == 'n' || v[0] == 'N') return T04S_MODE_NATIVE;
    if (v[0] == 'v' || v[0] == 'V') return T04S_MODE_VERIFY;
    if (v[0] == 'o' || v[0] == 'O') return T04S_MODE_OFF;
    return T04S_MODE_PROF;       /* any other non-zero token = prof */
}

static const char *t04s_mode_name(int m)
{
    return m == T04S_MODE_PROF ? "prof" :
           (m == T04S_MODE_NATIVE ? "native" :
            (m == T04S_MODE_VERIFY ? "verify" : "off"));
}

int b04_t04s_requested_mode(void)
{
    if (b04_t04s_init_done) return b04_t04s_mode;
    b04_t04s_init_done = 1;
#ifndef __SWITCH__
    b04_t04s_mode = t04s_parse_value(getenv("B04_T04S"));
#else
    {
        FILE *f = fopen("sdmc:/muramasa/b04-t04s.txt", "rb");
        if (f != NULL) {
            char buf[48];
            size_t n = fread(buf, 1u, sizeof(buf) - 1u, f);
            fclose(f);
            buf[n] = 0;
            b04_t04s_mode = t04s_parse_value(buf);
        }
    }
#endif
    return b04_t04s_mode;
}

void b04_t04s_arm(void)
{
    char line[160];
    int m = b04_t04s_requested_mode();
    if (m == T04S_MODE_OFF || b04_t04s_gate == m) return;
    b04_t04s_gate = m;
    snprintf(line, sizeof line, "T04S_ON mode=%s gate=1 marker=%s",
             t04s_mode_name(m), t04s_mode_name(m));
    b04_t04_line(line);
}

void b04_t04s_enter(uint32_t a1, uint32_t a2)
{
    int tid;
    T04SCall *c;
    if (!b04_t04s_gate && b04_t04s_requested_mode() == T04S_MODE_NATIVE) {
        b04_t04s_arm();
    }
    if (!b04_t04s_gate) return;
    tid = t04s_tid();
    c = &t04s_call[tid];
    if (c->active) {
        /* re-entrant entry (not expected for 0x465B10): account explicitly */
        t04s_sum[tid].abnormal_calls += 1u;
    }
    memset(c, 0, sizeof *c);
    c->active = 1;
    c->t0 = b04_p2_now_us();
    c->tid = (uint32_t)tid;
    c->a1 = a1;
    c->a2 = a2;
    c->depth = 0;
}

void b04_t04s_sec_begin(uint32_t sec)
{
    int tid, d;
    T04SCall *c;
    uint64_t now;
    if (!b04_t04s_gate || sec >= T04S_S_COUNT) return;
    tid = t04s_tid();
    c = &t04s_call[tid];
    if (!c->active) return;
    now = b04_p2_now_us();
    d = c->depth;
    if (d < (int)T04S_SECSTACK) {
        c->stk[d].sec = (int)sec;
        c->stk[d].t0 = now;
        c->stk[d].child_us = 0ull;
        c->stk[d].parent_depth = d;
        c->depth = d + 1;
        c->sec_hits[sec] += 1u;
    }
}

static void t04s_close_top(int tid, uint64_t now, int abnormal)
{
    T04SCall *c = &t04s_call[tid];
    int d = c->depth - 1;
    int sec;
    uint64_t incl, excl;
    if (d < 0) return;
    sec = c->stk[d].sec;
    incl = now > c->stk[d].t0 ? now - c->stk[d].t0 : 0ull;
    excl = incl > c->stk[d].child_us ? incl - c->stk[d].child_us : 0ull;
    if (sec >= 0 && sec < (int)T04S_S_COUNT) {
        c->sec_incl_us[sec] += incl;
        c->sec_excl_us[sec] += excl;
        if (c->stk[d].parent_depth == 0) c->sec_top_incl_us[sec] += incl;
    }
    c->depth = d;
    if (d > 0) {
        c->stk[d - 1].child_us += incl;
    }
    if (abnormal) {
        t04s_sum[tid].abnormal_calls += 1u;
    }
}

void b04_t04s_sec_end(uint32_t sec)
{
    int tid;
    T04SCall *c;
    uint64_t now;
    if (!b04_t04s_gate || sec >= T04S_S_COUNT) return;
    tid = t04s_tid();
    c = &t04s_call[tid];
    if (!c->active || c->depth <= 0) return;
    now = b04_p2_now_us();
    if (c->stk[c->depth - 1].sec == (int)sec) {
        t04s_close_top(tid, now, 0);
        return;
    }
    {
        int j;
        for (j = c->depth - 1; j >= 0; --j) {
            if (c->stk[j].sec == (int)sec) break;
        }
        if (j < 0) return;
        while (c->depth - 1 > j) t04s_close_top(tid, now, 1);
        if (c->depth > 0 && c->stk[c->depth - 1].sec == (int)sec) {
            t04s_close_top(tid, now, 0);
        }
    }
}

void b04_t04s_main_begin(uint32_t obj, uint32_t factor)
{
    int tid;
    T04SCall *c;
    if (!b04_t04s_gate) return;
    tid = t04s_tid();
    c = &t04s_call[tid];
    if (!c->active) return;
    b04_t04s_sec_begin(T04S_S_MAINLOOP);
    if (b04_range_name(obj, 0x38u, NULL) != NULL) {
        c->w = b04_read32(obj + 8u);
        c->h = b04_read32(obj + 0xCu);
        c->cache34 = b04_read32(obj + 0x34u);
        c->arg2stored = b04_read32(obj + 0x18u);
    }
    c->factor = factor;
    c->info_seen = 1u;
}

void b04_t04s_count_outer(void)
{
    if (!b04_t04s_gate) return;
    t04s_call[t04s_tid()].outer_iters += 1u;
}

void b04_t04s_count_row(void)
{
    if (!b04_t04s_gate) return;
    t04s_call[t04s_tid()].row_iters += 1u;
}

void b04_t04s_count_post_row(void)
{
    if (!b04_t04s_gate) return;
    t04s_call[t04s_tid()].post_row_hits += 1u;
}

void b04_t04s_count_post_col(void)
{
    if (!b04_t04s_gate) return;
    t04s_call[t04s_tid()].post_col_hits += 1u;
}

/* ---- native-C equivalent of 0x465C6B..0x465E25 ------------------------ */

static void t04s_apply_native(uint32_t sp, const T04SNativeRes *r)
{
    if ((r->write_mask & 0x01u) != 0u) b04_write32(sp + 0x10u, r->slot10);
    if ((r->write_mask & 0x02u) != 0u) b04_write32(sp + 0x14u, r->slot14);
    if ((r->write_mask & 0x04u) != 0u) b04_write32(sp + 0x18u, r->slot18);
    if ((r->write_mask & 0x08u) != 0u) b04_write32(sp + 0x1Cu, r->slot1c);
    if ((r->write_mask & 0x10u) != 0u) b04_write32(sp + 0x20u, r->slot20);
    if ((r->write_mask & 0x20u) != 0u) {
        g_eax = r->reg_eax;
        g_ecx = r->reg_ecx;
        g_edx = r->reg_edx;
        g_ebx = r->reg_ebx;
        /* g_ebp is NOT written by the lifted frameless body: the guest EBP
         * lives in the generated function's local `ebp` variable (published
         * to g_ebp only by functions with a frame pointer).  The generated
         * hook copies the native EBP into that local variable instead. */
        g_esi = r->reg_esi;
        g_edi = r->reg_edi;
    }
}

/* Per-channel 3x3 box average (sum/9) with the guest's exact magic multiply.
 * 0x38E38E39 * sum >> 33 equals floor(sum/9) for every 0..2295. */
static inline uint32_t t04s_div9(uint32_t sum)
{
    return (uint32_t)(((uint64_t)sum * 0x38E38E39ull) >> 33);
}

/* Returns 1 when handled (res filled, no guest byte written on 0). */
static int t04s_native_run(uint32_t obj, uint32_t factor, T04SNativeRes *res)
{
    uint32_t w, h, T, limit, pass, r, x;
    uint8_t **rows;
    uint32_t last_ebx = 0u, last_sum20 = 0u;
    size_t rowbytes;

    memset(res, 0, sizeof *res);
    res->case_id = -1;
    /* Never bypass the access recorder/watch bookkeeping. */
    if (b04_mem_bookkeeping) return 0;
    if (b04_range_name(obj, 0x38u, NULL) == NULL) return 0;
    w = b04_read32(obj + 8u);
    h = b04_read32(obj + 0xCu);
    T = b04_read32(obj + 0x2Cu);
    limit = (uint32_t)(w * 4u - 4u);
    res->w = w;
    res->h = h;
    res->T = T;
    res->factor = factor;
    res->limit = limit;

    if ((int32_t)factor <= 0) {
        /* 0x465C8C: jle 0x465E25, no loop, no stack-slot write, no reg change */
        res->case_id = 0;
        return 1;
    }
    if ((int32_t)(h - 1u) <= 1) {
        /* 0x465C96: jle 0x465E1A; only [esp+0x1C] decremented to 0, regs unchanged */
        res->case_id = 1;
        res->outer = factor;
        res->slot1c = 0u;
        res->write_mask = 1u << 3;
        return 1;
    }
    if ((int32_t)limit <= 4) {
        /* pixel loop never entered: row loop still runs; regs/slots as lifted */
        uint32_t slot10 = T + 8u + 4u * (h - 2u);
        res->case_id = 2;
        res->outer = factor;
        res->row = (uint64_t)factor * (uint64_t)(h - 2u);
        res->pix = 0ull;
        res->slot10 = slot10;
        res->slot14 = 4u;
        res->slot18 = 0u;
        res->slot1c = 0u;
        res->write_mask = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 5);
        res->reg_eax = limit;
        res->reg_ecx = slot10;
        res->reg_edx = T;
        res->reg_ebx = h - 2u;
        res->reg_ebp = 4u;
        res->reg_esi = obj;
        res->reg_edi = h - 1u;
        return 1;
    }
    /* full main loop: w > 2, h > 2, factor > 0 */
    if (w > 65536u || h > 65536u) return 0;
    rowbytes = (size_t)w * 4u;
    if ((uint64_t)rowbytes * (uint64_t)h > (uint64_t)(128ull << 20)) return 0;
    rows = (uint8_t **)malloc(sizeof(uint8_t *) * (size_t)h);
    if (rows == NULL) return 0;
    for (r = 0u; r < h; ++r) {
        uint32_t rva = b04_read32(T + r * 4u);
        if (rva > 0xFFFFFFFFu - (uint32_t)rowbytes) { free(rows); return 0; }
        if (b04_range_name(rva, rowbytes, NULL) == NULL) { free(rows); return 0; }
#if defined(__SWITCH__) && defined(B04_GPU)
        b04_t15_check_span_va(rva, (uint32_t)rowbytes, T15_SYNC_BLUR);
        b04_t15_bump_gen_va(rva, (uint32_t)rowbytes);
#endif
        rows[r] = b04_mem_ptr(rva, rowbytes);
        if (rows[r] == NULL) { free(rows); return 0; }
    }

    for (pass = 0u; pass < factor; ++pass) {
        for (r = 0u; r + 2u < h; ++r) {
            uint8_t *A = rows[r];
            uint8_t *B = rows[r + 1u];
            uint8_t *C = rows[r + 2u];
            for (x = 4u; x < limit; x += 4u) {
                uint32_t Am4 = A[x - 4u], Am3 = A[x - 3u], Am2 = A[x - 2u], Am1 = A[x - 1u];
                uint32_t A0 = A[x], A1 = A[x + 1u], A2 = A[x + 2u], A3 = A[x + 3u];
                uint32_t Ap4 = A[x + 4u], Ap5 = A[x + 5u], Ap6 = A[x + 6u], Ap7 = A[x + 7u];
                uint32_t Bm4 = B[x - 4u], Bm3 = B[x - 3u], Bm2 = B[x - 2u], Bm1 = B[x - 1u];
                uint32_t B0 = B[x], B1 = B[x + 1u], B2 = B[x + 2u], B3 = B[x + 3u];
                uint32_t Bp4 = B[x + 4u], Bp5 = B[x + 5u], Bp6 = B[x + 6u], Bp7 = B[x + 7u];
                uint32_t Cm4 = C[x - 4u], Cm3 = C[x - 3u], Cm2 = C[x - 2u], Cm1 = C[x - 1u];
                uint32_t C0 = C[x], C1 = C[x + 1u], C2 = C[x + 2u], C3 = C[x + 3u];
                uint32_t Cp4 = C[x + 4u], Cp5 = C[x + 5u], Cp6 = C[x + 6u], Cp7 = C[x + 7u];
                uint32_t s0 = Am4 + A0 + Ap4 + Bm4 + B0 + Bp4 + Cm4 + C0 + Cp4;
                uint32_t s1 = Am3 + A1 + Ap5 + Bm3 + B1 + Bp5 + Cm3 + C1 + Cp5;
                uint32_t s2 = Am2 + A2 + Ap6 + Bm2 + B2 + Bp6 + Cm2 + C2 + Cp6;
                uint32_t s3 = Am1 + A3 + Ap7 + Bm1 + B3 + Bp7 + Cm1 + C3 + Cp7;
                uint32_t q0 = t04s_div9(s0);
                uint32_t q1 = t04s_div9(s1);
                uint32_t q2 = t04s_div9(s2);
                uint32_t q3 = t04s_div9(s3);
                uint32_t packed = (q3 << 24) | (q2 << 16) | (q1 << 8) | q0;
                /* lifted ebx / [esp+0x20] at loop exit = these two partial sums
                 * of the last pixel, computed from pre-store bytes */
                last_ebx = Bm4 + Bp4 + Am4 + Ap4 + B0 + A0;
                last_sum20 = Bp5 + Bm3 + B1 + Ap5 + Am3 + A1;
                memcpy(B + x, &packed, 4u);
            }
        }
    }
    free(rows);
    res->case_id = 3;
    res->outer = factor;
    res->row = (uint64_t)factor * (uint64_t)(h - 2u);
    res->pix = res->row * (uint64_t)(w - 2u);
    res->slot10 = T + 8u + 4u * (h - 2u);
    res->slot14 = limit;
    res->slot18 = 0u;
    res->slot1c = 0u;
    res->slot20 = last_sum20;
    res->write_mask = (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5);
    res->reg_eax = limit;
    res->reg_ecx = res->slot10;
    res->reg_edx = T;
    res->reg_ebx = last_ebx;
    res->reg_ebp = limit;
    res->reg_esi = obj;
    res->reg_edi = h - 1u;
    return 1;
}

/* ---- verify snapshot helpers ----------------------------------------- */

static void t04s_snap_stack(uint32_t sp, uint32_t out[8])
{
    int i;
    for (i = 0; i < 8; ++i) out[i] = b04_read32(sp + 0x10u + (uint32_t)i * 4u);
}

static void t04s_write_stack(uint32_t sp, const uint32_t in[8])
{
    int i;
    for (i = 0; i < 8; ++i) b04_write32(sp + 0x10u + (uint32_t)i * 4u, in[i]);
}

static void t04s_snap_regs(uint32_t out[8])
{
    out[0] = g_eax; out[1] = g_ecx; out[2] = g_edx; out[3] = g_ebx;
    out[4] = g_esp; out[5] = g_ebp; out[6] = g_esi; out[7] = g_edi;
}

static void t04s_restore_regs(const uint32_t in[8])
{
    g_eax = in[0]; g_ecx = in[1]; g_edx = in[2]; g_ebx = in[3];
    g_esp = in[4]; g_ebp = in[5]; g_esi = in[6]; g_edi = in[7];
}

static void t04s_verify_free(T04SVerify *v)
{
    free(v->row_va); free(v->row_ptr); free(v->pre_buf); free(v->post_buf);
    free(v->pre_tarr); free(v->post_tarr);
    memset(v, 0, sizeof *v);
}

void b04_t04s_verify_pre(uint32_t obj, uint32_t factor)
{
    int tid;
    T04SVerify *v;
    uint32_t w, h, T, r;
    size_t rowbytes, total;
    char line[256];
    if (!b04_t04s_gate || b04_t04s_mode != T04S_MODE_VERIFY) return;
    tid = t04s_tid();
    v = &t04s_verify[tid];
    if (v->pending) t04s_verify_free(v);
    memset(v, 0, sizeof *v);
    if (b04_mem_bookkeeping) {
        snprintf(line, sizeof line, "T04S_VERIFY tid=%d status=declined_bookkeeping", tid);
        b04_t04_line(line);
        return;
    }
    if (b04_range_name(obj, 0x38u, NULL) == NULL) return;
    w = b04_read32(obj + 8u);
    h = b04_read32(obj + 0xCu);
    T = b04_read32(obj + 0x2Cu);
    v->tid = (uint32_t)tid;
    v->obj = obj;
    v->factor = factor;
    v->w = w;
    v->h = h;
    v->T = T;
    rowbytes = (size_t)w * 4u;
    total = rowbytes * (size_t)h;
    v->rowbytes = rowbytes;
    v->total_bytes = total;
    for (r = 0u; r < 14u; ++r) v->pre_obj[r] = b04_read32(obj + r * 4u);
    t04s_snap_stack(g_esp, v->pre_stack);
    t04s_snap_regs(v->pre_regs);
    v->simple = ((int32_t)factor <= 0 || (int32_t)(h - 1u) <= 1 || (int32_t)(w * 4u - 4u) <= 4) ? 1u : 0u;
    if (v->simple == 0u) {
        if (w > 65536u || h > 65536u || total > (size_t)(64ull << 20)) {
            snprintf(line, sizeof line, "T04S_VERIFY tid=%d status=declined_size w=%u h=%u total=%llu",
                     tid, w, h, (unsigned long long)total);
            b04_t04_line(line);
            t04s_verify_free(v);
            return;
        }
        v->row_va = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)h);
        v->row_ptr = (uint8_t **)malloc(sizeof(uint8_t *) * (size_t)h);
        v->pre_buf = (uint8_t *)malloc(total);
        v->post_buf = (uint8_t *)malloc(total);
        v->pre_tarr = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)h);
        v->post_tarr = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)h);
        if (v->row_va == NULL || v->row_ptr == NULL || v->pre_buf == NULL ||
            v->post_buf == NULL || v->pre_tarr == NULL || v->post_tarr == NULL) {
            snprintf(line, sizeof line, "T04S_VERIFY tid=%d status=declined_alloc", tid);
            b04_t04_line(line);
            t04s_verify_free(v);
            return;
        }
        for (r = 0u; r < h; ++r) {
            uint32_t rva = b04_read32(T + r * 4u);
            v->row_va[r] = rva;
            v->pre_tarr[r] = rva;
            if (rva > 0xFFFFFFFFu - (uint32_t)rowbytes ||
                b04_range_name(rva, rowbytes, NULL) == NULL) {
                snprintf(line, sizeof line,
                         "T04S_VERIFY tid=%d status=declined_row r=%u rva=%08x rowbytes=%llu",
                         tid, r, rva, (unsigned long long)rowbytes);
                b04_t04_line(line);
                t04s_verify_free(v);
                return;
            }
            v->row_ptr[r] = b04_mem_ptr(rva, rowbytes);
            if (v->row_ptr[r] == NULL) {
                t04s_verify_free(v);
                return;
            }
            memcpy(v->pre_buf + (size_t)r * rowbytes, v->row_ptr[r], rowbytes);
        }
    }
    v->pending = 1;
    snprintf(line, sizeof line,
             "T04S_VERIFY_PRE tid=%d obj=%08x factor=%u w=%u h=%u rowbytes=%llu bytes=%llu simple=%u",
             tid, obj, factor, w, h, (unsigned long long)rowbytes,
             (unsigned long long)(v->simple ? 0ull : total), (unsigned)v->simple);
    b04_t04_line(line);
}

/* Called at 0x465E25 (after the lifted main loop and after sec_end(MAINLOOP)):
 * snapshots lifted-post, restores pre-state, runs native C, compares all
 * output bytes + stack slots + registers, logs, then restores lifted-post so
 * the game continues on exactly the lifted result. */
void b04_t04s_verify_run(void)
{
    int tid;
    T04SVerify *v;
    T04SCall *c;
    T04SNativeRes res;
    int ok;
    uint32_t r, i;
    uint64_t bufdiff = 0ull, stackdiff = 0ull, regdiff = 0ull, objdiff = 0ull, tarrdiff = 0ull;
    uint32_t nat_regs[8];
    uint32_t nat_stack[8];
    char line[320];
    int base_ok = 1;
    if (!b04_t04s_gate || b04_t04s_mode != T04S_MODE_VERIFY) return;
    tid = t04s_tid();
    v = &t04s_verify[tid];
    if (!v->pending) return;
    c = &t04s_call[tid];

    /* capture post-lifted state */
    for (i = 0u; i < 14u; ++i) v->post_obj[i] = b04_read32(v->obj + i * 4u);
    t04s_snap_stack(g_esp, v->post_stack);
    t04s_snap_regs(v->post_regs);
    if (v->simple == 0u) {
        for (r = 0u; r < v->h; ++r) {
            memcpy(v->post_buf + (size_t)r * v->rowbytes, v->row_ptr[r], v->rowbytes);
            v->post_tarr[r] = b04_read32(v->T + r * 4u);
        }
    }

    /* restore pre-mainloop state */
    t04s_restore_regs(v->pre_regs);
    t04s_write_stack(g_esp, v->pre_stack);
    if (v->simple == 0u) {
        for (r = 0u; r < v->h; ++r) {
            memcpy(v->row_ptr[r], v->pre_buf + (size_t)r * v->rowbytes, v->rowbytes);
        }
    }

    /* run the native-C equivalent on the identical pre-state */
    ok = t04s_native_run(v->obj, v->factor, &res);
    if (ok) t04s_apply_native(g_esp, &res);
    t04s_snap_regs(nat_regs);
    t04s_snap_stack(g_esp, nat_stack);
    if (!ok) base_ok = 0;

    if (ok) {
        for (i = 0u; i < 8u; ++i) {
            if (nat_stack[i] != v->post_stack[i]) ++stackdiff;
            if (nat_regs[i] != v->post_regs[i]) ++regdiff;
        }
        for (i = 0u; i < 14u; ++i) {
            if (b04_read32(v->obj + i * 4u) != v->post_obj[i]) ++objdiff;
        }
        if (v->simple == 0u) {
            for (r = 0u; r < v->h; ++r) {
                const uint8_t *a = v->row_ptr[r];
                const uint8_t *b = v->post_buf + (size_t)r * v->rowbytes;
                size_t n;
                for (n = 0u; n < v->rowbytes; ++n) {
                    if (a[n] != b[n]) ++bufdiff;
                }
                if (b04_read32(v->T + r * 4u) != v->post_tarr[r]) ++tarrdiff;
            }
        }
    }

    snprintf(line, sizeof line,
             "T04S_VERIFY tid=%u obj=%08x factor=%u w=%u h=%u simple=%u native_case=%d ok=%d "
             "bytes=%llu buf_diffs=%llu stack_diffs=%llu reg_diffs=%llu obj_diffs=%llu tarr_diffs=%llu",
             tid, v->obj, v->factor, v->w, v->h, (unsigned)v->simple,
             ok ? res.case_id : -1, ok,
             (unsigned long long)(v->simple ? 0ull : v->total_bytes),
             (unsigned long long)bufdiff, (unsigned long long)stackdiff,
             (unsigned long long)regdiff, (unsigned long long)objdiff,
             (unsigned long long)tarrdiff);
    b04_t04_line(line);

    /* restore the lifted-post state so the game continues unchanged */
    t04s_restore_regs(v->post_regs);
    t04s_write_stack(g_esp, v->post_stack);
    if (v->simple == 0u) {
        for (r = 0u; r < v->h; ++r) {
            memcpy(v->row_ptr[r], v->post_buf + (size_t)r * v->rowbytes, v->rowbytes);
        }
    }

    if (c->active) {
        c->verify_runs += 1u;
        c->verify_bytes += (uint64_t)(v->simple ? 0ull : v->total_bytes);
        if (ok && base_ok && bufdiff == 0ull && stackdiff == 0ull && regdiff == 0ull &&
            objdiff == 0ull && tarrdiff == 0ull) {
            c->verify_ok += 1u;
        } else {
            c->verify_bad += 1u;
        }
        c->verify_buf_diffs += bufdiff;
        c->verify_stack_diffs += stackdiff;
        c->verify_reg_diffs += regdiff;
        c->verify_obj_diffs += objdiff;
        c->verify_tarr_diffs += tarrdiff;
    }
    t04s_verify_free(v);
}

int b04_t04s_main_hook(uint32_t obj, uint32_t factor)
{
    int tid;
    T04SCall *c;
    T04SNativeRes res;
    int ok;
    uint64_t t0, dt;
    if (!b04_t04s_gate) return 0;
    if (b04_t04s_mode == T04S_MODE_VERIFY) {
        b04_t04s_verify_pre(obj, factor);
        return 0;
    }
    if (b04_t04s_mode != T04S_MODE_NATIVE) return 0;
    tid = t04s_tid();
    c = &t04s_call[tid];
    t04s_native_local_ebp_valid[tid] = 0;
    t0 = b04_p2_now_us();
    ok = t04s_native_run(obj, factor, &res);
    if (!ok) {
        if (c->active) {
            c->native_calls += 1u;
            c->native_declined += 1u;
        }
        return 0;
    }
    t04s_apply_native(g_esp, &res);
    if (res.case_id == 2 || res.case_id == 3) {
        t04s_native_local_ebp[tid] = res.reg_ebp;
        t04s_native_local_ebp_valid[tid] = 1;
    }
    dt = b04_p2_now_us() - t0;
    if (c->active) {
        c->native_calls += 1u;
        c->native_ok += 1u;
        c->native_us += dt;
        c->native_case = (uint32_t)res.case_id;
        c->native_w = res.w;
        c->native_h = res.h;
        c->native_factor = res.factor;
        c->native_outer = res.outer;
        c->native_row = res.row;
        c->native_pix = res.pix;
    }
    return 1;
}

int b04_t04s_local_ebp_valid(void)
{
    return t04s_native_local_ebp_valid[t04s_tid()];
}

uint32_t b04_t04s_local_ebp(void)
{
    return t04s_native_local_ebp[t04s_tid()];
}

void b04_t04s_main_end_hook(void)
{
    if (!b04_t04s_gate) return;
    b04_t04s_sec_end(T04S_S_MAINLOOP);
    if (b04_t04s_mode == T04S_MODE_VERIFY) b04_t04s_verify_run();
    b04_t04s_sec_begin(T04S_S_POST);
}

/* ---- per-call leave and window dump ---------------------------------- */

void b04_t04s_leave(void)
{
    int tid, sec;
    T04SCall *c;
    T04SSum *s;
    uint64_t now, total, top_sum, residual;
    T04SCallRec rec;
    if (!b04_t04s_gate) return;
    tid = t04s_tid();
    c = &t04s_call[tid];
    if (!c->active) return;
    now = b04_p2_now_us();
    while (c->depth > 0) t04s_close_top(tid, now, 1);
    total = now > c->t0 ? now - c->t0 : 0ull;
    top_sum = 0ull;
    for (sec = 0; sec < (int)T04S_S_COUNT; ++sec) top_sum += c->sec_top_incl_us[sec];
    residual = total > top_sum ? total - top_sum : 0ull;
    if (t04s_verify[tid].pending) {
        t04s_sum[tid].verify_bad += 1u;
        t04s_verify_free(&t04s_verify[tid]);
    }
    memset(&rec, 0, sizeof rec);
    rec.seq = ++t04s_seq_counter;
    rec.tid = (uint32_t)tid;
    rec.a1 = c->a1;
    rec.a2 = c->a2;
    rec.total_us = total;
    rec.residual_us = residual;
    rec.w = c->w; rec.h = c->h; rec.factor = c->factor;
    rec.cache34 = c->cache34; rec.arg2stored = c->arg2stored;
    for (sec = 0; sec < (int)T04S_S_COUNT; ++sec) {
        rec.sec_hits[sec] = c->sec_hits[sec];
        rec.sec_incl_us[sec] = c->sec_incl_us[sec];
        rec.sec_excl_us[sec] = c->sec_excl_us[sec];
    }
    rec.outer_iters = c->outer_iters;
    rec.row_iters = c->row_iters;
    rec.post_row_hits = c->post_row_hits;
    rec.post_col_hits = c->post_col_hits;
    rec.native_us = c->native_us;
    rec.native_ok = c->native_ok != 0ull ? 1u : 0u;
    rec.native_case = c->native_case;
    rec.native_w = c->native_w; rec.native_h = c->native_h; rec.native_factor = c->native_factor;
    rec.native_outer = c->native_outer; rec.native_row = c->native_row; rec.native_pix = c->native_pix;
    rec.verify_runs = c->verify_runs; rec.verify_ok = c->verify_ok; rec.verify_bad = c->verify_bad;
    rec.verify_bytes = c->verify_bytes;
    rec.verify_buf_diffs = c->verify_buf_diffs; rec.verify_stack_diffs = c->verify_stack_diffs;
    rec.verify_reg_diffs = c->verify_reg_diffs;
    rec.verify_obj_diffs = c->verify_obj_diffs; rec.verify_tarr_diffs = c->verify_tarr_diffs;

    s = &t04s_sum[tid];
    s->calls += 1ull;
    s->total_us += total;
    for (sec = 0; sec < (int)T04S_S_COUNT; ++sec) {
        s->sec_hits[sec] += c->sec_hits[sec];
        s->sec_incl_us[sec] += c->sec_incl_us[sec];
        s->sec_excl_us[sec] += c->sec_excl_us[sec];
    }
    s->outer_iters += c->outer_iters;
    s->row_iters += c->row_iters;
    s->post_row_hits += c->post_row_hits;
    s->post_col_hits += c->post_col_hits;
    s->native_calls += c->native_calls;
    s->native_ok += c->native_ok;
    s->native_declined += c->native_declined;
    s->native_us += c->native_us;
    s->verify_runs += c->verify_runs;
    s->verify_ok += c->verify_ok;
    s->verify_bad += c->verify_bad;
    s->verify_bytes += c->verify_bytes;
    s->verify_buf_diffs += c->verify_buf_diffs;
    s->verify_stack_diffs += c->verify_stack_diffs;
    s->verify_reg_diffs += c->verify_reg_diffs;
    s->verify_obj_diffs += c->verify_obj_diffs;
    s->verify_tarr_diffs += c->verify_tarr_diffs;

    if (!t04s_win_max_valid[tid] || total > t04s_win_max[tid].total_us) {
        t04s_win_max[tid] = rec;
        t04s_win_max_valid[tid] = 1;
    }
    c->active = 0;
}

static void t04s_access_line(const char *window, uint32_t tid, const T04SCallRec *r)
{
    char line[420];
    uint64_t pix, trans_per_pix = 49ull;
    uint64_t pix_trans, row_over, outer_over, post_trans, total_trans;
    uint64_t rowptr_reads, rowptr_min, rowptr_redundant;
    uint64_t byte_reads, byte_redundant;
    uint64_t stack_per_pix = 9ull;
    uint64_t stack_trans;
    uint64_t row_iters = r->native_ok ? r->native_row : r->row_iters;
    uint64_t outer_iters = r->native_ok ? r->native_outer : r->outer_iters;
    uint32_t w_eff = r->native_ok ? r->native_w : r->w;
    uint32_t h_eff = r->native_ok ? r->native_h : r->h;
    if (w_eff > 2u) {
        pix = r->native_ok ? r->native_pix : row_iters * (uint64_t)(w_eff - 2u);
        row_over = row_iters * 9ull;      /* 1 [CB0] + 3 [DFC] + 5 [E08] */
    } else {
        pix = 0ull;
        row_over = row_iters * 6ull;      /* 1 [CB0] + 5 [E08], [DFC] skipped */
    }
    outer_over = outer_iters * 7ull;      /* 1 [C92] + 2 [C9F] + 4 [E1A] */
    post_trans = r->post_row_hits * 8ull + r->post_col_hits * 8ull;
    pix_trans = pix * trans_per_pix;
    total_trans = pix_trans + row_over + outer_over + post_trans;
    rowptr_reads = pix * 3ull;
    rowptr_min = (uint64_t)h_eff;
    rowptr_redundant = rowptr_reads > rowptr_min ? rowptr_reads - rowptr_min : 0ull;
    byte_reads = pix * 36ull;
    /* read-only rows A and C: 12 reads/pixel vs 4*w bytes in the row;
       in-place row B: 4 of 12 reads/pixel repeat the previous iteration's
       still-unmodified bytes (upper bound of removable byte reads). */
    if (w_eff > 2u) {
        uint64_t per_row_pass = 2ull * (12ull * (uint64_t)(w_eff - 2u) - 4ull * (uint64_t)w_eff);
        uint64_t b_feedback = 4ull * (uint64_t)(w_eff - 2u);
        byte_redundant = row_iters * (per_row_pass > 0ull ? per_row_pass : 0ull);
        byte_redundant += row_iters * b_feedback;
    } else {
        byte_redundant = 0ull;
    }
    stack_trans = pix * stack_per_pix;
    snprintf(line, sizeof line,
             "T04S_ACCESS window=%s tid=%u pix_iters=%llu transl_per_pix=%llu "
             "total_guest_va_transl_est=%llu pix_trans=%llu mem8_byte_reads=%llu "
             "rowptr_table_reads=%llu rowptr_min=%llu rowptr_redundant=%llu "
             "stack_local_pix_trans=%llu byte_reads_redundant_upper=%llu row_over=%llu "
             "outer_over=%llu post_trans=%llu",
             window, tid, (unsigned long long)pix,
             (unsigned long long)trans_per_pix, (unsigned long long)total_trans,
             (unsigned long long)pix_trans, (unsigned long long)byte_reads,
             (unsigned long long)rowptr_reads, (unsigned long long)rowptr_min,
             (unsigned long long)rowptr_redundant, (unsigned long long)stack_trans,
             (unsigned long long)byte_redundant, (unsigned long long)row_over,
             (unsigned long long)outer_over, (unsigned long long)post_trans);
    b04_t04_line(line);
}

void b04_t04s_dump_window(const char *window)
{
    char line[400];
    int t, sec, any = 0;
    if (b04_t04s_mode == T04S_MODE_OFF && b04_t04s_gate == 0) return;
    for (t = 0; t < (int)T04S_THREADS; ++t) {
        T04SSum *s = &t04s_sum[t];
        T04SSum *b = &t04s_base[t];
        uint64_t dcalls = s->calls - b->calls;
        uint64_t dver = s->verify_runs - b->verify_runs;
        if (dcalls == 0ull && dver == 0ull && !t04s_win_max_valid[t]) continue;
        any = 1;
        {
            uint64_t ds_incl[T04S_S_COUNT], ds_excl[T04S_S_COUNT], ds_hits[T04S_S_COUNT];
            uint64_t total_us = 0ull;
            for (sec = 0; sec < (int)T04S_S_COUNT; ++sec) {
                ds_incl[sec] = s->sec_incl_us[sec] - b->sec_incl_us[sec];
                ds_excl[sec] = s->sec_excl_us[sec] - b->sec_excl_us[sec];
                ds_hits[sec] = s->sec_hits[sec] - b->sec_hits[sec];
            }
            /* residual from the window totals (longest call printed separately) */
            {
                uint64_t dtotal = s->total_us - b->total_us;
                total_us = dtotal;
            }
            snprintf(line, sizeof line,
                     "T04S_STATS window=%s tid=%d calls=%llu total_us=%llu "
                     "outer_iters=%llu row_iters=%llu post_row_hits=%llu post_col_hits=%llu "
                     "native_calls=%llu native_ok=%llu native_declined=%llu native_us=%llu "
                     "verify_runs=%llu verify_ok=%llu verify_bad=%llu",
                     window, t, (unsigned long long)dcalls, (unsigned long long)total_us,
                     (unsigned long long)(s->outer_iters - b->outer_iters),
                     (unsigned long long)(s->row_iters - b->row_iters),
                     (unsigned long long)(s->post_row_hits - b->post_row_hits),
                     (unsigned long long)(s->post_col_hits - b->post_col_hits),
                     (unsigned long long)(s->native_calls - b->native_calls),
                     (unsigned long long)(s->native_ok - b->native_ok),
                     (unsigned long long)(s->native_declined - b->native_declined),
                     (unsigned long long)(s->native_us - b->native_us),
                     (unsigned long long)dver,
                     (unsigned long long)(s->verify_ok - b->verify_ok),
                     (unsigned long long)(s->verify_bad - b->verify_bad));
            b04_t04_line(line);
            for (sec = 0; sec < (int)T04S_S_COUNT; ++sec) {
                if (ds_hits[sec] == 0ull && ds_incl[sec] == 0ull) continue;
                snprintf(line, sizeof line,
                         "T04S_SEC window=%s tid=%d sec=%s hits=%llu incl_us=%llu excl_us=%llu avg_us=%llu",
                         window, t, t04s_sec_names[sec],
                         (unsigned long long)ds_hits[sec],
                         (unsigned long long)ds_incl[sec],
                         (unsigned long long)ds_excl[sec],
                         ds_hits[sec] ? (unsigned long long)(ds_incl[sec] / ds_hits[sec]) : 0ull);
                b04_t04_line(line);
            }
            if (dver > 0ull) {
                snprintf(line, sizeof line,
                         "T04S_VERIFY_SUM window=%s tid=%d runs=%llu ok=%llu bad=%llu bytes=%llu "
                         "buf_diffs=%llu stack_diffs=%llu reg_diffs=%llu obj_diffs=%llu tarr_diffs=%llu",
                         window, t, (unsigned long long)dver,
                         (unsigned long long)(s->verify_ok - b->verify_ok),
                         (unsigned long long)(s->verify_bad - b->verify_bad),
                         (unsigned long long)(s->verify_bytes - b->verify_bytes),
                         (unsigned long long)(s->verify_buf_diffs - b->verify_buf_diffs),
                         (unsigned long long)(s->verify_stack_diffs - b->verify_stack_diffs),
                         (unsigned long long)(s->verify_reg_diffs - b->verify_reg_diffs),
                         (unsigned long long)(s->verify_obj_diffs - b->verify_obj_diffs),
                         (unsigned long long)(s->verify_tarr_diffs - b->verify_tarr_diffs));
                b04_t04_line(line);
            }
        }
        if (t04s_win_max_valid[t]) {
            const T04SCallRec *r = &t04s_win_max[t];
            uint64_t pix_est = r->row_iters * (uint64_t)(r->w > 2u ? r->w - 2u : 0u);
            snprintf(line, sizeof line,
                     "T04S_CALL window=%s tid=%d seq=%llu total_us=%llu residual_us=%llu "
                     "w=%u h=%u factor=%u arg1=%08x arg2=%08x cache34=%u arg2stored=%08x "
                     "outer_iters=%llu row_iters=%llu pix_iters_est=%llu "
                     "post_rows=%llu post_cols=%llu "
                     "icall_hits=%llu icall_us=%llu c465EA0_hits=%llu c465EA0_us=%llu "
                     "c464EA0_hits=%llu c464EA0_us=%llu c465770_hits=%llu c465770_us=%llu "
                     "mainloop_hits=%llu mainloop_us=%llu mainloop_excl_us=%llu "
                     "post_hits=%llu post_us=%llu post_excl_us=%llu "
                     "native_ok=%u native_case=%u native_us=%llu "
                     "verify_runs=%llu verify_ok=%llu verify_bad=%llu verify_bytes=%llu",
                     window, t, (unsigned long long)r->seq,
                     (unsigned long long)r->total_us, (unsigned long long)r->residual_us,
                     r->w, r->h, r->factor, r->a1, r->a2, r->cache34, r->arg2stored,
                     (unsigned long long)r->outer_iters, (unsigned long long)r->row_iters,
                     (unsigned long long)pix_est,
                     (unsigned long long)r->post_row_hits, (unsigned long long)r->post_col_hits,
                     (unsigned long long)r->sec_hits[T04S_S_ICALL],
                     (unsigned long long)r->sec_incl_us[T04S_S_ICALL],
                     (unsigned long long)r->sec_hits[T04S_S_465EA0],
                     (unsigned long long)r->sec_incl_us[T04S_S_465EA0],
                     (unsigned long long)r->sec_hits[T04S_S_464EA0],
                     (unsigned long long)r->sec_incl_us[T04S_S_464EA0],
                     (unsigned long long)r->sec_hits[T04S_S_465770],
                     (unsigned long long)r->sec_incl_us[T04S_S_465770],
                     (unsigned long long)r->sec_hits[T04S_S_MAINLOOP],
                     (unsigned long long)r->sec_incl_us[T04S_S_MAINLOOP],
                     (unsigned long long)r->sec_excl_us[T04S_S_MAINLOOP],
                     (unsigned long long)r->sec_hits[T04S_S_POST],
                     (unsigned long long)r->sec_incl_us[T04S_S_POST],
                     (unsigned long long)r->sec_excl_us[T04S_S_POST],
                     (unsigned)r->native_ok, (unsigned)r->native_case,
                     (unsigned long long)r->native_us,
                     (unsigned long long)r->verify_runs, (unsigned long long)r->verify_ok,
                     (unsigned long long)r->verify_bad, (unsigned long long)r->verify_bytes);
            b04_t04_line(line);
            if (r->native_ok) {
                snprintf(line, sizeof line,
                         "T04S_NATIVE window=%s tid=%d case=%u w=%u h=%u factor=%u "
                         "outer=%llu row=%llu pix=%llu us=%llu",
                         window, t, (unsigned)r->native_case, r->native_w, r->native_h,
                         r->native_factor, (unsigned long long)r->native_outer,
                         (unsigned long long)r->native_row, (unsigned long long)r->native_pix,
                         (unsigned long long)r->native_us);
                b04_t04_line(line);
            }
            if (r->sec_hits[T04S_S_MAINLOOP] != 0ull) {
                t04s_access_line(window, (uint32_t)t, r);
            }
        }
    }
    if (!any) {
        snprintf(line, sizeof line, "T04S_IDLE window=%s mode=%s gate=%d calls=%llu",
                 window, t04s_mode_name(b04_t04s_mode), b04_t04s_gate,
                 (unsigned long long)t04s_seq_counter);
        b04_t04_line(line);
    }
    for (t = 0; t < (int)T04S_THREADS; ++t) {
        memcpy(&t04s_base[t], &t04s_sum[t], sizeof(T04SSum));
        t04s_win_max_valid[t] = 0;
    }
}
