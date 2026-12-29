/* PLANB T04-R: low-overhead entry/exit nested-stack timing correction.
 *
 * Default OFF.  Enabled only by B04_T04_PROF=1 (Win64) or the SD marker
 * sdmc:/muramasa/b04-t04-prof.txt (Switch).  With the marker absent every
 * hook is one load and a return; in particular there is NO per-block PC
 * sampling on the hot path: T04-R never sets b04_pc_diag_active and never
 * touches b04_set_pc_slow(), so B04_T04_PROF/off has zero per-block
 * overhead (the only code added when off is one `if (b04_t04r_gate)` in the
 * wrapper around each instrumented candidate, which is a single predictable
 * branch).
 *
 * What is measured (all on the one monotonic clock b04_p2_now_us):
 *  1. The three post-title stall candidates (plus the two script-handler
 *     sub-parts) are wrapped in generated/startup_lifted.c so entry and EVERY
 *     normal return / early return / RECOMP_ABI_CALL bail-out goes through
 *     this module.  A per-thread shadow stack subtracts child target time
 *     from the parent's exclusive time.  Abnormal exits (longjmp / stop
 *     point) are closed at the per-thread setjmp landing site.
 *     Targets:
 *       T04R_T_TEXT            b04_movie_465B10       0x465B10
 *       T04R_T_SCRIPT_PATH     b04_script_path        0x462600
 *       T04R_T_SCRIPT_CALLBACK b04_script_callback    0x462594
 *       T04R_T_SCRIPT_EVAL     b04_worker_script_eval 0x438820
 *       T04R_T_OBJECT_PATH     b04_object_tree_resolve_path 0x44C6F0
 *     Per thread and per target we record: calls (entries), inclusive_us,
 *     exclusive_us, abnormal_exits, reentrancy_count, reentrancy_max,
 *     unpaired_count, open frames.  Per target we also maintain a cross-
 *     thread active-interval union (never a sum across threads).
 *  2. Low-volume window snapshots at gate reset (baseline), gate set (the
 *     post-title stall), first content change (recovery), menu mark and
 *     exit.  Recovery-window data is never mixed into the gate-stall dump.
 *  3. Per-thread P2 bucket deltas (buckets are already per-thread slots;
 *     guest_wait is the blocked/wait time) and the existing phase timers
 *     (script eval, m16 pack load/fill, memset_aligned, clear_surface,
 *     platform waits/alloc/file/mutex/event).  No cross-thread sum is used
 *     as a wall time.
 *  4. Script Wait() request/deadline/resume events: the real NSS Wait()
 *     command handler 0x40F7F0 (b04_nss_cmd_40F7F0) is wrapped; its entry is
 *     the request, the millisecond timeout computed at 0x40F873 is the
 *     requested deadline bound, and its exit is the resume.  Events are kept
 *     in a bounded RAM ring and flushed at window dumps so request/deadline/
 *     resume can be aligned with the gate reset/set boundaries without
 *     per-call SD logging.  (b04_worker_script_wait / wait_sync are NOT the
 *     Wait command handler and are left unwrapped.)
 *  5. Thread time separation: on Switch an attempt is made to read the
 *     kernel per-thread tick count via svcGetInfo(InfoType_ThreadTickCount /
 *     ThreadTickCountDeprecated) for the current thread (sampled only at
 *     low frequency); if the service rejects it the row is explicitly
 *     labelled elapsed (wall span, preemption not separable).  On Win64
 *     the label is unsupported_win64.  Blocked/wait time is reported
 *     separately from the P2 guest_wait bucket.  Wall-clock is the gate
 *     window width, never a sum of thread times.
 */
enum {
    T04_SCRIPT_EVAL = 0, T04_PACK_LOAD, T04_IMG_FILL,
    T04_PLAT_ALLOC, T04_PLAT_WAIT, T04_PLAT_SLEEP, T04_PLAT_CRIT,
    T04_PLAT_MUTEX, T04_PLAT_EVENT, T04_PLAT_FILE,
    T04_CLEAR_SURFACE, T04_MEMSET_ALIGNED,
    T04_PH_COUNT
};
static const char *const t04_phase_names[T04_PH_COUNT] = {
    "script_eval_438820", "m16_pack_load", "m16_img_fill",
    "plat_alloc", "plat_wait_objects", "plat_sleep", "plat_critical_section",
    "plat_mutex", "plat_event", "plat_file_io",
    "renderer_clear_surface", "memset_aligned"
};

#define T04R_THREADS 64u
#define T04R_STACK 48u
#define T04R_WAIT_RING 8192u
#define T04R_WAIT_EVT_PRINT 16u

static const char *const t04r_target_names[T04R_T_COUNT] = {
    "text_465B10", "script_path_462600", "script_callback_462594",
    "script_eval_438820", "object_path_44C6F0"
};

int b04_t04_on;              /* armed at the title CG / Win64 frame */
int b04_t04r_gate;           /* wrapper fast-path check (0 until armed) */
static int b04_t04_requested; /* marker/env present (armed later) */
static int b04_t04_init_done;
static int t07_native_only;
static uint64_t b04_t04_arm_us;
static uint64_t b04_t04_gate_reset_us;
static uint64_t b04_t04_window_start_us;
static int b04_t04_state;    /* 0 idle, 1 after post-title reset, 2 after set, 3 after first change, 4 menu */
static uint32_t b04_t04_pre_hash;
static uint32_t b04_t04_last_hash;

typedef struct {
    uint64_t calls;
    uint64_t incl_us;
    uint64_t excl_us;
    uint64_t abnormal;
    uint64_t reent_cnt;
    uint64_t unpaired;
    uint32_t reent_max;
} T04RTgt;

typedef struct {
    uint8_t target;
    uint64_t t0;
    uint64_t child_us;
} T04RFrame;

typedef struct {
    uint64_t first_us;
    uint64_t last_us;
    uint64_t win_first_us;
    uint64_t win_last_us;
    uint64_t tick_first;
    uint64_t tick_last;
    uint64_t tick_first_us;
    uint64_t tick_last_us;
    uint32_t tick_ok;
    uint32_t tick_samples;
    uint32_t tick_tried;
    uint32_t overflow;
} T04RThread;

typedef struct {
    uint64_t waits;
    uint64_t waited_us;
    uint64_t max_us;
    uint64_t deadlines;
} T04RWaitStat;

typedef struct {
    uint64_t t_req;
    uint64_t t_dl;
    uint64_t t_res;
    uint32_t tid;
    uint32_t kind;
    uint32_t requested_ms;
    uint32_t pad;
} T04RWaitEvt;

/* duplicate-input / invalidation statistics for the 0x465B10 text path */
typedef struct {
    uint64_t calls;
    uint64_t dup_prev;
    uint64_t dup_us;
    uint64_t distinct_keys;
    uint64_t chg_arg1;
    uint64_t chg_arg2;
    uint64_t chg_flags;
    uint64_t chg_text;
    uint64_t chg_layout;
    uint64_t cache34_zero;
    uint64_t cache34_nonzero;
} T04RTextIn;

static T04RTgt t04r_tgt[T04R_THREADS][T04R_T_COUNT];
static T04RTgt t04r_tgt_base[T04R_THREADS][T04R_T_COUNT];
static T04RThread t04r_th[T04R_THREADS];
static T04RFrame t04r_stack[T04R_THREADS][T04R_STACK];
static uint32_t t04r_depth[T04R_THREADS];
static volatile uint32_t t04r_active[T04R_T_COUNT];
static uint64_t t04r_union_start[T04R_T_COUNT];
static uint64_t t04r_union_us[T04R_T_COUNT];
static uint64_t t04r_union_base[T04R_T_COUNT];

/* per-thread P2 bucket snapshot (guest slots only; never summed across tids) */
static uint32_t t04r_p2_base_ok;
static uint64_t t04r_p2_base_incl[T04R_THREADS][B04_P2_COUNT];
static uint64_t t04r_p2_base_excl[T04R_THREADS][B04_P2_COUNT];
static uint32_t t04r_p2_base_calls[T04R_THREADS][B04_P2_COUNT];
/* per-thread phase timers */
static volatile uint64_t b04_t04_ph_us[T04R_THREADS][T04_PH_COUNT];
static volatile uint32_t b04_t04_ph_n[T04R_THREADS][T04_PH_COUNT];
static uint64_t t04r_ph_base_us[T04R_THREADS][T04_PH_COUNT];
static uint32_t t04r_ph_base_n[T04R_THREADS][T04_PH_COUNT];

/* script Wait() request/deadline/resume ring and per-thread state */
static T04RWaitEvt t04r_wait_ring[T04R_WAIT_RING];
static volatile uint32_t t04r_wait_pos;
static uint64_t t04r_wait_total;
static uint64_t t04r_wait_dropped;
typedef struct {
    uint32_t active;
    uint32_t kind;
    uint64_t t_req;
    uint64_t t_dl;
    uint32_t requested_ms;
    uint32_t pad;
} T04RWaitAct;
static T04RWaitAct t04r_wact[T04R_THREADS];
static T04RWaitStat t04r_wstat[T04R_THREADS];
static T04RWaitStat t04r_wstat_base[T04R_THREADS];

static T04RTextIn t04r_textin[T04R_THREADS];
static T04RTextIn t04r_textin_base[T04R_THREADS];
typedef struct {
    uint64_t key;
    uint32_t a1, a2, f4, f8, fC, f10, f24, f28, f2C, f34;
    uint32_t have_last;
    uint32_t cur_dup;
    uint32_t in_call;
} T04RTextState;
static T04RTextState t04r_textst[T04R_THREADS];

static int b04_t04_enabled(void)
{
    int on = 0;
#ifndef __SWITCH__
    const char *v = getenv("B04_T04_PROF");
    if (v != NULL && v[0] != 0 && v[0] != '0') on = 1;
#else
    FILE *f = fopen("sdmc:/muramasa/b04-t04-prof.txt", "rb");
    if (f != NULL) {
        int c = fgetc(f);
        fclose(f);
        if (c != EOF && c != '0') on = 1;
    }
#endif
    return on;
}

static void b04_t04_line(const char *line)
{
    fprintf(stderr, "%s", line);
    fputc(10, stderr);
    fflush(stderr);
    b04_sw_evidence(line);
}

static void b04_t04_init(void)
{
    if (b04_t04_init_done) return;
    b04_t04_init_done = 1;
    b04_t04_requested = b04_t04_enabled();
    /* Native alone must not keep P2 alive or enable T04-R on every
     * script callback. Explicit PROF, or a verification run, keeps the
     * instrumented path and the same window dumps as before. */
    if (!b04_t04_requested) {
        int mode = b04_t04s_requested_mode();
        t07_native_only = (mode == T04S_MODE_NATIVE);
        b04_t04_requested = (mode != T04S_MODE_OFF);
    }
}

static inline int t04r_tid(void)
{
    int t = b04_thread_id;
    if (t < 0 || t >= (int)T04R_THREADS) t = 0;
    return t;
}

/* Kernel per-thread run-time tick count (Switch only).  Returns 1 on
 * success.  InfoType_ThreadTickCount=25 exists on 13.0.0+; older kernels use
 * the deprecated 0xF0000002.  Win64 has no equivalent: caller labels elapsed. */
static int b04_t04r_thread_tick(uint64_t *out)
{
#ifdef __SWITCH__
    u64 v = 0;
    Handle h = 0;
    Result rc;
    if (out == NULL) return 0;
    h = threadGetCurHandle();
    /* subtype UINT64_MAX = TickCountInfo_Total (all cores).  subtype 0 is a
     * per-core counter and is NOT usable for a thread that can migrate. */
    rc = svcGetInfo(&v, (InfoType)25, h, ~0ull);
    if (R_FAILED(rc)) rc = svcGetInfo(&v, (InfoType)0xF0000002u, h, ~0ull);
    if (R_SUCCEEDED(rc)) {
        *out = (uint64_t)v;
        return 1;
    }
#else
    (void)out;
#endif
    return 0;
}

static int b04_t04r_thread_tick_supported(void)
{
#ifdef __SWITCH__
    return 1;
#else
    return 0;
#endif
}

static void t04r_tick_sample(int tid)
{
    uint64_t v = 0;
    uint64_t now = b04_p2_now_us();
    t04r_th[tid].tick_tried = 1u;
    if (!b04_t04r_thread_tick(&v)) {
        t04r_th[tid].tick_ok = 0u;
        return;
    }
    if (t04r_th[tid].tick_samples == 0u) {
        t04r_th[tid].tick_first = v;
        t04r_th[tid].tick_first_us = now;
    }
    t04r_th[tid].tick_last = v;
    t04r_th[tid].tick_last_us = now;
    t04r_th[tid].tick_ok = 1u;
    t04r_th[tid].tick_samples += 1u;
}

/* Arm at the first_title_cg boundary (Switch) or Win64 frame threshold.
 * T04-R NEVER sets b04_pc_diag_active: the per-block sampler stays off. */
void b04_t04_arm(void)
{
    char line[192];
    if (t07_native_only) {
        if (!b04_t04s_gate) b04_t04s_arm();
        return;
    }
    if (!b04_t04_requested || b04_t04_on) return;
    b04_t04_on = 1;
    b04_t04_arm_us = b04_p2_now_us();
    b04_t04_window_start_us = b04_t04_arm_us;
    b04_t04r_gate = 1;   /* wrappers become active */
    g_p2_keep = 1u;
    snprintf(line, sizeof line, "T04R_ON mode=2 armed=1 t_us=%llu",
             (unsigned long long)b04_t04_arm_us);
    b04_t04_line(line);
    b04_t04s_arm();      /* PLANB T04-S: enable its hooks at the same title CG */
}

/* ---- exact per-thread phase timers (unchanged low-volume support) ---- */
static inline uint64_t t04_phase_begin(int ph)
{
    (void)ph;
    return b04_t04_on ? b04_p2_now_us() : 0ull;
}
static inline void t04_phase_end(int ph, uint64_t t0)
{
    uint64_t d;
    int t;
    if (t0 == 0ull || !b04_t04_on) return;
    d = b04_p2_now_us() - t0;
    t = t04r_tid();
    b04_t04_ph_us[t][ph] += d;
    b04_t04_ph_n[t][ph] += 1u;
}

/* platform-call category by symbol name; -1 = not tracked individually */
static int b04_t04_classify(const char *s)
{
    if (s == NULL || s[0] == 0) return -1;
    switch (s[0]) {
    case 'H': case 'V':
        if (!strcmp(s, "HeapAlloc") || !strcmp(s, "HeapFree") ||
            !strcmp(s, "HeapReAlloc") || !strcmp(s, "HeapSize") ||
            !strcmp(s, "HeapCreate") || !strcmp(s, "HeapDestroy") ||
            !strcmp(s, "VirtualAlloc") || !strcmp(s, "VirtualFree"))
            return T04_PLAT_ALLOC;
        return -1;
    case 'G':
        if (!strcmp(s, "GlobalAlloc") || !strcmp(s, "GlobalFree"))
            return T04_PLAT_ALLOC;
        return -1;
    case 'W':
        if (!strcmp(s, "WaitForSingleObject") ||
            !strcmp(s, "WaitForSingleObjectEx") ||
            !strcmp(s, "WaitForMultipleObjects") ||
            !strcmp(s, "WaitForMultipleObjectsEx"))
            return T04_PLAT_WAIT;
        if (!strncmp(s, "WriteFile", 9)) return T04_PLAT_FILE;
        return -1;
    case 'S':
        if (!strcmp(s, "Sleep") || !strcmp(s, "SleepEx")) return T04_PLAT_SLEEP;
        if (!strcmp(s, "SetEvent")) return T04_PLAT_EVENT;
        if (!strcmp(s, "SetFilePointer") || !strcmp(s, "SetEndOfFile") ||
            !strcmp(s, "SetFileTime"))
            return T04_PLAT_FILE;
        return -1;
    case 'E':
        if (!strcmp(s, "EnterCriticalSection") ||
            !strcmp(s, "TryEnterCriticalSection"))
            return T04_PLAT_CRIT;
        return -1;
    case 'L':
        if (!strcmp(s, "LeaveCriticalSection")) return T04_PLAT_CRIT;
        if (!strcmp(s, "LocalAlloc") || !strcmp(s, "LocalFree"))
            return T04_PLAT_ALLOC;
        return -1;
    case 'I':
        if (!strcmp(s, "InitializeCriticalSection") ||
            !strcmp(s, "InitializeCriticalSectionAndSpinCount") ||
            !strcmp(s, "InitializeCriticalSectionEx"))
            return T04_PLAT_CRIT;
        return -1;
    case 'D':
        if (!strcmp(s, "DeleteCriticalSection")) return T04_PLAT_CRIT;
        if (!strcmp(s, "DeleteFileA") || !strcmp(s, "DeleteFileW"))
            return T04_PLAT_FILE;
        return -1;
    case 'R':
        if (!strcmp(s, "ReleaseMutex") || !strcmp(s, "ReleaseSemaphore"))
            return T04_PLAT_MUTEX;
        if (!strcmp(s, "ResetEvent")) return T04_PLAT_EVENT;
        if (!strcmp(s, "ReadFile")) return T04_PLAT_FILE;
        return -1;
    case 'C':
        if (!strcmp(s, "CreateEventA") || !strcmp(s, "CreateEventW"))
            return T04_PLAT_EVENT;
        if (!strcmp(s, "CreateMutexA") || !strcmp(s, "CreateMutexW") ||
            !strcmp(s, "OpenMutexA") || !strcmp(s, "OpenMutexW") ||
            !strcmp(s, "CreateSemaphoreA") || !strcmp(s, "CreateSemaphoreW"))
            return T04_PLAT_MUTEX;
        if (!strncmp(s, "CreateFile", 10) || !strncmp(s, "CreateDirectory", 15) ||
            !strcmp(s, "CloseHandle"))
            return T04_PLAT_FILE;
        return -1;
    default:
        break;
    }
    return -1;
}

/* ---- T04-R nested-stack entry/exit timing ---------------------------- */

static void t04r_close_frame(int tid, uint32_t idx, uint64_t now, int abnormal)
{
    T04RFrame *f = &t04r_stack[tid][idx];
    uint32_t tgt = f->target;
    uint64_t incl = now > f->t0 ? now - f->t0 : 0ull;
    uint64_t excl = incl > f->child_us ? incl - f->child_us : 0ull;
    if (tgt < T04R_T_COUNT) {
        t04r_tgt[tid][tgt].incl_us += incl;
        t04r_tgt[tid][tgt].excl_us += excl;
        if (abnormal) t04r_tgt[tid][tgt].abnormal += 1u;
        if (tgt == T04R_T_TEXT && t04r_textst[tid].in_call) {
            if (t04r_textst[tid].cur_dup) t04r_textin[tid].dup_us += incl;
            t04r_textst[tid].in_call = 0u;
            t04r_textst[tid].cur_dup = 0u;
        }
        if (idx > 0u) t04r_stack[tid][idx - 1u].child_us += incl;
        /* cross-thread active-interval union (never a sum across threads) */
        if (b04_p2_atomic_add(&t04r_active[tgt], 0xFFFFFFFFu) == 1u) {
            uint64_t now2 = b04_p2_now_us();
            if (now2 > t04r_union_start[tgt]) {
                t04r_union_us[tgt] += now2 - t04r_union_start[tgt];
            }
        }
    }
    t04r_depth[tid] = idx;
}

static uint32_t t04r_t27_phase(uint32_t target)
{
    switch (target) {
    case T04R_T_TEXT: return T27_PH_TEXT_465B10;
    case T04R_T_SCRIPT_PATH: return T27_PH_SCRIPT_PATH_462600;
    case T04R_T_SCRIPT_CALLBACK: return T27_PH_SCRIPT_CALLBACK_462594;
    case T04R_T_SCRIPT_EVAL: return T27_PH_SCRIPT_EVAL_438820;
    case T04R_T_OBJECT_PATH: return T27_PH_OBJECT_PATH_44C6F0;
    default: return 0xFFFFFFFFu;
    }
}

void b04_t04r_enter(uint32_t target)
{
    int tid;
    uint64_t now;
    uint32_t d, i, same = 0u;
    if (!b04_t04r_gate || target >= T04R_T_COUNT) return;
    if (b04_t27_on) {
        uint32_t ph = t04r_t27_phase(target);
        if (ph < T27_PH_COUNT) b04_t27_enter(ph, 0, 0, 0);
    }
    tid = t04r_tid();
    now = b04_p2_now_us();
    if (t04r_th[tid].first_us == 0ull) {
        t04r_th[tid].first_us = now;
        t04r_th[tid].win_first_us = now;
        t04r_th[tid].win_last_us = now;
        t04r_tick_sample(tid);
    }
    t04r_th[tid].last_us = now;
    if (t04r_th[tid].win_first_us == 0ull || now < t04r_th[tid].win_first_us) {
        t04r_th[tid].win_first_us = now;
    }
    t04r_th[tid].win_last_us = now;
    d = t04r_depth[tid];
    for (i = 0u; i < d; ++i) {
        if (t04r_stack[tid][i].target == target) ++same;
    }
    t04r_tgt[tid][target].calls += 1u;
    if (same != 0u) {
        t04r_tgt[tid][target].reent_cnt += 1u;
        if (same + 1u > t04r_tgt[tid][target].reent_max) {
            t04r_tgt[tid][target].reent_max = same + 1u;
        }
    }
    if (d < T04R_STACK) {
        t04r_stack[tid][d].target = (uint8_t)target;
        t04r_stack[tid][d].t0 = now;
        t04r_stack[tid][d].child_us = 0ull;
        t04r_depth[tid] = d + 1u;
    } else {
        t04r_th[tid].overflow += 1u;
    }
    if (b04_p2_atomic_add(&t04r_active[target], 1u) == 0u) {
        t04r_union_start[target] = now;
    }
}

void b04_t04r_leave(uint32_t target)
{
    int tid;
    uint64_t now;
    uint32_t d, k;
    if (!b04_t04r_gate || target >= T04R_T_COUNT) return;
    if (b04_t27_on) {
        uint32_t ph = t04r_t27_phase(target);
        if (ph < T27_PH_COUNT) b04_t27_leave(ph);
    }
    tid = t04r_tid();
    now = b04_p2_now_us();
    if (now > t04r_th[tid].win_last_us) t04r_th[tid].win_last_us = now;
    t04r_th[tid].last_us = now;
    d = t04r_depth[tid];
    if (d == 0u) {
        t04r_tgt[tid][target].unpaired += 1u;
        return;
    }
    k = d - 1u;
    if (t04r_stack[tid][k].target != target) {
        int found = -1;
        for (int j = (int)k; j >= 0; --j) {
            if (t04r_stack[tid][j].target == target) { found = j; break; }
        }
        if (found < 0) {
            t04r_tgt[tid][target].unpaired += 1u;
            return;
        }
        while ((int)d - 1 > found) {
            k = d - 1u;
            t04r_close_frame(tid, k, now, 1);
            d = t04r_depth[tid];
        }
        k = (uint32_t)found;
    }
    t04r_close_frame(tid, k, now, 0);
    if (b04_t04_on && (t04r_tgt[tid][target].calls & 63u) == 0u) {
        t04r_tick_sample(tid);
    }
}

/* Called at the per-thread setjmp landing point after a guest longjmp: every
 * open frame on this thread is closed as an abnormal exit with its elapsed
 * time accounted (and the union active count decremented). */
void b04_t04r_unwind(void)
{
    int tid;
    uint64_t now;
    if (!b04_t04r_gate) return;
    tid = t04r_tid();
    now = b04_p2_now_us();
    while (t04r_depth[tid] > 0u) {
        uint32_t k = t04r_depth[tid] - 1u;
        t04r_close_frame(tid, k, now, 1);
    }
    b04_t27_unwind();
}

/* ---- script Wait() request/deadline/resume observation ---------------
 * The real NSS Wait() command handler is 0x40F7F0 (b04_nss_cmd_40F7F0): the
 * whole wait loop runs synchronously inside it.  Entry = request; at
 * 0x40F873 the evaluated script argument is converted to the millisecond
 * timeout passed to b04_wait_objects_frame -> deadline hook; function exit =
 * resume.  The guest has no absolute timestamp here, so the logged deadline
 * is request + requested_ms*1000 on the same monotonic microsecond clock
 * (timeGetTime used inside the guest is the platform shim's ms clock; its
 * zero offset was not calibrated against armGetSystemTick, noted in report). */
static void t04r_wait_emit(int tid, uint32_t kind, uint64_t t_req,
                           uint64_t t_dl, uint64_t t_res, uint32_t req_ms)
{
    uint32_t pos = b04_p2_atomic_add(&t04r_wait_pos, 1u);
    T04RWaitEvt *e;
    if (t04r_wait_total >= T04R_WAIT_RING) t04r_wait_dropped += 1u;
    t04r_wait_total += 1u;
    e = &t04r_wait_ring[pos % T04R_WAIT_RING];
    e->t_req = t_req;
    e->t_dl = t_dl;
    e->t_res = t_res;
    e->tid = (uint32_t)tid;
    e->kind = kind;
    e->requested_ms = req_ms;
    e->pad = 0u;
    if (t04r_wstat[tid].waits == 0ull || (t_res - t_req) > t04r_wstat[tid].max_us) {
        t04r_wstat[tid].max_us = t_res > t_req ? t_res - t_req : 0ull;
    }
    t04r_wstat[tid].waits += 1u;
    t04r_wstat[tid].waited_us += t_res > t_req ? t_res - t_req : 0ull;
    if (t_dl != 0ull) t04r_wstat[tid].deadlines += 1u;
}

void b04_t04r_wait_req(uint32_t kind)
{
    int tid;
    uint64_t now;
    if (!b04_t04r_gate) return;
    tid = t04r_tid();
    now = b04_p2_now_us();
    if (t04r_wact[tid].active) {
        t04r_wait_emit(tid, t04r_wact[tid].kind, t04r_wact[tid].t_req,
                       t04r_wact[tid].t_dl, now, t04r_wact[tid].requested_ms);
        if (b04_t27_on) b04_t27_leave(T27_PH_SCRIPT_WAIT_40F7F0);
    }
    if (b04_t27_on) b04_t27_enter(T27_PH_SCRIPT_WAIT_40F7F0, kind, 0, 0);
    t04r_wact[tid].active = 1u;
    t04r_wact[tid].kind = kind;
    t04r_wact[tid].t_req = now;
    t04r_wact[tid].t_dl = 0ull;
    t04r_wact[tid].requested_ms = 0u;
}

void b04_t04r_wait_deadline(uint32_t ms)
{
    int tid;
    if (!b04_t04r_gate) return;
    tid = t04r_tid();
    if (!t04r_wact[tid].active) return;
    t04r_wact[tid].requested_ms = ms;
    t04r_wact[tid].t_dl = t04r_wact[tid].t_req + (uint64_t)ms * 1000ull;
}

void b04_t04r_wait_res(uint32_t kind)
{
    int tid;
    uint64_t now;
    if (!b04_t04r_gate) return;
    tid = t04r_tid();
    now = b04_p2_now_us();
    if (!t04r_wact[tid].active) return;
    t04r_wait_emit(tid, kind, t04r_wact[tid].t_req, t04r_wact[tid].t_dl,
                   now, t04r_wact[tid].requested_ms);
    if (b04_t27_on) b04_t27_leave(T27_PH_SCRIPT_WAIT_40F7F0);
    t04r_wact[tid].active = 0u;
    t04r_tick_sample(tid);
}

/* ---- duplicate input / invalidation statistics for 0x465B10 ---------- */
static void t04r_mix64(uint64_t *h, uint64_t v)
{
    *h ^= v;
    *h *= 1099511628211ull;
}

void b04_t04r_text_input(uint32_t a1, uint32_t a2)
{
    int tid;
    T04RTextState *st;
    T04RTextIn *ti;
    uint32_t f4 = 0u, f8 = 0u, fC = 0u, f10 = 0u, f24 = 0u, f28 = 0u, f2C = 0u, f34 = 0u;
    uint64_t key;
    uint32_t have = 0u;
    if (!b04_t04r_gate) return;
    tid = t04r_tid();
    st = &t04r_textst[tid];
    ti = &t04r_textin[tid];
    if (a1 != 0u && b04_range_name(a1, 0x38u, NULL) != NULL) {
        f4 = b04_read32(a1 + 4u);
        f8 = b04_read32(a1 + 8u);
        fC = b04_read32(a1 + 12u);
        f10 = b04_read32(a1 + 16u);
        f24 = b04_read32(a1 + 0x24u);
        f28 = b04_read32(a1 + 0x28u);
        f2C = b04_read32(a1 + 0x2Cu);
        f34 = b04_read32(a1 + 0x34u);
        have = 1u;
    }
    key = 1469598103934665603ull;
    t04r_mix64(&key, a1);
    t04r_mix64(&key, a2);
    t04r_mix64(&key, f4);
    t04r_mix64(&key, f8);
    t04r_mix64(&key, fC);
    t04r_mix64(&key, f10);
    t04r_mix64(&key, f24);
    t04r_mix64(&key, f28);
    t04r_mix64(&key, f2C);
    ti->calls += 1u;
    st->in_call = 1u;
    st->cur_dup = 0u;
    if (f34 == 0u) ti->cache34_zero += 1u; else ti->cache34_nonzero += 1u;
    if (have && st->have_last) {
        if (key == st->key) {
            ti->dup_prev += 1u;
            st->cur_dup = 1u;
        } else {
            ti->distinct_keys += 1u;
        }
        if (st->a1 != a1) ti->chg_arg1 += 1u;
        if (st->a2 != a2) ti->chg_arg2 += 1u;
        if (st->f4 != f4) ti->chg_flags += 1u;
        if (st->f8 != f8 || st->fC != fC || st->f10 != f10) ti->chg_text += 1u;
        if (st->f24 != f24 || st->f28 != f28 || st->f2C != f2C) ti->chg_layout += 1u;
    }
    if (have) {
        st->key = key;
        st->a1 = a1; st->a2 = a2; st->f4 = f4; st->f8 = f8; st->fC = fC;
        st->f10 = f10; st->f24 = f24; st->f28 = f28; st->f2C = f2C; st->f34 = f34;
        st->have_last = 1u;
    }
}

/* ---- window snapshots ------------------------------------------------ */

static void t04r_checkpoint_union(uint64_t now)
{
    uint32_t t;
    for (t = 0; t < T04R_T_COUNT; ++t) {
        if (t04r_active[t] != 0u) {
            if (now > t04r_union_start[t]) {
                t04r_union_us[t] += now - t04r_union_start[t];
                t04r_union_start[t] = now;
            }
        }
    }
}

static void t04r_p2_current(uint64_t incl[T04R_THREADS][B04_P2_COUNT],
                            uint64_t excl[T04R_THREADS][B04_P2_COUNT],
                            uint32_t calls[T04R_THREADS][B04_P2_COUNT])
{
    uint32_t si, b;
    memset(incl, 0, sizeof(uint64_t) * T04R_THREADS * B04_P2_COUNT);
    memset(excl, 0, sizeof(uint64_t) * T04R_THREADS * B04_P2_COUNT);
    memset(calls, 0, sizeof(uint32_t) * T04R_THREADS * B04_P2_COUNT);
    for (si = 0; si < B04_P2_MAX_SLOTS; ++si) {
        const B04P2Slot *s = &g_p2_slots[si];
        int tid;
        if (!s->used || s->gen != g_p2_gen || s->host) continue;
        tid = s->tid;
        if (tid < 0 || tid >= (int)T04R_THREADS) continue;
        for (b = 0; b < B04_P2_COUNT; ++b) {
            incl[tid][b] += s->incl[b];
            excl[tid][b] += s->excl[b];
            calls[tid][b] += s->calls[b];
        }
    }
}

static void t04r_snapshot_bases(uint64_t now)
{
    uint32_t t, b, ph;
    uint64_t cur_incl[T04R_THREADS][B04_P2_COUNT];
    uint64_t cur_excl[T04R_THREADS][B04_P2_COUNT];
    uint32_t cur_calls[T04R_THREADS][B04_P2_COUNT];
    t04r_checkpoint_union(now);
    memcpy(t04r_tgt_base, t04r_tgt, sizeof t04r_tgt_base);
    for (t = 0; t < T04R_THREADS; ++t) {
        for (b = 0; b < T04R_T_COUNT; ++b) {
            t04r_tgt[t][b].reent_max = 0u;
        }
        t04r_th[t].win_first_us = 0ull;
        t04r_th[t].win_last_us = 0ull;
        t04r_wstat_base[t] = t04r_wstat[t];
        t04r_textin_base[t] = t04r_textin[t];
        for (ph = 0; ph < T04_PH_COUNT; ++ph) {
            t04r_ph_base_us[t][ph] = b04_t04_ph_us[t][ph];
            t04r_ph_base_n[t][ph] = b04_t04_ph_n[t][ph];
        }
    }
    memcpy(t04r_union_base, t04r_union_us, sizeof t04r_union_base);
    t04r_p2_current(cur_incl, cur_excl, cur_calls);
    memcpy(t04r_p2_base_incl, cur_incl, sizeof t04r_p2_base_incl);
    memcpy(t04r_p2_base_excl, cur_excl, sizeof t04r_p2_base_excl);
    memcpy(t04r_p2_base_calls, cur_calls, sizeof t04r_p2_base_calls);
    t04r_p2_base_ok = 1u;
}

static uint64_t t04r_wait_group_at(uint64_t t_req, uint64_t t_res,
                                   uint64_t w0, uint64_t w1, uint64_t *max_out)
{
    uint64_t a, b, ov;
    if (t_res == 0ull || t_res <= w0 || t_req >= w1) return 0ull;
    a = t_req > w0 ? t_req : w0;
    b = t_res < w1 ? t_res : w1;
    if (b <= a) return 0ull;
    ov = b - a;
    if (max_out != NULL && ov > *max_out) *max_out = ov;
    return ov;
}

static void t04r_dump_window(const char *window, uint64_t w0, uint64_t w1)
{
    char line[320];
    uint32_t t, b, ph;
    uint64_t cur_incl[T04R_THREADS][B04_P2_COUNT];
    uint64_t cur_excl[T04R_THREADS][B04_P2_COUNT];
    uint32_t cur_calls[T04R_THREADS][B04_P2_COUNT];
    uint64_t wait_overlap[T04R_THREADS];
    uint32_t wait_events[T04R_THREADS];
    uint64_t wait_ov_max = 0ull;
    uint64_t wait_cross0 = 0ull, wait_cross1 = 0ull, wait_in_window = 0ull;
    uint32_t top_idx[T04R_WAIT_EVT_PRINT];
    uint64_t top_dur[T04R_WAIT_EVT_PRINT];
    uint32_t top_n = 0u;
    uint32_t ring_n = t04r_wait_pos < T04R_WAIT_RING ? t04r_wait_pos : T04R_WAIT_RING;

    {
        uint32_t ot = 0u, tt;
        for (tt = 0; tt < T04R_THREADS; ++tt) ot += t04r_depth[tt];
        snprintf(line, sizeof line,
                 "T04R_STATS window=%s state=%d armed_us=%llu t_us=%llu window_us=%llu open_frames=%u",
                 window, b04_t04_state, (unsigned long long)b04_t04_arm_us,
                 (unsigned long long)w1, (unsigned long long)(w1 > w0 ? w1 - w0 : 0ull),
                 (unsigned)ot);
        b04_t04_line(line);
    }

    /* 1. per-thread, per-target deltas (never a cross-thread sum) */
    for (t = 0; t < T04R_THREADS; ++t) {
        uint32_t open = t04r_depth[t];
        uint32_t open_target[T04R_T_COUNT];
        uint32_t oi;
        if (open > T04R_STACK) open = T04R_STACK;
        memset(open_target, 0, sizeof open_target);
        for (oi = 0u; oi < open; ++oi) {
            uint32_t tg = t04r_stack[t][oi].target;
            if (tg < T04R_T_COUNT) open_target[tg] += 1u;
        }
        for (b = 0; b < T04R_T_COUNT; ++b) {
            uint64_t calls = t04r_tgt[t][b].calls - t04r_tgt_base[t][b].calls;
            uint64_t incl = t04r_tgt[t][b].incl_us - t04r_tgt_base[t][b].incl_us;
            uint64_t excl = t04r_tgt[t][b].excl_us - t04r_tgt_base[t][b].excl_us;
            uint64_t abn = t04r_tgt[t][b].abnormal - t04r_tgt_base[t][b].abnormal;
            uint64_t rc = t04r_tgt[t][b].reent_cnt - t04r_tgt_base[t][b].reent_cnt;
            uint64_t unp = t04r_tgt[t][b].unpaired - t04r_tgt_base[t][b].unpaired;
            if (calls == 0ull && incl == 0ull && excl == 0ull && abn == 0ull &&
                rc == 0ull && unp == 0ull && t04r_tgt[t][b].reent_max == 0u &&
                open_target[b] == 0u) {
                continue;
            }
            snprintf(line, sizeof line,
                     "T04R_TARGET window=%s tid=%u target=%s calls=%llu incl_us=%llu excl_us=%llu "
                     "abnormal=%llu reent_cnt=%llu reent_max=%u unpaired=%llu open=%u",
                     window, t, t04r_target_names[b],
                     (unsigned long long)calls, (unsigned long long)incl,
                     (unsigned long long)excl, (unsigned long long)abn,
                     (unsigned long long)rc, (unsigned)t04r_tgt[t][b].reent_max,
                     (unsigned long long)unp, (unsigned)open_target[b]);
            b04_t04_line(line);
        }
    }
    for (b = 0; b < T04R_T_COUNT; ++b) {
        uint64_t u = t04r_union_us[b] - t04r_union_base[b];
        snprintf(line, sizeof line,
                 "T04R_UNION window=%s target=%s active_union_us=%llu active_now=%u",
                 window, t04r_target_names[b], (unsigned long long)u,
                 (unsigned)t04r_active[b]);
        b04_t04_line(line);
    }

    /* 2. per-thread P2 bucket deltas (guest slots only) + guest_wait */
    t04r_p2_current(cur_incl, cur_excl, cur_calls);
    for (t = 0; t < T04R_THREADS; ++t) {
        uint32_t printed = 0u;
        uint8_t used[B04_P2_COUNT];
        memset(used, 0, sizeof used);
        for (uint32_t rank = 0u; rank < 8u; ++rank) {
            uint32_t best = B04_P2_COUNT;
            uint64_t be = 0ull;
            for (b = 0; b < B04_P2_COUNT; ++b) {
                uint64_t de;
                if (used[b]) continue;
                if (!t04r_p2_base_ok) {
                    de = cur_excl[t][b];
                } else {
                    de = cur_excl[t][b] > t04r_p2_base_excl[t][b]
                             ? cur_excl[t][b] - t04r_p2_base_excl[t][b] : 0ull;
                }
                if (best == B04_P2_COUNT || de > be) { best = b; be = de; }
            }
            if (best == B04_P2_COUNT || be == 0ull) break;
            used[best] = 1u;
            {
                uint64_t di = cur_incl[t][best] - (t04r_p2_base_ok ? t04r_p2_base_incl[t][best] : 0ull);
                uint32_t dc = cur_calls[t][best] - (t04r_p2_base_ok ? t04r_p2_base_calls[t][best] : 0u);
                snprintf(line, sizeof line,
                         "T04R_P2 window=%s tid=%u bucket=%s excl_us=%llu incl_us=%llu calls=%u",
                         window, t, b04_p2_names[best],
                         (unsigned long long)be, (unsigned long long)di, dc);
                b04_t04_line(line);
                if (best == B04_P2_WAIT) {
                    snprintf(line, sizeof line,
                             "T04R_WAITBLOCK window=%s tid=%u guest_wait_us=%llu guest_wait_calls=%u",
                             window, t, (unsigned long long)be, dc);
                    b04_t04_line(line);
                }
            }
            ++printed;
        }
        if (printed == 0u) {
            /* still print zero guest_wait for threads observed in window */
            if (t04r_th[t].win_first_us != 0ull) {
                uint64_t di = cur_incl[t][B04_P2_WAIT] - (t04r_p2_base_ok ? t04r_p2_base_incl[t][B04_P2_WAIT] : 0ull);
                uint64_t de = cur_excl[t][B04_P2_WAIT] - (t04r_p2_base_ok ? t04r_p2_base_excl[t][B04_P2_WAIT] : 0ull);
                uint32_t dc = cur_calls[t][B04_P2_WAIT] - (t04r_p2_base_ok ? t04r_p2_base_calls[t][B04_P2_WAIT] : 0u);
                snprintf(line, sizeof line,
                         "T04R_WAITBLOCK window=%s tid=%u guest_wait_us=%llu incl_us=%llu guest_wait_calls=%u",
                         window, t, (unsigned long long)de, (unsigned long long)di, dc);
                b04_t04_line(line);
            }
        }
    }

    /* 3. per-thread phase timers */
    for (t = 0; t < T04R_THREADS; ++t) {
        for (ph = 0; ph < T04_PH_COUNT; ++ph) {
            uint64_t du = b04_t04_ph_us[t][ph] - t04r_ph_base_us[t][ph];
            uint32_t dn = b04_t04_ph_n[t][ph] - t04r_ph_base_n[t][ph];
            if (du == 0ull && dn == 0u) continue;
            snprintf(line, sizeof line,
                     "T04R_PH window=%s tid=%u phase=%s calls=%u us=%llu",
                     window, t, t04_phase_names[ph], dn, (unsigned long long)du);
            b04_t04_line(line);
        }
    }

    /* 4. per-thread elapsed vs kernel run tick, and Wait() alignment */
    memset(wait_overlap, 0, sizeof wait_overlap);
    memset(wait_events, 0, sizeof wait_events);
    for (uint32_t i = 0; i < ring_n; ++i) {
        const T04RWaitEvt *e = &t04r_wait_ring[i];
        uint64_t ov;
        if (e->t_res == 0ull) continue;
        ov = t04r_wait_group_at(e->t_req, e->t_res, w0, w1, &wait_ov_max);
        if (ov == 0ull && !(e->t_req < w1 && e->t_res > w0)) continue;
        wait_in_window += 1u;
        if (e->tid < T04R_THREADS) {
            wait_overlap[e->tid] += ov;
            wait_events[e->tid] += 1u;
        }
        if (e->t_req <= w0 && e->t_res > w0) wait_cross0 += 1u;
        if (e->t_req < w1 && e->t_res >= w1) wait_cross1 += 1u;
        /* keep the longest events for explicit request/resume alignment */
        {
            uint64_t dur = e->t_res > e->t_req ? e->t_res - e->t_req : 0ull;
            if (top_n < T04R_WAIT_EVT_PRINT) {
                top_idx[top_n] = i;
                top_dur[top_n] = dur;
                ++top_n;
            } else {
                uint32_t worst = 0u;
                for (uint32_t k = 1u; k < top_n; ++k) {
                    if (top_dur[k] < top_dur[worst]) worst = k;
                }
                if (dur > top_dur[worst]) {
                    top_idx[worst] = i;
                    top_dur[worst] = dur;
                }
            }
        }
    }
    snprintf(line, sizeof line,
             "T04R_WAITRING window=%s total=%llu dropped=%llu ring_n=%u in_window=%llu "
             "cross_start=%llu cross_end=%llu",
             window, (unsigned long long)t04r_wait_total,
             (unsigned long long)t04r_wait_dropped, (unsigned)ring_n,
             (unsigned long long)wait_in_window,
             (unsigned long long)wait_cross0, (unsigned long long)wait_cross1);
    b04_t04_line(line);
    for (t = 0; t < T04R_THREADS; ++t) {
        uint64_t dw = t04r_wstat[t].waits - t04r_wstat_base[t].waits;
        uint64_t du = t04r_wstat[t].waited_us - t04r_wstat_base[t].waited_us;
        uint64_t dd = t04r_wstat[t].deadlines - t04r_wstat_base[t].deadlines;
        uint64_t tick_delta = t04r_th[t].tick_ok ? (t04r_th[t].tick_last - t04r_th[t].tick_first) : 0ull;
        int seen = (dw != 0ull || du != 0ull || wait_events[t] != 0u || wait_overlap[t] != 0ull ||
                    t04r_th[t].win_first_us != 0ull || t04r_th[t].first_us != 0ull);
        if (!seen) continue;
        snprintf(line, sizeof line,
                 "T04R_THREAD window=%s tid=%u win_elapsed_us=%llu tick_status=%s "
                 "tick_first_raw=%llu tick_last_raw=%llu tick_first_us=%llu tick_last_us=%llu "
                 "tick_run_us=%llu tick_samples=%u open_frames=%u",
                 window, t,
                 (unsigned long long)((t04r_th[t].win_last_us > t04r_th[t].win_first_us)
                                          ? t04r_th[t].win_last_us - t04r_th[t].win_first_us : 0ull),
                 t04r_th[t].tick_ok ? "kernel_thread_tick" :
                 (b04_t04r_thread_tick_supported() ? "switch_tick_unavailable_elapsed_only"
                                                   : "elapsed_only_win64_no_kernel_tick"),
                 (unsigned long long)t04r_th[t].tick_first,
                 (unsigned long long)t04r_th[t].tick_last,
                 (unsigned long long)t04r_th[t].tick_first_us,
                 (unsigned long long)t04r_th[t].tick_last_us,
                 (unsigned long long)(t04r_th[t].tick_ok ? (tick_delta * 5ull / 96ull) : 0ull),
                 (unsigned)t04r_th[t].tick_samples,
                 (unsigned)t04r_depth[t]);
        b04_t04_line(line);
        if (dw != 0ull || du != 0ull || wait_events[t] != 0u) {
            snprintf(line, sizeof line,
                     "T04R_WAITSUM window=%s tid=%u completed_waits=%llu completed_waited_us=%llu "
                     "window_overlap_us=%llu events_in_window=%u deadlines=%llu max_overlap_us=%llu",
                     window, t, (unsigned long long)dw, (unsigned long long)du,
                     (unsigned long long)wait_overlap[t], (unsigned)wait_events[t],
                     (unsigned long long)dd, (unsigned long long)wait_ov_max);
            b04_t04_line(line);
        }
    }
    for (uint32_t k = 0; k < top_n; ++k) {
        const T04RWaitEvt *e = &t04r_wait_ring[top_idx[k]];
        if (e->t_res <= w0 || e->t_req >= w1) continue;
        snprintf(line, sizeof line,
                 "T04R_WAITEVT window=%s t_req_us=%llu t_dl_us=%llu t_res_us=%llu requested_ms=%u "
                 "waited_us=%llu deadline_slip_us=%lld tid=%u kind=%s",
                 window, (unsigned long long)e->t_req, (unsigned long long)e->t_dl,
                 (unsigned long long)e->t_res, e->requested_ms,
                 (unsigned long long)(e->t_res > e->t_req ? e->t_res - e->t_req : 0ull),
                 (long long)(e->t_dl ? ((int64_t)e->t_res - (int64_t)e->t_dl) : 0),
                 e->tid, e->kind == 0u ? "Wait" : "WaitOther");
        b04_t04_line(line);
    }
    /* duplicate-input / invalidation statistics for the text layout path */
    for (t = 0; t < T04R_THREADS; ++t) {
        uint64_t dc = t04r_textin[t].calls - t04r_textin_base[t].calls;
        uint64_t dd = t04r_textin[t].dup_prev - t04r_textin_base[t].dup_prev;
        uint64_t du = t04r_textin[t].dup_us - t04r_textin_base[t].dup_us;
        if (dc == 0ull && dd == 0ull && du == 0ull) continue;
        snprintf(line, sizeof line,
                 "T04R_TEXTIN window=%s tid=%u calls=%llu dup_prev=%llu dup_us=%llu "
                 "distinct_keys=%llu chg_arg1=%llu chg_arg2=%llu chg_flags=%llu chg_text=%llu "
                 "chg_layout=%llu cache34_zero=%llu cache34_nonzero=%llu",
                 window, t, (unsigned long long)dc, (unsigned long long)dd, (unsigned long long)du,
                 (unsigned long long)(t04r_textin[t].distinct_keys - t04r_textin_base[t].distinct_keys),
                 (unsigned long long)(t04r_textin[t].chg_arg1 - t04r_textin_base[t].chg_arg1),
                 (unsigned long long)(t04r_textin[t].chg_arg2 - t04r_textin_base[t].chg_arg2),
                 (unsigned long long)(t04r_textin[t].chg_flags - t04r_textin_base[t].chg_flags),
                 (unsigned long long)(t04r_textin[t].chg_text - t04r_textin_base[t].chg_text),
                 (unsigned long long)(t04r_textin[t].chg_layout - t04r_textin_base[t].chg_layout),
                 (unsigned long long)(t04r_textin[t].cache34_zero - t04r_textin_base[t].cache34_zero),
                 (unsigned long long)(t04r_textin[t].cache34_nonzero - t04r_textin_base[t].cache34_nonzero));
        b04_t04_line(line);
    }
    b04_t04s_dump_window(window);
    t04r_snapshot_bases(w1);
}

/* Win64 never fires first_title_cg (no >=3 s gate in the fast host run), so
 * the control capture arms on the presented-frame index instead.  Compiled
 * out on Switch. */
void b04_t04_win64_arm_if_due(uint32_t frame)
{
#ifndef __SWITCH__
    if (!b04_t04_requested || b04_t04_on || b04_t04s_gate) return;
    /* T04-S Win64 runs arm immediately: the text 0x465B10 call can happen
     * before the old frame-1250 T04-R threshold in the host run. */
    if (b04_t04s_requested_mode() != 0) { b04_t04_arm(); return; }
    if (frame < 1250u) return;
    b04_t04_arm();
#else
    (void)frame;
#endif
}

/* gate reset/set, called from b04_gate_note() right after the P2 gate event */
static void b04_t04_gate(uint32_t op, uint32_t pc)
{
    char line[224];
    uint32_t tid = (uint32_t)b04_thread_id;
    uint64_t now;
    if (!b04_t04_on) return;
    now = b04_p2_now_us();
    if (op == 2u) {
        b04_t04_gate_reset_us = now;
        snprintf(line, sizeof line,
                 "T04R_MARK kind=gate_reset t_us=%llu pc=%08x tid=%u pre_hash=%08x",
                 (unsigned long long)now, pc, tid, b04_t04_last_hash);
        b04_t04_line(line);
        if (b04_t04_state >= 2) return;   /* keep waiting for the first change */
        b04_t04_pre_hash = b04_t04_last_hash;
        b04_t04_state = 1;
        b04_t04_window_start_us = now;
        t04r_snapshot_bases(now);
        t04r_tick_sample(t04r_tid());
    } else if (op == 1u) {
        uint64_t closed_us = (b04_t04_gate_reset_us != 0ull && now > b04_t04_gate_reset_us)
                                 ? (now - b04_t04_gate_reset_us) : 0ull;
        snprintf(line, sizeof line,
                 "T04R_MARK kind=gate_set t_us=%llu pc=%08x tid=%u closed_ms=%.1f",
                 (unsigned long long)now, pc, tid, (double)closed_us / 1000.0);
        b04_t04_line(line);
        if (b04_t04_state != 1) return;
        if (closed_us < 2000000ull) {
            /* the title fade-in posts many short gates; only a >= 2 s gate is
             * the post-title asset-load stall this profiler is for. */
            b04_t04_state = 0;
            return;
        }
        b04_t04_state = 2;
        t04r_tick_sample(t04r_tid());
        t04r_dump_window("stall", b04_t04_gate_reset_us, now);
        b04_t04_window_start_us = now;
    }
}

/* every presented frame while the profiler is live */
static void b04_t04_frame(uint32_t hash, uint32_t frame)
{
    char line[224];
    b04_t04_last_hash = hash;
    if (!b04_t04_on) return;
    if (b04_t04_state == 2 && hash != b04_t04_pre_hash) {
        uint64_t now = b04_p2_now_us();
        b04_t04_state = 3;
        snprintf(line, sizeof line,
                 "T04R_MARK kind=first_change t_us=%llu frame=%u hash=%08x pre_hash=%08x",
                 (unsigned long long)now, frame, hash, b04_t04_pre_hash);
        b04_t04_line(line);
        t04r_dump_window("recovery", b04_t04_window_start_us, now);
        b04_t04_window_start_us = now;
    }
}

static void b04_t04_menu_mark(void)
{
    char line[192];
    uint64_t now;
    if (!b04_t04_on || b04_t04_state == 4 || b04_t04_state < 2) return;
    now = b04_p2_now_us();
    b04_t04_state = 4;
    snprintf(line, sizeof line, "T04R_MARK kind=menu t_us=%llu",
             (unsigned long long)now);
    b04_t04_line(line);
    t04r_dump_window("tomenu", b04_t04_window_start_us, now);
    b04_t04_window_start_us = now;
}

void b04_t04_report(const char *stage)
{
    char line[256];
    uint64_t now = b04_p2_now_us();
    if (!b04_t04_on) return;
    if (strcmp(stage, "monitor") == 0) {
        uint64_t gate_ms = (b04_t04_state == 1 && b04_t04_gate_reset_us != 0ull && now > b04_t04_gate_reset_us)
                               ? (now - b04_t04_gate_reset_us) / 1000ull : 0ull;
        uint32_t open_total = 0u, t;
        for (t = 0; t < T04R_THREADS; ++t) open_total += t04r_depth[t];
        snprintf(line, sizeof line,
                 "T04R_STAT stage=monitor state=%d t_us=%llu gate_open_ms=%llu armed_us=%llu "
                 "open_frames=%u wait_ring=%u",
                 b04_t04_state, (unsigned long long)now,
                 (unsigned long long)gate_ms, (unsigned long long)b04_t04_arm_us,
                 (unsigned)open_total, (unsigned)t04r_wait_pos);
        b04_t04_line(line);
        return;
    }
    if (strcmp(stage, "exit") == 0) {
        uint32_t t;
        t04r_dump_window("final", b04_t04_window_start_us, now);
        for (t = 0; t < T04R_THREADS; ++t) {
            if (t04r_th[t].first_us == 0ull && t04r_depth[t] == 0u) continue;
            snprintf(line, sizeof line,
                     "T04R_THFINAL tid=%u first_us=%llu last_us=%llu elapsed_us=%llu "
                     "tick_status=%s tick_first_raw=%llu tick_last_raw=%llu tick_first_us=%llu tick_last_us=%llu "
                     "tick_run_us=%llu tick_samples=%u overflow=%u open_frames=%u",
                     t, (unsigned long long)t04r_th[t].first_us,
                     (unsigned long long)t04r_th[t].last_us,
                     (unsigned long long)((t04r_th[t].last_us > t04r_th[t].first_us)
                                              ? t04r_th[t].last_us - t04r_th[t].first_us : 0ull),
                     t04r_th[t].tick_ok ? "kernel_thread_tick" :
                     (b04_t04r_thread_tick_supported() ? "switch_tick_unavailable_elapsed_only"
                                                       : "elapsed_only_win64_no_kernel_tick"),
                     (unsigned long long)t04r_th[t].tick_first,
                     (unsigned long long)t04r_th[t].tick_last,
                     (unsigned long long)t04r_th[t].tick_first_us,
                     (unsigned long long)t04r_th[t].tick_last_us,
                     (unsigned long long)(t04r_th[t].tick_ok
                                              ? ((t04r_th[t].tick_last - t04r_th[t].tick_first) * 5ull / 96ull)
                                              : 0ull),
                     (unsigned)t04r_th[t].tick_samples,
                     (unsigned)t04r_th[t].overflow,
                     (unsigned)t04r_depth[t]);
            b04_t04_line(line);
        }
    }
}
