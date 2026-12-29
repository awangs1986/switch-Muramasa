/*
 * PLANB-M15-1 collector implementation.
 *
 * Honesty contract of this file:
 *   - every value written to the CSVs is either a raw kernel answer or a raw
 *     armGetSystemTick() timestamp; nothing is fabricated, clamped or scaled
 *     into a plausible range;
 *   - the two GetInfo counters are validated by an explicit busy-vs-sleep
 *     calibration (m15_calibrate) and reported as untrusted when they fail;
 *   - a sample is only marked valid when its own before/after core id, its
 *     tick delta and its idle delta are all consistent.  Invalid samples keep
 *     their raw numbers and a reason string.
 */
#include "m15_1.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef __SWITCH__

/* Win64 build: the collector is a Switch-only diagnostic.  Keeping a linkable
 * stub here proves the shared b04_probe.c hooks compile and link unchanged on
 * both targets. */
void m15_init(const char *sdmc_root) { (void)sdmc_root; }
void m15_shutdown(void) {}
int m15_enabled(void) { return 0; }
const char *m15_run_id(void) { return ""; }
const char *m15_scene_name(int scene) { (void)scene; return "na"; }
int m15_register_thread(M15Role role, int guest_id, const void *thread_obj)
{
    (void)role; (void)guest_id; (void)thread_obj; return 0;
}
void m15_unregister_thread(int slot1) { (void)slot1; }
void m15_note_gate(int op) { (void)op; }
void m15_note_milestone(const char *name) { (void)name; }
uint32_t m15_fingerprint(const uint8_t *bgra, uint32_t w, uint32_t h,
                         uint32_t pitch)
{
    (void)bgra; (void)w; (void)h; (void)pitch; return 0;
}
void m15_frame(uint32_t id, uint64_t publish, uint64_t claim, uint64_t submit,
               uint32_t content, int ui_only, uint32_t drops_total,
               uint32_t overw_total, uint32_t skipped_total)
{
    (void)id; (void)publish; (void)claim; (void)submit; (void)content;
    (void)ui_only; (void)drops_total; (void)overw_total; (void)skipped_total;
}
void m15_phase_accum(M15Phase ph, uint64_t ticks, uint32_t count)
{
    (void)ph; (void)ticks; (void)count;
}
void m15_phase_span(M15Phase ph, uint64_t begin, uint64_t end)
{
    (void)ph; (void)begin; (void)end;
}
void m15_audio_stat(uint32_t underruns_total, uint32_t append_bad_total,
                    uint32_t refills_total, uint32_t inflight)
{
    (void)underruns_total; (void)append_bad_total; (void)refills_total;
    (void)inflight;
}

#else /* __SWITCH__ */

#include <switch.h>
#include <sys/stat.h>
#include <errno.h>
#include <malloc.h>

#include "b04_build_id.h"

extern void b04_sw_evidence(const char *text);
extern void b04_evidence_lock(void);
extern void b04_evidence_unlock(void);

enum {
    CORE_N = 3,
    /* Ring sizes are multiples of one writer-flush interval (1 s); the writer
     * drains every second, so these are ~100x the steady-state demand and only
     * bound the case where the writer is starved.  They also bound the heap
     * the collector may use: 512*(40)*3 + 1024*40 + 2048*48 = ~200 KB. */
    CORE_RING = 512,
    THR_RING = 1024,
    FRM_RING = 2048,
    SPAN_RING = 64,
    SCENE_RING = 24,
    /* libnx: stack_sz = stack + reent + tls, and this build's TLS image is
     * 0x1488.  A 0x4000 stack therefore leaves <9 KB of real stack, which is
     * not enough for newlib fprintf/fopen.  The monitor thread hit the same
     * wall (see g_sw_mon_stack). */
    SAMPLER_STACK = 0x20000,
    WRITER_STACK = 0x20000,
    TICK_KINDS = 4          /* total + 3 cores */
};

/* Invalid-sample reasons, stored as one byte and expanded on write. */
enum {
    M15_R_NONE = 0,
    M15_R_FIRST,
    M15_R_RC_FAIL,
    M15_R_MIGRATED,
    M15_R_DT_LE0,
    M15_R_ROLLBACK,
    M15_R_DIDLE_GT_DT,
    M15_R_NO_HANDLE,
    M15_R_GEN_CHANGED,
    M15_R_DTHR_GT_WALL,
    M15_R_REASON_COUNT
};

static const char *const m15_reason_name[M15_R_REASON_COUNT] = {
    "", "first", "rc_fail", "migrated", "dt_le0", "rollback",
    "didle_gt_dt", "no_handle", "gen_changed", "dthread_gt_wall"
};

static const char *const m15_scene_names[M15_SC_COUNT] = {
    "boot", "gate_stall", "white_to_title", "active_intro", "steady_menu"
};

static const char *const m15_phase_names[M15_PH_COUNT] = {
    "publish", "publish_copy", "gpu_upload", "gpu_publish",
    "presenter_fb_begin", "presenter_scale", "presenter_cursor",
    "presenter_fb_end", "presenter_fingerprint", "presenter_present",
    "presenter_idle", "presenter_noslot",
    "gpu_acquire", "gpu_record", "gpu_present", "gpu_fence", "gpu_pump",
    "audio_wait", "audio_mix", "audio_append", "audio_period"
};

static const char *const m15_role_names[M15_ROLE_COUNT] = {
    "main", "presenter", "audio", "monitor", "input", "sched", "guest",
    "sampler", "writer", "other"
};

typedef struct {
    uint64_t t0, t1, idle;
    uint32_t before, after;
    uint32_t rc;
    uint8_t valid, reason, scene, pad;
} M15CoreRec;

typedef struct {
    uint64_t tick, ticks;
    uint32_t role, tid, gen, rc;
    uint8_t core_or_total, valid, scene, pad;
} M15ThreadRec;

typedef struct {
    uint64_t publish, claim, submit;
    uint32_t id, content;
    uint32_t drops, overw, skipped;
    uint8_t ui_only, scene, pad[2];
} M15FrameRec;

typedef struct {
    uint64_t begin, end;
    uint32_t phase;
    uint8_t scene, pad[3];
} M15SpanRec;

typedef struct {
    uint64_t begin, end;
    uint32_t scene;
    char source[24];
} M15SceneRec;

typedef struct {
    void *items;
    uint32_t cap;
    _Atomic uint32_t head;
    _Atomic uint32_t drops;
    /* writer-thread private */
    uint32_t tail;
    /* multi-producer serialisation for the rare scene ring only */
    _Atomic uint32_t lock;
} M15Ring;

/* One accumulator set per phase; the 64-byte alignment keeps two hot phases
 * on different cache lines so the three producer cores do not ping-pong. */
typedef struct {
    _Alignas(64) _Atomic uint64_t sum[M15_SC_COUNT];
    _Atomic uint64_t max[M15_SC_COUNT];
    _Atomic uint32_t n[M15_SC_COUNT];
} M15Acc;

typedef struct {
    _Atomic uint64_t underruns, append_bad, refills;
    _Atomic uint32_t inflight_min;
} M15AudioAcc;

typedef struct {
    /* 0 = free, 1 = live, 2 = closing.  `querying` is written only by the one
     * sampler thread that queries handles; the unregister path waits for it
     * with a real sleep, never with a spin (a higher-priority spin on the same
     * core would deadlock the kernel scheduler on the lower-priority holder). */
    _Atomic uint32_t active;
    _Atomic uint32_t querying;
    uint32_t gen;
    uint32_t role;
    int32_t guest_id;
    Handle handle;
    uint64_t tid;
    int32_t create_rc, start_rc;
    /* sampler-thread private */
    uint32_t prev_gen;
    uint64_t prev_tick[TICK_KINDS];
    uint64_t prev_ticks[TICK_KINDS];
    uint8_t have[TICK_KINDS];
} M15ThreadSlot;

typedef struct {
    int idle_ok;
    int idle_strong;
    int thread_ok;
    int done;
    int actual_core;
    uint64_t dt_busy, didle_busy, dthr_busy;
    uint64_t dt_sleep, didle_sleep, dthr_sleep;
    uint32_t idle_rc[4];
    uint32_t thr_rc[4];
} M15Cal;

static struct {
    int on;                 /* enabled, allocated, threads running      */
    int config_present;
    int config_bad;
    int detail;
    int period_ms;
    int max_seconds;
    char run_id[40];
    char dir[128];
    char root[64];
    uint64_t hz;
    uint64_t t_start;
    uint64_t t_max;
    uint32_t core_mask;
    uint32_t mask_rc;
    uint32_t sample_cores;
    int mask_fallback;
    int op_mode;
    int main_slot;
    int sampler_slot[CORE_N];
    int writer_slot;
    M15Ring ring_core[CORE_N];
    M15Ring ring_thr;
    M15Ring ring_frm;
    M15Ring ring_span;
    M15Ring ring_scene;
    M15Acc acc[M15_PH_COUNT];
    M15AudioAcc audio[M15_SC_COUNT];
    M15Cal cal[CORE_N];
    M15ThreadSlot slot[M15_THREAD_SLOTS];
    _Atomic uint32_t reg_gen;
    _Atomic uint32_t cal_done_count;
    _Atomic uint32_t sampler_core[CORE_N];
    uint64_t first_t0[CORE_N], first_idle[CORE_N], last_t1[CORE_N];
    uint64_t last_idle[CORE_N];
    uint32_t first_before[CORE_N], first_after[CORE_N], first_rc[CORE_N];
    uint32_t last_valid[CORE_N];
    Thread sampler[CORE_N];
    Thread writer;
    void *sampler_stack[CORE_N];
    void *writer_stack;
    int sampler_started[CORE_N];
    int writer_started;
    volatile int stop;
    _Atomic int closed;
    _Atomic int32_t scene;
    _Atomic uint64_t scene_since;
    _Atomic uint32_t drain_req;
    _Atomic uint64_t gate_close;
    /* counters (statistics only) */
    _Atomic uint64_t stat_core_samples[CORE_N];
    _Atomic uint64_t stat_core_invalid[CORE_N];
    _Atomic uint64_t stat_sample_slow;
    _Atomic uint64_t stat_long_interval;
    _Atomic uint64_t stat_thread_rows;
    _Atomic uint64_t stat_thread_invalid;
    _Atomic uint64_t stat_frames;
    _Atomic uint64_t stat_gate_long;
    _Atomic uint64_t stat_gate_short;
    _Atomic uint64_t stat_regs;
    _Atomic uint64_t stat_unregs;
    _Atomic uint64_t stat_scene_rows;
    _Atomic uint64_t stat_scene_written;
    _Atomic uint64_t stat_scene_drops;
    uint64_t acc_window_start;
    FILE *fc, *ft, *ff, *fp, *fs;
    /* presenter-side cumulative counters (single producer) */
    uint32_t last_drops, last_overw, last_skipped;
    /* audio-side cumulative counters (audio thread only) */
    uint32_t aud_underruns, aud_append_bad, aud_refills;
    int aud_inflight;
} g;

static uint32_t m15_scene_now(void)
{
    int32_t s = __atomic_load_n(&g.scene, __ATOMIC_RELAXED);
    if (s < 0 || s >= M15_SC_COUNT) return (uint32_t)M15_SC_BOOT;
    return (uint32_t)s;
}

static uint64_t m15_mid(const M15CoreRec *r)
{
    return r->t0 + (r->t1 - r->t0) / 2u;
}

static uint64_t m15_ticks_to_us(uint64_t ticks)
{
    if (g.hz == 0u) return 0u;
    return (ticks * 1000000ull) / g.hz;
}

static int m15_mkdir_p(const char *path)
{
    char tmp[160];
    size_t n = strlen(path);
    if (n == 0u || n >= sizeof(tmp)) return 0;
    memcpy(tmp, path, n + 1u);
    for (size_t i = 1u; i < n; ++i) {
        if (tmp[i] != '/') continue;
        tmp[i] = 0;
        if (mkdir(tmp, 0777) != 0 && errno != EEXIST) {
            /* keep going; a later mkdir reports the real failure */
        }
        tmp[i] = '/';
    }
    if (mkdir(tmp, 0777) != 0 && errno != EEXIST) return 0;
    return 1;
}

static int m15_ring_init(M15Ring *r, uint32_t cap, uint32_t item)
{
    memset(r, 0, sizeof(*r));
    r->items = calloc((size_t)cap, (size_t)item);
    if (r->items == NULL) return 0;
    r->cap = cap;
    return 1;
}

static void m15_ring_free(M15Ring *r)
{
    free(r->items);
    r->items = NULL;
    r->cap = 0u;
}

static int m15_ring_push(M15Ring *r, const void *item, uint32_t size)
{
    uint32_t head, tail;
    if (r->items == NULL || r->cap == 0u) return 0;
    head = __atomic_load_n(&r->head, __ATOMIC_RELAXED);
    tail = r->tail;
    if ((uint32_t)(head - tail) >= r->cap) {
        __atomic_fetch_add(&r->drops, 1u, __ATOMIC_RELAXED);
        return 0;
    }
    memcpy((uint8_t *)r->items + (size_t)(head % r->cap) * (size_t)size,
           item, size);
    __atomic_store_n(&r->head, head + 1u, __ATOMIC_RELEASE);
    return 1;
}

/* Serialise the rare multi-producer scene pushes (guest gate events and
 * monitor milestones can race).  Never spins hot: yield, then a real sleep. */
static void m15_ring_lock(M15Ring *r)
{
    unsigned spins = 0u;
    while (__atomic_exchange_n(&r->lock, 1u, __ATOMIC_ACQUIRE)) {
        unsigned n = ++spins;
        if (n <= 32u) {
#ifdef __SWITCH__
            __asm__ __volatile__("yield" ::: "memory");
#endif
        } else {
#ifdef __SWITCH__
            svcSleepThread(0);
#endif
        }
    }
}

static void m15_ring_unlock(M15Ring *r)
{
    __atomic_store_n(&r->lock, 0u, __ATOMIC_RELEASE);
}

/* Returns 1 only when the record actually entered the ring. */
static int m15_ring_scene(M15Ring *r, uint64_t begin, uint64_t end,
                          uint32_t scene, const char *source)
{
    M15SceneRec rec;
    int pushed;
    if (r->items == NULL || end <= begin) return 0;
    memset(&rec, 0, sizeof(rec));
    rec.begin = begin;
    rec.end = end;
    rec.scene = scene;
    if (source != NULL) {
        size_t n = strlen(source);
        if (n >= sizeof(rec.source)) n = sizeof(rec.source) - 1u;
        memcpy(rec.source, source, n);
    }
    m15_ring_lock(r);
    pushed = m15_ring_push(r, &rec, sizeof(rec));
    m15_ring_unlock(r);
    if (pushed) {
        __atomic_fetch_add(&g.stat_scene_rows, 1u, __ATOMIC_RELAXED);
    } else {
        __atomic_fetch_add(&g.stat_scene_drops, 1u, __ATOMIC_RELAXED);
    }
    return pushed;
}

/* ---- config ---------------------------------------------------------- */

static int m15_parse_int(const char *v, long *out)
{
    char *end = NULL;
    long x;
    if (v == NULL) return 0;
    x = strtol(v, &end, 0);
    if (end == v) return 0;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
    if (*end != 0) return 0;
    *out = x;
    return 1;
}

static int m15_config_load(void)
{
    FILE *f = fopen("sdmc:/muramasa/b04-m15-1.txt", "rb");
    char buf[1024];
    size_t n;
    long enabled = 0;
    int saw_enabled = 0;
    g.period_ms = 250;
    g.max_seconds = 420;
    g.detail = 0;
    if (f == NULL) return 0;
    g.config_present = 1;
    n = fread(buf, 1u, sizeof(buf) - 1u, f);
    fclose(f);
    buf[n] = 0;
    {
        char *line = buf;
        while (line != NULL && *line != 0) {
            char *nl = strchr(line, '\n');
            char *eq;
            char *key, *val, *p;
            if (nl != NULL) *nl = 0;
            /* trim */
            for (p = line; *p == ' ' || *p == '\t'; ++p) { }
            key = p;
            if (*key == 0 || *key == '#' || *key == ';' || *key == '/') {
                line = (nl != NULL) ? nl + 1 : NULL;
                continue;
            }
            eq = strchr(key, '=');
            if (eq != NULL) {
                char *kend = eq;
                while (kend > key && (kend[-1] == ' ' || kend[-1] == '\t')) --kend;
                *kend = 0;
                val = eq + 1;
                while (*val == ' ' || *val == '\t') ++val;
                if (strcmp(key, "enabled") == 0) {
                    long v = 0;
                    if (m15_parse_int(val, &v)) {
                        saw_enabled = 1;
                        enabled = v;
                    } else {
                        g.config_bad = 1;
                    }
                } else if (strcmp(key, "period_ms") == 0) {
                    long v = 0;
                    if (!m15_parse_int(val, &v) || v < 100 || v > 2000) {
                        g.config_bad = 1;
                    } else {
                        g.period_ms = (int)v;
                    }
                } else if (strcmp(key, "max_seconds") == 0) {
                    long v = 0;
                    if (!m15_parse_int(val, &v) || v < 10 || v > 3600) {
                        g.config_bad = 1;
                    } else {
                        g.max_seconds = (int)v;
                    }
                } else if (strcmp(key, "detail") == 0) {
                    long v = 0;
                    if (!m15_parse_int(val, &v) || (v != 0 && v != 1)) {
                        g.config_bad = 1;
                    } else {
                        g.detail = (int)v;
                    }
                }
            }
            line = (nl != NULL) ? nl + 1 : NULL;
        }
    }
    if (!saw_enabled || enabled != 1) return 0;
    if (g.config_bad) return 0;
    return 1;
}

/* ---- GetInfo helpers ------------------------------------------------- */

static uint64_t m15_q_idle(uint32_t *rc_out)
{
    u64 idle = 0;
    Result rc = svcGetInfo(&idle, InfoType_IdleTickCount, INVALID_HANDLE,
                           UINT64_MAX);
    *rc_out = (uint32_t)rc;
    return idle;
}

static uint64_t m15_q_thread(Handle h, uint64_t subtype, uint32_t *rc_out)
{
    u64 v = 0;
    Result rc = svcGetInfo(&v, InfoType_ThreadTickCount, h, subtype);
    *rc_out = (uint32_t)rc;
    return v;
}

static uint64_t m15_tick(void)
{
    return armGetSystemTick();
}

static void m15_sleep_ticks(uint64_t ticks)
{
    uint64_t ns;
    if (g.hz == 0u || ticks == 0u) return;
    if (ticks > g.hz) ticks = g.hz;              /* never sleep > 1 s here */
    ns = (ticks * 1000000000ull) / g.hz;
    if (ns != 0u) svcSleepThread(ns);
}

/* ---- calibration ----------------------------------------------------- */

/* Calibration is measured by each sampler but written by the single writer
 * thread: the emulator's SD backend must never be entered from three threads
 * at once, and the task forbids sampler-side file I/O. */
static void m15_cal_store(int core, const char *phase, uint64_t dt,
                          uint64_t i0, uint64_t i1, uint64_t t0, uint64_t t1,
                          uint32_t rc_i, uint32_t rc_t)
{
    if (strcmp(phase, "busy") == 0) {
        g.cal[core].dt_busy = dt;
        g.cal[core].didle_busy = (i1 >= i0) ? (i1 - i0) : 0u;
        g.cal[core].dthr_busy = (t1 >= t0) ? (t1 - t0) : 0u;
        g.cal[core].idle_rc[0] = rc_i;
        g.cal[core].idle_rc[1] = rc_i;
        g.cal[core].thr_rc[0] = rc_t;
        g.cal[core].thr_rc[1] = rc_t;
    } else {
        g.cal[core].dt_sleep = dt;
        g.cal[core].didle_sleep = (i1 >= i0) ? (i1 - i0) : 0u;
        g.cal[core].dthr_sleep = (t1 >= t0) ? (t1 - t0) : 0u;
        g.cal[core].idle_rc[2] = rc_i;
        g.cal[core].idle_rc[3] = rc_i;
        g.cal[core].thr_rc[2] = rc_t;
        g.cal[core].thr_rc[3] = rc_t;
    }
}

static void m15_cal_write_file(FILE *f, int core, const char *phase,
                               uint64_t dt, uint64_t didle, uint64_t dthr,
                               uint32_t rc_i, uint32_t rc_t, int ok)
{
    double busy_i, busy_t;
    if (f == NULL) return;
    busy_i = (dt != 0u) ? 100.0 * (1.0 - (double)didle / (double)dt) : -1.0;
    busy_t = (dt != 0u) ? 100.0 * (double)dthr / (double)dt : -1.0;
    fprintf(f,
            "%s,%d,%s,%llu,%llu,%llu,%llu,%llu,0x%08x,0x%08x,%.2f,%.2f,%d\n",
            g.run_id, core, phase, (unsigned long long)dt,
            (unsigned long long)didle, (unsigned long long)didle,
            (unsigned long long)dthr, (unsigned long long)dthr,
            (unsigned)rc_i, (unsigned)rc_t, busy_i, busy_t, ok);
}

static void m15_emit_calibration_file(void)
{
    char path[192];
    FILE *f;
    int c;
    snprintf(path, sizeof(path), "%s/calibration.csv", g.dir);
    f = fopen(path, "w");
    if (f != NULL) {
        fprintf(f,
                "run,core,phase,wall_ticks,idle_ticks,idle_delta,"
                "thread_ticks,thread_delta,idle_rc,thread_rc,"
                "busy_pct_idle,busy_pct_thread,ok\n");
        for (c = 0; c < CORE_N; ++c) {
            if (!g.cal[c].done) continue;
            m15_cal_write_file(f, c, "busy", g.cal[c].dt_busy,
                               g.cal[c].didle_busy, g.cal[c].dthr_busy,
                               g.cal[c].idle_rc[1], g.cal[c].thr_rc[1],
                               g.cal[c].idle_ok);
            m15_cal_write_file(f, c, "sleep", g.cal[c].dt_sleep,
                               g.cal[c].didle_sleep, g.cal[c].dthr_sleep,
                               g.cal[c].idle_rc[3], g.cal[c].thr_rc[3],
                               g.cal[c].idle_ok);
        }
        fclose(f);
    }
}

static void m15_emit_calibration_evidence(void)
{
    int c;
    for (c = 0; c < CORE_N; ++c) {
        char line[384];
        if (!g.cal[c].done) continue;
        snprintf(line, sizeof(line),
                 "M15_CAL core=%d actual=%d hz=%llu busy_dt=%llu"
                 " busy_didle=%llu busy_dthr=%llu sleep_dt=%llu"
                 " sleep_didle=%llu sleep_dthr=%llu"
                 " idle_rc=%08x/%08x/%08x/%08x thr_rc=%08x/%08x/%08x/%08x"
                 " idle_ok=%d idle_strong=%d thread_ok=%d",
                 c, g.cal[c].actual_core, (unsigned long long)g.hz,
                 (unsigned long long)g.cal[c].dt_busy,
                 (unsigned long long)g.cal[c].didle_busy,
                 (unsigned long long)g.cal[c].dthr_busy,
                 (unsigned long long)g.cal[c].dt_sleep,
                 (unsigned long long)g.cal[c].didle_sleep,
                 (unsigned long long)g.cal[c].dthr_sleep,
                 (unsigned)g.cal[c].idle_rc[0],
                 (unsigned)g.cal[c].idle_rc[1],
                 (unsigned)g.cal[c].idle_rc[2],
                 (unsigned)g.cal[c].idle_rc[3],
                 (unsigned)g.cal[c].thr_rc[0],
                 (unsigned)g.cal[c].thr_rc[1],
                 (unsigned)g.cal[c].thr_rc[2],
                 (unsigned)g.cal[c].thr_rc[3],
                 g.cal[c].idle_ok, g.cal[c].idle_strong,
                 g.cal[c].thread_ok);
        fprintf(stderr, "%s\n", line);
        fflush(stderr);
        b04_sw_evidence(line);
    }
}

static void m15_calibrate(int core)
{
    M15Cal *k = &g.cal[core];
    uint64_t t0, t1, i0, i1, h0, h1;
    uint32_t rc_i0, rc_i1, rc_h0, rc_h1;
    uint64_t dt;
    volatile uint32_t spin = 1u;
    uint64_t deadline;
    char line[320];

    memset(k, 0, sizeof(*k));
    /* Busy phase: 100 ms of pure user-space work on this core.  Priorities
     * above ours (presenter/audio/monitor) may still preempt, which is why the
     * trust threshold is 50 %, not 100 %. */
    rc_h0 = rc_h1 = 0xFFFFFFFFu;
    rc_i0 = rc_i1 = 0xFFFFFFFFu;
    i0 = m15_q_idle(&rc_i0);
    h0 = m15_q_thread(CUR_THREAD_HANDLE, UINT64_MAX, &rc_h0);
    t0 = m15_tick();
    deadline = t0 + g.hz / 10u;
    while ((int64_t)(m15_tick() - deadline) < 0) {
        spin = spin * 1664525u + 1013904223u;
        __asm__ __volatile__("" : : "r"(spin) : "memory");
    }
    t1 = m15_tick();
    i1 = m15_q_idle(&rc_i1);
    h1 = m15_q_thread(CUR_THREAD_HANDLE, UINT64_MAX, &rc_h1);
    dt = (t1 > t0) ? (t1 - t0) : 0u;
    k->dt_busy = dt;
    k->didle_busy = (i1 >= i0) ? (i1 - i0) : 0u;
    k->dthr_busy = (h1 >= h0) ? (h1 - h0) : 0u;
    k->idle_rc[0] = rc_i0;
    k->idle_rc[1] = rc_i1;
    k->thr_rc[0] = rc_h0;
    k->thr_rc[1] = rc_h1;
    m15_cal_store(core, "busy", dt, i0, i1, h0, h1, rc_i1, rc_h1);

    /* Sleep phase: 100 ms with no CPU demand. */
    rc_h0 = rc_h1 = 0xFFFFFFFFu;
    rc_i0 = rc_i1 = 0xFFFFFFFFu;
    i0 = m15_q_idle(&rc_i0);
    h0 = m15_q_thread(CUR_THREAD_HANDLE, UINT64_MAX, &rc_h0);
    t0 = m15_tick();
    svcSleepThread(100000000ull);
    t1 = m15_tick();
    i1 = m15_q_idle(&rc_i1);
    h1 = m15_q_thread(CUR_THREAD_HANDLE, UINT64_MAX, &rc_h1);
    dt = (t1 > t0) ? (t1 - t0) : 0u;
    k->dt_sleep = dt;
    k->didle_sleep = (i1 >= i0) ? (i1 - i0) : 0u;
    k->dthr_sleep = (h1 >= h0) ? (h1 - h0) : 0u;
    k->idle_rc[2] = rc_i0;
    k->idle_rc[3] = rc_i1;
    k->thr_rc[2] = rc_h0;
    k->thr_rc[3] = rc_h1;
    m15_cal_store(core, "sleep", dt, i0, i1, h0, h1, rc_i1, rc_h1);

    k->idle_ok = 1;
    k->thread_ok = 1;
    if (k->dt_busy == 0u || k->dt_sleep == 0u) {
        k->idle_ok = 0;
        k->thread_ok = 0;
    }
    if (k->idle_rc[0] != 0u || k->idle_rc[1] != 0u ||
        k->idle_rc[2] != 0u || k->idle_rc[3] != 0u) {
        k->idle_ok = 0;
    }
    if (k->didle_busy > k->dt_busy || k->didle_sleep > k->dt_sleep) {
        k->idle_ok = 0;
    }
    /* What a *trustworthy* idle counter must show, and why the naive
     * "busy window >= 50 %, sleep window <= 20 %" test is wrong on core 0:
     *
     *   - core 1/2 are nearly empty during calibration, so the sleep window is
     *     really idle;
     *   - core 0 already runs the guest boot at 0x3B, so the core can be busy
     *     even while our own thread sleeps.  A correct counter then reports
     *     little idle in the sleep window, which is not a counter fault.
     *
     * The discriminating property is therefore: during 100 ms of our own busy
     * work the counter must advance by ~0, and the sleep window must show
     * strictly more idle than the busy window.  A counter pinned at 0 gives
     * 0/0 and fails; a counter pinned at the wall clock advances ~dt in the
     * busy window and fails the first test; a half-rate or thread-tick mirror
     * also fails. */
    k->idle_strong = 0;
    if (k->dt_busy != 0u && k->dt_sleep != 0u) {
        uint64_t idle_floor = g.hz / 200u;      /* 5 ms of real idle */
        if (k->didle_busy > (k->dt_busy / 5u)) k->idle_ok = 0;
        if (k->didle_sleep <= k->didle_busy) k->idle_ok = 0;
        k->idle_strong = (k->idle_ok &&
                          (k->didle_sleep - k->didle_busy) >= idle_floor)
                             ? 1 : 0;
    } else {
        k->idle_ok = 0;
    }
    if (k->thr_rc[0] != 0u || k->thr_rc[1] != 0u ||
        k->thr_rc[2] != 0u || k->thr_rc[3] != 0u) {
        k->thread_ok = 0;
    }
    if (k->dthr_busy > (k->dt_busy + k->dt_busy / 50u) ||
        k->dthr_sleep > (k->dt_sleep + k->dt_sleep / 50u)) {
        k->thread_ok = 0;
    }
    if (k->dt_busy != 0u && k->dt_sleep != 0u) {
        /* The busy phase is 100 ms of our own user-space spin, but on core 0
         * the guest shares the core, so >=10 % already proves the counter is
         * live (0 % would mean a stubbed counter).  The sleep phase must show
         * clearly less: a wall-clock mirror would report ~100 %. */
        if (k->dthr_busy < (k->dt_busy / 10u)) k->thread_ok = 0;
        if (k->dthr_sleep > (k->dt_sleep / 5u)) k->thread_ok = 0;
        if (k->dthr_sleep >= k->dthr_busy) k->thread_ok = 0;
    }

    k->done = 1;
    __atomic_fetch_add(&g.cal_done_count, 1u, __ATOMIC_RELEASE);
}
/* ---- thread registration -------------------------------------------- */

int m15_register_thread(M15Role role, int guest_id, const void *thread_obj)
{
    unsigned i;
    uint32_t gen;
    Handle h = 0;
    if (!g.on || __atomic_load_n(&g.closed, __ATOMIC_RELAXED)) return 0;
    if (thread_obj == NULL) return 0;
    h = ((const Thread *)thread_obj)->handle;
    if (h == 0) return 0;
    for (i = 0u; i < M15_THREAD_SLOTS; ++i) {
        uint32_t want = 0u;
        M15ThreadSlot *s = &g.slot[i];
        if (!__atomic_compare_exchange_n(&s->active, &want, 0x80000000u,
                                         0, __ATOMIC_ACQ_REL,
                                         __ATOMIC_RELAXED)) {
            continue;
        }
        gen = __atomic_add_fetch(&g.reg_gen, 1u, __ATOMIC_RELAXED);
        s->gen = gen;
        s->role = (uint32_t)role;
        s->guest_id = guest_id;
        s->handle = h;
        s->tid = 0u;
        {
            u64 tid = 0;
            Result rc = svcGetThreadId(&tid, h);
            if (R_SUCCEEDED(rc)) s->tid = tid;
        }
        s->create_rc = 0;
        s->start_rc = 0;
        s->prev_gen = 0u;
        memset(s->have, 0, sizeof(s->have));
        __atomic_fetch_add(&g.stat_regs, 1u, __ATOMIC_RELAXED);
        __atomic_store_n(&s->active, 1u, __ATOMIC_RELEASE);
        return (int)i + 1;
    }
    return 0;
}

void m15_unregister_thread(int slot1)
{
    M15ThreadSlot *s;
    uint32_t want = 1u;
    if (!g.on || slot1 <= 0 || slot1 > M15_THREAD_SLOTS) return;
    s = &g.slot[slot1 - 1];
    /* 1 -> 2: no new query may start.  A query already in flight finishes in a
     * few microseconds; waiting with svcSleepThread keeps the sampler runnable
     * even when the caller has the higher priority on the same core. */
    if (!__atomic_compare_exchange_n(&s->active, &want, 2u, 0,
                                     __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        return;
    }
    while (__atomic_load_n(&s->querying, __ATOMIC_ACQUIRE) != 0u) {
        svcSleepThread(1000000ull);
    }
    s->handle = 0;
    __atomic_store_n(&s->active, 0u, __ATOMIC_RELEASE);
    __atomic_fetch_add(&g.stat_unregs, 1u, __ATOMIC_RELAXED);
}

/* ---- thread tick sampling ------------------------------------------- */

static void m15_sample_threads(uint64_t now)
{
    unsigned i;
    int s_idx;
    uint32_t scene = m15_scene_now();
    for (i = 0u; i < M15_THREAD_SLOTS; ++i) {
        M15ThreadSlot *s = &g.slot[i];
        uint32_t gen;
        uint64_t v;
        uint32_t rc = 0;
        M15ThreadRec rec;
        if (__atomic_load_n(&s->active, __ATOMIC_ACQUIRE) != 1u) continue;
        __atomic_store_n(&s->querying, 1u, __ATOMIC_RELEASE);
        if (__atomic_load_n(&s->active, __ATOMIC_ACQUIRE) != 1u ||
            s->handle == 0) {
            __atomic_store_n(&s->querying, 0u, __ATOMIC_RELEASE);
            continue;
        }
        gen = s->gen;
        /* total ticks (subtype UINT64_MAX) */
        v = m15_q_thread(s->handle, UINT64_MAX, &rc);
        memset(&rec, 0, sizeof(rec));
        rec.tick = now;
        rec.ticks = v;
        rec.role = s->role;
        rec.tid = (uint32_t)s->tid;
        rec.gen = gen;
        rec.rc = rc;
        rec.core_or_total = 0xFFu;   /* 0xFF = total */
        rec.scene = (uint8_t)scene;
        rec.valid = 0u;
        rec.pad = (uint8_t)M15_R_FIRST;
        if (s->prev_gen != gen) {
            s->prev_gen = gen;
            memset(s->have, 0, sizeof(s->have));
        }
        if (rc != 0u) {
            rec.pad = (uint8_t)M15_R_RC_FAIL;
        } else if (s->have[0] && now > s->prev_tick[0]) {
            uint64_t dw = now - s->prev_tick[0];
            if (v < s->prev_ticks[0]) {
                rec.pad = (uint8_t)M15_R_ROLLBACK;
            } else if ((v - s->prev_ticks[0]) > (dw + dw / 50u)) {
                rec.pad = (uint8_t)M15_R_DTHR_GT_WALL;
            } else {
                rec.valid = 1u;
                rec.pad = (uint8_t)M15_R_NONE;
            }
        } else if (s->have[0]) {
            rec.pad = (uint8_t)M15_R_DT_LE0;
        }
        if (s->have[0] && rec.valid) {
            if (s->prev_ticks[0] == v && v != 0u) {
                /* identical value for two whole seconds is not impossible
                 * (a fully idle thread), so it stays valid; the analyzer sees
                 * the flat series. */
            }
        }
        s->prev_tick[0] = now;
        s->prev_ticks[0] = v;
        s->have[0] = (rec.rc == 0u) ? 1u : 0u;
        m15_ring_push(&g.ring_thr, &rec, sizeof(rec));
        __atomic_fetch_add(&g.stat_thread_rows, 1u, __ATOMIC_RELAXED);
        if (!rec.valid) {
            __atomic_fetch_add(&g.stat_thread_invalid, 1u, __ATOMIC_RELAXED);
        }
        /* Per-core ticks (detail=1 only): id0 = core id. */
        if (g.detail != 0) {
            for (s_idx = 0; s_idx < CORE_N; ++s_idx) {
                if ((g.sample_cores & (1u << s_idx)) == 0u) continue;
                v = m15_q_thread(s->handle, (uint64_t)s_idx, &rc);
                memset(&rec, 0, sizeof(rec));
                rec.tick = now;
                rec.ticks = v;
                rec.role = s->role;
                rec.tid = (uint32_t)s->tid;
                rec.gen = gen;
                rec.rc = rc;
                rec.core_or_total = (uint8_t)s_idx;
                rec.scene = (uint8_t)scene;
                rec.valid = 0u;
                rec.pad = (uint8_t)M15_R_FIRST;
                if (rc != 0u) {
                    rec.pad = (uint8_t)M15_R_RC_FAIL;
                } else if (s->have[s_idx + 1] && now > s->prev_tick[s_idx + 1]) {
                    uint64_t dw = now - s->prev_tick[s_idx + 1];
                    if (v < s->prev_ticks[s_idx + 1]) {
                        rec.pad = (uint8_t)M15_R_ROLLBACK;
                    } else if ((v - s->prev_ticks[s_idx + 1]) >
                               (dw + dw / 50u)) {
                        rec.pad = (uint8_t)M15_R_DTHR_GT_WALL;
                    } else {
                        rec.valid = 1u;
                        rec.pad = (uint8_t)M15_R_NONE;
                    }
                } else if (s->have[s_idx + 1]) {
                    rec.pad = (uint8_t)M15_R_DT_LE0;
                }
                s->prev_tick[s_idx + 1] = now;
                s->prev_ticks[s_idx + 1] = v;
                s->have[s_idx + 1] = (rec.rc == 0u) ? 1u : 0u;
                m15_ring_push(&g.ring_thr, &rec, sizeof(rec));
                __atomic_fetch_add(&g.stat_thread_rows, 1u, __ATOMIC_RELAXED);
            }
        }
        __atomic_store_n(&s->querying, 0u, __ATOMIC_RELEASE);
    }
}

/* ---- sampler thread -------------------------------------------------- */

static void m15_sampler_fn(void *arg)
{
    int core = (int)(intptr_t)arg;
    uint32_t req = (uint32_t)core;
    uint64_t period = (g.hz * (uint64_t)g.period_ms) / 1000u;
    uint64_t next;
    int have_prev = 0;
    M15CoreRec prev;
    uint32_t iter = 0u;

    memset(&prev, 0, sizeof(prev));
    if (period == 0u) period = 1u;
    /* Wait (bounded) until the kernel has actually migrated us onto the core
     * this thread was created for.  Reading it too early reported core 0 for
     * the core-1 sampler. */
    {
        uint64_t t_wait = m15_tick();
        uint32_t actual = (uint32_t)svcGetCurrentProcessorNumber();
        while (actual != req && (m15_tick() - t_wait) < (g.hz / 5u)) {
            m15_sleep_ticks(g.hz / 500u);
            actual = (uint32_t)svcGetCurrentProcessorNumber();
        }
        __atomic_store_n(&g.sampler_core[core], actual, __ATOMIC_RELEASE);
    }
    next = m15_tick() + period;
    while (!g.stop) {
        uint64_t now = m15_tick();
        if (now >= g.t_max) break;
        if ((int64_t)(next - now) > 0) {
            m15_sleep_ticks(next - now);
        }
        now = m15_tick();
        if (now >= g.t_max) break;
        {
            M15CoreRec r;
            uint32_t rc = 0;
            uint64_t idle;
            memset(&r, 0, sizeof(r));
            r.before = (uint32_t)svcGetCurrentProcessorNumber();
            r.t0 = m15_tick();
            idle = m15_q_idle(&rc);
            r.t1 = m15_tick();
            r.after = (uint32_t)svcGetCurrentProcessorNumber();
            r.idle = idle;
            r.rc = rc;
            r.scene = (uint8_t)m15_scene_now();
            r.valid = 0u;
            r.reason = (uint8_t)M15_R_FIRST;
            if (have_prev) {
                uint64_t pmid = m15_mid(&prev);
                uint64_t mid = m15_mid(&r);
                if (rc != 0u) {
                    r.reason = (uint8_t)M15_R_RC_FAIL;
                } else if (r.before != req || r.after != req) {
                    r.reason = (uint8_t)M15_R_MIGRATED;
                } else if (mid <= pmid) {
                    r.reason = (uint8_t)M15_R_DT_LE0;
                } else if (idle < prev.idle) {
                    r.reason = (uint8_t)M15_R_ROLLBACK;
                } else if ((idle - prev.idle) > (mid - pmid)) {
                    r.reason = (uint8_t)M15_R_DIDLE_GT_DT;
                } else {
                    r.valid = 1u;
                    r.reason = (uint8_t)M15_R_NONE;
                }
                if ((mid - pmid) > period * 2u) {
                    __atomic_fetch_add(&g.stat_long_interval, 1u,
                                       __ATOMIC_RELAXED);
                }
            }
            if ((r.t1 - r.t0) > (g.hz / 1000u)) {
                __atomic_fetch_add(&g.stat_sample_slow, 1u, __ATOMIC_RELAXED);
            }
            m15_ring_push(&g.ring_core[core], &r, sizeof(r));
            __atomic_fetch_add(&g.stat_core_samples[core], 1u,
                               __ATOMIC_RELAXED);
            if (!r.valid) {
                __atomic_fetch_add(&g.stat_core_invalid[core], 1u,
                                   __ATOMIC_RELAXED);
            }
            if (!have_prev) {
                __atomic_store_n(&g.sampler_core[core], r.before,
                                 __ATOMIC_RELEASE);
                g.first_t0[core] = r.t0;
                g.first_idle[core] = r.idle;
                g.first_before[core] = r.before;
                g.first_after[core] = r.after;
                g.first_rc[core] = r.rc;
            }
            g.last_t1[core] = r.t1;
            g.last_idle[core] = r.idle;
            g.last_valid[core] = r.valid;
            prev = r;
            have_prev = 1;
        }
        /* Thread ticks are sampled from one place only (core 0) at 1 Hz, so the
         * per-thread query cost lands in one documented place. */
        if (core == 0 && (iter % 4u) == 0u) {
            m15_sample_threads(m15_tick());
        }
        ++iter;
        next += period;
        if ((int64_t)(next - m15_tick()) < 0) next = m15_tick() + period;
    }
    /* Exit status is checked by m15_shutdown; nothing else to do here. */
}

/* ---- scene / gate markers -------------------------------------------- */

void m15_scene_mark(int scene, const char *source)
{
    uint64_t now, since;
    int32_t old;
    int pushed = 0;
    if (!g.on) return;
    if (scene < 0 || scene >= M15_SC_COUNT) return;
    now = m15_tick();
    old = __atomic_exchange_n(&g.scene, (int32_t)scene, __ATOMIC_ACQ_REL);
    since = __atomic_exchange_n(&g.scene_since, now, __ATOMIC_ACQ_REL);
    if (old != scene) {
        pushed = m15_ring_scene(&g.ring_scene, since, now, (uint32_t)old,
                                source);
        if (pushed) __atomic_store_n(&g.drain_req, 1u, __ATOMIC_RELEASE);
    }
    {
        char line[224];
        snprintf(line, sizeof(line),
                 "M15_SCENE old=%d new=%d since=%llu now=%llu pushed=%d src=%s",
                 (int)old, scene, (unsigned long long)since,
                 (unsigned long long)now, (old != scene) ? 1 : 0,
                 source != NULL ? source : "-");
        fprintf(stderr, "%s\n", line);
        fflush(stderr);
        b04_sw_evidence(line);
    }
}

void m15_note_gate(int op)
{
    uint64_t now;
    if (!g.on) return;
    now = m15_tick();
    if (op == 2) {
        __atomic_store_n(&g.gate_close, now, __ATOMIC_RELEASE);
    } else if (op == 1) {
        uint64_t close = __atomic_exchange_n(&g.gate_close, 0ull,
                                             __ATOMIC_ACQ_REL);
        if (close != 0ull && now > close && (now - close) >= (g.hz * 3u)) {
            int pushed = m15_ring_scene(&g.ring_scene, close, now,
                                        (uint32_t)M15_SC_GATE_STALL,
                                        "long_gate_open");
            __atomic_fetch_add(&g.stat_gate_long, 1u, __ATOMIC_RELAXED);
            if (pushed) __atomic_store_n(&g.drain_req, 1u, __ATOMIC_RELEASE);
        } else if (close != 0ull) {
            __atomic_fetch_add(&g.stat_gate_short, 1u, __ATOMIC_RELAXED);
        }
    }
}

void m15_note_milestone(const char *name)
{
    if (!g.on || name == NULL) return;
    if (strcmp(name, "first_white_csa") == 0) {
        m15_scene_mark((int)M15_SC_WHITE_TO_TITLE, name);
    } else if (strcmp(name, "first_title_cg") == 0) {
        m15_scene_mark((int)M15_SC_ACTIVE_INTRO, name);
    } else if (strcmp(name, "main_menu_candidate") == 0) {
        m15_scene_mark((int)M15_SC_STEADY_MENU, name);
    }
}

/* ---- frames / phases ------------------------------------------------- */

uint32_t m15_fingerprint(const uint8_t *bgra, uint32_t w, uint32_t h,
                         uint32_t pitch)
{
    uint32_t hash = 2166136261u;
    uint32_t gy, gx;
    if (!g.on || bgra == NULL || w == 0u || h == 0u || pitch < w * 4u) return 0u;
    for (gy = 0u; gy < 18u; ++gy) {
        const uint8_t *row = bgra + (size_t)((gy * h) / 18u) * (size_t)pitch;
        for (gx = 0u; gx < 32u; ++gx) {
            const uint8_t *p = row + (size_t)((gx * w) / 32u) * 4u;
            uint32_t v = ((uint32_t)(p[0] >> 3) << 10) |
                         ((uint32_t)(p[1] >> 3) << 5) |
                         (uint32_t)(p[2] >> 3);
            hash = (hash ^ v) * 16777619u;
        }
    }
    return (hash != 0u) ? hash : 1u;
}

void m15_frame(uint32_t id, uint64_t publish, uint64_t claim, uint64_t submit,
               uint32_t content, int ui_only, uint32_t drops_total,
               uint32_t overw_total, uint32_t skipped_total)
{
    M15FrameRec r;
    if (!g.on || __atomic_load_n(&g.closed, __ATOMIC_RELAXED)) return;
    memset(&r, 0, sizeof(r));
    r.publish = publish;
    r.claim = claim;
    r.submit = submit;
    r.id = id;
    r.content = content;
    r.drops = drops_total - g.last_drops;
    r.overw = overw_total - g.last_overw;
    r.skipped = skipped_total - g.last_skipped;
    g.last_drops = drops_total;
    g.last_overw = overw_total;
    g.last_skipped = skipped_total;
    r.ui_only = (uint8_t)(ui_only ? 1 : 0);
    r.scene = (uint8_t)m15_scene_now();
    if (m15_ring_push(&g.ring_frm, &r, sizeof(r))) {
        __atomic_fetch_add(&g.stat_frames, 1u, __ATOMIC_RELAXED);
    }
}

void m15_phase_accum(M15Phase ph, uint64_t ticks, uint32_t count)
{
    uint32_t scene;
    uint64_t prev_max;
    if (!g.on || ph >= M15_PH_COUNT) return;
    if (__atomic_load_n(&g.closed, __ATOMIC_RELAXED)) return;
    scene = m15_scene_now();
    __atomic_fetch_add(&g.acc[ph].sum[scene], ticks, __ATOMIC_RELAXED);
    __atomic_fetch_add(&g.acc[ph].n[scene], count ? count : 1u,
                       __ATOMIC_RELAXED);
    prev_max = __atomic_load_n(&g.acc[ph].max[scene], __ATOMIC_RELAXED);
    while (ticks > prev_max) {
        if (__atomic_compare_exchange_n(&g.acc[ph].max[scene], &prev_max, ticks,
                                        0, __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED)) {
            break;
        }
    }
}

void m15_phase_span(M15Phase ph, uint64_t begin, uint64_t end)
{
    if (!g.on || ph >= M15_PH_COUNT || end <= begin) return;
    if (g.detail == 0) {
        m15_phase_accum(ph, end - begin, 1u);
        return;
    }
    {
        M15SpanRec r;
        if (__atomic_load_n(&g.closed, __ATOMIC_RELAXED)) return;
        memset(&r, 0, sizeof(r));
        r.begin = begin;
        r.end = end;
        r.phase = (uint32_t)ph;
        r.scene = (uint8_t)m15_scene_now();
        m15_ring_push(&g.ring_span, &r, sizeof(r));
    }
}

void m15_audio_stat(uint32_t underruns_total, uint32_t append_bad_total,
                    uint32_t refills_total, uint32_t inflight)
{
    uint32_t scene;
    uint32_t du, db, dr;
    if (!g.on) return;
    scene = m15_scene_now();
    du = underruns_total - g.aud_underruns;
    db = append_bad_total - g.aud_append_bad;
    dr = refills_total - g.aud_refills;
    g.aud_underruns = underruns_total;
    g.aud_append_bad = append_bad_total;
    g.aud_refills = refills_total;
    g.aud_inflight = (int)inflight;
    if (du != 0u) {
        __atomic_fetch_add(&g.audio[scene].underruns, du, __ATOMIC_RELAXED);
    }
    if (db != 0u) {
        __atomic_fetch_add(&g.audio[scene].append_bad, db, __ATOMIC_RELAXED);
    }
    if (dr != 0u) {
        __atomic_fetch_add(&g.audio[scene].refills, dr, __ATOMIC_RELAXED);
    }
    {
        uint32_t cur = __atomic_load_n(&g.audio[scene].inflight_min,
                                       __ATOMIC_RELAXED);
        while (inflight < cur) {
            if (__atomic_compare_exchange_n(&g.audio[scene].inflight_min, &cur,
                                            inflight, 0, __ATOMIC_RELAXED,
                                            __ATOMIC_RELAXED)) {
                break;
            }
        }
    }
}

/* ---- writer thread --------------------------------------------------- */

static void m15_write_core(FILE *f, const M15CoreRec *r, uint32_t core)
{
    fprintf(f, "%s,%s,%llu,%llu,%u,%u,%u,%llu,0x%08x,%u,%s\n",
            g.run_id, m15_scene_names[r->scene >= M15_SC_COUNT ? 0 : r->scene],
            (unsigned long long)r->t0, (unsigned long long)r->t1, core,
            r->before, r->after, (unsigned long long)r->idle, (unsigned)r->rc,
            (unsigned)r->valid,
            m15_reason_name[r->reason < M15_R_REASON_COUNT ? r->reason : 0]);
}

static void m15_write_thread(FILE *f, const M15ThreadRec *r)
{
    char core_or_total[2];
    core_or_total[0] = (r->core_or_total == 0xFFu)
                           ? 't'
                           : (char)('0' + (r->core_or_total & 0x7u));
    core_or_total[1] = 0;
    fprintf(f, "%s,%s,%llu,%s,%u,%u,%s,%llu,0x%08x,%u\n",
            g.run_id, m15_scene_names[r->scene >= M15_SC_COUNT ? 0 : r->scene],
            (unsigned long long)r->tick,
            m15_role_names[r->role < M15_ROLE_COUNT ? r->role : M15_ROLE_OTHER],
            (unsigned)r->tid, (unsigned)r->gen,
            core_or_total,
            (unsigned long long)r->ticks, (unsigned)r->rc,
            (unsigned)r->valid);
}

static void m15_write_frame(FILE *f, const M15FrameRec *r)
{
    fprintf(f,
            "%s,%s,%u,%llu,%llu,%llu,%u,%u,%u,%u,%u\n",
            g.run_id, m15_scene_names[r->scene >= M15_SC_COUNT ? 0 : r->scene],
            r->id, (unsigned long long)r->publish,
            (unsigned long long)r->claim, (unsigned long long)r->submit,
            r->content, (unsigned)r->ui_only, r->drops, r->overw, r->skipped);
}

static void m15_write_phase(FILE *f, uint32_t scene, uint32_t phase,
                            uint64_t begin, uint64_t end, uint32_t count,
                            uint64_t total_ticks, uint64_t max_ticks,
                            const char *unit)
{
    /* The accumulator stores raw armGetSystemTick counts; the CSV column is
     * documented as microseconds, so the conversion happens here, once. */
    fprintf(f, "%s,%s,-1,%llu,%llu,%s,%u,%s,%llu,%llu\n",
            g.run_id, m15_scene_names[scene >= M15_SC_COUNT ? 0 : scene],
            (unsigned long long)begin, (unsigned long long)end,
            m15_phase_names[phase < M15_PH_COUNT ? phase : 0], count, unit,
            (unsigned long long)m15_ticks_to_us(total_ticks),
            (unsigned long long)m15_ticks_to_us(max_ticks));
}

static void m15_drain(FILE *fc, FILE *ft, FILE *ff, FILE *fp, FILE *fs,
                      uint64_t now)
{
    uint32_t i, s;
    int c;
    if (fc != NULL) {
        for (c = 0; c < CORE_N; ++c) {
            M15Ring *r = &g.ring_core[c];
            uint32_t head = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
            while (r->tail != head) {
                M15CoreRec rec;
                memcpy(&rec, (uint8_t *)r->items +
                                 (size_t)(r->tail % r->cap) * sizeof(rec),
                       sizeof(rec));
                ++r->tail;
                m15_write_core(fc, &rec, (uint32_t)c);
            }
        }
    }
    if (ft != NULL) {
        M15Ring *r = &g.ring_thr;
        uint32_t head = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
        while (r->tail != head) {
            M15ThreadRec rec;
            memcpy(&rec, (uint8_t *)r->items +
                             (size_t)(r->tail % r->cap) * sizeof(rec),
                   sizeof(rec));
            ++r->tail;
            m15_write_thread(ft, &rec);
        }
    }
    if (ff != NULL) {
        M15Ring *r = &g.ring_frm;
        uint32_t head = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
        while (r->tail != head) {
            M15FrameRec rec;
            memcpy(&rec, (uint8_t *)r->items +
                             (size_t)(r->tail % r->cap) * sizeof(rec),
                   sizeof(rec));
            ++r->tail;
            m15_write_frame(ff, &rec);
        }
    }
    if (fp != NULL) {
        M15Ring *r = &g.ring_span;
        uint32_t head = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
        while (r->tail != head) {
            M15SpanRec rec;
            memcpy(&rec, (uint8_t *)r->items +
                             (size_t)(r->tail % r->cap) * sizeof(rec),
                   sizeof(rec));
            ++r->tail;
            fprintf(fp, "%s,%s,-1,%llu,%llu,%s,1,us,%llu,%llu\n",
                    g.run_id,
                    m15_scene_names[rec.scene >= M15_SC_COUNT ? 0 : rec.scene],
                    (unsigned long long)rec.begin,
                    (unsigned long long)rec.end,
                    m15_phase_names[rec.phase < M15_PH_COUNT ? rec.phase : 0],
                    (unsigned long long)m15_ticks_to_us(rec.end - rec.begin),
                    (unsigned long long)m15_ticks_to_us(rec.end - rec.begin));
        }
    }
    if (fs != NULL) {
        M15Ring *r = &g.ring_scene;
        uint32_t head = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE);
        while (r->tail != head) {
            M15SceneRec rec;
            memcpy(&rec, (uint8_t *)r->items +
                             (size_t)(r->tail % r->cap) * sizeof(rec),
                   sizeof(rec));
            ++r->tail;
            fprintf(fs, "%s,%s,%llu,%llu,%s,\n", g.run_id,
                    m15_scene_names[rec.scene >= M15_SC_COUNT ? 0 : rec.scene],
                    (unsigned long long)rec.begin,
                    (unsigned long long)rec.end, rec.source);
            __atomic_fetch_add(&g.stat_scene_written, 1u, __ATOMIC_RELAXED);
        }
    }
    if (fp != NULL) {
        for (i = 0u; i < M15_PH_COUNT; ++i) {
            for (s = 0u; s < M15_SC_COUNT; ++s) {
                uint64_t sumv = __atomic_exchange_n(&g.acc[i].sum[s], 0ull,
                                                    __ATOMIC_ACQ_REL);
                uint64_t maxv = __atomic_exchange_n(&g.acc[i].max[s], 0ull,
                                                    __ATOMIC_ACQ_REL);
                uint32_t n = __atomic_exchange_n(&g.acc[i].n[s], 0u,
                                                 __ATOMIC_ACQ_REL);
                if (n == 0u) continue;
                m15_write_phase(fp, s, i, g.acc_window_start, now, n, sumv,
                                maxv, "us");
            }
        }
        for (s = 0u; s < M15_SC_COUNT; ++s) {
            uint64_t du = __atomic_exchange_n(&g.audio[s].underruns, 0ull,
                                              __ATOMIC_ACQ_REL);
            uint64_t db = __atomic_exchange_n(&g.audio[s].append_bad, 0ull,
                                              __ATOMIC_ACQ_REL);
            uint64_t dr = __atomic_exchange_n(&g.audio[s].refills, 0ull,
                                              __ATOMIC_ACQ_REL);
            uint32_t qm = __atomic_exchange_n(&g.audio[s].inflight_min, 0xFFFFFFFFu,
                                              __ATOMIC_ACQ_REL);
            if (dr != 0u) {
                /* Both rows are written even when the delta is zero: "0
                 * underruns" must be a fact in the file, not an inference from
                 * a missing row. */
                fprintf(fp,
                        "%s,%s,-1,%llu,%llu,audio_underruns,%u,count,%llu,%llu\n",
                        g.run_id, m15_scene_names[s],
                        (unsigned long long)g.acc_window_start,
                        (unsigned long long)now, (unsigned)du,
                        (unsigned long long)du, (unsigned long long)du);
                fprintf(fp,
                        "%s,%s,-1,%llu,%llu,audio_append_bad,%u,count,%llu,%llu\n",
                        g.run_id, m15_scene_names[s],
                        (unsigned long long)g.acc_window_start,
                        (unsigned long long)now, (unsigned)db,
                        (unsigned long long)db, (unsigned long long)db);
            }
            if (dr != 0u) {
                fprintf(fp,
                        "%s,%s,-1,%llu,%llu,audio_refills,%u,count,%llu,%llu\n",
                        g.run_id, m15_scene_names[s],
                        (unsigned long long)g.acc_window_start,
                        (unsigned long long)now, (unsigned)dr,
                        (unsigned long long)dr, (unsigned long long)dr);
            }
            if (qm != 0xFFFFFFFFu) {
                fprintf(fp,
                        "%s,%s,-1,%llu,%llu,audio_queue_min,1,count,%u,%u\n",
                        g.run_id, m15_scene_names[s],
                        (unsigned long long)g.acc_window_start,
                        (unsigned long long)now, (unsigned)qm, (unsigned)qm);
            }
        }
    }
    g.acc_window_start = now;
}

static void m15_write_progress(uint64_t now)
{
    char path[160];
    FILE *f;
    int c, i;
    snprintf(path, sizeof(path), "%s/progress.txt", g.dir);
    f = fopen(path, "w");
    if (f == NULL) return;
    fprintf(f, "run_id=%s\n", g.run_id);
    fprintf(f, "t_start=%llu\nt_now=%llu\nelapsed_ms=%llu\n",
            (unsigned long long)g.t_start, (unsigned long long)now,
            (unsigned long long)((now - g.t_start) * 1000ull / g.hz));
    fprintf(f, "scene=%s\n", m15_scene_names[m15_scene_now()]);
    for (c = 0; c < CORE_N; ++c) {
        fprintf(f,
                "core%d samples=%llu invalid=%llu overflow=%llu"
                " write=%llu read=%llu\n",
                c,
                (unsigned long long)__atomic_load_n(&g.stat_core_samples[c],
                                                    __ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&g.stat_core_invalid[c],
                                                    __ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&g.ring_core[c].drops,
                                                    __ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&g.ring_core[c].head,
                                                    __ATOMIC_RELAXED),
                (unsigned long long)g.ring_core[c].tail);
    }
    fprintf(f,
            "threads rows=%llu invalid=%llu overflow=%llu\n"
            "frames=%llu overflow=%llu\n"
            "phases_span_overflow=%llu scenes=%llu scene_written=%llu"
            " scene_drops=%llu\n"
            "audio underruns=%u append_bad=%u refills=%u inflight=%d\n",
            (unsigned long long)__atomic_load_n(&g.stat_thread_rows,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.stat_thread_invalid,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.ring_thr.drops,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.stat_frames,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.ring_frm.drops,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.ring_span.drops,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.stat_scene_rows,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.stat_scene_written,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.stat_scene_drops,
                                                __ATOMIC_RELAXED),
            g.aud_underruns, g.aud_append_bad, g.aud_refills, g.aud_inflight);
    for (i = 0; i < M15_THREAD_SLOTS; ++i) {
        M15ThreadSlot *s = &g.slot[i];
        if (__atomic_load_n(&s->active, __ATOMIC_RELAXED) == 0u &&
            s->gen == 0u) {
            continue;
        }
        fprintf(f,
                "slot%02d role=%s tid=%llu gen=%u active=%u"
                " create_rc=0x%08x start_rc=0x%08x\n",
                i, m15_role_names[s->role < M15_ROLE_COUNT ? s->role : 0],
                (unsigned long long)s->tid, s->gen,
                __atomic_load_n(&s->active, __ATOMIC_RELAXED),
                (unsigned)s->create_rc, (unsigned)s->start_rc);
    }
    fclose(f);
}

static void m15_write_summary(uint64_t now, const char *why)
{
    char path[160];
    FILE *f;
    int c, i;
    snprintf(path, sizeof(path), "%s/summary.txt", g.dir);
    f = fopen(path, "w");
    if (f == NULL) return;
    fprintf(f, "build_id=%s\n", B04_BUILD_ID);
    fprintf(f, "run_id=%s\n", g.run_id);
    fprintf(f, "why=%s\n", why ? why : "-");
    fprintf(f, "config_present=%d\nconfig_bad=%d\n", g.config_present,
            g.config_bad);
    fprintf(f, "enabled=1\nperiod_ms=%d\nmax_seconds=%d\ndetail=%d\n",
            g.period_ms, g.max_seconds, g.detail);
    fprintf(f, "tick_hz=%llu\nt_start=%llu\nt_end=%llu\nelapsed_ms=%llu\n",
            (unsigned long long)g.hz, (unsigned long long)g.t_start,
            (unsigned long long)now,
            (unsigned long long)((now - g.t_start) * 1000ull / g.hz));
    fprintf(f,
            "core_mask=0x%08x core_mask_rc=0x%08x sample_cores=0x%08x"
            " mask_fallback=%d\n",
            (unsigned)g.core_mask, (unsigned)g.mask_rc,
            (unsigned)g.sample_cores, g.mask_fallback);
    fprintf(f, "hos_version=0x%08x atmosphere=%d\n",
            (unsigned)hosversionGet(), hosversionIsAtmosphere() ? 1 : 0);
    fprintf(f, "operation_mode=%d\n", g.op_mode);
    for (c = 0; c < CORE_N; ++c) {
        fprintf(f,
                "core%d sampler_started=%d samples=%llu invalid=%llu"
                " overflow=%llu slow_sample=%llu\n",
                c, g.sampler_started[c],
                (unsigned long long)__atomic_load_n(&g.stat_core_samples[c],
                                                    __ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&g.stat_core_invalid[c],
                                                    __ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&g.ring_core[c].drops,
                                                    __ATOMIC_RELAXED),
                (unsigned long long)__atomic_load_n(&g.stat_sample_slow,
                                                    __ATOMIC_RELAXED));
        fprintf(f,
                "core%d cal idle_ok=%d idle_strong=%d thread_ok=%d"
                " busy_dt=%llu busy_didle=%llu"
                " busy_dthr=%llu sleep_dt=%llu sleep_didle=%llu sleep_dthr=%llu"
                " idle_rc=%08x/%08x/%08x/%08x thr_rc=%08x/%08x/%08x/%08x\n",
                c, g.cal[c].idle_ok, g.cal[c].idle_strong,
                g.cal[c].thread_ok,
                (unsigned long long)g.cal[c].dt_busy,
                (unsigned long long)g.cal[c].didle_busy,
                (unsigned long long)g.cal[c].dthr_busy,
                (unsigned long long)g.cal[c].dt_sleep,
                (unsigned long long)g.cal[c].didle_sleep,
                (unsigned long long)g.cal[c].dthr_sleep,
                (unsigned)g.cal[c].idle_rc[0], (unsigned)g.cal[c].idle_rc[1],
                (unsigned)g.cal[c].idle_rc[2], (unsigned)g.cal[c].idle_rc[3],
                (unsigned)g.cal[c].thr_rc[0], (unsigned)g.cal[c].thr_rc[1],
                (unsigned)g.cal[c].thr_rc[2], (unsigned)g.cal[c].thr_rc[3]);
    }
    fprintf(f, "long_interval_samples=%llu\n",
            (unsigned long long)__atomic_load_n(&g.stat_long_interval,
                                                __ATOMIC_RELAXED));
    fprintf(f,
            "thread_rows=%llu thread_invalid=%llu thread_overflow=%llu\n"
            "frames=%llu frame_overflow=%llu\n"
            "span_overflow=%llu scene_rows=%llu scene_written=%llu"
            " scene_drops=%llu\n"
            "regs=%llu unregs=%llu gate_long=%llu gate_short=%llu\n"
            "audio_underruns=%u audio_append_bad=%u audio_refills=%u\n",
            (unsigned long long)__atomic_load_n(&g.stat_thread_rows,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.stat_thread_invalid,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.ring_thr.drops,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.stat_frames,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.ring_frm.drops,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.ring_span.drops,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.stat_scene_rows,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.stat_scene_written,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.stat_scene_drops,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.stat_regs,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.stat_unregs,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.stat_gate_long,
                                                __ATOMIC_RELAXED),
            (unsigned long long)__atomic_load_n(&g.stat_gate_short,
                                                __ATOMIC_RELAXED),
            g.aud_underruns, g.aud_append_bad, g.aud_refills);
    for (i = 0; i < M15_THREAD_SLOTS; ++i) {
        M15ThreadSlot *s = &g.slot[i];
        if (s->gen == 0u && s->tid == 0u) continue;
        fprintf(f,
                "slot%02d role=%s tid=%llu gen=%u active=%u"
                " create_rc=0x%08x start_rc=0x%08x\n",
                i, m15_role_names[s->role < M15_ROLE_COUNT ? s->role : 0],
                (unsigned long long)s->tid, s->gen,
                __atomic_load_n(&s->active, __ATOMIC_RELAXED),
                (unsigned)s->create_rc, (unsigned)s->start_rc);
    }
    for (c = 0; c < CORE_N; ++c) {
        fprintf(f, "slot sampler%d state=%d\n", c, g.sampler_started[c]);
    }
    fprintf(f, "writer_started=%d\n", g.writer_started);
    fclose(f);
}

/* One flush = open (append) + write + fflush + fclose per CSV.  Keeping five
 * handles open across the run was measured to lose the two files that only had
 * their header (frames.csv/scenes.csv came out 0 bytes on Ryujinx), and the
 * task explicitly wants a checkpoint flush rather than a long-lived stream. */
static FILE *m15_csv_begin(const char *name, const char *header)
{
    char p[192];
    FILE *f;
    long sz = 0;
    snprintf(p, sizeof(p), "%s/%s", g.dir, name);
    f = fopen(p, "a");
    if (f == NULL) return NULL;
    if (fseek(f, 0, SEEK_END) == 0) sz = ftell(f);
    if (header != NULL && sz == 0) fprintf(f, "%s\n", header);
    return f;
}

static void m15_csv_end(FILE *f)
{
    if (f == NULL) return;
    fflush(f);
    fclose(f);
}

/* Every sd-card operation of the collector happens under the process-wide
 * evidence lock: one emulated fs request in flight at a time.  Without that,
 * Ryujinx 1.4.0 stalled the whole guest when the M15 writer flushed its five
 * CSVs while the monitor thread was writing b04-console.txt (measured twice). */
/* One flush = open (append, header only when the file is empty) + write +
 * fflush + fclose per CSV.  Keeping long-lived handles open was measured to
 * lose files whose only content was the header on Ryujinx, and a process
 * killed between flushes then loses the still-open handles' tail.  Closing
 * every flush makes every written row durable at the checkpoint. */
static void m15_flush_all(uint64_t now)
{
    FILE *fc, *ft, *ff, *fp, *fs;
    b04_evidence_lock();
    fc = m15_csv_begin("cores.csv",
                       "run,scene,t0,t1,core_req,core_before,core_after,"
                       "idle_ticks,rc,valid,reason");
    ft = m15_csv_begin("threads.csv",
                       "run,scene,tick,role,tid,generation,core_or_total,"
                       "thread_ticks,rc,valid");
    ff = m15_csv_begin("frames.csv",
                       "run,scene,id,publish,claim,submit_return,content_id,"
                       "ui_only,drops,overw,skipped");
    fp = m15_csv_begin("phases.csv",
                       "run,scene,tid,begin,end,phase,count,unit,total,max");
    fs = m15_csv_begin("scenes.csv", "run,scene,begin,end,source,note");
    m15_drain(fc, ft, ff, fp, fs, now);
    m15_csv_end(fc);
    m15_csv_end(ft);
    m15_csv_end(ff);
    m15_csv_end(fp);
    m15_csv_end(fs);
    b04_evidence_unlock();
}

static void m15_writer_fn(void *arg)
{
    uint64_t last, t_final, prog;
    (void)arg;
    b04_sw_evidence("M15_WRITER_START");
    /* The guest boot is itself a very heavy sd-card reader.  On Ryujinx 1.4.0
     * a collector checkpoint issued inside that window stalled the whole guest
     * (reproduced twice); after it, the same checkpoints ran for minutes.  So
     * the writer stays off the card for the first 10 s, which costs nothing:
     * the RAM rings hold ~128 s of samples. */
    while (!g.stop && (m15_tick() - g.t_start) < (g.hz * 10u)) {
        m15_sleep_ticks(g.hz / 2u);
    }
    b04_sw_evidence("M15_WRITER_HEADERS");
    /* Wait for the three short busy-vs-sleep calibrations (100 ms each), then
     * write calibration.csv and the M15_CAL evidence lines from this thread. */
    {
        uint64_t t_wait0 = m15_tick();
        while (__atomic_load_n(&g.cal_done_count, __ATOMIC_ACQUIRE) == 0u &&
               (m15_tick() - t_wait0) < (g.hz * 3u)) {
            m15_sleep_ticks(g.hz / 50u);
        }
        b04_evidence_lock();
        m15_emit_calibration_file();
        b04_evidence_unlock();
        m15_emit_calibration_evidence();
    }
    g.acc_window_start = m15_tick();
    last = g.acc_window_start;
    prog = last;
    t_final = g.t_max + (g.hz * 5u);
    while (!g.stop) {
        uint64_t now;
        /* 500 ms tick; the CSVs are flushed at most every 2 s, which is the
         * smallest rate that survived a 200 s run on this emulator. */
        m15_sleep_ticks(g.hz / 2u);
        now = m15_tick();
        if (__atomic_exchange_n(&g.drain_req, 0u, __ATOMIC_ACQ_REL) != 0u ||
            (now - last) >= (g.hz * 2u)) {
            m15_flush_all(now);
            last = now;
            {
                static int logged;
                if (!logged) {
                    char line[224];
                    int c_w;
                    logged = 1;
                    snprintf(line, sizeof(line),
                             "M15_WRITER_DRAIN1 t=%llu core0=%llu thr=%llu"
                             " frm=%llu scene=%llu",
                             (unsigned long long)now,
                             (unsigned long long)g.ring_core[0].head,
                             (unsigned long long)g.ring_thr.head,
                             (unsigned long long)g.ring_frm.head,
                             (unsigned long long)g.ring_scene.head);
                    b04_sw_evidence(line);
                    for (c_w = 0; c_w < CORE_N; ++c_w) {
                        if (!g.sampler_started[c_w]) continue;
                        snprintf(line, sizeof(line),
                                 "M15_FIRST core=%d actual=%u t0=%llu"
                                 " idle=%llu before=%u after=%u rc=0x%08x"
                                 " last_t1=%llu last_valid=%u",
                                 c_w,
                                 (unsigned)__atomic_load_n(
                                     &g.sampler_core[c_w], __ATOMIC_RELAXED),
                                 (unsigned long long)g.first_t0[c_w],
                                 (unsigned long long)g.first_idle[c_w],
                                 g.first_before[c_w], g.first_after[c_w],
                                 (unsigned)g.first_rc[c_w],
                                 (unsigned long long)g.last_t1[c_w],
                                 (unsigned)g.last_valid[c_w]);
                        b04_sw_evidence(line);
                    }
                }
            }
        }
        if ((now - prog) >= (g.hz * 30u)) {
            b04_evidence_lock();
            m15_write_progress(now);
            b04_evidence_unlock();
            prog = now;
        }
        if (now >= t_final) break;
    }
    /* Final drain: whatever the samplers produced before they stopped. */
    m15_flush_all(m15_tick());
    b04_evidence_lock();
    m15_write_summary(m15_tick(), g.stop ? "shutdown" : "max_seconds");
    b04_evidence_unlock();
    __atomic_store_n(&g.closed, 1, __ATOMIC_RELEASE);
}

/* ---- init / shutdown ------------------------------------------------- */

void m15_init(const char *sdmc_root)
{
    uint64_t now;
    int c;
    Result rc = 1;

    memset(&g, 0, sizeof(g));
    g.hz = (uint64_t)armGetSystemTickFreq();
    if (g.hz == 0u) g.hz = 19200000ull;
    g.scene = M15_SC_BOOT;
    if (!m15_config_load()) {
        if (g.config_present) {
            fprintf(stderr, "M15 config_present=1 enabled=0 reason=invalid_or_off\n");
            fflush(stderr);
        }
        return;
    }
    now = m15_tick();
    g.t_start = now;
    g.t_max = now + (g.hz * (uint64_t)g.max_seconds);
    g.acc_window_start = now;
    __atomic_store_n(&g.scene_since, now, __ATOMIC_RELEASE);
    snprintf(g.root, sizeof(g.root), "%s",
             (sdmc_root != NULL && sdmc_root[0] != 0) ? sdmc_root
                                                      : "sdmc:/muramasa");
    snprintf(g.run_id, sizeof(g.run_id), "m151_%012llx",
             (unsigned long long)now);
    snprintf(g.dir, sizeof(g.dir), "%s/evidence/m15-1/%s", g.root, g.run_id);
    if (!m15_mkdir_p("sdmc:/muramasa/evidence/m15-1")) {
        fprintf(stderr, "M15 init_failed mkdir=%s\n", g.dir);
        fflush(stderr);
        return;
    }
    if (!m15_mkdir_p(g.dir)) {
        fprintf(stderr, "M15 init_failed mkdir=%s\n", g.dir);
        fflush(stderr);
        return;
    }
    /* Bounded, pre-allocated rings only; nothing per-frame allocates. */
    if (!m15_ring_init(&g.ring_core[0], CORE_RING, (uint32_t)sizeof(M15CoreRec)) ||
        !m15_ring_init(&g.ring_core[1], CORE_RING, (uint32_t)sizeof(M15CoreRec)) ||
        !m15_ring_init(&g.ring_core[2], CORE_RING, (uint32_t)sizeof(M15CoreRec)) ||
        !m15_ring_init(&g.ring_thr, THR_RING, (uint32_t)sizeof(M15ThreadRec)) ||
        !m15_ring_init(&g.ring_frm, FRM_RING, (uint32_t)sizeof(M15FrameRec)) ||
        !m15_ring_init(&g.ring_span, SPAN_RING, (uint32_t)sizeof(M15SpanRec)) ||
        !m15_ring_init(&g.ring_scene, SCENE_RING, (uint32_t)sizeof(M15SceneRec))) {
        fprintf(stderr, "M15 init_failed alloc\n");
        fflush(stderr);
        return;
    }
    for (c = 0; c < M15_SC_COUNT; ++c) {
        __atomic_store_n(&g.audio[c].inflight_min, 0xFFFFFFFFu,
                         __ATOMIC_RELAXED);
    }
    {
        u64 mask64 = 0;
        rc = svcGetInfo(&mask64, InfoType_CoreMask, INVALID_HANDLE, UINT64_MAX);
        g.mask_rc = (uint32_t)rc;
        g.core_mask = R_SUCCEEDED(rc) ? (uint32_t)mask64 : 0u;
    }
    g.sample_cores = g.core_mask & 0x7u;
    if (g.sample_cores == 0u) {
        /* The mask query itself failed or reported nothing.  Do not invent a
         * permission: fall back to 0..2, which is what the harness already
         * creates its own threads on, and record the fallback in run.txt and
         * summary.txt so the report can say so. */
        g.sample_cores = 0x7u;
        g.mask_fallback = 1;
    }
    g.op_mode = (int)appletGetOperationMode();
    g.on = 1;
    /* One clean calibration window: the collector has not created a thread
     * yet, the display/audio/monitor threads do not exist either, and the
     * guest has not started.  Measuring here means the busy and sleep phases
     * are not racing three other samplers or the sd card, which is exactly the
     * condition that made a per-sampler calibration stall the emulator. */
    m15_calibrate(0);
    {
        char path[192];
        FILE *f;
        snprintf(path, sizeof(path), "%s/run.txt", g.dir);
        f = fopen(path, "w");
        if (f != NULL) {
            fprintf(f, "build_id=%s\nrun_id=%s\n", B04_BUILD_ID, g.run_id);
            fprintf(f, "config=sdmc:/muramasa/b04-m15-1.txt\n");
            fprintf(f, "enabled=1\nperiod_ms=%d\nmax_seconds=%d\ndetail=%d\n",
                    g.period_ms, g.max_seconds, g.detail);
            fprintf(f, "tick_hz=%llu\nt_start=%llu\n",
                    (unsigned long long)g.hz,
                    (unsigned long long)g.t_start);
            fprintf(f,
                    "core_mask=0x%08x core_mask_rc=0x%08x sample_cores=0x%08x"
                    " mask_fallback=%d\n",
                    (unsigned)g.core_mask, (unsigned)g.mask_rc,
                    (unsigned)g.sample_cores, g.mask_fallback);
            fprintf(f, "hos_version=0x%08x atmosphere=%d operation_mode=%d\n",
                    (unsigned)hosversionGet(),
                    hosversionIsAtmosphere() ? 1 : 0,
                    (int)appletGetOperationMode());
            fclose(f);
        }
        snprintf(path, sizeof(path), "%s/calibration.csv", g.dir);
        f = fopen(path, "w");
        if (f != NULL) {
            fprintf(f,
                    "run,core,phase,wall_ticks,idle_ticks,idle_delta,"
                    "thread_ticks,thread_delta,idle_rc,thread_rc,"
                    "busy_pct_idle,busy_pct_thread,ok\n");
            fclose(f);
        }
    }
    /* Register the guest main thread (this is main()).  threadGetCurHandle()
     * returns libnx's saved main-thread handle, valid for GetInfo. */
    {
        Thread self;
        memset(&self, 0, sizeof(self));
        self.handle = threadGetCurHandle();
        if (self.handle != 0) {
            g.main_slot = m15_register_thread(M15_ROLE_MAIN, 0, &self);
        }
        if (g.main_slot == 0) {
            fprintf(stderr, "M15_MAIN handle=0x%08x register=absent\n",
                    (unsigned)self.handle);
            fflush(stderr);
        }
    }
    /* Three sampler threads, one per allowed core 0/1/2, at priority 0x3A.
     * 0x3A is numerically greater than the presenter/audio 0x20 (lower
     * priority, so those are never delayed) and one notch above the guest
     * 0x3B (so a spinning guest cannot starve the sampler forever).  Core 3
     * is never touched. */
    for (c = 0; c < CORE_N; ++c) {
        Result r;
        if ((g.sample_cores & (1u << c)) == 0u) continue;
        g.sampler_stack[c] = memalign(0x1000u, SAMPLER_STACK);
        if (g.sampler_stack[c] == NULL) {
            char line[160];
            snprintf(line, sizeof(line),
                     "M15_SAMPLER core=%d alloc=failed state=absent", c);
            fprintf(stderr, "%s\n", line);
            fflush(stderr);
            b04_sw_evidence(line);
            continue;
        }
        memset(g.sampler_stack[c], 0, SAMPLER_STACK);
        r = threadCreate(&g.sampler[c], m15_sampler_fn, (void *)(intptr_t)c,
                         g.sampler_stack[c], SAMPLER_STACK, 0x3A, c);
        if (R_FAILED(r)) {
            char line[192];
            snprintf(line, sizeof(line),
                     "M15_SAMPLER core=%d create_rc=0x%08x state=absent", c,
                     (unsigned)r);
            fprintf(stderr, "%s\n", line);
            fflush(stderr);
            b04_sw_evidence(line);
            free(g.sampler_stack[c]);
            g.sampler_stack[c] = NULL;
            continue;
        }
        r = threadStart(&g.sampler[c]);
        if (R_FAILED(r)) {
            char line[192];
            snprintf(line, sizeof(line),
                     "M15_SAMPLER core=%d start_rc=0x%08x state=absent", c,
                     (unsigned)r);
            fprintf(stderr, "%s\n", line);
            fflush(stderr);
            b04_sw_evidence(line);
            threadClose(&g.sampler[c]);
            free(g.sampler_stack[c]);
            g.sampler_stack[c] = NULL;
            continue;
        }
        g.sampler_started[c] = 1;
        g.sampler_slot[c] = m15_register_thread(M15_ROLE_SAMPLER, c,
                                                &g.sampler[c]);
        (void)g.sampler_slot[c];
    }
    g.writer_stack = memalign(0x1000u, WRITER_STACK);
    if (g.writer_stack != NULL) {
        Result r;
        memset(g.writer_stack, 0, WRITER_STACK);
        /* Writer on core 2 at 0x3A.  libnx documents 0x3B as the lowest
         * priority that is still valid on cores 0..2; 0x3C is rejected by the
         * kernel (measured on this build: create_rc != 0), so the writer uses
         * the same 0x3A as the samplers.  Audio sits at 0x20 and always wins. */
        r = threadCreate(&g.writer, m15_writer_fn, NULL, g.writer_stack,
                         WRITER_STACK, 0x3A, 2);
        if (R_FAILED(r)) {
            r = threadCreate(&g.writer, m15_writer_fn, NULL, g.writer_stack,
                             WRITER_STACK, 0x3A, -2);
        }
        if (R_SUCCEEDED(r) && R_SUCCEEDED(r = threadStart(&g.writer))) {
            g.writer_started = 1;
            g.writer_slot = m15_register_thread(M15_ROLE_WRITER, 0,
                                                &g.writer);
            (void)g.writer_slot;
        } else {
            char line[160];
            snprintf(line, sizeof(line),
                     "M15_WRITER state=absent create_rc=0x%08x", (unsigned)r);
            fprintf(stderr, "%s\n", line);
            fflush(stderr);
            b04_sw_evidence(line);
            free(g.writer_stack);
            g.writer_stack = NULL;
        }
    } else {
        b04_sw_evidence("M15_WRITER alloc=failed state=absent");
    }
    {
        char line[288];
        snprintf(line, sizeof(line),
                 "M15_ON run=%s dir=%s hz=%llu cores=0x%x period_ms=%d"
                 " max_s=%d detail=%d samplers=%d/%d/%d writer=%d",
                 g.run_id, g.dir, (unsigned long long)g.hz,
                 (unsigned)g.sample_cores, g.period_ms, g.max_seconds,
                 g.detail, g.sampler_started[0], g.sampler_started[1],
                 g.sampler_started[2], g.writer_started);
        fprintf(stderr, "%s\n", line);
        fflush(stderr);
        b04_sw_evidence(line);
    }
}

void m15_shutdown(void)
{
    int c;
    if (!g.on) return;
    g.stop = 1;
    /* Unregister every handle before any threadClose: a sampler query may still
     * be in flight on a slot whose owner is about to be closed. */
    {
        int i;
        for (i = 0; i < M15_THREAD_SLOTS; ++i) {
            if (g.slot[i].gen != 0u &&
                __atomic_load_n(&g.slot[i].active, __ATOMIC_RELAXED) != 0u) {
                m15_unregister_thread(i + 1);
            }
        }
    }
    for (c = 0; c < CORE_N; ++c) {
        if (!g.sampler_started[c]) continue;
        threadWaitForExit(&g.sampler[c]);
        threadClose(&g.sampler[c]);
        g.sampler_started[c] = 0;
    }
    if (g.writer_started) {
        /* Writer closes its own files and writes summary.txt after seeing
         * stop; joining it here guarantees the final drain happened. */
        threadWaitForExit(&g.writer);
        threadClose(&g.writer);
        g.writer_started = 0;
    }
    if (g.writer_stack != NULL) {
        free(g.writer_stack);
        g.writer_stack = NULL;
    }
    for (c = 0; c < CORE_N; ++c) {
        if (g.sampler_stack[c] != NULL) {
            free(g.sampler_stack[c]);
            g.sampler_stack[c] = NULL;
        }
    }
    m15_ring_free(&g.ring_core[0]);
    m15_ring_free(&g.ring_core[1]);
    m15_ring_free(&g.ring_core[2]);
    m15_ring_free(&g.ring_thr);
    m15_ring_free(&g.ring_frm);
    m15_ring_free(&g.ring_span);
    m15_ring_free(&g.ring_scene);
    __atomic_store_n(&g.closed, 1, __ATOMIC_RELEASE);
    g.on = 0;
    fprintf(stderr, "M15_OFF run=%s\n", g.run_id);
    fflush(stderr);
}

int m15_enabled(void)
{
    return g.on;
}

const char *m15_run_id(void)
{
    return g.run_id;
}

const char *m15_scene_name(int scene)
{
    if (scene < 0 || scene >= M15_SC_COUNT) return "na";
    return m15_scene_names[scene];
}

#endif /* __SWITCH__ */
