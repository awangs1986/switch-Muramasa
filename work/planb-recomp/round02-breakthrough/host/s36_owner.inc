/* Stage 36 owner probe (02).  Opt-in, Switch-only.  Only tid 3 allocates one
 * bounded record array; only hits inside the S11 gate create rows.  Zero-ms
 * polls are aggregated per gate without reading clocks or creating rows.
 * Hot path: no I/O, no allocation, no lock waits.  Export only at exit after
 * sealing and draining short active writers.  See host/s36_owner.h. */
#if defined(__SWITCH__) && !defined(B04_T14_ACCESS) && !defined(B04_T14_COST)

#include "host/s36_owner.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    volatile uint32_t reserved, published;
    volatile uint32_t dropped, bad_clock, reentry, overflow, cpu_unavail, cross_gate, no_gate;
    uint32_t depth;
    S36Frame stack[S36_STACK];
    uint32_t seq;
} S36Thread;

typedef struct {
    uint64_t start, end;
    uint32_t epoch, closed, used, rows_used;
    uint64_t incl_wall[S36_K_N], self_wall[S36_K_N];
    uint64_t incl_cpu[S36_K_N], self_cpu[S36_K_N];
    uint64_t calls[S36_K_N], cpu_unavail[S36_K_N];
    uint64_t wait_class[S36_W_N];
    uint64_t poll_wso, poll_wmo;
    uint64_t poll_result[S36_W_N];
} S36Gate;

typedef struct {
    int outermost;
    int in_gate;
    uint32_t gate_epoch;
    uint64_t gate_start;
    uint32_t outer_seq;
} S36ParseInfo;

static unsigned s36_owner_mode; /* 0 off, 1 owner, 2 full */
static int s36_owner_started, s36_owner_finished;
static volatile uint32_t s36_owner_sealed;
static volatile uint32_t s36_active_writers;
static S36Record *s36_rings[S36_TIDS];
static S36Thread s36_threads[S36_TIDS];
static S36Gate s36_gates[S36_GATE_CAP];
static uint32_t s36_gate_count;
static volatile uint32_t s36_gate_active;
static volatile uint32_t s36_gate_epoch;
static volatile uint64_t s36_gate_start;
static volatile uint32_t s36_outer_seq_counter;
static volatile uint32_t s36_cfg_opened;
static volatile uint32_t s36_dropped_sealed;

static uint32_t s36_parse_depth;
static uint32_t s36_parse_outer_seq;
static uint32_t s36_parse_gate_epoch;
static uint32_t s36_parse_path_result;
static uint32_t s36_parse_path_seen;
static S36Token s36_parse_token;
static uint32_t s36_active_outer_seq[S36_TIDS];

#ifdef S36_OWNER_HOST_TEST
static uint64_t s36_test_wall, s36_test_cpu;
static int s36_test_cpu_ok;
static unsigned s36_test_marker;
static uint64_t s36_test_wall_reads, s36_test_cpu_reads;
#endif

static inline void s36_add32(volatile uint32_t *p, uint32_t v)
{
    __atomic_add_fetch(p, v, __ATOMIC_RELAXED);
}

static inline int s36_writer_begin(void)
{
    if (__atomic_load_n(&s36_owner_sealed, __ATOMIC_SEQ_CST)) return 0;
    __atomic_add_fetch(&s36_active_writers, 1u, __ATOMIC_SEQ_CST);
    if (!__atomic_load_n(&s36_owner_sealed, __ATOMIC_SEQ_CST)) return 1;
    __atomic_sub_fetch(&s36_active_writers, 1u, __ATOMIC_SEQ_CST);
    return 0;
}

static inline void s36_writer_end(void)
{
    __atomic_sub_fetch(&s36_active_writers, 1u, __ATOMIC_SEQ_CST);
}

static inline uint64_t s36_wall_now(void)
{
#ifdef S36_OWNER_HOST_TEST
    s36_test_wall_reads++;
    return s36_test_wall;
#else
    return armGetSystemTick();
#endif
}

static inline int s36_cpu_now(uint64_t *out)
{
    if (out) *out = 0;
#ifdef S36_OWNER_HOST_TEST
    s36_test_cpu_reads++;
    if (!s36_test_cpu_ok || out == NULL) return 0;
    *out = s36_test_cpu;
    return 1;
#else
    return b04_t04r_thread_tick(out);
#endif
}

static inline int s36_owner_enabled(void) { return s36_owner_mode != 0u; }
static inline int s36_owner_is_full(void) { return s36_owner_mode == 2u; }
static inline int s36_owner_gate_active(void) { return s36_gate_active != 0u; }
static inline uint32_t s36_owner_parse_depth_get(void) { return s36_parse_depth; }

static void s36_owner_marker_log(const char *line)
{
#ifndef S36_OWNER_HOST_TEST
    b04_sw_evidence(line);
#else
    (void)line;
#endif
}

static uint32_t s36_wait_class(uint32_t ret, uint32_t ms)
{
    if (ret == 0xFFFFFFFFu) return S36_W_FAILED;
    if (ret == 0x102u) return ms == 0u ? S36_W_REQ_TIMEOUT : S36_W_TIMEOUT;
    if (ret < 64u || (ret >= 0x80u && ret <= 0xBFu)) return S36_W_SATISFIED;
    return S36_W_INDETERMINATE;
}

static void s36_owner_start(void)
{
    if (s36_owner_started) return;
    s36_owner_started = 1;
    s36_owner_mode = 0u;
#ifdef S36_OWNER_HOST_TEST
    s36_owner_mode = s36_test_marker;
#else
    {
        char buf[24] = {0};
        FILE *f = fopen("sdmc:/muramasa/b04-s36.txt", "rb");
        if (f) {
            if (fgets(buf, sizeof(buf), f)) buf[strcspn(buf, "\r\n \t")] = 0;
            fclose(f);
        }
        if (strcmp(buf, "owner") == 0) s36_owner_mode = 1u;
        else if (strcmp(buf, "full") == 0) s36_owner_mode = 2u;
    }
#endif
    if (s36_owner_mode == 0u) return;
    memset(s36_threads, 0, sizeof(s36_threads));
    memset(s36_gates, 0, sizeof(s36_gates));
    s36_parse_depth = 0u;
    s36_parse_token.valid = 0u;
    s36_gate_count = 0u;
    s36_gate_active = 0u;
    s36_gate_epoch = 0u;
    s36_gate_start = 0u;
    s36_outer_seq_counter = 0u;
    s36_cfg_opened = 0u;
    s36_dropped_sealed = 0u;
    s36_active_writers = 0u;
    __atomic_store_n(&s36_owner_sealed, 0u, __ATOMIC_RELEASE);
    memset(s36_active_outer_seq, 0, sizeof(s36_active_outer_seq));
    /* Only the gate-holding guest thread has a record array. */
    for (unsigned tid = 0u; tid < S36_TIDS; ++tid) s36_rings[tid] = NULL;
    s36_rings[3] = (S36Record *)calloc(S36_CAP, sizeof(S36Record));
    if (!s36_rings[3]) {
        s36_owner_mode = 0u;
        s36_owner_marker_log("S36_OWNER enabled=0 alloc_failed");
        return;
    }
    {
        char line[192];
        snprintf(line, sizeof(line),
                 "S36_OWNER enabled=1 mode=%s tids=1 cap=%u quota=%u stack=%u gates=%u",
                 s36_owner_mode == 2u ? "full" : "owner",
                 (unsigned)S36_CAP, (unsigned)S36_GATE_ROW_QUOTA,
                 (unsigned)S36_STACK, (unsigned)S36_GATE_CAP);
        s36_owner_marker_log(line);
    }
}

static S36Token s36_owner_enter_kind(unsigned kind, uint32_t aux0, uint32_t aux1)
{
    S36Token tk;
    memset(&tk, 0, sizeof(tk));
    if (!s36_owner_mode) return tk;
    if ((unsigned)b04_thread_id != 3u) return tk;
    if (!s36_gate_active || s36_gate_epoch == 0u) {
        s36_add32(&s36_threads[3].no_gate, 1u);
        return tk;
    }
    if ((kind == S36_K_WAIT_SINGLE || kind == S36_K_WAIT_MULTI) && aux0 == 0u)
        return tk;
    if (!s36_writer_begin()) {
        s36_add32(&s36_dropped_sealed, 1u);
        return tk;
    }
    S36Thread *st = &s36_threads[3];
    uint32_t d = st->depth;
    if (d >= S36_STACK) {
        s36_add32(&st->overflow, 1u);
        s36_writer_end();
        return tk;
    }
    S36Frame *f = &st->stack[d];
    memset(f, 0, sizeof(*f));
    f->kind = kind;
    f->depth = d + 1u;
    f->aux0 = aux0;
    f->aux1 = aux1;
    f->gate_epoch = s36_gate_epoch;
    f->gate_start = s36_gate_start;
    f->outer_seq = s36_active_outer_seq[3];
    for (uint32_t i = 0u; i < d; ++i) {
        if (st->stack[i].kind == kind) {
            f->flags |= S36_F_REENTRY;
            s36_add32(&st->reentry, 1u);
            break;
        }
    }
    f->seq = ++st->seq;
    f->wall0 = s36_wall_now();
    if (s36_cpu_now(&f->cpu0)) f->flags |= S36_F_CPU_OK;
    else {
        f->flags |= S36_F_CPU_UNAVAIL;
        s36_add32(&st->cpu_unavail, 1u);
    }
    f->rec_index = UINT32_MAX;
    if (f->gate_epoch >= 1u && f->gate_epoch <= S36_GATE_CAP) {
        S36Gate *g = &s36_gates[f->gate_epoch - 1u];
        if (g->rows_used < S36_GATE_ROW_QUOTA) {
            uint32_t idx = __atomic_fetch_add(&st->reserved, 1u, __ATOMIC_RELAXED);
            if (idx < S36_CAP && s36_rings[3]) {
                S36Record *r = &s36_rings[3][idx];
                memset(r, 0, sizeof(*r));
                r->kind = kind;
                r->flags = f->flags;
                r->tid = 3u;
                r->gate_epoch = f->gate_epoch;
                r->gate_start = f->gate_start;
                r->outer_seq = f->outer_seq;
                r->depth = f->depth;
                r->seq = f->seq;
                r->aux0 = aux0;
                r->aux1 = aux1;
                r->wall_start = f->wall0;
                r->cpu_start = f->cpu0;
                g->rows_used++;
                f->rec_index = idx;
            } else {
                s36_add32(&st->dropped, 1u);
            }
        } else {
            s36_add32(&st->dropped, 1u);
        }
    } else {
        s36_add32(&st->dropped, 1u);
        s36_add32(&st->overflow, 1u);
    }
    st->depth = d + 1u;
    tk.tid = 3u;
    tk.valid = 1u;
    tk.kind = kind;
    tk.frame = f;
    s36_writer_end();
    return tk;
}

static void s36_owner_leave(S36Token tk, uint32_t result, uint32_t aux0, uint32_t aux1)
{
    if (!tk.valid || !tk.frame || !s36_owner_mode) return;
    if (tk.tid != 3u) return;
    S36Thread *st = &s36_threads[3];
    S36Frame *f = tk.frame;
    if (st->depth == 0u || &st->stack[st->depth - 1u] != f) {
        s36_add32(&st->overflow, 1u);
        return;
    }
    uint64_t wall1 = s36_wall_now();
    uint64_t cpu1 = 0u;
    int cpu_now_ok = s36_cpu_now(&cpu1);
    uint32_t flags = f->flags;
    uint64_t dt = 0u, cpudt = 0u;
    if (wall1 >= f->wall0) dt = wall1 - f->wall0;
    else {
        flags |= S36_F_BAD_CLOCK;
        s36_add32(&st->bad_clock, 1u);
    }
    if (flags & S36_F_CPU_OK) {
        if (cpu_now_ok && cpu1 >= f->cpu0) cpudt = cpu1 - f->cpu0;
        else {
            flags &= ~S36_F_CPU_OK;
            flags |= S36_F_BAD_CLOCK;
            s36_add32(&st->bad_clock, 1u);
        }
    } else if (!cpu_now_ok && !(flags & S36_F_CPU_UNAVAIL)) {
        flags |= S36_F_CPU_UNAVAIL;
        s36_add32(&st->cpu_unavail, 1u);
    }
    int cross = 0;
    if (f->gate_epoch != 0u &&
        (!s36_gate_active || s36_gate_epoch != f->gate_epoch ||
         s36_gate_start != f->gate_start)) {
        flags |= S36_F_CROSS_GATE;
        cross = 1;
        s36_add32(&st->cross_gate, 1u);
    }
    uint64_t self_wall = dt >= f->child_wall ? dt - f->child_wall : 0u;
    uint64_t self_cpu = cpudt >= f->child_cpu ? cpudt - f->child_cpu : 0u;
    if (dt < f->child_wall) s36_add32(&st->bad_clock, 1u);
    if (cpudt < f->child_cpu) {
        self_cpu = 0u;
        flags |= S36_F_BAD_CLOCK;
        s36_add32(&st->bad_clock, 1u);
    }
    if ((f->kind == S36_K_WAIT_SINGLE || f->kind == S36_K_WAIT_MULTI ||
         f->kind == S36_K_SLEEP) && (flags & S36_F_BAD_CLOCK))
        result = S36_W_INDETERMINATE;
    if (!s36_writer_begin()) {
        s36_add32(&s36_dropped_sealed, 1u);
        st->depth--;
        tk.frame = NULL;
        return;
    }
    if (f->depth >= 2u) {
        S36Frame *parent = &st->stack[st->depth - 2u];
        parent->child_wall += dt;
        parent->child_cpu += cpudt;
    }
    if (!cross && f->gate_epoch != 0u && f->gate_epoch <= S36_GATE_CAP) {
        S36Gate *g = &s36_gates[f->gate_epoch - 1u];
        unsigned k = f->kind < S36_K_N ? f->kind : 0u;
        g->incl_wall[k] += dt;
        g->self_wall[k] += self_wall;
        g->calls[k]++;
        if (flags & S36_F_CPU_OK) {
            g->incl_cpu[k] += cpudt;
            g->self_cpu[k] += self_cpu;
        } else {
            g->cpu_unavail[k]++;
        }
        if (f->kind == S36_K_WAIT_SINGLE || f->kind == S36_K_WAIT_MULTI ||
            f->kind == S36_K_SLEEP) {
            uint32_t wc = result < S36_W_N ? result : S36_W_INDETERMINATE;
            g->wait_class[wc]++;
        }
    }
    if (f->rec_index != UINT32_MAX && f->rec_index < S36_CAP && s36_rings[3]) {
        S36Record *r = &s36_rings[3][f->rec_index];
        r->result = result;
        r->aux0 = aux0;
        r->aux1 = aux1;
        r->flags = flags;
        r->wall_end = wall1;
        r->cpu_end = (flags & S36_F_CPU_OK) ? cpu1 : 0u;
        r->self_wall = self_wall;
        r->self_cpu = self_cpu;
        r->path_wall = f->path_wall;
        r->path_result = f->path_result;
        if (f->path_result) r->flags |= S36_F_PATH_SET;
        __atomic_store_n(&r->ready, 1u, __ATOMIC_RELEASE);
        __atomic_add_fetch(&st->published, 1u, __ATOMIC_RELAXED);
    }
    st->depth--;
    tk.frame = NULL;
    s36_writer_end();
}

static void s36_owner_poll_note(unsigned kind, uint32_t ret, uint32_t ms)
{
    if (!s36_owner_mode || (unsigned)b04_thread_id != 3u) return;
    if (!s36_gate_active || s36_gate_epoch == 0u || s36_gate_epoch > S36_GATE_CAP) return;
    if (!s36_writer_begin()) {
        s36_add32(&s36_dropped_sealed, 1u);
        return;
    }
    unsigned k = kind == S36_K_WAIT_MULTI ? 1u : 0u;
    S36Gate *g = &s36_gates[s36_gate_epoch - 1u];
    if (k) g->poll_wmo++;
    else g->poll_wso++;
    uint32_t wc = s36_wait_class(ret, ms);
    if (wc >= S36_W_N) wc = S36_W_INDETERMINATE;
    g->poll_result[wc]++;
    s36_writer_end();
}

#ifdef B04_S41_PROBE
static uint32_t s42_edge_core[5];
#endif
static void s36_owner_push_edge(unsigned kind, uint32_t tid, uint64_t tick,
                                uint32_t epoch, uint64_t gate_start,
                                uint32_t aux0, uint32_t aux1)
{
    if (!s36_owner_mode || tid != 3u || !s36_rings[3]) return;
    if (!s36_writer_begin()) {
        s36_add32(&s36_dropped_sealed, 1u);
        return;
    }
    S36Thread *st = &s36_threads[3];
    uint32_t idx = __atomic_fetch_add(&st->reserved, 1u, __ATOMIC_RELAXED);
    if (idx >= S36_CAP) {
        s36_add32(&st->dropped, 1u);
        s36_writer_end();
        return;
    }
    uint64_t cpu = 0u;
    int ok = s36_cpu_now(&cpu);
    uint32_t flags = ok ? S36_F_CPU_OK : S36_F_CPU_UNAVAIL;
    if (!ok) s36_add32(&st->cpu_unavail, 1u);
    S36Record *r = &s36_rings[3][idx];
    memset(r, 0, sizeof(*r));
    r->kind = kind;
    r->flags = flags;
    r->tid = 3u;
#ifdef B04_S41_PROBE
    unsigned core42 = svcGetCurrentProcessorNumber();
    s42_edge_core[core42 < 4u ? core42 : 4u]++;
#endif
    r->gate_epoch = epoch;
    r->gate_start = gate_start;
    r->depth = 1u;
    r->seq = ++st->seq;
    r->result = ok ? 0u : S36_W_INDETERMINATE;
    r->aux0 = aux0;
    r->aux1 = aux1;
    r->wall_start = tick;
    r->wall_end = tick;
    r->cpu_start = cpu;
    r->cpu_end = cpu;
    __atomic_store_n(&r->ready, 1u, __ATOMIC_RELEASE);
    __atomic_add_fetch(&st->published, 1u, __ATOMIC_RELAXED);
    s36_writer_end();
}

static void s36_owner_gate_edge(uint32_t tid, int set, uint64_t tick)
{
    if (!s36_owner_mode || tid != 3u) return;
    if (!s36_writer_begin()) return;
    if (!set) {
        uint32_t epoch = s36_gate_epoch + 1u;
        if (epoch == 0u) epoch = 1u;
        s36_gate_epoch = epoch;
        s36_gate_start = tick;
        s36_gate_active = 1u;
        if (epoch <= S36_GATE_CAP) {
            S36Gate *g = &s36_gates[epoch - 1u];
            memset(g, 0, sizeof(*g));
            g->start = tick;
            g->epoch = epoch;
            g->used = 1u;
            if (s36_gate_count < epoch) s36_gate_count = epoch;
        } else {
            s36_add32(&s36_threads[3].overflow, 1u);
        }
        s36_owner_push_edge(S36_K_GATE_CLOSE, 3u, tick, epoch, tick, 0u, 0u);
    } else {
        if (!s36_gate_active) { s36_writer_end(); return; }
        uint32_t epoch = s36_gate_epoch;
        uint64_t gs = s36_gate_start;
        uint64_t dur = tick >= gs ? tick - gs : 0u;
        if (epoch && epoch <= S36_GATE_CAP) {
            s36_gates[epoch - 1u].end = tick;
            s36_gates[epoch - 1u].closed = 1u;
        }
        s36_gate_active = 0u;
        s36_owner_push_edge(S36_K_GATE_OPEN, 3u, tick, epoch, gs,
                            (uint32_t)(dur > UINT32_MAX ? UINT32_MAX : dur), 0u);
    }
    s36_writer_end();
}

static S36ParseInfo s36_owner_parse_enter(uint32_t tid)
{
    S36ParseInfo info;
    memset(&info, 0, sizeof(info));
    if (tid != 3u || !s36_owner_mode) return info;
    if (__atomic_load_n(&s36_owner_sealed, __ATOMIC_ACQUIRE)) return info;
    if (s36_parse_depth != 0u) {
        s36_parse_depth++;
        s36_add32(&s36_threads[3].reentry, 1u);
        return info;
    }
    s36_parse_depth = 1u;
    uint32_t seq = __atomic_add_fetch(&s36_outer_seq_counter, 1u, __ATOMIC_RELAXED);
    if (!seq) seq = __atomic_add_fetch(&s36_outer_seq_counter, 1u, __ATOMIC_RELAXED);
    s36_parse_outer_seq = seq;
    s36_parse_path_result = 0u;
    s36_parse_path_seen = 0u;
    info.outermost = 1;
    info.outer_seq = seq;
    /* Assign before enter so the CFG_PARSE frame/row inherits the real seq. */
    s36_active_outer_seq[3] = seq;
    if (!s36_gate_active || s36_gate_epoch == 0u) {
        s36_parse_token.valid = 0u;
        s36_parse_token.frame = NULL;
        s36_add32(&s36_threads[3].no_gate, 1u);
        info.in_gate = 0;
        return info;
    }
    s36_parse_gate_epoch = s36_gate_epoch;
    info.gate_epoch = s36_gate_epoch;
    info.gate_start = s36_gate_start;
    info.in_gate = 1;
    s36_parse_token = s36_owner_enter_kind(S36_K_CFG_PARSE, seq, 0u);
    if (s36_parse_token.valid && s36_parse_token.frame) {
        S36Frame *f = s36_parse_token.frame;
        uint32_t opened = __atomic_add_fetch(&s36_cfg_opened, 1u, __ATOMIC_RELAXED);
        if (opened == 1u) {
            f->flags |= S36_F_FIRST_CONFIG;
            uint32_t idx = f->rec_index;
            if (idx != UINT32_MAX && idx < S36_CAP && s36_rings[3]) {
                if (s36_writer_begin()) {
                    s36_rings[3][idx].flags |= S36_F_FIRST_CONFIG;
                    s36_writer_end();
                }
            }
        }
    }
    return info;
}

static void s36_owner_parse_path(uint32_t tid, int handled)
{
    if (tid != 3u || !s36_owner_mode || s36_parse_depth != 1u) return;
    uint32_t pr = handled ? 1u : 2u;
    s36_parse_path_result = pr;
    s36_parse_path_seen = 1u;
    uint64_t now = s36_wall_now();
    if (s36_parse_token.valid && s36_parse_token.frame) {
        S36Frame *f = s36_parse_token.frame;
        f->path_wall = now;
        f->path_result = pr;
        f->flags |= S36_F_PATH_SET;
        uint32_t idx = f->rec_index;
        if (idx != UINT32_MAX && idx < S36_CAP && s36_rings[3] && s36_writer_begin()) {
            S36Record *r = &s36_rings[3][idx];
            r->path_wall = now;
            r->path_result = pr;
            r->flags |= S36_F_PATH_SET;
            s36_writer_end();
        }
    }
}

static void s36_owner_parse_leave(uint32_t tid)
{
    if (tid != 3u || !s36_owner_mode || s36_parse_depth == 0u) return;
    if (s36_parse_depth > 1u) {
        s36_parse_depth--;
        return;
    }
    uint32_t result = s36_parse_path_seen ? s36_parse_path_result : S36_W_INDETERMINATE;
    S36Token tk = s36_parse_token;
    s36_owner_leave(tk, result, s36_parse_path_seen ? (result == 1u ? 1u : 0u) : 0u, 0u);
    s36_parse_token.valid = 0u;
    s36_parse_token.frame = NULL;
    s36_parse_depth = 0u;
    s36_parse_outer_seq = 0u;
    if (tid < S36_TIDS) s36_active_outer_seq[tid] = 0u;
}

static void s36_owner_write(S36Summary *sum, FILE *f, FILE *g)
{
    S36Summary s;
    memset(&s, 0, sizeof(s));
    if (f) {
        fputs("record,kind,flags,tid,gate_epoch,gate_start,outer_seq,depth,seq,"
              "result,aux0,aux1,wall_start,wall_end,wall_ticks,self_ticks,"
              "cpu_ok,cpu_start,cpu_end,cpu_ticks,cpu_self,path_wall,path_result\n", f);
    }
    if (g) {
        fputs("epoch,start,end,closed,kind,calls,incl_wall,self_wall,incl_cpu,"
              "self_cpu,cpu_unavail,wait_req_timeout,wait_satisfied,wait_timeout,"
              "wait_failed,wait_indet,poll_wso,poll_wmo,poll_req_timeout,"
              "poll_satisfied,poll_timeout,poll_failed,poll_indet\n", g);
    }
    S36Thread *st = &s36_threads[3];
    s.drop = __atomic_load_n(&st->dropped, __ATOMIC_RELAXED);
    s.bad_clock = __atomic_load_n(&st->bad_clock, __ATOMIC_RELAXED);
    s.reentry = __atomic_load_n(&st->reentry, __ATOMIC_RELAXED);
    s.overflow = __atomic_load_n(&st->overflow, __ATOMIC_RELAXED);
    s.cpu_unavail = __atomic_load_n(&st->cpu_unavail, __ATOMIC_RELAXED);
    s.cross_gate = __atomic_load_n(&st->cross_gate, __ATOMIC_RELAXED);
    s.no_gate = __atomic_load_n(&st->no_gate, __ATOMIC_RELAXED);
    s.dropped_sealed = __atomic_load_n(&s36_dropped_sealed, __ATOMIC_RELAXED);
    if (s36_rings[3]) {
        uint32_t n = __atomic_load_n(&st->reserved, __ATOMIC_RELAXED);
        uint32_t lim = n < S36_CAP ? n : S36_CAP;
        for (uint32_t i = 0u; i < lim; ++i) {
            S36Record *r = &s36_rings[3][i];
            if (!__atomic_load_n(&r->ready, __ATOMIC_ACQUIRE)) {
                s.pending++;
                continue;
            }
            s.records++;
            if (f) {
                fprintf(f,
                    "%u,%u,%u,%u,%u,%llu,%u,%u,%u,%u,%u,%u,"
                    "%llu,%llu,%llu,%llu,%u,%llu,%llu,%llu,%llu,%llu,%u\n",
                    i, r->kind, r->flags, r->tid, r->gate_epoch,
                    (unsigned long long)r->gate_start, r->outer_seq, r->depth,
                    r->seq, r->result, r->aux0, r->aux1,
                    (unsigned long long)r->wall_start,
                    (unsigned long long)r->wall_end,
                    (unsigned long long)(r->wall_end >= r->wall_start ?
                                         r->wall_end - r->wall_start : 0u),
                    (unsigned long long)r->self_wall,
                    (unsigned)((r->flags & S36_F_CPU_OK) ? 1u : 0u),
                    (unsigned long long)r->cpu_start,
                    (unsigned long long)r->cpu_end,
                    (unsigned long long)((r->flags & S36_F_CPU_OK) &&
                                         r->cpu_end >= r->cpu_start ?
                                         r->cpu_end - r->cpu_start : 0u),
                    (unsigned long long)r->self_cpu,
                    (unsigned long long)r->path_wall,
                    r->path_result);
            }
        }
    }
    uint32_t gc = s36_gate_count < S36_GATE_CAP ? s36_gate_count : S36_GATE_CAP;
    for (uint32_t i = 0u; i < gc; ++i) {
        S36Gate *ga = &s36_gates[i];
        if (!ga->used) continue;
        s.gates++;
        if (g) {
            fprintf(g, "%u,%llu,%llu,%u,255,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0\n",
                    ga->epoch, (unsigned long long)ga->start,
                    (unsigned long long)ga->end, ga->closed);
            for (unsigned k = 0u; k < S36_K_N; ++k) {
                if (!ga->calls[k] && !ga->cpu_unavail[k]) continue;
                fprintf(g, "%u,%llu,%llu,%u,%u,%llu,%llu,%llu,%llu,%llu,%llu,"
                           "%llu,%llu,%llu,%llu,%llu,0,0,0,0,0,0,0\n",
                        ga->epoch, (unsigned long long)ga->start,
                        (unsigned long long)ga->end, ga->closed, k,
                        (unsigned long long)ga->calls[k],
                        (unsigned long long)ga->incl_wall[k],
                        (unsigned long long)ga->self_wall[k],
                        (unsigned long long)ga->incl_cpu[k],
                        (unsigned long long)ga->self_cpu[k],
                        (unsigned long long)ga->cpu_unavail[k],
                        (unsigned long long)ga->wait_class[S36_W_REQ_TIMEOUT],
                        (unsigned long long)ga->wait_class[S36_W_SATISFIED],
                        (unsigned long long)ga->wait_class[S36_W_TIMEOUT],
                        (unsigned long long)ga->wait_class[S36_W_FAILED],
                        (unsigned long long)ga->wait_class[S36_W_INDETERMINATE]);
                (void)0;
            }
            if (ga->poll_wso || ga->poll_wmo) {
                fprintf(g, "%u,%llu,%llu,%u,254,0,0,0,0,0,0,0,0,0,0,0,"
                           "%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
                        ga->epoch, (unsigned long long)ga->start,
                        (unsigned long long)ga->end, ga->closed,
                        (unsigned long long)ga->poll_wso,
                        (unsigned long long)ga->poll_wmo,
                        (unsigned long long)ga->poll_result[S36_W_REQ_TIMEOUT],
                        (unsigned long long)ga->poll_result[S36_W_SATISFIED],
                        (unsigned long long)ga->poll_result[S36_W_TIMEOUT],
                        (unsigned long long)ga->poll_result[S36_W_FAILED],
                        (unsigned long long)ga->poll_result[S36_W_INDETERMINATE]);
            }
        }
    }
    s.complete = (s.records > 0u || s.gates > 0u) && s.drop == 0u &&
                 s.pending == 0u && s.overflow == 0u && s.bad_clock == 0u &&
                 s.cross_gate == 0u;
    if (sum) *sum = s;
}

static int s36_drain_ok;
static void s36_owner_finish(void)
{
    if (!s36_owner_started || s36_owner_finished) return;
    s36_owner_finished = 1;
    __atomic_store_n(&s36_owner_sealed, 1u, __ATOMIC_SEQ_CST);
    for (unsigned spins = 0; __atomic_load_n(&s36_active_writers, __ATOMIC_SEQ_CST); ++spins) {
        if (spins >= 100000u) {
            s36_owner_marker_log("S36_OWNER complete=0 drain_timeout=1");
            return;
        }
    }
    s36_drain_ok = 1;
    if (!s36_owner_mode) return;
#ifdef B04_S41_PROBE
    char cores42[128];
    snprintf(cores42, sizeof cores42, "S42_EDGE tid=3 c0=%u c1=%u c2=%u c3=%u other=%u",
        s42_edge_core[0], s42_edge_core[1], s42_edge_core[2], s42_edge_core[3], s42_edge_core[4]);
    s36_owner_marker_log(cores42);
#endif
    S36Summary s;
    memset(&s, 0, sizeof(s));
    s36_owner_write(&s, NULL, NULL);
    FILE *f = fopen("sdmc:/muramasa/b04-s36-owner.csv", "wx");
    FILE *g = fopen("sdmc:/muramasa/b04-s36-gates.csv", "wx");
    if (f || g) s36_owner_write(&s, f, g);
    if (!f) s.complete = 0u;
    else { int err = ferror(f); if (fclose(f) || err) s.complete = 0u; }
    if (!g) s.complete = 0u;
    else { int err = ferror(g); if (fclose(g) || err) s.complete = 0u; }
    char line[352];
    snprintf(line, sizeof(line),
             "S36_OWNER mode=%s records=%llu drop=%llu pending=%llu overflow=%llu "
             "reentry=%llu bad_clock=%llu cpu_unavail=%llu cross_gate=%llu "
             "no_gate=%llu dropped_sealed=%llu gates=%llu complete=%llu",
             s36_owner_mode == 2u ? "full" : "owner",
             (unsigned long long)s.records, (unsigned long long)s.drop,
             (unsigned long long)s.pending, (unsigned long long)s.overflow,
             (unsigned long long)s.reentry, (unsigned long long)s.bad_clock,
             (unsigned long long)s.cpu_unavail, (unsigned long long)s.cross_gate,
             (unsigned long long)s.no_gate, (unsigned long long)s.dropped_sealed,
             (unsigned long long)s.gates, (unsigned long long)s.complete);
    s36_owner_marker_log(line);
}

#ifdef S36_OWNER_HOST_TEST
static void s36_owner_test_reset(void)
{
    if (s36_rings[3]) free(s36_rings[3]);
    memset(s36_rings, 0, sizeof(s36_rings));
    memset(s36_threads, 0, sizeof(s36_threads));
    memset(s36_gates, 0, sizeof(s36_gates));
    s36_owner_mode = 0u;
    s36_owner_started = 0;
    s36_owner_finished = 0;
    __atomic_store_n(&s36_owner_sealed, 0u, __ATOMIC_RELEASE);
    s36_active_writers = 0u;
    s36_gate_count = 0u;
    s36_gate_active = 0u;
    s36_gate_epoch = 0u;
    s36_gate_start = 0u;
    s36_outer_seq_counter = 0u;
    s36_cfg_opened = 0u;
    s36_dropped_sealed = 0u;
    s36_parse_depth = 0u;
    s36_parse_outer_seq = 0u;
    s36_parse_gate_epoch = 0u;
    s36_parse_path_result = 0u;
    s36_parse_path_seen = 0u;
    memset(&s36_parse_token, 0, sizeof(s36_parse_token));
    memset(s36_active_outer_seq, 0, sizeof(s36_active_outer_seq));
    s36_test_wall = s36_test_cpu = 0u;
    s36_test_cpu_ok = 0;
    s36_test_marker = 0u;
    s36_test_wall_reads = s36_test_cpu_reads = 0u;
}
#endif

#else /* unsupported platform / excluded build: zero behavior, no clock reads */

#include <stdint.h>
#include <string.h>
typedef struct { int unused; } S36Token;
typedef struct { int outermost, in_gate; uint32_t gate_epoch, outer_seq; uint64_t gate_start; } S36ParseInfo;
typedef struct {
    uint64_t records, drop, pending, overflow, reentry, bad_clock;
    uint64_t cpu_unavail, cross_gate, no_gate, gates, complete;
    uint64_t dropped_sealed;
} S36Summary;
static inline int s36_owner_enabled(void) { return 0; }
static inline int s36_owner_is_full(void) { return 0; }
static inline int s36_owner_gate_active(void) { return 0; }
static inline uint32_t s36_owner_parse_depth_get(void) { return 0u; }
static inline void s36_owner_start(void) { }
static inline void s36_owner_finish(void) { }
static inline S36Token s36_owner_enter_kind(unsigned kind, uint32_t aux0, uint32_t aux1)
{
    S36Token tk;
    memset(&tk, 0, sizeof(tk));
    (void)kind; (void)aux0; (void)aux1;
    return tk;
}
static inline void s36_owner_leave(S36Token tk, uint32_t result, uint32_t aux0, uint32_t aux1)
{
    (void)tk; (void)result; (void)aux0; (void)aux1;
}
static inline void s36_owner_poll_note(unsigned kind, uint32_t ret, uint32_t ms)
{
    (void)kind; (void)ret; (void)ms;
}
static inline void s36_owner_gate_edge(uint32_t tid, int set, uint64_t tick)
{
    (void)tid; (void)set; (void)tick;
}
static inline uint32_t s36_wait_class(uint32_t ret, uint32_t ms)
{
    (void)ret; (void)ms;
    return 5u;
}
static inline S36ParseInfo s36_owner_parse_enter(uint32_t tid)
{
    S36ParseInfo p;
    memset(&p, 0, sizeof(p));
    (void)tid;
    return p;
}
static inline void s36_owner_parse_path(uint32_t tid, int handled)
{
    (void)tid; (void)handled;
}
static inline void s36_owner_parse_leave(uint32_t tid) { (void)tid; }
#endif
