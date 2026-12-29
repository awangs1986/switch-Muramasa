/* PLANB T25: opt-in diagnostics and native fast paths.
 *
 * Everything in this file is default OFF.  The individual switches are
 * independent marker files on Switch and environment variables on Win64:
 *   b04-t25-npa.txt       / B04_T25_NPA        P0a NPA copy + metadata/payload cache
 *   b04-t25-gate.txt      / B04_T25_GATE       P0b event-driven gate hint wait
 *   b04-t25-sidx.txt      / B04_T25_SIDX       P1 script-index result cache
 *   b04-t25-gpu.txt       / B04_T25_GPU        P2 coalesced resident-pool flushes
 *   b04-t25-prof.txt      / B04_T25_PROF       P0a per-range profile (PC slow path)
 *   b04-t25-gate-trace.txt/ B04_T25_GATE_TRACE P0b handoff trace
 *   b04-t25-frame.txt     / B04_T25_FRAME      P1 per-frame phase CSV
 *
 * No new path changes guest inputs, waits, output or scheduling.  Each
 * switch has a byte/state/fallback check in b04_t25_selftest() or its
 * feature-specific verification run. */

static int b04_t25_npa_on;
static int b04_t25_gate_on;
static int b04_t25_sidx_on;
static int b04_t25_gpu_on;
static int b04_t25_prof_on;
static int b04_t25_gate_trace_on;
static int b04_t25_frame_on;
static int b04_t25_inited;
static const char *t25_game_root_override;

static void t25_npa_report(void);
static void t25_sidx_report(void);
static uint64_t t25_npa_fast_calls;
static uint64_t t25_sidx_cache_hits;
static uint64_t t25_sidx_cache_misses;

static inline uint64_t b04_t25_now_tick(void)
{
#ifdef __SWITCH__
    return armGetSystemTick();
#else
    return b04_cyc_now();
#endif
}

int b04_t25_gpu_enabled(void) { return b04_t25_gpu_on; }
static int b04_t25_sidx_enabled(void) { return b04_t25_sidx_on; }
static int b04_t25_gate_enabled(void) { return b04_t25_gate_on; }
static int b04_t25_frame_enabled(void) { return b04_t25_frame_on; }

static int t25_read_option(const char *file, const char *env_name, char *out, size_t cap)
{
    char tmp[48] = {0};
#ifdef __SWITCH__
    char path[160];
    (void)env_name;
    snprintf(path, sizeof(path), "sdmc:/muramasa/%s", file);
    FILE *f = fopen(path, "rb");
    if (f != NULL) {
        if (!fgets(tmp, sizeof(tmp), f)) tmp[0] = 0;
        fclose(f);
    }
#else
    const char *v = getenv(env_name);
    if (v != NULL && strlen(v) < sizeof(tmp)) memcpy(tmp, v, strlen(v) + 1u);
#endif
    tmp[strcspn(tmp, "\r\n \t")] = 0;
    if (out != NULL && cap != 0u) {
        snprintf(out, cap, "%s", tmp);
    }
    return tmp[0] != 0 && strcmp(tmp, "0") != 0 && strcmp(tmp, "off") != 0;
}

static int t25_opt_native(const char *file, const char *env_name)
{
    char v[48];
    if (!t25_read_option(file, env_name, v, sizeof(v))) return 0;
    return !strcmp(v, "native") || !strcmp(v, "on") || !strcmp(v, "1");
}

/* ---- T25 range / stage profiler (opt-in) -------------------------------- */
enum {
    T25_PB_NPA_401360 = 0,
    T25_PB_IMG_464DD8,
    T25_PB_474_3A0,
    T25_PB_474_420,
    T25_PB_474_620,
    T25_PB_474_6F0,
    T25_PB_474_920,
    T25_PB_474_F00,
    T25_PB_N
};
static const char *const t25_pb_names[T25_PB_N] = {
    "npa_401360", "img_464dd8", "cfg_4743a0", "cfg_474420",
    "cfg_474620", "cfg_4746f0", "cfg_474920", "cfg_474f00"
};
typedef struct {
    uint64_t ticks;
    uint64_t calls;
    uint64_t blocks;
    uint64_t over_ticks;
    uint64_t max_ticks;
} T25ProfBucket;
static T25ProfBucket t25_prof_th[B04_LIVE_MAX][T25_PB_N];
static uint32_t t25_prev_pc[B04_LIVE_MAX];
static uint64_t t25_prev_cyc[B04_LIVE_MAX];
static uint32_t t25_prev_valid[B04_LIVE_MAX];

static int t25_pc_bucket(uint32_t pc)
{
    if (pc >= 0x464DD8u && pc < 0x464E14u) return T25_PB_IMG_464DD8;
    if (pc >= 0x4743A0u && pc < 0x474420u) return T25_PB_474_3A0;
    if (pc >= 0x474420u && pc < 0x47460Du) return T25_PB_474_420;
    if (pc >= 0x474620u && pc < 0x4746E5u) return T25_PB_474_620;
    if (pc >= 0x4746F0u && pc < 0x47491Cu) return T25_PB_474_6F0;
    if (pc >= 0x474920u && pc < 0x474EF2u) return T25_PB_474_920;
    if (pc >= 0x474F00u && pc < 0x474FF2u) return T25_PB_474_F00;
    return -1;
}

static void t25_prof_pc_block(uint32_t pc)
{
    unsigned tid;
    uint64_t now;
    int b;
    if (!b04_t25_prof_on) return;
    tid = (unsigned)b04_thread_id;
    if (tid >= B04_LIVE_MAX) return;
    now = b04_cyc_now();
    if (t25_prev_valid[tid]) {
        b = t25_pc_bucket(t25_prev_pc[tid]);
        if (b >= 0) {
            uint64_t dt = now - t25_prev_cyc[tid];
            uint64_t cap = (b04_prof_cyc_per_ms > 1u ? b04_prof_cyc_per_ms : 19200u) * 2u;
            T25ProfBucket *x = &t25_prof_th[tid][b];
            ++x->blocks;
            if (dt > cap) x->over_ticks += dt;
            else x->ticks += dt;
            if (dt > x->max_ticks) x->max_ticks = dt;
        }
    }
    t25_prev_pc[tid] = pc;
    t25_prev_cyc[tid] = now;
    t25_prev_valid[tid] = 1u;
}

static uint64_t t25_prof_begin(void)
{
    return b04_t25_prof_on ? b04_cyc_now() : 0ull;
}

static void t25_prof_end(int bucket, uint64_t start)
{
    unsigned tid;
    uint64_t dt;
    T25ProfBucket *x;
    if (!start || !b04_t25_prof_on || bucket < 0 || bucket >= T25_PB_N) return;
    tid = (unsigned)b04_thread_id;
    if (tid >= B04_LIVE_MAX) return;
    dt = b04_cyc_now() - start;
    x = &t25_prof_th[tid][bucket];
    x->ticks += dt;
    ++x->calls;
    if (dt > x->max_ticks) x->max_ticks = dt;
}

/* Image path timer spans the whole generated 0x464DD8 sequence: M16 hook,
 * native decoder hook, and (on a miss) the lifted block up to 0x464E14. */
static uint64_t t25_img_start[B04_LIVE_MAX];
static uint32_t t25_img_active[B04_LIVE_MAX];
static uint32_t t25_img_hits, t25_img_misses;

static void t25_image_begin(void)
{
    unsigned tid;
    if (!b04_t25_prof_on) return;
    tid = (unsigned)b04_thread_id;
    if (tid >= B04_LIVE_MAX || t25_img_active[tid]) return;
    t25_img_active[tid] = 1u;
    t25_img_start[tid] = b04_cyc_now();
}

static void t25_image_end(int hit)
{
    unsigned tid;
    uint64_t dt;
    T25ProfBucket *x;
    if (!b04_t25_prof_on) return;
    tid = (unsigned)b04_thread_id;
    if (tid >= B04_LIVE_MAX || !t25_img_active[tid]) return;
    dt = b04_cyc_now() - t25_img_start[tid];
    t25_img_active[tid] = 0u;
    x = &t25_prof_th[tid][T25_PB_IMG_464DD8];
    x->ticks += dt;
    ++x->calls;
    if (dt > x->max_ticks) x->max_ticks = dt;
    if (hit) ++t25_img_hits; else ++t25_img_misses;
}

/* ---- P0b gate ownership / wait provenance trace ------------------------- */
#define T25_GATE_CAP 16384u
typedef struct {
    uint64_t tick;
    uint64_t cpu_ticks;
    uint64_t wait_tick;
    uint64_t gap_us, wait_age_us;
    uint32_t op;          /* 1 set, 2 reset, 3 wait begin, 4 wait end */
    uint32_t tid;
    uint32_t pc;
    uint32_t peer_tid;
    uint32_t cross;
    uint32_t state_before;
    uint32_t state_after;
    uint32_t redundant;
    uint32_t wait_tid;
    uint32_t wait_pc;
    uint32_t wait_kind;
    uint32_t wait_ms;
    uint32_t wait_ret;
    uint32_t cpu_ok;
} T25GateEvent;
static T25GateEvent t25_gate_ring[T25_GATE_CAP];
static volatile uint32_t t25_gate_count;
static volatile uint32_t t25_gate_sent;
static volatile uint64_t t25_gate_last_mut_tick;
static volatile uint32_t t25_gate_last_mut_tid;
static volatile uint32_t t25_gate_last_mut_op;
static volatile uint32_t t25_gate_state;
static volatile uint32_t t25_gate_owner_tid;
static volatile uint32_t t25_gate_owner_valid;
typedef struct {
    volatile uint32_t active;
    volatile uint32_t tid;
    volatile uint32_t pc;
    volatile uint32_t kind;
    volatile uint32_t ms;
    volatile uint32_t token;
    volatile uint64_t tick;
    volatile uint32_t ret;
    volatile uint32_t recorded;
} T25WaitTrack;
static T25WaitTrack t25_gate_waiters[B04_LIVE_MAX];

static void t25_gate_trace_reset_wait(uint32_t tid)
{
    if (tid < B04_LIVE_MAX) t25_gate_waiters[tid].active = 0u;
}

static void t25_gate_wait_begin(uint32_t kind, uint32_t ms, uint32_t token)
{
    unsigned tid;
    if (!b04_t25_gate_trace_on) return;
    tid = (unsigned)b04_thread_id;
    if (tid >= B04_LIVE_MAX) return;
    T25WaitTrack *w = &t25_gate_waiters[tid];
    /* Serialize diagnostic records with gate mutations. Never hold the
     * lock while waiting. Publish only records that are fully initialized. */
    if (!ms) return;
    b04_obj_lock();
    w->tid = tid;
    w->pc = (uint32_t)g_insn_pc;
    w->kind = kind;
    w->ms = ms;
    w->token = token;
    w->tick = b04_cyc_now();
    w->ret = 0xFFFFFFFFu;
    w->recorded = (ms == UINT32_MAX || ms >= 1000u) ? 1u : 0u;
    b04_atomic_store_u32(&w->active, 1u);
    if (b04_t25_gate_trace_on && w->recorded && b04_atomic_load_u32(&t25_gate_count) < T25_GATE_CAP) {
        uint32_t i = b04_atomic_load_u32(&t25_gate_count);
        if (i < T25_GATE_CAP) {
            T25GateEvent *e = &t25_gate_ring[i];
            memset(e, 0, sizeof(*e));
            e->tick = b04_t25_now_tick();
            e->op = 3u;
            e->tid = tid;
            e->pc = w->pc;
            e->state_before = t25_gate_state;
            e->state_after = e->state_before;
            e->wait_tid = tid;
            e->wait_pc = w->pc;
            e->wait_kind = kind;
            e->wait_ms = ms;
            e->wait_tick = w->tick;
            b04_atomic_store_u32(&t25_gate_count, i+1u);
        }
    }
    b04_obj_unlock();
}

static void t25_gate_wait_end(uint32_t ret)
{
    unsigned tid;
    if (!b04_t25_gate_trace_on) return;
    tid = (unsigned)b04_thread_id;
    if (tid >= B04_LIVE_MAX) return;
    T25WaitTrack *w = &t25_gate_waiters[tid];
    if (!w->active) return;
    b04_obj_lock();
    w->ret = ret;
    if (w->recorded && t25_gate_count < T25_GATE_CAP) {
        uint32_t i = b04_atomic_load_u32(&t25_gate_count);
        if (i < T25_GATE_CAP) {
            T25GateEvent *e = &t25_gate_ring[i];
            memset(e, 0, sizeof(*e));
            e->tick = b04_t25_now_tick();
            e->op = 4u;
            e->tid = tid;
            e->pc = w->pc;
            e->state_before = t25_gate_state;
            e->state_after = e->state_before;
            e->wait_tid = tid;
            e->wait_pc = w->pc;
            e->wait_kind = w->kind;
            e->wait_ms = w->ms;
            e->wait_ret = ret;
            e->wait_tick = w->tick;
            b04_atomic_store_u32(&t25_gate_count, i+1u);
        }
    }
    b04_atomic_store_u32(&w->active,0u);
    b04_obj_unlock();
}

static void t25_gate_trace_mutation(int set, uint32_t token, int before, int after, int valid)
{
    uint32_t i, gate_tid;
    T25GateEvent *e;
    if (!b04_t25_gate_trace_on || !valid || token == 0u) return;
    /* Caller already matched the event before taking the object lock. */
    i = b04_atomic_load_u32(&t25_gate_count);
    if (i >= T25_GATE_CAP) return;
    e = &t25_gate_ring[i];
    memset(e, 0, sizeof(*e));
    e->tick = b04_t25_now_tick();
    e->cpu_ok = (uint32_t)b04_t04r_thread_tick(&e->cpu_ticks);
    e->op = set ? 1u : 2u;
    e->tid = (uint32_t)b04_thread_id;
    e->pc = (uint32_t)g_insn_pc;
    e->peer_tid = t25_gate_owner_tid;
    e->cross = t25_gate_owner_valid && e->peer_tid != e->tid;
    e->state_before = before ? 1u : 0u;
    e->state_after = after ? 1u : 0u;
    e->redundant = before == after ? 1u : 0u;
    if (!set && before && t25_gate_last_mut_tick) {
        e->wait_age_us = 0u;
    }
    if (set && t25_gate_last_mut_op == 2u && t25_gate_last_mut_tick != 0u) {
        uint64_t now = b04_t25_now_tick();
        uint64_t cyc_per_ms = b04_prof_cyc_per_ms > 1u ? b04_prof_cyc_per_ms : 19200u;
        if (now >= t25_gate_last_mut_tick)
            e->gap_us = (now - t25_gate_last_mut_tick) * 1000ull / cyc_per_ms;
    }
    for (gate_tid = 0u; gate_tid < B04_LIVE_MAX; ++gate_tid) {
        T25WaitTrack *w = &t25_gate_waiters[gate_tid];
        if (!w->active || w->token != token) continue;
        e->wait_tid = gate_tid;
        e->wait_pc = w->pc;
        e->wait_kind = w->kind;
        e->wait_ms = w->ms;
        e->wait_tick = w->tick;
        if (e->tick >= w->tick) {
            uint64_t cyc_per_ms = b04_prof_cyc_per_ms > 1u ? b04_prof_cyc_per_ms : 19200u;
            e->wait_age_us = (e->tick - w->tick) * 1000ull / cyc_per_ms;
        }
        break;
    }
    t25_gate_state = after ? 1u : 0u;
    t25_gate_last_mut_tick = e->tick;
    t25_gate_last_mut_tid = (uint32_t)b04_thread_id;
    t25_gate_last_mut_op = e->op;
    t25_gate_owner_tid = (uint32_t)b04_thread_id;
    t25_gate_owner_valid = 1u;
    b04_atomic_store_u32(&t25_gate_count,i+1u);
}

static void t25_gate_trace_report(void)
{
    uint32_t n = b04_atomic_load_acq_u32(&t25_gate_count);
    uint32_t i;
    uint32_t cross = 0u, redundant = 0u, waits = 0u;
    if (!b04_t25_gate_trace_on || n == 0u) return;
    if (n > T25_GATE_CAP) n = T25_GATE_CAP;
    for (i = 0u; i < n; ++i) {
        const T25GateEvent *e = &t25_gate_ring[i];
        if (e->op <= 2u) {
            if (e->cross) ++cross;
            if (e->redundant) ++redundant;
        } else if (e->op == 3u) ++waits;
    }
    char line[220];
    snprintf(line, sizeof(line),
             "T25_GATE_TRACE events=%u cross=%u redundant=%u wait_events=%u state=%u owner=%u",
             n, cross, redundant, waits, (unsigned)t25_gate_state,
             (unsigned)t25_gate_owner_tid);
    fprintf(stderr, "%s\n", line);
    b04_sw_evidence(line);
}

static void t25_gate_trace_flush(void)
{
#ifdef __SWITCH__
    static FILE *out;
    static uint32_t sent;
    static int failed;
    uint32_t n;
    if (!b04_t25_gate_trace_on || failed) return;
    if (!out) {
        out = fopen("sdmc:/muramasa/b04-t25-gate.csv", "wx");
        if (!out) {
            failed = 1;
            b04_sw_evidence("T25_GATE_TRACE open_failed");
            return;
        }
        fprintf(out, "i,tick,op,tid,pc,peer,cross,state_before,state_after,redundant,"
                     "cpu_ok,cpu_ticks,gap_us,wait_tid,wait_pc,wait_kind,wait_ms,"
                     "wait_age_us,wait_ret\n");
    }
    n = b04_atomic_load_acq_u32(&t25_gate_count);
    if (n > T25_GATE_CAP) n = T25_GATE_CAP;
    if (sent == n) return;
    if (n == T25_GATE_CAP) b04_sw_evidence("T25_GATE_TRACE capacity");
    while (sent < n) {
        const T25GateEvent *e = &t25_gate_ring[sent];
        fprintf(out, "%u,%llu,%u,%u,%u,%u,%u,%u,%u,%u,%u,%llu,%llu,%u,%u,%u,%u,%llu,%u\n",
                sent, (unsigned long long)e->tick, e->op, e->tid, e->pc,
                e->peer_tid, e->cross, e->state_before, e->state_after,
                e->redundant, e->cpu_ok, (unsigned long long)e->cpu_ticks,
                (unsigned long long)e->gap_us, e->wait_tid, e->wait_pc,
                e->wait_kind, e->wait_ms,
                (unsigned long long)e->wait_age_us, e->wait_ret);
        ++sent;
    }
    if (fflush(out) || ferror(out)) {
        failed = 1;
        b04_sw_evidence("T25_GATE_TRACE write_failed");
    }
#else
    (void)t25_gate_trace_report;
#endif
}

/* ---- P0b event-driven gate hint park ------------------------------------ */
#ifdef __SWITCH__
static UEvent t25_frame_hint;
static volatile uint32_t t25_wake_ready;
static volatile uint32_t t25_wake_failed;
static volatile uint32_t t25_park_count, t25_signal_count, t25_timeout_count;
static volatile uint32_t t25_parks_over50, t25_max_park_us;
static void t25_wake_signal(void)
{
    if (!b04_t25_gate_on || b04_atomic_load_acq_u32(&t25_wake_failed)) return;
    b04_p2_atomic_add(&t25_signal_count, 1u);
    ueventSignal(&t25_frame_hint);
}
static void t25_wake_park(void)
{
    b04_p2_atomic_add(&t25_park_count, 1u);
    uint64_t start = armGetSystemTick();
    /* The private signal is a hint. After a lost wake the real guest
     * event still needs periodic rechecking. Do not wait for an hour. */
    Result rc = waitSingle(waiterForUEvent(&t25_frame_hint), 16000000ULL);
    uint64_t us = (armGetSystemTick() - start) * 5ull / 96ull;
    if (us > 50000ull) b04_p2_atomic_add(&t25_parks_over50, 1u);
    if (us > b04_atomic_load_acq_u32(&t25_max_park_us))
        b04_atomic_store_u32(&t25_max_park_us, (uint32_t)us);
    if (rc == KERNELRESULT(TimedOut)) b04_p2_atomic_add(&t25_timeout_count, 1u);
    if (R_FAILED(rc) && rc != KERNELRESULT(TimedOut))
        b04_atomic_store_u32(&t25_wake_failed, rc);
}
static void t25_wake_report(void)
{
    if (!b04_t25_gate_on) return;
    char line[180];
    snprintf(line, sizeof(line),
             "T25_GATE park=%u signal=%u timeout=%u error=%u over50=%u max_us=%u",
             b04_atomic_load_acq_u32(&t25_park_count),
             b04_atomic_load_acq_u32(&t25_signal_count),
             b04_atomic_load_acq_u32(&t25_timeout_count),
             b04_atomic_load_acq_u32(&t25_wake_failed),
             b04_atomic_load_acq_u32(&t25_parks_over50),
             b04_atomic_load_acq_u32(&t25_max_park_us));
    b04_sw_evidence(line);
}
#else
#define t25_wake_signal() ((void)0)
#define t25_wake_park() ((void)0)
#define t25_wake_report() ((void)0)
#endif

/* ---- P1 per-frame phase trace ------------------------------------------- */
#define T25_FRAME_SLOTS 8192u
#define T25_FRAME_OUT_CAP 16384u
typedef struct {
    volatile uint32_t valid;
    uint32_t frame;
    uint64_t publish_tick;
    uint64_t dt_us, draw_us, pace_us, sleep_us, gatewait_us, gate_us;
} T25FrameSnap;
typedef struct {
    uint32_t frame;
    uint64_t publish_tick, ready_tick, submit_tick;
    uint64_t dt_us, draw_us, pace_us, sleep_us, gatewait_us, gate_us;
} T25FrameOut;
static T25FrameSnap t25_fsnap[T25_FRAME_SLOTS];
static T25FrameOut t25_fout[T25_FRAME_OUT_CAP];
static volatile uint32_t t25_fout_count;
static volatile uint32_t t25_fout_on;
static uint64_t t25_fprev_tick, t25_fprev_draw, t25_fprev_pace, t25_fprev_sleep;
static uint64_t t25_fprev_gatewait, t25_fprev_gate;
static uint64_t t25_draw_accum_us;
static volatile uint64_t t25_pace_acc_us, t25_gatewait_acc_us, t25_sleep_acc_us;

static void b04_t25_frame_add_draw_us(uint64_t us)
{
    if (b04_thread_id == 2) t25_draw_accum_us += us;
}

static void b04_t25_frame_wait_note(uint32_t pc, uint64_t begin_us, uint64_t end_us)
{
    if (!b04_t25_frame_on || b04_thread_id != 2 || end_us <= begin_us) return;
    if (pc == 0x004809A2u) t25_pace_acc_us += end_us - begin_us;
    else if (pc == 0x0044B390u || pc == 0x0044B40Fu)
        t25_gatewait_acc_us += end_us - begin_us;
}

static void b04_t25_frame_sleep_note(uint64_t us)
{
    if (b04_t25_frame_on && b04_thread_id == 2 && us) t25_sleep_acc_us += us;
}

static uint64_t t25_gate_closed_us_now(uint64_t now_us)
{
    uint64_t total = b04_diag_gate_closing_us;
    uint64_t since = b04_diag_gate_closed_since_us;
    if (since != 0u && now_us > since) total += now_us - since;
    return total;
}

void b04_t25_frame_publish(uint32_t frame)
{
    T25FrameSnap *s;
    uint64_t now_tick, now_us, gate_us;
    uint64_t dt = 0u, dd = 0u, dp = 0u, ds = 0u, dg = 0u, dgate = 0u;
    if (!b04_t25_frame_on) return;
    now_tick = b04_t25_now_tick();
    now_us = b04_p2_now_us();
    gate_us = t25_gate_closed_us_now(now_us);
    if (t25_fprev_tick != 0u) {
#ifdef __SWITCH__
        dt = (now_tick - t25_fprev_tick) * 1000000ull / 19200000ull;
#else
        {
            uint64_t cpm = b04_prof_cyc_per_ms > 1u ? b04_prof_cyc_per_ms : 1u;
            dt = (now_tick - t25_fprev_tick) * 1000ull / cpm;
        }
#endif
        dd = t25_draw_accum_us >= t25_fprev_draw ? t25_draw_accum_us - t25_fprev_draw : 0u;
        dp = t25_pace_acc_us >= t25_fprev_pace
                 ? t25_pace_acc_us - t25_fprev_pace : 0u;
        ds = t25_sleep_acc_us >= t25_fprev_sleep
                 ? t25_sleep_acc_us - t25_fprev_sleep : 0u;
        dg = t25_gatewait_acc_us >= t25_fprev_gatewait
                 ? t25_gatewait_acc_us - t25_fprev_gatewait : 0u;
        dgate = gate_us >= t25_fprev_gate ? gate_us - t25_fprev_gate : 0u;
    }
    t25_fprev_tick = now_tick;
    t25_fprev_draw = t25_draw_accum_us;
    t25_fprev_pace = t25_pace_acc_us;
    t25_fprev_sleep = t25_sleep_acc_us;
    t25_fprev_gatewait = t25_gatewait_acc_us;
    t25_fprev_gate = gate_us;
    s = &t25_fsnap[frame & (T25_FRAME_SLOTS - 1u)];
    s->valid = 0u;
    s->frame = frame;
    s->publish_tick = now_tick;
    s->dt_us = dt; s->draw_us = dd; s->pace_us = dp; s->sleep_us = ds;
    s->gatewait_us = dg; s->gate_us = dgate;
    b04_atomic_store_u32(&s->valid, 1u);
}

void b04_t25_frame_submit(uint32_t seq, uint64_t ready, uint64_t end)
{
    uint32_t idx, n;
    T25FrameOut *o;
    const T25FrameSnap *s;
    if (!b04_t25_frame_on) return;
    n = b04_atomic_load_acq_u32(&t25_fout_count);
    if (n >= T25_FRAME_OUT_CAP) { t25_fout_on = 2u; return; }
    o = &t25_fout[n];
    memset(o, 0, sizeof(*o));
    o->frame = seq;
    o->ready_tick = ready;
    o->submit_tick = end;
    s = &t25_fsnap[seq & (T25_FRAME_SLOTS - 1u)];
    if (b04_atomic_load_acq_u32(&s->valid) && s->frame == seq) {
        o->publish_tick = s->publish_tick;
        o->dt_us = s->dt_us; o->draw_us = s->draw_us; o->pace_us = s->pace_us;
        o->sleep_us = s->sleep_us; o->gatewait_us = s->gatewait_us;
        o->gate_us = s->gate_us;
    }
    b04_atomic_store_u32(&t25_fout_count, n + 1u);
}

static void b04_t25_frame_flush(void)
{
#ifdef __SWITCH__
    static FILE *out;
    static uint32_t sent;
    static int failed;
    uint32_t n;
    if (!b04_t25_frame_on || failed) return;
    if (!out) {
        out = fopen("sdmc:/muramasa/b04-t25-frame.csv", "wx");
        if (!out) {
            failed = 1;
            b04_sw_evidence("T25_FRAME open_failed");
            return;
        }
        fprintf(out, "index,seq,publish_tick,ready_tick,submit_tick,dt_us,draw_us,"
                     "pace_us,sleep_us,gatewait_us,gate_us,pub_to_ready_us,ready_to_submit_us\n");
    }
    n = b04_atomic_load_acq_u32(&t25_fout_count);
    while (sent < n) {
        const T25FrameOut *o = &t25_fout[sent];
        uint64_t pub_ready = (o->publish_tick && o->ready_tick >= o->publish_tick)
                                 ? (o->ready_tick - o->publish_tick) * 5ull / 96ull : 0u;
        uint64_t ready_sub = (o->submit_tick >= o->ready_tick)
                                 ? (o->submit_tick - o->ready_tick) * 5ull / 96ull : 0u;
        fprintf(out, "%u,%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
                sent, o->frame, (unsigned long long)o->publish_tick,
                (unsigned long long)o->ready_tick, (unsigned long long)o->submit_tick,
                (unsigned long long)o->dt_us, (unsigned long long)o->draw_us,
                (unsigned long long)o->pace_us, (unsigned long long)o->sleep_us,
                (unsigned long long)o->gatewait_us, (unsigned long long)o->gate_us,
                (unsigned long long)pub_ready, (unsigned long long)ready_sub);
        ++sent;
    }
    if (fflush(out) || ferror(out)) {
        failed = 1;
        b04_sw_evidence("T25_FRAME write_failed");
    } else if (t25_fout_on == 2u && n >= T25_FRAME_OUT_CAP) {
        b04_sw_evidence("T25_FRAME capacity");
        t25_fout_on = 3u;
    }
#endif
}

/* ---- startup config / reporting ---------------------------------------- */
static int b04_t25_selftest_all(void);

static void b04_t25_init(void)
{
    if (b04_t25_inited) return;
    b04_t25_inited = 1;
    b04_t25_npa_on = t25_opt_native("b04-t25-npa.txt", "B04_T25_NPA");
    b04_t25_gate_on = t25_opt_native("b04-t25-gate.txt", "B04_T25_GATE");
    b04_t25_sidx_on = t25_opt_native("b04-t25-sidx.txt", "B04_T25_SIDX");
    b04_t25_gpu_on = t25_opt_native("b04-t25-gpu.txt", "B04_T25_GPU");
    b04_t25_prof_on = t25_read_option("b04-t25-prof.txt", "B04_T25_PROF", NULL, 0u);
    b04_t25_gate_trace_on = t25_read_option("b04-t25-gate-trace.txt", "B04_T25_GATE_TRACE", NULL, 0u);
    b04_t25_frame_on = t25_read_option("b04-t25-frame.txt", "B04_T25_FRAME", NULL, 0u);
#ifdef __SWITCH__
    if (b04_t25_gate_on) ueventCreate(&t25_frame_hint, true);
#endif
    if (b04_t25_prof_on || b04_t25_gate_trace_on || b04_t25_frame_on) b04_prof_calibrate();
    char line[200];
    snprintf(line, sizeof(line),
             "T25 config npa=%d gate=%d sidx=%d gpu=%d prof=%d gate_trace=%d frame=%d",
             b04_t25_npa_on, b04_t25_gate_on, b04_t25_sidx_on, b04_t25_gpu_on,
             b04_t25_prof_on, b04_t25_gate_trace_on, b04_t25_frame_on);
    fprintf(stderr, "%s\n", line);
    b04_sw_evidence(line);
}

static void b04_t25_prof_report(void)
{
    uint64_t ticks[T25_PB_N], calls[T25_PB_N], blocks[T25_PB_N], over[T25_PB_N], mx[T25_PB_N];
    unsigned t, b;
    char line[256];
    if (!b04_t25_prof_on) return;
    memset(ticks, 0, sizeof(ticks)); memset(calls, 0, sizeof(calls));
    memset(blocks, 0, sizeof(blocks)); memset(over, 0, sizeof(over));
    memset(mx, 0, sizeof(mx));
    for (t = 0u; t < B04_LIVE_MAX; ++t) {
        for (b = 0u; b < T25_PB_N; ++b) {
            const T25ProfBucket *x = &t25_prof_th[t][b];
            ticks[b] += x->ticks; calls[b] += x->calls; blocks[b] += x->blocks;
            over[b] += x->over_ticks;
            if (x->max_ticks > mx[b]) mx[b] = x->max_ticks;
        }
    }
    double hz_ms = (double)(b04_prof_cyc_per_ms > 1u ? b04_prof_cyc_per_ms : 19200u);
    for (b = 0u; b < T25_PB_N; ++b) {
        if (!calls[b] && !blocks[b]) continue;
        snprintf(line, sizeof(line),
                 "T25_PROF bucket=%s calls=%llu blocks=%llu ms=%.3f over_ms=%.3f max_ms=%.3f",
                 t25_pb_names[b], (unsigned long long)calls[b],
                 (unsigned long long)blocks[b], (double)ticks[b] / hz_ms,
                 (double)over[b] / hz_ms, (double)mx[b] / hz_ms);
        fprintf(stderr, "%s\n", line);
        b04_sw_evidence(line);
    }
    snprintf(line, sizeof(line), "T25_IMG hits=%u misses=%u", t25_img_hits, t25_img_misses);
    fprintf(stderr, "%s\n", line);
    b04_sw_evidence(line);
}

static void t25_gpu_report(void)
{
    if (!b04_t25_gpu_on) return;
    char line[96];
    snprintf(line, sizeof(line), "T25_GPU mode=native pool_flush=coalesced");
    fprintf(stderr, "%s\n", line);
    b04_sw_evidence(line);
}

static void b04_t25_report(void)
{
    if (!b04_t25_inited) return;
    b04_t25_prof_report();
    if (b04_t25_npa_on) t25_npa_report();
    if (b04_t25_sidx_on) t25_sidx_report();
    if (b04_t25_gpu_on) t25_gpu_report();
    t25_wake_report();
    t25_gate_trace_report();
}

void b04_t25_flush(void)
{
#ifdef __SWITCH__
    static uint64_t last_ms;
    uint64_t now = b04_now_ms();
    t25_gate_trace_flush();
    b04_t25_frame_flush();
    if (now - last_ms >= 5000u) {
        last_ms = now;
        b04_t25_report();
    }
#endif
}

/* Forward declarations resolved after type definitions are visible. */
