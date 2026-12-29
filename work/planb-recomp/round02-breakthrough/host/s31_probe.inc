/* Stage 31. Opt-in, low-disturbance diagnostic probe (Switch ARM64 only).
 * Default OFF.  Enable only with sdmc:/muramasa/b04-s31-trace.txt=1.
 *
 * Scope: b04_nat_worker_script_tokenize() only.  The "enter_0x438820" counts
 * are the tokenizer's dispatch into the original 0x438820 path, not all guest
 * calls into the script engine.  Time rows are recorded only for guest
 * thread 3 while the existing S11 gate is active/closed and the existing
 * S16 tracer supplies the boundary clock and nested self accounting.
 * No statement text is copied or emitted: rows contain only a coarse byte
 * class, byte length and a small FNV-1a keyword identifier.
 */
#ifndef B04_S31_PROBE_INC
#define B04_S31_PROBE_INC

#include <stdint.h>

#ifdef __SWITCH__

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    S31_MAX_TID = 10,
    S31_ROWS = 8192,
    S31_ATTR_473280 = 0,
    S31_ATTR_474920 = 1,
    S31_ATTR_N = 2
};
enum {
    S31_F_RETURNED16_FAILED = 1u,
    S31_F_CROSS_GATE = 2u,
    S31_F_INVALID_S16 = 4u,
    S31_F_GEN_CHANGED = 8u
};

typedef struct {
    uint32_t depth;
    uint32_t gate_index, gate_gen, gate_done0;
    uint64_t gate_start;
    uint32_t row_index, row_valid, seq;
    uint32_t syntax_kind, syntax_id, stmt_len;
    uint64_t start_tick, s16_covered0, s16_restarts0;
    uint64_t attr_n0[S31_ATTR_N], attr_t0[S31_ATTR_N];
} S31Ctx;

typedef struct {
    volatile uint32_t attempts, handled, enter, failed, reentrant;
    volatile uint32_t cross_gate, gen_changed, invalid_s16, no_gate, no_s16;
    volatile uint32_t drop_cap, drop_sealed, dispatch_seq;
    volatile uint64_t last_gate_start;
    volatile uint32_t gate_gen;
    volatile uint32_t attr_depth[S31_ATTR_N];
    volatile uint64_t attr_start[S31_ATTR_N];
    volatile uint64_t attr_n[S31_ATTR_N], attr_ticks[S31_ATTR_N];
    S31Ctx ctx;
} S31Thread;

typedef struct {
    volatile uint32_t pub;
    uint64_t gate_start;
    uint32_t gate_index, gate_gen, flags;
    uint32_t tid, seq, syntax_kind, syntax_id, stmt_len;
    uint32_t attr473280_n, attr474920_n;
    uint64_t call_start, call_end;
    uint64_t incl_ticks, child_s16_ticks, self_ticks;
    uint64_t attr473280_ticks;
} S31Row;

static int b04_s31_on;
static volatile uint32_t b04_s31_sealed;
static volatile uint32_t b04_s31_rows_reserved;
static volatile uint32_t b04_s31_dropped_cap;
static volatile uint32_t b04_s31_dropped_sealed;
static volatile uint32_t b04_s31_finish_done;
static volatile uint32_t b04_s31_finish_dup;
static S31Thread s31_threads[S31_MAX_TID];
/* Allocated only when the opt-in marker enables the probe.  Keeping this a
 * pointer removes the 8192-row resident array from the default build. */
static S31Row *s31_rows;

static inline void s31_add32(volatile uint32_t *p, uint32_t v)
{
    __atomic_add_fetch(p, v, __ATOMIC_RELAXED);
}
static inline uint32_t s31_ld32(const volatile uint32_t *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}
static inline uint64_t s31_ld64(const volatile uint64_t *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}
static inline int s31_tid_ok(unsigned tid)
{
    return tid == 3u || tid == 4u;
}

static void b04_s31_start(void)
{
    char buf[24] = {0};
    int on = 0;
    FILE *f = fopen("sdmc:/muramasa/b04-s31-trace.txt", "rb");
    if (f) {
        if (fgets(buf, sizeof(buf), f)) {
            buf[strcspn(buf, "\r\n \t")] = 0;
            on = (strcmp(buf, "1") == 0);
        }
        fclose(f);
    }
    if (on) {
        s31_rows = (S31Row *)calloc(S31_ROWS, sizeof(S31Row));
        if (!s31_rows) {
            b04_sw_evidence("S31_TRACE enabled=0 marker=b04-s31-trace.txt=1 "
                            "alloc_failed=8192_rows");
            on = 0;
        }
    }
    b04_s31_on = on;
    if (on) b04_sw_evidence("S31_TRACE enabled=1 marker=b04-s31-trace.txt=1 scope=tokenize_dispatch");
}

/* Coarse syntax shape only.  Never copy or print source bytes. */
static int s31_shape(uint32_t buf_va, uint32_t len, uint32_t *kind, uint32_t *id,
                     uint32_t *out_len)
{
    *kind = 0u;
    *id = 0u;
    *out_len = len;
    if (len == 0u) return 1;
    uint32_t n = len < 64u ? len : 64u;
    if (buf_va == 0u || !b04_range_name(buf_va, len, NULL)) {
        *kind = 15u;
        return 0;
    }
    const uint8_t *p = b04_mem8_ptr(buf_va);
    if (!p || b04_mem8_ptr(buf_va + n - 1u) != p + (n - 1u)) {
        *kind = 15u;
        return 0;
    }
    uint32_t i = 0u;
    while (i < n && (p[i] == 0x20u || p[i] == 0x09u || p[i] == 0x0Du ||
                     p[i] == 0x0Au || (p[i] == 0x81u && i + 1u < n && p[i + 1u] == 0x40u))) {
        if (p[i] == 0x81u) ++i;
        ++i;
    }
    if (i >= n) {
        *kind = 0u;
        return 1;
    }
    uint8_t c = p[i];
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '$')
        *kind = 1u; /* identifier / command prefix */
    else if (c >= '0' && c <= '9')
        *kind = 2u; /* numeric expression */
    else if (c == '"' || c == '\'')
        *kind = 3u; /* quoted string */
    else if (c == ';' || c == '{' || c == '}')
        *kind = 4u; /* separator / block */
    else if (c == '/' || c == '#')
        *kind = 5u; /* comment-like */
    else if (c >= 0x80u)
        *kind = 6u; /* multibyte lead / other */
    else
        *kind = 7u; /* punctuation / operator */

    uint32_t h = 2166136261u;
    uint32_t j = i;
    uint32_t hlen = 0u;
    while (j < n && hlen < 32u) {
        uint8_t b = p[j];
        if (b == 0x20u || b == 0x09u || b == 0x0Du || b == 0x0Au ||
            b == '=' || b == ';' || b == '(' || b == ')' || b == ',' ||
            b == '[' || b == ']' || b == '{' || b == '}') {
            if (j != i) break;
        }
        h ^= (uint32_t)b;
        h *= 16777619u;
        ++j;
        ++hlen;
    }
    *id = h;
    return 1;
}

static inline void b04_s31_attempt(unsigned tid)
{
    if (!b04_s31_on || !s31_tid_ok(tid)) return;
    s31_add32(&s31_threads[tid].attempts, 1u);
}
static inline void b04_s31_handled(unsigned tid)
{
    if (!b04_s31_on || !s31_tid_ok(tid)) return;
    s31_add32(&s31_threads[tid].handled, 1u);
}
static inline void b04_s31_returned16_failed(unsigned tid)
{
    if (!b04_s31_on || !s31_tid_ok(tid)) return;
    s31_add32(&s31_threads[tid].failed, 1u);
}

/* Called at the actual fallback entry (immediately before the original
 * 0x438820 ABI call).  The S16 span has already been opened by the original
 * caller; its begin/gate/covered values are reused without touching S16. */
static int b04_s31_dispatch_begin(unsigned tid, uint32_t buf_va, uint32_t stmt_len,
                                  S16Span span)
{
    if (!b04_s31_on || !s31_tid_ok(tid)) return 0;
    S31Thread *t = &s31_threads[tid];
    s31_add32(&t->enter, 1u);
    uint32_t seq = __atomic_add_fetch(&t->dispatch_seq, 1u, __ATOMIC_RELAXED);
    if (tid != 3u) return 0;

    if (!s16_groups) { s31_add32(&t->no_s16, 1u); return 0; }
    if (!s11_active || !span.begin) { s31_add32(&t->no_gate, 1u); return 0; }
    if (s11_active->start != span.gate) { s31_add32(&t->invalid_s16, 1u); return 0; }
    if (t->ctx.depth != 0u) { s31_add32(&t->reentrant, 1u); return 0; }

    uint32_t gi = (uint32_t)(s11_active - s11_gates);
    if (gi >= S11_GATE_CAP) { s31_add32(&t->invalid_s16, 1u); return 0; }

    uint32_t idx = __atomic_fetch_add(&b04_s31_rows_reserved, 1u, __ATOMIC_ACQ_REL);
    uint32_t row_valid = idx < S31_ROWS;
    if (!row_valid) {
        s31_add32(&b04_s31_dropped_cap, 1u);
        s31_add32(&t->drop_cap, 1u);
    }
    if (__atomic_load_n(&b04_s31_sealed, __ATOMIC_ACQUIRE)) {
        s31_add32(&b04_s31_dropped_sealed, 1u);
        s31_add32(&t->drop_sealed, 1u);
        return 0;
    }

    uint64_t last_gate = __atomic_load_n(&t->last_gate_start, __ATOMIC_RELAXED);
    if (last_gate != span.gate) {
        __atomic_store_n(&t->last_gate_start, span.gate, __ATOMIC_RELAXED);
        __atomic_add_fetch(&t->gate_gen, 1u, __ATOMIC_RELAXED);
    }
    uint32_t gen = __atomic_load_n(&t->gate_gen, __ATOMIC_RELAXED);
    if (!gen) gen = 1u;

    /* Read the guest statement bytes only for thread 3, inside an active
     * gate, when a row slot will actually be stored. */
    uint32_t sk = 0u, sid = 0u, slen = stmt_len;
    if (row_valid) (void)s31_shape(buf_va, stmt_len, &sk, &sid, &slen);

    S31Ctx *c = &t->ctx;
    memset(c, 0, sizeof(*c));
    c->depth = 1u;
    c->gate_index = gi;
    c->gate_gen = gen;
    c->gate_start = span.gate;
    c->gate_done0 = __atomic_load_n(&s11_done, __ATOMIC_RELAXED);
    c->row_index = row_valid ? idx : UINT32_MAX;
    c->row_valid = row_valid;
    c->seq = seq;
    c->syntax_kind = sk;
    c->syntax_id = sid;
    c->stmt_len = slen;
    c->start_tick = span.begin;
    c->s16_covered0 = span.covered;
    c->s16_restarts0 = __atomic_load_n(&s16_restarts, __ATOMIC_RELAXED);
    for (unsigned i = 0u; i < S31_ATTR_N; ++i) {
        c->attr_n0[i] = s31_ld64(&t->attr_n[i]);
        c->attr_t0[i] = s31_ld64(&t->attr_ticks[i]);
    }
    return 1;
}

/* Called after the original 0x438820 ABI call returned and before the
 * existing s23_end() for its S16 span.  The S16 group still contains only
 * nested child self time here, so child = covered - covered_at_begin. */
static void b04_s31_dispatch_end(unsigned tid, int returned16)
{
    if (!b04_s31_on || tid != 3u) return;
    S31Thread *t = &s31_threads[tid];
    S31Ctx *c = &t->ctx;
    if (c->depth != 1u) return;
    uint64_t end_tick = armGetSystemTick();
    uint64_t incl = end_tick >= c->start_tick ? end_tick - c->start_tick : 0ull;
    uint64_t child = 0ull, self = 0ull;
    uint32_t flags = returned16 ? 0u : S31_F_RETURNED16_FAILED;
    int same_gate = (s11_active && s16_groups &&
                     (uint32_t)(s11_active - s11_gates) == c->gate_index);
    if (!same_gate) {
        flags |= S31_F_CROSS_GATE;
    } else if (s11_active->start != c->gate_start ||
               __atomic_load_n(&s11_done, __ATOMIC_RELAXED) != c->gate_done0 ||
               __atomic_load_n(&s16_restarts, __ATOMIC_RELAXED) != c->s16_restarts0) {
        flags |= S31_F_GEN_CHANGED;
    } else {
        S16Group *g = s16_groups + c->gate_index;
        uint64_t cov = __atomic_load_n(&g->covered, __ATOMIC_RELAXED);
        if (cov < c->s16_covered0) {
            flags |= S31_F_INVALID_S16;
        } else {
            uint64_t nested = cov - c->s16_covered0;
            if (nested > incl || end_tick < c->start_tick) {
                flags |= S31_F_INVALID_S16;
            } else {
                child = nested;
                self = incl - child;
            }
        }
    }
    if (flags & S31_F_CROSS_GATE) s31_add32(&t->cross_gate, 1u);
    if (flags & S31_F_GEN_CHANGED) s31_add32(&t->gen_changed, 1u);
    if (flags & S31_F_INVALID_S16) s31_add32(&t->invalid_s16, 1u);

    uint64_t an[S31_ATTR_N], at[S31_ATTR_N];
    for (unsigned i = 0u; i < S31_ATTR_N; ++i) {
        uint64_t n = s31_ld64(&t->attr_n[i]);
        uint64_t k = s31_ld64(&t->attr_ticks[i]);
        an[i] = n >= c->attr_n0[i] ? n - c->attr_n0[i] : 0ull;
        at[i] = k >= c->attr_t0[i] ? k - c->attr_t0[i] : 0ull;
    }
    if (s31_rows && c->row_valid && c->row_index < S31_ROWS) {
        S31Row *r = &s31_rows[c->row_index];
        r->gate_index = c->gate_index;
        r->gate_gen = c->gate_gen;
        r->gate_start = c->gate_start;
        r->flags = flags;
        r->tid = tid;
        r->seq = c->seq;
        r->syntax_kind = c->syntax_kind;
        r->syntax_id = c->syntax_id;
        r->stmt_len = c->stmt_len;
        r->attr473280_n = (uint32_t)an[S31_ATTR_473280];
        r->attr474920_n = (uint32_t)an[S31_ATTR_474920];
        r->call_start = c->start_tick;
        r->call_end = end_tick;
        r->incl_ticks = incl;
        r->child_s16_ticks = child;
        r->self_ticks = self;
        r->attr473280_ticks = at[S31_ATTR_473280];
        __atomic_store_n(&r->pub, 1u, __ATOMIC_RELEASE);
    }
    c->depth = 0u;
}

/* Attribute wrappers are called only from the already-existing low-frequency
 * 0x473280 and 0x474920 hook wrappers in b04_probe.c. */
static void b04_s31_attr_enter(unsigned which)
{
    if (!b04_s31_on || which >= S31_ATTR_N) return;
    unsigned tid = (unsigned)b04_thread_id;
    if (!s31_tid_ok(tid)) return;
    S31Thread *t = &s31_threads[tid];
    if (!t->ctx.depth) return;
    __atomic_add_fetch(&t->attr_n[which], 1ull, __ATOMIC_RELAXED);
    uint32_t d = __atomic_fetch_add(&t->attr_depth[which], 1u, __ATOMIC_RELAXED);
    if (d == 0u && which == S31_ATTR_473280)
        __atomic_store_n(&t->attr_start[which], armGetSystemTick(), __ATOMIC_RELAXED);
}
static void b04_s31_attr_leave(unsigned which)
{
    if (!b04_s31_on || which >= S31_ATTR_N) return;
    unsigned tid = (unsigned)b04_thread_id;
    if (!s31_tid_ok(tid)) return;
    S31Thread *t = &s31_threads[tid];
    uint32_t d = __atomic_load_n(&t->attr_depth[which], __ATOMIC_RELAXED);
    if (!d) return;
    d = __atomic_sub_fetch(&t->attr_depth[which], 1u, __ATOMIC_RELAXED);
    if (d == 0u && which == S31_ATTR_473280) {
        uint64_t now = armGetSystemTick();
        uint64_t st = __atomic_load_n(&t->attr_start[which], __ATOMIC_RELAXED);
        if (now >= st) __atomic_add_fetch(&t->attr_ticks[which], now - st, __ATOMIC_RELAXED);
    }
}
static void b04_s31_attr_note(unsigned which)
{
    if (!b04_s31_on || which >= S31_ATTR_N) return;
    unsigned tid = (unsigned)b04_thread_id;
    if (!s31_tid_ok(tid)) return;
    S31Thread *t = &s31_threads[tid];
    if (!t->ctx.depth) return;
    __atomic_add_fetch(&t->attr_n[which], 1ull, __ATOMIC_RELAXED);
}

static void s31_finish_thread(unsigned tid, uint32_t *sum_drop_cap,
                              uint32_t *sum_drop_sealed)
{
    const S31Thread *t = &s31_threads[tid];
    uint32_t dc = s31_ld32(&t->drop_cap);
    uint32_t ds = s31_ld32(&t->drop_sealed);
    if (sum_drop_cap) *sum_drop_cap += dc;
    if (sum_drop_sealed) *sum_drop_sealed += ds;
    char line[512];
    snprintf(line, sizeof(line),
             "S31_DISPATCH tid=%u scope=tokenize_dispatch_not_all_guest_calls "
             "attempts=%u handled=%u enter_438820=%u returned16_failed=%u "
             "reentrant=%u cross_gate=%u gen_changed=%u invalid_s16=%u "
             "no_gate=%u no_s16=%u drop_cap=%u drop_sealed=%u",
             tid, s31_ld32(&t->attempts), s31_ld32(&t->handled),
             s31_ld32(&t->enter), s31_ld32(&t->failed),
             s31_ld32(&t->reentrant), s31_ld32(&t->cross_gate),
             s31_ld32(&t->gen_changed), s31_ld32(&t->invalid_s16),
             s31_ld32(&t->no_gate), s31_ld32(&t->no_s16), dc, ds);
    b04_sw_evidence(line);
    snprintf(line, sizeof(line),
             "S31_ATTR tid=%u attr473280_n=%llu attr473280_ticks=%llu attr474920_n=%llu",
             tid, (unsigned long long)s31_ld64(&t->attr_n[S31_ATTR_473280]),
             (unsigned long long)s31_ld64(&t->attr_ticks[S31_ATTR_473280]),
             (unsigned long long)s31_ld64(&t->attr_n[S31_ATTR_474920]));
    b04_sw_evidence(line);
}

/* Real route endpoint (called next to s29_finish).  Writes the fixed row table
 * once, never per frame.  Any unfinished, dropped, excluded or reentrant item
 * makes complete=0; no claim of full coverage is emitted on loss. */
static void b04_s31_finish(void)
{
    if (!b04_s31_on) return;
    if (__atomic_exchange_n(&b04_s31_finish_done, 1u, __ATOMIC_ACQ_REL)) {
        s31_add32(&b04_s31_finish_dup, 1u);
        return;
    }
    __atomic_store_n(&b04_s31_sealed, 1u, __ATOMIC_RELEASE);

    uint32_t emitted = 0u, pending = 0u;
    int file_ok = 0;
    FILE *f = fopen("sdmc:/muramasa/b04-s31-eval.csv", "wx");
    if (f) {
        file_ok = 1;
        if (fputs("gate_index,gate_gen,gate_start,call_start,call_end,tid,seq,"
                  "syntax_kind,syntax_id,stmt_len,flags,incl_ticks,child_s16_ticks,"
                  "self_ticks,attr473280_n,attr473280_ticks,attr474920_n\n", f) < 0)
            file_ok = 0;
    }
    uint32_t reserved = __atomic_load_n(&b04_s31_rows_reserved, __ATOMIC_ACQUIRE);
    uint32_t scan = reserved < S31_ROWS ? reserved : S31_ROWS;
    for (uint32_t i = 0u; i < scan; ++i) {
        S31Row *r = &s31_rows[i];
        if (__atomic_load_n(&r->pub, __ATOMIC_ACQUIRE) != 1u) {
            ++pending;
            continue;
        }
        ++emitted;
        if (f && file_ok) {
            int n = fprintf(f,
                "%u,%u,%llu,%llu,%llu,%u,%u,%u,%u,%u,%u,%llu,%llu,%llu,%u,%llu,%u\n",
                r->gate_index, r->gate_gen, (unsigned long long)r->gate_start,
                (unsigned long long)r->call_start, (unsigned long long)r->call_end,
                r->tid, r->seq, r->syntax_kind, r->syntax_id, r->stmt_len,
                r->flags, (unsigned long long)r->incl_ticks,
                (unsigned long long)r->child_s16_ticks,
                (unsigned long long)r->self_ticks,
                r->attr473280_n, (unsigned long long)r->attr473280_ticks,
                r->attr474920_n);
            if (n < 0) file_ok = 0;
        }
    }
    if (f) {
        if (ferror(f)) file_ok = 0;
        if (fclose(f)) file_ok = 0;
    }
    uint32_t drop_cap = __atomic_load_n(&b04_s31_dropped_cap, __ATOMIC_ACQUIRE);
    uint32_t drop_sealed = __atomic_load_n(&b04_s31_dropped_sealed, __ATOMIC_ACQUIRE);
    uint32_t finish_dup = __atomic_load_n(&b04_s31_finish_dup, __ATOMIC_ACQUIRE);

    uint32_t t3 = 3u, t4 = 4u;
    s31_finish_thread(t3, NULL, NULL);
    s31_finish_thread(t4, NULL, NULL);
    const S31Thread *a = &s31_threads[3];
    uint32_t reent = s31_ld32(&a->reentrant);
    uint32_t cross = s31_ld32(&a->cross_gate);
    uint32_t gen = s31_ld32(&a->gen_changed);
    uint32_t invalid = s31_ld32(&a->invalid_s16);
    uint32_t no_gate = s31_ld32(&a->no_gate);
    uint32_t no_s16 = s31_ld32(&a->no_s16);
    int base_ok = file_ok && !drop_cap && !drop_sealed && !pending &&
                  !finish_dup && !reent && !cross && !gen && !invalid;
    int complete = base_ok && !no_gate && !no_s16;
    int gate_only_complete = base_ok && !no_s16;
    char line[280];
    snprintf(line, sizeof(line),
             "S31_EVAL rows=%u reserved=%u dropped_cap=%u dropped_sealed=%u "
             "pending=%u finish_dup=%u ok=%d complete=%d gate_only_complete=%d",
             emitted, reserved, drop_cap, drop_sealed, pending, finish_dup,
             file_ok, complete, gate_only_complete);
    b04_sw_evidence(line);
}

#else

static inline void b04_s31_start(void) { }
static inline void b04_s31_finish(void) { }
static inline void b04_s31_attempt(unsigned tid) { (void)tid; }
static inline void b04_s31_handled(unsigned tid) { (void)tid; }
static inline void b04_s31_returned16_failed(unsigned tid) { (void)tid; }
static inline int b04_s31_dispatch_begin(unsigned tid, uint32_t buf_va,
                                         uint32_t stmt_len, S16Span span)
{
    (void)tid; (void)buf_va; (void)stmt_len; (void)span;
    return 0;
}
static inline void b04_s31_dispatch_end(unsigned tid, int returned16)
{ (void)tid; (void)returned16; }
static inline void b04_s31_attr_enter(unsigned which) { (void)which; }
static inline void b04_s31_attr_leave(unsigned which) { (void)which; }
static inline void b04_s31_attr_note(unsigned which) { (void)which; }

#endif

#endif /* B04_S31_PROBE_INC */
