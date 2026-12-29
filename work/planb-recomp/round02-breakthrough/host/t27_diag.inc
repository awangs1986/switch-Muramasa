/* PLANB T27 combined diagnostic: bounded per-thread nested span ring.
 * Default OFF.  Enabled only by sdmc:/muramasa/b04-t27-diag.txt (Switch)
 * or B04_T27_DIAG (Win64).  No per-call stderr/SD output: completed long
 * spans are written to a per-thread RAM ring and drained by the monitor
 * thread; short calls and all calls are aggregated per thread/phase and
 * snapshotted periodically for windowed deltas. */
#ifndef B04_T27_DIAG_INC
#define B04_T27_DIAG_INC

#include "host/t27_api.h"

#define T27_TIDS 64u
#define T27_RING 2048u
#define T27_STACK 64u

typedef struct {
    uint64_t start_tick, end_tick;
    uint64_t cpu_ticks, child_ticks, self_ticks;
    uint64_t arg0, arg1, arg2;
    uint32_t tid, gen, phase, depth, flags, seq;
} T27Span;

typedef struct {
    volatile uint32_t ver;
    uint32_t pad;
    T27Span d;
} T27Slot;

typedef struct {
    volatile uint64_t calls, wall_ticks, self_ticks, child_ticks;
    volatile uint64_t cpu_ticks, cpu_calls, emitted, short_calls;
    volatile uint64_t short_wall_ticks, max_wall_ticks, dropped_calls;
} T27Stat;

typedef struct {
    uint32_t phase;
    uint32_t depth;
    uint32_t cpu_ok;
    uint64_t start_tick;
    uint64_t cpu_start;
    uint64_t child_ticks;
    uint64_t arg0, arg1, arg2;
} T27Frame;

static const char *const t27_phase_names[T27_PH_COUNT] = {
    "text_465B10", "script_path_462600", "script_callback_462594",
    "script_eval_438820", "object_path_44C6F0", "object_flag_415DA0",
    "worker_cmd", "worker_lookup", "worker_token", "worker_expr",
    "worker_exec", "worker_value", "worker_wait", "script_wait_40F7F0",
    "cfg_find_4743A0", "cfg_line_474420", "cfg_parse_473280",
    "cfg_block_474620", "cfg_tokens_4746F0", "cfg_apply_474920",
    "frame_init_4497F0", "frame_update_44B850", "frame_present_44B510",
    "frame_present2_44B700", "frame_render_489570",
    "scene_render_list_458A50", "frame_update_a", "frame_update_b",
    "frame_update_c", "frame_timer", "present_rects",
    "transition_45A160", "transition2_45A290", "wait_wmo", "wait_wso",
    "wait_sleep", "npa_lookup_401360", "npa_lock", "npa_archive_get",
    "npa_dir_open", "npa_dir_read", "npa_dir_index", "npa_member_lookup",
    "npa_payload_alloc", "npa_payload_path", "npa_payload_open",
    "npa_payload_seek", "npa_payload_read", "npa_payload_close",
    "npa_decrypt", "npa_uncompress", "npa_rewrite", "npa_guest_alloc",
    "npa_guest_copy", "npa_free", "npa_read_member", "img_464DD8", "img_source",
    "img_m16_load", "img_stbi_decode", "img_decode_total", "img_convert",
    "img_surface_fill", "img_surface_alloc", "img_surface_copy",
    "img_m16_fill"
};

int b04_t27_on;
static int t27_inited;
static int t27_finishing;
static T27Slot *t27_ring;
static volatile uint32_t t27_seq[T27_TIDS];
static uint32_t t27_local_seq[T27_TIDS];
static uint32_t t27_sent[T27_TIDS];
static T27Stat t27_stats[T27_TIDS][T27_PH_COUNT];
static T27Frame t27_stack[T27_TIDS][T27_STACK];
static uint32_t t27_depth[T27_TIDS];
static uint32_t t27_img_depth[T27_TIDS];
static volatile uint64_t t27_dropped;
static volatile uint64_t t27_overwritten;
static volatile uint64_t t27_unmatched;
static volatile uint64_t t27_lost_depth;
static volatile uint64_t t27_emitted;
static uint64_t t27_sample_calls[T27_TIDS][T27_PH_COUNT];
static uint64_t t27_last_sample_tick;
static uint64_t t27_sample_rows;
static int t27_files_opened;

#ifdef __SWITCH__
#define T27_FILE_SPANS   "sdmc:/muramasa/b04-t27-spans.csv"
#define T27_FILE_SAMPLES "sdmc:/muramasa/b04-t27-phase-samples.csv"
#define T27_FILE_SUMMARY "sdmc:/muramasa/b04-t27-summary.csv"
#define T27_FILE_END     "sdmc:/muramasa/b04-t27-end.txt"
#else
#define T27_FILE_SPANS   "b04-t27-spans.csv"
#define T27_FILE_SAMPLES "b04-t27-phase-samples.csv"
#define T27_FILE_SUMMARY "b04-t27-summary.csv"
#define T27_FILE_END     "b04-t27-end.txt"
#endif
static FILE *t27_f_spans;
static FILE *t27_f_samples;
static FILE *t27_f_summary;

static uint64_t t27_add64(volatile uint64_t *p, uint64_t v)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedExchangeAdd64((volatile LONG64 *)p, (LONG64)v);
#else
    return __atomic_fetch_add(p, v, __ATOMIC_RELAXED);
#endif
}

static uint64_t t27_ld64(const volatile uint64_t *p)
{
#ifdef _MSC_VER
    return (uint64_t)InterlockedCompareExchange64((volatile LONG64 *)p, 0, 0);
#else
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#endif
}

static uint64_t t27_ticks_per_ms(void)
{
#ifdef __SWITCH__
    return 19200ull;
#else
    return 1000ull;
#endif
}

static uint64_t t27_emit_min_ticks(void)
{
    uint64_t v = t27_ticks_per_ms() / 10ull;   /* 0.1 ms */
    return v ? v : 1ull;
}

static uint64_t t27_tick(void)
{
    return b04_t26_tick();
}

static uint32_t t27_gen_now(void)
{
    return b04_t26_gen_now();
}

static int t27_tid_ok(unsigned t)
{
    return t < T27_TIDS;
}

static int t27_open_files(void)
{
    if (t27_files_opened) return 1;
    t27_files_opened = 1;
    t27_f_spans = fopen(T27_FILE_SPANS, "wx");
    if (t27_f_spans != NULL) {
        fprintf(t27_f_spans,
                "seq,tid,gen,phase,phase_name,depth,flags,start_tick,end_tick,"
                "wall_ticks,cpu_ticks,child_union_ticks,self_ticks,arg0,arg1,arg2\n");
    }
    t27_f_samples = fopen(T27_FILE_SAMPLES, "wx");
    if (t27_f_samples != NULL) {
        fprintf(t27_f_samples,
                "tick,tid,phase,phase_name,calls,wall_ticks,self_ticks,"
                "child_ticks,cpu_ticks,cpu_calls,emitted,short_calls,"
                "short_wall_ticks,max_wall_ticks,dropped_calls\n");
    }
    return t27_f_spans != NULL;
}

static void t27_emit_span(uint32_t tid, uint32_t depth,
                          const T27Frame *f, uint64_t end_tick,
                          uint64_t cpu_ticks, uint32_t cpu_ok,
                          uint64_t wall, uint64_t child, uint64_t self,
                          uint32_t abnormal)
{
    uint32_t seq, slotidx;
    T27Slot *slot;
    if (t27_ring == NULL) {
        t27_add64(&t27_dropped, 1ull);
        t27_add64(&t27_stats[tid][f->phase].dropped_calls, 1ull);
        return;
    }
    seq = ++t27_local_seq[tid];
    slotidx = seq & (T27_RING - 1u);
    slot = &t27_ring[(size_t)tid * T27_RING + slotidx];
    b04_t26_st32(&slot->ver, seq * 2u + 1u);
    memset(&slot->d, 0, sizeof(slot->d));
    slot->d.start_tick = f->start_tick;
    slot->d.end_tick = end_tick;
    slot->d.cpu_ticks = cpu_ticks;
    slot->d.child_ticks = child;
    slot->d.self_ticks = self;
    slot->d.arg0 = f->arg0;
    slot->d.arg1 = f->arg1;
    slot->d.arg2 = f->arg2;
    slot->d.tid = tid;
    slot->d.gen = t27_gen_now();
    slot->d.phase = f->phase;
    slot->d.depth = depth;
    slot->d.flags = (cpu_ok ? 1u : 0u) | (abnormal ? 2u : 0u);
    slot->d.seq = seq;
    b04_t26_st32(&slot->ver, seq * 2u);
    b04_t26_st32(&t27_seq[tid], seq);
    t27_add64(&t27_emitted, 1ull);
    t27_add64(&t27_stats[tid][f->phase].emitted, 1ull);
}

static void t27_finish_frame(uint32_t tid, uint32_t index, uint32_t depth,
                             uint64_t now, uint32_t abnormal)
{
    T27Frame f = t27_stack[tid][index];
    uint64_t cpu_end = 0, cpu_ticks = 0;
    uint32_t cpu_ok = f.cpu_ok;
    uint64_t wall = now >= f.start_tick ? now - f.start_tick : 0ull;
    uint64_t child = f.child_ticks > wall ? wall : f.child_ticks;
    uint64_t self = wall - child;
    T27Stat *st = &t27_stats[tid][f.phase];
    if (cpu_ok && b04_t04r_thread_tick(&cpu_end) && cpu_end >= f.cpu_start) {
        cpu_ticks = cpu_end - f.cpu_start;
    } else {
        cpu_ok = 0;
    }
    t27_add64(&st->calls, 1ull);
    t27_add64(&st->wall_ticks, wall);
    t27_add64(&st->self_ticks, self);
    t27_add64(&st->child_ticks, child);
    if (cpu_ok) {
        t27_add64(&st->cpu_ticks, cpu_ticks);
        t27_add64(&st->cpu_calls, 1ull);
    }
    if (wall > t27_ld64(&st->max_wall_ticks)) {
        /* Single producer per thread/phase; benign diagnostic max race. */
        st->max_wall_ticks = wall;
    }
    if (index > 0u) {
        /* Per-thread sequential children: sum is the direct-child union. */
        t27_stack[tid][index - 1u].child_ticks += wall;
    }
    if (wall >= t27_emit_min_ticks()) {
        t27_emit_span(tid, depth, &f, now, cpu_ticks, cpu_ok, wall, child, self, abnormal);
    } else {
        t27_add64(&st->short_calls, 1ull);
        t27_add64(&st->short_wall_ticks, wall);
    }
    t27_depth[tid] = index;
}

void b04_t27_init(void)
{
    char line[220];
    if (t27_inited) return;
    t27_inited = 1;
    b04_t27_on = t26_read_on_option("sdmc:/muramasa/b04-t27-diag.txt", "B04_T27_DIAG");
    if (!b04_t27_on) return;
    t27_ring = (T27Slot *)calloc((size_t)T27_TIDS * T27_RING, sizeof(T27Slot));
    if (t27_ring == NULL) {
        b04_t27_on = 0;
        b04_sw_evidence("T27_DIAG allocation_failed");
        return;
    }
    snprintf(line, sizeof(line),
             "T27_DIAG_ON clock=%s ring=%u tids=%u stack=%u emit_min_ticks=%llu",
             b04_t26_clock, (unsigned)T27_RING, (unsigned)T27_TIDS,
             (unsigned)T27_STACK, (unsigned long long)t27_emit_min_ticks());
    fprintf(stderr, "%s\n", line);
    b04_sw_evidence(line);
}

void b04_t27_enter(uint32_t phase, uint64_t arg0, uint64_t arg1, uint64_t arg2)
{
    uint32_t tid, d;
    T27Frame *f;
    uint64_t cpu0 = 0;
    if (!b04_t27_on || phase >= T27_PH_COUNT) return;
    tid = (uint32_t)b04_thread_id;
    if (!t27_tid_ok(tid)) {
        t27_add64(&t27_lost_depth, 1ull);
        return;
    }
    d = t27_depth[tid];
    if (d >= T27_STACK) {
        t27_add64(&t27_lost_depth, 1ull);
        return;
    }
    f = &t27_stack[tid][d];
    f->phase = phase;
    f->depth = d;
    f->start_tick = t27_tick();
    f->cpu_start = 0;
    f->cpu_ok = (uint32_t)b04_t04r_thread_tick(&cpu0);
    f->cpu_start = cpu0;
    f->child_ticks = 0;
    f->arg0 = arg0;
    f->arg1 = arg1;
    f->arg2 = arg2;
    t27_depth[tid] = d + 1u;
}

void b04_t27_leave(uint32_t phase)
{
    uint32_t tid, d;
    uint64_t now;
    if (!b04_t27_on || phase >= T27_PH_COUNT) return;
    tid = (uint32_t)b04_thread_id;
    if (!t27_tid_ok(tid)) {
        t27_add64(&t27_unmatched, 1ull);
        return;
    }
    d = t27_depth[tid];
    if (d == 0u) {
        t27_add64(&t27_unmatched, 1ull);
        return;
    }
    now = t27_tick();
    while (d > 0u && t27_stack[tid][d - 1u].phase != phase) {
        t27_finish_frame(tid, d - 1u, d - 1u, now, 1u);
        d = t27_depth[tid];
    }
    if (d == 0u) {
        t27_add64(&t27_unmatched, 1ull);
        return;
    }
    t27_finish_frame(tid, d - 1u, d - 1u, now, 0u);
}

void b04_t27_annotate(uint32_t phase, uint64_t arg0, uint64_t arg1, uint64_t arg2)
{
    uint32_t tid, d;
    if (!b04_t27_on || phase >= T27_PH_COUNT) return;
    tid = (uint32_t)b04_thread_id;
    if (!t27_tid_ok(tid)) return;
    d = t27_depth[tid];
    if (d == 0u) return;
    if (t27_stack[tid][d - 1u].phase == phase) {
        t27_stack[tid][d - 1u].arg0 = arg0;
        t27_stack[tid][d - 1u].arg1 = arg1;
        t27_stack[tid][d - 1u].arg2 = arg2;
    }
}

void b04_t27_unwind(void)
{
    uint32_t tid, d;
    uint64_t now;
    if (!b04_t27_on) return;
    tid = (uint32_t)b04_thread_id;
    if (!t27_tid_ok(tid)) return;
    now = t27_tick();
    while ((d = t27_depth[tid]) > 0u) {
        t27_finish_frame(tid, d - 1u, d - 1u, now, 1u);
    }
}

int b04_t27_t08_phase(unsigned id)
{
    switch (id) {
    case T08_S_UPDATE: return T27_PH_FRAME_UPDATE_44B850;
    case T08_S_RENDER: return T27_PH_FRAME_RENDER_489570;
    case T08_S_PRESENT: return T27_PH_FRAME_PRESENT_44B510;
    case T08_S_PRESENT2: return T27_PH_FRAME_PRESENT2_44B700;
    case T08_S_OBJECT: return T27_PH_OBJECT_FLAG_415DA0;
    case T08_S_ANIM: return T27_PH_FRAME_UPDATE_C;
    case T08_S_WAIT: return T27_PH_WORKER_WAIT;
    case T08_S_CMD: return T27_PH_WORKER_CMD;
    case T08_S_LOOKUP: return T27_PH_WORKER_LOOKUP;
    case T08_S_TOKEN: return T27_PH_WORKER_TOKEN;
    case T08_S_EXPR: return T27_PH_WORKER_EXPR;
    case T08_S_EXEC: return T27_PH_WORKER_EXEC;
    case T08_S_VALUE: return T27_PH_WORKER_VALUE;
    case T08_S_UPA: return T27_PH_FRAME_UPDATE_A;
    case T08_S_UPB: return T27_PH_FRAME_UPDATE_B;
    case T08_S_TIMER: return T27_PH_FRAME_TIMER;
    case T08_S_RECT: return T27_PH_PRESENT_RECTS;
    case T08_S_TRANS: return T27_PH_TRANSITION_45A160;
    case T08_S_TRANS2: return T27_PH_TRANSITION2_45A290;
    case T08_S_WMO: return T27_PH_WAIT_WMO;
    case T08_S_WSO: return T27_PH_WAIT_WSO;
    case T08_S_SLEEP: return T27_PH_WAIT_SLEEP;
    /* PATH/TREE/EVAL are recorded by the T04-R wrapper; M16IMG by image
     * outer/subphases, so exclude duplicate T08 scopes. */
    default: return -1;
    }
}

void b04_t27_img_begin(void)
{
    uint32_t tid;
    if (!b04_t27_on) return;
    tid = (uint32_t)b04_thread_id;
    if (!t27_tid_ok(tid)) return;
    if (t27_img_depth[tid]++ == 0u) {
        b04_t27_enter(T27_PH_IMG_464DD8, 0, 0, 0);
    }
}

void b04_t27_img_end(void)
{
    uint32_t tid;
    if (!b04_t27_on) return;
    tid = (uint32_t)b04_thread_id;
    if (!t27_tid_ok(tid) || t27_img_depth[tid] == 0u) return;
    if (--t27_img_depth[tid] == 0u) {
        b04_t27_leave(T27_PH_IMG_464DD8);
    }
}

static void t27_flush_spans(void)
{
    uint32_t tid;
    if (!b04_t27_on) return;
    if (!t27_open_files()) return;
    if (t27_f_spans == NULL) return;
    for (tid = 0u; tid < T27_TIDS; ++tid) {
        uint32_t latest = b04_t26_ld32(&t27_seq[tid]);
        uint32_t sent = t27_sent[tid];
        while (sent < latest) {
            uint32_t exp = sent + 1u;
            T27Slot *slot = &t27_ring[(size_t)tid * T27_RING + (exp & (T27_RING - 1u))];
            uint32_t v = b04_t26_ld32(&slot->ver);
            T27Span d;
            if (v != exp * 2u) {
                if (latest - sent >= T27_RING) {
                    uint32_t first = latest - T27_RING + 1u;
                    if (first > sent + 1u) {
                        t27_add64(&t27_overwritten, (uint64_t)(first - (sent + 1u)));
                    }
                    sent = first - 1u;
                    t27_sent[tid] = sent;
                    continue;
                }
                break;
            }
            d = slot->d;
            if (b04_t26_ld32(&slot->ver) != v) {
                t27_add64(&t27_overwritten, 1ull);
                ++sent;
                t27_sent[tid] = sent;
                continue;
            }
            fprintf(t27_f_spans,
                    "%u,%u,%u,%u,%s,%u,%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
                    d.seq, d.tid, d.gen, d.phase,
                    (d.phase < T27_PH_COUNT) ? t27_phase_names[d.phase] : "?",
                    d.depth, d.flags,
                    (unsigned long long)d.start_tick,
                    (unsigned long long)d.end_tick,
                    (unsigned long long)(d.end_tick >= d.start_tick ? d.end_tick - d.start_tick : 0ull),
                    (unsigned long long)d.cpu_ticks,
                    (unsigned long long)d.child_ticks,
                    (unsigned long long)d.self_ticks,
                    (unsigned long long)d.arg0,
                    (unsigned long long)d.arg1,
                    (unsigned long long)d.arg2);
            ++sent;
            t27_sent[tid] = sent;
        }
    }
    if (fflush(t27_f_spans) || ferror(t27_f_spans)) {
        fclose(t27_f_spans);
        t27_f_spans = NULL;
    }
}

static void t27_write_samples(uint64_t now, int force)
{
    uint32_t tid, ph;
    if (!b04_t27_on || t27_f_samples == NULL) return;
    if (!force) {
        uint64_t gap = 100ull * t27_ticks_per_ms();
        if (t27_last_sample_tick != 0ull && now < t27_last_sample_tick + gap) return;
    }
    t27_last_sample_tick = now;
    for (tid = 0u; tid < T27_TIDS; ++tid) {
        for (ph = 0u; ph < T27_PH_COUNT; ++ph) {
            T27Stat *s = &t27_stats[tid][ph];
            uint64_t calls = t27_ld64(&s->calls);
            if (calls == 0ull) continue;
            if (!force && calls == t27_sample_calls[tid][ph]) continue;
            t27_sample_calls[tid][ph] = calls;
            fprintf(t27_f_samples,
                    "%llu,%u,%u,%s,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
                    (unsigned long long)now, tid, ph, t27_phase_names[ph],
                    (unsigned long long)calls,
                    (unsigned long long)t27_ld64(&s->wall_ticks),
                    (unsigned long long)t27_ld64(&s->self_ticks),
                    (unsigned long long)t27_ld64(&s->child_ticks),
                    (unsigned long long)t27_ld64(&s->cpu_ticks),
                    (unsigned long long)t27_ld64(&s->cpu_calls),
                    (unsigned long long)t27_ld64(&s->emitted),
                    (unsigned long long)t27_ld64(&s->short_calls),
                    (unsigned long long)t27_ld64(&s->short_wall_ticks),
                    (unsigned long long)t27_ld64(&s->max_wall_ticks),
                    (unsigned long long)t27_ld64(&s->dropped_calls));
            ++t27_sample_rows;
        }
    }
    if (fflush(t27_f_samples) || ferror(t27_f_samples)) {
        fclose(t27_f_samples);
        t27_f_samples = NULL;
    }
}

void b04_t27_flush(void)
{
    uint64_t now;
    if (!b04_t27_on) return;
    t27_flush_spans();
    if (t27_f_samples == NULL) {
        if (!t27_open_files()) return;
    }
    now = t27_tick();
    t27_write_samples(now, 0);
}

void b04_t27_finish(void)
{
    uint32_t tid, ph, open_frames = 0;
    uint64_t now, total_calls = 0;
    char line[320];
    if (!b04_t27_on || t27_finishing) return;
    t27_finishing = 1;
    t27_flush_spans();
    now = t27_tick();
    if (!t27_open_files()) {
        b04_t27_on = 0;
        return;
    }
    t27_write_samples(now, 1);
    for (tid = 0u; tid < T27_TIDS; ++tid) open_frames += t27_depth[tid];
    t27_f_summary = fopen(T27_FILE_SUMMARY, "wx");
    if (t27_f_summary != NULL) {
        fprintf(t27_f_summary,
                "tid,phase,phase_name,calls,wall_ticks,self_ticks,child_ticks,"
                "cpu_ticks,cpu_calls,emitted,short_calls,short_wall_ticks,"
                "max_wall_ticks,dropped_calls\n");
        for (tid = 0u; tid < T27_TIDS; ++tid) {
            for (ph = 0u; ph < T27_PH_COUNT; ++ph) {
                T27Stat *s = &t27_stats[tid][ph];
                uint64_t calls = t27_ld64(&s->calls);
                if (calls == 0ull) continue;
                total_calls += calls;
                fprintf(t27_f_summary,
                        "%u,%u,%s,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
                        tid, ph, t27_phase_names[ph],
                        (unsigned long long)calls,
                        (unsigned long long)t27_ld64(&s->wall_ticks),
                        (unsigned long long)t27_ld64(&s->self_ticks),
                        (unsigned long long)t27_ld64(&s->child_ticks),
                        (unsigned long long)t27_ld64(&s->cpu_ticks),
                        (unsigned long long)t27_ld64(&s->cpu_calls),
                        (unsigned long long)t27_ld64(&s->emitted),
                        (unsigned long long)t27_ld64(&s->short_calls),
                        (unsigned long long)t27_ld64(&s->short_wall_ticks),
                        (unsigned long long)t27_ld64(&s->max_wall_ticks),
                        (unsigned long long)t27_ld64(&s->dropped_calls));
            }
        }
        fflush(t27_f_summary);
        fclose(t27_f_summary);
        t27_f_summary = NULL;
    }
    snprintf(line, sizeof(line),
             "T27_DIAG_END clock=%s calls=%llu emitted=%llu ring_dropped=%llu "
             "ring_overwritten=%llu unmatched=%llu lost_depth=%llu open_frames=%u "
             "sample_rows=%llu ring_slots=%u",
             b04_t26_clock,
             (unsigned long long)total_calls,
             (unsigned long long)t27_ld64(&t27_emitted),
             (unsigned long long)t27_ld64(&t27_dropped),
             (unsigned long long)t27_ld64(&t27_overwritten),
             (unsigned long long)t27_ld64(&t27_unmatched),
             (unsigned long long)t27_ld64(&t27_lost_depth),
             (unsigned)open_frames,
             (unsigned long long)t27_sample_rows,
             (unsigned)(T27_TIDS * T27_RING));
    fprintf(stderr, "%s\n", line);
    b04_sw_evidence(line);
    {
        FILE *ef = fopen(T27_FILE_END, "w");
        if (ef != NULL) {
            fprintf(ef, "%s\n", line);
            fclose(ef);
        }
    }
    if (t27_f_spans != NULL) { fflush(t27_f_spans); fclose(t27_f_spans); t27_f_spans = NULL; }
    if (t27_f_samples != NULL) { fflush(t27_f_samples); fclose(t27_f_samples); t27_f_samples = NULL; }
    b04_t27_on = 0; /* probes are inert after finish; formal timing stays off */
}

int b04_t27_selftest(void)
{
    int saved = b04_t27_on;
    uint32_t tid = (uint32_t)b04_thread_id;
    uint64_t child, wall, self;
    int ok = 1;
    volatile unsigned spin, i;
    if (!t27_tid_ok(tid)) tid = 0u;
    memset(&t27_stack[tid], 0, sizeof(t27_stack[tid]));
    memset(&t27_stats[tid], 0, sizeof(t27_stats[tid]));
    t27_depth[tid] = 0u;
    b04_t27_on = 1;
    b04_t27_enter(T27_PH_TEXT_465B10, 11, 12, 13);
    b04_t27_enter(T27_PH_CFG_FIND_4743A0, 21, 22, 23);
    for (i = 0u; i < 2000u; ++i) spin += i;
    b04_t27_leave(T27_PH_CFG_FIND_4743A0);
    b04_t27_enter(T27_PH_IMG_464DD8, 31, 32, 33);
    for (i = 0u; i < 2000u; ++i) spin += i;
    b04_t27_leave(T27_PH_IMG_464DD8);
    b04_t27_enter(T27_PH_CFG_FIND_4743A0, 41, 42, 43);
    b04_t27_leave(T27_PH_TEXT_465B10); /* closes child abnormally + parent */
    wall = t27_ld64(&t27_stats[tid][T27_PH_TEXT_465B10].wall_ticks);
    self = t27_ld64(&t27_stats[tid][T27_PH_TEXT_465B10].self_ticks);
    child = t27_ld64(&t27_stats[tid][T27_PH_TEXT_465B10].child_ticks);
    if (t27_depth[tid] != 0u) ok = 0;
    if (t27_ld64(&t27_stats[tid][T27_PH_TEXT_465B10].calls) != 1ull) ok = 0;
    if (t27_ld64(&t27_stats[tid][T27_PH_CFG_FIND_4743A0].calls) != 2ull) ok = 0;
    if (t27_ld64(&t27_stats[tid][T27_PH_IMG_464DD8].calls) != 1ull) ok = 0;
    if (child == 0ull || child > wall || self > wall || child + self > wall + 2ull) ok = 0;
    fprintf(stderr,
            "T27_DIAG_SELFTEST ok=%d text_calls=%llu text_wall=%llu child=%llu self=%llu cfg_calls=%llu img_calls=%llu depth=%u\n",
            ok,
            (unsigned long long)t27_ld64(&t27_stats[tid][T27_PH_TEXT_465B10].calls),
            (unsigned long long)wall, (unsigned long long)child, (unsigned long long)self,
            (unsigned long long)t27_ld64(&t27_stats[tid][T27_PH_CFG_FIND_4743A0].calls),
            (unsigned long long)t27_ld64(&t27_stats[tid][T27_PH_IMG_464DD8].calls),
            (unsigned)t27_depth[tid]);
    b04_t27_on = saved;
    return ok;
}

#endif /* B04_T27_DIAG_INC */
