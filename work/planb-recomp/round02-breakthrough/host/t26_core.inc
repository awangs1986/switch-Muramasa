/* PLANB T26: shared, opt-in, bounded segmented trace core.
 *
 * Included in b04_probe.c before the synchronization engine and the wait
 * wrappers.  Default OFF: every ordinary build only sees the predictable
 * global checks; no allocation or file I/O happens unless the diagnostic
 * switch is enabled.  Guest threads write only into their own fixed ring
 * slots in RAM.  The host monitor thread is the sole SD-card writer.
 *
 * Clock: Switch raw 19.2 MHz system tick; Win64 QPC microseconds (for local
 * selftests only).  Per-thread CPU is the kernel thread tick on Switch when
 * available, otherwise the cpu_ok bit is clear and wall time is not called
 * CPU time.  Timestamps are absolute; event records also carry the delta
 * from the previous event on the same thread.
 */
#ifndef B04_T26_CORE_INC
#define B04_T26_CORE_INC

#define T26_TIDS 64u
#define T26_EVENT_RING 512u
#define T26_WAIT_RING 256u
#define T26_WATCH_TOKENS 128u
#define T26_FRAME_SLOTS 8192u
#define T26_FRAME_CAP 8192u
#define T26_PC_BUCKETS 24u

/* Event kinds (stable diagnostic schema). */
enum {
    T26_EV_THREAD_START = 1,
    T26_EV_THREAD_FINISH = 2,
    T26_EV_WCF_ENTRY = 3,      /* 0x480750 entry, actual guest caller */
    T26_EV_WMO_BEGIN = 4,      /* import call at 0x4809A2 / direct */
    T26_EV_WMO_LOOP = 5,       /* one scan/wait iteration summary */
    T26_EV_WMO_END = 6,
    T26_EV_SMO_BEGIN = 7,
    T26_EV_SMO_END = 8,
    T26_EV_GATE_RESET = 9,
    T26_EV_GATE_SET = 10,
    T26_EV_EVENT_RESET = 11,
    T26_EV_EVENT_SET = 12,
    T26_EV_CV_WAIT = 13,
    T26_EV_NSS_START = 14,
    T26_EV_ROUTE_START = 15,
    T26_EV_TEXT_MARK = 16,
    T26_EV_ROUTE_STOP = 17,
    T26_EV_FIRST_FRAME = 18,
    T26_EV_FIRST_FRAME_GATE = 19,
    T26_EV_PHASE_SLOW = 20,
    T26_EV_AUDIO_MARK = 21,
    T26_EV_ROUTE_CAPTURE = 22
};

/* Process-wide phase buckets for P1 work attribution. */
enum {
    T26_PH_NPA_401360 = 0,
    T26_PH_IMG_464DD8,
    T26_PH_SCRIPT_CALLBACK,
    T26_PH_SCRIPT_PATH,
    T26_PH_SCRIPT_EVAL,
    T26_PH_OBJECT_PATH,
    T26_PH_TEXT_465B10,
    T26_PH_CFG_FIND_4743A0,
    T26_PH_CFG_PARSE_473280,
    T26_PH_CFG_BLOCK_474620,
    T26_PH_CFG_TOKENS_4746F0,
    T26_PH_CFG_APPLY_474920,
    T26_PH_CFG_LINE_474420,
    T26_PH_FRAME_INIT_4497F0,
    T26_PH_FRAME_UPDATE_44B850,
    T26_PH_FRAME_PRESENT_44B510,
    T26_PH_SCENE_SPAWN_4489E0,
    T26_PH_SCRIPT_INIT_436990,
    T26_PH_N
};

/* PC-sample buckets used by the monitor sampler (no per-block hook). */
enum {
    T26_PC_NPA = 0,
    T26_PC_IMG,
    T26_PC_CFG_FIND,
    T26_PC_CFG_LINE,
    T26_PC_CFG_PARSE,
    T26_PC_CFG_BLOCK,
    T26_PC_CFG_TOKENS,
    T26_PC_CFG_APPLY,
    T26_PC_CFG_OTHER,
    T26_PC_SCRIPT_INIT,
    T26_PC_SCENE_SPAWN,
    T26_PC_FRAME_INIT,
    T26_PC_FRAME_UPDATE,
    T26_PC_FRAME_PRESENT,
    T26_PC_GATE_WAIT,
    T26_PC_OTHER,
    T26_PC_N
};

typedef struct {
    uint32_t seq;
    uint32_t tid;
    uint32_t gen;
    uint32_t kind;
    uint32_t pc;
    uint32_t caller;
    uint32_t a, b, c, d;
    uint32_t ret;
    uint32_t flags;        /* bit0 cpu_ok, bit1 gate_closed, bit2 dropped */
    uint32_t gate_tid;
    uint64_t tick;
    uint64_t dt;
    uint64_t cpu;
    uint64_t val;
} T26Event;

typedef struct {
    volatile uint32_t ver;
    uint32_t pad;
    T26Event ev;
} T26EventSlot;

typedef struct {
    uint32_t seq;
    uint32_t active;
    uint32_t kind;          /* 1 SMO, 2 WMO */
    uint32_t tid, gen;
    uint32_t pc, caller;    /* import call pc and direct return address */
    uint32_t wf_pc, wf_caller, wf_mask, wf_extra, wf_req_ms;
    uint32_t count, wait_all, req_ms, kinds;
    uint32_t tokens[4], serials[4], hkinds[4], sigs[4];
    uint32_t gate_token, gate_in_handles;
    uint32_t gate_state_begin, gate_tid_begin, closer_at_end, same_thread;
    uint32_t loops, cv_waits, cv_timeouts, cv_skipped, cv_rc_last;
    uint32_t last_slice_ms;
    uint32_t ret, first_ready, flags, cpu_ok;
    uint32_t last_ready_mask, timed_out;
    uint64_t entry_tick, start_tick, return_tick, elapsed;
    uint64_t deadline_tick;
    uint64_t entry_cpu, return_cpu;
    uint64_t lock_total, lock_max;
    uint64_t scan_total, scan_max;
    uint64_t commit_total, commit_max;
    uint64_t unlock_total, unlock_max;
    uint64_t deadline_total, deadline_max;
    uint64_t cv_total, cv_max;
    uint64_t cv_lock_total, cv_lock_max;
    uint64_t cv_wait_total, cv_wait_max;
    uint64_t cv_unlock_total, cv_unlock_max;
    uint64_t rescan_total, rescan_max;
    uint64_t last_tick_entry, last_tick_start;
    uint64_t last_tick_lock_before, last_tick_lock_after;
    uint64_t last_tick_scan_end, last_tick_commit_end, last_tick_unlock;
    uint64_t last_tick_cv_entry, last_tick_cv_locked;
    uint64_t last_tick_cv_before, last_tick_cv_after, last_tick_cv_unlock;
    uint64_t last_tick_deadline, last_tick_return;
} T26Wait;

typedef struct {
    volatile uint32_t ver;
    uint32_t pad;
    T26Wait w;
} T26WaitSlot;

typedef struct {
    uint32_t active;
    uint32_t valid;
    uint32_t gen;
    uint32_t caller;
    uint32_t mask, extra, req_ms;
    uint64_t tick, cpu;
    uint32_t cpu_ok;
} T26WfPending;

typedef struct {
    volatile uint32_t valid;
    uint32_t frame;
    uint64_t publish_tick;
    uint64_t dt_ticks;
    uint64_t draw_us, pace_us, sleep_us, gatewait_us, gate_us;
    uint64_t cpu_raw;
    uint32_t cpu_ok;
    uint32_t gate_closed, gate_tid;
    uint32_t audio_underruns, audio_append_bad, audio_inflight;
    uint32_t pad;
    uint64_t audio_mix_max_us;
} T26FrameSnap;

typedef struct {
    uint32_t seq;            /* guest frame sequence */
    uint32_t frame;          /* frame index */
    uint32_t content_hash;
    uint32_t submitted;
    uint32_t gate_closed_pub, gate_tid_pub;
    uint32_t gate_closed_sub, gate_tid_sub;
    uint32_t audio_underruns, audio_append_bad, audio_inflight;
    uint32_t cpu_ok;
    uint64_t publish_tick, ready_tick, acquired_tick, submit_tick;
    uint64_t dt_ticks, draw_us, pace_us, sleep_us, gatewait_us, gate_us;
    uint64_t pub_to_ready_us, ready_to_submit_us, submit_us;
    uint64_t cpu_raw;
    uint64_t audio_mix_max_us;
} T26FrameOut;

typedef struct {
    uint64_t calls, ticks, max_ticks, cpu_delta;
    uint32_t cpu_ok;
} T26PhaseAgg;

static int b04_t26_on;
static int b04_t26_inited;
static char b04_t26_clock[16] = "off";

static T26EventSlot *t26_events;
static volatile uint32_t t26_event_seq[T26_TIDS];
static uint32_t t26_event_local[T26_TIDS];
static uint32_t t26_event_sent[T26_TIDS];
static uint64_t t26_event_overwritten;
static uint64_t t26_event_dropped;
static uint64_t t26_event_last_tick[T26_TIDS];

static T26WaitSlot *t26_waits;
static volatile uint32_t t26_wait_seq[T26_TIDS];
static uint32_t t26_wait_local[T26_TIDS];
static uint32_t t26_wait_sent[T26_TIDS];
static uint64_t t26_wait_overwritten;
static uint64_t t26_wait_dropped;
static T26Wait t26_wctx[T26_TIDS];
static T26WfPending t26_wfpend[T26_TIDS];

static T26FrameSnap *t26_fsnap;
static T26FrameOut *t26_fout;
static volatile uint32_t t26_fout_count;
static volatile uint32_t t26_fout_full;

static volatile uint32_t t26_gate_closed;
static volatile uint32_t t26_gate_closer_tid;
static volatile uint64_t t26_gate_closed_since;
static volatile uint64_t t26_gate_open_ticks;
static volatile uint32_t t26_gate_opens;

static volatile uint32_t t26_story_started;
static volatile uint32_t t26_first_frame_seq;
static volatile uint32_t t26_first_frame_gate_seq;
static volatile uint32_t t26_gate_open_wait_frame;
static uint64_t t26_story_tick;
static uint64_t t26_first_frame_tick;
static uint64_t t26_first_frame_gate_tick;
static uint64_t t26_last_gate_open_tick;

static uint32_t t26_thread_gen[T26_TIDS];
static uint32_t t26_thread_start_va[T26_TIDS];
static uint32_t t26_thread_token[T26_TIDS];
static volatile uint32_t t26_watch_tokens[T26_WATCH_TOKENS];
static volatile uint64_t t26_watch_tick[T26_WATCH_TOKENS];
static volatile uint32_t t26_watch_pos;
static volatile uint32_t t26_gen_next = 1u;

static T26PhaseAgg t26_phase[T26_TIDS][T26_PH_N];
static uint32_t t26_pc_samples[T26_TIDS][T26_PC_N];
static uint32_t t26_pc_total[T26_TIDS];

static volatile uint32_t t26_audio_underruns;
static volatile uint32_t t26_audio_append_bad;
static volatile uint32_t t26_audio_inflight;
static volatile uint64_t t26_audio_mix_max_us;

/* Forward declarations for hooks/reset helpers resolved later in the same TU. */
static void b04_t26_event_push(uint32_t kind, uint32_t pc, uint32_t caller,
                               uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                               uint64_t val, uint32_t ret, int want_cpu);

static inline uint32_t b04_t26_ld32(const volatile uint32_t *p)
{
#ifdef _MSC_VER
    return (uint32_t)InterlockedCompareExchange((volatile LONG *)p, 0, 0);
#else
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
#endif
}

static inline void b04_t26_st32(volatile uint32_t *p, uint32_t v)
{
#ifdef _MSC_VER
    InterlockedExchange((volatile LONG *)p, (LONG)v);
#else
    __atomic_store_n(p, v, __ATOMIC_RELEASE);
#endif
}

static inline uint64_t b04_t26_tick(void)
{
#ifdef __SWITCH__
    return armGetSystemTick();
#else
    return b04_p2_now_us();
#endif
}

static inline int b04_t26_valid_tid(int tid)
{
    return tid >= 0 && (unsigned)tid < T26_TIDS;
}

static inline uint64_t b04_t26_to_us(uint64_t ticks)
{
#ifdef __SWITCH__
    return (ticks * 5ull) / 96ull;
#else
    return ticks;   /* Win64 t26 clock is already QPC microseconds */
#endif
}

static inline uint64_t b04_t26_ticks_per_ms(void)
{
#ifdef __SWITCH__
    return 19200ull;
#else
    return 1000ull;  /* microseconds */
#endif
}

static inline void t26_watch_add(uint32_t token)
{
    uint32_t pos;
    if (token == 0u) return;
    pos = b04_t26_ld32(&t26_watch_pos) + 1u;
    t26_watch_tokens[pos & (T26_WATCH_TOKENS - 1u)] = token;
    t26_watch_tick[pos & (T26_WATCH_TOKENS - 1u)] = b04_t26_tick();
    b04_t26_st32(&t26_watch_pos, pos);
}

static int t26_watch_has(uint32_t token)
{
    unsigned i;
    uint64_t now;
    if (token == 0u) return 0;
    now = b04_t26_tick();
    for (i = 0u; i < T26_WATCH_TOKENS; ++i) {
        if (t26_watch_tokens[i] != token) continue;
        if (now >= t26_watch_tick[i] &&
            now - t26_watch_tick[i] <= 2000ull * b04_t26_ticks_per_ms())
            return 1;
    }
    return 0;
}

static inline uint32_t b04_t26_gen_now(void)
{
    int tid = b04_thread_id;
    if (!b04_t26_valid_tid(tid)) return 0u;
    if (t26_thread_gen[tid] != 0u) return t26_thread_gen[tid];
    if (tid == 0) return 1u;          /* main thread */
    return (uint32_t)tid + 1000u;     /* host/unknown, not reused guest slot */
}

static inline int b04_t26_gate_is_closed(void)
{
    return b04_t26_ld32(&t26_gate_closed) != 0u;
}

static inline uint32_t b04_t26_gate_tid(void)
{
    return b04_t26_ld32(&t26_gate_closer_tid);
}

static inline uint64_t b04_t26_closed_total_at(uint64_t now)
{
    uint64_t total = t26_gate_open_ticks;
    uint32_t closed = b04_t26_ld32(&t26_gate_closed);
    uint64_t since;
    if (!closed) return total;
    /* 64-bit aligned read of a monotonic tick; a torn combination is
     * bounded to a single diagnostic sample and never feeds the engine. */
    since = t26_gate_closed_since;
    if (since != 0u && now > since) total += now - since;
    return total;
}

static int b04_t26_read_guest32(uint32_t va, uint32_t *out)
{
    if (out == NULL || va == 0u) return 0;
    if (b04_range_name(va, 4u, NULL) == NULL) return 0;
    *out = b04_read32(va);
    return 1;
}

static inline T26EventSlot *t26_ev_slot(unsigned tid, uint32_t seq)
{
    return &t26_events[(size_t)tid * T26_EVENT_RING +
                       (seq & (T26_EVENT_RING - 1u))];
}

static inline T26WaitSlot *t26_wait_slot(unsigned tid, uint32_t seq)
{
    return &t26_waits[(size_t)tid * T26_WAIT_RING +
                      (seq & (T26_WAIT_RING - 1u))];
}

/* ---- event ring (single producer per thread, monitor consumer) ---------- */
static void b04_t26_event_push(uint32_t kind, uint32_t pc, uint32_t caller,
                               uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                               uint64_t val, uint32_t ret, int want_cpu)
{
    int tid;
    uint32_t seq;
    uint64_t now, dt, cpu = 0;
    T26EventSlot *slot;
    T26Event *e;
    int cpu_ok = 0;
    if (!b04_t26_on) return;
    tid = b04_thread_id;
    if (!b04_t26_valid_tid(tid)) {
        ++t26_event_dropped;
        return;
    }
    now = b04_t26_tick();
    seq = ++t26_event_local[tid];
    dt = t26_event_last_tick[tid] ? (now - t26_event_last_tick[tid]) : 0u;
    t26_event_last_tick[tid] = now;
    if (want_cpu) cpu_ok = b04_t04r_thread_tick(&cpu);
    slot = t26_ev_slot((unsigned)tid, seq);
    b04_t26_st32(&slot->ver, seq * 2u + 1u);
    e = &slot->ev;
    e->seq = seq;
    e->tid = (uint32_t)tid;
    e->gen = b04_t26_gen_now();
    e->kind = kind;
    e->pc = pc ? pc : (uint32_t)g_insn_pc;
    e->caller = caller;
    e->a = a; e->b = b; e->c = c; e->d = d;
    e->ret = ret;
    e->flags = (cpu_ok ? 1u : 0u) |
               (b04_t26_gate_is_closed() ? 2u : 0u);
    e->gate_tid = b04_t26_gate_tid();
    e->tick = now;
    e->dt = dt;
    e->cpu = cpu;
    e->val = val;
    b04_t26_st32(&slot->ver, seq * 2u);
    b04_t26_st32(&t26_event_seq[tid], seq);
}

/* ---- wait context helpers ---------------------------------------------- */
static inline int b04_t26_wait_active_here(void)
{
    int tid = b04_thread_id;
    return b04_t26_on && b04_t26_valid_tid(tid) && t26_wctx[tid].active != 0u;
}

static inline uint64_t b04_t26_wait_now(void)
{
    return b04_t26_wait_active_here() ? b04_t26_tick() : 0ull;
}

static inline void b04_t26_wait_tick(uint32_t ph, uint64_t t0, uint64_t t1)
{
    int tid;
    T26Wait *w;
    uint64_t dt;
    if (!b04_t26_on || t0 == 0ull || t1 < t0) return;
    tid = b04_thread_id;
    if (!b04_t26_valid_tid(tid)) return;
    w = &t26_wctx[tid];
    if (!w->active) return;
    dt = t1 - t0;
    switch (ph) {
    case 0: w->lock_total += dt; if (dt > w->lock_max) w->lock_max = dt; break;
    case 1: w->scan_total += dt; if (dt > w->scan_max) w->scan_max = dt; break;
    case 2: w->commit_total += dt; if (dt > w->commit_max) w->commit_max = dt; break;
    case 3: w->unlock_total += dt; if (dt > w->unlock_max) w->unlock_max = dt; break;
    case 4: w->deadline_total += dt; if (dt > w->deadline_max) w->deadline_max = dt; break;
    case 5: w->rescan_total += dt; if (dt > w->rescan_max) w->rescan_max = dt; break;
    default: break;
    }
}

static int b04_t26_cv_timing_active(void)
{
    return b04_t26_wait_active_here();
}

static void b04_t26_cv_record(uint64_t entry, uint64_t lock0, uint64_t lock1,
                              uint64_t cv0, uint64_t cv1, uint64_t unlock0,
                              uint64_t unlock1, uint64_t exit,
                              int woken, int checked, uint64_t timeout_ns)
{
    int tid;
    T26Wait *w;
    uint64_t dt;
    if (!b04_t26_on) return;
    tid = b04_thread_id;
    if (!b04_t26_valid_tid(tid)) return;
    w = &t26_wctx[tid];
    if (!w->active) return;
    if (checked) {
        ++w->cv_waits;
        dt = cv1 >= cv0 ? cv1 - cv0 : 0u;
        w->cv_wait_total += dt;
        if (dt > w->cv_wait_max) w->cv_wait_max = dt;
        if (!woken) ++w->cv_timeouts;
        w->cv_rc_last = woken ? 0u : 1u;
    } else {
        ++w->cv_skipped;
    }
    dt = lock1 >= lock0 ? lock1 - lock0 : 0u;
    w->cv_lock_total += dt;
    if (dt > w->cv_lock_max) w->cv_lock_max = dt;
    dt = unlock1 >= unlock0 ? unlock1 - unlock0 : 0u;
    w->cv_unlock_total += dt;
    if (dt > w->cv_unlock_max) w->cv_unlock_max = dt;
    dt = exit >= entry ? exit - entry : 0u;
    w->cv_total += dt;
    if (dt > w->cv_max) w->cv_max = dt;
    w->last_slice_ms = (uint32_t)(timeout_ns / 1000000ull);
    w->last_tick_cv_entry = entry;
    w->last_tick_cv_locked = lock1;
    w->last_tick_cv_before = checked ? cv0 : lock1;
    w->last_tick_cv_after = checked ? cv1 : lock1;
    w->last_tick_cv_unlock = unlock1;
}

/* Called from b04_note_pc() for the pre-existing 0x480750 entry note.
 * The generated function calls B04_NOTE_PC before touching its stack, so
 * g_esp[0] is the real guest return address (0x448D3E / 0x448D93 etc.) and
 * g_esp[4..12] are (mask, extra_handle, timeout_ms). */
static void b04_t26_note_pc(uint32_t pc, const char *what)
{
    uint32_t espv, ret = 0, mask = 0, extra = 0, req = 0;
    uint32_t okret, okargs = 0, cpu_ok = 0;
    uint64_t tick, cpu = 0;
    int tid;
    T26WfPending *p;
    (void)what;
    if (!b04_t26_on || pc != 0x00480750u) return;
    espv = g_esp;
    okret = b04_t26_read_guest32(espv, &ret);
    if (b04_t26_read_guest32(espv + 4u, &mask) &&
        b04_t26_read_guest32(espv + 8u, &extra) &&
        b04_t26_read_guest32(espv + 12u, &req)) okargs = 1u;
    /* Zero-timeout polls are not pacing/handoff waits; keep the ring bounded
     * and preserve the positive/infinite waits that matter to P0. */
    if (!okargs || req == 0u) return;
    tick = b04_t26_tick();
    tid = b04_thread_id;
    if (b04_t26_valid_tid(tid)) {
        p = &t26_wfpend[tid];
        p->active = 1u;
        p->valid = okret ? 1u : 0u;
        p->gen = b04_t26_gen_now();
        p->caller = ret;
        p->mask = okargs ? mask : 0u;
        p->extra = okargs ? extra : 0u;
        p->req_ms = okargs ? req : 0u;
        p->tick = tick;
        p->cpu = 0;
        p->cpu_ok = 0;
    }
    b04_t26_event_push(T26_EV_WCF_ENTRY, 0x00480750u, okret ? ret : 0u,
                       okargs ? mask : 0u, okargs ? extra : 0u,
                       okargs ? req : 0u,
                       (uint32_t)(okret ? 1u : 0u) |
                       ((b04_t26_valid_tid(tid) ? t26_thread_gen[tid] : 0u) & 0xFFFFu),
                       tick, 0u, 0);
}

/* ---- phase aggregation -------------------------------------------------- */
static void b04_t26_phase_add(uint32_t ph, uint64_t t0, uint64_t t1,
                              uint64_t cpu0, int cpu_ok)
{
    int tid;
    T26PhaseAgg *a;
    uint64_t cpu1 = 0;
    if (!b04_t26_on || ph >= T26_PH_N || t0 == 0ull || t1 < t0) return;
    tid = b04_thread_id;
    if (!b04_t26_valid_tid(tid)) return;
    a = &t26_phase[tid][ph];
    ++a->calls;
    a->ticks += t1 - t0;
    if (t1 - t0 > a->max_ticks) a->max_ticks = t1 - t0;
    if (cpu_ok) {
        if (b04_t04r_thread_tick(&cpu1) && cpu1 >= cpu0) a->cpu_delta += cpu1 - cpu0;
        a->cpu_ok = 1u;
    }
}

#endif /* B04_T26_CORE_INC */
